// Per-pixel bump test: draws a full-screen quad through d3d8.dll with FFXI's own 4-lamp vertex shader
// and normal-map pixel shader (sun straight on, one lamp just in front of the quad's centre), reads the
// back buffer and prints a few pixels next to the values the per-vertex and per-pixel maths predict.
// Usage: bumptest <path to d3d8.dll>   (ffxigraphics.ini beside the exe picks PerPixel and backend)
// Needs d3dx9_43.dll (D3DXAssembleShader) installed. BUMPTEST_MIX=1 adds a lit fixed-function draw between
// setting the shader constants and the bump draw; its result should not change.
// BUMPTEST_TILT=1 slopes the normal map so [Bump] Strength has something to deepen or flatten.
// BUMPTEST_BRIGHT=1 lights it past 1 (sun + ambient), where ps_1_1 clips before doubling.
// Build: cl /nologo /EHsc /W1 /I..\d3d8to9\source bumptest.cpp user32.lib
#include <windows.h>
#include <stdio.h>
#include <math.h>
#include <vector>
#include "d3d8.hpp"

typedef IDirect3D8* (WINAPI* Create8_t)(UINT);
typedef HRESULT(WINAPI* Assemble_t)(LPCSTR, UINT, const void*, void*, DWORD, IUnknown**, IUnknown**);

struct Vtx { float x, y, z, nx, ny, nz; DWORD c; float u, v; float tx, ty, tz; };

// FFXI's lit 4-lamp vertex shader as the game hands it over (D3D9 syntax for the assembler; the dcl
// lines are stripped below because D3D8 takes them from the declaration).
static const char kVS[] =
    "vs_1_1\n dcl_position v0\n dcl_normal v3\n dcl_color v5\n dcl_texcoord v7\n dcl_position1 v15\n"
    "m4x4 r1, v0, c0\n mov oPos, r1\n add r2.x, -r1.w, c9.z\n mul r2.x, r2.x, c9.x\n max r2.x, r2.x, c5.x\n"
    "min oFog, r2.x, c10.x\n mov r3, v15\n mul r0, -r3.zxyw, v3.yzxw\n mad r4, -r3.yzxw, v3.zxyw, -r0\n"
    "dp3 r6.x, r3, c4\n dp3 r6.y, r4, c4\n dp3 r6.z, v3, c4\n mad oD1.xyz, r6.xyzz, c8, c8\n mov oD0, v5\n"
    "mov oT0.xy, v7.xyyy\n mov oT1.xy, v7.xyyy\n mul oT2, c6, v5\n"
    "add r0, c11, -v0\n dp3 r1, r0, r0\n rsq r2, r1.w\n dp3 r3.x, r0, v3\n"
    "add r0, c12, -v0\n dp3 r1.y, r0, r0\n rsq r2.y, r1.y\n dp3 r3.y, r0, v3\n"
    "add r0, c13, -v0\n dp3 r1.z, r0, r0\n rsq r2.z, r1.z\n dp3 r3.z, r0, v3\n"
    "add r0, c14, -v0\n dp3 r1.w, r0, r0\n rsq r2.w, r1.w\n dp3 r3.w, r0, v3\n"
    "sge r5, c18, r1\n mul r3, r3, r2\n mul r2, r2, r2\n mul r3, r3, r2\n mul r3, r3, r5\n max r3, r3, c5\n"
    "dp4 r4.x, r3, c15\n dp4 r4.y, r3, c16\n dp4 r4.z, r3, c17\n mul r4, r4, v5\n mad oT3, c7, v5, r4\n";
static const char kPS[] =
    "ps_1_1\n tex t0\n tex t1\n texcoord t2\n texcoord t3\n dp3_sat r1, t1_bx2, v1_bx2\n mad r1, r1, t2, t3\n"
    "mul_x2 r0, r1, t0\n mul_x4 r0.w, v0.w, t0.w\n";

