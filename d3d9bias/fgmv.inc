// Frame generation motion vectors: the exact motion of moving models (FFXI animates characters on the CPU and
// rewrites their vertex buffers every frame), for fg.inc. Only while frame generation is on: like fg.inc it is
// kept compiled in but out of the GUI and ini, and every hook here returns at once unless [FrameGen] Enable = 1
// got g_fg.on set. [FrameGen] ModelMotion = 0 (live) turns just this part off.
//
// Vertex buffers created DYNAMIC are copied on the CPU when the game unlocks them (what it wrote; at most 48 MB
// in all). Every depth-writing perspective draw into the scene from such a buffer, or from user memory, is
// recorded before the scene ends: its vertex positions (from the copy), its clip transform (the game's vertex
// shader constants c0-c3 when they are a perspective transform, else world * view * projection) and, for
// indexed draws from a buffer, the game's index buffer. It is matched with the same draw of the previous frame
// (index buffer, first index, triangles, vertices, texture, its order among equal ones), and at the end of the
// scene the matched draws are drawn again into a motion target with both frames' positions and transforms
// (fgmv.hlsl), depth-tested against the scene, so each visible pixel of a moving model gets its exact motion.
// Pixels nothing wrote keep the camera motion (static scenery) or optical flow (effects).
#include "fgmv_vs.h"
#include "fgmv_ps.h"

static bool fgActive();

// Dynamic vertex buffer copies (game thread: the game locks/unlocks there).
struct MvShadow { std::vector<BYTE> data; unsigned frame; };  // frame = last g_frameCounter it was written
static std::unordered_map<void*, MvShadow> g_mvShadow;
static std::unordered_map<void*, bool> g_mvVBDynamic;      // vertex buffer -> created DYNAMIC
struct MvLock { BYTE* p; UINT off, size; };  // the real mapped pointer (at off), the locked range
static std::unordered_map<void*, MvLock> g_mvLocks;
static size_t g_mvShadowBytes;
static double g_mvCopyMs; static unsigned g_mvCopyN;

// Whether a vertex buffer was created DYNAMIC, cached because it is asked on every lock. The cache is keyed by
// address, so fgmvFrameEnd forgets it every 600 frames (freed buffers' addresses get reused).
static bool mvIsDynamicVB(void* buf) {
    auto it = g_mvVBDynamic.find(buf);
    if (it != g_mvVBDynamic.end()) return it->second;
    D3DVERTEXBUFFER_DESC d = {};
    ((IDirect3DVertexBuffer9*)buf)->GetDesc(&d);
    bool dyn = (d.Usage & D3DUSAGE_DYNAMIC) != 0;
    g_mvVBDynamic[buf] = dyn;
    return dyn;
}
// After a vertex buffer Lock succeeded (not read-only): for a dynamic buffer the game is handed our CPU copy of
// it instead of the mapped memory (reading that back is very slow: write-combined); Unlock forwards the locked
// range to the real buffer. Returns the pointer to hand out.
static bool g_mvInternal;  // set around our own buffer locks, which go through the same hook
static void* mvLocked(void* buf, UINT off, UINT size, DWORD flags, void* p) {
    // a buffer already locked (nested lock) keeps the real pointer: only one forwarded range per buffer
    if (!g_fg.on || !p || g_mvInternal || !mvIsDynamicVB(buf) || g_mvLocks.count(buf)) return p;
    D3DVERTEXBUFFER_DESC d = {};
    ((IDirect3DVertexBuffer9*)buf)->GetDesc(&d);
    UINT sz = size ? size : d.Size - off;
    if (off + sz > d.Size) return p;
    MvShadow& s = g_mvShadow[buf];
    if (s.data.size() != d.Size) {
        if (g_mvShadowBytes + d.Size - s.data.size() > (48u << 20)) { static int logged; if (logged++ < 3) logf("frame generation: vertex copies at their 48 MB limit"); return p; }
        g_mvShadowBytes += d.Size - s.data.size();
        s.data.resize(d.Size);
    }
    // without DISCARD the game may keep data it wrote earlier in the range: our copy has it (written through us)
    g_mvLocks[buf] = { (BYTE*)p, off, sz };
    return &s.data[off];
}
// Before every vertex buffer Unlock (always called, frame generation on or not): the written range goes to the
// real buffer, and the copy is marked as rewritten this frame (what makes fgmvRecord treat it as moving).
static void mvUnlocking(void* buf) {
    if (g_mvLocks.empty()) return;  // always the case with frame generation off: skip the hash on every Unlock
    auto it = g_mvLocks.find(buf);
    if (it == g_mvLocks.end()) return;
    MvLock l = it->second; g_mvLocks.erase(it);
    auto sh = g_mvShadow.find(buf);
    if (sh == g_mvShadow.end()) return;
    double t0 = perfNow();
    memcpy(l.p, &sh->second.data[l.off], l.size);
    g_mvCopyMs += perfNow() - t0; g_mvCopyN++;
    sh->second.frame = g_frameCounter;
}
// Drops every copy (Reset: the buffers themselves are recreated by the game).
static void mvReleaseShadows() {
    g_mvShadow.clear(); g_mvLocks.clear(); g_mvVBDynamic.clear(); g_mvShadowBytes = 0;
}

