// Fixed-function lights: softening ([Lights] Enabled / Fade / RangeScale, live; without an ini
// d3d9_lights.txt "<on 0|1> <fade> <range scale>"), for per-pixel (Phong) lighting where a point light's
// hard Range cutoff shows as a sharp circle; lamp sharing ([Lights] Share) and lamp memory
// ([Lights] Memory); and the per-draw choice of which shared / pool lamps to switch on.

// The light as we hand it to the device: [Bump] LampBoost on every lamp, then (with [Lights] Enabled) an
// extra quadratic falloff so the lamp is <fade> of its old strength at its old range, and the range
// stretched by RangeScale so the hard cutoff lands where the lamp is already faint.
static D3DLIGHT9 softenedLight(const D3DLIGHT9& l) {
    D3DLIGHT9 a = l;
    if ((l.Type == D3DLIGHT_POINT || l.Type == D3DLIGHT_SPOT) && g_lampBoost != 1.0f) {  // [Bump] LampBoost: every lamp
        float k = g_lampBoost;
        a.Diffuse.r *= k; a.Diffuse.g *= k; a.Diffuse.b *= k;
        a.Ambient.r *= k; a.Ambient.g *= k; a.Ambient.b *= k;
        a.Specular.r *= k; a.Specular.g *= k; a.Specular.b *= k;
    }
    if (!g_lightOn || (l.Type != D3DLIGHT_POINT && l.Type != D3DLIGHT_SPOT) || l.Range <= 0.0f) return a;
    float r = l.Range;
    float edge = l.Attenuation0 + l.Attenuation1 * r + l.Attenuation2 * r * r;  // 1/strength at the old range
    if (edge <= 0.0f) edge = 1.0f;
    float fade = g_lightFade < 0.01f ? 0.01f : g_lightFade > 1.0f ? 1.0f : g_lightFade;
    a.Attenuation2 += (1.0f / fade - 1.0f) * edge / (r * r);
    a.Range = r * (g_lightRange < 1.0f ? 1.0f : g_lightRange);
    return a;
}

// Same light if same type and position (colour and range change with the time of day).
static bool sameLamp(const D3DLIGHT9& a, const D3DLIGHT9& b) {
    return a.Type == b.Type && fabsf(a.Position.x - b.Position.x) < 0.01f && fabsf(a.Position.y - b.Position.y) < 0.01f
        && fabsf(a.Position.z - b.Position.z) < 0.01f;
}

// Light enables: tracked so lamp sharing knows how many slots the game already uses.
static HRESULT STDMETHODCALLTYPE h_LightEnable(void* dev, DWORD index, BOOL on) {
    g_lightEnabled[index] = on != 0;
    g_lightVer++;
    return o_LightEnable(dev, index, on);
}

// Lamp memory ([Lights] Memory, seconds, live; 0 = off). FFXI stops setting a lamp when the lamp itself
// is near the left/right edge of the screen or very close to the camera, although its light still falls
// on what is visible, so wall lighting switches off as the camera pans. Lamps from recent frames are
// remembered and offered to lamp sharing ([Lights] Share) while the game leaves them out. A remembered
// lamp is forgotten when it sits well inside the view and the game still does not set it (switched off),
// or after Memory seconds unseen.
struct RememberedLamp { D3DLIGHT9 l; DWORD seen; int missed; };
static std::vector<RememberedLamp> g_lampMem;

// True when a lamp projects well inside the view (FFXI would be setting it if it were still on).
static bool lampInViewCentre(const D3DVECTOR& p) {
    double v[4] = { p.x, p.y, p.z, 1 }, e[4], c[4];
    for (int j = 0; j < 4; j++) e[j] = v[0] * g_view[j] + v[1] * g_view[4 + j] + v[2] * g_view[8 + j] + v[3] * g_view[12 + j];
    for (int j = 0; j < 4; j++) c[j] = e[0] * g_aoProj[j] + e[1] * g_aoProj[4 + j] + e[2] * g_aoProj[8 + j] + e[3] * g_aoProj[12 + j];
    return c[3] > 3.0 && fabs(c[0] / c[3]) < 0.5 && fabs(c[1] / c[3]) < 0.6;
}

