use pyo3::prelude::*;
use pyo3::types::{PyDict, PyList};

type Object<'py> = Bound<'py, PyAny>;

fn clear_attributes(view: &Object<'_>, attributes: &[&str]) -> PyResult<()> {
    for &name in attributes {
        view.getattr(name)?.call_method0("clear")?;
    }
    Ok(())
}

fn close_bitmaps(cache: &Object<'_>) -> PyResult<()> {
    let bitmaps = cache.call_method0("values")?.try_iter()?.collect::<PyResult<Vec<_>>>()?;
    for bitmap in bitmaps {
        bitmap.get_item(1)?.call_method0("close")?;
    }
    cache.call_method0("clear")?;
    Ok(())
}

fn trim_bitmaps(cache: &Object<'_>, pages: &Bound<'_, PyList>) -> PyResult<()> {
    let keys = cache.try_iter()?.collect::<PyResult<Vec<_>>>()?;
    for page in keys {
        if !pages.contains(&page)? {
            cache.call_method1("pop", (page,))?.get_item(1)?.call_method0("close")?;
        }
    }
    Ok(())
}

fn reset_stale_document<'py>(view: &Object<'py>, previous: &Object<'py>, document: &Object<'py>,
                             path: &Object<'py>) -> PyResult<()> {
    view.call_method0("_discard_initial_previews")?;
    view.getattr("_raster_worker")?.call_method0("reset")?;
    clear_attributes(view, &["_raster_previews", "_suspended_rasterized_pages", "_gpu_presented_pages"])?;
    view.setattr("_night_display", view.py().None())?;
    view.call_method0("_release_night_masks")?;
    clear_attributes(view, &["_vector_refine_attempted", "_prefetch_attempted"])?;
    let same_path = if previous.is_none() {
        false
    } else {
        let normalized = |doc: &Object<'py>| -> PyResult<_> {
            let absolute = path.call_method1("abspath", (doc.getattr("path")?,))?;
            path.call_method1("normcase", (absolute,))
        };
        normalized(previous)?.eq(normalized(document)?)?
    };
    if !same_path {
        clear_attributes(view, &["_rotations"])?;
    }
    clear_attributes(view, &["_previews"])?;
    close_bitmaps(&view.getattr("_d2d_previews")?)?;
    clear_attributes(view, &["_vector_pages", "_vector_viewport_pages"])?;
    view.call_method0("_clear_native_vector_scenes")?;
    view.call_method0("_clear_tiles")?;
    Ok(())
}

fn promote_prefetch(view: &Object<'_>, document: &Object<'_>, pages: &Bound<'_, PyList>) -> PyResult<()> {
    let same_generation = document.is(&view.getattr("_document")?)
        && view.getattr_opt("_document_generation")?.map(|g| g.eq(document.getattr("render_generation")?)).transpose()?.unwrap_or(false);
    let active = view.getattr("_vector_refine_job")?;
    if same_generation && active.is_truthy()? && !pages.contains(active.get_item("page")?)?
        && active.get_item("document")?.is(document)
        && active.get_item("generation")?.eq(document.getattr("render_generation")?)?
        && !view.getattr("_vector_refine_process")?.is_none()
    {
        // Park in-flight work in the existing budgeted queue. A return to the
        // page promotes the same process, including any pending GPU upload.
        let jobs = view.getattr("_prefetch_jobs")?;
        let page = active.get_item("page")?;
        if !jobs.contains(&page)? && view.call_method0("_prefetch_worker_room")?.is_truthy()? {
            active.set_item("process", view.getattr("_vector_refine_process")?)?;
            active.set_item("reservation", super::prefetch::PREFETCH_WORKER_RESERVE)?;
            jobs.set_item(page, &active)?;
            view.setattr("_vector_refine_process", view.py().None())?;
            view.setattr("_vector_refine_job", view.py().None())?;
        }
    }
    if view.getattr("_vector_refine_process")?.is_none() {
        let jobs = view.getattr("_prefetch_jobs")?;
        for page in pages.iter() {
            let pending = jobs.call_method1("get", (&page,))?;
            if pending.is_truthy()? && pending.get_item("document")?.is(document)
                && pending.get_item("generation")?.eq(document.getattr("render_generation")?)?
            {
                jobs.call_method1("pop", (page,))?;
                view.setattr("_vector_refine_process", pending.get_item("process")?)?;
                view.setattr("_vector_refine_job", pending)?;
                break;
            }
        }
    }
    let job = view.getattr("_vector_refine_job")?;
    let promote = job.is_truthy()? && job.call_method1("get", ("document",))?.is(document)
        && job.call_method1("get", ("generation",))?.eq(document.getattr("render_generation")?)?
        && pages.contains(job.call_method1("get", ("page",))?)?;
    let kwargs = PyDict::new(view.py());
    kwargs.set_item("keep_vector_refine_worker", promote || same_generation)?;
    view.call_method("stop_rendering", (), Some(&kwargs))?;
    if promote {
        job.set_item("speculative", false)?;
        if let Some(prioritize) = view.getattr("_vector_refine_process")?.getattr_opt("promote")? {
            if prioritize.is_callable() {
                prioritize.call0()?;
            }
        }
    }
    Ok(())
}

