// Glow call log ([Debug] GlowLog, live, default 0: costs ~25% of the game thread in busy zones): FFXI's glow pass comes and goes as glowing things enter and
// leave the view. Each frame the calls that make up the glow are collected in order (render-target switches, clears,
// StretchRects, and every draw into a target smaller than 1024 or reading a render-target texture: state, the first
// vertices of user-pointer draws, and what the glow filter did). When the pass starts or stops, the frame before,
// that frame and the 3 after are written to d3d9bias.log ("glow log:"), for the first 40 transitions. During the
// first 10, the small glow texture laid over the scene is saved each frame as glowlog_<n>_<frame>_<k>.bmp
// (colour left, alpha right) next to the log.
// Two more triggers below (glow content jumps, screen blinks) run only while the glow log is on; both were
// built to catch the glow going wrong for a single frame.
static volatile LONG g_glOn = 0;  // set by the settings thread
static std::string g_glCur, g_glPrev, g_glLast;  // this frame's glow calls, the previous frame's, and the last line (to fold repeats)
static unsigned g_glRepeat;
static bool g_glPrevPass;  // the glow pass ran last frame
static int g_glAfter, g_glTransitions, g_glDumpSet, g_glDumpK;  // frames still to log after a transition; transitions logged; glow pass being saved; pictures this frame
static unsigned g_glDumpStart = ~0u;  // frame of the pass start being dumped

// A run of identical lines is written once, with a count.
static void glFlushRepeat() {
    if (g_glRepeat > 1) { char b[48]; sprintf_s(b, "      (last line x%u)\n", g_glRepeat); g_glCur += b; }
    g_glRepeat = 0;
}

// One line into this frame's glow calls.
static void glLine(const char* fmt, ...) {
    if (!g_glOn) return;
    char msg[600];
    va_list a; va_start(a, fmt); vsprintf_s(msg, fmt, a); va_end(a);
    if (g_glLast == msg) { g_glRepeat++; return; }
    glFlushRepeat();
    g_glLast = msg; g_glRepeat = 1;
    g_glCur += "    "; g_glCur += msg; g_glCur += "\n";
}

// Saves a small A8R8G8B8 render-target texture as a BMP twice as wide, colour on the left and alpha as grey on
// the right. Reads the GPU synchronously, which is fine for a handful of debug pictures.
static void glDumpTex(IDirect3DDevice9* dev, IDirect3DTexture9* tex) {
    IDirect3DSurface9* s = 0;
    if (FAILED(tex->GetSurfaceLevel(0, &s)) || !s) return;
    D3DSURFACE_DESC d; s->GetDesc(&d);
    IDirect3DSurface9* mem = 0;
    if (d.Width <= 1024 && d.Format == D3DFMT_A8R8G8B8 &&
        SUCCEEDED(dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &mem, 0)) && mem) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(dev->GetRenderTargetData(s, mem)) && SUCCEEDED(mem->LockRect(&lr, 0, D3DLOCK_READONLY))) {
            char name[96]; sprintf_s(name, "glowlog_%d_%u_%d.bmp", g_glDumpSet, g_frameCounter, g_glDumpK++);
            char path[MAX_PATH]; controlPath(path, name);
            if (FILE* f = _fsopen(path, "wb", _SH_DENYNO)) {
                UINT w2 = d.Width * 2, row = (w2 * 3 + 3) & ~3u;
                BITMAPFILEHEADER fh = { 0x4D42, (DWORD)(54 + row * d.Height), 0, 0, 54 };
                BITMAPINFOHEADER ih = { 40, (LONG)w2, (LONG)d.Height, 1, 24 };
                fwrite(&fh, sizeof(fh), 1, f); fwrite(&ih, sizeof(ih), 1, f);
                std::vector<BYTE> line(row);
                for (int y = (int)d.Height - 1; y >= 0; y--) {
                    const BYTE* p = (const BYTE*)lr.pBits + y * lr.Pitch;
                    for (UINT x = 0; x < d.Width; x++) {
                        memcpy(&line[x * 3], p + x * 4, 3);
                        memset(&line[(d.Width + x) * 3], p[x * 4 + 3], 3);
                    }
                    fwrite(line.data(), 1, row, f);
                }
                fclose(f);
                glLine("saved %s", name);
            }
            mem->UnlockRect();
        }
        mem->Release();
    }
    s->Release();
}

