type Point = [f32; 2];
type Bounds = [f32; 4];
type Matrix = [f32; 6];

const EMPTY: Bounds = [f32::MAX, f32::MAX, f32::MIN, f32::MIN];
const MAX_DEPTH: usize = 16;
const CULL_BLOCK: usize = 32; // Matches CullBlock in tiles.hlsl.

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
    pub commands: Vec<DrawCommand>,
    pub edges: Vec<[f32; 4]>,
}

fn is_fill(kind: u32) -> bool {
    matches!(kind, 0 | 6 | 7)
}

impl Scene {
    pub fn sample_mode(&self) -> u32 {
        self.span_sample_mode(0, self.commands.len())
    }

    pub fn span_sample_mode(&self, start: usize, end: usize) -> u32 {
        let slice = &self.commands[start.min(self.commands.len())..end.min(self.commands.len())];
        if slice.iter().any(|c| c.kind >= 6 || (c.kind == 3 && c.even_odd != 0)) {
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
                // Clip open/close and group compositing remain replay barriers.
                if !is_fill(draw.kind) { return EMPTY; }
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

fn line(edges: &mut Vec<[f32; 4]>, from: Point, to: Point) {
    if from[1] != to[1] {
        edges.push([from[0], from[1], to[0], to[1]]);
    }
}

fn cubic(edges: &mut Vec<[f32; 4]>, a: Point, b: Point, c: Point, d: Point, depth: u8) {
    // A two-dimensional bound also catches a collinear curve that turns back.
    // The tolerance is in page units and is about 0.075 px at 300%.
    let flat = (0..2).all(|axis| {
        let span = d[axis] - a[axis];
        (b[axis] - a[axis] - span / 3.0).abs() <= 0.025
            && (c[axis] - d[axis] + span / 3.0).abs() <= 0.025
    });
    if flat || depth == 10 {
        line(edges, a, d);
        return;
    }
    let ab = midpoint(a, b);
    let bc = midpoint(b, c);
    let cd = midpoint(c, d);
    let abc = midpoint(ab, bc);
    let bcd = midpoint(bc, cd);
    let center = midpoint(abc, bcd);
    cubic(edges, a, ab, abc, center, depth + 1);
    cubic(edges, center, bcd, cd, d, depth + 1);
}

fn path(data: &[u8], matrix: Matrix, edges: &mut Vec<[f32; 4]>) -> Result<(), &'static str> {
    let mut input = Input(data);
    let mut subpath = None;
    while !input.0.is_empty() {
        let tag = input.take(1)?[0];
        if tag == 1 || tag == 4 {
            if let Some((start, current)) = subpath.take() {
                line(edges, current, start);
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
                    line(edges, current, next);
                    next
                }
                3 => {
                    let first = input.point(matrix)?;
                    let second = input.point(matrix)?;
                    let next = input.point(matrix)?;
                    cubic(edges, current, first, second, next, 0);
                    next
                }
                _ => return Err("unrecognized path operation"),
            };
            subpath = Some((start, next));
        }
        if edges.len() > 4_000_000 {
            return Err("too many flattened edges");
        }
    }
    if let Some((start, current)) = subpath {
        line(edges, current, start);
    }
    Ok(())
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
        let count = input.u32()? as usize;
        if !(1..=262_144).contains(&count) {
            return Err("invalid command count");
        }
        let mut scene = Self { commands: Vec::with_capacity(count), edges: Vec::new() };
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
            if is_fill(kind) || kind == 1 || kind == 8 {
                let mut paint = Input(payload);
                let shape = if matches!(kind, 6 | 7) {
                    let path_size = paint.u32()? as usize;
                    paint.take(path_size)?
                } else {
                    payload
                };
                path(shape, matrix, &mut scene.edges)?;
                let edges = &scene.edges[first_edge..];
                command.edge_count = edges.len() as u32;
                for &[x0, y0, x1, y1] in edges {
                    command.bounds = union(command.bounds, [
                        x0.min(x1), y0.min(y1), x0.max(x1), y0.max(y1),
                    ]);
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
            } else if length != 0 || kind > 10 {
                return Err("unsupported command");
            }
            match kind {
                0 | 6 | 7 => {
                    if let Some((_, bounds, _)) = scopes.last_mut() {
                        *bounds = union(*bounds, command.bounds);
                    }
                }
                1 | 3 | 4 | 8 => {
                    if scopes.len() == MAX_DEPTH { return Err("too many nested scopes"); }
                    if matches!(kind, 3 | 4) &&
                        (!(0. ..=1.).contains(&f32::from_bits(color_or_opacity)) ||
                         (kind == 3 && ((even_odd & 0xFF) > 11 || (even_odd & !0x1FF) != 0)) ||
                         (kind == 4 && even_odd != 0)) {
                        return Err("invalid opacity or blend mode");
                    }
                    if kind == 8 && even_odd > 1 { return Err("invalid mask kind"); }
                    scopes.push((index, EMPTY, false));
                }
                9 => {
                    let (open, bounds, marked) = scopes.last_mut().ok_or("unbalanced mask")?;
                    if scene.commands[*open].kind != 8 || *marked { return Err("misplaced mask separator"); }
                    *marked = true;
                    *bounds = EMPTY;
                    command.peer = *open as u32;
                }
                2 | 5 | 10 => {
                    let (open, bounds, marked) = scopes.pop().ok_or("unbalanced scope")?;
                    let opener = &mut scene.commands[open];
                    let bounds = match (kind, opener.kind) {
                        (2, 1) | (10, 8) if kind != 10 || marked => intersect(opener.bounds, bounds),
                        (5, 3 | 4) => bounds,
                        _ => return Err("mismatched scope"),
                    };
                    opener.bounds = bounds;
                    opener.peer = index as u32;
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
        Ok(scene)
    }
}
