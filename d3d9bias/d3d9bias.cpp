// d3d9bias: the add-on half of the ffxichain d3d8.dll. It sits between d3d8to9 (or DXVK's own D3D8 front
// end) and the real D3D9 backend (dgVoodoo or DXVK), hooks the device's vtable, and fixes or improves what
// FFXI draws: depth bias and z-fight rules, softer / shared / per-pixel lights, readable depth for AO, TAA,
// SMAA and post, mip fixes for cut-out textures, asynchronous readback of the game's visibility tests, an
// own DXGI presenter and frame limiter, and plenty of diagnostics. Built standalone (as d3d9.dll in front
// of real_d3d9.dll) or, normally, merged into the loader's d3d8.dll (FFXICHAIN_MERGED).
//
// One translation unit: this file includes the modules below in dependency order, and each module says
// at the top what it owns. Settings are read live from ffxigraphics.ini by the settings thread.
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <share.h>
#include <intrin.h>
#include <string.h>
#include <map>
#include <deque>
#include <set>
#include <array>
#include <unordered_map>
#include <unordered_set>
#include <deque>
#include <vector>
#include <string>
#include <algorithm>
#include <math.h>
#ifndef FFXICHAIN_MERGED
#include "fwd.h"
#endif
#include "renderdoc_app.h"
#include "bump_ps.h"
#include "bumppp_vs.h"
#include "bumppp_ps.h"
#include "relief_vs.h"
#include "relief_ps.h"
#include "depthview_ps.h"

#include "core.inc"          // hooked vtable slots, originals, log, forward declarations
#include "state.inc"         // shared state by feature (+ zonelamps.h)
#include "mathutil.inc"      // 4x4 helpers
#include "shaderlamps.inc"   // lamps for FFXI's lit vertex shaders
#include "config.inc"        // ini and control-file paths
#include "texid.inc"         // texture content ids
#include "bumpsrc.inc"       // [Debug] BumpSource: where the normal-map pass's stage-1 texture comes from
#include "rules.inc"         // per-mesh depth rules and debug listings
#include "ffstate.inc"       // mirrored fixed-function state
#include "ffpp.inc"          // per-pixel fixed-function lighting
#include "perf.inc"          // performance probe, texture inventory, mip checks / fixes
#include "dedupe.inc"        // readback dedupe
#include "dxgipresent.inc"   // own DXGI presenter and frame limiter
#include "framelog.inc"      // frame log, render-target tracking
#include "taa.inc"           // TAA jitter and camera
#include "shadows.inc"       // [Shadows] DrawLast
#include "rbsig.inc"         // readback test signature and listing
#include "glowlamps.inc"     // [Glow] and zone lamp pool
#include "draw.inc"          // beforeDraw / afterDraw and the draw hooks
#include "statehooks.inc"    // textures, viewport, render states (depth bias), transforms
#include "lights.inc"        // light softening, sharing, memory
#include "ao.inc"            // AO and screen-space sun shadows
#include "fg.inc"            // frame generation (dormant unless [FrameGen] Enable = 1)
#include "fgmv.inc"          // frame generation's model motion vectors
#include "post.inc"          // bloom, SMAA, TAA resolve, grade
#include "depth.inc"         // readable depth, clears, depth view
#include "texstage.inc"      // texture stages, samplers, mip filter / sharpen
#include "glowfix.inc"       // the game's glow passes
#include "glowlog.inc"       // glow log
#include "rbshot.inc"        // readback screenshots
#include "shaders.inc"       // game shader logging and binds
#include "relief.inc"        // [Bump] Relief / Extend: relief from the game's height maps, lit the right way round
#include "nmap.inc"          // ground normal maps (off)
#include "perpixel.inc"      // per-draw shader choice
#include "stateblocks.inc"   // state block resync
#include "trace.inc"         // call trace
#include "shadowbatch.inc"   // [Shadows] Batch: shadow pieces drawn as one
#include "readback.inc"      // asynchronous render-target readback
#include "device.inc"        // CreateDevice, Reset, Present, entry point
#include "gamefix.inc"       // fixes to the game itself ([Fixes]), background frame limit
#pragma comment(lib, "winmm.lib")
#ifdef FFXICHAIN_MERGED
#include "squarescene.inc"   // square scene resolution (registry hook)
#endif
#include "profile.inc"       // sampling profiler
#include "settings.inc"      // the settings thread

