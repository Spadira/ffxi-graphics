// Temporal anti-aliasing ([Post] TAA = 1, TAABlend = weight of the current frame, both live).
// Jitter: every frame the scene's projection is moved by a sub-pixel Halton(2,3) offset, both where the
// game sets it (SetTransform PROJECTION, fixed-function draws) and in the game's own vertex shaders, whose
// constants c0-c3 are the clip-space rows (only when c3 is a perspective row, so 2D and UI are left alone).
// Resolve (post.inc, taa.hlsl): the scene is blended with the history of earlier frames, reprojected with
// the scene depth and the previous frame's unjittered camera.
// This file owns the jitter side, the per-frame scene camera pick (also used by AO and frame generation),
// a couple of 4x4 matrix helpers, and the SetStreamSource hook (it tracks stream 0 for the moving-geometry test).
static volatile int g_taaOn;
static volatile float g_taaBlend = 0.1f;
// [Post] TAAJitterShaders (live, default 0): also jitter draws made with the game's own vertex shaders
// (characters and other animated models). TAA cannot follow their animation (no motion vectors), so
// jittering them shows as half-pixel shaking; unjittered they stay still and only miss TAA's smoothing.
static volatile int g_taaJitterVS;
static unsigned g_taaVSJittered;           // shader transform uploads jittered (log)
// Moving geometry is drawn without jitter: FFXI animates characters on the CPU and rewrites their vertex
// buffers every frame, and effects come as user-pointer draws. TAA cannot follow that motion, so jittering
// it shows as shaking. A depth-writing draw whose vertex buffer was written in the last 2 frames, or a
// depth-writing user-pointer draw, gets the unjittered projection; static scenery keeps the jitter (and TAA's
// smoothing). Draws without depth writes (shadow decals, effects) keep the jitter of the ground they lie on:
// a decal unjittered on jittered ground would flicker against it.
static std::unordered_map<void*, unsigned> g_vbWritten;  // vertex buffer -> frame of its last write
static void* g_curVB;                                     // stream 0
static bool g_drawIsUP, g_projJitteredNow;
static unsigned g_taaFrameNo, g_taaDynDraws, g_taaStaticDraws;
// Called from the vertex buffer Lock hook (perf.inc) for every non-read-only lock.
static void taaBufferWritten(void* buf) { g_vbWritten[buf] = g_taaFrameNo; }
static unsigned g_taaIndex;                // frame index into the 8-step Halton sequence
static UINT g_taaW = 1920, g_taaH = 1080;  // scene target size, from the last resolve
static float g_taaJx, g_taaJy;             // this frame's jitter in NDC
static D3DMATRIX g_taaLastProj;            // the game's last perspective projection, unjittered
static bool g_taaHaveProj, g_taaWasOn;
static bool g_taaSceneDone;                // the scene was handed over: no jitter for the rest of the frame (composite, UI)
// The camera of the main scene: view and (unjittered) projection at the last perspective draw into a
// full-size target, so small passes drawn with other cameras (shadows, reflections) are not used.
static double g_sceneView[16], g_sceneProj[16];
static bool g_sceneCamValid;
// Cameras seen in this frame's scene draws, with draw counts; the scene camera is the most used one.
struct SceneCam { DWORD hash; unsigned draws; double view[16], proj[16]; };
static SceneCam g_sceneCams[8];
static int g_sceneCamCount, g_sceneCamMaxDistinct;
static DWORD g_sceneCamHash;               // the camera picked last frame
static unsigned g_sceneCamSwitches;        // picks that changed camera (log)
static unsigned g_taaShiftFrames;          // frames whose centre shift was over 1 pixel (log)
// Called from beforeDraw for every perspective draw into a target at least 640 wide. Counts the draw
// against its camera; cameras are told apart by an FNV-1a hash of view (as floats) and projection.
// Past 8 distinct cameras in a frame the extras are not counted.
static void sceneCamDraw(const double* view, const float* proj) {
    DWORD h = 2166136261u;
    for (int i = 0; i < 16; i++) { float f = (float)view[i]; h = (h ^ *(DWORD*)&f) * 16777619u; h = (h ^ *(const DWORD*)&proj[i]) * 16777619u; }
    for (int i = 0; i < g_sceneCamCount; i++) if (g_sceneCams[i].hash == h) { g_sceneCams[i].draws++; return; }
    if (g_sceneCamCount >= 8) return;
    SceneCam& c = g_sceneCams[g_sceneCamCount++];
    c.hash = h; c.draws = 1;
    memcpy(c.view, view, sizeof(c.view));
    for (int i = 0; i < 16; i++) c.proj[i] = proj[i];
}
// At scene end: the most used camera becomes the scene camera; the table restarts for the next frame.
// Last frame's camera is kept while it still has at least half the winner's draws, so cameras with similar
// draw counts (FFXI draws distance ranges with different projections) do not flip from frame to frame.
static bool g_sceneCamLogNext;              // log this frame's camera table (set every 30 s)
static unsigned g_sceneCamPickFrame = ~0u;  // the frame sceneCamPick last ran (frame generation picks it if post-processing did not)
static void sceneCamPick() {
    g_sceneCamPickFrame = g_frameCounter;
    if (g_sceneCamLogNext) {  // camera position = -t * R^T, plus the view's scale (FFXI's view matrix may scale)
        g_sceneCamLogNext = false;
        for (int i = 0; i < g_sceneCamCount; i++) {
            const SceneCam& c = g_sceneCams[i];
            double cx = -(c.view[12] * c.view[0] + c.view[13] * c.view[1] + c.view[14] * c.view[2]);
            double cy = -(c.view[12] * c.view[4] + c.view[13] * c.view[5] + c.view[14] * c.view[6]);
            double cz = -(c.view[12] * c.view[8] + c.view[13] * c.view[9] + c.view[14] * c.view[10]);
            double sx = sqrt(c.view[0] * c.view[0] + c.view[1] * c.view[1] + c.view[2] * c.view[2]);
            logf("  camera %d: %u draws, position %.3f %.3f %.3f, view row0 %.4f %.4f %.4f (scale %.3f), proj _11 %.4f _22 %.4f _33 %.4f _43 %.4f%s",
                i, c.draws, cx, cy, cz, c.view[0], c.view[1], c.view[2], sx, c.proj[0], c.proj[5], c.proj[10], c.proj[14],
                c.hash == g_sceneCamHash ? "  <- last pick" : "");
        }
    }
    int best = -1, kept = -1;
    for (int i = 0; i < g_sceneCamCount; i++) {
        if (best < 0 || g_sceneCams[i].draws > g_sceneCams[best].draws) best = i;
        if (g_sceneCams[i].hash == g_sceneCamHash) kept = i;
    }
    if (kept >= 0 && g_sceneCams[kept].draws * 2 >= g_sceneCams[best].draws) best = kept;
    if (best >= 0 && g_sceneCams[best].hash != g_sceneCamHash) { g_sceneCamSwitches++; g_sceneCamHash = g_sceneCams[best].hash; }
    // a frame with no scene draws keeps the previous scene camera
    if (best >= 0) { memcpy(g_sceneView, g_sceneCams[best].view, sizeof(g_sceneView)); memcpy(g_sceneProj, g_sceneCams[best].proj, sizeof(g_sceneProj)); g_sceneCamValid = true; }
    if (g_sceneCamCount > g_sceneCamMaxDistinct) g_sceneCamMaxDistinct = g_sceneCamCount;
    g_sceneCamCount = 0;
}
static float g_taaMotionMax;               // largest reprojection shift at the screen centre (pixels), for the log