// Assembles src with D3DX 9 and returns D3D8-style tokens (dcl instructions dropped if stripDcl, comments always).
// The ID3DXBuffer is called through its vtable (slot 3 = GetBufferPointer) to avoid the D3DX headers.
static std::vector<DWORD> assemble(const char* src, bool stripDcl) {
    static Assemble_t as = (Assemble_t)GetProcAddress(LoadLibraryA("d3dx9_43.dll"), "D3DXAssembleShader");
    IUnknown *buf = 0, *err = 0;
    std::vector<DWORD> out;
    if (!as || FAILED(as(src, (UINT)strlen(src), 0, 0, 2 /* skip validation */, &buf, &err)) || !buf) {
        if (err) printf("assemble error: %s\n", (const char*)((void*(STDMETHODCALLTYPE*)(IUnknown*))(*(void***)err)[3])(err));
        return out;
    }
    const DWORD* t = (const DWORD*)((void*(STDMETHODCALLTYPE*)(IUnknown*))(*(void***)buf)[3])(buf);
    out.push_back(t[0]);
    // Operand counts of the SM1 instructions used above (SM1 tokens carry no length).
    for (size_t i = 1;;) {
        DWORD op = t[i] & 0xFFFF;
        if (t[i] == 0x0000FFFF) { out.push_back(t[i]); break; }
        size_t n;
        if (op == 0xFFFE) n = (t[i] >> 16) & 0x7FFF;
        else switch (op) {
            case 1: case 7: case 31: n = 2; break;               // mov rsq dcl
            case 2: case 5: case 8: case 9: case 10: case 11: case 13: case 20: n = 3; break;  // add mul dp3 dp4 min max sge m4x4
            case 4: n = 4; break;                                 // mad
            case 64: case 66: n = 1; break;                       // texcoord tex
            default: printf("unknown opcode %lu\n", op); return std::vector<DWORD>();
        }
        if (!(stripDcl && op == 31) && op != 0xFFFE) out.insert(out.end(), t + i, t + i + 1 + n);  // 0xFFFE = comment block
        i += 1 + n;
    }
    buf->Release();
    return out;
}

