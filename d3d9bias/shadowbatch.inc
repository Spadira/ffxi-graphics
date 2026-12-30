// [Shadows] Batch: FFXI's High shadows reach the device as about 1500 tiny DrawPrimitiveUP calls a frame
// (the character silhouette clipped into pieces on the CPU), mostly back to back with nothing in between.
// Those pieces are collected and drawn as one triangle list.
//
// Why the merged draw is the same as the pieces: every other device method the game or the D3D8 front end
// calls goes through a thunk that draws the waiting batch first. So a batch only ever holds pieces with no
// call of any kind between them, which means identical state, and it is drawn before anything can look at
// or change what they would have drawn into. Texture, vertex buffer and surface locks flush too.
//
// FFXI sets a world matrix before nearly every piece. That doesn't end the batch when it can be folded in:
// the pieces so far are moved into world space on the CPU (positions only: plain XYZ vertices, no normals, no
// vertex blending, affine world), later pieces are moved by their own world matrix, and the merged draw goes
// out with an identity world, the game's world put back after it. View and projection are untouched, so it
// lands on the same pixels. A render state set to the value it already has doesn't end the batch either.
//
// Only shadow decals start a batch (the [Shadows] blend pair, blended, no depth write, fixed function, on a
// target wider than 256 so readback tests never merge). The merged draw goes through h_DrawUP like any
// other, so lift, depth bias and DrawLast treat it as one shadow draw.
//
// [Chain] BatchUI: the same for the game's 2D text and window quads (pretransformed XYZRHW, fixed function,
// on the back buffer), which FFXI draws one quad at a time, up to about 1100 a frame with a busy chat log.
// A texture any [Rules] / [Hide] / [AutoRules] / [FlagRules] / [Glow] line names never starts one, since
// those can match by triangle count.

static volatile int g_sbOn;              // [Shadows] Batch (live)
static volatile int g_uiOn;              // [Chain] BatchUI (live)
static int g_sbKind;                     // the waiting batch: 0 shadow pieces, 1 UI quads
static bool g_sbPending;                 // a batch waits (read by the thunks)
static int g_sbBusy;                     // inside our own flush: nested device calls don't flush again
static std::vector<BYTE> g_sbVerts;      // the waiting pieces as one triangle list
static UINT g_sbStride, g_sbTris;
static void* g_sbDev;
static bool g_sbBaked;                   // the waiting vertices are in world space (draw with an identity world)
static D3DMATRIX g_sbWorldM;             // the world matrix in force for the next piece, once baked
static void* g_sbOrig[119];              // the methods behind the flush thunks (below)
static DWORD g_sbThread;                 // the thread that started the batch: only it flushes
static unsigned g_sbPieces, g_sbDraws, g_sbFrames, g_sbFolded;  // stats since the last log line
static unsigned g_uiPieces, g_uiDraws;
static const UINT kSbMaxVerts = 60000;

// Moves n vertices' positions (the first 3 floats) by an affine world matrix.
static void sbMove(BYTE* v, size_t n, UINT stride, const D3DMATRIX& m) {
    for (size_t i = 0; i < n; i++, v += stride) {
        float* p = (float*)v;
        float x = p[0], y = p[1], z = p[2];
        p[0] = x * m._11 + y * m._21 + z * m._31 + m._41;
        p[1] = x * m._12 + y * m._22 + z * m._32 + m._42;
        p[2] = x * m._13 + y * m._23 + z * m._33 + m._43;
    }
}

// Appends a piece as triangle-list vertices (strips and fans unrolled, winding kept).
static bool sbAppend(D3DPRIMITIVETYPE t, UINT n, const void* v, UINT stride) {
    const BYTE* b = (const BYTE*)v;
    size_t at = g_sbVerts.size();
    if (at / stride + (size_t)n * 3 > kSbMaxVerts) return false;
    g_sbVerts.resize(at + (size_t)n * 3 * stride);
    BYTE* o = g_sbVerts.data() + at;
    if (t == D3DPT_TRIANGLELIST) memcpy(o, b, (size_t)n * 3 * stride);
    else for (UINT i = 0; i < n; i++) {
        UINT a, c, d;
        if (t == D3DPT_TRIANGLESTRIP) { a = i; c = i + 1; d = i + 2; if (i & 1) { a = i + 1; c = i; } }
        else { a = 0; c = i + 1; d = i + 2; }  // fan
        memcpy(o, b + a * stride, stride); o += stride;
        memcpy(o, b + c * stride, stride); o += stride;
        memcpy(o, b + d * stride, stride); o += stride;
    }
    if (g_sbBaked) sbMove(g_sbVerts.data() + at, (size_t)n * 3, stride, g_sbWorldM);
    g_sbTris += n;
    if (g_sbKind) g_uiPieces++; else g_sbPieces++;
    return true;
}

