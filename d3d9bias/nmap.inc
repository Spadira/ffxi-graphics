// Ground normal maps ([Bump] Ground, live; 0 = off, 1 = as generated, more = stronger): a lit fixed-function
// draw whose stage-0 texture has a normal map in %LOCALAPPDATA%\FFXIChain\normalmaps\<texture id>.nmap is lit
// per pixel (ffpp.inc) through that normal map: the shader builds the surface's tangent frame from screen-space
// derivatives of position and texture coordinates (no tangents in FFXI's vertices) and tilts the normal by the
// map before the game's sun and lamps are applied. The map is bound to sampler 7 for those draws only.
// .nmap file: "NMAP", uint32 width, uint32 height, then width*height RGBA bytes, rows top-down, x right (+u) in R,
// y down (+v, DirectX convention) in G, z out in B, as 0..255 = -1..1. Made offline (remixshim\normalmaps.py);
// mip levels are built here (averaged and renormalised). Files added or replaced while the game runs are picked up.
// Besides the fixed-function path, two game-shader paths get the same relief shading: draws through the game's own
// vertex shader (nmVsPS) and FFXI's bump-mapping pass (nmBumpPS). Also here: the nmtrace diagnosis and the
// "not used" log. perPixelDraw (d3d9bias.cpp) calls into all of it once per draw.
static volatile LONG g_nmRescan = 1;                 // the settings thread saw the folder change
static std::unordered_set<DWORD> g_nmAvail;          // ids with a file
static std::unordered_map<DWORD, IDirect3DTexture9*> g_nmTex;  // loaded (0 = file unusable)
static IDirect3DTexture9* g_nmBound;                 // what sampler 7 holds as far as we know
static unsigned g_nmDraws, g_nmLoaded;
static void* g_nmDev;  // the device (nmNoteMiss reads the texture matrix)
static int g_nmMissLogged;                           // "not used" lines logged (capped at 30)

// %LOCALAPPDATA%\FFXIChain\normalmaps, or "" if LOCALAPPDATA is missing or too long to leave room.
static void nmFolder(char* out, size_t n) {
    DWORD k = GetEnvironmentVariableA("LOCALAPPDATA", out, (DWORD)n);
    if (!k || k > n - 40) { out[0] = 0; return; }
    strcat_s(out, n, "\\FFXIChain\\normalmaps");
}

