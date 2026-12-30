// Scene post-processing ([Post], see post.inc), drawn after the 3D scene and AO, before the UI.
// Bloom: bright parts (soft threshold, firefly-safe average) go into a half-size target, then a chain of
// dual-filter downsamples and tent upsamples added back level by level. Final pass: contrast-adaptive
// sharpening of the scene, bloom added (in approximately linear light), colour grade, dither.
sampler src : register(s0);
sampler bloomS : register(s1);
float4 c0 : register(c0);
float4 c1 : register(c1);
float4 c2 : register(c2);

// Constants are reloaded per pass by postPass (post.inc); their meaning is listed above each shader.
// Every shader runs on aoQuad's full-screen quad with the shared VS from ao.hlsl.

float3 at(float2 uv) { return tex2Dlod(src, float4(uv, 0, 0)).rgb; }
// Rec. 709 luma
float luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

// First bloom pass, scene -> level 0 (half size): 4 bilinear taps (a 4x4 box), squared to roughly linear light,
// then the soft-knee threshold keeps only what is brighter than Threshold.
// c0: source texel size xy, threshold, knee
float4 ps_prefilter(float2 uv : TEXCOORD0) : COLOR {
    float2 t = c0.xy;
    float3 s[4] = { at(uv + t * float2(-1, -1)), at(uv + t * float2(1, -1)), at(uv + t * float2(-1, 1)), at(uv + t * float2(1, 1)) };
    float3 sum = 0; float wsum = 0;
    [unroll] for (int i = 0; i < 4; i++) {
        float3 lin = s[i] * s[i];
        float w = 1 / (1 + luma(lin));  // Karis average: single bright pixels do not flicker
        sum += lin * w; wsum += w;
    }
    float3 c = sum / wsum;
    float b = max(c.r, max(c.g, c.b));
    // quadratic knee: a smooth ramp from threshold - knee to threshold + knee instead of a hard cut
    float soft = clamp(b - c0.z + c0.w, 0, 2 * c0.w);
    soft = soft * soft / (4 * c0.w + 0.0001);
    float k = max(soft, b - c0.z) / max(b, 0.0001);
    return float4(c * k, 1);
}

// Dual-filter downsample: centre weighted 4, plus 4 diagonal bilinear taps.
// c0: source texel size xy
float4 ps_down(float2 uv : TEXCOORD0) : COLOR {
    float2 h = c0.xy * 0.5;
    float3 c = at(uv) * 4 + at(uv + float2(-h.x, -h.y)) + at(uv + float2(h.x, -h.y)) + at(uv + float2(-h.x, h.y)) + at(uv + float2(h.x, h.y));
    return float4(c / 8, 1);
}

// Dual-filter tent upsample: 8 bilinear taps (edges weighted 1, diagonals 2), scaled by BloomSpread.
// Added onto the next larger level by the caller's additive blend.
// c0: source texel size xy, weight of this level
float4 ps_up(float2 uv : TEXCOORD0) : COLOR {
    float2 h = c0.xy * 0.5;
    float3 c = at(uv + float2(-h.x * 2, 0)) + at(uv + float2(h.x * 2, 0)) + at(uv + float2(0, -h.y * 2)) + at(uv + float2(0, h.y * 2));
    c += (at(uv + float2(-h.x, h.y)) + at(uv + float2(h.x, h.y)) + at(uv + float2(-h.x, -h.y)) + at(uv + float2(h.x, -h.y))) * 2;
    return float4(c / 12 * c0.z, 1);
}

// c0: texel size xy, sharpen -1..1 (negative softens), bloom intensity   c1: exposure multiplier, contrast, saturation, 1/gamma
// c2: vibrance, warmth, dither, tint (green-magenta)
// Writes back into the game's scene target (alpha is masked off by the caller, so it returns 1).
float4 ps_final(float2 uv : TEXCOORD0, float2 vpos : VPOS) : COLOR {
    float2 t = c0.xy;
    float3 c = at(uv);
    if (c0.z > 0) {  // AMD FidelityFX CAS-style contrast-adaptive sharpening: less where the local contrast is high
        float3 n = at(uv + float2(0, -t.y)), s = at(uv + float2(0, t.y)), e = at(uv + float2(t.x, 0)), w = at(uv + float2(-t.x, 0));
        float3 mn = min(c, min(min(n, s), min(e, w))), mx = max(c, max(max(n, s), max(e, w)));
        float3 amp = sqrt(saturate(min(mn, 2 - mx) / max(mx, 0.0001)));
        float3 wt = amp * -lerp(0.125, 0.2, c0.z);
        c = saturate(((n + s + e + w) * wt + c) / (1 + 4 * wt));
    } else if (c0.z < 0) {  // softening: blend toward the 4-neighbour average (-1 = half way)
        float3 avg = (at(uv + float2(0, -t.y)) + at(uv + float2(0, t.y)) + at(uv + float2(t.x, 0)) + at(uv + float2(-t.x, 0))) * 0.25;
        c = lerp(c, avg, -c0.z * 0.5);
    }
    if (c0.w > 0) {  // screen blend in linear light: glow fades out as a pixel nears white, so bright floors don't clip
        float3 lin = saturate(c * c);
        c = sqrt(lin + saturate(tex2Dlod(bloomS, float4(uv, 0, 0)).rgb * c0.w) * (1 - lin));
    }
    // grade: exposure, contrast around mid grey, saturation (vibrance boosts dull colours more), warmth/tint, gamma
    c *= c1.x;
    c = (c - 0.5) * c1.y + 0.5;
    float l = luma(c);
    float sat = max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));
    c = lerp(l, c, c1.z * (1 + c2.x * (1 - sat)));
    c *= float3(1 + c2.y * 0.08, 1 - c2.w * 0.05, 1 - c2.y * 0.08);
    c = pow(saturate(c), c1.w);
    // dither: two interleaved-gradient-noise values summed (triangular, -1..1) times Dither/255, breaks up banding
    float2 p = floor(vpos);
    float n1 = frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
    float n2 = frac(52.9829189 * frac(dot(p + 17.0, float2(0.06711056, 0.00583715))));
    c += (n1 + n2 - 1) * c2.z / 255;
    return float4(c, 1);
}
