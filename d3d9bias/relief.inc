// [Bump] Relief (live, 0 = off = the game's own shader): normal-mapped surfaces drawn with relief.hlsl, lit the right
// way round, from the original height maps where we know them.
// FFXI builds its normal maps at load from 8-bit height maps in its DATs and compresses them to DXT3, which costs about
// half of what the red channel holds. The file relief.bin (made offline by relief\build_index.py, in
// %LOCALAPPDATA%\FFXIChain) lists every height map with 512 sampled slopes. A normal map drawn for the first time is
// matched against the ones of its size, a worker thread checks the best few against the heights themselves, and the
// winner's slopes go into an uncompressed texture on sampler 7. No match: the game's map is used, turned the right way.
// Relief from an HD height map is held to the strength of the game's own map of that name, whatever its size.
// [Bump] Extend (live, 0 = off): opaque lit zone surfaces without a normal map get relief from their own colour texture,
// the way the game's height maps were made (height = 0.28 x brightness), through ffpp.inc.
// Heights of our own (relief_fix.bin, relief\materials\build_fix.py) replace the game's where relief.bin points at them
// (RelEntry.fix): made from what each part of the picture is, so paint, cloth and glass stay flat.
// relief_own.bin lists colour textures the game gives no bumps that have heights of ours: they get them with Relief alone.
// Threads: the render thread samples textures and creates ours; the worker does files and maths. g_relLock guards the queues.

#define XXH_INLINE_ALL
#include "xxhash.h"
static const float REL_RANGE = 4.0f;      // slope that fills a V16U16 texel (relief.hlsl multiplies by it)
static const int REL_MAX_SIDE = 1024;     // bigger height maps are averaged down
static const size_t REL_BUDGET = 256u << 20;  // texture bytes kept; past it, maps unused for 20 s go
static const int REL_GRID = 64;           // the live map is sampled at REL_GRID^2 points for the full check

struct RelEntry { DWORD path, off; WORD w, h, vw, vh; float rms; DWORD fix; char name[16]; signed char sig[512]; };
static_assert(sizeof(RelEntry) == 552, "relief.bin entry");
static std::vector<RelEntry> g_relIndex; static std::vector<char> g_relPaths;  // worker thread only
static std::unordered_map<DWORD, std::vector<int>> g_relBySize;                // (w << 16) | h -> entries; worker only

struct RelJob { DWORD id; int kind; int w, h; D3DFORMAT fmt; std::vector<float> nx, ny; std::vector<BYTE> px; UINT pitch; DWORD fix; WORD fw, fh; };
struct RelLevel { int w, h; std::vector<short> uv; };
static size_t g_relQueued, g_relHashed;  // render thread: colour bytes at the worker; bytes hashed for new ids this frame
struct RelDone { DWORD id; int kind; size_t px; bool cut, own; std::vector<RelLevel> mips; char note[200]; };
struct RelTex { IDirect3DTexture9* tex; int state; DWORD used; size_t bytes; bool cut, own; };  // state 0 waiting, 1 ready, 2 none, 3 not on our list and Extend was off
static std::unordered_map<unsigned long long, RelTex> g_relTex;  // (kind << 32) | texture id; render thread
static std::deque<RelJob> g_relJobs; static std::deque<RelDone> g_relDone;
static CRITICAL_SECTION g_relLock; static HANDLE g_relWake; static bool g_relStarted;
static size_t g_relBytes; static unsigned g_relWaiting, g_relDraws, g_relMapped, g_relFound, g_relMissing;

