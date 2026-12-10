#define Signature "RootConstants(num32BitConstants=13,b0), SRV(t0), SRV(t1), UAV(u0), UAV(u1), UAV(u2), UAV(u3), SRV(t2), UAV(u4), SRV(t3)"

struct Command {
    uint kind;
    uint peer;
    uint firstEdge;
    uint edgeCount;
    float4 bounds;
    uint value;
    uint evenOdd;
};

cbuffer Frame : register(b0) {
    uint width;
    uint height;
    uint cmdStart;
    uint cmdEnd;
    uint tilesAcross;
    float zoom;
    float pageLeft;
    float pageTop;
    uint background;
    uint sampleCompositing;
    uint indirect;
    uint outputStride;
    uint listCapacity;
};

StructuredBuffer<Command> commands : register(t0);
StructuredBuffer<float4> edges : register(t1);
StructuredBuffer<float4> fillBlockBounds : register(t2);
StructuredBuffer<uint> imagePixels : register(t3);
RWStructuredBuffer<uint> tileLists : register(u0);
RWStructuredBuffer<uint> outputPixels : register(u1);
RWStructuredBuffer<uint> dispatchArgs : register(u2);
RWStructuredBuffer<uint> activeTiles : register(u3);
RWStructuredBuffer<uint2> tileMeta : register(u4);

static const uint Fill = 0;
static const uint ClipBegin = 1;
static const uint ClipEnd = 2;
static const uint IsolatedBegin = 3;
static const uint NonisolatedBegin = 4;
static const uint GroupEnd = 5;
static const uint LinearGradient = 6;
static const uint RadialGradient = 7;
static const uint MaskBegin = 8;
static const uint MaskReady = 9;
static const uint MaskEnd = 10;
static const uint BitmapImage = 11;
static const uint SpatialGridFlag = 0x10000u;

bool isFill(uint kind) {
    return kind == Fill || kind == LinearGradient || kind == RadialGradient || kind == BitmapImage;
}
static const uint TileSize = 8;
static const uint CullBlock = 32;

[RootSignature(Signature)]
[numthreads(1, 1, 1)]
void InitDispatch() {
    dispatchArgs[0] = 0;
    dispatchArgs[1] = 1;
    dispatchArgs[2] = 1;
    dispatchArgs[3] = 0;
    dispatchArgs[4] = 0;
}

uint packPaper(uint argb) {
    uint a = argb >> 24;
    uint b = ((argb & 255) * a + 127) / 255;
    uint g = (((argb >> 8) & 255) * a + 127) / 255;
    uint r = (((argb >> 16) & 255) * a + 127) / 255;
    return b | (g << 8) | (r << 16) | (a << 24);
}

void clearEmptyTile(uint2 corner) {
    uint paper = packPaper(background);
    for (uint y = corner.y; y < min(corner.y + TileSize, height); ++y)
        for (uint x = corner.x; x < min(corner.x + TileSize, width); ++x)
            outputPixels[y * outputStride + x] = paper;
}

[RootSignature(Signature)]
[numthreads(8, 8, 1)]
void BinCountTiles(uint3 tile : SV_DispatchThreadID) {
    uint2 corner = tile.xy * TileSize;
    if (corner.x >= width || corner.y >= height) {
        return;
    }
    float2 origin = float2(pageLeft, pageTop);
    float2 lo = float2(corner) / zoom + origin;
    float2 hi = float2(corner + TileSize) / zoom + origin;
    uint tileId = tile.y * tilesAcross + tile.x;
    uint count = 0;
    uint index = cmdStart;
    while (index < cmdEnd) {
        if (index % CullBlock == 0 && index + CullBlock <= cmdEnd) {
            float4 bounds = fillBlockBounds[index / CullBlock];
            if (bounds.x <= bounds.z && (any(bounds.xy >= hi) || any(bounds.zw <= lo))) {
                index += CullBlock;
                continue;
            }
        }
        Command item = commands[index];
        if (item.kind != ClipEnd && item.kind != GroupEnd &&
            item.kind != MaskReady && item.kind != MaskEnd &&
            (any(item.bounds.xy >= hi) || any(item.bounds.zw <= lo))) {
            index = isFill(item.kind) ? index + 1 : item.peer + 1;
        } else {
            ++count;
            ++index;
        }
    }
    if (count > 0) {
        uint offset;
        InterlockedAdd(dispatchArgs[3], count, offset);
        if (offset + count <= listCapacity) {
            tileMeta[tileId] = uint2(offset, count);
            if (indirect) {
                uint slot;
                InterlockedAdd(dispatchArgs[0], 1, slot);
                activeTiles[slot] = tileId;
            }
        } else {
            InterlockedOr(dispatchArgs[4], 1);
            tileMeta[tileId] = uint2(0, 0);
            if (indirect) {
                clearEmptyTile(corner);
            }
        }
    } else {
        tileMeta[tileId] = uint2(0, 0);
        if (indirect) {
            clearEmptyTile(corner);
        }
    }
}

