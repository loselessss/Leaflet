use pyo3::exceptions::{PyIndexError, PyValueError};
use pyo3::prelude::*;
use pyo3::types::{PyBytes, PyDict, PyList, PySet, PyTuple};
use std::collections::HashSet;

use super::ffi;
use crate::gpu_surface::GpuScene;

type Object<'py> = Bound<'py, PyAny>;

#[derive(Clone, Copy, PartialEq, Eq)]
enum Kind {
    ClipPush, ClipStroke, ClipPop, GroupPush, GroupPop, MaskBegin, MaskEnd,
    Image, Linear, Radial, Path,
}

#[derive(Clone, Copy)]
enum Clip {
    Group, Axis, Path,
}

impl Clip {
    fn push(self) -> &'static str {
        match self {
            Self::Group => "clip_group_push", Self::Axis => "rect_clip_push", Self::Path => "clip_push",
        }
    }

    fn pop(self) -> &'static str {
        match self {
            Self::Group => "clip_group_pop", Self::Axis => "rect_clip_pop", Self::Path => "clip_pop",
        }
    }
}

struct Item<'py> {
    kind: Kind,
    data: Object<'py>,
    resource: Object<'py>,
}

struct Resources<'py> {
    surface: Object<'py>,
    paths: Bound<'py, PyDict>,
    bitmaps: Bound<'py, PyDict>,
    styles: Bound<'py, PyDict>,
    owned: Bound<'py, PySet>,
}

