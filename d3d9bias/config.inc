// Where settings come from: ffxigraphics.ini (FFXICHAIN_INI, set by the ffxichain loader), an optional
// ffxigraphics.<character>.ini beside it, and the debug trigger files in the game folder
// (FFXICHAIN_CONTROL) or next to the DLL.

// Control files: the single-DLL loader (ffxichain) sets FFXICHAIN_CONTROL to the game folder, so a
// file placed there overrides the default of the same name extracted next to this DLL.
static char g_ctl[MAX_PATH];

// ffxigraphics.ini (FFXICHAIN_INI, set by the ffxichain loader): when present, [Bias], [Lights]
// and [Rules] come from it instead of d3d9_bias.txt, d3d9_lights.txt and d3d9_rules.txt.
static char g_ini[MAX_PATH];
// ffxigraphics.<character>.ini next to it: keys there win over the shared file for the instance whose window
// title is that character (set by the settings thread; "" while no such file exists). Live settings only.
static char g_charIni[MAX_PATH];
// Live ini readers: the per-character file wins key by key, then the shared ini, then the default.
static float iniFloat(const char* section, const char* key, float def) {
    char v[64] = "";
    if (g_charIni[0]) GetPrivateProfileStringA(section, key, "", v, sizeof(v), g_charIni);
    if (!v[0]) GetPrivateProfileStringA(section, key, "", v, sizeof(v), g_ini);
    return v[0] ? (float)atof(v) : def;
}
static int iniInt(const char* section, const char* key, int def) {
    char v[64] = "";
    if (g_charIni[0]) GetPrivateProfileStringA(section, key, "", v, sizeof(v), g_charIni);
    if (!v[0]) GetPrivateProfileStringA(section, key, "", v, sizeof(v), g_ini);
    return v[0] ? atoi(v) : def;
}
// A trigger / control file: the game folder copy (FFXICHAIN_CONTROL) if present, else the one beside the DLL.
static void controlPath(char* out, const char* name) {
    if (g_ctl[0]) {
        sprintf_s(out, MAX_PATH, "%s%s", g_ctl, name);
        if (GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES) return;
    }
    sprintf_s(out, MAX_PATH, "%s%s", g_dir, name);
}
