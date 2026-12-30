// State blocks: Apply sets device state behind our hooks, so the next draw re-reads everything we track.

// ---- State blocks ----
// IDirect3DStateBlock9::Apply (the game's D3D8 ApplyStateBlock, and overlays such as Windower's console)
// sets device state without going through the hooks, so every tracked copy (render states, texture
// stages, textures, shaders, input layout, transforms, material, light enables) went stale. Apply is
// hooked on the state block vtable; the next draw re-reads all of it from the device.
typedef HRESULT(STDMETHODCALLTYPE* SBApply_t)(void*);
typedef HRESULT(STDMETHODCALLTYPE* CreateSB_t)(void*, D3DSTATEBLOCKTYPE, void**);
typedef HRESULT(STDMETHODCALLTYPE* EndSB_t)(void*, void**);
static SBApply_t o_SBApply;
static CreateSB_t o_CreateSB;
static EndSB_t o_EndSB;
static unsigned g_sbApplies;
// The game's vertex shader at the moment a block was captured. A block captured after a [Bump] Relief draw holds our
// shader, and only this says which of the game's it stands for.
static SBApply_t o_SBCapture; static std::map<void*, void*> g_sbVS; static void* g_sbAppliedVS;
static HRESULT STDMETHODCALLTYPE h_SBCapture(void* sb) {
    HRESULT hr = o_SBCapture(sb);
    auto it = g_sbVS.find(sb); if (it != g_sbVS.end()) it->second = g_vsGame;
    return hr;
}
// Lets the Apply through and marks our copies stale; the resync waits for the next draw.
static HRESULT STDMETHODCALLTYPE h_SBApply(void* sb) {
    HRESULT hr = o_SBApply(sb);
    g_sbApplies++;
    auto it = g_sbVS.find(sb); if (it != g_sbVS.end()) g_sbAppliedVS = it->second;
    InterlockedExchange(&g_stateDirty, 1);
    return hr;
}
// All state blocks share one vtable, so hooking the first one we see covers every later one.
static void hookStateBlock(void* sb) {
    if (!sb || o_SBApply) return;
    void** vt = *(void***)sb;
    o_SBApply = (SBApply_t)vt[5];  // IUnknown 0-2, GetDevice 3, Capture 4, Apply 5
    patch(&vt[5], (void*)h_SBApply);
    o_SBCapture = (SBApply_t)vt[4]; patch(&vt[4], (void*)h_SBCapture);
    logf("state block Apply hooked");
}
// Both ways of making a state block hand us one to hook.
static HRESULT STDMETHODCALLTYPE h_CreateSB(void* dev, D3DSTATEBLOCKTYPE t, void** out) {
    HRESULT hr = o_CreateSB(dev, t, out);
    if (SUCCEEDED(hr) && out) {
        hookStateBlock(*out);
        if (t != D3DSBT_PIXELSTATE) g_sbVS[*out] = g_vsGame; else g_sbVS.erase(*out);
    }
    return hr;
}
static HRESULT STDMETHODCALLTYPE h_EndSB(void* dev, void** out) {
    HRESULT hr = o_EndSB(dev, out);
    if (SUCCEEDED(hr) && out) { hookStateBlock(*out); g_sbVS.erase(*out); }  // recorded blocks hold the game's own shaders
    return hr;
}

// Shaders we bound ourselves, which a resync must not mistake for the game's.
static bool isOurShader(void* sh) {
    if (!sh) return false;
    if (sh == g_ppVS || sh == g_ppPS || sh == g_bumpPS || sh == g_relVS || sh == g_relPS || sh == g_vs4) return sh != g_vs4 || g_vsSwapped;
    for (auto& p : g_ffPairs) if (sh == p.second.vs || sh == p.second.ps) return true;
    return false;
}

