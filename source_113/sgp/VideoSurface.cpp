#include "VideoSurface.h"
#include "vobject_blitters.h"
#include <string.h>

extern "C" VideoSurface* VideoSurface_Create(INT32 width, INT32 height, INT32 bpp)
{
	if (width <= 0) width = 1;
	if (height <= 0) height = 1;
	if (bpp <= 0) bpp = 16;

	VideoSurface *s = (VideoSurface*)calloc(1, sizeof(VideoSurface));
	if (s == NULL) return NULL;
	s->iWidth = width;
	s->iHeight = height;
	s->iBPP = bpp;
	s->iPitch = width * (bpp / 8);
	if (s->iPitch < (width * 2)) s->iPitch = width * 2;
	s->iPitch = (s->iPitch + 3) & ~3;
	s->pbPixels = (BYTE*)calloc(1, (size_t)s->iPitch * (size_t)height);
	if (s->pbPixels == NULL)
	{
		free(s);
		return NULL;
	}
	return s;
}

extern "C" void VideoSurface_Destroy(VideoSurface *s)
{
	if (s == NULL) return;
	if (s->hdc != NULL) { DeleteDC(s->hdc); s->hdc = NULL; }
	if (s->hbm != NULL) { DeleteObject(s->hbm); s->hbm = NULL; }
	s->pbDIB = NULL;
	if (s->pbPixels != NULL) { free(s->pbPixels); s->pbPixels = NULL; }
	free(s);
}

extern "C" BYTE* VideoSurface_Lock(VideoSurface *s)
{
	return (s != NULL) ? s->pbPixels : NULL;
}

extern "C" void VideoSurface_Unlock(VideoSurface *s)
{
	// CPU-буфер: реальный Lock/Unlock не нужен
}

extern "C" void VideoSurface_SetColorKey(VideoSurface *s, UINT16 usColorKey)
{
	if (s == NULL) return;
	s->usColorKey = usColorKey;
	s->fHasColorKey = TRUE;
}

extern "C" BOOL VideoSurface_GetColorKey(VideoSurface *s, UINT16 *pusColorKey)
{
	if (s == NULL || pusColorKey == NULL) return FALSE;
	if (!s->fHasColorKey) return FALSE;
	*pusColorKey = s->usColorKey;
	return TRUE;
}