// Once per frame (from Present): picks the lamps nearest the camera from this frame (and remembered
// ones) for sharing during the next one, refreshes the [Glow] / zone lamp pool and the shader lamps.
static void lightsFrame(void* dev) {
    size_t n = g_shareMax < 0 ? 0 : g_shareMax > 8 ? 8 : (size_t)g_shareMax;
    static std::vector<D3DLIGHT9> cand, next;
    static std::vector<std::pair<float, size_t>> order;
    cand = g_frameLamps;
    if (g_lampMemSecs > 0 && g_aoHaveProj) {
        DWORD t = GetTickCount();
        for (const D3DLIGHT9& f : g_frameLamps) {
            bool found = false;
            for (RememberedLamp& m : g_lampMem) if (sameLamp(m.l, f)) { m.l = f; m.seen = t; m.missed = 0; found = true; break; }
            if (!found && g_lampMem.size() < 128) g_lampMem.push_back({ f, t, 0 });
        }
        for (size_t i = 0; i < g_lampMem.size();) {
            RememberedLamp& m = g_lampMem[i];
            if (m.seen == t) { i++; continue; }
            if (lampInViewCentre(m.l.Position)) m.missed++;
            if (m.missed > 10 || t - m.seen > (DWORD)(g_lampMemSecs * 1000)) { g_lampMem.erase(g_lampMem.begin() + i); continue; }
            cand.push_back(m.l);
            i++;
        }
    } else g_lampMem.clear();
    order.clear();
    for (size_t i = 0; i < cand.size(); i++) {
        const D3DVECTOR& p = cand[i].Position;
        float dx = p.x - g_cam[0], dy = p.y - g_cam[1], dz = p.z - g_cam[2];
        order.push_back({ dx * dx + dy * dy + dz * dz, i });
    }
    std::sort(order.begin(), order.end());
    next.clear();  // after the swap below it holds the previous frame's set
    for (const D3DLIGHT9& l : g_frameLamps) { double p[3] = { l.Position.x, l.Position.y, l.Position.z }; float c[3] = { l.Diffuse.r, l.Diffuse.g, l.Diffuse.b }; zlGameLamp(p, c, 1.0f); }  // zone lamps: find the zone, follow the day
    glowFrame();
    // the game's lamps (Share) take the first slots; texture / zone lamps fill the rest per draw (shareLamps, nearest the mesh)
    size_t limit = n > 8 ? 8 : n;
    for (size_t i = 0; i < order.size() && next.size() < limit; i++) next.push_back(cand[order[i].second]);
    if (g_sharedSent & 0x80000000u) memset(g_slotSent, 0, sizeof(g_slotSent));  // softening changed: re-send every slot
    for (size_t i = 0; i < next.size(); i++) {
        if (memcmp(&g_slotSent[i], &next[i], sizeof(D3DLIGHT9)) == 0) continue;
        D3DLIGHT9 l = softenedLight(next[i]);
        o_SetLight(dev, SHARE_BASE + (DWORD)i, &l);
        g_slotSent[i] = next[i];
    }
    g_sharedSent &= ~0x80000000u;
    g_shareGameN = next.size();
    g_shared.swap(next);
    g_glowPickAt[0] = 1e30f;  // new pool: every draw re-picks
    g_lightVer++;
    DWORD now = GetTickCount();
    if (now - g_shareLogTime > 30000) {
        g_shareLogTime = now;
        logf("lamps this frame %u, remembered %u, sharing %u (limit %lu active lights)", (unsigned)g_frameLamps.size(), (unsigned)g_lampMem.size(),
            (unsigned)g_shared.size(), g_maxLights);
    }
    g_frameLamps.clear();
    if (now - g_shareLogTime < 20)
        logf("shader lamps sharing %u (lit shaders %u, 4-lamp shader %s)", (unsigned)g_vsShared.size(),
            (unsigned)g_vsLightCount.size(), g_vs4 ? "found" : "missing");
    pickShaderLamps();
}

// Before a lit draw: switch on the shared lamps the game did not give this draw.

