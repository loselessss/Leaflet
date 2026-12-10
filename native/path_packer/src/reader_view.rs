use pyo3::exceptions::PyValueError;
use pyo3::prelude::*;

#[path = "reader_view/frame.rs"]
mod frame;
#[path = "reader_view/events.rs"]
mod events;
#[path = "reader_view/document.rs"]
mod document;
#[path = "reader_view/raster.rs"]
mod raster;
#[path = "reader_view/scene.rs"]
mod scene;
#[path = "reader_view/viewport.rs"]
mod viewport;
#[path = "reader_view/refinement.rs"]
mod refinement;
#[path = "reader_view/sharp.rs"]
mod sharp;
#[path = "reader_view/worker.rs"]
mod worker;
#[path = "reader_view/widget.rs"]
mod widget;
#[path = "reader_view/surface.rs"]
mod surface;
#[path = "reader_view/profile.rs"]
mod profile;
#[path = "reader_view/ffi.rs"]
mod ffi;
#[path = "reader_view/prefetch.rs"]
mod prefetch;

const PAGE_GAP: f64 = 16.0;
const TILE_PIXELS: i32 = 512;
const MAX_VISIBLE_TILES: usize = 48;
const VIEWPORT_PIXELS: f64 = 6_000_000.0;
const VECTOR_REGION_PIXELS: f64 = 12_000_000.0;

type Point = (f64, f64);
type RectValues = (f64, f64, f64, f64);
type PageSpec = (usize, f64, f64, i32);
type Matrix = (f64, f64, f64, f64, f64, f64);
type LayoutRow = (usize, Matrix, RectValues);
type TileKey = (usize, f64, i32, i32);

#[derive(Clone, Copy)]
struct Rect {
    x: f64,
    y: f64,
    width: f64,
    height: f64,
}

impl Rect {
    fn new(x: f64, y: f64, width: f64, height: f64) -> Self {
        Self { x, y, width, height }
    }

    fn right(self) -> f64 {
        self.x + self.width
    }

    fn bottom(self) -> f64 {
        self.y + self.height
    }

    fn values(self) -> RectValues {
        (self.x, self.y, self.width, self.height)
    }

    fn edges(self) -> RectValues {
        (self.x, self.y, self.right(), self.bottom())
    }

    fn contains(self, (x, y): Point) -> bool {
        self.x < self.right() && self.y < self.bottom()
            && self.x <= x && x <= self.right() && self.y <= y && y <= self.bottom()
    }

    fn intersection(self, other: Self) -> Option<Self> {
        let left = self.x.max(other.x);
        let top = self.y.max(other.y);
        let right = self.right().min(other.right());
        let bottom = self.bottom().min(other.bottom());
        (left < right && top < bottom).then(|| Self::new(left, top, right - left, bottom - top))
    }

    fn scaled(self, scale: f64) -> Self {
        Self::new(self.x * scale, self.y * scale, self.width * scale, self.height * scale)
    }

    fn matches(self, other: Self) -> bool {
        // QRectF compares each component with qFuzzyCompare.
        let equal = |a: f64, b: f64| (a - b).abs() * 1e12 <= a.abs().min(b.abs());
        equal(self.x, other.x) && equal(self.y, other.y)
            && equal(self.width, other.width) && equal(self.height, other.height)
    }
}

impl From<RectValues> for Rect {
    fn from((x, y, width, height): RectValues) -> Self {
        Self::new(x, y, width, height)
    }
}

#[derive(Clone, Copy)]
struct Transform {
    xx: f64,
    xy: f64,
    yx: f64,
    yy: f64,
    dx: f64,
    dy: f64,
}

impl Transform {
    fn values(self) -> Matrix {
        (self.xx, self.xy, self.yx, self.yy, self.dx, self.dy)
    }

    fn map(self, (x, y): Point) -> Point {
        (self.xx * x + self.yx * y + self.dx, self.xy * x + self.yy * y + self.dy)
    }

    fn map_rect(self, rect: Rect) -> Rect {
        let _span = profile::Span::new("Map page rectangle");
        if self.xy == 0.0 && self.yx == 0.0 {
            let mut x = self.xx * rect.x + self.dx;
            let mut y = self.yy * rect.y + self.dy;
            let width = self.xx * rect.width;
            let height = self.yy * rect.height;
            x += width.min(0.0);
            y += height.min(0.0);
            return Rect::new(x, y, width.abs(), height.abs());
        }
        let (x1, y1) = self.map((rect.x, rect.y));
        let (x2, y2) = self.map((rect.right(), rect.bottom()));
        Rect::new(x1.min(x2), y1.min(y2), (x2 - x1).abs(), (y2 - y1).abs())
    }

