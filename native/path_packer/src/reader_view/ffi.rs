//! Fast-path Rust FFI dispatch into `GpuSurface` with Python fallback for mocks/legacy D2D.
use pyo3::prelude::*;
use pyo3::types::{PyAny, PyBool, PyBytes, PyDict, PyTuple};
use std::sync::atomic::Ordering;

use super::profile::Span;
use crate::gpu_surface::{
    unpack_transform, GpuBitmap, GpuScene, GpuSurface, TRACE_ENABLED,
};

type Object<'py> = Bound<'py, PyAny>;

pub(super) fn is_hardware_surface(surface: &Object<'_>) -> PyResult<bool> {
    if let Ok(s) = surface.cast::<GpuSurface>() {
        return Ok(s.borrow().is_hardware());
    }
    Ok(!surface.is_none() && surface.getattr("info")?.getattr("driver")?.eq("hardware")?)
}

pub(super) fn supports_retained_scenes(surface: &Object<'_>) -> PyResult<bool> {
    if surface.is_instance_of::<GpuSurface>() {
        return Ok(true);
    }
    Ok(surface
        .get_type()
        .getattr_opt("supports_retained_scenes")?
        .as_ref()
        .map(|flag| flag.is_truthy())
        .transpose()?
        .unwrap_or(false))
}

pub(super) fn supports_packed_images(surface: &Object<'_>) -> PyResult<bool> {
    if surface.is_instance_of::<GpuSurface>() {
        return Ok(true);
    }
    surface.getattr("supports_packed_images")?.is_truthy()
}

pub(super) fn bitmap_is_closed(bitmap: &Object<'_>) -> PyResult<bool> {
    if let Ok(b) = bitmap.cast::<GpuBitmap>() {
        return Ok(b.borrow().closed());
    }
    bitmap.getattr("closed")?.is_truthy()
}

pub(super) fn bitmap_close(bitmap: &Object<'_>) -> PyResult<()> {
    if let Ok(b) = bitmap.cast::<GpuBitmap>() {
        b.borrow().close();
        return Ok(());
    }
    bitmap.call_method0("close")?;
    Ok(())
}

pub(super) fn scene_is_closed(scene: &Object<'_>) -> PyResult<bool> {
    if let Ok(sc) = scene.cast::<GpuScene>() {
        return Ok(sc.borrow().closed());
    }
    scene.getattr("closed")?.is_truthy()
}

pub(super) fn scene_close(scene: &Object<'_>) -> PyResult<()> {
    if let Ok(sc) = scene.cast::<GpuScene>() {
        sc.borrow().close();
        return Ok(());
    }
    scene.call_method0("close")?;
    Ok(())
}

pub(super) fn surface_close(surface: &Object<'_>) -> PyResult<()> {
    if let Ok(s) = surface.cast::<GpuSurface>() {
        s.borrow().close_raw();
        return Ok(());
    }
    surface.call_method0("close")?;
    Ok(())
}

pub(super) fn video_memory(surface: &Object<'_>) -> PyResult<Option<(u64, u64)>> {
    if surface.is_none() {
        return Ok(None);
    }
    if let Ok(s) = surface.cast::<GpuSurface>() {
        return Ok(s.borrow().video_memory_raw());
    }
    let supported = surface
        .get_type()
        .getattr_opt("supports_video_memory_query")?
        .as_ref()
        .map(|flag| flag.is_truthy())
        .transpose()?
        .unwrap_or(false);
    if !supported {
        return Ok(None);
    }
    let val = surface.call_method0("video_memory")?;
    if val.is_none() {
        Ok(None)
    } else {
        Ok(Some(val.extract::<(u64, u64)>()?))
    }
}

pub(super) fn resize(surface: &Object<'_>, width: u32, height: u32, dpi: f32) -> PyResult<()> {
    let _span = Span::new("GpuSurface.resize");
    if let Ok(s) = surface.cast::<GpuSurface>() {
        return s.borrow().resize_fast(width, height, dpi);
    }
    surface.call_method1("resize", (width, height, dpi))?;
    Ok(())
}

