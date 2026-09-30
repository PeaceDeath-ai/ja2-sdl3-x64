#ifndef _PHYSICS_WORLD_H_
#define _PHYSICS_WORLD_H_

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

// Initialize Jolt Physics subsystem (allocators, factory, job system, physics system).
BOOLEAN InitPhysicsWorld(void);

// Step the physics simulation by deltaTime seconds.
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
// sEpicenterGridNo is the center of the explosion, giving the blast outward impulse.
void PhysicsSpawnWallDebris(INT32 sWallGridNo, INT32 sEpicenterGridNo, UINT32 uiCount);

#ifdef __cplusplus
}
#endif

#endif // _PHYSICS_WORLD_H_
