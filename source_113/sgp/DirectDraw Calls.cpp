	#include "DirectX Common.h"
	#include "DirectDraw Calls.h"
	#include "DDStub.h"

	#include <ddraw.h>
	#include "DEBUG.H"
	#include "vobject_blitters.h"

// DirectDrawSurface2 Calls
void
DDCreateSurface (	LPDIRECTDRAW2 pExistingDirectDraw,
								DDSURFACEDESC *pNewSurfaceDesc,
								LPDIRECTDRAWSURFACE *ppNewSurface1,
								LPDIRECTDRAWSURFACE2 *ppNewSurface2 )
{
	Assert ( pNewSurfaceDesc != NULL );
	Assert ( ppNewSurface1 != NULL );
	Assert ( ppNewSurface2 != NULL );

	INT32 width = (INT32)pNewSurfaceDesc->dwWidth;
	INT32 height = (INT32)pNewSurfaceDesc->dwHeight;
	INT32 bpp = 16;
	if (pNewSurfaceDesc->dwFlags & DDSD_PIXELFORMAT)
	{
		if (pNewSurfaceDesc->ddpfPixelFormat.dwRGBBitCount > 0)
			bpp = (INT32)pNewSurfaceDesc->ddpfPixelFormat.dwRGBBitCount;
	}
	DWORD caps = (pNewSurfaceDesc->dwFlags & DDSD_CAPS) ? pNewSurfaceDesc->ddsCaps.dwCaps : 0;

	DDSTUB_SURFACE *s = DDStub_CreateSurfaceRaw(width, height, bpp, caps);
	*ppNewSurface1 = (LPDIRECTDRAWSURFACE)s;
	*ppNewSurface2 = (LPDIRECTDRAWSURFACE2)s;
}


// DirectDrawSurface2 Calls
void
DDCreateSurfaceInMemory ( LPDIRECTDRAW2 pExistingDirectDraw,
								DDSURFACEDESC *pNewSurfaceDesc,
								BOOLEAN fVideoMemory, LPDIRECTDRAWSURFACE *ppNewSurface1,
								LPDIRECTDRAWSURFACE2 *ppNewSurface2 )
{
	DDCreateSurface ( pExistingDirectDraw, pNewSurfaceDesc, ppNewSurface1, ppNewSurface2 );
}

// Lock, unlock calls
void DDLockSurface ( LPDIRECTDRAWSURFACE2 pSurface, LPRECT pDestRect, LPDDSURFACEDESC pSurfaceDesc, UINT32 uiFlags, HANDLE hEvent )
{
	Assert( pSurface != NULL );
	Assert( pSurfaceDesc != NULL );

	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pSurface);
	ZEROMEM ( *pSurfaceDesc );
	pSurfaceDesc->dwSize = sizeof(DDSURFACEDESC);
	if (s != NULL)
	{
		pSurfaceDesc->dwFlags = DDSD_WIDTH | DDSD_HEIGHT | DDSD_PITCH | DDSD_PIXELFORMAT;
		pSurfaceDesc->dwWidth = (DWORD)s->iWidth;
		pSurfaceDesc->dwHeight = (DWORD)s->iHeight;
		pSurfaceDesc->lPitch = (LONG)s->iPitch;
		pSurfaceDesc->lpSurface = s->pbPixels;
		pSurfaceDesc->ddpfPixelFormat = s->pixfmt;
	}
}

void DDUnlockSurface( LPDIRECTDRAWSURFACE2 pSurface, PTR pSurfaceData )
{
	// Direct CPU buffer: unlock is a no-op
}