impl<'py> Resources<'py> {
    fn create_path(&self, commands: &Object<'py>, even_odd: &Object<'py>) -> PyResult<Object<'py>> {
        let kwargs = PyDict::new(self.surface.py());
        kwargs.set_item("even_odd", even_odd)?;
        self.surface.call_method("create_path", (commands,), Some(&kwargs))
    }

    fn path(&self, commands: &Object<'py>, even_odd: &Object<'py>, stroke_clip: bool) -> PyResult<Object<'py>> {
        let identity = commands.getattr_opt("native_key")?.unwrap_or_else(|| commands.clone());
        let key = (&identity, even_odd);
        if let Some(path) = self.paths.get_item(key)? {
            return Ok(path);
        }
        let path = if stroke_clip {
            self.surface.call_method1("create_path", (commands,))?
        } else {
            self.create_path(commands, even_odd)?
        };
        self.paths.set_item(key, &path)?;
        self.owned.add(&path)?;
        Ok(path)
    }

    fn style(&self, spec: Object<'py>) -> PyResult<Object<'py>> {
        if spec.is_none() {
            return Ok(spec);
        }
        if let Some(style) = self.styles.get_item(&spec)? {
            return Ok(style);
        }
        let style = self.surface.call_method1("create_stroke_style", (&spec,))?;
        self.styles.set_item(spec, &style)?;
        self.owned.add(&style)?;
        Ok(style)
    }

    fn upload(&self, kind: Kind, item: &Object<'py>) -> PyResult<Object<'py>> {
        let py = item.py();
        let resource = match kind {
            Kind::ClipPop | Kind::GroupPush | Kind::GroupPop | Kind::MaskBegin | Kind::MaskEnd => {
                return Ok(py.None().into_bound(py));
            }
            Kind::Image => {
                let pixels = item.getattr("pixels")?;
                let (width, height, stride) = (item.getattr("width")?, item.getattr("height")?, item.getattr("stride")?);
                let key = (pixels.as_ptr() as usize, &width, &height, &stride);
                if let Some(bitmap) = self.bitmaps.get_item(key)? {
                    return Ok(bitmap);
                }
                let bitmap = ffi::create_bitmap_bgra(
                    &self.surface,
                    pixels.cast::<PyBytes>()?,
                    width.extract()?,
                    height.extract()?,
                    stride.extract()?,
                )?;
                self.bitmaps.set_item(key, &bitmap)?;
                bitmap
            }
            Kind::Linear | Kind::Radial => self.create_path(&item.getattr("commands")?, &item.getattr("even_odd")?)?,
            Kind::ClipStroke => {
                let even_odd = false.into_pyobject(py)?.to_owned().into_any();
                let path = self.path(&item.getattr("commands")?, &even_odd, true)?;
                let style = self.style(item.getattr("stroke_style")?)?;
                self.surface.call_method1("create_stroked_path", (path, item.getattr("stroke_width")?, style))?
            }
            _ => return self.path(&item.getattr("commands")?, &item.getattr("even_odd")?, false),
        };
        self.owned.add(&resource)?;
        Ok(resource)
    }
}

fn collect_items<'py>(scene: &Object<'py>, resources: &Resources<'py>) -> PyResult<Vec<Item<'py>>> {
    let module = scene.py().import("pdfeditor.gpu_raster")?;
    let types = [
        ("ClipPush", Kind::ClipPush), ("ClipStrokePush", Kind::ClipStroke), ("ClipPop", Kind::ClipPop),
        ("GroupPush", Kind::GroupPush), ("GroupPop", Kind::GroupPop), ("MaskBegin", Kind::MaskBegin),
        ("MaskEnd", Kind::MaskEnd), ("VectorImage", Kind::Image), ("VectorLinearGradient", Kind::Linear),
        ("VectorRadialGradient", Kind::Radial), ("VectorPath", Kind::Path),
    ].into_iter().map(|(name, kind)| Ok((module.getattr(name)?, kind)))
        .collect::<PyResult<Vec<_>>>()?;
    let mut items = Vec::new();
    for data in scene.getattr("drawables")?.try_iter()? {
        let data = data?;
        let mut detected = None;
        for (class, kind) in &types {
            if data.is_instance(class)? {
                detected = Some(*kind);
                break;
            }
        }
        let kind = detected.ok_or_else(|| PyValueError::new_err("unsupported Direct2D scene item"))?;
        let resource = resources.upload(kind, &data)?;
        items.push(Item { kind, data, resource });
    }
    Ok(items)
}

fn composite_clips(items: &[Item<'_>]) -> PyResult<(bool, HashSet<usize>)> {
    let mut composite = false;
    for item in items {
        if item.kind == Kind::MaskBegin || (item.kind == Kind::GroupPush && (
            item.data.getattr("blend_mode")?.is_truthy()? || item.data.getattr("knockout")?.is_truthy()?
            || !item.data.getattr("isolated")?.is_truthy()?
        )) {
            composite = true;
            break;
        }
    }
    let mut clips = HashSet::new();
    if composite {
        let mut open = Vec::new();
        for (index, item) in items.iter().enumerate() {
            match item.kind {
                Kind::ClipPush | Kind::ClipStroke => open.push(Some(index)),
                Kind::MaskBegin | Kind::GroupPush => {
                    // Only clips enclosing a target switch use a bitmap-backed group.
                    clips.extend(open.iter().copied().flatten());
                    if item.kind == Kind::MaskBegin {
                        open.push(None);
                    }
                }
                Kind::ClipPop => { open.pop(); }
                _ => {}
            }
        }
    }
    Ok((composite, clips))
}

fn draw_attributes<'py>(item: &Item<'py>, kind: &str, fields: &[&str], resource: bool) -> PyResult<Bound<'py, PyTuple>> {
    let py = item.data.py();
    let mut values = vec![kind.into_pyobject(py)?.into_any()];
    if resource {
        values.push(item.resource.clone());
    }
    for field in fields {
        values.push(item.data.getattr(field)?);
    }
    PyTuple::new(py, values)
}

fn groupable(item: &Item<'_>) -> PyResult<bool> {
    Ok(item.kind == Kind::Path && item.data.getattr("groupable")?.is_truthy()?
        && !item.data.getattr("transform")?.is_none() && item.data.getattr("stroke_argb")?.is_none())
}

