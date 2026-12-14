use pyo3::prelude::*;
use pyo3::types::{PyBytes, PyDict, PyList, PyTuple};

use super::ffi;

type Object<'py> = Bound<'py, PyAny>;

#[pyfunction]
fn reader_cpu_tiles_needed(view: &Object<'_>, page: &Object<'_>, scene: &Object<'_>,
                           pending_reasons: &Object<'_>) -> PyResult<bool> {
    if !view.getattr("_d2d_requested")?.is_truthy()? || scene.is_none() {
        return Ok(true);
    }
    if scene.getattr("supported")?.is_truthy()? {
        return Ok(false);
    }
    if !pending_reasons.contains(scene.getattr("reason")?)? {
        return Ok(true);
    }
    let first_frame = view.getattr_opt("_gpu_initial_frame_pending")?
        .as_ref().map(|flag| flag.is_truthy()).transpose()?.unwrap_or(false);
    if first_frame || view.getattr("_vector_refine_pages")?.contains(page)?
        || view.getattr("_zoom_animation_timer")?.call_method0("isActive")?.is_truthy()?
    {
        return Ok(false);
    }
    let job = view.getattr("_vector_refine_job")?;
    let document = view.getattr("_document")?;
    Ok(!(job.is_truthy()? && !job.call_method1("get", ("speculative",))?.is_truthy()?
         && job.get_item("page")?.eq(page)? && job.get_item("document")?.is(&document)
         && job.get_item("generation")?.eq(document.getattr("render_generation")?)?))
}

#[pyfunction]
fn reader_plan_tiles(view: &Object<'_>) -> PyResult<()> {
    let pending = view.getattr("_pending")?;
    let wanted = view.getattr("_wanted")?;
    pending.call_method0("clear")?;
    wanted.call_method0("clear")?;
    if view.getattr("_document")?.is_none() || !view.call_method0("isVisible")?.is_truthy()? {
        return Ok(());
    }
    let exposed = view.call_method0("_visible_scene_rect")?;
    let mut pages = Vec::new();
    for page in view.call_method1("_visible_pages", (&exposed,))?.try_iter()? {
        let page = page?;
        let scene = view.call_method1("_display_vector_scene", (&page,))?;
        if view.call_method1("_cpu_tiles_needed", (&page, scene))?.is_truthy()? {
            pages.push(page);
        }
    }
    let rect = (exposed.call_method0("x")?, exposed.call_method0("y")?,
                exposed.call_method0("width")?, exposed.call_method0("height")?);
    let viewport = view.call_method0("viewport")?;
    let keys = view.getattr("_reader_layout")?.call_method1("tiles", (
        rect, PyList::new(view.py(), pages)?, view.getattr("zoom")?, viewport.call_method0("devicePixelRatioF")?,
    ))?;
    let tiles = view.getattr("_tiles")?;
    for key in keys.try_iter()? {
        let key = key?;
        wanted.call_method1("add", (&key,))?;
        if tiles.contains(&key)? {
            tiles.call_method1("move_to_end", (key,))?;
        } else {
            pending.call_method1("append", (key,))?;
        }
    }
    if pending.is_truthy()? {
        view.getattr("_tile_timer")?.call_method1("start", (0,))?;
    }
    viewport.call_method0("update")?;
    Ok(())
}

fn worker_busy(worker: &Object<'_>) -> PyResult<bool> {
    if let Some(busy) = worker.getattr_opt("busy")? {
        return busy.is_truthy();
    }
    Ok(!worker.getattr("request")?.is_none())
}

