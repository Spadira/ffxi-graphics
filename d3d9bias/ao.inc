// Ambient occlusion and screen-space sun shadows, drawn on the finished 3D scene before the UI.
// Shaders live in ao.hlsl; scenePost (post.inc) calls aoApply and then runs the rest of the post chain.
//
// AO ([AO] Enabled = 1, read at game start) needs DXVK, whose INTZ depth textures can be read.
// It rides on the depth test's swap: the game's depth buffer is replaced by a readable INTZ texture, and at
// the game's second depth clear of a frame (the scene is finished, the UI comes next) the AO is drawn: pass 1
// computes occlusion into a screen-sized target, pass 2 blurs it (depth-aware) and multiplies it onto the
// current render target. Frames with only one depth clear get it at Present instead. The scene's
// projection is the last perspective one the game set. Live settings: Radius (world units), Intensity,
// Bias, MaxPixels (largest sample radius on screen), FadeStart/FadeEnd (distance where it fades out),
// Debug (1 = show the occlusion alone). A file d3d9_aodump in the control folder (or [AO] DumpFrame = n
// at start) writes ao_dump.bmp next to the log.
#include "ao_vs.h"
#include "ao_ps.h"
#include "aoblur_ps.h"
#include "sshadow_ps.h"
// Screen-space sun shadows ([Shadows] Screen and Screen*, live): FFXI's brightest directional light is the
// sun (or moon); its direction and brightness are taken as the game sets it. The shadow is multiplied into
// the AO target before the blur, only on sun-facing surfaces, scaled by the sun's brightness (weak at dusk,
// gone at night and under dim indoor lights), and only takes a share of the light (ambient and lamps stay).
static volatile int g_ssOn;
static volatile float g_ssStrength = 0.5f, g_ssLength = 3.0f, g_ssThickness = 1.5f, g_ssBias = 0.05f;
static float g_sunDir[3] = { 0, -1, 0 }, g_sunLum;   // direction the light travels (world), brightness
static IDirect3DPixelShader9* g_ssPS;

// Called from the SetLight hook. FFXI sets several directional lights a frame; we keep the brightest one
// (largest diffuse channel) as the sun. Point and spot lights are ignored.
static void sunFromLight(const D3DLIGHT9* l) {
    if (l->Type != D3DLIGHT_DIRECTIONAL) return;
    float lum = l->Diffuse.r > l->Diffuse.g ? (l->Diffuse.r > l->Diffuse.b ? l->Diffuse.r : l->Diffuse.b) : (l->Diffuse.g > l->Diffuse.b ? l->Diffuse.g : l->Diffuse.b);
    float len = sqrtf(l->Direction.x * l->Direction.x + l->Direction.y * l->Direction.y + l->Direction.z * l->Direction.z);
    if (len < 1e-6f) return;
    static unsigned frame; static float best;
    if (frame != g_frameCounter) { frame = g_frameCounter; best = -1; }  // the brightest directional light of the frame
    if (lum < best) return;
    best = lum; g_sunLum = lum;
    g_sunDir[0] = l->Direction.x / len; g_sunDir[1] = l->Direction.y / len; g_sunDir[2] = l->Direction.z / len;
}

// [AO] live settings (see the header), and the AO target plus shaders, made on first use.
static volatile float g_aoRadius = 1.0f, g_aoIntensity = 1.0f, g_aoBias = 0.02f, g_aoMaxPx = 80.0f, g_aoFadeStart = 60.0f, g_aoFadeEnd = 120.0f;
static volatile int g_aoDebug;
static int g_aoDumpAt, g_aoApplied;  // [AO] DumpFrame, and how many frames scenePost has run (for the dump)
static IDirect3DTexture9* g_aoTex;
static IDirect3DSurface9* g_aoSurf;
static IDirect3DVertexShader9* g_aoVS;
static IDirect3DPixelShader9* g_aoPS, * g_aoBlurPS;  // g_aoVS is the shared full-screen-quad VS (post, glow trail use it too)

// Drops the screen-sized AO target (device reset, or the size changed). Shaders are kept.
static void aoRelease() {
    if (g_aoSurf) { g_aoSurf->Release(); g_aoSurf = 0; }
    if (g_aoTex) { g_aoTex->Release(); g_aoTex = 0; }
}