[RootSignature(Signature)]
[numthreads(8, 8, 1)]
void BinFillTiles(uint3 tile : SV_DispatchThreadID) {
    uint2 corner = tile.xy * TileSize;
    if (corner.x >= width || corner.y >= height) {
        return;
    }
    uint tileId = tile.y * tilesAcross + tile.x;
    uint2 meta = tileMeta[tileId];
    if (meta.y == 0) {
        return;
    }
    float2 origin = float2(pageLeft, pageTop);
    float2 lo = float2(corner) / zoom + origin;
    float2 hi = float2(corner + TileSize) / zoom + origin;
    uint written = 0;
    uint index = cmdStart;
    while (index < cmdEnd) {
        if (index % CullBlock == 0 && index + CullBlock <= cmdEnd) {
            float4 bounds = fillBlockBounds[index / CullBlock];
            if (bounds.x <= bounds.z && (any(bounds.xy >= hi) || any(bounds.zw <= lo))) {
                index += CullBlock;
                continue;
            }
        }
        Command item = commands[index];
        if (item.kind != ClipEnd && item.kind != GroupEnd &&
            item.kind != MaskReady && item.kind != MaskEnd &&
            (any(item.bounds.xy >= hi) || any(item.bounds.zw <= lo))) {
            index = isFill(item.kind) ? index + 1 : item.peer + 1;
        } else {
            if (written < meta.y) {
                tileLists[meta.x + written] = index;
            }
            ++written;
            ++index;
        }
    }
}

float4 color(uint argb) {
    float4 rgba = float4((argb >> 16) & 255, (argb >> 8) & 255,
                        argb & 255, argb >> 24) / 255.0;
    rgba.rgb *= rgba.a;
    return rgba;
}

bool4 coverageRow(Command item, float4 x, float y) {
    if (y < item.bounds.y || y >= item.bounds.w ||
        x.w < item.bounds.x || x.x >= item.bounds.z) {
        return false;
    }
    if ((item.evenOdd & SpatialGridFlag) != 0) {
        float4 h0 = edges[item.firstEdge];
        uint4 h1 = asuint(edges[item.firstEdge + 1]);
        uint cols = h1.x;
        uint rows = h1.y;
        uint tableOff = h1.z;
        uint gy = uint(clamp(floor((y - h0.y) * h0.w), 0.0, float(rows - 1)));
        bool4 covered = false;
        [unroll]
        for (uint lane = 0; lane < 4; ++lane) {
            float sx = x[lane];
            if (sx < item.bounds.x || sx >= item.bounds.z) {
                covered[lane] = false;
                continue;
            }
            uint gx = uint(clamp(floor((sx - h0.x) * h0.z), 0.0, float(cols - 1)));
            uint4 cell = asuint(edges[tableOff + gy * cols + gx]);
            int winding = int(cell.z);
            for (uint i = 0; i < cell.y; ++i) {
                float4 edge = edges[cell.x + i];
                if (y >= min(edge.y, edge.w) && y < max(edge.y, edge.w)) {
                    float cut = edge.x + (y - edge.y) * (edge.z - edge.x) / (edge.w - edge.y);
                    int direction = edge.y < edge.w ? 1 : -1;
                    if (cut <= sx) winding += direction;
                }
            }
            covered[lane] = (item.evenOdd & 1u) != 0 ? (winding & 1) != 0 : winding != 0;
        }
        return covered;
    }
    int4 winding = 0;
    for (uint i = 0; i < item.edgeCount; ++i) {
        float4 edge = edges[item.firstEdge + i];
        if (y >= min(edge.y, edge.w) && y < max(edge.y, edge.w)) {
            float cut = edge.x + (y - edge.y) * (edge.z - edge.x) / (edge.w - edge.y);
            int direction = edge.y < edge.w ? 1 : -1;
            winding += int4(x < cut) * direction;
        }
    }
    return (item.evenOdd & 1u) != 0 ? (winding & 1) != 0 : winding != 0;
}