#[pyfunction]
fn reader_render_next_tile(view: &Object<'_>) -> PyResult<()> {
    let document = view.getattr("_document")?;
    let worker = view.getattr("_raster_worker")?;
    if document.is_none() || !view.call_method0("isVisible")?.is_truthy()?
        || worker_busy(&worker)?
    {
        return Ok(());
    }
    let generation = document.getattr("render_generation")?;
    let previews = view.getattr("_raster_previews")?;
    let pending = view.getattr("_pending")?;
    let page_sizes = view.getattr("_page_sizes")?;
    let tile_size = f64::from(super::TILE_PIXELS);
    let mut dispatched = 0usize;
    let mut skipped = 0usize;
    let limit = worker.getattr_opt("capacity")?
        .and_then(|value| value.extract::<usize>().ok()).unwrap_or(4).clamp(1, 8);
    while dispatched < limit && !worker_busy(&worker)? {
        if let Some(page) = previews.try_iter()?.next().transpose()? {
            let scale = previews.call_method1("pop", (&page,))?;
            if page_sizes.contains(&page)? && !view.getattr("_previews")?.contains(&page)? {
                if !worker.call_method1("submit", (
                    &document, ("preview", &generation, &page), &page, scale, view.py().None(),
                ))?.is_truthy()? {
                    break;
                }
                dispatched += 1;
                continue;
            }
            skipped += 1;
            if dispatched == 0 && skipped >= 16 && (previews.is_truthy()? || pending.is_truthy()?) {
                view.getattr("_tile_timer")?.call_method1("start", (1,))?;
                return Ok(());
            }
            continue;
        }
        if !pending.is_truthy()? {
            break;
        }
        let key = pending.call_method1("pop", (0,))?;
        let (page, scale, x, y): (usize, f64, i32, i32) = key.extract()?;
        if view.getattr("_tiles")?.contains(&key)? || !page_sizes.contains(page)?
            || !view.call_method1("_cpu_tiles_needed", (page, view.call_method1("_display_vector_scene", (page,))?))?.is_truthy()?
        {
            skipped += 1;
            if dispatched == 0 && skipped >= 16 && pending.is_truthy()? {
                view.getattr("_tile_timer")?.call_method1("start", (1,))?;
                return Ok(());
            }
            continue;
        }
        let (x, y) = (f64::from(x) * tile_size, f64::from(y) * tile_size);
        // One-pixel overlap prevents gaps at rounded clip boundaries.
        let clip = ((x - 1.0) / scale, (y - 1.0) / scale,
                    (x + tile_size + 1.0) / scale, (y + tile_size + 1.0) / scale);
        if !worker.call_method1("submit", (
            &document, ("tile", &generation, key), page, scale, clip,
        ))?.is_truthy()? {
            break;
        }
        dispatched += 1;
    }
    Ok(())
}

#[pyfunction]
fn reader_accept_raster_result(view: &Object<'_>, token: &Object<'_>, pixels: &Object<'_>,
                               error: &Object<'_>, make_pixmap: &Object<'_>) -> PyResult<()> {
    let document = view.getattr("_document")?;
    if document.is_none() || !token.get_item(1)?.eq(document.getattr("render_generation")?)? {
        return Ok(());
    }
    if !error.is_none() {
        for name in ["_pending", "_raster_previews"] {
            view.getattr(name)?.call_method0("clear")?;
        }
        view.getattr("render_failed")?.call_method1("emit", (error,))?;
        return Ok(());
    }
    let target = token.get_item(2)?;
    if token.get_item(0)?.eq("preview")? {
        let previews = view.getattr("_previews")?;
        if view.getattr("_page_sizes")?.contains(&target)? && !previews.contains(&target)? {
            let bitmap = make_pixmap.call1((pixels.get_item(2)?, pixels.get_item(3)?,
                                            pixels.get_item(4)?, pixels.get_item(5)?))?;
            previews.set_item(target, bitmap)?;
            view.call_method0("viewport")?.call_method0("update")?;
        }
    } else if view.getattr("_wanted")?.contains(&target)? {
        view.call_method1("_install_raster_tile", (target, pixels.get_item(0)?, pixels.get_item(1)?,
            pixels.get_item(2)?, pixels.get_item(3)?, pixels.get_item(4)?, pixels.get_item(5)?))?;
    }
    if view.getattr("_raster_previews")?.is_truthy()? || view.getattr("_pending")?.is_truthy()? {
        view.getattr("_tile_timer")?.call_method1("start", (0,))?;
    }
    Ok(())
}

fn bitmap_bytes(bitmap: &Object<'_>) -> PyResult<usize> {
    let width: usize = bitmap.call_method0("width")?.extract()?;
    let height: usize = bitmap.call_method0("height")?.extract()?;
    Ok(width * height * 4)
}

#[pyfunction]
fn reader_store_raster_tile(view: &Object<'_>, key: &Object<'_>, pixmap: &Object<'_>,
                            region: &Object<'_>, cache_bytes: usize) -> PyResult<()> {
    let tiles = view.getattr("_tiles")?;
    let native_tiles = view.getattr("_d2d_tiles")?;
    let cost = bitmap_bytes(pixmap)?;
    let mut used: usize = view.getattr("_tile_bytes")?.extract()?;
    let kwargs = PyDict::new(view.py());
    kwargs.set_item("last", false)?;
    while tiles.is_truthy()? && used + cost > cache_bytes {
        let entry = tiles.call_method("popitem", (), Some(&kwargs))?;
        used -= bitmap_bytes(&entry.get_item(1)?.get_item(0)?)?;
        view.setattr("_tile_bytes", used)?;
        let native = native_tiles.call_method1("pop", (entry.get_item(0)?, view.py().None()))?;
        if !native.is_none() {
            native.get_item(1)?.call_method0("close")?;
        }
    }
    tiles.set_item(key, (pixmap, region))?;
    view.setattr("_tile_bytes", used + cost)?;
    view.call_method0("viewport")?.call_method0("update")?;
    Ok(())
}

