use pyo3::exceptions::{PyImportError, PyRuntimeError, PyValueError};
use pyo3::prelude::*;
use pyo3::types::{PyBytes, PyDict, PyTuple};

use super::ffi;

type Object<'py> = Bound<'py, PyAny>;

pub(super) fn close_bitmaps(cache: &Object<'_>) -> PyResult<()> {
    let bitmaps = cache.call_method0("values")?.try_iter()?.collect::<PyResult<Vec<_>>>()?;
    for bitmap in bitmaps { ffi::bitmap_close(&bitmap.get_item(1)?)?; }
    cache.call_method0("clear")?;
    Ok(())
}

fn viewport_center(view: &Object<'_>) -> PyResult<Py<PyAny>> {
    let center = view.call_method0("viewport")?.call_method0("rect")?.call_method0("center")?;
    Ok(view.call_method1("mapToScene", (center,))?.unbind())
}

fn single_shot(view: &Object<'_>, slot: &str) -> PyResult<()> {
    view.py().import("PyQt5.QtCore")?.getattr("QTimer")?.call_method1("singleShot", (0, view.getattr(slot)?))?;
    Ok(())
}

#[pyfunction]
fn reader_opengl_allowed(mode: &Object<'_>, settings: &Object<'_>) -> PyResult<bool> {
    let os = mode.py().import("os")?;
    if os.getattr("name")?.ne("nt")? { return Ok(false); }
    let env = os.getattr("environ")?;
    let platform: String = env.call_method1("get", ("QT_QPA_PLATFORM", ""))?.call_method0("lower")?.extract()?;
    let disable: String = env.call_method1("get", ("SPDF_DISABLE_GPU", ""))?.call_method0("lower")?.extract()?;
    if matches!(platform.as_str(), "offscreen" | "minimal") || matches!(disable.as_str(), "1" | "true" | "yes") { return Ok(false); }
    if mode.is_none() { settings.call_method0("render_backend")?.ne("cpu") } else { mode.ne("cpu") }
}

#[pyfunction]
fn reader_configure_backend(view: &Object<'_>, mode: &Object<'_>, enable: bool, probe: &Object<'_>,
                            widget: &Object<'_>, gl_widget: &Object<'_>, qt: &Object<'_>) -> PyResult<()> {
    let py = view.py();
    view.setattr("_render_mode", mode)?;
    view.call_method0("apply_cpu_display_color")?;
    let probe = if enable { probe.call0()? } else { py.None().into_bound(py) };
    let available = !probe.is_none() && probe.getattr("available")?.is_truthy()?;
    let hardware = available && probe.getattr("driver")?.eq("hardware")?;
    let requested = available && (mode.ne("gpu")? || hardware);
    let reason = if !probe.is_none() && !available { probe.getattr("reason")? } else { "".into_pyobject(py)?.into_any() };
    if mode.eq("gpu")? && !requested && !reason.is_truthy()? {
        view.setattr("_backend_failure", "Direct2D hardware rendering is unavailable")?;
    } else { view.setattr("_backend_failure", reason)?; }
    view.setattr("_d2d_requested", requested)?;
    view.setattr("_d2d_hardware_requested", requested && hardware)?;
    if requested {
        let viewport = widget.call0()?;
        for attr in ["WA_NativeWindow", "WA_OpaquePaintEvent", "WA_NoSystemBackground"] {
            viewport.call_method1("setAttribute", (qt.getattr(attr)?,))?;
        }
        view.call_method1("setViewport", (viewport,))?;
    } else if enable && mode.ne("gpu")? {
        let setup = (|| -> PyResult<()> {
            let surface = gl_widget.call0()?;
            view.setattr("_gpu_surface", &surface)?;
            view.call_method1("setViewport", (surface,))?;
            Ok(())
        })();
        if let Err(error) = setup {
            if !error.is_instance_of::<PyRuntimeError>(py) && !error.is_instance_of::<PyImportError>(py) { return Err(error); }
            view.setattr("_gpu_surface", py.None())?;
            view.call_method1("setViewport", (widget.call0()?,))?;
        }
    } else { view.call_method1("setViewport", (widget.call0()?,))?; }
    view.call_method0("viewport")?.call_method1("setObjectName", ("documentViewportSurface",))?;
    view.call_method1("setMouseTracking", (true,))?;
    view.getattr("canvas")?.call_method0("refresh_cursor")?;
    Ok(())
}