// Called from the SetRenderTarget, Clear and StretchRect hooks. Clears of the back buffer are not glow.
static void glSetRT(UINT w, UINT h, bool back) { glLine("SetRenderTarget %ux%u%s", w, h, back ? " [back buffer]" : ""); }
static void glClear(DWORD flags, D3DCOLOR c) { if (!g_rtIsBack) glLine("Clear flags 0x%lx colour %08lx on %ux%u", flags, c, g_rtW, g_rtH); }
static void glStretch(IDirect3DSurface9* s, IDirect3DSurface9* d) {
    if (!g_glOn) return;
    D3DSURFACE_DESC a = {}, b = {};
    if (s) s->GetDesc(&a);
    if (d) d->GetDesc(&b);
    glLine("StretchRect %ux%u -> %ux%u", a.Width, a.Height, b.Width, b.Height);
}


// Content trigger: the alpha-tested opaque glow draw (blend off, alpha test on, small render-target texture over a
// large target) shows the texels whose alpha passes the game's test. Each frame those textures are read back (into a
// ring, locked 2 frames later so the game never waits) and counted: texels over the alpha reference, mean colour.
// A jump (many more texels passing, or the mean brightness doubling) logs the last 30 frames of counts and saves the
// frame and the one before as glowjump_<n>_<frame>_<k>_<now|before>.bmp. First 20 jumps.
#define GS_RING 4
#define GS_PER 3
static IDirect3DSurface9* g_gsMem[GS_RING][GS_PER];  // ring slot (frame % GS_RING) x draw index within the frame
static UINT g_gsW, g_gsH;
static unsigned g_gsFrame[GS_RING]; static int g_gsN[GS_RING]; static DWORD g_gsRef[GS_RING][GS_PER];  // frame each slot holds, copies in it, the alpha reference each was drawn with
static int g_gsJumps; static unsigned g_gsAfter;  // jumps so far; frames still logged in detail after the last one
struct GsStat { unsigned frame; int k; unsigned pass; float luma, alpha; };
static std::deque<GsStat> g_gsHist;  // last 90 entries: 30 frames at up to 3 draws
static GsStat g_gsPrev[GS_PER]; static bool g_gsHavePrev[GS_PER];  // per draw index: the previous frame's numbers
static std::string* gsCallsOf(unsigned frame);  // the glow calls of a recent frame (screen blink ring), or 0

// Queues the copy of one alpha-tested glow texture for this frame (at most 3 a frame, up to 512 wide). A size
// change frees the whole ring, since every copy has to match the texture.
static void gsCapture(IDirect3DDevice9* d, IDirect3DTexture9* tex, DWORD aref) {
    if (g_gsJumps >= 20) return;
    int slot = g_frameCounter % GS_RING;
    if (g_gsFrame[slot] != g_frameCounter) { g_gsFrame[slot] = g_frameCounter; g_gsN[slot] = 0; }
    int k = g_gsN[slot];
    if (k >= GS_PER) return;
    IDirect3DSurface9* s = 0;
    if (FAILED(tex->GetSurfaceLevel(0, &s)) || !s) return;
    D3DSURFACE_DESC sd; s->GetDesc(&sd);
    if (sd.Format != D3DFMT_A8R8G8B8 || sd.Width > 512) { s->Release(); return; }
    if (g_gsW != sd.Width || g_gsH != sd.Height) {
        for (auto& r : g_gsMem) for (auto& m : r) if (m) { m->Release(); m = 0; }
        g_gsW = sd.Width; g_gsH = sd.Height;
    }
    IDirect3DSurface9*& m = g_gsMem[slot][k];
    if (!m && FAILED(d->CreateOffscreenPlainSurface(sd.Width, sd.Height, sd.Format, D3DPOOL_SYSTEMMEM, &m, 0))) { m = 0; s->Release(); return; }
    if (SUCCEEDED(d->GetRenderTargetData(s, m))) { g_gsRef[slot][k] = aref; g_gsN[slot] = k + 1; }
    s->Release();
}