void DDGetSurfaceDescription ( LPDIRECTDRAWSURFACE2 pSurface, DDSURFACEDESC *pSurfaceDesc )
{
	Assert ( pSurface != NULL );
	Assert ( pSurfaceDesc != NULL );

	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pSurface);
	ZEROMEM ( *pSurfaceDesc );
	pSurfaceDesc->dwSize = sizeof ( DDSURFACEDESC );
	if (s != NULL)
	{
		pSurfaceDesc->dwFlags = DDSD_WIDTH | DDSD_HEIGHT | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_CAPS;
		pSurfaceDesc->dwWidth = (DWORD)s->iWidth;
		pSurfaceDesc->dwHeight = (DWORD)s->iHeight;
		pSurfaceDesc->lPitch = (LONG)s->iPitch;
		pSurfaceDesc->ddpfPixelFormat = s->pixfmt;
		pSurfaceDesc->ddsCaps.dwCaps = s->dwCapabilities;
	}
}

void DDGetSurfaceCaps ( LPDIRECTDRAWSURFACE2 pSurface, DDSCAPS *pSurfaceCaps )
{
	Assert( pSurface != NULL	);
	Assert( pSurfaceCaps != NULL );

	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pSurface);
	ZEROMEM( *pSurfaceCaps );
	if (s != NULL)
	{
		pSurfaceCaps->dwCaps = s->dwCapabilities;
	}
}

void DDCreateRasterSurface ( LPDIRECTDRAW2 pDirectDraw, INT32 iWidth, INT32 iHeight,
									BOOLEAN fVideoMemory,
									LPDIRECTDRAWSURFACE *ppRasterSurface1,
									LPDIRECTDRAWSURFACE2 *ppRasterSurface2 )
{
	DDSURFACEDESC	DDSurfaceDesc;

	Assert ( iWidth != 0 );
	Assert ( iHeight != 0 );
	Assert ( ppRasterSurface1 != NULL );
	Assert ( ppRasterSurface2 != NULL );

	ZEROMEM ( DDSurfaceDesc );
	DDSurfaceDesc.dwSize		= sizeof ( DDSurfaceDesc );
	DDSurfaceDesc.dwFlags	= DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH;
	DDSurfaceDesc.dwWidth	= iWidth;
	DDSurfaceDesc.dwHeight	= iHeight;
	DDSurfaceDesc.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN;
	DDCreateSurface ( pDirectDraw, &DDSurfaceDesc, ppRasterSurface1, ppRasterSurface2 );
}

void DDCreateZBufferSurface ( LPDIRECTDRAW2 pDirectDraw, INT32 iWidth, INT32 iHeight,
									BOOLEAN fVideoMemory,
									LPDIRECTDRAWSURFACE *ppZBufferSurface1,
									LPDIRECTDRAWSURFACE2 *ppZBufferSurface2 )
{
	DDSURFACEDESC	DDSurfaceDesc;

	Assert ( iWidth != 0 );
	Assert ( iHeight != 0 );
	Assert ( ppZBufferSurface1 != NULL );
	Assert ( ppZBufferSurface2 != NULL );

	ZEROMEM ( DDSurfaceDesc );
	DDSurfaceDesc.dwSize		= sizeof ( DDSurfaceDesc );
	DDSurfaceDesc.dwFlags	= DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH;
	DDSurfaceDesc.dwWidth	= iWidth;
	DDSurfaceDesc.dwHeight	= iHeight;
	DDSurfaceDesc.ddsCaps.dwCaps		= DDSCAPS_SYSTEMMEMORY;
	DDCreateSurface ( pDirectDraw, &DDSurfaceDesc, ppZBufferSurface1, ppZBufferSurface2 );
}

void
DDAddAttachedSurface (	LPDIRECTDRAWSURFACE2 pParentSurface,
							LPDIRECTDRAWSURFACE2 pAddChildSurface )
{
}

void
DDReleaseSurface ( LPDIRECTDRAWSURFACE *ppSurface1,
							LPDIRECTDRAWSURFACE2 *ppSurface2 )
{
	if ( ppSurface2 != NULL && *ppSurface2 != NULL )
	{
		DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(*ppSurface2);
		DDStub_FreeSurfaceRaw(s);
		*ppSurface2 = NULL;
	}
	if ( ppSurface1 != NULL )
	{
		*ppSurface1 = NULL;
	}
}

