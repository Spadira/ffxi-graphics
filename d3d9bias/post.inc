// Scene post-processing ([Post], all live): drawn on the scene right after AO, before the UI, so menus,
// text and the chat log stay untouched. Owns the TAA resolve (the jitter side is in taa.inc), SMAA, bloom
// and the final grade, plus scenePost, the one entry point that runs AO, post and frame generation once
// the scene is finished. Shaders: post.hlsl, taa.hlsl, smaa_ffxi.hlsl.
// Order: TAA, then SMAA, then bloom, then the final pass. The scene is copied to a texture; bloom runs
// through a chain of half-size FP16 targets (prefilter, dual-filter down, tent up added level by level);
// a final pass writes the scene back sharpened, with bloom, graded and dithered.
//   Bloom (intensity, 0 = off), BloomThreshold, BloomKnee (soft threshold width), BloomSpread (how much
//   the wide levels add, 0-1)   Sharpen -1..1 (negative = soften)   Exposure (stops), Contrast, Saturation, Vibrance, Gamma,
//   Warmth (-1 blue .. 1 orange), Tint (-1 green .. 1 magenta)   Dither 0-2 (noise in 1/255 steps)
//   AA: 1 = SMAA (edges only; runs first, so bloom and sharpening see the smoothed scene)
//   AAQuality: SMAA preset 0 low, 1 medium, 2 high (default), 3 ultra; high and ultra also find diagonal edges
#include "smaa/AreaTex.h"
#include "smaa/SearchTex.h"
#include "smaa_q.h"
#include "smaa3_vs.h"
#include "smaa3_ps.h"
#include "taa_ps.h"
#include "post_prefilter_ps.h"
#include "post_down_ps.h"
#include "post_up_ps.h"
#include "post_final_ps.h"
static volatile float g_pBloom, g_pThreshold = 0.75f, g_pKnee = 0.25f, g_pSpread = 0.7f, g_pSharpen, g_pExposure,
    g_pContrast = 1, g_pSaturation = 1, g_pVibrance, g_pGamma = 1, g_pWarmth, g_pTint, g_pDither = 1;
static volatile int g_pAA, g_pAAQuality = 2;
// TAA resolve: two scene-sized FP16 history targets used ping-pong, and last frame's unjittered view*proj
static IDirect3DTexture9* g_taaHist[2];
static IDirect3DSurface9* g_taaHistSurf[2];
static IDirect3DPixelShader9* g_taaPS;
static int g_taaCur;
static double g_taaPrevVP[16];
static bool g_taaPrevValid;
// SMAA: passes 1-2 come in one shader pair per AAQuality preset (made when first picked), pass 3 is shared.
// g_saVS/g_saPS[0..1] point at the current preset's pair.
static IDirect3DVertexShader9* g_saQVS[4][2];
static IDirect3DPixelShader9* g_saQPS[4][2];
static IDirect3DTexture9* g_saEdges, * g_saBlend, * g_saOut, * g_saArea, * g_saSearch;  // area/search: managed, kept
static IDirect3DSurface9* g_saEdgesSurf, * g_saBlendSurf, * g_saOutSurf;
static IDirect3DVertexShader9* g_saVS[3];
static IDirect3DPixelShader9* g_saPS[3];
// Bloom chain: level i is the scene size >> (i + 1). g_pScene is the copy of the scene everything reads.
static const int POST_LEVELS = 6;
static IDirect3DTexture9* g_pScene, * g_pLevel[POST_LEVELS];
static IDirect3DSurface9* g_pSceneSurf, * g_pLevelSurf[POST_LEVELS];
static UINT g_pW, g_pH;
static IDirect3DPixelShader9* g_pPre, * g_pDown, * g_pUp, * g_pFinal;
static bool g_postFailed;  // creation failed once: post-processing stays off for the rest of the run (never reset)

