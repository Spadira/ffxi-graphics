// Extra lamps: [Glow] texture lamps (a lamp wherever a given texture is drawn, e.g. the home point
// crystal) and the zone lamps from zonelamps.h, gathered once per frame into the pool that every draw
// then picks its nearest lamps from.

// [Glow] lines: "name = <texture id hex> <red> <green> <blue> <range> [<height>]". Loaded with the rules
// (the same ini change raises both dirty flags).
static void parseGlow() {
    std::vector<GlowRule> rules;
    static char section[8192];
    DWORD n = g_ini[0] ? GetPrivateProfileSectionA("Glow", section, sizeof(section), g_ini) : 0;
    for (char* line = section; n && *line; line += strlen(line) + 1) {
        if (*line == ';') continue;
        char* value = strchr(line, '=');
        GlowRule r = {};
        int got = sscanf_s(value ? value + 1 : line, "%lx %f %f %f %f %f", &r.tex, &r.c[0], &r.c[1], &r.c[2], &r.range, &r.height);
        if (got >= 5 && r.tex && r.range > 0) rules.push_back(r);
    }
    g_glowRules.swap(rules);
    logf("glow lamps: %u textures", (unsigned)g_glowRules.size());
    for (const GlowRule& r : g_glowRules)
        logf("  glow: texture %08lx, colour %g %g %g, range %g, height %g", r.tex, r.c[0], r.c[1], r.c[2], r.range, r.height);
}

// A draw with a [Glow] texture: its mesh origin (raised by the height; FFXI's y points down) becomes a lamp.
static void glowSeeDraw() {
    DWORD t = curTex();
    if (!t) return;
    for (const GlowRule& r : g_glowRules) {
        if (r.tex != t) continue;
        double p[3];
        if (g_curVS) { if (!updateWorld()) return; p[0] = g_world[12]; p[1] = g_world[13]; p[2] = g_world[14]; }
        else { p[0] = g_worldT[0]; p[1] = g_worldT[1]; p[2] = g_worldT[2]; }
        p[1] -= r.height;
        DWORD now = GetTickCount();
        // the glow can be a moving effect: sightings within half the range are one lamp, eased toward each sighting
        double merge = r.range * 0.5 > 2.0 ? r.range * 0.5 : 2.0;
        for (GlowSeen& s : g_glowSeen)
            if (fabs(s.l.p[0] - p[0]) < merge && fabs(s.l.p[1] - p[1]) < merge && fabs(s.l.p[2] - p[2]) < merge) {
                for (int k = 0; k < 3; k++) s.l.p[k] += (p[k] - s.l.p[k]) * 0.05;
                s.seen = now;
                return;
            }
        if (g_glowSeen.size() >= 16) return;
        GlowSeen s = {};
        memcpy(s.l.p, p, sizeof(p)); memcpy(s.l.c, r.c, sizeof(r.c)); s.l.r2 = r.range * r.range; s.seen = now;
        g_glowSeen.push_back(s);
        logf("glow lamp at %g %g %g (texture %08lx, %s draw)", p[0], p[1], p[2], t, g_curVS ? "shader" : "fixed-function");
        return;
    }
}

