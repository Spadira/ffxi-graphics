// Square-scene hook test: loads the chain's d3d8.dll (its DllMain installs the registry hooks when the ini
// beside it has [Chain] SquareScene), then reads FFXI's window and background resolution the way the game
// does. Usage: regtest <path to d3d8.dll>
// With [Chain] SquareScene on, the second line shows the sizes the hook answers with. Reads the real FFXI key under
// HKLM (32-bit view, so build it 32-bit: cl /nologo regtest.cpp); nothing is written.
#include <windows.h>
#include <stdio.h>
#pragma comment(lib, "advapi32.lib")

// The four resolution values (0001 / 0002 window, 0003 / 0004 background) through RegQueryValueExA, and 0003
// once more through the W call, since the hook covers both.
static void show(const char* when) {
    HKEY k;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\PlayOnlineUS\\SquareEnix\\FinalFantasyXI", 0, KEY_READ, &k) != ERROR_SUCCESS) { printf("%s: key not found\n", when); return; }
    const char* names[4] = { "0001", "0002", "0003", "0004" };
    DWORD v[4] = {};
    for (int i = 0; i < 4; i++) { DWORD cb = 4, t = 0; RegQueryValueExA(k, names[i], 0, &t, (BYTE*)&v[i], &cb); }
    WCHAR wn[] = L"0003"; DWORD w3 = 0, cb = 4, t = 0;
    RegQueryValueExW(k, wn, 0, &t, (BYTE*)&w3, &cb);
    RegCloseKey(k);
    printf("%s: window %lux%lu, background %lux%lu (W read of 0003: %lu)\n", when, v[0], v[1], v[2], v[3], w3);
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    show("before loading d3d8.dll");
    HMODULE m = LoadLibraryA(argv[1]);
    printf("d3d8.dll %s\n", m ? "loaded" : "FAILED");
    show("after loading d3d8.dll ");
    return 0;
}
