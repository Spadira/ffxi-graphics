// Cut-out mip levels (pure part, no device; merged/mipfix_test.cpp runs it on real game textures).
// FFXI averages a cut-out texture's (leaves, shrubs, fences) see-through texels into its smaller levels, so far
// away the colour darkens towards the black behind the cut and the alpha drops under the alpha test: foliage turns
// dark and thin. Rebuilt here: colour averaged over the solid texels only, and each level's alpha scaled so the
// share of texels that pass the test stays what the full-size level has (Castano's coverage-preserving mips).
// FFXI alpha tops out at 0x80 (DXT3 nibble 8; its solid texels are nibbles 7 and 8), so the cut threshold is half
// the texture's own top alpha.
// Kept free of hooks and globals so the test can include it on its own (it needs <windows.h>, <d3d9.h>, <vector>,
// <math.h> and <string.h> before it).
struct MfPix { BYTE r, g, b, a; };

// 565 to 8 bits per channel, the top bits repeated into the bottom ones (what GPUs decode to).
static void mfRgb565(WORD c, int* o) {
    int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    o[0] = (r << 3) | (r >> 2); o[1] = (g << 2) | (g >> 4); o[2] = (b << 3) | (b >> 2);
}
// 8-bit channels (floats, may be out of range) to a clamped, rounded 565 colour.
static WORD mfTo565(float r, float g, float b) {
    int R = (int)(r * 31 / 255 + 0.5f), G = (int)(g * 63 / 255 + 0.5f), B = (int)(b * 31 / 255 + 0.5f);
    R = R < 0 ? 0 : R > 31 ? 31 : R; G = G < 0 ? 0 : G > 63 ? 63 : G; B = B < 0 ? 0 : B > 31 ? 31 : B;
    return (WORD)((R << 11) | (G << 5) | B);
}
// The formats mfDecode / mfEncode handle (FFXI's textures are DXT1, DXT3 or A8R8G8B8).
static bool mfFormatOk(D3DFORMAT f) { return f == D3DFMT_DXT1 || f == D3DFMT_DXT3 || f == D3DFMT_A8R8G8B8; }

// One level to w*h texels. DXT3 alpha nibbles are widened by 17 (15 -> 255); DXT1 is 255 or, for index 3 in
// 3-colour mode, 0. Texels of blocks that run past the level's edge are dropped.
static void mfDecode(const BYTE* bits, INT pitch, UINT w, UINT h, D3DFORMAT f, std::vector<MfPix>& out) {
    out.assign((size_t)w * h, MfPix());
    if (f == D3DFMT_A8R8G8B8) {
        for (UINT y = 0; y < h; y++) {
            const DWORD* row = (const DWORD*)(bits + (size_t)y * pitch);
            for (UINT x = 0; x < w; x++) {
                DWORD p = row[x];
                out[(size_t)y * w + x] = { (BYTE)(p >> 16), (BYTE)(p >> 8), (BYTE)p, (BYTE)(p >> 24) };
            }
        }
        return;
    }
    bool dxt1 = f == D3DFMT_DXT1;
    UINT bw = (w + 3) / 4, bh = (h + 3) / 4, bsize = dxt1 ? 8 : 16;
    for (UINT by = 0; by < bh; by++)
        for (UINT bx = 0; bx < bw; bx++) {
            const BYTE* b = bits + (size_t)by * pitch + (size_t)bx * bsize;
            const BYTE* cb = dxt1 ? b : b + 8;
            WORD c0 = *(const WORD*)cb, c1 = *(const WORD*)(cb + 2);
            int col[4][3]; mfRgb565(c0, col[0]); mfRgb565(c1, col[1]);
            bool three = dxt1 && c0 <= c1;
            for (int k = 0; k < 3; k++)
                if (three) { col[2][k] = (col[0][k] + col[1][k]) / 2; col[3][k] = 0; }
                else { col[2][k] = (2 * col[0][k] + col[1][k]) / 3; col[3][k] = (col[0][k] + 2 * col[1][k]) / 3; }
            DWORD idx = *(const DWORD*)(cb + 4);
            for (int t = 0; t < 16; t++) {
                UINT x = bx * 4 + (t & 3), y = by * 4 + (t >> 2);
                if (x >= w || y >= h) continue;
                int k = (idx >> (2 * t)) & 3;
                BYTE a = dxt1 ? (three && k == 3 ? 0 : 255) : (BYTE)(((b[t / 2] >> ((t & 1) * 4)) & 15) * 17);
                out[(size_t)y * w + x] = { (BYTE)col[k][0], (BYTE)col[k][1], (BYTE)col[k][2], a };
            }
        }
}

