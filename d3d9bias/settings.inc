// The settings thread and its helpers, one per ini area. Everything here runs off the render thread.

// Write time of a watched file; the rules live in the ini when there is one. A missing file reads as 0,
// so creating or deleting it counts as a change too.
static FILETIME writeTime(const char* name) {
    char path[MAX_PATH];
    if (g_ini[0] && !strcmp(name, "d3d9_rules.txt")) strcpy_s(path, g_ini);  // rules live in the ini
    else controlPath(path, name);
    WIN32_FILE_ATTRIBUTE_DATA a = {};
    GetFileAttributesExA(path, GetFileExInfoStandard, &a);
    return a.ftLastWriteTime;
}

// True when the time differs from the last one seen (and remembers the new one).
static bool changed(FILETIME& last, FILETIME now) {
    bool c = CompareFileTime(&last, &now) != 0;
    last = now;
    return c;
}

// The rules / hide file times the watcher compares against, taken when the thread starts.
static FILETIME g_rulesTime, g_hideTime;

// Picks up ffxigraphics.<character>.ini for the character whose window this is (or drops it).
static void settingsCharacterIni() {
    if (g_ini[0]) {  // per-character overrides follow the window title, so a new login picks up its own file
        char title[64], ci[MAX_PATH] = "";
        windowTitle(title, sizeof(title));
        bool name = title[0] != 0;
        for (const char* p = title; *p; p++) if (!isalnum((unsigned char)*p)) name = false;
        const char* dot = strrchr(g_ini, '.');
        if (name && dot) {
            sprintf_s(ci, "%.*s.%s.ini", (int)(dot - g_ini), g_ini, title);
            if (GetFileAttributesA(ci) == INVALID_FILE_ATTRIBUTES) ci[0] = 0;
        }
        if (strcmp(ci, g_charIni)) { strcpy_s(g_charIni, ci); logf(ci[0] ? "settings: %s over the shared ini" : "settings: shared ini only%s", ci); }
    }
}

// [Lights] softening and sharing, [ZoneLights], [Depth] rules switches, [Debug] DumpTex, and the 30 s
// flag / halo statistics. Without an ini the softening comes from d3d9_lights.txt.
static void settingsLights() {
    static int lastOn = -1; static float lastFade = -1, lastRange = -1;
    char lightsPath[MAX_PATH];
    controlPath(lightsPath, "d3d9_lights.txt");
    int on = 0; float fade = 0.1f, range = 3.0f;
    if (g_ini[0]) {
        on = (int)iniFloat("Lights", "Enabled", 0.0f);
        fade = iniFloat("Lights", "Fade", fade);
        range = iniFloat("Lights", "RangeScale", range);
        g_zlOn = iniInt("ZoneLights", "Enable", 1); g_zlStrength = iniFloat("ZoneLights", "Strength", 0.0f);
        g_zlDark = iniFloat("ZoneLights", "DarkLamps", 1.0f);
        g_zlNpc = iniFloat("ZoneLights", "HomePoints", 0.33f); g_zlMax = iniInt("ZoneLights", "Max", 96); g_zlReach = iniFloat("ZoneLights", "Reach", 200.0f);
        g_autoOn = iniInt("Depth", "AutoRules", 0); g_haloOn = iniInt("Depth", "LampHalos", 0); g_haloPull = iniFloat("Depth", "HaloPull", 0.0f);
        { char dl[256] = ""; GetPrivateProfileStringA("Debug", "DumpTex", "", dl, sizeof(dl), g_ini); static char last[256] = "";
          if (strcmp(dl, last)) { strcpy_s(last, dl); LONG n = 0; for (char* s = dl; *s && n < 16;) { char* e; DWORD v = strtoul(s, &e, 16); if (e == s) { s++; continue; } g_dumpIds[n++] = v; s = e; }
              InterlockedExchange(&g_dumpN, n); if (n) logf("texture dump armed for %ld id(s)", n); } }
        g_zlPeak = iniFloat("ZoneLights", "HomePointMax", 0.5f);
        g_flagOn = iniInt("Depth", "Flags", 1); g_flagPull = iniFloat("Depth", "FlagPull", 0.2f);
        { static DWORD t; DWORD n = GetTickCount(); if (n - t > 30000 && g_flagHits) { t = n; logf("flags: %u draws pulled %g toward the camera in 30 s", g_flagHits, (float)g_flagPull); g_flagHits = 0; } }
        { static DWORD t; DWORD n = GetTickCount(); if (n - t > 30000 && g_haloSeen) { t = n; logf("lamp halos: %u of %u additive sprites at a zone lamp pulled %g toward the camera", g_haloHits, g_haloSeen, (float)g_haloPull); g_haloHits = g_haloSeen = 0; } }
        int share = iniInt("Lights", "Share", 0);
        if (share != g_shareMax) { logf("lamp sharing: %d nearest lamps", share); g_shareMax = share; }
        float mem = iniFloat("Lights", "Memory", 0.0f);
        if (mem < 0) mem = 0;
        if (mem != g_lampMemSecs) { logf("lamp memory: %g s", mem); g_lampMemSecs = mem; }
    } else if (FILE* lf = _fsopen(lightsPath, "r", _SH_DENYNO)) {
        if (fscanf_s(lf, "%d %f %f", &on, &fade, &range) < 1) on = 0;
        fclose(lf);
    }
    if (on != lastOn || fade != lastFade || range != lastRange) {
        g_lightOn = on != 0; g_lightFade = fade; g_lightRange = range;
        logf("lights %s, fade %g at old range, range scale %g", on ? "softened" : "untouched", fade, range);
        InterlockedExchange(&g_lightsDirty, 1);
        lastOn = on; lastFade = fade; lastRange = range;
    }
}

