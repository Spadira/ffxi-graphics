// Readable scene depth. [Debug] DepthTest (read at game start; AO and frame generation force it on)
// checks whether depth can be read back (INTZ depth texture) and if so swaps the device's own depth buffer
// for a readable one. With d3d9_depthview present the depth is drawn over the screen.

// Puts nothing back on the device; callers restore the game's depth surface first.
static void depthRelease() {
    if (g_depthSurf) { g_depthSurf->Release(); g_depthSurf = 0; }
    if (g_depthTex) { g_depthTex->Release(); g_depthTex = 0; }
    if (g_gameDS) { g_gameDS->Release(); g_gameDS = 0; }
}

// Swaps the device's depth buffer for a readable depth texture of the same size (INTZ etc.), so AO,
// TAA and frame generation can sample scene depth. Multisampled depth can't be swapped.
static void depthCreate(IDirect3DDevice9* dev) {
    if (!g_depthTest || g_depthFmt == D3DFMT_UNKNOWN || g_depthTex) return;
    IDirect3DSurface9* ds = 0;
    if (FAILED(o_GetDS(dev, &ds)) || !ds) { logf("depth test: the device has no depth buffer"); return; }
    D3DSURFACE_DESC d; ds->GetDesc(&d);
    HRESULT hr = d.MultiSampleType == D3DMULTISAMPLE_NONE
        ? dev->CreateTexture(d.Width, d.Height, 1, D3DUSAGE_DEPTHSTENCIL, g_depthFmt, D3DPOOL_DEFAULT, &g_depthTex, 0) : E_FAIL;
    logf("depth test: game depth buffer %ux%u, format %d, multisample %d; readable copy %s (hr 0x%08lx)",
        d.Width, d.Height, (int)d.Format, (int)d.MultiSampleType, SUCCEEDED(hr) ? "created" : "FAILED", hr);
    if (FAILED(hr) || !g_depthTex) { g_depthTex = 0; ds->Release(); return; }
    g_depthTex->GetSurfaceLevel(0, &g_depthSurf);
    g_gameDS = ds;
    o_SetDS(dev, g_depthSurf);
    if (!g_depthViewPS && FAILED(dev->CreatePixelShader((const DWORD*)g_depthview_ps, &g_depthViewPS))) g_depthViewPS = 0;
}

// Clears: logs, readback dedupe and frame log first. A depth clear ends the deferred shadows, and the
// second depth clear of a frame (FFXI's "scene done, UI next") runs AO / post on the back buffer case and
// moves the game onto its own depth buffer so the readable one keeps the scene.
static HRESULT STDMETHODCALLTYPE h_Clear(void* dev, DWORD n, const D3DRECT* r, DWORD flags, D3DCOLOR c, float z, DWORD st) {
    flClear(flags, c);
    glClear(flags, c);
    dupClear(n, r, flags, c, z, st);
    if (flags & D3DCLEAR_ZBUFFER) flushShadows(dev, "depth clear");
    if (flags & D3DCLEAR_ZBUFFER) {
        int k = ++g_zClears;
        if (g_depthTex && g_clearLogFrames > 0)
            logf("  depth clear %d: flags 0x%lx, %lu rects, %u draws since the last one", k, flags, n, g_drawsSinceClear);
        if (g_depthFreezeAt > 0 && k == g_depthFreezeAt + 1) {
            if (!g_aoDone && g_frame3D && !g_sceneOffscreen) scenePost((IDirect3DDevice9*)dev);  // the scene is done, the UI follows
            if (g_depthTex && !g_depthFrozen) { g_depthFrozen = true; o_SetDS(dev, g_gameDS); }
        }
    }
    g_drawsSinceClear = 0;
    return o_Clear(dev, n, r, flags, c, z, st);
}

// While the readable depth is active, the game binding its own depth buffer gets ours instead...
static HRESULT STDMETHODCALLTYPE h_SetDS(void* dev, IDirect3DSurface9* s) {
    flSetDS(s);
    if (g_depthSurf && s == g_gameDS && !g_depthFrozen) s = g_depthSurf;
    return o_SetDS(dev, s);
}
// ...and asking for the bound one gets its own back, so its reference counting stays right.
static HRESULT STDMETHODCALLTYPE h_GetDS(void* dev, IDirect3DSurface9** out) {
    HRESULT hr = o_GetDS(dev, out);
    if (SUCCEEDED(hr) && out && *out && *out == g_depthSurf && g_gameDS) {
        (*out)->Release();
        *out = g_gameDS; g_gameDS->AddRef();
    }
    return hr;
}
// The depth read-back probe; it hung the game under dgVoodoo, so nothing sets it any more.
static bool g_depthProbe;