fn build_draws<'py>(items: &[Item<'py>], resources: &Resources<'py>, axis_clip: &Object<'py>,
                    allow_axis: bool) -> PyResult<Bound<'py, PyTuple>> {
    let py = resources.surface.py();
    let none = py.None().into_bound(py);
    let (composite, composite_clips) = composite_clips(items)?;
    let mut clips = Vec::new();
    let mut draws = Vec::new();
    let mut index = 0;
    while index < items.len() {
        let item = &items[index];
        let resource = &item.resource;
        let data = &item.data;
        let draw = match item.kind {
            Kind::ClipPush | Kind::ClipStroke => {
                let mut rect = none.clone();
                let clip = if composite_clips.contains(&index) {
                    Clip::Group
                } else {
                    if allow_axis && item.kind == Kind::ClipPush {
                        rect = axis_clip.call1((data,))?;
                    }
                    if rect.is_none() { Clip::Path } else { Clip::Axis }
                };
                clips.push(clip);
                let mut values = vec![clip.push().into_pyobject(py)?.into_any(), resource.clone(), data.getattr("transform")?];
                if !rect.is_none() {
                    values.push(rect);
                }
                PyTuple::new(py, values)?
            }
            Kind::ClipPop => {
                let clip: Clip = clips.pop().ok_or_else(|| PyIndexError::new_err("clip stack is empty"))?;
                (clip.pop(), &none).into_pyobject(py)?
            }
            Kind::GroupPush if composite => draw_attributes(item, "composite_push", &["blend_mode", "opacity", "knockout", "isolated"], false)?,
            Kind::GroupPush => ("group_push", data.getattr("opacity")?).into_pyobject(py)?,
            Kind::GroupPop => (if composite { "composite_pop" } else { "group_pop" }, &none).into_pyobject(py)?,
            Kind::MaskBegin => draw_attributes(item, if composite { "composite_mask_begin" } else { "mask_begin" }, &["area", "luminosity", "background_argb"], false)?,
            Kind::MaskEnd => {
                clips.push(if composite { Clip::Group } else { Clip::Path });
                (if composite { "composite_mask_end" } else { "mask_end" }, data.getattr("transfer")?).into_pyobject(py)?
            }
            Kind::Image => draw_attributes(item, "image", &["opacity", "transform", "interpolate"], true)?,
            Kind::Linear => draw_attributes(item, "linear_gradient", &["start", "end", "stops", "transform"], true)?,
            Kind::Radial => draw_attributes(item, "radial_gradient", &["center", "origin", "radius", "stops", "transform"], true)?,
            Kind::Path => {
                let fill = data.getattr("fill_argb")?;
                let width = data.getattr("stroke_width")?;
                if !fill.is_none() && groupable(item)? {
                    let even_odd = data.getattr("even_odd")?;
                    let mut members = vec![(resource.clone(), data.getattr("transform")?)];
                    while let Some(next) = items.get(index + 1) {
                        if !groupable(next)? || next.data.getattr("fill_argb")?.ne(&fill)?
                            || next.data.getattr("even_odd")?.ne(&even_odd)?
                        {
                            break;
                        }
                        members.push((next.resource.clone(), next.data.getattr("transform")?));
                        index += 1;
                    }
                    let kwargs = PyDict::new(py);
                    kwargs.set_item("even_odd", even_odd)?;
                    let group = resources.surface.call_method("create_geometry_group", (PyList::new(py, members)?,), Some(&kwargs))?;
                    resources.owned.add(&group)?;
                    ("path", group, fill, &none, width, &none, &none).into_pyobject(py)?
                } else {
                    let style = resources.style(data.getattr("stroke_style")?)?;
                    ("path", resource, fill, data.getattr("stroke_argb")?, width, data.getattr("transform")?, style).into_pyobject(py)?
                }
            }
        };
        draws.push(draw);
        index += 1;
    }
    PyTuple::new(py, draws)
}

