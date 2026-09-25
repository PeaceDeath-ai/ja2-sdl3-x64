	#include <stdio.h>
	#include "DEBUG.H"
		#include "video.h"													// JA2
	#include "himage.h"
	#include "vobject.h"
	#include "WCheck.h"
	#include "vobject.h"
	#include "vobject_blitters.h"
	#include "shading.h"
	#include "sgp_logger.h"

#include <map>
#include <algorithm>
#include <immintrin.h>
std::map<UINT32,ClipRectangle> g_SurfaceRectangle;

static UINT8 g_AlphaTimesValueCache[256][256];

static const unsigned short maxChar = 0xff;
unsigned short blendWithAlpha(unsigned int rgb565New, unsigned int rgb565Old, unsigned int alpha)
{
	unsigned int alphaC = alpha;

	unsigned int oldR = (rgb565Old >> 11) & 0x1f;
	unsigned int oldG = (rgb565Old >> 5) & 0x3f;
	unsigned int oldB = rgb565Old & 0x1f;
	unsigned int newR = (rgb565New >> 11) & 0x1f;
	unsigned int newG = (rgb565New >> 5) & 0x3f;
	unsigned int newB = rgb565New & 0x1f;

	// per-channel blend: out = (1 - a/255)*old + (a/255)*new, rounded to nearest
	unsigned int outR = ( (255u - alphaC) * oldR + alphaC * newR + 127u ) / 255u;
	unsigned int outG = ( (255u - alphaC) * oldG + alphaC * newG + 127u ) / 255u;
	unsigned int outB = ( (255u - alphaC) * oldB + alphaC * newB + 127u ) / 255u;

	return (unsigned short)( outB | (outG << 5) | (outR << 11) );
}

class InitAlphaTimesValueCache
{
public:
	InitAlphaTimesValueCache()
	{
		for(unsigned int alpha = 0; alpha < 256; alpha++)
		{
			for(unsigned int val = 0; val < 256; val++)
			{
				// it can't get any simpler than that
				g_AlphaTimesValueCache[alpha][val] = (UINT8)( ((double)alpha/255.0) * val );
			}
		}
	}
};

static InitAlphaTimesValueCache s_InitAlphaCache;

// Flags for the generic ETRLE cores below
#define VOBF_USE_Z        0x0001u   // Z-buffer test enabled
#define VOBF_ZWRITE       0x0002u   // write usZValue into Z on passing pixels
#define VOBF_Z_STRICT     0x0004u   // Z test 'destZ < usZValue', else 'destZ <= usZValue'
#define VOBF_SHADOW       0x0008u   // source index 254 = shadow (ShadeTable[dest])
#define VOBF_IGNORE_SHADOW 0x0010u  // shadow pixels are skipped
#define VOBF_ALPHA        0x0020u   // parallel alpha stream (1 byte per source byte)
#define VOBF_TRANSLUCENT  0x0040u   // 50/50 blend with dest via guiTranslucentMask
#define VOBF_OBSCURED     0x0080u   // when Z-test fails: draw with 2x1 checker mask instead
#define VOBF_COLOR_FAIL   0x0100u   // when Z-test fails: write usColor instead
#define VOBF_PIXELATE     0x0200u   // 2x1 checker mask applied before the Z test
#define VOBF_CLIP         0x0400u   // use the clipped machine (TopSkip/LeftSkip/RightSkip)
#define VOBF_OBSCURED_ZWRITE 0x0800u // TransZPixelateObscured quirk: on Z-fail parity match write Z only on even line-flag rows
#define VOBF_SHADE_ALL    0x1000u   // every passing pixel is darkened: dest = ShadeTable[dest] (ShadowZ family; source palette unused)
#define VOBF_BLEND127     0x2000u   // passing non-shadow pixels are blended with the constant 0x7F (TransShadowZNBObscuredTest)
#define VOBF_ALPHA_TOPHEAD 0x4000u  // clip TopSkip: advance alpha +1 per source control byte (incl. EOL/transparent headers)
#define VOBF_ALPHA_LEFTHEAD 0x8000u // clip LeftSkip: advance alpha +1 per source control byte

// 2x1 checker-mask helper. A pixel at x==(dest byte offset/2) is drawn when:
//   (uiLineFlag & 1) == (x & 1)          -- row parity
// Dest is a byte pointer into a 16bpp buffer, so pixel parity is ((addr >> 1) & 1).
static inline UINT32 vobParityOK(UINT32 uiLineFlag, const UINT8 *pDest)
{
	UINT32 u = ( (UINT32)( ( (size_t)pDest ) >> 1 ) ) & 1u;
	return ( ( uiLineFlag ^ u ) == 0u );
}

// Blit ONE pixel (8bpp: palette lookup; 16bpp: direct word), honoring the flag set.
// Advances all four pointers; the caller owns line/run bookkeeping.
static inline void vobBlitPixel(
	UINT8 *&pSrc, UINT8 *&pDest, UINT8 *&pZ, UINT8 *&pAlpha,
	const UINT16 *pPal, UINT32 uiLineFlag, UINT16 usZValue, UINT16 usColor,
	UINT32 uFlags, INT32 iBPP)
{
	const UINT16 zCur         = ( uFlags & VOBF_USE_Z ) ? *(UINT16*)pZ : 0;
	const UINT16 src16        = ( iBPP == 2 ) ? *(UINT16*)pSrc : pPal[*pSrc];
	const BOOLEAN fShadowPix  = ( uFlags & VOBF_SHADOW ) && ( iBPP == 1 ) && ( *pSrc == 254 );
	      BOOLEAN fDraw       = TRUE;

	if ( uFlags & VOBF_PIXELATE )
	{
		if ( !vobParityOK( uiLineFlag, pDest ) ) fDraw = FALSE;
	}

	if ( fDraw && ( uFlags & VOBF_USE_Z ) )
	{
		// shadow pixels always require the strict test, even in non-strict blitters
		const BOOLEAN fStrict = ( fShadowPix || ( uFlags & VOBF_Z_STRICT ) ) ? TRUE : FALSE;
		const BOOLEAN fPass   = fStrict ? ( zCur < usZValue ) : ( zCur <= usZValue );
		if ( !fPass )
		{
			fDraw = FALSE;
			if ( uFlags & VOBF_COLOR_FAIL ) { *(UINT16*)pDest = usColor; }
			else if ( uFlags & VOBF_OBSCURED )
			{
				// shadow pixels are skipped outright on the Z-fail path
				if ( !fShadowPix && vobParityOK( uiLineFlag, pDest ) )
				{
					// TransZPixelateObscured quirk: Z is written only on even line-flag rows
					if ( ( uFlags & VOBF_OBSCURED_ZWRITE ) && !( uiLineFlag & 1u ) ) *(UINT16*)pZ = usZValue;

					// the fail-parity draw uses the same blend semantics as the pass draw
					if ( uFlags & VOBF_ALPHA )
						*(UINT16*)pDest = blendWithAlpha( src16, *(UINT16*)pDest, *pAlpha );
					else if ( uFlags & VOBF_BLEND127 )
						*(UINT16*)pDest = blendWithAlpha( src16, *(UINT16*)pDest, 0x7F );
					else if ( uFlags & VOBF_TRANSLUCENT )
						*(UINT16*)pDest = (UINT16)( ( ( src16 >> 1 ) & guiTranslucentMask ) + ( ( *(UINT16*)pDest >> 1 ) & guiTranslucentMask ) );
					else
						*(UINT16*)pDest = src16;
				}
			}
		}
	}

	if ( fDraw )
	{
		if ( uFlags & VOBF_ZWRITE ) *(UINT16*)pZ = usZValue;

		if ( uFlags & VOBF_SHADE_ALL )
		{
			// ShadowZ family: every passing pixel is shaded regardless of its source value
			*(UINT16*)pDest = ShadeTable[ *(UINT16*)pDest ];
		}
		else if ( fShadowPix )
		{
			if ( !( uFlags & VOBF_IGNORE_SHADOW ) )
				*(UINT16*)pDest = ShadeTable[ *(UINT16*)pDest ];
		}
		else if ( uFlags & VOBF_ALPHA )
		{
			*(UINT16*)pDest = blendWithAlpha( src16, *(UINT16*)pDest, *pAlpha );
		}
		else if ( uFlags & VOBF_BLEND127 )
		{
			*(UINT16*)pDest = blendWithAlpha( src16, *(UINT16*)pDest, 0x7F );
		}
		else if ( uFlags & VOBF_TRANSLUCENT )
		{
			*(UINT16*)pDest = (UINT16)( ( ( src16 >> 1 ) & guiTranslucentMask ) + ( ( *(UINT16*)pDest >> 1 ) & guiTranslucentMask ) );
		}
		else
		{
			*(UINT16*)pDest = src16;
		}
	}

	pSrc += iBPP;
	if ( uFlags & VOBF_ALPHA ) pAlpha++;
	pDest += 2;
	if ( uFlags & VOBF_USE_Z ) pZ += 2;
}

/****************************************************************************************
 * Generic ETRLE -> 16bpp blitter core, byte-exact port of the original x86 walkers.
 *
 * ETRLE src stream: 0x00 = end of line; b&0x80 = transparent run (len b&0x7F,
 * no data); anything else = non-transparent run of b pixels (b data bytes).
 * iBPP == 1  -> data bytes are 8bpp palette indices (pPal used)
 * iBPP == 2  -> data bytes are raw 16-bit pixels (pPal ignored)
 *
 * Clip machine (VOBF_CLIP): consumes iTopSkip full lines, then per line skips
 * iLeftSkip pixels (LeftSkipLoop), blits exactly iBlitLength pixels against
 * LSCount/Unblitted, then skips to the EOL marker (RightSkipLoop). Non-clip:
 * each of iBlitHeight lines is walked with dispatch/transparent/EOL only,
 * iBlitLength == full line width and iLeftSkip/iTopSkip == 0.
 *
 * Z/dest advance 2 bytes per pixel, src/alpha 1 (data) byte per pixel; alpha is
 * byte-synced with the SRC control stream except inside the clip top/left skip
 * loops where, by default, it advances by DATA bytes only (original quirk of
 * TransShadowZClipAlpha). VOBF_ALPHA_TOPHEAD/LEFTHEAD add one alpha byte per
 * control byte in the clip TopSkip/LeftSkip loops (original TransShadowClipAlpha,
 * TransShadowZNBClipAlpha, TransShadowZNBObscuredClipAlpha behavior).
 ****************************************************************************************/
static void vblitETRLE(
	UINT8 *pSrc, UINT8 *pDest, UINT8 *pZ, UINT8 *pAlpha, UINT16 *pPal,
	INT32 iTopSkip, INT32 iLeftSkip, INT32 iBlitLength, INT32 iBlitHeight, INT32 iLineSkip,
	UINT16 usZValue, UINT16 usColor, UINT32 uiLineFlag,
	UINT32 uFlags, INT32 iBPP)
{
	UINT32 lFlag = uiLineFlag;
	INT32  iLine, iLines = iBlitHeight;
	UINT8  ctl;

	if ( iLines <= 0 ) return;

	// Safety: 8bpp blitters need a palette; NULL means shade tables not yet built
	if ( iBPP == 1 && pPal == NULL ) return;

	if ( uFlags & VOBF_CLIP )
	{
		// ------------------------------------------------ TopSkipLoop
		for ( iLine = 0; iLine < iTopSkip; iLine++ )
		{
			for (;;)
			{
				ctl = *pSrc++;
				if ( ( uFlags & VOBF_ALPHA ) && ( uFlags & VOBF_ALPHA_TOPHEAD ) ) pAlpha++;
				if ( ctl == 0x00 ) break;
				if ( ctl & 0x80 ) continue;
				pSrc += (INT32)ctl * iBPP;
				if ( uFlags & VOBF_ALPHA ) pAlpha += ctl;
			}
		}

		// ------------------------------------------------ per-line blit
		for ( iLine = 0; iLine < iLines; iLine++ )
		{
			INT32 lscount;
			INT32 unblitted = 0;
			INT32 left      = iLeftSkip;

			if ( left > 0 )
			{
				// ------------------------------------------------ LeftSkipLoop
				for (;;)
				{
					ctl = *pSrc++;
					if ( ( uFlags & VOBF_ALPHA ) && ( uFlags & VOBF_ALPHA_LEFTHEAD ) ) pAlpha++;
					if ( ctl & 0x80 )
					{
						const INT32 n = (INT32)( ctl & 0x7F );
						if ( n == left ) { left = 0; }
						else if ( n < left ) { left -= n; continue; }
						else
						{
							// partial transparent run crossing into the blit zone
							INT32 run = n - left; left = 0;
							lscount = iBlitLength; unblitted = 0;
							if ( run > lscount ) run = lscount;
							lscount -= run;
							pDest += run * 2;
							if ( uFlags & VOBF_USE_Z ) pZ += run * 2;
							goto BlitDispatch;
						}
					}
					else if ( ctl == 0x00 )
					{
						left = 0;
						break;
					}
					else
					{
						const INT32 r = (INT32)ctl;
						if ( r == left )
						{
							pSrc += r * iBPP;
							if ( uFlags & VOBF_ALPHA ) pAlpha += r;
							left = 0;
						}
						else if ( r < left )
						{
							pSrc += r * iBPP;
							if ( uFlags & VOBF_ALPHA ) pAlpha += r;
							left -= r;
							continue;
						}
						else
						{
							// partial non-transparent run crossing into the blit zone:
							// skip `left` data pixels first, then blit the rest
							const INT32 skip = left; left = 0;
							pSrc += skip * iBPP;
							if ( uFlags & VOBF_ALPHA ) pAlpha += skip;
							INT32 run = r - skip;
							lscount = iBlitLength; unblitted = 0;
							if ( run > lscount ) { unblitted = run - lscount; run = lscount; }
							lscount -= run;
							while ( run-- > 0 ) vobBlitPixel( pSrc, pDest, pZ, pAlpha, pPal, lFlag, usZValue, usColor, uFlags, iBPP );
							pSrc += unblitted * iBPP;
							if ( uFlags & VOBF_ALPHA ) pAlpha += unblitted;
							unblitted = 0;
							goto BlitDispatch;
						}
					}
				}
			}

			lscount = iBlitLength;

			// ------------------------------------------------ BlitDispatch
BlitDispatch:
			while ( lscount > 0 )
			{
				ctl = *pSrc++;
				if ( uFlags & VOBF_ALPHA ) pAlpha++;       // +1 per header byte

				if ( ctl & 0x80 )
				{
					INT32 n = (INT32)( ctl & 0x7F );       // BlitTransparent
					if ( n > lscount ) n = lscount;
					lscount -= n;
					pDest += n * 2;
					if ( uFlags & VOBF_USE_Z ) pZ += n * 2;
					continue;
				}
				if ( ctl == 0x00 )
				{
					pDest += lscount * 2;                  // defensive: EOL before BlitLength
					if ( uFlags & VOBF_USE_Z ) pZ += lscount * 2;
					lscount = 0;
					break;
				}

				{                                          // BlitNonTransLoop
					INT32 run = (INT32)ctl;
					if ( run > lscount ) { unblitted = run - lscount; run = lscount; }
					lscount -= run;
					while ( run-- > 0 ) vobBlitPixel( pSrc, pDest, pZ, pAlpha, pPal, lFlag, usZValue, usColor, uFlags, iBPP );
					pSrc += unblitted * iBPP;
					if ( uFlags & VOBF_ALPHA ) pAlpha += unblitted;
					unblitted = 0;
				}
			}

			// ------------------------------------------------ RightSkipLoop
			if ( uFlags & VOBF_ALPHA )
			{
				for (;;)                                   // byte-scan (original alpha quirk)
				{
					ctl = *pSrc++;
					pAlpha++;
					if ( ctl == 0x00 ) break;
				}
			}
			else
			{
				for (;;)                                   // run-aware skip
				{
					ctl = *pSrc++;
					if ( ctl & 0x80 ) continue;            // transparent header: no data
					if ( ctl == 0x00 ) break;              // EOL
					pSrc += (INT32)ctl * iBPP;
				}
			}

			pDest += iLineSkip;
			if ( uFlags & VOBF_USE_Z ) pZ += iLineSkip;
			if ( uFlags & ( VOBF_PIXELATE | VOBF_OBSCURED ) ) lFlag ^= 1u;
		}
	}
	else
	{
		// ------------------------------------------------ plain line machine
		for ( iLine = 0; iLine < iLines; iLine++ )
		{
			for (;;)
			{
				ctl = *pSrc++;
				if ( uFlags & VOBF_ALPHA ) pAlpha++;       // +1 per control byte (incl. EOL)

				if ( ctl & 0x80 )
				{
					const INT32 n = (INT32)( ctl & 0x7F ); // BlitTransparent
					pDest += n * 2;
					if ( uFlags & VOBF_USE_Z ) pZ += n * 2;
					continue;
				}
				if ( ctl == 0x00 ) break;                  // BlitDoneLine

				while ( ctl-- > 0 ) vobBlitPixel( pSrc, pDest, pZ, pAlpha, pPal, lFlag, usZValue, usColor, uFlags, iBPP );
			}

			pDest += iLineSkip;
			if ( uFlags & VOBF_USE_Z ) pZ += iLineSkip;
			if ( uFlags & ( VOBF_PIXELATE | VOBF_OBSCURED ) ) lFlag ^= 1u;
		}
	}
}


BOOLEAN Blt32BPPTo16BPPTrans(UINT16 *pDest, UINT32 uiDestPitch, UINT32 *pSrc, UINT32 uiSrcPitch, INT32 iDestXPos, INT32 iDestYPos, INT32 iSrcXPos, INT32 iSrcYPos, UINT32 uiWidth, UINT32 uiHeight)
{
	UINT32 *pSrcPtr;
	UINT16 *pDestPtr;
	UINT32 uiLineSkipDest, uiLineSkipSrc;

	Assert(pDest!=NULL);
	Assert(pSrc!=NULL);

	pSrcPtr			= (UINT32 *)((UINT8 *)pSrc+(iSrcYPos*uiSrcPitch)+(iSrcXPos*4));
	uiLineSkipSrc	= uiSrcPitch-(uiWidth*4);

	pDestPtr		= (UINT16 *)((UINT8 *)pDest+(iDestYPos*uiDestPitch)+(iDestXPos*2));
	uiLineSkipDest	= uiDestPitch-(uiWidth*2);

	UINT8 alpha, dst_channel, src_channel;
	UINT8 red, green, blue;
	do
	{
		UINT32 w = uiWidth;
		do
		{
			// a
			alpha = (UINT8)((0xFF000000 & *pSrcPtr) >> 24);
			//alpha = 255;
			if(alpha > 0)
			{
				// r
				dst_channel = (UINT8)((0x1F & *pDestPtr) << 3);
				src_channel = (UINT8)((0xFF & *pSrcPtr) );
				red = (UINT8)( g_AlphaTimesValueCache[255-alpha][dst_channel] + g_AlphaTimesValueCache[alpha][src_channel] );
				//red = (UINT8)( g_AlphaTimesValueCache[alpha][src_channel] );

				// g
				dst_channel = (UINT8)((0x7E0 & *pDestPtr) >> 3);
				src_channel = (UINT8)((0xFF00 & *pSrcPtr) >> 8);
				green = (UINT8)( g_AlphaTimesValueCache[255-alpha][dst_channel] + g_AlphaTimesValueCache[alpha][src_channel] );
				//green = (UINT8)( g_AlphaTimesValueCache[alpha][src_channel] );

				// b
				dst_channel = (UINT8)((0xF800 & *pDestPtr) >> 8);
				src_channel = (UINT8)((0xFF0000 & *pSrcPtr) >> 16);
				blue = (UINT8)( g_AlphaTimesValueCache[255-alpha][dst_channel] + g_AlphaTimesValueCache[alpha][src_channel] );
				//blue = (UINT8)( g_AlphaTimesValueCache[alpha][src_channel] );


				UINT32 newcolor = FROMRGB(red,green,blue);
				*pDestPtr = Get16BPPColor(newcolor);
			}
			pSrcPtr++;
			pDestPtr++;
		}
		while (--w != 0);
		pSrcPtr  = (UINT32*)((UINT8*)pSrcPtr  + uiLineSkipSrc);
		pDestPtr = (UINT16*)((UINT8*)pDestPtr + uiLineSkipDest);
	}
	while (--uiHeight != 0);

	return ( TRUE );
}

