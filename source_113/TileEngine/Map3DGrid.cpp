#include "Map3DGrid.h"

#include "worlddef.h"
#include "Debug.h"
#include "DebugConsole.h"
#include "worldman.h"
#include "tiledef.h"
#include "Isometric Utils.h"
#include "Structure Internals.h"
#include "FileMan.h"
#include "Debug.h"
#include "Map Information.h"
#include "Keys.h"
#include "Exit Grids.h"
#include "Scheduling.h"
#include "lighting.h"
#include "environment.h"
#include "jascreens.h"
#include "Sys Globals.h"
#include "World Items.h"
#include "Soldier Init List.h"
#include "Soldier Control.h"
#include "Overhead.h"
#include "Map Edgepoints.h"
#include "Handle Items.h"
#include "Lighting.h"
#include "opplist.h"
#include "input.h"
#include "himage.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

extern MAP_ELEMENT *gpWorldLevelData;

// Globals not always externed in headers (defined in engine .cpp files)
extern INT32 giCurrentTilesetID;
extern BOOLEAN gfBasement;
extern BOOLEAN gfCaves;
extern UINT8 ubAmbientLightLevel;
extern UINT16 *gusWorldRoomInfo;

extern DOOR *DoorTable;
extern UINT8 gubNumDoors;

extern DOOR_STATUS *gpDoorStatus;
extern UINT8 gubNumDoorStatus;

extern EXITGRID *ExitGridTable;
extern UINT16 gusNumExitGrids;

extern SCHEDULENODE *gpScheduleList;

extern LIGHT_SPRITE LightSprites[];
extern STR pLightNames[];

extern UINT32 guiNumWorldItems;
extern UINT32 guiNumMercSlots;
extern SOLDIERTYPE *MercSlots[];

namespace
{
	Map3DGridScheme gCurrentMap3DGrid;
	BOOLEAN gHasCurrentMap3DGrid = FALSE;
	char gCurrentMap3DGridMapName[260] = {0};

	// Logical base Z per layer so bottom-up ordering is stable across layers.
	// These are scheme-level offsets (not pixel-perfect render Z), giving a clear
	// vertical stacking: land < object < struct < shadow < roof < onroof.
	INT32 LayerBaseZ(Map3DLayer layer)
	{
		switch (layer)
		{
			case MAP3D_LAYER_LAND:   return 0;
			case MAP3D_LAYER_OBJECT: return 10;
			case MAP3D_LAYER_STRUCT: return 20;
			case MAP3D_LAYER_SHADOW: return 25;
			case MAP3D_LAYER_ROOF:   return 40;
			case MAP3D_LAYER_ONROOF: return 50;
			default:                 return 0;
		}
	}

	LEVELNODE* GetLayerHead(MAP_ELEMENT& elem, Map3DLayer layer)
	{
		switch (layer)
		{
			case MAP3D_LAYER_LAND:   return elem.pLandHead;   // first land node
			case MAP3D_LAYER_OBJECT: return elem.pObjectHead;
			case MAP3D_LAYER_STRUCT: return elem.pStructHead;
			case MAP3D_LAYER_SHADOW: return elem.pShadowHead;
			case MAP3D_LAYER_ROOF:   return elem.pRoofHead;
			case MAP3D_LAYER_ONROOF: return elem.pOnRoofHead;
			default:                 return NULL;
		}
	}

	void AppendNode(const LEVELNODE* pNode, Map3DLayer layer, INT32 gridNo, INT32 gx, INT32 gy,
	                INT16 cellHeight, Map3DGridScheme& scheme)
	{
		if (pNode == NULL)
		{
			return;
		}

		UINT32 uiType = 0;
		UINT16 usSub = 0;
		GetTileType(pNode->usIndex, &uiType);
		GetSubIndexFromTileIndex(pNode->usIndex, &usSub);

		Map3DTilePlacement p;
		p.gridNo = gridNo;
		p.gridX = gx;
		p.gridY = gy;
		p.layer = (UINT8)layer;
		p.layerOrder = (INT32)scheme.layerCounts[layer];
		p.usIndex = pNode->usIndex;
		p.uiType = uiType;
		p.usSubIndex = usSub;
		p.sRelativeX = pNode->sRelativeX;
		p.sRelativeY = pNode->sRelativeY;
		p.sRelativeZ = pNode->sRelativeZ;
		p.sCellHeight = cellHeight;
		p.worldZ = (INT32)cellHeight + (INT32)pNode->sRelativeZ + LayerBaseZ(layer);
		p.uiFlags = pNode->uiFlags;

		scheme.placements.push_back(p);
		scheme.layerCounts[layer]++;
	}
}

BOOLEAN BuildMap3DGrid(Map3DGridScheme& outScheme, const Map3DGridBuildOptions* pOptions)
{
	Map3DGridBuildOptions opts;
	opts.includeShadows = FALSE;
	if (pOptions != NULL)
	{
		opts = *pOptions;
	}

	outScheme.cols = 0;
	outScheme.rows = 0;
	outScheme.totalCells = 0;
	outScheme.tilesetID = 0;
	std::memset(&outScheme.mapInfo, 0, sizeof(outScheme.mapInfo));
	std::memset(&outScheme.ambient, 0, sizeof(outScheme.ambient));
	outScheme.cells.clear();
	outScheme.placements.clear();
	outScheme.structures.clear();
	outScheme.doorDefs.clear();
	outScheme.doorStatuses.clear();
	outScheme.exitGrids.clear();
	outScheme.schedules.clear();
	outScheme.mapLights.clear();
	outScheme.edgepoints = Map3DEdgepoints();
	outScheme.worldItemCount = 0;
	outScheme.soldierInitCount = 0;
	outScheme.edgepointArrayCount = 0;
	for (int i = 0; i < MAP3D_LAYER_COUNT; ++i)
	{
		outScheme.layerCounts[i] = 0;
	}

	if (gpWorldLevelData == NULL)
	{
		return FALSE;
	}

	const INT32 cols = (INT32)WORLD_COLS;
	const INT32 rows = (INT32)WORLD_ROWS;
	if (cols <= 0 || rows <= 0)
	{
		return FALSE;
	}

	outScheme.cols = cols;
	outScheme.rows = rows;
	outScheme.totalCells = cols * rows;

	// --- Capture base/original map attributes ---
	outScheme.tilesetID = giCurrentTilesetID;

	outScheme.mapInfo.sNorthGridNo = gMapInformation.sNorthGridNo;
	outScheme.mapInfo.sEastGridNo = gMapInformation.sEastGridNo;
	outScheme.mapInfo.sSouthGridNo = gMapInformation.sSouthGridNo;
	outScheme.mapInfo.sWestGridNo = gMapInformation.sWestGridNo;
	outScheme.mapInfo.sCenterGridNo = gMapInformation.sCenterGridNo;
	outScheme.mapInfo.sIsolatedGridNo = gMapInformation.sIsolatedGridNo;
	outScheme.mapInfo.ubNumIndividuals = gMapInformation.ubNumIndividuals;
	outScheme.mapInfo.ubMapVersion = gMapInformation.ubMapVersion;
	outScheme.mapInfo.ubRestrictedScrollID = gMapInformation.ubRestrictedScrollID;
	outScheme.mapInfo.ubEditorSmoothingType = gMapInformation.ubEditorSmoothingType;

	outScheme.ambient.gfBasement = (UINT8)(gfBasement ? 1 : 0);
	outScheme.ambient.gfCaves = (UINT8)(gfCaves ? 1 : 0);
	outScheme.ambient.ubAmbientLightLevel = ubAmbientLightLevel;
	outScheme.ambient.ubNumLightColors = LightGetColors(outScheme.ambient.lightColors);
	if (outScheme.ambient.ubNumLightColors == 0) { outScheme.ambient.ubNumLightColors = 1; std::memset(outScheme.ambient.lightColors, 0, sizeof(outScheme.ambient.lightColors)); }

	// Per-cell base state (heights, flags, rooms)
	outScheme.cells.resize(outScheme.totalCells);
	for (INT32 i = 0; i < outScheme.totalCells; ++i)
	{
		MAP_ELEMENT& e = gpWorldLevelData[i];
		Map3DCellBase& c = outScheme.cells[i];
		c.uiFlags = e.uiFlags;
		c.ubExtFlags0 = e.ubExtFlags[0];
		c.ubExtFlags1 = e.ubExtFlags[1];
		c.sHeight = e.sHeight;
		c.usRoom = 0;
		if (gusWorldRoomInfo != NULL)
		{
			c.usRoom = gusWorldRoomInfo[i];
		}
	}

	// Door definitions (authored door table)
	if (DoorTable != NULL && gubNumDoors > 0)
	{
		outScheme.doorDefs.reserve(gubNumDoors);
		for (UINT8 di = 0; di < gubNumDoors; ++di)
		{
			Map3DDoorDef d;
			d.sGridNo = DoorTable[di].sGridNo;
			d.fLocked = (UINT8)(DoorTable[di].fLocked ? 1 : 0);
			d.ubTrapLevel = DoorTable[di].ubTrapLevel;
			d.ubTrapID = DoorTable[di].ubTrapID;
			d.ubLockID = DoorTable[di].ubLockID;
			d.bPerceivedLocked = DoorTable[di].bPerceivedLocked;
			d.bPerceivedTrapped = DoorTable[di].bPerceivedTrapped;
			d.bLockDamage = DoorTable[di].bLockDamage;
			outScheme.doorDefs.push_back(d);
		}
	}

	// Door runtime statuses (open/closed/perceived/busy)
	if (gpDoorStatus != NULL && gubNumDoorStatus > 0)
	{
		outScheme.doorStatuses.reserve(gubNumDoorStatus);
		for (UINT8 di = 0; di < gubNumDoorStatus; ++di)
		{
			Map3DDoorStatus ds;
			ds.sGridNo = gpDoorStatus[di].sGridNo;
			ds.ubFlags = gpDoorStatus[di].ubFlags;
			outScheme.doorStatuses.push_back(ds);
		}
	}

	// Exit grids
	if (ExitGridTable != NULL && gusNumExitGrids > 0)
	{
		outScheme.exitGrids.reserve(gusNumExitGrids);
		for (UINT16 ei = 0; ei < gusNumExitGrids; ++ei)
		{
			Map3DExitGrid eg;
			eg.iMapIndex = ExitGridTable[ei].iMapIndex;
			eg.usGridNo = ExitGridTable[ei].usGridNo;
			eg.ubGotoSectorX = ExitGridTable[ei].ubGotoSectorX;
			eg.ubGotoSectorY = ExitGridTable[ei].ubGotoSectorY;
			eg.ubGotoSectorZ = ExitGridTable[ei].ubGotoSectorZ;
			outScheme.exitGrids.push_back(eg);
		}
	}

	// NPC schedules (full SCHEDULENODE data)
	{
		SCHEDULENODE* pSch = gpScheduleList;
		while (pSch != NULL)
		{
			Map3DSchedule ms; std::memset(&ms, 0, sizeof(ms));
			ms.ubScheduleID = pSch->ubScheduleID;
			ms.ubSoldierID = (UINT8)pSch->ubSoldierID;
			ms.usFlags = pSch->usFlags;
			for (int si = 0; si < 4; ++si)
			{
				ms.usTime[si] = pSch->usTime[si];
				ms.usData1[si] = pSch->usData1[si];
				ms.usData2[si] = pSch->usData2[si];
				ms.ubAction[si] = pSch->ubAction[si];
			}
			outScheme.schedules.push_back(ms);
			pSch = pSch->next;
		}
	}

	// World items (full capture)
	outScheme.worldItems.clear();
	outScheme.worldItems.reserve(guiNumWorldItems);
	for (UINT32 wi = 0; wi < guiNumWorldItems; ++wi)
	{
		if (!gWorldItems[wi].fExists) continue;
		Map3DWorldItem mwi;
		mwi.item = gWorldItems[wi];
		outScheme.worldItems.push_back(mwi);
	}
	outScheme.worldItemCount = (UINT32)outScheme.worldItems.size();

	// Soldier init list (full capture)
	outScheme.soldierInits.clear();
	{
		SOLDIERINITNODE* pn = gSoldierInitHead;
		while (pn != NULL)
		{
			// SOLDIERCREATE_STRUCT owns an Inventory with std::vector members.
			// Never memset the whole struct: zero only the POD part and let the
			// constructor build the nontrivial part.
			Map3DSoldierInit msi;
			std::memset(&msi.basic, 0, sizeof(msi.basic));
			msi.fHasBasic = FALSE;
			msi.fHasDetailed = FALSE;
			msi.fHasBasic = (pn->pBasicPlacement != NULL);
			msi.fHasDetailed = (pn->pDetailedPlacement != NULL && pn->pBasicPlacement && pn->pBasicPlacement->fDetailedPlacement);
			if (msi.fHasBasic) msi.basic = *pn->pBasicPlacement;
			if (msi.fHasDetailed) msi.detailed = *pn->pDetailedPlacement;
			outScheme.soldierInits.push_back(msi);
			pn = pn->next;
		}
	}
	outScheme.soldierInitCount = (UINT32)outScheme.soldierInits.size();

	// Map lights (non-merc active lights)
	outScheme.mapLights.clear();
	for (UINT32 li = 0; li < MAX_LIGHT_SPRITES; ++li)
	{
		if (!(LightSprites[li].uiFlags & LIGHT_SPR_ACTIVE)) continue;
		// skip soldier-owned lights
		BOOLEAN fSoldierLight = FALSE;
		for (UINT32 si = 0; si < guiNumMercSlots && !fSoldierLight; ++si)
		{
			if (MercSlots[si] && MercSlots[si]->iLight == (INT32)li) fSoldierLight = TRUE;
		}
		if (fSoldierLight) continue;
		Map3DLightSprite ml; std::memset(&ml, 0, sizeof(ml));
		ml.iX = (INT16)LightSprites[li].iX;
		ml.iY = (INT16)LightSprites[li].iY;
		ml.iOldX = (INT16)LightSprites[li].iOldX;
		ml.iOldY = (INT16)LightSprites[li].iOldY;
		ml.iAnimSpeed = (INT16)LightSprites[li].iAnimSpeed;
		ml.iTemplate = (INT32)LightSprites[li].iTemplate;
		ml.uiFlags = LightSprites[li].uiFlags;
		ml.uiLightType = LightSprites[li].uiLightType;
		// template name
		if (LightSprites[li].iTemplate >= 0 && LightSprites[li].iTemplate < MAX_LIGHT_TEMPLATES && pLightNames[LightSprites[li].iTemplate])
			std::strncpy(ml.szName, pLightNames[LightSprites[li].iTemplate], sizeof(ml.szName)-1);
		outScheme.mapLights.push_back(ml);
	}
	// Edgepoints (all 8 arrays)
	{
		auto copyArr = [](std::vector<INT32>& dst, INT32* src, UINT16 sz) {
			dst.clear();
			if (src != NULL && sz > 0) { dst.assign(src, src + sz); }
		};
		copyArr(outScheme.edgepoints.n1, gps1stNorthEdgepointArray, gus1stNorthEdgepointArraySize);
		copyArr(outScheme.edgepoints.e1, gps1stEastEdgepointArray, gus1stEastEdgepointArraySize);
		copyArr(outScheme.edgepoints.s1, gps1stSouthEdgepointArray, gus1stSouthEdgepointArraySize);
		copyArr(outScheme.edgepoints.w1, gps1stWestEdgepointArray, gus1stWestEdgepointArraySize);
		copyArr(outScheme.edgepoints.n2, gps2ndNorthEdgepointArray, gus2ndNorthEdgepointArraySize);
		copyArr(outScheme.edgepoints.e2, gps2ndEastEdgepointArray, gus2ndEastEdgepointArraySize);
		copyArr(outScheme.edgepoints.s2, gps2ndSouthEdgepointArray, gus2ndSouthEdgepointArraySize);
		copyArr(outScheme.edgepoints.w2, gps2ndWestEdgepointArray, gus2ndWestEdgepointArraySize);
		outScheme.edgepoints.midN1 = gus1stNorthEdgepointMiddleIndex;
		outScheme.edgepoints.midE1 = gus1stEastEdgepointMiddleIndex;
		outScheme.edgepoints.midS1 = gus1stSouthEdgepointMiddleIndex;
		outScheme.edgepoints.midW1 = gus1stWestEdgepointMiddleIndex;
		outScheme.edgepoints.midN2 = gus2ndNorthEdgepointMiddleIndex;
		outScheme.edgepoints.midE2 = gus2ndEastEdgepointMiddleIndex;
		outScheme.edgepoints.midS2 = gus2ndSouthEdgepointMiddleIndex;
		outScheme.edgepoints.midW2 = gus2ndWestEdgepointMiddleIndex;
		outScheme.edgepointArrayCount =
			(UINT32)outScheme.edgepoints.n1.size() + (UINT32)outScheme.edgepoints.e1.size() +
			(UINT32)outScheme.edgepoints.s1.size() + (UINT32)outScheme.edgepoints.w1.size() +
			(UINT32)outScheme.edgepoints.n2.size() + (UINT32)outScheme.edgepoints.e2.size() +
			(UINT32)outScheme.edgepoints.s2.size() + (UINT32)outScheme.edgepoints.w2.size();
	}

	// Bottom-up by layers, then by cell in row-major order; within each layer list
	// preserve linked-list order (engine painter order for that layer/cell).
	for (UINT8 li = 0; li < MAP3D_LAYER_COUNT; ++li)
	{
		Map3DLayer layer = (Map3DLayer)li;
		if (layer == MAP3D_LAYER_SHADOW && !opts.includeShadows)
		{
			continue;
		}

		for (INT32 gy = 0; gy < rows; ++gy)
		{
			for (INT32 gx = 0; gx < cols; ++gx)
			{
				const INT32 gridNo = gy * cols + gx;
				MAP_ELEMENT& elem = gpWorldLevelData[gridNo];
				LEVELNODE* pNode = GetLayerHead(elem, layer);
				while (pNode != NULL)
				{
					AppendNode(pNode, layer, gridNo, gx, gy, (INT16)elem.sHeight, outScheme);
					pNode = pNode->pNext;
				}
			}
		}
	}

	// Capture structure/object states (doors, openables, etc.) so scenario state
	// like open/closed doors is preserved in the 3D map scheme.
	for (INT32 gy = 0; gy < rows; ++gy)
	{
		for (INT32 gx = 0; gx < cols; ++gx)
		{
			const INT32 gridNo = gy * cols + gx;
			MAP_ELEMENT& elem = gpWorldLevelData[gridNo];
			STRUCTURE* pStruct = elem.pStructureHead;
			while (pStruct != NULL)
			{
				Map3DStructureState s;
				s.gridNo = gridNo;
				s.gridX = gx;
				s.gridY = gy;
				s.fFlags = pStruct->fFlags;
				s.usStructureID = pStruct->usStructureID;
				s.sCubeOffset = pStruct->sCubeOffset;
				s.ubWallOrientation = pStruct->ubWallOrientation;
				s.ubStructureHeight = pStruct->ubStructureHeight;
				s.dbFlags = 0;
				s.ubArmour = 0;
				s.ubHitPoints = 0;
				if (pStruct->pDBStructureRef != NULL && pStruct->pDBStructureRef->pDBStructure != NULL)
				{
					s.dbFlags = pStruct->pDBStructureRef->pDBStructure->fFlags;
					s.ubArmour = pStruct->pDBStructureRef->pDBStructure->ubArmour;
					s.ubHitPoints = pStruct->pDBStructureRef->pDBStructure->ubHitPoints;
				}
				outScheme.structures.push_back(s);
				pStruct = pStruct->pNext;
			}
		}
	}

	return TRUE;
}