// Full-target quad of the readable depth through depthview.hlsl (mode 0 = raw depth).
static void drawDepthQuad(IDirect3DDevice9* dev, float w, float h, float mode) {
    o_SetVS(dev, 0);
    o_SetPS(dev, g_depthViewPS);
    dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
    o_SetRS(dev, D3DRS_ZENABLE, FALSE); o_SetRS(dev, D3DRS_ZWRITEENABLE, FALSE);
    o_SetRS(dev, D3DRS_ALPHABLENDENABLE, FALSE); o_SetRS(dev, D3DRS_ALPHATESTENABLE, FALSE);
    o_SetRS(dev, D3DRS_CULLMODE, D3DCULL_NONE); o_SetRS(dev, D3DRS_FOGENABLE, FALSE);
    o_SetRS(dev, D3DRS_STENCILENABLE, FALSE); o_SetRS(dev, D3DRS_SCISSORTESTENABLE, FALSE);
    o_SetRS(dev, D3DRS_COLORWRITEENABLE, 0xF);
    o_SetTex(dev, 0, g_depthTex);
    dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT); dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP); dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    float c[4] = { mode, 0, 0, 0 };
    o_SetPSConstF(dev, 0, c, 1);
    D3DVIEWPORT9 vp = { 0, 0, (DWORD)w, (DWORD)h, 0.0f, 1.0f };
    o_SetVP(dev, (const Viewport*)&vp);
    float x1 = w - 0.5f, y1 = h - 0.5f;
    float quad[4][6] = { { -0.5f, -0.5f, 0, 1, 0, 0 }, { x1, -0.5f, 0, 1, 1, 0 }, { -0.5f, y1, 0, 1, 0, 1 }, { x1, y1, 0, 1, 1, 1 } };
    o_DrawUP(dev, D3DPT_TRIANGLESTRIP, 2, quad, sizeof(quad[0]));
}

// Logs an 8x8 grid of raw depth values read back from the readable depth texture.
static void probeDepth(IDirect3DDevice9* dev) {
    IDirect3DSurface9* rt = 0, * mem = 0;
    D3DFORMAT fmt = D3DFMT_R32F;
    if (FAILED(dev->CreateRenderTarget(8, 8, fmt, D3DMULTISAMPLE_NONE, 0, TRUE, &rt, 0))) {
        fmt = D3DFMT_A8R8G8B8;
        if (FAILED(dev->CreateRenderTarget(8, 8, fmt, D3DMULTISAMPLE_NONE, 0, TRUE, &rt, 0))) { logf("depth probe: no render target"); return; }
    }
    dev->CreateOffscreenPlainSurface(8, 8, fmt, D3DPOOL_SYSTEMMEM, &mem, 0);
    dev->SetRenderTarget(0, rt);
    drawDepthQuad(dev, 8, 8, 0.0f);
    D3DLOCKED_RECT lr;
    if (mem && SUCCEEDED(dev->GetRenderTargetData(rt, mem)) && SUCCEEDED(mem->LockRect(&lr, 0, D3DLOCK_READONLY))) {
        logf("depth probe (%s, 8x8 grid over the screen, raw depth):", fmt == D3DFMT_R32F ? "R32F" : "8-bit");
        for (int y = 0; y < 8; y++) {
            char line[256]; int n = 0;
            for (int x = 0; x < 8; x++) {
                float v = fmt == D3DFMT_R32F ? ((float*)((BYTE*)lr.pBits + y * lr.Pitch))[x]
                                             : (((DWORD*)((BYTE*)lr.pBits + y * lr.Pitch))[x] >> 16 & 0xFF) / 255.0f;
                n += sprintf_s(line + n, sizeof(line) - n, " %.5f", v);
            }
            logf("  %s", line);
        }
        mem->UnlockRect();
    } else logf("depth probe: read back failed");
    if (mem) mem->Release();
    rt->Release();
}

