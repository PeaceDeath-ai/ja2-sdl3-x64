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
#include "UIRenderBridge.h"
#include "WorldRenderBridge.h"
#include "gpu_shaders.h"   // kQuadVS_DXIL[], kQuadPS_DXIL[]  (FROZEN, proven)
#include "gpu_shaders_world.h"  // kWorldVS_DXIL[], kWorldPS_DXIL[]

#define CGLTF_IMPLEMENTATION
#include "third_party/cgltf.h"
#define STB_IMAGE_IMPLEMENTATION
#include "third_party/stb_image.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <string>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <unordered_map>
#include <filesystem>
#include <system_error>
#include <cctype>

// ──────────────────────────────────────────────────────────────────────────────
// Internal state
// ──────────────────────────────────────────────────────────────────────────────
static SDL_GPUDevice*            g_dev            = nullptr;
static SDL_Window*               g_wnd            = nullptr;
static SDL_GPUTexture*           g_tex            = nullptr;   // B5G6R5 game-frame texture
static SDL_GPUSampler*           g_sampler        = nullptr;   // nearest (game pixels)
static SDL_GPUSampler*           g_samplerLinear  = nullptr;   // linear  (backdrop scaling, clamped)
static SDL_GPUSampler*           g_samplerLinearRepeat = nullptr; // linear repeat (seamless cloud shadow deck)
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
static const UINT32 kWorldMaxInstances  = 65536;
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
static const UINT32 kWorldPaletteCapMax = 16u * 512u;  // 512 palettes = 8192 rows = 4MB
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
    UINT32 uiOutline;      // +44  -> stride 48 (0=shadow, 1=discard 254, 0x10000|rgb565=item outline)
};
// Must match world_vs.hlsl `cbuffer PushConstants`:
//   float4 ndc_rect (0) ; float2 canvas_size (16) ; uint shade_rows (24) ; float4 shadow_vec (32) → 48 bytes
struct WorldVSConstants
{
    float  fNdcX0, fNdcY0, fNdcX1, fNdcY1;
    float  fCanvasW, fCanvasH;
    UINT32 uiShadeRows;
    UINT32 uiPad;
    float  fShadowDx, fShadowDy, fShadowPad0, fShadowPad1;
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
static_assert(sizeof(WorldVSConstants) == 48, "WorldVSConstants must match world_vs.hlsl");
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
static bool                      g_worldDepthCanSample=false; // D24_UNORM supports SAMPLER for SSAO
static SDL_GPUTexture*           g_worldDepthTex   = nullptr;
static Uint32                    g_worldDepthW     = 0;      // swapchain size the depth
static Uint32                    g_worldDepthH     = 0;      // attachment was made for
static bool                      g_worldReady      = false;
static bool                      g_worldLogged     = false;  // one-shot "no page" warning
static UINT32                    g_worldPaletteRows= 0;
// Different VObjects come and go constantly (sector loads, radar maps, item art). Without a
// free-list every one of them permanently burned another 16-row block until the grid hit its
// cap and sprites were silently dropped. Deleted VObjects return their block here and the next
// registration reuses it, so the high-water mark tracks the number of LIVE palettes, not the
// number ever created.
static std::vector<UINT16>       s_freePaletteSlots;
// Set when the palette grid hit its hard cap and sprites had to be dropped. Recycled at the
// end of the frame so the world never stays permanently full of black holes.
static bool                      g_paletteGridExhausted = false;
static UINT32                    g_worldPaletteCap = kWorldPaletteCapMin;

struct WorldDrawBatch
{
    SDL_GPUTexture* pPageTexture;
    SDL_GPUTexture* pNormalTexture;
    bool            bDirect;
    Uint32          firstInstance;
    Uint32          instanceCount;
};

static std::vector<WorldInstance>  g_worldInstances;
static std::vector<WorldDrawBatch> g_worldBatches;
static SDL_GPUGraphicsPipeline*    g_worldPipeDirect    = nullptr;
static bool                        g_worldDirectEnabled = false;  // JA2_GPU_WORLD_DIRECT, default off
static bool                        g_worldOwnsBlits      = false;

// ── GPU Procedural Effects (Smoke, Fireball, Shockwave, Sparks, Debris) ──────
static std::vector<GPUEffectInstance> g_gpuEffects;
static SDL_GPUGraphicsPipeline*       g_effectPipe     = nullptr;
static SDL_GPUBuffer*                 g_effectInstBuf  = nullptr;
static SDL_GPUTransferBuffer*         g_effectInstXfer = nullptr;
static const Uint32                   kMaxEffects      = 2048;

// ── 3D Mesh Pipeline (Stage 4: Characters / Vehicles / Props) ─────────────────
struct GPUMeshResource
{
    SDL_GPUBuffer*  vb = nullptr;
    SDL_GPUBuffer*  ib = nullptr;
    Uint32          indexCount = 0;
    SDL_GPUTexture* tex = nullptr;
    bool            ownsTex = false;
};
struct GPUMeshDraw
{
    GPUMeshHandle hMesh;
    float worldX, worldY;
    float yawRad, scale, depthNDC;
    float tint[4];
    bool  useSkinning = false;
    uint32_t boneCount = 0;
    std::vector<float> boneMats;
    SDL_GPUTexture* texOverride = nullptr;
};
struct MeshVSConstants
{
    float ndc_rect[4];
    float canvas_size[2];
    float world_origin[2];
    float model_params[4]; // x=yawRad, y=scale, z=depthNDC, w=depthScale
    float tint_color[4];
};
struct BoneConstants
{
    float bones[80 * 16];
    float skin_params[4]; // x = useSkinning
};
static SDL_GPUGraphicsPipeline*                         g_mesh3DPipe = nullptr;
static SDL_GPUTexture*                                  g_defaultWhiteTex = nullptr;
static std::unordered_map<std::string, SDL_GPUTexture*> g_texCache;
static std::unordered_map<GPUMeshHandle, GPUMeshResource> g_meshResources;
static std::vector<GPUMeshDraw>                         g_mesh3DDraws;
static GPUMeshHandle                                    g_nextMeshHandle = 1;
static GPUMeshHandle                                    g_debrisMesh     = 0;
static GPUMeshHandle                                    g_grenadeMesh    = 0;
static GPUMeshHandle                                    g_rocketMesh     = 0;
static GPUMeshHandle                                    g_propBarrelMesh = 0;
static GPUMeshHandle                                    g_propCrateMesh  = 0;
static GPUMeshHandle                                    g_propLampMesh   = 0;
static void ResetCharacterRigHandles();

// ── HDR + Bloom + ACES Post-Process Pipeline ─────────────────────────────────
static const SDL_GPUTextureFormat kHDRFormat = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
static SDL_GPUTexture*         g_hdrSceneTex    = nullptr;
static SDL_GPUTexture*         g_refractCopyTex = nullptr;
static SDL_GPUTexture*         g_worldSnapTex   = nullptr;
static bool                    g_hasWorldSnap   = false;
static SDL_GPUTexture*         g_bloomTexA      = nullptr;
static SDL_GPUTexture*         g_bloomTexB      = nullptr;
static Uint32                  g_hdrW           = 0;
static Uint32                  g_hdrH           = 0;
static SDL_GPUGraphicsPipeline* g_bloomPipe     = nullptr;
static SDL_GPUGraphicsPipeline* g_terrainPipe   = nullptr;
static SDL_GPUGraphicsPipeline* g_grassPipe     = nullptr;
static SDL_GPUGraphicsPipeline* g_wall3dPipe    = nullptr;
static SDL_GPUBuffer*           g_wall3dBuf     = nullptr;
static SDL_GPUTransferBuffer*   g_wall3dXfer    = nullptr;
static const Uint32             kMaxWall3D      = 8192;

struct Wall3DInstance {
    float    gridX, gridY;
    float    orient;
    float    heightPx;
    float    depthNDC;
    uint32_t matId;
    float    pad0, pad1;
};
static std::vector<Wall3DInstance> g_wall3dList;

static int g_uiThemeId = 0;
static std::vector<std::string> g_uiThemes;
static SDL_GPUTexture* g_uiThemeBgTex = nullptr;
static std::string     g_uiThemeBgPath;
static bool            g_uiThemeBgDirty = false;

// Backdrop surfaces are theme-specific, so they live in a cache keyed by "theme:name".
// Switching the theme must drop the cached surfaces and force the active backdrop to reload.
static void InvalidateThemedBackdropCache();

static void EnsureUIThemesLoaded()
{
    if (!g_uiThemes.empty()) return;
    FILE* f = fopen("Themes/themes.txt", "r");
    if (f)
    {
        char line[256];
        while (fgets(line, sizeof(line), f))
        {
            std::string s(line);
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t'))
                s.pop_back();
            size_t start = s.find_first_not_of(" \t");
            if (start == std::string::npos) continue;
            s = s.substr(start);
            if (s.empty() || s[0] == '#' || s[0] == ';') continue;
            g_uiThemes.push_back(s);
        }
        fclose(f);
    }
    if (g_uiThemes.empty())
    {
        g_uiThemes.push_back("Oled Glass");
        g_uiThemes.push_back("Military Khaki");
    }
}

void WorldRenderBridgeSetUITheme(int themeId)
{
    EnsureUIThemesLoaded();
    if (g_uiThemes.empty()) { g_uiThemeId = 0; return; }
    const int newId = ((themeId % (int)g_uiThemes.size()) + (int)g_uiThemes.size()) % (int)g_uiThemes.size();
    if (newId == g_uiThemeId)
        return;
    g_uiThemeId = newId;
    g_uiThemeBgDirty = true;
    InvalidateThemedBackdropCache();
}

int WorldRenderBridgeGetUITheme()
{
    EnsureUIThemesLoaded();
    return g_uiThemeId;
}

const char* WorldRenderBridgeGetUIThemeName()
{
    EnsureUIThemesLoaded();
    if (g_uiThemes.empty()) return "Oled Glass";
    return g_uiThemes[g_uiThemeId % (int)g_uiThemes.size()].c_str();
}

static float  g_grassTramplers[16 * 4] = {};
static Uint32 g_grassTramplerCount = 0;

void WorldRenderBridgePushGrassTrampler(float gridX, float gridY, float radius, float strength)
{
    if (g_grassTramplerCount < 16)
    {
        Uint32 idx = g_grassTramplerCount * 4;
        g_grassTramplers[idx + 0] = gridX;
        g_grassTramplers[idx + 1] = gridY;
        g_grassTramplers[idx + 2] = radius;
        g_grassTramplers[idx + 3] = strength;
        ++g_grassTramplerCount;
    }
}

void WorldRenderBridgePushWall3D(float gridX, float gridY, float orient, float heightPx, float depthNDC, uint32_t matId)
{
    if (g_wall3dList.size() < kMaxWall3D)
        g_wall3dList.push_back({ gridX, gridY, orient, heightPx, depthNDC, matId, 0.0f, 0.0f });
}
static SDL_GPUGraphicsPipeline* g_tonemapPipe   = nullptr;
static SDL_GPUGraphicsPipeline* g_uiOverlayPipe     = nullptr;
static SDL_GPUGraphicsPipeline* g_uiOverlaySwapPipe = nullptr;
static SDL_GPUGraphicsPipeline* g_uiGlassPipe   = nullptr;
static SDL_GPUBuffer*           g_uiGlassInstBuf  = nullptr;
static SDL_GPUTransferBuffer*   g_uiGlassInstXfer = nullptr;
static const Uint32             kMaxUIGlassPanels = 256;
static int                      g_viewClipTop   = 0;
static int                      g_viewClipBottom = -1;

// ── GPU OLED Glass & Animation Layer + Optional 32-bit Base Scene ─────────────
#pragma pack(push, 1)
struct UIGlassInstance
{
    float rect[4];    // x, y, w, h in canvas coordinates
    float tint[4];    // r, g, b, alpha
    float border[4];  // r, g, b, glowStrength
    float accent[4];  // r, g, b, accentStrength
    float params[4];  // x=cornerRadius, y=style, z=progress, w=segments
};
struct UIGlassVSConstants
{
    float ndc_rect[4];
    float canvas_size[2];
    float timeSec;
    float pad;
};
struct UIGlassPSConstants
{
    float invScreenSize[2];
    float timeSec;
    float pad;
};
#pragma pack(pop)
static_assert(sizeof(UIGlassInstance) == 80, "UIGlassInstance must match ui_glass_vs.hlsl");
static std::vector<UIGlassInstance> g_uiGlassList;

static SDL_GPUTexture*        g_uiBaseSceneTex    = nullptr;
static SDL_GPUTransferBuffer* g_uiBaseSceneXfer   = nullptr;
static int                    g_uiBaseSceneW      = 0;
static int                    g_uiBaseSceneH      = 0;
static bool                   g_uiBaseSceneActive = false;
static bool                   g_uiBaseSceneDirty  = false;
static bool                   g_uiBaseThemedFullscreen = false;
static int                    g_uiFocusX = 0, g_uiFocusY = 0, g_uiFocusW = 0, g_uiFocusH = 0;
static std::vector<UINT8>     g_uiBaseSceneCPU;
static float                  g_uiBaseDst[4]      = { 0.0f, 0.0f, 0.0f, 0.0f };

static SDL_GPUGraphicsPipeline* g_baseFadePipe              = nullptr;
static SDL_GPUTexture*          g_uiPrevBaseSceneTex        = nullptr;
static int                      g_uiPrevBaseSceneW          = 0;
static int                      g_uiPrevBaseSceneH          = 0;
static bool                     g_uiPrevBaseThemedFullscreen = false;
static float                    g_uiPrevBaseDst[4]          = { 0.0f, 0.0f, 0.0f, 0.0f };
static Uint64                   g_uiBaseTransitionStartMs   = 0;
static constexpr Uint64         kBaseTransitionDurationMs   = 750;

struct BaseFadeConstants
{
    float alpha;
    float vignetteStrength;
    float pad[2];
};

struct EffectPSConstants
{
    float invScreenSize[2];
    float pad[2];
};

struct BloomParams
{
    float texelSize[2];
    float threshold;
    float passMode;
};

struct TonemapParams
{
    float bloomIntensity;
    float exposure;
    float enableACES;
    float aoStrength;
};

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
    uint32_t uiNumLights;    // active count up to 48
    float fPadding[3];       // 16-byte alignment
    GPULight lights[48];     // point light array (32 bytes each)
    float fSunParams[4];     // xy = dir, z = tan(elev), w = strength (0 = off)
    float fCamParams[4];     // xy = camGridXY, zw = viewOffXY
    float fSunColor[4];      // rgb = sun/moon tint, w = gridSize (160.0)
};
static_assert(sizeof(LightConstants) == 1616, "LightConstants must match HLSL layout");
static LightConstants g_lightConstants = {
    { 1.0f, 1.0f, 1.0f, 0.0f }, 0, { 0.0f, 0.0f, 0.0f }, {},
    { 0.7f, -0.7f, 0.65f, 0.0f }, { 80.0f, 80.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f, 160.0f }
};
static bool g_worldAcesEnabled = true; // ACES filmic tonemapping active by default
static float g_fScreenShakeIntensity = 0.0f; // Screen shake intensity in pixels

// ── Sun Grid Occlusion Heightmap (160x160 R8_UNORM) ─────────────────────────
static SDL_GPUTexture*        g_sunGridTex  = nullptr;
static SDL_GPUTransferBuffer* g_sunGridXfer = nullptr;
static std::vector<UINT8>     g_sunGridCPU;
static std::vector<UINT8>     g_wallGridCPU;
static Uint32                 g_sunGridCols = 160;
static Uint32                 g_sunGridRows = 160;
static bool                   g_sunGridDirty = false;
static SDL_GPUTexture*        g_cloudTex    = nullptr;   // 512x512 seamless R=low cumulus, G=high fast clouds

void GPURendererUpdateSunGrid(const UINT8* pHeightGrid, UINT32 cols, UINT32 rows, const UINT8* pWallGrid)
{
    if (!pHeightGrid || cols == 0 || rows == 0) return;
    if (g_sunGridCols != cols || g_sunGridRows != rows)
    {
        if (g_dev && (g_sunGridTex || g_sunGridXfer))
        {
            SDL_WaitForGPUIdle(g_dev);
            if (g_sunGridXfer) { SDL_ReleaseGPUTransferBuffer(g_dev, g_sunGridXfer); g_sunGridXfer = nullptr; }
            if (g_sunGridTex)  { SDL_ReleaseGPUTexture(g_dev, g_sunGridTex);            g_sunGridTex  = nullptr; }
        }
    }
    g_sunGridCols = cols;
    g_sunGridRows = rows;
    const size_t count = (size_t)cols * (size_t)rows;
    g_sunGridCPU.assign(pHeightGrid, pHeightGrid + count);
    if (pWallGrid)
        g_wallGridCPU.assign(pWallGrid, pWallGrid + count);
    else
        g_wallGridCPU.assign(count, 0);
    g_sunGridDirty = true;
}

void WorldRenderBridgeUpdateSunGrid(const UINT8* pHeightGrid, UINT32 cols, UINT32 rows, const UINT8* pWallGrid)
{
    GPURendererUpdateSunGrid(pHeightGrid, cols, rows, pWallGrid);
}

// ── Terrain Material ID Grid (160x160 R8_UNORM) ─────────────────────────────
static SDL_GPUTexture*        g_terrainGridTex   = nullptr;
static SDL_GPUTransferBuffer* g_terrainGridXfer  = nullptr;
static std::vector<UINT8>     g_terrainGridCPU;
static Uint32                 g_terrainGridCols  = 160;
static Uint32                 g_terrainGridRows  = 160;
static bool                   g_terrainGridDirty = false;

void WorldRenderBridgeUpdateTerrainGrid(const UINT8* pTerrainGrid, UINT32 cols, UINT32 rows)
{
    if (!pTerrainGrid || cols == 0 || rows == 0) return;
    if (g_terrainGridCols != cols || g_terrainGridRows != rows)
    {
        if (g_dev && (g_terrainGridTex || g_terrainGridXfer))
        {
            SDL_WaitForGPUIdle(g_dev);
            if (g_terrainGridXfer) { SDL_ReleaseGPUTransferBuffer(g_dev, g_terrainGridXfer); g_terrainGridXfer = nullptr; }
            if (g_terrainGridTex)  { SDL_ReleaseGPUTexture(g_dev, g_terrainGridTex);            g_terrainGridTex  = nullptr; }
        }
    }
    g_terrainGridCols = cols;
    g_terrainGridRows = rows;
    g_terrainGridCPU.assign(pTerrainGrid, pTerrainGrid + (size_t)cols * (size_t)rows);
    g_terrainGridDirty = true;
}

static SDL_GPUTexture* g_sectorGroundTex = nullptr;
static bool            g_hasSectorGround = false;
static std::string     g_currentSectorName;

bool WorldRenderBridgeHasSectorGround()
{
    return g_hasSectorGround && g_sectorGroundTex != nullptr;
}

void WorldRenderBridgeSetSectorName(const char* sectorName)
{
    if (!sectorName || !sectorName[0]) return;
    if (g_currentSectorName == sectorName && g_hasSectorGround) return;
    g_currentSectorName = sectorName;
    g_hasSectorGround = false;
    if (g_dev && g_sectorGroundTex)
    {
        SDL_WaitForGPUIdle(g_dev);
        SDL_ReleaseGPUTexture(g_dev, g_sectorGroundTex);
        g_sectorGroundTex = nullptr;
    }
    if (!g_dev) return;

    std::string path = std::string("Data-HD/sectors/") + sectorName + "_land_hd.png";
    int w = 0, h = 0, c = 0;
    uint8_t* pixels = stbi_load(path.c_str(), &w, &h, &c, 4);
    if (!pixels || w <= 0 || h <= 0)
    {
        if (pixels) stbi_image_free(pixels);
        path = std::string("Data-HD/sectors/") + sectorName + "_land_hd.bmp";
        pixels = stbi_load(path.c_str(), &w, &h, &c, 4);
        if (!pixels || w <= 0 || h <= 0)
        {
            if (pixels) stbi_image_free(pixels);
            return;
        }
    }

    SDL_GPUTextureCreateInfo tci = {};
    tci.type                 = SDL_GPU_TEXTURETYPE_2D;
    tci.format               = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    tci.usage                = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    tci.width                = (Uint32)w;
    tci.height               = (Uint32)h;
    tci.layer_count_or_depth = 1;
    tci.num_levels           = 1;
    g_sectorGroundTex = SDL_CreateGPUTexture(g_dev, &tci);
    if (g_sectorGroundTex)
    {
        Uint32 byteSize = (Uint32)w * (Uint32)h * 4u;
        SDL_GPUTransferBufferCreateInfo tbci = {};
        tbci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        tbci.size  = byteSize;
        SDL_GPUTransferBuffer* xfer = SDL_CreateGPUTransferBuffer(g_dev, &tbci);
        if (xfer)
        {
            void* mp = SDL_MapGPUTransferBuffer(g_dev, xfer, false);
            if (mp)
            {
                memcpy(mp, pixels, byteSize);
                SDL_UnmapGPUTransferBuffer(g_dev, xfer);
                SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(g_dev);
                if (cmd)
                {
                    SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
                    SDL_GPUTextureTransferInfo src = {};
                    src.transfer_buffer = xfer;
                    src.pixels_per_row  = (Uint32)w;
                    src.rows_per_layer  = (Uint32)h;
                    SDL_GPUTextureRegion dst = {};
                    dst.texture = g_sectorGroundTex;
                    dst.w       = (Uint32)w;
                    dst.h       = (Uint32)h;
                    dst.d       = 1;
                    SDL_UploadToGPUTexture(cp, &src, &dst, false);
                    SDL_EndGPUCopyPass(cp);
                    SDL_SubmitGPUCommandBuffer(cmd);
                }
            }
            SDL_ReleaseGPUTransferBuffer(g_dev, xfer);
        }
        g_hasSectorGround = true;
        DBGC(0, "[GPU/Terrain] Loaded HD sector ground '%s' (%dx%d)", path.c_str(), w, h);
    }
    stbi_image_free(pixels);
}

void GPURendererSetSunParams(float dirX, float dirY, float tanElev, float strength,
                             float camGridX, float camGridY, float viewOffX, float viewOffY,
                             float sunR, float sunG, float sunB, float gridCols)
{
    g_lightConstants.fPadding[0]   = (float)SDL_GetTicks() * 0.001f;
    g_lightConstants.fSunParams[0] = dirX;
    g_lightConstants.fSunParams[1] = dirY;
    g_lightConstants.fSunParams[2] = tanElev;
    g_lightConstants.fSunParams[3] = strength;
    g_lightConstants.fCamParams[0] = camGridX;
    g_lightConstants.fCamParams[1] = camGridY;
    g_lightConstants.fCamParams[2] = viewOffX;
    g_lightConstants.fCamParams[3] = viewOffY;
    g_lightConstants.fSunColor[0]  = sunR;
    g_lightConstants.fSunColor[1]  = sunG;
    g_lightConstants.fSunColor[2]  = sunB;
    g_lightConstants.fSunColor[3]  = gridCols;
}

void WorldRenderBridgeSetSunParams(float dirX, float dirY, float tanElev, float strength,
                                    float camGridX, float camGridY, float viewOffX, float viewOffY,
                                    float sunR, float sunG, float sunB, float gridCols)
{
    GPURendererSetSunParams(dirX, dirY, tanElev, strength, camGridX, camGridY, viewOffX, viewOffY, sunR, sunG, sunB, gridCols);
}

void GPURendererSetWeather(float cloudCover, float weatherKind, float lightningFlash)
{
    g_lightConstants.fPadding[0] = (float)SDL_GetTicks() * 0.001f;
    g_lightConstants.fPadding[1] = std::clamp(cloudCover, 0.0f, 1.0f);
    float clampedFlash = std::clamp(lightningFlash, 0.0f, 1.0f);
    g_lightConstants.fPadding[2] = std::floor(std::max(0.0f, weatherKind)) + clampedFlash * 0.95f;
}

void WorldRenderBridgeSetWeather(float cloudCover, float weatherKind, float lightningFlash)
{
    GPURendererSetWeather(cloudCover, weatherKind, lightningFlash);
}

float GPURendererGetTimeSec()
{
    return (float)SDL_GetTicks() * 0.001f;
}

float WorldRenderBridgeGetTimeSec()
{
    return GPURendererGetTimeSec();
}

void GPURendererTriggerScreenShake(float fIntensity)
{
    g_fScreenShakeIntensity = std::max(g_fScreenShakeIntensity, fIntensity);
}

void WorldRenderBridgeTriggerScreenShake(float fIntensity)
{
    GPURendererTriggerScreenShake(fIntensity);
}

void GPURendererSetViewportClip(int viewTop, int viewBottom)
{
    g_viewClipTop = viewTop;
    g_viewClipBottom = viewBottom;
}

void WorldRenderBridgeSetViewportClip(int viewTop, int viewBottom)
{
    GPURendererSetViewportClip(viewTop, viewBottom);
}

void UIRenderBridgeBeginFrame()
{
    g_uiGlassList.clear();
}

void UIRenderBridgePushPanel(const UIPanelDesc& panel)
{
    if (g_uiGlassList.size() >= kMaxUIGlassPanels)
        return;
    UIGlassInstance inst;
    inst.rect[0]   = panel.x;
    inst.rect[1]   = panel.y;
    inst.rect[2]   = panel.w;
    inst.rect[3]   = panel.h;
    inst.tint[0]   = 0.045f;
    inst.tint[1]   = 0.056f;
    inst.tint[2]   = 0.078f;
    inst.tint[3]   = panel.alpha;
    inst.border[0] = panel.borderR;
    inst.border[1] = panel.borderG;
    inst.border[2] = panel.borderB;
    inst.border[3] = panel.borderA;
    inst.accent[0] = panel.accentR;
    inst.accent[1] = panel.accentG;
    inst.accent[2] = panel.accentB;
    inst.accent[3] = panel.accentA;
    inst.params[0] = panel.cornerRadius;
    inst.params[1] = panel.style;
    inst.params[2] = panel.progress;
    inst.params[3] = panel.segments;
    g_uiGlassList.push_back(inst);
}