// [Bias] Scale / Slope / Proportional (d3d9_bias.txt without an ini).
static void settingsBias() {
    static float lastScale = -1, lastSlope = -1, lastProp = -1;
    char path[MAX_PATH];
    controlPath(path, "d3d9_bias.txt");
    float scale = 1.0f, slope = 1.0f, prop = 0.0f;
    FILE* f;
    if (g_ini[0]) {
        scale = iniFloat("Bias", "Scale", scale);
        slope = iniFloat("Bias", "Slope", slope);
        prop = iniFloat("Bias", "Proportional", prop);
    } else if ((f = _fsopen(path, "r", _SH_DENYNO)) != 0) {
        if (fscanf_s(f, "%f %f %f", &scale, &slope, &prop) < 1) scale = 1.0f;
        fclose(f);
    }
    if (prop < 0.0f || prop > 0.5f) prop = 0.0f;
    g_scale = scale; g_slope = slope; g_prop = prop;
    if (scale != lastScale || slope != lastSlope || prop != lastProp)
        logf("bias scale %g, slope bias %g, proportional %g", scale, slope, prop);
    lastScale = scale; lastSlope = slope; lastProp = prop;
}

// Rules and hide files: a changed write time makes the render thread reload them before its next draw.
static void settingsWatchFiles() {
    if (changed(g_rulesTime, writeTime("d3d9_rules.txt"))) { InterlockedExchange(&g_rulesDirty, 1); InterlockedExchange(&g_glowDirty, 1); }
    if (changed(g_hideTime, writeTime("d3d9_hide.txt"))) InterlockedExchange(&g_hideDirty, 1);
}

