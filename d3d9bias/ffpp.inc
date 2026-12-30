// Per-pixel fixed-function lighting ([Lights] PerPixel = 1, live): a lit draw with no game shader gets a
// vs_3_0/ps_3_0 pair generated from its exact fixed-function state (lights by type, material sources,
// normalisation, texture stages, fog), so D3D9's per-vertex lighting runs per pixel on any backend.
// Pairs are compiled with d3dcompiler_47 on first sight of a state combination and cached, in memory
// and as bytecode in the cache folder (ffpp\*.vs / *.ps), so later sessions skip the compile. Any state
// the generator does not cover (specular, texture coordinate generation or transforms, vertex blending,
// flat shading, bump stage ops, non-2D textures) leaves that draw to the fixed-function pipeline.
// It reads the state copy in ffstate.inc and is driven by perPixelDraw (d3d9bias.cpp) through ffPrepare. The same
// generated pair also serves shadow lift ([Shadows] Lift) and the unlit ground normal-map draws (nmap.inc). Also here:
// the lamp hold, the device sync check, and the "lamps:" / "per-pixel frame:" diagnosis logs.
typedef HRESULT(STDMETHODCALLTYPE* SetMaterial_t)(void*, const D3DMATERIAL9*);
typedef HRESULT(WINAPI* Compile_t)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT, IUnknown**, IUnknown**);
static SetMaterial_t o_SetMaterial;
static D3DMATERIAL9 g_material;                   // the game's material, as last set
static volatile LONG g_ffPerPixel = 1;            // [Lights] PerPixel
static bool g_ffLit = true;                       // generating for a lit draw (else vertex colours as they are)
static bool g_ffLift;                             // shadow draw: vertices moved toward the camera ([Shadows] Lift)
static volatile float g_shadowLift = 0.05f;       // [Shadows] Lift, world units; 0 = depth bias as before
// [Lights] RangeFade (0-1: part of a lamp's range over which it fades out instead of stopping) and
// MinDistance (world units, m: lamp falloff uses sqrt(d^2 + m^2), a soft cap with no hot spot where a lamp
// nearly touches a surface, yet still falling off smoothly near the lamp). Per-pixel lamps only; both 0 = exactly the game's lighting. Live.
static volatile float g_ffRangeFade, g_ffMinDist;
// [Lights] SunPerPixel (live): 0 = directional lights (sun, FFXI's upward indoor fill light) lit per vertex
// exactly as the game, lamps per pixel. Per-pixel directional light on smoothed low-poly beams turns
// diverging vertex normals into bright streaks the game never shows.
static volatile LONG g_ffSunPP = 1;
static bool g_ffSunVert;  // this pair lights its directional lights in the vertex shader
// [Lights] LampLimit (live, 0 = off): per-pixel lamp light is capped at LampLimit x the game's own per-vertex
// lamp light at that spot. FFXI's lamps have no shadows and pure inverse-square falloff, so they shine
// through ceilings and blow up near their light point; per-vertex lighting on coarse meshes hid that, per
// pixel shows ghost pools and streaks. The cap keeps the smooth per-pixel shape only where the game lit.
static volatile float g_ffLampLimit;
static volatile float g_ffKnee;  // [Lights] Highlights: lit colours above it roll off toward white instead of clipping (0 = clip, as the game)
static bool g_ffLampVert;  // this pair also computes the per-vertex lamp light, as the cap
// Ground normal maps (nmap.inc): this pair tilts its normal by a normal map on sampler 7, sampled with stage 0's
// texture coordinates; [Bump] Ground scales the tilt (PS c14.x). g_nmWant = the map for this draw.
static bool g_ffNm;
static bool g_ffRel;  // [Bump] Extend: relief from s7's slopes (relief.inc), as a change to the game's light only; PS c14.x strength, c14.y shade, c15 sky light
static int g_ffXf[8];  // per texcoord set: 0 = as is, 1 + stage = transformed by that stage's texture matrix (VS c55 + 4 * stage)
static volatile float g_nmStrength = 1.0f;        // [Bump] Ground
static IDirect3DTexture9* g_nmWant;               // set per draw, bound by nmApply
static unsigned g_relExtDraws;  // extended draws, for relFrame's log line
static bool g_nmBoundValid;  // false after a state block / reset: sampler 7 re-sent before use
static IDirect3DTexture9* nmFor(void* dev);
static IDirect3DTexture9* relFor(IDirect3DBaseTexture9* base, int kind);
static bool relOwnAny(); static bool g_relOwnDraw;
static void nmStats();
static bool nmHas(void* dev);  // the stage-0 texture has a normal map file
static float g_nmSun[3];  // world direction of the last directional light a lit draw had
// The generated shaders copy the ACTIVE backend's fixed-function quirks, measured and read from source:
//   DXVK: fog depth z/w when the projection is not perspective by its wNear/wFar test (FFXI's _33 == _34
//         is such a matrix, so its table fog is effectively off), else 1/w; lamp distance and range in camera
//         units; un-normalised normals scaled by the whole world*view inverse.
//   dgVoodoo (Phong on): fog by clip w; lamp distance and range in world units (view scale left out);
//         un-normalised normals scaled by the world matrix only.
// The backend is [Chain] Backend in the ini (read once, default dgvoodoo); a test ini must set it or the shaders
// follow dgVoodoo.
static int g_ffDxvk = -1;  // -1 = not read yet
static bool ffDxvk() {
    if (g_ffDxvk < 0) {
        char b[32] = "";
#ifdef FFXICHAIN_NO_DGVOODOO
        strcpy_s(b, "dxvk");  // the share build always runs DXVK (merged.cpp)
#else
        if (g_ini[0]) GetPrivateProfileStringA("Chain", "Backend", "dgvoodoo", b, sizeof(b), g_ini);
#endif
        g_ffDxvk = _stricmp(b, "dxvk") == 0;
        logf("per-pixel lighting follows %s", g_ffDxvk ? "DXVK" : "dgVoodoo");
    }
    return g_ffDxvk != 0;
}
static volatile LONG g_ffFogDepth;                // [Lights] FogDepth: 0 = clip w (eye distance), 2 = projected z/w
static float g_xfWorld[16];                       // D3DTS_WORLD as the game set it
static bool g_ffWorldDirty = true;
// Shader-ready matrices, rebuilt by ffUpdateMatrices only when world, view or projection changed:
// transposed world*view, inverse world*view rows (normals, camera space), inverse world rows (normal length).
static float g_ffWorldT[4][4], g_ffNormalM[3][4], g_ffNormalW[3][4];
static float g_ffViewProjT[4][4], g_ffCam[4], g_ffFwd[4];  // transposed projection; camera and forward in camera space
static unsigned g_ffVPVer, g_ffVPSeen = ~0u;      // view/projection version: bumped on change, compared to the last build
static DWORD g_ffTexType[8];                      // D3DRESOURCETYPE of each stage's texture
// What the current vertex layout gives: ok = untransformed position; normal; diffuse/specular colour; texcoord sets.
struct FFInputs { bool ok, normal, col0, col1; int ntex; };
static FFInputs g_ffIn;
struct FFPair { void* vs; void* ps; int xf[8]; };  // xf: g_ffXf of the state it was made for
static std::map<std::string, FFPair> g_ffPairs;    // key -> compiled pair (vs 0 = not supported/failed)
static std::map<std::string, unsigned> g_ffMisses; // reason -> sampled count, for the log
static unsigned g_ffDrawsPP, g_ffDrawsFF;         // lit draws per pixel / left to fixed function, per 30 s
static DWORD g_ffLogTime;

// A float render state (fog start/end/density) from its stored bits.
static float rsFloat(DWORD s) { float f; memcpy(&f, &g_ffRS[s], 4); return f; }
static bool g_ffClobbered;  // VS c0-c30 hold our matrices and lights, not the game's

// SetMaterial hook: keeps our copy for the PS material constants.
static HRESULT STDMETHODCALLTYPE h_SetMaterial(void* dev, const D3DMATERIAL9* m) {
    if (m) g_material = *m;
    return o_SetMaterial(dev, m);
}

// Vertex inputs from an FVF (SetFVF hook). XYZRHW and friends are pretransformed: not ok.
static void ffInputsFromFVF(DWORD fvf) {
    FFInputs in = {};
    DWORD pos = fvf & D3DFVF_POSITION_MASK;
    in.ok = pos == D3DFVF_XYZ || (pos >= D3DFVF_XYZB1 && pos <= D3DFVF_XYZB5);
    in.normal = (fvf & D3DFVF_NORMAL) != 0;
    in.col0 = (fvf & D3DFVF_DIFFUSE) != 0;
    in.col1 = (fvf & D3DFVF_SPECULAR) != 0;
    in.ntex = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    g_ffIn = in;
}
// The same from a vertex declaration (SetVertexDeclaration hook). Called once per declaration change, not per
// draw, so GetDeclaration here is fine. Texcoord count = highest usage index + 1.
static void ffInputsFromDecl(void* decl) {
    FFInputs in = {};
    D3DVERTEXELEMENT9 e[MAXD3DDECLLENGTH + 1];
    UINT n = MAXD3DDECLLENGTH + 1;
    if (decl && SUCCEEDED(((IDirect3DVertexDeclaration9*)decl)->GetDeclaration(e, &n))) {
        for (UINT i = 0; i < n && e[i].Stream != 0xFF; i++) {
            BYTE u = e[i].Usage, ui = e[i].UsageIndex;
            if (u == D3DDECLUSAGE_POSITION && ui == 0) in.ok = true;
            else if (u == D3DDECLUSAGE_POSITIONT) { in.ok = false; break; }
            else if (u == D3DDECLUSAGE_NORMAL && ui == 0) in.normal = true;
            else if (u == D3DDECLUSAGE_COLOR && ui == 0) in.col0 = true;
            else if (u == D3DDECLUSAGE_COLOR && ui == 1) in.col1 = true;
            else if (u == D3DDECLUSAGE_TEXCOORD && ui < 8 && ui + 1 > in.ntex) in.ntex = ui + 1;
        }
    }
    g_ffIn = in;
}

// World matrix as the game set it; the shader matrices are rebuilt lazily at the next per-pixel draw.
static void ffSetWorld(const D3DMATRIX* m) {
    memcpy(g_xfWorld, &m->_11, sizeof(g_xfWorld));
    g_ffWorldDirty = true;
}

// Lighting runs in camera space, as D3D's does: FFXI's view matrix carries a scale, so world-space
// distances would not match the attenuation and range the game's lights were made for.
// VS c0-c3 world*view (transposed), c4-c7 projection (transposed), c8-c10 inverse(world*view) rows.
static void ffUpdateMatrices() {
    if (!g_ffWorldDirty && g_ffVPSeen == g_ffVPVer) return;
    g_ffWorldDirty = false;
    g_ffVPSeen = g_ffVPVer;
    double w[16], wv[16], inv[16];
    for (int i = 0; i < 16; i++) w[i] = g_xfWorld[i];
    mul4(w, g_view, wv);
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) {
        g_ffWorldT[i][j] = (float)wv[j * 4 + i];
        g_ffViewProjT[i][j] = (float)g_proj[j * 4 + i];
    }
    if (!inv4(wv, inv)) { memset(inv, 0, sizeof(inv)); inv[0] = inv[5] = inv[10] = inv[15] = 1; }
    for (int i = 0; i < 3; i++) { for (int j = 0; j < 3; j++) g_ffNormalM[i][j] = (float)inv[i * 4 + j]; g_ffNormalM[i][3] = 0; }
    // Un-normalised normals keep the length the world matrix gives them (the backends leave the view's scale out).
    if (!inv4(w, inv)) { memset(inv, 0, sizeof(inv)); inv[0] = inv[5] = inv[10] = inv[15] = 1; }
    for (int i = 0; i < 3; i++) { for (int j = 0; j < 3; j++) g_ffNormalW[i][j] = (float)inv[i * 4 + j]; g_ffNormalW[i][3] = 0; }
    // Camera and forward, constant in camera space. They go to PS c7/c8, but no generated shader reads them now
    // (dormant).
    g_ffCam[0] = g_ffCam[1] = g_ffCam[2] = g_ffCam[3] = 0;
    g_ffFwd[0] = g_ffFwd[1] = g_ffFwd[3] = 0; g_ffFwd[2] = 1;
}