BOOLEAN Blt32BPPTo16BPPTransShadow(UINT16 *pDst, UINT32 uiDstPitch, UINT32 *pSrc, UINT32 uiSrcPitch, INT32 iDstXPos, INT32 iDstYPos, INT32 iSrcXPos, INT32 iSrcYPos, UINT32 uiWidth, UINT32 uiHeight)
{
	UINT32 *pSrcPtr;
	UINT16 *pDstPtr;
	UINT32 uiLineSkipDst, uiLineSkipSrc;

	Assert(pDst!=NULL);
	Assert(pSrc!=NULL);

	pSrcPtr			= (UINT32*)((UINT8*)pSrc + (iSrcYPos * uiSrcPitch) + (iSrcXPos * 4));
	uiLineSkipSrc	= uiSrcPitch-(uiWidth*4);

	pDstPtr			= (UINT16*)((UINT8*)pDst + (iDstYPos * uiDstPitch) + (iDstXPos * 2));
	uiLineSkipDst	= uiDstPitch-(uiWidth*2);

	UINT8 alpha, dst_channel, src_channel;
	UINT8 red, green, blue;
	UINT16 tmpVal;
	UINT32 newcolor;
	do
	{
		UINT32 w = uiWidth;
		do
		{
			// a
			alpha = (UINT8)((0xFF000000 & *pSrcPtr) >> 24);
			//alpha = 255;
			if(alpha > 0)
			{
				// the darker shade
				tmpVal = ShadeTable[*pDstPtr];

				// r
				dst_channel = (UINT8)((0x1F & *pDstPtr) << 3);
				//src_channel = (UINT8)((0xFF & tmpVal) );
				src_channel = (UINT8)((0x1F & tmpVal) << 3);
				red = (UINT8)( g_AlphaTimesValueCache[255-alpha][dst_channel] + g_AlphaTimesValueCache[alpha][src_channel] );

				// g
				dst_channel = (UINT8)((0x7E0  & *pDstPtr) >> 3);
				//src_channel = (UINT8)((0xFF00 & tmpVal) >> 8);
				src_channel = (UINT8)((0x7E0 & tmpVal) >> 3);
				green = (UINT8)( g_AlphaTimesValueCache[255-alpha][dst_channel] + g_AlphaTimesValueCache[alpha][src_channel] );

				// b
				dst_channel = (UINT8)((0xF800   & *pDstPtr) >> 8);
				//src_channel = (UINT8)((0xFF0000 & tmpVal) >> 16);
				src_channel = (UINT8)((0xF800 & tmpVal) >> 8);
				blue = (UINT8)( g_AlphaTimesValueCache[255-alpha][dst_channel] + g_AlphaTimesValueCache[alpha][src_channel] );


				newcolor = FROMRGB(red,green,blue);
				*pDstPtr = Get16BPPColor(newcolor);
			}
			pSrcPtr++;
			pDstPtr++;
		}
		while (--w != 0);
		pSrcPtr = (UINT32*)((UINT8*)pSrcPtr + uiLineSkipSrc);
		pDstPtr = (UINT16*)((UINT8*)pDstPtr + uiLineSkipDst);
	}
	while (--uiHeight != 0);

	return ( TRUE );
}


/*	Here are bliting functions. If you dont know what kind of functions they are so :
 *	correct me if im wrong they copy array of bits from src image to dest image
 *	maby we can get ride this includes above? we dont need theme here i thinks so
 *	any questions? joker
 */

/*	ClipingRect was declared here with static initializer
 *	We need to change that and initialize it in run-time
 *	any questions? joker
 */

SGPRect	ClippingRect;

UINT32	guiTranslucentMask=0x3def; //0x7bef;		// mask for halving 5,6,5

// GLOBALS for pre-calculating skip values
INT32		gLeftSkip, gRightSkip, gTopSkip, gBottomSkip;
BOOLEAN	gfUsePreCalcSkips = FALSE;


//*Experimental**********************************************************************

/**********************************************************************************************
 Blt16BPPDataTo16BPPBufferTransZClip

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt16BPPDataTo16BPPBufferTransZClip( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion)
{
UINT32		uiOffset;
UINT32	usHeight, usWidth;
UINT8		*SrcPtr, *DestPtr, *ZPtr;
UINT32		LineSkip;
ETRLEObject *pTrav;
INT32		iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
INT32		ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, NULL, TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z | VOBF_ZWRITE | VOBF_CLIP, 2 );

	return(TRUE);

}

/**********************************************************************************************
 Blt16BPPDataTo16BPPBufferTransparentClip

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt16BPPDataTo16BPPBufferTransparentClip( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion)
{
//UINT16		*p16BPPPalette;
//UINT32		uiOffset;
UINT32	usHeight, usWidth;
UINT8		*SrcPtr, *DestPtr;
UINT32		LineSkip;
//ETRLEObject *pTrav;
INT32		iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
INT32		ClipX1, ClipY1, ClipX2, ClipY2;
SixteenBPPObjectInfo *	p16BPPObject;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	p16BPPObject=&(hSrcVObject->p16BPPObject[usIndex]);

	// Get Offsets from Index into structure
	usHeight				= p16BPPObject->usHeight;
	usWidth					= p16BPPObject->usWidth;

	// Add to start position of dest buffer
	iTempX = iX + p16BPPObject->sOffsetX;
	iTempY = iY + p16BPPObject->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	if ( gfUsePreCalcSkips )
	{
		LeftSkip= gLeftSkip;
		RightSkip= gRightSkip;
		TopSkip= gTopSkip;
		BottomSkip= gBottomSkip;
		gfUsePreCalcSkips = FALSE;

	}
	else
	{
		// Calculate rows hanging off each side of the screen
		LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
		RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
		TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
		BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);
	}

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)p16BPPObject->p16BPPData;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	vblitETRLE( SrcPtr, DestPtr, NULL, NULL, NULL, TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, 0, 0, 0, VOBF_CLIP, 2 );

	return(TRUE);

}

/***********************************************************************************/

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransZNBClipTranslucent

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	NOT updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination.

	Blits every second pixel ("Translucents").

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransZNBClipTranslucent( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion)
{

UINT32 uiOffset, uiLineFlag;
UINT32	usHeight, usWidth;
UINT8	*SrcPtr, *DestPtr, *ZPtr;
UINT32 LineSkip;
ETRLEObject *pTrav;
INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));
	uiLineFlag=(iTempY&1);

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z|VOBF_TRANSLUCENT|VOBF_CLIP, 1 );



















































































































































































	return(TRUE);

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransZTranslucent

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination.

	Blits every second pixel ("Translucents").

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransZTranslucent( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex )
{
UINT32 usHeight, usWidth, uiOffset, LineSkip;
INT32	iTempX, iTempY;

UINT8	*SrcPtr, *DestPtr, *ZPtr;
UINT32 uiLineFlag;
ETRLEObject *pTrav;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));
	uiLineFlag=(iTempY&1);

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), 0, 0, usWidth, usHeight, LineSkip, usZValue, 0, uiLineFlag, VOBF_USE_Z|VOBF_ZWRITE|VOBF_TRANSLUCENT, 1 );










































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransZClipTranslucent

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination.

	Blits every second pixel ("Translucents").

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransZClipTranslucent( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion)
{

UINT32 uiOffset, uiLineFlag;
UINT32	usHeight, usWidth;
UINT8	*SrcPtr, *DestPtr, *ZPtr;
UINT32 LineSkip;
ETRLEObject *pTrav;
INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));
	uiLineFlag=(iTempY&1);

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z|VOBF_ZWRITE|VOBF_TRANSLUCENT|VOBF_CLIP, 1 );






















































































































































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransZNBTranslucent

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	NOT updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination.

	Blits every second pixel ("Translucents").

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransZNBTranslucent( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex )
{
UINT32 usHeight, usWidth, uiOffset, LineSkip;
INT32	iTempX, iTempY;

UINT8	*SrcPtr, *DestPtr, *ZPtr;
UINT32 uiLineFlag;
ETRLEObject *pTrav;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));
	uiLineFlag=(iTempY&1);

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), 0, 0, usWidth, usHeight, LineSkip, usZValue, 0, uiLineFlag, VOBF_USE_Z|VOBF_TRANSLUCENT, 1 );







































































	return(TRUE);

}





/**********************************************************************************************
 InitZBuffer

	Allocates and initializes a Z buffer for use with the Z buffer blitters. Doesn't really do
	much except allocate a chunk of memory, and zero it.

**********************************************************************************************/
UINT16 *InitZBuffer(UINT32 uiPitch, UINT32 uiHeight)
{
UINT16 *pBuffer;
	/*
	*	ClippingRect was declared first with SCREEN_WIDTH and HEIGHT but now they are not
	*	constant so i will initialize it here
	*	any questions? joker
	*/


	ClippingRect.iLeft		= 0;
	ClippingRect.iTop		= 0;
	ClippingRect.iRight		= SCREEN_WIDTH;
	ClippingRect.iBottom	= SCREEN_HEIGHT;

	if((pBuffer = (UINT16 *) MemAlloc(uiPitch*uiHeight))==NULL)
		return(NULL);
	BYTE* data = (BYTE*)pBuffer;
	SurfaceData::SetApplicationData(data);
	g_SurfaceRectangle[SurfaceData::GetSurfaceID(data)].SetRect(ClippingRect);

	memset(pBuffer, 0, (uiPitch*uiHeight));
	return(pBuffer);
}

/**********************************************************************************************
 ShutdownZBuffer

	Frees up the memory allocated for the Z buffer.

**********************************************************************************************/
BOOLEAN ShutdownZBuffer(UINT16 *pBuffer)
{
	SurfaceData::ReleaseApplicationData((BYTE*)pBuffer);
	MemFree(pBuffer);
	return(TRUE);
}


BOOLEAN BlitZRect(UINT16 *pZBuffer, UINT32 uiPitch, INT16 sLeft, INT16 sTop, INT16 sRight, INT16 sBottom, UINT16 usZValue)
{
INT16 sLeftClip, sTopClip, sRightClip, sBottomClip;
UINT8 *pZPtr;
UINT32 uiLineSkip, usWidth, usHeight;

	sLeftClip=__max(ClippingRect.iLeft, sLeft);
	sRightClip=__min(ClippingRect.iRight, sRight);
	sTopClip=__max(ClippingRect.iTop, sTop);
	sBottomClip=__min(ClippingRect.iBottom, sBottom);

	usHeight=sBottomClip-sTopClip;
	usWidth=sRightClip-sLeftClip;
	pZPtr=(UINT8 *)pZBuffer+(sTopClip*uiPitch)+(sLeftClip*2);
	uiLineSkip=(uiPitch-(usWidth*2));

	if((usHeight==0) || (usWidth==0))
		return(FALSE);

	// fill the clipped Z rectangle with usZValue (rep stosw port)
	{
		UINT16 *p = (UINT16 *)pZPtr;
		UINT32 w = usWidth;
		UINT32 h = usHeight;
		UINT32 lineWords = uiLineSkip / 2;
		while ( h-- > 0 )
		{
			for ( UINT32 i = 0; i < w; i++ ) *p++ = usZValue;
			p += lineWords;
		}
	}

	return(TRUE);
}




//*****************************************************************************
//** 16 Bit Blitters
//**
//*****************************************************************************

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferMonoShadowClip

	Uses a bitmap an 8BPP template for blitting. Anywhere a 1 appears in the bitmap, a shadow
	is blitted to the destination (a black pixel). Any other value above zero is considered a
	forground color, and zero is background. If the parameter for the background color is zero,
	transparency is used for the background.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferMonoShadowClip( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion, UINT16 usForeground, UINT16 usBackground, UINT16 usShadow )
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	// ETRLE walker with clipping; mono-shadow coloring:
	//   src==1 -> usShadow (if nonzero), src!=0 -> usForeground, src==0 -> usBackground (if nonzero)
	INT32 LSCount = 0;
	INT32 Unblitted = 0;

	// TopSkipLoop: skip TopSkip full lines
	for (INT32 iTop = 0; iTop < TopSkip; iTop++)
	{
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80) continue;      // transparent run: no data bytes
			if (ctl == 0x00) break;        // end of line
			SrcPtr += ctl;                 // opaque run: skip data bytes
		}
	}

	// per-line blit
	for (INT32 iLine = 0; iLine < BlitHeight; iLine++)
	{
		INT32 left = LeftSkip;
		Unblitted = 0;
		LSCount = 0;

		if (left > 0)
		{
			// LeftSkipLoop: consume LeftSkip pixels of the line
			for (;;)
			{
				UINT8 ctl = *SrcPtr++;
				if (ctl & 0x80)
				{
					INT32 n = (INT32)(ctl & 0x7F);
					if (n == left) { left = 0; break; }          // je BlitLineSetup
					if (n < left) { left -= n; continue; }       // jb LSTrans1
					n -= left; left = 0;                          // partial transparent run
					LSCount = BlitLength; Unblitted = 0;
					if (n > LSCount) n = LSCount;
					LSCount -= n;
					if (usBackground != 0)
					{
						while (n-- > 0) { *(UINT16 *)DestPtr = usBackground; DestPtr += 2; }
					}
					else DestPtr += n * 2;
					goto BlitDispatch;
				}
				if (ctl == 0x00) { left = 0; break; }            // EOL (defensive)
				{
					INT32 r = (INT32)ctl;
					if (r == left) { SrcPtr += r; left = 0; break; }   // je LSSkip2
					if (r < left) { SrcPtr += r; left -= r; continue; } // jb LSSkip1
					// partial opaque run crossing into the blit zone
					INT32 skip = left; left = 0;
					SrcPtr += skip;
					INT32 run = r - skip;
					LSCount = BlitLength; Unblitted = 0;
					if (run > LSCount) { Unblitted = run - LSCount; run = LSCount; }
					LSCount -= run;
					while (run-- > 0)
					{
						UINT8 pix = *SrcPtr++;
						if (pix == 1) { if (usShadow != 0) *(UINT16 *)DestPtr = usShadow; }
						else if (pix != 0) *(UINT16 *)DestPtr = usForeground;
						else if (usBackground != 0) *(UINT16 *)DestPtr = usBackground;
						DestPtr += 2;
					}
					SrcPtr += Unblitted;
					Unblitted = 0;
					goto BlitDispatch;
				}
			}
		}

		LSCount = BlitLength;              // BlitLineSetup

BlitDispatch:
		while (LSCount > 0)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80)
			{
				INT32 n = (INT32)(ctl & 0x7F);   // BlitTransparent
				if (n > LSCount) n = LSCount;
				LSCount -= n;
				if (usBackground != 0)
				{
					while (n-- > 0) { *(UINT16 *)DestPtr = usBackground; DestPtr += 2; }
				}
				else DestPtr += n * 2;
				continue;
			}
			if (ctl == 0x00)                 // EOL before BlitLength pixels
			{
				DestPtr += LSCount * 2;
				LSCount = 0;
				break;
			}
			{                                // BlitNonTransLoop
				INT32 run = (INT32)ctl;
				if (run > LSCount) { Unblitted = run - LSCount; run = LSCount; }
				LSCount -= run;
				while (run-- > 0)
				{
					UINT8 pix = *SrcPtr++;
					if (pix == 1) { if (usShadow != 0) *(UINT16 *)DestPtr = usShadow; }
					else if (pix != 0) *(UINT16 *)DestPtr = usForeground;
					else if (usBackground != 0) *(UINT16 *)DestPtr = usBackground;
					DestPtr += 2;
				}
				SrcPtr += Unblitted;
				Unblitted = 0;
			}
		}

		// RightSkipLoop: skip to end-of-line marker
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl == 0x00) break;
		}

		if (iLine + 1 < BlitHeight) DestPtr += LineSkip;
	}

	return(TRUE);

}



extern void WriteMessageToFile( const STR16 pString );

/**********************************************************************************************
	Blt16BPPTo16BPP

	Copies a rect of 16 bit data from a video buffer to a buffer position of the brush
	in the data area, for later blitting. Used to copy background information for mercs
	etc. to their unblit buffer, for later reblitting. Does NOT clip.

**********************************************************************************************/
BOOLEAN Blt16BPPTo16BPP(UINT16 *pDest, UINT32 uiDestPitch, UINT16 *pSrc, UINT32 uiSrcPitch, INT32 iDestXPos, INT32 iDestYPos, INT32 iSrcXPos, INT32 iSrcYPos, UINT32 uiWidth, UINT32 uiHeight)
{
UINT16 *pSrcPtr, *pDestPtr;

	if (uiWidth == 0 || uiHeight == 0)
	{
		return TRUE;
	}

	Assert(pDest!=NULL);
	Assert(pSrc!=NULL);

	try
	{
		UINT32 surfID = SurfaceData::GetSurfaceID((BYTE*)pDest);
		ClipRectangle::ClipType ct;
		if( (ct=g_SurfaceRectangle[surfID].Clip(iDestXPos, iDestYPos,uiWidth, uiHeight)) != ClipRectangle::NoClip )
		{
#if _DEBUG
			WriteMessageToFile(L"Trying to render to outside of destination surface");
#endif
			if(ct == ClipRectangle::FullClip)
			{
				return false;
			}
		}
		surfID = SurfaceData::GetSurfaceID((BYTE*)pSrc);
		if( surfID && (ct=g_SurfaceRectangle[surfID].Clip(iSrcXPos, iSrcYPos,uiWidth, uiHeight)) != ClipRectangle::NoClip )
		{
#if _DEBUG
			WriteMessageToFile(L"Trying to render from outside of surface surface");
#endif
			if(ct == ClipRectangle::FullClip)
			{
				return false;
			}
		}
	}
	catch(std::exception& ex)
	{
		SGP_ERROR(ex.what());
		return false;
	}

	pSrcPtr=(UINT16 *)((UINT8 *)pSrc+(iSrcYPos*uiSrcPitch)+(iSrcXPos*2));
	pDestPtr=(UINT16 *)((UINT8 *)pDest+(iDestYPos*uiDestPitch)+(iDestXPos*2));

	for (UINT32 i = 0; i < uiHeight; i++)
	{
		memcpy(pDestPtr, pSrcPtr, uiWidth * 2);
		pDestPtr = (UINT16 *)((UINT8 *)pDestPtr + uiDestPitch);
		pSrcPtr  = (UINT16 *)((UINT8 *)pSrcPtr  + uiSrcPitch);
	}

	return(TRUE);
}

/**********************************************************************************************
	Blt16BPPTo16BPPTrans

	Copies a rect of 16 bit data from a video buffer to a buffer position of the brush
	in the data area, for later blitting. Used to copy background information for mercs
	etc. to their unblit buffer, for later reblitting. Does NOT clip. Transparent color is
	not copied.

**********************************************************************************************/
BOOLEAN Blt16BPPTo16BPPTrans(UINT16 *pDest, UINT32 uiDestPitch, UINT16 *pSrc, UINT32 uiSrcPitch, INT32 iDestXPos, INT32 iDestYPos, INT32 iSrcXPos, INT32 iSrcYPos, UINT32 uiWidth, UINT32 uiHeight, UINT16 usTrans)
{
	if (uiWidth == 0 || uiHeight == 0)
	{
		return TRUE;
	}

	Assert(pDest != NULL);
	Assert(pSrc != NULL);

	UINT16 *pSrcRow  = (UINT16*)((UINT8 *)pSrc  + ((size_t)iSrcYPos  * uiSrcPitch)  + ((size_t)iSrcXPos  * 2));
	UINT16 *pDestRow = (UINT16*)((UINT8 *)pDest + ((size_t)iDestYPos * uiDestPitch) + ((size_t)iDestXPos * 2));

	const __m128i keyVec = _mm_set1_epi16((short)usTrans);

	for (UINT32 y = 0; y < uiHeight; ++y)
	{
		UINT32 x = 0;
		// 8 pixels (16 bytes) per SSE2 vector — branchless masking
		for (; x + 8 <= uiWidth; x += 8)
		{
			__m128i src = _mm_loadu_si128((const __m128i*)(pSrcRow + x));
			__m128i dst = _mm_loadu_si128((const __m128i*)(pDestRow + x));
			__m128i mask = _mm_cmpeq_epi16(src, keyVec);
			// where mask is 0xFFFF (transparent), keep dst; where 0x0000, take src
			__m128i res = _mm_or_si128(_mm_and_si128(mask, dst), _mm_andnot_si128(mask, src));
			_mm_storeu_si128((__m128i*)(pDestRow + x), res);
		}
		// Remainder scalar loop
		for (; x < uiWidth; ++x)
		{
			if (pSrcRow[x] != usTrans)
				pDestRow[x] = pSrcRow[x];
		}

		pSrcRow  = (UINT16*)((UINT8*)pSrcRow  + uiSrcPitch);
		pDestRow = (UINT16*)((UINT8*)pDestRow + uiDestPitch);
	}
	return TRUE;
}