static void shareLamps(void* dev) {
    bool moved = fabsf(g_worldT[0] - g_glowPickAt[0]) + fabsf(g_worldT[1] - g_glowPickAt[1]) + fabsf(g_worldT[2] - g_glowPickAt[2]) > 0.25f;
    if (g_appliedVer == g_lightVer && !(moved && g_lighting && !g_glowLamps.empty())) return;
    g_appliedVer = g_lightVer;
    DWORD mask = 0;
    if (g_lighting && g_shared.size() >= g_shareGameN) {
        // texture / zone lamps for this mesh: the pool lamps nearest its origin that can reach it, in the slots after the
        // game's shared lamps (camera-independent: the same mesh gets the same lamps wherever the camera is)
        g_shared.resize(g_shareGameN);
        if (!g_glowLamps.empty()) {
            memcpy(g_glowPickAt, g_worldT, 12);
            std::pair<double, size_t> c[GLOW_POOL]; size_t nc = 0;
            for (size_t i = 0; i < g_glowLamps.size() && nc < GLOW_POOL; i++) {
                const Lamp& l = g_glowLamps[i];
                double dx = l.p[0] - g_worldT[0], dy = l.p[1] - g_worldT[1], dz = l.p[2] - g_worldT[2], d = sqrt(dx * dx + dy * dy + dz * dz);
                if (d <= sqrt((double)l.r2) + 60.0) c[nc++] = { d, i };
            }
            size_t want = 8 - g_shareGameN; if (want > nc) want = nc;
            std::partial_sort(c, c + want, c + nc);
            for (size_t j = 0; j < want; j++) {
                D3DLIGHT9 l = glowLight(g_glowLamps[c[j].second]);
                size_t s = g_shared.size();
                if (memcmp(&g_slotSent[s], &l, sizeof(l))) { D3DLIGHT9 sl = softenedLight(l); o_SetLight(dev, SHARE_BASE + (DWORD)s, &sl); g_slotSent[s] = l; }
                g_shared.push_back(l);
            }
        }
    }
    if ((g_shareMax > 0 || !g_glowLamps.empty()) && g_lighting) {
        int room = (int)g_maxLights;
        for (auto& e : g_lightEnabled) if (e.second) room--;
        for (size_t i = g_shareGameN; i < g_shared.size() && room > 0; i++) { mask |= 1u << i; room--; }  // this mesh's own lamps first
        for (size_t i = 0; i < g_shareGameN && i < g_shared.size() && room > 0; i++) {
            bool have = false;
            for (auto& e : g_lightEnabled) {
                if (!e.second) continue;
                auto it = g_lights.find(e.first);
                if (it != g_lights.end() && sameLamp(it->second, g_shared[i])) { have = true; break; }
            }
            if (!have) { mask |= 1u << i; room--; }
        }
    }
    for (DWORD i = 0; i < 8; i++) {
        bool want = (mask >> i) & 1, had = (g_sharedMask >> i) & 1;
        if (want != had) o_LightEnable(dev, SHARE_BASE + i, want);
    }
    g_sharedMask = mask;
}

// Lights: remembered as the game set them (for resends and sharing), this frame's lamps collected for the
// next frame's sharing pool, and the softened version sent to the device.
static HRESULT STDMETHODCALLTYPE h_SetLight(void* dev, DWORD index, const D3DLIGHT9* l) {
    if (!l) return o_SetLight(dev, index, l);
    if (g_lightsLogged < 64) {
        auto it = g_lights.find(index);
        bool same = it != g_lights.end() && it->second.Type == l->Type && it->second.Range == l->Range
            && it->second.Attenuation0 == l->Attenuation0 && it->second.Attenuation1 == l->Attenuation1
            && it->second.Attenuation2 == l->Attenuation2;
        if (!same) {
            g_lightsLogged++;
            logf("light %lu: type %d, range %g, attenuation %g %g %g, diffuse %.2f %.2f %.2f",
                index, (int)l->Type, l->Range, l->Attenuation0, l->Attenuation1, l->Attenuation2,
                l->Diffuse.r, l->Diffuse.g, l->Diffuse.b);
        }
    }
    g_lights[index] = *l;
    sunFromLight(l);
    g_lightVer++;
    if ((l->Type == D3DLIGHT_POINT || l->Type == D3DLIGHT_SPOT) && l->Range > 0.0f && g_frameLamps.size() < 256) {
        bool known = false;
        for (const D3DLIGHT9& f : g_frameLamps) known |= sameLamp(f, *l);
        if (!known) g_frameLamps.push_back(*l);
    }
    D3DLIGHT9 a = softenedLight(*l);
    return o_SetLight(dev, index, &a);
}

// Re-sends every game light after [Lights] / LampBoost changed (the dirty flag, render thread).
static void resendLights(void* dev) {
    for (auto& p : g_lights) { D3DLIGHT9 a = softenedLight(p.second); o_SetLight(dev, p.first, &a); }
    g_sharedSent |= 0x80000000u;  // shared lamps are re-sent with the new softening at the next Present
}