void
DDBltFastSurface ( LPDIRECTDRAWSURFACE2 pDestSurface, UINT32 uiX, UINT32 uiY,
								LPDIRECTDRAWSURFACE2 pSrcSurface, LPRECT pSrcRect,
								UINT32 uiTrans )
{
	Assert ( pDestSurface != NULL );
	Assert ( pSrcSurface != NULL );
	Assert ( pSrcRect != NULL );

	RECT DestRect;
	DestRect.left = uiX;
	DestRect.top = uiY;
	DestRect.right = uiX + ( pSrcRect->right - pSrcRect->left );
	DestRect.bottom = uiY + ( pSrcRect->bottom - pSrcRect->top );

	BltFastDDSurfaceUsingSoftware( pDestSurface, uiX, uiY, pSrcSurface, pSrcRect, uiTrans );
}

void
DDBltSurface ( LPDIRECTDRAWSURFACE2 pDestSurface, LPRECT pDestRect,
							LPDIRECTDRAWSURFACE2 pSrcSurface, LPRECT pSrcRect,
							UINT32 uiFlags, LPDDBLTFX pDDBltFx )
{
	Assert ( pDestSurface != NULL );

	BltDDSurfaceUsingSoftware( pDestSurface, pDestRect, pSrcSurface, pSrcRect, uiFlags, pDDBltFx );
}

HRESULT
DDFillSurfaceColor ( LPDIRECTDRAWSURFACE2 pSurface, COLORVAL Color )
{
	Assert ( pSurface != NULL );

	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pSurface);
	if (s == NULL) return DD_OK;

	FillRect16BPP( (UINT16*)s->pbPixels, s->iPitch, 0, 0, s->iWidth - 1, s->iHeight - 1, (UINT16)Color );
	return DD_OK;
}

void
DDRestoreSurface ( LPDIRECTDRAWSURFACE2 pSurface )
{
	// Native CPU memory surfaces are never lost
}

void DDCreatePalette( LPDIRECTDRAW2 pDirectDraw, UINT32 uiFlags, LPPALETTEENTRY pColorTable, LPDIRECTDRAWPALETTE FAR *ppDDPalette,
								IUnknown FAR * pUnkOuter)
{
	if (ppDDPalette != NULL)
	{
		*ppDDPalette = NULL;
	}
}

void DDSetSurfacePalette( LPDIRECTDRAWSURFACE2 pSurface, LPDIRECTDRAWPALETTE pDDPalette )
{
	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pSurface);
	if (s != NULL)
	{
		s->lpPalette = pDDPalette;
		s->fPaletteAttached = (pDDPalette != NULL);
	}
}

void DDGetSurfacePalette( LPDIRECTDRAWSURFACE2 pSurface, LPDIRECTDRAWPALETTE *ppDDPalette )
{
	if (ppDDPalette == NULL) return;
	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pSurface);
	*ppDDPalette = (s != NULL) ? s->lpPalette : NULL;
}

void DDSetPaletteEntries( LPDIRECTDRAWPALETTE pPalette, UINT32 uiFlags, UINT32 uiStartingEntry,
								UINT32 uiCount, LPPALETTEENTRY pEntries )
{
}

void DDGetPaletteEntries( LPDIRECTDRAWPALETTE pPalette, UINT32 uiFlags, UINT32 uiBase,
								UINT32 uiNumEntries, LPPALETTEENTRY pEntries )
{
}

void DDReleasePalette( LPDIRECTDRAWPALETTE pPalette )
{
}

void DDGetDC( LPDIRECTDRAWSURFACE2 pSurface, HDC *phDC )
{
	Assert( pSurface != NULL );
	Assert( phDC != NULL );

	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pSurface);
	*phDC = DDStub_GetDC(s);
}

void DDReleaseDC( LPDIRECTDRAWSURFACE2 pSurface, HDC hDC )
{
	Assert( pSurface != NULL );

	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pSurface);
	DDStub_ReleaseDC(s, hDC);
}

