// Temporal anti-aliasing resolve ([Post] TAA, see taa.inc / post.inc). The projection is jittered by a
// sub-pixel Halton offset each frame; this pass blends the current (jittered) scene with the history of
// earlier frames, reprojected with the scene depth and the previous frame's camera (FFXI gives no
// per-object motion, so moving objects rely on the history clamp: the history colour is clipped to the
// current 3x3 neighbourhood's range in YCoCg, which removes most ghosting).
//   s0 current scene (point)   s1 history (linear, FP16)   s2 depth (INTZ, point)
//   c0  1/width, 1/height, width, height
//   c1-c4  columns of the matrix taking (unjittered NDC x, y, depth, 1) to the previous frame's clip space
//   c5  jitter x, y (NDC, unused), current-frame weight, history valid (0/1)
sampler curS : register(s0);
sampler histS : register(s1);
sampler depthS : register(s2);
float4 size : register(c0);
float4 reproj[4] : register(c1);
float4 prm : register(c5);

// YCoCg separates brightness from colour, so the clamp box fits the neighbourhood tighter than in RGB
float3 toYCoCg(float3 c) { return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25))); }
float3 fromYCoCg(float3 c) { return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }
float3 cur(float2 uv) { return tex2Dlod(curS, float4(uv, 0, 0)).rgb; }

// Catmull-Rom history sample in 5 bilinear taps (keeps the history sharp; bilinear alone blurs over time)
float3 histSample(float2 uv) {
    float2 pos = uv * size.zw, c = floor(pos - 0.5) + 0.5, f = pos - c;
    float2 w0 = f * (-0.5 + f * (1 - 0.5 * f)), w1 = 1 + f * f * (-2.5 + 1.5 * f), w2 = f * (0.5 + f * (2 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    float2 w12 = w1 + w2, t0 = (c - 1) * size.xy, t3 = (c + 2) * size.xy, t12 = (c + w2 / w12) * size.xy;
    float3 r = tex2Dlod(histS, float4(t12.x, t0.y, 0, 0)).rgb * (w12.x * w0.y)
             + tex2Dlod(histS, float4(t0.x, t12.y, 0, 0)).rgb * (w0.x * w12.y)
             + tex2Dlod(histS, float4(t12.x, t12.y, 0, 0)).rgb * (w12.x * w12.y)
             + tex2Dlod(histS, float4(t3.x, t12.y, 0, 0)).rgb * (w3.x * w12.y)
             + tex2Dlod(histS, float4(t12.x, t3.y, 0, 0)).rgb * (w12.x * w3.y);
    float wsum = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    return max(r / wsum, 0);
}

float4 ps_main(float2 uv : TEXCOORD0) : COLOR {
    float3 c = cur(uv);
    if (prm.w < 0.5) return float4(c, 1);  // no usable history (first frame, TAA just on, targets remade, or no inverse): current frame only
    // neighbourhood statistics (YCoCg), and the nearest depth in the 3x3 (edges reproject with the foreground)
    float3 m1 = 0, m2 = 0, mn = 1e5, mx = -1e5;
    float dmin = 1;
    [unroll] for (int y = -1; y <= 1; y++) {
        [unroll] for (int x = -1; x <= 1; x++) {
            float2 o = uv + float2(x, y) * size.xy;
            float3 s = toYCoCg(cur(o));
            m1 += s; m2 += s * s; mn = min(mn, s); mx = max(mx, s);
            dmin = min(dmin, tex2Dlod(depthS, float4(o, 0, 0)).r);
        }
    }
    float3 mean = m1 / 9, sd = sqrt(max(m2 / 9 - mean * mean, 0));
    // reproject
    float d = min(dmin, 0.999999);  // clamped just under 1, so sky pixels still reproject
    // from the pixel centre: the history holds the jitter-free image, so it is read where this pixel was
    float4 v = float4(uv.x * 2 - 1, 1 - uv.y * 2, d, 1);
    float4 pc = float4(dot(v, reproj[0]), dot(v, reproj[1]), dot(v, reproj[2]), dot(v, reproj[3]));
    float2 puv = float2(pc.x / pc.w * 0.5 + 0.5, 0.5 - pc.y / pc.w * 0.5);
    // came from off screen or behind the camera last frame: no history for it
    if (pc.w <= 0 || any(puv < 0) || any(puv > 1)) return float4(c, 1);
    float3 h = toYCoCg(histSample(puv));
    // clamp box: wide where the image is still (fine detail changes with the jitter every frame, a tight box
    // would follow it and shake), tight where it moves (against ghosting)
    float motion = length((puv - uv) * size.zw);
    float g = lerp(3.0, 1.0, saturate(motion * 0.5));
    float3 lo = max(mn, mean - sd * g), hi = min(mx, mean + sd * g);
    // clip the history toward the neighbourhood mean into the box
    float3 cy = toYCoCg(c), centre = 0.5 * (hi + lo), ext = 0.5 * (hi - lo) + 0.0001, off = h - centre;
    float3 ts = abs(off / ext);
    float k = max(ts.x, max(ts.y, ts.z));
    if (k > 1) h = centre + off / k;
    // more of the current frame when the pixel moved a lot (less smearing)
    float a = saturate(prm.z + motion * 0.02);
    return float4(fromYCoCg(lerp(h, cy, a)), 1);
}