// Lists which texture ids have a map file. Runs on the render thread at the next draw after the settings thread
// flags a folder change, so the device calls here never race the game. Maps themselves load lazily (nmFor).
static void nmScan(void* dev) {
    // forget loaded maps so replaced files load again (unbinding first, so we never release a bound texture)
    if (g_nmBound && o_SetTex) o_SetTex(dev, 7, 0);
    g_nmBound = 0; g_nmBoundValid = true;
    for (auto& e : g_nmTex) if (e.second) e.second->Release();
    g_nmTex.clear(); g_nmAvail.clear(); g_nmLoaded = 0;
    char dir[MAX_PATH], pat[MAX_PATH];
    nmFolder(dir, sizeof(dir));
    if (!dir[0]) return;
    sprintf_s(pat, "%s\\*.nmap", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            unsigned long id = 0; char* end = 0;
            id = strtoul(fd.cFileName, &end, 16);
            // only names that are exactly 8 hex digits + .nmap (the texture id); anything else in the folder is ignored
            if (end && end - fd.cFileName == 8 && _stricmp(end, ".nmap") == 0) g_nmAvail.insert((DWORD)id);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    logf("normal maps: %u available in %s", (unsigned)g_nmAvail.size(), dir);
}

// Reads <id>.nmap and makes a managed A8R8G8B8 texture with a full mip chain. Returns 0 on any problem (logged);
// the caller caches that 0 too, so a bad file is not retried every draw (until the next rescan).
static IDirect3DTexture9* nmLoad(void* dev, DWORD id) {
    char dir[MAX_PATH], path[MAX_PATH];
    nmFolder(dir, sizeof(dir));
    sprintf_s(path, "%s\\%08lx.nmap", dir, id);
    FILE* f = _fsopen(path, "rb", _SH_DENYNO);
    if (!f) { logf("normal map %08lx: cannot open %s", id, path); return 0; }
    char magic[4]; unsigned w = 0, hgt = 0;
    std::vector<unsigned char> px;
    bool ok = fread(magic, 1, 4, f) == 4 && memcmp(magic, "NMAP", 4) == 0 && fread(&w, 4, 1, f) == 1 && fread(&hgt, 4, 1, f) == 1 &&
              w >= 1 && hgt >= 1 && w <= 4096 && hgt <= 4096;
    if (ok) { px.resize((size_t)w * hgt * 4); ok = fread(px.data(), 1, px.size(), f) == px.size(); }
    fclose(f);
    if (!ok) { logf("normal map %08lx: bad file", id); return 0; }  // the 4096 cap also stops a corrupt header asking for gigabytes
    UINT levels = 1;  // full chain down to 1x1
    for (unsigned m = w > hgt ? w : hgt; m > 1; m >>= 1) levels++;
    IDirect3DTexture9* tex = 0;
    if (FAILED(((IDirect3DDevice9*)dev)->CreateTexture(w, hgt, levels, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, 0)) || !tex) {
        logf("normal map %08lx: texture %ux%u not created", id, w, hgt); return 0;
    }
    // level 0 from the file, then each level the renormalised 2x2 average of the one above (averaging the 8-bit
    // texels instead would shorten the vectors and flatten the relief in the distance). Worked in floats, -1..1.
    std::vector<float> cur((size_t)w * hgt * 3);
    for (size_t i = 0; i < (size_t)w * hgt; i++) for (int k = 0; k < 3; k++) cur[i * 3 + k] = px[i * 4 + k] / 127.5f - 1.0f;
    unsigned lw = w, lh = hgt;
    for (UINT lv = 0; lv < levels; lv++) {
        if (lv > 0) {
            unsigned nw = lw > 1 ? lw / 2 : 1, nh = lh > 1 ? lh / 2 : 1;
            std::vector<float> nx((size_t)nw * nh * 3);
            for (unsigned y = 0; y < nh; y++) for (unsigned x = 0; x < nw; x++) {
                float s[3] = { 0, 0, 0 };
                for (unsigned dy = 0; dy < 2; dy++) for (unsigned dx = 0; dx < 2; dx++) {
                    // clamp at the edge for odd sizes (and a 1-wide side keeps its single row/column)
                    unsigned sx = x * 2 + dx < lw ? x * 2 + dx : lw - 1, sy = y * 2 + dy < lh ? y * 2 + dy : lh - 1;
                    for (int k = 0; k < 3; k++) s[k] += cur[((size_t)sy * lw + sx) * 3 + k];
                }
                float l = sqrtf(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
                if (l < 1e-6f) { s[0] = s[1] = 0; s[2] = 1; l = 1; }  // opposite normals cancelled: use flat
                for (int k = 0; k < 3; k++) nx[((size_t)y * nw + x) * 3 + k] = s[k] / l;
            }
            cur.swap(nx); lw = nw; lh = nh;
        }
        D3DLOCKED_RECT lr;
        if (FAILED(tex->LockRect(lv, &lr, 0, 0))) { tex->Release(); logf("normal map %08lx: level %u not locked", id, lv); return 0; }
        for (unsigned y = 0; y < lh; y++) {
            unsigned char* row = (unsigned char*)lr.pBits + (size_t)y * lr.Pitch;
            for (unsigned x = 0; x < lw; x++) {
                const float* n = &cur[((size_t)y * lw + x) * 3];
                auto q = [](float v) { int i = (int)floorf((v * 0.5f + 0.5f) * 255.0f + 0.5f); return (unsigned char)(i < 0 ? 0 : i > 255 ? 255 : i); };
                row[x * 4 + 0] = q(n[2]); row[x * 4 + 1] = q(n[1]); row[x * 4 + 2] = q(n[0]); row[x * 4 + 3] = 255;  // B G R A
            }
        }
        tex->UnlockRect(lv);
    }
    g_nmLoaded++;
    logf("normal map %08lx loaded: %ux%u, %u levels", id, w, hgt, levels);
    return tex;
}

// The normal map for the stage-0 texture of this draw, or 0. Loads it the first time that texture is drawn.
static IDirect3DTexture9* nmFor(void* dev) {
    if (g_nmRescan) { InterlockedExchange(&g_nmRescan, 0); nmScan(dev); }
    if (g_nmAvail.empty()) return 0;
    DWORD id = curTex();
    if (!g_nmAvail.count(id)) return 0;
    auto it = g_nmTex.find(id);
    if (it == g_nmTex.end()) it = g_nmTex.emplace(id, nmLoad(dev, id)).first;
    return it->second;
}

// Cheap test before the shader paths: is [Bump] Ground on and does this draw's texture have a map file?
// Doesn't load the map.
static bool nmHas(void* dev) { if (g_nmRescan) { InterlockedExchange(&g_nmRescan, 0); nmScan(dev); } return !g_nmAvail.empty() && g_nmStrength > 0 && g_nmAvail.count(curTex()) != 0; }

// Draws through the game's own vertex shader (FFXI's lamp-lit ground near lamps): the game's VS stays (its lamps,
// colours, fog), and a generated ps_2_0 replaces the fixed-function pixel stages: the same stage ops on the VS's
// colours and texture coordinates (stage n reads TEXCOORDn, as with any vertex shader), with the relief shading on
// the diffuse colour first. Fog stays the pipeline's (applied after a ps_2_0). PS c0.x strength, c0.y range, c1 tfactor.
// Relief shading, here and in the other paths: the map normal (xy scaled by strength) lit by a fixed light leaning
// across the texture, divided by what a flat normal gets, so flat ground stays exactly 1x and bumps go between
// 1 - range and 1 + range. A fixed light, not the sun: outdoors the sun often points straight up and would show none.
static std::map<std::string, void*> g_nmVsPS;  // stage setup key -> ps_2_0 (0 = compile failed, not retried)
static bool nmVsPS(void* dev, void** psOut) {
    if (g_ffTSS[0][D3DTSS_COLOROP] == D3DTOP_DISABLE || !g_ffTex[0]) return false;
    std::string key; char b[96];
    int nst = 0;
    // Same coverage rules as ffKey: ops we can write in HLSL, no temp/constant args, 2D textures. Stage 7 must stay
    // free for the map, hence st < 7.
    for (int st = 0; st < 7; st++) {
        const DWORD* t = g_ffTSS[st];
        DWORD cop = t[D3DTSS_COLOROP], aop = t[D3DTSS_ALPHAOP];
        if (cop == D3DTOP_DISABLE) break;
        bool cOk = (cop >= D3DTOP_SELECTARG1 && cop <= D3DTOP_BLENDCURRENTALPHA) || (cop >= D3DTOP_MODULATEALPHA_ADDCOLOR &&
            cop <= D3DTOP_MODULATEINVCOLOR_ADDALPHA) || cop == D3DTOP_MULTIPLYADD || cop == D3DTOP_LERP;
        bool aOk = aop == D3DTOP_DISABLE || (aop >= D3DTOP_SELECTARG1 && aop <= D3DTOP_BLENDCURRENTALPHA) || aop == D3DTOP_MULTIPLYADD || aop == D3DTOP_LERP;
        if (!cOk || !aOk || t[D3DTSS_RESULTARG] != D3DTA_CURRENT) return false;
        DWORD a[6] = { t[D3DTSS_COLORARG0], t[D3DTSS_COLORARG1], t[D3DTSS_COLORARG2], t[D3DTSS_ALPHAARG0], t[D3DTSS_ALPHAARG1], t[D3DTSS_ALPHAARG2] };
        for (int k = 0; k < 6; k++) { DWORD sel = a[k] & D3DTA_SELECTMASK; if (sel == D3DTA_TEMP || sel == D3DTA_CONSTANT) return false; }
        if (g_ffTex[st] && g_ffTexType[st] != D3DRTYPE_TEXTURE) return false;
        sprintf_s(b, "s%d:%lu.%lx.%lx.%lx/%lu.%lx.%lx.%lx.%d ", st, cop, a[0], a[1], a[2], aop, a[3], a[4], a[5], g_ffTex[st] ? 1 : 0);
        key += b; nst = st + 1;
    }
    if (nst == 0 || nst >= 7) return false;
    bool spec = g_ffRS[D3DRS_SPECULARENABLE] != 0;
    if (spec) key += "spec";
    auto it = g_nmVsPS.find(key);
    if (it == g_nmVsPS.end()) {  // first sight of this stage setup: generate and compile
        std::string ps = "float4 pc[2] : register(c0);\n";
        for (int st = 0; st < 8; st++) ps += "sampler s" + std::to_string(st) + " : register(s" + std::to_string(st) + ");\n";
        ps += "struct PIn { float4 dif : COLOR0; float4 spec : COLOR1;";
        for (int st = 0; st < nst; st++) ps += " float4 t" + std::to_string(st) + " : TEXCOORD" + std::to_string(st) + ";";
        ps += " };\nfloat4 main(PIn i) : COLOR {\n float4 dif = i.dif, spec = i.spec, tfactor = pc[1];\n"
              " float3 m = tex2D(s7, i.t0.xy).xyz * 2 - 1; m.xy *= pc[0].x;\n"
              " dif.rgb *= clamp(dot(normalize(float3(m.xy, max(m.z, 0.05))), float3(0.8638, -0.2591, 0.4319)) / 0.4319, 1 - pc[0].y, 1 + pc[0].y);\n float4 cur = dif;\n";
        for (int st = 0; st < nst; st++) {
            const DWORD* t = g_ffTSS[st]; std::string s = std::to_string(st);
            ps += g_ffTex[st] ? " float4 tx" + s + " = tex2D(s" + s + ", i.t" + s + ".xy);\n" : " float4 tx" + s + " = float4(1, 1, 1, 1);\n";
            std::string c = ffOp(t[D3DTSS_COLOROP], ffArg(t[D3DTSS_COLORARG0], st, false), ffArg(t[D3DTSS_COLORARG1], st, false), ffArg(t[D3DTSS_COLORARG2], st, false), st, false);
            std::string al = t[D3DTSS_ALPHAOP] == D3DTOP_DISABLE ? std::string("cur.a") : ffOp(t[D3DTSS_ALPHAOP], ffArg(t[D3DTSS_ALPHAARG0], st, true),
                ffArg(t[D3DTSS_ALPHAARG1], st, true), ffArg(t[D3DTSS_ALPHAARG2], st, true), st, true);
            ps += " { float3 c = " + c + "; float al = " + al + "; cur = saturate(float4(c, al)); }\n";
        }
        if (spec) ps += " cur.rgb = saturate(cur.rgb + spec.rgb);\n";
        ps += " return cur;\n}\n";
        std::vector<BYTE> code = ffCompile(ps, "ps_2_0");
        void* p = 0;
        if (code.empty() || FAILED(o_CreatePS(dev, (const DWORD*)code.data(), &p))) p = 0;
        it = g_nmVsPS.emplace(key, p).first;
        logf("normal maps: pixel shader %u for game vertex shader draws %s: %s", (unsigned)g_nmVsPS.size(), p ? "made" : "FAILED", key.c_str());
    }
    if (!it->second) return false;
    IDirect3DTexture9* t = nmFor(dev);
    if (!t) return false;
    float c[2][4] = { { g_nmStrength, 0.7f, 0, 0 }, {} };  // range 0.7: relief between 0.3x and 1.7x, as in ffpp.inc
    ffColorDw(c[1], g_ffRS[D3DRS_TEXTUREFACTOR]);
    o_SetPSConstF(dev, 0, &c[0][0], 2);
    g_nmWant = t;
    *psOut = it->second;
    return true;
}

// FFXI's own bump-mapping pass (game VS + its ps_1_1, replaced by bump.hlsl): it lights its normal map by the sun
// only, which outdoors often points up and never shows. Where our map exists, a copy of bump.hlsl that also applies
// the relief shading (same light as every other path) on s7. c0 = bump.hlsl's params (already on the device), c1.x
// strength, c1.y range. The first part of the shader must stay in step with bump.hlsl.
static void* g_nmBumpPS; static bool g_nmBumpTried;
static bool nmBumpPS(void* dev, void** psOut) {
    if (!g_nmBumpTried) {  // one shader for every bump draw, compiled once (a failure is not retried)
        g_nmBumpTried = true;
        std::string ps =
            "sampler base : register(s0); sampler normals : register(s1); sampler nm : register(s7);\n"
            "float4 params : register(c0); float4 nmp : register(c1);\n"
            "struct In { float4 d0 : COLOR0; float4 d1 : COLOR1; float4 t0 : TEXCOORD0; float4 t1 : TEXCOORD1; float4 t2 : TEXCOORD2; float4 t3 : TEXCOORD3; };\n"
            "float4 main(In i) : COLOR {\n"
            " float4 albedo = tex2D(base, i.t0.xy);\n"
            " float3 n = tex2D(normals, i.t1.xy).xyz * 2 - 1; float len = length(n); n.xy *= params.x; n = normalize(n) * len;\n"
            " float sun = saturate(dot(n, i.d1.xyz * 2 - 1));\n"
            " float shade = lerp(1, saturate(n.z / max(len, 0.001)), params.y);\n"
            " float3 lit = sun * saturate(i.t2.xyz) + saturate(i.t3.xyz) * shade;\n"
            " float3 m = tex2D(nm, i.t0.xy).xyz * 2 - 1; m.xy *= nmp.x;\n"
            " float f = clamp(dot(normalize(float3(m.xy, max(m.z, 0.05))), float3(0.8638, -0.2591, 0.4319)) / 0.4319, 1 - nmp.y, 1 + nmp.y);\n"
            " return float4(2 * lit * albedo.rgb * f, saturate(4 * i.d0.w * albedo.w));\n}\n";
        std::vector<BYTE> code = ffCompile(ps, "ps_2_0");
        if (code.empty() || FAILED(o_CreatePS(dev, (const DWORD*)code.data(), &g_nmBumpPS))) g_nmBumpPS = 0;
        logf("normal maps: bump pass shader %s", g_nmBumpPS ? "made" : "FAILED");
    }
    if (!g_nmBumpPS) return false;
    IDirect3DTexture9* t = nmFor(dev);
    if (!t) return false;
    float c[4] = { g_nmStrength, 0.7f, 0, 0 };
    o_SetPSConstF(dev, 1, c, 1);  // c1 only: c0 is bump.hlsl's and the game already set it
    g_nmWant = t;
    *psOut = g_nmBumpPS;
    return true;
}

// Normal-map draw trace: create %LOCALAPPDATA%\FFXIChain\nmtrace_<character>.txt (or nmtrace.txt for any window) and
// for 2 s every draw whose stage-0 texture has a normal map is described: game shaders, lighting, vertex inputs,
// stage setup, the path the chain took and whether the map was bound (else why not). Identical draws are counted
// together; the list goes to the log ("nm trace:") and the control file is deleted.
static bool characterControl(const char* base, char* path);
static DWORD g_nmTraceUntil; static unsigned g_nmTraceTick;
static std::map<std::string, unsigned> g_nmTraceSeen;  // draw description -> count while tracing
// Looks for the control file. Called every draw, but only touches the file system one draw in 3000.
static void nmTraceCheck() {
    if (++g_nmTraceTick % 3000) return;
    char path[MAX_PATH];
    bool mine = characterControl("nmtrace", path);
    if (!mine) {
        DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", path, MAX_PATH);
        if (!n || n > MAX_PATH - 40) return;
        strcat_s(path, "\\FFXIChain\\nmtrace.txt");
        if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) return;
    }
    DeleteFileA(path);  // one trace per file; create it again for another
    g_nmTraceSeen.clear(); g_nmTraceUntil = GetTickCount() + 2000;
    logf("nm trace: started (2 s, every draw of a texture with a normal map)");
}
// While a trace runs, describes this draw (path = what perPixelDraw did with it); when the 2 s are up, logs the
// counted list and stops.
static void nmTrace(const char* path) {
    if (!g_nmTraceUntil) return;
    if (GetTickCount() > g_nmTraceUntil) {
        logf("nm trace: %u distinct draws (count over 2 s | texture | game VS / PS | lighting | inputs | stage 0 / 1 | path | map bound | reason):", (unsigned)g_nmTraceSeen.size());
        for (auto& e : g_nmTraceSeen) logf("nm trace: %6u  %s", e.second, e.first.c_str());
        g_nmTraceUntil = 0; g_nmTraceSeen.clear();
        return;
    }
    if (g_nmAvail.empty() || !g_nmAvail.count(curTex())) return;
    // sid: shader log id, 0 = none, -1 = not in the log
    auto sid = [](void* s) { auto it = g_shaderIds.find(s); return s ? (it != g_shaderIds.end() ? it->second : -1) : 0; };
    char b[400];
    const DWORD* t0 = g_ffTSS[0]; const DWORD* t1 = g_ffTSS[1];
    sprintf_s(b, "%08lx | VS %d%s PS %d%s | light %lu | ok%d nrm%d c%d%d tex%d | s0 op%lu a%lx,%lx tci%lx ttf%lu / s1 op%lu a%lx,%lx tci%lx ttf%lu | %s | %s | %s",
        curTex(), sid(g_vsGame), g_vsSwapped ? "(4-lamp)" : "", sid(g_curPS), g_curPS && g_curPS == g_gameBumpPS ? "(bump)" : "", g_ffRS[D3DRS_LIGHTING],
        g_ffIn.ok, g_ffIn.normal, g_ffIn.col0, g_ffIn.col1, g_ffIn.ntex,
        t0[D3DTSS_COLOROP], t0[D3DTSS_COLORARG1], t0[D3DTSS_COLORARG2], t0[D3DTSS_TEXCOORDINDEX], t0[D3DTSS_TEXTURETRANSFORMFLAGS],
        t1[D3DTSS_COLOROP], t1[D3DTSS_COLORARG1], t1[D3DTSS_COLORARG2], t1[D3DTSS_TEXCOORDINDEX], t1[D3DTSS_TEXTURETRANSFORMFLAGS],
        path, g_nmWant ? "map" : "NO MAP", g_nmWant ? "" : (g_ffLastMiss[0] ? g_ffLastMiss : "-"));
    g_nmTraceSeen[b]++;
}

// After the per-pixel decision of every draw: sampler 7 holds this draw's map, or nothing. Only sent when it
// changes (g_nmBoundValid false after a state block or reset forces a re-send).
static void nmApply(void* dev) {
    g_nmDev = dev;
    if (g_nmWant) g_nmDraws++;
    if (g_nmBoundValid && g_nmWant == g_nmBound) return;
    if (!g_nmWant && g_nmBoundValid && !g_nmBound) return;  // (already covered by the line above; harmless)
    if (!o_SetTex) return;
    o_SetTex(dev, 7, g_nmWant);
    if (g_nmWant) {  // draws that get a map leave sampler 7 to us; its states are re-sent with each new map
        IDirect3DDevice9* d = (IDirect3DDevice9*)dev;
        // the unhooked SetSamplerState when we have it, so this bypasses our own hook
        auto ss =[&](D3DSAMPLERSTATETYPE t, DWORD v) { if (o_SetSS) o_SetSS(dev, 7, t, v); else d->SetSamplerState(7, t, v); };
        ss(D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP); ss(D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
        ss(D3DSAMP_MAGFILTER, D3DTEXF_LINEAR); ss(D3DSAMP_MINFILTER, D3DTEXF_ANISOTROPIC); ss(D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
        ss(D3DSAMP_MAXANISOTROPY, 8); ss(D3DSAMP_MIPMAPLODBIAS, 0); ss(D3DSAMP_SRGBTEXTURE, 0);
    }
    g_nmBound = g_nmWant; g_nmBoundValid = true;
}

// A texture with a normal map drawn without it: why (first 30, for checking which ground draws take the per-pixel path).
// Each (texture, reason) pair is logged once; why must be a string literal (the set compares pointers).
static void nmNoteMiss(const char* why) {
    if (!g_nmDev) return;  // nothing to read the texture matrix from before the first nmApply
    if (g_nmMissLogged >= 30 || g_nmAvail.empty() || g_nmWant) return;
    DWORD id = curTex();
    if (!g_nmAvail.count(id)) return;
    static std::set<std::pair<DWORD, const char*>> told;
    if (!told.insert({ id, why }).second) return;
    g_nmMissLogged++;
    logf("normal map %08lx not used for a draw: %s", id, why);
    if (!strcmp(why, "texture transform")) {  // what the game uses (stage 0 flags and matrix)
        D3DMATRIX m = {}; ((IDirect3DDevice9*)g_nmDev)->GetTransform(D3DTS_TEXTURE0, &m);
        logf("  stage 0 transform flags %lu, texcoord index %08lx, matrix %g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g %g",
            g_ffTSS[0][D3DTSS_TEXTURETRANSFORMFLAGS], g_ffTSS[0][D3DTSS_TEXCOORDINDEX], m._11, m._12, m._13, m._14, m._21, m._22, m._23, m._24,
            m._31, m._32, m._33, m._34, m._41, m._42, m._43, m._44);
    }
}

// Every 30 s, from ffStats (ffpp.inc); silent when no maps exist and none were used.
static void nmStats() {
    if (g_nmAvail.empty() && !g_nmDraws) return;
    logf("normal maps: %u draws in 30 s, %u of %u maps loaded, strength %g", g_nmDraws, g_nmLoaded, (unsigned)g_nmAvail.size(), (double)g_nmStrength);
    g_nmDraws = 0;
}