// Drops every size-dependent target (device reset, or the scene size changed). Shaders and the SMAA
// area/search textures are managed or size-free, so they stay.
static void postRelease() {
    for (int i = 0; i < POST_LEVELS; i++) {
        if (g_pLevelSurf[i]) { g_pLevelSurf[i]->Release(); g_pLevelSurf[i] = 0; }
        if (g_pLevel[i]) { g_pLevel[i]->Release(); g_pLevel[i] = 0; }
    }
    if (g_pSceneSurf) { g_pSceneSurf->Release(); g_pSceneSurf = 0; }
    if (g_pScene) { g_pScene->Release(); g_pScene = 0; }
    for (int i = 0; i < 2; i++) {
        if (g_taaHistSurf[i]) { g_taaHistSurf[i]->Release(); g_taaHistSurf[i] = 0; }
        if (g_taaHist[i]) { g_taaHist[i]->Release(); g_taaHist[i] = 0; }
    }
    g_taaPrevValid = false;  // the history is gone, so the next resolve must not read it
    IDirect3DSurface9** ss[3] = { &g_saEdgesSurf, &g_saBlendSurf, &g_saOutSurf };
    IDirect3DTexture9** ts[3] = { &g_saEdges, &g_saBlend, &g_saOut };
    for (int i = 0; i < 3; i++) {
        if (*ss[i]) { (*ss[i])->Release(); *ss[i] = 0; }
        if (*ts[i]) { (*ts[i])->Release(); *ts[i] = 0; }
    }
    g_pW = g_pH = 0;
}

// True when every setting is at its no-op value, so the whole pass (and its scene copy) can be skipped.
// Dither is not checked: with nothing else on, the pass is skipped even if Dither is set.
static bool postNeutral() {
    return !g_pAA && !g_taaOn && g_pBloom <= 0 && g_pSharpen == 0 && g_pExposure == 0 && g_pContrast == 1 && g_pSaturation == 1 && g_pVibrance == 0
        && g_pGamma == 1 && g_pWarmth == 0 && g_pTint == 0;
}

