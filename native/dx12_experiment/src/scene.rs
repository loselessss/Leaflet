#[path = "stroke.rs"]
mod stroke;
use std::collections::HashMap;

type Point = [f32; 2];
type Bounds = [f32; 4];
type Matrix = [f32; 6];

const EMPTY: Bounds = [f32::MAX, f32::MAX, f32::MIN, f32::MIN];
const MAX_DEPTH: usize = 32;
const CULL_BLOCK: usize = 32; // Matches CullBlock in tiles.hlsl.
const SPATIAL_GRID_FLAG: u32 = 0x10000;
const MAX_EDGES: usize = 12_000_000;
const MAX_IMAGE_PIXELS: usize = 16_777_216; // 64 MiB

#[repr(C)]
#[derive(Clone, Copy)]
pub struct DrawCommand {
    kind: u32,
    peer: u32,
    first_edge: u32,
    edge_count: u32,
    bounds: Bounds,
    color_or_opacity: u32,
    even_odd: u32,
}

// Must match the StructuredBuffer<Command> stride in tiles.hlsl.
const _: () = assert!(std::mem::size_of::<DrawCommand>() == 40);

pub struct Scene {
    pub ink_page: bool,
    pub commands: Vec<DrawCommand>,
    pub edges: Vec<[f32; 4]>,
    pub image_pixels: Vec<u32>,
}

fn is_fill(kind: u32) -> bool {
    matches!(kind, 0 | 6 | 7 | 11 | 12 | 13)
}

impl Scene {
    pub fn sample_mode(&self) -> u32 {
        self.span_sample_mode(0, self.commands.len())
    }

    pub fn span_sample_mode(&self, start: usize, end: usize) -> u32 {
        let slice = &self.commands[start.min(self.commands.len())..end.min(self.commands.len())];
        if slice.iter().any(|c| {
            (c.kind == 1 && c.even_odd == 0x4000) || matches!(c.kind, 6..=15) || (c.kind == 3 && ((c.even_odd & 0xFF) != 0 || (c.even_odd & 0x100) != 0))
        }) {
            4
        } else {
            u32::from(self.needs_sample_compositing_in(start, end))
        }
    }

    pub fn fill_bounds(&self) -> Bounds {
        self.commands.iter().filter(|draw| is_fill(draw.kind)).fold(EMPTY, |bounds, draw| {
            [bounds[0].min(draw.bounds[0]), bounds[1].min(draw.bounds[1]),
             bounds[2].max(draw.bounds[2]), bounds[3].max(draw.bounds[3])]
        })
    }

    pub fn fill_block_bounds(&self) -> Vec<Bounds> {
        self.commands.chunks(CULL_BLOCK).map(|block| {
            let mut bounds = EMPTY;
            for draw in block {
                // Clip open/close, group compositing, and 1px-padded hairlines remain barriers.
                if !is_fill(draw.kind) || draw.kind == 12 { return EMPTY; }
                bounds = [bounds[0].min(draw.bounds[0]), bounds[1].min(draw.bounds[1]),
                          bounds[2].max(draw.bounds[2]), bounds[3].max(draw.bounds[3])];
            }
            bounds
        }).collect()
    }
}

struct Input<'a>(&'a [u8]);

impl<'a> Input<'a> {
    fn take(&mut self, length: usize) -> Result<&'a [u8], &'static str> {
        if length > self.0.len() {
            return Err("truncated vector input");
        }
        let (value, remaining) = self.0.split_at(length);
        self.0 = remaining;
        Ok(value)
    }

    fn u32(&mut self) -> Result<u32, &'static str> {
        Ok(u32::from_le_bytes(self.take(4)?.try_into().unwrap()))
    }

    fn matrix(&mut self) -> Result<Matrix, &'static str> {
        let mut matrix = [0.; 6];
        for element in &mut matrix {
            *element = f32::from_bits(self.u32()?);
        }
        if matrix.iter().any(|value| !value.is_finite()) {
            return Err("invalid path transform");
        }
        Ok(matrix)
    }

    fn point(&mut self, matrix: Matrix) -> Result<Point, &'static str> {
        self.polyline_point(matrix, false)
    }

    fn polyline_point(&mut self, matrix: Matrix, local: bool) -> Result<Point, &'static str> {
        let bytes = self.take(16)?;
        let x = f64::from_le_bytes(bytes[..8].try_into().unwrap()) as f32;
        let y = f64::from_le_bytes(bytes[8..].try_into().unwrap()) as f32;
        let point = [
            matrix[0] * x + matrix[2] * y + matrix[4],
            matrix[1] * x + matrix[3] * y + matrix[5],
        ];
        if point.iter().any(|value| !value.is_finite() || value.abs() > 1.0e6) {
            return Err("invalid path coordinate");
        }
        // Stroke widths and dash lengths are evaluated in object space.
        // Apply the page limit after transformation, never to unscaled PDF units.
        if local {
            if x.abs().max(y.abs()) > 1.0e12 {
                return Err("unsafe local stroke coordinate");
            }
            return Ok([x, y]);
        }
        Ok(point)
    }
}

fn union(a: Bounds, b: Bounds) -> Bounds {
    [a[0].min(b[0]), a[1].min(b[1]), a[2].max(b[2]), a[3].max(b[3])]
}

fn intersect(a: Bounds, b: Bounds) -> Bounds {
    [a[0].max(b[0]), a[1].max(b[1]), a[2].min(b[2]), a[3].min(b[3])]
}

fn midpoint(a: Point, b: Point) -> Point {
    [(a[0] + b[0]) * 0.5, (a[1] + b[1]) * 0.5]
}

