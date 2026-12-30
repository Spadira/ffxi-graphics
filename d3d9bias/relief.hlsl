// [Bump] Relief = 1: FFXI's normal-mapped surfaces with the relief lit the right way round (relief.inc).
// The game stores d(height)/dv in its normal maps' red and d(height)/du in green, but lights them as if they were
// the other way about, so its bumps are lit from 90 degrees off. This vs_3_0/ps_3_0 pair does the game's own lighting
// (its vertex shader's sun and lamps, its ps_1_1's combine) and changes only what a tilted normal changes:
// with a flat map every pixel is what the game draws.
//   slopes: from the original height map (s7, d/du d/dv) or, when that isn't known, the game's own map (s1)
//   mirrored surfaces: the signs of +u and +v against the game's tangent frame come from screen derivatives
//   Shade / Lamps: the ambient light and the game's per-vertex lamp light are scaled by how the bump turns toward them
// c0-c18: the game's constants (see bumppp.hlsl), in both shaders.
// PS c20: x Strength, y Shade, z Lamps, w 1 = s7 holds slopes   c21 fog colour
// c22: fog mode (0 off, 1 vertex, 2 exp, 3 exp2, 4 linear), start, end, density   c23.xyz: shade light, mesh space
// VS c200: 1 for each lamp the game's own vertex shader reads (its other lanes can hold anything)
float4 vc[19] : register(c0);
float4 lampOn : register(c200);
float4 params : register(c20);
float4 fogColor : register(c21);
float4 fogParams : register(c22);
float4 sky : register(c23);
sampler base : register(s0);
sampler normals : register(s1);
sampler slopes : register(s7);

struct VIn { float4 pos : POSITION0; float3 nrm : NORMAL0; float4 col : COLOR0; float2 uv : TEXCOORD0; float3 tan : POSITION1; };
struct VOut {
    float4 pos : POSITION;
    float4 col : COLOR0;
    float2 uv : TEXCOORD0;
    float3 nrm : TEXCOORD1;
    float3 tan : TEXCOORD2;
    float4 mesh : TEXCOORD3;  // mesh-space position, w eye depth
    float4 sun : TEXCOORD4;   // the game's tangent-space sun direction (its oD1), w fog
    float3 lamp : TEXCOORD5;  // the game's per-vertex lamp light
};

VOut vsmain(VIn i) {
    VOut o;
    float4 p = float4(dot(i.pos, vc[0]), dot(i.pos, vc[1]), dot(i.pos, vc[2]), dot(i.pos, vc[3]));
    o.pos = p; o.col = i.col; o.uv = i.uv; o.nrm = i.nrm; o.tan = i.tan;
    o.mesh = float4(i.pos.xyz, p.w);
    float3 b = cross(i.nrm, i.tan), s = vc[4].xyz;
    // oD1 is a colour output, so the game's value is held to -1..1 before it is interpolated
    o.sun.xyz = clamp(float3(dot(i.tan, s), dot(b, s), dot(i.nrm, s)), -1, 1);
    o.sun.w = min(max((vc[9].z - p.w) * vc[9].x, vc[5].x), vc[10].x);
    float4 d2, ndl;
    [unroll] for (int k = 0; k < 4; k++) {
        float3 L = vc[11 + k].xyz - i.pos.xyz;
        d2[k] = dot(L, L);
        ndl[k] = dot(L, i.nrm);
    }
    d2 = max(d2, 1e-12);
    float4 r = rsqrt(d2);
    float4 a = max(ndl * r * (r * r) * (vc[18] >= d2 ? 1 : 0), 0) * (vc[18] > 0 ? 1 : 0) * lampOn;
    o.lamp = float3(dot(a, vc[15]), dot(a, vc[16]), dot(a, vc[17])) * i.col.rgb;
    return o;
}

