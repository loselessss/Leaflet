use pyo3::exceptions::PyValueError;
use pyo3::prelude::*;
use pyo3::types::{PyDict, PyList, PyTuple};

type Object<'py> = Bound<'py, PyAny>;

fn viewport_center<'py>(view: &Object<'py>) -> PyResult<Object<'py>> {
    view.call_method0("viewport")?.call_method0("rect")?.call_method0("center")
}

fn point_pair(point: &Object<'_>) -> PyResult<(f64, f64)> {
    Ok((point.call_method0("x")?.extract()?, point.call_method0("y")?.extract()?))
}

fn zoom_target(view: &Object<'_>, requested: f64) -> PyResult<f64> {
    let minimum: f64 = view.getattr("ZOOM_MIN")?.extract()?;
    let maximum: f64 = view.getattr("ZOOM_MAX")?.extract()?;
    Ok(maximum.min(requested).max(minimum))
}

fn update_viewport(view: &Object<'_>) -> PyResult<()> {
    view.call_method0("viewport")?.call_method0("update")?;
    view.getattr("viewport_changed")?.call_method0("emit")?;
    Ok(())
}

pub(super) fn while_updating<T>(view: &Object<'_>, action: impl FnOnce() -> PyResult<T>) -> PyResult<T> {
    view.setattr("_updating", true)?;
    let result = action();
    view.setattr("_updating", false)?;
    result
}

fn apply_matrix<'py>(callable: &Object<'py>, values: &Object<'py>) -> PyResult<Object<'py>> {
    callable.call(values.cast::<PyTuple>()?, None)
}

#[pyfunction]
fn reader_layout_pages(view: &Object<'_>, notify: bool, transform: &Object<'_>, rect: &Object<'_>,
                       pixmap: &Object<'_>) -> PyResult<()> {
    while_updating(view, || {
        let canvas = view.getattr("canvas")?;
        let zoom = view.getattr("zoom")?;
        canvas.setattr("zoom", &zoom)?;
        let layout = view.call_method1("_page_layout", (zoom,))?;
        view.setattr("_reader_layout", &layout)?;
        let geometry = layout.call_method0("geometry")?;
        let mut rows = Vec::new();
        let transforms = PyDict::new(view.py());
        let empty = pixmap.call0()?;
        let previews = view.getattr("_previews")?;
        for row in geometry.get_item(0)?.try_iter()? {
            let row = row?;
            let page = row.get_item(0)?;
            transforms.set_item(&page, apply_matrix(transform, &row.get_item(1)?)?)?;
            let preview = previews.call_method1("get", (&page, &empty))?;
            rows.push((page, preview, apply_matrix(rect, &row.get_item(2)?)?));
        }
        view.setattr("_page_transforms", transforms)?;
        if let Some((_, preview, _)) = rows.first() {
            canvas.setattr("_pix", preview)?;
        } else {
            canvas.setattr("_pix", view.py().None())?;
        }
        canvas.setattr("_pages", PyList::new(view.py(), rows)?)?;
        view.call_method1("setSceneRect", (apply_matrix(rect, &geometry.get_item(1)?)?,))?;
        Ok(())
    })?;
    if notify {
        update_viewport(view)?;
    }
    Ok(())
}

#[pyfunction]
fn reader_rotate_page(view: &Object<'_>, page: &Object<'_>, degrees: i32) -> PyResult<()> {
    if view.getattr("_document")?.is_none() || !view.getattr("_page_sizes")?.contains(page)? {
        return Ok(());
    }
    if degrees % 90 != 0 {
        return Err(PyValueError::new_err("View rotation must be a multiple of 90 degrees"));
    }
    let rotation: i32 = view.call_method1("page_rotation", (page,))?.extract()?;
    let rotation = (rotation + degrees.rem_euclid(360)).rem_euclid(360);
    let rotations = view.getattr("_rotations")?;
    if rotation != 0 {
        rotations.set_item(page, rotation)?;
    } else {
        rotations.call_method1("pop", (page, view.py().None()))?;
    }
    for method in ["stop_rendering", "_layout_pages", "_schedule_refine"] {
        view.call_method0(method)?;
    }
    Ok(())
}

