// Mip level check ([Debug] Mips = 1, live). As the game fills a texture's levels (lock, write, unlock), each
// level's see-through share and the average brightness of its opaque texels are measured. Every 60 s the log
// says, for cut-out textures (partly see-through: foliage, fences), how much darker and how much thinner the small
// levels came out than the full-size one. FFXI builds its mip levels itself (the HD pack's files hold only the
// full-size image) and can average the black of see-through texels into them, which darkens distant foliage.
// Measuring only: nothing here changes a texture (the rebuild is mipfix.inc). Hooked from h_TexLock / h_TexUnlock
// in perf.inc, only while g_mipCheckOn.

// One level: lum = mean brightness of its opaque texels (0..1), cut = share of see-through texels.
struct MipLevelStat { double lum, cut; bool have; };
struct MipTexStat { MipLevelStat lv[14]; UINT levels, w, h; D3DFORMAT fmt; };
static std::map<void*, MipTexStat> g_mipTex;  // textures whose levels are still being written
static std::map<std::pair<void*, UINT>, D3DLOCKED_RECT> g_mipLocked;  // (texture, level) locked now -> its bits, for the unlock
// One finished cut-out texture for the per-minute line: level `level` against level 0.
struct MipCase { double ratio, cover; UINT w, h, levels, level; D3DFORMAT fmt; double lum0, lumK; };
static std::vector<MipCase> g_mipCases;
static unsigned g_mipOpaque, g_mipUnwritten;
static CRITICAL_SECTION g_mipLock;
static INIT_ONCE g_mipOnce = INIT_ONCE_STATIC_INIT;
// The lock is made on first use, since the first texture lock can come from any of the game's threads.
static BOOL CALLBACK mipInit(PINIT_ONCE, PVOID, PVOID*) { InitializeCriticalSection(&g_mipLock); return TRUE; }

