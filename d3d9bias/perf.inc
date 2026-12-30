// Performance probe ([Debug] Perf = 1, live): every 5 s logs, per frame, the time spent inside the backend's
// Present, draw calls, texture / vertex buffer / index buffer locks (by pool, usage and lock flags) and
// copies/readbacks (UpdateSurface, UpdateTexture, GetRenderTargetData, GetFrontBufferData, StretchRect,
// ColorFill), so a stall in the backend shows up as time in the call that causes it. Off: no timing at all.
//
// This file also owns the resource hooks the probe needs, and other features ride on them: texture and
// buffer Lock/Unlock (mip check and foliage mip fix, TAA and motion-vector buffer tracking, readback dedupe
// buffer generations), the create calls (frame spikes, texture inventory, frame log), and in the merged DLL
// the exports d3d8to9 uses for its own timing and the asynchronous readback switch.
static volatile LONG g_perfOn;  // set by the settings thread from [Debug] Perf
static double g_qpfMs;  // ms per QPC tick, filled on first use
struct PerfBucket { unsigned calls; double ms; unsigned long long bytes; };
static std::map<std::string, PerfBucket> g_perf;  // per-call-kind totals, keyed by a description of the call
static double g_perfStart;
static unsigned g_perfFrames;

// QPC time in milliseconds.
static double perfNow() {
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    if (!g_qpfMs) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_qpfMs = 1000.0 / (double)f.QuadPart; }
    return (double)t.QuadPart * g_qpfMs;
}
// One timed call into its bucket. Only called while the probe is on.
static void perfAdd(const std::string& key, double ms, unsigned long long bytes = 0) {
    PerfBucket& b = g_perf[key];
    b.calls++; b.ms += ms; b.bytes += bytes;
}
// Once per Present. Off: drop whatever was collected so turning it on again starts clean. The first frame
// after switching on only starts the clock; then every 5 s the 14 costliest buckets are logged as
// per-frame averages and everything starts over.
static void perfFrame() {
    if (!g_perfOn) { if (!g_perf.empty()) { g_perf.clear(); g_perfFrames = 0; } g_perfStart = 0; return; }
    double now = perfNow();
    if (!g_perfStart) { g_perfStart = now; g_perfFrames = 0; g_perf.clear(); return; }
    g_perfFrames++;
    if (now - g_perfStart < 5000.0) return;
    double frames = g_perfFrames ? g_perfFrames : 1;
    std::vector<std::pair<double, const std::pair<const std::string, PerfBucket>*>> order;
    for (auto& p : g_perf) order.push_back({ p.second.ms, &p });
    std::sort(order.begin(), order.end(), [](const std::pair<double, const std::pair<const std::string, PerfBucket>*>& a,
        const std::pair<double, const std::pair<const std::string, PerfBucket>*>& b) { return a.first > b.first; });
    logf("perf: %.1f fps over %.1f s (%.2f ms per frame); per frame:", frames * 1000.0 / (now - g_perfStart),
        (now - g_perfStart) / 1000.0, (now - g_perfStart) / frames);
    for (size_t i = 0; i < order.size() && i < 14; i++) {
        const PerfBucket& b = order[i].second->second;
        logf("  %7.3f ms  %7.1f calls  %8.1f KB  %s", b.ms / frames, b.calls / frames, b.bytes / frames / 1024.0,
            order[i].second->first.c_str());
    }
    g_perfStart = now; g_perfFrames = 0; g_perf.clear();
}