// One captured copy as a BMP (colour left, alpha right).
static void gsSave(int slot, int k, const char* tag) {
    IDirect3DSurface9* m = g_gsMem[slot][k];
    D3DLOCKED_RECT lr;
    if (!m || FAILED(m->LockRect(&lr, 0, D3DLOCK_READONLY))) return;
    char name[96]; sprintf_s(name, "glowjump_%d_%u_%d_%s.bmp", g_gsJumps, g_gsFrame[slot], k, tag);
    char path[MAX_PATH]; controlPath(path, name);
    if (FILE* f = _fsopen(path, "wb", _SH_DENYNO)) {
        UINT w = g_gsW, h = g_gsH, w2 = w * 2, row = (w2 * 3 + 3) & ~3u;
        BITMAPFILEHEADER fh = { 0x4D42, (DWORD)(54 + row * h), 0, 0, 54 };
        BITMAPINFOHEADER ih = { 40, (LONG)w2, (LONG)h, 1, 24 };
        fwrite(&fh, sizeof(fh), 1, f); fwrite(&ih, sizeof(ih), 1, f);
        std::vector<BYTE> line(row);
        for (int y = (int)h - 1; y >= 0; y--) {
            const BYTE* p = (const BYTE*)lr.pBits + y * lr.Pitch;
            for (UINT x = 0; x < w; x++) { memcpy(&line[x * 3], p + x * 4, 3); memset(&line[(w + x) * 3], p[x * 4 + 3], 3); }
            fwrite(line.data(), 1, row, f);
        }
        fclose(f);
        logf("glow jump: saved %s", name);
    }
    m->UnlockRect();
}

// Present: analyse the frame captured 2 frames ago. Each draw index is compared with the same index the frame
// before, both ways (a jump up or down counts). The glow calls of the jump frame and the one before come from
// the screen blink ring (gsCallsOf); the 10 frames after a jump are logged in detail.
static void gsPresent() {
    if (g_gsJumps >= 20) return;
    unsigned fr = g_frameCounter - 2;
    int slot = fr % GS_RING;
    if (g_gsFrame[slot] != fr) return;
    for (int k = 0; k < g_gsN[slot]; k++) {
        IDirect3DSurface9* m = g_gsMem[slot][k];
        D3DLOCKED_RECT lr;
        if (!m || FAILED(m->LockRect(&lr, 0, D3DLOCK_READONLY))) continue;
        unsigned pass = 0; double luma = 0, alpha = 0; DWORD ref = g_gsRef[slot][k];
        for (UINT y = 0; y < g_gsH; y++) {
            const BYTE* p = (const BYTE*)lr.pBits + y * lr.Pitch;
            for (UINT x = 0; x < g_gsW; x++, p += 4) { if (p[3] > ref) pass++; luma += p[0] * 0.11 + p[1] * 0.59 + p[2] * 0.3; alpha += p[3]; }
        }
        m->UnlockRect();
        double n = (double)g_gsW * g_gsH;
        GsStat st = { fr, k, pass, (float)(luma / n), (float)(alpha / n) };
        g_gsHist.push_back(st);
        if (g_gsHist.size() > 90) g_gsHist.pop_front();
        if (g_gsAfter) logf("glow jump:   frame %u draw %d: %u texels over alpha %lu, mean luma %.2f, mean alpha %.2f", fr, k, pass, ref, st.luma, st.alpha);
        bool jump = false;
        if (g_gsHavePrev[k]) {
            const GsStat& p = g_gsPrev[k];
            jump = (pass > 200 && pass > p.pass * 4 + 50) || (st.luma > 2.0f && st.luma > p.luma * 2.0f + 0.5f) ||
                   (p.pass > 200 && p.pass > pass * 4 + 50) || (p.luma > 2.0f && p.luma > st.luma * 2.0f + 0.5f);
        }
        if (jump && !g_gsAfter) {
            g_gsJumps++;
            logf("glow jump %d at frame %u draw %d (glow filter parts %ld): last frames:", g_gsJumps, fr, k, (long)g_gfOn);
            for (auto& h : g_gsHist)
                logf("glow jump:   frame %u draw %d: %u texels over the alpha reference, mean luma %.2f, mean alpha %.2f", h.frame, h.k, h.pass, h.luma, h.alpha);
            gsSave(slot, k, "now");
            int ps = (fr - 1) % GS_RING;
            if (g_gsFrame[ps] == fr - 1 && k < g_gsN[ps]) gsSave(ps, k, "before");
            for (unsigned f2 = fr - 1; f2 != fr + 1; f2++) {
                std::string* c = gsCallsOf(f2);
                logf("glow jump %d: glow calls of frame %u%s:\n%s", g_gsJumps, f2, f2 == fr ? " (jump)" : " (before)", c ? c->c_str() : "    (not kept)\n");
            }
            g_gsAfter = 10;
        }
        g_gsPrev[k] = st; g_gsHavePrev[k] = true;
    }
    if (g_gsAfter) g_gsAfter--;
}