void UIRenderBridgeSetBaseScene(const void* pBGRA, int srcW, int srcH, int srcPitch,
                                float dstX, float dstY, float dstW, float dstH)
{
    g_uiBaseThemedFullscreen = false;
    g_uiBaseDst[0] = dstX;
    g_uiBaseDst[1] = dstY;
    g_uiBaseDst[2] = dstW;
    g_uiBaseDst[3] = dstH;
    g_uiBaseSceneActive = (srcW > 0 && srcH > 0);
    if (pBGRA && srcW > 0 && srcH > 0)
    {
        if (g_uiBaseSceneW != srcW || g_uiBaseSceneH != srcH)
        {
            if (g_dev && (g_uiBaseSceneTex || g_uiBaseSceneXfer))
            {
                SDL_WaitForGPUIdle(g_dev);
                if (g_uiBaseSceneXfer) { SDL_ReleaseGPUTransferBuffer(g_dev, g_uiBaseSceneXfer); g_uiBaseSceneXfer = nullptr; }
                if (g_uiBaseSceneTex)  { SDL_ReleaseGPUTexture(g_dev, g_uiBaseSceneTex);         g_uiBaseSceneTex  = nullptr; }
            }
            g_uiBaseSceneW = srcW;
            g_uiBaseSceneH = srcH;
        }
        const size_t rowBytes = (size_t)srcW * 4u;
        g_uiBaseSceneCPU.resize((size_t)srcH * rowBytes);
        const uint8_t* src = static_cast<const uint8_t*>(pBGRA);
        for (int y = 0; y < srcH; ++y)
        {
            memcpy(g_uiBaseSceneCPU.data() + (size_t)y * rowBytes, src + (size_t)y * (size_t)srcPitch, rowBytes);
        }
        g_uiBaseSceneDirty = true;
    }
}

static std::unordered_map<std::string, SDL_Surface*> g_themedBackdropCache;
static std::string g_activeThemedBackdropName;   // logical key (e.g. bg_main_menu)
static std::string g_activeThemedBackdropPath;   // actual file path of current slide
static std::string g_lastResolvedBackdropPath;   // set by resolver for the most recent load
static std::string g_lastSlidePath;
static SDL_Surface* g_lastSlideSurface = nullptr;
static float g_activeThemedScreenW = 0.0f;
static float g_activeThemedScreenH = 0.0f;

struct ThemedSlideshowState
{
    std::string logicalKey;
    std::string themeName;
    std::vector<std::string> files; // full paths with extension
    size_t index = 0;
    Uint64 lastSwitchMs = 0;
};
static std::unordered_map<std::string, ThemedSlideshowState> g_themedSlideshows;
static constexpr Uint64 kThemedSlideshowIntervalMs = 8000;

static void ResetThemedSlideshow()
{
    g_themedSlideshows.clear();
}

static void InvalidateThemedBackdropCache()
{
    for (auto& entry : g_themedBackdropCache)
    {
        if (entry.second)
            SDL_DestroySurface(entry.second);
    }
    g_themedBackdropCache.clear();
    if (g_lastSlideSurface)
    {
        SDL_DestroySurface(g_lastSlideSurface);
        g_lastSlideSurface = nullptr;
    }
    g_lastSlidePath.clear();
    // Force the screen that is currently on display to re-request its backdrop so the
    // crossfade picks up the artwork of the freshly selected theme instead of the old one.
    g_activeThemedBackdropName.clear();
    g_activeThemedBackdropPath.clear();
    g_lastResolvedBackdropPath.clear();
    g_activeThemedScreenW = 0.0f;
    g_activeThemedScreenH = 0.0f;
    ResetThemedSlideshow();
}

static SDL_Surface* LoadSurfaceFromFile(const std::string& path)
{
    if (path.empty())
        return nullptr;

    // SDL_LoadPNG is fast for PNG but not for JPEG; stbi handles all supported formats.
    int w = 0, h = 0, channels = 0;
    uint8_t* pixels = stbi_load(path.c_str(), &w, &h, &channels, 4);
    if (pixels && w > 0 && h > 0)
    {
        SDL_Surface* pRaw = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, pixels, w * 4);
        SDL_Surface* pConverted = pRaw ? SDL_ConvertSurface(pRaw, SDL_PIXELFORMAT_ARGB8888) : nullptr;
        if (pRaw)
            SDL_DestroySurface(pRaw);
        stbi_image_free(pixels);
        if (pConverted)
            return pConverted;
        return nullptr;
    }
    if (pixels)
        stbi_image_free(pixels);

    // Fallback to SDL loader (may support formats stbi doesn't in this build).
    SDL_Surface* pSurface = SDL_LoadPNG(path.c_str());
    if (!pSurface)
        return nullptr;
    if (pSurface->format == SDL_PIXELFORMAT_ARGB8888)
        return pSurface;
    SDL_Surface* pARGB = SDL_ConvertSurface(pSurface, SDL_PIXELFORMAT_ARGB8888);
    SDL_DestroySurface(pSurface);
    return pARGB;
}

static SDL_Surface* LoadThemedBackdropFile(const std::string& baseNoExt)
{
    // Themes ship PNG by convention, but hand-picked reference art is often JPEG.
    // Load whichever exists, keeping PNG as the preferred format.
    static const char* kExtensions[] = { ".png", ".jpg", ".jpeg" };
    for (const char* ext : kExtensions)
    {
        const std::string path = baseNoExt + ext;
        SDL_Surface* pSurface = LoadSurfaceFromFile(path);
        if (pSurface)
            return pSurface;
    }
    return nullptr;
}

static bool HasImageExtension(const std::string& path)
{
    const size_t dot = path.find_last_of('.');
    if (dot == std::string::npos)
        return false;
    std::string ext = path.substr(dot);
    for (char& c : ext) c = (char)tolower((unsigned char)c);
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg";
}

static std::vector<std::string> CollectBackdropSlides(const std::string& dirPath)
{
    std::vector<std::string> out;
    std::error_code ec;
    if (!std::filesystem::exists(dirPath, ec) || !std::filesystem::is_directory(dirPath, ec))
        return out;
    for (const auto& entry : std::filesystem::directory_iterator(dirPath, ec))
    {
        if (ec) break;
        if (!entry.is_regular_file(ec))
            continue;
        const std::string p = entry.path().string();
        if (HasImageExtension(p))
            out.push_back(p);
    }
    std::sort(out.begin(), out.end());
    return out;
}

static std::string BackdropFolderAlias(const char* name)
{
    std::string n = name ? name : "";
    if (n.rfind("bg_", 0) == 0) return n.substr(3);
    if (n.rfind("ls_", 0) == 0) return n.substr(3);
    return n;
}

static std::vector<std::string> ResolveBackdropSlides(const char* logicalKey)
{
    std::vector<std::string> slides;
    if (!logicalKey || !logicalKey[0])
        return slides;

    const std::string theme = WorldRenderBridgeGetUIThemeName();
    const std::string alias = BackdropFolderAlias(logicalKey);
    const std::string dirs[] = {
        std::string("Themes/") + theme + "/" + logicalKey,
        std::string("Themes/") + theme + "/" + alias
    };
    for (const std::string& dir : dirs)
    {
        slides = CollectBackdropSlides(dir);
        if (!slides.empty())
            return slides;
    }
    return slides;
}

static SDL_Surface* GetOrLoadBackdropSurfaceByPath(const std::string& path)
{
    if (path.empty())
        return nullptr;

    // Slideshow slides are decoded on demand (not permanently cached) to avoid
    // holding hundreds of MB of ARGB8888 surfaces for large photo folders.
    // Cache only the single most-recently-requested slide path.
    if (path == g_lastSlidePath && g_lastSlideSurface)
        return g_lastSlideSurface;

    SDL_Surface* pARGB = LoadSurfaceFromFile(path);
    if (g_lastSlideSurface)
    {
        SDL_DestroySurface(g_lastSlideSurface);
        g_lastSlideSurface = nullptr;
    }
    g_lastSlidePath = path;
    g_lastSlideSurface = pARGB;
    if (pARGB)
    {
        DBGC(0, "[GPU/Backdrop] loaded slide '%s' (%dx%d)", path.c_str(), pARGB->w, pARGB->h);
    }
    return pARGB;
}

static std::string ResolveBackdropSlidePath(const char* logicalKey, bool* pIsSlideshow)
{
    if (pIsSlideshow) *pIsSlideshow = false;
    if (!logicalKey || !logicalKey[0])
        return {};

    const std::string theme = WorldRenderBridgeGetUIThemeName();
    const std::string stateKey = theme + ":" + logicalKey;
    std::vector<std::string> slides = ResolveBackdropSlides(logicalKey);
    if (!slides.empty())
    {
        if (pIsSlideshow) *pIsSlideshow = true;
        const Uint64 now = SDL_GetTicks();
        ThemedSlideshowState& st = g_themedSlideshows[stateKey];
        const bool sameContext = (st.logicalKey == logicalKey && st.themeName == theme && st.files == slides);
        if (!sameContext)
        {
            st.logicalKey = logicalKey;
            st.themeName = theme;
            st.files = slides;
            st.index = 0;
            st.lastSwitchMs = now;
        }
        else
        {
            if (st.files.empty())
            {
                st.files = slides;
                st.index = 0;
                st.lastSwitchMs = now;
            }
            else if (st.lastSwitchMs == 0)
            {
                st.lastSwitchMs = now;
            }
            else if ((now - st.lastSwitchMs) >= kThemedSlideshowIntervalMs)
            {
                // Advance by whole intervals; keeps cadence stable even on low FPS/hitches.
                const Uint64 steps = (now - st.lastSwitchMs) / kThemedSlideshowIntervalMs;
                st.index = (st.index + (size_t)steps) % st.files.size();
                st.lastSwitchMs += steps * kThemedSlideshowIntervalMs;
            }
        }

        if (st.files.empty())
            return {};
        if (st.index >= st.files.size())
            st.index = 0;
        return st.files[st.index];
    }

    // No slideshow folder: fall back to single themed file resolution (legacy behavior).
    g_themedSlideshows.erase(stateKey);
    return {};
}

static SDL_Surface* GetOrLoadThemedBackdropSurface(const char* name)
{
    if (!name || !name[0])
    {
        g_lastResolvedBackdropPath.clear();
        return nullptr;
    }

    bool isSlideshow = false;
    const std::string slidePath = ResolveBackdropSlidePath(name, &isSlideshow);
    if (isSlideshow)
    {
        g_lastResolvedBackdropPath = slidePath;
        return GetOrLoadBackdropSurfaceByPath(slidePath);
    }

    const std::string key = std::string(WorldRenderBridgeGetUIThemeName()) + ":" + name;
    auto it = g_themedBackdropCache.find(key);
    if (it != g_themedBackdropCache.end())
    {
        g_lastResolvedBackdropPath = key;
        return it->second;
    }

    std::string paths[4] = {
        std::string("Themes/") + WorldRenderBridgeGetUIThemeName() + "/" + name,
        std::string("Themes/Oled Glass/") + name,
        std::string("Data-1.13/BACKDROPS_HD/") + name,
        std::string("BACKDROPS_HD/") + name
    };
    SDL_Surface* pLoaded = nullptr;
    std::string resolvedFile;
    for (const std::string& path : paths)
    {
        static const char* kExtensions[] = { ".png", ".jpg", ".jpeg" };
        // Probe which actual file exists (for identity) while loading.
        for (const char* ext : kExtensions)
        {
            const std::string candidate = path + ext;
            std::error_code ec;
            if (std::filesystem::exists(candidate, ec))
            {
                resolvedFile = candidate;
                break;
            }
        }
        pLoaded = LoadThemedBackdropFile(path);
        if (pLoaded)
        {
            if (resolvedFile.empty()) resolvedFile = path;
            break;
        }
        resolvedFile.clear();
    }

    SDL_Surface* pARGB = nullptr;
    if (pLoaded)
    {
        if (pLoaded->format == SDL_PIXELFORMAT_ARGB8888)
        {
            pARGB = pLoaded;
        }
        else
        {
            pARGB = SDL_ConvertSurface(pLoaded, SDL_PIXELFORMAT_ARGB8888);
            SDL_DestroySurface(pLoaded);
        }
    }

    g_themedBackdropCache[key] = pARGB;
    g_lastResolvedBackdropPath = resolvedFile.empty() ? key : resolvedFile;
    if (pARGB)
    {
        DBGC(0, "[GPU/Backdrop] loaded '%s' (%dx%d) from '%s'", key.c_str(), pARGB->w, pARGB->h, g_lastResolvedBackdropPath.c_str());
    }
    return pARGB;
}

void UIRenderBridgeClearBaseScene()
{
    g_uiBaseSceneActive = false;
    g_uiBaseSceneDirty  = false;
    g_uiBaseThemedFullscreen = false;
    g_activeThemedBackdropName.clear();
    g_activeThemedScreenW = 0.0f;
    g_activeThemedScreenH = 0.0f;
}

void UIRenderBridgeClearWorldSnapshot()
{
    g_hasWorldSnap = false;
}

void UIRenderBridgeSetCanvasFocus(int focusX, int focusY, int focusW, int focusH)
{
    g_uiFocusX = focusX;
    g_uiFocusY = focusY;
    g_uiFocusW = focusW;
    g_uiFocusH = focusH;
}

void UIRenderBridgeGetCanvasFocus(int* pFocusX, int* pFocusY, int* pFocusW, int* pFocusH)
{
    if (pFocusX) *pFocusX = g_uiFocusX;
    if (pFocusY) *pFocusY = g_uiFocusY;
    if (pFocusW) *pFocusW = g_uiFocusW;
    if (pFocusH) *pFocusH = g_uiFocusH;
}

bool UIRenderBridgeSetThemedBackdrop(const char* name, float screenW, float screenH)
{
    if (!name || !name[0] || screenW <= 0.0f || screenH <= 0.0f)
        return false;

    g_lastResolvedBackdropPath.clear();
    SDL_Surface* srf = GetOrLoadThemedBackdropSurface(name);
    if (!srf || !srf->pixels || srf->w <= 0 || srf->h <= 0)
        return false;
    const std::string resolvedPath = g_lastResolvedBackdropPath;

    // A themed wallpaper means this screen owns its own background; the cached tactical frame
    // is stale here and must never bleed through the 0x0021 sentinel holes.
    g_hasWorldSnap = false;

    const float scale = (std::max)(screenW / (float)srf->w, screenH / (float)srf->h);
    const float dstW = (float)srf->w * scale;
    const float dstH = (float)srf->h * scale;
    const float dstX = (screenW - dstW) * 0.5f;
    const float dstY = (screenH - dstH) * 0.5f;

    if (g_uiBaseSceneActive &&
        g_activeThemedBackdropName == name &&
        g_activeThemedBackdropPath == resolvedPath &&
        g_activeThemedScreenW == screenW &&
        g_activeThemedScreenH == screenH)
    {
        return true;
    }

    // Preserve previous backdrop texture for smooth GPU crossfade transition.
    // Also triggers when the logical key stays the same but the slideshow advanced to a new file.
    if (g_uiBaseSceneActive && g_uiBaseSceneTex != nullptr &&
        (g_activeThemedBackdropName != name || g_activeThemedBackdropPath != resolvedPath))
    {
        if (g_uiPrevBaseSceneTex && g_dev)
        {
            SDL_ReleaseGPUTexture(g_dev, g_uiPrevBaseSceneTex);
        }
        g_uiPrevBaseSceneTex         = g_uiBaseSceneTex;
        g_uiPrevBaseSceneW           = g_uiBaseSceneW;
        g_uiPrevBaseSceneH           = g_uiBaseSceneH;
        g_uiPrevBaseThemedFullscreen = g_uiBaseThemedFullscreen;
        for (int i = 0; i < 4; ++i) g_uiPrevBaseDst[i] = g_uiBaseDst[i];

        g_uiBaseSceneTex = nullptr;
        g_uiBaseSceneW   = 0;
        g_uiBaseSceneH   = 0;
        g_uiBaseTransitionStartMs = SDL_GetTicks();
    }

    const bool sameTexture = (g_activeThemedBackdropPath == resolvedPath && g_uiBaseSceneW == srf->w && g_uiBaseSceneH == srf->h && !g_uiBaseSceneCPU.empty());
    UIRenderBridgeSetBaseScene(sameTexture ? nullptr : srf->pixels, srf->w, srf->h, srf->pitch,
                               dstX, dstY, dstW, dstH);
    g_uiBaseThemedFullscreen = true;
    g_activeThemedBackdropName = name;
    g_activeThemedBackdropPath = resolvedPath;
    g_activeThemedScreenW = screenW;
    g_activeThemedScreenH = screenH;
    return true;
}

void UIRenderBridgePushModalBackdrop(float screenW, float screenH,
                                     float cardX, float cardY, float cardW, float cardH,
                                     float themeId)
{
    const bool hasLiveBg = (g_hasWorldSnap && g_worldSnapTex != nullptr) ||
                           (g_uiBaseSceneActive && g_uiBaseSceneTex != nullptr);
    UIPanelDesc bg = {};
    bg.x = 0.0f; bg.y = 0.0f;
    bg.w = screenW; bg.h = screenH;
    bg.alpha = 1.0f;
    bg.style = (float)(hasLiveBg ? UI_STYLE_OLED_BLUR_ONLY : UI_STYLE_OLED_BACKDROP);
    bg.segments = themeId;
    bg.borderR = 0.16f; bg.borderG = 0.34f; bg.borderB = 0.50f; bg.borderA = 0.55f;
    bg.accentR = 0.14f; bg.accentG = 0.38f; bg.accentB = 0.58f; bg.accentA = 0.45f;
    UIRenderBridgePushPanel(bg);

    if (cardW > 0.0f && cardH > 0.0f)
    {
        UIPanelDesc card = {};
        card.x = cardX; card.y = cardY; card.w = cardW; card.h = cardH;
        card.cornerRadius = 10.0f;
        card.alpha = 0.18f;
        card.style = (float)UI_STYLE_OLED_GLASS;
        card.borderR = 0.30f; card.borderG = 0.56f; card.borderB = 0.80f; card.borderA = 0.88f;
        card.accentR = 0.24f; card.accentG = 0.54f; card.accentB = 0.78f; card.accentA = 0.45f;
        UIRenderBridgePushPanel(card);
    }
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
    g_lightConstants.uiNumLights = std::min(count, 48u);
    if (pLights && count > 0)
    {
        memcpy(g_lightConstants.lights, pLights, g_lightConstants.uiNumLights * sizeof(GPULight));
    }
}

void GPURendererAddLight(const GPULight& light)
{
    if (g_lightConstants.uiNumLights < 48u)
    {
        g_lightConstants.lights[g_lightConstants.uiNumLights++] = light;
        if (g_lightConstants.fAmbient[3] < 1.0f)
        {
            g_lightConstants.fAmbient[3] = g_worldAcesEnabled ? 2.0f : 1.0f;
        }
    }
}

