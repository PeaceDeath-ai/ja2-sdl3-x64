#ifndef __POST_PROCESS_FX_H__
#define __POST_PROCESS_FX_H__

#include "types.h"

enum ColorGradingPreset
{
	COLOR_GRADE_OFF = 0,         // Vanilla 1999 original (unmodified palette)
	COLOR_GRADE_VIBRANT = 1,     // Vibrant Cinematic (S-curve contrast, rich tropical colors, deep blacks)
	COLOR_GRADE_GRITTY = 2,      // Gritty Military (Black Hawk Down style, high contrast, muted earth tones)
	COLOR_GRADE_TWILIGHT = 3,    // Cold Night Ops (cool blue-tinted shadows, sharp moonlight highlights)
	COLOR_GRADE_WARM_RETRO = 4,  // Warm Golden Retro (nostalgic warm tungsten tint)
	COLOR_GRADE_MAX = 5
};

// Initializes the 64K lookup tables and precomputes color curves
void PostProcessFX_Init( void );

// Frees per-resolution vignette tables (called on video bridge shutdown)
void PostProcessFX_Shutdown( void );

// Sets the active color grading preset (0..4)
void PostProcessFX_SetPreset( int iPreset );

// Gets current active preset
int PostProcessFX_GetPreset( void );

// Toggles to the next preset (cycles 0 -> 1 -> 2 -> 3 -> 4 -> 0)
int PostProcessFX_CyclePreset( void );

// Returns display name of preset
const wchar_t* PostProcessFX_GetPresetName( int iPreset );

// Applies color grading from pSrc into pDest in a single cache-efficient pass.
// pDest: destination 16bpp buffer (e.g. staging buffer for SDL3 upload)
// pSrc: source 16bpp buffer (e.g. game FrameBuffer)
// uiDestPitchBytes, uiSrcPitchBytes: pitch in bytes
// iWidth, iHeight: dimensions in pixels
void PostProcessFX_ProcessFrame(
	UINT16 *pDest, UINT32 uiDestPitchBytes,
	const UINT16 *pSrc, UINT32 uiSrcPitchBytes,
	INT32 iWidth, INT32 iHeight );

#endif // __POST_PROCESS_FX_H__