/**********************************************************************************************
	Blt16BPPTo16BPPStretch

	Copies a rect of 16 bit data from a video buffer to a buffer position, stretching
	(nearest-neighbour) the source rect to the destination rect. Transparent color is
	not copied. Clips against the destination surface.

**********************************************************************************************/
BOOLEAN Blt16BPPTo16BPPStretch(UINT16 *pDest, UINT32 uiDestPitch, UINT16 *pSrc, UINT32 uiSrcPitch, INT32 iDestXPos, INT32 iDestYPos, INT32 iSrcXPos, INT32 iSrcYPos, UINT32 uiSrcWidth, UINT32 uiSrcHeight, UINT32 uiDestWidth, UINT32 uiDestHeight, UINT16 usTrans)
{
	if (uiSrcWidth == 0 || uiSrcHeight == 0 || uiDestWidth == 0 || uiDestHeight == 0)
	{
		return TRUE;
	}

	Assert(pDest != NULL);
	Assert(pSrc != NULL);

	const INT32 iDestXOrig = iDestXPos;
	const INT32 iDestYOrig = iDestYPos;
	const UINT32 uiDestWidthOrig = uiDestWidth;
	const UINT32 uiDestHeightOrig = uiDestHeight;

	try
	{
		UINT32 surfID = SurfaceData::GetSurfaceID((BYTE*)pDest);
		ClipRectangle::ClipType ct;
		if ((ct = g_SurfaceRectangle[surfID].Clip(iDestXPos, iDestYPos, uiDestWidth, uiDestHeight)) != ClipRectangle::NoClip)
		{
#if _DEBUG
			WriteMessageToFile(L"Trying to render to outside of destination surface");
#endif
			if (ct == ClipRectangle::FullClip)
			{
				return FALSE;
			}

			// Destination rect was partially clipped: adjust the source rect proportionally.
			const INT32 iSkipX = iDestXPos - iDestXOrig;
			const INT32 iSkipY = iDestYPos - iDestYOrig;

			iSrcXPos += (INT32)(((UINT64)(UINT32)iSkipX * uiSrcWidth) / uiDestWidthOrig);
			iSrcYPos += (INT32)(((UINT64)(UINT32)iSkipY * uiSrcHeight) / uiDestHeightOrig);

			uiSrcWidth  = (UINT32)(((UINT64)uiDestWidth  * uiSrcWidth)  / uiDestWidthOrig);
			uiSrcHeight = (UINT32)(((UINT64)uiDestHeight * uiSrcHeight) / uiDestHeightOrig);
		}
	}
	catch (std::exception& ex)
	{
		SGP_ERROR(ex.what());
		return FALSE;
	}

	if (uiSrcWidth == 0 || uiSrcHeight == 0)
	{
		return TRUE;
	}

	const UINT32 xStep = (UINT32)(((UINT64)uiSrcWidth << 16) / uiDestWidth);
	const UINT32 yStep = (UINT32)(((UINT64)uiSrcHeight << 16) / uiDestHeight);
	UINT32 yAccum = 0;

	for (UINT32 dy = 0; dy < uiDestHeight; ++dy)
	{
		const UINT32 sy = (UINT32)iSrcYPos + (yAccum >> 16);
		yAccum += yStep;

		const UINT16 *pSrcRow = (const UINT16*)((const UINT8*)pSrc + (size_t)sy * uiSrcPitch);
		UINT16 *pDestRow = (UINT16*)((UINT8*)pDest + (size_t)((UINT32)iDestYPos + dy) * uiDestPitch + (size_t)iDestXPos * 2);

		UINT32 xAccum = 0;
		for (UINT32 dx = 0; dx < uiDestWidth; ++dx)
		{
			const UINT32 sx = (UINT32)iSrcXPos + (xAccum >> 16);
			xAccum += xStep;

			const UINT16 color = pSrcRow[sx];
			if (color != usTrans)
			{
				pDestRow[dx] = color;
			}
		}
	}

	return(TRUE);
}

BOOLEAN Blt16BPPTo16BPPTransShadow(UINT16 *pDest, UINT32 uiDestPitch, UINT16 *pSrc, UINT32 uiSrcPitch, INT32 iDestXPos, INT32 iDestYPos, INT32 iSrcXPos, INT32 iSrcYPos, UINT32 uiWidth, UINT32 uiHeight, UINT16 usTrans)
{
	UINT16 *pSrcPtr, *pDestPtr;
	UINT32 uiLineSkipDest, uiLineSkipSrc;

	if (uiWidth == 0 || uiHeight == 0)
	{
		return TRUE;
	}

	Assert(pDest != NULL);
	Assert(pSrc  != NULL);

	pSrcPtr			= (UINT16*)((UINT8 *)pSrc  + (iSrcYPos  * uiSrcPitch)  + (iSrcXPos  * 2));
	pDestPtr		= (UINT16*)((UINT8 *)pDest + (iDestYPos * uiDestPitch) + (iDestXPos * 2));
	uiLineSkipDest	= uiDestPitch - (uiWidth * 2);
	uiLineSkipSrc	= uiSrcPitch  - (uiWidth * 2);
	do
	{
		UINT32 w = uiWidth;
		do
		{
			if (*pSrcPtr != usTrans)
			{
				*pDestPtr = ShadeTable[*pDestPtr];
			}
			pSrcPtr++;
			pDestPtr++;
		}
		while (--w != 0);
		pSrcPtr  = (UINT16*)((UINT8*)pSrcPtr  + uiLineSkipSrc);
		pDestPtr = (UINT16*)((UINT8*)pDestPtr + uiLineSkipDest);
	}
	while (--uiHeight != 0);
	return TRUE;
}

/**********************************************************************************************
	Blt16BPPTo16BPPMirror

	Copies a rect of 16 bit data from a video buffer to a buffer position of the brush
	in the data area, for later blitting. Used to copy background information for mercs
	etc. to their unblit buffer, for later reblitting. Does NOT clip.

**********************************************************************************************/
BOOLEAN Blt16BPPTo16BPPMirror(UINT16 *pDest, UINT32 uiDestPitch, UINT16 *pSrc, UINT32 uiSrcPitch, INT32 iDestXPos, INT32 iDestYPos, INT32 iSrcXPos, INT32 iSrcYPos, UINT32 uiWidth, UINT32 uiHeight)
{
UINT16 *pSrcPtr, *pDestPtr;
UINT32 uiLineSkipDest, uiLineSkipSrc;

	if (uiWidth == 0 || uiHeight == 0)
	{
		return TRUE;
	}

INT32	RightSkip, LeftSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
INT32 iTempX, iTempY, ClipX1, ClipY1, ClipX2, ClipY2;
SGPRect *clipregion=NULL;

	Assert(pDest!=NULL);
	Assert(pSrc!=NULL);

	// Add to start position of dest buffer
	iTempX = iDestXPos;
	iTempY = iDestYPos;

	if(clipregion==NULL)
	{
		ClipX1= ClippingRect.iLeft; 	//0; it was changed, why??? joker//;
		ClipY1= ClippingRect.iTop;		//0; //;
		ClipX2= ClippingRect.iRight;	//SCREEN_WIDTH; //;
		ClipY2= ClippingRect.iBottom;	//SCREEN_HEIGHT;	//;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - __min(ClipX1, iTempX), (INT32)uiWidth);
	RightSkip=__min(__max(ClipX2, (iTempX+(INT32)uiWidth)) - ClipX2, (INT32)uiWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)uiHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)uiHeight)) - ClipY2, (INT32)uiHeight);

	iTempX=__max(ClipX1, iDestXPos);
	iTempY=__max(ClipY1, iDestYPos);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)uiWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)uiHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)uiWidth) || (RightSkip >=(INT32)uiWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)uiHeight) || (BottomSkip >=(INT32)uiHeight))
		return(TRUE);

	pSrcPtr=(UINT16 *)((UINT8 *)pSrc+(TopSkip*uiSrcPitch)+(RightSkip*2));
	pDestPtr=(UINT16 *)((UINT8 *)pDest+(iTempY*uiDestPitch)+(iTempX*2)+((BlitLength-1)*2));
	uiLineSkipDest=uiDestPitch;//+((BlitLength-1)*2);
	uiLineSkipSrc=uiSrcPitch-(BlitLength*2);

UINT8 *pSrcB = (UINT8 *)pSrcPtr;
	UINT8 *pDestB = (UINT8 *)pDestPtr;
	for (INT32 i = 0; i < BlitHeight; i++)
	{
		for (INT32 j = 0; j < BlitLength; j++)
		{
			*(UINT16 *)pDestB = *(UINT16 *)pSrcB;
			pSrcB += 2;
			pDestB -= 2;
		}
		pDestB += BlitLength;        // add edi, BlitLength
		pSrcB += uiLineSkipSrc;      // add esi, uiLineSkipSrc
		pDestB += BlitLength;        // add edi, BlitLength
		pDestB += uiLineSkipDest;    // add edi, uiLineSkipDest
	}

	return(TRUE);
}

/***********************************************************************************************
	Blt8BPPTo8BPP

	Copies a rect of an 8 bit data from a video buffer to a buffer position of the brush
	in the data area, for later blitting. Used to copy background information for mercs
	etc. to their unblit buffer, for later reblitting. Does NOT clip.

**********************************************************************************************/
BOOLEAN Blt8BPPTo8BPP(UINT8 *pDest, UINT32 uiDestPitch, UINT8 *pSrc, UINT32 uiSrcPitch, INT32 iDestXPos, INT32 iDestYPos, INT32 iSrcXPos, INT32 iSrcYPos, UINT32 uiWidth, UINT32 uiHeight)
{
UINT8 *pSrcPtr, *pDestPtr;

	Assert(pDest!=NULL);
	Assert(pSrc!=NULL);

	pSrcPtr=pSrc+(iSrcYPos*uiSrcPitch)+(iSrcXPos);
	pDestPtr=pDest+(iDestYPos*uiDestPitch)+(iDestXPos);

	for (UINT32 i = 0; i < uiHeight; i++)
	{
		memcpy(pDestPtr, pSrcPtr, uiWidth);
		pDestPtr += uiDestPitch;
		pSrcPtr  += uiSrcPitch;
	}

	return(TRUE);
}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransZPixelate

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination.

	Blits every second pixel ("pixelates").

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransZPixelate( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex )
{
UINT32 usHeight, usWidth, uiOffset, LineSkip;
INT32	iTempX, iTempY;

UINT8	*SrcPtr, *DestPtr, *ZPtr;
UINT32 uiLineFlag;
ETRLEObject *pTrav;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));
	uiLineFlag=(iTempY&1);

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), 0, 0, usWidth, usHeight, LineSkip, usZValue, 0, uiLineFlag, VOBF_PIXELATE|VOBF_USE_Z|VOBF_ZWRITE, 1 );













































































	return(TRUE);

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransZPixelateObscured

	// OK LIKE NORMAL PIXELATE BUT ONLY PIXELATES STUFF BELOW Z level

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination.

	Blits every second pixel ("pixelates").

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransZPixelateObscured( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex )
{
UINT32 usHeight, usWidth, uiOffset, LineSkip;
INT32	iTempX, iTempY;

UINT8	*SrcPtr, *DestPtr, *ZPtr;
UINT32 uiLineFlag;
ETRLEObject *pTrav;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));
	uiLineFlag=(iTempY&1);

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), 0, 0, usWidth, usHeight, LineSkip, usZValue, 0, uiLineFlag, VOBF_USE_Z|VOBF_ZWRITE|VOBF_Z_STRICT|VOBF_OBSCURED|VOBF_OBSCURED_ZWRITE, 1 );






























































































	return(TRUE);

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransZClipPixelate

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination.

	Blits every second pixel ("pixelates").

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransZClipPixelate( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion)
{

UINT32 uiOffset, uiLineFlag;
UINT32	usHeight, usWidth;
UINT8	*SrcPtr, *DestPtr, *ZPtr;
UINT32 LineSkip;
ETRLEObject *pTrav;
INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));
	uiLineFlag=(iTempY&1);

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, usZValue, 0, uiLineFlag, VOBF_PIXELATE|VOBF_USE_Z|VOBF_ZWRITE|VOBF_CLIP, 1 );


























































































































































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransZNBPixelate

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	NOT updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination.

	Blits every second pixel ("pixelates").

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransZNBPixelate( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex )
{
UINT32 usHeight, usWidth, uiOffset, LineSkip;
INT32	iTempX, iTempY;

UINT8	*SrcPtr, *DestPtr, *ZPtr;
UINT32 uiLineFlag;
ETRLEObject *pTrav;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));
	uiLineFlag=(iTempY&1);

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), 0, 0, usWidth, usHeight, LineSkip, usZValue, 0, uiLineFlag, VOBF_PIXELATE|VOBF_USE_Z, 1 );














































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransZNBClipPixelate

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	NOT updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination.

	Blits every second pixel ("pixelates").

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransZNBClipPixelate( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion)
{

UINT32 uiOffset, uiLineFlag;
UINT32	usHeight, usWidth;
UINT8	*SrcPtr, *DestPtr, *ZPtr;
UINT32 LineSkip;
ETRLEObject *pTrav;
INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));
	uiLineFlag=(iTempY&1);

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, usZValue, 0, uiLineFlag, VOBF_PIXELATE|VOBF_USE_Z|VOBF_CLIP, 1 );


























































































































































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransZ

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransZ( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex )
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), 0, 0, usWidth, usHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z|VOBF_ZWRITE, 1 );




































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransZNB

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on. The Z value is
	NOT updated by this version. The Z-buffer is 16 bit, and	must be the same dimensions
	(including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransZNB( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex )
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), 0, 0, usWidth, usHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z, 1 );

































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransZNBColor

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on. The Z value is
	NOT updated by this version. The Z-buffer is 16 bit, and	must be the same dimensions
	(including Pitch) as the destination. Any pixels that fail the Z test, are written
	to with the specified color value.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransZNBColor( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, UINT16 usColor)
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), 0, 0, usWidth, usHeight, LineSkip, usZValue, usColor, 0, VOBF_USE_Z|VOBF_COLOR_FAIL, 1 );






































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransShadow

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. If the source pixel is 254,
	it is considered a shadow, and the destination buffer is darkened rather than blitted on.
	The Z-buffer is 16 bit, and	must be the same dimensions (including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransShadow(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, UINT16 *p16BPPPalette, BOOLEAN fIgnoreShadows) 
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	vblitETRLE( SrcPtr, DestPtr, NULL, NULL, p16BPPPalette, 0, 0, usWidth, usHeight, LineSkip, 0, 0, 0, VOBF_SHADOW | ( fIgnoreShadows ? VOBF_IGNORE_SHADOW : 0 ), 1 );



































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransShadow

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. If the source pixel is 254,
	it is considered a shadow, and the destination buffer is darkened rather than blitted on.
	The Z-buffer is 16 bit, and	must be the same dimensions (including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransShadowAlpha(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, HVOBJECT hAlphaVObject, INT32 iX, INT32 iY, UINT16 usIndex, UINT16 *p16BPPPalette, BOOLEAN fIgnoreShadows)
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *AlphaPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert(hSrcVObject != NULL);
	Assert(hAlphaVObject != NULL);
	Assert(pBuffer != NULL);

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[usIndex]);
	usHeight = (UINT32)pTrav->usHeight;
	usWidth = (UINT32)pTrav->usWidth;
	uiOffset = pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF(iTempX >= 0);
	CHECKF(iTempY >= 0);


	SrcPtr = (UINT8 *)hSrcVObject->pPixData + uiOffset;
	AlphaPtr = (UINT8 *)hAlphaVObject->pPixData + (hAlphaVObject->pETRLEObject[usIndex]).uiDataOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX * 2);
	LineSkip = (uiDestPitchBYTES - (usWidth * 2));

	vblitETRLE( SrcPtr, DestPtr, NULL, AlphaPtr, p16BPPPalette, 0, 0, usWidth, usHeight, LineSkip, 0, 0, 0, VOBF_SHADOW|VOBF_ALPHA | ( fIgnoreShadows ? VOBF_IGNORE_SHADOW : 0 ), 1 );



































































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransShadowZ

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. If the source pixel is 254,
	it is considered a shadow, and the destination buffer is darkened rather than blitted on.
	The Z-buffer is 16 bit, and	must be the same dimensions (including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransShadowZAlpha(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, HVOBJECT hAlphaVObject, INT32 iX, INT32 iY, UINT16 usIndex, UINT16 *p16BPPPalette, BOOLEAN fIgnoreShadows)
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr, *AlphaPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert(hSrcVObject != NULL);
	Assert(hAlphaVObject != NULL);
	Assert(pBuffer != NULL);

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[usIndex]);
	usHeight = (UINT32)pTrav->usHeight;
	usWidth = (UINT32)pTrav->usWidth;
	uiOffset = pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF(iTempX >= 0);
	CHECKF(iTempY >= 0);


	SrcPtr = (UINT8 *)hSrcVObject->pPixData + uiOffset;
	AlphaPtr = (UINT8 *)hAlphaVObject->pPixData + (hAlphaVObject->pETRLEObject[usIndex]).uiDataOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX * 2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX * 2);
	LineSkip = (uiDestPitchBYTES - (usWidth * 2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, AlphaPtr, p16BPPPalette, 0, 0, usWidth, usHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z|VOBF_ZWRITE|VOBF_Z_STRICT|VOBF_SHADOW|VOBF_ALPHA|VOBF_IGNORE_SHADOW, 1 );










































































































	return(TRUE);

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransShadowZ

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. If the source pixel is 254,
	it is considered a shadow, and the destination buffer is darkened rather than blitted on.
	The Z-buffer is 16 bit, and	must be the same dimensions (including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransShadowZ(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, UINT16 *p16BPPPalette, BOOLEAN fIgnoreShadows)
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, p16BPPPalette, 0, 0, usWidth, usHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z|VOBF_ZWRITE|VOBF_Z_STRICT|VOBF_SHADOW | ( fIgnoreShadows ? VOBF_IGNORE_SHADOW : 0 ), 1 );














































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransShadowZNB

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on. The Z value is NOT
	updated. If the source pixel is 254, it is considered a shadow, and the destination
	buffer is darkened rather than blitted on. The Z-buffer is 16 bit, and must be the same
	dimensions (including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransShadowZNB(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, UINT16 *p16BPPPalette, BOOLEAN fIgnoreShadows) 
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, p16BPPPalette, 0, 0, usWidth, usHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z|VOBF_SHADOW | ( fIgnoreShadows ? VOBF_IGNORE_SHADOW : 0 ), 1 );















































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransShadowZNB

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on. The Z value is NOT
	updated. If the source pixel is 254, it is considered a shadow, and the destination
	buffer is darkened rather than blitted on. The Z-buffer is 16 bit, and must be the same
	dimensions (including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransShadowZNBAlpha(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, HVOBJECT hAlphaVObject, INT32 iX, INT32 iY, UINT16 usIndex, UINT16 *p16BPPPalette, BOOLEAN fIgnoreShadows)
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr, *AlphaPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert(hSrcVObject != NULL);
	Assert(hAlphaVObject != NULL);
	Assert(pBuffer != NULL);

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[usIndex]);
	usHeight = (UINT32)pTrav->usHeight;
	usWidth = (UINT32)pTrav->usWidth;
	uiOffset = pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF(iTempX >= 0);
	CHECKF(iTempY >= 0);


	SrcPtr = (UINT8 *)hSrcVObject->pPixData + uiOffset;
	AlphaPtr = (UINT8 *)hAlphaVObject->pPixData + (hAlphaVObject->pETRLEObject[usIndex]).uiDataOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX * 2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX * 2);
	LineSkip = (uiDestPitchBYTES - (usWidth * 2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, AlphaPtr, p16BPPPalette, 0, 0, usWidth, usHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z|VOBF_SHADOW|VOBF_ALPHA|VOBF_IGNORE_SHADOW, 1 );















































































































	return(TRUE);

}