BOOLEAN ExportMap3DGrid(const Map3DGridScheme& scheme, const STR pPath)
{
	if (pPath == NULL)
	{
		return FALSE;
	}

	HWFILE hFile;
	hFile = FileOpen(pPath, FILE_ACCESS_WRITE | FILE_CREATE_ALWAYS, FALSE);
	if (!hFile)
	{
		return FALSE;
	}

	char line[1024];

	// Every line of the text package is written through this lambda so a failed
	// FileWrite (disk full, IO error) aborts the export instead of leaving a
	// truncated package that would later load as a half-empty sector.
	auto writeLine = [&](const char* pText) -> BOOLEAN
	{
		const UINT32 uiLen = (UINT32)std::strlen(pText);
		UINT32 uiWritten = 0;
		return (FileWrite(hFile, pText, uiLen, &uiWritten) && uiWritten == uiLen) ? TRUE : FALSE;
	};

	// v3 header: cols rows placements structures cells doorDefs doorStatuses exitGrids schedules lights worldItems soldierInits edgepointCount tilesetID
	std::snprintf(line, sizeof(line),
		"map3dgrid 3 %d %d %d %d %d %d %d %d %d %d %u %u %u %d\n",
		(int)scheme.cols, (int)scheme.rows,
		(int)scheme.placements.size(), (int)scheme.structures.size(),
		(int)scheme.cells.size(), (int)scheme.doorDefs.size(), (int)scheme.doorStatuses.size(),
		(int)scheme.exitGrids.size(), (int)scheme.schedules.size(), (int)scheme.mapLights.size(),
		(unsigned)scheme.worldItemCount, (unsigned)scheme.soldierInitCount, (unsigned)scheme.edgepointArrayCount,
		(int)scheme.tilesetID);
		if (!writeLine(line)) { FileClose(hFile); return FALSE; }

	std::snprintf(line, sizeof(line),
		"# layer_counts land=%u object=%u struct=%u shadow=%u roof=%u onroof=%u\n",
		scheme.layerCounts[MAP3D_LAYER_LAND],
		scheme.layerCounts[MAP3D_LAYER_OBJECT],
		scheme.layerCounts[MAP3D_LAYER_STRUCT],
		scheme.layerCounts[MAP3D_LAYER_SHADOW],
		scheme.layerCounts[MAP3D_LAYER_ROOF],
		scheme.layerCounts[MAP3D_LAYER_ONROOF]);
		if (!writeLine(line)) { FileClose(hFile); return FALSE; }

	// Map info & ambient
	std::snprintf(line, sizeof(line),
		"MAPINFO %d %d %d %d %d %d %u %u %u %u\n",
		(int)scheme.mapInfo.sNorthGridNo, (int)scheme.mapInfo.sEastGridNo,
		(int)scheme.mapInfo.sSouthGridNo, (int)scheme.mapInfo.sWestGridNo,
		(int)scheme.mapInfo.sCenterGridNo, (int)scheme.mapInfo.sIsolatedGridNo,
		(unsigned)scheme.mapInfo.ubNumIndividuals, (unsigned)scheme.mapInfo.ubMapVersion,
		(unsigned)scheme.mapInfo.ubRestrictedScrollID, (unsigned)scheme.mapInfo.ubEditorSmoothingType);
		if (!writeLine(line)) { FileClose(hFile); return FALSE; }

	std::snprintf(line, sizeof(line),
		"AMBIENT %u %u %u %u %u %u %u %u %u %u %u %u %u\n",
		(unsigned)scheme.ambient.gfBasement, (unsigned)scheme.ambient.gfCaves,
		(unsigned)scheme.ambient.ubAmbientLightLevel, (unsigned)scheme.ambient.ubNumLightColors,
		(unsigned)scheme.ambient.lightColors[0].peRed, (unsigned)scheme.ambient.lightColors[0].peGreen, (unsigned)scheme.ambient.lightColors[0].peBlue, (unsigned)scheme.ambient.lightColors[0].peFlags,
		(unsigned)scheme.ambient.lightColors[1].peRed, (unsigned)scheme.ambient.lightColors[1].peGreen, (unsigned)scheme.ambient.lightColors[1].peBlue, (unsigned)scheme.ambient.lightColors[1].peFlags,
		(unsigned)scheme.ambient.lightColors[2].peRed);
		if (!writeLine(line)) { FileClose(hFile); return FALSE; }
	std::snprintf(line, sizeof(line), "AMBC2 %u %u %u %u %u %u %u %u\n",
		(unsigned)scheme.ambient.lightColors[2].peGreen, (unsigned)scheme.ambient.lightColors[2].peBlue, (unsigned)scheme.ambient.lightColors[2].peFlags,
		0u,0u,0u,0u,0u);
		if (!writeLine(line)) { FileClose(hFile); return FALSE; }

	// Sections legend
	std::snprintf(line, sizeof(line),
		"# sections: C=cellBase P=placement S=structure DD=doorDef DS=doorStatus E=exitGrid SCH=schedule L=mapLight\n");
		if (!writeLine(line)) { FileClose(hFile); return FALSE; }

	for (size_t i = 0; i < scheme.cells.size(); ++i)
	{
		const Map3DCellBase& c = scheme.cells[i];
		std::snprintf(line, sizeof(line),
			"C %d %u %u %u %d %u\n",
			(int)i, (unsigned)c.uiFlags, (unsigned)c.ubExtFlags0, (unsigned)c.ubExtFlags1,
			(int)c.sHeight, (unsigned)c.usRoom);
			if (!writeLine(line)) { FileClose(hFile); return FALSE; }
	}

	for (size_t i = 0; i < scheme.placements.size(); ++i)
	{
		const Map3DTilePlacement& p = scheme.placements[i];
		std::snprintf(line, sizeof(line),
			"P %d %d %d %u %d %u %u %u %d %d %d %d %d %u\n",
			(int)p.gridNo, (int)p.gridX, (int)p.gridY,
			(unsigned)p.layer, (int)p.layerOrder,
			(unsigned)p.usIndex, (unsigned)p.uiType, (unsigned)p.usSubIndex,
			(int)p.sRelativeX, (int)p.sRelativeY, (int)p.sRelativeZ,
			(int)p.sCellHeight, (int)p.worldZ,
			(unsigned)p.uiFlags);
			if (!writeLine(line)) { FileClose(hFile); return FALSE; }
	}

	for (size_t i = 0; i < scheme.structures.size(); ++i)
	{
		const Map3DStructureState& s = scheme.structures[i];
		std::snprintf(line, sizeof(line),
			"S %d %d %d %u %u %d %u %u %u %u %u\n",
			(int)s.gridNo, (int)s.gridX, (int)s.gridY,
			(unsigned)s.fFlags, (unsigned)s.usStructureID,
			(int)s.sCubeOffset, (unsigned)s.ubWallOrientation, (unsigned)s.ubStructureHeight,
			(unsigned)s.dbFlags, (unsigned)s.ubArmour, (unsigned)s.ubHitPoints);
			if (!writeLine(line)) { FileClose(hFile); return FALSE; }
	}

	for (size_t i = 0; i < scheme.doorDefs.size(); ++i)
	{
		const Map3DDoorDef& d = scheme.doorDefs[i];
		std::snprintf(line, sizeof(line),
			"DD %d %u %u %u %u %d %d %d\n",
			(int)d.sGridNo, (unsigned)d.fLocked, (unsigned)d.ubTrapLevel, (unsigned)d.ubTrapID,
			(unsigned)d.ubLockID, (int)d.bPerceivedLocked, (int)d.bPerceivedTrapped, (int)d.bLockDamage);
			if (!writeLine(line)) { FileClose(hFile); return FALSE; }
	}

	for (size_t i = 0; i < scheme.doorStatuses.size(); ++i)
	{
		const Map3DDoorStatus& ds = scheme.doorStatuses[i];
		std::snprintf(line, sizeof(line),
			"DS %d %u\n",
			(int)ds.sGridNo, (unsigned)ds.ubFlags);
			if (!writeLine(line)) { FileClose(hFile); return FALSE; }
	}

	for (size_t i = 0; i < scheme.exitGrids.size(); ++i)
	{
		const Map3DExitGrid& eg = scheme.exitGrids[i];
		std::snprintf(line, sizeof(line),
			"E %d %d %u %u %u\n",
			(int)eg.iMapIndex, (int)eg.usGridNo,
			(unsigned)eg.ubGotoSectorX, (unsigned)eg.ubGotoSectorY, (unsigned)eg.ubGotoSectorZ);
			if (!writeLine(line)) { FileClose(hFile); return FALSE; }
	}

	for (size_t i = 0; i < scheme.schedules.size(); ++i)
	{
		const Map3DSchedule& sc = scheme.schedules[i];
		std::snprintf(line, sizeof(line),
			"SCH %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u\n",
			(unsigned)sc.ubScheduleID, (unsigned)sc.ubSoldierID, (unsigned)sc.usFlags,
			(unsigned)sc.usTime[0], (unsigned)sc.usTime[1], (unsigned)sc.usTime[2], (unsigned)sc.usTime[3],
			(unsigned)sc.usData1[0], (unsigned)sc.usData1[1], (unsigned)sc.usData1[2], (unsigned)sc.usData1[3],
			(unsigned)sc.usData2[0], (unsigned)sc.usData2[1], (unsigned)sc.usData2[2], (unsigned)sc.usData2[3],
			(unsigned)sc.ubAction[0], (unsigned)sc.ubAction[1], (unsigned)sc.ubAction[2], (unsigned)sc.ubAction[3]);
			if (!writeLine(line)) { FileClose(hFile); return FALSE; }
	}

	for (size_t i = 0; i < scheme.mapLights.size(); ++i)
	{
		const Map3DLightSprite& ls = scheme.mapLights[i];
		char safeName[32]; std::memset(safeName, 0, sizeof(safeName));
		std::strncpy(safeName, ls.szName, sizeof(safeName)-1);
		for (int c=0; safeName[c]; ++c) { if (safeName[c]==' '||safeName[c]=='\n'||safeName[c]=='\r'||safeName[c]=='\t') safeName[c]='_'; }
		std::snprintf(line, sizeof(line),
			"L %d %d %d %d %d %d %u %u %s\n",
			(int)ls.iX, (int)ls.iY, (int)ls.iOldX, (int)ls.iOldY, (int)ls.iAnimSpeed, (int)ls.iTemplate,
			(unsigned)ls.uiFlags, (unsigned)ls.uiLightType, safeName[0]?safeName:"NONE");
			if (!writeLine(line)) { FileClose(hFile); return FALSE; }
	}

	FileClose(hFile);

	// The companion carries edgepoints, world items, soldier placements, lights and
	// schedules. A package whose .bin is missing or unwritable is incomplete, so the
	// export as a whole must fail rather than ship a sector that silently lost them.
	if (!ExportMap3DGridBinaryCompanion(scheme, pPath))
	{
		return FALSE;
	}

	return TRUE;
}

BOOLEAN BuildAndExportMap3DGrid(const STR pPath, const Map3DGridBuildOptions* pOptions)
{
	Map3DGridScheme scheme;
	if (!BuildMap3DGrid(scheme, pOptions))
	{
		return FALSE;
	}
	return ExportMap3DGrid(scheme, pPath);
}

// SOLDIERTYPE::sGridNo is INT16, so no sector can hold more cells than that.
// SetWorldSize enforces the same cap; validating it here keeps a corrupt package
// from driving reserve()/resize() before the world arrays exist.
static const INT64 kM3GMaxGridCells = 32767;

