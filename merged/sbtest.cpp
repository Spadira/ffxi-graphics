// Shadow batching test ([Shadows] Batch): a grey floor and 2000 small FFXI-style shadow pieces a frame
// (blend ZERO/INVSRCCOLOR, no depth write, DrawPrimitiveUP), as strips, lists and fans, with a redundant
// state change every 97 pieces and a solid quad drawn in the middle. Writes the last frame to sbtest.raw
// and prints the average CPU time per frame. Usage: sbtest <path to d3d8.dll> <frames> [pieces, at most 2000] [w = each piece has its own world matrix,
// like FFXI: the piece is stored around the origin and its world turns and places it; u = also 2000 textured
// 2D interface quads (XYZRHW, additive) after the shadows, with a texture change every 50, for [Chain] BatchUI]
#include <windows.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include "d3d8.hpp"

typedef IDirect3D8* (WINAPI* Create8_t)(UINT);
struct V { float x, y, z; DWORD c; };
static const DWORD kFVF = D3DFVF_XYZ | D3DFVF_DIFFUSE;
struct VU { float x, y, z, rhw; DWORD c; float u, v; };
static const DWORD kFVFU = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1;
static void ident(D3DMATRIX& m) { memset(&m, 0, sizeof(m)); m._11 = m._22 = m._33 = m._44 = 1; }

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    int frames = atoi(argv[2]);
    HMODULE m = LoadLibraryA(argv[1]);
    Create8_t create = m ? (Create8_t)GetProcAddress(m, "Direct3DCreate8") : 0;
    IDirect3D8* d3d = create ? create(220) : 0;
    if (!d3d) { printf("no d3d8\n"); return 1; }
    const int W = 640, H = 480;
    HWND w = CreateWindowA("STATIC", "t", WS_OVERLAPPEDWINDOW, 0, 0, W, H, 0, 0, 0, 0);
    D3DPRESENT_PARAMETERS8 pp = {};
    pp.BackBufferWidth = W; pp.BackBufferHeight = H; pp.BackBufferFormat = D3DFMT_X8R8G8B8; pp.BackBufferCount = 1;
    pp.Windowed = TRUE; pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.hDeviceWindow = w;
    pp.EnableAutoDepthStencil = TRUE; pp.AutoDepthStencilFormat = D3DFMT_D24S8; pp.Flags = 1;
    IDirect3DDevice8* dev = 0;
    d3d->CreateDevice(0, D3DDEVTYPE_HAL, w, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev);
    if (!dev) { printf("no device\n"); return 1; }

    // camera 12 units back, 35 degrees down, right-handed like FFXI
    D3DMATRIX world, view, proj;
    ident(world); ident(view); ident(proj);
    float dist = 12, a = 35.0f * 3.14159f / 180.0f, ey = dist * sinf(a), ez = -dist * cosf(a);
    float fy = -ey, fz = -ez, fl = sqrtf(fy * fy + fz * fz); fy /= fl; fz /= fl;
    float uy = fz, uz = -fy;
    view._12 = 0; view._22 = uy; view._32 = uz;
    view._13 = 0; view._23 = -fy; view._33 = -fz;
    view._42 = -(uy * ey + uz * ez); view._43 = (fy * ey + fz * ez);
    float ys = 1.0f / tanf(0.5f), xs = ys * H / W;
    proj._11 = xs; proj._22 = ys; proj._33 = -1; proj._34 = -1; proj._43 = -0.1f; proj._44 = 0;

    V floor[4] = { {-8,0,-8,0xFFA0A0A0}, {-8,0,8,0xFFA0A0A0}, {8,0,-8,0xFFA0A0A0}, {8,0,8,0xFFA0A0A0} };
    V solid[4] = { {-1,0.5f,-1,0xFF4080C0}, {-1,0.5f,1,0xFF4080C0}, {1,0.5f,-1,0xFF4080C0}, {1,0.5f,1,0xFF4080C0} };
    // 2000 pieces, fixed layout (same every run): each a small quad of 2 triangles
    const int N = 2000;
    int pieces = argc > 3 ? atoi(argv[3]) : N;
    if (pieces < 1 || pieces > N) pieces = N;
    bool perWorld = argc > 4 && argv[4][0] == 'w';
    bool ui = argc > 4 && argv[4][0] == 'u';
    static D3DMATRIX pw[N];
    static V strips[N][4], lists[N][6], fans[N][4];
    srand(7);
    for (int i = 0; i < N; i++) {
        float x = (rand() % 1400) / 100.0f - 7, z = (rand() % 1400) / 100.0f - 7, s = 0.08f + (rand() % 20) / 100.0f;
        DWORD c = 0xFF000000 | ((40 + rand() % 60) * 0x010101);  // how much each piece darkens
        V q[4] = { {x,0,z,c}, {x,0,z + s,c}, {x + s,0,z,c}, {x + s,0,z + s,c} };
        if (perWorld) {  // local piece around the origin; world = turn about y by a, then move to (x, 0, z)
            float ang = (rand() % 628) / 100.0f, c0 = cosf(ang), s0 = sinf(ang);
            ident(pw[i]); pw[i]._11 = c0; pw[i]._13 = -s0; pw[i]._31 = s0; pw[i]._33 = c0; pw[i]._41 = x; pw[i]._43 = z;
            for (V& t : q) { t.x -= x; t.z -= z; }
        }
        memcpy(strips[i], q, sizeof(q));
        V l[6] = { q[0], q[1], q[2], q[2], q[1], q[3] }; memcpy(lists[i], l, sizeof(l));
        V f[4] = { q[0], q[1], q[3], q[2] }; memcpy(fans[i], f, sizeof(f));
    }

    static VU uq[N][4];
    for (int i = 0; i < N; i++) {
        float x = (float)(rand() % (W - 24)), y = (float)(rand() % (H - 24)), s = 6.0f + rand() % 16;
        DWORD c = 0xFF000000 | ((rand() % 40) << 16) | ((rand() % 40) << 8) | (rand() % 40);
        VU q[4] = { {x,y,0,1,c,0,0}, {x + s,y,0,1,c,1,0}, {x,y + s,0,1,c,0,1}, {x + s,y + s,0,1,c,1,1} };
        memcpy(uq[i], q, sizeof(q));
    }
    IDirect3DTexture8* tx[2] = {};
    for (int k = 0; k < 2; k++) {
        dev->CreateTexture(8, 8, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tx[k]);
        D3DLOCKED_RECT r;
        if (tx[k] && SUCCEEDED(tx[k]->LockRect(0, &r, 0, 0))) {
            for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) ((DWORD*)((BYTE*)r.pBits + y * r.Pitch))[x] = ((x ^ y ^ k) & 1) ? 0xFFFFFFFF : 0xFF406080;
            tx[k]->UnlockRect(0);
        }
    }
    Sleep(1500);  // the add-on's settings thread reads the ini
    D3DLOCKED_RECT lr;
    static DWORD px[W * H];
    LARGE_INTEGER fq, t0, t1; QueryPerformanceFrequency(&fq);
    double total = 0;
    for (int frame = 0; frame < frames; frame++) {
        QueryPerformanceCounter(&t0);
        dev->Clear(0, 0, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000, 1.0f, 0);
        dev->BeginScene();
        dev->SetTransform(D3DTS_WORLD, &world); dev->SetTransform(D3DTS_VIEW, &view); dev->SetTransform(D3DTS_PROJECTION, &proj);
        dev->SetRenderState(D3DRS_LIGHTING, FALSE);
        dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        dev->SetRenderState(D3DRS_ZENABLE, TRUE);
        dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        dev->SetTexture(0, 0);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2); dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
        dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2); dev->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
        dev->SetVertexShader(kFVF);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, floor, sizeof(V));
        dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ZERO); dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCCOLOR);
        for (int i = 0; i < pieces; i++) {
            if (i % 97 == 96) dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);  // a redundant call: ends a batch
            if (i == pieces / 2) {  // a solid draw in the middle: shadows before it must land under it, after it on top
                dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE); dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
                dev->SetTransform(D3DTS_WORLD, &world);
                dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, solid, sizeof(V));
                dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE); dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            }
            if (perWorld) dev->SetTransform(D3DTS_WORLD, &pw[i]);
            switch (i % 3) {
            case 0: dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, strips[i], sizeof(V)); break;
            case 1: dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, lists[i], sizeof(V)); break;
            case 2: dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, fans[i], sizeof(V)); break;
            }
        }
        if (ui) {  // the interface: 2D quads, additive, no depth, like FFXI's text
            dev->SetRenderState(D3DRS_ZENABLE, FALSE);
            dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE); dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
            dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE); dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
            dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE); dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
            dev->SetVertexShader(kFVFU);
            for (int i = 0; i < pieces; i++) {
                if (i % 50 == 0) dev->SetTexture(0, tx[(i / 50) & 1]);
                if (i % 133 == 132) dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
                if (i % 3 == 1) { VU l[6] = { uq[i][0], uq[i][1], uq[i][2], uq[i][2], uq[i][1], uq[i][3] }; dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, l, sizeof(VU)); }
                else dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, uq[i], sizeof(VU));
            }
            dev->SetTexture(0, 0);
        }
        dev->EndScene();
        IDirect3DSurface8* bb = 0;
        if (frame == frames - 1 && SUCCEEDED(dev->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
            if (SUCCEEDED(bb->LockRect(&lr, 0, D3DLOCK_READONLY))) {
                for (int y = 0; y < H; y++) memcpy(&px[y * W], (BYTE*)lr.pBits + y * lr.Pitch, W * 4);
                bb->UnlockRect();
            }
            bb->Release();
        }
        dev->Present(0, 0, 0, 0);
        QueryPerformanceCounter(&t1);
        if (frame >= 20) total += (double)(t1.QuadPart - t0.QuadPart) / fq.QuadPart;
    }
    FILE* f = fopen("sbtest.raw", "wb");
    if (f) { fwrite(px, 4, W * H, f); fclose(f); }
    printf("%.3f ms per frame (CPU, frames 20-%d)\n", frames > 20 ? total * 1000 / (frames - 20) : 0.0, frames);
    dev->Release(); d3d->Release();
    return 0;
}
