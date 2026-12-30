// Cut-out mip rebuild ([Mips] Foliage = 1, live, for textures loaded from then on). When the game finishes writing
// a texture's full-size level, cut-out textures (leaves, shrubs, fences: see mipfix_core.inc) get their smaller
// levels rebuilt from it, so distant foliage keeps its colour and its density instead of thinning to nothing.
// If the game writes a smaller level itself afterwards, that write is replaced too (from the full-size level, read
// back). Only whole-level writes of managed / system-memory DXT1, DXT3 and A8R8G8B8 textures are touched.
// The maths is in mipfix_core.inc (no device, also built into merged/mipfix_test.cpp); this file is the hook side:
// catching the game's level writes (h_TexLock / h_TexUnlock and the surface hooks in perf.inc), writing the rebuilt
// levels, the per-minute log, and the cut-out set [Mips] FoliageSharpen reads at SetTexture.
#include "mipfix_core.inc"

// A rebuilt texture: its shape, and when (GetTickCount) its full-size level was written.
struct MfDone { UINT w, h, levels; D3DFORMAT fmt; DWORD at; };
static std::map<void*, MfDone> g_mfDone;  // rebuilt textures, for replacing later game writes of small levels
static std::map<std::pair<void*, UINT>, D3DLOCKED_RECT> g_mfLocked;  // (texture, level) locked for writing -> its bits
static void* g_mfPending;  // full-size level just unlocked: write its smaller levels right after the real unlock
// The last rebuilt chain (levels 0..n-1, decoded), kept so the game's own small-level writes that follow the
// full-size one can be replaced without decoding level 0 again.
static std::vector<std::vector<MfPix>> g_mfChain;
static void* g_mfChainTex;  // whose chain g_mfChain holds
static MfDone g_mfPendingInfo;
// per-minute counters (mipFixLog)
static unsigned g_mfBuilt, g_mfSkipped, g_mfGameLevels, g_mfFailed;
static std::map<std::string, unsigned> g_mfKinds;  // full-size level writes seen, by format / pool / mips
static unsigned g_mfRectLocks, g_mfSmallWrites;  // part-level locks (not rebuilt), game writes of levels 1+
static double g_mfMs;  // time spent decoding / rebuilding / encoding
static unsigned g_mfSharpDraws;  // draws with stage 0 or 1 at a moved mip level ([Mips] Sharpen / FoliageSharpen)
static CRITICAL_SECTION g_mfLock;
static INIT_ONCE g_mfOnce = INIT_ONCE_STATIC_INIT;
// made on first use: the first texture lock can come from any of the game's threads
static BOOL CALLBACK mfInit(PINIT_ONCE, PVOID, PVOID*) { InitializeCriticalSection(&g_mfLock); return TRUE; }
// milliseconds, for g_mfMs
static double mfNow() { LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return c.QuadPart * 1000.0 / f.QuadPart; }

// A level locked for writing: remember where its bits are, for mfUnlocked. Part-level (rect) locks are only
// counted: a rebuild needs the whole level.
static void mfLocked(void* tex, UINT level, const D3DLOCKED_RECT* lr, const RECT* r, DWORD flags) {
    if ((flags & D3DLOCK_READONLY) || !lr) return;
    if (r) { g_mfRectLocks++; return; }
    InitOnceExecuteOnce(&g_mfOnce, mfInit, 0, 0);
    EnterCriticalSection(&g_mfLock);
    g_mfLocked[{ tex, level }] = *lr;
    LeaveCriticalSection(&g_mfLock);
}

// Textures found to be cut-outs, for [Mips] FoliageSharpen (sampled that many levels sharper, at their full size
// at 16). Keyed by pointer; a texture's full-size write re-decides it, so a reused address doesn't inherit it.
static SRWLOCK g_mfCutLock = SRWLOCK_INIT;
static std::set<void*> g_mfCut;
static void mfMarkCut(void* tex, bool cut) {
    AcquireSRWLockExclusive(&g_mfCutLock);
    if (cut) g_mfCut.insert(tex); else g_mfCut.erase(tex);
    ReleaseSRWLockExclusive(&g_mfCutLock);
}
static bool mfIsCut(void* tex) {
    AcquireSRWLockShared(&g_mfCutLock);
    bool r = g_mfCut.count(tex) != 0;
    ReleaseSRWLockShared(&g_mfCutLock);
    return r;
}