// Texture / buffer locks: the methods live on the resource vtables, patched on the first one created.
typedef HRESULT(STDMETHODCALLTYPE* TexLock_t)(void*, UINT, D3DLOCKED_RECT*, const RECT*, DWORD);
typedef HRESULT(STDMETHODCALLTYPE* BufLock_t)(void*, UINT, UINT, void**, DWORD);
typedef HRESULT(STDMETHODCALLTYPE* CreateTex_t)(void*, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, void**, HANDLE*);
typedef HRESULT(STDMETHODCALLTYPE* CreateBuf_t)(void*, UINT, DWORD, DWORD, D3DPOOL, void**, HANDLE*);
typedef HRESULT(STDMETHODCALLTYPE* Generic5_t)(void*, void*, void*, void*, void*);
static TexLock_t o_TexLock;
typedef HRESULT(STDMETHODCALLTYPE* TexUnlock_t)(void*, UINT);
static TexUnlock_t o_TexUnlock;
// Hooks from mipcheck.inc / mipfix.inc (included at the end of this file).
static volatile LONG g_mipCheckOn;  // [Debug] Mips (mipcheck.inc)
static void mipLocked(void* tex, UINT level, const D3DLOCKED_RECT* lr, const RECT* r, DWORD flags);
static void mipUnlocked(void* tex, UINT level);
static volatile LONG g_mipFixOn;  // [Mips] Foliage (mipfix.inc)
static void mfLocked(void* tex, UINT level, const D3DLOCKED_RECT* lr, const RECT* r, DWORD flags);
static bool mfUnlocked(void* tex, UINT level);
static void mfAfterUnlock(void* tex);
static BufLock_t o_VBLock, o_IBLock;
static CreateTex_t o_CreateTex;
static CreateBuf_t o_CreateVB, o_CreateIB;

// Short pool name, for the perf keys and the texture inventory.
static const char* poolName(DWORD p) { return p == D3DPOOL_DEFAULT ? "default" : p == D3DPOOL_MANAGED ? "managed" : p == D3DPOOL_SYSTEMMEM ? "sysmem" : "scratch"; }