static void rgb565(WORD c, double* o) { o[0] = ((c >> 11) & 31) / 31.0; o[1] = ((c >> 5) & 63) / 63.0; o[2] = (c & 31) / 31.0; }
// One 4x4 colour block (DXT1 layout) as its four palette colours; *clear3 is set for DXT1's 3-colour mode
// (c0 <= c1), where index 3 is see-through.
static void dxtColours(const BYTE* b, bool dxt1, double col[4][3], bool* clear3) {
    WORD c0 = *(const WORD*)b, c1 = *(const WORD*)(b + 2);
    rgb565(c0, col[0]); rgb565(c1, col[1]);
    *clear3 = false;
    if (!dxt1 || c0 > c1)
        for (int k = 0; k < 3; k++) { col[2][k] = (2 * col[0][k] + col[1][k]) / 3; col[3][k] = (col[0][k] + 2 * col[1][k]) / 3; }
    else { for (int k = 0; k < 3; k++) { col[2][k] = (col[0][k] + col[1][k]) / 2; col[3][k] = 0; } *clear3 = true; }
}
// Fills *s for one level (DXT1/3/5, A8R8G8B8, X8R8G8B8; other formats leave s->have false). Big levels are
// sampled (about 4096 blocks or 65536 texels at most) so a 1024x1024 texture costs no more than a 64x64 one.
// A texel counts as opaque at alpha 0.5 and up.
static void mipMeasure(const BYTE* bits, INT pitch, UINT w, UINT h, D3DFORMAT f, MipLevelStat* s) {
    double lum = 0, opaque = 0, total = 0;
    bool dxt = f == D3DFMT_DXT1 || f == D3DFMT_DXT3 || f == D3DFMT_DXT5;
    if (dxt) {
        UINT bw = (w + 3) / 4, bh = (h + 3) / 4, blocks = bw * bh, step = blocks > 4096 ? blocks / 4096 : 1;
        UINT bsize = f == D3DFMT_DXT1 ? 8 : 16;
        for (UINT i = 0; i < blocks; i += step) {
            const BYTE* b = bits + (size_t)(i / bw) * pitch + (size_t)(i % bw) * bsize;
            // per-texel alpha: DXT3 has explicit 4-bit alpha, DXT5 an interpolated 8-entry palette with 3-bit
            // indices, DXT1 none (its see-through comes from the colour block below)
            double alpha[16];
            if (f == D3DFMT_DXT3) for (int t = 0; t < 16; t++) alpha[t] = ((b[t / 2] >> ((t & 1) * 4)) & 15) / 15.0;
            else if (f == D3DFMT_DXT5) {
                double a[8]; a[0] = b[0] / 255.0; a[1] = b[1] / 255.0;
                if (b[0] > b[1]) for (int k = 1; k < 7; k++) a[k + 1] = ((7 - k) * a[0] + k * a[1]) / 7;
                else { for (int k = 1; k < 5; k++) a[k + 1] = ((5 - k) * a[0] + k * a[1]) / 5; a[6] = 0; a[7] = 1; }
                unsigned long long bitsA = 0; for (int k = 0; k < 6; k++) bitsA |= (unsigned long long)b[2 + k] << (8 * k);
                for (int t = 0; t < 16; t++) alpha[t] = a[(bitsA >> (3 * t)) & 7];
            } else for (int t = 0; t < 16; t++) alpha[t] = 1;
            const BYTE* cb = f == D3DFMT_DXT1 ? b : b + 8;
            double col[4][3]; bool clear3;
            dxtColours(cb, f == D3DFMT_DXT1, col, &clear3);
            DWORD idx = *(const DWORD*)(cb + 4);
            for (int t = 0; t < 16; t++) {
                int k = (idx >> (2 * t)) & 3;
                double a = clear3 && k == 3 ? 0 : alpha[t];
                total++;
                if (a >= 0.5) { opaque++; lum += 0.299 * col[k][0] + 0.587 * col[k][1] + 0.114 * col[k][2]; }
            }
        }
    } else if (f == D3DFMT_A8R8G8B8 || f == D3DFMT_X8R8G8B8) {
        UINT texels = w * h, step = texels > 65536 ? texels / 65536 : 1;
        for (UINT i = 0; i < texels; i += step) {
            DWORD p = *(const DWORD*)(bits + (size_t)(i / w) * pitch + (size_t)(i % w) * 4);
            double a = f == D3DFMT_X8R8G8B8 ? 1 : (p >> 24) / 255.0;
            total++;
            if (a >= 0.5) { opaque++; lum += (0.299 * ((p >> 16) & 255) + 0.587 * ((p >> 8) & 255) + 0.114 * (p & 255)) / 255.0; }
        }
    } else return;
    if (!total) return;
    s->have = true; s->cut = 1 - opaque / total; s->lum = opaque ? lum / opaque : 0;
}