// [Bump], per-pixel [Lights], [Mips], the [Debug] probes, [Chain] readback / frame limit and the dormant
// [FrameGen] switches. Kept in one piece so the log lines come out in the order they always did.
static void settingsRendering() {
    if (g_ini[0]) {
        float bump = iniFloat("Bump", "Strength", 1.0f);
        if (bump < 0.0f) bump = 0.0f;
        if (bump > 8.0f) bump = 8.0f;
        float amb = iniFloat("Bump", "Ambient", 0.0f);  // 0: only Strength changes the look
        if (amb < 0.0f) amb = 0.0f;
        if (amb > 1.0f) amb = 1.0f;
        {   // relief.inc
            LONG rl = iniInt("Bump", "Relief", 0) != 0;
            float sh = iniFloat("Bump", "Shade", 0.5f), lm = iniFloat("Bump", "Lamps", 1.0f), ex = iniFloat("Bump", "Extend", 0.0f);
            sh = sh < 0 ? 0 : sh > 4 ? 4 : sh; lm = lm < 0 ? 0 : lm > 1 ? 1 : lm; ex = ex < 0 ? 0 : ex > 4 ? 4 : ex;
            if (rl != g_relief || sh != g_relShade || lm != g_relLamps || ex != g_relExtend) {
                logf("relief %s: shade %g, lamps %g, extended to other surfaces %g", rl ? "on" : "off (the game's own normal maps)", sh, lm, ex);
                g_relShade = sh; g_relLamps = lm; g_relExtend = ex; InterlockedExchange(&g_relief, rl); InterlockedExchange(&g_bumpDirty, 1);
            }
        }
        int pp = iniInt("Bump", "PerPixel", 1) != 0;
        float lf = iniFloat("Bump", "LampFade", 0.25f);
        if (lf < 0.0f) lf = 0.0f;
        if (lf > 1.0f) lf = 1.0f;
        int ffpp = iniInt("Lights", "PerPixel", 1) != 0;
        {
            int ho = iniInt("Lights", "Hold", 1500), hf = iniInt("Lights", "HoldFade", 500);
            if (ho != g_ffHoldMs || hf != g_ffHoldFadeMs) { logf("per-pixel lamps: hold %d ms, fade %d ms", ho, hf); InterlockedExchange(&g_ffHoldMs, ho); InterlockedExchange(&g_ffHoldFadeMs, hf); }
        }
        float rf = iniFloat("Lights", "RangeFade", 0.0f), md = iniFloat("Lights", "MinDistance", 0.0f);
        if (rf < 0.0f) rf = 0.0f;
        if (rf > 1.0f) rf = 1.0f;
        if (md < 0.0f) md = 0.0f;
        if (rf != g_ffRangeFade || md != g_ffMinDist) { logf("per-pixel lamps: range fade %g, min distance %g", rf, md); g_ffRangeFade = rf; g_ffMinDist = md; }
        int perf = iniInt("Debug", "Perf", 0) != 0;
        int spikes = iniInt("Debug", "Spikes", 0) != 0;
        if (spikes != g_spikesOn) { logf("slow frame log %s", spikes ? "on" : "off"); InterlockedExchange(&g_spikesOn, spikes); }
        int mf = iniInt("Mips", "Filter", 0);
        if (mf < 0 || mf > 2) mf = 0;
        if (mf != g_mipFilter) { logf("mip filter: %s", mf == 2 ? "blend between levels (trilinear)" : mf == 1 ? "nearest level (point)" : "the game's"); InterlockedExchange(&g_mipFilter, mf); }
        int sharpen = iniInt("Mips", "FoliageSharpen", 0);
        if (sharpen < 0) sharpen = 0;
        if (sharpen > 16) sharpen = 16;
        if (sharpen != g_mfSharpen) { logf("cut-out textures sampled %d mip levels sharper%s", sharpen, sharpen >= 16 ? " (full size at any distance)" : ""); InterlockedExchange(&g_mfSharpen, sharpen); InterlockedExchange(&g_sharpDirty, 1); }
        int sharpAll = iniInt("Mips", "Sharpen", 0);
        if (sharpAll < -16) sharpAll = -16;
        if (sharpAll > 16) sharpAll = 16;
        if (sharpAll != g_allSharpen) {
            if (!sharpAll) logf("all textures at the game's mip levels");
            else logf("all textures sampled %d mip levels %s%s", sharpAll < 0 ? -sharpAll : sharpAll, sharpAll > 0 ? "sharper" : "blurrier", sharpAll >= 16 ? " (full size at any distance)" : "");
            InterlockedExchange(&g_allSharpen, sharpAll); InterlockedExchange(&g_sharpDirty, 1);
        }
        int mipFix = iniInt("Mips", "Foliage", 1) != 0;
        if (mipFix != g_mipFixOn) { logf("cut-out mip rebuild %s", mipFix ? "on (for textures loaded from now on)" : "off"); InterlockedExchange(&g_mipFixOn, mipFix); }
        { int gl = iniInt("Debug", "GlowLog", 0) != 0; if (gl != g_glOn) { logf("glow log %s", gl ? "on" : "off"); InterlockedExchange(&g_glOn, gl); } }
        { int bs = iniInt("Debug", "BumpSource", 0) != 0; if (bs != g_bumpSrcOn) { logf("bump source log %s", bs ? "on (each normal-map texture pair once, dumps in the bumpsrc folder)" : "off"); InterlockedExchange(&g_bumpSrcOn, bs); } }
        int mipChk = iniInt("Debug", "Mips", 0) != 0;
        if (mipChk != g_mipCheckOn) { logf("mip level check %s", mipChk ? "on (every 60 s, for textures loaded from now on)" : "off"); InterlockedExchange(&g_mipCheckOn, mipChk); }
        int texInv = iniInt("Debug", "Textures", 0) != 0;
        if (texInv != g_texInvOn) { logf("texture inventory %s", texInv ? "on (every 60 s)" : "off"); InterlockedExchange(&g_texInvOn, texInv); }
        if (perf != g_perfOn) { logf("performance probe %s", perf ? "on (every 5 s)" : "off"); InterlockedExchange(&g_perfOn, perf); }
        int arf = iniInt("Chain", "AsyncReadbackFollow", 1) != 0;
        if (arf != g_asyncFollow) { logf("asynchronous readback: following the shared movement %s", arf ? "on" : "off"); InterlockedExchange(&g_asyncFollow, arf); }
        float art = iniFloat("Chain", "AsyncReadbackTolerance", 0.02f);
        if (art < 0) art = 0;
        if (art != g_asyncTolerance) { logf("asynchronous readback: tests followed across frames within %g (0 = exact repeats only)", art); g_asyncTolerance = art; }
        { int dm = iniInt("Chain", "ReadbackDedupe", 0); if (dm < 0) dm = 0; if (dm > 2) dm = 2;
          if (dm != g_dupMode) { logf("readback dedupe %s", dm == 2 ? "on (repeated tests answered from the first)" : dm == 1 ? "check (compare only)" : "off"); InterlockedExchange(&g_dupMode, dm); } }
        int arb = iniInt("Chain", "AsyncReadback", 1) != 0;
        if (arb != g_asyncReadback) { logf("asynchronous render-target readback %s", arb ? "on" : "off"); g_asyncReadback = arb; }
        {   // [FrameGen] (fg.inc): Enable live once set up at start, the rest live
            int fe = iniInt("FrameGen", "Enable", 0) != 0, fd = iniInt("FrameGen", "Debug", 0);
            if (fe != g_fgLive) { if (g_fg.on) logf("frame generation %s", fe ? "on" : "off (real frames only, no cap)"); InterlockedExchange(&g_fgLive, fe); }
            if (fd != g_fgDebug) { logf("frame generation view: %s", fd == 1 ? "motion" : fd == 2 ? "HUD mask / camera motion chosen / blend" : fd == 3 ? "newer frame moved, unblended" : "normal"); InterlockedExchange(&g_fgDebug, fd); }
            g_fgBlendThr = iniFloat("FrameGen", "BlendThreshold", 0.1f); g_fgHudThr = iniFloat("FrameGen", "HudThreshold", 2.0f) / 255.0f;
            { int ob = iniInt("FrameGen", "OnBelow", 50); if (ob < 0) ob = 0; if (ob != g_fgOnBelow) { logf("frame generation starts below %d fps", ob); InterlockedExchange(&g_fgOnBelow, ob); } }
            { int tg = iniInt("FrameGen", "Target", 60); if (tg < 0) tg = 0; if (tg > 500) tg = 500; if (tg != g_fgTarget) { logf("frame generation target: %s", tg ? "generate only when the game cannot hold it" : "always (half the display refresh)"); if (tg) logf("  target %d fps", tg); InterlockedExchange(&g_fgTarget, tg); } }
            { int mm = iniInt("FrameGen", "ModelMotion", 1) != 0; if (mm != g_fgModelMotion) { logf("frame generation: moving models' own motion %s", mm ? "on" : "off (optical flow)"); InterlockedExchange(&g_fgModelMotion, mm); } }
            g_fgCamBias = iniFloat("FrameGen", "CameraBias", 0.03f); g_fgBlockCamBias = iniFloat("FrameGen", "BlockCameraBias", 0.5f);
        }
        { int bg = iniInt("Chain", "BackgroundFPS", 30); if (bg < 0) bg = 0; if (bg != g_bgLimit) { logf("background frame limit: %d fps (0 = off)", bg); InterlockedExchange(&g_bgLimit, bg); } }
        { int gs = iniInt("Fixes", "GameSpeed", 0) != 0; if (gs != g_gsWant) InterlockedExchange(&g_gsWant, gs); }
        int fl = iniInt("Chain", "FrameLimit", 0);
        int ov = frameLimitOverride();
        if (ov >= 0) fl = ov;
        if (fl < 0) fl = 0;
        if (fl > 1000) fl = 1000;
        InterlockedExchange(&g_csOverride, ov >= 0);
        InterlockedExchange(&g_fgCapOn, g_fgLive && ov < 0);  // frame generation's cap, unless the cutscene speed-up runs
        if (fl != g_frameLimit) {
            fl ? logf("frame limit %d fps%s", fl, ov >= 0 ? " (cutscene speed-up)" : "") : logf("frame limit off");
            InterlockedExchange(&g_frameLimit, fl);
        }
        float ll = iniFloat("Lights", "LampLimit", 0.0f);
        if (ll < 0.0f) ll = 0.0f;
        if (ll != g_ffLampLimit) { logf("per-pixel lamp limit: %g x the per-vertex lamp light (0 = off)", ll); g_ffLampLimit = ll; }
        { float k = iniFloat("Lights", "Highlights", 0.0f); if (k < 0.0f || k >= 0.98f) k = 0.0f;
          if (k != g_ffKnee) { logf("soft highlights: %s", k > 0 ? "lit colours roll off toward white from the knee" : "off (clipped, as the game)"); if (k > 0) logf("  knee %g", k); g_ffKnee = k; } }
        int sunpp = iniInt("Lights", "SunPerPixel", 1) != 0;
        if (sunpp != g_ffSunPP) { logf("directional lights %s", sunpp ? "per pixel" : "per vertex (lamps per pixel)"); InterlockedExchange(&g_ffSunPP, sunpp); }
        int fd = iniInt("Lights", "FogDepth", 0);
        if (fd != g_ffFogDepth) { logf("per-pixel fog depth: %s", fd == 2 ? "projected z/w" : "clip w"); InterlockedExchange(&g_ffFogDepth, fd); }
        if (ffpp != g_ffPerPixel) { logf("per-pixel fixed-function lighting %s", ffpp ? "on" : "off"); InterlockedExchange(&g_ffPerPixel, ffpp); }
        float lb = iniFloat("Bump", "LampBoost", 1.0f);
        if (lb < 0.0f) lb = 0.0f;
        if (lb > 50.0f) lb = 50.0f;
        if (lb != g_lampBoost) { logf("lamp boost %g", lb); g_lampBoost = lb; g_vsNeedWrite = true; InterlockedExchange(&g_lightsDirty, 1); }
        {   // [Bump] Ground (nmap.inc) and the normal map folder: files added or replaced -> rescan
            float gs = 0.0f;  // ground normal maps disabled: normal maps stay pure vanilla (user 11-21)
            if (gs < 0.0f) gs = 0.0f;
            if (gs > 4.0f) gs = 4.0f;
            if (gs != g_nmStrength) { logf("ground normal maps: strength %g%s", gs, gs > 0 ? "" : " (off)"); g_nmStrength = gs; }
            static FILETIME nmDirTime; char nd[MAX_PATH]; nmFolder(nd, sizeof(nd));
            WIN32_FILE_ATTRIBUTE_DATA a = {};
            if (nd[0]) GetFileAttributesExA(nd, GetFileExInfoStandard, &a);
            if (changed(nmDirTime, a.ftLastWriteTime)) InterlockedExchange(&g_nmRescan, 1);
        }
        if (pp != g_perPixel || lf != g_lampFade) {
            logf("per-pixel bump lighting %s, lamp fade %g", pp ? "on" : "off", lf);
            g_lampFade = lf; InterlockedExchange(&g_perPixel, pp);
        }
        if (bump != g_bumpStrength || amb != g_bumpAmbient) {
            logf("bump strength %g, ambient shading %g", bump, amb);
            g_bumpStrength = bump; g_bumpAmbient = amb;
            InterlockedExchange(&g_bumpDirty, 1);
        }
    }
}

