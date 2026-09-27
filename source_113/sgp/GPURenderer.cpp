// GPURenderer.cpp — SDL_GPU present of the CPU framebuffer + fullscreen backdrop layer.
//
// Present flow per frame:
//   1. (once) upload CPU B5G6R5 frame into a persistent transfer buffer
//   2. copy pass -> SDL_GPUTexture (native B5G6R5 sample)
//   3. render pass: clear black
//        a. draw fullscreen backdrop (B8G8R8A8, linear) if a backdrop is set
//        b. draw the letterboxed game quad (B5G6R5, nearest) on top
//   4. submit & present

#include "GPURenderer.h"
#include "DebugConsole.h"
#include "SpriteAtlas.h"
#include "gpu_shaders.h"   // kQuadVS_DXIL[], kQuadPS_DXIL[]

#include <cstdint>
#include <cstdlib>
#include <cstring>

// ──────────────────────────────────────────────────────────────────────────────
// Internal state
// ──────────────────────────────────────────────────────────────────────────────
static SDL_GPUDevice*            g_dev            = nullptr;
static SDL_Window*               g_wnd            = nullptr;
static SDL_GPUTexture*           g_tex            = nullptr;   // B5G6R5 game-frame texture
static SDL_GPUSampler*           g_sampler        = nullptr;   // nearest (game pixels)
static SDL_GPUSampler*           g_samplerLinear  = nullptr;   // linear  (backdrop scaling)
static SDL_GPUGraphicsPipeline*  g_pipe           = nullptr;
static SDL_GPUTransferBuffer*    g_xfer           = nullptr;   // persistent game upload buffer
static int                       g_texW           = 0;
static int                       g_texH           = 0;
static bool                      g_active         = false;

// Shader format that matches the GPU device actually selected at init.
// D3D12 -> DXIL, Vulkan -> SPIR-V. Set in GPURendererInit().
static SDL_GPUShaderFormat       g_shaderFormat   = SDL_GPU_SHADERFORMAT_INVALID;

// Backdrop layer (fullscreen, drawn behind the game canvas)
static SDL_GPUTexture*           g_backdropTex    = nullptr;
static int                       g_backdropW      = 0;
static int                       g_backdropH      = 0;

// ──────────────────────────────────────────────────────────────────────────────
// Shader helper
// ──────────────────────────────────────────────────────────────────────────────
static SDL_GPUShader* MakeShader(SDL_GPUDevice* dev,
                                 const unsigned char* code, size_t sz,
                                 SDL_GPUShaderStage stage,
                                 Uint32 nSamplers, Uint32 nUBO)
{
    SDL_GPUShaderCreateInfo ci = {};
    ci.code              = reinterpret_cast<const Uint8*>(code);
    ci.code_size         = sz;
    ci.entrypoint        = (stage == SDL_GPU_SHADERSTAGE_VERTEX) ? "vs_main" : "ps_main";
    ci.format            = g_shaderFormat;
    ci.stage             = stage;
    ci.num_samplers      = nSamplers;
    ci.num_uniform_buffers = nUBO;
    return SDL_CreateGPUShader(dev, &ci);
}

// ──────────────────────────────────────────────────────────────────────────────
// Game-frame resources (created lazily on first present / resolution change)
// ──────────────────────────────────────────────────────────────────────────────
static bool AllocFrameResources(int iW, int iH)
{
    SDL_GPUTextureCreateInfo tci = {};
    tci.type                 = SDL_GPU_TEXTURETYPE_2D;
    // Native JA2 backbuffer layout is little-endian RGB565 = bits 0-4 B, 5-10 G, 11-15 R,
    // which is exactly DXGI B5G6R5. Upload it verbatim instead of converting on the CPU.
    tci.format               = SDL_GPU_TEXTUREFORMAT_B5G6R5_UNORM;
    tci.usage                = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    tci.width                = (Uint32)iW;
    tci.height               = (Uint32)iH;
    tci.layer_count_or_depth = 1;
    tci.num_levels           = 1;
    g_tex = SDL_CreateGPUTexture(g_dev, &tci);
    if (!g_tex) { DBGC(0,"[GPU] CreateGPUTexture failed: %s", SDL_GetError()); return false; }

    SDL_GPUTransferBufferCreateInfo xci = {};
    xci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    xci.size  = (Uint32)(iW * iH * 2);   // B5G6R5, same 2 bytes/pixel as the CPU frame buffer
    g_xfer = SDL_CreateGPUTransferBuffer(g_dev, &xci);
    if (!g_xfer) { DBGC(0,"[GPU] CreateGPUTransferBuffer failed: %s", SDL_GetError()); return false; }

    g_texW = iW;  g_texH = iH;
    return true;
}