// A level locked for writing: keep its pointer for the unlock. Part-level (rect) and read-only locks are not
// whole-level writes, so they are left out.
static void mipLocked(void* tex, UINT level, const D3DLOCKED_RECT* lr, const RECT* r, DWORD flags) {
    if (r || (flags & D3DLOCK_READONLY) || !lr || level >= 14) return;
    InitOnceExecuteOnce(&g_mipOnce, mipInit, 0, 0);
    EnterCriticalSection(&g_mipLock);
    g_mipLocked[{ tex, level }] = *lr;
    LeaveCriticalSection(&g_mipLock);
}
// A level written: measure it; the last level completes the texture. Runs before the real unlock, while the bits
// are still mapped. Level 0 starts the texture over, so a reused pointer doesn't mix two textures. Default-pool
// textures (render targets, dynamic) are skipped.
static void mipUnlocked(void* tex, UINT level) {
    InitOnceExecuteOnce(&g_mipOnce, mipInit, 0, 0);
    EnterCriticalSection(&g_mipLock);
    auto it = g_mipLocked.find({ tex, level });
    if (it == g_mipLocked.end()) { LeaveCriticalSection(&g_mipLock); return; }
    D3DLOCKED_RECT lr = it->second;
    g_mipLocked.erase(it);
    IDirect3DTexture9* t = (IDirect3DTexture9*)tex;
    D3DSURFACE_DESC d = {};
    if (FAILED(t->GetLevelDesc(level, &d)) || d.Pool == D3DPOOL_DEFAULT) { LeaveCriticalSection(&g_mipLock); return; }
    MipTexStat& s = g_mipTex[tex];
    if (level == 0) { s = MipTexStat(); s.levels = t->GetLevelCount(); s.w = d.Width; s.h = d.Height; s.fmt = d.Format; }
    mipMeasure((const BYTE*)lr.pBits, lr.Pitch, d.Width, d.Height, d.Format, &s.lv[level]);
    if (level + 1 >= s.levels && s.levels > 1 && s.lv[0].have) {
        // the smallest level still 8 texels wide (smaller ones are a few blocks of noise)
        UINT k = 0;
        for (UINT i = 1; i < s.levels && i < 14; i++) if ((s.w >> i) >= 8 && (s.h >> i) >= 8) k = i;
        // under 5% or over 95% see-through is not a cut-out; a near-black full-size level would make the ratio noise
        if (s.lv[0].cut < 0.05 || s.lv[0].cut > 0.95) g_mipOpaque++;
        else if (!k || !s.lv[k].have) g_mipUnwritten++;
        else if (s.lv[0].lum > 0.02 && g_mipCases.size() < 20000)
            g_mipCases.push_back({ s.lv[k].lum / s.lv[0].lum, (1 - s.lv[k].cut) / (1 - s.lv[0].cut), s.w, s.h, s.levels, k, s.fmt, s.lv[0].lum, s.lv[k].lum });
        g_mipTex.erase(tex);
    }
    LeaveCriticalSection(&g_mipLock);
}

// Called every frame (d3d9bias.cpp, next to mipFixLog); does nothing until a minute has passed. Prints the
// brightness buckets and the six darkest cases, then starts over.
static void mipCheckLog() {
    static DWORD last;
    DWORD now = GetTickCount();
    if (!g_mipCheckOn || now - last < 60000) return;
    last = now;
    InitOnceExecuteOnce(&g_mipOnce, mipInit, 0, 0);
    EnterCriticalSection(&g_mipLock);
    if (!g_mipCases.empty() || g_mipOpaque || g_mipUnwritten) {
        unsigned b[4] = {};
        double cover = 0;
        for (const MipCase& c : g_mipCases) { b[c.ratio >= 0.9 ? 0 : c.ratio >= 0.75 ? 1 : c.ratio >= 0.5 ? 2 : 3]++; cover += c.cover; }
        logf("mip check (last minute): %u cut-out textures, %u solid or fully see-through, %u with small levels never written",
            (unsigned)g_mipCases.size(), g_mipOpaque, g_mipUnwritten);
        if (!g_mipCases.empty()) {
            logf("  small level brightness vs full size (opaque texels): %u within 10%%, %u 10-25%% darker, %u 25-50%% darker, %u over 50%% darker; opaque cover kept %.0f%% on average",
                b[0], b[1], b[2], b[3], 100.0 * cover / g_mipCases.size());
            std::sort(g_mipCases.begin(), g_mipCases.end(), [](const MipCase& x, const MipCase& y) { return x.ratio < y.ratio; });
            char fb[24];
            for (size_t i = 0; i < g_mipCases.size() && i < 6; i++) {
                const MipCase& c = g_mipCases[i];
                logf("  darkest: %ux%u %s, %u levels: level %u brightness %.2f vs %.2f (x%.2f), opaque cover x%.2f",
                    c.w, c.h, texFmtName(c.fmt, fb, sizeof(fb)), c.levels, c.level, c.lumK, c.lum0, c.ratio, c.cover);
            }
        }
        g_mipCases.clear(); g_mipOpaque = g_mipUnwritten = 0;
    }
    // textures released half-written (or locks never unlocked) leave entries behind; drop them all once they pile up
    if (g_mipTex.size() > 4096) g_mipTex.clear();
    if (g_mipLocked.size() > 4096) g_mipLocked.clear();
    LeaveCriticalSection(&g_mipLock);
}
