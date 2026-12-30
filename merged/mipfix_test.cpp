#define _CRT_SECURE_NO_WARNINGS
// Runs the cut-out mip rebuild (d3d9bias/mipfix_core.inc) on textures pulled from game DATs and compares it with a
// plain box-filtered chain (what averaging see-through texels in gives). Per level: share of texels passing the
// alpha test, and brightness of the passing texels; plus encode/decode error, and PPM pictures alpha-tested on magenta.
// usage: mipfix_test <dat> <texture name> [<out dir>]
// <dat> is a game DAT holding the texture (read-only), the name its 8-character name; with <out dir>, PPMs of
// level 0 and of levels 8-64 wide (plain and rebuilt) are written there.
// Build: cl /nologo /EHsc /W1 /I..\d3d9bias mipfix_test.cpp (mipfix_core.inc lives in d3d9bias)
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <math.h>
#include <string.h>
#include <vector>
#include <string>
#include "mipfix_core.inc"

// Whole file, or empty.
static std::vector<BYTE> readAll(const char* p) {
    std::vector<BYTE> b; FILE* f = fopen(p, "rb"); if (!f) return b;
    fseek(f, 0, SEEK_END); b.resize(ftell(f)); fseek(f, 0, SEEK_SET); fread(b.data(), 1, b.size(), f); fclose(f); return b;
}
// Plain 2x2 box filter of every channel, alpha included: roughly how FFXI builds its own small levels.
static void plainHalve(const std::vector<MfPix>& s, UINT w, UINT h, std::vector<MfPix>& d, UINT& w2, UINT& h2) {
    w2 = w > 1 ? w / 2 : 1; h2 = h > 1 ? h / 2 : 1; d.assign((size_t)w2 * h2, MfPix());
    for (UINT y = 0; y < h2; y++) for (UINT x = 0; x < w2; x++) {
        int r = 0, g = 0, b = 0, a = 0;
        for (UINT j = 0; j < 2; j++) for (UINT i = 0; i < 2; i++) { const MfPix& q = s[(size_t)(y * 2 + j < h ? y * 2 + j : h - 1) * w + (x * 2 + i < w ? x * 2 + i : w - 1)]; r += q.r; g += q.g; b += q.b; a += q.a; }
        d[(size_t)y * w2 + x] = { (BYTE)((r + 2) / 4), (BYTE)((g + 2) / 4), (BYTE)((b + 2) / 4), (BYTE)((a + 2) / 4) };
    }
}
static double g_allLum;  // brightness over every texel, as seen with the alpha test off
// Share of texels passing the cut, and the brightness of those (as drawn with the alpha test on).
static void stats(const std::vector<MfPix>& p, float cutAt, double* cover, double* lum) {
    double n = 0, l = 0, la = 0;
    for (const MfPix& q : p) { double y = (0.299 * q.r + 0.587 * q.g + 0.114 * q.b) / 255; la += y; if (q.a >= cutAt) { n++; l += y; } }
    *cover = p.empty() ? 0 : n / p.size(); *lum = n ? l / n : 0; g_allLum = p.empty() ? 0 : la / p.size();
}
// The level alpha-tested at cutAt onto magenta, blown up `zoom` times, as a binary PPM.
static void ppm(const std::string& path, const std::vector<MfPix>& p, UINT w, UINT h, float cutAt, int zoom) {
    FILE* f = fopen(path.c_str(), "wb"); if (!f) return;
    fprintf(f, "P6\n%u %u\n255\n", w * zoom, h * zoom);
    for (UINT y = 0; y < h * zoom; y++) for (UINT x = 0; x < w * zoom; x++) {
        const MfPix& q = p[(size_t)(y / zoom) * w + x / zoom];
        BYTE c[3] = { 255, 0, 255 };
        if (q.a >= cutAt) { c[0] = q.r; c[1] = q.g; c[2] = q.b; }
        fwrite(c, 1, 3, f);
    }
    fclose(f);
}
// round trip through the encoder, so the comparison includes what the GPU will actually get
static std::vector<MfPix> roundTrip(const std::vector<MfPix>& p, UINT w, UINT h, D3DFORMAT f, double* err) {
    UINT bw = (w + 3) / 4, bh = (h + 3) / 4, bs = f == D3DFMT_DXT1 ? 8 : 16;
    INT pitch = f == D3DFMT_A8R8G8B8 ? (INT)w * 4 : (INT)(bw * bs);
    std::vector<BYTE> bits((size_t)pitch * (f == D3DFMT_A8R8G8B8 ? h : bh));
    mfEncode(p, w, h, f, bits.data(), pitch);
    std::vector<MfPix> back; mfDecode(bits.data(), pitch, w, h, f, back);
    double e = 0, n = 0;
    for (size_t i = 0; i < p.size(); i++) if (p[i].a) { e += fabs((double)p[i].r - back[i].r) + fabs((double)p[i].g - back[i].g) + fabs((double)p[i].b - back[i].b); n += 3; }
    *err = n ? e / n : 0;
    return back;
}

