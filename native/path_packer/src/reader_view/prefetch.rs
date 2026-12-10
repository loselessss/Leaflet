//! Pure Rust background page prefetcher for `ReaderPageView`.
use pyo3::exceptions::{PyOSError, PyRuntimeError, PyValueError};
use pyo3::prelude::*;
use pyo3::types::{PyDict, PyList, PyTuple};

use super::ffi;
use crate::reader_prefetch::{
    reader_prefetch_excess_workers, reader_prefetch_worker_room, ReaderPrefetchWindow,
};

type Object<'py> = Bound<'py, PyAny>;

const MIB: usize = 1024 * 1024;
pub(super) const PREFETCH_WORKER_RESERVE: usize = 128 * MIB;
const MAX_PREFETCH_RASTER_SCALE: f64 = 1.0;

fn timer_active(view: &Object<'_>, name: &str) -> PyResult<bool> {
    view.getattr(name)?.call_method0("isActive")?.is_truthy()
}

fn prefetch_enabled_py(py: Python<'_>) -> PyResult<bool> {
    let val: String = py
        .import("os")?
        .getattr("environ")?
        .call_method1("get", ("LEAFLET_SCENE_PREFETCH", "1"))?
        .extract()?;
    Ok(!matches!(val.to_ascii_lowercase().as_str(), "0" | "false" | "off" | "no"))
}

fn worker_bytes(view: &Object<'_>) -> PyResult<usize> {
    let jobs = view.getattr("_prefetch_jobs")?;
    let mut sum = 0usize;
    for job in jobs.call_method0("values")?.try_iter()? {
        let res = job?.call_method1("get", ("reservation", PREFETCH_WORKER_RESERVE))?;
        sum = sum.saturating_add(res.extract::<usize>()?);
    }
    Ok(sum)
}

fn worker_room(view: &Object<'_>) -> PyResult<bool> {
    let py = view.py();
    let memory = py.import("pdfeditor.render_memory")?.call_method0("render_memory")?;
    let prefetch_pages: usize = memory.getattr("prefetch_pages")?.extract()?;
    if prefetch_pages == 0 {
        return Ok(false);
    }
    let scene_bytes: usize = memory.getattr("scene_bytes")?.extract()?;
    let limit: Option<usize> = py
        .import("pdfeditor.settings")?
        .call_method0("render_worker_limit")?
        .extract()?;
    let jobs = view.getattr("_prefetch_jobs")?;
    let mut reservations = Vec::new();
    for job in jobs.call_method0("values")?.try_iter()? {
        reservations.push(
            job?.call_method1("get", ("reservation", PREFETCH_WORKER_RESERVE))?
                .extract::<usize>()?,
        );
    }
    Ok(reader_prefetch_worker_room(reservations, scene_bytes, limit))
}

fn cancel_worker(view: &Object<'_>, page: &Object<'_>) -> PyResult<()> {
    let py = view.py();
    let jobs = view.getattr("_prefetch_jobs")?;
    let job = jobs.call_method1("pop", (page, py.None()))?;
    if !job.is_none() {
        let metrics = view.getattr("_prefetch_metrics")?;
        let cancelled: usize = metrics.get_item("cancelled_jobs")?.extract()?;
        metrics.set_item("cancelled_jobs", cancelled + 1)?;
        let key = PyTuple::new(
            py,
            [
                job.get_item("generation")?,
                job.get_item("page")?,
                job.get_item("scale")?,
            ],
        )?;
        view.getattr("_prefetch_attempted")?.call_method1("discard", (key,))?;
        view.call_method1("_dispose_vector_refine_job", (job.get_item("process")?, &job))?;
    }
    Ok(())
}

fn stop_workers(view: &Object<'_>) -> PyResult<()> {
    let pages: Vec<Object<'_>> = view
        .getattr("_prefetch_jobs")?
        .try_iter()?
        .collect::<PyResult<Vec<_>>>()?;
    for page in pages {
        cancel_worker(view, &page)?;
    }
    Ok(())
}

