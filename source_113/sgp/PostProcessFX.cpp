#include "PostProcessFX.h"
#include "video.h"
#include "DebugConsole.h"
#include <math.h>
#include <string.h>
#include <algorithm>

static int g_iActivePreset = COLOR_GRADE_VIBRANT; // Default to modern vibrant cinematic!
static UINT16 g_ColorLUT[COLOR_GRADE_MAX][65536];
static BOOLEAN g_fPostProcessInitialized = FALSE;

// ---------------------------------------------------------------------------
// Tactical Vignette: per-preset lens darkening of the screen edges.
// Applied AFTER color grading as a cinematic lens effect. Vanilla stays clean,
// gritty military gets the strongest tactical tunnel-vision look.
// ---------------------------------------------------------------------------
static const float g_fVignetteStrength[COLOR_GRADE_MAX] =
{
	0.00f,  // COLOR_GRADE_OFF        - pure 1999 vanilla, no vignette
	0.30f,  // COLOR_GRADE_VIBRANT    - subtle cinematic depth
	0.48f,  // COLOR_GRADE_GRITTY     - strong tactical tunnel vision
	0.42f,  // COLOR_GRADE_TWILIGHT   - moody night ops falloff
	0.26f,  // COLOR_GRADE_WARM_RETRO - gentle golden-hour glow
};

// Per-pixel vignette factor map (0..255, 255 = no darkening), rebuilt on
// resolution or preset change. UINT8 keeps it compact (~5MB @ 3440x1440).
static UINT8  *g_pVignetteMap = NULL;
static INT32   g_iVignetteW = 0;
static INT32   g_iVignetteH = 0;
static INT32   g_iVignettePreset = -1;

// Helper: clamp float to [0.0, 1.0]
static inline float Clamp01(float v)
{
	return (v < 0.0f) ? 0.0f : ((v > 1.0f) ? 1.0f : v);
}

// S-curve contrast adjustment
static inline float SCurve(float x, float strength)
{
	// Hermite smoothstep blend
	float smooth = x * x * (3.0f - 2.0f * x);
	return x + strength * (smooth - x);
}

// Radial vignette falloff: 1.0 in the center, smoothly down to (1-strength)
// at the corners. dx/dy are normalized to [-0.5, 0.5].
static inline float VignetteFactor(float dx, float dy, float strength)
{
	float dist = sqrtf(dx * dx + dy * dy) * 2.0f; // 0 center .. ~1.41 corner
	float t = (dist - 0.45f) / (1.30f - 0.45f);   // falloff band
	t = Clamp01(t);
	float s = t * t * (3.0f - 2.0f * t);          // smoothstep
	return 1.0f - strength * s;
}

static void PostProcessFX_BuildVignetteMap(INT32 iWidth, INT32 iHeight)
{
	if (g_pVignetteMap != NULL)
	{
		free(g_pVignetteMap);
		g_pVignetteMap = NULL;
	}

	if (iWidth <= 0 || iHeight <= 0)
		return;

	const float fStrength = g_fVignetteStrength[g_iActivePreset];
	const float invW = 1.0f / (float)iWidth;
	const float invH = 1.0f / (float)iHeight;

	g_pVignetteMap = (UINT8*)malloc((size_t)iWidth * iHeight);
	if (g_pVignetteMap == NULL)
		return;

	for (INT32 y = 0; y < iHeight; ++y)
	{
		const float dy = ((float)y + 0.5f) * invH - 0.5f;
		UINT8 *pRow = g_pVignetteMap + (size_t)y * iWidth;
		for (INT32 x = 0; x < iWidth; ++x)
		{
			const float dx = ((float)x + 0.5f) * invW - 0.5f;
			pRow[x] = (UINT8)(255.0f * VignetteFactor(dx, dy, fStrength) + 0.5f);
		}
	}

	g_iVignetteW = iWidth;
	g_iVignetteH = iHeight;
	g_iVignettePreset = g_iActivePreset;
	DBGC(0, "[FX] Tactical vignette map rebuilt: %dx%d strength=%.2f", iWidth, iHeight, fStrength);
}