static bool BuildPipeline()
{
    SDL_GPUShader* vs = MakeShader(g_dev,
                                   kQuadVS_DXIL, sizeof(kQuadVS_DXIL),
                                   SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);  // 1 UBO
    SDL_GPUShader* ps = MakeShader(g_dev,
                                   kQuadPS_DXIL, sizeof(kQuadPS_DXIL),
                                   SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0); // 1 sampler
    if (!vs || !ps) {
        DBGC(0,"[GPU] Shader creation failed: %s", SDL_GetError());
        if (vs) SDL_ReleaseGPUShader(g_dev, vs);
        if (ps) SDL_ReleaseGPUShader(g_dev, ps);
        return false;
    }

    SDL_GPUTextureFormat swapFmt = SDL_GetGPUSwapchainTextureFormat(g_dev, g_wnd);

    SDL_GPUColorTargetDescription cd = {};
    cd.format = swapFmt;

    SDL_GPUGraphicsPipelineCreateInfo pci = {};
    pci.vertex_shader   = vs;
    pci.fragment_shader = ps;
    pci.primitive_type  = SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP;
    pci.target_info.color_target_descriptions = &cd;
    pci.target_info.num_color_targets         = 1;

    g_pipe = SDL_CreateGPUGraphicsPipeline(g_dev, &pci);
    SDL_ReleaseGPUShader(g_dev, vs);
    SDL_ReleaseGPUShader(g_dev, ps);
    if (!g_pipe) { DBGC(0,"[GPU] CreatePipeline failed: %s", SDL_GetError()); return false; }
    return true;
}

// ──────────────────────────────────────────────────────────────────────────────
// Raw B5G6R5 upload: pack the (possibly padded) source rows into a tight buffer.
// The GPU samples the texture natively, so no per-pixel CPU work is needed here.
// ──────────────────────────────────────────────────────────────────────────────
static void PackB5G6R5(const void* src, int srcPitch, void* dst, int w, int h)
{
    const size_t rowBytes = (size_t)w * 2;
    const uint8_t* s = static_cast<const uint8_t*>(src);
    uint8_t*       d = static_cast<uint8_t*>(dst);
    for (int y = 0; y < h; ++y) {
        memcpy(d + (size_t)y * rowBytes, s + (size_t)y * srcPitch, rowBytes);
    }
}