fn nearby_window<'py>(view: &Object<'py>) -> PyResult<Object<'py>> {
    let py = view.py();
    let document = view.getattr("_document")?;
    let page_sizes = view.getattr("_page_sizes")?;
    if document.is_none() || !page_sizes.is_truthy()? {
        return Ok(py.None().into_bound(py));
    }
    let rm = py.import("pdfeditor.render_memory")?;
    let memory = rm.call_method0("render_memory")?;
    let visible_tuple = PyTuple::new(py, page_sizes.try_iter()?.collect::<PyResult<Vec<_>>>()?)?;
    let page_count: usize = document.getattr("page_count")?.extract()?;
    let direction: i64 = view.getattr("_prefetch_direction")?.extract()?;
    let forward = direction > 0;
    let memory_pages: usize = memory.getattr("prefetch_pages")?.extract()?;
    let scene_bytes: usize = memory.getattr("scene_bytes")?.extract()?;
    let doc_budget: usize = document.call_method0("gpu_scene_memory_budget")?.extract()?;
    let cached_bytes: usize = document.getattr("_gpu_vector_cache_bytes")?.extract()?;
    let cached_pages: usize = document.getattr("_gpu_vector_cache")?.len()?;
    let key = (
        visible_tuple.clone(),
        page_count,
        forward,
        memory_pages,
        scene_bytes,
        doc_budget,
        cached_bytes,
        cached_pages,
    )
        .into_pyobject(py)?;
    if !key.eq(view.getattr("_prefetch_window_key")?)? {
        let visible: Vec<usize> = visible_tuple.extract()?;
        let window = Py::new(
            py,
            ReaderPrefetchWindow::new(
                visible,
                page_count,
                forward,
                memory_pages,
                scene_bytes,
                doc_budget,
                cached_bytes,
                cached_pages,
            ),
        )?;
        view.setattr("_prefetch_window", window)?;
        view.setattr("_prefetch_window_key", key)?;
        view.setattr("_prefetch_candidates", py.None())?;
    }
    view.getattr("_prefetch_window")
}

fn nearby_pages<'py>(view: &Object<'py>) -> PyResult<Object<'py>> {
    let py = view.py();
    let window = nearby_window(view)?;
    if window.is_none() {
        return Ok(PyList::empty(py).into_any());
    }
    let candidates = view.getattr("_prefetch_candidates")?;
    if candidates.is_none() {
        let pages = window.call_method0("pages")?;
        view.setattr("_prefetch_candidates", &pages)?;
        return Ok(pages);
    }
    Ok(candidates)
}

fn trim_workers(view: &Object<'_>) -> PyResult<()> {
    let py = view.py();
    let rm = py.import("pdfeditor.render_memory")?;
    let proc_mem_fn = rm.getattr("process_memory_bytes")?;
    let render_mem_fn = rm.getattr("render_memory")?;
    let nearby = nearby_window(view)?;
    let document = view.getattr("_document")?;
    let enabled = !document.is_none() && prefetch_enabled_py(py)? && view.call_method0("isVisible")?.is_truthy()?;
    let generation = if document.is_none() {
        py.None().into_bound(py)
    } else {
        document.getattr("render_generation")?
    };
    let jobs = view.getattr("_prefetch_jobs")?;
    let items: Vec<(Object<'_>, Object<'_>)> = jobs
        .call_method0("items")?
        .try_iter()?
        .map(|entry| {
            let entry = entry?;
            Ok((entry.get_item(0)?, entry.get_item(1)?))
        })
        .collect::<PyResult<Vec<_>>>()?;
    let mut reservations: Vec<(usize, usize)> = Vec::new();
    for (page, job) in items {
        let same_doc = !document.is_none() && job.get_item("document")?.is(&document);
        let same_gen = !generation.is_none() && job.get_item("generation")?.eq(&generation)?;
        let in_window = !nearby.is_none() && nearby.contains(&page)?;
        if nearby.is_none() || !enabled || !same_doc || !same_gen || !in_window {
            cancel_worker(view, &page)?;
            continue;
        }
        let current_res: usize = job.get_item("reservation")?.extract()?;
        let proc_bytes: usize = proc_mem_fn.call1((job.get_item("process")?,))?.extract()?;
        let updated = current_res.max(proc_bytes.saturating_add(32 * MIB));
        job.set_item("reservation", updated)?;
        reservations.push((page.extract::<usize>()?, updated));
    }
    if !reservations.is_empty() {
        let budget: usize = render_mem_fn.call0()?.getattr("scene_bytes")?.extract()?;
        for page in reader_prefetch_excess_workers(reservations, budget) {
            let page_obj = page.into_pyobject(py)?.into_any();
            cancel_worker(view, &page_obj)?;
        }
    }
    Ok(())
}