// Once per frame: texture lamps drawn in the last second and within reach of the camera, nearest first (at most 4).
static void glowFrame() {
    DWORD now = GetTickCount();
    g_glowSeen.erase(std::remove_if(g_glowSeen.begin(), g_glowSeen.end(), [&](const GlowSeen& s) { return now - s.seen > 1000; }), g_glowSeen.end());
    // the camera from the inverse view matrix (the same matrices mesh positions are recovered with)
    double iv[16], cam[3] = { g_cam[0], g_cam[1], g_cam[2] };
    if (inv4(g_view, iv)) { cam[0] = iv[12]; cam[1] = iv[13]; cam[2] = iv[14]; }
    static std::vector<std::pair<double, Lamp>> near_;
    near_.clear();
    static DWORD logT;
    bool log = !g_glowSeen.empty() && now - logT > 5000;
    if (log) logT = now;
    for (const GlowSeen& s : g_glowSeen) {
        double dx = s.l.p[0] - cam[0], dy = s.l.p[1] - cam[1], dz = s.l.p[2] - cam[2];
        double d = sqrt(dx * dx + dy * dy + dz * dz);
        bool in = d <= sqrt((double)s.l.r2) + 30.0;
        if (in) near_.push_back({ d, s.l });
        if (log) logf("glow lamp %g %g %g: camera %g %g %g, %.1f away, %s", s.l.p[0], s.l.p[1], s.l.p[2], cam[0], cam[1], cam[2], d, in ? "lit" : "too far");
    }
    if (g_zlOn && !g_zl.empty()) {  // zone lamps (zonelamps.h)
        zlHookFiles();
        static std::vector<ZlLamp> zl;
        zlPick(cam, zl, g_zlMax > (LONG)GLOW_POOL ? (int)GLOW_POOL : (int)g_zlMax, g_zlReach, g_zlStrength, g_zlNpc, false, g_zlDark);
        for (const ZlLamp& z : zl) {
            Lamp l = {}; for (int k = 0; k < 3; k++) { l.p[k] = z.p[k]; l.c[k] = z.c[k]; } l.r2 = z.r * z.r;
            double dx = l.p[0] - cam[0], dy = l.p[1] - cam[1], dz = l.p[2] - cam[2];
            near_.push_back({ sqrt(dx * dx + dy * dy + dz * dz), l });
        }
        static size_t lastN = (size_t)-1; static DWORD zlLogT;
        if (zl.size() != lastN && now - zlLogT > 5000) { lastN = zl.size(); zlLogT = now;
            if (zl.empty()) logf("zone lamps lit: none near the camera");
            else logf("zone lamps lit: %u near the camera, nearest at %g %g %g (kind %d, colour %.2f %.2f %.2f, range %g)", (unsigned)zl.size(),
                zl[0].p[0], zl[0].p[1], zl[0].p[2], zl[0].kind, zl[0].c[0], zl[0].c[1], zl[0].c[2], zl[0].r); }
    }
    std::sort(near_.begin(), near_.end(), [](auto& a, auto& b) { return a.first < b.first; });
    bool had = !g_glowLamps.empty();
    g_glowLamps.clear();
    // the pool: every draw picks the ones nearest itself (shader draws 4 slots, fixed-function draws the free shared slots)
    for (size_t i = 0; i < near_.size() && i < GLOW_POOL; i++) g_glowLamps.push_back(near_[i].second);
    if (had != !g_glowLamps.empty()) logf("glow lamps %s", g_glowLamps.empty() ? "off (out of reach)" : "on");
}
// A pool lamp as a fixed-function point light: the game's lamp falloff (colour / distance squared, cut at
// range).
static D3DLIGHT9 glowLight(const Lamp& g) {
    D3DLIGHT9 l = {};
    l.Type = D3DLIGHT_POINT;
    l.Diffuse.r = g.c[0]; l.Diffuse.g = g.c[1]; l.Diffuse.b = g.c[2]; l.Diffuse.a = 1;
    l.Position.x = (float)g.p[0]; l.Position.y = (float)g.p[1]; l.Position.z = (float)g.p[2];
    l.Range = sqrtf(g.r2); l.Attenuation2 = 1;
    // [ZoneLights] HomePointMax: brightness ceiling up close. colour / distance^2 has none, and bright ground next to the
    // crystal (Selbina's sand, Ru'Lude's tiles) went white; a constant term makes it colour / (a0 + distance^2), at most
    // colour / a0 = HomePointMax, with the falloff further out barely changed
    float mc = g.c[0] > g.c[1] ? (g.c[0] > g.c[2] ? g.c[0] : g.c[2]) : (g.c[1] > g.c[2] ? g.c[1] : g.c[2]);
    if (g_zlPeak > 0 && mc > g_zlPeak) l.Attenuation0 = mc / g_zlPeak;
    return l;
}