// After the glow filter decided (skip = draw held back). Two jobs: an alpha-tested opaque draw of a small
// render-target texture onto a big target goes to the content trigger, and any draw that belongs to the glow
// is logged with its whole state. Those Get*State calls and the sprintf are what make the log expensive.
static void glDraw(void* dev, UINT prims, bool skip) {
    if (!g_glOn) return;
    IDirect3DDevice9* d = (IDirect3DDevice9*)dev;
    D3DSURFACE_DESC td = {};
    bool rtTex = g_curBase && g_curBase->GetType() == D3DRTYPE_TEXTURE &&
        SUCCEEDED(((IDirect3DTexture9*)g_curBase)->GetLevelDesc(0, &td)) && (td.Usage & D3DUSAGE_RENDERTARGET);
    if (rtTex && td.Width <= 512 && g_rtW >= 1024) {
        DWORD ab0, at0, ar0;
        d->GetRenderState(D3DRS_ALPHABLENDENABLE, &ab0); d->GetRenderState(D3DRS_ALPHATESTENABLE, &at0); d->GetRenderState(D3DRS_ALPHAREF, &ar0);
        if (!ab0 && at0) gsCapture(d, (IDirect3DTexture9*)g_curBase, ar0);
    }
    // not glow: neither reads a render-target texture nor draws into a small offscreen target
    if (!rtTex && (g_rtIsBack || g_rtW >= 1024)) return;
    DWORD ab, sb, db, op, at, ar, cw, tf, c0, a0, mag, mn, ca1, ca2, aa1, aa2, af;
    d->GetRenderState(D3DRS_ALPHAFUNC, &af);
    d->GetRenderState(D3DRS_ALPHABLENDENABLE, &ab); d->GetRenderState(D3DRS_SRCBLEND, &sb); d->GetRenderState(D3DRS_DESTBLEND, &db);
    d->GetRenderState(D3DRS_BLENDOP, &op); d->GetRenderState(D3DRS_ALPHATESTENABLE, &at); d->GetRenderState(D3DRS_ALPHAREF, &ar);
    d->GetRenderState(D3DRS_COLORWRITEENABLE, &cw); d->GetRenderState(D3DRS_TEXTUREFACTOR, &tf);
    d->GetTextureStageState(0, D3DTSS_COLOROP, &c0); d->GetTextureStageState(0, D3DTSS_ALPHAOP, &a0);
    d->GetTextureStageState(0, D3DTSS_COLORARG1, &ca1); d->GetTextureStageState(0, D3DTSS_COLORARG2, &ca2);
    d->GetTextureStageState(0, D3DTSS_ALPHAARG1, &aa1); d->GetTextureStageState(0, D3DTSS_ALPHAARG2, &aa2);
    d->GetSamplerState(0, D3DSAMP_MAGFILTER, &mag); d->GetSamplerState(0, D3DSAMP_MINFILTER, &mn);
    char tex[64];
    if (rtTex) sprintf_s(tex, "rt-texture %p %ux%u", (void*)g_curBase, td.Width, td.Height);
    else sprintf_s(tex, "texture %08lx", g_curBase ? curTex() : 0);
    char verts[200] = "";
    // user-pointer draws: the first floats of vertices 0 and 2; the pointer is the game's, so guarded
    if (g_drawIsUP && g_glUPV && g_glUPStride >= 16) {
        __try {
            const float* v = (const float*)g_glUPV; UINT fl = g_glUPStride / 4; if (fl > 6) fl = 6;
            int o = sprintf_s(verts, " v0(");
            for (UINT i = 0; i < fl; i++) o += sprintf_s(verts + o, sizeof(verts) - o, i ? " %.4g" : "%.4g", v[i]);
            o += sprintf_s(verts + o, sizeof(verts) - o, ") v2(");
            const float* w = (const float*)((const BYTE*)g_glUPV + 2 * g_glUPStride);
            for (UINT i = 0; i < fl; i++) o += sprintf_s(verts + o, sizeof(verts) - o, i ? " %.4g" : "%.4g", w[i]);
            sprintf_s(verts + o, sizeof(verts) - o, ")");
        } __except (EXCEPTION_EXECUTE_HANDLER) { strcpy_s(verts, " v?"); }
    }
    glLine("draw%s %u tris %s -> %ux%u%s | blend %lu %lu/%lu op %lu, atest %lu f%lu ref %lu, cwrite %lx, tfactor %08lx, stage0 c%lu(%lu,%lu) a%lu(%lu,%lu), filter %lu/%lu%s | %s%s",
        g_drawIsUP ? " UP" : "", prims, tex, g_rtW, g_rtH, g_rtIsBack ? " [back]" : "", ab, sb, db, op, at, af, ar, cw, tf, c0, ca1, ca2, a0, aa1, aa2,
        mag, mn, verts, skip ? "HELD BACK " : "", g_gfAct);
    // the glow texture laid over the scene, for the first 5 frames of the first 10 passes
    if (rtTex && td.Width <= 512 && g_rtW >= 1024 && g_gfPassFrame == g_frameCounter && g_gfStreak <= 5) {
        if (g_gfStreak == 1 && g_glDumpStart != g_frameCounter) { g_glDumpStart = g_frameCounter; g_glDumpSet++; }
        if (g_glDumpSet >= 1 && g_glDumpSet <= 10 && g_glDumpK < 8) glDumpTex(d, (IDirect3DTexture9*)g_curBase);
    }
}