BOOLEAN LoadMap3DGrid(Map3DGridScheme& outScheme, const STR pPath)
{
	if (pPath == NULL)
	{
		return FALSE;
	}

	HWFILE hFile = FileOpen(pPath, FILE_ACCESS_READ, FALSE);
	if (!hFile)
	{
		return FALSE;
	}

	UINT32 size = FileGetSize(hFile);
	if (size == 0 || size > 64U * 1024U * 1024U)
	{
		FileClose(hFile);
		return FALSE;
	}

	std::string buf;
	buf.resize(size);
	UINT32 bytesRead = 0;
	if (!FileRead(hFile, (PTR)&buf[0], size, &bytesRead) || bytesRead == 0)
	{
		FileClose(hFile);
		return FALSE;
	}
	FileClose(hFile);
	if (bytesRead < buf.size())
	{
		buf.resize(bytesRead);
	}

	outScheme.cols = 0;
	outScheme.rows = 0;
	outScheme.totalCells = 0;
	outScheme.tilesetID = 0;
	std::memset(&outScheme.mapInfo, 0, sizeof(outScheme.mapInfo));
	std::memset(&outScheme.ambient, 0, sizeof(outScheme.ambient));
	outScheme.cells.clear();
	outScheme.placements.clear();
	outScheme.structures.clear();
	outScheme.doorDefs.clear();
	outScheme.doorStatuses.clear();
	outScheme.exitGrids.clear();
	outScheme.schedules.clear();
	outScheme.mapLights.clear();
	outScheme.edgepoints = Map3DEdgepoints();
	outScheme.worldItemCount = 0;
	outScheme.soldierInitCount = 0;
	outScheme.edgepointArrayCount = 0;
	for (int i = 0; i < MAP3D_LAYER_COUNT; ++i)
	{
		outScheme.layerCounts[i] = 0;
	}

	size_t pos = 0;
	bool headerOk = false;
	int version = 1;
	while (pos < buf.size())
	{
		size_t end = buf.find('\n', pos);
		if (end == std::string::npos) end = buf.size();
		size_t lineEnd = end;
		if (lineEnd > pos && buf[lineEnd - 1] == '\r') lineEnd--;
		std::string line = buf.substr(pos, lineEnd - pos);
		pos = (end < buf.size()) ? end + 1 : buf.size();

		if (line.empty()) continue;
		if (line[0] == '#') continue;

		if (!headerOk)
		{
			int ver = 1, cols = 0, rows = 0, pcount = 0, scount = 0;
			int ccount = 0, ddcount = 0, dscount = 0, ecount = 0, schcount = 0, lcount = 0;
			unsigned wic = 0, sic = 0, epc = 0;
			int tilesetID = 0;
			// v3
			int n3 = std::sscanf(line.c_str(),
				"map3dgrid %d %d %d %d %d %d %d %d %d %d %d %u %u %u %d",
				&ver, &cols, &rows, &pcount, &scount, &ccount, &ddcount, &dscount, &ecount, &schcount, &lcount,
				&wic, &sic, &epc, &tilesetID);
			if (n3 >= 4)
			{
				// Header numbers drive every reserve() below, so they are validated
				// against what a real sector can physically be before being trusted.
				if (ver < 1 || ver > 3)
				{
					return FALSE;
				}
				if (cols < 1 || rows < 1 || cols > WORLD_COLS_MAX || rows > WORLD_ROWS_MAX)
				{
					return FALSE;
				}
				if ((INT64)cols * (INT64)rows > kM3GMaxGridCells)
				{
					return FALSE;
				}

				const size_t maxCells = (size_t)cols * (size_t)rows;
				const size_t maxPlacements = maxCells * 96; // 6 layers, 15 tiles each

				if (pcount < 0 || (size_t)pcount > maxPlacements) return FALSE;
				if (n3 >= 5 && (scount < 0 || (size_t)scount > maxPlacements)) return FALSE;
				if (n3 >= 6 && (ccount < 0 || (size_t)ccount > maxCells)) return FALSE;
				if (n3 >= 7 && (ddcount < 0 || (size_t)ddcount > maxCells)) return FALSE;
				if (n3 >= 8 && (dscount < 0 || (size_t)dscount > maxCells)) return FALSE;
				if (n3 >= 9 && (ecount < 0 || (size_t)ecount > maxCells)) return FALSE;
				if (n3 >= 10 && (schcount < 0 || (size_t)schcount > 65535)) return FALSE;
				if (n3 >= 11 && (lcount < 0 || (size_t)lcount > 65535)) return FALSE;

				version = ver;
				outScheme.cols = cols;
				outScheme.rows = rows;
				outScheme.totalCells = cols * rows;
				if (pcount > 0) outScheme.placements.reserve((size_t)pcount);
				if (n3 >= 5 && scount > 0) outScheme.structures.reserve((size_t)scount);
				if (n3 >= 6 && ccount > 0) outScheme.cells.reserve((size_t)ccount);
				if (n3 >= 7 && ddcount > 0) outScheme.doorDefs.reserve((size_t)ddcount);
				if (n3 >= 8 && dscount > 0) outScheme.doorStatuses.reserve((size_t)dscount);
				if (n3 >= 9 && ecount > 0) outScheme.exitGrids.reserve((size_t)ecount);
				if (n3 >= 10 && schcount > 0) outScheme.schedules.reserve((size_t)schcount);
				if (n3 >= 11 && lcount > 0) outScheme.mapLights.reserve((size_t)lcount);
				if (n3 >= 12) outScheme.worldItemCount = wic;
				if (n3 >= 13) outScheme.soldierInitCount = sic;
				if (n3 >= 14) outScheme.edgepointArrayCount = epc;
				if (n3 >= 15) outScheme.tilesetID = tilesetID;
				headerOk = true;
			}
			continue;
		}

		if (line.rfind("MAPINFO", 0) == 0)
		{
			int n = 0,e = 0,s = 0,w = 0,c = 0,iso = 0;
			unsigned indiv = 0, mv = 0, rs = 0, sm = 0;
			if (std::sscanf(line.c_str(), "MAPINFO %d %d %d %d %d %d %u %u %u %u",
				&n,&e,&s,&w,&c,&iso,&indiv,&mv,&rs,&sm) == 10)
			{
				outScheme.mapInfo.sNorthGridNo = n; outScheme.mapInfo.sEastGridNo = e;
				outScheme.mapInfo.sSouthGridNo = s; outScheme.mapInfo.sWestGridNo = w;
				outScheme.mapInfo.sCenterGridNo = c; outScheme.mapInfo.sIsolatedGridNo = iso;
				outScheme.mapInfo.ubNumIndividuals = (UINT16)indiv; outScheme.mapInfo.ubMapVersion = (UINT8)mv;
				outScheme.mapInfo.ubRestrictedScrollID = (UINT8)rs; outScheme.mapInfo.ubEditorSmoothingType = (UINT8)sm;
			}
			continue;
		}
		if (line.rfind("AMBC2", 0) == 0)
		{
			unsigned g2=0,b2=0,f2=0;
			if (std::sscanf(line.c_str(), "AMBC2 %u %u %u", &g2, &b2, &f2) >= 3)
			{
				outScheme.ambient.lightColors[2].peGreen = (UINT8)g2;
				outScheme.ambient.lightColors[2].peBlue = (UINT8)b2;
				outScheme.ambient.lightColors[2].peFlags = (UINT8)f2;
			}
			continue;
		}
		if (line.rfind("AMBIENT", 0) == 0)
		{
			unsigned b=0,cv=0,al=0,nc=1;
			unsigned r0=0,g0=0,b0=0,f0=0,r1=0,g1=0,b1=0,f1=0,r2=0;
			int n = std::sscanf(line.c_str(), "AMBIENT %u %u %u %u %u %u %u %u %u %u %u %u %u",
				&b,&cv,&al,&nc,&r0,&g0,&b0,&f0,&r1,&g1,&b1,&f1,&r2);
			outScheme.ambient.gfBasement = (UINT8)b;
			outScheme.ambient.gfCaves = (UINT8)cv;
			outScheme.ambient.ubAmbientLightLevel = (UINT8)al;
			if (n >= 13)
			{
				outScheme.ambient.ubNumLightColors = (UINT8)nc;
				outScheme.ambient.lightColors[0].peRed=(UINT8)r0; outScheme.ambient.lightColors[0].peGreen=(UINT8)g0; outScheme.ambient.lightColors[0].peBlue=(UINT8)b0; outScheme.ambient.lightColors[0].peFlags=(UINT8)f0;
				outScheme.ambient.lightColors[1].peRed=(UINT8)r1; outScheme.ambient.lightColors[1].peGreen=(UINT8)g1; outScheme.ambient.lightColors[1].peBlue=(UINT8)b1; outScheme.ambient.lightColors[1].peFlags=(UINT8)f1;
				outScheme.ambient.lightColors[2].peRed=(UINT8)r2;
			}
			else
			{
				outScheme.ambient.ubNumLightColors = 1;
				std::memset(outScheme.ambient.lightColors, 0, sizeof(outScheme.ambient.lightColors));
			}
			continue;
		}

		// v3 records (order matters for prefixes S vs SCH)
		if (line.rfind("SCH ", 0) == 0)
		{
			Map3DSchedule sc; std::memset(&sc, 0, sizeof(sc));
			unsigned sid=0, sold=0, fl=0;
			unsigned t0=0,t1=0,t2=0,t3=0, a0=0,a1=0,a2=0,a3=0;
			unsigned d10=0,d11=0,d12=0,d13=0,d20=0,d21=0,d22=0,d23=0;
			int n = std::sscanf(line.c_str(),
				"SCH %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u",
				&sid,&sold,&fl,&t0,&t1,&t2,&t3,
				&d10,&d11,&d12,&d13,&d20,&d21,&d22,&d23,
				&a0,&a1,&a2,&a3);
			if (n >= 19)
			{
				sc.ubScheduleID=(UINT8)sid; sc.ubSoldierID=(UINT8)sold; sc.usFlags=(UINT16)fl;
				sc.usTime[0]=(UINT16)t0; sc.usTime[1]=(UINT16)t1; sc.usTime[2]=(UINT16)t2; sc.usTime[3]=(UINT16)t3;
				sc.usData1[0]=d10; sc.usData1[1]=d11; sc.usData1[2]=d12; sc.usData1[3]=d13;
				sc.usData2[0]=d20; sc.usData2[1]=d21; sc.usData2[2]=d22; sc.usData2[3]=d23;
				sc.ubAction[0]=(UINT8)a0; sc.ubAction[1]=(UINT8)a1; sc.ubAction[2]=(UINT8)a2; sc.ubAction[3]=(UINT8)a3;
				outScheme.schedules.push_back(sc);
			}
			else
			{
				// legacy compact SCH (v3 old): id,action,start,end,d1[0..3],d2[0..3],flags
				unsigned act=0,st=0,et=0; int ld10=0,ld11=0,ld12=0,ld13=0,ld20=0,ld21=0,ld22=0,ld23=0;
				if (std::sscanf(line.c_str(), "SCH %u %u %u %u %d %d %d %d %d %d %d %d %u",
					&sid,&act,&st,&et,&ld10,&ld11,&ld12,&ld13,&ld20,&ld21,&ld22,&ld23,&fl) >= 5)
				{
					sc.ubScheduleID=(UINT8)sid; sc.usFlags=(UINT16)fl;
					sc.usTime[0]=(UINT16)st; sc.usTime[1]=(UINT16)et;
					sc.ubAction[0]=(UINT8)act;
					sc.usData1[0]=(UINT32)ld10; sc.usData1[1]=(UINT32)ld11; sc.usData1[2]=(UINT32)ld12; sc.usData1[3]=(UINT32)ld13;
					sc.usData2[0]=(UINT32)ld20; sc.usData2[1]=(UINT32)ld21; sc.usData2[2]=(UINT32)ld22; sc.usData2[3]=(UINT32)ld23;
					outScheme.schedules.push_back(sc);
				}
			}
			continue;
		}
		if (line.rfind("DD ", 0) == 0)
		{
			Map3DDoorDef d; std::memset(&d,0,sizeof(d));
			int gn=0, pl=0, pt=0, dmg=0; unsigned lk=0, tl=0, tid=0, lid=0;
			if (std::sscanf(line.c_str(), "DD %d %u %u %u %u %d %d %d", &gn,&lk,&tl,&tid,&lid,&pl,&pt,&dmg) >= 5)
			{
				d.sGridNo=gn; d.fLocked=(UINT8)lk; d.ubTrapLevel=(UINT8)tl; d.ubTrapID=(UINT8)tid; d.ubLockID=(UINT8)lid;
				d.bPerceivedLocked=(INT8)pl; d.bPerceivedTrapped=(INT8)pt; d.bLockDamage=(INT8)dmg;
				outScheme.doorDefs.push_back(d);
			}
			continue;
		}
		if (line.rfind("DS ", 0) == 0)
		{
			Map3DDoorStatus ds; int gn=0; unsigned fl=0;
			if (std::sscanf(line.c_str(), "DS %d %u", &gn,&fl) == 2)
			{
				ds.sGridNo=gn; ds.ubFlags=(UINT8)fl; outScheme.doorStatuses.push_back(ds);
			}
			continue;
		}
		if (line[0] == 'C' && line.size() > 1 && line[1] == ' ')
		{
			int idx=0, h=0; unsigned uif=0,e0=0,e1=0,room=0;
			if (std::sscanf(line.c_str(), "C %d %u %u %u %d %u", &idx,&uif,&e0,&e1,&h,&room) >= 5)
			{
				Map3DCellBase c; c.uiFlags=(UINT16)uif; c.ubExtFlags0=(UINT16)e0; c.ubExtFlags1=(UINT16)e1; c.sHeight=(INT16)h; c.usRoom=(UINT16)room;
				if (idx >= 0) { if ((size_t)idx >= outScheme.cells.size()) outScheme.cells.resize((size_t)idx+1); outScheme.cells[(size_t)idx]=c; }
				else outScheme.cells.push_back(c);
			}
			continue;
		}
		if (line[0] == 'E' && line.size() > 1 && line[1] == ' ')
		{
			Map3DExitGrid eg; int mi=0, gn=0; unsigned x=0,y=0,z=0;
			if (std::sscanf(line.c_str(), "E %d %d %u %u %u", &mi,&gn,&x,&y,&z) == 5)
			{
				eg.iMapIndex=mi; eg.usGridNo=gn; eg.ubGotoSectorX=(UINT8)x; eg.ubGotoSectorY=(UINT8)y; eg.ubGotoSectorZ=(UINT8)z;
				outScheme.exitGrids.push_back(eg);
			}
			continue;
		}
		if (line[0] == 'L' && line.size() > 1 && line[1] == ' ')
		{
			Map3DLightSprite ls; std::memset(&ls, 0, sizeof(ls));
			int x=0,y=0,ox=0,oy=0,anim=0,tpl=0; unsigned uif=0,uit=0;
			char nm[64]; std::memset(nm, 0, sizeof(nm));
			int n = std::sscanf(line.c_str(), "L %d %d %d %d %d %d %u %u %63s", &x,&y,&ox,&oy,&anim,&tpl,&uif,&uit,nm);
			if (n >= 8)
			{
				ls.iX=(INT16)x; ls.iY=(INT16)y; ls.iOldX=(INT16)ox; ls.iOldY=(INT16)oy; ls.iAnimSpeed=(INT16)anim;
				ls.iTemplate=tpl; ls.uiFlags=uif; ls.uiLightType=uit;
				if (n >= 9 && std::strcmp(nm, "NONE") != 0) std::strncpy(ls.szName, nm, sizeof(ls.szName)-1);
				outScheme.mapLights.push_back(ls);
			}
			else
			{
				// legacy: L x y z template area r g b
				int lz=0; unsigned a=0,r=0,g=0,b=0;
				if (std::sscanf(line.c_str(), "L %d %d %d %d %u %u %u %u", &x,&y,&lz,&tpl,&a,&r,&g,&b) >= 4)
				{
					ls.iX=(INT16)x; ls.iY=(INT16)y; ls.iTemplate=tpl; ls.uiFlags=0; ls.uiLightType=0;
					outScheme.mapLights.push_back(ls);
				}
			}
			continue;
		}

		if (line[0] == 'S')
		{
			Map3DStructureState s;
			int gridNo = 0, gx = 0, gy = 0, cube = 0;
			unsigned fFlags = 0, usID = 0, orient = 0, h = 0, dbFlags = 0, armour = 0, hp = 0;
			int ns = std::sscanf(line.c_str(),
				"S %d %d %d %u %u %d %u %u %u %u %u",
				&gridNo, &gx, &gy, &fFlags, &usID, &cube, &orient, &h, &dbFlags, &armour, &hp);
			if (ns >= 8)
			{
				s.gridNo = gridNo; s.gridX = gx; s.gridY = gy;
				s.fFlags = (UINT32)fFlags; s.usStructureID = (UINT16)usID;
				s.sCubeOffset = (INT16)cube; s.ubWallOrientation = (UINT8)orient; s.ubStructureHeight = (UINT8)h;
				s.dbFlags = (ns >= 9) ? (UINT32)dbFlags : 0;
				s.ubArmour = (ns >= 10) ? (UINT8)armour : 0;
				s.ubHitPoints = (ns >= 11) ? (UINT8)hp : 0;
				outScheme.structures.push_back(s);
			}
			continue;
		}

		if (line[0] == 'P')
		{
			Map3DTilePlacement p;
			unsigned layer = 0, usIndex = 0, uiType = 0, usSub = 0, uiFlags = 0;
			int gridNo = 0, gx = 0, gy = 0, layerOrder = 0, relX = 0, relY = 0, relZ = 0, cellH = 0, worldZ = 0;
			int n = std::sscanf(line.c_str(),
				"P %d %d %d %u %d %u %u %u %d %d %d %d %d %u",
				&gridNo, &gx, &gy, &layer, &layerOrder,
				&usIndex, &uiType, &usSub,
				&relX, &relY, &relZ, &cellH, &worldZ, &uiFlags);
			if (n != 14)
			{
				continue;
			}

			p.gridNo = gridNo;
			p.gridX = gx;
			p.gridY = gy;
			p.layer = (UINT8)layer;
			p.layerOrder = layerOrder;
			p.usIndex = (UINT16)usIndex;
			p.uiType = (UINT32)uiType;
			p.usSubIndex = (UINT16)usSub;
			p.sRelativeX = (INT16)relX;
			p.sRelativeY = (INT16)relY;
			p.sRelativeZ = (INT16)relZ;
			p.sCellHeight = (INT16)cellH;
			p.worldZ = worldZ;
			p.uiFlags = (UINT32)uiFlags;

			outScheme.placements.push_back(p);
			if (layer < MAP3D_LAYER_COUNT)
			{
				outScheme.layerCounts[layer]++;
			}
			continue;
		}
	}

	// ensure cells sized
	if (headerOk && outScheme.cells.empty() && outScheme.totalCells > 0)
	{
		// v1/v2 compat: leave empty
	}
	if (headerOk)
	{
		// A present-but-corrupt companion is a hard failure: silently continuing would
		// load a sector missing its items, placements, lights and schedules.
		if (!LoadMap3DGridBinaryCompanion(pPath, outScheme))
		{
			return FALSE;
		}
		// Cell records must cover the whole sector exactly, otherwise the loader would
		// mix recorded heights/flags with defaults and ship a subtly wrong map.
		if (!outScheme.cells.empty() && (INT32)outScheme.cells.size() != outScheme.totalCells)
		{
			return FALSE;
		}
	}
	return headerOk;
}

void GetMap3DGridPathForMap(const STR pMapFilename, STR outPath, UINT32 outPathLen)
{
	if (outPath == NULL || outPathLen == 0)
	{
		return;
	}
	if (pMapFilename == NULL)
	{
		std::snprintf(outPath, outPathLen, "MAPS\\unknown.3dgrid");
		return;
	}
	std::snprintf(outPath, outPathLen, "MAPS\\%s.3dgrid", pMapFilename);
}

