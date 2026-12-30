// Frame generation: one generated frame shown between every two real ones.
//
// Status: the user took this out of the GUI and the shipped ini but chose to keep the code. It stays compiled
// in and does nothing unless the ini has [FrameGen] Enable = 1 (read at game start). It also needs
// [Chain] Presenter = dxgi with zero copy, i.e. the DXVK backend; dxgipresent.inc calls fgInit and, once
// g_fg.on is set, hands every Present to fgPresent instead of zcPresent. fgmv.inc adds the exact motion of
// moving models; the shaders are fg.hlsl and fgdepth.hlsl.
//
// Game thread (D3D9 / DXVK): when the 3D scene is finished (scenePost, after AO and post-processing, before
// the UI) the scene is copied to a texture of ours and its depth (plus fgmv's model motion) drawn into a float4
// target; the scene camera (unjittered view * projection) gives the matrix taking this frame's (NDC, depth) to
// the previous frame's clip space. At Present the finished frame (with the UI), the scene and the depth are
// copied on the GPU (Vulkan) into one of FG_SLOTS (4) slots of D3D11 shared textures, and the frame is handed
// to the presenter thread. Two shared fences order the queues: "ready" (Vulkan signals k+1 when frame k is
// copied) and "free" (D3D11 signals k when frames before k are no longer read); before reusing a slot, frame k
// waits on the CPU until free >= k-3 (the slot's previous user, frame k-4, is done).
//
// Presenter thread (D3D11, owns the immediate context and the swapchain while it runs): for real frame B
// after A it computes the motion (fg.hlsl: exact camera motion from depth, optical flow from a block
// search with camera / zero / neighbour / last-frame / refinement candidates, a per-pixel choice between
// them), draws the midpoint frame with B's UI on top (pixels where B's final frame differs from B's scene),
// presents it at once, and presents B itself half a frame interval later. Real frames are therefore shown
// half an interval (about 8 ms at 60 fps) later than without frame generation. Both frames need their own
// refresh, so with [FrameGen] Target = 0 the game is capped at half the display refresh (or [Chain] FrameLimit
// if lower); with a target (default 60) generation only kicks in when the game cannot hold it (fgModeTick).
// No generated frame when: either frame has no scene (menus, loading), the frame interval jumped (a hitch),
// or the presenter is behind.
//
// Live: [FrameGen] Enable (0 = real frames only, the cap is lifted), Debug (1 motion, 2 HUD mask / camera
// chosen / blend weight, 3 B moved to the midpoint unblended), BlendThreshold, HudThreshold, CameraBias,
// BlockCameraBias, Target, OnBelow, ModelMotion. Tests: FFXICHAIN_FGSYNC=1 (the game waits for each frame to
// be processed; no pacing), FFXICHAIN_FGDUMP=<folder> (every real and generated frame written as raw BGRA:
// real_<k>.raw, gen_<k>.raw = the frame between k-1 and k), FFXICHAIN_FGTIMES=1 (present intervals, fgTimes).
#include <dwmapi.h>
#include "fg_prep_cs.h"
#include "fg_block_cs.h"
#include "fg_pixel_cs.h"
#include "fg_splat_cs.h"
#include "fg_full_vs.h"
#include "fg_interp_ps.h"
#include "fgdepth_ps.h"

static const UINT FG_SLOTS = 4, FG_IMGS = 3;  // per slot: final frame, scene, depth
// Live tuning, written by the ini reload on the game thread and read by the presenter thread.
static volatile LONG g_fgLive = 1, g_fgDebug;
static volatile float g_fgBlendThr = 0.1f, g_fgHudThr = 2.0f / 255, g_fgCamBias = 0.03f, g_fgBlockCamBias = 0.5f;

struct FgSrc {  // a DXVK-side texture Vulkan copies from
    IDirect3DTexture9* tex; IDirect3DSurface9* surf; ID3D9VkInteropTexture* it; VkImage img; VkImageLayout layout;
};
struct FgShared {  // a D3D11 shared texture imported into Vulkan
    ID3D11Texture2D* tex; HANDLE handle; VkImage img; VkDeviceMemory mem; ID3D11ShaderResourceView* srv;
};
// One frame handed from the game thread to the presenter: its number, whether it had a scene and a valid
// camera matrix, whether fgModeTick wants a generated frame now, the camera matrix and the QPC time of Present.
struct FgMsg { unsigned k; bool scene, mValid, genWanted; float M[16]; LONGLONG t; };

static struct FrameGen {
    bool on;                                 // set up (the threaded path replaces zcPresent)
    // game thread
    FgSrc scene, depth;                      // final frame = g_zc.srcSurf
    IDirect3DPixelShader9* depthPS;
    bool haveScene; float M[16]; bool mValid;
    // scene drawn into its own buffer (SquareScene): FFXI then stretches it onto the back buffer; the back buffer
    // is captured just after that draw, before the UI
    IDirect3DBaseTexture9* sceneBuf; bool waitComposite, sawComposite; unsigned noComposite;
    double prevVP[16]; bool prevVPValid;
    unsigned k;                              // frames handed over
    // Vulkan
    FgShared sh[FG_SLOTS][FG_IMGS];
    VkCommandBuffer cmd[FG_SLOTS];
    ID3D11Fence* ready, * free; HANDLE readyH, freeH; VkSemaphore readySem, freeSem;
    // thread
    HANDLE thread, evt, doneEvt, freeEvt; unsigned slotWaits; volatile LONG quit; volatile LONG processed;
    CRITICAL_SECTION cs; FgMsg q[16]; unsigned qHead, qTail;
    bool sync; char dump[MAX_PATH];
    // D3D11 (presenter thread)
    ID3D11ComputeShader* prepCS, * blockCS, * pixelCS, * splatCS; ID3D11VertexShader* vs; ID3D11PixelShader* ps;
    ID3D11Buffer* cb; ID3D11SamplerState* lin;
    ID3D11Texture2D* luma[2], * cam, * blk[2], * blkT, * pix, * midD, * midM;
    ID3D11ShaderResourceView* lumaS[2], * camS, * blkS[2], * blkTS, * pixS, * midDS, * midMS;
    ID3D11UnorderedAccessView* lumaU[2], * camU, * blkU[2], * pixU, * midDU, * midMU;
    unsigned lumaFrame[2];
    ID3D11Texture2D* rtvTex[4]; ID3D11RenderTargetView* rtv[4];
    ID3D11Texture2D* staging;
    UINT gw, gh;                             // block grid
    double minPeriod;                        // frame cap from the display refresh (seconds), 0 = none
    unsigned gen, skipNoScene, skipHitch, skipBehind, real, notNeeded, tooFast; double genMs;
    ID3D11Query* qDis[4], * qBeg[4], * qEnd[4]; unsigned qN, qRead; double gpuMs; unsigned gpuN;  // GPU time of generation
} g_fg;

static bool fgmvRender(IDirect3DDevice9* dev, IDirect3DSurface9* rt, UINT w, UINT h);  // fgmv.inc
static IDirect3DTexture9* fgmvTex();
static void fgmvRelease();
static void fgmvFrameEnd();
static void mvReleaseShadows();

// Whether the ini asks for frame generation. Only asked at startup and device creation (it reads the file).
static bool fgWanted() { return g_ini[0] && GetPrivateProfileIntA("FrameGen", "Enable", 0, g_ini) != 0; }

// Game thread: the scene and its depth.
static void fgSrcRelease(FgSrc& s) {
    if (s.it) { s.it->Release(); s.it = 0; }
    if (s.surf) { s.surf->Release(); s.surf = 0; }
    if (s.tex) { s.tex->Release(); s.tex = 0; }
    s.img = VK_NULL_HANDLE;
}
// A window-sized D3D9 render target and its VkImage, for Vulkan to copy from. Returns an error text or 0.
static const char* fgSrcCreate(IDirect3DDevice9* dev, FgSrc& s, D3DFORMAT f, VkFormat vf) {
    if (FAILED(dev->CreateTexture(g_dxgiW, g_dxgiH, 1, D3DUSAGE_RENDERTARGET, f, D3DPOOL_DEFAULT, &s.tex, 0)) || !s.tex) return "creating a frame generation target";
    s.tex->GetSurfaceLevel(0, &s.surf);
    if (s.surf) s.surf->QueryInterface(__uuidof(ID3D9VkInteropTexture), (void**)&s.it);
    if (!s.it) return "a frame generation target has no Vulkan interop";
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    if (FAILED(s.it->GetVulkanImageInfo(&s.img, &s.layout, &ci)) || !s.img) return "a frame generation target's Vulkan image is unavailable";
    // DXVK may back an X8R8G8B8 target with an sRGB image; the bytes are the same, so that is fine to copy
    if (ci.format != vf && !(vf == VK_FORMAT_B8G8R8A8_UNORM && ci.format == VK_FORMAT_B8G8R8A8_SRGB)) {
        logf("frame generation: target Vulkan format %d (wanted %d)", (int)ci.format, (int)vf);
        return "a frame generation target has an unexpected format";
    }
    return 0;
}


