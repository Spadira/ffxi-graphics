// Call trace ([Debug] Trace = 1 in ffxigraphics.ini, or FFXICHAIN_TRACE=1): logs every
// IDirect3DDevice9 call the add-on passes on, as distinct "method arguments" lines with counts, so
// two D3D8->D3D9 converters can be compared on the same input. Pointer arguments are logged as
// p / 0 (or a hash of what they point to where the content matters: shaders, declarations,
// materials, lights, viewports). The trace covers FFXICHAIN_TRACE_FRAMES presents (default 300)
// and is written to trace.txt next to d3d9bias.log.
static bool g_traceOn;  // read once at device creation (traceInstall), switched off when the trace ends
static int g_traceFrames = 300, g_tracePresents;
static void* g_traceOrig[119];  // the real methods behind the thunks (119 = every IDirect3DDevice9 method)
static std::map<std::string, unsigned> g_traceSeen;  // distinct call line -> count
static CRITICAL_SECTION g_traceLock;

// FNV-1a.
static DWORD fnv(const void* p, size_t n, DWORD h = 2166136261u) {
    const BYTE* b = (const BYTE*)p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
    return h;
}

// Shader bytecode ends at the 0x0000FFFF end token (capped at 64K dwords). A bad pointer hashes to 0xBADBAD
// instead of taking the game down.
static DWORD shaderHash(const DWORD* code) {
    if (!code) return 0;
    __try {
        size_t n = 0;
        while (n < 65536 && code[n] != 0x0000FFFF) n++;
        return fnv(code, (n + 1) * 4);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0xBADBAD; }
}

static DWORD safeFnv(const void* p, size_t n) {
    if (!p) return 0;
    __try { return fnv(p, n); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0xBADBAD; }
}

// Written once, when the trace ends.
static void traceDump() {
    char path[MAX_PATH]; sprintf_s(path, "%strace.txt", g_dir);
    FILE* f = _fsopen(path, "w", _SH_DENYNO);
    if (!f) return;
    for (auto& p : g_traceSeen) fprintf(f, "%s  x%u\n", p.first.c_str(), p.second);
    fclose(f);
    logf("trace written: %u distinct calls", (unsigned)g_traceSeen.size());
}

// Argument kinds per method index: d = dword, p = pointer (null or not), and special cases below.
static const char* traceArgs(int idx) {
    switch (idx) {
    case 17: return "pppp";       // Present
    case 23: return "ddddddpp";   // CreateTexture
    case 24: return "dddddddpp";  // CreateVolumeTexture
    case 25: return "dddddpp";    // CreateCubeTexture
    case 26: case 27: return "ddddpp";  // CreateVertexBuffer / CreateIndexBuffer
    case 28: case 29: return "ddddddpp";  // CreateRenderTarget / CreateDepthStencilSurface
    case 36: return "ddddpp";     // CreateOffscreenPlainSurface
    case 37: return "dp";         // SetRenderTarget
    case 39: return "p";          // SetDepthStencilSurface
    case 43: return "dpdddd";     // Clear
    case 44: return "dp";         // SetTransform
    case 47: return "V";          // SetViewport
    case 49: return "M";          // SetMaterial
    case 51: return "dL";         // SetLight
    case 53: return "dd";         // LightEnable
    case 55: return "dp";         // SetClipPlane
    case 57: return "dd";         // SetRenderState
    case 59: return "dp";         // CreateStateBlock
    case 65: return "dp";         // SetTexture
    case 67: case 69: return "ddd";  // SetTextureStageState / SetSamplerState
    case 77: return "d";          // SetSoftwareVertexProcessing
    case 81: return "ddd";        // DrawPrimitive
    case 82: return "dddddd";     // DrawIndexedPrimitive
    case 83: return "ddpd";       // DrawPrimitiveUP
    case 84: return "ddddpdpd";   // DrawIndexedPrimitiveUP
    case 86: return "Ep";         // CreateVertexDeclaration
    case 87: return "p";          // SetVertexDeclaration
    case 89: return "d";          // SetFVF
    case 91: case 106: return "Sp";  // CreateVertexShader / CreatePixelShader
    case 92: case 107: return "p";   // SetVertexShader / SetPixelShader
    case 94: case 109: return "dpd";  // Set*ShaderConstantF
    case 100: return "dpdd";      // SetStreamSource
    case 102: return "dd";        // SetStreamSourceFreq
    case 104: return "p";         // SetIndices
    default: return "";
    }
}

// Every thunk calls this before jumping on to the real method: the call's line is built from its arguments
// and counted. Method 17 is Present, which counts down the trace.
extern "C" void __cdecl traceHit(int idx, const DWORD* saved) {
    if (!g_traceOn) return;
    const DWORD* a = saved + 11;  // saved: [8 registers][flags][caller ret][this][args...]
    char key[512];
    int n = sprintf_s(key, "%3d", idx);
    const char* kinds = traceArgs(idx);
    // stop adding arguments well before the key buffer runs out
    for (int i = 0; kinds[i] && n < 440; i++) {
        DWORD v = a[i];
        switch (kinds[i]) {
        case 'd': n += sprintf_s(key + n, sizeof(key) - n, " %lx", v); break;
        case 'p': n += sprintf_s(key + n, sizeof(key) - n, v ? " p" : " 0"); break;
        case 'V': n += sprintf_s(key + n, sizeof(key) - n, " vp%08lx", safeFnv((void*)v, 24)); break;
        case 'M': n += sprintf_s(key + n, sizeof(key) - n, " mat%08lx", safeFnv((void*)v, sizeof(D3DMATERIAL9))); break;
        case 'L': n += sprintf_s(key + n, sizeof(key) - n, " light%08lx", safeFnv((void*)v, sizeof(D3DLIGHT9))); break;
        case 'S': n += sprintf_s(key + n, sizeof(key) - n, " code%08lx", shaderHash((const DWORD*)v)); break;
        case 'E': {
            const D3DVERTEXELEMENT9* e = (const D3DVERTEXELEMENT9*)v;
            for (int k = 0; e && k < 32 && e[k].Stream != 0xFF && n < 440; k++)
                n += sprintf_s(key + n, sizeof(key) - n, " [%u %u %u %u %u %u]", e[k].Stream, e[k].Offset, e[k].Type,
                    e[k].Method, e[k].Usage, e[k].UsageIndex);
            break;
        }
        }
    }
    EnterCriticalSection(&g_traceLock);
    g_traceSeen[key]++;
    if (idx == 17 && ++g_tracePresents >= g_traceFrames) { g_traceOn = false; traceDump(); }
    LeaveCriticalSection(&g_traceLock);
}

