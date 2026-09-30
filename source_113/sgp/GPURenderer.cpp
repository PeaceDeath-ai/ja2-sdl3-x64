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
#include "WorldRenderBridge.h"
#include "gpu_shaders.h"   // kQuadVS_DXIL[], kQuadPS_DXIL[]  (FROZEN, proven)
#include "gpu_shaders_world.h"  // kWorldVS_DXIL[], kWorldPS_DXIL[]

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <unordered_map>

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
// World sprite pass (Phase 3 Wave 1)
// ──────────────────────────────────────────────────────────────────────────────
static const UINT32 kWorldMaxInstances  = 16384;
// Shading is a TABLE lookup, not a multiplier, so one registered palette contributes
// kWorldShadeLevels rows - one per real JA2 shade level (vobject.h:27 declares 48
// slots, but vobject.cpp:846-886 only ever populates 0..15, and worlddef.h:70 caps
// terrain at MAX_SHADE_LEVEL 15). Row count is therefore palettes * 16.
//
// The grid is B5G6R5, not RGBA8, and that is not cosmetic. The game frame is a
// 16bpp 5-6-5 surface (video.cpp:2643 masks 0xF800/0x07E0/0x001F), so the hardware
// re-expands 5/6/5 bits by bit replication: R5=31 becomes 248, not 255. Storing
// full 8-bit colour would preserve precision the framebuffer physically does not
// have and bias every shaded pixel darker than the CPU blit it sits next to.
// Measured: RGBA8 deviates on 186/225 samples (up to 7/255), B5G6R5 on 0/225.
static const UINT32 kWorldShadeLevels   = 16;
static const UINT32 kWorldPaletteCapMin = 16u * 8u;    //   8 palettes =  128 rows
static const UINT32 kWorldPaletteCapMax = 16u * 128u;  // 128 palettes = 2048 rows = 1MB
static const UINT16 kWorldPaletteFail   = 0xFFFF;

// Mirrors world_vs.hlsl / world_ps.hlsl. Layout and stride are asserted at build
// time below; do not reorder without recompiling the shaders.
#pragma pack(push, 4)
struct WorldInstance
{
    float  fPosX, fPosY;   // +0   destination top-left, game-space pixels
    float  fSizeX, fSizeY; // +8   size, game-space pixels
    float  fUV0, fUV1;     // +16  atlas u0,v0
    float  fUV2, fUV3;     // +24  atlas u1,v1
    float  fDepth;         // +32  NDC depth 0..1
    UINT32 uiShade;        // +36
    UINT32 uiPalette;      // +40
    UINT32 uiPad;          // +44  → stride 48
};
// Must match world_vs.hlsl `cbuffer PushConstants`:
//   float4 ndc_rect (0) ; float2 canvas_size (16) ; uint shade_rows (24) → 32 bytes
struct WorldVSConstants
{
    float  fNdcX0, fNdcY0, fNdcX1, fNdcY1;
    float  fCanvasW, fCanvasH;
    UINT32 uiShadeRows;
    UINT32 uiPad;
};
// Must match world_ps.hlsl `cbuffer PSConstants`:
//   uint shade_rows (0) ; uint shade_levels (4) → 16-byte cbuffer
struct WorldPSConstants
{
    UINT32 uiShadeRows;
    UINT32 uiShadeLevels;
    UINT32 uiPad[2];
};
#pragma pack(pop)
static_assert(sizeof(WorldInstance) == 48, "WorldInstance stride must match the vertex layout");
static_assert(sizeof(WorldVSConstants) == 32, "WorldVSConstants must match world_vs.hlsl");
static_assert(sizeof(WorldPSConstants) == 16, "WorldPSConstants must match world_ps.hlsl");

static SDL_GPUGraphicsPipeline*  g_worldPipe       = nullptr;
static SDL_GPUBuffer*            g_worldInstBuf    = nullptr;
static SDL_GPUTransferBuffer*    g_worldInstXfer   = nullptr;
static Uint32                    g_worldInstXferSz = 0;
static SDL_GPUTexture*           g_worldPaletteTex = nullptr;
static SDL_GPUTransferBuffer*    g_worldPaletteXfer= nullptr;
static bool                      g_worldEnabled    = false;  // OFF until a caller exists
static bool                      g_worldSolo       = false;  // inspect GPU world with no CPU frame under it
static bool                      g_worldDepthEnabled=false;  // optional hardware depth buffer
static SDL_GPUTexture*           g_worldDepthTex   = nullptr;
static Uint32                    g_worldDepthW     = 0;      // swapchain size the depth
static Uint32                    g_worldDepthH     = 0;      // attachment was made for
static bool                      g_worldReady      = false;
static bool                      g_worldLogged     = false;  // one-shot "no page" warning
static UINT32                    g_worldPaletteRows= 0;
static UINT32                    g_worldPaletteCap = kWorldPaletteCapMin;

struct WorldDrawBatch
{
    SDL_GPUTexture* pPageTexture;
    bool            bDirect;
    Uint32          firstInstance;
    Uint32          instanceCount;
};

static std::vector<WorldInstance>  g_worldInstances;
static std::vector<WorldDrawBatch> g_worldBatches;
static SDL_GPUGraphicsPipeline*    g_worldPipeDirect    = nullptr;
static bool                        g_worldDirectEnabled = false;  // JA2_GPU_WORLD_DIRECT, default off
static bool                        g_worldOwnsBlits      = false;

// ── GPU Procedural Effects (Smoke, Fireball, Shockwave) ─────────────────────
static std::vector<GPUEffectInstance> g_gpuEffects;
static SDL_GPUGraphicsPipeline*       g_effectPipe     = nullptr;
static SDL_GPUBuffer*                 g_effectInstBuf  = nullptr;
static SDL_GPUTransferBuffer*         g_effectInstXfer = nullptr;
static const Uint32                   kMaxEffects      = 512;

void GPURendererPushEffect(const GPUEffectInstance& effect)
{
    if (g_gpuEffects.size() < kMaxEffects)
    {
        g_gpuEffects.push_back(effect);
    }
}

void WorldRenderBridgePushEffect(const WorldEffect& effect)
{
    GPURendererPushEffect(*(const GPUEffectInstance*)&effect);
}

// Tracks assigned palette grid rows per VObject handle. Cleaned by
// GPURendererWorldReleasePalette when a VObject is destroyed.
static std::unordered_map<HVOBJECT, UINT16> s_PaletteSlotByHandle;

// Tracks assigned palette grid rows per active 256-color shade table (mercs).
static std::unordered_map<const UINT16*, UINT16> s_ShadeTableSlots;

// ── Dynamic Point Lights (Phase 8) ──────────────────────────────────────────
// Matches world_ps.hlsl / world_direct_ps.hlsl `cbuffer LightConstants`:
struct LightConstants
{
    float fAmbient[4];       // RGB ambient tint, A = enable flag
    uint32_t uiNumLights;    // active count up to 16
    float fPadding[3];       // 16-byte alignment
    GPULight lights[16];     // point light array (32 bytes each)
};
static_assert(sizeof(LightConstants) == 544, "LightConstants must match HLSL layout");
static LightConstants g_lightConstants = { { 1.0f, 1.0f, 1.0f, 0.0f }, 0, { 0.0f, 0.0f, 0.0f }, {} };
static bool g_worldAcesEnabled = true; // ACES filmic tonemapping active by default
static float g_fScreenShakeIntensity = 0.0f; // Screen shake intensity in pixels

void GPURendererTriggerScreenShake(float fIntensity)
{
    g_fScreenShakeIntensity = std::max(g_fScreenShakeIntensity, fIntensity);
}

void WorldRenderBridgeTriggerScreenShake(float fIntensity)
{
    GPURendererTriggerScreenShake(fIntensity);
}

void GPURendererSetLights(const GPULight* pLights, uint32_t count, float ambientR, float ambientG, float ambientB, bool fEnable)
{
    g_lightConstants.fAmbient[0] = ambientR;
    g_lightConstants.fAmbient[1] = ambientG;
    g_lightConstants.fAmbient[2] = ambientB;
    // Mode encoding in alpha: 0.0 = lights off, 1.0 = lights only, 2.0 = lights + ACES film tonemapping
    float modeA = 0.0f;
    if (fEnable && g_worldAcesEnabled)      modeA = 2.0f;
    else if (fEnable)                      modeA = 1.0f;
    else if (g_worldAcesEnabled)            modeA = 2.0f;
    g_lightConstants.fAmbient[3] = modeA;
    g_lightConstants.uiNumLights = std::min(count, 16u);
    if (pLights && count > 0)
    {
        memcpy(g_lightConstants.lights, pLights, g_lightConstants.uiNumLights * sizeof(GPULight));
    }
}

