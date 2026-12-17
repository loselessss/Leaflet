use pyo3::prelude::*;
use pyo3::types::{PyDict, PyList, PyTuple};
use std::time::Instant;

use super::ffi;

type Object<'py> = Bound<'py, PyAny>;

#[derive(Clone, Copy, PartialEq)]
enum RasterDevice {
    Cpu,
    Gpu,
    Mixed,
}

impl RasterDevice {
    fn label(self) -> &'static str {
        match self {
            Self::Cpu => "CPU",
            Self::Gpu => "GPU",
            Self::Mixed => "CPU+GPU",
        }
    }
}

fn set_page_transform(view: &Object<'_>, page: &Object<'_>) -> PyResult<()> {
    let transform = view.getattr("_page_transforms")?.get_item(page)?;
    view.call_method1("_set_page_transform", (transform,))?;
    Ok(())
}

fn rect_edges<'py>(rect: &Object<'py>) -> PyResult<[Object<'py>; 4]> {
    Ok([
        rect.call_method0("left")?,
        rect.call_method0("top")?,
        rect.call_method0("right")?,
        rect.call_method0("bottom")?,
    ])
}

struct Frame<'py> {
    view: Object<'py>,
    surface: Object<'py>,
    cpu_preview: Object<'py>,
    waiting: Object<'py>,
    cpu_features: Object<'py>,
    measured_scenes: Vec<Object<'py>>,
}

impl<'py> Frame<'py> {
    fn draw_page(&mut self, page: &Object<'py>, exposed: &Object<'py>) -> PyResult<Option<RasterDevice>> {
        set_page_transform(&self.view, page)?;
        let standby = self.view.call_method1("_draw_standby_gpu_scene", (page,))?;
        let scene = if standby.is_none() {
            self.view.call_method1("_display_vector_scene", (page,))?
        } else {
            standby.clone()
        };
        if !scene.is_none() && scene.getattr("supported")?.is_truthy()? {
            if standby.is_none() {
                let result = self.view.call_method1("_draw_vector_page", (page, &scene))?;
                if result.is(&self.cpu_preview) {
                    return Ok(Some(RasterDevice::Cpu));
                }
                if result.is(&self.waiting) {
                    return Ok(None);
                }
                if !result.is_none() {
                    self.measured_scenes.push(result);
                }
            }
            let features = scene.getattr("features")?;
            return if self.cpu_features.call_method1("isdisjoint", (features,))?.is_truthy()? {
                Ok(Some(RasterDevice::Gpu))
            } else {
                Ok(Some(RasterDevice::Mixed))
            };
        }

        let cpu_needed = self.view.call_method1("_cpu_tiles_needed", (page, &scene))?.is_truthy()?;
        let mut device = None;
        if cpu_needed || self.view.call_method1("_allow_initial_cpu_preview", (page,))?.is_truthy()? {
            let kwargs = PyDict::new(self.view.py());
            kwargs.set_item("required", cpu_needed)?;
            let result = self.view.call_method("_draw_gpu_page_preview", (page,), Some(&kwargs))?;
            if result.is(&self.cpu_preview) {
                device = Some(RasterDevice::Cpu);
            }
        } else {
            self.view.call_method1("_draw_initial_page_without_preview", (page,))?;
        }
        if cpu_needed {
            self.view.call_method1("_draw_gpu_tiles", (page, exposed))?;
        }
        Ok(device)
    }

