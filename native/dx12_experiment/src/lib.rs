mod gpu;
mod interop;
mod scene;
mod scratch;
mod profile;

use std::{ffi::{c_char, c_void}, ptr, slice};
use gpu::{PageRenderer, Renderer, Timings};
use scene::Scene;
use windows::core::Interface;
use windows::Win32::Foundation::{HANDLE, LUID};
use windows::Win32::Graphics::Direct3D12::{ID3D12CommandQueue, ID3D12Device, ID3D12Fence, ID3D12Resource};

// Match dx12_transform_supported. Tiles stay viewport-bounded even when
// the page transform exceeds the raster worker limit on high-DPI screens.
const MAX_PAGE_SCALE: f32 = 32.0 * 576.0 / 72.0;

#[repr(C)]
pub struct SharedD3D12Handles {
    pub device: *mut c_void,
    pub graphics_queue: *mut c_void,
    pub compute_queue: *mut c_void,
    pub copy_queue: *mut c_void,
    pub compute_fence: *mut c_void,
    pub copy_fence: *mut c_void,
    pub dx12_vram_bytes: *mut u64,
}

pub struct Experiment {
    renderer: Renderer,
    pixel_bytes: usize,
    planned_mode: u32,
}

/// The caller supplies `size` readable input bytes and, optionally, a writable
/// adapter name buffer of `adapter_capacity` bytes.
#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_open(
    input: *const u8,
    size: usize,
    width: u32,
    height: u32,
    adapter: *mut c_char,
    adapter_capacity: usize,
    profile: *mut [u64; 3],
) -> *mut Experiment {
    if input.is_null() || size == 0 || size > 96 * 1024 * 1024 {
        return ptr::null_mut();
    }
    let decode_start = std::time::Instant::now();
    let scene = match Scene::decode(slice::from_raw_parts(input, size)) {
        Ok(scene) => scene,
        Err(error) => {
            eprintln!("DX12 experiment scene: {error}");
            return ptr::null_mut();
        }
    };
    let decode_ns = decode_start.elapsed().as_nanos() as u64;
    let plan_start = std::time::Instant::now();
    let planned_mode = scene.sample_mode();
    let plan_ns = plan_start.elapsed().as_nanos() as u64;
    if !profile.is_null() {
        profile.write([planned_mode.into(), plan_ns, decode_ns]);
    }
    let renderer = match Renderer::new(&scene, width, height, None) {
        Ok(renderer) => renderer,
        Err(error) => {
            eprintln!("DX12 experiment initialization: {error}");
            return ptr::null_mut();
        }
    };
    if !adapter.is_null() && adapter_capacity != 0 {
        let name = renderer.adapter_name().as_bytes();
        let length = name.len().min(adapter_capacity - 1);
        ptr::copy_nonoverlapping(name.as_ptr(), adapter.cast(), length);
        *adapter.add(length) = 0;
    }
    Box::into_raw(Box::new(Experiment {
        renderer, planned_mode, pixel_bytes: width as usize * height as usize * 4,
    }))
}

/// Open a tile renderer bound to the Direct2D adapter.
#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_tile_open(
    input: *const u8, size: usize, width: u32, height: u32, low: u32, high: i32,
) -> *mut Experiment {
    leaflet_dx12_tile_open_cached(input, size, width, height, low, high, ptr::null(), 0, 0)
}

#[no_mangle]
pub extern "C" fn leaflet_dx12_prepare_tile_device(low: u32, high: i32) -> i32 {
    i32::from(gpu::prepare_tile_device(LUID { LowPart: low, HighPart: high }))
}

pub struct PageExperiment {
    renderer: PageRenderer,
}

