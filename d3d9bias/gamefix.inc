// Fixes to the game itself and to how it runs, found from its own code at start ([Fixes] in the ini, read once):
//
// TrueBox (default 1): FFXI starts each character's screen box at (1000, 1000) .. (-1000, -1000) before widening it
//   by the character's projected corners, so past 1000 pixels a character standing wholly right of x = 1000 (or below
//   y = 1000) gets a box stretched back to 1000. The visibility test then samples that stretch, can land on nearer
//   walls only, and hides the character: no body, no name, no target. The box starts empty here instead (+- the
//   largest float), so it is the character's own at any resolution. Below 1000 pixels nothing changes.
// PadSearch (default 1): with its gamepad on and none plugged in, the game searches for one every 91 frames and
//   stands still for about a quarter of a second each time. That search only runs here when an input device was
//   plugged in or out since the last one.
// TextureMemory (default 320, MB; 0 = the game's own): FFXI keeps its textures and models in one block it takes
//   after Direct3DCreate8, 192 MB whatever the PC has, and HD texture packs fill it (the game crashes on the first
//   picture that no longer fits). Its routine sizes the block from the PC's memory, capped; the cap is raised so it
//   asks for this much, and its second try (normally a small 64 MB block) asks for the game's own 192 MB instead.
//   Only when the program can use 4 GB (large-address-aware) and that much address space is free in one piece.
// GameSpeed (default 0, live): normal game speed with smooth motion at any frame rate, 15 to uncapped. FFXI gives every
//   frame at least a 60th of a second, so above 60 fps the world runs fast, and many routines ease or count per frame.
//   TrueFPS's engine (MIT) re-times each of them; truefps\anyfps.cpp hosts it. A FrameLimit above 60 (or 0) lifts the
//   game's own 60 fps hold; its slower settings (30, 20, 15) stay. The cutscene speed-up (FastCS) still plays fast.
// ZoneGap (default 1): a crash on zone change. A new character model looks its "inte" schedule up in the zone's
//   resources, which are empty between leaving one zone and loading the next; the game's test for that jumps into
//   the lookup with an unset pointer (the model's vtable read as a resource list), where its twin routine ("inst")
//   leaves. That one jump is pointed at the function's own not-found exit (pop edi; pop esi; pop ecx; ret).
//
// All places are found by their code (FFXiMain.dll is unpacked in memory by then) and checked before anything is
// written: a pattern not found exactly once, or bytes not as expected, leaves the game as it is and the log says so.
// Idea credit: XIris (KraturLabs) found these problems; this is our own code.
//
// Also here: [Chain] BackgroundFPS (live, default 30, 0 = off), the frame limit while the game's window is not the
// one in front, and a start-up check that the game's program can use 4 GB (large-address-aware).

// One code pattern ("8B 0D ?? ..."): bytes and a mask.
struct GfPattern { BYTE b[160]; bool any[160]; size_t n; };
static GfPattern gfParse(const char* s) {
    GfPattern p = {};
    while (*s && p.n < 160) {
        while (*s == ' ') s++;
        if (!*s) break;
        if (s[0] == '?') { p.any[p.n++] = true; s += 2; continue; }
        p.b[p.n++] = (BYTE)strtoul(s, 0, 16); s += 2;
    }
    return p;
}

// Every place the pattern matches in the module's committed, readable pages (at most `room`, the count returned).
static int gfFind(HMODULE mod, const char* pattern, BYTE** out, int room) {
    GfPattern p = gfParse(pattern);
    const BYTE* base = (const BYTE*)mod;
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(base + ((const IMAGE_DOS_HEADER*)base)->e_lfanew);
    const BYTE* end = base + nt->OptionalHeader.SizeOfImage;
    int found = 0;
    for (const BYTE* at = base; at < end;) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery(at, &mi, sizeof(mi))) break;
        const BYTE* rs = (const BYTE*)mi.BaseAddress, * re = rs + mi.RegionSize;
        if (re > end) re = end;
        DWORD prot = mi.Protect & 0xFF;
        bool readable = mi.State == MEM_COMMIT && !(mi.Protect & PAGE_GUARD) &&
            (prot == PAGE_EXECUTE_READ || prot == PAGE_EXECUTE_READWRITE || prot == PAGE_READONLY || prot == PAGE_READWRITE ||
             prot == PAGE_EXECUTE_WRITECOPY || prot == PAGE_WRITECOPY);
        if (readable && (prot == PAGE_EXECUTE_READ || prot == PAGE_EXECUTE_READWRITE || prot == PAGE_EXECUTE_WRITECOPY))
            for (const BYTE* c = rs; c + p.n <= re; c++) {
                if (*c != p.b[0]) continue;
                size_t k = 1;
                while (k < p.n && (p.any[k] || c[k] == p.b[k])) k++;
                if (k == p.n) { if (found < room) out[found] = (BYTE*)c; found++; }
            }
        at = re;
    }
    return found;
}

