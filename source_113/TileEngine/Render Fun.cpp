	#include "Render Fun.h"
	#include "sysutil.h"
	#include "DEBUG.H"
	#include "worldman.h"
	#include "Isometric Utils.h"
	#include "renderworld.h"
	#include "fov.h"
	#include "Fog Of War.h"
	#include "Dialogue Control.h"
	#include "random.h"
	#include "WorldRenderBridge.h"
	#include <vector>

// Room Information
//UINT8						gubWorldRoomInfo[ WORLD_MAX ];
//DBrot: More Rooms
//UINT8*						gubWorldRoomInfo = NULL;
UINT16*						gusWorldRoomInfo = NULL;
UINT8						gubWorldRoomHidden[ MAX_ROOMS ];


// ── Smooth roof dissolve ─────────────────────────────────────────────────────
// Rendering a roof that is about to be hidden is decided in renderworld.cpp: as
// long as a fade is in flight the roof node keeps its normal flags and the GPU
// instance is tagged with the remaining opacity in outline bits 24..27 plus the
// 0x10000000 fade-active flag. When the timer runs out the regular
// LEVELNODE_HIDDEN path is applied exactly once.
static const UINT32 kRoofFadeDurationMs = 300;
// WORLD_MAX is a runtime value (guiWorldCols * guiWorldRows), so the fade clock is
// a dynamic table sized when the room database starts.
static std::vector<UINT32> s_roofFadeStart; // 0 = no fade in flight

static inline void RoofFadeEnsureSize(void)
{
	if (s_roofFadeStart.size() != (size_t)WORLD_MAX)
	{
		s_roofFadeStart.assign((size_t)WORLD_MAX, 0u);
	}
}

static inline UINT32 RoofFadeClock(void)
{
	// GetTickCount() is monotonic; +1 keeps 0 reserved for "no fade in flight".
	return (UINT32)GetTickCount() | 1u;
}

void RoofFadeReset(void)
{
	s_roofFadeStart.assign((size_t)WORLD_MAX, 0u);
}

static BOOLEAN RoofFadeEnabled(void)
{
	// The CPU blit path cannot dither, so without GPU-owned blits the old instant
	// hide is the only correct behaviour. Basements/caves hide no roofs anyway.
	return WorldRenderBridgeOwnsBlits() && !gfBasement && !gfCaves;
}

static BOOLEAN RoofFadeActive(INT32 sGridNo)
{
	return (!TileIsOutOfBounds(sGridNo) &&
	        (size_t)sGridNo < s_roofFadeStart.size() &&
	        s_roofFadeStart[sGridNo] != 0) ? TRUE : FALSE;
}

BOOLEAN RoofFadeBegin(INT32 sGridNo)
{
	if (TileIsOutOfBounds(sGridNo) || !RoofFadeEnabled())
	{
		return FALSE;
	}
	RoofFadeEnsureSize();
	const UINT32 cur = s_roofFadeStart[sGridNo];
	if (cur == 0 || (cur & 0x80000000u) != 0u)
	{
		s_roofFadeStart[sGridNo] = RoofFadeClock();
	}
	return TRUE;
}

static void RoofFadeCommit(INT32 sGridNo, UINT32 uiNow)
{
	SetRoofIndexFlagsFromTypeRange(sGridNo, FIRSTTEXTURE, FIRSTSWITCHES, LEVELNODE_HIDDEN);
	if (gGameExternalOptions.fHideExploredRoomRoofStructures)
	{
		SetOnRoofIndexFlagsFromTypeRange(sGridNo, FIRSTTEXTURE, FIRSTSWITCHES, LEVELNODE_HIDDEN);
	}
	// Mark "hidden at uiNow". The high bit keeps the marker distinct from a live
	// fade; DitherLevel returns 0 for every roof node of this tile within the same
	// tick, so the commit frame is discarded as a whole rather than half opaque.
	s_roofFadeStart[sGridNo] = uiNow | 0x80000000u;
}

