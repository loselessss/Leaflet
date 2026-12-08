use std::{ffi::c_void, mem::ManuallyDrop, ptr, slice, time::Instant};
use std::sync::{Arc, LazyLock, Mutex, OnceLock};
use windows::core::{Error, Interface, Result, PCWSTR};
use windows::Win32::{
    Foundation::{CloseHandle, E_FAIL, HANDLE, LUID, WAIT_OBJECT_0},
    Graphics::{
        Direct3D::D3D_FEATURE_LEVEL_11_0,
        Direct3D12::*,
        Dxgi::{
            Common::{DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_UNKNOWN, DXGI_SAMPLE_DESC},
            CreateDXGIFactory2, IDXGIAdapter1, IDXGIFactory6, DXGI_ADAPTER_FLAG_SOFTWARE,
            DXGI_CREATE_FACTORY_FLAGS, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
        },
    },
    System::Threading::{CreateEventW, WaitForSingleObject, INFINITE},
};

use crate::{interop::SharedTarget, scene::{DrawCommand, Scene}, scratch::{self, Cache, Entry, Metadata}};

const TILE: u32 = 8;
const SIGNATURE: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/Signature.bin"));
const BIN: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/BinTiles.bin"));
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
        if self.fence.GetCompletedValue() < self.serial {
            self.fence.SetEventOnCompletion(self.serial, self.event.0)?;
            if WaitForSingleObject(self.event.0, INFINITE) != WAIT_OBJECT_0 {
                return Err(Error::from_win32());
            }
        }
        if self.fence.GetCompletedValue() == u64::MAX { Err(Error::from(E_FAIL)) } else { Ok(()) }
    }

    unsafe fn reset(&self) -> Result<()> {
        self.allocator.Reset()?;
        self.list.Reset(&self.allocator, None)
    }
}

