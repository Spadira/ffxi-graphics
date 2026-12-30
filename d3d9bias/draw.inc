// The per-draw core: beforeDraw decides what happens to each draw (skip, depth bias from the rules / flags
// / halos / shadows, shared lamps, per-pixel shaders), afterDraw undoes it, and the four draw hooks.

// Called before every draw. Returns -1 to skip the draw, 1 when a rule bias was applied.
static int beforeDraw(void* dev, UINT prims) {
    if (g_stateDirty) { InterlockedExchange(&g_stateDirty, 0); resyncFromDevice(dev); g_nmBoundValid = false; }
    countShaderDraw();
    mfCountDraw();
    g_drawsSinceClear++;
    g_frameDraws++;
    fgBeforeDraw(dev);  // frame generation: capture the window's scene before the UI
    if (g_projPersp) {
        g_frame3D = true;
        if (!g_rtIsBack) g_sceneOffscreen = true;
        if (g_rtW >= 640 && g_aoHaveProj) sceneCamDraw(g_view, g_aoProj);  // the main scene's camera (TAA reprojection)
    }
    flDraw();
    taaPerDraw(dev, (SetTransform_t2)o_SetTransform);
    if (g_ffInv && !g_curVS) ffRecord();
    if (g_rulesDirty) { InterlockedExchange(&g_rulesDirty, 0); parseRules(); }
    if (g_hideDirty) { InterlockedExchange(&g_hideDirty, 0); parseHide(); }
    if (g_listDirty) { InterlockedExchange(&g_listDirty, 0); parseList(); }
    if (g_lightsDirty) { InterlockedExchange(&g_lightsDirty, 0); resendLights(dev); }
    if (g_glowDirty) { InterlockedExchange(&g_glowDirty, 0); parseGlow(); }
    if (!g_glowRules.empty() && g_projPersp) glowSeeDraw();
    shareLamps(dev);
    bool boosted = g_lampBoost != 1.0f && g_vsGame && g_vsLightCount.count(g_vsGame);
    if ((g_vsSwapped || boosted) && (g_vsNeedWrite || g_vsMatDirty || g_vsGameDirty || g_vsWrittenVer != g_vsSharedVer)) writeShaderLamps(dev);
    // A new [Bump] Strength: re-scale the bump matrices, and have perPixelDraw rebind the pixel shader so a
    // move to or from Strength 1 swaps between the game's normal-map shader and ours straight away.
    if (g_bumpDirty) { InterlockedExchange(&g_bumpDirty, 0); resendBump(dev); g_ppState = 2; }
    if (g_sharpDirty) { InterlockedExchange(&g_sharpDirty, 0); mfResendAll(dev); }
    g_drawIsShadow = g_blendOn && !g_zwrite && !g_biased && (int)g_srcBlend == g_shadowSrc && (int)g_dstBlend == g_shadowDst;
    perPixelDraw(dev);
    // Belt and braces for the [Bump] Strength slider: on every normal-map draw, check the device really holds the
    // shader the slider asks for (the game's own at 1, our copy otherwise) and fix it if not. The first fixes and
    // every switch between the two are logged, so a "looks different after moving it" report can be checked.
    if (g_gameBumpPS && g_curPS == g_gameBumpPS && g_ppState != 1) {
        bumpSourceSee(dev);
        IDirect3DPixelShader9* now = 0;
        if (SUCCEEDED(((IDirect3DDevice9*)dev)->GetPixelShader(&now))) {
            void* want = boundPS(g_curPS);
            static void* lastWant; static int fixes, switches;
            if (now != want && (now == g_gameBumpPS || now == g_bumpPS)) {
                if (fixes < 20) { fixes++; logf("normal-map shader out of step at strength %g: rebound %s", g_bumpStrength, want == g_bumpPS ? "our copy" : "the game's own"); }
                o_SetPS(dev, want); resendBumpPS(dev);
            }
            if (want != lastWant && switches < 60) { switches++; lastWant = want; logf("normal maps now drawn with %s (strength %g)", want == g_bumpPS ? "our copy" : "the game's own shader", g_bumpStrength); }
            if (now) now->Release();
        }
    }
    if (g_listPrims) {
        if (GetTickCount() > g_listUntil) finishList();
        else if (g_listPrims == LIST_ALL) {
            if (g_projPersp && !g_rtIsBack) {  // the 3D scene target only, not the UI on the back buffer
                char key[96];
                sprintf_s(key, "%08lx %5u tris  %s  %s", curTex(), prims, g_drawIsUP ? "user-pointer" : "buffer      ",
                    g_blendOn ? (g_zwrite ? "blend+zwrite" : "blend") : "solid");
                ListAll& e = g_listAllSeen[key];
                e.draws++; e.tris += prims;
            }
        }
        else if (g_listPrims == LIST_BIASED) { if (g_biased) g_listBiasedSeen[((unsigned long long)prims << 32) | curTex()]++; }
        else if (g_listPrims == LIST_SOLID) {
            if (!g_blendOn && g_zwrite && !g_biased && prims) g_listSolidSeen[((unsigned long long)prims << 32) | curTex()]++;
        }
        else if (g_listPrims == LIST_BLEND) {
            if (g_blendOn && !g_zwrite) {
                char key[96];
                sprintf_s(key, "%u %08lx  blend %lu/%lu  zfunc %lu  bias %s", prims, curTex(), g_srcBlend, g_dstBlend, g_zfunc,
                    g_biased ? "yes" : "no");
                g_listBlendSeen[key]++;
            }
        }
        else if (prims == g_listPrims) g_listSeen[curTex()]++;
    }
    for (const Rule& h : g_hide)
        if ((h.prims == prims || !h.prims) && h.tex == curTex()) return -1;
    {
        bool gfSkip = gfBefore(dev);
        glDraw(dev, prims, gfSkip);
        if (gfSkip) return -1;
    }
    g_isShadow = g_blendOn && !g_zwrite && !g_biased && (int)g_srcBlend == g_shadowSrc && (int)g_dstBlend == g_shadowDst;
    if (g_isShadow && g_shadowLifted) return 0;
    if ((g_shadowBias || g_shadowSlope) && g_isShadow) {
        o_SetRS(dev, RS_DEPTHBIAS, asDword(ZBIAS_UNIT * (float)g_shadowBias));
        if (g_shadowSlope) { o_SetRS(dev, RS_SLOPESCALEDEPTHBIAS, asDword(-g_shadowSlope)); return 2; }
        return 1;
    }
    // Lamp halos ([Depth] LampHalos, HaloPull world units, live): an additive glow sprite (blend .../ONE, no depth write)
    // whose origin sits at a zone lamp is pulled toward the camera by HaloPull world units, converted to depth through
    // the projection at its distance, so the lantern body around the flame does not slice it. By position, not texture:
    // the halo textures are palette textures whose uploaded bytes (the chain's id) do not follow from the DAT.
    if (g_haloOn && g_haloPull > 0 && g_blendOn && !g_zwrite && g_dstBlend == D3DBLEND_ONE && g_zlOn && g_zlZone >= 0) {
        float p[3]; bool have = false;
        if (g_curVS) { if (updateWorld()) { p[0] = (float)g_world[12]; p[1] = (float)g_world[13]; p[2] = (float)g_world[14]; have = true; } }
        else { memcpy(p, g_worldT, 12); have = true; }
        static float lastP[3] = { 1e30f, 0, 0 }; static float lastD = 1e9f;
        if (have) {
            if (p[0] != lastP[0] || p[1] != lastP[1] || p[2] != lastP[2]) { memcpy(lastP, p, 12); lastD = zlNearestLamp(p); }
            double dx = p[0] - g_cam[0], dy = p[1] - g_cam[1], dz = p[2] - g_cam[2], d = sqrt(dx * dx + dy * dy + dz * dz);
            g_haloSeen++;
            if (lastD < 1.5f && d > 0.5) {
                double pull = g_haloPull < d * 0.5 ? g_haloPull : d * 0.5;
                float bias = (float)(g_proj[14] * (1.0 / (d - pull) - 1.0 / d))  // ndc depth = c + _43 / distance
                    + (g_autoOn ? ZBIAS_UNIT * AUTO_MAX_BIAS : 0.0f);  // and past any wall [AutoRules] pulled forward
                o_SetRS(dev, RS_DEPTHBIAS, asDword(bias));
                g_haloHits++;
                if (g_haloLogged < 12) { g_haloLogged++; logf("lamp halo: texture %08lx, %u triangles, %s draw at %g %g %g (%.2f from a zone lamp, %.1f from the camera): depth bias %g",
                    curTex(), prims, g_curVS ? "shader" : "fixed-function", p[0], p[1], p[2], lastD, d, bias); }
                return 1;
            }
            static unsigned missLogged;
            if (missLogged < 10 && prims <= 4) { missLogged++; logf("additive sprite not at a zone lamp: texture %08lx, %u triangles, %s%s draw at %g %g %g (%.2f from the nearest lamp)",
                curTex(), prims, g_curVS ? "shader" : "fixed-function", g_drawIsUP ? " user-pointer" : "", p[0], p[1], p[2], lastD); }
        }
    }
    auto fr = g_flagRules.empty() ? g_flagRules.end() : g_flagRules.find(((unsigned long long)prims << 32) | curTex());
    float frPull = fr == g_flagRules.end() ? 0.0f : fr->second >= 0 ? fr->second : (g_flagOn ? (float)g_flagPull : 0.0f);
    if (frPull > 0) {
        float p[3]; bool have = false;
        if (g_curVS) { if (updateWorld()) { p[0] = (float)g_world[12]; p[1] = (float)g_world[13]; p[2] = (float)g_world[14]; have = true; } }
        else { memcpy(p, g_worldT, 12); have = true; }
        if (have) {
            double dx = p[0] - g_cam[0], dy = p[1] - g_cam[1], dz = p[2] - g_cam[2], d = sqrt(dx * dx + dy * dy + dz * dz);
            if (d < 1.0) d = 1.0;
            double pull = frPull < d * 0.5 ? frPull : d * 0.5;
            // plus the largest [AutoRules] pull: a wall those rules moved forward must not pass the flag hanging on it
            float bias = (float)(g_proj[14] * (1.0 / (d - pull) - 1.0 / d)) + (g_autoOn ? ZBIAS_UNIT * AUTO_MAX_BIAS : 0.0f);
            o_SetRS(dev, RS_DEPTHBIAS, asDword(bias));
            o_SetRS(dev, RS_SLOPESCALEDEPTHBIAS, asDword(-1.0f));  // and a slope pull, for cloth seen edge-on
            g_flagHits++;
            if (g_flagLogged < 8) { g_flagLogged++; logf("flag / pull %.2f: texture %08lx, %u triangles, %.1f from the camera, game bias %s: depth bias %g", pull, curTex(), prims, d, g_biased ? "replaced" : "none", bias); }
            return 2;
        }
    }
    for (const Rule& r : g_rules) {
        if ((r.prims == prims || r.prims == 0) && r.tex == curTex()) {
            o_SetRS(dev, RS_DEPTHBIAS, asDword(ZBIAS_UNIT * r.bias));
            if (r.hasSlope) { o_SetRS(dev, RS_SLOPESCALEDEPTHBIAS, asDword(-r.slope)); return 2; }
            return 1;
        }
    }
    if (!g_autoRules.empty()) {
        auto it = g_autoRules.find(curTex());  // hasSlope doubles as "always" here (no slope in [AutoRules])
        if (it != g_autoRules.end() && (it->second.hasSlope ? g_haloOn : g_autoOn) && (!g_biased || it->second.hasSlope) && (it->second.prims == 0 || it->second.prims == prims)) {
            o_SetRS(dev, RS_DEPTHBIAS, asDword(ZBIAS_UNIT * it->second.bias));
            return 1;
        }
    }
    return 0;
}