    fn inverse(self) -> Self {
        if self.xy == 0.0 && self.yx == 0.0 {
            let xx = 1.0 / self.xx;
            let yy = 1.0 / self.yy;
            return Self {
                xx, xy: 0.0, yx: 0.0, yy, dx: -self.dx * xx, dy: -self.dy * yy,
            };
        }
        let reciprocal = 1.0 / (self.xx * self.yy - self.xy * self.yx);
        Self {
            xx: self.yy * reciprocal, xy: -self.xy * reciprocal,
            yx: -self.yx * reciprocal, yy: self.xx * reciprocal,
            dx: (self.yx * self.dy - self.yy * self.dx) * reciprocal,
            dy: (self.xy * self.dx - self.xx * self.dy) * reciprocal,
        }
    }
}

struct Page {
    number: usize,
    transform: Transform,
    inverse: Transform,
    bounds: Rect,
    paper: Rect,
}

#[pyclass(frozen, module = "pdfeditor._path_packer")]
pub struct ReaderLayout {
    pages: Vec<Page>,
    bounds: Rect,
}

#[pymethods]
impl ReaderLayout {
    #[new]
    fn new(specs: Vec<PageSpec>, zoom: f64) -> PyResult<Self> {
        let _span = profile::Span::new("Layout construction");
        if !zoom.is_finite() || zoom <= 0.0 {
            return Err(PyValueError::new_err("reader zoom must be positive and finite"));
        }
        let mut pages = Vec::with_capacity(specs.len());
        let (mut left, mut height) = (0.0, 0.0_f64);
        for (number, width, paper_height, rotation) in specs {
            let (xx, xy, yx, yy, offset_x, offset_y) = match rotation {
                0 => (zoom, 0.0, 0.0, zoom, 0.0, 0.0),
                90 => (0.0, zoom, -zoom, 0.0, paper_height, 0.0),
                180 => (-zoom, 0.0, 0.0, -zoom, width, paper_height),
                270 => (0.0, -zoom, zoom, 0.0, 0.0, width),
                _ => return Err(PyValueError::new_err("reader rotation must be a quarter turn")),
            };
            let transform = Transform { xx, xy, yx, yy, dx: left + offset_x * zoom,
                                        dy: offset_y * zoom };
            let paper = Rect::new(0.0, 0.0, width, paper_height);
            let bounds = transform.map_rect(paper);
            left = bounds.right() + PAGE_GAP;
            height = height.max(bounds.height);
            pages.push(Page { number, transform, inverse: transform.inverse(), bounds, paper });
        }
        Ok(Self { pages, bounds: Rect::new(0.0, 0.0, (left - PAGE_GAP).max(0.0), height) })
    }

    fn geometry(&self) -> (Vec<LayoutRow>, RectValues) {
        let _span = profile::Span::new("Page geometry");
        let rows = self.pages.iter().map(|page| {
            (page.number, page.transform.values(), page.bounds.values())
        }).collect();
        (rows, self.bounds.values())
    }

    fn page_point(&self, point: Point) -> Option<(usize, Point)> {
        let page = self.pages.iter().find(|page| page.bounds.contains(point))?;
        Some((page.number, page.inverse.map(point)))
    }

    fn visible_pages(&self, exposed: RectValues) -> Vec<usize> {
        let _span = profile::Span::new("Visible pages");
        let exposed = Rect::from(exposed);
        self.pages.iter().filter(|page| page.bounds.intersection(exposed).is_some())
            .map(|page| page.number).collect()
    }

    fn vector_region(&self, number: usize, exposed: RectValues, scale: f64,
                     padded: bool, guard: bool) -> Option<RectValues> {
        let _span = profile::Span::new("Vector region");
        let page = self.pages.iter().find(|page| page.number == number)?;
        let visible = page.inverse.map_rect(exposed.into());
        let region = visible.intersection(page.paper)?;
        if !padded && !guard {
            return Some(region.edges());
        }
        // At most one screen of padding on either side. The guard starts
        // preparing a replacement while 40% of the padding remains.
        let pixels = (visible.width * visible.height * scale * scale).max(1.0);
        let margin = ((VECTOR_REGION_PIXELS / pixels).sqrt() - 1.0) / 2.0;
        let margin = margin.clamp(0.0, 1.0) * if guard { 0.4 } else { 1.0 };
        let dx = visible.width * margin;
        let dy = visible.height * margin;
        let padded = Rect::new(visible.x - dx, visible.y - dy,
                               visible.width + dx + dx, visible.height + dy + dy);
        padded.intersection(page.paper).map(Rect::edges)
    }