#[pyfunction]
fn reader_page_preview<'py>(view: &Object<'py>, page: &Object<'py>, pixmap: &Object<'py>,
                            pixel_budget: f64, fallback_budget: f64) -> PyResult<Object<'py>> {
    let preview = view.getattr("_previews")?.call_method1("get", (page,))?;
    if !preview.is_none() {
        return Ok(preview);
    }
    let document = view.getattr("_document")?;
    let generation = document.getattr("render_generation")?;
    let worker = view.getattr("_raster_worker")?;
    if !view.getattr("_initial_preview_jobs")?.contains(page)?
        && worker.getattr("request")?.ne(("preview", generation, page))?
    {
        let size = view.getattr("_page_sizes")?.get_item(page)?;
        let (width, height): (f64, f64) = size.extract()?;
        let pixels = if view.getattr("_d2d_requested")?.is_truthy()? { fallback_budget } else { pixel_budget };
        let requests = view.getattr("_raster_previews")?;
        if !requests.contains(page)? {
            requests.set_item(page, (pixels / (width * height).max(1.0)).sqrt().min(0.75))?;
        }
        let timer = view.getattr("_tile_timer")?;
        if worker.getattr("request")?.is_none() && !timer.call_method0("isActive")?.is_truthy()? {
            timer.call_method1("start", (0,))?;
        }
    }
    pixmap.call0()
}

#[pyfunction]
fn reader_schedule_initial_preview(view: &Object<'_>, page: &Object<'_>, monotonic: &Object<'_>) -> PyResult<()> {
    if view.getattr("_previews")?.contains(page)? || view.getattr("_initial_preview_jobs")?.contains(page)?
        || !view.call_method1("_allow_initial_cpu_preview", (page,))?.is_truthy()?
    {
        return Ok(());
    }
    view.getattr("_initial_preview_waiting")?.call_method1("setdefault", (page, (monotonic.call0()?, view.py().None())))?;
    let timer = view.getattr("_initial_preview_timer")?;
    if !timer.call_method0("isActive")?.is_truthy()? {
        timer.call_method0("start")?;
    }
    Ok(())
}

#[pyfunction]
fn reader_poll_initial_previews(view: &Object<'_>, monotonic: &Object<'_>, make_pixmap: &Object<'_>,
                                expensive_features: &Object<'_>, pending_reasons: &Object<'_>,
                                probe_wait: f64, direct_wait: f64) -> PyResult<()> {
    let waiting = view.getattr("_initial_preview_waiting")?;
    let previews = view.getattr("_previews")?;
    let gpu_route = PyBytes::new(view.py(), b"g");
    let cpu_route = PyBytes::new(view.py(), b"c");
    let entries = waiting.call_method0("items")?.try_iter()?.collect::<PyResult<Vec<_>>>()?;
    for entry in entries {
        let page = entry.get_item(0)?;
        let value = entry.get_item(1)?;
        if view.getattr("_document")?.is_none() || !view.getattr("_page_sizes")?.contains(&page)?
            || !view.call_method1("_allow_initial_cpu_preview", (&page,))?.is_truthy()?
            || previews.contains(&page)?
        {
            waiting.del_item(page)?;
            continue;
        }
        let started: f64 = value.get_item(0)?.extract()?;
        let mut route = value.get_item(1)?;
        let scene = view.getattr("_vector_pages")?.call_method1("get", (&page,))?;
        if !scene.is_none() {
            if scene.getattr("supported")?.is_truthy()? {
                let commands: usize = scene.getattr("command_count")?.extract()?;
                let packet = scene.getattr("compiled_packet")?;
                let packet_bytes = if packet.is_truthy()? { packet.len()? } else { 0 };
                if commands <= 2048 && packet_bytes <= 4 * 1024 * 1024
                    && expensive_features.call_method1("isdisjoint", (scene.getattr("features")?,))?.is_truthy()?
                {
                    waiting.del_item(page)?;
                    continue;
                }
                route = cpu_route.clone().into_any();
            } else if !pending_reasons.contains(scene.getattr("reason")?)? {
                // The required CPU tile path now owns this page.
                waiting.del_item(page)?;
                continue;
            }
        }
        if route.is_none() {
            route = view.call_method1("_initial_preview_route", (&page,))?;
            waiting.set_item(&page, (started, &route))?;
        }
        let delay = if route.eq(&gpu_route)? { direct_wait } else { probe_wait };
        if route.eq(&cpu_route)? || monotonic.call0()?.extract::<f64>()? - started >= delay {
            waiting.del_item(&page)?;
            view.call_method1("_queue_initial_preview", (page,))?;
        }
    }
    let jobs = view.getattr("_initial_preview_jobs")?;
    let entries = jobs.call_method0("items")?.try_iter()?.collect::<PyResult<Vec<_>>>()?;
    let mut updated = false;
    for entry in entries {
        let page = entry.get_item(0)?;
        let job = entry.get_item(1)?;
        if !job.call_method0("done")?.is_truthy()? {
            continue;
        }
        jobs.del_item(&page)?;
        let document = view.getattr("_document")?;
        if document.is_none() || view.getattr("_document_generation")?.ne(document.getattr("render_generation")?)?
            || !view.getattr("_page_sizes")?.contains(&page)? || previews.contains(&page)?
            || !view.call_method1("_allow_initial_cpu_preview", (&page,))?.is_truthy()?
        {
            continue;
        }
        let pixels = match job.call_method0("result") {
            Ok(pixels) => pixels,
            Err(error) if error.is_instance_of::<pyo3::exceptions::PyException>(view.py()) => continue,
            Err(error) => return Err(error),
        };
        previews.set_item(page, make_pixmap.call(pixels.cast::<PyTuple>()?, None)?)?;
        updated = true;
    }
    if !jobs.is_truthy()? && !waiting.is_truthy()? {
        view.getattr("_initial_preview_timer")?.call_method0("stop")?;
    }
    if updated {
        view.call_method0("viewport")?.call_method0("update")?;
    }
    Ok(())
}

