use pyo3::prelude::*;
use pyo3::types::{PyDict, PyList, PySet, PyTuple};

type Object<'py> = Bound<'py, PyAny>;

fn gpu_mode(view: &Object<'_>) -> PyResult<bool> {
    let mode: String = view.getattr("_render_mode")?.extract()?;
    Ok(matches!(mode.as_str(), "auto" | "gpu"))
}

fn needs_refine(scene: &Object<'_>, scale: f64, pending: &Object<'_>) -> PyResult<bool> {
    if !scene.getattr("supported")?.is_truthy()? {
        return pending.contains(scene.getattr("reason")?);
    }
    Ok(scene.getattr("features")?.contains("image-downsample")?
       && scene.getattr("raster_scale")?.lt(scale)?)
}

#[pyfunction]
fn reader_schedule_vector_refine(view: &Object<'_>, delay: f64, guard: bool,
                                 pending: &Object<'_>) -> PyResult<()> {
    view.getattr("_render_preparation_timer")?.call_method0("start")?;
    let timer = view.getattr("_vector_refine_timer")?;
    let remaining: f64 = timer.call_method0("remainingTime")?.extract()?;
    let delay = if remaining >= 0.0 { delay.min(remaining) } else { delay };
    timer.call_method0("stop")?;
    view.getattr("_vector_refine_pages")?.call_method0("clear")?;
    let document = view.getattr("_document")?;
    view.setattr("_vector_refine_document", &document)?;
    let scale_object = view.call_method0("_vector_raster_scale")?;
    let scale: f64 = scale_object.extract()?;
    view.setattr("_vector_refine_scale", &scale_object)?;
    if document.is_none() || !view.call_method0("isVisible")?.is_truthy()? {
        return Ok(());
    }
    let exposed = view.call_method0("_visible_scene_rect")?;
    let visible_pages = view.call_method1("_visible_pages", (exposed,))?;
    let visible = PySet::new(view.py(), visible_pages.try_iter()?.collect::<PyResult<Vec<_>>>()?)?;
    let generation = match document.getattr_opt("render_generation")? {
        Some(generation) => generation,
        None => 0_i32.into_pyobject(view.py())?.into_any(),
    };
    let mut candidates = Vec::new();
    let kwargs = PyDict::new(view.py());
    kwargs.set_item("guard", guard)?;
    let region_kwargs = PyDict::new(view.py());
    region_kwargs.set_item("padded", true)?;
    let attempts = view.getattr("_vector_refine_attempted")?;
    let gpu = gpu_mode(view)?;
    let scenes = view.getattr("_vector_pages")?;
    let details = view.getattr("_vector_viewport_pages")?;
    for page in view.getattr("_page_sizes")?.try_iter()? {
        let page = page?;
        let scene = scenes.call_method1("get", (&page,))?;
        if scene.is_none() {
            continue;
        }
        let detail = details.call_method1("get", (&page,))?;
        if !detail.is_none() && detail.getattr("raster_scale")?.ge(scale)?
            && view.call_method("_viewport_scene_covers", (&page, detail), Some(&kwargs))?.is_truthy()?
        {
            continue;
        }
        let key = if scale >= 4.0 {
            let region = view.call_method("_gpu_visible_region", (&page,), Some(&region_kwargs))?;
            if region.is_none() {
                continue;
            }
            (&generation, &page, &scale_object, region).into_pyobject(view.py())?
        } else {
            (&generation, &page, &scale_object).into_pyobject(view.py())?
        };
        if (gpu || scene.getattr("supported")?.is_truthy()?)
            && needs_refine(&scene, scale, pending)? && !attempts.contains(key)?
        {
            candidates.push((!visible.contains(&page)?, page.extract::<usize>()?));
        }
    }
    candidates.sort_unstable();
    let pages = PyList::new(view.py(), candidates.into_iter().map(|(_, page)| page))?;
    view.setattr("_vector_refine_pages", &pages)?;
    if !pages.is_empty() {
        timer.call_method1("start", (delay.max(0.0) as i32,))?;
    }
    Ok(())
}