// Screen blink trigger: every frame a 480x270 copy of the finished back buffer is read back (ring, analysed 3 frames
// later so nothing waits). A frame that differs strongly from both neighbours while the neighbours are close to each
// other (a single wrong frame, not a camera pan) is logged ("screen blink"), the three frames are saved as
// screenblink_<n>_<frame>_<before|BLINK|after>.bmp, and the glow calls of those frames are written. First 20.
// The ring also keeps each frame's glow calls, which the content trigger above borrows.
#define FS_RING 8
#define FS_W 480
#define FS_H 270
static IDirect3DSurface9* g_fsRT;  // the back buffer is shrunk into this before the copy to system memory
static IDirect3DSurface9* g_fsMem[FS_RING];
static unsigned g_fsFrame[FS_RING] = { ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u };
static std::string g_fsCalls[FS_RING];
static int g_fsBlinks, g_fsFails;  // after 3 failed copies the trigger stays off
static unsigned g_fsLastBlink;

// The glow calls of a recent frame if it is still in the ring, else 0.
static std::string* gsCallsOf(unsigned frame) {
    int slot = frame % FS_RING;
    return g_fsFrame[slot] == frame ? &g_fsCalls[slot] : 0;
}

// Called on device Reset: the surfaces are recreated on the next capture.
static void fsRelease() {
    if (g_fsRT) { g_fsRT->Release(); g_fsRT = 0; }
    for (auto& m : g_fsMem) if (m) { m->Release(); m = 0; }
    for (auto& f : g_fsFrame) f = ~0u;
}

