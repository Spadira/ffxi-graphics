// Readback-test picture (control file d3d9_rbshot.txt in the game folder, or d3d9_rbshot_<character>.txt): for one
// frame every readback test is recorded (the spot of the texture it samples, from its quad's texture coordinates),
// and two pictures are saved next to the log: rbshot_<n>_screen.bmp (the finished frame) and rbshot_<n>_tex.bmp (the
// texture the first test samples, as it was at that moment), each with a box at every test's spot. The tests'
// vertex data are listed in the log ("rbshot:"). For finding out which objects a zone's many tests belong to.
// The settings thread arms it (g_rbsWant, declared in d3d9bias.cpp) when it finds the control file; the
// next full frame (from the next Present on) is recorded.
static unsigned g_rbsFrame = ~0u;  // frame being recorded, ~0u when none
static int g_rbsN;  // pictures saved so far (the <n> in the file names)
struct RbsPt { float u0, v0, u1, v1; };
static std::vector<RbsPt> g_rbsPts;  // each test's spot, in texture coordinates
static IDirect3DSurface9* g_rbsTexMem;  // copy of the texture the first test samples, taken during the frame
static UINT g_rbsTexW, g_rbsTexH;

// One picture as a 24-bit BMP, with a red box at every test's spot. Spots under 6 pixels get a 6 pixel box so
// they still show.
static void rbsWrite(const char* tag, const BYTE* p, int pitch, UINT w, UINT h) {
    char name[96]; sprintf_s(name, "rbshot_%d_%s.bmp", g_rbsN, tag);
    char path[MAX_PATH]; controlPath(path, name);
    std::vector<BYTE> img((size_t)w * h * 3);
    for (UINT y = 0; y < h; y++) for (UINT x = 0; x < w; x++) memcpy(&img[((size_t)y * w + x) * 3], p + (size_t)y * pitch + x * 4, 3);
    auto put = [&](int x, int y) { if (x >= 0 && y >= 0 && x < (int)w && y < (int)h) { BYTE* q = &img[((size_t)y * w + x) * 3]; q[0] = 0; q[1] = 0; q[2] = 255; } };
    for (const RbsPt& t : g_rbsPts) {
        int x0 = (int)(t.u0 * w), y0 = (int)(t.v0 * h), x1 = (int)(t.u1 * w), y1 = (int)(t.v1 * h);
        if (x1 - x0 < 6) { int c = (x0 + x1) / 2; x0 = c - 3; x1 = c + 3; }
        if (y1 - y0 < 6) { int c = (y0 + y1) / 2; y0 = c - 3; y1 = c + 3; }
        for (int x = x0; x <= x1; x++) { put(x, y0); put(x, y1); put(x, y0 - 1); put(x, y1 + 1); }
        for (int y = y0; y <= y1; y++) { put(x0, y); put(x1, y); put(x0 - 1, y); put(x1 + 1, y); }
    }
    FILE* f = _fsopen(path, "wb", _SH_DENYNO);
    if (!f) return;
    UINT row = (w * 3 + 3) & ~3u;
    BITMAPFILEHEADER fh = { 0x4D42, (DWORD)(54 + row * h), 0, 0, 54 };
    BITMAPINFOHEADER ih = { 40, (LONG)w, (LONG)h, 1, 24 };
    fwrite(&fh, sizeof(fh), 1, f); fwrite(&ih, sizeof(ih), 1, f);
    std::vector<BYTE> line(row);
    for (int y = (int)h - 1; y >= 0; y--) { memcpy(line.data(), &img[(size_t)y * w * 3], (size_t)w * 3); fwrite(line.data(), 1, row, f); }
    fclose(f);
    logf("rbshot: saved %s (%ux%u)", name, w, h);
}