// Heights 0..1 -> slopes: the client's Sobel sums (1-2-1, not divided), wrapping.
static void relSobel(const std::vector<float>& h, int w, int hh, std::vector<float>& su, std::vector<float>& sv) {
    su.resize(h.size()); sv.resize(h.size());
    for (int y = 0; y < hh; y++) {
        const float *a = &h[(size_t)((y + hh - 1) % hh) * w], *b = &h[(size_t)y * w], *c = &h[(size_t)((y + 1) % hh) * w];
        for (int x = 0; x < w; x++) {
            int l = x ? x - 1 : w - 1, r = x + 1 < w ? x + 1 : 0;
            su[(size_t)y * w + x] = (a[r] - a[l]) + 2 * (b[r] - b[l]) + (c[r] - c[l]);
            sv[(size_t)y * w + x] = (c[l] - a[l]) + 2 * (c[x] - a[x]) + (c[r] - a[r]);
        }
    }
}
static float relRms(const std::vector<float>& a, const std::vector<float>& b) {
    double s = 0; for (size_t i = 0; i < a.size(); i++) s += (double)a[i] * a[i] + (double)b[i] * b[i];
    return a.empty() ? 0 : (float)sqrt(s / a.size());
}
// The heights are whole steps of 1/255 and most maps use under 40 of them, so slopes come in stairs. Smooth, but never
// by more than the half step the rounding took: every texel still rounds to the height in the file.
static void relUnround(std::vector<float>& h, int w, int hh) {
    const std::vector<float> src = h; std::vector<float> t(h.size());
    const float half = 0.499f / 255;
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < hh; y++) {
            const float *a = &h[(size_t)((y + hh - 1) % hh) * w], *b = &h[(size_t)y * w], *c = &h[(size_t)((y + 1) % hh) * w];
            for (int x = 0; x < w; x++) {
                int l = x ? x - 1 : w - 1, r = x + 1 < w ? x + 1 : 0; size_t i = (size_t)y * w + x;
                float v = (a[l] + a[r] + c[l] + c[r] + 2 * (a[x] + c[x] + b[l] + b[r]) + 4 * b[x]) / 16;
                t[i] = v < src[i] - half ? src[i] - half : v > src[i] + half ? src[i] + half : v;
            }
        }
        h.swap(t);
    }
}
static void relHalve(std::vector<float>& a, int w, int h) {  // one box-averaged level down (sides may be 1)
    int nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1; std::vector<float> o((size_t)nw * nh);
    for (int y = 0; y < nh; y++) for (int x = 0; x < nw; x++) {
        int x0 = w > 1 ? x * 2 : 0, x1 = w > 1 ? x0 + 1 : 0, y0 = h > 1 ? y * 2 : 0, y1 = h > 1 ? y0 + 1 : 0;
        o[(size_t)y * nw + x] = (a[(size_t)y0 * w + x0] + a[(size_t)y0 * w + x1] + a[(size_t)y1 * w + x0] + a[(size_t)y1 * w + x1]) / 4;
    }
    a.swap(o);
}
// Same strength at any size. vw x vh, vrms: the game's own map. The part of the relief that map could hold is scaled to
// its strength; what only the bigger map holds is kept, at most 0.7 as strong.
static void relLevelStrength(std::vector<float>& su, std::vector<float>& sv, int w, int h, int vw, int vh, float vrms) {
    if (vrms <= 0) return;
    int fx = vw ? w / vw : 0, fy = vh ? h / vh : 0;
    if (fx < 1 || fy < 1 || (fx == 1 && fy == 1) || w % vw || h % vh) {  // same size (or no whole ratio): one factor
        float r = relRms(su, sv); if (r <= 0) return;
        float k = vrms / r; k = k < 0.25f ? 0.25f : k > 2.5f ? 2.5f : k;
        if (fabsf(k - 1) > 0.02f) for (size_t i = 0; i < su.size(); i++) { su[i] *= k; sv[i] *= k; }
        return;
    }
    std::vector<float>* ch[2] = { &su, &sv }; std::vector<float> coarse[2], wide[2];
    for (int c = 0; c < 2; c++) {
        coarse[c].assign((size_t)vw * vh, 0); wide[c].resize(su.size());
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) coarse[c][(size_t)(y / fy) * vw + x / fx] += (*ch[c])[(size_t)y * w + x];
        for (float& v : coarse[c]) v /= fx * fy;
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {  // back up, bilinear and wrapping
            float px = (x + 0.5f) / fx - 0.5f, py = (y + 0.5f) / fy - 0.5f; int x0 = (int)floorf(px), y0 = (int)floorf(py); float tx = px - x0, ty = py - y0;
            int xa = (x0 + vw) % vw, xb = (x0 + 1) % vw, ya = (y0 + vh) % vh, yb = (y0 + 1) % vh; const std::vector<float>& C = coarse[c];
            wide[c][(size_t)y * w + x] = (C[(size_t)ya * vw + xa] * (1 - tx) + C[(size_t)ya * vw + xb] * tx) * (1 - ty) + (C[(size_t)yb * vw + xa] * (1 - tx) + C[(size_t)yb * vw + xb] * tx) * ty;
        }
        for (size_t i = 0; i < su.size(); i++) (*ch[c])[i] -= wide[c][i];
    }
    float rc = relRms(coarse[0], coarse[1]), rf = relRms(su, sv), top = 2.0f * (fx > fy ? fx : fy);
    float kc = rc > 0 ? vrms / rc : 1; if (kc > top) kc = top;
    float kf = rf > 0 ? 0.7f * vrms / rf : 1; if (kf > kc) kf = kc;
    for (int c = 0; c < 2; c++) for (size_t i = 0; i < su.size(); i++) (*ch[c])[i] = wide[c][i] * kc + (*ch[c])[i] * kf;
}
// Slopes -> V16U16 levels down to 1x1. The average of slopes is the slope of the averaged surface, so nothing needs renormalising.
static void relMips(std::vector<float> su, std::vector<float> sv, int w, int h, std::vector<RelLevel>& out) {
    for (;;) {
        RelLevel l; l.w = w; l.h = h; l.uv.resize(su.size() * 2);
        auto q = [](float v) { v = v / REL_RANGE * 32767; return (short)(v < -32767 ? -32767 : v > 32767 ? 32767 : v < 0 ? v - 0.5f : v + 0.5f); };
        for (size_t i = 0; i < su.size(); i++) { l.uv[i * 2] = q(su[i]); l.uv[i * 2 + 1] = q(sv[i]); }
        out.push_back(std::move(l));
        if (w == 1 && h == 1) return;
        relHalve(su, w, h); relHalve(sv, w, h); w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1;
    }
}