// One naked thunk per method index: save registers and flags, hand traceHit the index and a pointer to the
// saved block (the caller's arguments follow it), restore everything and tail-jump into the original, so the
// call itself goes through untouched. Generated for 0-119.
#define TRACE_THUNK(i) \
    extern "C" __declspec(naked) void traceThunk##i() { \
        __asm pushfd \
        __asm pushad \
        __asm mov eax, esp \
        __asm push eax \
        __asm push i \
        __asm call traceHit \
        __asm add esp, 8 \
        __asm popad \
        __asm popfd \
        __asm jmp dword ptr [g_traceOrig + i * 4] \
    }
#define TRACE_10(t) TRACE_THUNK(t##0) TRACE_THUNK(t##1) TRACE_THUNK(t##2) TRACE_THUNK(t##3) TRACE_THUNK(t##4) \
    TRACE_THUNK(t##5) TRACE_THUNK(t##6) TRACE_THUNK(t##7) TRACE_THUNK(t##8) TRACE_THUNK(t##9)
TRACE_THUNK(0) TRACE_THUNK(1) TRACE_THUNK(2) TRACE_THUNK(3) TRACE_THUNK(4) TRACE_THUNK(5) TRACE_THUNK(6)
TRACE_THUNK(7) TRACE_THUNK(8) TRACE_THUNK(9)
TRACE_10(1) TRACE_10(2) TRACE_10(3) TRACE_10(4) TRACE_10(5) TRACE_10(6) TRACE_10(7) TRACE_10(8) TRACE_10(9)
TRACE_10(10) TRACE_10(11)
#define TRACE_REF(i) (void*)traceThunk##i,
#define TRACE_REF10(t) TRACE_REF(t##0) TRACE_REF(t##1) TRACE_REF(t##2) TRACE_REF(t##3) TRACE_REF(t##4) \
    TRACE_REF(t##5) TRACE_REF(t##6) TRACE_REF(t##7) TRACE_REF(t##8) TRACE_REF(t##9)
// 120 thunks; the first 119 are patched in.
static void* const g_traceThunks[120] = {
    TRACE_REF(0) TRACE_REF(1) TRACE_REF(2) TRACE_REF(3) TRACE_REF(4) TRACE_REF(5) TRACE_REF(6) TRACE_REF(7)
    TRACE_REF(8) TRACE_REF(9)
    TRACE_REF10(1) TRACE_REF10(2) TRACE_REF10(3) TRACE_REF10(4) TRACE_REF10(5) TRACE_REF10(6) TRACE_REF10(7)
    TRACE_REF10(8) TRACE_REF10(9) TRACE_REF10(10) TRACE_REF10(11)
};

static void patch(void** slot, void* fn);

// Puts a logging thunk in every device method before the add-on's own hooks go in, so the trace
// sees what the add-on passes on to the real device. The device's creation parameters go in as one
// line too, so two runs can be checked for the same setup.
static void traceInstall(void** vt, const void* pp, DWORD flags) {
    char v[16] = {};
    GetEnvironmentVariableA("FFXICHAIN_TRACE", v, sizeof(v));
    g_traceOn = v[0] == '1' || (g_ini[0] && GetPrivateProfileIntA("Debug", "Trace", 0, g_ini) != 0);
    if (!g_traceOn) return;
    if (GetEnvironmentVariableA("FFXICHAIN_TRACE_FRAMES", v, sizeof(v))) g_traceFrames = atoi(v) > 0 ? atoi(v) : 300;
    InitializeCriticalSection(&g_traceLock);
    if (pp) {
        const D3DPRESENT_PARAMETERS* p = (const D3DPRESENT_PARAMETERS*)pp;
        char key[256];
        sprintf_s(key, "CreateDevice flags %lx: backbuffer %ux%u fmt %u count %u, ms %u/%lu, swap %u, windowed %d, "
            "autodepth %d fmt %u, flags %lx, refresh %u, interval %x", flags, p->BackBufferWidth, p->BackBufferHeight,
            p->BackBufferFormat, p->BackBufferCount, p->MultiSampleType, p->MultiSampleQuality, p->SwapEffect,
            p->Windowed, p->EnableAutoDepthStencil, p->AutoDepthStencilFormat, p->Flags,
            p->FullScreen_RefreshRateInHz, p->PresentationInterval);
        g_traceSeen[key]++;
    }
    for (int i = 0; i < 119; i++) { g_traceOrig[i] = vt[i]; patch(&vt[i], g_traceThunks[i]); }
    logf("call trace on for %d presents", g_traceFrames);
}
