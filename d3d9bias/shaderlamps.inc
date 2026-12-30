// Lamps for FFXI's lit vertex shaders: recovering each mesh's world matrix from its constants, filling
// the game's empty lamp slots (c11-c18) with shared, [Glow] and zone lamps, and the once-per-frame pick
// of which shader lamps are shared.

// Recovers the current mesh's world matrix from c0-c3 and the camera's view * projection.
static bool updateWorld() {
    if (g_vpDirty) {
        double vp[16];
        mul4(g_view, g_proj, vp);
        g_vpOk = inv4(vp, g_invVP);
        g_vpDirty = false;
        g_vsMatDirty = true;
    }
    if (!g_vsMatDirty) return g_worldOk;
    g_vsMatDirty = false;
    double wvp[16];
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) wvp[i * 4 + j] = g_vsc[j][i];
    g_worldOk = false;
    if (!g_vpOk) return false;
    mul4(wvp, g_invVP, g_world);
    if (!inv4(g_world, g_invWorld)) return false;
    double det = g_world[0] * (g_world[5] * g_world[10] - g_world[6] * g_world[9])
               - g_world[1] * (g_world[4] * g_world[10] - g_world[6] * g_world[8])
               + g_world[2] * (g_world[4] * g_world[9] - g_world[5] * g_world[8]);
    g_worldScale = cbrt(fabs(det));
    static int logged;
    if (logged < 12) {
        logged++;
        logf("mesh world: scale %g, origin %g %g %g (camera %g %g %g)", g_worldScale, g_world[12], g_world[13], g_world[14],
            g_cam[0], g_cam[1], g_cam[2]);
    }
    if (!(g_worldScale > 0.01 && g_worldScale < 100.0)) return false;  // view/projection out of step with the shader
    g_worldOk = true;
    return true;
}

// Before a draw with a swapped lit shader: the game's own lamps first, then shared ones.
static void writeShaderLamps(void* dev) {
    bool world = updateWorld();
    auto lit = g_vsLightCount.find(g_vsGame);
    int n = lit != g_vsLightCount.end() ? lit->second : 0;
    double s2 = g_worldScale * g_worldScale;
    Lamp own[4];
    for (int i = 0; i < n; i++) {
        double pm[3] = { g_vsc[11 + i][0], g_vsc[11 + i][1], g_vsc[11 + i][2] };
        if (world) xform(pm, g_world, own[i].p); else memcpy(own[i].p, pm, sizeof(pm));
        own[i].c[0] = g_vsc[15][i]; own[i].c[1] = g_vsc[16][i]; own[i].c[2] = g_vsc[17][i];
        own[i].r2 = g_vsc[18][i];
        if (g_vsGameDirty && world && g_vsFrameLamps.size() < 256 && own[i].r2 > 0) {
            Lamp w = own[i];
            for (int k = 0; k < 3; k++) w.c[k] = (float)(w.c[k] * s2);
            w.r2 = (float)(w.r2 * s2);
            bool known = false;
            for (const Lamp& f : g_vsFrameLamps) known |= sameSpot(f.p, w.p);
            if (!known) g_vsFrameLamps.push_back(w);
        }
    }
    g_vsGameDirty = false;
    float c[8][4] = {};
    for (int i = 0; i < n; i++) {
        c[i][0] = g_vsc[11 + i][0]; c[i][1] = g_vsc[11 + i][1]; c[i][2] = g_vsc[11 + i][2]; c[i][3] = g_vsc[11 + i][3];
        c[4][i] = own[i].c[0]; c[5][i] = own[i].c[1]; c[6][i] = own[i].c[2]; c[7][i] = own[i].r2;
    }
    int lane = n;
    // Free slots get the lamps nearest this mesh (its origin) that can reach it.
    float rsc = g_lightOn && g_lightRange > 1.0f ? g_lightRange : 1.0f;
    static std::vector<std::pair<double, const Lamp*>> cand;  // reused: this runs for most lit shader draws
    cand.clear();
    int glowN = 0;
    if (world && n < 4)
        for (const Lamp& l : g_glowLamps) {  // texture lamps first
            double dx = l.p[0] - g_world[12], dy = l.p[1] - g_world[13], dz = l.p[2] - g_world[14];
            double d = sqrt(dx * dx + dy * dy + dz * dz);
            if (d <= sqrt((double)l.r2) + 60.0) { cand.push_back({ d - 1e9, &l }); glowN++; }
        }
    if (world && n < 4 && g_shareMax > 0)
        for (const Lamp& l : g_vsShared) {
            bool have = false;
            for (int i = 0; i < n; i++) have |= sameSpot(own[i].p, l.p);
            if (have) continue;
            double dx = l.p[0] - g_world[12], dy = l.p[1] - g_world[13], dz = l.p[2] - g_world[14];
            double d = sqrt(dx * dx + dy * dy + dz * dz), reach = sqrt((double)l.r2) * rsc + 60.0;
            if (d <= reach) cand.push_back({ d, &l });
        }
    std::sort(cand.begin(), cand.end());
    int want = (g_shareMax > 0 ? g_shareMax : 0) + glowN;
    int extra = 4 - n < want ? 4 - n : want;
    for (size_t k = 0; k < cand.size() && (int)k < extra; k++) {
            const Lamp& l = *cand[k].second;
            double pm[3]; xform(l.p, g_invWorld, pm);
            c[lane][0] = (float)pm[0]; c[lane][1] = (float)pm[1]; c[lane][2] = (float)pm[2]; c[lane][3] = 1.0f;
            // added lamps (texture / zone ones come first, cand key < 0): the game's shader formula has no constant
            // attenuation term, so HomePointMax scales the colour instead (a shader lamp's unit is 3x the table colour)
            double ks = 1.0;
            if (cand[k].first < 0 && g_zlPeak > 0) { double mc = l.c[0] > l.c[1] ? (l.c[0] > l.c[2] ? l.c[0] : l.c[2]) : (l.c[1] > l.c[2] ? l.c[1] : l.c[2]); if (mc > g_zlPeak * 3.0) ks = g_zlPeak * 3.0 / mc; }
            c[4][lane] = (float)(l.c[0] * ks / s2); c[5][lane] = (float)(l.c[1] * ks / s2); c[6][lane] = (float)(l.c[2] * ks / s2);
            c[7][lane] = (float)(l.r2 / s2);
            lane++;
        }
    for (int i = 0; i < 4; i++) { c[4][i] *= g_lampBoost; c[5][i] *= g_lampBoost; c[6][i] *= g_lampBoost; }
    if (g_lightOn) {
        float rs = g_lightRange < 1.0f ? 1.0f : g_lightRange;
        for (int i = 0; i < 4; i++) c[7][i] *= rs * rs;
    }
    o_SetVSConstF(dev, 11, &c[0][0], 8);
    memcpy(g_devVSC[11], c, sizeof(c));
    g_vsWrittenVer = g_vsSharedVer;
    g_vsNeedWrite = false;
}

