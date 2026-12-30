// [Debug] BumpSource = 1 (live): where does the texture FFXI's normal-map pass reads on stage 1 come from?
// The game's ps_1_1 does dp3_sat r1, t1_bx2, v1_bx2, so stage 1 is used as a tangent-space normal. The zone DATs
// we checked (Southern San d'Oria, present and past) hold no 0x5D BumpMap chunk and no normal-map-like texture,
// so it is either a texture from some other DAT or one the client builds at load (e.g. from the colour map).
// For every distinct stage-0 / stage-1 pair drawn with the game's normal-map shader (or our copy of it), this logs
// both textures' content ids, size, format, mip count, pool and usage, whether stage 1 is the very same texture
// as stage 0, the average colour of stage 1's top level (a normal map averages near 128,128,255; a height or
// detail map is grey), and the last DATs the game opened. The first 40 distinct stage-1 textures are dumped
// to %LOCALAPPDATA%\FFXIChain\bumpsrc\ as raw level 0 (same naming as [Debug] DumpTex), stage 0 next to them.
// Look ids up in the offline texture lists (chain ids per DAT) to name the source.

static volatile LONG g_bumpSrcOn;

static const char* fmtName(D3DFORMAT f) {
    switch (f) {
    case D3DFMT_A8R8G8B8: return "A8R8G8B8"; case D3DFMT_X8R8G8B8: return "X8R8G8B8";
    case D3DFMT_A4R4G4B4: return "A4R4G4B4"; case D3DFMT_A1R5G5B5: return "A1R5G5B5"; case D3DFMT_R5G6B5: return "R5G6B5";
    case D3DFMT_DXT1: return "DXT1"; case D3DFMT_DXT2: return "DXT2"; case D3DFMT_DXT3: return "DXT3";
    case D3DFMT_DXT4: return "DXT4"; case D3DFMT_DXT5: return "DXT5"; case D3DFMT_V8U8: return "V8U8";
    case D3DFMT_L8: return "L8"; case D3DFMT_A8L8: return "A8L8"; case D3DFMT_P8: return "P8";
    default: return "other";
    }
}

// Level 0 to bumpsrc\<tag>_<id>_<w>x<h>_f<format>_p<pitch>_m<levels>.bin; also the average BGRA of a 32-bit texture.
static void bsDump(IDirect3DTexture9* tex, const D3DSURFACE_DESC& d, DWORD id, const char* tag, bool write, double avg[4]) {
    avg[0] = avg[1] = avg[2] = avg[3] = -1;
    D3DLOCKED_RECT lr;
    if (FAILED(tex->LockRect(0, &lr, 0, D3DLOCK_READONLY))) return;
    bool block = d.Format == D3DFMT_DXT1 || d.Format == D3DFMT_DXT2 || d.Format == D3DFMT_DXT3 || d.Format == D3DFMT_DXT4 || d.Format == D3DFMT_DXT5;
    UINT rows = block ? (d.Height + 3) / 4 : d.Height;
    if (d.Format == D3DFMT_A8R8G8B8 || d.Format == D3DFMT_X8R8G8B8) {
        double s[4] = {}; size_t n = 0;
        for (UINT y = 0; y < d.Height; y += 4)
            for (UINT x = 0; x < d.Width; x += 4) {
                const BYTE* p = (const BYTE*)lr.pBits + (size_t)y * lr.Pitch + x * 4;
                for (int c = 0; c < 4; c++) s[c] += p[c];
                n++;
            }
        if (n) for (int c = 0; c < 4; c++) avg[c] = s[c] / n;
    }
    if (write) {
        char path[MAX_PATH]; DWORD k = GetEnvironmentVariableA("LOCALAPPDATA", path, MAX_PATH);
        if (k && k < MAX_PATH - 100) {
            sprintf_s(path + k, MAX_PATH - k, "\\FFXIChain\\bumpsrc");
            CreateDirectoryA(path, 0);
            DWORD k2 = (DWORD)strlen(path);
            sprintf_s(path + k2, MAX_PATH - k2, "\\%s_%08lx_%ux%u_f%u_p%d_m%lu.bin", tag, id, d.Width, d.Height, (unsigned)d.Format, lr.Pitch, tex->GetLevelCount());
            if (FILE* f = _fsopen(path, "wb", _SH_DENYWR)) {
                for (UINT r = 0; r < rows; r++) fwrite((const BYTE*)lr.pBits + (size_t)r * lr.Pitch, 1, (size_t)lr.Pitch, f);
                fclose(f);
            }
        }
    }
    tex->UnlockRect(0);
}