// End of scenePost: copy the scene and its depth, and work out the camera motion matrix. When the scene was
// drawn into its own smaller buffer the colour is taken later, from the back buffer (fgBeforeDraw).
static void fgSceneEnd(IDirect3DDevice9* dev) {
    if (!g_fg.on || !g_fg.scene.surf) return;
    IDirect3DSurface9* rt = 0;
    if (FAILED(dev->GetRenderTarget(0, &rt)) || !rt) return;
    D3DSURFACE_DESC rd; rt->GetDesc(&rd);
    IDirect3DSurface9* ds = 0; IDirect3DTexture9* depth = 0;
    o_GetDS(dev, &ds);
    if (ds) ds->GetContainer(__uuidof(IDirect3DTexture9), (void**)&depth);
    bool own = rd.Width != g_dxgiW || rd.Height != g_dxgiH;  // the scene's own buffer, stretched to the window later
    if (!depth || (!g_fg.depthPS && FAILED(dev->CreatePixelShader((const DWORD*)g_fgdepth_ps, &g_fg.depthPS))) || !g_aoVS) {
        static int logged;
        if (logged++ < 3) logf("frame generation: scene not captured (target %ux%u, frame %ux%u, readable depth %s)", rd.Width, rd.Height, g_dxgiW, g_dxgiH, depth ? "yes" : "no");
        if (depth) depth->Release();
        if (ds) ds->Release();
        rt->Release(); return;
    }
    if (!own) dev->StretchRect(rt, 0, g_fg.scene.surf, 0, D3DTEXF_NONE);
    bool hasMv = fgmvRender(dev, rt, rd.Width, rd.Height) && fgmvTex();  // moving models' exact motion, scene depth still bound
    // Draw the depth (and model motion) into our float4 target with the o_ device functions, so none of the
    // chain's own draw hooks see it; the game's state is saved and put back around it.
    IDirect3DStateBlock9* sb = 0;
    if (SUCCEEDED(dev->CreateStateBlock(D3DSBT_ALL, &sb)) && sb) {
        o_SetDS(dev, 0);
        dev->SetRenderTarget(0, g_fg.depth.surf);
        D3DVIEWPORT9 vp = { 0, 0, g_dxgiW, g_dxgiH, 0.0f, 1.0f };  // the scene's depth stretched to the window, as FFXI stretches the scene
        o_SetVP(dev, (const Viewport*)&vp);
        o_SetVS(dev, g_aoVS); o_SetPS(dev, g_fg.depthPS);
        dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
        o_SetRS(dev, D3DRS_ZENABLE, FALSE); o_SetRS(dev, D3DRS_ZWRITEENABLE, FALSE); o_SetRS(dev, D3DRS_ALPHATESTENABLE, FALSE);
        o_SetRS(dev, D3DRS_ALPHABLENDENABLE, FALSE); o_SetRS(dev, D3DRS_CULLMODE, D3DCULL_NONE); o_SetRS(dev, D3DRS_FOGENABLE, FALSE);
        o_SetRS(dev, D3DRS_STENCILENABLE, FALSE); o_SetRS(dev, D3DRS_SCISSORTESTENABLE, FALSE); o_SetRS(dev, D3DRS_COLORWRITEENABLE, 0xF);
        o_SetRS(dev, D3DRS_SRGBWRITEENABLE, FALSE); o_SetRS(dev, D3DRS_CLIPPLANEENABLE, 0);
        o_SetTex(dev, 0, depth); o_SetTex(dev, 1, hasMv ? fgmvTex() : 0);
        for (DWORD st = 0; st < 2; st++) {
            dev->SetSamplerState(st, D3DSAMP_MINFILTER, D3DTEXF_POINT); dev->SetSamplerState(st, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
            dev->SetSamplerState(st, D3DSAMP_MIPFILTER, D3DTEXF_NONE); dev->SetSamplerState(st, D3DSAMP_SRGBTEXTURE, FALSE);
            dev->SetSamplerState(st, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP); dev->SetSamplerState(st, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        }
        float hm[4] = { hasMv ? 1.0f : 0.0f, 0, 0, 0 };
        o_SetPSConstF(dev, 0, hm, 1);
        aoQuad(dev, (float)g_dxgiW, (float)g_dxgiH);
        o_SetTex(dev, 0, 0); o_SetTex(dev, 1, 0);
        dev->SetRenderTarget(0, rt);  // state blocks do not hold render targets
        sb->Apply(); sb->Release();
        o_SetDS(dev, ds);
    }
    depth->Release();
    if (ds) ds->Release();
    rt->Release();
    // camera: this frame's (NDC, depth) -> the previous frame's clip space. The scene camera picked for the
    // frame is preferred; without one, the AO projection and the last view set
    if (g_sceneCamPickFrame != g_frameCounter) sceneCamPick();
    double proj[16], view[16], vp[16], inv[16], m[16];
    for (int i = 0; i < 16; i++) { proj[i] = g_sceneCamValid ? g_sceneProj[i] : g_aoProj[i]; view[i] = g_sceneCamValid ? g_sceneView[i] : g_view[i]; }
    mul4d(view, proj, vp);
    g_fg.mValid = false;
    if (invert4(vp, inv)) {
        if (g_fg.prevVPValid) {
            mul4d(inv, g_fg.prevVP, m);
            for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) g_fg.M[j * 4 + i] = (float)m[i * 4 + j];  // columns
            g_fg.mValid = true;
        }
        memcpy(g_fg.prevVP, vp, sizeof(vp));
        g_fg.prevVPValid = true;
    } else g_fg.prevVPValid = false;
    // own buffer: remember it so fgBeforeDraw can spot the draw that stretches it onto the back buffer
    if (own) {
        if (g_fg.sceneBuf) { g_fg.sceneBuf->Release(); g_fg.sceneBuf = 0; }
        rt->GetContainer(__uuidof(IDirect3DBaseTexture9), (void**)&g_fg.sceneBuf);
        g_fg.waitComposite = g_fg.sceneBuf != 0; g_fg.sawComposite = false;
        static bool logged;
        if (!logged) { logged = true; logf("frame generation: the scene has its own %ux%u buffer; captured from the window after FFXI stretches it", rd.Width, rd.Height); }
    } else g_fg.haveScene = true;
}

// The back buffer right after FFXI stretched the scene onto it (still no UI) becomes our scene copy.
static void fgCaptureBack(IDirect3DDevice9* dev) {
    IDirect3DSurface9* bb = 0;
    if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
        dev->StretchRect(bb, 0, g_fg.scene.surf, 0, D3DTEXF_NONE);
        bb->Release();
        g_fg.haveScene = true;
    }
    g_fg.waitComposite = g_fg.sawComposite = false;
}

// Before every draw: the draw that stretches the scene buffer onto the back buffer, then the first draw after it.
// Costs one flag test per draw unless the scene has its own buffer this frame.
static void fgBeforeDraw(void* dev) {
    if (!g_fg.waitComposite) return;
    if (g_rtIsBack && g_curBase == g_fg.sceneBuf) { g_fg.sawComposite = true; return; }
    if (g_fg.sawComposite) fgCaptureBack((IDirect3DDevice9*)dev);
}

// Vulkan: shared slots and the copy.