// Called on every SetTransform(PROJECTION). Remembers whether draws are 3D now, and keeps the last
// perspective projection so the AO shader can rebuild view positions from depth.
static void aoSetProj(const D3DMATRIX* m) {
    g_projPersp = m->_34 != 0.0f;
    if (!g_projPersp) return;  // orthographic: the UI, keep the scene's projection
    memcpy(g_aoProj, &m->_11, sizeof(g_aoProj));
    g_aoHaveProj = true;
}

// Writes a render target to a 24-bit BMP next to the log (debug dumps only, not per frame).
// Assumes a 32-bit format and copies the low 3 bytes of each pixel (B, G, R for A8R8G8B8/X8R8G8B8).
static void aoDumpSurface(IDirect3DDevice9* dev, IDirect3DSurface9* rt, const char* name) {
    D3DSURFACE_DESC d; rt->GetDesc(&d);
    IDirect3DSurface9* mem = 0;
    if (FAILED(dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &mem, 0)) || !mem) return;
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(dev->GetRenderTargetData(rt, mem)) && SUCCEEDED(mem->LockRect(&lr, 0, D3DLOCK_READONLY))) {
        char path[MAX_PATH]; controlPath(path, name);
        if (FILE* f = _fsopen(path, "wb", _SH_DENYNO)) {
            UINT row = (d.Width * 3 + 3) & ~3u;  // BMP rows are padded to 4 bytes, and stored bottom-up
            BITMAPFILEHEADER fh = { 0x4D42, (DWORD)(54 + row * d.Height), 0, 0, 54 };
            BITMAPINFOHEADER ih = { 40, (LONG)d.Width, (LONG)d.Height, 1, 24 };
            fwrite(&fh, sizeof(fh), 1, f); fwrite(&ih, sizeof(ih), 1, f);
            std::vector<BYTE> line(row);
            for (int y = (int)d.Height - 1; y >= 0; y--) {
                const BYTE* p = (const BYTE*)lr.pBits + y * lr.Pitch;
                for (UINT x = 0; x < d.Width; x++) memcpy(&line[x * 3], p + x * 4, 3);
                fwrite(line.data(), 1, row, f);
            }
            fclose(f);
            logf("AO: wrote %s (%ux%u)", path, d.Width, d.Height);
        }
        mem->UnlockRect();
    }
    mem->Release();
}

// Draws a full-screen quad (XYZ + one UV) for a w x h target. Every full-screen pass in the add-on uses it.
static void aoQuad(IDirect3DDevice9* dev, float w, float h) {
    float ox = -1.0f / w, oy = 1.0f / h;  // D3D9 half-pixel: texel centres on pixel centres
    float quad[4][5] = { { -1 + ox, 1 + oy, 0, 0, 0 }, { 1 + ox, 1 + oy, 0, 1, 0 }, { -1 + ox, -1 + oy, 0, 0, 1 }, { 1 + ox, -1 + oy, 0, 1, 1 } };
    o_DrawUP(dev, D3DPT_TRIANGLESTRIP, 2, quad, sizeof(quad[0]));
}