// The FFXiMain.dll the fixes are in. Going back to PlayOnline and into the game again loads it anew in the same
// process, without them, often at the same address: the first bytes written tell a fresh copy from the fixed one.
static HMODULE g_gfGame;
static const BYTE* g_gfMark; static BYTE g_gfMarkBytes[4]; static size_t g_gfMarkLen;
static bool gfHolds(HMODULE now) {
    if (!now || now != g_gfGame) return false;
    return !g_gfMark || (!IsBadReadPtr(g_gfMark, g_gfMarkLen) && memcmp(g_gfMark, g_gfMarkBytes, g_gfMarkLen) == 0);
}

// Writes code bytes (the page made writable for the copy, its protection put back).
static bool gfWrite(void* at, const void* bytes, size_t n) {
    if (!g_gfMark) { g_gfMark = (const BYTE*)at; g_gfMarkLen = n < 4 ? n : 4; memcpy(g_gfMarkBytes, bytes, g_gfMarkLen); }
    DWORD old;
    if (!VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy(at, bytes, n);
    VirtualProtect(at, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, n);
    return true;
}

// TrueBox. The box's start: three pushes of 1000.0 (z, y, x: at +0x0F, +0x1A, +0x2F of the first block) for the
// minimum, three of -1000.0 (z, y, x: at +0x05, +0x10, +0x15 of the second) for the maximum; the second block lies
// 0xCA bytes after the first. Depth (z) keeps the game's values.
static void gfTrueBox(HMODULE game) {
    BYTE* a[2]; BYTE* b[2];
    int na = gfFind(game, "68 00 00 80 3F D9 1F D9 C3 89 86 50 09 00 00 68 00 00 7A 44 D9 9E 1C 09 00 00 68 00 00 7A 44 "
        "8D 86 F8 08 00 00 D9 96 20 09 00 00 D9 C1 8B CA 68 00 00 7A 44", a, 2);
    int nb = gfFind(game, "68 00 00 80 3F 68 00 00 7A C4 8D 86 08 09 00 00 68 00 00 7A C4 68 00 00 7A C4 50 E8", b, 2);
    if (na != 1 || nb != 1 || b[0] != a[0] + 0xCA) {
        logf("game fix TrueBox: not applied (character box code found %d / %d times, expected once each, 0xCA apart)", na, nb);
        return;
    }
    BYTE* at[4] = { a[0] + 0x1B, a[0] + 0x30, b[0] + 0x11, b[0] + 0x16 };  // the 4-byte values after each push opcode
    const DWORD want[4] = { 0x447A0000, 0x447A0000, 0xC47A0000, 0xC47A0000 }, put[4] = { 0x7F7FFFFF, 0x7F7FFFFF, 0xFF7FFFFF, 0xFF7FFFFF };
    for (int k = 0; k < 4; k++)
        if (*(const DWORD*)at[k] != want[k]) { logf("game fix TrueBox: not applied (value %d is %08lx)", k, *(const DWORD*)at[k]); return; }
    for (int k = 0; k < 4; k++)
        if (!gfWrite(at[k], &put[k], 4)) { logf("game fix TrueBox: write failed at value %d", k); return; }
    logf("game fix TrueBox: character screen boxes start empty (characters past 1000 pixels are no longer hidden)");
}

// PadSearch. In the input update: `mov al,[enabled]; test al,al; jz; mov ecx,[ebx+n]; inc ecx; mov eax,ecx;
// mov [ebx+n],ecx; cmp eax,5Ah; jle; mov ecx,ebx; mov dword [ebx+n],0; call search` (the same counter n three times).
typedef void(__fastcall* GfSearch_t)(void* input, void* unused);  // the game's thiscall search, no stack arguments
static GfSearch_t g_gfSearch;
static const BYTE* g_gfPadOn;    // the game's "gamepad on" byte
static ULONGLONG g_gfDevices;    // what was plugged in at the last search; 0 = search at the next call
static unsigned g_padSkipped, g_padSearched;
// A number that changes when an input device is plugged in or out (0 = unknown).
static ULONGLONG gfDevicesNow() {
    RAWINPUTDEVICELIST list[128]; UINT room = 128;
    UINT n = GetRawInputDeviceList(list, &room, sizeof(list[0]));
    if (n == (UINT)-1) return 0;
    ULONGLONG h = 1469598103934665603ull ^ n;
    for (UINT i = 0; i < n; i++) h = (h ^ (ULONGLONG)(UINT_PTR)list[i].hDevice ^ ((ULONGLONG)list[i].dwType << 40)) * 1099511628211ull;
    return h ? h : 1;
}
static void __fastcall gfPadHook(void* input, void*) {
    ULONGLONG now = gfDevicesNow();
    if (now && now == g_gfDevices) { g_padSkipped++; return; }
    g_gfDevices = now;
    g_padSearched++;
    g_gfSearch(input, 0);
}
static void gfPadSearch(HMODULE game) {
    BYTE* p[2];
    int n = gfFind(game, "A0 ?? ?? ?? ?? 84 C0 74 ?? 8B 8B ?? ?? 00 00 41 8B C1 89 8B ?? ?? 00 00 83 F8 5A 7E ?? 8B CB "
        "C7 83 ?? ?? 00 00 00 00 00 00 E8", p, 2);
    if (n != 1) { logf("game fix PadSearch: not applied (gamepad search found %d times, expected once)", n); return; }
    BYTE* c = p[0];
    DWORD o1 = *(DWORD*)(c + 11), o2 = *(DWORD*)(c + 20), o3 = *(DWORD*)(c + 33);
    BYTE* call = c + 41;
    BYTE* target = call + 5 + *(LONG*)(call + 1);
    if (o1 != o2 || o1 != o3 || target < (BYTE*)game) { logf("game fix PadSearch: not applied (operands differ)"); return; }
    g_gfSearch = (GfSearch_t)target;
    g_gfPadOn = *(const BYTE**)(c + 1);
    LONG rel = (LONG)((BYTE*)gfPadHook - (call + 5));
    if (!gfWrite(call + 1, &rel, 4)) { logf("game fix PadSearch: write failed"); return; }
    logf("game fix PadSearch: the game's repeated gamepad search runs only when a device is plugged in or out");
}

// GameSpeed: see truefps\anyfps.cpp.
#include "truefps/anyfps.h"
static volatile LONG g_gsWant;   // [Fixes] GameSpeed (settings.inc)
static HMODULE g_gsTried;        // the copy of the game its timing code was looked for in
static void gfGsLog(const char* line) { logf("%s", line); }
static void gfGameSpeedFrame(HMODULE game) {
    if (!game) { if (g_gsTried) { anyFpsForget(); g_gsTried = 0; } return; }
    if (g_gsWant && g_gsTried != game) { g_gsTried = game; anyFpsResolve(game, gfGsLog); }
    AnyFpsFrame f = { g_gsWant != 0, g_csOverride != 0, g_frameLimit };
    anyFpsFrame(f);
}

// Once a frame: with the gamepad switched off the next search (when it is switched on again) runs whatever is
// plugged in; every 30 s of searching the counts go to the log.
static void gfInstall();
static void gfFrame() {
    // before anything reads the game's memory: the module can be gone, or be a fresh copy without the fixes
    HMODULE game = GetModuleHandleA("FFXiMain.dll");
    if (game != g_gfGame) { g_gfSearch = 0; g_gfPadOn = 0; if (g_gsTried) { anyFpsForget(); g_gsTried = 0; } }
    static unsigned frames;
    if (game && (game != g_gfGame || ++frames % 64 == 0) && !gfHolds(game)) gfInstall();
    gfGameSpeedFrame(game);
    if (!g_gfSearch) return;
    if (g_gfPadOn && !*g_gfPadOn) g_gfDevices = 0;
    static DWORD last;
    DWORD t = GetTickCount();
    if (!last) last = t;
    if (t - last > 300000 && (g_padSkipped || g_padSearched)) {
        logf("game fix PadSearch: last 5 minutes %u gamepad searches skipped, %u run", g_padSkipped, g_padSearched);
        g_padSkipped = g_padSearched = 0; last = t;
    }
}

// TextureMemory. The routine (its numbers read from it, so they needn't be the ones of this build):
//   +0  mov eax,[esp+10h]  +4 mov ecx,TOTAL  +9 shr eax,14h  +0C cmp eax,80h  +11 mov [esi+4],eax  +14 mov edi,BLOCK
//   +19 jle  +1B cmp eax,LIMIT  +20 jle  +22 mov dword [esi+4],LIMIT  +29 mov eax,[esi+4]  +2C sub eax,80h  +31 shl eax,14h
//   +34 lea edi,[eax+BLOCK]  +3A lea ecx,[eax+TOTAL]  +40 push ecx; call alloc (first try)  +50 push TOTAL; mov edi,BLOCK;
//   call alloc (second try) ... +92 call layout, whose `push end; push start` names where the block's bounds are kept.
// So the block is (min(PC MB, LIMIT) - 128) MB + BLOCK, plus TOTAL - BLOCK of smaller pools behind it.
static unsigned g_gfTexMB;   // the block asked for (0 = the game's own)
static void gfTextureMemory(HMODULE game, unsigned wantMB) {
    BYTE* r[2];
    int n = gfFind(game, "8B 44 24 10 B9 ?? ?? ?? ?? C1 E8 14 3D 80 00 00 00 89 46 04 BF ?? ?? ?? ?? 7E 25 3D ?? ?? ?? ?? 7E 07 "
        "C7 46 04 ?? ?? ?? ?? 8B 46 04 2D 80 00 00 00 C1 E0 14 8D B8 ?? ?? ?? ?? 8D 88 ?? ?? ?? ?? 51 E8 ?? ?? ?? ?? 83 C4 04 "
        "89 46 0C 85 C0 75 15 68 ?? ?? ?? ?? BF ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 C4 04 89 46 0C 8B 46 0C 85 C0 75 08 5F 32 C0 5E "
        "83 C4 20 C3 83 C0 0F 53 24 F0 55 89 46 08 8D 34 38 83 C7 80 57 50 8D 9E ?? ?? ?? ?? 8D AB ?? ?? ?? ?? E8", r, 2);
    if (n != 1) { logf("game fix TextureMemory: not applied (the block's routine found %d times, expected once)", n); return; }
    BYTE* at = r[0];
    auto word = [](const BYTE* p) { return *(const DWORD*)p; };
    auto branch = [](BYTE* p) { return p + 5 + *(const LONG*)(p + 1); };  // an E8 call's target
    const DWORD MB = 1u << 20;
    DWORD total = word(at + 5), block = word(at + 21), limit = word(at + 28);
    bool ok = word(at + 54) == block && word(at + 86) == block && word(at + 60) == total && word(at + 81) == total &&
        total > block && word(at + 37) == limit && branch(at + 65) == branch(at + 90);
    BYTE* lay = ok ? branch(at + 146) : 0;
    DWORD bounds = 0;
    if (ok) {
        // the layout routine's start: mov eax,[esp+8]; mov ecx,[esp+4]; push end; push start; push eax
        const BYTE* gb = (const BYTE*)game;
        const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(gb + ((const IMAGE_DOS_HEADER*)gb)->e_lfanew);
        ok = lay > gb && lay + 32 < gb + nt->OptionalHeader.SizeOfImage && memcmp(lay, "\x8B\x44\x24\x08\x8B\x4C\x24\x04\x68", 9) == 0
            && lay[13] == 0x68 && lay[18] == 0x50;
        if (ok) {
            bounds = word(lay + 14);
            ok = word(lay + 9) == bounds + 4 && bounds > (DWORD)(UINT_PTR)gb && bounds + 8 < (DWORD)(UINT_PTR)gb + nt->OptionalHeader.SizeOfImage;
        }
    }
    if (!ok) { logf("game fix TextureMemory: not applied (the block's routine is not as expected)"); return; }
    const DWORD* b = (const DWORD*)(UINT_PTR)bounds;
    if (b[0]) { logf("game fix TextureMemory: not applied (the game made its block already: %lu MB)", (b[1] - b[0] + MB / 2) / MB); return; }
    unsigned own = limit - 128 + block / MB;  // the game's own block, MB (192)
    if (block != 64 * MB || limit <= 128 || wantMB <= own) {
        logf("game fix TextureMemory: not applied (the game's numbers are not its own, or already allow %u MB: another tool's?)", own);
        return;
    }
    MEMORYSTATUSEX ms = { sizeof(ms) };
    if (!GlobalMemoryStatusEx(&ms) || ms.ullTotalVirtual < (3ull << 30)) {
        logf("game fix TextureMemory: not applied (the game has only %llu MB of address space: needs large-address-aware)", ms.ullTotalVirtual >> 20);
        return;
    }
    DWORD rest = total - block;
    DWORD newLimit = wantMB + 128 - block / MB;          // (newLimit - 128) MB + 64 MB = wantMB
    DWORD retryBlock = own * MB, retryTotal = retryBlock + rest;
    void* room = VirtualAlloc(0, (SIZE_T)wantMB * MB + rest, MEM_RESERVE, PAGE_NOACCESS);
    if (!room) { logf("game fix TextureMemory: not applied (no free piece of %u MB)", wantMB + rest / MB); return; }
    VirtualFree(room, 0, MEM_RELEASE);
    // second try first: a write that fails halfway never leaves a block larger than asked for
    if (!gfWrite(at + 81, &retryTotal, 4) || !gfWrite(at + 86, &retryBlock, 4) || !gfWrite(at + 37, &newLimit, 4) || !gfWrite(at + 28, &newLimit, 4)) {
        logf("game fix TextureMemory: write failed"); return;
    }
    g_gfTexMB = wantMB;
    logf("game fix TextureMemory: the game asks for %u MB for textures and models (its own %u MB if it cannot have them)", wantMB, own);
}

// ZoneGap. The routine: push ecx; push esi; mov eax,[..]; mov esi,ecx; push edi; mov ecx,[eax+1ACh]; ...; add edi,'inte'
// (69 6E 74 65); test ecx,ecx; jz +1Dh (at +0x28, its displacement at +0x29) ... and its exit 5F 5E 59 C3 at +0xA3.
static void gfZoneGap(HMODULE game) {
    BYTE* r[2];
    int n = gfFind(game, "51 56 A1 ?? ?? ?? ?? 8B F1 57 8B 88 AC 01 00 00 8B BE ?? ?? ?? ?? F7 DF 1B FF 81 E7 00 00 00 FE "
        "81 C7 69 6E 74 65 85 C9 74 1D 8B 96 ?? ?? ?? ?? 8D 44 24 08 52 6A 01 50 E8 ?? ?? ?? ?? 8B 44 24 08 85 C0 74 5E EB 04 "
        "8B 44 24 08 8B 08 57", r, 2);
    if (n != 1) { logf("game fix ZoneGap: not applied (the model schedule lookup found %d times, expected once)", n); return; }
    if (memcmp(r[0] + 0xA3, "\x5F\x5E\x59\xC3", 4) != 0) { logf("game fix ZoneGap: not applied (its exit differs)"); return; }
    BYTE disp = 0xA3 - 0x2A;  // from the end of the jz (at +0x2A) to the exit
    if (!gfWrite(r[0] + 0x29, &disp, 1)) { logf("game fix ZoneGap: write failed"); return; }
    logf("game fix ZoneGap: a character model set up between zones no longer reads an unset pointer (zone-change crash)");
}

// The game's program can use 4 GB only when marked large-address-aware (Ashita's pol.exe is; Square Enix's is not).
// HD textures need it: without it zones can stay black or the game crashes on zone change.
static void gfCheckMemory() {
    const BYTE* exe = (const BYTE*)GetModuleHandleA(0);
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(exe + ((const IMAGE_DOS_HEADER*)exe)->e_lfanew);
    MEMORYSTATUSEX ms = { sizeof(ms) };
    GlobalMemoryStatusEx(&ms);
    char name[MAX_PATH] = ""; GetModuleFileNameA(0, name, MAX_PATH);
    const char* base = strrchr(name, '\\'); base = base ? base + 1 : name;
    bool laa = (nt->FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) != 0;
    logf("memory: %s is %slarge-address-aware: %.1f GB of address space%s", base, laa ? "" : "NOT ",
        ms.ullTotalVirtual / 1073741824.0, laa ? "" : " (HD textures can run out: set its large-address-aware flag, e.g. "
        "editbin /LARGEADDRESSAWARE, with a backup, while the game is closed)");
}

static volatile LONG g_bgLimit = 30;  // [Chain] BackgroundFPS
// The frame limit to use now: BackgroundFPS while another program's window is in front, else 0 (no change).
static LONG gfBackgroundLimit() {
    LONG bg = g_bgLimit;
    if (bg <= 0 || !g_gameWnd) return 0;
    HWND fg = GetForegroundWindow();
    if (!fg) return 0;
    if (fg == g_gameWnd || GetAncestor(fg, GA_ROOTOWNER) == GetAncestor(g_gameWnd, GA_ROOTOWNER)) return 0;
    DWORD pid = 0; GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId() ? 0 : bg;
}

// At every Direct3DCreate9 (the game's code is unpacked and running by then), and from gfFrame when the game's library
// was loaded anew: once for each copy of it.
static void gfInstall() {
    static bool checked, toldNone;
    if (!checked) { checked = true; gfCheckMemory(); }
    HMODULE game = GetModuleHandleA("FFXiMain.dll");
    if (!game) { if (!toldNone) { toldNone = true; logf("game fixes: FFXiMain.dll not loaded (yet), none applied"); } return; }
    if (gfHolds(game)) return;
    if (g_gfGame) g_zlHooked = false;   // the file-open hook (zonelamps.h) went with the old copy
    if (g_gfGame) logf("game fixes: the game's library was loaded again (back from PlayOnline), applying them anew");
    g_gfGame = game; g_gfMark = 0; g_gfMarkLen = 0;
    g_gfSearch = 0; g_gfPadOn = 0; g_gfDevices = 0; g_gfTexMB = 0;
    anyFpsForget(); g_gsTried = 0;
    if (!g_ini[0] || GetPrivateProfileIntA("Fixes", "TrueBox", 1, g_ini)) gfTrueBox(game);
    else logf("game fix TrueBox: off ([Fixes] TrueBox = 0)");
    if (!g_ini[0] || GetPrivateProfileIntA("Fixes", "PadSearch", 1, g_ini)) gfPadSearch(game);
    else logf("game fix PadSearch: off ([Fixes] PadSearch = 0)");
    if (!g_ini[0] || GetPrivateProfileIntA("Fixes", "ZoneGap", 1, g_ini)) gfZoneGap(game);
    else logf("game fix ZoneGap: off ([Fixes] ZoneGap = 0)");
    if (g_ini[0] && GetPrivateProfileIntA("Fixes", "GameSpeed", 0, g_ini)) { g_gsWant = 1; g_gsTried = game; anyFpsResolve(game, gfGsLog); }
    else logf("game fix GameSpeed: off ([Fixes] GameSpeed = 0)");
    int tm = g_ini[0] ? GetPrivateProfileIntA("Fixes", "TextureMemory", 320, g_ini) : 320;
    if (tm > 0) gfTextureMemory(game, tm > 1024 ? 1024 : tm);
    else logf("game fix TextureMemory: off ([Fixes] TextureMemory = 0)");
}