#[pyfunction]
fn reader_upload_vector_scene<'py>(view: &Object<'py>, page: &Object<'py>, scene: &Object<'py>,
                                   stage: &Object<'py>, d2d_scene: &Object<'py>,
                                   axis_clip: &Object<'py>) -> PyResult<Object<'py>> {
    let py = view.py();
    let none = py.None().into_bound(py);
    let cache = view.getattr("_d2d_vector_paths")?;
    let cached = cache.call_method1("get", (page,))?;
    let viewport = scene.getattr("viewport")?;
    let standby = view.getattr("_standby_gpu_scene")?;
    let reusable = if !standby.is_none() && standby.get_item(0)?.eq(page)? {
        let candidate = standby.get_item(1)?;
        let retained = candidate.get_item(3)?;
        if candidate.get_item(0)?.is(scene) && !retained.is_none() && !ffi::scene_is_closed(&retained)? {
            Some(candidate)
        } else { None }
    } else { None };
    if !cached.is_none() {
        let old_scene = cached.get_item(0)?;
        let retained = cached.get_item(3)?;
        if old_scene.is(scene) {
            let mut open = true;
            for path in cached.get_item(2)?.try_iter()? {
                if path?.getattr("closed")?.is_truthy()? {
                    open = false;
                    break;
                }
            }
            if open && (retained.is_none() || !ffi::scene_is_closed(&retained)?) {
                cache.call_method1("pop", (page,))?;
                cache.set_item(page, &cached)?;
                return cached.get_item(1);
            }
        }
        if reusable.is_some() { view.setattr("_standby_gpu_scene", &none)?; }
        if !old_scene.getattr("viewport")?.is_none() && viewport.is_none() && !retained.is_none()
            && old_scene.is(&view.getattr("_vector_viewport_pages")?.call_method1("get", (page,))?)
        {
            let kwargs = PyDict::new(py);
            kwargs.set_item("archive", true)?;
            view.call_method("_release_standby_gpu_scene", (), Some(&kwargs))?;
            view.setattr("_standby_gpu_scene", (page, &cached))?;
            cache.call_method1("pop", (page,))?;
            view.call_method0("_trim_nearby_native_pages")?;
        } else {
            view.call_method1("_close_native_vector_scene", (&cached,))?;
        }
    }
    if let Some(reusable) = reusable {
        if cached.is_none() { view.setattr("_standby_gpu_scene", &none)?; }
        cache.set_item(page, &reusable)?;
        return reusable.get_item(1);
    }
    let standby = view.getattr("_standby_gpu_scene")?;
    if !standby.is_none() && standby.get_item(0)?.eq(page)? {
        let cached = standby.get_item(1)?;
        if cached.get_item(0)?.is(scene) {
            view.setattr("_standby_gpu_scene", &none)?;
            cache.set_item(page, &cached)?;
            return cached.get_item(1);
        }
    }
    let surface = view.getattr("_d2d_surface")?;
    let sizes = view.getattr("_page_sizes")?;
    if scene.getattr("compiled_packet")?.is_truthy()? {
        let document = view.getattr("_document")?;
        let size = if sizes.contains(page)? { sizes.get_item(page)? } else { document.call_method1("page_size", (page,))? };
        let (width, height) = (size.get_item(0)?, size.get_item(1)?);
        let mut retained = if stage.is_truthy()? {
            stage.call_method1("create_scene", (scene, &width, &height))?
        } else {
            none.clone()
        };
        if retained.is_none() {
            if !stage.is_none() {
                return Ok(PyTuple::empty(py).into_any());
            }
            retained = ffi::create_rust_scene(&surface, scene, &width, &height)?;
        }
        if viewport.is_none() {
            if let Ok(sc) = retained.cast::<GpuScene>() {
                sc.borrow().configure_scratch_cache(py, &document, page.extract()?, scene.getattr("raster_scale")?.extract()?)?;
            } else if !d2d_scene.is_none() && retained.is_instance(d2d_scene)? {
                retained.call_method1("configure_scratch_cache", (document, page, scene.getattr("raster_scale")?))?;
            }
        }
        let draws = py.import("builtins")?.getattr("range")?.call1((scene.getattr("command_count")?,))?;
        cache.set_item(page, (scene, &draws, PyTuple::empty(py), retained))?;
        return Ok(draws);
    }
    let resources = Resources { surface, paths: PyDict::new(py), bitmaps: PyDict::new(py),
                                styles: PyDict::new(py), owned: PySet::empty(py)? };
    let items = collect_items(scene, &resources)?;
    let mode: String = view.getattr("_render_mode")?.extract()?;
    let draws = build_draws(&items, &resources, axis_clip, matches!(mode.as_str(), "auto" | "gpu"))?;
    let retained = if ffi::supports_retained_scenes(&resources.surface)? {
        let size = sizes.get_item(page)?;
        resources.surface.call_method1("create_scene", (size.get_item(0)?, size.get_item(1)?, &draws))?
    } else {
        none
    };
    cache.set_item(page, (scene, &draws, resources.owned, retained))?;
    Ok(draws.into_any())
}