// One 4x4 colour block: endpoints along the main axis of the block's texels, indices nearest. See-through texels keep
// their colour (many textures are drawn with the alpha test off, where black there would show); only DXT1's
// punch-through texels are left out, as they read back as black either way.
static void mfColourBlock(const MfPix* px, const bool* used, bool dxt1, bool clear[16], BYTE* out) {
    float mean[3] = {}, n = 0;
    bool fit[16];
    for (int t = 0; t < 16; t++) fit[t] = used[t] && !(dxt1 && clear[t]);
    for (int t = 0; t < 16; t++) if (fit[t]) { mean[0] += px[t].r; mean[1] += px[t].g; mean[2] += px[t].b; n++; }
    bool anyClear = false;
    for (int t = 0; t < 16; t++) anyClear |= used[t] && clear[t];
    WORD c0 = 0, c1 = 0;
    if (n > 0) {
        // the main axis of the texels' colours: covariance, then a few rounds of power iteration
        for (int k = 0; k < 3; k++) mean[k] /= n;
        float cov[6] = {};
        for (int t = 0; t < 16; t++) if (fit[t]) {
            float d[3] = { px[t].r - mean[0], px[t].g - mean[1], px[t].b - mean[2] };
            cov[0] += d[0] * d[0]; cov[1] += d[0] * d[1]; cov[2] += d[0] * d[2]; cov[3] += d[1] * d[1]; cov[4] += d[1] * d[2]; cov[5] += d[2] * d[2];
        }
        float ax[3] = { 0.9f, 1.0f, 0.7f };
        for (int it = 0; it < 6; it++) {
            float v[3] = { cov[0] * ax[0] + cov[1] * ax[1] + cov[2] * ax[2], cov[1] * ax[0] + cov[3] * ax[1] + cov[4] * ax[2], cov[2] * ax[0] + cov[4] * ax[1] + cov[5] * ax[2] };
            float m = fabsf(v[0]) > fabsf(v[1]) ? fabsf(v[0]) : fabsf(v[1]); if (fabsf(v[2]) > m) m = fabsf(v[2]);
            if (m < 1e-6f) break;
            ax[0] = v[0] / m; ax[1] = v[1] / m; ax[2] = v[2] / m;
        }
        float lo = 1e30f, hi = -1e30f;
        for (int t = 0; t < 16; t++) if (fit[t]) {
            float p = (px[t].r - mean[0]) * ax[0] + (px[t].g - mean[1]) * ax[1] + (px[t].b - mean[2]) * ax[2];
            lo = p < lo ? p : lo; hi = p > hi ? p : hi;
        }
        float l2 = ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2];
        if (l2 < 1e-12f) l2 = 1;
        c0 = mfTo565(mean[0] + ax[0] * hi / l2, mean[1] + ax[1] * hi / l2, mean[2] + ax[2] * hi / l2);
        c1 = mfTo565(mean[0] + ax[0] * lo / l2, mean[1] + ax[1] * lo / l2, mean[2] + ax[2] * lo / l2);
    }
    // DXT1 picks its mode from the endpoint order: c0 <= c1 is 3 colours + see-through, c0 > c1 is 4 colours
    bool three = dxt1 && anyClear;
    if (three ? c0 > c1 : (dxt1 && c0 < c1)) { WORD s = c0; c0 = c1; c1 = s; }
    if (dxt1 && !three && c0 == c1) three = false;  // equal endpoints: every texel index 0, either mode reads c0
    int col[4][3]; mfRgb565(c0, col[0]); mfRgb565(c1, col[1]);
    int ncol = three ? 3 : 4;
    for (int k = 0; k < 3; k++)
        if (three) col[2][k] = (col[0][k] + col[1][k]) / 2;
        else { col[2][k] = (2 * col[0][k] + col[1][k]) / 3; col[3][k] = (col[0][k] + 2 * col[1][k]) / 3; }
    DWORD idx = 0;
    for (int t = 0; t < 16; t++) {
        int best = 0;
        if (three && clear[t]) best = 3;
        else {
            int bd = 1 << 30;
            for (int k = 0; k < ncol; k++) {
                int dr = px[t].r - col[k][0], dg = px[t].g - col[k][1], db = px[t].b - col[k][2];
                int d = dr * dr * 3 + dg * dg * 6 + db * db;  // rough perceptual weights (green counts most)
                if (d < bd) { bd = d; best = k; }
            }
        }
        idx |= (DWORD)best << (2 * t);
    }
    *(WORD*)out = c0; *(WORD*)(out + 2) = c1; *(DWORD*)(out + 4) = idx;
}

