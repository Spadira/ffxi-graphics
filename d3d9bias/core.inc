// Plumbing the other modules lean on: the vtable slots we hook, typedefs for the original D3D9 methods,
// the saved originals (o_*), the log, and two tiny helpers. Also the forward declarations of functions
// that live in later modules but get called earlier: everything is one translation unit (d3d9bias.cpp
// includes the modules in order), so a call has to see a declaration first.

enum { RS_SLOPESCALEDEPTHBIAS = 175, RS_DEPTHBIAS = 195 };
enum { IDX_SETTEXTURESTAGESTATE = 67 };
enum { IDX_CREATEVS = 91, IDX_SETVS = 92, IDX_SETVSCONSTF = 94,
       IDX_CREATEPS = 106, IDX_SETPS = 107, IDX_SETPSCONSTF = 109 };
enum { IDX_PRESENT = 17, IDX_SETTRANSFORM = 44, IDX_LIGHTENABLE = 53 };
enum { IDX_CREATEDEVICE = 16, IDX_SETVIEWPORT = 47, IDX_SETLIGHT = 51, IDX_SETRENDERSTATE = 57, IDX_SETTEXTURE = 65,
       IDX_DRAW = 81, IDX_DRAWINDEXED = 82, IDX_DRAWUP = 83, IDX_DRAWINDEXEDUP = 84 };

// DXVK maps one D3D8 ZBIAS unit to this D3D9 DEPTHBIAS (seen in game: ZBIAS 8 -> -0.000122072).
static const float ZBIAS_UNIT = -1.0f / 65535.0f;

struct Viewport { DWORD X, Y, Width, Height; float MinZ, MaxZ; };