pub(super) fn begin_frame(surface: &Object<'_>, argb: u32) -> PyResult<()> {
    let _span = Span::new("GpuSurface.begin_frame");
    if let Ok(s) = surface.cast::<GpuSurface>() {
        return s.borrow().begin_frame_fast(argb);
    }
    surface.call_method1("begin_frame", (argb,))?;
    Ok(())
}

pub(super) fn end_frame(surface: &Object<'_>) -> PyResult<()> {
    let _span = Span::new("GpuSurface.end_frame");
    if let Ok(s) = surface.cast::<GpuSurface>() {
        return s.borrow().end_frame_fast();
    }
    surface.call_method0("end_frame")?;
    Ok(())
}

pub(super) fn take_drawn_tile_backends(surface: &Object<'_>) -> PyResult<Option<i32>> {
    if let Ok(s) = surface.cast::<GpuSurface>() {
        return Ok(Some(s.borrow().take_drawn_tile_backends_raw() as i32));
    }
    if let Some(query) = surface.getattr_opt("take_drawn_tile_backends")? {
        return Ok(Some(query.call0()?.extract::<i32>().unwrap_or(0)));
    }
    Ok(None)
}

pub(super) fn set_transform(surface: &Object<'_>, matrix: [f64; 6]) -> PyResult<()> {
    let _span = Span::new("GpuSurface.set_transform");
    if let Ok(s) = surface.cast::<GpuSurface>() {
        return s.borrow().set_transform_fast(unpack_transform(matrix));
    }
    surface.call_method1(
        "set_transform",
        (matrix[0], matrix[1], matrix[2], matrix[3], matrix[4], matrix[5]),
    )?;
    Ok(())
}

pub(super) fn fill_rect(surface: &Object<'_>, left: f64, top: f64, right: f64, bottom: f64, argb: u32) -> PyResult<()> {
    let _span = Span::new("GpuSurface.fill_rect");
    if let Ok(s) = surface.cast::<GpuSurface>() {
        return s.borrow().fill_rect_fast(left as f32, top as f32, right as f32, bottom as f32, argb);
    }
    surface.call_method1("fill_rect", (left, top, right, bottom, argb))?;
    Ok(())
}

pub(super) fn stroke_rect(
    surface: &Object<'_>,
    left: f64,
    top: f64,
    right: f64,
    bottom: f64,
    argb: u32,
    width: f64,
) -> PyResult<()> {
    let _span = Span::new("GpuSurface.stroke_rect");
    if let Ok(s) = surface.cast::<GpuSurface>() {
        return s
            .borrow()
            .stroke_rect_fast(left as f32, top as f32, right as f32, bottom as f32, argb, width as f32);
    }
    surface.call_method1("stroke_rect", (left, top, right, bottom, argb, width))?;
    Ok(())
}

pub(super) fn draw_bitmap(
    surface: &Object<'_>,
    bitmap: &Object<'_>,
    left: f64,
    top: f64,
    right: f64,
    bottom: f64,
    opacity: f64,
    interpolate: bool,
) -> PyResult<()> {
    let _span = Span::new("GpuSurface.draw_bitmap");
    if let (Ok(s), Ok(bmp)) = (surface.cast::<GpuSurface>(), bitmap.cast::<GpuBitmap>()) {
        return s.borrow().draw_bitmap_raw(
            &bmp.borrow(),
            left as f32,
            top as f32,
            right as f32,
            bottom as f32,
            opacity as f32,
            interpolate,
        );
    }
    if opacity == 1.0 && interpolate {
        surface.call_method1("draw_bitmap", (bitmap, left, top, right, bottom))?;
    } else {
        let options = PyDict::new(surface.py());
        options.set_item("interpolate", interpolate)?;
        surface.call_method("draw_bitmap", (bitmap, left, top, right, bottom, opacity), Some(&options))?;
    }
    Ok(())
}

