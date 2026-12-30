// Device lifecycle: CreateDevice (where every hook is installed), Reset, Present (the per-frame work),
// frame statistics, the window title helpers, and the D3D9 entry point with its RenderDoc and DXVK-bridge
// side jobs.


static HWND g_gameWnd;  // the game's window (its title is the character name under Windower)

// The game window's title (the character name under Windower); "" if unknown.
static void windowTitle(char* out, size_t n) {
    WCHAR wt[64] = L"";
    HWND w = g_dxgiWnd ? g_dxgiWnd : g_gameWnd;
    out[0] = 0;
    // InternalGetWindowText reads the title directly; GetWindowText would wait on the game's message loop
    if (w && InternalGetWindowText(w, wt, 64) && wt[0]) WideCharToMultiByte(CP_ACP, 0, wt, -1, out, (int)n, 0, 0);
}

// Per-character control file: %LOCALAPPDATA%\FFXIChain\<base>_<character>.txt, so two game instances can be
// triggered separately. Returns false if the character is unknown or the file does not exist.
static bool characterControl(const char* base, char* path) {
    char title[64];
    windowTitle(title, sizeof(title));
    DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", path, MAX_PATH);
    if (!title[0] || !n || n > MAX_PATH - 100) return false;
    sprintf_s(path + n, MAX_PATH - n, "\\FFXIChain\\%s_%s.txt", base, title);
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

// Cutscene speed-up: Windower's FastCS addon (patched) writes %LOCALAPPDATA%\FFXIChain\framelimit_<character>.txt
// holding a frame limit while it uncaps the game; the instance whose window title is that character uses it
// instead of [Chain] FrameLimit until the file is gone. Returns -1 when there is no override.
static int frameLimitOverride() {
    char title[64] = "", path[MAX_PATH];
    WCHAR wt[64] = L"";
    HWND w = g_dxgiWnd ? g_dxgiWnd : g_gameWnd;
    // InternalGetWindowText reads the title directly; GetWindowText would wait on the game's message loop
    if (!w || !InternalGetWindowText(w, wt, 64) || !wt[0]) return -1;
    WideCharToMultiByte(CP_ACP, 0, wt, -1, title, sizeof(title), 0, 0);
    DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", path, MAX_PATH);
    if (!n || n > MAX_PATH - 80) return -1;
    sprintf_s(path + n, MAX_PATH - n, "\\FFXIChain\\framelimit_%s.txt", title);
    FILE* f = _fsopen(path, "r", _SH_DENYNO);
    if (!f) return -1;
    int v = -1;
    if (fscanf_s(f, "%d", &v) != 1) v = -1;
    fclose(f);
    return v;
}

// Frame timing, for comparing backends: every 30 s the log gets the frame rate, the average frame
// time, the frame time the slowest 1% of frames exceeded, and draws per frame.
static LARGE_INTEGER g_lastPresent, g_qpcFreq;
static std::vector<float> g_frameMs;
static DWORD g_frameStatsTime;

static void frameStats() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!g_qpcFreq.QuadPart) QueryPerformanceFrequency(&g_qpcFreq);
    if (g_lastPresent.QuadPart) g_frameMs.push_back((float)((now.QuadPart - g_lastPresent.QuadPart) * 1000.0 / g_qpcFreq.QuadPart));
    g_lastPresent = now;
    if (g_spikesOn && !g_frameMs.empty()) {
        // a frame much slower than the recent typical one, with what happened in it
        static float typical = 0; static double lastSpike; static unsigned logged; static DWORD window; static LONG waitsBase;
        float ms = g_frameMs.back();
        double tnow = now.QuadPart * 1000.0 / g_qpcFreq.QuadPart;
        DWORD tick = GetTickCount();
        if (tick - window > 30000) { window = tick; logged = 0; }
        if (typical > 0 && ms > typical * 1.6f && ms > typical + 6 && logged < 40) {
            logged++;
            logf("slow frame %.1f ms (typical %.1f), %.1f s after the previous one: %u draws, %u textures created (largest %u), %u vertex / %u index buffers created, %ld readbacks waited, %u surface locks took %.1f ms",
                ms, typical, lastSpike > 0 ? (tnow - lastSpike) / 1000.0 : 0.0, g_frameDraws, g_spkTex, g_spkTexSide, g_spkVB, g_spkIB, g_asyncFallbacks - waitsBase, g_spkLocks, g_spkLockMs);
            lastSpike = tnow;
        }
        typical = typical > 0 ? typical * 0.95f + (ms < typical * 3 ? ms : typical * 3) * 0.05f : ms;
        g_spkTex = g_spkTexSide = g_spkVB = g_spkIB = g_spkLocks = 0; g_spkLockMs = 0; waitsBase = g_asyncFallbacks;
    }
    g_statDraws += g_frameDraws; g_frameDraws = 0;
    DWORD t = GetTickCount();
    if (!g_frameStatsTime) g_frameStatsTime = t;
    if (t - g_frameStatsTime < 30000 || g_frameMs.empty()) return;
    double sum = 0;
    for (float ms : g_frameMs) sum += ms;
    std::vector<float> sorted(g_frameMs);
    std::sort(sorted.begin(), sorted.end());
    float worst1 = sorted[(size_t)(sorted.size() * 0.99)];
    size_t frames = g_frameMs.size();
    logf("frames (%s): %.1f fps, %.2f ms average, slowest 1%% over %.2f ms, %u draws per frame", g_backend,
        frames * 1000.0 / sum, sum / frames, worst1, (unsigned)(g_statDraws / frames));
    g_frameMs.clear(); g_statDraws = 0; g_frameStatsTime = t;
}