pub(super) fn register(module: &Bound<'_, PyModule>) -> PyResult<()> {
    module.add_function(wrap_pyfunction!(reader_upload_vector_scene, module)?)?;
    module.add_function(wrap_pyfunction!(reader_discard_native_page, module)?)?;
    module.add_function(wrap_pyfunction!(reader_close_native_scene, module)?)?;
    module.add_function(wrap_pyfunction!(reader_release_standby, module)?)?;
    module.add_function(wrap_pyfunction!(reader_retain_overview, module)?)?;
    module.add_function(wrap_pyfunction!(reader_release_overview, module)?)?;
    module.add_function(wrap_pyfunction!(reader_clear_native_scenes, module)?)?;
    module.add_function(wrap_pyfunction!(reader_install_viewport_scene, module)?)?;
    module.add_function(wrap_pyfunction!(reader_draw_standby_scene, module)?)?;
    module.add_function(wrap_pyfunction!(reader_cached_gpu_preview, module)?)?;
    module.add_function(wrap_pyfunction!(reader_axis_aligned_clip_rect, module)?)?;
    Ok(())
}

#[pyfunction]
fn reader_discard_native_page(view: &Object<'_>, page: &Object<'_>, preserve: bool) -> PyResult<()> {
    let cached = view.getattr("_d2d_vector_paths")?.call_method1("pop", (page, view.py().None()))?;
    if !cached.is_none() {
        if preserve { view.call_method1("_retain_gpu_overview", (page, &cached))?; }
        view.call_method1("_close_native_vector_scene", (cached,))?;
    }
    Ok(())
}

#[pyfunction]
fn reader_close_native_scene(cached: &Object<'_>) -> PyResult<()> {
    let retained = cached.get_item(3)?;
    if !retained.is_none() { ffi::scene_close(&retained)?; }
    for resource in cached.get_item(2)?.try_iter()? { ffi::scene_close(&resource?)?; }
    Ok(())
}

#[pyfunction]
fn reader_release_standby(view: &Object<'_>, archive: bool) -> PyResult<()> {
    let standby = view.getattr("_standby_gpu_scene")?;
    if standby.is_none() { return Ok(()); }
    let cached = standby.get_item(1)?;
    view.setattr("_standby_gpu_scene", view.py().None())?;
    if archive {
        let scene = cached.get_item(0)?;
        let document = view.getattr("_document")?;
        if !scene.getattr("viewport")?.is_none() && !document.is_none()
            && view.getattr("_document_generation")?.eq(document.getattr("render_generation")?)?
        { document.call_method1("stash_gpu_viewport_scene", (standby.get_item(0)?, scene))?; }
    }
    view.call_method1("_close_native_vector_scene", (cached,))?;
    Ok(())
}

#[pyfunction]
fn reader_retain_overview(view: &Object<'_>, page: &Object<'_>, cached: &Object<'_>) -> PyResult<bool> {
    let surface = view.getattr("_d2d_surface")?;
    let retained = cached.get_item(3)?;
    let scene = cached.get_item(0)?;
    if surface.is_none() || retained.is_none() || !scene.getattr("viewport")?.is_none()
        || !scene.getattr("features")?.contains("rgb-transparency-approximation")?
        || !surface.call_method1("retain_scene_overview", (retained,))?.is_truthy()?
    { return Ok(false); }
    view.setattr("_gpu_overview_page", page)?;
    Ok(true)
}