// The lights the device has on for this draw: the game's (softened as sent) plus shared lamps.
static int ffActiveLights(D3DLIGHT9* out) {
    int n = 0;
    for (auto& e : g_lightEnabled) {
        if (!e.second || n >= 8) continue;
        auto it = g_lights.find(e.first);
        if (it != g_lights.end()) out[n++] = softenedLight(it->second);
    }
    for (size_t i = 0; i < g_shared.size() && n < 8; i++)
        if ((g_sharedMask >> i) & 1) out[n++] = softenedLight(g_shared[i]);
    return n;
}

// Notes why a draw fell back to fixed function: logged the first time per reason, counted (one in 16) for ffStats,
// and kept in g_ffLastMiss for the normal-map trace. Hot: the UI's pretransformed draws come through here.
static const char* g_ffLastMiss = "";
static void ffMiss(const char* why) {
    g_ffLastMiss = why;
    static unsigned tick;
    static std::map<const char*, bool> told;  // reasons are string literals: the pointer identifies them (no allocation per draw)
    if (!told[why]) { told[why] = true; logf("per-pixel lighting: first fixed-function fallback: %s", why); }
    if (!(++tick & 15)) g_ffMisses[why]++;
}

// Builds the state key; returns false (with a reason) when the generator does not cover the state.
// The key must capture everything ffSource reads, since it names the compiled pair. Also fills g_ffXf.
// Only runs when ffPrepare's binary memo misses, so the text formatting is not per draw.
static bool ffKey(const D3DLIGHT9* lights, int nl, std::string& key) {
    const DWORD* rs = g_ffRS;
    if (!g_ffIn.ok) { ffMiss("pretransformed or no position"); return false; }
    if (g_ffLit && !g_ffIn.normal) { ffMiss("no normals"); return false; }
    if (rs[D3DRS_SPECULARENABLE]) { ffMiss("specular"); return false; }
    if (rs[D3DRS_VERTEXBLEND] || rs[D3DRS_INDEXEDVERTEXBLENDENABLE]) { ffMiss("vertex blend"); return false; }
    if (rs[D3DRS_SHADEMODE] == D3DSHADE_FLAT) { ffMiss("flat shading"); return false; }
    if (g_ffIn.ntex > 6) { ffMiss("more than 6 texcoord sets"); return false; }
    char buf[512];
    memset(g_ffXf, 0, sizeof(g_ffXf));
    {   // every enabled stage reading a texcoord set must agree on its transform
        int seen[8]; for (int k = 0; k < 8; k++) seen[k] = -1;
        for (int st = 0; st < 8; st++) {
            if (g_ffTSS[st][D3DTSS_COLOROP] == D3DTOP_DISABLE) break;
            DWORD tci = g_ffTSS[st][D3DTSS_TEXCOORDINDEX] & 0xFFFF; if (tci >= 8) continue;
            // only 2D (COUNT2) transforms on stages 0-1 are handled; anything else is refused in the stage loop below
            int want = g_ffTSS[st][D3DTSS_TEXTURETRANSFORMFLAGS] == D3DTTFF_COUNT2 && st < 2 ? 1 + st : 0;
            if (seen[tci] >= 0 && seen[tci] != want) { ffMiss("texcoord set shared with a different transform"); return false; }
            seen[tci] = want; g_ffXf[tci] = want;
        }
    }
    auto src = [&](DWORD s) -> int {  // material source after vertex-colour presence: 0 material, 1 col0, 2 col1
        if (!rs[D3DRS_COLORVERTEX]) return 0;
        if (s == D3DMCS_COLOR1) return g_ffIn.col0 ? 1 : 0;
        if (s == D3DMCS_COLOR2) return g_ffIn.col1 ? 2 : 0;
        return 0;
    };
    // L/U lit or unlit, Z shadow lift, v sun per vertex, k lamp cap; inputs; material sources; normalize; light types
    int n = sprintf_s(buf, "%s%s%s in%d%d%d%d m%d%d%d nz%d l", g_ffLit ? (g_ffLift ? "LZ" : "L") : (g_ffLift ? "UZ" : "U"), g_ffSunVert ? "v" : "",
        g_ffLampVert ? "k" : "", g_ffIn.normal, g_ffIn.col0, g_ffIn.col1, g_ffIn.ntex,
        src(rs[D3DRS_DIFFUSEMATERIALSOURCE]), src(rs[D3DRS_AMBIENTMATERIALSOURCE]), src(rs[D3DRS_EMISSIVEMATERIALSOURCE]),
        rs[D3DRS_NORMALIZENORMALS] ? 1 : 0);
    for (int i = 0; i < nl; i++) n += sprintf_s(buf + n, sizeof(buf) - n, "%d", (int)lights[i].Type);
    int fog = 0;  // table mode wins over vertex mode, as in D3D9; +10 = vertex range fog
    if (rs[D3DRS_FOGENABLE]) {
        DWORD t = rs[D3DRS_FOGTABLEMODE], v = rs[D3DRS_FOGVERTEXMODE];
        DWORD mode = t != D3DFOG_NONE ? t : v;
        fog = mode == D3DFOG_NONE ? 0 : (int)mode + (t == D3DFOG_NONE && rs[D3DRS_RANGEFOGENABLE] ? 10 : 0);
    }
    n += sprintf_s(buf + n, sizeof(buf) - n, " f%d", fog);
    for (int st = 0; st < 8; st++) {
        const DWORD* t = g_ffTSS[st];
        DWORD cop = t[D3DTSS_COLOROP], aop = t[D3DTSS_ALPHAOP];
        if (cop == D3DTOP_DISABLE) break;
        bool cOk = (cop >= D3DTOP_SELECTARG1 && cop <= D3DTOP_BLENDCURRENTALPHA) || (cop >= D3DTOP_MODULATEALPHA_ADDCOLOR &&
            cop <= D3DTOP_MODULATEINVCOLOR_ADDALPHA) || cop == D3DTOP_MULTIPLYADD || cop == D3DTOP_LERP;
        bool aOk = aop == D3DTOP_DISABLE || (aop >= D3DTOP_SELECTARG1 && aop <= D3DTOP_BLENDCURRENTALPHA) ||
            aop == D3DTOP_MULTIPLYADD || aop == D3DTOP_LERP;
        if (!cOk || !aOk) { ffMiss("stage op"); return false; }
        if (t[D3DTSS_RESULTARG] != D3DTA_CURRENT) { ffMiss("result arg"); return false; }
        DWORD ttf = t[D3DTSS_TEXTURETRANSFORMFLAGS];
        // texture transforms are only taken on for normal-mapped draws (2D, stages 0-1); other draws keep fixed function
        if (ttf && !(g_ffNm && ttf == D3DTTFF_COUNT2 && st < 2)) { ffMiss("texture transform"); return false; }
        if (t[D3DTSS_TEXCOORDINDEX] & 0xFFFF0000) { ffMiss("texcoord generation"); return false; }
        DWORD tci = t[D3DTSS_TEXCOORDINDEX] & 0xFFFF;
        DWORD args[6] = { t[D3DTSS_COLORARG0], t[D3DTSS_COLORARG1], t[D3DTSS_COLORARG2],
                          t[D3DTSS_ALPHAARG0], t[D3DTSS_ALPHAARG1], t[D3DTSS_ALPHAARG2] };
        // Only the arguments each op reads count (unused ones keep whatever the game left there).
        auto used = [](DWORD op, int k) {
            if (op == D3DTOP_DISABLE) return false;
            if (k == 0) return op == D3DTOP_MULTIPLYADD || op == D3DTOP_LERP;
            if (k == 1) return op != D3DTOP_SELECTARG2;
            return op != D3DTOP_SELECTARG1;
        };
        bool usesTex = false;
        for (int k = 0; k < 6; k++) {
            if (!used(k < 3 ? cop : aop, k % 3)) { args[k] = D3DTA_CURRENT; continue; }
            DWORD sel = args[k] & D3DTA_SELECTMASK;
            if (sel == D3DTA_TEMP || sel == D3DTA_CONSTANT) { ffMiss("temp/constant arg"); return false; }
            usesTex |= sel == D3DTA_TEXTURE;
        }
        bool blendTex = cop == D3DTOP_BLENDTEXTUREALPHA || cop == D3DTOP_BLENDTEXTUREALPHAPM || aop == D3DTOP_BLENDTEXTUREALPHA;
        usesTex |= blendTex;
        if (usesTex) {
            if (!g_ffTex[st]) { ffMiss("texture arg without texture"); return false; }
            if (g_ffTexType[st] != D3DRTYPE_TEXTURE) { ffMiss("non-2D texture"); return false; }
            if ((int)tci >= g_ffIn.ntex) { ffMiss("missing texcoords"); return false; }
        }
        n += sprintf_s(buf + n, sizeof(buf) - n, " s%d:%lu.%lx.%lx.%lx/%lu.%lx.%lx.%lx t%lu%d%s", st, cop, args[0], args[1], args[2],
            aop, args[3], args[4], args[5], tci, usesTex ? 1 : 0, ttf ? "x" : "");
        if (n > 480) { ffMiss("too many stages"); return false; }  // keeps the next stage inside buf[512]
    }
    if (g_ffNm) n += sprintf_s(buf + n, sizeof(buf) - n, " nm%lu", g_ffTSS[0][D3DTSS_TEXCOORDINDEX] & 0xFFFF);
    if (g_ffRel) n += sprintf_s(buf + n, sizeof(buf) - n, " rel%lu", g_ffTSS[0][D3DTSS_TEXCOORDINDEX] & 0xFFFF);
    key = buf;
    return true;
}