#[pyfunction]
fn reader_discard_initial_previews(view: &Object<'_>, keep: &Object<'_>) -> PyResult<()> {
    let waiting = view.getattr("_initial_preview_waiting")?;
    let jobs = view.getattr("_initial_preview_jobs")?;
    for page in waiting.try_iter()?.collect::<PyResult<Vec<_>>>()? {
        if !keep.contains(&page)? {
            waiting.del_item(page)?;
        }
    }
    for page in jobs.try_iter()?.collect::<PyResult<Vec<_>>>()? {
        if !keep.contains(&page)? {
            jobs.call_method1("pop", (page,))?.call_method0("cancel")?;
        }
    }
    if !jobs.is_truthy()? && !waiting.is_truthy()? {
        view.getattr("_initial_preview_timer")?.call_method0("stop")?;
    }
    Ok(())
}

pub(super) fn register(module: &Bound<'_, PyModule>) -> PyResult<()> {
    module.add_function(wrap_pyfunction!(reader_cpu_tiles_needed, module)?)?;
    module.add_function(wrap_pyfunction!(reader_plan_tiles, module)?)?;
    module.add_function(wrap_pyfunction!(reader_render_next_tile, module)?)?;
    module.add_function(wrap_pyfunction!(reader_accept_raster_result, module)?)?;
    module.add_function(wrap_pyfunction!(reader_store_raster_tile, module)?)?;
    module.add_function(wrap_pyfunction!(reader_page_preview, module)?)?;
    module.add_function(wrap_pyfunction!(reader_schedule_initial_preview, module)?)?;
    module.add_function(wrap_pyfunction!(reader_poll_initial_previews, module)?)?;
    module.add_function(wrap_pyfunction!(reader_discard_initial_previews, module)?)?;
    module.add_function(wrap_pyfunction!(reader_set_gpu_preview, module)?)?;
    module.add_function(wrap_pyfunction!(reader_allow_cpu_preview, module)?)?;
    module.add_function(wrap_pyfunction!(reader_initial_preview_route, module)?)?;
    module.add_function(wrap_pyfunction!(reader_queue_initial_preview, module)?)?;
    module.add_function(wrap_pyfunction!(reader_clear_tiles, module)?)?;
    module.add_function(wrap_pyfunction!(reader_schedule_raster_refine, module)?)?;
    module.add_function(wrap_pyfunction!(reader_install_raster_tile, module)?)?;
    Ok(())
}

