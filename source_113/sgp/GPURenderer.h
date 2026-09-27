#pragma once
// GPURenderer — SDL_GPU device, window claim, CPU-framebuffer → GPU present.
// Replaces SDL_Renderer entirely. Game logic and CPU backbuffer are untouched.

#include "SDL3/SDL.h"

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