// Once per frame: every shader lamp seen this frame (and the recent ones still remembered) becomes the
// shared set the next frame's meshes pick their free lamp slots from.
static void pickShaderLamps() {
    static DWORD logTime;
    DWORD now = GetTickCount();
    if (now - logTime > 30000 && !g_vsFrameLamps.empty()) {
        logTime = now;
        for (size_t i = 0; i < g_vsFrameLamps.size() && i < 6; i++)
            logf("shader lamp at %g %g %g, range %g, colour %g %g %g", g_vsFrameLamps[i].p[0], g_vsFrameLamps[i].p[1],
                g_vsFrameLamps[i].p[2], sqrt(g_vsFrameLamps[i].r2), g_vsFrameLamps[i].c[0], g_vsFrameLamps[i].c[1], g_vsFrameLamps[i].c[2]);
    }
    // Lamps stay shared for a while after they were last seen ([Lights] Memory seconds, at least half a second):
    // the game does not hand every lamp to some mesh every frame, and a lamp shared one frame and gone the next blinks.
    static std::vector<std::pair<Lamp, DWORD>> kept;
    for (const Lamp& f : g_vsFrameLamps) zlGameLamp(f.p, f.c);
    for (const Lamp& f : g_vsFrameLamps) {
        bool found = false;
        for (auto& k : kept) if (sameSpot(k.first.p, f.p)) { k.first = f; k.second = now; found = true; break; }
        if (!found && kept.size() < 256) kept.push_back({ f, now });
    }
    DWORD keepMs = g_lampMemSecs > 0.5f ? (DWORD)(g_lampMemSecs * 1000.0f) : 500;
    kept.erase(std::remove_if(kept.begin(), kept.end(), [&](const std::pair<Lamp, DWORD>& k) { return now - k.second > keepMs; }), kept.end());
    g_vsShared.clear();
    for (auto& k : kept) g_vsShared.push_back(k.first);
    g_vsFrameLamps.clear();
    g_vsSharedVer++;
}