float edgeAnalyticArea(float4 edge, float left, float top, float right, float bottom) {
    if (edge.y == edge.w) return 0.0;
    float ax, ay, bx, by, dir;
    if (edge.y < edge.w) {
        ax = edge.x; ay = edge.y; bx = edge.z; by = edge.w; dir = 1.0;
    } else {
        ax = edge.z; ay = edge.w; bx = edge.x; by = edge.y; dir = -1.0;
    }
    float ya = max(ay, top);
    float yb = min(by, bottom);
    if (ya >= yb) return 0.0;
    float slope = (bx - ax) / (by - ay);
    float xa = ax + (ya - ay) * slope;
    float xb = ax + (yb - ay) * slope;
    float xlo = min(xa, xb);
    float xhi = max(xa, xb);
    float w = right - left;
    float h = yb - ya;
    if (xlo >= right) return 0.0;
    if (xhi <= left) return dir * w * h;
    float dx = xhi - xlo;
    if (dx < 1e-6) return dir * (right - xlo) * h;
    float hLeft = h * saturate((left - xlo) / dx);
    float c0 = clamp(xlo, left, right);
    float c1 = clamp(xhi, left, right);
    float hMid = h * (c1 - c0) / dx;
    return dir * (w * hLeft + (right - 0.5 * (c0 + c1)) * hMid);
}

float applyWinding(float signedArea, uint evenOdd) {
    if ((evenOdd & 1u) != 0) {
        return abs(signedArea - 2.0 * round(0.5 * signedArea));
    }
    return saturate(abs(signedArea));
}

float pixelCoverageEvenOdd(Command item, float left, float top, float step) {
    float right = left + step;
    float bottom = top + step;
    if (right <= item.bounds.x || left >= item.bounds.z ||
        bottom <= item.bounds.y || top >= item.bounds.w) {
        return 0.0;
    }
    static const float shifts[8] = {
        0.1875, 0.6875, 0.4375, 0.9375,
        0.0625, 0.5625, 0.3125, 0.8125
    };
    uint covered = 0;
    for (uint row = 0; row < 8; ++row) {
        float4 x = left + (float4(0.0, 1.0, 2.0, 3.0) + shifts[row]) * (0.25 * step);
        float y = top + (float(row) + 0.5) * (0.125 * step);
        bool4 hit = coverageRow(item, x, y);
        covered += uint(hit.x) + uint(hit.y) + uint(hit.z) + uint(hit.w);
    }
    return float(covered) * (1.0 / 32.0);
}