#[pyfunction]
fn reader_refresh_next_vector_page(view: &Object<'_>, pending_reasons: &Object<'_>) -> PyResult<()> {
    view.getattr("_render_preparation_timer")?.call_method0("start")?;
    let waiting = view.getattr_opt("_gpu_initial_frame_pending")?
        .as_ref().map(|flag| flag.is_truthy()).transpose()?.unwrap_or(false);
    if waiting || view.getattr("_zoom_animation_timer")?.call_method0("isActive")?.is_truthy()? {
        // The paint that displays the first frame rearms this queue.
        return Ok(());
    }
    let document = view.getattr("_document")?;
    let pages = view.getattr("_vector_refine_pages")?;
    let scale = view.getattr("_vector_refine_scale")?;
    if !pages.is_truthy()? || !document.is(&view.getattr("_vector_refine_document")?)
        || view.call_method0("_vector_raster_scale")?.ne(&scale)?
    {
        pages.call_method0("clear")?;
        return Ok(());
    }
    if !view.getattr("_vector_refine_process")?.is_none() {
        let job = view.getattr("_vector_refine_job")?;
        if job.is_truthy()? && job.call_method1("get", ("speculative",))?.is_truthy()? {
            view.call_method0("_stop_vector_refine_worker")?;
        } else {
            return Ok(());
        }
    }
    let page = pages.call_method1("pop", (0,))?;
    let scene = view.getattr("_vector_pages")?.call_method1("get", (&page,))?;
    let gpu = gpu_mode(view)?;
    let timer = view.getattr("_vector_refine_timer")?;
    if gpu && scale.ge(4.0)? && super::frame::motion_enabled(view)? && !scene.is_none()
        && scene.getattr("supported")?.is_truthy()? {
        let idle = view.getattr("_gpu_pan_idle_timer")?;
        let remaining: i32 = idle.call_method0("remainingTime")?.extract()?;
        if remaining >= 0 {
            pages.call_method1("insert", (0, page))?;
            timer.call_method1("start", (remaining + 1,))?;
            return Ok(());
        }
    }
    if gpu && scale.ge(4.0)? {
        let visible = view.call_method1("_gpu_visible_region", (&page,))?;
        let current = view.getattr("_vector_viewport_pages")?.call_method1("get", (&page,))?;
        if current.is_none() || current.getattr("raster_scale")?.lt(&scale)?
            || !view.call_method1("_viewport_scene_covers", (&page, current))?.is_truthy()?
        {
            let idle = view.getattr("_gpu_pan_idle_timer")?;
            if idle.call_method0("isActive")?.is_truthy()? {
                // Wait for idle before decompressing and uploading the viewport cache.
                if document.call_method1("packed_gpu_viewport_scene", (&page, &scale, &visible))?.is_truthy()? {
                    pages.call_method1("insert", (0, page))?;
                    let remaining: i32 = idle.call_method0("remainingTime")?.extract()?;
                    timer.call_method1("start", (remaining + 1,))?;
                    return Ok(());
                }
            } else {
                let kwargs = PyDict::new(view.py());
                kwargs.set_item("restore", true)?;
                let restored = document.call_method("packed_gpu_viewport_scene", (&page, &scale, visible), Some(&kwargs))?;
                if !restored.is_none() {
                    view.call_method1("_install_viewport_scene", (page, restored))?;
                    view.call_method0("viewport")?.call_method0("update")?;
                    if pages.is_truthy()? {
                        timer.call_method1("start", (0,))?;
                    }
                    return Ok(());
                }
            }
        }
    }
    if gpu && !scene.is_none() && needs_refine(&scene, scale.extract()?, pending_reasons)? {
        view.call_method1("_start_vector_refine_worker", (page,))?;
        return Ok(());
    }
    if let Err(error) = view.call_method1("_refresh_vector_page_for_zoom", (page,)) {
        if !error.is_instance_of::<pyo3::exceptions::PyException>(view.py()) {
            return Err(error);
        }
        view.getattr("render_failed")?.call_method1("emit", (error.value(view.py()).str()?,))?;
    }
    view.call_method0("viewport")?.call_method0("update")?;
    if pages.is_truthy()? {
        timer.call_method1("start", (0,))?;
    }
    Ok(())
}