#[pyfunction]
fn reader_release_overview(view: &Object<'_>) -> PyResult<()> {
    if !view.getattr("_gpu_overview_page")?.is_none() {
        view.setattr("_gpu_overview_page", view.py().None())?;
        let surface = view.getattr("_d2d_surface")?;
        if !surface.is_none() { surface.call_method0("retain_scene_overview")?; }
    }
    Ok(())
}

#[pyfunction]
fn reader_clear_native_scenes(view: &Object<'_>, archive: bool) -> PyResult<()> {
    let kwargs = PyDict::new(view.py());
    kwargs.set_item("archive", archive)?;
    view.call_method("_release_standby_gpu_scene", (), Some(&kwargs))?;
    view.call_method0("_release_gpu_overview")?;
    let cache = view.getattr("_d2d_vector_paths")?;
    for cached in cache.call_method0("values")?.try_iter()? { view.call_method1("_close_native_vector_scene", (cached?,))?; }
    cache.call_method0("clear")?;
    Ok(())
}

#[pyfunction]
fn reader_install_viewport_scene(view: &Object<'_>, page: &Object<'_>, scene: &Object<'_>,
                                 native: &Object<'_>, upload_cost: &Object<'_>) -> PyResult<()> {
    let py = view.py();
    let details = view.getattr("_vector_viewport_pages")?;
    let previous = details.call_method1("get", (page,))?;
    let cache = view.getattr("_d2d_vector_paths")?;
    let mut cached = cache.call_method1("pop", (page, py.None()))?;
    let within_budget = |scene: &Object<'_>| -> PyResult<bool> {
        upload_cost.call1((scene,))?.le(view.getattr("_native_retention_budget")?)
    };
    if !previous.is_none() && !previous.is(scene) {
        if !cached.is_none() && cached.get_item(0)?.is(&previous) && !cached.get_item(3)?.is_none() && within_budget(&previous)? {
            let kwargs = PyDict::new(py);
            kwargs.set_item("archive", true)?;
            view.call_method("_release_standby_gpu_scene", (), Some(&kwargs))?;
            view.setattr("_standby_gpu_scene", (page, cached))?;
            view.call_method0("_trim_nearby_native_pages")?;
            cached = py.None().into_bound(py);
        } else {
            view.getattr("_document")?.call_method1("stash_gpu_viewport_scene", (page, &previous))?;
        }
    }
    if !cached.is_none() && cached.get_item(0)?.getattr("viewport")?.is_none() && !cached.get_item(3)?.is_none() {
        view.call_method1("_retain_gpu_overview", (page, &cached))?;
        // The existing standby slot can keep both kinds of scene across a crop
        // transition. The same video-memory budget also governs whole pages.
        if view.getattr("_standby_gpu_scene")?.is_none() && within_budget(&cached.get_item(0)?)? {
            view.setattr("_standby_gpu_scene", (page, cached))?;
            view.call_method0("_trim_nearby_native_pages")?;
            cached = py.None().into_bound(py);
        }
    }
    if !cached.is_none() { view.call_method1("_close_native_vector_scene", (cached,))?; }
    details.set_item(page, scene)?;
    if !native.is_none() { cache.set_item(page, native)?; }
    Ok(())
}

