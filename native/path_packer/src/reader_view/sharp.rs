use pyo3::exceptions::{PyOSError, PyRuntimeError, PyValueError};
use pyo3::prelude::*;
use pyo3::types::{PyBool, PyDict, PyTuple};

use super::ffi;

type Object<'py> = Bound<'py, PyAny>;

fn native_error(error: &PyErr, py: Python<'_>) -> bool {
    error.is_instance_of::<PyOSError>(py) || error.is_instance_of::<PyRuntimeError>(py)
        || error.is_instance_of::<PyValueError>(py)
}

fn timer_active(view: &Object<'_>, name: &str) -> PyResult<bool> {
    view.getattr(name)?.call_method0("isActive")?.is_truthy()
}

fn xy(point: &Object<'_>) -> PyResult<(f64, f64)> {
    Ok((point.call_method0("x")?.extract()?, point.call_method0("y")?.extract()?))
}

fn pending_margin(surface: &Object<'_>) -> PyResult<bool> {
    ffi::sharp_margin_pending(surface)
}

fn scene_for_page<'py>(view: &Object<'py>, page: &Object<'py>) -> PyResult<Object<'py>> {
    view.getattr("_d2d_vector_paths")?.call_method1("get", (page,))
}

fn same_linear_transform(first: &Object<'_>, second: &Object<'_>) -> PyResult<bool> {
    for index in 0..4 {
        if first.get_item(index)?.ne(second.get_item(index)?)? {
            return Ok(false);
        }
    }
    Ok(true)
}

fn shift(first: &Object<'_>, second: &Object<'_>, axis: usize) -> PyResult<f64> {
    let previous: f64 = first.get_item(4 + axis)?.extract()?;
    let current: f64 = second.get_item(4 + axis)?.extract()?;
    Ok((previous - current).abs())
}

#[pyfunction]
fn reader_prepare_zoom_sharp(view: &Object<'_>, transform: &Object<'_>, point: &Object<'_>) -> PyResult<()> {
    let anchor = view.getattr("_zoom_animation_anchor")?;
    let surface_size = view.getattr("_d2d_size")?;
    if anchor.is_none() || !view.getattr("_zoom_sharp_request")?.is_none() || surface_size.is_none() {
        return Ok(());
    }
    let page = anchor.get_item(0)?;
    let cached = scene_for_page(view, &page)?;
    if cached.is_none() || !view.getattr("_page_sizes")?.contains(&page)? {
        return Ok(());
    }
    let scene = cached.get_item(0)?;
    let retained = cached.get_item(3)?;
    if scene.is_none() || !scene.getattr("supported")?.is_truthy()? || !scene.getattr("viewport")?.is_none()
        || retained.is_none() || ffi::scene_is_closed(&retained)? || cached.get_item(1)?.len()? < 256
    {
        return Ok(());
    }
    let zoom = view.getattr("_zoom_animation_target")?;
    let (small, adaptive): (bool, bool) = view.call_method1("_zoom_vector_limits", (&scene,))?.extract()?;
    if small || (adaptive && view.call_method1("_has_zoom_vector_headroom", (&retained, &zoom))?.is_truthy()?) {
        return Ok(());
    }
    if scene.getattr("features")?.contains("image-downsample")?
        && scene.getattr("raster_scale")?.lt(view.call_method1("_vector_raster_scale", (&zoom,))?)?
    {
        return Ok(());
    }
    let layout = view.call_method1("_page_layout", (zoom,))?;
    let size = surface_size.get_item(0)?;
    let geometry = layout.call_method1("sharp_geometry", (&page, xy(&anchor.get_item(1)?)?,
        xy(&view.getattr("_zoom_animation_position")?)?, (size.call_method0("width")?, size.call_method0("height")?)))?;
    if !geometry.is_none() {
        let matrix = transform.call(geometry.get_item(0)?.cast::<PyTuple>()?, None)?;
        let offset = point.call(geometry.get_item(1)?.cast::<PyTuple>()?, None)?;
        let predicted = view.call_method1("_native_page_transform", (matrix, offset))?;
        let key = (retained, predicted, surface_size).into_pyobject(view.py())?;
        if view.call_method1("_request_sharp", (&page, &key))?.is_truthy()? {
            view.setattr("_zoom_sharp_request", (page, key))?;
        }
    }
    Ok(())
}