    fn tiles(&self, exposed: RectValues, pages: Vec<usize>, zoom: f64,
             device_ratio: f64) -> Vec<TileKey> {
        let _span = profile::Span::new("Tile planning");
        let exposed = Rect::from(exposed);
        // Supersample small text at fit-page zoom, with a viewport pixel cap
        // to keep high-DPI and oversized windows within the raster budget.
        let supersample = (2.0 / zoom.max(1.0)).min(2.0);
        let ratio = device_ratio.max(supersample).min(
            (VIEWPORT_PIXELS / (exposed.width * exposed.height).max(1.0)).sqrt());
        let scale = round_decimal(zoom * ratio, 6);
        let tile_size = f64::from(TILE_PIXELS);
        let mut requests = Vec::new();
        for page in self.pages.iter().filter(|page| pages.contains(&page.number)) {
            let Some(visible) = page.bounds.intersection(exposed) else { continue };
            let local = page.inverse.map_rect(visible).scaled(scale);
            let center_x = local.x + local.width / 2.0;
            let center_y = local.y + local.height / 2.0;
            let left = (local.x / tile_size).floor().max(0.0) as i32;
            let top = (local.y / tile_size).floor().max(0.0) as i32;
            let right = (local.right() / tile_size).ceil() as i32;
            let bottom = (local.bottom() / tile_size).ceil() as i32;
            for y in top..bottom {
                for x in left..right {
                    let dx = (f64::from(x) + 0.5) * tile_size - center_x;
                    let dy = (f64::from(y) + 0.5) * tile_size - center_y;
                    requests.push((dx.powf(2.0) + dy.powf(2.0), page.number, x, y));
                }
            }
        }
        requests.sort_unstable_by(|a, b| a.0.total_cmp(&b.0).then_with(|| {
            (a.1, a.2, a.3).cmp(&(b.1, b.2, b.3))
        }));
        requests.into_iter().take(MAX_VISIBLE_TILES)
            .map(|(_, number, x, y)| (number, scale, x, y)).collect()
    }

    fn anchor_shift(&self, number: usize, point: Point, actual: Point) -> Option<(i64, i64)> {
        let target = self.pages.iter().find(|page| page.number == number)?.transform.map(point);
        Some(((target.0 - actual.0).round_ties_even() as i64,
              (target.1 - actual.1).round_ties_even() as i64))
    }

    fn sharp_geometry(&self, number: usize, point: Point, cursor: Point,
                      size: (i32, i32)) -> Option<(Matrix, (i64, i64))> {
        let _span = profile::Span::new("Sharp tile geometry");
        let transform = self.pages.iter().find(|page| page.number == number)?.transform;
        let target = transform.map(point);
        let origin = |extent: f64, viewport: i32, position: f64| {
            let pixels = extent.round_ties_even() as i64;
            let viewport = i64::from(viewport);
            if extent <= viewport as f64 {
                (viewport - pixels) / 2
            } else {
                -(position.round_ties_even() as i64).clamp(0, pixels - viewport)
            }
        };
        let offset = (origin(self.bounds.width, size.0, target.0 - cursor.0),
                      origin(self.bounds.height, size.1, target.1 - cursor.1));
        Some((transform.values(), offset))
    }
}

fn round_decimal(number: f64, digits: usize) -> f64 {
    // Round in decimal like Python, including halfway values on binary floats.
    format!("{number:.digits$}").parse().expect("formatted f64")
}

#[pyfunction]
fn reader_visible_fraction(page: RectValues, exposed: RectValues) -> Option<RectValues> {
    let page = Rect::from(page);
    let visible = page.intersection(exposed.into())?;
    (!visible.matches(page)).then(|| ((visible.x - page.x) / page.width,
                              (visible.y - page.y) / page.height,
                              visible.width / page.width, visible.height / page.height))
}

#[pyfunction]
fn reader_vector_scale(zoom: f64, device_ratio: f64, maximum: f64) -> f64 {
    let _span = profile::Span::new("Vector scale");
    let scale = (zoom * device_ratio).max(1.0);
    let mut bucket = 1.0;
    while bucket < scale && bucket < maximum {
        bucket *= 2.0;
    }
    bucket
}