// [Shadows] lift, bias and DrawLast.
static void settingsShadows() {
    if (g_ini[0]) {
        float lift = iniFloat("Shadows", "Lift", 0.05f);
        if (lift < 0.0f) lift = 0.0f;
        if (lift != g_shadowLift) { logf("shadow lift toward camera: %g (0 = depth bias)", lift); g_shadowLift = lift; }
        int sb = iniInt("Shadows", "Bias", 0);
        int ss = iniInt("Shadows", "SrcBlend", -1);
        int sd = iniInt("Shadows", "DestBlend", -1);
        float sl = iniFloat("Shadows", "Slope", 0.0f);
        int batch = iniInt("Shadows", "Batch", 0) != 0;
        { int c = iniInt("Debug", "BatchCensus", 0) != 0; if (c != (int)g_sbCensus) { logf("batch census %s", c ? "on" : "off"); g_sbCensus = c != 0; } }
        if (batch != g_sbOn) { logf("shadow batching: %s", batch ? "on" : "off"); g_sbOn = batch; }
        { int u = iniInt("Chain", "BatchUI", 0) != 0; if (u != g_uiOn) { logf("UI batching: %s", u ? "on" : "off"); g_uiOn = u; } }
        int last = iniInt("Shadows", "DrawLast", 0);
        if (last != g_shadowLast) { logf("shadows drawn last: %s", last ? "on" : "off"); g_shadowLast = last; if (last) g_deferLogFlushes = 6; }
        if (sl < 0.0f) sl = 0.0f;
        if (sb != g_shadowBias || ss != g_shadowSrc || sd != g_shadowDst || sl != g_shadowSlope) {
            logf("shadow lift: bias %d, slope %g for blend %d/%d", sb, sl, ss, sd);
            g_shadowSrc = ss; g_shadowDst = sd; g_shadowBias = sb; g_shadowSlope = sl;
        }
    }
}