// HLSL generation.
// One texture stage argument as an HLSL expression (.rgb or .a). Unknown selectors read as current.
static std::string ffArg(DWORD a, int st, bool alpha) {
    std::string v;
    switch (a & D3DTA_SELECTMASK) {
    case D3DTA_DIFFUSE: v = "dif"; break;
    case D3DTA_CURRENT: v = "cur"; break;
    case D3DTA_TEXTURE: v = "tx" + std::to_string(st); break;
    case D3DTA_TFACTOR: v = "tfactor"; break;
    case D3DTA_SPECULAR: v = "spec"; break;
    default: v = "cur"; break;
    }
    if (a & D3DTA_ALPHAREPLICATE) v = v + ".aaaa";  // "x.aaaa.rgb" is a valid swizzle chain
    if (a & D3DTA_COMPLEMENT) v = "(1 - " + v + ")";
    return alpha ? v + ".a" : v + ".rgb";
}
// One texture stage op as an HLSL expression, with the D3D9 formulas. Saturation is done once per stage by the caller.
static std::string ffOp(DWORD op, const std::string& a0, const std::string& a1, const std::string& a2, int st, bool alpha) {
    std::string ta = "tx" + std::to_string(st) + ".a";
    switch (op) {
    case D3DTOP_SELECTARG1: return a1;
    case D3DTOP_SELECTARG2: return a2;
    case D3DTOP_MODULATE: return a1 + " * " + a2;
    case D3DTOP_MODULATE2X: return "2 * " + a1 + " * " + a2;
    case D3DTOP_MODULATE4X: return "4 * " + a1 + " * " + a2;
    case D3DTOP_ADD: return a1 + " + " + a2;
    case D3DTOP_ADDSIGNED: return a1 + " + " + a2 + " - 0.5";
    case D3DTOP_ADDSIGNED2X: return "2 * (" + a1 + " + " + a2 + " - 0.5)";
    case D3DTOP_SUBTRACT: return a1 + " - " + a2;
    case D3DTOP_ADDSMOOTH: return a1 + " + " + a2 + " - " + a1 + " * " + a2;
    case D3DTOP_BLENDDIFFUSEALPHA: return "lerp(" + a2 + ", " + a1 + ", dif.a)";
    case D3DTOP_BLENDTEXTUREALPHA: return "lerp(" + a2 + ", " + a1 + ", " + ta + ")";
    case D3DTOP_BLENDFACTORALPHA: return "lerp(" + a2 + ", " + a1 + ", tfactor.a)";
    case D3DTOP_BLENDTEXTUREALPHAPM: return a1 + " + " + a2 + " * (1 - " + ta + ")";
    case D3DTOP_BLENDCURRENTALPHA: return "lerp(" + a2 + ", " + a1 + ", cur.a)";
    case D3DTOP_MULTIPLYADD: return a0 + " + " + a1 + " * " + a2;
    case D3DTOP_LERP: return "lerp(" + a2 + ", " + a1 + ", " + a0 + ")";
    }
    // Colour-only ops (alpha uses of these are refused by ffKey's ranges being the same; treat as arg1).
    if (alpha) return a1;
    // a1 ends in ".rgb" here (4 characters): swap that for ".a" to get its alpha. a1raw is unused (dormant).
    std::string a1a = a1.substr(0, a1.size() - 4) + ".a", a1raw = a1.substr(0, a1.size() - 4);
    switch (op) {
    case D3DTOP_MODULATEALPHA_ADDCOLOR: return a1 + " + " + a1a + " * " + a2;
    case D3DTOP_MODULATECOLOR_ADDALPHA: return a1 + " * " + a2 + " + " + a1a;
    case D3DTOP_MODULATEINVALPHA_ADDCOLOR: return "(1 - " + a1a + ") * " + a2 + " + " + a1;
    case D3DTOP_MODULATEINVCOLOR_ADDALPHA: return "(1 - " + a1 + ") * " + a2 + " + " + a1a;
    }
    return a1;
}