float pixelCoverageAnalytic(Command item, float left, float top, float step) {
    if ((item.evenOdd & 1u) != 0) {
        return pixelCoverageEvenOdd(item, left, top, step);
    }
    float right = left + step;
    float bottom = top + step;
    if (right <= item.bounds.x || left >= item.bounds.z ||
        bottom <= item.bounds.y || top >= item.bounds.w) {
        return 0.0;
    }
    float invPixArea = rcp(max(step * step, 1e-12));
    if ((item.evenOdd & SpatialGridFlag) == 0) {
        float area = 0.0;
        for (uint i = 0; i < item.edgeCount; ++i) {
            area += edgeAnalyticArea(edges[item.firstEdge + i], left, top, right, bottom);
        }
        return applyWinding(area * invPixArea, item.evenOdd);
    }
    float4 h0 = edges[item.firstEdge];
    uint4 h1 = asuint(edges[item.firstEdge + 1]);
    uint cols = h1.x;
    uint rows = h1.y;
    uint tableOff = h1.z;
    float cellW = rcp(h0.z);
    float cellH = rcp(h0.w);
    float pL = max(left, item.bounds.x);
    float pT = max(top, item.bounds.y);
    float pR = min(right, item.bounds.z);
    float pB = min(bottom, item.bounds.w);
    if (pR <= pL || pB <= pT) return 0.0;
    uint gx0 = uint(clamp(floor((pL - h0.x) * h0.z), 0.0, float(cols - 1)));
    uint gx1 = uint(clamp(floor((pR - h0.x) * h0.z), float(gx0), float(cols - 1)));
    uint gy0 = uint(clamp(floor((pT - h0.y) * h0.w), 0.0, float(rows - 1)));
    uint gy1 = uint(clamp(floor((pB - h0.y) * h0.w), float(gy0), float(rows - 1)));
    float totalCov = 0.0;
    for (uint gy = gy0; gy <= gy1; ++gy) {
        float cT = h0.y + float(gy) * cellH;
        float cB = h0.y + float(gy + 1) * cellH;
        float sT = max(pT, cT);
        float sB = min(pB, cB);
        if (sB <= sT) continue;
        for (uint gx = gx0; gx <= gx1; ++gx) {
            float cL = h0.x + float(gx) * cellW;
            float cR = h0.x + float(gx + 1) * cellW;
            float sL = max(pL, cL);
            float sR = min(pR, cR);
            if (sR <= sL) continue;
            float sArea = (sR - sL) * (sB - sT);
            uint4 cell = asuint(edges[tableOff + gy * cols + gx]);
            int backdrop = int(cell.z);
            if (cell.y == 0) {
                totalCov += applyWinding(float(backdrop), item.evenOdd) * sArea;
            } else {
                float area = float(backdrop) * sArea;
                for (uint i = 0; i < cell.y; ++i) {
                    area += edgeAnalyticArea(edges[cell.x + i], sL, sT, sR, sB);
                }
                totalCov += applyWinding(area / sArea, item.evenOdd) * sArea;
            }
        }
    }
    return saturate(totalCov * invPixArea);
}

float pixelCoverage(Command item, float4 x, float top, float step, bool scanline) {
    float left = x.x - step * 0.125;
    return pixelCoverageAnalytic(item, left, top, step);
}

float4 drawWithAveragedCoverage(uint start, uint count, float4 x, float top, float step, float4 paper, bool scanline) {
    float4 result = paper;
    float4 backdrop[32];
    uint depth = 0;
    for (uint i = 0; i < count; ++i) {
        Command item = commands[tileLists[start + i]];
        if (item.kind == Fill) {
            float4 ink = color(item.value) * pixelCoverage(item, x, top, step, scanline);
            result = ink + result * (1.0 - ink.a);
        } else if (item.kind == ClipEnd || item.kind == GroupEnd) {
            Command open = commands[item.peer];
            float4 previous = backdrop[--depth];
            if (item.kind == ClipEnd) {
                result = lerp(previous, result, pixelCoverage(open, x, top, step, scanline));
            } else if (open.kind == IsolatedBegin) {
                result *= asfloat(open.value);
                result += previous * (1.0 - result.a);
            } else {
                result = lerp(previous, result, asfloat(open.value));
            }
        } else {
            backdrop[depth++] = result;
            if (item.kind == IsolatedBegin) {
                result = 0;
            }
        }
        result = round(saturate(result) * 255.0) / 255.0;
    }
    return result;
}

float4 straightColor(uint argb) {
    return float4((argb >> 16) & 255, (argb >> 8) & 255,
                  argb & 255, argb >> 24) / 255.0;
}

