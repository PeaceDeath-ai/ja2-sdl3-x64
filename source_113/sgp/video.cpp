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

#include "resource.h"
#include <vfs/Core/vfs.h>
#include <vfs/Core/vfs_file_raii.h>

#include "local.h"
#include "Text.h"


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
	LPDIRECTDRAWSURFACE	 _pSurface;
	LPDIRECTDRAWSURFACE2	pSurface;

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
// Direct Draw objects for both the Primary and Backbuffer surfaces
//

static LPDIRECTDRAW			_gpDirectDrawObject = NULL;
static LPDIRECTDRAW2			gpDirectDrawObject = NULL;

static LPDIRECTDRAWSURFACE	_gpPrimarySurface = NULL;
static LPDIRECTDRAWSURFACE2	gpPrimarySurface = NULL;
static LPDIRECTDRAWSURFACE2	gpBackBuffer = NULL;

//
// Direct Draw Objects for the frame buffer
//

static LPDIRECTDRAWSURFACE	_gpFrameBuffer = NULL;
static LPDIRECTDRAWSURFACE2	gpFrameBuffer = NULL;
static LPDIRECTDRAWSURFACE	_gpBackBuffer = NULL;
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

static LPDIRECTDRAWSURFACE	_gpMouseCursor = NULL;
static LPDIRECTDRAWSURFACE2	gpMouseCursor = NULL;

static LPDIRECTDRAWSURFACE	_gpMouseCursorOriginal = NULL;
static LPDIRECTDRAWSURFACE2	gpMouseCursorOriginal = NULL;

static MouseCursorBackground	gMouseCursorBackground[2];

static HVOBJECT				gpCursorStore;

BOOLEAN			gfFatalError = FALSE;
char				gFatalErrorString[ 512 ];

// 8-bit palette stuff

SGPPaletteEntry								gSgpPalette[256];
LPDIRECTDRAWPALETTE						gpDirectDrawPalette;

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

// SDL3-migration bridge (step 3): DirectDraw is still the pixel source, but every presented
// frame is ALSO pushed into an SDL3 streaming texture and presented through SDL3. This proves
// the SDL3 path works end-to-end while DD remains intact, and keeps the picture alive even
// if the DD present path is broken.
static SDL_Window     *g_pSDL3BridgeWindow   = NULL;
static SDL_Renderer   *g_pSDL3BridgeRenderer = NULL;
static SDL_Texture    *g_pSDL3BridgeTexture  = NULL;
static SDL_Texture    *g_pSDL3BridgeBackdrop = NULL;
static SDL_Texture    *g_pSDL3BridgeCursorTex = NULL;
BOOLEAN                gfSDL3BridgeActive    = FALSE;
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

	// Aspect-fit: scale by the smaller ratio; the leftover width/height becomes
	// the centered letterbox bar, exactly what SDL3BridgePresent draws.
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