// Draws the waiting batch through the normal draw hook.
static void sbFlush() {
    if (!g_sbPending) return;
    g_sbPending = false;
    g_sbBusy++;
    typedef HRESULT(STDMETHODCALLTYPE* XF_t)(void*, D3DTRANSFORMSTATETYPE, const D3DMATRIX*);
    D3DMATRIX game, id;
    if (g_sbBaked) {  // identity world for the merged draw, the game's own back after it
        ((XF_t)g_sbOrig[45])(g_sbDev, D3DTS_WORLD, &game);  // GetTransform
        memset(&id, 0, sizeof(id)); id._11 = id._22 = id._33 = id._44 = 1;
        ((XF_t)g_sbOrig[44])(g_sbDev, D3DTS_WORLD, &id);
    }
    h_DrawUP(g_sbDev, D3DPT_TRIANGLELIST, g_sbTris, g_sbVerts.data(), g_sbStride);
    if (g_sbBaked) { ((XF_t)g_sbOrig[44])(g_sbDev, D3DTS_WORLD, &game); g_sbBaked = false; g_sbFolded++; }
    g_sbBusy--;
    if (g_sbKind) g_uiDraws++; else g_sbDraws++;
    g_sbVerts.clear();
    g_sbTris = 0;
}
// What ends batches (diagnostic, logged with the stats): 0-118 = the device method called while a batch waited,
// 120/121/122 = texture / vertex buffer / surface lock, 123 = a draw that can't join. A sample of the first
// calls (method and first three arguments) is logged once, after frame 300.
extern "C" { int g_sbIdx; }                // the method the current thunk stands for
static unsigned g_sbWhy[124];
static int g_sbSampleLeft = -1;            // -1 = not started, >0 = recording, 0 = done
static std::string g_sbSample;
static void sbNote(int why, const DWORD* a) {
    if (why >= 0 && why < 124) g_sbWhy[why]++;
    if (g_sbSampleLeft > 0) {
        char b[64];
        if (a) sprintf_s(b, " %d(%lx,%lx,%lx)", why, a[0], a[1], a[2]); else sprintf_s(b, " %d", why);
        g_sbSample += b;
        if (--g_sbSampleLeft == 0) logf("shadow batching: batch enders sample (method(args)):%s", g_sbSample.c_str());
    }
}
extern "C" void __cdecl sbFlushC(int why) {
    if (g_sbPending && !g_sbBusy && GetCurrentThreadId() == g_sbThread) { sbNote(why, 0); sbFlush(); }
}
// From a thunk: a = the call's arguments after this.
// [Debug] BatchCensus = 1: what else could be merged. Every device call between two draws adds a bit to the
// "gap" of the next draw; each draw is counted by its kind and gap, and the commonest pairs are logged every
// 1800 frames, with the draws' average primitive count. Gap bits:
enum { GAP_WORLD = 1, GAP_RS_SAME = 2, GAP_RS = 4, GAP_TEX = 8, GAP_STREAM = 16, GAP_STAGE = 32, GAP_SHADER = 64,
       GAP_LIGHT = 128, GAP_OTHER = 256 };