// Reset: everything in D3DPOOL_DEFAULT has to go first (ours too), the DXGI presenter swaps in its
// hidden window again, and the readable depth is rebuilt afterwards.
static HRESULT STDMETHODCALLTYPE h_Reset(void* dev, D3DPRESENT_PARAMETERS* pp) {
    dropShadows();
    g_nmBoundValid = false; g_curTex1 = 0;  // Reset unbinds every stage
    memset(g_slotSent, 0, sizeof(g_slotSent)); g_glowPickAt[0] = 1e30f;  // Reset clears the device's lights
    bool had = g_depthTex != 0;
    if (had) { o_SetDS(dev, g_gameDS); depthRelease(); }
    aoRelease();
    postRelease();
    gfRelease();
    fsRelease();
    D3DPRESENT_PARAMETERS ppc = {};
    bool redirected = false;
    if (g_dxgiOn) dxgiBeforeReset();
    if (pp && g_dxgiOn) { ppc = *pp; redirected = dxgiRedirect(&ppc, 0) != 0 && ppc.hDeviceWindow == g_dxgiHidden; }
    HRESULT hr = o_Reset(dev, redirected ? &ppc : pp);
    if (redirected) { HWND real = pp->hDeviceWindow; *pp = ppc; pp->hDeviceWindow = real; dxgiAfterReset((IDirect3DDevice9*)dev, hr); }
    logf("Reset hr=0x%08lx", hr);
    if (SUCCEEDED(hr)) mfSamplerReset();
    if (SUCCEEDED(hr) && had) depthCreate((IDirect3DDevice9*)dev);
    return hr;
}

// Present: the end of the game's frame. Logs and per-frame bookkeeping first, then the lamp picks for the
// next frame, the deferred shadows, AO / post if the scene went straight to the back buffer, the depth view,
// the frame limiter, and the real present (ours via DXGI, or the backend's).
static HRESULT STDMETHODCALLTYPE h_Present(void* dev, const RECT* a, const RECT* b, HWND w, const RGNDATA* r) {
    flPresent((IDirect3DDevice9*)dev);
    glPresent((IDirect3DDevice9*)dev);
    rbsPresent((IDirect3DDevice9*)dev);
    dupPresent();
    ffLampPresent();
    g_presentThread = GetCurrentThreadId();
    rbListFrame();
    g_frameCounter++;
    {
        static DWORD t;
        DWORD now = GetTickCount();
        if (now - t > 30000 && (g_asyncHits || g_asyncFallbacks)) {
            t = now;
            logf("asynchronous readback: %ld render-target locks answered from 2 frames earlier, %ld waited (no exact repeat: camera or objects moved)", g_asyncHits, g_asyncFallbacks);
            logf("  followed by the shared movement: %ld; late answers found wrong 2 frames later: %ld (those tests are read directly for a minute)", g_asyncPredicted, g_asyncWrongFollow); g_asyncPredicted = g_asyncWrongFollow = 0;
            logf("  waited because: %ld no earlier test of that shape, %ld moved beyond the tolerance, %ld two candidates equally near, %ld flickering (read directly), %ld copy not queued", g_asyncWhy[0], g_asyncWhy[1], g_asyncWhy[2], g_asyncWhy[3], g_asyncWhy[4]);
            memset(g_asyncWhy, 0, sizeof(g_asyncWhy));
            g_asyncHits = g_asyncFallbacks = 0;
        }
    }
    if (g_listPrims == LIST_ALL) g_listAllFrames++;
    lightsFrame(dev);
    relFrame((IDirect3DDevice9*)dev);
    texInvLog();
    mipCheckLog();
    mipFixLog();
    if (!g_deferred.empty() && SUCCEEDED(((IDirect3DDevice9*)dev)->BeginScene())) {
        flushShadows(dev, "present");
        ((IDirect3DDevice9*)dev)->EndScene();
    }
    dropShadows();
    if (!g_aoDone && g_frame3D && !g_depthFrozen && !g_sceneOffscreen) scenePost((IDirect3DDevice9*)dev);  // 3D drawn straight to the back buffer
    depthPresent((IDirect3DDevice9*)dev);
    double tp = g_perfOn ? perfNow() : 0;
    frameLimitWait();
    HRESULT hr = g_dxgiOn ? dxgiPresent(dev, a, b, w, r) : o_Present(dev, a, b, g_dxgiFallback && !w ? g_dxgiWnd : w, r);
    if (g_perfOn) perfAdd("Present (waits for the GPU / vsync / frame limit)", perfNow() - tp);
    perfFrame();
    sbFrame();
    gfFrame();
    taaNextFrame(dev, (SetTransform_t2)o_SetTransform);
    depthFrameEnd((IDirect3DDevice9*)dev);
    frameStats();
    return hr;
}