// ──────────────────────────────────────────────────────────────────────────────
// Public API
// ──────────────────────────────────────────────────────────────────────────────
bool GPURendererInit(SDL_Window* pWindow)
{
    // ── Device creation with Vulkan-ready diagnostics ─────────────────────────
    // Declare both DXIL (D3D12) and SPIR-V (Vulkan) capability; SDL picks the
    // first driver that works. Driver override precedence:
    //   JA2_GPU_DRIVER env (app-level)  >  SDL_GPU_DRIVER hint (SDL-wide)  >  auto.
    const char* hintDriver = SDL_GetHint(SDL_HINT_GPU_DRIVER);
    const char* envDriver  = SDL_getenv("JA2_GPU_DRIVER");
    if (hintDriver && *hintDriver) DBGC(0,"[GPU] SDL_GPU_DRIVER hint = '%s'", hintDriver);
    if (envDriver  && *envDriver)  DBGC(0,"[GPU] JA2_GPU_DRIVER env  = '%s'", envDriver);

    SDL_PropertiesID props = SDL_CreateProperties();
    if (props == 0) {
        DBGC(0,"[GPU] SDL_CreateProperties failed: %s", SDL_GetError());
        return false;
    }
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_VERBOSE_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_DXIL_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, true);
    if (envDriver && *envDriver) {
        SDL_SetStringProperty(props, SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, envDriver);
    }

    g_dev = SDL_CreateGPUDeviceWithProperties(props);
    SDL_DestroyProperties(props);
    if (!g_dev) {
        DBGC(0,"[GPU] SDL_CreateGPUDeviceWithProperties failed (%s), skip GPU renderer", SDL_GetError());
        return false;
    }

    // Determine the shader format that matches the driver SDL actually selected.
    const char* driver = SDL_GetGPUDeviceDriver(g_dev);
    if (driver && SDL_strcasecmp(driver, "vulkan") == 0) {
        g_shaderFormat = SDL_GPU_SHADERFORMAT_SPIRV;
    } else {
        g_shaderFormat = SDL_GPU_SHADERFORMAT_DXIL;
    }

    const char* devName = SDL_GetStringProperty(SDL_GetGPUDeviceProperties(g_dev),
                                                SDL_PROP_GPU_DEVICE_NAME_STRING, "?");
    DBGC(0,"[GPU] Device: driver='%s' name='%s' shaderFormat=%d (%s)",
         driver ? driver : "?", devName ? devName : "?",
         (int)g_shaderFormat,
         (g_shaderFormat == SDL_GPU_SHADERFORMAT_SPIRV) ? "SPIR-V" : "DXIL");

    if (g_shaderFormat == SDL_GPU_SHADERFORMAT_SPIRV) {
        DBGC(0,"[GPU] FATAL: Vulkan selected but this build has NO SPIR-V bytecode "
                 "(gpu_shaders.h holds DXIL only; Windows SDK dxc cannot emit SPIR-V). "
                 "Pipeline creation would fail. Unset JA2_GPU_DRIVER / SDL_GPU_DRIVER to use D3D12.");
        SDL_DestroyGPUDevice(g_dev); g_dev = nullptr;
        g_shaderFormat = SDL_GPU_SHADERFORMAT_INVALID;
        return false;
    }

    if (!SDL_ClaimWindowForGPUDevice(g_dev, pWindow)) {
        DBGC(0,"[GPU] ClaimWindow failed: %s", SDL_GetError());
        SDL_DestroyGPUDevice(g_dev); g_dev = nullptr;
        return false;
    }
    g_wnd = pWindow;
    DBGC(0,"[GPU] Swapchain fmt=%d", (int)SDL_GetGPUSwapchainTextureFormat(g_dev, g_wnd));

    // Pin the swapchain to SDR + VSYNC explicitly. SDL_GPU claims this is the default,
    // but stating it here keeps tearing-free pacing stable across SDL builds.
    if (!SDL_SetGPUSwapchainParameters(g_dev, g_wnd,
                                       SDL_GPU_SWAPCHAINCOMPOSITION_SDR,
                                       SDL_GPU_PRESENTMODE_VSYNC)) {
        DBGC(0,"[GPU] SetSwapchainParameters failed: %s", SDL_GetError());
    }

    SDL_GPUSamplerCreateInfo sci = {};
    sci.min_filter     = SDL_GPU_FILTER_NEAREST;
    sci.mag_filter     = SDL_GPU_FILTER_NEAREST;
    sci.mipmap_mode    = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    sci.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sci.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sci.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    g_sampler = SDL_CreateGPUSampler(g_dev, &sci);
    if (!g_sampler) { DBGC(0,"[GPU] CreateSampler: %s", SDL_GetError()); GPURendererShutdown(); return false; }

    // Linear sampler for the backdrop: it is stretched to the whole swapchain, so
    // nearest would alias badly on ultrawide monitors.
    sci.min_filter  = SDL_GPU_FILTER_LINEAR;
    sci.mag_filter  = SDL_GPU_FILTER_LINEAR;
    g_samplerLinear = SDL_CreateGPUSampler(g_dev, &sci);
    if (!g_samplerLinear) { DBGC(0,"[GPU] CreateLinearSampler: %s", SDL_GetError()); GPURendererShutdown(); return false; }

    if (!BuildPipeline()) { GPURendererShutdown(); return false; }

    // Hand the live device to the sprite atlas and flush every VObject that was
    // registered before the GPU existed. Until this runs, SpriteAtlasManager::RegisterVObject
    // only appends to m_PendingUploads and no atlas page is ever allocated.
    if (!SpriteAtlasManager::Instance().Init(g_dev))
    {
        DBGC(0, "[GPU] SpriteAtlas init FAILED — sprite GPU path unavailable");
    }

    g_active = true;
    DBGC(0,"[GPU] GPURenderer ready (backdrop-capable present path)");
    return true;
}