// Drop-in replacement for the old "GetCursorPos + ScreenToClient(ghWindow)" idiom that
// every in-game hover/click check uses. Returns GAME coords already.
void SDL3BridgeGetCursorPos(POINT *pt)
{
	GetCursorPos(pt);
	if (ghWindow != NULL)
		ScreenToClient(ghWindow, pt);
	SDL3BridgeClientToGame(pt);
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
	// Handle WM_SETCURSOR: in windowed mode show a crisp standard arrow cursor,
	// in fullscreen keep the transparent cursor so the game decoration overlay takes over.
	if (Message == WM_SETCURSOR)
	{
		if (iScreenMode == 1)
		{
			SetCursor(LoadCursor(NULL, IDC_ARROW));
		}
		else if (g_hSDL3BridgeInvisibleCursor != NULL)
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
	case WM_SETCURSOR:
		if (iScreenMode == 1)
			SetCursor(LoadCursor(NULL, IDC_ARROW));
		else if (g_hSDL3BridgeInvisibleCursor != NULL)
			SetCursor(g_hSDL3BridgeInvisibleCursor);
		return TRUE;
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
	case WM_KEYDOWN:
	case WM_KEYUP:
	case WM_SYSKEYDOWN:
	case WM_SYSKEYUP:
	case WM_CHAR:
	case WM_TIMER:
	case WM_ACTIVATEAPP:
	case WM_SETFOCUS:
	case WM_KILLFOCUS:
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
			if (Message == WM_KEYDOWN)
				DBGC(2, "[SDL] bridge key 0x%X via subclass", (UINT)wParam);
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
	if (g_iSDL3BridgeMonitorW <= 0 || g_iSDL3BridgeMonitorH <= 0)
		return;

	SDL_Surface *pSurface = SDL_LoadBMP("BACKDROP.bmp");
	if (pSurface == NULL)
	{
		pSurface = SDL_CreateSurface(g_iSDL3BridgeMonitorW, g_iSDL3BridgeMonitorH, SDL_PIXELFORMAT_ARGB8888);
		if (pSurface == NULL)
		{
			DBGC(0, "[SDL] bridge backdrop fallback surface failed: %s", SDL_GetError());
			return;
		}
		// Dark vertical gradient (top slightly bluish -> bottom near-black), subtle and
		// calm behind menus. Replace by dropping a BACKDROP.bmp next to the exe.
		UINT32 *pPix = (UINT32 *)pSurface->pixels;
		for (INT32 y = 0; y < pSurface->h; ++y)
		{
			const FLOAT fT = (FLOAT)y / (FLOAT)(pSurface->h - 1);
			const UINT32 ubR = (UINT32)(24.0f + (0.0f - 24.0f) * fT);
			const UINT32 ubG = (UINT32)(26.0f + (2.0f - 26.0f) * fT);
			const UINT32 ubB = (UINT32)(34.0f + (6.0f - 34.0f) * fT);
			const UINT32 ubVal = (ubR << 16) | (ubG << 8) | (ubB << 0);
			for (INT32 x = 0; x < pSurface->w; ++x)
				pPix[x] = ubVal;
			pPix += pSurface->pitch / sizeof(UINT32);
		}
		DBGC(0, "[SDL] bridge backdrop: generated gradient %dx%d (no BACKDROP.bmp found)",
			pSurface->w, pSurface->h);
	}
	else
	{
		DBGC(0, "[SDL] bridge backdrop: loaded BACKDROP.bmp %dx%d", pSurface->w, pSurface->h);
	}

	g_pSDL3BridgeBackdrop = SDL_CreateTextureFromSurface(g_pSDL3BridgeRenderer, pSurface);
	// Keep the raw ARGB surface around: SDL3BridgeBackdropToFrameBuffer() blits it into the
	// game frame buffer to cover screens that would otherwise paint a flat black background.
	g_pSDL3BridgeBackdropSrf = pSurface;
	if (g_pSDL3BridgeBackdrop != NULL)
	{
		DBGC(0, "[SDL] bridge backdrop texture ready (%s)", SDL_GetError());
	}
}

static BOOLEAN SDL3BridgeInit(void)
{
	SDL_PixelFormat fmt;

	if (SDL_Init(SDL_INIT_VIDEO) == FALSE)
	{
		DBGC(0, "[SDL] bridge SDL_Init failed: %s", SDL_GetError());
		return FALSE;
	}

	SDL_WindowFlags winFlags = SDL_WINDOW_RESIZABLE;
	if (iScreenMode != 1)
	{
		winFlags |= SDL_WINDOW_BORDERLESS | SDL_WINDOW_ALWAYS_ON_TOP;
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
		// Windowed mode: comfortable testing size centered on desktop (e.g. 1920x1080)
		g_iSDL3BridgeMonitorW = SCREEN_WIDTH;
		g_iSDL3BridgeMonitorH = SCREEN_HEIGHT;
		SDL_SetWindowSize(g_pSDL3BridgeWindow, SCREEN_WIDTH, SCREEN_HEIGHT);
		SDL_SetWindowPosition(g_pSDL3BridgeWindow, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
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
	// ghWindow is still the DD window here, so warp to the center of the monitor-sized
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
		DBGC(0, "[SDL] bridge own ghWindow FAILED (no native HWND), keeping DD window as ghWindow");
	}

	g_pSDL3BridgeRenderer = SDL_CreateRenderer(g_pSDL3BridgeWindow, NULL);
	if (g_pSDL3BridgeRenderer == NULL)
	{
		DBGC(0, "[SDL] bridge SDL_CreateRenderer failed: %s", SDL_GetError());
		SDL_DestroyWindow(g_pSDL3BridgeWindow);
		g_pSDL3BridgeWindow = NULL;
		SDL_Quit();
		return FALSE;
	}
	// No vsync: the game loop paces itself (DD never vsynced either) and vsync on the
	// wide monitor caps presentation around 57fps which reads as "low fps flicker".
	SDL_SetRenderVSync(g_pSDL3BridgeRenderer, 0);
	DBGC(0, "[SDL] bridge renderer vsync=off (%s)", SDL_GetRendererName(g_pSDL3BridgeRenderer));

	// Load the fullscreen backdrop ("BACKDROP.bmp" next to the game exe, or a generated
	// dark gradient as fallback). It fill the monitor behind the centered 16:9 square.
	SDL3BridgeLoadBackdrop();

	// Game buffers are 16bpp; choose exact SDL pixel format from the DD masks that
	// GetRGBDistribution() already filled in (RGB565=0xf800/0x07e0/0x001f).
	fmt = SDL_GetPixelFormatForMasks(PIXEL_DEPTH, gusRedMask, gusGreenMask, gusBlueMask, 0);
	if (fmt == SDL_PIXELFORMAT_UNKNOWN)
	{
		DBGC(0, "[SDL] bridge pixel format fallback to RGB565 (masks %04x/%04x/%04x)", gusRedMask, gusGreenMask, gusBlueMask);
		fmt = SDL_PIXELFORMAT_RGB565;
	}
	g_SDL3BridgeFrameFmt = fmt;

	g_pSDL3BridgeTexture = SDL_CreateTexture(g_pSDL3BridgeRenderer, fmt, SDL_TEXTUREACCESS_STREAMING, SCREEN_WIDTH, SCREEN_HEIGHT);
	if (g_pSDL3BridgeTexture == NULL)
	{
		DBGC(0, "[SDL] bridge SDL_CreateTexture failed: %s", SDL_GetError());
		SDL_DestroyRenderer(g_pSDL3BridgeRenderer);
		SDL_DestroyWindow(g_pSDL3BridgeWindow);
		g_pSDL3BridgeRenderer = NULL;
		g_pSDL3BridgeWindow = NULL;
		SDL_Quit();
		return FALSE;
	}

	gfSDL3BridgeActive = TRUE;
	DBGC(0, "[SDL] bridge init ok: window=%p renderer=%s(%s) texture=%p fmt=0x%x (%dx%d)",
		(void*)g_pSDL3BridgeWindow, SDL_GetRendererName(g_pSDL3BridgeRenderer),
		g_pSDL3BridgeTexture == NULL ? "?" : "ok",
		(void*)g_pSDL3BridgeTexture, (UINT32)fmt, SCREEN_WIDTH, SCREEN_HEIGHT);
	return TRUE;
}

static void SDL3BridgePresent(void)
{
	UINT32 uiPitch = 0;
	BYTE  *pSurface;

	if (!gfSDL3BridgeActive)
		return;

	// In bridge mode, FrameBuffer contains the fully composed game frame (menus, buttons,
	// tactical map, tactical UI, overlays). Upload directly from FrameBuffer.
	pSurface = (BYTE *)LockFrameBuffer(&uiPitch);
	if (pSurface == NULL)
		pSurface = (BYTE *)LockBackBuffer(&uiPitch);
	if (pSurface == NULL)
		return;

	SDL_UpdateTexture(g_pSDL3BridgeTexture, NULL, pSurface, (INT32)uiPitch);
	UnlockFrameBuffer();

	SDL_SetRenderDrawColor(g_pSDL3BridgeRenderer, 0, 0, 0, 255);
	SDL_RenderClear(g_pSDL3BridgeRenderer);

	if (!gfSDL3BridgeContentFullscreen)
	{
		// "Pie" layer model: fullscreen backdrop on the bottom, the actual 1.13 content
		// square on top (xResSize x yResSize, the real logical canvas of UI screens, centered
		// by xResOffset/yResOffset - e.g. 1024x768 at 1208,336 on a 3440x1440 canvas), never
		// any letterbox bars. The square scales by vertical height only, so proportions are
		// kept while the surrounding monitor area shows the backdrop.
		//
		// These are the same values every non-tactical screen renders into (menus, difficulty
		// setup, laptop - which paints over them -, options); the tactical sector switches to
		// gfSDL3BridgeContentFullscreen and presents the full canvas instead.
		INT32 iSquareX = (INT32)xResOffset;
		INT32 iSquareY = (INT32)yResOffset;
		INT32 iSquareW = (INT32)xResSize;
		INT32 iSquareH = (INT32)yResSize;
		SDL_FRect SrcRect, DstRect;

		if (g_pSDL3BridgeBackdrop != NULL)
		{
			DstRect.x = 0; DstRect.y = 0;
			DstRect.w = (FLOAT)g_iSDL3BridgeMonitorW;
			DstRect.h = (FLOAT)g_iSDL3BridgeMonitorH;
			SDL_RenderTexture(g_pSDL3BridgeRenderer, g_pSDL3BridgeBackdrop, NULL, &DstRect);
		}

		if (iSquareW >= SCREEN_WIDTH - 1 && iSquareH >= SCREEN_HEIGHT - 1)
		{
			// 16:9 (or ~square) canvas already covers the full window; the backdrop is
			// hidden behind it and the texture is presented as-is.
			SDL_RenderTexture(g_pSDL3BridgeRenderer, g_pSDL3BridgeTexture, NULL, NULL);
		}
		else
		{
			const FLOAT fScale = (FLOAT)g_iSDL3BridgeMonitorH / (FLOAT)SCREEN_HEIGHT;
			SrcRect.x = (FLOAT)iSquareX; SrcRect.y = (FLOAT)iSquareY;
			SrcRect.w = (FLOAT)iSquareW; SrcRect.h = (FLOAT)iSquareH;
			DstRect.w = (FLOAT)iSquareW * fScale;
			DstRect.h = (FLOAT)iSquareH * fScale;
			DstRect.x = ((FLOAT)g_iSDL3BridgeMonitorW - DstRect.w) / 2.0f;
			DstRect.y = ((FLOAT)g_iSDL3BridgeMonitorH - DstRect.h) / 2.0f;
			SDL_RenderTexture(g_pSDL3BridgeRenderer, g_pSDL3BridgeTexture, &SrcRect, &DstRect);
		}
	}
	else
	{
		// Full-frame pass: tile map or full-resolution canvas edge-to-edge.
		INT32 iOffX = 0, iOffY = 0, iViewW = 0, iViewH = 0;
		SDL_FRect DstRect;

		SDL3BridgeGetViewport(&iOffX, &iOffY, &iViewW, &iViewH);
		DstRect.x = (FLOAT)iOffX; DstRect.y = (FLOAT)iOffY;
		DstRect.w = (FLOAT)iViewW; DstRect.h = (FLOAT)iViewH;
		SDL_RenderTexture(g_pSDL3BridgeRenderer, g_pSDL3BridgeTexture, NULL, &DstRect);
	}

	SDL_RenderPresent(g_pSDL3BridgeRenderer);

	guiSDL3BridgePresent++;
	if (guiSDL3BridgePresent == 1)
		DBGC(0, "[SDL] FIRST PRESENT (bridge backbuffer->texture) frame=1");
	else if ((guiSDL3BridgePresent & 0x3F) == 0)
	{
		POINT CurPos;
		RECT  CurClip;
		CurPos.x = CurPos.y = 0;
		CurClip.left = CurClip.top = CurClip.right = CurClip.bottom = 0;
		GetCursorPos(&CurPos);
		GetClipCursor(&CurClip);
		DBGC(2, "[SDL] present frame=%u cursorScreen=(%d,%d) game=(%d,%d) clip=(%ld,%ld)-(%ld,%ld)",
			guiSDL3BridgePresent, (int)CurPos.x, (int)CurPos.y, (int)gusMouseXPos, (int)gusMouseYPos,
			CurClip.left, CurClip.top, CurClip.right, CurClip.bottom);
	}
}

static void SDL3BridgeShutdown(void)
{
	if (!gfSDL3BridgeActive)
		return;
	if (g_pSDL3BridgeTexture != NULL)  { SDL_DestroyTexture(g_pSDL3BridgeTexture);  g_pSDL3BridgeTexture  = NULL; }
	if (g_pSDL3BridgeBackdrop != NULL) { SDL_DestroyTexture(g_pSDL3BridgeBackdrop); g_pSDL3BridgeBackdrop = NULL; }
	if (g_pSDL3BridgeBackdropBlt != NULL) { SDL_DestroySurface(g_pSDL3BridgeBackdropBlt); g_pSDL3BridgeBackdropBlt = NULL; }
	if (g_pSDL3BridgeBackdropSrf != NULL) { SDL_DestroySurface(g_pSDL3BridgeBackdropSrf); g_pSDL3BridgeBackdropSrf = NULL; }
	if (g_pSDL3BridgeRenderer != NULL) { SDL_DestroyRenderer(g_pSDL3BridgeRenderer); g_pSDL3BridgeRenderer = NULL; }
	if (g_pSDL3BridgeWindow  != NULL)  { SDL_DestroyWindow(g_pSDL3BridgeWindow);   g_pSDL3BridgeWindow   = NULL; }
	// Drop the transparent class cursor before destroying the cursor handle it references.
	if (g_hSDL3BridgeNative != NULL) { SetClassLongPtrW(g_hSDL3BridgeNative, GCLP_HCURSOR, 0L); g_hSDL3BridgeNative = NULL; }
	if (g_hSDL3BridgeInvisibleCursor != NULL) { DestroyCursor(g_hSDL3BridgeInvisibleCursor); g_hSDL3BridgeInvisibleCursor = NULL; }
	SDL_Quit();
	gfSDL3BridgeActive = FALSE;
	DBGC(0, "[SDL] bridge shutdown");
}



///////////////////////////////////////////////////////////////////////////////////////////////////

BOOLEAN InitializeVideoManager(HINSTANCE hInstance, UINT16 usCommandShow, void *WindowProc)
{
	UINT32		uiIndex, uiPitch;
	HRESULT		ReturnCode;
	HWND			hWindow;
	WNDCLASS		WindowClass;
	UINT8		 ClassName[] = APPLICATION_NAME;
	DDSURFACEDESC SurfaceDescription;
	DDCOLORKEY	ColorKey;
	PTR			pTmpPointer;
	DDSCAPS		SurfaceCaps;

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
	// real window (owner of ghWindow). DirectDraw gets NO window of its own anymore - it is
	// bound to this HWND below and used purely as a headless pixel backend. This removes the
	// DD window from the desktop, which is what made the OS cursor and the mouse coordinates
	// fight with the game window.
	//
	hWindow = NULL;
	if (SDL3BridgeInit() && gfSDL3BridgeOwnsGhWindow)
	{
		hWindow = g_hSDL3BridgeNative;
		DBGC(0, "[VID] SDL3 window is the sole window (no DD window): hwnd=%p", (void*)hWindow);
	}
	else
	{
		DBGC(0, "[VID] SDL3 window unavailable: falling back to a legacy DirectDraw window");
	}

	/////////////////////////////////////////////////////////////////////////////////////////////////
	//
	// Legacy fallback: only reached if the SDL3 window could not be created. The DirectX surface
	// would overlay on top of this window. Otherwise it is not created at all.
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
	} // if (hWindow == NULL) legacy DirectDraw window
	if (hWindow == NULL)
	{
		DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, "Failed to create window frame for Direct Draw");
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

	//
	// Display our full screen window
	//

	//	ShowCursor(FALSE);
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
	// Start up Direct Draw
	//
	/////////////////////////////////////////////////////////////////////////////////////////////////

	//
	// Create the Direct Draw Object
	//

	ReturnCode = DirectDrawCreate(NULL, &_gpDirectDrawObject, NULL);
	if (ReturnCode != DD_OK)
	{
		DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
		return FALSE;
	}

	ReturnCode = IDirectDraw_QueryInterface( _gpDirectDrawObject, /*&*/IID_IDirectDraw2, (LPVOID *) &gpDirectDrawObject ); // (jonathanl)
	if (ReturnCode != DD_OK)
	{
		DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
		return FALSE;
	}

	//
	// Set the exclusive mode
	//
	if( 1==iScreenMode || gfSDL3BridgeActive ) /* Windowed mode (SDL3 always drives the window) */
		ReturnCode = IDirectDraw2_SetCooperativeLevel(gpDirectDrawObject, ghWindow, DDSCL_NORMAL );
	else
		ReturnCode = IDirectDraw2_SetCooperativeLevel(gpDirectDrawObject, ghWindow, DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN );

	if (ReturnCode != DD_OK)
	{
		DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
		return FALSE;
	}

	//
	// Set the display mode
	//
	if( 0==iScreenMode && !gfSDL3BridgeActive ) /* Real DD exclusive fullscreen only */
	{
		ReturnCode = IDirectDraw2_SetDisplayMode( gpDirectDrawObject, SCREEN_WIDTH, SCREEN_HEIGHT, PIXEL_DEPTH, 0, 0 );
		if (ReturnCode != DD_OK)
		{
			IDirectDraw2_SetCooperativeLevel(gpDirectDrawObject, ghWindow, DDSCL_NORMAL);

			CHAR16 sString[256];
			swprintf(sString, Additional113Text[ADDTEXT_DIFFRES_REQUIRED], SCREEN_WIDTH, SCREEN_HEIGHT);
			MessageBoxW(NULL, sString, APPLICATION_NAMEW, MB_ICONEXCLAMATION);
			PostQuitMessage(1);
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		}
	}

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

	ZEROMEM(SurfaceDescription);
	if (gfSDL3BridgeActive)
	{
		// SDL3 bridge: the DD primary is a placeholder (kept so SetPrimaryVideoSurfaces() /
		// GetPrimarySurfaceObject() keep resolving); the clipper and its HWND hookup are
		// pointless here because the legacy windowed Blt never runs - SDL3BridgePresent()
		// is the only present path and it uploads straight from the backbuffer.
		SurfaceDescription.dwSize = sizeof(DDSURFACEDESC);
		SurfaceDescription.dwFlags = DDSD_CAPS;
		SurfaceDescription.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE;

		ReturnCode = IDirectDraw2_CreateSurface ( gpDirectDrawObject, &SurfaceDescription, &_gpPrimarySurface, NULL );
		if (ReturnCode != DD_OK)
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		}

		ReturnCode = IDirectDrawSurface_QueryInterface(_gpPrimarySurface, /*&*/IID_IDirectDrawSurface2, (LPVOID *)&gpPrimarySurface); // (jonathanl)
		if (ReturnCode != DD_OK)
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		}
	}
	else
	if( 1==iScreenMode ) /* Legacy windowed-mode surfaces (pre-bridge) */
	{
		LPDIRECTDRAWCLIPPER clip;

		// Create a primary surface and a backbuffer in system memory
		SurfaceDescription.dwSize = sizeof(DDSURFACEDESC);
		SurfaceDescription.dwFlags = DDSD_CAPS;
		SurfaceDescription.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE;

		ReturnCode = IDirectDraw2_CreateSurface ( gpDirectDrawObject, &SurfaceDescription, &_gpPrimarySurface, NULL );
		if (ReturnCode != DD_OK)
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		}

		ReturnCode = DirectDrawCreateClipper ( 0, &clip, NULL );
		if (ReturnCode != DD_OK)
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		}

		ReturnCode = IDirectDrawClipper_SetHWnd( clip, 0, ghWindow);
		if (ReturnCode != DD_OK)
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		}

		ReturnCode = IDirectDrawSurface_SetClipper( _gpPrimarySurface, clip);
		if (ReturnCode != DD_OK)
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		}

		ReturnCode = IDirectDrawSurface_QueryInterface(_gpPrimarySurface, /*&*/IID_IDirectDrawSurface2, (LPVOID *)&gpPrimarySurface); // (jonathanl)
		if (ReturnCode != DD_OK)
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		}
	}
	else /* iScreenMode = FULLSCREEN */
	{
		SurfaceDescription.dwSize = sizeof(DDSURFACEDESC);
		SurfaceDescription.dwFlags = DDSD_CAPS | DDSD_BACKBUFFERCOUNT;
		SurfaceDescription.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE | DDSCAPS_FLIP | DDSCAPS_COMPLEX;
		SurfaceDescription.dwBackBufferCount = 1;

		ReturnCode = IDirectDraw2_CreateSurface ( gpDirectDrawObject, &SurfaceDescription, &_gpPrimarySurface, NULL );
		if (ReturnCode != DD_OK)
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		}


		ReturnCode = IDirectDrawSurface_QueryInterface(_gpPrimarySurface, /*&*/IID_IDirectDrawSurface2, (LPVOID *) &gpPrimarySurface);
		if (ReturnCode != DD_OK)
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		}

		SurfaceCaps.dwCaps = DDSCAPS_BACKBUFFER;
		ReturnCode = IDirectDrawSurface2_GetAttachedSurface( gpPrimarySurface, &SurfaceCaps, &gpBackBuffer );
		if (ReturnCode != DD_OK)
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		}
	} /* endif iScreenMode */

	if (1 == iScreenMode || gfSDL3BridgeActive)
	{
		// Staging backbuffer: the SDL3 bridge and the legacy windowed path both present
		// from this surface. The fullscreen chain gets its own via GetAttachedSurface above.
		ZEROMEM(SurfaceDescription);
		SurfaceDescription.dwSize		= sizeof(DDSURFACEDESC);
		SurfaceDescription.dwFlags		= DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
		SurfaceDescription.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY;
		SurfaceDescription.dwWidth		= SCREEN_WIDTH;
		SurfaceDescription.dwHeight		= SCREEN_HEIGHT;
		ReturnCode = IDirectDraw2_CreateSurface ( gpDirectDrawObject, &SurfaceDescription, &_gpBackBuffer, NULL );
		if (ReturnCode != DD_OK)
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		}

		ReturnCode = IDirectDrawSurface_QueryInterface(_gpBackBuffer, /*&*/IID_IDirectDrawSurface2, (LPVOID *)&gpBackBuffer); // (jonathanl)
		if (ReturnCode != DD_OK)
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		}
	}

	//
	// Initialize the frame buffer
	//

	ZEROMEM(SurfaceDescription);
	SurfaceDescription.dwSize		 = sizeof(DDSURFACEDESC);
	SurfaceDescription.dwFlags		= DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
	SurfaceDescription.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY;
	SurfaceDescription.dwWidth		= SCREEN_WIDTH;
	SurfaceDescription.dwHeight		= SCREEN_HEIGHT;
	ReturnCode = IDirectDraw2_CreateSurface ( gpDirectDrawObject, &SurfaceDescription, &_gpFrameBuffer, NULL );
	if (ReturnCode != DD_OK)
	{
		DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
		return FALSE;
	}

	ReturnCode = IDirectDrawSurface_QueryInterface(_gpFrameBuffer, /*&*/IID_IDirectDrawSurface2, (LPVOID *)&gpFrameBuffer); // (jonathanl)
	if (ReturnCode != DD_OK)
	{
		DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
		return FALSE;
	}

	//
	// Blank out the frame buffer
	//

	pTmpPointer = LockFrameBuffer(&uiPitch);
	memset(pTmpPointer, 0, SCREEN_HEIGHT * uiPitch);
	UnlockFrameBuffer();

	//
	// Initialize the main mouse surfaces
	//

	ZEROMEM(SurfaceDescription);
	SurfaceDescription.dwSize		 = sizeof(DDSURFACEDESC);
	SurfaceDescription.dwFlags		= DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
	// SurfaceDescription.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN;
	SurfaceDescription.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY;
	SurfaceDescription.dwWidth		= MAX_CURSOR_WIDTH;
	SurfaceDescription.dwHeight		= MAX_CURSOR_HEIGHT;
	ReturnCode = IDirectDraw2_CreateSurface ( gpDirectDrawObject, &SurfaceDescription, &_gpMouseCursor, NULL );
	if (ReturnCode != DD_OK)
	{
		DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, String("Failed to create MouseCursor witd %ld", ReturnCode & 0x0f));
		DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
		return FALSE;
	}

	ReturnCode = IDirectDrawSurface_QueryInterface(_gpMouseCursor, /*&*/IID_IDirectDrawSurface2, (LPVOID *)&gpMouseCursor); // (jonathanl)
	if (ReturnCode != DD_OK)
	{
		DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
		return FALSE;
	}

	ColorKey.dwColorSpaceLowValue = 0;
	ColorKey.dwColorSpaceHighValue = 0;
	ReturnCode = IDirectDrawSurface2_SetColorKey(gpMouseCursor, DDCKEY_SRCBLT, &ColorKey);
	if (ReturnCode != DD_OK)
	{
		DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
		return FALSE;
	}

	//
	// Initialize the main mouse original surface
	//

	ZEROMEM(SurfaceDescription);
	SurfaceDescription.dwSize		 = sizeof(DDSURFACEDESC);
	SurfaceDescription.dwFlags		= DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
	SurfaceDescription.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY;
	SurfaceDescription.dwWidth		= MAX_CURSOR_WIDTH;
	SurfaceDescription.dwHeight		= MAX_CURSOR_HEIGHT;
	ReturnCode = IDirectDraw2_CreateSurface ( gpDirectDrawObject, &SurfaceDescription, &_gpMouseCursorOriginal, NULL );
	if (ReturnCode != DD_OK)
	{
		DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, "Failed to create MouseCursorOriginal");
		DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
		return FALSE;
	}

	ReturnCode = IDirectDrawSurface_QueryInterface(_gpMouseCursorOriginal, /*&*/IID_IDirectDrawSurface2, (LPVOID *)&gpMouseCursorOriginal); // (jonathanl)
	if (ReturnCode != DD_OK)
	{
		DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
		return FALSE;
	}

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
		// Initialize the direct draw surfaces for the mouse background
		//

		ZEROMEM(SurfaceDescription);
		SurfaceDescription.dwSize		 = sizeof(DDSURFACEDESC);
		SurfaceDescription.dwFlags		= DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
		//SurfaceDescription.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN;
		SurfaceDescription.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY;
		SurfaceDescription.dwWidth		= MAX_CURSOR_WIDTH;
		SurfaceDescription.dwHeight		= MAX_CURSOR_HEIGHT;
		ReturnCode = IDirectDraw2_CreateSurface ( gpDirectDrawObject, &SurfaceDescription, &(gMouseCursorBackground[uiIndex]._pSurface), NULL );
		if (ReturnCode != DD_OK)
		{
			DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, "Failed to create MouseCursorBackground");
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		}

		ReturnCode = IDirectDrawSurface_QueryInterface(gMouseCursorBackground[uiIndex]._pSurface, /*&*/IID_IDirectDrawSurface2, (LPVOID *)&(gMouseCursorBackground[uiIndex].pSurface)); // (jonathanl)
		if (ReturnCode != DD_OK)
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		}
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

	// SDL3 was started at the top of this function (it owns the only window); DirectDraw is
	// bound to that same HWND as a headless pixel backend.
	if (gfSDL3BridgeActive)
	{
		DBGC(0, "[VID] SDL3 bridge ACTIVE (sole present; DD Blt/Flip bypassed)");
	}
	return TRUE;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
