cbuffer QuadCB : register(b0) {
    float4 xform0;      // m11 * dpi_scale, m21 * dpi_scale, dx * dpi_scale, 2.0 / vp_w
    float4 xform1;      // m12 * dpi_scale, m22 * dpi_scale, dy * dpi_scale, 2.0 / vp_h
    float4 rect;        // left, top, right, bottom (logical coords)
    float4 uv_or_color; // (u0, v0, u1, v1) or straight (r, g, b, a)
    float4 extra;       // opacity, mode_flags (1.0 = A8 mask), lut_scale, lut_bias
};

Texture2D<float4> src_tex : register(t0);
Texture2D<float4> mask_tex : register(t1);
Texture3D<float4> night_lut : register(t2);
SamplerState samp_point : register(s0);
SamplerState samp_linear : register(s1);

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut vs_quad(uint vid : SV_VertexID) {
    float2 corner = float2((vid & 1u) != 0u ? 1.0 : 0.0, (vid & 2u) != 0u ? 1.0 : 0.0);
    float2 local_pos = lerp(rect.xy, rect.zw, corner);
    float px = xform0.x * local_pos.x + xform0.y * local_pos.y + xform0.z;
    float py = xform1.x * local_pos.x + xform1.y * local_pos.y + xform1.z;
    VSOut o;
    o.pos = float4(px * xform0.w - 1.0, 1.0 - py * xform1.w, 0.0, 1.0);
    o.uv = lerp(uv_or_color.xy, uv_or_color.zw, corner);
    return o;
}

float4 ps_solid(VSOut input) : SV_Target {
    return float4(uv_or_color.rgb * uv_or_color.a, uv_or_color.a);
}

float4 ps_tex_nearest(VSOut input) : SV_Target {
    float4 s = src_tex.Sample(samp_point, input.uv);
    if (extra.y > 0.5) {
        float a = s.a * extra.x;
        return float4(a, a, a, a);
    }
    return s * extra.x;
}

float4 ps_tex_linear(VSOut input) : SV_Target {
    float4 s = src_tex.Sample(samp_linear, input.uv);
    if (extra.y > 0.5) {
        float a = s.a * extra.x;
        return float4(a, a, a, a);
    }
    return s * extra.x;
}

float4 ps_night(VSOut input) : SV_Target {
    float4 src = src_tex.Sample(samp_point, input.uv);
    float m = mask_tex.Sample(samp_point, input.uv).a;
    if (m <= 0.0 || src.a <= 0.0) {
        return src;
    }
    float3 straight = saturate(src.rgb / max(src.a, 1e-6));
    float3 coord = float3(straight.b, straight.g, straight.r) * extra.z + extra.w;
    float3 toned_rgb = night_lut.Sample(samp_linear, coord).rgb;
    float4 toned = float4(toned_rgb * src.a, src.a);
    return lerp(src, toned, m);
}