fn line(edges: &mut Vec<[f32; 4]>, from: Point, to: Point, keep_horizontal: bool) {
    if from[1] != to[1] || (keep_horizontal && from[0] != to[0]) {
        edges.push([from[0], from[1], to[0], to[1]]);
    }
}

fn cubic(edges: &mut Vec<[f32; 4]>, a: Point, b: Point, c: Point, d: Point, depth: u8, keep_horizontal: bool) {
    // A two-dimensional bound also catches a collinear curve that turns back.
    // The tolerance is in page units and keeps curves round even at 3200% high-DPI zoom.
    let flat = (0..2).all(|axis| {
        let span = d[axis] - a[axis];
        (b[axis] - a[axis] - span / 3.0).abs() <= 0.006
            && (c[axis] - d[axis] + span / 3.0).abs() <= 0.006
    });
    if flat || depth == 10 {
        line(edges, a, d, keep_horizontal);
        return;
    }
    let ab = midpoint(a, b);
    let bc = midpoint(b, c);
    let cd = midpoint(c, d);
    let abc = midpoint(ab, bc);
    let bcd = midpoint(bc, cd);
    let center = midpoint(abc, bcd);
    cubic(edges, a, ab, abc, center, depth + 1, keep_horizontal);
    cubic(edges, center, bcd, cd, d, depth + 1, keep_horizontal);
}

fn path(data: &[u8], matrix: Matrix, edges: &mut Vec<[f32; 4]>, keep_horizontal: bool) -> Result<(), &'static str> {
    let mut input = Input(data);
    let mut subpath = None;
    while !input.0.is_empty() {
        let tag = input.take(1)?[0];
        if tag == 1 || tag == 4 {
            if let Some((start, current)) = subpath.take() {
                line(edges, current, start, keep_horizontal);
            }
            if tag == 1 {
                let start = input.point(matrix)?;
                subpath = Some((start, start));
            }
        } else {
            let (start, current) = subpath.ok_or("path must start with a move")?;
            let next = match tag {
                2 => {
                    let next = input.point(matrix)?;
                    line(edges, current, next, keep_horizontal);
                    next
                }
                3 => {
                    let first = input.point(matrix)?;
                    let second = input.point(matrix)?;
                    let next = input.point(matrix)?;
                    cubic(edges, current, first, second, next, 0, keep_horizontal);
                    next
                }
                _ => return Err("unrecognized path operation"),
            };
            subpath = Some((start, next));
        }
        if edges.len() > MAX_EDGES {
            return Err("too many flattened edges");
        }
    }
    if let Some((start, current)) = subpath {
        line(edges, current, start, keep_horizontal);
    }
    Ok(())
}

fn flatten_polyline(data: &[u8], matrix: Matrix, local: bool, edges: &mut Vec<[f32; 4]>) -> Result<Bounds, &'static str> {
    let mut input = Input(data);
    let mut subpath = None;
    let first = edges.len();
    while !input.0.is_empty() {
        let tag = input.take(1)?[0];
        if tag == 1 {
            let start = input.polyline_point(matrix, local)?;
            subpath = Some((start, start));
        } else if tag == 4 {
            if let Some((start, current)) = subpath.take() {
                line(edges, current, start, true);
            }
        } else {
            let (start, current) = subpath.ok_or("polyline must start with a move")?;
            let next = match tag {
                2 => {
                    let next = input.polyline_point(matrix, local)?;
                    line(edges, current, next, true);
                    next
                }
                3 => {
                    let first_pt = input.polyline_point(matrix, local)?;
                    let second_pt = input.polyline_point(matrix, local)?;
                    let next = input.polyline_point(matrix, local)?;
                    cubic(edges, current, first_pt, second_pt, next, 0, true);
                    next
                }
                _ => return Err("unrecognized polyline operation"),
            };
            subpath = Some((start, next));
        }
        if edges.len() > MAX_EDGES {
            return Err("too many polyline edges");
        }
    }
    let mut bounds = EMPTY;
    for &[x0, y0, x1, y1] in &edges[first..] {
        bounds = union(bounds, [x0.min(x1), y0.min(y1), x0.max(x1), y0.max(y1)]);
    }
    Ok(bounds)
}