typedef void* (WINAPI* Create9_t)(UINT);
typedef HRESULT(STDMETHODCALLTYPE* CreateDevice_t)(void*, UINT, UINT, HWND, DWORD, void*, void**);
typedef HRESULT(STDMETHODCALLTYPE* SetRS_t)(void*, UINT, DWORD);
typedef HRESULT(STDMETHODCALLTYPE* SetVP_t)(void*, const Viewport*);
typedef HRESULT(STDMETHODCALLTYPE* CreateShader_t)(void*, const DWORD*, void**);
typedef HRESULT(STDMETHODCALLTYPE* SetShader_t)(void*, void*);
typedef HRESULT(STDMETHODCALLTYPE* SetConstF_t)(void*, UINT, const float*, UINT);
typedef HRESULT(STDMETHODCALLTYPE* SetTSS_t)(void*, DWORD, D3DTEXTURESTAGESTATETYPE, DWORD);
typedef HRESULT(STDMETHODCALLTYPE* SetLight_t)(void*, DWORD, const D3DLIGHT9*);
typedef HRESULT(STDMETHODCALLTYPE* SetTex_t)(void*, DWORD, IDirect3DBaseTexture9*);
typedef HRESULT(STDMETHODCALLTYPE* Draw_t)(void*, D3DPRIMITIVETYPE, UINT, UINT);
typedef HRESULT(STDMETHODCALLTYPE* DrawIdx_t)(void*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
typedef HRESULT(STDMETHODCALLTYPE* DrawUP_t)(void*, D3DPRIMITIVETYPE, UINT, const void*, UINT);
typedef HRESULT(STDMETHODCALLTYPE* DrawIdxUP_t)(void*, D3DPRIMITIVETYPE, UINT, UINT, UINT, const void*, D3DFORMAT, const void*, UINT);

// The module itself: where it lives, which D3D9 it forwards to, and the log.
static HMODULE g_real;
static char g_dir[MAX_PATH];
static char g_backend[64] = "real_d3d9.dll";  // the D3D9 this add-on passes calls on to, in g_dir
static FILE* g_log;
// The original D3D9 methods, saved when their vtable slots were patched. Our own drawing calls these
// directly so it never re-enters the hooks.
static CreateDevice_t o_CreateDevice;
static SetRS_t o_SetRS;
static SetVP_t o_SetVP;
static SetTex_t o_SetTex;
static SetLight_t o_SetLight;
static SetTSS_t o_SetTSS;
static CreateShader_t o_CreateVS, o_CreatePS;
static SetShader_t o_SetVS, o_SetPS;
static SetConstF_t o_SetVSConstF, o_SetPSConstF;
static Draw_t o_Draw;
static DrawIdx_t o_DrawIdx;
static DrawUP_t o_DrawUP;
static DrawIdxUP_t o_DrawIdxUP;
typedef HRESULT(STDMETHODCALLTYPE* Present_t)(void*, const RECT*, const RECT*, HWND, const RGNDATA*);
typedef HRESULT(STDMETHODCALLTYPE* SetTransform_t)(void*, D3DTRANSFORMSTATETYPE, const D3DMATRIX*);
typedef HRESULT(STDMETHODCALLTYPE* LightEnable_t)(void*, DWORD, BOOL);
static Present_t o_Present;
static SetTransform_t o_SetTransform;
static LightEnable_t o_LightEnable;

// Depth test / readable depth (depth.inc) and the AO / post restores go through these.
enum { IDX_RESET = 16, IDX_SETDS = 39, IDX_GETDS = 40, IDX_CLEAR = 43 };
typedef HRESULT(STDMETHODCALLTYPE* Clear_t)(void*, DWORD, const D3DRECT*, DWORD, D3DCOLOR, float, DWORD);
static Clear_t o_Clear;
typedef HRESULT(STDMETHODCALLTYPE* Reset_t)(void*, D3DPRESENT_PARAMETERS*);
typedef HRESULT(STDMETHODCALLTYPE* SetDS_t)(void*, IDirect3DSurface9*);
typedef HRESULT(STDMETHODCALLTYPE* GetDS_t)(void*, IDirect3DSurface9**);
static Reset_t o_Reset;
static SetDS_t o_SetDS;
static GetDS_t o_GetDS;
// IDirect3DDevice9::SetSamplerState (both D3D8 front ends turn the mip stage states into it).
typedef HRESULT(STDMETHODCALLTYPE* SetSS_t)(void*, DWORD, D3DSAMPLERSTATETYPE, DWORD);
static SetSS_t o_SetSS;

// Timestamped log line. Flushed every time: when the game dies we want the last line, and the log is
// not written per draw (anything that could be is rate-limited by its caller).
static void logf(const char* fmt, ...) {
    if (!g_log) return;
    SYSTEMTIME t; GetLocalTime(&t);
    fprintf(g_log, "[%02d:%02d:%02d.%03d] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list a; va_start(a, fmt); vfprintf(g_log, fmt, a); va_end(a);
    fputc('\n', g_log); fflush(g_log);
}

// Swaps one vtable slot. The vtables live in read-only memory, hence the protection dance.
static void patch(void** slot, void* fn) {
    DWORD old;
    VirtualProtect(slot, sizeof(void*), PAGE_EXECUTE_READWRITE, &old);
    *slot = fn;
    VirtualProtect(slot, sizeof(void*), old, &old);
}

// D3D9 render states carry floats as raw DWORD bits.
static DWORD asDword(float f) { DWORD d; memcpy(&d, &f, 4); return d; }

// Defined in later modules.
static void resendLights(void* dev);
static void resendBump(void* dev);
static void windowTitle(char* out, size_t n);  // below
static void countShaderDraw();
static void parseGlow();
static void glowSeeDraw();
static void shareLamps(void* dev);
static void perPixelDraw(void* dev);
static void resyncFromDevice(void* dev);
static void mfCountDraw();  // [Mips] Sharpen / FoliageSharpen draw counter
static void ffInputsFromFVF(DWORD fvf);
static void ffInputsFromDecl(void* decl);
static D3DLIGHT9 softenedLight(const D3DLIGHT9& l);
static bool gfBefore(void* dev);  // glowfix.inc: true = skip the draw
static void gfAfter(void* dev);
static void glDraw(void* dev, UINT prims, bool skip);  // glowlog.inc
static void glSetRT(UINT w, UINT h, bool back);
static void glClear(DWORD flags, D3DCOLOR c);
static void glStretch(IDirect3DSurface9* s, IDirect3DSurface9* d);
static void glPresent(IDirect3DDevice9* dev);
static void rbsNote(UINT prims, const void* v, UINT stride);  // rbshot.inc
static void rbsPresent(IDirect3DDevice9* d);
static void gfRelease();
static void fsRelease();  // glowlog.inc
static void flCreatedTex(UINT w, UINT h, DWORD usage, D3DFORMAT f, void* tex);  // framelog.inc
static void dupBufWritten(void* buf);  // dedupe.inc
static void mfBindSampler(void* dev, DWORD stage, IDirect3DBaseTexture9* tex);
static void mfResendAll(void* dev);
static void mfSamplerReset();
extern "C" void __cdecl sbFlushC(int why);
static void gfInstall(); static void gfFrame(); static LONG gfBackgroundLimit();  // gamefix.inc  // shadowbatch.inc: draws a waiting shadow batch
static void aoSetProj(const D3DMATRIX* m);  // ao.inc
static void resendBumpPS(void* dev);
static void sunFromLight(const D3DLIGHT9* l);  // ao.inc
