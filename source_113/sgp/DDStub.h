#ifndef __DDSTUB_H__
#define __DDSTUB_H__

#include "types.h"
#include <ddraw.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct DDSTUB_SURFACE DDSTUB_SURFACE;
struct DDSTUB_SURFACE {
	IDirectDrawSurface2		super;			// vtable head for backward compatibility
	ULONG					refCount;
	DDSTUB_SURFACE			*alt;			// engine keeps a v1 pointer and a v2 pointer
	DDSTUB_SURFACE			*next;			// leak-tracking chain (debug only)
	DWORD					dwCapabilities;
	INT32					iWidth;
	INT32					iHeight;
	INT32					iPitch;			// bytes per row
	DDPIXELFORMAT			pixfmt;
	BYTE					*pbPixels;
	BOOL					fPaletteAttached;
	LPDIRECTDRAWPALETTE		lpPalette;
	DDCOLORKEY				ddckSrcBlt;		// stored SRCBLT color key (software blits read this)
	BOOL					fHasSrcKey;
	LPDIRECTDRAW2			lpDD;			// owner for GetDDInterface
	HDC						hdc;			// GDI text layer (WinFont): lazily-created DIB-backed DC
	HBITMAP					hbm;
	BYTE					*pbDIB;
	INT32					iDIBPitch;
};

LPDIRECTDRAW2 DDStub_GetDefaultDD(void);
DDSTUB_SURFACE* DDStub_GetSurfaceCtx(LPDIRECTDRAWSURFACE2 pSurf);
DDSTUB_SURFACE* DDStub_CreateSurfaceRaw(INT32 width, INT32 height, INT32 bpp, DWORD caps);
void DDStub_FreeSurfaceRaw(DDSTUB_SURFACE *s);
HDC DDStub_GetDC(DDSTUB_SURFACE *s);
void DDStub_ReleaseDC(DDSTUB_SURFACE *s, HDC hdc);

#ifdef __cplusplus
}
#endif

#endif // __DDSTUB_H__
