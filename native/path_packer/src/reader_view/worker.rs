use pyo3::exceptions::PyException;
use pyo3::prelude::*;
use pyo3::types::{PyBytes, PyDict, PyList, PyTuple};

use super::ffi;
use crate::gpu_surface::GpuSurface;

type Object<'py> = Bound<'py, PyAny>;

struct Job<'py> {
    document: Object<'py>,
    page: Object<'py>,
    scale: Object<'py>,
    region: Object<'py>,
    directory: Object<'py>,
    result: Object<'py>,
    stage: Object<'py>,
    cache_key: Object<'py>,
    speculative: bool,
}

fn remove_directory(directory: &Object<'_>) -> PyResult<()> {
    let py = directory.py();
    let kwargs = PyDict::new(py);
    kwargs.set_item("ignore_errors", true)?;
    py.import("shutil")?.call_method("rmtree", (directory,), Some(&kwargs))?;
    Ok(())
}

fn close_stage(stage: &Object<'_>, directory: &Object<'_>) -> PyResult<()> {
    let kwargs = PyDict::new(stage.py());
    kwargs.set_item("cleanup", directory)?;
    stage.call_method("close", (), Some(&kwargs))?;
    Ok(())
}

fn append_options(list: &Bound<'_, PyList>, options: &[&str]) -> PyResult<()> {
    for &option in options { list.append(option)?; }
    Ok(())
}

impl<'py> Job<'py> {
    fn launch(&mut self, view: &Object<'py>, settings: &Object<'py>, limit: f64) -> PyResult<Object<'py>> {
        let py = view.py();
        let os = py.import("os")?;
        let path = os.getattr("path")?;
        let environ = os.getattr("environ")?;
        let paths = py.import("pdfeditor.paths")?;
        let snapshot = path.call_method1("join", (&self.directory, "page.pdf"))?;
        let worker_page = self.document.call_method1("write_gpu_page_snapshot", (&self.page, &snapshot))?;
        let kwargs = PyDict::new(py);
        kwargs.set_item("disk_cache", self.document.getattr("disk_render_cache")?)?;
        let command = paths.call_method("gpu_scene_worker_command", (), Some(&kwargs))?;
        let bridge = command.contains("--bridge")?;
        let arguments = PyList::empty(py);
        arguments.append(snapshot)?;
        arguments.append(&self.result)?;
        arguments.append("--scale")?;
        arguments.append(self.scale.str()?)?;
        arguments.append("--page")?;
        arguments.append(worker_page.str()?)?;
        arguments.append("--timeout")?;
        arguments.append(limit.into_pyobject(py)?.str()?)?;
        let surface = view.getattr("_d2d_surface")?;
        if bridge && !surface.is_none() && ffi::supports_packed_images(&surface)? {
            arguments.append("--pack-images")?;
            let early = environ.call_method1("get", ("LEAFLET_GPU_EARLY_UPLOAD",))?;
            let base = view.getattr("_vector_pages")?.call_method1("get", (&self.page,))?;
            let large_crop = !self.region.is_none() && !base.is_none()
                && base.getattr("command_count")?.ge(8192)?
                && ffi::is_hardware_surface(&surface)?;
            let explicit_base = self.region.is_none() && self.scale.eq(1.0)? && early.eq("1")?;
            if !self.speculative && (explicit_base || (large_crop && early.ne("0")?)) {
                self.stage = if surface.is_instance_of::<GpuSurface>() {
                    surface.call_method1("begin_staged_upload", (&self.result,))?
                } else {
                    py.import("pdfeditor.gpu_scene_stage")?.getattr("StagedUpload")?
                        .call_method1("start", (&surface, &self.result))?
                };
                if !self.stage.is_none() { arguments.append("--stream-resources")?; }
            }
        }
        if self.speculative {
            append_options(&arguments, &["--transfer-workers", "1", "--prepare-workers", "1"])?;
            if bridge { arguments.append("--background")?; }
        }
        if !self.region.is_none() {
            arguments.append("--viewport")?;
            for coordinate in self.region.try_iter()? { arguments.append(coordinate?.str()?)?; }
        } else {
            self.cache_key = self.document.call_method1("gpu_scene_disk_cache_key", (&self.page, &self.scale))?;
        }
        if self.cache_key.is_truthy()? {
            arguments.append("--disk-cache-key")?;
            arguments.append(&self.cache_key)?;
        }
        let raster = py.import("pdfeditor.gpu_raster")?;
        let mut base = view.getattr("_vector_pages")?.call_method1("get", (&self.page,))?;
        if self.speculative && base.is_none() {
            let kwargs = PyDict::new(py);
            kwargs.set_item("memory_only", true)?;
            base = self.document.call_method("cached_gpu_vector_page", (&self.page, 1.0), Some(&kwargs))?;
        }
        if self.region.is_none() && raster.call_method1("can_refine_images", (&base,))?.is_truthy()?
            && base.getattr("raster_scale")?.lt(&self.scale)?
        {
            let recipe = path.call_method1("join", (&self.directory, "base.pickle"))?;
            write_base_recipe(&base, &recipe, &raster.getattr("VectorImage")?)?;
            arguments.append("--base-scene")?;
            arguments.append(recipe)?;
        }
        let merge = environ.call_method1("get", ("SPDF_GPU_AGGRESSIVE_BAND_MERGE", ""))?.call_method0("lower")?;
        if matches!(merge.extract::<String>()?.as_str(), "1" | "true" | "yes" | "on") {
            arguments.append("--aggressive-band-merge")?;
        }
        let development = !paths.call_method0("is_frozen")?.is_truthy()?;
        let worker_limit = if bridge { settings.call_method0("render_worker_limit")? } else { py.None().into_bound(py) };
        let environment = if development || !worker_limit.is_none() {
            py.import("builtins")?.getattr("dict")?.call1((&environ,))?
        } else { py.None().into_bound(py) };
        if !worker_limit.is_none() {
            let configured: String = environment.call_method1("get", ("LEAFLET_PREPARE_WORKERS", ""))?.extract()?;
            if !matches!(configured.as_bytes(), [b'1'..=b'8']) {
                environment.set_item("LEAFLET_PREPARE_WORKERS", worker_limit.str()?)?;
            }
        }
        let cwd = if development {
            let cwd = paths.call_method0("resource")?;
            let previous: String = environment.call_method1("get", ("PYTHONPATH", ""))?.extract()?;
            if previous.is_empty() {
                environment.set_item("PYTHONPATH", &cwd)?;
            } else {
                environment.set_item("PYTHONPATH", format!("{}{}{previous}", cwd.str()?, os.getattr("pathsep")?.str()?))?;
            }
            cwd
        } else { py.None().into_bound(py) };
        let args = PyList::new(py, command.try_iter()?.collect::<PyResult<Vec<_>>>()?)?;
        args.call_method1("extend", (arguments,))?;
        let kwargs = PyDict::new(py);
        kwargs.set_item("cwd", cwd)?;
        kwargs.set_item("env", environment)?;
        if bridge && environ.call_method1("get", ("MUPDF_MT",))?.ne("0")?
            && environ.call_method1("get", ("LEAFLET_SCENE_SERVICE", "1"))?.ne("0")?
        {
            kwargs.set_item("cleanup_directory", &self.directory)?;
            return py.import("pdfeditor.native_scene_service")?.call_method("start_scene_job", (args,), Some(&kwargs));
        }
        let subprocess = py.import("subprocess")?;
        let devnull = subprocess.getattr("DEVNULL")?;
        for name in ["stdin", "stdout", "stderr"] { kwargs.set_item(name, &devnull)?; }
        let no_window = subprocess.getattr_opt("CREATE_NO_WINDOW")?.map(|v| v.extract::<u32>()).transpose()?.unwrap_or(0);
        let priority = if self.speculative {
            subprocess.getattr_opt("BELOW_NORMAL_PRIORITY_CLASS")?.map(|v| v.extract::<u32>()).transpose()?.unwrap_or(0)
        } else { 0 };
        kwargs.set_item("creationflags", no_window | priority)?;
        subprocess.call_method("Popen", (args,), Some(&kwargs))
    }
}

