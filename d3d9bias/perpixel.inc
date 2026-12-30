// The per-draw shader choice: per-pixel fixed-function lighting (ffpp.inc), the shadow lift, ground
// relief (nmap.inc) or the game's own shaders back.

// Before each draw: bump-mapped draws switch to the per-pixel pair (lamp lanes rewritten so unused ones
// are empty, VS c0-c18 copied to the PS); any other draw gets the game's own shaders back.
static void* g_ppBoundVS;
static void* g_ppBoundPS;
static void perPixelDraw(void* dev) {
    ffStats();
    bool bump = g_perPixel && g_ppVS && g_ppPS && g_bumpPS && g_curPS == g_bumpPS && g_vsGame && g_vsLightCount.count(g_vsGame);
    void *vs = 0, *ps = 0;
    g_shadowLifted = false;
    g_nmWant = 0;
    const char* nmPath = "game pipeline as is";
    if (!bump && g_shadowLift > 0 && g_drawIsShadow && !g_vsGame && !g_curPS
        && ffPrepare(dev, &vs, &ps, g_ffRS[D3DRS_LIGHTING] != 0, true)) {
        g_shadowLifted = true;  // shadow lifted toward the camera instead of depth-biased
        nmPath = "shadow lift";
    } else if (!bump && g_ffPerPixel && !g_vsGame && !g_curPS && g_ffRS[D3DRS_LIGHTING] && ffPrepare(dev, &vs, &ps, true, false)) {
        // fixed-function draw lit per pixel; constants already sent
        nmPath = "per-pixel lit";
    } else if (!bump && g_ffPerPixel && !g_vsGame && !g_curPS && !g_ffRS[D3DRS_LIGHTING] && nmHas(dev) && ffPrepare(dev, &vs, &ps, false, false)) {
        // unlit draw (baked vertex colour) with a ground normal map: relief shading per pixel
        nmPath = "per-pixel unlit";
    } else if (g_ffClobbered) {  // our matrices sit where the game's shaders keep theirs
        o_SetVSConstF(dev, 0, &g_vsc[0][0], 19);  // the game's shaders read c0-c18
        memcpy(g_devVSC, g_vsc, sizeof(float) * 4 * 19);
        g_ffClobbered = false;
    }
    if (!vs && !bump && g_vsGame && !g_curPS && nmHas(dev) && nmVsPS(dev, &ps)) { vs = g_vsSwapped ? g_vs4 : g_vsGame; nmPath = "game VS + relief PS"; }
    if (!vs && !bump && g_vsGame && g_gameBumpPS && g_curPS == g_gameBumpPS && nmHas(dev) && nmBumpPS(dev, &ps)) { vs = g_vsSwapped ? g_vs4 : g_vsGame; nmPath = "game bump pass + relief"; }
    bool relief = !vs && !bump && relWanted();
    if (relief) nmPath = "relief";
    if (bump) nmPath = "per-pixel bump (no relief)";
    nmTraceCheck(); nmTrace(nmPath);
    if (relief) { relDraw(dev); vs = g_relVS; ps = g_relPS; }
    if (!g_nmWant) nmNoteMiss(bump ? "game bump shader (per-pixel bump on)" : g_curPS ? (g_curPS == g_gameBumpPS ? "game bump pass" : "game pixel shader") : g_vsGame ? "game vertex shader" :
        g_ffLastMiss[0] ? g_ffLastMiss : !g_ffRS[D3DRS_LIGHTING] ? "unlit draw (lighting off)" : !g_ffPerPixel ? "[Lights] PerPixel = 0" : g_ffLastMiss[0] ? g_ffLastMiss : "not per pixel");
    nmApply(dev);
    if (bump) {
        if (!g_ppLogged) { g_ppLogged = true; logf("per-pixel bump lighting in use"); }
        if (!g_vsSwapped && (g_vsNeedWrite || g_vsMatDirty || g_vsGameDirty || g_vsWrittenVer != g_vsSharedVer)) writeShaderLamps(dev);
        vs = g_ppVS; ps = g_ppPS;
        // Fog state from the device: state blocks change it without passing through the hooks.
        for (D3DRENDERSTATETYPE r : { D3DRS_FOGENABLE, D3DRS_FOGTABLEMODE, D3DRS_FOGSTART, D3DRS_FOGEND, D3DRS_FOGDENSITY, D3DRS_FOGCOLOR }) {
            DWORD v; if (SUCCEEDED(((IDirect3DDevice9*)dev)->GetRenderState(r, &v))) g_ffRS[r] = v;
        }
        float c[23][4];
        memcpy(c, g_devVSC, sizeof(g_devVSC));
        memset(c[19], 0, sizeof(float) * 16);
        c[20][0] = g_bumpStrength; c[20][1] = g_bumpAmbient; c[20][2] = g_lampFade;
        DWORD fc = g_ffRS[D3DRS_FOGCOLOR];
        c[21][0] = ((fc >> 16) & 255) / 255.0f; c[21][1] = ((fc >> 8) & 255) / 255.0f; c[21][2] = (fc & 255) / 255.0f; c[21][3] = 1;
        DWORD table = g_ffRS[D3DRS_FOGTABLEMODE];
        c[22][0] = !g_ffRS[D3DRS_FOGENABLE] ? 0.0f : table == D3DFOG_EXP ? 2.0f : table == D3DFOG_EXP2 ? 3.0f : table == D3DFOG_LINEAR ? 4.0f : 1.0f;
        c[22][1] = rsFloat(D3DRS_FOGSTART); c[22][2] = rsFloat(D3DRS_FOGEND); c[22][3] = rsFloat(D3DRS_FOGDENSITY);
        o_SetPSConstF(dev, 0, &c[0][0], 23);
    }
    if (!vs) {
        if (g_ppState != 0) {
            o_SetVS(dev, g_vsSwapped ? g_vs4 : g_vsGame);
            o_SetPS(dev, boundPS(g_curPS));
            resendBumpPS(dev);
            g_ppState = 0;
        }
        return;
    }
    if (g_ppState != 1 || g_ppBoundVS != vs || g_ppBoundPS != ps) {
        o_SetVS(dev, vs); o_SetPS(dev, ps);
        g_ppBoundVS = vs; g_ppBoundPS = ps; g_ppState = 1;
    }
}