#[pyfunction]
fn reader_apply_cpu_color(view: &Object<'_>, settings: &Object<'_>) -> PyResult<()> {
    let color = if view.getattr("_render_mode")?.eq("cpu")? { settings.call_method0("cpu_display_color")? }
                else { "rgb".into_pyobject(view.py())?.into_any() };
    let worker = view.getattr("_raster_worker")?;
    if color.eq(worker.getattr("color_mode")?)? { return Ok(()); }
    worker.setattr("color_mode", color)?;
    worker.call_method0("reset")?;
    for name in ["_previews", "_raster_previews"] { view.getattr(name)?.call_method0("clear")?; }
    view.call_method0("_clear_tiles")?;
    view.setattr("_night_display", view.py().None())?;
    view.call_method0("_schedule_refine")?;
    view.call_method0("viewport")?.call_method0("update")?;
    Ok(())
}

#[pyfunction]
fn reader_set_render_backend(view: &Object<'_>, mode: &Object<'_>, modes: &Object<'_>, allowed: &Object<'_>) -> PyResult<()> {
    if !modes.contains(mode)? { return Err(PyValueError::new_err("unsupported display renderer")); }
    let center = viewport_center(view)?;
    let document = view.getattr("_document")?;
    let pages = PyTuple::new(view.py(), view.getattr("_page_sizes")?.try_iter()?.collect::<PyResult<Vec<_>>>()?)?;
    let active = view.getattr("canvas")?.getattr("_active_page")?;
    view.call_method0("stop_rendering")?;
    for name in ["_suspended_rasterized_pages", "_vector_refine_attempted", "_prefetch_attempted", "_prefetch_failures"] {
        view.getattr(name)?.call_method0("clear")?;
    }
    super::viewport::while_updating(view, || {
        view.call_method0("_release_d2d_surface")?;
        view.setattr("_gpu_surface", view.py().None())?;
        view.call_method1("_configure_render_backend", (mode, allowed.call1((mode,))?))?;
        Ok(())
    })?;
    if !document.is_none() { view.call_method1("render_document", (document, pages, active))?; }
    super::viewport::while_updating(view, || {
        let py = view.py();
        view.call_method1("centerOn", (center.bind(py),))?;
        let actual = viewport_center(view)?;
        for (axis, name) in [("x", "horizontalScrollBar"), ("y", "verticalScrollBar")] {
            let desired: f64 = center.bind(py).call_method0(axis)?.extract()?;
            let actual: f64 = actual.bind(py).call_method0(axis)?.extract()?;
            let bar = view.call_method0(name)?;
            let value: i64 = bar.call_method0("value")?.extract()?;
            bar.call_method1("setValue", (value + (desired - actual).round_ties_even() as i64,))?;
        }
        Ok(())
    })?;
    if !view.getattr("_gpu_surface")?.is_none() { single_shot(view, "_verify_gpu")?; }
    view.call_method0("viewport")?.call_method0("update")?;
    view.call_method0("_notify_render_device")?;
    view.getattr("viewport_changed")?.call_method0("emit")?;
    Ok(())
}