// Writes the vs_3_0 / ps_3_0 HLSL for the current state (the one ffKey just accepted). The VS transforms and
// passes position and normal in camera space; the PS does the lighting, the texture stages and fog.
// Register layout is documented at each block below; ffPrepare must upload to match.
static void ffSource(const D3DLIGHT9* lights, int nl, std::string& vs, std::string& ps) {
    const DWORD* rs = g_ffRS;
    auto src = [&](DWORD s) -> const char* {  // material source as a shader input, or 0 = the material constant
        if (!rs[D3DRS_COLORVERTEX]) return 0;
        if (s == D3DMCS_COLOR1 && g_ffIn.col0) return "i.col0";
        if (s == D3DMCS_COLOR2 && g_ffIn.col1) return "i.col1";
        return 0;
    };
    // VS output = PS input: texcoord sets start at TEXCOORD2 (0-1 carry position and normal), then the optional
    // per-vertex sun and lamp light. ffPrepare's ntex limits for those (5, or 4 with both) keep it all within TEXCOORD7.
    std::string io =
        "struct VOut { float4 pos : POSITION; float4 world : TEXCOORD0; float4 nrm : TEXCOORD1; float4 col0 : COLOR0; float4 col1 : COLOR1;";
    for (int t = 0; t < g_ffIn.ntex; t++) io += " float4 t" + std::to_string(t) + " : TEXCOORD" + std::to_string(t + 2) + ";";
    if (g_ffSunVert) io += " float4 sun : TEXCOORD" + std::to_string(g_ffIn.ntex + 2) + ";";
    if (g_ffLampVert) io += " float4 lampv : TEXCOORD" + std::to_string(g_ffIn.ntex + 2 + (g_ffSunVert ? 1 : 0)) + ";";
    io += " };\n";
    // VS c0-c3 world*view, c4-c7 projection, c8-c10 / c11-c13 normal matrices, c14 lift, c15-c30 sun lights,
    // c31-c54 lamps (cap), c55-c62 texture matrices (only declared when some set is transformed).
    bool anyXf = false; for (int t = 0; t < 8; t++) anyXf |= g_ffXf[t] != 0;
    vs = std::string(anyXf ? "float4 vc[63] : register(c0);\n" : "float4 vc[55] : register(c0);\n") +
         "struct VIn { float4 pos : POSITION0;";
    if (g_ffIn.normal) vs += " float3 nrm : NORMAL0;";
    if (g_ffIn.col0) vs += " float4 col0 : COLOR0;";
    if (g_ffIn.col1) vs += " float4 col1 : COLOR1;";
    for (int t = 0; t < g_ffIn.ntex; t++) vs += " float4 t" + std::to_string(t) + " : TEXCOORD" + std::to_string(t) + ";";
    vs += " };\n" + io +
        "VOut main(VIn i) {\n VOut o;\n float4 p = float4(i.pos.xyz, 1);\n"
        " float3 w = float3(dot(p, vc[0]), dot(p, vc[1]), dot(p, vc[2]));\n";
    // Shadow lift: a fixed distance toward the camera (vc[14].x, camera units), the same near and far.
    if (g_ffLift) vs += " { float len = length(w); w *= max(len - vc[14].x, len * 0.5) / max(len, 1e-6); }\n";
    vs += " o.pos = float4(dot(float4(w, 1), vc[4]), dot(float4(w, 1), vc[5]), dot(float4(w, 1), vc[6]), dot(float4(w, 1), vc[7]));\n";
    // nrm.w carries the normal's length after the matrix, for un-normalised normals: DXVK scales by the whole
    // world*view inverse, dgVoodoo by the world one only (see the backend notes at the top).
    if (g_ffLit)
        vs += " float3 n = float3(dot(i.nrm, vc[8].xyz), dot(i.nrm, vc[9].xyz), dot(i.nrm, vc[10].xyz));\n"
              " float3 nw = float3(dot(i.nrm, vc[11].xyz), dot(i.nrm, vc[12].xyz), dot(i.nrm, vc[13].xyz));\n"
              " o.world = float4(w, 0); o.nrm = float4(n, length(" + std::string(ffDxvk() ? "n" : "nw") + "));\n";
    else vs += " o.world = float4(w, 0); o.nrm = float4(0, 0, 1, 1);\n";
    if (g_ffSunVert) {  // directional lights per vertex: vc[15 + 2k] direction (camera space), vc[16 + 2k] diffuse
        vs += rs[D3DRS_NORMALIZENORMALS] ? " float3 vN = normalize(n);\n" : " float3 vN = normalize(n) * o.nrm.w;\n";
        vs += " float3 sd = 0;\n";
        int k = 0;
        for (int l = 0; l < nl; l++) {
            if (lights[l].Type != D3DLIGHT_DIRECTIONAL) continue;
            std::string d = std::to_string(15 + 2 * k), c = std::to_string(16 + 2 * k);
            vs += " sd += vc[" + c + "].rgb * max(dot(vN, -vc[" + d + "].xyz), 0);\n";
            k++;
        }
        vs += " o.sun = float4(sd, 0);\n";
    }
    if (g_ffLampVert) {  // the game's per-vertex lamp light: vc[31 + 3k] position+range, +1 attenuation + 1/view scale, +2 diffuse
        if (!g_ffSunVert)
            vs += rs[D3DRS_NORMALIZENORMALS] ? " float3 vN = normalize(n);\n" : " float3 vN = normalize(n) * o.nrm.w;\n";
        vs += " float3 lv = 0;\n";
        int k = 0;
        for (int l = 0; l < nl; l++) {
            if (lights[l].Type == D3DLIGHT_DIRECTIONAL) continue;
            std::string P = "vc[" + std::to_string(31 + 3 * k) + "]", A = "vc[" + std::to_string(32 + 3 * k) + "]",
                C = "vc[" + std::to_string(33 + 3 * k) + "]";
            vs += " { float3 V = " + P + ".xyz - w; float dd = length(V) * " + A + ".w; float3 L = V / max(length(V), 1e-6);\n"
                  "   float at = dd <= " + P + ".w ? 1 / max(" + A + ".x + " + A + ".y * dd + " + A + ".z * dd * dd, 1e-6) : 0;\n"
                  "   lv += " + C + ".rgb * max(dot(vN, L), 0) * at; }\n";
            k++;
        }
        vs += " o.lampv = float4(lv, 0);\n";
    }
    vs += g_ffIn.col0 ? " o.col0 = i.col0;\n" : " o.col0 = float4(1, 1, 1, 1);\n";
    vs += g_ffIn.col1 ? " o.col1 = i.col1;\n" : " o.col1 = float4(0, 0, 0, 0);\n";
    for (int t = 0; t < g_ffIn.ntex; t++) {  // texcoords: as is, or through the stage's 2D texture matrix
        std::string T = std::to_string(t);
        if (t < 8 && g_ffXf[t]) {
            std::string c0 = std::to_string(55 + 4 * (g_ffXf[t] - 1)), c1 = std::to_string(56 + 4 * (g_ffXf[t] - 1));
            vs += " { float4 tin = float4(i.t" + T + ".xy, 1, 0); o.t" + T + " = float4(dot(tin, vc[" + c0 + "]), dot(tin, vc[" + c1 + "]), 0, 1); }\n";
        } else vs += " o.t" + T + " = i.t" + T + ";\n";
    }
    vs += " return o;\n}\n";

    // PS c0 global ambient, c1-c4 material diffuse/ambient/specular/emissive, c5 fog colour,
    // c6 fog start/end/density, c7 camera, c8 view forward, c9 texture factor, c16+6i lights:
    // diffuse, ambient, position+range, direction, attenuation0/1/2+falloff, cos(theta/2)/cos(phi/2).
    ps = "float4 pc[64] : register(c0);\n";
    // Soft highlights (pc[14].z = the knee, 0 = off): a lit surface the game's sun (up to 1.4) and MODULATE2X push past
    // white keeps its texture's detail, rolling off between the knee and white; anything below the knee is unchanged.
    ps += "float3 ffKnee(float3 x, float k) { float w = 1 - k; return x <= k ? x : k + w * (1 - exp(-(x - k) / w)); }\n";
    for (int st = 0; st < 8; st++) ps += "sampler s" + std::to_string(st) + " : register(s" + std::to_string(st) + ");\n";
    ps += io + "float4 main(VOut i) : COLOR {\n";
    const char* d = src(rs[D3DRS_DIFFUSEMATERIALSOURCE]);
    const char* a = src(rs[D3DRS_AMBIENTMATERIALSOURCE]);
    const char* e = src(rs[D3DRS_EMISSIVEMATERIALSOURCE]);
    ps += std::string(" float4 md = ") + (d ? d : "pc[1]") + ";\n float4 ma = " + (a ? a : "pc[2]") +
          ";\n float4 me = " + (e ? e : "pc[4]") + ";\n";
    // Re-normalised per pixel either way (interpolation shortens it); without NORMALIZENORMALS the vertex's length
    // after the matrix is put back, since D3D lights an un-normalised normal at whatever length it has.
    ps += rs[D3DRS_NORMALIZENORMALS] ? " float3 N = normalize(i.nrm.xyz);\n" : " float3 N = normalize(i.nrm.xyz) * i.nrm.w;\n";
    ps += " float3 P = i.world.xyz;\n float3 amb = pc[0].rgb, dsum = 0, lsum = 0;\n float nmf = 1;\n";
    // Unlit draws have no normal, so the geometric one comes from the position derivatives, flipped to face the camera.
    // Ls/Lh/Lb (a light toward the sun, pc[15]) are computed but unused: the relief factor nmf uses the fixed light
    // described in nmap.inc, so they compile away (dormant). N gets the tilted normal; only lit draws have lights.
    if (g_ffNm) {  // tangent frame from derivatives (cotangent frame), map tilt scaled by pc[14].x
        std::string uv = "i.t" + std::to_string(g_ffTSS[0][D3DTSS_TEXCOORDINDEX] & 0xFFFF) + ".xy";
        ps += std::string(g_ffLit ? " { float3 Ng = normalize(i.nrm.xyz);" : " { float3 Ng = normalize(cross(ddx(P), ddy(P))); Ng *= dot(Ng, P) > 0 ? -1 : 1;") +
              " float3 dp1 = ddx(P), dp2 = ddy(P); float2 du1 = ddx(" + uv + "), du2 = ddy(" + uv + ");\n"
              "   float3 p2 = cross(dp2, Ng), p1 = cross(Ng, dp1); float3 T = p2 * du1.x + p1 * du2.x, B = p2 * du1.y + p1 * du2.y;\n"
              "   float im = rsqrt(max(max(dot(T, T), dot(B, B)), 1e-30)); float3 m = tex2D(s7, " + uv + ").xyz * 2 - 1; m.xy *= pc[14].x;\n"
              "   float3 Np = normalize(T * im * m.x + B * im * m.y + Ng * max(m.z, 0.05));\n"
              "   N = Np" + std::string(rs[D3DRS_NORMALIZENORMALS] ? "" : " * i.nrm.w") + ";\n"
              "   float3 Ls = dot(pc[15].xyz, pc[15].xyz) > 0 ? pc[15].xyz : normalize(float3(0.6, 0.8, 0)); float3 Lh = Ls - Ng * dot(Ls, Ng);\n"
              "   Lh = dot(Lh, Lh) > 1e-4 ? normalize(Lh) : normalize(T * im + 1e-6); float3 Lb = Lh * 0.8 + Ng * 0.6;\n"
              "   nmf = clamp(dot(normalize(float3(m.xy, max(m.z, 0.05))), float3(0.8638, -0.2591, 0.4319)) / 0.4319, 1 - pc[14].y, 1 + pc[14].y); }\n";
    }
    if (g_ffRel) {  // slopes along the real +u and +v on the surface; Nf is the flat normal the game lights
        std::string uv = "i.t" + std::to_string(g_ffTSS[0][D3DTSS_TEXCOORDINDEX] & 0xFFFF) + ".xy";
        ps += " float3 Nf = N; { float3 Ng = normalize(i.nrm.xyz), dp1 = ddx(P), dp2 = ddy(P); float2 du1 = ddx(" + uv + "), du2 = ddy(" + uv + ");\n"
              "   float sg = du1.x * du2.y - du1.y * du2.x < 0 ? -1 : 1; float3 U = (dp1 * du2.y - dp2 * du1.y) * sg, V = (dp2 * du1.x - dp1 * du2.x) * sg;\n"
              "   U -= Ng * dot(U, Ng); V -= Ng * dot(V, Ng); U *= rsqrt(max(dot(U, U), 1e-30)); V *= rsqrt(max(dot(V, V), 1e-30));\n"
              "   float2 q = tex2D(s7, " + uv + ").xy * (4 * pc[14].x); float3 Np = normalize(Ng - U * q.x - V * q.y); N = Np" +
              std::string(rs[D3DRS_NORMALIZENORMALS] ? "" : " * i.nrm.w") + ";\n"
              "   amb *= clamp(1 + pc[14].y * (dot(Np, pc[15].xyz) - dot(Ng, pc[15].xyz)), 0.5, 1.5); }\n";
    }
    // One block per light, unrolled: amb collects light ambient, dsum the sun's diffuse, lsum the lamps' (kept apart
    // so LampLimit can cap the lamps alone). Attenuation and spot cone follow the D3D9 formulas.
    for (int l = 0; l < nl; l++) {
        std::string b = std::to_string(16 + 6 * l);  // (unused)
        auto c = [&](int k) { return "pc[" + std::to_string(16 + 6 * l + k) + "]"; };
        ps += " {\n";
        if (lights[l].Type == D3DLIGHT_DIRECTIONAL && g_ffSunVert) {
            ps += "  amb += " + c(1) + ".rgb;\n";  // diffuse came from the vertex shader
            if (g_ffRel) ps += "  dsum += " + c(0) + ".rgb * (max(dot(N, -" + c(3) + ".xyz), 0) - max(dot(Nf, -" + c(3) + ".xyz), 0));\n";
            ps += " }\n";
            continue;
        }
        if (lights[l].Type == D3DLIGHT_DIRECTIONAL) {
            ps += "  float3 L = -" + c(3) + ".xyz; float att = 1;\n";
        } else {
            // pc[12]: x 1/view scale (distance in world units), y RangeFade, z MinDistance.
            ps += "  float3 V = " + c(2) + ".xyz - P; float3 L = normalize(V); float dist = length(V) * pc[12].x;\n"
                  "  float ad = sqrt(dist * dist + pc[12].z * pc[12].z);\n"
                  "  float att = dist <= " + c(2) + ".w ? 1 / max(" + c(4) + ".x + " + c(4) + ".y * ad + " + c(4) + ".z * ad * ad, 1e-6) : 0;\n"
                  "  if (pc[12].y > 0) att *= saturate((" + c(2) + ".w - dist) / max(" + c(2) + ".w * pc[12].y, 1e-6));\n";
            if (lights[l].Type == D3DLIGHT_SPOT)
                ps += "  float rho = dot(-L, " + c(3) + ".xyz);\n"
                      "  att *= rho > " + c(5) + ".x ? 1 : rho <= " + c(5) + ".y ? 0 : pow(saturate((rho - " + c(5) + ".y) / max(" + c(5) +
                      ".x - " + c(5) + ".y, 1e-6)), " + c(4) + ".w);\n";
        }
        ps += "  amb += " + c(1) + ".rgb * att;\n  " + std::string(lights[l].Type == D3DLIGHT_DIRECTIONAL ? "dsum" : "lsum") +
              " += " + c(0) + ".rgb * max(dot(N, L), 0) * att;\n }\n";
    }
    if (g_ffSunVert) ps += " dsum += i.sun.rgb;\n";
    if (g_ffLampVert) ps += " lsum = min(lsum, i.lampv.rgb * pc[13].x + pc[13].y);\n";  // pc[13]: LampLimit, margin
    ps += " dsum += lsum;\n";
    // D3D9's lit colour: emissive + material ambient * ambient + material diffuse * diffuse light, alpha from the
    // diffuse source. No specular (ffKey refuses it).
    if (g_ffLit) ps += " float4 dif = float4(saturate(me.rgb + ma.rgb * amb + md.rgb * dsum), md.a);\n float4 spec = float4(0, 0, 0, 0);\n";
    else ps += " float4 dif = i.col0;\n float4 spec = i.col1;\n";
    if (g_ffNm) ps += " dif.rgb *= nmf;\n";  // relief shading (lit and unlit)
    ps += " float4 tfactor = pc[9];\n float4 cur = dif;\n";
    // The texture stages, as the fixed-function blender runs them; a stage without a usable texture reads white.
    for (int st = 0; st < 8; st++) {
        const DWORD* t = g_ffTSS[st];
        DWORD cop = t[D3DTSS_COLOROP], aop = t[D3DTSS_ALPHAOP];
        if (cop == D3DTOP_DISABLE) break;
        std::string s = std::to_string(st);
        DWORD tci = t[D3DTSS_TEXCOORDINDEX] & 0xFFFF;
        if ((int)tci < g_ffIn.ntex && g_ffTex[st] && g_ffTexType[st] == D3DRTYPE_TEXTURE)
            ps += " float4 tx" + s + " = tex2D(s" + s + ", i.t" + std::to_string(tci) + ".xy);\n";
        else ps += " float4 tx" + s + " = float4(1, 1, 1, 1);\n";
        std::string c = ffOp(cop, ffArg(t[D3DTSS_COLORARG0], st, false), ffArg(t[D3DTSS_COLORARG1], st, false),
            ffArg(t[D3DTSS_COLORARG2], st, false), st, false);
        std::string al = aop == D3DTOP_DISABLE ? std::string("cur.a") : ffOp(aop, ffArg(t[D3DTSS_ALPHAARG0], st, true),
            ffArg(t[D3DTSS_ALPHAARG1], st, true), ffArg(t[D3DTSS_ALPHAARG2], st, true), st, true);
        ps += " { float3 c = " + c + "; float al = " + al + "; cur = saturate(float4(" + std::string(g_ffLit ? "pc[14].z > 0 ? ffKnee(c, pc[14].z) : c" : "c") + ", al)); }\n";
    }
    int fog = 0;
    if (rs[D3DRS_FOGENABLE]) {
        DWORD tm = rs[D3DRS_FOGTABLEMODE], vm = rs[D3DRS_FOGVERTEXMODE];
        fog = tm != D3DFOG_NONE ? (int)tm : (int)vm;
        bool range = tm == D3DFOG_NONE && rs[D3DRS_RANGEFOGENABLE];
        if (fog) {
            // Fog depth is the clip-space w (eye distance, positive for FFXI's right-handed camera too), as the
            // backends do; pc[6].w = 1 ([Lights] FogDepth = 2) uses projected z/w instead. Range fog: eye distance.
            if (range) ps += " float fd = length(P);\n";
            else if (tm == D3DFOG_NONE) ps += ffDxvk() ? " float fd = abs(P.z);\n" : " float fd = dot(float4(P, 1), pc[11]);\n";
            else ps += " float fd = pc[6].w > 0.5 ? dot(float4(P, 1), pc[10]) / dot(float4(P, 1), pc[11]) : dot(float4(P, 1), pc[11]);\n";
            if (fog == D3DFOG_LINEAR) ps += " float ff = (pc[6].y - fd) / max(pc[6].y - pc[6].x, 1e-6);\n";
            else if (fog == D3DFOG_EXP) ps += " float ff = exp(-pc[6].z * fd);\n";
            else ps += " float ff = exp(-(pc[6].z * fd) * (pc[6].z * fd));\n";
            ps += " cur.rgb = lerp(pc[5].rgb, cur.rgb, saturate(ff));\n";
        }
    }
    ps += " return cur;\n}\n";
}

// Cache file for a shader: <cache folder>ffpp\<FNV-1a 64 of the HLSL text>.<target>. Keyed by the source text,
// so any change to the generator makes new files instead of loading stale bytecode.
static std::string ffCacheName(const std::string& text, const char* ext) {
    unsigned long long h = 1469598103934665603ull;
    for (unsigned char ch : text) { h ^= ch; h *= 1099511628211ull; }
    char name[MAX_PATH];
    sprintf_s(name, "%sffpp\\%016llx.%s", g_dir, h, ext);
    return name;
}

