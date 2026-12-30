// [Shadows] DrawLast: shadow decals are recorded (state block, targets, transforms, vertices) as they
// are drawn and replayed at the end of the 3D scene, so ground decals drawn after them can't paint over.

// Vertices a draw of n primitives reads (for copying user-pointer data when a shadow is deferred).
static UINT vertexCount(D3DPRIMITIVETYPE t, UINT n) {
    switch (t) {
    case D3DPT_TRIANGLELIST: return n * 3;
    case D3DPT_TRIANGLESTRIP: case D3DPT_TRIANGLEFAN: return n + 2;
    case D3DPT_LINELIST: return n * 2;
    case D3DPT_LINESTRIP: return n + 1;
    default: return n;
    }
}

// Records the current draw (state already includes the shadow lift) for replay at scene end.
static bool deferShadow(void* dev, int kind, D3DPRIMITIVETYPE t, INT base, UINT a, UINT b, UINT c, UINT n,
                        const void* idx, D3DFORMAT ifmt, const void* verts, UINT stride) {
    if (!g_isShadow || !g_shadowLast || g_deferred.size() >= 512) return false;
    DeferredDraw d = {};
    if (FAILED(((IDirect3DDevice9*)dev)->CreateStateBlock(D3DSBT_ALL, &d.sb)) || !d.sb) return false;
    d.kind = kind; d.t = t; d.base = base; d.a = a; d.b = b; d.c = c; d.n = n; d.ifmt = ifmt; d.stride = stride;
    IDirect3DDevice9* d9 = (IDirect3DDevice9*)dev;
    d9->GetRenderTarget(0, &d.rt);
    d9->GetDepthStencilSurface(&d.ds);
    d9->GetViewport(&d.vp);
    for (int k = 0; k < 3; k++) d9->GetTransform(kDeferXF[k], &d.xf[k]);
    d9->GetFVF(&d.fvf);
    d9->GetVertexShader(&d.vs);
    if (d.vs) d9->GetVertexShaderConstantF(0, &d.vsc[0][0], 96);
    for (int k = 0; k < 6; k++) d9->GetRenderState(kDeferRS[k], &d.rs[k]);
    if (kind == 2) {  // DrawPrimitiveUP
        const BYTE* v = (const BYTE*)verts;
        d.verts.assign(v, v + vertexCount(t, n) * stride);
    } else if (kind == 3) {  // DrawIndexedPrimitiveUP: a = min index, b = vertex count
        const BYTE* v = (const BYTE*)verts;
        d.verts.assign(v, v + (size_t)(a + b) * stride);
        const BYTE* i = (const BYTE*)idx;
        d.idx.assign(i, i + vertexCount(t, n) * (ifmt == D3DFMT_INDEX32 ? 4 : 2));
    }
    g_deferredKinds[kind]++;
    g_deferred.push_back(std::move(d));
    return true;
}


static void releaseDeferred(DeferredDraw& d) {
    if (d.sb) d.sb->Release();
    if (d.rt) d.rt->Release();
    if (d.ds) d.ds->Release();
    if (d.vs) d.vs->Release();
}

