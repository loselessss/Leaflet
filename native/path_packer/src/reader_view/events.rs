use pyo3::prelude::*;
use pyo3::exceptions::{PyOSError, PyRuntimeError, PyValueError};
use pyo3::types::PyDict;

type Object<'py> = Bound<'py, PyAny>;

fn controller<'py>(view: &Object<'py>) -> PyResult<Option<Object<'py>>> {
    Ok(view.getattr_opt("object_controller")?.filter(|value| !value.is_none()))
}

#[pyfunction]
fn reader_mouse_event(view: &Object<'_>, name: &str, event: &Object<'_>, middle: i64,
                      mouse_event: &Object<'_>, pointf: &Object<'_>) -> PyResult<()> {
    let canvas = view.getattr("canvas")?;
    let button = event.call_method0("button")?;
    let buttons = event.call_method0("buttons")?;
    let middle_pressed = button.extract::<i64>()? == middle;
    let pan = canvas.getattr("is_panning")?.is_truthy()?
        || middle_pressed || buttons.extract::<i64>()? & middle != 0;
    if let Some(controller) = controller(view)? {
        if matches!(name, "mousePressEvent" | "mouseDoubleClickEvent") && middle_pressed
            && controller.getattr("drag")?.is_truthy()?
        {
            controller.call_method0("cancel")?;
            controller.call_method0("refresh")?;
        }
        if !pan && controller.call_method1("mouse", (name, event))?.is_truthy()? {
            event.call_method0("accept")?;
            return Ok(());
        }
    }
    let point = view.call_method1("mapToScene", (event.call_method0("pos")?,))?;
    let global = pointf.call1((event.call_method0("globalPos")?,))?;
    let proxy = mouse_event.call1((event.call_method0("type")?, point, global,
                                 button, buttons, event.call_method0("modifiers")?))?;
    canvas.call_method1(name, (proxy,))?;
    event.call_method0("accept")?;
    Ok(())
}

#[pyfunction]
fn reader_key_event(view: &Object<'_>, event: &Object<'_>, release: bool) -> PyResult<bool> {
    let Some(controller) = controller(view)? else { return Ok(false) };
    let handled = if release {
        let kwargs = PyDict::new(view.py());
        kwargs.set_item("release", true)?;
        controller.call_method("key", (event,), Some(&kwargs))?
    } else {
        controller.call_method1("key", (event,))?
    };
    if handled.is_truthy()? {
        event.call_method0("accept")?;
        return Ok(true);
    }
    Ok(false)
}

#[pyfunction]
fn reader_focus_out(view: &Object<'_>) -> PyResult<()> {
    view.getattr("canvas")?.call_method0("cancel_pan")?;
    if let Some(controller) = controller(view)? {
        controller.call_method0("restore_hand")?;
        if controller.getattr("drag")?.is_truthy()? {
            controller.call_method0("cancel")?;
            controller.call_method0("refresh")?;
        }
    }
    Ok(())
}

#[pyfunction]
fn reader_leave(view: &Object<'_>) -> PyResult<()> {
    if let Some(controller) = controller(view)? {
        controller.setattr("hovered", view.py().None())?;
        let viewport = view.call_method0("viewport")?;
        if !view.getattr("canvas")?.getattr("is_panning")?.is_truthy()? {
            viewport.call_method0("unsetCursor")?;
        }
        viewport.call_method0("update")?;
    }
    Ok(())
}

#[pyfunction]
fn reader_context_menu(view: &Object<'_>, event: &Object<'_>) -> PyResult<()> {
    let canvas = view.getattr("canvas")?;
    let scene_point = view.call_method1("mapToScene", (event.call_method0("pos")?,))?;
    let point = canvas.call_method1("_activate_at", (scene_point,))?;
    if !point.is_none() {
        canvas.getattr("context_requested")?.call_method1("emit", (point, event.call_method0("globalPos")?))?;
    }
    event.call_method0("accept")?;
    Ok(())
}

#[pyfunction]
fn reader_wheel_event(view: &Object<'_>, event: &Object<'_>, control: i64, alt: i64,
                      scroll_delta: &Object<'_>, pan_wheel: &Object<'_>) -> PyResult<bool> {
    let delta: i32 = event.call_method0("angleDelta")?.call_method0("y")?.extract()?;
    let modifiers: i64 = event.call_method0("modifiers")?.extract()?;
    let zooming = modifiers & (control | alt) != 0;
    let pan = || -> PyResult<bool> {
        let kwargs = PyDict::new(view.py());
        kwargs.set_item("set_position", view.getattr("_set_pan_position")?)?;
        pan_wheel.call((view, event), Some(&kwargs))?.is_truthy()
    };
    if !zooming {
        let dx: i32 = scroll_delta.call1((event,))?.call_method0("x")?.extract()?;
        if (dx != 0 || delta == 0) && pan()? {
            view.setattr("_flip_accum", 0)?;
            return Ok(true);
        }
    }
    if delta == 0 {
        return Ok(false);
    }
    if zooming {
        let animating = view.getattr("_zoom_animation_timer")?.call_method0("isActive")?.is_truthy()?;
        let base = view.getattr(if animating { "_zoom_animation_target" } else { "zoom" })?.extract()?;
        let zoom = super::reader_wheel_zoom(base, delta, modifiers & control != 0);
        view.call_method1("_start_zoom_animation", (zoom, event.call_method0("pos")?))?;
        event.call_method0("accept")?;
        return Ok(true);
    }
    let bar = view.call_method0("verticalScrollBar")?;
    let (at_edge, accumulated, direction) = super::reader_wheel_flip(
        delta, bar.call_method0("value")?.extract()?, bar.call_method0("minimum")?.extract()?,
        bar.call_method0("maximum")?.extract()?, view.getattr("_flip_accum")?.extract()?,
        view.getattr("FLIP_THRESHOLD")?.extract()?,
    );
    view.setattr("_flip_accum", accumulated)?;
    if at_edge {
        if direction != 0 {
            view.getattr("page_flip")?.call_method1("emit", (direction,))?;
        }
        event.call_method0("accept")?;
        return Ok(true);
    }
    pan()
}

