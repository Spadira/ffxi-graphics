// SMAA 1x ([Post] AA = 1, see post.inc), Jorge Jimenez et al. (smaa/SMAA.hlsl, MIT licence in
// smaa/LICENSE.txt), D3D9 path, luma edges; preset from /D SMAA_Q + SMAA_PRESET_LOW/MEDIUM/HIGH/ULTRA (default HIGH). Compiled once per pass with /D PASS=1..3:
//   1 edge detection: s0 scene                -> edges (rg)
//   2 blend weights:  s0 edges (linear), s1 area texture (linear), s2 search texture (point) -> weights
//   3 blending:       s0 scene (linear), s1 weights (linear) -> anti-aliased scene
// Our side only: a full-screen-quad VS for each pass and the samplers; all the SMAA maths is in smaa/SMAA.hlsl.
// The quad comes from aoQuad (ao.inc), already half-pixel corrected, so oPos is passed straight through.
float4 rtMetrics : register(c0);  // 1/width, 1/height, width, height
#define SMAA_RT_METRICS rtMetrics
#define SMAA_HLSL_3
// without /D SMAA_Q (the shared pass 3 build) the preset defaults to HIGH; pass 3 does not depend on it
#ifndef SMAA_Q
#define SMAA_PRESET_HIGH
#endif
#include "smaa/SMAA.hlsl"

#if PASS == 1
sampler colorTex : register(s0);
void vs_main(float4 pos : POSITION, float2 uv : TEXCOORD0, out float4 oPos : POSITION, out float2 oUv : TEXCOORD0,
             out float4 o0 : TEXCOORD1, out float4 o1 : TEXCOORD2, out float4 o2 : TEXCOORD3) {
    oPos = float4(pos.xy, 0, 1); oUv = uv;
    float4 off[3]; SMAAEdgeDetectionVS(uv, off);
    o0 = off[0]; o1 = off[1]; o2 = off[2];
}
float4 ps_main(float2 uv : TEXCOORD0, float4 o0 : TEXCOORD1, float4 o1 : TEXCOORD2, float4 o2 : TEXCOORD3) : COLOR {
    float4 off[3] = { o0, o1, o2 };
    return float4(SMAALumaEdgeDetectionPS(uv, off, colorTex), 0, 0);
}
#elif PASS == 2
sampler edgesTex : register(s0);
sampler areaTex : register(s1);
sampler searchTex : register(s2);
void vs_main(float4 pos : POSITION, float2 uv : TEXCOORD0, out float4 oPos : POSITION, out float2 oUv : TEXCOORD0,
             out float2 pix : TEXCOORD1, out float4 o0 : TEXCOORD2, out float4 o1 : TEXCOORD3, out float4 o2 : TEXCOORD4) {
    oPos = float4(pos.xy, 0, 1); oUv = uv;
    float4 off[3]; SMAABlendingWeightCalculationVS(uv, pix, off);
    o0 = off[0]; o1 = off[1]; o2 = off[2];
}
float4 ps_main(float2 uv : TEXCOORD0, float2 pix : TEXCOORD1, float4 o0 : TEXCOORD2, float4 o1 : TEXCOORD3, float4 o2 : TEXCOORD4) : COLOR {
    float4 off[3] = { o0, o1, o2 };
    return SMAABlendingWeightCalculationPS(uv, pix, off, edgesTex, areaTex, searchTex, float4(0, 0, 0, 0));
}
#else
sampler colorTex : register(s0);
sampler blendTex : register(s1);
void vs_main(float4 pos : POSITION, float2 uv : TEXCOORD0, out float4 oPos : POSITION, out float2 oUv : TEXCOORD0,
             out float4 o0 : TEXCOORD1) {
    oPos = float4(pos.xy, 0, 1); oUv = uv;
    SMAANeighborhoodBlendingVS(uv, o0);
}
float4 ps_main(float2 uv : TEXCOORD0, float4 o0 : TEXCOORD1) : COLOR {
    return SMAANeighborhoodBlendingPS(uv, o0, colorTex, blendTex);
}
#endif
