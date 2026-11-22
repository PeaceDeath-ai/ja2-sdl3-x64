#include "Map3DGrid.h"

#include "worlddef.h"
#include "worldman.h"
#include "tiledef.h"
#include "Isometric Utils.h"
#include "FileMan.h"
#include "Debug.h"
#include "Map Information.h"
#include "Keys.h"
#include "Exit Grids.h"
#include "Scheduling.h"
#include "lighting.h"
#include "World Items.h"
#include "Soldier Init List.h"
#include "Map Edgepoints.h"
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

extern UINT32 guiNumWorldItems;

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

	// NPC schedules
	{
		SCHEDULENODE* pSch = gpScheduleList;
		while (pSch != NULL)
		{
			Map3DSchedule ms;
			ms.ubScheduleID = pSch->ubScheduleID;
			ms.ubFlags = (UINT8)(pSch->usFlags & 0xFF);
			ms.ubScheduleAction = pSch->ubAction[0];
			ms.uiStartTime = (UINT32)pSch->usTime[0];
			ms.uiEndTime = (UINT32)pSch->usTime[1];
			for (int si = 0; si < 4; ++si)
			{
				ms.usData1[si] = (INT32)pSch->usData1[si];
				ms.usData2[si] = (INT32)pSch->usData2[si];
			}
			outScheme.schedules.push_back(ms);
			pSch = pSch->next;
		}
	}

	// Counts for complex sections (full serialization to be extended)
	outScheme.worldItemCount = guiNumWorldItems;
	// soldier init list count
	{
		UINT32 scnt = 0;
		SOLDIERINITNODE* pn = gSoldierInitHead;
		while (pn != NULL) { scnt++; pn = pn->next; }
		outScheme.soldierInitCount = scnt;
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
	UINT32 written = 0;

	// v3 header: cols rows placements structures cells doorDefs doorStatuses exitGrids schedules lights worldItems soldierInits edgepointCount tilesetID
	std::snprintf(line, sizeof(line),
		"map3dgrid 3 %d %d %d %d %d %d %d %d %d %d %u %u %u %d\n",
		(int)scheme.cols, (int)scheme.rows,
		(int)scheme.placements.size(), (int)scheme.structures.size(),
		(int)scheme.cells.size(), (int)scheme.doorDefs.size(), (int)scheme.doorStatuses.size(),
		(int)scheme.exitGrids.size(), (int)scheme.schedules.size(), (int)scheme.mapLights.size(),
		(unsigned)scheme.worldItemCount, (unsigned)scheme.soldierInitCount, (unsigned)scheme.edgepointArrayCount,
		(int)scheme.tilesetID);
	FileWrite(hFile, line, (UINT32)std::strlen(line), &written);

	std::snprintf(line, sizeof(line),
		"# layer_counts land=%u object=%u struct=%u shadow=%u roof=%u onroof=%u\n",
		scheme.layerCounts[MAP3D_LAYER_LAND],
		scheme.layerCounts[MAP3D_LAYER_OBJECT],
		scheme.layerCounts[MAP3D_LAYER_STRUCT],
		scheme.layerCounts[MAP3D_LAYER_SHADOW],
		scheme.layerCounts[MAP3D_LAYER_ROOF],
		scheme.layerCounts[MAP3D_LAYER_ONROOF]);
	FileWrite(hFile, line, (UINT32)std::strlen(line), &written);

	// Map info & ambient
	std::snprintf(line, sizeof(line),
		"MAPINFO %d %d %d %d %d %d %u %u %u %u\n",
		(int)scheme.mapInfo.sNorthGridNo, (int)scheme.mapInfo.sEastGridNo,
		(int)scheme.mapInfo.sSouthGridNo, (int)scheme.mapInfo.sWestGridNo,
		(int)scheme.mapInfo.sCenterGridNo, (int)scheme.mapInfo.sIsolatedGridNo,
		(unsigned)scheme.mapInfo.ubNumIndividuals, (unsigned)scheme.mapInfo.ubMapVersion,
		(unsigned)scheme.mapInfo.ubRestrictedScrollID, (unsigned)scheme.mapInfo.ubEditorSmoothingType);
	FileWrite(hFile, line, (UINT32)std::strlen(line), &written);

	std::snprintf(line, sizeof(line),
		"AMBIENT %u %u %u\n",
		(unsigned)scheme.ambient.gfBasement, (unsigned)scheme.ambient.gfCaves,
		(unsigned)scheme.ambient.ubAmbientLightLevel);
	FileWrite(hFile, line, (UINT32)std::strlen(line), &written);

	// Sections legend
	std::snprintf(line, sizeof(line),
		"# sections: C=cellBase P=placement S=structure DD=doorDef DS=doorStatus E=exitGrid SCH=schedule L=mapLight\n");
	FileWrite(hFile, line, (UINT32)std::strlen(line), &written);

	for (size_t i = 0; i < scheme.cells.size(); ++i)
	{
		const Map3DCellBase& c = scheme.cells[i];
		std::snprintf(line, sizeof(line),
			"C %d %u %u %u %d %u\n",
			(int)i, (unsigned)c.uiFlags, (unsigned)c.ubExtFlags0, (unsigned)c.ubExtFlags1,
			(int)c.sHeight, (unsigned)c.usRoom);
		FileWrite(hFile, line, (UINT32)std::strlen(line), &written);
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
		FileWrite(hFile, line, (UINT32)std::strlen(line), &written);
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
		FileWrite(hFile, line, (UINT32)std::strlen(line), &written);
	}

	for (size_t i = 0; i < scheme.doorDefs.size(); ++i)
	{
		const Map3DDoorDef& d = scheme.doorDefs[i];
		std::snprintf(line, sizeof(line),
			"DD %d %u %u %u %u %d %d %d\n",
			(int)d.sGridNo, (unsigned)d.fLocked, (unsigned)d.ubTrapLevel, (unsigned)d.ubTrapID,
			(unsigned)d.ubLockID, (int)d.bPerceivedLocked, (int)d.bPerceivedTrapped, (int)d.bLockDamage);
		FileWrite(hFile, line, (UINT32)std::strlen(line), &written);
	}

	for (size_t i = 0; i < scheme.doorStatuses.size(); ++i)
	{
		const Map3DDoorStatus& ds = scheme.doorStatuses[i];
		std::snprintf(line, sizeof(line),
			"DS %d %u\n",
			(int)ds.sGridNo, (unsigned)ds.ubFlags);
		FileWrite(hFile, line, (UINT32)std::strlen(line), &written);
	}

	for (size_t i = 0; i < scheme.exitGrids.size(); ++i)
	{
		const Map3DExitGrid& eg = scheme.exitGrids[i];
		std::snprintf(line, sizeof(line),
			"E %d %d %u %u %u\n",
			(int)eg.iMapIndex, (int)eg.usGridNo,
			(unsigned)eg.ubGotoSectorX, (unsigned)eg.ubGotoSectorY, (unsigned)eg.ubGotoSectorZ);
		FileWrite(hFile, line, (UINT32)std::strlen(line), &written);
	}

	for (size_t i = 0; i < scheme.schedules.size(); ++i)
	{
		const Map3DSchedule& sc = scheme.schedules[i];
		std::snprintf(line, sizeof(line),
			"SCH %u %u %u %u %d %d %d %d %d %d %d %d %u\n",
			(unsigned)sc.ubScheduleID, (unsigned)sc.ubScheduleAction,
			(unsigned)sc.uiStartTime, (unsigned)sc.uiEndTime,
			sc.usData1[0], sc.usData1[1], sc.usData1[2], sc.usData1[3],
			sc.usData2[0], sc.usData2[1], sc.usData2[2], sc.usData2[3],
			(unsigned)sc.ubFlags);
		FileWrite(hFile, line, (UINT32)std::strlen(line), &written);
	}

	for (size_t i = 0; i < scheme.mapLights.size(); ++i)
	{
		const Map3DLightSprite& ls = scheme.mapLights[i];
		std::snprintf(line, sizeof(line),
			"L %d %d %d %d %u %u %u %u\n",
			(int)ls.iX, (int)ls.iY, (int)ls.iZ, (int)ls.iTemplate,
			(unsigned)ls.ubAreaSize, (unsigned)ls.ubRed, (unsigned)ls.ubGreen, (unsigned)ls.ubBlue);
		FileWrite(hFile, line, (UINT32)std::strlen(line), &written);
	}

	FileClose(hFile);

	// Also write binary companion with complex sections
	ExportMap3DGridBinaryCompanion(scheme, pPath);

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
		if (line.rfind("AMBIENT", 0) == 0)
		{
			unsigned b = 0, cv = 0, al = 0;
			if (std::sscanf(line.c_str(), "AMBIENT %u %u %u", &b, &cv, &al) == 3)
			{
				outScheme.ambient.gfBasement = (UINT8)b;
				outScheme.ambient.gfCaves = (UINT8)cv;
				outScheme.ambient.ubAmbientLightLevel = (UINT8)al;
			}
			continue;
		}

		// v3 records (order matters for prefixes S vs SCH)
		if (line.rfind("SCH ", 0) == 0)
		{
			Map3DSchedule sc; std::memset(&sc, 0, sizeof(sc));
			unsigned sid=0,act=0,st=0,et=0,fl=0;
			int d10=0,d11=0,d12=0,d13=0,d20=0,d21=0,d22=0,d23=0;
			if (std::sscanf(line.c_str(), "SCH %u %u %u %u %d %d %d %d %d %d %d %d %u",
				&sid,&act,&st,&et,&d10,&d11,&d12,&d13,&d20,&d21,&d22,&d23,&fl) >= 5)
			{
				sc.ubScheduleID=(UINT8)sid; sc.ubScheduleAction=(UINT8)act; sc.uiStartTime=st; sc.uiEndTime=et;
				sc.usData1[0]=d10; sc.usData1[1]=d11; sc.usData1[2]=d12; sc.usData1[3]=d13;
				sc.usData2[0]=d20; sc.usData2[1]=d21; sc.usData2[2]=d22; sc.usData2[3]=d23;
				sc.ubFlags=(UINT8)fl;
				outScheme.schedules.push_back(sc);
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
			Map3DLightSprite ls; int x=0,y=0,z=0,tpl=0; unsigned a=0,r=0,g=0,b=0;
			if (std::sscanf(line.c_str(), "L %d %d %d %d %u %u %u %u", &x,&y,&z,&tpl,&a,&r,&g,&b) >= 4)
			{
				ls.iX=x; ls.iY=y; ls.iZ=z; ls.iTemplate=tpl; ls.ubAreaSize=(UINT8)a; ls.ubRed=(UINT8)r; ls.ubGreen=(UINT8)g; ls.ubBlue=(UINT8)b; ls.ubFiller=0;
				outScheme.mapLights.push_back(ls);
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
		LoadMap3DGridBinaryCompanion(pPath, outScheme);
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
	gCurrentMap3DGrid.edgepoints = Map3DEdgepoints();
	gCurrentMap3DGrid.cells.shrink_to_fit();
	gCurrentMap3DGrid.placements.shrink_to_fit();
	gCurrentMap3DGrid.structures.shrink_to_fit();
	gCurrentMap3DGrid.doorDefs.shrink_to_fit();
	gCurrentMap3DGrid.doorStatuses.shrink_to_fit();
	gCurrentMap3DGrid.exitGrids.shrink_to_fit();
	gCurrentMap3DGrid.schedules.shrink_to_fit();
	gCurrentMap3DGrid.mapLights.shrink_to_fit();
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

static void M3G_WriteU32(HWFILE f, UINT32 v) { UINT32 w=0; FileWrite(f,&v,sizeof(v),&w); }
static void M3G_WriteU16(HWFILE f, UINT16 v) { UINT32 w=0; FileWrite(f,&v,sizeof(v),&w); }
static void M3G_WriteI32(HWFILE f, INT32 v)  { UINT32 w=0; FileWrite(f,&v,sizeof(v),&w); }
static BOOLEAN M3G_ReadU32(HWFILE f, UINT32& v){ UINT32 r=0; return FileRead(f,&v,sizeof(v),&r) && r==sizeof(v); }
static BOOLEAN M3G_ReadU16(HWFILE f, UINT16& v){ UINT32 r=0; return FileRead(f,&v,sizeof(v),&r) && r==sizeof(v); }
static BOOLEAN M3G_ReadI32(HWFILE f, INT32& v) { UINT32 r=0; return FileRead(f,&v,sizeof(v),&r) && r==sizeof(v); }

static void M3G_WriteEdgeArray(HWFILE f, const std::vector<INT32>& a, UINT16 mid)
{
	M3G_WriteU16(f, (UINT16)a.size());
	M3G_WriteU16(f, mid);
	for (size_t i=0;i<a.size();++i) M3G_WriteI32(f, a[i]);
}

static void M3G_ReadEdgeArray(HWFILE f, std::vector<INT32>& a, UINT16& mid)
{
	UINT16 sz=0; a.clear(); mid=0;
	if (!M3G_ReadU16(f,sz)) return;
	M3G_ReadU16(f,mid);
	a.resize(sz);
	for (UINT16 i=0;i<sz;++i){ INT32 v=0; M3G_ReadI32(f,v); a[i]=v; }
}

BOOLEAN ExportMap3DGridBinaryCompanion(const Map3DGridScheme& scheme, const STR pBasePath)
{
	if (pBasePath == NULL) return FALSE;
	char path[600];
	std::snprintf(path, sizeof(path), "%s.bin", pBasePath);

	HWFILE hFile = FileOpen(path, FILE_ACCESS_WRITE | FILE_CREATE_ALWAYS, FALSE);
	if (!hFile) return FALSE;

	// Header
	{ UINT32 w=0; FileWrite(hFile, "J3G3", 4, &w); }
	M3G_WriteU32(hFile, 1); // bin version

	// --- Edgepoints chunk (from captured scheme) ---
	{
		UINT32 chunkStart = FileGetPos(hFile);
		{ UINT32 w=0; FileWrite(hFile, "EDGE", 4, &w); }
		M3G_WriteU32(hFile, 0); // size placeholder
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

	// --- World items chunk ---
	{
		UINT32 chunkStart = FileGetPos(hFile);
		FileWrite(hFile, "WITM", 4, NULL);
		M3G_WriteU32(hFile, 0);
		UINT32 payloadStart = FileGetPos(hFile);

		UINT32 count = guiNumWorldItems;
		M3G_WriteU32(hFile, count);
		for (UINT32 i = 0; i < count; ++i)
		{
			// write fExists + item
			UINT8 exists = gWorldItems[i].fExists ? 1 : 0;
			UINT32 w=0; FileWrite(hFile, &exists, 1, &w);
			gWorldItems[i].Save(hFile, TRUE);
		}

		UINT32 endPos = FileGetPos(hFile);
		UINT32 payloadSize = endPos - payloadStart;
		FileSeek(hFile, chunkStart + 4, FILE_SEEK_FROM_START);
		M3G_WriteU32(hFile, payloadSize);
		FileSeek(hFile, endPos, FILE_SEEK_FROM_START);
	}

	// --- Soldier init list chunk ---
	{
		UINT32 chunkStart = FileGetPos(hFile);
		FileWrite(hFile, "SINI", 4, NULL);
		M3G_WriteU32(hFile, 0);
		UINT32 payloadStart = FileGetPos(hFile);

		// count nodes
		UINT32 scnt = 0;
		SOLDIERINITNODE* pn = gSoldierInitHead;
		while (pn != NULL) { scnt++; pn = pn->next; }
		M3G_WriteU32(hFile, scnt);

		pn = gSoldierInitHead;
		while (pn != NULL)
		{
			UINT8 hasBasic = (pn->pBasicPlacement != NULL) ? 1 : 0;
			UINT8 hasDetailed = (pn->pDetailedPlacement != NULL && pn->pBasicPlacement && pn->pBasicPlacement->fDetailedPlacement) ? 1 : 0;
			UINT32 w=0; FileWrite(hFile, &hasBasic, 1, &w);
			FileWrite(hFile, &hasDetailed, 1, &w);
			if (hasBasic)
			{
				pn->pBasicPlacement->Save(hFile, MAJOR_MAP_VERSION, MINOR_MAP_VERSION);
			}
			if (hasDetailed)
			{
				pn->pDetailedPlacement->Save(hFile, TRUE, MAJOR_MAP_VERSION, MINOR_MAP_VERSION);
			}
			pn = pn->next;
		}

		UINT32 endPos = FileGetPos(hFile);
		UINT32 payloadSize = endPos - payloadStart;
		FileSeek(hFile, chunkStart + 4, FILE_SEEK_FROM_START);
		M3G_WriteU32(hFile, payloadSize);
		FileSeek(hFile, endPos, FILE_SEEK_FROM_START);
	}

	FileWrite(hFile, "JEND", 4, NULL);
	FileClose(hFile);
	return TRUE;
}

BOOLEAN LoadMap3DGridBinaryCompanion(const STR pBasePath, Map3DGridScheme& scheme)
{
	if (pBasePath == NULL) return FALSE;
	char path[600];
	std::snprintf(path, sizeof(path), "%s.bin", pBasePath);

	HWFILE hFile = FileOpen(path, FILE_ACCESS_READ, FALSE);
	if (!hFile) return FALSE;

	char magic[5] = {0};
	UINT32 r=0; FileRead(hFile, magic, 4, &r);
	if (r != 4 || std::strncmp(magic, "J3G3", 4) != 0) { FileClose(hFile); return FALSE; }
	UINT32 binVer=0; M3G_ReadU32(hFile, binVer);

	while (true)
	{
		char tag[5] = {0};
		if (!FileRead(hFile, tag, 4, &r) || r != 4) break;
		if (std::strncmp(tag, "JEND", 4) == 0) break;
		UINT32 csz=0; M3G_ReadU32(hFile, csz);
		UINT32 cstart = FileGetPos(hFile);

		if (std::strncmp(tag, "EDGE", 4) == 0)
		{
			M3G_ReadEdgeArray(hFile, scheme.edgepoints.n1, scheme.edgepoints.midN1);
			M3G_ReadEdgeArray(hFile, scheme.edgepoints.e1, scheme.edgepoints.midE1);
			M3G_ReadEdgeArray(hFile, scheme.edgepoints.s1, scheme.edgepoints.midS1);
			M3G_ReadEdgeArray(hFile, scheme.edgepoints.w1, scheme.edgepoints.midW1);
			M3G_ReadEdgeArray(hFile, scheme.edgepoints.n2, scheme.edgepoints.midN2);
			M3G_ReadEdgeArray(hFile, scheme.edgepoints.e2, scheme.edgepoints.midE2);
			M3G_ReadEdgeArray(hFile, scheme.edgepoints.s2, scheme.edgepoints.midS2);
			M3G_ReadEdgeArray(hFile, scheme.edgepoints.w2, scheme.edgepoints.midW2);
		}
		// WITM/SINI loading into live world is handled by loader path (not into scheme vectors yet)
		FileSeek(hFile, cstart + csz, FILE_SEEK_FROM_START);
	}

	FileClose(hFile);
	return TRUE;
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
	ubAmbientLightLevel = scheme.ambient.ubAmbientLightLevel;

	if (!scheme.cells.empty() && (INT32)scheme.cells.size() == scheme.totalCells)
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

	DestroyAllSchedules();

	LightSetBaseLevel(ubAmbientLightLevel);
	InitLoadedWorld();
	LoadRadarScreenBitmap(pMapFilename);
	GenerateBuildings();

	std::strncpy(gzLastLoadedFile, pMapFilename, sizeof(gzLastLoadedFile)-1);
	gzLastLoadedFile[sizeof(gzLastLoadedFile)-1] = '\0';
	std::snprintf(gubFilename, sizeof(gubFilename), "%s", pMapFilename);
	gfWorldLoaded = TRUE;

	Map3DGridBuildOptions gridOpts;
	gridOpts.includeShadows = FALSE;
	BuildOrLoadMap3DGridForMap(pMapFilename, &gridOpts);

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

BOOLEAN ConvertDatMapTo3DSectorPackage(const STR datPath, const STR outMapName)
{
	if (datPath == NULL || outMapName == NULL) return FALSE;

	HWFILE hFile = FileOpen(datPath, FILE_ACCESS_READ, FALSE);
	if (!hFile) return FALSE;

	UINT32 uiFileSize = FileGetSize(hFile);
	if (uiFileSize == 0 || uiFileSize > 128U * 1024U * 1024U) { FileClose(hFile); return FALSE; }

	INT8* pBufferHead = (INT8*)MemAlloc(uiFileSize);
	if (!pBufferHead) { FileClose(hFile); return FALSE; }
	UINT32 uiBytesRead = 0;
	if (!FileRead(hFile, pBufferHead, uiFileSize, &uiBytesRead) || uiBytesRead != uiFileSize)
	{
		MemFree(pBufferHead); FileClose(hFile); return FALSE;
	}
	FileClose(hFile);
	INT8* pBuffer = pBufferHead;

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
	for (INT32 cnt = 0; cnt < iWorldSize; ++cnt)
	{
		INT16 h=0; LOADDATA(&h, pBuffer, sizeof(INT16));
		scheme.cells[cnt].sHeight = h;
		scheme.cells[cnt].uiFlags = 0;
		scheme.cells[cnt].ubExtFlags0 = 0;
		scheme.cells[cnt].ubExtFlags1 = 0;
		scheme.cells[cnt].usRoom = 0;
	}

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

	if (dMajorMapVersion == 6.00f && ubMinorMapVersion < 27) { INT32 dummy[37]; LOADDATA(dummy, pBuffer, sizeof(INT32)*37); dMajorMapVersion = 5.00f; }

	if (ubMinorMapVersion < 29) { for (INT32 cnt=0;cnt<iWorldSize;++cnt){ INT8 r=0; LOADDATA(&r,pBuffer,sizeof(INT8)); scheme.cells[cnt].usRoom=(UINT16)(UINT8)r; } }
	else { for (INT32 cnt=0;cnt<iWorldSize;++cnt){ UINT16 r=0; LOADDATA(&r,pBuffer,sizeof(UINT16)); scheme.cells[cnt].usRoom=r; } }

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
		scheme.worldItemCount = uiNumWorldItems;
		for (UINT32 i = 0; i < uiNumWorldItems; ++i) { WORLDITEM dummy; dummy.Load(&pBuffer, dMajorMapVersion, ubMinorMapVersion); }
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
		SKIPDATA(pBuffer, pBuffer, sizeof(SGPPaletteEntry)*ubNumColors);
		UINT16 usNumLights=0; LOADDATA(&usNumLights,pBuffer,sizeof(UINT16));
		for (UINT16 li=0; li<usNumLights; ++li) { SKIPDATA(pBuffer, pBuffer, sizeof(LIGHT_SPRITE)); UINT8 ubStrLen=0; LOADDATA(&ubStrLen,pBuffer,sizeof(UINT8)); if(ubStrLen) SKIPDATA(pBuffer, pBuffer, ubStrLen); }
	}

	LoadMapInformation(&pBuffer, dMajorMapVersion);
	scheme.mapInfo.sNorthGridNo=gMapInformation.sNorthGridNo; scheme.mapInfo.sEastGridNo=gMapInformation.sEastGridNo;
	scheme.mapInfo.sSouthGridNo=gMapInformation.sSouthGridNo; scheme.mapInfo.sWestGridNo=gMapInformation.sWestGridNo;
	scheme.mapInfo.sCenterGridNo=gMapInformation.sCenterGridNo; scheme.mapInfo.sIsolatedGridNo=gMapInformation.sIsolatedGridNo;
	scheme.mapInfo.ubNumIndividuals=gMapInformation.ubNumIndividuals; scheme.mapInfo.ubMapVersion=gMapInformation.ubMapVersion;
	scheme.mapInfo.ubRestrictedScrollID=gMapInformation.ubRestrictedScrollID; scheme.mapInfo.ubEditorSmoothingType=gMapInformation.ubEditorSmoothingType;

	if (uiFlags & MAP_FULLSOLDIER_SAVED)
	{
		extern SOLDIERINITNODE *gSoldierInitHead;
		SOLDIERINITNODE* savedHead = gSoldierInitHead; gSoldierInitHead = NULL;
		UINT16 savedNumInd = gMapInformation.ubNumIndividuals;
		LoadSoldiersFromMap(&pBuffer, dMajorMapVersion, ubMinorMapVersion);
		scheme.soldierInitCount = savedNumInd;
		// NOTE: loaded list leaked/kept in globals cleared below in simple restore - acceptable for batch converter if process exits; TODO proper cleanup
		gSoldierInitHead = savedHead;
		gMapInformation.ubNumIndividuals = savedNumInd;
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
	}

	if (uiFlags & MAP_DOORTABLE_SAVED)
	{
		LoadDoorTableFromMap(&pBuffer, dMajorMapVersion);
		for (UINT8 di=0; di<gubNumDoors; ++di)
		{
			Map3DDoorDef d; d.sGridNo=DoorTable[di].sGridNo; d.fLocked=DoorTable[di].fLocked?1:0; d.ubTrapLevel=DoorTable[di].ubTrapLevel;
			d.ubTrapID=DoorTable[di].ubTrapID; d.ubLockID=DoorTable[di].ubLockID; d.bPerceivedLocked=DoorTable[di].bPerceivedLocked;
			d.bPerceivedTrapped=DoorTable[di].bPerceivedTrapped; d.bLockDamage=DoorTable[di].bLockDamage;
			scheme.doorDefs.push_back(d);
		}
		TrashDoorTable();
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
	}

	if (uiFlags & MAP_NPCSCHEDULES_SAVED)
	{
		LoadSchedules(&pBuffer, dMajorMapVersion);
		SCHEDULENODE* p = gpScheduleList;
		while(p){ Map3DSchedule ms; std::memset(&ms,0,sizeof(ms)); ms.ubScheduleID=p->ubScheduleID; ms.ubFlags=(UINT8)(p->usFlags&0xFF); ms.ubScheduleAction=p->ubAction[0]; ms.uiStartTime=p->usTime[0]; ms.uiEndTime=p->usTime[1]; for(int si=0;si<4;++si){ms.usData1[si]=(INT32)p->usData1[si]; ms.usData2[si]=(INT32)p->usData2[si];} scheme.schedules.push_back(ms); p=p->next; }
		DestroyAllSchedules();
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