#[pyfunction]
fn reader_settle_zoom_sharp(view: &Object<'_>) -> PyResult<()> {
    view.setattr("_zoom_sharp_after_frame", false)?;
    let request = view.getattr("_zoom_sharp_request")?;
    if request.is_none() { return Ok(()); }
    view.setattr("_zoom_sharp_request", view.py().None())?;
    let page = request.get_item(0)?;
    let key = request.get_item(1)?;
    let cached = scene_for_page(view, &page)?;
    let retained = key.get_item(0)?;
    if !cached.is_none() && cached.get_item(3)?.is(&retained) && view.getattr("_page_transforms")?.contains(&page)? {
        let actual = view.call_method1("_retained_page_transform", (&page,))?;
        let viewport = view.call_method0("viewport")?;
        let ratio: f64 = viewport.call_method0("devicePixelRatioF")?.extract()?;
        let surface = (viewport.call_method0("size")?, ratio.max(1.0)).into_pyobject(view.py())?;
        let predicted = key.get_item(1)?;
        // Qt scroll positions are quantized to whole pixels during zoom.
        if surface.eq(key.get_item(2)?)? && same_linear_transform(&actual, &predicted)?
            && shift(&actual, &predicted, 0)? <= 2.0 && shift(&actual, &predicted, 1)? <= 2.0
        {
            let key = (retained, actual, surface).into_pyobject(view.py())?;
            view.getattr("_sharp_attempted")?.set_item(&page, &key)?;
            if !view.getattr("_sharp_pending_key")?.is_none() {
                view.setattr("_sharp_pending_key", (page, key))?;
                view.getattr("_sharp_events")?.call_method0("start")?;
            }
            return Ok(());
        }
    }
    view.call_method0("_cancel_sharp_refine")?;
    Ok(())
}

#[pyfunction]
fn reader_cancel_sharp(view: &Object<'_>) -> PyResult<()> {
    for name in ["_sharp_refine_timer", "_sharp_events"] {
        view.getattr(name)?.call_method0("stop")?;
    }
    for name in ["_sharp_pending_key", "_zoom_sharp_request"] {
        view.setattr(name, view.py().None())?;
    }
    view.setattr("_zoom_sharp_after_frame", false)?;
    view.getattr("_sharp_attempted")?.call_method0("clear")?;
    ffi::cancel_sharp(&view.getattr("_d2d_surface")?)?;
    Ok(())
}

#[pyfunction]
fn reader_schedule_sharp(view: &Object<'_>) -> PyResult<()> {
    if !timer_active(view, "_sharp_events")? || pending_margin(&view.getattr("_d2d_surface")?)? {
        view.getattr("_sharp_refine_timer")?.call_method1("start", (0,))?;
    }
    Ok(())
}

#[pyfunction]
fn reader_start_sharp(view: &Object<'_>) -> PyResult<()> {
    view.getattr("_sharp_refine_timer")?.call_method0("stop")?;
    let surface = view.getattr("_d2d_surface")?;
    if surface.is_none() || view.getattr("_document")?.is_none() || !view.call_method0("isVisible")?.is_truthy()? {
        return Ok(());
    }
    let worker = super::frame::worker_dx12(&surface)?;
    if !worker && super::frame::motion_enabled(view)? &&
        (timer_active(view, "_zoom_animation_timer")? || timer_active(view, "_gpu_pan_idle_timer")?) {
        // The final zoom frame or the pan idle event rearms refinement.
        return Ok(());
    }
    if timer_active(view, "_zoom_animation_timer")? {
        view.call_method0("_prepare_zoom_sharp")?;
        return Ok(());
    }
    if timer_active(view, "_sharp_events")? && !pending_margin(&surface)? { return Ok(()); }
    let mut visible: Vec<usize> = view.call_method1("_visible_pages", (view.call_method0("_visible_scene_rect")?,))?.extract()?;
    let attempted = PyDict::new(view.py());
    for (page, key) in view.getattr("_sharp_attempted")?.cast::<PyDict>()?.iter() {
        if visible.contains(&page.extract()?) { attempted.set_item(page, key)?; }
    }
    view.setattr("_sharp_attempted", &attempted)?;
    visible.sort_unstable();
    visible.dedup();
    for number in visible {
        let page = number.into_pyobject(view.py())?.into_any();
        let cached = scene_for_page(view, &page)?;
        if cached.is_none() { continue; }
        let retained = cached.get_item(3)?;
        if retained.is_none() { continue; }
        let scene = cached.get_item(0)?;
        if !worker && !scene.is_none()
            && ((!scene.getattr("viewport")?.is_none() && !view.call_method1("_viewport_scene_covers", (&page, &scene))?.is_truthy()?)
                || view.call_method1("_image_refinement_pending", (&page, &scene))?.is_truthy()?)
        { continue; }
        let transform = view.call_method1("_retained_page_transform", (&page,))?;
        let key = (&retained, &transform, view.getattr("_d2d_size")?).into_pyobject(view.py())?;
        let attempted = view.getattr("_sharp_attempted")?;
        if attempted.call_method1("get", (&page,))?.eq(&key)? { continue; }
        if timer_active(view, "_sharp_events")?
            && ffi::draw_sharp_scene(&surface, &retained, &transform)?
        { continue; }
        if view.call_method1("_request_sharp", (page, key))?.is_truthy()? { break; }
    }
    Ok(())
}