extern "C" { bool g_sbCensus; }            // read by sbCheck
static unsigned g_cnGap;                    // gap of the next draw
static std::map<unsigned, unsigned> g_cnCount;  // (kind << 16 | gap) -> draws
static std::map<unsigned, double> g_cnPrims;    // same key -> primitives
static unsigned g_cnOther[119], g_cnRS[256];    // which methods / render states make up GAP_OTHER / GAP_RS
static unsigned g_cnFrames;
static void cnCall(int idx, const DWORD* a) {
    switch (idx) {
    case 44: g_cnGap |= a[0] == D3DTS_WORLD ? GAP_WORLD : GAP_OTHER; if (a[0] != D3DTS_WORLD) g_cnOther[44]++; break;
    case 57: if (a[0] < 256 && g_ffRS[a[0]] == a[1]) g_cnGap |= GAP_RS_SAME; else { g_cnGap |= GAP_RS; if (a[0] < 256) g_cnRS[a[0]]++; } break;
    case 65: g_cnGap |= GAP_TEX; break;
    case 87: case 89: case 100: case 102: case 104: g_cnGap |= GAP_STREAM; break;
    case 67: case 69: g_cnGap |= GAP_STAGE; break;
    case 92: case 94: case 96: case 98: case 107: case 109: case 111: case 113: g_cnGap |= GAP_SHADER; break;
    case 49: case 51: case 53: g_cnGap |= GAP_LIGHT; break;
    // reads change nothing
    case 4: case 6: case 7: case 8: case 9: case 14: case 15: case 18: case 19: case 22: case 38: case 40: case 45: case 48:
    case 50: case 52: case 54: case 56: case 58: case 63: case 64: case 66: case 68: case 72: case 74: case 76: case 78:
    case 80: case 88: case 90: case 93: case 95: case 97: case 99: case 101: case 103: case 105: case 108: case 110:
    case 112: case 114: break;
    case 81: case 82: case 84: break;  // draws are counted by cnDraw
    default: g_cnGap |= GAP_OTHER; g_cnOther[idx]++; break;
    }
}
static void cnDraw(int kind, UINT prims) {  // kind: 0 Draw, 1 DrawIndexed, 2 DrawUP, 3 DrawIndexedUP
    unsigned key = (unsigned)kind << 16 | g_cnGap;
    g_cnCount[key]++; g_cnPrims[key] += prims;
    g_cnGap = 0;
}
// DrawUP draws with nothing changed since the previous draw, by what they are (logged with the census).
static std::map<std::string, unsigned> g_cnRuns;
static void cnRunNote(D3DPRIMITIVETYPE t, UINT n, UINT stride) {
    if (g_cnGap) return;
    char k[200];
    sprintf_s(k, "type %d prims %u stride %u fvf %lx blend %lu %lu/%lu zwrite %lu ztest %lu target %s %ux%u tex %08lx vs %s ps %s",
        (int)t, n, stride, g_ffFVF, g_blendOn, g_srcBlend, g_dstBlend, g_zwrite, g_ffRS[D3DRS_ZENABLE], g_rtIsBack ? "back" : "other",
        g_rtW, g_rtH, curTex(), g_vsGame ? "game" : "-", g_curPS ? "game" : "-");
    g_cnRuns[k]++;
}

static void cnFrame() {
    if (!g_sbCensus) { g_cnCount.clear(); g_cnPrims.clear(); g_cnFrames = 0; return; }
    if (++g_cnFrames < 1800) return;
    static const char* kinds[4] = { "Draw", "DrawIndexed", "DrawUP", "DrawIndexedUP" };
    double total = 0; for (auto& c : g_cnCount) total += c.second;
    std::vector<std::pair<unsigned, unsigned>> v(g_cnCount.begin(), g_cnCount.end());
    std::sort(v.begin(), v.end(), [](const std::pair<unsigned, unsigned>& x, const std::pair<unsigned, unsigned>& y) { return x.second > y.second; });
    logf("batch census over %u frames: %.0f draws a frame. Gap = what the game changed since the previous draw "
        "(none, world, rs= (same value), RS (new value), tex, stream, stage, shader, light, other):", g_cnFrames, total / g_cnFrames);
    for (size_t i = 0; i < v.size() && i < 14; i++) {
        unsigned g = v[i].first & 0xFFFF;
        char gs[96] = ""; int n = 0;
        static const char* names[9] = { "world", "rs=", "RS", "tex", "stream", "stage", "shader", "light", "other" };
        for (int b = 0; b < 9; b++) if (g & (1u << b)) n += sprintf_s(gs + n, sizeof(gs) - n, "%s%s", n ? "+" : "", names[b]);
        logf("  %-13s gap %-40s %7.1f a frame, %.1f primitives each", kinds[v[i].first >> 16], n ? gs : "none",
            (double)v[i].second / g_cnFrames, g_cnPrims[v[i].first] / v[i].second);
    }
    char o[400] = ""; int n = 0;
    for (int k = 0; k < 6; k++) {
        int best = -1; for (int i = 0; i < 119; i++) if (g_cnOther[i] && (best < 0 || g_cnOther[i] > g_cnOther[best])) best = i;
        if (best < 0) break;
        n += sprintf_s(o + n, sizeof(o) - n, " method %d %.1f/frame", best, (double)g_cnOther[best] / g_cnFrames); g_cnOther[best] = 0;
    }
    char r[400] = ""; int m = 0;
    for (int k = 0; k < 8; k++) {
        int best = -1; for (int i = 0; i < 256; i++) if (g_cnRS[i] && (best < 0 || g_cnRS[i] > g_cnRS[best])) best = i;
        if (best < 0) break;
        m += sprintf_s(r + m, sizeof(r) - m, " %d %.1f/frame", best, (double)g_cnRS[best] / g_cnFrames); g_cnRS[best] = 0;
    }
    logf("  other =%s; render states changed:%s", o, r);
    std::vector<std::pair<std::string, unsigned>> runs(g_cnRuns.begin(), g_cnRuns.end());
    std::sort(runs.begin(), runs.end(), [](const std::pair<std::string, unsigned>& x, const std::pair<std::string, unsigned>& y) { return x.second > y.second; });
    for (size_t i = 0; i < runs.size() && i < 10; i++)
        logf("  DrawUP with no gap: %7.1f a frame  %s", (double)runs[i].second / g_cnFrames, runs[i].first.c_str());
    g_cnRuns.clear();
    memset(g_cnOther, 0, sizeof(g_cnOther)); memset(g_cnRS, 0, sizeof(g_cnRS));
    g_cnCount.clear(); g_cnPrims.clear(); g_cnFrames = 0;
}