float4 gradientColor(Command item, float2 position) {
    uint offset = item.peer;
    float4 transform = edges[offset];
    float4 translationAndRadii = edges[offset + 1];
    float4 geometry = edges[offset + 2];
    float2 local = position.x * transform.xy + position.y * transform.zw + translationAndRadii.xy;
    float t;
    if (item.kind == LinearGradient) {
        float2 axis = geometry.zw - geometry.xy;
        t = dot(local - geometry.xy, axis) / max(dot(axis, axis), 1e-20);
    } else {
        float2 focus = (geometry.zw - geometry.xy) / translationAndRadii.zw;
        float2 delta = (local - geometry.zw) / translationAndRadii.zw;
        // Solve |focus + delta / t| = 1 for the forward ray intersection.
        float a = max(1.0 - dot(focus, focus), 1e-8);
        float b = dot(focus, delta);
        t = (b + sqrt(max(b * b + a * dot(delta, delta), 0.0))) / a;
    }
    t = saturate(t);
    uint firstStop = offset + 3;
    uint lo = 0, hi = item.value - 1;
    while (hi - lo > 1) {
        uint mid = (lo + hi) / 2;
        if (t < edges[firstStop + mid].x) hi = mid;
        else lo = mid;
    }
    float2 first = edges[firstStop + lo].xy;
    float2 last = edges[firstStop + hi].xy;
    float weight = last.x > first.x ? saturate((t - first.x) / (last.x - first.x)) : (t >= last.x);
    float4 ink = lerp(straightColor(asuint(first.y)), straightColor(asuint(last.y)), weight);
    return float4(ink.rgb * ink.a, ink.a);
}

float4 unpackPBGRA(uint p) {
    return float4((p >> 16) & 255u, (p >> 8) & 255u, p & 255u, p >> 24) / 255.0;
}

float4 sampleBitmapAt(uint pixelOffset, uint imgW, uint imgH, float4 m, float4 tr, float2 pos, bool bilinear) {
    float2 uv = pos.x * m.xy + pos.y * m.zw + tr.xy;
    if (!bilinear) {
        int2 idx = clamp(int2(floor(uv)), int2(0, 0), int2(int(imgW) - 1, int(imgH) - 1));
        return unpackPBGRA(imagePixels[pixelOffset + uint(idx.y) * imgW + uint(idx.x)]);
    }
    float2 tc = clamp(uv - 0.5, float2(0.0, 0.0), float2(float(imgW - 1), float(imgH - 1)));
    uint2 i0 = min(uint2(floor(tc)), uint2(imgW - 1, imgH - 1));
    uint2 i1 = min(i0 + 1u, uint2(imgW - 1, imgH - 1));
    float2 f = frac(tc);
    float4 p00 = unpackPBGRA(imagePixels[pixelOffset + i0.y * imgW + i0.x]);
    float4 p10 = unpackPBGRA(imagePixels[pixelOffset + i0.y * imgW + i1.x]);
    float4 p01 = unpackPBGRA(imagePixels[pixelOffset + i1.y * imgW + i0.x]);
    float4 p11 = unpackPBGRA(imagePixels[pixelOffset + i1.y * imgW + i1.x]);
    return lerp(lerp(p00, p10, f.x), lerp(p01, p11, f.x), f.y);
}

float4 sampleBitmap(Command item, float2 pageCenter, float step) {
    float4 m = edges[item.peer];
    float4 tr = edges[item.peer + 1];
    uint4 meta = asuint(edges[item.peer + 2]);
    uint pixelOffset = meta.x;
    uint imgW = meta.y;
    uint imgH = meta.z;
    bool bilinear = (item.evenOdd & 1u) != 0;
    float texStep = max(length(m.xy), length(m.zw)) * step;
    float4 tex;
    if (bilinear && texStep > 1.5) {
        float2 d = float2(0.25 * step, 0.25 * step);
        tex = 0.25 * (
            sampleBitmapAt(pixelOffset, imgW, imgH, m, tr, pageCenter + float2(-d.x, -d.y), true) +
            sampleBitmapAt(pixelOffset, imgW, imgH, m, tr, pageCenter + float2( d.x, -d.y), true) +
            sampleBitmapAt(pixelOffset, imgW, imgH, m, tr, pageCenter + float2(-d.x,  d.y), true) +
            sampleBitmapAt(pixelOffset, imgW, imgH, m, tr, pageCenter + float2( d.x,  d.y), true)
        );
    } else {
        tex = sampleBitmapAt(pixelOffset, imgW, imgH, m, tr, pageCenter, bilinear);
    }
    return tex * asfloat(item.value);
}