// Re-reads every tracked piece of device state after a state block Apply (see above). Runs on the next
// draw, once per Apply.
static void resyncFromDevice(void* dev) {
    IDirect3DDevice9* d = (IDirect3DDevice9*)dev;
    unsigned changed = 0;
    DWORD v;
    for (DWORD r = 7; r <= 209; r++) {
        if (FAILED(d->GetRenderState((D3DRENDERSTATETYPE)r, &v))) continue;
        if (g_ffRS[r] != v) { changed++; g_ffRS[r] = v; }
    }
    g_zwrite = g_ffRS[D3DRS_ZWRITEENABLE]; g_blendOn = g_ffRS[D3DRS_ALPHABLENDENABLE];
    g_srcBlend = g_ffRS[D3DRS_SRCBLEND]; g_dstBlend = g_ffRS[D3DRS_DESTBLEND]; g_zfunc = g_ffRS[D3DRS_ZFUNC];
    bool lit = g_ffRS[D3DRS_LIGHTING] != 0;
    if (lit != g_lighting) { g_lighting = lit; g_lightVer++; }
    // Depth bias on the device is what the hooks sent when the block was recorded (already scaled).
    float b; memcpy(&b, &g_ffRS[RS_DEPTHBIAS], 4);
    g_sentBias = b; g_sentSlope = g_ffRS[RS_SLOPESCALEDEPTHBIAS];
    g_biased = b != 0.0f;
    if (g_haveVp && (g_biased != g_appliedBiased || g_prop != g_appliedProp)) applyViewport(dev);
    for (int st = 0; st < 8; st++) {
        for (DWORD t = 1; t < 33; t++)
            if (SUCCEEDED(d->GetTextureStageState(st, (D3DTEXTURESTAGESTATETYPE)t, &v)) && g_ffTSS[st][t] != v) { changed++; g_ffTSS[st][t] = v; }
        IDirect3DBaseTexture9* tex = 0;
        if (SUCCEEDED(d->GetTexture(st, &tex))) {
            g_ffTex[st] = tex != 0; g_ffTexType[st] = tex ? (DWORD)tex->GetType() : 0;
            if (st == 1) g_curTex1 = tex;
            if (st == 0 && tex != g_curBase) { g_curBase = tex; g_curTexValid = false; changed++; }
            mfResyncSampler(dev, st, tex);
            if (tex) tex->Release();
        }
    }
    IDirect3DVertexShader9* vs = 0;
    if (SUCCEEDED(d->GetVertexShader(&vs))) {
        void* game = vs && vs == g_relVS && g_sbAppliedVS ? g_sbAppliedVS : (void*)vs;
        g_sbAppliedVS = 0;
        if (!isOurShader(game) && game != g_vsGame) { g_curVS = g_vsGame = game; g_vsSwapped = false; g_vsNeedWrite = g_vsGameDirty = true; changed++; }
        if (vs) vs->Release();
    }
    // A block can also restore shader constants (a mesh's lamps): registers that differ from what was last sent
    // are the game's, else the per-pixel bump shader lights this mesh with the previous mesh's lamps.
    float dc[19][4];
    if (SUCCEEDED(d->GetVertexShaderConstantF(0, &dc[0][0], 19))) {
        static int logged;
        for (int r = 0; r < 19; r++) {
            if (!memcmp(dc[r], g_devVSC[r], 16)) continue;
            memcpy(g_vsc[r], dc[r], 16); memcpy(g_devVSC[r], dc[r], 16); changed++;
            if (r < 4) g_vsMatDirty = true;
            if (r >= 11) { g_vsGameDirty = true; g_vsNeedWrite = true; }
            if (logged < 8) { logged++; logf("state block restored vertex shader constant c%d", r); }
        }
    }
    IDirect3DPixelShader9* ps = 0;
    if (SUCCEEDED(d->GetPixelShader(&ps))) {
        // a state block may have captured our normal-map copy: to the rest of the add-on that is the game's shader
        void* game = ps && (ps == g_bumpPS || ps == g_relPS) ? g_gameBumpPS : (void*)ps;
        if (!isOurShader(game) && game != g_curPS) { g_curPS = game; changed++; }
        if (ps) ps->Release();
    }
    g_ppState = 2;  // whatever is bound now, the next draw binds what it needs
    IDirect3DVertexDeclaration9* decl = 0;
    if (SUCCEEDED(d->GetFVF(&v)) && v) { g_ffFVF = v; ffInputsFromFVF(v); }
    else if (SUCCEEDED(d->GetVertexDeclaration(&decl)) && decl) { g_ffFVF = 0; ffInputsFromDecl(decl); }
    if (decl) decl->Release();
    D3DMATRIX x;
    if (SUCCEEDED(d->GetTransform(D3DTS_WORLD, &x))) ffSetWorld(&x);
    if (SUCCEEDED(d->GetTransform(D3DTS_VIEW, &x))) {
        for (int i = 0; i < 16; i++) g_view[i] = (&x._11)[i];
        for (int j = 0; j < 3; j++) g_cam[j] = -(x._41 * x.m[j][0] + x._42 * x.m[j][1] + x._43 * x.m[j][2]);
    }
    if (SUCCEEDED(d->GetTransform(D3DTS_PROJECTION, &x))) for (int i = 0; i < 16; i++) g_proj[i] = (&x._11)[i];
    g_vpDirty = true; g_ffVPVer++;
    D3DMATERIAL9 m;
    if (SUCCEEDED(d->GetMaterial(&m))) g_material = m;
    for (auto& e : g_lightEnabled) {
        BOOL on = FALSE;
        if (SUCCEEDED(d->GetLightEnable(e.first, &on)) && (on != 0) != e.second) { e.second = on != 0; g_lightVer++; changed++; }
    }
    static unsigned logged;
    if (changed && logged < 20) { logged++; logf("state block applied (%u so far): %u tracked values were stale, re-read", g_sbApplies, changed); }
}