// Set while a texture-level call is running, so the surface hooks below skip the runtime's own inner surface calls.
static __declspec(thread) int t_inTexCall;
// Texture UnlockRect. mfUnlocked looks at the level while it is still locked and says whether its
// cut-out needs rebuilding; the rebuild runs after the real unlock, once the data is in.
static HRESULT STDMETHODCALLTYPE h_TexUnlock(void* tex, UINT level) {
    t_inTexCall++;
    bool rebuild = g_mipFixOn && mfUnlocked(tex, level);
    if (g_mipCheckOn) mipUnlocked(tex, level);
    HRESULT hr = o_TexUnlock(tex, level);
    if (rebuild) mfAfterUnlock(tex);
    t_inTexCall--;
    return hr;
}
// Mip levels written through the level's surface (D3DX loading and filtering do this): mapped to texture + level.
// Called from the surface lock hooks in readback.inc.
static std::map<void*, std::pair<void*, UINT>> g_surfLevel;  // locked surface -> (texture, level)
static CRITICAL_SECTION g_surfLock;
static INIT_ONCE g_surfOnce = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK surfInit(PINIT_ONCE, PVOID, PVOID*) { InitializeCriticalSection(&g_surfLock); return TRUE; }
// A write lock of a surface that turns out to be a texture level. There is no call that gives a surface's
// level index, so it is found by comparing against every GetSurfaceLevel; then it is treated like a
// texture lock and remembered so the unlock can be matched.
static void surfLevelLocked(void* surf, D3DLOCKED_RECT* lr, const RECT* r, DWORD flags) {
    if (!g_mipFixOn || t_inTexCall || (flags & D3DLOCK_READONLY)) return;
    IDirect3DTexture9* tex = nullptr;
    if (FAILED(((IDirect3DSurface9*)surf)->GetContainer(IID_IDirect3DTexture9, (void**)&tex)) || !tex) return;
    // our own GetSurfaceLevel calls must not land back in the hooks
    t_inTexCall++;
    UINT n = tex->GetLevelCount(), level = n;
    for (UINT k = 0; k < n && level == n; k++) {
        IDirect3DSurface9* s = nullptr;
        if (SUCCEEDED(tex->GetSurfaceLevel(k, &s)) && s) { if (s == surf) level = k; s->Release(); }
    }
    if (level < n) {
        if (g_relief && !level) texCreated(tex);
        mfLocked(tex, level, lr, r, flags);
        InitOnceExecuteOnce(&g_surfOnce, surfInit, 0, 0);
        EnterCriticalSection(&g_surfLock);
        g_surfLevel[surf] = { tex, level };
        LeaveCriticalSection(&g_surfLock);
    }
    t_inTexCall--;
    tex->Release();  // the texture outlives its surface's lock; the pointer is only a key
}
// The matching unlock. The map is checked without the lock first so ordinary surface unlocks
// (nearly all of them) never touch the critical section.
static HRESULT surfLevelUnlock(void* surf, HRESULT(STDMETHODCALLTYPE* orig)(IDirect3DSurface9*)) {
    if (t_inTexCall || g_surfLevel.empty()) return orig((IDirect3DSurface9*)surf);
    std::pair<void*, UINT> tl(nullptr, 0);
    EnterCriticalSection(&g_surfLock);
    auto it = g_surfLevel.find(surf);
    if (it != g_surfLevel.end()) { tl = it->second; g_surfLevel.erase(it); }
    LeaveCriticalSection(&g_surfLock);
    if (!tl.first) return orig((IDirect3DSurface9*)surf);
    t_inTexCall++;
    bool rebuild = mfUnlocked(tl.first, tl.second);
    HRESULT hr = orig((IDirect3DSurface9*)surf);
    if (rebuild) mfAfterUnlock(tl.first);
    t_inTexCall--;
    return hr;
}
// Texture LockRect: feeds the mip check / fix, then (probe on) times the lock and buckets it by pool,
// usage, format, size and flags. Bytes are an estimate at 4 per pixel.
static HRESULT STDMETHODCALLTYPE h_TexLock(void* tex, UINT level, D3DLOCKED_RECT* lr, const RECT* r, DWORD flags) {
    sbFlushC(120);  // a waiting shadow batch may sample this texture
    double t0 = g_perfOn ? perfNow() : 0;
    t_inTexCall++;
    HRESULT hr = o_TexLock(tex, level, lr, r, flags);
    t_inTexCall--;
    if (SUCCEEDED(hr)) {
        if (g_relief && !level && !(flags & D3DLOCK_READONLY)) texCreated(tex);  // rewritten in place: its id is taken again
        if (g_mipCheckOn) mipLocked(tex, level, lr, r, flags);
        if (g_mipFixOn) mfLocked(tex, level, lr, r, flags);
    }
    if (!g_perfOn) return hr;
    double ms = perfNow() - t0;
    D3DSURFACE_DESC d = {};
    ((IDirect3DTexture9*)tex)->GetLevelDesc(level, &d);
    unsigned long long bytes = r ? (unsigned long long)(r->right - r->left) * (r->bottom - r->top) * 4 : (unsigned long long)d.Width * d.Height * 4;
    char key[160];
    sprintf_s(key, "texture lock %s usage %lx fmt %u %ux%u flags %lx%s", poolName(d.Pool), d.Usage, (unsigned)d.Format, d.Width, d.Height,
        flags, r ? " (rect)" : "");
    perfAdd(key, ms, bytes);
    return hr;
}
static void taaBufferWritten(void* buf);  // taa.inc
static void* mvLocked(void* buf, UINT off, UINT size, DWORD flags, void* p); static void mvUnlocking(void* buf);  // fgmv.inc
// Vertex and index buffer locks share this. Writes are reported before the lock: TAA wants to know which
// vertex buffers changed this frame, the readback dedupe bumps the buffer's write generation. A vertex
// buffer write lock can have its pointer swapped by fgmv.inc (mvLocked), so the game writes where the
// motion-vector code wants it.
static HRESULT bufLock(BufLock_t orig, const char* kind, void* buf, UINT off, UINT size, void** p, DWORD flags) {
    if (kind[0] == 'v' && !(flags & D3DLOCK_READONLY)) taaBufferWritten(buf);
    if (!(flags & D3DLOCK_READONLY)) dupBufWritten(buf);
    if (!g_perfOn) {
        HRESULT hr = orig(buf, off, size, p, flags);
        if (kind[0] == 'v' && !(flags & D3DLOCK_READONLY) && SUCCEEDED(hr) && p) *p = mvLocked(buf, off, size, flags, *p);
        return hr;
    }
    double t0 = perfNow();
    HRESULT hr = orig(buf, off, size, p, flags);
    if (kind[0] == 'v' && !(flags & D3DLOCK_READONLY) && SUCCEEDED(hr) && p) *p = mvLocked(buf, off, size, flags, *p);
    double ms = perfNow() - t0;
    D3DVERTEXBUFFER_DESC d = {};  // same layout start as the index buffer desc for Pool/Usage/Size
    ((IDirect3DVertexBuffer9*)buf)->GetDesc(&d);
    char key[160];
    sprintf_s(key, "%s lock %s usage %lx size %u flags %lx", kind, poolName(d.Pool), d.Usage, d.Size, flags);
    perfAdd(key, ms, size ? size : d.Size);
    return hr;
}
// Thin per-type wrappers so both buffer kinds go through bufLock with their name.
static HRESULT STDMETHODCALLTYPE h_VBLock(void* b, UINT o, UINT s, void** p, DWORD f) { sbFlushC(121); return bufLock(o_VBLock, "vertex buffer", b, o, s, p, f); }
typedef HRESULT(STDMETHODCALLTYPE* BufUnlock_t)(void*);
static BufUnlock_t o_VBUnlock;
// fgmv.inc sees the write finish before the real unlock.
static HRESULT STDMETHODCALLTYPE h_VBUnlock(void* b) { mvUnlocking(b); return o_VBUnlock(b); }
static HRESULT STDMETHODCALLTYPE h_IBLock(void* b, UINT o, UINT s, void** p, DWORD f) { return bufLock(o_IBLock, "index buffer", b, o, s, p, f); }