void DDSetSurfaceColorKey( LPDIRECTDRAWSURFACE2 pSurface, UINT32 uiFlags, LPDDCOLORKEY pDDColorKey )
{
	Assert( pSurface != NULL );

	DDSTUB_SURFACE *s = DDStub_GetSurfaceCtx(pSurface);
	if (s != NULL && pDDColorKey != NULL)
	{
		s->ddckSrcBlt = *pDDColorKey;
		s->fHasSrcKey = TRUE;
	}
}

void DDGetDDInterface( LPDIRECTDRAWSURFACE2 pSurface, LPDIRECTDRAW *ppDirectDraw )
{
	if (ppDirectDraw != NULL)
	{
		*ppDirectDraw = (LPDIRECTDRAW)DDStub_GetDefaultDD();
	}
}

// Clipper Functions
void DDCreateClipper( LPDIRECTDRAW2 pDirectDraw, UINT32 fFlags, LPDIRECTDRAWCLIPPER *pDDClipper )
{
	if (pDDClipper != NULL) *pDDClipper = NULL;
}

void DDSetClipper( LPDIRECTDRAWSURFACE2 pSurface, LPDIRECTDRAWCLIPPER pDDClipper )
{
}

void DDReleaseClipper( LPDIRECTDRAWCLIPPER pDDClipper )
{
}

void DDSetClipperList( LPDIRECTDRAWCLIPPER pDDClipper, LPRGNDATA pClipList, UINT32 uiFlags)
{
}



HRESULT BltFastDDSurfaceUsingSoftware( LPDIRECTDRAWSURFACE2 pDestSurface, INT32 uiX, INT32 uiY, LPDIRECTDRAWSURFACE2 pSrcSurface, LPRECT pSrcRect, UINT32 uiTrans )
{
	DDSTUB_SURFACE *sDst = DDStub_GetSurfaceCtx(pDestSurface);
	DDSTUB_SURFACE *sSrc = DDStub_GetSurfaceCtx(pSrcSurface);

	if (sDst == NULL || sSrc == NULL || pSrcRect == NULL)
		return DD_OK;

	UINT32 uiDestPitchBYTES = sDst->iPitch;
	UINT8 *pDestBuf = sDst->pbPixels;
	UINT32 uiSrcPitchBYTES = sSrc->iPitch;
	UINT8 *pSrcBuf = sSrc->pbPixels;

	if ( uiTrans == DDBLTFAST_NOCOLORKEY )
	{
		Blt16BPPTo16BPP( (UINT16 *)pDestBuf, uiDestPitchBYTES,
					(UINT16 *)pSrcBuf, uiSrcPitchBYTES,
					uiX , uiY,
					pSrcRect->left , pSrcRect->top,
					( pSrcRect->right - pSrcRect->left ),
					( pSrcRect->bottom - pSrcRect->top ) );
	}
	else if ( uiTrans == DDBLTFAST_SRCCOLORKEY )
	{
		UINT16 us16BPPColorKey = sSrc->fHasSrcKey ? (UINT16)sSrc->ddckSrcBlt.dwColorSpaceLowValue : 0;

		Blt16BPPTo16BPPTrans( (UINT16 *)pDestBuf, uiDestPitchBYTES,
					(UINT16 *)pSrcBuf, uiSrcPitchBYTES,
					uiX , uiY,
					pSrcRect->left , pSrcRect->top,
					( pSrcRect->right - pSrcRect->left ),
					( pSrcRect->bottom - pSrcRect->top ), us16BPPColorKey );
	}

	return DD_OK;
}