// Bytecode for an HLSL text: from the cache file if there is one, else compiled with d3dcompiler_47 and saved.
// Empty on failure (the error and the source go to the log). Also used by nmap.inc.
static std::vector<BYTE> ffCompile(const std::string& text, const char* target) {
    std::string path = ffCacheName(text, target);
    std::vector<BYTE> code;
    if (FILE* f = _fsopen(path.c_str(), "rb", _SH_DENYNO)) {
        fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
        if (n > 0) { code.resize(n); if (fread(code.data(), 1, n, f) != (size_t)n) code.clear(); }
        fclose(f);
        if (!code.empty()) return code;
    }
    static Compile_t compile = (Compile_t)GetProcAddress(LoadLibraryA("d3dcompiler_47.dll"), "D3DCompile");
    if (!compile) { logf("per-pixel lighting: d3dcompiler_47.dll not found"); return code; }
    // ID3DBlob without d3dcompiler.h: vtable slot 3 is GetBufferPointer, slot 4 GetBufferSize.
    // Flag 1 << 15 is D3DCOMPILE_OPTIMIZATION_LEVEL3.
    IUnknown *blob = 0, *err = 0;
    typedef void*(STDMETHODCALLTYPE* Ptr_t)(IUnknown*);
    typedef SIZE_T(STDMETHODCALLTYPE* Size_t)(IUnknown*);
    HRESULT hr = compile(text.data(), text.size(), "ffpp", 0, 0, "main", target, 1u << 15, 0, &blob, &err);
    if (FAILED(hr) || !blob) {
        logf("per-pixel lighting: %s compile failed: %s", target, err ? (const char*)((Ptr_t)(*(void***)err)[3])(err) : "?");
        if (g_log) { fputs(text.c_str(), g_log); fflush(g_log); }
    } else {
        const BYTE* p = (const BYTE*)((Ptr_t)(*(void***)blob)[3])(blob);
        code.assign(p, p + ((Size_t)(*(void***)blob)[4])(blob));
        char dir[MAX_PATH]; sprintf_s(dir, "%sffpp", g_dir);
        CreateDirectoryA(dir, 0);
        if (FILE* f = _fsopen(path.c_str(), "wb", _SH_DENYNO)) { fwrite(code.data(), 1, code.size(), f); fclose(f); }
    }
    if (blob) blob->Release();
    if (err) err->Release();
    return code;
}

// Colours into shader constants: a D3DCOLORVALUE as is, a D3DCOLOR (ARGB bytes) as 0..1.
static float* ffColor(float* out, const D3DCOLORVALUE& c) { out[0] = c.r; out[1] = c.g; out[2] = c.b; out[3] = c.a; return out; }
static void ffColorDw(float* out, DWORD c) {
    out[0] = ((c >> 16) & 255) / 255.0f; out[1] = ((c >> 8) & 255) / 255.0f; out[2] = (c & 255) / 255.0f; out[3] = (c >> 24) / 255.0f;
}

// The device's live state, read back now and then (one lit draw in 256, see ffPrepare). State blocks (the
// game's and overlays' such as Windower's console) change state without passing through the hooks, so the
// tracked copies can go stale; every disagreement found is logged (first 40) and the device's value wins.
static int g_ffSyncLogged;
static void ffSyncNote(const char* what, unsigned long a, unsigned long b) {
    if (g_ffSyncLogged >= 40) return;
    g_ffSyncLogged++;
    logf("per-pixel lighting: tracked %s was %08lx, device has %08lx", what, a, b);
}
// Corrects the tracked render states, stage states (up to the first disabled stage of 0-3), material and
// world/view/projection from the device, and returns the lights it has on, in place of ffActiveLights (the device
// already holds the softened lights we sent).
static int ffSyncFromDevice(void* dev, D3DLIGHT9* lights) {
    IDirect3DDevice9* d = (IDirect3DDevice9*)dev;
    static const D3DRENDERSTATETYPE kRS[] = { D3DRS_LIGHTING, D3DRS_AMBIENT, D3DRS_COLORVERTEX, D3DRS_DIFFUSEMATERIALSOURCE,
        D3DRS_AMBIENTMATERIALSOURCE, D3DRS_EMISSIVEMATERIALSOURCE, D3DRS_SPECULARENABLE, D3DRS_NORMALIZENORMALS,
        D3DRS_FOGENABLE, D3DRS_FOGTABLEMODE, D3DRS_FOGVERTEXMODE, D3DRS_RANGEFOGENABLE, D3DRS_FOGSTART, D3DRS_FOGEND,
        D3DRS_FOGDENSITY, D3DRS_FOGCOLOR, D3DRS_TEXTUREFACTOR, D3DRS_VERTEXBLEND, D3DRS_SHADEMODE };
    static const char* kRSName[] = { "LIGHTING", "AMBIENT", "COLORVERTEX", "DIFFUSEMATERIALSOURCE", "AMBIENTMATERIALSOURCE",
        "EMISSIVEMATERIALSOURCE", "SPECULARENABLE", "NORMALIZENORMALS", "FOGENABLE", "FOGTABLEMODE", "FOGVERTEXMODE",
        "RANGEFOGENABLE", "FOGSTART", "FOGEND", "FOGDENSITY", "FOGCOLOR", "TEXTUREFACTOR", "VERTEXBLEND", "SHADEMODE" };
    for (int i = 0; i < (int)(sizeof(kRS) / sizeof(kRS[0])); i++) {
        DWORD v = 0;
        if (FAILED(d->GetRenderState(kRS[i], &v))) continue;
        if (v != g_ffRS[kRS[i]]) { char n[64]; sprintf_s(n, "render state %s", kRSName[i]); ffSyncNote(n, g_ffRS[kRS[i]], v); g_ffRS[kRS[i]] = v; }
    }
    static const D3DTEXTURESTAGESTATETYPE kTSS[] = { D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_ALPHAOP,
        D3DTSS_ALPHAARG1, D3DTSS_ALPHAARG2, D3DTSS_TEXCOORDINDEX, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTSS_COLORARG0,
        D3DTSS_ALPHAARG0, D3DTSS_RESULTARG };
    for (int st = 0; st < 4; st++) {
        for (D3DTEXTURESTAGESTATETYPE t : kTSS) {
            DWORD v = 0;
            if (FAILED(d->GetTextureStageState(st, t, &v))) continue;
            if (v != g_ffTSS[st][t]) { char n[64]; sprintf_s(n, "stage %d state %d", st, (int)t); ffSyncNote(n, g_ffTSS[st][t], v); g_ffTSS[st][t] = v; }
        }
        if (g_ffTSS[st][D3DTSS_COLOROP] == D3DTOP_DISABLE) break;
    }
    D3DMATERIAL9 m;
    if (SUCCEEDED(d->GetMaterial(&m)) && memcmp(&m, &g_material, sizeof(m))) {
        DWORD a, b; memcpy(&a, &g_material.Diffuse.r, 4); memcpy(&b, &m.Diffuse.r, 4);
        ffSyncNote("material (diffuse.r bits)", a, b);
        g_material = m;
    }
    D3DMATRIX x;
    for (int k = 0; k < 3; k++) {
        D3DTRANSFORMSTATETYPE t = k == 0 ? D3DTS_WORLD : k == 1 ? D3DTS_VIEW : D3DTS_PROJECTION;
        if (FAILED(d->GetTransform(t, &x))) continue;
        float cur[16];
        if (k == 0) memcpy(cur, g_xfWorld, sizeof(cur));
        else for (int i = 0; i < 16; i++) cur[i] = (float)(k == 1 ? g_view : g_proj)[i];
        if (memcmp(cur, &x._11, sizeof(cur)) == 0) continue;
        // view/projection are kept as doubles, so float rounding alone differs: only log a real change, but take
        // the device's value either way
        bool real = false;
        for (int i = 0; i < 16; i++) real |= fabsf(cur[i] - (&x._11)[i]) > 1e-4f * (1 + fabsf(cur[i]));
        if (real) { DWORD a, b; memcpy(&a, &cur[14], 4); memcpy(&b, &x._43, 4); ffSyncNote(k == 0 ? "world (_43 bits)" : k == 1 ? "view (_43 bits)" : "projection (_43 bits)", a, b); }
        if (k == 0) ffSetWorld(&x);
        else { double* dd = k == 1 ? g_view : g_proj; for (int i = 0; i < 16; i++) dd[i] = (&x._11)[i]; g_ffVPVer++; }
    }
    // Lights: every index the game or the add-on has used, as the device has them now.
    int n = 0;
    std::vector<DWORD> idx;
    for (auto& e : g_lights) idx.push_back(e.first);
    for (auto& e : g_lightEnabled) if (!g_lights.count(e.first)) idx.push_back(e.first);
    for (DWORD i = 0; i < 8; i++) idx.push_back(SHARE_BASE + i);
    int tracked = 0;  // what ffActiveLights would have counted (before its cap of 8)
    for (auto& e : g_lightEnabled) tracked += e.second ? 1 : 0;
    tracked += __popcnt(g_sharedMask);
    for (DWORD i : idx) {
        BOOL on = FALSE;
        if (FAILED(d->GetLightEnable(i, &on)) || !on || n >= 8) continue;
        if (SUCCEEDED(d->GetLight(i, &lights[n]))) n++;
    }
    if (n != tracked) ffSyncNote("number of lights on", (unsigned long)tracked, (unsigned long)n);
    return n;
}

// Lamp log (diagnosis, first 300 lines): the point/spot lights the per-pixel path receives, as a set per frame. When
// the set changes, the lamps that appeared or disappeared are logged with the camera's world position, view scale and
// the lamp's distance from the camera ("lamps:"), to see whether the game switches lamps by camera distance.
// A lamp quantised to 0.1 units (colour 10 bits per channel), so float noise doesn't make it look new each frame.
struct FfLamp { int x, y, z, r; DWORD col; bool operator<(const FfLamp& o) const { return memcmp(this, &o, sizeof(*this)) < 0; }
    bool operator==(const FfLamp& o) const { return memcmp(this, &o, sizeof(*this)) == 0; } };
static std::set<FfLamp> g_ffLampsNow, g_ffLampsPrev;
static int g_ffLampLines;
// Adds this draw's lamps to the frame's set (ffLampPresent compares the sets).
static void ffLampSee(const D3DLIGHT9* lights, int nl) {
    if (g_ffLampLines >= 300) return;
    for (int l = 0; l < nl; l++) {
        const D3DLIGHT9& L = lights[l];
        if (L.Type == D3DLIGHT_DIRECTIONAL) continue;
        DWORD col = ((DWORD)(L.Diffuse.r * 255) & 0x3ff) << 20 | ((DWORD)(L.Diffuse.g * 255) & 0x3ff) << 10 | ((DWORD)(L.Diffuse.b * 255) & 0x3ff);
        FfLamp k = { (int)floor(L.Position.x * 10), (int)floor(L.Position.y * 10), (int)floor(L.Position.z * 10), (int)floor(L.Range * 10), col };
        g_ffLampsNow.insert(k);
    }
}