#[pyfunction]
fn reader_zoom_frame(start: f64, target: f64, elapsed: f64,
                     duration: f64, frame_ms: i32) -> (f64, Option<i32>) {
    let _span = profile::Span::new("Zoom interpolation");
    let elapsed = elapsed.max(0.0);
    let progress = elapsed / duration;
    if progress >= 1.0 {
        return (target, None);
    }
    let eased = 1.0 - (1.0 - progress).powf(3.0);
    let period = f64::from(frame_ms) / 1000.0;
    let until_next = (period - elapsed % period).min(duration - elapsed);
    (start + (target - start) * eased, Some(((until_next * 1000.0).ceil() as i32).max(1)))
}

#[pyfunction]
fn reader_wheel_zoom(base: f64, delta: i32, coarse: bool) -> f64 {
    if coarse {
        base * if delta > 0 { 1.25 } else { 0.8 }
    } else {
        round_decimal(base + if delta > 0 { 0.01 } else { -0.01 }, 2)
    }
}

#[pyfunction]
fn reader_wheel_flip(delta: i32, scroll: i32, minimum: i32, maximum: i32,
                     accumulated: i64, threshold: i64) -> (bool, i64, i32) {
    let at_edge = (delta < 0 && scroll >= maximum) || (delta > 0 && scroll <= minimum);
    if !at_edge {
        return (false, 0, 0);
    }
    let accumulated = accumulated + i64::from(delta);
    if accumulated.abs() < threshold {
        (true, accumulated, 0)
    } else {
        (true, 0, if accumulated < 0 { 1 } else { -1 })
    }
}

#[pyfunction]
fn reader_draw_d2d_tiles(view: &Bound<'_, PyAny>, page: usize,
                         exposed: &Bound<'_, PyAny>) -> PyResult<()> {
    let transform = view.getattr("_page_transforms")?.get_item(page)?;
    let wanted = view.getattr("_wanted")?;
    let cache = view.getattr("_d2d_tiles")?;
    let surface = view.getattr("_d2d_surface")?;
    let upload = view.getattr("_native_bitmap")?;
    let entries = view.getattr("_tiles")?.call_method0("items")?;
    for entry in entries.try_iter()? {
        let entry = entry?;
        let key = entry.get_item(0)?;
        if key.get_item(0)?.extract::<usize>()? != page || !wanted.contains(&key)? {
            continue;
        }
        let tile = entry.get_item(1)?;
        let region = tile.get_item(1)?;
        let visible = transform.call_method1("mapRect", (&region,))?
            .call_method1("intersected", (exposed,))?;
        if visible.call_method0("isEmpty")?.is_truthy()? {
            continue;
        }
        view.call_method1("_set_page_transform", (&transform,))?;
        let bitmap = upload.call1((&cache, &key, tile.get_item(0)?))?;
        let left: f64 = region.call_method0("left")?.extract()?;
        let top: f64 = region.call_method0("top")?.extract()?;
        let right: f64 = region.call_method0("right")?.extract()?;
        let bottom: f64 = region.call_method0("bottom")?.extract()?;
        ffi::draw_bitmap(&surface, &bitmap, left, top, right, bottom, 1.0, true)?;
    }
    Ok(())
}

pub fn register(module: &Bound<'_, PyModule>) -> PyResult<()> {
    module.add_class::<ReaderLayout>()?;
    module.add_function(wrap_pyfunction!(profile::reader_trace_begin, module)?)?;
    module.add_function(wrap_pyfunction!(profile::reader_trace_end, module)?)?;
    module.add("READER_TILE_PIXELS", TILE_PIXELS)?;
    module.add("READER_MAX_VISIBLE_TILES", MAX_VISIBLE_TILES)?;
    module.add_function(wrap_pyfunction!(reader_visible_fraction, module)?)?;
    module.add_function(wrap_pyfunction!(reader_vector_scale, module)?)?;
    module.add_function(wrap_pyfunction!(reader_zoom_frame, module)?)?;
    module.add_function(wrap_pyfunction!(reader_wheel_zoom, module)?)?;
    module.add_function(wrap_pyfunction!(reader_wheel_flip, module)?)?;
    module.add_function(wrap_pyfunction!(reader_draw_d2d_tiles, module)?)?;
    frame::register(module)?;
    events::register(module)?;
    document::register(module)?;
    raster::register(module)?;
    scene::register(module)?;
    viewport::register(module)?;
    refinement::register(module)?;
    sharp::register(module)?;
    worker::register(module)?;
    widget::register(module)?;
    surface::register(module)?;
    prefetch::register(module)?;
    Ok(())
}