/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransShadowZNBObscured

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on. The Z value is NOT
	updated. If the source pixel is 254, it is considered a shadow, and the destination
	buffer is darkened rather than blitted on. The Z-buffer is 16 bit, and must be the same
	dimensions (including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransShadowZNBObscured(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, UINT16 *p16BPPPalette, BOOLEAN fIgnoreShadows) 
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;
	UINT32 uiLineFlag;



	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));
	uiLineFlag=(iTempY&1);


	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, p16BPPPalette, 0, 0, usWidth, usHeight, LineSkip, usZValue, 0, uiLineFlag, VOBF_USE_Z|VOBF_SHADOW|VOBF_OBSCURED | ( fIgnoreShadows ? VOBF_IGNORE_SHADOW : 0 ), 1 );








































































































	return(TRUE);

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransShadowZNBObscured

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on. The Z value is NOT
	updated. If the source pixel is 254, it is considered a shadow, and the destination
	buffer is darkened rather than blitted on. The Z-buffer is 16 bit, and must be the same
	dimensions (including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransShadowZNBObscuredTest(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, UINT16 *p16BPPPalette, BOOLEAN fIgnoreShadows)
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;
	UINT32 uiLineFlag;



	// Assertions
	Assert(hSrcVObject != NULL);
	Assert(pBuffer != NULL);

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[usIndex]);
	usHeight = (UINT32)pTrav->usHeight;
	usWidth = (UINT32)pTrav->usWidth;
	uiOffset = pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF(iTempX >= 0);
	CHECKF(iTempY >= 0);


	SrcPtr = (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX * 2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX * 2);
	LineSkip = (uiDestPitchBYTES - (usWidth * 2));
	uiLineFlag = (iTempY & 1);


	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, p16BPPPalette, 0, 0, usWidth, usHeight, LineSkip, usZValue, 0, uiLineFlag, VOBF_USE_Z|VOBF_SHADOW|VOBF_OBSCURED|VOBF_BLEND127|VOBF_IGNORE_SHADOW, 1 );



















































































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransShadowZNBObscured

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on. The Z value is NOT
	updated. If the source pixel is 254, it is considered a shadow, and the destination
	buffer is darkened rather than blitted on. The Z-buffer is 16 bit, and must be the same
	dimensions (including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransShadowZNBObscuredAlpha(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, HVOBJECT hAlphaVObject, INT32 iX, INT32 iY, UINT16 usIndex, UINT16 *p16BPPPalette, BOOLEAN fIgnoreShadows)
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr, *AlphaPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;
	UINT32 uiLineFlag;

	// Assertions
	Assert(hSrcVObject != NULL);
	Assert(hAlphaVObject != NULL);
	Assert(pBuffer != NULL);

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[usIndex]);
	usHeight = (UINT32)pTrav->usHeight;
	usWidth = (UINT32)pTrav->usWidth;
	uiOffset = pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF(iTempX >= 0);
	CHECKF(iTempY >= 0);

	SrcPtr = (UINT8 *)hSrcVObject->pPixData + uiOffset;
	AlphaPtr = (UINT8 *)hAlphaVObject->pPixData + (hAlphaVObject->pETRLEObject[usIndex]).uiDataOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX * 2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX * 2);
	LineSkip = (uiDestPitchBYTES - (usWidth * 2));
	uiLineFlag = (iTempY & 1);

	vblitETRLE( SrcPtr, DestPtr, ZPtr, AlphaPtr, p16BPPPalette, 0, 0, usWidth, usHeight, LineSkip, usZValue, 0, uiLineFlag, VOBF_USE_Z|VOBF_SHADOW|VOBF_OBSCURED|VOBF_ALPHA|VOBF_IGNORE_SHADOW, 1 );


































































































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransShadowZClip

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination. Pixels with a value of
	254 are shaded instead of blitted.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransShadowZClip(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion, UINT16 *p16BPPPalette, BOOLEAN fIgnoreShadows) 
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, p16BPPPalette, TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z|VOBF_ZWRITE|VOBF_Z_STRICT|VOBF_SHADOW|VOBF_CLIP|VOBF_IGNORE_SHADOW, 1 );


























































































































































































	return(TRUE);

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransShadowZClip

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination. Pixels with a value of
	254 are shaded instead of blitted.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransShadowZClipAlpha(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, HVOBJECT hAlphaVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion, UINT16 *p16BPPPalette, BOOLEAN fIgnoreShadows)
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr, *AlphaPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert(hSrcVObject != NULL);
	Assert(hAlphaVObject != NULL);
	Assert(pBuffer != NULL);

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[usIndex]);
	usHeight = (UINT32)pTrav->usHeight;
	usWidth = (UINT32)pTrav->usWidth;
	uiOffset = pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if (clipregion == NULL)
	{
		ClipX1 = ClippingRect.iLeft;
		ClipY1 = ClippingRect.iTop;
		ClipX2 = ClippingRect.iRight;
		ClipY2 = ClippingRect.iBottom;
	}
	else
	{
		ClipX1 = clipregion->iLeft;
		ClipY1 = clipregion->iTop;
		ClipX2 = clipregion->iRight;
		ClipY2 = clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip = __min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip = __min(max(ClipX2, (iTempX + (INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip = __min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip = __min(__max(ClipY2, (iTempY + (INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength = ((INT32)usWidth - LeftSkip - RightSkip);
	BlitHeight = ((INT32)usHeight - TopSkip - BottomSkip);

	// check if whole thing is clipped
	if ((LeftSkip >= (INT32)usWidth) || (RightSkip >= (INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if ((TopSkip >= (INT32)usHeight) || (BottomSkip >= (INT32)usHeight))
		return(TRUE);

	SrcPtr = (UINT8 *)hSrcVObject->pPixData + uiOffset;
	AlphaPtr = (UINT8 *)hAlphaVObject->pPixData + (hAlphaVObject->pETRLEObject[usIndex]).uiDataOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY + TopSkip)) + ((iTempX + LeftSkip) * 2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY + TopSkip)) + ((iTempX + LeftSkip) * 2);
	LineSkip = (uiDestPitchBYTES - (BlitLength * 2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, AlphaPtr, p16BPPPalette, TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z|VOBF_ZWRITE|VOBF_Z_STRICT|VOBF_SHADOW|VOBF_ALPHA|VOBF_CLIP|VOBF_IGNORE_SHADOW, 1 );




































































































































































































































































	return(TRUE);

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransShadowClip

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination. Pixels with a value of
	254 are shaded instead of blitted.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransShadowClip(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion, UINT16 *p16BPPPalette, BOOLEAN fIgnoreShadows) 
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	vblitETRLE( SrcPtr, DestPtr, NULL, NULL, p16BPPPalette, TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, 0, 0, 0, VOBF_SHADOW|VOBF_CLIP|VOBF_IGNORE_SHADOW, 1 );














































































































































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransShadowClip

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination. Pixels with a value of
	254 are shaded instead of blitted.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransShadowClipAlpha(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, HVOBJECT hAlphaVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion, UINT16 *p16BPPPalette, BOOLEAN fIgnoreShadows)
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *AlphaPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert(hSrcVObject != NULL);
	Assert(hAlphaVObject != NULL);
	Assert(pBuffer != NULL);

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[usIndex]);
	usHeight = (UINT32)pTrav->usHeight;
	usWidth = (UINT32)pTrav->usWidth;
	uiOffset = pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if (clipregion == NULL)
	{
		ClipX1 = ClippingRect.iLeft;
		ClipY1 = ClippingRect.iTop;
		ClipX2 = ClippingRect.iRight;
		ClipY2 = ClippingRect.iBottom;
	}
	else
	{
		ClipX1 = clipregion->iLeft;
		ClipY1 = clipregion->iTop;
		ClipX2 = clipregion->iRight;
		ClipY2 = clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip = __min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip = __min(max(ClipX2, (iTempX + (INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip = __min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip = __min(__max(ClipY2, (iTempY + (INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength = ((INT32)usWidth - LeftSkip - RightSkip);
	BlitHeight = ((INT32)usHeight - TopSkip - BottomSkip);

	// check if whole thing is clipped
	if ((LeftSkip >= (INT32)usWidth) || (RightSkip >= (INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if ((TopSkip >= (INT32)usHeight) || (BottomSkip >= (INT32)usHeight))
		return(TRUE);

	SrcPtr = (UINT8 *)hSrcVObject->pPixData + uiOffset;
	AlphaPtr = (UINT8 *)hAlphaVObject->pPixData + (hAlphaVObject->pETRLEObject[usIndex]).uiDataOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY + TopSkip)) + ((iTempX + LeftSkip) * 2);
	LineSkip = (uiDestPitchBYTES - (BlitLength * 2));

	vblitETRLE( SrcPtr, DestPtr, NULL, AlphaPtr, p16BPPPalette, TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, 0, 0, 0, VOBF_SHADOW|VOBF_ALPHA|VOBF_ALPHA_TOPHEAD|VOBF_CLIP|VOBF_IGNORE_SHADOW, 1 );































































































































































































































































	return(TRUE);

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransShadowZNBClip

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on.
	The Z-buffer is 16 bit, and	must be the same dimensions (including Pitch) as the
	destination. Pixels with a value of	254 are shaded instead of blitted. The Z buffer is
	NOT updated.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransShadowZNBClip(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion, UINT16 *p16BPPPalette, BOOLEAN fIgnoreShadows) 
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, p16BPPPalette, TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z|VOBF_SHADOW|VOBF_CLIP|VOBF_IGNORE_SHADOW, 1 );



























































































































































































	return(TRUE);

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransShadowZNBClip

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on.
	The Z-buffer is 16 bit, and	must be the same dimensions (including Pitch) as the
	destination. Pixels with a value of	254 are shaded instead of blitted. The Z buffer is
	NOT updated.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransShadowZNBClipAlpha(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, HVOBJECT hAlphaVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion, UINT16 *p16BPPPalette, BOOLEAN fIgnoreShadows)
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr, *AlphaPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert(hSrcVObject != NULL);
	Assert(hAlphaVObject != NULL);
	Assert(pBuffer != NULL);

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[usIndex]);
	usHeight = (UINT32)pTrav->usHeight;
	usWidth = (UINT32)pTrav->usWidth;
	uiOffset = pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if (clipregion == NULL)
	{
		ClipX1 = ClippingRect.iLeft;
		ClipY1 = ClippingRect.iTop;
		ClipX2 = ClippingRect.iRight;
		ClipY2 = ClippingRect.iBottom;
	}
	else
	{
		ClipX1 = clipregion->iLeft;
		ClipY1 = clipregion->iTop;
		ClipX2 = clipregion->iRight;
		ClipY2 = clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip = __min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip = __min(max(ClipX2, (iTempX + (INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip = __min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip = __min(__max(ClipY2, (iTempY + (INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength = ((INT32)usWidth - LeftSkip - RightSkip);
	BlitHeight = ((INT32)usHeight - TopSkip - BottomSkip);

	// check if whole thing is clipped
	if ((LeftSkip >= (INT32)usWidth) || (RightSkip >= (INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if ((TopSkip >= (INT32)usHeight) || (BottomSkip >= (INT32)usHeight))
		return(TRUE);

	SrcPtr = (UINT8 *)hSrcVObject->pPixData + uiOffset;
	AlphaPtr = (UINT8 *)hAlphaVObject->pPixData + (hAlphaVObject->pETRLEObject[usIndex]).uiDataOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY + TopSkip)) + ((iTempX + LeftSkip) * 2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY + TopSkip)) + ((iTempX + LeftSkip) * 2);
	LineSkip = (uiDestPitchBYTES - (BlitLength * 2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, AlphaPtr, p16BPPPalette, TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z|VOBF_SHADOW|VOBF_ALPHA|VOBF_ALPHA_TOPHEAD|VOBF_ALPHA_LEFTHEAD|VOBF_CLIP|VOBF_IGNORE_SHADOW, 1 );



















































































































































































































































































	return(TRUE);

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransShadowZNBClip

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on.
	The Z-buffer is 16 bit, and	must be the same dimensions (including Pitch) as the
	destination. Pixels with a value of	254 are shaded instead of blitted. The Z buffer is
	NOT updated.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransShadowZNBObscuredClip(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion, UINT16 *p16BPPPalette, BOOLEAN fIgnoreShadows)
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth, Unblitted, uiLineFlag;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	uiLineFlag=(iTempY&1);
	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, p16BPPPalette, TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, usZValue, 0, (UINT32)(uiLineFlag ^ (TopSkip & 1)), VOBF_USE_Z|VOBF_SHADOW|VOBF_OBSCURED|VOBF_CLIP|VOBF_IGNORE_SHADOW, 1 );


















































































































































































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransShadowZNBClip

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on.
	The Z-buffer is 16 bit, and	must be the same dimensions (including Pitch) as the
	destination. Pixels with a value of	254 are shaded instead of blitted. The Z buffer is
	NOT updated.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransShadowZNBObscuredClipAlpha(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, HVOBJECT hAlphaVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion, UINT16 *p16BPPPalette, BOOLEAN fIgnoreShadows)
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth, Unblitted, uiLineFlag;
	UINT8	*SrcPtr, *DestPtr, *ZPtr, *AlphaPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert(hSrcVObject != NULL);
	Assert(hAlphaVObject != NULL);
	Assert(pBuffer != NULL);

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[usIndex]);
	usHeight = (UINT32)pTrav->usHeight;
	usWidth = (UINT32)pTrav->usWidth;
	uiOffset = pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if (clipregion == NULL)
	{
		ClipX1 = ClippingRect.iLeft;
		ClipY1 = ClippingRect.iTop;
		ClipX2 = ClippingRect.iRight;
		ClipY2 = ClippingRect.iBottom;
	}
	else
	{
		ClipX1 = clipregion->iLeft;
		ClipY1 = clipregion->iTop;
		ClipX2 = clipregion->iRight;
		ClipY2 = clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip = __min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip = __min(max(ClipX2, (iTempX + (INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip = __min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip = __min(__max(ClipY2, (iTempY + (INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength = ((INT32)usWidth - LeftSkip - RightSkip);
	BlitHeight = ((INT32)usHeight - TopSkip - BottomSkip);

	// check if whole thing is clipped
	if ((LeftSkip >= (INT32)usWidth) || (RightSkip >= (INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if ((TopSkip >= (INT32)usHeight) || (BottomSkip >= (INT32)usHeight))
		return(TRUE);

	SrcPtr = (UINT8 *)hSrcVObject->pPixData + uiOffset;
	AlphaPtr = (UINT8 *)hAlphaVObject->pPixData + (hAlphaVObject->pETRLEObject[usIndex]).uiDataOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY + TopSkip)) + ((iTempX + LeftSkip) * 2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY + TopSkip)) + ((iTempX + LeftSkip) * 2);
	LineSkip = (uiDestPitchBYTES - (BlitLength * 2));

	uiLineFlag=(iTempY&1);
	vblitETRLE( SrcPtr, DestPtr, ZPtr, AlphaPtr, p16BPPPalette, TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, usZValue, 0, (UINT32)(uiLineFlag ^ (TopSkip & 1)), VOBF_USE_Z|VOBF_SHADOW|VOBF_OBSCURED|VOBF_ALPHA|VOBF_ALPHA_TOPHEAD|VOBF_CLIP|VOBF_IGNORE_SHADOW, 1 );



































































































































































































































































































	return(TRUE);

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransShadowZNBClip

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below OR EQUAL! that of the current pixel, it is written on.
	The Z-buffer is 16 bit, and	must be the same dimensions (including Pitch) as the
	destination. Pixels with a value of	254 are shaded instead of blitted. The Z buffer is
	NOT updated.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransShadowBelowOrEqualZNBClip( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion, UINT16 *p16BPPPalette )
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, p16BPPPalette, TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z|VOBF_SHADOW|VOBF_CLIP|VOBF_IGNORE_SHADOW, 1 );























































































































































































	return(TRUE);

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferShadowZ

	Creates a shadow using a brush, but modifies the destination buffer only if the current
	Z level is equal to higher than what's in the Z buffer at that pixel location. It
	updates the Z buffer with the new Z level.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferShadowZ( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex )
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), 0, 0, usWidth, usHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z|VOBF_ZWRITE|VOBF_Z_STRICT|VOBF_SHADE_ALL, 1 );































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferShadowZClip

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferShadowZClip( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion)
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z|VOBF_ZWRITE|VOBF_Z_STRICT|VOBF_SHADE_ALL|VOBF_CLIP, 1 );













































































































































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferShadowZNB

	Creates a shadow using a brush, but modifies the destination buffer only if the current
	Z level is equal to higher than what's in the Z buffer at that pixel location. It does
	NOT update the Z buffer with the new Z value.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferShadowZNB( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex )
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), 0, 0, usWidth, usHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z|VOBF_Z_STRICT|VOBF_SHADE_ALL, 1 );





























































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferShadowZNBClip

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, the Z value is
	not updated,	for any non-transparent pixels. The Z-buffer is 16 bit, and	must be the
	same dimensions (including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferShadowZNBClip( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion)
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z|VOBF_Z_STRICT|VOBF_SHADE_ALL|VOBF_CLIP, 1 );










































































































































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransZClip

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransZClip( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion)
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z|VOBF_ZWRITE|VOBF_CLIP, 1 );













































































































































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransZNBClip

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on. The Z value is NOT
	updated in this version. The Z-buffer is 16 bit, and must be the same dimensions (including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransZNBClip( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion)
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, usZValue, 0, 0, VOBF_USE_Z|VOBF_CLIP, 1 );










































































































































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransZNBClipColor

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on. The Z value is NOT
	updated in this version. The Z-buffer is 16 bit, and must be the same dimensions (including
	Pitch) as the destination. Any pixels that fail the Z test are written to with the
	specified pixel value.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransZNBClipColor( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion, UINT16 usColor)
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, usZValue, usColor, 0, VOBF_USE_Z|VOBF_COLOR_FAIL|VOBF_CLIP, 1 );


















































































































































































	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataSubTo16BPPBuffer

	Blits a subrect from a flat 8 bit surface to a 16-bit buffer.

**********************************************************************************************/
BOOLEAN Blt8BPPDataSubTo16BPPBuffer( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVSURFACE hSrcVSurface, UINT8 *pSrcBuffer, UINT32 uiSrcPitch, INT32 iX, INT32 iY, SGPRect *pRect)
{
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip, LeftSkip, RightSkip, TopSkip, BlitLength, SrcSkip, BlitHeight;
	INT32	iTempX, iTempY;
	UINT16 *p16BPPPalette;

	// Assertions
	Assert( hSrcVSurface != NULL );
	Assert( pSrcBuffer != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	usHeight				= (UINT32)hSrcVSurface->usHeight;
	usWidth					= (UINT32)hSrcVSurface->usWidth;

	// Add to start position of dest buffer
	iTempX = iX;
	iTempY = iY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );

	LeftSkip=pRect->iLeft;
	RightSkip=usWidth-pRect->iRight;
	TopSkip=pRect->iTop*uiSrcPitch;
	BlitLength=pRect->iRight-pRect->iLeft;
	BlitHeight=pRect->iBottom-pRect->iTop;
	SrcSkip=uiSrcPitch-BlitLength;

	SrcPtr= (UINT8 *)(pSrcBuffer+TopSkip+LeftSkip);
	DestPtr = ((UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2));
	p16BPPPalette = hSrcVSurface->p16BPPPalette;
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	for (UINT32 i = 0; i < BlitHeight; i++)
	{
		for (UINT32 j = 0; j < BlitLength; j++)
		{
			*(UINT16 *)DestPtr = p16BPPPalette[*SrcPtr];
			SrcPtr++;
			DestPtr += 2;
		}
		SrcPtr += SrcSkip;
		DestPtr += LineSkip;
	}

	return( TRUE );

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBuffer

	Blits from a flat surface to a 16-bit buffer.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBuffer( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVSURFACE hSrcVSurface, UINT8 *pSrcBuffer, INT32 iX, INT32 iY)
{
//	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip;
//	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;
	UINT16 *p16BPPPalette;

	// Assertions
	Assert( hSrcVSurface != NULL );
	Assert( pSrcBuffer != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	usHeight				= (UINT32)hSrcVSurface->usHeight;
	usWidth					= (UINT32)hSrcVSurface->usWidth;

	// Add to start position of dest buffer
	iTempX = iX;
	iTempY = iY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)pSrcBuffer;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	p16BPPPalette = hSrcVSurface->p16BPPPalette;
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	for (UINT32 i = 0; i < usHeight; i++)
	{
		for (UINT32 j = 0; j < usWidth; j++)
		{
			*(UINT16 *)DestPtr = p16BPPPalette[SrcPtr[j]];
			DestPtr += 2;
		}
		SrcPtr += usWidth;
		DestPtr += LineSkip;
	}

	return( TRUE );

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferHalf

	Blits from a flat surface to a 16-bit buffer, dividing the source image into
exactly half the size.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferHalf( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVSURFACE hSrcVSurface, UINT8 *pSrcBuffer, UINT32 uiSrcPitch, INT32 iX, INT32 iY)
{
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip;
	INT32	iTempX, iTempY;
	UINT32 uiSrcSkip;
	UINT16 *p16BPPPalette;

	// Assertions
	Assert( hSrcVSurface != NULL );
	Assert( pSrcBuffer != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	usHeight				= (UINT32)hSrcVSurface->usHeight;
	usWidth					= (UINT32)hSrcVSurface->usWidth;

	// Add to start position of dest buffer
	iTempX = iX;
	iTempY = iY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );

	SrcPtr= (UINT8 *)pSrcBuffer;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	p16BPPPalette = hSrcVSurface->p16BPPPalette;
	LineSkip=(uiDestPitchBYTES-(usWidth&0xfffffffe));
	uiSrcSkip=(uiSrcPitch*2)-(usWidth&0xfffffffe);

	UINT32 halfH = usHeight >> 1;
	UINT32 halfW = usWidth >> 1;
	for (UINT32 i = 0; i < halfH; i++)
	{
		for (UINT32 j = 0; j < halfW; j++)
		{
			*(UINT16 *)DestPtr = p16BPPPalette[*SrcPtr];
			SrcPtr += 2;
			DestPtr += 2;
		}
		SrcPtr += uiSrcSkip;
		DestPtr += LineSkip;
	}

	return( TRUE );

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferHalfRect

	Blits from a flat surface to a 16-bit buffer, dividing the source image into
exactly half the size, from a sub-region.
	- Source rect is in source units.
	- In order to make sure the same pixels are skipped, always align the top and
		left coordinates to the same factor of two.
	- A rect specifying an odd number of pixels will divide out to an even
		number of pixels blitted to the destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferHalfRect( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVSURFACE hSrcVSurface, UINT8 *pSrcBuffer, UINT32 uiSrcPitch, INT32 iX, INT32 iY, SGPRect *pRect)
{
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip;
	INT32	iTempX, iTempY;
	UINT32 uiSrcSkip;
	UINT16 *p16BPPPalette;

	// Assertions
	Assert( hSrcVSurface != NULL );
	Assert( pSrcBuffer != NULL );
	Assert( pBuffer != NULL );
	Assert( pRect != NULL );

	// Get Offsets from Index into structure
	usWidth		= (UINT32)(pRect->iRight-pRect->iLeft);
	usHeight	= (UINT32)(pRect->iBottom-pRect->iTop);

	// Add to start position of dest buffer
	iTempX = iX;
	iTempY = iY;

	// Validations
	CHECKF( iTempX	>= 0 );
	CHECKF( iTempY	>= 0 );
	CHECKF(	usWidth	>	0 );
	CHECKF(	usHeight >	0 );
	CHECKF( usHeight <= hSrcVSurface->usHeight);
	CHECKF( usWidth <= hSrcVSurface->usWidth);

	SrcPtr				= (UINT8 *)pSrcBuffer + (uiSrcPitch*pRect->iTop) + (pRect->iLeft);
	DestPtr				= (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	p16BPPPalette = hSrcVSurface->p16BPPPalette;
	LineSkip			= (uiDestPitchBYTES-(usWidth&0xfffffffe));
	uiSrcSkip			= (uiSrcPitch*2)-(usWidth&0xfffffffe);

	UINT32 halfH = usHeight >> 1;
	UINT32 halfW = usWidth >> 1;
	for (UINT32 i = 0; i < halfH; i++)
	{
		for (UINT32 j = 0; j < halfW; j++)
		{
			*(UINT16 *)DestPtr = p16BPPPalette[*SrcPtr];
			SrcPtr += 2;
			DestPtr += 2;
		}
		SrcPtr += uiSrcSkip;
		DestPtr += LineSkip;
	}

	return( TRUE );

}

/****************************INCOMPLETE***********************************************/

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferMask

	Blits an image into the destination buffer, using an ETRLE brush as a source, another ETRLE
	for a mask, and a 16-bit buffer as a destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferMask(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, HVOBJECT hMaskObject, INT32 iMOX, INT32 iMOY, UINT16 usMask)
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav						= &(hSrcVObject->pETRLEObject[usIndex]);
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Get Offsets from Index into structure for mask (used for positioning only)
	pTrav						=	&(hMaskObject->pETRLEObject[usMask]);

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	vblitETRLE( SrcPtr, DestPtr, NULL, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), 0, 0, usWidth, usHeight, LineSkip, 0, 0, 0, 0, 1 );

	return(TRUE);

}

void SetClippingRect(SGPRect *clip)
{
	Assert(clip!=NULL);
	Assert(clip->iLeft < clip->iRight);
	Assert(clip->iTop < clip->iBottom);

	memcpy(&ClippingRect, clip, sizeof(SGPRect));

}

void GetClippingRect(SGPRect *clip)
{
	Assert(clip!=NULL);

	memcpy(clip, &ClippingRect, sizeof(SGPRect));
}

/**********************************************************************************************
	Blt16BPPBufferPixelateRectWithColor

		Given an 8x8 pattern and a color, pixelates an area by repeatedly "applying the color" to pixels whereever there
		is a non-zero value in the pattern.

		KM:	Added Nov. 23, 1998
		This is all the code that I moved from Blt16BPPBufferPixelateRect().
		This function now takes a color field (which previously was
		always black.	The 3rd assembler line in this function:

				mov		ax, usColor				// color of pixel

		used to be:

				xor	eax, eax					// color of pixel (black or 0)

	This was the only internal modification I made other than adding the usColor argument.

*********************************************************************************************/
BOOLEAN Blt16BPPBufferPixelateRectWithColor(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, SGPRect *area, UINT8 Pattern[8][8], UINT16 usColor )
{
	INT32	width, height;
	UINT32 LineSkip;
	UINT16 *DestPtr;
	INT32	iLeft, iTop, iRight, iBottom;

	// Assertions
	Assert( pBuffer != NULL );
	Assert( Pattern != NULL );

	iLeft=__max(ClippingRect.iLeft, area->iLeft);
	iTop=__max(ClippingRect.iTop, area->iTop);
	iRight=__min(ClippingRect.iRight-1, area->iRight);
	iBottom=__min(ClippingRect.iBottom-1, area->iBottom);

	DestPtr=(pBuffer+(iTop*(uiDestPitchBYTES/2))+iLeft);
	width=iRight-iLeft+1;
	height=iBottom-iTop+1;
	LineSkip=(uiDestPitchBYTES-(width*2));

	CHECKF(width >=1);
	CHECKF(height >=1);

	INT32 patRow = 0;
	for (INT32 i = 0; i < height; i++)
	{
		for (INT32 j = 0; j < width; j++)
		{
			if (Pattern[patRow][j & 7] != 0)
				*DestPtr = usColor;
			DestPtr++;
		}
		DestPtr = (UINT16 *)((UINT8 *)DestPtr + LineSkip);
		patRow = (patRow + 1) & 7;
	}

	return(TRUE);
}

//KM:	Modified Nov. 23, 1998
//Original prototype (this function) didn't have a color field.	I've added the color field to
//Blt16BPPBufferPixelateRectWithColor(), moved the previous implementation of this function there, and added
//the modification to allow a specific color.
BOOLEAN Blt16BPPBufferPixelateRect(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, SGPRect *area, UINT8 Pattern[8][8] )
{
	return Blt16BPPBufferPixelateRectWithColor( pBuffer, uiDestPitchBYTES, area, Pattern, 0 );
}

/**********************************************************************************************
	Blt16BPPBufferHatchRect

		A wrapper for Blt16BPPBufferPixelateRect(), it automatically sends a hatch pattern to it
		of the specified color

*********************************************************************************************/
BOOLEAN Blt16BPPBufferHatchRectWithColor(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, SGPRect *area, UINT16 usColor )
{
	UINT8 Pattern[8][8] =
	{
		1,0,1,0,1,0,1,0,
		0,1,0,1,0,1,0,1,
		1,0,1,0,1,0,1,0,
		0,1,0,1,0,1,0,1,
		1,0,1,0,1,0,1,0,
		0,1,0,1,0,1,0,1,
		1,0,1,0,1,0,1,0,
		0,1,0,1,0,1,0,1
	};
	return Blt16BPPBufferPixelateRectWithColor( pBuffer, uiDestPitchBYTES, area, Pattern, usColor );
}

//Uses black hatch color
BOOLEAN Blt16BPPBufferHatchRect(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, SGPRect *area )
{
	UINT8 Pattern[8][8] =
	{
		1,0,1,0,1,0,1,0,
		0,1,0,1,0,1,0,1,
		1,0,1,0,1,0,1,0,
		0,1,0,1,0,1,0,1,
		1,0,1,0,1,0,1,0,
		0,1,0,1,0,1,0,1,
		1,0,1,0,1,0,1,0,
		0,1,0,1,0,1,0,1
	};
	return Blt16BPPBufferPixelateRectWithColor( pBuffer, uiDestPitchBYTES, area, Pattern, 0 );
}

BOOLEAN Blt16BPPBufferLooseHatchRectWithColor(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, SGPRect *area, UINT16 usColor )
{
	UINT8 Pattern[8][8] =
	{
		1,0,0,0,1,0,0,0,
		0,0,0,0,0,0,0,0,
		0,0,1,0,0,0,1,0,
		0,0,0,0,0,0,0,0,
		1,0,0,0,1,0,0,0,
		0,0,0,0,0,0,0,0,
		0,0,1,0,0,0,1,0,
		0,0,0,0,0,0,0,0,
	};
	return Blt16BPPBufferPixelateRectWithColor( pBuffer, uiDestPitchBYTES, area, Pattern, usColor );
}

BOOLEAN Blt16BPPBufferLooseHatchRect(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, SGPRect *area )
{
	UINT8 Pattern[8][8] =
	{
		1,0,0,0,1,0,0,0,
		0,0,0,0,0,0,0,0,
		0,0,1,0,0,0,1,0,
		0,0,0,0,0,0,0,0,
		1,0,0,0,1,0,0,0,
		0,0,0,0,0,0,0,0,
		0,0,1,0,0,0,1,0,
		0,0,0,0,0,0,0,0,
	};
	return Blt16BPPBufferPixelateRectWithColor( pBuffer, uiDestPitchBYTES, area, Pattern, 0 );
}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferShadow

	Modifies the destination buffer. Darkens the destination pixels by 25%, using the source
	image as a mask. Any Non-zero index pixels are used to darken destination pixels.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferShadow( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex)
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	vblitETRLE( SrcPtr, DestPtr, NULL, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), 0, 0, usWidth, usHeight, LineSkip, 0, 0, 0, VOBF_SHADE_ALL, 1 );

	return(TRUE);

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransparent

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination.

**********************************************************************************************/

BOOLEAN Blt8BPPDataTo16BPPBufferTransparent( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex )
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	vblitETRLE( SrcPtr, DestPtr, NULL, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), 0, 0, usWidth, usHeight, LineSkip, 0, 0, 0, 0, 1 );

	return(TRUE);

}



//*****************************************************************************************
// Blt8BPPDataTo16BPPBufferTransMirror
//
// Blits an 8bpp ETRLE to a 16-bit buffer, mirroring the image, with transparency.
//
// Returns BOOLEAN			- TRUE if successful
//
//	UINT16 *pBuffer			- 16bpp Destination buffer
// UINT32 uiDestPitchBYTES	- Destination pitch in bytes
// HVOBJECT hSrcVObject		- Source VOBJECT handle
// INT32 iX					- X-location of blit
// INT32 iY					- Y-location of blit
// UINT16 usIndex			 - VOBJECT image index to blit from
//
// Created:	7/28/99 Derek Beland
//*****************************************************************************************
BOOLEAN Blt8BPPDataTo16BPPBufferTransMirror( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex )
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 uiDestSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
//	iTempX = iX + pTrav->sOffsetX;
	iTempX = iX + usWidth - pTrav->sOffsetX-1;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	uiDestSkip=(uiDestPitchBYTES+(usWidth*2));

	UINT16 *p16BPPPalette = hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent;
	if (p16BPPPalette == NULL) p16BPPPalette = hSrcVObject->pShades[0];
	if (p16BPPPalette == NULL) return(FALSE);

	for (UINT32 i = 0; i < usHeight; i++)
	{
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80)
			{
				DestPtr -= (ctl & 0x7F) * 2;
				continue;
			}
			if (ctl == 0x00)
				break;
			while (ctl-- > 0)
			{
				*(UINT16 *)DestPtr = p16BPPPalette[*SrcPtr++];
				DestPtr -= 2;
			}
		}
		DestPtr += uiDestSkip;
	}

	return(TRUE);

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransparentClip

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. Clips the brush.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransparentClip( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion)
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	vblitETRLE( SrcPtr, DestPtr, NULL, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, 0, 0, 0, VOBF_CLIP, 1 );

	return(TRUE);

}




/**********************************************************************************************
 BltIsClipped

	Determines whether a given blit will need clipping or not. Returns TRUE/FALSE.

**********************************************************************************************/
BOOLEAN BltIsClipped(HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion )
{
	UINT32 usHeight, usWidth;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}


	// Calculate rows hanging off each side of the screen
	if(__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth))
		return(TRUE);

	if(__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth))
		return(TRUE);

	if(__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight))
		return(TRUE);

	if(__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight))
		return(TRUE);

	return(FALSE);
}



/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferShadowClip

	Modifies the destination buffer. Darkens the destination pixels by 25%, using the source
	image as a mask. Any Non-zero index pixels are used to darken destination pixels. Blitter
	clips brush if it doesn't fit on the viewport.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferShadowClip( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion)
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	vblitETRLE( SrcPtr, DestPtr, NULL, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, 0, 0, 0, VOBF_SHADE_ALL|VOBF_CLIP, 1 );

	return(TRUE);

}



/**********************************************************************************************
	Blt16BPPBufferShadowRect

		Darkens a rectangular area by 25%. This blitter is used by ShadowVideoObjectRect.

	pBuffer						Pointer to a 16BPP buffer
	uiDestPitchBytes	Pitch of the destination surface
	area							An SGPRect, the area to darken

*********************************************************************************************/
BOOLEAN Blt16BPPBufferShadowRect(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, SGPRect *area)
{
INT32	width, height;
UINT32 LineSkip;
UINT16 *DestPtr;

	// Assertions
	Assert( pBuffer != NULL );

	// Clipping
	if( area->iLeft < ClippingRect.iLeft )
		area->iLeft = ClippingRect.iLeft;
	if( area->iTop < ClippingRect.iTop )
		area->iTop = ClippingRect.iTop;
	if( area->iRight >= ClippingRect.iRight )
		area->iRight = ClippingRect.iRight - 1;
	if( area->iBottom >= ClippingRect.iBottom )
		area->iBottom = ClippingRect.iBottom - 1;
	//CHECKF(area->iLeft >= ClippingRect.iLeft );
	//CHECKF(area->iTop >= ClippingRect.iTop );
	//CHECKF(area->iRight <= ClippingRect.iRight );
	//CHECKF(area->iBottom <= ClippingRect.iBottom );

	DestPtr=(pBuffer+(area->iTop*(uiDestPitchBYTES/2))+area->iLeft);
	width=area->iRight-area->iLeft+1;
	height=area->iBottom-area->iTop+1;
	LineSkip=(uiDestPitchBYTES-(width*2));

	CHECKF(width >=1);
	CHECKF(height >=1);

	for (INT32 i = 0; i < height; i++)
	{
		for (INT32 j = 0; j < width; j++)
		{
			*DestPtr = ShadeTable[*DestPtr];
			DestPtr++;
		}
		DestPtr = (UINT16 *)((UINT8 *)DestPtr + LineSkip);
	}

	return(TRUE);
}


/**********************************************************************************************
	Blt16BPPBufferShadowRect

		Darkens a rectangular area by 25%. This blitter is used by ShadowVideoObjectRect.

	pBuffer						Pointer to a 16BPP buffer
	uiDestPitchBytes	Pitch of the destination surface
	area							An SGPRect, the area to darken

*********************************************************************************************/
BOOLEAN Blt16BPPBufferShadowRectAlternateTable(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, SGPRect *area)
{
INT32	width, height;
UINT32 LineSkip;
UINT16 *DestPtr;

	// Assertions
	Assert( pBuffer != NULL );

	// Clipping
	if( area->iLeft < ClippingRect.iLeft )
		area->iLeft = ClippingRect.iLeft;
	if( area->iTop < ClippingRect.iTop )
		area->iTop = ClippingRect.iTop;
	if( area->iRight >= ClippingRect.iRight )
		area->iRight = ClippingRect.iRight - 1;
	if( area->iBottom >= ClippingRect.iBottom )
		area->iBottom = ClippingRect.iBottom - 1;
	//CHECKF(area->iLeft >= ClippingRect.iLeft );
	//CHECKF(area->iTop >= ClippingRect.iTop );
	//CHECKF(area->iRight <= ClippingRect.iRight );
	//CHECKF(area->iBottom <= ClippingRect.iBottom );

	DestPtr=(pBuffer+(area->iTop*(uiDestPitchBYTES/2))+area->iLeft);
	width=area->iRight-area->iLeft+1;
	height=area->iBottom-area->iTop+1;
	LineSkip=(uiDestPitchBYTES-(width*2));

	CHECKF(width >=1);
	CHECKF(height >=1);

	for (INT32 i = 0; i < height; i++)
	{
		for (INT32 j = 0; j < width; j++)
		{
			*DestPtr = IntensityTable[*DestPtr];
			DestPtr++;
		}
		DestPtr = (UINT16 *)((UINT8 *)DestPtr + LineSkip);
	}

	return(TRUE);
}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferMonoShadow

	Uses a bitmap an 8BPP template for blitting. Anywhere a 1 appears in the bitmap, a shadow
	is blitted to the destination (a black pixel). Any other value above zero is considered a
	forground color, and zero is background. If the parameter for the background color is zero,
	transparency is used for the background.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferMonoShadow( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, UINT16 usForeground, UINT16 usBackground)
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	// ETRLE walker; mono-shadow coloring (faithful to asm):
	//   src==0 -> usBackground (if nonzero), src>=1 -> black shadow (0)
	for (UINT32 i = 0; i < usHeight; i++)
	{
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80)
			{
				INT32 n = (INT32)(ctl & 0x7F);
				if (usBackground != 0)
				{
					while (n-- > 0) { *(UINT16 *)DestPtr = usBackground; DestPtr += 2; }
				}
				else
				{
					DestPtr += n * 2;
				}
				continue;
			}
			if (ctl == 0x00)
				break;
			while (ctl-- > 0)
			{
				UINT8 pix = *SrcPtr++;
				if (pix == 0)
				{
					if (usBackground != 0)
						*(UINT16 *)DestPtr = usBackground;
				}
				else
				{
					*(UINT16 *)DestPtr = 0;  // black shadow
				}
				DestPtr += 2;
			}
		}
		DestPtr += LineSkip;
	}

	return(TRUE);

}

/*
BOOLEAN Blt8BPPDataTo16BPPBufferFullTransparent( HVOBJECT hDestVObject, HVOBJECT hSrcVObject, UINT16 usX, UINT16 usY, SGPRect *srcRect )
{
	UINT32 uiSrcStart, uiDestStart, uiNumLines, uiLineSize;
//	UINT32 rows, cols;
	UINT8 *pSrc; //, *pSrcTemp;
	UINT16 *pDest; //*pDestTemp,
	UINT32	uiSrcPitch, uiDestPitch;
	UINT16 usEffectiveSrcWidth;
	UINT16 usEffectiveDestWidth;
	UINT16 us16BPPSrcTransColor;
	UINT16 us16BPPDestTransColor;
//	UINT16 us16BPPValue;
	UINT32 count;
	UINT8	maskcolor;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( hDestVObject != NULL );

	// Validations
	CHECKF( usX >= 0 );
	CHECKF( usY >= 0 );
	CHECKF( srcRect->iRight > srcRect->iLeft );
	CHECKF( srcRect->iBottom > srcRect->iTop );

	p16BPPPalette = hSrcVObject->p16BPPPalette;
	CHECKF( p16BPPPalette != NULL );

	// Lock Data
	pSrc = LockVideoObjectBuffer( hSrcVObject, &uiSrcPitch );

	// Effective width ( in PIXELS ) is Pitch ( in bytes ) converted to pitch ( IN PIXELS )
	usEffectiveSrcWidth = (UINT16)( uiSrcPitch / ( hSrcVObject->ubBitDepth / 8 ) );

	pDest = (UINT16*)LockVideoObjectBuffer( hDestVObject, &uiDestPitch );

	// Effective width ( in PIXELS ) is Pitch ( in bytes ) converted to pitch ( IN PIXELS )
	usEffectiveDestWidth = (UINT16)( uiDestPitch / ( hDestVObject->ubBitDepth / 8 ) );

	// Determine memcopy coordinates
	uiSrcStart = srcRect->iTop * usEffectiveSrcWidth + srcRect->iLeft;
	uiDestStart = usY * usEffectiveDestWidth + usX;
	uiNumLines = ( srcRect->iBottom - srcRect->iTop );
	uiLineSize = ( srcRect->iRight - srcRect->iLeft );

	CHECKF( hDestVObject->usWidth >= uiLineSize );
	CHECKF( hDestVObject->usHeight >= uiNumLines );

	// Find 16 BPP transparent color
	us16BPPSrcTransColor = Get16BPPColor( hSrcVObject->TransparentColor );
	for(count=0; (count < 256) && (p16BPPPalette[count]!=us16BPPSrcTransColor); count++);

	if(count==256)
	{
		DebugMsg(TOPIC_VIDEOOBJECT, DBG_LEVEL_2, String( "Transparency color does not exist in palette table for source object" ));
		maskcolor=0;
	}
	else
			maskcolor=(UINT8)count;

	us16BPPDestTransColor = Get16BPPColor( hDestVObject->TransparentColor );

	// Convert to Pixel specification
	pDest = pDest + uiDestStart;
	pSrc =	pSrc + uiSrcStart;

	for (UINT32 y = 0; y < uiNumLines; y++)
	{
		for (INT32 x = (INT32)uiLineSize - 1; x >= 0; x--)
		{
			if (pDest[x] != us16BPPDestTransColor && pSrc[x] != maskcolor)
			{
				pDest[x] = p16BPPPalette[pSrc[x]];
			}
		}
		pSrc += uiSrcPitch;
		pDest = (UINT16*)((UINT8*)pDest + uiDestPitch);
	}

	ReleaseVideoObjectBuffer( hSrcVObject );
	ReleaseVideoObjectBuffer( hDestVObject );

	return( TRUE );

}	*/




// UTILITY FUNCTIONS FOR BLITTING
/*
BOOLEAN ClipReleatedSrcAndDestRectangles( HVOBJECT hDestVObject, HVOBJECT hSrcVObject, RECT *DestRect, RECT *SrcRect )
{

	Assert( hDestVObject != NULL );
	Assert( hSrcVObject != NULL );

	// Check for invalid start positions and clip by ignoring blit
	if ( DestRect->iLeft >= hDestVObject->usWidth || DestRect->iTop >= hDestVObject->usHeight )
	{
		return( FALSE );
	}

	if ( SrcRect->iLeft >= hSrcVObject->usWidth || SrcRect->iTop >= hSrcVObject->usHeight )
	{
		return( FALSE );
	}

	// For overruns
	// Clip destination rectangles
	if ( DestRect->iRight > hDestVObject->usWidth )
	{
		// Both have to be modified or by default streching occurs
		DestRect->iRight = hDestVObject->usWidth;
		SrcRect->iRight = SrcRect->iLeft + ( DestRect->iRight - DestRect->iLeft );
	}
	if ( DestRect->iBottom > hDestVObject->usHeight )
	{
		// Both have to be modified or by default streching occurs
		DestRect->iBottom = hDestVObject->usHeight;
		SrcRect->iBottom = SrcRect->iTop + ( DestRect->iBottom - DestRect->iTop );
	}

	// Clip src rectangles
	if ( SrcRect->iRight > hSrcVObject->usWidth )
	{
		// Both have to be modified or by default streching occurs
		SrcRect->iRight = hSrcVObject->usWidth;
		DestRect->iRight = DestRect->iLeft	+ ( SrcRect->iRight - SrcRect->iLeft );
	}
	if ( SrcRect->iBottom > hSrcVObject->usHeight )
	{
		// Both have to be modified or by default streching occurs
		SrcRect->iBottom = hSrcVObject->usHeight;
		DestRect->iBottom = DestRect->iTop + ( SrcRect->iBottom - SrcRect->iTop );
	}

	// For underruns
	// Clip destination rectangles
	if ( DestRect->iLeft < 0 )
	{
		// Both have to be modified or by default streching occurs
		DestRect->iLeft = 0;
		SrcRect->iLeft = SrcRect->iRight - ( DestRect->iRight - DestRect->iLeft );
	}
	if ( DestRect->iTop < 0 )
	{
		// Both have to be modified or by default streching occurs
		DestRect->iTop = 0;
		SrcRect->iTop = SrcRect->iBottom - ( DestRect->iBottom - DestRect->iTop );
	}

	// Clip src rectangles
	if ( SrcRect->iLeft < 0 )
	{
		// Both have to be modified or by default streching occurs
		SrcRect->iLeft = 0;
		DestRect->iLeft = DestRect->iRight	- ( SrcRect->iRight - SrcRect->iLeft );
	}
	if ( SrcRect->iTop < 0 )
	{
		// Both have to be modified or by default streching occurs
		SrcRect->iTop = 0;
		DestRect->iTop = DestRect->iBottom - ( SrcRect->iBottom - SrcRect->iTop );
	}

	return( TRUE );
}


BOOLEAN FillSurface( HVOBJECT hDestVObject, blt_fx *pBltFx )
{
	DDBLTFX				BlitterFX;

	Assert( hDestVObject != NULL );
	CHECKF( pBltFx != NULL );

	BlitterFX.dwSize = sizeof( DDBLTFX );
	BlitterFX.dwFillColor = pBltFx->ColorFill;

	DDBltSurface( (LPDIRECTDRAWSURFACE2)hDestVObject->pSurfaceData, NULL, NULL, NULL, DDBLT_COLORFILL, &BlitterFX );

	if ( hDestVObject->fFlags & VOBJECT_VIDEO_MEM_USAGE && !hDestVObject->fFlags & VOBJECT_RESERVED_SURFACE )
	{
		UpdateBackupSurface( hDestVObject );
	}

	return( TRUE );
}

BOOLEAN FillSurfaceRect( HVOBJECT hDestVObject, blt_fx *pBltFx )
{
	DDBLTFX				BlitterFX;

	Assert( hDestVObject != NULL );
	CHECKF( pBltFx != NULL );

	BlitterFX.dwSize = sizeof( DDBLTFX );
	BlitterFX.dwFillColor = pBltFx->ColorFill;

	DDBltSurface( (LPDIRECTDRAWSURFACE2)hDestVObject->pSurfaceData, (LPRECT)&(pBltFx->FillRect), NULL, NULL, DDBLT_COLORFILL, &BlitterFX );

	if ( hDestVObject->fFlags & VOBJECT_VIDEO_MEM_USAGE && !hDestVObject->fFlags & VOBJECT_RESERVED_SURFACE )
	{
		UpdateBackupSurface( hDestVObject );
	}

	return( TRUE );
}


BOOLEAN BltVObjectUsingDD( HVOBJECT hDestVObject, HVOBJECT hSrcVObject, UINT32 fBltFlags, INT32 iDestX, INT32 iDestY, RECT *SrcRect )
{
	UINT32		uiDDFlags;
	RECT			DestRect;

	// Blit using the correct blitter
	if ( fBltFlags & VO_BLT_FAST )
	{

		// Validations
		CHECKF( iDestX >= 0 );
		CHECKF( iDestY >= 0 );

		// Default flags
		uiDDFlags = 0;

		// Convert flags into DD flags, ( for transparency use, etc )
		if ( fBltFlags & VO_BLT_USECOLORKEY )
		{
			uiDDFlags != DDBLTFAST_SRCCOLORKEY;
		}

		// Convert flags into DD flags, ( for transparency use, etc )
		if ( fBltFlags & VO_BLT_USEDESTCOLORKEY )
		{
			uiDDFlags != DDBLTFAST_DESTCOLORKEY;
		}

		if ( uiDDFlags == 0 )
		{
			// Default here is no colorkey
			uiDDFlags = DDBLTFAST_NOCOLORKEY;
		}

		DDBltFastSurface( (LPDIRECTDRAWSURFACE2)hDestVObject->pSurfaceData, iDestX, iDestY, (LPDIRECTDRAWSURFACE2)hSrcVObject->pSurfaceData, SrcRect, uiDDFlags );

	}
	else
	{
		// Normal, specialized blit for clipping, etc

		// Default flags
		uiDDFlags = DDBLT_WAIT;

		// Convert flags into DD flags, ( for transparency use, etc )
		if ( fBltFlags & VO_BLT_USECOLORKEY )
		{
			uiDDFlags |= DDBLT_KEYSRC;
		}

		// Setup dest rectangle
		DestRect.top =	(int)iDestY;
		DestRect.left = (int)iDestX;
		DestRect.bottom = (int)iDestY + ( SrcRect->iBottom - SrcRect->iTop );
		DestRect.right = (int)iDestX + ( SrcRect->iRight - SrcRect->iLeft );

		// Do Clipping of rectangles
		if ( !ClipReleatedSrcAndDestRectangles( hDestVObject, hSrcVObject, &DestRect, SrcRect ) )
		{
			// Returns false because dest start is > dest size
			return( TRUE );
		}

		DDBltSurface( (LPDIRECTDRAWSURFACE2)hDestVObject->pSurfaceData, &DestRect, (LPDIRECTDRAWSURFACE2)hSrcVObject->pSurfaceData,
							SrcRect, uiDDFlags, NULL );

	}

	// Update backup surface with new data
	if ( hDestVObject->fFlags & VOBJECT_VIDEO_MEM_USAGE && !hDestVObject->fFlags & VOBJECT_RESERVED_SURFACE )
	{
		UpdateBackupSurface( hDestVObject );
	}

	return( TRUE );
}


// Blt to backup buffer
BOOLEAN UpdateBackupSurface( HVOBJECT hVObject )
{
	RECT		aRect;

	// Assertions
	Assert( hVObject != NULL );

	// Validations
	CHECKF( hVObject->pSavedSurfaceData != NULL );

	aRect.top = (int)0;
	aRect.left = (int)0;
	aRect.bottom = (int)hVObject->usHeight;
	aRect.right = (int)hVObject->usWidth;

	// Copy all contents into backup buffer
	DDBltFastSurface( (LPDIRECTDRAWSURFACE2)hVObject->pSurfaceData, 0, 0, (LPDIRECTDRAWSURFACE2)hVObject->pSavedSurfaceData, &aRect, DDBLTFAST_NOCOLORKEY );

	return( TRUE );

}

*/


BOOLEAN FillRect16BPP(UINT16 *pBuffer, UINT32 uiDestPitchBYTES, INT32 x1, INT32 y1, INT32 x2, INT32 y2, UINT16 color)
{
	if (pBuffer == NULL || uiDestPitchBYTES < 2)
	{
		return FALSE;
	}

	if (x2 <= x1 || y2 <= y1)
	{
		return FALSE;
	}

	INT32 maxWidth = (INT32)(uiDestPitchBYTES / 2) - 1;
	INT32 maxHeight = (SCREEN_HEIGHT > 0) ? (INT32)(SCREEN_HEIGHT - 1) : 4096;

	INT32 x1real = __max(0, x1);
	INT32 x2real = __min(maxWidth, x2);
	INT32 y1real = __max(0, y1);
	INT32 y2real = __min(maxHeight, y2);

	if (x1real > x2real || y1real > y2real)
	{
		return TRUE;
	}

	UINT32 linelength = (UINT32)(x2real - x1real + 1);
	UINT32 pitchPixels = uiDestPitchBYTES / 2;

	for (INT32 y = y1real; y <= y2real; y++)
	{
		UINT16 *row = pBuffer + (y * pitchPixels) + x1real;
		std::fill_n(row, linelength, color);
	}

	return TRUE;
}


/**********************************************************************************************
 BltIsClippedOrOffScreen

	Determines whether a given blit will need clipping or not. Returns TRUE/FALSE.

**********************************************************************************************/
CHAR8 BltIsClippedOrOffScreen( HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion )
{
	UINT32 usHeight, usWidth;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}


	// Calculate rows hanging off each side of the screen
	gLeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	gRightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	gTopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	gBottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	gfUsePreCalcSkips = TRUE;

	// check if whole thing is clipped
	if((gLeftSkip >=(INT32)usWidth) || (gRightSkip >=(INT32)usWidth))
		return(-1 );

	// check if whole thing is clipped
	if((gTopSkip >=(INT32)usHeight) || (gBottomSkip >=(INT32)usHeight))
		return(-1 );


	if ( gLeftSkip )
		return( TRUE );

	if ( gRightSkip )
		return( TRUE );

	if ( gTopSkip )
		return( TRUE );

	if ( gBottomSkip )
		return( TRUE );


	return(FALSE);
}




// Blt8BPPDataTo16BPPBufferOutline
// ATE New blitter for rendering a differrent color for value 254. Can be transparent if fDoOutline is FALSE
BOOLEAN Blt8BPPDataTo16BPPBufferOutline( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, INT16 s16BPPColor, BOOLEAN fDoOutline )
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	UINT16 *p16BPPPalette = hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent;
	if (p16BPPPalette == NULL) p16BPPPalette = hSrcVObject->pShades[0];
	if (p16BPPPalette == NULL) return(FALSE);

	// ETRLE walker; outline coloring: src==254 -> s16BPPColor (if fDoOutline), else palette
	for (UINT32 i = 0; i < usHeight; i++)
	{
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80)
			{
				DestPtr += (ctl & 0x7F) * 2;
				continue;
			}
			if (ctl == 0x00)
				break;
			while (ctl-- > 0)
			{
				UINT8 pix = *SrcPtr++;
				if (pix == 254)
				{
					if (fDoOutline)
						*(UINT16 *)DestPtr = (UINT16)s16BPPColor;
				}
				else
				{
					*(UINT16 *)DestPtr = p16BPPPalette[pix];
				}
				DestPtr += 2;
			}
		}
		DestPtr += LineSkip;
	}

	return(TRUE);

}


// ATE New blitter for rendering a differrent color for value 254. Can be transparent if fDoOutline is FALSE
BOOLEAN Blt8BPPDataTo16BPPBufferOutlineClip( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, INT16 s16BPPColor, BOOLEAN fDoOutline, SGPRect *clipregion )
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	UINT16 *p16BPPPalette = hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent;
	if (p16BPPPalette == NULL) p16BPPPalette = hSrcVObject->pShades[0];
	if (p16BPPPalette == NULL) return(FALSE);

	// ETRLE walker with clipping; outline coloring:
	//   src==254 -> s16BPPColor (if fDoOutline), else palette
	INT32 LSCount = 0;
	INT32 Unblitted = 0;

	// TopSkipLoop: skip TopSkip full lines
	for (INT32 iTop = 0; iTop < TopSkip; iTop++)
	{
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80) continue;      // transparent run: no data bytes
			if (ctl == 0x00) break;        // end of line
			SrcPtr += ctl;                 // opaque run: skip data bytes
		}
	}

	// per-line blit
	for (INT32 iLine = 0; iLine < BlitHeight; iLine++)
	{
		INT32 left = LeftSkip;
		Unblitted = 0;
		LSCount = 0;

		if (left > 0)
		{
			// LeftSkipLoop: consume LeftSkip pixels of the line
			for (;;)
			{
				UINT8 ctl = *SrcPtr++;
				if (ctl & 0x80)
				{
					INT32 n = (INT32)(ctl & 0x7F);
					if (n == left) { left = 0; break; }          // je BlitLineSetup
					if (n < left) { left -= n; continue; }       // jb LSTrans1
					n -= left; left = 0;                          // partial transparent run
					LSCount = BlitLength; Unblitted = 0;
					if (n > LSCount) n = LSCount;
					LSCount -= n;
					DestPtr += n * 2;
					goto BlitDispatch;
				}
				if (ctl == 0x00) { left = 0; break; }            // EOL (defensive)
				{
					INT32 r = (INT32)ctl;
					if (r == left) { SrcPtr += r; left = 0; break; }   // je LSSkip2
					if (r < left) { SrcPtr += r; left -= r; continue; } // jb LSSkip1
					// partial opaque run crossing into the blit zone
					INT32 skip = left; left = 0;
					SrcPtr += skip;
					INT32 run = r - skip;
					LSCount = BlitLength; Unblitted = 0;
					if (run > LSCount) { Unblitted = run - LSCount; run = LSCount; }
					LSCount -= run;
					while (run-- > 0)
					{
						UINT8 pix = *SrcPtr++;
						if (pix == 254)
						{
							if (fDoOutline) *(UINT16 *)DestPtr = (UINT16)s16BPPColor;
						}
						else
						{
							*(UINT16 *)DestPtr = p16BPPPalette[pix];
						}
						DestPtr += 2;
					}
					SrcPtr += Unblitted;
					Unblitted = 0;
					goto BlitDispatch;
				}
			}
		}

		LSCount = BlitLength;              // BlitLineSetup

BlitDispatch:
		while (LSCount > 0)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80)
			{
				INT32 n = (INT32)(ctl & 0x7F);   // BlitTransparent
				if (n > LSCount) n = LSCount;
				LSCount -= n;
				DestPtr += n * 2;
				continue;
			}
			if (ctl == 0x00)                 // EOL before BlitLength pixels
			{
				DestPtr += LSCount * 2;
				LSCount = 0;
				break;
			}
			{                                // BlitNonTransLoop
				INT32 run = (INT32)ctl;
				if (run > LSCount) { Unblitted = run - LSCount; run = LSCount; }
				LSCount -= run;
				while (run-- > 0)
				{
					UINT8 pix = *SrcPtr++;
					if (pix == 254)
					{
						if (fDoOutline) *(UINT16 *)DestPtr = (UINT16)s16BPPColor;
					}
					else
					{
						*(UINT16 *)DestPtr = p16BPPPalette[pix];
					}
					DestPtr += 2;
				}
				SrcPtr += Unblitted;
				Unblitted = 0;
			}
		}

		// RightSkipLoop: skip to end-of-line marker
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl == 0x00) break;
		}

		if (iLine + 1 < BlitHeight) DestPtr += LineSkip;
	}

	return(TRUE);

}


BOOLEAN Blt8BPPDataTo16BPPBufferOutlineZClip( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, INT16 s16BPPColor, BOOLEAN fDoOutline, SGPRect *clipregion )
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);

	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	UINT16 *p16BPPPalette = hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent;
	if (p16BPPPalette == NULL) p16BPPPalette = hSrcVObject->pShades[0];
	if (p16BPPPalette == NULL) return(FALSE);

	// ETRLE walker with clipping and Z-buffer; outline coloring:
	//   Z test: draw when usZValue >= zCur; src==254 -> s16BPPColor (if fDoOutline, no Z write), else palette + Z write
	INT32 LSCount = 0;
	INT32 Unblitted = 0;

	// TopSkipLoop: skip TopSkip full lines
	for (INT32 iTop = 0; iTop < TopSkip; iTop++)
	{
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80) continue;      // transparent run: no data bytes
			if (ctl == 0x00) break;        // end of line
			SrcPtr += ctl;                 // opaque run: skip data bytes
		}
	}

	// per-line blit
	for (INT32 iLine = 0; iLine < BlitHeight; iLine++)
	{
		INT32 left = LeftSkip;
		Unblitted = 0;
		LSCount = 0;

		if (left > 0)
		{
			// LeftSkipLoop: consume LeftSkip pixels of the line
			for (;;)
			{
				UINT8 ctl = *SrcPtr++;
				if (ctl & 0x80)
				{
					INT32 n = (INT32)(ctl & 0x7F);
					if (n == left) { left = 0; break; }          // je BlitLineSetup
					if (n < left) { left -= n; continue; }       // jb LSTrans1
					n -= left; left = 0;                          // partial transparent run
					LSCount = BlitLength; Unblitted = 0;
					if (n > LSCount) n = LSCount;
					LSCount -= n;
					DestPtr += n * 2;
					ZPtr += n * 2;
					goto BlitDispatch;
				}
				if (ctl == 0x00) { left = 0; break; }            // EOL (defensive)
				{
					INT32 r = (INT32)ctl;
					if (r == left) { SrcPtr += r; left = 0; break; }   // je LSSkip2
					if (r < left) { SrcPtr += r; left -= r; continue; } // jb LSSkip1
					// partial opaque run crossing into the blit zone
					INT32 skip = left; left = 0;
					SrcPtr += skip;
					INT32 run = r - skip;
					LSCount = BlitLength; Unblitted = 0;
					if (run > LSCount) { Unblitted = run - LSCount; run = LSCount; }
					LSCount -= run;
					while (run-- > 0)
					{
						UINT8 pix = *SrcPtr++;
						if (usZValue >= *(UINT16 *)ZPtr)
						{
							if (pix == 254)
							{
								if (fDoOutline) *(UINT16 *)DestPtr = (UINT16)s16BPPColor;
							}
							else
							{
								*(UINT16 *)ZPtr = usZValue;
								*(UINT16 *)DestPtr = p16BPPPalette[pix];
							}
						}
						DestPtr += 2;
						ZPtr += 2;
					}
					SrcPtr += Unblitted;
					Unblitted = 0;
					goto BlitDispatch;
				}
			}
		}

		LSCount = BlitLength;              // BlitLineSetup

BlitDispatch:
		while (LSCount > 0)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80)
			{
				INT32 n = (INT32)(ctl & 0x7F);   // BlitTransparent
				if (n > LSCount) n = LSCount;
				LSCount -= n;
				DestPtr += n * 2;
				ZPtr += n * 2;
				continue;
			}
			if (ctl == 0x00)                 // EOL before BlitLength pixels
			{
				DestPtr += LSCount * 2;
				ZPtr += LSCount * 2;
				LSCount = 0;
				break;
			}
			{                                // BlitNonTransLoop
				INT32 run = (INT32)ctl;
				if (run > LSCount) { Unblitted = run - LSCount; run = LSCount; }
				LSCount -= run;
				while (run-- > 0)
				{
					UINT8 pix = *SrcPtr++;
					if (usZValue >= *(UINT16 *)ZPtr)
					{
						if (pix == 254)
						{
							if (fDoOutline) *(UINT16 *)DestPtr = (UINT16)s16BPPColor;
						}
						else
						{
							*(UINT16 *)ZPtr = usZValue;
							*(UINT16 *)DestPtr = p16BPPPalette[pix];
						}
					}
					DestPtr += 2;
					ZPtr += 2;
				}
				SrcPtr += Unblitted;
				Unblitted = 0;
			}
		}

		// RightSkipLoop: skip to end-of-line marker
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl == 0x00) break;
		}

		if (iLine + 1 < BlitHeight)
		{
			DestPtr += LineSkip;
			ZPtr += LineSkip;
		}
	}

	return(TRUE);

}