// Draws AO and/or sun shadows onto the current render target (the finished scene). Saves and restores all
// device state around it, so the game never sees what we changed.
static void aoApply(IDirect3DDevice9* dev) {
    g_aoDone = true;
    // the sun needs a little brightness to cast anything; below that the shadow pass is skipped
    bool doAO = g_aoOn && g_aoIntensity > 0.0f, doShadow = g_ssOn && g_ssStrength > 0.0f && g_sunLum > 0.02f;
    if (!g_aoHaveProj || (!doAO && !doShadow)) return;
    // the depth: the readable texture behind the depth surface bound for the scene. Without the INTZ swap
    // (not DXVK, or the swap is off) the surface has no texture container and AO cannot run.
    IDirect3DSurface9* bound = 0;
    IDirect3DTexture9* depth = 0;
    o_GetDS(dev, &bound);
    if (bound) bound->GetContainer(__uuidof(IDirect3DTexture9), (void**)&depth);
    if (bound) bound->Release();
    static int noDepth;
    if (!depth) { if (noDepth++ < 3) logf("AO: the scene's depth surface is not readable; skipped"); return; }
    IDirect3DSurface9* rt = 0;
    if (FAILED(dev->GetRenderTarget(0, &rt)) || !rt) { depth->Release(); return; }
    D3DSURFACE_DESC rd, dd;
    rt->GetDesc(&rd); depth->GetLevelDesc(0, &dd);
    static int logged;
    // the shaders map one UV to both the colour and the depth, so they must be the same size
    if (rd.Width != dd.Width || rd.Height != dd.Height) {
        if (logged++ < 3) logf("AO: render target %ux%u does not match the depth buffer %ux%u; skipped", rd.Width, rd.Height, dd.Width, dd.Height);
        rt->Release(); depth->Release(); return;
    }
    // shaders and the AO target are made on first use; the target is remade when the scene size changes
    if (!g_aoVS && FAILED(dev->CreateVertexShader((const DWORD*)g_ao_vs, &g_aoVS))) g_aoVS = 0;
    if (!g_aoPS && FAILED(dev->CreatePixelShader((const DWORD*)g_ao_ps, &g_aoPS))) g_aoPS = 0;
    if (!g_aoBlurPS && FAILED(dev->CreatePixelShader((const DWORD*)g_aoblur_ps, &g_aoBlurPS))) g_aoBlurPS = 0;
    if (!g_ssPS && FAILED(dev->CreatePixelShader((const DWORD*)g_sshadow_ps, &g_ssPS))) g_ssPS = 0;
    if (g_aoTex) { D3DSURFACE_DESC ad; g_aoSurf->GetDesc(&ad); if (ad.Width != rd.Width || ad.Height != rd.Height) aoRelease(); }
    if (!g_aoTex && SUCCEEDED(dev->CreateTexture(rd.Width, rd.Height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_aoTex, 0)))
        g_aoTex->GetSurfaceLevel(0, &g_aoSurf);
    if (!g_aoVS || !g_aoPS || !g_aoBlurPS || !g_aoSurf) {
        if (logged++ < 3) logf("AO: shader or target creation failed; skipped");
        rt->Release(); depth->Release(); return;
    }
    if (!logged++) logf("AO: first pass on a %ux%u target (format %d, depth %p), projection _11 %g _22 %g _33 %g _34 %g _43 %g",
        rd.Width, rd.Height, (int)rd.Format, (void*)depth, g_aoProj[0], g_aoProj[5], g_aoProj[10], g_aoProj[11], g_aoProj[14]);

    // snapshot of every device state, applied at the end; the depth surface is put back separately
    IDirect3DStateBlock9* sb = 0;
    if (FAILED(dev->CreateStateBlock(D3DSBT_ALL, &sb)) || !sb) { rt->Release(); depth->Release(); return; }
    IDirect3DSurface9* ds = 0;
    o_GetDS(dev, &ds);
    o_SetDS(dev, 0);  // the depth texture is read now, so it cannot stay bound as the depth buffer
    float w = (float)rd.Width, h = (float)rd.Height;
    // c0-c4 as laid out at the top of ao.hlsl (projection terms, target size, AO settings, fade)
    float c[5][4] = {
        { g_aoProj[0], g_aoProj[5], g_aoProj[8], g_aoProj[9] },
        { g_aoProj[10], g_aoProj[14], g_aoProj[11], g_aoProj[15] },
        { 1.0f / w, 1.0f / h, w, h },
        { g_aoRadius, g_aoIntensity, g_aoBias, g_aoMaxPx },
        { g_aoFadeStart, g_aoFadeEnd, 0, 0 } };
    o_SetPSConstF(dev, 0, &c[0][0], 5);
    // the sun, toward it, in the scene camera's space (row vector times the view's 3x3; the view may scale,
    // hence the normalise). The scene camera (taa.inc) is preferred over g_view, which by now may hold
    // whatever camera the game set last (a shadow or reflection pass).
    const double* V = g_sceneCamValid ? g_sceneView : g_view;
    float L[3] = { -g_sunDir[0], -g_sunDir[1], -g_sunDir[2] }, Lv[3];
    for (int j = 0; j < 3; j++) Lv[j] = (float)(L[0] * V[j] + L[1] * V[4 + j] + L[2] * V[8 + j]);
    float ll = sqrtf(Lv[0] * Lv[0] + Lv[1] * Lv[1] + Lv[2] * Lv[2]);
    if (ll > 1e-6f) for (int j = 0; j < 3; j++) Lv[j] /= ll;
    float sunFactor = g_sunLum / 0.6f > 1.0f ? 1.0f : g_sunLum / 0.6f;  // full strength from a diffuse of 0.6 up
    // c5-c6 as in ps_shadow (ao.hlsl)
    float cs[2][4] = { { Lv[0], Lv[1], Lv[2], g_ssStrength * sunFactor }, { g_ssLength, g_ssThickness, g_ssBias, 0 } };
    o_SetPSConstF(dev, 5, &cs[0][0], 2);
    // clean full-screen state: whatever the game left set (fog, alpha test, scissor, clip planes...) must
    // not touch our passes. Point sampling so depth and AO are read texel for texel.
    o_SetVS(dev, g_aoVS);
    dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
    o_SetRS(dev, D3DRS_ZENABLE, FALSE); o_SetRS(dev, D3DRS_ZWRITEENABLE, FALSE);
    o_SetRS(dev, D3DRS_ALPHATESTENABLE, FALSE); o_SetRS(dev, D3DRS_CULLMODE, D3DCULL_NONE);
    o_SetRS(dev, D3DRS_FOGENABLE, FALSE); o_SetRS(dev, D3DRS_STENCILENABLE, FALSE);
    o_SetRS(dev, D3DRS_SCISSORTESTENABLE, FALSE); o_SetRS(dev, D3DRS_COLORWRITEENABLE, 0xF);
    o_SetRS(dev, D3DRS_SRGBWRITEENABLE, FALSE); o_SetRS(dev, D3DRS_CLIPPLANEENABLE, 0);
    o_SetRS(dev, D3DRS_SEPARATEALPHABLENDENABLE, FALSE); o_SetRS(dev, D3DRS_BLENDOP, D3DBLENDOP_ADD);
    for (DWORD s = 0; s < 2; s++) {
        dev->SetSamplerState(s, D3DSAMP_MINFILTER, D3DTEXF_POINT); dev->SetSamplerState(s, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        dev->SetSamplerState(s, D3DSAMP_MIPFILTER, D3DTEXF_NONE); dev->SetSamplerState(s, D3DSAMP_SRGBTEXTURE, FALSE);
        dev->SetSamplerState(s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP); dev->SetSamplerState(s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    }
    D3DVIEWPORT9 vp = { 0, 0, rd.Width, rd.Height, 0.0f, 1.0f };
    // pass 1: occlusion into the AO target (plain white when only the shadows are on)
    dev->SetRenderTarget(0, g_aoSurf);
    o_SetVP(dev, (const Viewport*)&vp);
    o_SetRS(dev, D3DRS_ALPHABLENDENABLE, FALSE);
    o_SetTex(dev, 0, depth); o_SetTex(dev, 1, 0);
    if (doAO) { o_SetPS(dev, g_aoPS); aoQuad(dev, w, h); }
    else o_Clear(dev, 0, 0, D3DCLEAR_TARGET, 0xFFFFFFFF, 1.0f, 0);
    if (doShadow && g_ssPS) {  // sun shadows multiplied into the same target (dest * src), so one blur serves both
        o_SetRS(dev, D3DRS_ALPHABLENDENABLE, TRUE);
        o_SetRS(dev, D3DRS_SRCBLEND, D3DBLEND_ZERO); o_SetRS(dev, D3DRS_DESTBLEND, D3DBLEND_SRCCOLOR);
        o_SetPS(dev, g_ssPS);
        aoQuad(dev, w, h);
        o_SetRS(dev, D3DRS_ALPHABLENDENABLE, FALSE);
    }
    // pass 2: blur, multiplied onto the scene (colour only: FFXI composites its scene target with its alpha)
    dev->SetRenderTarget(0, rt);
    o_SetRS(dev, D3DRS_COLORWRITEENABLE, 0x7);
    o_SetVP(dev, (const Viewport*)&vp);
    o_SetPS(dev, g_aoBlurPS);
    o_SetTex(dev, 1, g_aoTex);
    if (!g_aoDebug) {  // Debug = 1 leaves blending off, so the blurred occlusion replaces the scene
        o_SetRS(dev, D3DRS_ALPHABLENDENABLE, TRUE);
        o_SetRS(dev, D3DRS_SRCBLEND, D3DBLEND_ZERO); o_SetRS(dev, D3DRS_DESTBLEND, D3DBLEND_SRCCOLOR);
    }
    aoQuad(dev, w, h);
    // unbind our textures before restoring, so the depth texture is not left bound while it is the depth buffer again
    o_SetTex(dev, 0, 0); o_SetTex(dev, 1, 0);
    sb->Apply(); sb->Release();
    o_SetDS(dev, ds);
    if (ds) ds->Release();
    depth->Release();
    rt->Release();
}