#[pyfunction]
fn reader_display_device(view: &Object<'_>, composition: bool) -> PyResult<&'static str> {
    let d2d = view.getattr("_d2d_surface")?;
    if !d2d.is_none() {
        if composition {
            let dx12 = d2d.getattr("info")?.getattr_opt("is_dx12")?
                .is_some_and(|flag| flag.is_instance_of::<pyo3::types::PyBool>() && flag.is_truthy().unwrap_or(false));
            return Ok(if dx12 { "dx12" } else { "direct2d" });
        }
        return Ok(if d2d.getattr("info")?.getattr("driver")?.eq("hardware")? { "gpu" } else { "cpu" });
    }
    let gl = view.getattr("_gpu_surface")?;
    Ok(if !gl.is_none() && gl.call_method0("isValid")?.is_truthy()? {
        if composition { "opengl" } else { "gpu" }
    } else { "cpu" })
}

#[pyfunction]
fn reader_ensure_gpu(view: &Object<'_>, d2d: &Object<'_>) -> PyResult<()> {
    if !view.getattr("_d2d_requested")?.is_truthy()? || !view.getattr("_d2d_surface")?.is_none()
        || !view.call_method0("isVisible")?.is_truthy()? { return Ok(()); }
    let viewport = view.call_method0("viewport")?;
    let ratio = viewport.call_method0("devicePixelRatioF")?.extract::<f64>()?.max(1.0);
    let handle = view.py().import("builtins")?.call_method1("int", (viewport.call_method0("winId")?,))?;
    let width = (viewport.call_method0("width")?.extract::<f64>()? * ratio).round_ties_even() as i32;
    let height = (viewport.call_method0("height")?.extract::<f64>()? * ratio).round_ties_even() as i32;
    view.setattr("_d2d_surface", d2d.call1((handle, width, height, 96.0 * ratio))?)?;
    view.setattr("_d2d_size", (viewport.call_method0("size")?, ratio))?;
    view.call_method0("_notify_render_device")?;
    Ok(())
}

#[pyfunction]
fn reader_release_d2d(view: &Object<'_>, disable: bool) -> PyResult<()> {
    view.call_method0("_release_night_masks")?;
    view.call_method0("_cancel_sharp_refine")?;
    view.getattr("_sharp_attempted")?.call_method0("clear")?;
    for name in ["_d2d_previews", "_d2d_tiles"] { close_bitmaps(&view.getattr(name)?)?; }
    let kwargs = PyDict::new(view.py());
    kwargs.set_item("archive_standby", true)?;
    view.call_method("_clear_native_vector_scenes", (), Some(&kwargs))?;
    let surface = view.getattr("_d2d_surface")?;
    if !surface.is_none() {
        ffi::surface_close(&surface)?;
        view.setattr("_d2d_surface", view.py().None())?;
    }
    view.setattr("_d2d_size", view.py().None())?;
    if disable {
        view.setattr("_d2d_requested", false)?;
        view.getattr("_suspended_rasterized_pages")?.call_method0("clear")?;
        view.getattr("_render_preparation_timer")?.call_method0("start")?;
        single_shot(view, "_schedule_refine")?;
    }
    for name in ["_rasterized_pages", "_tile_backends"] { view.getattr(name)?.call_method0("clear")?; }
    view.call_method0("_notify_render_device")?;
    Ok(())
}

#[pyfunction]
fn reader_bitmap_bytes<'py>(pixmap: &Object<'py>, format: &Object<'py>) -> PyResult<(Bound<'py, PyBytes>, Object<'py>, Object<'py>, Object<'py>)> {
    let image = pixmap.call_method0("toImage")?.call_method1("convertToFormat", (format,))?;
    let bits = image.call_method0("constBits")?;
    bits.call_method1("setsize", (image.call_method0("byteCount")?,))?;
    let pixels = pixmap.py().get_type::<PyBytes>().call1((bits,))?.cast_into::<PyBytes>()?;
    Ok((pixels, image.call_method0("width")?, image.call_method0("height")?, image.call_method0("bytesPerLine")?))
}

#[pyfunction]
fn reader_native_bitmap<'py>(view: &Object<'py>, cache: &Object<'py>, key: &Object<'py>, pixmap: &Object<'py>) -> PyResult<Object<'py>> {
    let identity = pixmap.call_method0("cacheKey")?;
    let cached = cache.call_method1("get", (key,))?;
    if !cached.is_none() {
        let bitmap = cached.get_item(1)?;
        if cached.get_item(0)?.eq(&identity)? && !ffi::bitmap_is_closed(&bitmap)? { return Ok(bitmap); }
        ffi::bitmap_close(&bitmap)?;
    }
    let pixels = view.call_method1("_bitmap_bytes", (pixmap,))?;
    let bitmap = ffi::create_bitmap_bgra_tuple(&view.getattr("_d2d_surface")?, pixels.cast::<PyTuple>()?)?;
    cache.set_item(key, (identity, &bitmap))?;
    Ok(bitmap)
}