BOOLEAN Blt8BPPDataTo16BPPBufferOutlineZPixelateObscuredClip( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, INT16 s16BPPColor, BOOLEAN fDoOutline, SGPRect *clipregion )
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;
	UINT32 uiLineFlag;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);

	LineSkip=(uiDestPitchBYTES-(BlitLength*2));
	uiLineFlag=(iTempY&1);

	UINT16 *p16BPPPalette = hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent;
	if (p16BPPPalette == NULL) p16BPPPalette = hSrcVObject->pShades[0];
	if (p16BPPPalette == NULL) return(FALSE);

	// ETRLE walker with clipping, Z-buffer, pixelate/obscured checker and outline coloring:
	//   Z pass: write Z, draw (outline color for src==254 if fDoOutline, else palette)
	//   Z fail: draw only on parity match; Z written on even line-flag rows (and always for non-outline)
	INT32 LSCount = 0;
	INT32 Unblitted = 0;

	// TopSkipLoop: skip TopSkip full lines
	for (INT32 iTop = 0; iTop < TopSkip; iTop++)
	{
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80) continue;      // transparent run: no data bytes
			if (ctl == 0x00) break;        // end of line
			SrcPtr += ctl;                 // opaque run: skip data bytes
		}
	}

	// per-line blit
	for (INT32 iLine = 0; iLine < BlitHeight; iLine++)
	{
		INT32 left = LeftSkip;
		Unblitted = 0;
		LSCount = 0;

		if (left > 0)
		{
			// LeftSkipLoop: consume LeftSkip pixels of the line
			for (;;)
			{
				UINT8 ctl = *SrcPtr++;
				if (ctl & 0x80)
				{
					INT32 n = (INT32)(ctl & 0x7F);
					if (n == left) { left = 0; break; }          // je BlitLineSetup
					if (n < left) { left -= n; continue; }       // jb LSTrans1
					n -= left; left = 0;                          // partial transparent run
					LSCount = BlitLength; Unblitted = 0;
					if (n > LSCount) n = LSCount;
					LSCount -= n;
					DestPtr += n * 2;
					ZPtr += n * 2;
					goto BlitDispatch;
				}
				if (ctl == 0x00) { left = 0; break; }            // EOL (defensive)
				{
					INT32 r = (INT32)ctl;
					if (r == left) { SrcPtr += r; left = 0; break; }   // je LSSkip2
					if (r < left) { SrcPtr += r; left -= r; continue; } // jb LSSkip1
					// partial opaque run crossing into the blit zone
					INT32 skip = left; left = 0;
					SrcPtr += skip;
					INT32 run = r - skip;
					LSCount = BlitLength; Unblitted = 0;
					if (run > LSCount) { Unblitted = run - LSCount; run = LSCount; }
					LSCount -= run;
					while (run-- > 0)
					{
						UINT8 pix = *SrcPtr++;
						const BOOLEAN fParityOK = ( ( ( (size_t)DestPtr ) >> 1 ) & 1u ) == ( uiLineFlag & 1u );
						if ( usZValue >= *(UINT16 *)ZPtr )
						{
							*(UINT16 *)ZPtr = usZValue;
							if ( pix == 254 )
							{
								if ( fDoOutline ) *(UINT16 *)DestPtr = (UINT16)s16BPPColor;
							}
							else
							{
								*(UINT16 *)ZPtr = usZValue;
								*(UINT16 *)DestPtr = p16BPPPalette[pix];
							}
						}
						else if ( fParityOK )
						{
							if ( !( uiLineFlag & 1u ) ) *(UINT16 *)ZPtr = usZValue;
							if ( pix == 254 )
							{
								if ( fDoOutline ) *(UINT16 *)DestPtr = (UINT16)s16BPPColor;
							}
							else
							{
								*(UINT16 *)ZPtr = usZValue;
								*(UINT16 *)DestPtr = p16BPPPalette[pix];
							}
						}
						DestPtr += 2;
						ZPtr += 2;
					}
					SrcPtr += Unblitted;
					Unblitted = 0;
					goto BlitDispatch;
				}
			}
		}

		LSCount = BlitLength;              // BlitLineSetup

BlitDispatch:
		while (LSCount > 0)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80)
			{
				INT32 n = (INT32)(ctl & 0x7F);   // BlitTransparent
				if (n > LSCount) n = LSCount;
				LSCount -= n;
				DestPtr += n * 2;
				ZPtr += n * 2;
				continue;
			}
			if (ctl == 0x00)                 // EOL before BlitLength pixels
			{
				DestPtr += LSCount * 2;
				ZPtr += LSCount * 2;
				LSCount = 0;
				break;
			}
			{                                // BlitNonTransLoop
				INT32 run = (INT32)ctl;
				if (run > LSCount) { Unblitted = run - LSCount; run = LSCount; }
				LSCount -= run;
				while (run-- > 0)
				{
					UINT8 pix = *SrcPtr++;
					const BOOLEAN fParityOK = ( ( ( (size_t)DestPtr ) >> 1 ) & 1u ) == ( uiLineFlag & 1u );
					if ( usZValue >= *(UINT16 *)ZPtr )
					{
						*(UINT16 *)ZPtr = usZValue;
						if ( pix == 254 )
						{
							if ( fDoOutline ) *(UINT16 *)DestPtr = (UINT16)s16BPPColor;
						}
						else
						{
							*(UINT16 *)ZPtr = usZValue;
							*(UINT16 *)DestPtr = p16BPPPalette[pix];
						}
					}
					else if ( fParityOK )
					{
						if ( !( uiLineFlag & 1u ) ) *(UINT16 *)ZPtr = usZValue;
						if ( pix == 254 )
						{
							if ( fDoOutline ) *(UINT16 *)DestPtr = (UINT16)s16BPPColor;
						}
						else
						{
							*(UINT16 *)ZPtr = usZValue;
							*(UINT16 *)DestPtr = p16BPPPalette[pix];
						}
					}
					DestPtr += 2;
					ZPtr += 2;
				}
				SrcPtr += Unblitted;
				Unblitted = 0;
			}
		}

		// RightSkipLoop: skip to end-of-line marker
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl == 0x00) break;
		}

		if (iLine + 1 < BlitHeight)
		{
			DestPtr += LineSkip;
			ZPtr += LineSkip;
			uiLineFlag ^= 1;
		}
	}

	return(TRUE);

}