fn append_dashed_polyline(
    data: &[u8],
    matrix: Matrix,
    local: bool,
    dash_offset: f32,
    dash_scale: f32,
    dashes: &[f32],
    edges: &mut Vec<[f32; 4]>,
) -> Result<Bounds, &'static str> {
    if dashes.is_empty() {
        return flatten_polyline(data, matrix, local, edges);
    }
    let scale = if dash_scale > 0.0 { dash_scale } else { 1.0 };
    let mut pattern = Vec::with_capacity(if dashes.len() % 2 == 1 { dashes.len() * 2 } else { dashes.len() });
    for &d in dashes {
        pattern.push(d * scale);
    }
    if dashes.len() % 2 == 1 {
        for &d in dashes {
            pattern.push(d * scale);
        }
    }
    let period: f32 = pattern.iter().sum();
    if !period.is_finite() || !pattern.iter().any(|&d| d > 1e-7) || period <= 1e-6 {
        return flatten_polyline(data, matrix, local, edges);
    }
    let first = edges.len();
    let mut input = Input(data);
    let mut subpath: Option<(Point, Point)> = None;
    let mut contour: Vec<[f32; 4]> = Vec::new();
    let emit_contour = |contour: &mut Vec<[f32; 4]>, edges: &mut Vec<[f32; 4]>| -> Result<(), &'static str> {
        if contour.is_empty() {
            return Ok(());
        }
        let mut phase = (dash_offset * scale).rem_euclid(period);
        let mut idx = 0usize;
        while idx + 1 < pattern.len() && phase >= pattern[idx] {
            phase -= pattern[idx];
            idx += 1;
        }
        let mut rem = (pattern[idx] - phase).max(0.0);
        for &[x0, y0, x1, y1] in contour.iter() {
            let dx = x1 - x0;
            let dy = y1 - y0;
            let seg_len = dx.hypot(dy);
            if seg_len <= 1e-7 {
                continue;
            }
            let mut t0 = 0.0f32;
            let mut left = seg_len;
            while left > 1e-7 && t0 < 1.0 {
                while rem <= 1e-7 {
                    idx = (idx + 1) % pattern.len();
                    rem = pattern[idx];
                }
                let advance = rem.min(left);
                let t1 = if advance >= left - 1e-7 { 1.0 } else { (t0 + advance / seg_len).min(1.0) };
                if t1 <= t0 { return Err("dash precision limit"); }
                if idx % 2 == 0 {
                    edges.push([x0 + dx * t0, y0 + dy * t0, x0 + dx * t1, y0 + dy * t1]);
                    if edges.len() > MAX_EDGES {
                        return Err("too many dashed hairline edges");
                    }
                }
                t0 = t1;
                left -= advance;
                rem -= advance;
            }
        }
        contour.clear();
        Ok(())
    };
    while !input.0.is_empty() {
        let tag = input.take(1)?[0];
        if tag == 1 {
            emit_contour(&mut contour, edges)?;
            let start = input.polyline_point(matrix, local)?;
            subpath = Some((start, start));
        } else if tag == 4 {
            if let Some((start, current)) = subpath.take() {
                line(&mut contour, current, start, true);
                emit_contour(&mut contour, edges)?;
            }
        } else {
            let (start, current) = subpath.ok_or("polyline must start with a move")?;
            let next = match tag {
                2 => {
                    let next = input.polyline_point(matrix, local)?;
                    line(&mut contour, current, next, true);
                    next
                }
                3 => {
                    let first_pt = input.polyline_point(matrix, local)?;
                    let second_pt = input.polyline_point(matrix, local)?;
                    let next = input.polyline_point(matrix, local)?;
                    cubic(&mut contour, current, first_pt, second_pt, next, 0, true);
                    next
                }
                _ => return Err("unrecognized polyline operation"),
            };
            subpath = Some((start, next));
        }
        if contour.len() > MAX_EDGES {
            return Err("too many polyline edges");
        }
    }
    emit_contour(&mut contour, edges)?;
    let mut bounds = EMPTY;
    for &[x0, y0, x1, y1] in &edges[first..] {
        bounds = union(bounds, [x0.min(x1), y0.min(y1), x0.max(x1), y0.max(y1)]);
    }
    Ok(bounds)
}