#[pyfunction]
fn reader_apply_preview_zoom(view: &Object<'_>, zoom: f64, position: &Object<'_>, anchor: &Object<'_>,
                             current_anchor: &Object<'_>, keep_sharp: bool) -> PyResult<()> {
    let position = if position.is_none() { viewport_center(view)? } else { position.clone() };
    let canvas = view.getattr("canvas")?;
    let anchor = if anchor.is(current_anchor) {
        canvas.call_method1("_page_point", (view.call_method1("mapToScene", (&position,))?,))?
    } else {
        anchor.clone()
    };
    // The toolbar may have already set view.zoom. The canvas tracks the displayed zoom.
    let old_zoom: f64 = canvas.getattr("zoom")?.extract()?;
    view.setattr("zoom", zoom_target(view, zoom)?)?;
    let kwargs = PyDict::new(view.py());
    kwargs.set_item("keep_zoom_animation", true)?;
    kwargs.set_item("keep_vector_refine_worker", true)?;
    kwargs.set_item("keep_sharp_refine", keep_sharp)?;
    view.call_method("stop_rendering", (), Some(&kwargs))?;
    kwargs.clear();
    kwargs.set_item("notify", false)?;
    view.call_method("_layout_pages", (), Some(&kwargs))?;
    if !anchor.is_none() {
        let actual = view.call_method1("mapToScene", (&position,))?;
        let shift = view.getattr("_reader_layout")?.call_method1("anchor_shift", (
            anchor.get_item(0)?, point_pair(&anchor.get_item(1)?)?, point_pair(&actual)?,
        ))?;
        if let Some((dx, dy)) = shift.extract::<Option<(i64, i64)>>()? {
            while_updating(view, || {
                for (name, delta) in [("horizontalScrollBar", dx), ("verticalScrollBar", dy)] {
                    let bar = view.call_method0(name)?;
                    let value: i64 = bar.call_method0("value")?.extract()?;
                    bar.call_method1("setValue", (value + delta,))?;
                }
                Ok(())
            })?;
        }
    }
    view.call_method1("_schedule_refine", (90,))?;
    let timer = view.getattr("_zoom_animation_timer")?;
    if keep_sharp && !timer.call_method0("isActive")?.is_truthy()? {
        view.call_method0("_settle_zoom_sharp")?;
        if super::frame::motion_enabled(view)? {
            view.call_method0("_schedule_visible_sharp_refine")?;
        }
    }
    if !timer.call_method0("isActive")?.is_truthy()? && view.getattr("zoom")?.ne(old_zoom)? {
        view.call_method1("_schedule_vector_refine", (0,))?;
    }
    update_viewport(view)?;
    let zoom = view.getattr("zoom")?;
    if zoom.ne(old_zoom)? {
        view.getattr("zoom_changed")?.call_method1("emit", (zoom,))?;
    }
    view.call_method0("_schedule_page_prefetch")?;
    Ok(())
}

#[pyfunction]
fn reader_preview_zoom(view: &Object<'_>, zoom: f64, position: &Object<'_>) -> PyResult<()> {
    view.getattr("_zoom_animation_timer")?.call_method0("stop")?;
    let target = zoom_target(view, zoom)?;
    view.setattr("_zoom_animation_target", target)?;
    view.call_method1("_apply_preview_zoom", (target, position))?;
    Ok(())
}

#[pyfunction]
fn reader_start_zoom_animation(view: &Object<'_>, zoom: f64, position: &Object<'_>,
                               monotonic: &Object<'_>) -> PyResult<()> {
    let target = zoom_target(view, zoom)?;
    let timer = view.getattr("_zoom_animation_timer")?;
    let animating = timer.call_method0("isActive")?.is_truthy()?;
    if animating && view.getattr("_zoom_animation_target")?.eq(target)? {
        return Ok(());
    }
    let current = view.getattr("zoom")?;
    if current.eq(target)? {
        if animating {
            view.call_method0("_cancel_sharp_refine")?;
        }
        timer.call_method0("stop")?;
        if animating && super::frame::motion_enabled(view)? {
            update_viewport(view)?;
            view.call_method0("_schedule_visible_sharp_refine")?;
        }
        return Ok(());
    }
    view.call_method0("_cancel_sharp_refine")?;
    let position = if position.is_none() { viewport_center(view)? } else { position.clone() };
    view.setattr("_zoom_animation_start", &current)?;
    view.setattr("_zoom_animation_target", target)?;
    view.setattr("_zoom_animation_position", &position)?;
    let point = view.call_method1("mapToScene", (position,))?;
    let anchor = view.getattr("canvas")?.call_method1("_page_point", (point,))?;
    view.setattr("_zoom_animation_anchor", &anchor)?;
    view.setattr("_zoom_animation_started", monotonic.call0()?)?;
    timer.call_method1("start", (0,))?;
    let adaptive = super::frame::motion_enabled(view)?;
    if adaptive {
        let ratio = target / current.extract::<f64>()?;
        view.setattr("_lod_fast_motion", animating || !(0.8..=1.25).contains(&ratio))?;
    }
    view.setattr("_zoom_sharp_after_frame", !adaptive && !view.getattr("_d2d_surface")?.is_none() && !anchor.is_none())?;
    Ok(())
}

