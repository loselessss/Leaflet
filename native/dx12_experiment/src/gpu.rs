use std::{ffi::c_void, mem::ManuallyDrop, ptr, slice, time::Instant};
use std::sync::{atomic::{AtomicU64, Ordering}, Arc, LazyLock, Mutex, OnceLock};
use windows::core::{Error, Interface, Result, PCWSTR};
use windows::Win32::{
    Foundation::{CloseHandle, E_FAIL, HANDLE, LUID, WAIT_OBJECT_0, WAIT_TIMEOUT},
    Graphics::{
        Direct3D::D3D_FEATURE_LEVEL_11_0,
        Direct3D12::*,
        Dxgi::{
            Common::{DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_UNKNOWN, DXGI_SAMPLE_DESC},
            CreateDXGIFactory2, IDXGIAdapter1, IDXGIFactory6, DXGI_ADAPTER_FLAG_SOFTWARE,
            DXGI_CREATE_FACTORY_FLAGS, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
            DXGI_GPU_PREFERENCE_MINIMUM_POWER,
        },
    },
    System::Threading::{CreateEventW, WaitForSingleObject},
};

use crate::{interop::SharedTarget, scene::{DrawCommand, Scene}, scratch::{self, Cache, Entry, Metadata}};

const TILE: u32 = 8;
const SIGNATURE: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/Signature.bin"));
const BIN_COUNT: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/BinCountTiles.bin"));
const BIN_FILL: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/BinFillTiles.bin"));
const DRAW: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/DrawTiles.bin"));

#[repr(C)]
pub struct Timings {
    pub submit_ms: f64,
    pub completed_ms: f64,
    pub bin_gpu_ms: f64,
    pub draw_gpu_ms: f64,
}

struct Event(HANDLE);

impl Drop for Event {
    fn drop(&mut self) {
        unsafe { let _ = CloseHandle(self.0); }
    }
}

struct SharedDeviceContext {
    adapter: LUID,
    device: ID3D12Device,
    _graphics_queue: ID3D12CommandQueue,
    compute_queue: ID3D12CommandQueue,
    copy_queue: ID3D12CommandQueue,
    compute_fence: ID3D12Fence,
    copy_fence: ID3D12Fence,
    compute_frequency: f64,
    compute_serial: AtomicU64,
    copy_serial: AtomicU64,
    compute_submit_lock: Mutex<()>,
    copy_submit_lock: Mutex<()>,
}

// SharedD3D12Handles fields are COM interface pointers owned by C++.
unsafe impl Send for SharedDeviceContext {}
unsafe impl Sync for SharedDeviceContext {}

static SHARED_DEVICE: Mutex<Option<Arc<SharedDeviceContext>>> = Mutex::new(None);
static DX12_VRAM_BYTES: AtomicU64 = AtomicU64::new(0);
static PENDING_RASTER_PAYLOADS: LazyLock<Mutex<Vec<(u64, ID3D12Resource, ID3D12CommandAllocator)>>> =
    LazyLock::new(|| Mutex::new(Vec::new()));

pub fn vram_bytes() -> u64 {
    DX12_VRAM_BYTES.load(Ordering::Relaxed)
}

pub unsafe fn attach_shared_device(
    device: ID3D12Device,
    graphics_queue: ID3D12CommandQueue,
    compute_queue: ID3D12CommandQueue,
    copy_queue: ID3D12CommandQueue,
    compute_fence: ID3D12Fence,
    copy_fence: ID3D12Fence,
) -> Result<()> {
    let adapter = device.GetAdapterLuid();
    let compute_frequency = compute_queue.GetTimestampFrequency().unwrap_or(1) as f64;
    let compute_serial = AtomicU64::new(compute_fence.GetCompletedValue().min(u64::MAX - 1));
    let copy_serial = AtomicU64::new(copy_fence.GetCompletedValue().min(u64::MAX - 1));
    let context = Arc::new(SharedDeviceContext {
        adapter,
        device,
        _graphics_queue: graphics_queue,
        compute_queue,
        copy_queue,
        compute_fence,
        copy_fence,
        compute_frequency,
        compute_serial,
        copy_serial,
        compute_submit_lock: Mutex::new(()),
        copy_submit_lock: Mutex::new(()),
    });
    let mut slot = SHARED_DEVICE.lock().map_err(|_| Error::from(E_FAIL))?;
    *slot = Some(Arc::clone(&context));
    drop(slot);
    if !storage_ready(adapter) {
        let _ = prepare_storage_with_device(adapter, context.device.clone());
    }
    Ok(())
}

fn shared_device_for(adapter: LUID) -> Option<Arc<SharedDeviceContext>> {
    let guard = SHARED_DEVICE.lock().ok()?;
    let shared = guard.as_ref()?;
    if shared.adapter == adapter && unsafe { shared.device.GetDeviceRemovedReason().is_ok() } {
        Some(Arc::clone(shared))
    } else {
        None
    }
}

unsafe fn wait_fence_value(fence: &ID3D12Fence, value: u64, event: HANDLE) -> Result<()> {
    if value == 0 {
        return Ok(());
    }
    let mut done = fence.GetCompletedValue();
    if done == u64::MAX { return Err(Error::from(E_FAIL)); }
    if done >= value { return Ok(()); }
    fence.SetEventOnCompletion(value, event)?;
    let mut stalled_intervals = 0u32;
    // No timer thread. Only investigate a stall after the existing wait times out.
    loop {
        let status = WaitForSingleObject(event, 10_000);
        let current = fence.GetCompletedValue();
        if current == u64::MAX { return Err(Error::from(E_FAIL)); }
        if current >= value { return Ok(()); }
        if status == WAIT_TIMEOUT {
            // A single long dispatch cannot signal partial progress.
            stalled_intervals = if current == done { stalled_intervals.saturating_add(1) } else { 0 };
            if stalled_intervals >= 12 {
                let mut device: Option<ID3D12Device> = None;
                fence.GetDevice(&mut device)?;
                if let Some(device) = device {
                    device.GetDeviceRemovedReason()?;
                    if let Ok(reset) = device.cast::<ID3D12Device5>() {
                        reset.RemoveDevice();
                        return Err(Error::from(E_FAIL));
                    }
                }
                // Older runtimes cannot invalidate live allocations safely.
            }
            done = current;
        } else if status != WAIT_OBJECT_0 {
            return Err(Error::from_win32());
        }
    }
}

const RING_SLOTS: usize = 4;

struct ComputeSlot {
    allocator: ID3D12CommandAllocator,
    list: ID3D12GraphicsCommandList,
    command: ID3D12CommandList,
    output: ID3D12Resource,
    query_readback: ID3D12Resource,
    compute_serial: u64,
    copy_serial: u64,
    capture_token: u64,
}

struct CopySlot {
    allocator: ID3D12CommandAllocator,
    list: ID3D12GraphicsCommandList,
    command: ID3D12CommandList,
    copy_serial: u64,
    pending_staging: Vec<ID3D12Resource>,
}

unsafe fn harvest_slot(shared: &SharedDeviceContext, slot: &mut ComputeSlot) {
    if slot.capture_token & 1 != 0 {
        let mut mapped = ptr::null_mut();
        if slot.query_readback.Map(
            0, Some(&D3D12_RANGE { Begin: 0, End: 24 }), Some(&mut mapped),
        ).is_ok() {
            let ticks = mapped.cast::<[u64; 3]>().read();
            slot.query_readback.Unmap(0, Some(&D3D12_RANGE::default()));
            crate::profile::record(
                slot.capture_token,
                &shared.compute_queue,
                shared.compute_frequency,
                ticks,
            );
        }
        slot.capture_token = 0;
    }
}

struct AsyncRing {
    shared: Arc<SharedDeviceContext>,
    compute_slots: Vec<ComputeSlot>,
    copy_slots: Vec<CopySlot>,
    fence_event: Event,
    ring_index: usize,
    upload_copy_serial: u64,
}

impl AsyncRing {
    unsafe fn new(
        shared: Arc<SharedDeviceContext>,
        pixel_bytes: u64,
    ) -> Result<Self> {
        let device = &shared.device;
        let mut compute_slots = Vec::with_capacity(RING_SLOTS);
        let mut copy_slots = Vec::with_capacity(RING_SLOTS);
        for _ in 0..RING_SLOTS {
            let c_alloc = device.CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE)?;
            let c_list: ID3D12GraphicsCommandList =
                device.CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, &c_alloc, None)?;
            c_list.Close()?;
            let c_cmd: ID3D12CommandList = c_list.cast()?;
            let output = buffer(
                device,
                pixel_bytes,
                D3D12_HEAP_TYPE_DEFAULT,
                D3D12_RESOURCE_STATE_COMMON,
                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
            )?;
            let query_readback = buffer(
                device,
                24,
                D3D12_HEAP_TYPE_READBACK,
                D3D12_RESOURCE_STATE_COPY_DEST,
                D3D12_RESOURCE_FLAG_NONE,
            )?;
            compute_slots.push(ComputeSlot {
                allocator: c_alloc,
                list: c_list,
                command: c_cmd,
                output,
                query_readback,
                compute_serial: 0,
                copy_serial: 0,
                capture_token: 0,
            });

            let k_alloc = device.CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY)?;
            let k_list: ID3D12GraphicsCommandList =
                device.CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, &k_alloc, None)?;
            k_list.Close()?;
            let k_cmd: ID3D12CommandList = k_list.cast()?;
            copy_slots.push(CopySlot {
                allocator: k_alloc,
                list: k_list,
                command: k_cmd,
                copy_serial: 0,
                pending_staging: Vec::new(),
            });
        }
        let fence_event = Event(CreateEventW(None, false, false, PCWSTR::null())?);
        Ok(Self {
            shared,
            compute_slots,
            copy_slots,
            fence_event,
            ring_index: 0,
            upload_copy_serial: 0,
        })
    }

    unsafe fn wait_all(&mut self) {
        for slot in &mut self.compute_slots {
            let _ = wait_fence_value(&self.shared.compute_fence, slot.compute_serial, self.fence_event.0);
            let _ = wait_fence_value(&self.shared.copy_fence, slot.copy_serial, self.fence_event.0);
            harvest_slot(&self.shared, slot);
        }
        for slot in &mut self.copy_slots {
            let _ = wait_fence_value(&self.shared.copy_fence, slot.copy_serial, self.fence_event.0);
            slot.pending_staging.clear();
        }
    }
}

impl Drop for AsyncRing {
    fn drop(&mut self) {
        unsafe { self.wait_all(); }
    }
}

struct Queue {
    direct: ID3D12CommandQueue,
    allocator: ID3D12CommandAllocator,
    list: ID3D12GraphicsCommandList,
    command: ID3D12CommandList,
    fence: ID3D12Fence,
    event: Event,
    serial: u64,
    frequency: f64,
}