// Makes every target and shader for a scene of rd's size and format; a no-op while the size is unchanged.
// All of TAA's and SMAA's targets are made even when those are off, so toggling them live needs nothing new.
static bool postCreate(IDirect3DDevice9* dev, const D3DSURFACE_DESC& rd) {
    if (g_pScene && g_pW == rd.Width && g_pH == rd.Height) return true;
    postRelease();
    // the scene copy keeps the scene target's format, so StretchRect into it is a plain copy
    if (FAILED(dev->CreateTexture(rd.Width, rd.Height, 1, D3DUSAGE_RENDERTARGET, rd.Format, D3DPOOL_DEFAULT, &g_pScene, 0))) return false;
    g_pScene->GetSurfaceLevel(0, &g_pSceneSurf);
    for (int i = 0; i < POST_LEVELS; i++) {
        UINT w = rd.Width >> (i + 1), h = rd.Height >> (i + 1);
        if (w < 1) w = 1;
        if (h < 1) h = 1;
        // FP16 so bloom keeps its range; 8-bit if the device cannot render to it
        if (FAILED(dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &g_pLevel[i], 0))
         && FAILED(dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_pLevel[i], 0))) return false;
        g_pLevel[i]->GetSurfaceLevel(0, &g_pLevelSurf[i]);
    }
    for (int i = 0; i < 2; i++) {
        if (FAILED(dev->CreateTexture(rd.Width, rd.Height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &g_taaHist[i], 0))) return false;
        g_taaHist[i]->GetSurfaceLevel(0, &g_taaHistSurf[i]);
    }
    if (!g_taaPS && FAILED(dev->CreatePixelShader((const DWORD*)g_taa_ps, &g_taaPS))) return false;
    // SMAA: edges and weights in 8-bit, the anti-aliased output in the scene's own format
    D3DFORMAT saFmt[3] = { D3DFMT_A8R8G8B8, D3DFMT_A8R8G8B8, rd.Format };
    IDirect3DTexture9** saTex[3] = { &g_saEdges, &g_saBlend, &g_saOut };
    IDirect3DSurface9** saSurf[3] = { &g_saEdgesSurf, &g_saBlendSurf, &g_saOutSurf };
    for (int i = 0; i < 3; i++) {
        if (FAILED(dev->CreateTexture(rd.Width, rd.Height, 1, D3DUSAGE_RENDERTARGET, saFmt[i], D3DPOOL_DEFAULT, saTex[i], 0))) return false;
        (*saTex[i])->GetSurfaceLevel(0, saSurf[i]);
    }
    if (!g_saArea) {  // once: SMAA's lookup textures (managed, so they survive a reset) and the pass 3 shaders
        D3DLOCKED_RECT lr;
        if (FAILED(dev->CreateTexture(AREATEX_WIDTH, AREATEX_HEIGHT, 1, 0, D3DFMT_A8L8, D3DPOOL_MANAGED, &g_saArea, 0))) return false;
        if (SUCCEEDED(g_saArea->LockRect(0, &lr, 0, 0))) {
            for (int y = 0; y < AREATEX_HEIGHT; y++) memcpy((BYTE*)lr.pBits + y * lr.Pitch, areaTexBytes + y * AREATEX_PITCH, AREATEX_PITCH);
            g_saArea->UnlockRect(0);
        }
        if (FAILED(dev->CreateTexture(SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, 1, 0, D3DFMT_L8, D3DPOOL_MANAGED, &g_saSearch, 0))) return false;
        if (SUCCEEDED(g_saSearch->LockRect(0, &lr, 0, 0))) {
            for (int y = 0; y < SEARCHTEX_HEIGHT; y++) memcpy((BYTE*)lr.pBits + y * lr.Pitch, searchTexBytes + y * SEARCHTEX_PITCH, SEARCHTEX_PITCH);
            g_saSearch->UnlockRect(0);
        }
        if (FAILED(dev->CreateVertexShader((const DWORD*)g_smaa3_vs, &g_saVS[2])) || FAILED(dev->CreatePixelShader((const DWORD*)g_smaa3_ps, &g_saPS[2]))) return false;
    }
    g_pW = rd.Width; g_pH = rd.Height;
    if (!g_pPre) dev->CreatePixelShader((const DWORD*)g_post_prefilter_ps, &g_pPre);
    if (!g_pDown) dev->CreatePixelShader((const DWORD*)g_post_down_ps, &g_pDown);
    if (!g_pUp) dev->CreatePixelShader((const DWORD*)g_post_up_ps, &g_pUp);
    if (!g_pFinal) dev->CreatePixelShader((const DWORD*)g_post_final_ps, &g_pFinal);
    return g_pPre && g_pDown && g_pUp && g_pFinal;
}

// One full-screen pass: ps reads source on stage 0 (linear or point filtered) into all of target, with
// nc pixel shader constants from c0. Blend state is whatever the caller set.
static void postPass(IDirect3DDevice9* dev, IDirect3DSurface9* target, IDirect3DPixelShader9* ps, IDirect3DTexture9* source,
    bool linear, const float* c, UINT nc) {
    D3DSURFACE_DESC td; target->GetDesc(&td);
    dev->SetRenderTarget(0, target);
    D3DVIEWPORT9 vp = { 0, 0, td.Width, td.Height, 0.0f, 1.0f };
    o_SetVP(dev, (const Viewport*)&vp);
    o_SetPS(dev, ps);
    o_SetTex(dev, 0, source);
    DWORD f = linear ? D3DTEXF_LINEAR : D3DTEXF_POINT;
    dev->SetSamplerState(0, D3DSAMP_MINFILTER, f); dev->SetSamplerState(0, D3DSAMP_MAGFILTER, f);
    o_SetPSConstF(dev, 0, c, nc);
    aoQuad(dev, (float)td.Width, (float)td.Height);
}