// w*h texels back into the level's format, in place in the locked bits. Edge blocks repeat the last row / column.
static void mfEncode(const std::vector<MfPix>& in, UINT w, UINT h, D3DFORMAT f, BYTE* bits, INT pitch) {
    if (f == D3DFMT_A8R8G8B8) {
        for (UINT y = 0; y < h; y++) {
            DWORD* row = (DWORD*)(bits + (size_t)y * pitch);
            for (UINT x = 0; x < w; x++) { const MfPix& p = in[(size_t)y * w + x]; row[x] = ((DWORD)p.a << 24) | ((DWORD)p.r << 16) | ((DWORD)p.g << 8) | p.b; }
        }
        return;
    }
    bool dxt1 = f == D3DFMT_DXT1;
    UINT bw = (w + 3) / 4, bh = (h + 3) / 4, bsize = dxt1 ? 8 : 16;
    for (UINT by = 0; by < bh; by++)
        for (UINT bx = 0; bx < bw; bx++) {
            MfPix px[16]; bool used[16], clear[16];
            for (int t = 0; t < 16; t++) {
                UINT x = bx * 4 + (t & 3), y = by * 4 + (t >> 2);
                used[t] = x < w && y < h;
                px[t] = in[(size_t)(y < h ? y : h - 1) * w + (x < w ? x : w - 1)];
                clear[t] = dxt1 ? px[t].a < 128 : px[t].a == 0;  // DXT1 keeps 1 bit of alpha; DXT3 only drops colour at 0
            }
            BYTE* b = bits + (size_t)by * pitch + (size_t)bx * bsize;
            if (!dxt1) {
                memset(b, 0, 8);
                for (int t = 0; t < 16; t++) b[t / 2] |= (BYTE)(((px[t].a + 8) / 17) << ((t & 1) * 4));  // 4-bit alpha, rounded
            }
            mfColourBlock(px, used, dxt1, clear, dxt1 ? b : b + 8);
        }
}

