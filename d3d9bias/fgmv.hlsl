// Frame generation motion vectors (fgmv.inc): moving models (FFXI's CPU-animated characters) drawn again at the
// end of the scene with this frame's and last frame's vertex positions and transforms; the output is how far
// each visible pixel moved, in NDC (last frame minus this frame), depth-tested against the scene.
// Kept compiled in with the rest of frame generation; only used with [FrameGen] Enable = 1.
//   c0-c3  this frame's clip rows (clip.j = dot(float4(pos, 1), c[j]))   c4-c7  last frame's
float4 cur[4] : register(c0);
float4 prv[4] : register(c4);
struct VOut { float4 pos : POSITION; float4 c : TEXCOORD0; float4 p : TEXCOORD1; };
// a = this frame's position, b = the same vertex last frame (fgmvRenderImpl interleaves them). Rasterised
// at this frame's position so the depth test against the scene matches what is on screen.
VOut vs_mv(float3 a : POSITION, float3 b : TEXCOORD0) {
    VOut o;
    float4 va = float4(a, 1), vb = float4(b, 1);
    o.c = float4(dot(va, cur[0]), dot(va, cur[1]), dot(va, cur[2]), dot(va, cur[3]));
    o.p = float4(dot(vb, prv[0]), dot(vb, prv[1]), dot(vb, prv[2]), dot(vb, prv[3]));
    o.pos = o.c;
    return o;
}
// The divide is per pixel, not per vertex: NDC is not linear across a triangle. w = 1 marks "motion known".
float4 ps_mv(VOut i) : COLOR0 {
    float2 d = i.p.xy / i.p.w - i.c.xy / i.c.w;
    return float4(d, 0, 1);
}
// fxc /nologo /O3 /T vs_3_0 /E vs_mv /Vn g_fgmv_vs /Fh fgmv_vs.h fgmv.hlsl
// fxc /nologo /O3 /T ps_3_0 /E ps_mv /Vn g_fgmv_ps /Fh fgmv_ps.h fgmv.hlsl
