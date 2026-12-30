// [Bump] Relief test: FFXI's own 4-lamp vertex shader and normal-map pixel shader over real dumped normal maps, one
// texel per pixel, on surfaces turned and mirrored every way. Each scene is saved as raw BGRX for relief\check.py,
// which works out from the DAT's heights what it should look like.
// Usage: relieftest <d3d8.dll> <out folder> <map A dump> <map B dump, same size>   (dumps: bumpsrc\s1_*.bin, DXT3)
#include <windows.h>
#include <stdio.h>
#include <math.h>
#include <string.h>
#include <vector>
#include <string>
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
// The same with two lamps, as the game uses near fewer lamps; whatever sits in the other lanes must not show.
static std::string twoLamps() {
    std::string s = kVS; size_t a = s.find("add r0, c13"); s.erase(a);
    return s + "sge r5.xy, c18, r1\n mul r3.xy, r3, r2\n mul r2.xy, r2, r2\n mul r3.xy, r3, r2\n mul r3.xy, r3, r5\n max r3.xy, r3, c5\n mov r4, c5\n"
        "mul r4.x, r3.x, c15.x\n mad r4.x, r3.y, c15.y, r4.x\n mul r4.y, r3.x, c16.x\n mad r4.y, r3.y, c16.y, r4.y\n mul r4.z, r3.x, c17.x\n mad r4.z, r3.y, c17.y, r4.z\n"
        "mul r4, r4, v5\n mad oT3, c7, v5, r4\n";
}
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


