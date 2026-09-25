#include "types.h"
#include "TacticalHUDWings.h"
#include "video.h"
#include "vsurface.h"
#include "himage.h"
#include "Font.h"
#include "Font Control.h"
#include "Interface.h"
#include "Interface Panels.h"
#include "Game Clock.h"
#include "Overhead.h"
#include "Soldier Control.h"
#include "Squads.h"
#include "message.h"
#include "lighting.h"
#include "Text.h"
#include "strategicmap.h"
#include <stdio.h>
#include <string.h>
#include <algorithm>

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
	const UINT16 usColorHeader  = Get16BPPColor( FROMRGB( 30,  34,  42 ) );
	const UINT16 usColorGold    = Get16BPPColor( FROMRGB( 190, 155, 45 ) );
	const UINT16 usColorGreen   = Get16BPPColor( FROMRGB(  45, 170, 75 ) );
	const UINT16 usColorBorder  = Get16BPPColor( FROMRGB( 45,  48,  56 ) );

	// =========================================================================
	// 1. LEFT WING: TACTICAL COMBAT INTEL
	// =========================================================================
	if ( iLeftWingW >= 60 )
	{
		// Armor plate background
		ColorFillVideoSurfaceArea( FRAME_BUFFER, 0, iPanelY, iLeftWingW, SCREEN_HEIGHT, usColorBg );

		// Bevel lines: top highlight & shadow
		ColorFillVideoSurfaceArea( FRAME_BUFFER, 0, iPanelY, iLeftWingW, iPanelY + 1, usColorBevelHi );
		ColorFillVideoSurfaceArea( FRAME_BUFFER, 0, iPanelY + 1, iLeftWingW, iPanelY + 2, usColorBorder );
		ColorFillVideoSurfaceArea( FRAME_BUFFER, 0, SCREEN_HEIGHT - 1, iLeftWingW, SCREEN_HEIGHT, usColorBevelLo );

		// Right seam against central panel
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iLeftWingW - 2, iPanelY, iLeftWingW - 1, SCREEN_HEIGHT, usColorBevelLo );
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iLeftWingW - 1, iPanelY, iLeftWingW, SCREEN_HEIGHT, usColorBevelHi );

		// Header bar
		const INT32 iHdrPad = 4;
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iHdrPad, iPanelY + 3, iLeftWingW - iHdrPad, iPanelY + 17, usColorHeader );
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iHdrPad, iPanelY + 17, iLeftWingW - iHdrPad, iPanelY + 18, usColorGold );

		SetFont( SMALLFONT1 );
		SetFontForeground( FONT_MCOLOR_LTYELLOW );
		SetFontBackground( FONT_MCOLOR_BLACK );
		SetFontDestBuffer( FRAME_BUFFER, 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, FALSE );
		mprintf( iHdrPad + 6, iPanelY + 5, L"[ TACTICAL INTEL ]" );

		// Row 1: Sector Coordinates & Name
		CHAR16 zSectorName[ 128 ];
		zSectorName[ 0 ] = L'\0';
		GetSectorIDString( gWorldSectorX, gWorldSectorY, gbWorldSectorZ, zSectorName, TRUE );

		SetFont( TINYFONT1 );
		SetFontForeground( FONT_MCOLOR_WHITE );
		mprintf( iHdrPad + 6, iPanelY + 22, L"SECTOR: %s", zSectorName );

		// Row 2: Day & Time
		SetFontForeground( FONT_MCOLOR_LTGRAY );
		mprintf( iHdrPad + 6, iPanelY + 36, L"TIME: DAY %d - %02d:%02d",
			GetWorldDay(), GetWorldHour(), (GetWorldMinutesInDay() % 60) );

		// Row 3: Squad & Team Health
		INT32 iTotalMercs = 0;
		INT32 iSumLife = 0;
		INT32 iSumMaxLife = 0;
		if ( iCurrentTacticalSquad >= 0 && iCurrentTacticalSquad < NUMBER_OF_SQUADS )
		{
			for ( INT32 i = 0; i < NUMBER_OF_SOLDIERS_PER_SQUAD; ++i )
			{
				SOLDIERTYPE *pSoldier = Squad[ iCurrentTacticalSquad ][ i ];
				if ( pSoldier != NULL && pSoldier->bActive && pSoldier->bInSector && pSoldier->stats.bLife > 0 )
				{
					iTotalMercs++;
					iSumLife += pSoldier->stats.bLife;
					iSumMaxLife += pSoldier->stats.bLifeMax;
				}
			}
		}

		INT32 iHpPercent = ( iSumMaxLife > 0 ) ? ( ( iSumLife * 100 ) / iSumMaxLife ) : 0;
		SetFontForeground( FONT_MCOLOR_LTYELLOW );
		mprintf( iHdrPad + 6, iPanelY + 50, L"SQUAD %d: %d MERCS (%d%% HP)",
			iCurrentTacticalSquad + 1, iTotalMercs, iHpPercent );

		// Row 4: Team HP Bar
		const INT32 iBarX = iHdrPad + 6;
		const INT32 iBarY = iPanelY + 64;
		const INT32 iBarMaxW = iLeftWingW - ( iHdrPad * 2 + 12 );
		const INT32 iBarW = ( iBarMaxW < 180 ) ? iBarMaxW : 180;
		const INT32 iBarH = 6;
		if ( iBarW > 10 )
		{
			ColorFillVideoSurfaceArea( FRAME_BUFFER, iBarX - 1, iBarY - 1, iBarX + iBarW + 1, iBarY + iBarH + 1, usColorBevelLo );
			ColorFillVideoSurfaceArea( FRAME_BUFFER, iBarX, iBarY, iBarX + iBarW, iBarY + iBarH, Get16BPPColor( FROMRGB( 30, 30, 30 ) ) );
			INT32 iFillW = ( iBarW * iHpPercent ) / 100;
			if ( iFillW > 0 )
			{
				UINT16 usHpColor = ( iHpPercent > 50 ) ? Get16BPPColor( FROMRGB( 40, 200, 60 ) )
					: ( ( iHpPercent > 25 ) ? Get16BPPColor( FROMRGB( 220, 180, 30 ) )
					: Get16BPPColor( FROMRGB( 220, 40, 40 ) ) );
				ColorFillVideoSurfaceArea( FRAME_BUFFER, iBarX, iBarY, iBarX + iFillW, iBarY + iBarH, usHpColor );
			}
		}

		// Row 5: Hostile Threat Assessment
		UINT16 usEnemyCount = NumEnemyInSector();
		if ( usEnemyCount > 0 )
		{
			SetFontForeground( FONT_MCOLOR_RED );
			mprintf( iHdrPad + 6, iPanelY + 76, L"HOSTILES: %u IN SECTOR", (unsigned)usEnemyCount );
		}
		else
		{
			SetFontForeground( FONT_MCOLOR_LTGREEN );
			mprintf( iHdrPad + 6, iPanelY + 76, L"STATUS: SECTOR SECURE" );
		}

		// Row 6: Turn Status
		if ( gTacticalStatus.uiFlags & TURNBASED )
		{
			if ( gTacticalStatus.ubCurrentTeam == OUR_TEAM )
			{
				SetFontForeground( FONT_MCOLOR_LTGREEN );
				mprintf( iHdrPad + 6, iPanelY + 90, L"TURN: PLAYER MOVE" );
			}
			else
			{
				SetFontForeground( FONT_MCOLOR_RED );
				mprintf( iHdrPad + 6, iPanelY + 90, L"TURN: HOSTILE MOVE" );
			}
		}
		else
		{
			SetFontForeground( FONT_MCOLOR_LTBLUE );
			mprintf( iHdrPad + 6, iPanelY + 90, L"MODE: REAL-TIME" );
		}
	}

	// =========================================================================
	// 2. RIGHT WING: TACTICAL COMBAT RADIO FEED
	// =========================================================================
	if ( iRightWingW >= 60 )
	{
		// Armor plate background
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iRightWingX, iPanelY, SCREEN_WIDTH, SCREEN_HEIGHT, usColorBg );

		// Bevel lines: top highlight & shadow
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iRightWingX, iPanelY, SCREEN_WIDTH, iPanelY + 1, usColorBevelHi );
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iRightWingX, iPanelY + 1, SCREEN_WIDTH, iPanelY + 2, usColorBorder );
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iRightWingX, SCREEN_HEIGHT - 1, SCREEN_WIDTH, SCREEN_HEIGHT, usColorBevelLo );

		// Left seam against central panel
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iRightWingX, iPanelY, iRightWingX + 1, SCREEN_HEIGHT, usColorBevelLo );
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iRightWingX + 1, iPanelY, iRightWingX + 2, SCREEN_HEIGHT, usColorBevelHi );

		// Header bar
		const INT32 iHdrPad = 4;
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iRightWingX + iHdrPad, iPanelY + 3, SCREEN_WIDTH - iHdrPad, iPanelY + 17, usColorHeader );
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iRightWingX + iHdrPad, iPanelY + 17, SCREEN_WIDTH - iHdrPad, iPanelY + 18, usColorGreen );

		SetFont( SMALLFONT1 );
		SetFontForeground( FONT_MCOLOR_LTGREEN );
		SetFontBackground( FONT_MCOLOR_BLACK );
		SetFontDestBuffer( FRAME_BUFFER, 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, FALSE );
		mprintf( iRightWingX + iHdrPad + 6, iPanelY + 5, L"[ COMBAT RADIO FEED ]" );

		// Collect the most recent messages from the tactical scroll string list
		ScrollStringStPtr pCur = pStringS;
		INT32 iTotalMsgs = 0;
		while ( pCur != NULL )
		{
			iTotalMsgs++;
			if ( pCur->pNext == NULL )
				break;
			pCur = pCur->pNext;
		}

		if ( pCur != NULL )
		{
			// Walk backwards to gather up to 5 latest messages
			ScrollStringStPtr pMsgs[ 5 ];
			INT32 iCount = 0;
			while ( pCur != NULL && iCount < 5 )
			{
				pMsgs[ iCount++ ] = pCur;
				pCur = pCur->pPrev;
			}

			// Render from oldest to newest
			SetFont( TINYFONT1 );
			INT32 iMsgY = iPanelY + 22;
			for ( INT32 m = iCount - 1; m >= 0; --m )
			{
				if ( pMsgs[ m ] != NULL && pMsgs[ m ]->pString16 != NULL )
				{
					SetFontForeground( pMsgs[ m ]->usColor );
					mprintf( iRightWingX + iHdrPad + 6, iMsgY, L"%s", pMsgs[ m ]->pString16 );
					iMsgY += 14;
				}
			}
		}
		else
		{
			SetFont( TINYFONT1 );
			SetFontForeground( FONT_DKGREEN );
			mprintf( iRightWingX + iHdrPad + 6, iPanelY + 30, L"[ RADIO SILENCE - ALL CHANNELS SECURE ]" );
		}
	}
}