// Texel of a locked level 0 as RGBA 0..255 (DXT1/3/5 and 32-bit).
static bool relTexel(const BYTE* p, int pitch, D3DFORMAT f, int x, int y, int* c) {
    if (f == D3DFMT_A8R8G8B8 || f == D3DFMT_X8R8G8B8) { const BYTE* q = p + (size_t)y * pitch + x * 4; c[0] = q[2]; c[1] = q[1]; c[2] = q[0]; c[3] = f == D3DFMT_X8R8G8B8 ? 255 : q[3]; return true; }
    bool d1 = f == D3DFMT_DXT1;
    if (!d1 && f != D3DFMT_DXT3 && f != D3DFMT_DXT5 && f != D3DFMT_DXT2 && f != D3DFMT_DXT4) return false;
    const BYTE* b = p + (size_t)(y / 4) * pitch + (x / 4) * (d1 ? 8 : 16); int k = (y & 3) * 4 + (x & 3);
    c[3] = 255;
    if (f == D3DFMT_DXT3 || f == D3DFMT_DXT2) c[3] = ((b[k / 2] >> (4 * (k & 1))) & 15) * 17;
    else if (!d1) {
        unsigned long long bits = 0; for (int i = 0; i < 6; i++) bits |= (unsigned long long)b[2 + i] << (8 * i);
        int a0 = b[0], a1 = b[1], s = (int)(bits >> (3 * k)) & 7;
        c[3] = s == 0 ? a0 : s == 1 ? a1 : a0 > a1 ? ((8 - s) * a0 + (s - 1) * a1) / 7 : s == 6 ? 0 : s == 7 ? 255 : ((6 - s) * a0 + (s - 1) * a1) / 5;
    }
    if (!d1) b += 8;
    int c0 = b[0] | b[1] << 8, c1 = b[2] | b[3] << 8, i = (b[4 + k / 4] >> (2 * (k & 3))) & 3;
    int e0[3] = { (c0 >> 11) * 255 / 31, ((c0 >> 5) & 63) * 255 / 63, (c0 & 31) * 255 / 31 }, e1[3] = { (c1 >> 11) * 255 / 31, ((c1 >> 5) & 63) * 255 / 63, (c1 & 31) * 255 / 31 };
    for (int n = 0; n < 3; n++) c[n] = i == 0 ? e0[n] : i == 1 ? e1[n] : d1 && c0 <= c1 ? (i == 2 ? (e0[n] + e1[n]) / 2 : 0) : i == 2 ? (2 * e0[n] + e1[n]) / 3 : (e0[n] + 2 * e1[n]) / 3;
    if (d1 && c0 <= c1 && i == 3) c[3] = 0;
    return true;
}

static void relFolder(char* out, size_t n, const char* name) {
    DWORD k = GetEnvironmentVariableA("FFXICHAIN_RELIEF", out, (DWORD)n);  // tests point this elsewhere
    if (!k || k > n - 40) { k = GetEnvironmentVariableA("LOCALAPPDATA", out, (DWORD)n); if (!k || k > n - 60) { out[0] = 0; return; } strcat_s(out, n, "\\FFXIChain"); }
    strcat_s(out, n, "\\"); strcat_s(out, n, name);
}
static bool relLoadIndex(char* note, size_t nn) {
    char path[MAX_PATH]; relFolder(path, sizeof path, "relief.bin");
    FILE* f = path[0] ? _fsopen(path, "rb", _SH_DENYNO) : 0; char magic[4]; DWORD n = 0, pb = 0;
    if (!f) { sprintf_s(note, nn, "no height map list (%s): the game's normal maps are used", path); return false; }
    _fseeki64(f, 0, SEEK_END); long long size = _ftelli64(f); _fseeki64(f, 0, SEEK_SET);
    bool ok = fread(magic, 1, 4, f) == 4 && !memcmp(magic, "RLF1", 4) && fread(&n, 4, 1, f) == 1 && fread(&pb, 4, 1, f) == 1 && n < 200000 && pb && size == 12 + (long long)n * 552 + pb;
    if (ok) { g_relIndex.resize(n); g_relPaths.resize(pb); ok = fread(g_relIndex.data(), 552, n, f) == n && fread(g_relPaths.data(), 1, pb, f) == pb && !g_relPaths.back(); }
    fclose(f);
    if (!ok) { g_relIndex.clear(); sprintf_s(note, nn, "%s is damaged: the game's normal maps are used", path); return false; }
    for (DWORD i = 0; i < n; i++) if (g_relIndex[i].path < pb) g_relBySize[(DWORD)g_relIndex[i].w << 16 | g_relIndex[i].h].push_back(i);
    sprintf_s(note, nn, "%lu height maps listed in %s", n, path);
    return true;
}

