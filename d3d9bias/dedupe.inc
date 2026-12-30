// Readback dedupe ([Chain] ReadbackDedupe, live: 0 off, 1 check, 2 on). FFXI's visibility tests each draw a marker
// into its marker target, draw a 16x16 quad sampling it, copy that to a readable surface and read it back (the CPU
// waits for the GPU every time). Some tests are asked several times per frame (Western Adoulin: 8 lamp spots x 4).
// Every readback gets a fingerprint of everything since the previous readback: each draw (vertex data or buffer +
// its write generation, transforms, textures, shaders, render/stage states, target), clears, copies, target switches.
// A readback whose fingerprint was already read this frame is the same question asked again.
//   1 (check): every readback still reads the GPU; a repeat's answer is compared with the earlier one (logged, the
//     game is unaffected). 2 (on): a repeat is answered with the earlier answer (no wait); 1 in 32 repeats is still
//     read and compared, and a mismatch turns that fingerprint back to real reads for the rest of the session.
// The device hooks in d3d9bias.cpp (draws, Clear), framelog.inc (SetRenderTarget, StretchRect) and perf.inc (buffer
// locks) feed the fingerprint; h_SurfLock (readback.inc) asks here first, before the asynchronous readback.
static volatile LONG g_dupMode;  // set from the ini (settings thread)
static unsigned long long g_dupHash = 1469598103934665603ull;  // running FNV-1a 64 fingerprint since the previous readback
static unsigned g_dupFrame = ~0u;  // frame g_dupSeen belongs to: answers are only reused within one frame
static std::unordered_map<unsigned long long, std::vector<BYTE>> g_dupSeen;  // this frame: fingerprint -> answer bytes
static std::unordered_set<unsigned long long> g_dupBad;                      // fingerprints that once mismatched
static std::unordered_map<void*, unsigned> g_dupBufGen;                      // buffer write generations
static std::vector<BYTE> g_dupBuf;  // a repeat's answer is handed out from this copy
static IDirect3DSurface9* g_dupLocked;  // surface whose lock we answered, so its unlock is not passed on
static IDirect3DSurface9* g_dupRT;  // render target 0, mixed into every fingerprint
static unsigned g_dupSpot;  // counts repeats for the 1-in-32 spot check
static long g_dupLocks, g_dupRepeats, g_dupMatch, g_dupMismatch, g_dupAnswered, g_dupSpotChecks, g_dupLogged;  // for the 30 s stats line

static bool g_dupActive;  // from the frame's first test on (the scene before it is never a repeat)
static inline void dupMix(const void* p, size_t n) {  // 32-bit words (a tail byte-wise)
    const BYTE* b = (const BYTE*)p; size_t i = 0;
    for (; i + 4 <= n; i += 4) { DWORD w; memcpy(&w, b + i, 4); g_dupHash = (g_dupHash ^ w) * 1099511628211ull; }
    for (; i < n; i++) g_dupHash = (g_dupHash ^ b[i]) * 1099511628211ull;
}
static inline void dupMix32(DWORD v) { dupMix(&v, 4); }
static inline void dupMixPtr(const void* p) { dupMix(&p, sizeof(p)); }

// From bufLock (perf.inc): every write lock bumps the buffer's generation. Buffer contents are never hashed; a
// draw from a rewritten buffer still gets a new fingerprint because its generation moved.
static void dupBufWritten(void* buf) { if (g_dupMode) g_dupBufGen[buf]++; }

static void dupFrameCheck() {
    if (g_dupFrame != g_frameCounter) { g_dupFrame = g_frameCounter; g_dupSeen.clear(); }
}

// Vertices used by n primitives, for how many bytes of user-pointer data to hash.
static UINT dupVerts(D3DPRIMITIVETYPE t, UINT n) {
    switch (t) { case D3DPT_TRIANGLELIST: return n * 3; case D3DPT_TRIANGLESTRIP: case D3DPT_TRIANGLEFAN: return n + 2;
    case D3DPT_LINELIST: return n * 2; case D3DPT_LINESTRIP: return n + 1; default: return n; }
}