// Frame log (diagnosis, first 400 log lines, "per-pixel frame:"): per frame, the distinct sun/fill lights, fog settings
// and ambient colours of lit draws, and why lit draws fell back to fixed function. When any set changes from the last
// frame the change is logged with the camera position and how many lit draws went per pixel / fixed function.
// The sets are keyed by a hash of the line; the first character is the kind: S sun, F fog, A ambient,
// X fallback reason, K shader key. Sun lines are collected but left out of the change test and the log.
static std::map<unsigned long long, std::string> g_fdNow, g_fdPrev;
static unsigned g_fdPP, g_fdFF, g_fdLines;
// Adds one "<kind> <text>" line to this frame's set (once per distinct line). The buffer has room for the
// longest shader key (ffKey stops near 512) plus its "shader " prefix; vsprintf_s would kill the game on overflow.
static void fdAdd(char kind, const char* fmt, ...) {
    char b[640]; va_list a; va_start(a, fmt); int n = vsprintf_s(b + 2, sizeof(b) - 2, fmt, a); va_end(a);
    b[0] = kind; b[1] = ' ';
    unsigned long long h = 1469598103934665603ull;
    for (int i = 0; i < n + 2; i++) { h ^= (unsigned char)b[i]; h *= 1099511628211ull; }
    if (!g_fdNow.count(h)) g_fdNow[h] = b;
}
static DWORD g_fdLastSig[3]; static bool g_fdHaveSig;
// Per lit draw: its sun lights, fog and ambient into the frame set.
static void fdSeeDraw(const D3DLIGHT9* lights, int nl) {
    if (g_fdLines >= 400) return;
    // cheap: only format when this draw's sun/fog/ambient differ from the previous lit draw's
    DWORD sig[3] = { 0, 0, 0 };
    for (int l = 0; l < nl; l++) if (lights[l].Type == D3DLIGHT_DIRECTIONAL) {
        const float* f = &lights[l].Diffuse.r;
        for (int k = 0; k < 4; k++) sig[0] = sig[0] * 31 + (DWORD)(f[k] * 1000);
        sig[0] = sig[0] * 31 + (DWORD)(lights[l].Direction.x * 1000) + (DWORD)(lights[l].Direction.y * 7000) + (DWORD)(lights[l].Direction.z * 13000);
        const float* am = &lights[l].Ambient.r;
        for (int k = 0; k < 3; k++) sig[0] = sig[0] * 31 + (DWORD)(am[k] * 1000);
    }
    sig[1] = g_ffRS[D3DRS_FOGENABLE] * 7 + g_ffRS[D3DRS_FOGTABLEMODE] * 131 + g_ffRS[D3DRS_FOGVERTEXMODE] * 1031 + g_ffRS[D3DRS_FOGSTART] * 3 + g_ffRS[D3DRS_FOGEND] * 5 + g_ffRS[D3DRS_FOGCOLOR] * 11 + g_ffRS[D3DRS_RANGEFOGENABLE];
    sig[2] = g_ffRS[D3DRS_AMBIENT];
    if (g_fdHaveSig && !memcmp(sig, g_fdLastSig, sizeof(sig))) return;
    memcpy(g_fdLastSig, sig, sizeof(sig)); g_fdHaveSig = true;
    for (int l = 0; l < nl; l++) if (lights[l].Type == D3DLIGHT_DIRECTIONAL) {
        const D3DLIGHT9& L = lights[l];
        fdAdd('S', "directional light dir %.2f %.2f %.2f diffuse %.2f %.2f %.2f ambient %.2f %.2f %.2f", L.Direction.x, L.Direction.y, L.Direction.z,
            L.Diffuse.r, L.Diffuse.g, L.Diffuse.b, L.Ambient.r, L.Ambient.g, L.Ambient.b);
    }
    fdAdd('F', "fog enable %lu table %lu vertex %lu range %lu start %g end %g colour %08lx", g_ffRS[D3DRS_FOGENABLE], g_ffRS[D3DRS_FOGTABLEMODE],
        g_ffRS[D3DRS_FOGVERTEXMODE], g_ffRS[D3DRS_RANGEFOGENABLE], *(const float*)&g_ffRS[D3DRS_FOGSTART], *(const float*)&g_ffRS[D3DRS_FOGEND], g_ffRS[D3DRS_FOGCOLOR]);
    fdAdd('A', "ambient %08lx", g_ffRS[D3DRS_AMBIENT]);
}
// A lit draw left to fixed function, and why.
static void fdFallback(const char* why) { if (g_fdLines < 400) { g_fdFF++; fdAdd('X', "fixed-function fallback: %s", why ? why : "?"); } }
// At Present: logs what changed since the last frame, then starts a new frame set.
static void fdPresent() {
    if (g_fdLines >= 400) return;
    g_fdHaveSig = false;  // the first lit draw of each frame always records its state
    bool changed = false;
    for (auto& e : g_fdNow) if (e.second[0] != 'S' && !g_fdPrev.count(e.first)) { changed = true; break; }
    if (!changed) for (auto& e : g_fdPrev) if (e.second[0] != 'S' && !g_fdNow.count(e.first)) { changed = true; break; }
    if (changed && !(g_fdNow.empty() && g_fdPrev.empty())) {
        const double* v = g_view;  // camera world position, as in ffLampPresent
        double s2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2], cam[3];
        for (int k = 0; k < 3; k++) cam[k] = -(v[12] * v[k * 4 + 0] + v[13] * v[k * 4 + 1] + v[14] * v[k * 4 + 2]) / (s2 > 0 ? s2 : 1);
        logf("per-pixel frame: change, camera %.2f %.2f %.2f, %u lit draws per pixel, %u fixed function", cam[0], cam[1], cam[2], g_fdPP, g_fdFF);
        g_fdLines++;
        for (auto& e : g_fdNow) if (e.second[0] != 'S' && !g_fdPrev.count(e.first) && g_fdLines < 400) { logf("per-pixel frame:   new  %s", e.second.c_str()); g_fdLines++; }
        for (auto& e : g_fdPrev) if (e.second[0] != 'S' && !g_fdNow.count(e.first) && g_fdLines < 400) { logf("per-pixel frame:   gone %s", e.second.c_str()); g_fdLines++; }
    }
    g_fdPrev.swap(g_fdNow); g_fdNow.clear(); g_fdPP = g_fdFF = 0;
}
static void ffLampHoldPresent();  // below
// Once a frame, from the Present hook: lamp hold housekeeping, the frame log, then the lamp log.
static void ffLampPresent() {
    ffLampHoldPresent();
    fdPresent();
    static unsigned frame; frame++;  // (perf.inc's frame counter is declared after this file)
    if (g_ffLampLines >= 300) return;
    if (g_ffLampsNow != g_ffLampsPrev && !(g_ffLampsNow.empty() && g_ffLampsPrev.empty())) {
        // camera world position from the view matrix (rotation with a uniform scale s: pos = -t R^T / s^2)
        const double* v = g_view;
        double s2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2], cam[3];
        for (int k = 0; k < 3; k++) cam[k] = -(v[12] * v[k * 4 + 0] + v[13] * v[k * 4 + 1] + v[14] * v[k * 4 + 2]) / (s2 > 0 ? s2 : 1);
        logf("lamps: frame %u, %u lamps (was %u), camera %.2f %.2f %.2f, view scale %.4f", frame, (unsigned)g_ffLampsNow.size(),
            (unsigned)g_ffLampsPrev.size(), cam[0], cam[1], cam[2], sqrt(s2));
        g_ffLampLines++;
        auto dump = [&](const std::set<FfLamp>& a, const std::set<FfLamp>& b, const char* what) {
            for (auto& k : a) if (!b.count(k) && g_ffLampLines < 300) {
                double dx = k.x / 10.0 - cam[0], dy = k.y / 10.0 - cam[1], dz = k.z / 10.0 - cam[2];
                logf("lamps:   %s lamp at %.1f %.1f %.1f range %.1f colour %lu/%lu/%lu, %.1f from the camera", what, k.x / 10.0, k.y / 10.0, k.z / 10.0,
                    k.r / 10.0, (k.col >> 20) & 0x3ff, (k.col >> 10) & 0x3ff, k.col & 0x3ff, sqrt(dx * dx + dy * dy + dz * dz));
                g_ffLampLines++;
            }
        };
        dump(g_ffLampsNow, g_ffLampsPrev, "appeared:");
        dump(g_ffLampsPrev, g_ffLampsNow, "gone:");
    }
    g_ffLampsPrev.swap(g_ffLampsNow); g_ffLampsNow.clear();
}

// [Lights] Hold / HoldFade (live, milliseconds; Hold 0 = off): FFXI hands each mesh a few lamps, re-picked as the
// camera moves, so a lamp drops out of a mesh's lights for a few frames and comes back. Lit per vertex that hardly
// shows; lit per pixel the lamp's whole pool of light snaps off and on. Each mesh (texture + world placement)
// remembers the lamps the game gave it: a lamp the game stops giving keeps lighting that mesh for Hold ms, then
// fades out over HoldFade ms. Only lamps the game itself gave that mesh are kept (not shared to other meshes).
static volatile LONG g_ffHoldMs = 1500, g_ffHoldFadeMs = 500;
static DWORD g_ffNowMs;  // GetTickCount once per frame (ffLampHoldPresent), so draws don't each ask
struct FfHeld { D3DLIGHT9 L; DWORD seen; };           // a lamp and when the game last gave it
struct FfMeshLamps { std::vector<FfHeld> lamps; DWORD used; };  // used = last drawn, for pruning
static std::unordered_map<unsigned long long, FfMeshLamps> g_ffHeld;
static unsigned g_ffHeldAdded;

// The same lamp from one frame to the next: type, position and range within 0.05 (colour may change).
static bool ffSameLamp(const D3DLIGHT9& a, const D3DLIGHT9& b) {
    return a.Type == b.Type && fabsf(a.Position.x - b.Position.x) < 0.05f && fabsf(a.Position.y - b.Position.y) < 0.05f &&
           fabsf(a.Position.z - b.Position.z) < 0.05f && fabsf(a.Range - b.Range) < 0.05f;
}

// Adds this mesh's remembered lamps to lights (up to 8 in all) and returns the new count.
static int ffLampHold(D3DLIGHT9* lights, int nl) {
    DWORD hold = (DWORD)g_ffHoldMs, fade = (DWORD)g_ffHoldFadeMs;
    if (!hold) return nl;
    // Mesh identity: stage-0 texture plus world translation and _11 at 1/64 unit, which tells apart the many
    // copies of one model placed around a zone.
    unsigned long long key = (unsigned long long)(uintptr_t)g_curBase * 0x9E3779B97F4A7C15ull;
    for (int k = 0; k < 4; k++) { int q = (int)floorf((k < 3 ? g_xfWorld[12 + k] : g_xfWorld[0]) * 64.0f); key = (key ^ (unsigned)q) * 1099511628211ull; }
    FfMeshLamps& m = g_ffHeld[key];
    m.used = g_ffNowMs;
    // refresh the lamps the game gave this draw
    for (int l = 0; l < nl; l++) {
        if (lights[l].Type == D3DLIGHT_DIRECTIONAL) continue;
        bool found = false;
        for (auto& h : m.lamps) if (ffSameLamp(h.L, lights[l])) { h.L = lights[l]; h.seen = g_ffNowMs; found = true; break; }
        if (!found && m.lamps.size() < 8) m.lamps.push_back({ lights[l], g_ffNowMs });
    }
    // add back the remembered ones the game left out this time
    for (size_t i = 0; i < m.lamps.size();) {
        FfHeld& h = m.lamps[i];
        DWORD age = g_ffNowMs - h.seen;
        if (age > hold + fade) { m.lamps.erase(m.lamps.begin() + i); continue; }
        bool given = false;
        for (int l = 0; l < nl; l++) if (ffSameLamp(h.L, lights[l])) { given = true; break; }
        if (!given && nl < 8) {
            D3DLIGHT9 L = h.L;
            // full strength for Hold ms, then a linear fade over HoldFade ms (diffuse, ambient and specular)
            float w = age <= hold ? 1.0f : 1.0f - (float)(age - hold) / (float)(fade ? fade : 1);
            L.Diffuse.r *= w; L.Diffuse.g *= w; L.Diffuse.b *= w; L.Ambient.r *= w; L.Ambient.g *= w; L.Ambient.b *= w;
            L.Specular.r *= w; L.Specular.g *= w; L.Specular.b *= w;
            lights[nl++] = L;
            g_ffHeldAdded++;
        }
        i++;
    }
    return nl;
}