// Colour textures with heights of ours (relief_own.bin, relief\materials\build_fix.py): sorted by XXH3 of level 0. Read once,
// by the render thread, before the first use.
struct RelOwn { unsigned long long hash; DWORD fix; WORD w, h; };
static_assert(sizeof(RelOwn) == 16, "relief_own.bin entry");
static std::vector<RelOwn> g_relOwn; static bool g_relOwnRead;
// g_relOwnDraw (ffpp.inc): the last relFor(.., 1) found one of these, so Extend does not scale it
static bool relOwnAny() {
    if (!g_relOwnRead) {
        g_relOwnRead = true; char path[MAX_PATH]; relFolder(path, sizeof path, "relief_own.bin");
        FILE* f = path[0] ? _fsopen(path, "rb", _SH_DENYNO) : 0;
        if (f) {
            char magic[4]; DWORD n = 0; fseek(f, 0, SEEK_END); long size = ftell(f); fseek(f, 0, SEEK_SET);
            bool ok = fread(magic, 1, 4, f) == 4 && !memcmp(magic, "ROW1", 4) && fread(&n, 4, 1, f) == 1 && n < 1000000 && size == 8 + (long)n * 16;
            if (ok) { g_relOwn.resize(n); ok = fread(g_relOwn.data(), 16, n, f) == n; }
            if (!ok) g_relOwn.clear();
            fclose(f); logf("relief: %u textures with bumps of our own%s", (unsigned)g_relOwn.size(), ok ? "" : " (relief_own.bin is damaged)");
        }
    }
    return !g_relOwn.empty();
}
static const RelOwn* relOwnFind(unsigned long long h) {
    auto it = std::lower_bound(g_relOwn.begin(), g_relOwn.end(), h, [](const RelOwn& a, unsigned long long b) { return a.hash < b; });
    return it != g_relOwn.end() && it->hash == h ? &*it : 0;
}

// Zone geometry's textures (relief_zone.bin, relief\build_zone_list.py): sorted XXH3 of level 0. Worker only.
static std::vector<unsigned long long> g_relZone;
static void relLoadZone() {
    char path[MAX_PATH]; relFolder(path, sizeof path, "relief_zone.bin");
    FILE* f = path[0] ? _fsopen(path, "rb", _SH_DENYNO) : 0; if (!f) { logf("relief: no zone texture list; [Bump] Extend finds nothing"); return; }
    fseek(f, 0, SEEK_END); long n = ftell(f) / 8; fseek(f, 0, SEEK_SET);
    if (n > 0 && n < 4000000) { g_relZone.resize(n); if (fread(g_relZone.data(), 8, n, f) != (size_t)n) g_relZone.clear(); }
    fclose(f); logf("relief: %u zone textures listed", (unsigned)g_relZone.size());
}

static double relCorr(const float* a, const float* b, size_t n) {
    double ma = 0, mb = 0, ab = 0, aa = 0, bb = 0;
    for (size_t i = 0; i < n; i++) { ma += a[i]; mb += b[i]; } ma /= n; mb /= n;
    for (size_t i = 0; i < n; i++) { double x = a[i] - ma, y = b[i] - mb; ab += x * y; aa += x * x; bb += y * y; }
    return aa > 0 && bb > 0 ? ab / sqrt(aa * bb) : 0;
}
static bool relHeights(const RelEntry& e, std::vector<float>& h) {  // read and check one map's heights
    FILE* f = _fsopen(&g_relPaths[e.path], "rb", _SH_DENYNO); if (!f) return false;
    BYTE hd[48]; size_t n = (size_t)e.w * e.h; std::vector<BYTE> b(n);
    bool ok = !_fseeki64(f, (long long)e.off - 48, SEEK_SET) && fread(hd, 1, 48, f) == 48 && *(WORD*)(hd + 20) == e.w && *(WORD*)(hd + 22) == e.h &&
        (hd[4] & 0x7F) == 0x5D && !memcmp(hd + 32, e.name, 16) && fread(b.data(), 1, n, f) == n;
    fclose(f);
    if (ok) { h.resize(n); for (size_t i = 0; i < n; i++) h[i] = b[i] / 255.0f; }
    return ok;
}

// Our own heights for a map, 16 bits a texel around 0 (relief_fix.bin; e.fix is the record's place there). Their strength is final.
static bool relFixed(DWORD fix, WORD w, WORD hh, std::vector<float>& h) {
    if (!fix) return false;
    char path[MAX_PATH]; relFolder(path, sizeof path, "relief_fix.bin");
    FILE* f = path[0] ? _fsopen(path, "rb", _SH_DENYNO) : 0; if (!f) return false;
    char magic[4]; WORD wh[2]; size_t n = (size_t)w * hh; std::vector<short> b(n);
    bool ok = fread(magic, 1, 4, f) == 4 && !memcmp(magic, "RFX1", 4) && !fseek(f, fix, SEEK_SET) && fread(wh, 2, 2, f) == 2 && wh[0] == w && wh[1] == hh && fread(b.data(), 2, n, f) == n;
    fclose(f);
    if (ok) { h.resize(n); for (size_t i = 0; i < n; i++) h[i] = b[i] * (0.5f / 32767); }
    return ok;
}