fn matrix(transform: &Object<'_>) -> PyResult<[f64; 6]> {
    let mut values = [0.0; 6];
    for (value, method) in values.iter_mut().zip(["m11", "m12", "m21", "m22", "dx", "dy"]) {
        *value = transform.call_method0(method)?.extract::<f64>()?;
    }
    Ok(values)
}

#[pyfunction]
fn reader_set_draw_transform(view: &Object<'_>, page: &Object<'_>, item: &Object<'_>, point: &Object<'_>) -> PyResult<()> {
    let [a, b, c, d, e, f] = matrix(page)?;
    let origin = view.call_method1("mapFromScene", (point.call1((0, 0))?,))?;
    let x: f64 = origin.call_method0("x")?.extract()?;
    let y: f64 = origin.call_method0("y")?.extract()?;
    let transform = if item.is_none() { [a, b, c, d, e + x, f + y] } else {
        let [ia, ib, ic, id, ie, jf]: [f64; 6] = item.extract()?;
        [a * ia + c * ib, b * ia + d * ib, a * ic + c * id, b * ic + d * id,
         a * ie + c * jf + e + x, b * ie + d * jf + f + y]
    };
    ffi::set_transform(&view.getattr("_d2d_surface")?, transform)?;
    Ok(())
}

#[pyfunction]
fn reader_native_page_transform(view: &Object<'_>, transform: &Object<'_>, origin: &Object<'_>) -> PyResult<(f64, f64, f64, f64, f64, f64)> {
    let ratio = view.call_method0("viewport")?.call_method0("devicePixelRatioF")?.extract::<f64>()?.max(1.0);
    let [a, b, c, d, e, f] = matrix(transform)?;
    let x: f64 = origin.call_method0("x")?.extract()?;
    let y: f64 = origin.call_method0("y")?.extract()?;
    Ok((a, b, c, d, ((e + x) * ratio).round_ties_even() / ratio, ((f + y) * ratio).round_ties_even() / ratio))
}

#[pyfunction]
fn reader_set_item_transform(view: &Object<'_>, page: &Object<'_>, item: &Object<'_>, point: &Object<'_>) -> PyResult<()> {
    if item.is_none() {
        view.call_method1("_set_page_transform", (page,))?;
        Ok(())
    } else { reader_set_draw_transform(view, page, item, point) }
}