UINT8 RoofFadeDitherLevel(INT32 sGridNo)
{
	if (TileIsOutOfBounds(sGridNo) || (size_t)sGridNo >= s_roofFadeStart.size())
	{
		return 15;
	}
	const UINT32 started = s_roofFadeStart[sGridNo];
	if (started == 0)
	{
		return 15;
	}
	const UINT32 now = RoofFadeClock();
	if ((started & 0x80000000u) != 0u)
	{
		// Committed: discard the rest of this tick, then report "no fade" so the
		// (now HIDDEN) roof is simply not submitted any more.
		return (started == (now | 0x80000000u)) ? 0 : 15;
	}
	const UINT32 elapsed = (now >= started) ? (now - started) : 0;
	if (elapsed >= kRoofFadeDurationMs)
	{
		// Apply the real hide now. Returning 0 makes this very frame render the
		// roof fully discarded, so there is no one-frame opaque pop.
		RoofFadeCommit(sGridNo, now);
		return 0;
	}
	UINT32 level = 15u - (elapsed * 15u) / kRoofFadeDurationMs;
	if (level < 1u)
	{
		level = 1u;
	}
	return (UINT8)level;
}

BOOLEAN InitRoomDatabase( )
{
	//memset( gubWorldRoomInfo, NO_ROOM, sizeof( gubWorldRoomInfo ) );
	memset( gubWorldRoomHidden, TRUE, sizeof( gubWorldRoomHidden ) );
	return( TRUE );
}

void ShutdownRoomDatabase( )
{

}
//DBrot: More Rooms
void SetTileRoomNum( INT32 sGridNo, UINT16 usRoomNum )
{
	// Add to global room list
	gusWorldRoomInfo[ sGridNo ] = usRoomNum;
}
//DBrot: More Rooms
void SetTileRangeRoomNum( SGPRect *pSelectRegion, UINT8 usRoomNum )
{
	INT32 cnt1, cnt2;

	for ( cnt1 = pSelectRegion->iTop; cnt1 <= pSelectRegion->iBottom; cnt1++ )
	{
		for ( cnt2 = pSelectRegion->iLeft; cnt2 <= pSelectRegion->iRight; cnt2++ )
		{
			gusWorldRoomInfo[ MAPROWCOLTOPOS( cnt1, cnt2 ) ] = usRoomNum;
		}
	}

}
//DBrot: More Rooms
BOOLEAN InARoom( INT32 sGridNo, UINT16 *pusRoomNo )
{
	// WANNE: Bugzilla #360: Crash when moving via helicopter from museum sector
	if ( sGridNo >= 0 && gusWorldRoomInfo[ sGridNo ] != NO_ROOM )
    {
		if ( pusRoomNo )
		{
			*pusRoomNo = gusWorldRoomInfo[ sGridNo ];
		}
		return( TRUE );
	}

	return( FALSE );
}

//DBrot: More Rooms
BOOLEAN InAHiddenRoom( INT32 sGridNo, UINT16 *pusRoomNo )
{
	if ( sGridNo >= 0 && gusWorldRoomInfo[ sGridNo ] != NO_ROOM )
	{
		if ( (gubWorldRoomHidden[ gusWorldRoomInfo[ sGridNo ] ] ) )
		{
			*pusRoomNo = gusWorldRoomInfo[ sGridNo ];
			return( TRUE );
		}
	}

	return( FALSE );
}


// @@ATECLIP TO WORLD!
void SetRecalculateWireFrameFlagRadius(INT16 sX, INT16 sY, INT16 sRadius)
{
	INT16 sCountX, sCountY;
	UINT32 uiTile;

	for(sCountY=sY-sRadius; sCountY < (sY+sRadius+2); sCountY++)
	{
		for(sCountX=sX-sRadius; sCountX < (sX+sRadius+2); sCountX++)
		{
			uiTile=MAPROWCOLTOPOS(sCountY, sCountX);

			gpWorldLevelData[uiTile].uiFlags |= MAPELEMENT_RECALCULATE_WIREFRAMES;

		}
	}
}