impl Queue {
    unsafe fn new(device: &ID3D12Device) -> Result<Self> {
        let direct: ID3D12CommandQueue = device.CreateCommandQueue(&D3D12_COMMAND_QUEUE_DESC {
            Type: D3D12_COMMAND_LIST_TYPE_DIRECT,
            ..Default::default()
        })?;
        let frequency = direct.GetTimestampFrequency()? as f64;
        let allocator = device.CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT)?;
        let list: ID3D12GraphicsCommandList =
            device.CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, &allocator, None)?;
        let command = list.cast()?;
        let fence = device.CreateFence(0, D3D12_FENCE_FLAG_NONE)?;
        let event = Event(CreateEventW(None, false, false, PCWSTR::null())?);
        Ok(Self { direct, allocator, list, command, fence, event, serial: 0, frequency })
    }

    unsafe fn submit(&mut self) -> Result<()> {
        self.list.Close()?;
        self.direct.ExecuteCommandLists(&[Some(self.command.clone())]);
        self.signal()
    }

    unsafe fn signal(&mut self) -> Result<()> {
        self.serial += 1;
        self.direct.Signal(&self.fence, self.serial)
    }

    unsafe fn wait(&self) -> Result<()> {
        wait_fence_value(&self.fence, self.serial, self.event.0)
    }

    unsafe fn reset(&self) -> Result<()> {
        self.allocator.Reset()?;
        self.list.Reset(&self.allocator, None)
    }
}

#[repr(C)]
struct SystemPowerStatus {
    ac_line_status: u8,
    battery_flag: u8,
    battery_life_percent: u8,
    system_status_flag: u8,
    battery_life_time: u32,
    battery_full_life_time: u32,
}

extern "system" {
    fn GetSystemPowerStatus(status: *mut SystemPowerStatus) -> i32;
    fn GetModuleHandleW(name: *const u16) -> *mut std::ffi::c_void;
    fn LoadLibraryW(name: *const u16) -> *mut std::ffi::c_void;
    fn GetProcAddress(module: *mut std::ffi::c_void, proc_name: *const u8) -> *mut std::ffi::c_void;
}

fn is_best_power_efficiency_overlay() -> bool {
    const POWRPROF: [u16; 13] = [
        b'p' as u16, b'o' as u16, b'w' as u16, b'r' as u16,
        b'p' as u16, b'r' as u16, b'o' as u16, b'f' as u16,
        b'.' as u16, b'd' as u16, b'l' as u16, b'l' as u16, 0,
    ];
    const BEST_EFFICIENCY_GUID: [u8; 16] = [
        0x77, 0xc7, 0x1c, 0x96, 0x47, 0x25, 0x9d, 0x4f,
        0x81, 0x74, 0x7d, 0x86, 0x18, 0x1b, 0x8a, 0x7a,
    ];
    unsafe {
        let mut module = GetModuleHandleW(POWRPROF.as_ptr());
        if module.is_null() {
            module = LoadLibraryW(POWRPROF.as_ptr());
        }
        if module.is_null() {
            return false;
        }
        let proc = GetProcAddress(module, b"PowerGetEffectiveOverlayScheme\0".as_ptr());
        if proc.is_null() {
            return false;
        }
        let func: extern "system" fn(*mut [u8; 16]) -> u32 = std::mem::transmute(proc);
        let mut active = [0u8; 16];
        func(&mut active) == 0 && active == BEST_EFFICIENCY_GUID
    }
}

fn prefer_minimum_power_gpu() -> bool {
    if let Ok(val) = std::env::var("LEAFLET_POWER_SAVER") {
        if val == "1" {
            return true;
        }
        if val == "0" {
            return false;
        }
    }
    let mut status = SystemPowerStatus {
        ac_line_status: 1,
        battery_flag: 0,
        battery_life_percent: 255,
        system_status_flag: 0,
        battery_life_time: u32::MAX,
        battery_full_life_time: u32::MAX,
    };
    let has_sps = unsafe { GetSystemPowerStatus(&mut status) } != 0;
    (has_sps && (status.ac_line_status == 0 || status.system_status_flag != 0))
        || is_best_power_efficiency_overlay()
}

unsafe fn create_device(adapter_luid: Option<LUID>) -> Result<(ID3D12Device, String)> {
    let factory: IDXGIFactory6 = CreateDXGIFactory2(DXGI_CREATE_FACTORY_FLAGS(0))?;
    if let Some(luid) = adapter_luid {
        let adapter: IDXGIAdapter1 = factory.EnumAdapterByLuid(luid)?;
        let mut device = None;
        D3D12CreateDevice(&adapter, D3D_FEATURE_LEVEL_11_0, &mut device)?;
        return Ok((device.ok_or_else(|| Error::from(E_FAIL))?, String::new()));
    }
    let gpu_pref = if prefer_minimum_power_gpu() {
        DXGI_GPU_PREFERENCE_MINIMUM_POWER
    } else {
        DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE
    };
    for index in 0.. {
        let Ok(adapter) = factory.EnumAdapterByGpuPreference::<IDXGIAdapter1>(
            index, gpu_pref,
        ) else { break; };
        let desc = adapter.GetDesc1()?;
        if desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE.0 as u32 != 0 {
            continue;
        }
        let mut device = None;
        if D3D12CreateDevice(&adapter, D3D_FEATURE_LEVEL_11_0, &mut device).is_ok() {
            let count = desc.Description.iter().position(|&x| x == 0).unwrap_or(desc.Description.len());
            let name = String::from_utf16_lossy(&desc.Description[..count]);
            if let Some(device) = device {
                return Ok((device, name));
            }
        }
    }
    Err(Error::new(E_FAIL, "No hardware D3D12 adapter supported the experiment"))
}

unsafe fn buffer(
    device: &ID3D12Device,
    bytes: u64,
    heap: D3D12_HEAP_TYPE,
    state: D3D12_RESOURCE_STATES,
    flags: D3D12_RESOURCE_FLAGS,
) -> Result<ID3D12Resource> {
    let mut resource = None;
    device.CreateCommittedResource(
        &D3D12_HEAP_PROPERTIES {
            Type: heap, CreationNodeMask: 1, VisibleNodeMask: 1, ..Default::default()
        },
        D3D12_HEAP_FLAG_NONE,
        &D3D12_RESOURCE_DESC {
            Dimension: D3D12_RESOURCE_DIMENSION_BUFFER,
            Width: bytes,
            Height: 1,
            DepthOrArraySize: 1,
            MipLevels: 1,
            Format: DXGI_FORMAT_UNKNOWN,
            SampleDesc: DXGI_SAMPLE_DESC { Count: 1, Quality: 0 },
            Layout: D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
            Flags: flags,
            ..Default::default()
        },
        state, None, &mut resource,
    )?;
    resource.ok_or_else(|| Error::from(E_FAIL))
}

unsafe fn transition(
    list: &ID3D12GraphicsCommandList,
    resource: &ID3D12Resource,
    from: D3D12_RESOURCE_STATES,
    to: D3D12_RESOURCE_STATES,
) {
    // The caller owns the resource through submission and fence completion.
    let borrow = ID3D12Resource::from_raw(resource.as_raw());
    list.ResourceBarrier(&[D3D12_RESOURCE_BARRIER {
        Type: D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        Flags: D3D12_RESOURCE_BARRIER_FLAG_NONE,
        Anonymous: D3D12_RESOURCE_BARRIER_0 {
            Transition: ManuallyDrop::new(D3D12_RESOURCE_TRANSITION_BARRIER {
                pResource: ManuallyDrop::new(Some(borrow)),
                Subresource: D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                StateBefore: from,
                StateAfter: to,
            }),
        },
    }]);
}

unsafe fn upload_copy_common<T>(
    device: &ID3D12Device,
    list: &ID3D12GraphicsCommandList,
    values: &[T],
) -> Result<(ID3D12Resource, ID3D12Resource)> {
    let size = std::mem::size_of_val(values);
    let staging = buffer(device, size as u64, D3D12_HEAP_TYPE_UPLOAD,
                         D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE)?;
    let default = buffer(device, size as u64, D3D12_HEAP_TYPE_DEFAULT,
                         D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_NONE)?;
    let no_read = D3D12_RANGE::default();
    let written = D3D12_RANGE { Begin: 0, End: size };
    let mut address: *mut c_void = ptr::null_mut();
    staging.Map(0, Some(&no_read), Some(&mut address))?;
    ptr::copy_nonoverlapping(values.as_ptr().cast::<u8>(), address.cast(), size);
    staging.Unmap(0, Some(&written));
    list.CopyBufferRegion(&default, 0, &staging, 0, size as u64);
    Ok((default, staging))
}