void GPURendererShutdown()
{
    g_active = false;
    if (g_dev) {
        SDL_WaitForGPUIdle(g_dev);
        // Atlas pages are GPU textures owned by the device: they MUST be released
        // while g_dev is still alive, otherwise SDL asserts on a dead device handle.
        SpriteAtlasManager::Instance().Shutdown();
        if (g_xfer)        { SDL_ReleaseGPUTransferBuffer(g_dev, g_xfer);        g_xfer        = nullptr; }
        if (g_tex)         { SDL_ReleaseGPUTexture(g_dev, g_tex);                g_tex         = nullptr; }
        if (g_backdropTex) { SDL_ReleaseGPUTexture(g_dev, g_backdropTex);        g_backdropTex = nullptr; }
        if (g_sampler)     { SDL_ReleaseGPUSampler(g_dev, g_sampler);            g_sampler     = nullptr; }
        if (g_samplerLinear){SDL_ReleaseGPUSampler(g_dev, g_samplerLinear);      g_samplerLinear = nullptr; }
        if (g_pipe)        { SDL_ReleaseGPUGraphicsPipeline(g_dev, g_pipe);      g_pipe        = nullptr; }
        SDL_DestroyGPUDevice(g_dev); g_dev = nullptr;
    }
    g_wnd  = nullptr;
    g_texW = g_texH = 0;
    g_backdropW = g_backdropH = 0;
}

bool GPURendererIsActive()
{
    return g_active;
}

void GPURendererInvalidateFrame()
{
    if (!g_dev) return;
    // Drain in-flight work before touching the resources it may still reference.
    SDL_WaitForGPUIdle(g_dev);
    if (g_xfer) { SDL_ReleaseGPUTransferBuffer(g_dev, g_xfer); g_xfer = nullptr; }
    if (g_tex)  { SDL_ReleaseGPUTexture(g_dev, g_tex);         g_tex  = nullptr; }
    g_texW = g_texH = 0;
}

bool GPURendererShouldPresent()
{
    if (!g_active || !g_wnd) return false;
    return (SDL_GetWindowFlags(g_wnd) & SDL_WINDOW_MINIMIZED) == 0;
}

