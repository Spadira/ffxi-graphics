// ffxichain (merged build): one d3d8.dll holding the D3D8 -> D3D9 converter (crosire's d3d8to9,
// built with FFXICHAIN) and the bias/light add-on, plus dgVoodoo and DXVK as embedded resources.
//
//   game D3D8 -> d3d8to9 -> add-on hooks -> dgVoodoo or DXVK D3D9   (converter and add-on in this DLL)
//
// On the game's first Direct3DCreate8 call, the backend picked by [Chain] Backend is written to
// %LOCALAPPDATA%\FFXIChain\<build id>\ (real_d3d9.dll + dgVoodoo.conf, or dxvk_d3d9.dll +
// dxvk.conf) and the add-on is started; d3d8to9's Direct3DCreate9 call then lands in the add-on,
// which loads the backend.
//
// ffxigraphics.ini (written with the built-in defaults if missing) holds every setting:
//   [Chain] Backend               dgvoodoo or dxvk (read at start)
//   [Bias] [Lights] [Rules] ...   read live by the add-on (FFXICHAIN_INI points it at the file)
//   [dgVoodoo] [dgVoodoo.<sect>]  written out as dgVoodoo.conf at each start
//   [DXVK]                        written out as dxvk.conf at each start
//   [Proxy.*]                     unused (left over from the atom0s proxy)
// FFXICHAIN_CONTROL points the add-on's debug trigger files (d3d9_list.txt etc.) at this folder.
// FFXICHAIN_NOBOX (set by the test scripts) prints start-up failures instead of showing a message box.
// Built by build.ps1 (payload_id.h = CHAIN_ID, the build id; merged.rc embeds the backends and default ini).
#include <windows.h>
#include <shlobj.h>
#include <stdio.h>
#include <string>
#ifndef CHAIN_ID  // the share build passes its id on the command line
#include "payload_id.h"
#endif

static const char kIniName[] = "ffxigraphics.ini";
enum { RES_DGVOODOO = 104, RES_DXVK = 105, RES_DXVK8 = 106, RES_DEFAULT_INI = 109 };  // RCDATA ids in merged.rc
static bool g_dxvk8;              // DXVK's D3D8 front end in use ([Chain] D3D8)
static char g_cacheDir[MAX_PATH];  // %LOCALAPPDATA%\\FFXIChain\\<build id>\\

static HMODULE g_self;
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;

extern "C" void addon_attach(const char* dir, const char* backend);  // the add-on (d3d9bias.cpp): start it on that backend

// Start-up failed: say so (debug output and a message box, or stdout with FFXICHAIN_NOBOX). The game then
// carries on, usually without a working renderer.
static void fail(const char* what, const char* detail) {
    DWORD err = GetLastError();
    char msg[700];
    sprintf_s(msg, "FFXIChain could not start the renderer.\n\n%s\n%s\n\nWindows error %lu", what, detail, err);
    OutputDebugStringA(msg);
    if (GetEnvironmentVariableA("FFXICHAIN_NOBOX", 0, 0)) printf("%s\n", msg);
    else MessageBoxA(0, msg, "FFXIChain", MB_ICONERROR);
}

// An embedded RCDATA resource of this DLL as bytes; empty if missing.
static std::string resource(int id) {
    HRSRC r = FindResourceA(g_self, MAKEINTRESOURCEA(id), MAKEINTRESOURCEA(10));  // RT_RCDATA
    HGLOBAL h = r ? LoadResource(g_self, r) : 0;
    const char* data = h ? (const char*)LockResource(h) : 0;
    return data ? std::string(data, SizeofResource(g_self, r)) : std::string();
}

// Whole file into out. Shares writes, so a file another game instance holds open can still be read.
static bool readFile(const char* path, std::string& out) {
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD size = GetFileSize(f, 0), got = 0;
    out.resize(size);
    BOOL ok = ReadFile(f, &out[0], size, &got, 0) && got == size;
    CloseHandle(f);
    return ok != 0;
}