// Puts the game's own bias back after a draw we biased (state 1: DEPTHBIAS, 2: also the slope).
static void afterDraw(void* dev, int state) {
    gfAfter(dev);
    if (state >= 1) o_SetRS(dev, RS_DEPTHBIAS, asDword(g_sentBias));
    if (state == 2) o_SetRS(dev, RS_SLOPESCALEDEPTHBIAS, g_sentSlope);
}

// Only triangle primitives count for the rules; lines and points report 0.
static UINT triangles(D3DPRIMITIVETYPE type, UINT count) {
    return type == D3DPT_TRIANGLELIST || type == D3DPT_TRIANGLESTRIP || type == D3DPT_TRIANGLEFAN ? count : 0;
}

// The four draw hooks. Each one: readback dedupe and test signature first (they must see every draw),
// then beforeDraw (rules, lights, per-pixel shaders; -1 = skip), frame generation's motion record, the
// optional shadow deferral, the real draw (timed when [Debug] Perf is on) and afterDraw to undo the bias.
static HRESULT STDMETHODCALLTYPE h_Draw(void* dev, D3DPRIMITIVETYPE t, UINT start, UINT n) {
    dupDraw(dev, 0, t, n, start, 0, 0, 0, 0, 0, D3DFMT_UNKNOWN, 0);
    testSignature(triangles(t, n), 0, 0);
    int s = beforeDraw(dev, triangles(t, n));
    if (s < 0) return D3D_OK;
    fgmvRecord(0, t, n, 0, 0, t == D3DPT_TRIANGLELIST ? n * 3 : n + 2, start, 0, 0, 0, D3DFMT_UNKNOWN);
    if (deferShadow(dev, 0, t, 0, start, 0, 0, n, 0, D3DFMT_UNKNOWN, 0, 0)) { afterDraw(dev, s); return D3D_OK; }
    double t0 = g_perfOn ? perfNow() : 0;
    HRESULT hr = o_Draw(dev, t, start, n);
    if (g_perfOn) perfAdd("draw", perfNow() - t0);
    afterDraw(dev, s);
    return hr;
}