// Radical inverse of i in base b: the Halton low-discrepancy sequence, in [0, 1).
static float halton(unsigned i, unsigned b) {
    float f = 1, r = 0;
    while (i) { f /= (float)b; r += f * (float)(i % b); i /= b; }
    return r;
}

// This frame's jitter: Halton(2,3) points 1-8 (point 0 would be the pixel corner), up to half a pixel each way
// of the last resolved scene size, in NDC (2 / size per pixel).
static void taaFrameJitter() {
    if (!g_taaOn) { g_taaJx = g_taaJy = 0; return; }
    unsigned i = g_taaIndex % 8 + 1;
    g_taaJx = (halton(i, 2) - 0.5f) * 2.0f / (float)g_taaW;
    g_taaJy = (halton(i, 3) - 0.5f) * 2.0f / (float)g_taaH;
}

// Jitters a projection matrix: clip.x += jx * clip.w, clip.y += jy * clip.w (row vectors, so the w column
// _34/_44 is added into the x and y columns). False, with out untouched, when no jitter applies now:
// TAA off, the scene already handed over, or an orthographic matrix.
static bool taaJitterProj(const D3DMATRIX* m, D3DMATRIX* out) {
    if (!g_taaOn || g_taaSceneDone || m->_34 == 0.0f) return false;
    *out = *m;
    out->_31 += g_taaJx * m->_34; out->_41 += g_taaJx * m->_44;
    out->_32 += g_taaJy * m->_34; out->_42 += g_taaJy * m->_44;
    return true;
}

// SetVertexShaderConstantF filter: when an upload starting at c0 holds a perspective transform in c0-c3,
// returns a jittered copy (c0 += jx * c3, c1 += jy * c3); otherwise the game's own data. Only with
// TAAJitterShaders on. The copy lives in a static buffer, valid until the next call.
static const float* taaJitterVSConst(UINT reg, const float* v, UINT count) {
    static std::vector<float> buf;
    if (!g_taaOn || !g_taaJitterVS || g_taaSceneDone || !v || reg != 0 || count < 4) return v;
    const float* c3 = v + 12;
    if (c3[0] == 0.0f && c3[1] == 0.0f && c3[2] == 0.0f) return v;  // not a perspective transform
    buf.assign(v, v + count * 4);
    g_taaVSJittered++;
    for (int k = 0; k < 4; k++) { buf[k] += g_taaJx * c3[k]; buf[4 + k] += g_taaJy * c3[k]; }
    return buf.data();
}