// Frame spikes ([Debug] Spikes = 1, live): what happened during each slow frame (see frameStats).
static volatile LONG g_spikesOn;
static unsigned g_spkTex, g_spkTexSide, g_spkVB, g_spkIB, g_spkLocks;  // counted here, logged and reset by frameStats
static double g_spkLockMs;

// Texture inventory ([Debug] Textures = 1, live): what the game creates, by format, pool, mip levels and size,
// logged every 60 s (e.g. to see how HD texture packs arrive: compressed or not, with or without mipmaps).
static volatile LONG g_texInvOn;
struct TexInv { unsigned count; double mb; };
static std::map<std::string, TexInv> g_texInv;
static CRITICAL_SECTION g_texInvLock;
static INIT_ONCE g_texInvOnce = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK texInvInit(PINIT_ONCE, PVOID, PVOID*) { InitializeCriticalSection(&g_texInvLock); return TRUE; }
// Format name for the inventory; anything not listed is printed as a number into buf.
static const char* texFmtName(D3DFORMAT f, char* buf, size_t n) {
    switch ((DWORD)f) {
    case D3DFMT_A8R8G8B8: return "A8R8G8B8"; case D3DFMT_X8R8G8B8: return "X8R8G8B8"; case D3DFMT_R5G6B5: return "R5G6B5";
    case D3DFMT_A1R5G5B5: return "A1R5G5B5"; case D3DFMT_X1R5G5B5: return "X1R5G5B5"; case D3DFMT_A4R4G4B4: return "A4R4G4B4";
    case D3DFMT_A8: return "A8"; case D3DFMT_L8: return "L8"; case D3DFMT_A8L8: return "A8L8"; case D3DFMT_P8: return "P8";
    case D3DFMT_DXT1: return "DXT1"; case D3DFMT_DXT2: return "DXT2"; case D3DFMT_DXT3: return "DXT3"; case D3DFMT_DXT4: return "DXT4"; case D3DFMT_DXT5: return "DXT5";
    }
    sprintf_s(buf, n, "fmt %lu", (DWORD)f); return buf;
}
// Estimated memory of one texture (all its mip levels; DXT1 half a byte per pixel, DXT2-5 and 8-bit
// formats one, 32-bit four, everything else two), counted under format, pool, usage, mip state and largest
// side rounded up to a power of two. Locked: texInvLog reads and clears the map from Present.
static void texInvAdd(UINT w, UINT h, UINT l, DWORD u, D3DFORMAT f, D3DPOOL pool) {
    double bpp = f == D3DFMT_DXT1 ? 0.5 : (f >= D3DFMT_DXT2 && f <= D3DFMT_DXT5) || f == D3DFMT_A8 || f == D3DFMT_L8 || f == D3DFMT_P8 ? 1
        : f == D3DFMT_A8R8G8B8 || f == D3DFMT_X8R8G8B8 ? 4 : 2;
    UINT full = 1; for (UINT m = w > h ? w : h; m > 1; m >>= 1) full++;
    UINT levels = l == 0 ? full : l;
    double bytes = 0; UINT lw = w, lh = h;
    for (UINT i = 0; i < levels; i++) { bytes += (double)lw * lh * bpp; lw = lw > 1 ? lw / 2 : 1; lh = lh > 1 ? lh / 2 : 1; }
    UINT side = w > h ? w : h, bucket = 64; while (bucket < side) bucket *= 2;
    char key[128], fb[24];
    sprintf_s(key, "%-9s %-7s %s %s<=%4u", texFmtName(f, fb, sizeof(fb)), poolName(pool), u & D3DUSAGE_RENDERTARGET ? "target " : u & D3DUSAGE_DEPTHSTENCIL ? "depth  " : u & D3DUSAGE_DYNAMIC ? "dynamic" : "       ",
        levels == 1 && full > 1 ? "no mips  " : levels >= full ? "full mips" : "some mips", bucket);
    InitOnceExecuteOnce(&g_texInvOnce, texInvInit, 0, 0);
    EnterCriticalSection(&g_texInvLock);
    TexInv& t = g_texInv[key]; t.count++; t.mb += bytes / (1024.0 * 1024.0);
    LeaveCriticalSection(&g_texInvLock);
}
// Once a minute while on: log what was created since the last time and start over.
static void texInvLog() {
    static DWORD last;
    DWORD now = GetTickCount();
    if (!g_texInvOn || now - last < 60000) return;
    last = now;
    InitOnceExecuteOnce(&g_texInvOnce, texInvInit, 0, 0);
    EnterCriticalSection(&g_texInvLock);
    if (!g_texInv.empty()) {
        unsigned n = 0; double mb = 0;
        for (auto& e : g_texInv) { n += e.second.count; mb += e.second.mb; }
        logf("textures created in the last minute: %u, %.1f MB (format, pool, usage, mips, largest side)", n, mb);
        for (auto& e : g_texInv) logf("  %5u  %8.1f MB  %s", e.second.count, e.second.mb, e.first.c_str());
        g_texInv.clear();
    }
    LeaveCriticalSection(&g_texInvLock);
}
// CreateTexture: inventory, slow-frame counts and the frame log's creation notes. The first texture
// created also gives us the texture vtable; its LockRect/UnlockRect are patched once, which covers all
// textures since they share it.
static HRESULT STDMETHODCALLTYPE h_CreateTex(void* dev, UINT w, UINT h, UINT l, DWORD u, D3DFORMAT f, D3DPOOL pool, void** out, HANDLE* sh) {
    HRESULT hr = o_CreateTex(dev, w, h, l, u, f, pool, out, sh);
    if (SUCCEEDED(hr) && out && *out) texCreated(*out);
    if (SUCCEEDED(hr) && g_texInvOn) texInvAdd(w, h, l, u, f, pool);
    if (SUCCEEDED(hr)) { g_spkTex++; if (w > g_spkTexSide) g_spkTexSide = w; if (h > g_spkTexSide) g_spkTexSide = h; }
    if (SUCCEEDED(hr) && out && *out) flCreatedTex(w, h, u, f, *out);
    if (SUCCEEDED(hr) && out && *out && !o_TexLock) {
        void** vt = *(void***)*out;
        o_TexLock = (TexLock_t)vt[19];  // IDirect3DTexture9::LockRect
        patch(&vt[19], (void*)h_TexLock);
        o_TexUnlock = (TexUnlock_t)vt[20];  // IDirect3DTexture9::UnlockRect
        patch(&vt[20], (void*)h_TexUnlock);
    }
    return hr;
}
// CreateVertexBuffer / CreateIndexBuffer: same idea, the first buffer of each kind gives its vtable.
static HRESULT STDMETHODCALLTYPE h_CreateVB(void* dev, UINT len, DWORD u, DWORD fvf, D3DPOOL pool, void** out, HANDLE* sh) {
    HRESULT hr = o_CreateVB(dev, len, u, fvf, pool, out, sh);
    g_spkVB++;
    if (SUCCEEDED(hr) && out && *out && !o_VBLock) {
        void** vt = *(void***)*out;
        o_VBLock = (BufLock_t)vt[11];  // IDirect3DVertexBuffer9::Lock
        patch(&vt[11], (void*)h_VBLock);
        o_VBUnlock = (BufUnlock_t)vt[12];  // IDirect3DVertexBuffer9::Unlock
        patch(&vt[12], (void*)h_VBUnlock);
    }
    return hr;
}
static HRESULT STDMETHODCALLTYPE h_CreateIB(void* dev, UINT len, DWORD u, DWORD fmt, D3DPOOL pool, void** out, HANDLE* sh) {
    HRESULT hr = o_CreateIB(dev, len, u, fmt, pool, out, sh);
    g_spkIB++;
    if (SUCCEEDED(hr) && out && *out && !o_IBLock) {
        void** vt = *(void***)*out;
        o_IBLock = (BufLock_t)vt[11];  // IDirect3DIndexBuffer9::Lock
        patch(&vt[11], (void*)h_IBLock);
    }
    return hr;
}