// Runs the post chain on the current render target (the finished scene). Every stage reads `scene` and
// the stage after it reads what it wrote. All device state is restored at the end.
static void postApply(IDirect3DDevice9* dev) {
    if (g_postFailed || postNeutral()) return;
    IDirect3DSurface9* rt = 0;
    if (FAILED(dev->GetRenderTarget(0, &rt)) || !rt) return;
    D3DSURFACE_DESC rd; rt->GetDesc(&rd);
    static bool logged;
    if (!postCreate(dev, rd)) {
        logf("post: creating targets or shaders failed (%ux%u format %d); post-processing off", rd.Width, rd.Height, (int)rd.Format);
        g_postFailed = true; postRelease(); rt->Release(); return;
    }
    if (!logged) { logged = true; logf("post: first pass on a %ux%u target, bloom chain %d levels", rd.Width, rd.Height, POST_LEVELS); }
    // the final pass writes back into rt, so everything before it reads this copy
    if (FAILED(dev->StretchRect(rt, 0, g_pSceneSurf, 0, D3DTEXF_NONE))) { rt->Release(); return; }

    IDirect3DStateBlock9* sb = 0;
    if (FAILED(dev->CreateStateBlock(D3DSBT_ALL, &sb)) || !sb) { rt->Release(); return; }
    // unbind the depth buffer (TAA reads it as a texture); the original device calls when the hook is not in
    IDirect3DSurface9* ds = 0;
    if (o_GetDS) { o_GetDS(dev, &ds); o_SetDS(dev, 0); } else { dev->GetDepthStencilSurface(&ds); dev->SetDepthStencilSurface(0); }
    IDirect3DTexture9* depth = 0;  // the scene depth, for TAA's reprojection (only with the INTZ swap)
    if (ds) ds->GetContainer(__uuidof(IDirect3DTexture9), (void**)&depth);
    // same clean full-screen state as aoApply; filters are set per pass
    o_SetVS(dev, g_aoVS);
    dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
    o_SetRS(dev, D3DRS_ZENABLE, FALSE); o_SetRS(dev, D3DRS_ZWRITEENABLE, FALSE);
    o_SetRS(dev, D3DRS_ALPHATESTENABLE, FALSE); o_SetRS(dev, D3DRS_CULLMODE, D3DCULL_NONE);
    o_SetRS(dev, D3DRS_FOGENABLE, FALSE); o_SetRS(dev, D3DRS_STENCILENABLE, FALSE);
    o_SetRS(dev, D3DRS_SCISSORTESTENABLE, FALSE); o_SetRS(dev, D3DRS_COLORWRITEENABLE, 0xF);
    o_SetRS(dev, D3DRS_SRGBWRITEENABLE, FALSE); o_SetRS(dev, D3DRS_CLIPPLANEENABLE, 0);
    o_SetRS(dev, D3DRS_SEPARATEALPHABLENDENABLE, FALSE); o_SetRS(dev, D3DRS_BLENDOP, D3DBLENDOP_ADD);
    o_SetRS(dev, D3DRS_ALPHABLENDENABLE, FALSE);
    for (DWORD s = 0; s < 2; s++) {
        dev->SetSamplerState(s, D3DSAMP_MIPFILTER, D3DTEXF_NONE); dev->SetSamplerState(s, D3DSAMP_SRGBTEXTURE, FALSE);
        dev->SetSamplerState(s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP); dev->SetSamplerState(s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    }
    o_SetTex(dev, 1, 0);
    float w = (float)rd.Width, h = (float)rd.Height;
    IDirect3DTexture9* scene = g_pScene;
    g_taaW = rd.Width; g_taaH = rd.Height;  // next frame's jitter is sized for this target
    sceneCamPick();  // settle this frame's scene camera, used by TAA here and by aoApply next frame
    // a frame without TAA breaks the history: the next one starts fresh instead of blending stale pixels
    if (!g_taaOn || !depth) g_taaPrevValid = false;
    if (g_taaOn && depth) {
        // reprojection: unjittered NDC + depth -> world (inverse of this frame's view*projection) -> previous clip
        double vp[16], inv[16], m[16] = { 0 };
        double proj[16], view[16];
        // the scene camera's projection is the unjittered one; g_aoProj is the fallback before one is picked
        for (int i = 0; i < 16; i++) { proj[i] = g_sceneCamValid ? g_sceneProj[i] : g_aoProj[i]; view[i] = g_sceneCamValid ? g_sceneView[i] : g_view[i]; }
        mul4d(view, proj, vp);
        bool ok = invert4(vp, inv);
        if (ok && g_taaPrevValid) {
            mul4d(inv, g_taaPrevVP, m);
            // shift of a mid-distance point at the screen centre, in pixels (log only)
            double v[4] = { 0, 0, 0.999, 1 }, pc[4];
            for (int j = 0; j < 4; j++) pc[j] = v[0] * m[j] + v[1] * m[4 + j] + v[2] * m[8 + j] + v[3] * m[12 + j];
            if (pc[3] > 0) {
                float mv = (float)sqrt(pow(pc[0] / pc[3] * 0.5 * w, 2) + pow(pc[1] / pc[3] * 0.5 * h, 2));
                if (mv > g_taaMotionMax) g_taaMotionMax = mv;
                if (mv > 1.0f) g_taaShiftFrames++;
            }
        }
        // constants as at the top of taa.hlsl: c1-c4 are the columns of m (zero, so unused, without history)
        float c[6][4] = { { 1 / w, 1 / h, w, h } };
        for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) c[1 + j][i] = (float)m[i * 4 + j];
        c[5][0] = g_taaJx; c[5][1] = g_taaJy; c[5][2] = g_taaBlend; c[5][3] = ok && g_taaPrevValid ? 1.0f : 0.0f;
        int cur = g_taaCur, prev = 1 - g_taaCur;
        dev->SetRenderTarget(0, g_taaHistSurf[cur]);
        D3DVIEWPORT9 tvp = { 0, 0, rd.Width, rd.Height, 0.0f, 1.0f };
        o_SetVP(dev, (const Viewport*)&tvp);
        o_SetPS(dev, g_taaPS);
        o_SetPSConstF(dev, 0, &c[0][0], 6);
        // history linear (the shader's Catmull-Rom builds on bilinear taps), scene and depth point
        IDirect3DBaseTexture9* tex[3] = { g_pScene, g_taaHist[prev], depth };
        for (DWORD s = 0; s < 3; s++) {
            o_SetTex(dev, s, tex[s]);
            DWORD f = s == 1 ? D3DTEXF_LINEAR : D3DTEXF_POINT;
            dev->SetSamplerState(s, D3DSAMP_MINFILTER, f); dev->SetSamplerState(s, D3DSAMP_MAGFILTER, f);
            dev->SetSamplerState(s, D3DSAMP_MIPFILTER, D3DTEXF_NONE); dev->SetSamplerState(s, D3DSAMP_SRGBTEXTURE, FALSE);
            dev->SetSamplerState(s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP); dev->SetSamplerState(s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        }
        aoQuad(dev, w, h);
        o_SetTex(dev, 1, 0); o_SetTex(dev, 2, 0);
        scene = g_taaHist[cur];  // what we just wrote is both this frame's result and next frame's history
        g_taaCur = prev;
        memcpy(g_taaPrevVP, vp, sizeof(vp));
        // TAA health summary every 30 s; also asks sceneCamPick to dump its camera table next frame
        static unsigned frames, used; static DWORD logT;
        frames++; if (c[5][3] > 0) used++;
        if (GetTickCount() - logT > 30000) {
            logT = GetTickCount();
            logf("TAA: history used in %u of %u frames; centre moved >1 px in %u frames (largest %.2f px); up to %d cameras per frame; scene %ux%u; %u shader transforms jittered",
                used, frames, g_taaShiftFrames, g_taaMotionMax, g_sceneCamMaxDistinct, rd.Width, rd.Height, g_taaVSJittered);
            logf("TAA: scene draws unjittered as moving %u, jittered as static %u (%u vertex buffers seen written); scene camera changed %u times",
                g_taaDynDraws, g_taaStaticDraws, (unsigned)g_vbWritten.size(), g_sceneCamSwitches);
            g_sceneCamSwitches = 0;
            g_sceneCamLogNext = true;
            g_taaVSJittered = 0; g_taaDynDraws = g_taaStaticDraws = 0;
            frames = used = 0; g_taaMotionMax = 0; g_taaShiftFrames = 0; g_sceneCamMaxDistinct = 0;
        }
        g_taaPrevValid = ok;
    }
    if (depth) depth->Release();
    // SMAA on the (TAA-resolved) scene: edges, blend weights, then neighbourhood blending into g_saOut
    if (g_pAA) {
        int q = g_pAAQuality < 0 ? 0 : g_pAAQuality > 3 ? 3 : g_pAAQuality;
        for (int i = 0; i < 2; i++) {
            if (!g_saQVS[q][i]) dev->CreateVertexShader((const DWORD*)g_smaaVSq[q][i], &g_saQVS[q][i]);
            if (!g_saQPS[q][i]) dev->CreatePixelShader((const DWORD*)g_smaaPSq[q][i], &g_saQPS[q][i]);
            g_saVS[i] = g_saQVS[q][i]; g_saPS[i] = g_saQPS[q][i];
        }
        float m[4] = { 1 / w, 1 / h, w, h };
        o_SetVSConstF(dev, 0, m, 1);
        IDirect3DSurface9* targets[3] = { g_saEdgesSurf, g_saBlendSurf, g_saOutSurf };
        for (int i = 0; i < 3; i++) {
            dev->SetRenderTarget(0, targets[i]);
            D3DVIEWPORT9 vp = { 0, 0, rd.Width, rd.Height, 0.0f, 1.0f };
            o_SetVP(dev, (const Viewport*)&vp);
            if (i < 2) o_Clear(dev, 0, 0, D3DCLEAR_TARGET, 0, 1.0f, 0);  // edge detection discards edgeless pixels
            o_SetVS(dev, g_saVS[i]); o_SetPS(dev, g_saPS[i]);
            o_SetPSConstF(dev, 0, m, 1);
            // samplers as listed at the top of smaa_ffxi.hlsl
            IDirect3DBaseTexture9* tex[3] = { i == 1 ? g_saEdges : scene, i == 1 ? g_saArea : i == 2 ? g_saBlend : 0, i == 1 ? g_saSearch : 0 };
            for (DWORD s = 0; s < 3; s++) {
                o_SetTex(dev, s, tex[s]);
                DWORD f = (i == 0 || s == 2) ? D3DTEXF_POINT : D3DTEXF_LINEAR;
                dev->SetSamplerState(s, D3DSAMP_MINFILTER, f); dev->SetSamplerState(s, D3DSAMP_MAGFILTER, f);
                dev->SetSamplerState(s, D3DSAMP_MIPFILTER, D3DTEXF_NONE); dev->SetSamplerState(s, D3DSAMP_SRGBTEXTURE, FALSE);
                dev->SetSamplerState(s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP); dev->SetSamplerState(s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
            }
            aoQuad(dev, w, h);
        }
        o_SetTex(dev, 1, 0); o_SetTex(dev, 2, 0);
        o_SetVS(dev, g_aoVS);  // the remaining passes use the plain quad VS again
        scene = g_saOut;
    }
    // bloom: prefilter into level 0, downsample to the smallest level, then add each level into the one
    // above it (additive blend) on the way back up; level 0 ends up holding the whole glow
    if (g_pBloom > 0) {
        float c[4] = { 1 / w, 1 / h, g_pThreshold, g_pKnee > 0.001f ? g_pKnee : 0.001f };
        postPass(dev, g_pLevelSurf[0], g_pPre, scene, true, c, 1);
        for (int i = 1; i < POST_LEVELS; i++) {
            float d[4] = { 1.0f / (float)(rd.Width >> i), 1.0f / (float)(rd.Height >> i), 0, 0 };
            postPass(dev, g_pLevelSurf[i], g_pDown, g_pLevel[i - 1], true, d, 1);
        }
        o_SetRS(dev, D3DRS_ALPHABLENDENABLE, TRUE);
        o_SetRS(dev, D3DRS_SRCBLEND, D3DBLEND_ONE); o_SetRS(dev, D3DRS_DESTBLEND, D3DBLEND_ONE);
        for (int i = POST_LEVELS - 2; i >= 0; i--) {
            float u[4] = { 1.0f / (float)(rd.Width >> (i + 2)), 1.0f / (float)(rd.Height >> (i + 2)), g_pSpread, 0 };
            postPass(dev, g_pLevelSurf[i], g_pUp, g_pLevel[i + 1], true, u, 1);
        }
        o_SetRS(dev, D3DRS_ALPHABLENDENABLE, FALSE);
    }
    // final pass back into the game's scene target: sharpen, bloom, grade, dither (c0-c2 as in ps_final)
    float gamma = g_pGamma > 0.1f ? g_pGamma : 0.1f;
    float f[3][4] = {
        { 1 / w, 1 / h, g_pSharpen, g_pBloom > 0 ? g_pBloom : 0 },
        { powf(2.0f, g_pExposure), g_pContrast, g_pSaturation, 1 / gamma },
        { g_pVibrance, g_pWarmth, g_pDither, g_pTint } };
    o_SetTex(dev, 1, g_pBloom > 0 ? g_pLevel[0] : 0);
    dev->SetSamplerState(1, D3DSAMP_MINFILTER, D3DTEXF_LINEAR); dev->SetSamplerState(1, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    o_SetRS(dev, D3DRS_COLORWRITEENABLE, 0x7);  // keep the scene target's alpha: FFXI composites its scene target with it
    postPass(dev, rt, g_pFinal, scene, false, &f[0][0], 3);
    o_SetTex(dev, 0, 0); o_SetTex(dev, 1, 0);
    sb->Apply(); sb->Release();
    if (o_GetDS) o_SetDS(dev, ds); else dev->SetDepthStencilSurface(ds);
    if (ds) ds->Release();
    rt->Release();
}

// The scene is finished: AO, then post-processing, then frame generation's capture, then TAA stops jittering.
// Runs at most once a frame (g_aoDone), from whichever comes first: the game switching from its own scene
// target to the back buffer (FFXI draws the 3D scene into a render target of its own), the depth clear
// that ends the scene, or Present when the scene went straight to the back buffer.
// Also handles the AO debug dumps.
static void scenePost(IDirect3DDevice9* dev) {
    g_aoDone = true;
    aoApply(dev);
    // aoApply may have bailed before making the quad VS (AO off); post-processing needs it either way
    if (!g_aoVS) dev->CreateVertexShader((const DWORD*)g_ao_vs, &g_aoVS);
    postApply(dev);
    fgSceneEnd(dev);  // frame generation: the finished scene, before the UI
    g_aoApplied++;
    // dump on [AO] DumpFrame's frame, or when a d3d9_aodump file shows up (checked every 30th frame;
    // the file is deleted after the dump)
    // The path is only built on frames that can dump: controlPath checks the game folder on disk, and this
    // runs every frame.
    char path[MAX_PATH] = "";
    if ((g_aoDumpAt && g_aoApplied == g_aoDumpAt) || g_aoApplied % 30 == 0) controlPath(path, "d3d9_aodump");
    bool dump = (g_aoDumpAt && g_aoApplied == g_aoDumpAt) || (g_aoApplied % 30 == 0 && GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES);
    if (g_aoDumpAt && g_aoApplied == g_aoDumpAt + 1) {  // the next frame too ([AO] DumpFrame): frame-to-frame stability
        IDirect3DSurface9* nrt = 0;
        if (SUCCEEDED(dev->GetRenderTarget(0, &nrt)) && nrt) { aoDumpSurface(dev, nrt, "ao_dump_next.bmp"); nrt->Release(); }
    }
    IDirect3DSurface9* rt = 0;
    taaSceneDone(dev, (SetTransform_t2)o_SetTransform);  // the UI and the composite are drawn unjittered
    if (dump && SUCCEEDED(dev->GetRenderTarget(0, &rt)) && rt) {
        DeleteFileA(path);
        if (g_aoSurf) aoDumpSurface(dev, g_aoSurf, "ao_dump_raw.bmp");
        aoDumpSurface(dev, rt, "ao_dump.bmp");
        rt->Release();
    }
}