pub(super) fn create_bitmap_bgra<'py>(
    surface: &Object<'py>,
    pixels: &Bound<'py, PyBytes>,
    width: u32,
    height: u32,
    stride: u32,
) -> PyResult<Object<'py>> {
    let _span = Span::new("GpuSurface.create_bitmap_bgra");
    if let Ok(s) = surface.cast::<GpuSurface>() {
        let bmp = s.borrow().create_bitmap_raw(surface.py(), pixels.as_bytes(), width, height, stride)?;
        return Ok(bmp.into_bound(surface.py()).into_any());
    }
    surface.call_method1("create_bitmap_bgra", (pixels, width, height, stride))
}

pub(super) fn create_bitmap_bgra_tuple<'py>(
    surface: &Object<'py>,
    pixels: &Bound<'py, PyTuple>,
) -> PyResult<Object<'py>> {
    let _span = Span::new("GpuSurface.create_bitmap_bgra");
    if let Ok(s) = surface.cast::<GpuSurface>() {
        let data_obj = pixels.get_item(0)?;
        let data = data_obj.cast::<PyBytes>()?;
        let width: u32 = pixels.get_item(1)?.extract()?;
        let height: u32 = pixels.get_item(2)?.extract()?;
        let stride: u32 = pixels.get_item(3)?.extract()?;
        let bmp = s.borrow().create_bitmap_raw(surface.py(), data.as_bytes(), width, height, stride)?;
        return Ok(bmp.into_bound(surface.py()).into_any());
    }
    surface.call_method("create_bitmap_bgra", pixels, None)
}

pub(super) fn create_rust_scene<'py>(
    surface: &Object<'py>,
    compiled: &Object<'py>,
    width: &Object<'py>,
    height: &Object<'py>,
) -> PyResult<Object<'py>> {
    let _span = Span::new("GpuSurface.create_rust_scene");
    if let Ok(s) = surface.cast::<GpuSurface>() {
        let w: f64 = width.extract()?;
        let h: f64 = height.extract()?;
        let sc = s.borrow().create_rust_scene_raw(surface.py(), compiled, w as f32, h as f32)?;
        return Ok(sc.into_bound(surface.py()).into_any());
    }
    surface.call_method1("create_rust_scene", (compiled, width, height))
}

pub(super) fn draw_scene(
    surface: &Object<'_>,
    scene: &Object<'_>,
    transform: &Object<'_>,
    reuse_groups: bool,
    motion: u32,
) -> PyResult<()> {
    let _span = Span::new("GpuSurface.draw_scene");
    if let (Ok(s), Ok(sc)) = (surface.cast::<GpuSurface>(), scene.cast::<GpuScene>()) {
        let m: [f64; 6] = transform.extract()?;
        return s.borrow().draw_scene_raw(&sc.borrow(), &unpack_transform(m), reuse_groups, motion);
    }
    let kwargs = PyDict::new(surface.py());
    kwargs.set_item("reuse_groups", reuse_groups)?;
    surface.call_method("draw_scene", (scene, transform), Some(&kwargs))?;
    Ok(())
}

pub(super) fn draw_scene_preview(
    surface: &Object<'_>,
    scene: Option<&Object<'_>>,
    transform: &Object<'_>,
) -> PyResult<bool> {
    let _span = Span::new("GpuSurface.draw_scene_preview");
    if let Ok(s) = surface.cast::<GpuSurface>() {
        let m: [f64; 6] = transform.extract()?;
        let xf = unpack_transform(m);
        if let Some(scene_obj) = scene {
            if scene_obj.is_none() {
                return s.borrow().draw_scene_preview_raw(None, &xf);
            }
            if let Ok(sc) = scene_obj.cast::<GpuScene>() {
                return s.borrow().draw_scene_preview_raw(Some(&sc.borrow()), &xf);
            }
        } else {
            return s.borrow().draw_scene_preview_raw(None, &xf);
        }
    }
    let py = surface.py();
    let arg = scene.map(|s| s.clone()).unwrap_or_else(|| py.None().into_bound(py));
    surface.call_method1("draw_scene_preview", (arg, transform))?.is_truthy()
}