// A window-sized D3D11 texture shared by NT handle and imported into DXVK's Vulkan device (same steps as
// zcCreateSized). Device-local memory is preferred when the driver offers it for the import.
static const char* fgShare(FgShared& s, DXGI_FORMAT df, VkFormat vf) {
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = g_dxgiW; td.Height = g_dxgiH; td.MipLevels = 1; td.ArraySize = 1; td.Format = df;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
    if (FAILED(g_zc.d11->CreateTexture2D(&td, 0, &s.tex))) return "creating a shared slot texture";
    IDXGIResource1* res = 0;
    s.tex->QueryInterface(__uuidof(IDXGIResource1), (void**)&res);
    HRESULT hr = res ? res->CreateSharedHandle(0, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, 0, &s.handle) : E_NOINTERFACE;
    if (res) res->Release();
    if (FAILED(hr)) return "sharing a slot texture";
    if (FAILED(g_zc.d11->CreateShaderResourceView(s.tex, 0, &s.srv))) return "a slot texture's shader view";
    VkExternalMemoryImageCreateInfo ext = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO };
    ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ext };
    ii.imageType = VK_IMAGE_TYPE_2D; ii.format = vf; ii.extent = { g_dxgiW, g_dxgiH, 1 };
    ii.mipLevels = 1; ii.arrayLayers = 1; ii.samples = VK_SAMPLE_COUNT_1_BIT; ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (g_zc.CreateImage(g_zc.dev, &ii, 0, &s.img) != VK_SUCCESS) return "creating a slot's Vulkan image";
    VkMemoryRequirements req;
    g_zc.GetImageMemoryRequirements(g_zc.dev, s.img, &req);
    VkMemoryWin32HandlePropertiesKHR hp = { VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR };
    if (g_zc.GetMemoryWin32HandleProperties(g_zc.dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, s.handle, &hp) != VK_SUCCESS) return "a slot's memory properties";
    VkPhysicalDeviceMemoryProperties mp;
    g_zc.GetPhysicalDeviceMemoryProperties(g_zc.phys, &mp);
    uint32_t bits = req.memoryTypeBits & hp.memoryTypeBits, type = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount && type == UINT32_MAX; i++)
        if ((bits >> i & 1) && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) type = i;
    for (uint32_t i = 0; i < mp.memoryTypeCount && type == UINT32_MAX; i++) if (bits >> i & 1) type = i;
    if (type == UINT32_MAX) return "no memory type fits a slot texture";
    VkMemoryDedicatedAllocateInfo ded = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO };
    ded.image = s.img;
    VkImportMemoryWin32HandleInfoKHR imp = { VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, &ded };
    imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT; imp.handle = s.handle;
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp };
    ai.allocationSize = req.size; ai.memoryTypeIndex = type;
    if (g_zc.AllocateMemory(g_zc.dev, &ai, 0, &s.mem) != VK_SUCCESS) return "importing a slot texture into Vulkan";
    if (g_zc.BindImageMemory(g_zc.dev, s.img, s.mem, 0) != VK_SUCCESS) return "binding a slot's memory";
    return 0;
}
// Only after both queues are idle (fgBeforeReset: fgStop + zcIdle).
static void fgShareRelease(FgShared& s) {
    if (s.srv) { s.srv->Release(); s.srv = 0; }
    if (s.img) { g_zc.DestroyImage(g_zc.dev, s.img, 0); s.img = VK_NULL_HANDLE; }
    if (s.mem) { g_zc.FreeMemory(g_zc.dev, s.mem, 0); s.mem = VK_NULL_HANDLE; }
    if (s.handle) { CloseHandle(s.handle); s.handle = 0; }
    if (s.tex) { s.tex->Release(); s.tex = 0; }
}

// The copy into slot s: final frame, scene, depth (each source in DXVK's current layout and back). One
// command buffer per slot, recorded once and resubmitted every frame; re-recorded when DXVK moves a source.
// The shared images are taken from / given back to the external (D3D11) queue family around the copy.
static const char* fgRecord() {
    VkImage src[FG_IMGS] = { g_zc.srcImg, g_fg.scene.img, g_fg.depth.img };
    VkImageLayout lay[FG_IMGS] = { g_zc.srcLayout, g_fg.scene.layout, g_fg.depth.layout };
    for (UINT s = 0; s < FG_SLOTS; s++) {
        if (g_fg.cmd[s]) { g_zc.FreeCommandBuffers(g_zc.dev, g_zc.pool, 1, &g_fg.cmd[s]); g_fg.cmd[s] = VK_NULL_HANDLE; }
        VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        cai.commandPool = g_zc.pool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1;
        if (g_zc.AllocateCommandBuffers(g_zc.dev, &cai, &g_fg.cmd[s]) != VK_SUCCESS) return "allocating a slot copy command buffer";
        VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        cbi.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
        g_zc.BeginCommandBuffer(g_fg.cmd[s], &cbi);
        VkImageSubresourceRange all = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        VkImageMemoryBarrier pre[FG_IMGS * 2], post[FG_IMGS * 2];
        for (UINT i = 0; i < FG_IMGS; i++) {
            VkImageMemoryBarrier& a = pre[i * 2], & b = pre[i * 2 + 1];
            a = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER }; b = a;
            a.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; a.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            a.oldLayout = lay[i]; a.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            a.srcQueueFamilyIndex = a.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; a.image = src[i]; a.subresourceRange = all;
            b.srcAccessMask = 0; b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL; b.dstQueueFamilyIndex = g_zc.family; b.image = g_fg.sh[s][i].img; b.subresourceRange = all;
            VkImageMemoryBarrier& c = post[i * 2], & d = post[i * 2 + 1];
            c = a; c.srcAccessMask = 0; c.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
            c.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; c.newLayout = lay[i];
            d = b; d.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; d.dstAccessMask = 0;
            d.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; d.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            d.srcQueueFamilyIndex = g_zc.family; d.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
        }
        g_zc.CmdPipelineBarrier(g_fg.cmd[s], VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, FG_IMGS * 2, pre);
        for (UINT i = 0; i < FG_IMGS; i++) {
            VkImageCopy cp = {};
            cp.srcSubresource = cp.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            cp.extent = { g_dxgiW, g_dxgiH, 1 };
            g_zc.CmdCopyImage(g_fg.cmd[s], src[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_fg.sh[s][i].img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
        }
        g_zc.CmdPipelineBarrier(g_fg.cmd[s], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, 0, 0, 0, FG_IMGS * 2, post);
        if (g_zc.EndCommandBuffer(g_fg.cmd[s]) != VK_SUCCESS) return "recording a slot copy";
    }
    return 0;
}

// D3D11 resources (presenter side).
template <class T> static void fgRel(T*& p) { if (p) { p->Release(); p = 0; } }
// A D3D11 work texture with its shader view and (when u is given) its UAV.
static const char* fgTex(UINT w, UINT h, DXGI_FORMAT f, ID3D11Texture2D** t, ID3D11ShaderResourceView** s, ID3D11UnorderedAccessView** u) {
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = f; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(g_d11->CreateTexture2D(&td, 0, t))) return "creating a frame generation texture";
    if (FAILED(g_d11->CreateShaderResourceView(*t, 0, s))) return "a frame generation shader view";
    if (u && FAILED(g_d11->CreateUnorderedAccessView(*t, 0, u))) return "a frame generation UAV";
    return 0;
}
// Everything that depends on the window size (both D3D9 and D3D11 sides); the thread must be stopped first.
// Forgetting prevVP and the scene means the first frame after a Reset generates nothing.
static void fgReleaseSized() {
    for (UINT s = 0; s < FG_SLOTS; s++) {
        if (g_fg.cmd[s]) { g_zc.FreeCommandBuffers(g_zc.dev, g_zc.pool, 1, &g_fg.cmd[s]); g_fg.cmd[s] = VK_NULL_HANDLE; }
        for (UINT i = 0; i < FG_IMGS; i++) fgShareRelease(g_fg.sh[s][i]);
    }
    fgSrcRelease(g_fg.scene); fgSrcRelease(g_fg.depth);
    for (int i = 0; i < 2; i++) { fgRel(g_fg.lumaU[i]); fgRel(g_fg.lumaS[i]); fgRel(g_fg.luma[i]); fgRel(g_fg.blkU[i]); fgRel(g_fg.blkS[i]); fgRel(g_fg.blk[i]); g_fg.lumaFrame[i] = ~0u; }
    fgRel(g_fg.camU); fgRel(g_fg.camS); fgRel(g_fg.cam); fgRel(g_fg.blkTS); fgRel(g_fg.blkT); fgRel(g_fg.pixU); fgRel(g_fg.pixS); fgRel(g_fg.pix); fgRel(g_fg.midDU); fgRel(g_fg.midDS); fgRel(g_fg.midD); fgRel(g_fg.midMU); fgRel(g_fg.midMS); fgRel(g_fg.midM);
    for (int i = 0; i < 4; i++) { fgRel(g_fg.rtv[i]); g_fg.rtvTex[i] = 0; }
    fgRel(g_fg.staging);
    g_fg.prevVPValid = false; g_fg.haveScene = false;
}
// Creates the size-dependent resources, at init and after every Reset, then records the slot copies.
static const char* fgCreateSized(IDirect3DDevice9* dev) {
    const char* err;
    if ((err = fgSrcCreate(dev, g_fg.scene, D3DFMT_X8R8G8B8, VK_FORMAT_B8G8R8A8_UNORM))) return err;
    if ((err = fgSrcCreate(dev, g_fg.depth, D3DFMT_A32B32G32R32F, VK_FORMAT_R32G32B32A32_SFLOAT))) return err;  // depth, motion x, y, known
    for (UINT s = 0; s < FG_SLOTS; s++) {
        if ((err = fgShare(g_fg.sh[s][0], DXGI_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM))) return err;
        if ((err = fgShare(g_fg.sh[s][1], DXGI_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM))) return err;
        if ((err = fgShare(g_fg.sh[s][2], DXGI_FORMAT_R32G32B32A32_FLOAT, VK_FORMAT_R32G32B32A32_SFLOAT))) return err;
    }
    UINT hw = g_dxgiW / 2, hh = g_dxgiH / 2;
    g_fg.gw = (hw + 3) / 4; g_fg.gh = (hh + 3) / 4;  // optical flow blocks: 4x4 half-res pixels
    for (int i = 0; i < 2; i++) {
        if ((err = fgTex(hw, hh, DXGI_FORMAT_R16_FLOAT, &g_fg.luma[i], &g_fg.lumaS[i], &g_fg.lumaU[i]))) return err;
        if ((err = fgTex(g_fg.gw, g_fg.gh, DXGI_FORMAT_R16G16_FLOAT, &g_fg.blk[i], &g_fg.blkS[i], &g_fg.blkU[i]))) return err;
        g_fg.lumaFrame[i] = ~0u;
    }
    if ((err = fgTex(hw, hh, DXGI_FORMAT_R16G16_FLOAT, &g_fg.cam, &g_fg.camS, &g_fg.camU))) return err;
    if ((err = fgTex(g_fg.gw, g_fg.gh, DXGI_FORMAT_R16G16_FLOAT, &g_fg.blkT, &g_fg.blkTS, 0))) return err;
    if ((err = fgTex(g_dxgiW, g_dxgiH, DXGI_FORMAT_R16G16B16A16_FLOAT, &g_fg.pix, &g_fg.pixS, &g_fg.pixU))) return err;
    if ((err = fgTex(g_dxgiW, g_dxgiH, DXGI_FORMAT_R16G16B16A16_FLOAT, &g_fg.midM, &g_fg.midMS, &g_fg.midMU))) return err;
    if ((err = fgTex(g_dxgiW, g_dxgiH, DXGI_FORMAT_R32_UINT, &g_fg.midD, &g_fg.midDS, &g_fg.midDU))) return err;
    // "last frame's flow" starts as zero motion rather than garbage
    float zero[4] = {};
    g_d11ctx->ClearUnorderedAccessViewFloat(g_fg.blkU[0], zero);
    g_d11ctx->CopyResource(g_fg.blkT, g_fg.blk[0]);
    if (g_fg.dump[0]) {
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = g_dxgiW; td.Height = g_dxgiH; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        g_d11->CreateTexture2D(&td, 0, &g_fg.staging);
    }
    return fgRecord();
}