fn trim_nearby_native_pages(view: &Object<'_>) -> PyResult<()> {
    let py = view.py();
    let upload_cost_fn = py.import("pdfeditor.core")?.getattr("_gpu_scene_upload_cost")?;
    let rm = py.import("pdfeditor.render_memory")?;
    let document = view.getattr("_document")?;
    let surface = view.getattr("_d2d_surface")?;
    let video = ffi::video_memory(&surface)?;
    let ram_budget = document.call_method0("gpu_scene_memory_budget")?;
    let budget: usize = rm.call_method1("vector_gpu_budget", (ram_budget, video))?.extract()?;
    view.setattr("_native_retention_budget", budget)?;
    let page_sizes = view.getattr("_page_sizes")?;
    let overview_page = view.getattr("_gpu_overview_page")?;
    if !overview_page.is_none() && !page_sizes.contains(&overview_page)? {
        view.call_method0("_release_gpu_overview")?;
    }
    let mut used = 0usize;
    let standby = view.getattr("_standby_gpu_scene")?;
    if !standby.is_none() {
        let page = standby.get_item(0)?;
        let cached = standby.get_item(1)?;
        let cost: usize = upload_cost_fn.call1((cached.get_item(0)?,))?.extract()?;
        if !page_sizes.contains(&page)? || cost > budget {
            let kwargs = PyDict::new(py);
            kwargs.set_item("archive", true)?;
            view.call_method("_release_standby_gpu_scene", (), Some(&kwargs))?;
        } else {
            used = cost;
        }
    }
    let vector_paths = view.getattr("_d2d_vector_paths")?;
    let pages: Vec<Object<'_>> = vector_paths
        .try_iter()?
        .collect::<PyResult<Vec<_>>>()?;
    let doc_gen = view.getattr("_document_generation")?;
    let cur_gen = document.getattr("render_generation")?;
    let same_gen = doc_gen.eq(&cur_gen)?;
    let viewport_pages = view.getattr("_vector_viewport_pages")?;
    for page in pages.into_iter().rev() {
        if page_sizes.contains(&page)? {
            continue;
        }
        let cached = vector_paths.get_item(&page)?;
        let scene_obj = cached.get_item(0)?;
        let cost: usize = upload_cost_fn.call1((&scene_obj,))?.extract()?;
        let mut current = if same_gen {
            viewport_pages.call_method1("get", (&page,))?
        } else {
            py.None().into_bound(py)
        };
        let raster_scale = scene_obj.getattr("raster_scale")?;
        if !current.is(&scene_obj) {
            let kwargs = PyDict::new(py);
            kwargs.set_item("memory_only", true)?;
            kwargs.set_item("restore_compressed", false)?;
            current = document.call_method(
                "cached_gpu_vector_page",
                (&page, &raster_scale),
                Some(&kwargs),
            )?;
        }
        if document
            .call_method1("has_packed_gpu_scene", (&page, &raster_scale))?
            .is_truthy()?
        {
            current = py.None().into_bound(py);
        }
        if !current.is(&scene_obj) || used.saturating_add(cost) > budget {
            view.call_method1("_discard_native_vector_page", (&page,))?;
        } else {
            used = used.saturating_add(cost);
        }
    }
    let vp_items: Vec<(Object<'_>, Object<'_>)> = viewport_pages
        .call_method0("items")?
        .try_iter()?
        .map(|entry| {
            let entry = entry?;
            Ok((entry.get_item(0)?, entry.get_item(1)?))
        })
        .collect::<PyResult<Vec<_>>>()?;
    for (page, scene) in vp_items {
        if !page_sizes.contains(&page)? && !vector_paths.contains(&page)? {
            document.call_method1("stash_gpu_viewport_scene", (&page, scene))?;
            viewport_pages.del_item(&page)?;
        }
    }
    Ok(())
}

fn schedule_page_prefetch(view: &Object<'_>, delay: i32) -> PyResult<()> {
    let py = view.py();
    view.getattr("_prefetch_timer")?.call_method0("stop")?;
    if prefetch_enabled_py(py)?
        && !view.getattr("_document")?.is_none()
        && view.getattr("_d2d_requested")?.is_truthy()?
        && view.call_method0("isVisible")?.is_truthy()?
    {
        view.getattr("_prefetch_timer")?.call_method1("start", (delay,))?;
    }
    Ok(())
}