// kind 0 Draw, 1 DrawIndexed, 2 DrawUP, 3 DrawIndexedUP
// Mixes one draw in: its arguments, user-pointer vertices and indices (up to 64 KB each, guarded), or for buffer
// draws stream 0 / the index buffer with their write generations; then transforms, FVF, textures 0-1, shaders,
// the render states that can change a test's pixels (from the g_ffRS cache), viewport, stage states 0-1,
// sampler 0 and the target.
static void dupDraw(void* dev, int kind, D3DPRIMITIVETYPE t, UINT n, UINT a, UINT b, UINT c, const void* v, UINT stride, const void* idx, D3DFORMAT ifmt, UINT nv) {
    if (!g_dupMode || !g_dupActive) return;
    IDirect3DDevice9* d = (IDirect3DDevice9*)dev;
    DWORD head[6] = { (DWORD)kind, (DWORD)t, n, a, b, c };
    dupMix(head, sizeof(head));
    __try {
        if (v && stride) {
            UINT cnt = kind == 3 ? nv : dupVerts(t, n);
            size_t bytes = (size_t)cnt * stride; if (bytes > 65536) bytes = 65536;
            dupMix(v, bytes); dupMix32(stride);
            if (idx) { size_t ib = (size_t)dupVerts(t, n) * (ifmt == D3DFMT_INDEX32 ? 4 : 2); if (ib > 65536) ib = 65536; dupMix(idx, ib); }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { dupMix32(0xBADu); }
    if (!v) {
        IDirect3DVertexBuffer9* vb = 0; UINT off = 0, st = 0;
        if (SUCCEEDED(d->GetStreamSource(0, &vb, &off, &st)) && vb) { dupMixPtr(vb); dupMix32(off); dupMix32(st); dupMix32(g_dupBufGen[vb]); vb->Release(); }
        if (kind == 1) { IDirect3DIndexBuffer9* ib = 0; if (SUCCEEDED(d->GetIndices(&ib)) && ib) { dupMixPtr(ib); dupMix32(g_dupBufGen[ib]); ib->Release(); } }
    }
    D3DMATRIX m;
    static const D3DTRANSFORMSTATETYPE ts[] = { D3DTS_WORLD, D3DTS_VIEW, D3DTS_PROJECTION, D3DTS_TEXTURE0 };
    for (D3DTRANSFORMSTATETYPE x : ts) if (SUCCEEDED(d->GetTransform(x, &m))) dupMix(&m, sizeof(m));
    DWORD fvf = 0; d->GetFVF(&fvf); dupMix32(fvf);
    for (DWORD st = 0; st < 2; st++) { IDirect3DBaseTexture9* tx = 0; if (SUCCEEDED(d->GetTexture(st, &tx))) { dupMixPtr(tx); if (tx) tx->Release(); } }
    { IDirect3DVertexShader9* vs = 0; IDirect3DPixelShader9* ps = 0; d->GetVertexShader(&vs); d->GetPixelShader(&ps); dupMixPtr(vs); dupMixPtr(ps); if (vs) vs->Release(); if (ps) ps->Release(); }
    static const BYTE rs[] = { D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ZFUNC, D3DRS_ALPHATESTENABLE, D3DRS_ALPHAREF, D3DRS_ALPHAFUNC,
        D3DRS_ALPHABLENDENABLE, D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_BLENDOP, D3DRS_CULLMODE, D3DRS_COLORWRITEENABLE, D3DRS_FOGENABLE,
        D3DRS_LIGHTING, D3DRS_TEXTUREFACTOR, D3DRS_STENCILENABLE, D3DRS_STENCILFUNC, D3DRS_STENCILREF, D3DRS_STENCILMASK, D3DRS_STENCILPASS,
        D3DRS_SEPARATEALPHABLENDENABLE, D3DRS_SRCBLENDALPHA, D3DRS_DESTBLENDALPHA, D3DRS_SCISSORTESTENABLE, D3DRS_DEPTHBIAS,
        D3DRS_SLOPESCALEDEPTHBIAS, D3DRS_FILLMODE, D3DRS_SHADEMODE, D3DRS_COLORVERTEX, D3DRS_DIFFUSEMATERIALSOURCE };
    for (BYTE r : rs) dupMix32(g_ffRS[r]);
    D3DVIEWPORT9 vp; if (SUCCEEDED(d->GetViewport(&vp))) dupMix(&vp, sizeof(vp));
    dupMix(g_ffTSS[0], sizeof(g_ffTSS[0])); dupMix(g_ffTSS[1], sizeof(g_ffTSS[1]));
    for (DWORD s = D3DSAMP_ADDRESSU; s <= D3DSAMP_MAXANISOTROPY; s++) { DWORD x = 0; d->GetSamplerState(0, (D3DSAMPLERSTATETYPE)s, &x); dupMix32(x); }
    dupMixPtr(g_dupRT);
}
// Clears, target switches and copies between two readbacks are part of the question too. The odd constants only
// tag which kind of event was mixed in.
static void dupClear(DWORD n, const D3DRECT* r, DWORD flags, D3DCOLOR c, float z, DWORD st) {
    if (!g_dupMode || !g_dupActive) return;
    DWORD h[5] = { 0xC1EA4u, n, flags, c, st }; dupMix(h, sizeof(h)); dupMix(&z, 4);
    if (r && n) dupMix(r, sizeof(D3DRECT) * (n > 16 ? 16 : n));
    dupMixPtr(g_dupRT);
}
// g_dupRT is tracked even while off, so it is right the moment dedupe is switched on.
static void dupSetRT(DWORD i, IDirect3DSurface9* s) { if (i == 0) g_dupRT = s; if (g_dupMode && g_dupActive) { dupMix32(0x5E7u + i); dupMixPtr(s); } }
static void dupStretch(IDirect3DSurface9* s, const RECT* sr, IDirect3DSurface9* d, const RECT* dr, D3DTEXTUREFILTERTYPE f) {
    if (!g_dupMode || !g_dupActive) return;
    dupMix32(0x57Eu); dupMixPtr(s); dupMixPtr(d); dupMix32(f);
    if (sr) dupMix(sr, sizeof(RECT)); if (dr) dupMix(dr, sizeof(RECT));
}

// The same shape rbAsyncLock (readback.inc) takes for a readback test: small default-pool 32-bit render target,
// not multisampled.
static bool dupIsTest(IDirect3DSurface9* s, D3DSURFACE_DESC& d) {
    s->GetDesc(&d);
    return d.Pool == D3DPOOL_DEFAULT && (d.Usage & D3DUSAGE_RENDERTARGET) && d.MultiSampleType == D3DMULTISAMPLE_NONE && d.Width <= 256 && d.Height <= 256 &&
        (d.Format == D3DFMT_A8R8G8B8 || d.Format == D3DFMT_X8R8G8B8);
}

// h_SurfLock, before anything else: answer a repeat (mode 2). The fingerprint is finished here (surface + rect).
// Returning false sends the lock down the normal path; the key stays valid so dupAfterLock can store or check
// what that path reads (check mode, a fingerprint that once mismatched, the 1-in-32 spot check, a size change).
static unsigned long long g_dupKey; static bool g_dupKeyValid;
static bool dupLock(IDirect3DSurface9* self, D3DLOCKED_RECT* out, const RECT* rect, DWORD flags) {
    g_dupKeyValid = false;
    if (!g_dupMode || !out || (flags & D3DLOCK_DISCARD)) return false;
    D3DSURFACE_DESC d;
    if (!dupIsTest(self, d)) return false;
    dupFrameCheck();
    dupMixPtr(self); if (rect) dupMix(rect, sizeof(RECT));
    g_dupKey = g_dupHash; g_dupKeyValid = true;
    g_dupHash = 1469598103934665603ull;  // the next test's fingerprint starts here
    bool first = !g_dupActive; g_dupActive = true;
    g_dupLocks++;
    if (first) return false;  // its fingerprint has no draws in it: never compared
    auto it = g_dupSeen.find(g_dupKey);
    if (it == g_dupSeen.end()) return false;
    g_dupRepeats++;
    if (g_dupMode < 2 || g_dupBad.count(g_dupKey) || (++g_dupSpot & 31) == 0) return false;  // read it (check / spot check)
    UINT pitch = d.Width * 4;
    if (it->second.size() != (size_t)pitch * d.Height) return false;
    g_dupBuf = it->second;
    out->Pitch = (INT)pitch;
    out->pBits = &g_dupBuf[0] + (rect ? (size_t)rect->top * pitch + (size_t)rect->left * 4 : 0);
    g_dupLocked = self; g_dupKeyValid = false;
    g_dupAnswered++;
    return true;
}
// h_SurfLock, after the real lock (or the asynchronous answer): remember the answer, compare a repeat's with the
// earlier one.
// Only whole-surface locks are stored. An asynchronous answer (real = false, 2 frames old) can be the first
// answer of a fingerprint but is never compared. A mismatch marks the fingerprint for the rest of the session
// and keeps the newer answer.
static void dupAfterLock(IDirect3DSurface9* self, const D3DLOCKED_RECT* out, const RECT* rect, bool real) {
    if (!g_dupKeyValid || !out || !out->pBits || rect) { g_dupKeyValid = false; return; }
    g_dupKeyValid = false;
    D3DSURFACE_DESC d; self->GetDesc(&d);
    UINT pitch = d.Width * 4;
    std::vector<BYTE> now((size_t)pitch * d.Height);
    for (UINT y = 0; y < d.Height; y++) memcpy(&now[(size_t)y * pitch], (const BYTE*)out->pBits + (size_t)y * out->Pitch, pitch);
    auto it = g_dupSeen.find(g_dupKey);
    if (it == g_dupSeen.end()) { g_dupSeen.emplace(g_dupKey, std::move(now)); return; }
    if (!real) return;
    if (g_dupMode >= 2) g_dupSpotChecks++;
    if (it->second == now) { g_dupMatch++; return; }
    g_dupMismatch++;
    g_dupBad.insert(g_dupKey);
    if (g_dupLogged++ < 20) {
        unsigned diff = 0, a = 0, b = 0;
        for (size_t i = 0; i < now.size(); i += 4) { if (memcmp(&now[i], &it->second[i], 4)) diff++; if (now[i + 2] | now[i + 1] | now[i]) b++; if (it->second[i + 2] | it->second[i + 1] | it->second[i]) a++; }
        logf("readback dedupe: MISMATCH in frame %u: a repeated test's answer differs from the earlier one (%u of %u pixels; lit pixels %u before, %u now)",
            g_frameCounter, diff, d.Width * d.Height, a, b);
    }
    it->second = std::move(now);
}
// Unlock of a surface we answered: the device never saw the lock, so the unlock is swallowed.
static bool dupUnlock(IDirect3DSurface9* self) {
    if (g_dupLocked != self) return false;
    g_dupLocked = nullptr;
    return true;
}
// End of frame: fingerprinting stops until the next frame's first test. Stats every 30 s (FFXICHAIN_DUPLOG set:
// every 100 frames, for tests).
static void dupPresent() {
    g_dupActive = false;
    if (!g_dupMode) return;
    g_dupHash = 1469598103934665603ull;
    static DWORD t;
    DWORD now = GetTickCount();
    static bool every100 = getenv("FFXICHAIN_DUPLOG") != 0;  // tests: every 100 frames
    if ((now - t > 30000 || (every100 && g_frameCounter % 100 == 99)) && g_dupLocks) {
        t = now;
        logf("readback dedupe (%s): %ld readbacks in 30 s, %ld repeats of a test already read in the same frame (%.0f%%): %ld compared equal, %ld MISMATCHED, %ld answered without waiting (%ld spot checks)",
            g_dupMode >= 2 ? "on" : "check", g_dupLocks, g_dupRepeats, 100.0 * g_dupRepeats / g_dupLocks, g_dupMatch, g_dupMismatch, g_dupAnswered, g_dupSpotChecks);
        g_dupLocks = g_dupRepeats = g_dupMatch = g_dupMismatch = g_dupAnswered = g_dupSpotChecks = 0;
    }
}
