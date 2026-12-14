use pyo3::prelude::*;
use pyo3::types::{PyDict, PyList, PySet};

use super::ffi;

type Object<'py> = Bound<'py, PyAny>;

fn connect(signal: &Object<'_>, slot: &Object<'_>) -> PyResult<()> {
    signal.call_method1("connect", (slot,))?;
    Ok(())
}

fn timer(view: &Object<'_>, timer_class: &Object<'_>, name: &str, slot: &str,
         single_shot: bool, interval: Option<i32>, timer_type: Option<Object<'_>>) -> PyResult<()> {
    let kwargs = PyDict::new(view.py());
    if let Some(interval) = interval { kwargs.set_item("interval", interval)?; }
    let timer = timer_class.call((view,), Some(&kwargs))?;
    if single_shot { timer.call_method1("setSingleShot", (true,))?; }
    if let Some(timer_type) = timer_type { timer.call_method1("setTimerType", (timer_type,))?; }
    connect(&timer.getattr("timeout")?, &view.getattr(slot)?)?;
    view.setattr(name, timer)?;
    Ok(())
}

#[pyfunction]
fn reader_initialize_widget(view: &Object<'_>, canvas_type: &Object<'_>, use_opengl: &Object<'_>,
                            document_colors: bool, opengl_allowed: &Object<'_>, idle_ms: i32) -> PyResult<()> {
    let py = view.py();
    let widgets = py.import("PyQt5.QtWidgets")?;
    let core = py.import("PyQt5.QtCore")?;
    let qt = core.getattr("Qt")?;
    let timer_class = core.getattr("QTimer")?;
    let graphics_view = widgets.getattr("QGraphicsView")?;
    let painter = py.import("PyQt5.QtGui")?.getattr("QPainter")?;
    let app = widgets.getattr("QApplication")?.call_method0("instance")?;
    let settings = py.import("pdfeditor.settings")?;

    view.call_method1("setObjectName", ("documentViewport",))?;
    view.call_method1("setScene", (widgets.getattr("QGraphicsScene")?.call1((view,))?,))?;
    view.call_method1("setAlignment", (qt.getattr("AlignCenter")?,))?;
    for method in ["setTransformationAnchor", "setResizeAnchor"] {
        view.call_method1(method, (graphics_view.getattr("NoAnchor")?,))?;
    }
    for method in ["setHorizontalScrollBarPolicy", "setVerticalScrollBarPolicy"] {
        view.call_method1(method, (qt.getattr("ScrollBarAlwaysOn")?,))?;
    }
    view.call_method1("setViewportUpdateMode", (graphics_view.getattr("FullViewportUpdate")?,))?;
    view.call_method1("setRenderHint", (painter.getattr("SmoothPixmapTransform")?,))?;

    for name in ["zoom", "_vector_refine_scale", "_zoom_animation_start", "_zoom_animation_target"] {
        view.setattr(name, 1.0)?;
    }
    view.setattr("_zoom_animation_started", 0.0)?;
    for name in ["_flip_accum", "_tile_bytes", "_native_retention_budget"] { view.setattr(name, 0)?; }
    for name in ["_updating", "_zoom_sharp_after_frame", "_render_preparing"] { view.setattr(name, false)?; }
    for name in ["_document", "_gpu_surface", "_d2d_surface", "_d2d_size", "_night_display",
                 "_appearance_controller", "_standby_gpu_scene", "_gpu_overview_page", "_reported_render_device",
                 "_vector_refine_document", "_vector_refine_process", "_vector_refine_job", "_zoom_animation_position",
                 "_zoom_animation_anchor", "_sharp_pending_key", "_zoom_sharp_request", "_gpu_preparation_page"]
    { view.setattr(name, py.None())?; }
    for name in ["_page_sizes", "_page_transforms", "_rotations", "_previews", "_raster_previews",
                 "_initial_preview_waiting", "_initial_preview_jobs", "_d2d_previews", "_d2d_tiles", "_night_gpu_masks",
                 "_vector_pages", "_vector_viewport_pages", "_d2d_vector_paths", "_rasterized_pages", "_tile_backends",
                 "_suspended_rasterized_pages", "_sharp_attempted"]
    { view.setattr(name, PyDict::new(py))?; }
    for name in ["_gpu_presented_pages", "_wanted", "_vector_refine_attempted", "_prefetch_attempted"] {
        view.setattr(name, PySet::empty(py)?)?;
    }
    for name in ["_pending", "_vector_refine_pages"] { view.setattr(name, PyList::empty(py))?; }
    view.setattr("_reader_layout", Py::new(py, super::ReaderLayout::new(Vec::new(), 1.0)?)?)?;
    view.setattr("_tiles", py.import("collections")?.call_method0("OrderedDict")?)?;
    view.setattr("_zoom_vector_headroom", py.import("weakref")?.call_method0("WeakKeyDictionary")?)?;
    let raster = py.import("pdfeditor.reader_raster")?.getattr("ReaderRaster")?.call1((view,))?;
    connect(&raster.getattr("ready")?, &view.getattr("_accept_raster_result")?)?;
    view.setattr("_raster_worker", raster)?;
    view.setattr("_gpu_cpu_preview", settings.call_method0("gpu_cpu_preview")?)?;
    view.setattr("_document_colors_allowed", document_colors)?;
    let night = document_colors && settings.call_method0("document_night")?.is_truthy()?
        && app.call_method1("property", ("leafletDark",))?.is_truthy()?;
    view.setattr("_document_night_enabled", night)?;
    view.call_method0("_init_prefetch_state")?;
    for (name, slot, single_shot, interval) in [
        ("_initial_preview_timer", "_poll_initial_previews", false, Some(25)),
        ("_tile_timer", "_render_next_tile", true, None),
        ("_refine_timer", "_plan_tiles", true, None),
        ("_vector_refine_timer", "_refresh_next_vector_page", true, None),
        ("_prefetch_timer", "_prefetch_next_page", true, None),
        ("_vector_refine_poll_timer", "_poll_vector_refine_worker", false, Some(10)),
        ("_gpu_pan_idle_timer", "_update_viewport_widget", true, Some(idle_ms)),
        ("_sharp_refine_timer", "_start_sharp_refine", true, None),
        ("_render_preparation_timer", "_update_render_preparation", true, Some(0)),
    ] { timer(view, &timer_class, name, slot, single_shot, interval, None)?; }
    timer(view, &timer_class, "_zoom_animation_timer", "_animate_zoom_step", true, None, Some(qt.getattr("PreciseTimer")?))?;
    let wake = py.import("pdfeditor.sharp_events")?.getattr("SharpEvents")?.call1((view,))?;
    view.setattr("_sharp_events", wake)?;
    let canvas = canvas_type.call1((view,))?;
    view.setattr("canvas", &canvas)?;
    if use_opengl.is_none() {
        view.call_method1("_configure_render_backend", (settings.call_method0("render_backend")?, opengl_allowed.call0()?))?;
    } else {
        view.call_method1("_configure_render_backend", ("auto", use_opengl))?;
    }
    connect(&canvas.getattr("pan_requested")?, &view.getattr("_pan_canvas")?)?;
    for name in ["horizontalScrollBar", "verticalScrollBar"] {
        connect(&view.call_method0(name)?.getattr("valueChanged")?, &view.getattr("_viewport_moved")?)?;
    }
    if document_colors {
        if let Some(controller) = app.getattr_opt("_leaflet_theme_controller")? {
            if !controller.is_none() { view.call_method1("bind_appearance_controller", (controller,))?; }
        }
    }
    Ok(())
}