// Can a world matrix change join the batch? Plain XYZ positions, no normals, no vertex blending (the device's
// FVF and the mirrored render states), and both the old and the new world affine.
static bool sbAffine(const D3DMATRIX& m) { return m._14 == 0 && m._24 == 0 && m._34 == 0 && m._44 == 1; }
static bool sbFoldWorld(const D3DMATRIX* next) {
    if (!next || !sbAffine(*next) || g_stateDirty || g_ffRS[D3DRS_VERTEXBLEND] || g_ffRS[D3DRS_INDEXEDVERTEXBLENDENABLE]) return false;
    if (!g_sbBaked) {
        typedef HRESULT(STDMETHODCALLTYPE* GetFVF_t)(void*, DWORD*);
        typedef HRESULT(STDMETHODCALLTYPE* XF_t)(void*, D3DTRANSFORMSTATETYPE, D3DMATRIX*);
        DWORD fvf = 0;
        if (FAILED(((GetFVF_t)g_sbOrig[90])(g_sbDev, &fvf)) || (fvf & D3DFVF_POSITION_MASK) != D3DFVF_XYZ || (fvf & D3DFVF_NORMAL)
            || g_sbStride < 12) return false;
        D3DMATRIX old;
        if (FAILED(((XF_t)g_sbOrig[45])(g_sbDev, D3DTS_WORLD, &old)) || !sbAffine(old)) return false;
        sbMove(g_sbVerts.data(), g_sbVerts.size() / g_sbStride, g_sbStride, old);
        g_sbBaked = true;
    }
    g_sbWorldM = *next;
    return true;
}
extern "C" void __cdecl sbFlushThunk(const DWORD* a) {
    if (g_sbCensus && !g_sbBusy) {
        cnCall(g_sbIdx, a);
        if (g_sbIdx == 81) cnDraw(0, a[2]);
        else if (g_sbIdx == 82) cnDraw(1, a[5]);
        else if (g_sbIdx == 84) cnDraw(3, a[3]);
    }
    if (!g_sbPending || g_sbBusy || GetCurrentThreadId() != g_sbThread) return;
    if (g_sbIdx == 44 && a[0] == D3DTS_WORLD) {  // SetTransform(WORLD): fold it in if we can
        bool ok;
        g_sbBusy++; ok = sbFoldWorld((const D3DMATRIX*)a[1]); g_sbBusy--;
        if (ok) return;
    }
    if (g_sbIdx == 57 && a[0] < 256 && !g_stateDirty && g_ffRS[a[0]] == a[1]) return;  // SetRenderState to the same value
    sbNote(g_sbIdx, a);
    sbFlush();
}