const Map3DGridScheme* GetCurrentMap3DGridScheme()
{
	return gHasCurrentMap3DGrid ? &gCurrentMap3DGrid : NULL;
}

void ClearCurrentMap3DGridScheme()
{
	gCurrentMap3DGrid.cols = 0;
	gCurrentMap3DGrid.rows = 0;
	gCurrentMap3DGrid.totalCells = 0;
	gCurrentMap3DGrid.tilesetID = 0;
	std::memset(&gCurrentMap3DGrid.mapInfo, 0, sizeof(gCurrentMap3DGrid.mapInfo));
	std::memset(&gCurrentMap3DGrid.ambient, 0, sizeof(gCurrentMap3DGrid.ambient));
	gCurrentMap3DGrid.cells.clear();
	gCurrentMap3DGrid.placements.clear();
	gCurrentMap3DGrid.structures.clear();
	gCurrentMap3DGrid.doorDefs.clear();
	gCurrentMap3DGrid.doorStatuses.clear();
	gCurrentMap3DGrid.exitGrids.clear();
	gCurrentMap3DGrid.schedules.clear();
	gCurrentMap3DGrid.mapLights.clear();
	gCurrentMap3DGrid.worldItems.clear();
	gCurrentMap3DGrid.soldierInits.clear();
	gCurrentMap3DGrid.edgepoints = Map3DEdgepoints();
	gCurrentMap3DGrid.cells.shrink_to_fit();
	gCurrentMap3DGrid.placements.shrink_to_fit();
	gCurrentMap3DGrid.structures.shrink_to_fit();
	gCurrentMap3DGrid.doorDefs.shrink_to_fit();
	gCurrentMap3DGrid.doorStatuses.shrink_to_fit();
	gCurrentMap3DGrid.exitGrids.shrink_to_fit();
	gCurrentMap3DGrid.schedules.shrink_to_fit();
	gCurrentMap3DGrid.mapLights.shrink_to_fit();
	gCurrentMap3DGrid.worldItems.shrink_to_fit();
	gCurrentMap3DGrid.soldierInits.shrink_to_fit();
	gCurrentMap3DGrid.edgepoints.n1.shrink_to_fit(); gCurrentMap3DGrid.edgepoints.e1.shrink_to_fit();
	gCurrentMap3DGrid.edgepoints.s1.shrink_to_fit(); gCurrentMap3DGrid.edgepoints.w1.shrink_to_fit();
	gCurrentMap3DGrid.edgepoints.n2.shrink_to_fit(); gCurrentMap3DGrid.edgepoints.e2.shrink_to_fit();
	gCurrentMap3DGrid.edgepoints.s2.shrink_to_fit(); gCurrentMap3DGrid.edgepoints.w2.shrink_to_fit();
	gCurrentMap3DGrid.worldItemCount = 0;
	gCurrentMap3DGrid.soldierInitCount = 0;
	gCurrentMap3DGrid.edgepointArrayCount = 0;
	for (int i = 0; i < MAP3D_LAYER_COUNT; ++i)
	{
		gCurrentMap3DGrid.layerCounts[i] = 0;
	}
	gHasCurrentMap3DGrid = FALSE;
	gCurrentMap3DGridMapName[0] = '\0';
}

BOOLEAN BuildOrLoadMap3DGridForMap(const STR pMapFilename, const Map3DGridBuildOptions* pOptions)
{
	char path[512];
	GetMap3DGridPathForMap(pMapFilename, path, sizeof(path));

	if (pMapFilename != NULL)
	{
		std::snprintf(gCurrentMap3DGridMapName, sizeof(gCurrentMap3DGridMapName), "%s", pMapFilename);
	}
	else
	{
		gCurrentMap3DGridMapName[0] = '\0';
	}

	Map3DGridScheme scheme;
	// Prefer rebuilding from the current live world so structure states (doors open/closed, etc.)
	// reflect the actual sector state; persist as the ready 3D map cache for loading/use.
	if (BuildMap3DGrid(scheme, pOptions))
	{
		ExportMap3DGrid(scheme, path);
		gCurrentMap3DGrid = scheme;
		gHasCurrentMap3DGrid = TRUE;
		return TRUE;
	}

	// Fallback: load cached 3D map if live world is unavailable.
	if (LoadMap3DGrid(scheme, path))
	{
		gCurrentMap3DGrid = scheme;
		gHasCurrentMap3DGrid = TRUE;
		return TRUE;
	}

	return FALSE;
}

BOOLEAN RefreshAndSaveCurrentMap3DGrid()
{
	if (gpWorldLevelData == NULL || gCurrentMap3DGridMapName[0] == '\0')
	{
		return FALSE;
	}

	Map3DGridBuildOptions opts;
	opts.includeShadows = FALSE;

	char path[512];
	GetMap3DGridPathForMap(gCurrentMap3DGridMapName, path, sizeof(path));

	Map3DGridScheme scheme;
	if (!BuildMap3DGrid(scheme, &opts))
	{
		return FALSE;
	}
	ExportMap3DGrid(scheme, path);
	gCurrentMap3DGrid = scheme;
	gHasCurrentMap3DGrid = TRUE;
	return TRUE;
}

// --- Binary companion (edgepoints, world items, soldier placements) ---
// File: <basePath>.bin, chunked: magic(4) + version(u32) + chunks...
// Chunk: tag(4) + size(u32) + payload

// Sticky write error for the binary companion writer. Sector conversion and export
// run on a single thread, so one file-scope flag lets every low-level write report
// failure without threading an error state through two dozen call sites.
static BOOLEAN g_M3GWriteFailed = FALSE;

static void M3G_WriteRaw(HWFILE f, const void* pData, UINT32 uiLen)
{
	UINT32 w = 0;
	if (!FileWrite(f, pData, uiLen, &w) || w != uiLen)
	{
		g_M3GWriteFailed = TRUE;
	}
}
static void M3G_WriteU32(HWFILE f, UINT32 v) { M3G_WriteRaw(f, &v, sizeof(v)); }
static void M3G_WriteU16(HWFILE f, UINT16 v) { M3G_WriteRaw(f, &v, sizeof(v)); }
static void M3G_WriteI32(HWFILE f, INT32 v)  { M3G_WriteRaw(f, &v, sizeof(v)); }
static BOOLEAN M3G_ReadU32(HWFILE f, UINT32& v){ UINT32 r=0; return FileRead(f,&v,sizeof(v),&r) && r==sizeof(v); }
static BOOLEAN M3G_ReadU16(HWFILE f, UINT16& v){ UINT32 r=0; return FileRead(f,&v,sizeof(v),&r) && r==sizeof(v); }
static BOOLEAN M3G_ReadI32(HWFILE f, INT32& v) { UINT32 r=0; return FileRead(f,&v,sizeof(v),&r) && r==sizeof(v); }

static void M3G_WriteEdgeArray(HWFILE f, const std::vector<INT32>& a, UINT16 mid)
{
	M3G_WriteU16(f, (UINT16)a.size());
	M3G_WriteU16(f, mid);
	for (size_t i=0;i<a.size();++i) M3G_WriteI32(f, a[i]);
}

// Reads one edge array and refuses to run past the end of its chunk. The count comes
// from the file, so without this a truncated .bin would make the reader walk into the
// next chunk (or past the file) and load a sector built from garbage.
static BOOLEAN M3G_ReadEdgeArray(HWFILE f, std::vector<INT32>& a, UINT16& mid, UINT32 uiChunkEnd)
{
	UINT16 sz = 0;
	a.clear();
	mid = 0;
	if (!M3G_ReadU16(f, sz)) return FALSE;
	if (!M3G_ReadU16(f, mid)) return FALSE;

	const INT32 iPos = FileGetPos(f);
	if (iPos < 0) return FALSE;
	if ((UINT32)iPos + (UINT32)sz * (UINT32)sizeof(INT32) > uiChunkEnd) return FALSE;

	a.resize(sz);
	for (UINT16 i = 0; i < sz; ++i)
	{
		INT32 v = 0;
		if (!M3G_ReadI32(f, v)) { a.clear(); return FALSE; }
		a[i] = v;
	}
	return TRUE;
}

BOOLEAN ExportMap3DGridBinaryCompanion(const Map3DGridScheme& scheme, const STR pBasePath)
{
	if (pBasePath == NULL) return FALSE;
	char path[600];
	std::snprintf(path, sizeof(path), "%s.bin", pBasePath);

	HWFILE hFile = FileOpen(path, FILE_ACCESS_WRITE | FILE_CREATE_ALWAYS, FALSE);
	if (!hFile) return FALSE;

	g_M3GWriteFailed = FALSE;

	// Header
	M3G_WriteRaw(hFile, "J3G3", 4);
	M3G_WriteU32(hFile, 2); // bin version (v2 = self-contained scheme data)

	// --- Edgepoints chunk ---
	{
		UINT32 chunkStart = FileGetPos(hFile);
		M3G_WriteRaw(hFile, "EDGE", 4);
		M3G_WriteU32(hFile, 0);
		UINT32 payloadStart = FileGetPos(hFile);

		M3G_WriteEdgeArray(hFile, scheme.edgepoints.n1, scheme.edgepoints.midN1);
		M3G_WriteEdgeArray(hFile, scheme.edgepoints.e1, scheme.edgepoints.midE1);
		M3G_WriteEdgeArray(hFile, scheme.edgepoints.s1, scheme.edgepoints.midS1);
		M3G_WriteEdgeArray(hFile, scheme.edgepoints.w1, scheme.edgepoints.midW1);
		M3G_WriteEdgeArray(hFile, scheme.edgepoints.n2, scheme.edgepoints.midN2);
		M3G_WriteEdgeArray(hFile, scheme.edgepoints.e2, scheme.edgepoints.midE2);
		M3G_WriteEdgeArray(hFile, scheme.edgepoints.s2, scheme.edgepoints.midS2);
		M3G_WriteEdgeArray(hFile, scheme.edgepoints.w2, scheme.edgepoints.midW2);

		UINT32 endPos = FileGetPos(hFile);
		UINT32 payloadSize = endPos - payloadStart;
		FileSeek(hFile, chunkStart + 4, FILE_SEEK_FROM_START);
		M3G_WriteU32(hFile, payloadSize);
		FileSeek(hFile, endPos, FILE_SEEK_FROM_START);
	}

	// --- World items chunk (from scheme) ---
	{
		UINT32 chunkStart = FileGetPos(hFile);
		M3G_WriteRaw(hFile, "WITM", 4);
		M3G_WriteU32(hFile, 0);
		UINT32 payloadStart = FileGetPos(hFile);

		UINT32 count = (UINT32)scheme.worldItems.size();
		M3G_WriteU32(hFile, count);
		for (UINT32 i = 0; i < count; ++i)
		{
			const WORLDITEM& wi = scheme.worldItems[i].item;
			UINT8 exists = wi.fExists ? 1 : 0;
			M3G_WriteRaw(hFile, &exists, 1);
			((WORLDITEM&)wi).Save(hFile, TRUE);
		}

		UINT32 endPos = FileGetPos(hFile);
		UINT32 payloadSize = endPos - payloadStart;
		FileSeek(hFile, chunkStart + 4, FILE_SEEK_FROM_START);
		M3G_WriteU32(hFile, payloadSize);
		FileSeek(hFile, endPos, FILE_SEEK_FROM_START);
	}

	// --- Soldier init list chunk (from scheme) ---
	// BASIC/DETAILED have buffer-only Load for map format, so store as length-prefixed blobs.
	{
		UINT32 chunkStart = FileGetPos(hFile);
		M3G_WriteRaw(hFile, "SINI", 4);
		M3G_WriteU32(hFile, 0);
		UINT32 payloadStart = FileGetPos(hFile);

		char tmpPath[640];
		std::snprintf(tmpPath, sizeof(tmpPath), "%s.sinitmp", pBasePath);

		M3G_WriteU32(hFile, (UINT32)scheme.soldierInits.size());
		for (size_t i = 0; i < scheme.soldierInits.size(); ++i)
		{
			const Map3DSoldierInit& msi = scheme.soldierInits[i];
			UINT8 hasBasic = msi.fHasBasic ? 1 : 0;
			UINT8 hasDetailed = msi.fHasDetailed ? 1 : 0;
			M3G_WriteRaw(hFile, &hasBasic, 1);
			M3G_WriteRaw(hFile, &hasDetailed, 1);

			auto writeBlob = [&](auto saveFn) {
				HWFILE ht = FileOpen(tmpPath, FILE_ACCESS_WRITE | FILE_CREATE_ALWAYS, FALSE);
				UINT32 blobSize = 0;
				if (ht)
				{
					saveFn(ht);
					blobSize = FileGetPos(ht);
					FileClose(ht);
				}
				else
				{
					// Dropping the blob would silently lose a placement; fail the export.
					g_M3GWriteFailed = TRUE;
				}
				M3G_WriteU32(hFile, blobSize);
				if (blobSize > 0)
				{
					HWFILE hr = FileOpen(tmpPath, FILE_ACCESS_READ, FALSE);
					if (hr)
					{
						std::vector<UINT8> blob(blobSize);
						UINT32 rr=0; FileRead(hr, blob.data(), blobSize, &rr);
						FileClose(hr);
						if (rr > 0) { M3G_WriteRaw(hFile, blob.data(), rr); }
						if (rr < blobSize) { std::vector<UINT8> zero(blobSize-rr,0); M3G_WriteRaw(hFile, zero.data(), (UINT32)zero.size()); }
					}
					else
					{
						g_M3GWriteFailed = TRUE;
						std::vector<UINT8> zero(blobSize,0); M3G_WriteRaw(hFile, zero.data(), blobSize);
					}
				}
			};

			if (hasBasic)
			{
				writeBlob([&](HWFILE ht){ ((BASIC_SOLDIERCREATE_STRUCT&)msi.basic).Save(ht, MAJOR_MAP_VERSION, MINOR_MAP_VERSION); });
			}
			else
			{
				M3G_WriteU32(hFile, 0);
			}
			if (hasDetailed)
			{
				writeBlob([&](HWFILE ht){ ((SOLDIERCREATE_STRUCT&)msi.detailed).Save(ht, TRUE, MAJOR_MAP_VERSION, MINOR_MAP_VERSION); });
			}
			else
			{
				M3G_WriteU32(hFile, 0);
			}
		}
		FileDelete(tmpPath);

		UINT32 endPos = FileGetPos(hFile);
		UINT32 payloadSize = endPos - payloadStart;
		FileSeek(hFile, chunkStart + 4, FILE_SEEK_FROM_START);
		M3G_WriteU32(hFile, payloadSize);
		FileSeek(hFile, endPos, FILE_SEEK_FROM_START);
	}

	// --- Map lights chunk (from scheme) ---
	{
		UINT32 chunkStart = FileGetPos(hFile);
		M3G_WriteRaw(hFile, "LGHT", 4);
		M3G_WriteU32(hFile, 0);
		UINT32 payloadStart = FileGetPos(hFile);

		// write ambient light colors from scheme
		UINT8 ubNumColors = scheme.ambient.ubNumLightColors ? scheme.ambient.ubNumLightColors : 1;
		if (ubNumColors > 3) ubNumColors = 3;
		M3G_WriteRaw(hFile, &ubNumColors, 1);
		M3G_WriteRaw(hFile, (const void*)scheme.ambient.lightColors, (UINT32)sizeof(SGPPaletteEntry) * ubNumColors);

		M3G_WriteU32(hFile, (UINT32)scheme.mapLights.size());
		for (size_t i = 0; i < scheme.mapLights.size(); ++i)
		{
			const Map3DLightSprite& ml = scheme.mapLights[i];
			// LIGHT_SPRITE on-disk layout as in worlddef SaveMapLights
			LIGHT_SPRITE ls; std::memset(&ls, 0, sizeof(ls));
			ls.iTemplate = (INT8)ml.iTemplate;
			ls.iX = ml.iX; ls.iY = ml.iY; ls.iOldX = ml.iOldX; ls.iOldY = ml.iOldY;
			ls.iAnimSpeed = ml.iAnimSpeed;
			ls.uiFlags = ml.uiFlags;
			ls.uiLightType = ml.uiLightType;
			M3G_WriteRaw(hFile, &ls, sizeof(LIGHT_SPRITE));
			UINT8 nameLen = (UINT8)std::strlen(ml.szName);
			if (nameLen > 31) nameLen = 31;
			M3G_WriteRaw(hFile, &nameLen, 1);
			if (nameLen > 0) M3G_WriteRaw(hFile, (const void*)ml.szName, nameLen);
		}

		UINT32 endPos = FileGetPos(hFile);
		UINT32 payloadSize = endPos - payloadStart;
		FileSeek(hFile, chunkStart + 4, FILE_SEEK_FROM_START);
		M3G_WriteU32(hFile, payloadSize);
		FileSeek(hFile, endPos, FILE_SEEK_FROM_START);
	}

	// --- Schedules chunk ---
	{
		UINT32 chunkStart = FileGetPos(hFile);
		M3G_WriteRaw(hFile, "SCHD", 4);
		M3G_WriteU32(hFile, 0);
		UINT32 payloadStart = FileGetPos(hFile);

		M3G_WriteU32(hFile, (UINT32)scheme.schedules.size());
		for (size_t i = 0; i < scheme.schedules.size(); ++i)
		{
			const Map3DSchedule& sc = scheme.schedules[i];
			M3G_WriteRaw(hFile, &sc.ubScheduleID, 1);
			M3G_WriteRaw(hFile, &sc.ubSoldierID, 1);
			M3G_WriteRaw(hFile, &sc.usFlags, sizeof(UINT16));
			M3G_WriteRaw(hFile, sc.usTime, (UINT32)sizeof(sc.usTime));
			M3G_WriteRaw(hFile, sc.usData1, (UINT32)sizeof(sc.usData1));
			M3G_WriteRaw(hFile, sc.usData2, (UINT32)sizeof(sc.usData2));
			M3G_WriteRaw(hFile, sc.ubAction, (UINT32)sizeof(sc.ubAction));
		}

		UINT32 endPos = FileGetPos(hFile);
		UINT32 payloadSize = endPos - payloadStart;
		FileSeek(hFile, chunkStart + 4, FILE_SEEK_FROM_START);
		M3G_WriteU32(hFile, payloadSize);
		FileSeek(hFile, endPos, FILE_SEEK_FROM_START);
	}

	M3G_WriteRaw(hFile, "JEND", 4);

	const BOOLEAN fOk = (g_M3GWriteFailed == FALSE) ? TRUE : FALSE;
	FileClose(hFile);
	g_M3GWriteFailed = FALSE;
	return fOk;
}