// Builds g_mfChain for `tex` from full-size texels and records whether it is a cut-out. False (chain dropped)
// when it isn't one.
static bool mfBuild(void* tex, const BYTE* bits, INT pitch, const MfDone& info) {
    std::vector<MfPix> lv0;
    mfDecode(bits, pitch, info.w, info.h, info.fmt, lv0);
    MfCut c = mfMeasure(lv0);
    if (g_mipCheckOn) {  // [Debug] Mips: every full-size level the rebuild looks at
        size_t hist[17] = {};
        for (const MfPix& q : lv0) hist[q.a * 16 / 255]++;
        char hb[200] = ""; size_t at = 0;
        for (int i = 0; i < 17 && at < sizeof(hb) - 12; i++)
            if (hist[i]) at += sprintf_s(hb + at, sizeof(hb) - at, " %d:%.0f%%", i, 100.0 * hist[i] / lv0.size());
        char fb[24];
        logf("  mips: %ux%u %s, %u levels, top alpha %d, passing %.0f%%, %s; alpha/16 shares%s", info.w, info.h,
            texFmtName(info.fmt, fb, sizeof(fb)), info.levels, c.top, c.cover * 100, c.cutout ? "cut-out" : "not cut-out", hb);
    }
    mfMarkCut(tex, c.cutout);
    if (!c.cutout) { g_mfChainTex = nullptr; return false; }
    mfBuildChain(lv0, info.w, info.h, info.levels, c, info.fmt, g_mfChain);
    g_mfChainTex = tex;
    return true;
}

// Before the real unlock (the game's pointer is still valid). Returns true when levels should be written after it.
// Level 0 of a qualifying texture: decode, decide, build the chain (written by mfAfterUnlock). Level 1+ of a
// recently rebuilt texture (mipFixLog forgets them 30 s on): the game's own small level is overwritten in place,
// before it reaches the GPU.
// Dynamic textures are left alone (the game rewrites them all the time).
static bool mfUnlocked(void* tex, UINT level) {
    InitOnceExecuteOnce(&g_mfOnce, mfInit, 0, 0);
    EnterCriticalSection(&g_mfLock);
    auto it = g_mfLocked.find({ tex, level });
    if (it == g_mfLocked.end()) { LeaveCriticalSection(&g_mfLock); return false; }
    D3DLOCKED_RECT lr = it->second;
    g_mfLocked.erase(it);
    IDirect3DTexture9* t = (IDirect3DTexture9*)tex;
    D3DSURFACE_DESC d = {};
    bool after = false;
    bool got = SUCCEEDED(t->GetLevelDesc(level, &d));
    if (got && level == 0) {  // what reaches the rebuild, by kind, for the per-minute line
        char fb[24], key[96];
        sprintf_s(key, "%s %s%s", texFmtName(d.Format, fb, sizeof(fb)), poolName(d.Pool), t->GetLevelCount() > 1 ? " mipped" : " 1 level");
        g_mfKinds[key]++;
        mfMarkCut(tex, false);  // decided again below if it qualifies
    }
    if (got && d.Pool != D3DPOOL_DEFAULT && mfFormatOk(d.Format) && !(d.Usage & D3DUSAGE_DYNAMIC)) {
        double t0 = mfNow();
        if (level == 0) {
            MfDone info = { d.Width, d.Height, t->GetLevelCount(), d.Format, GetTickCount() };
            g_mfDone.erase(tex);
            if (info.levels > 1 && d.Width >= 8 && d.Height >= 8) {
                if (mfBuild(tex, (const BYTE*)lr.pBits, lr.Pitch, info)) { g_mfPending = tex; g_mfPendingInfo = info; after = true; }
                else g_mfSkipped++;
            }
        } else {
            g_mfSmallWrites++;
            auto dn = g_mfDone.find(tex);
            if (dn != g_mfDone.end() && dn->second.fmt == d.Format && level < dn->second.levels) {
                // the game wrote a small level itself: replace it from the full-size level
                bool ok = g_mfChainTex == tex;
                if (!ok) {  // another texture was rebuilt in between: read our level 0 back and build again
                    D3DLOCKED_RECT l0;
                    if (SUCCEEDED(o_TexLock(tex, 0, &l0, nullptr, D3DLOCK_READONLY))) {
                        ok = mfBuild(tex, (const BYTE*)l0.pBits, l0.Pitch, dn->second);
                        o_TexUnlock(tex, 0);
                    }
                }
                if (ok && g_mfChain.size() > level && g_mfChain[level].size() == (size_t)d.Width * d.Height) {
                    mfEncode(g_mfChain[level], d.Width, d.Height, d.Format, (BYTE*)lr.pBits, lr.Pitch);
                    g_mfGameLevels++;
                }
            }
        }
        g_mfMs += mfNow() - t0;
    }
    LeaveCriticalSection(&g_mfLock);
    return after;
}