/// Partition dense flattened contours (>32 edges) into a page-space regular cell grid
/// with exact left-to-right per-row backdrop winding and X-wall crossing segments.
fn build_spatial_grid(raw_edges: &[[f32; 4]], bounds: Bounds, out_edges: &mut Vec<[f32; 4]>) -> Option<u32> {
    let non_horiz_count = raw_edges.iter().filter(|e| e[1] != e[3]).count();
    if non_horiz_count <= 32 {
        return None;
    }
    let pad = 1e-3_f32;
    let ox = bounds[0] - pad;
    let oy = bounds[1] - pad;
    let max_x = bounds[2] + pad;
    let max_y = bounds[3] + pad;
    let bw = (max_x - ox).max(1e-3);
    let bh = (max_y - oy).max(1e-3);
    let target_cells = (non_horiz_count as f32 / 10.0).clamp(4.0, 2048.0);
    let aspect = (bw / bh).clamp(0.05, 20.0);
    let mut cols = ((target_cells * aspect).sqrt().round() as u32).clamp(1, 64);
    while cols > 1 && bw / (cols as f32) < 2.0 {
        cols -= 1;
    }
    let mut rows = ((target_cells / aspect).sqrt().round() as u32).clamp(1, 64);
    while rows > 1 && bh / (rows as f32) < 2.0 {
        rows -= 1;
    }
    if cols * rows <= 1 {
        return None;
    }

    let cell_w = bw / cols as f32;
    let cell_h = bh / rows as f32;
    let inv_w = 1.0 / cell_w;
    let inv_h = 1.0 / cell_h;

    let mut row_deltas = vec![0i32; (rows as usize) * (cols as usize + 1)];
    let mut cell_segs: Vec<Vec<[f32; 4]>> = vec![Vec::new(); (rows * cols) as usize];
    let mut emitted_segs: usize = 0;

    for &[x0, y0, x1, y1] in raw_edges {
        if y0 == y1 {
            // Horizontal segments still update left-wall winding when crossing a column boundary inside a row.
            if cols <= 1 || x0 == x1 || y0 <= oy || y0 >= max_y {
                continue;
            }
            let gy_i = ((y0 - oy) * inv_h).floor() as i32;
            if gy_i < 0 || gy_i >= rows as i32 {
                continue;
            }
            let gy = gy_i as u32;
            let cy0 = oy + gy as f32 * cell_h;
            let cy1 = if gy + 1 == rows { max_y } else { oy + (gy + 1) as f32 * cell_h };
            if y0 <= cy0 || y0 >= cy1 {
                continue;
            }
            let xmin = x0.min(x1);
            let xmax = x0.max(x1);
            let gx_min = (((xmin - ox) * inv_w).floor() as i32).clamp(1, cols as i32 - 1) as u32;
            let gx_max = (((xmax - ox) * inv_w).ceil() as i32).clamp(0, cols as i32 - 1) as u32;
            for gx in gx_min..=gx_max {
                if gx == 0 {
                    continue;
                }
                let cx = ox + gx as f32 * cell_w;
                if x0 <= cx && cx < x1 {
                    cell_segs[(gy * cols + gx) as usize].push([cx, cy1, cx, y0]);
                    emitted_segs += 1;
                } else if x1 <= cx && cx < x0 {
                    cell_segs[(gy * cols + gx) as usize].push([cx, y0, cx, cy1]);
                    emitted_segs += 1;
                }
            }
            if emitted_segs > 1_000_000 {
                return None;
            }
            continue;
        }

        let (ax, ay, bx, by, dir) = if y0 < y1 {
            (x0, y0, x1, y1, 1i32)
        } else {
            (x1, y1, x0, y0, -1i32)
        };
        let slope = (bx - ax) / (by - ay);

        // Rule 1: Update per-row backdrop winding at each row top y = cy0.
        for gy in 0..rows {
            let cy0 = oy + gy as f32 * cell_h;
            if ay <= cy0 && cy0 < by {
                let x_top = ax + (cy0 - ay) * slope;
                let gx_start = if x_top < ox {
                    0usize
                } else {
                    let g = ((x_top - ox) * inv_w).floor() as i32;
                    let cx_g = ox + g as f32 * cell_w;
                    let start = if x_top == cx_g && bx < ax { g } else { g + 1 };
                    start.clamp(0, cols as i32) as usize
                };
                if gx_start < cols as usize {
                    row_deltas[gy as usize * (cols as usize + 1) + gx_start] += dir;
                }
            }
        }

        // Rule 2: Clip segment to overlapping row/column cells and add column-wall crossings.
        let gy_min = (((ay - oy) * inv_h).floor() as i32).clamp(0, rows as i32 - 1) as u32;
        let gy_max = (((by - oy) * inv_h).floor() as i32).clamp(0, rows as i32 - 1) as u32;
        for gy in gy_min..=gy_max {
            let cy0 = oy + gy as f32 * cell_h;
            let cy1 = if gy + 1 == rows { max_y } else { oy + (gy + 1) as f32 * cell_h };
            let ry0 = ay.max(cy0);
            let ry1 = by.min(cy1);
            if ry0 >= ry1 {
                continue;
            }
            let rx0 = if ry0 == ay { ax } else { ax + (ry0 - ay) * slope };
            let rx1 = if ry1 == by { bx } else { ax + (ry1 - ay) * slope };
            let xmin = rx0.min(rx1);
            let xmax = rx0.max(rx1);
            let gx_min = (((xmin - ox) * inv_w).floor() as i32).clamp(0, cols as i32 - 1) as u32;
            let gx_max = (((xmax - ox) * inv_w).floor() as i32).clamp(0, cols as i32 - 1) as u32;

            for gx in gx_min..=gx_max {
                let cx0 = ox + gx as f32 * cell_w;
                let cx1 = if gx + 1 == cols { max_x } else { ox + (gx + 1) as f32 * cell_w };

                // Vertical wall crossing at left wall x = cx0 (inside [cy0, cy1)).
                if gx > 0 && ((rx0 <= cx0 && cx0 < rx1) || (rx1 <= cx0 && cx0 < rx0)) {
                    let y_hit = if rx1 == rx0 {
                        ry0
                    } else {
                        ry0 + ((cx0 - rx0) / (rx1 - rx0)) * (ry1 - ry0)
                    };
                    if (y_hit > cy0 || (rx0 != cx0 && y_hit == cy0)) && y_hit < cy1 {
                        let bucket = &mut cell_segs[(gy * cols + gx) as usize];
                        let wall_dir = if rx0 < rx1 { -dir } else { dir };
                        if wall_dir < 0 {
                            bucket.push([cx0, cy1, cx0, y_hit]);
                        } else {
                            bucket.push([cx0, y_hit, cx0, cy1]);
                        }
                        emitted_segs += 1;
                    }
                }

                if xmax < cx0 || xmin >= cx1 || (xmax == cx0 && rx0 != rx1) {
                    continue;
                }
                let (t0, t1) = if (rx1 - rx0).abs() < 1e-12 {
                    if rx0 >= cx0 && rx0 < cx1 { (0.0f32, 1.0f32) } else { continue; }
                } else {
                    let ta = (cx0 - rx0) / (rx1 - rx0);
                    let tb = (cx1 - rx0) / (rx1 - rx0);
                    (ta.min(tb).max(0.0), ta.max(tb).min(1.0))
                };
                if t0 >= t1 {
                    continue;
                }
                let sx0 = if t0 == 0.0 {
                    rx0
                } else if rx0 < rx1 {
                    cx0
                } else {
                    cx1
                };
                let sx1 = if t1 == 1.0 {
                    rx1
                } else if rx0 < rx1 {
                    cx1
                } else {
                    cx0
                };
                let sy0 = if t0 == 0.0 { ry0 } else { ry0 + t0 * (ry1 - ry0) };
                let sy1 = if t1 == 1.0 { ry1 } else { ry0 + t1 * (ry1 - ry0) };
                if sy0 >= sy1 {
                    continue;
                }
                let bucket = &mut cell_segs[(gy * cols + gx) as usize];
                if dir > 0 {
                    bucket.push([sx0, sy0, sx1, sy1]);
                } else {
                    bucket.push([sx1, sy1, sx0, sy0]);
                }
                emitted_segs += 1;
            }
            if emitted_segs > 1_000_000 {
                return None;
            }
        }
    }

    let header_off = out_edges.len();
    let table_off = header_off + 2;
    let total_cells = (rows * cols) as usize;
    if out_edges.len() + 2 + total_cells + emitted_segs > MAX_EDGES {
        return None;
    }

    out_edges.push([ox, oy, inv_w, inv_h]);
    out_edges.push([
        f32::from_bits(cols),
        f32::from_bits(rows),
        f32::from_bits(table_off as u32),
        0.0,
    ]);
    out_edges.resize(table_off + total_cells, [0.0; 4]);

    for gy in 0..rows as usize {
        let mut backdrop = 0i32;
        for gx in 0..cols as usize {
            backdrop += row_deltas[gy * (cols as usize + 1) + gx];
            let cell_idx = gy * cols as usize + gx;
            let seg_start = out_edges.len() as u32;
            let seg_count = cell_segs[cell_idx].len() as u32;
            if seg_count > 0 {
                out_edges.extend_from_slice(&cell_segs[cell_idx]);
            }
            out_edges[table_off + cell_idx] = [
                f32::from_bits(seg_start),
                f32::from_bits(seg_count),
                f32::from_bits(backdrop as u32),
                0.0,
            ];
        }
    }

    Some((out_edges.len() - header_off) as u32)
}

