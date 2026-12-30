// Per-pixel fixed-function test: draws FFXI-like lit fixed-function scenes through d3d8.dll on a finely
// tessellated grid (so per-vertex and per-pixel lighting nearly agree) and writes the back buffer to
// fftest_<scene>.raw (W x H BGRA). Run once with [Lights] PerPixel = 0 and once with 1 and diff.
// Usage: fftest <path to d3d8.dll> <scene 1-9>   (ffxigraphics.ini beside the dll picks backend and settings)
// Build: cl /nologo /EHsc /W1 /I..\d3d8to9\source fftest.cpp user32.lib (the *_run.ps1 scripts do this).
// Scripts: fftest_run.ps1 (PerPixel 0 vs 1, all scenes), lamphold_run.ps1, glowlog_run.ps1, remix_run.ps1.
// Scenes: 1 sun only; 2 a "character" (world scaled 1.2, normals not renormalised, second lamp, vertex range fog,
// ambient from the vertex colour); 3 the grid through a fixed-function vertex declaration; 4 stage 0 with
// camera-space normal texgen (stays fixed-function); 5 / 6 like 2 with a scaled VIEW (5 unnormalised, 6
// normalised); 7 FFXI's own right-handed camera and projection, with the scaled VIEW; 8 state set through a state
// block; 9 the same final state as 8 set directly (control).
// Everything else is switched by FFTEST_* environment variables, each explained where it is read. Only the last
// frame is read back; the add-on gets 1.5 s to read the ini before the first frame.
#include <windows.h>
#include <stdio.h>
#include <math.h>
#include <vector>
#include "d3d8.hpp"

