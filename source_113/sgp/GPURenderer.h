#pragma once
// GPURenderer — SDL_GPU device, window claim, CPU-framebuffer → GPU present.
// Replaces SDL_Renderer entirely. Game logic and CPU backbuffer are untouched.

#include "SDL3/SDL.h"
#include "SpriteAtlas.h"   // AtlasSpriteDesc + SGPPaletteEntry, needed by the world pass API

// Init: create SDL_GPUDevice, claim pWindow.
// Must be called INSTEAD of SDL_CreateRenderer, before the first frame.
bool GPURendererInit(SDL_Window* pWindow);

// Shutdown: destroy all GPU resources.
void GPURendererShutdown();

// True after a successful GPURendererInit.
bool GPURendererIsActive();

// Drop per-resolution resources (frame texture + transfer buffer) WITHOUT touching the
// GPU device, pipeline or samplers. Call on SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED so the
// next Present() reallocates them against the fresh swapchain size.
void GPURendererInvalidateFrame();

// False when the window is minimised: AcquireGPUSwapchainTexture would fail every frame
// and spam the log. Present() already returns early in that case, this is an explicit hint.
bool GPURendererShouldPresent();

// Upload/replace the fullscreen backdrop layer drawn BEHIND the letterboxed
// game canvas (covers the whole swapchain, so no black bars ever show).
//   pPixels   — 32-bit BGRA source (SDL_PIXELFORMAT_ARGB8888), stretched to fill.
//   iW / iH   — source size in pixels.
//   iSrcPitch — source row stride in bytes.
// Pass pPixels=NULL to clear the backdrop. Call after GPURendererInit().
void GPURendererSetBackdrop(const void* pPixels, int iW, int iH, int iSrcPitch);

// Present one frame.
//   pPixels   — CPU backbuffer, 16-bit RGB565.
//   iW / iH   — logical game resolution (e.g. 1024x768).
//   iSrcPitch — row stride in bytes of pPixels (may differ from iW*2).
//   iViewX/Y/W/H — letterbox destination rect in native window pixels.
//                  Pass iViewX=0,iViewY=0,iViewW=iW,iViewH=iH for 1:1.
void GPURendererPresent(const void* pPixels, int iW, int iH, int iSrcPitch,
                        int iViewX, int iViewY, int iViewW, int iViewH);

// ─────────────────────────────────────────────────────────────────────────────
// World sprite pass (Phase 3, Wave 1)
//
// Usage per frame:
//     GPURendererWorldBegin();
//     for each sprite:  GPURendererWorldPush(desc, x, y, z, shade, paletteSlot);
//     ...the existing code then calls GPURendererPresent() as usual, and
//     Present consumes the accumulated list from inside its own command buffer.
//
// Design notes you must know before changing this:
//  * The pass is DISABLED by default. Enable it with
//    GPURendererWorldSetEnabled(true) only once you have a caller.
//  * There is no depth buffer yet: submission order IS the Z order (painter's
//    algorithm). Hardware depth testing lands in a later wave.
//  * Wave 1 supports ONE atlas page per pass, because a draw call binds a single
//    texture and reordering instances to group by page would break painter order.
//    Mixing pages inside one pass is rejected and logged.
//  * Only the indexed (8bpp) pool is rendered. The 16bpp "direct" pool uses a
//    separate shader that does not exist yet; pushing one is rejected.
// ─────────────────────────────────────────────────────────────────────────────

// Reset the per-frame instance list. Cheap; call once per frame.
void GPURendererWorldBegin();

// Append one sprite. dstX/dstY are the destination TOP-LEFT in game-space pixels, the
// bare tile position exactly as renderworld.cpp has it. The ETRLE offset is applied
// here from the descriptor, because the CPU blitters fold it in internally
// (iX + pTrav->sOffsetX) and a caller that never sees it cannot add it twice.
//   fDepthNDC   0..1, smaller = nearer. IGNORED: the world is painted, not depth
//               tested - renderworld.cpp has no Z sort anywhere, it walks 8 fixed
//               layers in a fixed order and relies on submission order. A depth
//               buffer would be actively wrong here, because sprites within one
//               layer overlap at equal depth and would z-fight. The field stays only
//               so a later API change is not needed.
//   ubShade     0..15, indexes the VObject's real pShades[] row in the shade grid.
//               NOT a brightness value: world_ps.hlsl does no colour arithmetic.
bool GPURendererWorldPush(const AtlasSpriteDesc& desc, INT16 dstX, INT16 dstY,
                          float fDepthNDC, UINT8 ubShade, UINT16 usPaletteSlot,
                          UINT8 ubDamageLevel = 0, UINT8 ubElevation = 0, UINT32 uiOutline = 0);

bool GPURendererWorldIsEnabled();
void GPURendererWorldSetEnabled(bool fEnabled);