BOOLEAN LoadMap3DGridBinaryCompanion(const STR pBasePath, Map3DGridScheme& scheme)
{
	if (pBasePath == NULL) return FALSE;
	char path[600];
	std::snprintf(path, sizeof(path), "%s.bin", pBasePath);

	HWFILE hFile = FileOpen(path, FILE_ACCESS_READ, FALSE);
	if (!hFile)
	{
		// No companion file at all: this is a text-only (v1-era) package, which is a
		// legitimate state. The caller decides whether missing sections are fatal.
		return TRUE;
	}

	const UINT32 uiFileSize = FileGetSize(hFile);

	char magic[5] = {0};
	UINT32 r=0; FileRead(hFile, magic, 4, &r);
	if (r != 4 || std::strncmp(magic, "J3G3", 4) != 0) { FileClose(hFile); return FALSE; }
	UINT32 binVer=0; M3G_ReadU32(hFile, binVer);
	if (binVer < 1 || binVer > 2) { FileClose(hFile); return FALSE; }

	BOOLEAN fSawEnd = FALSE;

	while (true)
	{
		char tag[5] = {0};
		if (!FileRead(hFile, tag, 4, &r)) break;
		if (r != 4) { FileClose(hFile); return FALSE; }
		if (std::strncmp(tag, "JEND", 4) == 0) { fSawEnd = TRUE; break; }
		UINT32 csz=0; if (!M3G_ReadU32(hFile, csz)) { FileClose(hFile); return FALSE; }
		const INT32 iCStart = FileGetPos(hFile);
		if (iCStart < 0 || (UINT32)iCStart > uiFileSize) { FileClose(hFile); return FALSE; }
		// csz comes from the file: the payload must fit inside the real file, otherwise
		// the final seek would land past EOF and the next tag read would be garbage.
		const UINT32 uiChunkEnd = (UINT32)iCStart + csz;
		if (uiChunkEnd < (UINT32)iCStart || uiChunkEnd > uiFileSize) { FileClose(hFile); return FALSE; }

		if (std::strncmp(tag, "EDGE", 4) == 0)
		{
			BOOLEAN fEdgeOk = TRUE;
			fEdgeOk = M3G_ReadEdgeArray(hFile, scheme.edgepoints.n1, scheme.edgepoints.midN1, uiChunkEnd) && fEdgeOk;
			fEdgeOk = M3G_ReadEdgeArray(hFile, scheme.edgepoints.e1, scheme.edgepoints.midE1, uiChunkEnd) && fEdgeOk;
			fEdgeOk = M3G_ReadEdgeArray(hFile, scheme.edgepoints.s1, scheme.edgepoints.midS1, uiChunkEnd) && fEdgeOk;
			fEdgeOk = M3G_ReadEdgeArray(hFile, scheme.edgepoints.w1, scheme.edgepoints.midW1, uiChunkEnd) && fEdgeOk;
			fEdgeOk = M3G_ReadEdgeArray(hFile, scheme.edgepoints.n2, scheme.edgepoints.midN2, uiChunkEnd) && fEdgeOk;
			fEdgeOk = M3G_ReadEdgeArray(hFile, scheme.edgepoints.e2, scheme.edgepoints.midE2, uiChunkEnd) && fEdgeOk;
			fEdgeOk = M3G_ReadEdgeArray(hFile, scheme.edgepoints.s2, scheme.edgepoints.midS2, uiChunkEnd) && fEdgeOk;
			fEdgeOk = M3G_ReadEdgeArray(hFile, scheme.edgepoints.w2, scheme.edgepoints.midW2, uiChunkEnd) && fEdgeOk;
			if (!fEdgeOk) { FileClose(hFile); return FALSE; }
		}
		else if (std::strncmp(tag, "WITM", 4) == 0)
		{
			UINT32 count = 0;
			if (!M3G_ReadU32(hFile, count)) { FileClose(hFile); return FALSE; }
			// Every record holds at least one byte, so more records than bytes is corrupt.
			if (count > csz) { FileClose(hFile); return FALSE; }
			scheme.worldItems.clear();
			scheme.worldItems.reserve(count);
			for (UINT32 i = 0; i < count; ++i)
			{
				UINT8 exists = 0;
				if (!FileRead(hFile, &exists, 1, &r) || r != 1) { FileClose(hFile); return FALSE; }
				Map3DWorldItem mwi;
				mwi.item.initialize();
				// v1 wrote Save(hFile, TRUE) - same on-disk format as SaveWorldItemsToMap,
				// so both versions parse identically on read.
				if (!mwi.item.Load(hFile, MAJOR_MAP_VERSION, MINOR_MAP_VERSION)) { FileClose(hFile); return FALSE; }
				mwi.item.fExists = exists ? TRUE : FALSE;
				if (mwi.item.fExists) scheme.worldItems.push_back(mwi);
				const INT32 iPos = FileGetPos(hFile);
				if (iPos < 0 || (UINT32)iPos > uiChunkEnd) { FileClose(hFile); return FALSE; }
			}
			scheme.worldItemCount = (UINT32)scheme.worldItems.size();
		}
		else if (std::strncmp(tag, "SINI", 4) == 0)
		{
			UINT32 count = 0;
			if (!M3G_ReadU32(hFile, count)) { FileClose(hFile); return FALSE; }
			// Each record is at least hasBasic+hasDetailed plus two size fields in v2.
			if (count > csz / 2) { FileClose(hFile); return FALSE; }
			scheme.soldierInits.clear();
			scheme.soldierInits.reserve(count);
			for (UINT32 i = 0; i < count; ++i)
			{
				UINT8 hasBasic=0, hasDetailed=0;
				if (!FileRead(hFile, &hasBasic, 1, &r) || r != 1) { FileClose(hFile); return FALSE; }
				if (!FileRead(hFile, &hasDetailed, 1, &r) || r != 1) { FileClose(hFile); return FALSE; }
				Map3DSoldierInit msi;
				std::memset(&msi.basic, 0, sizeof(msi.basic));
				msi.fHasDetailed = FALSE;
				msi.fHasBasic = hasBasic ? TRUE : FALSE;
				msi.fHasDetailed = hasDetailed ? TRUE : FALSE;

				UINT32 basicSize=0, detailedSize=0;
				if (binVer >= 2)
				{
					if (!M3G_ReadU32(hFile, basicSize)) { FileClose(hFile); return FALSE; }
				}
				if (msi.fHasBasic)
				{
					if (binVer >= 2)
					{
						const INT32 iPos = FileGetPos(hFile);
						if (iPos < 0 || (UINT64)iPos + basicSize > (UINT64)uiChunkEnd) { FileClose(hFile); return FALSE; }
						std::vector<INT8> buf(basicSize);
						if (basicSize > 0 && (!FileRead(hFile, buf.data(), basicSize, &r) || r != basicSize)) { FileClose(hFile); return FALSE; }
						INT8* ptr = buf.empty() ? NULL : buf.data();
						if (!msi.basic.Load(&ptr, MAJOR_MAP_VERSION)) { FileClose(hFile); return FALSE; }
						if (!buf.empty() && (size_t)(ptr - buf.data()) != (size_t)basicSize) { FileClose(hFile); return FALSE; }
					}
					else
					{
						// v1 never stored blob sizes; the record cannot be parsed reliably.
						FileClose(hFile);
						return FALSE;
					}
				}
				if (binVer >= 2)
				{
					if (!M3G_ReadU32(hFile, detailedSize)) { FileClose(hFile); return FALSE; }
				}
				if (msi.fHasDetailed)
				{
					if (binVer >= 2)
					{
						const INT32 iPos = FileGetPos(hFile);
						if (iPos < 0 || (UINT64)iPos + detailedSize > (UINT64)uiChunkEnd) { FileClose(hFile); return FALSE; }
						std::vector<INT8> buf(detailedSize);
						if (detailedSize > 0 && (!FileRead(hFile, buf.data(), detailedSize, &r) || r != detailedSize)) { FileClose(hFile); return FALSE; }
						INT8* ptr = buf.empty() ? NULL : buf.data();
						if (!msi.detailed.Load(&ptr, MAJOR_MAP_VERSION, MINOR_MAP_VERSION)) { FileClose(hFile); return FALSE; }
						if (!buf.empty() && (size_t)(ptr - buf.data()) != (size_t)detailedSize) { FileClose(hFile); return FALSE; }
					}
					else
					{
						FileClose(hFile);
						return FALSE;
					}
				}
				scheme.soldierInits.push_back(msi);
			}
			scheme.soldierInitCount = (UINT32)scheme.soldierInits.size();
		}
		else if (std::strncmp(tag, "LGHT", 4) == 0)
		{
			UINT8 ubNumColors = 0;
			if (!FileRead(hFile, &ubNumColors, 1, &r) || r != 1) { FileClose(hFile); return FALSE; }
			UINT8 toRead = (ubNumColors > 3) ? 3 : ubNumColors;
			SGPPaletteEntry cols[3]; std::memset(cols, 0, sizeof(cols));
			if (toRead > 0 && (!FileRead(hFile, cols, sizeof(SGPPaletteEntry) * toRead, &r) || r != sizeof(SGPPaletteEntry) * toRead)) { FileClose(hFile); return FALSE; }
			if (ubNumColors > toRead)
			{
				UINT32 skipBytes = (UINT32)sizeof(SGPPaletteEntry) * (ubNumColors - toRead);
				const INT32 iPos = FileGetPos(hFile);
				if (iPos < 0 || (UINT32)iPos + skipBytes > uiChunkEnd) { FileClose(hFile); return FALSE; }
				FileSeek(hFile, (UINT32)iPos + skipBytes, FILE_SEEK_FROM_START);
			}
			scheme.ambient.ubNumLightColors = ubNumColors ? ubNumColors : 1;
			if (toRead > 0) std::memcpy(scheme.ambient.lightColors, cols, sizeof(SGPPaletteEntry) * toRead);
			UINT32 count = 0;
			if (!M3G_ReadU32(hFile, count)) { FileClose(hFile); return FALSE; }
			// Smallest possible record: LIGHT_SPRITE plus its length byte.
			if (count > csz / sizeof(LIGHT_SPRITE)) { FileClose(hFile); return FALSE; }
			scheme.mapLights.clear();
			scheme.mapLights.reserve(count);
			for (UINT32 i = 0; i < count; ++i)
			{
				LIGHT_SPRITE ls; std::memset(&ls, 0, sizeof(ls));
				if (!FileRead(hFile, &ls, sizeof(LIGHT_SPRITE), &r) || r != sizeof(LIGHT_SPRITE)) { FileClose(hFile); return FALSE; }
				UINT8 nameLen = 0;
				if (!FileRead(hFile, &nameLen, 1, &r) || r != 1) { FileClose(hFile); return FALSE; }
				char nm[32]; std::memset(nm, 0, sizeof(nm));
				if (nameLen > 0)
				{
					UINT8 toReadName = (nameLen > 31) ? 31 : nameLen;
					if (!FileRead(hFile, nm, toReadName, &r) || r != toReadName) { FileClose(hFile); return FALSE; }
					if (nameLen > toReadName)
					{
						const INT32 iPos = FileGetPos(hFile);
						if (iPos < 0 || (UINT32)iPos + (nameLen - toReadName) > uiChunkEnd) { FileClose(hFile); return FALSE; }
						FileSeek(hFile, (UINT32)iPos + (nameLen - toReadName), FILE_SEEK_FROM_START);
					}
				}
				Map3DLightSprite ml; std::memset(&ml, 0, sizeof(ml));
				ml.iX = ls.iX; ml.iY = ls.iY; ml.iOldX = ls.iOldX; ml.iOldY = ls.iOldY;
				ml.iAnimSpeed = ls.iAnimSpeed; ml.iTemplate = ls.iTemplate;
				ml.uiFlags = ls.uiFlags; ml.uiLightType = ls.uiLightType;
				std::strncpy(ml.szName, nm, sizeof(ml.szName)-1);
				scheme.mapLights.push_back(ml);
			}
		}
		else if (std::strncmp(tag, "SCHD", 4) == 0)
		{
			const UINT32 uiRecordSize = 1 + 1 + (UINT32)sizeof(UINT16)
				+ (UINT32)sizeof(((Map3DSchedule*)0)->usTime)
				+ (UINT32)sizeof(((Map3DSchedule*)0)->usData1)
				+ (UINT32)sizeof(((Map3DSchedule*)0)->usData2)
				+ (UINT32)sizeof(((Map3DSchedule*)0)->ubAction);
			UINT32 count = 0;
			if (!M3G_ReadU32(hFile, count)) { FileClose(hFile); return FALSE; }
			if (count > csz / uiRecordSize) { FileClose(hFile); return FALSE; }
			scheme.schedules.clear();
			scheme.schedules.reserve(count);
			for (UINT32 i = 0; i < count; ++i)
			{
				Map3DSchedule sc; std::memset(&sc, 0, sizeof(sc));
				if (!FileRead(hFile, &sc.ubScheduleID, 1, &r) || r != 1) { FileClose(hFile); return FALSE; }
				if (!FileRead(hFile, &sc.ubSoldierID, 1, &r) || r != 1) { FileClose(hFile); return FALSE; }
				if (!FileRead(hFile, &sc.usFlags, sizeof(UINT16), &r) || r != sizeof(UINT16)) { FileClose(hFile); return FALSE; }
				if (!FileRead(hFile, sc.usTime, sizeof(sc.usTime), &r) || r != sizeof(sc.usTime)) { FileClose(hFile); return FALSE; }
				if (!FileRead(hFile, sc.usData1, sizeof(sc.usData1), &r) || r != sizeof(sc.usData1)) { FileClose(hFile); return FALSE; }
				if (!FileRead(hFile, sc.usData2, sizeof(sc.usData2), &r) || r != sizeof(sc.usData2)) { FileClose(hFile); return FALSE; }
				if (!FileRead(hFile, sc.ubAction, sizeof(sc.ubAction), &r) || r != sizeof(sc.ubAction)) { FileClose(hFile); return FALSE; }
				scheme.schedules.push_back(sc);
			}
		}
		// Seek to the declared end of the chunk regardless of how much was consumed.
		if (!FileSeek(hFile, uiChunkEnd, FILE_SEEK_FROM_START)) { FileClose(hFile); return FALSE; }
	}

	FileClose(hFile);

	// A companion that stops before its JEND terminator is truncated. Reporting that
	// as success would leave world items / placements silently half-loaded.
	return fSawEnd ? TRUE : FALSE;
}

// --- Sector package loader (reconstruct live world from converted 3D sector) ---
extern void TrashWorld(void);
extern BOOLEAN LoadMapTileset(INT32 iTilesetID);
extern void LoadShadeTablesFromTextFile(void);
extern void InitLoadedWorld(void);
extern void GenerateBuildings(void);
extern BOOLEAN LoadRadarScreenBitmap(CHAR8 *aFilename);
extern void InvalidateWorldRedundency(void);
extern void TrashDoorTable(void);
extern void TrashDoorStatusArray(void);
extern void TrashExitGridTable(void);
extern void DestroyAllSchedules(void);
extern BOOLEAN gfWorldLoaded;
extern CHAR8 gubFilename[200];
extern CHAR8 gzLastLoadedFile[260];

