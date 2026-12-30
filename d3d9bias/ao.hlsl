// Screen-space ambient occlusion from FFXI's depth buffer ([AO], see ao.inc). Depth only, no normals from
// the game: view positions are rebuilt from depth with the scene's projection, the normal from the nearer
// neighbours, and occlusion is the scalable ambient obscurance estimator over a 12-tap spiral whose
// rotation repeats every 4x4 pixels; the blur pass averages exactly that 4x4 block (depth-aware) and
// multiplies the result onto the scene.
//   c0  projection _11 _22 _31 _32      c1  projection _33 _43 _34 _44
//   c2  1/width 1/height width height
//   c3  radius (world units), intensity, bias, largest radius in pixels
//   c4  fade start, fade end (distance), unused, unused
float4 P0 : register(c0);
float4 P1 : register(c1);
float4 size : register(c2);
float4 prm : register(c3);
float4 fade : register(c4);
sampler depthS : register(s0);
sampler aoS : register(s1);

// Full-screen-quad VS, also shared by the post, TAA and glow trail passes (built as ao_vs.h).
struct VOut { float4 pos : POSITION; float2 uv : TEXCOORD0; };
VOut vs_main(float4 pos : POSITION, float2 uv : TEXCOORD0) {
    VOut o;
    o.pos = float4(pos.xy, 0, 1);
    o.uv = uv;
    return o;
}

// Depth helpers. P0/P1 hold the projection terms; with a row-vector projection, clip z = z*_33 + _43 and
// clip w = z*_34 + _44, so depth d = clip z / clip w solves for view z as below.
float depthAt(float2 uv) { return tex2Dlod(depthS, float4(uv, 0, 0)).r; }
float viewZ(float d) { return (P1.y - d * P1.w) / (d * P1.z - P1.x); }
float clipW(float d) { return abs(viewZ(d) * P1.z + P1.w); }
float3 viewPos(float2 uv, float d) {
    float z = viewZ(d), w = z * P1.z + P1.w;
    float2 ndc = float2(uv.x * 2 - 1, 1 - uv.y * 2);
    return float3((ndc.x * w - z * P0.z) / P0.x, (ndc.y * w - z * P0.w) / P0.y, z);
}
float3 viewAt(float2 uv) { return viewPos(uv, depthAt(uv)); }

// Pass 1 (ao_ps.h): occlusion, 1 = open, darker = occluded.
float4 ps_ao(float2 uv : TEXCOORD0, float2 vpos : VPOS) : COLOR {
    float d = depthAt(uv);
    if (d >= 0.999999) return 1;  // sky / far plane
    float3 P = viewPos(uv, d);
    // the normal from the neighbours on each side with the smaller depth jump, so silhouettes don't bend it
    float3 pr = viewAt(uv + float2(size.x, 0)), pl = viewAt(uv - float2(size.x, 0));
    float3 pd = viewAt(uv + float2(0, size.y)), pu = viewAt(uv - float2(0, size.y));
    float3 dx = abs(pr.z - P.z) < abs(P.z - pl.z) ? pr - P : P - pl;
    float3 dy = abs(pd.z - P.z) < abs(P.z - pu.z) ? pd - P : P - pu;
    float3 n = normalize(cross(dx, dy));
    if (dot(n, P) > 0) n = -n;  // towards the camera, which is at the origin
    float w = abs(P.z * P1.z + P1.w);
    float R = prm.x;
    // the radius on screen, capped at MaxPixels; tiny ones (far away) and faded-out pixels skip the work
    float rpx = min(R * abs(P0.x) * 0.5 * size.z / w, prm.w);
    float f0 = saturate((w - fade.x) / max(fade.y - fade.x, 0.001));
    if (rpx < 1.5 || f0 >= 1) return 1;
    // per-pixel spiral rotation and start offset from the 4x4 cell, so the blur's 4x4 box sees all 16 patterns
    float2 cell = fmod(floor(vpos), 4);
    float k = cell.x * 4 + cell.y;
    float rot = frac(k * 0.6180340) * 6.2831853, jit = frac(k * 0.3819660 + 0.5);
    float bias = prm.z * (1 + w * 0.02);  // grows with distance, where depth precision drops
    float sum = 0;
    const int N = 12;
    [unroll] for (int i = 0; i < N; i++) {
        float t = (i + jit) / N;
        float a = t * 6.2831853 * 3 + rot;
        float2 suv = uv + float2(cos(a), sin(a)) * (t * rpx) * size.xy;
        suv = (floor(suv * size.zw) + 0.5) * size.xy;  // the texel point sampling reads, so position and depth agree
        float3 v = viewAt(suv) - P;
        float vv = dot(v, v), vn = dot(v, n);
        float f = max(R * R - vv, 0);
        sum += f * f * f * max((vn - bias) / (vv + 0.0001 * R * R), 0);
    }
    // the (R^2 - v^2)^3 falloff peaks at R^6, so dividing by it makes Intensity independent of Radius
    float r6 = R * R * R * R * R * R;
    float ao = saturate(1 - sum * prm.y * 5.0 / (r6 * N));
    return lerp(ao, 1, f0);
}