// CPU-side mirror of the palette grid. Registering a palette is a pure CPU write
// here; the GPU copy happens once per frame. This is what keeps a sector load from
// stalling on hundreds of GPU idle waits.
static std::vector<UINT8>         g_paletteCPU;
static bool                       g_paletteDirty = false;

// Upload the palette grid once per frame, in its own command buffer, with no wait:
// the staging buffer goes on the deferred retire list and is reclaimed next frame.
static void FlushPaletteGridIfDirty()
{
    if (!g_paletteDirty || !g_worldPaletteXfer || !g_worldPaletteTex)
        return;
    g_paletteDirty = false;

    void* m = SDL_MapGPUTransferBuffer(g_dev, g_worldPaletteXfer, /*cycle=*/true);
    if (!m) { DBGC(0, "[GPU/World] palette flush map: %s", SDL_GetError()); return; }
    const size_t uiBytes = (size_t)(256u * g_worldPaletteCap * 2u);   // B5G6R5 grid
    memcpy(m, g_paletteCPU.data(), uiBytes);
    SDL_UnmapGPUTransferBuffer(g_dev, g_worldPaletteXfer);

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(g_dev);
    if (!cmd) { DBGC(0, "[GPU/World] palette flush cmd: %s", SDL_GetError()); return; }
    SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureTransferInfo src = {};
    src.transfer_buffer = g_worldPaletteXfer;
    src.pixels_per_row  = 256;
    src.rows_per_layer  = g_worldPaletteCap;
    SDL_GPUTextureRegion dst = {};
    dst.texture = g_worldPaletteTex;
    dst.w = 256;
    dst.h = g_worldPaletteCap;
    dst.d = 1;
    SDL_UploadToGPUTexture(cp, &src, &dst, false);
    SDL_EndGPUCopyPass(cp);
    if (!SDL_SubmitGPUCommandBuffer(cmd)) { DBGC(0, "[GPU/World] palette flush submit: %s", SDL_GetError()); return; }
    // No retire here on purpose: g_worldPaletteXfer outlives the upload and is
    // released only by ShutdownWorld. The map above cycles, so SDL rotates to a
    // free region and the GPU still reads valid data without any wait.
}

// Defined further down, next to the rest of the world pass.
static bool BuildWorldPipeline();
static bool InitWorld();
static void ShutdownWorld();
static bool GrowPaletteGrid(UINT32 uiNewCap);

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

    // NOTE: the world DEPTH texture is deliberately NOT created here. The colour
    // target of the render pass is the swapchain image (SDL_AcquireGPUSwapchainTexture),
    // not the canvas, and the swapchain size is not known until a command buffer
    // exists. SDL's D3D12 backend derives the framebuffer size as the MINIMUM across
    // every colour and depth target attached to the pass and sets the viewport and
    // scissor from it, so a depth attachment sized to the canvas (640x480) against a
    // 3440x1440 colour target scissors the ENTIRE frame - backdrop, canvas and world
    // alike - down to the top-left corner. See EnsureWorldDepthTexture below, which
    // runs after the swapchain image is acquired.

    g_texW = iW;  g_texH = iH;
    return true;
}

// Creates the world depth attachment at the SWAPCHAIN resolution, which is what the
// render pass actually renders into. Separate from AllocFrameResources because the
// canvas size and the swapchain size are different things, and only the former is
// known at frame-resource time.
static bool EnsureWorldDepthTexture(Uint32 uiSwapW, Uint32 uiSwapH)
{
    if (!g_worldDepthEnabled) return true;   // depth off: never allocate anything
    if (uiSwapW == 0 || uiSwapH == 0)      return true;   // nothing to draw into yet

    if (g_worldDepthTex && g_worldDepthW == uiSwapW && g_worldDepthH == uiSwapH)
        return true;                        // already the right size

    // Recreating for a new size: the old image may still be referenced by in-flight
    // work. D3D12 defers the actual destroy behind a fence, but wait anyway - this
    // only happens on an actual resize, and being idle here costs nothing.
    SDL_WaitForGPUIdle(g_dev);

    if (g_worldDepthTex) { SDL_ReleaseGPUTexture(g_dev, g_worldDepthTex); g_worldDepthTex = nullptr; }

    SDL_GPUTextureCreateInfo dtci = {};
    dtci.type                 = SDL_GPU_TEXTURETYPE_2D;
    dtci.format               = SDL_GPU_TEXTUREFORMAT_D24_UNORM;
    dtci.usage                = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    dtci.width                = uiSwapW;
    dtci.height               = uiSwapH;
    dtci.layer_count_or_depth = 1;
    dtci.num_levels           = 1;

    g_worldDepthTex = SDL_CreateGPUTexture(g_dev, &dtci);
    if (!g_worldDepthTex) {
        DBGC(0, "[GPU/World] depth texture %ux%u failed: %s", uiSwapW, uiSwapH, SDL_GetError());
        return false;
    }

    g_worldDepthW = uiSwapW;
    g_worldDepthH = uiSwapH;
    DBGC(0, "[GPU/World] depth attachment %ux%u (swapchain size, D24_UNORM)", uiSwapW, uiSwapH);
    return true;
}

