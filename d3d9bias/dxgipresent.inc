// DXGI presenter ([Chain] Presenter = dxgi, read at device creation): the backend (DXVK) keeps rendering
// everything, but no longer presents to the game window. It gets a hidden 1x1 window instead; each frame
// its finished back buffer is read back asynchronously into a ring of system-memory surfaces, and the
// previous frame is uploaded to a D3D11 texture and presented through a flip-model DXGI swapchain on the
// real window. On NVIDIA, DXVK's own Vulkan present goes out as GDI copies ("Composed: Copy with GPU GDI")
// unless a hidden driver flag allows DXGI layering; at high frame rates (FFXI uncaps itself while the chat
// line is open) those copies stall the desktop compositor. Flip model does not. Windowed mode only;
// fullscreen and any setup failure fall back to the backend's own present (on the real window).
//
// Zero copy ([Chain] ZeroCopy = 1, default, DXVK only): instead of the system-memory readback, the back
// buffer is copied on the GPU. DXVK's interop interface gives its VkDevice, queue and the back buffer's
// VkImage; a D3D11 shared texture (NT handle) is imported into Vulkan, and one shared D3D11 fence, imported
// as a Vulkan timeline semaphore, orders the two queues: Vulkan waits 2k, copies, signals 2k+1; D3D11 waits
// 2k+1, copies into the swapchain, signals 2k+2. The current frame is shown (no extra frame of latency)
// and the CPU copies nothing. If any step is unavailable the readback path is used.
//
// Also here: the frame limiter ([Chain] FrameLimit), which runs before every Present whichever presenter is in
// use, and the hooks frame generation (fg.inc, fgmv.inc) needs from the presenter. Frame generation is out of
// the GUI and ini but still compiled in; nothing of it runs unless [FrameGen] Enable = 1.
#include <d3d11_4.h>
#include <dxgi1_2.h>
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include "vk/vulkan/vulkan.h"

// DXVK's D3D9 interop interfaces (from its d3d9_interfaces.h), declared here so we need no DXVK headers.
// The GUIDs and vtable order must match DXVK exactly.
MIDL_INTERFACE("d56344f5-8d35-46fd-806d-94c351b472c1")
ID3D9VkInteropTexture : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetVulkanImageInfo(VkImage* pHandle, VkImageLayout* pLayout, VkImageCreateInfo* pInfo) = 0;
};
MIDL_INTERFACE("2eaa4b89-0107-4bdb-87f7-0f541c493ce0")
ID3D9VkInteropDevice : public IUnknown {
    virtual void STDMETHODCALLTYPE GetVulkanHandles(VkInstance* pInstance, VkPhysicalDevice* pPhysDev, VkDevice* pDevice) = 0;
    virtual void STDMETHODCALLTYPE GetSubmissionQueue(VkQueue* pQueue, uint32_t* pQueueIndex, uint32_t* pQueueFamilyIndex) = 0;
    virtual void STDMETHODCALLTYPE TransitionTextureLayout(ID3D9VkInteropTexture* pTexture, const VkImageSubresourceRange* pSubresources,
        VkImageLayout OldLayout, VkImageLayout NewLayout) = 0;
    virtual void STDMETHODCALLTYPE FlushRenderingCommands() = 0;
    virtual void STDMETHODCALLTYPE LockSubmissionQueue() = 0;
    virtual void STDMETHODCALLTYPE ReleaseSubmissionQueue() = 0;
};

typedef HRESULT(WINAPI* D3D11CreateDevice_t)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT,
    ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
static const UINT DXGI_RING = 3;              // readback surfaces, so the CPU never reads one the GPU still writes
static bool g_dxgiOn;                      // presenting through our swapchain
static bool g_dxgiFallback;                // set up for it but failed: backend presents to the real window
static HWND g_dxgiWnd, g_dxgiHidden;       // the game's window, the backend's hidden one
static UINT g_dxgiW, g_dxgiH, g_dxgiSync = 1;  // back buffer size; sync interval from the game's PresentationInterval
static ID3D11Device* g_d11;
static ID3D11DeviceContext* g_d11ctx;
static IDXGISwapChain1* g_dxgiSwap;
static ID3D11Texture2D* g_dxgiUpload;
static IDirect3DSurface9* g_dxgiRing[DXGI_RING];
static unsigned g_dxgiFrame;               // readback frames since the ring was (re)made; 0 = nothing to show yet