// Writes data to path unless the file already holds exactly that (another game instance may have
// it loaded), going through a temp file so a reader never sees half a file.
static bool writeFile(const char* path, const std::string& data) {
    std::string current;
    if (readFile(path, current) && current == data) return true;
    char tmp[MAX_PATH]; sprintf_s(tmp, "%s.%lu.tmp", path, GetCurrentProcessId());
    HANDLE f = CreateFileA(tmp, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(f, data.data(), (DWORD)data.size(), &written, 0) && written == data.size();
    CloseHandle(f);
    if (ok && MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) return true;
    DeleteFileA(tmp);
    return readFile(path, current) && current == data;  // a loaded DLL can't be replaced; same bytes is fine
}

// Collects the lines of every [prefix] / [prefix.Name] section of ini into one file, renaming
// [prefix.Name] back to [Name]; lines of the bare [prefix] section come first, with no header.
static std::string split(const std::string& ini, const char* prefix) {
    std::string top, rest, header = std::string("[") + prefix;
    int mode = 0;  // 0 = other section, 1 = [prefix], 2 = [prefix.Name]
    size_t pos = 0;
    while (pos < ini.size()) {
        size_t end = ini.find('\n', pos);
        if (end == std::string::npos) end = ini.size();
        std::string line = ini.substr(pos, end - pos);
        pos = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t a = line.find_first_not_of(" \t"), b = line.find_last_not_of(" \t");
        if (a != std::string::npos && line[a] == '[' && line[b] == ']') {
            std::string name = line.substr(a, b - a + 1);
            if (_stricmp(name.c_str(), (header + "]").c_str()) == 0) { mode = 1; continue; }
            if (name.size() > header.size() + 1 && _strnicmp(name.c_str(), (header + ".").c_str(), header.size() + 1) == 0) {
                mode = 2;
                rest += "[" + name.substr(header.size() + 1) + "\r\n";
                continue;
            }
            mode = 0;
            continue;
        }
        if (mode == 1) top += line + "\r\n";
        else if (mode == 2) rest += line + "\r\n";
    }
    return top + rest;
}

// dxvk.conf comments start with '#', the ini's with ';'.
static std::string hashComments(std::string text) {
    for (size_t pos = 0; pos < text.size(); pos = text.find('\n', pos) + 1) {
        size_t a = text.find_first_not_of(" \t", pos);
        if (a != std::string::npos && text[a] == ';') text[a] = '#';
        if (text.find('\n', pos) == std::string::npos) break;
    }
    return text;
}

// Runs once, on the game's first Direct3DCreate8 (through ffxichain_init): settings, backend files, add-on start.
// Always returns TRUE: a failure is reported by fail() and the game carries on.
static BOOL CALLBACK init(PINIT_ONCE, PVOID, PVOID*) {
    char dir[MAX_PATH];
    if (FAILED(SHGetFolderPathA(0, CSIDL_LOCAL_APPDATA, 0, 0, dir))) { fail("No local app data folder.", ""); return TRUE; }
    strcat_s(dir, "\\FFXIChain\\" CHAIN_ID);  // one folder per build, so two installed builds never share files
    SHCreateDirectoryExA(0, dir, 0);

    // Settings: the game folder's ffxigraphics.ini, created from the built-in defaults if missing.
    char ini[MAX_PATH];
    GetModuleFileNameA(g_self, ini, MAX_PATH);
    if (char* slash = strrchr(ini, '\\')) slash[1] = 0;
    SetEnvironmentVariableA("FFXICHAIN_CONTROL", ini);
    strcat_s(ini, kIniName);
    std::string settings;
    if (!readFile(ini, settings)) {
        settings = resource(RES_DEFAULT_INI);
        if (!writeFile(ini, settings)) fail("Could not write the default settings to:", ini);
    }
    SetEnvironmentVariableA("FFXICHAIN_INI", ini);

    // [Chain] Backend (read at start): dgvoodoo (default) or dxvk.
#ifdef FFXICHAIN_NO_DGVOODOO
    // The share build carries no dgVoodoo (it may not be passed on), so DXVK whatever the ini says.
    bool dxvk = true;
#else
    char backend[32];
    GetPrivateProfileStringA("Chain", "Backend", "dgvoodoo", backend, sizeof(backend), ini);
    bool dxvk = _stricmp(backend, "dxvk") == 0;
#endif
    // [Chain] D3D8 (read at start, DXVK only): dxvk (default) = DXVK's own D3D8 front end, d3d8to9 = the
    // converter built into this DLL. DXVK's d3d8.dll imports Direct3DCreate9 from "d3d9.dll", so its d3d9 is
    // unpacked under that name: the import then binds to the copy the add-on already loaded.
    char front[32];
    GetPrivateProfileStringA("Chain", "D3D8", "dxvk", front, sizeof(front), ini);
    g_dxvk8 = dxvk && _stricmp(front, "d3d8to9") != 0;
    // backend DLL, its config (from the ini), and DXVK's d3d8 when that front end is used; files[0] is the D3D9
    // the add-on loads
    struct { const char* name; std::string data; } files[] = {
        { dxvk ? (g_dxvk8 ? "d3d9.dll" : "dxvk_d3d9.dll") : "real_d3d9.dll", resource(dxvk ? RES_DXVK : RES_DGVOODOO) },
        { dxvk ? "dxvk.conf" : "dgVoodoo.conf", dxvk ? hashComments(split(settings, "DXVK")) + "\r\n" : split(settings, "dgVoodoo") },
        { g_dxvk8 ? "dxvk_d3d8.dll" : 0, g_dxvk8 ? resource(RES_DXVK8) : std::string() },
    };
    char path[MAX_PATH];
    for (auto& f : files) {
        if (!f.name) continue;
        sprintf_s(path, "%s\\%s", dir, f.name);
        if (f.data.empty() || !writeFile(path, f.data)) { fail("Could not write:", path); return TRUE; }
    }
    if (dxvk) {
        // DXVK reads its settings and writes its log where these point, instead of the game folder.
        sprintf_s(path, "%s\\dxvk.conf", dir);
        SetEnvironmentVariableA("DXVK_CONFIG_FILE", path);
        SetEnvironmentVariableA("DXVK_LOG_PATH", dir);
    }

    strcat_s(dir, "\\");
    strcpy_s(g_cacheDir, dir);
    addon_attach(dir, files[0].name);
    return TRUE;
}

// DXVK's D3D8 front end: loaded from the cache folder, its one outside import (d3d9.dll!Direct3DCreate9)
// pointed at the add-on's Direct3DCreate9, which hooks the D3D9 interface and device as for d3d8to9. Null
// (and d3d8to9 is used) if anything fails.
extern "C" void* WINAPI Direct3DCreate9(UINT sdk);  // the add-on (d3d9bias.cpp)
extern "C" void ffxichainLog(const char* msg);       // the add-on's log
typedef void* (WINAPI* Create8_t)(UINT);
static Create8_t loadDxvk8() {
    char path[MAX_PATH], msg[MAX_PATH + 96];
    sprintf_s(path, "%sdxvk_d3d8.dll", g_cacheDir);
    HMODULE m = LoadLibraryExA(path, 0, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) { sprintf_s(msg, "D3D8 front end: could not load %s (%lu); using d3d8to9", path, GetLastError()); ffxichainLog(msg); return 0; }
    BYTE* base = (BYTE*)m;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dirEntry = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    bool patched = false;
    for (IMAGE_IMPORT_DESCRIPTOR* d = (IMAGE_IMPORT_DESCRIPTOR*)(base + dirEntry.VirtualAddress); dirEntry.VirtualAddress && d->Name; d++) {
        if (_stricmp((const char*)(base + d->Name), "d3d9.dll")) continue;
        IMAGE_THUNK_DATA* names = (IMAGE_THUNK_DATA*)(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        IMAGE_THUNK_DATA* slots = (IMAGE_THUNK_DATA*)(base + d->FirstThunk);
        for (; names->u1.AddressOfData; names++, slots++) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            if (strcmp((const char*)((IMAGE_IMPORT_BY_NAME*)(base + names->u1.AddressOfData))->Name, "Direct3DCreate9")) continue;
            DWORD old;
            VirtualProtect(&slots->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
            slots->u1.Function = (DWORD)(uintptr_t)&Direct3DCreate9;
            VirtualProtect(&slots->u1.Function, sizeof(void*), old, &old);
            patched = true;
        }
    }
    Create8_t create = (Create8_t)GetProcAddress(m, "Direct3DCreate8");
    if (!patched || !create) { ffxichainLog("D3D8 front end: DXVK's d3d8 import of Direct3DCreate9 not found; using d3d8to9"); return 0; }
    ffxichainLog("D3D8 front end: DXVK d3d8 (its Direct3DCreate9 import goes through the add-on)");
    return create;
}

extern "C" void* WINAPI d3d8to9_Direct3DCreate8(UINT sdk);
extern "C" void ffxichain_init();
// Where the exported stub lands: start the chain, then hand the call to DXVK's d3d8 ([Chain] D3D8 = dxvk) or to
// the built-in converter. DXVK's d3d8 is loaded once; if that fails, d3d8to9 is used from then on.
extern "C" void* WINAPI chain_create8(UINT sdk) {
    ffxichain_init();
    if (g_dxvk8) {
        static Create8_t create = loadDxvk8();
        if (create) return create(sdk);
    }
    return d3d8to9_Direct3DCreate8(sdk);
}

// Also called by d3d8to9's Direct3DCreate8 (FFXICHAIN); InitOnce makes the second call a no-op.
extern "C" void ffxichain_init() {
    InitOnceExecuteOnce(&g_once, init, 0, 0);
}

// The Direct3DCreate8 export. Windower detours it by copying its first 5 bytes into a trampoline,
// so it starts with the standard hot-patch prologue (mov edi,edi / push ebp / mov ebp,esp: 5 bytes
// that work anywhere) before jumping to the converter.
extern "C" __declspec(naked) void chain_Direct3DCreate8() {
    __asm {
        mov edi, edi
        push ebp
        mov ebp, esp
        pop ebp
        jmp chain_create8
    }
}

// d3d8.dll export the converter doesn't implement; the game never relies on it.
extern "C" void WINAPI Direct3D8EnableMaximizedWindowedModeShim(UINT) {}

extern "C" void ffxichainSquareSceneInstall(HMODULE self);  // squarescene.inc: before FFXI reads its settings

// Nothing heavy under the loader lock: only the square-scene registry hooks, which must be in before the game
// reads its resolution settings. Everything else waits for Direct3DCreate8.
BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) { g_self = inst; DisableThreadLibraryCalls(inst); ffxichainSquareSceneInstall(inst); }
    return TRUE;
}