BOOLEAN Blt8BPPDataTo16BPPBufferOutlineShadow( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex )
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	// ETRLE walker; outline shadow: src==254 -> skip, else dest = ShadeTable[dest]
	for (UINT32 i = 0; i < usHeight; i++)
	{
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80)
			{
				DestPtr += (ctl & 0x7F) * 2;
				continue;
			}
			if (ctl == 0x00)
				break;
			while (ctl-- > 0)
			{
				UINT8 pix = *SrcPtr++;
				if (pix != 254)
					*(UINT16 *)DestPtr = ShadeTable[*(UINT16 *)DestPtr];
				DestPtr += 2;
			}
		}
		DestPtr += LineSkip;
	}

	return(TRUE);

}



BOOLEAN Blt8BPPDataTo16BPPBufferOutlineShadowClip( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion )
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	// ETRLE walker with clipping; outline shadow: every passing pixel is darkened
	//   (dest = ShadeTable[dest]); the asm's TopSkip has an outline(254) quirk
	INT32 LSCount = 0;
	INT32 Unblitted = 0;

	// TopSkipLoop: skip TopSkip full lines
	for (INT32 iTop = 0; iTop < TopSkip; iTop++)
	{
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80) continue;      // transparent run: no data bytes
			if (ctl == 0x00) break;        // end of line
			// opaque run: asm checks the first data byte for outline (254)
			UINT8 first = *SrcPtr;
			if (first == 254)
			{
				// asm quirk: the first data byte is re-read as a ctl byte
				// (254 = transparent run of 126); remaining data bytes are
				// misinterpreted as ctl bytes. Faithful to the original walker.
				continue;
			}
			SrcPtr += first;   // asm quirk: skips first_data_byte, not the run length
		}
	}

	// per-line blit
	for (INT32 iLine = 0; iLine < BlitHeight; iLine++)
	{
		INT32 left = LeftSkip;
		Unblitted = 0;
		LSCount = 0;

		if (left > 0)
		{
			// LeftSkipLoop: consume LeftSkip pixels of the line
			for (;;)
			{
				UINT8 ctl = *SrcPtr++;
				if (ctl & 0x80)
				{
					INT32 n = (INT32)(ctl & 0x7F);
					if (n == left) { left = 0; break; }          // je BlitLineSetup
					if (n < left) { left -= n; continue; }       // jb LSTrans1
					n -= left; left = 0;                          // partial transparent run
					LSCount = BlitLength; Unblitted = 0;
					if (n > LSCount) n = LSCount;
					LSCount -= n;
					DestPtr += n * 2;
					goto BlitDispatch;
				}
				if (ctl == 0x00) { left = 0; break; }            // EOL (defensive)
				{
					INT32 r = (INT32)ctl;
					if (r == left) { SrcPtr += r; left = 0; break; }   // je LSSkip2
					if (r < left) { SrcPtr += r; left -= r; continue; } // jb LSSkip1
					// partial opaque run crossing into the blit zone
					INT32 skip = left; left = 0;
					SrcPtr += skip;
					INT32 run = r - skip;
					LSCount = BlitLength; Unblitted = 0;
					if (run > LSCount) { Unblitted = run - LSCount; run = LSCount; }
					LSCount -= run;
					while (run-- > 0)
					{
						*(UINT16 *)DestPtr = ShadeTable[*(UINT16 *)DestPtr];
						SrcPtr++;
						DestPtr += 2;
					}
					SrcPtr += Unblitted;
					Unblitted = 0;
					goto BlitDispatch;
				}
			}
		}

		LSCount = BlitLength;              // BlitLineSetup

BlitDispatch:
		while (LSCount > 0)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80)
			{
				INT32 n = (INT32)(ctl & 0x7F);   // BlitTransparent
				if (n > LSCount) n = LSCount;
				LSCount -= n;
				DestPtr += n * 2;
				continue;
			}
			if (ctl == 0x00)                 // EOL before BlitLength pixels
			{
				DestPtr += LSCount * 2;
				LSCount = 0;
				break;
			}
			{                                // BlitNonTransLoop
				INT32 run = (INT32)ctl;
				if (run > LSCount) { Unblitted = run - LSCount; run = LSCount; }
				LSCount -= run;
				while (run-- > 0)
				{
					*(UINT16 *)DestPtr = ShadeTable[*(UINT16 *)DestPtr];
					SrcPtr++;
					DestPtr += 2;
				}
				SrcPtr += Unblitted;
				Unblitted = 0;
			}
		}

		// RightSkipLoop: skip to end-of-line marker
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl == 0x00) break;
		}

		if (iLine + 1 < BlitHeight) DestPtr += LineSkip;
	}

	return(TRUE);

}


