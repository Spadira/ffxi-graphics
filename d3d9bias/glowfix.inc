// FFXI's screen glow ([Post] GlowFilter, live): after the scene, the game draws its scene target (2048x2048 with
// SquareScene) straight into a 256x256 target, blurs that and blends it back over the scene. A 2048 -> 256 draw
// samples only a few of the 64 scene texels under each glow texel, so the glow's edges come out in blocks of
// several screen pixels that crawl as things move (a stepped halo around bright characters). With GlowFilter = 1,
// a draw that reads a render-target texture at least 4 times larger than the target it draws into reads a copy of
// it halved step by step with linear filtering instead (each step an exact 2x2 average); texture coordinates are
// normalised, so the game's own glow passes are unchanged. A small render-target texture drawn back over a larger
// target is sampled with linear filtering. Targets under 64 wide (FFXI's 16x16 light tests) are left alone.
// [Post] GameGlow (live, 1 = as the game): brightness of that glow (its colour, and a little of its opacity above 1).
// [Post] GlowTrail (live, 0 = off, up to 0.95): afterimages. Once a frame the copy is merged with last frame's
// result faded by GlowTrail (per 1/60 s), so bright things leave a fading trail in the glow as they move.
// GlowFilter is also a bitmask (1 = 2 + 4): 2 averaged reads, 4 linear small-over-large, 8 hold a new pass for its first frames (opt-in).
// Hooks: gfBefore / gfAfter run around every draw (beforeDraw / afterDraw); gfRelease on device reset.
// The trail shader is glowtrail.hlsl.
#include "glowtrail_ps.h"
#define GF_AVG 2
#define GF_LIN 4
#define GF_HOLD 8
#define GF_ALL (GF_AVG | GF_LIN | GF_HOLD)
#define GF_DEFAULT (GF_AVG | GF_LIN)  // GlowFilter = 1: the hold is opt-in (8 + parts); its reason was the trail mix-up
static volatile LONG g_gfOn = GF_DEFAULT;
// Diagnosis: every distinct (source size -> target size, action) is logged once, and every touched draw is logged
// for the first 6 frames after a pass starts (first 10 starts).
static unsigned g_gfPassFrame = ~0u, g_gfStreak;  // the last read source's last pass frame and passes in a row
// FFXI reads its scene into small targets for more than one effect (the glow in bursts while something glowing is in
// view, another effect every frame), so passes are tracked per source texture: the hold for a new pass and the
// trail history only look at the source that was read.
struct GfSource {
    void* tex; unsigned passFrame, streak;
    bool glow;                      // its copy is laid down with the game's alpha test: gets GameGlow + GlowTrail
    IDirect3DTexture9* hist[2];     // its own trail history (ping-pong)
    int histCur; bool histValid; unsigned trailFrame; LARGE_INTEGER trailT;
};
static GfSource g_gfSources[4];
static int g_gfReadSrc = -1;  // entry of the source read last