void ShutdownVideoManager(void)
{
	//UINT32	uiRefreshThreadState;

	DBGC(0, "[VID] ShutdownVideoManager");
	DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, "Shutting down the video manager");

	//
	// Toggle the state of the video manager to indicate to the refresh thread that it needs to shut itself
	// down
	//

	if(gpMouseCursorOriginal)
	{
		IDirectDrawSurface2_Release(gpMouseCursorOriginal);
		gpMouseCursorOriginal = NULL;
	}
	if(gpMouseCursor)
	{
		IDirectDrawSurface2_Release(gpMouseCursor);
		gpMouseCursor = NULL;
	}
	if(gMouseCursorBackground[0].pSurface)
	{
		IDirectDrawSurface2_Release(gMouseCursorBackground[0].pSurface);
		gMouseCursorBackground[0].pSurface = NULL;
	}
	if(gpBackBuffer)
	{
		IDirectDrawSurface2_Release(gpBackBuffer);
		gpBackBuffer = NULL;
	}
	if(gpPrimarySurface)
	{
		IDirectDrawSurface2_Release(gpPrimarySurface);
		gpPrimarySurface = NULL;
	}

	if(gpDirectDrawObject)
	{
		IDirectDraw2_RestoreDisplayMode( gpDirectDrawObject );
		IDirectDraw2_SetCooperativeLevel(gpDirectDrawObject, ghWindow, DDSCL_NORMAL );
		IDirectDraw2_Release( gpDirectDrawObject );
		gpDirectDrawObject = NULL;
	}

	// destroy the window
	// DestroyWindow( ghWindow );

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
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void SuspendVideoManager(void)
{
	if (gfSDL3BridgeActive)
		return;

	guiVideoManagerState = VIDEO_SUSPENDED;

}