static void ReleaseWorldDepthTexture()
{
    if (g_worldDepthTex) { SDL_ReleaseGPUTexture(g_dev, g_worldDepthTex); g_worldDepthTex = nullptr; }
    g_worldDepthW = 0;
    g_worldDepthH = 0;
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

    // Configure present mode: prefer MAILBOX for high-refresh tearing-free low-latency pacing,
    // fallback to VSYNC.
    SDL_GPUPresentMode targetPresentMode = SDL_GPU_PRESENTMODE_VSYNC;
    const char* pEnvPresent = getenv("JA2_GPU_PRESENT_MODE");
    if (pEnvPresent && _stricmp(pEnvPresent, "IMMEDIATE") == 0)
    {
        targetPresentMode = SDL_GPU_PRESENTMODE_IMMEDIATE;
    }
    else if (pEnvPresent && _stricmp(pEnvPresent, "VSYNC") == 0)
    {
        targetPresentMode = SDL_GPU_PRESENTMODE_VSYNC;
    }
    else if (SDL_WindowSupportsGPUPresentMode(g_dev, g_wnd, SDL_GPU_PRESENTMODE_MAILBOX))
    {
        targetPresentMode = SDL_GPU_PRESENTMODE_MAILBOX;
    }

    if (!SDL_SetGPUSwapchainParameters(g_dev, g_wnd,
                                       SDL_GPU_SWAPCHAINCOMPOSITION_SDR,
                                       targetPresentMode)) {
        DBGC(0,"[GPU] SetSwapchainParameters failed: %s", SDL_GetError());
    } else {
        DBGC(0,"[GPU] Swapchain present mode: %s",
             targetPresentMode == SDL_GPU_PRESENTMODE_MAILBOX ? "MAILBOX (ultra-smooth low-latency)" :
             (targetPresentMode == SDL_GPU_PRESENTMODE_IMMEDIATE ? "IMMEDIATE (uncapped)" : "VSYNC (60Hz lock)"));
    }

    // Limit frames in flight to 2 to minimize input latency
    SDL_SetGPUAllowedFramesInFlight(g_dev, 2);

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

    // The world env switches are read HERE, before InitWorld(), and not inside the
    // else-branch below as it used to be. BuildWorldPipeline() and
    // AllocFrameResources() both branch on g_worldDepthEnabled, and InitWorld()
    // runs the first of those; reading the flag afterwards left the pipeline with
    // NO depth state while the render pass still attached a depth target, so
    // JA2_GPU_WORLD_DEPTH=1 produced a wired-up DSV with depth testing permanently
    // disabled. The feature was dead on arrival.
    {
        const char* pEnv      = getenv("JA2_GPU_WORLD");
        const char* pEnvSolo  = getenv("JA2_GPU_WORLD_SOLO");
        const char* pEnvDepth = getenv("JA2_GPU_WORLD_DEPTH");
        const char* pEnvDirect = getenv("JA2_GPU_WORLD_DIRECT");
        const char* pEnvOwns   = getenv("JA2_GPU_WORLD_OWNS_BLITS");
        const char* pEnvAces   = getenv("JA2_GPU_ACES");

        const bool bWorldOptOut = (pEnv && (pEnv[0] == '0' || _stricmp(pEnv, "off") == 0));
        g_worldSolo        = (pEnvSolo  && pEnvSolo[0]  && _stricmp(pEnvSolo,  "0") != 0);
        g_worldEnabled     = (!bWorldOptOut || g_worldSolo);
        g_worldAcesEnabled = (!pEnvAces || (pEnvAces[0] && _stricmp(pEnvAces, "0") != 0));

        // When GPU world is enabled, turn on hardware depth, direct pool (16bpp),
        // and authoritative blit ownership by default unless explicitly disabled with "=0".
        if (g_worldEnabled)
        {
            g_worldDepthEnabled  = (!pEnvDepth  || (pEnvDepth[0]  && _stricmp(pEnvDepth,  "0") != 0));
            g_worldDirectEnabled = (!pEnvDirect || (pEnvDirect[0] && _stricmp(pEnvDirect, "0") != 0));
            g_worldOwnsBlits     = (!pEnvOwns   || (pEnvOwns[0]   && _stricmp(pEnvOwns,   "0") != 0));
        }
        else
        {
            g_worldDepthEnabled  = (pEnvDepth  && pEnvDepth[0]  && _stricmp(pEnvDepth,  "0") != 0);
            g_worldDirectEnabled = (pEnvDirect && pEnvDirect[0] && _stricmp(pEnvDirect, "0") != 0);
            g_worldOwnsBlits     = (pEnvOwns   && pEnvOwns[0]   && _stricmp(pEnvOwns,   "0") != 0);
        }
    }

    // World sprite pass. Failure here must NEVER abort init: Phase 1 is proven and
    // must keep working even if the experimental world path is unavailable.
    if (!InitWorld()) {
        DBGC(0, "[GPU/World] init failed, world pass disabled (Phase 1 unaffected)");
        ShutdownWorld();
    } else {
        // World pass stays OFF in normal play. renderworld.cpp emits land tiles as GPU
        // instances ON TOP of the already-correct CPU frame, so enabling it during
        // ordinary play double-draws the sector and the composite reads as speckle.
        // That reason is now only about ORDER, not shading: 6332ce6e2 replaced the
        // fabricated brightness ramp with verbatim pShades[], so the two exposures now
        // agree on colour exactly.
        //
        // Two diagnostic switches, both opt-in, both harmless:
        //   JA2_GPU_WORLD=1     - probe ON, composited over the CPU frame (A/B shading)
        //   JA2_GPU_WORLD_SOLO=1 - GPU world ONLY, CPU canvas suppressed
        //   JA2_GPU_WORLD_DEPTH=1 - hardware depth test in the world pass
        // Solo is the one that actually debugs the pass: with the CPU frame hidden,
        // wrong UVs, bad ETRLE offsets and misplaced tiles are visible instead of
        // being masked by a correct picture underneath.
        DBGC(0, "[GPU/World] probe=%s solo=%s depth=%s direct=%s ownsBlits=%s (CPU canvas %s)",
             g_worldEnabled ? "ON " : "off", g_worldSolo ? "ON " : "off",
             g_worldDepthEnabled ? "ON " : "off",
             g_worldDirectEnabled ? "ON " : "off",
             g_worldOwnsBlits ? "ON " : "off",
             g_worldSolo ? "SUPPRESSED" : "drawn normally");
    }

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
        ShutdownWorld();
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

// ──────────────────────────────────────────────────────────────────────────────
// World sprite pass
// ──────────────────────────────────────────────────────────────────────────────
static const SDL_GPUVertexBufferDescription kWorldVBDesc = {
    0,                                              // slot
    (Uint32)sizeof(WorldInstance),                  // pitch
    SDL_GPU_VERTEXINPUTRATE_INSTANCE,               // instanced
    0,                                              // instance_step_rate: RESERVED, must be 0 in SDL 3.4
};

static const SDL_GPUVertexAttribute kWorldAttrs[] = {
    { 0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,  0  },  // inPos
    { 1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,  8  },  // inSize
    { 2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 16  },  // inUV
    { 3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT,  32  },  // inDepth
    { 4, 0, SDL_GPU_VERTEXELEMENTFORMAT_UINT,   36  },  // inShade
    { 5, 0, SDL_GPU_VERTEXELEMENTFORMAT_UINT,   40  },  // inPalette
};

static bool BuildWorldPipeline()
{
    SDL_GPUShader* vs = MakeShader(g_dev, kWorldVS_DXIL, sizeof(kWorldVS_DXIL),
                                   SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
    SDL_GPUShader* ps = MakeShader(g_dev, kWorldPS_DXIL, sizeof(kWorldPS_DXIL),
                                   SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 2); // 2 texture+sampler pairs + 2 UBOs (PSConstants, LightConstants)
    if (!vs || !ps) {
        DBGC(0, "[GPU/World] shader creation failed: %s", SDL_GetError());
        if (vs) SDL_ReleaseGPUShader(g_dev, vs);
        if (ps) SDL_ReleaseGPUShader(g_dev, ps);
        return false;
    }

    SDL_GPUColorTargetDescription cd = {};
    cd.format = SDL_GetGPUSwapchainTextureFormat(g_dev, g_wnd);
    // Alpha-blend the world sprites over the CPU canvas. Palette slot 0 is pre-filled
    // with alpha 255, so an unregistered palette shows as solid white rather than
    // silently punching a hole in the frame.
    cd.blend_state.enable_blend             = true;
    cd.blend_state.src_color_blendfactor    = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
    cd.blend_state.dst_color_blendfactor    = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    cd.blend_state.color_blend_op           = SDL_GPU_BLENDOP_ADD;
    cd.blend_state.src_alpha_blendfactor    = SDL_GPU_BLENDFACTOR_ONE;
    cd.blend_state.dst_alpha_blendfactor    = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    cd.blend_state.alpha_blend_op           = SDL_GPU_BLENDOP_ADD;

    SDL_GPUVertexInputState vis = {};
    vis.vertex_buffer_descriptions = &kWorldVBDesc;
    vis.num_vertex_buffers        = 1;
    vis.vertex_attributes         = kWorldAttrs;
    vis.num_vertex_attributes     = (Uint32)(sizeof(kWorldAttrs) / sizeof(kWorldAttrs[0]));

    SDL_GPUGraphicsPipelineCreateInfo pci = {};
    pci.vertex_shader      = vs;
    pci.fragment_shader    = ps;
    pci.primitive_type     = SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP;
    pci.vertex_input_state = vis;   // value, not a pointer, in SDL 3.4
    pci.target_info.color_target_descriptions = &cd;
    pci.target_info.num_color_targets         = 1;

    if (g_worldDepthEnabled)
    {
        // The CPU reference (vobject_blitters.cpp vobBlitPixel) tests
        // `zCur <= usZValue` against a zeroed buffer, so a LARGER sZLevel wins and
        // means "closer to the camera". NDC has 0.0 as the NEAR plane, so the range
        // is inverted: depth = 1 - sZLevel/TOPMOST_Z_LEVEL, and the test is LESS
        // (smaller depth wins). Clearing to 1.0 is the inverse of the CPU's memset(0).
        // Getting this non-inverted makes every occlusion resolve backwards, which
        // looks like a plausible bug rather than an obvious one.
        SDL_GPUDepthStencilState ds = {};
        ds.enable_depth_test  = true;
        ds.enable_depth_write = true;
        ds.compare_op         = SDL_GPU_COMPAREOP_LESS;
        ds.enable_stencil_test= false;

        pci.depth_stencil_state = ds;
        pci.target_info.has_depth_stencil_target = true;
        pci.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D24_UNORM;
        DBGC(0, "[GPU/World] pipeline built WITH depth (COMPAREOP_LESS, clear 1.0)");
    }

    g_worldPipe = SDL_CreateGPUGraphicsPipeline(g_dev, &pci);
    SDL_ReleaseGPUShader(g_dev, vs);
    SDL_ReleaseGPUShader(g_dev, ps);
    if (!g_worldPipe) {
        DBGC(0, "[GPU/World] CreatePipeline failed: %s", SDL_GetError());
        return false;
    }

    // ── Direct (16bpp) pipeline ────────────────────────────────────────────
    // Same vertex stage and the same instance layout, but a pixel stage that
    // samples the R8G8B8A8 direct page and outputs it unchanged. It needs only
    // ONE texture+sampler pair, not two: the indexed pass also reads the shade
    // grid, these sprites already carry their shade in their pixels.
    //
    // Failure here must NOT take down the indexed path - a sector that draws
    // trees and walls is still worth looking at if the house sprites are missing.
    if (g_worldDirectEnabled)
    {
        SDL_GPUShader* dvs = MakeShader(g_dev, kWorldVS_DXIL, sizeof(kWorldVS_DXIL),
                                        SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
        SDL_GPUShader* dps = MakeShader(g_dev, kWorldDirectPS_DXIL, sizeof(kWorldDirectPS_DXIL),
                                        SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1); // 1 pair, 1 UBO (LightConstants)
        if (dvs && dps)
        {
            // Copy the indexed description for the state that must match - depth
            // test, blend, vertex layout, primitive type - but NOT its shaders:
            // `vs` and `ps` were released just above, and copying pci wholesale
            // would hand SDL_CreateGPUGraphicsPipeline a dangling vertex_shader.
            // It crashed the process during development of this very feature.
            SDL_GPUGraphicsPipelineCreateInfo dpci = pci;
            dpci.vertex_shader   = dvs;
            dpci.fragment_shader = dps;

            g_worldPipeDirect = SDL_CreateGPUGraphicsPipeline(g_dev, &dpci);
            if (!g_worldPipeDirect) {
                DBGC(0, "[GPU/World] direct CreatePipeline failed (indexed path unaffected): %s", SDL_GetError());
            }
        }
        else {
            DBGC(0, "[GPU/World] direct shader creation failed (indexed path unaffected): %s", SDL_GetError());
        }

        if (dvs) SDL_ReleaseGPUShader(g_dev, dvs);
        if (dps) SDL_ReleaseGPUShader(g_dev, dps);
    }

    // ── Procedural Effects (Smoke, Fireball, Shockwave) Pipeline ───────────
    {
        SDL_GPUShader* evs = MakeShader(g_dev, kEffectVS_DXIL, sizeof(kEffectVS_DXIL),
                                        SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
        SDL_GPUShader* eps = MakeShader(g_dev, kEffectPS_DXIL, sizeof(kEffectPS_DXIL),
                                        SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 0);
        if (evs && eps)
        {
            static const SDL_GPUVertexAttribute kEffectAttrs[] = {
                { 0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,  0  },  // inPos
                { 1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,  8  },  // inSize
                { 2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 16  },  // inColor
                { 3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 32  },  // inParams
            };
            SDL_GPUVertexBufferDescription evbd = {};
            evbd.slot = 0;
            evbd.pitch = (Uint32)sizeof(GPUEffectInstance);
            evbd.input_rate = SDL_GPU_VERTEXINPUTRATE_INSTANCE;
            evbd.instance_step_rate = 0;

            SDL_GPUVertexInputState evis = {};
            evis.vertex_buffer_descriptions = &evbd;
            evis.num_vertex_buffers         = 1;
            evis.vertex_attributes          = kEffectAttrs;
            evis.num_vertex_attributes      = 4;

            SDL_GPUGraphicsPipelineCreateInfo epci = pci;
            epci.vertex_shader   = evs;
            epci.fragment_shader = eps;
            epci.vertex_input_state = evis;

            g_effectPipe = SDL_CreateGPUGraphicsPipeline(g_dev, &epci);
            SDL_ReleaseGPUShader(g_dev, evs);
            SDL_ReleaseGPUShader(g_dev, eps);
            if (!g_effectPipe) {
                DBGC(0, "[GPU/World] effect CreatePipeline failed: %s", SDL_GetError());
            }
        }
    }

    return true;
}

static void ShutdownWorld()
{
    if (g_dev)
    {
        if (g_worldInstXfer)   { SDL_ReleaseGPUTransferBuffer(g_dev, g_worldInstXfer);   g_worldInstXfer   = nullptr; g_worldInstXferSz = 0; }
        if (g_worldInstBuf)    { SDL_ReleaseGPUBuffer(g_dev, g_worldInstBuf);           g_worldInstBuf    = nullptr; }
        if (g_worldPaletteXfer){ SDL_ReleaseGPUTransferBuffer(g_dev, g_worldPaletteXfer);g_worldPaletteXfer= nullptr; }
        if (g_worldPaletteTex) { SDL_ReleaseGPUTexture(g_dev, g_worldPaletteTex);       g_worldPaletteTex = nullptr; }
        if (g_worldDepthTex)   { SDL_ReleaseGPUTexture(g_dev, g_worldDepthTex);         g_worldDepthTex   = nullptr; g_worldDepthW = 0; g_worldDepthH = 0; }
        if (g_worldPipeDirect) { SDL_ReleaseGPUGraphicsPipeline(g_dev, g_worldPipeDirect); g_worldPipeDirect = nullptr; }
        if (g_worldPipe)       { SDL_ReleaseGPUGraphicsPipeline(g_dev, g_worldPipe);    g_worldPipe       = nullptr; }
        if (g_effectPipe)      { SDL_ReleaseGPUGraphicsPipeline(g_dev, g_effectPipe);     g_effectPipe      = nullptr; }
        if (g_effectInstBuf)   { SDL_ReleaseGPUBuffer(g_dev, g_effectInstBuf);           g_effectInstBuf   = nullptr; }
        if (g_effectInstXfer)  { SDL_ReleaseGPUTransferBuffer(g_dev, g_effectInstXfer);  g_effectInstXfer  = nullptr; }
    }
    g_worldReady       = false;
    g_worldPaletteRows = 0;
    g_worldBatches.clear();
    g_worldInstances.clear();
    g_gpuEffects.clear();
    s_PaletteSlotByHandle.clear();
    s_ShadeTableSlots.clear();
}

static bool InitWorld()
{
    ShutdownWorld();
    if (!BuildWorldPipeline()) return false;

    SDL_GPUBufferCreateInfo bci = {};
    bci.usage = SDL_GPU_BUFFERUSAGE_VERTEX;   // SDL 3.4 has no COPY_DST: VERTEX buffers are uploadable
    bci.size  = (Uint32)(kWorldMaxInstances * sizeof(WorldInstance));
    g_worldInstBuf = SDL_CreateGPUBuffer(g_dev, &bci);
    if (!g_worldInstBuf) {
        DBGC(0, "[GPU/World] instance buffer failed: %s", SDL_GetError());
        return false;
    }

    SDL_GPUTransferBufferCreateInfo tci = {};
    tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    tci.size  = (Uint32)(256u * g_worldPaletteCap * 2u);   // B5G6R5 grid
    g_worldPaletteXfer = SDL_CreateGPUTransferBuffer(g_dev, &tci);
    if (!g_worldPaletteXfer) {
        DBGC(0, "[GPU/World] palette transfer buffer failed: %s", SDL_GetError());
        return false;
    }

    // Persistent cycling staging buffer for instances. A cycling transfer buffer is
    // what lets us skip the per-frame wait the atlas uploads pay: SDL rotates to a
    // free region automatically.
    g_worldInstXferSz = (Uint32)(kWorldMaxInstances * sizeof(WorldInstance));
    SDL_GPUTransferBufferCreateInfo ici = {};
    ici.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    ici.size  = g_worldInstXferSz;
    g_worldInstXfer = SDL_CreateGPUTransferBuffer(g_dev, &ici);
    if (!g_worldInstXfer) {
        DBGC(0, "[GPU/World] instance staging buffer failed: %s", SDL_GetError());
        return false;
    }

    // Effect instances buffers (procedural smoke, fireball, shockwave)
    SDL_GPUBufferCreateInfo ebci = {};
    ebci.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
    ebci.size  = (Uint32)(kMaxEffects * sizeof(GPUEffectInstance));
    g_effectInstBuf = SDL_CreateGPUBuffer(g_dev, &ebci);

    SDL_GPUTransferBufferCreateInfo eici = {};
    eici.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    eici.size  = (Uint32)(kMaxEffects * sizeof(GPUEffectInstance));
    g_effectInstXfer = SDL_CreateGPUTransferBuffer(g_dev, &eici);

    SDL_GPUTextureCreateInfo tci2 = {};
    tci2.type                 = SDL_GPU_TEXTURETYPE_2D;
    tci2.format               = SDL_GPU_TEXTUREFORMAT_B5G6R5_UNORM;
    tci2.usage                = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    tci2.width                = 256;
    tci2.height               = g_worldPaletteCap;
    tci2.layer_count_or_depth = 1;
    tci2.num_levels           = 1;
    g_worldPaletteTex = SDL_CreateGPUTexture(g_dev, &tci2);
    if (!g_worldPaletteTex) {
        DBGC(0, "[GPU/World] palette texture failed: %s", SDL_GetError());
        return false;
    }

    // Slot 0 must not be uninitialised memory: an uninitialised palette row would
    // sample garbage. Fill the whole grid with opaque white once.
    {
        void* m = SDL_MapGPUTransferBuffer(g_dev, g_worldPaletteXfer, /*cycle=*/true);
        if (!m) { DBGC(0, "[GPU/World] palette map failed: %s", SDL_GetError()); return false; }
        memset(m, 0xFF, (size_t)tci.size);
        SDL_UnmapGPUTransferBuffer(g_dev, g_worldPaletteXfer);

        SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(g_dev);
        if (!cmd) { DBGC(0, "[GPU/World] palette cmd buffer: %s", SDL_GetError()); return false; }
        SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureTransferInfo src = {};
        src.transfer_buffer = g_worldPaletteXfer;
        src.pixels_per_row  = 256;
        src.rows_per_layer  = g_worldPaletteCap;
        SDL_GPUTextureRegion dst = {};
        dst.texture = g_worldPaletteTex;
        dst.w = 256;
        dst.h = g_worldPaletteCap;
        dst.d = 1;
        SDL_UploadToGPUTexture(cp, &src, &dst, false);
        SDL_EndGPUCopyPass(cp);
        if (!SDL_SubmitGPUCommandBuffer(cmd)) { DBGC(0, "[GPU/World] palette submit: %s", SDL_GetError()); return false; }
        // NOT retired: g_worldPaletteXfer is a long-lived staging buffer owned by the
        // world pass, not a per-upload temporary. Retiring it made the very next
        // AtlasDeferredFlush release it, leaving a dangling handle that
        // FlushPaletteGridIfDirty then mapped - a use-after-free. It is released
        // exactly once, in ShutdownWorld.
    }

    g_worldInstances.reserve(kWorldMaxInstances);
    // CPU mirror of the shade grid, pre-filled with opaque white (0xFFFF in B5G6R5)
    // so an unregistered slot renders white instead of sampling uninitialised VRAM.
    // 2 bytes per texel, matching the B5G6R5 grid - not 4, or this buffer would be
    // twice the grid and the row stride would disagree with every upload.
    g_paletteCPU.assign((size_t)(256u * g_worldPaletteCap * 2u), 0xFF);
    g_paletteDirty = false;
    g_worldReady = true;
    DBGC(0, "[GPU/World] ready: %u instance capacity, %u shade rows (%u palettes x %u shades, B5G6R5), ENABLED=%s",
         kWorldMaxInstances, g_worldPaletteCap,
         g_worldPaletteCap / kWorldShadeLevels, kWorldShadeLevels,
         g_worldEnabled ? "yes" : "no");
    return true;
}

void GPURendererWorldBegin()
{
    g_worldInstances.clear();
    g_worldBatches.clear();
    g_worldLogged  = false;
}

void WorldRenderBridgeBeginFrame()
{
    GPURendererWorldBegin();
}

bool GPURendererWorldPush(const AtlasSpriteDesc& desc, INT16 dstX, INT16 dstY,
                          float fDepthNDC, UINT8 ubShade, UINT16 usPaletteSlot)
{
    if (!g_worldReady || !g_worldEnabled) return false;
    if (desc.pTexture == nullptr || desc.usWidth == 0 || desc.usHeight == 0) return false;

    // The 16bpp direct pool has its own pixel stage (world_direct_ps.hlsl), which
    // samples the R8G8B8A8 page and returns it unchanged - those sprites already
    // carry their shade in their pixels, see that file for why applying a
    // brightness factor here would double-darken them.
    const bool fThisIsDirect = (desc.eFormat != AtlasFormat::INDEXED);
    if (fThisIsDirect)
    {
        if (!g_worldDirectEnabled || !g_worldPipeDirect)
        {
            if (!g_worldLogged) {
                DBGC(0, "[GPU/World] DIRECT (16bpp) sprites ignored (JA2_GPU_WORLD_DIRECT off)");
                g_worldLogged = true;
            }
            return false;
        }
    }

    if (g_worldInstances.size() >= kWorldMaxInstances) return false;

    SDL_GPUTexture* pThisPage = desc.pTexture;
    const Uint32 instIdx = (Uint32)g_worldInstances.size();

    // Group contiguous sprites sharing the same atlas page and format into a draw
    // batch. Sprites are pushed in painter's-algorithm order, so batching preserves
    // draw order while lifting the Wave 1 single-page-per-pass limit.
    if (g_worldBatches.empty() ||
        g_worldBatches.back().pPageTexture != pThisPage ||
        g_worldBatches.back().bDirect != fThisIsDirect)
    {
        WorldDrawBatch newBatch;
        newBatch.pPageTexture  = pThisPage;
        newBatch.bDirect       = fThisIsDirect;
        newBatch.firstInstance = instIdx;
        newBatch.instanceCount = 1;
        g_worldBatches.push_back(newBatch);
    }
    else
    {
        g_worldBatches.back().instanceCount++;
    }

    WorldInstance inst = {};
    // The ETRLE offset MUST be folded in here, and the caller cannot do it: the CPU
    // blitters do `iTempX = iX + pTrav->sOffsetX` internally (vobject_blitters.cpp:569,
    // :743, :1003 and a dozen more), and renderworld.cpp hands the bridge the bare
    // tile position. Skipping it drew every sprite with a non-zero ETRLE offset a few
    // pixels off from the CPU blit sitting right underneath, which is precisely the
    // interleave that reads as speckle rather than as a clean double exposure.
    // The descriptor already carries both offsets (SpriteAtlas.cpp:437-438 and the
    // 16bpp variants), so the correct place to apply them is here.
    inst.fPosX  = (float)(dstX + desc.sOffsetX);
    inst.fPosY  = (float)(dstY + desc.sOffsetY);
    inst.fSizeX = (float)desc.usWidth;
    inst.fSizeY = (float)desc.usHeight;
    inst.fUV0   = desc.u0;
    inst.fUV1   = desc.v0;
    inst.fUV2   = desc.u1;
    inst.fUV3   = desc.v1;
    inst.fDepth = fDepthNDC;
    inst.uiShade   = (UINT32)ubShade;
    inst.uiPalette = (UINT32)(usPaletteSlot == kWorldPaletteFail ? 0u : usPaletteSlot);
    g_worldInstances.push_back(inst);
    return true;
}

static bool UploadPaletteGrid();   // defined below, used by InitWorld and GrowPaletteGrid

// Replace the palette grid with a taller one and re-upload every registered row.
static bool GrowPaletteGrid(UINT32 uiNewCap)
{
    if (uiNewCap > kWorldPaletteCapMax)
        return false;

    SDL_GPUTransferBufferCreateInfo tci = {};
    tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    tci.size  = (Uint32)(256u * uiNewCap * 2u);
    SDL_GPUTransferBuffer* pNewXfer = SDL_CreateGPUTransferBuffer(g_dev, &tci);
    if (!pNewXfer) { DBGC(0, "[GPU/World] grow palette xfer: %s", SDL_GetError()); return false; }

    SDL_GPUTextureCreateInfo tci2 = {};
    tci2.type                 = SDL_GPU_TEXTURETYPE_2D;
    tci2.format               = SDL_GPU_TEXTUREFORMAT_B5G6R5_UNORM;
    tci2.usage                = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    tci2.width                = 256;
    tci2.height               = uiNewCap;
    tci2.layer_count_or_depth = 1;
    tci2.num_levels           = 1;
    SDL_GPUTexture* pNewTex = SDL_CreateGPUTexture(g_dev, &tci2);
    if (!pNewTex) {
        SDL_ReleaseGPUTransferBuffer(g_dev, pNewXfer);
        DBGC(0, "[GPU/World] grow palette texture: %s", SDL_GetError());
        return false;
    }

    // Carry the already-registered rows over, white-filling the new tail.
    // NOTE: the staging buffer is mapped with cycle=false on purpose. The palette
    // grid is the ONE upload that must read back what it previously wrote, and a
    // cycling map would hand back a rotated region, so the memcpy would copy
    // garbage. Growth is rare (a few doublings per session), so the single wait
    // below is affordable - unlike the per-VObject waits this design removed.
    SDL_WaitForGPUIdle(g_dev);
    void* mOld = SDL_MapGPUTransferBuffer(g_dev, g_worldPaletteXfer, false);
    void* mNew = SDL_MapGPUTransferBuffer(g_dev, pNewXfer, false);
    if (mOld && mNew) {
        memcpy(mNew, mOld, (size_t)(256u * g_worldPaletteRows * 2u));
        memset((UINT8*)mNew + (size_t)(256u * g_worldPaletteRows * 2u), 0xFF,
               (size_t)(256u * (uiNewCap - g_worldPaletteRows) * 2u));
    }
    if (mOld) SDL_UnmapGPUTransferBuffer(g_dev, g_worldPaletteXfer);
    if (mNew) SDL_UnmapGPUTransferBuffer(g_dev, pNewXfer);
    if (!mOld || !mNew) {
        SDL_ReleaseGPUTransferBuffer(g_dev, pNewXfer);
        SDL_ReleaseGPUTexture(g_dev, pNewTex);
        return false;
    }

    // Release the resources we are about to stop using. Without this the old grid
    // leaked a texture plus an 8MB-class transfer buffer on every growth.
    const UINT32 uiOldCap = g_worldPaletteCap;
    SDL_GPUTransferBuffer* pOldXfer = g_worldPaletteXfer;
    SDL_GPUTexture* pOldTex = g_worldPaletteTex;

    g_worldPaletteXfer = pNewXfer;
    g_worldPaletteTex  = pNewTex;
    g_worldPaletteCap  = uiNewCap;
    g_paletteCPU.resize((size_t)(256u * uiNewCap * 2u), 0xFF);

    if (!UploadPaletteGrid()) {
        g_worldPaletteCap = uiOldCap;   // grid is still consistent, just not bigger
        return false;
    }

    AtlasDeferredRetire(g_dev, pOldXfer);
    SDL_ReleaseGPUTexture(g_dev, pOldTex);

    DBGC(0, "[GPU/World] palette grid grown %u -> %u rows", uiOldCap, uiNewCap);
    return true;
}

// One copy pass uploading the entire grid from the staging buffer.
static bool UploadPaletteGrid()
{
    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(g_dev);
    if (!cmd) { DBGC(0, "[GPU/World] palette cmd buffer: %s", SDL_GetError()); return false; }
    SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureTransferInfo src = {};
    src.transfer_buffer = g_worldPaletteXfer;
    src.pixels_per_row  = 256;
    src.rows_per_layer  = g_worldPaletteCap;
    SDL_GPUTextureRegion dst = {};
    dst.texture = g_worldPaletteTex;
    dst.w = 256;
    dst.h = g_worldPaletteCap;
    dst.d = 1;
    SDL_UploadToGPUTexture(cp, &src, &dst, false);
    SDL_EndGPUCopyPass(cp);
    if (!SDL_SubmitGPUCommandBuffer(cmd)) { DBGC(0, "[GPU/World] palette submit: %s", SDL_GetError()); return false; }
    SDL_WaitForGPUIdle(g_dev);
    return true;
}

// Copy one VObject's real JA2 shade tables into the GPU grid and return its slot.
//
// WHY READ pShades[] INSTEAD OF RECOMPUTING THE SHADING:
//   vobject.cpp:846-886 already built the exact 16-bit tables the CPU blitter reads
//   (pShadeCurrent is just pShades[ubShadeLevel]). Re-deriving them here would mean
//   re-implementing Create16BPPPaletteShaded, and that function is subtle: integer
//   divisor 256 (NOT 255), luminance weights 299/587/114 on the mono rows, a min(,255)
//   clamp BEFORE the channel shift, and BLACK_SUBSTITUTE=0x0001 (himage.cpp:26) when
//   a non-black colour packs down to zero. Getting any of those wrong yields a
//   systematic brightness bias that reads as "the picture is slightly off" and is
//   miserable to chase on screen. Copying the tables the CPU actually blits with is
//   exact by construction and cannot drift from the game when the game changes.
//
//   Entries 16..47 of pShades[] are never populated (vobject.cpp stops at 15) and
//   worlddef.h:70 caps terrain at MAX_SHADE_LEVEL 15, so 16 rows is the whole story.
UINT16 GPURendererWorldRegisterPalette(HVOBJECT hVObject)
{
    if (!g_worldReady || !hVObject) return kWorldPaletteFail;
    // One palette = kWorldShadeLevels rows, so capacity is checked in whole blocks.
    if (g_worldPaletteRows + kWorldShadeLevels > g_worldPaletteCap)
    {
        if (g_worldPaletteCap >= kWorldPaletteCapMax ||
            !GrowPaletteGrid(g_worldPaletteCap * 2u))
        {
            DBGC(0, "[GPU/World] shade grid exhausted (%u rows = %u palettes), palette dropped",
                 g_worldPaletteCap, g_worldPaletteCap / kWorldShadeLevels);
            return kWorldPaletteFail;
        }
    }

    const UINT32 uiBaseRow = g_worldPaletteRows;

    // CPU-side only. Registering a palette happens once per VObject and a sector
    // load does hundreds of them at once, so this path must contain ZERO GPU calls:
    // no map, no submit, no wait. The row is written into a plain CPU mirror and
    // flushed to the GPU once per frame by FlushPaletteGridIfDirty().
    // A VObject with no shade tables is not an error: 16bpp/direct-pool objects never
    // build them, and the world pass rejects those separately by atlas format. Fall
    // back to the un-shaded palette across all 16 rows so the sprite still draws in
    // its true colour instead of vanishing.
    UINT16* dst = (UINT16*)g_paletteCPU.data() + (size_t)uiBaseRow * 256u;
    for (UINT32 s = 0; s < kWorldShadeLevels; ++s)
    {
        const UINT16* pRow = hVObject->pShades[s];
        if (pRow)
        {
            memcpy(dst + (size_t)s * 256u, pRow, 256u * sizeof(UINT16));
        }
        else if (hVObject->p16BPPPalette)
        {
            memcpy(dst + (size_t)s * 256u, hVObject->p16BPPPalette, 256u * sizeof(UINT16));
        }
        else
        {
            for (int i = 0; i < 256; ++i)
                dst[(size_t)s * 256u + i] = 0xFFFF;   // opaque white, never sampled
        }
    }
    g_paletteDirty = true;

    g_worldPaletteRows += kWorldShadeLevels;
    return (UINT16)(uiBaseRow / kWorldShadeLevels);   // slot, not row
}

// "Is the world pass going to draw this frame?" - NOT "is g_worldEnabled set?".
//
// Those two are not the same question. g_worldEnabled is forced FALSE in solo mode
// (it means "draw the world OVER the CPU canvas"), yet solo still draws the pass -
// the render path at the bottom of this file tests (g_worldEnabled || g_worldSolo).
// Reporting only g_worldEnabled here made the push side and the draw side disagree,
// and because the bridge bails on this predicate before doing any work, solo mode
// silently pushed nothing at all: zero instances, the CPU canvas stayed visible, and
// the mode looked like it was working while rendering nothing. A diagnostic that
// cannot fail is worse than no diagnostic, so keep this in lockstep with the draw
// condition or both must change together.
bool GPURendererWorldIsEnabled()      { return g_worldEnabled || g_worldSolo; }

// DIAGNOSTIC MODE, not a shipping path.
//
// The world pass currently double-draws: the CPU has already painted the sector into
// the framebuffer and the pass paints the same sprites over the top. That makes the
// pass almost impossible to debug, because a wrong UV, a bad ETRLE offset or a
// misplaced tile is hidden by a correct picture sitting underneath it - the eye reads
// the composite as "fine" and the bug survives to the next wave.
//
// Solo mode drops the CPU canvas quad and leaves only the GPU world, so whatever the
// pass produces is what you see: missing tiles, wrong shade, flipped V, all obvious at
// a glance instead of inferred. It is also the honest way to answer "is the GPU world
// any good yet", because the CPU frame is not quietly supplying the answer.
//
// OFF by default. With it off, behaviour is exactly the proven Phase 1 path.
void GPURendererWorldSetSoloMode(bool fSolo)
{
    g_worldSolo = fSolo;
    DBGC(0, "[GPU/World] solo mode=%s (CPU canvas %s)", g_worldSolo ? "ON" : "off",
         g_worldSolo ? "SUPPRESSED - GPU world only" : "drawn normally");
}
bool GPURendererWorldIsSoloMode()    { return g_worldSolo; }

void GPURendererWorldSetEnabled(bool fEnabled)
{
    g_worldEnabled = fEnabled && g_worldReady;
    DBGC(0, "[GPU/World] enabled=%s (ready=%s)", g_worldEnabled ? "yes" : "no", g_worldReady ? "yes" : "no");
}

void GPURendererWorldLogStats()
{
    // Rows are not palettes any more: one palette is kWorldShadeLevels rows, so
    // report both or an exhausted grid reads as a healthy one.
    DBGC(0, "[GPU/World] instances=%u/%u, palettes=%u/%u (%u/%u rows), ready=%s, enabled=%s",
         (UINT32)g_worldInstances.size(), kWorldMaxInstances,
         g_worldPaletteRows / kWorldShadeLevels, g_worldPaletteCap / kWorldShadeLevels,
         g_worldPaletteRows, g_worldPaletteCap,
         g_worldReady ? "yes" : "no", g_worldEnabled ? "yes" : "no");
}

void GPURendererWorldReleasePalette(HVOBJECT hVObject)
{
    if (hVObject)
    {
        s_PaletteSlotByHandle.erase(hVObject);
    }
}

UINT16 GPURendererWorldRegisterShadeTable(const UINT16* pShadeTable)
{
    if (!g_worldReady || !pShadeTable) return kWorldPaletteFail;

    auto it = s_ShadeTableSlots.find(pShadeTable);
    if (it != s_ShadeTableSlots.end())
    {
        return it->second;
    }

    if (g_worldPaletteRows + kWorldShadeLevels > g_worldPaletteCap)
    {
        if (g_worldPaletteCap >= kWorldPaletteCapMax ||
            !GrowPaletteGrid(g_worldPaletteCap * 2u))
        {
            DBGC(0, "[GPU/World] shade grid exhausted (%u rows = %u palettes), merc palette dropped",
                 g_worldPaletteCap, g_worldPaletteCap / kWorldShadeLevels);
            return kWorldPaletteFail;
        }
    }

    const UINT32 uiBaseRow = g_worldPaletteRows;
    g_worldPaletteRows += kWorldShadeLevels;

    UINT16* dst = (UINT16*)g_paletteCPU.data() + (size_t)uiBaseRow * 256u;
    for (UINT32 s = 0; s < kWorldShadeLevels; ++s)
    {
        memcpy(dst + (size_t)s * 256u, pShadeTable, 256u * sizeof(UINT16));
    }
    g_paletteDirty = true;

    const UINT16 usSlot = (UINT16)(uiBaseRow / kWorldShadeLevels);
    s_ShadeTableSlots[pShadeTable] = usSlot;
    return usSlot;
}

// ──────────────────────────────────────────────────────────────────────────────
// WorldRenderBridge implementation (sgp side).
//
// TileEngine cannot include SDL headers, so it calls exactly one function and all
// the SDL_GPU / atlas / palette work happens here.
// ──────────────────────────────────────────────────────────────────────────────
bool WorldRenderBridgePush(HVOBJECT hVObject, UINT16 usImageIndex,
	INT16 sXPos, INT16 sYPos, INT16 sZLevel, UINT8 ubShade)
{
	if (!GPURendererWorldIsEnabled() || !hVObject)
		return false;

	UINT16 usSlot;
	auto it = s_PaletteSlotByHandle.find(hVObject);
	if (it != s_PaletteSlotByHandle.end())
	{
		usSlot = it->second;
	}
	else
	{
		usSlot = GPURendererWorldRegisterPalette(hVObject);
		s_PaletteSlotByHandle[hVObject] = usSlot;
	}
	if (usSlot == kWorldPaletteFail)
		return false;   // palette grid exhausted: the CPU has to draw this one

	const AtlasSpriteDesc* pDesc = nullptr;
	if (!SpriteAtlasManager::Instance().GetSpriteDescByHandle(hVObject, usImageIndex, &pDesc))
		return false;   // not in the atlas (16bpp pool, or not uploaded yet): the CPU has to draw it

	// In the CPU software renderer, a LARGER sZLevel wins (drawn on top, closer to
	// camera) and the Z buffer is cleared to 0 - see vobBlitPixel() in
	// vobject_blitters.cpp, where the test is `zCur <= usZValue`. NDC is the other
	// way round (0.0 = nearest), so the range is INVERTED: topmost -> 0.0, zero -> 1.0.
	//
	// The clamp is not cosmetic. GetMapXYWorldY() is
	// `distToCenterX + distToCenterY + gCY - gTLY`, which is NEGATIVE for the
	// upper-left half of the screen, and only ShadowZLevel() clamps its result to 0
	// - ObjectZLevel, RoofZLevel and OnRoofZLevel do not. An unclamped negative
	// sZLevel would yield a depth above 1.0, which leaves the [0,1] range the
	// rasteriser expects and is undefined behaviour. It is not reachable yet because
	// the collection gate only admits the Z-blitter-free static-land layer, but the
	// gate is explicitly marked as waiting for a real depth buffer, so clamp now.
	const float fZClamped = (sZLevel < 0) ? 0.0f : ((float)sZLevel > 32767.0f ? 32767.0f : (float)sZLevel);
	float fDepthNDC = 1.0f - (fZClamped / 32767.0f);   // TOPMOST_Z_LEVEL, renderworld.h:47

	return GPURendererWorldPush(*pDesc, sXPos, sYPos, fDepthNDC,
	                            (UINT8)((ubShade > 16) ? 16 : ubShade), usSlot);
}

bool WorldRenderBridgePushMerc(HVOBJECT hVObject, UINT16 usImageIndex,
                               INT16 sXPos, INT16 sYPos, INT16 sZLevel,
                               const UINT16* pShadeTable)
{
	if (!GPURendererWorldIsEnabled() || !hVObject || !pShadeTable)
		return false;

	UINT16 usSlot = GPURendererWorldRegisterShadeTable(pShadeTable);
	if (usSlot == kWorldPaletteFail)
		return false;

	const AtlasSpriteDesc* pDesc = nullptr;
	if (!SpriteAtlasManager::Instance().GetSpriteDescByHandle(hVObject, usImageIndex, &pDesc))
		return false;

	const float fZClamped = (sZLevel < 0) ? 0.0f : ((float)sZLevel > 32767.0f ? 32767.0f : (float)sZLevel);
	float fDepthNDC = 1.0f - (fZClamped / 32767.0f);

	// ubShade = 0 because pShadeTable already incorporates the active shade level
	return GPURendererWorldPush(*pDesc, sXPos, sYPos, fDepthNDC, 0, usSlot);
}

void GPURendererPresent(const void* pPixels, int iW, int iH, int iSrcPitch,
                        int iViewX, int iViewY, int iViewW, int iViewH)
{
    if (!g_active || !pPixels) return;

    // Consume the frame's instance list. Snapshot it into a local and clear the
    // globals immediately, so every early return below (minimised, swapchain
    // unavailable, upload failure) still leaves the queue empty for the next frame
    // instead of growing it forever.
    std::vector<WorldInstance>     constWorld   = std::move(g_worldInstances);
    std::vector<WorldDrawBatch>    constBatches = std::move(g_worldBatches);
    std::vector<GPUEffectInstance> constEffects = std::move(g_gpuEffects);
    g_worldInstances.clear();
    g_worldBatches.clear();
    g_gpuEffects.clear();
    // std::move leaves the source with no capacity, so without this the instance
    // vector would reallocate a dozen times EVERY frame as pushes arrive.
    g_worldInstances.reserve(kWorldMaxInstances);
    g_worldBatches.reserve(64);
    g_gpuEffects.reserve(64);

    // One GPU wait per frame for every staging buffer the atlas and the palette
    // grid parked since the last frame, instead of one wait per VObject.
    AtlasDeferredFlush(g_dev);
    FlushPaletteGridIfDirty();
    static UINT32 uiWorldFrameNo = 0;
    ++uiWorldFrameNo;
    if (!constWorld.empty() && (uiWorldFrameNo % 30u) == 1u)
    {
        DBGC(0, "[GPU/World] frame %u: %u instances in %u batches, %u palette rows, %u xfers pending retire",
             uiWorldFrameNo, (UINT32)constWorld.size(), (UINT32)constBatches.size(), g_worldPaletteRows, AtlasDeferredPending());
    }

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
        SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);

        SDL_GPUTextureTransferInfo srcInfo = {};
        srcInfo.transfer_buffer = g_xfer;
        srcInfo.pixels_per_row  = (Uint32)iW;
        srcInfo.rows_per_layer  = (Uint32)iH;

        SDL_GPUTextureRegion dstRegion = {};
        dstRegion.texture = g_tex;
        dstRegion.w = (Uint32)iW;
        dstRegion.h = (Uint32)iH;
        dstRegion.d = 1;

        SDL_UploadToGPUTexture(cp, &srcInfo, &dstRegion, /*cycle=*/true);

        // World instances ride along in the SAME copy pass. They must be uploaded
        // before the render pass opens: acquiring a command buffer while a render
        // pass is open is illegal in SDL_GPU, so nothing below may do that.
        if ((g_worldEnabled || g_worldSolo) && g_worldReady && !constWorld.empty() && !constBatches.empty())
        {
            const Uint32 uiBytes = (Uint32)(constWorld.size() * sizeof(WorldInstance));
            if (uiBytes <= g_worldInstXferSz)
            {
                void* mw = SDL_MapGPUTransferBuffer(g_dev, g_worldInstXfer, /*cycle=*/true);
                if (mw) {
                    memcpy(mw, constWorld.data(), (size_t)uiBytes);
                    SDL_UnmapGPUTransferBuffer(g_dev, g_worldInstXfer);

                    SDL_GPUTransferBufferLocation loc = {};
                    loc.transfer_buffer = g_worldInstXfer;
                    loc.offset = 0;
                    SDL_GPUBufferRegion region = {};
                    region.buffer = g_worldInstBuf;
                    region.offset = 0;
                    region.size   = uiBytes;
                    SDL_UploadToGPUBuffer(cp, &loc, &region, /*cycle=*/false);
                } else {
                    DBGC(0, "[GPU/World] map instance xfer: %s", SDL_GetError());
                }
            } else {
                DBGC(0, "[GPU/World] %u instances exceeds staging capacity %u", uiBytes, g_worldInstXferSz);
            }
        }

        if (g_effectInstXfer && g_effectInstBuf && !constEffects.empty())
        {
            const Uint32 effBytes = (Uint32)(constEffects.size() * sizeof(GPUEffectInstance));
            void* me = SDL_MapGPUTransferBuffer(g_dev, g_effectInstXfer, /*cycle=*/true);
            if (me) {
                memcpy(me, constEffects.data(), effBytes);
                SDL_UnmapGPUTransferBuffer(g_dev, g_effectInstXfer);

                SDL_GPUTransferBufferLocation loc = {};
                loc.transfer_buffer = g_effectInstXfer;
                loc.offset = 0;
                SDL_GPUBufferRegion reg = {};
                reg.buffer = g_effectInstBuf;
                reg.offset = 0;
                reg.size   = effBytes;
                SDL_UploadToGPUBuffer(cp, &loc, &reg, /*cycle=*/false);
            }
        }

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

    // The depth attachment must match the SWAPCHAIN, not the canvas. This runs here,
    // after the swapchain image is acquired and before the render pass opens, because
    // the swapchain size is the only thing that tells us the right dimensions and SDL
    // forbids acquiring a command buffer while a render pass is open.
    // EnsureWorldDepthTexture() is a no-op when depth is disabled.
    if (!EnsureWorldDepthTexture(swapW, swapH)) {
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

    SDL_GPUDepthStencilTargetInfo dti = {};
    SDL_GPUDepthStencilTargetInfo* pDti = nullptr;
    if (g_worldDepthEnabled && g_worldDepthTex)
    {
        dti.texture = g_worldDepthTex;
        dti.clear_depth = 1.0f;
        dti.load_op = SDL_GPU_LOADOP_CLEAR;
        dti.store_op = SDL_GPU_STOREOP_DONT_CARE;
        dti.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
        dti.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
        dti.cycle = false;
        pDti = &dti;
    }

    SDL_GPURenderPass* rp = SDL_BeginGPURenderPass(cmd, &ct, 1, pDti);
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
    //     Suppressed in world-solo mode so the GPU world can be inspected on its own.
    //
    //     BUT only while the pass actually has something to draw. Menus, the load
    //     screen and the map screen are painted by CPU blitters, and RenderTiles
    //     never runs there, so the instance list is empty and there is no GPU world
    //     to look at. Suppressing the canvas there would blank the whole UI and
    //     leave no way to ever reach a sector again. So: solo means "GPU world
    //     alone", and with an empty instance list that is just the CPU frame.
    if (!g_worldSolo || constWorld.empty())
    {
        SDL_GPUTextureSamplerBinding tsb = { g_tex, g_sampler };
        SDL_BindGPUFragmentSamplers(rp, 0, &tsb, 1);
        SDL_PushGPUVertexUniformData(cmd, 0, ndc, sizeof(ndc));
        SDL_DrawGPUPrimitives(rp, 4, 1, 0, 0);
    }

    // Compute vertex projection constants and screen shake once for world/effect passes
    float shakeNdcX = 0.0f;
    float shakeNdcY = 0.0f;
    if (g_fScreenShakeIntensity > 0.05f)
    {
        float pxX = ((float)(rand() % 200) - 100.0f) * 0.01f * g_fScreenShakeIntensity;
        float pxY = ((float)(rand() % 200) - 100.0f) * 0.01f * g_fScreenShakeIntensity;
        shakeNdcX = (2.0f * pxX) / fw;
        shakeNdcY = (2.0f * pxY) / fh;
        g_fScreenShakeIntensity *= 0.86f; // exponential decay
    }

    WorldVSConstants vsc = {};
    vsc.fNdcX0 = ndc[0] + shakeNdcX;
    vsc.fNdcY0 = ndc[1] + shakeNdcY;
    vsc.fNdcX1 = ndc[2] + shakeNdcX;
    vsc.fNdcY1 = ndc[3] + shakeNdcY;
    vsc.fCanvasW    = (float)iW;
    vsc.fCanvasH    = (float)iH;
    vsc.uiShadeRows = g_worldPaletteCap;

    // (c) World sprites: same pass, composited over the canvas. Off by default, and
    //     gated on readiness, so a failure anywhere above leaves Phase 1 untouched.
    //     Solo mode forces the pass on even when it is otherwise disabled, because the
    //     whole point is to look at the GPU output with nothing underneath it.
    if ((g_worldEnabled || g_worldSolo) && g_worldReady && !constWorld.empty() && !constBatches.empty())
    {
        SDL_GPUBufferBinding bb = {};
        bb.buffer = g_worldInstBuf;
        bb.offset = 0;
        SDL_BindGPUVertexBuffers(rp, 0, &bb, 1);
        SDL_PushGPUVertexUniformData(cmd, 0, &vsc, sizeof(vsc));

        WorldPSConstants psc = {};
        psc.uiShadeRows   = g_worldPaletteCap;      // texture height == divisor
        psc.uiShadeLevels = kWorldShadeLevels;

        // Iterate through batches in arrival (painter's) order. Each batch binds its
        // specific atlas page and appropriate pipeline (indexed or direct 16bpp).
        for (const auto& batch : constBatches)
        {
            if (batch.instanceCount == 0 || !batch.pPageTexture) continue;

            const bool bUseDirect = batch.bDirect && g_worldPipeDirect != nullptr;
            SDL_GPUGraphicsPipeline* pPipe = bUseDirect ? g_worldPipeDirect : g_worldPipe;
            if (!pPipe) continue;

            SDL_BindGPUGraphicsPipeline(rp, pPipe);

            SDL_GPUTextureSamplerBinding tsb[2] = {
                { batch.pPageTexture, g_sampler },
                { g_worldPaletteTex,  g_sampler },
            };
            SDL_BindGPUFragmentSamplers(rp, 0, tsb, bUseDirect ? 1 : 2);

            if (!bUseDirect)
            {
                SDL_PushGPUFragmentUniformData(cmd, 0, &psc, sizeof(psc));
                SDL_PushGPUFragmentUniformData(cmd, 1, &g_lightConstants, sizeof(g_lightConstants));
            }
            else
            {
                SDL_PushGPUFragmentUniformData(cmd, 0, &g_lightConstants, sizeof(g_lightConstants));
            }
            SDL_DrawGPUPrimitives(rp, 4, batch.instanceCount, 0, batch.firstInstance);
        }
    }

    // (d) Procedural GPU Volumetric Effects (FBM Smoke, Fireball, Shockwave)
    if (g_effectPipe && g_effectInstBuf && !constEffects.empty())
    {
        SDL_GPUBufferBinding ebb = {};
        ebb.buffer = g_effectInstBuf;
        ebb.offset = 0;
        SDL_BindGPUVertexBuffers(rp, 0, &ebb, 1);
        SDL_BindGPUGraphicsPipeline(rp, g_effectPipe);
        SDL_PushGPUVertexUniformData(cmd, 0, &vsc, sizeof(vsc));
        SDL_DrawGPUPrimitives(rp, 4, (Uint32)constEffects.size(), 0, 0);
    }

    SDL_EndGPURenderPass(rp);

    // Take a fence on this submission and hand it to the atlas retire list.
    //
    // The retired staging buffers were uploaded into THIS command buffer, so this
    // fence is exactly the "the GPU is done with them" signal. That lets
    // AtlasDeferredFlush poll instead of calling SDL_WaitForGPUIdle(), which used
    // to stall the CPU until every submission to date had retired - a full
    // pipeline bubble on any frame that uploaded a sprite.
    //
    // SDL_SubmitGPUCommandBufferAndAcquireFence returns NULL on failure. That is
    // fine: those buffers then carry no fence and fall back to the old behaviour,
    // which is slower but still correct.
    {
        SDL_GPUFence* pFrameFence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
        if (pFrameFence)
        {
            AtlasDeferredAttachFence(pFrameFence);
        }
        else
        {
            DBGC(0, "[GPU] submit+acquire fence failed: %s", SDL_GetError());
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Bridge: is hardware depth actually resolving this frame?
//
// g_worldDepthEnabled alone is not enough. It is a configuration flag read once at
// init, and it can be true while the pass still draws nothing: the instance list
// may be empty (menus, load screen, map screen) and no world sprite is submitted,
// so no depth test runs at all. The collection gate must not be opened on the
// strength of a flag when the pass that would use it is not drawing.
//
// So require all four: depth configured, pipeline built with a depth state, the
// depth attachment allocated at the current swapchain size, and instances
// actually present this frame.
// ─────────────────────────────────────────────────────────────────────────────
bool WorldRenderBridgeDepthIsActive()
{
	if (!g_worldDepthEnabled)  return false;
	if (!g_worldReady)         return false;
	if (!g_worldPipe)          return false;
	if (!g_worldDepthTex)      return false;
	return true;
}

// Is the GPU allowed to be the ONLY copy of the sprites it accepts?
//
// The world pass has composited over a complete CPU frame so far, so every world
// pixel was drawn twice - the GPU output could never be authoritative, and the
// whole migration stalled behind that. With this on, a sprite whose push
// succeeded is not blitted on the CPU at all.
//
// Multi-page batching eliminates the single-page drop hazard: sprites from any
// page or format are accepted and drawn in their respective batch in arrival order.
bool WorldRenderBridgeOwnsBlits()
{
	if (!g_worldOwnsBlits)        return false;
	if (!g_worldReady)            return false;
	if (!g_worldPipe)             return false;
	if (g_worldDepthEnabled && !g_worldDepthTex) return false;
	return true;
}

void WorldRenderBridgeSetLights(const WorldLight* pLights, uint32_t count, float ambientR, float ambientG, float ambientB, bool fEnable)
{
	GPURendererSetLights((const GPULight*)pLights, count, ambientR, ambientG, ambientB, fEnable);
}
