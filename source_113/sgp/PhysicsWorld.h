#ifndef _PHYSICS_WORLD_H_
#define _PHYSICS_WORLD_H_

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

// Material IDs for rendered 3D debris chunks
#define PHYSICS_MAT_BRICK  0
#define PHYSICS_MAT_WOOD   1
#define PHYSICS_MAT_ROOF   2
#define PHYSICS_MAT_METAL  3

typedef struct PhysicsDebrisRenderInfo
{
	FLOAT fGridX;     // Continuous grid X (0..160)
	FLOAT fGridY;     // Continuous grid Y (0..160)
	FLOAT fHeightM;   // Height above ground in meters (0 = floor)
	FLOAT fAngle;     // Current 2D tumble angle (radians)
	FLOAT fSize;      // Visual half-size in screen pixels
	FLOAT fAlpha;     // Fade alpha (0..1)
	UINT8 ubMaterial; // PHYSICS_MAT_*
} PhysicsDebrisRenderInfo;

// Initialize Jolt Physics subsystem (allocators, factory, job system, physics system).
BOOLEAN InitPhysicsWorld(void);

// Step the physics simulation by deltaTime seconds and expire old debris.
void StepPhysicsWorld(FLOAT fDeltaTime);

// Shutdown Jolt Physics and release all resources.
void ShutdownPhysicsWorld(void);

// Returns TRUE if the physics engine is active and ready.
BOOLEAN IsPhysicsWorldReady(void);

// Spawns a physical dynamic grenade/projectile with initial world position and velocity.
// Returns a body ID (> 0) or 0 on failure.
UINT32 PhysicsCreateGrenade(FLOAT fX, FLOAT fY, FLOAT fZ, FLOAT fVelX, FLOAT fVelY, FLOAT fVelZ, FLOAT fRadius);

// Queries the current position and velocity of a physical body.
BOOLEAN PhysicsGetBodyTransform(UINT32 uiBodyID, FLOAT* pfX, FLOAT* pfY, FLOAT* pfZ, FLOAT* pfVelX, FLOAT* pfVelY, FLOAT* pfVelZ);

// Destroys a physical body by ID.
void PhysicsDestroyBody(UINT32 uiBodyID);

// Spawns physical flying debris/rubble from a destroyed structure at the given grid cell.
void PhysicsSpawnWallDebris(INT32 sWallGridNo, INT32 sEpicenterGridNo, UINT32 uiCount);

// Spawns material-typed 3D debris from a given grid cell and height (meters).
void PhysicsSpawnMaterialDebris(INT32 sGridNo, INT32 sEpicenterGridNo, UINT32 uiCount, UINT8 ubMaterial, FLOAT fSpawnHeightM);

// Collects active debris transforms for GPU rendering. Returns number written.
UINT32 PhysicsGetActiveDebris(PhysicsDebrisRenderInfo* pOut, UINT32 uiMaxCount);

#ifdef __cplusplus
}
#endif

#endif // _PHYSICS_WORLD_H_