// Presenter thread.

// FFXICHAIN_FGDUMP: one frame as raw BGRA rows. The Map waits for the GPU, so this is for tests only.
static void fgDump(ID3D11Texture2D* bb, const char* kind, unsigned k) {
    if (!g_fg.staging) return;
    g_d11ctx->CopyResource(g_fg.staging, bb);
    D3D11_MAPPED_SUBRESOURCE map;
    if (FAILED(g_d11ctx->Map(g_fg.staging, 0, D3D11_MAP_READ, 0, &map))) return;
    char path[MAX_PATH]; sprintf_s(path, "%s\\%s_%u.raw", g_fg.dump, kind, k);
    if (FILE* f = _fsopen(path, "wb", _SH_DENYNO)) {
        for (UINT y = 0; y < g_dxgiH; y++) fwrite((BYTE*)map.pData + y * map.RowPitch, 1, g_dxgiW * 4, f);
        fclose(f);
    }
    g_d11ctx->Unmap(g_fg.staging, 0);
}

// Capture (control file d3d9_fgshot.txt in the game folder): the next 4 generated frames are saved next to the
// log as fgshot_<n>_<i>_A.bmp (older scene), _B.bmp (newer scene), _final.bmp (newer frame with the UI),
// _gen.bmp (the generated frame) and _motion.raw (per-pixel motion: W x H x 4 half floats: x, y, cost, camera).
static volatile LONG g_fgShotWant;
static int g_fgShotN, g_fgShotI;
// Reads a texture back through a temporary staging copy into tightly packed rows (bpp bytes per pixel).
static bool fgReadTex(ID3D11Texture2D* t, std::vector<BYTE>& out, UINT& pitch, UINT& w, UINT& h, UINT bpp) {
    D3D11_TEXTURE2D_DESC td; t->GetDesc(&td);
    w = td.Width; h = td.Height;
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
    ID3D11Texture2D* st = 0;
    if (FAILED(g_d11->CreateTexture2D(&td, 0, &st))) return false;
    g_d11ctx->CopyResource(st, t);
    D3D11_MAPPED_SUBRESOURCE map;
    bool ok = SUCCEEDED(g_d11ctx->Map(st, 0, D3D11_MAP_READ, 0, &map));
    if (ok) {
        pitch = w * bpp; out.resize((size_t)pitch * h);
        for (UINT y = 0; y < h; y++) memcpy(&out[(size_t)y * pitch], (BYTE*)map.pData + (size_t)y * map.RowPitch, pitch);
        g_d11ctx->Unmap(st, 0);
    }
    st->Release();
    return ok;
}
// fgshot_<capture>_<frame>_<tag> next to the log.
static void fgShotFile(char* path, const char* tag) { sprintf_s(path, MAX_PATH, "%sfgshot_%d_%d_%s", g_dir, g_fgShotN, g_fgShotI, tag); }
// A BGRA texture as a 24-bit bottom-up BMP (rows padded to 4 bytes, alpha dropped).
static void fgShotBmp(ID3D11Texture2D* t, const char* tag) {
    std::vector<BYTE> px; UINT pitch, w, h;
    if (!fgReadTex(t, px, pitch, w, h, 4)) return;
    char path[MAX_PATH]; fgShotFile(path, tag);
    FILE* f = _fsopen(path, "wb", _SH_DENYNO);
    if (!f) return;
    UINT row = (w * 3 + 3) & ~3u;
    BITMAPFILEHEADER fh = { 0x4D42, (DWORD)(54 + row * h), 0, 0, 54 };
    BITMAPINFOHEADER ih = { 40, (LONG)w, (LONG)h, 1, 24 };
    fwrite(&fh, sizeof(fh), 1, f); fwrite(&ih, sizeof(ih), 1, f);
    std::vector<BYTE> line(row);
    for (int y = (int)h - 1; y >= 0; y--) {
        for (UINT x = 0; x < w; x++) memcpy(&line[x * 3], &px[(size_t)y * pitch + x * 4], 3);
        fwrite(line.data(), 1, row, f);
    }
    fclose(f);
}
// One frame of a capture: the images listed above, plus B's depth/motion texture as _depthmotion.raw
// (W x H x 4 floats). Counts g_fgShotWant down; the frame index restarts at 0 for the next capture.
static void fgShot(ID3D11Texture2D* gen, UINT a, UINT b) {
    if (g_fgShotI == 0) g_fgShotN++;
    fgShotBmp(gen, "gen.bmp"); fgShotBmp(g_fg.sh[a][1].tex, "A.bmp"); fgShotBmp(g_fg.sh[b][1].tex, "B.bmp"); fgShotBmp(g_fg.sh[b][0].tex, "final.bmp");
    std::vector<BYTE> px; UINT pitch, w, h;
    if (fgReadTex(g_fg.pix, px, pitch, w, h, 8)) {
        char path[MAX_PATH]; fgShotFile(path, "motion.raw");
        if (FILE* f = _fsopen(path, "wb", _SH_DENYNO)) { fwrite(px.data(), 1, px.size(), f); fclose(f); }
    }
    std::vector<BYTE> dm; UINT dp, dw, dh;
    if (fgReadTex(g_fg.sh[b][2].tex, dm, dp, dw, dh, 16)) {
        char path[MAX_PATH]; fgShotFile(path, "depthmotion.raw");
        if (FILE* f = _fsopen(path, "wb", _SH_DENYNO)) { fwrite(dm.data(), 1, dm.size(), f); fclose(f); }
    }
    logf("frame generation: saved fgshot_%d_%d (%ux%u) next to the log", g_fgShotN, g_fgShotI, w, h);
    g_fgShotI = InterlockedDecrement(&g_fgShotWant) > 0 ? g_fgShotI + 1 : 0;
}