#[pyfunction]
fn reader_request_sharp<'py>(view: &Object<'py>, page: &Object<'py>, key: &Object<'py>) -> PyResult<Object<'py>> {
    view.getattr("_sharp_attempted")?.set_item(page, key)?;
    let pending = match ffi::request_sharp_scene(&view.getattr("_d2d_surface")?, &key.get_item(0)?, &key.get_item(1)?) {
        Ok(pending) => pending,
        Err(error) if native_error(&error, view.py()) => false,
        Err(error) => return Err(error),
    };
    if pending {
        view.setattr("_sharp_pending_key", (page, key))?;
        if !timer_active(view, "_zoom_animation_timer")? {
            view.getattr("_sharp_events")?.call_method0("start")?;
        }
    } else {
        view.call_method0("viewport")?.call_method0("update")?;
    }
    Ok(PyBool::new(view.py(), pending).to_owned().into_any())
}

#[pyfunction]
fn reader_sharp_event(view: &Object<'_>) -> PyResult<()> {
    let surface = view.getattr("_d2d_surface")?;
    let timer = view.getattr("_sharp_events")?;
    if surface.is_none() {
        timer.call_method0("stop")?;
        return Ok(());
    }
    let status = match ffi::sharp_status(&surface) {
        Ok(status) => status,
        Err(error) if native_error(&error, view.py()) => {
            timer.call_method0("stop")?;
            view.setattr("_sharp_pending_key", view.py().None())?;
            view.call_method1("_gpu_job_failed", (error.value(view.py()).str()?,))?;
            return Ok(());
        }
        Err(error) => return Err(error),
    };
    if matches!(status, 1 | 3) {
        if status == 3 { view.call_method0("viewport")?.call_method0("update")?; }
        return Ok(());
    }
    timer.call_method0("stop")?;
    let pending = view.getattr("_sharp_pending_key")?;
    if status == 2 && !pending.is_none() {
        view.getattr("_sharp_attempted")?.call_method1("pop", (pending.get_item(0)?, view.py().None()))?;
    }
    view.setattr("_sharp_pending_key", view.py().None())?;
    view.call_method0("viewport")?.call_method0("update")?;
    view.getattr("_sharp_refine_timer")?.call_method1("start", (0,))?;
    Ok(())
}

#[pyfunction]
fn reader_viewport_moved(view: &Object<'_>) -> PyResult<()> {
    if view.getattr("_updating")?.is_truthy()? { return Ok(()); }
    if view.getattr("_d2d_requested")?.is_truthy()? && view.getattr("_d2d_vector_paths")?.is_truthy()? {
        if super::frame::motion_enabled(view)? {
            view.setattr("_lod_fast_motion", timer_active(view, "_gpu_pan_idle_timer")?)?;
        }
        view.getattr("_gpu_pan_idle_timer")?.call_method0("start")?;
    }
    let pending = view.getattr("_sharp_pending_key")?;
    let mut keep = false;
    if !pending.is_none() {
        let page = pending.get_item(0)?;
        let key = pending.get_item(1)?;
        let cached = scene_for_page(view, &page)?;
        if !cached.is_none() && cached.get_item(3)?.is(&key.get_item(0)?) && view.getattr("_page_transforms")?.contains(&page)? {
            let current = view.call_method1("_retained_page_transform", (&page,))?;
            let previous = key.get_item(1)?;
            let viewport = view.call_method0("viewport")?;
            keep = key.get_item(2)?.eq(view.getattr("_d2d_size")?)? && same_linear_transform(&current, &previous)?
                && shift(&current, &previous, 0)? < viewport.call_method0("width")?.extract::<f64>()?
                && shift(&current, &previous, 1)? < viewport.call_method0("height")?.extract::<f64>()?
                && view.call_method1("_visible_pages", (view.call_method0("_visible_scene_rect")?,))?.contains(page)?;
        }
    }
    if !keep { view.call_method0("_cancel_sharp_refine")?; }
    view.call_method0("_pause_page_prefetch")?;
    view.call_method0("viewport")?.call_method0("update")?;
    view.getattr("viewport_changed")?.call_method0("emit")?;
    view.call_method0("_schedule_refine")?;
    if view.call_method0("_vector_raster_scale")?.ge(4)? { view.call_method0("_schedule_vector_refine")?; }
    Ok(())
}

pub(super) fn register(module: &Bound<'_, PyModule>) -> PyResult<()> {
    module.add_function(wrap_pyfunction!(reader_prepare_zoom_sharp, module)?)?;
    module.add_function(wrap_pyfunction!(reader_settle_zoom_sharp, module)?)?;
    module.add_function(wrap_pyfunction!(reader_cancel_sharp, module)?)?;
    module.add_function(wrap_pyfunction!(reader_schedule_sharp, module)?)?;
    module.add_function(wrap_pyfunction!(reader_start_sharp, module)?)?;
    module.add_function(wrap_pyfunction!(reader_request_sharp, module)?)?;
    module.add_function(wrap_pyfunction!(reader_sharp_event, module)?)?;
    module.add_function(wrap_pyfunction!(reader_viewport_moved, module)?)?;
    Ok(())
}
