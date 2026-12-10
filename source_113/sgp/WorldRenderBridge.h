#pragma once
// WorldRenderBridge.h — the only door between TileEngine and the GPU world pass.
//
// WHY THIS EXISTS
//   renderworld.cpp lives in the JA2_TileEngine target, which does not have the SDL3
//   include paths. Pulling GPURenderer.h (and therefore SDL3/SDL.h) into TileEngine
//   would mean either adding SDL includes to that target or dragging a video
//   dependency into the world renderer. Neither is worth it for one call.
//
//   So TileEngine sees exactly one SDL-free function. All SDL_GPU, atlas and palette
//   work happens on the sgp side of the bridge.
//
// PHASE 3 / WAVE 1 CONTRACT
//   This is a PROBE. Sprites pushed here are drawn by the GPU world pass OVER the
//   already-rendered CPU frame, so the same pixels appear twice. That is expected and
//   is the thing under test: correct shape, position, palette resolution, atlas UVs,
//   ETRLE offsets and shading. Static land appearing above soldiers is the known
//   compositing-order gap of this wave, not a blit bug.
//
//   The CPU blit is never skipped, so disabling the world pass restores the previous
//   picture exactly.

#include "vobject.h"

// Called once at the start of RenderWorld() before tile passes begin, resetting
// the frame's instance buffer and batch descriptors.
void WorldRenderBridgeBeginFrame();

// Emit one sprite into the GPU world pass. A no-op when the pass is disabled, when
// the VObject is not in the atlas (16bpp pool, or not yet uploaded), or when the
// palette grid is exhausted. Safe to call from anywhere in the world render.
//
// Returns TRUE only when the sprite was ACTUALLY queued for the GPU. This is what
// lets the caller hand ownership over: the bridge rejects sprites for several
// reasons that are invisible from TileEngine (pass disabled, sprite not in the
// atlas, a second atlas page in the same pass, instance buffer full, 16bpp with
// the direct path off). In every one of those cases the CPU must still draw it,
// so the return value has to mean "the GPU has it" and not merely "I was called".
bool WorldRenderBridgePush(HVOBJECT hVObject, UINT16 usImageIndex,
                           INT16 sXPos, INT16 sYPos, INT16 sZLevel, UINT8 ubShade,
                           UINT8 ubDamageLevel = 0, UINT8 ubElevation = 0, UINT32 uiOutline = 0);

// Refresh cached GPU shade palette rows when a VObject's pShades tables are rebuilt in place.
void WorldRenderBridgeRefreshPalette(HVOBJECT hVObject);

// Push a soldier/merc animation sprite to the GPU with its active shade table
// (from GetShadeTable()). Soldiers use per-character custom palettes rather
// than fixed VObject palettes, so their active 256-color table is provided directly.
bool WorldRenderBridgePushMerc(HVOBJECT hVObject, UINT16 usImageIndex,
                               INT16 sXPos, INT16 sYPos, INT16 sZLevel,
                               const UINT16* pShadeTable);

// True when the GPU world pass is running AND is allowed to take sole ownership of
// the sprites it accepts, so the CPU blitter must skip them.
//
// This is the step toward an authoritative GPU world: today the pass composites
// ON TOP of a correct CPU frame, so every world pixel is drawn twice. When this
// returns TRUE, a sprite whose push succeeded is NOT drawn on the CPU, and the GPU
// output becomes the only copy of it. Anything the bridge rejects still falls back
// to the CPU blitter, so the frame stays complete either way.
//
// SDL-free by design, like everything else in this header.
bool WorldRenderBridgeOwnsBlits();

// True only when the world pass is running WITH hardware depth testing.
//
// The collection gate in renderworld.cpp needs this to decide whether Z-ordered
// layers are safe to emit. RenderTiles() sorts BETWEEN layers, so within a layer
// the push order is the tile traversal order and overlaps resolve by luck. The
// layers the CPU marks fZBlitter=TRUE - objects, structures, roof, topmost,
// mercs - are exactly the ones that rely on the Z buffer to sort against each
// other, so they may only be pushed when a real depth test is resolving it.
// Without depth the gate must keep refusing them, or they draw in the wrong order.
//
// Deliberately SDL-free like the push above: this header is included by TileEngine,
// which has no SDL3 include paths.
bool WorldRenderBridgeDepthIsActive();