#[pyfunction]
fn reader_paint_event(view: &Object<'_>, event: &Object<'_>, qt_paint: &Object<'_>) -> PyResult<()> {
    if view.getattr("_d2d_requested")?.is_truthy()? {
        let painted = (|| -> PyResult<bool> {
            if view.getattr("_d2d_surface")?.is_none() {
                view.call_method0("_ensure_gpu")?;
            }
            if view.getattr("_d2d_surface")?.is_none() {
                return Ok(false);
            }
            view.call_method0("_paint_gpu")?;
            event.call_method0("accept")?;
            view.call_method0("_finish_initial_gpu_frame")?;
            Ok(true)
        })();
        match painted {
            Ok(true) => return Ok(()),
            Ok(false) => {},
            Err(error) => {
                let py = view.py();
                if !(error.is_instance_of::<PyOSError>(py) || error.is_instance_of::<PyRuntimeError>(py)
                    || error.is_instance_of::<PyValueError>(py))
                {
                    return Err(error);
                }
                // Device loss keeps the PDF available through the Qt painter.
                view.setattr("_backend_failure", error.value(py).str()?)?;
                let kwargs = PyDict::new(py);
                kwargs.set_item("disable", true)?;
                view.call_method("_release_d2d_surface", (), Some(&kwargs))?;
            }
        }
    }
    qt_paint.call1((event,))?;
    view.call_method0("_finish_initial_gpu_frame")?;
    Ok(())
}

#[pyfunction]
fn reader_show(view: &Object<'_>, timer: &Object<'_>) -> PyResult<()> {
    timer.call_method1("singleShot", (0, view.getattr("_verify_gpu")?))?;
    if view.getattr("_d2d_requested")?.is_truthy()? {
        timer.call_method1("singleShot", (0, view.call_method0("viewport")?.getattr("update")?))?;
    }
    for method in ["_schedule_refine", "_schedule_vector_refine", "_schedule_page_prefetch"] {
        view.call_method0(method)?;
    }
    if view.getattr("_d2d_hardware_requested")?.is_truthy()? {
        for page in view.getattr("_page_sizes")?.try_iter()? {
            view.call_method1("_schedule_initial_preview", (page?,))?;
        }
    }
    Ok(())
}

#[pyfunction]
fn reader_hide(view: &Object<'_>) -> PyResult<()> {
    view.getattr("canvas")?.call_method0("cancel_pan")?;
    view.call_method0("stop_rendering")?;
    view.call_method0("_discard_initial_previews")?;
    view.getattr("_raster_worker")?.call_method0("reset")?;
    view.getattr("_raster_previews")?.call_method0("clear")?;
    if !view.getattr("_d2d_surface")?.is_none() && view.getattr("render_device")?.eq("gpu")? {
        view.getattr("_suspended_rasterized_pages")?.call_method1("update", (view.getattr("_rasterized_pages")?,))?;
    }
    view.call_method0("_release_d2d_surface")?;
    Ok(())
}

#[pyfunction]
fn reader_refresh_density(view: &Object<'_>) -> PyResult<()> {
    view.call_method0("_release_d2d_surface")?;
    let viewport = view.call_method0("viewport")?;
    viewport.call_method0("updateGeometry")?;
    viewport.call_method0("update")?;
    view.call_method0("_schedule_refine")?;
    view.call_method0("_schedule_vector_refine")?;
    Ok(())
}

pub(super) fn register(module: &Bound<'_, PyModule>) -> PyResult<()> {
    module.add_function(wrap_pyfunction!(reader_mouse_event, module)?)?;
    module.add_function(wrap_pyfunction!(reader_key_event, module)?)?;
    module.add_function(wrap_pyfunction!(reader_focus_out, module)?)?;
    module.add_function(wrap_pyfunction!(reader_leave, module)?)?;
    module.add_function(wrap_pyfunction!(reader_context_menu, module)?)?;
    module.add_function(wrap_pyfunction!(reader_wheel_event, module)?)?;
    module.add_function(wrap_pyfunction!(reader_paint_event, module)?)?;
    module.add_function(wrap_pyfunction!(reader_show, module)?)?;
    module.add_function(wrap_pyfunction!(reader_hide, module)?)?;
    module.add_function(wrap_pyfunction!(reader_refresh_density, module)?)?;
    Ok(())
}