unsafe fn create_device(adapter_luid: Option<LUID>) -> Result<(ID3D12Device, String)> {
    let factory: IDXGIFactory6 = CreateDXGIFactory2(DXGI_CREATE_FACTORY_FLAGS(0))?;
    if let Some(luid) = adapter_luid {
        let adapter: IDXGIAdapter1 = factory.EnumAdapterByLuid(luid)?;
        let mut device = None;
        D3D12CreateDevice(&adapter, D3D_FEATURE_LEVEL_11_0, &mut device)?;
        return Ok((device.ok_or_else(|| Error::from(E_FAIL))?, String::new()));
    }
    for index in 0.. {
        let Ok(adapter) = factory.EnumAdapterByGpuPreference::<IDXGIAdapter1>(
            index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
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
    bin: ID3D12PipelineState,
    draw: ID3D12PipelineState,
    scanline: ID3D12PipelineState,
    advanced: OnceLock<Result<ID3D12PipelineState>>,
    init_dispatch: ID3D12PipelineState,
    dispatch_signature: ID3D12CommandSignature,
    adapter: String,
}

impl DevicePipelines {
    unsafe fn new(adapter_luid: Option<LUID>) -> Result<Self> {
        let (device, adapter) = create_device(adapter_luid)?;
        let signature = device.CreateRootSignature(0, SIGNATURE)?;
        let bin = pipeline(&device, &signature, BIN)?;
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
        Ok(Self { device, signature, bin, draw, scanline, advanced: OnceLock::new(),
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
    let (device, _) = create_device(Some(adapter))?;
    if !scratch::probe(&device) { return Err(Error::from(E_FAIL)); }
    let signature = device.CreateRootSignature(0, include_bytes!(concat!(env!("OUT_DIR"), "/ScratchSignature.bin")))?;
    let checksum = pipeline(&device, &signature, include_bytes!(concat!(env!("OUT_DIR"), "/ScratchChecksum.bin")))?;
    let mut ready = SCRATCH_DEVICES.lock().map_err(|_| Error::from(E_FAIL))?;
    ready.push(Arc::new(ScratchDevice { device, signature, checksum }));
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
        if cached.adapter == adapter && cached.pipelines.device.GetDeviceRemovedReason().is_ok() {
            return Ok(Arc::clone(&cached.pipelines));
        }
    }
    let pipelines = Arc::new(DevicePipelines::new(Some(adapter))?);
    *cache = Some(CachedDevice { adapter, pipelines: Arc::clone(&pipelines) });
    Ok(pipelines)
}

pub struct Renderer {
    pipelines: Arc<DevicePipelines>,
    queue: Queue,
    shared_target: Option<SharedTarget>,
    dispatch_args: ID3D12Resource,
    active_tiles: ID3D12Resource,
    commands: ID3D12Resource,
    edges: ID3D12Resource,
    fill_blocks: ID3D12Resource,
    vector_offsets: [u64; 3],
    lists: ID3D12Resource,
    output: ID3D12Resource,
    pixels: ID3D12Resource,
    timestamps: ID3D12QueryHeap,
    query_readback: ID3D12Resource,
    width: u32,
    height: u32,
    row_pitch: u32,
    command_count: u32,
    fill_bounds: [f32; 4],
    indirect_override: Option<bool>,
    last_binning: Option<[u32; 5]>,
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
        let planned_mode = words.next().unwrap();
        let layout = Self { lengths, fill_bounds, planned_mode };
        let count = layout.command_count();
        (count > 0 && count <= 65_536 && lengths[0] % 40 == 0 && lengths[1] > 0 &&
         lengths[1] % 16 == 0 && lengths[2] == count.div_ceil(32) * 16 &&
         fill_bounds.iter().all(|v| v.is_finite()) && (planned_mode <= 1 || planned_mode == 4) &&
         layout.offsets()[2] + u64::from(lengths[2]) == u64::from(entry.size)).then_some(layout)
    }

    fn metadata(&self) -> Metadata {
        let mut bytes = [0; 32];
        for (dst, value) in bytes.chunks_exact_mut(4).zip(self.lengths.into_iter()
            .chain(self.fill_bounds.map(f32::to_bits)).chain([self.planned_mode])) {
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
        let mut queue = Queue::new(device)?;
        let cache = cache.and_then(|cache| scratch_device(device.GetAdapterLuid()).map(|scratch| (cache, scratch)))
            .and_then(|(cache, scratch)| scratch::digest(input).map(|key| (cache, key, scratch)));
        let mut from_disk = None;
        if let Some((cache, key, scratch)) = &cache {
            if let Some(entry) = cache.read(*key) {
                if let Some(layout) = VectorLayout::from_entry(&entry) {
                    match load_scratch(scratch, &mut queue, entry) {
                        Ok(Some(resource)) => {
                            scratch::record_hit(false);
                            from_disk = Some((resource, layout));
                        }
                        Ok(None) => (),
                        Err(_) => queue = Queue::new(device)?,
                    }
                }
            }
        }
        let mut staging = None;
        let (commands, edges, fill_blocks, vector_offsets, layout) = if let Some((resource, layout)) = from_disk {
            let offsets = layout.offsets();
            (resource.clone(), resource.clone(), resource, offsets, layout)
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
            if let Some((cache, key, _)) = cache {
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
            let (commands, commands_staging) = upload(device, &queue.list, &scene.commands)?;
            let (edges, edges_staging) = upload(device, &queue.list, &scene.edges)?;
            let (fill_blocks, blocks_staging) = upload(device, &queue.list, &bounds)?;
            staging = Some((commands_staging, edges_staging, blocks_staging));
            (commands, edges, fill_blocks, [0; 3], layout)
        };
        let list_bytes = tiles * (u64::from(layout.command_count()) + 1) * 4;
        if list_bytes > 128 * 1024 * 1024 { return Err(Error::new(E_FAIL, "Invalid experiment dimensions")); }
        let row_pitch = (width * 4).next_multiple_of(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
        let pixel_bytes = u64::from(row_pitch) * u64::from(height);
        let uav = |bytes| buffer(device, bytes, D3D12_HEAP_TYPE_DEFAULT,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        let readback = |bytes| buffer(device, bytes, D3D12_HEAP_TYPE_READBACK,
            D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_NONE);
        let lists = uav(list_bytes)?;
        let output = uav(pixel_bytes)?;
        let dispatch_args = uav(12)?;
        let active_tiles = uav(tiles * 4)?;
        let pixels = readback(pixel_bytes)?;
        let query_readback = readback(24)?;
        let mut timestamps = None;
        device.CreateQueryHeap(&D3D12_QUERY_HEAP_DESC {
            Type: D3D12_QUERY_HEAP_TYPE_TIMESTAMP, Count: 3, NodeMask: 0,
        }, &mut timestamps)?;
        let timestamps = timestamps.ok_or_else(|| Error::from(E_FAIL))?;
        if staging.is_some() {
            queue.submit()?;
            queue.wait()?;
        } else {
            queue.list.Close()?;
        }
        drop(staging);
        Ok((Self {
            pipelines, queue, shared_target: None,
            dispatch_args, active_tiles, commands, edges, fill_blocks, vector_offsets, lists, output, pixels, timestamps,
            query_readback, width, height, row_pitch, command_count: layout.command_count(),
            fill_bounds: layout.fill_bounds,
            indirect_override: std::env::var("LEAFLET_BENCH_INDIRECT").ok().map(|value| value == "1"),
            last_binning: None,
        }, layout.planned_mode))
    }

    pub fn adapter_name(&self) -> &str { &self.pipelines.adapter }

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
        let began = Instant::now();
        if hybrid && self.shared_target.is_none() {
            self.shared_target = Some(SharedTarget::new(&self.pipelines.device, &self.queue.direct,
                self.width, self.height, self.row_pitch)?);
        }
        let target = self.shared_target.as_ref().filter(|_| hybrid);
        self.queue.reset()?;
        let list = &self.queue.list;
        let tiles_x = self.width.div_ceil(TILE);
        let tiles_y = self.height.div_ceil(TILE);
        let [left, top, right, bottom] = self.fill_bounds;
        let visible = |lo: f32, hi: f32, offset: f32, size: u32| {
            let project = |x: f32| ((x - offset) * zoom).clamp(0., size as f32);
            (project(hi) - project(lo)).max(0.)
        };
        let coverage = visible(left, right, origin[0], self.width)
            * visible(top, bottom, origin[1], self.height);
        let pixels = self.width * self.height;
        let indirect = tiles_x * tiles_y < 65536 && self.indirect_override.unwrap_or(
            pixels >= 128 * 1024 && coverage <= 0.75 * pixels as f32);
        // The scene and extent are immutable for this renderer. Indirect bins
        // also paint the empty tiles, so their cached state includes the paper color.
        let binning = [zoom.to_bits(), origin[0].to_bits(), origin[1].to_bits(),
                       u32::from(indirect), if indirect { background } else { 0 }];
        let rebuild = self.last_binning != Some(binning);
        let constants = [
            self.width, self.height, self.command_count, tiles_x,
            zoom.to_bits(), origin[0].to_bits(), origin[1].to_bits(), background,
            sample_compositing,
            u32::from(indirect),
            self.row_pitch / 4,
        ];
        list.SetComputeRootSignature(&self.pipelines.signature);
        list.SetComputeRoot32BitConstants(0, constants.len() as u32, constants.as_ptr().cast(), 0);
        list.SetComputeRootShaderResourceView(1, self.commands.GetGPUVirtualAddress() + self.vector_offsets[0]);
        list.SetComputeRootShaderResourceView(2, self.edges.GetGPUVirtualAddress() + self.vector_offsets[1]);
        list.SetComputeRootUnorderedAccessView(3, self.lists.GetGPUVirtualAddress());
        list.SetComputeRootUnorderedAccessView(4, self.output.GetGPUVirtualAddress());
        list.SetComputeRootUnorderedAccessView(5, self.dispatch_args.GetGPUVirtualAddress());
        list.SetComputeRootUnorderedAccessView(6, self.active_tiles.GetGPUVirtualAddress());
        list.SetComputeRootShaderResourceView(7, self.fill_blocks.GetGPUVirtualAddress() + self.vector_offsets[2]);
        let barrier = D3D12_RESOURCE_BARRIER {
            Type: D3D12_RESOURCE_BARRIER_TYPE_UAV,
            Flags: D3D12_RESOURCE_BARRIER_FLAG_NONE,
            Anonymous: D3D12_RESOURCE_BARRIER_0 {
                UAV: ManuallyDrop::new(D3D12_RESOURCE_UAV_BARRIER::default()),
            },
        };
        list.EndQuery(&self.timestamps, D3D12_QUERY_TYPE_TIMESTAMP, 0);
        if rebuild {
            if indirect {
                list.SetPipelineState(&self.pipelines.init_dispatch);
                list.Dispatch(1, 1, 1);
                list.ResourceBarrier(std::slice::from_ref(&barrier));
            }
            list.SetPipelineState(&self.pipelines.bin);
            list.Dispatch(tiles_x.div_ceil(8), tiles_y.div_ceil(8), 1);
            list.ResourceBarrier(std::slice::from_ref(&barrier));
        }
        if indirect {
            transition(list, &self.dispatch_args, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                       D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        }
        list.EndQuery(&self.timestamps, D3D12_QUERY_TYPE_TIMESTAMP, 1);
        let draw = match sample_compositing {
            2 => &self.pipelines.scanline,
            4 => self.pipelines.advanced.get_or_init(|| pipeline(
                &self.pipelines.device, &self.pipelines.signature,
                include_bytes!(concat!(env!("OUT_DIR"), "/DrawAdvancedTiles.bin")),
            )).as_ref().map_err(|error| Error::from(error.code()))?,
            _ => &self.pipelines.draw,
        };
        list.SetPipelineState(draw);
        if indirect {
            list.ExecuteIndirect(&self.pipelines.dispatch_signature, 1, &self.dispatch_args, 0, None, 0);
            transition(list, &self.dispatch_args, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        } else {
            list.Dispatch(tiles_x, tiles_y, 1);
        }
        list.EndQuery(&self.timestamps, D3D12_QUERY_TYPE_TIMESTAMP, 2);
        transition(list, &self.output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                   D3D12_RESOURCE_STATE_COPY_SOURCE);
        let pixel_bytes = u64::from(self.row_pitch) * u64::from(self.height);
        if let Some(texture) = shared {
            copy_to_shared(list, texture, &self.output, self.width, self.height, self.row_pitch);
        } else if let Some(target) = target {
            target.upload_pixels(list, &self.output);
            transition(list, target.texture(), D3D12_RESOURCE_STATE_COPY_DEST,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
        } else {
            list.CopyBufferRegion(&self.pixels, 0, &self.output, 0, pixel_bytes);
        }
        transition(list, &self.output, D3D12_RESOURCE_STATE_COPY_SOURCE,
                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        list.ResolveQueryData(&self.timestamps, D3D12_QUERY_TYPE_TIMESTAMP, 0, 3,
                              &self.query_readback, 0);
        self.queue.submit()?;
        if let Some(target) = target {
            // Flush D2D to the same direct queue, ordered behind compute.
            // Read back only the final texture so the benchmark can check pixels.
            let overlay = target.draw_marker();
            self.queue.list.Reset(&self.queue.allocator, None)?;
            target.read_pixels(&self.queue.list, &self.pixels);
            transition(&self.queue.list, target.texture(), D3D12_RESOURCE_STATE_COPY_SOURCE,
                       D3D12_RESOURCE_STATE_COPY_DEST);
            self.queue.submit()?;
            if let Err(error) = overlay {
                self.queue.wait()?;
                return Err(error);
            }
        }
        let submit_ms = began.elapsed().as_secs_f64() * 1000.;
        self.queue.wait()?;
        self.last_binning = Some(binning);
        let completed_ms = began.elapsed().as_secs_f64() * 1000.;
        if shared.is_some() {
            return Ok(Timings { submit_ms, completed_ms, bin_gpu_ms: 0., draw_gpu_ms: 0. });
        }

        let writes = D3D12_RANGE::default();
        let mut mapped = ptr::null_mut();
        self.pixels.Map(0, Some(&D3D12_RANGE { Begin: 0, End: pixel_bytes as usize }), Some(&mut mapped))?;
        let bytes = slice::from_raw_parts(mapped.cast(), pixel_bytes as usize);
        let row_bytes = self.width as usize * 4;
        for (dst, src) in output.chunks_exact_mut(row_bytes).zip(bytes.chunks_exact(self.row_pitch as usize)) {
            dst.copy_from_slice(&src[..row_bytes]);
        }
        self.pixels.Unmap(0, Some(&writes));
        self.query_readback.Map(0, Some(&D3D12_RANGE { Begin: 0, End: 24 }), Some(&mut mapped))?;
        let times = slice::from_raw_parts(mapped.cast::<u64>(), 3);
        let bin_gpu_ms = times[1].saturating_sub(times[0]) as f64 * 1000. / self.queue.frequency;
        let draw_gpu_ms = times[2].saturating_sub(times[1]) as f64 * 1000. / self.queue.frequency;
        self.query_readback.Unmap(0, Some(&writes));
        Ok(Timings { submit_ms, completed_ms, bin_gpu_ms, draw_gpu_ms })
    }
}
