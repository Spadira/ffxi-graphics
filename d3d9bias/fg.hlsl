// Frame generation (fg.inc): D3D11 shaders run by the presenter thread between two real frames A (older) and
// B (newer). Like fg.inc these stay compiled in but only run with [FrameGen] Enable = 1.
// Motion is always "where a pixel of B was in A", in full-resolution pixels.
//   prep   (half res)  B's luma, and the camera motion from B's depth and the two cameras
//   block  (4x4 half-res pixels per block, i.e. 8x8 full res, scored over the 8x8 half-res pixels around it)
//          optical flow: candidate search (camera, zero, neighbours, last frame's flow, a wide search in the
//          first round, small updates), cost = luma SAD against A; run 3 times, neighbours feeding in
//   pixel  (full res)  per pixel: the exact camera motion or one of the nearby block motions, whichever
//          matches A best over a 3x3 window (camera motion preferred when equal)
//   splat  (full res)  B's pixels pushed half their motion forward; the nearest wins where several land
//   interp (full res, pixel shader into the swapchain) the midpoint frame; the newest HUD on top
// Build: see the fxc lines at the end of this file.
// Filled by fgConsts (fg.inc), same layout; prm.x is set per pass.
cbuffer C : register(b0) {
    float4 size;      // W, H, 1/W, 1/H
    float4 M[4];      // columns: (NDC x, y, depth, 1) of B -> A's clip space
    float4 prm;       // iteration, debug mode, blend threshold, UI threshold
    float4 prm2;      // block camera preference, block grid width, height, per-pixel camera preference
};
Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);
Texture2D<float4> t2 : register(t2);
Texture2D<float4> t3 : register(t3);
Texture2D<float4> t4 : register(t4);
SamplerState lin : register(s0);  // bilinear, clamped

float luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }

// camera motion of the full-res position pos (pixel units, centre = +0.5) at depth d. Behind A's camera
// (w <= 0) there is nothing to project, so no motion; the clamp keeps wild depths from flinging pixels
float2 camMotion(float2 pos, float d) {
    float4 v = float4(pos.x * size.z * 2 - 1, 1 - pos.y * size.w * 2, d, 1);
    float4 pc = float4(dot(v, M[0]), dot(v, M[1]), dot(v, M[2]), dot(v, M[3]));
    if (pc.w <= 1e-6) return float2(0, 0);
    float2 prev = float2((pc.x / pc.w * 0.5 + 0.5) * size.x, (0.5 - pc.y / pc.w * 0.5) * size.y);
    float2 mv = prev - pos;
    return clamp(mv, -512, 512);
}

// motion of a pixel from B's depth texel (depth, motion x, y in NDC, known): a moving model's exact motion where
// known (fgmv.inc), else the camera motion. NDC y points up, pixels down: hence the sign flip
float2 motionAt(float2 pos, float4 dm) {
    if (dm.w > 0.5) return clamp(float2(dm.y * 0.5 * size.x, -dm.z * 0.5 * size.y), -512, 512);
    return camMotion(pos, dm.x);
}

// prep: t0 = B scene, t1 = B depth; u0 = B luma (half), u1 = camera motion (half). One thread per 2x2.
RWTexture2D<float> uLuma : register(u0);
RWTexture2D<float2> uCam : register(u1);
[numthreads(8, 8, 1)]
void cs_prep(uint3 id : SV_DispatchThreadID) {
    int2 hs = int2(size.xy) / 2;
    if (id.x >= (uint)hs.x || id.y >= (uint)hs.y) return;
    int2 p = int2(id.xy) * 2;
    float l = 0; float4 dm = float4(1, 0, 0, 0);
    [unroll] for (int j = 0; j < 4; j++) {
        int2 q = p + int2(j & 1, j >> 1);
        l += luma(t0.Load(int3(q, 0)).rgb);
        float4 e = t1.Load(int3(q, 0));
        if (e.x < dm.x) dm = e;  // nearest: edges move with the foreground
    }
    uLuma[id.xy] = l * 0.25;
    uCam[id.xy] = motionAt(float2(p) + 1.0, dm);
}