void PostProcessFX_Init( void )
{
	if ( g_fPostProcessInitialized )
		return;

	// Build LUT for all presets
	for ( int color = 0; color < 65536; ++color )
	{
		// Preset 0: Identity
		g_ColorLUT[COLOR_GRADE_OFF][color] = (UINT16)color;

		// Extract RGB565 -> normalized [0.0, 1.0]
		float r = (float)((color >> 11) & 0x1F) / 31.0f;
		float g = (float)((color >> 5)  & 0x3F) / 63.0f;
		float b = (float)(color         & 0x1F) / 31.0f;

		// Luminance
		float lum = 0.299f * r + 0.587f * g + 0.114f * b;

		// -------------------------------------------------------------
		// Preset 1: Vibrant Cinematic
		// Rich tropical contrast, vivid greens and golds, deep blacks
		// -------------------------------------------------------------
		{
			float r1 = SCurve(r, 0.18f);
			float g1 = SCurve(g, 0.18f);
			float b1 = SCurve(b, 0.18f);

			float lum1 = 0.299f * r1 + 0.587f * g1 + 0.114f * b1;

			// Vibrance (boost less saturated colors more)
			float maxC = (std::max)(r1, (std::max)(g1, b1));
			float minC = (std::min)(r1, (std::min)(g1, b1));
			float sat = maxC - minC;
			float vib = 1.0f + 0.22f * (1.0f - sat);

			r1 = Clamp01(lum1 + vib * (r1 - lum1));
			g1 = Clamp01(lum1 + vib * (g1 - lum1));
			b1 = Clamp01(lum1 + vib * (b1 - lum1));

			int ir = (int)(r1 * 31.0f + 0.5f);
			int ig = (int)(g1 * 63.0f + 0.5f);
			int ib = (int)(b1 * 31.0f + 0.5f);
			g_ColorLUT[COLOR_GRADE_VIBRANT][color] = (UINT16)((ir << 11) | (ig << 5) | ib);
		}

		// -------------------------------------------------------------
		// Preset 2: Gritty Military
		// Desaturated earth tones, punchy contrast, Sicario/Black Hawk Down
		// -------------------------------------------------------------
		{
			float r2 = SCurve(r, 0.25f);
			float g2 = SCurve(g, 0.25f);
			float b2 = SCurve(b, 0.25f);

			float lum2 = 0.299f * r2 + 0.587f * g2 + 0.114f * b2;

			// Mute saturation by -15%
			r2 = lum2 + 0.85f * (r2 - lum2);
			g2 = lum2 + 0.85f * (g2 - lum2);
			b2 = lum2 + 0.85f * (b2 - lum2);

			// Warm olive-drab military tint in midtones
			r2 = Clamp01(r2 * 1.02f);
			g2 = Clamp01(g2 * 1.03f);
			b2 = Clamp01(b2 * 0.96f);

			int ir = (int)(r2 * 31.0f + 0.5f);
			int ig = (int)(g2 * 63.0f + 0.5f);
			int ib = (int)(b2 * 31.0f + 0.5f);
			g_ColorLUT[COLOR_GRADE_GRITTY][color] = (UINT16)((ir << 11) | (ig << 5) | ib);
		}

		// -------------------------------------------------------------
		// Preset 3: Cold Night Ops
		// Moody moonlight blues, cold deep shadows, sharp highlights
		// -------------------------------------------------------------
		{
			float r3 = SCurve(r, 0.20f);
			float g3 = SCurve(g, 0.20f);
			float b3 = SCurve(b, 0.20f);

			// Shift shadows towards cool cyan/blue
			float shadowFactor = (1.0f - lum);
			r3 = Clamp01(r3 - 0.03f * shadowFactor);
			g3 = Clamp01(g3 + 0.01f * shadowFactor);
			b3 = Clamp01(b3 + 0.06f * shadowFactor);

			int ir = (int)(r3 * 31.0f + 0.5f);
			int ig = (int)(g3 * 63.0f + 0.5f);
			int ib = (int)(b3 * 31.0f + 0.5f);
			g_ColorLUT[COLOR_GRADE_TWILIGHT][color] = (UINT16)((ir << 11) | (ig << 5) | ib);
		}

		// -------------------------------------------------------------
		// Preset 4: Warm Golden Retro
		// Classic warm 90s sunlight, golden hour aesthetic
		// -------------------------------------------------------------
		{
			float r4 = SCurve(r, 0.12f);
			float g4 = SCurve(g, 0.12f);
			float b4 = SCurve(b, 0.12f);

			r4 = Clamp01(r4 * 1.06f);
			g4 = Clamp01(g4 * 1.02f);
			b4 = Clamp01(b4 * 0.92f);

			int ir = (int)(r4 * 31.0f + 0.5f);
			int ig = (int)(g4 * 63.0f + 0.5f);
			int ib = (int)(b4 * 31.0f + 0.5f);
			g_ColorLUT[COLOR_GRADE_WARM_RETRO][color] = (UINT16)((ir << 11) | (ig << 5) | ib);
		}
	}

	// Always guarantee absolute black 0x0000 stays 0x0000 for transparency safety
	for ( int p = 0; p < COLOR_GRADE_MAX; ++p )
	{
		g_ColorLUT[p][0] = 0;
	}

	g_fPostProcessInitialized = TRUE;
	DBGC(0, "[FX] PostProcessFX initialized: 5 presets precomputed (64K LUTs)");
}

void PostProcessFX_Shutdown( void )
{
	if (g_pVignetteMap != NULL)
	{
		free(g_pVignetteMap);
		g_pVignetteMap = NULL;
	}
	g_iVignetteW = 0;
	g_iVignetteH = 0;
	g_iVignettePreset = -1;
	DBGC(0, "[FX] PostProcessFX shutdown: vignette tables released");
}

