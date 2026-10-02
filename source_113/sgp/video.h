#ifndef __VIDEO_
#define __VIDEO_

#include <windows.h>
#include <process.h> 

#include "local.h"
#include "DEBUG.H"
#include "types.h"
#include "vsurface.h"
#include "VideoSurface.h"

#define BUFFER_READY			0x00
#define BUFFER_BUSY			0x01
#define BUFFER_DIRTY			0x02
#define BUFFER_DISABLED		0x03

#define MAX_CURSOR_WIDTH		64
#define MAX_CURSOR_HEIGHT	 64
#define VIDEO_NO_CURSOR				0xFFFF


extern HWND										ghWindow;
extern UINT32				 guiMouseBufferState;	// BUFFER_READY, BUFFER_DIRTY, BUFFER_DISABLED
extern BOOLEAN				 gfSDL3BridgeActive;

// SDL3 bridge coordinate mapping (native-resolution window with letterboxed game viewport).
// Use these instead of raw GetCursorPos()+ScreenToClient(ghWindow) so mouse coords always
// come back in game space regardless of window size.
extern void SDL3BridgeClientToGame(POINT *pt);
extern void SDL3BridgeGameToClient(POINT *pt);
extern void SDL3BridgeGetViewport(INT32 *piOffX, INT32 *piOffY, INT32 *piViewW, INT32 *piViewH);
// Backdrop presentation: "square content + fullscreen backdrop" layer model (menus, strategy,
// laptop) vs full-frame rendering (tactical sector / GAME_SCREEN). The bridge stacks a fullscreen
// backdrop image (BACKDROP.bmp in the game dir, or a generated gradient) under the centered
// 16:9 game content so there are never letterbox bars on ultrawide monitors.
extern void SDL3BridgeSetContentFullscreen(BOOLEAN fFull);
// Paints the configured backdrop (BACKDROP.bmp or the generated gradient) into FRAME_BUFFER
// at SCREEN size. Screens that have no artwork of their own (difficulty setup, options...)
// call this instead of filling the frame buffer with flat black, so the backdrop shows
// behind their UI instead of a black void.
extern void SDL3BridgeBackdropToFrameBuffer(void);
// Drains the mouse-wheel steps accumulated since the last frame (WM_MOUSEWHEEL over the bridge
// window, replacing the dead WH_MOUSE hook). *piSteps > 0 = wheel forward, < 0 = backward.
extern void SDL3BridgeGetWheelDelta(INT32 *piSteps);
// Drains SDL events on the MAIN thread. MUST only be called from WinMain: SDL asserts if
// SDL_PollEvent runs on any other thread, and RefreshScreen/SDL3BridgePresent can be invoked
// from the JA2 notify thread. Safe no-op before the bridge is active. Sets the frame-
// invalidation flag consumed by SDL3BridgePresent() on WINDOW_PIXEL_SIZE_CHANGED/MINIMIZED.
extern void SDL3BridgePumpEvents(void);
//#ifdef WINFONTS
extern UINT32 CurrentSurface;
//#endif
/*
#ifdef __cplusplus
extern "C" {
#endif
*/

extern BOOLEAN				InitializeVideoManager(HINSTANCE hInstance, UINT16 usCommandShow, void *WindowProc);
extern void				 ShutdownVideoManager(void);
extern void				 SuspendVideoManager(void);
extern BOOLEAN				RestoreVideoManager(void);
extern void				 GetCurrentVideoSettings(UINT16 *usWidth, UINT16 *usHeight, UINT8 *ubBitDepth);
extern BOOLEAN				CanBlitToFrameBuffer(void);
extern BOOLEAN				CanBlitToMouseBuffer(void);
extern void				 InvalidateRegion(INT32 iLeft, INT32 iTop, INT32 iRight, INT32 iBottom);
extern void				 InvalidateRegions(SGPRect *pArrayOfRegions, UINT32 uiRegionCount);
extern void				 InvalidateScreen(void);
extern void				 InvalidateFrameBuffer(void);
extern void				 SetFrameBufferRefreshOverride(PTR pFrameBufferRefreshOverride);
extern VideoSurface *GetPrimarySurfaceObject(void);
extern VideoSurface *GetBackBufferObject(void);
extern VideoSurface *GetFrameBufferObject(void);
extern VideoSurface *GetMouseBufferObject(void);
extern void VideoManager_ClearPrimarySurfaces(void);
extern PTR					LockPrimarySurface(UINT32 *uiPitch);
extern void				 UnlockPrimarySurface(void);
extern PTR					LockBackBuffer(UINT32 *uiPitch);
extern void				 UnlockBackBuffer(void);
extern PTR					LockFrameBuffer(UINT32 *uiPitch);
extern void				 UnlockFrameBuffer(void);
extern PTR					LockMouseBuffer(UINT32 *uiPitch);
extern void				 UnlockMouseBuffer(void);
extern BOOLEAN				GetRGBDistribution(void);
extern BOOLEAN				GetPrimaryRGBDistributionMasks(UINT32 *RedBitMask, UINT32 *GreenBitMask, UINT32 *BblueBitMask);
extern BOOLEAN							SetMouseCursorFromObject(UINT32 uiVideoObjectHandle, UINT16 usVideoObjectSubIndex, UINT16 usOffsetX, UINT16 usOffsetY );
extern BOOLEAN				HideMouseCursor(void);
extern BOOLEAN				LoadCursorFile(STR8 pFilename);
extern BOOLEAN							SetCurrentCursor(UINT16 usVideoObjectSubIndex,	UINT16 usOffsetX, UINT16 usOffsetY );
extern void				 StartFrameBufferRender(void);
extern void				 EndFrameBufferRender(void);
extern void				 PrintScreen(void);



extern BOOLEAN							EraseMouseCursor( );
extern BOOLEAN							SetMouseCursorProperties( INT16 sOffsetX, INT16 sOffsetY, UINT16 usCursorHeight, UINT16 usCursorWidth );
extern BOOLEAN							BltToMouseCursor(UINT32 uiVideoObjectHandle, UINT16 usVideoObjectSubIndex, UINT16 usXPos, UINT16 usYPos );
void												DirtyCursor( );
void												EnableCursor( BOOLEAN fEnable );

BOOLEAN											Set8BPPPalette(SGPPaletteEntry *pPalette);
// 8-bit palette globals

void												VideoCaptureToggle( void );


void InvalidateRegionEx(INT32 iLeft, INT32 iTop, INT32 iRight, INT32 iBottom, UINT32 uiFlags );

void RefreshScreen(void *DummyVariable);


void FatalError( const STR8 pError, ...);


extern SGPPaletteEntry			gSgpPalette[256];


/*
#ifdef __cplusplus
}
#endif
*/

#endif