BOOLEAN TryLoadWorldFrom3DSectorPackage(const STR8 pMapFilename, FLOAT* pMajorMapVersion, UINT8* pMinorMapVersion)
{
	if (pMapFilename == NULL) return FALSE;

	char pkgPath[512];
	GetMap3DGridPathForMap((STR)pMapFilename, pkgPath, sizeof(pkgPath));

	Map3DGridScheme scheme;
	if (!LoadMap3DGrid(scheme, pkgPath))
	{
		return FALSE; // no package, fall back to .DAT
	}

	if (scheme.cols <= 0 || scheme.rows <= 0 || scheme.totalCells <= 0)
	{
		return FALSE;
	}

	LoadShadeTablesFromTextFile();
	TrashWorld();
	LightReset();

	if (!SetWorldSize(scheme.rows, scheme.cols))
	{
		return FALSE;
	}

	if (!LoadMapTileset(scheme.tilesetID))
	{
		return FALSE;
	}

	gMapInformation.sNorthGridNo = scheme.mapInfo.sNorthGridNo;
	gMapInformation.sEastGridNo = scheme.mapInfo.sEastGridNo;
	gMapInformation.sSouthGridNo = scheme.mapInfo.sSouthGridNo;
	gMapInformation.sWestGridNo = scheme.mapInfo.sWestGridNo;
	gMapInformation.sCenterGridNo = scheme.mapInfo.sCenterGridNo;
	gMapInformation.sIsolatedGridNo = scheme.mapInfo.sIsolatedGridNo;
	gMapInformation.ubNumIndividuals = scheme.mapInfo.ubNumIndividuals;
	gMapInformation.ubMapVersion = scheme.mapInfo.ubMapVersion;
	gMapInformation.ubRestrictedScrollID = scheme.mapInfo.ubRestrictedScrollID;
	gMapInformation.ubEditorSmoothingType = scheme.mapInfo.ubEditorSmoothingType;

	gfBasement = scheme.ambient.gfBasement ? TRUE : FALSE;
	gfCaves = scheme.ambient.gfCaves ? TRUE : FALSE;
	if (gfBasement || gfCaves)
	{
		ubAmbientLightLevel = scheme.ambient.ubAmbientLightLevel;
	}
	else
	{
		// Above-ground sectors never use baked .3dgrid/.DAT ambient levels; match LoadWorld()
		if (!gfEditMode && guiCurrentScreen != MAPUTILITY_SCREEN)
			ubAmbientLightLevel = GetTimeOfDayAmbientLightLevel();
		else
			ubAmbientLightLevel = 4;
	}

	// Cell base state is not optional. Without a full set the loader would apply
	// placements on top of default heights/flags/rooms and produce a map that looks
	// loaded but is geometrically wrong.
	if (scheme.cells.empty() || (INT32)scheme.cells.size() != scheme.totalCells)
	{
		return FALSE;
	}

	{
		for (INT32 i = 0; i < scheme.totalCells; ++i)
		{
			const Map3DCellBase& c = scheme.cells[i];
			gpWorldLevelData[i].sHeight = c.sHeight;
			gpWorldLevelData[i].uiFlags |= c.uiFlags;
			gpWorldLevelData[i].ubExtFlags[0] = c.ubExtFlags0;
			gpWorldLevelData[i].ubExtFlags[1] = c.ubExtFlags1;
			if (gusWorldRoomInfo) gusWorldRoomInfo[i] = c.usRoom;
		}
	}

	// Create levelnodes from placements (resolve type+subindex to tile DB index)
	for (size_t pi = 0; pi < scheme.placements.size(); ++pi)
	{
		const Map3DTilePlacement& p = scheme.placements[pi];
		if (p.gridNo < 0 || p.gridNo >= scheme.totalCells) continue;

		UINT16 idx = p.usIndex;
		if (idx == 0 || idx >= NUMBEROFTILES)
		{
			UINT32 uiTileType = p.uiType;
			UINT16 usSub = (UINT16)p.usSubIndex;
			if (!GetTileIndexFromTypeSubIndex(uiTileType, usSub, &idx))
			{
				continue;
			}
		}

		switch ((Map3DLayer)p.layer)
		{
			case MAP3D_LAYER_LAND:   AddLandToHead(p.gridNo, idx); break;
			case MAP3D_LAYER_OBJECT: AddObjectToTail(p.gridNo, idx); break;
			case MAP3D_LAYER_STRUCT: AddStructToTail(p.gridNo, idx); break;
			case MAP3D_LAYER_SHADOW: break;
			case MAP3D_LAYER_ROOF:   AddRoofToTail(p.gridNo, idx); break;
			case MAP3D_LAYER_ONROOF: AddOnRoofToTail(p.gridNo, idx); break;
			default: break;
		}
	}

	// Door table
	TrashDoorTable();
	for (size_t di = 0; di < scheme.doorDefs.size(); ++di)
	{
		DOOR d;
		memset(&d, 0, sizeof(d));
		d.sGridNo = scheme.doorDefs[di].sGridNo;
		d.fLocked = scheme.doorDefs[di].fLocked ? TRUE : FALSE;
		d.ubTrapLevel = scheme.doorDefs[di].ubTrapLevel;
		d.ubTrapID = scheme.doorDefs[di].ubTrapID;
		d.ubLockID = scheme.doorDefs[di].ubLockID;
		d.bPerceivedLocked = scheme.doorDefs[di].bPerceivedLocked;
		d.bPerceivedTrapped = scheme.doorDefs[di].bPerceivedTrapped;
		d.bLockDamage = scheme.doorDefs[di].bLockDamage;
		AddDoorInfoToTable(&d);
	}

	// Door runtime statuses (open/closed/perceived/busy) - restore after door defs
	TrashDoorStatusArray();
	for (size_t si = 0; si < scheme.doorStatuses.size(); ++si)
	{
		const Map3DDoorStatus& ds = scheme.doorStatuses[si];
		if (ds.sGridNo < 0 || ds.sGridNo >= scheme.totalCells) continue;
		// DOOR_STATUS.ubFlags: DOOR_OPEN/PERCEIVED_OPEN/PERCEIVED_NOTSET/BUSY etc.
		BOOLEAN fOpen = (ds.ubFlags & DOOR_OPEN) ? TRUE : FALSE;
		BOOLEAN fPerceived = DONTSETDOORSTATUS;
		if (!(ds.ubFlags & DOOR_PERCEIVED_NOTSET))
		{
			fPerceived = (ds.ubFlags & DOOR_PERCEIVED_OPEN) ? TRUE : FALSE;
		}
		ModifyDoorStatus((INT32)ds.sGridNo, fOpen, fPerceived);
		DOOR_STATUS* pDS = GetDoorStatus((INT32)ds.sGridNo);
		if (pDS)
		{
			pDS->ubFlags = ds.ubFlags;
		}
	}

	// Maps converted from a DAT without MAP_DOORTABLE_SAVED (Omerta's A10/A10_B1)
	// still contain door structures in the struct layer, but no DOOR rows. Rebuild
	// those rows from the live structures so locks/traps and openability work, and
	// give every door a closed runtime status - IsDoorOpen() reports closed when no
	// status exists, so the graphic must not stay in the open partner tile.
	{
		for (INT32 gridNo = 0; gridNo < scheme.totalCells; ++gridNo)
		{
			STRUCTURE* pStruct = FindStructure(gridNo, STRUCTURE_ANYDOOR);
			if (pStruct == NULL)
			{
				continue;
			}

			STRUCTURE* pBase = FindBaseStructure(pStruct);
			if (pBase == NULL || pBase->sGridNo != gridNo)
			{
				continue;
			}

			if (FindDoorInfoAtGridNo(gridNo) == NULL)
			{
				DOOR d;
				memset(&d, 0, sizeof(d));
				d.sGridNo = gridNo;
				d.bPerceivedLocked = DOOR_PERCEIVED_UNKNOWN;
				d.bPerceivedTrapped = DOOR_PERCEIVED_UNKNOWN;
				AddDoorInfoToTable(&d);
			}

			if (GetDoorStatus(gridNo) == NULL)
			{
				ModifyDoorStatus(gridNo, FALSE, DONTSETDOORSTATUS);
			}
		}
	}

	UpdateDoorGraphicsFromStatus(TRUE, FALSE);

	// Exit grids
	TrashExitGridTable();
	for (size_t ei = 0; ei < scheme.exitGrids.size(); ++ei)
	{
		EXITGRID eg;
		memset(&eg, 0, sizeof(eg));
		eg.iMapIndex = scheme.exitGrids[ei].iMapIndex;
		eg.usGridNo = scheme.exitGrids[ei].usGridNo;
		eg.ubGotoSectorX = scheme.exitGrids[ei].ubGotoSectorX;
		eg.ubGotoSectorY = scheme.exitGrids[ei].ubGotoSectorY;
		eg.ubGotoSectorZ = scheme.exitGrids[ei].ubGotoSectorZ;
		AddExitGridToWorld(eg.iMapIndex, &eg);
	}


	// World items
	TrashWorldItems();
	for (size_t wi = 0; wi < scheme.worldItems.size(); ++wi)
	{
		WORLDITEM wiCopy = scheme.worldItems[wi].item;
		if (!wiCopy.fExists) continue;
		AddItemToPool(wiCopy.sGridNo, &wiCopy.object, wiCopy.bVisible, wiCopy.ubLevel, wiCopy.usFlags, wiCopy.bRenderZHeightAboveLevel, wiCopy.soldierID);
	}

	// Soldier init placements. AddBasicPlacementToSoldierInitList() increments
	// gMapInformation.ubNumIndividuals for every node; seeding it with the final
	// count here would double the counter and make later count-driven loops walk
	// past the end of the list.
	{
		extern void InitSoldierInitList(void);
		InitSoldierInitList();
		KillSoldierInitList();
	}
	gMapInformation.ubNumIndividuals = 0;
	for (size_t si = 0; si < scheme.soldierInits.size(); ++si)
	{
		const Map3DSoldierInit& msi = scheme.soldierInits[si];
		if (!msi.fHasBasic) continue;
		// AddBasicPlacementToSoldierInitList copies the basic POD into its own node.
		// Passing a local copy avoids leaking a separately allocated temporary.
		BASIC_SOLDIERCREATE_STRUCT basic = msi.basic;
		SOLDIERINITNODE* pNode = AddBasicPlacementToSoldierInitList(&basic);
		if (pNode)
		{
			pNode->ubNodeID = (UINT8)si;
		}
		if (pNode && msi.fHasDetailed && msi.basic.fDetailedPlacement)
		{
			// SOLDIERCREATE_STRUCT owns std::vector members (Inventory). Raw MemAlloc
			// leaves those vectors unconstructed and assignment crashes at random.
			// The official map loader uses new/copy-ctor; KillSoldierInitList uses delete.
			pNode->pDetailedPlacement = new SOLDIERCREATE_STRUCT(msi.detailed);
		}
	}

	// Edgepoints - restore into live globals
	{
		extern INT32* gps1stNorthEdgepointArray; extern INT32* gps1stEastEdgepointArray;
		extern INT32* gps1stSouthEdgepointArray; extern INT32* gps1stWestEdgepointArray;
		extern INT32* gps2ndNorthEdgepointArray; extern INT32* gps2ndEastEdgepointArray;
		extern INT32* gps2ndSouthEdgepointArray; extern INT32* gps2ndWestEdgepointArray;
		extern UINT16 gus1stNorthEdgepointArraySize; extern UINT16 gus1stEastEdgepointArraySize;
		extern UINT16 gus1stSouthEdgepointArraySize; extern UINT16 gus1stWestEdgepointArraySize;
		extern UINT16 gus2ndNorthEdgepointArraySize; extern UINT16 gus2ndEastEdgepointArraySize;
		extern UINT16 gus2ndSouthEdgepointArraySize; extern UINT16 gus2ndWestEdgepointArraySize;
		extern UINT16 gus1stNorthEdgepointMiddleIndex; extern UINT16 gus1stEastEdgepointMiddleIndex;
		extern UINT16 gus1stSouthEdgepointMiddleIndex; extern UINT16 gus1stWestEdgepointMiddleIndex;
		extern UINT16 gus2ndNorthEdgepointMiddleIndex; extern UINT16 gus2ndEastEdgepointMiddleIndex;
		extern UINT16 gus2ndSouthEdgepointMiddleIndex; extern UINT16 gus2ndWestEdgepointMiddleIndex;
		TrashMapEdgepoints();
		auto restoreEdge = [](std::vector<INT32>& src, INT32*& dst, UINT16& sz, UINT16& mid, UINT16 midVal) {
			if (src.empty()) { dst = NULL; sz = 0; mid = 0; return; }
			dst = (INT32*)MemAlloc((UINT32)src.size() * sizeof(INT32));
			if (dst) { memcpy(dst, src.data(), src.size() * sizeof(INT32)); sz = (UINT16)src.size(); mid = midVal; }
		};
		restoreEdge(scheme.edgepoints.n1, gps1stNorthEdgepointArray, gus1stNorthEdgepointArraySize, gus1stNorthEdgepointMiddleIndex, scheme.edgepoints.midN1);
		restoreEdge(scheme.edgepoints.e1, gps1stEastEdgepointArray, gus1stEastEdgepointArraySize, gus1stEastEdgepointMiddleIndex, scheme.edgepoints.midE1);
		restoreEdge(scheme.edgepoints.s1, gps1stSouthEdgepointArray, gus1stSouthEdgepointArraySize, gus1stSouthEdgepointMiddleIndex, scheme.edgepoints.midS1);
		restoreEdge(scheme.edgepoints.w1, gps1stWestEdgepointArray, gus1stWestEdgepointArraySize, gus1stWestEdgepointMiddleIndex, scheme.edgepoints.midW1);
		restoreEdge(scheme.edgepoints.n2, gps2ndNorthEdgepointArray, gus2ndNorthEdgepointArraySize, gus2ndNorthEdgepointMiddleIndex, scheme.edgepoints.midN2);
		restoreEdge(scheme.edgepoints.e2, gps2ndEastEdgepointArray, gus2ndEastEdgepointArraySize, gus2ndEastEdgepointMiddleIndex, scheme.edgepoints.midE2);
		restoreEdge(scheme.edgepoints.s2, gps2ndSouthEdgepointArray, gus2ndSouthEdgepointArraySize, gus2ndSouthEdgepointMiddleIndex, scheme.edgepoints.midS2);
		restoreEdge(scheme.edgepoints.w2, gps2ndWestEdgepointArray, gus2ndWestEdgepointArraySize, gus2ndWestEdgepointMiddleIndex, scheme.edgepoints.midW2);
	}

	// Schedules
	DestroyAllSchedules();
	{
		extern SCHEDULENODE* gpScheduleList;
		extern UINT8 gubScheduleID;
		SCHEDULENODE* pTail = NULL;
		gubScheduleID = 1;
		for (size_t sci = 0; sci < scheme.schedules.size(); ++sci)
		{
			const Map3DSchedule& ms = scheme.schedules[sci];
			SCHEDULENODE* pNode = (SCHEDULENODE*)MemAlloc(sizeof(SCHEDULENODE));
			if (!pNode) continue;
			memset(pNode, 0, sizeof(SCHEDULENODE));
			pNode->ubScheduleID = gubScheduleID++;
			pNode->ubSoldierID = (UINT16)ms.ubSoldierID;
			pNode->usFlags = ms.usFlags;
			for (int k=0;k<4;++k){ pNode->usTime[k]=ms.usTime[k]; pNode->usData1[k]=ms.usData1[k]; pNode->usData2[k]=ms.usData2[k]; pNode->ubAction[k]=ms.ubAction[k]; }
			pNode->next = NULL;
			if (!gpScheduleList) { gpScheduleList = pNode; pTail = pNode; }
			else { pTail->next = pNode; pTail = pNode; }
		}
	}

	// Map lights
	{
		UINT8 ubNumColors = scheme.ambient.ubNumLightColors;
		if (ubNumColors > 3) ubNumColors = 3;
		bool hasNonZeroColor = false;
		for (UINT8 ci = 0; ci < ubNumColors; ++ci)
		{
			if (scheme.ambient.lightColors[ci].peRed != 0 ||
			    scheme.ambient.lightColors[ci].peGreen != 0 ||
			    scheme.ambient.lightColors[ci].peBlue != 0)
			{
				hasNonZeroColor = true;
				break;
			}
		}
		if (ubNumColors == 0 || !hasNonZeroColor)
		{
			SetDefaultWorldLightingColors();
		}
		else
		{
			LightSetColors((SGPPaletteEntry*)scheme.ambient.lightColors, ubNumColors);
		}
		for (size_t li = 0; li < scheme.mapLights.size(); ++li)
		{
			const Map3DLightSprite& ml = scheme.mapLights[li];
			if (ml.szName[0] == '\0') continue;
			INT32 iLSprite = LightSpriteCreate((STR)ml.szName, ml.uiLightType);
			if (iLSprite != -1)
			{
				LightSpritePower(iLSprite, TRUE);
				LightSpritePosition(iLSprite, ml.iX, ml.iY);
				LightSprites[iLSprite].uiFlags |= (ml.uiFlags & (LIGHT_PRIMETIME | LIGHT_NIGHTTIME));
			}
		}
	}

	LightSetBaseLevel(ubAmbientLightLevel);
	InitLoadedWorld();

	// Post-load parity with LoadWorld
	{
		// Edgepoints: if missing, generate; if present, compile movement costs
		extern BOOLEAN gfCaves;
		extern BOOLEAN gfBasement;
		BOOLEAN fNeedEdgepoints = scheme.edgepoints.n1.empty() && scheme.edgepoints.e1.empty() && scheme.edgepoints.s1.empty() && scheme.edgepoints.w1.empty();
		CompileWorldMovementCosts();
		if (fNeedEdgepoints)
		{
			GenerateMapEdgepoints();
		}
	}

	InitOpponentKnowledgeSystem();
	InvalidateWorldRedundency();
	if (gusSelectedSoldier != NOBODY && gusSelectedSoldier && gusSelectedSoldier->bActive == FALSE)
	{
		gusSelectedSoldier = NOBODY;
	}
	gfWorldLoaded = TRUE;
	std::strncpy(gzLastLoadedFile, pMapFilename, sizeof(gzLastLoadedFile)-1);
	gzLastLoadedFile[sizeof(gzLastLoadedFile)-1] = '\0';
	std::snprintf(gubFilename, sizeof(gubFilename), "%s", pMapFilename);
	LoadRadarScreenBitmap(pMapFilename);
	GenerateBuildings();
	DequeueAllKeyBoardEvents();

	if (pMajorMapVersion) *pMajorMapVersion = (FLOAT)MAJOR_MAP_VERSION;
	if (pMinorMapVersion) *pMinorMapVersion = (UINT8)MINOR_MAP_VERSION;

	gCurrentMap3DGrid = scheme;
	gHasCurrentMap3DGrid = TRUE;
	std::strncpy(gCurrentMap3DGridMapName, pMapFilename, sizeof(gCurrentMap3DGridMapName)-1);
	gCurrentMap3DGridMapName[sizeof(gCurrentMap3DGridMapName)-1] = '\0';

	return TRUE;
}

