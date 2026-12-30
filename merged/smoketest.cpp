// Smoke test for the merged d3d8.dll: creates a D3D8 device on a hidden window through it, sets a
// ZBIAS, clears and presents a few frames. Usage: smoketest <path to d3d8.dll>
// Passes when it prints "ok": the chain started, found its backend and survived ZBIAS conversion and Present.
// Build: cl /nologo /EHsc /W1 /I..\d3d8to9\source smoketest.cpp user32.lib
#include <windows.h>
#include <stdio.h>
#include "d3d8.hpp"

typedef IDirect3D8* (WINAPI* Create8_t)(UINT);

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    HMODULE m = LoadLibraryA(argv[1]);
    if (!m) { printf("LoadLibrary failed %lu\n", GetLastError()); return 1; }
    Create8_t create = (Create8_t)GetProcAddress(m, "Direct3DCreate8");
    IDirect3D8* d3d = create ? create(220) : 0;
    printf("Direct3DCreate8 -> %p\n", d3d);
    if (!d3d) return 1;
    HWND w = CreateWindowA("STATIC", "t", WS_OVERLAPPEDWINDOW, 0, 0, 320, 240, 0, 0, 0, 0);
    D3DPRESENT_PARAMETERS8 pp = {};
    pp.Windowed = TRUE; pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.EnableAutoDepthStencil = TRUE; pp.AutoDepthStencilFormat = D3DFMT_D24S8; pp.hDeviceWindow = w;
    IDirect3DDevice8* dev = 0;
    HRESULT hr = d3d->CreateDevice(0, D3DDEVTYPE_HAL, w, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev);
    printf("CreateDevice hr=0x%08lx dev=%p\n", hr, dev);
    if (!dev) return 1;
    for (int i = 0; i < 5; i++) {
        dev->SetRenderState((D3DRENDERSTATETYPE)47, 8);  // ZBIAS
        dev->Clear(0, 0, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff203040, 1.0f, 0);
        dev->BeginScene(); dev->EndScene();
        hr = dev->Present(0, 0, 0, 0);
    }
    printf("Present hr=0x%08lx\n", hr);
    dev->Release(); d3d->Release();
    printf("ok\n");
    return 0;
}