#[pyfunction]
fn reader_release_bitmaps(cache: &Object<'_>) -> PyResult<()> { close_bitmaps(cache) }

#[pyfunction]
fn reader_verify_gpu(view: &Object<'_>, widget: &Object<'_>) -> PyResult<()> {
    let gl = view.getattr("_gpu_surface")?;
    if !gl.is_none() && !gl.call_method0("isValid")?.is_truthy()? {
        view.setattr("_gpu_surface", view.py().None())?;
        view.call_method1("setViewport", (widget.call0()?,))?;
        let viewport = view.call_method0("viewport")?;
        viewport.call_method1("setObjectName", ("documentViewportSurface",))?;
        view.call_method1("setMouseTracking", (true,))?;
        view.getattr("canvas")?.call_method0("refresh_cursor")?;
        viewport.call_method0("update")?;
    }
    view.call_method0("_notify_render_device")?;
    Ok(())
}

#[pyfunction]
fn reader_notify_device(view: &Object<'_>) -> PyResult<()> {
    let py = view.py();
    let device = view.getattr("render_device")?;
    let sorted = py.import("builtins")?.getattr("sorted")?;
    let entries = |name| -> PyResult<_> {
        let items = sorted.call1((view.getattr(name)?.call_method0("items")?,))?;
        PyTuple::new(py, items.try_iter()?.collect::<PyResult<Vec<_>>>()?)
    };
    let state = (&device, entries("_rasterized_pages")?, entries("_tile_backends")?).into_pyobject(py)?;
    if state.ne(view.getattr("_reported_render_device")?)? {
        view.setattr("_reported_render_device", state)?;
        view.getattr("render_device_changed")?.call_method1("emit", (device,))?;
    }
    Ok(())
}

#[pyfunction]
fn reader_rasterization_device<'py>(view: &Object<'py>, page: &Object<'py>) -> PyResult<Object<'py>> {
    if view.getattr("_d2d_surface")?.is_none() {
        return view.getattr("_suspended_rasterized_pages")?.call_method1("get", (page, "CPU"));
    }
    if view.getattr("render_device")?.ne("gpu")? { return Ok("CPU".into_pyobject(view.py())?.into_any()); }
    let suspended = view.getattr("_suspended_rasterized_pages")?.call_method1("get", (page, "CPU"))?;
    view.getattr("_rasterized_pages")?.call_method1("get", (page, suspended))
}

#[pyfunction]
fn reader_render_diagnostic<'py>(view: &Object<'py>, page: &Object<'py>, pending: &Object<'py>,
                                 cpu_features: &Object<'py>) -> PyResult<Bound<'py, PyDict>> {
    let py = view.py();
    let output = PyDict::new(py);
    output.set_item("features", PyTuple::empty(py))?;
    if !view.getattr("_d2d_surface")?.is_none() && view.getattr("render_device")?.ne("gpu")? {
        output.set_item("mode", "cpu")?;
        output.set_item("reason", "Direct2D WARP")?;
    } else if view.getattr("_d2d_requested")?.is_truthy()? {
        let scene = view.call_method1("_display_vector_scene", (page,))?;
        if scene.is_none() {
            output.set_item("mode", "pending")?;
            output.set_item("reason", "scene pending")?;
        } else {
            let features = scene.getattr("features")?;
            if !scene.getattr("supported")?.is_truthy()? {
                let reason = scene.getattr("reason")?;
                output.set_item("mode", if pending.contains(&reason)? { "pending" } else { "fallback" })?;
                output.set_item("reason", reason)?;
            } else {
                let mixed = !cpu_features.call_method1("isdisjoint", (&features,))?.is_truthy()?;
                output.set_item("mode", if mixed { "composite" } else { "direct" })?;
                output.set_item("reason", "")?;
                output.set_item("backends", view.getattr("_tile_backends")?.call_method1("get", (page, PyTuple::empty(py)))?)?;
            }
            output.set_item("features", features)?;
        }
    } else {
        let failure = view.getattr("_backend_failure")?;
        if view.getattr("composition_backend")?.eq("opengl")? {
            output.set_item("mode", "composite")?;
            output.set_item("reason", "OpenGL CPU tiles")?;
            output.set_item("backend_failure", failure)?;
        } else {
            output.set_item("mode", "cpu")?;
            if failure.is_truthy()? { output.set_item("reason", failure)?; }
            else { output.set_item("reason", "PyMuPDF")?; }
        }
    }
    Ok(output)
}

pub(super) fn register(module: &Bound<'_, PyModule>) -> PyResult<()> {
    module.add_function(wrap_pyfunction!(reader_opengl_allowed, module)?)?;
    module.add_function(wrap_pyfunction!(reader_configure_backend, module)?)?;
    module.add_function(wrap_pyfunction!(reader_apply_cpu_color, module)?)?;
    module.add_function(wrap_pyfunction!(reader_set_render_backend, module)?)?;
    module.add_function(wrap_pyfunction!(reader_display_device, module)?)?;
    module.add_function(wrap_pyfunction!(reader_ensure_gpu, module)?)?;
    module.add_function(wrap_pyfunction!(reader_release_d2d, module)?)?;
    module.add_function(wrap_pyfunction!(reader_bitmap_bytes, module)?)?;
    module.add_function(wrap_pyfunction!(reader_native_bitmap, module)?)?;
    module.add_function(wrap_pyfunction!(reader_set_draw_transform, module)?)?;
    module.add_function(wrap_pyfunction!(reader_native_page_transform, module)?)?;
    module.add_function(wrap_pyfunction!(reader_set_item_transform, module)?)?;
    module.add_function(wrap_pyfunction!(reader_release_bitmaps, module)?)?;
    module.add_function(wrap_pyfunction!(reader_verify_gpu, module)?)?;
    module.add_function(wrap_pyfunction!(reader_notify_device, module)?)?;
    module.add_function(wrap_pyfunction!(reader_rasterization_device, module)?)?;
    module.add_function(wrap_pyfunction!(reader_render_diagnostic, module)?)?;
    Ok(())
}