static const int G = 8;  // grid cells a side
struct Scene { const char* name; int map; int orient; float az, el; float sun, amb, lamp; int extra; };
// map 0 = A, 1 = B, 2 = flat. orient: bit 0 mirrors u, bit 1 mirrors v, bit 2 swaps u and v. extra: 1 fog, 2 curved normals,
// 4 perspective with a depth-equal second pass, 8 lit through a state block, 16 fixed function with a zone texture,
// 32 lamps that end inside the picture, 64 lit through a block captured straight after our draw, 128 table fog, 256 the two-lamp shader with junk in its unused lanes,
// 512 with FFXI's projection set (right-handed, perspective), else an identity one
int main(int argc, char** argv) {
    if (argc < 5) return 2;
    setvbuf(stdout, 0, _IONBF, 0);
    int MW = 0, MH = 0; const char* q0 = strrchr(argv[3], '\\'); if (!q0) q0 = argv[3];
    sscanf_s(q0, "\\s1_%*8c_%dx%d", &MW, &MH); if (!MW) { printf("map size?\n"); return 2; }
    std::vector<BYTE> dump[2];
    for (int k = 0; k < 2; k++) { FILE* f; if (fopen_s(&f, argv[3 + k], "rb")) { printf("no %s\n", argv[3 + k]); return 2; } dump[k].resize(MW * MH); fread(dump[k].data(), 1, MW * MH, f); fclose(f); }
    HMODULE m = LoadLibraryA(argv[1]); Create8_t create = m ? (Create8_t)GetProcAddress(m, "Direct3DCreate8") : 0;
    IDirect3D8* d3d = create ? create(220) : 0; if (!d3d) { printf("no d3d8\n"); return 1; }
    const int W = 512, H = 512;
    HWND w = CreateWindowA("STATIC", "t", WS_OVERLAPPEDWINDOW, 0, 0, W, H, 0, 0, 0, 0);
    D3DPRESENT_PARAMETERS8 pp = {}; pp.BackBufferWidth = W; pp.BackBufferHeight = H; pp.BackBufferFormat = D3DFMT_X8R8G8B8; pp.BackBufferCount = 1;
    pp.Windowed = TRUE; pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.hDeviceWindow = w; pp.EnableAutoDepthStencil = TRUE; pp.AutoDepthStencilFormat = D3DFMT_D24S8; pp.Flags = 1;
    IDirect3DDevice8* dev = 0; d3d->CreateDevice(0, D3DDEVTYPE_HAL, w, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev); if (!dev) { printf("no device\n"); return 1; }
    auto normalMap = [&](int k) {
        IDirect3DTexture8* t = 0; D3DLOCKED_RECT lr;
        if (k == 2) {  // really flat (DXT can't hold 128,128,255)
            dev->CreateTexture(64, 64, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t); t->LockRect(0, &lr, 0, 0);
            for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) ((DWORD*)((BYTE*)lr.pBits + y * lr.Pitch))[x] = (x + y) & 1 ? 0xFF8080FF : 0xFF7F7FFF;
            t->UnlockRect(0); return t;
        }
        dev->CreateTexture(MW, MH, 1, 0, D3DFMT_DXT3, D3DPOOL_MANAGED, &t);
        if (t && SUCCEEDED(t->LockRect(0, &lr, 0, 0))) {
            for (int y = 0; y < MH / 4; y++) for (int x = 0; x < MW / 4; x++) {
                BYTE* p = (BYTE*)lr.pBits + y * lr.Pitch + x * 16;
                memcpy(p, &dump[k][(y * (MW / 4) + x) * 16], 16);
            }
            t->UnlockRect(0);
        }
        return t;
    };
    IDirect3DTexture8* nrm[3] = { normalMap(0), 0, normalMap(2) }; IDirect3DTexture8* base = 0; D3DLOCKED_RECT lr;
    dev->CreateTexture(4, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &base);
    base->LockRect(0, &lr, 0, 0); for (int y = 0; y < 4; y++) memset((BYTE*)lr.pBits + y * lr.Pitch, 255, 16); base->UnlockRect(0);
    const DWORD decl[] = { 0x20000000, 0x40020000, 0x40020003, 0x40040005, 0x40010007, 0x4002000F, 0xFFFFFFFF };
    std::vector<DWORD> vs2 = assemble(twoLamps().c_str(), true); DWORD vsh4 = 0, vsh2 = 0;
    std::vector<DWORD> vs = assemble(kVS, true), ps = assemble(kPS, false); DWORD vsh = 0, psh = 0, sb = 0;
    if (FAILED(dev->CreateVertexShader(decl, vs.data(), &vsh, 0)) || FAILED(dev->CreatePixelShader(ps.data(), &psh))) { printf("shaders\n"); return 1; }
    vsh4 = vsh; if (vs2.empty() || FAILED(dev->CreateVertexShader(decl, vs2.data(), &vsh2, 0))) { printf("two-lamp shader\n"); return 1; }
    std::vector<Scene> S; static char names[200][32]; int nn = 0;
    auto add = [&](const char* n, int map, int o, float az, float el, float s, float a, float l, int x) { strcpy_s(names[nn], n); S.push_back({ names[nn++], map, o, az, el, s, a, l, x }); };
    char b[32];
    for (int o = 0; o < 8; o++) for (int a = 0; a < 4; a++) { sprintf_s(b, "sun_o%d_a%d", o, a * 90 + 20); add(b, 0, o, a * 90.f + 20, 45, .9f, 0, 0, 0); }
    for (int o = 0; o < 4; o++) { sprintf_s(b, "amb_o%d", o); add(b, 0, o, 20, 45, 0, .5f, 0, 0); sprintf_s(b, "lamp_o%d", o); add(b, 0, o, 20, 45, 0, 0, 1, 0); }
    add("flat_sun", 2, 0, 20, 45, .8f, .2f, 0, 0); add("flat_lamp", 2, 0, 20, 45, .3f, .2f, 1, 0); add("flat_curved", 2, 1, 70, 20, .8f, .2f, 1, 2);
    add("flat_fog", 2, 2, 20, 45, .8f, .2f, 1, 1 | 4); add("flat_nofog", 2, 2, 20, 45, .8f, .2f, 1, 4); add("flat_away", 2, 0, 20, -20, .8f, .3f, 1, 2); add("zequal", 0, 0, 20, 45, .5f, .3f, 1, 4); add("stateblock", 0, 0, 20, 45, .9f, 0, 0, 8);
    add("flat_short", 2, 0, 20, 45, .3f, .2f, 1, 32); add("flat_table", 2, 0, 20, 45, .8f, .2f, 1, 128); add("flat_tablew", 2, 0, 20, 45, .8f, .2f, 1, 128 | 4); add("flat_tablep", 2, 0, 20, 45, .8f, .2f, 1, 128 | 512); add("flat_tablepw", 2, 0, 20, 45, .8f, .2f, 1, 128 | 512 | 4); add("flat_two", 2, 0, 20, 45, .3f, .2f, 1, 256); add("blockown", 0, 0, 20, 45, .9f, 0, 0, 64);
    add("reuse_b", 1, 0, 20, 45, .9f, 0, 0, 0);
    add("rewrite_a", 1, 0, 20, 45, .9f, 0, 0, 0);
    for (int o = 0; o < 4; o++) { sprintf_s(b, "ext_o%d", o); add(b, 0, o, 20, 35, .6f, .3f, 0, 16); }
    for (int o = 0; o < 4; o++) { sprintf_s(b, "chr_o%d", o); add(b, 0, o, 20, 35, .35f, .15f, 0, 16 | 1024); } add("chr_curved", 0, 0, 20, 35, .4f, .15f, 0, 16 | 1024 | 2);
    IDirect3DTexture8* zone = 0; int ZW = 0, ZH = 0;
    if (argc > 5) { FILE* f; if (!fopen_s(&f, argv[5], "rb")) { std::vector<BYTE> d(1 << 24); d.resize(fread(d.data(), 1, d.size(), f)); fclose(f); ZH = *(int*)&d[12]; ZW = *(int*)&d[16];
        dev->CreateTexture(ZW, ZH, 1, 0, (D3DFORMAT)*(DWORD*)&d[84], D3DPOOL_MANAGED, &zone); int bs = d[87] == '1' ? 8 : 16;
        zone->LockRect(0, &lr, 0, 0); for (int y = 0; y < ZH / 4; y++) memcpy((BYTE*)lr.pBits + y * lr.Pitch, &d[128 + y * (ZW / 4) * bs], ZW / 4 * bs); zone->UnlockRect(0); } }
    Sleep(1500);
    std::vector<DWORD> px(W * H);
    for (size_t si = 0; si < S.size(); si++) {
        const Scene& s = S[si];
        if (s.map == 1 && !nrm[1]) {  // A freed, B made in its place: the address is usually the same
            void* old = nrm[0]; dev->SetTexture(1, 0); nrm[0]->Release(); nrm[0] = 0; nrm[1] = normalMap(1); printf("reuse: %s\n", nrm[1] == old ? "same address" : "other address");
        }
        const bool ext = (s.extra & 16) != 0; if (ext && !zone) continue;
        std::vector<Vtx> v; float du = (float)W / MW, dv = (float)H / MH; if (ext) { du = (float)W / ZW; dv = (float)H / ZH; }
        auto vert = [&](int i, int j) {
            Vtx t = {}; float a = (float)i / G, c = (float)j / G; t.x = a * 2 - 1; t.y = 1 - c * 2; t.z = 0.5f; t.nz = -1;
            if (s.extra & 2) { t.nx = 0.5f * t.x; t.ny = 0.3f * t.y; float l = sqrtf(t.nx * t.nx + t.ny * t.ny + 1); t.nx /= l; t.ny /= l; t.nz = -1 / l; }
            t.c = 0x40C0A080; float p = s.orient & 1 ? 1 - a : a, q = s.orient & 2 ? 1 - c : c; t.u = p * du; t.v = q * dv;
            if (s.orient & 4) { t.u = q * du; t.v = p * dv; }
            // the tangent the client makes: along +u, square to the normal
            float ux = s.orient & 4 ? 0.f : s.orient & 1 ? -1.f : 1.f, uy = s.orient & 4 ? (s.orient & 2 ? 1.f : -1.f) : 0.f, d = ux * t.nx + uy * t.ny;
            float tx = ux - d * t.nx, ty = uy - d * t.ny, tz = -d * t.nz, l = sqrtf(tx * tx + ty * ty + tz * tz); t.tx = tx / l; t.ty = ty / l; t.tz = tz / l;
            return t; };
        for (int j = 0; j < G; j++) for (int i = 0; i < G; i++) { Vtx a = vert(i, j), c = vert(i + 1, j), d = vert(i, j + 1), e = vert(i + 1, j + 1); Vtx q[6] = { a, c, d, d, c, e }; v.insert(v.end(), q, q + 6); }
        float c[19][4] = {}; c[0][0] = c[1][1] = c[2][2] = c[3][3] = 1;
        c[0][3] = -1.0f / W; c[1][3] = 1.0f / H;  // D3D9 pixel centres: texel centre on pixel centre
        if (s.extra & 4) { c[3][3] = 1.3f; c[3][0] = 0.31f; c[3][1] = 0.17f; }  // w varies over the grid
        float az = s.az * 0.0174533f, el = s.el * 0.0174533f; c[4][0] = cosf(el) * cosf(az); c[4][1] = cosf(el) * sinf(az); c[4][2] = -sinf(el);
        c[6][0] = c[6][1] = c[6][2] = s.sun; c[7][0] = c[7][1] = c[7][2] = s.amb; for (int k = 0; k < 4; k++) c[8][k] = 0.5f;
        c[9][2] = 1000; c[9][0] = 1; c[10][0] = 1; if (s.extra & 1) { c[9][2] = 2.2f; c[9][0] = 0.8f; }
        const float lp[4][3] = { { -.5f, .4f, .1f }, { .6f, .5f, .2f }, { .3f, -.6f, 0 }, { -.6f, -.5f, .25f } };
        for (int k = 0; k < 4; k++) { memcpy(c[11 + k], lp[k], 12); c[11 + k][3] = 1; float g = s.lamp * .06f; c[15][k] = g * (k & 1 ? 1.f : .7f); c[16][k] = g * .8f; c[17][k] = g * (k & 2 ? 1.f : .5f); c[18][k] = s.extra & 32 ? .6f : 9; }
        vsh = s.extra & 256 ? vsh2 : vsh4;
        if (s.extra & 256) for (int k = 2; k < 4; k++) { c[15][k] = .5f; c[16][k] = 0; c[17][k] = .9f; c[18][k] = 50; }
        if (!strcmp(s.name, "rewrite_a")) {  // map A written into B's texture
            nrm[1]->LockRect(0, &lr, 0, 0); for (int y = 0; y < MH / 4; y++) memcpy((BYTE*)lr.pBits + y * lr.Pitch, &dump[0][y * MW * 4], MW * 4); nrm[1]->UnlockRect(0);
        }
        DWORD t0 = GetTickCount(), wait = si == 0 || s.map == 1 || (s.map == 2 && S[si - 1].map != 2) || (ext && !strcmp(s.name, "ext_o0")) ? 1500 : 0; int f = 0;
        do {
            dev->Clear(0, 0, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000, 1.0f, 0); dev->BeginScene();
            dev->SetRenderState(D3DRS_LIGHTING, FALSE); dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE); dev->SetRenderState(D3DRS_ZENABLE, TRUE); dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
            dev->SetRenderState(D3DRS_FOGENABLE, s.extra & 129 ? TRUE : FALSE); dev->SetRenderState(D3DRS_FOGCOLOR, 0xFF4060A0); dev->SetRenderState(D3DRS_FOGTABLEMODE, s.extra & 128 ? D3DFOG_LINEAR : 0); { float a = .2f, b = 1.6f; dev->SetRenderState(D3DRS_FOGSTART, *(DWORD*)&a); dev->SetRenderState(D3DRS_FOGEND, *(DWORD*)&b); } dev->SetRenderState(D3DRS_FOGVERTEXMODE, 0);
            for (DWORD k = 0; k < 2; k++) { dev->SetTextureStageState(k, (D3DTEXTURESTAGESTATETYPE)16, D3DTEXF_POINT); dev->SetTextureStageState(k, (D3DTEXTURESTAGESTATETYPE)17, D3DTEXF_POINT); dev->SetTextureStageState(k, (D3DTEXTURESTAGESTATETYPE)18, D3DTEXF_NONE); }
            if (s.extra & 4) {  // depth from the game's vertex shader alone, then the surface must land on exactly that depth
                dev->SetVertexShader(vsh); dev->SetVertexShaderConstant(0, c, 19); dev->SetPixelShader(0); dev->SetTexture(0, base); dev->SetTexture(1, 0);
                dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, (UINT)v.size() / 3, v.data(), sizeof(Vtx));
                dev->Clear(0, 0, D3DCLEAR_TARGET, 0xFFFF00FF, 1, 0); dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_EQUAL);
            }
            if (s.extra & 128) {
                D3DMATRIX q = {}; q._11 = q._22 = q._33 = q._44 = 1; if (s.extra & 512) { q._11 = 1.4f; q._22 = 1.9f; q._33 = -1.0002f; q._34 = -1; q._43 = -0.10002f; q._44 = 0; }
                dev->SetTransform(D3DTS_PROJECTION, &q);
            }
            if (ext) {
                D3DMATRIX id = {}; id._11 = id._22 = id._33 = id._44 = 1; dev->SetTransform((D3DTRANSFORMSTATETYPE)256, &id); dev->SetTransform(D3DTS_VIEW, &id);
                D3DMATRIX pr = id; pr._33 = 0.5f; pr._34 = 0.0001f; pr._41 = -1.0f / W; pr._42 = 1.0f / H; dev->SetTransform(D3DTS_PROJECTION, &pr);  // counts as perspective
                std::vector<float> f; for (const Vtx& t : v) { float q[8] = { t.x, t.y, t.z, t.nx, t.ny, t.nz, t.u, t.v }; f.insert(f.end(), q, q + 8); }
                D3DLIGHT8 l = {}; l.Type = D3DLIGHT_DIRECTIONAL; l.Diffuse = { s.sun, s.sun, s.sun, 1 }; l.Direction = { -c[4][0], -c[4][1], -c[4][2] };
                D3DMATERIAL8 mt = {}; mt.Diffuse = mt.Ambient = { 1, 1, 1, 1 }; dev->SetLight(0, &l); dev->LightEnable(0, TRUE); dev->SetMaterial(&mt);
                DWORD am = (DWORD)(s.amb * 255); dev->SetRenderState(D3DRS_AMBIENT, 0xFF000000 | am * 0x10101); dev->SetRenderState(D3DRS_LIGHTING, TRUE);
                dev->SetPixelShader(0); dev->SetTexture(1, 0); dev->SetTexture(0, zone); dev->SetVertexShader(D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_TEX1);
                dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1); dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE); dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_TEXTURE);
                dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
                if (s.extra & 1024) {  // as the game draws characters: three streams it writes every frame, alpha test, texture twice over, then the tint
                    static DWORD sh; static IDirect3DVertexBuffer8* vb[3]; const UINT st[3] = { 12, 12, 8 }, at[3] = { 0, 3, 6 }; UINT nv = (UINT)v.size();
                    const DWORD dc[] = { 0x20000000, 0x40020000, 0x20000001, 0x40020003, 0x20000002, 0x40010007, 0xFFFFFFFF };
                    if (!sh) { printf("character declaration: %08lx\n", dev->CreateVertexShader(dc, 0, &sh, 0)); for (int k = 0; k < 3; k++) dev->CreateVertexBuffer(nv * st[k], D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &vb[k]); }
                    for (int k = 0; k < 3; k++) { BYTE* d = 0; vb[k]->Lock(0, 0, &d, D3DLOCK_DISCARD); for (UINT i = 0; i < nv; i++) memcpy(d + i * st[k], &f[i * 8 + at[k]], st[k]); vb[k]->Unlock(); dev->SetStreamSource(k, vb[k], st[k]); }
                    dev->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE); dev->SetRenderState(D3DRS_ALPHAREF, 0); dev->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL); dev->SetRenderState(D3DRS_NORMALIZENORMALS, TRUE); dev->SetRenderState(D3DRS_TEXTUREFACTOR, 0x80808080);
                    const DWORD ss[2][6] = { { D3DTOP_MODULATE2X, D3DTA_TEXTURE, D3DTA_CURRENT, D3DTOP_MODULATE2X, D3DTA_TEXTURE, D3DTA_CURRENT }, { D3DTOP_MODULATE2X, D3DTA_CURRENT, D3DTA_TFACTOR, D3DTOP_MODULATE4X, D3DTA_CURRENT, D3DTA_TFACTOR } };
                    for (DWORD k = 0; k < 2; k++) for (DWORD i = 0; i < 6; i++) dev->SetTextureStageState(k, (D3DTEXTURESTAGESTATETYPE)(1 + i), ss[k][i]);
                    dev->SetTextureStageState(2, D3DTSS_COLOROP, D3DTOP_DISABLE); dev->SetVertexShader(sh); dev->DrawPrimitive(D3DPT_TRIANGLELIST, 0, nv / 3);
                    dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE); dev->SetRenderState(D3DRS_NORMALIZENORMALS, FALSE);
                } else
                dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, (UINT)v.size() / 3, f.data(), 32);
            } else if (s.extra & 8) {
                if (!sb) { dev->SetTexture(0, base); dev->SetTexture(1, nrm[s.map]); dev->SetVertexShader(vsh); dev->SetPixelShader(psh); dev->SetVertexShaderConstant(0, c, 19); dev->CreateStateBlock(D3DSBT_ALL, &sb); }
                dev->SetTexture(1, nrm[2]); dev->SetPixelShader(0); dev->SetVertexShader(D3DFVF_XYZ); float z[19][4] = {}; dev->SetVertexShaderConstant(0, z, 19); dev->ApplyStateBlock(sb);
            } else if (s.extra & 64) {
                static DWORD own; dev->SetTexture(0, base); dev->SetTexture(1, nrm[s.map]); dev->SetVertexShader(vsh); dev->SetPixelShader(psh); dev->SetVertexShaderConstant(0, c, 19);
                dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, (UINT)v.size() / 3, v.data(), sizeof(Vtx)); if (!own) dev->CreateStateBlock(D3DSBT_ALL, &own);
                dev->SetTexture(1, nrm[2]); dev->SetPixelShader(0); dev->SetVertexShader(D3DFVF_XYZ); float z[19][4] = {}; dev->SetVertexShaderConstant(0, z, 19);
                dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, v.data(), sizeof(Vtx)); dev->Clear(0, 0, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000, 1, 0); dev->ApplyStateBlock(own);
            } else { dev->SetTexture(0, base); dev->SetTexture(1, nrm[s.map]); dev->SetVertexShader(vsh); dev->SetPixelShader(psh); dev->SetVertexShaderConstant(0, c, 19); }
            if (!ext) dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, (UINT)v.size() / 3, v.data(), sizeof(Vtx));
            dev->EndScene();
            bool lastf = f >= 2 && GetTickCount() - t0 >= wait;
            IDirect3DSurface8* bb = 0;
            if (lastf && SUCCEEDED(dev->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
                if (SUCCEEDED(bb->LockRect(&lr, 0, D3DLOCK_READONLY))) { for (int y = 0; y < H; y++) memcpy(&px[y * W], (BYTE*)lr.pBits + y * lr.Pitch, W * 4); bb->UnlockRect(); }
                bb->Release(); std::string p = std::string(argv[2]) + "\\" + s.name + ".raw"; FILE* o; if (!fopen_s(&o, p.c_str(), "wb")) { fwrite(px.data(), 4, px.size(), o); fclose(o); }
            }
            dev->Present(0, 0, 0, 0); f++;
            if (lastf) break;
        } while (true);
    }
    if (const char* all = getenv("RT_ALL")) {  // every dumped normal map once, for the log's matches
        WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA((std::string(all) + "\\s1_*_f861165636_*").c_str(), &fd); std::vector<IDirect3DTexture8*> keep;
        if (h != INVALID_HANDLE_VALUE) do {
            int tw = 0, th = 0; sscanf_s(fd.cFileName, "s1_%*8c_%dx%d", &tw, &th); FILE* f; if (tw < 8 || fopen_s(&f, (std::string(all) + "\\" + fd.cFileName).c_str(), "rb")) continue;
            std::vector<BYTE> d(tw * th); fread(d.data(), 1, d.size(), f); fclose(f); IDirect3DTexture8* t = 0; dev->CreateTexture(tw, th, 1, 0, D3DFMT_DXT3, D3DPOOL_MANAGED, &t); if (!t) continue;
            t->LockRect(0, &lr, 0, 0); for (int y = 0; y < th / 4; y++) memcpy((BYTE*)lr.pBits + y * lr.Pitch, &d[y * tw * 4], tw * 4); t->UnlockRect(0); keep.push_back(t);
        } while (FindNextFileA(h, &fd));
        float c0[4] = { 0, 0, -1, 0 };
        Vtx q[3] = {}; q[0].x = -1; q[1].x = 1; q[2].y = 1; for (Vtx& t : q) { t.z = .5f; t.nz = -1; t.tx = 1; }
        for (DWORD t0 = GetTickCount(); GetTickCount() - t0 < 16000;) {
            dev->BeginScene(); dev->SetRenderState(D3DRS_LIGHTING, FALSE); dev->SetVertexShader(vsh); dev->SetPixelShader(psh); dev->SetTexture(0, base);
            for (auto t : keep) { dev->SetTexture(1, t); dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, q, sizeof(Vtx)); }
            dev->EndScene(); dev->Present(0, 0, 0, 0);
        }
        printf("%u dumped maps drawn\n", (unsigned)keep.size());
        {   // CPU time to submit normal-mapped draws, best of 5 batches
            LARGE_INTEGER q0, q1, qf; QueryPerformanceFrequency(&qf); double best = 1e9;
            for (int b = 0; b < 60 && keep.size(); b++) {
                dev->BeginScene(); QueryPerformanceCounter(&q0);
                for (int k = 0; k < 1000; k++) { c0[3] = (float)k; dev->SetVertexShaderConstant(4, c0, 1); dev->SetTexture(1, keep[k % keep.size()]); dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, q, sizeof(Vtx)); }
                QueryPerformanceCounter(&q1); dev->EndScene(); dev->Present(0, 0, 0, 0);
                double us = (q1.QuadPart - q0.QuadPart) * 1e3 / qf.QuadPart; if (us < best) best = us;
            }
            printf("CPU per normal-mapped draw: %.2f us\n", best);
        }
    }
    printf("%u scenes\n", (unsigned)S.size());
    return 0;
}