float lum(float3 c) {
    return 0.30 * c.r + 0.59 * c.g + 0.11 * c.b;
}

float3 clipColor(float3 c) {
    float l = lum(c);
    float n = min(c.r, min(c.g, c.b));
    float x = max(c.r, max(c.g, c.b));
    if (n < 0.0) c = l + (c - l) * l / max(l - n, 1e-6);
    if (x > 1.0) c = l + (c - l) * (1.0 - l) / max(x - l, 1e-6);
    return saturate(c);
}

float3 setLum(float3 c, float l) {
    return clipColor(c + (l - lum(c)));
}

float sat(float3 c) {
    return max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));
}

float3 setSat(float3 c, float s) {
    float r = c.r, g = c.g, b = c.b;
    float cmin = min(r, min(g, b));
    float cmax = max(r, max(g, b));
    if (cmax <= cmin) return float3(0.0, 0.0, 0.0);
    float scale = s / (cmax - cmin);
    return (c - cmin) * scale;
}

float3 blendColors(uint mode, float3 backdrop, float3 source) {
    switch (mode) {
    case 1: return backdrop * source;
    case 2: return backdrop + source - backdrop * source;
    case 3: return lerp(2 * backdrop * source, 1 - 2 * (1 - backdrop) * (1 - source), step(0.5, backdrop));
    case 4: return min(backdrop, source);
    case 5: return max(backdrop, source);
    case 6: return select(backdrop <= 0, 0.0, select(source >= 1, 1.0, saturate(backdrop / max(1 - source, 1e-8))));
    case 7: return select(backdrop >= 1, 1.0, select(source <= 0, 0.0, 1 - saturate((1 - backdrop) / max(source, 1e-8))));
    case 8: return lerp(2 * backdrop * source, 1 - 2 * (1 - backdrop) * (1 - source), step(0.5, source));
    case 9: {
        float3 d = lerp(((16 * backdrop - 12) * backdrop + 4) * backdrop,
                        sqrt(backdrop), step(0.25, backdrop));
        return lerp(backdrop - (1 - 2 * source) * backdrop * (1 - backdrop),
                    backdrop + (2 * source - 1) * (d - backdrop), step(0.5, source));
    }
    case 10: return abs(backdrop - source);
    case 11: return backdrop + source - 2 * backdrop * source;
    case 12: return setLum(setSat(source, sat(backdrop)), lum(backdrop));
    case 13: return setLum(setSat(backdrop, sat(source)), lum(backdrop));
    case 14: return setLum(source, lum(backdrop));
    case 15: return setLum(backdrop, lum(source));
    default: return source;
    }
}

float4 composite(float4 backdrop, float4 source, uint mode) {
    float4 result = source + backdrop * (1 - source.a);
    if (mode != 0 && backdrop.a > 0 && source.a > 0) {
        float3 ink = saturate(source.rgb / source.a);
        float3 base = saturate(backdrop.rgb / backdrop.a);
        result.rgb += (blendColors(mode, base, ink) - ink) * backdrop.a * source.a;
    }
    return result;
}

float maskTransfer(Command item, float coverage) {
    if (item.value == 0) return coverage;
    float index = saturate(coverage) * (item.value - 1);
    uint lo = uint(index);
    uint hi = min(lo + 1, item.value - 1);
    return lerp(edges[item.firstEdge + lo].x, edges[item.firstEdge + hi].x, frac(index));
}

