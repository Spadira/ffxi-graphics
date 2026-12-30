// FFXI's screen glow, fed from the averaged scene copy (glowfix.inc): brightened and given afterimages.
// s0: this frame's averaged scene copy   s1: last frame's result
// c0: x colour gain ([Post] GameGlow), y how much of last frame's result is kept this frame ([Post] GlowTrail,
//     scaled for the frame time), z opacity gain (alpha: how strongly the game lays the glow over the scene)
// Used by gfTrail, which draws it into the source's history target with the shared quad VS (ao.hlsl vs_main).
sampler cur : register(s0);
sampler hist : register(s1);
float4 c0 : register(c0);

// Gains first, then the brighter of now and last frame's (faded) result, per channel.
float4 ps_trail(float2 uv : TEXCOORD0) : COLOR {
    float4 a = tex2Dlod(cur, float4(uv, 0, 0));
    a.rgb *= c0.x;
    a.a *= c0.z;
    float4 h = tex2Dlod(hist, float4(uv, 0, 0)) * c0.y;
    return saturate(max(a, h));  // a trail fades out behind what moved; it never dims what is there now
}