// The device: hooks are installed once, on the first device, straight into its vtable (every later
// device of the same class shares it). The DXGI presenter swaps in a hidden window for the backend.
static HRESULT STDMETHODCALLTYPE h_CreateDevice(void* d3d, UINT a, UINT t, HWND w, DWORD f, void* pp, void** out) {
    if (pp) g_gameWnd = ((D3DPRESENT_PARAMETERS*)pp)->hDeviceWindow ? ((D3DPRESENT_PARAMETERS*)pp)->hDeviceWindow : w;
    // DXGI presenter: the backend gets a hidden window; the game's parameters come back unchanged otherwise.
    D3DPRESENT_PARAMETERS ppc = {};
    HWND focus = w;
    if (pp) { ppc = *(D3DPRESENT_PARAMETERS*)pp; focus = dxgiRedirect(&ppc, w); }
    HRESULT hr = o_CreateDevice(d3d, a, t, focus, f, pp ? (void*)&ppc : pp, out);
    if (pp && focus != w) {
        HWND real = ((D3DPRESENT_PARAMETERS*)pp)->hDeviceWindow;
        *(D3DPRESENT_PARAMETERS*)pp = ppc;
        ((D3DPRESENT_PARAMETERS*)pp)->hDeviceWindow = real;
        if (SUCCEEDED(hr) && out && *out) dxgiCreate((IDirect3DDevice9*)*out);
    }
    logf("CreateDevice hr=0x%08lx", hr);
    if (SUCCEEDED(hr)) relNewDevice();
    if (SUCCEEDED(hr) && out && *out && !o_SetRS) {
        void** vt = *(void***)*out;
        traceInstall(vt, pp, f);
        ffInit();
        o_SetFVF = (SetFVF_t)vt[89];
        patch(&vt[89], (void*)h_SetFVF);
        o_SetDecl = (SetDecl_t)vt[87];
        patch(&vt[87], (void*)h_SetDecl);
        o_SetRS = (SetRS_t)vt[IDX_SETRENDERSTATE];
        patch(&vt[IDX_SETRENDERSTATE], (void*)h_SetRS);
        o_SetVP = (SetVP_t)vt[IDX_SETVIEWPORT];
        patch(&vt[IDX_SETVIEWPORT], (void*)h_SetVP);
        perfInstall(vt);
        readbackInstall((IDirect3DDevice9*)*out);
        flInstall(vt);
        o_CreateSB = (CreateSB_t)vt[59];
        patch(&vt[59], (void*)h_CreateSB);
        o_EndSB = (EndSB_t)vt[61];
        patch(&vt[61], (void*)h_EndSB);
        o_SetMaterial = (SetMaterial_t)vt[49];
        patch(&vt[49], (void*)h_SetMaterial);
        o_SetLight = (SetLight_t)vt[IDX_SETLIGHT];
        patch(&vt[IDX_SETLIGHT], (void*)h_SetLight);
        o_LightEnable = (LightEnable_t)vt[IDX_LIGHTENABLE];
        patch(&vt[IDX_LIGHTENABLE], (void*)h_LightEnable);
        o_SetTransform = (SetTransform_t)vt[IDX_SETTRANSFORM];
        patch(&vt[IDX_SETTRANSFORM], (void*)h_SetTransform);
        o_Present = (Present_t)vt[IDX_PRESENT];
        patch(&vt[IDX_PRESENT], (void*)h_Present);
        o_Clear = (Clear_t)vt[IDX_CLEAR];
        patch(&vt[IDX_CLEAR], (void*)h_Clear);
        o_Reset = (Reset_t)vt[IDX_RESET];
        patch(&vt[IDX_RESET], (void*)h_Reset);
        o_SetDS = (SetDS_t)vt[IDX_SETDS];  // AO and post restore the depth surface through these
        patch(&vt[IDX_SETDS], (void*)h_SetDS);
        o_GetDS = (GetDS_t)vt[IDX_GETDS];
        patch(&vt[IDX_GETDS], (void*)h_GetDS);
        if (g_depthTest) {
            const char* names[] = { "INTZ", "DF24", "DF16", "RAWZ" };
            for (const char* nm : names) {
                D3DFORMAT fmt = (D3DFORMAT)MAKEFOURCC(nm[0], nm[1], nm[2], nm[3]);
                HRESULT ok = ((IDirect3D9*)d3d)->CheckDeviceFormat(a, (D3DDEVTYPE)t, D3DFMT_X8R8G8B8, D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_TEXTURE, fmt);
                logf("depth test: readable depth format %s %s", nm, SUCCEEDED(ok) ? "supported" : "not supported");
                char want[8] = "INTZ";
                if (g_ini[0]) GetPrivateProfileStringA("Debug", "DepthFormat", "INTZ", want, sizeof(want), g_ini);
                if (SUCCEEDED(ok) && !_stricmp(want, nm)) g_depthFmt = fmt;
            }
            logf("depth test: using format %.4s", g_depthFmt == D3DFMT_UNKNOWN ? "none" : (const char*)&g_depthFmt);


            depthCreate((IDirect3DDevice9*)*out);
        }
        D3DCAPS9 caps = {};
        if (SUCCEEDED(((IDirect3DDevice9*)*out)->GetDeviceCaps(&caps)) && caps.MaxActiveLights)
            g_maxLights = caps.MaxActiveLights > 16 ? 16 : caps.MaxActiveLights;
        logf("device allows %lu active lights (using %lu)", caps.MaxActiveLights, g_maxLights);
        o_CreatePS = (CreateShader_t)vt[IDX_CREATEPS];
        patch(&vt[IDX_CREATEPS], (void*)h_CreatePS);
        o_CreateVS = (CreateShader_t)vt[IDX_CREATEVS];
        patch(&vt[IDX_CREATEVS], (void*)h_CreateVS);
        o_SetPS = (SetShader_t)vt[IDX_SETPS];
        patch(&vt[IDX_SETPS], (void*)h_SetPS);
        o_SetVS = (SetShader_t)vt[IDX_SETVS];
        patch(&vt[IDX_SETVS], (void*)h_SetVS);
        o_SetPSConstF = (SetConstF_t)vt[IDX_SETPSCONSTF];
        patch(&vt[IDX_SETPSCONSTF], (void*)h_SetPSConstF);
        o_SetVSConstF = (SetConstF_t)vt[IDX_SETVSCONSTF];
        patch(&vt[IDX_SETVSCONSTF], (void*)h_SetVSConstF);
        o_SetTSS = (SetTSS_t)vt[IDX_SETTEXTURESTAGESTATE];
        patch(&vt[IDX_SETTEXTURESTAGESTATE], (void*)h_SetTSS);
        o_SetSS = (SetSS_t)vt[69];  // IDirect3DDevice9::SetSamplerState (both D3D8 front ends turn the mip stage states into it)
        patch(&vt[69], (void*)h_SetSS);
        o_SetTex = (SetTex_t)vt[IDX_SETTEXTURE];
        patch(&vt[IDX_SETTEXTURE], (void*)h_SetTex);
        o_Draw = (Draw_t)vt[IDX_DRAW];
        patch(&vt[IDX_DRAW], (void*)h_Draw);
        o_DrawIdx = (DrawIdx_t)vt[IDX_DRAWINDEXED];
        patch(&vt[IDX_DRAWINDEXED], (void*)h_DrawIdx);
        o_DrawUP = (DrawUP_t)vt[IDX_DRAWUP];
        patch(&vt[IDX_DRAWUP], (void*)h_DrawUP);
        o_DrawIdxUP = (DrawIdxUP_t)vt[IDX_DRAWINDEXEDUP];
        patch(&vt[IDX_DRAWINDEXEDUP], (void*)h_DrawIdxUP);
        logf("device hooked (render states, viewport, lights, texture stages, textures, draws)");
        sbInstall(vt);  // last, over every other hook
    }
    return hr;
}