#[pyfunction]
fn reader_init_prefetch_state(view: &Object<'_>) -> PyResult<()> {
    let py = view.py();
    view.setattr("_prefetch_direction", 1)?;
    view.setattr("_prefetch_anchor", py.None())?;
    view.setattr("_prefetch_ready", PyDict::new(py))?;
    view.setattr("_prefetch_failures", PyDict::new(py))?;
    view.setattr("_prefetch_jobs", PyDict::new(py))?;
    view.setattr("_prefetch_window_key", py.None())?;
    view.setattr("_prefetch_window", py.None())?;
    view.setattr("_prefetch_candidates", PyList::empty(py))?;
    view.setattr("_page_switch_started", py.None())?;
    let metrics = PyDict::new(py);
    metrics.set_item("scene_prepare_ms", 0.0)?;
    metrics.set_item("prefetch_hit", 0usize)?;
    metrics.set_item("page_switch_to_first_frame_ms", 0.0)?;
    metrics.set_item("cancelled_jobs", 0usize)?;
    view.setattr("_prefetch_metrics", metrics)?;
    Ok(())
}

#[pyfunction]
fn reader_prefetch_diagnostic<'py>(view: &Object<'py>) -> PyResult<Bound<'py, PyDict>> {
    let py = view.py();
    let doc = view.getattr("_document")?;
    let out = view.getattr("_prefetch_metrics")?.cast::<PyDict>()?.copy()?;
    let cache_bytes = if doc.is_none() {
        0_u64.into_pyobject(py)?.into_any()
    } else {
        doc.getattr("_gpu_vector_cache_bytes")?
    };
    let packed = doc.getattr_opt("_gpu_packed_cache")?;
    let packed = packed.filter(|p| !p.is_none());
    let (packed_pages, packed_bytes, packed_hits) = match packed {
        Some(p) => (
            p.getattr("entries")?.len()?,
            p.getattr("bytes")?.extract::<usize>()?,
            p.getattr("hits")?.extract::<usize>()?,
        ),
        None => (0, 0, 0),
    };
    out.set_item("cache_bytes", cache_bytes)?;
    out.set_item("packed_pages", packed_pages)?;
    out.set_item("packed_bytes", packed_bytes)?;
    out.set_item("packed_hits", packed_hits)?;
    out.set_item("active_workers", view.getattr("_prefetch_jobs")?.len()?)?;
    out.set_item("worker_reserved_bytes", worker_bytes(view)?)?;
    Ok(out)
}

#[pyfunction]
fn reader_prefetch_worker_bytes(view: &Object<'_>) -> PyResult<usize> {
    worker_bytes(view)
}

#[pyfunction]
fn reader_prefetch_has_worker_room(view: &Object<'_>) -> PyResult<bool> {
    worker_room(view)
}

#[pyfunction]
fn reader_stop_prefetch_workers(view: &Object<'_>) -> PyResult<()> {
    stop_workers(view)
}

#[pyfunction]
fn reader_cancel_prefetch_worker(view: &Object<'_>, page: &Object<'_>) -> PyResult<()> {
    cancel_worker(view, page)
}

#[pyfunction]
fn reader_trim_prefetch_workers(view: &Object<'_>) -> PyResult<()> {
    trim_workers(view)
}

#[pyfunction]
fn reader_prefetch_enabled(py: Python<'_>) -> PyResult<bool> {
    prefetch_enabled_py(py)
}

#[pyfunction]
fn reader_begin_page_switch(
    view: &Object<'_>,
    document: &Object<'_>,
    active_page: &Object<'_>,
) -> PyResult<()> {
    let py = view.py();
    let changed = !document.is(&view.getattr("_document")?);
    if changed {
        view.setattr("_prefetch_direction", 1)?;
        view.getattr("_prefetch_ready")?.call_method0("clear")?;
        view.getattr("_prefetch_failures")?.call_method0("clear")?;
    } else {
        let anchor = view.getattr("_prefetch_anchor")?;
        if !anchor.is_none() && active_page.ne(&anchor)? {
            let dir = if active_page.gt(&anchor)? { 1 } else { -1 };
            view.setattr("_prefetch_direction", dir)?;
        }
    }
    view.setattr("_prefetch_anchor", active_page)?;
    let now = py.import("time")?.getattr("perf_counter")?.call0()?;
    view.setattr("_page_switch_started", now)?;
    Ok(())
}

#[pyfunction]
fn reader_record_first_page_frame(view: &Object<'_>) -> PyResult<()> {
    let py = view.py();
    let started = view.getattr("_page_switch_started")?;
    if !started.is_none() {
        let now: f64 = py.import("time")?.getattr("perf_counter")?.call0()?.extract()?;
        let started_val: f64 = started.extract()?;
        let metrics = view.getattr("_prefetch_metrics")?;
        metrics.set_item("page_switch_to_first_frame_ms", (now - started_val) * 1000.0)?;
        view.setattr("_page_switch_started", py.None())?;
    }
    Ok(())
}