float4 drawAdvanced(uint start, uint count, float4 x, float top, float step, float4 paper) {
    float4 result = paper;
    float4 backdrop[32];
    float masks[32];
    uint depth = 0;
    uint copyStack = 0;
    bool copyActive = false;
    float left = x.x - step * 0.125;
    float2 center = float2(left + step * 0.5, top + step * 0.5);
    for (uint i = 0; i < count; ++i) {
        Command item = commands[tileLists[start + i]];
        if (isFill(item.kind)) {
            float cov = pixelCoverageAnalytic(item, left, top, step);
            if (cov > 0.0) {
                float4 ink = item.kind == Fill ? color(item.value) :
                             (item.kind == BitmapImage ? sampleBitmap(item, center, step) : gradientColor(item, center));
                if (copyActive) {
                    result = lerp(result, ink, cov);
                } else {
                    result = composite(result, ink * cov, 0);
                }
            }
        } else if (item.kind == MaskReady) {
            Command open = commands[item.peer];
            // The experimental luminosity mask uses RGB luminance.
            float coverage = open.evenOdd != 0 ? dot(result.rgb, float3(0.30, 0.59, 0.11)) : result.a;
            masks[depth - 1] = round(saturate(
                maskTransfer(item, coverage) * pixelCoverageAnalytic(open, left, top, step)) * 255.0) / 255.0;
            result = backdrop[depth - 1];
        } else if (item.kind == ClipEnd || item.kind == GroupEnd || item.kind == MaskEnd) {
            Command open = commands[item.peer];
            --depth;
            float4 previous = backdrop[depth];
            copyActive = (copyStack & (1u << depth)) != 0;
            if (item.kind == MaskEnd) {
                result = lerp(previous, result, masks[depth]);
            } else if (item.kind == ClipEnd) {
                result = lerp(previous, result, pixelCoverageAnalytic(open, left, top, step));
            } else if (open.kind == IsolatedBegin) {
                uint mode = open.evenOdd & 0xFFu;
                float4 scaled = result * asfloat(open.value);
                result = (mode == 0 && copyActive) ? scaled : composite(previous, scaled, mode);
            } else {
                result = lerp(previous, result, asfloat(open.value));
            }
        } else {
            backdrop[depth] = result;
            if (copyActive) copyStack |= (1u << depth);
            else copyStack &= ~(1u << depth);
            ++depth;
            if (item.kind == IsolatedBegin) {
                result = 0;
                copyActive = (item.evenOdd & 0x100u) != 0;
            } else if (item.kind == NonisolatedBegin) {
                copyActive = false;
            } else if (item.kind == MaskBegin) {
                result = color(item.value);
                copyActive = false;
            } else if (item.kind == ClipBegin && (item.evenOdd & 2u) != 0) {
                copyActive = false;
            }
        }
        result = round(saturate(result) * 255.0) / 255.0;
    }
    return result;
}

// Keep four independent samples through all fills, clips and opacity groups.
// This keeps repeated clipping from shrinking coverage and preserves a full
// pixel when adjacent opaque shapes cover disjoint samples within that pixel.
struct Samples {
    float4 red;
    float4 green;
    float4 blue;
    float4 alpha;
};

Samples spread(float4 rgba) {
    Samples colors;
    colors.red = rgba.r;
    colors.green = rgba.g;
    colors.blue = rgba.b;
    colors.alpha = rgba.a;
    return colors;
}

float4 drawRow(uint start, uint count, float4 x, float y, float4 paper) {
    Samples result = spread(paper);
    Samples backdrop[32];
    bool4 clipStack[32];
    bool4 active = true;
    uint groupDepth = 0;
    uint clipDepth = 0;
    for (uint i = 0; i < count; ++i) {
        Command item = commands[tileLists[start + i]];
        if (item.kind == Fill) {
            if (any(active)) {
                float4 mask = float4(active & coverageRow(item, x, y));
                float4 ink = color(item.value);
                float4 keep = 1.0 - ink.a * mask;
                result.red = result.red * keep + ink.r * mask;
                result.green = result.green * keep + ink.g * mask;
                result.blue = result.blue * keep + ink.b * mask;
                result.alpha = 1.0 - (1.0 - result.alpha) * keep;
            }
        } else if (item.kind == ClipBegin) {
            clipStack[clipDepth++] = active;
            active = active & coverageRow(item, x, y);
        } else if (item.kind == ClipEnd) {
            active = clipStack[--clipDepth];
        } else if (item.kind == GroupEnd) {
            Command open = commands[item.peer];
            Samples previous = backdrop[--groupDepth];
            float opacity = asfloat(open.value);
            if (open.kind == IsolatedBegin) {
                float4 keep = 1.0 - result.alpha * opacity;
                result.red = previous.red * keep + result.red * opacity;
                result.green = previous.green * keep + result.green * opacity;
                result.blue = previous.blue * keep + result.blue * opacity;
                result.alpha = 1.0 - (1.0 - previous.alpha) * keep;
            } else {
                result.red = lerp(previous.red, result.red, opacity);
                result.green = lerp(previous.green, result.green, opacity);
                result.blue = lerp(previous.blue, result.blue, opacity);
                result.alpha = lerp(previous.alpha, result.alpha, opacity);
            }
        } else {
            backdrop[groupDepth++] = result;
            if (item.kind == IsolatedBegin) {
                result = spread(0);
            }
        }
    }
    return float4(dot(result.red, 1), dot(result.green, 1),
                  dot(result.blue, 1), dot(result.alpha, 1));
}

