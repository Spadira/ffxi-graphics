// Game shaders: logging (each shader's disassembly once, constants on first sighting, draws per shader),
// recognising FFXI's lit vertex shaders, the dormant normal-map replacement, and the shader binds the
// lamp code swaps.

// Shader logging (looking for FFXI's bump mapping): each shader the game creates is disassembled
// into the log once, constants are logged on first sighting, and draws per shader are summed.
typedef HRESULT(WINAPI* Disasm_t)(const DWORD*, BOOL, LPCSTR, IUnknown**);
static std::map<void*, int> g_shaderIds;  // shader object -> id in the log
static int g_shaderCount, g_constLogged;
static std::map<int, unsigned> g_drawsPerPS, g_drawsPerVS;
static DWORD g_drawsLogTime;

// d3dx9_43's disassembler, loaded on first use; empty text if it is not installed.
static std::string disassemble(const DWORD* code) {
    static Disasm_t disasm = (Disasm_t)GetProcAddress(LoadLibraryA("d3dx9_43.dll"), "D3DXDisassembleShader");
    IUnknown* buf = 0;
    if (!disasm || FAILED(disasm(code, FALSE, 0, &buf)) || !buf) return std::string();
    typedef void*(STDMETHODCALLTYPE* GetPtr_t)(IUnknown*);
    const char* text = (const char*)((GetPtr_t)(*(void***)buf)[3])(buf);  // ID3DXBuffer::GetBufferPointer
    std::string out = text ? text : "";
    buf->Release();
    return out;
}

// Gives a new shader an id and writes its disassembly into the log.
static void logShader(const char* kind, const std::string& text, void* obj) {
    int id = ++g_shaderCount;
    g_shaderIds[obj] = id;
    if (text.empty()) { logf("%s shader %d created (no disassembly)", kind, id); return; }
    logf("%s shader %d created:", kind, id);
    if (g_log) { fputs(text.c_str(), g_log); fputc('\n', g_log); fflush(g_log); }
}

// FFXI's only pixel shader is its normal-map (dot3) shader, the one that gives textures their grit.
// The game keeps its own copy: at [Bump] Strength 1 that is what gets drawn, untouched, because
// bump.hlsl doesn't match ps_1_1's clamping exactly and you asked for normal maps to stay vanilla.
// We build bump.hlsl next to it, and h_SetPS binds ours instead only while Strength is something else.
static HRESULT STDMETHODCALLTYPE h_CreatePS(void* dev, const DWORD* code, void** out) {
    HRESULT hr = o_CreatePS(dev, code, out);
    if (FAILED(hr) || !out || !*out) return hr;
    std::string text = disassemble(code);
    logShader("pixel", text, *out);
    if (text.find("dp3_sat r1, t1_bx2, v1_bx2") != std::string::npos && text.find("mad r1, r1, t2, t3") != std::string::npos) {
        void* mine = 0;
        if (SUCCEEDED(o_CreatePS(dev, (const DWORD*)g_bump_ps, &mine)) && mine) {
            g_gameBumpPS = *out; g_bumpPS = mine;
            g_shaderIds[mine] = g_shaderCount;
            logf("normal-map shader %d: adjustable copy ready ([Bump] Strength, 1 = the game's own shader)", g_shaderCount);
            if (!g_relVS && (FAILED(o_CreateVS(dev, (const DWORD*)g_relief_vs, &g_relVS)) || FAILED(o_CreatePS(dev, (const DWORD*)g_relief_ps, &g_relPS)))) {
                if (g_relVS) ((IUnknown*)g_relVS)->Release();
                g_relVS = g_relPS = 0; logf("relief: shader model 3 pair not created; [Bump] Relief does nothing");
            }
            // The per-pixel bump pair (bumppp) stays off: g_ppVS/g_ppPS are never made, so normal maps
            // keep the game's per-vertex lamps. Only the strength of the bumps changes.
        } else logf("normal-map shader copy failed to compile; normal maps stay as the game draws them");
    }
    return hr;
}
// Vertex shaders: FFXI's lit shaders are recognised by their disassembly (diffuse from v5, the lamp
// loop reading c11-c14); the one with all four lamps is the one shared lamps can be swapped onto.
static HRESULT STDMETHODCALLTYPE h_CreateVS(void* dev, const DWORD* code, void** out) {
    HRESULT hr = o_CreateVS(dev, code, out);
    if (SUCCEEDED(hr) && out && *out) {
        std::string text = disassemble(code);
        logShader("vertex", text, *out);
        if (text.find("mov oD0, v5") != std::string::npos && text.find("oT3, c7, v5") != std::string::npos) {
            int n = 0;
            for (const char* r : { "add r0, c11, -v0", "add r0, c12, -v0", "add r0, c13, -v0", "add r0, c14, -v0" })
                if (text.find(r) != std::string::npos) n++;
            g_vsLightCount[*out] = n;
            if (n == 4) g_vs4 = *out;
            logf("vertex shader %d is a lit shader with %d lamps", g_shaderCount, n);
        }
    }
    return hr;
}
// Our normal-map shader's constants (c0 = Strength, Ambient), whenever it is the one bound.
static void resendBumpPS(void* dev) {
    if (boundPS(g_curPS) != g_bumpPS || !g_bumpPS) return;
    float c[4] = { g_bumpStrength, g_bumpAmbient, 0, 0 };
    o_SetPSConstF(dev, 0, c, 1);
}
// Pixel shader binds: remembered (the per-pixel path may have its own bound), constants re-sent for the bump swap.
static HRESULT STDMETHODCALLTYPE h_SetPS(void* dev, void* shader) {
    g_curPS = shader;  // always the game's pointer, so everything else compares against what the game chose
    if (g_ppState == 1) g_ppState = 2;
    HRESULT hr = o_SetPS(dev, boundPS(shader));
    resendBumpPS(dev);
    return hr;
}
// Vertex shader binds. With sharing (or texture / zone lamps) on, every lit shader is swapped for the
// game's 4-lamp one so free lamp slots can be filled; writeShaderLamps fills them before the draw.
static HRESULT STDMETHODCALLTYPE h_SetVS(void* dev, void* shader) {
    g_curVS = shader; g_vsGame = shader;
    if (g_ppState == 1) g_ppState = 2;
    bool swap = (g_shareMax > 0 || !g_glowLamps.empty()) && g_vs4 && shader && g_vsLightCount.count(shader);
    g_vsSwapped = swap;
    g_vsNeedWrite = true; g_vsGameDirty = true;
    return o_SetVS(dev, swap ? g_vs4 : shader);
}

