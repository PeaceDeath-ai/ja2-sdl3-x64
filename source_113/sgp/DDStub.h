#ifndef __DDSTUB_H__
#define __DDSTUB_H__

#include "types.h"
#include <ddraw.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct DDSTUB_SURFACE {
	IDirectDrawSurface2		super;			// vtable head for backward compatibility
	ULONG					refCount;
	INT32					iWidth;
	INT32					iHeight;
	INT32					iPitch;
	BYTE					*pbPixels;
	DWORD					dwCapabilities;
	DDPIXELFORMAT			pixfmt;
	LPDIRECTDRAWPALETTE		lpPalette;
	BOOL					fPaletteAttached;
	DDCOLORKEY				ddckSrcBlt;
	BOOL					fHasSrcKey;
	LPDIRECTDRAW2			lpDD;
	HDC						hdc;
	HBITMAP					hbm;
	BYTE					*pbDIB;
	INT32					iDIBPitch;
} DDSTUB_SURFACE;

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