#[pyfunction]
fn reader_animate_zoom(view: &Object<'_>, now: f64, duration: f64, frame_ms: i32) -> PyResult<()> {
    let started: f64 = view.getattr("_zoom_animation_started")?.extract()?;
    let (zoom, delay) = super::reader_zoom_frame(view.getattr("_zoom_animation_start")?.extract()?,
        view.getattr("_zoom_animation_target")?.extract()?, now - started, duration, frame_ms);
    if let Some(delay) = delay {
        view.getattr("_zoom_animation_timer")?.call_method1("start", (delay,))?;
    }
    let kwargs = PyDict::new(view.py());
    kwargs.set_item("keep_sharp_refine", true)?;
    view.call_method("_apply_preview_zoom", (zoom, view.getattr("_zoom_animation_position")?,
                     view.getattr("_zoom_animation_anchor")?), Some(&kwargs))?;
    Ok(())
}

pub(super) fn register(module: &Bound<'_, PyModule>) -> PyResult<()> {
    module.add_function(wrap_pyfunction!(reader_layout_pages, module)?)?;
    module.add_function(wrap_pyfunction!(reader_rotate_page, module)?)?;
    module.add_function(wrap_pyfunction!(reader_apply_preview_zoom, module)?)?;
    module.add_function(wrap_pyfunction!(reader_preview_zoom, module)?)?;
    module.add_function(wrap_pyfunction!(reader_start_zoom_animation, module)?)?;
    module.add_function(wrap_pyfunction!(reader_animate_zoom, module)?)?;
    module.add_function(wrap_pyfunction!(reader_set_pan_position, module)?)?;
    module.add_function(wrap_pyfunction!(reader_pan_canvas, module)?)?;
    module.add_function(wrap_pyfunction!(reader_center_on_fraction, module)?)?;
    module.add_function(wrap_pyfunction!(reader_ensure_visible, module)?)?;
    module.add_function(wrap_pyfunction!(reader_page_layout, module)?)?;
    module.add_function(wrap_pyfunction!(reader_displayed_page_size, module)?)?;
    module.add_function(wrap_pyfunction!(reader_gpu_visible_region, module)?)?;
    module.add_function(wrap_pyfunction!(reader_retained_page_transform, module)?)?;
    module.add_function(wrap_pyfunction!(reader_viewport_raster_scale, module)?)?;
    module.add_function(wrap_pyfunction!(reader_zoom_scene_timeout, module)?)?;
    module.add_function(wrap_pyfunction!(reader_apply_cache_settings, module)?)?;
    Ok(())
}

fn batch_scroll(view: &Object<'_>, action: impl FnOnce() -> PyResult<()>) -> PyResult<()> {
    let horizontal = view.call_method0("horizontalScrollBar")?;
    let vertical = view.call_method0("verticalScrollBar")?;
    let x = horizontal.call_method0("value")?;
    let y = vertical.call_method0("value")?;
    let updating = view.getattr("_updating")?;
    view.setattr("_updating", true)?;
    let result = action();
    view.setattr("_updating", &updating)?;
    if !updating.is_truthy()? && (x.ne(horizontal.call_method0("value")?)? || y.ne(vertical.call_method0("value")?)?) {
        view.call_method0("_viewport_moved")?;
    }
    result
}

#[pyfunction]
fn reader_set_pan_position(view: &Object<'_>, x: &Object<'_>, y: &Object<'_>) -> PyResult<()> {
    batch_scroll(view, || {
        view.call_method0("horizontalScrollBar")?.call_method1("setValue", (x,))?;
        view.call_method0("verticalScrollBar")?.call_method1("setValue", (y,))?;
        Ok(())
    })
}

#[pyfunction]
fn reader_pan_canvas(view: &Object<'_>, delta: &Object<'_>) -> PyResult<()> {
    let x: i64 = view.call_method0("horizontalScrollBar")?.call_method0("value")?.extract()?;
    let y: i64 = view.call_method0("verticalScrollBar")?.call_method0("value")?.extract()?;
    view.call_method1("_set_pan_position", (x - delta.call_method0("x")?.extract::<i64>()?,
                                            y - delta.call_method0("y")?.extract::<i64>()?))?;
    Ok(())
}