// Pass 2 (aoblur_ps.h): 4x4 box over the AO target (matching the 4x4 pattern), each tap weighted by how
// close its distance is to this pixel's, so the occlusion does not bleed across depth edges.
float4 ps_blur(float2 uv : TEXCOORD0) : COLOR {
    float w0 = clipW(depthAt(uv));
    float tol = 0.03 * w0 + 0.05;
    float sum = 0, wsum = 0;
    [unroll] for (int y = -2; y < 2; y++) {
        [unroll] for (int x = -2; x < 2; x++) {
            float2 o = uv + float2(x, y) * size.xy;
            float wt = saturate(1 - abs(clipW(depthAt(o)) - w0) / tol);
            sum += tex2Dlod(aoS, float4(o, 0, 0)).r * wt;
            wsum += wt;
        }
    }
    float ao = wsum > 0.001 ? sum / wsum : tex2Dlod(aoS, float4(uv, 0, 0)).r;
    return float4(ao, ao, ao, 1);
}

// Screen-space sun shadows ([Shadows] Screen, see ao.inc): from each sun-facing pixel, step toward the sun
// through the depth buffer; if a surface nearer the camera covers a step (within a thickness), the pixel is
// in shadow. Multiplied into the AO target, so the same depth-aware blur and the same pass apply them.
//   c5  direction toward the sun (view space), strength (already scaled by the sun's brightness)
//   c6  length (world units), thickness, bias, unused
float4 sun : register(c5);
float4 shp : register(c6);
float4 ps_shadow(float2 uv : TEXCOORD0, float2 vpos : VPOS) : COLOR {
    float d = depthAt(uv);
    if (d >= 0.999999 || sun.w <= 0) return 1;
    float3 P = viewPos(uv, d);
    float3 pr = viewAt(uv + float2(size.x, 0)), pl = viewAt(uv - float2(size.x, 0));
    float3 pd = viewAt(uv + float2(0, size.y)), pu = viewAt(uv - float2(0, size.y));
    float3 dx = abs(pr.z - P.z) < abs(P.z - pl.z) ? pr - P : P - pl;
    float3 dy = abs(pd.z - P.z) < abs(P.z - pu.z) ? pd - P : P - pu;
    float3 n = normalize(cross(dx, dy));
    if (dot(n, P) > 0) n = -n;
    float ndl = dot(n, sun.xyz);
    if (ndl <= 0) return 1;  // turned away from the sun: FFXI's lighting already leaves it unlit by the sun
    // the same distance fade as the AO
    float wp0 = abs(P.z * P1.z + P1.w);
    float f0 = saturate((wp0 - fade.x) / max(fade.y - fade.x, 0.001));
    if (f0 >= 1) return 1;
    float2 cell = fmod(floor(vpos), 4);
    float jit = frac((cell.x * 4 + cell.y) * 0.6180340 + 0.5);
    float occl = 0;
    const int N = 16;
    [loop] for (int i = 0; i < N; i++) {
        float t = (i + jit) / N * shp.x;
        float3 p = P + sun.xyz * t;
        float wp = p.z * P1.z + P1.w;
        if (wp <= 0.01) break;  // behind the camera
        float2 ndc = float2((p.x * P0.x + p.z * P0.z) / wp, (p.y * P0.y + p.z * P0.w) / wp);
        float2 suv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
        if (any(suv < 0) || any(suv > 1)) break;  // left the screen: nothing known there
        float wq = clipW(depthAt(suv));
        float gap = wp - wq;  // how far the scene surface there is in front of the ray point
        if (gap > shp.z * (1 + wp * 0.02) && gap < shp.y) { occl = 1; break; }
    }
    float s = 1 - occl * sun.w * saturate(ndl * 4) * (1 - f0);
    return float4(s, s, s, 1);
}