// Could the game's draw right now start a batch? From the mirrored state (stale after a state block until
// the next draw resyncs it, so not then).
static bool sbShadowNow(D3DPRIMITIVETYPE t, UINT n, const void* v, UINT stride) {
    return g_sbOn && v && n && stride && stride <= 256 && !g_stateDirty && g_shadowSrc >= 0
        && (t == D3DPT_TRIANGLELIST || t == D3DPT_TRIANGLESTRIP || t == D3DPT_TRIANGLEFAN)
        && g_blendOn && !g_zwrite && (int)g_srcBlend == g_shadowSrc && (int)g_dstBlend == g_shadowDst
        && !g_vsGame && !g_curPS && g_rtW > 256;
}
// Does any rule name this texture? (Those can match by triangle count, which merging changes.)
static bool sbTexRuled(DWORD t) {
    for (const Rule& r : g_rules) if (r.tex == t) return true;
    for (const Rule& r : g_hide) if (r.tex == t) return true;
    if (g_autoRules.count(t)) return true;
    for (auto& f : g_flagRules) if ((DWORD)f.first == t) return true;
    for (const GlowRule& g : g_glowRules) if (g.tex == t) return true;
    return false;
}
// A 2D quad of the game's interface: pretransformed, fixed function, on the back buffer.
static bool sbUiNow(D3DPRIMITIVETYPE t, UINT n, const void* v, UINT stride) {
    return g_uiOn && v && n && stride >= 16 && stride <= 256 && !g_stateDirty
        && (t == D3DPT_TRIANGLELIST || t == D3DPT_TRIANGLESTRIP || t == D3DPT_TRIANGLEFAN)
        && (g_ffFVF & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW && !g_vsGame && !g_curVS && !g_curPS && g_rtIsBack
        && !g_rulesDirty && !g_hideDirty && !g_glowDirty && !sbTexRuled(curTex());
}

// The DrawPrimitiveUP slot while batching is installed.
static void cnDraw(int kind, UINT prims);
static void cnRunNote(D3DPRIMITIVETYPE t, UINT n, UINT stride);
static HRESULT STDMETHODCALLTYPE sb_DrawUP(void* dev, D3DPRIMITIVETYPE t, UINT n, const void* v, UINT stride) {
    if (g_sbBusy) return h_DrawUP(dev, t, n, v, stride);
    if (g_sbCensus) { cnRunNote(t, n, stride); cnDraw(2, n); }
    if (g_sbPending) {
        // nothing at all was called since the last piece, so the state is the same: it only has to fit
        if (dev == g_sbDev && GetCurrentThreadId() == g_sbThread && stride == g_sbStride && (g_sbKind ? g_uiOn : g_sbOn) && v && n
            && (t == D3DPT_TRIANGLELIST || t == D3DPT_TRIANGLESTRIP || t == D3DPT_TRIANGLEFAN) && sbAppend(t, n, v, stride))
            return D3D_OK;
        sbNote(123, 0);
        sbFlush();
    }
    int kind = sbShadowNow(t, n, v, stride) ? 0 : sbUiNow(t, n, v, stride) ? 1 : -1;
    if (kind >= 0) {
        g_sbKind = kind;
        g_sbVerts.clear(); g_sbTris = 0; g_sbBaked = false; g_sbStride = stride; g_sbDev = dev; g_sbThread = GetCurrentThreadId();
        if (sbAppend(t, n, v, stride)) { g_sbPending = true; return D3D_OK; }
    }
    return h_DrawUP(dev, t, n, v, stride);
}

// Once a frame (Present): the stats line after 200 frames, then every 1800 while batching is on.
static void cnFrame();
static void sbFrame() {
    cnFrame();
    if (!g_sbOn && !g_uiOn) { g_sbPieces = g_sbDraws = g_sbFrames = g_uiPieces = g_uiDraws = 0; return; }
    static bool first = true;  // the first line comes early (after 200 frames), then every 1800
    if (++g_sbFrames < (first ? 200u : 1800u)) return;
    first = false;
    if (g_sbSampleLeft < 0) g_sbSampleLeft = 60;
    char why[256] = ""; int n = 0;
    for (int k = 0; k < 6; k++) {  // the six commonest batch enders
        int best = -1;
        for (int i = 0; i < 124; i++) if (g_sbWhy[i] && (best < 0 || g_sbWhy[i] > g_sbWhy[best])) best = i;
        if (best < 0) break;
        n += sprintf_s(why + n, sizeof(why) - n, " %d x%u", best, g_sbWhy[best]);
        g_sbWhy[best] = 0;
    }
    memset(g_sbWhy, 0, sizeof(g_sbWhy));
    logf("shadow batching: %u shadow pieces drawn as %u draws over %u frames (%.0f draws saved a frame, %u with world matrices "
        "folded in); ended by:%s", g_sbPieces, g_sbDraws, g_sbFrames, (double)((int)g_sbPieces - (int)g_sbDraws) / g_sbFrames,
        g_sbFolded, why);
    if (g_uiOn) logf("UI batching: %u interface quads drawn as %u draws (%.0f draws saved a frame)", g_uiPieces, g_uiDraws,
        (double)((int)g_uiPieces - (int)g_uiDraws) / g_sbFrames);
    g_sbPieces = g_sbDraws = g_sbFrames = g_sbFolded = g_uiPieces = g_uiDraws = 0;
}

// The flush thunks: one per device method. Each calls sbCheck (which flushes when a batch waits, keeping
// every register and the flags) and jumps on to the method that was in the slot before.
extern "C" __declspec(naked) void sbCheck() {
    __asm {
        cmp byte ptr [g_sbPending], 0
        jne do_flush
        cmp byte ptr [g_sbCensus], 0
        jne do_flush
        ret
    do_flush:
        pushfd
        pushad
        lea eax, [esp + 36 + 12]
        push eax
        call sbFlushThunk
        add esp, 4
        popad
        popfd
        ret
    }
}
#define SB_THUNK(i) \
    extern "C" __declspec(naked) void sbThunk##i() { \
        __asm mov dword ptr [g_sbIdx], i \
        __asm call sbCheck \
        __asm jmp dword ptr [g_sbOrig + i * 4] \
    }
