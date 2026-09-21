#include "types.h"
#include <windows.h>
#include <malloc.h>
#include <string.h>
#include "ddraw.h"

// sgp\ddraw.h omits this legacy flag; the engine's code path reads it from GetSurfaceDesc.
#ifndef DDSD_LPSURFACE
#define DDSD_LPSURFACE 0x00000800l
#endif

// In-exe DirectDraw stub (phase 1 of the no-ddraw port).
//
// Goal: the engine never loads ddraw.dll again. Every DirectDraw entry point the game
// still uses (surface creation, locking, palette/clipper plumbing) is served by the
// vtbl objects below: surfaces are plain CPU buffers, blits between them run through the
// already-existing software fallback (DirectDraw Calls.cpp, gfDontUseDDBlits), and the
// actual frame presentation belongs to the SDL3 bridge. ddraw.lib is dropped from the
// link line and gamedir\ddraw.dll is removed from the build.
//
// Everything here is C-style COM that matches sgp\ddraw.h exactly (CINTERFACE build): the
// vtbl tables must be kept in the same order as the interface declarations in that file.

// ---------------------------------------------------------------------------
// Surface context
// ---------------------------------------------------------------------------

typedef struct _DDSTUB_SURFACE DDSTUB_SURFACE;

typedef struct _DDSTUB_SURFACE
{
	IDirectDrawSurface2		super;			// v1/v2 share the v2 vtbl (same leading layout)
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
} DDSTUB_SURFACE;

// ---------------------------------------------------------------------------
// DirectDraw (v1/v2) context
// ---------------------------------------------------------------------------

typedef struct _DDSTUB_DD
{
	IDirectDraw2			super;			// v1 and v2 share this vtbl (v2 = v1 + 1 method)
	ULONG					refCount;
	HWND					hwnd;
	BOOLEAN					fFullscreen;
	DWORD					dwModeW, dwModeH, dwModeBPP;
	DDSTUB_SURFACE			*pSurfList;
} DDSTUB_DD;

static DDSTUB_DD	g_DDStub;

static DDSTUB_DD *DDStub_GetDD(IDirectDraw2 *pThis);

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static void DDStub_FillPixelFormat(DDPIXELFORMAT *pFmt, DWORD dwBPP)
{
	// 16bpp RGB565, the format the whole engine targets (PIXEL_DEPTH 16).
	memset(pFmt, 0, sizeof(DDPIXELFORMAT));
	pFmt->dwSize = sizeof(DDPIXELFORMAT);
	pFmt->dwFlags = DDPF_RGB;
	if (dwBPP == 0) dwBPP = 16;
	pFmt->dwRGBBitCount = dwBPP;
	pFmt->dwRBitMask = 0xF800;
	pFmt->dwGBitMask = 0x07E0;
	pFmt->dwBBitMask = 0x001F;
	pFmt->dwRGBAlphaBitMask = 0;
}

extern "C" DDSTUB_SURFACE *DDStub_GetSurfaceCtx(LPDIRECTDRAWSURFACE2 pThis)
{
	return (DDSTUB_SURFACE *)pThis;
}

// ---------------------------------------------------------------------------
// IDirectDrawSurface (v1/v2) implementation
// ---------------------------------------------------------------------------

static HRESULT STDMETHODCALLTYPE DDStubSurf_QueryInterface(IDirectDrawSurface2 *pThis,
	REFIID riid, LPVOID FAR *ppvObj)
{
	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pThis);
	if (ppvObj == NULL) return E_POINTER;

	if (IsEqualGUID(riid, IID_IDirectDrawSurface2) || IsEqualGUID(riid, IID_IDirectDrawSurface)
		|| IsEqualGUID(riid, IID_IUnknown))
	{
		*ppvObj = (LPVOID*)pThis;
		IDirectDrawSurface2_AddRef(pThis);
		return DD_OK;
	}
	*ppvObj = NULL;
	return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE DDStubSurf_AddRef(IDirectDrawSurface2 *pThis)
{
	return ++DDStub_GetSurfaceCtx(pThis)->refCount;
}