#[pyfunction]
fn reader_stop_vector_worker(view: &Object<'_>) -> PyResult<()> {
    view.call_method0("_stop_prefetch_workers")?;
    view.getattr("_vector_refine_poll_timer")?.call_method0("stop")?;
    let process = view.getattr("_vector_refine_process")?;
    let job = view.getattr("_vector_refine_job")?;
    if job.is_truthy()? && job.call_method1("get", ("speculative",))?.is_truthy()? {
        let metrics = view.getattr("_prefetch_metrics")?;
        let count: u64 = metrics.get_item("cancelled_jobs")?.extract()?;
        metrics.set_item("cancelled_jobs", count + 1)?;
        let key = PyTuple::new(view.py(), [job.get_item("generation")?, job.get_item("page")?, job.get_item("scale")?])?;
        view.getattr("_prefetch_attempted")?.call_method1("discard", (key,))?;
    }
    view.setattr("_vector_refine_process", view.py().None())?;
    view.setattr("_vector_refine_job", view.py().None())?;
    view.getattr("_render_preparation_timer")?.call_method0("start")?;
    view.call_method1("_dispose_vector_refine_job", (process, job))?;
    Ok(())
}

#[pyfunction]
fn reader_poll_vector_worker(view: &Object<'_>) -> PyResult<()> {
    view.call_method0("_trim_prefetch_workers")?;
    let process = view.getattr("_vector_refine_process")?;
    let job = view.getattr("_vector_refine_job")?;
    if !process.is_none() && !job.is_none() {
        view.call_method1("_poll_vector_refine_job", (process, job))?;
    }
    let jobs = view.getattr("_prefetch_jobs")?;
    let snapshot = jobs.call_method0("values")?.try_iter()?.collect::<PyResult<Vec<_>>>()?;
    for job in snapshot {
        view.call_method1("_poll_vector_refine_job", (job.get_item("process")?, job))?;
    }
    if view.getattr("_vector_refine_process")?.is_none() && !jobs.is_truthy()? {
        view.getattr("_vector_refine_poll_timer")?.call_method0("stop")?;
    }
    Ok(())
}

fn cancel_or_wait(view: &Object<'_>, process: &Object<'_>, job: &Object<'_>,
                  monotonic: &Object<'_>, memory: &Object<'_>) -> PyResult<()> {
    if job.call_method1("get", ("speculative",))?.is_truthy()? {
        let document = job.get_item("document")?;
        let invalid = !document.is(&view.getattr("_document")?)
            || job.get_item("generation")?.ne(document.getattr("render_generation")?)?
            || !view.call_method0("_prefetch_enabled")?.is_truthy()?
            || !view.call_method0("isVisible")?.is_truthy()?
            || memory.call0()?.getattr("prefetch_pages")?.eq(0)?;
        let over_budget = || -> PyResult<bool> {
            let budget: i64 = document.call_method0("gpu_scene_memory_budget")?.extract()?;
            let used: i64 = document.getattr("_gpu_vector_cache_bytes")?.extract()?;
            Ok(budget - used < 32 * 1024 * 1024)
        };
        if invalid || over_budget()? {
            let page = job.call_method1("get", ("page",))?;
            if view.getattr("_prefetch_jobs")?.contains(&page)? {
                view.call_method1("_cancel_prefetch_worker", (job.get_item("page")?,))?;
            } else {
                view.call_method0("_stop_vector_refine_worker")?;
            }
            return Ok(());
        }
    }
    if monotonic.call0()?.lt(job.get_item("deadline")?)? {
        return Ok(());
    }
    if job.call_method1("get", ("terminating",))?.is_truthy()? {
        process.call_method0("kill")?;
    } else {
        process.call_method0("terminate")?;
        job.set_item("terminating", true)?;
        job.set_item("deadline", monotonic.call0()?.extract::<f64>()? + 0.5)?;
    }
    Ok(())
}