#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_page_open(
    input: *const u8,
    size: usize,
    low: u32,
    high: i32,
    root: *const u16,
    root_len: usize,
    budget: u64,
) -> *mut PageExperiment {
    if input.is_null() || size == 0 || size > 96 * 1024 * 1024 {
        return ptr::null_mut();
    }
    let adapter = LUID { LowPart: low, HighPart: high };
    let cache = scratch::Cache::from_ffi(root, root_len, budget);
    match PageRenderer::open(slice::from_raw_parts(input, size), cache.as_ref(), adapter) {
        Ok(renderer) => Box::into_raw(Box::new(PageExperiment { renderer })),
        Err(error) => {
            if std::env::var_os("LEAFLET_DX12_TRACE").is_some() {
                eprintln!("DX12 page open: {error}");
            }
            ptr::null_mut()
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_page_render_direct(
    page: *mut PageExperiment,
    cmd_start: u32,
    cmd_end: u32,
    sample_mode: u32,
    width: u32,
    height: u32,
    zoom: f32,
    left: f32,
    top: f32,
    background: u32,
    target_resource: *mut c_void,
    wait_graphics_fence: *mut c_void,
    wait_graphics_value: u64,
    out_copy_fence_value: *mut u64,
) -> i32 {
    let Some(page) = page.as_mut() else { return -1; };
    if !(0.01..=MAX_PAGE_SCALE).contains(&zoom) || !left.is_finite() || !top.is_finite() || out_copy_fence_value.is_null() {
        return -1;
    }
    *out_copy_fence_value = 0;
    let Some(texture) = ID3D12Resource::from_raw_borrowed(&target_resource) else { return -1; };
    let wait_fence = ID3D12Fence::from_raw_borrowed(&wait_graphics_fence);
    match page.renderer.render_direct(
        cmd_start, cmd_end, sample_mode, width, height,
        zoom, [left, top], background, texture, wait_fence, wait_graphics_value,
    ) {
        Ok(copy_serial) => {
            *out_copy_fence_value = copy_serial;
            0
        }
        Err(error) => {
            if std::env::var_os("LEAFLET_DX12_TRACE").is_some() {
                eprintln!("DX12 page direct tile: {error}");
            }
            -1
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_page_render_affine(
    page: *mut PageExperiment,
    cmd_start: u32,
    cmd_end: u32,
    sample_compositing: u32,
    width: u32,
    height: u32,
    m11: f32,
    m12: f32,
    m21: f32,
    m22: f32,
    dx: f32,
    dy: f32,
    background: u32,
    target_resource: *mut c_void,
    wait_graphics_fence: *mut c_void,
    wait_graphics_value: u64,
    out_copy_fence_value: *mut u64,
) -> i32 {
    let Some(page) = page.as_mut() else { return -1; };
    if out_copy_fence_value.is_null() {
        return -1;
    }
    *out_copy_fence_value = 0;
    let matrix = [m11, m12, m21, m22, dx, dy];
    if matrix.iter().any(|v| !v.is_finite()) {
        return -1;
    }
    let scale = (m11 * m22 - m12 * m21).abs().sqrt();
    if !(0.01..=MAX_PAGE_SCALE).contains(&scale) {
        return -1;
    }
    let Some(texture) = ID3D12Resource::from_raw_borrowed(&target_resource) else { return -1; };
    let wait_fence = ID3D12Fence::from_raw_borrowed(&wait_graphics_fence);
    match page.renderer.render_range_affine_direct(
        cmd_start, cmd_end, sample_compositing, width, height,
        matrix, background, texture, wait_fence, wait_graphics_value,
    ) {
        Ok(copy_serial) => {
            *out_copy_fence_value = copy_serial;
            0
        }
        Err(error) => {
            if std::env::var_os("LEAFLET_DX12_TRACE").is_some() {
                eprintln!("DX12 page affine tile: {error}");
            }
            -1
        }
    }
}

#[repr(C)]
pub struct BatchTileDesc {
    pub cmd_start: u32,
    pub cmd_end: u32,
    pub sample_compositing: u32,
    pub width: u32,
    pub height: u32,
    pub m11: f32,
    pub m12: f32,
    pub m21: f32,
    pub m22: f32,
    pub dx: f32,
    pub dy: f32,
    pub background: u32,
    pub texture: *mut c_void,
    pub wait_graphics_value: u64,
}

#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_page_render_batch_affine(
    page: *mut PageExperiment,
    tiles: *const BatchTileDesc,
    tile_count: usize,
    wait_graphics_fence: *mut c_void,
    out_copy_fence_value: *mut u64,
) -> i32 {
    let Some(page) = page.as_mut() else { return -1; };
    if out_copy_fence_value.is_null() {
        return -1;
    }
    *out_copy_fence_value = 0;
    if tile_count == 0 {
        return 0;
    }
    if tiles.is_null() {
        return -1;
    }
    let descs = slice::from_raw_parts(tiles, tile_count);
    let mut items = Vec::with_capacity(descs.len());
    for desc in descs {
        let matrix = [desc.m11, desc.m12, desc.m21, desc.m22, desc.dx, desc.dy];
        if matrix.iter().any(|v| !v.is_finite()) {
            return -1;
        }
        let scale = (desc.m11 * desc.m22 - desc.m12 * desc.m21).abs().sqrt();
        if !(0.01..=MAX_PAGE_SCALE).contains(&scale) {
            return -1;
        }
        let Some(texture) = ID3D12Resource::from_raw_borrowed(&desc.texture) else { return -1; };
        items.push(gpu::BatchTileItem {
            cmd_start: desc.cmd_start,
            cmd_end: desc.cmd_end,
            sample_compositing: desc.sample_compositing,
            width: desc.width,
            height: desc.height,
            matrix,
            background: desc.background,
            texture,
            wait_graphics_value: desc.wait_graphics_value,
        });
    }
    let wait_fence = ID3D12Fence::from_raw_borrowed(&wait_graphics_fence);
    match page.renderer.render_batch_affine_direct(&items, wait_fence) {
        Ok(copy_serial) => {
            *out_copy_fence_value = copy_serial;
            0
        }
        Err(error) => {
            if std::env::var_os("LEAFLET_DX12_TRACE").is_some() {
                eprintln!("DX12 page affine batch: {error}");
            }
            -1
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_page_close(page: *mut PageExperiment) {
    if !page.is_null() {
        drop(Box::from_raw(page));
    }
}

#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_tile_open_cached(
    input: *const u8, size: usize, width: u32, height: u32, low: u32, high: i32,
    root: *const u16, root_len: usize, budget: u64,
) -> *mut Experiment {
    if input.is_null() || size == 0 || size > 96 * 1024 * 1024 { return ptr::null_mut(); }
    let adapter = LUID { LowPart: low, HighPart: high };
    let cache = scratch::Cache::from_ffi(root, root_len, budget);
    let (renderer, planned_mode) = match Renderer::open(slice::from_raw_parts(input, size),
        cache.as_ref(), width, height, adapter) {
        Ok(result) => result,
        Err(error) => {
            if std::env::var_os("LEAFLET_DX12_TRACE").is_some() { eprintln!("DX12 tile open: {error}"); }
            return ptr::null_mut();
        }
    };
    Box::into_raw(Box::new(Experiment { renderer, planned_mode, pixel_bytes: 0 }))
}

#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_probe_direct_storage() -> i32 {
    i32::from(gpu::probe_storage())
}

#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_probe_storage_adapter(low: u32, high: i32) -> i32 {
    i32::from(gpu::storage_ready(LUID { LowPart: low, HighPart: high }))
}

#[no_mangle]
pub extern "C" fn leaflet_dx12_storage_hits(raster: i32) -> u64 { scratch::hits(raster != 0) }

unsafe fn raster_cache_args(root: *const u16, root_len: usize, budget: u64,
                            identity: *const u8, identity_len: usize) -> Option<(scratch::Cache, scratch::Key)> {
    if identity.is_null() || !(1..=1024).contains(&identity_len) { return None; }
    let cache = scratch::Cache::from_ffi(root, root_len, budget)?;
    Some((cache, scratch::digest(slice::from_raw_parts(identity, identity_len))?))
}

#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_raster_cached(root: *const u16, root_len: usize, budget: u64,
    identity: *const u8, identity_len: usize, low: u32, high: i32) -> i32 {
    i32::from(scratch::ready_adapter(LUID { LowPart: low, HighPart: high }) &&
        raster_cache_args(root, root_len, budget, identity, identity_len).is_some_and(|(cache, key)| cache.contains(key)))
}

#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_load_raster(root: *const u16, root_len: usize, budget: u64,
    identity: *const u8, identity_len: usize, low: u32, high: i32, width: u32, height: u32, shared: HANDLE) -> i32 {
    if !(1..=2048).contains(&width) || !(1..=2048).contains(&height) { return 0; }
    let Some((cache, key)) = raster_cache_args(root, root_len, budget, identity, identity_len) else { return 0; };
    i32::from(gpu::load_raster(&cache, key, LUID { LowPart: low, HighPart: high }, width, height, shared).unwrap_or(false))
}

#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_store_raster(root: *const u16, root_len: usize, budget: u64,
    identity: *const u8, identity_len: usize, width: u32, height: u32, pixels: *const u8, stride: u32) {
    if pixels.is_null() || !(1..=2048).contains(&width) || !(1..=2048).contains(&height) ||
        stride < width * 4 || stride > 65536 { return; }
    let Some((cache, key)) = raster_cache_args(root, root_len, budget, identity, identity_len) else { return; };
    let pitch = (width as usize * 4).next_multiple_of(256);
    let mut bytes = vec![0; pitch * height as usize];
    let row_size = width as usize * 4;
    for (row, dest) in bytes.chunks_exact_mut(pitch).enumerate() {
        dest[..row_size].copy_from_slice(slice::from_raw_parts(pixels.add(row * stride as usize), row_size));
    }
    cache.store(key, gpu::raster_metadata(width, height), bytes);
}

#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_attach_shared_device(handles: *const SharedD3D12Handles) -> i32 {
    let Some(handles) = handles.as_ref() else { return 0; };
    let Some(device) = ID3D12Device::from_raw_borrowed(&handles.device).cloned() else { return 0; };
    let Some(graphics_queue) = ID3D12CommandQueue::from_raw_borrowed(&handles.graphics_queue).cloned() else { return 0; };
    let Some(compute_queue) = ID3D12CommandQueue::from_raw_borrowed(&handles.compute_queue).cloned() else { return 0; };
    let Some(copy_queue) = ID3D12CommandQueue::from_raw_borrowed(&handles.copy_queue).cloned() else { return 0; };
    let Some(compute_fence) = ID3D12Fence::from_raw_borrowed(&handles.compute_fence).cloned() else { return 0; };
    let Some(copy_fence) = ID3D12Fence::from_raw_borrowed(&handles.copy_fence).cloned() else { return 0; };
    i32::from(gpu::attach_shared_device(
        device, graphics_queue, compute_queue, copy_queue, compute_fence, copy_fence,
    ).is_ok())
}

#[no_mangle]
pub extern "C" fn leaflet_dx12_vram_bytes() -> u64 {
    gpu::vram_bytes()
}

#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_load_raster_direct(
    root: *const u16, root_len: usize, budget: u64,
    identity: *const u8, identity_len: usize, low: u32, high: i32,
    width: u32, height: u32,
    target_resource: *mut c_void,
    wait_graphics_fence: *mut c_void,
    wait_graphics_value: u64,
    out_copy_fence_value: *mut u64,
) -> i32 {
    if !(1..=2048).contains(&width) || !(1..=2048).contains(&height) || out_copy_fence_value.is_null() {
        return 0;
    }
    *out_copy_fence_value = 0;
    let Some(texture) = ID3D12Resource::from_raw_borrowed(&target_resource) else { return 0; };
    let wait_fence = ID3D12Fence::from_raw_borrowed(&wait_graphics_fence);
    let Some((cache, key)) = raster_cache_args(root, root_len, budget, identity, identity_len) else { return 0; };
    match gpu::load_raster_direct(
        &cache, key, LUID { LowPart: low, HighPart: high }, width, height,
        texture, wait_fence, wait_graphics_value,
    ) {
        Ok(Some(copy_serial)) => {
            *out_copy_fence_value = copy_serial;
            1
        }
        _ => 0,
    }
}