HRESULT BltDDSurfaceUsingSoftware( LPDIRECTDRAWSURFACE2 pDestSurface, LPRECT pDestRect, LPDIRECTDRAWSURFACE2 pSrcSurface, LPRECT pSrcRect, UINT32 uiFlags, LPDDBLTFX pDDBltFx )
{
	DDSTUB_SURFACE *sDst = DDStub_GetSurfaceCtx(pDestSurface);
	if (sDst == NULL) return DD_OK;

	UINT32 uiDestPitchBYTES = sDst->iPitch;
	UINT8 *pDestBuf = sDst->pbPixels;

	DDSTUB_SURFACE *sSrc = (pSrcSurface != NULL) ? DDStub_GetSurfaceCtx(pSrcSurface) : NULL;
	UINT32 uiSrcPitchBYTES = (sSrc != NULL) ? sSrc->iPitch : 0;
	UINT8 *pSrcBuf = (sSrc != NULL) ? sSrc->pbPixels : NULL;

	if ( uiFlags & DDBLT_COLORFILL )
	{
		if (pDestRect != NULL && pDDBltFx != NULL)
		{
			FillRect16BPP( (UINT16 *)pDestBuf, uiDestPitchBYTES, pDestRect->left, pDestRect->top, pDestRect->right, pDestRect->bottom, (UINT16)pDDBltFx->dwFillColor );
		}
	}
	else if ( (pSrcRect != nullptr) && (pDestRect != nullptr) && (uiFlags == DDBLT_WAIT) )
	{
		if (pSrcBuf != NULL)
		{
			UINT32 uiSrcW = (UINT32)( pSrcRect->right - pSrcRect->left );
			UINT32 uiSrcH = (UINT32)( pSrcRect->bottom - pSrcRect->top );
			UINT32 uiDestW = (UINT32)( pDestRect->right - pDestRect->left );
			UINT32 uiDestH = (UINT32)( pDestRect->bottom - pDestRect->top );

			if ( ( uiSrcW != uiDestW ) || ( uiSrcH != uiDestH ) )
			{
				Blt16BPPTo16BPPStretch( (UINT16 *)pDestBuf, uiDestPitchBYTES,
							(UINT16 *)pSrcBuf, uiSrcPitchBYTES,
							pDestRect->left , pDestRect->top,
							pSrcRect->left , pSrcRect->top,
							uiSrcW, uiSrcH, uiDestW, uiDestH, 0xFFFF );
			}
			else
			{
				Blt16BPPTo16BPP( (UINT16 *)pDestBuf, uiDestPitchBYTES,
							(UINT16 *)pSrcBuf, uiSrcPitchBYTES,
							pDestRect->left , pDestRect->top,
							pSrcRect->left , pSrcRect->top,
							uiSrcW, uiSrcH );
			}
		}
	}
	else if ((pSrcSurface != nullptr) && (pSrcRect != nullptr) && (pDestRect != nullptr) && (uiFlags & DDBLT_KEYSRC ))
	{
		if (sSrc != NULL && pSrcBuf != NULL)
		{
			UINT16 us16BPPColorKey = sSrc->fHasSrcKey ? (UINT16)sSrc->ddckSrcBlt.dwColorSpaceLowValue : 0;

			UINT32 uiSrcW = (UINT32)( pSrcRect->right - pSrcRect->left );
			UINT32 uiSrcH = (UINT32)( pSrcRect->bottom - pSrcRect->top );
			UINT32 uiDestW = (UINT32)( pDestRect->right - pDestRect->left );
			UINT32 uiDestH = (UINT32)( pDestRect->bottom - pDestRect->top );

			if ( ( uiSrcW != uiDestW ) || ( uiSrcH != uiDestH ) )
			{
				Blt16BPPTo16BPPStretch( (UINT16 *)pDestBuf, uiDestPitchBYTES,
							(UINT16 *)pSrcBuf, uiSrcPitchBYTES,
							pDestRect->left , pDestRect->top,
							pSrcRect->left , pSrcRect->top,
							uiSrcW, uiSrcH, uiDestW, uiDestH, us16BPPColorKey );
			}
			else
			{
				Blt16BPPTo16BPPTrans( (UINT16 *)pDestBuf, uiDestPitchBYTES,
							(UINT16 *)pSrcBuf, uiSrcPitchBYTES,
							pDestRect->left , pDestRect->top,
							pSrcRect->left , pSrcRect->top,
							uiSrcW, uiSrcH, us16BPPColorKey );
			}
		}
	}

	return DD_OK;
}
