#define Signature "RootConstants(num32BitConstants=18,b0), SRV(t0), SRV(t1), UAV(u0), UAV(u1), UAV(u2), UAV(u3), SRV(t2), UAV(u4), SRV(t3)"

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
    float inv11;
    float inv12;
    float inv21;
    float inv22;
    uint packedTransformFlags;
};

#define transformFlags (packedTransformFlags & 255u)

float2 pagePos(float2 px) {
    return float2(pageLeft + px.x * inv11 + px.y * inv21,
                  pageTop + px.x * inv12 + px.y * inv22);
}

float pixelStepVal() {
    return max(length(float2(inv11, inv12)), length(float2(inv21, inv22)));
}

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
static const uint Hairline = 12;
static const uint Mesh = 13;
static const uint CoverageBegin = 14;
static const uint CoverageEnd = 15;
static const uint SpatialGridFlag = 0x10000u;

bool isFill(uint kind) {
    return kind == Fill || kind == LinearGradient || kind == RadialGradient ||
           kind == BitmapImage || kind == Hairline || kind == Mesh;
}
// Count and scatter must make exactly the same decision for each tile.
bool skipPreviewFill(Command item) {
    uint level = packedTransformFlags >> 8;
    float2 size = item.bounds.zw - item.bounds.xy;
    return level != 0 && item.kind == Fill && item.peer == 1 &&
           all(size > 0) && all(size * zoom < 0.25f * level);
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
    float2 c0 = pagePos(float2(corner));
    float2 c1 = pagePos(float2(corner.x + TileSize, corner.y));
    float2 c2 = pagePos(float2(corner.x, corner.y + TileSize));
    float2 c3 = pagePos(float2(corner + TileSize));
    float2 lo = min(min(c0, c1), min(c2, c3));
    float2 hi = max(max(c0, c1), max(c2, c3));
    float hairPad = pixelStepVal();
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
        if (skipPreviewFill(item)) {
            ++index;
            continue;
        }
        float2 pad = item.kind == Hairline ? hairPad : 0.0;
        if (item.kind != ClipEnd && item.kind != GroupEnd &&
            item.kind != MaskReady && item.kind != MaskEnd && item.kind != CoverageEnd &&
            (any(item.bounds.xy >= hi + pad) || any(item.bounds.zw <= lo - pad))) {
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
    float2 c0 = pagePos(float2(corner));
    float2 c1 = pagePos(float2(corner.x + TileSize, corner.y));
    float2 c2 = pagePos(float2(corner.x, corner.y + TileSize));
    float2 c3 = pagePos(float2(corner + TileSize));
    float2 lo = min(min(c0, c1), min(c2, c3));
    float2 hi = max(max(c0, c1), max(c2, c3));
    float hairPad = pixelStepVal();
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
        if (skipPreviewFill(item)) {
            ++index;
            continue;
        }
        float2 pad = item.kind == Hairline ? hairPad : 0.0;
        if (item.kind != ClipEnd && item.kind != GroupEnd &&
            item.kind != MaskReady && item.kind != MaskEnd && item.kind != CoverageEnd &&
            (any(item.bounds.xy >= hi + pad) || any(item.bounds.zw <= lo - pad))) {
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

float pixelCoverageEvenOdd(Command item, float left, float top, float right, float bottom) {
    if (right <= item.bounds.x || left >= item.bounds.z ||
        bottom <= item.bounds.y || top >= item.bounds.w) {
        return 0.0;
    }
    float w = right - left;
    float h = bottom - top;
    static const float shifts[8] = {
        0.1875, 0.6875, 0.4375, 0.9375,
        0.0625, 0.5625, 0.3125, 0.8125
    };
    uint covered = 0;
    for (uint row = 0; row < 8; ++row) {
        float4 x = left + (float4(0.0, 1.0, 2.0, 3.0) + shifts[row]) * (0.25 * w);
        float y = top + (float(row) + 0.5) * (0.125 * h);
        bool4 hit = coverageRow(item, x, y);
        covered += uint(hit.x) + uint(hit.y) + uint(hit.z) + uint(hit.w);
    }
    return float(covered) * (1.0 / 32.0);
}

float pixelCoverageAnalytic(Command item, float left, float top, float right, float bottom) {
    if ((item.evenOdd & 1u) != 0) {
        return pixelCoverageEvenOdd(item, left, top, right, bottom);
    }
    if (right <= item.bounds.x || left >= item.bounds.z ||
        bottom <= item.bounds.y || top >= item.bounds.w) {
        return 0.0;
    }
    float invPixArea = rcp(max((right - left) * (bottom - top), 1e-12));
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

bool coveragePoint(Command item, float2 pt) {
    if (pt.x < item.bounds.x || pt.x >= item.bounds.z ||
        pt.y < item.bounds.y || pt.y >= item.bounds.w) {
        return false;
    }
    int winding = 0;
    if ((item.evenOdd & SpatialGridFlag) != 0) {
        float4 h0 = edges[item.firstEdge];
        uint4 h1 = asuint(edges[item.firstEdge + 1]);
        uint cols = h1.x;
        uint rows = h1.y;
        uint tableOff = h1.z;
        uint gx = uint(clamp(floor((pt.x - h0.x) * h0.z), 0.0, float(cols - 1)));
        uint gy = uint(clamp(floor((pt.y - h0.y) * h0.w), 0.0, float(rows - 1)));
        uint4 cell = asuint(edges[tableOff + gy * cols + gx]);
        winding = int(cell.z);
        for (uint i = 0; i < cell.y; ++i) {
            float4 edge = edges[cell.x + i];
            if (pt.y >= min(edge.y, edge.w) && pt.y < max(edge.y, edge.w)) {
                float cut = edge.x + (pt.y - edge.y) * (edge.z - edge.x) / (edge.w - edge.y);
                int direction = edge.y < edge.w ? 1 : -1;
                if (cut <= pt.x) winding += direction;
            }
        }
    } else {
        for (uint i = 0; i < item.edgeCount; ++i) {
            float4 edge = edges[item.firstEdge + i];
            if (pt.y >= min(edge.y, edge.w) && pt.y < max(edge.y, edge.w)) {
                float cut = edge.x + (pt.y - edge.y) * (edge.z - edge.x) / (edge.w - edge.y);
                int direction = edge.y < edge.w ? 1 : -1;
                if (pt.x < cut) winding += direction;
            }
        }
    }
    return (item.evenOdd & 1u) != 0 ? (winding & 1) != 0 : winding != 0;
}

float pixelCoverageAffine(Command item, float2 pxOrigin) {
    float2 c0 = pagePos(pxOrigin);
    float2 c1 = pagePos(pxOrigin + float2(1.0, 0.0));
    float2 c2 = pagePos(pxOrigin + float2(0.0, 1.0));
    float2 c3 = pagePos(pxOrigin + float2(1.0, 1.0));
    float2 bLo = min(min(c0, c1), min(c2, c3));
    float2 bHi = max(max(c0, c1), max(c2, c3));
    if (bHi.x <= item.bounds.x || bLo.x >= item.bounds.z ||
        bHi.y <= item.bounds.y || bLo.y >= item.bounds.w) {
        return 0.0;
    }
    static const float shifts[8] = {
        0.1875, 0.6875, 0.4375, 0.9375,
        0.0625, 0.5625, 0.3125, 0.8125
    };
    uint covered = 0;
    for (uint r = 0; r < 8; ++r) {
        float sy = (float(r) + 0.5) * 0.125;
        float sh = shifts[r];
        for (uint c = 0; c < 4; ++c) {
            float sx = (float(c) + sh) * 0.25;
            if (coveragePoint(item, pagePos(pxOrigin + float2(sx, sy)))) {
                ++covered;
            }
        }
    }
    return float(covered) * (1.0 / 32.0);
}

float pixelCoverageBox(Command item, float2 pxOrigin) {
    if (transformFlags == 2u) {
        return pixelCoverageAffine(item, pxOrigin);
    }
    if (transformFlags == 1u) {
        float2 p0 = pagePos(pxOrigin);
        float2 p1 = pagePos(pxOrigin + float2(1.0, 1.0));
        float2 lo = min(p0, p1);
        float2 hi = max(p0, p1);
        return pixelCoverageAnalytic(item, lo.x, lo.y, hi.x, hi.y);
    }
    float step = rcp(zoom);
    float2 lo = float2(pageLeft, pageTop) + pxOrigin * step;
    return pixelCoverageAnalytic(item, lo.x, lo.y, lo.x + step, lo.y + step);
}

// Strokes are tested in their original coordinate system. The inverse
// transform also maps the pixel footprint for zoom and nonuniform scales.
float strokeCoverage(Command item, float2 page, float pixel) {
    if (any(page < item.bounds.xy - pixel) || any(page > item.bounds.zw + pixel))
        return 0;
    float4 inv = edges[item.firstEdge - 2];
    float4 meta = edges[item.firstEdge - 1];
    float2 p = page.x * inv.xy + page.y * inv.zw + meta.xy;
    float r = meta.z;
    float aa = max(pixel * max(length(inv.xy), length(inv.zw)), 1e-7);
    float best = 0;
    [loop] for (uint i = 0; i < item.edgeCount; ++i) {
        uint k = item.firstEdge + i * 2;
        float4 seg = edges[k];
        float4 style = edges[k + 1];
        float2 ab = seg.zw - seg.xy;
        float len = length(ab);
        if (len < 1e-10) continue;
        float2 t = ab / len;
        float2 n = float2(-t.y,t.x);
        float2 q = p - seg.xy;
        float x = dot(q,t), y = abs(dot(q,n));
        uint startCap = uint(style.z) & 7;
        uint endCap = uint(style.z) >> 3;
        uint join = uint(style.w);
        float normalStep = max(pixel * length(float2(dot(n,inv.xy),dot(n,inv.zw))),1e-7);
        float tangentStep = max(pixel * length(float2(dot(t,inv.xy),dot(t,inv.zw))),1e-7);
        float strip = saturate((r-y)/normalStep+.5) - saturate((-r-y)/normalStep+.5);
        float left = x + (startCap==2 ? r : 0);
        float right = len-x + (endCap==2 ? r : 0);
        float coverage = strip * saturate(.5 + left/tangentStep) * saturate(.5 + right/tangentStep);
        if (startCap==1 || endCap==1) {
            float dist = min(startCap==1 ? length(q) : 1e30, endCap==1 ? length(p-seg.zw) : 1e30);
            coverage = max(coverage, saturate(.5+(r-dist)/aa));
        }
        if ((startCap==3 && x<0) || (endCap==3 && x>len)) {
            float along = min(startCap==3 ? x : 1e30, endCap==3 ? len-x : 1e30);
            coverage = max(coverage, min(strip,saturate(.5+(r+along-y)/(aa*1.414214))));
        }
        if (startCap==4 && dot(style.xy,style.xy)>1e-20) {
            float2 u=normalize(style.xy);
            float turn=u.x*t.y-u.y*t.x;
            float2 a=float2(-u.y,u.x)*(turn>0 ? -1 : 1);
            float2 b=n*(turn>0 ? -1 : 1);
            float2 axis=a+b;
            float h=length(axis)*.5;
            if (join==1) {
                coverage=max(coverage,saturate(.5+(r-length(q))/aa));
            } else if (h>1e-5) {
                // Outer wedge of two offset lines. Bevel cuts the tip at the
                // chord, while a miter extends to their intersection.
                float cut = (join==2 || (join==3 && h*meta.w<1)) ? r*h : r*meta.w;
                float side=max(dot(q,a),dot(q,b))-r;
                float bevel=dot(q,axis/(2*h))-cut;
                float wedge=max(-dot(q,u),x);
                float extent = cut < r ? r : min(r/h, length(float2(cut,r)));
                float edge=max(length(q)-extent,max(max(side,bevel),wedge-aa*.5));
                coverage=max(coverage,min(saturate(2*r/aa),saturate(.5-edge/aa)));
            }
        }
        best=max(best,coverage);
        if (best>=1) break;
    }
    return best;
}

float hairlineCoverage(Command item, float2 p, float step) {
    float expand = max(step, 1e-6);
    if (p.x + expand < item.bounds.x || p.x - expand > item.bounds.z ||
        p.y + expand < item.bounds.y || p.y - expand > item.bounds.w) {
        return 0.0;
    }
    float minDistSq = 1e20;
    for (uint i = 0; i < item.edgeCount; ++i) {
        float4 seg = edges[item.firstEdge + i];
        float2 ab = seg.zw - seg.xy;
        float lenSq = dot(ab, ab);
        float t = lenSq > 1e-12 ? saturate(dot(p - seg.xy, ab) / lenSq) : 0.0;
        float2 d = p - (seg.xy + t * ab);
        minDistSq = min(minDistSq, dot(d, d));
    }
    return saturate(1.0 - sqrt(minDistSq) / expand);
}

bool sampleMesh(Command item, float2 p, out float4 ink) {
    ink = 0;
    if (p.x < item.bounds.x || p.x > item.bounds.z ||
        p.y < item.bounds.y || p.y > item.bounds.w) {
        return false;
    }
    bool hit = false;
    for (uint i = 0; i < item.edgeCount; ++i) {
        uint off = item.firstEdge + i * 5u;
        float4 e0 = edges[off];
        float4 e1 = edges[off + 1u];
        float2 a = e0.xy;
        float2 b = e0.zw;
        float2 c = e1.xy;
        float invDet = e1.z;
        float2 ap = p - a;
        float2 ab = b - a;
        float2 ac = c - a;
        float v = (ap.x * ac.y - ap.y * ac.x) * invDet;
        float w = (ab.x * ap.y - ab.y * ap.x) * invDet;
        float u = 1.0 - v - w;
        if (u >= -1e-4 && v >= -1e-4 && w >= -1e-4) {
            float4 col = u * edges[off + 2u] + v * edges[off + 3u] + w * edges[off + 4u];
            ink = float4(col.rgb * col.a, col.a);
            hit = true;
        }
    }
    return hit;
}

float4 drawWithAveragedCoverage(uint start, uint count, float2 pxOrigin, float4 paper) {
    float4 result = paper;
    float4 backdrop[32];
    uint depth = 0;
    for (uint i = 0; i < count; ++i) {
        Command item = commands[tileLists[start + i]];
        if (item.kind == Fill) {
            float4 ink = color(item.value) * pixelCoverageBox(item, pxOrigin);
            result = ink + result * (1.0 - ink.a);
        } else if (item.kind == ClipEnd || item.kind == GroupEnd) {
            Command open = commands[item.peer];
            float4 previous = backdrop[--depth];
            if (item.kind == ClipEnd) {
                result = lerp(previous, result, pixelCoverageBox(open, pxOrigin));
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

float gradientStops(Command item, float2 position, out uint aColor, out uint bColor) {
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
        float fl = length(focus);
        if (fl >= 0.9999) focus *= 0.9999 / fl;
        float2 delta = (local - geometry.xy) / translationAndRadii.zw - focus;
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
    aColor = asuint(first.y);
    bColor = asuint(last.y);
    return weight;
}

float4 gradientColor(Command item, float2 position) {
    uint aColor,bColor;
    float weight=gradientStops(item,position,aColor,bColor);
    float4 ink = lerp(straightColor(aColor), straightColor(bColor), weight);
    return float4(ink.rgb * ink.a, ink.a);
}

float4 unpackPBGRA(uint p) {
    return float4((p >> 16) & 255u, (p >> 8) & 255u, p & 255u, p >> 24) / 255.0;
}

// Four-dimensional simplex interpolation takes five profile samples.
// Keep black independent from alpha. Masking happens in the clip stack.
void sortInk(inout float a, inout float b, inout uint i, inout uint j) {
    if (a < b) {
        float f = a; a = b; b = f;
        uint k = i; i = j; j = k;
    }
}

float4 convertCMYK(float4 ink, uint table) {
    float4 grid = saturate(ink) * 16.0;
    uint4 cell = min(uint4(grid), 15u);
    float4 f = grid - float4(cell);
    uint4 stride = uint4(1,17,289,4913);
    uint base = table + cell.x + 17*cell.y + 289*cell.z + 4913*cell.w;
    sortInk(f.x,f.y,stride.x,stride.y);
    sortInk(f.z,f.w,stride.z,stride.w);
    sortInk(f.x,f.z,stride.x,stride.z);
    sortInk(f.y,f.w,stride.y,stride.w);
    sortInk(f.y,f.z,stride.y,stride.z);
    float3 rgb = unpackPBGRA(imagePixels[base]).rgb * (1-f.x);
    base += stride.x;
    rgb += unpackPBGRA(imagePixels[base]).rgb * (f.x-f.y);
    base += stride.y;
    rgb += unpackPBGRA(imagePixels[base]).rgb * (f.y-f.z);
    base += stride.z;
    rgb += unpackPBGRA(imagePixels[base]).rgb * (f.z-f.w);
    base += stride.w;
    rgb += unpackPBGRA(imagePixels[base]).rgb * f.w;
    return float4(rgb,1);
}

// Transform each texel before spatial filtering. Averaging ink levels
// first changes the color of high-contrast boundaries and black text.
float4 readInk(uint lut, uint packedColor) {
    float4 value = unpackPBGRA(packedColor);
    [branch] if (lut != 0) return convertCMYK(value.bgra, lut-1);
    return value;
}

float4 sampleBitmapAt(uint lut, uint pixelOffset, uint imgW, uint imgH, float4 m, float4 tr, float2 pos, bool bilinear, bool wrap) {
    float2 uv = pos.x * m.xy + pos.y * m.zw + tr.xy;
    float2 dims = float2(imgW, imgH);
    if (wrap) {
        uv = uv - floor(uv / dims) * dims;
    }
    if (!bilinear) {
        if (wrap) {
            uint2 idx = uint2(clamp(int2(floor(uv)), int2(0, 0), int2(int(imgW) - 1, int(imgH) - 1)));
            return readInk(lut, imagePixels[pixelOffset + idx.y * imgW + idx.x]);
        }
        int2 idx = clamp(int2(floor(uv)), int2(0, 0), int2(int(imgW) - 1, int(imgH) - 1));
        return readInk(lut, imagePixels[pixelOffset + uint(idx.y) * imgW + uint(idx.x)]);
    }
    if (wrap) {
        float2 tc = uv - 0.5;
        float2 fl = floor(tc);
        int2 i0s = int2(fl);
        int2 idims = int2(imgW, imgH);
        uint2 i0 = uint2(((i0s % idims) + idims) % idims);
        uint2 i1 = (i0 + 1u) % uint2(imgW, imgH);
        float2 f = tc - fl;
        float4 p00 = readInk(lut, imagePixels[pixelOffset + i0.y * imgW + i0.x]);
        float4 p10 = readInk(lut, imagePixels[pixelOffset + i0.y * imgW + i1.x]);
        float4 p01 = readInk(lut, imagePixels[pixelOffset + i1.y * imgW + i0.x]);
        float4 p11 = readInk(lut, imagePixels[pixelOffset + i1.y * imgW + i1.x]);
        return lerp(lerp(p00, p10, f.x), lerp(p01, p11, f.x), f.y);
    }
    float2 tc = clamp(uv - 0.5, float2(0.0, 0.0), float2(float(imgW - 1), float(imgH - 1)));
    uint2 i0 = min(uint2(floor(tc)), uint2(imgW - 1, imgH - 1));
    uint2 i1 = min(i0 + 1u, uint2(imgW - 1, imgH - 1));
    float2 f = frac(tc);
    float4 p00 = readInk(lut, imagePixels[pixelOffset + i0.y * imgW + i0.x]);
    float4 p10 = readInk(lut, imagePixels[pixelOffset + i0.y * imgW + i1.x]);
    float4 p01 = readInk(lut, imagePixels[pixelOffset + i1.y * imgW + i0.x]);
    float4 p11 = readInk(lut, imagePixels[pixelOffset + i1.y * imgW + i1.x]);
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
    bool wrap = (item.evenOdd & 4u) != 0;
    float texStep = max(length(m.xy), length(m.zw)) * step;
    float4 tex;
    if (bilinear && texStep > 1.5) {
        float2 d = float2(0.25 * step, 0.25 * step);
        tex = 0.25 * (
            sampleBitmapAt(meta.w, pixelOffset, imgW, imgH, m, tr, pageCenter + float2(-d.x, -d.y), true, wrap) +
            sampleBitmapAt(meta.w, pixelOffset, imgW, imgH, m, tr, pageCenter + float2( d.x, -d.y), true, wrap) +
            sampleBitmapAt(meta.w, pixelOffset, imgW, imgH, m, tr, pageCenter + float2(-d.x,  d.y), true, wrap) +
            sampleBitmapAt(meta.w, pixelOffset, imgW, imgH, m, tr, pageCenter + float2( d.x,  d.y), true, wrap)
        );
    } else {
        tex = sampleBitmapAt(meta.w, pixelOffset, imgW, imgH, m, tr, pageCenter, bilinear, wrap);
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

float readLutGray(uint wordOff, uint idx) {
    uint word = imagePixels[wordOff + (idx >> 2)];
    return float((word >> ((idx & 3u) * 8u)) & 255u) / 255.0;
}

float sampleLuminosityLut(uint wordOff, uint edge, float3 rgb) {
    float3 coord = saturate(rgb) * float(edge - 1u);
    uint3 i0 = min(uint3(floor(coord)), edge - 1u);
    uint3 i1 = min(i0 + 1u, edge - 1u);
    float3 f = coord - float3(i0);
    uint sR = edge * edge;
    uint sG = edge;
    float c000 = readLutGray(wordOff, i0.r * sR + i0.g * sG + i0.b);
    float c001 = readLutGray(wordOff, i0.r * sR + i0.g * sG + i1.b);
    float c010 = readLutGray(wordOff, i0.r * sR + i1.g * sG + i0.b);
    float c011 = readLutGray(wordOff, i0.r * sR + i1.g * sG + i1.b);
    float c100 = readLutGray(wordOff, i1.r * sR + i0.g * sG + i0.b);
    float c101 = readLutGray(wordOff, i1.r * sR + i0.g * sG + i1.b);
    float c110 = readLutGray(wordOff, i1.r * sR + i1.g * sG + i0.b);
    float c111 = readLutGray(wordOff, i1.r * sR + i1.g * sG + i1.b);
    float c00 = lerp(c000, c001, f.b);
    float c01 = lerp(c010, c011, f.b);
    float c10 = lerp(c100, c101, f.b);
    float c11 = lerp(c110, c111, f.b);
    return lerp(lerp(c00, c01, f.g), lerp(c10, c11, f.g), f.r);
}

float4 drawAdvanced(uint start, uint count, float2 pxOrigin, float4 paper) {
    float4 result = paper;
    float4 backdrop[32];
    float masks[32];
    float covStack[16];
    uint covTop = 0;
    uint depth = 0;
    uint copyStack = 0;
    bool copyActive = false;
    float step = pixelStepVal();
    float2 center = pagePos(pxOrigin + float2(0.5, 0.5));
    for (uint i = 0; i < count; ++i) {
        Command item = commands[tileLists[start + i]];
        if (isFill(item.kind)) {
            if (item.kind == Hairline) {
                float cov;
                [branch] if (item.evenOdd == 0x4000u) cov = strokeCoverage(item, center, step);
                else cov = hairlineCoverage(item, center, step);
                if (cov > 0.0) {
                    float4 ink = color(item.value);
                    if (copyActive) {
                        result = lerp(result, ink, cov);
                    } else {
                        result = composite(result, ink * cov, 0);
                    }
                }
            } else if (item.kind == Mesh) {
                float4 ink;
                if (sampleMesh(item, center, ink)) {
                    if (copyActive) {
                        result = ink;
                    } else {
                        result = composite(result, ink, 0);
                    }
                }
            } else {
                float cov = pixelCoverageBox(item, pxOrigin);
                if (cov > 0.0) {
                    bool isBackdrop = (item.kind == BitmapImage) && ((item.evenOdd & 2u) != 0);
                    float4 ink = item.kind == Fill ? color(item.value) :
                                 (item.kind == BitmapImage ? sampleBitmap(item, center, step) : gradientColor(item, center));
                    if (copyActive || isBackdrop) {
                        result = lerp(result, ink, cov);
                    } else {
                        result = composite(result, ink * cov, 0);
                    }
                }
            }
        } else if (item.kind == MaskReady) {
            Command open = commands[item.peer];
            float coverage = result.a;
            if ((open.evenOdd & 1u) != 0) {
                if ((open.evenOdd & 4u) != 0) {
                    uint4 lutMeta = asuint(edges[item.firstEdge + item.value]);
                    float3 straight = result.a > 1e-6 ? saturate(result.rgb / result.a) : float3(0.0, 0.0, 0.0);
                    coverage = sampleLuminosityLut(lutMeta.x, lutMeta.y, straight) * result.a;
                } else {
                    coverage = dot(result.rgb, float3(0.30, 0.59, 0.11));
                }
            }
            masks[depth - 1] = round(saturate(
                maskTransfer(item, coverage) * pixelCoverageBox(open, pxOrigin)) * 255.0) / 255.0;
            result = backdrop[depth - 1];
        } else if (item.kind == CoverageEnd) {
            --depth;
            float cov = saturate(result.a);
            result = backdrop[depth];
            copyActive = (copyStack & (1u << depth)) != 0;
            if (covTop < 16u) covStack[covTop++] = cov;
        } else if (item.kind == ClipEnd || item.kind == GroupEnd || item.kind == MaskEnd) {
            Command open = commands[item.peer];
            --depth;
            float4 previous = backdrop[depth];
            copyActive = (copyStack & (1u << depth)) != 0;
            if (item.kind == MaskEnd) {
                result = lerp(previous, result, masks[depth]);
            } else if (item.kind == ClipEnd) {
                {
                    float clipAlpha;
                    [branch] if (open.evenOdd == 0x4000u) clipAlpha = strokeCoverage(open, center, step);
                    else clipAlpha = pixelCoverageBox(open, pxOrigin);
                    result = lerp(previous, result, clipAlpha);
                }
            } else if (open.kind == IsolatedBegin) {
                uint mode = open.evenOdd & 0xFFu;
                float4 scaled = result * asfloat(open.value);
                result = (mode == 0 && copyActive) ? scaled : composite(previous, scaled, mode);
            } else if ((open.evenOdd & 0x200u) != 0) {
                float alpha = saturate(masks[depth]);
                float4 recovered = float4(clamp(result.rgb - previous.rgb * (1.0 - alpha), 0.0, alpha), alpha);
                float4 scaled = recovered * asfloat(open.value);
                result = composite(previous, scaled, open.evenOdd & 0xFFu);
            } else {
                result = lerp(previous, result, asfloat(open.value));
            }
        } else {
            backdrop[depth] = result;
            if (copyActive) copyStack |= (1u << depth);
            else copyStack &= ~(1u << depth);
            ++depth;
            if (item.kind == IsolatedBegin || item.kind == CoverageBegin) {
                result = 0;
                copyActive = (item.kind == IsolatedBegin) && ((item.evenOdd & 0x100u) != 0);
            } else if (item.kind == NonisolatedBegin) {
                if ((item.evenOdd & 0x200u) != 0) {
                    masks[depth - 1] = (covTop > 0u) ? covStack[--covTop] : 0.0;
                }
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
    float4 paper = color(background);
    float4 result;
    if (!scanline && sampleCompositing == 1 && transformFlags == 0) {
        float step = rcp(zoom);
        float2 pixelOrigin = float2(pixel.xy) * step + float2(pageLeft, pageTop);
        float4 x = pixelOrigin.x + float4(0.125, 0.375, 0.625, 0.875) * step;
        float4 total = 0;
        for (uint row = 0; row < 4; ++row) {
            float y = pixelOrigin.y + (row + 0.5) * 0.25 * step;
            total += drawRow(start, count, x, y, paper);
        }
        result = total / 16.0;
    } else {
        result = drawWithAveragedCoverage(start, count, float2(pixel.xy), paper);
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
    float4 result = drawAdvanced(meta.x, meta.y, float2(pixel.xy), color(background));
    uint4 bytes = uint4(round(saturate(result) * 255.0));
    outputPixels[pixel.y * outputStride + pixel.x] =
        bytes.b | (bytes.g << 8) | (bytes.r << 16) | (bytes.a << 24);
}

#include "ink.hlsl"
