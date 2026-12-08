mod gpu;
mod interop;
mod scene;
mod scratch;

use std::{ffi::c_char, ptr, slice};
use gpu::{Renderer, Timings};
use scene::Scene;
use windows::Win32::Foundation::{HANDLE, LUID};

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
    if input.is_null() || size == 0 || size > 64 * 1024 * 1024 {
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

#[no_mangle]
pub unsafe extern "C" fn leaflet_dx12_tile_open_cached(
    input: *const u8, size: usize, width: u32, height: u32, low: u32, high: i32,
    root: *const u16, root_len: usize, budget: u64,
) -> *mut Experiment {
    if input.is_null() || size == 0 || size > 16 * 1024 * 1024 { return ptr::null_mut(); }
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
