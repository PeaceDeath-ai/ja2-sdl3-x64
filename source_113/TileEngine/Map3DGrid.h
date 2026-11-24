#ifndef __MAP3DGRID_H
#define __MAP3DGRID_H

#include "Types.h"
#include "World Items.h"
#include "Soldier Create.h"
#include "himage.h"
#include <vector>

// 3D tile placement scheme built from the original JA2 map (gpWorldLevelData).
// Built bottom-up by layers so it can drive a full 3D representation and works
// for any loaded sector.

enum Map3DLayer : UINT8
{
	MAP3D_LAYER_LAND   = 0,
	MAP3D_LAYER_OBJECT = 1,
	MAP3D_LAYER_STRUCT = 2,
	MAP3D_LAYER_SHADOW = 3, // skipped by default (shadows disabled)
	MAP3D_LAYER_ROOF   = 4,
	MAP3D_LAYER_ONROOF = 5,
	MAP3D_LAYER_COUNT  = 6
};

struct Map3DTilePlacement
{
	INT32  gridNo;        // cell index = gridY * cols + gridX
	INT32  gridX;
	INT32  gridY;
	UINT8  layer;         // Map3DLayer
	INT32  layerOrder;    // 0-based order within this cell+layer (bottom->top in list)
	UINT16 usIndex;       // tile database index
	UINT32 uiType;        // tile type
	UINT16 usSubIndex;    // type sub-index (0-255 stored, widened)
	INT16  sRelativeX;
	INT16  sRelativeY;
	INT16  sRelativeZ;
	INT16  sCellHeight;   // MAP_ELEMENT.sHeight (base elevation of cell)
	INT32  worldZ;        // computed placement Z = sCellHeight + sRelativeZ + layer base
	UINT32 uiFlags;       // LEVELNODE flags
};

// Structure/object state on the map (doors, openables, walls, etc.).
// Critical for doors: fFlags contains STRUCTURE_OPEN / STRUCTURE_OPENABLE /
// STRUCTURE_ANYDOOR so "closed/open by scenario" can be preserved in the 3D map.
struct Map3DStructureState
{
	INT32  gridNo;
	INT32  gridX;
	INT32  gridY;
	UINT32 fFlags;             // runtime STRUCTURE.fFlags (open/closed, door type, etc.)
	UINT16 usStructureID;
	INT16  sCubeOffset;
	UINT8  ubWallOrientation;
	UINT8  ubStructureHeight;
	UINT32 dbFlags;            // DB_STRUCTURE.fFlags (0 if unavailable)
	UINT8  ubArmour;
	UINT8  ubHitPoints;
};

// --- Original map/sector attributes captured for conversion (format v3) ---

struct Map3DMapInfo
{
	INT32  sNorthGridNo;
	INT32  sEastGridNo;
	INT32  sSouthGridNo;
	INT32  sWestGridNo;
	INT32  sCenterGridNo;
	INT32  sIsolatedGridNo;
	UINT16 ubNumIndividuals;
	UINT8  ubMapVersion;
	UINT8  ubRestrictedScrollID;
	UINT8  ubEditorSmoothingType;
};

struct Map3DAmbient
{
	UINT8  gfBasement;
	UINT8  gfCaves;
	UINT8  ubAmbientLightLevel;
	UINT8  ubNumLightColors;
	SGPPaletteEntry lightColors[3];
};

struct Map3DCellBase
{
	UINT16 uiFlags;       // MAP_ELEMENT.uiFlags (persisted low nibble etc.)
	UINT16 ubExtFlags0;
	UINT16 ubExtFlags1;
	INT16  sHeight;
	UINT16 usRoom;        // gusWorldRoomInfo[cell]
};

struct Map3DDoorDef
{
	INT32  sGridNo;
	UINT8  fLocked;
	UINT8  ubTrapLevel;
	UINT8  ubTrapID;
	UINT8  ubLockID;
	INT8   bPerceivedLocked;
	INT8   bPerceivedTrapped;
	INT8   bLockDamage;
};

struct Map3DDoorStatus
{
	INT32  sGridNo;
	UINT8  ubFlags;       // DOOR_STATUS.ubFlags (open/perceived/busy/etc.)
};

struct Map3DExitGrid
{
	INT32  iMapIndex;
	INT32  usGridNo;
	UINT8  ubGotoSectorX;
	UINT8  ubGotoSectorY;
	UINT8  ubGotoSectorZ;
};

struct Map3DSchedule
{
	UINT8  ubScheduleID;
	UINT8  ubSoldierID;
	UINT16 usFlags;
	UINT16 usTime[4];
	UINT32 usData1[4];
	UINT32 usData2[4];
	UINT8  ubAction[4];
};

struct Map3DLightSprite
{
	INT16  iX;
	INT16  iY;
	INT16  iOldX;
	INT16  iOldY;
	INT16  iAnimSpeed;
	INT32  iTemplate;
	UINT32 uiFlags;
	UINT32 uiLightType;
	char   szName[32];     // light template name (e.g. "L-R03.LHT"), null-terminated
};

