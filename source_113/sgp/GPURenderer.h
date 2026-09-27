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

// Append one sprite. dstX/dstY are the destination TOP-LEFT in game-space pixels,
// already including the ETRLE offset folded in by the caller.
//   fDepthNDC   0..1, smaller = nearer. Ignored by the painter's algorithm for now
//               but still uploaded so later depth work needs no API change.
//   ubShade     0..16 brightness ramp (approximates JA2's 48 shade tables).
//   usPaletteSlot  slot returned by GPURendererWorldRegisterPalette.
// Returns false and logs once if the sprite was rejected.
bool GPURendererWorldPush(const AtlasSpriteDesc& desc, INT16 dstX, INT16 dstY,
                          float fDepthNDC, UINT8 ubShade, UINT16 usPaletteSlot);

bool GPURendererWorldIsEnabled();
void GPURendererWorldSetEnabled(bool fEnabled);

// Upload a JA2 8bpp palette into the GPU palette grid and return its row slot,
// or 0xFFFF on failure. Slot 0 is pre-filled with opaque white.
// Copy a VObject's real JA2 shade tables (pShades[0..15], 16-bit RGB565) into the
// GPU shade grid and return its slot index, or kWorldPaletteFail. The grid is
// B5G6R5_UNORM to match the 5-6-5 game frame exactly; see GPURenderer.cpp for why
// an RGBA8 grid would bias every shaded pixel. Takes the VObject, not a bare
// palette: shading is per-VObject and comes from its precomputed shade tables.
UINT16 GPURendererWorldRegisterPalette(HVOBJECT hVObject);

void GPURendererWorldLogStats();