// d3d9_renderdoc (checked at startup): load RenderDoc before DXVK creates its Vulkan instance,
// so frames can be captured on demand by creating d3d9_capture (holds the frame count).
static void loadRenderDoc() {
    char path[MAX_PATH]; controlPath(path, "d3d9_renderdoc");
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) return;
    HMODULE rd = LoadLibraryA("C:\\Program Files\\RenderDoc\\x86\\renderdoc.dll");
    pRENDERDOC_GetAPI getApi = rd ? (pRENDERDOC_GetAPI)GetProcAddress(rd, "RENDERDOC_GetAPI") : 0;
    if (getApi && getApi(eRENDERDOC_API_Version_1_1_2, (void**)&g_rdoc) == 1) {
        sprintf_s(path, "%scaptures\\ffxi", g_dir);
        g_rdoc->SetCaptureFilePathTemplate(path);
        g_rdoc->SetCaptureKeys(0, 0);  // keep PrintScreen/F12 for the game
        g_rdoc->MaskOverlayBits(eRENDERDOC_Overlay_None, eRENDERDOC_Overlay_None);
    }
    logf("RenderDoc: module %p, api %p", rd, g_rdoc);
}


extern "C" void ffxichainLog(const char* msg) { logf("%s", msg); }  // for the loader (merged.cpp)