// Diagnosis log state (see above): frame the per-draw log runs until, what this draw did, and the distinct
// (size -> size, action) combinations already logged.
static unsigned g_gfDiagUntil;
static const char* g_gfAct = "";  // what the filter did with the current draw (glowlog.inc)
static int g_gfDiagStarts;
struct GfSeen { UINT sw, sh, tw, th; int act; };
static GfSeen g_gfSeen[64]; static int g_gfSeenN;
// Records what the filter did with this draw: logs it the first time the combination is seen (up to 64),
// and every time while a diagnosis window is open.
static void gfNote(const D3DSURFACE_DESC& sd, int act, const char* what) {
    bool fresh = true;
    for (int i = 0; i < g_gfSeenN; i++) { auto& s = g_gfSeen[i]; if (s.sw == sd.Width && s.sh == sd.Height && s.tw == g_rtW && s.th == g_rtH && s.act == act) { fresh = false; break; } }
    if (fresh && g_gfSeenN < 64) g_gfSeen[g_gfSeenN++] = { sd.Width, sd.Height, g_rtW, g_rtH, act };
    g_gfAct = what;
    if (fresh || g_frameCounter < g_gfDiagUntil)
        logf("glow diag: frame %u %s: %ux%u texture -> %ux%u target%s (pass streak %u)", g_frameCounter, what, sd.Width, sd.Height, g_rtW, g_rtH,
            g_rtIsBack ? " [back buffer]" : "", g_gfPassFrame == g_frameCounter ? g_gfStreak : 0);
}
static volatile float g_gfGain = 1.0f, g_gfTrail = 0.0f;  // [Post] GameGlow, GlowTrail
static IDirect3DPixelShader9* g_gfTrailPS;
static IDirect3DTexture9* g_gfOut;  // what the game's glow draws read this frame
// The halving chain: g_gfTex[0] is half the source, each next one half again; g_gfLast is the one that
// reached the target size. Shared by all sources (rebuilt whenever a different one is read).
static IDirect3DTexture9* g_gfTex[4];
static UINT g_gfW[4], g_gfH[4];
static D3DFORMAT g_gfFmt[4];
static int g_gfLast;
static unsigned g_gfGen = ~0u;    // g_rtGen the copy was made for
static void* g_gfSrc;             // texture it was made from
static bool g_gfSwapped, g_gfFiltered;  // what gfBefore changed for this draw, for gfAfter to undo
static DWORD g_gfMag, g_gfMin;          // the game's stage 0 filters before we forced linear
static int g_gfFails, g_gfLogged;       // more than 3 failed builds: the filter gives up for good
// The game runs its glow pass only while something glowing is in view. A glowing NPC at the edge of the draw distance
// pops in for single frames, and the first frame of a pass lays a misplaced, near-opaque glow over the whole scene
// (a full-screen blink). So a pass that starts after frames without one is not laid over the scene until it has run
// GF_SETTLE frames in a row.
#define GF_SETTLE 4
static int g_gfStartsLogged;
static unsigned g_gfSkipped;

// Frees a source slot and its trail history.
static void gfDropSource(GfSource& e) {
    for (auto& t : e.hist) if (t) { t->Release(); t = 0; }
    e.tex = 0; e.passFrame = ~0u; e.streak = 0; e.glow = false; e.histCur = 0; e.histValid = false; e.trailFrame = ~0u;
}

// Device reset: frees every copy and history (all D3DPOOL_DEFAULT). The trail shader survives.
static void gfRelease() {
    for (auto& t : g_gfTex) if (t) { t->Release(); t = 0; }
    g_gfGen = ~0u; g_gfSrc = 0; g_gfOut = 0;
    for (auto& e : g_gfSources) { gfDropSource(e); }
    g_gfReadSrc = -1;
}

// True when b is a 2D texture that is a render target (fills its top level's desc). Cube and volume
// textures and ordinary game textures are never touched.
static bool gfRtDesc(IDirect3DBaseTexture9* b, D3DSURFACE_DESC* d) {
    if (!b || b->GetType() != D3DRTYPE_TEXTURE) return false;
    if (FAILED(((IDirect3DTexture9*)b)->GetLevelDesc(0, d))) return false;
    return (d->Usage & D3DUSAGE_RENDERTARGET) != 0;
}

// Makes the halved copies of src down to the current target's size; false if anything failed.
// Each step is a linear StretchRect to exactly half, which is an exact 2x2 box average. At most 4 steps
// (2048 -> 128); copies are kept and only remade when the size or format changes.
static bool gfBuild(IDirect3DDevice9* d, IDirect3DTexture9* src, const D3DSURFACE_DESC& sd) {
    IDirect3DSurface9* prev = 0;
    if (FAILED(src->GetSurfaceLevel(0, &prev)) || !prev) return false;
    UINT w = sd.Width, h = sd.Height;
    int k = 0;
    bool ok = true;
    while (k < 4 && (w > g_rtW || h > g_rtH)) {
        w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1;
        if (g_gfTex[k] && (g_gfW[k] != w || g_gfH[k] != h || g_gfFmt[k] != sd.Format)) { g_gfTex[k]->Release(); g_gfTex[k] = 0; }
        if (!g_gfTex[k] && FAILED(d->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, sd.Format, D3DPOOL_DEFAULT, &g_gfTex[k], 0))) {
            g_gfTex[k] = 0; ok = false; break;
        }
        g_gfW[k] = w; g_gfH[k] = h; g_gfFmt[k] = sd.Format;
        IDirect3DSurface9* dst = 0;
        if (FAILED(g_gfTex[k]->GetSurfaceLevel(0, &dst)) || !dst) { ok = false; break; }
        ok = SUCCEEDED(o_StretchRect(d, prev, 0, dst, 0, D3DTEXF_LINEAR));
        prev->Release(); prev = dst; k++;
        if (!ok) break;
    }
    if (prev) prev->Release();
    if (!ok || !k) return false;
    g_gfLast = k - 1;
    return true;
}

