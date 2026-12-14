// Page data starts with a palette length, then two ICC grids and the palette.
// Components are premultiplied ink coverage. Black is independent of opacity.
struct Ink { float4 v; float a; };
Ink paint(float4 v,float a) { Ink r; r.v=v; r.a=a; return r; }
Ink scaleInk(Ink c,float k) { return paint(c.v*k,c.a*k); }
Ink mixInk(Ink a,Ink b,float t) { return paint(lerp(a.v,b.v,t),lerp(a.a,b.a,t)); }
float4 inkWord(uint at) { return unpackPBGRA(imagePixels[at]).bgra; }
float4 fromRGB(float3 rgb) {
    float3 p=saturate(rgb)*16;
    uint3 cell=min(uint3(p),15u);
    float3 f=p-float3(cell);
    uint3 stride=uint3(1,17,289);
    uint b=83522+cell.x+17*cell.y+289*cell.z;
    sortInk(f.x,f.y,stride.x,stride.y);
    sortInk(f.y,f.z,stride.y,stride.z);
    sortInk(f.x,f.y,stride.x,stride.y);
    float4 result=inkWord(b)*(1-f.x);
    b+=stride.x; result+=inkWord(b)*(f.x-f.y);
    b+=stride.y; result+=inkWord(b)*(f.y-f.z);
    return result+inkWord(b+stride.z)*f.z;
}
Ink importRGB(float4 rgb) {
    if(rgb.a<=0) return paint(0,0);
    return paint(fromRGB(rgb.rgb/rgb.a)*rgb.a,rgb.a);
}
Ink vectorInk(uint value) {
    uint id=value&0xffffffu;
    float alpha=(value>>24)/255.0;
    if(id==0xffffffu) return paint(0,alpha);
    if(id>0x800000u && id-0x800000u<=imagePixels[0])
        return paint(inkWord(88434+id-0x800000u)*alpha,alpha);
    return importRGB(color(value));
}
float4 displayInk(Ink c) {
    if(c.a<=0) return 0;
    return convertCMYK(c.v/c.a,1)*c.a;
}
Ink blendInk(Ink dst,Ink src,uint mode) {
    float4 outInk=src.v+dst.v*(1-src.a);
    if(mode && src.a>0 && dst.a>0) {
        float4 b=1-saturate(dst.v/dst.a);
        float4 s=1-saturate(src.v/src.a);
        float4 blend;
        blend.rgb=blendColors(mode,b.rgb,s.rgb);
        blend.w=mode>=12 ? (mode==15?s.w:b.w) : blendColors(mode,b.www,s.www).x;
        outInk+=(s-blend)*src.a*dst.a;
    }
    return paint(outInk,src.a+dst.a*(1-src.a));
}
Ink bitmapInk(Command item,float2 center,float step) {
    uint4 meta=asuint(edges[item.peer+2]);
    if(!meta.w) return importRGB(sampleBitmap(item,center,step));
    float4 m=edges[item.peer], tr=edges[item.peer+1];
    bool linearFilter=(item.evenOdd&1u)!=0;
    bool wrap=(item.evenOdd&4u)!=0;
    float4 raw=0;
    uint taps=linearFilter && max(length(m.xy),length(m.zw))*step>1.5 ? 4:1;
    [loop] for(uint i=0;i<taps;++i) {
        float2 d=taps==1 ? 0 : float2((i&1)?1:-1,(i&2)?1:-1)*step*.25;
        raw+=sampleBitmapAt(0,meta.x,meta.y,meta.z,m,tr,center+d,linearFilter,wrap).bgra;
    }
    float opacity=asfloat(item.value);
    return paint(raw*(opacity/taps),opacity);
}
Ink gradientInk(Command item,float2 center) {
    uint a,b;
    float t=gradientStops(item,center,a,b);
    return mixInk(vectorInk(a),vectorInk(b),t);
}
float4 drawInk(uint start, uint count, float2 pxOrigin, float4 paper) {
    Ink result = importRGB(paper);
    Ink backdrop[32];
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
                    Ink ink = vectorInk(item.value);
                    if (copyActive) {
                        result = mixInk(result, ink, cov);
                    } else {
                        result = blendInk(result, scaleInk(ink,cov), 0);
                    }
                }
            } else if (item.kind == Mesh) {
                float4 rgba;
                if (sampleMesh(item, center, rgba)) {
                    Ink ink=importRGB(rgba);
                    if (copyActive) {
                        result = ink;
                    } else {
                        result = blendInk(result, ink, 0);
                    }
                }
            } else {
                float cov = pixelCoverageBox(item, pxOrigin);
                if (cov > 0.0) {
                    bool isBackdrop = (item.kind == BitmapImage) && ((item.evenOdd & 2u) != 0);
                    Ink ink;
                    if(item.kind==Fill) ink=vectorInk(item.value);
                    else if(item.kind==BitmapImage) ink=bitmapInk(item,center,step);
                    else ink=gradientInk(item,center);
                    if (copyActive || isBackdrop) {
                        result = mixInk(result, ink, cov);
                    } else {
                        result = blendInk(result, scaleInk(ink,cov), 0);
                    }
                }
            }
        } else if (item.kind == MaskReady) {
            Command open = commands[item.peer];
            float coverage = result.a;
            if ((open.evenOdd & 1u) != 0) {
                if ((open.evenOdd & 4u) != 0) {
                    uint4 lutMeta = asuint(edges[item.firstEdge + item.value]);
                    float3 straight = result.a > 1e-6 ? saturate(displayInk(result).rgb / result.a) : float3(0.0, 0.0, 0.0);
                    coverage = sampleLuminosityLut(lutMeta.x, lutMeta.y, straight) * result.a;
                } else {
                    coverage = dot(displayInk(result).rgb, float3(0.30, 0.59, 0.11));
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
            Ink previous = backdrop[depth];
            copyActive = (copyStack & (1u << depth)) != 0;
            if (item.kind == MaskEnd) {
                result = mixInk(previous, result, masks[depth]);
            } else if (item.kind == ClipEnd) {
                {
                    float clipAlpha;
                    [branch] if (open.evenOdd == 0x4000u) clipAlpha = strokeCoverage(open, center, step);
                    else clipAlpha = pixelCoverageBox(open, pxOrigin);
                    result = mixInk(previous, result, clipAlpha);
                }
            } else if (open.kind == IsolatedBegin) {
                uint mode = open.evenOdd & 0xFFu;
                Ink scaled = scaleInk(result,asfloat(open.value));
                if(mode==0 && copyActive)result=scaled;else result=blendInk(previous,scaled,mode);
            } else if ((open.evenOdd & 0x200u) != 0) {
                float alpha = saturate(masks[depth]);
                Ink recovered = paint(clamp(result.v - previous.v * (1.0 - alpha), 0.0, alpha), alpha);
                Ink scaled = scaleInk(recovered,asfloat(open.value));
                result = blendInk(previous, scaled, open.evenOdd & 0xFFu);
            } else {
                result = mixInk(previous, result, asfloat(open.value));
            }
        } else {
            backdrop[depth] = result;
            if (copyActive) copyStack |= (1u << depth);
            else copyStack &= ~(1u << depth);
            ++depth;
            if (item.kind == IsolatedBegin || item.kind == CoverageBegin) {
                result = paint(0,0);
                copyActive = (item.kind == IsolatedBegin) && ((item.evenOdd & 0x100u) != 0);
            } else if (item.kind == NonisolatedBegin) {
                if ((item.evenOdd & 0x200u) != 0) {
                    masks[depth - 1] = (covTop > 0u) ? covStack[--covTop] : 0.0;
                }
                copyActive = false;
            } else if (item.kind == MaskBegin) {
                result = importRGB(color(item.value));
                copyActive = false;
            } else if (item.kind == ClipBegin && (item.evenOdd & 2u) != 0) {
                copyActive = false;
            }
        }
        result.a=saturate(result.a); result.v=clamp(result.v,0,result.a);
    }
    return displayInk(result);
}

[RootSignature(Signature)]
[numthreads(8, 8, 1)]
void DrawInkTiles(uint3 pixel : SV_DispatchThreadID, uint3 tile : SV_GroupID) {
    if (indirect) {
        uint id = activeTiles[tile.x];
        tile.xy = uint2(id % tilesAcross, id / tilesAcross);
        pixel.xy = tile.xy * TileSize + pixel.xy % TileSize;
    }
    if (pixel.x >= width || pixel.y >= height) return;
    uint2 meta = tileMeta[tile.y * tilesAcross + tile.x];
    float4 result = drawInk(meta.x, meta.y, float2(pixel.xy), color(background));
    uint4 bytes = uint4(round(saturate(result) * 255.0));
    outputPixels[pixel.y * outputStride + pixel.x] =
        bytes.b | (bytes.g << 8) | (bytes.r << 16) | (bytes.a << 24);
}

