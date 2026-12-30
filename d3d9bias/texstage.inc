// Texture stage and sampler hooks: [Bump] Strength on the bump matrix, [Mips] Filter and the
// FoliageSharpen LOD bias for cut-out textures (mipfix.inc decides which textures are cut-outs).

// [Bump] Strength applied to one bump-matrix entry.
static DWORD scaledBump(DWORD value) {
    float f; memcpy(&f, &value, 4);
    return asDword(f * g_bumpStrength);
}

// Texture stage states: mirrored for the per-pixel path; bump-matrix entries are scaled by [Bump]
// Strength. The first sightings of bump / blend ops are logged (it is how FFXI's bump mapping was found).
static HRESULT STDMETHODCALLTYPE h_SetTSS(void* dev, DWORD stage, D3DTEXTURESTAGESTATETYPE type, DWORD value) {
    if (stage < 8 && (DWORD)type < 33) g_ffTSS[stage][type] = value;
    bool mat = type >= D3DTSS_BUMPENVMAT00 && type <= D3DTSS_BUMPENVMAT11;
    bool bumpOp = (type == D3DTSS_COLOROP || type == D3DTSS_ALPHAOP) &&
        (value == D3DTOP_BUMPENVMAP || value == D3DTOP_BUMPENVMAPLUMINANCE || value == D3DTOP_DOTPRODUCT3);
    bool anyOp = type == D3DTSS_COLOROP || type == D3DTSS_ALPHAOP;
    if ((mat || anyOp || type == D3DTSS_BUMPENVLSCALE || type == D3DTSS_BUMPENVLOFFSET) && g_bumpLogged < 96) {
        static std::vector<unsigned long long> seen;
        unsigned long long key = ((unsigned long long)stage << 40) | ((unsigned long long)type << 32) | value;
        bool known = std::find(seen.begin(), seen.end(), key) != seen.end();
        if (!known) {
            seen.push_back(key); g_bumpLogged++;
            float f; memcpy(&f, &value, 4);
            if (bumpOp) logf("bump: stage %lu %s = %s", stage, type == D3DTSS_COLOROP ? "colorop" : "alphaop",
                value == D3DTOP_BUMPENVMAP ? "BUMPENVMAP" : value == D3DTOP_BUMPENVMAPLUMINANCE ? "BUMPENVMAPLUMINANCE" : "DOTPRODUCT3");
            else if (anyOp) logf("blend: stage %lu %s = %lu", stage, type == D3DTSS_COLOROP ? "colorop" : "alphaop", value);
            else logf("bump: stage %lu state %d = %g", stage, (int)type, f);
        }
    }
    if (mat && stage < 8) {
        int i = type - D3DTSS_BUMPENVMAT00;
        g_bumpMat[stage][i] = value; g_bumpMatSet[stage][i] = true;
        return o_SetTSS(dev, stage, type, scaledBump(value));
    }
    return o_SetTSS(dev, stage, type, value);
}