    fn night_page(&self, page: &Object<'py>, width: Object<'py>, height: Object<'py>) -> PyResult<Option<Object<'py>>> {
        let preview = self.view.call_method1("_page_preview", (page,))?;
        let plan = self.view.call_method1("_night_plan", (page, preview))?;
        if plan.is_none() {
            return Ok(None);
        }
        let cache = self.view.getattr("_night_gpu_masks")?;
        let mask = self.view.call_method1("_native_bitmap", (cache, page, plan.getattr("mask")?))?;
        let transform = self.view.call_method1("_retained_page_transform", (page,))?;
        Ok(Some(PyTuple::new(self.view.py(), [mask, transform, width, height])?.into_any()))
    }

    fn finish(&self, started: Instant, rasterized: &Bound<'py, PyDict>, backends: &Bound<'py, PyDict>,
              gpu_pages: Vec<Object<'py>>, hardware: bool) -> PyResult<()> {
        ffi::end_frame(&self.surface)?;
        if self.view.getattr("_zoom_sharp_after_frame")?.is_truthy()?
            && self.view.getattr("_zoom_animation_timer")?.call_method0("isActive")?.is_truthy()?
        {
            self.view.setattr("_zoom_sharp_after_frame", false)?;
            self.view.getattr("_sharp_refine_timer")?.call_method1("start", (0,))?;
        }
        if hardware {
            self.view.getattr("_gpu_presented_pages")?.call_method1("update", (
                PyList::new(self.view.py(), gpu_pages.iter())?,
            ))?;
        }
        if !self.view.getattr("_gpu_preparation_page")?.is_none() {
            self.view.getattr("_render_preparation_timer")?.call_method0("start")?;
        }
        if !self.measured_scenes.is_empty() {
            self.view.call_method1("_record_zoom_vector_frame", (
                PyList::new(self.view.py(), self.measured_scenes.iter())?, started.elapsed().as_secs_f64(),
            ))?;
        }
        // Drop CPU uploads when the corresponding page is composed from vectors.
        let tiles = self.view.getattr("_d2d_tiles")?;
        if !gpu_pages.is_empty() && tiles.is_truthy()? {
            let keys = tiles.try_iter()?.collect::<PyResult<Vec<_>>>()?;
            for key in keys {
                let page = key.get_item(0)?;
                let mut drawn_by_gpu = false;
                for gpu_page in &gpu_pages {
                    if page.eq(gpu_page)? {
                        drawn_by_gpu = true;
                        break;
                    }
                }
                if drawn_by_gpu {
                    let bmp = tiles.call_method1("pop", (key,))?.get_item(1)?;
                    ffi::bitmap_close(&bmp)?;
                }
            }
        }
        self.view.setattr("_rasterized_pages", rasterized)?;
        self.view.setattr("_tile_backends", backends)?;
        self.view.getattr("_suspended_rasterized_pages")?.call_method0("clear")?;
        self.view.call_method0("_notify_render_device")?;
        Ok(())
    }
}

#[pyfunction]
fn reader_paint_gpu(view: &Object<'_>, background: &Object<'_>, cpu_preview: &Object<'_>,
                    waiting: &Object<'_>, cpu_features: &Object<'_>) -> PyResult<()> {
    let viewport = view.call_method0("viewport")?;
    let ratio = viewport.call_method0("devicePixelRatioF")?.extract::<f64>()?.max(1.0);
    let surface = view.getattr("_d2d_surface")?;
    let size = PyTuple::new(view.py(), [viewport.call_method0("size")?, ratio.into_pyobject(view.py())?.into_any()])?;
    if !size.eq(view.getattr("_d2d_size")?)? {
        let width: f64 = viewport.call_method0("width")?.extract()?;
        let height: f64 = viewport.call_method0("height")?.extract()?;
        let w = (width * ratio).round_ties_even().max(1.0) as u32;
        let h = (height * ratio).round_ties_even().max(1.0) as u32;
        ffi::resize(&surface, w, h, (96.0 * ratio) as f32)?;
        view.setattr("_d2d_size", size)?;
    }
    let exposed = view.call_method0("_visible_scene_rect")?;
    let started = Instant::now();
    let bg_argb: u32 = background.call0()?.call_method0("rgba")?.extract()?;
    ffi::begin_frame(&surface, bg_argb)?;
    let rasterized = PyDict::new(view.py());
    let backends = PyDict::new(view.py());
    let hardware = view.getattr("render_device")?.eq("gpu")?;
    let mut frame = Frame { view: view.clone(), surface: surface.clone(), cpu_preview: cpu_preview.clone(),
                            waiting: waiting.clone(), cpu_features: cpu_features.clone(), measured_scenes: Vec::new() };
    let mut night_pages = Vec::new();
    let mut active_overlays = Vec::new();
    let mut gpu_pages = Vec::new();
    for page in view.call_method1("_visible_pages", (&exposed,))?.try_iter()? {
        let page = page?;
        let device = frame.draw_page(&page, &exposed)?;
        let flags = ffi::take_drawn_tile_backends(&surface)?;
        if let Some(device) = device {
            rasterized.set_item(&page, device.label())?;
            if device != RasterDevice::Cpu {
                gpu_pages.push(page.clone());
                if hardware {
                    let flags = flags.unwrap_or(0);
                    let names: &[&str] = match flags {
                        2 => &["DX12"],
                        3 => &["D2D", "DX12"],
                        1 => &["D2D"],
                        _ => &[], // No draw flags, so the tile backend is unknown.
                    };
                    backends.set_item(&page, PyTuple::new(view.py(), names.iter().copied())?)?;
                }
            }
        }
        let night = view.getattr("_document_night_enabled")?.is_truthy()?;
        if night && device.is_some() {
            let size = view.getattr("_page_sizes")?.get_item(&page)?;
            if let Some(mask) = frame.night_page(&page, size.get_item(0)?, size.get_item(1)?)? {
                night_pages.push(mask);
            }
        }
        if page.eq(view.getattr("canvas")?.getattr("_active_page")?)? {
            if night {
                active_overlays.push(page);
            } else {
                view.call_method0("_draw_gpu_overlays")?;
            }
        }
    }
    if !night_pages.is_empty() {
        ffi::apply_document_night(&surface, &PyList::new(view.py(), night_pages)?.into_any())?;
    }
    // Selection and editing overlays keep their normal colors in document night mode.
    for page in active_overlays {
        set_page_transform(view, &page)?;
        view.call_method0("_draw_gpu_overlays")?;
    }
    frame.finish(started, &rasterized, &backends, gpu_pages, hardware)
}

#[pyfunction]
fn reader_draw_gpu_overlays(view: &Object<'_>, search: &Object<'_>, selection: &Object<'_>,
                            current: &Object<'_>, edit: &Object<'_>) -> PyResult<()> {
    let surface = view.getattr("_d2d_surface")?;
    if let Some(controller) = view.getattr_opt("object_controller")? {
        if !controller.is_none() {
            controller.call_method1("paint_native", (&surface,))?;
        }
    }
    let canvas = view.getattr("canvas")?;
    for (attr, color) in [("_search_rects", search), ("_sel_rects", selection)] {
        let argb: u32 = color.call_method0("rgba")?.extract()?;
        for rect in canvas.getattr(attr)?.try_iter()? {
            let [left, top, right, bottom] = rect_edges(&rect?)?;
            ffi::fill_rect(
                &surface,
                left.extract()?, top.extract()?, right.extract()?, bottom.extract()?,
                argb,
            )?;
        }
    }
    let cursor_rect = canvas.getattr("_search_cur")?;
    if !cursor_rect.is_none() {
        let [left, top, right, bottom] = rect_edges(&cursor_rect)?;
        let argb: u32 = current.call_method0("rgba")?.extract()?;
        ffi::fill_rect(
            &surface,
            left.extract()?, top.extract()?, right.extract()?, bottom.extract()?,
            argb,
        )?;
    }
    let edit_argb: Option<u32> = None;
    let _ = edit_argb;
    for rect in canvas.getattr("_edit_boxes")?.try_iter()? {
        let [left, top, right, bottom] = rect_edges(&rect?)?;
        let zoom: f64 = view.getattr("zoom")?.extract()?;
        let argb: u32 = edit.call_method0("rgba")?.extract()?;
        ffi::stroke_rect(
            &surface,
            left.extract()?, top.extract()?, right.extract()?, bottom.extract()?,
            argb,
            1.0 / zoom.max(0.1),
        )?;
    }
    Ok(())
}

#[pyfunction]
fn reader_draw_background(view: &Object<'_>, painter: &Object<'_>, exposed: &Object<'_>,
                          background: &Object<'_>, rectf: &Object<'_>, pointf: &Object<'_>,
                          smooth_pixmap: &Object<'_>, intersect_clip: &Object<'_>,
                          white: &Object<'_>) -> PyResult<()> {
    painter.call_method1("fillRect", (exposed, background.call0()?))?;
    painter.call_method1("setRenderHint", (smooth_pixmap,))?;
    for page in view.call_method1("_visible_pages", (exposed,))?.try_iter()? {
        let page = page?;
        let transform = view.getattr("_page_transforms")?.get_item(&page)?;
        let size = view.getattr("_page_sizes")?.get_item(&page)?;
        let width = size.get_item(0)?;
        let height = size.get_item(1)?;
        let preview = view.call_method1("_page_preview", (&page,))?;
        let plan = view.call_method1("_night_plan", (&page, &preview))?;
        let page_rect = rectf.call1((0, 0, &width, &height))?;
        painter.call_method0("save")?;
        let painted = (|| -> PyResult<()> {
            painter.call_method1("setTransform", (&transform, true))?;
            painter.call_method1("setClipRect", (&page_rect, intersect_clip))?;
            let preview = if plan.is_none() {
                preview
            } else {
                view.getattr("_night_display")?.call_method1("pixmap", (preview, (0, 0, width, height), &plan))?
            };
            painter.call_method1("fillRect", (&page_rect, white))?;
            if !preview.call_method0("isNull")?.is_truthy()? {
                painter.call_method1("drawPixmap", (&page_rect, &preview, rectf.call1((preview.call_method0("rect")?,))?))?;
            }
            let tiles = view.getattr("_tiles")?.call_method0("items")?;
            let wanted = view.getattr("_wanted")?;
            for entry in tiles.try_iter()? {
                let entry = entry?;
                let key = entry.get_item(0)?;
                if !key.get_item(0)?.eq(&page)? || !wanted.contains(&key)? {
                    continue;
                }
                let tile = entry.get_item(1)?;
                let region = tile.get_item(1)?;
                if !transform.call_method1("mapRect", (&region,))?
                    .call_method1("intersects", (exposed,))?.is_truthy()?
                {
                    continue;
                }
                let pixmap = tile.get_item(0)?;
                let pixmap = if plan.is_none() {
                    pixmap
                } else {
                    let edges = PyTuple::new(view.py(), rect_edges(&region)?)?;
                    view.getattr("_night_display")?.call_method1("pixmap", (pixmap, edges, &plan))?
                };
                painter.call_method1("drawPixmap", (region, &pixmap, rectf.call1((pixmap.call_method0("rect")?,))?))?;
            }
            let canvas = view.getattr("canvas")?;
            if page.eq(canvas.getattr("_active_page")?)? {
                let kwargs = PyDict::new(view.py());
                kwargs.set_item("zoom", 1)?;
                kwargs.set_item("origin", pointf.call0()?)?;
                canvas.call_method("paint_overlays", (painter,), Some(&kwargs))?;
                if let Some(controller) = view.getattr_opt("object_controller")? {
                    if !controller.is_none() {
                        controller.call_method1("paint", (painter,))?;
                    }
                }
            }
            Ok(())
        })();
        let restored = painter.call_method0("restore");
        painted?;
        restored?;
    }
    Ok(())
}

#[pyfunction]
fn reader_replay_vector_draws(view: &Object<'_>, page: &Object<'_>, matrix: &Object<'_>,
                              draws: &Object<'_>) -> PyResult<()> {
    let surface = view.getattr("_d2d_surface")?;
    let size = view.getattr("_page_sizes")?.get_item(page)?;
    surface.call_method1("fill_rect", (0, 0, size.get_item(0)?, size.get_item(1)?, 0xffff_ffffu32))?;
    let set_transform = view.getattr("_set_item_transform")?;
    let none = view.py().None();
    for draw in draws.try_iter()? {
        let draw = draw?;
        let kind: String = draw.get_item(0)?.extract()?;
        let resource = draw.get_item(1)?;
        match kind.as_str() {
            "clip_group_push" | "rect_clip_push" | "clip_push" => {
                set_transform.call1((matrix, draw.get_item(2)?))?;
                // Direct rendering uses the exact path, including for axis-aligned clips.
                let method = if kind == "clip_group_push" { "begin_clip_group" } else { "push_clip_path" };
                surface.call_method1(method, (resource,))?;
            }
            "clip_group_pop" => { surface.call_method0("end_clip_group")?; }
            "rect_clip_pop" | "clip_pop" => { surface.call_method0("pop_clip")?; }
            "group_push" => {
                set_transform.call1((matrix, &none))?;
                surface.call_method1("push_opacity_layer", (resource,))?;
            }
            "group_pop" => { surface.call_method0("pop_layer")?; }
            "composite_push" => {
                surface.call_method1("begin_composite_group", (resource, draw.get_item(2)?,
                                                               draw.get_item(3)?, draw.get_item(4)?))?;
            }
            "composite_pop" => { surface.call_method0("end_composite_group")?; }
            "mask_begin" | "composite_mask_begin" => {
                set_transform.call1((matrix, &none))?;
                let method = if kind == "mask_begin" { "begin_mask" } else { "begin_composite_mask" };
                surface.call_method1(method, (resource, draw.get_item(2)?, draw.get_item(3)?))?;
            }
            "mask_end" | "composite_mask_end" => {
                surface.call_method1("set_transform", (1, 0, 0, 1, 0, 0))?;
                let method = if kind == "mask_end" { "end_mask" } else { "end_composite_mask" };
                surface.call_method1(method, (resource,))?;
            }
            "image" => {
                set_transform.call1((matrix, draw.get_item(3)?))?;
                let options = PyDict::new(view.py());
                options.set_item("interpolate", draw.get_item(4)?)?;
                surface.call_method("draw_bitmap", (resource, 0, 0, 1, 1, draw.get_item(2)?), Some(&options))?;
            }
            "linear_gradient" => {
                set_transform.call1((matrix, draw.get_item(5)?))?;
                surface.call_method1("fill_linear_gradient", (resource, draw.get_item(2)?,
                                                              draw.get_item(3)?, draw.get_item(4)?))?;
            }
            "radial_gradient" => {
                set_transform.call1((matrix, draw.get_item(6)?))?;
                surface.call_method1("fill_radial_gradient", (resource, draw.get_item(2)?, draw.get_item(3)?,
                                                              draw.get_item(4)?, draw.get_item(5)?))?;
            }
            _ => {
                let fill = draw.get_item(2)?;
                let stroke = draw.get_item(3)?;
                set_transform.call1((matrix, draw.get_item(5)?))?;
                if !fill.is_none() {
                    surface.call_method1("fill_path", (&resource, fill))?;
                }
                if !stroke.is_none() {
                    let width = draw.get_item(4)?;
                    let style = draw.get_item(6)?;
                    if style.is_none() {
                        surface.call_method1("stroke_path", (resource, stroke, width))?;
                    } else {
                        surface.call_method1("stroke_path", (resource, stroke, width, style))?;
                    }
                }
            }
        }
    }
    view.call_method1("_set_page_transform", (matrix,))?;
    Ok(())
}

fn timer_active(view: &Object<'_>, name: &str) -> PyResult<bool> {
    view.getattr(name)?.call_method0("isActive")?.is_truthy()
}

pub(super) fn worker_dx12(surface: &Object<'_>) -> PyResult<bool> {
    Ok(ffi::is_hardware_surface(surface)?
        && std::env::var_os("LEAFLET_DX12_TILES").as_deref() != Some(std::ffi::OsStr::new("0"))
        && std::env::var_os("LEAFLET_DX12_PRESENT").as_deref() != Some(std::ffi::OsStr::new("0")))
}

pub(super) fn motion_enabled(view: &Object<'_>) -> PyResult<bool> {
    Ok(view.getattr_opt("_adaptive_lod")?.map(|v| v.is_truthy()).transpose()?.unwrap_or(false))
}

fn draw_retained(surface: &Object<'_>, retained: &Object<'_>, transform: &Object<'_>, motion: u32) -> PyResult<()> {
    ffi::draw_scene(surface, retained, transform, true, motion)
}

#[pyfunction]
fn reader_draw_vector_page<'py>(view: &Object<'py>, page: &Object<'py>, scene: &Object<'py>,
                                waiting_frame: &Object<'py>) -> PyResult<Object<'py>> {
    let page_transform = view.getattr("_page_transforms")?.get_item(page)?;
    let scale: f64 = view.call_method0("_vector_raster_scale")?.extract()?;
    let cache = view.getattr("_d2d_vector_paths")?;
    let cached = cache.call_method1("get", (page,))?;
    let animating = timer_active(view, "_zoom_animation_timer")?;
    let (small, adaptive): (bool, bool) = view.call_method1("_zoom_vector_limits", (scene,))?.extract()?;
    let allow_cpu = view.call_method1("_allow_initial_cpu_preview", (page,))?.is_truthy()?;
    let surface = view.getattr("_d2d_surface")?;
    let none = view.py().None().into_bound(view.py());
    let moving = animating || timer_active(view, "_gpu_pan_idle_timer")?;
    let motion = if moving && motion_enabled(view)? {
        if view.getattr("_lod_fast_motion")?.is_truthy()? { 2 } else { 1 }
    } else { 0 };
    let same_scene = !cached.is_none() && cached.get_item(0)?.is(scene);

    let worker = worker_dx12(&surface)?;
    if !worker && animating && same_scene {
        let retained = cached.get_item(3)?;
        if !retained.is_none() && !ffi::scene_is_closed(&retained)? {
            let can_replay = if small {
                true
            } else if adaptive {
                let start: f64 = view.getattr("_zoom_animation_start")?.extract()?;
                let target: f64 = view.getattr("_zoom_animation_target")?.extract()?;
                view.call_method1("_has_zoom_vector_headroom", (&retained, start.max(target)))?.is_truthy()?
            } else {
                false
            };
            if can_replay {
                // Reuse the uploaded geometry so the animation does not wait for import.
                let transform = view.call_method1("_retained_page_transform", (page,))?;
                draw_retained(&surface, &retained, &transform, motion)?;
                return Ok(if adaptive { retained } else { none });
            }
        }
    }
    let draw_cached = || -> PyResult<bool> {
        view.call_method1("_draw_cached_gpu_preview", (page,))?.is_truthy()
    };
    if animating && draw_cached()? {
        return Ok(none);
    }
    let presented = view.getattr("_gpu_presented_pages")?;
    if (animating && (adaptive || !same_scene || cached.get_item(1)?.len()? >= 256))
        || (timer_active(view, "_gpu_pan_idle_timer")? && !same_scene)
    {
        if !animating && draw_cached()? {
            return Ok(none);
        }
        if allow_cpu {
            return view.call_method1("_draw_gpu_page_preview", (page,));
        }
        if !presented.contains(page)? {
            return view.call_method1("_draw_initial_page_without_preview", (page,));
        }
    }
    let image_refining = || -> PyResult<bool> {
        view.call_method1("_image_refinement_pending", (page, scene))?.is_truthy()
    };
    if scale >= 4.0 && !cached.is_none() && !same_scene && !animating
        && cached.get_item(0)?.getattr_opt("viewport")?.is_some_and(|value| !value.is_none())
        && image_refining()?
    {
        // The previous crop remains usable while the new crop is compiling.
        if draw_cached()? {
            return Ok(none);
        }
        if allow_cpu {
            return view.call_method1("_draw_gpu_page_preview", (page,));
        }
    }
    let draws = view.call_method1("_native_vector_draws", (page, scene))?;
    let retained = cache.get_item(page)?.get_item(3)?;
    if retained.is_none() {
        reader_replay_vector_draws(view, page, &page_transform, &draws)?;
        return Ok(none);
    }

    let transform = view.call_method1("_retained_page_transform", (page,))?;
    let features = scene.getattr("features")?;
    let show_partial = !animating && !features.contains("rgb-transparency-approximation")?;
    let key = PyTuple::new(view.py(), [retained.clone(), transform.clone(), view.getattr("_d2d_size")?])?;
    let fresh = || -> PyResult<bool> {
        view.getattr("_sharp_attempted")?.call_method1("get", (page,))?.ne(&key)
    };
    if !animating && ffi::draw_sharp_scene(&surface, &retained, &transform)? {
        if !timer_active(view, "_sharp_events")? && fresh()? && !timer_active(view, "_sharp_refine_timer")? {
            view.getattr("_sharp_refine_timer")?.call_method1("start", (0,))?;
        }
        return Ok(none);
    }
    if worker {
        // Queue after end_frame: the native job holds the scene and publishes
        // its own atlas through the sharp event. Never replay it on the Qt thread.
        let preview = draw_cached()?;
        let partial = show_partial && ffi::draw_sharp_partial(&surface, &retained, &transform)?;
        if !animating && fresh()? {
            view.call_method0("_schedule_visible_sharp_refine")?;
        }
        if preview || partial {
            return Ok(none);
        }
        if !animating && !fresh()? && view.getattr("_sharp_pending_key")?.is_none() {
            return Err(pyo3::exceptions::PyRuntimeError::new_err("GPU worker could not produce a visible tile"));
        }
        return view.call_method1("_draw_initial_page_without_preview", (page,));
    }
    if !animating && draws.len()? >= 256 {
        let fresh = fresh()?;
        let waiting = view.getattr("_sharp_pending_key")?.eq((page, &key))?;
        let image_refining = image_refining()?;
        if fresh || waiting || image_refining {
            let mut preview = draw_cached()?;
            let mut result = none.clone();
            if !preview && !image_refining && presented.contains(page)?
                && ffi::draw_sharp_partial(&surface, &retained, &transform)?
            {
                if fresh {
                    view.call_method0("_schedule_visible_sharp_refine")?;
                }
                return Ok(none);
            }
            if !preview {
                let mut needs_preview = false;
                for feature in ["gpu-mask", "gpu-backdrop", "rgb-transparency-approximation", "cpu-island"] {
                    if features.contains(feature)? {
                        needs_preview = true;
                        break;
                    }
                }
                if needs_preview && allow_cpu {
                    result = view.call_method1("_draw_gpu_page_preview", (page,))?;
                    preview = true;
                } else if needs_preview && !presented.contains(page)? {
                    result = view.call_method1("_draw_initial_page_without_preview", (page,))?;
                    preview = true;
                }
            }
            if preview {
                if show_partial && !result.is(waiting_frame) {
                    ffi::draw_sharp_partial(&surface, &retained, &transform)?;
                }
                if fresh && !image_refining {
                    view.call_method0("_schedule_visible_sharp_refine")?;
                }
                return Ok(result);
            }
        }
    }
    draw_retained(&surface, &retained, &transform, motion)?;
    if show_partial {
        ffi::draw_sharp_partial(&surface, &retained, &transform)?;
    }
    if !animating && motion == 0 && !timer_active(view, "_sharp_events")? && !timer_active(view, "_sharp_refine_timer")? {
        view.getattr("_sharp_refine_timer")?.call_method1("start", (90,))?;
    }
    Ok(if adaptive { retained } else { none })
}

pub(super) fn register(module: &Bound<'_, PyModule>) -> PyResult<()> {
    module.add_function(wrap_pyfunction!(reader_paint_gpu, module)?)?;
    module.add_function(wrap_pyfunction!(reader_draw_gpu_overlays, module)?)?;
    module.add_function(wrap_pyfunction!(reader_draw_background, module)?)?;
    module.add_function(wrap_pyfunction!(reader_draw_vector_page, module)?)?;
    module.add_function(wrap_pyfunction!(reader_first_page_background, module)?)?;
    module.add_function(wrap_pyfunction!(reader_draw_page_preview, module)?)?;
    module.add_function(wrap_pyfunction!(reader_zoom_vector_limits, module)?)?;
    module.add_function(wrap_pyfunction!(reader_zoom_headroom, module)?)?;
    module.add_function(wrap_pyfunction!(reader_record_zoom_frame, module)?)?;
    Ok(())
}

#[pyfunction]
fn reader_first_page_background(view: &Object<'_>, page: &Object<'_>) -> PyResult<()> {
    set_page_transform(view, page)?;
    let size = view.getattr("_page_sizes")?.get_item(page)?;
    let w: f64 = size.get_item(0)?.extract()?;
    let h: f64 = size.get_item(1)?.extract()?;
    ffi::fill_rect(&view.getattr("_d2d_surface")?, 0.0, 0.0, w, h, 0xffff_ffffu32)?;
    Ok(())
}

#[pyfunction]
fn reader_draw_page_preview<'py>(view: &Object<'py>, page: &Object<'py>, required: bool,
                                cpu_frame: &Object<'py>) -> PyResult<Object<'py>> {
    let surface = view.getattr("_d2d_surface")?;
    if !required && !view.getattr("_previews")?.contains(page)? && ffi::is_hardware_surface(&surface)? {
        return view.call_method1("_draw_initial_page_without_preview", (page,));
    }
    set_page_transform(view, page)?;
    let size = view.getattr("_page_sizes")?.get_item(page)?;
    let preview = view.call_method1("_page_preview", (page,))?;
    if preview.call_method0("isNull")?.is_truthy()? { return view.call_method1("_draw_initial_page_without_preview", (page,)); }
    let bitmap = view.call_method1("_native_bitmap", (view.getattr("_d2d_previews")?, page, preview))?;
    let w: f64 = size.get_item(0)?.extract()?;
    let h: f64 = size.get_item(1)?.extract()?;
    ffi::draw_bitmap(&surface, &bitmap, 0.0, 0.0, w, h, 1.0, true)?;
    Ok(cpu_frame.clone())
}

#[pyfunction]
fn reader_zoom_vector_limits(view: &Object<'_>, scene: &Object<'_>, direct: (usize, usize), adaptive: (usize, usize)) -> PyResult<(bool, bool)> {
    let packet = scene.getattr("compiled_packet")?;
    if !scene.getattr("viewport")?.is_none() || !packet.is_truthy()? || scene.getattr("features")?.ne(("rust-compiler",))? {
        return Ok((false, false));
    }
    let commands: usize = scene.getattr("command_count")?.extract()?;
    let size = packet.len()?;
    if commands <= direct.0 && size <= direct.1 { return Ok((true, false)); }
    Ok((false, commands <= adaptive.0 && size <= adaptive.1
        && view.getattr("_d2d_surface")?.getattr("info")?.getattr("driver")?.eq("hardware")?))
}

#[pyfunction]
fn reader_zoom_headroom(view: &Object<'_>, retained: &Object<'_>, zoom: f64) -> PyResult<bool> {
    let sample = view.getattr("_zoom_vector_headroom")?.call_method1("get", (retained,))?;
    Ok(!sample.is_none() && sample.get_item(0)?.eq(view.getattr("_d2d_size")?)?
        && zoom <= sample.get_item(1)?.extract::<f64>()? * 1.25)
}

#[pyfunction]
fn reader_record_zoom_frame(view: &Object<'_>, scenes: &Object<'_>, seconds: f64, slow: f64, fast: f64) -> PyResult<()> {
    let samples = view.getattr("_zoom_vector_headroom")?;
    for retained in scenes.try_iter()? {
        let retained = retained?;
        if seconds >= slow { samples.call_method1("pop", (retained, view.py().None()))?; }
        else {
            let zoom: f64 = view.getattr("zoom")?.extract()?;
            if seconds <= fast || view.call_method1("_has_zoom_vector_headroom", (&retained, zoom))?.is_truthy()? {
                let sample = samples.call_method1("get", (&retained, (view.py().None(), 0)))?;
                let size = view.getattr("_d2d_size")?;
                let zoom = if sample.get_item(0)?.eq(&size)? { sample.get_item(1)?.extract::<f64>()?.max(zoom) } else { zoom };
                samples.set_item(retained, (size, zoom))?;
            }
        }
    }
    Ok(())
}