// SDL-free structure for passing dynamic point lights from TileEngine to the GPU pass
struct WorldLight
{
    float fPosX;
    float fPosY;
    float fRadius;
    float fIntensity;
    float fColor[4]; // RGBA
};

void WorldRenderBridgeSetLights(const WorldLight* pLights, uint32_t count, float ambientR, float ambientG, float ambientB, bool fEnable);
void WorldRenderBridgeAddLight(const WorldLight& light);

// Updates the Sun Grid occlusion heightmap (R=sun obstacles, G=solid walls only for point lights)
void WorldRenderBridgeUpdateSunGrid(const UINT8* pHeightGrid, UINT32 cols, UINT32 rows, const UINT8* pWallGrid = nullptr);

// Updates the 160x160 Terrain Material ID grid (0=grass, 1=dirt, 2=sand, 3=road, 4=stone/floor, 5=water)
void WorldRenderBridgeUpdateTerrainGrid(const UINT8* pTerrainGrid, UINT32 cols, UINT32 rows);

// Sets active sector name (e.g. "A9", "C13") and loads Data-HD/sectors/<name>_land_hd.png if present
void WorldRenderBridgeSetSectorName(const char* sectorName);
bool WorldRenderBridgeHasSectorGround();

// Pushes a 3D wall slab for the current frame (replaces flat 2D wall sprites)
void WorldRenderBridgePushWall3D(float gridX, float gridY, float orient, float heightPx, float depthNDC, uint32_t matId);

// Pushes a grass trampler (soldier/explosion) in grid coordinates
void WorldRenderBridgePushGrassTrampler(float gridX, float gridY, float radius, float strength);

// UI Theme selector: 0 = Oled Glass (default), 1 = Military Khaki
void WorldRenderBridgeSetUITheme(int themeId);
int  WorldRenderBridgeGetUITheme();

// Sets directional sun/moon raymarch parameters and camera screen->grid mapping
void WorldRenderBridgeSetSunParams(float dirX, float dirY, float tanElev, float strength,
                                    float camGridX, float camGridY, float viewOffX, float viewOffY,
                                    float sunR, float sunG, float sunB, float gridCols);

// Sets procedural cloud cover (0..1), weather mode (0=clear, 1=rain, 2=thunder, 3=sandstorm) and lightning flash (0..1)
void WorldRenderBridgeSetWeather(float cloudCover, float weatherKind, float lightningFlash = 0.0f);
float WorldRenderBridgeGetTimeSec();

// Triggers an explosive camera screen shake (in screen pixels, e.g. 10..20px)
void WorldRenderBridgeTriggerScreenShake(float fIntensity);

// Sets vertical clip bounds in game canvas pixels (protects bottom tactical panel)
void WorldRenderBridgeSetViewportClip(int viewTop, int viewBottom);

struct WorldEffect
{
    float fPosX;
    float fPosY;
    float fSizeX;
    float fSizeY;
    float fColor[4];   // RGBA
    float fParams[4];  // x=time, y=type (0=smoke, 1=fireball, 2=shockwave), z=intensity, w=seed
};

void WorldRenderBridgePushEffect(const WorldEffect& effect);
void WorldRenderBridgePushDebrisMesh(float worldScreenX, float worldScreenY, float yawRad, float scale, float depthNDC, uint8_t ubMaterial, float alpha);
void WorldRenderBridgePushProjectileMesh(float worldScreenX, float worldScreenY, float yawRad, float scale, float depthNDC, uint8_t ubKind, float r, float g, float b, float alpha);
bool WorldRenderBridgePushSoldier3D(float footScreenX, float footScreenY, float yawRad, float depthNDC,
                                    uint8_t ubStance, float animTimeSec, uint8_t isMoving, uint8_t isAiming,
                                    uint8_t hasHelmet, uint8_t hasVest, uint8_t weaponKind,
                                    uint8_t isFemale, uint8_t teamKind, float alpha);
void WorldRenderBridgePushProp3D(float tileScreenX, float tileScreenY, float yawRad, float scale, float depthNDC,
                                 uint8_t ubPropKind, float r, float g, float b, float alpha);
