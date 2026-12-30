// Our copy of the fixed-function state, for the per-pixel lighting (ffpp.inc) and ground normal maps
// (nmap.inc): the game's render states, texture stage states, which stages have a texture, the FVF and
// the current vertex shader, as last set. The SetRenderState / SetTextureStageState / SetTexture /
// SetFVF / SetVertexDeclaration hooks keep it up to date, so the shader generator can read state per
// draw without asking the device. State blocks bypass the hooks; ffSyncFromDevice (ffpp.inc) catches
// that now and then.
// [Debug] FFInventory = 1 (read at start) logs each distinct combination fixed-function draws use, with
// draw counts, to ffinventory.txt next to d3d9bias.log every 60 s, so the shader generator can cover
// exactly what FFXI uses.
static DWORD g_ffRS[256];      // render states, indexed by D3DRENDERSTATETYPE
static DWORD g_ffTSS[8][33];   // texture stage states per stage, indexed by D3DTEXTURESTAGESTATETYPE
static bool g_ffTex[8];        // stage has a texture bound
static DWORD g_ffFVF;          // 0 while a vertex declaration is in use
static void* g_curVS;          // the game's vertex shader, 0 = fixed function
static bool g_ffInv;           // [Debug] FFInventory
static std::map<std::string, unsigned> g_ffSeen;  // inventory: state description -> sampled draws
static DWORD g_ffDumpTime;     // last ffinventory.txt write