// A render target view of the swapchain buffer we are about to draw into. The swapchain rotates through up
// to 3 buffers, so views are kept for the last 4 seen instead of being created every frame.
static ID3D11RenderTargetView* fgBackRTV(ID3D11Texture2D* bb) {
    for (int i = 0; i < 4; i++) if (g_fg.rtvTex[i] == bb && g_fg.rtv[i]) return g_fg.rtv[i];
    static int next;
    int i = next++ & 3;
    fgRel(g_fg.rtv[i]);
    g_fg.rtvTex[i] = bb;
    if (FAILED(g_d11->CreateRenderTargetView(bb, 0, &g_fg.rtv[i]))) { g_fg.rtvTex[i] = 0; return 0; }
    return g_fg.rtv[i];
}

// The constant buffer C in fg.hlsl (112 bytes, same layout). iter is prm.x: the block round or the splat pass.
static void fgConsts(const FgMsg& m, float iter) {
    struct { float size[4], M[16], prm[4], prm2[4]; } c;
    c.size[0] = (float)g_dxgiW; c.size[1] = (float)g_dxgiH; c.size[2] = 1.0f / g_dxgiW; c.size[3] = 1.0f / g_dxgiH;
    memcpy(c.M, m.M, sizeof(c.M));
    c.prm[0] = iter; c.prm[1] = (float)g_fgDebug; c.prm[2] = g_fgBlendThr; c.prm[3] = g_fgHudThr;
    c.prm2[0] = g_fgBlockCamBias; c.prm2[1] = (float)g_fg.gw; c.prm2[2] = (float)g_fg.gh; c.prm2[3] = g_fgCamBias;
    g_d11ctx->UpdateSubresource(g_fg.cb, 0, 0, &c, 0, 0);
}

// Unbinds inputs and UAVs between passes: D3D11 refuses to bind a texture as input while it is still bound
// as an output (and the other way round), silently leaving the slot empty.
static void fgUnbind() {
    ID3D11ShaderResourceView* ns[6] = {}; ID3D11UnorderedAccessView* nu[2] = {};
    g_d11ctx->CSSetShaderResources(0, 5, ns); g_d11ctx->CSSetUnorderedAccessViews(0, 2, nu, 0);
    g_d11ctx->PSSetShaderResources(0, 6, ns);
}

// B's luma and camera motion (every frame with a scene, so it can serve as A next time). Luma alternates
// between two textures by frame parity; lumaFrame says which frame each holds.
static void fgPrep(const FgMsg& m) {
    UINT s = m.k % FG_SLOTS, li = m.k & 1;
    fgConsts(m, 0);
    g_d11ctx->CSSetSamplers(0, 1, &g_fg.lin); g_d11ctx->CSSetConstantBuffers(0, 1, &g_fg.cb);
    ID3D11ShaderResourceView* sr[2] = { g_fg.sh[s][1].srv, g_fg.sh[s][2].srv };
    ID3D11UnorderedAccessView* ua[2] = { g_fg.lumaU[li], g_fg.camU };
    g_d11ctx->CSSetShader(g_fg.prepCS, 0, 0);
    g_d11ctx->CSSetShaderResources(0, 2, sr); g_d11ctx->CSSetUnorderedAccessViews(0, 2, ua, 0);
    g_d11ctx->Dispatch((g_dxgiW / 2 + 7) / 8, (g_dxgiH / 2 + 7) / 8, 1);
    fgUnbind();
    g_fg.lumaFrame[li] = m.k;
}

// The midpoint between frame m.k-1 (A) and m.k (B), drawn into the swapchain's back buffer. Passes as in
// fg.hlsl: block flow, per-pixel choice, forward splat, then the full-screen interp draw.
static void fgGenerate(const FgMsg& m, ID3D11RenderTargetView* rtv) {
    UINT b = m.k % FG_SLOTS, a = (m.k - 1) % FG_SLOTS, lb = m.k & 1, la = lb ^ 1;
    g_d11ctx->CSSetSamplers(0, 1, &g_fg.lin); g_d11ctx->PSSetSamplers(0, 1, &g_fg.lin);
    g_d11ctx->CSSetConstantBuffers(0, 1, &g_fg.cb); g_d11ctx->PSSetConstantBuffers(0, 1, &g_fg.cb);
    // optical flow: 3 rounds, neighbours from the previous round (the first from last frame's flow)
    g_d11ctx->CSSetShader(g_fg.blockCS, 0, 0);
    ID3D11ShaderResourceView* in = g_fg.blkTS;
    int out = 0;
    for (int it = 0; it < 3; it++) {
        fgConsts(m, (float)it);
        ID3D11ShaderResourceView* sr[5] = { g_fg.lumaS[lb], g_fg.lumaS[la], g_fg.camS, in, g_fg.blkTS };
        g_d11ctx->CSSetShaderResources(0, 5, sr); g_d11ctx->CSSetUnorderedAccessViews(0, 1, &g_fg.blkU[out], 0);
        g_d11ctx->Dispatch((g_fg.gw + 7) / 8, (g_fg.gh + 7) / 8, 1);
        fgUnbind();
        in = g_fg.blkS[out]; out ^= 1;
    }
    int fin = out ^ 1;
    // per pixel
    {
        ID3D11ShaderResourceView* sr[4] = { g_fg.sh[b][1].srv, g_fg.sh[a][1].srv, g_fg.sh[b][2].srv, g_fg.blkS[fin] };
        g_d11ctx->CSSetShader(g_fg.pixelCS, 0, 0);
        g_d11ctx->CSSetShaderResources(0, 4, sr); g_d11ctx->CSSetUnorderedAccessViews(0, 1, &g_fg.pixU, 0);
        g_d11ctx->Dispatch((g_dxgiW + 7) / 8, (g_dxgiH + 7) / 8, 1);
        fgUnbind();
    }
    g_d11ctx->CopyResource(g_fg.blkT, g_fg.blk[fin]);  // last frame's flow, for the next one
    // forward splat to the midpoint (nearest wins)
    {
        UINT none[4] = { 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF };
        g_d11ctx->ClearUnorderedAccessViewUint(g_fg.midDU, none);
        ID3D11ShaderResourceView* sr[2] = { g_fg.pixS, g_fg.sh[b][2].srv };
        ID3D11UnorderedAccessView* ua[2] = { g_fg.midDU, g_fg.midMU };
        g_d11ctx->CSSetShader(g_fg.splatCS, 0, 0);
        for (int pass = 0; pass < 2; pass++) {
            fgConsts(m, (float)pass);
            g_d11ctx->CSSetShaderResources(0, 2, sr); g_d11ctx->CSSetUnorderedAccessViews(0, 2, ua, 0);
            g_d11ctx->Dispatch((g_dxgiW + 7) / 8, (g_dxgiH + 7) / 8, 1);
        }
        fgUnbind();
    }
    // the midpoint frame
    {
        ID3D11ShaderResourceView* sr[6] = { g_fg.sh[b][1].srv, g_fg.sh[a][1].srv, g_fg.pixS, g_fg.sh[b][0].srv, g_fg.midMS, g_fg.midDS };
        D3D11_VIEWPORT vp = { 0, 0, (float)g_dxgiW, (float)g_dxgiH, 0, 1 };
        g_d11ctx->OMSetRenderTargets(1, &rtv, 0);
        g_d11ctx->OMSetBlendState(0, 0, 0xFFFFFFFF); g_d11ctx->OMSetDepthStencilState(0, 0);
        g_d11ctx->RSSetState(0); g_d11ctx->RSSetViewports(1, &vp);
        g_d11ctx->IASetInputLayout(0); g_d11ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        g_d11ctx->VSSetShader(g_fg.vs, 0, 0); g_d11ctx->PSSetShader(g_fg.ps, 0, 0);
        g_d11ctx->PSSetShaderResources(0, 6, sr);
        g_d11ctx->Draw(3, 0);  // one full-screen triangle (vs_full)
        fgUnbind();
        // let go of the back buffer before Present
        ID3D11RenderTargetView* nr = 0;
        g_d11ctx->OMSetRenderTargets(1, &nr, 0);
    }
}