// [AO], [Post] (glow filter, TAA, SMAA, grade), screen-space sun shadows and [Debug] DepthFreeze.
static void settingsPost() {
    if (g_ini[0]) {
        float ar = iniFloat("AO", "Radius", 1.0f), ai = iniFloat("AO", "Intensity", 1.0f), ab = iniFloat("AO", "Bias", 0.02f);
        float am = iniFloat("AO", "MaxPixels", 80.0f), afs = iniFloat("AO", "FadeStart", 60.0f), afe = iniFloat("AO", "FadeEnd", 120.0f);
        int ad = iniInt("AO", "Debug", 0);
        if (ar < 0.01f) ar = 0.01f;
        if (g_aoOn && (ar != g_aoRadius || ai != g_aoIntensity || ab != g_aoBias || am != g_aoMaxPx || afs != g_aoFadeStart || afe != g_aoFadeEnd || ad != g_aoDebug))
            logf("AO: radius %g, intensity %g, bias %g, max %g px, fade %g-%g%s", ar, ai, ab, am, afs, afe, ad ? ", debug view" : "");
        g_aoRadius = ar; g_aoIntensity = ai; g_aoBias = ab; g_aoMaxPx = am; g_aoFadeStart = afs; g_aoFadeEnd = afe; g_aoDebug = ad;
        g_pBloom = iniFloat("Post", "Bloom", 0); g_pThreshold = iniFloat("Post", "BloomThreshold", 0.75f);
        g_pKnee = iniFloat("Post", "BloomKnee", 0.25f); g_pSpread = iniFloat("Post", "BloomSpread", 0.7f);
        g_pSharpen = iniFloat("Post", "Sharpen", 0); g_pExposure = iniFloat("Post", "Exposure", 0);
        g_pContrast = iniFloat("Post", "Contrast", 1); g_pSaturation = iniFloat("Post", "Saturation", 1);
        g_pVibrance = iniFloat("Post", "Vibrance", 0); g_pGamma = iniFloat("Post", "Gamma", 1);
        g_pWarmth = iniFloat("Post", "Warmth", 0); g_pTint = iniFloat("Post", "Tint", 0); g_pDither = iniFloat("Post", "Dither", 1);
        int gf = iniInt("Post", "GlowFilter", 1);
        if (gf == 1) gf = GF_DEFAULT;  // 1 = averaged reads + linear; else bits: 2 averaged reads, 4 linear small-over-large, 8 settle hold
        gf &= GF_ALL;
        if (gf != g_gfOn) { logf("post: glow filter parts %d (2 averaged reads, 4 linear upscale, 8 settle hold)", gf); InterlockedExchange(&g_gfOn, gf); }
        float gg = iniFloat("Post", "GameGlow", 1.0f), gt = iniFloat("Post", "GlowTrail", 0.0f);
        if (gg != g_gfGain || gt != g_gfTrail) { logf("post: game glow %g, trail %g", gg, gt); g_gfGain = gg; g_gfTrail = gt; }
        int aa = iniInt("Post", "AA", 0);
        int taa = iniInt("Post", "TAA", 0) != 0;
        float tb = iniFloat("Post", "TAABlend", 0.1f);
        if (tb < 0.02f) tb = 0.02f;
        if (tb > 1.0f) tb = 1.0f;
        int tjv = iniInt("Post", "TAAJitterShaders", 0) != 0;
        if (tjv != g_taaJitterVS) { logf("post: TAA jitter on game vertex shaders %s", tjv ? "on" : "off (models not jittered)"); g_taaJitterVS = tjv; }
        if (taa != g_taaOn || tb != g_taaBlend) { logf("post: TAA %s (current frame weight %g)", taa ? "on" : "off", tb); g_taaOn = taa; g_taaBlend = tb; }
        int aq = iniInt("Post", "AAQuality", 2);
        if (aa != g_pAA || aq != g_pAAQuality) {
            static const char* qn[4] = { "low", "medium", "high", "ultra" };
            logf("post: anti-aliasing %s%s", aa ? "SMAA " : "off", aa ? qn[aq < 0 ? 0 : aq > 3 ? 3 : aq] : "");
            g_pAA = aa; g_pAAQuality = aq;
        }
        static float lastPost[13];
        float now[13] = { g_pBloom, g_pThreshold, g_pKnee, g_pSpread, g_pSharpen, g_pExposure, g_pContrast, g_pSaturation, g_pVibrance, g_pGamma, g_pWarmth, g_pTint, g_pDither };
        if (memcmp(now, lastPost, sizeof(now))) {
            memcpy(lastPost, now, sizeof(now));
            logf("post: bloom %g (threshold %g, knee %g, spread %g), sharpen %g, exposure %g, contrast %g, saturation %g, vibrance %g, gamma %g, warmth %g, tint %g, dither %g",
                now[0], now[1], now[2], now[3], now[4], now[5], now[6], now[7], now[8], now[9], now[10], now[11], now[12]);
        }
        {
            int sc = iniInt("Shadows", "Screen", 0) != 0;
            float st = iniFloat("Shadows", "ScreenStrength", 0.5f), sl = iniFloat("Shadows", "ScreenLength", 3.0f);
            float sth = iniFloat("Shadows", "ScreenThickness", 1.5f), sb = iniFloat("Shadows", "ScreenBias", 0.05f);
            if (sc != g_ssOn || st != g_ssStrength || sl != g_ssLength || sth != g_ssThickness || sb != g_ssBias)
                logf("screen-space sun shadows %s: strength %g, length %g, thickness %g, bias %g", sc ? "on" : "off", st, sl, sth, sb);
            g_ssOn = sc; g_ssStrength = st; g_ssLength = sl; g_ssThickness = sth; g_ssBias = sb;
        }
        int fr = iniInt("Debug", "DepthFreeze", 1);
        if (fr != g_depthFreezeAt) { logf("depth freeze after %d clears", fr); g_depthFreezeAt = fr; }
    }
}