#[pyfunction]
fn reader_render_document(view: &Object<'_>, document: &Object<'_>, pages: &Object<'_>,
                          active_page: &Object<'_>, path: &Object<'_>) -> PyResult<()> {
    let pages = PyList::new(view.py(), pages.try_iter()?.collect::<PyResult<Vec<_>>>()?)?;
    let previous = view.getattr("_document")?;
    let changed = !document.is(&previous);
    let canvas = view.getattr("canvas")?;
    if changed || !active_page.eq(canvas.getattr("_active_page")?)? {
        if view.getattr("_d2d_requested")?.is_truthy()? {
            view.setattr("_gpu_preparation_page", active_page)?;
        } else {
            view.setattr("_gpu_preparation_page", view.py().None())?;
        }
    }
    promote_prefetch(view, document, &pages)?;
    view.call_method1("_begin_page_switch", (document, active_page))?;
    view.setattr("_gpu_initial_frame_pending", view.getattr("_d2d_requested")?.is_truthy()?)?;
    clear_attributes(view, &["_rasterized_pages", "_tile_backends"])?;
    let generation = document.getattr("render_generation")?;
    let previous_generation = view.getattr_opt("_document_generation")?;
    if changed || previous_generation.as_ref().map(|value| value.ne(&generation)).transpose()?.unwrap_or(true) {
        reset_stale_document(view, &previous, document, path)?;
    }
    view.setattr("_document", document)?;
    view.setattr("_document_generation", generation)?;

    let previews = PyDict::new(view.py());
    for (page, bitmap) in view.getattr("_previews")?.cast::<PyDict>()?.iter() {
        if pages.contains(&page)? {
            previews.set_item(page, bitmap)?;
        }
    }
    view.setattr("_previews", previews)?;
    trim_bitmaps(&view.getattr("_night_gpu_masks")?, &pages)?;
    trim_bitmaps(&view.getattr("_d2d_previews")?, &pages)?;
    let sizes = PyDict::new(view.py());
    for page in pages.iter() {
        sizes.set_item(&page, document.call_method1("page_size", (&page,))?)?;
    }
    view.setattr("_page_sizes", sizes)?;
    view.call_method1("_discard_initial_previews", (&pages,))?;
    view.call_method0("_trim_nearby_native_pages")?;
    for page in pages.iter() {
        let method = if view.getattr("_d2d_requested")?.is_truthy()?
            && view.getattr("_d2d_hardware_requested")?.is_truthy()?
        {
            "_schedule_initial_preview"
        } else {
            "_page_preview"
        };
        view.call_method1(method, (page,))?;
    }
    // Read the document-owned cache on each refresh, including edits on the same page.
    let scenes = PyDict::new(view.py());
    if view.getattr("_d2d_requested")?.is_truthy()? {
        for page in pages.iter() {
            scenes.set_item(&page, view.call_method1("_gpu_vector_page", (document, &page))?)?;
        }
    }
    view.setattr("_vector_pages", scenes)?;
    canvas.setattr("_active_page", active_page)?;
    for method in ["_layout_pages", "_schedule_refine", "_schedule_vector_refine",
                   "_notify_render_device", "_schedule_page_prefetch"] {
        view.call_method0(method)?;
    }
    Ok(())
}

#[pyfunction]
fn reader_stop_rendering(view: &Object<'_>, keep_zoom_animation: bool,
                         keep_vector_refine_worker: bool, keep_sharp_refine: bool) -> PyResult<()> {
    if !keep_sharp_refine {
        view.call_method0("_cancel_sharp_refine")?;
    }
    view.getattr("_gpu_pan_idle_timer")?.call_method0("stop")?;
    view.setattr("_page_switch_started", view.py().None())?;
    view.getattr("_prefetch_timer")?.call_method0("stop")?;
    view.setattr("_gpu_initial_frame_pending", false)?;
    for name in ["_refine_timer", "_tile_timer", "_vector_refine_timer"] {
        view.getattr(name)?.call_method0("stop")?;
    }
    if !keep_vector_refine_worker {
        view.call_method0("_stop_vector_refine_worker")?;
    }
    if !keep_zoom_animation {
        view.getattr("_zoom_animation_timer")?.call_method0("stop")?;
    }
    clear_attributes(view, &["_pending", "_vector_refine_pages"])?;
    view.getattr("_render_preparation_timer")?.call_method0("start")?;
    Ok(())
}

#[pyfunction]
fn reader_clear_document(view: &Object<'_>, rectf: &Object<'_>, layout: &Object<'_>) -> PyResult<()> {
    view.call_method0("stop_rendering")?;
    view.call_method0("_discard_initial_previews")?;
    view.getattr("_raster_worker")?.call_method0("reset")?;
    clear_attributes(view, &["_raster_previews"])?;
    view.setattr("_night_display", view.py().None())?;
    view.call_method0("_release_night_masks")?;
    clear_attributes(view, &["_prefetch_ready", "_prefetch_failures"])?;
    view.setattr("_document", view.py().None())?;
    view.setattr("_gpu_preparation_page", view.py().None())?;
    clear_attributes(view, &["_tile_backends", "_suspended_rasterized_pages", "_gpu_presented_pages", "_previews"])?;
    close_bitmaps(&view.getattr("_d2d_previews")?)?;
    view.call_method0("_clear_native_vector_scenes")?;
    clear_attributes(view, &["_page_sizes", "_page_transforms"])?;
    view.setattr("_reader_layout", layout.call1((PyList::empty(view.py()), view.getattr("zoom")?))?)?;
    clear_attributes(view, &["_rotations", "_vector_pages", "_vector_viewport_pages"])?;
    view.call_method0("_clear_tiles")?;
    view.getattr("canvas")?.call_method0("clear")?;
    view.call_method1("setSceneRect", (rectf.call0()?,))?;
    view.getattr("viewport_changed")?.call_method0("emit")?;
    Ok(())
}

pub(super) fn register(module: &Bound<'_, PyModule>) -> PyResult<()> {
    module.add_function(wrap_pyfunction!(reader_render_document, module)?)?;
    module.add_function(wrap_pyfunction!(reader_stop_rendering, module)?)?;
    module.add_function(wrap_pyfunction!(reader_clear_document, module)?)?;
    Ok(())
}
