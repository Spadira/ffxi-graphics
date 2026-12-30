// Hooks that track the game's state: textures, viewport, render states and transforms.
// Depth bias lives here. DXVK turns the game's D3D8 ZBIAS into D3D9 DEPTHBIAS; we scale that bias and add
// a slope-scaled bias for the same draws, so decals hold at oblique angles. A negative [Bias] Slope passes
// the caller's own SLOPESCALEDEPTHBIAS through. The optional proportional term pushes every unbiased draw
// back by that fraction of its own distance (viewport MinZ raised; scene depth ~ 1 - near/d), so biased
// draws lead by a margin that grows linearly with distance instead of with distance squared like
// DEPTHBIAS does. (Without an ini the values come from d3d9_bias.txt: "<scale> <slope> [<proportional>]".)

// Stage textures: stage 0 feeds the rule lookups (id hashed lazily), every stage the per-pixel key.
static HRESULT STDMETHODCALLTYPE h_SetTex(void* dev, DWORD stage, IDirect3DBaseTexture9* tex) {
    flSetTex(stage, tex);
    mfBindSampler(dev, stage, tex);
    if (stage == 0) { g_curBase = tex; g_curTexValid = false; }
    if (stage == 1) g_curTex1 = tex;
    if (stage < 8) { g_ffTex[stage] = tex != 0; g_ffTexType[stage] = tex ? (DWORD)tex->GetType() : 0; }
    return o_SetTex(dev, stage, tex);
}

// Sends the game's viewport, pushed back for unbiased draws when proportional mode is on.
static HRESULT applyViewport(void* dev) {
    Viewport v = g_gameVp;
    float e = g_prop;
    if (e > 0.0f && !g_biased) v.MinZ += e * (v.MaxZ - v.MinZ);
    g_appliedBiased = g_biased; g_appliedProp = e;
    return o_SetVP(dev, &v);
}


static HRESULT STDMETHODCALLTYPE h_SetVP(void* dev, const Viewport* vp) {
    if (!vp) return o_SetVP(dev, vp);
    g_gameVp = *vp; g_haveVp = true;
    return applyViewport(dev);
}

// [Debug] LogRenderStates: every distinct value per render state, logged once (up to 800).
static std::map<UINT, std::vector<DWORD>> g_rsSeen;
static int g_rsSeenCount;

// Render states. We mirror all of them for the per-pixel path and resync, track the few the rules need,
// and own DEPTHBIAS / SLOPESCALEDEPTHBIAS: the game's bias is scaled, the slope bias added, and the
// viewport re-sent when a draw switches between biased and unbiased (proportional mode).
static HRESULT STDMETHODCALLTYPE h_SetRS(void* dev, UINT state, DWORD value) {
    if (state < 256) g_ffRS[state] = value;
    if (g_logRenderStates && g_rsSeenCount < 800) {  // first sighting of each render state value, to compare game settings
        std::vector<DWORD>& vals = g_rsSeen[state];
        bool known = false;
        for (DWORD v : vals) known |= v == value;
        if (!known) { vals.push_back(value); g_rsSeenCount++; logf("render state %u = 0x%08lx", state, value); }
    }
    switch (state) {
    case D3DRS_ZWRITEENABLE: g_zwrite = value; break;
    case D3DRS_ALPHABLENDENABLE: g_blendOn = value; break;
    case D3DRS_SRCBLEND: g_srcBlend = value; break;
    case D3DRS_DESTBLEND: g_dstBlend = value; break;
    case D3DRS_ZFUNC: g_zfunc = value; break;
    case D3DRS_LIGHTING: if (g_lighting != (value != 0)) { g_lighting = value != 0; g_lightVer++; } break;
    case D3DRS_ALPHAREF: case D3DRS_ALPHAFUNC: {  // the game's alpha test, for the cut-out mip rebuild (mipfix.inc)
        static DWORD seen[2][8]; static int n[2];
        int k = state == D3DRS_ALPHAREF ? 0 : 1;
        bool known = false;
        for (int i = 0; i < n[k]; i++) known |= seen[k][i] == value;
        if (!known && n[k] < 8) { seen[k][n[k]++] = value; logf("game alpha test %s seen: 0x%lx", k ? "function" : "reference", value); }
        break;
    }
    }
    if (state == RS_DEPTHBIAS) {
        float b; memcpy(&b, &value, 4);
        if (b != 0.0f && g_seenCount < 16) {
            bool known = false;
            for (int i = 0; i < g_seenCount; i++) known |= g_seen[i] == b;
            if (!known) { g_seen[g_seenCount++] = b; logf("game depth bias seen: %g", b); }
        }
        g_biased = b != 0.0f;
        if (g_haveVp && (g_biased != g_appliedBiased || g_prop != g_appliedProp)) applyViewport(dev);
        if (g_slope >= 0.0f) {  // negative slope setting = pass the caller's own slope through untouched
            float slope = b < 0.0f ? -g_slope : b > 0.0f ? g_slope : 0.0f;
            o_SetRS(dev, RS_SLOPESCALEDEPTHBIAS, g_sentSlope = asDword(slope));
        }
        g_sentBias = b * g_scale;
        return o_SetRS(dev, RS_DEPTHBIAS, asDword(g_sentBias));
    }
    if (state == RS_SLOPESCALEDEPTHBIAS && g_slope >= 0.0f) return D3D_OK;  // slope is owned by the DEPTHBIAS hook above (atom0s writes its own ssdbias)
    if (state == RS_SLOPESCALEDEPTHBIAS) g_sentSlope = value;
    return o_SetRS(dev, state, value);
}

// Transforms: the view gives us the camera position; the projection is kept unjittered for AO / TAA and
// sent jittered when TAA is on; view and projection feed the mesh-world recovery for shader lamps.
static HRESULT STDMETHODCALLTYPE h_SetTransform(void* dev, D3DTRANSFORMSTATETYPE state, const D3DMATRIX* m) {
    if (state == D3DTS_VIEW && m)  // camera position = -t * R^T
        for (int j = 0; j < 3; j++) g_cam[j] = -(m->_41 * m->m[j][0] + m->_42 * m->m[j][1] + m->_43 * m->m[j][2]);
    const D3DMATRIX* orig = m;
    D3DMATRIX jittered;
    if (state == D3DTS_PROJECTION && m) {
        aoSetProj(m);
        if (m->_34 != 0.0f) { g_taaLastProj = *m; g_taaHaveProj = true; }
        g_projJitteredNow = taaJitterProj(m, &jittered);
        if (g_projJitteredNow) m = &jittered;  // TAA: sub-pixel offset for this frame
    }
    if ((state == D3DTS_VIEW || state == D3DTS_PROJECTION) && m) {
        double* d = state == D3DTS_VIEW ? g_view : g_proj;
        for (int i = 0; i < 16; i++) d[i] = (&m->_11)[i];
        g_vpDirty = true;
        g_ffVPVer++;
    }
    (void)orig;
    if (state == D3DTS_WORLD && m) { ffSetWorld(m); g_worldT[0] = m->_41; g_worldT[1] = m->_42; g_worldT[2] = m->_43; }
    return o_SetTransform(dev, state, m);
}
