// Depth test overlay (the d3d9_depthview control file): shows the captured scene depth as grayscale (near = white).
// params.x > 0: contrast, (1 - depth) * contrast. params.x <= 0: raw depth (for the probe).
sampler depth : register(s0);
float4 params : register(c0);

float4 main(float2 uv : TEXCOORD0) : COLOR {
    float z = tex2D(depth, uv).r;
    float v = params.x > 0 ? saturate((1 - z) * params.x) : z;
    return float4(v, v, v, 1);
}