#[pyfunction]
fn reader_draw_standby_scene<'py>(view: &Object<'py>, page: &Object<'py>) -> PyResult<Object<'py>> {
    let py = view.py();
    let none = py.None().into_bound(py);
    let standby = view.getattr("_standby_gpu_scene")?;
    if standby.is_none() || standby.get_item(0)?.ne(page)?
        || view.getattr("_zoom_animation_timer")?.call_method0("isActive")?.is_truthy()?
        || view.getattr("_document_generation")?.ne(view.getattr("_document")?.getattr("render_generation")?)?
    { return Ok(none); }
    let cached = standby.get_item(1)?;
    let scene = cached.get_item(0)?;
    let scale = view.call_method0("_vector_raster_scale")?;
    let active = view.getattr("_vector_viewport_pages")?.call_method1("get", (page,))?;
    let covers = |scene: &Object<'_>| -> PyResult<bool> { view.call_method1("_viewport_scene_covers", (page, scene))?.is_truthy() };
    if (!active.is_none() && active.getattr("raster_scale")?.ge(&scale)? && covers(&active)?)
        || scene.getattr("raster_scale")?.lt(&scale)? || !covers(&scene)?
    { return Ok(none); }
    let transform = view.call_method1("_retained_page_transform", (page,))?;
    if !ffi::draw_sharp_scene(&view.getattr("_d2d_surface")?, &cached.get_item(3)?, &transform)? {
        return Ok(none);
    }
    view.setattr("_standby_gpu_scene", none)?;
    let kwargs = PyDict::new(py);
    kwargs.set_item("native", cached)?;
    view.call_method("_install_viewport_scene", (page, &scene), Some(&kwargs))?;
    let pages = view.getattr("_vector_refine_pages")?;
    if pages.contains(page)? {
        pages.call_method1("remove", (page,))?;
        view.getattr("_render_preparation_timer")?.call_method0("start")?;
    }
    Ok(scene)
}

#[pyfunction]
fn reader_cached_gpu_preview(view: &Object<'_>, page: &Object<'_>) -> PyResult<bool> {
    let transform = view.call_method1("_retained_page_transform", (page,))?;
    let surface = view.getattr("_d2d_surface")?;
    let standby = view.getattr("_standby_gpu_scene")?;
    let cached = view.getattr("_d2d_vector_paths")?.call_method1("get", (page,))?;
    let mut candidates = vec![cached];
    if standby.is_truthy()? && standby.get_item(0)?.eq(page)? { candidates.push(standby.get_item(1)?); }
    for cached in candidates {
        if cached.is_none() || cached.get_item(3)?.is_none() { continue; }
        let scene = cached.get_item(0)?;
        if !scene.getattr("viewport")?.is_none() && !view.call_method1("_viewport_scene_covers", (page, scene))?.is_truthy()? { continue; }
        if ffi::draw_scene_preview(&surface, Some(&cached.get_item(3)?), &transform)? { return Ok(true); }
    }
    Ok(view.getattr("_gpu_overview_page")?.eq(page)?
        && ffi::draw_scene_preview(&surface, None, &transform)?)
}

#[pyfunction]
fn reader_axis_aligned_clip_rect(item: &Object<'_>) -> PyResult<Option<(f64, f64, f64, f64)>> {
    let transform = item.getattr("transform")?;
    if !transform.is_none() && (transform.get_item(1)?.extract::<f64>()?.abs() > 1e-8
        || transform.get_item(2)?.extract::<f64>()?.abs() > 1e-8) { return Ok(None); }
    let mut points = Vec::with_capacity(5);
    for command in item.getattr("commands")?.try_iter()? {
        let command = command?;
        let kind: String = command.get_item(0)?.extract()?;
        if matches!(kind.as_str(), "move" | "line") && command.len()? == 3 {
            points.push((command.get_item(1)?.extract::<f64>()?, command.get_item(2)?.extract::<f64>()?));
            if points.len() > 5 { return Ok(None); }
        } else if kind != "close" { return Ok(None); }
    }
    if points.len() == 5 && points.first() == points.last() { points.pop(); }
    if points.len() != 4 { return Ok(None); }
    let mut xs = Vec::with_capacity(2);
    let mut ys = Vec::with_capacity(2);
    for (index, &(x, y)) in points.iter().enumerate() {
        if !x.is_finite() || !y.is_finite() || points[..index].contains(&(x, y)) { return Ok(None); }
        if !xs.contains(&x) { xs.push(x); }
        if !ys.contains(&y) { ys.push(y); }
        let (next_x, next_y) = points[(index + 1) % 4];
        if x != next_x && y != next_y { return Ok(None); }
    }
    if xs.len() != 2 || ys.len() != 2 { return Ok(None); }
    Ok(Some((xs[0].min(xs[1]), ys[0].min(ys[1]), xs[0].max(xs[1]), ys[0].max(ys[1]))))
}