float4 psmain(VOut i) : COLOR {
    float4 albedo = tex2D(base, i.uv);
    // slope of the height along +u and +v
    float3 m = tex2D(normals, i.uv).xyz * 2 - 1;
    float2 q = params.w > 0 ? tex2D(slopes, i.uv).xy * 4 : -m.yx / max(m.z, 0.2);
    q *= params.x;

    float3 N = normalize(i.nrm);
    float3 T = i.tan - N * dot(i.tan, N);
    T = dot(T, T) > 1e-8 ? normalize(T) : float3(0, 0, 0);
    float3 B = cross(N, T);
    // which way +u and +v run against T and B (constant over a triangle; about one in five is mirrored)
    float3 dp1 = ddx(i.mesh.xyz), dp2 = ddy(i.mesh.xyz);
    float2 du1 = ddx(i.uv), du2 = ddy(i.uv);
    float det = du1.x * du2.y - du1.y * du2.x, sg = det < 0 ? -1 : 1;
    float su = dot(dp1 * du2.y - dp2 * du1.y, T) * sg < 0 ? -1 : 1;
    float sv = dot(dp2 * du1.x - dp1 * du2.x, B) * sg < 0 ? -1 : 1;
    float3 n = normalize(float3(-su * q.x, -sv * q.y, 1));

    float sun = saturate(dot(n, i.sun.xyz));

    // Shade: the sky's light leans a little (sky, from above and the sun's side), so bumps show without the sun.
    // Only the difference from the flat surface counts: the average brightness stays the game's.
    float3 S = float3(dot(T, sky.xyz), dot(B, sky.xyz), dot(N, sky.xyz));
    float shade = clamp(1 + params.y * (dot(n, S) - S.z), 0.5, 1.5);

    // Lamps: the game's per-vertex light times (lamps on the bump) / (lamps on the flat surface) at this pixel
    float turn = 1;
    [branch] if (params.z > 0 && dot(i.lamp, 1) > 0) {
        float3 nm = n.x * T + n.y * B + n.z * N;
        float4 d2, lb, lf;
        [unroll] for (int k = 0; k < 4; k++) {
            float3 L = vc[11 + k].xyz - i.mesh.xyz;
            d2[k] = max(dot(L, L), 1e-4);
            lb[k] = dot(L, nm);
            lf[k] = dot(L, N);
        }
        // weights: lamp brightness / distance squared, fading over the last part of the range so nothing pops
        float4 w = (vc[15] + vc[16] + vc[17]) / d2 * saturate((vc[18] - d2) / max(vc[18] * 0.25, 1e-6)), r = rsqrt(d2);
        float soft = 0.15 * dot(w, 1) + 1e-8;  // keeps grazing light from blowing the ratio up
        turn = clamp((dot(w, max(lb * r, 0)) + soft) / (dot(w, max(lf * r, 0)) + soft), 0.4, 1.8);
        turn = lerp(1, turn, params.z);
    }
    // the game's combine: each interpolated colour clamped as ps_1_1 does, then x2 with the texture
    float3 lit = sun * saturate(vc[6].rgb * i.col.rgb) + saturate(vc[7].rgb * i.col.rgb * shade + i.lamp * turn);
    // (not clipped before the fog: the game's ps_1_1 isn't either on DXVK, and bright fogged surfaces would go dull)
    float3 rgb = 2 * lit * albedo.rgb;

    float w = i.mesh.w, f = 1;  // table fog too: DXVK takes clip w for draws with a vertex shader, whatever the projection (relieftest flat_table*)
    if (fogParams.x == 1) f = i.sun.w;
    else if (fogParams.x == 2) f = exp(-fogParams.w * w);
    else if (fogParams.x == 3) f = exp(-(fogParams.w * w) * (fogParams.w * w));
    else if (fogParams.x == 4) f = (fogParams.z - w) / max(fogParams.z - fogParams.y, 1e-6);
    if (fogParams.x > 0) rgb = lerp(fogColor.rgb, rgb, saturate(f));
    return float4(rgb, saturate(4 * i.col.a * albedo.a));
}