/// Render directly into a caller-owned D3D12 texture on the Compute + Copy queues.
#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_tile_render_direct(
    experiment: *mut Experiment,
    zoom: f32,
    left: f32,
    top: f32,
    background: u32,
    target_resource: *mut c_void,
    wait_graphics_fence: *mut c_void,
    wait_graphics_value: u64,
    out_copy_fence_value: *mut u64,
) -> i32 {
    let Some(experiment) = experiment.as_mut() else { return -1; };
    if !(0.01..=64.0).contains(&zoom) || !left.is_finite() || !top.is_finite() || out_copy_fence_value.is_null() {
        return -1;
    }
    *out_copy_fence_value = 0;
    let Some(texture) = ID3D12Resource::from_raw_borrowed(&target_resource) else { return -1; };
    let wait_fence = ID3D12Fence::from_raw_borrowed(&wait_graphics_fence);
    match experiment.renderer.render_direct(
        zoom, [left, top], background, experiment.planned_mode,
        texture, wait_fence, wait_graphics_value,
    ) {
        Ok(copy_serial) => {
            *out_copy_fence_value = copy_serial;
            0
        }
        Err(error) => {
            if std::env::var_os("LEAFLET_DX12_TRACE").is_some() { eprintln!("DX12 direct tile: {error}"); }
            -1
        }
    }
}