// every draw into a target of at most 256 pixels (testSignature): during the armed frame, note the quad's spot
// (u, v taken as the last two floats of each vertex, over at most 6 vertices). The first 3 tests are also
// logged with their raw vertices. Guarded: the vertex pointer is the game's.
static void rbsNote(UINT prims, const void* v, UINT stride) {
    if (g_rbsFrame != g_frameCounter || !v || stride < 24) return;
    const BYTE* b = (const BYTE*)v;
    UINT nv = prims + 2; if (nv > 6) nv = 6;
    RbsPt t = { 1e9f, 1e9f, -1e9f, -1e9f };
    char raw[400]; int o = 0;
    __try {
        for (UINT i = 0; i < nv; i++) {
            const float* f = (const float*)(b + i * stride);
            float u = *(const float*)(b + i * stride + stride - 8), w = *(const float*)(b + i * stride + stride - 4);
            if (u < t.u0) t.u0 = u; if (u > t.u1) t.u1 = u; if (w < t.v0) t.v0 = w; if (w > t.v1) t.v1 = w;
            if (g_rbsPts.size() < 3 && o < 300) o += sprintf_s(raw + o, sizeof(raw) - o, " [%g %g %g %g | %g %g]", f[0], f[1], f[2], f[3], u, w);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    if (g_rbsPts.size() < 3) logf("rbshot: test %u: %u tris, stride %u, render target %ux%u, texture %08lx, vertices%s", (unsigned)g_rbsPts.size(), prims, stride, g_rtW, g_rtH, curTex(), o ? raw : "");
    g_rbsPts.push_back(t);
    // the sampled texture, as the first test sees it: copied now, saved at Present
    if (g_rbsPts.size() == 1 && g_curBase && g_curBase->GetType() == D3DRTYPE_TEXTURE) {
        IDirect3DSurface9* s = 0;
        if (SUCCEEDED(((IDirect3DTexture9*)g_curBase)->GetSurfaceLevel(0, &s)) && s) {
            D3DSURFACE_DESC d; s->GetDesc(&d);
            IDirect3DDevice9* dev = 0; s->GetDevice(&dev);
            if (dev && (d.Usage & D3DUSAGE_RENDERTARGET) && d.Format == D3DFMT_A8R8G8B8 && d.Width <= 4096 &&
                SUCCEEDED(dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &g_rbsTexMem, 0))) {
                if (FAILED(dev->GetRenderTargetData(s, g_rbsTexMem))) { g_rbsTexMem->Release(); g_rbsTexMem = 0; }
                else { g_rbsTexW = d.Width; g_rbsTexH = d.Height; }
            } else logf("rbshot: sampled texture %ux%u format %d usage %lx not saved", d.Width, d.Height, (int)d.Format, d.Usage);
            if (dev) dev->Release();
            s->Release();
        }
    }
}

// Present: arm the next frame; at the end of the armed frame save the pictures. The back buffer is stretched
// into a plain A8R8G8B8 target first, so the readback works whatever its format or multisampling.
static void rbsPresent(IDirect3DDevice9* d) {
    if (g_rbsFrame == g_frameCounter) {
        g_rbsN++;
        logf("rbshot %d: %u readback tests in frame %u (render target %ux%u at the time)", g_rbsN, (unsigned)g_rbsPts.size(), g_frameCounter, g_rtW, g_rtH);
        IDirect3DSurface9* bb = 0;
        if (SUCCEEDED(d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
            D3DSURFACE_DESC bd; bb->GetDesc(&bd);
            IDirect3DSurface9 *rt = 0, *mem = 0;
            if (SUCCEEDED(d->CreateRenderTarget(bd.Width, bd.Height, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, 0)) &&
                SUCCEEDED(d->CreateOffscreenPlainSurface(bd.Width, bd.Height, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &mem, 0)) &&
                SUCCEEDED(o_StretchRect(d, bb, 0, rt, 0, D3DTEXF_NONE)) && SUCCEEDED(d->GetRenderTargetData(rt, mem))) {
                D3DLOCKED_RECT lr;
                if (SUCCEEDED(mem->LockRect(&lr, 0, D3DLOCK_READONLY))) { rbsWrite("screen", (const BYTE*)lr.pBits, lr.Pitch, bd.Width, bd.Height); mem->UnlockRect(); }
            } else logf("rbshot: back buffer copy failed");
            if (rt) rt->Release();
            if (mem) mem->Release();
            bb->Release();
        }
        if (g_rbsTexMem) {
            D3DLOCKED_RECT lr;
            if (SUCCEEDED(g_rbsTexMem->LockRect(&lr, 0, D3DLOCK_READONLY))) { rbsWrite("tex", (const BYTE*)lr.pBits, lr.Pitch, g_rbsTexW, g_rbsTexH); g_rbsTexMem->UnlockRect(); }
            g_rbsTexMem->Release(); g_rbsTexMem = 0;
        }
        for (size_t i = 0; i < g_rbsPts.size(); i++)
            logf("rbshot:   test %2u  u %.4f-%.4f  v %.4f-%.4f", (unsigned)i, g_rbsPts[i].u0, g_rbsPts[i].u1, g_rbsPts[i].v0, g_rbsPts[i].v1);
        g_rbsPts.clear();
        g_rbsFrame = ~0u;
    }
    if (InterlockedExchange(&g_rbsWant, 0)) { g_rbsPts.clear(); g_rbsFrame = g_frameCounter + 1; }
}
