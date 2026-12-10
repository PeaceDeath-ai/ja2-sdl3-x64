#include "types.h"
#include "video.h"
#include "vobject_blitters.h"
#include "sgp.h"
#include <stdio.h>
#include <io.h>
#include "renderworld.h"
#include "Render Dirty.h"
#include "Fade Screen.h"
#include "impTGA.h"
#include "Timer Control.h"
#include "FileMan.h"
#include "input.h"
#include "GameSettings.h"
#include "sgp_logger.h"
#include "DebugConsole.h"
#include "SDL3/SDL.h"
#include "GPURenderer.h"
#include "UIRenderBridge.h"
#include "Cursor Control.h"

#include "resource.h"
#include <vfs/Core/vfs.h>
#include <vfs/Core/vfs_file_raii.h>

#include "local.h"
#include "Text.h"
#include "PostProcessFX.h"
#include "message.h"
#include "Font Control.h"


extern int iScreenMode;
extern BOOLEAN gfApplicationActive;

///////////////////////////////////////////////////////////////////////////////////////////////////
//
// Local Defines
//
///////////////////////////////////////////////////////////////////////////////////////////////////

#define MAX_DIRTY_REGIONS	 128

#define VIDEO_OFF			 0x00
#define VIDEO_ON				0x01
#define VIDEO_SHUTTING_DOWN	0x02
#define VIDEO_SUSPENDED		0x04

#define THREAD_OFF			0x00
#define THREAD_ON			 0x01
#define THREAD_SUSPENDED		0x02

#define CURRENT_MOUSE_DATA		0
#define PREVIOUS_MOUSE_DATA		1


///////////////////////////////////////////////////////////////////////////////////////////////////
//
// Local Typedefs
//
///////////////////////////////////////////////////////////////////////////////////////////////////

typedef struct
{
	BOOLEAN				 fRestore;
	INT16					usMouseXPos, usMouseYPos;
	INT16					usLeft, usTop, usRight, usBottom;
	RECT										Region;
	VideoSurface *pSurface;

} MouseCursorBackground;

///////////////////////////////////////////////////////////////////////////////////////////////////
//
// LOCAL globals
//
///////////////////////////////////////////////////////////////////////////////////////////////////

//
// Video state variables
//

static UINT16				 gusScreenWidth;
static UINT16				 gusScreenHeight;
static UINT8					gubScreenPixelDepth;

static RECT	gScrollRegion;

#define			MAX_NUM_FRAMES			25

BOOLEAN												gfVideoCapture=FALSE;
UINT32												guiFramePeriod = (1000 / 15 );
UINT32												guiLastFrame;
UINT16													*gpFrameData[ MAX_NUM_FRAMES ];
INT32													giNumFrames = 0;

//
// Video surfaces for the Primary and Backbuffer
//

static VideoSurface *gpPrimarySurface = NULL;
static VideoSurface *gpBackBuffer = NULL;

//
// Video surfaces for the frame buffer
//

static VideoSurface *gpFrameBuffer = NULL;
extern RECT									rcWindow;
extern POINT									ptWindowSize;

UINT32 CurrentSurface = BACKBUFFER;

//
// Globals for mouse cursor
//

static UINT16				 gusMouseCursorWidth;
static UINT16				 gusMouseCursorHeight;
static INT16					gsMouseCursorXOffset;
static INT16					gsMouseCursorYOffset;

static VideoSurface *gpMouseCursor = NULL;

static VideoSurface *gpMouseCursorOriginal = NULL;

static MouseCursorBackground	gMouseCursorBackground[2];

static HVOBJECT				gpCursorStore;

BOOLEAN			gfFatalError = FALSE;
char				gFatalErrorString[ 512 ];

// 8-bit palette stuff

SGPPaletteEntry								gSgpPalette[256];

//
// Make sure we record the value of the hWindow (main window frame for the application)
//

HWND							ghWindow;

//
// Refresh thread based variables
//

UINT32						guiFrameBufferState;	// BUFFER_READY, BUFFER_DIRTY
UINT32						guiMouseBufferState;	// BUFFER_READY, BUFFER_DIRTY, BUFFER_DISABLED
UINT32									 guiVideoManagerState;	// VIDEO_ON, VIDEO_OFF, VIDEO_SUSPENDED, VIDEO_SHUTTING_DOWN
UINT32						guiRefreshThreadState;	// THREAD_ON, THREAD_OFF, THREAD_SUSPENDED

//
// Dirty rectangle management variables
//

void							(*gpFrameBufferRefreshOverride)(void);
SGPRect						gListOfDirtyRegions[MAX_DIRTY_REGIONS];
UINT32						guiDirtyRegionCount;
BOOLEAN						gfForceFullScreenRefresh;


SGPRect						gDirtyRegionsEx[MAX_DIRTY_REGIONS];
UINT32						gDirtyRegionsFlagsEx[MAX_DIRTY_REGIONS];
UINT32						guiDirtyRegionExCount;

SGPRect						gBACKUPListOfDirtyRegions[MAX_DIRTY_REGIONS];
UINT32						gBACKUPuiDirtyRegionCount;
BOOLEAN						gBACKUPfForceFullScreenRefresh;

//
// Screen output stuff
//

BOOLEAN						gfPrintFrameBuffer;
UINT32						guiPrintFrameBufferIndex;

// DX Loop Error Count Limiter
const INT32					iMaxDXLoopCount = 10; 


///////////////////////////////////////////////////////////////////////////////////////////////////
//
// External Variables
//
///////////////////////////////////////////////////////////////////////////////////////////////////

extern UINT16 gusRedMask;
extern UINT16 gusGreenMask;
extern UINT16 gusBlueMask;
extern INT16	gusRedShift;
extern INT16	gusBlueShift;
extern INT16	gusGreenShift;

///////////////////////////////////////////////////////////////////////////////////////////////////
//
// Local Function Prototypes
//
///////////////////////////////////////////////////////////////////////////////////////////////////

void AddRegionEx(INT32 iLeft, INT32 iTop, INT32 iRight, INT32 iBottom, UINT32 uiFlags );
void SnapshotSmall( void );
void VideoMovieCapture( BOOLEAN fEnable );
void RefreshMovieCache( );

// SDL3 bridge. History, for context only: this started as a step-3 migration layer that ran
// DirectDraw and SDL3 side by side. DirectDraw is gone now, so SDL3 is the ONLY pipeline - the
// game paints CPU-backed VideoSurfaces, SDL3BridgePresent() uploads the backbuffer and
// GPURenderer submits it. There is no second backend to fall back to, and nothing here needs
// keeping "alive" behind a broken DD present path.
static SDL_Window     *g_pSDL3BridgeWindow   = NULL;
static BYTE           *g_pSDL3StagingBuffer  = NULL;
BOOLEAN                gfSDL3BridgeActive    = FALSE;
// Set by SDL3BridgePumpEvents() (MAIN thread only) when the swapchain size changed.
// Read lock-free by SDL3BridgePresent() (notify thread) to drop per-resolution GPU
// resources. NEVER call SDL_PollEvent from the notify thread: SDL asserts.
static volatile BOOLEAN g_bSDL3BridgeFrameInvalidated = FALSE;
static UINT32          guiSDL3BridgePresent  = 0;
static INT32           g_iSDL3BridgeMonitorW = 0;
static INT32           g_iSDL3BridgeMonitorH = 0;
// Presentation layer model: FALSE (default) = centered content square over a fullscreen
// backdrop (no letterbox bars); TRUE = full-frame pass (tactical/GAME_SCREEN).
// The tactical sector draws the tile map edge-to-edge, so it switches to full-frame.
static BOOLEAN         gfSDL3BridgeContentFullscreen = TRUE;

// Backdrop pixel data: kept as the original ARGB surface plus a cached 16bpp scaled copy
// (game frame-buffer format) so the game can paint the backdrop INTO the frame buffer. This
// fills the black background of non-tactical screens that have no artwork of their own
// (difficulty setup etc.) with the same fullscreen image the bridge draws around the square.
static SDL_PixelFormat  g_SDL3BridgeFrameFmt      = SDL_PIXELFORMAT_UNKNOWN;
static SDL_Surface     *g_pSDL3BridgeBackdropSrf  = NULL;
static SDL_Surface     *g_pSDL3BridgeBackdropBlt  = NULL;

// Cumulative mouse-wheel delta (in WHEEL_DELTA steps) collected from WM_MOUSEWHEEL over the
// bridge window. The old WH_MOUSE hook that used to feed wheel input is dead (the bridge
// window ignores it), so its job moved here; SDL3BridgeGetWheelDelta() drains it each frame.
static INT32            g_iSDL3BridgeWheelSteps  = 0;

//
// Step 1 (single window): the bridge window becomes ghWindow. We subclass the native
// window proc of the SDL window so the game's WindowProcedure still receives keyboard,
// focus and timer messages while SDL3 itself keeps its own internal processing.
//

static WNDPROC         g_pfSDL3OrigWndProc   = NULL;
static WNDPROC         g_pfGameWindowProc    = NULL;
static HWND            g_hSDL3BridgeNative   = NULL;
static BOOLEAN         gfSDL3BridgeOwnsGhWindow = FALSE;

static HCURSOR         g_hSDL3BridgeInvisibleCursor = NULL;

// Defined in sgp.cpp; called explicitly here because the SDL window's WM_CREATE is consumed
// inside SDL_CreateWindow (before our subclass exists), so WindowProcedure never receives it.
void CreateStandardGamingPlatform(HWND hWindow);

// Native-resolution window with letterboxed (aspect-fit, centered) game content.
// The fullscreen bridge window is e.g. 3440x1440 while the game renders 1366x768, so
// every client->game mouse conversion has to go through the viewport math below.
void SDL3BridgeGetViewport(INT32 *piOffX, INT32 *piOffY, INT32 *piViewW, INT32 *piViewH)
{
	INT32 iWinW = SCREEN_WIDTH;
	INT32 iWinH = SCREEN_HEIGHT;
	RECT  WindowRect;

	if ((ghWindow != NULL) && GetClientRect(ghWindow, &WindowRect))
	{
		if (WindowRect.right  > 0) iWinW = WindowRect.right;
		if (WindowRect.bottom > 0) iWinH = WindowRect.bottom;
	}

	if ((SCREEN_WIDTH <= 0) || (SCREEN_HEIGHT <= 0) || (iWinW <= 0) || (iWinH <= 0))
	{
		*piOffX = 0; *piOffY = 0; *piViewW = iWinW; *piViewH = iWinH;
		return;
	}

	// Aspect-fit: either zoom a focused sub-rect (e.g. 640x480 Laptop on ultrawide/QHD)
	// or scale the full SCREEN_WIDTH x SCREEN_HEIGHT canvas cleanly.
	{
		int fx = 0, fy = 0, fw = 0, fh = 0;
		UIRenderBridgeGetCanvasFocus(&fx, &fy, &fw, &fh);
		if (fw > 0 && fh > 0 && fw < SCREEN_WIDTH && fh <= SCREEN_HEIGHT)
		{
			float fTargetW = (float)iWinW * 0.94f;
			float fTargetH = (float)iWinH * 0.94f;
			float fScaleX  = fTargetW / (float)fw;
			float fScaleY  = fTargetH / (float)fh;
			float fScale   = (fScaleX < fScaleY) ? fScaleX : fScaleY;

			INT32 iFocusW = (INT32)((float)fw * fScale);
			INT32 iFocusH = (INT32)((float)fh * fScale);
			INT32 iFocusX = (iWinW - iFocusW) / 2;
			INT32 iFocusY = (iWinH - iFocusH) / 2;

			*piViewW = (INT32)((float)SCREEN_WIDTH  * fScale);
			*piViewH = (INT32)((float)SCREEN_HEIGHT * fScale);
			*piOffX  = iFocusX - (INT32)((float)fx * fScale);
			*piOffY  = iFocusY - (INT32)((float)fy * fScale);
		}
		else
		{
			float fScaleX = (float)iWinW / (float)SCREEN_WIDTH;
			float fScaleY = (float)iWinH / (float)SCREEN_HEIGHT;
			float fScale  = (fScaleX < fScaleY) ? fScaleX : fScaleY;

			*piViewW = (INT32)(SCREEN_WIDTH  * fScale);
			*piViewH = (INT32)(SCREEN_HEIGHT * fScale);
			*piOffX  = (iWinW - *piViewW) / 2;
			*piOffY  = (iWinH - *piViewH) / 2;
		}
	}
}

// Window client coords -> game coords (clamped to the game resolution).
void SDL3BridgeClientToGame(POINT *pt)
{
	INT32 iOffX, iOffY, iViewW, iViewH;
	INT32 gx, gy;

	SDL3BridgeGetViewport(&iOffX, &iOffY, &iViewW, &iViewH);
	if ((iViewW <= 0) || (iViewH <= 0) || (SCREEN_WIDTH <= 0) || (SCREEN_HEIGHT <= 0))
	{
		pt->x = 0; pt->y = 0;
		return;
	}

	gx = ((pt->x - iOffX) * SCREEN_WIDTH)  / iViewW;
	gy = ((pt->y - iOffY) * SCREEN_HEIGHT) / iViewH;
	if (gx < 0) gx = 0; else if (gx >= SCREEN_WIDTH)  gx = SCREEN_WIDTH  - 1;
	if (gy < 0) gy = 0; else if (gy >= SCREEN_HEIGHT) gy = SCREEN_HEIGHT - 1;
	pt->x = gx;
	pt->y = gy;
}

// Game coords -> window client coords (inverse of SDL3BridgeClientToGame).
void SDL3BridgeGameToClient(POINT *pt)
{
	INT32 iOffX, iOffY, iViewW, iViewH;

	SDL3BridgeGetViewport(&iOffX, &iOffY, &iViewW, &iViewH);
	if ((iViewW <= 0) || (iViewH <= 0) || (SCREEN_WIDTH <= 0) || (SCREEN_HEIGHT <= 0))
	{
		pt->x = 0; pt->y = 0;
		return;
	}

	pt->x = iOffX + ((INT32)pt->x * iViewW) / SCREEN_WIDTH;
	pt->y = iOffY + ((INT32)pt->y * iViewH) / SCREEN_HEIGHT;
}

static SDL_Cursor *g_pSDL3CurrentHardwareCursor = NULL;