#define SB_10(t) SB_THUNK(t##0) SB_THUNK(t##1) SB_THUNK(t##2) SB_THUNK(t##3) SB_THUNK(t##4) \
    SB_THUNK(t##5) SB_THUNK(t##6) SB_THUNK(t##7) SB_THUNK(t##8) SB_THUNK(t##9)
SB_THUNK(0) SB_THUNK(1) SB_THUNK(2) SB_THUNK(3) SB_THUNK(4) SB_THUNK(5) SB_THUNK(6) SB_THUNK(7) SB_THUNK(8) SB_THUNK(9)
SB_10(1) SB_10(2) SB_10(3) SB_10(4) SB_10(5) SB_10(6) SB_10(7) SB_10(8) SB_10(9) SB_10(10) SB_THUNK(110)
SB_THUNK(111) SB_THUNK(112) SB_THUNK(113) SB_THUNK(114) SB_THUNK(115) SB_THUNK(116) SB_THUNK(117) SB_THUNK(118)
#define SB_REF(i) (void*)sbThunk##i,
#define SB_REF10(t) SB_REF(t##0) SB_REF(t##1) SB_REF(t##2) SB_REF(t##3) SB_REF(t##4) \
    SB_REF(t##5) SB_REF(t##6) SB_REF(t##7) SB_REF(t##8) SB_REF(t##9)
static void* const g_sbThunks[119] = {
    SB_REF(0) SB_REF(1) SB_REF(2) SB_REF(3) SB_REF(4) SB_REF(5) SB_REF(6) SB_REF(7) SB_REF(8) SB_REF(9)
    SB_REF10(1) SB_REF10(2) SB_REF10(3) SB_REF10(4) SB_REF10(5) SB_REF10(6) SB_REF10(7) SB_REF10(8) SB_REF10(9)
    SB_REF10(10) SB_REF(110) SB_REF(111) SB_REF(112) SB_REF(113) SB_REF(114) SB_REF(115) SB_REF(116) SB_REF(117)
    SB_REF(118)
};

// Installed last, over the add-on's own hooks, so the thunks see every call the game makes. QueryInterface,
// AddRef and Release (0-2) change no drawing state and may come from any thread: left alone.
static void sbInstall(void** vt) {
    for (int i = 3; i < 119; i++) {
        if (i == IDX_DRAWUP) continue;
        g_sbOrig[i] = vt[i];
        patch(&vt[i], g_sbThunks[i]);
    }
    patch(&vt[IDX_DRAWUP], (void*)sb_DrawUP);
    logf("shadow batching installed ([Shadows] Batch %s)", g_sbOn ? "on" : "off");
}