fn write_base_recipe(base: &Object<'_>, path: &Object<'_>, image_type: &Object<'_>) -> PyResult<()> {
    let py = base.py();
    let replace = py.import("dataclasses")?.getattr("replace")?;
    let image_kwargs = PyDict::new(py);
    image_kwargs.set_item("pixels", PyBytes::new(py, b""))?;
    let mut items = Vec::new();
    for item in base.getattr("items")?.try_iter()? {
        let item = item?;
        if item.is_instance(image_type)? {
            items.push(replace.call((item,), Some(&image_kwargs))?);
        } else { items.push(item); }
    }
    let kwargs = PyDict::new(py);
    kwargs.set_item("items", PyTuple::new(py, items)?)?;
    let recipe = replace.call((base,), Some(&kwargs))?;
    let pickle = py.import("pickle")?;
    let kwargs = PyDict::new(py);
    kwargs.set_item("protocol", pickle.getattr("HIGHEST_PROTOCOL")?)?;
    let stream = py.import("builtins")?.call_method1("open", (path, "wb"))?;
    let result = pickle.call_method("dump", (recipe, &stream), Some(&kwargs));
    let closed = stream.call_method0("close");
    result?;
    closed?;
    Ok(())
}

#[pyfunction]
fn reader_start_vector_worker<'py>(view: &Object<'py>, page: &Object<'py>, speculative: bool, scale: &Object<'py>,
                                  settings: &Object<'py>, prepare_timeout: f64, worker_timeout: f64) -> PyResult<()> {
    let py = view.py();
    let document = view.getattr("_document")?;
    if document.is_none() || (!speculative && !view.getattr("_vector_refine_process")?.is_none()) { return Ok(()); }
    if speculative {
        if view.getattr("_prefetch_jobs")?.contains(page)? || !view.call_method0("_prefetch_worker_room")?.is_truthy()? { return Ok(()); }
    } else { view.call_method1("_cancel_prefetch_worker", (page,))?; }
    let time = py.import("time")?;
    let started = time.call_method0("perf_counter")?;
    let scale = if scale.is_none() { view.getattr("_vector_refine_scale")? } else { scale.clone() };
    let generation = document.getattr_opt("render_generation")?.unwrap_or(0_i32.into_pyobject(py)?.into_any());
    let region = if scale.ge(4)? && !speculative {
        let kwargs = PyDict::new(py);
        kwargs.set_item("padded", true)?;
        view.call_method("_gpu_visible_region", (page,), Some(&kwargs))?
    } else { py.None().into_bound(py) };
    if !speculative {
        let attempts = view.getattr("_vector_refine_attempted")?;
        if attempts.len()? >= 512 { attempts.call_method0("clear")?; }
        if region.is_none() {
            attempts.call_method1("add", ((&generation, page, &scale),))?;
        } else {
            attempts.call_method1("add", ((&generation, page, &scale, &region),))?;
        }
    }
    let kwargs = PyDict::new(py);
    kwargs.set_item("prefix", "spdf-gpu-scene-")?;
    let directory = py.import("tempfile")?.call_method("mkdtemp", (), Some(&kwargs))?;
    let result = py.import("os")?.getattr("path")?.call_method1("join", (&directory, "scene.pickle"))?;
    let mut job = Job { document, page: page.clone(), scale, region, directory, result,
                        stage: py.None().into_bound(py), cache_key: py.None().into_bound(py), speculative };
    let process = match job.launch(view, settings, prepare_timeout) {
        Ok(process) => process,
        Err(error) if error.is_instance_of::<PyException>(py) => {
            if job.stage.is_none() { remove_directory(&job.directory)?; }
            else { close_stage(&job.stage, &job.directory)?; }
            if speculative { view.call_method0("_schedule_page_prefetch")?; }
            else {
                let message = error.value(py).str()?;
                if job.region.is_none() {
                    view.call_method1("_finish_failed_vector_refine", (page, format!("GPU scene worker could not start: {message}")))?;
                }
                view.getattr("render_failed")?.call_method1("emit", (message,))?;
                view.call_method0("viewport")?.call_method0("update")?;
            }
            if view.getattr("_vector_refine_pages")?.is_truthy()? {
                view.getattr("_vector_refine_timer")?.call_method1("start", (0,))?;
            }
            return Ok(());
        }
        Err(error) => return Err(error),
    };
    let state = PyDict::new(py);
    for (name, value) in [("document", job.document), ("generation", generation), ("page", job.page),
        ("scale", job.scale), ("directory", job.directory), ("viewport", job.region), ("result", job.result),
        ("gpu_stage", job.stage), ("disk_cache_key", job.cache_key), ("started", started)]
    { state.set_item(name, value)?; }
    state.set_item("speculative", speculative)?;
    state.set_item("deadline", time.call_method0("monotonic")?.extract::<f64>()? + worker_timeout)?;
    if speculative {
        state.set_item("process", process)?;
        state.set_item("reservation", super::prefetch::PREFETCH_WORKER_RESERVE)?;
        view.getattr("_prefetch_jobs")?.set_item(page, state)?;
        view.call_method1("_schedule_page_prefetch", (15,))?;
    } else {
        view.setattr("_vector_refine_process", process)?;
        view.setattr("_vector_refine_job", state)?;
        view.getattr("_render_preparation_timer")?.call_method0("start")?;
    }
    view.getattr("_vector_refine_poll_timer")?.call_method1("start", (10,))?;
    Ok(())
}