static LONGLONG fgQpcFreq() { static LARGE_INTEGER f; if (!f.QuadPart) QueryPerformanceFrequency(&f); return f.QuadPart; }
static LONGLONG fgNow() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }

// FFXICHAIN_FGTIMES=1 (test): the time between presents over frames 60-360 is logged once (generated -> real,
// real -> generated, and real -> real when nothing was generated)
static void fgTimes(bool gen, unsigned k) {
    static int on = -1; static LONGLONG last; static bool lastGen; static double sum[3], sq[3], mx[3]; static unsigned n[3]; static bool done;
    if (on < 0) on = GetEnvironmentVariableA("FFXICHAIN_FGTIMES", 0, 0) > 0;
    if (!on || done) return;
    LONGLONG now = fgNow();
    if (k >= 60 && last) {
        int c = gen ? 1 : lastGen ? 0 : 2;  // 0 gen->real, 1 real->gen, 2 real->real
        double ms = (double)(now - last) * 1000.0 / fgQpcFreq();
        sum[c] += ms; sq[c] += ms * ms; if (ms > mx[c]) mx[c] = ms; n[c]++;
    }
    last = now; lastGen = gen;
    if (k >= 360) {
        done = true;
        const char* nm[3] = { "generated -> real", "real -> generated", "real -> real" };
        for (int c = 0; c < 3; c++) if (n[c]) { double m = sum[c] / n[c]; logf("frame generation times: %s %u x, mean %.2f ms, spread %.2f ms, longest %.2f ms", nm[c], n[c], m, sqrt(sq[c] / n[c] - m * m), mx[c]); }
    }
}

// Present with sync interval 0: the presenter thread does its own pacing (the half-interval wait in fgThread).
static void fgPresentNow(bool gen, unsigned k, ID3D11Texture2D* bb) {
    if (g_fg.dump[0]) fgDump(bb, gen ? "gen" : "real", k);
    fgTimes(gen, k);
    HRESULT hr = g_dxgiSwap->Present(0, 0);
    static int logged;
    if (FAILED(hr) && logged++ < 5) logf("frame generation: Present failed 0x%08lx", hr);
}