// Map section flags (defined in worlddef.cpp, duplicated here for converter)
#ifndef MAP_FULLSOLDIER_SAVED
#define	MAP_FULLSOLDIER_SAVED				0x00000001
#define	MAP_WORLDLIGHTS_SAVED				0x00000004
#define	MAP_WORLDITEMS_SAVED				0x00000008
#define	MAP_EXITGRIDS_SAVED					0x00000010
#define	MAP_DOORTABLE_SAVED					0x00000020
#define	MAP_EDGEPOINTS_SAVED				0x00000040
#define	MAP_AMBIENTLIGHTLEVEL_SAVED			0x00000080
#define	MAP_NPCSCHEDULES_SAVED				0x00000100
#endif

// The generic SCHEDULENODE::Load uses sizeof(_OLD_SCHEDULENODE), which is 40 bytes
// in this x64 build but was 36 bytes in the 32-bit editor that wrote the .DAT.
// Reading a whole block of schedules therefore walks four bytes into the next
// record per entry and straight past the end of the file. Parse the on-disk
// layout explicitly instead; the global loader is left untouched.
static BOOLEAN M3G_ReadDatSchedules(INT8** ppBuffer, INT8* pBase, UINT32 uiFileSize,
                                    FLOAT dMajorMapVersion, std::vector<Map3DSchedule>& out)
{
	if (ppBuffer == NULL || *ppBuffer == NULL || pBase == NULL) return FALSE;
	const size_t uiPos = (size_t)(*ppBuffer - pBase);
	if (uiPos > (size_t)uiFileSize || uiFileSize - (UINT32)uiPos < 1) return FALSE;

	UINT8 ubCount = 0;
	LOADDATA(&ubCount, *ppBuffer, 1);
	const UINT32 uiRecordSize = (dMajorMapVersion < 7.0f) ? 36U : 52U;
	const size_t uiRemaining = (size_t)(*ppBuffer - pBase);
	if (uiRemaining > (size_t)uiFileSize) return FALSE;
	if ((UINT32)ubCount > ((UINT32)uiFileSize - (UINT32)uiRemaining) / uiRecordSize) return FALSE;

	out.clear();
	out.reserve(ubCount);
	for (UINT32 i = 0; i < ubCount; ++i)
	{
		Map3DSchedule sc;
		std::memset(&sc, 0, sizeof(sc));

		// First four bytes are the old 32-bit 'next' pointer; never dereference it.
		UINT32 uiOldNext = 0;
		LOADDATA(&uiOldNext, *ppBuffer, 4);
		LOADDATA(sc.usTime, *ppBuffer, sizeof(sc.usTime));

		if (dMajorMapVersion < 7.0f)
		{
			UINT16 auData1[4], auData2[4];
			LOADDATA(auData1, *ppBuffer, sizeof(auData1));
			LOADDATA(auData2, *ppBuffer, sizeof(auData2));
			for (INT32 k = 0; k < 4; ++k)
			{
				sc.usData1[k] = auData1[k];
				sc.usData2[k] = auData2[k];
			}
		}
		else
		{
			LOADDATA(sc.usData1, *ppBuffer, sizeof(sc.usData1));
			LOADDATA(sc.usData2, *ppBuffer, sizeof(sc.usData2));
		}

		LOADDATA(sc.ubAction, *ppBuffer, sizeof(sc.ubAction));
		LOADDATA(&sc.ubScheduleID, *ppBuffer, 1);
		LOADDATA(&sc.ubSoldierID, *ppBuffer, 1);
		LOADDATA(&sc.usFlags, *ppBuffer, 2);

		// The official loader renumbers schedules sequentially on load.
		sc.ubScheduleID = (UINT8)(i + 1);
		out.push_back(sc);
	}
	return TRUE;
}

