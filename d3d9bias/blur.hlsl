// Bloom blur: one 9-tap Gaussian pass along c0.xy (texel step times spread).
// Unused: blur_ps.h is still built, but nothing includes it (bloom is the chain in post.hlsl).
sampler src : register(s0);
float4 step : register(c0);

float4 main(float2 uv : TEXCOORD0) : COLOR {
    // one side of a normalised 9-tap Gaussian; the centre counts once, every other tap twice
    const float w[5] = { 0.227027, 0.1945946, 0.1216216, 0.054054, 0.016216 };
    float4 c = tex2D(src, uv) * w[0];
    for (int i = 1; i < 5; i++) {
        c += tex2D(src, uv + step.xy * i) * w[i];
        c += tex2D(src, uv - step.xy * i) * w[i];
    }
    return c;
}