#[pyfunction]
fn reader_bind_appearance(view: &Object<'_>, controller: &Object<'_>) -> PyResult<()> {
    if !view.getattr("_document_colors_allowed")?.is_truthy()? { return Ok(()); }
    let previous = view.getattr("_appearance_controller")?;
    if previous.is(controller) { return Ok(()); }
    let slot = view.getattr("_document_colors_changed")?;
    if !previous.is_none() { previous.getattr("appearance_changed")?.call_method1("disconnect", (&slot,))?; }
    view.setattr("_appearance_controller", controller)?;
    connect(&controller.getattr("appearance_changed")?, &slot)?;
    view.call_method0("_document_colors_changed")?;
    Ok(())
}

#[pyfunction]
fn reader_document_colors_changed(view: &Object<'_>, settings: &Object<'_>) -> PyResult<()> {
    let night = view.getattr("_document_colors_allowed")?.is_truthy()?
        && settings.call_method0("document_night")?.is_truthy()?
        && view.getattr("_appearance_controller")?.getattr("dark")?.is_truthy()?;
    view.setattr("_document_night_enabled", night)?;
    if !night {
        view.setattr("_night_display", view.py().None())?;
        view.call_method0("_release_night_masks")?;
        let surface = view.getattr("_d2d_surface")?;
        if !surface.is_none() { ffi::release_document_night(&surface)?; }
    }
    view.call_method0("viewport")?.call_method0("update")?;
    Ok(())
}

#[pyfunction]
fn reader_night_plan<'py>(view: &Object<'py>, page: &Object<'py>, preview: &Object<'py>) -> PyResult<Object<'py>> {
    let py = view.py();
    if !view.getattr("_document_night_enabled")?.is_truthy()? || preview.call_method0("isNull")?.is_truthy()? {
        return Ok(py.None().into_bound(py));
    }
    let mut display = view.getattr("_night_display")?;
    if display.is_none() {
        display = py.import("pdfeditor.document_night")?.call_method0("NightDisplay")?;
        view.setattr("_night_display", &display)?;
    }
    display.call_method1("plan", (view.getattr("_document")?, page, preview, view.getattr("_page_sizes")?.get_item(page)?))
}

pub(super) fn register(module: &Bound<'_, PyModule>) -> PyResult<()> {
    module.add_function(wrap_pyfunction!(reader_initialize_widget, module)?)?;
    module.add_function(wrap_pyfunction!(reader_bind_appearance, module)?)?;
    module.add_function(wrap_pyfunction!(reader_document_colors_changed, module)?)?;
    module.add_function(wrap_pyfunction!(reader_night_plan, module)?)?;
    Ok(())
}