// Texture-wide alpha facts from the full-size level: its top alpha, the cut (half of it), the share of texels at or
// over the cut, and whether it counts as a cut-out at all.
struct MfCut { int top; float cutAt, cover; bool cutout; };
static MfCut mfMeasure(const std::vector<MfPix>& p) {
    MfCut c = { 0, 0, 0, false };
    for (const MfPix& q : p) if (q.a > c.top) c.top = q.a;
    if (c.top < 16 || p.empty()) return c;  // (nearly) fully see-through: nothing to keep
    c.cutAt = c.top * 0.5f;
    size_t clear = 0, solid = 0, pass = 0;
    for (const MfPix& q : p) { if (q.a <= c.top / 10) clear++; if (q.a >= c.top * 8 / 10) solid++; if (q.a >= c.cutAt) pass++; }
    double n = (double)p.size();
    c.cover = (float)(pass / n);
    // cut-outs: 5-98% see-through, nearly every texel either clear or solid (soft smoke and glows, and solid
    // textures with a few holes, are left alone)
    c.cutout = clear / n >= 0.05 && clear / n <= 0.98 && (clear + solid) / n >= 0.85;
    return c;
}
// Alpha as the format stores it: DXT3 keeps 4 bits, DXT1 one.
static int mfQuant(float a, int top, D3DFORMAT f) {
    int v = (int)(a + 0.5f);
    if (v > top) v = top;
    if (f == D3DFMT_DXT3) v = (v + 8) / 17 * 17;
    else if (f == D3DFMT_DXT1) v = v < 128 ? 0 : 255;
    return v;
}
// Share of texels passing the cut after scaling alpha by `scale` (from the level's alpha histogram).
static float mfCover(const size_t* hist, size_t n, float cutAt, float scale, int top, D3DFORMAT f) {
    size_t pass = 0;
    for (int a = 1; a < 256; a++) if (hist[a] && mfQuant(a * scale, top, f) >= cutAt) pass += hist[a];
    return n ? (float)((double)pass / n) : 0;
}
// Half size: colour averaged by alpha (see-through texels add nothing), alpha the plain average.
static void mfHalve(const std::vector<MfPix>& s, UINT w, UINT h, std::vector<MfPix>& d, UINT& w2, UINT& h2) {
    w2 = w > 1 ? w / 2 : 1; h2 = h > 1 ? h / 2 : 1;
    d.assign((size_t)w2 * h2, MfPix());
    for (UINT y = 0; y < h2; y++)
        for (UINT x = 0; x < w2; x++) {
            float r = 0, g = 0, b = 0, aw = 0, a = 0, pr = 0, pg = 0, pb = 0; int n = 0;
            for (UINT j = 0; j < 2; j++)
                for (UINT i = 0; i < 2; i++) {
                    UINT sx = x * 2 + i, sy = y * 2 + j;
                    if (sx >= w) sx = w - 1;
                    if (sy >= h) sy = h - 1;
                    const MfPix& q = s[(size_t)sy * w + sx];
                    r += q.r * (float)q.a; g += q.g * (float)q.a; b += q.b * (float)q.a; aw += q.a; a += q.a;
                    pr += q.r; pg += q.g; pb += q.b; n++;
                }
            MfPix& o = d[(size_t)y * w2 + x];
            if (aw > 0) { o.r = (BYTE)(r / aw + 0.5f); o.g = (BYTE)(g / aw + 0.5f); o.b = (BYTE)(b / aw + 0.5f); }
            else { o.r = (BYTE)(pr / n + 0.5f); o.g = (BYTE)(pg / n + 0.5f); o.b = (BYTE)(pb / n + 0.5f); }
            o.a = (BYTE)(a / n + 0.5f);
        }
}
// Levels 1..levels-1 from the full-size one. The unscaled chain is halved on (so scaling never compounds); each
// output level gets the alpha scale (1/4..8) whose passing share, as stored, lands closest to the full-size share.
static void mfBuildChain(const std::vector<MfPix>& lv0, UINT w, UINT h, UINT levels, const MfCut& c, D3DFORMAT f,
    std::vector<std::vector<MfPix>>& out) {
    out.assign(levels, std::vector<MfPix>());
    std::vector<MfPix> cur = lv0, next;
    UINT cw = w, ch = h;
    for (UINT k = 1; k < levels; k++) {
        UINT nw, nh;
        mfHalve(cur, cw, ch, next, nw, nh);
        cur.swap(next); cw = nw; ch = nh;
        size_t hist[256] = {};
        for (const MfPix& q : cur) hist[q.a]++;
        float best = 1.0f, bestErr = fabsf(mfCover(hist, cur.size(), c.cutAt, 1.0f, c.top, f) - c.cover);
        for (int i = 0; i <= 80; i++) {
            float s = 0.25f * powf(32.0f, i / 80.0f);
            float e = fabsf(mfCover(hist, cur.size(), c.cutAt, s, c.top, f) - c.cover);
            if (e < bestErr - 1e-6f || (fabsf(e - bestErr) <= 1e-6f && fabsf(logf(s)) < fabsf(logf(best)))) { bestErr = e; best = s; }
        }
        std::vector<MfPix>& o = out[k];
        o = cur;
        for (MfPix& q : o) { float a = q.a * best + 0.5f; q.a = (BYTE)(a > c.top ? c.top : a); }
    }
}