void DoTester( )
{
	IDirectDraw2_RestoreDisplayMode( gpDirectDrawObject );
	IDirectDraw2_SetCooperativeLevel(gpDirectDrawObject, ghWindow, DDSCL_NORMAL );
	//	ShowCursor(TRUE);
}

///////////////////////////////////////////////////////////////////////////////////////////////////

BOOLEAN RestoreVideoManager(void)
{
	if (gfSDL3BridgeActive)
		return TRUE;

	HRESULT ReturnCode;

	//
	// Make sure the video manager is indeed suspended before moving on
	//

	if (guiVideoManagerState == VIDEO_SUSPENDED)
	{
		//
		// Restore the Primary and Backbuffer
		//

		ReturnCode = IDirectDrawSurface2_Restore( gpPrimarySurface );
		if (ReturnCode != DD_OK)
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		}

		ReturnCode = IDirectDrawSurface2_Restore( gpBackBuffer );
		if (ReturnCode != DD_OK)
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		}

		//
		// Restore the mouse surfaces and make sure to initialize the gpMouseCursor surface
		//

		ReturnCode = IDirectDrawSurface2_Restore( gMouseCursorBackground[0].pSurface );
		if (ReturnCode != DD_OK)
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		}

		ReturnCode = IDirectDrawSurface2_Restore( gpMouseCursor );
		if (ReturnCode != DD_OK)
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return FALSE;
		} else
		{
			guiMouseBufferState = BUFFER_DIRTY;
		}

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
void ScrollJA2Background(UINT32 uiDirection, INT16 sScrollXIncrement, INT16 sScrollYIncrement, LPDIRECTDRAWSURFACE2 pSource, LPDIRECTDRAWSURFACE2 pDest, BOOLEAN fRenderStrip, UINT32 uiCurrentMouseBackbuffer )
{
	UINT16 usWidth, usHeight;
	UINT8	ubBitDepth;
	HRESULT ReturnCode;
	static RECT	Region;
	static UINT16	usMouseXPos, usMouseYPos;
	static RECT		StripRegions[ 2 ], MouseRegion;
	UINT16				usNumStrips = 0;
	INT32					cnt;
	INT16					sShiftX, sShiftY;
	INT32					uiCountY;
	UINT32					uiDestPitchBYTES;
	INT32 iDXLoopCount = 0; 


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

		do
		{
			ReturnCode = IDirectDrawSurface2_SGPBltFast(pDest, sScrollXIncrement, gsVIEWPORT_WINDOW_START_Y, pSource, (LPRECT)&Region, DDBLTFAST_NOCOLORKEY);
			if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
			{
				// Prevent the assertion failure lockup
				if (ReturnCode == DDERR_INVALIDRECT)
				{
					break;
				}

				DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );

				if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
				{
					break;
				}
			}
		} while (ReturnCode != DD_OK);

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

		do
		{
			ReturnCode = IDirectDrawSurface2_SGPBltFast(pDest, 0, gsVIEWPORT_WINDOW_START_Y, pSource, (LPRECT)&Region, DDBLTFAST_NOCOLORKEY);
			if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
			{
				// Prevent the assertion failure lockup
				if (ReturnCode == DDERR_INVALIDRECT)
				{
					break;
				}

				DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );

				if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
				{
					break;
				}
			}
		} while (ReturnCode != DD_OK);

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

		do
		{
			ReturnCode = IDirectDrawSurface2_SGPBltFast(pDest, 0, gsVIEWPORT_WINDOW_START_Y + sScrollYIncrement, pSource, (LPRECT)&Region, DDBLTFAST_NOCOLORKEY);
			if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
			{
				// Prevent the assertion failure lockup
				if (ReturnCode == DDERR_INVALIDRECT)
				{
					break;
				}

				DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );

				if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
				{
					break;
				}
			}
		} while (ReturnCode != DD_OK);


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

		do
		{
			ReturnCode = IDirectDrawSurface2_SGPBltFast(pDest, 0, gsVIEWPORT_WINDOW_START_Y, pSource, (LPRECT)&Region, DDBLTFAST_NOCOLORKEY);
			if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
			{
				// Prevent the assertion failure lockup
				if (ReturnCode == DDERR_INVALIDRECT)
				{
					break;
				}

				DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );

				if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
				{
					break;
				}
			}
		} while (ReturnCode != DD_OK);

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

		do
		{
			ReturnCode = IDirectDrawSurface2_SGPBltFast(pDest, sScrollXIncrement, gsVIEWPORT_WINDOW_START_Y + sScrollYIncrement, pSource, (LPRECT)&Region, DDBLTFAST_NOCOLORKEY);
			if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
			{
				// Prevent the assertion failure lockup
				if (ReturnCode == DDERR_INVALIDRECT)
				{
					break;
				}

				DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );

				if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
				{
					break;
				}
			}
		} while (ReturnCode != DD_OK);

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

		do
		{
			ReturnCode = IDirectDrawSurface2_SGPBltFast(pDest, 0, gsVIEWPORT_WINDOW_START_Y + sScrollYIncrement, pSource, (LPRECT)&Region, DDBLTFAST_NOCOLORKEY);
			if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
			{
				// Prevent the assertion failure lockup
				if (ReturnCode == DDERR_INVALIDRECT)
				{
					break;
				}

				DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );

				if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
				{
					break;
				}
			}
		} while (ReturnCode != DD_OK);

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

		do
		{
			ReturnCode = IDirectDrawSurface2_SGPBltFast(pDest, sScrollXIncrement, gsVIEWPORT_WINDOW_START_Y, pSource, (LPRECT)&Region, DDBLTFAST_NOCOLORKEY);
			if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
			{
				// Prevent the assertion failure lockup
				if (ReturnCode == DDERR_INVALIDRECT)
				{
					break;
				}

				DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );

				if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
				{
					break;
				}
			}
		} while (ReturnCode != DD_OK);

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

		do
		{
			ReturnCode = IDirectDrawSurface2_SGPBltFast(pDest, 0, gsVIEWPORT_WINDOW_START_Y, pSource, (LPRECT)&Region, DDBLTFAST_NOCOLORKEY);
			if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
			{
				// Prevent the assertion failure lockup
				if (ReturnCode == DDERR_INVALIDRECT)
				{
					break;
				}

				DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );

				if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
				{
					break;
				}
			}
		} while (ReturnCode != DD_OK);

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
			DDBLTFX				BlitterFX;

			BlitterFX.dwSize = sizeof( DDBLTFX );
			BlitterFX.dwFillColor = 0;

			DDBltSurface( (LPDIRECTDRAWSURFACE2)pDest, NULL, NULL, NULL, DDBLT_COLORFILL, &BlitterFX );
		}