// Copies and readbacks (device methods 30-35), timed with their method name. One macro per method so each
// hook has the method's own signature; o_Copy[i] is cast back to it for the call. Probe off: straight through.
static void* o_Copy[6];
static const char* const kCopyName[6] = { "UpdateSurface", "UpdateTexture", "GetRenderTargetData", "GetFrontBufferData", "StretchRect", "ColorFill" };
#define COPY_HOOK(i, sig, call) \
    static HRESULT STDMETHODCALLTYPE h_Copy##i sig { \
        if (!g_perfOn) return ((HRESULT(STDMETHODCALLTYPE*) sig)o_Copy[i]) call; \
        double t0 = perfNow(); HRESULT hr = ((HRESULT(STDMETHODCALLTYPE*) sig)o_Copy[i]) call; perfAdd(kCopyName[i], perfNow() - t0); return hr; }
COPY_HOOK(0, (void* d, void* a, const RECT* b, void* c, const POINT* e), (d, a, b, c, e))
COPY_HOOK(1, (void* d, void* a, void* b), (d, a, b))
COPY_HOOK(2, (void* d, void* a, void* b), (d, a, b))
COPY_HOOK(3, (void* d, UINT a, void* b), (d, a, b))
COPY_HOOK(4, (void* d, void* a, const RECT* b, void* c, const RECT* e, DWORD f), (d, a, b, c, e, f))
COPY_HOOK(5, (void* d, void* a, const RECT* b, D3DCOLOR c), (d, a, b, c))
static void* const kCopyHooks[6] = { (void*)h_Copy0, (void*)h_Copy1, (void*)h_Copy2, (void*)h_Copy3, (void*)h_Copy4, (void*)h_Copy5 };