void SetGridNoRevealedFlag( INT32 sGridNo )
{
//	UINT32 cnt;
//	ITEM_POOL					*pItemPool;
//	INT16							sX, sY;
	LEVELNODE					*pNode = NULL;
	STRUCTURE					*pStructure, *pBase;

	// Set hidden flag, for any roofs
	//SetRoofIndexFlagsFromTypeRange( sGridNo, FIRSTROOF, FOURTHROOF, LEVELNODE_HIDDEN	);
	// anv: we possibly can put other things on roof
	if ( !RoofFadeBegin( sGridNo ) )
	{
		SetRoofIndexFlagsFromTypeRange( sGridNo, FIRSTTEXTURE, FIRSTSWITCHES, LEVELNODE_HIDDEN );
	}
	// anv: hide stuff on roof in explored rooms at ground level view (sandbags and other crap)
	// With a dissolve in flight the structures on the roof are hidden by RoofFadeCommit
	// together with the roof itself, so the whole room disappears as one smooth unit.
	if( gGameExternalOptions.fHideExploredRoomRoofStructures && !RoofFadeActive( sGridNo ) )
		SetOnRoofIndexFlagsFromTypeRange( sGridNo, FIRSTTEXTURE, FIRSTSWITCHES, LEVELNODE_HIDDEN );

	// ATE: Do this only if we are in a room...
	if ( gusWorldRoomInfo[ sGridNo ] != NO_ROOM )
	{
		SetStructAframeFlags(	sGridNo, LEVELNODE_HIDDEN );
		// Find gridno one east as well...
		
		if ( ( sGridNo + WORLD_COLS ) < MAX_MAP_POS )
		{
			SetStructAframeFlags(	sGridNo + WORLD_COLS, LEVELNODE_HIDDEN );
		}

		if ( ( sGridNo + 1 ) < MAX_MAP_POS )
		{
			SetStructAframeFlags(	sGridNo + 1, LEVELNODE_HIDDEN );
		}
	}

	// Set gridno as revealed
	gpWorldLevelData[ sGridNo ].uiFlags |= MAPELEMENT_REVEALED;
	if( gfCaves )
	{
		RemoveFogFromGridNo( sGridNo );
	}

	// ATE: If there are any structs here, we can render them with the obscured flag!
	// Look for anything but walls pn this gridno!
	pStructure	=  gpWorldLevelData[ sGridNo ].pStructureHead;

	while ( pStructure != NULL )
	{
		if ( pStructure->sCubeOffset == STRUCTURE_ON_GROUND || ( pStructure->fFlags & STRUCTURE_SLANTED_ROOF ) )
		{
			if ( ( (pStructure->fFlags & STRUCTURE_OBSTACLE ) && !( pStructure->fFlags & ( STRUCTURE_PERSON | STRUCTURE_CORPSE ) ) ) || ( pStructure->fFlags & STRUCTURE_SLANTED_ROOF ) )
			{
				pBase = FindBaseStructure( pStructure );
				//Ja25: DEF: 10/12/99		Added because ...
				if( pBase == NULL )
				{
					pStructure = pStructure->pNext;
					Assert( 0 );
					continue;
				}

				// Get LEVELNODE for struct and remove!
				pNode = FindLevelNodeBasedOnStructure( pBase->sGridNo, pBase );

				if( pNode )
					pNode->uiFlags |= LEVELNODE_SHOW_THROUGH;

				if ( pStructure->fFlags & STRUCTURE_SLANTED_ROOF )
				{
					AddSlantRoofFOVSlot( pBase->sGridNo );

					// Set hidden...
					pNode->uiFlags |= LEVELNODE_HIDDEN;

				}
			}
		}

		pStructure = pStructure->pNext;
	}

	gubWorldRoomHidden[ gusWorldRoomInfo[ sGridNo ] ] = FALSE;

}