// Constant logging for the shader hunt: pixel constants whenever they change, vertex constants only
// their first value (they change every draw). Capped at 400 lines.
static void logConstants(const char* kind, void* shader, UINT reg, const float* v, UINT count) {
    if (!v || g_constLogged >= 400) return;
    static std::map<unsigned long long, std::vector<float>> seen;
    auto sid = g_shaderIds.find(shader);
    int id = sid != g_shaderIds.end() ? sid->second : 0;
    for (UINT i = 0; i < count && g_constLogged < 400; i++) {
        unsigned long long key = ((unsigned long long)(kind[0] == 'p') << 48) | ((unsigned long long)id << 16) | (reg + i);
        const float* val = v + i * 4;
        auto it = seen.find(key);
        if (it != seen.end() && std::equal(it->second.begin(), it->second.end(), val, val + 4)) continue;
        if (it != seen.end() && kind[0] == 'v') continue;  // vertex constants change every draw; first value only
        seen[key].assign(val, val + 4); g_constLogged++;
        logf("%s shader %d c%u = %g %g %g %g", kind, id, reg + i, val[0], val[1], val[2], val[3]);
    }
}

static HRESULT STDMETHODCALLTYPE h_SetPSConstF(void* dev, UINT reg, const float* v, UINT count) {
    logConstants("pixel", g_curPS, reg, v, count);
    return o_SetPSConstF(dev, reg, v, count);
}
// Vertex constants: TAA may jitter c0/c1, and c0-c18 are mirrored (the per-pixel bump pair and the
// shader lamps need the game's values).
static HRESULT STDMETHODCALLTYPE h_SetVSConstF(void* dev, UINT reg, const float* v, UINT count) {
    logConstants("vertex", g_curVS, reg, v, count);
    v = taaJitterVSConst(reg, v, count);
    if (v) {
        for (UINT i = 0; i < count; i++) if (reg + i < 19) { memcpy(g_vsc[reg + i], v + i * 4, 16); memcpy(g_devVSC[reg + i], v + i * 4, 16); }
        if (reg < 4) g_vsMatDirty = true;
        if (reg < 19 && reg + count > 11) { g_vsGameDirty = true; g_vsNeedWrite = true; }
    }
    return o_SetVSConstF(dev, reg, v, count);
}

// Draws per shader, logged every 30 s.
static void countShaderDraw() {
    auto ps = g_curPS ? g_shaderIds.find(g_curPS) : g_shaderIds.end();
    auto vs = g_curVS ? g_shaderIds.find(g_curVS) : g_shaderIds.end();
    g_drawsPerPS[ps != g_shaderIds.end() ? ps->second : 0]++;
    g_drawsPerVS[vs != g_shaderIds.end() ? vs->second : 0]++;
    DWORD now = GetTickCount();
    if (!g_drawsLogTime) g_drawsLogTime = now;
    if (now - g_drawsLogTime < 30000) return;
    g_drawsLogTime = now;
    char line[1024]; int n = sprintf_s(line, "draws in the last 30 s by pixel shader (0 = fixed function):");
    for (auto& p : g_drawsPerPS) n += sprintf_s(line + n, sizeof(line) - n, " ps%d=%u", p.first, p.second);
    logf("%s", line);
    n = sprintf_s(line, "draws in the last 30 s by vertex shader (0 = fixed function):");
    for (auto& p : g_drawsPerVS) if (n < 900) n += sprintf_s(line + n, sizeof(line) - n, " vs%d=%u", p.first, p.second);
    logf("%s", line);
    g_drawsPerPS.clear(); g_drawsPerVS.clear();
}