// The d3d9_depthview overlay: checks the control file every 30 frames, and while it is there draws the
// scene depth over the back buffer (its number is the contrast, default 50).
static void depthPresent(IDirect3DDevice9* dev) {
    if (!g_depthTex) return;
    if (g_depthFrames++ % 30 == 0) {
        char path[MAX_PATH]; controlPath(path, "d3d9_depthview");
        float v = 0;
        if (FILE* f = _fsopen(path, "r", _SH_DENYNO)) {
            if (fscanf_s(f, "%f", &v) != 1 || v <= 0) v = 50;
            fclose(f);
        }
        if (v != g_depthView) logf("depth view %s (contrast %g)", v > 0 ? "on" : "off", v);
        if (v > 0 && g_depthView <= 0) g_clearLogFrames = 4;
        // the read-back probe hung the game under dgVoodoo; it stays off
        g_depthView = v;
    }
    if (g_depthView <= 0 || !g_depthViewPS) return;
    IDirect3DStateBlock9* sb = 0;
    if (FAILED(dev->CreateStateBlock(D3DSBT_ALL, &sb)) || !sb) return;
    IDirect3DSurface9* oldRT = 0, * bb = 0;
    dev->GetRenderTarget(0, &oldRT);
    dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    D3DSURFACE_DESC bd = {}; if (bb) bb->GetDesc(&bd);
    if (bb && SUCCEEDED(dev->BeginScene())) {
        o_SetDS(dev, 0);
        if (g_depthProbe) { g_depthProbe = false; probeDepth(dev); }
        dev->SetRenderTarget(0, bb);
        D3DVIEWPORT9 vp = { 0, 0, bd.Width, bd.Height, 0.0f, 1.0f };
        o_SetVP(dev, (const Viewport*)&vp);
        o_SetVS(dev, 0);
        o_SetPS(dev, g_depthViewPS);
        dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
        o_SetRS(dev, D3DRS_ZENABLE, FALSE); o_SetRS(dev, D3DRS_ZWRITEENABLE, FALSE);
        o_SetRS(dev, D3DRS_ALPHABLENDENABLE, FALSE); o_SetRS(dev, D3DRS_ALPHATESTENABLE, FALSE);
        o_SetRS(dev, D3DRS_CULLMODE, D3DCULL_NONE); o_SetRS(dev, D3DRS_FOGENABLE, FALSE);
        o_SetRS(dev, D3DRS_STENCILENABLE, FALSE); o_SetRS(dev, D3DRS_SCISSORTESTENABLE, FALSE);
        o_SetRS(dev, D3DRS_COLORWRITEENABLE, 0xF);
        o_SetTex(dev, 0, g_depthTex);
        dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT); dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP); dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        float c[4] = { g_depthView, 0, 0, 0 };
        o_SetPSConstF(dev, 0, c, 1);
        float w = (float)bd.Width - 0.5f, h = (float)bd.Height - 0.5f;
        float quad[4][6] = { { -0.5f, -0.5f, 0, 1, 0, 0 }, { w, -0.5f, 0, 1, 1, 0 }, { -0.5f, h, 0, 1, 0, 1 }, { w, h, 0, 1, 1, 1 } };
        o_DrawUP(dev, D3DPT_TRIANGLESTRIP, 2, quad, sizeof(quad[0]));
        dev->EndScene();
    }
    sb->Apply(); sb->Release();
    o_SetTex(dev, 0, 0);
    sb = 0;
    if (oldRT) { dev->SetRenderTarget(0, oldRT); oldRT->Release(); }
    if (bb) bb->Release();
    o_SetDS(dev, g_depthFrozen ? g_gameDS : g_depthSurf);
}

// After the frame is shown: back onto the readable buffer for the next frame.
static void depthFrameEnd(IDirect3DDevice9* dev) {
    g_aoDone = false; g_frame3D = false; g_sceneOffscreen = false;
    if (!g_depthTex) { g_zClears = 0; return; }
    if (g_clearLogFrames > 0 && --g_clearLogFrames > 0) logf(" frame end: %d depth clears, %u draws after the last", g_zClears, g_drawsSinceClear);
    g_zClears = 0;
    if (g_depthFrozen) { g_depthFrozen = false; o_SetDS(dev, g_depthSurf); }
}