#endif



		for ( cnt = 0; cnt < usNumStrips; cnt++ )
		{
			//RenderStaticWorld();
			//RenderDynamicWorld();
			RenderStaticWorldRect( (INT16)StripRegions[ cnt ].left , (INT16)StripRegions[ cnt ].top , (INT16)StripRegions[ cnt ].right, (INT16)StripRegions[ cnt ].bottom , TRUE );
			// Optimize Redundent tiles too!
			//ExamineZBufferRect( (INT16)StripRegions[ cnt ].left, (INT16)StripRegions[ cnt ].top, (INT16)StripRegions[ cnt ].right, (INT16)StripRegions[ cnt ].bottom );

			do
			{
				ReturnCode = IDirectDrawSurface2_SGPBltFast(pDest, StripRegions[ cnt ].left, StripRegions[ cnt ].top, gpFrameBuffer, (LPRECT)&( StripRegions[ cnt ] ), DDBLTFAST_NOCOLORKEY);
				if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
				{
					// Prevent the assertion failure lockup
					if (ReturnCode == DDERR_INVALIDRECT)
					{
						break;
					}

					DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
				}

				if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
				{
					break;
				}
			} while (ReturnCode != DD_OK);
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
	HRESULT ReturnCode;
	static RECT	Region;
	static INT16	sx, sy;
	static POINT	MousePos;
	static BOOLEAN fFirstTime = TRUE;
	UINT32						uiTime;
	INT32 iDXLoopCount = 0;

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


	// RESTORE OLD POSITION OF MOUSE
	if (gMouseCursorBackground[CURRENT_MOUSE_DATA].fRestore == TRUE )
	{
		Region.left = gMouseCursorBackground[CURRENT_MOUSE_DATA].usLeft;
		Region.top = gMouseCursorBackground[CURRENT_MOUSE_DATA].usTop;
		Region.right = gMouseCursorBackground[CURRENT_MOUSE_DATA].usRight;
		Region.bottom = gMouseCursorBackground[CURRENT_MOUSE_DATA].usBottom;

		do
		{
			ReturnCode = IDirectDrawSurface2_SGPBltFast(gpBackBuffer, gMouseCursorBackground[CURRENT_MOUSE_DATA].usMouseXPos, gMouseCursorBackground[CURRENT_MOUSE_DATA].usMouseYPos, gMouseCursorBackground[CURRENT_MOUSE_DATA].pSurface, (LPRECT)&Region, DDBLTFAST_NOCOLORKEY);
			if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
			{
				DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );

				if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount) )
				{
					goto ENDOFLOOP;
				}
			}
		} while (ReturnCode != DD_OK);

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

				do
				{
					ReturnCode = IDirectDrawSurface2_SGPBltFast(gpBackBuffer, 0, 0, gpFrameBuffer, (LPRECT)&Region, DDBLTFAST_NOCOLORKEY);
					if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
					{
						// Prevent the assertion error lockup
						if (ReturnCode == DDERR_INVALIDRECT)
						{
							break;
						}
						DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );

						if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
						{
							goto ENDOFLOOP;
						}
					}
				} while (ReturnCode != DD_OK);

			}
			else
			{
				for (uiIndex = 0; uiIndex < guiDirtyRegionCount; uiIndex++)
				{
					Region.left	= gListOfDirtyRegions[uiIndex].iLeft;
					Region.top	= gListOfDirtyRegions[uiIndex].iTop;
					Region.right	= gListOfDirtyRegions[uiIndex].iRight;
					Region.bottom = gListOfDirtyRegions[uiIndex].iBottom;

					do
					{
						ReturnCode = IDirectDrawSurface2_SGPBltFast(gpBackBuffer, Region.left, Region.top, gpFrameBuffer, (LPRECT)&Region, DDBLTFAST_NOCOLORKEY);
						if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
						{
							DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
						}

						if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
						{
							goto ENDOFLOOP;
						}
					} while (ReturnCode != DD_OK);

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

					do
					{
						ReturnCode = IDirectDrawSurface2_SGPBltFast(gpBackBuffer, Region.left, Region.top, gpFrameBuffer, (LPRECT)&Region, DDBLTFAST_NOCOLORKEY);
						if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
						{
							DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
						}

						if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
						{
							goto ENDOFLOOP;
						}
					} while (ReturnCode != DD_OK);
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
		LPDIRECTDRAWSURFACE	_pTmpBuffer;
		LPDIRECTDRAWSURFACE2	pTmpBuffer;
		DDSURFACEDESC			SurfaceDescription;
		CHAR8					FileName[64];
		INT32					iIndex;
		UINT16				 *p16BPPData;

		//
		// Create temporary system memory surface. This is used to correct problems with the backbuffer
		// surface which can be interlaced or have a funky pitch
		//

		ZEROMEM(SurfaceDescription);
		SurfaceDescription.dwSize		 = sizeof(DDSURFACEDESC);
		SurfaceDescription.dwFlags		= DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
		SurfaceDescription.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY;
		SurfaceDescription.dwWidth		= SCREEN_WIDTH;
		SurfaceDescription.dwHeight		= SCREEN_HEIGHT;
		ReturnCode = IDirectDraw2_CreateSurface ( gpDirectDrawObject, &SurfaceDescription, &_pTmpBuffer, NULL );
		if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
		}

		ReturnCode = IDirectDrawSurface_QueryInterface(_pTmpBuffer, /*&*/IID_IDirectDrawSurface2, (LPVOID *)&pTmpBuffer); // (jonathanl)
		if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
		{
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
		}

		//
		// Copy the primary surface to the temporary surface
		//

		Region.left = 0;
		Region.top = 0;
		Region.right = SCREEN_WIDTH;
		Region.bottom = SCREEN_HEIGHT;

		do
		{
			ReturnCode = IDirectDrawSurface2_SGPBltFast(pTmpBuffer, 0, 0, gpPrimarySurface, &rcWindow, DDBLTFAST_NOCOLORKEY);
			if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
			{
				DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			}
		} while (ReturnCode != DD_OK);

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

			ZEROMEM(SurfaceDescription);
			SurfaceDescription.dwSize = sizeof(DDSURFACEDESC);
			ReturnCode = IDirectDrawSurface2_Lock(pTmpBuffer, NULL, &SurfaceDescription, 0, NULL);
			if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
			{
				DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			}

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
					memcpy( p16BPPData, ( ((UINT8 *)SurfaceDescription.lpSurface) + (iIndex * SCREEN_WIDTH * 2) ), SCREEN_WIDTH * 2 );

					// Convert....
					ConvertRGBDistribution565To555( p16BPPData, SCREEN_WIDTH );

					// Write
					SGP_TRYCATCH_RETHROW(wfile->write((vfs::Byte*)p16BPPData, SCREEN_WIDTH * 2), L"");
				}
				else
				{
					SGP_TRYCATCH_RETHROW(wfile->write((vfs::Byte*)(((UINT8 *)SurfaceDescription.lpSurface) + (iIndex * SCREEN_WIDTH * 2)), SCREEN_WIDTH * 2), L"");
				}
			}

			// 5/6/5.. Delete buffer...
			if (gusRedMask == 0xF800 && gusGreenMask == 0x07E0 && gusBlueMask == 0x001F)
			{
				MemFree( p16BPPData );
			}
			//
			// Unlock temp surface
			//

			ZEROMEM(SurfaceDescription);
			SurfaceDescription.dwSize = sizeof(DDSURFACEDESC);
			ReturnCode = IDirectDrawSurface2_Unlock(pTmpBuffer, &SurfaceDescription);
			if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
			{
				DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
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
		IDirectDrawSurface2_Release(pTmpBuffer);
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

		do
		{
			ReturnCode = IDirectDrawSurface2_SGPBltFast(gpMouseCursor, 0, 0, gpMouseCursorOriginal, (LPRECT)&Region, DDBLTFAST_NOCOLORKEY);
			if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
			{
				DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			}
		} while (ReturnCode != DD_OK);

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
	// (1) Save mouse background from gpBackBuffer to gpMouseCursorBackground
	// (2) If step (1) is successfull blit mouse cursor onto gpBackBuffer
	//
	///////////////////////////////////////////////////////////////////////////////////////////////

	if (fShowMouse == TRUE )
	{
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

				do
				{
					ReturnCode = IDirectDrawSurface2_SGPBltFast(gMouseCursorBackground[CURRENT_MOUSE_DATA].pSurface, gMouseCursorBackground[CURRENT_MOUSE_DATA].usLeft, gMouseCursorBackground[CURRENT_MOUSE_DATA].usTop, gpBackBuffer, &Region, DDBLTFAST_NOCOLORKEY);
					if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
					{
						// Prevent the assertion failure lockup
						if (ReturnCode == DDERR_INVALIDRECT)
						{
							break;
						}

						DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
					}

					if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
					{
						goto ENDOFLOOP;
					}
				} while (ReturnCode != DD_OK);

				//
				// Step (2) - Blit mouse cursor to back buffer
				//

				Region.left = gMouseCursorBackground[CURRENT_MOUSE_DATA].usLeft;
				Region.top = gMouseCursorBackground[CURRENT_MOUSE_DATA].usTop;
				Region.right = gMouseCursorBackground[CURRENT_MOUSE_DATA].usRight;
				Region.bottom = gMouseCursorBackground[CURRENT_MOUSE_DATA].usBottom;

				do
				{
					ReturnCode = IDirectDrawSurface2_SGPBltFast(gpBackBuffer, gMouseCursorBackground[CURRENT_MOUSE_DATA].usMouseXPos, gMouseCursorBackground[CURRENT_MOUSE_DATA].usMouseYPos, gpMouseCursor, &Region, DDBLTFAST_SRCCOLORKEY);
					if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
					{
						// Prevent the assertion failure lockup
						if (ReturnCode == DDERR_INVALIDRECT)
						{
							break;
						}

						DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
					}

					if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
					{
						goto ENDOFLOOP;
					}
				} while (ReturnCode != DD_OK);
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
		do
		{
			ReturnCode = IDirectDrawSurface_Blt(
				gpPrimarySurface,		// dest surface
				&rcWindow,				// dest rect
				gpBackBuffer,			// src surface
				NULL,					// src rect (all of it)
				DDBLT_WAIT,
				NULL);
			if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
			{
				// Prevent the minimizing bug
				if (ReturnCode == DDERR_INVALIDRECT)
				{
					return;
				}
				DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );

				if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
				{
					goto ENDOFLOOP;
				}
			}
		} while (ReturnCode != DD_OK);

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
		do
		{
			ReturnCode = IDirectDrawSurface_Flip(
				_gpPrimarySurface,
				NULL,
				gGameExternalOptions.gfVSync ? DDFLIP_WAIT : 0x00000008l
				);

			if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
			{
				// Prevent the minimizing bug
				if (ReturnCode == DDERR_INVALIDRECT)
				{
					return;
				}
				DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );

				if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
				{
					goto ENDOFLOOP;
				}
			}
		} while (ReturnCode != DD_OK);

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

			do
			{
				ReturnCode = IDirectDrawSurface2_SGPBltFast(gpBackBuffer, 0, 0, gpPrimarySurface, &Region, DDBLTFAST_NOCOLORKEY);
				if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
				{
					DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );

					if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
					{
						goto ENDOFLOOP;
					}

				}
			} while (ReturnCode != DD_OK);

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

			do
			{
				ReturnCode = IDirectDrawSurface2_SGPBltFast(gpBackBuffer, gMouseCursorBackground[PREVIOUS_MOUSE_DATA].usMouseXPos, gMouseCursorBackground[PREVIOUS_MOUSE_DATA].usMouseYPos, gpPrimarySurface, (LPRECT)&Region, DDBLTFAST_NOCOLORKEY);
				if (ReturnCode != DD_OK && ReturnCode != DDERR_WASSTILLDRAWING )
				{
					DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );

					if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
					{
						goto ENDOFLOOP;
					}
				}
			} while (ReturnCode != DD_OK);
		}

		// NOW NEW MOUSE AREA
		if (gMouseCursorBackground[CURRENT_MOUSE_DATA].fRestore == TRUE )
		{
			Region = 	gMouseCursorBackground[CURRENT_MOUSE_DATA].Region;

			do
			{
				ReturnCode = IDirectDrawSurface2_SGPBltFast(gpBackBuffer, gMouseCursorBackground[CURRENT_MOUSE_DATA].usMouseXPos, gMouseCursorBackground[CURRENT_MOUSE_DATA].usMouseYPos, gpPrimarySurface, (LPRECT)&Region, DDBLTFAST_NOCOLORKEY);
				if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
				{
					DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );

					if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
					{
						goto ENDOFLOOP;
					}
				}
			} while (ReturnCode != DD_OK);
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

			do
			{
				ReturnCode = IDirectDrawSurface2_SGPBltFast(gpBackBuffer, 0, 0, gpPrimarySurface, &Region, DDBLTFAST_NOCOLORKEY);
				if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
				{
					DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );

					if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
					{
						goto ENDOFLOOP;
					}

				}
			} while (ReturnCode != DD_OK);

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

				do
				{
					ReturnCode = IDirectDrawSurface2_SGPBltFast(gpBackBuffer, gListOfDirtyRegions[uiIndex].iLeft, gListOfDirtyRegions[uiIndex].iTop, gpPrimarySurface, (LPRECT)&Region, DDBLTFAST_NOCOLORKEY);
					if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
					{
						DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
					}

					if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
					{
						goto ENDOFLOOP;
					}
				} while (ReturnCode != DD_OK);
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

			do
			{
				ReturnCode = IDirectDrawSurface2_SGPBltFast(gpBackBuffer, gDirtyRegionsEx[uiIndex].iLeft, gDirtyRegionsEx[uiIndex].iTop, gpPrimarySurface, (LPRECT)&Region, DDBLTFAST_NOCOLORKEY);
				if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
				{
					DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
				}

				if (ReturnCode == DDERR_SURFACELOST || (IS_ERROR(ReturnCode) && ++iDXLoopCount > iMaxDXLoopCount))
				{
					goto ENDOFLOOP;
				}
			} while (ReturnCode != DD_OK);
		}
	}
	guiDirtyRegionExCount = 0;