// A live normal map (its samples in the job): the height map it was made from, as finished levels.
static void relMatch(const RelJob& j, RelDone& d) {
    auto it = g_relBySize.find((DWORD)j.w << 16 | j.h);
    if (it == g_relBySize.end()) { sprintf_s(d.note, "no height map of its size"); return; }
    // the signature's 16 x 16 points are every fourth of ours: same texel only when the grids line up, so they are sent apart
    const float *sy = &j.ny[REL_GRID * REL_GRID], *sx = &j.nx[REL_GRID * REL_GRID];
    std::vector<std::pair<double, int>> c;
    for (int i : it->second) {
        float a[256], b[256]; const RelEntry& e = g_relIndex[i];
        for (int k = 0; k < 256; k++) { a[k] = e.sig[k]; b[k] = e.sig[256 + k]; }
        double s = 0.6 * relCorr(sy, a, 256) + 0.4 * relCorr(sx, b, 256);
        if (s > 0.35) c.push_back({ s, i });
    }
    std::sort(c.rbegin(), c.rend());
    double best = 0, bg = 0, seen = 0; int bi = -1; std::vector<float> h, bh, su, sv, px(REL_GRID * REL_GRID), py(REL_GRID * REL_GRID);
    for (size_t k = 0; k < c.size() && k < 6; k++) {
        const RelEntry& e = g_relIndex[c[k].second];
        if (!relHeights(e, h)) continue;
        for (int y = 0; y < REL_GRID; y++) for (int x = 0; x < REL_GRID; x++) {  // relSobel at the sampled points only
            int cx = x * e.w / REL_GRID, cy = y * e.h / REL_GRID, l = cx ? cx - 1 : e.w - 1, rr = cx + 1 < e.w ? cx + 1 : 0;
            const float *a = &h[(size_t)((cy + e.h - 1) % e.h) * e.w], *b = &h[(size_t)cy * e.w], *q = &h[(size_t)((cy + 1) % e.h) * e.w];
            float u = (a[rr] - a[l]) + 2 * (b[rr] - b[l]) + (q[rr] - q[l]), v = (q[l] - a[l]) + 2 * (q[cx] - a[cx]) + (q[rr] - a[rr]), n = 1 / sqrtf(u * u + v * v + 1);
            py[y * REL_GRID + x] = -u * n; px[y * REL_GRID + x] = -v * n;
        }
        double g = relCorr(py.data(), j.ny.data(), py.size()), r = relCorr(px.data(), j.nx.data(), px.size());
        if (g > seen) seen = g;
        if (g + r > best && (g > 0.75 || (r > 0.75 && g > 0.4))) { best = g + r; bg = g; bi = c[k].second; bh.swap(h); }
    }
    if (bi < 0) { sprintf_s(d.note, "%dx%d: no height map fits (%u of its size, best signature %.2f, best check %.2f)", j.w, j.h, (unsigned)it->second.size(), c.empty() ? 0.0 : c[0].first, seen); return; }
    const RelEntry& e = g_relIndex[bi]; int w = e.w, hh = e.h;
    if (w <= REL_MAX_SIDE && hh <= REL_MAX_SIDE && relFixed(e.fix, e.w, e.h, bh)) {
        relSobel(bh, w, hh, su, sv); relMips(su, sv, w, hh, d.mips);
        char nm[17] = {}; memcpy(nm, e.name + 8, 8);
        sprintf_s(d.note, "our heights '%s' %dx%d, fit %.2f %.2f, rms slope %.3f (the game's %.3f)", nm, w, hh, bg, best - bg, relRms(su, sv), e.rms);
        return;
    }
    relSobel(bh, w, hh, su, sv); float raw = relRms(su, sv);
    bool same = w == e.vw && hh == e.vh && fabsf(raw - e.rms) < 0.02f * e.rms;  // the game's own map: its strength is right as it is
    if (w <= REL_MAX_SIDE && hh <= REL_MAX_SIDE) relUnround(bh, w, hh);  // averaging down does the same job
    while (w > REL_MAX_SIDE || hh > REL_MAX_SIDE) { relHalve(bh, w, hh); w = w > 1 ? w / 2 : 1; hh = hh > 1 ? hh / 2 : 1; }
    relSobel(bh, w, hh, su, sv);
    if (!same) relLevelStrength(su, sv, w, hh, e.vw, e.vh, e.rms);
    char nm[17] = {}; memcpy(nm, e.name + 8, 8);
    relMips(su, sv, w, hh, d.mips);
    sprintf_s(d.note, "heights '%s' %dx%d (the game's %dx%d), fit %.2f %.2f, rms slope %.3f -> %.3f", nm, e.w, e.h, e.vw, e.vh, bg, best - bg, raw, relRms(su, sv));
}