#[pyfunction]
fn reader_dispose_vector_job(process: &Object<'_>, job: &Object<'_>) -> PyResult<()> {
    let py = job.py();
    let stage = if job.is_none() { py.None().into_bound(py) } else { job.call_method1("get", ("gpu_stage",))? };
    if !stage.is_none() { stage.call_method0("seal")?; }
    if !job.is_none() {
        let reader = job.call_method1("get", ("result_reader",))?;
        if !reader.is_none() {
            reader.call_method0("cancel")?;
            if !stage.is_none() { stage.call_method0("close")?; }
            return Ok(());
        }
    }
    if !process.is_none() && process.call_method0("poll")?.is_none() {
        let timeout = py.import("subprocess")?.getattr("TimeoutExpired")?;
        let kwargs = PyDict::new(py);
        kwargs.set_item("timeout", 0.2)?;
        process.call_method0("terminate")?;
        if let Err(error) = process.call_method("wait", (), Some(&kwargs)) {
            if !error.matches(py, &timeout)? { return Err(error); }
            process.call_method0("kill")?;
            if let Err(error) = process.call_method("wait", (), Some(&kwargs)) {
                if !error.matches(py, &timeout)? { return Err(error); }
            }
        }
    }
    if !stage.is_none() { close_stage(&stage, &job.get_item("directory")?)?; }
    else if !job.is_none() { remove_directory(&job.get_item("directory")?)?; }
    Ok(())
}

pub(super) fn register(module: &Bound<'_, PyModule>) -> PyResult<()> {
    module.add_function(wrap_pyfunction!(reader_start_vector_worker, module)?)?;
    module.add_function(wrap_pyfunction!(reader_dispose_vector_job, module)?)?;
    Ok(())
}