void GPURendererSetBackdrop(const void* pPixels, int iW, int iH, int iSrcPitch)
{
    if (!g_dev) return;

    if (pPixels == nullptr || iW <= 0 || iH <= 0) {
        // Clear the backdrop: release the texture, Present will just skip it.
        if (g_backdropTex) { SDL_WaitForGPUIdle(g_dev); SDL_ReleaseGPUTexture(g_dev, g_backdropTex); g_backdropTex = nullptr; }
        g_backdropW = g_backdropH = 0;
        return;
    }

    // (Re)create when the source size changes.
    if (!g_backdropTex || g_backdropW != iW || g_backdropH != iH) {
        if (g_backdropTex) { SDL_WaitForGPUIdle(g_dev); SDL_ReleaseGPUTexture(g_dev, g_backdropTex); g_backdropTex = nullptr; }

        SDL_GPUTextureCreateInfo tci = {};
        tci.type                 = SDL_GPU_TEXTURETYPE_2D;
        // Source is SDL_PIXELFORMAT_ARGB8888 (little-endian) = BGRA byte order = DXGI B8G8R8A8.
        tci.format               = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
        tci.usage                = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        tci.width                = (Uint32)iW;
        tci.height               = (Uint32)iH;
        tci.layer_count_or_depth = 1;
        tci.num_levels           = 1;
        g_backdropTex = SDL_CreateGPUTexture(g_dev, &tci);
        if (!g_backdropTex) { DBGC(0,"[GPU] backdrop CreateTexture failed: %s", SDL_GetError()); return; }
        g_backdropW = iW; g_backdropH = iH;
    }

    // One-shot upload through a temporary transfer buffer.
    SDL_GPUTransferBufferCreateInfo xci = {};
    xci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    xci.size  = (Uint32)((size_t)iW * iH * 4);
    SDL_GPUTransferBuffer* xfer = SDL_CreateGPUTransferBuffer(g_dev, &xci);
    if (!xfer) { DBGC(0,"[GPU] backdrop xfer failed: %s", SDL_GetError()); return; }

    void* mapped = SDL_MapGPUTransferBuffer(g_dev, xfer, /*cycle=*/false);
    if (!mapped) {
        DBGC(0,"[GPU] backdrop map failed: %s", SDL_GetError());
        SDL_ReleaseGPUTransferBuffer(g_dev, xfer);
        return;
    }
    {
        const size_t rowBytes = (size_t)iW * 4;
        const uint8_t* s = static_cast<const uint8_t*>(pPixels);
        uint8_t*       d = static_cast<uint8_t*>(mapped);
        for (int y = 0; y < iH; ++y)
            memcpy(d + (size_t)y * rowBytes, s + (size_t)y * iSrcPitch, rowBytes);
    }
    SDL_UnmapGPUTransferBuffer(g_dev, xfer);

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(g_dev);
    if (!cmd) { SDL_ReleaseGPUTransferBuffer(g_dev, xfer); return; }

    SDL_GPUTextureTransferInfo srcInfo = {};
    srcInfo.transfer_buffer = xfer;
    srcInfo.pixels_per_row  = (Uint32)iW;
    srcInfo.rows_per_layer  = (Uint32)iH;

    SDL_GPUTextureRegion dstRegion = {};
    dstRegion.texture = g_backdropTex;
    dstRegion.w = (Uint32)iW;
    dstRegion.h = (Uint32)iH;
    dstRegion.d = 1;

    SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
    SDL_UploadToGPUTexture(cp, &srcInfo, &dstRegion, /*cycle=*/true);
    SDL_EndGPUCopyPass(cp);

    SDL_SubmitGPUCommandBuffer(cmd);
    // Upload is async; wait before freeing the staging buffer so it is not reused mid-flight.
    SDL_WaitForGPUIdle(g_dev);
    SDL_ReleaseGPUTransferBuffer(g_dev, xfer);

    DBGC(0,"[GPU] backdrop set %dx%d (B8G8R8A8, linear)", iW, iH);
}