static void SDL3BridgeUpdateHardwareCursor(void)
{
	if (!gfSDL3BridgeActive)
		return;

	// If cursors are disabled or dimensions are empty, hide the cursor
	if (guiMouseBufferState == BUFFER_DISABLED || gusMouseCursorWidth == 0 || gusMouseCursorHeight == 0 || gpMouseCursorOriginal == NULL)
	{
		SDL_HideCursor();
		return;
	}

	INT32 iOffX, iOffY, iViewW, iViewH;
	SDL3BridgeGetViewport(&iOffX, &iOffY, &iViewW, &iViewH);
	float fScale = (SCREEN_HEIGHT > 0 && iViewH > 0) ? ((float)iViewH / (float)SCREEN_HEIGHT) : 1.0f;
	if (fScale < 1.0f) fScale = 1.0f;
	const float fCursorScale = (fScale > 1.35f) ? (fScale * 0.72f) : fScale;

	const int srcW = gusMouseCursorWidth;
	const int srcH = gusMouseCursorHeight;
	const int dstW = (int)(srcW * fCursorScale + 0.5f);
	const int dstH = (int)(srcH * fCursorScale + 0.5f);

	if (srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0)
		return;

	SDL_Surface *pCursorSurface = NULL;
	if (g_MouseRGBAActive)
	{
		int hdW = srcW * HD_CURSOR_SCALE;
		int hdH = srcH * HD_CURSOR_SCALE;
		const int maxHDW = MAX_CURSOR_WIDTH * HD_CURSOR_SCALE;
		const int maxHDH = MAX_CURSOR_HEIGHT * HD_CURSOR_SCALE;
		if (hdW > maxHDW) hdW = maxHDW;
		if (hdH > maxHDH) hdH = maxHDH;

		SDL_Surface *pHDSurf = SDL_CreateSurface(hdW, hdH, SDL_PIXELFORMAT_RGBA32);
		if (!pHDSurf)
			return;
		UINT32 *pDstPixels = (UINT32*)pHDSurf->pixels;
		const int dstPitchWords = pHDSurf->pitch / 4;
		for (int y = 0; y < hdH; ++y)
		{
			memcpy(pDstPixels + (size_t)y * dstPitchWords,
			       g_MouseRGBABuffer + (size_t)y * maxHDW,
			       (size_t)hdW * sizeof(UINT32));
		}
		if (dstW == hdW && dstH == hdH)
		{
			pCursorSurface = pHDSurf;
		}
		else
		{
			pCursorSurface = SDL_CreateSurface(dstW, dstH, SDL_PIXELFORMAT_RGBA32);
			if (!pCursorSurface)
			{
				SDL_DestroySurface(pHDSurf);
				return;
			}
			SDL_BlitSurfaceScaled(pHDSurf, NULL, pCursorSurface, NULL, SDL_SCALEMODE_LINEAR);
			SDL_DestroySurface(pHDSurf);
		}
	}
	else
	{
		SDL_Surface *pSrcSurface = SDL_CreateSurface(srcW, srcH, SDL_PIXELFORMAT_RGBA32);
		if (!pSrcSurface)
			return;

		const UINT16 *pSrcPixels = (const UINT16*)gpMouseCursorOriginal->pbPixels;
		const int srcPitchWords = gpMouseCursorOriginal->iPitch / 2;
		UINT32 *pDstPixels = (UINT32*)pSrcSurface->pixels;
		const int dstPitchWords = pSrcSurface->pitch / 4;

		for (int y = 0; y < srcH; ++y)
		{
			const UINT16 *pSrcRow = pSrcPixels + y * srcPitchWords;
			UINT32 *pDstRow = pDstPixels + y * dstPitchWords;
			for (int x = 0; x < srcW; ++x)
			{
				UINT16 color565 = pSrcRow[x];
				if (color565 == 0)
				{
					pDstRow[x] = 0x00000000; // Transparent
				}
				else
				{
					// Unpack RGB565 to RGBA32
					UINT8 r = (UINT8)(((color565 >> 11) & 0x1F) * 255 / 31);
					UINT8 g = (UINT8)(((color565 >> 5)  & 0x3F) * 255 / 63);
					UINT8 b = (UINT8)(((color565)       & 0x1F) * 255 / 31);
					pDstRow[x] = (0xFF << 24) | (b << 16) | (g << 8) | r;
				}
			}
		}

		pCursorSurface = SDL_CreateSurface(dstW, dstH, SDL_PIXELFORMAT_RGBA32);
		if (!pCursorSurface)
		{
			SDL_DestroySurface(pSrcSurface);
			return;
		}

		SDL_BlitSurfaceScaled(pSrcSurface, NULL, pCursorSurface, NULL, SDL_SCALEMODE_NEAREST);
		SDL_DestroySurface(pSrcSurface);
	}

	int hotX = (int)(gsMouseCursorXOffset * fCursorScale + 0.5f);
	int hotY = (int)(gsMouseCursorYOffset * fCursorScale + 0.5f);
	if (hotX < 0) hotX = 0; else if (hotX >= dstW) hotX = dstW - 1;
	if (hotY < 0) hotY = 0; else if (hotY >= dstH) hotY = dstH - 1;

	SDL_Cursor *pNewCursor = SDL_CreateColorCursor(pCursorSurface, hotX, hotY);
	SDL_DestroySurface(pCursorSurface);

	if (pNewCursor)
	{
		SDL_SetCursor(pNewCursor);
		SDL_ShowCursor();
		if (g_pSDL3CurrentHardwareCursor)
		{
			SDL_DestroyCursor(g_pSDL3CurrentHardwareCursor);
		}
		g_pSDL3CurrentHardwareCursor = pNewCursor;
	}
}

// The game draws its own software cursor into the backbuffer, so the OS pointer is kept
// fully functional (position tracking, hover, clicks) but rendered invisible over the game
// window - like a Windows theme replacing the cursor shape. SDL_HideCursor() cannot be
// used here: it withdraws the desktop cursor and SDL's grab/hidden-cursor management warps
// the pointer back to (0,0) the moment a click lands.
static void SDL3BridgeCreateInvisibleCursor(void)
{
	if (g_hSDL3BridgeInvisibleCursor != NULL)
		return;
	// 32x32 monochrome cursor: AND mask all 1s keeps the screen pixel, XOR mask all 0s
	// leaves it untouched -> the cursor draws nothing, i.e. is fully transparent.
	BYTE bAND[128], bXOR[128];
	for (UINT32 i = 0; i < 128; i++) { bAND[i] = 0xFF; bXOR[i] = 0x00; }
	g_hSDL3BridgeInvisibleCursor = CreateCursor(GetModuleHandle(NULL), 0, 0, 32, 32, bAND, bXOR);
}

static LRESULT CALLBACK SDL3BridgeSubclassProc(HWND hWindow, UINT Message, WPARAM wParam, LPARAM lParam)
{
    // WM_SETCURSOR: the game draws its own software cursor into the backbuffer, so the OS
    // pointer must stay invisible over the game window in BOTH windowed and fullscreen mode.
    // The transparent cursor is already installed as the window CLASS cursor in
    // SDL3BridgeInit, but that only covers pointer *entry* into the window; every WM_SETCURSOR
    // (which fires continuously while the mouse moves) would otherwise restore the class
    // default. Re-asserting the transparent handle here is what keeps the two cursors from
    // doubleing up.
    //
    // Do NOT substitute SetCursor(NULL) here to "hide" the pointer: it does not hide anything,
    // it resets the cursor to the window class default, i.e. a visible arrow. The same stale
    // misconception appears in InitializeVideoManager and in sgp.cpp's WndProc; both are
    // overridden by this subclass and are left alone only because they are unreachable.
    if (Message == WM_SETCURSOR)
    {
        if (g_pSDL3CurrentHardwareCursor != NULL)
        {
            // Hardware color cursor is active: let SDL3's window procedure handle
            // setting the OS cursor shape directly.
            if (g_pfSDL3OrigWndProc != NULL)
                return CallWindowProc(g_pfSDL3OrigWndProc, hWindow, Message, wParam, lParam);
            return DefWindowProc(hWindow, Message, wParam, lParam);
        }

        if (g_hSDL3BridgeInvisibleCursor != NULL)
        {
            SetCursor(g_hSDL3BridgeInvisibleCursor);
        }
        return TRUE;
    }

	// Let SDL3's own window proc see the message first so its internal state stays
	// consistent (focus, resize, activation, raw input).
	LRESULT lResult = 0;
	if (g_pfSDL3OrigWndProc != NULL)
		lResult = CallWindowProc(g_pfSDL3OrigWndProc, hWindow, Message, wParam, lParam);

	// Mirror the messages the game engine itself needs. WM_DESTROY is deliberately NOT
	// forwarded: window teardown is handled by SDL3BridgeShutdown and the atexit chain,
	// forwarding it here would double-run ShutdownStandardGamingPlatform().
	// WM_MOVE / WM_GETMINMAXINFO are NOT forwarded either: the bridge window is managed by
	// SDL3 (fixed borderless size), and the game's position clamping / ptWindowSize (0 in
	// fullscreen) would fight SDL's internal window handling.
	switch (Message)
	{
	case WM_MOUSEWHEEL:
		// Dead-hook replacement: mirror the old MouseHandler wheel branch. Float the raw
		// delta (positive = wheel forward) for the per-frame input poll and do NOT forward
		// to the game's WindowProcedure, which has no WM_MOUSEWHEEL handler.
	{
		const INT16 sSteps = (INT16)(HIWORD(wParam)) / WHEEL_DELTA;
		if (sSteps != 0)
			g_iSDL3BridgeWheelSteps += sSteps;
	}
	break;
	case WM_LBUTTONDOWN:
	case WM_RBUTTONDOWN:
	case WM_MBUTTONDOWN:
		SetForegroundWindow(hWindow);
		SetFocus(hWindow);
		gfApplicationActive = TRUE;
		break;
	case WM_KILLFOCUS:
		ResetMouseInputStates();
		ClipCursor(NULL);
		if (g_pfGameWindowProc != NULL)
		{
			g_pfGameWindowProc(hWindow, Message, wParam, lParam);
		}
		break;
	case WM_ACTIVATEAPP:
		if (wParam == FALSE)
		{
			ResetMouseInputStates();
			ClipCursor(NULL);
		}
		if (g_pfGameWindowProc != NULL)
		{
			g_pfGameWindowProc(hWindow, Message, wParam, lParam);
		}
		// In bridge mode, SDL3 manages the window and device, so surfaces never get lost.
		// Ensure the game clock and main loop stay active.
		gfApplicationActive = TRUE;
		break;
	case WM_KEYDOWN:
		if (wParam == VK_F10 && (GetAsyncKeyState(VK_CONTROL) & 0x8000))
		{
			extern void WorldRenderBridgeSetUITheme(int themeId);
			extern int  WorldRenderBridgeGetUITheme();
			extern const char* WorldRenderBridgeGetUIThemeName();
			const int nextTheme = WorldRenderBridgeGetUITheme() + 1;
			WorldRenderBridgeSetUITheme(nextTheme);
			wchar_t wname[128];
			swprintf(wname, 128, L"%S", WorldRenderBridgeGetUIThemeName());
			ScreenMsg(FONT_MCOLOR_LTYELLOW, MSG_INTERFACE, L"[UI] Theme: %s", wname);
			return 0;
		}
		if (wParam == VK_F11 && (GetAsyncKeyState(VK_CONTROL) & 0x8000))
		{
			int nextPreset = PostProcessFX_CyclePreset();
			DBGC(0, "[FX] Ctrl+F11 pressed: active color grading is now %d (%S)", nextPreset, PostProcessFX_GetPresetName(nextPreset));
			ScreenMsg(FONT_MCOLOR_LTYELLOW, MSG_INTERFACE, L"[GRAPHICS] Color Grading: %s", PostProcessFX_GetPresetName(nextPreset));
			return 0; // Consume the event so the game doesn't process it
		}
		if (g_pfGameWindowProc != NULL)
		{
			g_pfGameWindowProc(hWindow, Message, wParam, lParam);
		}
		gfApplicationActive = TRUE;
		break;
	case WM_KEYUP:
	case WM_SYSKEYDOWN:
	case WM_SYSKEYUP:
	case WM_CHAR:
	case WM_TIMER:
	case WM_SETFOCUS:
	case WM_ACTIVATE:
		if (g_pfGameWindowProc != NULL)
		{
			g_pfGameWindowProc(hWindow, Message, wParam, lParam);
		}
		// In bridge mode, SDL3 manages the window and device, so surfaces never get lost.
		// Ensure the game clock and main loop stay active.
		gfApplicationActive = TRUE;
		break;
	case WM_CLOSE:
	case WM_DEVICECHANGE:
	case WM_USER:
		if (g_pfGameWindowProc != NULL)
		{
			g_pfGameWindowProc(hWindow, Message, wParam, lParam);
		}
		break;
	default:
		break;
	}
	return lResult;
}

// Loads the fullscreen backdrop texture used behind the centered 16:9 "square":
// BACKDROP.bmp in the game directory (native monitor size, any aspect) takes priority;
// otherwise a dark vertical gradient is generated so ultrawide monitors never show
// black letterbox bars.
void SDL3BridgeSetContentFullscreen( BOOLEAN fFull )
{
	gfSDL3BridgeContentFullscreen = fFull;
}

// Paints the backdrop into FRAME_BUFFER (game buffer, 16bpp) so screens without their own
// background artwork (difficulty setup, options...) get the same fullscreen image instead of
// a black void. Scaled to the actual SCREEN size; call once when (re)setting up a screen's
// background, in place of "ColorFillVideoSurfaceArea(FRAME_BUFFER, 0,0,SCREEN_W,SCREEN_H, 0)".
extern void SDL3BridgeBackdropToFrameBuffer(void)
{
	if (!gfSDL3BridgeActive || g_pSDL3BridgeBackdropSrf == NULL)
		return;

	if (g_pSDL3BridgeBackdropBlt == NULL)
	{
		g_pSDL3BridgeBackdropBlt = SDL_CreateSurface(SCREEN_WIDTH, SCREEN_HEIGHT, g_SDL3BridgeFrameFmt);
		if (g_pSDL3BridgeBackdropBlt == NULL)
		{
			DBGC(0, "[SDL] bridge backdrop 16bpp cache failed: %s", SDL_GetError());
			return;
		}
	}

	// BlitScaled converts colors (ARGB32 -> game 16bpp) and scales to SCREEN size in one pass.
	if (!SDL_BlitSurfaceScaled(g_pSDL3BridgeBackdropSrf, NULL, g_pSDL3BridgeBackdropBlt, NULL, SDL_SCALEMODE_LINEAR))
		return;

	UINT32 uiPitch = 0;
	BYTE  *pBuf = (BYTE *)LockFrameBuffer(&uiPitch);
	if (pBuf == NULL)
		return;

	const UINT32 uiSrcPitch = g_pSDL3BridgeBackdropBlt->pitch;
	const UINT32 uiRowBytes = (UINT32)g_pSDL3BridgeBackdropBlt->w * 2; // 16bpp frame buffer
	for (INT32 y = 0; y < g_pSDL3BridgeBackdropBlt->h; ++y)
	{
		memcpy(pBuf + (size_t)y * uiPitch,
			(BYTE *)g_pSDL3BridgeBackdropBlt->pixels + (size_t)y * uiSrcPitch,
			uiRowBytes);
	}
	UnlockFrameBuffer();
}

// Drains the wheel steps accumulated by WM_MOUSEWHEEL handling (SDL3BridgeSubclassProc) since
// the last frame. The per-frame input poll (PollMouseAndQueueEvents) turns them into the same
// MOUSE_WHEEL_UP/DOWN events and gsMouseWheelDeltaValue the old WH_MOUSE hook produced.
extern void SDL3BridgeGetWheelDelta( INT32 *piSteps )
{
	*piSteps = g_iSDL3BridgeWheelSteps;
	g_iSDL3BridgeWheelSteps = 0;
}

static void SDL3BridgeLoadBackdrop(void)
{
	// Legacy BACKDROP.bmp and side gradient bars removed: all screens fill native aspect cleanly.
	if (g_pSDL3BridgeBackdropSrf != NULL)
	{
		SDL_DestroySurface(g_pSDL3BridgeBackdropSrf);
		g_pSDL3BridgeBackdropSrf = NULL;
	}
}