// Light at a point of the quad (mesh space, normal -z): the game's lamp term N.L / d^2 within range.
static float lampAt(float x, float y, const float* lp, float col, float r2) {
    float L[3] = { lp[0] - x, lp[1] - y, lp[2] - 0.5f };
    float d2 = L[0] * L[0] + L[1] * L[1] + L[2] * L[2];
    float ndl = -L[2] / sqrtf(d2);
    return d2 <= r2 && ndl > 0 ? ndl / d2 * col : 0.0f;
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    setvbuf(stdout, 0, _IONBF, 0);
    HMODULE m = LoadLibraryA(argv[1]);
    Create8_t create = m ? (Create8_t)GetProcAddress(m, "Direct3DCreate8") : 0;
    IDirect3D8* d3d = create ? create(220) : 0;
    if (!d3d) { printf("no d3d8\n"); return 1; }
    const int W = 320, H = 240;
    HWND w = CreateWindowA("STATIC", "t", WS_OVERLAPPEDWINDOW, 0, 0, W, H, 0, 0, 0, 0);
    D3DPRESENT_PARAMETERS8 pp = {};
    pp.BackBufferWidth = W; pp.BackBufferHeight = H; pp.BackBufferFormat = D3DFMT_X8R8G8B8; pp.BackBufferCount = 1;
    pp.Windowed = TRUE; pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.hDeviceWindow = w;
    pp.EnableAutoDepthStencil = TRUE; pp.AutoDepthStencilFormat = D3DFMT_D24S8;
    pp.Flags = 1;  // D3DPRESENTFLAG_LOCKABLE_BACKBUFFER
    IDirect3DDevice8* dev = 0;
    HRESULT hr = d3d->CreateDevice(0, D3DDEVTYPE_HAL, w, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev);
    if (!dev) { printf("CreateDevice %08lx\n", hr); return 1; }

    IDirect3DTexture8 *base = 0, *nrm = 0;
    dev->CreateTexture(4, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &base);
    dev->CreateTexture(4, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &nrm);
    D3DLOCKED_RECT lr;
    for (int k = 0; k < 2; k++) {
        IDirect3DTexture8* t = k ? nrm : base;
        if (t && SUCCEEDED(t->LockRect(0, &lr, 0, 0))) {
            for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++)
                ((DWORD*)((BYTE*)lr.pBits + y * lr.Pitch))[x] = k ? (getenv("BUMPTEST_TILT") ? 0xFFC080E8 : 0xFF8080FF) : (getenv("BUMPTEST_BRIGHT") ? 0xFF404040 : 0xFFFFFFFF);  // BUMPTEST_TILT: a sloped normal, so [Bump] Strength shows
            t->UnlockRect(0);
        }
    }
    const DWORD decl[] = { 0x20000000, 0x40020000, 0x40020003, 0x40040005, 0x40010007, 0x4002000F, 0xFFFFFFFF };
    std::vector<DWORD> vs = assemble(kVS, true), ps = assemble(kPS, false);
    DWORD vsh = 0, psh = 0;
    printf("CreateVertexShader %08lx\n", vs.empty() ? E_FAIL : dev->CreateVertexShader(decl, vs.data(), &vsh, 0));
    printf("CreatePixelShader %08lx\n", ps.empty() ? E_FAIL : dev->CreatePixelShader(ps.data(), &psh));

    const DWORD col = 0x40808080;  // grey vertex colour, alpha 0.25 (x4 in the shader = opaque)
    Vtx q[4] = { {-1,-1,0.5f, 0,0,-1, col, 0,1, 1,0,0}, {-1,1,0.5f, 0,0,-1, col, 0,0, 1,0,0},
                 {1,-1,0.5f, 0,0,-1, col, 1,1, 1,0,0}, {1,1,0.5f, 0,0,-1, col, 1,0, 1,0,0} };
    const float lampPos[3] = { 0.0f, 0.0f, 0.2f }, lampCol = 0.03f, lampR2 = 4.0f;
    // FFXI's constant layout: c0-c3 transform, c4 sun direction, c5 zero, c6 sun colour, c7 ambient, c8 bias/scale,
    // c9 / c10 fog, c11-c14 lamp positions, c15-c17 lamp red / green / blue (one component per lamp), c18 lamp range squared
    float c[19][4] = {};
    c[0][0] = c[1][1] = c[2][2] = c[3][3] = 1;               // clip = mesh position
    c[4][2] = -1;                                             // sun straight at the quad
    c[6][0] = c[6][1] = c[6][2] = 0.3f;                       // sun colour
    c[7][0] = c[7][1] = c[7][2] = 0.1f;                       // ambient
    if (getenv("BUMPTEST_BRIGHT"))  // sun + ambient over 1 together: checks the ps_1_1 clip at 1 before the x2
        for (int k = 0; k < 3; k++) c[6][k] = c[7][k] = 1.6f;
    c[8][0] = c[8][1] = c[8][2] = c[8][3] = 0.5f;
    c[9][2] = 1000; c[10][0] = 1;
    c[11][0] = lampPos[0]; c[11][1] = lampPos[1]; c[11][2] = lampPos[2]; c[11][3] = 1;
    c[15][0] = c[16][0] = c[17][0] = lampCol; c[18][0] = lampR2;

    Sleep(1500);  // let the add-on's settings thread read the ini
    std::vector<DWORD> px(W * H);
    // BUMPTEST_LIVE=<ms>: keep drawing that long and print the centre pixel every 20 frames, so a live ini change
    // can be watched. BUMPTEST_BINDONCE=1 binds the shaders on the first frame only, like a game leaning on state.
    const char* liveEnv = getenv("BUMPTEST_LIVE");
    DWORD liveMs = liveEnv ? (DWORD)atoi(liveEnv) : 0, t0 = GetTickCount();
    const bool bindOnce = getenv("BUMPTEST_BINDONCE") != 0;
    for (int frame = 0; liveMs ? GetTickCount() - t0 < liveMs : frame < 3; frame++) {
        dev->Clear(0, 0, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000, 1.0f, 0);
        dev->BeginScene();
        dev->SetRenderState(D3DRS_LIGHTING, FALSE);
        dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
        dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        dev->SetRenderState(D3DRS_ZENABLE, FALSE);
        dev->SetVertexShaderConstant(0, c, 19);
        if (getenv("BUMPTEST_MIX")) {  // a lit fixed-function draw between setting the constants and the bump draw
            D3DLIGHT8 l = {}; l.Type = D3DLIGHT_DIRECTIONAL; l.Diffuse = { 1, 1, 1, 1 }; l.Direction = { 0, 0, 1 };
            D3DMATERIAL8 mt = {}; mt.Diffuse = { 1, 1, 1, 1 };
            dev->SetLight(0, &l); dev->LightEnable(0, TRUE); dev->SetMaterial(&mt);
            dev->SetRenderState(D3DRS_LIGHTING, TRUE);
            dev->SetPixelShader(0);
            dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2); dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
            dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2); dev->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
            dev->SetVertexShader(D3DFVF_XYZ | D3DFVF_NORMAL);
            float tri[3][6] = { { -1, -1, 0.9f, 0, 0, -1 }, { -0.9f, -1, 0.9f, 0, 0, -1 }, { -1, -0.9f, 0.9f, 0, 0, -1 } };
            dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, tri, sizeof(tri[0]));
            dev->SetRenderState(D3DRS_LIGHTING, FALSE);
        }
        dev->SetTexture(0, base); dev->SetTexture(1, nrm);
        if (!bindOnce || frame == 0) { dev->SetVertexShader(vsh); dev->SetPixelShader(psh); }
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(Vtx));
        dev->EndScene();
        IDirect3DSurface8* bb = 0;
        if ((frame == 2 || (liveMs && frame % 20 == 0)) && SUCCEEDED(dev->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
            if (SUCCEEDED(bb->LockRect(&lr, 0, D3DLOCK_READONLY))) {
                for (int y = 0; y < H; y++) memcpy(&px[y * W], (BYTE*)lr.pBits + y * lr.Pitch, W * 4);
                if (liveMs) printf("live %5lu ms  centre %3lu\n", GetTickCount() - t0, (px[H / 2 * W + W / 2] >> 8) & 255);
                bb->UnlockRect();
            } else printf("back buffer lock failed\n");
            bb->Release();
        }
        dev->Present(0, 0, 0, 0);
    }
    // Expected: 2 * (sun 1 * 0.3*0.5 + ambient 0.1*0.5 + lamp * 0.5), grey.
    const float corner[4][2] = { {-1,-1}, {-1,1}, {1,-1}, {1,1} };
    float lv[4];
    for (int k = 0; k < 4; k++) lv[k] = lampAt(corner[k][0], corner[k][1], lampPos, lampCol, lampR2);
    const int spots[5][2] = { {W / 2, H / 2}, {W / 4, H / 2}, {W / 2, H / 4}, {W / 8, H / 8}, {W * 3 / 4, H * 3 / 4} };
    for (auto& s : spots) {
        float x = (s[0] + 0.5f) / W * 2 - 1, y = 1 - (s[1] + 0.5f) / H * 2;
        float u = (x + 1) / 2, v = (y + 1) / 2;  // bilinear weights over the corners
        float vert = lv[0] * (1 - u) * (1 - v) + lv[1] * (1 - u) * v + lv[2] * u * (1 - v) + lv[3] * u * v;
        float pix = lampAt(x, y, lampPos, lampCol, lampR2);
        auto g = [](float l) { float t = 2 * (0.15f + 0.05f + l * 0.5f); return (int)(255 * (t > 1 ? 1 : t) + 0.5f); };
        DWORD p = px[s[1] * W + s[0]];
        printf("pixel %3d,%3d  got %3lu %3lu %3lu   per-vertex %3d   per-pixel %3d\n", s[0], s[1],
            (p >> 16) & 255, (p >> 8) & 255, p & 255, g(vert), g(pix));
    }
    dev->Release(); d3d->Release();
    return 0;
}