void drawTilePixel(uint3 pixel, uint3 tile, bool scanline) {
    if (pixel.x >= width || pixel.y >= height) {
        return;
    }
    uint2 meta = tileMeta[tile.y * tilesAcross + tile.x];
    uint start = meta.x;
    uint count = meta.y;
    float step = rcp(zoom);
    float2 pixelOrigin = float2(pixel.xy) * step + float2(pageLeft, pageTop);
    float4 x = pixelOrigin.x + float4(0.125, 0.375, 0.625, 0.875) * step;
    float4 paper = color(background);
    float4 result;
    if (!scanline && sampleCompositing == 1) {
        float4 total = 0;
        for (uint row = 0; row < 4; ++row) {
            float y = pixelOrigin.y + (row + 0.5) * 0.25 * step;
            total += drawRow(start, count, x, y, paper);
        }
        result = total / 16.0;
    } else {
        result = drawWithAveragedCoverage(start, count, x, pixelOrigin.y, step, paper, scanline);
    }
    uint4 bytes = uint4(round(saturate(result) * 255.0));
    outputPixels[pixel.y * outputStride + pixel.x] =
        bytes.b | (bytes.g << 8) | (bytes.r << 16) | (bytes.a << 24);
}


[RootSignature(Signature)]
[numthreads(8, 8, 1)]
void DrawTiles(uint3 pixel : SV_DispatchThreadID, uint3 tile : SV_GroupID) {
    if (indirect) {
        uint id = activeTiles[tile.x];
        tile.xy = uint2(id % tilesAcross, id / tilesAcross);
        pixel.xy = tile.xy * TileSize + pixel.xy % TileSize;
    }
    drawTilePixel(pixel, tile, false);
}

[RootSignature(Signature)]
[numthreads(8, 8, 1)]
void DrawScanlines(uint3 pixel : SV_DispatchThreadID, uint3 tile : SV_GroupID) {
    if (indirect) {
        uint id = activeTiles[tile.x];
        tile.xy = uint2(id % tilesAcross, id / tilesAcross);
        pixel.xy = tile.xy * TileSize + pixel.xy % TileSize;
    }
    drawTilePixel(pixel, tile, true);
}

[RootSignature(Signature)]
[numthreads(8, 8, 1)]
void DrawAdvancedTiles(uint3 pixel : SV_DispatchThreadID, uint3 tile : SV_GroupID) {
    if (indirect) {
        uint id = activeTiles[tile.x];
        tile.xy = uint2(id % tilesAcross, id / tilesAcross);
        pixel.xy = tile.xy * TileSize + pixel.xy % TileSize;
    }
    if (pixel.x >= width || pixel.y >= height) return;
    uint2 meta = tileMeta[tile.y * tilesAcross + tile.x];
    float step = rcp(zoom);
    float2 origin = float2(pixel.xy) * step + float2(pageLeft, pageTop);
    float4 x = origin.x + float4(0.125, 0.375, 0.625, 0.875) * step;
    float4 result = drawAdvanced(meta.x, meta.y, x, origin.y, step, color(background));
    uint4 bytes = uint4(round(saturate(result) * 255.0));
    outputPixels[pixel.y * outputStride + pixel.x] =
        bytes.b | (bytes.g << 8) | (bytes.r << 16) | (bytes.a << 24);
}