#[pyfunction]
fn reader_trim_nearby_native_pages(view: &Object<'_>) -> PyResult<()> {
    trim_nearby_native_pages(view)
}

#[pyfunction]
fn reader_nearby_prefetch_window<'py>(view: &Object<'py>) -> PyResult<Object<'py>> {
    nearby_window(view)
}

#[pyfunction]
fn reader_nearby_prefetch_pages<'py>(view: &Object<'py>) -> PyResult<Object<'py>> {
    nearby_pages(view)
}

#[pyfunction]
#[pyo3(signature = (view, delay=180))]
fn reader_schedule_page_prefetch(view: &Object<'_>, delay: i32) -> PyResult<()> {
    schedule_page_prefetch(view, delay)
}

#[pyfunction]
fn reader_pause_page_prefetch(view: &Object<'_>) -> PyResult<()> {
    schedule_page_prefetch(view, 180)
}

#[pyfunction]
fn reader_prefetch_next_page(view: &Object<'_>) -> PyResult<()> {
    let py = view.py();
    let document = view.getattr("_document")?;
    if !prefetch_enabled_py(py)?
        || document.is_none()
        || !view.call_method0("isVisible")?.is_truthy()?
        || !view.getattr("_d2d_requested")?.is_truthy()?
    {
        return Ok(());
    }
    if timer_active(view, "_gpu_pan_idle_timer")? || timer_active(view, "_zoom_animation_timer")? {
        return schedule_page_prefetch(view, 180);
    }
    trim_workers(view)?;
    let pending_refine = view.getattr("_vector_refine_pages")?.is_truthy()?
        && view.getattr("_vector_refine_process")?.is_none();
    let initial_pending = view
        .getattr_opt("_gpu_initial_frame_pending")?
        .map(|v| v.is_truthy())
        .transpose()?
        .unwrap_or(false);
    if pending_refine || initial_pending {
        return schedule_page_prefetch(view, 180);
    }
    let page_sizes = view.getattr("_page_sizes")?;
    document.call_method1("reserve_gpu_scene_memory", (32 * MIB, &page_sizes))?;
    document.call_method1("trim_gpu_scene_memory", (&page_sizes,))?;
    trim_nearby_native_pages(view)?;
    let budget: i64 = document.call_method0("gpu_scene_memory_budget")?.extract()?;
    let used_bytes: i64 = document.getattr("_gpu_vector_cache_bytes")?.extract()?;
    if budget - used_bytes < (32 * MIB) as i64 {
        return Ok(());
    }
    let scale = view.call_method0("_vector_raster_scale")?.extract::<f64>()?.min(MAX_PREFETCH_RASTER_SCALE);
    let generation = document.getattr("render_generation")?;
    let nearby = nearby_window(view)?;
    if nearby.is_none() {
        return Ok(());
    }

    let ready_dict = PyDict::new(py);
    for (page, value) in view.getattr("_prefetch_ready")?.cast::<PyDict>()?.iter() {
        if nearby.contains(&page)? && value.get_item(0)?.eq(&generation)? {
            ready_dict.set_item(page, value)?;
        }
    }
    view.setattr("_prefetch_ready", ready_dict)?;

    let failures_dict = PyDict::new(py);
    for (page, value) in view.getattr("_prefetch_failures")?.cast::<PyDict>()?.iter() {
        if nearby.contains(&page)?
            && value.get_item(0)?.eq(&generation)?
            && value.get_item(1)?.eq(scale)?
        {
            failures_dict.set_item(page, value)?;
        }
    }
    view.setattr("_prefetch_failures", &failures_dict)?;

    let attempted_old = view.getattr("_prefetch_attempted")?;
    let attempted_new = pyo3::types::PySet::empty(py)?;
    for key in attempted_old.try_iter()? {
        let key = key?;
        if key.get_item(0)?.eq(&generation)?
            && nearby.contains(&key.get_item(1)?)?
            && key.get_item(2)?.eq(scale)?
        {
            attempted_new.add(key)?;
        }
    }
    view.setattr("_prefetch_attempted", &attempted_new)?;

    let upload_cost_fn = py.import("pdfeditor.core")?.getattr("_gpu_scene_upload_cost")?;
    let vector_paths = view.getattr("_d2d_vector_paths")?;
    let jobs = view.getattr("_prefetch_jobs")?;
    let candidates = nearby_pages(view)?;
    for page in candidates.try_iter()? {
        let page = page?;
        let key = (&generation, &page, scale).into_pyobject(py)?;
        if document.call_method1("has_packed_gpu_scene", (&page, scale))?.is_truthy()? {
            continue;
        }
        let kwargs = PyDict::new(py);
        kwargs.set_item("memory_only", true)?;
        kwargs.set_item("restore_compressed", false)?;
        let prepared = document.call_method("cached_gpu_vector_page", (&page, scale), Some(&kwargs))?;
        if !prepared.is_none() {
            let mut resident = 0usize;
            for entry in vector_paths.call_method0("items")?.try_iter()? {
                let entry = entry?;
                let p = entry.get_item(0)?;
                if !page_sizes.contains(&p)? {
                    let c: usize = upload_cost_fn.call1((entry.get_item(1)?.get_item(0)?,))?.extract()?;
                    resident = resident.saturating_add(c);
                }
            }
            let retention_budget: usize = view.getattr("_native_retention_budget")?.extract()?;
            let prepared_cost: usize = upload_cost_fn.call1((&prepared,))?.extract()?;
            if view.getattr("_vector_refine_process")?.is_none()
                && !view.getattr("_d2d_surface")?.is_none()
                && prepared.getattr("compiled_packet")?.is_truthy()?
                && resident.saturating_add(prepared_cost) <= retention_budget
                && !vector_paths.contains(&page)?
            {
                match view.call_method1("_native_vector_draws", (&page, &prepared)) {
                    Ok(_) => {
                        trim_nearby_native_pages(view)?;
                        schedule_page_prefetch(view, 180)?;
                        return Ok(());
                    }
                    Err(err)
                        if err.is_instance_of::<PyOSError>(py)
                            || err.is_instance_of::<PyRuntimeError>(py)
                            || err.is_instance_of::<PyValueError>(py) =>
                    {
                        view.call_method1("_discard_native_vector_page", (&page,))?;
                    }
                    Err(err) => return Err(err),
                }
            }
            continue;
        }
        if jobs.contains(&page)? || attempted_new.contains(&key)? || failures_dict.contains(&page)? {
            continue;
        }
        if !worker_room(view)? {
            return Ok(());
        }
        attempted_new.add(key)?;
        let kwargs = PyDict::new(py);
        kwargs.set_item("speculative", true)?;
        kwargs.set_item("scale", scale)?;
        view.call_method("_start_vector_refine_worker", (&page,), Some(&kwargs))?;
        return Ok(());
    }
    Ok(())
}

