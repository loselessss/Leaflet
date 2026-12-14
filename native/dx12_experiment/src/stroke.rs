//! Centerline preparation for the DX12 coverage shader. No widened geometry.
use super::{append_dashed_polyline, inverse, union, DrawCommand, Input, Matrix, EMPTY, MAX_EDGES};

pub(super) fn prepare(
    command: &mut DrawCommand,
    payload: &[u8],
    matrix: Matrix,
    edges: &mut Vec<[f32; 4]>,
) -> Result<(), &'static str> {
    let mut data = Input(payload);
    let len = data.u32()? as usize;
    let path = data.take(len)?;
    let width = f32::from_bits(data.u32()?);
    let limit = f32::from_bits(data.u32()?);
    let style = data.u32()?;
    let phase = f32::from_bits(data.u32()?);
    let count = data.u32()? as usize;
    if !width.is_finite()
        || width <= 0.
        || !limit.is_finite()
        || limit < 1.
        || style > 255
        || !phase.is_finite()
        || count > 4096
        || data.0.len() != count * 4
    {
        return Err("invalid stroke");
    }
    let mut pattern = Vec::with_capacity(count);
    for _ in 0..count {
        let dash = f32::from_bits(data.u32()?);
        if !dash.is_finite() || dash < 0. {
            return Err("invalid stroke dash");
        }
        pattern.push(dash);
    }
    let inv = inverse(matrix)?;
    let radius = 0.5 * width;
    edges.extend([
        [inv[0], inv[1], inv[2], inv[3]],
        [inv[4], inv[5], radius, limit],
    ]);
    command.first_edge = edges.len() as u32;
    let mut lines = Vec::new();
    let mut cursor = Input(path);
    let mut bounds = EMPTY;
    // Preserve move/close boundaries, even when adjacent subpaths touch.
    while !cursor.0.is_empty() {
        let start = cursor.0;
        if cursor.take(1)?[0] != 1 {
            return Err("stroke missing move");
        }
        cursor.take(16)?;
        let mut closed = false;
        while !cursor.0.is_empty() && cursor.0[0] != 1 {
            match cursor.take(1)?[0] {
                2 => {
                    cursor.take(16)?;
                }
                3 => {
                    cursor.take(48)?;
                }
                4 => {
                    closed = true;
                    break;
                }
                _ => return Err("invalid stroke operation"),
            }
        }
        let shape = &start[..start.len() - cursor.0.len()];
        lines.clear();
        let local = append_dashed_polyline(
            shape,
            [1., 0., 0., 1., 0., 0.],
            phase,
            width,
            &pattern,
            &mut lines,
        )?;
        if lines.is_empty() {
            continue;
        }
        if lines.len() > MAX_EDGES.saturating_sub(edges.len()) / 2 {
            return Err("stroke edge limit");
        }
        let pad = radius
            * if style >> 6 == 0 || style >> 6 == 3 {
                limit.max(1.415)
            } else {
                1.415
            };
        for x in [local[0] - pad, local[2] + pad] {
            for y in [local[1] - pad, local[3] + pad] {
                let u = matrix[0] * x + matrix[2] * y + matrix[4];
                let v = matrix[1] * x + matrix[3] * y + matrix[5];
                if !u.is_finite() || !v.is_finite() {
                    return Err("invalid stroke bounds");
                }
                bounds = union(bounds, [u, v, u, v]);
            }
        }
        let n = lines.len();
        for (i, line) in lines.iter().enumerate() {
            let prev = lines[(i + n - 1) % n];
            let next = lines[(i + 1) % n];
            let joined = (i > 0 || closed) && prev[2..] == line[..2];
            let continues = (i + 1 < n || closed) && line[2..] == next[..2];
            let start_cap = if joined {
                4
            } else if count > 0 {
                (style >> 4) & 3
            } else {
                style & 3
            };
            let end_cap = if continues {
                4
            } else if count > 0 {
                (style >> 4) & 3
            } else {
                (style >> 2) & 3
            };
            edges.push(*line);
            edges.push([
                prev[2] - prev[0],
                prev[3] - prev[1],
                (start_cap | end_cap << 3) as f32,
                (style >> 6) as f32,
            ]);
        }
    }
    command.edge_count = ((edges.len() - command.first_edge as usize) / 2) as u32;
    command.bounds = bounds;
    Ok(())
}