// Zero-copy state: Vulkan side on DXVK's device, D3D11 side on ours. The Vulkan functions are fetched by hand
// (VK_NO_PROTOTYPES): we do not link vulkan-1.lib, we borrow the loader DXVK already has in the process.
static struct ZeroCopy {
    bool on;
    ID3D9VkInteropDevice* interop;
    VkDevice dev; VkPhysicalDevice phys; VkQueue queue; uint32_t family;
    PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties;
    PFN_vkCreateImage CreateImage; PFN_vkDestroyImage DestroyImage;
    PFN_vkGetImageMemoryRequirements GetImageMemoryRequirements;
    PFN_vkAllocateMemory AllocateMemory; PFN_vkFreeMemory FreeMemory; PFN_vkBindImageMemory BindImageMemory;
    PFN_vkGetMemoryWin32HandlePropertiesKHR GetMemoryWin32HandleProperties;
    PFN_vkCreateSemaphore CreateSemaphore_; PFN_vkDestroySemaphore DestroySemaphore;
    PFN_vkImportSemaphoreWin32HandleKHR ImportSemaphoreWin32Handle;
    PFN_vkCreateCommandPool CreateCommandPool; PFN_vkDestroyCommandPool DestroyCommandPool;
    PFN_vkFreeCommandBuffers FreeCommandBuffers; PFN_vkAllocateCommandBuffers AllocateCommandBuffers;
    PFN_vkBeginCommandBuffer BeginCommandBuffer; PFN_vkEndCommandBuffer EndCommandBuffer;
    PFN_vkCmdPipelineBarrier CmdPipelineBarrier; PFN_vkCmdCopyImage CmdCopyImage;
    PFN_vkQueueSubmit QueueSubmit; PFN_vkQueueWaitIdle QueueWaitIdle; PFN_vkGetSemaphoreCounterValue GetSemaphoreCounterValue;
    ID3D11Device5* d11; ID3D11DeviceContext4* ctx;
    ID3D11Fence* fence; HANDLE fenceHandle; HANDLE fenceEvent;
    VkSemaphore sem; VkCommandPool pool; VkCommandBuffer cmd;
    UINT64 value;                          // last value signalled by D3D11 (even)
    ID3D11Texture2D* tex; HANDLE texHandle;
    VkImage img; VkDeviceMemory mem;
    IDirect3DTexture9* src; IDirect3DSurface9* srcSurf;  // DXVK-side copy of the back buffer, read by Vulkan
    ID3D9VkInteropTexture* srcIt; VkImage srcImg; VkImageLayout srcLayout;
    unsigned relocations;                  // times DXVK moved a source image (only the first 10 are logged)
} g_zc;

// Frame generation (fg.inc, included later). Kept compiled in; inert unless [FrameGen] Enable = 1.
static bool fgWanted();
static bool fgActive();
static const char* fgInit(IDirect3DDevice9* dev);
static void fgPresent(IDirect3DDevice9* d);
static void fgBeforeDraw(void* dev);
static void fgBeforeReset();
static void fgAfterReset(IDirect3DDevice9* dev);
static int g_mvPosOff = -1;                // fgmv.inc: position offset in stream 0 (-1 = none / pre-transformed)
static UINT g_mvStride0, g_mvOff0;          // stream 0 stride and offset
static IDirect3DIndexBuffer9* g_mvIB;       // the game's index buffer
static void fgmvRecord(int kind, D3DPRIMITIVETYPE type, UINT prims, INT base, UINT mn, UINT nv, UINT startIndex, const void* v, UINT stride, const void* idx, D3DFORMAT idxFmt);
static double g_fgCapPeriod;                // frame generation's cap (seconds per real frame), 0 = none
static volatile LONG g_fgCapOn = 1;         // [FrameGen] Enable (live): the cap applies

// [Chain] ZeroCopy, default on (also with no ini). Asked once, in dxgiCreate.
static bool zcWanted() {
    return !g_ini[0] || GetPrivateProfileIntA("Chain", "ZeroCopy", 1, g_ini) != 0;
}

// Waits until both queues are done with the shared texture (before it is resized or released).
static void zcIdle() {
    if (!g_zc.on) return;
    // DXVK's queue may only be touched while we hold its submission lock
    g_zc.interop->LockSubmissionQueue();
    g_zc.QueueWaitIdle(g_zc.queue);
    g_zc.interop->ReleaseSubmissionQueue();
    if (g_zc.fence->GetCompletedValue() < g_zc.value && SUCCEEDED(g_zc.fence->SetEventOnCompletion(g_zc.value, g_zc.fenceEvent)))
        WaitForSingleObject(g_zc.fenceEvent, 2000);
}

// The size-dependent zero-copy resources (copy target, shared texture, command buffer). Call zcIdle first.
static void zcReleaseSized() {
    if (g_zc.srcIt) { g_zc.srcIt->Release(); g_zc.srcIt = 0; }
    g_zc.srcImg = VK_NULL_HANDLE;
    if (g_zc.srcSurf) { g_zc.srcSurf->Release(); g_zc.srcSurf = 0; }
    if (g_zc.src) { g_zc.src->Release(); g_zc.src = 0; }
    if (g_zc.cmd) g_zc.FreeCommandBuffers(g_zc.dev, g_zc.pool, 1, &g_zc.cmd);
    g_zc.cmd = VK_NULL_HANDLE;
    if (g_zc.img) { g_zc.DestroyImage(g_zc.dev, g_zc.img, 0); g_zc.img = VK_NULL_HANDLE; }
    if (g_zc.mem) { g_zc.FreeMemory(g_zc.dev, g_zc.mem, 0); g_zc.mem = VK_NULL_HANDLE; }
    if (g_zc.texHandle) { CloseHandle(g_zc.texHandle); g_zc.texHandle = 0; }
    if (g_zc.tex) { g_zc.tex->Release(); g_zc.tex = 0; }
}