// Startup: environment from the loader, the start-only ini switches, the log, the backend, zone lamps
// and the settings thread.
#ifdef FFXICHAIN_MERGED
// Merged build: the ffxichain loader in the same DLL calls this once dgVoodoo is unpacked to dir
// (which ends with a backslash).
extern "C" void addon_attach(const char* dir, const char* backend) {
    {
        strcpy_s(g_dir, dir);
        strcpy_s(g_backend, backend);
#else
BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        GetModuleFileNameA(inst, g_dir, MAX_PATH);
        char* slash = strrchr(g_dir, '\\'); if (slash) slash[1] = 0;
#endif
        DWORD n = GetEnvironmentVariableA("FFXICHAIN_CONTROL", g_ctl, MAX_PATH - 2);
        if (n == 0 || n >= MAX_PATH - 2) g_ctl[0] = 0;
        else if (g_ctl[n - 1] != '\\') { g_ctl[n] = '\\'; g_ctl[n + 1] = 0; }
        n = GetEnvironmentVariableA("FFXICHAIN_INI", g_ini, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) g_ini[0] = 0;
        g_logRenderStates = g_ini[0] && GetPrivateProfileIntA("Debug", "LogRenderStates", 0, g_ini) != 0;
        g_depthTest = g_ini[0] && GetPrivateProfileIntA("Debug", "DepthTest", 0, g_ini) != 0;
        g_aoOn = g_ini[0] && GetPrivateProfileIntA("AO", "Enabled", 0, g_ini) != 0;
        g_aoDumpAt = g_ini[0] ? GetPrivateProfileIntA("AO", "DumpFrame", 0, g_ini) : 0;
        if (g_aoOn) g_depthTest = true;  // AO reads the swapped-in depth texture
        if (fgWanted()) g_depthTest = true;  // so does frame generation
        // a second game instance logs to d3d9bias_<pid>.log instead of interleaving with the first
        char path[MAX_PATH]; sprintf_s(path, "%sd3d9bias.log", g_dir);
        g_log = _fsopen(path, "w", _SH_DENYWR);  // held for writing: another instance cannot take it over
        if (!g_log) { sprintf_s(path, "%sd3d9bias_%lu.log", g_dir, GetCurrentProcessId()); g_log = _fsopen(path, "w", _SH_DENYWR); }
        sprintf_s(path, "%s%s", g_dir, g_backend);
        g_real = LoadLibraryA(path);
        logf("d3d9bias loaded, real d3d9: %s -> %p", path, g_real);
#ifdef FFXICHAIN_MERGED
        if (g_squareNote[0]) logf("%s", g_squareNote);
#endif
        { char zp[MAX_PATH]; controlPath(zp, "ffxi_zonelights.txt"); if (zlLoad(zp)) zlHookFiles(); }
        CloseHandle(CreateThread(0, 0, settingsThread, 0, 0, 0));
    }
#ifndef FFXICHAIN_MERGED
    return TRUE;
#endif
}

#ifndef FFXICHAIN_MERGED
// ffxichain points the atom0s proxy's kernel32 imports at this DLL. The proxy reads d3d8.ini from
// the folder of GetModuleFileNameA(NULL), the game exe; answer with the caller's own file instead,
// so it finds the ini extracted next to it.
extern "C" DWORD WINAPI chain_GetModuleFileNameA(HMODULE module, LPSTR name, DWORD size) {
    if (!module)
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            (LPCSTR)_ReturnAddress(), &module);
    return GetModuleFileNameA(module, name, size);
}
#endif