fn inverse([a, b, c, d, x, y]: Matrix) -> Result<Matrix, &'static str> {
    let det = a * d - b * c;
    let result = [d / det, -b / det, -c / det, a / det,
                  (c * y - d * x) / det, (b * x - a * y) / det];
    if !result.iter().all(|v| v.is_finite()) { return Err("singular gradient transform"); }
    Ok(result)
}

impl Scene {
    // Experimental rule for sampled vector spans. Dense opaque strips inside
    // a fractional-opacity group benefit from resolving coverage together.
    #[allow(dead_code)]
    pub fn needs_sample_compositing(&self) -> bool {
        self.needs_sample_compositing_in(0, self.commands.len())
    }

    pub fn needs_sample_compositing_in(&self, start: usize, end: usize) -> bool {
        let end = end.min(self.commands.len());
        let start = start.min(end);
        self.commands[start..end].iter().enumerate().any(|(rel, group)| {
            let index = start + rel;
            matches!(group.kind, 3 | 4) && f32::from_bits(group.color_or_opacity) < 1.0 &&
                group.peer as usize > index && (group.peer as usize) < end &&
                self.commands[index + 1..group.peer as usize].iter().filter(|draw| {
                    let b = draw.bounds;
                    let short_side = (b[2] - b[0]).min(b[3] - b[1]);
                    draw.kind == 0 && draw.color_or_opacity >> 24 == 255 &&
                        short_side > 0.0 && short_side <= 2.0
                }).take(32).count() == 32
        })
    }