BOOLEAN Blt8BPPDataTo16BPPBufferOutlineZ( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, INT16 s16BPPColor, BOOLEAN fDoOutline )
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	UINT16 *p16BPPPalette = hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent;
	if (p16BPPPalette == NULL) p16BPPPalette = hSrcVObject->pShades[0];
	if (p16BPPPalette == NULL) return(FALSE);

	// Compressed sequence consist of multiple subsequences of transparent and non - transparent bytes(SirTech have transparent color as zero).
	// Every subsequence on transparent bytes is replaced by one byte with highest bit set to 1. Lower 7 bits hold number of transparent bytes.
	// If sequence of transparent bytes is longer than 127, then new byte for transparent bytes encoding used and so on.

	// One service byte used before subsequence of non - transparent bytes. Its highest bit is set to 0. 
	// Lower 7 bits hold number of non - transparent byte in subsequence. 
	// If non - transparent bytes subsequence exceeds 127, new service byte is used and so on.
	// Every row has zero byte on its end.


	// ETRLE walker with Z-buffer; outline pixels (254) are drawn with s16BPPColor
	//   (no Z write) when fDoOutline is set; normal pixels write Z and use the palette
	for (UINT32 iLine = 0; iLine < usHeight; iLine++)
	{
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80)
			{
				INT32 n = (INT32)(ctl & 0x7F);   // BlitTransparent
				DestPtr += n * 2;
				ZPtr += n * 2;
				continue;
			}
			if (ctl == 0x00) break;              // end of line
			INT32 run = (INT32)ctl;
			while (run-- > 0)
			{
				// Z test: draw only if usZValue >= Z-buffer
				if (usZValue >= *(UINT16 *)ZPtr)
				{
					UINT8 pix = *SrcPtr;
					if (pix == 254)
					{
						// outline: draw only if we want it; no Z write
						if (fDoOutline)
						{
							*(UINT16 *)DestPtr = (UINT16)s16BPPColor;
						}
					}
					else
					{
						// normal pixel: write Z and use the palette
						*(UINT16 *)ZPtr = usZValue;
						*(UINT16 *)DestPtr = p16BPPPalette[pix];
					}
				}
				SrcPtr++;
				DestPtr += 2;
				ZPtr += 2;
			}
		}
		if (iLine + 1 < usHeight)
		{
			DestPtr += LineSkip;
			ZPtr += LineSkip;
		}
	}

	return(TRUE);

}


BOOLEAN Blt8BPPDataTo16BPPBufferOutlineZPixelateObscured( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, INT16 s16BPPColor, BOOLEAN fDoOutline )
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;
	UINT32 uiLineFlag;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));
	uiLineFlag=(iTempY&1);

	UINT16 *p16BPPPalette = hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent;
	if (p16BPPPalette == NULL) p16BPPPalette = hSrcVObject->pShades[0];
	if (p16BPPPalette == NULL) return(FALSE);

	// ETRLE walker with Z-buffer and obscured pixelate; outline pixels (254) are
	//   drawn with s16BPPColor when fDoOutline is set; Z pass is strict (usZValue > zCur)
	for (UINT32 iLine = 0; iLine < usHeight; iLine++)
	{
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80)
			{
				INT32 n = (INT32)(ctl & 0x7F);   // BlitTransparent
				DestPtr += n * 2;
				ZPtr += n * 2;
				continue;
			}
			if (ctl == 0x00) break;              // end of line
			INT32 run = (INT32)ctl;
			while (run-- > 0)
			{
				UINT8 pix = *SrcPtr;
				const BOOLEAN fParityOK = ( ( ( (size_t)DestPtr ) >> 1 ) & 1u ) == ( uiLineFlag & 1u );
				if ( usZValue > *(UINT16 *)ZPtr )
				{
					// Z pass: write Z, then draw
					*(UINT16 *)ZPtr = usZValue;
					if ( pix == 254 )
					{
						if ( fDoOutline ) *(UINT16 *)DestPtr = (UINT16)s16BPPColor;
					}
					else
					{
						*(UINT16 *)DestPtr = p16BPPPalette[pix];
					}
				}
				else if ( fParityOK )
				{
					// Z fail: obscured pixelate — draw on parity match;
					// Z is written only on even line-flag rows (BlitNTL7)
					if ( !( uiLineFlag & 1u ) ) *(UINT16 *)ZPtr = usZValue;
					if ( pix == 254 )
					{
						if ( fDoOutline ) *(UINT16 *)DestPtr = (UINT16)s16BPPColor;
					}
					else
					{
						*(UINT16 *)DestPtr = p16BPPPalette[pix];
					}
				}
				SrcPtr++;
				DestPtr += 2;
				ZPtr += 2;
			}
		}
		if (iLine + 1 < usHeight)
		{
			DestPtr += LineSkip;
			ZPtr += LineSkip;
			uiLineFlag ^= 1;
		}
	}

	return(TRUE);

}