// Starts the copy at the D3D9 defaults, so states the game never sets still read correctly.
static void ffInit() {
    memset(g_ffRS, 0, sizeof(g_ffRS));
    g_ffRS[D3DRS_LIGHTING] = 1; g_ffRS[D3DRS_COLORVERTEX] = 1;
    g_ffRS[D3DRS_DIFFUSEMATERIALSOURCE] = D3DMCS_COLOR1; g_ffRS[D3DRS_SPECULARMATERIALSOURCE] = D3DMCS_COLOR2;
    g_ffRS[D3DRS_AMBIENTMATERIALSOURCE] = D3DMCS_MATERIAL; g_ffRS[D3DRS_EMISSIVEMATERIALSOURCE] = D3DMCS_MATERIAL;
    g_ffRS[D3DRS_LOCALVIEWER] = 1; g_ffRS[D3DRS_ZENABLE] = 1; g_ffRS[D3DRS_ZWRITEENABLE] = 1;
    g_ffRS[D3DRS_TEXTUREFACTOR] = 0xFFFFFFFF; g_ffRS[D3DRS_SHADEMODE] = D3DSHADE_GOURAUD;
    { float one = 1.0f; memcpy(&g_ffRS[D3DRS_FOGEND], &one, 4); memcpy(&g_ffRS[D3DRS_FOGDENSITY], &one, 4); }  // float states are stored as their bits
    // Stage 0 modulates texture by diffuse, later stages are off, each stage reads its own texcoord set.
    for (int st = 0; st < 8; st++) {
        memset(g_ffTSS[st], 0, sizeof(g_ffTSS[st]));
        g_ffTSS[st][D3DTSS_COLOROP] = st ? D3DTOP_DISABLE : D3DTOP_MODULATE;
        g_ffTSS[st][D3DTSS_ALPHAOP] = st ? D3DTOP_DISABLE : D3DTOP_SELECTARG1;
        g_ffTSS[st][D3DTSS_COLORARG1] = g_ffTSS[st][D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
        g_ffTSS[st][D3DTSS_COLORARG2] = g_ffTSS[st][D3DTSS_ALPHAARG2] = D3DTA_CURRENT;
        g_ffTSS[st][D3DTSS_TEXCOORDINDEX] = st;
        g_ffTSS[st][D3DTSS_COLORARG0] = g_ffTSS[st][D3DTSS_ALPHAARG0] = g_ffTSS[st][D3DTSS_RESULTARG] = D3DTA_CURRENT;
        g_ffTex[st] = false;
    }
    g_ffInv = g_ini[0] && GetPrivateProfileIntA("Debug", "FFInventory", 0, g_ini) != 0;
    if (g_ffInv) logf("fixed-function inventory on");
}

// Rewrites ffinventory.txt with every combination seen so far, most used first.
static void ffDump() {
    char path[MAX_PATH]; sprintf_s(path, "%sffinventory.txt", g_dir);
    FILE* f = _fsopen(path, "w", _SH_DENYNO);
    if (!f) return;
    std::vector<std::pair<unsigned, const std::string*>> order;
    for (auto& p : g_ffSeen) order.push_back({ p.second, &p.first });
    std::sort(order.begin(), order.end(), [](const std::pair<unsigned, const std::string*>& a,
        const std::pair<unsigned, const std::string*>& b) { return a.first > b.first; });
    for (auto& p : order) fprintf(f, "%9u  %s\n", p.first, p.second->c_str());
    fclose(f);
}

// Inventory only ([Debug] FFInventory). Called for each draw without a game vertex shader; samples one
// draw in 16 to keep the cost low (counts in the file are sampled draws). The key is the readable
// description itself, so the file needs no decoding.
static void ffRecord() {
    static unsigned tick;
    if (++tick & 15) return;
    const DWORD* rs = g_ffRS;
    char key[600];
    int n = sprintf_s(key, "lit %lu fvf %03lx", rs[D3DRS_LIGHTING], g_ffFVF);
    if (rs[D3DRS_LIGHTING]) {  // only lit draws care about lights and material sources
        int d = 0, p = 0, s = 0;
        for (auto& e : g_lightEnabled) {
            if (!e.second) continue;
            auto it = g_lights.find(e.first);
            int t = it != g_lights.end() ? it->second.Type : 0;
            if (t == D3DLIGHT_DIRECTIONAL) d++; else if (t == D3DLIGHT_POINT) p++; else if (t == D3DLIGHT_SPOT) s++;
        }
        n += sprintf_s(key + n, sizeof(key) - n, " | lights dir %d point %d spot %d | colorvertex %lu src d%lu s%lu a%lu e%lu"
            " specular %lu normalize %lu localviewer %lu", d, p, s, rs[D3DRS_COLORVERTEX], rs[D3DRS_DIFFUSEMATERIALSOURCE],
            rs[D3DRS_SPECULARMATERIALSOURCE], rs[D3DRS_AMBIENTMATERIALSOURCE], rs[D3DRS_EMISSIVEMATERIALSOURCE],
            rs[D3DRS_SPECULARENABLE], rs[D3DRS_NORMALIZENORMALS], rs[D3DRS_LOCALVIEWER]);
    }
    n += sprintf_s(key + n, sizeof(key) - n, " | fog %lu table %lu vertex %lu range %lu | alphatest %lu blend %lu %lu/%lu",
        rs[D3DRS_FOGENABLE], rs[D3DRS_FOGTABLEMODE], rs[D3DRS_FOGVERTEXMODE], rs[D3DRS_RANGEFOGENABLE],
        rs[D3DRS_ALPHATESTENABLE], rs[D3DRS_ALPHABLENDENABLE], rs[D3DRS_SRCBLEND], rs[D3DRS_DESTBLEND]);
    for (int st = 0; st < 8 && n < 540; st++) {  // n < 540 leaves room in key[600] for one more stage
        const DWORD* t = g_ffTSS[st];
        if (t[D3DTSS_COLOROP] == D3DTOP_DISABLE) break;
        n += sprintf_s(key + n, sizeof(key) - n, " | st%d %s c%lu(%lx,%lx) a%lu(%lx,%lx) tci %lx ttf %lx", st,
            g_ffTex[st] ? "tex" : "-", t[D3DTSS_COLOROP], t[D3DTSS_COLORARG1], t[D3DTSS_COLORARG2], t[D3DTSS_ALPHAOP],
            t[D3DTSS_ALPHAARG1], t[D3DTSS_ALPHAARG2], t[D3DTSS_TEXCOORDINDEX], t[D3DTSS_TEXTURETRANSFORMFLAGS]);
    }
    g_ffSeen[key]++;
    DWORD now = GetTickCount();  // first sample starts the 60 s clock
    if (!g_ffDumpTime) g_ffDumpTime = now;
    if (now - g_ffDumpTime > 60000) { g_ffDumpTime = now; ffDump(); }
}

// SetFVF / SetVertexDeclaration hooks: the vertex layout tells the generator which inputs (normals,
// colours, texcoord sets) a draw has, and frame generation's motion vectors (fgmv.inc) need it too.
typedef HRESULT(STDMETHODCALLTYPE* SetFVF_t)(void*, DWORD);
typedef HRESULT(STDMETHODCALLTYPE* SetDecl_t)(void*, void*);
static SetFVF_t o_SetFVF;
static SetDecl_t o_SetDecl;
static void mvFromFVF(DWORD fvf); static void mvFromDecl(void* decl);  // fgmv.inc
static HRESULT STDMETHODCALLTYPE h_SetFVF(void* dev, DWORD fvf) {
    mvFromFVF(fvf);
    g_ffFVF = fvf;
    ffInputsFromFVF(fvf);
    return o_SetFVF(dev, fvf);
}
static HRESULT STDMETHODCALLTYPE h_SetDecl(void* dev, void* decl) {
    if (decl) { g_ffFVF = 0; ffInputsFromDecl(decl); mvFromDecl(decl); }  // a declaration replaces the FVF
    return o_SetDecl(dev, decl);
}