// [Bump] Extend: heights from the colour texture's brightness, as the game's own were made (0.28 x, fitted on 500 pairs),
// with the strength it has at no more than 256 texels a side, the size the game's textures had, whatever the HD one is.
static void relFromColour(const RelJob& j, RelDone& d) {
    int f = 1; while (j.w / f > 512 || j.h / f > 512) f *= 2;
    int w = j.w / f, h = j.h / f; std::vector<float> hm((size_t)w * h), su, sv; int c[4]; size_t clear = 0, seen = 0;
    int step = f > 2 ? f / 2 : 1;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        float s = 0; int n = 0;
        for (int dy = 0; dy < f; dy += step) for (int dx = 0; dx < f; dx += step) {
            if (!relTexel(j.px.data(), j.pitch, j.fmt, x * f + dx, y * f + dy, c)) { sprintf_s(d.note, "format %u not read", (unsigned)j.fmt); return; }
            s += 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2]; n++; seen++; clear += c[3] < 96;
        }
        hm[(size_t)y * w + x] = 0.28f * s / n / 255;
    }
    d.cut = clear * 200 > seen;  // cut out where alpha testing is on (foliage, grilles); means nothing where it is off
    relSobel(hm, w, h, su, sv);
    int vw = w, vh = h; while (vw > 256 || vh > 256) { vw /= 2; vh /= 2; }
    // the strength its brightness gives at that size, but never above a typical map of the game's
    std::vector<float> v = hm, a, b; int tw = w, th = h; while (tw > vw) { relHalve(v, tw, th); tw /= 2; th /= 2; }
    relSobel(v, tw, th, a, b); float r = relRms(a, b), before = relRms(su, sv), cap = 0.12f;
    if (r < 0.004f) { sprintf_s(d.note, "too even for relief"); return; }
    relLevelStrength(su, sv, w, h, tw, th, r > cap ? cap : r);
    relMips(su, sv, w, h, d.mips);
    sprintf_s(d.note, "from its colours, %dx%d of %dx%d, rms slope %.3f -> %.3f", w, h, j.w, j.h, before, relRms(su, sv));
}

static void relFromOwn(const RelJob& j, RelDone& d) {
    std::vector<float> h, su, sv; d.own = true;
    if (!relFixed(j.fix, j.fw, j.fh, h)) { sprintf_s(d.note, "our heights can't be read"); return; }
    relSobel(h, j.fw, j.fh, su, sv); relMips(su, sv, j.fw, j.fh, d.mips);
    sprintf_s(d.note, "our own bumps, %dx%d for %dx%d, rms slope %.3f", j.fw, j.fh, j.w, j.h, relRms(su, sv));
}

static DWORD WINAPI relWorker(LPVOID) {
    char note[MAX_PATH + 100]; relLoadIndex(note, sizeof note); logf("relief: %s", note);
    for (;;) {
        RelJob j; bool have = false;
        EnterCriticalSection(&g_relLock);
        if (!g_relJobs.empty()) { j = std::move(g_relJobs.front()); g_relJobs.pop_front(); have = true; }
        LeaveCriticalSection(&g_relLock);
        if (!have) { WaitForSingleObject(g_relWake, INFINITE); continue; }
        RelDone d; d.id = j.id; d.kind = j.kind; d.px = j.px.size(); d.cut = d.own = false; d.note[0] = 0; double t0 = perfNow();
        try { if (j.fix) relFromOwn(j, d); else if (j.kind) relFromColour(j, d); else relMatch(j, d); size_t n = strlen(d.note); sprintf_s(d.note + n, sizeof d.note - n, " [%.0f ms]", perfNow() - t0); }
        catch (const std::bad_alloc&) { d.mips.clear(); strcpy_s(d.note, "out of memory"); }
        EnterCriticalSection(&g_relLock); g_relDone.push_back(std::move(d)); LeaveCriticalSection(&g_relLock);
    }
}
static void relStart() {
    if (g_relStarted) return;
    g_relStarted = true; relLoadZone();
    InitializeCriticalSection(&g_relLock); g_relWake = CreateEventA(0, FALSE, FALSE, 0);
    HANDLE t = CreateThread(0, 0, relWorker, 0, 0, 0);
    if (t) { SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL); CloseHandle(t); }
}