struct Map3DWorldItem
{
	WORLDITEM item;        // full world item (fExists, gridno, level, flags, object, etc.)
};

struct Map3DSoldierInit
{
	BOOLEAN fHasBasic;
	BOOLEAN fHasDetailed;
	BASIC_SOLDIERCREATE_STRUCT basic;
	SOLDIERCREATE_STRUCT detailed;
};

struct Map3DEdgepoints
{
	std::vector<INT32> n1, e1, s1, w1;
	std::vector<INT32> n2, e2, s2, w2;
	UINT16 midN1, midE1, midS1, midW1;
	UINT16 midN2, midE2, midS2, midW2;
};

struct Map3DGridScheme
{
	INT32 cols;
	INT32 rows;
	INT32 totalCells;

	// Base/original map attributes
	INT32 tilesetID;
	Map3DMapInfo mapInfo;
	Map3DAmbient ambient;
	std::vector<Map3DCellBase> cells;            // per-cell base state (size == totalCells when populated)

	// Geometry & structures (bottom-up)
	std::vector<Map3DTilePlacement> placements;  // bottom-up by (z/layer/cell order)
	std::vector<Map3DStructureState> structures; // per-cell structure states (doors/openables included)

	// Authored/runtime-capturable entities
	std::vector<Map3DDoorDef> doorDefs;          // DoorTable
	std::vector<Map3DDoorStatus> doorStatuses;   // DOOR_STATUS array (open/perceived runtime)
	std::vector<Map3DExitGrid> exitGrids;
	std::vector<Map3DSchedule> schedules;
	std::vector<Map3DLightSprite> mapLights;     // persisted map lights
	std::vector<Map3DWorldItem> worldItems;
	std::vector<Map3DSoldierInit> soldierInits;
	Map3DEdgepoints edgepoints;

	// Counters/metadata kept for quick inspection / compatibility
	UINT32 worldItemCount;
	UINT32 soldierInitCount;
	UINT32 edgepointArrayCount;

	// per-layer counts for quick inspection
	UINT32 layerCounts[MAP3D_LAYER_COUNT];
};

struct Map3DGridBuildOptions
{
	BOOLEAN includeShadows; // default FALSE
};

// Build a 3D tile placement scheme from the currently loaded world.
// Returns FALSE if no world is loaded.
BOOLEAN BuildMap3DGrid(Map3DGridScheme& outScheme, const Map3DGridBuildOptions* pOptions = NULL);

// Export scheme to a text file (v3, geometry/states/defs) + binary companion (.bin)
// for complex sections (edgepoints, map lights, world items, soldier placements).
BOOLEAN ExportMap3DGrid(const Map3DGridScheme& scheme, const STR pPath);

// Load a previously exported scheme (text + binary companion if present).
BOOLEAN LoadMap3DGrid(Map3DGridScheme& outScheme, const STR pPath);

// Export/import binary companion sections (edgepoints, lights, items, soldiers).
BOOLEAN ExportMap3DGridBinaryCompanion(const Map3DGridScheme& scheme, const STR pBasePath);
BOOLEAN LoadMap3DGridBinaryCompanion(const STR pBasePath, Map3DGridScheme& scheme);

// Convenience: build from current world and export in one call.
BOOLEAN BuildAndExportMap3DGrid(const STR pPath, const Map3DGridBuildOptions* pOptions = NULL);

// Build 3D grid path for a map filename (e.g. "A9.dat" -> "MAPS\A9.dat.3dgrid").
void GetMap3DGridPathForMap(const STR pMapFilename, STR outPath, UINT32 outPathLen);

// Build from the currently loaded world (capturing current structure/door states)
// and save as the ready 3D map cache for this map. Also caches as "current".
BOOLEAN BuildOrLoadMap3DGridForMap(const STR pMapFilename, const Map3DGridBuildOptions* pOptions = NULL);

// Rebuild 3D grid from the live world and overwrite the cached .3dgrid for the
// current/last map (use before unloading/saving so runtime changes like opened doors
// are persisted into the 3D map).
BOOLEAN RefreshAndSaveCurrentMap3DGrid();

// Load sector from converted 3D package (.3dgrid + .bin) into live world.
// Returns TRUE if package found and loaded successfully; FALSE to fall back to .DAT.
BOOLEAN TryLoadWorldFrom3DSectorPackage(const STR8 pMapFilename, FLOAT* pMajorMapVersion, UINT8* pMinorMapVersion);

// Convert original .DAT map file to 3D sector package (.3dgrid + .bin) by parsing DAT directly.
// datPath: full path to .DAT; outMapName: map filename key (e.g. "A9.DAT") for package naming.
BOOLEAN ConvertDatMapTo3DSectorPackage(const STR datPath, const STR outMapName);

// Access the cached/current scheme (valid after successful BuildOrLoad/Build for current map).
const Map3DGridScheme* GetCurrentMap3DGridScheme();
void ClearCurrentMap3DGridScheme();

#endif // __MAP3DGRID_H