void WorldRenderBridgeAddLight(const WorldLight& light)
{
    GPURendererAddLight(*(const GPULight*)&light);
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
    // released only by ShutdownWorld. cycle=true is harmless rather than clever here -
    // the copy covers the whole buffer, so SDL can only hand back the same region; it
    // does not buy double buffering. Safety comes from the palette grid being flushed
    // once per frame before any world draw that samples it.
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

    g_worldDepthCanSample = SDL_GPUTextureSupportsFormat(
        g_dev, SDL_GPU_TEXTUREFORMAT_D24_UNORM, SDL_GPU_TEXTURETYPE_2D,
        SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);

    SDL_GPUTextureCreateInfo dtci = {};
    dtci.type                 = SDL_GPU_TEXTURETYPE_2D;
    dtci.format               = SDL_GPU_TEXTUREFORMAT_D24_UNORM;
    dtci.usage                = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET |
                                (g_worldDepthCanSample ? SDL_GPU_TEXTUREUSAGE_SAMPLER : 0);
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

static void ReleaseHDRTargets()
{
    if (!g_dev) return;
    if (g_hdrSceneTex)    { SDL_ReleaseGPUTexture(g_dev, g_hdrSceneTex);    g_hdrSceneTex = nullptr; }
    if (g_refractCopyTex) { SDL_ReleaseGPUTexture(g_dev, g_refractCopyTex); g_refractCopyTex = nullptr; }
    if (g_worldSnapTex)   { SDL_ReleaseGPUTexture(g_dev, g_worldSnapTex);   g_worldSnapTex = nullptr; }
    g_hasWorldSnap = false;
    if (g_bloomTexA)      { SDL_ReleaseGPUTexture(g_dev, g_bloomTexA);      g_bloomTexA = nullptr; }
    if (g_bloomTexB)      { SDL_ReleaseGPUTexture(g_dev, g_bloomTexB);      g_bloomTexB = nullptr; }
    g_hdrW = 0;
    g_hdrH = 0;
}

static bool EnsureHDRTargets(Uint32 uiSwapW, Uint32 uiSwapH)
{
    if (uiSwapW == 0 || uiSwapH == 0) return true;
    if (g_hdrSceneTex && g_hdrW == uiSwapW && g_hdrH == uiSwapH) return true;

    SDL_WaitForGPUIdle(g_dev);
    ReleaseHDRTargets();

    auto makeTex = [&](Uint32 w, Uint32 h) -> SDL_GPUTexture* {
        SDL_GPUTextureCreateInfo tci = {};
        tci.type                 = SDL_GPU_TEXTURETYPE_2D;
        tci.format               = kHDRFormat;
        tci.usage                = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        tci.width                = w;
        tci.height               = h;
        tci.layer_count_or_depth = 1;
        tci.num_levels           = 1;
        return SDL_CreateGPUTexture(g_dev, &tci);
    };

    Uint32 bw = (uiSwapW > 1) ? (uiSwapW / 2) : 1;
    Uint32 bh = (uiSwapH > 1) ? (uiSwapH / 2) : 1;

    g_hdrSceneTex    = makeTex(uiSwapW, uiSwapH);
    g_refractCopyTex = makeTex(uiSwapW, uiSwapH);
    g_worldSnapTex   = makeTex(uiSwapW, uiSwapH);
    g_bloomTexA      = makeTex(bw, bh);
    g_bloomTexB      = makeTex(bw, bh);

    if (!g_hdrSceneTex || !g_refractCopyTex || !g_worldSnapTex || !g_bloomTexA || !g_bloomTexB) {
        DBGC(0, "[GPU/HDR] Failed to create HDR/Bloom targets %ux%u: %s", uiSwapW, uiSwapH, SDL_GetError());
        ReleaseHDRTargets();
        return false;
    }

    g_hdrW = uiSwapW;
    g_hdrH = uiSwapH;
    DBGC(0, "[GPU/HDR] Created HDR scene (%ux%u) + Bloom (%ux%u) RGBA16F targets", uiSwapW, uiSwapH, bw, bh);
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

    SDL_GPUColorTargetDescription cd = {};
    cd.format = kHDRFormat;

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

    // ── Bloom & Final Tonemap Pipelines ─────────────────────────────────────
    SDL_GPUTextureFormat swapFmt = SDL_GetGPUSwapchainTextureFormat(g_dev, g_wnd);
    SDL_GPUShader* qvs  = MakeShader(g_dev, kQuadVS_DXIL,     sizeof(kQuadVS_DXIL),     SDL_GPU_SHADERSTAGE_VERTEX,   0, 1);
    SDL_GPUShader* bps  = MakeShader(g_dev, kBloomPS_DXIL,    sizeof(kBloomPS_DXIL),    SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
    SDL_GPUShader* tps  = MakeShader(g_dev, kTonemapPS_DXIL,  sizeof(kTonemapPS_DXIL),  SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 1);
    if (qvs && bps && tps) {
        SDL_GPUColorTargetDescription bcd = {};
        bcd.format = kHDRFormat;
        SDL_GPUGraphicsPipelineCreateInfo bpci = {};
        bpci.vertex_shader   = qvs;
        bpci.fragment_shader = bps;
        bpci.primitive_type  = SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP;
        bpci.target_info.color_target_descriptions = &bcd;
        bpci.target_info.num_color_targets         = 1;
        g_bloomPipe = SDL_CreateGPUGraphicsPipeline(g_dev, &bpci);

        SDL_GPUShader* terps = MakeShader(g_dev, kTerrainPS_DXIL, sizeof(kTerrainPS_DXIL), SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 2);
        if (terps) {
            SDL_GPUGraphicsPipelineCreateInfo terpci = {};
            terpci.vertex_shader   = qvs;
            terpci.fragment_shader = terps;
            terpci.primitive_type  = SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP;
            terpci.target_info.color_target_descriptions = &bcd;
            terpci.target_info.num_color_targets         = 1;
            terpci.target_info.has_depth_stencil_target  = true;
            terpci.target_info.depth_stencil_format      = SDL_GPU_TEXTUREFORMAT_D24_UNORM;
            terpci.depth_stencil_state.enable_depth_test  = false;
            terpci.depth_stencil_state.enable_depth_write = false;
            g_terrainPipe = SDL_CreateGPUGraphicsPipeline(g_dev, &terpci);
            SDL_ReleaseGPUShader(g_dev, terps);
        }

        SDL_GPUShader* gvs = MakeShader(g_dev, kGrassVS_DXIL, sizeof(kGrassVS_DXIL), SDL_GPU_SHADERSTAGE_VERTEX,   3, 1);
        SDL_GPUShader* gps = MakeShader(g_dev, kGrassPS_DXIL, sizeof(kGrassPS_DXIL), SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 1);
        if (gvs && gps) {
            SDL_GPUGraphicsPipelineCreateInfo gpci = {};
            gpci.vertex_shader   = gvs;
            gpci.fragment_shader = gps;
            gpci.primitive_type  = SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP;
            gpci.target_info.color_target_descriptions = &bcd;
            gpci.target_info.num_color_targets         = 1;
            gpci.target_info.has_depth_stencil_target  = true;
            gpci.target_info.depth_stencil_format      = SDL_GPU_TEXTUREFORMAT_D24_UNORM;
            gpci.depth_stencil_state.enable_depth_test  = true;
            gpci.depth_stencil_state.enable_depth_write = true;
            gpci.depth_stencil_state.compare_op        = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
            g_grassPipe = SDL_CreateGPUGraphicsPipeline(g_dev, &gpci);
        }
        if (gvs) SDL_ReleaseGPUShader(g_dev, gvs);
        if (gps) SDL_ReleaseGPUShader(g_dev, gps);

        SDL_GPUShaderCreateInfo w3vsci = {};
        w3vsci.code               = kWall3DVS_DXIL;
        w3vsci.code_size          = sizeof(kWall3DVS_DXIL);
        w3vsci.entrypoint         = "vs_main";
        w3vsci.format             = SDL_GPU_SHADERFORMAT_DXIL;
        w3vsci.stage              = SDL_GPU_SHADERSTAGE_VERTEX;
        w3vsci.num_uniform_buffers = 1;
        w3vsci.num_storage_buffers = 1;
        SDL_GPUShader* w3vs = SDL_CreateGPUShader(g_dev, &w3vsci);
        SDL_GPUShader* w3ps = MakeShader(g_dev, kWall3DPS_DXIL, sizeof(kWall3DPS_DXIL), SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 1);
        if (w3vs && w3ps) {
            SDL_GPUGraphicsPipelineCreateInfo wpci = {};
            wpci.vertex_shader   = w3vs;
            wpci.fragment_shader = w3ps;
            wpci.primitive_type  = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
            wpci.target_info.color_target_descriptions = &bcd;
            wpci.target_info.num_color_targets         = 1;
            wpci.target_info.has_depth_stencil_target  = true;
            wpci.target_info.depth_stencil_format      = SDL_GPU_TEXTUREFORMAT_D24_UNORM;
            wpci.depth_stencil_state.enable_depth_test  = true;
            wpci.depth_stencil_state.enable_depth_write = true;
            wpci.depth_stencil_state.compare_op        = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
            g_wall3dPipe = SDL_CreateGPUGraphicsPipeline(g_dev, &wpci);
        }
        if (w3vs) SDL_ReleaseGPUShader(g_dev, w3vs);
        if (w3ps) SDL_ReleaseGPUShader(g_dev, w3ps);

        SDL_GPUColorTargetDescription tcd = {};
        tcd.format = swapFmt;
        SDL_GPUGraphicsPipelineCreateInfo tpci = {};
        tpci.vertex_shader   = qvs;
        tpci.fragment_shader = tps;
        tpci.primitive_type  = SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP;
        tpci.target_info.color_target_descriptions = &tcd;
        tpci.target_info.num_color_targets         = 1;
        g_tonemapPipe = SDL_CreateGPUGraphicsPipeline(g_dev, &tpci);

        SDL_GPUShader* ups = MakeShader(g_dev, kUIOverlayPS_DXIL, sizeof(kUIOverlayPS_DXIL), SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0);
        if (ups) {
            SDL_GPUColorTargetDescription ucd = {};
            ucd.format = kHDRFormat;
            ucd.blend_state.enable_blend          = true;
            ucd.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
            ucd.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            ucd.blend_state.color_blend_op        = SDL_GPU_BLENDOP_ADD;
            ucd.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            ucd.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            ucd.blend_state.alpha_blend_op        = SDL_GPU_BLENDOP_ADD;
            SDL_GPUGraphicsPipelineCreateInfo upci = {};
            upci.vertex_shader   = qvs;
            upci.fragment_shader = ups;
            upci.primitive_type  = SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP;
            upci.target_info.color_target_descriptions = &ucd;
            upci.target_info.num_color_targets         = 1;
            g_uiOverlayPipe = SDL_CreateGPUGraphicsPipeline(g_dev, &upci);
            ucd.format = swapFmt;
            g_uiOverlaySwapPipe = SDL_CreateGPUGraphicsPipeline(g_dev, &upci);
            SDL_ReleaseGPUShader(g_dev, ups);
        }

        SDL_GPUShader* bfps = MakeShader(g_dev, kBaseFadePS_DXIL, sizeof(kBaseFadePS_DXIL), SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
        if (bfps) {
            SDL_GPUColorTargetDescription bfcd = {};
            bfcd.format = kHDRFormat;
            bfcd.blend_state.enable_blend          = true;
            bfcd.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
            bfcd.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            bfcd.blend_state.color_blend_op        = SDL_GPU_BLENDOP_ADD;
            bfcd.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            bfcd.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            bfcd.blend_state.alpha_blend_op        = SDL_GPU_BLENDOP_ADD;
            SDL_GPUGraphicsPipelineCreateInfo bfpci = {};
            bfpci.vertex_shader   = qvs;
            bfpci.fragment_shader = bfps;
            bfpci.primitive_type  = SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP;
            bfpci.target_info.color_target_descriptions = &bfcd;
            bfpci.target_info.num_color_targets         = 1;
            g_baseFadePipe = SDL_CreateGPUGraphicsPipeline(g_dev, &bfpci);
            SDL_ReleaseGPUShader(g_dev, bfps);
        }

        SDL_GPUShader* ugvs = MakeShader(g_dev, kUIGlassVS_DXIL, sizeof(kUIGlassVS_DXIL), SDL_GPU_SHADERSTAGE_VERTEX,   0, 1);
        SDL_GPUShader* ugps = MakeShader(g_dev, kUIGlassPS_DXIL, sizeof(kUIGlassPS_DXIL), SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
        if (ugvs && ugps) {
            static const SDL_GPUVertexAttribute kGlassAttrs[] = {
                { 0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4,  0 },
                { 1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 16 },
                { 2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 32 },
                { 3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 48 },
                { 4, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 64 },
            };
            SDL_GPUVertexBufferDescription gvbd = {};
            gvbd.slot               = 0;
            gvbd.pitch              = (Uint32)sizeof(UIGlassInstance);
            gvbd.input_rate         = SDL_GPU_VERTEXINPUTRATE_INSTANCE;
            gvbd.instance_step_rate = 0;

            SDL_GPUVertexInputState gvis = {};
            gvis.vertex_buffer_descriptions = &gvbd;
            gvis.num_vertex_buffers         = 1;
            gvis.vertex_attributes          = kGlassAttrs;
            gvis.num_vertex_attributes      = 5;

            SDL_GPUColorTargetDescription gcd = {};
            gcd.format = kHDRFormat;
            gcd.blend_state.enable_blend          = true;
            gcd.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
            gcd.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            gcd.blend_state.color_blend_op        = SDL_GPU_BLENDOP_ADD;
            gcd.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            gcd.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            gcd.blend_state.alpha_blend_op        = SDL_GPU_BLENDOP_ADD;

            SDL_GPUGraphicsPipelineCreateInfo gpci = {};
            gpci.vertex_shader      = ugvs;
            gpci.fragment_shader    = ugps;
            gpci.primitive_type     = SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP;
            gpci.vertex_input_state = gvis;
            gpci.target_info.color_target_descriptions = &gcd;
            gpci.target_info.num_color_targets         = 1;
            g_uiGlassPipe = SDL_CreateGPUGraphicsPipeline(g_dev, &gpci);

            SDL_GPUBufferCreateInfo gbci = {};
            gbci.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
            gbci.size  = kMaxUIGlassPanels * (Uint32)sizeof(UIGlassInstance);
            g_uiGlassInstBuf = SDL_CreateGPUBuffer(g_dev, &gbci);

            SDL_GPUTransferBufferCreateInfo gxci = {};
            gxci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            gxci.size  = kMaxUIGlassPanels * (Uint32)sizeof(UIGlassInstance);
            g_uiGlassInstXfer = SDL_CreateGPUTransferBuffer(g_dev, &gxci);
        }
        if (ugvs) SDL_ReleaseGPUShader(g_dev, ugvs);
        if (ugps) SDL_ReleaseGPUShader(g_dev, ugps);
    }
    if (qvs) SDL_ReleaseGPUShader(g_dev, qvs);
    if (bps) SDL_ReleaseGPUShader(g_dev, bps);
    if (tps) SDL_ReleaseGPUShader(g_dev, tps);
    if (!g_bloomPipe || !g_tonemapPipe) {
        DBGC(0, "[GPU/HDR] Bloom/Tonemap pipeline failed: %s", SDL_GetError());
        return false;
    }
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
    // Validation layers are OFF by default and must stay that way for normal
    // play. D3D12 SDKLayers validates every call and formats a message through
    // vswprintf+malloc on each Submit/AcquireSwapchainTexture: that is a large
    // constant cost per frame (the game felt sluggish) AND the layer itself
    // crashes with 0xC0000005 / access=0xFFFFFFFFFFFFFFFF inside RtlSizeHeap
    // while formatting. Enable explicitly for a single diagnostic session:
    //   set JA2_GPU_DEBUG=1
    const char* envGpuDebug = SDL_getenv("JA2_GPU_DEBUG");
    const bool  fGpuDebug   = (envGpuDebug != NULL && *envGpuDebug != 0 && *envGpuDebug != '0');
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, fGpuDebug);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_VERBOSE_BOOLEAN, fGpuDebug);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_DXIL_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, true);
    if (fGpuDebug) DBGC(0,"[GPU] validation layers ON (JA2_GPU_DEBUG=1) - expect heavy slowdown");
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

    // Default to VSYNC for rock-solid frame pacing without VRR/OLED flicker on high-Hz displays;
    // allow explicit override via JA2_GPU_PRESENT_MODE=MAILBOX or IMMEDIATE.
    SDL_GPUPresentMode targetPresentMode = SDL_GPU_PRESENTMODE_VSYNC;
    const char* pEnvPresent = getenv("JA2_GPU_PRESENT_MODE");
    if (pEnvPresent && _stricmp(pEnvPresent, "IMMEDIATE") == 0 &&
        SDL_WindowSupportsGPUPresentMode(g_dev, g_wnd, SDL_GPU_PRESENTMODE_IMMEDIATE))
    {
        targetPresentMode = SDL_GPU_PRESENTMODE_IMMEDIATE;
    }
    else if (pEnvPresent && _stricmp(pEnvPresent, "MAILBOX") == 0 &&
        SDL_WindowSupportsGPUPresentMode(g_dev, g_wnd, SDL_GPU_PRESENTMODE_MAILBOX))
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

    sci.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    sci.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    sci.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    g_samplerLinearRepeat = SDL_CreateGPUSampler(g_dev, &sci);
    if (!g_samplerLinearRepeat) { DBGC(0,"[GPU] CreateRepeatSampler: %s", SDL_GetError()); GPURendererShutdown(); return false; }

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
        ReleaseHDRTargets();
        if (g_xfer)        { SDL_ReleaseGPUTransferBuffer(g_dev, g_xfer);        g_xfer        = nullptr; }
        if (g_tex)         { SDL_ReleaseGPUTexture(g_dev, g_tex);                g_tex         = nullptr; }
        if (g_backdropTex) { SDL_ReleaseGPUTexture(g_dev, g_backdropTex);        g_backdropTex = nullptr; }
        if (g_sampler)     { SDL_ReleaseGPUSampler(g_dev, g_sampler);            g_sampler     = nullptr; }
        if (g_samplerLinear){SDL_ReleaseGPUSampler(g_dev, g_samplerLinear);      g_samplerLinear = nullptr; }
        if (g_samplerLinearRepeat){SDL_ReleaseGPUSampler(g_dev, g_samplerLinearRepeat); g_samplerLinearRepeat = nullptr; }
        if (g_bloomPipe)     { SDL_ReleaseGPUGraphicsPipeline(g_dev, g_bloomPipe);     g_bloomPipe     = nullptr; }
        if (g_terrainPipe)   { SDL_ReleaseGPUGraphicsPipeline(g_dev, g_terrainPipe);   g_terrainPipe   = nullptr; }
        if (g_grassPipe)     { SDL_ReleaseGPUGraphicsPipeline(g_dev, g_grassPipe);     g_grassPipe     = nullptr; }
        if (g_wall3dPipe)    { SDL_ReleaseGPUGraphicsPipeline(g_dev, g_wall3dPipe);    g_wall3dPipe    = nullptr; }
        if (g_wall3dBuf)     { SDL_ReleaseGPUBuffer(g_dev, g_wall3dBuf);               g_wall3dBuf     = nullptr; }
        if (g_wall3dXfer)    { SDL_ReleaseGPUTransferBuffer(g_dev, g_wall3dXfer);     g_wall3dXfer    = nullptr; }
        if (g_tonemapPipe)   { SDL_ReleaseGPUGraphicsPipeline(g_dev, g_tonemapPipe);   g_tonemapPipe   = nullptr; }
        if (g_uiOverlayPipe)     { SDL_ReleaseGPUGraphicsPipeline(g_dev, g_uiOverlayPipe);     g_uiOverlayPipe     = nullptr; }
        if (g_uiOverlaySwapPipe) { SDL_ReleaseGPUGraphicsPipeline(g_dev, g_uiOverlaySwapPipe); g_uiOverlaySwapPipe = nullptr; }
        if (g_baseFadePipe)  { SDL_ReleaseGPUGraphicsPipeline(g_dev, g_baseFadePipe);  g_baseFadePipe  = nullptr; }
        if (g_uiGlassPipe)   { SDL_ReleaseGPUGraphicsPipeline(g_dev, g_uiGlassPipe);   g_uiGlassPipe   = nullptr; }
        if (g_uiGlassInstXfer){ SDL_ReleaseGPUTransferBuffer(g_dev, g_uiGlassInstXfer); g_uiGlassInstXfer = nullptr; }
        if (g_uiGlassInstBuf) { SDL_ReleaseGPUBuffer(g_dev, g_uiGlassInstBuf);          g_uiGlassInstBuf  = nullptr; }
        if (g_uiBaseSceneXfer){ SDL_ReleaseGPUTransferBuffer(g_dev, g_uiBaseSceneXfer); g_uiBaseSceneXfer = nullptr; }
        if (g_uiBaseSceneTex) { SDL_ReleaseGPUTexture(g_dev, g_uiBaseSceneTex);         g_uiBaseSceneTex  = nullptr; }
        if (g_uiPrevBaseSceneTex) { SDL_ReleaseGPUTexture(g_dev, g_uiPrevBaseSceneTex); g_uiPrevBaseSceneTex = nullptr; }
        if (g_pipe)          { SDL_ReleaseGPUGraphicsPipeline(g_dev, g_pipe);          g_pipe          = nullptr; }
        SDL_DestroyGPUDevice(g_dev); g_dev = nullptr;
    }
    g_wnd  = nullptr;
    g_texW = g_texH = 0;
    g_backdropW = g_backdropH = 0;
    for (auto& kv : g_themedBackdropCache)
    {
        if (kv.second)
            SDL_DestroySurface(kv.second);
    }
    g_themedBackdropCache.clear();
    g_activeThemedBackdropName.clear();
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
    ReleaseHDRTargets();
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
    { 6, 0, SDL_GPU_VERTEXELEMENTFORMAT_UINT,   44  },  // inOutline
};