    pub fn decode(bytes: &[u8]) -> Result<Self, &'static str> {
        let mut input = Input(bytes);
        let header = input.u32()?;
        let ink_page = header & 0x8000_0000 != 0;
        let count = (header & 0x7fff_ffff) as usize;
        if !(1..=262_144).contains(&count) {
            return Err("invalid command count");
        }
        let mut scene = Self {
            commands: Vec::with_capacity(count),
            edges: Vec::new(),
            ink_page,
            image_pixels: Vec::new(),
        };
        if ink_page {
            let words = input.u32()? as usize;
            if !(83521+4913..=1048576).contains(&words) {
                return Err("invalid CMYK page transform");
            }
            scene.image_pixels.push((words-83521-4913) as u32);
            scene.image_pixels.extend(input.take(words*4)?.chunks_exact(4)
                .map(|b| u32::from_le_bytes(b.try_into().unwrap())));
        }
        let mut image_table: HashMap<u32, (u32, u32, u32, u32)> = HashMap::new();
        let mut lum_lut: Option<(u32, u32)> = None;
        let mut raw_scratch: Vec<[f32; 4]> = Vec::new();
        let mut scopes = Vec::<(usize, Bounds, bool)>::new();
        for index in 0..count {
            let kind = input.u32()?;
            let color_or_opacity = input.u32()?;
            let even_odd = input.u32()?;
            let matrix = input.matrix()?;
            let length = input.u32()? as usize;
            let payload = input.take(length)?;
            let first_edge = scene.edges.len();
            let mut command = DrawCommand {
                kind,
                peer: 0,
                first_edge: first_edge as u32,
                edge_count: 0,
                bounds: EMPTY,
                color_or_opacity,
                even_odd,
            };
            if matches!(kind, 1 | 12) && even_odd == 0x4000 {
                stroke::prepare(&mut command, payload, matrix, &mut scene.edges)?;
            } else if matches!(kind, 0 | 1 | 6 | 7 | 8) {
                let mut paint = Input(payload);
                let shape = if matches!(kind, 6 | 7) || (kind == 8 && (even_odd & 4) != 0) {
                    let path_size = paint.u32()? as usize;
                    paint.take(path_size)?
                } else {
                    payload
                };
                raw_scratch.clear();
                path(shape, matrix, &mut raw_scratch, true)?;
                // Fill has no matching scope. Its otherwise unused peer marks simple
                // opaque rectangles, never clip/mask/group content or strokes.
                if kind == 0 && !ink_page && scopes.is_empty() && color_or_opacity >> 24 == 255
                    && raw_scratch.len() == 4 && raw_scratch.iter().all(|e| e[0] == e[2] || e[1] == e[3])
                    && raw_scratch.windows(2).all(|w| w[0][2..] == w[1][..2])
                    && raw_scratch[3][2..] == raw_scratch[0][..2]
                {
                    command.peer = 1;
                }
                for &[x0, y0, x1, y1] in &raw_scratch {
                    if y0 != y1 {
                        command.bounds = union(command.bounds, [
                            x0.min(x1), y0.min(y1), x0.max(x1), y0.max(y1),
                        ]);
                    }
                }
                if let Some(grid_words) = (command.bounds[0] < command.bounds[2] && command.bounds[1] < command.bounds[3])
                    .then(|| build_spatial_grid(&raw_scratch, command.bounds, &mut scene.edges))
                    .flatten()
                {
                    command.edge_count = grid_words;
                    command.even_odd |= SPATIAL_GRID_FLAG;
                } else {
                    for &e in &raw_scratch {
                        if e[1] != e[3] {
                            scene.edges.push(e);
                        }
                    }
                    command.edge_count = (scene.edges.len() - first_edge) as u32;
                }
                if scene.edges.len() > MAX_EDGES {
                    return Err("too many edges");
                }
                if matches!(kind, 6 | 7) {
                    let inverse = inverse(matrix)?;
                    let geometry = paint.matrix()?;
                    if !(2..=256).contains(&color_or_opacity) ||
                        (kind == 7 && (geometry[4] <= 0. || geometry[5] <= 0.)) {
                        return Err("invalid gradient");
                    }
                    command.peer = scene.edges.len() as u32;
                    scene.edges.extend([
                        [inverse[0], inverse[1], inverse[2], inverse[3]],
                        [inverse[4], inverse[5], geometry[4], geometry[5]],
                        [geometry[0], geometry[1], geometry[2], geometry[3]],
                    ]);
                    let mut previous = 0.;
                    for _ in 0..color_or_opacity {
                        let position = f32::from_bits(paint.u32()?);
                        let argb = paint.u32()?;
                        if !(previous..=1.).contains(&position) {
                            return Err("invalid gradient stop");
                        }
                        scene.edges.push([position, f32::from_bits(argb), 0., 0.]);
                        previous = position;
                    }
                    if !paint.0.is_empty() { return Err("trailing gradient data"); }
                } else if kind == 8 && (even_odd & 4) != 0 {
                    let lut_flags = paint.u32()?;
                    let edge = paint.u32()?;
                    if !(2..=65).contains(&edge) {
                        return Err("invalid luminosity lut edge");
                    }
                    let count_lut = (edge as usize) * (edge as usize) * (edge as usize);
                    if lut_flags == 1 {
                        let lut_bytes = paint.take(count_lut)?;
                        let words = count_lut.div_ceil(4);
                        if scene.image_pixels.len() + words > MAX_IMAGE_PIXELS {
                            return Err("luminosity lut budget exceeded");
                        }
                        let word_offset = scene.image_pixels.len() as u32;
                        for chunk in lut_bytes.chunks(4) {
                            let mut buf = [0u8; 4];
                            buf[..chunk.len()].copy_from_slice(chunk);
                            scene.image_pixels.push(u32::from_le_bytes(buf));
                        }
                        lum_lut = Some((word_offset, edge));
                    } else if lut_flags == 0 {
                        let &(_, existing_edge) = lum_lut.as_ref().ok_or("missing luminosity lut")?;
                        if existing_edge != edge {
                            return Err("luminosity lut edge mismatch");
                        }
                    } else {
                        return Err("invalid luminosity lut flags");
                    }
                    if !paint.0.is_empty() { return Err("trailing luminosity lut data"); }
                }
            } else if kind == 11 {
                let opacity = f32::from_bits(color_or_opacity);
                if !(0. ..=1.).contains(&opacity) || even_odd > 7 {
                    return Err("invalid bitmap image");
                }
                let mut img_in = Input(payload);
                let flags = img_in.u32()?;
                let img_id = img_in.u32()?;
                let w = img_in.u32()?;
                let h = img_in.u32()?;
                let left = f32::from_bits(img_in.u32()?);
                let top = f32::from_bits(img_in.u32()?);
                let right = f32::from_bits(img_in.u32()?);
                let bottom = f32::from_bits(img_in.u32()?);
                if w == 0 || h == 0 || w > 8192 || h > 8192 || right <= left || bottom <= top ||
                    ![left, top, right, bottom].into_iter().all(f32::is_finite) {
                    return Err("invalid bitmap dimensions");
                }
                let (uv_left, uv_top, uv_right, uv_bottom) = if (even_odd & 4) != 0 {
                    let cl = f32::from_bits(img_in.u32()?);
                    let ct = f32::from_bits(img_in.u32()?);
                    let cr = f32::from_bits(img_in.u32()?);
                    let cb = f32::from_bits(img_in.u32()?);
                    if cr <= cl || cb <= ct || ![cl, ct, cr, cb].into_iter().all(f32::is_finite) {
                        return Err("invalid pattern cell");
                    }
                    (cl, ct, cr, cb)
                } else {
                    (left, top, right, bottom)
                };
                // Zero denotes BGRA. Otherwise store the first LUT word plus one.
                let mut lut = 0u32;
                if flags == 2 {
                    const WORDS: usize = 17 * 17 * 17 * 17;
                    if scene.image_pixels.len() + WORDS > MAX_IMAGE_PIXELS {
                        return Err("CMYK table exceeds image budget");
                    }
                    lut = scene.image_pixels.len() as u32 + 1;
                    let table = img_in.take(WORDS * 4)?;
                    scene.image_pixels.extend(table.chunks_exact(4).map(|c|
                        u32::from_le_bytes(c.try_into().unwrap())));
                } else if flags == 3 {
                    let id = img_in.u32()?;
                    lut = image_table.get(&id).ok_or("missing CMYK table")?.3;
                    if lut == 0 { return Err("not a CMYK table"); }
                }
                let pixel_offset = if matches!(flags, 1..=3) {
                    let count_px = (w as usize).checked_mul(h as usize).ok_or("bitmap too large")?;
                    let byte_len = count_px.checked_mul(4).ok_or("bitmap too large")?;
                    if scene.image_pixels.len() + count_px > MAX_IMAGE_PIXELS {
                        return Err("image pixel budget exceeded");
                    }
                    let px_bytes = img_in.take(byte_len)?;
                    let offset = scene.image_pixels.len() as u32;
                    scene.image_pixels.reserve(count_px);
                    for chunk in px_bytes.chunks_exact(4) {
                        scene.image_pixels.push(u32::from_le_bytes(chunk.try_into().unwrap()));
                    }
                    image_table.insert(img_id, (offset, w, h, lut));
                    offset
                } else if flags == 0 {
                    let &(offset, ew, eh, table) = image_table.get(&img_id).ok_or("unknown bitmap id")?;
                    lut = table;
                    if ew != w || eh != h {
                        return Err("bitmap dimension mismatch");
                    }
                    offset
                } else {
                    return Err("invalid bitmap flags");
                };
                if !img_in.0.is_empty() {
                    return Err("trailing bitmap data");
                }
                let tx = |x: f32, y: f32| -> Point {
                    [matrix[0] * x + matrix[2] * y + matrix[4], matrix[1] * x + matrix[3] * y + matrix[5]]
                };
                let c0 = tx(left, top);
                let c1 = tx(right, top);
                let c2 = tx(right, bottom);
                let c3 = tx(left, bottom);
                for (p, q) in [(c0, c1), (c1, c2), (c2, c3), (c3, c0)] {
                    if p[1] != q[1] {
                        scene.edges.push([p[0], p[1], q[0], q[1]]);
                        command.bounds = union(command.bounds, [
                            p[0].min(q[0]), p[1].min(q[1]), p[0].max(q[0]), p[1].max(q[1]),
                        ]);
                    }
                }
                command.edge_count = (scene.edges.len() - first_edge) as u32;
                let sx = (uv_right - uv_left) / w as f32;
                let sy = (uv_bottom - uv_top) / h as f32;
                let fwd = [
                    matrix[0] * sx, matrix[1] * sx,
                    matrix[2] * sy, matrix[3] * sy,
                    matrix[0] * uv_left + matrix[2] * uv_top + matrix[4],
                    matrix[1] * uv_left + matrix[3] * uv_top + matrix[5],
                ];
                let inv = inverse(fwd)?;
                command.peer = scene.edges.len() as u32;
                scene.edges.extend([
                    [inv[0], inv[1], inv[2], inv[3]],
                    [inv[4], inv[5], w as f32, h as f32],
                    [f32::from_bits(pixel_offset), f32::from_bits(w), f32::from_bits(h), f32::from_bits(lut)],
                ]);
            } else if kind == 12 {
                if (even_odd & 1) == 0 {
                    command.bounds = flatten_polyline(payload, matrix, false, &mut scene.edges)?;
                } else {
                    let mut h_in = Input(payload);
                    let path_len = h_in.u32()? as usize;
                    let shape = h_in.take(path_len)?;
                    let dash_offset = f32::from_bits(h_in.u32()?);
                    let dash_scale = f32::from_bits(h_in.u32()?);
                    let dash_count = h_in.u32()? as usize;
                    if dash_count == 0 || dash_count > 4096 || !dash_offset.is_finite() || !dash_scale.is_finite() {
                        return Err("invalid dashed hairline");
                    }
                    let mut dashes = Vec::with_capacity(dash_count);
                    for _ in 0..dash_count {
                        let d = f32::from_bits(h_in.u32()?);
                        if !d.is_finite() || d < 0.0 {
                            return Err("invalid dash value");
                        }
                        dashes.push(d);
                    }
                    if !h_in.0.is_empty() {
                        return Err("trailing dashed hairline data");
                    }
                    command.bounds = append_dashed_polyline(
                        shape, matrix, false, dash_offset, dash_scale, &dashes, &mut scene.edges)?;
                }
                command.edge_count = (scene.edges.len() - first_edge) as u32;
                if scene.edges.len() > MAX_EDGES {
                    return Err("too many edges");
                }
            } else if kind == 13 {
                let tri_count = color_or_opacity as usize;
                if tri_count > 65536 || payload.len() != tri_count * 72 {
                    return Err("invalid mesh payload");
                }
                let mut m_in = Input(payload);
                let mut valid = 0u32;
                let tx = |x: f32, y: f32| -> Point {
                    [matrix[0] * x + matrix[2] * y + matrix[4], matrix[1] * x + matrix[3] * y + matrix[5]]
                };
                for _ in 0..tri_count {
                    let ax = f32::from_bits(m_in.u32()?);
                    let ay = f32::from_bits(m_in.u32()?);
                    let ar = f32::from_bits(m_in.u32()?);
                    let ag = f32::from_bits(m_in.u32()?);
                    let ab = f32::from_bits(m_in.u32()?);
                    let aa = f32::from_bits(m_in.u32()?);
                    let bx = f32::from_bits(m_in.u32()?);
                    let by = f32::from_bits(m_in.u32()?);
                    let br = f32::from_bits(m_in.u32()?);
                    let bg = f32::from_bits(m_in.u32()?);
                    let bb = f32::from_bits(m_in.u32()?);
                    let ba = f32::from_bits(m_in.u32()?);
                    let cx = f32::from_bits(m_in.u32()?);
                    let cy = f32::from_bits(m_in.u32()?);
                    let cr = f32::from_bits(m_in.u32()?);
                    let cg = f32::from_bits(m_in.u32()?);
                    let cb = f32::from_bits(m_in.u32()?);
                    let ca = f32::from_bits(m_in.u32()?);
                    let pa = tx(ax, ay);
                    let pb = tx(bx, by);
                    let pc = tx(cx, cy);
                    if ![pa[0], pa[1], pb[0], pb[1], pc[0], pc[1],
                         ar, ag, ab, aa, br, bg, bb, ba, cr, cg, cb, ca].into_iter().all(f32::is_finite) {
                        return Err("non-finite mesh vertex");
                    }
                    let det = (pb[0] - pa[0]) * (pc[1] - pa[1]) - (pb[1] - pa[1]) * (pc[0] - pa[0]);
                    if det.abs() < 1e-12 {
                        continue;
                    }
                    command.bounds = union(command.bounds, [
                        pa[0].min(pb[0]).min(pc[0]),
                        pa[1].min(pb[1]).min(pc[1]),
                        pa[0].max(pb[0]).max(pc[0]),
                        pa[1].max(pb[1]).max(pc[1]),
                    ]);
                    scene.edges.extend([
                        [pa[0], pa[1], pb[0], pb[1]],
                        [pc[0], pc[1], 1.0 / det, 0.0],
                        [ar, ag, ab, aa],
                        [br, bg, bb, ba],
                        [cr, cg, cb, ca],
                    ]);
                    valid += 1;
                }
                command.edge_count = valid;
                if scene.edges.len() > MAX_EDGES {
                    return Err("too many edges");
                }
            } else if kind == 9 {
                let mut transfer = Input(payload);
                if color_or_opacity == 1 || payload.len() != color_or_opacity as usize * 4 {
                    return Err("invalid mask transfer table");
                }
                for _ in 0..color_or_opacity {
                    let value = f32::from_bits(transfer.u32()?);
                    if !(0. ..=1.).contains(&value) { return Err("invalid mask transfer"); }
                    scene.edges.push([value, 0., 0., 0.]);
                }
                if let Some(&(open, _, _)) = scopes.last() {
                    if scene.commands[open].kind == 8 && (scene.commands[open].even_odd & 4) != 0 {
                        let (word_off, edge) = lum_lut.ok_or("missing luminosity lut")?;
                        scene.edges.push([f32::from_bits(word_off), f32::from_bits(edge), 0., 0.]);
                    }
                }
            } else if length != 0 || kind > 15 {
                return Err("unsupported command");
            }
            match kind {
                0 | 6 | 7 | 11 | 12 | 13 => {
                    if let Some((_, bounds, _)) = scopes.last_mut() {
                        *bounds = union(*bounds, command.bounds);
                    }
                }
                1 | 3 | 4 | 8 | 14 => {
                    if scopes.len() == MAX_DEPTH { return Err("too many nested scopes"); }
                    if matches!(kind, 3 | 4) &&
                        (!(0. ..=1.).contains(&f32::from_bits(color_or_opacity)) ||
                         (kind == 3 && ((even_odd & 0xFF) > 15 || (even_odd & !0x1FF) != 0)) ||
                         (kind == 4 && ((even_odd & 0xFF) > 15 || (even_odd & !0x2FF) != 0))) {
                        return Err("invalid opacity or blend mode");
                    }
                    if kind == 8 && (even_odd & !5u32) != 0 { return Err("invalid mask kind"); }
                    scopes.push((index, EMPTY, false));
                }
                9 => {
                    let (open, bounds, marked) = scopes.last_mut().ok_or("unbalanced mask")?;
                    if scene.commands[*open].kind != 8 || *marked { return Err("misplaced mask separator"); }
                    *marked = true;
                    *bounds = EMPTY;
                    command.peer = *open as u32;
                }
                2 | 5 | 10 | 15 => {
                    let (open, raw_bounds, marked) = scopes.pop().ok_or("unbalanced scope")?;
                    let opener_kind = scene.commands[open].kind;
                    let opener_eo = scene.commands[open].even_odd;
                    let opener_bounds = scene.commands[open].bounds;
                    let mut bounds = match (kind, opener_kind) {
                        (2, 1) | (10, 8) if kind != 10 || marked => intersect(opener_bounds, raw_bounds),
                        (5, 3 | 4) | (15, 14) => raw_bounds,
                        _ => return Err("mismatched scope"),
                    };
                    if kind == 5 && opener_kind == 4 && (opener_eo & 0x200) != 0 &&
                            open > 0 && scene.commands[open - 1].kind == 15 {
                        let cov_open = scene.commands[open - 1].peer as usize;
                        bounds = union(scene.commands[cov_open].bounds, bounds);
                        scene.commands[cov_open].bounds = bounds;
                    }
                    let opener = &mut scene.commands[open];
                    opener.bounds = bounds;
                    opener.peer = index as u32;
                    command.bounds = bounds;
                    command.peer = open as u32;
                    if let Some((_, parent, _)) = scopes.last_mut() {
                        *parent = union(*parent, bounds);
                    }
                }
                _ => return Err("unsupported command"),
            }
            scene.commands.push(command);
        }
        if !scopes.is_empty() || !input.0.is_empty() || scene.edges.is_empty() {
            return Err("incomplete or empty vector scene");
        }
        if scene.image_pixels.is_empty() {
            scene.image_pixels.push(0);
        }
        Ok(scene)
    }
}


#[cfg(test)]
mod stroke_coordinate_tests {
    use super::*;

    #[test]
    fn scaled_stroke_keeps_local_units_and_checks_page_bounds() {
        let m = [7.874016e-5, 0., 0., 7.874016e-5, 26.33409, 289.78394];
        let mut shape = vec![1];
        shape.extend(0_f64.to_le_bytes());
        shape.extend(0_f64.to_le_bytes());
        shape.push(2);
        shape.extend(31716490_f64.to_le_bytes());
        shape.extend(0_f64.to_le_bytes());
        let mut edges = Vec::new();
        flatten_polyline(&shape, m, true, &mut edges).unwrap();
        assert_eq!(edges[0][2], 31716490.);
        edges.clear();
        flatten_polyline(&shape, m, false, &mut edges).unwrap();
        assert!((edges[0][2] - 2523.6956).abs() < 0.01);
        let identity = [1., 0., 0., 1., 0., 0.];
        assert!(flatten_polyline(&shape, identity, true, &mut edges).is_err());
        assert!(flatten_polyline(&shape, identity, false, &mut edges).is_err());
        assert!(Input(&[255; 16]).polyline_point(m, true).is_err());
    }
}