static ULONG STDMETHODCALLTYPE DDStubSurf_Release(IDirectDrawSurface2 *pThis)
{
	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pThis);
	if (s->refCount == 0) return 0;
	if (--s->refCount != 0) return s->refCount;

	// detach from owner chain
	{
		DDSTUB_DD *dd = &g_DDStub;
		DDSTUB_SURFACE **pp = &dd->pSurfList;
		while (*pp != NULL)
		{
			if (*pp == s) { *pp = s->next; break; }
			pp = &(*pp)->next;
		}
	}
	if (s->pbPixels != NULL) free(s->pbPixels);
	if (s->hdc != NULL) { DeleteDC(s->hdc); s->hdc = NULL; }
	if (s->hbm != NULL) { DeleteObject(s->hbm); s->hbm = NULL; s->pbDIB = NULL; }
	if (s->lpPalette != NULL) IDirectDrawPalette_Release(s->lpPalette);
	free(s);
	return 0;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_AddAttachedSurface(IDirectDrawSurface2 *pThis,
	LPDIRECTDRAWSURFACE2 pAttached)
{
	return DD_OK; // attached surfaces are never used by the engine's software model
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_AddOverlayDirtyRect(IDirectDrawSurface2 *pThis,
	LPRECT pRect)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_Blt(IDirectDrawSurface2 *pThis, LPRECT pDstRect,
	LPDIRECTDRAWSURFACE2 pSrc, LPRECT pSrcRect, DWORD dwFlags, LPDDBLTFX pDDBltFx)
{
	DDSTUB_SURFACE *sDst = DDStub_GetSurfaceCtx(pThis);
	if (sDst == NULL || sDst->pbPixels == NULL)
		return DD_OK;

	// (1) Color fill: DDBLT_COLORFILL fills the destination rectangle with a solid 16bpp value
	if (dwFlags & DDBLT_COLORFILL)
	{
		RECT dstR;
		if (pDstRect != NULL)
			dstR = *pDstRect;
		else
		{
			dstR.left = 0; dstR.top = 0;
			dstR.right = sDst->iWidth; dstR.bottom = sDst->iHeight;
		}

		if (dstR.left < 0) dstR.left = 0;
		if (dstR.top < 0) dstR.top = 0;
		if (dstR.right > sDst->iWidth) dstR.right = sDst->iWidth;
		if (dstR.bottom > sDst->iHeight) dstR.bottom = sDst->iHeight;

		if (dstR.right > dstR.left && dstR.bottom > dstR.top)
		{
			const UINT16 usColor = pDDBltFx ? (UINT16)pDDBltFx->dwFillColor : 0;
			for (INT32 y = dstR.top; y < dstR.bottom; ++y)
			{
				UINT16 *pLine = (UINT16 *)(sDst->pbPixels + (size_t)y * sDst->iPitch);
				for (INT32 x = dstR.left; x < dstR.right; ++x)
					pLine[x] = usColor;
			}
		}
		return DD_OK;
	}

	// (2) Source blit (1:1 or stretched, with optional color key)
	if (pSrc != NULL)
	{
		DDSTUB_SURFACE *sSrc = DDStub_GetSurfaceCtx(pSrc);
		if (sSrc == NULL || sSrc->pbPixels == NULL)
			return DD_OK;

		RECT srcR;
		if (pSrcRect != NULL)
			srcR = *pSrcRect;
		else
		{
			srcR.left = 0; srcR.top = 0;
			srcR.right = sSrc->iWidth; srcR.bottom = sSrc->iHeight;
		}

		RECT dstR;
		if (pDstRect != NULL)
			dstR = *pDstRect;
		else
		{
			dstR.left = 0; dstR.top = 0;
			dstR.right = sDst->iWidth; dstR.bottom = sDst->iHeight;
		}

		const INT32 srcW = srcR.right - srcR.left;
		const INT32 srcH = srcR.bottom - srcR.top;
		const INT32 dstW = dstR.right - dstR.left;
		const INT32 dstH = dstR.bottom - dstR.top;
		if (srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0)
			return DD_OK;

		const BOOL useKey = (dwFlags & DDBLT_KEYSRC) != 0;
		const UINT16 keyColor = (UINT16)sSrc->ddckSrcBlt.dwColorSpaceLowValue;

		// Case A: 1:1 blit (most common path: frame buffer -> backbuffer, dirty regions, cursor)
		if (srcW == dstW && srcH == dstH)
		{
			INT32 sx = srcR.left, sy = srcR.top;
			INT32 dx = dstR.left, dy = dstR.top;
			INT32 w = srcW, h = srcH;

			if (dx < 0) { sx -= dx; w += dx; dx = 0; }
			if (dy < 0) { sy -= dy; h += dy; dy = 0; }
			if (sx < 0) { dx -= sx; w += sx; sx = 0; }
			if (sy < 0) { dy -= sy; h += sy; sy = 0; }
			if (dx + w > sDst->iWidth) w = sDst->iWidth - dx;
			if (dy + h > sDst->iHeight) h = sDst->iHeight - dy;
			if (sx + w > sSrc->iWidth) w = sSrc->iWidth - sx;
			if (sy + h > sSrc->iHeight) h = sSrc->iHeight - sy;
			if (w <= 0 || h <= 0)
				return DD_OK;

			if (!useKey)
			{
				const size_t rowBytes = (size_t)w * 2;
				for (INT32 y = 0; y < h; ++y)
				{
					memcpy(sDst->pbPixels + (size_t)(dy + y) * sDst->iPitch + (size_t)dx * 2,
					       sSrc->pbPixels + (size_t)(sy + y) * sSrc->iPitch + (size_t)sx * 2,
					       rowBytes);
				}
			}
			else
			{
				for (INT32 y = 0; y < h; ++y)
				{
					const UINT16 *pS = (const UINT16 *)(sSrc->pbPixels + (size_t)(sy + y) * sSrc->iPitch) + sx;
					UINT16 *pD = (UINT16 *)(sDst->pbPixels + (size_t)(dy + y) * sDst->iPitch) + dx;
					for (INT32 x = 0; x < w; ++x)
					{
						const UINT16 px = pS[x];
						if (px != keyColor)
							pD[x] = px;
					}
				}
			}
		}
		else
		{
			// Case B: Arbitrary stretch blit (e.g. main menu background scaling to screen size)
			for (INT32 dy = 0; dy < dstH; ++dy)
			{
				const INT32 curDstY = dstR.top + dy;
				if (curDstY < 0 || curDstY >= sDst->iHeight) continue;

				const INT32 curSrcY = srcR.top + (dy * srcH) / dstH;
				if (curSrcY < 0 || curSrcY >= sSrc->iHeight) continue;

				const UINT16 *pS = (const UINT16 *)(sSrc->pbPixels + (size_t)curSrcY * sSrc->iPitch);
				UINT16 *pD = (UINT16 *)(sDst->pbPixels + (size_t)curDstY * sDst->iPitch);

				for (INT32 dx = 0; dx < dstW; ++dx)
				{
					const INT32 curDstX = dstR.left + dx;
					if (curDstX < 0 || curDstX >= sDst->iWidth) continue;

					const INT32 curSrcX = srcR.left + (dx * srcW) / dstW;
					if (curSrcX < 0 || curSrcX >= sSrc->iWidth) continue;

					const UINT16 px = pS[curSrcX];
					if (!useKey || px != keyColor)
						pD[curDstX] = px;
				}
			}
		}
	}

	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_BltBatch(IDirectDrawSurface2 *pThis,
	LPDDBLTBATCH pBatch, DWORD dwCount, DWORD dwFlags)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_BltFast(IDirectDrawSurface2 *pThis, DWORD dwX,
	DWORD dwY, LPDIRECTDRAWSURFACE2 pSrc, LPRECT pSrcRect, DWORD dwFlags)
{
	DDSTUB_SURFACE *sSrc = DDStub_GetSurfaceCtx(pSrc);
	if (sSrc == NULL)
		return DD_OK;

	RECT srcR;
	if (pSrcRect != NULL)
		srcR = *pSrcRect;
	else
	{
		srcR.left = 0; srcR.top = 0;
		srcR.right = sSrc->iWidth; srcR.bottom = sSrc->iHeight;
	}

	RECT dstR;
	dstR.left = (LONG)dwX;
	dstR.top = (LONG)dwY;
	dstR.right = dstR.left + (srcR.right - srcR.left);
	dstR.bottom = dstR.top + (srcR.bottom - srcR.top);

	DWORD bltFlags = 0;
	if (dwFlags & DDBLTFAST_SRCCOLORKEY)
		bltFlags |= DDBLT_KEYSRC;

	return DDStubSurf_Blt(pThis, &dstR, pSrc, &srcR, bltFlags, NULL);
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_DeleteAttachedSurface(IDirectDrawSurface2 *pThis,
	DWORD dwFlags, LPDIRECTDRAWSURFACE2 pAttached)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_EnumAttachedSurfaces(IDirectDrawSurface2 *pThis,
	LPVOID lpdds, LPDDENUMSURFACESCALLBACK lpEnumSurfaces)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_EnumOverlayZOrders(IDirectDrawSurface2 *pThis,
	DWORD dwFlags, LPVOID lpdds, LPDDENUMSURFACESCALLBACK lpEnumSurfaces)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_Flip(IDirectDrawSurface2 *pThis,
	LPDIRECTDRAWSURFACE2 pTarget, DWORD dwFlags)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_GetAttachedSurface(IDirectDrawSurface2 *pThis,
	LPDDSCAPS lpDDSCaps, LPDIRECTDRAWSURFACE2 FAR *ppAttached)
{
	if (ppAttached != NULL) *ppAttached = NULL;
	return DDERR_NOTFOUND;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_GetBltStatus(IDirectDrawSurface2 *pThis, DWORD dwFlags)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_GetCaps(IDirectDrawSurface2 *pThis, LPDDSCAPS lpDDSCaps)
{
	if (lpDDSCaps != NULL) lpDDSCaps->dwCaps = DDSCAPS_OFFSCREENPLAIN;
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_GetClipper(IDirectDrawSurface2 *pThis,
	LPDIRECTDRAWCLIPPER FAR *lpClipper)
{
	if (lpClipper != NULL) *lpClipper = NULL;
	return DDERR_NOCLIPPERATTACHED;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_GetColorKey(IDirectDrawSurface2 *pThis, DWORD dwFlags,
	LPDDCOLORKEY lpColorKey)
{
	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pThis);
	if (lpColorKey == NULL) return E_POINTER;
	if (!s->fHasSrcKey) return DDERR_NOCOLORKEY;
	*lpColorKey = s->ddckSrcBlt;
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_GetDC(IDirectDrawSurface2 *pThis, HDC FAR *phDC)
{
	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pThis);
	if (phDC == NULL) return E_POINTER;

	// WinFont renders text through a real GDI DC. Back it with a 16bpp RGB565 DIB that
	// wraps the surface buffer: on GET_DC the CPU pixels are exposed to GDI, on
	// ReleaseDC the (maybe mutated) DIB rows are copied back. Top-down (negative height)
	// so row 0 maps straight onto the surface's first line.
	if (s->hdc == NULL)
	{
		struct {
			BITMAPINFOHEADER bmiHeader;
			DWORD bmiColors[3];
		} bmi;
		INT32 iRowBytes;

		memset(&bmi, 0, sizeof(bmi));
		bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
		bmi.bmiHeader.biWidth = s->iWidth;
		bmi.bmiHeader.biHeight = -s->iHeight;			// top-down
		bmi.bmiHeader.biPlanes = 1;
		bmi.bmiHeader.biBitCount = 16;
		bmi.bmiHeader.biCompression = BI_BITFIELDS;		// explicit 565 masks
		bmi.bmiColors[0] = s->pixfmt.dwRBitMask ? s->pixfmt.dwRBitMask : 0xF800;
		bmi.bmiColors[1] = s->pixfmt.dwGBitMask ? s->pixfmt.dwGBitMask : 0x07E0;
		bmi.bmiColors[2] = s->pixfmt.dwBBitMask ? s->pixfmt.dwBBitMask : 0x001F;

		s->hbm = CreateDIBSection(NULL, (BITMAPINFO*)&bmi, DIB_RGB_COLORS, (void**)&s->pbDIB, NULL, 0);
		if (s->hbm == NULL)
		{
			if (phDC != NULL) *phDC = NULL;
			return DDERR_UNSUPPORTED;
		}
		s->hdc = CreateCompatibleDC(NULL);
		if (s->hdc == NULL)
		{
			DeleteObject(s->hbm); s->hbm = NULL; s->pbDIB = NULL;
			if (phDC != NULL) *phDC = NULL;
			return DDERR_UNSUPPORTED;
		}
		SelectObject(s->hdc, s->hbm);
		iRowBytes = (s->iWidth * 2 + 3) & ~3;
		s->iDIBPitch = iRowBytes;
	}

	// expose current surface memory to the GDI layer
	if (s->pbDIB != NULL)
	{
		INT32 y;
		INT32 iCopy = s->iWidth * 2;
		for (y = 0; y < s->iHeight; ++y)
			memcpy(s->pbDIB + (size_t)y * s->iDIBPitch, s->pbPixels + (size_t)y * s->iPitch, (size_t)iCopy);
	}
	*phDC = s->hdc;
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_GetFlipStatus(IDirectDrawSurface2 *pThis, DWORD dwFlags)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_GetOverlayPosition(IDirectDrawSurface2 *pThis,
	LPLONG lplX, LPLONG lplY)
{
	if (lplX != NULL) *lplX = 0;
	if (lplY != NULL) *lplY = 0;
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_GetPalette(IDirectDrawSurface2 *pThis,
	LPDIRECTDRAWPALETTE FAR *lplpPalette)
{
	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pThis);
	if (lplpPalette == NULL) return E_POINTER;
	if (!s->fPaletteAttached || s->lpPalette == NULL) return DDERR_NOPALETTEATTACHED;
	*lplpPalette = s->lpPalette;
	IDirectDrawPalette_AddRef(s->lpPalette);
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_GetPixelFormat(IDirectDrawSurface2 *pThis,
	LPDDPIXELFORMAT lpDDPixelFormat)
{
	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pThis);
	if (lpDDPixelFormat == NULL) return E_POINTER;
	*lpDDPixelFormat = s->pixfmt;
	lpDDPixelFormat->dwSize = sizeof(DDPIXELFORMAT);
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_GetSurfaceDesc(IDirectDrawSurface2 *pThis,
	LPDDSURFACEDESC lpDDSurfaceDesc)
{
	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pThis);
	if (lpDDSurfaceDesc == NULL) return E_POINTER;

	memset(lpDDSurfaceDesc, 0, sizeof(DDSURFACEDESC));
	lpDDSurfaceDesc->dwSize = sizeof(DDSURFACEDESC);
	lpDDSurfaceDesc->dwFlags = DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PITCH | DDSD_PIXELFORMAT;
	lpDDSurfaceDesc->ddsCaps.dwCaps = s->dwCapabilities;
	lpDDSurfaceDesc->dwHeight = (DWORD)s->iHeight;
	lpDDSurfaceDesc->dwWidth = (DWORD)s->iWidth;
	lpDDSurfaceDesc->lPitch = s->iPitch;
	if (s->pbPixels != NULL)
		lpDDSurfaceDesc->dwFlags |= DDSD_LPSURFACE;
	lpDDSurfaceDesc->lpSurface = s->pbPixels;
	lpDDSurfaceDesc->ddpfPixelFormat = s->pixfmt;
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_Initialize(IDirectDrawSurface2 *pThis,
	LPDIRECTDRAW lpDirectDraw, LPDDSURFACEDESC lpDDSurfaceDesc)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_IsLost(IDirectDrawSurface2 *pThis)
{
	return DD_OK; // CPU backing store can't be lost
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_Lock(IDirectDrawSurface2 *pThis, LPRECT lpDestRect,
	LPDDSURFACEDESC lpDDSurfaceDesc, DWORD dwFlags, HANDLE hEvent)
{
	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pThis);
	if (lpDDSurfaceDesc == NULL) return E_POINTER;
	if (s->pbPixels == NULL) return DDERR_SURFACELOST;

	memset(lpDDSurfaceDesc, 0, sizeof(DDSURFACEDESC));
	lpDDSurfaceDesc->dwSize = sizeof(DDSURFACEDESC);
	lpDDSurfaceDesc->ddsCaps.dwCaps = s->dwCapabilities;
	lpDDSurfaceDesc->dwHeight = (DWORD)s->iHeight;
	lpDDSurfaceDesc->dwWidth = (DWORD)s->iWidth;
	lpDDSurfaceDesc->lPitch = s->iPitch;
	lpDDSurfaceDesc->lpSurface = s->pbPixels;
	lpDDSurfaceDesc->ddpfPixelFormat = s->pixfmt;
	lpDDSurfaceDesc->dwFlags = DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PITCH |
		DDSD_PIXELFORMAT | DDSD_LPSURFACE;
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_ReleaseDC(IDirectDrawSurface2 *pThis, HDC hDC)
{
	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pThis);
	// commit any GDI writes back into the CPU surface buffer
	if (hDC != NULL && s->pbDIB != NULL && s->pbPixels != NULL)
	{
		INT32 y;
		INT32 iCopy = s->iWidth * 2;
		for (y = 0; y < s->iHeight; ++y)
			memcpy(s->pbPixels + (size_t)y * s->iPitch, s->pbDIB + (size_t)y * s->iDIBPitch, (size_t)iCopy);
	}
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_Restore(IDirectDrawSurface2 *pThis)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_SetClipper(IDirectDrawSurface2 *pThis,
	LPDIRECTDRAWCLIPPER lpClipper)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_SetColorKey(IDirectDrawSurface2 *pThis, DWORD dwFlags,
	LPDDCOLORKEY lpDDColorKey)
{
	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pThis);
	if (lpDDColorKey == NULL) return E_POINTER;
	s->ddckSrcBlt = *lpDDColorKey;
	s->fHasSrcKey = TRUE;
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_SetOverlayPosition(IDirectDrawSurface2 *pThis,
	LONG lX, LONG lY)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_SetPalette(IDirectDrawSurface2 *pThis,
	LPDIRECTDRAWPALETTE lpPalette)
{
	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pThis);
	if (s->lpPalette != NULL)
		IDirectDrawPalette_Release(s->lpPalette);
	s->lpPalette = lpPalette;
	s->fPaletteAttached = (lpPalette != NULL);
	if (lpPalette != NULL)
		IDirectDrawPalette_AddRef(lpPalette);
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_Unlock(IDirectDrawSurface2 *pThis, LPVOID lpSurfaceData)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_UpdateOverlay(IDirectDrawSurface2 *pThis,
	LPRECT pSrcRect, LPDIRECTDRAWSURFACE2 pDstSurface, LPRECT pDstRect, DWORD dwFlags,
	LPDDOVERLAYFX lpDDOverlayFx)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_UpdateOverlayDisplay(IDirectDrawSurface2 *pThis,
	DWORD dwFlags)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_UpdateOverlayZOrder(IDirectDrawSurface2 *pThis,
	DWORD dwFlags, LPDIRECTDRAWSURFACE2 pReference)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_GetDDInterface(IDirectDrawSurface2 *pThis,
	LPVOID FAR *lplpDD)
{
	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pThis);
	if (lplpDD == NULL) return E_POINTER;
	*lplpDD = (LPVOID)s->lpDD;
	if (s->lpDD != NULL)
		IDirectDraw2_AddRef(s->lpDD);
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_PageLock(IDirectDrawSurface2 *pThis, DWORD dwFlags)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubSurf_PageUnlock(IDirectDrawSurface2 *pThis, DWORD dwFlags)
{
	return DD_OK;
}

// IDirectDrawSurface2 vtbl; shared by the v1 and v2 surface pointers (leading layout
// identical, v2 adds three trailing methods).
static IDirectDrawSurface2Vtbl g_DDStubSurfaceVtbl =
{
	DDStubSurf_QueryInterface,
	DDStubSurf_AddRef,
	DDStubSurf_Release,
	DDStubSurf_AddAttachedSurface,
	DDStubSurf_AddOverlayDirtyRect,
	DDStubSurf_Blt,
	DDStubSurf_BltBatch,
	DDStubSurf_BltFast,
	DDStubSurf_DeleteAttachedSurface,
	DDStubSurf_EnumAttachedSurfaces,
	DDStubSurf_EnumOverlayZOrders,
	DDStubSurf_Flip,
	DDStubSurf_GetAttachedSurface,
	DDStubSurf_GetBltStatus,
	DDStubSurf_GetCaps,
	DDStubSurf_GetClipper,
	DDStubSurf_GetColorKey,
	DDStubSurf_GetDC,
	DDStubSurf_GetFlipStatus,
	DDStubSurf_GetOverlayPosition,
	DDStubSurf_GetPalette,
	DDStubSurf_GetPixelFormat,
	DDStubSurf_GetSurfaceDesc,
	DDStubSurf_Initialize,
	DDStubSurf_IsLost,
	DDStubSurf_Lock,
	DDStubSurf_ReleaseDC,
	DDStubSurf_Restore,
	DDStubSurf_SetClipper,
	DDStubSurf_SetColorKey,
	DDStubSurf_SetOverlayPosition,
	DDStubSurf_SetPalette,
	DDStubSurf_Unlock,
	DDStubSurf_UpdateOverlay,
	DDStubSurf_UpdateOverlayDisplay,
	DDStubSurf_UpdateOverlayZOrder,
	DDStubSurf_GetDDInterface,
	DDStubSurf_PageLock,
	DDStubSurf_PageUnlock,
};

// ---------------------------------------------------------------------------
// IDirectDrawPalette
// ---------------------------------------------------------------------------

typedef struct _DDSTUB_PALETTE
{
	IDirectDrawPalette	super;
	ULONG				refCount;
	PALETTEENTRY		entries[256];
	BOOL				fAllows256;
} DDSTUB_PALETTE;

static HRESULT STDMETHODCALLTYPE DDStubPal_QueryInterface(IDirectDrawPalette *pThis,
	REFIID riid, LPVOID FAR *ppvObj)
{
	if (ppvObj == NULL) return E_POINTER;
	if (IsEqualGUID(riid, IID_IDirectDrawPalette) || IsEqualGUID(riid, IID_IUnknown))
	{
		*ppvObj = (LPVOID*)pThis;
		IDirectDrawPalette_AddRef(pThis);
		return DD_OK;
	}
	*ppvObj = NULL;
	return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE DDStubPal_AddRef(IDirectDrawPalette *pThis)
{
	return ++((DDSTUB_PALETTE*)pThis)->refCount;
}

static ULONG STDMETHODCALLTYPE DDStubPal_Release(IDirectDrawPalette *pThis)
{
	DDSTUB_PALETTE *p = (DDSTUB_PALETTE*)pThis;
	if (p->refCount == 0) return 0;
	if (--p->refCount != 0) return p->refCount;
	free(p);
	return 0;
}

static HRESULT STDMETHODCALLTYPE DDStubPal_GetCaps(IDirectDrawPalette *pThis, LPDWORD lpdwCaps)
{
	if (lpdwCaps != NULL)
		*lpdwCaps = DDPCAPS_8BIT | DDPCAPS_ALLOW256;
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubPal_GetEntries(IDirectDrawPalette *pThis, DWORD dwFlags,
	DWORD dwBase, DWORD dwNumEntries, LPPALETTEENTRY lpEntries)
{
	DDSTUB_PALETTE *p = (DDSTUB_PALETTE*)pThis;
	if (lpEntries == NULL) return E_POINTER;
	if (dwBase + dwNumEntries > 256) return DDERR_INVALIDPARAMS;
	memcpy(lpEntries, &p->entries[dwBase], dwNumEntries * sizeof(PALETTEENTRY));
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubPal_Initialize(IDirectDrawPalette *pThis,
	LPDIRECTDRAW lpDirectDraw, DWORD dwFlags, LPPALETTEENTRY lpColorTable)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubPal_SetEntries(IDirectDrawPalette *pThis, DWORD dwFlags,
	DWORD dwStartingEntry, DWORD dwCount, LPPALETTEENTRY lpEntries)
{
	DDSTUB_PALETTE *p = (DDSTUB_PALETTE*)pThis;
	if (lpEntries == NULL) return E_POINTER;
	if (dwStartingEntry + dwCount > 256) return DDERR_INVALIDPARAMS;
	memcpy(&p->entries[dwStartingEntry], lpEntries, dwCount * sizeof(PALETTEENTRY));
	return DD_OK;
}

static IDirectDrawPaletteVtbl g_DDStubPaletteVtbl =
{
	DDStubPal_QueryInterface,
	DDStubPal_AddRef,
	DDStubPal_Release,
	DDStubPal_GetCaps,
	DDStubPal_GetEntries,
	DDStubPal_Initialize,
	DDStubPal_SetEntries,
};

// ---------------------------------------------------------------------------
// IDirectDrawClipper (stored clip list only, never used by the software model)
// ---------------------------------------------------------------------------

typedef struct _DDSTUB_CLIPPER
{
	IDirectDrawClipper	super;
	ULONG				refCount;
	RGNDATA				*rgn;
	DWORD				dwRgnBytes;
	HWND				hwnd;
} DDSTUB_CLIPPER;

static HRESULT STDMETHODCALLTYPE DDStubClip_QueryInterface(IDirectDrawClipper *pThis,
	REFIID riid, LPVOID FAR *ppvObj)
{
	if (ppvObj == NULL) return E_POINTER;
	if (IsEqualGUID(riid, IID_IDirectDrawClipper) || IsEqualGUID(riid, IID_IUnknown))
	{
		*ppvObj = (LPVOID*)pThis;
		IDirectDrawClipper_AddRef(pThis);
		return DD_OK;
	}
	*ppvObj = NULL;
	return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE DDStubClip_AddRef(IDirectDrawClipper *pThis)
{
	return ++((DDSTUB_CLIPPER*)pThis)->refCount;
}

static ULONG STDMETHODCALLTYPE DDStubClip_Release(IDirectDrawClipper *pThis)
{
	DDSTUB_CLIPPER *c = (DDSTUB_CLIPPER*)pThis;
	if (c->refCount == 0) return 0;
	if (--c->refCount != 0) return c->refCount;
	if (c->rgn != NULL) free(c->rgn);
	free(c);
	return 0;
}

static HRESULT STDMETHODCALLTYPE DDStubClip_GetClipList(IDirectDrawClipper *pThis, LPRECT lpRect,
	LPRGNDATA lpClipList, LPDWORD lpdwSize)
{
	DDSTUB_CLIPPER *c = (DDSTUB_CLIPPER*)pThis;
	if (lpdwSize == NULL) return E_POINTER;
	if (c->rgn == NULL)
	{
		*lpdwSize = 0;
		return DDERR_NOCLIPLIST;
	}
	if (lpClipList == NULL)
	{
		*lpdwSize = c->dwRgnBytes;
		return DD_OK;
	}
	if (*lpdwSize < c->dwRgnBytes)
	{
		*lpdwSize = c->dwRgnBytes;
		return DDERR_WASSTILLDRAWING;
	}
	memcpy(lpClipList, c->rgn, c->dwRgnBytes);
	*lpdwSize = c->dwRgnBytes;
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubClip_GetHWnd(IDirectDrawClipper *pThis, HWND FAR *lphWnd)
{
	DDSTUB_CLIPPER *c = (DDSTUB_CLIPPER*)pThis;
	if (lphWnd == NULL) return E_POINTER;
	*lphWnd = c->hwnd;
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubClip_Initialize(IDirectDrawClipper *pThis,
	LPDIRECTDRAW lpDirectDraw, DWORD dwFlags)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubClip_IsClipListChanged(IDirectDrawClipper *pThis,
	BOOL FAR *lpbChanged)
{
	if (lpbChanged != NULL) *lpbChanged = FALSE;
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubClip_SetClipList(IDirectDrawClipper *pThis,
	LPRGNDATA lpClipList, DWORD dwFlags)
{
	DDSTUB_CLIPPER *c = (DDSTUB_CLIPPER*)pThis;
	if (c->rgn != NULL) { free(c->rgn); c->rgn = NULL; c->dwRgnBytes = 0; }
	if (lpClipList == NULL) return DD_OK;
	c->dwRgnBytes = (DWORD)lpClipList->rdh.nRgnSize + sizeof(RGNDATAHEADER);
	c->rgn = (RGNDATA*)malloc(c->dwRgnBytes);
	if (c->rgn == NULL) return E_OUTOFMEMORY;
	memcpy(c->rgn, lpClipList, c->dwRgnBytes);
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubClip_SetHWnd(IDirectDrawClipper *pThis, DWORD dwFlags,
	HWND hWnd)
{
	((DDSTUB_CLIPPER*)pThis)->hwnd = hWnd;
	return DD_OK;
}

static IDirectDrawClipperVtbl g_DDStubClipperVtbl =
{
	DDStubClip_QueryInterface,
	DDStubClip_AddRef,
	DDStubClip_Release,
	DDStubClip_GetClipList,
	DDStubClip_GetHWnd,
	DDStubClip_Initialize,
	DDStubClip_IsClipListChanged,
	DDStubClip_SetClipList,
	DDStubClip_SetHWnd,
};

// ---------------------------------------------------------------------------
// IDirectDraw (v1/v2) implementation
// ---------------------------------------------------------------------------

static HRESULT STDMETHODCALLTYPE DDStubDD_QueryInterface(IDirectDraw2 *pThis, REFIID riid,
	LPVOID FAR *ppvObj)
{
	if (ppvObj == NULL) return E_POINTER;
	if (IsEqualGUID(riid, IID_IDirectDraw2) || IsEqualGUID(riid, IID_IDirectDraw)
		|| IsEqualGUID(riid, IID_IUnknown))
	{
		*ppvObj = (LPVOID*)pThis;
		IDirectDraw2_AddRef(pThis);
		return DD_OK;
	}
	*ppvObj = NULL;
	return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE DDStubDD_AddRef(IDirectDraw2 *pThis)
{
	return ++DDStub_GetDD(pThis)->refCount;
}

static ULONG STDMETHODCALLTYPE DDStubDD_Release(IDirectDraw2 *pThis)
{
	DDSTUB_DD *dd = DDStub_GetDD(pThis);
	if (dd->refCount == 0) return 0;
	if (--dd->refCount != 0) return dd->refCount;
	// surfaces are owned by callers; leave the DD singleton alive for the process
	return 0;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_Compact(IDirectDraw2 *pThis)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_CreateClipper(IDirectDraw2 *pThis, DWORD dwFlags,
	LPDIRECTDRAWCLIPPER FAR *lpDDClipper, IUnknown FAR *pUnkOuter)
{
	DDSTUB_CLIPPER *c;
	if (lpDDClipper == NULL) return E_POINTER;
	if (pUnkOuter != NULL) return CLASS_E_NOAGGREGATION;

	c = (DDSTUB_CLIPPER*)calloc(1, sizeof(DDSTUB_CLIPPER));
	if (c == NULL) return E_OUTOFMEMORY;
	c->super.lpVtbl = &g_DDStubClipperVtbl;
	c->refCount = 1;
	*lpDDClipper = &c->super;
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_CreatePalette(IDirectDraw2 *pThis, DWORD dwFlags,
	LPPALETTEENTRY lpColorTable, LPDIRECTDRAWPALETTE FAR *lplpDDPalette, IUnknown FAR *pUnkOuter)
{
	DDSTUB_PALETTE *p;
	if (lplpDDPalette == NULL) return E_POINTER;
	if (pUnkOuter != NULL) return CLASS_E_NOAGGREGATION;

	p = (DDSTUB_PALETTE*)calloc(1, sizeof(DDSTUB_PALETTE));
	if (p == NULL) return E_OUTOFMEMORY;
	p->super.lpVtbl = &g_DDStubPaletteVtbl;
	p->refCount = 1;
	p->fAllows256 = (dwFlags & DDPCAPS_ALLOW256) != 0;
	if (lpColorTable != NULL)
		memcpy(p->entries, lpColorTable, sizeof(p->entries));

	*lplpDDPalette = &p->super;
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_CreateSurface(IDirectDraw2 *pThis,
	LPDDSURFACEDESC lpDDSurfaceDesc, LPDIRECTDRAWSURFACE FAR *lplpDDSurface,
	IUnknown FAR *pUnkOuter)
{
	DDSTUB_DD *dd = DDStub_GetDD(pThis);
	DDSTUB_SURFACE *s;
	DWORD dwWidth, dwHeight, dwBPP;

	if (lplpDDSurface == NULL) return E_POINTER;
	*lplpDDSurface = NULL;
	if (pUnkOuter != NULL) return CLASS_E_NOAGGREGATION;
	if (lpDDSurfaceDesc == NULL) return E_POINTER;

	dwWidth = lpDDSurfaceDesc->dwWidth;
	if (dwWidth == 0) dwWidth = 1;
	dwHeight = lpDDSurfaceDesc->dwHeight;
	if (dwHeight == 0) dwHeight = 1;

	// port description of the requested pixel format (bpp only; engine always uses RGB565)
	dwBPP = 16;
	if (lpDDSurfaceDesc->dwFlags & DDSD_PIXELFORMAT)
	{
		if (lpDDSurfaceDesc->ddpfPixelFormat.dwRGBBitCount != 0)
			dwBPP = lpDDSurfaceDesc->ddpfPixelFormat.dwRGBBitCount;
	}

	s = (DDSTUB_SURFACE*)calloc(1, sizeof(DDSTUB_SURFACE));
	if (s == NULL) return E_OUTOFMEMORY;
	s->super.lpVtbl = &g_DDStubSurfaceVtbl;
	s->refCount = 1;
	s->iWidth = (INT32)dwWidth;
	s->iHeight = (INT32)dwHeight;
	s->iPitch = (INT32)dwWidth * (INT32)(dwBPP / 8);
	if (s->iPitch < (INT32)(dwWidth * 2)) s->iPitch = (INT32)(dwWidth * 2);

	// round pitch to 4 bytes like the old DD did
	s->iPitch = (s->iPitch + 3) & ~3;

	s->dwCapabilities = lpDDSurfaceDesc->ddsCaps.dwCaps;
	if (s->dwCapabilities == 0) s->dwCapabilities = DDSCAPS_OFFSCREENPLAIN;
	DDStub_FillPixelFormat(&s->pixfmt, dwBPP);

	s->pbPixels = (BYTE*)malloc((size_t)s->iPitch * (size_t)dwHeight);
	if (s->pbPixels == NULL)
	{
		free(s);
		return E_OUTOFMEMORY;
	}
	s->lpDD = &dd->super;

	// Keep a reference from the engine's v1 pointer; the v2 alias is handed out via the
	// v1 QueryInterface (IID_IDirectDrawSurface2), so a single ref count covers both.
	*lplpDDSurface = (LPDIRECTDRAWSURFACE)&s->super;

	// engine also keeps the surface on the owner's chain for leak checks
	s->next = dd->pSurfList;
	dd->pSurfList = s;

	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_DuplicateSurface(IDirectDraw2 *pThis,
	LPDIRECTDRAWSURFACE lpDDSurface, LPDIRECTDRAWSURFACE FAR *lplpDDSurface)
{
	if (lplpDDSurface == NULL) return E_POINTER;
	*lplpDDSurface = NULL;
	return DDERR_UNSUPPORTED;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_EnumDisplayModes(IDirectDraw2 *pThis, DWORD dwFlags,
	LPDDSURFACEDESC lpDDSurfaceDesc, LPVOID lpContext, LPDDENUMMODESCALLBACK lpEnumModes)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_EnumSurfaces(IDirectDraw2 *pThis, DWORD dwFlags,
	LPDDSURFACEDESC lpDDSurfaceDesc, LPVOID lpContext, LPDDENUMSURFACESCALLBACK lpEnumSurfaces)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_FlipToGDISurface(IDirectDraw2 *pThis)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_GetCaps(IDirectDraw2 *pThis, LPDDCAPS lpDDDriverCaps,
	LPDDCAPS lpDDHELCaps)
{
	// The software model has no hardware caps worth reporting; zero out so callers that
	// inspect fields (e.g. dwCurrMode) don't trip on garbage.
	if (lpDDDriverCaps != NULL) memset(lpDDDriverCaps, 0, sizeof(DDCAPS));
	if (lpDDHELCaps != NULL) memset(lpDDHELCaps, 0, sizeof(DDCAPS));
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_GetDisplayMode(IDirectDraw2 *pThis,
	LPDDSURFACEDESC lpDDSurfaceDesc)
{
	DDSTUB_DD *dd = DDStub_GetDD(pThis);
	if (lpDDSurfaceDesc == NULL) return E_POINTER;

	memset(lpDDSurfaceDesc, 0, sizeof(DDSURFACEDESC));
	lpDDSurfaceDesc->dwSize = sizeof(DDSURFACEDESC);
	lpDDSurfaceDesc->dwFlags = DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
	lpDDSurfaceDesc->dwWidth = (dd->dwModeW != 0) ? dd->dwModeW : 640;
	lpDDSurfaceDesc->dwHeight = (dd->dwModeH != 0) ? dd->dwModeH : 480;
	DDStub_FillPixelFormat(&lpDDSurfaceDesc->ddpfPixelFormat, dd->dwModeBPP);
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_GetFourCCCodes(IDirectDraw2 *pThis, LPDWORD lpdwNumCodes,
	LPDWORD lpCodes)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_GetGDISurface(IDirectDraw2 *pThis,
	LPDIRECTDRAWSURFACE FAR *lplpGDISurface)
{
	if (lplpGDISurface != NULL) *lplpGDISurface = NULL;
	return DDERR_NOTFOUND;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_GetMonitorFrequency(IDirectDraw2 *pThis, LPDWORD lpdwFreq)
{
	if (lpdwFreq != NULL)
	{
		HDC hdc = GetDC(NULL);
		*lpdwFreq = (hdc != NULL) ? GetDeviceCaps(hdc, VREFRESH) : 60;
		if (hdc != NULL) ReleaseDC(NULL, hdc);
	}
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_GetScanLine(IDirectDraw2 *pThis, LPDWORD lpdwScanLine)
{
	if (lpdwScanLine != NULL) *lpdwScanLine = 0;
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_GetVerticalBlankStatus(IDirectDraw2 *pThis,
	LPBOOL lpbIsInVB)
{
	if (lpbIsInVB != NULL) *lpbIsInVB = TRUE;
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_Initialize(IDirectDraw2 *pThis, GUID FAR *lpGUID)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_RestoreDisplayMode(IDirectDraw2 *pThis)
{
	DDSTUB_DD *dd = DDStub_GetDD(pThis);
	dd->dwModeW = dd->dwModeH = dd->dwModeBPP = 0;
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_SetCooperativeLevel(IDirectDraw2 *pThis, HWND hWnd,
	DWORD dwFlags)
{
	DDSTUB_DD *dd = DDStub_GetDD(pThis);
	dd->hwnd = hWnd;
	dd->fFullscreen = (dwFlags & (DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE)) != 0;
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_SetDisplayMode(IDirectDraw2 *pThis, DWORD dwWidth,
	DWORD dwHeight, DWORD dwBPP, DWORD dwRefreshRate, DWORD dwFlags)
{
	DDSTUB_DD *dd = DDStub_GetDD(pThis);
	dd->dwModeW = dwWidth;
	dd->dwModeH = dwHeight;
	dd->dwModeBPP = dwBPP;
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_WaitForVerticalBlank(IDirectDraw2 *pThis, DWORD dwFlags,
	HANDLE hEvent)
{
	return DD_OK;
}

static HRESULT STDMETHODCALLTYPE DDStubDD_GetAvailableVidMem(IDirectDraw2 *pThis,
	LPDDSCAPS lpDDSCaps, LPDWORD lpdwTotal, LPDWORD lpdwFree)
{
	MEMORYSTATUSEX st;
	st.dwLength = sizeof(st);
	GlobalMemoryStatusEx(&st);
	if (lpdwTotal != NULL) *lpdwTotal = (DWORD)(st.ullAvailPhys & 0xFFFFFFFFu);
	if (lpdwFree != NULL) *lpdwFree = (DWORD)(st.ullAvailPhys & 0xFFFFFFFFu);
	return DD_OK;
}

static IDirectDraw2Vtbl g_DDStubDDVtbl =
{
	DDStubDD_QueryInterface,
	DDStubDD_AddRef,
	DDStubDD_Release,
	DDStubDD_Compact,
	DDStubDD_CreateClipper,
	DDStubDD_CreatePalette,
	DDStubDD_CreateSurface,
	DDStubDD_DuplicateSurface,
	DDStubDD_EnumDisplayModes,
	DDStubDD_EnumSurfaces,
	DDStubDD_FlipToGDISurface,
	DDStubDD_GetCaps,
	DDStubDD_GetDisplayMode,
	DDStubDD_GetFourCCCodes,
	DDStubDD_GetGDISurface,
	DDStubDD_GetMonitorFrequency,
	DDStubDD_GetScanLine,
	DDStubDD_GetVerticalBlankStatus,
	DDStubDD_Initialize,
	DDStubDD_RestoreDisplayMode,
	DDStubDD_SetCooperativeLevel,
	DDStubDD_SetDisplayMode,
	DDStubDD_WaitForVerticalBlank,
	DDStubDD_GetAvailableVidMem,
};

static DDSTUB_DD *DDStub_GetDD(IDirectDraw2 *pThis)
{
	return (DDSTUB_DD*)pThis;
}

// ---------------------------------------------------------------------------
// Entry points
// ---------------------------------------------------------------------------

// Replaces the ddraw.dll export; the loader never touches the platform DLL anymore.
extern "C" LPDIRECTDRAW2 DDStub_GetDefaultDD(void)
{
	DDSTUB_DD *dd = &g_DDStub;
	dd->super.lpVtbl = &g_DDStubDDVtbl;
	dd->refCount = 1;
	return (LPDIRECTDRAW2)&dd->super;
}

extern "C" DDSTUB_SURFACE* DDStub_CreateSurfaceRaw(INT32 width, INT32 height, INT32 bpp, DWORD caps)
{
	if (width <= 0) width = 1;
	if (height <= 0) height = 1;
	if (bpp <= 0) bpp = 16;

	DDSTUB_SURFACE *s = (DDSTUB_SURFACE*)calloc(1, sizeof(DDSTUB_SURFACE));
	if (s == NULL) return NULL;
	s->super.lpVtbl = &g_DDStubSurfaceVtbl;
	s->refCount = 1;
	s->iWidth = width;
	s->iHeight = height;
	s->iPitch = width * (bpp / 8);
	if (s->iPitch < (width * 2)) s->iPitch = width * 2;
	s->iPitch = (s->iPitch + 3) & ~3;
	s->dwCapabilities = (caps != 0) ? caps : DDSCAPS_OFFSCREENPLAIN;
	DDStub_FillPixelFormat(&s->pixfmt, (DWORD)bpp);
	s->pbPixels = (BYTE*)calloc(1, (size_t)s->iPitch * (size_t)height);
	if (s->pbPixels == NULL)
	{
		free(s);
		return NULL;
	}
	s->lpDD = (LPDIRECTDRAW2)&g_DDStub.super;
	return s;
}

extern "C" void DDStub_FreeSurfaceRaw(DDSTUB_SURFACE *s)
{
	if (s == NULL) return;
	if (s->hdc != NULL) { DeleteDC(s->hdc); s->hdc = NULL; }
	if (s->hbm != NULL) { DeleteObject(s->hbm); s->hbm = NULL; }
	s->pbDIB = NULL;
	if (s->pbPixels != NULL) { free(s->pbPixels); s->pbPixels = NULL; }
	free(s);
}

HRESULT WINAPI DirectDrawCreate(GUID FAR *lpGUID, LPDIRECTDRAW FAR *lplpDD, IUnknown FAR *pUnkOuter)
{
	DDSTUB_DD *dd = &g_DDStub;

	if (lplpDD == NULL) return E_POINTER;
	if (pUnkOuter != NULL) return CLASS_E_NOAGGREGATION;

	dd->super.lpVtbl = &g_DDStubDDVtbl;
	dd->refCount = 1;
	dd->hwnd = NULL;
	dd->dwModeW = dd->dwModeH = dd->dwModeBPP = 0;
	dd->pSurfList = NULL;

	*lplpDD = (LPDIRECTDRAW)&dd->super;
	return DD_OK;
}

HRESULT WINAPI DirectDrawCreateClipper(DWORD dwFlags, LPDIRECTDRAWCLIPPER FAR *lplpDDClipper,
	IUnknown FAR *pUnkOuter)
{
	if (lplpDDClipper == NULL) return E_POINTER;
	return DDStubDD_CreateClipper(NULL, dwFlags, lplpDDClipper, pUnkOuter);
}

extern "C" HDC DDStub_GetDC(DDSTUB_SURFACE *s)
{
	HDC hdc = NULL;
	if (s == NULL) return NULL;
	DDStubSurf_GetDC((IDirectDrawSurface2*)s, &hdc);
	return hdc;
}

extern "C" void DDStub_ReleaseDC(DDSTUB_SURFACE *s, HDC hdc)
{
	if (s == NULL) return;
	DDStubSurf_ReleaseDC((IDirectDrawSurface2*)s, hdc);
}