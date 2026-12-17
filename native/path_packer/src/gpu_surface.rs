//! Direct C ABI bindings to spdf_d2d_renderer.dll without Python ctypes overhead.
use pyo3::exceptions::{PyOSError, PyRuntimeError, PyValueError};
use pyo3::prelude::*;
use pyo3::types::{PyAny, PyBytes, PyDict, PyTuple};
use std::collections::HashMap;
use std::ffi::{c_char, c_void, CString};
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex, OnceLock};
use std::thread::{self, JoinHandle};
use std::time::Duration;

pub const GPU_ABI_VERSION: u32 = 28;
const SPDF_D2D_ADAPTER_NAME_LENGTH: usize = 128;
const STAGED_BUDGET_BYTES: usize = 32 * 1024 * 1024;

type UnpackImageFn = unsafe extern "C" fn(*const u8, usize, *mut u8, usize) -> u32;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct SpdfD2DInfo {
    pub struct_size: u32,
    pub abi_version: u32,
    pub driver: u32,
    pub feature_level: u32,
    pub last_hresult: i32,
    pub adapter_name: [u16; SPDF_D2D_ADAPTER_NAME_LENGTH],
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct SpdfD2DPathCommand {
    pub kind: u32,
    pub points: [f32; 6],
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct SpdfD2DTransform {
    pub m11: f32,
    pub m12: f32,
    pub m21: f32,
    pub m22: f32,
    pub dx: f32,
    pub dy: f32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct SpdfD2DGradientStop {
    pub position: f32,
    pub argb: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct SpdfD2DNightPage {
    pub mask: *mut c_void,
    pub transform: SpdfD2DTransform,
    pub width: f32,
    pub height: f32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct SpdfD2DSceneCommand {
    pub kind: u32,
    pub flags: u32,
    pub resource: *mut c_void,
    pub stroke_style: *mut c_void,
    pub transform: SpdfD2DTransform,
    pub values: [f32; 8],
    pub uint_values: [u32; 4],
    pub data: *const c_void,
    pub data_count: u32,
}

const _: () = {
    assert!(std::mem::size_of::<SpdfD2DInfo>() == 276);
    assert!(std::mem::offset_of!(SpdfD2DInfo, adapter_name) == 20);
    assert!(std::mem::size_of::<SpdfD2DPathCommand>() == 28);
    assert!(std::mem::size_of::<SpdfD2DTransform>() == 24);
    assert!(std::mem::size_of::<SpdfD2DGradientStop>() == 8);
    assert!(std::mem::offset_of!(SpdfD2DSceneCommand, data) == 96);
    assert!(std::mem::size_of::<SpdfD2DSceneCommand>() == 112);
};

#[cfg(windows)]
mod win32 {
    use std::ffi::{c_char, c_void};
    #[link(name = "kernel32")]
    extern "system" {
        pub fn LoadLibraryW(lpLibFileName: *const u16) -> *mut c_void;
        pub fn GetProcAddress(hModule: *mut c_void, lpProcName: *const c_char) -> *mut c_void;
    }
}

#[allow(dead_code)]
struct RendererApi {
    module: usize,
    abi_version: unsafe extern "C" fn() -> u32,
    probe: unsafe extern "C" fn(*mut SpdfD2DInfo) -> i32,
    create_surface: unsafe extern "C" fn(usize, u32, u32, f32, *mut SpdfD2DInfo, *mut *mut c_void) -> i32,
    resize_surface: unsafe extern "C" fn(*mut c_void, u32, u32, f32) -> i32,
    clear_surface: unsafe extern "C" fn(*mut c_void, u32) -> i32,
    begin_frame: unsafe extern "C" fn(*mut c_void, u32) -> i32,
    set_transform: unsafe extern "C" fn(*mut c_void, f32, f32, f32, f32, f32, f32) -> i32,
    create_bitmap: unsafe extern "C" fn(*mut c_void, *const c_void, u32, u32, u32, *mut *mut c_void) -> i32,
    create_path: unsafe extern "C" fn(*mut c_void, *const SpdfD2DPathCommand, u32, u32, *mut *mut c_void) -> i32,
    create_geometry_group: unsafe extern "C" fn(*mut c_void, *const *mut c_void, *const SpdfD2DTransform, u32, u32, *mut *mut c_void) -> i32,
    create_stroke_style: unsafe extern "C" fn(*mut c_void, u32, u32, u32, u32, f32, f32, *const f32, u32, *mut *mut c_void) -> i32,
    create_stroked_path: unsafe extern "C" fn(*mut c_void, *mut c_void, f32, *mut c_void, *mut *mut c_void) -> i32,
    push_clip_path: unsafe extern "C" fn(*mut c_void, *mut c_void) -> i32,
    pop_clip: unsafe extern "C" fn(*mut c_void) -> i32,
    push_opacity_layer: unsafe extern "C" fn(*mut c_void, f32) -> i32,
    pop_layer: unsafe extern "C" fn(*mut c_void) -> i32,
    begin_mask: unsafe extern "C" fn(*mut c_void, f32, f32, f32, f32, u32, u32) -> i32,
    end_mask: unsafe extern "C" fn(*mut c_void, *const f32, u32) -> i32,
    begin_composite_group: unsafe extern "C" fn(*mut c_void, u32, f32, u32) -> i32,
    end_composite_group: unsafe extern "C" fn(*mut c_void) -> i32,
    begin_clip_group: unsafe extern "C" fn(*mut c_void, *mut c_void) -> i32,
    end_clip_group: unsafe extern "C" fn(*mut c_void) -> i32,
    begin_composite_mask: unsafe extern "C" fn(*mut c_void, f32, f32, f32, f32, u32, u32) -> i32,
    end_composite_mask: unsafe extern "C" fn(*mut c_void, *const f32, u32) -> i32,
    set_luminosity_lut: unsafe extern "C" fn(*mut c_void, *const u8, u32, u32) -> i32,
    read_pixels: unsafe extern "C" fn(*mut c_void, *mut c_void, usize) -> i32,
    draw_bitmap: unsafe extern "C" fn(*mut c_void, *mut c_void, f32, f32, f32, f32, f32, u32) -> i32,
    fill_rect: unsafe extern "C" fn(*mut c_void, f32, f32, f32, f32, u32) -> i32,
    stroke_rect: unsafe extern "C" fn(*mut c_void, f32, f32, f32, f32, u32, f32) -> i32,
    fill_path: unsafe extern "C" fn(*mut c_void, *mut c_void, u32) -> i32,
    stroke_path: unsafe extern "C" fn(*mut c_void, *mut c_void, u32, f32) -> i32,
    stroke_path_styled: unsafe extern "C" fn(*mut c_void, *mut c_void, u32, f32, *mut c_void) -> i32,
    fill_linear_gradient: unsafe extern "C" fn(*mut c_void, *mut c_void, f32, f32, f32, f32, *const SpdfD2DGradientStop, u32) -> i32,
    fill_radial_gradient: unsafe extern "C" fn(*mut c_void, *mut c_void, f32, f32, f32, f32, f32, f32, *const SpdfD2DGradientStop, u32) -> i32,
    create_scene: unsafe extern "C" fn(*mut c_void, *const SpdfD2DSceneCommand, u32, *mut *mut c_void) -> i32,
    draw_scene: unsafe extern "C" fn(*mut c_void, *mut c_void, *const SpdfD2DTransform) -> i32,
    draw_scene_preview: Option<unsafe extern "C" fn(*mut c_void, *mut c_void, *const SpdfD2DTransform) -> i32>,
    retain_scene_overview: Option<unsafe extern "C" fn(*mut c_void, *mut c_void) -> i32>,
    draw_scene_motion: Option<unsafe extern "C" fn(*mut c_void, *mut c_void, *const SpdfD2DTransform, u32) -> i32>,
    draw_scene_cached: unsafe extern "C" fn(*mut c_void, *mut c_void, *const SpdfD2DTransform) -> i32,
    request_sharp: unsafe extern "C" fn(*mut c_void, *mut c_void, *const SpdfD2DTransform) -> i32,
    draw_sharp: unsafe extern "C" fn(*mut c_void, *mut c_void, *const SpdfD2DTransform) -> i32,
    draw_sharp_partial: unsafe extern "C" fn(*mut c_void, *mut c_void, *const SpdfD2DTransform) -> i32,
    take_drawn_tile_backends: Option<unsafe extern "C" fn(*mut c_void) -> u32>,
    sharp_event: Option<unsafe extern "C" fn(*mut c_void) -> *mut c_void>,
    sharp_status: unsafe extern "C" fn(*mut c_void) -> i32,
    sharp_margin_pending: Option<unsafe extern "C" fn(*mut c_void) -> i32>,
    cancel_sharp: unsafe extern "C" fn(*mut c_void),
    memory_statistics: Option<unsafe extern "C" fn(*mut c_void, *mut u64, u32) -> i32>,
    video_memory: Option<unsafe extern "C" fn(*mut c_void, *mut u64, *mut u64) -> i32>,
    set_document_night_lut: Option<unsafe extern "C" fn(*mut c_void, *const u8, u32, u32) -> i32>,
    apply_document_night: Option<unsafe extern "C" fn(*mut c_void, *const SpdfD2DNightPage, u32) -> i32>,
    document_night_pixels: Option<unsafe extern "C" fn(*const u8, u32, u32, u32, *const u8, *mut u8, u32) -> i32>,
    document_night_mask: Option<unsafe extern "C" fn(*const u8, u32, u32, u32, *mut u8, *mut u32) -> i32>,
    end_frame: unsafe extern "C" fn(*mut c_void) -> i32,
    end_frame_timed: Option<unsafe extern "C" fn(*mut c_void, *mut f64) -> i32>,
    set_scene_scratch_cache: Option<unsafe extern "C" fn(*mut c_void, *const u16, *const c_char, u64)>,
    import_rust_scene: Option<unsafe extern "C" fn(*mut c_void, *const u8, usize, f32, f32, *mut *mut c_void) -> i32>,
    import_packed_rust_scene: Option<unsafe extern "C" fn(*mut c_void, *const u8, usize, f32, f32, *mut *mut c_void, UnpackImageFn) -> i32>,
    begin_staged_upload: Option<unsafe extern "C" fn(*mut c_void, *mut *mut c_void) -> i32>,
    stage_bitmap: Option<unsafe extern "C" fn(*mut c_void, u32, u32, u32, u32, *const u8, usize, UnpackImageFn) -> i32>,
    stage_path: Option<unsafe extern "C" fn(*mut c_void, u32, u32, *const u8, usize) -> i32>,
    stage_group: Option<unsafe extern "C" fn(*mut c_void, u32, *const u8, usize) -> i32>,
    import_staged_rust_scene: Option<unsafe extern "C" fn(*mut c_void, *const u8, usize, f32, f32, *mut *mut c_void, UnpackImageFn, *mut c_void) -> i32>,
    end_staged_upload: Option<unsafe extern "C" fn(*mut c_void)>,
    destroy_bitmap: unsafe extern "C" fn(*mut c_void),
    destroy_path: unsafe extern "C" fn(*mut c_void),
    destroy_stroke_style: unsafe extern "C" fn(*mut c_void),
    destroy_scene: unsafe extern "C" fn(*mut c_void),
    destroy_surface: unsafe extern "C" fn(*mut c_void),
}

static DEFAULT_API: OnceLock<Result<&'static RendererApi, String>> = OnceLock::new();
static CUSTOM_APIS: Mutex<Option<HashMap<PathBuf, &'static RendererApi>>> = Mutex::new(None);
static FRAME_TIMING_ENABLED: AtomicBool = AtomicBool::new(false);
pub(crate) static TRACE_ENABLED: AtomicBool = AtomicBool::new(false);
static FRAME_TIMINGS: Mutex<Option<HashMap<&'static str, (u64, f64, f64, f64)>>> = Mutex::new(None);
static DIRECT_STORAGE_STARTED: AtomicBool = AtomicBool::new(false);
static STAGED_SLOT_ACTIVE: AtomicBool = AtomicBool::new(false);

fn default_library_path(py: Python<'_>) -> PyResult<PathBuf> {
    let sys = py.import("sys")?;
    let frozen = sys.getattr("frozen").is_ok_and(|v| v.is_truthy().unwrap_or(false));
    if frozen {
        let base: String = match sys.getattr("_MEIPASS") {
            Ok(p) => p.extract()?,
            Err(_) => PathBuf::from(sys.getattr("executable")?.extract::<String>()?)
                .parent()
                .map(|p| p.to_string_lossy().into_owned())
                .unwrap_or_default(),
        };
        return Ok(PathBuf::from(base).join("native").join("spdf_d2d_renderer.dll"));
    }
    let paths = py.import("pdfeditor.paths")?;
    let path: String = paths.call_method1("resource", ("native", "bin", "spdf_d2d_renderer.dll"))?.extract()?;
    Ok(PathBuf::from(path))
}

#[cfg(windows)]
unsafe fn get_opt_proc<T>(module: *mut c_void, name: &str) -> Option<T> {
    let cname = CString::new(name).ok()?;
    let ptr = win32::GetProcAddress(module, cname.as_ptr());
    if ptr.is_null() {
        None
    } else {
        Some(std::mem::transmute_copy(&ptr))
    }
}

#[cfg(windows)]
unsafe fn get_req_proc<T>(module: *mut c_void, name: &str) -> Result<T, String> {
    get_opt_proc(module, name).ok_or_else(|| format!("missing native symbol {name}"))
}

#[cfg(windows)]
fn load_api_from_path(path: &Path) -> Result<&'static RendererApi, String> {
    if let Ok(guard) = CUSTOM_APIS.lock() {
        if let Some(map) = guard.as_ref() {
            if let Some(&api) = map.get(path) {
                return Ok(api);
            }
        }
    }
    let mut wide: Vec<u16> = path.as_os_str().to_string_lossy().encode_utf16().collect();
    wide.push(0);
    let module = unsafe { win32::LoadLibraryW(wide.as_ptr()) };
    if module.is_null() {
        return Err(format!("unable to load native renderer: {}", path.display()));
    }
    unsafe {
        let abi_version: unsafe extern "C" fn() -> u32 = get_req_proc(module, "spdf_d2d_abi_version")?;
        if abi_version() != GPU_ABI_VERSION {
            return Err("native renderer ABI mismatch".into());
        }
        let api = Box::leak(Box::new(RendererApi {
            module: module as usize,
            abi_version,
            probe: get_req_proc(module, "spdf_d2d_probe")?,
            create_surface: get_req_proc(module, "spdf_d2d_create_surface")?,
            resize_surface: get_req_proc(module, "spdf_d2d_resize_surface")?,
            clear_surface: get_req_proc(module, "spdf_d2d_clear_surface")?,
            begin_frame: get_req_proc(module, "spdf_d2d_begin_frame")?,
            set_transform: get_req_proc(module, "spdf_d2d_set_transform")?,
            create_bitmap: get_req_proc(module, "spdf_d2d_create_bitmap")?,
            create_path: get_req_proc(module, "spdf_d2d_create_path")?,
            create_geometry_group: get_req_proc(module, "spdf_d2d_create_geometry_group")?,
            create_stroke_style: get_req_proc(module, "spdf_d2d_create_stroke_style")?,
            create_stroked_path: get_req_proc(module, "spdf_d2d_create_stroked_path")?,
            push_clip_path: get_req_proc(module, "spdf_d2d_push_clip_path")?,
            pop_clip: get_req_proc(module, "spdf_d2d_pop_clip")?,
            push_opacity_layer: get_req_proc(module, "spdf_d2d_push_opacity_layer")?,
            pop_layer: get_req_proc(module, "spdf_d2d_pop_layer")?,
            begin_mask: get_req_proc(module, "spdf_d2d_begin_mask")?,
            end_mask: get_req_proc(module, "spdf_d2d_end_mask")?,
            begin_composite_group: get_req_proc(module, "spdf_d2d_begin_composite_group")?,
            end_composite_group: get_req_proc(module, "spdf_d2d_end_composite_group")?,
            begin_clip_group: get_req_proc(module, "spdf_d2d_begin_clip_group")?,
            end_clip_group: get_req_proc(module, "spdf_d2d_end_clip_group")?,
            begin_composite_mask: get_req_proc(module, "spdf_d2d_begin_composite_mask")?,
            end_composite_mask: get_req_proc(module, "spdf_d2d_end_composite_mask")?,
            set_luminosity_lut: get_req_proc(module, "spdf_d2d_set_luminosity_lut")?,
            read_pixels: get_req_proc(module, "spdf_d2d_read_pixels")?,
            draw_bitmap: get_req_proc(module, "spdf_d2d_draw_bitmap")?,
            fill_rect: get_req_proc(module, "spdf_d2d_fill_rect")?,
            stroke_rect: get_req_proc(module, "spdf_d2d_stroke_rect")?,
            fill_path: get_req_proc(module, "spdf_d2d_fill_path")?,
            stroke_path: get_req_proc(module, "spdf_d2d_stroke_path")?,
            stroke_path_styled: get_req_proc(module, "spdf_d2d_stroke_path_styled")?,
            fill_linear_gradient: get_req_proc(module, "spdf_d2d_fill_linear_gradient")?,
            fill_radial_gradient: get_req_proc(module, "spdf_d2d_fill_radial_gradient")?,
            create_scene: get_req_proc(module, "spdf_d2d_create_scene")?,
            draw_scene: get_req_proc(module, "spdf_d2d_draw_scene")?,
            draw_scene_preview: get_opt_proc(module, "spdf_d2d_draw_scene_preview"),
            retain_scene_overview: get_opt_proc(module, "spdf_d2d_retain_scene_overview"),
            draw_scene_motion: get_opt_proc(module, "spdf_d2d_draw_scene_motion"),
            draw_scene_cached: get_req_proc(module, "spdf_d2d_draw_scene_cached")?,
            request_sharp: get_req_proc(module, "spdf_d2d_request_sharp")?,
            draw_sharp: get_req_proc(module, "spdf_d2d_draw_sharp")?,
            draw_sharp_partial: get_req_proc(module, "spdf_d2d_draw_sharp_partial")?,
            take_drawn_tile_backends: get_opt_proc(module, "spdf_d2d_take_drawn_tile_backends"),
            sharp_event: get_opt_proc(module, "spdf_d2d_sharp_event"),
            sharp_status: get_req_proc(module, "spdf_d2d_sharp_status")?,
            sharp_margin_pending: get_opt_proc(module, "spdf_d2d_sharp_margin_pending"),
            cancel_sharp: get_req_proc(module, "spdf_d2d_cancel_sharp")?,
            memory_statistics: get_opt_proc(module, "spdf_d2d_memory_statistics"),
            video_memory: get_opt_proc(module, "spdf_d2d_video_memory"),
            set_document_night_lut: get_opt_proc(module, "spdf_d2d_set_document_night_lut"),
            apply_document_night: get_opt_proc(module, "spdf_d2d_apply_document_night"),
            document_night_pixels: get_opt_proc(module, "spdf_d2d_document_night_pixels")
                .or_else(|| get_opt_proc(module, "spdf_document_night_pixels")),
            document_night_mask: get_opt_proc(module, "spdf_d2d_document_night_mask")
                .or_else(|| get_opt_proc(module, "spdf_document_night_mask")),
            end_frame: get_req_proc(module, "spdf_d2d_end_frame")?,
            end_frame_timed: get_opt_proc(module, "spdf_d2d_end_frame_timed"),
            set_scene_scratch_cache: get_opt_proc(module, "spdf_d2d_set_scene_scratch_cache"),
            import_rust_scene: get_opt_proc(module, "spdf_d2d_import_rust_scene"),
            import_packed_rust_scene: get_opt_proc(module, "spdf_d2d_import_packed_rust_scene"),
            begin_staged_upload: get_opt_proc(module, "spdf_d2d_begin_staged_upload"),
            stage_bitmap: get_opt_proc(module, "spdf_d2d_stage_bitmap"),
            stage_path: get_opt_proc(module, "spdf_d2d_stage_path"),
            stage_group: get_opt_proc(module, "spdf_d2d_stage_group"),
            import_staged_rust_scene: get_opt_proc(module, "spdf_d2d_import_staged_rust_scene"),
            end_staged_upload: get_opt_proc(module, "spdf_d2d_end_staged_upload"),
            destroy_bitmap: get_req_proc(module, "spdf_d2d_destroy_bitmap")?,
            destroy_path: get_req_proc(module, "spdf_d2d_destroy_path")?,
            destroy_stroke_style: get_req_proc(module, "spdf_d2d_destroy_stroke_style")?,
            destroy_scene: get_req_proc(module, "spdf_d2d_destroy_scene")?,
            destroy_surface: get_req_proc(module, "spdf_d2d_destroy_surface")?,
        }));
        if let Ok(mut guard) = CUSTOM_APIS.lock() {
            guard.get_or_insert_with(HashMap::new).insert(path.to_path_buf(), api);
        }
        Ok(api)
    }
}

#[cfg(not(windows))]
fn load_api_from_path(_path: &Path) -> Result<&'static RendererApi, String> {
    Err("DirectX GPU backend is available only on Windows".into())
}

fn default_api(py: Python<'_>) -> PyResult<&'static RendererApi> {
    let path = default_library_path(py)?;
    let res = DEFAULT_API.get_or_init(|| load_api_from_path(&path));
    res.as_ref().copied().map_err(|e| PyOSError::new_err(e.clone()))
}

fn api_for(py: Python<'_>, custom: Option<&str>) -> PyResult<&'static RendererApi> {
    if let Some(p) = custom {
        load_api_from_path(Path::new(p)).map_err(PyOSError::new_err)
    } else {
        default_api(py)
    }
}

fn check_hr(hr: i32, op: &str) -> PyResult<()> {
    if hr < 0 {
        Err(PyOSError::new_err(format!("{op} failed: HRESULT 0x{:08X}", hr as u32)))
    } else {
        Ok(())
    }
}

fn driver_name(driver: u32) -> &'static str {
    match driver {
        0 => "none",
        1 => "hardware",
        2 => "warp",
        _ => "unknown",
    }
}

fn utf16z_string(buf: &[u16]) -> String {
    let len = buf.iter().position(|&c| c == 0).unwrap_or(buf.len());
    String::from_utf16_lossy(&buf[..len])
}

pub(crate) fn unpack_transform(values: [f64; 6]) -> SpdfD2DTransform {
    SpdfD2DTransform {
        m11: values[0] as f32,
        m12: values[1] as f32,
        m21: values[2] as f32,
        m22: values[3] as f32,
        dx: values[4] as f32,
        dy: values[5] as f32,
    }
}

fn pack_path_commands(commands: &Bound<'_, PyAny>) -> PyResult<Vec<SpdfD2DPathCommand>> {
    if commands.get_type().name().is_ok_and(|n| n == "PackedCommands") {
        let data_obj = commands.getattr("data")?;
        let data = data_obj.cast::<PyBytes>()?.as_bytes();
        let mut out = Vec::new();
        let mut offset = 0usize;
        while offset < data.len() {
            let kind = data[offset] as u32;
            offset += 1;
            let coords = match kind {
                1 | 2 => 2,
                3 => 6,
                4 => 0,
                _ => return Err(PyValueError::new_err("invalid packed path tag")),
            };
            if data.len() - offset < coords * 8 {
                return Err(PyValueError::new_err("truncated packed path"));
            }
            let mut pts = [0.0f32; 6];
            for item in pts.iter_mut().take(coords) {
                let mut bytes = [0u8; 8];
                bytes.copy_from_slice(&data[offset..offset + 8]);
                offset += 8;
                *item = f64::from_le_bytes(bytes) as f32;
            }
            out.push(SpdfD2DPathCommand { kind, points: pts });
        }
        if out.is_empty() {
            return Err(PyValueError::new_err("Direct2D path cannot be empty"));
        }
        return Ok(out);
    }
    let iter = commands.try_iter()?;
    let mut out = Vec::new();
    for entry in iter {
        let entry = entry?;
        let seq = entry.cast::<PyTuple>()?;
        if seq.is_empty() {
            return Err(PyValueError::new_err("invalid Direct2D path command"));
        }
        let kind_str: String = seq.get_item(0)?.extract()?;
        let (kind, coords) = match kind_str.as_str() {
            "move" => (1u32, 2usize),
            "line" => (2, 2),
            "cubic" => (3, 6),
            "close" => (4, 0),
            _ => return Err(PyValueError::new_err("invalid Direct2D path command")),
        };
        if seq.len() != coords + 1 {
            return Err(PyValueError::new_err("invalid Direct2D path command"));
        }
        let mut pts = [0.0f32; 6];
        for (i, pt) in pts.iter_mut().take(coords).enumerate() {
            *pt = seq.get_item(1 + i)?.extract::<f64>()? as f32;
        }
        out.push(SpdfD2DPathCommand { kind, points: pts });
    }
    if out.is_empty() {
        return Err(PyValueError::new_err("Direct2D path cannot be empty"));
    }
    Ok(out)
}

fn pack_stops(stops: &Bound<'_, PyAny>) -> PyResult<Vec<SpdfD2DGradientStop>> {
    let mut out = Vec::new();
    for item in stops.try_iter()? {
        let (pos, argb): (f64, u64) = item?.extract()?;
        out.push(SpdfD2DGradientStop {
            position: pos as f32,
            argb: (argb & 0xffff_ffff) as u32,
        });
    }
    if out.len() < 2 {
        return Err(PyValueError::new_err("Direct2D gradient requires at least two stops"));
    }
    Ok(out)
}

fn record_timing(name: &'static str, ms: f64) {
    if ms < 0.0 {
        return;
    }
    if let Ok(mut guard) = FRAME_TIMINGS.lock() {
        let map = guard.get_or_insert_with(HashMap::new);
        let entry = map.entry(name).or_insert((0, 0.0, ms, ms));
        entry.0 += 1;
        entry.1 += ms;
        if ms < entry.2 {
            entry.2 = ms;
        }
        if ms > entry.3 {
            entry.3 = ms;
        }
    }
}

struct OwnedHandle {
    handle: AtomicUsize,
    destroy: unsafe extern "C" fn(*mut c_void),
}

impl OwnedHandle {
    fn new(handle: *mut c_void, destroy: unsafe extern "C" fn(*mut c_void)) -> Arc<Self> {
        Arc::new(Self {
            handle: AtomicUsize::new(handle as usize),
            destroy,
        })
    }

    fn raw(&self) -> usize {
        self.handle.load(Ordering::Acquire)
    }

    fn ptr(&self) -> *mut c_void {
        self.raw() as *mut c_void
    }

    fn is_closed(&self) -> bool {
        self.raw() == 0
    }

    fn close(&self) {
        let raw = self.handle.swap(0, Ordering::AcqRel);
        if raw != 0 {
            unsafe { (self.destroy)(raw as *mut c_void) };
        }
    }
}

impl Drop for OwnedHandle {
    fn drop(&mut self) {
        self.close();
    }
}

#[pyclass(frozen, module = "pdfeditor._path_packer")]
#[derive(Clone)]
pub struct GpuBackendInfo {
    #[pyo3(get)]
    pub available: bool,
    #[pyo3(get)]
    pub driver: String,
    #[pyo3(get)]
    pub feature_level: u32,
    #[pyo3(get)]
    pub adapter_name: String,
    #[pyo3(get)]
    pub hresult: i32,
    #[pyo3(get)]
    pub reason: String,
}

#[pymethods]
impl GpuBackendInfo {
    #[getter]
    fn is_dx12(&self) -> bool {
        self.available && self.driver == "hardware" && self.feature_level >= 0xC000
    }

    fn __repr__(&self) -> String {
        format!(
            "GpuBackendInfo(available={}, driver='{}', feature_level={}, adapter_name='{}', hresult={}, reason='{}')",
            self.available, self.driver, self.feature_level, self.adapter_name, self.hresult, self.reason
        )
    }
}

#[pyclass(module = "pdfeditor._path_packer")]
pub struct GpuBitmap {
    surface_id: usize,
    handle: Arc<OwnedHandle>,
    #[pyo3(get)]
    pub width: u32,
    #[pyo3(get)]
    pub height: u32,
}

#[pymethods]
impl GpuBitmap {
    #[getter]
    pub fn closed(&self) -> bool {
        self.handle.is_closed()
    }

    pub fn close(&self) {
        self.handle.close();
    }
}

#[pyclass(module = "pdfeditor._path_packer")]
pub struct GpuPath {
    surface_id: usize,
    handle: Arc<OwnedHandle>,
}

#[pymethods]
impl GpuPath {
    #[getter]
    fn closed(&self) -> bool {
        self.handle.is_closed()
    }

    fn close(&self) {
        self.handle.close();
    }
}

#[pyclass(module = "pdfeditor._path_packer")]
pub struct GpuStrokeStyle {
    surface_id: usize,
    handle: Arc<OwnedHandle>,
}

#[pymethods]
impl GpuStrokeStyle {
    #[getter]
    fn closed(&self) -> bool {
        self.handle.is_closed()
    }

    fn close(&self) {
        self.handle.close();
    }
}

// Reader zoom timing uses WeakKeyDictionary so the cache never owns a scene.
#[pyclass(weakref, module = "pdfeditor._path_packer")]
pub struct GpuScene {
    surface_id: usize,
    api: &'static RendererApi,
    handle: Arc<OwnedHandle>,
}

impl GpuScene {
    pub(crate) fn raw_handle(&self) -> usize {
        self.handle.raw()
    }
}

#[pymethods]
impl GpuScene {
    #[getter]
    pub fn closed(&self) -> bool {
        self.handle.is_closed()
    }

    #[pyo3(signature = (document, page, raster_scale))]
    pub fn configure_scratch_cache(
        &self,
        py: Python<'_>,
        document: &Bound<'_, PyAny>,
        page: usize,
        raster_scale: f64,
    ) -> PyResult<()> {
        let Some(configure) = self.api.set_scene_scratch_cache else {
            return Ok(());
        };
        if self.closed() || document.is_none() {
            return Ok(());
        }
        let key: Option<String> = match document.call_method1("gpu_scene_disk_cache_key", (page, raster_scale)) {
            Ok(v) => v.extract().ok().flatten(),
            Err(_) => return Ok(()),
        };
        let Some(key) = key else {
            return Ok(());
        };
        if key.is_empty() {
            return Ok(());
        }
        let Ok(ckey) = CString::new(key) else {
            return Ok(());
        };
        let paths = py.import("pdfeditor.paths")?;
        let settings = py.import("pdfeditor.settings")?;
        let user_data: String = paths.call_method0("user_data_dir")?.extract()?;
        let root = PathBuf::from(user_data).join("cache").join("direct-storage");
        let mb: u64 = settings.call_method0("disk_cache_mb")?.extract()?;
        let budget = (mb.saturating_mul(1024 * 1024) / 8).min(128 * 1024 * 1024);
        let mut wide: Vec<u16> = root.as_os_str().to_string_lossy().encode_utf16().collect();
        wide.push(0);
        unsafe {
            configure(self.handle.ptr(), wide.as_ptr(), ckey.as_ptr(), budget);
        }
        Ok(())
    }

    pub fn close(&self) {
        self.handle.close();
    }

    fn __enter__(slf: PyRef<'_, Self>) -> PyRef<'_, Self> {
        slf
    }

    fn __exit__(
        &self,
        _exc_type: &Bound<'_, PyAny>,
        _exc_val: &Bound<'_, PyAny>,
        _exc_tb: &Bound<'_, PyAny>,
    ) {
        self.close();
    }
}

struct StagedShared {
    stop: AtomicBool,
    closing: AtomicBool,
    done: AtomicBool,
    uploaded: AtomicUsize,
    uploaded_groups: AtomicUsize,
    error: Mutex<Option<String>>,
    cleanup: Mutex<Option<PathBuf>>,
    stage_handle: AtomicUsize,
    api: &'static RendererApi,
}

impl StagedShared {
    fn release_native(&self) {
        let h = self.stage_handle.swap(0, Ordering::AcqRel);
        if h != 0 {
            if let Some(end_fn) = self.api.end_staged_upload {
                unsafe { end_fn(h as *mut c_void) };
            }
            STAGED_SLOT_ACTIVE.store(false, Ordering::Release);
        }
        if let Ok(mut guard) = self.cleanup.lock() {
            if let Some(dir) = guard.take() {
                let _ = std::fs::remove_dir_all(dir);
            }
        }
    }
}

impl Drop for StagedShared {
    fn drop(&mut self) {
        self.stop.store(true, Ordering::Release);
        self.release_native();
    }
}

#[pyclass(module = "pdfeditor._path_packer")]
pub struct GpuStagedUpload {
    #[pyo3(get)]
    surface: Py<GpuSurface>,
    shared: Arc<StagedShared>,
    thread: Mutex<Option<JoinHandle<()>>>,
}

#[pymethods]
impl GpuStagedUpload {
    #[getter]
    fn uploaded(&self) -> usize {
        self.shared.uploaded.load(Ordering::Acquire)
    }

    #[getter]
    fn uploaded_groups(&self) -> usize {
        self.shared.uploaded_groups.load(Ordering::Acquire)
    }

    fn seal(&self) {
        self.shared.stop.store(true, Ordering::Release);
    }

    fn done(&self) -> bool {
        self.shared.done.load(Ordering::Acquire)
    }

    fn create_scene(&self, py: Python<'_>, scene: &Bound<'_, PyAny>, width: f32, height: f32) -> PyResult<Option<Py<GpuScene>>> {
        if !self.done() || self.shared.closing.load(Ordering::Acquire) {
            return Ok(None);
        }
        if let Some(handle) = self.thread.lock().ok().and_then(|mut g| g.take()) {
            let _ = handle.join();
        }
        if self.shared.error.lock().ok().and_then(|g| g.clone()).is_some() {
            return Ok(None);
        }
        if self.uploaded() == 0 {
            return Ok(None);
        }
        let stage_ptr = self.shared.stage_handle.load(Ordering::Acquire) as *mut c_void;
        if stage_ptr.is_null() {
            return Ok(None);
        }
        let Some(import_staged) = self.shared.api.import_staged_rust_scene else {
            return Ok(None);
        };
        let surf_ref = self.surface.borrow(py);
        if surf_ref.closed() {
            return Ok(None);
        }
        let requires_lum: bool = scene.getattr("requires_luminosity")?.extract()?;
        if requires_lum {
            surf_ref.ensure_luminosity_table(py)?;
        }
        let payload_obj = scene.call_method0("to_bytes")?;
        let payload = payload_obj.cast::<PyBytes>()?.as_bytes();
        let mut scene_ptr: *mut c_void = std::ptr::null_mut();
        let hr = unsafe {
            import_staged(
                surf_ref.ptr(),
                payload.as_ptr(),
                payload.len(),
                width,
                height,
                &mut scene_ptr,
                crate::leaflet_unpack_image,
                stage_ptr,
            )
        };
        if hr < 0 {
            return Ok(None);
        }
        let owned = OwnedHandle::new(scene_ptr, self.shared.api.destroy_scene);
        surf_ref.track_child(&owned);
        let obj = Py::new(py, GpuScene {
            surface_id: surf_ref.raw(),
            api: self.shared.api,
            handle: owned,
        })?;
        Ok(Some(obj))
    }

    #[pyo3(signature = (cleanup=None))]
    fn close(&self, cleanup: Option<String>) {
        if let Some(dir) = cleanup {
            if let Ok(mut guard) = self.shared.cleanup.lock() {
                *guard = Some(PathBuf::from(dir));
            }
        }
        if !self.shared.closing.swap(true, Ordering::AcqRel) {
            self.shared.stop.store(true, Ordering::Release);
            let done_now = self.done();
            if done_now {
                if let Some(handle) = self.thread.lock().ok().and_then(|mut g| g.take()) {
                    let _ = handle.join();
                }
                self.shared.release_native();
            } else {
                let shared = Arc::clone(&self.shared);
                let handle = self.thread.lock().ok().and_then(|mut g| g.take());
                thread::spawn(move || {
                    if let Some(h) = handle {
                        let _ = h.join();
                    }
                    shared.release_native();
                });
            }
        }
    }
}

#[pyclass(module = "pdfeditor._path_packer")]
pub struct GpuSurface {
    api: &'static RendererApi,
    handle: AtomicUsize,
    info_val: GpuBackendInfo,
    children: Mutex<Vec<std::sync::Weak<OwnedHandle>>>,
    document_night_ready: AtomicBool,
    luminosity_sig: Mutex<Option<Py<PyAny>>>,
}

impl GpuSurface {
    fn raw(&self) -> usize {
        self.handle.load(Ordering::Acquire)
    }

    fn ptr(&self) -> *mut c_void {
        self.raw() as *mut c_void
    }

    fn ensure_open(&self) -> PyResult<*mut c_void> {
        let raw = self.raw();
        if raw == 0 {
            Err(PyRuntimeError::new_err("GPU surface is closed"))
        } else {
            Ok(raw as *mut c_void)
        }
    }

    fn track_child(&self, child: &Arc<OwnedHandle>) {
        if let Ok(mut list) = self.children.lock() {
            if list.len() > 256 {
                list.retain(|w| w.strong_count() > 0);
            }
            list.push(Arc::downgrade(child));
        }
    }

    fn ensure_luminosity_table(&self, py: Python<'_>) -> PyResult<()> {
        let gpu_color = py.import("pdfeditor.gpu_color")?;
        let (signature, edge, data): (Bound<'_, PyAny>, u32, Bound<'_, PyBytes>) =
            gpu_color.call_method0("luminosity_lut")?.extract()?;
        let mut guard = self.luminosity_sig.lock().map_err(|_| PyRuntimeError::new_err("lock poisoned"))?;
        let matches = guard.as_ref().is_some_and(|prev| prev.bind(py).eq(&signature).unwrap_or(false));
        if !matches {
            let surf = self.ensure_open()?;
            let bytes = data.as_bytes();
            let hr = unsafe { (self.api.set_luminosity_lut)(surf, bytes.as_ptr(), bytes.len() as u32, edge) };
            check_hr(hr, "Direct2D mask color table")?;
            *guard = Some(signature.unbind());
        }
        Ok(())
    }

    pub(crate) fn begin_frame_fast(&self, argb: u32) -> PyResult<()> {
        let surf = self.ensure_open()?;
        let hr = unsafe { (self.api.begin_frame)(surf, argb) };
        check_hr(hr, "GPU frame start")
    }

    pub(crate) fn end_frame_fast(&self) -> PyResult<()> {
        let surf = self.ensure_open()?;
        let timed = if FRAME_TIMING_ENABLED.load(Ordering::Relaxed) {
            self.api.end_frame_timed
        } else {
            None
        };
        let hr = if let Some(timed_fn) = timed {
            let mut timings = [-1.0f64; 2];
            let res = unsafe { timed_fn(surf, timings.as_mut_ptr()) };
            let draw_label = if self.info_val.feature_level >= 0xC000 {
                "DX12 Frame Submit"
            } else {
                "D2D EndDraw"
            };
            record_timing(draw_label, timings[0]);
            record_timing("DXGI Present", timings[1]);
            res
        } else {
            unsafe { (self.api.end_frame)(surf) }
        };
        check_hr(hr, "GPU frame presentation")
    }

    pub(crate) fn resize_fast(&self, width: u32, height: u32, dpi: f32) -> PyResult<()> {
        let surf = self.ensure_open()?;
        let hr = unsafe { (self.api.resize_surface)(surf, width.max(1), height.max(1), dpi) };
        check_hr(hr, "GPU surface resize")
    }

    pub(crate) fn set_transform_fast(&self, t: SpdfD2DTransform) -> PyResult<()> {
        let surf = self.ensure_open()?;
        let hr = unsafe { (self.api.set_transform)(surf, t.m11, t.m12, t.m21, t.m22, t.dx, t.dy) };
        check_hr(hr, "GPU transform")
    }

    pub(crate) fn fill_rect_fast(&self, l: f32, t: f32, r: f32, b: f32, argb: u32) -> PyResult<()> {
        let surf = self.ensure_open()?;
        let hr = unsafe { (self.api.fill_rect)(surf, l, t, r, b, argb) };
        check_hr(hr, "GPU rectangle fill")
    }

    pub(crate) fn stroke_rect_fast(&self, l: f32, t: f32, r: f32, b: f32, argb: u32, width: f32) -> PyResult<()> {
        let surf = self.ensure_open()?;
        let hr = unsafe { (self.api.stroke_rect)(surf, l, t, r, b, argb, width) };
        check_hr(hr, "GPU rectangle stroke")
    }

    pub(crate) fn draw_bitmap_raw(&self, bmp: &GpuBitmap, l: f32, t: f32, r: f32, b: f32, opacity: f32, interpolate: bool) -> PyResult<()> {
        let surf = self.ensure_open()?;
        if bmp.closed() || bmp.surface_id != surf as usize {
            return Err(PyValueError::new_err("bitmap does not belong to this GPU surface"));
        }
        let hr = unsafe { (self.api.draw_bitmap)(surf, bmp.handle.ptr(), l, t, r, b, opacity, u32::from(interpolate)) };
        check_hr(hr, "GPU bitmap draw")
    }

    pub(crate) fn draw_scene_raw(&self, scene: &GpuScene, t: &SpdfD2DTransform, reuse_groups: bool, motion: u32) -> PyResult<()> {
        let surf = self.ensure_open()?;
        if scene.closed() || scene.surface_id != surf as usize {
            return Err(PyValueError::new_err("scene does not belong to this GPU surface"));
        }
        if motion > 0 && reuse_groups {
            if let Some(draw) = self.api.draw_scene_motion {
                return check_hr(unsafe { draw(surf, scene.handle.ptr(), t, motion) }, "GPU motion replay");
            }
        }
        let fn_ptr = if reuse_groups { self.api.draw_scene_cached } else { self.api.draw_scene };
        let hr = unsafe { fn_ptr(surf, scene.handle.ptr(), t) };
        check_hr(hr, "GPU retained scene replay")
    }

    pub(crate) fn draw_scene_preview_raw(&self, scene: Option<&GpuScene>, t: &SpdfD2DTransform) -> PyResult<bool> {
        let surf = self.ensure_open()?;
        let Some(fn_ptr) = self.api.draw_scene_preview else {
            return Ok(false);
        };
        let scene_ptr = match scene {
            Some(s) => {
                if s.closed() || s.surface_id != surf as usize {
                    return Err(PyValueError::new_err("scene does not belong to this GPU surface"));
                }
                s.handle.ptr()
            }
            None => std::ptr::null_mut(),
        };
        let hr = unsafe { fn_ptr(surf, scene_ptr, t) };
        check_hr(hr, "GPU zoom preview")?;
        Ok(hr == 0)
    }

    pub(crate) fn draw_sharp_raw(&self, scene: &GpuScene, t: &SpdfD2DTransform) -> PyResult<bool> {
        let surf = self.ensure_open()?;
        if scene.closed() || scene.surface_id != surf as usize {
            return Err(PyValueError::new_err("scene does not belong to this GPU surface"));
        }
        let hr = unsafe { (self.api.draw_sharp)(surf, scene.handle.ptr(), t) };
        check_hr(hr, "GPU sharp frame")?;
        Ok(hr == 0)
    }

    pub(crate) fn draw_sharp_partial_raw(&self, scene: &GpuScene, t: &SpdfD2DTransform) -> PyResult<bool> {
        let surf = self.ensure_open()?;
        if scene.closed() || scene.surface_id != surf as usize {
            return Err(PyValueError::new_err("scene does not belong to this GPU surface"));
        }
        let hr = unsafe { (self.api.draw_sharp_partial)(surf, scene.handle.ptr(), t) };
        check_hr(hr, "GPU sharp frame")?;
        Ok(hr == 0)
    }

    pub(crate) fn request_sharp_raw(&self, scene: &GpuScene, t: &SpdfD2DTransform) -> PyResult<bool> {
        let surf = self.ensure_open()?;
        if scene.closed() || scene.surface_id != surf as usize {
            return Err(PyValueError::new_err("scene does not belong to this GPU surface"));
        }
        let hr = unsafe { (self.api.request_sharp)(surf, scene.handle.ptr(), t) };
        check_hr(hr, "GPU sharp frame")?;
        Ok(hr == 0)
    }

    pub(crate) fn sharp_status_raw(&self) -> PyResult<i32> {
        let raw = self.raw();
        if raw == 0 {
            return Ok(0);
        }
        let hr = unsafe { (self.api.sharp_status)(raw as *mut c_void) };
        check_hr(hr, "GPU sharp frame preparation")?;
        Ok(hr)
    }

    pub(crate) fn sharp_margin_pending_raw(&self) -> bool {
        let raw = self.raw();
        if raw == 0 {
            return false;
        }
        match self.api.sharp_margin_pending {
            Some(fn_ptr) => unsafe { fn_ptr(raw as *mut c_void) != 0 },
            None => false,
        }
    }

    pub(crate) fn cancel_sharp_raw(&self) {
        let raw = self.raw();
        if raw != 0 {
            unsafe { (self.api.cancel_sharp)(raw as *mut c_void) };
        }
    }

    pub(crate) fn take_drawn_tile_backends_raw(&self) -> u32 {
        let raw = self.raw();
        if raw == 0 {
            return 0;
        }
        match self.api.take_drawn_tile_backends {
            Some(fn_ptr) => unsafe { fn_ptr(raw as *mut c_void) },
            None => 0,
        }
    }

    pub(crate) fn video_memory_raw(&self) -> Option<(u64, u64)> {
        let raw = self.raw();
        if raw == 0 {
            return None;
        }
        let fn_ptr = self.api.video_memory?;
        let mut budget = 0u64;
        let mut usage = 0u64;
        let hr = unsafe { fn_ptr(raw as *mut c_void, &mut budget, &mut usage) };
        if hr < 0 { None } else { Some((budget, usage)) }
    }

    pub(crate) fn release_document_night_raw(&self) -> PyResult<()> {
        let raw = self.raw();
        if raw != 0 {
            if let Some(setter) = self.api.set_document_night_lut {
                let hr = unsafe { setter(raw as *mut c_void, std::ptr::null(), 0, 0) };
                check_hr(hr, "release document night resources")?;
            }
        }
        self.document_night_ready.store(false, Ordering::Release);
        Ok(())
    }

    pub(crate) fn apply_document_night_raw(&self, entries: &[SpdfD2DNightPage]) -> PyResult<bool> {
        let surf = self.ensure_open()?;
        let (Some(apply_fn), Some(setter)) = (self.api.apply_document_night, self.api.set_document_night_lut) else {
            return Ok(false);
        };
        if entries.is_empty() {
            return Ok(false);
        }
        if !self.document_night_ready.load(Ordering::Acquire) {
            let hr = unsafe { setter(surf, std::ptr::null(), 0, 33) };
            check_hr(hr, "document night color table")?;
            self.document_night_ready.store(true, Ordering::Release);
        }
        let hr = unsafe { apply_fn(surf, entries.as_ptr(), entries.len() as u32) };
        check_hr(hr, "document night display")?;
        Ok(hr == 0)
    }

    pub(crate) fn create_bitmap_raw(&self, py: Python<'_>, data: &[u8], width: u32, height: u32, stride: u32) -> PyResult<Py<GpuBitmap>> {
        let surf = self.ensure_open()?;
        if width == 0 || height == 0 || stride < width * 4 || data.len() < (stride as usize) * (height as usize) {
            return Err(PyValueError::new_err("invalid BGRA bitmap dimensions or stride"));
        }
        let mut handle: *mut c_void = std::ptr::null_mut();
        let hr = unsafe { (self.api.create_bitmap)(surf, data.as_ptr() as *const c_void, width, height, stride, &mut handle) };
        check_hr(hr, "GPU bitmap creation")?;
        let owned = OwnedHandle::new(handle, self.api.destroy_bitmap);
        self.track_child(&owned);
        Py::new(py, GpuBitmap {
            surface_id: surf as usize,
            handle: owned,
            width,
            height,
        })
    }

    pub(crate) fn create_rust_scene_raw(&self, py: Python<'_>, compiled: &Bound<'_, PyAny>, width: f32, height: f32) -> PyResult<Py<GpuScene>> {
        let surf = self.ensure_open()?;
        let packed: bool = compiled.getattr("packed_images").and_then(|v| v.extract()).unwrap_or(false);
        let requires_lum: bool = compiled.getattr("requires_luminosity")?.extract()?;
        if requires_lum {
            self.ensure_luminosity_table(py)?;
        }
        let payload_obj = compiled.call_method0("to_bytes")?;
        let payload = payload_obj.cast::<PyBytes>()?.as_bytes();
        let mut handle: *mut c_void = std::ptr::null_mut();
        let hr = if packed {
            let fn_ptr = self.api.import_packed_rust_scene
                .ok_or_else(|| PyRuntimeError::new_err("native renderer has no packed Rust scene importer"))?;
            unsafe { fn_ptr(surf, payload.as_ptr(), payload.len(), width, height, &mut handle, crate::leaflet_unpack_image) }
        } else {
            let fn_ptr = self.api.import_rust_scene
                .ok_or_else(|| PyRuntimeError::new_err("native renderer has no Rust scene import adapter"))?;
            unsafe { fn_ptr(surf, payload.as_ptr(), payload.len(), width, height, &mut handle) }
        };
        check_hr(hr, "Rust compiled scene upload")?;
        let owned = OwnedHandle::new(handle, self.api.destroy_scene);
        self.track_child(&owned);
        Py::new(py, GpuScene {
            surface_id: surf as usize,
            api: self.api,
            handle: owned,
        })
    }

    pub(crate) fn is_hardware(&self) -> bool {
        self.info_val.driver == "hardware"
    }

    pub(crate) fn apply_document_night_py(&self, pages: &Bound<'_, PyAny>) -> PyResult<bool> {
        let surf = self.ensure_open()?;
        let mut entries: Vec<SpdfD2DNightPage> = Vec::new();
        for item in pages.try_iter()? {
            let (mask, transform, w, h): (PyRef<'_, GpuBitmap>, [f64; 6], f64, f64) = item?.extract()?;
            if mask.closed() || mask.surface_id != surf as usize {
                return Err(PyValueError::new_err("night mask does not belong to this surface"));
            }
            entries.push(SpdfD2DNightPage {
                mask: mask.handle.ptr(),
                transform: unpack_transform(transform),
                width: w as f32,
                height: h as f32,
            });
        }
        self.apply_document_night_raw(&entries)
    }

    pub(crate) fn close_raw(&self) {
        if let Ok(mut list) = self.children.lock() {
            for weak in list.drain(..) {
                if let Some(child) = weak.upgrade() {
                    child.close();
                }
            }
        }
        let raw = self.handle.swap(0, Ordering::AcqRel);
        if raw != 0 {
            unsafe { (self.api.destroy_surface)(raw as *mut c_void) };
        }
    }
}

impl Drop for GpuSurface {
    fn drop(&mut self) {
        self.close_raw();
    }
}

#[pymethods]
impl GpuSurface {
    #[allow(non_upper_case_globals)]
    #[classattr]
    const supports_retained_scenes: bool = true;
    #[allow(non_upper_case_globals)]
    #[classattr]
    const supports_video_memory_query: bool = true;

    #[new]
    #[pyo3(signature = (hwnd, width, height, dpi=96.0, path=None))]
    fn new(py: Python<'_>, hwnd: usize, width: u32, height: u32, dpi: f32, path: Option<&str>) -> PyResult<Self> {
        let api = api_for(py, path)?;
        let mut native = SpdfD2DInfo {
            struct_size: std::mem::size_of::<SpdfD2DInfo>() as u32,
            abi_version: 0,
            driver: 0,
            feature_level: 0,
            last_hresult: 0,
            adapter_name: [0; SPDF_D2D_ADAPTER_NAME_LENGTH],
        };
        let mut handle: *mut c_void = std::ptr::null_mut();
        let hr = unsafe {
            (api.create_surface)(hwnd, width.max(1), height.max(1), dpi, &mut native, &mut handle)
        };
        check_hr(hr, "Direct2D surface creation")?;
        let info = GpuBackendInfo {
            available: true,
            driver: driver_name(native.driver).to_string(),
            feature_level: native.feature_level,
            adapter_name: utf16z_string(&native.adapter_name),
            hresult: native.last_hresult,
            reason: String::new(),
        };
        Ok(Self {
            api,
            handle: AtomicUsize::new(handle as usize),
            info_val: info,
            children: Mutex::new(Vec::new()),
            document_night_ready: AtomicBool::new(false),
            luminosity_sig: Mutex::new(None),
        })
    }

    #[getter]
    fn info(&self) -> GpuBackendInfo {
        self.info_val.clone()
    }

    #[getter]
    pub fn closed(&self) -> bool {
        self.raw() == 0
    }

    #[pyo3(signature = (width, height, dpi=96.0))]
    fn resize(&self, width: u32, height: u32, dpi: f32) -> PyResult<()> {
        self.resize_fast(width, height, dpi)
    }

    fn video_memory(&self) -> Option<(u64, u64)> {
        self.video_memory_raw()
    }

    fn memory_statistics<'py>(&self, py: Python<'py>) -> PyResult<Option<Bound<'py, PyDict>>> {
        let Some(fn_ptr) = self.api.memory_statistics else {
            return Ok(None);
        };
        let raw = self.raw();
        if raw == 0 {
            return Ok(None);
        }
        let mut values = [0u64; 8];
        let hr = unsafe { fn_ptr(raw as *mut c_void, values.as_mut_ptr(), 8) };
        check_hr(hr, "GPU memory diagnostics")?;
        let dict = PyDict::new(py);
        let keys = [
            "raster_bytes", "scratch_bytes", "storage_bytes", "composite_bytes",
            "sharp_atlas_bytes", "published_tile_bytes", "raster_count", "idle_worker",
        ];
        for (k, v) in keys.iter().zip(values.iter()) {
            dict.set_item(*k, *v)?;
        }
        Ok(Some(dict))
    }

    fn clear(&self, argb: u64) -> PyResult<()> {
        let surf = self.ensure_open()?;
        let hr = unsafe { (self.api.clear_surface)(surf, (argb & 0xffff_ffff) as u32) };
        check_hr(hr, "Direct2D frame presentation")
    }

    #[pyo3(signature = (pixels, width, height, stride=None))]
    fn create_bitmap_bgra(
        &self,
        py: Python<'_>,
        pixels: &Bound<'_, PyAny>,
        width: u32,
        height: u32,
        stride: Option<u32>,
    ) -> PyResult<Py<GpuBitmap>> {
        let stride = stride.unwrap_or(width * 4);
        if let Ok(b) = pixels.cast::<PyBytes>() {
            return self.create_bitmap_raw(py, b.as_bytes(), width, height, stride);
        }
        let owned: Vec<u8> = pixels.extract()?;
        self.create_bitmap_raw(py, &owned, width, height, stride)
    }

    #[pyo3(signature = (commands, even_odd=false))]
    fn create_path(&self, py: Python<'_>, commands: &Bound<'_, PyAny>, even_odd: bool) -> PyResult<Py<GpuPath>> {
        let surf = self.ensure_open()?;
        let cmds = pack_path_commands(commands)?;
        let mut handle: *mut c_void = std::ptr::null_mut();
        let hr = unsafe { (self.api.create_path)(surf, cmds.as_ptr(), cmds.len() as u32, u32::from(even_odd), &mut handle) };
        check_hr(hr, "Direct2D path creation")?;
        let owned = OwnedHandle::new(handle, self.api.destroy_path);
        self.track_child(&owned);
        Py::new(py, GpuPath { surface_id: surf as usize, handle: owned })
    }

    #[pyo3(signature = (instances, even_odd=false))]
    fn create_geometry_group(&self, py: Python<'_>, instances: &Bound<'_, PyAny>, even_odd: bool) -> PyResult<Py<GpuPath>> {
        let surf = self.ensure_open()?;
        let mut handles: Vec<*mut c_void> = Vec::new();
        let mut transforms: Vec<SpdfD2DTransform> = Vec::new();
        for item in instances.try_iter()? {
            let (path, matrix): (PyRef<'_, GpuPath>, [f64; 6]) = item?.extract()?;
            if path.closed() || path.surface_id != surf as usize {
                return Err(PyValueError::new_err("path does not belong to this Direct2D surface"));
            }
            handles.push(path.handle.ptr());
            transforms.push(unpack_transform(matrix));
        }
        if handles.is_empty() {
            return Err(PyValueError::new_err("Direct2D geometry group cannot be empty"));
        }
        let mut handle: *mut c_void = std::ptr::null_mut();
        let hr = unsafe {
            (self.api.create_geometry_group)(
                surf, handles.as_ptr(), transforms.as_ptr(), handles.len() as u32, u32::from(even_odd), &mut handle,
            )
        };
        check_hr(hr, "Direct2D geometry group creation")?;
        let owned = OwnedHandle::new(handle, self.api.destroy_path);
        self.track_child(&owned);
        Py::new(py, GpuPath { surface_id: surf as usize, handle: owned })
    }

    fn create_stroke_style(&self, py: Python<'_>, style: &Bound<'_, PyAny>) -> PyResult<Py<GpuStrokeStyle>> {
        let surf = self.ensure_open()?;
        let (start_cap, dash_cap, end_cap, line_join, miter_limit, dash_offset, dashes):
            (u32, u32, u32, u32, f64, f64, Vec<f64>) = style.extract()?;
        let dash_f32: Vec<f32> = dashes.into_iter().map(|v| v as f32).collect();
        let dash_ptr = if dash_f32.is_empty() { std::ptr::null() } else { dash_f32.as_ptr() };
        let mut handle: *mut c_void = std::ptr::null_mut();
        let hr = unsafe {
            (self.api.create_stroke_style)(
                surf, start_cap, dash_cap, end_cap, line_join,
                miter_limit as f32, dash_offset as f32, dash_ptr, dash_f32.len() as u32, &mut handle,
            )
        };
        check_hr(hr, "Direct2D stroke style creation")?;
        let owned = OwnedHandle::new(handle, self.api.destroy_stroke_style);
        self.track_child(&owned);
        Py::new(py, GpuStrokeStyle { surface_id: surf as usize, handle: owned })
    }

    #[pyo3(signature = (path, width, style=None))]
    fn create_stroked_path(&self, py: Python<'_>, path: &GpuPath, width: f64, style: Option<&GpuStrokeStyle>) -> PyResult<Py<GpuPath>> {
        let surf = self.ensure_open()?;
        if path.closed() || path.surface_id != surf as usize {
            return Err(PyValueError::new_err("path does not belong to this Direct2D surface"));
        }
        let style_ptr = match style {
            Some(s) => {
                if s.closed() || s.surface_id != surf as usize {
                    return Err(PyValueError::new_err("stroke style does not belong to this Direct2D surface"));
                }
                s.handle.ptr()
            }
            None => std::ptr::null_mut(),
        };
        let mut handle: *mut c_void = std::ptr::null_mut();
        let hr = unsafe { (self.api.create_stroked_path)(surf, path.handle.ptr(), width as f32, style_ptr, &mut handle) };
        check_hr(hr, "Direct2D stroked path creation")?;
        let owned = OwnedHandle::new(handle, self.api.destroy_path);
        self.track_child(&owned);
        Py::new(py, GpuPath { surface_id: surf as usize, handle: owned })
    }

    fn create_scene(&self, py: Python<'_>, width: f64, height: f64, draws: &Bound<'_, PyAny>) -> PyResult<Py<GpuScene>> {
        let surf = self.ensure_open()?;
        let mut commands: Vec<SpdfD2DSceneCommand> = Vec::new();
        let mut float_storage: Vec<Vec<f32>> = Vec::new();
        let mut stop_storage: Vec<Vec<SpdfD2DGradientStop>> = Vec::new();

        let make_cmd = |kind: u32| SpdfD2DSceneCommand {
            kind,
            flags: 0,
            resource: std::ptr::null_mut(),
            stroke_style: std::ptr::null_mut(),
            transform: SpdfD2DTransform::default(),
            values: [0.0; 8],
            uint_values: [0; 4],
            data: std::ptr::null(),
            data_count: 0,
        };

        let mut bg = make_cmd(1);
        bg.values[2] = width as f32;
        bg.values[3] = height as f32;
        bg.uint_values[0] = 0xffff_ffff;
        commands.push(bg);

        let set_xform = |cmd: &mut SpdfD2DSceneCommand, obj: &Bound<'_, PyAny>| -> PyResult<()> {
            if !obj.is_none() {
                let m: [f64; 6] = obj.extract()?;
                cmd.flags = 1;
                cmd.transform = unpack_transform(m);
            }
            Ok(())
        };

        for entry in draws.try_iter()? {
            let entry = entry?;
            let seq = entry.cast::<PyTuple>()?;
            if seq.len() < 2 {
                return Err(PyValueError::new_err("unsupported Direct2D scene command"));
            }
            let kind: String = seq.get_item(0)?.extract()?;
            let resource = seq.get_item(1)?;
            match kind.as_str() {
                "clip_group_push" => {
                    let p: PyRef<'_, GpuPath> = resource.extract()?;
                    if p.closed() || p.surface_id != surf as usize {
                        return Err(PyValueError::new_err("scene resource does not belong to this surface"));
                    }
                    let mut cmd = make_cmd(8);
                    cmd.resource = p.handle.ptr();
                    set_xform(&mut cmd, &seq.get_item(2)?)?;
                    commands.push(cmd);
                }
                "clip_group_pop" => commands.push(make_cmd(9)),
                "rect_clip_push" => {
                    let mut cmd = make_cmd(19);
                    set_xform(&mut cmd, &seq.get_item(2)?)?;
                    let rect: [f64; 4] = seq.get_item(3)?.extract()?;
                    for (dst, v) in cmd.values.iter_mut().zip(rect.iter()) {
                        *dst = *v as f32;
                    }
                    commands.push(cmd);
                }
                "rect_clip_pop" => commands.push(make_cmd(20)),
                "clip_push" => {
                    let p: PyRef<'_, GpuPath> = resource.extract()?;
                    if p.closed() || p.surface_id != surf as usize {
                        return Err(PyValueError::new_err("scene resource does not belong to this surface"));
                    }
                    let mut cmd = make_cmd(2);
                    cmd.resource = p.handle.ptr();
                    set_xform(&mut cmd, &seq.get_item(2)?)?;
                    commands.push(cmd);
                }
                "clip_pop" => commands.push(make_cmd(3)),
                "group_push" => {
                    let mut cmd = make_cmd(4);
                    cmd.values[0] = resource.extract::<f64>()? as f32;
                    commands.push(cmd);
                }
                "group_pop" => commands.push(make_cmd(5)),
                "composite_push" => {
                    let mode: u32 = resource.extract()?;
                    let opacity: f64 = seq.get_item(2)?.extract()?;
                    let knockout: bool = seq.get_item(3)?.is_truthy()?;
                    let isolated = if seq.len() > 4 { seq.get_item(4)?.is_truthy()? } else { true };
                    let mut cmd = make_cmd(6);
                    cmd.values[0] = opacity as f32;
                    cmd.uint_values[0] = mode;
                    cmd.uint_values[1] = u32::from(knockout) | if isolated { 0 } else { 2 };
                    commands.push(cmd);
                }
                "composite_pop" => commands.push(make_cmd(7)),
                "mask_begin" | "composite_mask_begin" => {
                    let area: [f64; 4] = resource.extract()?;
                    let luminosity: bool = seq.get_item(2)?.is_truthy()?;
                    let bg_argb: u64 = seq.get_item(3)?.extract()?;
                    if kind == "composite_mask_begin" && luminosity {
                        self.ensure_luminosity_table(py)?;
                    }
                    let mut cmd = make_cmd(if kind == "mask_begin" { 10 } else { 12 });
                    for (dst, v) in cmd.values.iter_mut().zip(area.iter()) {
                        *dst = *v as f32;
                    }
                    cmd.uint_values[0] = u32::from(luminosity);
                    cmd.uint_values[1] = (bg_argb & 0xffff_ffff) as u32;
                    commands.push(cmd);
                }
                "mask_end" | "composite_mask_end" => {
                    let mut cmd = make_cmd(if kind == "mask_end" { 11 } else { 13 });
                    if !resource.is_none() {
                        let vals: Vec<f64> = resource.extract()?;
                        if !vals.is_empty() {
                            let f: Vec<f32> = vals.into_iter().map(|v| v as f32).collect();
                            cmd.data = f.as_ptr() as *const c_void;
                            cmd.data_count = f.len() as u32;
                            float_storage.push(f);
                        }
                    }
                    commands.push(cmd);
                }
                "image" => {
                    let bmp: PyRef<'_, GpuBitmap> = resource.extract()?;
                    if bmp.closed() || bmp.surface_id != surf as usize {
                        return Err(PyValueError::new_err("scene resource does not belong to this surface"));
                    }
                    let opacity: f64 = seq.get_item(2)?.extract()?;
                    let interpolate: bool = seq.get_item(4)?.is_truthy()?;
                    let mut cmd = make_cmd(14);
                    cmd.resource = bmp.handle.ptr();
                    set_xform(&mut cmd, &seq.get_item(3)?)?;
                    cmd.values[2] = 1.0;
                    cmd.values[3] = 1.0;
                    cmd.values[4] = opacity as f32;
                    cmd.uint_values[0] = u32::from(interpolate);
                    commands.push(cmd);
                }
                "linear_gradient" => {
                    let p: PyRef<'_, GpuPath> = resource.extract()?;
                    if p.closed() || p.surface_id != surf as usize {
                        return Err(PyValueError::new_err("scene resource does not belong to this surface"));
                    }
                    let start: [f64; 2] = seq.get_item(2)?.extract()?;
                    let end: [f64; 2] = seq.get_item(3)?.extract()?;
                    let stops = pack_stops(&seq.get_item(4)?)?;
                    let mut cmd = make_cmd(17);
                    cmd.resource = p.handle.ptr();
                    set_xform(&mut cmd, &seq.get_item(5)?)?;
                    cmd.values[0] = start[0] as f32;
                    cmd.values[1] = start[1] as f32;
                    cmd.values[2] = end[0] as f32;
                    cmd.values[3] = end[1] as f32;
                    cmd.data = stops.as_ptr() as *const c_void;
                    cmd.data_count = stops.len() as u32;
                    stop_storage.push(stops);
                    commands.push(cmd);
                }
                "radial_gradient" => {
                    let p: PyRef<'_, GpuPath> = resource.extract()?;
                    if p.closed() || p.surface_id != surf as usize {
                        return Err(PyValueError::new_err("scene resource does not belong to this surface"));
                    }
                    let center: [f64; 2] = seq.get_item(2)?.extract()?;
                    let origin: [f64; 2] = seq.get_item(3)?.extract()?;
                    let radius: [f64; 2] = seq.get_item(4)?.extract()?;
                    let stops = pack_stops(&seq.get_item(5)?)?;
                    let mut cmd = make_cmd(18);
                    cmd.resource = p.handle.ptr();
                    set_xform(&mut cmd, &seq.get_item(6)?)?;
                    cmd.values[0] = center[0] as f32;
                    cmd.values[1] = center[1] as f32;
                    cmd.values[2] = origin[0] as f32;
                    cmd.values[3] = origin[1] as f32;
                    cmd.values[4] = radius[0] as f32;
                    cmd.values[5] = radius[1] as f32;
                    cmd.data = stops.as_ptr() as *const c_void;
                    cmd.data_count = stops.len() as u32;
                    stop_storage.push(stops);
                    commands.push(cmd);
                }
                "path" => {
                    let p: PyRef<'_, GpuPath> = resource.extract()?;
                    if p.closed() || p.surface_id != surf as usize {
                        return Err(PyValueError::new_err("scene resource does not belong to this surface"));
                    }
                    let fill_obj = seq.get_item(2)?;
                    let stroke_obj = seq.get_item(3)?;
                    let width: f64 = seq.get_item(4)?.extract()?;
                    let xform_obj = seq.get_item(5)?;
                    let style_obj = seq.get_item(6)?;
                    if !fill_obj.is_none() {
                        let mut cmd = make_cmd(15);
                        cmd.resource = p.handle.ptr();
                        set_xform(&mut cmd, &xform_obj)?;
                        cmd.uint_values[0] = (fill_obj.extract::<u64>()? & 0xffff_ffff) as u32;
                        commands.push(cmd);
                    }
                    if !stroke_obj.is_none() {
                        let mut cmd = make_cmd(16);
                        cmd.resource = p.handle.ptr();
                        if !style_obj.is_none() {
                            let s: PyRef<'_, GpuStrokeStyle> = style_obj.extract()?;
                            if s.closed() || s.surface_id != surf as usize {
                                return Err(PyValueError::new_err("scene style does not belong to this surface"));
                            }
                            cmd.stroke_style = s.handle.ptr();
                        }
                        set_xform(&mut cmd, &xform_obj)?;
                        cmd.values[0] = width as f32;
                        cmd.uint_values[0] = (stroke_obj.extract::<u64>()? & 0xffff_ffff) as u32;
                        commands.push(cmd);
                    }
                }
                _ => return Err(PyValueError::new_err("unsupported Direct2D scene command")),
            }
        }

        let mut handle: *mut c_void = std::ptr::null_mut();
        let hr = unsafe { (self.api.create_scene)(surf, commands.as_ptr(), commands.len() as u32, &mut handle) };
        check_hr(hr, "Direct2D retained scene creation")?;
        let owned = OwnedHandle::new(handle, self.api.destroy_scene);
        self.track_child(&owned);
        Py::new(py, GpuScene { surface_id: surf as usize, api: self.api, handle: owned })
    }

    #[getter]
    fn supports_packed_images(&self) -> bool {
        self.api.import_packed_rust_scene.is_some()
    }

    fn create_rust_scene(&self, py: Python<'_>, compiled: &Bound<'_, PyAny>, width: f32, height: f32) -> PyResult<Py<GpuScene>> {
        self.create_rust_scene_raw(py, compiled, width, height)
    }

    fn begin_staged_upload(slf: Py<Self>, py: Python<'_>, result_path: &str) -> PyResult<Option<GpuStagedUpload>> {
        let surf_ref = slf.borrow(py);
        let api = surf_ref.api;
        let (Some(begin_fn), Some(st_bmp), Some(st_path), Some(st_group), Some(_)) = (
            api.begin_staged_upload,
            api.stage_bitmap,
            api.stage_path,
            api.stage_group,
            api.end_staged_upload,
        ) else {
            return Ok(None);
        };
        if surf_ref.closed() {
            return Ok(None);
        }
        if STAGED_SLOT_ACTIVE.swap(true, Ordering::AcqRel) {
            return Ok(None);
        }
        let mut stage_ptr: *mut c_void = std::ptr::null_mut();
        let hr = unsafe { begin_fn(surf_ref.ptr(), &mut stage_ptr) };
        if hr < 0 || stage_ptr.is_null() {
            STAGED_SLOT_ACTIVE.store(false, Ordering::Release);
            return check_hr(hr, "GPU staging context").map(|_| None);
        }
        drop(surf_ref);
        let stream_path = Path::new(result_path).with_extension("resources");
        let shared = Arc::new(StagedShared {
            stop: AtomicBool::new(false),
            closing: AtomicBool::new(false),
            done: AtomicBool::new(false),
            uploaded: AtomicUsize::new(0),
            uploaded_groups: AtomicUsize::new(0),
            error: Mutex::new(None),
            cleanup: Mutex::new(None),
            stage_handle: AtomicUsize::new(stage_ptr as usize),
            api,
        });
        let worker_shared = Arc::clone(&shared);
        let stage_raw = stage_ptr as usize;
        let join = thread::Builder::new()
            .name("leaflet-gpu-upload".into())
            .spawn(move || {
                let mut offset: u64 = 0;
                let mut file: Option<File> = None;
                let mut hdr = [0u8; 20];
                let mut data = Vec::new();
                while !worker_shared.stop.load(Ordering::Acquire) {
                    if file.is_none() {
                        match File::open(&stream_path) {
                            Ok(f) => file = Some(f),
                            Err(_) => {
                                thread::sleep(Duration::from_millis(2));
                                continue;
                            }
                        }
                    }
                    let f = file.as_mut().unwrap();
                    if f.read_exact(&mut hdr).is_ok() {
                        let index = u32::from_le_bytes([hdr[0], hdr[1], hdr[2], hdr[3]]);
                        let width = u32::from_le_bytes([hdr[4], hdr[5], hdr[6], hdr[7]]);
                        let height = u32::from_le_bytes([hdr[8], hdr[9], hdr[10], hdr[11]]);
                        let stride = u32::from_le_bytes([hdr[12], hdr[13], hdr[14], hdr[15]]);
                        let length = u32::from_le_bytes([hdr[16], hdr[17], hdr[18], hdr[19]]) as usize;
                        if length == 0 || length > STAGED_BUDGET_BYTES {
                            if let Ok(mut e) = worker_shared.error.lock() {
                                *e = Some("invalid early GPU resource size".into());
                            }
                            break;
                        }
                        data.resize(length, 0);
                        if f.read_exact(&mut data).is_ok() {
                            let h = stage_raw as *mut c_void;
                            let hr = unsafe {
                                if width != 0 {
                                    st_bmp(h, index, width, height, stride, data.as_ptr(), length, crate::leaflet_unpack_image)
                                } else if stride == 1 {
                                    let r = st_group(h, height, data.as_ptr(), length);
                                    if r == 0 {
                                        worker_shared.uploaded_groups.fetch_add(1, Ordering::AcqRel);
                                    }
                                    r
                                } else {
                                    st_path(h, index, height, data.as_ptr(), length)
                                }
                            };
                            if hr < 0 {
                                if let Ok(mut e) = worker_shared.error.lock() {
                                    *e = Some(format!("early GPU resource upload failed: HRESULT 0x{:08X}", hr as u32));
                                }
                                break;
                            }
                            worker_shared.uploaded.fetch_add(1, Ordering::AcqRel);
                            offset = f.stream_position().unwrap_or(offset);
                            continue;
                        }
                    }
                    let _ = f.seek(SeekFrom::Start(offset));
                    thread::sleep(Duration::from_millis(2));
                }
                worker_shared.done.store(true, Ordering::Release);
            })
            .map_err(|e| PyOSError::new_err(format!("staged upload thread failed: {e}")))?;

        Ok(Some(GpuStagedUpload {
            surface: slf,
            shared,
            thread: Mutex::new(Some(join)),
        }))
    }

    fn draw_scene_preview(&self, scene: Option<&GpuScene>, transform: [f64; 6]) -> PyResult<bool> {
        self.draw_scene_preview_raw(scene, &unpack_transform(transform))
    }

    #[pyo3(signature = (scene=None))]
    fn retain_scene_overview(&self, scene: Option<&GpuScene>) -> PyResult<bool> {
        let surf = self.ensure_open()?;
        let Some(fn_ptr) = self.api.retain_scene_overview else {
            return Ok(false);
        };
        let scene_ptr = match scene {
            Some(s) => {
                if s.closed() || s.surface_id != surf as usize {
                    return Err(PyValueError::new_err("scene does not belong to this Direct2D surface"));
                }
                s.handle.ptr()
            }
            None => std::ptr::null_mut(),
        };
        let hr = unsafe { fn_ptr(surf, scene_ptr) };
        check_hr(hr, "Direct2D zoom overview retention")?;
        Ok(hr == 0)
    }

    #[pyo3(signature = (scene, transform, reuse_groups=false))]
    fn draw_scene(&self, scene: &GpuScene, transform: [f64; 6], reuse_groups: bool) -> PyResult<()> {
        self.draw_scene_raw(scene, &unpack_transform(transform), reuse_groups, 0)
    }

    fn request_sharp_scene(slf: &Bound<'_, Self>, py: Python<'_>, scene: &GpuScene, transform: [f64; 6]) -> PyResult<bool> {
        let surf = slf.borrow();
        let started = if TRACE_ENABLED.load(Ordering::Relaxed) {
            py.import("pdfeditor.dev_trace")
                .and_then(|m| m.call_method0("sharp_start"))
                .ok()
                .map(|v| v.unbind())
        } else {
            None
        };
        let pending = surf.request_sharp_raw(scene, &unpack_transform(transform))?;
        if pending {
            if let Some(started_obj) = started {
                if !started_obj.bind(py).is_none() {
                    if let Ok(m) = py.import("pdfeditor.dev_trace") {
                        let key = (scene.raw_handle(), transform);
                        let _ = m.call_method1("sharp_requested", (slf, key, started_obj));
                    }
                }
            }
        }
        Ok(pending)
    }

    fn draw_sharp_scene(&self, scene: &GpuScene, transform: [f64; 6]) -> PyResult<bool> {
        self.draw_sharp_raw(scene, &unpack_transform(transform))
    }

    fn draw_sharp_partial(&self, scene: &GpuScene, transform: [f64; 6]) -> PyResult<bool> {
        self.draw_sharp_partial_raw(scene, &unpack_transform(transform))
    }

    fn take_drawn_tile_backends(&self) -> u32 {
        self.take_drawn_tile_backends_raw()
    }

    fn take_sharp_event(&self) -> usize {
        let raw = self.raw();
        if raw == 0 { return 0; }
        self.api.sharp_event.map_or(0, |duplicate| unsafe {
            duplicate(raw as *mut c_void) as usize
        })
    }

    fn sharp_status(slf: &Bound<'_, Self>, py: Python<'_>) -> PyResult<i32> {
        let surf = slf.borrow();
        let raw = surf.raw();
        if raw == 0 {
            return Ok(0);
        }
        let hr = unsafe { (surf.api.sharp_status)(raw as *mut c_void) };
        if !matches!(hr, 1 | 3) && TRACE_ENABLED.load(Ordering::Relaxed) {
            let outcome = if hr == 2 { "완료" } else if hr < 0 { "실패" } else { "취소" };
            if let Ok(m) = py.import("pdfeditor.dev_trace") {
                let _ = m.call_method1("sharp_finish", (slf, outcome));
            }
        }
        check_hr(hr, "Direct2D sharp frame preparation")?;
        Ok(hr)
    }

    fn sharp_margin_pending(&self) -> bool {
        self.sharp_margin_pending_raw()
    }

    fn cancel_sharp(slf: &Bound<'_, Self>, py: Python<'_>) {
        let surf = slf.borrow();
        let raw = surf.raw();
        if raw != 0 {
            unsafe { (surf.api.cancel_sharp)(raw as *mut c_void) };
            if TRACE_ENABLED.load(Ordering::Relaxed) {
                if let Ok(m) = py.import("pdfeditor.dev_trace") {
                    let _ = m.call_method1("sharp_finish", (slf, "취소"));
                }
            }
        }
    }

    fn release_document_night(&self) -> PyResult<()> {
        self.release_document_night_raw()
    }

    fn apply_document_night(&self, pages: &Bound<'_, PyAny>) -> PyResult<bool> {
        self.apply_document_night_py(pages)
    }

    #[pyo3(signature = (argb=0xffe8e8e8))]
    fn begin_frame(&self, argb: u64) -> PyResult<()> {
        self.begin_frame_fast((argb & 0xffff_ffff) as u32)
    }

    fn push_clip_path(&self, path: &GpuPath) -> PyResult<()> {
        let surf = self.ensure_open()?;
        if path.closed() || path.surface_id != surf as usize {
            return Err(PyValueError::new_err("path does not belong to this Direct2D surface"));
        }
        let hr = unsafe { (self.api.push_clip_path)(surf, path.handle.ptr()) };
        check_hr(hr, "Direct2D clip push")
    }

    fn pop_clip(&self) -> PyResult<()> {
        let surf = self.ensure_open()?;
        let hr = unsafe { (self.api.pop_clip)(surf) };
        check_hr(hr, "Direct2D clip pop")
    }

    fn push_opacity_layer(&self, opacity: f64) -> PyResult<()> {
        let surf = self.ensure_open()?;
        let hr = unsafe { (self.api.push_opacity_layer)(surf, opacity as f32) };
        check_hr(hr, "Direct2D opacity layer push")
    }

    fn pop_layer(&self) -> PyResult<()> {
        let surf = self.ensure_open()?;
        let hr = unsafe { (self.api.pop_layer)(surf) };
        check_hr(hr, "Direct2D layer pop")
    }

    fn begin_mask(&self, area: [f64; 4], luminosity: bool, background_argb: u64) -> PyResult<()> {
        let surf = self.ensure_open()?;
        let hr = unsafe {
            (self.api.begin_mask)(
                surf, area[0] as f32, area[1] as f32, area[2] as f32, area[3] as f32,
                u32::from(luminosity), (background_argb & 0xffff_ffff) as u32,
            )
        };
        check_hr(hr, "Direct2D mask capture start")
    }

    #[pyo3(signature = (transfer=vec![]))]
    fn end_mask(&self, transfer: Vec<f64>) -> PyResult<()> {
        let surf = self.ensure_open()?;
        let f32s: Vec<f32> = transfer.into_iter().map(|v| v as f32).collect();
        if f32s.len() == 1 {
            return Err(PyValueError::new_err("invalid mask transfer table"));
        }
        let ptr = if f32s.is_empty() { std::ptr::null() } else { f32s.as_ptr() };
        let hr = unsafe { (self.api.end_mask)(surf, ptr, f32s.len() as u32) };
        check_hr(hr, "Direct2D mask capture end")
    }

    #[pyo3(signature = (mode, opacity, knockout=false, isolated=true))]
    fn begin_composite_group(&self, mode: u32, opacity: f64, knockout: bool, isolated: bool) -> PyResult<()> {
        let surf = self.ensure_open()?;
        let flags = u32::from(knockout) | if isolated { 0 } else { 2 };
        let hr = unsafe { (self.api.begin_composite_group)(surf, mode, opacity as f32, flags) };
        check_hr(hr, "Direct2D blend group start")
    }

    fn end_composite_group(&self) -> PyResult<()> {
        let surf = self.ensure_open()?;
        let hr = unsafe { (self.api.end_composite_group)(surf) };
        check_hr(hr, "Direct2D blend group end")
    }

    fn begin_clip_group(&self, path: &GpuPath) -> PyResult<()> {
        let surf = self.ensure_open()?;
        if path.closed() || path.surface_id != surf as usize {
            return Err(PyValueError::new_err("clip path does not belong to this Direct2D surface"));
        }
        let hr = unsafe { (self.api.begin_clip_group)(surf, path.handle.ptr()) };
        check_hr(hr, "Direct2D clip group start")
    }

    fn end_clip_group(&self) -> PyResult<()> {
        let surf = self.ensure_open()?;
        let hr = unsafe { (self.api.end_clip_group)(surf) };
        check_hr(hr, "Direct2D clip group end")
    }

    fn begin_composite_mask(&self, py: Python<'_>, area: [f64; 4], luminosity: bool, background_argb: u64) -> PyResult<()> {
        let surf = self.ensure_open()?;
        if luminosity {
            self.ensure_luminosity_table(py)?;
        }
        let hr = unsafe {
            (self.api.begin_composite_mask)(
                surf, area[0] as f32, area[1] as f32, area[2] as f32, area[3] as f32,
                u32::from(luminosity), (background_argb & 0xffff_ffff) as u32,
            )
        };
        check_hr(hr, "Direct2D composite mask start")
    }

    #[pyo3(signature = (transfer=vec![]))]
    fn end_composite_mask(&self, transfer: Vec<f64>) -> PyResult<()> {
        let surf = self.ensure_open()?;
        let f32s: Vec<f32> = transfer.into_iter().map(|v| v as f32).collect();
        if f32s.len() == 1 {
            return Err(PyValueError::new_err("invalid mask transfer table"));
        }
        let ptr = if f32s.is_empty() { std::ptr::null() } else { f32s.as_ptr() };
        let hr = unsafe { (self.api.end_composite_mask)(surf, ptr, f32s.len() as u32) };
        check_hr(hr, "Direct2D composite mask end")
    }

    fn read_pixels_bgra<'py>(&self, py: Python<'py>, width: i64, height: i64) -> PyResult<Bound<'py, PyBytes>> {
        let surf = self.ensure_open()?;
        if width <= 0 || height <= 0 {
            return Err(PyValueError::new_err("invalid readback size"));
        }
        let size = (width as usize).checked_mul(height as usize).and_then(|v| v.checked_mul(4))
            .ok_or_else(|| PyValueError::new_err("invalid readback size"))?;
        if size > 256 * 1024 * 1024 {
            return Err(PyValueError::new_err("invalid readback size"));
        }
        PyBytes::new_with(py, size, |buf| {
            let hr = unsafe { (self.api.read_pixels)(surf, buf.as_mut_ptr() as *mut c_void, size) };
            check_hr(hr, "Direct2D pixel readback")
        })
    }

    #[pyo3(signature = (bitmap, left, top, right, bottom, opacity=1.0, interpolate=true))]
    fn draw_bitmap(
        &self, bitmap: &GpuBitmap, left: f64, top: f64, right: f64, bottom: f64, opacity: f64, interpolate: bool,
    ) -> PyResult<()> {
        self.draw_bitmap_raw(bitmap, left as f32, top as f32, right as f32, bottom as f32, opacity as f32, interpolate)
    }

    fn set_transform(&self, m11: f64, m12: f64, m21: f64, m22: f64, dx: f64, dy: f64) -> PyResult<()> {
        self.set_transform_fast(unpack_transform([m11, m12, m21, m22, dx, dy]))
    }

    fn fill_rect(&self, left: f64, top: f64, right: f64, bottom: f64, argb: u64) -> PyResult<()> {
        self.fill_rect_fast(left as f32, top as f32, right as f32, bottom as f32, (argb & 0xffff_ffff) as u32)
    }

    #[pyo3(signature = (left, top, right, bottom, argb, width=1.0))]
    fn stroke_rect(&self, left: f64, top: f64, right: f64, bottom: f64, argb: u64, width: f64) -> PyResult<()> {
        self.stroke_rect_fast(left as f32, top as f32, right as f32, bottom as f32, (argb & 0xffff_ffff) as u32, width as f32)
    }

    fn fill_path(&self, path: &GpuPath, argb: u64) -> PyResult<()> {
        let surf = self.ensure_open()?;
        if path.closed() || path.surface_id != surf as usize {
            return Err(PyValueError::new_err("path does not belong to this Direct2D surface"));
        }
        let hr = unsafe { (self.api.fill_path)(surf, path.handle.ptr(), (argb & 0xffff_ffff) as u32) };
        check_hr(hr, "Direct2D path fill")
    }

    #[pyo3(signature = (path, argb, width=1.0, style=None))]
    fn stroke_path(&self, path: &GpuPath, argb: u64, width: f64, style: Option<&GpuStrokeStyle>) -> PyResult<()> {
        let surf = self.ensure_open()?;
        if path.closed() || path.surface_id != surf as usize {
            return Err(PyValueError::new_err("path does not belong to this Direct2D surface"));
        }
        let style_ptr = match style {
            Some(s) => {
                if s.closed() || s.surface_id != surf as usize {
                    return Err(PyValueError::new_err("stroke style does not belong to this Direct2D surface"));
                }
                Some(s.handle.ptr())
            }
            None => None,
        };
        let c = (argb & 0xffff_ffff) as u32;
        let hr = unsafe {
            match style_ptr {
                Some(sp) => (self.api.stroke_path_styled)(surf, path.handle.ptr(), c, width as f32, sp),
                None => (self.api.stroke_path)(surf, path.handle.ptr(), c, width as f32),
            }
        };
        check_hr(hr, "Direct2D path stroke")
    }

    fn fill_linear_gradient(
        &self, path: &GpuPath, start: [f64; 2], end: [f64; 2], stops: &Bound<'_, PyAny>,
    ) -> PyResult<()> {
        let surf = self.ensure_open()?;
        if path.closed() || path.surface_id != surf as usize {
            return Err(PyValueError::new_err("path does not belong to this Direct2D surface"));
        }
        let native_stops = pack_stops(stops)?;
        let hr = unsafe {
            (self.api.fill_linear_gradient)(
                surf, path.handle.ptr(), start[0] as f32, start[1] as f32,
                end[0] as f32, end[1] as f32, native_stops.as_ptr(), native_stops.len() as u32,
            )
        };
        check_hr(hr, "Direct2D linear gradient fill")
    }

    fn fill_radial_gradient(
        &self, path: &GpuPath, center: [f64; 2], origin: [f64; 2], radius: [f64; 2], stops: &Bound<'_, PyAny>,
    ) -> PyResult<()> {
        let surf = self.ensure_open()?;
        if path.closed() || path.surface_id != surf as usize {
            return Err(PyValueError::new_err("path does not belong to this Direct2D surface"));
        }
        let native_stops = pack_stops(stops)?;
        let hr = unsafe {
            (self.api.fill_radial_gradient)(
                surf, path.handle.ptr(), center[0] as f32, center[1] as f32,
                origin[0] as f32, origin[1] as f32, radius[0] as f32, radius[1] as f32,
                native_stops.as_ptr(), native_stops.len() as u32,
            )
        };
        check_hr(hr, "Direct2D radial gradient fill")
    }

    fn end_frame(&self) -> PyResult<()> {
        self.end_frame_fast()
    }

    fn close(&self) {
        self.close_raw();
    }

    fn __enter__(slf: PyRef<'_, Self>) -> PyRef<'_, Self> {
        slf
    }

    fn __exit__(
        &self,
        _exc_type: &Bound<'_, PyAny>,
        _exc_val: &Bound<'_, PyAny>,
        _exc_tb: &Bound<'_, PyAny>,
    ) {
        self.close();
    }
}

#[pyfunction]
#[pyo3(signature = (path=None))]
pub fn probe_gpu_backend(py: Python<'_>, path: Option<&str>) -> GpuBackendInfo {
    #[cfg(not(windows))]
    {
        let _ = (py, path);
        return GpuBackendInfo {
            available: false,
            driver: "none".into(),
            feature_level: 0,
            adapter_name: String::new(),
            hresult: 0,
            reason: "DirectX is available only on Windows".into(),
        };
    }
    #[cfg(windows)]
    {
        let lib_path = match path {
            Some(p) => PathBuf::from(p),
            None => match default_library_path(py) {
                Ok(p) => p,
                Err(e) => {
                    return GpuBackendInfo {
                        available: false,
                        driver: "none".into(),
                        feature_level: 0,
                        adapter_name: String::new(),
                        hresult: 0,
                        reason: e.to_string(),
                    };
                }
            },
        };
        if !lib_path.is_file() {
            return GpuBackendInfo {
                available: false,
                driver: "none".into(),
                feature_level: 0,
                adapter_name: String::new(),
                hresult: 0,
                reason: "native renderer is not built".into(),
            };
        }
        let api = match load_api_from_path(&lib_path) {
            Ok(a) => a,
            Err(reason) => {
                return GpuBackendInfo {
                    available: false,
                    driver: "none".into(),
                    feature_level: 0,
                    adapter_name: String::new(),
                    hresult: 0,
                    reason,
                };
            }
        };
        let mut native = SpdfD2DInfo {
            struct_size: std::mem::size_of::<SpdfD2DInfo>() as u32,
            abi_version: 0,
            driver: 0,
            feature_level: 0,
            last_hresult: 0,
            adapter_name: [0; SPDF_D2D_ADAPTER_NAME_LENGTH],
        };
        let hr = unsafe { (api.probe)(&mut native) };
        GpuBackendInfo {
            available: hr >= 0,
            driver: driver_name(native.driver).to_string(),
            feature_level: native.feature_level,
            adapter_name: utf16z_string(&native.adapter_name),
            hresult: native.last_hresult,
            reason: if hr >= 0 {
                String::new()
            } else {
                "Direct2D device initialization failed".into()
            },
        }
    }
}

#[pyfunction]
pub fn gpu_set_frame_timing_enabled(enabled: bool) {
    FRAME_TIMING_ENABLED.store(enabled, Ordering::Release);
}

#[pyfunction]
pub fn gpu_reset_frame_timings() {
    if let Ok(mut guard) = FRAME_TIMINGS.lock() {
        if let Some(map) = guard.as_mut() {
            map.clear();
        }
    }
}

#[pyfunction]
pub fn gpu_frame_timing_stats<'py>(py: Python<'py>) -> PyResult<Bound<'py, PyDict>> {
    let dict = PyDict::new(py);
    if let Ok(guard) = FRAME_TIMINGS.lock() {
        if let Some(map) = guard.as_ref() {
            for (k, v) in map.iter() {
                dict.set_item(*k, *v)?;
            }
        }
    }
    Ok(dict)
}

#[pyfunction]
pub fn gpu_set_trace_enabled(enabled: bool) {
    TRACE_ENABLED.store(enabled, Ordering::Release);
}

#[pyfunction]
pub fn gpu_start_direct_storage_probe(py: Python<'_>) -> PyResult<()> {
    #[cfg(not(windows))]
    {
        let _ = py;
        return Ok(());
    }
    #[cfg(windows)]
    {
        if std::env::var_os("LEAFLET_DX12_TILES").is_some_and(|v| v == "0")
            || DIRECT_STORAGE_STARTED.swap(true, Ordering::AcqRel)
        {
            return Ok(());
        }
        if std::env::var_os("LEAFLET_DIRECT_STORAGE").is_some_and(|v| v == "0") {
            return Ok(());
        }
        let sys = py.import("sys")?;
        let frozen = sys.getattr("frozen").is_ok_and(|v| v.is_truthy().unwrap_or(false));
        let dll = if frozen {
            let base: String = match sys.getattr("_MEIPASS") {
                Ok(p) => p.extract()?,
                Err(_) => PathBuf::from(sys.getattr("executable")?.extract::<String>()?)
                    .parent()
                    .map(|p| p.to_string_lossy().into_owned())
                    .unwrap_or_default(),
            };
            PathBuf::from(base).join("native").join("leaflet_dx12_experiment.dll")
        } else {
            let paths = py.import("pdfeditor.paths")?;
            let path: String = paths.call_method1("resource", ("native", "bin", "leaflet_dx12_experiment.dll"))?.extract()?;
            PathBuf::from(path)
        };
        if !dll.is_file() {
            return Ok(());
        }
        let trace = std::env::var_os("LEAFLET_DIRECT_STORAGE_TRACE").is_some_and(|v| v == "1");
        let _ = thread::Builder::new()
            .name("Leaflet DirectStorage probe".into())
            .spawn(move || {
                let mut wide: Vec<u16> = dll.as_os_str().to_string_lossy().encode_utf16().collect();
                wide.push(0);
                unsafe {
                    let m = win32::LoadLibraryW(wide.as_ptr());
                    if !m.is_null() {
                        if let Some(check) = get_opt_proc::<unsafe extern "C" fn() -> i32>(m, "leaflet_dx12_probe_direct_storage") {
                            let supported = check() != 0;
                            if trace {
                                eprintln!(
                                    "Leaflet DirectStorage: {}",
                                    if supported { "available" } else { "unavailable" }
                                );
                            }
                        }
                    }
                }
            });
        Ok(())
    }
}

#[pyfunction]
pub fn gpu_document_night_mask(
    py: Python<'_>, source_ptr: usize, width: u32, height: u32, stride: u32,
) -> PyResult<Option<(Bound<'_, PyBytes>, u32)>> {
    let api = default_api(py)?;
    let Some(mask_fn) = api.document_night_mask else {
        return Ok(None);
    };
    let len = (width as usize).checked_mul(height as usize)
        .ok_or_else(|| PyValueError::new_err("night mask dimensions overflow"))?;
    let mut flags = 0u32;
    let mut hr = 0i32;
    let bytes = PyBytes::new_with(py, len, |buf| {
        hr = unsafe { mask_fn(source_ptr as *const u8, width, height, stride, buf.as_mut_ptr(), &mut flags) };
        if hr < 0 {
            Err(PyOSError::new_err("native document night mask failed"))
        } else {
            Ok(())
        }
    })?;
    if hr != 0 {
        return Ok(None);
    }
    Ok(Some((bytes, flags)))
}

#[pyfunction]
pub fn gpu_document_night_pixels(
    py: Python<'_>, source_ptr: usize, width: u32, height: u32, stride: u32,
    coverage: &[u8], output_ptr: usize, output_stride: u32,
) -> PyResult<bool> {
    let api = default_api(py)?;
    let Some(px_fn) = api.document_night_pixels else {
        return Ok(false);
    };
    let hr = unsafe {
        px_fn(source_ptr as *const u8, width, height, stride, coverage.as_ptr(), output_ptr as *mut u8, output_stride)
    };
    if hr < 0 {
        return Err(PyRuntimeError::new_err("native document color transform failed"));
    }
    Ok(true)
}

pub fn register(module: &Bound<'_, PyModule>) -> PyResult<()> {
    module.add("GPU_ABI_VERSION", GPU_ABI_VERSION)?;
    module.add_class::<GpuBackendInfo>()?;
    module.add_class::<GpuBitmap>()?;
    module.add_class::<GpuPath>()?;
    module.add_class::<GpuStrokeStyle>()?;
    module.add_class::<GpuScene>()?;
    module.add_class::<GpuStagedUpload>()?;
    module.add_class::<GpuSurface>()?;
    module.add_function(wrap_pyfunction!(probe_gpu_backend, module)?)?;
    module.add_function(wrap_pyfunction!(gpu_set_frame_timing_enabled, module)?)?;
    module.add_function(wrap_pyfunction!(gpu_reset_frame_timings, module)?)?;
    module.add_function(wrap_pyfunction!(gpu_frame_timing_stats, module)?)?;
    module.add_function(wrap_pyfunction!(gpu_set_trace_enabled, module)?)?;
    module.add_function(wrap_pyfunction!(gpu_start_direct_storage_probe, module)?)?;
    module.add_function(wrap_pyfunction!(gpu_document_night_mask, module)?)?;
    module.add_function(wrap_pyfunction!(gpu_document_night_pixels, module)?)?;
    Ok(())
}