static HRESULT STDMETHODCALLTYPE h_DrawIdx(void* dev, D3DPRIMITIVETYPE t, INT base, UINT mn, UINT nv, UINT si, UINT n) {
    dupDraw(dev, 1, t, n, (UINT)base, mn ^ (nv << 16), si, 0, 0, 0, D3DFMT_UNKNOWN, 0);
    testSignature(triangles(t, n), 0, 0);
    int s = beforeDraw(dev, triangles(t, n));
    if (s < 0) return D3D_OK;
    fgmvRecord(1, t, n, base, mn, nv, si, 0, 0, 0, D3DFMT_UNKNOWN);
    if (deferShadow(dev, 1, t, base, mn, nv, si, n, 0, D3DFMT_UNKNOWN, 0, 0)) { afterDraw(dev, s); return D3D_OK; }
    double t0 = g_perfOn ? perfNow() : 0;
    HRESULT hr = o_DrawIdx(dev, t, base, mn, nv, si, n);
    if (g_perfOn) perfAdd("draw indexed", perfNow() - t0);
    afterDraw(dev, s);
    return hr;
}

static HRESULT STDMETHODCALLTYPE h_DrawUP(void* dev, D3DPRIMITIVETYPE t, UINT n, const void* v, UINT stride) {
    dupDraw(dev, 2, t, n, 0, 0, 0, v, stride, 0, D3DFMT_UNKNOWN, 0);
    testSignature(triangles(t, n), v, stride);
    g_glUPV = v; g_glUPStride = stride;
    g_drawIsUP = true;
    int s = beforeDraw(dev, triangles(t, n));
    g_drawIsUP = false;
    if (s < 0) return D3D_OK;
    fgmvRecord(2, t, n, 0, 0, t == D3DPT_TRIANGLELIST ? n * 3 : n + 2, 0, v, stride, 0, D3DFMT_UNKNOWN);
    if (deferShadow(dev, 2, t, 0, 0, 0, 0, n, 0, D3DFMT_UNKNOWN, v, stride)) { afterDraw(dev, s); return D3D_OK; }
    double t0 = g_perfOn ? perfNow() : 0;
    HRESULT hr = o_DrawUP(dev, t, n, v, stride);
    if (g_perfOn) perfAdd("draw UP", perfNow() - t0);
    afterDraw(dev, s);
    return hr;
}

static HRESULT STDMETHODCALLTYPE h_DrawIdxUP(void* dev, D3DPRIMITIVETYPE t, UINT mn, UINT nv, UINT n, const void* i, D3DFORMAT f, const void* v, UINT stride) {
    dupDraw(dev, 3, t, n, mn, 0, 0, v ? (const BYTE*)v + (size_t)mn * stride : 0, stride, i, f, nv);
    testSignature(triangles(t, n), v, stride);
    g_glUPV = v; g_glUPStride = stride;
    g_drawIsUP = true;
    int s = beforeDraw(dev, triangles(t, n));
    g_drawIsUP = false;
    if (s < 0) return D3D_OK;
    fgmvRecord(3, t, n, 0, mn, nv, 0, v, stride, i, f);
    if (deferShadow(dev, 3, t, 0, mn, nv, 0, n, i, f, v, stride)) { afterDraw(dev, s); return D3D_OK; }
    double t0 = g_perfOn ? perfNow() : 0;
    HRESULT hr = o_DrawIdxUP(dev, t, mn, nv, n, i, f, v, stride);
    if (g_perfOn) perfAdd("draw indexed UP", perfNow() - t0);
    afterDraw(dev, s);
    return hr;
}