/// Fill the caller's shared BGRA texture and wait for the GPU copy.
#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_tile_render_shared(
    experiment: *mut Experiment, zoom: f32, left: f32, top: f32, background: u32, shared: HANDLE,
) -> i32 {
    let Some(experiment) = experiment.as_mut() else { return -1; };
    if !(0.01..=64.0).contains(&zoom) || !left.is_finite() || !top.is_finite() {
        return -1;
    }
    match experiment.renderer.render_shared(zoom, [left, top], background, experiment.planned_mode, shared) {
        Ok(()) => 0,
        Err(error) => {
            if std::env::var_os("LEAFLET_DX12_TRACE").is_some() { eprintln!("DX12 shared tile: {error}"); }
            -1
        }
    }
}

/// The caller owns the handle and writable buffers exclusively for this call.
/// The handle must come from `leaflet_dx12_open` and is used on one thread.
#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_render(
    experiment: *mut Experiment,
    zoom: f32,
    left: f32,
    top: f32,
    background: u32,
    sample_compositing: u32,
    output: *mut u8,
    length: usize,
    timings: *mut Timings,
) -> i32 {
    render(experiment, zoom, left, top, background, sample_compositing, output, length, timings, false)
}

/// Render a DX12 frame and a Direct2D verification marker onto the same GPU target.
#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_render_hybrid(
    experiment: *mut Experiment,
    zoom: f32,
    left: f32,
    top: f32,
    background: u32,
    sample_compositing: u32,
    output: *mut u8,
    length: usize,
    timings: *mut Timings,
) -> i32 {
    render(experiment, zoom, left, top, background, sample_compositing, output, length, timings, true)
}

unsafe fn render(
    experiment: *mut Experiment,
    zoom: f32,
    left: f32,
    top: f32,
    background: u32,
    sample_compositing: u32,
    output: *mut u8,
    length: usize,
    timings: *mut Timings,
    hybrid: bool,
) -> i32 {
    let Some(experiment) = experiment.as_mut() else {
        return -1;
    };
    if output.is_null() || length != experiment.pixel_bytes || timings.is_null() ||
        !left.is_finite() || !top.is_finite() || !(0.01..=3.0).contains(&zoom) {
        return -1;
    }
    let output = slice::from_raw_parts_mut(output, length);
    let sample_compositing = match sample_compositing {
        0..=2 if experiment.planned_mode != 4 => sample_compositing,
        3 => experiment.planned_mode,
        _ => return -1,
    };
    match experiment.renderer.render(zoom, [left, top], background, sample_compositing, output, hybrid) {
        Ok(result) => {
            timings.write(result);
            0
        }
        Err(error) => {
            eprintln!("DX12 experiment render: {error}");
            -1
        }
    }
}

/// The caller releases the handle exactly once after its last render.
#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_close(experiment: *mut Experiment) {
    if !experiment.is_null() {
        drop(Box::from_raw(experiment));
    }
}