fn finish_prefetch(view: &Object<'_>, job: &Object<'_>, scene: &Object<'_>, vector_page: &Object<'_>,
                   scene_cost: &Object<'_>) -> PyResult<()> {
    let document = job.get_item("document")?;
    let generation = job.get_item("generation")?;
    let page = job.get_item("page")?;
    if document.is(&view.getattr("_document")?) && generation.eq(document.getattr("render_generation")?)?
        && scene.is_instance(vector_page)?
    {
        if scene.getattr("supported")?.is_truthy()? {
            document.call_method1("reserve_gpu_scene_memory", (scene_cost.call1((scene,))?, view.getattr("_page_sizes")?))?;
            let kwargs = PyDict::new(view.py());
            kwargs.set_item("persist", false)?;
            kwargs.set_item("speculative", true)?;
            let installed = document.call_method("install_gpu_vector_page", (&page, scene), Some(&kwargs))?;
            if !installed.is_none() {
                view.getattr("_prefetch_ready")?.set_item(&page, (generation, installed.as_ptr() as usize))?;
            }
        } else {
            let reason = scene.getattr("reason")?;
            if reason.call_method1("startswith", ("unsupported ",))?.is_truthy()? {
                let scale = job.get_item("scale")?;
                let kwargs = PyDict::new(view.py());
                kwargs.set_item("reason", reason)?;
                kwargs.set_item("features", scene.getattr("features")?)?;
                kwargs.set_item("raster_scale", &scale)?;
                let failure = vector_page.call((false,), Some(&kwargs))?;
                view.getattr("_prefetch_failures")?.set_item(page, (generation, scale, failure))?;
            }
        }
    }
    view.call_method0("_schedule_page_prefetch")?;
    if view.getattr("_vector_refine_pages")?.is_truthy()? {
        view.getattr("_vector_refine_timer")?.call_method1("start", (0,))?;
    }
    Ok(())
}

