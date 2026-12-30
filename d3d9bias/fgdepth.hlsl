// Frame generation (fg.inc): the scene's readable depth (INTZ) and the moving models' motion (fgmv.inc), into a
// float4 target shared with the presenter: depth, motion x, motion y (NDC, last frame minus this), 1 where the
// motion is known (0 = use the camera). Drawn with ao.hlsl's vertex shader (full-screen quad) by fgSceneEnd.
// Kept compiled in with the rest of frame generation; only used with [FrameGen] Enable = 1.
// Build: the fgdepth line at the end of fg.hlsl.
sampler depthS : register(s0);
sampler mvS : register(s1);
float4 hasMv : register(c0);  // x: 1 when s1 holds this frame's motion
// Point-sampled at mip 0: depth must not be filtered across edges.
float4 ps_depth(float2 uv : TEXCOORD0) : COLOR0 {
    float d = tex2Dlod(depthS, float4(uv, 0, 0)).r;
    float4 m = hasMv.x > 0.5 ? tex2Dlod(mvS, float4(uv, 0, 0)) : float4(0, 0, 0, 0);
    return float4(d, m.xy, m.w);
}