static BOOLEAN SDL3BridgeInit(void)
{
	SDL_PixelFormat fmt;

	// SDL_INIT_EVENTS is mandatory: the GPU present path relies on SDL_PumpEvents/SDL_PollEvent
	// to drain the Win32 message queue. Without it, SDL never learns about WM_SIZE/WM_PAINT and the
	// D3D12 swapchain is queried with a stale size, which surfaces as "Cannot use graphic pipeline".
	if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS) == FALSE)
	{
		DBGC(0, "[SDL] bridge SDL_Init failed: %s", SDL_GetError());
		return FALSE;
	}

	SDL_WindowFlags winFlags = SDL_WINDOW_RESIZABLE;
	if (iScreenMode != 1)
	{
		// Borderless window that covers the monitor. NOT always-on-top: the game must
		// yield to other windows (chat, Explorer) so screenshots and files can be
		// dragged in while it runs. Borderless + resizable still behaves like a
		// desktop-fullscreen window without grabbing the display exclusively.
		winFlags |= SDL_WINDOW_BORDERLESS;
	}

	g_pSDL3BridgeWindow = SDL_CreateWindow("Jagged Alliance 2 - 1.13 (SDL3 x64)", SCREEN_WIDTH, SCREEN_HEIGHT, winFlags);
	if (g_pSDL3BridgeWindow == NULL)
	{
		DBGC(0, "[SDL] bridge SDL_CreateWindow failed: %s", SDL_GetError());
		SDL_Quit();
		return FALSE;
	}

	if (iScreenMode == 1)
	{
		// Unified 1:1 Windowed mode: window client area equals SCREEN_WIDTH x SCREEN_HEIGHT.
		// Shrink (preserving aspect ratio) ONLY if the resolution exceeds usable monitor bounds.
		SDL_DisplayID DisplayID = SDL_GetDisplayForWindow(g_pSDL3BridgeWindow);
		SDL_Rect usable = { 0, 0, 1920, 1080 };
		if (!SDL_GetDisplayUsableBounds(DisplayID, &usable) || usable.w <= 0 || usable.h <= 0)
		{
			const SDL_DisplayMode *pDM = SDL_GetCurrentDisplayMode(DisplayID);
			if (pDM != NULL && pDM->w > 0 && pDM->h > 0)
			{
				usable.w = pDM->w;
				usable.h = pDM->h;
			}
		}
		INT32 maxW = (usable.w > 16) ? (usable.w - 16) : usable.w;
		INT32 maxH = (usable.h > 40) ? (usable.h - 40) : usable.h;
		INT32 winW = SCREEN_WIDTH;
		INT32 winH = SCREEN_HEIGHT;
		if (winW > maxW || winH > maxH)
		{
			float sx = (SCREEN_WIDTH  > 0) ? ((float)maxW / (float)SCREEN_WIDTH)  : 1.0f;
			float sy = (SCREEN_HEIGHT > 0) ? ((float)maxH / (float)SCREEN_HEIGHT) : 1.0f;
			float sc = (sx < sy) ? sx : sy;
			if (sc <= 0.0f) sc = 1.0f;
			winW = (INT32)((float)SCREEN_WIDTH  * sc + 0.5f);
			winH = (INT32)((float)SCREEN_HEIGHT * sc + 0.5f);
		}
		if (winW < 640) winW = SCREEN_WIDTH;
		if (winH < 480) winH = SCREEN_HEIGHT;

		g_iSDL3BridgeMonitorW = winW;
		g_iSDL3BridgeMonitorH = winH;
		SDL_SetWindowSize(g_pSDL3BridgeWindow, winW, winH);
		if (SCREEN_WIDTH > 0 && SCREEN_HEIGHT > 0)
		{
			float aspect = (float)SCREEN_WIDTH / (float)SCREEN_HEIGHT;
			SDL_SetWindowAspectRatio(g_pSDL3BridgeWindow, aspect, aspect);
		}
		// Optional explicit window position via environment variable JA2_WINDOW_POS="X,Y"
		// (used to place the window on a secondary monitor). Falls back to centered.
		{
			const char *pPosEnv = SDL_getenv("JA2_WINDOW_POS");
			INT32 iEnvX = 0, iEnvY = 0;
			if (pPosEnv != NULL && SDL_sscanf(pPosEnv, "%d,%d", &iEnvX, &iEnvY) == 2)
			{
				DBGC(0, "[SDL] bridge window pos from JA2_WINDOW_POS: %d,%d", iEnvX, iEnvY);
				SDL_SetWindowPosition(g_pSDL3BridgeWindow, iEnvX, iEnvY);
			}
			else
			{
				SDL_SetWindowPosition(g_pSDL3BridgeWindow, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
			}
		}
	}
	else
	{
		// Fullscreen mode: cover whole monitor
		SDL_DisplayID DisplayID = SDL_GetDisplayForWindow(g_pSDL3BridgeWindow);
		const SDL_DisplayMode *pCurrentMode = SDL_GetCurrentDisplayMode(DisplayID);
		if (pCurrentMode != NULL && pCurrentMode->w > 0 && pCurrentMode->h > 0)
		{
			g_iSDL3BridgeMonitorW = pCurrentMode->w;
			g_iSDL3BridgeMonitorH = pCurrentMode->h;
			SDL_SetWindowSize(g_pSDL3BridgeWindow, g_iSDL3BridgeMonitorW, g_iSDL3BridgeMonitorH);
		}
		SDL_SetWindowPosition(g_pSDL3BridgeWindow, 0, 0);
	}
	SDL_RaiseWindow(g_pSDL3BridgeWindow);
	// Keep the Windows pointer alive but invisible over the game window: the game draws
	// its own cursor image on top ("decoration"), while position/hover/clicks ride the
	// real system pointer. No mouse grab: SDL's grab+hidden management warps the pointer
	// away on every click.
	SDL3BridgeCreateInvisibleCursor();
	// ghWindow is not adopted yet at this point, so warp to the center of the monitor-sized
	// bridge window directly (the game content is centered in it anyway).
	SDL_WarpMouseInWindow(g_pSDL3BridgeWindow, g_iSDL3BridgeMonitorW / 2, g_iSDL3BridgeMonitorH / 2);
	DBGC(0, "[SDL] bridge cursor: invisible theme cursor (no grab), monitor=%dx%d window=%dx%d",
		g_iSDL3BridgeMonitorW, g_iSDL3BridgeMonitorH, SCREEN_WIDTH, SCREEN_HEIGHT);

	//
	// Step 1 (single window): adopt the bridge window as ghWindow.
	// - capture the native Win32 HWND of the SDL window;
	// - subclass its window proc so the game's WindowProcedure still gets keyboard/focus;
	// - point ghWindow at it so GetCursorPos()+ScreenToClient(ghWindow) stays correct and
	//   the 10ms clock timer (SetTimer on ghWindow) targets the live window.
	//
	g_hSDL3BridgeNative = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(g_pSDL3BridgeWindow), SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
	if (g_hSDL3BridgeNative != NULL)
	{
		g_pfSDL3OrigWndProc = (WNDPROC)GetWindowLongPtrW(g_hSDL3BridgeNative, GWLP_WNDPROC);
		SetWindowLongPtrW(g_hSDL3BridgeNative, GWLP_WNDPROC, (LONG_PTR)SDL3BridgeSubclassProc);
		// Make the transparent cursor the window CLASS cursor: the OS then applies it
		// automatically whenever the pointer enters the window, without waiting for a
		// WM_SETCURSOR (which only fires while the mouse is moving). This closes the
		// "windows cursor flashes through" gaps (SDL fast cursor switches, dialog re-sets).
		SetClassLongPtrW(g_hSDL3BridgeNative, GCLP_HCURSOR, (LONG_PTR)g_hSDL3BridgeInvisibleCursor);
		SetCursor(g_hSDL3BridgeInvisibleCursor);
		gfSDL3BridgeOwnsGhWindow = TRUE;
		DBGC(0, "[SDL] bridge owns ghWindow: hwnd=%p subclass=%p oldprocs=%p", (void*)g_hSDL3BridgeNative, (void*)SDL3BridgeSubclassProc, (void*)g_pfSDL3OrigWndProc);
	}
	else
	{
		DBGC(0, "[SDL] bridge own ghWindow FAILED (no native HWND), InitializeVideoManager will use its fallback window");
	}

	// Init SDL_GPU device and claim the SDL window — replaces SDL_Renderer entirely.
	if (!GPURendererInit(g_pSDL3BridgeWindow))
	{
		DBGC(0, "[SDL] GPURendererInit failed — cannot continue");
		SDL_DestroyWindow(g_pSDL3BridgeWindow);
		g_pSDL3BridgeWindow = NULL;
		SDL_Quit();
		return FALSE;
	}

	// Backdrop surfaces: loaded and ready for SDL3BridgePresent backdrop fill.
	SDL3BridgeLoadBackdrop();

	// Hand the loaded ARGB surface to the GPU layer: it is drawn as a fullscreen
	// backdrop behind the letterboxed game canvas, so ultrawide monitors never
	// show black bars. NULL-safe: the GPU side simply skips the backdrop pass.
	if (g_pSDL3BridgeBackdropSrf != NULL)
	{
		GPURendererSetBackdrop(g_pSDL3BridgeBackdropSrf->pixels,
		                       g_pSDL3BridgeBackdropSrf->w,
		                       g_pSDL3BridgeBackdropSrf->h,
		                       (int)g_pSDL3BridgeBackdropSrf->pitch);
	}

	// Game buffers are 16bpp; choose the exact SDL pixel format from the RGB masks that
	// GetRGBDistribution() already filled in (RGB565=0xf800/0x07e0/0x001f).
	fmt = SDL_GetPixelFormatForMasks(PIXEL_DEPTH, gusRedMask, gusGreenMask, gusBlueMask, 0);
	if (fmt == SDL_PIXELFORMAT_UNKNOWN)
	{
		DBGC(0, "[SDL] bridge pixel format fallback to RGB565 (masks %04x/%04x/%04x)", gusRedMask, gusGreenMask, gusBlueMask);
		fmt = SDL_PIXELFORMAT_RGB565;
	}
	g_SDL3BridgeFrameFmt = fmt;

	if (g_pSDL3StagingBuffer == NULL && SCREEN_WIDTH > 0 && SCREEN_HEIGHT > 0)
	{
		g_pSDL3StagingBuffer = (BYTE*)calloc(1, (size_t)SCREEN_WIDTH * SCREEN_HEIGHT * 2);
	}
	PostProcessFX_Init();

	gfSDL3BridgeActive = TRUE;
	DBGC(0, "[SDL] bridge init ok (GPURenderer): window=%p fmt=0x%x (%dx%d)",
		(void*)g_pSDL3BridgeWindow, (UINT32)fmt, SCREEN_WIDTH, SCREEN_HEIGHT);
	return TRUE;
}

static void SDL3BridgePresent(void)
{
	UINT32 uiPitch = 0;
	BYTE  *pSurface;

	if (!gfSDL3BridgeActive)
		return;

	// Event pumping is done by SDL3BridgePumpEvents() on the MAIN thread (WinMain).
	// RefreshScreen / SDL3BridgePresent run on the JA2 notify thread, where SDL forbids
	// SDL_PollEvent. We only read the frame-invalidation flag set by the pump.
	if (g_bSDL3BridgeFrameInvalidated)
	{
		g_bSDL3BridgeFrameInvalidated = FALSE;
		GPURendererInvalidateFrame();
	}

	// Minimised windows have no valid swapchain image: touching the GPU path would only
	// produce errors. Bail out early and let the game keep ticking.
	if (!GPURendererShouldPresent())
		return;

	pSurface = (BYTE *)LockFrameBuffer(&uiPitch);
	BOOLEAN fLockedFrame = TRUE;
	if (pSurface == NULL)
	{
		pSurface = (BYTE *)LockBackBuffer(&uiPitch);
		fLockedFrame = FALSE;
	}
	if (pSurface == NULL)
		return;

	BYTE *pUploadSource = pSurface;
	if (PostProcessFX_GetPreset() != COLOR_GRADE_OFF && g_pSDL3StagingBuffer != NULL)
	{
		PostProcessFX_ProcessFrame(
			(UINT16*)g_pSDL3StagingBuffer, (UINT32)SCREEN_WIDTH * 2,
			(const UINT16*)pSurface, uiPitch,
			SCREEN_WIDTH, SCREEN_HEIGHT);
		pUploadSource = g_pSDL3StagingBuffer;
		uiPitch = (UINT32)SCREEN_WIDTH * 2;
	}

	INT32 iOffX = 0, iOffY = 0, iViewW = 0, iViewH = 0;
	SDL3BridgeGetViewport(&iOffX, &iOffY, &iViewW, &iViewH);

	GPURendererPresent(pUploadSource, SCREEN_WIDTH, SCREEN_HEIGHT, (int)uiPitch,
	                   iOffX, iOffY, iViewW, iViewH);

	if (fLockedFrame)
		UnlockFrameBuffer();
	else
		UnlockBackBuffer();

	guiSDL3BridgePresent++;
	if (guiSDL3BridgePresent == 1)
		DBGC(0, "[GPU] FIRST PRESENT frame=1");
	else if ((guiSDL3BridgePresent & 0x3F) == 0)
	{
		POINT CurPos; RECT CurClip;
		CurPos.x = CurPos.y = 0;
		CurClip.left = CurClip.top = CurClip.right = CurClip.bottom = 0;
		GetCursorPos(&CurPos); GetClipCursor(&CurClip);
		DBGC(2, "[GPU] present frame=%u cursor=(%d,%d) game=(%d,%d)",
			guiSDL3BridgePresent, (int)CurPos.x, (int)CurPos.y,
			(int)gusMouseXPos, (int)gusMouseYPos);
	}
}

// Pump SDL events on the MAIN thread only. SDL3 asserts if SDL_PollEvent runs on any
// other thread, and RefreshScreen/SDL3BridgePresent can be invoked from the JA2 notify
// thread. Call this from the WinMain loop; it is a no-op until the bridge is active and
// before SDL_Init has run.
void SDL3BridgePumpEvents(void)
{
	if (!gfSDL3BridgeActive)
		return;

	SDL_Event ev;
	while (SDL_PollEvent(&ev))
	{
		switch (ev.type)
		{
		case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
			// Swapchain will be recreated by the backend; drop per-size frame resources so
			// the next Present() reallocates the texture + transfer buffer at the new size.
			g_bSDL3BridgeFrameInvalidated = TRUE;
			break;

		case SDL_EVENT_WINDOW_MINIMIZED:
		case SDL_EVENT_WINDOW_RESTORED:
			// Window visibility changed; per-size resources stay valid, but the backend
			// should re-query the swapchain on the next frame.
			g_bSDL3BridgeFrameInvalidated = TRUE;
			break;

		case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
			// The Win32 subclass still owns WM_CLOSE handling; we only swallow SDL's copy
			// so it does not leak into the queue forever.
			break;

		default:
			break;
		}
	}
}

static void SDL3BridgeShutdown(void)
{
	if (!gfSDL3BridgeActive)
		return;
	DBGC(0, "[SDL] SDL3BridgeShutdown start");
	if (g_pSDL3BridgeBackdropBlt != NULL) { DBGC(0, "[SDL] Destroy backdrop blt"); SDL_DestroySurface(g_pSDL3BridgeBackdropBlt); g_pSDL3BridgeBackdropBlt = NULL; }
	if (g_pSDL3BridgeBackdropSrf != NULL) { DBGC(0, "[SDL] Destroy backdrop srf"); SDL_DestroySurface(g_pSDL3BridgeBackdropSrf); g_pSDL3BridgeBackdropSrf = NULL; }
	if (g_pSDL3StagingBuffer != NULL) { DBGC(0, "[SDL] free staging buf"); free(g_pSDL3StagingBuffer); g_pSDL3StagingBuffer = NULL; }
	DBGC(0, "[SDL] PostProcessFX_Shutdown");
	PostProcessFX_Shutdown();
	DBGC(0, "[SDL] GPURendererShutdown");
	GPURendererShutdown();
	if (g_pSDL3BridgeWindow  != NULL)  { DBGC(0, "[SDL] SDL_DestroyWindow"); SDL_DestroyWindow(g_pSDL3BridgeWindow);   g_pSDL3BridgeWindow   = NULL; }
	// Drop the transparent class cursor before destroying the cursor handle it references.
	if (g_hSDL3BridgeNative != NULL) { DBGC(0, "[SDL] SetClassLongPtrW GCLP_HCURSOR 0"); SetClassLongPtrW(g_hSDL3BridgeNative, GCLP_HCURSOR, 0L); g_hSDL3BridgeNative = NULL; }
	if (g_hSDL3BridgeInvisibleCursor != NULL) { DBGC(0, "[SDL] DestroyCursor"); DestroyCursor(g_hSDL3BridgeInvisibleCursor); g_hSDL3BridgeInvisibleCursor = NULL; }
	if (g_pSDL3CurrentHardwareCursor != NULL) {
		DBGC(0, "[SDL] Destroy hardware cursor");
		SDL_DestroyCursor(g_pSDL3CurrentHardwareCursor);
		g_pSDL3CurrentHardwareCursor = NULL;
	}
	DBGC(0, "[SDL] SDL_Quit");
	SDL_Quit();
	gfSDL3BridgeActive = FALSE;
	DBGC(0, "[SDL] bridge shutdown done");
}



///////////////////////////////////////////////////////////////////////////////////////////////////

