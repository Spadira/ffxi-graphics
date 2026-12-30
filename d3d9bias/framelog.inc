// Frame structure log: create an empty file d3d9_framelog in the game folder (or the log folder) while
// the game runs, and the next 2 frames are logged in order: render target and depth buffer switches,
// clears, StretchRects, render-target textures bound for sampling, and how many draws (and how many
// with a perspective projection) happened between those events. Render targets, depth surfaces and
// render-target textures are also logged when created (first 60). Used to find where FFXI draws its
// 3D scene, which AO and post-processing need.
// The hooks here do more than log: SetRenderTarget is where the end of the 3D scene is caught (AO and
// post run there), CreateDepthStencilSurface makes the game's depth readable, and StretchRect / SetRT
// feed the glow log and the readback dedupe.
static volatile LONG g_flArm;  // set by the settings thread when it finds d3d9_framelog
static int g_flLeft, g_flCreated;  // frames still to log; creation lines written so far (max 60)
static unsigned g_flDraws, g_flPersp;  // draws (and perspective draws) since the last logged event
static void* g_flBack;  // the back buffer, to mark it in the log (pointer only, not held)
typedef HRESULT(STDMETHODCALLTYPE* SetRT_t)(void*, DWORD, IDirect3DSurface9*);
typedef HRESULT(STDMETHODCALLTYPE* StretchRect_t)(void*, IDirect3DSurface9*, const RECT*, IDirect3DSurface9*, const RECT*, D3DTEXTUREFILTERTYPE);
typedef HRESULT(STDMETHODCALLTYPE* CreateSurf_t)(void*, UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE, DWORD, BOOL, IDirect3DSurface9**, HANDLE*);
static SetRT_t o_SetRT;
// Scene end: FFXI draws its 3D scene into its own render target (with its own depth surface), then
// switches to the back buffer, draws that target onto it as one quad and draws the UI on top. AO and
// post-processing run on the scene target at that switch. g_sceneOffscreen: a perspective draw went to
// a render target other than the back buffer this frame.
static bool g_aoDone, g_sceneOffscreen, g_rtIsBack = true;
static unsigned g_rtGen;  // bumped whenever render target 0 is set (glowfix.inc)
static UINT g_rtW, g_rtH;  // size of render target 0 (scene camera capture ignores small passes: shadows, reflections)
static bool g_aoOn;
static void scenePost(IDirect3DDevice9* dev);  // post.inc
static StretchRect_t o_StretchRect;
static CreateSurf_t o_CreateRTS, o_CreateDSS;

// One surface for the log: pointer, size, format, usage, multisampling.
static const char* flDesc(IDirect3DSurface9* s, char* buf, size_t n) {
    if (!s) { strcpy_s(buf, n, "none"); return buf; }
    D3DSURFACE_DESC d; s->GetDesc(&d);
    sprintf_s(buf, n, "%p %ux%u fmt %d usage 0x%lx ms %d%s", (void*)s, d.Width, d.Height, (int)d.Format, d.Usage, (int)d.MultiSampleType,
        s == g_flBack ? " [back buffer]" : "");
    return buf;
}

// One logged event, with the draws counted since the previous one.
static void flEvent(const char* fmt, ...) {
    char msg[512];
    va_list a; va_start(a, fmt); vsprintf_s(msg, fmt, a); va_end(a);
    logf("  frame log: (%u draws, %u perspective) %s", g_flDraws, g_flPersp, msg);
    g_flDraws = g_flPersp = 0;
}

// Every draw; only counts while a log is running.
static void flDraw() {
    if (g_flLeft <= 0) return;
    g_flDraws++;
    if (g_projPersp) g_flPersp++;
}