// The presenter thread: takes frames off the queue in order, waits on the GPU for their copy ("ready"),
// prepares B, decides whether to generate, presents the midpoint then B, and signals "free" for the slot.
static DWORD WINAPI fgThread(void*) {
    HANDLE timer = CreateWaitableTimerExW(0, 0, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerW(0, FALSE, 0);
    const LONGLONG freq = fgQpcFreq();
    double T = 0;               // smoothed real-frame interval (seconds)
    LONGLONG lastT = 0;
    FgMsg prev = {}; bool havePrev = false;
    DWORD logT = GetTickCount();
    for (;;) {
        EnterCriticalSection(&g_fg.cs);
        bool empty = g_fg.qHead == g_fg.qTail;
        LeaveCriticalSection(&g_fg.cs);
        if (empty) {
            if (g_fg.quit) break;
            WaitForSingleObject(g_fg.evt, 100);
            continue;
        }
        EnterCriticalSection(&g_fg.cs);
        FgMsg m = g_fg.q[g_fg.qHead % 16]; g_fg.qHead++;
        unsigned behind = g_fg.qTail - g_fg.qHead;
        LeaveCriticalSection(&g_fg.cs);
        g_zc.ctx->Wait(g_fg.ready, (UINT64)m.k + 1);  // a GPU-side wait: our D3D11 work runs after Vulkan's copy
        if (m.scene) fgPrep(m);
        double dt = lastT ? (double)(m.t - lastT) / freq : 0;
        lastT = m.t;
        bool hitch = !(dt > 0 && dt < 0.15 && (T == 0 || dt < T * 2.5));  // more than 150 ms apart: nothing sensible to put between
        if (dt > 0 && dt < 0.25) T = T == 0 ? dt : T * 0.8 + dt * 0.2;  // follows a lower frame rate too (a few frames)
        bool want = g_fgLive && !g_fg.quit;
        bool fits = T >= g_fg.minPeriod * 0.95;  // doubled, both frames still get their own refresh
        if (want && m.genWanted && !fits) g_fg.tooFast++;
        // A must be the frame right before B, both with a scene and B with a camera matrix, A's luma still in
        // its texture, no hitch, and nothing else queued (generating while behind only adds latency)
        bool gen = want && m.genWanted && fits && havePrev && prev.k + 1 == m.k && m.scene && prev.scene && m.mValid && g_fg.lumaFrame[(m.k - 1) & 1] == m.k - 1 && !hitch && behind == 0;
        if (want && !m.genWanted) g_fg.notNeeded++;
        else if (want && !gen) { if (!m.scene || !prev.scene) g_fg.skipNoScene++; else if (behind) g_fg.skipBehind++; else if (hitch) g_fg.skipHitch++; }
        if (g_fg.sync && (m.k == 100 || m.k == 199) && g_fg.gpuN) logf("frame generation test: frame %u, %.3f ms GPU per generated frame over %u", m.k, g_fg.gpuMs / g_fg.gpuN, g_fg.gpuN);
        if (g_fg.sync && m.k < 8) logf("frame generation test: frame %u scene %d camera %d, previous %d scene %d, A luma %d, interval %.2f ms%s, %s", m.k, m.scene, m.mValid, havePrev ? (int)prev.k : -1, prev.scene, g_fg.lumaFrame[(m.k - 1) & 1] == m.k - 1, dt * 1000, hitch ? " (hitch)" : "", gen ? "generated" : "real only");
        // buffer 0 is always the one to draw into next with flip model, so it is fetched again after each Present
        ID3D11Texture2D* bb = 0;
        g_dxgiSwap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb);
        if (gen && bb) {
            LONGLONG t0 = fgNow();
            ID3D11RenderTargetView* rtv = fgBackRTV(bb);
            if (rtv) {
                unsigned qi = g_fg.qN & 3;
                bool timed = g_fg.qDis[qi] && g_fg.qN - g_fg.qRead < 4;  // GPU timestamps, 4 in flight at most
                if (timed) { g_d11ctx->Begin(g_fg.qDis[qi]); g_d11ctx->End(g_fg.qBeg[qi]); }
                fgGenerate(m, rtv);
                if (timed) { g_d11ctx->End(g_fg.qEnd[qi]); g_d11ctx->End(g_fg.qDis[qi]); g_fg.qN++; }
                if (g_fgShotWant > 0) fgShot(bb, (m.k - 1) % FG_SLOTS, m.k % FG_SLOTS);
                g_zc.ctx->Signal(g_fg.free, (UINT64)m.k);  // A is no longer read
                fgPresentNow(true, m.k, bb);
                g_fg.gen++; g_fg.genMs += (double)(fgNow() - t0) * 1000.0 / freq;
            } else gen = false;
            bb->Release(); bb = 0;
            // B half an interval after it arrived (sooner if the next frame comes first)
            if (gen && !g_fg.sync) {
                LONGLONG due = m.t + (LONGLONG)(T * 0.5 * freq), now = fgNow();
                if (due > now && timer) {
                    LARGE_INTEGER d; d.QuadPart = -(LONGLONG)((due - now) * 10000000.0 / freq);
                    // negative due time = relative, in 100 ns units; a new frame (evt) cuts the wait short
                    if (SetWaitableTimer(timer, &d, 0, 0, 0, FALSE)) { HANDLE hs[2] = { timer, g_fg.evt }; WaitForMultipleObjects(2, hs, FALSE, 100); }
                }
            }
            g_dxgiSwap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb);
        }
        if (!gen) g_zc.ctx->Signal(g_fg.free, (UINT64)m.k);
        // the real frame B, copied from its slot
        if (bb) {
            g_d11ctx->CopyResource(bb, g_fg.sh[m.k % FG_SLOTS][0].tex);
            fgPresentNow(false, m.k, bb);
            bb->Release();
            g_fg.real++;
        }
        while (g_fg.qRead != g_fg.qN) {  // finished GPU timings, without waiting
            unsigned qi = g_fg.qRead & 3;
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj; UINT64 t0, t1;
            if (g_d11ctx->GetData(g_fg.qDis[qi], &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) break;
            if (g_d11ctx->GetData(g_fg.qBeg[qi], &t0, 8, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK || g_d11ctx->GetData(g_fg.qEnd[qi], &t1, 8, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) break;
            if (!dj.Disjoint && dj.Frequency) { g_fg.gpuMs += (double)(t1 - t0) * 1000.0 / dj.Frequency; g_fg.gpuN++; }
            g_fg.qRead++;
        }
        prev = m; havePrev = true;
        InterlockedExchange(&g_fg.processed, (LONG)m.k + 1);  // FFXICHAIN_FGSYNC: the game waits for this
        if (g_fg.sync) SetEvent(g_fg.doneEvt);
        // the 30 s summary in the log
        if (GetTickCount() - logT > 30000) {
            logT = GetTickCount();
            if (g_fg.slotWaits || g_fg.tooFast) logf("frame generation: the game waited %u times for a copy slot; %u frames too fast to double for the display", g_fg.slotWaits, g_fg.tooFast);
            g_fg.slotWaits = 0; g_fg.tooFast = 0;
            logf("frame generation: %u generated, %u real in 30 s (%u real only: the game held the target); skipped: %u no scene, %u hitch, %u behind; per generated frame %.2f ms CPU, %.2f ms GPU; real interval %.2f ms",
                g_fg.gen, g_fg.real, g_fg.notNeeded, g_fg.skipNoScene, g_fg.skipHitch, g_fg.skipBehind, g_fg.gen ? g_fg.genMs / g_fg.gen : 0.0, g_fg.gpuN ? g_fg.gpuMs / g_fg.gpuN : 0.0, T * 1000);
            g_fg.gen = g_fg.real = g_fg.notNeeded = g_fg.skipNoScene = g_fg.skipHitch = g_fg.skipBehind = 0; g_fg.genMs = 0; g_fg.gpuMs = 0; g_fg.gpuN = 0;
        }
    }
    if (timer) CloseHandle(timer);
    return 0;
}

// Starts the presenter thread (init, and again after a Reset).
static void fgStart() {
    if (g_fg.thread) return;
    g_fg.quit = 0;
    g_fg.thread = CreateThread(0, 0, fgThread, 0, 0, 0);
}
// Stops the thread after it has handled every frame handed over (so no Vulkan copy waits on it any more).
static void fgStop() {
    if (!g_fg.thread) return;
    InterlockedExchange(&g_fg.quit, 1);
    SetEvent(g_fg.evt);
    WaitForSingleObject(g_fg.thread, 5000);
    CloseHandle(g_fg.thread); g_fg.thread = 0;
    g_zc.ctx->Flush();  // the thread signalled 'free' for every frame it took
}

// Once, after zero copy is set up: fences, shaders, resources, the thread. Only reached with
// [FrameGen] Enable = 1; on any error frame generation simply stays off (g_fg.on false).
static const char* fgInit(IDirect3DDevice9* dev) {
    g_fg.sync = GetEnvironmentVariableA("FFXICHAIN_FGSYNC", 0, 0) > 0;
    DWORD n = GetEnvironmentVariableA("FFXICHAIN_FGDUMP", g_fg.dump, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) g_fg.dump[0] = 0;
    // "ready" and "free": shared D3D11 fences imported as Vulkan timeline semaphores (as in zcInit)
    ID3D11Fence** f[2] = { &g_fg.ready, &g_fg.free }; HANDLE* h[2] = { &g_fg.readyH, &g_fg.freeH }; VkSemaphore* sem[2] = { &g_fg.readySem, &g_fg.freeSem };
    for (int i = 0; i < 2; i++) {
        if (FAILED(g_zc.d11->CreateFence(0, D3D11_FENCE_FLAG_SHARED, __uuidof(ID3D11Fence), (void**)f[i]))) return "creating a frame generation fence";
        if (FAILED((*f[i])->CreateSharedHandle(0, GENERIC_ALL, 0, h[i]))) return "sharing a frame generation fence";
        VkSemaphoreTypeCreateInfo st = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
        st.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo si = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &st };
        if (g_zc.CreateSemaphore_(g_zc.dev, &si, 0, sem[i]) != VK_SUCCESS) return "creating a frame generation semaphore";
        VkImportSemaphoreWin32HandleInfoKHR is = { VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR };
        is.semaphore = *sem[i]; is.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT; is.handle = *h[i];
        if (g_zc.ImportSemaphoreWin32Handle(g_zc.dev, &is) != VK_SUCCESS) return "importing a frame generation fence into Vulkan";
    }
    if (FAILED(g_d11->CreateComputeShader(g_fg_prep_cs, sizeof(g_fg_prep_cs), 0, &g_fg.prepCS)) ||
        FAILED(g_d11->CreateComputeShader(g_fg_block_cs, sizeof(g_fg_block_cs), 0, &g_fg.blockCS)) ||
        FAILED(g_d11->CreateComputeShader(g_fg_pixel_cs, sizeof(g_fg_pixel_cs), 0, &g_fg.pixelCS)) ||
        FAILED(g_d11->CreateComputeShader(g_fg_splat_cs, sizeof(g_fg_splat_cs), 0, &g_fg.splatCS)) ||
        FAILED(g_d11->CreateVertexShader(g_fg_full_vs, sizeof(g_fg_full_vs), 0, &g_fg.vs)) ||
        FAILED(g_d11->CreatePixelShader(g_fg_interp_ps, sizeof(g_fg_interp_ps), 0, &g_fg.ps))) return "creating the frame generation shaders";
    D3D11_BUFFER_DESC bd = { 112, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER };  // fgConsts' struct
    if (FAILED(g_d11->CreateBuffer(&bd, 0, &g_fg.cb))) return "creating the frame generation constants";
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(g_d11->CreateSamplerState(&sd, &g_fg.lin))) return "creating the frame generation sampler";
    // GPU timing queries are optional: if one fails, timing is just skipped from that ring entry on
    for (int i = 0; i < 4; i++) {
        D3D11_QUERY_DESC qd = { D3D11_QUERY_TIMESTAMP_DISJOINT }, qt = { D3D11_QUERY_TIMESTAMP };
        if (FAILED(g_d11->CreateQuery(&qd, &g_fg.qDis[i])) || FAILED(g_d11->CreateQuery(&qt, &g_fg.qBeg[i])) || FAILED(g_d11->CreateQuery(&qt, &g_fg.qEnd[i]))) { g_fg.qDis[i] = 0; break; }
    }
    InitializeCriticalSection(&g_fg.cs);
    g_fg.evt = CreateEventA(0, FALSE, FALSE, 0);
    g_fg.doneEvt = CreateEventA(0, FALSE, FALSE, 0);
    g_fg.freeEvt = CreateEventA(0, FALSE, FALSE, 0);
    const char* err = fgCreateSized(dev);
    if (err) return err;
    // the cap: half the display refresh (DWM's rate, dwmapi.dll loaded at run time; anything odd is taken as 60 Hz)
    typedef HRESULT(WINAPI* Dwm_t)(HWND, DWM_TIMING_INFO*);
    HMODULE dwm = LoadLibraryA("dwmapi.dll");
    Dwm_t timing = dwm ? (Dwm_t)GetProcAddress(dwm, "DwmGetCompositionTimingInfo") : 0;
    DWM_TIMING_INFO ti = { sizeof(ti) };
    double hz = 0;
    if (timing && SUCCEEDED(timing(0, &ti)) && ti.rateRefresh.uiDenominator) hz = (double)ti.rateRefresh.uiNumerator / ti.rateRefresh.uiDenominator;
    if (hz < 30 || hz > 1000) hz = 60;
    g_fg.minPeriod = 2.0 / hz;
    g_fgCapPeriod = g_fg.minPeriod;  // Target = 0; fgModeTick sets it for a target frame rate
    g_fg.on = true;
    fgStart();
    logf("frame generation on: display %.3f Hz, the game capped at %.3f fps (one generated frame between every two)%s%s",
        hz, hz / 2, g_fg.sync ? "; test mode: each frame processed before the game goes on" : "", g_fg.dump[0] ? "; frames dumped" : "");
    return 0;
}