// Per frame: the clock for the lamp hold, pruning, and a 30 s log line.
static void ffLampHoldPresent() {
    g_ffNowMs = GetTickCount();
    static DWORD lastPrune, lastLog;
    if (g_ffNowMs - lastPrune > 5000) {  // forget meshes not drawn for 10 s
        lastPrune = g_ffNowMs;
        for (auto it = g_ffHeld.begin(); it != g_ffHeld.end();) { if (g_ffNowMs - it->second.used > 10000) it = g_ffHeld.erase(it); else ++it; }
    }
    if (g_ffNowMs - lastLog > 30000 && g_ffHoldMs) {
        lastLog = g_ffNowMs;
        logf("per-pixel lamps held: %u lamp uses added back in 30 s (game left them out), %u meshes remembered", g_ffHeldAdded, (unsigned)g_ffHeld.size());
        g_ffHeldAdded = 0;
    }
}

// Table fog depth: projected z/w (true) or clip w. [Lights] FogDepth 0 follows the backend; on DXVK that is z/w exactly
// when its UpdateFog / ComputeWNearFar says the projection isn't perspective (FFXI's is such a case).
static bool ffFogUsesZ() {
    if (g_ffFogDepth || !ffDxvk()) return g_ffFogDepth == 2;
    double m22 = g_proj[10], m23 = g_proj[11], m32 = g_proj[14], m33 = g_proj[15];
    if (m22 == 0.0 || m22 == m23) return true;
    return m33 - m32 / m22 * m23 == 1.0 && (m33 - m32) / (m22 - m23) * m23 + m33 == 1.0;
}

