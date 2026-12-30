// Replacement for FFXI's normal-map pixel shader (ps_1_1):
//   tex t0; tex t1; texcoord t2; texcoord t3
//   dp3_sat r1, t1_bx2, v1_bx2      sun N.L (v1 = tangent-space sun direction)
//   mad r1, r1, t2, t3              * sun colour + (ambient + point lights)
//   mul_x2 r0, r1, t0
//   mul_x4 r0.w, v0.w, t0.w
// Built next to the game's shader (h_CreatePS) and drawn instead of it only while [Bump] Strength isn't 1,
// so Strength 1 stays exactly vanilla. c0 comes from [Bump] Strength / Ambient (Ambient defaults to 0).
// Same maths, plus: the normal's slope is multiplied by Strength, and the ambient/point-light
// term is darkened where the surface tilts away (Ambient = how much), so bumps show in shade too.
sampler base : register(s0);
sampler normals : register(s1);
float4 params : register(c0);  // x = Strength, y = Ambient

struct In {
    float4 d0 : COLOR0;
    float4 d1 : COLOR1;
    float4 t0 : TEXCOORD0;
    float4 t1 : TEXCOORD1;
    float4 t2 : TEXCOORD2;
    float4 t3 : TEXCOORD3;
};

float4 main(In i) : COLOR {
    float4 albedo = tex2D(base, i.t0.xy);
    float3 n = tex2D(normals, i.t1.xy).xyz * 2 - 1;
    // scale the slope but keep the normal's length (the game uses the map's normal unnormalised)
    float len = length(n);
    n.xy *= params.x;
    n = normalize(n) * len;
    // *2 - 1 is the _bx2 modifier; d1 is the game's tangent-space sun direction packed into a colour
    float sun = saturate(dot(n, i.d1.xyz * 2 - 1));
    // n.z / len is how far the bumped normal still faces out of the surface; Ambient blends that darkening in
    float shade = lerp(1, saturate(n.z / max(len, 0.001)), params.y);
    // No clip at 1 here: on DXVK the game's ps_1_1 doesn't clip its registers either (bumptest BUMPTEST_BRIGHT).
    float3 lit = sun * saturate(i.t2.xyz) + saturate(i.t3.xyz) * shade;
    // mul_x2 on colour, mul_x4 on alpha, as in the original
    return float4(2 * lit * albedo.rgb, saturate(4 * i.d0.w * albedo.w));
}