// Shrinks the finished back buffer into the small target and queues its copy to system memory.
static void fsCapture(IDirect3DDevice9* d) {
    if (g_fsBlinks >= 20 || g_fsFails > 3) return;
    int slot = g_frameCounter % FS_RING;
    g_fsFrame[slot] = ~0u;
    if (!g_fsRT && FAILED(d->CreateRenderTarget(FS_W, FS_H, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &g_fsRT, 0))) { g_fsRT = 0; g_fsFails++; return; }
    if (!g_fsMem[slot] && FAILED(d->CreateOffscreenPlainSurface(FS_W, FS_H, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &g_fsMem[slot], 0))) { g_fsMem[slot] = 0; g_fsFails++; return; }
    IDirect3DSurface9* bb = 0;
    if (FAILED(d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return;
    bool ok = SUCCEEDED(o_StretchRect(d, bb, 0, g_fsRT, 0, D3DTEXF_LINEAR)) && SUCCEEDED(d->GetRenderTargetData(g_fsRT, g_fsMem[slot]));
    bb->Release();
    if (!ok) { if (++g_fsFails > 3) logf("screen blink trigger: back buffer copy failed, off"); return; }
    g_fsFrame[slot] = g_frameCounter;
    g_fsCalls[slot] = g_glCur;
}

// mean absolute difference (0-255) between two captured frames; every second pixel each way is plenty
static double fsDiff(const BYTE* a, int pa, const BYTE* b, int pb) {
    double sum = 0;
    for (int y = 0; y < FS_H; y += 2) {
        const BYTE* p = a + y * pa; const BYTE* q = b + y * pb;
        for (int x = 0; x < FS_W; x += 2) { const BYTE* u = p + x * 4; const BYTE* v = q + x * 4; sum += abs(u[0] - v[0]) + abs(u[1] - v[1]) + abs(u[2] - v[2]); }
    }
    return sum / (3.0 * (FS_W / 2) * (FS_H / 2));
}
// mean luma of a captured frame, same sampling
static double fsLuma(const BYTE* a, int pa) {
    double sum = 0;
    for (int y = 0; y < FS_H; y += 2) for (int x = 0; x < FS_W; x += 2) { const BYTE* u = a + y * pa + x * 4; sum += u[0] * 0.11 + u[1] * 0.59 + u[2] * 0.3; }
    return sum / ((FS_W / 2) * (FS_H / 2));
}

// One captured frame as a BMP.
static void fsSave(const BYTE* a, int pa, unsigned frame, const char* tag) {
    char name[96]; sprintf_s(name, "screenblink_%d_%u_%s.bmp", g_fsBlinks, frame, tag);
    char path[MAX_PATH]; controlPath(path, name);
    FILE* f = _fsopen(path, "wb", _SH_DENYNO);
    if (!f) return;
    UINT row = (FS_W * 3 + 3) & ~3u;
    BITMAPFILEHEADER fh = { 0x4D42, (DWORD)(54 + row * FS_H), 0, 0, 54 };
    BITMAPINFOHEADER ih = { 40, FS_W, FS_H, 1, 24 };
    fwrite(&fh, sizeof(fh), 1, f); fwrite(&ih, sizeof(ih), 1, f);
    std::vector<BYTE> line(row);
    for (int y = FS_H - 1; y >= 0; y--) { const BYTE* p = a + y * pa; for (int x = 0; x < FS_W; x++) memcpy(&line[x * 3], p + x * 4, 3); fwrite(line.data(), 1, row, f); }
    fclose(f);
    logf("screen blink: saved %s", name);
}

// Looks at the frame 3 back now that both its neighbours are in. A blink: more than 12 away from the nearer
// neighbour and over 3x (+6) the neighbours' own difference; at most one every 5 frames.
static void fsAnalyse() {
    if (g_fsBlinks >= 20) return;
    unsigned c = g_frameCounter - 3;
    int s0 = (c - 1) % FS_RING, s1 = c % FS_RING, s2 = (c + 1) % FS_RING;
    if (g_frameCounter < 4 || g_fsFrame[s0] != c - 1 || g_fsFrame[s1] != c || g_fsFrame[s2] != c + 1) return;
    if (!g_fsMem[s0] || !g_fsMem[s1] || !g_fsMem[s2]) return;
    D3DLOCKED_RECT l0, l1, l2;
    if (FAILED(g_fsMem[s0]->LockRect(&l0, 0, D3DLOCK_READONLY))) return;
    if (FAILED(g_fsMem[s1]->LockRect(&l1, 0, D3DLOCK_READONLY))) { g_fsMem[s0]->UnlockRect(); return; }
    if (FAILED(g_fsMem[s2]->LockRect(&l2, 0, D3DLOCK_READONLY))) { g_fsMem[s0]->UnlockRect(); g_fsMem[s1]->UnlockRect(); return; }
    const BYTE* a = (const BYTE*)l0.pBits; const BYTE* b = (const BYTE*)l1.pBits; const BYTE* e = (const BYTE*)l2.pBits;
    double dab = fsDiff(a, l0.Pitch, b, l1.Pitch), dbe = fsDiff(b, l1.Pitch, e, l2.Pitch), dae = fsDiff(a, l0.Pitch, e, l2.Pitch);
    double lo = dab < dbe ? dab : dbe;
    if (lo > 12.0 && lo > 3.0 * dae + 6.0 && (!g_fsBlinks || c - g_fsLastBlink > 5)) {
        g_fsBlinks++; g_fsLastBlink = c;
        logf("screen blink %d at frame %u (glow filter parts %ld): differs from the frame before by %.1f and after by %.1f, those two differ by %.1f; mean luma %.1f / %.1f / %.1f",
            g_fsBlinks, c, (long)g_gfOn, dab, dbe, dae, fsLuma(a, l0.Pitch), fsLuma(b, l1.Pitch), fsLuma(e, l2.Pitch));
        fsSave(a, l0.Pitch, c - 1, "before"); fsSave(b, l1.Pitch, c, "BLINK"); fsSave(e, l2.Pitch, c + 1, "after");
        logf("screen blink %d: glow calls of frame %u (before):\n%s", g_fsBlinks, c - 1, g_fsCalls[s0].c_str());
        logf("screen blink %d: glow calls of frame %u (BLINK):\n%s", g_fsBlinks, c, g_fsCalls[s1].c_str());
        logf("screen blink %d: glow calls of frame %u (after):\n%s", g_fsBlinks, c + 1, g_fsCalls[s2].c_str());
    }
    g_fsMem[s0]->UnlockRect(); g_fsMem[s1]->UnlockRect(); g_fsMem[s2]->UnlockRect();
}

// Present: flush around pass starts/stops. On a start or stop the previous frame and this one are written,
// then the next 3 (g_glAfter = 4 counts this frame too). This frame's calls then become the previous frame's.
static void glPresent(IDirect3DDevice9* dev) {
    if (g_glOn) { gsPresent(); glFlushRepeat(); g_glLast.clear(); fsCapture(dev); fsAnalyse(); }
    bool pass = g_gfPassFrame == g_frameCounter;
    if (!g_glOn) { g_glCur.clear(); return; }
    glFlushRepeat(); g_glLast.clear();
    bool transition = pass != g_glPrevPass;
    if (g_glTransitions < 40 && (transition || g_glAfter > 0)) {
        if (transition) {
            g_glTransitions++;
            logf("glow log: glow pass %s (transition %d) - previous frame %u:", pass ? "STARTED" : "STOPPED", g_glTransitions, g_frameCounter - 1);
            logf("%s", g_glPrev.empty() ? "    (no glow calls)\n" : g_glPrev.c_str());
            g_glAfter = 4;
        }
        logf("glow log: frame %u (glow pass %s):\n%s", g_frameCounter, pass ? "ran" : "absent", g_glCur.empty() ? "    (no glow calls)\n" : g_glCur.c_str());
        g_glAfter--;
    }
    g_glDumpK = 0;
    g_glPrev.swap(g_glCur); g_glCur.clear();
    g_glPrevPass = pass;
}