#[pyfunction]
fn reader_set_gpu_preview(view: &Object<'_>, enabled: bool) -> PyResult<()> {
    view.setattr("_gpu_cpu_preview", enabled)?;
    if enabled && view.getattr("_d2d_hardware_requested")?.is_truthy()? {
        for page in view.getattr("_page_sizes")?.try_iter()? { view.call_method1("_schedule_initial_preview", (page?,))?; }
    } else if !enabled { view.call_method0("_discard_initial_previews")?; }
    view.call_method0("viewport")?.call_method0("update")?;
    Ok(())
}

#[pyfunction]
fn reader_allow_cpu_preview(view: &Object<'_>, page: &Object<'_>) -> PyResult<bool> {
    let surface = view.getattr("_d2d_surface")?;
    if !surface.is_none() && !ffi::is_hardware_surface(&surface)? { return Ok(true); }
    Ok(view.getattr("_gpu_cpu_preview")?.is_truthy()? && !view.getattr("_gpu_presented_pages")?.contains(page)?)
}

#[pyfunction]
fn reader_initial_preview_route<'py>(view: &Object<'py>, page: &Object<'py>) -> PyResult<Object<'py>> {
    let py = view.py();
    let job = view.getattr("_vector_refine_job")?;
    if job.is_none() || !job.get_item("document")?.is(&view.getattr("_document")?)
        || job.get_item("generation")?.ne(view.getattr("_document_generation")?)? || job.get_item("page")?.ne(page)?
    { return Ok(py.None().into_bound(py)); }
    let result = job.call_method1("get", ("result",))?;
    if !result.is_truthy()? { return Ok(py.None().into_bound(py)); }
    let path = py.import("os")?.getattr("path")?.call_method1("splitext", (result,))?.get_item(0)?;
    let route = std::fs::File::open(format!("{}.preview", path.str()?)).ok().and_then(|mut file| {
        use std::io::Read;
        let mut route = [0];
        file.read_exact(&mut route).ok().map(|()| route[0])
    });
    Ok(match route {
        Some(value @ (b'g' | b'c')) => PyBytes::new(py, &[value]).into_any(),
        _ => py.None().into_bound(py),
    })
}

#[pyfunction]
fn reader_queue_initial_preview(view: &Object<'_>, page: &Object<'_>, pixels: f64) -> PyResult<()> {
    let py = view.py();
    let (width, height): (f64, f64) = view.getattr("_page_sizes")?.get_item(page)?.extract()?;
    let scale = (pixels / (width * height).max(1.0)).sqrt().min(2.0);
    let kwargs = PyDict::new(py);
    kwargs.set_item("cache_reader_preview", true)?;
    let job = py.import("pdfeditor.sidebar_thumbnail_worker")?.call_method("submit", (
        view.getattr("_document")?, page, scale,
    ), Some(&kwargs));
    match job {
        Ok(job) if !job.is_none() => view.getattr("_initial_preview_jobs")?.set_item(page, job)?,
        Ok(_) => {},
        Err(error) if error.is_instance_of::<pyo3::exceptions::PyOSError>(py)
            || error.is_instance_of::<pyo3::exceptions::PyRuntimeError>(py) => {},
        Err(error) => return Err(error),
    }
    Ok(())
}

#[pyfunction]
fn reader_clear_tiles(view: &Object<'_>) -> PyResult<()> {
    view.getattr("_tiles")?.call_method0("clear")?;
    super::surface::close_bitmaps(&view.getattr("_d2d_tiles")?)?;
    view.setattr("_tile_bytes", 0)?;
    view.getattr("_wanted")?.call_method0("clear")?;
    Ok(())
}

#[pyfunction]
fn reader_schedule_raster_refine(view: &Object<'_>, delay: &Object<'_>) -> PyResult<()> {
    view.getattr("_tile_timer")?.call_method0("stop")?;
    view.getattr("_pending")?.call_method0("clear")?;
    if !view.getattr("_document")?.is_none() && view.call_method0("isVisible")?.is_truthy()? {
        view.getattr("_refine_timer")?.call_method1("start", (delay,))?;
    }
    Ok(())
}

#[pyfunction]
fn reader_install_raster_tile(view: &Object<'_>, key: &Object<'_>, px: f64, py: f64,
                              w: &Object<'_>, h: &Object<'_>, stride: &Object<'_>, samples: &Object<'_>,
                              pixmap: &Object<'_>, rect: &Object<'_>, cache_bytes: usize) -> PyResult<()> {
    let scale: f64 = key.get_item(1)?.extract()?;
    let image = pixmap.call1((w, h, stride, samples))?;
    let region = rect.call1((px / scale, py / scale, w.extract::<f64>()? / scale, h.extract::<f64>()? / scale))?;
    reader_store_raster_tile(view, key, &image, &region, cache_bytes)
}