void PostProcessFX_SetPreset( int iPreset )
{
	if ( iPreset >= 0 && iPreset < COLOR_GRADE_MAX )
	{
		g_iActivePreset = iPreset;
		DBGC(0, "[FX] Color grading preset set to %d: %S", g_iActivePreset, PostProcessFX_GetPresetName(g_iActivePreset));
	}
}

int PostProcessFX_GetPreset( void )
{
	return g_iActivePreset;
}

int PostProcessFX_CyclePreset( void )
{
	int next = ( g_iActivePreset + 1 ) % COLOR_GRADE_MAX;
	PostProcessFX_SetPreset( next );
	return next;
}

const wchar_t* PostProcessFX_GetPresetName( int iPreset )
{
	switch ( iPreset )
	{
		case COLOR_GRADE_OFF:         return L"Vanilla (Original 1999)";
		case COLOR_GRADE_VIBRANT:     return L"Vibrant Cinematic (AAA Rich)";
		case COLOR_GRADE_GRITTY:      return L"Gritty Military (Sicario)";
		case COLOR_GRADE_TWILIGHT:    return L"Cold Night Ops (Moonlight)";
		case COLOR_GRADE_WARM_RETRO:  return L"Warm Golden Retro";
		default:                      return L"Custom";
	}
}

void PostProcessFX_ProcessFrame(
	UINT16 *pDest, UINT32 uiDestPitchBytes,
	const UINT16 *pSrc, UINT32 uiSrcPitchBytes,
	INT32 iWidth, INT32 iHeight )
{
	if ( !g_fPostProcessInitialized )
		PostProcessFX_Init();

	if ( pDest == NULL || pSrc == NULL || iWidth <= 0 || iHeight <= 0 )
		return;

	const UINT16 *pLUT = g_ColorLUT[g_iActivePreset];
	const size_t srcPitchWords  = uiSrcPitchBytes / sizeof(UINT16);
	const size_t destPitchWords = uiDestPitchBytes / sizeof(UINT16);

	// Fast path: preset without vignette -> pure 8x unrolled LUT pass
	if ( g_fVignetteStrength[g_iActivePreset] <= 0.001f )
	{
		for ( INT32 y = 0; y < iHeight; ++y )
		{
			const UINT16 *pSrcRow = pSrc + y * srcPitchWords;
			UINT16 *pDestRow = pDest + y * destPitchWords;

			INT32 x = 0;
			for ( ; x + 8 <= iWidth; x += 8 )
			{
				pDestRow[x + 0] = pLUT[pSrcRow[x + 0]];
				pDestRow[x + 1] = pLUT[pSrcRow[x + 1]];
				pDestRow[x + 2] = pLUT[pSrcRow[x + 2]];
				pDestRow[x + 3] = pLUT[pSrcRow[x + 3]];
				pDestRow[x + 4] = pLUT[pSrcRow[x + 4]];
				pDestRow[x + 5] = pLUT[pSrcRow[x + 5]];
				pDestRow[x + 6] = pLUT[pSrcRow[x + 6]];
				pDestRow[x + 7] = pLUT[pSrcRow[x + 7]];
			}
			for ( ; x < iWidth; ++x )
			{
				pDestRow[x] = pLUT[pSrcRow[x]];
			}
		}
		return;
	}

	// Vignette path: rebuild per-pixel factor map on resolution/preset change
	if ( g_pVignetteMap == NULL ||
	     g_iVignetteW != iWidth || g_iVignetteH != iHeight ||
	     g_iVignettePreset != g_iActivePreset )
	{
		PostProcessFX_BuildVignetteMap( iWidth, iHeight );
	}

	if ( g_pVignetteMap == NULL )
	{
		// Allocation failed - fall back to pure LUT pass
		for ( INT32 y = 0; y < iHeight; ++y )
		{
			const UINT16 *pSrcRow = pSrc + y * srcPitchWords;
			UINT16 *pDestRow = pDest + y * destPitchWords;
			for ( INT32 x = 0; x < iWidth; ++x )
			{
				pDestRow[x] = pLUT[pSrcRow[x]];
			}
		}
		return;
	}

	for ( INT32 y = 0; y < iHeight; ++y )
	{
		const UINT16 *pSrcRow = pSrc + y * srcPitchWords;
		UINT16 *pDestRow = pDest + y * destPitchWords;
		const UINT8 *pVigRow = g_pVignetteMap + (size_t)y * iWidth;

		for ( INT32 x = 0; x < iWidth; ++x )
		{
			const UINT32 f = pVigRow[x];
			UINT32 c = pLUT[pSrcRow[x]];

			// Scale RGB565 channels by vignette factor with rounding
			UINT32 r = (c >> 11) & 0x1F;
			UINT32 g = (c >> 5)  & 0x3F;
			UINT32 b = c         & 0x1F;
			r = (r * f + 127) >> 8;
			g = (g * f + 127) >> 8;
			b = (b * f + 127) >> 8;

			pDestRow[x] = (UINT16)((r << 11) | (g << 5) | b);
		}
	}
}