// After the real unlock of the full-size level: write every smaller level from the chain. Only runs after
// mfUnlocked returned true, so g_mfLock is already initialised.
static void mfAfterUnlock(void* tex) {
    EnterCriticalSection(&g_mfLock);
    if (g_mfPending == tex && g_mfChainTex == tex) {
        double t0 = mfNow();
        const MfDone& info = g_mfPendingInfo;
        bool ok = true;
        for (UINT k = 1; k < info.levels && k < g_mfChain.size(); k++) {
            D3DSURFACE_DESC d = {};
            D3DLOCKED_RECT lr;
            if (FAILED(((IDirect3DTexture9*)tex)->GetLevelDesc(k, &d)) || g_mfChain[k].size() != (size_t)d.Width * d.Height ||
                FAILED(o_TexLock(tex, k, &lr, nullptr, 0))) { ok = false; break; }
            mfEncode(g_mfChain[k], d.Width, d.Height, d.Format, (BYTE*)lr.pBits, lr.Pitch);
            o_TexUnlock(tex, k);
        }
        if (ok) { g_mfBuilt++; g_mfDone[tex] = info; } else g_mfFailed++;
        g_mfMs += mfNow() - t0;
    }
    g_mfPending = nullptr;
    LeaveCriticalSection(&g_mfLock);
}

// Called every frame (d3d9bias.cpp, after mipCheckLog); once a minute logs and resets the counters, and trims
// what the rebuild keeps around.
static void mipFixLog() {
    static DWORD last;
    DWORD now = GetTickCount();
    if (now - last < 60000) return;
    last = now;
    InitOnceExecuteOnce(&g_mfOnce, mfInit, 0, 0);
    EnterCriticalSection(&g_mfLock);
    if (g_mfBuilt || g_mfFailed || g_mfGameLevels || g_mfSkipped || g_mfRectLocks || g_mfSmallWrites)
        logf("cut-out mips (last minute): %u textures rebuilt, %u game-written small levels replaced (of %u small-level writes), %u failed, %u textures not cut-out, %u part-level locks, %.0f ms",
            g_mfBuilt, g_mfGameLevels, g_mfSmallWrites, g_mfFailed, g_mfSkipped, g_mfRectLocks, g_mfMs);
    if (g_mfSharpDraws) logf("  textures at moved mip levels in %u draws", g_mfSharpDraws);
    g_mfSharpDraws = 0;
    if (!g_mfKinds.empty()) {
        std::string s;
        for (auto& k : g_mfKinds) { char b[128]; sprintf_s(b, "%s%s x%u", s.empty() ? "" : ", ", k.first.c_str(), k.second); s += b; }
        logf("  texture writes seen: %s", s.c_str());
        g_mfKinds.clear();
    }
    g_mfBuilt = g_mfGameLevels = g_mfFailed = g_mfSkipped = g_mfRectLocks = g_mfSmallWrites = 0; g_mfMs = 0;
    for (auto it = g_mfDone.begin(); it != g_mfDone.end();)  // the game writes its levels right after the first
        if (now - it->second.at > 30000) it = g_mfDone.erase(it); else ++it;
    if (g_mfLocked.size() > 4096) g_mfLocked.clear();
    // the cached chain is only worth its memory while its texture can still get small-level writes
    if (g_mfChainTex && g_mfDone.find(g_mfChainTex) == g_mfDone.end()) { g_mfChain.clear(); g_mfChain.shrink_to_fit(); g_mfChainTex = nullptr; }
    LeaveCriticalSection(&g_mfLock);
}