// The slope texture for a bound texture (kind 0: a normal map of the game's, 1: a colour texture), or 0 while it is being
// made and for good when there is none. Render thread.
static IDirect3DTexture9* relFor(IDirect3DBaseTexture9* base, int kind) {
    if (!base) return 0;
    if (!textureIdKnown(base)) {  // naming a texture reads all of it: about 4 MB a frame, the rest at later frames
        if (g_relHashed > (4u << 20) || base->GetType() != D3DRTYPE_TEXTURE) return 0;
        D3DSURFACE_DESC d; if (SUCCEEDED(((IDirect3DTexture9*)base)->GetLevelDesc(0, &d))) g_relHashed += (size_t)d.Width * d.Height * (d.Format == D3DFMT_A8R8G8B8 || d.Format == D3DFMT_X8R8G8B8 ? 4 : 1);
    }
    DWORD id = textureId(base); if (!id) return 0;
    unsigned long long key = (unsigned long long)kind << 32 | id;
    auto it = g_relTex.find(key);
    if (kind) g_relOwnDraw = it != g_relTex.end() && it->second.own;
    if (it != g_relTex.end() && kind && !it->second.own && g_relExtend <= 0 && it->second.state) return 0;  // a guess, and those are off
    if (it != g_relTex.end() && it->second.state == 3) { g_relTex.erase(it); it = g_relTex.end(); }         // Extend is on now: look again
    if (it != g_relTex.end()) { it->second.used = GetTickCount(); return kind && it->second.cut && g_ffRS[D3DRS_ALPHATESTENABLE] ? 0 : it->second.tex; }
    if (g_relWaiting >= 8 || g_relQueued > (24u << 20)) return 0;  // asked again at a later draw
    relStart();
    IDirect3DTexture9* tex = (IDirect3DTexture9*)base; D3DSURFACE_DESC sd; D3DLOCKED_RECT lr;
    RelTex none = { 0, 2, GetTickCount(), 0, false, false };
    if (FAILED(tex->GetLevelDesc(0, &sd)) || sd.Width < 32 || sd.Height < 32 || sd.Width > 4096 || sd.Height > 4096 || FAILED(tex->LockRect(0, &lr, 0, D3DLOCK_READONLY))) { g_relTex[key] = none; return 0; }
    RelJob j; j.id = id; j.kind = kind; j.w = sd.Width; j.h = sd.Height; j.fmt = sd.Format; j.pitch = lr.Pitch; j.fix = 0; j.fw = j.fh = 0;
    int c[4]; bool ok = relTexel((const BYTE*)lr.pBits, lr.Pitch, sd.Format, 0, 0, c);
    if (ok && kind) {
        bool block = sd.Format != D3DFMT_A8R8G8B8 && sd.Format != D3DFMT_X8R8G8B8;
        size_t n = (size_t)lr.Pitch * (block ? (sd.Height + 3) / 4 : sd.Height);
        unsigned long long hash = XXH3_64bits(lr.pBits, n);
        if (const RelOwn* o = relOwnFind(hash)) { j.fix = o->fix; j.fw = o->w; j.fh = o->h; none.own = true; }
        else if (g_relExtend <= 0) { ok = false; none.state = 3; }
        else if (!std::binary_search(g_relZone.begin(), g_relZone.end(), hash)) ok = false;  // not zone geometry
        else try { j.px.assign((const BYTE*)lr.pBits, (const BYTE*)lr.pBits + n); } catch (const std::bad_alloc&) { tex->UnlockRect(0); return 0; }
    } else if (ok) {
        auto take = [&](int x, int y) { relTexel((const BYTE*)lr.pBits, lr.Pitch, sd.Format, x, y, c); j.nx.push_back(c[0] / 127.5f - 1); j.ny.push_back(c[1] / 127.5f - 1); };
        for (int y = 0; y < REL_GRID; y++) for (int x = 0; x < REL_GRID; x++) take(x * j.w / REL_GRID, y * j.h / REL_GRID);
        for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) take(x * j.w / 16 + j.w / 32, y * j.h / 16 + j.h / 32);  // build_index.py's points
    }
    tex->UnlockRect(0);
    if (!ok) { g_relTex[key] = none; return 0; }
    none.state = 0; g_relTex[key] = none; g_relWaiting++; g_relQueued += j.px.size();
    EnterCriticalSection(&g_relLock); g_relJobs.push_back(std::move(j)); LeaveCriticalSection(&g_relLock);
    SetEvent(g_relWake);
    return 0;
}

// Once per frame: finished maps become textures (two at most, so a zone change doesn't hitch), old ones go when over budget.
static void relFrame(IDirect3DDevice9* dev) {
    g_relHashed = 0;
    if (!g_relStarted) return;
    for (int n = 0; n < 2; n++) {
        RelDone d; bool have = false;
        EnterCriticalSection(&g_relLock);
        if (!g_relDone.empty()) { d = std::move(g_relDone.front()); g_relDone.pop_front(); have = true; }
        LeaveCriticalSection(&g_relLock);
        if (!have) break;
        g_relWaiting--; g_relQueued -= d.px;
        RelTex& t = g_relTex[(unsigned long long)d.kind << 32 | d.id]; t.state = 2; t.used = GetTickCount(); t.cut = d.cut; t.own = d.own;
        if (!d.mips.empty()) {
            IDirect3DTexture9* tex = 0; bool ok = SUCCEEDED(dev->CreateTexture(d.mips[0].w, d.mips[0].h, (UINT)d.mips.size(), 0, D3DFMT_V16U16, D3DPOOL_MANAGED, &tex, 0)) && tex;
            for (UINT l = 0; ok && l < d.mips.size(); l++) {
                D3DLOCKED_RECT lr; const RelLevel& m = d.mips[l];
                if (FAILED(tex->LockRect(l, &lr, 0, 0))) { ok = false; break; }
                for (int y = 0; y < m.h; y++) memcpy((BYTE*)lr.pBits + (size_t)y * lr.Pitch, &m.uv[(size_t)y * m.w * 2], (size_t)m.w * 4);
                tex->UnlockRect(l); t.bytes += (size_t)m.w * m.h * 4;
            }
            if (ok) { t.tex = tex; t.state = 1; g_relBytes += t.bytes; }
            else { if (tex) tex->Release(); t.bytes = 0; strcat_s(d.note, " (texture not made)"); }
        }
        (t.tex ? g_relFound : g_relMissing)++;
        static unsigned logged; if (logged < 300) { logged++; logf("relief: %s %08lx %s", d.kind ? "texture" : "normal map", d.id, d.note); }
    }
    if (g_relBytes > REL_BUDGET) {
        DWORD now = GetTickCount();
        for (auto it = g_relTex.begin(); it != g_relTex.end();)
            if (it->second.tex && now - it->second.used > 20000 && it->second.tex != g_nmWant) {
                if (g_nmBoundValid) { o_SetTex(dev, 7, 0); g_nmBoundValid = false; }  // sampler 7 is re-sent before its next use
                g_relBytes -= it->second.bytes; it->second.tex->Release(); it = g_relTex.erase(it);
            } else ++it;
    }
    static DWORD last; DWORD now = GetTickCount();
    if (now - last > 30000) {
        last = now;
        logf("relief: %u normal-mapped draws in 30 s (%u from height maps), %u extended; %u maps found, %u without, %.0f MB",
            g_relDraws, g_relMapped, g_relExtDraws, g_relFound, g_relMissing, g_relBytes / 1048576.0);
        g_relDraws = g_relMapped = g_relExtDraws = 0;
    }
}