BOOLEAN InitializeVideoManager(HINSTANCE hInstance, UINT16 usCommandShow, void *WindowProc)
{
	UINT32		uiIndex, uiPitch;
	HWND			hWindow;
	WNDCLASS		WindowClass;
	UINT8		 ClassName[] = APPLICATION_NAME;
	PTR			pTmpPointer;

	//
	// Register debug topics
	//

	RegisterDebugTopic(TOPIC_VIDEO, "Video");
	DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, "Initializing the video manager");
	DBGC(0, "[VID] InitializeVideoManager start");

	// Step 1 (single window): remember the game's window proc so the bridge-window
	// subclass can forward keyboard/focus/timer messages to it.
	g_pfGameWindowProc = (WNDPROC) WindowProc;

	//
	// SDL3 is the video backend now. Create the SDL window FIRST and make it the single,
	// real window (owner of ghWindow). The game has no second windowing backend left, so
	// there is nothing to bind to this HWND: all rendering is CPU-side VideoSurface blitting
	// that SDL3BridgePresent() hands to SDL3. Having exactly one window is also what made
	// the OS cursor and the mouse coordinates stop fighting with the game window.
	//
	hWindow = NULL;
	if (SDL3BridgeInit() && gfSDL3BridgeOwnsGhWindow)
	{
		hWindow = g_hSDL3BridgeNative;
		DBGC(0, "[VID] SDL3 window is the sole window: hwnd=%p", (void*)hWindow);
	}
	else
	{
		DBGC(0, "[VID] SDL3 window unavailable: falling back to a plain Win32 window");
	}

	/////////////////////////////////////////////////////////////////////////////////////////////////
	//
	// Last-resort fallback, only reached if the SDL3 window could not be created. It is a
	// bare Win32 window owned by the game's own WindowProc - no SDL, no GPU renderer, and
	// consequently no picture: the framebuffer still gets painted, but nothing presents it.
	// It exists so that message handling, timers and shutdown paths stay coherent instead of
	// running against a NULL HWND. Treat it as a diagnostic state, not a working mode.
	//
	// <<<<<<<<< Don't change this >>>>>>>>
	//
	/////////////////////////////////////////////////////////////////////////////////////////////////

	if (hWindow == NULL)
	{
	WindowClass.style = CS_HREDRAW | CS_VREDRAW;
	WindowClass.lpfnWndProc = (WNDPROC) WindowProc;
	WindowClass.cbClsExtra = 0;
	WindowClass.cbWndExtra = 0;
	WindowClass.hInstance = hInstance;
	WindowClass.hIcon = LoadIcon(hInstance,	MAKEINTRESOURCE( IDI_ICON1 ) );
	WindowClass.hCursor = NULL;
	WindowClass.hbrBackground = NULL;
	WindowClass.lpszMenuName = NULL;
	WindowClass.lpszClassName = (LPCSTR) ClassName;
	RegisterClass(&WindowClass);

	//
	// Get a window handle for our application (gotta have on of those)
	// Don't change this
	//
	if( 1==iScreenMode )	// windowed mode
	{
		RECT window;
		DWORD style;
		DWORD exstyle;

		window.top = 0;
		window.left = 0;
		window.right = SCREEN_WIDTH;
		window.bottom = SCREEN_HEIGHT;

		exstyle = WS_EX_APPWINDOW;
		style = WS_OVERLAPPEDWINDOW & (~(WS_MAXIMIZEBOX | WS_SYSMENU));

		AdjustWindowRectEx( &window, style, FALSE, exstyle);
		OffsetRect( &window, -window.left, -window.top);

		ptWindowSize.x = window.right;
		ptWindowSize.y = window.bottom;

		hWindow = CreateWindowEx(exstyle, (LPCSTR) ClassName, "Jagged Alliance 2", style, window.left, window.top, window.right, window.bottom, NULL, NULL, hInstance, NULL);
		GetClientRect( hWindow, &window);
		window.top = window.top;
	}
	else	// fullscreen mode
	{
		hWindow = CreateWindowEx(WS_EX_TOPMOST, (LPCSTR) ClassName, "Jagged Alliance 2", WS_POPUP | WS_VISIBLE, 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, NULL, NULL, hInstance, NULL);
	}
	} // if (hWindow == NULL) plain Win32 fallback window
	if (hWindow == NULL)
	{
		DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, "Failed to create window frame");
		return FALSE;
	}
	DBGC(0, "[VID] window created hwnd=%p (mode=%s, %dx%d)", hWindow, 1==iScreenMode ? "windowed" : "fullscreen", SCREEN_WIDTH, SCREEN_HEIGHT);

	//
	// Okay, now hide the cursor for the window.
	//
	SetCursor( NULL);

	//
	// Excellent. Now we record the hWindow variable for posterity (not)
	//

	memset( gpFrameData, 0, sizeof( gpFrameData ) );

	ghWindow = hWindow;

	ShowWindow(hWindow, usCommandShow);
	UpdateWindow(hWindow);
	SetFocus(hWindow);

	// When SDL3 owns the window, its WM_CREATE was consumed inside SDL_CreateWindow before our
	// subclass existed, so WindowProcedure never saw it. Run the platform clock/timer setup (the
	// old WM_CREATE body) explicitly on the live window.
	if (gfSDL3BridgeActive)
	{
		CreateStandardGamingPlatform(hWindow);
	}

	/////////////////////////////////////////////////////////////////////////////////////////////////
	//
	// Video surfaces are CPU-backed VideoSurface objects; the SDL3 bridge owns the window,
	// display mode and present path.
	//
	/////////////////////////////////////////////////////////////////////////////////////////////////

	gusScreenWidth = SCREEN_WIDTH;
	gusScreenHeight = SCREEN_HEIGHT;
	gubScreenPixelDepth = PIXEL_DEPTH;

	/////////////////////////////////////////////////////////////////////////////////////////////////
	//
	// Setup all the surfaces
	//
	/////////////////////////////////////////////////////////////////////////////////////////////////

	//
	// Initialize Primary Surface along with BackBuffer
	//

	{
		// Primary surface is a CPU-backed placeholder: the SDL3 bridge never Blt/Flip to it -
		// SDL3BridgePresent() is the only present path and it uploads straight from the backbuffer.
		gpPrimarySurface = VideoSurface_Create(SCREEN_WIDTH, SCREEN_HEIGHT, PIXEL_DEPTH);
	}

	if (1 == iScreenMode || gfSDL3BridgeActive)
	{
		// Staging backbuffer: the SDL3 bridge presents from this surface.
		gpBackBuffer = VideoSurface_Create(SCREEN_WIDTH, SCREEN_HEIGHT, PIXEL_DEPTH);
	}

	//
	// Initialize the frame buffer
	//

	gpFrameBuffer = VideoSurface_Create(SCREEN_WIDTH, SCREEN_HEIGHT, PIXEL_DEPTH);

	//
	// Blank out the frame buffer
	//

	pTmpPointer = LockFrameBuffer(&uiPitch);
	memset(pTmpPointer, 0, SCREEN_HEIGHT * uiPitch);
	UnlockFrameBuffer();

	extern SGPRect ClippingRect;
	ClippingRect.iLeft = 0;
	ClippingRect.iTop = 0;
	ClippingRect.iRight = SCREEN_WIDTH;
	ClippingRect.iBottom = SCREEN_HEIGHT;

	//
	// Initialize the main mouse surfaces
	//

	gpMouseCursor = VideoSurface_Create(MAX_CURSOR_WIDTH, MAX_CURSOR_HEIGHT, PIXEL_DEPTH);

	VideoSurface_SetColorKey( gpMouseCursor, 0 );

	//
	// Initialize the main mouse original surface
	//

	gpMouseCursorOriginal = VideoSurface_Create(MAX_CURSOR_WIDTH, MAX_CURSOR_HEIGHT, PIXEL_DEPTH);

	//
	// Initialize the main mouse background surfaces. There are two of them (one for each of the Primary
	// and Backbuffer surfaces
	//

	for (uiIndex = 0; uiIndex < 1; uiIndex++)
	{
		//
		// Initialize various mouse background variables
		//

		gMouseCursorBackground[uiIndex].fRestore = FALSE;

		//
		// Initialize the video surfaces for the mouse background
		//

		gMouseCursorBackground[uiIndex].pSurface = VideoSurface_Create(MAX_CURSOR_WIDTH, MAX_CURSOR_HEIGHT, PIXEL_DEPTH);
	}

	//
	// Initialize state variables
	//

	guiFrameBufferState			= BUFFER_DIRTY;
	guiMouseBufferState			= BUFFER_DISABLED;
	guiVideoManagerState		 = VIDEO_ON;
	guiRefreshThreadState		= THREAD_OFF;
	guiDirtyRegionCount			= 0;
	gfForceFullScreenRefresh	 = TRUE;
	gpFrameBufferRefreshOverride = NULL;
	gpCursorStore				= NULL;
	gfPrintFrameBuffer			= FALSE;
	guiPrintFrameBufferIndex	 = 0;

	//
	// This function must be called to setup RGB information
	//

	if (GetRGBDistribution() == FALSE)
	{
		DBGC(0, "[VID] InitializeVideoManager FAILED (GetRGBDistribution)");
		return FALSE;
	}

	DBGC(0, "[VID] InitializeVideoManager OK: primary=%p back=%p frame=%p depth=%u",
		(void*)gpPrimarySurface, (void*)gpBackBuffer, (void*)gpFrameBuffer, PIXEL_DEPTH);

	// SDL3 was started at the top of this function and owns the only window; presentation goes
	// through SDL3BridgePresent() alone.
	if (gfSDL3BridgeActive)
	{
		DBGC(0, "[VID] SDL3 bridge ACTIVE (sole present path)");
	}
	return TRUE;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void VideoManager_ClearPrimarySurfaces(void)
{
	gpPrimarySurface = NULL;
	gpBackBuffer = NULL;
	gpFrameBuffer = NULL;
	// Mouse buffer might also alias one of the cursor surfaces depending on iUseWinFonts
	if ( iUseWinFonts ) {
		gpMouseCursorOriginal = NULL;
	} else {
		gpMouseCursor = NULL;
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void ShutdownVideoManager(void)
{
	//UINT32	uiRefreshThreadState;

	DBGC(0, "[VID] ShutdownVideoManager start");
	DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, "Shutting down the video manager");

	//
	// Toggle the state of the video manager to indicate to the refresh thread that it needs to shut itself
	// down
	//

	if(gpMouseCursorOriginal)
	{
		VideoSurface_Destroy( gpMouseCursorOriginal );
		gpMouseCursorOriginal = NULL;
	}
	if(gpMouseCursor)
	{
		VideoSurface_Destroy( gpMouseCursor );
		gpMouseCursor = NULL;
	}
	// gMouseCursorBackground[1].pSurface may alias [0].pSurface due to per-frame memcpy
	// in mouse handling. Clear the alias first to prevent double-free.
	if(gMouseCursorBackground[1].pSurface == gMouseCursorBackground[0].pSurface)
	{
		gMouseCursorBackground[1].pSurface = NULL;
	}
	for(UINT32 uiIdx=0; uiIdx < 2; uiIdx++)
	{
		if(gMouseCursorBackground[uiIdx].pSurface)
		{
			VideoSurface_Destroy( gMouseCursorBackground[uiIdx].pSurface );
			gMouseCursorBackground[uiIdx].pSurface = NULL;
		}
	}
	if(gpBackBuffer)
	{
		VideoSurface_Destroy( gpBackBuffer );
		gpBackBuffer = NULL;
	}
	if(gpPrimarySurface)
	{
		VideoSurface_Destroy( gpPrimarySurface );
		gpPrimarySurface = NULL;
	}
	if(gpFrameBuffer)
	{
		VideoSurface_Destroy( gpFrameBuffer );
		gpFrameBuffer = NULL;
	}

	guiVideoManagerState = VIDEO_OFF;

	if (gpCursorStore != NULL)
	{
		DeleteVideoObject(gpCursorStore);
		gpCursorStore = NULL;
	}

	// ATE: Release mouse cursor!
	FreeMouseCursor( FALSE );

	UnRegisterDebugTopic(TOPIC_VIDEO, "Video");

	// SDL3-migration bridge teardown
	SDL3BridgeShutdown();
	DBGC(0, "[VID] ShutdownVideoManager done");
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void SuspendVideoManager(void)
{
	if (gfSDL3BridgeActive)
		return;

	guiVideoManagerState = VIDEO_SUSPENDED;

}

/////////////////////////////////////////////////////////////////////////////////////////////////
//

BOOLEAN RestoreVideoManager(void)
{
	if (gfSDL3BridgeActive)
		return TRUE;

	//
	// Make sure the video manager is indeed suspended before moving on
	//

	if (guiVideoManagerState == VIDEO_SUSPENDED)
	{
		//
		// Restore the Primary and Backbuffer
		//

		//
		// Restore the mouse surfaces and make sure to initialize the gpMouseCursor surface
		//

		guiMouseBufferState = BUFFER_DIRTY;

		//
		// Set the video state to VIDEO_ON
		//

		guiFrameBufferState = BUFFER_DIRTY;
		guiMouseBufferState = BUFFER_DIRTY;
		gfForceFullScreenRefresh = TRUE;
		guiVideoManagerState = VIDEO_ON;
		return TRUE;
	}
	else
	{
		return FALSE;
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void GetCurrentVideoSettings( UINT16 *usWidth, UINT16 *usHeight, UINT8 *ubBitDepth )
{
	*usWidth = (UINT16) gusScreenWidth;
	*usHeight = (UINT16) gusScreenHeight;
	*ubBitDepth = (UINT8) gubScreenPixelDepth;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

BOOLEAN CanBlitToFrameBuffer(void)
{
	BOOLEAN fCanBlit;

	//
	// W A R N I N G ---- W A R N I N G ---- W A R N I N G ---- W A R N I N G ---- W A R N I N G ----
	//
	// This function is intended to be called by a thread which has already locked the
	// FRAME_BUFFER_MUTEX mutual exclusion section. Anything else will cause the application to
	// yack
	//

	fCanBlit = (guiFrameBufferState == BUFFER_READY);

	return fCanBlit;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

BOOLEAN CanBlitToMouseBuffer(void)
{
	BOOLEAN fCanBlit;

	//
	// W A R N I N G ---- W A R N I N G ---- W A R N I N G ---- W A R N I N G ---- W A R N I N G ----
	//
	// This function is intended to be called by a thread which has already locked the
	// MOUSE_BUFFER_MUTEX mutual exclusion section. Anything else will cause the application to
	// yack
	//

	fCanBlit = (guiMouseBufferState == BUFFER_READY);

	return fCanBlit;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void InvalidateRegion(INT32 iLeft, INT32 iTop, INT32 iRight, INT32 iBottom)
{
	if (gfForceFullScreenRefresh == TRUE)
	{
		//
		// There's no point in going on since we are forcing a full screen refresh
		//

		return;
	}

	if (guiDirtyRegionCount < MAX_DIRTY_REGIONS)
	{
		//
		// Well we haven't broken the MAX_DIRTY_REGIONS limit yet, so we register the new region
		//

		// DO SOME PREMIMARY CHECKS FOR VALID RECTS
		if ( iLeft < 0 )
			iLeft = 0;

		if ( iTop < 0 )
			iTop = 0;

		if ( iRight > SCREEN_WIDTH )
			iRight = SCREEN_WIDTH;

		if ( iBottom > SCREEN_HEIGHT )
			iBottom = SCREEN_HEIGHT;

		if (	( iRight - iLeft ) <= 0 )
			return;

		if (	( iBottom - iTop ) <= 0 )
			return;

		gListOfDirtyRegions[guiDirtyRegionCount].iLeft	= iLeft;
		gListOfDirtyRegions[guiDirtyRegionCount].iTop	= iTop;
		gListOfDirtyRegions[guiDirtyRegionCount].iRight	= iRight;
		gListOfDirtyRegions[guiDirtyRegionCount].iBottom = iBottom;

		//		gDirtyRegionFlags[ guiDirtyRegionCount ] = TRUE;

		guiDirtyRegionCount++;

	}
	else
	{
		//
		// The MAX_DIRTY_REGIONS limit has been exceeded. Therefore we arbitrarely invalidate the entire
		// screen and force a full screen refresh
		//
		guiDirtyRegionExCount = 0;
		guiDirtyRegionCount = 0;
		gfForceFullScreenRefresh = TRUE;
	}
}


void InvalidateRegionEx(INT32 iLeft, INT32 iTop, INT32 iRight, INT32 iBottom, UINT32 uiFlags )
{
	INT32 iOldBottom;

	iOldBottom = iBottom;

	// Check if we are spanning the rectangle - if so slit it up!
	if ( iTop <= gsVIEWPORT_WINDOW_END_Y && iBottom > gsVIEWPORT_WINDOW_END_Y )
	{
		// Add new top region
		iBottom				= gsVIEWPORT_WINDOW_END_Y;
		AddRegionEx( iLeft, iTop, iRight, iBottom, uiFlags );

		// Add new bottom region
		iTop	= gsVIEWPORT_WINDOW_END_Y;
		iBottom	= iOldBottom;
		AddRegionEx( iLeft, iTop, iRight, iBottom, uiFlags );

	}
	else
	{
		AddRegionEx( iLeft, iTop, iRight, iBottom, uiFlags );
	}
}


void AddRegionEx(INT32 iLeft, INT32 iTop, INT32 iRight, INT32 iBottom, UINT32 uiFlags )
{

	if (guiDirtyRegionExCount < MAX_DIRTY_REGIONS)
	{

		// DO SOME PREMIMARY CHECKS FOR VALID RECTS
		if ( iLeft < 0 )
			iLeft = 0;

		if ( iTop < 0 )
			iTop = 0;

		if ( iRight > SCREEN_WIDTH )
			iRight = SCREEN_WIDTH;

		if ( iBottom > SCREEN_HEIGHT )
			iBottom = SCREEN_HEIGHT;

		if (	( iRight - iLeft ) <= 0 )
			return;

		if (	( iBottom - iTop ) <= 0 )
			return;



		gDirtyRegionsEx[ guiDirtyRegionExCount ].iLeft	= iLeft;
		gDirtyRegionsEx[ guiDirtyRegionExCount ].iTop	= iTop;
		gDirtyRegionsEx[ guiDirtyRegionExCount ].iRight	= iRight;
		gDirtyRegionsEx[ guiDirtyRegionExCount ].iBottom = iBottom;

		gDirtyRegionsFlagsEx[ guiDirtyRegionExCount ] = uiFlags;

		guiDirtyRegionExCount++;

	}
	else
	{
		guiDirtyRegionExCount = 0;
		guiDirtyRegionCount = 0;
		gfForceFullScreenRefresh = TRUE;

	}
}


///////////////////////////////////////////////////////////////////////////////////////////////////

void InvalidateRegions(SGPRect *pArrayOfRegions, UINT32 uiRegionCount)
{
	if (gfForceFullScreenRefresh == TRUE)
	{
		//
		// There's no point in going on since we are forcing a full screen refresh
		//

		return;
	}

	if ((guiDirtyRegionCount + uiRegionCount) < MAX_DIRTY_REGIONS)
	{
		UINT32 uiIndex;

		for (uiIndex = 0; uiIndex < uiRegionCount; uiIndex++)
		{
			//
			// Well we haven't broken the MAX_DIRTY_REGIONS limit yet, so we register the new region
			//

			gListOfDirtyRegions[guiDirtyRegionCount].iLeft	= pArrayOfRegions[uiIndex].iLeft;
			gListOfDirtyRegions[guiDirtyRegionCount].iTop	= pArrayOfRegions[uiIndex].iTop;
			gListOfDirtyRegions[guiDirtyRegionCount].iRight	= pArrayOfRegions[uiIndex].iRight;
			gListOfDirtyRegions[guiDirtyRegionCount].iBottom = pArrayOfRegions[uiIndex].iBottom;

			guiDirtyRegionCount++;
		}
	}
	else
	{
		guiDirtyRegionCount = 0;
		gfForceFullScreenRefresh = TRUE;
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void InvalidateScreen(void)
{
	//
	// W A R N I N G ---- W A R N I N G ---- W A R N I N G ---- W A R N I N G ---- W A R N I N G ----
	//
	// This function is intended to be called by a thread which has already locked the
	// FRAME_BUFFER_MUTEX mutual exclusion section. Anything else will cause the application to
	// yack
	//

	guiDirtyRegionCount = 0;
	guiDirtyRegionExCount = 0;
	gfForceFullScreenRefresh = TRUE;
	guiFrameBufferState = BUFFER_DIRTY;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void InvalidateFrameBuffer(void)
{
	//
	// W A R N I N G ---- W A R N I N G ---- W A R N I N G ---- W A R N I N G ---- W A R N I N G ----
	//
	// This function is intended to be called by a thread which has already locked the
	// FRAME_BUFFER_MUTEX mutual exclusion section. Anything else will cause the application to
	// yack
	//

	guiFrameBufferState = BUFFER_DIRTY;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void SetFrameBufferRefreshOverride(PTR pFrameBufferRefreshOverride)
{

	gpFrameBufferRefreshOverride = (void (__cdecl *)(void))pFrameBufferRefreshOverride;
}

//#define SCROLL_TEST

///////////////////////////////////////////////////////////////////////////////////////////////////
void ScrollJA2Background(UINT32 uiDirection, INT16 sScrollXIncrement, INT16 sScrollYIncrement, VideoSurface *pSource, VideoSurface *pDest, BOOLEAN fRenderStrip, UINT32 uiCurrentMouseBackbuffer )
{
	UINT16 usWidth, usHeight;
	UINT8	ubBitDepth;
	static RECT	Region;
	static UINT16	usMouseXPos, usMouseYPos;
	static RECT		StripRegions[ 2 ], MouseRegion;
	UINT16				usNumStrips = 0;
	INT32					cnt;
	INT16					sShiftX, sShiftY;
	INT32					uiCountY;
	UINT32					uiDestPitchBYTES;


	GetCurrentVideoSettings( &usWidth, &usHeight, &ubBitDepth );
	usHeight=(gsVIEWPORT_WINDOW_END_Y - gsVIEWPORT_WINDOW_START_Y );
	uiDestPitchBYTES = (usWidth * ubBitDepth) / 8;

	//	pSource = gpFrameBuffer;
	//	pDest = gpFrameBuffer;

	///zmiany
	StripRegions[ 0 ].left	= gsVIEWPORT_START_X ;
	StripRegions[ 0 ].right	= gsVIEWPORT_END_X	;
	StripRegions[ 0 ].top	= gsVIEWPORT_WINDOW_START_Y ;
	StripRegions[ 0 ].bottom = gsVIEWPORT_WINDOW_END_Y ;
	StripRegions[ 1 ].left	= gsVIEWPORT_START_X ;
	StripRegions[ 1 ].right	= gsVIEWPORT_END_X;
	StripRegions[ 1 ].top	= gsVIEWPORT_WINDOW_START_Y;
	StripRegions[ 1 ].bottom = gsVIEWPORT_WINDOW_END_Y;

	MouseRegion.left		= gMouseCursorBackground[ uiCurrentMouseBackbuffer ].usLeft;
	MouseRegion.top			= gMouseCursorBackground[ uiCurrentMouseBackbuffer ].usTop;
	MouseRegion.right		= gMouseCursorBackground[ uiCurrentMouseBackbuffer ].usRight;
	MouseRegion.bottom	= gMouseCursorBackground[ uiCurrentMouseBackbuffer ].usBottom;

	usMouseXPos					= gMouseCursorBackground[ uiCurrentMouseBackbuffer ].usMouseXPos;
	usMouseYPos					= gMouseCursorBackground[ uiCurrentMouseBackbuffer ].usMouseYPos;

	switch (uiDirection)
	{
	case SCROLL_LEFT:

		Region.left = 0;
		Region.top = gsVIEWPORT_WINDOW_START_Y;
		Region.right = usWidth-(sScrollXIncrement);
		Region.bottom = gsVIEWPORT_WINDOW_START_Y + usHeight;

		VideoSurface_BlitFast( pDest, sScrollXIncrement, gsVIEWPORT_WINDOW_START_Y, pSource, (const RECT*)&Region, VS_BLT_FAST );

		// memset z-buffer
		for(uiCountY = gsVIEWPORT_WINDOW_START_Y; uiCountY < gsVIEWPORT_WINDOW_END_Y; uiCountY++)
		{
			memset((UINT8 *)gpZBuffer+(uiCountY*uiDestPitchBYTES), 0, sScrollXIncrement*2);
		}

		StripRegions[ 0 ].right =(INT16)(gsVIEWPORT_START_X+sScrollXIncrement);
		usMouseXPos += sScrollXIncrement;

		usNumStrips = 1;
		break;

	case SCROLL_RIGHT:


		Region.left = sScrollXIncrement ;
		Region.top = gsVIEWPORT_WINDOW_START_Y;
		Region.right = usWidth;
		Region.bottom = gsVIEWPORT_WINDOW_START_Y + usHeight;

		if (Region.left >= Region.right)
		{
			break;
		}

		VideoSurface_BlitFast( pDest, 0, gsVIEWPORT_WINDOW_START_Y, pSource, (const RECT*)&Region, VS_BLT_FAST );

		// memset z-buffer
		for(uiCountY= gsVIEWPORT_WINDOW_START_Y; uiCountY < gsVIEWPORT_WINDOW_END_Y; uiCountY++)
		{
			memset((UINT8 *)gpZBuffer+(uiCountY*uiDestPitchBYTES) + ( ( gsVIEWPORT_END_X - sScrollXIncrement ) * 2 ), 0,
				sScrollXIncrement*2);
		}


		//for(uiCountY=0; uiCountY < usHeight; uiCountY++)
		//{
		//	memcpy(pDestBuf+(uiCountY*uiDestPitchBYTES),
		//					pSrcBuf+(uiCountY*uiDestPitchBYTES)+sScrollXIncrement*uiBPP,
		//					uiDestPitchBYTES-sScrollXIncrement*uiBPP);
		//}

		StripRegions[ 0 ].left =(INT16)(gsVIEWPORT_END_X-sScrollXIncrement);
		usMouseXPos -= sScrollXIncrement;

		usNumStrips = 1;
		break;

	case SCROLL_UP:

		Region.left = 0;
		Region.top = gsVIEWPORT_WINDOW_START_Y;
		Region.right = usWidth;
		Region.bottom = gsVIEWPORT_WINDOW_START_Y + usHeight - sScrollYIncrement;

		VideoSurface_BlitFast( pDest, 0, gsVIEWPORT_WINDOW_START_Y + sScrollYIncrement, pSource, (const RECT*)&Region, VS_BLT_FAST );


		for(uiCountY=sScrollYIncrement-1+gsVIEWPORT_WINDOW_START_Y; uiCountY >= gsVIEWPORT_WINDOW_START_Y; uiCountY--)
		{
			memset((UINT8 *)gpZBuffer+(uiCountY*uiDestPitchBYTES), 0,
				uiDestPitchBYTES);
		}

		//for(uiCountY=usHeight-1; uiCountY >= sScrollYIncrement; uiCountY--)
		//{
		//	memcpy(pDestBuf+(uiCountY*uiDestPitchBYTES),
		//					pSrcBuf+((uiCountY-sScrollYIncrement)*uiDestPitchBYTES),
		//					uiDestPitchBYTES);
		//}
		StripRegions[ 0 ].bottom =(INT16)(gsVIEWPORT_WINDOW_START_Y+sScrollYIncrement);
		usNumStrips = 1;

		usMouseYPos += sScrollYIncrement;

		break;

	case SCROLL_DOWN:

		Region.left = 0;
		Region.top = gsVIEWPORT_WINDOW_START_Y + sScrollYIncrement;
		Region.right = usWidth;
		Region.bottom = gsVIEWPORT_WINDOW_START_Y + usHeight;

		VideoSurface_BlitFast( pDest, 0, gsVIEWPORT_WINDOW_START_Y, pSource, (const RECT*)&Region, VS_BLT_FAST );

		// Zero out z
		for(uiCountY=(gsVIEWPORT_WINDOW_END_Y - sScrollYIncrement ); uiCountY < gsVIEWPORT_WINDOW_END_Y; uiCountY++)
		{
			memset((UINT8 *)gpZBuffer+(uiCountY*uiDestPitchBYTES), 0,
				uiDestPitchBYTES);
		}

		//for(uiCountY=0; uiCountY < (usHeight-sScrollYIncrement); uiCountY++)
		//{
		//	memcpy(pDestBuf+(uiCountY*uiDestPitchBYTES),
		//					pSrcBuf+((uiCountY+sScrollYIncrement)*uiDestPitchBYTES),
		//					uiDestPitchBYTES);
		//}

		StripRegions[ 0 ].top = (INT16)(gsVIEWPORT_WINDOW_END_Y-sScrollYIncrement);
		usNumStrips = 1;

		usMouseYPos -= sScrollYIncrement;

		break;

	case SCROLL_UPLEFT:

		Region.left = 0;
		Region.top = gsVIEWPORT_WINDOW_START_Y;
		Region.right = usWidth-(sScrollXIncrement);
		Region.bottom = gsVIEWPORT_WINDOW_START_Y + usHeight - sScrollYIncrement;

		VideoSurface_BlitFast( pDest, sScrollXIncrement, gsVIEWPORT_WINDOW_START_Y, pSource, (const RECT*)&Region, VS_BLT_FAST );

		// memset z-buffer
		for(uiCountY=gsVIEWPORT_WINDOW_START_Y; uiCountY < gsVIEWPORT_WINDOW_END_Y; uiCountY++)
		{
			memset((UINT8 *)gpZBuffer+(uiCountY*uiDestPitchBYTES), 0, sScrollXIncrement*2);

		}
		for(uiCountY=gsVIEWPORT_WINDOW_START_Y + sScrollYIncrement-1; uiCountY >= gsVIEWPORT_WINDOW_START_Y; uiCountY--)
		{
			memset((UINT8 *)gpZBuffer+(uiCountY*uiDestPitchBYTES), 0, uiDestPitchBYTES);
		}


		StripRegions[ 0 ].right =	(INT16)(gsVIEWPORT_START_X+sScrollXIncrement);
		StripRegions[ 1 ].bottom = (INT16)(gsVIEWPORT_WINDOW_START_Y+sScrollYIncrement);
		StripRegions[ 1 ].left	= (INT16)(gsVIEWPORT_START_X+sScrollXIncrement);
		usNumStrips = 2;

		usMouseYPos += sScrollYIncrement;
		usMouseXPos += sScrollXIncrement;

		break;

	case SCROLL_UPRIGHT:

		Region.left = sScrollXIncrement;
		Region.top = gsVIEWPORT_WINDOW_START_Y;
		Region.right = usWidth;
		Region.bottom = gsVIEWPORT_WINDOW_START_Y + usHeight - sScrollYIncrement;

		VideoSurface_BlitFast( pDest, sScrollXIncrement, gsVIEWPORT_WINDOW_START_Y, pSource, (const RECT*)&Region, VS_BLT_FAST );

		// memset z-buffer
		for(uiCountY=gsVIEWPORT_WINDOW_START_Y; uiCountY < gsVIEWPORT_WINDOW_END_Y; uiCountY++)
		{
			memset((UINT8 *)gpZBuffer+(uiCountY*uiDestPitchBYTES) + ( ( gsVIEWPORT_END_X - sScrollXIncrement ) * 2 ), 0,
				sScrollXIncrement*2);
		}
		for(uiCountY=gsVIEWPORT_WINDOW_START_Y + sScrollYIncrement-1; uiCountY >= gsVIEWPORT_WINDOW_START_Y; uiCountY--)
		{
			memset((UINT8 *)gpZBuffer+(uiCountY*uiDestPitchBYTES), 0, uiDestPitchBYTES);
		}


		StripRegions[ 0 ].left =	(INT16)(gsVIEWPORT_END_X-sScrollXIncrement);
		StripRegions[ 1 ].bottom = (INT16)(gsVIEWPORT_WINDOW_START_Y+sScrollYIncrement);
		StripRegions[ 1 ].right	= (INT16)(gsVIEWPORT_END_X-sScrollXIncrement);
		usNumStrips = 2;

		usMouseYPos += sScrollYIncrement;
		usMouseXPos -= sScrollXIncrement;

		break;

	case SCROLL_DOWNLEFT:

		Region.left = 0;
		Region.top = gsVIEWPORT_WINDOW_START_Y + sScrollYIncrement;
		Region.right = usWidth-(sScrollXIncrement);
		Region.bottom = gsVIEWPORT_WINDOW_START_Y + usHeight;

		VideoSurface_BlitFast( pDest, sScrollXIncrement, gsVIEWPORT_WINDOW_START_Y, pSource, (const RECT*)&Region, VS_BLT_FAST );

		// memset z-buffer
		for(uiCountY=gsVIEWPORT_WINDOW_START_Y; uiCountY < gsVIEWPORT_WINDOW_END_Y; uiCountY++)
		{
			memset((UINT8 *)gpZBuffer+(uiCountY*uiDestPitchBYTES), 0, sScrollXIncrement*2);
		}
		for(uiCountY=(gsVIEWPORT_WINDOW_END_Y - sScrollYIncrement); uiCountY < gsVIEWPORT_WINDOW_END_Y; uiCountY++)
		{
			memset((UINT8 *)gpZBuffer+(uiCountY*uiDestPitchBYTES), 0, uiDestPitchBYTES);
		}


		StripRegions[ 0 ].right =(INT16)(gsVIEWPORT_START_X+sScrollXIncrement);


		StripRegions[ 1 ].top		= (INT16)(gsVIEWPORT_WINDOW_END_Y-sScrollYIncrement);
		StripRegions[ 1 ].left	= (INT16)(gsVIEWPORT_START_X+sScrollXIncrement);
		usNumStrips = 2;

		usMouseYPos -= sScrollYIncrement;
		usMouseXPos += sScrollXIncrement;

		break;

	case SCROLL_DOWNRIGHT:

		Region.left = sScrollXIncrement;
		Region.top = gsVIEWPORT_WINDOW_START_Y + sScrollYIncrement;
		Region.right = usWidth;
		Region.bottom = gsVIEWPORT_WINDOW_START_Y + usHeight;

		VideoSurface_BlitFast( pDest, 0, gsVIEWPORT_WINDOW_START_Y, pSource, (const RECT*)&Region, VS_BLT_FAST );

		// memset z-buffer
		for(uiCountY=gsVIEWPORT_WINDOW_START_Y; uiCountY < gsVIEWPORT_WINDOW_END_Y; uiCountY++)
		{
			memset((UINT8 *)gpZBuffer+(uiCountY*uiDestPitchBYTES) + ( ( gsVIEWPORT_END_X - sScrollXIncrement ) * 2 ), 0,
				sScrollXIncrement*2);
		}
		for(uiCountY=(gsVIEWPORT_WINDOW_END_Y - sScrollYIncrement); uiCountY < gsVIEWPORT_WINDOW_END_Y; uiCountY++)
		{
			memset((UINT8 *)gpZBuffer+(uiCountY*uiDestPitchBYTES), 0, uiDestPitchBYTES);
		}


		StripRegions[ 0 ].left =(INT16)(gsVIEWPORT_END_X-sScrollXIncrement);
		StripRegions[ 1 ].top = (INT16)(gsVIEWPORT_WINDOW_END_Y-sScrollYIncrement);
		StripRegions[ 1 ].right = (INT16)(gsVIEWPORT_END_X-sScrollXIncrement);
		usNumStrips = 2;

		usMouseYPos -= sScrollYIncrement;
		usMouseXPos -= sScrollXIncrement;

		break;

	}

	if ( fRenderStrip )
	{

		// Memset to 0
#ifdef SCROLL_TEST
		{
			VideoSurface_FillColor( pDest, NULL, 0 );
		}
#endif



		for ( cnt = 0; cnt < usNumStrips; cnt++ )
		{
			//RenderStaticWorld();
			//RenderDynamicWorld();
			RenderStaticWorldRect( (INT16)StripRegions[ cnt ].left , (INT16)StripRegions[ cnt ].top , (INT16)StripRegions[ cnt ].right, (INT16)StripRegions[ cnt ].bottom , TRUE );
			// Optimize Redundent tiles too!
			//ExamineZBufferRect( (INT16)StripRegions[ cnt ].left, (INT16)StripRegions[ cnt ].top, (INT16)StripRegions[ cnt ].right, (INT16)StripRegions[ cnt ].bottom );

		VideoSurface_BlitFast( pDest, 0, gsVIEWPORT_WINDOW_START_Y + sScrollYIncrement, pSource, (const RECT*)&Region, VS_BLT_FAST );
		}

		sShiftX = 0;
		sShiftY = 0;

		switch (uiDirection)
		{
		case SCROLL_LEFT:

			sShiftX = sScrollXIncrement;
			sShiftY = 0;
			break;

		case SCROLL_RIGHT:

			sShiftX = -sScrollXIncrement;
			sShiftY = 0;
			break;

		case SCROLL_UP:

			sShiftX = 0;
			sShiftY = sScrollYIncrement;
			break;

		case SCROLL_DOWN:

			sShiftX = 0;
			sShiftY = -sScrollYIncrement;
			break;

		case SCROLL_UPLEFT:

			sShiftX = sScrollXIncrement;
			sShiftY = sScrollYIncrement;
			break;

		case SCROLL_UPRIGHT:

			sShiftX = -sScrollXIncrement;
			sShiftY = sScrollYIncrement;
			break;

		case SCROLL_DOWNLEFT:

			sShiftX = sScrollXIncrement;
			sShiftY = -sScrollYIncrement;
			break;

		case SCROLL_DOWNRIGHT:

			sShiftX = -sScrollXIncrement;
			sShiftY = -sScrollYIncrement;
			break;


		}

		// RESTORE SHIFTED
		RestoreShiftedVideoOverlays( sShiftX, sShiftY );

		// SAVE NEW
		SaveVideoOverlaysArea( BACKBUFFER );

		// BLIT NEW
		ExecuteVideoOverlaysToAlternateBuffer( BACKBUFFER );



	}


	//InvalidateRegion( sLeftDraw, sTopDraw, sRightDraw, sBottomDraw );

	//UpdateSaveBuffer();
	//SaveBackgroundRects();
}


//rain
//extern BOOLEAN gfVSync;

BOOLEAN IsItAllowedToRenderRain();
extern UINT32 guiRainRenderSurface;

BOOLEAN gfNextRefreshFullScreen = FALSE;
//end rain

void RefreshScreen(void *DummyVariable)
{
	static UINT32	uiRefreshThreadState, uiIndex;
	UINT16	usScreenWidth, usScreenHeight;
	static BOOLEAN fShowMouse;
	static RECT	Region;
	static INT16	sx, sy;
	static POINT	MousePos;
	static BOOLEAN fFirstTime = TRUE;
	UINT32						uiTime;

	// SDL3-migration diagnostics: count presents. The FIRST present is the moment
	// we know the whole pipeline (init->render->flip) reached the screen at least once.
	static UINT32 uiPresentFrame = 0;
	uiPresentFrame++;

	usScreenWidth = usScreenHeight = 0;

	if ( fFirstTime )
	{
		fShowMouse = FALSE;
	}

	if( gfNextRefreshFullScreen )
	{
		if( guiCurrentScreen == GAME_SCREEN )
		{
			InvalidateScreen();
			gfRenderScroll = FALSE;
			//			gfForceFullScreenRefresh = TRUE;
			//			guiFrameBufferState == BUFFER_DIRTY;
		}
		gfNextRefreshFullScreen = FALSE;
	}

	//DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, "Looping in refresh");

	///////////////////////////////////////////////////////////////////////////////////////////////
	//
	// REFRESH_THREAD_MUTEX
	//
	///////////////////////////////////////////////////////////////////////////////////////////////

	switch (guiVideoManagerState)
	{
		case VIDEO_ON
			: //
				// Excellent, everything is cosher, we continue on
				//
				uiRefreshThreadState = guiRefreshThreadState = THREAD_ON;
				usScreenWidth = gusScreenWidth;
				usScreenHeight = gusScreenHeight;
				break;
				case VIDEO_OFF
					: //
						// Hot damn, the video manager is suddenly off. We have to bugger out of here. Don't forget to
						// leave the critical section
						//
						guiRefreshThreadState = THREAD_OFF;
						return;
						case VIDEO_SUSPENDED
							: //
								// This are suspended. Make sure the refresh function does try to access any of the direct
								// draw surfaces
								//
								uiRefreshThreadState = guiRefreshThreadState = THREAD_SUSPENDED;
								break;
								case VIDEO_SHUTTING_DOWN
									: //
										// Well things are shutting down. So we need to bugger out of there. Don't forget to leave the
										// critical section before returning
										//
										guiRefreshThreadState = THREAD_OFF;
										return;
	}


	//
	// Get the current mouse position
	//

	GetCursorPos(&MousePos);
	ScreenToClient(ghWindow, &MousePos); // In window coords!
	SDL3BridgeClientToGame(&MousePos);   // native-res window -> game coords

	/////////////////////////////////////////////////////////////////////////////////////////////
	//
	// FRAME_BUFFER_MUTEX
	//
	/////////////////////////////////////////////////////////////////////////////////////////////


	// Surface the software cursor lives on. It must be the one that actually reaches the
	// screen, and BOTH the cursor blit and the erase below have to agree on it - they touch
	// different halves of the save/restore pair, and pointing them at different surfaces
	// leaves an un-erased smear wherever the mouse used to be.
	//
	// Pre-SDL3 the DD page-flip presented BACK_BUFFER, so that is where the cursor went. With
	// the SDL3 bridge up, SDL3BridgePresent() uploads FRAME_BUFFER (its pixels come from
	// LockFrameBuffer) and the DD Blt/Flip plus its post-flip resync are bypassed entirely,
	// so BACK_BUFFER is never displayed and anything blitted there is thrown away. That
	// mismatch is why this whole block used to be gated off behind '!gfSDL3BridgeActive': the
	// migration disabled the software cursor instead of retargeting it, leaving the Windows
	// arrow as the only pointer on screen.
	//
	// Ordering holds in bridge mode: the world refresh override has already run, the cursor is
	// composited further down, and SDL3BridgePresent() uploads the result last.
	VideoSurface *pCursorSurface = gfSDL3BridgeActive ? gpFrameBuffer : gpBackBuffer;

	// RESTORE OLD POSITION OF MOUSE
	if (gMouseCursorBackground[CURRENT_MOUSE_DATA].fRestore == TRUE )
	{
		Region.left = gMouseCursorBackground[CURRENT_MOUSE_DATA].usLeft;
		Region.top = gMouseCursorBackground[CURRENT_MOUSE_DATA].usTop;
		Region.right = gMouseCursorBackground[CURRENT_MOUSE_DATA].usRight;
		Region.bottom = gMouseCursorBackground[CURRENT_MOUSE_DATA].usBottom;

		VideoSurface_BlitFast( pCursorSurface, gMouseCursorBackground[CURRENT_MOUSE_DATA].usMouseXPos, gMouseCursorBackground[CURRENT_MOUSE_DATA].usMouseYPos, gMouseCursorBackground[CURRENT_MOUSE_DATA].pSurface, (const RECT*)&Region, VS_BLT_FAST );

		// Save position into other background region
		memcpy( &(gMouseCursorBackground[PREVIOUS_MOUSE_DATA] ), &(gMouseCursorBackground[CURRENT_MOUSE_DATA] ), sizeof( MouseCursorBackground ) );

	}


	//
	// Ok we were able to get a hold of the frame buffer stuff. Check to see if it needs updating
	// if not, release the frame buffer stuff right away
	//
	if (guiFrameBufferState == BUFFER_DIRTY)
	{

		// Well the frame buffer is dirty.
		//

		if (gpFrameBufferRefreshOverride != NULL)
		{
			//
			// Method (3) - We are using a function override to refresh the frame buffer. First we
			// call the override function then we must set the override pointer to NULL
			//

			(*gpFrameBufferRefreshOverride)();
			gpFrameBufferRefreshOverride = NULL;

		}


		if ( gfFadeInitialized && gfFadeInVideo )
		{
			gFadeFunction( );
		}
		else
			//
			// Either Method (1) or (2)
			//
		{
			if (gfForceFullScreenRefresh == TRUE)
			{
				//
				// Method (1) - We will be refreshing the entire screen
				//

				Region.left = 0;
				Region.top = 0;
				Region.right = usScreenWidth;
				Region.bottom = usScreenHeight;

				VideoSurface_BlitFast( gpBackBuffer, 0, 0, gpFrameBuffer, (const RECT*)&Region, VS_BLT_FAST );

			}
			else
			{
				for (uiIndex = 0; uiIndex < guiDirtyRegionCount; uiIndex++)
				{
					Region.left	= gListOfDirtyRegions[uiIndex].iLeft;
					Region.top	= gListOfDirtyRegions[uiIndex].iTop;
					Region.right	= gListOfDirtyRegions[uiIndex].iRight;
					Region.bottom = gListOfDirtyRegions[uiIndex].iBottom;

					VideoSurface_BlitFast( gpBackBuffer, Region.left, Region.top, gpFrameBuffer, (const RECT*)&Region, VS_BLT_FAST );

				}

				// Now do new, extended dirty regions
				for (uiIndex = 0; uiIndex < guiDirtyRegionExCount; uiIndex++)
				{
					Region.left	= gDirtyRegionsEx[uiIndex].iLeft;
					Region.top	= gDirtyRegionsEx[uiIndex].iTop;
					Region.right	= gDirtyRegionsEx[uiIndex].iRight;
					Region.bottom = gDirtyRegionsEx[uiIndex].iBottom;

					// Do some checks if we are in the process of scrolling!
					if ( gfRenderScroll )
					{

						// Check if we are completely out of bounds
						if ( Region.top <= gsVIEWPORT_WINDOW_END_Y	&& Region.bottom <= gsVIEWPORT_WINDOW_END_Y )
						{
							continue;
						}

					}

					VideoSurface_BlitFast( gpBackBuffer, Region.left, Region.top, gpFrameBuffer, (const RECT*)&Region, VS_BLT_FAST );
				}
			}

		}
		if ( gfRenderScroll )
		{
			//			ScrollJA2Background( guiScrollDirection, gsScrollXIncrement, gsScrollYIncrement, gpPrimarySurface, gpBackBuffer, TRUE, PREVIOUS_MOUSE_DATA );
			ScrollJA2Background( guiScrollDirection, gsScrollXIncrement, gsScrollYIncrement, gpBackBuffer, gpBackBuffer, TRUE, PREVIOUS_MOUSE_DATA );
		}

		gfIgnoreScrollDueToCenterAdjust = FALSE;




		//
		// Update the guiFrameBufferState variable to reflect that the frame buffer can now be handled
		//

		guiFrameBufferState = BUFFER_READY;
	}

	//
	// Do we want to print the frame stuff ??
	//

	if( gfVideoCapture )
	{
		uiTime=GetTickCount();
		if((uiTime < guiLastFrame) || (uiTime > (guiLastFrame+guiFramePeriod)))
		{
			SnapshotSmall( );
			guiLastFrame=uiTime;
		}
	}


	if (gfPrintFrameBuffer == TRUE)
	{
		VideoSurface *pTmpBuffer;
		CHAR8					FileName[64];
		INT32					iIndex;
		UINT16				 *p16BPPData;

		//
		// Create temporary system memory surface. This is used to correct problems with the backbuffer
		// surface which can be interlaced or have a funky pitch
		//

		pTmpBuffer = VideoSurface_Create(SCREEN_WIDTH, SCREEN_HEIGHT, PIXEL_DEPTH);

		//
		// Copy the primary surface to the temporary surface
		//

		Region.left = 0;
		Region.top = 0;
		Region.right = SCREEN_WIDTH;
		Region.bottom = SCREEN_HEIGHT;

		VideoSurface_BlitFast( pTmpBuffer, 0, 0, gpPrimarySurface, &rcWindow, VS_BLT_FAST );

		//
		// Ok now that temp surface has contents of backbuffer, copy temp surface to disk
		//

		do
		{
			sprintf( FileName, "SCREEN%03d.TGA", guiPrintFrameBufferIndex++);
		}
		while(FileExists(FileName));

		try
		{
			vfs::COpenWriteFile wfile(FileName,true,true);
			char head[] = {0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, static_cast<char>(LOBYTE(SCREEN_WIDTH)), static_cast<char>(HIBYTE(SCREEN_WIDTH)), static_cast<char>(LOBYTE(SCREEN_HEIGHT)), static_cast<char>(HIBYTE(SCREEN_HEIGHT)), 0x10, 0};
			SGP_TRYCATCH_RETHROW(wfile->write(head,18), L"");

			//
			// Lock temp surface
			//

			VideoSurface *pTmpVS = pTmpBuffer;

			//
			// Copy 16 bit buffer to file
			//

			// 5/6/5.. create buffer...
			if (gusRedMask == 0xF800 && gusGreenMask == 0x07E0 && gusBlueMask == 0x001F)
			{
				p16BPPData = (UINT16 *)MemAlloc( SCREEN_WIDTH * 2 );
			}

			for (iIndex = SCREEN_HEIGHT - 1; iIndex >= 0; iIndex--)
			{
				// ATE: OK, fix this such that it converts pixel format to 5/5/5
				// if current settings are 5/6/5....
				if (gusRedMask == 0xF800 && gusGreenMask == 0x07E0 && gusBlueMask == 0x001F)
				{
					// Read into a buffer...
					memcpy( p16BPPData, ( ((UINT8 *)pTmpVS->pbPixels) + (iIndex * SCREEN_WIDTH * 2) ), SCREEN_WIDTH * 2 );

					// Convert....
					ConvertRGBDistribution565To555( p16BPPData, SCREEN_WIDTH );

					// Write
					SGP_TRYCATCH_RETHROW(wfile->write((vfs::Byte*)p16BPPData, SCREEN_WIDTH * 2), L"");
				}
				else
				{
					SGP_TRYCATCH_RETHROW(wfile->write((vfs::Byte*)(((UINT8 *)pTmpVS->pbPixels) + (iIndex * SCREEN_WIDTH * 2)), SCREEN_WIDTH * 2), L"");
				}
			}

			// 5/6/5.. Delete buffer...
			if (gusRedMask == 0xF800 && gusGreenMask == 0x07E0 && gusBlueMask == 0x001F)
			{
				MemFree( p16BPPData );
			}
		}

		catch(std::exception& ex)
		{
			SGP_RETHROW(L"", ex);
		}

		//
		// Release temp surface
		//

		gfPrintFrameBuffer = FALSE;
		VideoSurface_Destroy( pTmpBuffer );
	}

	//
	// Ok we were able to get a hold of the frame buffer stuff. Check to see if it needs updating
	// if not, release the frame buffer stuff right away
	//

	if (guiMouseBufferState == BUFFER_DIRTY)
	{
		//
		// Well the mouse buffer is dirty. Upload the whole thing
		//

		Region.left = 0;
		Region.top = 0;
		Region.right = gusMouseCursorWidth;
		Region.bottom = gusMouseCursorHeight;

		VideoSurface_BlitFast( gpMouseCursor, 0, 0, gpMouseCursorOriginal, (const RECT*)&Region, VS_BLT_FAST );

		guiMouseBufferState = BUFFER_READY;
	}

	//
	// Check current state of the mouse cursor
	//

	if (fShowMouse == FALSE)
	{
		if (guiMouseBufferState == BUFFER_READY)
		{
			fShowMouse = TRUE;
		}
		else
		{
			fShowMouse = FALSE;
		}
	}
	else
	{
		if (guiMouseBufferState == BUFFER_DISABLED)
		{
			fShowMouse = FALSE;
		}
	}

	///////////////////////////////////////////////////////////////////////////////////////////////
	//
	// End of MOUSE_BUFFER_MUTEX
	//
	///////////////////////////////////////////////////////////////////////////////////////////////


	///////////////////////////////////////////////////////////////////////////////////////////////
	//
	// If fMouseState == TRUE
	//
	// (1) Save mouse background from the cursor surface to gpMouseCursorBackground
	// (2) If step (1) is successfull blit mouse cursor onto the same cursor surface
	//
	///////////////////////////////////////////////////////////////////////////////////////////////

	if ( fShowMouse == TRUE && (!gfSDL3BridgeActive || g_pSDL3CurrentHardwareCursor == NULL) )
	{
		// Composites the cursor onto pCursorSurface, which is selected above: FRAME_BUFFER
		// under the SDL3 bridge, BACK_BUFFER on the legacy DD path. The background save above
		// and this blit must target the same surface or the old cursor position never gets
		// erased.
		//
		// Step (1) - Save mouse background
		//

		Region.left	= MousePos.x - gsMouseCursorXOffset;
		Region.top	= MousePos.y - gsMouseCursorYOffset;
		Region.right	= Region.left + gusMouseCursorWidth;
		Region.bottom = Region.top + gusMouseCursorHeight;

		if (Region.right > usScreenWidth)
		{
			Region.right = usScreenWidth;
		}

		if (Region.bottom > usScreenHeight)
		{
			Region.bottom = usScreenHeight;
		}

		if ((Region.right > Region.left)&&(Region.bottom > Region.top))
		{
			//
			// Make sure the mouse background is marked for restore and coordinates are saved for the
			// future restore
			//

			gMouseCursorBackground[CURRENT_MOUSE_DATA].fRestore	= TRUE;
			gMouseCursorBackground[CURRENT_MOUSE_DATA].usRight	 = (INT16)Region.right - (INT16) Region.left;
			gMouseCursorBackground[CURRENT_MOUSE_DATA].usBottom	= (INT16)Region.bottom - (INT16) Region.top;
			if (Region.left < 0)
			{
				gMouseCursorBackground[CURRENT_MOUSE_DATA].usLeft = (INT16) (0 - Region.left);
				gMouseCursorBackground[CURRENT_MOUSE_DATA].usMouseXPos = 0;
				Region.left = 0;
			}
			else
			{
				gMouseCursorBackground[CURRENT_MOUSE_DATA].usMouseXPos = (UINT16) MousePos.x - gsMouseCursorXOffset;
				gMouseCursorBackground[CURRENT_MOUSE_DATA].usLeft = 0;
			}
			if (Region.top < 0)
			{
				gMouseCursorBackground[CURRENT_MOUSE_DATA].usMouseYPos = 0;
				gMouseCursorBackground[CURRENT_MOUSE_DATA].usTop = (UINT16) (0 - Region.top);
				Region.top = 0;
			}
			else
			{
				gMouseCursorBackground[CURRENT_MOUSE_DATA].usMouseYPos = (UINT16) MousePos.y - gsMouseCursorYOffset;
				gMouseCursorBackground[CURRENT_MOUSE_DATA].usTop = 0;
			}

			if ((Region.right > Region.left)&&(Region.bottom > Region.top))
			{
				// Save clipped region
				gMouseCursorBackground[CURRENT_MOUSE_DATA].Region = Region;

				//
				// Ok, do the actual data save to the mouse background
				//

				VideoSurface_BlitFast( gMouseCursorBackground[CURRENT_MOUSE_DATA].pSurface, gMouseCursorBackground[CURRENT_MOUSE_DATA].usLeft, gMouseCursorBackground[CURRENT_MOUSE_DATA].usTop, pCursorSurface, &Region, VS_BLT_FAST );

				//
				// Step (2) - Blit mouse cursor to back buffer
				//

				Region.left = gMouseCursorBackground[CURRENT_MOUSE_DATA].usLeft;
				Region.top = gMouseCursorBackground[CURRENT_MOUSE_DATA].usTop;
				Region.right = gMouseCursorBackground[CURRENT_MOUSE_DATA].usRight;
				Region.bottom = gMouseCursorBackground[CURRENT_MOUSE_DATA].usBottom;

				VideoSurface_BlitFast( pCursorSurface, gMouseCursorBackground[CURRENT_MOUSE_DATA].usMouseXPos, gMouseCursorBackground[CURRENT_MOUSE_DATA].usMouseYPos, gpMouseCursor, &Region, VS_BLT_FAST | VS_BLT_USECOLORKEY );
			}
			else
			{
				//
				// Hum, the mouse was not blitted this round. Henceforth we will flag fRestore as FALSE
				//

				gMouseCursorBackground[CURRENT_MOUSE_DATA].fRestore = FALSE;
			}

		}
		else
		{
			//
			// Hum, the mouse was not blitted this round. Henceforth we will flag fRestore as FALSE
			//

			gMouseCursorBackground[CURRENT_MOUSE_DATA].fRestore = FALSE;

		}
	}
	else
	{
		//
		// Well since there was no mouse handling this round, we disable the mouse restore
		//

		gMouseCursorBackground[CURRENT_MOUSE_DATA].fRestore = FALSE;

	}



	///////////////////////////////////////////////////////////////////////////////////////////////
	// Rain																						//
	///////////////////////////////////////////////////////////////////////////////////////////////

	if( IsItAllowedToRenderRain() && gfProgramIsRunning )
	{
		BltVideoSurface( BACKBUFFER, guiRainRenderSurface, 0, 0, 0, VS_BLT_FAST | VS_BLT_USECOLORKEY, NULL );
		gfNextRefreshFullScreen = TRUE;
	}



	///////////////////////////////////////////////////////////////////////////////////////////////
	//
	// (1) Flip Pages
	// (2) If the page flipping worked, then we copy the contents of the primary surface back
	//	 to the backbuffer
	// (3) If step (2) was successfull we then restore the mouse background onto the backbuffer
	//	 if fShowMouse is TRUE
	//
	///////////////////////////////////////////////////////////////////////////////////////////////

	//
	// Step (1) - Flip pages
	//
	Region.top = 0;
	Region.left = 0;
	Region.right = rcWindow.right - rcWindow.left;
	Region.bottom = rcWindow.bottom - rcWindow.top;

	// SDL3-migration bridge: mirror the current frame buffer into SDL3.
	SDL3BridgePresent();

	/* SDL3-migration (step B): when the SDL bridge is up it is the ONLY present path;
	   the DD Blt/Flip and its post-flip primary->back resync are bypassed entirely. */
	if ( gfSDL3BridgeActive )
	{
		if (uiPresentFrame == 1)
			DBGC(0, "[VID] FIRST PRESENT (SDL3 only) frame=1");
		else if ((uiPresentFrame & 0x3F) == 0)
			DBGC(2, "[VID] present frame=%u (SDL3 only)", uiPresentFrame);

		gfRenderScroll = FALSE;
		gfScrollStart	= FALSE;
		guiDirtyRegionCount = 0;
		guiDirtyRegionExCount = 0;
		gfForceFullScreenRefresh = TRUE;
	}
	else
	if( 1==iScreenMode ) /* Windowed mode */
	{
		VideoSurface_Blit( gpPrimarySurface, &rcWindow, gpBackBuffer, NULL, VS_BLT_FAST, 0 );

		// SDL3-migration: first present == windowed path Blt(primary, backbuffer) succeeded.
		if (uiPresentFrame == 1)
			DBGC(0, "[VID] FIRST PRESENT (windowed blt) frame=1");
		else if ((uiPresentFrame & 0x3F) == 0)
			DBGC(2, "[VID] present frame=%u (windowed blt)", uiPresentFrame);

		gfRenderScroll = FALSE;
		gfScrollStart	= FALSE;
		guiDirtyRegionCount = 0;
		guiDirtyRegionExCount = 0;
		gfForceFullScreenRefresh = FALSE;
	}
	else
	{
		// SDL3-migration: page flip is a no-op with CPU surfaces; the SDL3 bridge presents.

		// SDL3-migration: first present == fullscreen Flip succeeded.
		if (uiPresentFrame == 1)
			DBGC(0, "[VID] FIRST PRESENT (fullscreen flip) frame=1");
		else if ((uiPresentFrame & 0x3F) == 0)
			DBGC(2, "[VID] present frame=%u (fullscreen flip)", uiPresentFrame);

		//
		// Step (2) - Copy Primary Surface to the Back Buffer
		//

		if ( gfRenderScroll )
		{
			Region.left = 0;
			Region.top = 0;
			Region.right = gsVIEWPORT_END_X; //ods1 640;
			Region.bottom = gsVIEWPORT_END_Y;

			VideoSurface_BlitFast( gpBackBuffer, 0, 0, gpPrimarySurface, &Region, VS_BLT_FAST );

			//Get new background for mouse
			//
			// Ok, do the actual data save to the mouse background

			//


			gfRenderScroll = FALSE;
			gfScrollStart	= FALSE;

		}


		// COPY MOUSE AREAS FROM PRIMARY BACK!

		// FIRST OLD ERASED POSITION
		if (gMouseCursorBackground[PREVIOUS_MOUSE_DATA].fRestore == TRUE )
		{
			Region = 	gMouseCursorBackground[PREVIOUS_MOUSE_DATA].Region;

			VideoSurface_BlitFast( gpBackBuffer, gMouseCursorBackground[PREVIOUS_MOUSE_DATA].usMouseXPos, gMouseCursorBackground[PREVIOUS_MOUSE_DATA].usMouseYPos, gpPrimarySurface, (const RECT*)&Region, VS_BLT_FAST );
		}

		// NOW NEW MOUSE AREA
		if (gMouseCursorBackground[CURRENT_MOUSE_DATA].fRestore == TRUE )
		{
			Region = 	gMouseCursorBackground[CURRENT_MOUSE_DATA].Region;

VideoSurface_BlitFast( gpBackBuffer, gMouseCursorBackground[CURRENT_MOUSE_DATA].usMouseXPos, gMouseCursorBackground[CURRENT_MOUSE_DATA].usMouseYPos, gpPrimarySurface, (const RECT*)&Region, VS_BLT_FAST );
			}

		if (gfForceFullScreenRefresh == TRUE)
		{
			//
			// Method (1) - We will be refreshing the entire screen
			//
			Region.left = 0;
			Region.top = 0;
			Region.right = SCREEN_WIDTH;
			Region.bottom = SCREEN_HEIGHT;

			VideoSurface_BlitFast( gpBackBuffer, 0, 0, gpPrimarySurface, &Region, VS_BLT_FAST );

			guiDirtyRegionCount = 0;
			guiDirtyRegionExCount = 0;
			gfForceFullScreenRefresh = FALSE;
		}
		else
		{
			for (uiIndex = 0; uiIndex < guiDirtyRegionCount; uiIndex++)
			{
				Region.left	= gListOfDirtyRegions[uiIndex].iLeft;
				Region.top	= gListOfDirtyRegions[uiIndex].iTop;
				Region.right	= gListOfDirtyRegions[uiIndex].iRight;
				Region.bottom = gListOfDirtyRegions[uiIndex].iBottom;

				VideoSurface_BlitFast( gpBackBuffer, gListOfDirtyRegions[uiIndex].iLeft, gListOfDirtyRegions[uiIndex].iTop, gpPrimarySurface, (const RECT*)&Region, VS_BLT_FAST );
			}

			guiDirtyRegionCount = 0;
			gfForceFullScreenRefresh = FALSE;

		}

		// Do extended dirty regions!
		for (uiIndex = 0; uiIndex < guiDirtyRegionExCount; uiIndex++)
		{
			Region.left	= gDirtyRegionsEx[uiIndex].iLeft;
			Region.top	= gDirtyRegionsEx[uiIndex].iTop;
			Region.right	= gDirtyRegionsEx[uiIndex].iRight;
			Region.bottom = gDirtyRegionsEx[uiIndex].iBottom;

			if ( ( Region.top < gsVIEWPORT_WINDOW_END_Y ) && gfRenderScroll )
			{
				continue;
			}

			VideoSurface_BlitFast( gpBackBuffer, gDirtyRegionsEx[uiIndex].iLeft, gDirtyRegionsEx[uiIndex].iTop, gpPrimarySurface, (const RECT*)&Region, VS_BLT_FAST );
		}
	}
	guiDirtyRegionExCount = 0;


	fFirstTime = FALSE;

}

///////////////////////////////////////////////////////////////////////////////////////////////////
//
// Direct X object access functions
//
///////////////////////////////////////////////////////////////////////////////////////////////////

VideoSurface *GetPrimarySurfaceObject(void)
{
	Assert( gpPrimarySurface != NULL );

	return gpPrimarySurface;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

VideoSurface *GetBackBufferObject(void)
{
	Assert( gpPrimarySurface != NULL );

	return gpBackBuffer;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

VideoSurface *GetFrameBufferObject(void)
{
	Assert( gpPrimarySurface != NULL );

	return gpFrameBuffer;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

VideoSurface *GetMouseBufferObject(void)
{
	Assert( gpPrimarySurface != NULL );
    if ( iUseWinFonts ) {
	    //It's a damn bug.
	    return gpMouseCursorOriginal;
    } else {
        return gpMouseCursor;
    }
}


///////////////////////////////////////////////////////////////////////////////////////////////////
//
// Buffer access functions
//
///////////////////////////////////////////////////////////////////////////////////////////////////

PTR LockPrimarySurface(UINT32 *uiPitch)
{
	VideoSurface *vs = gpPrimarySurface;

	*uiPitch = (UINT32)vs->iPitch;
	return vs->pbPixels;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void UnlockPrimarySurface(void)
{
	// Direct CPU buffer: unlock is a no-op
}

///////////////////////////////////////////////////////////////////////////////////////////////////

PTR LockBackBuffer(UINT32 *uiPitch)
{
	VideoSurface *vs = gpBackBuffer;

	*uiPitch = (UINT32)vs->iPitch;
	return vs->pbPixels;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void UnlockBackBuffer(void)
{
	// Direct CPU buffer: unlock is a no-op
}

///////////////////////////////////////////////////////////////////////////////////////////////////

PTR LockFrameBuffer(UINT32 *uiPitch)
{
	VideoSurface *vs = gpFrameBuffer;

	*uiPitch = (UINT32)vs->iPitch;
	return vs->pbPixels;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void UnlockFrameBuffer(void)
{
	// Direct CPU buffer: unlock is a no-op
}

///////////////////////////////////////////////////////////////////////////////////////////////////

PTR LockMouseBuffer(UINT32 *uiPitch)
{
	VideoSurface *vs = gpMouseCursorOriginal;

	*uiPitch = (UINT32)vs->iPitch;
	return vs->pbPixels;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void UnlockMouseBuffer(void)
{
	// Direct CPU buffer: unlock is a no-op
}

///////////////////////////////////////////////////////////////////////////////////////////////////
//
// RGB color management functions
//
///////////////////////////////////////////////////////////////////////////////////////////////////

BOOLEAN GetRGBDistribution(void)
{
	UINT16		usBit;

	Assert ( gpPrimarySurface != NULL );

	//
	// VideoSurface is always 16bpp RGB 5-6-5 (BI_BITFIELDS), so the masks are fixed.
	//

	gusRedMask	= 0xF800;
	gusGreenMask = 0x07E0;
	gusBlueMask	= 0x001F;

	DBGC(0, "[VID] GetRGBDistribution: R=0x%04X G=0x%04X B=0x%04X", (UINT)gusRedMask, (UINT)gusGreenMask, (UINT)gusBlueMask);

	if (!gusRedMask)
	{
		MessageBoxW( NULL, Additional113Text[ADDTEXT_16BPP_REQUIRED], APPLICATION_NAMEW, MB_ICONEXCLAMATION);
		PostQuitMessage(1);
		return FALSE;
	}

	// RGB 5,5,5
	if((gusRedMask==0x7c00) && (gusGreenMask==0x03e0) && (gusBlueMask==0x1f))
		guiTranslucentMask=0x3def;
	// RGB 5,6,5
	else// if((gusRedMask==0xf800) && (gusGreenMask==0x03e0) && (gusBlueMask==0x1f))
		guiTranslucentMask=0x7bef;


	usBit = 0x8000;
	gusRedShift = 8;
	while(!(gusRedMask & usBit))
	{
		usBit >>= 1;
		gusRedShift--;
	}

	usBit = 0x8000;
	gusGreenShift = 8;
	while(!(gusGreenMask & usBit))
	{
		usBit >>= 1;
		gusGreenShift--;
	}

	usBit = 0x8000;
	gusBlueShift = 8;
	while(!(gusBlueMask & usBit))
	{
		usBit >>= 1;
		gusBlueShift--;
	}

	return TRUE;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

BOOLEAN GetPrimaryRGBDistributionMasks(UINT32 *RedBitMask, UINT32 *GreenBitMask, UINT32 *BlueBitMask)
{
	*RedBitMask	= gusRedMask;
	*GreenBitMask = gusGreenMask;
	*BlueBitMask	= gusBlueMask;

	return TRUE;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

BOOLEAN SetMouseCursorFromObject(UINT32 uiVideoObjectHandle, UINT16 usVideoObjectSubIndex, UINT16 usOffsetX, UINT16 usOffsetY )
{
	BOOLEAN		ReturnValue;
	PTR			pTmpPointer;
	UINT32		uiPitch;
	ETRLEObject	pETRLEPointer;

	//
	// Erase cursor background
	//

	pTmpPointer = LockMouseBuffer(&uiPitch);
	memset(pTmpPointer, 0, MAX_CURSOR_HEIGHT * uiPitch);
	UnlockMouseBuffer();

	//
	// Get new cursor data
	//

	ReturnValue = BltVideoObjectFromIndex(MOUSE_BUFFER, uiVideoObjectHandle, usVideoObjectSubIndex, 0, 0, VO_BLT_SRCTRANSPARENCY, NULL);
	guiMouseBufferState = BUFFER_DIRTY;

	if (GetVideoObjectETRLEPropertiesFromIndex(uiVideoObjectHandle, &pETRLEPointer, usVideoObjectSubIndex))
	{
		gsMouseCursorXOffset = usOffsetX;
		gsMouseCursorYOffset = usOffsetY;
		gusMouseCursorWidth = pETRLEPointer.usWidth + pETRLEPointer.sOffsetX;
		gusMouseCursorHeight = pETRLEPointer.usHeight + pETRLEPointer.sOffsetY;

		DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, "=================================================");
		DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, String("Mouse Create with [ %d. %d ] [ %d, %d]", pETRLEPointer.sOffsetX, pETRLEPointer.sOffsetY, pETRLEPointer.usWidth, pETRLEPointer.usHeight));
		DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, "=================================================");

	}
	else
	{
		DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, "Failed to get mouse info");
	}

	return ReturnValue;
}

BOOLEAN EraseMouseCursor( )
{
	PTR			pTmpPointer;
	UINT32		uiPitch;

	//
	// Erase cursor background
	//

	pTmpPointer = LockMouseBuffer(&uiPitch);
	// The mouse buffer does not exist until the first cursor draw, so the lock legitimately
	// returns NULL here; the memset must stay guarded or we scribble over address zero.
	if(pTmpPointer)
	{
		memset(pTmpPointer, 0, MAX_CURSOR_HEIGHT * uiPitch);
	}
	UnlockMouseBuffer();

	// Don't set dirty
	return( TRUE );
}

BOOLEAN SetMouseCursorProperties( INT16 sOffsetX, INT16 sOffsetY, UINT16 usCursorHeight, UINT16 usCursorWidth )
{
	// TODO(HW-cursor/SDL3): these offsets are the cursor hotspot. When this surface is exported to
	// SDL_CreateColorCursor, scale the exported bitmap AND these offsets by the letterbox viewport
	// scale (plus an optional user cursor-size multiplier) before using them as the hotspot.
	gsMouseCursorXOffset = sOffsetX;
	gsMouseCursorYOffset = sOffsetY;
	gusMouseCursorWidth	= usCursorWidth;
	gusMouseCursorHeight = usCursorHeight;
	return( TRUE );
}

BOOLEAN BltToMouseCursor(UINT32 uiVideoObjectHandle, UINT16 usVideoObjectSubIndex, UINT16 usXPos, UINT16 usYPos )
{
	BOOLEAN		ReturnValue;

	ReturnValue = BltVideoObjectFromIndex(MOUSE_BUFFER, uiVideoObjectHandle, usVideoObjectSubIndex, usXPos, usYPos, VO_BLT_SRCTRANSPARENCY, NULL);

	return ReturnValue;
}

void DirtyCursor( )
{
	guiMouseBufferState = BUFFER_DIRTY;
	if (gfSDL3BridgeActive)
	{
		SDL3BridgeUpdateHardwareCursor();
	}
}

void EnableCursor( BOOLEAN fEnable )
{
	if ( fEnable )
	{
		guiMouseBufferState = BUFFER_DISABLED;
		if (gfSDL3BridgeActive)
		{
			SDL_HideCursor();
		}
	}
	else
	{
		guiMouseBufferState = BUFFER_READY;
		if (gfSDL3BridgeActive)
		{
			SDL3BridgeUpdateHardwareCursor();
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////

BOOLEAN HideMouseCursor(void)
{
	guiMouseBufferState = BUFFER_DISABLED;
	if (gfSDL3BridgeActive)
	{
		SDL_HideCursor();
	}

	return TRUE;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

BOOLEAN LoadCursorFile(STR8 pFilename)
{
	VOBJECT_DESC VideoObjectDescription;

	//
	// Make sure the old cursor store is destroyed
	//

	if (gpCursorStore != NULL)
	{
		DeleteVideoObject(gpCursorStore);
		gpCursorStore = NULL;
	}

	//
	// Get the source file with all the cursors inside
	//

	VideoObjectDescription.fCreateFlags = VOBJECT_CREATE_FROMFILE;
	strcpy(VideoObjectDescription.ImageFile, pFilename);
	gpCursorStore = CreateVideoObject(&VideoObjectDescription);

	//
	// Were we successful in creating the cursor store ?
	//

	if (gpCursorStore == NULL)
	{
		return FALSE;
	}

	return TRUE;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

BOOLEAN SetCurrentCursor(UINT16 usVideoObjectSubIndex,	UINT16 usOffsetX, UINT16 usOffsetY )
{
	BOOLEAN		ReturnValue;
	PTR			pTmpPointer;
	UINT32		uiPitch;
	ETRLEObject	pETRLEPointer;

	//
	// Make sure we have a cursor store
	//

	if (gpCursorStore == NULL)
	{
		DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, "ERROR : Cursor store is not loaded");
		return FALSE;
	}

	//
	// Ok, then blit the mouse cursor to the MOUSE_BUFFER (which is really gpMouseBufferOriginal)
	//
	//
	// Erase cursor background
	//

	pTmpPointer = LockMouseBuffer(&uiPitch);
	memset(pTmpPointer, 0, MAX_CURSOR_HEIGHT * uiPitch);
	UnlockMouseBuffer();

	//
	// Get new cursor data
	//

	ReturnValue = BltVideoObject(MOUSE_BUFFER, gpCursorStore, usVideoObjectSubIndex, 0, 0, VO_BLT_SRCTRANSPARENCY, NULL);
	guiMouseBufferState = BUFFER_DIRTY;

	if (GetVideoObjectETRLEProperties(gpCursorStore, &pETRLEPointer, usVideoObjectSubIndex))
	{
		gsMouseCursorXOffset = usOffsetX;
		gsMouseCursorYOffset = usOffsetY;
		gusMouseCursorWidth = pETRLEPointer.usWidth + pETRLEPointer.sOffsetX;
		gusMouseCursorHeight = pETRLEPointer.usHeight + pETRLEPointer.sOffsetY;

		DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, "=================================================");
		DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, String("Mouse Create with [ %d. %d ] [ %d, %d]", pETRLEPointer.sOffsetX, pETRLEPointer.sOffsetY, pETRLEPointer.usWidth, pETRLEPointer.usHeight));
		DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, "=================================================");
	}
	else
	{
		DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, "Failed to get mouse info");
	}

	return ReturnValue;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void StartFrameBufferRender(void)
{
	return;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void EndFrameBufferRender(void)
{

	guiFrameBufferState = BUFFER_DIRTY;

	return;

}

///////////////////////////////////////////////////////////////////////////////////////////////////

void PrintScreen(void)
{
	gfPrintFrameBuffer = TRUE;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
BOOLEAN Set8BPPPalette(SGPPaletteEntry *pPalette)
{
	// If we are in 256 colors, then we have to initialize the palette system to 0 (faded out)
	memcpy(gSgpPalette, pPalette, sizeof(SGPPaletteEntry)*256);

	// VideoSurface is 16bpp RGB565: no hardware palette to create or attach.

	return(TRUE);
}


void FatalError( const STR8 pError, ...)
{
	va_list argptr;

	va_start(argptr, pError);			// Set up variable argument pointer
	vsprintf(gFatalErrorString, pError, argptr);
	va_end(argptr);


	gfFatalError = TRUE;

	ShowWindow( ghWindow, SW_HIDE );

	// destroy the window
	// DestroyWindow( ghWindow );

	gfProgramIsRunning = FALSE;

	//MessageBox( ghWindow, gFatalErrorString, "JA2 Fatal Error", MB_OK | MB_TASKMODAL );
	MessageBoxW( ghWindow, vfs::String::as_utf16(gFatalErrorString).c_str(), L"JA2 Fatal Error", MB_OK | MB_TASKMODAL );
}


/*********************************************************************************
* SnapshotSmall
*
*		Grabs a screen from the [rimary surface, and stuffs it into a 16-bit (RGB 5,5,5),
* uncompressed Targa file. Each time the routine is called, it increments the
* file number by one. The files are create in the current directory, usually the
* EXE directory. This routine produces 1/4 sized images.
*
*********************************************************************************/

#pragma pack (push, 1)

typedef struct {

	UINT8		ubIDLength;
	UINT8		ubColorMapType;
	UINT8		ubTargaType;
	UINT16	usColorMapOrigin;
	UINT16	usColorMapLength;
	UINT8		ubColorMapEntrySize;
	UINT16	usOriginX;
	UINT16	usOriginY;
	UINT16	usImageWidth;
	UINT16	usImageHeight;
	UINT8		ubBitsPerPixel;
	UINT8		ubImageDescriptor;

} TARGA_HEADER;

#pragma pack (pop)


void SnapshotSmall(void)
{
	INT32 iCountX, iCountY;
	VideoSurface *pPrimaryVS;
	UINT16 *pVideo, *pDest;

	pPrimaryVS = gpPrimarySurface;

	//	sprintf( cFilename, "JA%5.5d.TGA", uiPicNum++ );

	//	if( ( disk = fopen(cFilename, "wb"))==NULL )
	//		return;

	//	memset(&Header, 0, sizeof(TARGA_HEADER));

	//	Header.ubTargaType=2;			// Uncompressed 16/24/32 bit
	//	Header.usImageWidth=320;
	//	Header.usImageHeight=240;
	//	Header.ubBitsPerPixel=16;

	//	fwrite(&Header, sizeof(TARGA_HEADER), 1, disk);

	// Get the write pointer
	pVideo = (UINT16*)pPrimaryVS->pbPixels;

	pDest = gpFrameData[ giNumFrames ];

	for(iCountY=SCREEN_HEIGHT-1; iCountY >=0 ; iCountY-=1)
	{
		for(iCountX=0; iCountX < SCREEN_WIDTH; iCountX+= 1)
		{
			//		uiData=(UINT16)*(pVideo+(iCountY*SCREEN_WIDTH*2)+ ( iCountX * 2 ) );

			//				1111 1111 1100 0000
			//				f		f		c
			//		usPixel555=	(UINT16)(uiData&0xffff);
			//			usPixel555= ((usPixel555 & 0xffc0) >> 1) | (usPixel555 & 0x1f);

			//		usPixel555=	(UINT16)(uiData);

			//	fwrite( &usPixel555, sizeof(UINT16), 1, disk);
			//		fwrite(	(void *)(((UINT8 *)SurfaceDescription.lpSurface) + ( iCountY * SCREEN_WIDTH * 2) + ( iCountX * 2 ) ), 2 * sizeof( BYTE ), 1, disk );

			*( pDest + ( iCountY * SCREEN_WIDTH ) + ( iCountX ) ) = *( pVideo + ( iCountY * SCREEN_WIDTH ) + ( iCountX ) );
		}

	}

	giNumFrames++;

	if ( giNumFrames == MAX_NUM_FRAMES )
	{
		RefreshMovieCache( );
	}


	//	fclose(disk);

}


void VideoCaptureToggle(void)
{
#ifdef JA2TESTVERSION
	VideoMovieCapture( (BOOLEAN)!gfVideoCapture);
#endif
}

void VideoMovieCapture( BOOLEAN fEnable )
{
	INT32 cnt;

	gfVideoCapture=fEnable;
	if(fEnable)
	{
		for ( cnt = 0; cnt < MAX_NUM_FRAMES; cnt++ )
		{
			gpFrameData[ cnt ] = (UINT16 *)MemAlloc( SCREEN_WIDTH * SCREEN_HEIGHT * 2 );
		}

		giNumFrames = 0;

		guiLastFrame=GetTickCount();
	}
	else
	{
		RefreshMovieCache( );

		for ( cnt = 0; cnt < MAX_NUM_FRAMES; cnt++ )
		{
			if ( gpFrameData[ cnt ] != NULL )
			{
				MemFree( gpFrameData[ cnt ] );
			}
		}
		giNumFrames = 0;
	}
}

void RefreshMovieCache( )
{
	TARGA_HEADER Header;
	INT32 iCountY;
	CHAR8 cFilename[_MAX_PATH];
	static UINT32 uiPicNum=0;
	UINT16 *pDest;
	INT32	cnt;
	PauseTime( TRUE );
	try
	{
	for ( cnt = 0; cnt < giNumFrames; cnt++ )
	{
		sprintf( cFilename, "JA%5.5d.TGA", uiPicNum++ );
		vfs::COpenWriteFile wfile(cFilename, true, true);
		memset(&Header, 0, sizeof(TARGA_HEADER));

		Header.ubTargaType=2;			// Uncompressed 16/24/32 bit
		Header.usImageWidth=SCREEN_WIDTH;
		Header.usImageHeight=SCREEN_HEIGHT;
		Header.ubBitsPerPixel=16;
		SGP_TRYCATCH_RETHROW(wfile->write((vfs::Byte*)&Header, sizeof(TARGA_HEADER)), L"");
		pDest = gpFrameData[ cnt ];

		for(iCountY=SCREEN_HEIGHT-1; iCountY >=0 ; iCountY-=1)
		{
			SGP_TRYCATCH_RETHROW(wfile->write( (vfs::Byte*)( pDest + ( iCountY * SCREEN_WIDTH ) ), (vfs::size_t)SCREEN_WIDTH * sizeof(UINT16)), L"");
		}
	}

	PauseTime( FALSE );

	giNumFrames = 0;
	}
	catch(std::exception& ex)
	{
		PauseTime( FALSE );
		SGP_ERROR(ex.what());
	}
}