// After Present: next jitter, and the game's last projection re-sent with it (the game may not set it
// again before drawing). Switching TAA off sends it back unjittered.
// `set` is the original (unhooked) SetTransform, so our own call is not jittered a second time; g_proj and
// the version bumps keep the add-on's copy of the projection in step with what the device has.
typedef HRESULT(STDMETHODCALLTYPE* SetTransform_t2)(void*, D3DTRANSFORMSTATETYPE, const D3DMATRIX*);
static void taaNextFrame(void* dev, SetTransform_t2 set) {
    g_taaIndex++;
    if (++g_taaFrameNo % 600 == 0)  // forget buffers not written for a while
        for (auto it = g_vbWritten.begin(); it != g_vbWritten.end();) it = g_taaFrameNo - it->second > 300 ? g_vbWritten.erase(it) : std::next(it);
    g_taaSceneDone = false;
    taaFrameJitter();
    bool on = g_taaOn != 0;
    // nothing to re-send while TAA stays off; the frame it goes off still sends the clean matrix once
    if (!g_taaHaveProj || (!on && !g_taaWasOn)) { g_taaWasOn = on; return; }
    g_taaWasOn = on;
    D3DMATRIX j = g_taaLastProj;
    taaJitterProj(&g_taaLastProj, &j);
    for (int i = 0; i < 16; i++) g_proj[i] = (&j._11)[i];
    g_vpDirty = true; g_ffVPVer++;
    set(dev, D3DTS_PROJECTION, &j);
    g_projJitteredNow = on;
}

// Before each scene draw: jittered projection for static geometry, unjittered for moving geometry.
// The device is only touched when the draw needs the other matrix than the one already set.
static void taaPerDraw(void* dev, SetTransform_t2 set) {
    if (!g_taaOn || g_taaSceneDone || !g_taaHaveProj || !g_projPersp) return;
    auto it = g_curVB ? g_vbWritten.find(g_curVB) : g_vbWritten.end();
    // moving = depth-writing and either a user-pointer draw or a vertex buffer written in the last 2 frames
    bool dynamic = g_zwrite && (g_drawIsUP || (it != g_vbWritten.end() && g_taaFrameNo - it->second <= 2));
    if (dynamic) g_taaDynDraws++; else g_taaStaticDraws++;
    if (dynamic != g_projJitteredNow) return;  // already right
    D3DMATRIX m = g_taaLastProj;
    if (!dynamic) taaJitterProj(&g_taaLastProj, &m);
    for (int i = 0; i < 16; i++) g_proj[i] = (&m._11)[i];
    g_vpDirty = true; g_ffVPVer++;
    set(dev, D3DTS_PROJECTION, &m);
    g_projJitteredNow = !dynamic;
}

// After the scene is resolved: the rest of the frame (FFXI drawing its scene target onto the back buffer,
// the UI) must not move, so the game's projection goes back unjittered until the next frame.
static void taaSceneDone(void* dev, SetTransform_t2 set) {
    if (!g_taaOn || g_taaSceneDone) return;
    g_taaSceneDone = true;
    g_projJitteredNow = false;
    if (!g_taaHaveProj) return;
    for (int i = 0; i < 16; i++) g_proj[i] = (&g_taaLastProj._11)[i];
    g_vpDirty = true; g_ffVPVer++;
    set(dev, D3DTS_PROJECTION, &g_taaLastProj);
}

// 4x4 inverse (row-major doubles); false when singular.
static bool invert4(const double* m, double* inv) {
    double a[16];
    a[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    a[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    a[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    a[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    a[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    a[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    a[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    a[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    a[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    a[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    a[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    a[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    a[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    a[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    a[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    a[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    double det = m[0] * a[0] + m[1] * a[4] + m[2] * a[8] + m[3] * a[12];
    if (fabs(det) < 1e-30) return false;
    for (int i = 0; i < 16; i++) inv[i] = a[i] / det;
    return true;
}

// out = a * b, row-major 4x4 doubles (out must not alias a or b).
static void mul4d(const double* a, const double* b, double* out) {
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) {
        double s = 0;
        for (int k = 0; k < 4; k++) s += a[r * 4 + k] * b[k * 4 + c];
        out[r * 4 + c] = s;
    }
}

// SetStreamSource hook (patched in framelog.inc): remembers stream 0's buffer for taaPerDraw, and its
// stride/offset for the motion-vector pass (fgmv.inc).
static HRESULT STDMETHODCALLTYPE h_SetStream(void* dev, UINT n, IDirect3DVertexBuffer9* vb, UINT off, UINT stride) {
    if (n == 0) { g_curVB = vb; g_mvStride0 = stride; g_mvOff0 = off; }
    return o_SetStream(dev, n, vb, off, stride);
}