// This is the same as above, but DONOT WRITE to Z!
BOOLEAN Blt8BPPDataTo16BPPBufferOutlineZNB( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, INT16 s16BPPColor, BOOLEAN fDoOutline )
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	UINT16 *p16BPPPalette = hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent;
	if (p16BPPPalette == NULL) p16BPPPalette = hSrcVObject->pShades[0];
	if (p16BPPPalette == NULL) return(FALSE);

	// ETRLE walker with Z-buffer test but NO Z writes (the asm's Z write is commented out);
	//   outline pixels (254) are drawn with s16BPPColor when fDoOutline is set
	for (UINT32 iLine = 0; iLine < usHeight; iLine++)
	{
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80)
			{
				INT32 n = (INT32)(ctl & 0x7F);   // BlitTransparent
				DestPtr += n * 2;
				ZPtr += n * 2;
				continue;
			}
			if (ctl == 0x00) break;              // end of line
			INT32 run = (INT32)ctl;
			while (run-- > 0)
			{
				// Z test: draw only if usZValue >= Z-buffer
				if (usZValue >= *(UINT16 *)ZPtr)
				{
					UINT8 pix = *SrcPtr;
					if (pix == 254)
					{
						// outline: draw only if we want it; no Z write
						if (fDoOutline)
						{
							*(UINT16 *)DestPtr = (UINT16)s16BPPColor;
						}
					}
					else
					{
						// normal pixel: palette only, no Z write
						*(UINT16 *)DestPtr = p16BPPPalette[pix];
					}
				}
				SrcPtr++;
				DestPtr += 2;
				ZPtr += 2;
			}
		}
		if (iLine + 1 < usHeight)
		{
			DestPtr += LineSkip;
			ZPtr += LineSkip;
		}
	}

	return(TRUE);

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferIntensityZ

	Creates a shadow using a brush, but modifies the destination buffer only if the current
	Z level is equal to higher than what's in the Z buffer at that pixel location. It
	updates the Z buffer with the new Z level.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferIntensityZ( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex )
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	// ETRLE walker with Z-buffer; the source data is used only as a mask —
	//   passing pixels are darkened with IntensityTable[dest] and Z is written
	for (UINT32 iLine = 0; iLine < usHeight; iLine++)
	{
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80)
			{
				INT32 n = (INT32)(ctl & 0x7F);   // BlitTransparent
				DestPtr += n * 2;
				ZPtr += n * 2;
				continue;
			}
			if (ctl == 0x00) break;              // end of line
			INT32 run = (INT32)ctl;
			while (run-- > 0)
			{
				// Z test: draw only if usZValue > Z-buffer
				if (usZValue > *(UINT16 *)ZPtr)
				{
					*(UINT16 *)DestPtr = IntensityTable[*(UINT16 *)DestPtr];
					*(UINT16 *)ZPtr = usZValue;
				}
				SrcPtr++;
				DestPtr += 2;
				ZPtr += 2;
			}
		}
		if (iLine + 1 < usHeight)
		{
			DestPtr += LineSkip;
			ZPtr += LineSkip;
		}
	}

	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferIntensityZClip

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferIntensityZClip( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion)
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	// ETRLE walker with clipping and Z-buffer; the source data is used only as a mask —
	//   passing pixels are darkened with IntensityTable[dest] and Z is written
	INT32 LSCount = 0;
	INT32 Unblitted = 0;

	// TopSkipLoop: skip TopSkip full lines
	for (INT32 iTop = 0; iTop < TopSkip; iTop++)
	{
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80) continue;      // transparent run: no data bytes
			if (ctl == 0x00) break;        // end of line
			SrcPtr += ctl;                 // opaque run: skip data bytes
		}
	}

	// per-line blit
	for (INT32 iLine = 0; iLine < BlitHeight; iLine++)
	{
		INT32 left = LeftSkip;
		Unblitted = 0;
		LSCount = 0;

		if (left > 0)
		{
			// LeftSkipLoop: consume LeftSkip pixels of the line
			for (;;)
			{
				UINT8 ctl = *SrcPtr++;
				if (ctl & 0x80)
				{
					INT32 n = (INT32)(ctl & 0x7F);
					if (n == left) { left = 0; break; }          // je BlitLineSetup
					if (n < left) { left -= n; continue; }       // jb LSTrans1
					n -= left; left = 0;                          // partial transparent run
					LSCount = BlitLength; Unblitted = 0;
					if (n > LSCount) n = LSCount;
					LSCount -= n;
					DestPtr += n * 2;
					ZPtr += n * 2;
					goto BlitDispatch;
				}
				if (ctl == 0x00) { left = 0; break; }            // EOL (defensive)
				{
					INT32 r = (INT32)ctl;
					if (r == left) { SrcPtr += r; left = 0; break; }   // je LSSkip2
					if (r < left) { SrcPtr += r; left -= r; continue; } // jb LSSkip1
					// partial opaque run crossing into the blit zone
					INT32 skip = left; left = 0;
					SrcPtr += skip;
					INT32 run = r - skip;
					LSCount = BlitLength; Unblitted = 0;
					if (run > LSCount) { Unblitted = run - LSCount; run = LSCount; }
					LSCount -= run;
					while (run-- > 0)
					{
						if (usZValue > *(UINT16 *)ZPtr)
						{
							*(UINT16 *)ZPtr = usZValue;
							*(UINT16 *)DestPtr = IntensityTable[*(UINT16 *)DestPtr];
						}
						SrcPtr++;
						DestPtr += 2;
						ZPtr += 2;
					}
					SrcPtr += Unblitted;
					Unblitted = 0;
					goto BlitDispatch;
				}
			}
		}

		LSCount = BlitLength;              // BlitLineSetup

BlitDispatch:
		while (LSCount > 0)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80)
			{
				INT32 n = (INT32)(ctl & 0x7F);   // BlitTransparent
				if (n > LSCount) n = LSCount;
				LSCount -= n;
				DestPtr += n * 2;
				ZPtr += n * 2;
				continue;
			}
			if (ctl == 0x00)                 // EOL before BlitLength pixels
			{
				DestPtr += LSCount * 2;
				ZPtr += LSCount * 2;
				LSCount = 0;
				break;
			}
			{                                // BlitNonTransLoop
				INT32 run = (INT32)ctl;
				if (run > LSCount) { Unblitted = run - LSCount; run = LSCount; }
				LSCount -= run;
				while (run-- > 0)
				{
					if (usZValue > *(UINT16 *)ZPtr)
					{
						*(UINT16 *)ZPtr = usZValue;
						*(UINT16 *)DestPtr = IntensityTable[*(UINT16 *)DestPtr];
					}
					SrcPtr++;
					DestPtr += 2;
					ZPtr += 2;
				}
				SrcPtr += Unblitted;
				Unblitted = 0;
			}
		}

		// RightSkipLoop: skip to end-of-line marker
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl == 0x00) break;
		}

		if (iLine + 1 < BlitHeight)
		{
			DestPtr += LineSkip;
			ZPtr += LineSkip;
		}
	}

	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferIntensityZNB

	Creates a shadow using a brush, but modifies the destination buffer only if the current
	Z level is equal to higher than what's in the Z buffer at that pixel location. It does
	NOT update the Z buffer with the new Z value.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferIntensityZNB( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex )
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;


	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	// ETRLE walker with Z-buffer test but NO Z writes; the source data is used only
	//   as a mask — passing pixels are darkened with IntensityTable[dest]
	for (UINT32 iLine = 0; iLine < usHeight; iLine++)
	{
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80)
			{
				INT32 n = (INT32)(ctl & 0x7F);   // BlitTransparent
				DestPtr += n * 2;
				ZPtr += n * 2;
				continue;
			}
			if (ctl == 0x00) break;              // end of line
			INT32 run = (INT32)ctl;
			while (run-- > 0)
			{
				// Z test: draw only if usZValue > Z-buffer
				if (usZValue > *(UINT16 *)ZPtr)
				{
					*(UINT16 *)DestPtr = IntensityTable[*(UINT16 *)DestPtr];
				}
				SrcPtr++;
				DestPtr += 2;
				ZPtr += 2;
			}
		}
		if (iLine + 1 < usHeight)
		{
			DestPtr += LineSkip;
			ZPtr += LineSkip;
		}
	}

	return(TRUE);

}

/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferIntensityZNBClip

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, the Z value is
	not updated,	for any non-transparent pixels. The Z-buffer is 16 bit, and	must be the
	same dimensions (including Pitch) as the destination.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferIntensityZNBClip( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion)
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr, *ZPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	// ETRLE walker with clipping and Z-buffer test but NO Z writes; the source data
	//   is used only as a mask — passing pixels are darkened with IntensityTable[dest]
	INT32 LSCount = 0;
	INT32 Unblitted = 0;

	// TopSkipLoop: skip TopSkip full lines
	for (INT32 iTop = 0; iTop < TopSkip; iTop++)
	{
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80) continue;      // transparent run: no data bytes
			if (ctl == 0x00) break;        // end of line
			SrcPtr += ctl;                 // opaque run: skip data bytes
		}
	}

	// per-line blit
	for (INT32 iLine = 0; iLine < BlitHeight; iLine++)
	{
		INT32 left = LeftSkip;
		Unblitted = 0;
		LSCount = 0;

		if (left > 0)
		{
			// LeftSkipLoop: consume LeftSkip pixels of the line
			for (;;)
			{
				UINT8 ctl = *SrcPtr++;
				if (ctl & 0x80)
				{
					INT32 n = (INT32)(ctl & 0x7F);
					if (n == left) { left = 0; break; }          // je BlitLineSetup
					if (n < left) { left -= n; continue; }       // jb LSTrans1
					n -= left; left = 0;                          // partial transparent run
					LSCount = BlitLength; Unblitted = 0;
					if (n > LSCount) n = LSCount;
					LSCount -= n;
					DestPtr += n * 2;
					ZPtr += n * 2;
					goto BlitDispatch;
				}
				if (ctl == 0x00) { left = 0; break; }            // EOL (defensive)
				{
					INT32 r = (INT32)ctl;
					if (r == left) { SrcPtr += r; left = 0; break; }   // je LSSkip2
					if (r < left) { SrcPtr += r; left -= r; continue; } // jb LSSkip1
					// partial opaque run crossing into the blit zone
					INT32 skip = left; left = 0;
					SrcPtr += skip;
					INT32 run = r - skip;
					LSCount = BlitLength; Unblitted = 0;
					if (run > LSCount) { Unblitted = run - LSCount; run = LSCount; }
					LSCount -= run;
					while (run-- > 0)
					{
						if (usZValue > *(UINT16 *)ZPtr)
						{
							*(UINT16 *)DestPtr = IntensityTable[*(UINT16 *)DestPtr];
						}
						SrcPtr++;
						DestPtr += 2;
						ZPtr += 2;
					}
					SrcPtr += Unblitted;
					Unblitted = 0;
					goto BlitDispatch;
				}
			}
		}

		LSCount = BlitLength;              // BlitLineSetup

BlitDispatch:
		while (LSCount > 0)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80)
			{
				INT32 n = (INT32)(ctl & 0x7F);   // BlitTransparent
				if (n > LSCount) n = LSCount;
				LSCount -= n;
				DestPtr += n * 2;
				ZPtr += n * 2;
				continue;
			}
			if (ctl == 0x00)                 // EOL before BlitLength pixels
			{
				DestPtr += LSCount * 2;
				ZPtr += LSCount * 2;
				LSCount = 0;
				break;
			}
			{                                // BlitNonTransLoop
				INT32 run = (INT32)ctl;
				if (run > LSCount) { Unblitted = run - LSCount; run = LSCount; }
				LSCount -= run;
				while (run-- > 0)
				{
					if (usZValue > *(UINT16 *)ZPtr)
					{
						*(UINT16 *)DestPtr = IntensityTable[*(UINT16 *)DestPtr];
					}
					SrcPtr++;
					DestPtr += 2;
					ZPtr += 2;
				}
				SrcPtr += Unblitted;
				Unblitted = 0;
			}
		}

		// RightSkipLoop: skip to end-of-line marker
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl == 0x00) break;
		}

		if (iLine + 1 < BlitHeight)
		{
			DestPtr += LineSkip;
			ZPtr += LineSkip;
		}
	}

	return(TRUE);

}



/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferIntensityClip

	Modifies the destination buffer. Darkens the destination pixels by 25%, using the source
	image as a mask. Any Non-zero index pixels are used to darken destination pixels. Blitter
	clips brush if it doesn't fit on the viewport.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferIntensityClip( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion)
{
	UINT32 uiOffset;
	UINT32	usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
	INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));

	for (INT32 iLine = 0; iLine < TopSkip; iLine++)
	{
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl == 0x00) break;
			if (ctl & 0x80) continue;
			SrcPtr += ctl;
		}
	}

	for (INT32 iLine = 0; iLine < BlitHeight; iLine++)
	{
		INT32 LSCount;
		INT32 Unblitted = 0;
		INT32 left = LeftSkip;

		if (left > 0)
		{
			for (;;)
			{
				UINT8 ctl = *SrcPtr++;
				if (ctl & 0x80)
				{
					INT32 n = (INT32)(ctl & 0x7F);
					if (n == left) { left = 0; break; }
					else if (n < left) { left -= n; continue; }
					else
					{
						INT32 run = n - left;
						left = 0;
						LSCount = BlitLength;
						if (run > LSCount) run = LSCount;
						LSCount -= run;
						DestPtr += run * 2;
						goto BlitDispatch;
					}
				}
				else if (ctl == 0x00)
				{
					left = 0;
					break;
				}
				else
				{
					INT32 r = (INT32)ctl;
					if (r == left)
					{
						SrcPtr += r;
						left = 0;
						break;
					}
					else if (r < left)
					{
						SrcPtr += r;
						left -= r;
						continue;
					}
					else
					{
						INT32 skip = left;
						left = 0;
						SrcPtr += skip;
						INT32 run = r - skip;
						LSCount = BlitLength;
						if (run > LSCount) { Unblitted = run - LSCount; run = LSCount; }
						LSCount -= run;
						while (run-- > 0)
						{
							*(UINT16 *)DestPtr = IntensityTable[*(UINT16 *)DestPtr];
							SrcPtr++;
							DestPtr += 2;
						}
						SrcPtr += Unblitted;
						Unblitted = 0;
						goto BlitDispatch;
					}
				}
			}
		}

		LSCount = BlitLength;

BlitDispatch:
		while (LSCount > 0)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80)
			{
				INT32 n = (INT32)(ctl & 0x7F);
				if (n > LSCount) n = LSCount;
				LSCount -= n;
				DestPtr += n * 2;
				continue;
			}
			if (ctl == 0x00)
			{
				DestPtr += LSCount * 2;
				LSCount = 0;
				break;
			}
			{
				INT32 run = (INT32)ctl;
				if (run > LSCount) { Unblitted = run - LSCount; run = LSCount; }
				LSCount -= run;
				while (run-- > 0)
				{
					*(UINT16 *)DestPtr = IntensityTable[*(UINT16 *)DestPtr];
					SrcPtr++;
					DestPtr += 2;
				}
				SrcPtr += Unblitted;
				Unblitted = 0;
			}
		}

		// RightSkipLoop
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl == 0x00) break;
		}

		if (iLine + 1 < BlitHeight)
		{
			DestPtr += LineSkip;
		}
	}

	return(TRUE);

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferIntensity

	Modifies the destination buffer. Darkens the destination pixels by 25%, using the source
	image as a mask. Any Non-zero index pixels are used to darken destination pixels.

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferIntensity( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex)
{
	UINT32 uiOffset;
	UINT32 usHeight, usWidth;
	UINT8	*SrcPtr, *DestPtr;
	UINT32 LineSkip;
	ETRLEObject *pTrav;
	INT32	iTempX, iTempY;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	// Validations
	CHECKF( iTempX >= 0 );
	CHECKF( iTempY >= 0 );


	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*iTempY) + (iTempX*2);
	LineSkip=(uiDestPitchBYTES-(usWidth*2));

	for (UINT32 iLine = 0; iLine < usHeight; iLine++)
	{
		for (;;)
		{
			UINT8 ctl = *SrcPtr++;
			if (ctl & 0x80)
			{
				INT32 n = (INT32)(ctl & 0x7F);
				DestPtr += n * 2;
				continue;
			}
			if (ctl == 0x00) break;

			while (ctl-- > 0)
			{
				*(UINT16 *)DestPtr = IntensityTable[*(UINT16 *)DestPtr];
				SrcPtr++;
				DestPtr += 2;
			}
		}
		DestPtr += LineSkip;
	}

	return(TRUE);

}


/**********************************************************************************************
 Blt8BPPDataTo16BPPBufferTransZClipPixelateObscured

	Blits an image into the destination buffer, using an ETRLE brush as a source, and a 16-bit
	buffer as a destination. As it is blitting, it checks the Z value of the ZBuffer, and if the
	pixel's Z level is below that of the current pixel, it is written on, and the Z value is
	NOT updated to the current value,	for any non-transparent pixels. The Z-buffer is 16 bit, and
	must be the same dimensions (including Pitch) as the destination.

	Blits every second pixel ("pixelates").

**********************************************************************************************/
BOOLEAN Blt8BPPDataTo16BPPBufferTransZClipPixelateObscured( UINT16 *pBuffer, UINT32 uiDestPitchBYTES, UINT16 *pZBuffer, UINT16 usZValue, HVOBJECT hSrcVObject, INT32 iX, INT32 iY, UINT16 usIndex, SGPRect *clipregion)
{

UINT32 uiOffset, uiLineFlag;
UINT32	usHeight, usWidth;
UINT8	*SrcPtr, *DestPtr, *ZPtr;
UINT32 LineSkip;
ETRLEObject *pTrav;
INT32	iTempX, iTempY, LeftSkip, RightSkip, TopSkip, BottomSkip, BlitLength, BlitHeight;
INT32	ClipX1, ClipY1, ClipX2, ClipY2;

	// Assertions
	Assert( hSrcVObject != NULL );
	Assert( pBuffer != NULL );

	// Get Offsets from Index into structure
	pTrav = &(hSrcVObject->pETRLEObject[ usIndex ] );
	usHeight				= (UINT32)pTrav->usHeight;
	usWidth					= (UINT32)pTrav->usWidth;
	uiOffset				= pTrav->uiDataOffset;

	// Add to start position of dest buffer
	iTempX = iX + pTrav->sOffsetX;
	iTempY = iY + pTrav->sOffsetY;

	if(clipregion==NULL)
	{
		ClipX1=ClippingRect.iLeft;
		ClipY1=ClippingRect.iTop;
		ClipX2=ClippingRect.iRight;
		ClipY2=ClippingRect.iBottom;
	}
	else
	{
		ClipX1=clipregion->iLeft;
		ClipY1=clipregion->iTop;
		ClipX2=clipregion->iRight;
		ClipY2=clipregion->iBottom;
	}

	// Calculate rows hanging off each side of the screen
	LeftSkip=__min(ClipX1 - min(ClipX1, iTempX), (INT32)usWidth);
	RightSkip=__min(max(ClipX2, (iTempX+(INT32)usWidth)) - ClipX2, (INT32)usWidth);
	TopSkip=__min(ClipY1 - __min(ClipY1, iTempY), (INT32)usHeight);
	BottomSkip=__min(__max(ClipY2, (iTempY+(INT32)usHeight)) - ClipY2, (INT32)usHeight);

	// calculate the remaining rows and columns to blit
	BlitLength=((INT32)usWidth-LeftSkip-RightSkip);
	BlitHeight=((INT32)usHeight-TopSkip-BottomSkip);

	// check if whole thing is clipped
	if((LeftSkip >=(INT32)usWidth) || (RightSkip >=(INT32)usWidth))
		return(TRUE);

	// check if whole thing is clipped
	if((TopSkip >=(INT32)usHeight) || (BottomSkip >=(INT32)usHeight))
		return(TRUE);

	SrcPtr= (UINT8 *)hSrcVObject->pPixData + uiOffset;
	DestPtr = (UINT8 *)pBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	ZPtr = (UINT8 *)pZBuffer + (uiDestPitchBYTES*(iTempY+TopSkip)) + ((iTempX+LeftSkip)*2);
	LineSkip=(uiDestPitchBYTES-(BlitLength*2));
	uiLineFlag=(iTempY&1);

	vblitETRLE( SrcPtr, DestPtr, ZPtr, NULL, (hSrcVObject->p16BPPPalette ? hSrcVObject->p16BPPPalette : hSrcVObject->pShadeCurrent), TopSkip, LeftSkip, BlitLength, BlitHeight, LineSkip, usZValue, 0, (UINT32)(uiLineFlag ^ (TopSkip & 1)), VOBF_USE_Z|VOBF_ZWRITE|VOBF_Z_STRICT|VOBF_OBSCURED|VOBF_CLIP, 1 );
































































































































































































	return(TRUE);

}
