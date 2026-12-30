// Shadow leak test: a floor far from the camera, a thin wall standing just in front of part of a shadow
// decal that lies on the floor (FFXI's Medium shadows: blend ZERO/INVSRCCOLOR, no depth write, coplanar
// with the floor). Reports whether the shadow darkens the wall (leak) and whether it still darkens the
// open floor (lift working). Usage: shadowtest <path to d3d8.dll> <camera distance>
// shadowtest_run.ps1 runs it at several distances with the old depth-bias lift and with [Shadows] Lift.
#include <windows.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include "d3d8.hpp"

typedef IDirect3D8* (WINAPI* Create8_t)(UINT);
struct V { float x, y, z; DWORD c; };
static const DWORD kFVF = D3DFVF_XYZ | D3DFVF_DIFFUSE;
static void ident(D3DMATRIX& m) { memset(&m, 0, sizeof(m)); m._11 = m._22 = m._33 = m._44 = 1; }

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    float dist = (float)atof(argv[2]);
    HMODULE m = LoadLibraryA(argv[1]);
    Create8_t create = m ? (Create8_t)GetProcAddress(m, "Direct3DCreate8") : 0;
    IDirect3D8* d3d = create ? create(220) : 0;
    if (!d3d) { printf("no d3d8\n"); return 1; }
    const int W = 320, H = 240;
    HWND w = CreateWindowA("STATIC", "t", WS_OVERLAPPEDWINDOW, 0, 0, W, H, 0, 0, 0, 0);
    D3DPRESENT_PARAMETERS8 pp = {};
    pp.BackBufferWidth = W; pp.BackBufferHeight = H; pp.BackBufferFormat = D3DFMT_X8R8G8B8; pp.BackBufferCount = 1;
    pp.Windowed = TRUE; pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.hDeviceWindow = w;
    pp.EnableAutoDepthStencil = TRUE; pp.AutoDepthStencilFormat = D3DFMT_D24S8; pp.Flags = 1;
    IDirect3DDevice8* dev = 0;
    d3d->CreateDevice(0, D3DDEVTYPE_HAL, w, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev);
    if (!dev) { printf("no device\n"); return 1; }

    // FFXI-style right-handed camera looking down at the scene from `dist` away, 20 degrees down.
    D3DMATRIX world, view, proj;
    ident(world); ident(view); ident(proj);
    float a = 20.0f * 3.14159f / 180.0f, ey = dist * sinf(a), ez = -dist * cosf(a);
    float fx = 0, fy = -ey, fz = -ez, fl = sqrtf(fy * fy + fz * fz); fy /= fl; fz /= fl;
    // view rows: right (1,0,0), up, back (-f) for a right-handed camera looking down -z
    float ux = 0, uy = fz, uz = -fy;
    view._11 = 1; view._21 = 0; view._31 = 0;
    view._12 = ux; view._22 = uy; view._32 = uz;
    view._13 = -fx; view._23 = -fy; view._33 = -fz;
    view._41 = 0; view._42 = -(uy * ey + uz * ez); view._43 = (fy * ey + fz * ez);
    float ys = 1.0f / tanf(0.35f), xs = ys * H / W;
    proj._11 = xs; proj._22 = ys; proj._33 = -1; proj._34 = -1; proj._43 = -0.1f; proj._44 = 0;

    // floor y=0 (grey), wall at z = -0.15 (just in front of the shadow's back half), shadow quad on the floor
    V floor[4] = { {-6,0,-6,0xFFA0A0A0}, {-6,0,6,0xFFA0A0A0}, {6,0,-6,0xFFA0A0A0}, {6,0,6,0xFFA0A0A0} };
    V wall[4] = { {-6,0,-0.15f,0xFF4080C0}, {-6,1.5f,-0.15f,0xFF4080C0}, {6,0,-0.15f,0xFF4080C0}, {6,1.5f,-0.15f,0xFF4080C0} };
    V shadow[4] = { {-2,0,-2,0xFF808080}, {-2,0,2,0xFF808080}, {2,0,-2,0xFF808080}, {2,0,2,0xFF808080} };
    // Shadow behind the wall (z > -0.15) is hidden from a camera in front (z < 0); the part in front is visible.

    Sleep(1500);  // the add-on's settings thread reads the ini
    D3DLOCKED_RECT lr;
    DWORD px[W * H];
    for (int frame = 0; frame < 3; frame++) {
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
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, wall, sizeof(V));
        // the shadow: blend ZERO / INVSRCCOLOR, no depth write
        dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ZERO); dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCCOLOR);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, shadow, sizeof(V));
        dev->EndScene();
        IDirect3DSurface8* bb = 0;
        if (frame == 2 && SUCCEEDED(dev->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
            if (SUCCEEDED(bb->LockRect(&lr, 0, D3DLOCK_READONLY))) {
                for (int y = 0; y < H; y++) memcpy(&px[y * W], (BYTE*)lr.pBits + y * lr.Pitch, W * 4);
                bb->UnlockRect();
            }
            bb->Release();
        }
        dev->Present(0, 0, 0, 0);
    }
    // Classify: wall pixels are blue-ish (0x4080C0 = R64 G128 B192); darkened wall = leak.
    // Floor pixels are grey 0xA0; darkened grey (about half) = shadow on the floor.
    int wallPx = 0, wallDark = 0, floorPx = 0, floorShadow = 0;
    for (int i = 0; i < W * H; i++) {
        int r = (px[i] >> 16) & 255, g = (px[i] >> 8) & 255, b = px[i] & 255;
        if (b > r + 30) { wallPx++; if (b < 170) wallDark++; }
        else if (r > 20 && abs(r - g) < 8 && abs(g - b) < 8) { floorPx++; if (r < 120) floorShadow++; }
    }
    printf("distance %g: wall pixels %d, darkened by the shadow (leak) %d | floor pixels %d, in shadow %d\n",
        dist, wallPx, wallDark, floorPx, floorShadow);
    dev->Release(); d3d->Release();
    return 0;
}