// Replays the deferred shadows on top of the finished scene, then restores whatever the device held:
// state blocks don't cover render targets, so those are saved and put back by hand.
static void flushShadows(void* dev, const char* where) {
    if (g_deferred.empty()) return;
    IDirect3DDevice9* d9 = (IDirect3DDevice9*)dev;
    IDirect3DStateBlock9* now = 0;
    d9->CreateStateBlock(D3DSBT_ALL, &now);
    IDirect3DSurface9* nowRT = 0, * nowDS = 0;
    d9->GetRenderTarget(0, &nowRT);
    d9->GetDepthStencilSurface(&nowDS);
    bool logIt = g_deferLogFlushes > 0;
    if (logIt) {
        g_deferLogFlushes--;
        DeferredDraw& f = g_deferred[0];
        D3DVIEWPORT9 vp; d9->GetViewport(&vp);
        logf("shadow replay at %s: %u draws; recorded rt %p ds %p, now rt %p ds %p; viewport recorded %lux%lu z %.2f-%.2f now %lux%lu z %.2f-%.2f",
            where, (unsigned)g_deferred.size(), f.rt, f.ds, nowRT, nowDS, f.vp.Width, f.vp.Height, f.vp.MinZ, f.vp.MaxZ,
            vp.Width, vp.Height, vp.MinZ, vp.MaxZ);
        unsigned diffRT = 0, diffDS = 0;
        for (DeferredDraw& d : g_deferred) { diffRT += d.rt != f.rt; diffDS += d.ds != f.ds; }
        logf("  draws on another render target than the first: %u, on another depth buffer: %u", diffRT, diffDS);
    }
    for (DeferredDraw& d : g_deferred) {
        d.sb->Apply();
        if (logIt && &d == &g_deferred[0]) {
            DWORD rs[6]; DWORD fvf = 0; IDirect3DVertexShader9* vs = 0;
            for (int k = 0; k < 6; k++) d9->GetRenderState(kDeferRS[k], &rs[k]);
            d9->GetFVF(&fvf); d9->GetVertexShader(&vs);
            D3DMATRIX pr; d9->GetTransform(D3DTS_PROJECTION, &pr);
            logf("  first draw: zenable %lu/%lu zfunc %lu/%lu zwrite %lu/%lu bias %08lx/%08lx slope %08lx/%08lx cull %lu/%lu fvf %lx/%lx vs %p/%p proj m22 %g/%g (recorded/after state block)",
                d.rs[0], rs[0], d.rs[1], rs[1], d.rs[2], rs[2], d.rs[3], rs[3], d.rs[4], rs[4], d.rs[5], rs[5],
                d.fvf, fvf, d.vs, vs, d.xf[2]._33, pr._33);
            if (vs) vs->Release();
        }
        d9->SetRenderTarget(0, d.rt);
        d9->SetDepthStencilSurface(d.ds);
        o_SetVP(dev, (const Viewport*)&d.vp);
        for (int k = 0; k < 3; k++) o_SetTransform(dev, kDeferXF[k], &d.xf[k]);
        for (int k = 0; k < 6; k++) o_SetRS(dev, kDeferRS[k], d.rs[k]);
        if (d.vs) { o_SetVS(dev, d.vs); o_SetVSConstF(dev, 0, &d.vsc[0][0], 96); }
        else { o_SetVS(dev, 0); d9->SetFVF(d.fvf); }
        switch (d.kind) {
        case 0: o_Draw(dev, d.t, d.a, d.n); break;
        case 1: o_DrawIdx(dev, d.t, d.base, d.a, d.b, d.c, d.n); break;
        case 2: o_DrawUP(dev, d.t, d.n, d.verts.data(), d.stride); break;
        case 3: o_DrawIdxUP(dev, d.t, d.a, d.b, d.n, d.idx.data(), d.ifmt, d.verts.data(), d.stride); break;
        }
        releaseDeferred(d);
    }
    g_deferred.clear();
    if (nowRT) { d9->SetRenderTarget(0, nowRT); nowRT->Release(); }
    d9->SetDepthStencilSurface(nowDS);
    if (nowDS) nowDS->Release();
    if (now) { now->Apply(); now->Release(); }
    if (++g_deferredFrames % 1800 == 1)
        logf("shadows drawn last: by kind draw %u, indexed %u, UP %u, indexed UP %u (running totals)",
            g_deferredKinds[0], g_deferredKinds[1], g_deferredKinds[2], g_deferredKinds[3]);
}

// Frees deferred shadows without drawing them (Reset, or a frame that never reached its scene end).
static void dropShadows() {
    for (DeferredDraw& d : g_deferred) releaseDeferred(d);
    g_deferred.clear();
}