// Target frame rate ([FrameGen] Target, live, default 60): frames are generated only when the game cannot hold the
// target by itself. The game's own work per frame (from the end of the frame limiter's wait to the next Present)
// is measured: real frames (limited only by [Chain] FrameLimit) while the game holds OnBelow; after 0.5 s below it
// every real frame gets a generated one (no cap of ours: only [Chain] FrameLimit); back to
// real frames once the work has been under 95% of the target's frame time for 1 second. Target 0: always generate, the game at
// half the display refresh. Called from frameLimitWait (dxgipresent.inc) before every Present, game thread.
static double g_fgSlotWaitSec;  // game-thread time spent waiting for a copy slot (not the game's own work)
static volatile LONG g_fgTarget = 60, g_fgOnBelow = 50;  // [FrameGen] OnBelow (live): generation starts when the game cannot hold this
static bool g_fgGenNow = false;  // start with real frames
static void fgModeTick(double workSec) {
    workSec -= g_fgSlotWaitSec; g_fgSlotWaitSec = 0;  // our own waits are not the game's work
    if (workSec < 0) workSec = 0;
    LONG target = g_fgTarget;
    if (target <= 0) { g_fgGenNow = true; g_fgCapPeriod = g_fg.minPeriod; return; }
    static double ema, slowT, fastT; static LONGLONG last;
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    double dt = last ? (double)(now.QuadPart - last) / fgQpcFreq() : workSec;  // this frame's time
    last = now.QuadPart;
    if (dt > 0.5) dt = 0.5;
    LONG on = g_fgOnBelow > 0 && g_fgOnBelow <= target ? g_fgOnBelow : target;
    double P = 1.0 / target, Pon = 1.0 / on;
    ema = ema == 0 ? workSec : ema * 0.9 + workSec * 0.1;
    if (!g_fgGenNow) {
        // time spent below the start rate, counted down twice as fast while above it: on after 0.5 s
        slowT = workSec > Pon * 1.03 ? slowT + dt : (slowT > 2 * dt ? slowT - 2 * dt : 0);
        if (slowT >= 0.5) { g_fgGenNow = true; fastT = 0; logf("frame generation: the game is below %ld fps (work %.1f ms per frame): every frame gets a generated one", on, ema * 1000); }
    } else {
        fastT = ema < P * 0.95 ? fastT + dt : 0;  // back once it would run above the target (about 63 fps for 60) for 1 s
        if (fastT >= 1.0) { g_fgGenNow = false; slowT = 0; logf("frame generation: the game is above %ld fps again (work %.1f ms per frame): real frames only", target, ema * 1000); }
    }
    // no cap of ours either way (generating or not): only [Chain] FrameLimit applies
    g_fgCapPeriod = 0;
}
// Present (game thread): copy into the slot, hand the frame to the presenter thread. Replaces zcPresent and
// the swapchain Present while frame generation is on; never blocks on the presenter except for a busy slot.
static void fgPresent(IDirect3DDevice9* d) {
    fgmvFrameEnd();
    if (g_fg.waitComposite) {
        if (g_fg.sawComposite) fgCaptureBack(d);  // nothing drawn after the stretch: the frame has no UI
        else if (g_fg.noComposite++ < 3) logf("frame generation: the scene buffer was never drawn onto the window this frame");
        g_fg.waitComposite = false;
    }
    // the finished frame goes to zero copy's private target first (Vulkan never touches the back buffer)
    IDirect3DSurface9* bb = 0;
    if (SUCCEEDED(d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) { d->StretchRect(bb, 0, g_zc.srcSurf, 0, D3DTEXF_NONE); bb->Release(); }
    // DXVK's work up to here must be submitted, and its queue is ours until ReleaseSubmissionQueue
    g_zc.interop->FlushRenderingCommands();
    g_zc.interop->LockSubmissionQueue();
    // DXVK may move any of the three sources (see zcPresent)
    bool moved = false;
    FgSrc* srcs[2] = { &g_fg.scene, &g_fg.depth };
    VkImage now = VK_NULL_HANDLE; VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    g_zc.srcIt->GetVulkanImageInfo(&now, &layout, 0);
    if (now != g_zc.srcImg || layout != g_zc.srcLayout) { g_zc.srcImg = now; g_zc.srcLayout = layout; moved = true; }
    for (FgSrc* s : srcs) {
        s->it->GetVulkanImageInfo(&now, &layout, 0);
        if (now != s->img || layout != s->layout) { s->img = now; s->layout = layout; moved = true; }
    }
    if (moved) {
        g_zc.QueueWaitIdle(g_zc.queue);
        const char* err = g_zc.srcImg && g_fg.scene.img && g_fg.depth.img ? fgRecord() : "a source has no image";
        if (g_zc.relocations++ < 10) logf("frame generation: a source moved by DXVK%s%s", err ? "; " : "", err ? err : "");
        if (err) { g_zc.interop->ReleaseSubmissionQueue(); return; }
    }
    unsigned k = g_fg.k;
    // The slot's previous user (frame k-3) must be done on the presenter side. Checked on the CPU, not as a GPU wait:
    // a GPU wait stalls DXVK's queue (the game's rendering and every readback behind it) whenever our D3D11 work is
    // late, and under GPU load the two queues then wait on each other (11-23: 57 fps -> 5 fps). Normally already done.
    UINT64 need = k >= FG_SLOTS - 1 ? k - (FG_SLOTS - 1) : 0, signal = (UINT64)k + 1;
    if (g_fg.free->GetCompletedValue() < need) {
        // DXVK's queue is not held while we sleep; the wait is subtracted from the game's work (fgModeTick)
        g_zc.interop->ReleaseSubmissionQueue();
        LONGLONG w0 = fgNow();
        if (SUCCEEDED(g_fg.free->SetEventOnCompletion(need, g_fg.freeEvt))) WaitForSingleObject(g_fg.freeEvt, 200);
        g_fgSlotWaitSec += (double)(fgNow() - w0) / fgQpcFreq();
        g_fg.slotWaits++;
        g_zc.interop->LockSubmissionQueue();
    }
    VkSemaphore ss = g_fg.readySem;
    VkTimelineSemaphoreSubmitInfo ts = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    ts.signalSemaphoreValueCount = 1; ts.pSignalSemaphoreValues = &signal;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts };
    si.commandBufferCount = 1; si.pCommandBuffers = &g_fg.cmd[k % FG_SLOTS];
    si.signalSemaphoreCount = 1; si.pSignalSemaphores = &ss;
    VkResult vr = g_zc.QueueSubmit(g_zc.queue, 1, &si, VK_NULL_HANDLE);
    g_zc.interop->ReleaseSubmissionQueue();
    if (vr != VK_SUCCESS) {
        static int logged;
        if (logged++ < 5) logf("frame generation: vkQueueSubmit failed %d; frame not shown", (int)vr);
        return;
    }
    // hand over; a frame without a scene breaks the camera chain, so the next one starts it fresh
    FgMsg m = {};
    m.k = k; m.genWanted = g_fgGenNow; m.scene = g_fg.haveScene; m.mValid = g_fg.haveScene && g_fg.mValid; memcpy(m.M, g_fg.M, sizeof(m.M)); m.t = fgNow();
    if (!g_fg.haveScene) g_fg.prevVPValid = false;
    g_fg.haveScene = false;
    g_fg.k = k + 1;
    EnterCriticalSection(&g_fg.cs);
    if (g_fg.qTail - g_fg.qHead < 16) { g_fg.q[g_fg.qTail % 16] = m; g_fg.qTail++; }  // full queue: the frame is dropped
    LeaveCriticalSection(&g_fg.cs);
    SetEvent(g_fg.evt);
    if (g_fg.sync) while ((unsigned)g_fg.processed < k + 1 && g_fg.thread) WaitForSingleObject(g_fg.doneEvt, 50);
}

// Reset: stop the thread, drop the sized resources; afterwards recreate them and restart.
static void fgBeforeReset() {
    if (!g_fg.on) return;
    fgStop();
    zcIdle();
    fgReleaseSized();
    fgmvRelease();
    mvReleaseShadows();
}
// Zero copy must have survived the Reset (dxgiAfterReset), else frame generation goes off for good.
static void fgAfterReset(IDirect3DDevice9* dev) {
    if (!g_fg.on) return;
    const char* err = g_zc.on ? fgCreateSized(dev) : "zero copy lost";
    if (err) { logf("frame generation off after Reset (%s)", err); g_fg.on = false; return; }
    fgStart();
}

// True once fgInit succeeded; dxgiPresent and the frame limiter ask this every frame.
static bool fgActive() { return g_fg.on; }