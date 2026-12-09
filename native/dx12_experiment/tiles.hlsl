#define Signature "RootConstants(num32BitConstants=13,b0), SRV(t0), SRV(t1), UAV(u0), UAV(u1), UAV(u2), UAV(u3), SRV(t2), UAV(u4)"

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

bool isFill(uint kind) {
    return kind == Fill || kind == LinearGradient || kind == RadialGradient;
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

float pixelCoverage(Command item, float4 x, float top, float step, bool scanline) {
    if (scanline) {
        float left = x.x - step * 0.125;
        if (left + step <= item.bounds.x || left >= item.bounds.z ||
            top + step <= item.bounds.y || top >= item.bounds.w) return 0;
        float area = 0;
        for (uint row = 0; row < 8; ++row) {
            float y = top + (row + 0.5) * step / 8;
            uint crossings = 0;
            float lo = left + step, hi = left;
            for (uint i = 0; i < item.edgeCount; ++i) {
                float4 edge = edges[item.firstEdge + i];
                if (y >= min(edge.y, edge.w) && y < max(edge.y, edge.w)) {
                    float cut = edge.x + (y - edge.y) * (edge.z - edge.x) / (edge.w - edge.y);
                    lo = min(lo, cut);
                    hi = max(hi, cut);
                    if (++crossings > 2) break;
                }
            }
            if (crossings == 2) {
                area += saturate((min(hi, left + step) - max(lo, left)) / step);
            } else if (crossings > 2) {
                area += dot(float4(coverageRow(item, x, y)), 0.25);
            }
        }
        return area / 8;
    }
    float total = 0;
    [unroll]
    for (uint row = 0; row < 4; ++row) {
        total += dot(float4(coverageRow(item, x, top + (row + 0.5) * 0.25 * step)), 1);
    }
    return total / 16.0;
}

float4 drawWithAveragedCoverage(uint start, uint count, float4 x, float top, float step, float4 paper, bool scanline) {
    float4 result = paper;
    float4 backdrop[16];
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
    float4 backdrop[16];
    float masks[16];
    uint depth = 0;
    uint copyStack = 0;
    bool copyActive = false;
    float2 center = float2((x.y + x.z) * 0.5, top + step * 0.5);
    for (uint i = 0; i < count; ++i) {
        Command item = commands[tileLists[start + i]];
        if (isFill(item.kind)) {
            float4 ink = item.kind == Fill ? color(item.value) : gradientColor(item, center);
            float cov = pixelCoverage(item, x, top, step, false);
            if (copyActive) {
                result = lerp(result, ink, cov);
            } else {
                result = composite(result, ink * cov, 0);
            }
        } else if (item.kind == MaskReady) {
            Command open = commands[item.peer];
            // The experimental luminosity mask uses RGB luminance.
            float coverage = open.evenOdd != 0 ? dot(result.rgb, float3(0.30, 0.59, 0.11)) : result.a;
            masks[depth - 1] = maskTransfer(item, coverage) * pixelCoverage(open, x, top, step, false);
            result = backdrop[depth - 1];
        } else if (item.kind == ClipEnd || item.kind == GroupEnd || item.kind == MaskEnd) {
            Command open = commands[item.peer];
            --depth;
            float4 previous = backdrop[depth];
            copyActive = (copyStack & (1u << depth)) != 0;
            if (item.kind == MaskEnd) {
                result = lerp(previous, result, masks[depth]);
            } else if (item.kind == ClipEnd) {
                result = lerp(previous, result, pixelCoverage(open, x, top, step, false));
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
    Samples backdrop[16];
    bool4 clipStack[16];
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