// block: t0 = B luma, t1 = A luma, t2 = camera motion (half), t3 = previous iteration (or last frame),
// t4 = last frame's flow; u0 = this iteration
RWTexture2D<float2> uBlk : register(u0);
static const int BS = 4, WS = 8;  // block 4x4 half-res pixels (8x8 full), scored over the 8x8 around it
// Luma SAD of the window at b0 moved by mv into A; samples that fall off A's edge cost extra, so motion
// pointing off screen does not win just because the clamped edge happens to match.
float blockCost(int2 b0, float2 mv, float2 hsz) {
    float s = 0;
    float2 off = mv * 0.5;  // full-res pixels -> half-res
    [loop] for (int y = 0; y < WS; y++)
        [unroll] for (int x = 0; x < WS; x++) {
            int2 p = clamp(b0 + int2(x, y), int2(0, 0), int2(hsz) - 1);
            float2 a = (float2(p) + 0.5 + off) / hsz;
            float pen = any(a < 0) || any(a > 1) ? 0.1 : 0;
            s += abs(t0.Load(int3(p, 0)).r - t1.SampleLevel(lin, a, 0).r) + pen;
        }
    return s;
}
// Keeps mv if its cost plus the penalty beats the best so far.
void tryMv(inout float best, inout float2 bestMv, float2 mv, float pen, int2 b0, float2 hsz) {
    float c = blockCost(b0, mv, hsz) + pen;
    if (c < best) { best = c; bestMv = mv; }
}
[numthreads(8, 8, 1)]
void cs_block(uint3 id : SV_DispatchThreadID) {
    int2 grid = int2(prm2.yz);
    if (id.x >= (uint)grid.x || id.y >= (uint)grid.y) return;
    int2 b = int2(id.xy);
    float2 hsz = floor(size.xy / 2);
    int2 b0 = b * BS - (WS - BS) / 2;
    int2 c = min(b * BS + BS / 2, int2(hsz) - 1);
    float2 cam = t2.Load(int3(c, 0)).xy;
    float camPen = prm2.x;                // other candidates must beat the camera by this much
    float best = 1e30; float2 bestMv = cam;
    tryMv(best, bestMv, cam, 0, b0, hsz);
    tryMv(best, bestMv, float2(0, 0), camPen, b0, hsz);
    tryMv(best, bestMv, t3.Load(int3(b, 0)).xy, camPen, b0, hsz);
    tryMv(best, bestMv, t4.Load(int3(b, 0)).xy, camPen, b0, hsz);
    int2 nb[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
    [unroll] for (int i = 0; i < 4; i++) {
        int2 q = clamp(b + nb[i], int2(0, 0), grid - 1);
        tryMv(best, bestMv, t3.Load(int3(q, 0)).xy, camPen, b0, hsz);
    }
    // first round: a wide search (+-16 full-res pixels in steps of 4) for small parts moving fast over a still
    // background (a swinging foot), which no neighbour or camera candidate finds
    if (prm.x < 0.5 && best > WS * WS * 0.02) {  // only where nothing so far matches (about 5/255 per pixel)
        [loop] for (int sy = -16; sy <= 16; sy += 4)
            [loop] for (int sx = -16; sx <= 16; sx += 4)
                tryMv(best, bestMv, float2(sx, sy), camPen * 1.5, b0, hsz);
    }
    // refinement around the best: steps of 4, 2, 1 full-res pixels (the last ones are bilinear half-pixels)
    float step = 4;
    [loop] for (int r = 0; r < 3; r++) {
        float2 m0 = bestMv;
        tryMv(best, bestMv, m0 + float2(step, 0), camPen * 1.5, b0, hsz);
        tryMv(best, bestMv, m0 - float2(step, 0), camPen * 1.5, b0, hsz);
        tryMv(best, bestMv, m0 + float2(0, step), camPen * 1.5, b0, hsz);
        tryMv(best, bestMv, m0 - float2(0, step), camPen * 1.5, b0, hsz);
        step *= 0.5;
    }
    uBlk[b] = bestMv;
}

// pixel: t0 = B scene, t1 = A scene, t2 = B depth, t3 = block flow; u0 = (motion, cost, camera chosen)
RWTexture2D<float4> uPix : register(u0);
// Mean RGB difference over the 3x3 around p moved by mv into A, with the same off-screen penalty idea.
float pixCost(int2 p, float2 mv) {
    float s = 0;
    [unroll] for (int y = -1; y <= 1; y++)
        [unroll] for (int x = -1; x <= 1; x++) {
            int2 q = clamp(p + int2(x, y), int2(0, 0), int2(size.xy) - 1);
            float2 a = (float2(q) + 0.5 + mv) * size.zw;
            float3 d = abs(t0.Load(int3(q, 0)).rgb - t1.SampleLevel(lin, a, 0).rgb);
            s += d.r + d.g + d.b + (any(a < 0) || any(a > 1) ? 0.3 : 0);
        }
    return s / 9;
}
[numthreads(8, 8, 1)]
void cs_pixel(uint3 id : SV_DispatchThreadID) {
    if (id.x >= (uint)size.x || id.y >= (uint)size.y) return;
    int2 p = int2(id.xy);
    int2 grid = int2(prm2.yz);
    // the nearest surface in the 3x3 (silhouette pixels move with the model in front, as in TAA)
    float4 dm = t2.Load(int3(p, 0));
    [unroll] for (int ny = -1; ny <= 1; ny++)
        [unroll] for (int nx = -1; nx <= 1; nx++) {
            float4 e = t2.Load(int3(clamp(p + int2(nx, ny), int2(0, 0), int2(size.xy) - 1), 0));
            if (e.w > 0.5 && e.x < dm.x) dm = e;
        }
    float2 cam = motionAt(float2(p) + 0.5, dm);
    // the camera motion is exact for everything that does not move by itself: a block motion must be clearly
    // better (a quarter less cost and prm2.w below it) to replace it
    float camCost = pixCost(p, cam), best = camCost, isCam = 1;
    float2 ca = (float2(p) + 0.5 + cam) * size.zw;
    bool camOut = any(ca < 0) || any(ca > 1) || dm.w > 0.5;  // new on screen (nothing in A to check against), or a model's exact motion: keep it
    float2 bestMv = cam;
    // candidates: the block under the pixel and the blocks 6 pixels away in 8 directions
    int2 offs[9] = { int2(0, 0), int2(-6, 0), int2(6, 0), int2(0, -6), int2(0, 6), int2(-6, -6), int2(6, -6), int2(-6, 6), int2(6, 6) };
    if (camOut || camCost < 0.015) { uPix[p] = float4(cam, max(camCost, 0), 1); return; }  // the camera (or a model's own) motion already fits: most of the screen
    [unroll] for (int i = 0; i < 9; i++) {
        int2 b = clamp((p + offs[i]) / 8, int2(0, 0), grid - 1);
        float2 mv = t3.Load(int3(b, 0)).xy;
        float c = pixCost(p, mv);
        if (!camOut && c < best && c < camCost * 0.5 - prm2.w) { best = c; bestMv = mv; isCam = 0; }
    }
    // refinement around the chosen block motion (limbs and other small parts move unlike their 16-pixel block)
    if (!camOut && isCam < 0.5) {
        float step = 4;
        [loop] for (int r = 0; r < 3; r++) {
            float2 m0 = bestMv;
            float2 d4[4] = { float2(step, 0), float2(-step, 0), float2(0, step), float2(0, -step) };
            [unroll] for (int j = 0; j < 4; j++) {
                float c = pixCost(p, m0 + d4[j]);
                if (c < best) { best = c; bestMv = m0 + d4[j]; }
            }
            step *= 0.5;
        }
    }
    uPix[p] = float4(bestMv, max(best, 0), isCam);
}

// splat: every B pixel moved half its motion forward to where it is at the midpoint; where several land
// on one pixel the nearest wins (pass 0: smallest depth by atomic min, pass 1: the winner writes its motion).
// t0 = per-pixel motion, t1 = B depth; u0 = midpoint depth (uint, cleared to ~0), u1 = midpoint motion
RWTexture2D<uint> uMidD : register(u0);
RWTexture2D<float4> uMidM : register(u1);
[numthreads(8, 8, 1)]
void cs_splat(uint3 id : SV_DispatchThreadID) {
    if (id.x >= (uint)size.x || id.y >= (uint)size.y) return;
    int2 p = int2(id.xy);
    float4 m = t0.Load(int3(p, 0));
    float dmin = t1.Load(int3(p, 0)).r;  // with the 3x3 nearest, like the motion (cs_pixel)
    [unroll] for (int ny = -1; ny <= 1; ny++)
        [unroll] for (int nx = -1; nx <= 1; nx++) {
            float4 e = t1.Load(int3(clamp(p + int2(nx, ny), int2(0, 0), int2(size.xy) - 1), 0));
            if (e.w > 0.5) dmin = min(dmin, e.x);
        }
    uint d = asuint(saturate(dmin));  // non-negative floats keep their order as uints, so InterlockedMin works
    // the 2x2 pixels around where the pixel centre lands (a single pixel leaves cracks in moving parts, which the
    // hole filling would then fill with background)
    int2 t0 = int2(floor(float2(p) + 0.5 * m.xy));
    [unroll] for (int j = 0; j < 4; j++) {
        int2 t = t0 + int2(j & 1, j >> 1);
        if (any(t < 0) || any(t >= int2(size.xy))) continue;
        if (prm.x < 0.5) { uint old; InterlockedMin(uMidD[t], d, old); }
        else if (uMidD[t] == d) uMidM[t] = m;
    }
}

// interp: t0 = B scene, t1 = A scene, t2 = per-pixel motion, t3 = B final (with the HUD), t4 = midpoint
// motion, t5 = midpoint depth
Texture2D<uint> tMidD : register(t5);
struct VOut { float4 pos : SV_Position; };
// One triangle covering the screen from the vertex id alone (no vertex buffer, fgGenerate draws 3 vertices).
VOut vs_full(uint i : SV_VertexID) {
    VOut o;
    float2 uv = float2((i << 1) & 2, i & 2);
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
// Catmull-Rom sampling (9 bilinear taps): sharper than bilinear when a frame is moved by a fraction of a pixel.
// Not used at the moment (see ps_interp), kept for trying again.
float3 sampleCR(Texture2D<float4> t, float2 uv) {
    float2 pos = uv * size.xy, tc = floor(pos - 0.5) + 0.5, f = pos - tc;
    float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f), w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    float2 w12 = w1 + w2, o12 = w2 / w12;
    float2 t0 = (tc - 1) * size.zw, t3 = (tc + 2) * size.zw, t12 = (tc + o12) * size.zw;
    float3 c = 0;
    c += t.SampleLevel(lin, float2(t0.x, t0.y), 0).rgb * w0.x * w0.y;
    c += t.SampleLevel(lin, float2(t12.x, t0.y), 0).rgb * w12.x * w0.y;
    c += t.SampleLevel(lin, float2(t3.x, t0.y), 0).rgb * w3.x * w0.y;
    c += t.SampleLevel(lin, float2(t0.x, t12.y), 0).rgb * w0.x * w12.y;
    c += t.SampleLevel(lin, float2(t12.x, t12.y), 0).rgb * w12.x * w12.y;
    c += t.SampleLevel(lin, float2(t3.x, t12.y), 0).rgb * w3.x * w12.y;
    c += t.SampleLevel(lin, float2(t0.x, t3.y), 0).rgb * w0.x * w3.y;
    c += t.SampleLevel(lin, float2(t12.x, t3.y), 0).rgb * w12.x * w3.y;
    c += t.SampleLevel(lin, float2(t3.x, t3.y), 0).rgb * w3.x * w3.y;
    return saturate(c);
}
// a fully saturated colour for a in [0, 1) round the colour wheel (debug view)
float3 hue(float a) { return saturate(abs(frac(a + float3(0, 2.0 / 3, 1.0 / 3)) * 6 - 3) - 1); }
float4 ps_interp(VOut i) : SV_Target {
    float2 p = i.pos.xy;  // pixel centre
    int2 ip = int2(p);
    int2 mx = int2(size.xy) - 1;
    // the motion of the B pixel that lands here at the midpoint: from the splat; holes take the farthest
    // splatted neighbour (uncovered background), else q + 0.5 * motion(q) = p solved by iteration
    float4 m = 0;
    float2 q;
    bool hole = tMidD.Load(int3(ip, 0)) == 0xFFFFFFFF;  // no B pixel lands here: background B hides, seen in A
    if (!hole) m = t4.Load(int3(ip, 0));
    else {
        // search outwards in 8 directions (holes can be wide: background moving fast behind a near object, or the
        // screen edge where B's pixels left the screen); the farthest splatted pixel found gives the motion
        uint far = 0; int2 fp = int2(-1, -1);
        static const int2 dir[8] = { int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1), int2(1, 1), int2(-1, 1), int2(1, -1), int2(-1, -1) };
        static const int dist[8] = { 1, 2, 3, 5, 8, 12, 18, 27 };
        [loop] for (int r = 0; r < 8 && fp.x < 0; r++)
            [unroll] for (int j = 0; j < 8; j++) {
                int2 n = ip + dir[j] * dist[r];
                if (any(n < 0) || any(n > mx)) continue;
                uint dn = tMidD.Load(int3(n, 0));
                if (dn != 0xFFFFFFFF && dn >= far) { far = dn; fp = n; }
            }
        if (fp.x >= 0) m = t4.Load(int3(fp, 0));
        else {
            q = p;
            [unroll] for (int k = 0; k < 4; k++) {
                m = t2.Load(int3(clamp(int2(q), int2(0, 0), mx), 0));
                q = p - 0.5 * m.xy;
            }
            m = t2.Load(int3(clamp(int2(q), int2(0, 0), mx), 0));
        }
    }
    // B's colour from half a step back along the motion, A's from half a step forward; blend where they agree
    q = p - 0.5 * m.xy;
    float3 cB = t0.SampleLevel(lin, q * size.zw, 0).rgb;  // bilinear: Catmull-Rom (sampleCR) scored lower on the animation set
    float3 cA = t1.SampleLevel(lin, (q + m.xy) * size.zw, 0).rgb;
    float3 dd = abs(cA - cB);
    float diff = dd.r + dd.g + dd.b;
    float w = saturate(1 - (diff - prm.z) / (prm.z * 3 + 1e-4));  // agree -> blend both, disagree -> B alone
    w *= saturate(1 - (m.z - prm.z) / (prm.z * 3 + 1e-4));  // and only where the motion itself matched well
    float3 c = lerp(cB, 0.5 * (cA + cB), w);
    float2 aUV = (q + m.xy) * size.zw;
    if (hole && all(aUV >= 0) && all(aUV <= 1)) c = cA;  // B has nothing here, so only A can show it
    // HUD: wherever B's final frame differs from B's scene, B's final pixel is used as is
    float3 f = t3.Load(int3(ip, 0)).rgb, s = t0.Load(int3(ip, 0)).rgb;
    bool ui = any(abs(f - s) > prm.w);
    int dbg = (int)prm.y;  // [FrameGen] Debug
    if (dbg == 1) {  // motion: hue = direction, brightness = length (32 px full)
        float len = length(m.xy);
        c = hue(atan2(m.y, m.x) / 6.2831853 + 0.5) * saturate(len / 32) + 0.1;
    } else if (dbg == 2) {  // red = HUD, green = camera motion chosen, blue = blend weight
        c = float3(ui ? 1 : 0, m.w, w);
        ui = false;
    } else if (dbg == 3) {
        c = cB;  // B moved to the midpoint, no blending
    }
    if (ui) c = f;
    return float4(c, 1);
}

// Build (headers are checked in; rebuild them after changing this file):
// fxc /nologo /O3 /T cs_5_0 /E cs_prep  /Vn g_fg_prep_cs   /Fh fg_prep_cs.h   fg.hlsl
// fxc /nologo /O3 /T cs_5_0 /E cs_block  /Vn g_fg_block_cs  /Fh fg_block_cs.h  fg.hlsl
// fxc /nologo /O3 /T cs_5_0 /E cs_pixel  /Vn g_fg_pixel_cs  /Fh fg_pixel_cs.h  fg.hlsl
// fxc /nologo /O3 /T cs_5_0 /E cs_splat  /Vn g_fg_splat_cs  /Fh fg_splat_cs.h  fg.hlsl
// fxc /nologo /O3 /T vs_5_0 /E vs_full  /Vn g_fg_full_vs   /Fh fg_full_vs.h   fg.hlsl
// fxc /nologo /O3 /T ps_5_0 /E ps_interp /Vn g_fg_interp_ps /Fh fg_interp_ps.h fg.hlsl
// fxc /nologo /O3 /T ps_3_0 /E ps_depth  /Vn g_fgdepth_ps   /Fh fgdepth_ps.h   fgdepth.hlsl