// DXVK's D3D8 front end asks the D3D9 interface for DXVK's legacy bridge and sets "D3D8 compatibility" on it,
// which (among small behaviour changes) makes the device reject vertex shaders above 1.1 and pixel shaders
// above 1.4 - every shader this add-on adds. The bridge's SetD3DCompatibility is made a no-op, so the device
// keeps the D3D9 rules d3d8to9 always ran with. DXVK is built with GCC: the bridge's methods are thiscall,
// matched here by fastcall with an unused EDX parameter (this in ECX, the argument on the stack).
static const GUID IID_DxvkLegacyInterfaceBridge = { 0xD3D0D3D9, 0xA407, 0x773E, { 0x18, 0xE9, 0xCA, 0xFE, 0xBE, 0xEF, 0x30, 0x00 } };
typedef HRESULT(STDMETHODCALLTYPE* QI_t)(void*, REFIID, void**);
static QI_t o_D3D9QI;
static bool g_bridgePatched;
// Our stand-in for the bridge's SetD3DCompatibility: says once that it was skipped, does nothing.
static void __fastcall h_SetD3DCompatibility(void* self, void* edx, int level) {
    static bool told;
    if (!told) { told = true; logf("D3D8 front end: kept the D3D9 rules (D3D8 compatibility level %d not applied: it would reject the add-on's shaders)", level); }
}
// Watches the D3D9 interface's QueryInterface for the bridge and patches it the first time it is handed out.
static HRESULT STDMETHODCALLTYPE h_D3D9QI(void* self, REFIID riid, void** out) {
    HRESULT hr = o_D3D9QI(self, riid, out);
    if (SUCCEEDED(hr) && out && *out && !g_bridgePatched && IsEqualGUID(riid, IID_DxvkLegacyInterfaceBridge)) {
        void** vt = *(void***)*out;  // IUnknown (0-2), SetD3DCompatibility (3), GetConfig (4)
        patch(&vt[3], (void*)h_SetD3DCompatibility);
        g_bridgePatched = true;
    }
    return hr;
}

// The D3D9 entry point d3d8to9 (or DXVK's D3D8 front end, via its patched import) calls: forwards to the
// backend and hooks CreateDevice and QueryInterface on the interface it returns.
extern "C" IDirect3D9* WINAPI Direct3DCreate9(UINT sdk) {
    static bool rdocTried;
    gfInstall();
    if (!rdocTried) { rdocTried = true; loadRenderDoc(); }
    Create9_t real = g_real ? (Create9_t)GetProcAddress(g_real, "Direct3DCreate9") : 0;
    IDirect3D9* d3d = real ? (IDirect3D9*)real(sdk) : 0;
    if (d3d && !o_CreateDevice) {
        void** vt = *(void***)d3d;
        o_CreateDevice = (CreateDevice_t)vt[IDX_CREATEDEVICE];
        patch(&vt[IDX_CREATEDEVICE], (void*)h_CreateDevice);
        o_D3D9QI = (QI_t)vt[0];
        patch(&vt[0], (void*)h_D3D9QI);
    }
    return d3d;
}