#[pyfunction]
fn reader_center_on_fraction(view: &Object<'_>, point: &Object<'_>) -> PyResult<()> {
    let page = view.getattr("canvas")?.call_method0("active_page_rect")?;
    if !page.call_method0("isEmpty")?.is_truthy()? {
        batch_scroll(view, || {
            let (x, y) = point_pair(point)?;
            let rect = |name| -> PyResult<f64> { page.call_method0(name)?.extract() };
            view.call_method1("centerOn", (rect("left")? + x.clamp(0.0, 1.0) * rect("width")?,
                                          rect("top")? + y.clamp(0.0, 1.0) * rect("height")?))?;
            Ok(())
        })?;
    }
    Ok(())
}

#[pyfunction]
fn reader_ensure_visible(view: &Object<'_>, position: &Object<'_>, area: bool) -> PyResult<()> {
    let page = view.getattr("canvas")?.getattr("_active_page")?;
    let transform = view.getattr("_page_transforms")?.call_method1("get", (page,))?;
    if !transform.is_none() {
        if area {
            view.call_method1("ensureVisible", (transform.call_method1("mapRect", (position,))?, 40, 40))?;
        } else {
            view.call_method1("centerOn", (transform.call_method1("map", (position,))?,))?;
        }
    }
    Ok(())
}

#[pyfunction]
fn reader_page_layout(view: &Object<'_>, zoom: f64) -> PyResult<super::ReaderLayout> {
    let sizes = view.getattr("_page_sizes")?;
    let mut pages = Vec::with_capacity(sizes.len()?);
    for (page, size) in sizes.cast::<PyDict>()?.iter() {
        let (width, height) = size.extract()?;
        let rotation = view.call_method1("page_rotation", (&page,))?.extract()?;
        pages.push((page.extract()?, width, height, rotation));
    }
    super::ReaderLayout::new(pages, zoom)
}

#[pyfunction]
fn reader_displayed_page_size<'py>(view: &Object<'py>, document: &Object<'py>, page: &Object<'py>) -> PyResult<(Object<'py>, Object<'py>)> {
    let size = document.call_method1("page_size", (page,))?;
    let (w, h) = (size.get_item(0)?, size.get_item(1)?);
    let rotation: i32 = view.call_method1("page_rotation", (page,))?.extract()?;
    Ok(if rotation % 180 != 0 { (h, w) } else { (w, h) })
}

#[pyfunction]
fn reader_gpu_visible_region(view: &Object<'_>, page: &Object<'_>, padded: bool, guard: bool) -> PyResult<Option<super::RectValues>> {
    let rect = view.call_method0("_visible_scene_rect")?;
    let exposed = (rect.call_method0("x")?.extract()?, rect.call_method0("y")?.extract()?,
                   rect.call_method0("width")?.extract()?, rect.call_method0("height")?.extract()?);
    let scale = if padded || guard { view.call_method0("_vector_raster_scale")?.extract()? } else { 1.0 };
    let layout = view.getattr("_reader_layout")?;
    Ok(layout.cast::<super::ReaderLayout>()?.borrow().vector_region(page.extract()?, exposed, scale, padded, guard))
}

#[pyfunction]
fn reader_retained_page_transform<'py>(view: &Object<'py>, page: &Object<'py>, point: &Object<'py>) -> PyResult<Object<'py>> {
    let matrix = view.getattr("_page_transforms")?.get_item(page)?;
    let origin = view.call_method1("mapFromScene", (point.call1((0, 0))?,))?;
    view.call_method1("_native_page_transform", (matrix, origin))
}

#[pyfunction]
fn reader_viewport_raster_scale(view: &Object<'_>, zoom: &Object<'_>, maximum: f64) -> PyResult<f64> {
    let zoom = if zoom.is_none() { view.getattr("zoom")?.extract()? } else { zoom.extract()? };
    let ratio = view.call_method0("viewport")?.call_method0("devicePixelRatioF")?.extract()?;
    Ok(super::reader_vector_scale(zoom, ratio, maximum))
}

#[pyfunction]
fn reader_zoom_scene_timeout(view: &Object<'_>, forced: f64, automatic: f64) -> PyResult<f64> {
    Ok(if view.getattr("_render_mode")?.eq("gpu")? { forced } else { automatic })
}

#[pyfunction]
fn reader_apply_cache_settings(view: &Object<'_>) -> PyResult<()> {
    view.py().import("pdfeditor.render_memory")?.call_method0("invalidate_render_memory")?;
    let document = view.getattr("_document")?;
    if !document.is_none() {
        document.call_method1("trim_gpu_scene_memory", (view.getattr("_page_sizes")?,))?;
        view.call_method0("_trim_nearby_native_pages")?;
    }
    Ok(())
}