unsafe fn upload<T>(
    device: &ID3D12Device,
    list: &ID3D12GraphicsCommandList,
    values: &[T],
) -> Result<(ID3D12Resource, ID3D12Resource)> {
    let size = std::mem::size_of_val(values);
    let staging = buffer(device, size as u64, D3D12_HEAP_TYPE_UPLOAD,
                         D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE)?;
    let default = buffer(device, size as u64, D3D12_HEAP_TYPE_DEFAULT,
                         D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_NONE)?;
    let no_read = D3D12_RANGE::default();
    let written = D3D12_RANGE { Begin: 0, End: size };
    let mut address: *mut c_void = ptr::null_mut();
    staging.Map(0, Some(&no_read), Some(&mut address))?;
    ptr::copy_nonoverlapping(values.as_ptr().cast::<u8>(), address.cast(), size);
    staging.Unmap(0, Some(&written));
    list.CopyBufferRegion(&default, 0, &staging, 0, size as u64);
    transition(list, &default, D3D12_RESOURCE_STATE_COPY_DEST,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    Ok((default, staging))
}

unsafe fn pipeline(
    device: &ID3D12Device,
    signature: &ID3D12RootSignature,
    shader: &[u8],
) -> Result<ID3D12PipelineState> {
    let mut desc = D3D12_COMPUTE_PIPELINE_STATE_DESC {
        pRootSignature: ManuallyDrop::new(Some(signature.clone())),
        CS: D3D12_SHADER_BYTECODE {
            pShaderBytecode: shader.as_ptr().cast(),
            BytecodeLength: shader.len(),
        },
        ..Default::default()
    };
    let result = device.CreateComputePipelineState(&desc);
    ManuallyDrop::drop(&mut desc.pRootSignature);
    result
}

struct DevicePipelines {
    device: ID3D12Device,
    signature: ID3D12RootSignature,
    bin_count: ID3D12PipelineState,
    bin_fill: ID3D12PipelineState,
    draw: ID3D12PipelineState,
    scanline: ID3D12PipelineState,
    ink_pipeline: OnceLock<Result<ID3D12PipelineState>>,
    advanced: OnceLock<Result<ID3D12PipelineState>>,
    init_dispatch: ID3D12PipelineState,
    dispatch_signature: ID3D12CommandSignature,
    adapter: String,
}

impl DevicePipelines {
    unsafe fn new(adapter_luid: Option<LUID>) -> Result<Self> {
        let (device, adapter) = if let Some(shared) = adapter_luid.and_then(shared_device_for) {
            (shared.device.clone(), String::new())
        } else {
            create_device(adapter_luid)?
        };
        Self::from_device(device, adapter)
    }

    unsafe fn from_device(device: ID3D12Device, adapter: String) -> Result<Self> {
        let signature = device.CreateRootSignature(0, SIGNATURE)?;
        let bin_count = pipeline(&device, &signature, BIN_COUNT)?;
        let bin_fill = pipeline(&device, &signature, BIN_FILL)?;
        let draw = pipeline(&device, &signature, DRAW)?;
        let scanline = pipeline(&device, &signature, include_bytes!(concat!(env!("OUT_DIR"), "/DrawScanlines.bin")))?;
        let init_dispatch = pipeline(&device, &signature, include_bytes!(concat!(env!("OUT_DIR"), "/InitDispatch.bin")))?;
        let argument = D3D12_INDIRECT_ARGUMENT_DESC {
            Type: D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH, ..Default::default()
        };
        let mut dispatch_signature = None;
        device.CreateCommandSignature(&D3D12_COMMAND_SIGNATURE_DESC {
            ByteStride: 12, NumArgumentDescs: 1, pArgumentDescs: &argument, NodeMask: 0,
        }, None, &mut dispatch_signature)?;
        let dispatch_signature = dispatch_signature.ok_or_else(|| Error::from(E_FAIL))?;
        Ok(Self { device, signature, bin_count, bin_fill, draw, scanline, advanced: OnceLock::new(), ink_pipeline: OnceLock::new(),
                  init_dispatch, dispatch_signature, adapter })
    }
}

struct ScratchDevice {
    device: ID3D12Device,
    signature: ID3D12RootSignature,
    checksum: ID3D12PipelineState,
}

static SCRATCH_DEVICES: LazyLock<Mutex<Vec<Arc<ScratchDevice>>>> = LazyLock::new(|| Mutex::new(Vec::new()));

fn scratch_device(luid: LUID) -> Option<Arc<ScratchDevice>> {
    SCRATCH_DEVICES.try_lock().ok()?.iter()
        .find(|entry| unsafe { entry.device.GetAdapterLuid() == luid })
        .map(Arc::clone)
}

pub fn storage_ready(luid: LUID) -> bool {
    scratch::ready_adapter(luid) && scratch_device(luid).is_some()
}

unsafe fn prepare_storage(adapter: LUID) -> Result<()> {
    let device = if let Some(shared) = shared_device_for(adapter) {
        shared.device.clone()
    } else {
        create_device(Some(adapter))?.0
    };
    prepare_storage_with_device(adapter, device)
}

unsafe fn prepare_storage_with_device(adapter: LUID, device: ID3D12Device) -> Result<()> {
    if storage_ready(adapter) {
        return Ok(());
    }
    if !scratch::probe(&device) { return Err(Error::from(E_FAIL)); }
    let signature = device.CreateRootSignature(0, include_bytes!(concat!(env!("OUT_DIR"), "/ScratchSignature.bin")))?;
    let checksum = pipeline(&device, &signature, include_bytes!(concat!(env!("OUT_DIR"), "/ScratchChecksum.bin")))?;
    let mut ready = SCRATCH_DEVICES.lock().map_err(|_| Error::from(E_FAIL))?;
    if !ready.iter().any(|entry| entry.device.GetAdapterLuid() == adapter) {
        ready.push(Arc::new(ScratchDevice { device, signature, checksum }));
    }
    Ok(())
}

pub unsafe fn probe_storage() -> bool {
    if !cfg!(leaflet_direct_storage) || std::env::var_os("LEAFLET_DIRECT_STORAGE").as_deref() == Some(std::ffi::OsStr::new("0")) {
        return false;
    }
    use windows::Win32::System::Com::{CoInitializeEx, CoUninitialize, COINIT_MULTITHREADED};
    let initialized = CoInitializeEx(None, COINIT_MULTITHREADED).is_ok();
    let mut available = false;
    if let Ok(factory) = CreateDXGIFactory2::<IDXGIFactory6>(DXGI_CREATE_FACTORY_FLAGS(0)) {
        for index in 0.. {
            let Ok(adapter) = factory.EnumAdapters1(index) else { break; };
            let Ok(desc) = adapter.GetDesc1() else { continue; };
            if desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE.0 as u32 == 0 {
                available |= storage_ready(desc.AdapterLuid) || prepare_storage(desc.AdapterLuid).is_ok();
            }
        }
    }
    if initialized { CoUninitialize(); }
    available
}

unsafe fn load_scratch(scratch: &ScratchDevice, queue: &mut Queue, entry: Entry) -> Result<Option<ID3D12Resource>> {
    let device = &scratch.device;
    let payload = buffer(device, entry.size.into(), D3D12_HEAP_TYPE_DEFAULT,
                         D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_NONE)?;
    if !entry.load(device, &payload) { return Ok(None); }

    const PARTIAL_BYTES: u64 = 64 * 4;
    let partial = buffer(device, PARTIAL_BYTES, D3D12_HEAP_TYPE_DEFAULT,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)?;
    let result = buffer(device, PARTIAL_BYTES, D3D12_HEAP_TYPE_READBACK,
        D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_NONE)?;
    let list = &queue.list;
    transition(list, &payload, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    list.SetComputeRootSignature(&scratch.signature);
    list.SetPipelineState(&scratch.checksum);
    list.SetComputeRoot32BitConstant(0, entry.size / 4, 0);
    list.SetComputeRootShaderResourceView(1, payload.GetGPUVirtualAddress());
    list.SetComputeRootUnorderedAccessView(2, partial.GetGPUVirtualAddress());
    list.Dispatch(64, 1, 1);
    transition(list, &partial, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list.CopyBufferRegion(&result, 0, &partial, 0, PARTIAL_BYTES);
    queue.submit()?;
    queue.wait()?;
    let mut address = ptr::null_mut();
    result.Map(0, Some(&D3D12_RANGE { Begin: 0, End: PARTIAL_BYTES as usize }), Some(&mut address))?;
    let checksum = slice::from_raw_parts(address.cast::<u32>(), 64).iter().fold(0, |sum, part| sum ^ part);
    result.Unmap(0, Some(&D3D12_RANGE::default()));
    queue.reset()?;
    if checksum != entry.checksum { return Ok(None); }
    entry.used();
    Ok(Some(payload))
}

pub unsafe fn load_raster(cache: &Cache, key: scratch::Key, adapter: LUID,
                          width: u32, height: u32, shared: HANDLE) -> Result<bool> {
    let Some(scratch) = scratch_device(adapter) else { return Ok(false); };
    let device = &scratch.device;
    let Some(entry) = cache.read(key) else { return Ok(false); };
    let pitch = (width * 4).next_multiple_of(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
    if entry.metadata != raster_metadata(width, height) || entry.size != pitch * height { return Ok(false); }
    let mut texture: Option<ID3D12Resource> = None;
    device.OpenSharedHandle(shared, &mut texture)?;
    let texture = texture.ok_or_else(|| Error::from(E_FAIL))?;
    let desc = texture.GetDesc();
    if desc.Width != width.into() || desc.Height != height || desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM {
        return Ok(false);
    }
    let mut queue = Queue::new(device)?;
    let Some(payload) = load_scratch(&scratch, &mut queue, entry)? else { return Ok(false); };
    transition(&queue.list, &payload, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    copy_to_shared(&queue.list, &texture, &payload, width, height, pitch);
    queue.submit()?;
    queue.wait()?;
    scratch::record_hit(true);
    Ok(true)
}

pub unsafe fn load_raster_direct(
    cache: &Cache,
    key: scratch::Key,
    adapter: LUID,
    width: u32,
    height: u32,
    texture: &ID3D12Resource,
    wait_graphics_fence: Option<&ID3D12Fence>,
    wait_graphics_value: u64,
) -> Result<Option<u64>> {
    let Some(shared) = shared_device_for(adapter) else { return Ok(None); };
    let Some(scratch) = scratch_device(adapter) else { return Ok(None); };
    if scratch.device.as_raw() != shared.device.as_raw() { return Ok(None); }
    let Some(entry) = cache.read(key) else { return Ok(None); };
    let pitch = (width * 4).next_multiple_of(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
    if entry.metadata != raster_metadata(width, height) || entry.size != pitch * height {
        return Ok(None);
    }
    let desc = texture.GetDesc();
    if desc.Width != width.into() || desc.Height != height || desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM {
        return Ok(None);
    }
    let mut queue = Queue::new(&scratch.device)?;
    let Some(payload) = load_scratch(&scratch, &mut queue, entry)? else { return Ok(None); };
    transition(&queue.list, &payload, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    queue.submit()?;
    queue.wait()?;
    drop(queue);

    // Copy payload -> target texture asynchronously on the shared Copy Queue.
    let copy_allocator = shared.device.CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY)?;
    let copy_list: ID3D12GraphicsCommandList =
        shared.device.CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, &copy_allocator, None)?;
    copy_to_shared(&copy_list, texture, &payload, width, height, pitch);
    copy_list.Close()?;
    let cmd: ID3D12CommandList = copy_list.cast()?;

    let copy_serial = {
        let _guard = shared.copy_submit_lock.lock().map_err(|_| Error::from(E_FAIL))?;
        if let Some(gf) = wait_graphics_fence {
            if wait_graphics_value > 0 {
                shared.copy_queue.Wait(gf, wait_graphics_value)?;
            }
        }
        shared.copy_queue.ExecuteCommandLists(&[Some(cmd)]);
        let serial = shared.copy_serial.fetch_add(1, Ordering::SeqCst) + 1;
        shared.copy_queue.Signal(&shared.copy_fence, serial)?;
        serial
    };

    if let Ok(mut pending) = PENDING_RASTER_PAYLOADS.lock() {
        let completed = shared.copy_fence.GetCompletedValue();
        pending.retain(|(serial, _, _)| completed != u64::MAX && completed < *serial);
        pending.push((copy_serial, payload, copy_allocator));
    }
    scratch::record_hit(true);
    Ok(Some(copy_serial))
}

pub fn raster_metadata(width: u32, height: u32) -> Metadata {
    let mut metadata = [0; 32];
    metadata[..8].copy_from_slice(b"BGRA8D2D");
    metadata[8..12].copy_from_slice(&width.to_le_bytes());
    metadata[12..16].copy_from_slice(&height.to_le_bytes());
    metadata
}

unsafe fn copy_to_shared(list: &ID3D12GraphicsCommandList, texture: &ID3D12Resource,
                         source: &ID3D12Resource, width: u32, height: u32, row_pitch: u32) {
    transition(list, texture, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    let dst = D3D12_TEXTURE_COPY_LOCATION {
        pResource: ManuallyDrop::new(Some(ID3D12Resource::from_raw(texture.as_raw()))),
        Type: D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
        Anonymous: D3D12_TEXTURE_COPY_LOCATION_0 { SubresourceIndex: 0 },
    };
    let src = D3D12_TEXTURE_COPY_LOCATION {
        pResource: ManuallyDrop::new(Some(ID3D12Resource::from_raw(source.as_raw()))),
        Type: D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
        Anonymous: D3D12_TEXTURE_COPY_LOCATION_0 {
            PlacedFootprint: D3D12_PLACED_SUBRESOURCE_FOOTPRINT {
                Offset: 0,
                Footprint: D3D12_SUBRESOURCE_FOOTPRINT {
                    Format: DXGI_FORMAT_B8G8R8A8_UNORM, Width: width, Height: height, Depth: 1, RowPitch: row_pitch,
                },
            },
        },
    };
    list.CopyTextureRegion(&dst, 0, 0, 0, &src, None);
    transition(list, texture, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
}

struct CachedDevice {
    adapter: LUID,
    pipelines: Arc<DevicePipelines>,
}

// Keep immutable state for the most recently used display adapter. Each tile
// renderer still owns its queue, allocator and scene buffers.
static TILE_DEVICE: Mutex<Option<CachedDevice>> = Mutex::new(None);
static TILE_WARMUP: Mutex<(bool, Vec<LUID>)> = Mutex::new((false, Vec::new()));

pub fn prepare_tile_device(adapter: LUID) -> bool {
    if let Ok(cache) = TILE_DEVICE.try_lock() {
        if cache.as_ref().is_some_and(|cached| cached.adapter == adapter) {
            return true;
        }
    }
    let Ok(mut warmup) = TILE_WARMUP.try_lock() else { return false; };
    if warmup.0 || warmup.1.contains(&adapter) { return false; }
    warmup.0 = true;
    if std::thread::Builder::new().name("leaflet-dx12-warmup".into()).spawn(move || {
        let result = unsafe { renderer_pipelines(Some(adapter)) };
        if let Ok(mut warmup) = TILE_WARMUP.lock() {
            warmup.0 = false;
            if let Err(error) = result {
                // A device/driver failure should not start another thread per tile.
                warmup.1.push(adapter);
                if std::env::var_os("LEAFLET_DX12_TRACE").is_some() { eprintln!("DX12 warmup: {error}"); }
            }
        }
    }).is_err() {
        warmup.0 = false;
    }
    false
}

unsafe fn renderer_pipelines(adapter: Option<LUID>) -> Result<Arc<DevicePipelines>> {
    let Some(adapter) = adapter else { return Ok(Arc::new(DevicePipelines::new(None)?)); };
    let mut cache = TILE_DEVICE.lock().map_err(|_| Error::from(E_FAIL))?;
    if let Some(cached) = cache.as_ref() {
        let shared_matches = shared_device_for(adapter)
            .map_or(true, |shared| shared.device.as_raw() == cached.pipelines.device.as_raw());
        if cached.adapter == adapter && shared_matches &&
                cached.pipelines.device.GetDeviceRemovedReason().is_ok() {
            return Ok(Arc::clone(&cached.pipelines));
        }
    }
    let pipelines = Arc::new(DevicePipelines::new(Some(adapter))?);
    *cache = Some(CachedDevice { adapter, pipelines: Arc::clone(&pipelines) });
    Ok(pipelines)
}

fn compact_list_capacity(tiles: u64, command_count: u32) -> u32 {
    let exact = tiles.saturating_mul(u64::from(command_count));
    if exact <= 16_777_216 {
        exact.max(1) as u32
    } else {
        16_777_216
    }
}

const VECTOR_CACHE_VERSION: u32 = 4;

pub struct Renderer {
    pipelines: Arc<DevicePipelines>,
    queue: Option<Queue>,
    async_ring: Option<AsyncRing>,
    shared_target: Option<SharedTarget>,
    dispatch_args: ID3D12Resource,
    active_tiles: ID3D12Resource,
    tile_meta: ID3D12Resource,
    commands: ID3D12Resource,
    edges: ID3D12Resource,
    fill_blocks: ID3D12Resource,
    ink_page: bool,
    image_pixels: ID3D12Resource,
    vector_offsets: [u64; 3],
    lists: ID3D12Resource,
    list_capacity: u32,
    output: Option<ID3D12Resource>,
    pixels: Option<ID3D12Resource>,
    timestamps: ID3D12QueryHeap,
    query_readback: Option<ID3D12Resource>,
    width: u32,
    height: u32,
    row_pitch: u32,
    command_count: u32,
    fill_bounds: [f32; 4],
    indirect_override: Option<bool>,
    last_binning: Option<[u32; 5]>,
    allocated_bytes: u64,
}

impl Drop for Renderer {
    fn drop(&mut self) {
        if let Some(ring) = &mut self.async_ring {
            unsafe { ring.wait_all(); }
        } else if let Some(queue) = &self.queue {
            unsafe { let _ = queue.wait(); }
        }
        if self.allocated_bytes > 0 {
            DX12_VRAM_BYTES.fetch_sub(self.allocated_bytes, Ordering::Relaxed);
        }
    }
}

struct VectorLayout {
    lengths: [u32; 3],
    fill_bounds: [f32; 4],
    planned_mode: u32,
}

impl VectorLayout {
    fn command_count(&self) -> u32 { self.lengths[0] / std::mem::size_of::<DrawCommand>() as u32 }

    fn offsets(&self) -> [u64; 3] {
        let edges = u64::from(self.lengths[0]).next_multiple_of(16);
        [0, edges, edges + u64::from(self.lengths[1])]
    }

    fn from_entry(entry: &Entry) -> Option<Self> {
        let mut words = entry.metadata.chunks_exact(4).map(|v| u32::from_le_bytes(v.try_into().unwrap()));
        let lengths = std::array::from_fn(|_| words.next().unwrap());
        let fill_bounds = std::array::from_fn(|_| f32::from_bits(words.next().unwrap()));
        let packed_mode = words.next().unwrap();
        if (packed_mode >> 16) != VECTOR_CACHE_VERSION {
            return None;
        }
        let planned_mode = packed_mode & 0xFFFF;
        let layout = Self { lengths, fill_bounds, planned_mode };
        let count = layout.command_count();
        (count > 0 && count <= 262_144 && lengths[0] % 40 == 0 && lengths[1] > 0 &&
         lengths[1] % 16 == 0 && lengths[2] == count.div_ceil(32) * 16 &&
         fill_bounds.iter().all(|v| v.is_finite()) && (planned_mode <= 1 || planned_mode == 4) &&
         layout.offsets()[2] + u64::from(lengths[2]) == u64::from(entry.size)).then_some(layout)
    }

    fn metadata(&self) -> Metadata {
        let mut bytes = [0; 32];
        let packed_mode = (VECTOR_CACHE_VERSION << 16) | (self.planned_mode & 0xFFFF);
        for (dst, value) in bytes.chunks_exact_mut(4).zip(self.lengths.into_iter()
            .chain(self.fill_bounds.map(f32::to_bits)).chain([packed_mode])) {
            dst.copy_from_slice(&value.to_le_bytes());
        }
        bytes
    }
}

impl Renderer {
    pub unsafe fn new(scene: &Scene, width: u32, height: u32, adapter_luid: Option<LUID>) -> Result<Self> {
        Self::initialize(Some(scene), &[], None, width, height, adapter_luid).map(|(renderer, _)| renderer)
    }

    pub unsafe fn open(input: &[u8], cache: Option<&Cache>, width: u32, height: u32,
                       adapter: LUID) -> Result<(Self, u32)> {
        Self::initialize(None, input, cache, width, height, Some(adapter))
    }

    unsafe fn initialize(scene: Option<&Scene>, input: &[u8], cache: Option<&Cache>,
                         width: u32, height: u32, adapter_luid: Option<LUID>) -> Result<(Self, u32)> {
        if width == 0 || height == 0 || width > 2048 || height > 2048 {
            return Err(Error::new(E_FAIL, "Invalid experiment dimensions"));
        }
        let tiles = u64::from(width.div_ceil(TILE)) * u64::from(height.div_ceil(TILE));
        let pipelines = renderer_pipelines(adapter_luid)?;
        let device = &pipelines.device;
        let shared = adapter_luid.and_then(shared_device_for)
            .filter(|ctx| ctx.device.as_raw() == device.as_raw());
        let row_pitch = (width * 4).next_multiple_of(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
        let pixel_bytes = u64::from(row_pitch) * u64::from(height);
        let mut queue = if shared.is_none() { Some(Queue::new(device)?) } else { None };
        let cache = cache.and_then(|cache| scratch_device(device.GetAdapterLuid())
            .filter(|scratch| scratch.device.as_raw() == device.as_raw())
            .map(|scratch| (cache, scratch)))
            .and_then(|(cache, scratch)| scratch::digest(input).map(|key| (cache, key, scratch)));
        let mut from_disk = None;
        if let Some((cache, key, scratch)) = &cache {
            if let Some(entry) = cache.read(*key) {
                if let Some(layout) = VectorLayout::from_entry(&entry) {
                    let mut scratch_queue = match queue.take() {
                        Some(q) => q,
                        None => Queue::new(device)?,
                    };
                    match load_scratch(scratch, &mut scratch_queue, entry) {
                        Ok(Some(resource)) => {
                            scratch::record_hit(false);
                            from_disk = Some((resource, layout));
                        }
                        Ok(None) => (),
                        Err(_) => scratch_queue = Queue::new(device)?,
                    }
                    if shared.is_some() {
                        let _ = scratch_queue.list.Close();
                    } else {
                        queue = Some(scratch_queue);
                    }
                }
            }
        }
        let mut staging: Option<Vec<ID3D12Resource>> = None;
        let mut async_ring = None;
        let (commands, edges, fill_blocks, image_pixels, image_bytes, vector_offsets, layout) = if let Some((resource, layout)) = from_disk {
            let offsets = layout.offsets();
            if let Some(ctx) = &shared {
                let mut ring = AsyncRing::new(Arc::clone(ctx), pixel_bytes)?;
                let copy_slot = &mut ring.copy_slots[0];
                copy_slot.allocator.Reset()?;
                copy_slot.list.Reset(&copy_slot.allocator, None)?;
                let (image_pixels, image_staging) = upload_copy_common(device, &copy_slot.list, &[0u32])?;
                copy_slot.pending_staging.push(image_staging);
                copy_slot.list.Close()?;
                let upload_serial = {
                    let _guard = ring.shared.copy_submit_lock.lock().map_err(|_| Error::from(E_FAIL))?;
                    ring.shared.copy_queue.ExecuteCommandLists(&[Some(copy_slot.command.clone())]);
                    let serial = ring.shared.copy_serial.fetch_add(1, Ordering::SeqCst) + 1;
                    ring.shared.copy_queue.Signal(&ring.shared.copy_fence, serial)?;
                    serial
                };
                copy_slot.copy_serial = upload_serial;
                ring.upload_copy_serial = upload_serial;
                async_ring = Some(ring);
                (resource.clone(), resource.clone(), resource, image_pixels, 4u64, offsets, layout)
            } else {
                let q = queue.as_ref().unwrap();
                let (image_pixels, image_staging) = upload(device, &q.list, &[0u32])?;
                staging = Some(vec![image_staging]);
                (resource.clone(), resource.clone(), resource, image_pixels, 4u64, offsets, layout)
            }
        } else {
            let decoded;
            let scene = match scene {
                Some(scene) => scene,
                None => {
                    decoded = Scene::decode(input).map_err(|message| Error::new(E_FAIL, message))?;
                    &decoded
                }
            };
            let bounds = scene.fill_block_bounds();
            let layout = VectorLayout {
                lengths: [std::mem::size_of_val(scene.commands.as_slice()) as u32,
                          std::mem::size_of_val(scene.edges.as_slice()) as u32,
                          std::mem::size_of_val(bounds.as_slice()) as u32],
                fill_bounds: scene.fill_bounds(), planned_mode: scene.sample_mode(),
            };
            let img_bytes = std::mem::size_of_val(scene.image_pixels.as_slice()) as u64;
            if let Some((cache, key, _)) = cache {
                if scene.image_pixels.len() <= 1 {
                    let offsets = layout.offsets();
                    let size = offsets[2] as usize + layout.lengths[2] as usize;
                    if size <= scratch::MAX_ENTRY {
                        let mut bytes = vec![0; size];
                        for (source, offset, length) in [scene.commands.as_ptr().cast(), scene.edges.as_ptr().cast(),
                                                        bounds.as_ptr().cast()].into_iter().zip(offsets).zip(layout.lengths)
                            .map(|((source, offset), length)| (source, offset as usize, length as usize)) {
                            bytes[offset..offset + length].copy_from_slice(slice::from_raw_parts(source, length));
                        }
                        cache.store(key, layout.metadata(), bytes);
                    }
                }
            }
            if let Some(ctx) = &shared {
                let mut ring = AsyncRing::new(Arc::clone(ctx), pixel_bytes)?;
                let copy_slot = &mut ring.copy_slots[0];
                copy_slot.allocator.Reset()?;
                copy_slot.list.Reset(&copy_slot.allocator, None)?;
                let (commands, commands_staging) = upload_copy_common(device, &copy_slot.list, &scene.commands)?;
                let (edges, edges_staging) = upload_copy_common(device, &copy_slot.list, &scene.edges)?;
                let (fill_blocks, blocks_staging) = upload_copy_common(device, &copy_slot.list, &bounds)?;
                let (image_pixels, image_staging) = upload_copy_common(device, &copy_slot.list, &scene.image_pixels)?;
                copy_slot.pending_staging.extend([commands_staging, edges_staging, blocks_staging, image_staging]);
                copy_slot.list.Close()?;
                let upload_serial = {
                    let _guard = ring.shared.copy_submit_lock.lock().map_err(|_| Error::from(E_FAIL))?;
                    ring.shared.copy_queue.ExecuteCommandLists(&[Some(copy_slot.command.clone())]);
                    let serial = ring.shared.copy_serial.fetch_add(1, Ordering::SeqCst) + 1;
                    ring.shared.copy_queue.Signal(&ring.shared.copy_fence, serial)?;
                    serial
                };
                copy_slot.copy_serial = upload_serial;
                ring.upload_copy_serial = upload_serial;
                async_ring = Some(ring);
                (commands, edges, fill_blocks, image_pixels, img_bytes, [0; 3], layout)
            } else {
                let q = queue.as_ref().unwrap();
                let (commands, commands_staging) = upload(device, &q.list, &scene.commands)?;
                let (edges, edges_staging) = upload(device, &q.list, &scene.edges)?;
                let (fill_blocks, blocks_staging) = upload(device, &q.list, &bounds)?;
                let (image_pixels, image_staging) = upload(device, &q.list, &scene.image_pixels)?;
                staging = Some(vec![commands_staging, edges_staging, blocks_staging, image_staging]);
                (commands, edges, fill_blocks, image_pixels, img_bytes, [0; 3], layout)
            }
        };
        let list_capacity = compact_list_capacity(tiles, layout.command_count());
        let list_bytes = u64::from(list_capacity) * 4;
        let meta_bytes = tiles * 8;
        let uav = |bytes| buffer(device, bytes, D3D12_HEAP_TYPE_DEFAULT,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        let readback = |bytes| buffer(device, bytes, D3D12_HEAP_TYPE_READBACK,
            D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_NONE);
        let lists = uav(list_bytes)?;
        let tile_meta = uav(meta_bytes)?;
        let dispatch_args = uav(20)?;
        let active_tiles = uav(tiles * 4)?;
        let (output, pixels, query_readback) = if async_ring.is_some() {
            (None, None, None)
        } else {
            (Some(uav(pixel_bytes)?), Some(readback(pixel_bytes)?), Some(readback(24)?))
        };
        let mut timestamps = None;
        device.CreateQueryHeap(&D3D12_QUERY_HEAP_DESC {
            Type: D3D12_QUERY_HEAP_TYPE_TIMESTAMP, Count: 3, NodeMask: 0,
        }, &mut timestamps)?;
        let timestamps = timestamps.ok_or_else(|| Error::from(E_FAIL))?;
        if let Some(q) = queue.as_mut() {
            if staging.is_some() {
                q.submit()?;
                q.wait()?;
            } else {
                q.list.Close()?;
            }
        }
        drop(staging);
        let output_slots = if async_ring.is_some() { RING_SLOTS as u64 } else { 1 };
        let allocated_bytes = u64::from(layout.lengths[0])
            + u64::from(layout.lengths[1])
            + u64::from(layout.lengths[2])
            + image_bytes
            + list_bytes + meta_bytes + 20 + tiles * 4 + output_slots * pixel_bytes;
        DX12_VRAM_BYTES.fetch_add(allocated_bytes, Ordering::Relaxed);
        Ok((Self {
            pipelines, queue, async_ring, shared_target: None,
            ink_page: scene.is_some_and(|s| s.ink_page) || input.get(3).is_some_and(|b| b & 128 != 0),
            dispatch_args, active_tiles, tile_meta, commands, edges, fill_blocks, image_pixels,
            vector_offsets, lists, list_capacity, output, pixels, timestamps,
            query_readback, width, height, row_pitch, command_count: layout.command_count(),
            fill_bounds: layout.fill_bounds,
            indirect_override: std::env::var("LEAFLET_BENCH_INDIRECT").ok().map(|value| value == "1"),
            last_binning: None,
            allocated_bytes,
        }, layout.planned_mode))
    }

    pub fn adapter_name(&self) -> &str { &self.pipelines.adapter }

    fn plan_frame(&self, zoom: f32, origin: [f32; 2], background: u32,
                  sample_compositing: u32) -> (u32, u32, bool, [u32; 5], bool, [u32; 18]) {
        let tiles_x = self.width.div_ceil(TILE);
        let tiles_y = self.height.div_ceil(TILE);
        let [left, top, right, bottom] = self.fill_bounds;
        let visible = |lo: f32, hi: f32, offset: f32, size: u32| {
            let project = |x: f32| ((x - offset) * zoom).clamp(0., size as f32);
            (project(hi) - project(lo)).max(0.)
        };
        let coverage = visible(left, right, origin[0], self.width)
            * visible(top, bottom, origin[1], self.height);
        let _ = coverage;
        let indirect = tiles_x * tiles_y < 65536 && self.indirect_override.unwrap_or(true);
        // The scene and extent are immutable for this renderer. Indirect bins
        // also paint the empty tiles, so their cached state includes the paper color.
        let binning = [zoom.to_bits(), origin[0].to_bits(), origin[1].to_bits(),
                       u32::from(indirect), if indirect { background } else { 0 }];
        let rebuild = self.last_binning != Some(binning);
        let inv = 1.0f32 / zoom;
        let constants = [
            self.width, self.height, 0, self.command_count, tiles_x,
            zoom.to_bits(), origin[0].to_bits(), origin[1].to_bits(), background,
            sample_compositing,
            u32::from(indirect),
            self.row_pitch / 4,
            self.list_capacity,
            inv.to_bits(),
            0.0f32.to_bits(),
            0.0f32.to_bits(),
            inv.to_bits(),
            0,
        ];
        (tiles_x, tiles_y, indirect, binning, rebuild, constants)
    }

    unsafe fn record_compute_dispatch(
        pipelines: &DevicePipelines,
        commands: &ID3D12Resource,
        edges: &ID3D12Resource,
        fill_blocks: &ID3D12Resource,
        ink_page: bool,
        image_pixels: &ID3D12Resource,
        vector_offsets: [u64; 3],
        lists: &ID3D12Resource,
        dispatch_args: &ID3D12Resource,
        active_tiles: &ID3D12Resource,
        tile_meta: &ID3D12Resource,
        timestamps: &ID3D12QueryHeap,
        list: &ID3D12GraphicsCommandList,
        output_uav: u64,
        constants: &[u32; 18],
        tiles_x: u32,
        tiles_y: u32,
        indirect: bool,
        rebuild: bool,
        sample_compositing: u32,
    ) -> Result<()> {
        list.SetComputeRootSignature(&pipelines.signature);
        list.SetComputeRoot32BitConstants(0, constants.len() as u32, constants.as_ptr().cast(), 0);
        list.SetComputeRootShaderResourceView(1, commands.GetGPUVirtualAddress() + vector_offsets[0]);
        list.SetComputeRootShaderResourceView(2, edges.GetGPUVirtualAddress() + vector_offsets[1]);
        list.SetComputeRootUnorderedAccessView(3, lists.GetGPUVirtualAddress());
        list.SetComputeRootUnorderedAccessView(4, output_uav);
        list.SetComputeRootUnorderedAccessView(5, dispatch_args.GetGPUVirtualAddress());
        list.SetComputeRootUnorderedAccessView(6, active_tiles.GetGPUVirtualAddress());
        list.SetComputeRootShaderResourceView(7, fill_blocks.GetGPUVirtualAddress() + vector_offsets[2]);
        list.SetComputeRootUnorderedAccessView(8, tile_meta.GetGPUVirtualAddress());
        list.SetComputeRootShaderResourceView(9, image_pixels.GetGPUVirtualAddress());
        let barrier = D3D12_RESOURCE_BARRIER {
            Type: D3D12_RESOURCE_BARRIER_TYPE_UAV,
            Flags: D3D12_RESOURCE_BARRIER_FLAG_NONE,
            Anonymous: D3D12_RESOURCE_BARRIER_0 {
                UAV: ManuallyDrop::new(D3D12_RESOURCE_UAV_BARRIER::default()),
            },
        };
        list.ResourceBarrier(std::slice::from_ref(&barrier));
        list.EndQuery(timestamps, D3D12_QUERY_TYPE_TIMESTAMP, 0);
        if rebuild {
            list.SetPipelineState(&pipelines.init_dispatch);
            list.Dispatch(1, 1, 1);
            list.ResourceBarrier(std::slice::from_ref(&barrier));
            list.SetPipelineState(&pipelines.bin_count);
            list.Dispatch(tiles_x.div_ceil(8), tiles_y.div_ceil(8), 1);
            list.ResourceBarrier(std::slice::from_ref(&barrier));
            list.SetPipelineState(&pipelines.bin_fill);
            list.Dispatch(tiles_x.div_ceil(8), tiles_y.div_ceil(8), 1);
            list.ResourceBarrier(std::slice::from_ref(&barrier));
        }
        if indirect {
            transition(list, dispatch_args, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                       D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        }
        list.EndQuery(timestamps, D3D12_QUERY_TYPE_TIMESTAMP, 1);
        let draw = match sample_compositing {
            2 => &pipelines.scanline,
            _ if ink_page => pipelines.ink_pipeline.get_or_init(|| pipeline(
                &pipelines.device, &pipelines.signature,
                include_bytes!(concat!(env!("OUT_DIR"), "/DrawInkTiles.bin")),
            )).as_ref().map_err(|error| Error::from(error.code()))?,
            4 => pipelines.advanced.get_or_init(|| pipeline(
                &pipelines.device, &pipelines.signature,
                include_bytes!(concat!(env!("OUT_DIR"), "/DrawAdvancedTiles.bin")),
            )).as_ref().map_err(|error| Error::from(error.code()))?,
            _ => &pipelines.draw,
        };
        list.SetPipelineState(draw);
        if indirect {
            list.ExecuteIndirect(&pipelines.dispatch_signature, 1, dispatch_args, 0, None, 0);
            transition(list, dispatch_args, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        } else {
            list.Dispatch(tiles_x, tiles_y, 1);
        }
        list.EndQuery(timestamps, D3D12_QUERY_TYPE_TIMESTAMP, 2);
        Ok(())
    }

    pub unsafe fn render_direct(
        &mut self,
        zoom: f32,
        origin: [f32; 2],
        background: u32,
        sample_compositing: u32,
        texture: &ID3D12Resource,
        wait_graphics_fence: Option<&ID3D12Fence>,
        wait_graphics_value: u64,
    ) -> Result<u64> {
        let desc = texture.GetDesc();
        if desc.Width != self.width.into() || desc.Height != self.height ||
                desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM {
            return Err(Error::from(E_FAIL));
        }
        let (tiles_x, tiles_y, indirect, binning, _rebuild, constants) =
            self.plan_frame(zoom, origin, background, sample_compositing);
        let capture = crate::profile::capture();
        let ring = self.async_ring.as_mut().ok_or_else(|| Error::from(E_FAIL))?;
        let slot_idx = ring.ring_index % RING_SLOTS;
        ring.ring_index = ring.ring_index.wrapping_add(1);

        let compute_slot = &mut ring.compute_slots[slot_idx];
        wait_fence_value(&ring.shared.compute_fence, compute_slot.compute_serial, ring.fence_event.0)?;
        wait_fence_value(&ring.shared.copy_fence, compute_slot.copy_serial, ring.fence_event.0)?;
        harvest_slot(&ring.shared, compute_slot);

        let copy_slot = &mut ring.copy_slots[slot_idx];
        wait_fence_value(&ring.shared.copy_fence, copy_slot.copy_serial, ring.fence_event.0)?;
        copy_slot.pending_staging.clear();

        // Record compute pass onto Compute Queue command list.
        compute_slot.allocator.Reset()?;
        compute_slot.list.Reset(&compute_slot.allocator, None)?;
        transition(&compute_slot.list, &compute_slot.output,
                   D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        Self::record_compute_dispatch(
            &self.pipelines,
            &self.commands,
            &self.edges,
            &self.fill_blocks,
            self.ink_page, &self.image_pixels,
            self.vector_offsets,
            &self.lists,
            &self.dispatch_args,
            &self.active_tiles,
            &self.tile_meta,
            &self.timestamps,
            &compute_slot.list,
            compute_slot.output.GetGPUVirtualAddress(),
            &constants,
            tiles_x,
            tiles_y,
            indirect,
            true,
            sample_compositing,
        )?;
        transition(&compute_slot.list, &compute_slot.output,
                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
        if capture & 1 != 0 {
            compute_slot.list.ResolveQueryData(
                &self.timestamps, D3D12_QUERY_TYPE_TIMESTAMP, 0, 3, &compute_slot.query_readback, 0);
        }
        compute_slot.list.Close()?;

        let compute_serial = {
            let _guard = ring.shared.compute_submit_lock.lock().map_err(|_| Error::from(E_FAIL))?;
            if ring.upload_copy_serial > 0 {
                ring.shared.compute_queue.Wait(&ring.shared.copy_fence, ring.upload_copy_serial)?;
                ring.upload_copy_serial = 0;
            }
            ring.shared.compute_queue.ExecuteCommandLists(&[Some(compute_slot.command.clone())]);
            let serial = ring.shared.compute_serial.fetch_add(1, Ordering::SeqCst) + 1;
            ring.shared.compute_queue.Signal(&ring.shared.compute_fence, serial)?;
            serial
        };

        // Record CopyQueue copy from output UAV buffer -> pooled wrapped ID3D12Resource texture.
        copy_slot.allocator.Reset()?;
        copy_slot.list.Reset(&copy_slot.allocator, None)?;
        copy_to_shared(&copy_slot.list, texture, &compute_slot.output, self.width, self.height, self.row_pitch);
        copy_slot.list.Close()?;

        let copy_serial = {
            let _guard = ring.shared.copy_submit_lock.lock().map_err(|_| Error::from(E_FAIL))?;
            ring.shared.copy_queue.Wait(&ring.shared.compute_fence, compute_serial)?;
            if let Some(gf) = wait_graphics_fence {
                if wait_graphics_value > 0 {
                    ring.shared.copy_queue.Wait(gf, wait_graphics_value)?;
                }
            }
            ring.shared.copy_queue.ExecuteCommandLists(&[Some(copy_slot.command.clone())]);
            let serial = ring.shared.copy_serial.fetch_add(1, Ordering::SeqCst) + 1;
            ring.shared.copy_queue.Signal(&ring.shared.copy_fence, serial)?;
            serial
        };

        compute_slot.compute_serial = compute_serial;
        compute_slot.copy_serial = copy_serial;
        compute_slot.capture_token = capture;
        copy_slot.copy_serial = copy_serial;
        self.last_binning = Some(binning);
        Ok(copy_serial)
    }

    pub unsafe fn render(
        &mut self,
        zoom: f32,
        origin: [f32; 2],
        background: u32,
        sample_compositing: u32,
        output: &mut [u8],
        hybrid: bool,
    ) -> Result<Timings> {
        self.render_frame(zoom, origin, background, sample_compositing, output, hybrid, None)
    }

    pub unsafe fn render_shared(&mut self, zoom: f32, origin: [f32; 2],
                                background: u32, sample_compositing: u32, shared: HANDLE) -> Result<()> {
        let mut texture: Option<ID3D12Resource> = None;
        self.pipelines.device.OpenSharedHandle(shared, &mut texture)?;
        let texture = texture.ok_or_else(|| Error::from(E_FAIL))?;
        let desc = texture.GetDesc();
        if desc.Width != self.width.into() || desc.Height != self.height ||
                desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM {
            return Err(Error::from(E_FAIL));
        }
        self.render_frame(zoom, origin, background, sample_compositing, &mut [], false, Some(&texture))?;
        Ok(())
    }

    unsafe fn render_frame(
        &mut self,
        zoom: f32,
        origin: [f32; 2],
        background: u32,
        sample_compositing: u32,
        output: &mut [u8],
        hybrid: bool,
        shared: Option<&ID3D12Resource>,
    ) -> Result<Timings> {
        let capture = crate::profile::capture();
        let began = Instant::now();
        let (tiles_x, tiles_y, indirect, binning, rebuild, constants) =
            self.plan_frame(zoom, origin, background, sample_compositing);
        let queue_ref = self.queue.as_ref().ok_or_else(|| Error::from(E_FAIL))?;
        let output_res = self.output.as_ref().ok_or_else(|| Error::from(E_FAIL))?;
        let pixels_res = self.pixels.as_ref().ok_or_else(|| Error::from(E_FAIL))?;
        let query_res = self.query_readback.as_ref().ok_or_else(|| Error::from(E_FAIL))?;
        if hybrid && self.shared_target.is_none() {
            self.shared_target = Some(SharedTarget::new(&self.pipelines.device, &queue_ref.direct,
                self.width, self.height, self.row_pitch)?);
        }
        let target = self.shared_target.as_ref().filter(|_| hybrid);
        queue_ref.reset()?;
        Self::record_compute_dispatch(
            &self.pipelines,
            &self.commands,
            &self.edges,
            &self.fill_blocks,
            self.ink_page, &self.image_pixels,
            self.vector_offsets,
            &self.lists,
            &self.dispatch_args,
            &self.active_tiles,
            &self.tile_meta,
            &self.timestamps,
            &queue_ref.list,
            output_res.GetGPUVirtualAddress(),
            &constants,
            tiles_x,
            tiles_y,
            indirect,
            rebuild,
            sample_compositing,
        )?;
        let list = &queue_ref.list;
        transition(list, output_res, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                   D3D12_RESOURCE_STATE_COPY_SOURCE);
        let pixel_bytes = u64::from(self.row_pitch) * u64::from(self.height);
        if let Some(texture) = shared {
            copy_to_shared(list, texture, output_res, self.width, self.height, self.row_pitch);
        } else if let Some(target) = target {
            target.upload_pixels(list, output_res);
            transition(list, target.texture(), D3D12_RESOURCE_STATE_COPY_DEST,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
        } else {
            list.CopyBufferRegion(pixels_res, 0, output_res, 0, pixel_bytes);
        }
        transition(list, output_res, D3D12_RESOURCE_STATE_COPY_SOURCE,
                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        list.ResolveQueryData(&self.timestamps, D3D12_QUERY_TYPE_TIMESTAMP, 0, 3,
                              query_res, 0);
        let queue_mut = self.queue.as_mut().unwrap();
        queue_mut.submit()?;
        if let Some(target) = target {
            // Flush D2D to the same direct queue, ordered behind compute.
            // Read back only the final texture so the benchmark can check pixels.
            let overlay = target.draw_marker();
            queue_mut.list.Reset(&queue_mut.allocator, None)?;
            target.read_pixels(&queue_mut.list, pixels_res);
            transition(&queue_mut.list, target.texture(), D3D12_RESOURCE_STATE_COPY_SOURCE,
                       D3D12_RESOURCE_STATE_COPY_DEST);
            queue_mut.submit()?;
            if let Err(error) = overlay {
                queue_mut.wait()?;
                return Err(error);
            }
        }
        let submit_ms = began.elapsed().as_secs_f64() * 1000.;
        queue_mut.wait()?;
        self.last_binning = Some(binning);
        let completed_ms = began.elapsed().as_secs_f64() * 1000.;
        if shared.is_some() {
            if capture & 1 != 0 {
                let mut mapped = ptr::null_mut();
                if query_res.Map(0, Some(&D3D12_RANGE { Begin: 0, End: 24 }), Some(&mut mapped)).is_ok() {
                    let ticks = mapped.cast::<[u64; 3]>().read();
                    query_res.Unmap(0, Some(&D3D12_RANGE::default()));
                    crate::profile::record(capture, &queue_mut.direct, queue_mut.frequency, ticks);
                }
            }
            return Ok(Timings { submit_ms, completed_ms, bin_gpu_ms: 0., draw_gpu_ms: 0. });
        }

        let writes = D3D12_RANGE::default();
        let mut mapped = ptr::null_mut();
        pixels_res.Map(0, Some(&D3D12_RANGE { Begin: 0, End: pixel_bytes as usize }), Some(&mut mapped))?;
        let bytes = slice::from_raw_parts(mapped.cast(), pixel_bytes as usize);
        let row_bytes = self.width as usize * 4;
        for (dst, src) in output.chunks_exact_mut(row_bytes).zip(bytes.chunks_exact(self.row_pitch as usize)) {
            dst.copy_from_slice(&src[..row_bytes]);
        }
        pixels_res.Unmap(0, Some(&writes));
        query_res.Map(0, Some(&D3D12_RANGE { Begin: 0, End: 24 }), Some(&mut mapped))?;
        let times = slice::from_raw_parts(mapped.cast::<u64>(), 3);
        let bin_gpu_ms = times[1].saturating_sub(times[0]) as f64 * 1000. / queue_mut.frequency;
        let draw_gpu_ms = times[2].saturating_sub(times[1]) as f64 * 1000. / queue_mut.frequency;
        query_res.Unmap(0, Some(&writes));
        Ok(Timings { submit_ms, completed_ms, bin_gpu_ms, draw_gpu_ms })
    }
}

struct PageScratch {
    max_tiles: u64,
    max_pixel_bytes: u64,
    list_capacity: u32,
    tile_meta: ID3D12Resource,
    lists: ID3D12Resource,
    dispatch_args: ID3D12Resource,
    active_tiles: ID3D12Resource,
    async_ring: AsyncRing,
    scratch_bytes: u64,
}

pub struct PageRenderer {
    pipelines: Arc<DevicePipelines>,
    shared: Arc<SharedDeviceContext>,
    commands: ID3D12Resource,
    edges: ID3D12Resource,
    fill_blocks: ID3D12Resource,
    ink_page: bool,
    image_pixels: ID3D12Resource,
    vector_offsets: [u64; 3],
    command_count: u32,
    default_sample_mode: u32,
    cpu_scene: Option<Scene>,
    scene_bytes: u64,
    upload_copy_serial: u64,
    pending_upload_wait: u64,
    pending_upload: Option<(ID3D12CommandAllocator, Vec<ID3D12Resource>)>,
    timestamps: ID3D12QueryHeap,
    indirect_override: Option<bool>,
    scratch: Option<PageScratch>,
}

impl Drop for PageRenderer {
    fn drop(&mut self) {
        if self.pending_upload.is_some() && self.upload_copy_serial > 0 {
            if let Ok(evt) = unsafe { CreateEventW(None, false, false, PCWSTR::null()) } {
                let evt = Event(evt);
                unsafe { let _ = wait_fence_value(&self.shared.copy_fence, self.upload_copy_serial, evt.0); }
            }
            self.pending_upload = None;
        }
        if let Some(mut scratch) = self.scratch.take() {
            unsafe { scratch.async_ring.wait_all(); }
            if scratch.scratch_bytes > 0 {
                DX12_VRAM_BYTES.fetch_sub(scratch.scratch_bytes, Ordering::Relaxed);
            }
        }
        if self.scene_bytes > 0 {
            DX12_VRAM_BYTES.fetch_sub(self.scene_bytes, Ordering::Relaxed);
        }
    }
}

impl PageRenderer {
    pub unsafe fn open(input: &[u8], cache: Option<&Cache>, adapter: LUID) -> Result<Self> {
        let shared = shared_device_for(adapter).ok_or_else(|| Error::from(E_FAIL))?;
        let pipelines = renderer_pipelines(Some(adapter))?;
        if pipelines.device.as_raw() != shared.device.as_raw() {
            return Err(Error::from(E_FAIL));
        }
        let device = &pipelines.device;
        let cache = cache.and_then(|cache| scratch_device(adapter)
            .filter(|scratch| scratch.device.as_raw() == device.as_raw())
            .map(|scratch| (cache, scratch)))
            .and_then(|(cache, scratch)| scratch::digest(input).map(|key| (cache, key, scratch)));

        let mut from_disk = None;
        if let Some((cache, key, scratch)) = &cache {
            if let Some(entry) = cache.read(*key) {
                if let Some(layout) = VectorLayout::from_entry(&entry) {
                    if let Ok(mut scratch_queue) = Queue::new(device) {
                        if let Ok(Some(resource)) = load_scratch(scratch, &mut scratch_queue, entry) {
                            scratch::record_hit(false);
                            from_disk = Some((resource, layout));
                        }
                        let _ = scratch_queue.list.Close();
                    }
                }
            }
        }

        let (commands, edges, fill_blocks, image_pixels, image_bytes, vector_offsets, layout, cpu_scene, upload_copy_serial, pending_upload) =
            if let Some((resource, layout)) = from_disk {
                let offsets = layout.offsets();
                let k_alloc = device.CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY)?;
                let k_list: ID3D12GraphicsCommandList =
                    device.CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, &k_alloc, None)?;
                let (image_pixels, image_staging) = upload_copy_common(device, &k_list, &[0u32])?;
                k_list.Close()?;
                let k_cmd: ID3D12CommandList = k_list.cast()?;
                let serial = {
                    let _guard = shared.copy_submit_lock.lock().map_err(|_| Error::from(E_FAIL))?;
                    shared.copy_queue.ExecuteCommandLists(&[Some(k_cmd)]);
                    let serial = shared.copy_serial.fetch_add(1, Ordering::SeqCst) + 1;
                    shared.copy_queue.Signal(&shared.copy_fence, serial)?;
                    serial
                };
                (resource.clone(), resource.clone(), resource, image_pixels, 4u64, offsets, layout, None, serial,
                 Some((k_alloc, vec![image_staging])))
            } else {
                let mut scene = Scene::decode(input).map_err(|message| Error::new(E_FAIL, message))?;
                let bounds = scene.fill_block_bounds();
                let layout = VectorLayout {
                    lengths: [std::mem::size_of_val(scene.commands.as_slice()) as u32,
                              std::mem::size_of_val(scene.edges.as_slice()) as u32,
                              std::mem::size_of_val(bounds.as_slice()) as u32],
                    fill_bounds: scene.fill_bounds(),
                    planned_mode: scene.sample_mode(),
                };
                let img_bytes = std::mem::size_of_val(scene.image_pixels.as_slice()) as u64;
                if let Some((cache, key, _)) = cache {
                    if scene.image_pixels.len() <= 1 {
                        let offsets = layout.offsets();
                        let size = offsets[2] as usize + layout.lengths[2] as usize;
                        if size <= scratch::MAX_ENTRY {
                            let mut bytes = vec![0; size];
                            for (source, offset, length) in [
                                scene.commands.as_ptr().cast(),
                                scene.edges.as_ptr().cast(),
                                bounds.as_ptr().cast(),
                            ].into_iter().zip(offsets).zip(layout.lengths)
                                .map(|((source, offset), length)| (source, offset as usize, length as usize)) {
                                bytes[offset..offset + length].copy_from_slice(slice::from_raw_parts(source, length));
                            }
                            cache.store(key, layout.metadata(), bytes);
                        }
                    }
                }
                let k_alloc = device.CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY)?;
                let k_list: ID3D12GraphicsCommandList =
                    device.CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, &k_alloc, None)?;
                let (commands, commands_staging) = upload_copy_common(device, &k_list, &scene.commands)?;
                let (edges, edges_staging) = upload_copy_common(device, &k_list, &scene.edges)?;
                let (fill_blocks, blocks_staging) = upload_copy_common(device, &k_list, &bounds)?;
                let (image_pixels, image_staging) = upload_copy_common(device, &k_list, &scene.image_pixels)?;
                k_list.Close()?;
                let k_cmd: ID3D12CommandList = k_list.cast()?;
                let serial = {
                    let _guard = shared.copy_submit_lock.lock().map_err(|_| Error::from(E_FAIL))?;
                    shared.copy_queue.ExecuteCommandLists(&[Some(k_cmd)]);
                    let serial = shared.copy_serial.fetch_add(1, Ordering::SeqCst) + 1;
                    shared.copy_queue.Signal(&shared.copy_fence, serial)?;
                    serial
                };
                scene.edges.clear();
                scene.edges.shrink_to_fit();
                scene.image_pixels.clear();
                scene.image_pixels.shrink_to_fit();
                (commands, edges, fill_blocks, image_pixels, img_bytes, [0; 3], layout, Some(scene), serial,
                 Some((k_alloc, vec![commands_staging, edges_staging, blocks_staging, image_staging])))
            };

        let mut timestamps = None;
        device.CreateQueryHeap(&D3D12_QUERY_HEAP_DESC {
            Type: D3D12_QUERY_HEAP_TYPE_TIMESTAMP, Count: 3, NodeMask: 0,
        }, &mut timestamps)?;
        let timestamps = timestamps.ok_or_else(|| Error::from(E_FAIL))?;
        let scene_bytes = u64::from(layout.lengths[0])
            + u64::from(layout.lengths[1])
            + u64::from(layout.lengths[2])
            + image_bytes;
        DX12_VRAM_BYTES.fetch_add(scene_bytes, Ordering::Relaxed);
        Ok(Self {
            pipelines,
            shared,
            commands,
            edges,
            fill_blocks,
            ink_page: cpu_scene.as_ref().is_some_and(|s| s.ink_page),
            image_pixels,
            vector_offsets,
            command_count: layout.command_count(),
            default_sample_mode: layout.planned_mode,
            cpu_scene,
            scene_bytes,
            upload_copy_serial,
            pending_upload_wait: upload_copy_serial,
            pending_upload,
            timestamps,
            indirect_override: std::env::var("LEAFLET_BENCH_INDIRECT").ok().map(|value| value == "1"),
            scratch: None,
        })
    }

    unsafe fn ensure_scratch(&mut self, width: u32, height: u32) -> Result<()> {
        let needed_tiles = u64::from(width.div_ceil(TILE)) * u64::from(height.div_ceil(TILE));
        let needed_row_pitch = (width * 4).next_multiple_of(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
        let needed_pixel_bytes = u64::from(needed_row_pitch) * u64::from(height);
        let needed_list_cap = compact_list_capacity(needed_tiles, self.command_count);
        if let Some(scratch) = &self.scratch {
            if scratch.max_tiles >= needed_tiles
                && scratch.max_pixel_bytes >= needed_pixel_bytes
                && scratch.list_capacity >= needed_list_cap
            {
                return Ok(());
            }
        }
        if let Some(mut old) = self.scratch.take() {
            old.async_ring.wait_all();
            if old.scratch_bytes > 0 {
                DX12_VRAM_BYTES.fetch_sub(old.scratch_bytes, Ordering::Relaxed);
            }
        }
        let max_tiles = needed_tiles.max(65 * 65);
        let max_pixel_bytes = needed_pixel_bytes.max(2304 * 520);
        let list_capacity = compact_list_capacity(max_tiles, self.command_count).max(needed_list_cap);
        let list_bytes = u64::from(list_capacity) * 4;
        let meta_bytes = max_tiles * 8;
        let active_bytes = max_tiles * 4;
        let device = &self.shared.device;
        let uav = |bytes| buffer(device, bytes, D3D12_HEAP_TYPE_DEFAULT,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        let tile_meta = uav(meta_bytes)?;
        let lists = uav(list_bytes)?;
        let dispatch_args = uav(20)?;
        let active_tiles = uav(active_bytes)?;
        let async_ring = AsyncRing::new(Arc::clone(&self.shared), max_pixel_bytes)?;
        let scratch_bytes = list_bytes + meta_bytes + 20 + active_bytes
            + (RING_SLOTS as u64) * max_pixel_bytes;
        DX12_VRAM_BYTES.fetch_add(scratch_bytes, Ordering::Relaxed);
        self.scratch = Some(PageScratch {
            max_tiles,
            max_pixel_bytes,
            list_capacity,
            tile_meta,
            lists,
            dispatch_args,
            active_tiles,
            async_ring,
            scratch_bytes,
        });
        Ok(())
    }

    pub unsafe fn render_direct(
        &mut self,
        cmd_start: u32,
        cmd_end: u32,
        sample_compositing: u32,
        width: u32,
        height: u32,
        zoom: f32,
        origin: [f32; 2],
        background: u32,
        texture: &ID3D12Resource,
        wait_graphics_fence: Option<&ID3D12Fence>,
        wait_graphics_value: u64,
    ) -> Result<u64> {
        let dx = -origin[0] * zoom;
        let dy = -origin[1] * zoom;
        self.render_range_affine_direct(
            cmd_start, cmd_end, sample_compositing, width, height,
            [zoom, 0.0, 0.0, zoom, dx, dy], background, texture,
            wait_graphics_fence, wait_graphics_value,
        )
    }
}

pub struct BatchTileItem<'a> {
    pub cmd_start: u32,
    pub cmd_end: u32,
    pub sample_compositing: u32,
    pub width: u32,
    pub height: u32,
    pub matrix: [f32; 6],
    pub background: u32,
    pub texture: &'a ID3D12Resource,
    pub wait_graphics_value: u64,
}

struct PreparedAffine {
    width: u32,
    height: u32,
    row_pitch: u32,
    tiles_x: u32,
    tiles_y: u32,
    indirect: bool,
    sample_mode: u32,
    constants: [u32; 18],
}

impl PageRenderer {
    unsafe fn prepare_affine(
        &self,
        cmd_start: u32,
        cmd_end: u32,
        sample_compositing: u32,
        width: u32,
        height: u32,
        matrix: [f32; 6],
        background: u32,
        texture: &ID3D12Resource,
    ) -> Result<PreparedAffine> {
        if width == 0 || height == 0 || width > 2048 || height > 2048
            || cmd_start >= cmd_end || cmd_end > self.command_count
            || matrix.iter().any(|v| !v.is_finite())
        {
            return Err(Error::from(E_FAIL));
        }
        let [m11, m12, m21, m22, dx, dy] = matrix;
        let det = m11 * m22 - m12 * m21;
        if det.abs() <= 1e-12 || !det.is_finite() {
            return Err(Error::from(E_FAIL));
        }
        let inv11 = m22 / det;
        let inv12 = -m12 / det;
        let inv21 = -m21 / det;
        let inv22 = m11 / det;
        let page_left = -(inv11 * dx + inv21 * dy);
        let page_top = -(inv12 * dx + inv22 * dy);
        let zoom = det.abs().sqrt();
        if ![inv11, inv12, inv21, inv22, page_left, page_top, zoom].into_iter().all(f32::is_finite) {
            return Err(Error::from(E_FAIL));
        }
        let transform_flags = if m12 == 0.0 && m21 == 0.0 && m11 == m22 && m11 > 0.0 {
            0u32
        } else if (m12 == 0.0 && m21 == 0.0) || (m11 == 0.0 && m22 == 0.0) {
            1u32
        } else {
            2u32
        };
        let desc = texture.GetDesc();
        if desc.Width != width.into() || desc.Height != height
            || desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM
        {
            return Err(Error::from(E_FAIL));
        }
        let row_pitch = (width * 4).next_multiple_of(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
        let tiles_x = width.div_ceil(TILE);
        let tiles_y = height.div_ceil(TILE);
        let indirect = tiles_x * tiles_y < 65536 && self.indirect_override.unwrap_or(true);
        // Only uniform, axis-aligned physical transforms support preview culling.
        let lod = if transform_flags == 0 && matches!(sample_compositing, 0x103 | 0x203 | 0x104 | 0x204) {
            sample_compositing >> 8
        } else { 0 };
        let sample_compositing = sample_compositing & 0xff;
        let sample_mode = match sample_compositing {
            0..=2 | 4 => sample_compositing,
            3 => self.cpu_scene.as_ref().map_or(self.default_sample_mode, |s| {
                s.span_sample_mode(cmd_start as usize, cmd_end as usize)
            }),
            _ => self.default_sample_mode,
        };
        let constants = [
            width, height, cmd_start, cmd_end, tiles_x,
            zoom.to_bits(), page_left.to_bits(), page_top.to_bits(), background,
            sample_mode, u32::from(indirect), row_pitch / 4, 0,
            inv11.to_bits(), inv12.to_bits(), inv21.to_bits(), inv22.to_bits(), transform_flags | (lod << 8),
        ];
        Ok(PreparedAffine {
            width,
            height,
            row_pitch,
            tiles_x,
            tiles_y,
            indirect,
            sample_mode,
            constants,
        })
    }

    pub unsafe fn render_range_affine_direct(
        &mut self,
        cmd_start: u32,
        cmd_end: u32,
        sample_compositing: u32,
        width: u32,
        height: u32,
        matrix: [f32; 6],
        background: u32,
        texture: &ID3D12Resource,
        wait_graphics_fence: Option<&ID3D12Fence>,
        wait_graphics_value: u64,
    ) -> Result<u64> {
        let item = [BatchTileItem {
            cmd_start,
            cmd_end,
            sample_compositing,
            width,
            height,
            matrix,
            background,
            texture,
            wait_graphics_value,
        }];
        self.render_batch_affine_direct(&item, wait_graphics_fence)
    }

    pub unsafe fn render_batch_affine_direct(
        &mut self,
        tiles: &[BatchTileItem<'_>],
        wait_graphics_fence: Option<&ID3D12Fence>,
    ) -> Result<u64> {
        if tiles.is_empty() {
            return Ok(0);
        }
        let mut prepared = Vec::with_capacity(tiles.len());
        let mut max_w = 0u32;
        let mut max_h = 0u32;
        for tile in tiles {
            let prep = self.prepare_affine(
                tile.cmd_start,
                tile.cmd_end,
                tile.sample_compositing,
                tile.width,
                tile.height,
                tile.matrix,
                tile.background,
                tile.texture,
            )?;
            max_w = max_w.max(prep.width);
            max_h = max_h.max(prep.height);
            prepared.push(prep);
        }
        if self.pending_upload.is_some() {
            let completed = self.shared.copy_fence.GetCompletedValue();
            if completed != u64::MAX && completed >= self.upload_copy_serial {
                self.pending_upload = None;
            }
        }
        self.ensure_scratch(max_w, max_h)?;
        let capture = crate::profile::capture();
        let scratch = self.scratch.as_mut().unwrap();
        let list_capacity = scratch.list_capacity;
        for prep in &mut prepared {
            prep.constants[12] = list_capacity;
        }
        let ring = &mut scratch.async_ring;
        let mut last_copy_serial = 0u64;

        for (tile_chunk, prep_chunk) in tiles.chunks(RING_SLOTS).zip(prepared.chunks(RING_SLOTS)) {
            let chunk_len = tile_chunk.len();
            let mut slot_indices = Vec::with_capacity(chunk_len);
            for _ in 0..chunk_len {
                let s = ring.ring_index % RING_SLOTS;
                ring.ring_index = ring.ring_index.wrapping_add(1);
                slot_indices.push(s);
            }
            for &s in &slot_indices {
                let compute_slot = &mut ring.compute_slots[s];
                wait_fence_value(&ring.shared.compute_fence, compute_slot.compute_serial, ring.fence_event.0)?;
                wait_fence_value(&ring.shared.copy_fence, compute_slot.copy_serial, ring.fence_event.0)?;
                harvest_slot(&ring.shared, compute_slot);
                let copy_slot = &mut ring.copy_slots[s];
                wait_fence_value(&ring.shared.copy_fence, copy_slot.copy_serial, ring.fence_event.0)?;
                copy_slot.pending_staging.clear();
            }

            let first = slot_indices[0];
            let c_alloc = ring.compute_slots[first].allocator.clone();
            let c_list = ring.compute_slots[first].list.clone();
            let c_cmd = ring.compute_slots[first].command.clone();
            c_alloc.Reset()?;
            c_list.Reset(&c_alloc, None)?;

            for (prep, &s) in prep_chunk.iter().zip(&slot_indices) {
                let out = &ring.compute_slots[s].output;
                transition(&c_list, out, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                Renderer::record_compute_dispatch(
                    &self.pipelines,
                    &self.commands,
                    &self.edges,
                    &self.fill_blocks,
                    self.ink_page, &self.image_pixels,
                    self.vector_offsets,
                    &scratch.lists,
                    &scratch.dispatch_args,
                    &scratch.active_tiles,
                    &scratch.tile_meta,
                    &self.timestamps,
                    &c_list,
                    out.GetGPUVirtualAddress(),
                    &prep.constants,
                    prep.tiles_x,
                    prep.tiles_y,
                    prep.indirect,
                    true,
                    prep.sample_mode,
                )?;
                transition(&c_list, out, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
            }
            if capture & 1 != 0 {
                c_list.ResolveQueryData(
                    &self.timestamps,
                    D3D12_QUERY_TYPE_TIMESTAMP,
                    0,
                    3,
                    &ring.compute_slots[first].query_readback,
                    0,
                );
            }
            c_list.Close()?;

            let compute_serial = {
                let _guard = ring.shared.compute_submit_lock.lock().map_err(|_| Error::from(E_FAIL))?;
                if self.pending_upload_wait > 0 {
                    ring.shared.compute_queue.Wait(&ring.shared.copy_fence, self.pending_upload_wait)?;
                    self.pending_upload_wait = 0;
                }
                ring.shared.compute_queue.ExecuteCommandLists(&[Some(c_cmd)]);
                let serial = ring.shared.compute_serial.fetch_add(1, Ordering::SeqCst) + 1;
                ring.shared.compute_queue.Signal(&ring.shared.compute_fence, serial)?;
                serial
            };

            let k_alloc = ring.copy_slots[first].allocator.clone();
            let k_list = ring.copy_slots[first].list.clone();
            let k_cmd = ring.copy_slots[first].command.clone();
            k_alloc.Reset()?;
            k_list.Reset(&k_alloc, None)?;
            let mut max_wait_gfx = 0u64;
            for (tile, (prep, &s)) in tile_chunk.iter().zip(prep_chunk.iter().zip(&slot_indices)) {
                copy_to_shared(
                    &k_list,
                    tile.texture,
                    &ring.compute_slots[s].output,
                    prep.width,
                    prep.height,
                    prep.row_pitch,
                );
                max_wait_gfx = max_wait_gfx.max(tile.wait_graphics_value);
            }
            k_list.Close()?;

            let copy_serial = {
                let _guard = ring.shared.copy_submit_lock.lock().map_err(|_| Error::from(E_FAIL))?;
                ring.shared.copy_queue.Wait(&ring.shared.compute_fence, compute_serial)?;
                if let Some(gf) = wait_graphics_fence {
                    if max_wait_gfx > 0 {
                        ring.shared.copy_queue.Wait(gf, max_wait_gfx)?;
                    }
                }
                ring.shared.copy_queue.ExecuteCommandLists(&[Some(k_cmd)]);
                let serial = ring.shared.copy_serial.fetch_add(1, Ordering::SeqCst) + 1;
                ring.shared.copy_queue.Signal(&ring.shared.copy_fence, serial)?;
                serial
            };

            for &s in &slot_indices {
                ring.compute_slots[s].compute_serial = compute_serial;
                ring.compute_slots[s].copy_serial = copy_serial;
            }
            ring.compute_slots[first].capture_token = capture;
            ring.copy_slots[first].copy_serial = copy_serial;
            last_copy_serial = copy_serial;
        }

        Ok(last_copy_serial)
    }
}