pub(super) fn register(module: &Bound<'_, PyModule>) -> PyResult<()> {
    module.add("PREFETCH_WORKER_RESERVE", PREFETCH_WORKER_RESERVE)?;
    module.add_function(wrap_pyfunction!(reader_init_prefetch_state, module)?)?;
    module.add_function(wrap_pyfunction!(reader_prefetch_diagnostic, module)?)?;
    module.add_function(wrap_pyfunction!(reader_prefetch_worker_bytes, module)?)?;
    module.add_function(wrap_pyfunction!(reader_prefetch_has_worker_room, module)?)?;
    module.add_function(wrap_pyfunction!(reader_stop_prefetch_workers, module)?)?;
    module.add_function(wrap_pyfunction!(reader_cancel_prefetch_worker, module)?)?;
    module.add_function(wrap_pyfunction!(reader_trim_prefetch_workers, module)?)?;
    module.add_function(wrap_pyfunction!(reader_prefetch_enabled, module)?)?;
    module.add_function(wrap_pyfunction!(reader_begin_page_switch, module)?)?;
    module.add_function(wrap_pyfunction!(reader_record_first_page_frame, module)?)?;
    module.add_function(wrap_pyfunction!(reader_trim_nearby_native_pages, module)?)?;
    module.add_function(wrap_pyfunction!(reader_nearby_prefetch_window, module)?)?;
    module.add_function(wrap_pyfunction!(reader_nearby_prefetch_pages, module)?)?;
    module.add_function(wrap_pyfunction!(reader_schedule_page_prefetch, module)?)?;
    module.add_function(wrap_pyfunction!(reader_pause_page_prefetch, module)?)?;
    module.add_function(wrap_pyfunction!(reader_prefetch_next_page, module)?)?;
    Ok(())
}
