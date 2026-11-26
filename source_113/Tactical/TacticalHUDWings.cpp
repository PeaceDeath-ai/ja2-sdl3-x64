#include "types.h"
#include "TacticalHUDWings.h"
#include "video.h"
#include "vsurface.h"
#include "himage.h"
#include "Interface.h"
#include "Interface Panels.h"

// Widescreen "pie" backdrop: the central interface panel stays at its native
// width, the leftover screen areas at both sides are filled with a plain
// armoured-plate backdrop. No tactical readouts here on purpose - these are
// decorative plates only, the real intel lives in the standard tactical intel
// panel and the combat message log.

void RenderTacticalHUDWings( BOOLEAN fDirty )
{
	// Only render on widescreen resolutions where the screen is wider than the central panel
	if ( (INT32)SCREEN_WIDTH <= (INT32)INTERFACE_WIDTH )
		return;

	const INT32 iPanelLeft  = INTERFACE_START_X;
	const INT32 iPanelRight = INTERFACE_START_X + INTERFACE_WIDTH;
	const INT32 iPanelY     = (gsCurInterfacePanel == SM_PANEL) ? INV_INTERFACE_START_Y : INTERFACE_START_Y;
	const INT32 iPanelH     = SCREEN_HEIGHT - iPanelY;

	if ( iPanelH <= 0 )
		return;

	const INT32 iLeftWingW  = iPanelLeft;
	const INT32 iRightWingX = iPanelRight;
	const INT32 iRightWingW = SCREEN_WIDTH - iPanelRight;

	// Palette / colors for military steel panel
	const UINT16 usColorBg      = Get16BPPColor( FROMRGB( 18,  20,  24 ) );
	const UINT16 usColorBevelHi = Get16BPPColor( FROMRGB( 72,  76,  86 ) );
	const UINT16 usColorBevelLo = Get16BPPColor( FROMRGB(  8,  10,  12 ) );
	const UINT16 usColorBorder  = Get16BPPColor( FROMRGB( 45,  48,  56 ) );
	const UINT16 usColorSeamHi  = Get16BPPColor( FROMRGB( 34,  37,  44 ) );
	const UINT16 usColorSeamLo  = Get16BPPColor( FROMRGB( 12,  14,  18 ) );
	const UINT16 usColorStudHi  = Get16BPPColor( FROMRGB( 58,  62,  70 ) );
	const UINT16 usColorStudLo  = Get16BPPColor( FROMRGB( 22,  25,  30 ) );

	// =========================================================================
	// 1. LEFT WING: plain armour plate
	// =========================================================================
	if ( iLeftWingW > 0 )
	{
		ColorFillVideoSurfaceArea( FRAME_BUFFER, 0, iPanelY, iLeftWingW, SCREEN_HEIGHT, usColorBg );

		// Bevel lines: top highlight & shadow
		ColorFillVideoSurfaceArea( FRAME_BUFFER, 0, iPanelY, iLeftWingW, iPanelY + 1, usColorBevelHi );
		ColorFillVideoSurfaceArea( FRAME_BUFFER, 0, iPanelY + 1, iLeftWingW, iPanelY + 2, usColorBorder );
		ColorFillVideoSurfaceArea( FRAME_BUFFER, 0, SCREEN_HEIGHT - 1, iLeftWingW, SCREEN_HEIGHT, usColorBevelLo );

		// Two engraved vertical seams for depth
		const INT32 iSeam1 = iLeftWingW / 3;
		const INT32 iSeam2 = ( iLeftWingW * 2 ) / 3;
		if ( iLeftWingW >= 90 )
		{
			ColorFillVideoSurfaceArea( FRAME_BUFFER, iSeam1, iPanelY + 4, iSeam1 + 1, SCREEN_HEIGHT - 2, usColorSeamLo );
			ColorFillVideoSurfaceArea( FRAME_BUFFER, iSeam1 + 1, iPanelY + 4, iSeam1 + 2, SCREEN_HEIGHT - 2, usColorSeamHi );
			ColorFillVideoSurfaceArea( FRAME_BUFFER, iSeam2, iPanelY + 4, iSeam2 + 1, SCREEN_HEIGHT - 2, usColorSeamLo );
			ColorFillVideoSurfaceArea( FRAME_BUFFER, iSeam2 + 1, iPanelY + 4, iSeam2 + 2, SCREEN_HEIGHT - 2, usColorSeamHi );
		}

		// Rivet rows along the top rail
		if ( iLeftWingW >= 40 )
		{
			for ( INT32 x = 8; x < iLeftWingW - 8; x += 24 )
			{
				ColorFillVideoSurfaceArea( FRAME_BUFFER, x, iPanelY + 7, x + 3, iPanelY + 10, usColorStudLo );
				ColorFillVideoSurfaceArea( FRAME_BUFFER, x, iPanelY + 6, x + 2, iPanelY + 9, usColorStudHi );
			}
		}

		// Right seam against central panel
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iLeftWingW - 2, iPanelY, iLeftWingW - 1, SCREEN_HEIGHT, usColorBevelLo );
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iLeftWingW - 1, iPanelY, iLeftWingW, SCREEN_HEIGHT, usColorBevelHi );
	}

	// =========================================================================
	// 2. RIGHT WING: plain armour plate
	// =========================================================================
	if ( iRightWingW > 0 )
	{
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iRightWingX, iPanelY, SCREEN_WIDTH, SCREEN_HEIGHT, usColorBg );

		// Bevel lines: top highlight & shadow
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iRightWingX, iPanelY, SCREEN_WIDTH, iPanelY + 1, usColorBevelHi );
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iRightWingX, iPanelY + 1, SCREEN_WIDTH, iPanelY + 2, usColorBorder );
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iRightWingX, SCREEN_HEIGHT - 1, SCREEN_WIDTH, SCREEN_HEIGHT, usColorBevelLo );

		// Two engraved vertical seams for depth
		const INT32 iSeam1 = iRightWingX + iRightWingW / 3;
		const INT32 iSeam2 = iRightWingX + ( iRightWingW * 2 ) / 3;
		if ( iRightWingW >= 90 )
		{
			ColorFillVideoSurfaceArea( FRAME_BUFFER, iSeam1, iPanelY + 4, iSeam1 + 1, SCREEN_HEIGHT - 2, usColorSeamLo );
			ColorFillVideoSurfaceArea( FRAME_BUFFER, iSeam1 + 1, iPanelY + 4, iSeam1 + 2, SCREEN_HEIGHT - 2, usColorSeamHi );
			ColorFillVideoSurfaceArea( FRAME_BUFFER, iSeam2, iPanelY + 4, iSeam2 + 1, SCREEN_HEIGHT - 2, usColorSeamLo );
			ColorFillVideoSurfaceArea( FRAME_BUFFER, iSeam2 + 1, iPanelY + 4, iSeam2 + 2, SCREEN_HEIGHT - 2, usColorSeamHi );
		}

		// Rivet rows along the top rail
		if ( iRightWingW >= 40 )
		{
			for ( INT32 x = iRightWingX + 8; x < SCREEN_WIDTH - 8; x += 24 )
			{
				ColorFillVideoSurfaceArea( FRAME_BUFFER, x, iPanelY + 7, x + 3, iPanelY + 10, usColorStudLo );
				ColorFillVideoSurfaceArea( FRAME_BUFFER, x, iPanelY + 6, x + 2, iPanelY + 9, usColorStudHi );
			}
		}

		// Left seam against central panel
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iRightWingX, iPanelY, iRightWingX + 1, SCREEN_HEIGHT, usColorBevelLo );
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iRightWingX + 1, iPanelY, iRightWingX + 2, SCREEN_HEIGHT, usColorBevelHi );
	}
}