BOOLEAN ConvertDatMapTo3DSectorPackage(const STR datPath, const STR outMapName)
{
	if (datPath == NULL || outMapName == NULL) return FALSE;

	INT8* pBufferHead = NULL;
	UINT32 uiFileSize = 0;
	// Guard tail for the raw LOADDATA-driven .DAT loaders (world items, map info,
	// doors, soldier placements): they read without bounds checks, so a truncated or
	// hostile file must not be allowed to walk past the allocation.
	const UINT32 uiGuardSize = 1024U * 1024U;
	// Prefer direct filesystem for absolute/explicit paths (batch conversion, avoids VFS shadowing)
	FILE* fpDirect = NULL;
	if (datPath[0] != '\0' && (datPath[1] == ':' || datPath[0] == '/' || datPath[0] == '\\' || strchr(datPath, '\\') || strchr(datPath, '/')))
	{
		fpDirect = fopen(datPath, "rb");
	}
	if (fpDirect)
	{
		fseek(fpDirect, 0, SEEK_END);
		long fs = ftell(fpDirect);
		fseek(fpDirect, 0, SEEK_SET);
		if (fs <= 0 || fs > (long)(128U * 1024U * 1024U)) { fclose(fpDirect); return FALSE; }
		uiFileSize = (UINT32)fs;
		pBufferHead = (INT8*)MemAlloc(uiFileSize + uiGuardSize);
		if (!pBufferHead) { fclose(fpDirect); return FALSE; }
		size_t rd = fread(pBufferHead, 1, uiFileSize, fpDirect);
		fclose(fpDirect);
		if (rd != uiFileSize) { MemFree(pBufferHead); return FALSE; }
	}
	else
	{
		HWFILE hFile = FileOpen(datPath, FILE_ACCESS_READ, FALSE);
		if (!hFile) return FALSE;
		uiFileSize = FileGetSize(hFile);
		if (uiFileSize == 0 || uiFileSize > 128U * 1024U * 1024U) { FileClose(hFile); return FALSE; }
		pBufferHead = (INT8*)MemAlloc(uiFileSize + uiGuardSize);
		if (!pBufferHead) { FileClose(hFile); return FALSE; }
		UINT32 uiBytesRead = 0;
		if (!FileRead(hFile, pBufferHead, uiFileSize, &uiBytesRead) || uiBytesRead != uiFileSize)
		{
			MemFree(pBufferHead); FileClose(hFile); return FALSE;
		}
		FileClose(hFile);
	}
	std::memset(pBufferHead + uiFileSize, 0, uiGuardSize);

	INT8* pBuffer = pBufferHead;

	// True once the parse cursor has consumed more than the real file payload.
	auto cursorPastData = [&]() -> BOOLEAN
	{
		if (pBuffer < pBufferHead) return TRUE;
		return ((size_t)(pBuffer - pBufferHead) > (size_t)uiFileSize) ? TRUE : FALSE;
	};
	auto failConvert = [&](const char* pWhere) -> BOOLEAN
	{
		(void)pWhere;
		MemFree(pBufferHead);
		return FALSE;
	};

	Map3DGridScheme scheme;

	FLOAT dMajorMapVersion = 0.0f;
	UINT8 ubMinorMapVersion = 0;
	INT32 iRowSize = OLD_WORLD_ROWS;
	INT32 iColSize = OLD_WORLD_COLS;

	LOADDATA(&dMajorMapVersion, pBuffer, sizeof(FLOAT));
	LOADDATA(&ubMinorMapVersion, pBuffer, sizeof(UINT8));
	if (dMajorMapVersion >= 7.00f)
	{
		LOADDATA(&iRowSize, pBuffer, sizeof(INT32));
		LOADDATA(&iColSize, pBuffer, sizeof(INT32));
	}
	if (iRowSize <= 0 || iColSize <= 0) { MemFree(pBufferHead); return FALSE; }
	if (iRowSize > WORLD_ROWS_MAX || iColSize > WORLD_COLS_MAX) { MemFree(pBufferHead); return FALSE; }
	if ((INT64)iRowSize * (INT64)iColSize > kM3GMaxGridCells) { MemFree(pBufferHead); return FALSE; }
	if (cursorPastData()) return failConvert("header");

	INT32 iWorldSize = iRowSize * iColSize;

	UINT32 uiFlags = 0;
	INT32 iTilesetID = 0;
	UINT32 uiSoldierSize = 0;
	LOADDATA(&uiFlags, pBuffer, sizeof(INT32));
	LOADDATA(&iTilesetID, pBuffer, sizeof(INT32));
	LOADDATA(&uiSoldierSize, pBuffer, sizeof(UINT32));

	scheme.cols = iColSize;
	scheme.rows = iRowSize;
	scheme.totalCells = iWorldSize;
	scheme.tilesetID = iTilesetID;
	std::memset(&scheme.mapInfo, 0, sizeof(scheme.mapInfo));
	std::memset(&scheme.ambient, 0, sizeof(scheme.ambient));
	for (int i=0;i<MAP3D_LAYER_COUNT;++i) scheme.layerCounts[i]=0;

	scheme.cells.resize(iWorldSize);
	scheme.edgepointArrayCount = 0;
	for (INT32 cnt = 0; cnt < iWorldSize; ++cnt)
	{
		INT16 h=0; LOADDATA(&h, pBuffer, sizeof(INT16));
		scheme.cells[cnt].sHeight = h;
		scheme.cells[cnt].uiFlags = 0;
		scheme.cells[cnt].ubExtFlags0 = 0;
		scheme.cells[cnt].ubExtFlags1 = 0;
		scheme.cells[cnt].usRoom = 0;
	}

	if (cursorPastData()) return failConvert("cell heights/counts");

	UINT8 (*bCounts)[8] = (UINT8(*)[8])MemAlloc((UINT32)iWorldSize * sizeof(*bCounts));
	if (!bCounts) { MemFree(pBufferHead); return FALSE; }
	for (INT32 cnt = 0; cnt < iWorldSize; ++cnt)
	{
		UINT8 ubCombine=0; LOADDATA(&ubCombine, pBuffer, sizeof(UINT8));
		bCounts[cnt][0] = (UINT8)(ubCombine & 0x0F); // land count
		scheme.cells[cnt].uiFlags |= (UINT16)((ubCombine & 0xF0) >> 4);

		UINT8 ubCombine2=0; LOADDATA(&ubCombine2, pBuffer, sizeof(UINT8));
		bCounts[cnt][1] = (UINT8)(ubCombine2 & 0x0F);        // object count
		bCounts[cnt][2] = (UINT8)((ubCombine2 & 0xF0) >> 4); // struct count

		UINT8 ubCombine3=0; LOADDATA(&ubCombine3, pBuffer, sizeof(UINT8));
		bCounts[cnt][3] = (UINT8)(ubCombine3 & 0x0F);        // shadow count
		bCounts[cnt][4] = (UINT8)((ubCombine3 & 0xF0) >> 4); // roof count

		UINT8 ubCombine4=0; LOADDATA(&ubCombine4, pBuffer, sizeof(UINT8));
		bCounts[cnt][5] = (UINT8)(ubCombine4 & 0x0F);        // onroof count
		bCounts[cnt][6] = 0; bCounts[cnt][7] = 0;
	}

	auto appendPlacement = [&](INT32 gridNo, INT32 gx, INT32 gy, Map3DLayer layer, UINT8 ubType, UINT16 ubSub, INT16 cellH) {
		Map3DTilePlacement p; std::memset(&p,0,sizeof(p));
		p.gridNo = gridNo; p.gridX = gx; p.gridY = gy;
		p.layer = (UINT8)layer;
		p.layerOrder = (INT32)scheme.layerCounts[layer];
		p.usIndex = 0;
		p.uiType = (UINT32)ubType;
		p.usSubIndex = ubSub;
		p.sRelativeX = 0; p.sRelativeY = 0; p.sRelativeZ = 0;
		p.sCellHeight = cellH;
		INT32 baseZ = 0;
		switch(layer){case MAP3D_LAYER_LAND:baseZ=0;break;case MAP3D_LAYER_OBJECT:baseZ=10;break;case MAP3D_LAYER_STRUCT:baseZ=20;break;case MAP3D_LAYER_SHADOW:baseZ=25;break;case MAP3D_LAYER_ROOF:baseZ=40;break;case MAP3D_LAYER_ONROOF:baseZ=50;break;default:break;}
		p.worldZ = (INT32)cellH + baseZ;
		p.uiFlags = 0;
		scheme.placements.push_back(p);
		scheme.layerCounts[layer]++;
	};

	for (INT32 cnt = 0; cnt < iWorldSize; ++cnt) { INT32 gx=cnt%iColSize,gy=cnt/iColSize; for(UINT8 j=0;j<bCounts[cnt][0];++j){ UINT8 ubType=0,ubSub=0; LOADDATA(&ubType,pBuffer,1); LOADDATA(&ubSub,pBuffer,1); appendPlacement(cnt,gx,gy,MAP3D_LAYER_LAND,ubType,(UINT16)ubSub,scheme.cells[cnt].sHeight);} }
	for (INT32 cnt = 0; cnt < iWorldSize; ++cnt) { INT32 gx=cnt%iColSize,gy=cnt/iColSize; for(UINT8 j=0;j<bCounts[cnt][1];++j){ UINT8 ubType=0; UINT16 usSub=0; LOADDATA(&ubType,pBuffer,1); LOADDATA(&usSub,pBuffer,sizeof(UINT16)); if(ubType>=FIRSTPOINTERS) continue; appendPlacement(cnt,gx,gy,MAP3D_LAYER_OBJECT,ubType,usSub,scheme.cells[cnt].sHeight);} }
	for (INT32 cnt = 0; cnt < iWorldSize; ++cnt) { INT32 gx=cnt%iColSize,gy=cnt/iColSize; for(UINT8 j=0;j<bCounts[cnt][2];++j){ UINT8 ubType=0,ubSub=0; LOADDATA(&ubType,pBuffer,1); LOADDATA(&ubSub,pBuffer,1); appendPlacement(cnt,gx,gy,MAP3D_LAYER_STRUCT,ubType,(UINT16)ubSub,scheme.cells[cnt].sHeight);} }
	for (INT32 cnt = 0; cnt < iWorldSize; ++cnt) { for(UINT8 j=0;j<bCounts[cnt][3];++j){ UINT8 ubType=0,ubSub=0; LOADDATA(&ubType,pBuffer,1); LOADDATA(&ubSub,pBuffer,1);} }
	for (INT32 cnt = 0; cnt < iWorldSize; ++cnt) { INT32 gx=cnt%iColSize,gy=cnt/iColSize; for(UINT8 j=0;j<bCounts[cnt][4];++j){ UINT8 ubType=0,ubSub=0; LOADDATA(&ubType,pBuffer,1); LOADDATA(&ubSub,pBuffer,1); appendPlacement(cnt,gx,gy,MAP3D_LAYER_ROOF,ubType,(UINT16)ubSub,scheme.cells[cnt].sHeight);} }
	for (INT32 cnt = 0; cnt < iWorldSize; ++cnt) { INT32 gx=cnt%iColSize,gy=cnt/iColSize; for(UINT8 j=0;j<bCounts[cnt][5];++j){ UINT8 ubType=0,ubSub=0; LOADDATA(&ubType,pBuffer,1); LOADDATA(&ubSub,pBuffer,1); appendPlacement(cnt,gx,gy,MAP3D_LAYER_ONROOF,ubType,(UINT16)ubSub,scheme.cells[cnt].sHeight);} }

	if (cursorPastData()) { MemFree(bCounts); return failConvert("tile layers"); }

	if (dMajorMapVersion == 6.00f && ubMinorMapVersion < 27) { INT32 dummy[37]; LOADDATA(dummy, pBuffer, sizeof(INT32)*37); dMajorMapVersion = 5.00f; }

	if (ubMinorMapVersion < 29) { for (INT32 cnt=0;cnt<iWorldSize;++cnt){ INT8 r=0; LOADDATA(&r,pBuffer,sizeof(INT8)); scheme.cells[cnt].usRoom=(UINT16)(UINT8)r; } }
	else { for (INT32 cnt=0;cnt<iWorldSize;++cnt){ UINT16 r=0; LOADDATA(&r,pBuffer,sizeof(UINT16)); scheme.cells[cnt].usRoom=r; } }

	if (cursorPastData()) { MemFree(bCounts); return failConvert("room info"); }

	MemFree(bCounts);

	// Save/restore globals mutated by loaders
	MAPCREATE_STRUCT savedMapInfo = gMapInformation;
	DOOR* savedDoorTable = DoorTable; UINT8 savedNumDoors = gubNumDoors;
	EXITGRID* savedExit = ExitGridTable; UINT16 savedNumExit = gusNumExitGrids;
	SCHEDULENODE* savedSched = gpScheduleList; UINT8 savedSchedID = gubScheduleID;
	INT32* s1n=gps1stNorthEdgepointArray,*s1e=gps1stEastEdgepointArray,*s1s=gps1stSouthEdgepointArray,*s1w=gps1stWestEdgepointArray;
	INT32* s2n=gps2ndNorthEdgepointArray,*s2e=gps2ndEastEdgepointArray,*s2s=gps2ndSouthEdgepointArray,*s2w=gps2ndWestEdgepointArray;
	UINT16 n1s=gus1stNorthEdgepointArraySize,n1m=gus1stNorthEdgepointMiddleIndex,e1s=gus1stEastEdgepointArraySize,e1m=gus1stEastEdgepointMiddleIndex;
	UINT16 s1sz=gus1stSouthEdgepointArraySize,s1m=gus1stSouthEdgepointMiddleIndex,w1s=gus1stWestEdgepointArraySize,w1m=gus1stWestEdgepointMiddleIndex;
	UINT16 n2s=gus2ndNorthEdgepointArraySize,n2m=gus2ndNorthEdgepointMiddleIndex,e2s=gus2ndEastEdgepointArraySize,e2m=gus2ndEastEdgepointMiddleIndex;
	UINT16 s2sz=gus2ndSouthEdgepointArraySize,s2m=gus2ndSouthEdgepointMiddleIndex,w2s=gus2ndWestEdgepointArraySize,w2m=gus2ndWestEdgepointMiddleIndex;

	DoorTable = NULL; gubNumDoors = 0;
	ExitGridTable = NULL; gusNumExitGrids = 0;
	gpScheduleList = NULL; gubScheduleID = 1;
	gps1stNorthEdgepointArray=gps1stEastEdgepointArray=gps1stSouthEdgepointArray=gps1stWestEdgepointArray=NULL;
	gps2ndNorthEdgepointArray=gps2ndEastEdgepointArray=gps2ndSouthEdgepointArray=gps2ndWestEdgepointArray=NULL;
	gus1stNorthEdgepointArraySize=gus1stEastEdgepointArraySize=gus1stSouthEdgepointArraySize=gus1stWestEdgepointArraySize=0;
	gus2ndNorthEdgepointArraySize=gus2ndEastEdgepointArraySize=gus2ndSouthEdgepointArraySize=gus2ndWestEdgepointArraySize=0;

	if (uiFlags & MAP_WORLDITEMS_SAVED)
	{
		UINT32 uiNumWorldItems = 0; LOADDATA(&uiNumWorldItems, pBuffer, 4);
		// Every item record is far larger than one byte; a count above the remaining
		// payload can only come from a corrupt counter.
		if (uiNumWorldItems > (uiFileSize / 8U)) { return failConvert("world item count"); }
		scheme.worldItems.clear();
		scheme.worldItems.reserve(uiNumWorldItems);
		for (UINT32 i = 0; i < uiNumWorldItems; ++i)
		{
			Map3DWorldItem mwi;
			mwi.item.initialize();
			mwi.item.Load(&pBuffer, dMajorMapVersion, ubMinorMapVersion);
			if (cursorPastData()) return failConvert("world items");
			scheme.worldItems.push_back(mwi);
		}
		scheme.worldItemCount = (UINT32)scheme.worldItems.size();
	}
	if (uiFlags & MAP_AMBIENTLIGHTLEVEL_SAVED)
	{
		BOOLEAN bBas=FALSE,bCav=FALSE; UINT8 amb=4;
		LOADDATA(&bBas,pBuffer,sizeof(BOOLEAN)); LOADDATA(&bCav,pBuffer,sizeof(BOOLEAN)); LOADDATA(&amb,pBuffer,sizeof(UINT8));
		scheme.ambient.gfBasement = bBas?1:0; scheme.ambient.gfCaves = bCav?1:0; scheme.ambient.ubAmbientLightLevel = amb;
	}
	if (uiFlags & MAP_WORLDLIGHTS_SAVED)
	{
		UINT8 ubNumColors=0; LOADDATA(&ubNumColors,pBuffer,sizeof(UINT8));
		// capture palette colors for LightSetColors
		{
			UINT8 toRead = (ubNumColors > 3) ? 3 : ubNumColors;
			std::memset(scheme.ambient.lightColors, 0, sizeof(scheme.ambient.lightColors));
			if (toRead > 0) LOADDATA(scheme.ambient.lightColors, pBuffer, sizeof(SGPPaletteEntry) * toRead);
			if (ubNumColors > toRead) SKIPDATA(pBuffer, pBuffer, sizeof(SGPPaletteEntry) * (ubNumColors - toRead));
			scheme.ambient.ubNumLightColors = ubNumColors ? ubNumColors : 1;
		}
		UINT16 usNumLights=0; LOADDATA(&usNumLights,pBuffer,sizeof(UINT16));
		// Each light sprite plus a name occupies far more than 4 bytes; a larger count
		// than the remaining payload is a corrupt counter, not a real map.
		if ((UINT32)usNumLights > (uiFileSize / 4U)) return failConvert("map light count");
		scheme.mapLights.clear();
		scheme.mapLights.reserve(usNumLights);
		for (UINT16 li=0; li<usNumLights; ++li)
		{
			LIGHT_SPRITE ls; std::memset(&ls, 0, sizeof(ls));
			LOADDATA(&ls, pBuffer, sizeof(LIGHT_SPRITE));
			UINT8 ubStrLen=0; LOADDATA(&ubStrLen,pBuffer,sizeof(UINT8));
			char nm[32]; std::memset(nm, 0, sizeof(nm));
			if (ubStrLen > 0)
			{
				UINT8 toRead = (ubStrLen > 31) ? 31 : ubStrLen;
				LOADDATA(nm, pBuffer, toRead);
				if (ubStrLen > toRead) SKIPDATA(pBuffer, pBuffer, ubStrLen - toRead);
			}
			Map3DLightSprite ml; std::memset(&ml, 0, sizeof(ml));
			ml.iX = ls.iX; ml.iY = ls.iY; ml.iOldX = ls.iOldX; ml.iOldY = ls.iOldY;
			ml.iAnimSpeed = ls.iAnimSpeed; ml.iTemplate = ls.iTemplate;
			ml.uiFlags = ls.uiFlags; ml.uiLightType = ls.uiLightType;
			std::strncpy(ml.szName, nm, sizeof(ml.szName)-1);
			scheme.mapLights.push_back(ml);
		}
		if (cursorPastData()) return failConvert("map lights");
	}

	LoadMapInformation(&pBuffer, dMajorMapVersion);
	if (cursorPastData()) return failConvert("map information");
	if (gMapInformation.ubNumIndividuals > MAX_INDIVIDUALS) return failConvert("individual count");
	scheme.mapInfo.sNorthGridNo=gMapInformation.sNorthGridNo; scheme.mapInfo.sEastGridNo=gMapInformation.sEastGridNo;
	scheme.mapInfo.sSouthGridNo=gMapInformation.sSouthGridNo; scheme.mapInfo.sWestGridNo=gMapInformation.sWestGridNo;
	scheme.mapInfo.sCenterGridNo=gMapInformation.sCenterGridNo; scheme.mapInfo.sIsolatedGridNo=gMapInformation.sIsolatedGridNo;
	scheme.mapInfo.ubNumIndividuals=gMapInformation.ubNumIndividuals; scheme.mapInfo.ubMapVersion=gMapInformation.ubMapVersion;
	scheme.mapInfo.ubRestrictedScrollID=gMapInformation.ubRestrictedScrollID; scheme.mapInfo.ubEditorSmoothingType=gMapInformation.ubEditorSmoothingType;

	if (uiFlags & MAP_FULLSOLDIER_SAVED)
	{
		// Parse soldier init list directly into scheme (no live-list side effects)
		// Count lives in MAPINFO only; the official loader (LoadSoldiersFromMap)
		// does not read it from the stream. Reading it here shifts every following
		// section by two bytes and makes exit-grid counts garbage.
		const UINT16 ubNumIndividuals = gMapInformation.ubNumIndividuals;
		if (ubNumIndividuals > MAX_INDIVIDUALS) return failConvert("individual count");
		scheme.mapInfo.ubNumIndividuals = ubNumIndividuals;
		scheme.soldierInits.clear();
		scheme.soldierInits.reserve(ubNumIndividuals);
		for (UINT16 si = 0; si < ubNumIndividuals; ++si)
		{
			Map3DSoldierInit msi;
			std::memset(&msi.basic, 0, sizeof(msi.basic));
			msi.fHasBasic = TRUE;
			msi.fHasDetailed = FALSE;
			msi.basic.Load(&pBuffer, dMajorMapVersion);
			if (msi.basic.fDetailedPlacement)
			{
				msi.fHasDetailed = TRUE;
				msi.detailed.Load(&pBuffer, dMajorMapVersion, ubMinorMapVersion);
			}
			if (cursorPastData()) return failConvert("soldier placements");
			scheme.soldierInits.push_back(msi);
		}
		scheme.soldierInitCount = (UINT32)scheme.soldierInits.size();
	}

	if (uiFlags & MAP_EXITGRIDS_SAVED)
	{
		LoadExitGrids(&pBuffer, dMajorMapVersion);
		for (UINT16 ei=0; ei<gusNumExitGrids; ++ei)
		{
			Map3DExitGrid eg; eg.iMapIndex=ExitGridTable[ei].iMapIndex; eg.usGridNo=ExitGridTable[ei].usGridNo;
			eg.ubGotoSectorX=ExitGridTable[ei].ubGotoSectorX; eg.ubGotoSectorY=ExitGridTable[ei].ubGotoSectorY; eg.ubGotoSectorZ=ExitGridTable[ei].ubGotoSectorZ;
			scheme.exitGrids.push_back(eg);
		}
		TrashExitGridTable();
		if (cursorPastData()) return failConvert("exit grids");
	}

	if (uiFlags & MAP_DOORTABLE_SAVED)
	{
		LoadDoorTableFromMap(&pBuffer, dMajorMapVersion);
		for (UINT8 di=0; di<gubNumDoors; ++di)
		{
			Map3DDoorDef d; d.sGridNo=DoorTable[di].sGridNo; d.fLocked=DoorTable[di].fLocked?1:0; d.ubTrapLevel=DoorTable[di].ubTrapLevel;
			d.ubTrapID=DoorTable[di].ubTrapID; d.ubLockID=DoorTable[di].ubLockID; d.bPerceivedLocked=DoorTable[di].bPerceivedLocked;
			d.bPerceivedTrapped=DoorTable[di].bPerceivedTrapped; d.bLockDamage=DoorTable[di].bLockDamage;
			// Keep every door that belongs to this map; a truncated table leaves doors
			// unlockable and their graphics out of sync with the sector.
			if (d.sGridNo >= 0 && d.sGridNo < iWorldSize)
			{
				scheme.doorDefs.push_back(d);
			}
		}
		TrashDoorTable();
		if (cursorPastData()) return failConvert("door table");
	}

	if (uiFlags & MAP_EDGEPOINTS_SAVED)
	{
		if (LoadMapEdgepoints(&pBuffer, dMajorMapVersion))
		{
			auto copyArr = [](std::vector<INT32>& dst, INT32* src, UINT16 sz){ dst.clear(); if(src&&sz) dst.assign(src,src+sz); };
			copyArr(scheme.edgepoints.n1,gps1stNorthEdgepointArray,gus1stNorthEdgepointArraySize);
			copyArr(scheme.edgepoints.e1,gps1stEastEdgepointArray,gus1stEastEdgepointArraySize);
			copyArr(scheme.edgepoints.s1,gps1stSouthEdgepointArray,gus1stSouthEdgepointArraySize);
			copyArr(scheme.edgepoints.w1,gps1stWestEdgepointArray,gus1stWestEdgepointArraySize);
			copyArr(scheme.edgepoints.n2,gps2ndNorthEdgepointArray,gus2ndNorthEdgepointArraySize);
			copyArr(scheme.edgepoints.e2,gps2ndEastEdgepointArray,gus2ndEastEdgepointArraySize);
			copyArr(scheme.edgepoints.s2,gps2ndSouthEdgepointArray,gus2ndSouthEdgepointArraySize);
			copyArr(scheme.edgepoints.w2,gps2ndWestEdgepointArray,gus2ndWestEdgepointArraySize);
			scheme.edgepoints.midN1=gus1stNorthEdgepointMiddleIndex; scheme.edgepoints.midE1=gus1stEastEdgepointMiddleIndex;
			scheme.edgepoints.midS1=gus1stSouthEdgepointMiddleIndex; scheme.edgepoints.midW1=gus1stWestEdgepointMiddleIndex;
			scheme.edgepoints.midN2=gus2ndNorthEdgepointMiddleIndex; scheme.edgepoints.midE2=gus2ndEastEdgepointMiddleIndex;
			scheme.edgepoints.midS2=gus2ndSouthEdgepointMiddleIndex; scheme.edgepoints.midW2=gus2ndWestEdgepointMiddleIndex;
		}
		TrashMapEdgepoints();
		if (cursorPastData()) return failConvert("edgepoints");
	}

	if (uiFlags & MAP_NPCSCHEDULES_SAVED)
	{
		if (!M3G_ReadDatSchedules(&pBuffer, pBufferHead, uiFileSize, dMajorMapVersion, scheme.schedules))
			return failConvert("schedules");
		if (cursorPastData()) return failConvert("schedules");
	}

	// Restore globals
	gMapInformation = savedMapInfo;
	DoorTable = savedDoorTable; gubNumDoors = savedNumDoors;
	ExitGridTable = savedExit; gusNumExitGrids = savedNumExit;
	gpScheduleList = savedSched; gubScheduleID = savedSchedID;
	gps1stNorthEdgepointArray=s1n; gps1stEastEdgepointArray=s1e; gps1stSouthEdgepointArray=s1s; gps1stWestEdgepointArray=s1w;
	gps2ndNorthEdgepointArray=s2n; gps2ndEastEdgepointArray=s2e; gps2ndSouthEdgepointArray=s2s; gps2ndWestEdgepointArray=s2w;
	gus1stNorthEdgepointArraySize=n1s; gus1stNorthEdgepointMiddleIndex=n1m; gus1stEastEdgepointArraySize=e1s; gus1stEastEdgepointMiddleIndex=e1m;
	gus1stSouthEdgepointArraySize=s1sz; gus1stSouthEdgepointMiddleIndex=s1m; gus1stWestEdgepointArraySize=w1s; gus1stWestEdgepointMiddleIndex=w1m;
	gus2ndNorthEdgepointArraySize=n2s; gus2ndNorthEdgepointMiddleIndex=n2m; gus2ndEastEdgepointArraySize=e2s; gus2ndEastEdgepointMiddleIndex=e2m;
	gus2ndSouthEdgepointArraySize=s2sz; gus2ndSouthEdgepointMiddleIndex=s2m; gus2ndWestEdgepointArraySize=w2s; gus2ndWestEdgepointMiddleIndex=w2m;

	MemFree(pBufferHead);

	char outPath[512];
	GetMap3DGridPathForMap(outMapName, outPath, sizeof(outPath));
	gCurrentMap3DGrid = scheme; gHasCurrentMap3DGrid = TRUE;
	std::strncpy(gCurrentMap3DGridMapName, outMapName, sizeof(gCurrentMap3DGridMapName)-1);
	gCurrentMap3DGridMapName[sizeof(gCurrentMap3DGridMapName)-1]='\0';

	return ExportMap3DGrid(scheme, outPath);
}