fn install_result(view: &Object<'_>, job: &Object<'_>, stage: &Object<'_>, scene: &Object<'_>,
                  failure: &Object<'_>, vector_page: &Object<'_>) -> PyResult<()> {
    let py = view.py();
    let document = job.get_item("document")?;
    let page = job.get_item("page")?;
    let generation = job.get_item("generation")?;
    let scale = job.get_item("scale")?;
    let document_generation = match document.getattr_opt("render_generation")? {
        Some(value) => value,
        None => 0_i32.into_pyobject(py)?.into_any(),
    };
    let valid_document = document.is(&view.getattr("_document")?) && generation.eq(document_generation)?;
    let current = valid_document && view.getattr("_page_sizes")?.contains(&page)?;
    let valid_scene = scene.is_instance(vector_page)?;
    let usable = valid_scene && scene.getattr("supported")?.is_truthy()?;
    let scale_matches = scale.eq(view.call_method0("_vector_raster_scale")?)?
        || (usable && !scene.getattr("features")?.contains("image-downsample")?);
    let region = job.call_method1("get", ("viewport",))?;
    if usable && !region.is_none() {
        // Successful crops can be requested again after eviction.
        view.getattr("_vector_refine_attempted")?.call_method1("discard", ((generation, &page, scale, &region),))?;
    }
    let cropped = scene.getattr_opt("viewport")?.is_some_and(|value| !value.is_none());
    if valid_document && usable && !cropped {
        let kwargs = PyDict::new(py);
        if !current { kwargs.set_item("speculative", true)?; }
        kwargs.set_item("persist", !job.call_method1("get", ("disk_cache_key",))?.is_truthy()?)?;
        kwargs.set_item("background", true)?;
        document.call_method("install_gpu_vector_page", (&page, scene), Some(&kwargs))?;
    }
    if current && usable && scale_matches {
        if cropped {
            let previous = view.getattr("_vector_viewport_pages")?.call_method1("get", (&page,))?;
            if view.call_method1("_viewport_scene_covers", (&page, scene))?.is_truthy()?
                || !view.call_method1("_viewport_scene_covers", (&page, previous))?.is_truthy()?
            {
                let mut kwargs = None;
                if !stage.is_none() && stage.getattr("uploaded")?.is_truthy()?
                    && stage.getattr("surface")?.is(&view.getattr("_d2d_surface")?)
                    && scene.getattr("compiled_packet")?.is_truthy()?
                {
                    let size = view.getattr("_page_sizes")?.get_item(&page)?;
                    let retained = stage.call_method1("create_scene", (scene, size.get_item(0)?, size.get_item(1)?))?;
                    if !retained.is_none() {
                        let draws = py.import("builtins")?.getattr("range")?.call1((scene.getattr("command_count")?,))?;
                        let options = PyDict::new(py);
                        options.set_item("native", (scene, draws, PyTuple::empty(py), retained))?;
                        kwargs = Some(options);
                    }
                }
                view.call_method("_install_viewport_scene", (&page, scene), kwargs.as_ref())?;
            }
        } else {
            let kwargs = PyDict::new(py);
            kwargs.set_item("preserve_overview", true)?;
            view.call_method("_discard_native_vector_page", (&page,), Some(&kwargs))?;
            view.getattr("_vector_pages")?.set_item(&page, scene)?;
            if !stage.is_none() && stage.getattr("uploaded")?.is_truthy()?
                && stage.getattr("surface")?.is(&view.getattr("_d2d_surface")?)
                && scene.getattr("compiled_packet")?.is_truthy()?
            {
                let kwargs = PyDict::new(py);
                kwargs.set_item("gpu_stage", stage)?;
                view.call_method("_native_vector_draws", (&page, scene), Some(&kwargs))?;
            }
        }
        view.call_method0("viewport")?.call_method0("update")?;
    } else if current && !usable {
        let shown = view.call_method1("_display_vector_scene", (&page,))?;
        if region.is_none() || shown.is_none() || !shown.getattr("supported")?.is_truthy()? {
            let reason = if valid_scene && scene.getattr("reason")?.is_truthy()? {
                scene.getattr("reason")?
            } else if failure.is_truthy()? {
                failure.clone()
            } else {
                "GPU scene worker returned invalid result".into_pyobject(py)?.into_any()
            };
            view.call_method1("_finish_failed_vector_refine", (page, reason))?;
        }
        view.call_method0("viewport")?.call_method0("update")?;
    }
    Ok(())
}