// Present ends a logged frame, and starts the log when armed. The back buffer is looked up at the start
// so it can be recognised in the lines that follow.
static void flPresent(IDirect3DDevice9* dev) {
    if (g_flLeft > 0) {
        flEvent("Present");
        if (--g_flLeft == 0) logf("frame log end");
    }
    if (g_flArm) {
        InterlockedExchange(&g_flArm, 0);
        IDirect3DSurface9* bb = 0;
        if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) { g_flBack = bb; bb->Release(); }
        g_flLeft = 2; g_flDraws = g_flPersp = 0;
        IDirect3DSurface9* rt = 0, * ds = 0;
        dev->GetRenderTarget(0, &rt); dev->GetDepthStencilSurface(&ds);
        char b1[160], b2[160];
        logf("frame log start: render target %s, depth %s", flDesc(rt, b1, sizeof(b1)), flDesc(ds, b2, sizeof(b2)));
        if (rt) rt->Release();
        if (ds) ds->Release();
    }
}

// The device hooks call these; each logs one event, and only while a log runs.
static void flSetDS(IDirect3DSurface9* s) {
    if (g_flLeft <= 0) return;
    char b[160]; flEvent("SetDepthStencil %s", flDesc(s, b, sizeof(b)));
}

static void flClear(DWORD flags, D3DCOLOR c) {
    if (g_flLeft <= 0) return;
    flEvent("Clear flags 0x%lx colour %08lx", flags, c);
}

// Only render-target and depth textures: those are a pass reading what an earlier pass drew.
static void flSetTex(DWORD stage, IDirect3DBaseTexture9* tex) {
    if (g_flLeft <= 0 || !tex || tex->GetType() != D3DRTYPE_TEXTURE) return;
    D3DSURFACE_DESC d;
    if (FAILED(((IDirect3DTexture9*)tex)->GetLevelDesc(0, &d)) || !(d.Usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL))) return;
    flEvent("SetTexture stage %lu = render-target texture %p %ux%u fmt %d", stage, (void*)tex, d.Width, d.Height, (int)d.Format);
}

// From h_CreateTex (perf.inc).
static void flCreatedTex(UINT w, UINT h, DWORD usage, D3DFORMAT f, void* tex) {
    if (!(usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) || g_flCreated++ >= 60) return;
    logf("created %s texture %p %ux%u fmt %d", usage & D3DUSAGE_DEPTHSTENCIL ? "depth" : "render-target", tex, w, h, (int)f);
}