typedef IDirect3D8* (WINAPI* Create8_t)(UINT);
struct Vtx { float x, y, z, nx, ny, nz; DWORD c; float u, v; };  // kFVF's layout
static const DWORD kFVF = D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_DIFFUSE | D3DFVF_TEX1;
static void ident(D3DMATRIX& m) { memset(&m, 0, sizeof(m)); m._11 = m._22 = m._33 = m._44 = 1; }

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    int scene = atoi(argv[2]);
    setvbuf(stdout, 0, _IONBF, 0);
    HMODULE m = LoadLibraryA(argv[1]);
    Create8_t create = m ? (Create8_t)GetProcAddress(m, "Direct3DCreate8") : 0;
    IDirect3D8* d3d = create ? create(220) : 0;
    if (!d3d) { printf("no d3d8\n"); return 1; }
    const int W = getenv("FFTEST_W") ? atoi(getenv("FFTEST_W")) : 320, H = getenv("FFTEST_H") ? atoi(getenv("FFTEST_H")) : 240;
    HWND w = CreateWindowA("STATIC", "t", WS_OVERLAPPEDWINDOW, 0, 0, W, H, 0, 0, 0, 0);  // hidden unless FFTEST_SHOW
    // FFTEST_SHOW: a visible window with a message pump and ~30 fps (RTX Remix test: it presents its own image)
    const bool show = getenv("FFTEST_SHOW") != 0;
    if (show) { SetWindowTextA(w, "fftest"); ShowWindow(w, SW_SHOWNORMAL); SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE); UpdateWindow(w); }
    D3DPRESENT_PARAMETERS8 pp = {};
    pp.BackBufferWidth = W; pp.BackBufferHeight = H; pp.BackBufferFormat = D3DFMT_X8R8G8B8; pp.BackBufferCount = 1;
    pp.Windowed = TRUE; pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.hDeviceWindow = w;
    pp.EnableAutoDepthStencil = TRUE; pp.AutoDepthStencilFormat = D3DFMT_D24S8; pp.Flags = 1;  // lockable back buffer
    IDirect3DDevice8* dev = 0;
    HRESULT hr = d3d->CreateDevice(0, D3DDEVTYPE_HAL, w, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev);
    if (!dev) { printf("CreateDevice %08lx\n", hr); return 1; }

    // Smooth colour texture (bilinear-friendly) with an alpha ramp.
    IDirect3DTexture8* tex = 0;
    dev->CreateTexture(64, 64, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex);
    D3DLOCKED_RECT lr;
    if (tex && SUCCEEDED(tex->LockRect(0, &lr, 0, 0))) {
        for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++)
            ((DWORD*)((BYTE*)lr.pBits + y * lr.Pitch))[x] = getenv("FFTEST_CHECKER")  // 1-texel checkerboard: shimmers at a distance (TAA test)
                ? (((x ^ y) & 1) ? 0xFFF0F0F0 : 0xFF202020) : D3DCOLOR_ARGB(128 + x, 120 + x * 2, 200 - y * 2, 90 + (x + y));
        tex->UnlockRect(0);
    }
    if (getenv("FFTEST_CUTTEX") && tex) {  // draw with a mipped cut-out texture (sharpen test: compare FoliageSharpen 0 / 16 images)
        tex->Release(); tex = 0;
        dev->CreateTexture(256, 256, 0, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex);
        if (tex && SUCCEEDED(tex->LockRect(0, &lr, 0, 0))) {
            for (int y = 0; y < 256; y++) for (int x = 0; x < 256; x++)
                ((DWORD*)((BYTE*)lr.pBits + y * lr.Pitch))[x] = ((x % 7) < 2 && (y % 5) < 2) ? 0x80F0F0F0 : 0x00802010;
            tex->UnlockRect(0);
        }
        // FFTEST_MIPCOLORS=1: every smaller level a different solid colour, so an image shows which level is sampled
        // ([Mips] Sharpen test: positive picks bigger levels, negative smaller ones).
        static const DWORD lvCol[9] = {0, 0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFF00, 0xFF00FFFF, 0xFFFF00FF, 0xFFFFFFFF, 0xFF000000};
        if (tex && getenv("FFTEST_MIPCOLORS"))
            for (UINT lv = 1; lv < tex->GetLevelCount() && lv < 9; lv++)
                if (SUCCEEDED(tex->LockRect(lv, &lr, 0, 0))) {
                    UINT n = 256 >> lv;
                    for (UINT y = 0; y < n; y++) for (UINT x = 0; x < n; x++) ((DWORD*)((BYTE*)lr.pBits + y * lr.Pitch))[x] = lvCol[lv];
                    tex->UnlockRect(lv);
                }
    }
    // FFTEST_CUTOUT=1 / 2 / 3 ([Mips] Foliage test): prints each level's passing share and colour as read back.
    // Nothing of it is drawn.
    if (getenv("FFTEST_CUTOUT") && getenv("FFTEST_CUTOUT")[0] != '3') {  // cut-out mip rebuild: write only level 0 (leaf dots, FFXI alpha 0x80), read the rest back
        IDirect3DTexture8* cut = 0;
        dev->CreateTexture(256, 256, 0, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &cut);
        bool viaSurface = getenv("FFTEST_CUTOUT")[0] == '2';  // 2: every level through its surface, small ones box-filtered (D3DX style)
        IDirect3DSurface8* s0 = 0;
        if (viaSurface && cut) cut->GetSurfaceLevel(0, &s0);
        if (cut && SUCCEEDED(viaSurface ? s0->LockRect(&lr, 0, 0) : cut->LockRect(0, &lr, 0, 0))) {
            for (int y = 0; y < 256; y++) for (int x = 0; x < 256; x++)
                ((DWORD*)((BYTE*)lr.pBits + y * lr.Pitch))[x] = ((x % 7) < 2 && (y % 5) < 2) ? 0x80409030 : 0x00000000;
            if (viaSurface) s0->UnlockRect(); else cut->UnlockRect(0);
            if (s0) s0->Release();
            for (UINT k = 1; viaSurface && k < cut->GetLevelCount(); k++) {
                IDirect3DSurface8* s = 0; cut->GetSurfaceLevel(k, &s);
                D3DSURFACE_DESC8 d; s->GetDesc(&d);
                if (SUCCEEDED(s->LockRect(&lr, 0, 0))) {  // plain box filter of the 256x256 pattern
                    UINT f = 256 / d.Width;
                    for (UINT y = 0; y < d.Height; y++) for (UINT x = 0; x < d.Width; x++) {
                        UINT a = 0;
                        for (UINT j = 0; j < f; j++) for (UINT i = 0; i < f; i++) a += (((x * f + i) % 7) < 2 && ((y * f + j) % 5) < 2) ? 0x80 : 0;
                        ((DWORD*)((BYTE*)lr.pBits + y * lr.Pitch))[x] = ((a / (f * f)) << 24) | 0x00204818;
                    }
                    s->UnlockRect();
                }
                s->Release();
            }
            for (UINT k = 0; k < cut->GetLevelCount(); k++) {
                D3DSURFACE_DESC8 d; cut->GetLevelDesc(k, &d);
                if (FAILED(cut->LockRect(k, &lr, 0, D3DLOCK_READONLY))) continue;
                unsigned pass = 0, n = d.Width * d.Height; double g = 0;
                for (UINT y = 0; y < d.Height; y++) for (UINT x = 0; x < d.Width; x++) {
                    DWORD p = ((DWORD*)((BYTE*)lr.pBits + y * lr.Pitch))[x];
                    if ((p >> 24) >= 0x40) { pass++; g += (p >> 8) & 255; }
                }
                cut->UnlockRect(k);
                printf("cut-out level %u %ux%u: passing %.1f%%, green %.0f\n", k, d.Width, d.Height, 100.0 * pass / n, pass ? g / pass : 0);
            }
            cut->Release();
        }
    }
    if (getenv("FFTEST_CUTOUT") && getenv("FFTEST_CUTOUT")[0] == '3') {  // DXT3 cut-out written through surfaces: count black blocks per level
        IDirect3DTexture8* cut = 0;
        dev->CreateTexture(256, 256, 6, 0, D3DFMT_DXT3, D3DPOOL_MANAGED, &cut);
        IDirect3DSurface8* s0 = 0;
        if (cut && SUCCEEDED(cut->GetSurfaceLevel(0, &s0)) && SUCCEEDED(s0->LockRect(&lr, 0, 0))) {
            for (int by = 0; by < 64; by++) for (int bx = 0; bx < 64; bx++) {
                BYTE* b = (BYTE*)lr.pBits + by * lr.Pitch + bx * 16;
                bool leaf = (bx % 4 == 0) && (by % 3 == 0);
                memset(b, leaf ? 0x88 : 0x00, 8);  // FFXI opaque alpha nibble 8, or clear
                *(WORD*)(b + 8) = leaf ? 0x2C84 : 0xC618; *(WORD*)(b + 10) = leaf ? 0x2C84 : 0xC618;  // green leaf / sand behind the cut
                *(DWORD*)(b + 12) = 0;
            }
            s0->UnlockRect();
            for (UINT k = 0; k < cut->GetLevelCount(); k++) {
                D3DSURFACE_DESC8 d; cut->GetLevelDesc(k, &d);
                if (FAILED(cut->LockRect(k, &lr, 0, D3DLOCK_READONLY))) continue;
                UINT bw = (d.Width + 3) / 4, bh = (d.Height + 3) / 4, black = 0, opaque = 0;
                for (UINT by = 0; by < bh; by++) for (UINT bx = 0; bx < bw; bx++) {
                    BYTE* b = (BYTE*)lr.pBits + by * lr.Pitch + bx * 16;
                    if (*(WORD*)(b + 8) == 0 && *(WORD*)(b + 10) == 0) black++;
                    for (int i = 0; i < 8; i++) opaque += ((b[i] & 15) >= 4) + ((b[i] >> 4) >= 4);
                }
                cut->UnlockRect(k);
                printf("cut-out DXT3 level %u %ux%u: %u of %u blocks black, texels passing %.1f%%\n", k, d.Width, d.Height, black, bw * bh, 100.0 * opaque / (bw * bh * 16));
            }
        }
        if (s0) s0->Release();
        if (cut) cut->Release();
    }
    // 96x96-quad grid on the y=0 plane, normals bent a little so lighting varies across it.
    const int G = getenv("FFTEST_COARSE") ? 1 : 96;
    std::vector<Vtx> verts;
    std::vector<WORD> idx;
    for (int j = 0; j <= G; j++) for (int i = 0; i <= G; i++) {
        float u = (float)i / G, v = (float)j / G, x = u * 20 - 10, z = v * 20 - 10;
        float nx = 0.3f * sinf(x * 0.4f), nz = 0.3f * cosf(z * 0.3f), l = sqrtf(nx * nx + 1 + nz * nz);
        DWORD c = D3DCOLOR_ARGB(160 + (i % 64), 200, 160 + (j % 80), 180);
        float rep = getenv("FFTEST_CHECKER") || getenv("FFTEST_CUTTEX") ? 8.0f : 2.0f;
        verts.push_back({ x, 0, z, nx / l, 1 / l, nz / l, c, u * rep, v * rep });
    }
    for (int j = 0; j < G; j++) for (int i = 0; i < G; i++) {
        WORD a = (WORD)(j * (G + 1) + i), b = a + 1, c = a + G + 1, d = c + 1;
        WORD t[6] = { a, c, b, b, c, d };
        idx.insert(idx.end(), t, t + 6);
    }
    // FFTEST_BOXES: boxes standing on the grid (contact edges and inner corners for the AO test)
    if (getenv("FFTEST_BOXES")) {
        const float boxes[][6] = { { -3, 0, 0, 1, 1, 1 }, { 2.5f, 0, 2, 0.75f, 0.75f, 0.75f }, { 0.5f, 0, -3, 0.6f, 2.5f, 0.6f }, { -1.2f, 0, 0, 0.5f, 0.5f, 3 } };
        for (const float* b : boxes) {
            for (int f = 0; f < 6; f++) {
                int ax = f / 2; float sg = (f & 1) ? 1.0f : -1.0f;
                float n[3] = { 0, 0, 0 }; n[ax] = sg;
                int ua = (ax + 1) % 3, va = (ax + 2) % 3;
                WORD base = (WORD)verts.size();
                for (int k = 0; k < 4; k++) {
                    float p[3]; p[ax] = sg;
                    p[ua] = (k & 1) ? 1.0f : -1.0f; p[va] = (k & 2) ? 1.0f : -1.0f;
                    float x = b[0] + p[0] * b[3], y = b[1] + b[4] + p[1] * b[4], z = b[2] + p[2] * b[5];
                    verts.push_back({ x, y, z, n[0], n[1], n[2], 0xFFD0C8B8, (k & 1) * 0.5f, (k >> 1) * 0.5f });
                }
                WORD t[6] = { base, (WORD)(base + 1), (WORD)(base + 2), (WORD)(base + 2), (WORD)(base + 1), (WORD)(base + 3) };
                idx.insert(idx.end(), t, t + 6);
            }
        }
    }
    // D3D8 vertex declaration for Vtx: stream 0, v0 position, v3 normal, v5 colour, v7 uv
    DWORD decl[] = { 0x20000000, 0x40020000, 0x40020003, 0x40040005, 0x40010007, 0xFFFFFFFF };
    DWORD declShader = 0;
    if (scene == 3) printf("CreateVertexShader (FF decl) %08lx\n", dev->CreateVertexShader(decl, 0, &declShader, 0));

    D3DMATRIX world, view, proj;
    ident(world); ident(view); ident(proj);
    if ((scene == 2 || scene == 5 || scene == 6)) { world._11 = world._22 = world._33 = 1.2f; }  // scaled character, normals not renormalised
    world._42 = getenv("FFTEST_WY") ? (float)atof(getenv("FFTEST_WY")) : -2;
    // camera at (0, 6, -14) looking at the origin
    float ex = 0, ey = 6, ez = -14, fx = 0 - ex, fy = 0 - ey, fz = 0 - ez, fl = sqrtf(fx * fx + fy * fy + fz * fz);
    fx /= fl; fy /= fl; fz /= fl;
    float rx = fz, ry = 0, rz = -fx, rl = sqrtf(rx * rx + rz * rz); rx /= rl; rz /= rl;
    float ux = fy * rz - fz * ry, uy = fz * rx - fx * rz, uz = fx * ry - fy * rx;
    view._11 = rx; view._21 = ry; view._31 = rz; view._12 = ux; view._22 = uy; view._32 = uz; view._13 = fx; view._23 = fy; view._33 = fz;
    view._41 = -(rx * ex + ry * ey + rz * ez); view._42 = -(ux * ex + uy * ey + uz * ez); view._43 = -(fx * ex + fy * ey + fz * ez);
    if ((scene >= 5 && scene <= 8) || getenv("FFTEST_VSCALE"))  // FFXI-style camera with a scale in it (lighting must happen in camera space)
        for (int r = 0; r < 4; r++) for (int c2 = 0; c2 < 3; c2++) view.m[r][c2] *= 1.7f;
    float zn = 0.5f, zf = 100, yscale = 1.0f / tanf(0.5f), xscale = yscale * H / W;
    proj._11 = xscale; proj._22 = yscale; proj._33 = zf / (zf - zn); proj._34 = 1; proj._43 = -zn * zf / (zf - zn); proj._44 = 0;
    if (scene == 7) {  // FFXI's own setup: right-handed camera (looks down -z) and projection _33 = _34 = -1, _43 = -0.1
        for (int r = 0; r < 4; r++) view.m[r][2] = -view.m[r][2];
        proj._33 = -1; proj._34 = -1; proj._43 = -0.1f; proj._44 = 0;
    }

    // FFTEST_VS: the grid / boxes are drawn with an FFXI-style vs_1_1 shader (world-space positions and normals,
    // oPos = v0 * c0..c3, colour and uv passed through, the normal read into oT1 like FFXI's bump term reads v3);
    // the fixed-function WORLD is identity and VIEW / PROJECTION are still set, as FFXI does.
    // FFTEST_YDOWN: the same picture built in a y-down world like FFXI's (geometry, lights turned 180 degrees about x,
    // VIEW' = R * VIEW), for the shim's YUp test. Both bake WORLD into the vertices (scene 7 has no world scale).
    const bool vsDraw = getenv("FFTEST_VS") != 0, ydown = getenv("FFTEST_YDOWN") != 0;
    DWORD vsHandle = 0;
    if (vsDraw || ydown) {
        for (auto& v : verts) { v.x += world._41; v.y += world._42; v.z += world._43; }
        ident(world);
    }
    if (getenv("FFTEST_TILT"))  // every normal tilted 45 degrees off up (toward -x): shading normals that disagree with the geometry
        for (auto& v : verts) { v.nx = -0.7071f; v.ny = 0.7071f; v.nz = 0; }
    if (ydown) {
        for (auto& v : verts) { v.y = -v.y; v.z = -v.z; v.ny = -v.ny; v.nz = -v.nz; }
        for (int c2 = 0; c2 < 4; c2++) { view.m[1][c2] = -view.m[1][c2]; view.m[2][c2] = -view.m[2][c2]; }
    }
    if (vsDraw) {
        const DWORD fn[] = { 0xFFFE0101,
            0x00000014, 0xC00F0000, 0x90E40000, 0xA0E40000,   // m4x4 oPos, v0, c0
            0x00000001, 0xD00F0000, 0x90E40005,               // mov oD0, v5
            0x00000001, 0xE00F0000, 0x90E40007,               // mov oT0, v7
            0x00000001, 0xE0070001, 0x90E40003,               // mov oT1.xyz, v3
            0x0000FFFF };
        printf("CreateVertexShader (FFXI-style vs_1_1) %08lx\n", dev->CreateVertexShader(decl, fn, &vsHandle, 0));
    }
    // FFTEST_PARTS: FFXI's zone layout, as the frame captures show it: each mesh is its own draw with MODEL-space
    // vertices and normals (48-byte vertex: position, normal, D3DCOLOR, uv, a second position/tangent), and its
    // placement (here a turn about y and a move) is either the fixed-function WORLD (FF draws) or folded into
    // c0..c3 = transpose(Model * View * Projection) with WORLD identity (FFTEST_VS, FFXI's shader draws).
    // With FFTEST_YDOWN the placement gets R on the right and VIEW gets R on the left (FFXI's y-down world).
    struct V48 { float x, y, z, nx, ny, nz; DWORD c; float u, v; float tx, ty, tz; };
    struct Part { std::vector<V48> v; std::vector<WORD> i; D3DMATRIX inst; };
    std::vector<Part> parts;
    const bool partsMode = getenv("FFTEST_PARTS") != 0;
    const DWORD decl48[] = { 0x20000000, 0x40020000, 0x40020003, 0x40040005, 0x40010007, 0x4002000F, 0xFFFFFFFF };
    if (partsMode) {
        const bool tilt = getenv("FFTEST_TILT") != 0;
        auto rotY = [&](float a, float tx, float ty, float tz) { D3DMATRIX m; ident(m); m._11 = cosf(a); m._13 = -sinf(a); m._31 = sinf(a); m._33 = cosf(a); m._41 = tx; m._42 = ty; m._43 = tz; return m; };
        Part g; g.inst = rotY(3.14159265f, 0, -2, 0);  // the grid, turned 180 degrees (so model and world normals differ)
        for (int j = 0; j <= G; j++) for (int i = 0; i <= G; i++) {
            float u = (float)i / G, v = (float)j / G;
            g.v.push_back({ u * 20 - 10, 0, v * 20 - 10, tilt ? -0.7071f : 0, tilt ? 0.7071f : 1, 0, D3DCOLOR_ARGB(255, 200, 190, 170), u * 2, v * 2, 1, 0, 0 });
        }
        for (int j = 0; j < G; j++) for (int i = 0; i < G; i++) {
            WORD a = (WORD)(j * (G + 1) + i), b = a + 1, c = a + G + 1, d2 = c + 1; WORD t[6] = { a, c, b, b, c, d2 }; g.i.insert(g.i.end(), t, t + 6);
        }
        parts.push_back(g);
        const float boxes[][7] = { { -3, 0, 0, 1, 1, 1, 0.5f }, { 2.5f, 0, 2, 0.75f, 0.75f, 0.75f, -0.9f }, { 0.5f, 0, -3, 0.6f, 2.5f, 0.6f, 0.3f }, { -1.2f, 0, 0, 0.5f, 0.5f, 3, 1.2f } };
        for (const float* b : boxes) {
            Part p; p.inst = rotY(b[6], b[0], -2 + b[1], b[2]);
            for (int f = 0; f < 6; f++) {
                int ax = f / 2; float sg = (f & 1) ? 1.0f : -1.0f;
                float n[3] = { 0, 0, 0 }; n[ax] = sg;
                if (tilt) { n[0] -= 0.6f; n[1] += 0.6f; }  // every face's shading normal leans toward -x / +y (model space)
                float nl = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]); n[0] /= nl; n[1] /= nl; n[2] /= nl;
                int ua = (ax + 1) % 3, va = (ax + 2) % 3;
                WORD base = (WORD)p.v.size();
                for (int k = 0; k < 4; k++) {
                    float q[3]; q[ax] = sg; q[ua] = (k & 1) ? 1.0f : -1.0f; q[va] = (k & 2) ? 1.0f : -1.0f;
                    p.v.push_back({ q[0] * b[3], b[4] + q[1] * b[4], q[2] * b[5], n[0], n[1], n[2], 0xFFD0C8B8, (k & 1) * 0.5f, (k >> 1) * 0.5f, 1, 0, 0 });
                }
                WORD t[6] = { base, (WORD)(base + 1), (WORD)(base + 2), (WORD)(base + 2), (WORD)(base + 1), (WORD)(base + 3) };
                p.i.insert(p.i.end(), t, t + 6);
            }
            parts.push_back(p);
        }
        if (ydown) {  // VIEW was already flipped above (R on the left); parts keep model space, so their placement gets R
            const D3DMATRIX R = { 1,0,0,0, 0,-1,0,0, 0,0,-1,0, 0,0,0,1 };
            for (auto& p : parts) { D3DMATRIX r; for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { float sum = 0; for (int k = 0; k < 4; k++) sum += p.inst.m[i][k] * R.m[k][j]; r.m[i][j] = sum; } p.inst = r; }
        }
        if (vsDraw) {
            if (vsHandle) dev->DeleteVertexShader(vsHandle), vsHandle = 0;
            const DWORD fn[] = { 0xFFFE0101,
                0x00000014, 0xC00F0000, 0x90E40000, 0xA0E40000,   // m4x4 oPos, v0, c0
                0x00000001, 0xD00F0000, 0x90E40005,               // mov oD0, v5
                0x00000001, 0xE00F0000, 0x90E40007,               // mov oT0, v7
                0x00000008, 0xE0070001, 0x90E40003, 0xA0E40004,   // dp3 oT1.xyz, v3, c4  (FFXI: normal . light)
                0x00000001, 0xE0070002, 0x90E4000F,               // mov oT2.xyz, v15     (FFXI reads its tangent)
                0x0000FFFF };
            printf("CreateVertexShader (FFXI layout, 48-byte vertex) %08lx\n", dev->CreateVertexShader(decl48, fn, &vsHandle, 0));
        }
        printf("parts: %d draws\n", (int)parts.size());
    }
    D3DMATERIAL8 mat = {};
    mat.Diffuse = { 0.8f, 0.7f, 0.6f, 0.9f }; mat.Ambient = { 0.5f, 0.5f, 0.6f, 1 }; mat.Emissive = { 0.02f, 0.01f, 0, 0 };
    D3DLIGHT8 sun = {}, lamp = {}, lamp2 = {};
    sun.Type = D3DLIGHT_DIRECTIONAL; sun.Diffuse = { 0.7f, 0.65f, 0.5f, 1 }; sun.Ambient = { 0.05f, 0.05f, 0.05f, 0 };
    sun.Direction = { 0.4f, -0.8f, 0.45f };
    lamp.Type = D3DLIGHT_POINT; lamp.Diffuse = { 1.0f, 0.6f, 0.2f, 1 }; lamp.Position = { -3, 1.5f, 1 }; lamp.Range = getenv("FFTEST_RANGE") ? (float)atof(getenv("FFTEST_RANGE")) : 9;
    lamp.Attenuation0 = 0.2f; lamp.Attenuation1 = 0.05f; lamp.Attenuation2 = 0.08f;
    if (getenv("FFTEST_ATT")) sscanf_s(getenv("FFTEST_ATT"), "%f,%f,%f", &lamp.Attenuation0, &lamp.Attenuation1, &lamp.Attenuation2);
    lamp2 = lamp; lamp2.Diffuse = { 0.2f, 0.5f, 1.0f, 1 }; lamp2.Position = { 4, 1, 3 }; lamp2.Range = 6;

    if (ydown) {
        sun.Direction.y = -sun.Direction.y; sun.Direction.z = -sun.Direction.z;
        lamp.Position.y = -lamp.Position.y; lamp.Position.z = -lamp.Position.z; lamp2.Position.y = -lamp2.Position.y; lamp2.Position.z = -lamp2.Position.z;
    }
    Sleep(1500);  // the add-on's settings thread reads the ini
    std::vector<DWORD> px(W * H);  // the last frame's back buffer, written to the .raw at the end
    int nframes = getenv("FFTEST_FRAMES") ? atoi(getenv("FFTEST_FRAMES")) : 3;  // more frames for the perf probe
    // FFTEST_OFFSCREEN: draw the scene like FFXI does, into a render-target texture with its own depth
    // surface, then onto the back buffer as one quad.
    bool offscreen = getenv("FFTEST_OFFSCREEN") != 0;
    IDirect3DTexture8* sceneTex = 0; IDirect3DSurface8* sceneRT = 0, * sceneDS = 0, * backRT = 0, * backDS = 0;
    if (offscreen) {
        const int RS = getenv("FFTEST_RT") ? atoi(getenv("FFTEST_RT")) : 0;  // FFTEST_RT=2048: square scene target bigger than the window, like FFXI
        dev->CreateTexture(RS ? RS : W, RS ? RS : H, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &sceneTex);
        if (sceneTex) sceneTex->GetSurfaceLevel(0, &sceneRT);
        dev->CreateDepthStencilSurface(RS ? RS : W, RS ? RS : H, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, &sceneDS);
        dev->GetRenderTarget(&backRT); dev->GetDepthStencilSurface(&backDS);
        printf("offscreen scene: %s\n", sceneRT && sceneDS ? "ok" : "FAILED");
    }
    // FFTEST_GLOW (with FFTEST_OFFSCREEN): an FFXI-style glow pass that runs 6 frames, then is absent 6 frames:
    // scene texture drawn into a 256x256 target, which is laid over the back buffer with alpha blending.
    IDirect3DTexture8* glowTex = 0; IDirect3DSurface8* glowRT = 0;
    if (offscreen && getenv("FFTEST_GLOW")) {
        dev->CreateTexture(256, 256, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &glowTex);
        if (glowTex) glowTex->GetSurfaceLevel(0, &glowRT);
        printf("glow pass: %s\n", glowRT ? "ok" : "FAILED");
    }
    // FFTEST_GLOW2: like FFXI, a second effect reads another large render target (here plain white) into its own
    // small target every frame; the glow filter must not mix it into the glow.
    IDirect3DTexture8* otherTex = 0, * otherSmallTex = 0; IDirect3DSurface8* otherRT = 0, * otherSmall = 0;
    if (glowRT && getenv("FFTEST_GLOW2")) {
        dev->CreateTexture(W, H, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &otherTex);
        dev->CreateTexture(256, 256, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &otherSmallTex);
        if (otherTex) otherTex->GetSurfaceLevel(0, &otherRT);
        if (otherSmallTex) otherSmallTex->GetSurfaceLevel(0, &otherSmall);
        printf("second effect: %s\n", otherRT && otherSmall ? "ok" : "FAILED");
    }
    // FFTEST_READBACK=n: n FFXI-style visibility tests per frame (clear a 16x16 lockable render target to a
    // colour coding frame and test, CopyRects it, lock the copy, read the pixel). Reports how many reads
    // returned this frame's value, the value from 2 frames earlier (asynchronous readback) or neither.
    int rbTests = getenv("FFTEST_READBACK") ? atoi(getenv("FFTEST_READBACK")) : 0;
    IDirect3DSurface8* rbA = 0, * rbB = 0, * rbBack = 0, * rbDepth = 0;
    int rbNow = 0, rbOld = 0, rbBad = 0, rbVolStale = 0;
    LARGE_INTEGER rbF, rbT0, rbT1; QueryPerformanceFrequency(&rbF);
    if (rbTests) {
        dev->CreateRenderTarget(16, 16, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE, TRUE, &rbA);
        dev->CreateRenderTarget(16, 16, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE, TRUE, &rbB);
        dev->GetRenderTarget(&rbBack); dev->GetDepthStencilSurface(&rbDepth);
        printf("readback targets: %s\n", rbA && rbB ? "ok" : "FAILED");
    }
    QueryPerformanceCounter(&rbT0);
    // FFTEST_TSCALE: animation time per frame (0.5 = the frames in between of a run at 1: frame generation truth)
    const float tscale = getenv("FFTEST_TSCALE") ? (float)atof(getenv("FFTEST_TSCALE")) : 1.0f;
    // FFTEST_MOVER=<radians per unit time>: a textured box sliding left and right in front of the scene (optical flow test)
    std::vector<Vtx> mv; std::vector<WORD> mi;
    for (int f = 0; f < 6; f++) {
        int ax = f / 2; float sg = (f & 1) ? 1.0f : -1.0f;
        float n[3] = { 0, 0, 0 }; n[ax] = sg;
        int ua = (ax + 1) % 3, va = (ax + 2) % 3;
        WORD base = (WORD)mv.size();
        for (int k = 0; k < 4; k++) {
            float p[3]; p[ax] = sg; p[ua] = (k & 1) ? 1.0f : -1.0f; p[va] = (k & 2) ? 1.0f : -1.0f;
            mv.push_back({ p[0] * 0.8f, 0.8f + p[1] * 0.8f, p[2] * 0.8f, n[0], n[1], n[2], 0xFFE06040, (k & 1) * 1.0f, (k >> 1) * 1.0f });
        }
        WORD t[6] = { base, (WORD)(base + 1), (WORD)(base + 2), (WORD)(base + 2), (WORD)(base + 1), (WORD)(base + 3) };
        mi.insert(mi.end(), t, t + 6);
    }
    // FFTEST_CHAR=<file from bakechar.py>: an FFXI character animation (skinned on the CPU, 60 samples per second),
    // drawn with user-pointer draws rewritten every frame like FFXI's characters; sample = 2 x animation time, so
    // time scale 1 is a 30 fps game. FFTEST_CHARRUN=<units per time>: it also runs across the screen (left to right).
    struct CharPrim { UINT nv, ni; IDirect3DTexture8* tex; std::vector<WORD> idx; };
    std::vector<CharPrim> cprims; std::vector<float> cframes; UINT cnf = 0, cfloats = 0;
    if (getenv("FFTEST_CHAR")) {
        FILE* cf = fopen(getenv("FFTEST_CHAR"), "rb");
        char mg[4]; UINT np = 0;
        if (cf && fread(mg, 1, 4, cf) == 4 && !memcmp(mg, "FGCH", 4) && fread(&cnf, 4, 1, cf) && fread(&np, 4, 1, cf)) {
            for (UINT i = 0; i < np; i++) {
                UINT h4[4]; fread(h4, 4, 4, cf);
                CharPrim p; p.nv = h4[0]; p.ni = h4[1]; p.tex = 0;
                std::vector<DWORD> tx(h4[2] * h4[3]); fread(tx.data(), 4, tx.size(), cf);
                if (SUCCEEDED(dev->CreateTexture(h4[2], h4[3], 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &p.tex))) {
                    D3DLOCKED_RECT cl;
                    if (SUCCEEDED(p.tex->LockRect(0, &cl, 0, 0))) { for (UINT y = 0; y < h4[3]; y++) memcpy((BYTE*)cl.pBits + y * cl.Pitch, &tx[y * h4[2]], h4[2] * 4); p.tex->UnlockRect(0); }
                }
                p.idx.resize(p.ni); fread(p.idx.data(), 2, p.ni, cf);
                cfloats += p.nv * 8;
                cprims.push_back(p);
            }
            cframes.resize((size_t)cfloats * cnf);
            fread(cframes.data(), 4, cframes.size(), cf);
        }
        if (cf) fclose(cf);
        printf("character: %u parts, %u samples\n", (UINT)cprims.size(), cnf);
    }
    for (int frame = 0; frame < nframes; frame++) {
        const float tf = frame * tscale;  // animation time (orbit, mover, character)
        if (getenv("FFTEST_WORKMS")) {  // FFTEST_WORKMS=<ms>[,<ms after FFTEST_WORKSWITCH frames>]: a game busy on the CPU
            float a = 0, b = -1; sscanf_s(getenv("FFTEST_WORKMS"), "%f,%f", &a, &b);
            int sw = getenv("FFTEST_WORKSWITCH") ? atoi(getenv("FFTEST_WORKSWITCH")) : 1 << 30;
            float ms = frame >= sw && b >= 0 ? b : a;
            LARGE_INTEGER f0, c0, c1; QueryPerformanceFrequency(&f0); QueryPerformanceCounter(&c0);
            do QueryPerformanceCounter(&c1); while ((c1.QuadPart - c0.QuadPart) * 1000.0 / f0.QuadPart < ms);
        }
        for (int j = 0; j < rbTests && rbA && rbB; j++) {
            // FFTEST_READBACK_SHUFFLE: the tests run in a different order every frame (as FFXI's do when things move)
            int i = getenv("FFTEST_READBACK_SHUFFLE") ? (j * 7 + frame * 3) % rbTests : j;
            dev->SetRenderTarget(rbA, 0);
            // FFTEST_READBACK_STABLE: results stay the same frame to frame (still objects), except every 5th test,
            // which changes every frame (a flickering light)
            bool stable = getenv("FFTEST_READBACK_STABLE") != 0;
            auto colourFor = [&](int fr, int id) -> DWORD { return (!stable || id % 5 == 0) ? (DWORD)(((fr & 0xFFF) << 8) | (id & 0xFF)) : (DWORD)(0x55000 | (id & 0xFF)); };
            DWORD colour = 0xFF000000 | colourFor(frame, i);
            dev->Clear(0, 0, D3DCLEAR_TARGET, colour, 1.0f, 0);
            {   // the test's shape: off the 16x16 target (draws nothing), its first vertex identifies the test
                float mv = getenv("FFTEST_READBACK_MOVE") ? frame * (float)atof(getenv("FFTEST_READBACK_MOVE")) : 0.0f;  // FFTEST_READBACK_MOVE: tests drift like a turning camera
                // FFTEST_READBACK_SPACING=<px>: FFXI-like grid of tests that close together, the whole quad moving
                float sp = getenv("FFTEST_READBACK_SPACING") ? (float)atof(getenv("FFTEST_READBACK_SPACING")) : 0.0f;
                float x0 = sp > 0 ? 100.0f + i * sp + mv : 100.0f + i * 40, mv0 = sp > 0 ? 0.0f : mv;
                struct Q { float x, y, z, w; DWORD c; } q[4] = { { x0 + mv0, 100, 0.5f, 1, 0 }, { x0 + 10, 100, 0.5f, 1, 0 },
                    { x0, 110, 0.5f, 1, 0 }, { x0 + 10, 110, 0.5f, 1, 0 } };
                dev->SetVertexShader(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
                dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(Q));
            }
            dev->CopyRects(rbA, 0, 0, rbB, 0);
            D3DLOCKED_RECT r;
            if (SUCCEEDED(rbB->LockRect(&r, 0, D3DLOCK_READONLY))) {
                DWORD v = *(DWORD*)r.pBits & 0xFFFFFF;
                rbB->UnlockRect();
                if (v == (colour & 0xFFFFFF)) rbNow++;
                else if (v == colourFor(frame - 2, i)) { rbOld++; if (i % 5 == 0 && frame > 60) rbVolStale++; }
                else if (frame >= 2) rbBad++;
            }
            dev->SetRenderTarget(rbBack, rbDepth);
        }
        if (offscreen) dev->SetRenderTarget(sceneRT, sceneDS);
        dev->Clear(0, 0, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, getenv("FFTEST_ANIM") ? D3DCOLOR_XRGB(frame & 255, 64, (frame * 7) & 255) : 0xFF203040, 1.0f, 0);  // FFTEST_ANIM: background changes every frame
        dev->BeginScene();
        dev->SetTransform(D3DTS_WORLD, &world);
        {  // FFTEST_ORBIT=<radians per frame>: the camera circles the scene (TAA reprojection test)
            D3DMATRIX v = view;
            if (getenv("FFTEST_ORBIT")) {
                float a = (float)atof(getenv("FFTEST_ORBIT")) * tf, ca = cosf(a), sa = sinf(a);
                D3DMATRIX r; ident(r); r._11 = ca; r._13 = -sa; r._31 = sa; r._33 = ca;
                for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) {
                    float sum = 0; for (int k = 0; k < 4; k++) sum += r.m[i][k] * view.m[k][j];
                    v.m[i][j] = sum;
                }
            }
            dev->SetTransform(D3DTS_VIEW, &v);
        } dev->SetTransform(D3DTS_PROJECTION, &proj);
        dev->SetMaterial(&mat);
        dev->SetLight(0, &sun); dev->LightEnable(0, getenv("FFTEST_NOSUN") ? FALSE : TRUE);
        if (scene != 1) { dev->SetLight(1, &lamp); dev->LightEnable(1, getenv("FFTEST_NOLAMP") || (getenv("FFTEST_LAMPOFF_LAST") && frame == nframes - 1) ? FALSE : TRUE); }  // FFTEST_LAMPOFF_LAST: the game leaves the lamp out on the last frame (lamp hold test)
        if ((scene == 2 || scene == 5 || scene == 6)) { dev->SetLight(2, &lamp2); dev->LightEnable(2, TRUE); }
        dev->SetRenderState(D3DRS_LIGHTING, getenv("FFTEST_UNLIT") ? FALSE : TRUE);  // FFTEST_UNLIT: baked-colour ground like FFXI's
        dev->SetRenderState(D3DRS_AMBIENT, 0xFF303830);
        dev->SetRenderState(D3DRS_COLORVERTEX, TRUE);
        dev->SetRenderState(D3DRS_DIFFUSEMATERIALSOURCE, D3DMCS_COLOR1);
        dev->SetRenderState(D3DRS_AMBIENTMATERIALSOURCE, (scene == 2 || scene == 5 || scene == 6) ? D3DMCS_COLOR1 : D3DMCS_MATERIAL);
        dev->SetRenderState(D3DRS_NORMALIZENORMALS, (scene == 2 || scene == 5) ? FALSE : TRUE);
        dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        dev->SetRenderState(D3DRS_ZENABLE, TRUE);
        dev->SetRenderState(D3DRS_FOGENABLE, TRUE);
        dev->SetRenderState(D3DRS_FOGCOLOR, 0xFF607080);
        float fs = 8, fe = 26;
        dev->SetRenderState(D3DRS_FOGSTART, *(DWORD*)&fs); dev->SetRenderState(D3DRS_FOGEND, *(DWORD*)&fe);
        if ((scene == 2 || scene == 5 || scene == 6)) {  // vertex range fog, as FFXI's characters
            dev->SetRenderState(D3DRS_FOGTABLEMODE, D3DFOG_NONE); dev->SetRenderState(D3DRS_FOGVERTEXMODE, D3DFOG_LINEAR);
            dev->SetRenderState(D3DRS_RANGEFOGENABLE, TRUE);
        } else {
            dev->SetRenderState(D3DRS_FOGTABLEMODE, D3DFOG_LINEAR); dev->SetRenderState(D3DRS_FOGVERTEXMODE, D3DFOG_NONE);
        }
        dev->SetRenderState(D3DRS_TEXTUREFACTOR, 0x80B0A090);
        dev->SetTexture(0, tex);
        if ((scene == 2 || scene == 5 || scene == 6)) {  // st0 c4(2,0) a4(2,3)
            dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE); dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
            dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
            dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE); dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
            dev->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_TFACTOR);
            dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
        } else {  // world: st0 c5(2,1) a5(2,3) | st1 c5(1,3) a6(1,3)
            dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE2X); dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
            dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_CURRENT);
            dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE2X); dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
            dev->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_TFACTOR);
            dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_MODULATE2X); dev->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_CURRENT);
            dev->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_TFACTOR);
            dev->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_MODULATE4X); dev->SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_CURRENT);
            dev->SetTextureStageState(1, D3DTSS_ALPHAARG2, D3DTA_TFACTOR);
            dev->SetTextureStageState(2, D3DTSS_COLOROP, D3DTOP_DISABLE);
        }
        if (scene == 4) dev->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, D3DTSS_TCI_CAMERASPACENORMAL);  // not covered: stays fixed-function
        if (getenv("FFTEST_TEXXF")) {  // stage 0 texture matrix (2-D: scale 3 x 2, translation in row 3 = 0.25, 0.1), as FFXI's ground tiling
            D3DMATRIX tm; ident(tm); tm._11 = 3; tm._22 = 2; tm._31 = 0.25f; tm._32 = 0.1f;
            if (getenv("FFTEST_TEXXF")[0] == '4') { tm._31 = tm._32 = 0; tm._41 = 0.25f; tm._42 = 0.1f; }  // FFTEST_TEXXF=4: translation in row 4
            dev->SetTransform(D3DTS_TEXTURE0, &tm);
            dev->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT2);
        }
        if (scene == 9) {  // control for scene 8: the same final state set directly (FFTEST_VAR bits pick a subset)
            int var = getenv("FFTEST_VAR") ? atoi(getenv("FFTEST_VAR")) : 7;
            if (var & 1) dev->SetRenderState(D3DRS_AMBIENT, 0xFF101010);
            if (var & 2) dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
            if (var & 4) dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
        }
        if (scene == 8) {  // state set behind the hooks' back: record a block, set other values, apply the block
            DWORD tok = 0;
            dev->BeginStateBlock();
            dev->SetRenderState(D3DRS_AMBIENT, 0xFF101010);
            dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
            dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
            dev->EndStateBlock(&tok);
            dev->SetRenderState(D3DRS_AMBIENT, 0xFFC0C0C0);
            dev->SetRenderState(D3DRS_FOGENABLE, TRUE);
            dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE4X);
            dev->ApplyStateBlock(tok);
            dev->DeleteStateBlock(tok);
        }
        dev->SetVertexShader(vsHandle && !partsMode ? vsHandle : scene == 3 ? declShader : kFVF);
        if (vsHandle && !partsMode) {  // c0..c3 = transpose(WORLD * VIEW * PROJECTION); WORLD is identity here
            D3DMATRIX v, a, t; dev->GetTransform(D3DTS_VIEW, &v);
            for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { float sum = 0; for (int k = 0; k < 4; k++) sum += v.m[i][k] * proj.m[k][j]; a.m[i][j] = sum; }
            for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) t.m[i][j] = a.m[j][i];
            dev->SetVertexShaderConstant(0, &t, 4);
        }
        if (getenv("FFTEST_BOXES")) dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        if (getenv("FFTEST_CUTTEX")) {  // the game samples with trilinear mips
            dev->SetTextureStageState(0, (D3DTEXTURESTAGESTATETYPE)D3DTSS_MINFILTER, D3DTEXF_LINEAR); dev->SetTextureStageState(0, (D3DTEXTURESTAGESTATETYPE)D3DTSS_MAGFILTER, D3DTEXF_LINEAR);
            dev->SetTextureStageState(0, (D3DTEXTURESTAGESTATETYPE)D3DTSS_MIPFILTER, D3DTEXF_LINEAR);
        }
        if (getenv("FFTEST_SBSHARP") && tex) {
            // [Mips] Sharpen through a state block: capture the stage while it is sharpened, unbind the texture
            // (bias back to the game's), apply the block. The add-on must count the restored bias as its own, not
            // as the game's, or the stage ends up moved twice. Run with Sharpen 2: the image must match plain
            // Sharpen 2 (mc_pos2), not 4 levels sharper.
            dev->SetTexture(0, tex);
            DWORD tok = 0;
            dev->CreateStateBlock(D3DSBT_ALL, &tok);
            dev->SetTexture(0, 0);
            dev->ApplyStateBlock(tok);  // the texture comes back from the block; the add-on resyncs at the draw
            dev->DeleteStateBlock(tok);
        }
        if (getenv("FFTEST_CUTTEX") && frame == 0) {
            DWORD b = 0, mf = 0; dev->GetTextureStageState(0, (D3DTEXTURESTAGESTATETYPE)D3DTSS_MIPMAPLODBIAS, &b); dev->GetTextureStageState(0, (D3DTEXTURESTAGESTATETYPE)D3DTSS_MIPFILTER, &mf);
            float f; memcpy(&f, &b, 4); printf("stage 0 at draw: lod bias %g, mip filter %lu\n", f, mf);
        }
        if (partsMode) {
            const DWORD fvf48 = D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_DIFFUSE | D3DFVF_TEX2 | D3DFVF_TEXCOORDSIZE2(0) | D3DFVF_TEXCOORDSIZE3(1);
            D3DMATRIX v; dev->GetTransform(D3DTS_VIEW, &v);
            for (auto& p : parts) {
                if (vsHandle) {
                    D3DMATRIX I; ident(I); dev->SetTransform(D3DTS_WORLD, &I);
                    D3DMATRIX a, b, t;
                    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { float sum = 0; for (int k = 0; k < 4; k++) sum += p.inst.m[i][k] * v.m[k][j]; a.m[i][j] = sum; }
                    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { float sum = 0; for (int k = 0; k < 4; k++) sum += a.m[i][k] * proj.m[k][j]; b.m[i][j] = sum; }
                    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) t.m[i][j] = b.m[j][i];
                    dev->SetVertexShaderConstant(0, &t, 4);
                    float l[4] = { 0.3f, 0.9f, -0.2f, 0 }; dev->SetVertexShaderConstant(4, l, 1);
                    dev->SetVertexShader(vsHandle);
                } else { dev->SetTransform(D3DTS_WORLD, &p.inst); dev->SetVertexShader(fvf48); }
                dev->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, (UINT)p.v.size(), (UINT)p.i.size() / 3, p.i.data(), D3DFMT_INDEX16, p.v.data(), sizeof(V48));
            }
        } else
        dev->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, (UINT)verts.size(), (UINT)idx.size() / 3, idx.data(), D3DFMT_INDEX16,
            verts.data(), sizeof(Vtx));
        if (cnf) {
            UINT si = (UINT)lroundf(tf * 2.0f) % cnf;
            D3DMATRIX cw = world; cw._43 = getenv("FFTEST_CHARZ") ? (float)atof(getenv("FFTEST_CHARZ")) : -8.0f;  // in front of the boxes
            if (getenv("FFTEST_CHARRUN")) cw._41 = -4.0f + tf * (float)atof(getenv("FFTEST_CHARRUN"));
            dev->SetTransform(D3DTS_WORLD, &cw);
            dev->SetVertexShader(kFVF);
            dev->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE); dev->SetRenderState(D3DRS_ALPHAREF, 0x40); dev->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
            dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE); dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE); dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
            dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1); dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
            dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
            const float* fp = &cframes[(size_t)si * cfloats];
            // FFTEST_CHARVS: through an FFXI-style vertex shader (c0..c3 = transpose(WORLD * VIEW * PROJECTION))
            static DWORD charVS = 0;
            if (getenv("FFTEST_CHARVS") && !charVS) {
                const DWORD fn[] = { 0xFFFE0101, 0x00000014, 0xC00F0000, 0x90E40000, 0xA0E40000, 0x00000001, 0xD00F0000, 0x90E40005,
                    0x00000001, 0xE00F0000, 0x90E40007, 0x00000001, 0xE0070001, 0x90E40003, 0x0000FFFF };
                dev->CreateVertexShader(decl, fn, &charVS, 0);
            }
            if (charVS) {
                D3DMATRIX v, a, b, t; dev->GetTransform(D3DTS_VIEW, &v);
                for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { float sum = 0; for (int k = 0; k < 4; k++) sum += cw.m[i][k] * v.m[k][j]; a.m[i][j] = sum; }
                for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { float sum = 0; for (int k = 0; k < 4; k++) sum += a.m[i][k] * proj.m[k][j]; b.m[i][j] = sum; }
                for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) t.m[i][j] = b.m[j][i];
                dev->SetVertexShaderConstant(0, &t, 4);
                dev->SetVertexShader(charVS);
            }
            // FFTEST_CHARVB: like FFXI, the vertices go into a dynamic vertex buffer rewritten every frame (DISCARD),
            // drawn with a static index buffer per part
            static IDirect3DVertexBuffer8* cvb = 0; static std::vector<IDirect3DIndexBuffer8*> cibs;
            if (getenv("FFTEST_CHARVB")) {
                if (!cvb) {
                    dev->CreateVertexBuffer(cfloats / 8 * sizeof(Vtx), D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &cvb);
                    for (const CharPrim& p : cprims) {
                        IDirect3DIndexBuffer8* ib = 0; BYTE* ip = 0;
                        dev->CreateIndexBuffer(p.ni * 2, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_MANAGED, &ib);
                        if (ib && SUCCEEDED(ib->Lock(0, 0, &ip, 0))) { memcpy(ip, p.idx.data(), p.ni * 2); ib->Unlock(); }
                        cibs.push_back(ib);
                    }
                }
                BYTE* vp8 = 0;
                if (cvb && SUCCEEDED(cvb->Lock(0, 0, &vp8, D3DLOCK_DISCARD))) {
                    Vtx* o = (Vtx*)vp8;
                    for (UINT i = 0; i < cfloats / 8; i++, fp += 8) o[i] = { fp[0], fp[1], fp[2], fp[3], fp[4], fp[5], 0xFFFFFFFF, fp[6], fp[7] };
                    cvb->Unlock();
                }
                dev->SetStreamSource(0, cvb, sizeof(Vtx));
                UINT base = 0;
                for (size_t pi = 0; pi < cprims.size(); pi++) {
                    dev->SetTexture(0, cprims[pi].tex);
                    dev->SetIndices(cibs[pi], base);
                    dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, cprims[pi].nv, 0, cprims[pi].ni / 3);
                    base += cprims[pi].nv;
                }
            } else {
                std::vector<Vtx> cv;
                for (const CharPrim& p : cprims) {
                    cv.resize(p.nv);
                    for (UINT i = 0; i < p.nv; i++, fp += 8) cv[i] = { fp[0], fp[1], fp[2], fp[3], fp[4], fp[5], 0xFFFFFFFF, fp[6], fp[7] };
                    dev->SetTexture(0, p.tex);
                    dev->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, p.nv, p.ni / 3, p.idx.data(), D3DFMT_INDEX16, cv.data(), sizeof(Vtx));
                }
            }
            if (charVS) dev->SetVertexShader(kFVF);
            dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
            dev->SetTexture(0, tex);
            dev->SetTransform(D3DTS_WORLD, &world);
        }
        if (getenv("FFTEST_MOVER")) {
            D3DMATRIX mw = world; mw._41 = 2.5f * sinf(tf * (float)atof(getenv("FFTEST_MOVER"))); mw._43 = -2.0f;
            dev->SetTransform(D3DTS_WORLD, &mw);
            dev->SetVertexShader(kFVF);
            dev->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, (UINT)mv.size(), (UINT)mi.size() / 3, mi.data(), D3DFMT_INDEX16, mv.data(), sizeof(Vtx));
            dev->SetTransform(D3DTS_WORLD, &world);
        }
        // FFTEST_VISTEST=<repeats> (with FFTEST_OFFSCREEN, best with FFTEST_BOXES and FFTEST_ORBIT): FFXI's lamp visibility
        // tests. A wall moves across the scene every frame (another character walking). Then for every lamp, <repeats>
        // times per frame in FFXI's order (all lamps, then all again): draw its marker into a marker target with the
        // scene's depth (depth-tested), draw a 16x16 quad sampling the marker target around the lamp's screen spot,
        // copy it to a lockable target, lock it, count lit pixels. Lamps include a tight cluster whose sampled spots
        // overlap (a later marker can land in an earlier lamp's spot). Every answer goes to fftest_vis.txt
        // (frame repeat lamp count) for comparing runs; repeats that differ from the frame's first ask are counted.
        static int visReps = getenv("FFTEST_VISTEST") ? atoi(getenv("FFTEST_VISTEST")) : 0;
        static int visTests = 0, visRepeatDiffs = 0;
        if (visReps > 0 && offscreen && sceneDS) {
            static IDirect3DTexture8 *markTex = 0, *t16Tex = 0; static IDirect3DSurface8 *markRT = 0, *t16 = 0, *l16 = 0; static FILE* visOut = 0;
            if (!markTex) {
                D3DSURFACE_DESC8 sd; sceneRT->GetDesc(&sd);
                dev->CreateTexture(sd.Width, sd.Height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &markTex);
                if (markTex) markTex->GetSurfaceLevel(0, &markRT);
                dev->CreateTexture(16, 16, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &t16Tex);
                if (t16Tex) t16Tex->GetSurfaceLevel(0, &t16);
                dev->CreateRenderTarget(16, 16, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, TRUE, &l16);
                fopen_s(&visOut, "fftest_vis.txt", "w");
                printf("vis test targets: %s\n", markRT && t16 && l16 ? "ok" : "FAILED");
            }
            struct PC { float x, y, z; DWORD c; };
            dev->SetRenderState(D3DRS_LIGHTING, FALSE); dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
            dev->SetTexture(0, 0); dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1); dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
            dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1); dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
            dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
            D3DMATRIX I; ident(I); dev->SetTransform(D3DTS_WORLD, &I);
            dev->SetVertexShader(D3DFVF_XYZ | D3DFVF_DIFFUSE);
            {   // the moving wall (into the scene and its depth)
                float wx = 3.0f * sinf(frame * 0.07f);
                PC w[4] = { { wx - 0.8f, 0, 1.5f, 0xFF806040 }, { wx + 0.8f, 0, 1.5f, 0xFF806040 }, { wx - 0.8f, 1.8f, 1.5f, 0xFF806040 }, { wx + 0.8f, 1.8f, 1.5f, 0xFF806040 } };
                dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, w, sizeof(PC));
            }
            static const float lamps[][3] = { { 4, 1.2f, 0 }, { -4, 1.0f, 1 }, { 0, 1.4f, 4.5f }, { 0.5f, 0.8f, -4.5f }, { 3, 1.6f, 3 }, { -3, 0.7f, -3 },
                { -3.5f, 1.3f, 3 }, { 3.5f, 0.9f, -3 }, { 1.0f, 1.5f, 1.8f }, { 1.12f, 1.55f, 1.8f }, { 1.24f, 1.5f, 1.86f }, { 1.06f, 1.65f, 1.9f } };
            const int nl = sizeof(lamps) / sizeof(lamps[0]);
            D3DMATRIX V; dev->GetTransform(D3DTS_VIEW, &V);
            float rx = V._11, ry = V._21, rz = V._31, ux = V._12, uy = V._22, uz = V._32;  // camera right / up in world space
            dev->SetRenderTarget(markRT, sceneDS);
            dev->Clear(0, 0, D3DCLEAR_TARGET, 0, 1.0f, 0);
            std::vector<int> first(nl, -1);
            for (int rep = 0; rep < visReps; rep++) for (int L = 0; L < nl; L++) {
                const float* p = lamps[L];
                dev->SetRenderTarget(markRT, sceneDS);
                dev->SetRenderState(D3DRS_ZENABLE, TRUE); dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE); dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
                dev->SetTexture(0, 0); dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
                dev->SetVertexShader(D3DFVF_XYZ | D3DFVF_DIFFUSE);
                const float s = 0.12f;
                PC m[4] = { { p[0] - rx * s - ux * s, p[1] - ry * s - uy * s, p[2] - rz * s - uz * s, 0xFFFFFFFF },
                            { p[0] + rx * s - ux * s, p[1] + ry * s - uy * s, p[2] + rz * s - uz * s, 0xFFFFFFFF },
                            { p[0] - rx * s + ux * s, p[1] - ry * s + uy * s, p[2] - rz * s + uz * s, 0xFFFFFFFF },
                            { p[0] + rx * s + ux * s, p[1] + ry * s + uy * s, p[2] + rz * s + uz * s, 0xFFFFFFFF } };
                dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, m, sizeof(PC));
                // the lamp's screen spot
                float e[4] = { p[0], p[1], p[2], 1 }, c[4], cc[4];
                for (int j = 0; j < 4; j++) c[j] = e[0] * V.m[0][j] + e[1] * V.m[1][j] + e[2] * V.m[2][j] + e[3] * V.m[3][j];
                for (int j = 0; j < 4; j++) cc[j] = c[0] * proj.m[0][j] + c[1] * proj.m[1][j] + c[2] * proj.m[2][j] + c[3] * proj.m[3][j];
                float u = 0.5f, v = 0.5f;
                if (cc[3] > 0.01f) { u = cc[0] / cc[3] * 0.5f + 0.5f; v = 0.5f - cc[1] / cc[3] * 0.5f; }
                const float hs = 0.03f;
                dev->SetRenderTarget(t16, 0);
                dev->Clear(0, 0, D3DCLEAR_TARGET, 0, 1.0f, 0);
                dev->SetRenderState(D3DRS_ZENABLE, FALSE);
                dev->SetTexture(0, markTex); dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
                dev->SetTextureStageState(0, (D3DTEXTURESTAGESTATETYPE)D3DTSS_MINFILTER, D3DTEXF_POINT); dev->SetTextureStageState(0, (D3DTEXTURESTAGESTATETYPE)D3DTSS_MAGFILTER, D3DTEXF_POINT);
                struct T { float x, y, z, w, u, v; } q[4] = { { 0, 0, 0, 1, u - hs, v - hs }, { 16, 0, 0, 1, u + hs, v - hs }, { 0, 16, 0, 1, u - hs, v + hs }, { 16, 16, 0, 1, u + hs, v + hs } };
                dev->SetVertexShader(D3DFVF_XYZRHW | D3DFVF_TEX1);
                dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(T));
                dev->CopyRects(t16, 0, 0, l16, 0);
                D3DLOCKED_RECT r;
                int cnt = -1;
                if (SUCCEEDED(l16->LockRect(&r, 0, D3DLOCK_READONLY))) {
                    cnt = 0;
                    for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) if ((((DWORD*)((BYTE*)r.pBits + y * r.Pitch))[x] & 0xFF0000) > 0x800000) cnt++;
                    l16->UnlockRect();
                }
                visTests++;
                if (first[L] < 0) first[L] = cnt; else if (first[L] != cnt) visRepeatDiffs++;
                if (visOut) fprintf(visOut, "%d %d %d %d\n", frame, rep, L, cnt);
            }
            dev->SetRenderTarget(sceneRT, sceneDS);
            dev->SetRenderState(D3DRS_ZENABLE, TRUE); dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
            dev->SetTextureStageState(0, (D3DTEXTURESTAGESTATETYPE)D3DTSS_MINFILTER, D3DTEXF_LINEAR); dev->SetTextureStageState(0, (D3DTEXTURESTAGESTATETYPE)D3DTSS_MAGFILTER, D3DTEXF_LINEAR);
            dev->SetTexture(0, tex);
            if (frame == nframes - 1) {
                printf("vis test: %d tests, %d repeats answered differently from the frame's first ask (overlapping spots)\n", visTests, visRepeatDiffs);
                if (visOut) { fclose(visOut); visOut = 0; }
            }
        }
        if (offscreen) {  // composite onto the back buffer
            dev->SetRenderTarget(backRT, backDS);
            dev->Clear(0, 0, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000, 1.0f, 0);
            struct Q { float x, y, z, w, u, v; } q[4] = { { -0.5f, -0.5f, 0, 1, 0, 0 }, { W - 0.5f, -0.5f, 0, 1, 1, 0 },
                { -0.5f, H - 0.5f, 0, 1, 0, 1 }, { W - 0.5f, H - 0.5f, 0, 1, 1, 1 } };
            dev->SetVertexShader(D3DFVF_XYZRHW | D3DFVF_TEX1);
            dev->SetTexture(0, sceneTex);
            dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1); dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
            dev->SetRenderState(D3DRS_ZENABLE, FALSE); dev->SetRenderState(D3DRS_LIGHTING, FALSE); dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
            dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(Q));
            if (glowRT && (frame / 6) % 2 == 0) {
                dev->SetRenderTarget(glowRT, 0);
                dev->Clear(0, 0, D3DCLEAR_TARGET, 0, 1.0f, 0);
                float gs = frame == 15 || frame == 16 ? 31.5f : 255.5f;  // two frames with a small glow (content-jump test)
                Q g[4] = { { -0.5f, -0.5f, 0, 1, 0, 0 }, { gs, -0.5f, 0, 1, 1, 0 }, { -0.5f, gs, 0, 1, 0, 1 }, { gs, gs, 0, 1, 1, 1 } };
                dev->SetTexture(0, sceneTex);
                dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, g, sizeof(Q));
                dev->SetRenderTarget(backRT, backDS);
                dev->SetTexture(0, glowTex);
                dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1); dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
                dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
                dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA); dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
                dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(Q));
                dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
                // FFXI then lays the same texture down opaque where its alpha passes an alpha test (reference 96)
                dev->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE); dev->SetRenderState(D3DRS_ALPHAREF, 96); dev->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATER);
                dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(Q));
                dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
            }
            if (otherSmall) {
                dev->SetRenderTarget(otherRT, 0);
                dev->Clear(0, 0, D3DCLEAR_TARGET, 0xFFFFFFFF, 1.0f, 0);
                dev->SetRenderTarget(otherSmall, 0);
                Q o[4] = { { -0.5f, -0.5f, 0, 1, 0, 0 }, { 255.5f, -0.5f, 0, 1, 1, 0 }, { -0.5f, 255.5f, 0, 1, 0, 1 }, { 255.5f, 255.5f, 0, 1, 1, 1 } };
                dev->SetTexture(0, otherTex);
                dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, o, sizeof(Q));
                dev->SetRenderTarget(backRT, backDS);
            }
            if (getenv("FFTEST_BLINK") && frame == 25) dev->Clear(0, 0, D3DCLEAR_TARGET, 0xFFF0F0F0, 1.0f, 0);  // one washed-out frame (screen blink trigger test)
            dev->SetTexture(0, tex);
            dev->SetRenderState(D3DRS_ZENABLE, TRUE); dev->SetRenderState(D3DRS_LIGHTING, TRUE);
        }
        if (getenv("FFTEST_SCENEEND")) dev->Clear(0, 0, D3DCLEAR_ZBUFFER, 0, 1.0f, 0);  // FFXI's second depth clear: the scene is done, the UI follows
        if (getenv("FFTEST_HUD")) {  // FFXI-style screen-space UI: a pre-transformed, alpha-blended textured panel (RTX Remix UI test)
            static IDirect3DTexture8* hud = 0;
            if (!hud && SUCCEEDED(dev->CreateTexture(64, 64, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &hud))) {
                D3DLOCKED_RECT hr2;
                if (SUCCEEDED(hud->LockRect(0, &hr2, 0, 0))) {
                    for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++)
                        ((DWORD*)((BYTE*)hr2.pBits + y * hr2.Pitch))[x] = (x < 3 || y < 3 || x > 60 || y > 60) ? 0xFFFFFFFF : 0xC0204080 + ((x / 8 + y / 8) & 1) * 0x00303000;
                    hud->UnlockRect(0);
                }
            }
            struct Q { float x, y, z, w; DWORD c; float u, v; } q[4] = {
                { 20 - 0.5f, 20 - 0.5f, 0, 1, 0xFFFFFFFF, 0, 0 }, { 340 - 0.5f, 20 - 0.5f, 0, 1, 0xFFFFFFFF, 1, 0 },
                { 20 - 0.5f, 140 - 0.5f, 0, 1, 0xFFFFFFFF, 0, 1 }, { 340 - 0.5f, 140 - 0.5f, 0, 1, 0xFFFFFFFF, 1, 1 } };
            dev->SetRenderState(D3DRS_ZENABLE, FALSE); dev->SetRenderState(D3DRS_LIGHTING, FALSE); dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE); dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA); dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
            dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE); dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
            dev->SetTexture(0, hud);
            dev->SetVertexShader(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
            dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(Q));
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE); dev->SetRenderState(D3DRS_ZENABLE, TRUE); dev->SetRenderState(D3DRS_LIGHTING, TRUE); dev->SetRenderState(D3DRS_FOGENABLE, TRUE);
            dev->SetTexture(0, tex);
        }
        dev->EndScene();
        IDirect3DSurface8* bb = 0;
        if (frame == nframes - 1 && SUCCEEDED(dev->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
            if (SUCCEEDED(bb->LockRect(&lr, 0, D3DLOCK_READONLY))) {
                for (int y = 0; y < H; y++) memcpy(&px[y * W], (BYTE*)lr.pBits + y * lr.Pitch, W * 4);
                bb->UnlockRect();
            }
            bb->Release();
        }
        dev->Present(0, 0, 0, 0);
        if (show) { MSG msg; while (PeekMessageA(&msg, 0, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); } Sleep(33); }
    }
    QueryPerformanceCounter(&rbT1);
    if (rbTests) printf("readback: %d current, %d from 2 frames earlier, %d wrong, %d flickering answered late after warm-up; %.2f ms per frame\n", rbNow, rbOld, rbBad, rbVolStale, (rbT1.QuadPart - rbT0.QuadPart) * 1000.0 / rbF.QuadPart / nframes);
    // fftest_<scene>.raw in the current folder: W x H BGRA, no header (fftest_diff.py assumes 320 x 240)
    char name[64]; sprintf_s(name, "fftest_%d.raw", scene);
    FILE* f = 0; fopen_s(&f, name, "wb");
    if (f) { fwrite(px.data(), 4, px.size(), f); fclose(f); }
    printf("scene %d written\n", scene);
    dev->Release(); d3d->Release();
    return 0;
}