// Is this draw one of the game's normal-mapped ones, and are we to draw it?
static bool relWanted() { return g_relief && g_relVS && g_relPS && g_gameBumpPS && g_curPS == g_gameBumpPS && g_vsGame && g_vsLightCount.count(g_vsGame); }

// Constants and the slope map for one such draw; the pair itself is bound by perPixelDraw.
static void relDraw(void* dev) {
    static bool told; if (!told) { told = true; logf("relief: normal-mapped surfaces drawn with relief.hlsl"); }
    // Lamps: with the swap or LampBoost on, draw.inc has just filled c11-c18. Else they are the game's own, and only the
    // lanes its shader reads count: they stay untouched, for the game's next pass, and c200 switches the others off.
    bool all = g_vsSwapped || g_lampBoost != 1.0f; int own = all ? 4 : g_vsLightCount[g_vsGame];
    if (!all && memcmp(g_devVSC[11], g_vsc[11], sizeof(float) * 32)) { o_SetVSConstF(dev, 11, g_vsc[11], 8); memcpy(g_devVSC[11], g_vsc[11], sizeof(float) * 32); }
    float on[4]; for (int k = 0; k < 4; k++) on[k] = k < own ? 1.0f : 0.0f;
    o_SetVSConstF(dev, 200, on, 1);
    g_nmWant = relFor(g_curTex1, 0);
    g_relDraws++; g_relMapped += g_nmWant != 0;
    float c[24][4];
    memcpy(c, g_devVSC, sizeof(g_devVSC));
    memset(c[19], 0, sizeof(float) * 20);
    for (int k = own; k < 4; k++) c[15][k] = c[16][k] = c[17][k] = c[18][k] = 0;
    c[20][0] = g_bumpStrength; c[20][1] = g_relShade; c[20][2] = g_relLamps; c[20][3] = g_nmWant ? 1.0f : 0.0f;
    DWORD fc = g_ffRS[D3DRS_FOGCOLOR];
    c[21][0] = ((fc >> 16) & 255) / 255.0f; c[21][1] = ((fc >> 8) & 255) / 255.0f; c[21][2] = (fc & 255) / 255.0f; c[21][3] = 1;
    DWORD table = g_ffRS[D3DRS_FOGTABLEMODE];
    c[22][0] = !g_ffRS[D3DRS_FOGENABLE] ? 0.0f : table == D3DFOG_EXP ? 2.0f : table == D3DFOG_EXP2 ? 3.0f : table == D3DFOG_LINEAR ? 4.0f : 1.0f;
    c[22][1] = rsFloat(D3DRS_FOGSTART); c[22][2] = rsFloat(D3DRS_FOGEND); c[22][3] = rsFloat(D3DRS_FOGDENSITY);
    // Shade light: from above, leaning toward the sun's side (mesh space). Straight up would show no bumps on the ground.
    float s[3] = { c[4][0], c[4][1], c[4][2] }, up[3] = { 0, -1, 0 };  // FFXI's up is -y
    if (updateWorld()) for (int k = 0; k < 3; k++) up[k] = -(float)g_invWorld[4 + k];
    float ul = sqrtf(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]); if (ul < 1e-6f) ul = 1;
    for (float& v : up) v /= ul;
    float d = s[0] * up[0] + s[1] * up[1] + s[2] * up[2], side[3] = { s[0] - d * up[0], s[1] - d * up[1], s[2] - d * up[2] };
    float sl = sqrtf(side[0] * side[0] + side[1] * side[1] + side[2] * side[2]);
    if (sl < 0.05f) { side[0] = fabsf(up[0]) > 0.7f ? 0.0f : 1.0f; side[1] = 0; side[2] = side[0] ? 0.0f : 1.0f; sl = 1; }  // sun overhead: any side, but always the same
    for (int k = 0; k < 3; k++) c[23][k] = 0.707f * up[k] + 0.707f * side[k] / sl;
    o_SetPSConstF(dev, 0, &c[0][0], 24);
}

// A new device: nothing made on an earlier one may be used on it. The shaders are made again with the game's.
static void relNewDevice() {
    if (g_relVS) { ((IUnknown*)g_relVS)->Release(); g_relVS = 0; }
    if (g_relPS) { ((IUnknown*)g_relPS)->Release(); g_relPS = 0; }
    for (auto it = g_relTex.begin(); it != g_relTex.end();) if (it->second.state) { if (it->second.tex) it->second.tex->Release(); it = g_relTex.erase(it); } else ++it;
    g_relBytes = 0; g_curTex1 = 0; g_nmWant = 0; g_nmBoundValid = false;
}