int main(int argc, char** argv) {
    if (argc < 3) { printf("usage: mipfix_test <dat> <texture name> [<out dir>]\n"); return 1; }
    std::vector<BYTE> b = readAll(argv[1]);
    if (b.empty()) { printf("can't read %s\n", argv[1]); return 1; }
    const char* outDir = argc > 3 ? argv[3] : nullptr;
    // walk the DAT's chunks: 16-byte header (type in the low 7 bits of the second DWORD, size in 16-byte units
    // above it); a texture chunk is type 0x20 whose data starts 0xA1, its name at +9, size at +21 / +25, the
    // format FourCC at +57 (stored reversed, "1TXD" / "3TXD") and the level 0 bits at +69
    size_t o = 0; int found = 0;
    while (o + 16 <= b.size()) {
        DWORD v = *(DWORD*)&b[o + 4]; UINT t = v & 0x7f, sz = ((v >> 7) & 0x7ffff) * 16;
        if (sz < 16) break;
        const BYTE* d = &b[o + 16];
        char nm[9] = {}; memcpy(nm, d + 9, 8);
        for (int i = 7; i >= 0 && nm[i] == ' '; i--) nm[i] = 0;
        if (t == 0x20 && d[0] == 0xA1 && !strcmp(nm, argv[2]) && !found) {
            found = 1;
            UINT w = *(UINT*)(d + 21), h = *(UINT*)(d + 25);
            D3DFORMAT f = !memcmp(d + 57, "3TXD", 4) ? D3DFMT_DXT3 : !memcmp(d + 57, "1TXD", 4) ? D3DFMT_DXT1 : D3DFMT_UNKNOWN;
            if (f == D3DFMT_UNKNOWN) { printf("not DXT1/DXT3\n"); return 1; }
            INT pitch = (INT)((w + 3) / 4 * (f == D3DFMT_DXT1 ? 8 : 16));
            std::vector<MfPix> lv0; mfDecode(d + 69, pitch, w, h, f, lv0);
            MfCut c = mfMeasure(lv0);
            printf("%s %ux%u %s: top alpha %d, cut at %.0f, passing %.1f%%, cut-out %s\n", nm, w, h, f == D3DFMT_DXT1 ? "DXT1" : "DXT3",
                c.top, c.cutAt, c.cover * 100, c.cutout ? "yes" : "no");
            UINT levels = 1; for (UINT s = w > h ? w : h; s > 1; s >>= 1) levels++;  // a full chain down to 1x1
            std::vector<std::vector<MfPix>> ours; mfBuildChain(lv0, w, h, levels, c, f, ours);
            std::vector<MfPix> plain = lv0, nx; UINT pw = w, ph = h;
            double cv, lm; stats(lv0, c.cutAt, &cv, &lm);
            printf("level  size       plain: pass  bright | rebuilt: pass  bright  enc err\n");
            printf("  0  %4ux%-4u        %5.1f%%  %.3f  |         %5.1f%%  %.3f\n", w, h, cv * 100, lm, cv * 100, lm);
            for (UINT k = 1; k < levels; k++) {
                UINT nw, nh; plainHalve(plain, pw, ph, nx, nw, nh); plain.swap(nx); pw = nw; ph = nh;
                // both chains through the encoder; err ends up as the rebuilt chain's (the second call overwrites it)
                double err; std::vector<MfPix> plainRt = roundTrip(plain, pw, ph, f, &err);
                std::vector<MfPix> oursRt = roundTrip(ours[k], pw, ph, f, &err);
                double pc, pl, oc, ol; stats(plainRt, c.cutAt, &pc, &pl); double pa = g_allLum; stats(oursRt, c.cutAt, &oc, &ol);
                printf("  %u  %4ux%-4u        %5.1f%%  %.3f  |         %5.1f%%  %.3f  %5.1f   all texels %.3f -> %.3f\n", k, pw, ph, pc * 100, pl, oc * 100, ol, err, pa, g_allLum);
                if (outDir && pw >= 8 && pw <= 64) {
                    int zoom = 256 / (int)pw;
                    ppm(std::string(outDir) + "\\" + nm + "_L" + std::to_string(k) + "_plain.ppm", plainRt, pw, ph, c.cutAt, zoom);
                    ppm(std::string(outDir) + "\\" + nm + "_L" + std::to_string(k) + "_rebuilt.ppm", oursRt, pw, ph, c.cutAt, zoom);
                }
            }
            if (outDir) { ppm(std::string(outDir) + "\\" + nm + "_L0.ppm", lv0, w, h, c.cutAt, 1); }
        }
        o += sz;
    }
    if (!found) { printf("texture %s not found\n", argv[2]); return 1; }
    return 0;
}