// The current vertex layout's position (byte offset in stream 0, -1 = none or pre-transformed), kept up to
// date from SetFVF / SetVertexDeclaration (ffstate.inc).
static void mvFromFVF(DWORD fvf) {
    if (!g_fg.on) return;  // frame generation off: nothing to track
    DWORD p = fvf & D3DFVF_POSITION_MASK;
    g_mvPosOff = p && p != D3DFVF_XYZRHW ? 0 : -1;
}
// Only a float3/float4 POSITION0 in stream 0 counts; the first call asks for the element count.
static void mvFromDecl(void* decl) {
    g_mvPosOff = -1;
    if (!g_fg.on) return;
    D3DVERTEXELEMENT9 e[MAXD3DDECLLENGTH + 1]; UINT n = 0;
    if (!decl || FAILED(((IDirect3DVertexDeclaration9*)decl)->GetDeclaration(0, &n)) || n > MAXD3DDECLLENGTH + 1) return;
    if (FAILED(((IDirect3DVertexDeclaration9*)decl)->GetDeclaration(e, &n))) return;
    for (UINT i = 0; i < n && e[i].Stream != 0xFF; i++)
        if (e[i].Stream == 0 && e[i].Usage == D3DDECLUSAGE_POSITION && e[i].UsageIndex == 0 &&
            (e[i].Type == D3DDECLTYPE_FLOAT3 || e[i].Type == D3DDECLTYPE_FLOAT4)) g_mvPosOff = e[i].Offset;
}

// Recorded draws.
struct MvDraw {
    unsigned long long key;      // identity used to match it with last frame's (see fgmvRecord)
    int kind;                    // 0 Draw, 1 DrawIndexed, 2 DrawUP, 3 DrawIndexedUP
    D3DPRIMITIVETYPE type; UINT prims, nv, mn, startIndex; INT base;
    IDirect3DIndexBuffer9* ib;   // kind 1 (AddRef'd)
    std::vector<BYTE> idx; bool idx32;  // kind 3
    std::vector<float> pos;      // nv x 3
    float clip[16];              // rows: clip.j = dot(pos1, row j)
};
static std::vector<MvDraw> g_mvCur, g_mvPrev;
static std::unordered_map<unsigned long long, std::vector<int>> g_mvPrevIdx;  // last frame: key -> its draws
static std::unordered_map<unsigned long long, int> g_mvSeen;  // this frame: key -> count
static unsigned g_mvRecorded, g_mvMatched, g_mvDrawn, g_mvSkipped, g_mvWhy[8];  // counters for fgmvLog
static double g_mvRecMs, g_mvRenderMs; static unsigned g_mvFrames;  // game-thread time

