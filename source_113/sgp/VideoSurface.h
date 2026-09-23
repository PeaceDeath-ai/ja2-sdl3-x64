#ifndef __VIDEOSURFACE_H__
#define __VIDEOSURFACE_H__

#include "types.h"
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VideoSurface VideoSurface;
struct VideoSurface {
	INT32 iWidth;
	INT32 iHeight;
	INT32 iPitch;
	INT32 iBPP;
	BYTE *pbPixels;
	UINT16 usColorKey;
	BOOL fHasColorKey;
	HDC hdc;
	HBITMAP hbm;
	BYTE *pbDIB;
	INT32 iDIBPitch;
};

VideoSurface* VideoSurface_Create(INT32 width, INT32 height, INT32 bpp);
void VideoSurface_Destroy(VideoSurface *s);
BYTE* VideoSurface_Lock(VideoSurface *s);
void VideoSurface_Unlock(VideoSurface *s);
void VideoSurface_SetColorKey(VideoSurface *s, UINT16 usColorKey);
BOOL VideoSurface_GetColorKey(VideoSurface *s, UINT16 *pusColorKey);
HDC VideoSurface_GetDC(VideoSurface *s);
void VideoSurface_ReleaseDC(VideoSurface *s, HDC hdc);
void VideoSurface_FillColor(VideoSurface *s, const RECT *pRect, UINT16 usColor);
void VideoSurface_Blit(VideoSurface *pDest, const RECT *pDestRect, const VideoSurface *pSrc, const RECT *pSrcRect, UINT32 uiFlags, UINT16 usFillColor);
void VideoSurface_BlitFast(VideoSurface *pDest, INT32 iX, INT32 iY, const VideoSurface *pSrc, const RECT *pSrcRect, UINT32 uiFlags);

#ifdef __cplusplus
}
#endif

#endif // __VIDEOSURFACE_H__