void ExamineGridNoForSlantRoofExtraGraphic( INT32 sCheckGridNo )
{
	LEVELNODE					*pNode = NULL;
	STRUCTURE					*pStructure, *pBase;
	UINT8 ubLoop;
	DB_STRUCTURE_TILE	**	ppTile;
	INT32 sGridNo;
	UINT16						usIndex;
	BOOLEAN						fChanged = FALSE;

	// CHECK FOR A SLANTED ROOF HERE....
	pStructure = FindStructure( sCheckGridNo, STRUCTURE_SLANTED_ROOF );

	if ( pStructure != NULL )
	{
		// We have a slanted roof here ... find base and remove...
		pBase = FindBaseStructure( pStructure );

		// Get LEVELNODE for struct and remove!
		pNode = FindLevelNodeBasedOnStructure( pBase->sGridNo, pBase );

		// Loop through each gridno and see if revealed....
		for ( ubLoop = 0; ubLoop < pBase->pDBStructureRef->pDBStructure->ubNumberOfTiles; ubLoop++ )
		{
			ppTile = pBase->pDBStructureRef->ppTile;
			sGridNo = AddPosRelToBase(pBase->sGridNo, ppTile[ubLoop]);
			if (sGridNo < 0 || sGridNo > WORLD_MAX)
			{
				continue;
			}

			// Given gridno,
			// IF NOT REVEALED AND HIDDEN....
			if ( !( gpWorldLevelData[ sGridNo ].uiFlags & MAPELEMENT_REVEALED ) && pNode->uiFlags & LEVELNODE_HIDDEN )
			{
				// Add graphic if one does not already exist....
				if ( !TypeExistsInRoofLayer( sGridNo, SLANTROOFCEILING, &usIndex ) )
				{
					// Add
					AddRoofToHead( sGridNo, SLANTROOFCEILING1 );
					fChanged = TRUE;
				}
			}

			// Revealed?
			if ( gpWorldLevelData[ sGridNo ].uiFlags & MAPELEMENT_REVEALED )
			{
				///Remove any slant roof items if they exist
				if ( TypeExistsInRoofLayer( sGridNo, SLANTROOFCEILING, &usIndex ) )
				{
					RemoveRoof( sGridNo, usIndex );
					fChanged = TRUE;
				}
			}

		}
	}

	if ( fChanged )
	{
		// DIRTY THE WORLD!
		InvalidateWorldRedundency();
		SetRenderFlags(RENDER_FLAG_FULL );
	}

}