// Device vtable slots: 23 CreateTexture, 26/27 CreateVertexBuffer/IndexBuffer, 30-35 the copies.
static void perfInstall(void** vt) {
    o_CreateTex = (CreateTex_t)vt[23]; patch(&vt[23], (void*)h_CreateTex);
    o_CreateVB = (CreateBuf_t)vt[26]; patch(&vt[26], (void*)h_CreateVB);
    o_CreateIB = (CreateBuf_t)vt[27]; patch(&vt[27], (void*)h_CreateIB);
    for (int i = 0; i < 6; i++) { o_Copy[i] = vt[30 + i]; patch(&vt[30 + i], kCopyHooks[i]); }
}

#ifdef FFXICHAIN_MERGED
// D3D8-layer timing (d3d8to9 calls these in the merged DLL): only while the perf probe is on.
extern "C" double ffxichainPerfNow() { return g_perfOn ? perfNow() : 0; }
extern "C" void ffxichainPerfAdd(const char* key, double t0) { if (g_perfOn && t0 > 0) perfAdd(key, perfNow() - t0); }
// Asynchronous readback (readback.inc; it lived in d3d8to9_surface.cpp before): frame counter, the [Chain] AsyncReadback setting, counters.
static volatile unsigned g_frameCounter;
static volatile int g_asyncReadback = 1;
static volatile LONG g_asyncHits, g_asyncFallbacks;
extern "C" unsigned ffxichainFrame() { return g_frameCounter; }
extern "C" int ffxichainAsyncReadback() { return g_asyncReadback; }
extern "C" void ffxichainAsyncStats(int async, int fallback) { g_asyncHits += async; g_asyncFallbacks += fallback; }
#endif

// Last, so they see everything declared above.
#include "mipcheck.inc"
#include "mipfix.inc"