// Trigger files (d3d9_list.txt, d3d9_readbacks.txt, d3d9_rbshot.txt, d3d9_fgshot.txt, d3d9_profile,
// d3d9_framelog, d3d9_capture): most are per character under %LOCALAPPDATA%\FFXIChain too, and most are
// consumed (deleted) when seen.
static void settingsTriggers() {
    FILE* f;
    char list[MAX_PATH], mine[MAX_PATH];
    controlPath(list, "d3d9_list.txt");
    if (characterControl("d3d9_list", mine)) strcpy_s(list, mine);
    if (GetFileAttributesA(list) != INVALID_FILE_ATTRIBUTES) {
        strcpy_s(g_listFile, list);
        InterlockedExchange(&g_listDirty, 1);
    }
#ifdef FFXICHAIN_MERGED
    { static char lastNote[256]; if (strcmp(lastNote, g_squareNote)) { strcpy_s(lastNote, g_squareNote); if (g_squareNote[0]) logf("%s", g_squareNote); } }
#endif
    char rbl[MAX_PATH]; controlPath(rbl, "d3d9_readbacks.txt");
    if (characterControl("d3d9_readbacks", mine)) strcpy_s(rbl, mine);
    if (GetFileAttributesA(rbl) != INVALID_FILE_ATTRIBUTES) { DeleteFileA(rbl); g_rbList.clear(); g_rbListFrames = 0; g_rbListUntil = GetTickCount() + 2000; logf("listing readback tests for 2 seconds"); }
    char rbs[MAX_PATH]; controlPath(rbs, "d3d9_rbshot.txt");
    if (characterControl("d3d9_rbshot", mine)) strcpy_s(rbs, mine);
    if (GetFileAttributesA(rbs) != INVALID_FILE_ATTRIBUTES) { DeleteFileA(rbs); InterlockedExchange(&g_rbsWant, 1); logf("rbshot armed"); }
        { char fs[MAX_PATH]; controlPath(fs, "d3d9_fgshot.txt"); if (GetFileAttributesA(fs) != INVALID_FILE_ATTRIBUTES) { DeleteFileA(fs); InterlockedExchange(&g_fgShotWant, 4); logf("frame generation capture armed (4 frames)"); } }
    char pf[MAX_PATH]; controlPath(pf, "d3d9_profile");
    if (characterControl("d3d9_profile", mine)) strcpy_s(pf, mine);
    if (GetFileAttributesA(pf) != INVALID_FILE_ATTRIBUTES) { DeleteFileA(pf); profileRun(); }
    char fl[MAX_PATH]; controlPath(fl, "d3d9_framelog");
    if (GetFileAttributesA(fl) != INVALID_FILE_ATTRIBUTES) { DeleteFileA(fl); InterlockedExchange(&g_flArm, 1); logf("frame log armed"); }
    char cap[MAX_PATH]; controlPath(cap, "d3d9_capture");
    if (g_rdoc && (f = _fsopen(cap, "r", _SH_DENYNO))) {
        int frames = 1;
        if (fscanf_s(f, "%d", &frames) < 1 || frames < 1 || frames > 60) frames = 1;
        fclose(f); DeleteFileA(cap);
        g_rdoc->TriggerMultiFrameCapture((uint32_t)frames);
        logf("RenderDoc capture of %d frame(s) triggered", frames);
    }
}

// The settings thread: every half second re-reads the ini (live settings) and looks for trigger files.
// It only ever stores values and raises dirty flags; the render thread acts on them.
static DWORD WINAPI settingsThread(LPVOID) {
    g_rulesTime = writeTime("d3d9_rules.txt"); g_hideTime = writeTime("d3d9_hide.txt");
    for (;;) {
        settingsCharacterIni();
        settingsLights();
        settingsBias();
        settingsWatchFiles();
        settingsRendering();
        settingsShadows();
        settingsPost();
        settingsTriggers();
        Sleep(500);
    }
}