void GPURendererPresent(const void* pPixels, int iW, int iH, int iSrcPitch,
                        int iViewX, int iViewY, int iViewW, int iViewH)
{
    if (!g_active || !pPixels) return;

    // ── Lazy alloc / resolution change ──────────────────────────────────────
    if (!g_tex || g_texW != iW || g_texH != iH) {
        if (g_dev) {
            SDL_WaitForGPUIdle(g_dev);
            if (g_xfer) { SDL_ReleaseGPUTransferBuffer(g_dev, g_xfer); g_xfer = nullptr; }
            if (g_tex)  { SDL_ReleaseGPUTexture(g_dev, g_tex);         g_tex  = nullptr; }
        }
        if (!AllocFrameResources(iW, iH)) return;
    }

    // ── 1. Copy the raw B5G6R5 frame into the transfer buffer ───────────────
    void* mapped = SDL_MapGPUTransferBuffer(g_dev, g_xfer, /*cycle=*/true);
    if (!mapped) { DBGC(0,"[GPU] Map XferBuf: %s", SDL_GetError()); return; }
    PackB5G6R5(pPixels, iSrcPitch, mapped, iW, iH);
    SDL_UnmapGPUTransferBuffer(g_dev, g_xfer);

    // ── 2. Acquire command buffer ─────────────────────────────────────────────
    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(g_dev);
    if (!cmd) { DBGC(0,"[GPU] AcquireCmdBuf: %s", SDL_GetError()); return; }

    // ── 3. Copy pass: upload to GPU texture ─────────────────────────────────
    {
        SDL_GPUTextureTransferInfo srcInfo = {};
        srcInfo.transfer_buffer = g_xfer;
        srcInfo.pixels_per_row  = (Uint32)iW;
        srcInfo.rows_per_layer  = (Uint32)iH;

        SDL_GPUTextureRegion dstRegion = {};
        dstRegion.texture = g_tex;
        dstRegion.w = (Uint32)iW;
        dstRegion.h = (Uint32)iH;
        dstRegion.d = 1;

        SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
        SDL_UploadToGPUTexture(cp, &srcInfo, &dstRegion, /*cycle=*/true);
        SDL_EndGPUCopyPass(cp);
    }

    // ── 4. Acquire swapchain texture ─────────────────────────────────────────
    SDL_GPUTexture* swapTex = nullptr;
    Uint32 swapW = 0, swapH = 0;
    if (!SDL_AcquireGPUSwapchainTexture(cmd, g_wnd, &swapTex, &swapW, &swapH)) {
        DBGC(0,"[GPU] AcquireSwapchain: %s", SDL_GetError());
        SDL_CancelGPUCommandBuffer(cmd);
        return;
    }
    if (!swapTex) {
        // Swapchain unavailable (minimised / occluded) — submit empty cmd
        SDL_SubmitGPUCommandBuffer(cmd);
        return;
    }

    // ── 5. Build NDC letterbox rect ──────────────────────────────────────────
    // NDC: X in [-1,1] left→right, Y in [+1,-1] top→bottom
    float fw = (float)swapW, fh = (float)swapH;
    float ndc[4] = {
         2.0f * (float)iViewX           / fw - 1.0f,  // left
         1.0f - 2.0f * (float)iViewY           / fh,  // top   (Y flipped)
         2.0f * (float)(iViewX + iViewW) / fw - 1.0f, // right
         1.0f - 2.0f * (float)(iViewY + iViewH) / fh  // bottom
    };

    // ── 6. Render pass: backdrop (optional) then the letterboxed game quad ──
    SDL_GPUColorTargetInfo ct = {};
    ct.texture    = swapTex;
    ct.load_op    = SDL_GPU_LOADOP_CLEAR;
    ct.store_op   = SDL_GPU_STOREOP_STORE;
    ct.clear_color = { 0.0f, 0.0f, 0.0f, 1.0f };

    SDL_GPURenderPass* rp = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
    SDL_BindGPUGraphicsPipeline(rp, g_pipe);

    // (a) Backdrop: fullscreen quad, linear sampler, covers the whole swapchain.
    if (g_backdropTex) {
        float full[4] = { -1.0f, 1.0f, 1.0f, -1.0f };  // left, top, right, bottom (NDC, Y-up)
        SDL_GPUTextureSamplerBinding bsb = { g_backdropTex, g_samplerLinear };
        SDL_BindGPUFragmentSamplers(rp, 0, &bsb, 1);
        SDL_PushGPUVertexUniformData(cmd, 0, full, sizeof(full));
        SDL_DrawGPUPrimitives(rp, 4, 1, 0, 0);
    }

    // (b) Game canvas: letterboxed quad, nearest sampler (crisp pixels).
    SDL_GPUTextureSamplerBinding tsb = { g_tex, g_sampler };
    SDL_BindGPUFragmentSamplers(rp, 0, &tsb, 1);
    SDL_PushGPUVertexUniformData(cmd, 0, ndc, sizeof(ndc));
    SDL_DrawGPUPrimitives(rp, 4, 1, 0, 0);

    SDL_EndGPURenderPass(rp);

    SDL_SubmitGPUCommandBuffer(cmd);
}