static bool BuildWorldPipeline()
{
    SDL_GPUShader* vs = MakeShader(g_dev, kWorldVS_DXIL, sizeof(kWorldVS_DXIL),
                                   SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
    SDL_GPUShader* ps = MakeShader(g_dev, kWorldPS_DXIL, sizeof(kWorldPS_DXIL),
                                   SDL_GPU_SHADERSTAGE_FRAGMENT, 4, 2); // 4 texture+sampler pairs (atlas, shade, sunGrid, cloud) + 2 UBOs
    if (!vs || !ps) {
        DBGC(0, "[GPU/World] shader creation failed: %s", SDL_GetError());
        if (vs) SDL_ReleaseGPUShader(g_dev, vs);
        if (ps) SDL_ReleaseGPUShader(g_dev, ps);
        return false;
    }

    SDL_GPUColorTargetDescription cd = {};
    cd.format = kHDRFormat;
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
        ds.compare_op         = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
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
    // Always build the direct/HD-RGBA pipeline so Data-HD overrides work without requiring JA2_GPU_WORLD_DIRECT.
    {
        SDL_GPUShader* dvs = MakeShader(g_dev, kWorldVS_DXIL, sizeof(kWorldVS_DXIL),
                                        SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
        SDL_GPUShader* dps = MakeShader(g_dev, kWorldDirectPS_DXIL, sizeof(kWorldDirectPS_DXIL),
                                        SDL_GPU_SHADERSTAGE_FRAGMENT, 4, 1); // 4 pairs (direct, sunGrid, cloud, normal), 1 UBO (LightConstants)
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

    // ── Procedural Effects (Smoke, Fireball, Shockwave, Sparks, Debris) ──────
    {
        SDL_GPUShader* evs = MakeShader(g_dev, kEffectVS_DXIL, sizeof(kEffectVS_DXIL),
                                        SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
        SDL_GPUShader* eps = MakeShader(g_dev, kEffectPS_DXIL, sizeof(kEffectPS_DXIL),
                                        SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1); // 1 sampler (scene_tex), 1 UBO (EffectPSConstants)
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
            // Effects are transparent/volumetric and all share z=0 in effect_vs.
            // Disabling depth test/write prevents smoke from Z-culling fireballs and sparks.
            epci.depth_stencil_state.enable_depth_test  = false;
            epci.depth_stencil_state.enable_depth_write = false;

            g_effectPipe = SDL_CreateGPUGraphicsPipeline(g_dev, &epci);
            SDL_ReleaseGPUShader(g_dev, evs);
            SDL_ReleaseGPUShader(g_dev, eps);
            if (!g_effectPipe) {
                DBGC(0, "[GPU/World] effect CreatePipeline failed: %s", SDL_GetError());
            }
        }
    }

    // ── 3D Mesh Pipeline (Stage 4) ───────────────────────────────────────────
    {
        SDL_GPUShader* mvs = MakeShader(g_dev, kMesh3DVS_DXIL, sizeof(kMesh3DVS_DXIL),
                                        SDL_GPU_SHADERSTAGE_VERTEX, 0, 2);
        SDL_GPUShader* mps = MakeShader(g_dev, kMesh3DPS_DXIL, sizeof(kMesh3DPS_DXIL),
                                        SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
        if (mvs && mps)
        {
            static const SDL_GPUVertexAttribute kMeshAttrs[] = {
                { 0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,  0 }, // pos
                { 1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, 12 }, // normal
                { 2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, 24 }, // uv
                { 3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 32 }, // color
                { 4, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 48 }, // joints
                { 5, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 64 }, // weights
            };
            SDL_GPUVertexBufferDescription mvbd = {};
            mvbd.slot       = 0;
            mvbd.pitch      = (Uint32)sizeof(GPUMeshVertex);
            mvbd.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;

            SDL_GPUVertexInputState mvis = {};
            mvis.vertex_buffer_descriptions = &mvbd;
            mvis.num_vertex_buffers         = 1;
            mvis.vertex_attributes          = kMeshAttrs;
            mvis.num_vertex_attributes      = 6;

            SDL_GPUGraphicsPipelineCreateInfo mpci = pci;
            mpci.vertex_shader              = mvs;
            mpci.fragment_shader            = mps;
            mpci.vertex_input_state         = mvis;
            mpci.primitive_type             = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
            mpci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_BACK;
            mpci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
            if (g_worldDepthEnabled)
            {
                mpci.depth_stencil_state.enable_depth_test  = true;
                mpci.depth_stencil_state.enable_depth_write = true;
                mpci.depth_stencil_state.compare_op         = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
            }

            g_mesh3DPipe = SDL_CreateGPUGraphicsPipeline(g_dev, &mpci);
            if (!g_mesh3DPipe) {
                DBGC(0, "[GPU/3D] CreatePipeline failed: %s", SDL_GetError());
            }
        }
        if (mvs) SDL_ReleaseGPUShader(g_dev, mvs);
        if (mps) SDL_ReleaseGPUShader(g_dev, mps);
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
        if (g_sunGridXfer)     { SDL_ReleaseGPUTransferBuffer(g_dev, g_sunGridXfer);     g_sunGridXfer     = nullptr; }
        if (g_sunGridTex)      { SDL_ReleaseGPUTexture(g_dev, g_sunGridTex);            g_sunGridTex      = nullptr; }
        if (g_cloudTex)        { SDL_ReleaseGPUTexture(g_dev, g_cloudTex);              g_cloudTex        = nullptr; }
        if (g_worldDepthTex)   { SDL_ReleaseGPUTexture(g_dev, g_worldDepthTex);         g_worldDepthTex   = nullptr; g_worldDepthW = 0; g_worldDepthH = 0; }
        if (g_worldPipeDirect) { SDL_ReleaseGPUGraphicsPipeline(g_dev, g_worldPipeDirect); g_worldPipeDirect = nullptr; }
        if (g_worldPipe)       { SDL_ReleaseGPUGraphicsPipeline(g_dev, g_worldPipe);    g_worldPipe       = nullptr; }
        if (g_effectPipe)      { SDL_ReleaseGPUGraphicsPipeline(g_dev, g_effectPipe);     g_effectPipe      = nullptr; }
        if (g_effectInstBuf)   { SDL_ReleaseGPUBuffer(g_dev, g_effectInstBuf);           g_effectInstBuf   = nullptr; }
        if (g_effectInstXfer)  { SDL_ReleaseGPUTransferBuffer(g_dev, g_effectInstXfer);  g_effectInstXfer  = nullptr; }
        if (g_mesh3DPipe)      { SDL_ReleaseGPUGraphicsPipeline(g_dev, g_mesh3DPipe);     g_mesh3DPipe      = nullptr; }
        if (g_defaultWhiteTex) { SDL_ReleaseGPUTexture(g_dev, g_defaultWhiteTex);          g_defaultWhiteTex = nullptr; }
        for (auto& kv : g_texCache)
        {
            if (kv.second) SDL_ReleaseGPUTexture(g_dev, kv.second);
        }
        g_texCache.clear();
        for (auto& kv : g_meshResources)
        {
            if (kv.second.vb) SDL_ReleaseGPUBuffer(g_dev, kv.second.vb);
            if (kv.second.ib) SDL_ReleaseGPUBuffer(g_dev, kv.second.ib);
            if (kv.second.ownsTex && kv.second.tex) SDL_ReleaseGPUTexture(g_dev, kv.second.tex);
        }
        g_meshResources.clear();
        g_debrisMesh = 0;
        g_grenadeMesh = 0;
        g_rocketMesh = 0;
        ResetCharacterRigHandles();
        g_propBarrelMesh = 0;
        g_propCrateMesh = 0;
        g_propLampMesh = 0;
    }
    g_worldReady       = false;
    g_worldPaletteRows = 0;
    s_freePaletteSlots.clear();
    g_worldBatches.clear();
    g_worldInstances.clear();
    g_gpuEffects.clear();
    g_mesh3DDraws.clear();
    s_PaletteSlotByHandle.clear();
    s_ShadeTableSlots.clear();
}

// Generates a 512x512 seamless toroidal RGBA8 atmospheric cloud shadow field:
// R = broad wind-elongated optical density (wide sunlit clearings + huge natural cloud silhouettes)
// G = faint high-altitude cirrus veil waves (aerial perspective)
// B = smooth optical core depth inside thick cloud fronts (no harsh speckling)
// A = soft low-frequency rim variation for ultra-wide solar penumbras (0.53 deg sun disc)
static void BuildSeamlessCloudDeck(std::vector<UINT8>& outRGBA, Uint32 size)
{
    auto hashU32 = [](UINT32 x) -> UINT32 {
        x ^= x >> 16;
        x *= 0x7feb352du;
        x ^= x >> 15;
        x *= 0x846ca68bu;
        x ^= x >> 16;
        return x;
    };
    auto rand01 = [&](UINT32 idx, UINT32 salt) -> float {
        return (float)(hashU32(idx * 2654435761u ^ salt) & 0xFFFFFFu) / 16777216.0f;
    };
    auto wrap01 = [](float v) -> float {
        v = fmodf(v, 1.0f);
        return (v < 0.0f) ? (v + 1.0f) : v;
    };
    auto smooth01 = [](float e0, float e1, float x) -> float {
        float t = (x - e0) / (e1 - e0);
        if (t < 0.0f) t = 0.0f; else if (t > 1.0f) t = 1.0f;
        return t * t * (3.0f - 2.0f * t);
    };
    auto gradDot = [&](int gx, int gy, int px, int py, float dx, float dy, UINT32 seed) -> float {
        int wx = gx % px; if (wx < 0) wx += px;
        int wy = gy % py; if (wy < 0) wy += py;
        UINT32 h = hashU32((UINT32)wx * 73856093u ^ (UINT32)wy * 19349663u ^ seed);
        float ang = (float)(h & 0xFFFFu) * (6.2831853f / 65536.0f);
        return cosf(ang) * dx + sinf(ang) * dy;
    };
    auto perlinPeriodicAniso = [&](float u, float v, int px, int py, UINT32 seed) -> float {
        float x = u * (float)px;
        float y = v * (float)py;
        int ix = (int)floorf(x);
        int iy = (int)floorf(y);
        float fx = x - (float)ix;
        float fy = y - (float)iy;
        auto fade = [](float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); };
        float ux = fade(fx);
        float uy = fade(fy);
        float n00 = gradDot(ix,     iy,     px, py, fx,        fy,        seed);
        float n10 = gradDot(ix + 1, iy,     px, py, fx - 1.0f, fy,        seed);
        float n01 = gradDot(ix,     iy + 1, px, py, fx,        fy - 1.0f, seed);
        float n11 = gradDot(ix + 1, iy + 1, px, py, fx - 1.0f, fy - 1.0f, seed);
        float nx0 = n00 + (n10 - n00) * ux;
        float nx1 = n01 + (n11 - n01) * ux;
        return (nx0 + (nx1 - nx0) * uy) * 0.7071f + 0.5f;
    };
    auto fbmAniso = [&](float u, float v, int basePx, int basePy, int octaves, float gain, UINT32 seed) -> float {
        float sum = 0.0f, amp = 0.5f, norm = 0.0f;
        int px = basePx;
        int py = basePy;
        for (int o = 0; o < octaves; ++o) {
            sum  += amp * perlinPeriodicAniso(u, v, px, py, seed + (UINT32)o * 1013u);
            norm += amp;
            amp  *= gain;
            px   *= 2;
            py   *= 2;
        }
        return sum / norm;
    };

    auto billowAniso = [&](float u, float v, int basePx, int basePy, int octaves, float gain, UINT32 seed) -> float {
        float sum = 0.0f, amp = 0.5f, norm = 0.0f;
        int px = basePx;
        int py = basePy;
        for (int o = 0; o < octaves; ++o) {
            float n = perlinPeriodicAniso(u, v, px, py, seed + (UINT32)o * 1361u);
            float billow = 1.0f - fabsf(2.0f * n - 1.0f);
            sum  += amp * billow;
            norm += amp;
            amp  *= gain;
            px   *= 2;
            py   *= 2;
        }
        return sum / norm;
    };

    const size_t pxCount = (size_t)size * (size_t)size;
    std::vector<float> bufL0(pxCount), bufH0(pxCount), bufC0(pxCount), bufE0(pxCount);
    std::vector<float> bufL1(pxCount), bufH1(pxCount), bufC1(pxCount), bufE1(pxCount);
    const float invSize = 1.0f / (float)size;

    for (Uint32 y = 0; y < size; ++y) {
        const float v = ((float)y + 0.5f) * invSize;
        for (Uint32 x = 0; x < size; ++x) {
            const float u = ((float)x + 0.5f) * invSize;

            // Two-stage domain warp: macro air-stream bend + medium turbulent shear (eliminates circular blobs)
            float wx1 = (fbmAniso(u, v, 2, 2, 3, 0.52f, 1201u) - 0.5f) * 0.240f;
            float wy1 = (fbmAniso(u, v, 2, 2, 3, 0.52f, 2417u) - 0.5f) * 0.200f;
            float wu1 = wrap01(u + wx1);
            float wv1 = wrap01(v + wy1);

            float wx2 = (fbmAniso(wu1, wv1, 4, 4, 3, 0.50f, 3571u) - 0.5f) * 0.095f;
            float wy2 = (fbmAniso(wu1, wv1, 4, 4, 3, 0.50f, 4729u) - 0.5f) * 0.095f;
            float wu  = wrap01(wu1 + wx2);
            float wv  = wrap01(wv1 + wy2);

            // Multi-octave cumulus density: broad frontal FBM + billow puffs
            float macroFbm    = fbmAniso(wu, wv, 2, 2, 5, 0.52f, 6143u);
            float billowPuffs = billowAniso(wu, wv, 3, 3, 4, 0.50f, 7019u);
            float combined    = macroFbm * 0.62f + billowPuffs * 0.38f;
            float lowDensity  = smooth01(0.26f, 0.76f, combined);

            // Internal optical core depth with turbulent thickness variation
            float detailTurb = fbmAniso(wu, wv, 5, 5, 3, 0.52f, 8231u);
            float coreVal    = smooth01(0.32f, 0.86f, lowDensity) * (0.50f + 0.50f * detailTurb);
            if (coreVal > 1.0f) coreVal = 1.0f;

            // Wind-sheared high-altitude cirrus filaments
            float hwx = (fbmAniso(u, v, 2, 3, 3, 0.48f, 7507u) - 0.5f) * 0.180f;
            float hwy = (fbmAniso(u, v, 2, 3, 3, 0.48f, 8861u) - 0.5f) * 0.140f;
            float hu  = wrap01(u + hwx);
            float hv  = wrap01(v + hwy);
            float cirrusStreaks = fbmAniso(hu, hv, 2, 7, 4, 0.50f, 9431u);
            float highVal       = smooth01(0.36f, 0.78f, cirrusStreaks);

            // High-frequency 5-octave edge turbulence for ragged, organic shadow rims
            float edgeVal = fbmAniso(wu, wv, 6, 6, 5, 0.54f, 11317u);

            size_t idx = (size_t)y * size + x;
            bufL0[idx] = lowDensity;
            bufH0[idx] = highVal;
            bufC0[idx] = coreVal;
            bufE0[idx] = edgeVal;
        }
    }

    // Light 3x3 toroidal anti-aliasing keeps ragged fractal edges crisp without smearing into circles
    for (Uint32 y = 0; y < size; ++y) {
        const Uint32 ym = (y + size - 1u) % size;
        const Uint32 yp = (y + 1u) % size;
        for (Uint32 x = 0; x < size; ++x) {
            const Uint32 xm = (x + size - 1u) % size;
            const Uint32 xp = (x + 1u) % size;
            const size_t i00 = (size_t)ym * size + xm, i10 = (size_t)ym * size + x, i20 = (size_t)ym * size + xp;
            const size_t i01 = (size_t)y  * size + xm, i11 = (size_t)y  * size + x, i21 = (size_t)y  * size + xp;
            const size_t i02 = (size_t)yp * size + xm, i12 = (size_t)yp * size + x, i22 = (size_t)yp * size + xp;
            auto filter3 = [&](const std::vector<float>& src) -> float {
                return (src[i00] + 2.0f * src[i10] + src[i20] +
                        2.0f * src[i01] + 4.0f * src[i11] + 2.0f * src[i21] +
                        src[i02] + 2.0f * src[i12] + src[i22]) * (1.0f / 16.0f);
            };
            const size_t idx = (size_t)y * size + x;
            bufL1[idx] = filter3(bufL0);
            bufH1[idx] = filter3(bufH0);
            bufC1[idx] = filter3(bufC0);
            bufE1[idx] = filter3(bufE0);
        }
    }

    outRGBA.resize(pxCount * 4u);
    for (size_t i = 0; i < pxCount; ++i) {
        auto quant = [](float v) -> UINT8 {
            int q = (int)(v * 255.0f + 0.5f);
            if (q < 0) q = 0; else if (q > 255) q = 255;
            return (UINT8)q;
        };
        outRGBA[i * 4u + 0] = quant(bufL1[i]);
        outRGBA[i * 4u + 1] = quant(bufH1[i]);
        outRGBA[i * 4u + 2] = quant(bufC1[i]);
        outRGBA[i * 4u + 3] = quant(bufE1[i]);
    }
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

    // Create 512x512 seamless cloud deck texture once at world init
    {
        constexpr Uint32 kCloudSize = 512;
        std::vector<UINT8> cloudRGBA;
        BuildSeamlessCloudDeck(cloudRGBA, kCloudSize);

        SDL_GPUTextureCreateInfo cci = {};
        cci.type                 = SDL_GPU_TEXTURETYPE_2D;
        cci.format               = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        cci.usage                = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        cci.width                = kCloudSize;
        cci.height               = kCloudSize;
        cci.layer_count_or_depth = 1;
        cci.num_levels           = 1;
        g_cloudTex = SDL_CreateGPUTexture(g_dev, &cci);

        SDL_GPUTransferBufferCreateInfo cxi = {};
        cxi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        cxi.size  = (Uint32)cloudRGBA.size();
        SDL_GPUTransferBuffer* cxfer = SDL_CreateGPUTransferBuffer(g_dev, &cxi);
        if (g_cloudTex && cxfer) {
            void* cm = SDL_MapGPUTransferBuffer(g_dev, cxfer, false);
            if (cm) {
                memcpy(cm, cloudRGBA.data(), cloudRGBA.size());
                SDL_UnmapGPUTransferBuffer(g_dev, cxfer);
                SDL_GPUCommandBuffer* ccmd = SDL_AcquireGPUCommandBuffer(g_dev);
                if (ccmd) {
                    SDL_GPUCopyPass* ccp = SDL_BeginGPUCopyPass(ccmd);
                    SDL_GPUTextureTransferInfo csrc = {};
                    csrc.transfer_buffer = cxfer;
                    csrc.pixels_per_row  = kCloudSize;
                    csrc.rows_per_layer  = kCloudSize;
                    SDL_GPUTextureRegion cdst = {};
                    cdst.texture = g_cloudTex;
                    cdst.w = kCloudSize;
                    cdst.h = kCloudSize;
                    cdst.d = 1;
                    SDL_UploadToGPUTexture(ccp, &csrc, &cdst, false);
                    SDL_EndGPUCopyPass(ccp);
                    SDL_SubmitGPUCommandBuffer(ccmd);
                    SDL_WaitForGPUIdle(g_dev);
                }
            }
            SDL_ReleaseGPUTransferBuffer(g_dev, cxfer);
        }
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
    g_mesh3DDraws.clear();
    g_worldLogged  = false;
}

GPUMeshHandle GPURendererCreateMesh(const GPUMeshVertex* pVerts, uint32_t vertCount,
                                    const uint16_t* pIndices, uint32_t indexCount)
{
    if (!g_dev || !pVerts || vertCount == 0 || !pIndices || indexCount == 0)
        return 0;

    const Uint32 vbSize = vertCount * (Uint32)sizeof(GPUMeshVertex);
    const Uint32 ibSize = indexCount * (Uint32)sizeof(uint16_t);

    SDL_GPUBufferCreateInfo vbci = {};
    vbci.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
    vbci.size  = vbSize;
    SDL_GPUBuffer* vb = SDL_CreateGPUBuffer(g_dev, &vbci);

    SDL_GPUBufferCreateInfo ibci = {};
    ibci.usage = SDL_GPU_BUFFERUSAGE_INDEX;
    ibci.size  = ibSize;
    SDL_GPUBuffer* ib = SDL_CreateGPUBuffer(g_dev, &ibci);

    SDL_GPUTransferBufferCreateInfo tbci = {};
    tbci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    tbci.size  = vbSize + ibSize;
    SDL_GPUTransferBuffer* xfer = SDL_CreateGPUTransferBuffer(g_dev, &tbci);

    if (!vb || !ib || !xfer)
    {
        if (vb) SDL_ReleaseGPUBuffer(g_dev, vb);
        if (ib) SDL_ReleaseGPUBuffer(g_dev, ib);
        if (xfer) SDL_ReleaseGPUTransferBuffer(g_dev, xfer);
        return 0;
    }

    void* mapped = SDL_MapGPUTransferBuffer(g_dev, xfer, false);
    if (mapped)
    {
        memcpy(mapped, pVerts, vbSize);
        memcpy((uint8_t*)mapped + vbSize, pIndices, ibSize);
        SDL_UnmapGPUTransferBuffer(g_dev, xfer);
    }

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(g_dev);
    if (cmd)
    {
        SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
        if (cp)
        {
            SDL_GPUTransferBufferLocation srcV = { xfer, 0 };
            SDL_GPUBufferRegion dstV = { vb, 0, vbSize };
            SDL_UploadToGPUBuffer(cp, &srcV, &dstV, false);

            SDL_GPUTransferBufferLocation srcI = { xfer, vbSize };
            SDL_GPUBufferRegion dstI = { ib, 0, ibSize };
            SDL_UploadToGPUBuffer(cp, &srcI, &dstI, false);
            SDL_EndGPUCopyPass(cp);
        }
        SDL_SubmitGPUCommandBuffer(cmd);
    }
    SDL_ReleaseGPUTransferBuffer(g_dev, xfer);

    GPUMeshHandle handle = g_nextMeshHandle++;
    if (g_nextMeshHandle == 0) g_nextMeshHandle = 1;
    g_meshResources[handle] = { vb, ib, indexCount, nullptr, false };
    return handle;
}

static SDL_GPUTexture* CreateGPUTextureRGBA8(const uint8_t* rgba, uint32_t w, uint32_t h)
{
    if (!g_dev || !rgba || w == 0 || h == 0)
        return nullptr;

    SDL_GPUTextureCreateInfo tci = {};
    tci.type                 = SDL_GPU_TEXTURETYPE_2D;
    tci.format               = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    tci.usage                = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    tci.width                = w;
    tci.height               = h;
    tci.layer_count_or_depth = 1;
    tci.num_levels           = 1;
    SDL_GPUTexture* tex = SDL_CreateGPUTexture(g_dev, &tci);
    if (!tex) return nullptr;

    const Uint32 sz = w * h * 4;
    SDL_GPUTransferBufferCreateInfo tbi = { SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, sz, 0 };
    SDL_GPUTransferBuffer* xfer = SDL_CreateGPUTransferBuffer(g_dev, &tbi);
    if (!xfer)
    {
        SDL_ReleaseGPUTexture(g_dev, tex);
        return nullptr;
    }
    void* mapped = SDL_MapGPUTransferBuffer(g_dev, xfer, false);
    if (mapped)
    {
        memcpy(mapped, rgba, sz);
        SDL_UnmapGPUTransferBuffer(g_dev, xfer);
    }
    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(g_dev);
    if (cmd)
    {
        SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
        if (cp)
        {
            SDL_GPUTextureTransferInfo src = {};
            src.transfer_buffer = xfer;
            src.pixels_per_row  = w;
            src.rows_per_layer  = h;
            SDL_GPUTextureRegion dst = {};
            dst.texture = tex;
            dst.w       = w;
            dst.h       = h;
            dst.d       = 1;
            SDL_UploadToGPUTexture(cp, &src, &dst, false);
            SDL_EndGPUCopyPass(cp);
        }
        SDL_SubmitGPUCommandBuffer(cmd);
    }
    SDL_ReleaseGPUTransferBuffer(g_dev, xfer);
    return tex;
}

static SDL_GPUTexture* EnsureDefaultWhiteTex()
{
    if (!g_defaultWhiteTex && g_dev)
    {
        const uint8_t white[4] = { 255, 255, 255, 255 };
        g_defaultWhiteTex = CreateGPUTextureRGBA8(white, 1, 1);
    }
    return g_defaultWhiteTex;
}

GPUMeshHandle GPURendererCreateMeshEx(const GPUMeshVertex* pVerts, uint32_t vertCount,
                                      const uint16_t* pIndices, uint32_t indexCount,
                                      const uint8_t* pTextureRGBA, uint32_t texW, uint32_t texH)
{
    GPUMeshHandle h = GPURendererCreateMesh(pVerts, vertCount, pIndices, indexCount);
    if (h != 0 && pTextureRGBA && texW > 0 && texH > 0)
    {
        SDL_GPUTexture* tex = CreateGPUTextureRGBA8(pTextureRGBA, texW, texH);
        if (tex)
        {
            g_meshResources[h].tex = tex;
            g_meshResources[h].ownsTex = true;
        }
    }
    return h;
}

GPUMeshHandle GPURendererLoadOBJMesh(const char* pFilePath,
                                     float defaultR, float defaultG, float defaultB, float defaultA)
{
    if (!pFilePath || !pFilePath[0])
        return 0;

    FILE* fp = fopen(pFilePath, "rb");
    if (!fp)
        return 0;

    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > 32 * 1024 * 1024)
    {
        fclose(fp);
        return 0;
    }

    std::string text((size_t)sz, '\0');
    if (fread(&text[0], 1, (size_t)sz, fp) != (size_t)sz)
    {
        fclose(fp);
        return 0;
    }
    fclose(fp);

    struct V3 { float x, y, z; };
    struct V2 { float u, v; };
    std::vector<V3> positions;
    std::vector<V3> normals;
    std::vector<V2> uvs;
    std::vector<GPUMeshVertex> verts;
    std::vector<uint16_t> indices;

    auto parseFaceVert = [&](const std::string& tok) -> uint16_t {
        int vi = 0, ti = 0, ni = 0;
        size_t s1 = tok.find('/');
        if (s1 == std::string::npos)
        {
            vi = atoi(tok.c_str());
        }
        else
        {
            vi = atoi(tok.substr(0, s1).c_str());
            size_t s2 = tok.find('/', s1 + 1);
            if (s2 == std::string::npos)
            {
                ti = atoi(tok.substr(s1 + 1).c_str());
            }
            else
            {
                if (s2 > s1 + 1) ti = atoi(tok.substr(s1 + 1, s2 - s1 - 1).c_str());
                ni = atoi(tok.substr(s2 + 1).c_str());
            }
        }
        auto fixIdx = [](int idx, int n) -> int {
            if (idx > 0) return idx - 1;
            if (idx < 0) return n + idx;
            return -1;
        };
        int pIdx = fixIdx(vi, (int)positions.size());
        int tIdx = fixIdx(ti, (int)uvs.size());
        int nIdx = fixIdx(ni, (int)normals.size());

        GPUMeshVertex v = {};
        if (pIdx >= 0 && pIdx < (int)positions.size()) { v.x = positions[pIdx].x; v.y = positions[pIdx].y; v.z = positions[pIdx].z; }
        if (nIdx >= 0 && nIdx < (int)normals.size())   { v.nx = normals[nIdx].x;  v.ny = normals[nIdx].y;  v.nz = normals[nIdx].z; }
        else { v.ny = 1.0f; }
        if (tIdx >= 0 && tIdx < (int)uvs.size())       { v.u = uvs[tIdx].u;       v.v = uvs[tIdx].v; }
        v.r = defaultR; v.g = defaultG; v.b = defaultB; v.a = defaultA;

        if (verts.size() >= 65534) return 0;
        uint16_t outIdx = (uint16_t)verts.size();
        verts.push_back(v);
        return outIdx;
    };

    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line))
    {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ls(line);
        std::string cmd;
        ls >> cmd;
        if (cmd == "v")
        {
            V3 p = {};
            ls >> p.x >> p.y >> p.z;
            positions.push_back(p);
        }
        else if (cmd == "vn")
        {
            V3 n = {};
            ls >> n.x >> n.y >> n.z;
            normals.push_back(n);
        }
        else if (cmd == "vt")
        {
            V2 t = {};
            ls >> t.u >> t.v;
            uvs.push_back(t);
        }
        else if (cmd == "f")
        {
            std::vector<uint16_t> poly;
            std::string tok;
            while (ls >> tok)
            {
                poly.push_back(parseFaceVert(tok));
            }
            for (size_t k = 1; k + 1 < poly.size(); ++k)
            {
                indices.push_back(poly[0]);
                indices.push_back(poly[k]);
                indices.push_back(poly[k + 1]);
            }
        }
    }

    if (verts.empty() || indices.empty())
        return 0;

    // Optional texture lookup: <name>.png alongside <name>.obj
    std::string pngPath(pFilePath);
    size_t dot = pngPath.find_last_of('.');
    if (dot != std::string::npos) pngPath.replace(dot, std::string::npos, ".png");
    else pngPath += ".png";
    int tw = 0, th = 0, tc = 0;
    uint8_t* pixels = stbi_load(pngPath.c_str(), &tw, &th, &tc, 4);
    GPUMeshHandle h = GPURendererCreateMeshEx(verts.data(), (uint32_t)verts.size(), indices.data(), (uint32_t)indices.size(),
                                              pixels, (uint32_t)tw, (uint32_t)th);
    if (pixels) stbi_image_free(pixels);
    return h;
}

GPUMeshHandle GPURendererLoadGLTFMesh(const char* pFilePath,
                                      float defaultR, float defaultG, float defaultB, float defaultA)
{
    if (!pFilePath || !pFilePath[0])
        return 0;

    cgltf_options opts = {};
    cgltf_data* data = nullptr;
    if (cgltf_parse_file(&opts, pFilePath, &data) != cgltf_result_success)
        return 0;

    if (cgltf_load_buffers(&opts, data, pFilePath) != cgltf_result_success)
    {
        cgltf_free(data);
        return 0;
    }

    std::vector<GPUMeshVertex> verts;
    std::vector<uint16_t> indices;
    uint8_t* texPixels = nullptr;
    int texW = 0, texH = 0, texC = 0;

    // Extract first baseColor texture if present (embedded bufferView or external URI)
    for (cgltf_size m = 0; m < data->materials_count && !texPixels; ++m)
    {
        const cgltf_material& mat = data->materials[m];
        if (!mat.has_pbr_metallic_roughness) continue;
        const cgltf_texture* tex = mat.pbr_metallic_roughness.base_color_texture.texture;
        if (!tex || !tex->image) continue;
        const cgltf_image* img = tex->image;
        if (img->buffer_view && img->buffer_view->buffer && img->buffer_view->buffer->data)
        {
            const uint8_t* buf = (const uint8_t*)img->buffer_view->buffer->data + img->buffer_view->offset;
            texPixels = stbi_load_from_memory(buf, (int)img->buffer_view->size, &texW, &texH, &texC, 4);
        }
        else if (img->uri)
        {
            std::string dir(pFilePath);
            size_t sl = dir.find_last_of("/\\");
            std::string full = (sl != std::string::npos) ? (dir.substr(0, sl + 1) + img->uri) : img->uri;
            texPixels = stbi_load(full.c_str(), &texW, &texH, &texC, 4);
        }
    }

    for (cgltf_size mi = 0; mi < data->meshes_count; ++mi)
    {
        const cgltf_mesh& mesh = data->meshes[mi];
        for (cgltf_size pi = 0; pi < mesh.primitives_count; ++pi)
        {
            const cgltf_primitive& prim = mesh.primitives[pi];
            if (prim.type != cgltf_primitive_type_triangles) continue;

            const cgltf_accessor* accPos    = nullptr;
            const cgltf_accessor* accNorm   = nullptr;
            const cgltf_accessor* accUV     = nullptr;
            const cgltf_accessor* accCol    = nullptr;
            const cgltf_accessor* accJoints = nullptr;
            const cgltf_accessor* accWeights= nullptr;

            for (cgltf_size ai = 0; ai < prim.attributes_count; ++ai)
            {
                const cgltf_attribute& attr = prim.attributes[ai];
                switch (attr.type)
                {
                    case cgltf_attribute_type_position: accPos = attr.data; break;
                    case cgltf_attribute_type_normal:   accNorm = attr.data; break;
                    case cgltf_attribute_type_texcoord: if (attr.index == 0) accUV = attr.data; break;
                    case cgltf_attribute_type_color:    if (attr.index == 0) accCol = attr.data; break;
                    case cgltf_attribute_type_joints:   if (attr.index == 0) accJoints = attr.data; break;
                    case cgltf_attribute_type_weights:  if (attr.index == 0) accWeights = attr.data; break;
                    default: break;
                }
            }
            if (!accPos || verts.size() + accPos->count >= 65530) continue;

            const uint16_t baseVert = (uint16_t)verts.size();
            for (cgltf_size vi = 0; vi < accPos->count; ++vi)
            {
                GPUMeshVertex gv = {};
                float p[3] = {0,0,0}, n[3] = {0,1,0}, uv[2] = {0,0}, col[4] = {defaultR, defaultG, defaultB, defaultA};
                cgltf_accessor_read_float(accPos, vi, p, 3);
                if (accNorm) cgltf_accessor_read_float(accNorm, vi, n, 3);
                if (accUV)   cgltf_accessor_read_float(accUV, vi, uv, 2);
                if (accCol)  cgltf_accessor_read_float(accCol, vi, col, 4);
                gv.x = p[0]; gv.y = p[1]; gv.z = p[2];
                gv.nx = n[0]; gv.ny = n[1]; gv.nz = n[2];
                gv.u = uv[0]; gv.v = uv[1];
                gv.r = col[0]; gv.g = col[1]; gv.b = col[2]; gv.a = col[3];
                if (accJoints && accWeights)
                {
                    cgltf_uint j[4] = {0,0,0,0};
                    float w[4] = {1,0,0,0};
                    cgltf_accessor_read_uint(accJoints, vi, j, 4);
                    cgltf_accessor_read_float(accWeights, vi, w, 4);
                    for (int k = 0; k < 4; ++k) { gv.joints[k] = (float)j[k]; gv.weights[k] = w[k]; }
                }
                verts.push_back(gv);
            }

            if (prim.indices)
            {
                for (cgltf_size ii = 0; ii < prim.indices->count; ++ii)
                {
                    indices.push_back(baseVert + (uint16_t)cgltf_accessor_read_index(prim.indices, ii));
                }
            }
            else
            {
                for (cgltf_size vi = 0; vi < accPos->count; ++vi)
                    indices.push_back(baseVert + (uint16_t)vi);
            }
        }
    }

    cgltf_free(data);
    GPUMeshHandle h = 0;
    if (!verts.empty() && !indices.empty())
    {
        h = GPURendererCreateMeshEx(verts.data(), (uint32_t)verts.size(), indices.data(), (uint32_t)indices.size(),
                                    texPixels, (uint32_t)texW, (uint32_t)texH);
    }
    if (texPixels) stbi_image_free(texPixels);
    return h;
}

GPUMeshHandle GPURendererGetDebrisMesh()
{
    if (g_debrisMesh != 0 && g_meshResources.find(g_debrisMesh) != g_meshResources.end())
        return g_debrisMesh;

    // Faceted 3D brick/chunk mesh (flat-shaded per face for crisp tumbling highlights)
    struct Face { float p[4][3]; float n[3]; };
    const float hx = 0.95f, hy = 0.55f, hz = 0.65f;
    const Face faces[6] = {
        { {{-hx,-hy, hz}, { hx,-hy, hz}, { hx, hy, hz}, {-hx, hy, hz}}, { 0, 0, 1} },
        { {{ hx,-hy,-hz}, {-hx,-hy,-hz}, {-hx, hy,-hz}, { hx, hy,-hz}}, { 0, 0,-1} },
        { {{-hx, hy, hz}, { hx, hy, hz}, { hx, hy,-hz}, {-hx, hy,-hz}}, { 0, 1, 0} },
        { {{-hx,-hy,-hz}, { hx,-hy,-hz}, { hx,-hy, hz}, {-hx,-hy, hz}}, { 0,-1, 0} },
        { {{ hx,-hy, hz}, { hx,-hy,-hz}, { hx, hy,-hz}, { hx, hy, hz}}, { 1, 0, 0} },
        { {{-hx,-hy,-hz}, {-hx,-hy, hz}, {-hx, hy, hz}, {-hx, hy,-hz}}, {-1, 0, 0} },
    };

    std::vector<GPUMeshVertex> verts;
    std::vector<uint16_t> indices;
    verts.reserve(24);
    indices.reserve(36);
    for (int f = 0; f < 6; ++f)
    {
        uint16_t base = (uint16_t)verts.size();
        for (int c = 0; c < 4; ++c)
        {
            GPUMeshVertex v = {};
            v.x = faces[f].p[c][0]; v.y = faces[f].p[c][1]; v.z = faces[f].p[c][2];
            v.nx = faces[f].n[0];   v.ny = faces[f].n[1];   v.nz = faces[f].n[2];
            v.u = (c == 1 || c == 2) ? 1.0f : 0.0f;
            v.v = (c >= 2) ? 1.0f : 0.0f;
            v.r = 1.0f; v.g = 1.0f; v.b = 1.0f; v.a = 1.0f;
            verts.push_back(v);
        }
        indices.push_back(base + 0); indices.push_back(base + 1); indices.push_back(base + 2);
        indices.push_back(base + 0); indices.push_back(base + 2); indices.push_back(base + 3);
    }

    g_debrisMesh = GPURendererCreateMesh(verts.data(), (uint32_t)verts.size(), indices.data(), (uint32_t)indices.size());
    return g_debrisMesh;
}

void WorldRenderBridgePushDebrisMesh(float worldScreenX, float worldScreenY, float yawRad, float scale, float depthNDC, uint8_t ubMaterial, float alpha)
{
    GPUMeshHandle hMesh = GPURendererGetDebrisMesh();
    if (!hMesh) return;

    float r = 0.32f, g = 0.16f, b = 0.11f; // brick
    switch (ubMaterial)
    {
        case 1: r = 0.26f; g = 0.17f; b = 0.10f; break; // wood
        case 2: r = 0.28f; g = 0.30f; b = 0.33f; break; // metal
        case 3: r = 0.18f; g = 0.19f; b = 0.21f; break; // roof slate
        case 4: r = 0.20f; g = 0.15f; b = 0.10f; break; // earth/dirt
        default: break;
    }
    GPURendererPushMesh(hMesh, worldScreenX, worldScreenY, yawRad, scale, depthNDC, r, g, b, alpha);
}

static void AppendMeshBox(std::vector<GPUMeshVertex>& verts, std::vector<uint16_t>& indices,
                          float cx, float cy, float cz, float hx, float hy, float hz,
                          float r, float g, float b)
{
    struct Face { float p[4][3]; float n[3]; };
    const Face faces[6] = {
        { {{cx-hx,cy-hy,cz+hz}, {cx+hx,cy-hy,cz+hz}, {cx+hx,cy+hy,cz+hz}, {cx-hx,cy+hy,cz+hz}}, { 0, 0, 1} },
        { {{cx+hx,cy-hy,cz-hz}, {cx-hx,cy-hy,cz-hz}, {cx-hx,cy+hy,cz-hz}, {cx+hx,cy+hy,cz-hz}}, { 0, 0,-1} },
        { {{cx-hx,cy+hy,cz+hz}, {cx+hx,cy+hy,cz+hz}, {cx+hx,cy+hy,cz-hz}, {cx-hx,cy+hy,cz-hz}}, { 0, 1, 0} },
        { {{cx-hx,cy-hy,cz-hz}, {cx+hx,cy-hy,cz-hz}, {cx+hx,cy-hy,cz+hz}, {cx-hx,cy-hy,cz+hz}}, { 0,-1, 0} },
        { {{cx+hx,cy-hy,cz+hz}, {cx+hx,cy-hy,cz-hz}, {cx+hx,cy+hy,cz-hz}, {cx+hx,cy+hy,cz+hz}}, { 1, 0, 0} },
        { {{cx-hx,cy-hy,cz-hz}, {cx-hx,cy-hy,cz+hz}, {cx-hx,cy+hy,cz+hz}, {cx-hx,cy+hy,cz-hz}}, {-1, 0, 0} },
    };
    for (int f = 0; f < 6; ++f)
    {
        uint16_t base = (uint16_t)verts.size();
        for (int c = 0; c < 4; ++c)
        {
            GPUMeshVertex v = {};
            v.x = faces[f].p[c][0]; v.y = faces[f].p[c][1]; v.z = faces[f].p[c][2];
            v.nx = faces[f].n[0];   v.ny = faces[f].n[1];   v.nz = faces[f].n[2];
            v.u = (c == 1 || c == 2) ? 1.0f : 0.0f;
            v.v = (c >= 2) ? 1.0f : 0.0f;
            v.r = r; v.g = g; v.b = b; v.a = 1.0f;
            verts.push_back(v);
        }
        indices.push_back(base + 0); indices.push_back(base + 1); indices.push_back(base + 2);
        indices.push_back(base + 0); indices.push_back(base + 2); indices.push_back(base + 3);
    }
}

GPUMeshHandle GPURendererGetGrenadeMesh()
{
    if (g_grenadeMesh != 0 && g_meshResources.find(g_grenadeMesh) != g_meshResources.end())
        return g_grenadeMesh;

    g_grenadeMesh = GPURendererLoadOBJMesh("Data-HD/models/grenade.obj", 0.85f, 0.85f, 0.85f, 1.0f);
    if (g_grenadeMesh != 0)
        return g_grenadeMesh;

    // Procedural faceted 3D grenade (olive body + tapered caps + steel fuze lever)
    std::vector<GPUMeshVertex> verts;
    std::vector<uint16_t> indices;
    const int segs = 8;
    const float radMid = 0.52f, radCap = 0.34f;
    const float yBot = -0.58f, yLow = -0.30f, yHigh = 0.30f, yTop = 0.55f;
    const float ringsY[4] = { yBot, yLow, yHigh, yTop };
    const float ringsR[4] = { radCap, radMid, radMid, radCap };

    for (int r = 0; r < 3; ++r)
    {
        for (int s = 0; s < segs; ++s)
        {
            float a0 = (float)s * 6.2831853f / (float)segs;
            float a1 = (float)(s + 1) * 6.2831853f / (float)segs;
            float am = (a0 + a1) * 0.5f;
            float nx = cosf(am), nz = sinf(am);
            float ny = (r == 0) ? -0.45f : (r == 2 ? 0.45f : 0.0f);
            float nlen = sqrtf(nx * nx + ny * ny + nz * nz);
            nx /= nlen; ny /= nlen; nz /= nlen;

            uint16_t base = (uint16_t)verts.size();
            float p[4][3] = {
                { cosf(a0) * ringsR[r],     ringsY[r],     sinf(a0) * ringsR[r] },
                { cosf(a1) * ringsR[r],     ringsY[r],     sinf(a1) * ringsR[r] },
                { cosf(a1) * ringsR[r + 1], ringsY[r + 1], sinf(a1) * ringsR[r + 1] },
                { cosf(a0) * ringsR[r + 1], ringsY[r + 1], sinf(a0) * ringsR[r + 1] }
            };
            for (int c = 0; c < 4; ++c)
            {
                GPUMeshVertex v = {};
                v.x = p[c][0]; v.y = p[c][1]; v.z = p[c][2];
                v.nx = nx; v.ny = ny; v.nz = nz;
                v.u = (c == 1 || c == 2) ? 1.0f : 0.0f;
                v.v = (c >= 2) ? 1.0f : 0.0f;
                v.r = 1.0f; v.g = 1.0f; v.b = 1.0f; v.a = 1.0f;
                verts.push_back(v);
            }
            indices.push_back(base + 0); indices.push_back(base + 1); indices.push_back(base + 2);
            indices.push_back(base + 0); indices.push_back(base + 2); indices.push_back(base + 3);
        }
    }
    // Top cap, bottom cap, steel fuze head & spoon lever
    AppendMeshBox(verts, indices, 0.0f,  0.65f, 0.0f, 0.20f, 0.14f, 0.20f, 0.72f, 0.74f, 0.76f);
    AppendMeshBox(verts, indices, 0.30f, 0.36f, 0.0f, 0.12f, 0.34f, 0.10f, 0.55f, 0.58f, 0.60f);
    AppendMeshBox(verts, indices, 0.0f, -0.60f, 0.0f, 0.24f, 0.06f, 0.24f, 0.85f, 0.85f, 0.85f);

    g_grenadeMesh = GPURendererCreateMesh(verts.data(), (uint32_t)verts.size(), indices.data(), (uint32_t)indices.size());
    return g_grenadeMesh;
}

GPUMeshHandle GPURendererGetRocketMesh()
{
    if (g_rocketMesh != 0 && g_meshResources.find(g_rocketMesh) != g_meshResources.end())
        return g_rocketMesh;

    g_rocketMesh = GPURendererLoadOBJMesh("Data-HD/models/rocket.obj", 0.85f, 0.85f, 0.85f, 1.0f);
    if (g_rocketMesh != 0)
        return g_rocketMesh;

    // Procedural RPG/40mm projectile oriented along +X axis (nose at +X, tail fins at -X)
    std::vector<GPUMeshVertex> verts;
    std::vector<uint16_t> indices;
    AppendMeshBox(verts, indices,  0.00f, 0.0f, 0.0f, 0.70f, 0.22f, 0.22f, 0.88f, 0.88f, 0.88f); // main body
    AppendMeshBox(verts, indices,  0.90f, 0.0f, 0.0f, 0.26f, 0.16f, 0.16f, 0.95f, 0.85f, 0.45f); // warhead tip
    AppendMeshBox(verts, indices,  1.22f, 0.0f, 0.0f, 0.12f, 0.09f, 0.09f, 0.85f, 0.25f, 0.20f); // fuze nose
    AppendMeshBox(verts, indices, -0.82f, 0.0f, 0.0f, 0.24f, 0.34f, 0.06f, 0.45f, 0.48f, 0.50f); // vertical fins
    AppendMeshBox(verts, indices, -0.82f, 0.0f, 0.0f, 0.24f, 0.06f, 0.34f, 0.45f, 0.48f, 0.50f); // horizontal fins

    g_rocketMesh = GPURendererCreateMesh(verts.data(), (uint32_t)verts.size(), indices.data(), (uint32_t)indices.size());
    return g_rocketMesh;
}

void WorldRenderBridgePushProjectileMesh(float worldScreenX, float worldScreenY, float yawRad, float scale, float depthNDC, uint8_t ubKind, float r, float g, float b, float alpha)
{
    GPUMeshHandle hMesh = (ubKind == 1) ? GPURendererGetRocketMesh() : GPURendererGetGrenadeMesh();
    if (!hMesh) return;
    GPURendererPushMesh(hMesh, worldScreenX, worldScreenY, yawRad, scale, depthNDC, r, g, b, alpha);
}

static SDL_GPUTexture* GetCachedPNGTexture(const char* pFilePath)
{
    if (!pFilePath || !pFilePath[0]) return nullptr;
    auto it = g_texCache.find(pFilePath);
    if (it != g_texCache.end()) return it->second;
    int tw = 0, th = 0, tc = 0;
    uint8_t* pixels = stbi_load(pFilePath, &tw, &th, &tc, 4);
    if (!pixels)
    {
        g_texCache[pFilePath] = nullptr;
        return nullptr;
    }
    SDL_GPUTexture* tex = CreateGPUTextureRGBA8(pixels, (uint32_t)tw, (uint32_t)th);
    stbi_image_free(pixels);
    g_texCache[pFilePath] = tex;
    return tex;
}

static void Mat4Identity(float* m)
{
    memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void Mat4Mul(float* out, const float* a, const float* b)
{
    float r[16];
    for (int col = 0; col < 4; ++col)
    {
        for (int row = 0; row < 4; ++row)
        {
            r[col * 4 + row] = a[0 * 4 + row] * b[col * 4 + 0]
                             + a[1 * 4 + row] * b[col * 4 + 1]
                             + a[2 * 4 + row] * b[col * 4 + 2]
                             + a[3 * 4 + row] * b[col * 4 + 3];
        }
    }
    memcpy(out, r, 16 * sizeof(float));
}

static void Mat4FromTRS(float* out, const float* t, const float* q, const float* s)
{
    float x = q[0], y = q[1], z = q[2], w = q[3];
    float len = sqrtf(x*x + y*y + z*z + w*w);
    if (len > 1e-6f) { x /= len; y /= len; z /= len; w /= len; }
    else { x = y = z = 0.0f; w = 1.0f; }

    float xx = x*x, yy = y*y, zz = z*z;
    float xy = x*y, xz = x*z, yz = y*z;
    float wx = w*x, wy = w*y, wz = w*z;

    out[0]  = (1.0f - 2.0f * (yy + zz)) * s[0];
    out[1]  = (2.0f * (xy + wz))        * s[0];
    out[2]  = (2.0f * (xz - wy))        * s[0];
    out[3]  = 0.0f;

    out[4]  = (2.0f * (xy - wz))        * s[1];
    out[5]  = (1.0f - 2.0f * (xx + zz)) * s[1];
    out[6]  = (2.0f * (yz + wx))        * s[1];
    out[7]  = 0.0f;

    out[8]  = (2.0f * (xz + wy))        * s[2];
    out[9]  = (2.0f * (yz - wx))        * s[2];
    out[10] = (1.0f - 2.0f * (xx + yy)) * s[2];
    out[11] = 0.0f;

    out[12] = t[0];
    out[13] = t[1];
    out[14] = t[2];
    out[15] = 1.0f;
}

static void QuatSlerp(float* out, const float* a, const float* b, float t)
{
    float dot = a[0]*b[0] + a[1]*b[1] + a[2]*b[2] + a[3]*b[3];
    float b0 = b[0], b1 = b[1], b2 = b[2], b3 = b[3];
    if (dot < 0.0f) { dot = -dot; b0 = -b0; b1 = -b1; b2 = -b2; b3 = -b3; }
    if (dot > 0.9995f)
    {
        for (int i = 0; i < 4; ++i) out[i] = a[i] + t * ((i==0?b0:(i==1?b1:(i==2?b2:b3))) - a[i]);
    }
    else
    {
        float theta0 = acosf(dot);
        float theta = theta0 * t;
        float s0 = cosf(theta) - dot * sinf(theta) / sinf(theta0);
        float s1 = sinf(theta) / sinf(theta0);
        out[0] = s0 * a[0] + s1 * b0;
        out[1] = s0 * a[1] + s1 * b1;
        out[2] = s0 * a[2] + s1 * b2;
        out[3] = s0 * a[3] + s1 * b3;
    }
    float len = sqrtf(out[0]*out[0] + out[1]*out[1] + out[2]*out[2] + out[3]*out[3]);
    if (len > 1e-6f) { for (int i = 0; i < 4; ++i) out[i] /= len; }
}

struct AnimChannel
{
    int jointIdx = -1;
    int pathType = 0; // 0=T, 1=R, 2=S
    std::vector<float> times;
    std::vector<float> values;
};

struct AnimClip
{
    float duration = 1.0f;
    std::vector<AnimChannel> channels;
};

struct CharacterRig
{
    bool triedLoad = false;
    bool valid = false;
    GPUMeshHandle bodyMesh = 0;
    uint32_t jointCount = 0;
    int parentIdx[80] = {};
    float bindT[80][3] = {};
    float bindR[80][4] = {};
    float bindS[80][3] = {};
    float invBind[80][16] = {};
    float rootParentMat[16] = {};
    int idxHead = -1, idxSpine03 = -1, idxHandR = -1, idxLowerArmR = -1;
    std::unordered_map<std::string, AnimClip> clips;
};

static CharacterRig g_maleRig;
static CharacterRig g_femaleRig;
static GPUMeshHandle g_gunPistolMesh = 0;
static GPUMeshHandle g_gunRifleMesh  = 0;
static GPUMeshHandle g_equipHelmetMesh = 0;
static GPUMeshHandle g_hairMaleMesh  = 0;
static GPUMeshHandle g_hairFemaleMesh = 0;
static bool          g_equipLoaded   = false;

static void ResetCharacterRigHandles()
{
    g_maleRig.triedLoad = false; g_maleRig.valid = false; g_maleRig.bodyMesh = 0;
    g_femaleRig.triedLoad = false; g_femaleRig.valid = false; g_femaleRig.bodyMesh = 0;
    g_gunPistolMesh = 0;
    g_gunRifleMesh = 0;
    g_equipHelmetMesh = 0;
    g_hairMaleMesh = 0;
    g_hairFemaleMesh = 0;
    g_equipLoaded = false;
}

static void LoadCharacterRig(CharacterRig& rig, const char* gltfPath, const char* animGlbPath)
{
    if (rig.triedLoad) return;
    rig.triedLoad = true;

    cgltf_options opts = {};
    cgltf_data* data = nullptr;
    if (cgltf_parse_file(&opts, gltfPath, &data) != cgltf_result_success)
        return;
    if (cgltf_load_buffers(&opts, data, gltfPath) != cgltf_result_success)
    {
        cgltf_free(data);
        return;
    }
    if (data->skins_count == 0 || data->meshes_count == 0)
    {
        cgltf_free(data);
        return;
    }

    // Load largest mesh (full body)
    const cgltf_mesh* bestMesh = &data->meshes[0];
    cgltf_size bestVerts = 0;
    for (cgltf_size mi = 0; mi < data->meshes_count; ++mi)
    {
        for (cgltf_size pi = 0; pi < data->meshes[mi].primitives_count; ++pi)
        {
            for (cgltf_size ai = 0; ai < data->meshes[mi].primitives[pi].attributes_count; ++ai)
            {
                if (data->meshes[mi].primitives[pi].attributes[ai].type == cgltf_attribute_type_position)
                {
                    if (data->meshes[mi].primitives[pi].attributes[ai].data->count > bestVerts)
                    {
                        bestVerts = data->meshes[mi].primitives[pi].attributes[ai].data->count;
                        bestMesh = &data->meshes[mi];
                    }
                }
            }
        }
    }

    std::vector<GPUMeshVertex> verts;
    std::vector<uint16_t> indices;
    for (cgltf_size pi = 0; pi < bestMesh->primitives_count; ++pi)
    {
        const cgltf_primitive& prim = bestMesh->primitives[pi];
        if (prim.type != cgltf_primitive_type_triangles) continue;
        const cgltf_accessor *aPos=nullptr, *aNorm=nullptr, *aUV=nullptr, *aJ=nullptr, *aW=nullptr;
        for (cgltf_size ai = 0; ai < prim.attributes_count; ++ai)
        {
            const auto& at = prim.attributes[ai];
            if (at.type == cgltf_attribute_type_position) aPos = at.data;
            else if (at.type == cgltf_attribute_type_normal) aNorm = at.data;
            else if (at.type == cgltf_attribute_type_texcoord && at.index == 0) aUV = at.data;
            else if (at.type == cgltf_attribute_type_joints && at.index == 0) aJ = at.data;
            else if (at.type == cgltf_attribute_type_weights && at.index == 0) aW = at.data;
        }
        if (!aPos || verts.size() + aPos->count >= 65530) continue;
        uint16_t baseV = (uint16_t)verts.size();
        for (cgltf_size vi = 0; vi < aPos->count; ++vi)
        {
            GPUMeshVertex gv = {};
            float p[3]={0,0,0}, n[3]={0,1,0}, uv[2]={0,0};
            cgltf_accessor_read_float(aPos, vi, p, 3);
            if (aNorm) cgltf_accessor_read_float(aNorm, vi, n, 3);
            if (aUV)   cgltf_accessor_read_float(aUV, vi, uv, 2);
            gv.x=p[0]; gv.y=p[1]; gv.z=p[2];
            gv.nx=n[0]; gv.ny=n[1]; gv.nz=n[2];
            gv.u=uv[0]; gv.v=uv[1];
            gv.r=1.0f; gv.g=1.0f; gv.b=1.0f; gv.a=1.0f;
            if (aJ && aW)
            {
                cgltf_uint j[4]={0,0,0,0}; float w[4]={1,0,0,0};
                cgltf_accessor_read_uint(aJ, vi, j, 4);
                cgltf_accessor_read_float(aW, vi, w, 4);
                for (int k=0; k<4; ++k) { gv.joints[k]=(float)j[k]; gv.weights[k]=w[k]; }
            }
            verts.push_back(gv);
        }
        if (prim.indices)
        {
            for (cgltf_size ii = 0; ii < prim.indices->count; ++ii)
                indices.push_back(baseV + (uint16_t)cgltf_accessor_read_index(prim.indices, ii));
        }
    }
    if (verts.empty() || indices.empty()) { cgltf_free(data); return; }

    uint8_t* rigTexPixels = nullptr;
    int rigTexW = 0, rigTexH = 0, rigTexC = 0;
    for (cgltf_size m = 0; m < data->materials_count && !rigTexPixels; ++m)
    {
        const cgltf_material& mat = data->materials[m];
        if (!mat.has_pbr_metallic_roughness) continue;
        const cgltf_texture* tex = mat.pbr_metallic_roughness.base_color_texture.texture;
        if (!tex || !tex->image) continue;
        const cgltf_image* img = tex->image;
        if (img->buffer_view && img->buffer_view->buffer && img->buffer_view->buffer->data)
        {
            const uint8_t* buf = (const uint8_t*)img->buffer_view->buffer->data + img->buffer_view->offset;
            rigTexPixels = stbi_load_from_memory(buf, (int)img->buffer_view->size, &rigTexW, &rigTexH, &rigTexC, 4);
        }
    }
    rig.bodyMesh = GPURendererCreateMeshEx(verts.data(), (uint32_t)verts.size(), indices.data(), (uint32_t)indices.size(),
                                           rigTexPixels, (uint32_t)rigTexW, (uint32_t)rigTexH);
    if (rigTexPixels) stbi_image_free(rigTexPixels);

    const cgltf_skin& skin = data->skins[0];
    rig.jointCount = (uint32_t)((skin.joints_count > 80) ? 80 : skin.joints_count);
    std::unordered_map<const cgltf_node*, int> nodeToJoint;
    std::unordered_map<std::string, int> nameToJoint;
    for (uint32_t j = 0; j < rig.jointCount; ++j)
    {
        const cgltf_node* nd = skin.joints[j];
        nodeToJoint[nd] = (int)j;
        if (nd->name)
        {
            nameToJoint[nd->name] = (int)j;
            if (strcmp(nd->name, "Head") == 0 || strcmp(nd->name, "mixamorig:Head") == 0) rig.idxHead = (int)j;
            else if (strcmp(nd->name, "spine_03") == 0 || strcmp(nd->name, "mixamorig:Spine2") == 0) rig.idxSpine03 = (int)j;
            else if (strcmp(nd->name, "hand_r") == 0 || strcmp(nd->name, "mixamorig:RightHand") == 0) rig.idxHandR = (int)j;
            else if (strcmp(nd->name, "lowerarm_r") == 0 || strcmp(nd->name, "mixamorig:RightForeArm") == 0) rig.idxLowerArmR = (int)j;
        }
        rig.bindT[j][0] = nd->has_translation ? nd->translation[0] : 0.0f;
        rig.bindT[j][1] = nd->has_translation ? nd->translation[1] : 0.0f;
        rig.bindT[j][2] = nd->has_translation ? nd->translation[2] : 0.0f;
        rig.bindR[j][0] = nd->has_rotation ? nd->rotation[0] : 0.0f;
        rig.bindR[j][1] = nd->has_rotation ? nd->rotation[1] : 0.0f;
        rig.bindR[j][2] = nd->has_rotation ? nd->rotation[2] : 0.0f;
        rig.bindR[j][3] = nd->has_rotation ? nd->rotation[3] : 1.0f;
        rig.bindS[j][0] = nd->has_scale ? nd->scale[0] : 1.0f;
        rig.bindS[j][1] = nd->has_scale ? nd->scale[1] : 1.0f;
        rig.bindS[j][2] = nd->has_scale ? nd->scale[2] : 1.0f;
        if (skin.inverse_bind_matrices)
            cgltf_accessor_read_float(skin.inverse_bind_matrices, j, rig.invBind[j], 16);
        else
            Mat4Identity(rig.invBind[j]);
    }
    for (uint32_t j = 0; j < rig.jointCount; ++j)
    {
        auto itP = nodeToJoint.find(skin.joints[j]->parent);
        rig.parentIdx[j] = (itP != nodeToJoint.end()) ? itP->second : -1;
    }
    Mat4Identity(rig.rootParentMat);
    if (rig.jointCount > 0 && skin.joints[0]->parent && nodeToJoint.find(skin.joints[0]->parent) == nodeToJoint.end())
    {
        cgltf_node_transform_world(skin.joints[0]->parent, rig.rootParentMat);
        // Strip parent Armature scale (e.g. Mixamo FBX->GLB 0.01) while preserving rotation
        // so inverseBindMatrices (which already bake 100x) produce ~1.8m world height.
        for (int col = 0; col < 3; ++col)
        {
            float* c = &rig.rootParentMat[col * 4];
            float len = std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
            if (len > 1e-6f)
            {
                c[0] /= len;
                c[1] /= len;
                c[2] /= len;
            }
        }
    }
    cgltf_free(data);

    // Load animations from external animGlbPath OR embedded inside gltfPath itself
    const char* animSourcePath = (animGlbPath && animGlbPath[0]) ? animGlbPath : gltfPath;
    cgltf_data* animData = nullptr;
    if (cgltf_parse_file(&opts, animSourcePath, &animData) == cgltf_result_success)
    {
        if (cgltf_load_buffers(&opts, animData, animGlbPath) == cgltf_result_success)
        {
            for (cgltf_size ai = 0; ai < animData->animations_count; ++ai)
            {
                const cgltf_animation& anim = animData->animations[ai];
                if (!anim.name) continue;
                AnimClip clip;
                clip.duration = 0.01f;
                for (cgltf_size ci = 0; ci < anim.channels_count; ++ci)
                {
                    const cgltf_animation_channel& ch = anim.channels[ci];
                    if (!ch.target_node || !ch.target_node->name || !ch.sampler || !ch.sampler->input || !ch.sampler->output)
                        continue;
                    auto itJ = nameToJoint.find(ch.target_node->name);
                    if (itJ == nameToJoint.end()) continue;
                    int ptype = -1;
                    if (ch.target_path == cgltf_animation_path_type_translation) ptype = 0;
                    else if (ch.target_path == cgltf_animation_path_type_rotation) ptype = 1;
                    else if (ch.target_path == cgltf_animation_path_type_scale) ptype = 2;
                    if (ptype < 0) continue;

                    AnimChannel ac;
                    ac.jointIdx = itJ->second;
                    ac.pathType = ptype;
                    const cgltf_size nKeys = ch.sampler->input->count;
                    ac.times.resize(nKeys);
                    for (cgltf_size k = 0; k < nKeys; ++k)
                    {
                        cgltf_accessor_read_float(ch.sampler->input, k, &ac.times[k], 1);
                        if (ac.times[k] > clip.duration) clip.duration = ac.times[k];
                    }
                    const cgltf_size nComp = (ptype == 1) ? 4 : 3;
                    ac.values.resize(nKeys * nComp);
                    for (cgltf_size k = 0; k < nKeys; ++k)
                        cgltf_accessor_read_float(ch.sampler->output, k, &ac.values[k * nComp], nComp);
                    clip.channels.push_back(std::move(ac));
                }
                rig.clips[anim.name] = std::move(clip);
            }
        }
        cgltf_free(animData);
    }

    rig.valid = (rig.bodyMesh != 0 && rig.jointCount > 0);
}

static void EvaluateRigPose(const CharacterRig& rig, const char* clipName, float timeSec, bool loop,
                            float outSkinMats[80][16], float outWorldMats[80][16])
{
    float locT[80][3], locR[80][4], locS[80][3];
    for (uint32_t j = 0; j < rig.jointCount; ++j)
    {
        memcpy(locT[j], rig.bindT[j], 12);
        memcpy(locR[j], rig.bindR[j], 16);
        memcpy(locS[j], rig.bindS[j], 12);
    }

    auto itClip = rig.clips.find(clipName ? clipName : "Idle_Loop");
    if (itClip == rig.clips.end()) itClip = rig.clips.find("Idle_Loop");
    if (itClip != rig.clips.end())
    {
        const AnimClip& clip = itClip->second;
        float t = timeSec;
        if (clip.duration > 0.001f)
        {
            if (loop) t = fmodf(t, clip.duration);
            else if (t > clip.duration) t = clip.duration;
            if (t < 0.0f) t = 0.0f;
        }
        for (const auto& ch : clip.channels)
        {
            if (ch.times.empty()) continue;
            const size_t nComp = (ch.pathType == 1) ? 4 : 3;
            size_t k0 = 0, k1 = 0;
            float alpha = 0.0f;
            if (t <= ch.times.front()) { k0 = k1 = 0; }
            else if (t >= ch.times.back()) { k0 = k1 = ch.times.size() - 1; }
            else
            {
                auto it = std::upper_bound(ch.times.begin(), ch.times.end(), t);
                k1 = (size_t)(it - ch.times.begin());
                k0 = k1 - 1;
                float dt = ch.times[k1] - ch.times[k0];
                alpha = (dt > 1e-6f) ? ((t - ch.times[k0]) / dt) : 0.0f;
            }
            const float* v0 = &ch.values[k0 * nComp];
            const float* v1 = &ch.values[k1 * nComp];
            if (ch.pathType == 0)
            {
                for (int c = 0; c < 3; ++c) locT[ch.jointIdx][c] = v0[c] + alpha * (v1[c] - v0[c]);
            }
            else if (ch.pathType == 1)
            {
                QuatSlerp(locR[ch.jointIdx], v0, v1, alpha);
            }
            else
            {
                for (int c = 0; c < 3; ++c) locS[ch.jointIdx][c] = v0[c] + alpha * (v1[c] - v0[c]);
            }
        }
    }

    for (uint32_t j = 0; j < rig.jointCount; ++j)
    {
        float lm[16];
        Mat4FromTRS(lm, locT[j], locR[j], locS[j]);
        if (rig.parentIdx[j] >= 0 && rig.parentIdx[j] < (int)j)
            Mat4Mul(outWorldMats[j], outWorldMats[rig.parentIdx[j]], lm);
        else
            Mat4Mul(outWorldMats[j], rig.rootParentMat, lm);
        Mat4Mul(outSkinMats[j], outWorldMats[j], rig.invBind[j]);
    }
}

static void EnsureEquipmentMeshes()
{
    if (g_equipLoaded) return;
    g_equipLoaded = true;

    g_gunPistolMesh  = GPURendererLoadOBJMesh("Data-HD/models/guns/Pistol_1.obj", 0.35f, 0.36f, 0.38f, 1.0f);
    g_gunRifleMesh   = GPURendererLoadOBJMesh("Data-HD/models/guns/AssaultRifle_1.obj", 0.32f, 0.34f, 0.32f, 1.0f);
    g_hairMaleMesh   = GPURendererLoadGLTFMesh("Data-HD/models/characters/Hair_SimpleParted.gltf");
    g_hairFemaleMesh = GPURendererLoadGLTFMesh("Data-HD/models/characters/Hair_Long.gltf");

    // Rounded 10-sided tactical combat helmet dome (no boxy cubes)
    {
        std::vector<GPUMeshVertex> v; std::vector<uint16_t> idx;
        const int segs = 10;
        const float rBot = 0.135f, rMid = 0.125f, rTop = 0.055f;
        const float yBot = 0.07f, yMid = 0.15f, yTop = 0.21f;
        auto addBand = [&](float y0, float y1, float r0, float r1)
        {
            for (int s = 0; s < segs; ++s)
            {
                float a0 = (float)s * 6.2831853f / (float)segs;
                float a1 = (float)(s + 1) * 6.2831853f / (float)segs;
                float am = (a0 + a1) * 0.5f;
                float nx = cosf(am), nz = sinf(am), ny = 0.45f;
                float nl = sqrtf(nx*nx + ny*ny + nz*nz);
                nx /= nl; ny /= nl; nz /= nl;
                uint16_t base = (uint16_t)v.size();
                float p[4][3] = {
                    { cosf(a0)*r0, y0, sinf(a0)*r0 }, { cosf(a1)*r0, y0, sinf(a1)*r0 },
                    { cosf(a1)*r1, y1, sinf(a1)*r1 }, { cosf(a0)*r1, y1, sinf(a0)*r1 }
                };
                for (int c = 0; c < 4; ++c)
                {
                    GPUMeshVertex vx = { p[c][0], p[c][1], p[c][2], nx, ny, nz, 0.0f, 0.0f, 0.24f, 0.30f, 0.20f, 1.0f };
                    v.push_back(vx);
                }
                idx.push_back(base+0); idx.push_back(base+1); idx.push_back(base+2);
                idx.push_back(base+0); idx.push_back(base+2); idx.push_back(base+3);
            }
        };
        addBand(yBot, yMid, rBot, rMid);
        addBand(yMid, yTop, rMid, rTop);
        g_equipHelmetMesh = GPURendererCreateMesh(v.data(), (uint32_t)v.size(), idx.data(), (uint32_t)idx.size());
    }
}

bool WorldRenderBridgePushSoldier3D(float footScreenX, float footScreenY, float yawRad, float depthNDC,
                                    uint8_t ubStance, float animTimeSec, uint8_t isMoving, uint8_t isAiming,
                                    uint8_t hasHelmet, uint8_t hasVest, uint8_t weaponKind,
                                    uint8_t isFemale, uint8_t teamKind, float alpha)
{
    if (ubStance == 2 && !isFemale) // Prone: fall back to original sprite for non-Mixamo rigs
        return false;

    CharacterRig& rig = isFemale ? g_femaleRig : g_maleRig;
    bool usingMeshy = false;
    bool isMixamo = false;
    if (!rig.triedLoad)
    {
        if (isFemale)
        {
            LoadCharacterRig(rig, "Data-HD/models/characters/mixamo_female.glb", nullptr);
        }
        if (!rig.valid)
        {
            rig.triedLoad = false;
            const char* meshyPath = isFemale
                ? "Data-HD/models/characters/meshy_female.glb"
                : "Data-HD/models/characters/meshy_male.glb";
            LoadCharacterRig(rig, meshyPath, "Data-HD/models/characters/UAL1_Standard.glb");
        }
        if (!rig.valid)
        {
            rig.triedLoad = false;
            const char* modelPath = isFemale
                ? "Data-HD/models/characters/Superhero_Female_FullBody.gltf"
                : "Data-HD/models/characters/Superhero_Male_FullBody.gltf";
            LoadCharacterRig(rig, modelPath, "Data-HD/models/characters/UAL1_Standard.glb");
        }
    }
    if (!rig.valid)
        return false;

    isMixamo = (rig.clips.find("Rifle_Idle") != rig.clips.end());

    // Check if the loaded rig already carries its own embedded texture (Meshy GLB)
    {
        auto itM = g_meshResources.find(rig.bodyMesh);
        if (itM != g_meshResources.end() && itM->second.tex != nullptr)
            usingMeshy = true;
    }

    SDL_GPUTexture* outfitTex = nullptr;
    if (!usingMeshy)
    {
        const char* texPath = nullptr;
        if (isFemale)
        {
            if (teamKind == 1)      texPath = "Data-HD/models/characters/T_Enemy_Female.png";
            else if (teamKind == 2) texPath = "Data-HD/models/characters/T_Militia_Female.png";
            else if (teamKind == 3) texPath = "Data-HD/models/characters/T_Civ_Female.png";
            else                    texPath = "Data-HD/models/characters/T_Merc_Female.png";
        }
        else
        {
            if (teamKind == 1)      texPath = "Data-HD/models/characters/T_Enemy_Male.png";
            else if (teamKind == 2) texPath = "Data-HD/models/characters/T_Militia_Male.png";
            else if (teamKind == 3) texPath = "Data-HD/models/characters/T_Civ_Male.png";
            else                    texPath = "Data-HD/models/characters/T_Merc_Male.png";
        }
        outfitTex = GetCachedPNGTexture(texPath);
    }

    const char* clipName = isMixamo ? "Idle" : "Idle_Loop";
    bool loop = true;
    float evalTime = animTimeSec;
    if (isMixamo)
    {
        if (ubStance == 3) { clipName = "Dying"; loop = false; }
        else if (ubStance == 2) { clipName = isMoving ? "Prone_Forward" : "Prone_Idle"; }
        else if (ubStance == 1) { clipName = isMoving ? "Crouched_Walking" : "Crouch_Idle"; }
        else if (isMoving) { clipName = (weaponKind == 2) ? "Rifle_Run" : "Running"; evalTime *= 1.4f; }
        else if (isAiming && weaponKind > 0) { clipName = (weaponKind == 1) ? "Shooting" : "Rifle_Aiming_Idle"; }
        else if (weaponKind == 2) { clipName = "Rifle_Idle"; }
        else if (weaponKind == 1) { clipName = "Pistol_Idle"; }
    }
    else
    {
        if (ubStance == 3) { clipName = "Death01"; loop = false; }
        else if (ubStance == 1) { clipName = isMoving ? "Crouch_Fwd_Loop" : "Crouch_Idle_Loop"; if (isMoving) evalTime *= 2.4f; }
        else if (isMoving) { clipName = "Jog_Fwd_Loop"; evalTime *= 2.4f; }
        else if (isAiming && weaponKind > 0) { clipName = (weaponKind == 1) ? "Pistol_Idle_Loop" : "Pistol_Aim_Neutral"; }
    }

    float skinMats[80][16], worldMats[80][16];
    EvaluateRigPose(rig, clipName, evalTime, loop, skinMats, worldMats);

    const float sc = isFemale ? 23.6f : 25.0f;
    // Models face +Z; rotate -90 deg so +Z aligns with +X yaw=0
    const float modelYaw = yawRad - 1.5707963f;

    // Ground contact shadow beneath feet (fParams[0]=5.0 disables blast underGlow)
    {
        WorldEffect shadow = {};
        shadow.fPosX = footScreenX;
        shadow.fPosY = footScreenY + 1.0f;
        shadow.fSizeX = (ubStance == 3) ? 18.0f : 12.0f;
        shadow.fSizeY = shadow.fSizeX * 0.45f;
        shadow.fColor[0] = 0.02f; shadow.fColor[1] = 0.02f; shadow.fColor[2] = 0.02f;
        shadow.fColor[3] = 0.58f * alpha;
        shadow.fParams[0] = 5.0f;
        shadow.fParams[1] = 0.0f;
        shadow.fParams[2] = 1.05f;
        shadow.fParams[3] = 1.0f;
        WorldRenderBridgePushEffect(shadow);
    }

    float tR = 1.0f, tG = 1.0f, tB = 1.0f;
    if (usingMeshy)
    {
        if (teamKind == 1)      { tR = 0.92f; tG = 0.48f; tB = 0.45f; } // enemy red tint
        else if (teamKind == 2) { tR = 0.62f; tG = 0.80f; tB = 1.05f; } // militia blue tint
        else if (teamKind == 3) { tR = 1.02f; tG = 0.98f; tB = 0.88f; } // civilian warm tint
    }

    GPUMeshDraw d;
    d.hMesh       = rig.bodyMesh;
    d.worldX      = footScreenX;
    d.worldY      = footScreenY;
    d.yawRad      = modelYaw;
    d.scale       = sc;
    d.depthNDC    = depthNDC;
    d.tint[0]     = tR; d.tint[1] = tG; d.tint[2] = tB; d.tint[3] = alpha;
    d.useSkinning = true;
    d.boneCount   = rig.jointCount;
    d.boneMats.assign(&skinMats[0][0], &skinMats[0][0] + rig.jointCount * 16);
    d.texOverride = outfitTex;
    g_mesh3DDraws.push_back(d);

    // Attach 3D gun (Meshy models already include baked helmet/gear/hair)
    EnsureEquipmentMeshes();
    if (ubStance < 3 && ((!usingMeshy && hasHelmet) || weaponKind > 0))
    {
        const float cy = cosf(modelYaw), sy = sinf(modelYaw);
        auto pushAtBone = [&](GPUMeshHandle hM, int boneIdx, float eqScale, float eqYaw, float fwdOff, float yOff)
        {
            if (!hM || boneIdx < 0 || boneIdx >= (int)rig.jointCount) return;
            const float bx = worldMats[boneIdx][12];
            const float by = worldMats[boneIdx][13] + yOff;
            const float bz = worldMats[boneIdx][14];
            float sx = footScreenX + (bx * cy - bz * sy) * sc;
            float syScr = footScreenY + (bx * sy + bz * cy) * sc * 0.5f - by * sc;
            if (fwdOff != 0.0f)
            {
                sx    += cosf(eqYaw) * fwdOff * sc;
                syScr += sinf(eqYaw) * fwdOff * sc * 0.5f;
            }
            GPURendererPushMesh(hM, sx, syScr, eqYaw, eqScale, depthNDC - 0.0005f, 1.0f, 1.0f, 1.0f, alpha);
        };

        if (!usingMeshy && hasHelmet) pushAtBone(g_equipHelmetMesh, rig.idxHead, sc, modelYaw, 0.0f, 0.0f);
        if (weaponKind > 0 && rig.idxHandR >= 0)
        {
            float gunYaw = modelYaw + 1.5707963f; // default forward (+Z of model -> +X of gun)
            if (isAiming && rig.idxLowerArmR >= 0)
            {
                float dx = worldMats[rig.idxHandR][12] - worldMats[rig.idxLowerArmR][12];
                float dz = worldMats[rig.idxHandR][14] - worldMats[rig.idxLowerArmR][14];
                if (dx*dx + dz*dz > 1e-4f)
                    gunYaw = modelYaw + atan2f(dz, dx);
            }
            else if (!isAiming)
            {
                // Relaxed carry angle slightly across front of body
                gunYaw = modelYaw + 1.15f;
            }
            if (weaponKind == 1) pushAtBone(g_gunPistolMesh, rig.idxHandR, sc * 0.14f, gunYaw, 0.05f, 0.0f);
            else                 pushAtBone(g_gunRifleMesh,  rig.idxHandR, sc * 0.24f, gunYaw, 0.04f, -0.02f);
        }
    }
    return true;
}

static GPUMeshHandle GetPropMesh(uint8_t ubPropKind)
{
    if (ubPropKind == 0)
    {
        if (g_propBarrelMesh != 0 && g_meshResources.find(g_propBarrelMesh) != g_meshResources.end())
            return g_propBarrelMesh;
        g_propBarrelMesh = GPURendererLoadOBJMesh("Data-HD/models/barrel.obj", 0.85f, 0.85f, 0.85f, 1.0f);
        if (g_propBarrelMesh != 0) return g_propBarrelMesh;

        // Cylindrical fuel/explosive barrel with steel ribs & hazard stripe
        std::vector<GPUMeshVertex> v; std::vector<uint16_t> idx;
        const int segs = 10;
        const float rBody = 0.52f, rRib = 0.56f;
        auto addRing = [&](float y0, float y1, float r0, float r1, float cr, float cg, float cb)
        {
            for (int s = 0; s < segs; ++s)
            {
                float a0 = (float)s * 6.2831853f / (float)segs;
                float a1 = (float)(s + 1) * 6.2831853f / (float)segs;
                float am = (a0 + a1) * 0.5f;
                float nx = cosf(am), nz = sinf(am);
                uint16_t base = (uint16_t)v.size();
                float p[4][3] = {
                    { cosf(a0)*r0, y0, sinf(a0)*r0 }, { cosf(a1)*r0, y0, sinf(a1)*r0 },
                    { cosf(a1)*r1, y1, sinf(a1)*r1 }, { cosf(a0)*r1, y1, sinf(a0)*r1 }
                };
                for (int c = 0; c < 4; ++c)
                {
                    GPUMeshVertex vx = { p[c][0], p[c][1], p[c][2], nx, 0.0f, nz, 0.0f, 0.0f, cr, cg, cb, 1.0f };
                    v.push_back(vx);
                }
                idx.push_back(base+0); idx.push_back(base+1); idx.push_back(base+2);
                idx.push_back(base+0); idx.push_back(base+2); idx.push_back(base+3);
            }
        };
        addRing(0.00f, 0.65f, rBody, rBody, 0.72f, 0.18f, 0.14f);
        addRing(0.65f, 0.78f, rRib,  rRib,  0.32f, 0.34f, 0.36f); // bottom rib
        addRing(0.78f, 1.15f, rBody, rBody, 0.85f, 0.68f, 0.16f); // yellow hazard band
        addRing(1.15f, 1.28f, rRib,  rRib,  0.32f, 0.34f, 0.36f); // top rib
        addRing(1.28f, 1.85f, rBody, rBody, 0.72f, 0.18f, 0.14f);
        AppendMeshBox(v, idx, 0.0f, 1.86f, 0.0f, 0.36f, 0.04f, 0.36f, 0.36f, 0.38f, 0.40f); // lid
        g_propBarrelMesh = GPURendererCreateMesh(v.data(), (uint32_t)v.size(), idx.data(), (uint32_t)idx.size());
        return g_propBarrelMesh;
    }
    if (ubPropKind == 1)
    {
        if (g_propCrateMesh != 0 && g_meshResources.find(g_propCrateMesh) != g_meshResources.end())
            return g_propCrateMesh;
        g_propCrateMesh = GPURendererLoadOBJMesh("Data-HD/models/crate.obj", 0.85f, 0.85f, 0.85f, 1.0f);
        if (g_propCrateMesh != 0) return g_propCrateMesh;

        // Tactical wooden supply crate with reinforced corner framing & metal clasp
        std::vector<GPUMeshVertex> v; std::vector<uint16_t> idx;
        AppendMeshBox(v, idx, 0.0f, 0.70f, 0.0f, 0.68f, 0.68f, 0.68f, 0.56f, 0.40f, 0.24f); // wood body
        AppendMeshBox(v, idx, 0.0f, 1.38f, 0.0f, 0.72f, 0.08f, 0.72f, 0.46f, 0.32f, 0.18f); // top rim
        AppendMeshBox(v, idx, 0.0f, 0.06f, 0.0f, 0.72f, 0.06f, 0.72f, 0.44f, 0.30f, 0.18f); // base rim
        AppendMeshBox(v, idx, 0.0f, 1.15f, 0.70f, 0.14f, 0.10f, 0.04f, 0.45f, 0.48f, 0.52f); // clasp
        g_propCrateMesh = GPURendererCreateMesh(v.data(), (uint32_t)v.size(), idx.data(), (uint32_t)idx.size());
        return g_propCrateMesh;
    }
    if (g_propLampMesh != 0 && g_meshResources.find(g_propLampMesh) != g_meshResources.end())
        return g_propLampMesh;
    g_propLampMesh = GPURendererLoadOBJMesh("Data-HD/models/lamp.obj", 0.85f, 0.85f, 0.85f, 1.0f);
    if (g_propLampMesh != 0) return g_propLampMesh;

    std::vector<GPUMeshVertex> v; std::vector<uint16_t> idx;
    AppendMeshBox(v, idx, 0.0f, 0.20f, 0.0f, 0.24f, 0.20f, 0.24f, 0.28f, 0.30f, 0.32f); // base
    AppendMeshBox(v, idx, 0.0f, 2.20f, 0.0f, 0.10f, 1.80f, 0.10f, 0.34f, 0.36f, 0.38f); // pole
    AppendMeshBox(v, idx, 0.28f, 3.95f, 0.0f, 0.36f, 0.08f, 0.12f, 0.38f, 0.40f, 0.42f); // arm
    AppendMeshBox(v, idx, 0.56f, 3.82f, 0.0f, 0.18f, 0.10f, 0.16f, 1.00f, 0.88f, 0.58f); // warm bulb housing
    g_propLampMesh = GPURendererCreateMesh(v.data(), (uint32_t)v.size(), idx.data(), (uint32_t)idx.size());
    return g_propLampMesh;
}

void WorldRenderBridgePushProp3D(float tileScreenX, float tileScreenY, float yawRad, float scale, float depthNDC,
                                 uint8_t ubPropKind, float r, float g, float b, float alpha)
{
    GPUMeshHandle hMesh = GetPropMesh(ubPropKind);
    if (!hMesh) return;
    GPURendererPushMesh(hMesh, tileScreenX, tileScreenY, yawRad, scale, depthNDC, r, g, b, alpha);
}

void GPURendererDestroyMesh(GPUMeshHandle hMesh)
{
    auto it = g_meshResources.find(hMesh);
    if (it == g_meshResources.end()) return;
    if (g_dev)
    {
        if (it->second.vb) SDL_ReleaseGPUBuffer(g_dev, it->second.vb);
        if (it->second.ib) SDL_ReleaseGPUBuffer(g_dev, it->second.ib);
        if (it->second.ownsTex && it->second.tex) SDL_ReleaseGPUTexture(g_dev, it->second.tex);
    }
    g_meshResources.erase(it);
}

void GPURendererPushMesh(GPUMeshHandle hMesh, float worldScreenX, float worldScreenY,
                         float yawRad, float scale, float depthNDC,
                         float tintR, float tintG, float tintB, float tintA)
{
    if (hMesh == 0 || g_meshResources.find(hMesh) == g_meshResources.end())
        return;
    GPUMeshDraw d;
    d.hMesh       = hMesh;
    d.worldX      = worldScreenX;
    d.worldY      = worldScreenY;
    d.yawRad      = yawRad;
    d.scale       = scale;
    d.depthNDC    = depthNDC;
    d.tint[0]     = tintR;
    d.tint[1]     = tintG;
    d.tint[2]     = tintB;
    d.tint[3]     = tintA;
    d.useSkinning = false;
    g_mesh3DDraws.push_back(d);
}

void GPURendererPushSkinnedMesh(GPUMeshHandle hMesh, float worldScreenX, float worldScreenY,
                                float yawRad, float scale, float depthNDC,
                                const float* pBoneMatrices4x4, uint32_t boneCount,
                                float tintR, float tintG, float tintB, float tintA)
{
    if (hMesh == 0 || g_meshResources.find(hMesh) == g_meshResources.end())
        return;
    GPUMeshDraw d;
    d.hMesh       = hMesh;
    d.worldX      = worldScreenX;
    d.worldY      = worldScreenY;
    d.yawRad      = yawRad;
    d.scale       = scale;
    d.depthNDC    = depthNDC;
    d.tint[0]     = tintR;
    d.tint[1]     = tintG;
    d.tint[2]     = tintB;
    d.tint[3]     = tintA;
    if (pBoneMatrices4x4 && boneCount > 0)
    {
        uint32_t cnt = (boneCount > 64) ? 64 : boneCount;
        d.useSkinning = true;
        d.boneCount = cnt;
        d.boneMats.assign(pBoneMatrices4x4, pBoneMatrices4x4 + cnt * 16);
    }
    g_mesh3DDraws.push_back(d);
}

void WorldRenderBridgeBeginFrame()
{
    GPURendererWorldBegin();
}

static UINT32 g_dbgPushNullTex = 0, g_dbgPushDirect = 0, g_dbgPushFull = 0, g_dbgPushAccepted = 0, g_dbgPushPalFail = 0, g_dbgPushAtlasMiss = 0;

bool GPURendererWorldPush(const AtlasSpriteDesc& desc, INT16 dstX, INT16 dstY,
                          float fDepthNDC, UINT8 ubShade, UINT16 usPaletteSlot,
                          UINT8 ubDamageLevel, UINT8 ubElevation, UINT32 uiOutline)
{
    if (!g_worldReady || !(g_worldEnabled || g_worldSolo)) return false;
    if (desc.pTexture == nullptr || desc.usWidth == 0 || desc.usHeight == 0) { ++g_dbgPushNullTex; return false; }

    // The 16bpp direct pool has its own pixel stage (world_direct_ps.hlsl), which
    // samples the R8G8B8A8 page and returns it unchanged - those sprites already
    // carry their shade in their pixels, see that file for why applying a
    // brightness factor here would double-darken them.
    const bool fThisIsDirect = (desc.eFormat != AtlasFormat::INDEXED);
    const bool fIsHdRgba = (desc.eFormat == AtlasFormat::HD_RGBA);
    if (fThisIsDirect)
    {
        if (fIsHdRgba)
        {
            if (!g_worldPipeDirect) return false;
        }
        else if (!g_worldDirectEnabled || !g_worldPipeDirect)
        {
            ++g_dbgPushDirect;
            if (!g_worldLogged) {
                DBGC(0, "[GPU/World] DIRECT (16bpp) sprites ignored (JA2_GPU_WORLD_DIRECT off)");
                g_worldLogged = true;
            }
            return false;
        }
    }

    if (g_worldInstances.size() >= kWorldMaxInstances) { ++g_dbgPushFull; return false; }
    ++g_dbgPushAccepted;

    SDL_GPUTexture* pThisPage   = desc.pTexture;
    SDL_GPUTexture* pThisNormal = desc.pNormalTexture;
    const Uint32 instIdx = (Uint32)g_worldInstances.size();

    // Group contiguous sprites sharing the same atlas page and format into a draw
    // batch. Sprites are pushed in painter's-algorithm order, so batching preserves
    // draw order while lifting the Wave 1 single-page-per-pass limit.
    if (g_worldBatches.empty() ||
        g_worldBatches.back().pPageTexture != pThisPage ||
        g_worldBatches.back().pNormalTexture != pThisNormal ||
        g_worldBatches.back().bDirect != fThisIsDirect)
    {
        WorldDrawBatch newBatch;
        newBatch.pPageTexture   = pThisPage;
        newBatch.pNormalTexture = pThisNormal;
        newBatch.bDirect        = fThisIsDirect;
        newBatch.firstInstance  = instIdx;
        newBatch.instanceCount  = 1;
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
    inst.uiShade   = (UINT32)ubShade | ((UINT32)ubDamageLevel << 8u) | ((UINT32)ubElevation << 16u);
    inst.uiPalette = (UINT32)(usPaletteSlot == kWorldPaletteFail ? 0u : usPaletteSlot);
    inst.uiOutline = uiOutline | (fIsHdRgba ? 0x80000u : 0u);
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
        // Atomic rollback. The previous code restored only the capacity, leaving the globals
        // pointing at the new resources, the old texture/xfer leaked and the CPU mirror sized
        // for a grid nobody owned. Put the old pair back and free the new one instead.
        g_worldPaletteXfer = pOldXfer;
        g_worldPaletteTex  = pOldTex;
        g_worldPaletteCap  = uiOldCap;
        g_paletteCPU.resize((size_t)(256u * uiOldCap * 2u));
        SDL_ReleaseGPUTransferBuffer(g_dev, pNewXfer);
        SDL_ReleaseGPUTexture(g_dev, pNewTex);
        DBGC(0, "[GPU/World] palette grid growth rolled back to %u rows", uiOldCap);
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
static void WriteVObjectPaletteToGrid(HVOBJECT hVObject, UINT32 uiBaseRow)
{
    if (!hVObject || uiBaseRow + kWorldShadeLevels > g_worldPaletteCap)
        return;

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
}

// Hand out one 16-row palette block. Recycled blocks win, otherwise the linear high-water mark
// grows. Growing is attempted only when no recycled block exists, so a steady-state scene that
// reuses the same VObject set never touches the GPU.
static UINT16 AllocatePaletteSlot()
{
    // Once the grid has hit its hard cap this frame, every further request is doomed. Bail out
    // before touching the GPU: a failed GrowPaletteGrid creates and uploads a throwaway texture,
    // and a busy sector can ask hundreds of times per frame. The flag is cleared in
    // GPURendererPresent after the frame's instances have been drawn.
    if (g_paletteGridExhausted)
        return kWorldPaletteFail;

    if (!s_freePaletteSlots.empty())
    {
        const UINT16 usSlot = s_freePaletteSlots.back();
        s_freePaletteSlots.pop_back();
        return usSlot;
    }

    if (g_worldPaletteRows + kWorldShadeLevels > g_worldPaletteCap)
    {
        if (g_worldPaletteCap >= kWorldPaletteCapMax ||
            !GrowPaletteGrid(g_worldPaletteCap * 2u))
        {
            g_paletteGridExhausted = true;
            DBGC(0, "[GPU/World] shade grid exhausted (%u rows = %u palettes); sprites fall back to the CPU for the rest of the frame",
                 g_worldPaletteCap, g_worldPaletteCap / kWorldShadeLevels);
            return kWorldPaletteFail;
        }
    }

    const UINT16 usSlot = (UINT16)(g_worldPaletteRows / kWorldShadeLevels);
    g_worldPaletteRows += kWorldShadeLevels;
    return usSlot;
}

UINT16 GPURendererWorldRegisterPalette(HVOBJECT hVObject)
{
    if (!g_worldReady || !hVObject) return kWorldPaletteFail;

    const UINT16 usSlot = AllocatePaletteSlot();
    if (usSlot == kWorldPaletteFail)
    {
        return kWorldPaletteFail;
    }

    // CPU-side only. Registering a palette happens once per VObject and a sector
    // load does hundreds of them at once, so this path must contain ZERO GPU calls:
    // no map, no submit, no wait. The row is written into a plain CPU mirror and
    // flushed to the GPU once per frame by FlushPaletteGridIfDirty().
    // A VObject with no shade tables is not an error: 16bpp/direct-pool objects never
    // build them, and the world pass rejects those separately by atlas format. Fall
    // back to the un-shaded palette across all 16 rows so the sprite still draws in
    // its true colour instead of vanishing.
    WriteVObjectPaletteToGrid(hVObject, (UINT32)usSlot * kWorldShadeLevels);
    return usSlot;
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
    if (!hVObject)
        return;

    auto it = s_PaletteSlotByHandle.find(hVObject);
    if (it != s_PaletteSlotByHandle.end())
    {
        const UINT16 usSlot = it->second;
        s_PaletteSlotByHandle.erase(it);
        if (usSlot != kWorldPaletteFail)
            s_freePaletteSlots.push_back(usSlot);
    }

    // The shade-table cache is keyed by raw pShades[] pointers, and DestroyObjectPaletteTables
    // frees those right after this call. Leaving the keys behind means a future VObject that
    // happens to land on the same address inherits a stale slot and renders with someone else's
    // colours. Only the first 16 tables are ever populated (MAX_SHADE_LEVEL 15).
    for (UINT32 s = 0; s < 16u; ++s)
    {
        if (hVObject->pShades[s])
            s_ShadeTableSlots.erase(hVObject->pShades[s]);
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

    const UINT16 usSlot = AllocatePaletteSlot();
    if (usSlot == kWorldPaletteFail)
    {
        return kWorldPaletteFail;
    }

    UINT16* dst = (UINT16*)g_paletteCPU.data() + (size_t)usSlot * kWorldShadeLevels * 256u;
    for (UINT32 s = 0; s < kWorldShadeLevels; ++s)
    {
        memcpy(dst + (size_t)s * 256u, pShadeTable, 256u * sizeof(UINT16));
    }
    g_paletteDirty = true;

    s_ShadeTableSlots[pShadeTable] = usSlot;
    return usSlot;
}

// ──────────────────────────────────────────────────────────────────────────────
// WorldRenderBridge implementation (sgp side).
//
// TileEngine cannot include SDL headers, so it calls exactly one function and all
// the SDL_GPU / atlas / palette work happens here.
// ──────────────────────────────────────────────────────────────────────────────
void WorldRenderBridgeRefreshPalette(HVOBJECT hVObject)
{
	if (!g_worldReady || !hVObject)
		return;
	auto it = s_PaletteSlotByHandle.find(hVObject);
	if (it == s_PaletteSlotByHandle.end() || it->second == kWorldPaletteFail)
		return;
	WriteVObjectPaletteToGrid(hVObject, (UINT32)it->second * kWorldShadeLevels);
}

bool WorldRenderBridgePush(HVOBJECT hVObject, UINT16 usImageIndex,
	INT16 sXPos, INT16 sYPos, INT16 sZLevel, UINT8 ubShade, UINT8 ubDamageLevel, UINT8 ubElevation, UINT32 uiOutline)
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
	if (usSlot == kWorldPaletteFail) {
		++g_dbgPushPalFail;
		return false;   // palette grid exhausted: the CPU has to draw this one
	}

	const AtlasSpriteDesc* pDesc = nullptr;
	if (!SpriteAtlasManager::Instance().GetSpriteDescByHandle(hVObject, usImageIndex, &pDesc)) {
		++g_dbgPushAtlasMiss;
		return false;   // not in the atlas (16bpp pool, or not uploaded yet): the CPU has to draw it
	}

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
	float fDepthNDC = 0.999f - (fZClamped / 32767.0f) * 0.998f;   // strictly < clear_depth (1.0) so land & top-left tiles always pass depth test

	return GPURendererWorldPush(*pDesc, sXPos, sYPos, fDepthNDC,
	                            (UINT8)((ubShade > 16) ? 16 : ubShade), usSlot, ubDamageLevel, ubElevation, uiOutline);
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
	float fDepthNDC = 0.999f - (fZClamped / 32767.0f) * 0.998f;

	// Dynamic directional silhouette shadow cast onto the ground plane when sunlight is active.
	if (g_lightConstants.fSunParams[3] > 0.05f && pDesc->usWidth > 4 && pDesc->usHeight > 8)
	{
		float fShadowDepth = std::min(0.9985f, fDepthNDC + 0.0005f);
		GPURendererWorldPush(*pDesc, sXPos, sYPos, fShadowDepth, 0, usSlot, 0, 0, 0x40000u);
	}

	// ubShade = 0 because pShadeTable already incorporates the active shade level; ubElevation = 255 (vertical soldier); 0x80000u = enhanced 2.5D character relief
	return GPURendererWorldPush(*pDesc, sXPos, sYPos, fDepthNDC, 0, usSlot, 0, 255, 0x80000u);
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
    std::vector<UIGlassInstance>   constGlass   = std::move(g_uiGlassList);
    g_worldInstances.clear();
    g_worldBatches.clear();
    g_gpuEffects.clear();
    g_uiGlassList.clear();
    // std::move leaves the source with no capacity, so without this the instance
    // vector would reallocate a dozen times EVERY frame as pushes arrive.
    g_worldInstances.reserve(kWorldMaxInstances);
    g_worldBatches.reserve(64);
    g_gpuEffects.reserve(64);
    g_uiGlassList.reserve(64);

    // One GPU wait per frame for every staging buffer the atlas and the palette
    // grid parked since the last frame, instead of one wait per VObject.
    AtlasDeferredFlush(g_dev);
    FlushPaletteGridIfDirty();
    static UINT32 uiWorldFrameNo = 0;
    ++uiWorldFrameNo;
    if ((uiWorldFrameNo % 600u) == 1u && !constWorld.empty())
    {
        DBGC(2, "[GPU/World] frame %u: inst=%u batches=%u acc=%u dir=%u palF=%u atlM=%u nullT=%u full=%u",
             uiWorldFrameNo, (UINT32)constWorld.size(), (UINT32)constBatches.size(),
             g_dbgPushAccepted, g_dbgPushDirect, g_dbgPushPalFail, g_dbgPushAtlasMiss, g_dbgPushNullTex, g_dbgPushFull);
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

    // ── 1. Detect tactical modal pause (empty constWorld while canvas still holds 0x0021 sentinel) ─
    bool bCanvasHasWorldSentinel = false;
    if (constWorld.empty() && g_hasWorldSnap && g_worldSnapTex && g_viewClipBottom > g_viewClipTop && iH > 0 && iW > 0)
    {
        int topY = std::clamp(g_viewClipTop + 20, 0, iH - 1);
        int botY = std::clamp(g_viewClipBottom - 20, topY, iH - 1);
        int hits = 0;
        const uint8_t* pBase = static_cast<const uint8_t*>(pPixels);
        for (int gy = 0; gy < 8; ++gy)
        {
            int y = topY + (botY - topY) * gy / 7;
            const uint16_t* row = reinterpret_cast<const uint16_t*>(pBase + (size_t)y * (size_t)iSrcPitch);
            for (int gx = 0; gx < 8; ++gx)
            {
                int x = (iW * (gx * 2 + 1)) / 16;
                if (row[x] == 0x0021u) ++hits;
            }
        }
        bCanvasHasWorldSentinel = (hits >= 4);
    }

    // Copy the raw B5G6R5 frame into the transfer buffer
    void* mapped = SDL_MapGPUTransferBuffer(g_dev, g_xfer, /*cycle=*/true);
    if (!mapped) { DBGC(0,"[GPU] Map XferBuf: %s", SDL_GetError()); return; }
    PackB5G6R5(pPixels, iSrcPitch, mapped, iW, iH);
    SDL_UnmapGPUTransferBuffer(g_dev, g_xfer);

    // Lazy allocate optional 32-bit BGRA base scene texture before opening the copy pass
    if (g_uiBaseSceneActive && g_uiBaseSceneDirty && !g_uiBaseSceneTex && g_uiBaseSceneW > 0 && g_uiBaseSceneH > 0)
    {
        SDL_GPUTextureCreateInfo btci = {};
        btci.type                 = SDL_GPU_TEXTURETYPE_2D;
        btci.format               = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
        btci.usage                = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        btci.width                = (Uint32)g_uiBaseSceneW;
        btci.height               = (Uint32)g_uiBaseSceneH;
        btci.layer_count_or_depth = 1;
        btci.num_levels           = 1;
        g_uiBaseSceneTex = SDL_CreateGPUTexture(g_dev, &btci);

        SDL_GPUTransferBufferCreateInfo bxci = {};
        bxci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        bxci.size  = (Uint32)((size_t)g_uiBaseSceneW * (size_t)g_uiBaseSceneH * 4u);
        g_uiBaseSceneXfer = SDL_CreateGPUTransferBuffer(g_dev, &bxci);
    }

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

        // Upload Sun Grid occlusion heightmap when dirty (or create fallback 160x160 zeroed)
        if (!g_terrainGridTex || g_terrainGridDirty)
        {
            if (!g_terrainGridTex)
            {
                SDL_GPUTextureCreateInfo tgci = {};
                tgci.type                 = SDL_GPU_TEXTURETYPE_2D;
                tgci.format               = SDL_GPU_TEXTUREFORMAT_R8_UNORM;
                tgci.usage                = SDL_GPU_TEXTUREUSAGE_SAMPLER;
                tgci.width                = g_terrainGridCols;
                tgci.height               = g_terrainGridRows;
                tgci.layer_count_or_depth = 1;
                tgci.num_levels           = 1;
                g_terrainGridTex = SDL_CreateGPUTexture(g_dev, &tgci);
            }
            const Uint32 tgPixels = g_terrainGridCols * g_terrainGridRows;
            if (!g_terrainGridXfer)
            {
                SDL_GPUTransferBufferCreateInfo txt = {};
                txt.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
                txt.size  = tgPixels;
                g_terrainGridXfer = SDL_CreateGPUTransferBuffer(g_dev, &txt);
            }
            if (g_terrainGridTex && g_terrainGridXfer && g_terrainGridCPU.size() >= tgPixels)
            {
                void* mp = SDL_MapGPUTransferBuffer(g_dev, g_terrainGridXfer, true);
                if (mp)
                {
                    memcpy(mp, g_terrainGridCPU.data(), tgPixels);
                    SDL_UnmapGPUTransferBuffer(g_dev, g_terrainGridXfer);
                    SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
                    SDL_GPUTextureTransferInfo src = {};
                    src.transfer_buffer = g_terrainGridXfer;
                    src.pixels_per_row  = g_terrainGridCols;
                    src.rows_per_layer  = g_terrainGridRows;
                    SDL_GPUTextureRegion dst = {};
                    dst.texture = g_terrainGridTex;
                    dst.w       = g_terrainGridCols;
                    dst.h       = g_terrainGridRows;
                    dst.d       = 1;
                    SDL_UploadToGPUTexture(cp, &src, &dst, false);
                    SDL_EndGPUCopyPass(cp);
                }
            }
            g_terrainGridDirty = false;
        }
        if (!g_sunGridTex || g_sunGridDirty)
        {
            if (g_sunGridCPU.empty())
            {
                g_sunGridCols = 160;
                g_sunGridRows = 160;
                g_sunGridCPU.assign(160 * 160, 0);
            }
            if (!g_sunGridTex)
            {
                SDL_GPUTextureCreateInfo sgci = {};
                sgci.type                 = SDL_GPU_TEXTURETYPE_2D;
                sgci.format               = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
                sgci.usage                = SDL_GPU_TEXTUREUSAGE_SAMPLER;
                sgci.width                = g_sunGridCols;
                sgci.height               = g_sunGridRows;
                sgci.layer_count_or_depth = 1;
                sgci.num_levels           = 1;
                g_sunGridTex = SDL_CreateGPUTexture(g_dev, &sgci);
            }
            const Uint32 sgPixels = g_sunGridCols * g_sunGridRows;
            const Uint32 sgBytes  = sgPixels * 4u;
            if (!g_sunGridXfer)
            {
                SDL_GPUTransferBufferCreateInfo sxt = {};
                sxt.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
                sxt.size  = sgBytes;
                g_sunGridXfer = SDL_CreateGPUTransferBuffer(g_dev, &sxt);
            }
            if (g_sunGridTex && g_sunGridXfer)
            {
                void* mp = SDL_MapGPUTransferBuffer(g_dev, g_sunGridXfer, /*cycle=*/true);
                if (mp)
                {
                    uint8_t* dst = (uint8_t*)mp;
                    for (Uint32 p = 0; p < sgPixels; ++p)
                    {
                        uint8_t v = g_sunGridCPU[p];
                        uint8_t w = (p < g_wallGridCPU.size()) ? g_wallGridCPU[p] : 0;
                        dst[p * 4 + 0] = v;
                        dst[p * 4 + 1] = w;
                        dst[p * 4 + 2] = 0;
                        dst[p * 4 + 3] = 255;
                    }
                    SDL_UnmapGPUTransferBuffer(g_dev, g_sunGridXfer);
                    SDL_GPUTextureTransferInfo ti = {};
                    ti.transfer_buffer = g_sunGridXfer;
                    ti.pixels_per_row  = g_sunGridCols;
                    ti.rows_per_layer  = g_sunGridRows;
                    SDL_GPUTextureRegion reg = {};
                    reg.texture = g_sunGridTex;
                    reg.w       = g_sunGridCols;
                    reg.h       = g_sunGridRows;
                    reg.d       = 1;
                    SDL_UploadToGPUTexture(cp, &ti, &reg, /*cycle=*/false);
                }
            }
            g_sunGridDirty = false;
        }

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

        if (g_uiBaseSceneActive && g_uiBaseSceneDirty && g_uiBaseSceneTex && g_uiBaseSceneXfer && !g_uiBaseSceneCPU.empty())
        {
            void* mb = SDL_MapGPUTransferBuffer(g_dev, g_uiBaseSceneXfer, /*cycle=*/true);
            if (mb)
            {
                memcpy(mb, g_uiBaseSceneCPU.data(), g_uiBaseSceneCPU.size());
                SDL_UnmapGPUTransferBuffer(g_dev, g_uiBaseSceneXfer);
                SDL_GPUTextureTransferInfo bti = {};
                bti.transfer_buffer = g_uiBaseSceneXfer;
                bti.pixels_per_row  = (Uint32)g_uiBaseSceneW;
                bti.rows_per_layer  = (Uint32)g_uiBaseSceneH;
                SDL_GPUTextureRegion breg = {};
                breg.texture = g_uiBaseSceneTex;
                breg.w       = (Uint32)g_uiBaseSceneW;
                breg.h       = (Uint32)g_uiBaseSceneH;
                breg.d       = 1;
                SDL_UploadToGPUTexture(cp, &bti, &breg, /*cycle=*/true);
            }
            g_uiBaseSceneDirty = false;
        }

        if (g_uiGlassInstXfer && g_uiGlassInstBuf && !constGlass.empty())
        {
            const Uint32 uiGlassBytes = (Uint32)(constGlass.size() * sizeof(UIGlassInstance));
            void* mg = SDL_MapGPUTransferBuffer(g_dev, g_uiGlassInstXfer, /*cycle=*/true);
            if (mg)
            {
                memcpy(mg, constGlass.data(), uiGlassBytes);
                SDL_UnmapGPUTransferBuffer(g_dev, g_uiGlassInstXfer);
                SDL_GPUTransferBufferLocation loc = {};
                loc.transfer_buffer = g_uiGlassInstXfer;
                loc.offset          = 0;
                SDL_GPUBufferRegion reg = {};
                reg.buffer = g_uiGlassInstBuf;
                reg.offset = 0;
                reg.size   = uiGlassBytes;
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
    if (!EnsureWorldDepthTexture(swapW, swapH) || !EnsureHDRTargets(swapW, swapH)) {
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

    // ── 6. Render pass 1: backdrop + canvas + world sprites -> HDR scene ─────
    SDL_GPUColorTargetInfo ct = {};
    ct.texture    = g_hdrSceneTex;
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
    if (!constWorld.empty() && g_hasSectorGround && g_terrainPipe && g_sectorGroundTex && g_sunGridTex && g_cloudTex) {
        SDL_BindGPUGraphicsPipeline(rp, g_terrainPipe);
        float qRect[4] = { -1.0f, 1.0f, 1.0f, -1.0f };
        SDL_PushGPUVertexUniformData(cmd, 0, qRect, sizeof(qRect));
        SDL_PushGPUFragmentUniformData(cmd, 0, &g_lightConstants, sizeof(g_lightConstants));
        float tConsts[4] = { (float)iW, (float)iH, 0.0f, 0.0f };
        SDL_PushGPUFragmentUniformData(cmd, 1, tConsts, sizeof(tConsts));
        SDL_GPUTextureSamplerBinding tBindings[3] = {
            { g_sectorGroundTex, g_samplerLinear },
            { g_sunGridTex,      g_samplerLinear },
            { g_cloudTex,        g_samplerLinear }
        };
        SDL_BindGPUFragmentSamplers(rp, 0, tBindings, 3);
        SDL_DrawGPUPrimitives(rp, 4, 1, 0, 0);
    }
    if (!constWorld.empty() && g_grassPipe && g_terrainGridTex && g_sunGridTex && g_sectorGroundTex) {
        SDL_BindGPUGraphicsPipeline(rp, g_grassPipe);
        float windStr = 0.95f + g_lightConstants.fPadding[1] * 1.15f;
        float gvsConsts[12 + 64] = {
            g_lightConstants.fCamParams[0], g_lightConstants.fCamParams[1],
            g_lightConstants.fCamParams[2], g_lightConstants.fCamParams[3],
            (float)iW, (float)iH, g_lightConstants.fPadding[0], windStr,
            g_lightConstants.fSunColor[0], g_lightConstants.fSunColor[1],
            g_lightConstants.fSunColor[2], g_lightConstants.fSunColor[3]
        };
        memcpy(&gvsConsts[12], g_grassTramplers, sizeof(g_grassTramplers));
        SDL_PushGPUVertexUniformData(cmd, 0, gvsConsts, sizeof(gvsConsts));
        g_grassTramplerCount = 0;
        memset(g_grassTramplers, 0, sizeof(g_grassTramplers));
        float gpsConsts[8] = {
            g_lightConstants.fSunColor[0], g_lightConstants.fSunColor[1],
            g_lightConstants.fSunColor[2], g_lightConstants.fSunParams[3],
            g_lightConstants.fAmbient[0], g_lightConstants.fAmbient[1],
            g_lightConstants.fAmbient[2], g_lightConstants.fAmbient[3]
        };
        SDL_PushGPUFragmentUniformData(cmd, 0, gpsConsts, sizeof(gpsConsts));
        SDL_GPUTextureSamplerBinding gvBindings[3] = {
            { g_terrainGridTex,  g_samplerLinear },
            { g_sunGridTex,      g_samplerLinear },
            { g_sectorGroundTex, g_samplerLinear }
        };
        SDL_BindGPUVertexSamplers(rp, 0, gvBindings, 3);
        SDL_DrawGPUPrimitives(rp, 5, 20736, 0, 0);
    }
    if (!constWorld.empty() && g_wall3dPipe && !g_wall3dList.empty()) {
        if (!g_wall3dBuf) {
            SDL_GPUBufferCreateInfo bci = {};
            bci.usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ;
            bci.size  = kMaxWall3D * sizeof(Wall3DInstance);
            g_wall3dBuf = SDL_CreateGPUBuffer(g_dev, &bci);
        }
        if (!g_wall3dXfer) {
            SDL_GPUTransferBufferCreateInfo tci = {};
            tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            tci.size  = kMaxWall3D * sizeof(Wall3DInstance);
            g_wall3dXfer = SDL_CreateGPUTransferBuffer(g_dev, &tci);
        }
        if (g_wall3dBuf && g_wall3dXfer) {
            Uint32 bytes = (Uint32)(g_wall3dList.size() * sizeof(Wall3DInstance));
            void* mp = SDL_MapGPUTransferBuffer(g_dev, g_wall3dXfer, true);
            if (mp) {
                memcpy(mp, g_wall3dList.data(), bytes);
                SDL_UnmapGPUTransferBuffer(g_dev, g_wall3dXfer);
                SDL_EndGPURenderPass(rp);
                SDL_GPUCopyPass* wcp = SDL_BeginGPUCopyPass(cmd);
                SDL_GPUTransferBufferLocation src = { g_wall3dXfer, 0 };
                SDL_GPUBufferRegion dst = { g_wall3dBuf, 0, bytes };
                SDL_UploadToGPUBuffer(wcp, &src, &dst, false);
                SDL_EndGPUCopyPass(wcp);
                SDL_GPUColorTargetInfo ctLoad = ct;
                ctLoad.load_op = SDL_GPU_LOADOP_LOAD;
                SDL_GPUDepthStencilTargetInfo dtiLoad = *pDti;
                dtiLoad.load_op = SDL_GPU_LOADOP_LOAD;
                rp = SDL_BeginGPURenderPass(cmd, &ctLoad, 1, pDti ? &dtiLoad : nullptr);
            }
            SDL_BindGPUGraphicsPipeline(rp, g_wall3dPipe);
            float wvsConsts[8] = {
                g_lightConstants.fCamParams[0], g_lightConstants.fCamParams[1],
                g_lightConstants.fCamParams[2], g_lightConstants.fCamParams[3],
                (float)iW, (float)iH, 0.0f, 0.0f
            };
            SDL_PushGPUVertexUniformData(cmd, 0, wvsConsts, sizeof(wvsConsts));
            SDL_PushGPUFragmentUniformData(cmd, 0, &g_lightConstants, sizeof(g_lightConstants));
            SDL_BindGPUVertexStorageBuffers(rp, 0, &g_wall3dBuf, 1);
            SDL_DrawGPUPrimitives(rp, 36, (Uint32)g_wall3dList.size(), 0, 0);
        }
        g_wall3dList.clear();
    }
    SDL_BindGPUGraphicsPipeline(rp, g_pipe);

    const bool bHasCustomBase = (constWorld.empty() && g_uiBaseSceneActive && g_uiBaseSceneTex != nullptr);
    const bool bUseSplitOLED  = (!constGlass.empty()) || bHasCustomBase;

    // (a) Optional custom 32-bit BGRA base scene (dynamic themed wallpaper / strategic / menu art)
    {
        // Drive main-menu slideshow from the same folder convention as other themed screens:
        // Themes/<theme>/main_menu/* or Themes/<theme>/bg_main_menu/*
        std::string desiredThemeBg;
        if (g_uiThemeId > 0)
        {
            bool isSlide = false;
            desiredThemeBg = ResolveBackdropSlidePath("bg_main_menu", &isSlide);
            if (!isSlide)
            {
                // Legacy single-file fallback.
                static const char* kMenuBgExtensions[] = { ".png", ".jpg", ".jpeg" };
                const std::string basePath = std::string("Themes/") + WorldRenderBridgeGetUIThemeName() + "/bg_main_menu";
                for (const char* ext : kMenuBgExtensions)
                {
                    const std::string candidate = basePath + ext;
                    std::error_code ec;
                    if (std::filesystem::exists(candidate, ec))
                    {
                        desiredThemeBg = candidate;
                        break;
                    }
                }
            }
        }

        if (desiredThemeBg != g_uiThemeBgPath)
            g_uiThemeBgDirty = true;

        if (g_uiThemeBgDirty && g_dev) {
            g_uiThemeBgDirty = false;
            if (g_uiThemeBgTex) {
                SDL_WaitForGPUIdle(g_dev);
                SDL_ReleaseGPUTexture(g_dev, g_uiThemeBgTex);
                g_uiThemeBgTex = nullptr;
            }
            g_uiThemeBgPath = desiredThemeBg;
            if (!g_uiThemeBgPath.empty()) {
                int tw = 0, th = 0, tc = 0;
                uint8_t* tpix = stbi_load(g_uiThemeBgPath.c_str(), &tw, &th, &tc, 4);
                if (tpix && tw > 0 && th > 0) {
                    SDL_GPUTextureCreateInfo ttci = {};
                    ttci.type = SDL_GPU_TEXTURETYPE_2D;
                    ttci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
                    ttci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
                    ttci.width = (Uint32)tw;
                    ttci.height = (Uint32)th;
                    ttci.layer_count_or_depth = 1;
                    ttci.num_levels = 1;
                    g_uiThemeBgTex = SDL_CreateGPUTexture(g_dev, &ttci);
                    if (g_uiThemeBgTex) {
                        Uint32 bsz = (Uint32)tw * (Uint32)th * 4u;
                        SDL_GPUTransferBufferCreateInfo tbci = { SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, bsz, 0 };
                        SDL_GPUTransferBuffer* tx = SDL_CreateGPUTransferBuffer(g_dev, &tbci);
                        if (tx) {
                            void* mp = SDL_MapGPUTransferBuffer(g_dev, tx, false);
                            if (mp) {
                                memcpy(mp, tpix, bsz);
                                SDL_UnmapGPUTransferBuffer(g_dev, tx);
                                SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
                                SDL_GPUTextureTransferInfo src = { tx, 0, (Uint32)tw, (Uint32)th };
                                SDL_GPUTextureRegion dst = { g_uiThemeBgTex, 0, 0, 0, 0, 0, (Uint32)tw, (Uint32)th, 1 };
                                SDL_UploadToGPUTexture(cp, &src, &dst, false);
                                SDL_EndGPUCopyPass(cp);
                            }
                            SDL_ReleaseGPUTransferBuffer(g_dev, tx);
                        }
                    }
                }
                if (tpix) stbi_image_free(tpix);
            }
        }
    }
    if (bHasCustomBase && g_uiBaseDst[2] > 0.0f && g_uiBaseDst[3] > 0.0f && iW > 0 && iH > 0) {
        auto computeBaseNdc = [&](int srcW, int srcH, bool isFullscreen, const float* dstRect, float extraZoom, float outNdc[4]) {
            if (isFullscreen && srcW > 0 && srcH > 0) {
                const float srcAsp = (float)srcW / (float)srcH;
                const float dstAsp = fw / fh;
                const float t      = (float)SDL_GetTicks() * 0.001f;
                const float zoom   = 1.045f + extraZoom + 0.022f * sinf(t * 0.14f);
                const float panX   = 0.018f * cosf(t * 0.09f);
                const float panY   = 0.014f * sinf(t * 0.11f);
                const float scaleX = (srcAsp > dstAsp) ? ((srcAsp / dstAsp) * zoom) : zoom;
                const float scaleY = (srcAsp > dstAsp) ? zoom : ((dstAsp / srcAsp) * zoom);
                outNdc[0] = -scaleX + panX;
                outNdc[1] =  scaleY + panY;
                outNdc[2] =  scaleX + panX;
                outNdc[3] = -scaleY + panY;
            } else {
                float x0 = ndc[0] + (ndc[2] - ndc[0]) * (dstRect[0] / (float)iW);
                float x1 = ndc[0] + (ndc[2] - ndc[0]) * ((dstRect[0] + dstRect[2]) / (float)iW);
                float y0 = ndc[1] + (ndc[3] - ndc[1]) * (dstRect[1] / (float)iH);
                float y1 = ndc[1] + (ndc[3] - ndc[1]) * ((dstRect[1] + dstRect[3]) / (float)iH);
                outNdc[0] = x0; outNdc[1] = y0; outNdc[2] = x1; outNdc[3] = y1;
            }
        };

        float rawT = 1.0f;
        if (g_uiPrevBaseSceneTex && g_uiBaseTransitionStartMs > 0) {
            const Uint64 elapsed = SDL_GetTicks() - g_uiBaseTransitionStartMs;
            rawT = (elapsed < kBaseTransitionDurationMs) ? ((float)elapsed / (float)kBaseTransitionDurationMs) : 1.0f;
        }

        if (rawT < 1.0f && g_uiPrevBaseSceneTex && g_baseFadePipe) {
            const float smoothT = rawT * rawT * (3.0f - 2.0f * rawT);

            // 1) Draw outgoing backdrop softly drifting deeper
            float prevNdc[4];
            computeBaseNdc(g_uiPrevBaseSceneW, g_uiPrevBaseSceneH, g_uiPrevBaseThemedFullscreen, g_uiPrevBaseDst, 0.030f * smoothT, prevNdc);
            SDL_GPUTextureSamplerBinding pbsb = { g_uiPrevBaseSceneTex, g_samplerLinear };
            SDL_BindGPUFragmentSamplers(rp, 0, &pbsb, 1);
            SDL_PushGPUVertexUniformData(cmd, 0, prevNdc, sizeof(prevNdc));
            SDL_DrawGPUPrimitives(rp, 4, 1, 0, 0);

            // 2) Crossfade incoming backdrop with subtle zoom-in and cinematic transition vignette
            float curNdc[4];
            computeBaseNdc(g_uiBaseSceneW, g_uiBaseSceneH, g_uiBaseThemedFullscreen, g_uiBaseDst, 0.055f * (1.0f - smoothT), curNdc);
            SDL_BindGPUGraphicsPipeline(rp, g_baseFadePipe);
            SDL_GPUTextureSamplerBinding bsb = { g_uiBaseSceneTex ? g_uiBaseSceneTex : g_uiThemeBgTex, g_samplerLinear };
            SDL_BindGPUFragmentSamplers(rp, 0, &bsb, 1);
            SDL_PushGPUVertexUniformData(cmd, 0, curNdc, sizeof(curNdc));
            BaseFadeConstants bfc = { smoothT, sinf(smoothT * 3.14159265f) * 0.42f, { 0.0f, 0.0f } };
            SDL_PushGPUFragmentUniformData(cmd, 0, &bfc, sizeof(bfc));
            SDL_DrawGPUPrimitives(rp, 4, 1, 0, 0);
            SDL_BindGPUGraphicsPipeline(rp, g_pipe);
        } else {
            float baseNdc[4];
            computeBaseNdc(g_uiBaseSceneW, g_uiBaseSceneH, g_uiBaseThemedFullscreen, g_uiBaseDst, 0.0f, baseNdc);
            SDL_GPUTextureSamplerBinding bsb = { g_uiBaseSceneTex ? g_uiBaseSceneTex : g_uiThemeBgTex, g_samplerLinear };
            SDL_BindGPUFragmentSamplers(rp, 0, &bsb, 1);
            SDL_PushGPUVertexUniformData(cmd, 0, baseNdc, sizeof(baseNdc));
            SDL_DrawGPUPrimitives(rp, 4, 1, 0, 0);
        }
    }

    // (a2) Backdrop: fullscreen quad, linear sampler, covers the whole swapchain (only if set).
    if (g_backdropTex) {
        float full[4] = { -1.0f, 1.0f, 1.0f, -1.0f };  // left, top, right, bottom (NDC, Y-up)
        SDL_GPUTextureSamplerBinding bsb = { g_backdropTex, g_samplerLinear };
        SDL_BindGPUFragmentSamplers(rp, 0, &bsb, 1);
        SDL_PushGPUVertexUniformData(cmd, 0, full, sizeof(full));
        SDL_DrawGPUPrimitives(rp, 4, 1, 0, 0);
    }

    // (b) Game canvas: letterboxed quad, nearest sampler (crisp pixels).
    // When OLED glass panels are active on non-world screens or full-height HUD, g_tex is composited
    // AFTER the glass pass by g_uiOverlayPipe so sentinel 0x0021 cleanly reveals frosted glass & base art.
    if ((!g_worldSolo || constWorld.empty()) && !bUseSplitOLED)
    {
        if (g_uiOverlayPipe)
            SDL_BindGPUGraphicsPipeline(rp, g_uiOverlayPipe);
        SDL_GPUTextureSamplerBinding tsb = { g_tex, g_uiOverlayPipe ? g_samplerLinear : g_sampler };
        SDL_BindGPUFragmentSamplers(rp, 0, &tsb, 1);
        SDL_PushGPUVertexUniformData(cmd, 0, ndc, sizeof(ndc));
        SDL_DrawGPUPrimitives(rp, 4, 1, 0, 0);
        if (g_uiOverlayPipe && g_pipe)
            SDL_BindGPUGraphicsPipeline(rp, g_pipe);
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
    {
        float sx = 2.0f * g_lightConstants.fSunParams[0] - 2.0f * g_lightConstants.fSunParams[1];
        float sy = g_lightConstants.fSunParams[0] + g_lightConstants.fSunParams[1];
        float slen = sqrtf(sx * sx + sy * sy);
        if (slen > 0.0001f) { sx /= slen; sy /= slen; } else { sx = 0.707f; sy = 0.707f; }
        float shadowLen = std::clamp(18.0f / std::max(0.40f, g_lightConstants.fSunParams[2]), 8.0f, 36.0f);
        vsc.fShadowDx = -sx * shadowLen;
        vsc.fShadowDy = -sy * shadowLen * 0.65f;
    }

    // Compute tactical world scissor rectangle in swapchain pixels so bottom tactical UI panel is never overwritten
    SDL_Rect fullScissor = { 0, 0, (int)swapW, (int)swapH };
    SDL_Rect worldScissor = fullScissor;
    if (g_viewClipBottom > g_viewClipTop && iH > 0 && iViewW > 0 && iViewH > 0)
    {
        int topClamped = std::clamp(g_viewClipTop, 0, iH);
        int botClamped = std::clamp(g_viewClipBottom, topClamped, iH);
        int sy0 = iViewY + (int)((float)topClamped * (float)iViewH / (float)iH);
        int sy1 = iViewY + (int)((float)botClamped * (float)iViewH / (float)iH + 0.5f);
        int sx0 = std::clamp(iViewX, 0, (int)swapW);
        int sx1 = std::clamp(iViewX + iViewW, sx0, (int)swapW);
        sy0 = std::clamp(sy0, 0, (int)swapH);
        sy1 = std::clamp(sy1, sy0, (int)swapH);
        worldScissor = { sx0, sy0, std::max(1, sx1 - sx0), std::max(1, sy1 - sy0) };
    }

    // (c) World sprites: same pass, composited over the canvas. Off by default, and
    //     gated on readiness, so a failure anywhere above leaves Phase 1 untouched.
    //     Solo mode forces the pass on even when it is otherwise disabled, because the
    //     whole point is to look at the GPU output with nothing underneath it.
    if ((g_worldEnabled || g_worldSolo) && g_worldReady && !constWorld.empty() && !constBatches.empty())
    {
        SDL_SetGPUScissor(rp, &worldScissor);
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

            if (!bUseDirect)
            {
                SDL_GPUTextureSamplerBinding tsb[4] = {
                    { batch.pPageTexture, g_sampler },
                    { g_worldPaletteTex,  g_sampler },
                    { g_sunGridTex ? g_sunGridTex : g_worldPaletteTex, g_samplerLinear },
                    { g_cloudTex ? g_cloudTex : g_worldPaletteTex, g_samplerLinearRepeat ? g_samplerLinearRepeat : g_samplerLinear },
                };
                SDL_BindGPUFragmentSamplers(rp, 0, tsb, 4);
                SDL_PushGPUFragmentUniformData(cmd, 0, &psc, sizeof(psc));
                SDL_PushGPUFragmentUniformData(cmd, 1, &g_lightConstants, sizeof(g_lightConstants));
            }
            else
            {
                SDL_GPUTextureSamplerBinding tsb[4] = {
                    { batch.pPageTexture, g_samplerLinear },
                    { g_sunGridTex ? g_sunGridTex : batch.pPageTexture, g_samplerLinear },
                    { g_cloudTex ? g_cloudTex : batch.pPageTexture, g_samplerLinearRepeat ? g_samplerLinearRepeat : g_samplerLinear },
                    { batch.pNormalTexture ? batch.pNormalTexture : batch.pPageTexture, g_samplerLinear },
                };
                SDL_BindGPUFragmentSamplers(rp, 0, tsb, 4);
                SDL_PushGPUFragmentUniformData(cmd, 0, &g_lightConstants, sizeof(g_lightConstants));
            }
            SDL_DrawGPUPrimitives(rp, 4, batch.instanceCount, 0, batch.firstInstance);
        }

        // Draw queued 3D meshes in the same world pass (depth-tested when depth is enabled)
        if (g_mesh3DPipe && !g_mesh3DDraws.empty())
        {
            SDL_BindGPUGraphicsPipeline(rp, g_mesh3DPipe);
            SDL_PushGPUFragmentUniformData(cmd, 0, &g_lightConstants, sizeof(g_lightConstants));
            for (const auto& md : g_mesh3DDraws)
            {
                auto itM = g_meshResources.find(md.hMesh);
                if (itM == g_meshResources.end()) continue;
                const GPUMeshResource& mr = itM->second;
                SDL_GPUBufferBinding vbb = { mr.vb, 0 };
                SDL_GPUBufferBinding ibb = { mr.ib, 0 };
                SDL_BindGPUVertexBuffers(rp, 0, &vbb, 1);
                SDL_BindGPUIndexBuffer(rp, &ibb, SDL_GPU_INDEXELEMENTSIZE_16BIT);

                SDL_GPUTexture* boundTex = md.texOverride ? md.texOverride : (mr.tex ? mr.tex : EnsureDefaultWhiteTex());
                SDL_GPUTextureSamplerBinding msb = { boundTex, g_samplerLinear };
                SDL_BindGPUFragmentSamplers(rp, 0, &msb, 1);

                MeshVSConstants mvc = {};
                mvc.ndc_rect[0]     = vsc.fNdcX0;
                mvc.ndc_rect[1]     = vsc.fNdcY0;
                mvc.ndc_rect[2]     = vsc.fNdcX1;
                mvc.ndc_rect[3]     = vsc.fNdcY1;
                mvc.canvas_size[0]  = vsc.fCanvasW;
                mvc.canvas_size[1]  = vsc.fCanvasH;
                mvc.world_origin[0] = md.worldX;
                mvc.world_origin[1] = md.worldY;
                mvc.model_params[0] = md.yawRad;
                mvc.model_params[1] = md.scale;
                mvc.model_params[2] = md.depthNDC;
                mvc.model_params[3] = 0.0005f;
                memcpy(mvc.tint_color, md.tint, sizeof(mvc.tint_color));
                SDL_PushGPUVertexUniformData(cmd, 0, &mvc, sizeof(mvc));

                BoneConstants bc = {};
                if (md.useSkinning && !md.boneMats.empty())
                {
                    bc.skin_params[0] = 1.0f;
                    const size_t maxFloats = sizeof(bc.bones) / sizeof(float);
                    const size_t copyCount = (md.boneMats.size() < maxFloats) ? md.boneMats.size() : maxFloats;
                    memcpy(bc.bones, md.boneMats.data(), copyCount * sizeof(float));
                }
                SDL_PushGPUVertexUniformData(cmd, 1, &bc, sizeof(bc));

                SDL_DrawGPUIndexedPrimitives(rp, mr.indexCount, 1, 0, 0, 0);
            }
        }
        SDL_SetGPUScissor(rp, &fullScissor);
    }
    else if (bCanvasHasWorldSentinel && g_worldSnapTex && !bHasCustomBase)
    {
        // Tactical UI pause / modal dialog: preserve the last GPU world frame under the dialog.
        // Never do this when a custom base scene (strategic wallpaper / menu art) owns the screen.
        float fullSnap[4] = { -1.0f, 1.0f, 1.0f, -1.0f };
        SDL_SetGPUScissor(rp, bUseSplitOLED ? &fullScissor : &worldScissor);
        SDL_BindGPUGraphicsPipeline(rp, g_pipe);
        SDL_GPUTextureSamplerBinding ssb = { g_worldSnapTex, g_sampler };
        SDL_BindGPUFragmentSamplers(rp, 0, &ssb, 1);
        SDL_PushGPUVertexUniformData(cmd, 0, fullSnap, sizeof(fullSnap));
        SDL_DrawGPUPrimitives(rp, 4, 1, 0, 0);
        SDL_SetGPUScissor(rp, &fullScissor);
    }

    SDL_EndGPURenderPass(rp);

    // ── 7. Pass 2: Procedural Effects & Debris (with Screen-Space Refraction) ─
    if (g_effectPipe && g_effectInstBuf && !constEffects.empty() && g_refractCopyTex)
    {
        SDL_GPUCopyPass* rcp = SDL_BeginGPUCopyPass(cmd);
        if (rcp) {
            SDL_GPUTextureLocation srcLoc = {};
            srcLoc.texture = g_hdrSceneTex;
            SDL_GPUTextureLocation dstLoc = {};
            dstLoc.texture = g_refractCopyTex;
            SDL_CopyGPUTextureToTexture(rcp, &srcLoc, &dstLoc, swapW, swapH, 1, false);
            SDL_EndGPUCopyPass(rcp);
        }

        SDL_GPUColorTargetInfo ect = {};
        ect.texture  = g_hdrSceneTex;
        ect.load_op  = SDL_GPU_LOADOP_LOAD;
        ect.store_op = SDL_GPU_STOREOP_STORE;

        SDL_GPUDepthStencilTargetInfo edti = {};
        SDL_GPUDepthStencilTargetInfo* pEdti = nullptr;
        if (g_worldDepthEnabled && g_worldDepthTex) {
            edti.texture          = g_worldDepthTex;
            edti.load_op          = SDL_GPU_LOADOP_LOAD;
            edti.store_op         = SDL_GPU_STOREOP_DONT_CARE;
            edti.stencil_load_op  = SDL_GPU_LOADOP_DONT_CARE;
            edti.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
            pEdti = &edti;
        }

        SDL_GPURenderPass* erp = SDL_BeginGPURenderPass(cmd, &ect, 1, pEdti);
        if (erp) {
            SDL_SetGPUScissor(erp, &worldScissor);
            SDL_GPUBufferBinding ebb = {};
            ebb.buffer = g_effectInstBuf;
            ebb.offset = 0;
            SDL_BindGPUVertexBuffers(erp, 0, &ebb, 1);
            SDL_BindGPUGraphicsPipeline(erp, g_effectPipe);

            SDL_GPUTextureSamplerBinding esb = { g_refractCopyTex, g_samplerLinear };
            SDL_BindGPUFragmentSamplers(erp, 0, &esb, 1);

            EffectPSConstants epsc = { { 1.0f / fw, 1.0f / fh }, { 0.0f, 0.0f } };
            SDL_PushGPUVertexUniformData(cmd, 0, &vsc, sizeof(vsc));
            SDL_PushGPUFragmentUniformData(cmd, 0, &epsc, sizeof(epsc));
            SDL_DrawGPUPrimitives(erp, 4, (Uint32)constEffects.size(), 0, 0);
            SDL_EndGPURenderPass(erp);
        }
    }

    // ── 7a. Pass 2a: Frosted Dark OLED Glass Panels & HUD Bars ──────────────
    if (g_uiGlassPipe && g_uiGlassInstBuf && !constGlass.empty() && g_refractCopyTex)
    {
        if (constEffects.empty())
        {
            SDL_GPUCopyPass* rcp = SDL_BeginGPUCopyPass(cmd);
            if (rcp) {
                SDL_GPUTextureLocation srcLoc = {};
                srcLoc.texture = g_hdrSceneTex;
                SDL_GPUTextureLocation dstLoc = {};
                dstLoc.texture = g_refractCopyTex;
                SDL_CopyGPUTextureToTexture(rcp, &srcLoc, &dstLoc, swapW, swapH, 1, false);
                SDL_EndGPUCopyPass(rcp);
            }
        }

        SDL_GPUColorTargetInfo gct = {};
        gct.texture  = g_hdrSceneTex;
        gct.load_op  = SDL_GPU_LOADOP_LOAD;
        gct.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPURenderPass* grp = SDL_BeginGPURenderPass(cmd, &gct, 1, nullptr);
        if (grp) {
            SDL_SetGPUScissor(grp, &fullScissor);
            SDL_GPUBufferBinding gbb = {};
            gbb.buffer = g_uiGlassInstBuf;
            gbb.offset = 0;
            SDL_BindGPUVertexBuffers(grp, 0, &gbb, 1);
            SDL_BindGPUGraphicsPipeline(grp, g_uiGlassPipe);
            SDL_GPUTextureSamplerBinding gsb = { g_refractCopyTex, g_samplerLinear };
            SDL_BindGPUFragmentSamplers(grp, 0, &gsb, 1);

            const float timeSec = (float)SDL_GetTicks() * 0.001f;
            UIGlassVSConstants gvsc = { { ndc[0], ndc[1], ndc[2], ndc[3] }, { (float)iW, (float)iH }, timeSec, 0.0f };
            UIGlassPSConstants gpsc = { { 1.0f / fw, 1.0f / fh }, timeSec, 0.0f };
            SDL_PushGPUVertexUniformData(cmd, 0, &gvsc, sizeof(gvsc));
            SDL_PushGPUFragmentUniformData(cmd, 0, &gpsc, sizeof(gpsc));
            SDL_DrawGPUPrimitives(grp, 4, (Uint32)constGlass.size(), 0, 0);
            SDL_EndGPURenderPass(grp);
        }
    }

    // CPU UI Overlay (buttons, text, portraits, items, cursor) is deferred to Pass 5 (after Tonemap/CAS/SSAO)
    // so 1px chat/clock fonts never shimmer or pick up world SSAO/CAS/bloom from moving map tiles underneath.

    // Snapshot the live tactical HDR scene so modal dialogs (ESC / Save / Load) keep the sector
    // behind them. A full 3440x1440 RGBA16F copy is ~40 MB of PCIe traffic, and doing it on every
    // tactical frame was pure waste: the snapshot is only ever consumed once a modal actually
    // opens, and a few frames of staleness behind a dialog are invisible. Refresh it on the first
    // frame and then every kWorldSnapInterval frames.
    static constexpr Uint32 kWorldSnapInterval = 8u;
    static Uint32 s_worldSnapTick = 0u;
    const bool bWorldSnapDue = (!g_hasWorldSnap) || ((s_worldSnapTick++ % kWorldSnapInterval) == 0u);
    if (!constWorld.empty() && g_worldSnapTex && bWorldSnapDue)
    {
        SDL_GPUCopyPass* scp = SDL_BeginGPUCopyPass(cmd);
        if (scp) {
            SDL_GPUTextureLocation srcLoc = {};
            srcLoc.texture = g_hdrSceneTex;
            SDL_GPUTextureLocation dstLoc = {};
            dstLoc.texture = g_worldSnapTex;
            SDL_CopyGPUTextureToTexture(scp, &srcLoc, &dstLoc, swapW, swapH, 1, false);
            SDL_EndGPUCopyPass(scp);
            g_hasWorldSnap = true;
        }
    }

    // ── 8. Pass 3: Half-res Bloom Extract + Separable Blur ──────────────────
    const float fullNdc[4] = { -1.0f, 1.0f, 1.0f, -1.0f };
    if (g_bloomPipe && g_bloomTexA && g_bloomTexB)
    {
        const Uint32 bw = (swapW > 1) ? (swapW / 2) : 1;
        const Uint32 bh = (swapH > 1) ? (swapH / 2) : 1;

        auto runBloomPass = [&](SDL_GPUTexture* srcTex, SDL_GPUTexture* dstTex, float texW, float texH, float mode) {
            SDL_GPUColorTargetInfo bct = {};
            bct.texture  = dstTex;
            bct.load_op  = SDL_GPU_LOADOP_DONT_CARE;
            bct.store_op = SDL_GPU_STOREOP_STORE;
            SDL_GPURenderPass* brp = SDL_BeginGPURenderPass(cmd, &bct, 1, nullptr);
            if (brp) {
                SDL_BindGPUGraphicsPipeline(brp, g_bloomPipe);
                SDL_GPUTextureSamplerBinding bsb = { srcTex, g_samplerLinear };
                SDL_BindGPUFragmentSamplers(brp, 0, &bsb, 1);
                BloomParams bp = { { 1.0f / texW, 1.0f / texH }, 1.0f, mode };
                SDL_PushGPUVertexUniformData(cmd, 0, fullNdc, sizeof(fullNdc));
                SDL_PushGPUFragmentUniformData(cmd, 0, &bp, sizeof(bp));
                SDL_DrawGPUPrimitives(brp, 4, 1, 0, 0);
                SDL_EndGPURenderPass(brp);
            }
        };

        runBloomPass(g_hdrSceneTex, g_bloomTexA, fw, fh, 0.0f);               // bright extract + downsample
        runBloomPass(g_bloomTexA,   g_bloomTexB, (float)bw, (float)bh, 1.0f); // horiz blur
        runBloomPass(g_bloomTexB,   g_bloomTexA, (float)bw, (float)bh, 2.0f); // vert blur
    }

    // ── 9. Pass 4: Final ACES Tonemap + Bloom Composite -> Swapchain ────────
    if (g_tonemapPipe)
    {
        SDL_GPUColorTargetInfo tct = {};
        tct.texture  = swapTex;
        tct.load_op  = SDL_GPU_LOADOP_DONT_CARE;
        tct.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPURenderPass* trp = SDL_BeginGPURenderPass(cmd, &tct, 1, nullptr);
        if (trp) {
            SDL_BindGPUGraphicsPipeline(trp, g_tonemapPipe);
            SDL_GPUTextureSamplerBinding tsb[3] = {
                { g_hdrSceneTex, g_samplerLinear },
                { g_bloomTexA ? g_bloomTexA : g_hdrSceneTex, g_samplerLinear },
                { (g_worldDepthCanSample && g_worldDepthTex) ? g_worldDepthTex : g_hdrSceneTex, g_sampler }
            };
            SDL_BindGPUFragmentSamplers(trp, 0, tsb, 3);
            const float aoStrength = (g_worldDepthCanSample && g_worldDepthTex && !constWorld.empty()) ? 0.42f : 0.0f;
            TonemapParams tp = { 0.35f, 1.15f, (g_lightConstants.fAmbient[3] >= 1.5f) ? 1.0f : 0.0f, aoStrength };
            SDL_PushGPUVertexUniformData(cmd, 0, fullNdc, sizeof(fullNdc));
            SDL_PushGPUFragmentUniformData(cmd, 0, &tp, sizeof(tp));
            SDL_DrawGPUPrimitives(trp, 4, 1, 0, 0);
            SDL_EndGPURenderPass(trp);
        }
    }

    // ── 10. Pass 5: Post-Tonemap CPU UI Overlay (chat, clock, portraits, buttons, cursor) ─
    // Drawn directly onto the tonemapped swapchain so world CAS/SSAO/Bloom never modulate 1px UI text.
    if (g_uiOverlaySwapPipe && ((g_worldOwnsBlits && (!constWorld.empty() || bCanvasHasWorldSentinel)) || bUseSplitOLED))
    {
        SDL_GPUColorTargetInfo uct = {};
        uct.texture  = swapTex;
        uct.load_op  = SDL_GPU_LOADOP_LOAD;
        uct.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPURenderPass* urp = SDL_BeginGPURenderPass(cmd, &uct, 1, nullptr);
        if (urp) {
            SDL_SetGPUScissor(urp, bUseSplitOLED ? &fullScissor : &worldScissor);
            SDL_BindGPUGraphicsPipeline(urp, g_uiOverlaySwapPipe);
            SDL_GPUTextureSamplerBinding usb = { g_tex, g_samplerLinear };
            SDL_BindGPUFragmentSamplers(urp, 0, &usb, 1);
            SDL_PushGPUVertexUniformData(cmd, 0, ndc, sizeof(ndc));
            SDL_DrawGPUPrimitives(urp, 4, 1, 0, 0);
            SDL_EndGPURenderPass(urp);
        }
    }

    // Palette grid exhaustion recovery: once the grid hits its hard cap every further world
    // sprite is silently dropped, and the lower screen band (where the CPU canvas holds the
    // 0x0021 sentinel) turns into black holes. Recycle the grid after this frame's instances
    // are drawn, so the next frame re-registers only what it actually needs.
    if (g_paletteGridExhausted)
    {
        g_paletteGridExhausted = false;
        g_worldPaletteRows = 0;
        // The pool must die with the high-water mark: recycled indices below it would collide
        // with the linear allocator starting again from slot 0.
        s_freePaletteSlots.clear();
        s_PaletteSlotByHandle.clear();
        s_ShadeTableSlots.clear();
        g_paletteDirty = true;
        DBGC(0, "[GPU/World] palette grid recycled after exhaustion");
    }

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

#include "vsurface.h"

bool UIRenderBridgeBlitThemedBackdropToSurface(const char* name, unsigned int uiDestSurface)
{
    SDL_Surface* srf = GetOrLoadThemedBackdropSurface(name);
    if (!srf || !srf->pixels || srf->w <= 0 || srf->h <= 0)
        return false;

    HVSURFACE hDest = nullptr;
    if (!GetVideoSurface(&hDest, (UINT32)uiDestSurface) || !hDest || hDest->usWidth == 0 || hDest->usHeight == 0)
        return false;

    const int dstW = (int)hDest->usWidth;
    const int dstH = (int)hDest->usHeight;
    const float srcAspect = (float)srf->w / (float)srf->h;
    const float dstAspect = (float)dstW / (float)dstH;

    SDL_Rect srcCrop = { 0, 0, srf->w, srf->h };
    if (srcAspect > dstAspect)
    {
        int cropW = (int)((float)srf->h * dstAspect + 0.5f);
        cropW = std::clamp(cropW, 1, srf->w);
        srcCrop.x = (srf->w - cropW) / 2;
        srcCrop.w = cropW;
    }
    else if (srcAspect < dstAspect)
    {
        int cropH = (int)((float)srf->w / dstAspect + 0.5f);
        cropH = std::clamp(cropH, 1, srf->h);
        srcCrop.y = (srf->h - cropH) / 2;
        srcCrop.h = cropH;
    }

    SDL_Surface* pScaled565 = SDL_CreateSurface(dstW, dstH, SDL_PIXELFORMAT_RGB565);
    if (!pScaled565)
        return false;

    if (!SDL_BlitSurfaceScaled(srf, &srcCrop, pScaled565, nullptr, SDL_SCALEMODE_LINEAR))
    {
        SDL_DestroySurface(pScaled565);
        return false;
    }

    UINT32 uiPitchBYTES = 0;
    UINT16* pDestPixels = (UINT16*)LockVideoSurface((UINT32)uiDestSurface, &uiPitchBYTES);
    if (!pDestPixels || uiPitchBYTES == 0)
    {
        SDL_DestroySurface(pScaled565);
        return false;
    }

    const UINT32 dstPitchWords = uiPitchBYTES >> 1;
    const int srcPitchWords = pScaled565->pitch >> 1;
    const UINT16* pSrcPixels = (const UINT16*)pScaled565->pixels;
    for (int y = 0; y < dstH; ++y)
    {
        const UINT16* srcRow = pSrcPixels + (size_t)y * (size_t)srcPitchWords;
        UINT16* dstRow = pDestPixels + (size_t)y * (size_t)dstPitchWords;
        for (int x = 0; x < dstW; ++x)
        {
            UINT16 c = srcRow[x];
            if (c == 0x0021) c = 0x0020;
            dstRow[x] = c;
        }
    }

    UnLockVideoSurface((UINT32)uiDestSurface);
    SDL_DestroySurface(pScaled565);
    return true;
}