// Called by perPixelDraw for a draw with no game shader (lit, shadow lift, or unlit with a ground normal map):
// finds (or makes) the pair for this state and uploads its constants. Returns false to leave the draw to the
// fixed-function pipeline. Runs every such draw, so the order is: cheap rejects, lights, then the memo.
static bool ffPrepare(void* dev, void** vsOut, void** psOut, bool lit, bool lift) {
    D3DLIGHT9 lights[8];
    g_ffLit = lit; g_ffLift = lift; g_ffLastMiss = "";
    // Cheap rejects first: the UI sends thousands of lit pretransformed draws a frame (chat text above all).
    if (!g_ffIn.ok) { ffMiss("pretransformed or no position"); g_ffDrawsFF++; return false; }
    if (lit && !g_ffIn.normal) { ffMiss("no normals"); g_ffDrawsFF++; return false; }
    // The state-block hook keeps the tracked state right; one draw in 256 still checks it against the device.
    static unsigned syncTick;
    int nl = (++syncTick & 255) == 1 ? ffSyncFromDevice(dev, lights) : ffActiveLights(lights);
    if (!lit) nl = 0;
    if (nl) nl = ffLampHold(lights, nl);
    if (lit) fdSeeDraw(lights, nl);
    ffLampSee(lights, nl);
    // Per-vertex sun / lamp cap need a spare interpolator each, hence the texcoord limits.
    g_ffSunVert = false;
    if (lit && !g_ffSunPP && g_ffIn.ntex <= 5)
        for (int l = 0; l < nl; l++) g_ffSunVert |= lights[l].Type == D3DLIGHT_DIRECTIONAL;
    g_ffLampVert = false;
    if (lit && g_ffLampLimit > 0 && g_ffIn.ntex <= (g_ffSunVert ? 4 : 5))
        for (int l = 0; l < nl; l++) g_ffLampVert |= lights[l].Type != D3DLIGHT_DIRECTIONAL;
    g_ffNm = g_ffRel = false; g_nmWant = 0;
    // Ground normal map: a plain 2D stage-0 texture with a map file, its own texcoords, and no shadow lift.
    // A normal-mapped pair lights the sun per pixel, since the map's tilt has to reach it.
    if (lit) for (int l = 0; l < nl; l++) if (lights[l].Type == D3DLIGHT_DIRECTIONAL) {  // the sun, remembered for unlit draws
        g_nmSun[0] = lights[l].Direction.x; g_nmSun[1] = lights[l].Direction.y; g_nmSun[2] = lights[l].Direction.z; break;
    }
    if (g_nmStrength > 0 && (!lit || g_ffIn.normal) && !lift && g_ffTex[0] && g_ffTexType[0] == D3DRTYPE_TEXTURE &&
        !(g_ffTSS[0][D3DTSS_TEXCOORDINDEX] & 0xFFFF0000) && (int)(g_ffTSS[0][D3DTSS_TEXCOORDINDEX] & 0xFFFF) < g_ffIn.ntex) {
        bool free7 = false;  // sampler 7 is ours only if the game's stages stop before it
        for (int st = 0; st < 7; st++) if (g_ffTSS[st][D3DTSS_COLOROP] == D3DTOP_DISABLE) { free7 = true; break; }
        if (free7) { IDirect3DTexture9* t = nmFor(dev); if (t) { g_ffNm = true; g_ffSunVert = false; } g_nmWant = t; }
    }
    // [Bump] Extend: the same conditions, solid surfaces only; relFor knows which textures are zone geometry
    if (!g_ffNm && g_relief && (g_relExtend > 0 || relOwnAny()) && lit && !lift && !g_blendOn && g_zwrite && g_projPersp && g_ffTex[0] && g_ffTexType[0] == D3DRTYPE_TEXTURE &&
        !(g_ffTSS[0][D3DTSS_TEXCOORDINDEX] & 0xFFFF0000) && (int)(g_ffTSS[0][D3DTSS_TEXCOORDINDEX] & 0xFFFF) < g_ffIn.ntex) {
        bool free7 = false;
        for (int st = 0; st < 7; st++) if (g_ffTSS[st][D3DTSS_COLOROP] == D3DTOP_DISABLE) { free7 = true; break; }
        if (free7 && (g_nmWant = relFor(g_curBase, 1)) != 0) { g_ffRel = true; g_relExtDraws++; }
    }
    // Everything ffKey reads, as a binary snapshot: a run of draws with the same state (FFXI's shadow pieces come
    // in runs of hundreds) reuses the previous lookup instead of formatting and searching the text key per draw.
    struct FFMemo {
        DWORD rs[13]; DWORD tss[8][33]; DWORD texType[8]; BYTE tex[8]; FFInputs in;
        int nl; int types[8]; BYTE lit, lift, sunVert, lampVert, nm;
    };
    static const D3DRENDERSTATETYPE memoRS[13] = { D3DRS_SPECULARENABLE, D3DRS_VERTEXBLEND, D3DRS_INDEXEDVERTEXBLENDENABLE, D3DRS_SHADEMODE,
        D3DRS_COLORVERTEX, D3DRS_DIFFUSEMATERIALSOURCE, D3DRS_AMBIENTMATERIALSOURCE, D3DRS_EMISSIVEMATERIALSOURCE, D3DRS_NORMALIZENORMALS,
        D3DRS_FOGENABLE, D3DRS_FOGTABLEMODE, D3DRS_FOGVERTEXMODE, D3DRS_RANGEFOGENABLE };
    static FFMemo last;
    static bool lastValid, lastOk;
    static FFPair* lastPair;
    static std::string lastKey;  // for the FFXICHAIN_FFDUMP log
    static const char* lastMissWhy = "";  // why the memoised state falls back (frame log)
    FFMemo cur;
    memset(&cur, 0, sizeof(cur));  // padding and unused light slots must compare equal
    for (int i = 0; i < 13; i++) cur.rs[i] = g_ffRS[memoRS[i]];
    memcpy(cur.tss, g_ffTSS, sizeof(cur.tss));
    for (int i = 0; i < 8; i++) { cur.tex[i] = g_ffTex[i] ? 1 : 0; cur.texType[i] = g_ffTexType[i]; }
    cur.in = g_ffIn; cur.nl = nl;
    for (int i = 0; i < nl && i < 8; i++) cur.types[i] = (int)lights[i].Type;
    cur.lit = lit; cur.lift = lift; cur.sunVert = g_ffSunVert; cur.lampVert = g_ffLampVert; cur.nm = (BYTE)((g_ffNm ? 1 : 0) | (g_ffRel ? 2 : 0));
    FFPair* pair = 0;
    // Same state as the last draw: reuse its answer. Pair pointers stay valid since g_ffPairs (a std::map)
    // only ever grows.
    if (lastValid && memcmp(&cur, &last, sizeof(cur)) == 0) {
        if (!lastOk) { g_nmWant = 0; g_ffLastMiss = lastMissWhy; g_ffDrawsFF++; if (lit) fdFallback(lastMissWhy); return false; }
        pair = lastPair;
    } else {
    std::string key;
    bool keyOk = ffKey(lights, nl, key);
    last = cur; lastValid = true; lastOk = keyOk; lastKey = key; lastMissWhy = keyOk ? "" : g_ffLastMiss;
    if (!keyOk) { g_nmWant = 0; g_ffDrawsFF++; if (lit) fdFallback(lastMissWhy); return false; }
    auto it = g_ffPairs.find(key);
    if (it == g_ffPairs.end()) {  // new state: generate, compile (or load from the cache folder), keep even a failure
        std::string vsText, psText;
        ffSource(lights, nl, vsText, psText);
        FFPair p = {}; memcpy(p.xf, g_ffXf, sizeof(p.xf));
        std::vector<BYTE> vc = ffCompile(vsText, "vs_3_0"), pc = ffCompile(psText, "ps_3_0");
        if (!vc.empty() && !pc.empty()) {
            if (FAILED(o_CreateVS(dev, (const DWORD*)vc.data(), &p.vs)) || FAILED(o_CreatePS(dev, (const DWORD*)pc.data(), &p.ps))) {
                if (p.vs) ((IUnknown*)p.vs)->Release();
                p.vs = p.ps = 0;
            }
        }
        it = g_ffPairs.emplace(key, p).first;
        logf("per-pixel lighting: pair %u %s for %s", (unsigned)g_ffPairs.size(), p.vs ? "made" : "FAILED", key.c_str());
        if (g_ffPairs.size() <= 40) {  // the state behind the first 40 pairs, for checking against the game's look
            const D3DMATERIAL9& m = g_material;
            logf("  fog %lu table %lu vertex %lu start %g end %g density %g | proj _33 %g _34 %g _43 %g _44 %g | ambient %08lx tfactor %08lx",
                g_ffRS[D3DRS_FOGENABLE], g_ffRS[D3DRS_FOGTABLEMODE], g_ffRS[D3DRS_FOGVERTEXMODE], rsFloat(D3DRS_FOGSTART),
                rsFloat(D3DRS_FOGEND), rsFloat(D3DRS_FOGDENSITY), g_proj[10], g_proj[11], g_proj[14], g_proj[15],
                g_ffRS[D3DRS_AMBIENT], g_ffRS[D3DRS_TEXTUREFACTOR]);
            logf("  material diffuse %.2f %.2f %.2f %.2f ambient %.2f %.2f %.2f emissive %.2f %.2f %.2f", m.Diffuse.r, m.Diffuse.g,
                m.Diffuse.b, m.Diffuse.a, m.Ambient.r, m.Ambient.g, m.Ambient.b, m.Emissive.r, m.Emissive.g, m.Emissive.b);
            for (int l = 0; l < nl; l++)
                logf("  light %d type %d diffuse %.2f %.2f %.2f ambient %.2f %.2f %.2f range %g att %g %g %g dir %.2f %.2f %.2f", l,
                    (int)lights[l].Type, lights[l].Diffuse.r, lights[l].Diffuse.g, lights[l].Diffuse.b, lights[l].Ambient.r,
                    lights[l].Ambient.g, lights[l].Ambient.b, lights[l].Range, lights[l].Attenuation0, lights[l].Attenuation1,
                    lights[l].Attenuation2, lights[l].Direction.x, lights[l].Direction.y, lights[l].Direction.z);
        }
    }
    pair = lastPair = &it->second;
    }
    if (!pair->vs) { g_nmWant = 0; g_ffDrawsFF++; if (lit) fdFallback("shader failed"); return false; }
    // VS constants (layout in ffSource). Uploaded every draw: world and lights change from draw to draw.
    ffUpdateMatrices();
    float vc[63][4] = {};
    memcpy(vc[0], g_ffWorldT, sizeof(g_ffWorldT));
    memcpy(vc[4], g_ffViewProjT, sizeof(g_ffViewProjT));
    memcpy(vc[8], g_ffNormalM, sizeof(g_ffNormalM));
    memcpy(vc[11], g_ffNormalW, sizeof(g_ffNormalW));
    // [Shadows] Lift is in world units; times the view scale gives camera units
    vc[14][0] = lift ? g_shadowLift * (float)sqrt(g_view[0] * g_view[0] + g_view[1] * g_view[1] + g_view[2] * g_view[2]) : 0.0f;
    int nvc = 15;
    if (g_ffSunVert) {  // c15 + 2k: sun direction into camera space, normalised (the view's scale taken out); diffuse
        for (int l = 0; l < nl; l++) {
            if (lights[l].Type != D3DLIGHT_DIRECTIONAL) continue;
            const double* v = g_view;
            double dx = lights[l].Direction.x, dy = lights[l].Direction.y, dz = lights[l].Direction.z, d[3];
            for (int k = 0; k < 3; k++) d[k] = dx * v[k] + dy * v[4 + k] + dz * v[8 + k];
            double dl = sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (dl < 1e-12) dl = 1;
            for (int k = 0; k < 3; k++) vc[nvc][k] = (float)(d[k] / dl);
            ffColor(vc[nvc + 1], lights[l].Diffuse);
            nvc += 2;
        }
    }
    if (g_ffLampVert) {  // c31 + 3k: lamp position in camera space + range, attenuation + 1/view scale, diffuse
        nvc = 31;
        double vscale = ffDxvk() ? 1.0 : 1.0 / sqrt(g_view[0] * g_view[0] + g_view[1] * g_view[1] + g_view[2] * g_view[2]);
        for (int l = 0; l < nl; l++) {
            if (lights[l].Type == D3DLIGHT_DIRECTIONAL) continue;
            const D3DLIGHT9& L = lights[l];
            const double* v = g_view;
            for (int k = 0; k < 3; k++)
                vc[nvc][k] = (float)(L.Position.x * v[k] + L.Position.y * v[4 + k] + L.Position.z * v[8 + k] + v[12 + k]);
            vc[nvc][3] = L.Range;
            vc[nvc + 1][0] = L.Attenuation0; vc[nvc + 1][1] = L.Attenuation1; vc[nvc + 1][2] = L.Attenuation2; vc[nvc + 1][3] = (float)vscale;
            ffColor(vc[nvc + 2], L.Diffuse);
            nvc += 3;
        }
    }
    {   // texture matrices of transformed stages: columns 0 and 1 (out = (u, v, 1, 0) * M)
        bool anyXf = false;
        for (int t = 0; t < 8; t++) if (pair->xf[t]) {
            int st = pair->xf[t] - 1; D3DMATRIX m;
            if (FAILED(((IDirect3DDevice9*)dev)->GetTransform((D3DTRANSFORMSTATETYPE)(D3DTS_TEXTURE0 + st), &m))) { memset(&m, 0, sizeof(m)); m._11 = m._22 = m._33 = m._44 = 1; }
            for (int c = 0; c < 2; c++) for (int r = 0; r < 4; r++) vc[55 + 4 * st + c][r] = m.m[r][c];
            anyXf = true;
        }
        if (anyXf) nvc = 63;
    }
    o_SetVSConstF(dev, 0, &vc[0][0], nvc);
    g_ffClobbered = true;  // perPixelDraw puts the game's c0-c18 back before its next shader draw
    // PS constants (layout in ffSource).
    float pc[16 + 6 * 8][4] = {};
    ffColorDw(pc[0], g_ffRS[D3DRS_AMBIENT]);
    ffColor(pc[1], g_material.Diffuse); ffColor(pc[2], g_material.Ambient);
    ffColor(pc[3], g_material.Specular); ffColor(pc[4], g_material.Emissive);
    ffColorDw(pc[5], g_ffRS[D3DRS_FOGCOLOR]);
    pc[6][0] = rsFloat(D3DRS_FOGSTART); pc[6][1] = rsFloat(D3DRS_FOGEND); pc[6][2] = rsFloat(D3DRS_FOGDENSITY);
    memcpy(pc[7], g_ffCam, 16); memcpy(pc[8], g_ffFwd, 16);
    memcpy(pc[10], g_ffViewProjT[2], 16); memcpy(pc[11], g_ffViewProjT[3], 16);  // projection z and w columns
    // Lamp distance in world units: the backends' falloff and range ignore a scale in the view matrix.
    pc[12][0] = ffDxvk() ? 1.0f : (float)(1.0 / sqrt(g_view[0] * g_view[0] + g_view[1] * g_view[1] + g_view[2] * g_view[2]));
    pc[12][1] = g_ffRangeFade; pc[12][2] = g_ffMinDist;
    pc[13][0] = g_ffLampLimit; pc[13][1] = 0.02f;
    pc[14][0] = g_nmStrength; pc[14][1] = 0.7f; pc[14][2] = g_ffKnee;  // relief shading range: 0.3x .. 1.7x
    if (g_ffRel) {  // c14.x, c14.y, c15: strength, shade, sky light (above, leaning to the sun's side) in camera space
        pc[14][0] = g_bumpStrength * (g_relOwnDraw ? 1.0f : g_relExtend); pc[14][1] = g_relShade;
        double sx = -g_nmSun[0], sz = -g_nmSun[2], sl = sqrt(sx * sx + sz * sz);
        if (sl < 0.05) { sx = 1; sz = 0; sl = 1; }
        const double* v = g_view; double w[3] = { 0.707 * sx / sl, -0.707, 0.707 * sz / sl }, d[3], dl = 0;
        for (int k = 0; k < 3; k++) { d[k] = w[0] * v[k] + w[1] * v[4 + k] + w[2] * v[8 + k]; dl += d[k] * d[k]; }
        for (int k = 0; k < 3; k++) pc[15][k] = (float)(d[k] / sqrt(dl > 1e-24 ? dl : 1));
    }
    // pc[15] feeds only the dormant Ls/Lh/Lb in the generated PS (see ffSource).
    if (g_ffNm && (g_nmSun[0] || g_nmSun[1] || g_nmSun[2])) {  // pc[15]: toward the (last seen) sun, camera space
        const double* v = g_view; double dx = -g_nmSun[0], dy = -g_nmSun[1], dz = -g_nmSun[2], d[3];
        for (int k = 0; k < 3; k++) d[k] = dx * v[k] + dy * v[4 + k] + dz * v[8 + k];
        double dl = sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (dl > 1e-12) for (int k = 0; k < 3; k++) pc[15][k] = (float)(d[k] / dl);
    }
    // pc[6].w: table fog depth from projected z/w (1) or clip w (0). FogDepth 0 follows the backend: on DXVK that
    // is z/w exactly when its ComputeWNearFar test says the projection isn't perspective (FFXI's is such a case).
    pc[6][3] = ffFogUsesZ() ? 1.0f : 0.0f;
    ffColorDw(pc[9], g_ffRS[D3DRS_TEXTUREFACTOR]);
    for (int l = 0; l < nl; l++) {  // c16 + 6l, six registers per light
        const D3DLIGHT9& L = lights[l];
        float* c = pc[16 + 6 * l];
        ffColor(c, L.Diffuse); ffColor(c + 4, L.Ambient);
        const double* v = g_view;  // light position and direction into camera space
        double px = L.Position.x, py = L.Position.y, pz = L.Position.z, dx = L.Direction.x, dy = L.Direction.y, dz = L.Direction.z;
        for (int k = 0; k < 3; k++) {
            c[8 + k] = (float)(px * v[k] + py * v[4 + k] + pz * v[8 + k] + v[12 + k]);
            c[12 + k] = (float)(dx * v[k] + dy * v[4 + k] + dz * v[8 + k]);
        }
        c[11] = L.Range;
        float dl = sqrtf(c[12] * c[12] + c[13] * c[13] + c[14] * c[14]);
        if (dl < 1e-12f) dl = 1;
        c[12] /= dl; c[13] /= dl; c[14] /= dl;
        c[16] = L.Attenuation0; c[17] = L.Attenuation1; c[18] = L.Attenuation2; c[19] = L.Falloff;
        c[20] = cosf(L.Theta * 0.5f); c[21] = cosf(L.Phi * 0.5f);
    }
    o_SetPSConstF(dev, 0, &pc[0][0], 16 + 6 * (nl ? nl : 1));  // registers past the lights used are never read
    // FFXICHAIN_FFDUMP=1: the first draws' shader source and constants, for checking by hand. The variable is
    // looked up once (nothing in the process sets it later), not on every per-pixel draw.
    static int dumped;
    static const bool ffdumpOn = GetEnvironmentVariableA("FFXICHAIN_FFDUMP", 0, 0) != 0;
    if (dumped < 2 && ffdumpOn) {
        dumped++;
        std::string vsText, psText;
        ffSource(lights, nl, vsText, psText);
        logf("ffdump key %s", lastKey.c_str());
        if (g_log) { fputs(vsText.c_str(), g_log); fputs(psText.c_str(), g_log); fflush(g_log); }
        for (int r = 0; r < nvc; r++) logf("ffdump vc%d %g %g %g %g", r, vc[r][0], vc[r][1], vc[r][2], vc[r][3]);
        for (int r = 0; r < 16 + 6 * nl; r++) logf("ffdump pc%d %g %g %g %g", r, pc[r][0], pc[r][1], pc[r][2], pc[r][3]);
    }
    *vsOut = pair->vs; *psOut = pair->ps;  // perPixelDraw binds them
    g_ffDrawsPP++;
    if (lit) { g_fdPP++; if (g_fdLines < 400) fdAdd('K', "shader %s", lastKey.c_str()); }
    return true;
}

// Every 30 s: how many lit fixed-function draws ran per pixel, and why the others did not (reason counts are
// sampled one in 16, hence the x16 and the ~). Called each draw; the clock check is all it costs in between.
static void ffStats() {
    DWORD now = GetTickCount();
    if (!g_ffLogTime) g_ffLogTime = now;
    if (now - g_ffLogTime < 30000) return;
    g_ffLogTime = now;
    if (!g_ffDrawsPP && !g_ffDrawsFF) return;
    char line[600];
    int n = sprintf_s(line, "per-pixel lighting: %u lit draws per pixel, %u fixed-function (%u pairs)", g_ffDrawsPP, g_ffDrawsFF,
        (unsigned)g_ffPairs.size());
    for (auto& m : g_ffMisses) if (n < 500) n += sprintf_s(line + n, sizeof(line) - n, "; %s ~%u", m.first.c_str(), m.second * 16);
    logf("%s", line);
    nmStats();
    g_ffDrawsPP = g_ffDrawsFF = 0;
    g_ffMisses.clear();
}
