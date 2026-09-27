#pragma once
// WorldRenderBridge.h — the only door between TileEngine and the GPU world pass.
//
// WHY THIS EXISTS
//   renderworld.cpp lives in the JA2_TileEngine target, which does not have the SDL3
//   include paths. Pulling GPURenderer.h (and therefore SDL3/SDL.h) into TileEngine
//   would mean either adding SDL includes to that target or dragging a video
//   dependency into the world renderer. Neither is worth it for one call.
//
//   So TileEngine sees exactly one SDL-free function. All SDL_GPU, atlas and palette
//   work happens on the sgp side of the bridge.
//
// PHASE 3 / WAVE 1 CONTRACT
//   This is a PROBE. Sprites pushed here are drawn by the GPU world pass OVER the
//   already-rendered CPU frame, so the same pixels appear twice. That is expected and
//   is the thing under test: correct shape, position, palette resolution, atlas UVs,
//   ETRLE offsets and shading. Static land appearing above soldiers is the known
//   compositing-order gap of this wave, not a blit bug.
//
//   The CPU blit is never skipped, so disabling the world pass restores the previous
//   picture exactly.

#include "vobject.h"

// Emit one sprite into the GPU world pass. A no-op when the pass is disabled, when
// the VObject is not in the atlas (16bpp pool, or not yet uploaded), or when the
// palette grid is exhausted. Safe to call from anywhere in the world render.
void WorldRenderBridgePush(HVOBJECT hVObject, UINT16 usImageIndex,
                           INT16 sXPos, INT16 sYPos, INT16 sZLevel, UINT8 ubShade);