ENDOFLOOP:


	fFirstTime = FALSE;

}

///////////////////////////////////////////////////////////////////////////////////////////////////
//
// Direct X object access functions
//
///////////////////////////////////////////////////////////////////////////////////////////////////

LPDIRECTDRAW2 GetDirectDraw2Object(void)
{
	Assert( gpDirectDrawObject != NULL );

	return gpDirectDrawObject;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

LPDIRECTDRAWSURFACE2 GetPrimarySurfaceObject(void)
{
	Assert( gpPrimarySurface != NULL );

	return gpPrimarySurface;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

LPDIRECTDRAWSURFACE2 GetBackBufferObject(void)
{
	Assert( gpPrimarySurface != NULL );

	return gpBackBuffer;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

LPDIRECTDRAWSURFACE2 GetFrameBufferObject(void)
{
	Assert( gpPrimarySurface != NULL );

	return gpFrameBuffer;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

LPDIRECTDRAWSURFACE2 GetMouseBufferObject(void)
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
	HRESULT		ReturnCode;
	DDSURFACEDESC SurfaceDescription;


	ZEROMEM(SurfaceDescription);
	SurfaceDescription.dwSize = sizeof(DDSURFACEDESC);

	do
	{
		ReturnCode = IDirectDrawSurface2_Lock(gpPrimarySurface, NULL, &SurfaceDescription, 0, NULL);
		if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
		{
			DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, "Failed to lock backbuffer");
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return NULL;
		}

	} while (ReturnCode != DD_OK);

	*uiPitch = SurfaceDescription.lPitch;
	return SurfaceDescription.lpSurface;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void UnlockPrimarySurface(void)
{
	DDSURFACEDESC SurfaceDescription;
	HRESULT		ReturnCode;

	ZEROMEM(SurfaceDescription);
	SurfaceDescription.dwSize = sizeof(DDSURFACEDESC);
	ReturnCode = IDirectDrawSurface2_Unlock(gpPrimarySurface, &SurfaceDescription);
	if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
	{
		DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////

PTR LockBackBuffer(UINT32 *uiPitch)
{
	HRESULT		ReturnCode;
	DDSURFACEDESC SurfaceDescription;

	//
	// W A R N I N G ---- W A R N I N G ---- W A R N I N G ---- W A R N I N G ---- W A R N I N G ----
	//
	// This function is intended to be called by a thread which has already locked the
	// FRAME_BUFFER_MUTEX mutual exclusion section. Anything else will cause the application to
	// yack
	//

	ZEROMEM(SurfaceDescription);
	SurfaceDescription.dwSize = sizeof(DDSURFACEDESC);

	do
	{
		ReturnCode = IDirectDrawSurface2_Lock(gpBackBuffer, NULL, &SurfaceDescription, 0, NULL);
		if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
		{
			DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, "Failed to lock backbuffer");
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return NULL;
		}

	} while (ReturnCode != DD_OK);

	*uiPitch = SurfaceDescription.lPitch;
	return SurfaceDescription.lpSurface;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void UnlockBackBuffer(void)
{
	DDSURFACEDESC SurfaceDescription;
	HRESULT		ReturnCode;

	//
	// W A R N I N G ---- W A R N I N G ---- W A R N I N G ---- W A R N I N G ---- W A R N I N G ----
	//
	// This function is intended to be called by a thread which has already locked the
	// FRAME_BUFFER_MUTEX mutual exclusion section. Anything else will cause the application to
	// yack
	//

	ZEROMEM(SurfaceDescription);
	SurfaceDescription.dwSize = sizeof(DDSURFACEDESC);
	ReturnCode = IDirectDrawSurface2_Unlock(gpBackBuffer, &SurfaceDescription);
	if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
	{
		DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////

PTR LockFrameBuffer(UINT32 *uiPitch)
{
	HRESULT		ReturnCode;
	DDSURFACEDESC SurfaceDescription;


	ZEROMEM(SurfaceDescription);
	SurfaceDescription.dwSize = sizeof(DDSURFACEDESC);

	do
	{
		ReturnCode = IDirectDrawSurface2_Lock(gpFrameBuffer, NULL, &SurfaceDescription, 0, NULL);
		if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
		{
			DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, "Failed to lock backbuffer");
			DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
			return NULL;
		}


	} while (ReturnCode != DD_OK);

	*uiPitch = SurfaceDescription.lPitch;

	return SurfaceDescription.lpSurface;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void UnlockFrameBuffer(void)
{
	DDSURFACEDESC SurfaceDescription;
	HRESULT		ReturnCode;


	ZEROMEM(SurfaceDescription);
	SurfaceDescription.dwSize = sizeof(DDSURFACEDESC);
	ReturnCode = IDirectDrawSurface2_Unlock(gpFrameBuffer, &SurfaceDescription);
	if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
	{
		DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////

PTR LockMouseBuffer(UINT32 *uiPitch)
{
	HRESULT		ReturnCode;
	DDSURFACEDESC SurfaceDescription;


	ZEROMEM(SurfaceDescription);
	SurfaceDescription.dwSize = sizeof(DDSURFACEDESC);
	ReturnCode = IDirectDrawSurface2_Lock(gpMouseCursorOriginal, NULL, &SurfaceDescription, 0, NULL);
	if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
	{
		DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
		return NULL;
	}

	*uiPitch = SurfaceDescription.lPitch;

	return SurfaceDescription.lpSurface;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void UnlockMouseBuffer(void)
{
	DDSURFACEDESC SurfaceDescription;
	HRESULT		ReturnCode;

	ZEROMEM(SurfaceDescription);
	SurfaceDescription.dwSize = sizeof(DDSURFACEDESC);
	ReturnCode = IDirectDrawSurface2_Unlock(gpMouseCursorOriginal, &SurfaceDescription);
	if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
	{
		DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
//
// RGB color management functions
//
///////////////////////////////////////////////////////////////////////////////////////////////////

BOOLEAN GetRGBDistribution(void)
{
	DDSURFACEDESC SurfaceDescription;
	UINT16		usBit;
	HRESULT		ReturnCode;

	Assert ( gpPrimarySurface != NULL );


	ZEROMEM(SurfaceDescription);
	SurfaceDescription.dwSize = sizeof (DDSURFACEDESC);
	SurfaceDescription.dwFlags = DDSD_PIXELFORMAT;
	ReturnCode = IDirectDrawSurface2_GetSurfaceDesc ( gpPrimarySurface, &SurfaceDescription );
	if (ReturnCode != DD_OK)
	{
		DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
		return FALSE;
	}

	//
	// Ok we now have the surface description, we now can get the information that we need
	//

	gusRedMask	= (UINT16) SurfaceDescription.ddpfPixelFormat.dwRBitMask;
	gusGreenMask = (UINT16) SurfaceDescription.ddpfPixelFormat.dwGBitMask;
	gusBlueMask	= (UINT16) SurfaceDescription.ddpfPixelFormat.dwBBitMask;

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
	// when there is no mouse buffer the game can run into an infinite loop (some DirectX stuff)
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
}

void EnableCursor( BOOLEAN fEnable )
{
	if ( fEnable )
	{
		guiMouseBufferState = BUFFER_DISABLED;
	}
	else
	{
		guiMouseBufferState = BUFFER_READY;
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////

BOOLEAN HideMouseCursor(void)
{
	guiMouseBufferState = BUFFER_DISABLED;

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
	HRESULT		ReturnCode;

	// If we are in 256 colors, then we have to initialize the palette system to 0 (faded out)
	memcpy(gSgpPalette, pPalette, sizeof(SGPPaletteEntry)*256);

	ReturnCode = IDirectDraw_CreatePalette(gpDirectDrawObject, (DDPCAPS_8BIT | DDPCAPS_ALLOW256), (LPPALETTEENTRY)(&gSgpPalette[0]), &gpDirectDrawPalette, NULL);
	if (ReturnCode != DD_OK)
	{
		DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, String("Failed to create palette (Rc = %d)", ReturnCode));
		return(FALSE);
	}
	// Apply the palette to the surfaces
	ReturnCode = IDirectDrawSurface_SetPalette(gpPrimarySurface, gpDirectDrawPalette);
	if (ReturnCode != DD_OK)
	{
		DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, String("Failed to apply 8-bit palette to primary surface"));
		return(FALSE);
	}

	ReturnCode = IDirectDrawSurface_SetPalette(gpBackBuffer, gpDirectDrawPalette);
	if (ReturnCode != DD_OK)
	{
		DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, String("Failed to apply 8-bit palette to back buffer"));
		return(FALSE);
	}

	ReturnCode = IDirectDrawSurface_SetPalette(gpFrameBuffer, gpDirectDrawPalette);
	if (ReturnCode != DD_OK)
	{
		DebugMsg(TOPIC_VIDEO, DBG_LEVEL_0, String("Failed to apply 8-bit palette to frame buffer"));
		return(FALSE);
	}

	return(TRUE);
}


void FatalError( const STR8 pError, ...)
{
	va_list argptr;

	va_start(argptr, pError);			// Set up variable argument pointer
	vsprintf(gFatalErrorString, pError, argptr);
	va_end(argptr);


	gfFatalError = TRUE;

	// Release DDraw
	if(gpDirectDrawObject)
	{
		IDirectDraw2_RestoreDisplayMode( gpDirectDrawObject );
		IDirectDraw2_Release( gpDirectDrawObject );
		gpDirectDrawObject = NULL;
	}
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
	DDSURFACEDESC SurfaceDescription;
	UINT16 *pVideo, *pDest;

	HRESULT		ReturnCode;


	ZEROMEM(SurfaceDescription);
	SurfaceDescription.dwSize = sizeof(DDSURFACEDESC);
	ReturnCode = IDirectDrawSurface2_Lock( gpPrimarySurface, NULL, &SurfaceDescription, 0, NULL);
	if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
	{
		return;
	}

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
	pVideo = (UINT16*)SurfaceDescription.lpSurface;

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


	ZEROMEM(SurfaceDescription);
	SurfaceDescription.dwSize = sizeof(DDSURFACEDESC);
	ReturnCode = IDirectDrawSurface2_Unlock(gpPrimarySurface, &SurfaceDescription);
	if ((ReturnCode != DD_OK)&&(ReturnCode != DDERR_WASSTILLDRAWING))
	{
		DirectXAttempt ( ReturnCode, __LINE__, __FILE__ );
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
	INT32 iCountX, iCountY;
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
			for(iCountX=0; iCountX < SCREEN_WIDTH; iCountX ++ )
			{
				SGP_TRYCATCH_RETHROW(wfile->write( (vfs::Byte*)( pDest + ( iCountY * SCREEN_WIDTH ) + iCountX ), sizeof(UINT16)), L"");
			}

		}
	}

	PauseTime( FALSE );

	giNumFrames = 0;
	}
	catch(std::exception& ex)
	{
		SGP_ERROR(ex.what());
	}
}