// Diagnostic: suppress the CPU canvas so the GPU world is the only thing on screen.
// The pass double-draws the sector today, which hides its own bugs behind a correct
// picture. Solo mode makes wrong UVs, bad ETRLE offsets and misplaced tiles obvious
// instead of inferred. OFF by default; see the comment in GPURenderer.cpp.
void GPURendererWorldSetSoloMode(bool fSolo);
bool GPURendererWorldIsSoloMode();

// Upload a JA2 8bpp palette into the GPU palette grid and return its row slot,
// or 0xFFFF on failure. Slot 0 is pre-filled with opaque white.
// Copy a VObject's real JA2 shade tables (pShades[0..15], 16-bit RGB565) into the
// GPU shade grid and return its slot index, or kWorldPaletteFail. The grid is
// B5G6R5_UNORM to match the 5-6-5 game frame exactly; see GPURenderer.cpp for why
// an RGBA8 grid would bias every shaded pixel. Takes the VObject, not a bare
// palette: shading is per-VObject and comes from its precomputed shade tables.
UINT16 GPURendererWorldRegisterPalette(HVOBJECT hVObject);
void   GPURendererWorldReleasePalette(HVOBJECT hVObject);
UINT16 GPURendererWorldRegisterShadeTable(const UINT16* pShadeTable);

struct GPULight
{
    float fPosX;
    float fPosY;
    float fRadius;
    float fIntensity;
    float fColor[4]; // RGBA
};

void GPURendererSetLights(const GPULight* pLights, uint32_t count, float ambientR = 1.0f, float ambientG = 1.0f, float ambientB = 1.0f, bool fEnable = true);
void GPURendererAddLight(const GPULight& light);
void GPURendererUpdateSunGrid(const UINT8* pHeightGrid, UINT32 cols, UINT32 rows, const UINT8* pWallGrid = nullptr);
void GPURendererSetSunParams(float dirX, float dirY, float tanElev, float strength,
                             float camGridX, float camGridY, float viewOffX, float viewOffY,
                             float sunR, float sunG, float sunB, float gridCols);
void GPURendererSetWeather(float cloudCover, float weatherKind, float lightningFlash = 0.0f);
float GPURendererGetTimeSec();
void GPURendererTriggerScreenShake(float fIntensity = 12.0f);
void GPURendererSetViewportClip(int viewTop, int viewBottom);

struct GPUEffectInstance
{
    float fPosX;
    float fPosY;
    float fSizeX;
    float fSizeY;
    float fColor[4];   // RGBA
    float fParams[4];  // x=time, y=type (0=smoke, 1=fireball, 2=shockwave), z=intensity, w=unused
};

void GPURendererPushEffect(const GPUEffectInstance& effect);

// ─────────────────────────────────────────────────────────────────────────────
// 3D Mesh pass (Stage 4: Skeletal/Static 3D characters, vehicles & props)
// ─────────────────────────────────────────────────────────────────────────────
struct GPUMeshVertex
{
    float x, y, z;
    float nx, ny, nz;
    float u, v;
    float r, g, b, a;
    float joints[4];
    float weights[4];
};
using GPUMeshHandle = uint32_t; // 0 = invalid

GPUMeshHandle GPURendererCreateMesh(const GPUMeshVertex* pVerts, uint32_t vertCount,
                                    const uint16_t* pIndices, uint32_t indexCount);
GPUMeshHandle GPURendererCreateMeshEx(const GPUMeshVertex* pVerts, uint32_t vertCount,
                                      const uint16_t* pIndices, uint32_t indexCount,
                                      const uint8_t* pTextureRGBA, uint32_t texW, uint32_t texH);
GPUMeshHandle GPURendererLoadOBJMesh(const char* pFilePath,
                                     float defaultR = 0.85f, float defaultG = 0.85f, float defaultB = 0.85f, float defaultA = 1.0f);
GPUMeshHandle GPURendererLoadGLTFMesh(const char* pFilePath,
                                      float defaultR = 1.0f, float defaultG = 1.0f, float defaultB = 1.0f, float defaultA = 1.0f);
GPUMeshHandle GPURendererGetDebrisMesh();
GPUMeshHandle GPURendererGetGrenadeMesh();
GPUMeshHandle GPURendererGetRocketMesh();
void GPURendererDestroyMesh(GPUMeshHandle hMesh);
void GPURendererPushMesh(GPUMeshHandle hMesh, float worldScreenX, float worldScreenY,
                         float yawRad, float scale, float depthNDC,
                         float tintR = 1.0f, float tintG = 1.0f, float tintB = 1.0f, float tintA = 1.0f);
void GPURendererPushSkinnedMesh(GPUMeshHandle hMesh, float worldScreenX, float worldScreenY,
                                float yawRad, float scale, float depthNDC,
                                const float* pBoneMatrices4x4, uint32_t boneCount,
                                float tintR = 1.0f, float tintG = 1.0f, float tintB = 1.0f, float tintA = 1.0f);

void GPURendererWorldLogStats();