//DBrot: More Rooms
void RemoveRoomRoof( INT32 sGridNo, UINT16 usRoomNum, SOLDIERTYPE *pSoldier )
{
	INT32			cnt;
	ITEM_POOL					*pItemPool;
	INT16							sX, sY;
	BOOLEAN						fSaidItemSeenQuote = FALSE;

//	STRUCTURE					*pStructure;//, *pBase;

	// LOOP THORUGH WORLD AND CHECK ROOM INFO
	for ( cnt = 0; cnt < WORLD_MAX; ++cnt )
	{
		if ( gusWorldRoomInfo[ cnt ] == usRoomNum )
		{
			SetGridNoRevealedFlag( cnt );//dnl ch56 141009

			//RemoveRoofIndexFlagsFromTypeRange( cnt, FIRSTROOF, SECONDSLANTROOF, LEVELNODE_REVEAL );
			// anv: we possibly can put other things on roof
			RemoveRoofIndexFlagsFromTypeRange( cnt, FIRSTTEXTURE, FIRSTSWITCHES, LEVELNODE_REVEAL );
			// anv: hide stuff on roof in explored rooms at ground level view (sandbags and other crap)
			if( gGameExternalOptions.fHideExploredRoomRoofStructures )
				RemoveOnRoofIndexFlagsFromTypeRange( cnt, FIRSTTEXTURE, FIRSTSWITCHES, LEVELNODE_REVEAL );
			//RemoveAllOnRoofsOfTypeRange( cnt, FIRSTTEXTURE, FIRSTSWITCHES );

			// Reveal any items if here!
			if ( GetItemPoolFromGround( cnt, &pItemPool ) )
			{
				// Set visible! ( only if invisible... )
				if ( SetItemPoolVisibilityOn( pItemPool, INVISIBLE, TRUE ) )
				{
					if ( !fSaidItemSeenQuote )
					{
						fSaidItemSeenQuote = TRUE;

						if ( pSoldier != NULL )
						{
						//ddd
							//TacticalCharacterDialogue( pSoldier, (UINT16)( QUOTE_SPOTTED_SOMETHING_ONE + Random( 2 ) ) );
							if(Chance(gGameExternalOptions.iChanceSayAnnoyingPhrase) )
								TacticalCharacterDialogue( pSoldier, (UINT16)( QUOTE_SPOTTED_SOMETHING_ONE + Random( 2 ) ) );
								//ddd
						}
					}
				}
			}

			// OK, re-set writeframes ( in a radius )
			// Get XY
			ConvertGridNoToXY( cnt, &sX, &sY );
			SetRecalculateWireFrameFlagRadius( sX, sY, 2 );

			// Also hide roof/slant-roof tiles sitting on adjacent NO_ROOM perimeter wall/eave tiles
			for ( INT32 dy = -1; dy <= 1; ++dy )
			{
				for ( INT32 dx = -1; dx <= 1; ++dx )
				{
					if ( dx == 0 && dy == 0 ) continue;
					INT32 nbr = cnt + dy * WORLD_COLS + dx;
					if ( nbr >= 0 && nbr < WORLD_MAX &&
					     gusWorldRoomInfo[ nbr ] == NO_ROOM &&
					     ( gpWorldLevelData[ nbr ].pRoofHead != NULL || FindStructure( nbr, STRUCTURE_SLANTED_ROOF ) != NULL ) )
					{
						SetGridNoRevealedFlag( nbr );
						RemoveRoofIndexFlagsFromTypeRange( nbr, FIRSTTEXTURE, FIRSTSWITCHES, LEVELNODE_REVEAL );
						if ( gGameExternalOptions.fHideExploredRoomRoofStructures )
							RemoveOnRoofIndexFlagsFromTypeRange( nbr, FIRSTTEXTURE, FIRSTSWITCHES, LEVELNODE_REVEAL );
					}
				}
			}
		}
	}

	//for ( cnt = 0; cnt < WORLD_MAX; cnt++ )
	//{
	//	if ( gubWorldRoomInfo[ cnt ] == bRoomNum )
	//	{
	//		ExamineGridNoForSlantRoofExtraGraphic( (INT16)cnt );
	//	}
	//}

	// Flugente: additional dialogue
	if ( pSoldier )
		AdditionalTacticalCharacterDialogue_CallsLua( pSoldier, ADE_DISCOVER_ROOM, usRoomNum );

	// DIRTY THE WORLD!
	InvalidateWorldRedundency();
	SetRenderFlags(RENDER_FLAG_FULL );
	
	CalculateWorldWireFrameTiles( FALSE );
}


BOOLEAN AddSpecialTileRange( SGPRect *pSelectRegion	)
{
	INT32 cnt1, cnt2;

	for ( cnt1 = pSelectRegion->iTop; cnt1 <= pSelectRegion->iBottom; cnt1++ )
	{
		for ( cnt2 = pSelectRegion->iLeft; cnt2 <= pSelectRegion->iRight; cnt2++ )
		{
			AddObjectToHead( MAPROWCOLTOPOS( cnt1, cnt2 ), SPECIALTILE_MAPEXIT ); 
		}
	}

	return( TRUE );
}


BOOLEAN RemoveSpecialTileRange( SGPRect *pSelectRegion	)
{
	INT32 cnt1, cnt2;

	for ( cnt1 = pSelectRegion->iTop; cnt1 <= pSelectRegion->iBottom; cnt1++ )
	{
		for ( cnt2 = pSelectRegion->iLeft; cnt2 <= pSelectRegion->iRight; cnt2++ )
		{
			RemoveObject( MAPROWCOLTOPOS( cnt1, cnt2 ), SPECIALTILE_MAPEXIT ); 
		}
	}

	return( TRUE );
}

