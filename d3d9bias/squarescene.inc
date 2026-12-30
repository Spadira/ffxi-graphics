// Square scene buffer ([Chain] SquareScene in ffxigraphics.ini, read when the game starts): FFXI renders its
// 3D scene into a buffer of its "background resolution" (registry values 0003/0004 of the FinalFantasyXI
// key) and stretches it to the window; Windower writes the window size there, the original client used
// square power-of-two sizes. 1 = auto: the power of two closest to the window's larger side (1920x1080 ->
// 2048x2048, 1024x768 -> 1024x1024); a number = that side; 0 = off. FFXI reads the values itself, so the
// add-on answers its registry reads, hot-patched from DllMain (a function's first instruction is the 2-byte
// mov edi,edi with 5 spare bytes before it), before FFXI's code runs: the ANSI entry points programs call
// (advapi32 and kernel32 RegQueryValueExA, stubs that jump on to kernelbase, whose own RegQueryValueExA has
// no such prologue) and kernelbase's RegQueryValueExW. The add-on's own reads use kernelbase's unhooked A.
typedef LONG(WINAPI* RegQueryA_t)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
typedef LONG(WINAPI* RegQueryW_t)(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
typedef LONG(NTAPI* NtQueryKey_t)(HANDLE, int, PVOID, ULONG, PULONG);
static RegQueryA_t o_RegQueryA;      // kernelbase's RegQueryValueExA: never hooked, for our own reads
static RegQueryA_t o_RegQueryAdv, o_RegQueryK32;  // continuations of the hooked advapi32 / kernel32 stubs
static RegQueryW_t o_RegQueryW;
static int g_squareSetting = -1;      // -1 = not read yet
static char g_squareNote[256];        // logged once the log is open
static char g_squareIni[MAX_PATH];  // ffxigraphics.ini next to this DLL, set from DllMain

// Is this handle FFXI's key? A handle says nothing about itself, so the name is asked with NtQueryKey. The last
// handle's answer is kept, since reads tend to come one after another on the same open key.
static bool isFfxiKey(HKEY k) {
    static HKEY known; static bool knownIs;
    if (k == known && known) return knownIs;
    static NtQueryKey_t q = (NtQueryKey_t)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryKey");
    BYTE buf[1024]; ULONG len = 0;
    bool is = false;
    if (q && q(k, 3 /* KeyNameInformation */, buf, sizeof(buf) - 2, &len) == 0) {
        ULONG n = *(ULONG*)buf / 2;
        WCHAR* name = (WCHAR*)(buf + 4);
        // the returned name is not terminated; capped at 500 characters to stay inside the buffer
        name[n < 500 ? n : 500] = 0;
        is = wcsstr(name, L"FinalFantasyXI") != 0;
    }
    known = k; knownIs = is;
    return is;
}

// The side to report: the ini value (read on first use), or for auto the power of two nearest the window's
// larger side, from values 0001/0002 (the window size Windower writes). Read with kernelbase's unhooked A, so
// it doesn't come back through our hooks.
static DWORD squareSide(HKEY k) {
    if (g_squareSetting < 0) g_squareSetting = g_squareIni[0] ? (int)GetPrivateProfileIntA("Chain", "SquareScene", 0, g_squareIni) : 0;
    if (g_squareSetting == 0) return 0;
    if (g_squareSetting > 1) return (DWORD)g_squareSetting;
    DWORD w = 0, h = 0, cb = 4, t = 0;
    o_RegQueryA(k, "0001", 0, &t, (LPBYTE)&w, &cb); cb = 4;
    o_RegQueryA(k, "0002", 0, &t, (LPBYTE)&h, &cb);
    DWORD m = w > h ? w : h, best = 0;
    if (!m) return 0;
    for (DWORD p = 256; p <= 8192; p <<= 1)
        if (!best || (p > m ? p - m : m - p) <= (best > m ? best - m : m - best)) best = p;  // ties go to the larger
    return best;
}

// After a successful read by the game: a DWORD 0003/0004 of FFXI's key is replaced with the square side. The
// note is logged later by the settings thread, since this runs before the log is open.
static void squareApply(HKEY k, bool isW, const void* name, LPDWORD type, LPBYTE data, LPDWORD cb) {
    if (!data || !cb || *cb < 4 || (type && *type != REG_DWORD) || !name) return;
    bool bg = isW ? (!wcscmp((const WCHAR*)name, L"0003") || !wcscmp((const WCHAR*)name, L"0004"))
                  : (!strcmp((const char*)name, "0003") || !strcmp((const char*)name, "0004"));
    if (!bg || !isFfxiKey(k)) return;
    DWORD side = squareSide(k);
    if (!side) return;
    DWORD was = *(DWORD*)data;
    *(DWORD*)data = side;
    sprintf_s(g_squareNote, "square scene: background resolution read by the game, %s %lu -> %lu (window %s)",
        isW ? "W" : "A", was, side, g_squareSetting == 1 ? "auto" : "fixed");
}

// The hooks: call on, then fix up the result.
static LONG WINAPI h_RegQueryAdv(HKEY k, LPCSTR name, LPDWORD res, LPDWORD type, LPBYTE data, LPDWORD cb) {
    LONG r = o_RegQueryAdv(k, name, res, type, data, cb);
    if (r == ERROR_SUCCESS) squareApply(k, false, name, type, data, cb);
    return r;
}
static LONG WINAPI h_RegQueryK32(HKEY k, LPCSTR name, LPDWORD res, LPDWORD type, LPBYTE data, LPDWORD cb) {
    LONG r = o_RegQueryK32(k, name, res, type, data, cb);
    if (r == ERROR_SUCCESS) squareApply(k, false, name, type, data, cb);
    return r;
}
static LONG WINAPI h_RegQueryW(HKEY k, LPCWSTR name, LPDWORD res, LPDWORD type, LPBYTE data, LPDWORD cb) {
    LONG r = o_RegQueryW(k, name, res, type, data, cb);
    if (r == ERROR_SUCCESS) squareApply(k, true, name, type, data, cb);
    return r;
}

// mov edi,edi + 5 bytes of padding before the function: jmp to the hook in the padding, a short jump back
// over the function's first 2 bytes; the original continues at function + 2. Anything without exactly that
// prologue and nop/int3 padding is left alone (returns 0).
static void* hotpatch(void* fn, void* hook) {
    BYTE* f = (BYTE*)fn;
    if (!f || f[0] != 0x8B || f[1] != 0xFF) return 0;
    for (int i = 1; i <= 5; i++) if (f[-i] != 0x90 && f[-i] != 0xCC) return 0;
    DWORD old;
    if (!VirtualProtect(f - 5, 7, PAGE_EXECUTE_READWRITE, &old)) return 0;
    // jmp rel32 at f-5: target minus the end of the 5-byte jump, which is f
    f[-5] = 0xE9; *(DWORD*)(f - 4) = (DWORD)((BYTE*)hook - f);
    *(WORD*)f = 0xF9EB;  // jmp short -7
    VirtualProtect(f - 5, 7, old, &old);
    FlushInstructionCache(GetCurrentProcess(), f - 5, 7);
    return f + 2;
}

// From DllMain: only when the ini (next to this DLL) asks for it.
// advapi32 may not be loaded yet this early, so it is loaded here; kernel32 and kernelbase always are.
extern "C" void ffxichainSquareSceneInstall(HMODULE self) {
    char path[MAX_PATH];
    if (!GetModuleFileNameA(self, path, MAX_PATH)) return;
    char* slash = strrchr(path, '\\');
    if (!slash) return;
    strcpy_s(slash + 1, MAX_PATH - (slash + 1 - path), "ffxigraphics.ini");
    strcpy_s(g_squareIni, path);
    if (GetPrivateProfileIntA("Chain", "SquareScene", 0, g_squareIni) == 0) return;
    HMODULE kb = GetModuleHandleA("kernelbase.dll"), adv = LoadLibraryA("advapi32.dll"), k32 = GetModuleHandleA("kernel32.dll");
    o_RegQueryA = kb ? (RegQueryA_t)GetProcAddress(kb, "RegQueryValueExA") : 0;
    if (!o_RegQueryA) return;
    o_RegQueryAdv = (RegQueryA_t)hotpatch(adv ? (void*)GetProcAddress(adv, "RegQueryValueExA") : 0, (void*)h_RegQueryAdv);
    o_RegQueryK32 = (RegQueryA_t)hotpatch(k32 ? (void*)GetProcAddress(k32, "RegQueryValueExA") : 0, (void*)h_RegQueryK32);
    o_RegQueryW = (RegQueryW_t)hotpatch(kb ? (void*)GetProcAddress(kb, "RegQueryValueExW") : 0, (void*)h_RegQueryW);
    sprintf_s(g_squareNote, "square scene: registry hooks %s (advapi32 A %s, kernel32 A %s, W %s), waiting for the game to read its background resolution",
        o_RegQueryAdv || o_RegQueryK32 ? "installed" : "NOT installed", o_RegQueryAdv ? "ok" : "no", o_RegQueryK32 ? "ok" : "no", o_RegQueryW ? "ok" : "no");
}