pub(super) fn draw_sharp_scene(
    surface: &Object<'_>,
    scene: &Object<'_>,
    transform: &Object<'_>,
) -> PyResult<bool> {
    let _span = Span::new("GpuSurface.draw_sharp_scene");
    if let (Ok(s), Ok(sc)) = (surface.cast::<GpuSurface>(), scene.cast::<GpuScene>()) {
        let m: [f64; 6] = transform.extract()?;
        return s.borrow().draw_sharp_raw(&sc.borrow(), &unpack_transform(m));
    }
    surface.call_method1("draw_sharp_scene", (scene, transform))?.is_truthy()
}

pub(super) fn draw_sharp_partial(
    surface: &Object<'_>,
    scene: &Object<'_>,
    transform: &Object<'_>,
) -> PyResult<bool> {
    let _span = Span::new("GpuSurface.draw_sharp_partial");
    if let (Ok(s), Ok(sc)) = (surface.cast::<GpuSurface>(), scene.cast::<GpuScene>()) {
        let m: [f64; 6] = transform.extract()?;
        return s.borrow().draw_sharp_partial_raw(&sc.borrow(), &unpack_transform(m));
    }
    surface.call_method1("draw_sharp_partial", (scene, transform))?.is_truthy()
}

pub(super) fn request_sharp_scene(
    surface: &Object<'_>,
    scene: &Object<'_>,
    transform: &Object<'_>,
) -> PyResult<bool> {
    let _span = Span::new("GpuSurface.request_sharp_scene");
    if !TRACE_ENABLED.load(Ordering::Relaxed) {
        if let (Ok(s), Ok(sc)) = (surface.cast::<GpuSurface>(), scene.cast::<GpuScene>()) {
            let m: [f64; 6] = transform.extract()?;
            return s.borrow().request_sharp_raw(&sc.borrow(), &unpack_transform(m));
        }
    }
    surface.call_method1("request_sharp_scene", (scene, transform))?.is_truthy()
}

pub(super) fn sharp_status(surface: &Object<'_>) -> PyResult<i32> {
    let _span = Span::new("GpuSurface.sharp_status");
    if !TRACE_ENABLED.load(Ordering::Relaxed) {
        if let Ok(s) = surface.cast::<GpuSurface>() {
            return s.borrow().sharp_status_raw();
        }
    }
    Ok(surface.call_method0("sharp_status")?.extract::<i32>().unwrap_or(0))
}

pub(super) fn sharp_margin_pending(surface: &Object<'_>) -> PyResult<bool> {
    if let Ok(s) = surface.cast::<GpuSurface>() {
        return Ok(s.borrow().sharp_margin_pending_raw());
    }
    Ok(surface.call_method0("sharp_margin_pending")?.is(PyBool::new(surface.py(), true)))
}

pub(super) fn cancel_sharp(surface: &Object<'_>) -> PyResult<()> {
    if !TRACE_ENABLED.load(Ordering::Relaxed) {
        if let Ok(s) = surface.cast::<GpuSurface>() {
            s.borrow().cancel_sharp_raw();
            return Ok(());
        }
    }
    if let Some(cancel) = surface.getattr_opt("cancel_sharp")? {
        if !cancel.is_none() {
            cancel.call0()?;
        }
    }
    Ok(())
}

pub(super) fn apply_document_night(surface: &Object<'_>, pages: &Object<'_>) -> PyResult<bool> {
    let _span = Span::new("GpuSurface.apply_document_night");
    if let Ok(s) = surface.cast::<GpuSurface>() {
        return s.borrow().apply_document_night_py(pages);
    }
    surface.call_method1("apply_document_night", (pages,))?.is_truthy()
}

pub(super) fn release_document_night(surface: &Object<'_>) -> PyResult<()> {
    let _span = Span::new("GpuSurface.release_document_night");
    if let Ok(s) = surface.cast::<GpuSurface>() {
        return s.borrow().release_document_night_raw();
    }
    if let Some(release) = surface.getattr_opt("release_document_night")? {
        if !release.is_none() {
            release.call0()?;
        }
    }
    Ok(())
}