#[pyfunction]
fn reader_poll_vector_job(view: &Object<'_>, process: &Object<'_>, job: &Object<'_>, monotonic: &Object<'_>,
                          perf_counter: &Object<'_>, memory: &Object<'_>, result_reader: &Object<'_>,
                          vector_page: &Object<'_>, scene_cost: &Object<'_>, remove_tree: &Object<'_>) -> PyResult<()> {
    if process.call_method0("poll")?.is_none() {
        return cancel_or_wait(view, process, job, monotonic, memory);
    }
    let py = view.py();
    let stage = job.call_method1("get", ("gpu_stage",))?;
    let reader = job.call_method1("get", ("result_reader",))?;
    let (scene, failure) = if reader.is_none() {
        if !stage.is_none() {
            stage.call_method0("seal")?;
            if !stage.call_method0("done")?.is_truthy()? {
                view.getattr("_vector_refine_poll_timer")?.call_method1("start", (5,))?;
                return Ok(());
            }
        }
        let code = process.getattr("returncode")?;
        let reason = if job.call_method1("get", ("terminating",))?.is_truthy()? {
            "GPU scene worker timed out".into_pyobject(py)?.into_any()
        } else if code.ne(0)? {
            format!("GPU scene worker exited ({})", code.str()?).into_pyobject(py)?.into_any()
        } else {
            py.None().into_bound(py)
        };
        match result_reader.call1((job.get_item("result")?, job.get_item("directory")?, reason)) {
            Ok(reader) => {
                job.set_item("result_reader", reader)?;
                view.getattr("_vector_refine_poll_timer")?.call_method1("start", (5,))?;
                return Ok(());
            }
            Err(error) if error.is_instance_of::<pyo3::exceptions::PyRuntimeError>(py) => {
                let reason = format!("GPU scene result reader could not start: {}", error.value(py).str()?);
                let kwargs = PyDict::new(py);
                kwargs.set_item("ignore_errors", true)?;
                remove_tree.call((job.get_item("directory")?,), Some(&kwargs))?;
                (py.None().into_bound(py), reason.into_pyobject(py)?.into_any())
            }
            Err(error) => return Err(error),
        }
    } else {
        if !reader.call_method0("done")?.is_truthy()? {
            return Ok(());
        }
        let result = reader.call_method0("take")?;
        (result.get_item(0)?, result.get_item(1)?)
    };
    let jobs = view.getattr("_prefetch_jobs")?;
    if jobs.call_method1("get", (job.call_method1("get", ("page",))?,))?.is(job) {
        jobs.call_method1("pop", (job.get_item("page")?,))?;
    } else {
        view.setattr("_vector_refine_process", py.None())?;
        view.setattr("_vector_refine_job", py.None())?;
        view.getattr("_render_preparation_timer")?.call_method0("start")?;
    }
    if job.contains("started")? {
        let started: f64 = job.get_item("started")?.extract()?;
        view.getattr("_prefetch_metrics")?.set_item("scene_prepare_ms", (perf_counter.call0()?.extract::<f64>()? - started) * 1000.0)?;
    }
    if job.call_method1("get", ("speculative",))?.is_truthy()? {
        return finish_prefetch(view, job, &scene, vector_page, scene_cost);
    }
    install_result(view, job, &stage, &scene, &failure, vector_page)?;
    if !stage.is_none() {
        stage.call_method0("close")?;
    }
    // Let a crop that still covers the viewport draw before replacing its margin.
    let kwargs = PyDict::new(py);
    kwargs.set_item("guard", false)?;
    view.call_method("_schedule_vector_refine", (), Some(&kwargs))?;
    view.call_method0("_schedule_page_prefetch")?;
    Ok(())
}

pub(super) fn register(module: &Bound<'_, PyModule>) -> PyResult<()> {
    module.add_function(wrap_pyfunction!(reader_schedule_vector_refine, module)?)?;
    module.add_function(wrap_pyfunction!(reader_refresh_next_vector_page, module)?)?;
    module.add_function(wrap_pyfunction!(reader_stop_vector_worker, module)?)?;
    module.add_function(wrap_pyfunction!(reader_poll_vector_worker, module)?)?;
    module.add_function(wrap_pyfunction!(reader_poll_vector_job, module)?)?;
    module.add_function(wrap_pyfunction!(reader_get_vector_page, module)?)?;
    module.add_function(wrap_pyfunction!(reader_refresh_vector_page, module)?)?;
    module.add_function(wrap_pyfunction!(reader_viewport_scene_covers, module)?)?;
    module.add_function(wrap_pyfunction!(reader_display_scene, module)?)?;
    module.add_function(wrap_pyfunction!(reader_image_refinement_pending, module)?)?;
    module.add_function(wrap_pyfunction!(reader_finish_failed_refine, module)?)?;
    module.add_function(wrap_pyfunction!(reader_update_preparation, module)?)?;
    module.add_function(wrap_pyfunction!(reader_finish_initial_frame, module)?)?;
    Ok(())
}