// One line describing a stage's texture ("none" / "not 2-D").
static void bsDescribe(IDirect3DBaseTexture9* b, char* out, size_t n, DWORD* idOut, D3DSURFACE_DESC* dOut) {
    *idOut = 0;
    if (!b) { sprintf_s(out, n, "none"); return; }
    if (b->GetType() != D3DRTYPE_TEXTURE) { sprintf_s(out, n, "not 2-D (type %d)", (int)b->GetType()); return; }
    IDirect3DTexture9* t = (IDirect3DTexture9*)b;
    D3DSURFACE_DESC d;
    if (FAILED(t->GetLevelDesc(0, &d))) { sprintf_s(out, n, "no level 0"); return; }
    *idOut = textureId(b); *dOut = d;
    sprintf_s(out, n, "%08lx %ux%u %s levels %lu pool %d usage 0x%lx", *idOut, d.Width, d.Height, fmtName(d.Format),
              t->GetLevelCount(), (int)d.Pool, d.Usage);
}

// Called on every draw with the normal-map shader; cheap after the first sight of a pair.
static void bumpSourceSee(void* dev) {
    if (!g_bumpSrcOn) return;
    static std::set<std::pair<void*, void*>> seen;
    static std::set<DWORD> dumped;
    static unsigned lines;
    if (lines >= 300) return;
    IDirect3DDevice9* d = (IDirect3DDevice9*)dev;
    IDirect3DBaseTexture9 *t0 = 0, *t1 = 0;
    d->GetTexture(0, &t0); d->GetTexture(1, &t1);
    if (seen.insert({ (void*)t0, (void*)t1 }).second) {
        char a[160], b[160]; DWORD id0, id1; D3DSURFACE_DESC d0 = {}, d1 = {};
        bsDescribe(t0, a, sizeof a, &id0, &d0);
        bsDescribe(t1, b, sizeof b, &id1, &d1);
        double avg[4] = { -1, -1, -1, -1 }, avg0[4];
        if (id1) {
            bool write = dumped.size() < 40 && dumped.insert(id1).second;
            bsDump((IDirect3DTexture9*)t1, d1, id1, "s1", write, avg);
            if (write && id0) bsDump((IDirect3DTexture9*)t0, d0, id0, "s0", true, avg0);
        }
        char col[64] = "";
        if (avg[0] >= 0) sprintf_s(col, " | stage 1 average RGBA %.0f,%.0f,%.0f,%.0f", avg[2], avg[1], avg[0], avg[3]);
        char recent[200] = ""; size_t rl = 0;
        LONG n = g_recentDatN;
        for (LONG k = n - 1; k >= 0 && k >= n - 4; k--) {
            int w = sprintf_s(recent + rl, sizeof recent - rl, "%s%s", rl ? ", " : "", g_recentDat[k & 7]);
            if (w > 0) rl += w;
        }
        lines++;
        logf("bump source: stage 0 %s | stage 1 %s%s%s | DATs opened last: %s", a, b, t0 && t0 == t1 ? " (SAME texture as stage 0)" : "", col,
             rl ? recent : "none seen");
    }
    if (t0) t0->Release();
    if (t1) t1->Release();
}
