// Texture ids: a hash of the top mip level's pixels, so rules and listings name a texture the same way
// in every session. Also the [Debug] DumpTex helper that writes a texture's level 0 to disk.

// FNV-1a over the top mip level, so the id follows the texture's content, not its address.
static DWORD hashTexture(IDirect3DTexture9* tex, const D3DSURFACE_DESC& desc) {
    DWORD h = 2166136261u;
    auto mix = [&](const BYTE* p, size_t n) { for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; } };
    mix((const BYTE*)&desc.Width, 4); mix((const BYTE*)&desc.Height, 4); mix((const BYTE*)&desc.Format, 4);
    D3DLOCKED_RECT lr;
    if (FAILED(tex->LockRect(0, &lr, 0, D3DLOCK_READONLY))) return h;
    bool block = desc.Format == D3DFMT_DXT1 || desc.Format == D3DFMT_DXT2 || desc.Format == D3DFMT_DXT3 ||
                 desc.Format == D3DFMT_DXT4 || desc.Format == D3DFMT_DXT5;
    UINT rows = block ? (desc.Height + 3) / 4 : desc.Height;
    for (UINT r = 0; r < rows; r++) mix((const BYTE*)lr.pBits + (size_t)r * lr.Pitch, (size_t)lr.Pitch);
    tex->UnlockRect(0);
    return h;
}

// [Debug] DumpTex = <id hex>[,<id hex>...] (live): the first time a texture with that id is seen, its level 0 as the game
// uploaded it goes to %LOCALAPPDATA%\FFXIChain\tex_<id>_<w>x<h>_f<format>_p<pitch>_m<levels>.bin (to work out how the
// game converts DAT textures, e.g. palette ones, so their ids can be computed offline)
static DWORD g_dumpIds[16]; static volatile LONG g_dumpN;
static void dumpTexture(IDirect3DTexture9* tex, const D3DSURFACE_DESC& desc, DWORD id) {
    LONG n = g_dumpN; bool want = false;
    for (LONG i = 0; i < n && i < 16; i++) if (g_dumpIds[i] == id) { want = true; g_dumpIds[i] = 0; }
    if (!want) return;
    D3DLOCKED_RECT lr;
    if (FAILED(tex->LockRect(0, &lr, 0, D3DLOCK_READONLY))) return;
    bool block = desc.Format == D3DFMT_DXT1 || desc.Format == D3DFMT_DXT2 || desc.Format == D3DFMT_DXT3 || desc.Format == D3DFMT_DXT4 || desc.Format == D3DFMT_DXT5;
    UINT rows = block ? (desc.Height + 3) / 4 : desc.Height;
    char path[MAX_PATH]; DWORD k = GetEnvironmentVariableA("LOCALAPPDATA", path, MAX_PATH);
    if (k && k < MAX_PATH - 80) {
        sprintf_s(path + k, MAX_PATH - k, "\\FFXIChain\\tex_%08lx_%ux%u_f%u_p%d_m%lu.bin", id, desc.Width, desc.Height, (unsigned)desc.Format, lr.Pitch, tex->GetLevelCount());
        if (FILE* f = _fsopen(path, "wb", _SH_DENYWR)) { for (UINT r = 0; r < rows; r++) fwrite((const BYTE*)lr.pBits + (size_t)r * lr.Pitch, 1, (size_t)lr.Pitch, f); fclose(f); logf("texture dumped: %s", path); }
    }
    tex->UnlockRect(0);
}

// Textures created since the last look-up. A freed texture's address is often reused for a new one of the same size and
// format, which the table below could not tell apart: a new texture's old entry is dropped. Any thread creates; the
// render thread looks up.
static SRWLOCK g_texNewLock = SRWLOCK_INIT; static std::vector<void*> g_texNew; static volatile LONG g_texNewN;
static void texCreated(void* tex) {
    AcquireSRWLockExclusive(&g_texNewLock); g_texNew.push_back(tex); g_texNewN = 1; ReleaseSRWLockExclusive(&g_texNewLock);
}
static void texDropNew() {
    AcquireSRWLockExclusive(&g_texNewLock);
    for (void* t : g_texNew) g_texIds.erase(t);
    g_texNew.clear(); g_texNewN = 0;
    ReleaseSRWLockExclusive(&g_texNewLock);
}

static bool textureIdKnown(void* base) { if (g_texNewN) texDropNew(); auto it = g_texIds.find(base); return it != g_texIds.end() && it->second.id; }

// Content id of a texture (0 for non-2D or no texture). Cached per pointer; the hash is re-taken when
// the pointer is new or its size/format changed.
static DWORD textureId(IDirect3DBaseTexture9* base) {
    if (!base || base->GetType() != D3DRTYPE_TEXTURE) return 0;
    IDirect3DTexture9* tex = (IDirect3DTexture9*)base;
    D3DSURFACE_DESC desc;
    if (FAILED(tex->GetLevelDesc(0, &desc))) return 0;
    if (g_texNewN) texDropNew();
    // Freed textures leave stale entries; start over rather than let the table grow all session.
    if (g_texIds.size() > 8192 && !g_texIds.count(base)) g_texIds.clear();
    TexInfo& info = g_texIds[base];
    // A freed texture's address can be reused by a new one; a size or format change exposes that.
    if (!info.id || info.w != desc.Width || info.h != desc.Height || info.fmt != desc.Format) {
        info = { hashTexture(tex, desc), desc.Width, desc.Height, desc.Format };
        dumpTexture(tex, desc, info.id);
    }
    return info.id;
}

// The current stage-0 texture's id, hashed on first use per bind (most draws never need it).
static DWORD curTex() {
    if (!g_curTexValid) { g_curTex = textureId(g_curBase); g_curTexValid = true; }
    return g_curTex;
}
