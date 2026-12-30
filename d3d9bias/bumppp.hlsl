// Per-pixel replacement for FFXI's bump-mapped surfaces ([Bump] PerPixel = 1): the game's lit vertex
// shaders (sun in tangent space, 0-4 lamps per mesh summed per vertex with a hard range cutoff) and its
// ps_1_1 normal-map shader become one vs_3_0/ps_3_0 pair. The sun and every lamp are lit per pixel with
// the normal map's normal, so lamps show the bumps too and their light has no per-vertex blotches.
// Currently unused, like bump.hlsl: the swap in h_CreatePS (shaders.inc) is switched off (user 11-21:
// normal maps stay vanilla), so [Bump] PerPixel / LampFade have no effect.
// Same inputs as the game's shaders: VS constants c0-c18 (the add-on copies them to PS c0-c18),
//   c0-c3 world*view*proj rows   c4 sun direction (mesh space)   c5.x fog floor   c6 sun colour
//   c7 ambient   c9 fog (x scale, z end)   c10.x fog ceiling   c11-c14 lamp positions (mesh space)
//   c15-c17 lamp red/green/blue, one lamp per lane   c18 lamp range squared per lane
// PS c20: x Strength, y Ambient (bump shading of ambient light), z LampFade (fraction of a lamp's
// range over which it fades out instead of cutting off)
// PS c21: fog colour   PS c22: fog mode (0 off, 1 vertex, 2 exp, 3 exp2, 4 linear), start, end, density
float4 vc[19] : register(c0);
float4 params : register(c20);
float4 fogColor : register(c21);
float4 fogParams : register(c22);
sampler base : register(s0);
sampler normals : register(s1);

struct VIn {
    float4 pos : POSITION0;
    float3 nrm : NORMAL0;
    float4 col : COLOR0;
    float2 uv : TEXCOORD0;
    float3 tan : POSITION1;
};
struct VOut {
    float4 pos : POSITION;
    float4 col : COLOR0;
    float2 uv : TEXCOORD0;
    float3 nrm : TEXCOORD1;
    float3 tan : TEXCOORD2;
    float4 mesh : TEXCOORD3;  // xyz mesh-space position, w eye depth
    float fog : TEXCOORD4;
};

// Transform and fog as the game's vertex shader (c0-c3, c5/c9/c10); lighting moves to the pixel shader.
VOut vsmain(VIn i) {
    VOut o;
    float4 p = float4(dot(i.pos, vc[0]), dot(i.pos, vc[1]), dot(i.pos, vc[2]), dot(i.pos, vc[3]));
    o.pos = p;
    o.col = i.col;
    o.uv = i.uv;
    o.nrm = i.nrm;
    o.tan = i.tan;
    o.mesh = float4(i.pos.xyz, p.w);
    // the game's vertex fog: linear in eye depth, clamped between its floor (c5.x) and ceiling (c10.x)
    o.fog = min(max((vc[9].z - p.w) * vc[9].x, vc[5].x), vc[10].x);
    return o;
}

// Sun and lamps lit per pixel with the bumped normal, then the game's colour maths and fog.
float4 psmain(VOut i) : COLOR {
    float4 albedo = tex2D(base, i.uv);
    float3 nt = tex2D(normals, i.uv).xyz * 2 - 1;
    float len = length(nt);
    nt.xy *= params.x;
    nt = normalize(nt) * len;

    // Tangent frame as the game builds it (binormal = normal x tangent), kept orthonormal per pixel.
    float3 N = normalize(i.nrm);
    float3 T = i.tan - N * dot(i.tan, N);
    T = dot(T, T) > 1e-8 ? normalize(T) : float3(1, 0, 0);
    float3 B = cross(N, T);
    // the sun into tangent space, as the game does per vertex, but with this pixel's frame
    float3 s = vc[4].xyz;
    float sun = saturate(dot(nt, float3(dot(T, s), dot(B, s), dot(N, s))));
    float3 n = normalize(nt.x * T + nt.y * B + nt.z * N);

    // Lamps: the game's falloff (N.L / distance squared), but per pixel and with the bumped normal.
    float4 d2, ndl;
    [unroll] for (int k = 0; k < 4; k++) {
        float3 L = vc[11 + k].xyz - i.mesh.xyz;
        d2[k] = max(dot(L, L), 1e-6);
        ndl[k] = dot(L, n) * rsqrt(d2[k]);
    }
    // LampFade > 0 fades a lamp out over the last part of its range; 0 keeps the game's hard cutoff.
    // Lanes with no lamp have range 0 and add nothing.
    float4 r2 = vc[18];
    float4 edge = params.z > 0 ? saturate((r2 - d2) / max(r2 * params.z, 1e-6)) : (d2 <= r2 ? 1 : 0);
    float4 inten = max(ndl, 0) / d2 * edge * (r2 > 0 ? 1 : 0);
    float3 lamps = float3(dot(inten, vc[15]), dot(inten, vc[16]), dot(inten, vc[17]));

    float shade = lerp(1, saturate(nt.z / max(len, 0.001)), params.y);
    // the game's combine: sun and ambient+lamps tinted by the vertex colour, each clamped as in the game's
    // ps_1_1 shader, then mul_x2 with the texture
    float3 sunCol = saturate(vc[6].rgb * i.col.rgb);
    float3 rest = saturate(vc[7].rgb * i.col.rgb * shade + lamps * i.col.rgb);
    float3 rgb = saturate(2 * (sun * sunCol + rest) * albedo.rgb);

    // fog by the device's fog mode (FFXI's own vertex fog, or table fog), as fixed-function would apply it
    float w = i.mesh.w, f = 1;
    if (fogParams.x == 1) f = i.fog;
    else if (fogParams.x == 2) f = exp(-fogParams.w * w);
    else if (fogParams.x == 3) f = exp(-(fogParams.w * w) * (fogParams.w * w));
    else if (fogParams.x == 4) f = (fogParams.z - w) / max(fogParams.z - fogParams.y, 1e-6);
    if (fogParams.x > 0) rgb = lerp(fogColor.rgb, rgb, saturate(f));
    return float4(rgb, saturate(4 * i.col.a * albedo.a));
}