#[pyfunction]
fn reader_get_vector_page<'py>(view: &Object<'py>, document: &Object<'py>, page: &Object<'py>) -> PyResult<Object<'py>> {
    let py = view.py();
    let scale = view.call_method0("_vector_raster_scale")?;
    let kwargs = PyDict::new(py);
    kwargs.set_item("memory_only", true)?;
    let mut cached = document.call_method("cached_gpu_vector_page", (page, &scale), Some(&kwargs))?;
    if cached.is_none() && scale.gt(1.0)? {
        cached = document.call_method("cached_gpu_vector_page", (page, 1.0), Some(&kwargs))?;
    }
    let generation = document.getattr("render_generation")?;
    if !cached.is_none() {
        let prepared = view.getattr("_prefetch_ready")?.call_method1("pop", (page, py.None()))?;
        if !prepared.is_none() && prepared.eq((&generation, cached.as_ptr() as usize))? {
            let metrics = view.getattr("_prefetch_metrics")?;
            metrics.set_item("prefetch_hit", metrics.get_item("prefetch_hit")?.extract::<usize>()? + 1)?;
        }
        return Ok(cached);
    }
    let failure = view.getattr("_prefetch_failures")?.call_method1("get", (page,))?;
    if !failure.is_none() && failure.get_item(0)?.eq(generation)? && failure.get_item(1)?.eq(&scale)? { return failure.get_item(2); }
    let kwargs = PyDict::new(py);
    kwargs.set_item("reason", "GPU scene awaiting first frame")?;
    kwargs.set_item("features", ("deferred-scene",))?;
    kwargs.set_item("raster_scale", scale)?;
    py.import("pdfeditor.gpu_raster")?.call_method("VectorPage", (false,), Some(&kwargs))
}

#[pyfunction]
fn reader_refresh_vector_page<'py>(view: &Object<'py>, page: &Object<'py>) -> PyResult<Object<'py>> {
    let scenes = view.getattr("_vector_pages")?;
    let scene = scenes.call_method1("get", (page,))?;
    let document = view.getattr("_document")?;
    if document.is_none()
        || scene.is_none() || !scene.getattr("supported")?.is_truthy()?
        || !scene.getattr("features")?.contains("image-downsample")? { return Ok(scene); }
    let target = view.call_method0("_vector_raster_scale")?;
    if scene.getattr("raster_scale")?.ge(&target)? { return Ok(scene); }
    let kwargs = PyDict::new(view.py());
    kwargs.set_item("timeout_seconds", view.call_method0("_gpu_scene_timeout_seconds")?)?;
    let refreshed = document.call_method("gpu_vector_page", (page, target), Some(&kwargs))?;
    let supported = refreshed.getattr("supported")?;
    if !supported.is_truthy()? && refreshed.getattr("reason")?.eq("GPU scene time budget exceeded")? { return Ok(scene); }
    if !refreshed.is(&scene) {
        let kwargs = PyDict::new(view.py());
        kwargs.set_item("preserve_overview", supported)?;
        view.call_method("_discard_native_vector_page", (page,), Some(&kwargs))?;
    }
    scenes.set_item(page, &refreshed)?;
    Ok(refreshed)
}

#[pyfunction]
fn reader_viewport_scene_covers(view: &Object<'_>, page: &Object<'_>, scene: &Object<'_>, guard: bool) -> PyResult<bool> {
    let coverage = scene.getattr_opt("viewport")?;
    let kwargs = PyDict::new(view.py());
    kwargs.set_item("guard", guard)?;
    let visible = view.call_method("_gpu_visible_region", (page,), Some(&kwargs))?;
    let Some(coverage) = coverage.filter(|coverage| !coverage.is_none()) else { return Ok(false); };
    if visible.is_none() { return Ok(false); }
    let [l, t, r, b]: [f64; 4] = coverage.extract()?;
    let [vl, vt, vr, vb]: [f64; 4] = visible.extract()?;
    Ok(l <= vl + 1e-6 && t <= vt + 1e-6 && r >= vr - 1e-6 && b >= vb - 1e-6)
}

#[pyfunction]
fn reader_display_scene<'py>(view: &Object<'py>, page: &Object<'py>) -> PyResult<Object<'py>> {
    let detail = view.getattr("_vector_viewport_pages")?.call_method1("get", (page,))?;
    if !detail.is_none() && view.call_method1("_viewport_scene_covers", (page, &detail))?.is_truthy()? { return Ok(detail); }
    view.getattr("_vector_pages")?.call_method1("get", (page,))
}