// Records the copy command buffer from the copy target's current Vulkan image into the shared texture. It is
// recorded once and resubmitted every frame (SIMULTANEOUS_USE), and recorded again only when DXVK moves the
// image (see zcPresent) or the size changes.
static const char* zcRecord() {
    if (g_zc.cmd) { g_zc.FreeCommandBuffers(g_zc.dev, g_zc.pool, 1, &g_zc.cmd); g_zc.cmd = VK_NULL_HANDLE; }
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cai.commandPool = g_zc.pool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1;
    if (g_zc.AllocateCommandBuffers(g_zc.dev, &cai, &g_zc.cmd) != VK_SUCCESS) return "allocating the copy command buffer";
    VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    cbi.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
    g_zc.BeginCommandBuffer(g_zc.cmd, &cbi);
    VkImageSubresourceRange all = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkImageMemoryBarrier pre[2] = { { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER }, { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER } };
    // back buffer: from DXVK's resting layout to transfer source
    pre[0].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; pre[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    pre[0].oldLayout = g_zc.srcLayout; pre[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    pre[0].srcQueueFamilyIndex = pre[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    pre[0].image = g_zc.srcImg; pre[0].subresourceRange = all;
    // shared texture: acquired from D3D11, old contents discarded
    pre[1].srcAccessMask = 0; pre[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    pre[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; pre[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    pre[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL; pre[1].dstQueueFamilyIndex = g_zc.family;
    pre[1].image = g_zc.img; pre[1].subresourceRange = all;
    g_zc.CmdPipelineBarrier(g_zc.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 2, pre);
    VkImageCopy cp = {};
    cp.srcSubresource = cp.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    cp.extent = { g_dxgiW, g_dxgiH, 1 };
    g_zc.CmdCopyImage(g_zc.cmd, g_zc.srcImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_zc.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
    // back buffer: back to the layout DXVK expects it in
    VkImageMemoryBarrier post[2] = { pre[0], pre[1] };
    post[0].srcAccessMask = 0; post[0].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    post[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; post[0].newLayout = g_zc.srcLayout;
    // shared texture: released back to D3D11
    post[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; post[1].dstAccessMask = 0;
    post[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; post[1].newLayout = VK_IMAGE_LAYOUT_GENERAL;
    post[1].srcQueueFamilyIndex = g_zc.family; post[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    g_zc.CmdPipelineBarrier(g_zc.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, 0, 0, 0, 2, post);
    if (g_zc.EndCommandBuffer(g_zc.cmd) != VK_SUCCESS) return "recording the copy";
    return 0;
}

// The shared texture at the current size, imported into Vulkan, plus the copy target and its command buffer.
// The back buffer itself is never touched from Vulkan: DXVK moves it between layouts as it uses it (a
// StretchRect from it made our copy hang the GPU). Each frame DXVK copies it (StretchRect) into a render
// target of ours that nothing else uses, and Vulkan copies from that.
static const char* zcCreateSized(IDirect3DDevice9* dev) {
    if (FAILED(dev->CreateTexture(g_dxgiW, g_dxgiH, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &g_zc.src, 0)) || !g_zc.src)
        return "creating the copy target";
    g_zc.src->GetSurfaceLevel(0, &g_zc.srcSurf);
    ID3D9VkInteropTexture* it = 0;
    if (g_zc.srcSurf) g_zc.srcSurf->QueryInterface(__uuidof(ID3D9VkInteropTexture), (void**)&it);
    if (!it) return "the copy target has no Vulkan interop";
    VkImage bbImg = VK_NULL_HANDLE; VkImageLayout bbLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageCreateInfo bi = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    HRESULT hr = it->GetVulkanImageInfo(&bbImg, &bbLayout, &bi);
    g_zc.srcIt = it;
    if (FAILED(hr) || !bbImg) return "the copy target's Vulkan image is unavailable";
    if (bi.samples != VK_SAMPLE_COUNT_1_BIT || bi.extent.width != g_dxgiW || bi.extent.height != g_dxgiH) return "the copy target is multisampled or another size";
    if (bi.format != VK_FORMAT_B8G8R8A8_UNORM && bi.format != VK_FORMAT_B8G8R8A8_SRGB) {
        logf("DXGI presenter: copy target Vulkan format %d", (int)bi.format);
        return "the copy target is not BGRA8";
    }
    static bool logged;
    if (!logged) { logged = true; logf("DXGI presenter: copy target image layout %d", (int)bbLayout); }

    // D3D11 side: a texture shared by NT handle (what Vulkan's D3D11_TEXTURE import takes)
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = g_dxgiW; td.Height = g_dxgiH; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
    if (FAILED(g_zc.d11->CreateTexture2D(&td, 0, &g_zc.tex))) return "creating the shared texture";
    IDXGIResource1* res = 0;
    g_zc.tex->QueryInterface(__uuidof(IDXGIResource1), (void**)&res);
    hr = res ? res->CreateSharedHandle(0, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, 0, &g_zc.texHandle) : E_NOINTERFACE;
    if (res) res->Release();
    if (FAILED(hr)) return "sharing the texture";

    // Vulkan side: an image with the same description, bound to the imported memory (dedicated allocation,
    // device-local memory preferred when the driver offers it)
    VkExternalMemoryImageCreateInfo ext = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO };
    ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ext };
    ii.imageType = VK_IMAGE_TYPE_2D; ii.format = VK_FORMAT_B8G8R8A8_UNORM; ii.extent = { g_dxgiW, g_dxgiH, 1 };
    ii.mipLevels = 1; ii.arrayLayers = 1; ii.samples = VK_SAMPLE_COUNT_1_BIT; ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (g_zc.CreateImage(g_zc.dev, &ii, 0, &g_zc.img) != VK_SUCCESS) return "creating the Vulkan image for the shared texture";
    VkMemoryRequirements req;
    g_zc.GetImageMemoryRequirements(g_zc.dev, g_zc.img, &req);
    VkMemoryWin32HandlePropertiesKHR hp = { VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR };
    if (g_zc.GetMemoryWin32HandleProperties(g_zc.dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, g_zc.texHandle, &hp) != VK_SUCCESS)
        return "reading the shared texture's memory properties";
    VkPhysicalDeviceMemoryProperties mp;
    g_zc.GetPhysicalDeviceMemoryProperties(g_zc.phys, &mp);
    uint32_t bits = req.memoryTypeBits & hp.memoryTypeBits, type = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount && type == UINT32_MAX; i++)
        if ((bits >> i & 1) && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) type = i;
    for (uint32_t i = 0; i < mp.memoryTypeCount && type == UINT32_MAX; i++)
        if (bits >> i & 1) type = i;
    if (type == UINT32_MAX) return "no memory type fits the shared texture";
    VkMemoryDedicatedAllocateInfo ded = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO };
    ded.image = g_zc.img;
    VkImportMemoryWin32HandleInfoKHR imp = { VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, &ded };
    imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT; imp.handle = g_zc.texHandle;
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp };
    ai.allocationSize = req.size; ai.memoryTypeIndex = type;
    if (g_zc.AllocateMemory(g_zc.dev, &ai, 0, &g_zc.mem) != VK_SUCCESS) return "importing the shared texture into Vulkan";
    if (g_zc.BindImageMemory(g_zc.dev, g_zc.img, g_zc.mem, 0) != VK_SUCCESS) return "binding the shared texture's memory";

    g_zc.srcImg = bbImg; g_zc.srcLayout = bbLayout;
    return zcRecord();
}

// Once, after our D3D11 device exists: DXVK's Vulkan handles, the functions, the shared fence.
static const char* zcInit(IDirect3DDevice9* dev) {
    dev->QueryInterface(__uuidof(ID3D9VkInteropDevice), (void**)&g_zc.interop);
    if (!g_zc.interop) return "the backend has no Vulkan interop (not DXVK)";
    VkInstance inst = VK_NULL_HANDLE; uint32_t qi = 0;
    g_zc.interop->GetVulkanHandles(&inst, &g_zc.phys, &g_zc.dev);
    g_zc.interop->GetSubmissionQueue(&g_zc.queue, &qi, &g_zc.family);
    // DXVK has already loaded the Vulkan loader; we only look it up, never load our own
    HMODULE vk = GetModuleHandleA("vulkan-1.dll");
    PFN_vkGetInstanceProcAddr gipa = vk ? (PFN_vkGetInstanceProcAddr)GetProcAddress(vk, "vkGetInstanceProcAddr") : 0;
    if (!gipa || !inst || !g_zc.dev || !g_zc.queue) return "DXVK's Vulkan handles are unavailable";
    PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
    if (!gdpa) return "vkGetDeviceProcAddr";
    g_zc.GetPhysicalDeviceMemoryProperties = (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(inst, "vkGetPhysicalDeviceMemoryProperties");
    // device functions straight from the device; a null one means DXVK did not enable that extension
#define ZC_FN(name, member) if (!(g_zc.member = (PFN_vk##name)gdpa(g_zc.dev, "vk" #name))) return "vk" #name " (device extension not enabled)";
    ZC_FN(CreateImage, CreateImage) ZC_FN(DestroyImage, DestroyImage) ZC_FN(GetImageMemoryRequirements, GetImageMemoryRequirements)
    ZC_FN(AllocateMemory, AllocateMemory) ZC_FN(FreeMemory, FreeMemory) ZC_FN(BindImageMemory, BindImageMemory)
    ZC_FN(GetMemoryWin32HandlePropertiesKHR, GetMemoryWin32HandleProperties)
    ZC_FN(CreateSemaphore, CreateSemaphore_) ZC_FN(DestroySemaphore, DestroySemaphore)
    ZC_FN(ImportSemaphoreWin32HandleKHR, ImportSemaphoreWin32Handle)
    ZC_FN(CreateCommandPool, CreateCommandPool) ZC_FN(DestroyCommandPool, DestroyCommandPool) ZC_FN(FreeCommandBuffers, FreeCommandBuffers)
    ZC_FN(AllocateCommandBuffers, AllocateCommandBuffers) ZC_FN(BeginCommandBuffer, BeginCommandBuffer) ZC_FN(EndCommandBuffer, EndCommandBuffer)
    ZC_FN(CmdPipelineBarrier, CmdPipelineBarrier) ZC_FN(CmdCopyImage, CmdCopyImage) ZC_FN(QueueSubmit, QueueSubmit) ZC_FN(QueueWaitIdle, QueueWaitIdle) ZC_FN(GetSemaphoreCounterValue, GetSemaphoreCounterValue)
#undef ZC_FN
    if (!g_zc.GetPhysicalDeviceMemoryProperties) return "vkGetPhysicalDeviceMemoryProperties";
    g_d11->QueryInterface(__uuidof(ID3D11Device5), (void**)&g_zc.d11);
    g_d11ctx->QueryInterface(__uuidof(ID3D11DeviceContext4), (void**)&g_zc.ctx);
    if (!g_zc.d11 || !g_zc.ctx) return "D3D11.4 (shared fences) unavailable";
    if (FAILED(g_zc.d11->CreateFence(0, D3D11_FENCE_FLAG_SHARED, __uuidof(ID3D11Fence), (void**)&g_zc.fence))) return "creating the shared fence";
    if (FAILED(g_zc.fence->CreateSharedHandle(0, GENERIC_ALL, 0, &g_zc.fenceHandle))) return "sharing the fence";
    g_zc.fenceEvent = CreateEventA(0, FALSE, FALSE, 0);
    // the shared D3D11 fence becomes a Vulkan timeline semaphore (Vulkan calls the handle type a D3D12 fence)
    VkSemaphoreTypeCreateInfo st = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
    st.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo si = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &st };
    if (g_zc.CreateSemaphore_(g_zc.dev, &si, 0, &g_zc.sem) != VK_SUCCESS) return "creating the timeline semaphore";
    VkImportSemaphoreWin32HandleInfoKHR is = { VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR };
    is.semaphore = g_zc.sem; is.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT; is.handle = g_zc.fenceHandle;
    if (g_zc.ImportSemaphoreWin32Handle(g_zc.dev, &is) != VK_SUCCESS) return "importing the fence into Vulkan";
    VkCommandPoolCreateInfo pi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    pi.queueFamilyIndex = g_zc.family;
    if (g_zc.CreateCommandPool(g_zc.dev, &pi, 0, &g_zc.pool) != VK_SUCCESS) return "creating the command pool";
    return zcCreateSized(dev);
}

// [Debug] PresentCheck = 1 (read at device creation): every 60th frame the swapchain buffer is read back
// and compared with DXVK's back buffer; the result is logged.
static bool g_zcCheck;
static int g_zcMode;  // [Debug] ZeroCopyMode: 1 = CPU waits instead of the shared fence (diagnosis)
static unsigned g_zcFrames;
// The check itself: DXVK's back buffer read back through ring surface 0 and compared, colour channels only,
// with a staging copy of the swapchain buffer. Slow (both reads wait for the GPU); diagnosis only.
static void zcCheck(IDirect3DDevice9* d, ID3D11Texture2D* target) {
    IDirect3DSurface9* bb = 0;
    if (FAILED(d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return;
    HRESULT hr = d->GetRenderTargetData(bb, g_dxgiRing[0]);
    bb->Release();
    D3D11_TEXTURE2D_DESC td; target->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
    ID3D11Texture2D* st = 0;
    if (FAILED(hr) || FAILED(g_d11->CreateTexture2D(&td, 0, &st))) return;
    g_zc.ctx->CopyResource(st, target);
    D3DLOCKED_RECT lr; D3D11_MAPPED_SUBRESOURCE map;
    if (SUCCEEDED(g_dxgiRing[0]->LockRect(&lr, 0, D3DLOCK_READONLY))) {
        if (SUCCEEDED(g_zc.ctx->Map(st, 0, D3D11_MAP_READ, 0, &map))) {
            unsigned diff = 0, maxd = 0;
            DWORD sample = 0;
            for (UINT y = 0; y < g_dxgiH; y++) {
                const BYTE* a = (const BYTE*)lr.pBits + y * lr.Pitch, * b = (const BYTE*)map.pData + y * map.RowPitch;
                for (UINT x = 0; x < g_dxgiW * 4; x++) {
                    if ((x & 3) == 3) continue;
                    unsigned dd = a[x] > b[x] ? a[x] - b[x] : b[x] - a[x];
                    if (dd) { diff++; if (dd > maxd) maxd = dd; }
                }
            }
            sample = *(const DWORD*)((const BYTE*)map.pData + (g_dxgiH / 2) * map.RowPitch + (g_dxgiW / 2) * 4);
            logf("present check frame %u: %u channel values differ (max %u) of %u; centre pixel %08lx", g_zcFrames, diff, maxd, g_dxgiW * g_dxgiH * 3, sample);
            g_zc.ctx->Unmap(st, 0);
        }
        g_dxgiRing[0]->UnlockRect();
    }
    st->Release();
}

// One frame: Vulkan copies the back buffer into the shared texture, D3D11 copies it into the swapchain.
// Fence values: Vulkan waits for D3D11's last (even) value, signals the next odd one; D3D11 waits for that and
// signals the next even one. Every exit must leave the fence at an even value both sides agree on.
static void zcPresent(IDirect3DDevice9* d) {
    UINT64 wait = g_zc.value, signal = g_zc.value + 1;
    if (g_zcCheck && g_zcFrames < 400 && g_zcFrames % 10 == 0) {
        uint64_t vkv = 0; g_zc.GetSemaphoreCounterValue(g_zc.dev, g_zc.sem, &vkv);
        logf("zero copy frame %u: next wait %llu, D3D11 fence completed %llu, Vulkan semaphore %llu", g_zcFrames, wait,
            g_zc.fence->GetCompletedValue(), (unsigned long long)vkv);
    }
    IDirect3DSurface9* bb = 0;
    if (SUCCEEDED(d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
        d->StretchRect(bb, 0, g_zc.srcSurf, 0, D3DTEXF_NONE);
        bb->Release();
    }
    // submit DXVK's pending work (including that StretchRect) before ours, then hold its queue
    g_zc.interop->FlushRenderingCommands();
    g_zc.interop->LockSubmissionQueue();
    // DXVK 3 relocates images (memory defragmentation, new VkImage): re-read the handle every frame and
    // re-record the copy when it changed. Nothing of ours may still use the old command buffer.
    VkImage now = VK_NULL_HANDLE; VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    g_zc.srcIt->GetVulkanImageInfo(&now, &layout, 0);
    if (now != g_zc.srcImg || layout != g_zc.srcLayout) {
        g_zc.QueueWaitIdle(g_zc.queue);
        g_zc.srcImg = now; g_zc.srcLayout = layout;
        const char* err = now ? zcRecord() : "the copy target has no image";
        if (g_zc.relocations++ < 10) logf("DXGI presenter: copy target moved by DXVK (image %llx, layout %d)%s%s", (unsigned long long)now, (int)layout,
            err ? "; " : "", err ? err : "");
        if (err) {
            // as for a failed submit below: zero copy off, readback from the next frame
            g_zc.interop->ReleaseSubmissionQueue();
            g_zc.value = signal + 1;
            g_zc.ctx->Signal(g_zc.fence, g_zc.value);
            g_zc.on = false; g_dxgiFrame = 0;
            return;
        }
    }
    VkTimelineSemaphoreSubmitInfo ts = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    ts.waitSemaphoreValueCount = 1; ts.pWaitSemaphoreValues = &wait;
    ts.signalSemaphoreValueCount = 1; ts.pSignalSemaphoreValues = &signal;
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts };
    si.waitSemaphoreCount = 1; si.pWaitSemaphores = &g_zc.sem; si.pWaitDstStageMask = &stage;
    si.commandBufferCount = 1; si.pCommandBuffers = &g_zc.cmd;
    si.signalSemaphoreCount = 1; si.pSignalSemaphores = &g_zc.sem;
    // [Debug] ZeroCopyMode = 1: no semaphores at all, the CPU waits for Vulkan to finish instead
    if (g_zcMode == 1) { si.waitSemaphoreCount = 0; si.signalSemaphoreCount = 0; si.pNext = 0; }
    VkResult vr = g_zc.QueueSubmit(g_zc.queue, 1, &si, VK_NULL_HANDLE);
    if (g_zcMode == 1 && vr == VK_SUCCESS) vr = g_zc.QueueWaitIdle(g_zc.queue);
    g_zc.interop->ReleaseSubmissionQueue();
    if (vr != VK_SUCCESS) {
        // keep the fence sequence consistent and fall back to the readback path from the next frame
        logf("DXGI presenter: vkQueueSubmit failed %d; zero copy off, using readback", (int)vr);
        g_zc.value = signal + 1;
        g_zc.ctx->Signal(g_zc.fence, g_zc.value);
        g_zc.on = false; g_dxgiFrame = 0;
        return;
    }
    if (g_zcMode != 1) g_zc.ctx->Wait(g_zc.fence, signal);  // a GPU-side wait: the CPU goes straight on
    ID3D11Texture2D* target = 0;
    if (SUCCEEDED(g_dxgiSwap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&target)) && target) {
        g_zc.ctx->CopyResource(target, g_zc.tex);
        if (g_zcCheck && g_zcFrames % 60 == 30) zcCheck(d, target);
        target->Release();
    }
    g_zc.value = signal + 1;
    if (g_zcMode != 1) g_zc.ctx->Signal(g_zc.fence, g_zc.value);
    g_zcFrames++;
}

// [Chain] Presenter = dxgi (default "backend"). Reads the ini, so only asked at device creation and Reset.
static bool dxgiWanted() {
    char v[32] = "";
    if (g_ini[0]) GetPrivateProfileStringA("Chain", "Presenter", "backend", v, sizeof(v), g_ini);
    return _stricmp(v, "dxgi") == 0;
}

// The 1x1 tool window the backend presents to instead of the game window (made once, never shown).
static HWND dxgiHiddenWindow() {
    if (g_dxgiHidden) return g_dxgiHidden;
    WNDCLASSA wc = {};
    wc.lpfnWndProc = DefWindowProcA; wc.hInstance = GetModuleHandleA(0); wc.lpszClassName = "ffxichain_hidden_present";
    RegisterClassA(&wc);
    g_dxgiHidden = CreateWindowExA(WS_EX_TOOLWINDOW, wc.lpszClassName, "", WS_POPUP, 0, 0, 1, 1, 0, 0, wc.hInstance, 0);
    return g_dxgiHidden;
}

// Before the backend creates its device (or resets it): remember the real window and size, hand the
// backend the hidden window. Returns the focus window to pass on.
static HWND dxgiRedirect(D3DPRESENT_PARAMETERS* pp, HWND focus) {
    if (!pp || !pp->Windowed || (!g_dxgiOn && !dxgiWanted()) || g_dxgiFallback) return focus;
    HWND real = pp->hDeviceWindow ? pp->hDeviceWindow : focus ? focus : g_dxgiWnd;
    if (!real || real == g_dxgiHidden) return focus;
    // a 0 back buffer size means "the window's client size"; with the hidden window that would be 1x1, so it
    // is filled in from the real window here
    RECT rc = {};
    GetClientRect(real, &rc);
    if (!pp->BackBufferWidth) pp->BackBufferWidth = rc.right - rc.left;
    if (!pp->BackBufferHeight) pp->BackBufferHeight = rc.bottom - rc.top;
    if (!pp->BackBufferWidth || !pp->BackBufferHeight) return focus;
    HWND hidden = dxgiHiddenWindow();
    if (!hidden) return focus;
    g_dxgiWnd = real;
    g_dxgiW = pp->BackBufferWidth; g_dxgiH = pp->BackBufferHeight;
    g_dxgiSync = pp->PresentationInterval == D3DPRESENT_INTERVAL_IMMEDIATE ? 0 : 1;
    pp->hDeviceWindow = hidden;
    return hidden;
}

// The readback ring and upload texture (they follow the back buffer size).
static void dxgiReleaseSized() {
    for (UINT i = 0; i < DXGI_RING; i++) if (g_dxgiRing[i]) { g_dxgiRing[i]->Release(); g_dxgiRing[i] = 0; }
    if (g_dxgiUpload) { g_dxgiUpload->Release(); g_dxgiUpload = 0; }
    g_dxgiFrame = 0;
}

// Made even when zero copy will be used: it is the fallback if zero copy fails later, and zcCheck uses ring 0.
static bool dxgiCreateSized(IDirect3DDevice9* dev) {
    for (UINT i = 0; i < DXGI_RING; i++)
        if (FAILED(dev->CreateOffscreenPlainSurface(g_dxgiW, g_dxgiH, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &g_dxgiRing[i], 0)))
            return false;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = g_dxgiW; td.Height = g_dxgiH; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DYNAMIC; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    return SUCCEEDED(g_d11->CreateTexture2D(&td, 0, &g_dxgiUpload));
}

// Gives up on our presenter for the rest of the session: g_dxgiFallback stops dxgiRedirect from handing the
// backend the hidden window again.
static void dxgiFail(const char* what, HRESULT hr) {
    logf("DXGI presenter: %s failed (0x%08lx); the backend presents to the game window instead", what, hr);
    g_dxgiOn = false; g_dxgiFallback = true;
}

// After the backend created its device on the hidden window: our D3D11 device and flip-model swapchain.
static void dxgiCreate(IDirect3DDevice9* dev) {
    if (!g_dxgiWnd || g_dxgiOn) return;
    HMODULE m = LoadLibraryA("d3d11.dll");
    D3D11CreateDevice_t create = m ? (D3D11CreateDevice_t)GetProcAddress(m, "D3D11CreateDevice") : 0;
    if (!create) { dxgiFail("loading d3d11.dll", E_FAIL); return; }
    HRESULT hr = create(0, D3D_DRIVER_TYPE_HARDWARE, 0, 0, 0, 0, D3D11_SDK_VERSION, &g_d11, 0, &g_d11ctx);
    if (FAILED(hr)) { dxgiFail("D3D11CreateDevice", hr); return; }
    IDXGIDevice* dxgiDev = 0; IDXGIAdapter* adapter = 0; IDXGIFactory2* factory = 0;
    g_d11->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgiDev);
    if (dxgiDev) dxgiDev->GetAdapter(&adapter);
    if (adapter) adapter->GetParent(__uuidof(IDXGIFactory2), (void**)&factory);
    if (!factory) { dxgiFail("getting the DXGI factory", E_NOINTERFACE); return; }
    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width = g_dxgiW; sd.Height = g_dxgiH; sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = fgWanted() ? 3 : 2;  // frame generation presents twice per frame, so it gets a spare buffer
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;  // flip model: lower latency and proper pacing (blt model was in use by mistake 11-23..11-24)
    hr = factory->CreateSwapChainForHwnd(g_d11, g_dxgiWnd, &sd, 0, 0, &g_dxgiSwap);
    // FFXI handles its own window; DXGI must not react to Alt+Enter or window messages on it
    if (SUCCEEDED(hr)) factory->MakeWindowAssociation(g_dxgiWnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    factory->Release(); adapter->Release(); dxgiDev->Release();
    if (FAILED(hr)) { dxgiFail("CreateSwapChainForHwnd", hr); return; }
    if (!dxgiCreateSized(dev)) { dxgiFail("creating the readback ring", E_FAIL); return; }
    g_dxgiOn = true;
    if (zcWanted()) {
        g_zcCheck = GetPrivateProfileIntA("Debug", "PresentCheck", 0, g_ini) != 0;
        g_zcMode = GetPrivateProfileIntA("Debug", "ZeroCopyMode", 0, g_ini);
        const char* err = zcInit(dev);
        g_zc.on = !err;
        if (err) logf("DXGI presenter: zero copy unavailable (%s); using readback", err);
    }
    if (fgWanted()) {
        const char* err = g_zc.on ? fgInit(dev) : "it needs zero copy (DXVK, [Chain] ZeroCopy = 1)";
        if (err) logf("frame generation unavailable: %s", err);
    }
    logf("DXGI presenter on: %ux%u, flip model on the game window, sync interval %u, %s (backend renders on a hidden window)",
        g_dxgiW, g_dxgiH, g_dxgiSync, g_zc.on ? "zero copy (GPU copy, no extra frame)" : "readback (one frame behind)");
}

// Replaces the backend's Present. Frame generation takes the frame when it is on; else zero copy shows this
// frame; else (readback) this frame is read back and the previous one shown. Always reports success to the
// game, since a failed DXGI Present is only logged.
static HRESULT dxgiPresent(void* dev, const RECT* a, const RECT* b, HWND w, const RGNDATA* r) {
    IDirect3DDevice9* d = (IDirect3DDevice9*)dev;
    if (g_zc.on && fgActive()) { fgPresent(d); return D3D_OK; }
    if (g_zc.on) {
        zcPresent(d);
        HRESULT hr = g_dxgiSwap->Present(g_dxgiSync, 0);
        static int logged;
        if (FAILED(hr) && logged++ < 5) logf("DXGI presenter: Present failed 0x%08lx", hr);
        return D3D_OK;
    }
    IDirect3DSurface9* bb = 0;
    if (FAILED(d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return D3D_OK;
    // queue this frame's readback; locking last frame's surface below then rarely has to wait
    UINT slot = g_dxgiFrame % DXGI_RING;
    d->GetRenderTargetData(bb, g_dxgiRing[slot]);
    bb->Release();
    if (g_dxgiFrame >= 1) {
        IDirect3DSurface9* src = g_dxgiRing[(g_dxgiFrame - 1) % DXGI_RING];
        D3DLOCKED_RECT lr;
        D3D11_MAPPED_SUBRESOURCE map;
        if (SUCCEEDED(src->LockRect(&lr, 0, D3DLOCK_READONLY))) {
            if (SUCCEEDED(g_d11ctx->Map(g_dxgiUpload, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
                for (UINT y = 0; y < g_dxgiH; y++)
                    memcpy((BYTE*)map.pData + y * map.RowPitch, (BYTE*)lr.pBits + y * lr.Pitch, g_dxgiW * 4);
                g_d11ctx->Unmap(g_dxgiUpload, 0);
            }
            src->UnlockRect();
        }
        ID3D11Texture2D* target = 0;
        if (SUCCEEDED(g_dxgiSwap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&target)) && target) {
            g_d11ctx->CopyResource(target, g_dxgiUpload);
            target->Release();
        }
        HRESULT hr = g_dxgiSwap->Present(g_dxgiSync, 0);
        static int logged;
        if (FAILED(hr) && logged++ < 5) logf("DXGI presenter: Present failed 0x%08lx", hr);
    }
    g_dxgiFrame++;
    return D3D_OK;
}

// Frame limiter ([Chain] FrameLimit = fps, live; 0 = off), applied before every Present. With the DXGI
// presenter DXVK's own d3d9.maxFrameRate never runs (its Present is bypassed). A high-resolution waitable
// timer sleeps until about 1 ms before the deadline, then the rest is spun. Deadlines advance by a fixed
// period so the rate stays exact; a frame that runs late restarts the schedule instead of bursting.
static volatile LONG g_frameLimit;         // [Chain] FrameLimit, set by the ini reload
static volatile LONG g_csOverride;         // the cutscene speed-up's frame limit is in force (GameSpeed lets it run fast)
static void fgModeTick(double workSec);  // fg.inc
static bool fgActive();
static void frameLimitWaitInner();
// The wait, plus frame generation's measurement of the game's own work: the time from the end of the last
// wait to now (only when frame generation is on and enabled).
static void frameLimitWait() {
    static LONGLONG lastEnd; static LARGE_INTEGER fq;
    if (!fq.QuadPart) QueryPerformanceFrequency(&fq);
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    if (lastEnd && fgActive() && g_fgCapOn) fgModeTick((double)(t.QuadPart - lastEnd) / fq.QuadPart);
    frameLimitWaitInner();
    QueryPerformanceCounter(&t); lastEnd = t.QuadPart;
}
// The period is the longer of [Chain] FrameLimit and frame generation's cap.
static void frameLimitWaitInner() {
    static LARGE_INTEGER freq;
    static LONGLONG next;
    static HANDLE timer;
    LONG fps = g_frameLimit;
    LONG bg = gfBackgroundLimit();  // another window in front: [Chain] BackgroundFPS
    if (bg > 0 && (fps <= 0 || bg < fps)) fps = bg;
    double cap = g_fgCapOn ? g_fgCapPeriod : 0;  // frame generation: at most half the display refresh
    if (fps <= 0 && cap <= 0) { next = 0; return; }
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    if (!timer) {
        timer = CreateWaitableTimerExW(0, 0, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        if (!timer) timer = CreateWaitableTimerW(0, FALSE, 0);
    }
    LONGLONG period = fps > 0 ? freq.QuadPart / fps : 0;
    if ((LONGLONG)(cap * freq.QuadPart) > period) period = (LONGLONG)(cap * freq.QuadPart);
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    if (!next || now.QuadPart > next + period) { next = now.QuadPart + period; return; }  // first frame, or more than a period late
    LONGLONG left = next - now.QuadPart, margin = freq.QuadPart / 1000;
    // the timer is not precise to the millisecond, hence the 1 ms margin left for the spin
    if (left > margin && timer) {
        LARGE_INTEGER due; due.QuadPart = -(LONGLONG)((left - margin) * 10000000.0 / freq.QuadPart);
        if (SetWaitableTimer(timer, &due, 0, 0, 0, FALSE)) WaitForSingleObject(timer, INFINITE);
    }
    do { YieldProcessor(); QueryPerformanceCounter(&now); } while (now.QuadPart < next);
    next += period;
}

// Before Reset: nothing may still be copying from the old back buffer.
static void dxgiBeforeReset() {
    fgBeforeReset();
    zcIdle();
    if (g_zc.on) zcReleaseSized();  // D3DPOOL_DEFAULT resources must be gone before Reset
}

// Reset: the backend keeps the hidden window; our swapchain and ring follow the new size.
static void dxgiAfterReset(IDirect3DDevice9* dev, HRESULT hr) {
    if (!g_dxgiOn || FAILED(hr)) return;
    dxgiReleaseSized();
    if (g_zc.on) zcReleaseSized();
    g_d11ctx->ClearState();
    HRESULT rh = g_dxgiSwap->ResizeBuffers(0, g_dxgiW, g_dxgiH, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(rh) || !dxgiCreateSized(dev)) { dxgiFail("resizing after Reset", rh); return; }
    if (g_zc.on) {
        const char* err = zcCreateSized(dev);
        if (err) { logf("DXGI presenter: zero copy lost after Reset (%s); using readback", err); g_zc.on = false; }
    }
    fgAfterReset(dev);
    logf("DXGI presenter: reset to %ux%u", g_dxgiW, g_dxgiH);
}