extern "C" HDC VideoSurface_GetDC(VideoSurface *s)
{
	if (s == NULL) return NULL;
	// GDI-текстовый слой (WinFont): 16bpp RGB565 DIB, top-down, BI_BITFIELDS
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
		bmi.bmiColors[0] = 0xF800;
		bmi.bmiColors[1] = 0x07E0;
		bmi.bmiColors[2] = 0x001F;

		s->hbm = CreateDIBSection(NULL, (BITMAPINFO*)&bmi, DIB_RGB_COLORS, (void**)&s->pbDIB, NULL, 0);
		if (s->hbm == NULL) return NULL;
		s->hdc = CreateCompatibleDC(NULL);
		if (s->hdc == NULL)
		{
			DeleteObject(s->hbm); s->hbm = NULL; s->pbDIB = NULL;
			return NULL;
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
	return s->hdc;
}

extern "C" void VideoSurface_ReleaseDC(VideoSurface *s, HDC hdc)
{
	if (s == NULL) return;
	// commit any GDI writes back into the CPU surface buffer
	if (hdc != NULL && s->pbDIB != NULL && s->pbPixels != NULL)
	{
		INT32 y;
		INT32 iCopy = s->iWidth * 2;
		for (y = 0; y < s->iHeight; ++y)
			memcpy(s->pbPixels + (size_t)y * s->iPitch, s->pbDIB + (size_t)y * s->iDIBPitch, (size_t)iCopy);
	}
}

static void ClampRectToSurface(const VideoSurface *s, INT32 &x1, INT32 &y1, INT32 &x2, INT32 &y2)
{
	if (x1 < 0) x1 = 0;
	if (y1 < 0) y1 = 0;
	if (x2 > s->iWidth) x2 = s->iWidth;
	if (y2 > s->iHeight) y2 = s->iHeight;
}

extern "C" void VideoSurface_FillColor(VideoSurface *s, const RECT *pRect, UINT16 usColor)
{
	if (s == NULL || s->pbPixels == NULL || s->iWidth <= 0 || s->iHeight <= 0) return;
	if (pRect == NULL)
	{
		// NULL rect = заливка всей поверхности (семантика DirectDraw DDBLT_COLORFILL)
		FillRect16BPP((UINT16*)s->pbPixels, (UINT32)s->iPitch,
			0, 0, s->iWidth, s->iHeight, usColor);
		return;
	}
	INT32 x1 = pRect->left;
	INT32 y1 = pRect->top;
	INT32 x2 = pRect->right;
	INT32 y2 = pRect->bottom;
	ClampRectToSurface(s, x1, y1, x2, y2);
	if (x2 <= x1 || y2 <= y1) return;
	FillRect16BPP((UINT16*)s->pbPixels, (UINT32)s->iPitch,
		x1, y1, x2, y2, usColor);
}

extern "C" void VideoSurface_Blit(VideoSurface *pDest, const RECT *pDestRect, const VideoSurface *pSrc, const RECT *pSrcRect, UINT32 uiFlags, UINT16 usFillColor)
{
	if (pDest == NULL || pDest->pbPixels == NULL) return;
	UINT32 uiDestPitch = (UINT32)pDest->iPitch;
	UINT8 *pDestBuf = pDest->pbPixels;

	// COLORFILL: заливка прямоугольника цветом, источник не нужен
	if (uiFlags & VS_BLT_COLORFILL)
	{
		if (pDestRect != NULL)
		{
			INT32 x1 = pDestRect->left;
			INT32 y1 = pDestRect->top;
			INT32 x2 = pDestRect->right;
			INT32 y2 = pDestRect->bottom;
			ClampRectToSurface(pDest, x1, y1, x2, y2);
			if (x2 > x1 && y2 > y1)
				FillRect16BPP((UINT16*)pDestBuf, uiDestPitch,
					x1, y1, x2, y2, usFillColor);
		}
		return;
	}

	if (pSrc == NULL || pSrc->pbPixels == NULL || pSrcRect == NULL) return;
	UINT32 uiSrcPitch = (UINT32)pSrc->iPitch;
	UINT8 *pSrcBuf = pSrc->pbPixels;

	UINT32 uiSrcW = (UINT32)(pSrcRect->right - pSrcRect->left);
	UINT32 uiSrcH = (UINT32)(pSrcRect->bottom - pSrcRect->top);

	// MIRROR_Y: зеркалирование по вертикали
	if (uiFlags & VS_BLT_MIRROR_Y)
	{
		Blt16BPPTo16BPPMirror((UINT16*)pDestBuf, uiDestPitch, (UINT16*)pSrcBuf, uiSrcPitch,
			(pDestRect != NULL) ? pDestRect->left : 0, (pDestRect != NULL) ? pDestRect->top : 0,
			pSrcRect->left, pSrcRect->top, uiSrcW, uiSrcH);
		return;
	}

	// FAST 1:1 без colorkey
	if ((uiFlags & VS_BLT_FAST) && !(uiFlags & VS_BLT_USECOLORKEY))
	{
		Blt16BPPTo16BPP((UINT16*)pDestBuf, uiDestPitch, (UINT16*)pSrcBuf, uiSrcPitch,
			(pDestRect != NULL) ? pDestRect->left : 0, (pDestRect != NULL) ? pDestRect->top : 0,
			pSrcRect->left, pSrcRect->top, uiSrcW, uiSrcH);
		return;
	}

	// FAST 1:1 с colorkey
	if ((uiFlags & VS_BLT_FAST) && (uiFlags & VS_BLT_USECOLORKEY))
	{
		UINT16 usKey = pSrc->fHasColorKey ? pSrc->usColorKey : 0;
		Blt16BPPTo16BPPTrans((UINT16*)pDestBuf, uiDestPitch, (UINT16*)pSrcBuf, uiSrcPitch,
			(pDestRect != NULL) ? pDestRect->left : 0, (pDestRect != NULL) ? pDestRect->top : 0,
			pSrcRect->left, pSrcRect->top, uiSrcW, uiSrcH, usKey);
		return;
	}

	// SRCREGION/DESTREGION: dest rect задан; разный размер -> stretch
	if (pDestRect != NULL)
	{
		UINT32 uiDestW = (UINT32)(pDestRect->right - pDestRect->left);
		UINT32 uiDestH = (UINT32)(pDestRect->bottom - pDestRect->top);
		UINT16 usKey = (uiFlags & VS_BLT_USECOLORKEY) ? (pSrc->fHasColorKey ? pSrc->usColorKey : 0) : 0xFFFF;

		if ((uiSrcW != uiDestW) || (uiSrcH != uiDestH))
		{
			Blt16BPPTo16BPPStretch((UINT16*)pDestBuf, uiDestPitch, (UINT16*)pSrcBuf, uiSrcPitch,
				pDestRect->left, pDestRect->top, pSrcRect->left, pSrcRect->top,
				uiSrcW, uiSrcH, uiDestW, uiDestH, usKey);
		}
		else if (uiFlags & VS_BLT_USECOLORKEY)
		{
			Blt16BPPTo16BPPTrans((UINT16*)pDestBuf, uiDestPitch, (UINT16*)pSrcBuf, uiSrcPitch,
				pDestRect->left, pDestRect->top, pSrcRect->left, pSrcRect->top, uiSrcW, uiSrcH, usKey);
		}
		else
		{
			Blt16BPPTo16BPP((UINT16*)pDestBuf, uiDestPitch, (UINT16*)pSrcBuf, uiSrcPitch,
				pDestRect->left, pDestRect->top, pSrcRect->left, pSrcRect->top, uiSrcW, uiSrcH);
		}
	}
}

extern "C" void VideoSurface_BlitFast(VideoSurface *pDest, INT32 iX, INT32 iY, const VideoSurface *pSrc, const RECT *pSrcRect, UINT32 uiFlags)
{
	if (pDest == NULL || pSrc == NULL || pSrcRect == NULL) return;

	RECT DestRect;
	DestRect.left = iX;
	DestRect.top = iY;
	DestRect.right = iX + (pSrcRect->right - pSrcRect->left);
	DestRect.bottom = iY + (pSrcRect->bottom - pSrcRect->top);

	VideoSurface_Blit(pDest, &DestRect, pSrc, pSrcRect, uiFlags, 0);
}