// SetRenderTarget. For target 0 this is the scene-end check: going back to the back buffer from an
// offscreen target, after perspective draws went offscreen this frame and before AO/post ran, means the
// 3D scene is done, so scenePost runs here while the scene target is still bound. Target 0's size and
// whether it is the back buffer are kept for the glow log and the scene camera capture.
static HRESULT STDMETHODCALLTYPE h_SetRT(void* dev, DWORD i, IDirect3DSurface9* s) {
    dupSetRT(i, s);
    if (g_flLeft > 0) { char b[160]; flEvent("SetRenderTarget %lu %s", i, flDesc(s, b, sizeof(b))); }
    if (i == 0) {
        IDirect3DSurface9* bb = 0;
        bool back = false;
        if (s && SUCCEEDED(((IDirect3DDevice9*)dev)->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) { back = s == bb; bb->Release(); }
        if (back && !g_rtIsBack && g_sceneOffscreen && !g_aoDone) scenePost((IDirect3DDevice9*)dev);  // runs on the scene target
        g_rtIsBack = back;
        D3DSURFACE_DESC d = {};
        if (s) s->GetDesc(&d);
        g_rtW = d.Width; g_rtH = d.Height; g_rtGen++;
        glSetRT(d.Width, d.Height, back);
    }
    return o_SetRT(dev, i, s);
}
// StretchRect: logged, and seen by the glow log and the readback dedupe.
static HRESULT STDMETHODCALLTYPE h_StretchRect(void* dev, IDirect3DSurface9* s, const RECT* sr, IDirect3DSurface9* d, const RECT* dr, D3DTEXTUREFILTERTYPE f) {
    if (g_flLeft > 0) { char b1[160], b2[160]; flEvent("StretchRect %s -> %s", flDesc(s, b1, sizeof(b1)), flDesc(d, b2, sizeof(b2))); }
    glStretch(s, d);
    dupStretch(s, sr, d, dr, f);
    return o_StretchRect(dev, s, sr, d, dr, f);
}
// CreateRenderTarget: only logged.
static HRESULT STDMETHODCALLTYPE h_CreateRTS(void* dev, UINT w, UINT h, D3DFORMAT f, D3DMULTISAMPLE_TYPE ms, DWORD q, BOOL lock, IDirect3DSurface9** out, HANDLE* sh) {
    HRESULT hr = o_CreateRTS(dev, w, h, f, ms, q, lock, out, sh);
    if (SUCCEEDED(hr) && g_flCreated++ < 60) logf("created render target %p %ux%u fmt %d ms %d", out ? (void*)*out : 0, w, h, (int)f, (int)ms);
    return hr;
}
// The game's own full-size depth surfaces are created as readable INTZ textures (level 0 is
// handed to the game; it keeps the texture alive). AO and TAA sample whichever one is bound at scene end.
// Anything else (multisampled, small, other formats, or INTZ creation failing) goes through unchanged.
static HRESULT STDMETHODCALLTYPE h_CreateDSS(void* dev, UINT w, UINT h, D3DFORMAT f, D3DMULTISAMPLE_TYPE ms, DWORD q, BOOL discard, IDirect3DSurface9** out, HANDLE* sh) {
    if (out && ms == D3DMULTISAMPLE_NONE && w >= 640 && h >= 400 && (f == D3DFMT_D24S8 || f == D3DFMT_D24X8)) {
        IDirect3DTexture9* tex = 0;
        if (SUCCEEDED(((IDirect3DDevice9*)dev)->CreateTexture(w, h, 1, D3DUSAGE_DEPTHSTENCIL, (D3DFORMAT)MAKEFOURCC('I', 'N', 'T', 'Z'), D3DPOOL_DEFAULT, &tex, 0)) && tex) {
            HRESULT hr = tex->GetSurfaceLevel(0, out);
            tex->Release();
            if (SUCCEEDED(hr)) { logf("depth surface %ux%u fmt %d created as a readable INTZ texture (%p)", w, h, (int)f, (void*)*out); return D3D_OK; }
        }
    }
    HRESULT hr = o_CreateDSS(dev, w, h, f, ms, q, discard, out, sh);
    if (SUCCEEDED(hr) && g_flCreated++ < 60) logf("created depth surface %p %ux%u fmt %d ms %d", out ? (void*)*out : 0, w, h, (int)f, (int)ms);
    return hr;
}

// SetStreamSource is hooked for TAA (taa.inc); SetIndices only records the bound index buffer for fgmv.inc.
typedef HRESULT(STDMETHODCALLTYPE* SetStream_t)(void*, UINT, IDirect3DVertexBuffer9*, UINT, UINT);
static SetStream_t o_SetStream;
static HRESULT STDMETHODCALLTYPE h_SetStream(void* dev, UINT n, IDirect3DVertexBuffer9* vb, UINT off, UINT stride);  // taa.inc

typedef HRESULT(STDMETHODCALLTYPE* SetIdx_t)(void*, IDirect3DIndexBuffer9*);
static SetIdx_t o_SetIdx;
static HRESULT STDMETHODCALLTYPE h_SetIdx(void* dev, IDirect3DIndexBuffer9* ib) { g_mvIB = ib; return o_SetIdx(dev, ib); }

// Device vtable slots: 104 SetIndices, 100 SetStreamSource, 28 CreateRenderTarget, 29 CreateDepthStencilSurface,
// 34 StretchRect, 37 SetRenderTarget. This runs after perfInstall, so o_StretchRect is perf.inc's timed copy
// hook: our own StretchRects through it (screen blink, rbshot) are timed too.
static void flInstall(void** vt) {
    o_SetIdx = (SetIdx_t)vt[104]; patch(&vt[104], (void*)h_SetIdx);
    o_SetStream = (SetStream_t)vt[100]; patch(&vt[100], (void*)h_SetStream);
    o_CreateRTS = (CreateSurf_t)vt[28]; patch(&vt[28], (void*)h_CreateRTS);
    o_CreateDSS = (CreateSurf_t)vt[29]; patch(&vt[29], (void*)h_CreateDSS);
    o_StretchRect = (StretchRect_t)vt[34]; patch(&vt[34], (void*)h_StretchRect);
    o_SetRT = (SetRT_t)vt[37]; patch(&vt[37], (void*)h_SetRT);
}