// The draw's clip transform as 4 rows; false when it is not a perspective transform (UI, 2D effects).
static bool mvClip(float* rows) {
    if (g_curVS) {
        // the game's own vertex shader: c0-c3 are the clip rows when c3 is a perspective (w) row
        if (fabsf(g_vsc[3][0]) + fabsf(g_vsc[3][1]) + fabsf(g_vsc[3][2]) < 1e-6f) return false;
        for (int j = 0; j < 4; j++) memcpy(rows + j * 4, g_vsc[j], 16);
        return true;
    }
    double w[16], wv[16], m[16];
    for (int i = 0; i < 16; i++) w[i] = g_xfWorld[i];  // D3DTS_WORLD as the game set it
    mul4d(w, g_view, wv); mul4d(wv, g_proj, m);
    if (fabs(m[3]) + fabs(m[7]) + fabs(m[11]) < 1e-9) return false;  // not perspective
    for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) rows[j * 4 + i] = (float)m[i * 4 + j];
    return true;
}
// Positions out of the vertex data. Guarded with SEH: buffer copies are bounds-checked by the caller, but for
// user-memory draws (DrawUP) we cannot know how far the game's pointer really reaches.
static bool mvCopyPositions(float* out, const BYTE* src, UINT nv, UINT stride, int off) {
    __try { for (UINT i = 0; i < nv; i++) memcpy(out + i * 3, src + (size_t)i * stride + off, 12); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    return true;
}
static unsigned long long mvMix(unsigned long long h, unsigned long long v) { return (h ^ v) * 1099511628211ull; }  // FNV-1a step

// From the draw hooks, before the game's draw. kind as MvDraw; for kind 0/1 the vertices come from the copy of
// stream 0's buffer, for 2/3 from v (user memory, vertex 0) with the given stride. Runs for every draw, so
// everything that rules a draw out is tested first, cheapest first; g_mvWhy counts why for the log.
static volatile LONG g_fgModelMotion = 1;  // [FrameGen] ModelMotion (live)
static void fgmvRecord(int kind, D3DPRIMITIVETYPE type, UINT prims, INT base, UINT mn, UINT nv, UINT startIndex,
                       const void* v, UINT stride, const void* idx, D3DFORMAT idxFmt) {
    if (!g_fg.on || !g_fgLive || !g_fgModelMotion) return;
    if (g_aoDone) { g_mvWhy[0]++; return; }
    if (!g_projPersp) { g_mvWhy[1]++; return; }
    if (!g_zwrite) { g_mvWhy[2]++; return; }
    if (g_mvPosOff < 0) { g_mvWhy[3]++; return; }
    if (!prims || !nv || nv > 65536) { g_mvWhy[4]++; return; }
    if (g_rtIsBack ? g_sceneOffscreen : false) { g_mvWhy[5]++; return; }  // scene drawn offscreen: back buffer draws are UI
    const BYTE* src = 0;
    if (kind <= 1) {
        if (!g_curVB) return;
        auto it = g_mvShadow.find(g_curVB);
        if (it == g_mvShadow.end() || g_frameCounter - it->second.frame > 1) { g_mvWhy[6]++; return; }  // not rewritten lately: static
        stride = g_mvStride0;
        size_t first = (size_t)g_mvOff0 + (size_t)((kind == 1 ? base + (INT)mn : (INT)startIndex)) * stride;
        if (first + (size_t)nv * stride > it->second.data.size()) return;
        src = &it->second.data[first];
    } else {
        if (!v || stride < 12) return;
        src = (const BYTE*)v + (size_t)mn * stride;
    }
    double t0 = perfNow();
    MvDraw d;
    if (!mvClip(d.clip)) {
        g_mvSkipped++;
        static int lg; if (lg++ < 3) logf("frame generation motion: no transform: vs %p c3 %g %g %g %g, proj _34 %g _44 %g, view _11 %g, world _11 %g", g_curVS, g_vsc[3][0], g_vsc[3][1], g_vsc[3][2], g_vsc[3][3], g_proj[11], g_proj[15], g_view[0], g_world[0]);
        return;
    }
    d.kind = kind; d.type = type; d.prims = prims; d.nv = nv; d.mn = mn; d.startIndex = startIndex; d.base = base; d.ib = 0; d.idx32 = false;
    d.pos.resize((size_t)nv * 3);
    if (!mvCopyPositions(d.pos.data(), src, nv, stride, g_mvPosOff)) return;
    // the match key: kind, triangles, vertices, texture, and the index buffer and first index for indexed draws
    unsigned long long k = 1469598103934665603ull;
    k = mvMix(k, kind); k = mvMix(k, prims); k = mvMix(k, nv); k = mvMix(k, (unsigned long long)(uintptr_t)g_curBase);
    if (kind == 1) {
        if (!g_mvIB) return;
        d.ib = g_mvIB; d.ib->AddRef();
        k = mvMix(k, (unsigned long long)(uintptr_t)g_mvIB); k = mvMix(k, startIndex);
    } else if (kind == 3) {
        if (!idx) return;
        // user-memory indices are only valid during the call: keep our own copy
        d.idx32 = idxFmt == D3DFMT_INDEX32;
        UINT ni = type == D3DPT_TRIANGLELIST ? prims * 3 : type == D3DPT_TRIANGLESTRIP || type == D3DPT_TRIANGLEFAN ? prims + 2 : 0;
        if (!ni) return;
        d.idx.assign((const BYTE*)idx, (const BYTE*)idx + ni * (d.idx32 ? 4 : 2));
    }
    k = mvMix(k, g_mvSeen[k]++);  // the n-th draw with these values this frame
    d.key = k;
    g_mvCur.push_back(std::move(d));
    g_mvRecorded++;
    g_mvRecMs += perfNow() - t0;
}

static IDirect3DTexture9* g_mvTex; static IDirect3DSurface9* g_mvSurf;
static IDirect3DVertexShader9* g_mvVS; static IDirect3DPixelShader9* g_mvPS;
static IDirect3DVertexDeclaration9* g_mvDecl;
static IDirect3DVertexBuffer9* g_mvVB; static UINT g_mvVBSize;
static IDirect3DIndexBuffer9* g_mvIB16; static UINT g_mvIB16Size;  // DrawIndexedUP indices (16-bit only)
// Our D3DPOOL_DEFAULT resources and the recorded draws (Reset).
static void fgmvRelease() {
    if (g_mvSurf) { g_mvSurf->Release(); g_mvSurf = 0; }
    if (g_mvTex) { g_mvTex->Release(); g_mvTex = 0; }
    if (g_mvVB) { g_mvVB->Release(); g_mvVB = 0; g_mvVBSize = 0; }
    if (g_mvIB16) { g_mvIB16->Release(); g_mvIB16 = 0; g_mvIB16Size = 0; }
    for (MvDraw& d : g_mvCur) if (d.ib) d.ib->Release();
    for (MvDraw& d : g_mvPrev) if (d.ib) d.ib->Release();
    g_mvCur.clear(); g_mvPrev.clear(); g_mvPrevIdx.clear(); g_mvSeen.clear();
}
// The frame's recorded draws become the previous frame's, indexed by key for matching.
static void fgmvNextFrame() {
    for (MvDraw& d : g_mvPrev) if (d.ib) d.ib->Release();
    g_mvPrev.swap(g_mvCur); g_mvCur.clear(); g_mvSeen.clear();
    g_mvPrevIdx.clear();
    for (int i = 0; i < (int)g_mvPrev.size(); i++) g_mvPrevIdx[g_mvPrev[i].key].push_back(i);
}

// End of the scene (fgSceneEnd, scene target and its readable depth still bound): the motion of the matched
// draws into g_mvTex (target size w x h). Returns true when the target holds this frame's motion.
// fgmvRender only times fgmvRenderImpl for the log.
static bool fgmvRenderImpl(IDirect3DDevice9* dev, IDirect3DSurface9* rt, UINT w, UINT h);
static bool fgmvRender(IDirect3DDevice9* dev, IDirect3DSurface9* rt, UINT w, UINT h) {
    double t0 = perfNow();
    bool r = fgmvRenderImpl(dev, rt, w, h);
    g_mvRenderMs += perfNow() - t0; g_mvFrames++;
    return r;
}
static bool fgmvRenderImpl(IDirect3DDevice9* dev, IDirect3DSurface9* rt, UINT w, UINT h) {
    bool any = false;
    for (MvDraw& d : g_mvCur) if (g_mvPrevIdx.count(d.key)) { any = true; break; }
    if (!any) { fgmvNextFrame(); return false; }
    // the motion target follows the scene target's size; shaders and declaration made on first use
    if (g_mvTex) { D3DSURFACE_DESC sd; g_mvSurf->GetDesc(&sd); if (sd.Width != w || sd.Height != h) { g_mvSurf->Release(); g_mvSurf = 0; g_mvTex->Release(); g_mvTex = 0; } }
    if (!g_mvTex && SUCCEEDED(dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &g_mvTex, 0))) g_mvTex->GetSurfaceLevel(0, &g_mvSurf);
    if (!g_mvVS) dev->CreateVertexShader((const DWORD*)g_fgmv_vs, &g_mvVS);
    if (!g_mvPS) dev->CreatePixelShader((const DWORD*)g_fgmv_ps, &g_mvPS);
    if (!g_mvDecl) {
        D3DVERTEXELEMENT9 e[] = { { 0, 0, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_POSITION, 0 }, { 0, 12, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_TEXCOORD, 0 }, D3DDECL_END() };
        dev->CreateVertexDeclaration(e, &g_mvDecl);
    }
    // vertices of every matched draw: (this frame, last frame) positions. A key matches the first of last
    // frame's draws with it, and only when the vertex count is the same
    UINT total = 0, totalIdx = 0;
    for (MvDraw& d : g_mvCur) {
        auto it = g_mvPrevIdx.find(d.key);
        if (it == g_mvPrevIdx.end() || g_mvPrev[it->second[0]].nv != d.nv) continue;
        total += d.nv; if (d.kind == 3) totalIdx += (UINT)d.idx.size() / (d.idx32 ? 4 : 2);
    }
    UINT bytes = total * 24;
    if (!g_mvSurf || !g_mvVS || !g_mvPS || !g_mvDecl || !bytes) { fgmvNextFrame(); return false; }
    // buffers only grow (with half again of headroom) so they are not recreated every frame
    if (bytes > g_mvVBSize) {
        if (g_mvVB) g_mvVB->Release(); g_mvVB = 0;
        UINT sz = bytes + bytes / 2;
        if (FAILED(dev->CreateVertexBuffer(sz, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &g_mvVB, 0))) { g_mvVBSize = 0; fgmvNextFrame(); return false; }
        g_mvVBSize = sz;
    }
    // 32-bit user-memory indices are not handled: with any of them, no 16-bit buffer is made this frame
    // (only when it would have to grow) and those draws are skipped below
    UINT ib32 = 0;
    for (MvDraw& d : g_mvCur) if (d.kind == 3 && d.idx32) ib32 = 1;
    if (totalIdx && !ib32 && totalIdx * 2 > g_mvIB16Size) {
        if (g_mvIB16) g_mvIB16->Release(); g_mvIB16 = 0;
        UINT sz = totalIdx * 3;
        if (SUCCEEDED(dev->CreateIndexBuffer(sz, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &g_mvIB16, 0))) g_mvIB16Size = sz;
    }
    // g_mvInternal: our own lock must not be redirected to a CPU copy by mvLocked
    float* vp = 0; WORD* ip = 0;
    g_mvInternal = true;
    HRESULT lr = g_mvVB->Lock(0, bytes, (void**)&vp, D3DLOCK_DISCARD);
    g_mvInternal = false;
    if (FAILED(lr) || !vp) { fgmvNextFrame(); return false; }
    if (g_mvIB16 && totalIdx && FAILED(g_mvIB16->Lock(0, totalIdx * 2, (void**)&ip, D3DLOCK_DISCARD))) ip = 0;
    struct Job { MvDraw* d; MvDraw* p; UINT vo, io; };  // this frame's draw, its match, where its data went
    std::vector<Job> jobs;
    UINT vo = 0, io = 0;
    for (MvDraw& d : g_mvCur) {
        auto it = g_mvPrevIdx.find(d.key);
        if (it == g_mvPrevIdx.end()) continue;
        MvDraw& p = g_mvPrev[it->second[0]];
        if (p.nv != d.nv) continue;
        if (d.kind == 3 && (!ip || d.idx32)) continue;
        for (UINT i = 0; i < d.nv; i++) {
            float* o = vp + (size_t)(vo + i) * 6;
            memcpy(o, &d.pos[i * 3], 12); memcpy(o + 3, &p.pos[i * 3], 12);
        }
        if (d.kind == 3) {
            UINT n = (UINT)d.idx.size() / 2;
            memcpy(ip + io, d.idx.data(), n * 2);
            jobs.push_back({ &d, &p, vo, io }); io += n;
        } else jobs.push_back({ &d, &p, vo, 0 });
        vo += d.nv;
    }
    g_mvVB->Unlock();
    if (ip) g_mvIB16->Unlock();
    // draw: the scene's depth stays bound, so z-testing (no writes) against it keeps only visible pixels; the
    // tiny negative depth bias lets the redrawn surfaces pass LESSEQUAL against their own depth
    IDirect3DStateBlock9* sb = 0;
    if (FAILED(dev->CreateStateBlock(D3DSBT_ALL, &sb)) || !sb) { fgmvNextFrame(); return false; }
    dev->SetRenderTarget(0, g_mvSurf);
    D3DVIEWPORT9 vpt = { 0, 0, w, h, 0.0f, 1.0f };
    o_SetVP(dev, (const Viewport*)&vpt);
    o_Clear(dev, 0, 0, D3DCLEAR_TARGET, 0, 1.0f, 0);
    o_SetVS(dev, g_mvVS); o_SetPS(dev, g_mvPS);
    o_SetDecl(dev, g_mvDecl);  // the device's own functions: our draws must not pass through the chain's draw hooks
    o_SetRS(dev, D3DRS_ZENABLE, TRUE); o_SetRS(dev, D3DRS_ZWRITEENABLE, FALSE); o_SetRS(dev, D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    float bias = -0.00002f; o_SetRS(dev, D3DRS_DEPTHBIAS, *(DWORD*)&bias);
    o_SetRS(dev, D3DRS_ALPHATESTENABLE, FALSE); o_SetRS(dev, D3DRS_ALPHABLENDENABLE, FALSE); o_SetRS(dev, D3DRS_CULLMODE, D3DCULL_NONE);
    o_SetRS(dev, D3DRS_FOGENABLE, FALSE); o_SetRS(dev, D3DRS_STENCILENABLE, FALSE); o_SetRS(dev, D3DRS_SCISSORTESTENABLE, FALSE);
    o_SetRS(dev, D3DRS_COLORWRITEENABLE, 0xF); o_SetRS(dev, D3DRS_SRGBWRITEENABLE, FALSE); o_SetRS(dev, D3DRS_CLIPPLANEENABLE, 0);
    o_SetStream(dev, 0, g_mvVB, 0, 24);
    unsigned drawn = 0;
    // base vertex = our offset minus the game's min index, so the game's index values still land on our copy
    for (Job& j : jobs) {
        o_SetVSConstF(dev, 0, j.d->clip, 4); o_SetVSConstF(dev, 4, j.p->clip, 4);
        HRESULT hr = E_FAIL;
        if (j.d->kind == 1) { o_SetIdx(dev, j.d->ib); hr = o_DrawIdx(dev, j.d->type, (INT)j.vo - (INT)j.d->mn, j.d->mn, j.d->nv, j.d->startIndex, j.d->prims); }
        else if (j.d->kind == 3) { o_SetIdx(dev, g_mvIB16); hr = o_DrawIdx(dev, j.d->type, (INT)j.vo - (INT)j.d->mn, j.d->mn, j.d->nv, j.io, j.d->prims); }
        else hr = o_Draw(dev, j.d->type, j.vo, j.d->prims);
        if (SUCCEEDED(hr)) drawn++;
    }
    dev->SetRenderTarget(0, rt);  // state blocks do not hold render targets
    sb->Apply(); sb->Release();
    g_mvMatched += (unsigned)jobs.size(); g_mvDrawn += drawn;
    fgmvNextFrame();
    return drawn > 0;
}

// Every 30 s (0.3 s with FFXICHAIN_FGSYNC): what was recorded, matched, drawn, and why draws were skipped.
static void fgmvLog() {
    static DWORD t;
    if (GetTickCount() - t < (g_fg.sync ? 300u : 30000u)) return;
    t = GetTickCount();
    if (g_fg.on) logf("frame generation motion: %u moving draws recorded, %u matched with the last frame, %u drawn, %u skipped (no perspective transform); vertex copies %.1f MB, %u copies %.2f ms in 30 s",
        g_mvRecorded, g_mvMatched, g_mvDrawn, g_mvSkipped, g_mvShadowBytes / 1048576.0, g_mvCopyN, g_mvCopyMs);
    if (g_fg.on && g_mvFrames) logf("frame generation motion: game-thread time per frame %.3f ms recording, %.3f ms drawing (%u frames)", g_mvRecMs / g_mvFrames, g_mvRenderMs / g_mvFrames, g_mvFrames);
    g_mvRecMs = g_mvRenderMs = 0; g_mvFrames = 0;
    if (g_fg.on) logf("frame generation motion: not recorded: %u after the scene, %u not perspective, %u no depth write, %u no position, %u size, %u UI; %u static buffer", g_mvWhy[0], g_mvWhy[1], g_mvWhy[2], g_mvWhy[3], g_mvWhy[4], g_mvWhy[5], g_mvWhy[6]);
    memset(g_mvWhy, 0, sizeof(g_mvWhy));
    g_mvRecorded = g_mvMatched = g_mvDrawn = g_mvSkipped = g_mvCopyN = 0; g_mvCopyMs = 0;
}

// The motion target, for fgdepth.hlsl's second sampler (fgSceneEnd).
static IDirect3DTexture9* fgmvTex() { return g_mvTex; }
// Present: draws recorded in a frame whose scene never ended are dropped; the 30 s log; the dynamic-buffer list
// is forgotten now and then (buffers are freed and their addresses reused).
static void fgmvFrameEnd() {
    if (!g_mvCur.empty()) { for (MvDraw& d : g_mvCur) if (d.ib) d.ib->Release(); g_mvCur.clear(); g_mvSeen.clear(); }
    if (g_frameCounter % 600 == 0) g_mvVBDynamic.clear();
    fgmvLog();
}