// Mip filtering ([Mips] Filter, live). FFXI builds its mip levels itself at load (as many as its Mipmapping
// setting; the HD pack's files hold only the full-size image) and averages cut-out textures' black transparent
// pixels into them, so smaller levels get darker; with point mip filtering a bush jumps from one level to the next.
// 0 = the game's filter, 2 = blend between levels (trilinear). Mip filtering the game turned off stays off.
static volatile long g_mipFilter;
// [Mips] FoliageSharpen (live): cut-out textures (mipfix.inc) are sampled this many mip levels sharper than the
// game asks, through the sampler's level-of-detail bias; 16 keeps them at full size at any distance.
static volatile long g_mfSharpen;
// [Mips] Sharpen (live, -16..16): every texture moved this many mip levels from what the game asks. 0 = FFXI's
// own choice; positive is sharper (16 = full size at any distance, so far ground, walls and props never fall back
// to their small mip levels); negative is blurrier (smaller levels sooner, which calms sparkle on fine patterns).
// A cut-out texture uses FoliageSharpen instead when that is the sharper of the two.
static volatile long g_allSharpen;
static const long SHARP_UNKNOWN = 1000;  // "this stage's bias is unknown": never a real level, forces a resend
static long g_stageSharp[8];  // levels sharper (negative: blurrier) each stage is sampled right now; 0 = the game's
static DWORD g_gameLodBias[8];
// The game's LOD bias for a stage moved by the given number of levels (positive sharper, negative blurrier).
static DWORD sharpBias(DWORD stage, long levels) {
    float b; memcpy(&b, &g_gameLodBias[stage], 4);
    return asDword(b - (float)levels);
}
// How many levels to move a texture: Sharpen for everything, FoliageSharpen for a cut-out if that is sharper.
static long texSharpen(IDirect3DBaseTexture9* tex) {
    if (!tex) return 0;
    long all = g_allSharpen;
    if (g_mfSharpen > all && mfIsCut(tex)) return g_mfSharpen;
    return all;
}
// Sampler states: [Mips] Filter overrides the mip filter (never turning it on where the game had it off),
// and the LOD bias of a moved stage is shifted by its level count.
static HRESULT STDMETHODCALLTYPE h_SetSS(void* dev, DWORD s, D3DSAMPLERSTATETYPE t, DWORD v) {
    if (t == D3DSAMP_MIPFILTER) {
        static unsigned seen;
        if (v < 32 && !(seen & (1u << v))) { seen |= 1u << v; logf("game mip filter seen: %lu (0 none, 1 point, 2 linear)", v); }
        if (g_mipFilter && v != D3DTEXF_NONE) v = (DWORD)g_mipFilter;
    }
    if (t == D3DSAMP_MIPMAPLODBIAS && s < 8) { g_gameLodBias[s] = v; if (g_stageSharp[s]) v = sharpBias(s, g_stageSharp[s]); }
    return o_SetSS(dev, s, t, v);
}
// Counts draws that sample a texture at a moved level (logged by mipfix.inc).
static void mfCountDraw() {
    for (int i = 0; i < 2; i++) if (g_stageSharp[i] && g_stageSharp[i] != SHARP_UNKNOWN) { g_mfSharpDraws++; return; }
}
// Binding a texture decides how far its stage's level is moved.
static void mfBindSampler(void* dev, DWORD stage, IDirect3DBaseTexture9* tex) {
    if (stage >= 8 || !o_SetSS) return;
    long lv = texSharpen(tex);
    if (lv == g_stageSharp[stage]) return;
    g_stageSharp[stage] = lv;
    o_SetSS(dev, stage, D3DSAMP_MIPMAPLODBIAS, lv ? sharpBias(stage, lv) : g_gameLodBias[stage]);
}
// After a state block set textures and sampler states behind the hooks: work out the game's own bias from the
// device's and decide the stage again. A block may have been captured while the stage was moved by a different
// level than now (a cut-out at FoliageSharpen, a texture at Sharpen, or an older slider value), so any level we
// could have sent counts as ours and is taken back off; otherwise the shifted value would be stored as the
// game's and every later texture on the stage would be moved twice.
static void mfResyncSampler(void* dev, DWORD stage, IDirect3DBaseTexture9* tex) {
    if (stage >= 8 || !o_SetSS) return;
    DWORD v;
    if (SUCCEEDED(((IDirect3DDevice9*)dev)->GetSamplerState(stage, D3DSAMP_MIPMAPLODBIAS, &v))) {
        long cand[3] = { g_stageSharp[stage] != SHARP_UNKNOWN ? g_stageSharp[stage] : 0, g_allSharpen, g_mfSharpen };
        long found = 0;
        for (long L : cand)
            if (L && v == sharpBias(stage, L)) { found = L; break; }
        float f; memcpy(&f, &v, 4);
        g_gameLodBias[stage] = found ? asDword(f + (float)found) : v;
        g_stageSharp[stage] = found;  // what the device holds now, relative to the game's bias
    } else {
        g_stageSharp[stage] = SHARP_UNKNOWN;  // can't tell: force mfBindSampler to send the bias again
    }
    mfBindSampler(dev, stage, tex);
}
// Reset puts every sampler back to its default (bias 0), so forget what we sent.
static void mfSamplerReset() {
    for (int i = 0; i < 8; i++) { g_stageSharp[i] = 0; g_gameLodBias[i] = 0; }
}
// Sharpen or FoliageSharpen changed: move every stage now instead of waiting for its next SetTexture.
static void mfResendAll(void* dev) {
    for (DWORD st = 0; st < 8; st++) {
        IDirect3DBaseTexture9* tex = 0;
        if (FAILED(((IDirect3DDevice9*)dev)->GetTexture(st, &tex))) continue;
        mfBindSampler(dev, st, tex);
        if (tex) tex->Release();
    }
}

// Re-sends the bump pixel-shader constants and every bump matrix entry after [Bump] Strength changed.
static void resendBump(void* dev) {
    resendBumpPS(dev);
    for (DWORD st = 0; st < 8; st++)
        for (int i = 0; i < 4; i++)
            if (g_bumpMatSet[st][i])
                o_SetTSS(dev, st, (D3DTEXTURESTAGESTATETYPE)(D3DTSS_BUMPENVMAT00 + i), scaledBump(g_bumpMat[st][i]));
}