// Brightens the averaged copy and merges it with last frame's result; returns what the glow draws should read.
// Any failure just returns the plain copy, so the glow still works without the trail.
static IDirect3DTexture9* gfTrail(IDirect3DDevice9* d, IDirect3DTexture9* cur, GfSource& e) {
    if (!e.glow) return cur;  // other effects reading the scene get the plain averaged copy
    float gain = g_gfGain, trail = g_gfTrail;
    if (gain < 0) gain = 0;
    if (trail > 0.95f) trail = 0.95f;
    if (trail <= 0) { e.histValid = false; if (gain == 1.0f) return cur; }  // both neutral: no pass at all
    if (e.trailFrame == g_frameCounter) return cur;  // once a frame per source
    if (e.trailFrame + 1 != g_frameCounter) e.histValid = false;  // history only from this source's previous frame
    D3DSURFACE_DESC cd; cur->GetLevelDesc(0, &cd);
    // the two history targets follow the copy's size and format; a remake loses the history
    for (auto& t : e.hist) {
        D3DSURFACE_DESC hd;
        if (t && SUCCEEDED(t->GetLevelDesc(0, &hd)) && (hd.Width != cd.Width || hd.Height != cd.Height || hd.Format != cd.Format)) { t->Release(); t = 0; e.histValid = false; }
        if (!t && FAILED(d->CreateTexture(cd.Width, cd.Height, 1, D3DUSAGE_RENDERTARGET, cd.Format, D3DPOOL_DEFAULT, &t, 0))) { t = 0; return cur; }
    }
    if (!g_gfTrailPS && FAILED(d->CreatePixelShader((const DWORD*)g_glowtrail_ps, &g_gfTrailPS))) { g_gfTrailPS = 0; return cur; }
    if (!g_aoVS && FAILED(d->CreateVertexShader((const DWORD*)g_ao_vs, &g_aoVS))) { g_aoVS = 0; return cur; }
    // GlowTrail is a fade per 1/60 s, so the kept share is trail^(dt*60) and the trail is just as long at
    // any frame rate; dt is capped so a hitch does not wipe the history in one go
    LARGE_INTEGER now, f; QueryPerformanceCounter(&now); QueryPerformanceFrequency(&f);
    double dt = e.histValid ? (double)(now.QuadPart - e.trailT.QuadPart) / f.QuadPart : 0;
    if (dt > 0.25) dt = 0.25;
    float keep = e.histValid && trail > 0 ? (float)pow((double)trail, dt * 60.0) : 0.0f;
    e.trailT = now; e.trailFrame = g_frameCounter;

    // we are in the middle of the game's glow pass: save everything, draw into the history, put it all back
    IDirect3DSurface9* rt = 0, * ds = 0, * out = 0;
    d->GetRenderTarget(0, &rt);
    IDirect3DStateBlock9* sb = 0;
    if (!rt || FAILED(d->CreateStateBlock(D3DSBT_ALL, &sb)) || !sb) { if (rt) rt->Release(); return cur; }
    if (o_GetDS) { o_GetDS(d, &ds); o_SetDS(d, 0); } else { d->GetDepthStencilSurface(&ds); d->SetDepthStencilSurface(0); }
    int dst = e.histCur ^ 1;
    e.hist[dst]->GetSurfaceLevel(0, &out);
    o_SetRT(d, 0, out);
    D3DVIEWPORT9 vp = { 0, 0, cd.Width, cd.Height, 0.0f, 1.0f };
    o_SetVP(d, (const Viewport*)&vp);
    o_SetVS(d, g_aoVS); o_SetPS(d, g_gfTrailPS);
    d->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
    o_SetRS(d, D3DRS_ZENABLE, FALSE); o_SetRS(d, D3DRS_ZWRITEENABLE, FALSE);
    o_SetRS(d, D3DRS_ALPHATESTENABLE, FALSE); o_SetRS(d, D3DRS_CULLMODE, D3DCULL_NONE);
    o_SetRS(d, D3DRS_FOGENABLE, FALSE); o_SetRS(d, D3DRS_STENCILENABLE, FALSE);
    o_SetRS(d, D3DRS_SCISSORTESTENABLE, FALSE); o_SetRS(d, D3DRS_COLORWRITEENABLE, 0xF);
    o_SetRS(d, D3DRS_SRGBWRITEENABLE, FALSE); o_SetRS(d, D3DRS_CLIPPLANEENABLE, 0);
    o_SetRS(d, D3DRS_ALPHABLENDENABLE, FALSE);
    for (DWORD s = 0; s < 2; s++) {
        d->SetSamplerState(s, D3DSAMP_MINFILTER, D3DTEXF_POINT); d->SetSamplerState(s, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        d->SetSamplerState(s, D3DSAMP_MIPFILTER, D3DTEXF_NONE); d->SetSamplerState(s, D3DSAMP_SRGBTEXTURE, FALSE);
        d->SetSamplerState(s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP); d->SetSamplerState(s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    }
    o_SetTex(d, 0, cur); o_SetTex(d, 1, e.hist[e.histCur]);
    // c0 as in glowtrail.hlsl; opacity gets only half of a gain above 1, so a brighter glow does not
    // turn into an opaque sheet over the scene
    float c[4] = { gain, keep, gain > 1.0f ? 1.0f + (gain - 1.0f) * 0.5f : gain, 0 };
    o_SetPSConstF(d, 0, c, 1);
    aoQuad(d, (float)cd.Width, (float)cd.Height);
    o_SetTex(d, 0, 0); o_SetTex(d, 1, 0);
    o_SetRT(d, 0, rt);
    sb->Apply(); sb->Release();
    if (o_GetDS) o_SetDS(d, ds); else d->SetDepthStencilSurface(ds);
    if (ds) ds->Release();
    out->Release(); rt->Release();
    e.histCur = dst; e.histValid = true;
    static bool logged;
    if (!logged) { logged = true; logf("glow filter: glow %g, trail %g on a %ux%u copy", gain, trail, cd.Width, cd.Height); }
    return e.hist[dst];
}

// Before every draw. Returns true to skip the draw (the glow laid over the scene while a pass is settling).
// Two cases, both keyed on stage 0's texture being a render target:
//   large read: a big (>= 1024 wide) target read into one at least 4x smaller, not the back buffer
//               -> swap in the averaged copy (and the trail)
//   small over large: a small (<= 512 wide) target drawn into one at least twice as wide -> force linear
// Pass bookkeeping (which source, how many frames in a row) runs even with GlowFilter = 0.
static bool gfBefore(void* dev) {
    g_gfSwapped = g_gfFiltered = false;
    g_gfAct = "";
    if (g_gfFails > 3 || g_rtW < 64) return false;
    IDirect3DDevice9* d = (IDirect3DDevice9*)dev;
    D3DSURFACE_DESC sd;
    if (!gfRtDesc(g_curBase, &sd)) return false;
    if (!g_rtIsBack && sd.Width >= 1024 && g_rtW * 4 <= sd.Width && g_rtH * 4 <= sd.Height) {
        int e = -1;
        for (int i = 0; i < 4; i++) if (g_gfSources[i].tex == g_curBase) { e = i; break; }
        if (e < 0) {  // new source: replace the one unseen longest
            e = 0;
            for (int i = 1; i < 4; i++) if (!g_gfSources[i].tex || (g_gfSources[e].tex && g_gfSources[i].passFrame < g_gfSources[e].passFrame)) e = i;
            gfDropSource(g_gfSources[e]);
            g_gfSources[e].tex = g_curBase;
        }
        g_gfReadSrc = e;
        GfSource& src = g_gfSources[e];
        g_gfPassFrame = src.passFrame; g_gfStreak = src.streak;
        if (src.passFrame != g_frameCounter) {  // first read of this source this frame: update its streak
            unsigned gap = src.passFrame == ~0u ? ~0u : g_frameCounter - src.passFrame - 1;
            src.streak = gap ? 1 : src.streak + 1;
            g_gfStreak = src.streak;
            if (gap && g_gfDiagStarts < 10) { g_gfDiagStarts++; g_gfDiagUntil = g_frameCounter + 6; }
            if (gap && g_gfStartsLogged < 20) {
                g_gfStartsLogged++;
                if (gap == ~0u) logf("glow filter: game glow pass started");
                else logf("glow filter: pass reading %p started after %u frames without one (shown after %d frames in a row)", g_curBase, gap, GF_SETTLE);
            }
            src.passFrame = g_frameCounter;
        }
        g_gfPassFrame = g_frameCounter;
        if (!g_gfOn) { g_gfAct = "filter off"; return false; }
        if (!(g_gfOn & GF_AVG)) { gfNote(sd, 0, "large read (left as is)"); return false; }
        gfNote(sd, 1, "large read -> averaged copy");
        // one build per target binding: every draw into the same small target reuses it, and a new
        // SetRenderTarget (g_rtGen) or another source means the scene may have changed, so rebuild
        if (g_gfGen != g_rtGen || g_gfSrc != g_curBase) {
            if (!gfBuild(d, (IDirect3DTexture9*)g_curBase, sd)) {
                g_gfFails++; g_gfGen = ~0u;
                logf("glow filter: halved copy of a %ux%u target failed (%d)", sd.Width, sd.Height, g_gfFails);
                return false;
            }
            g_gfGen = g_rtGen; g_gfSrc = g_curBase;
            g_gfOut = gfTrail(d, g_gfTex[g_gfLast], src);
            if (g_gfLogged < 4) {
                g_gfLogged++;
                logf("glow filter: %ux%u target read into %ux%u through a %ux%u average", sd.Width, sd.Height, g_rtW, g_rtH, g_gfW[g_gfLast], g_gfH[g_gfLast]);
            }
        }
        o_SetTex(dev, 0, g_gfOut ? g_gfOut : g_gfTex[g_gfLast]);  // the original call: g_curBase keeps the game's texture
        g_gfSwapped = true;
    } else if (sd.Width <= 512 && g_rtW >= sd.Width * 2) {
        if (!g_gfOn) { g_gfAct = "filter off"; return false; }
        // How we tell the glow from other effects reading the scene: FFXI lays the glow over the full-size
        // target with alpha test on and blending off. The source read last is marked as a glow source.
        if (g_rtW >= 1024 && g_gfReadSrc >= 0) {
            DWORD ab = 1, at = 0;
            d->GetRenderState(D3DRS_ALPHABLENDENABLE, &ab); d->GetRenderState(D3DRS_ALPHATESTENABLE, &at);
            GfSource& gs = g_gfSources[g_gfReadSrc];
            if (!ab && at && !gs.glow) {
                gs.glow = true;
                logf("glow filter: a glow reads %p (its copy is laid down with an alpha test)", gs.tex);
            }
        }
        const GfSource* rs = g_gfReadSrc >= 0 ? &g_gfSources[g_gfReadSrc] : 0;
        if ((g_gfOn & GF_HOLD) && g_rtW >= 1024 && rs && rs->passFrame == g_frameCounter && rs->streak < GF_SETTLE) {
            if (!(g_gfSkipped++ & 255)) logf("glow filter: %u glow draws held back while a pass settled", g_gfSkipped);
            gfNote(sd, 2, "small over large HELD BACK");
            return true;
        }
        if (!(g_gfOn & GF_LIN)) { gfNote(sd, 3, "small over large (left as is)"); return false; }
        gfNote(sd, 4, "small over large -> linear");
        // remember the game's filters so gfAfter can put them back; only touch them if they are not linear yet
        d->GetSamplerState(0, D3DSAMP_MAGFILTER, &g_gfMag);
        d->GetSamplerState(0, D3DSAMP_MINFILTER, &g_gfMin);
        if (g_gfMag != D3DTEXF_LINEAR || g_gfMin != D3DTEXF_LINEAR) {
            o_SetSS(dev, 0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
            o_SetSS(dev, 0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
            g_gfFiltered = true;
            if (g_gfLogged < 8) { g_gfLogged++; logf("glow filter: %ux%u target drawn over %ux%u, filter %lu/%lu -> linear", sd.Width, sd.Height, g_rtW, g_rtH, g_gfMag, g_gfMin); }
        }
    }
    return false;
}

// After every draw: undo whatever gfBefore changed, so the game's own state is what it set.
static void gfAfter(void* dev) {
    if (g_gfSwapped) o_SetTex(dev, 0, g_curBase);
    if (g_gfFiltered) { o_SetSS(dev, 0, D3DSAMP_MAGFILTER, g_gfMag); o_SetSS(dev, 0, D3DSAMP_MINFILTER, g_gfMin); }
    g_gfSwapped = g_gfFiltered = false;
}