#[pyfunction]
fn reader_image_refinement_pending(view: &Object<'_>, page: &Object<'_>, scene: &Object<'_>) -> PyResult<bool> {
    if !scene.getattr("features")?.contains("image-downsample")?
        || scene.getattr("raster_scale")?.ge(view.call_method0("_vector_raster_scale")?)? { return Ok(false); }
    if view.getattr("_vector_refine_pages")?.contains(page)? { return Ok(true); }
    let job = view.getattr("_vector_refine_job")?;
    let document = view.getattr("_document")?;
    Ok(job.is_truthy()? && job.get_item("document")?.is(&document)
        && job.get_item("generation")?.eq(document.getattr("render_generation")?)?
        && job.get_item("page")?.eq(page)? && !job.call_method1("get", ("speculative",))?.is_truthy()?
        && job.get_item("scale")?.eq(view.call_method0("_vector_raster_scale")?)?)
}

#[pyfunction]
fn reader_finish_failed_refine(view: &Object<'_>, page: &Object<'_>, reason: &Object<'_>, pending: &Object<'_>) -> PyResult<()> {
    let scenes = view.getattr("_vector_pages")?;
    let previous = scenes.call_method1("get", (page,))?;
    if !previous.is_none() && previous.getattr("supported")?.is_truthy()? { return Ok(()); }
    let reason = if !reason.is_truthy()? { "GPU scene preparation failed".to_owned() }
        else if pending.contains(reason)? { format!("GPU scene preparation failed: {}", reason.str()?) }
        else { reason.extract::<String>()? };
    let kwargs = PyDict::new(view.py());
    kwargs.set_item("reason", reason.chars().take(1024).collect::<String>())?;
    let failure = view.py().import("pdfeditor.gpu_raster")?.call_method("VectorPage", (false,), Some(&kwargs))?;
    scenes.set_item(page, failure)?;
    view.call_method0("_schedule_refine")?;
    view.call_method0("viewport")?.call_method0("update")?;
    Ok(())
}

#[pyfunction]
fn reader_update_preparation(view: &Object<'_>, pending: &Object<'_>) -> PyResult<()> {
    let page = view.getattr("_gpu_preparation_page")?;
    let mut preparing = false;
    let mut clear = true;
    if !page.is_none() && view.getattr("_d2d_requested")?.is_truthy()? && !view.getattr("_document")?.is_none() {
        let scene = view.call_method1("_display_vector_scene", (&page,))?;
        if !scene.is_none() {
            if scene.getattr("supported")?.is_truthy()? {
                let waiting = view.getattr("_d2d_hardware_requested")?.is_truthy()?
                    && !view.getattr("_gpu_presented_pages")?.contains(&page)?
                    && (view.getattr("_d2d_surface")?.is_none() || view.getattr("render_device")?.eq("gpu")?);
                preparing = waiting && view.call_method0("isVisible")?.is_truthy()?;
                clear = !waiting;
            } else if pending.contains(scene.getattr("reason")?)? {
                clear = false;
                if view.call_method0("isVisible")?.is_truthy()? {
                    preparing = !view.call_method1("_cpu_tiles_needed", (page, scene))?.is_truthy()?;
                }
            }
        }
    }
    if clear { view.setattr("_gpu_preparation_page", view.py().None())?; }
    if view.getattr("_render_preparing")?.ne(preparing)? {
        view.setattr("_render_preparing", preparing)?;
        view.getattr("render_preparation_changed")?.call_method1("emit", (preparing,))?;
    }
    Ok(())
}

#[pyfunction]
fn reader_finish_initial_frame(view: &Object<'_>) -> PyResult<()> {
    view.call_method0("_record_first_page_frame")?;
    if view.getattr_opt("_gpu_initial_frame_pending")?.map(|v| v.is_truthy()).transpose()?.unwrap_or(false) {
        view.setattr("_gpu_initial_frame_pending", false)?;
        if view.getattr("_d2d_requested")?.is_truthy()? { view.call_method1("_schedule_vector_refine", (0,))?; }
    }
    Ok(())
}
