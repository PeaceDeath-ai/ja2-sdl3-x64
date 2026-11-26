#include "PhysicsWorld.h"
#include "DebugConsole.h"

// Jolt Physics headers
#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyActivationListener.h>

#include <memory>
#include <thread>

// Object Layers
namespace Layers
{
	static constexpr JPH::ObjectLayer NON_MOVING = 0;
	static constexpr JPH::ObjectLayer MOVING     = 1;
	static constexpr JPH::ObjectLayer NUM_LAYERS = 2;
};

// Broadphase Layers
namespace BPLayers
{
	static constexpr JPH::BroadPhaseLayer NON_MOVING(0);
	static constexpr JPH::BroadPhaseLayer MOVING(1);
	static constexpr JPH::uint NUM_LAYERS(2);
};

// Class that determines if two object layers can collide
class ObjectLayerPairFilterImpl : public JPH::ObjectLayerPairFilter
{
public:
	virtual bool ShouldCollide(JPH::ObjectLayer inObject1, JPH::ObjectLayer inObject2) const override
	{
		switch (inObject1)
		{
		case Layers::NON_MOVING:
			return inObject2 == Layers::MOVING; // Non-moving only collides with moving
		case Layers::MOVING:
			return true; // Moving collides with everything
		default:
			return false;
		}
	}
};

// Class that maps object layers to broadphase layers
class BPLayerInterfaceImpl : public JPH::BroadPhaseLayerInterface
{
public:
	BPLayerInterfaceImpl()
	{
		mObjectToBroadPhase[Layers::NON_MOVING] = BPLayers::NON_MOVING;
		mObjectToBroadPhase[Layers::MOVING]     = BPLayers::MOVING;
	}

	virtual JPH::uint GetNumBroadPhaseLayers() const override
	{
		return BPLayers::NUM_LAYERS;
	}

	virtual JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer inLayer) const override
	{
		JPH_ASSERT(inLayer < Layers::NUM_LAYERS);
		return mObjectToBroadPhase[inLayer];
	}

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
	virtual const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer inLayer) const override
	{
		switch ((JPH::BroadPhaseLayer::Type)inLayer)
		{
		case (JPH::BroadPhaseLayer::Type)BPLayers::NON_MOVING:	return "NON_MOVING";
		case (JPH::BroadPhaseLayer::Type)BPLayers::MOVING:		return "MOVING";
		default:												return "INVALID";
		}
	}
#endif // JPH_PROFILE_ENABLED

private:
	JPH::BroadPhaseLayer mObjectToBroadPhase[Layers::NUM_LAYERS];
};

// Class that determines if an object layer can collide with a broadphase layer
class ObjectVsBroadPhaseLayerFilterImpl : public JPH::ObjectVsBroadPhaseLayerFilter
{
public:
	virtual bool ShouldCollide(JPH::ObjectLayer inLayer1, JPH::BroadPhaseLayer inLayer2) const override
	{
		switch (inLayer1)
		{
		case Layers::NON_MOVING:
			return inLayer2 == BPLayers::MOVING;
		case Layers::MOVING:
			return true;
		default:
			return false;
		}
	}
};

static bool                                      g_PhysicsInitialized = false;
static std::unique_ptr<JPH::TempAllocatorImpl>   g_TempAllocator;
static std::unique_ptr<JPH::JobSystemThreadPool> g_JobSystem;
static std::unique_ptr<JPH::PhysicsSystem>       g_PhysicsSystem;

static BPLayerInterfaceImpl                      g_BPLayerInterface;
static ObjectVsBroadPhaseLayerFilterImpl         g_ObjectVsBPLayerFilter;
static ObjectLayerPairFilterImpl                 g_ObjectLayerPairFilter;

struct TrackedDebris
{
	JPH::BodyID bodyID;
	UINT8       ubMaterial;
	FLOAT       fSizePx;
	FLOAT       fAngle;
	FLOAT       fAngSpeed;
	FLOAT       fAge;
	FLOAT       fMaxAge;
	bool        bActive;
};

static constexpr UINT32 kMaxTrackedDebris = 256;
static TrackedDebris    g_TrackedDebris[kMaxTrackedDebris] = {};
static UINT32           g_NextDebrisSlot = 0;

BOOLEAN InitPhysicsWorld(void)
{
	if (g_PhysicsInitialized)
		return TRUE;

	// Register Jolt default allocator
	JPH::RegisterDefaultAllocator();

	// Create Factory
	JPH::Factory::sInstance = new JPH::Factory();

	// Register all physics types with factory
	JPH::RegisterTypes();

	// 10 MB temp memory buffer
	g_TempAllocator = std::make_unique<JPH::TempAllocatorImpl>(10 * 1024 * 1024);

	// Multi-threaded job system using hardware concurrency
	const unsigned int maxThreads = std::max(1u, std::thread::hardware_concurrency() - 1);
	g_JobSystem = std::make_unique<JPH::JobSystemThreadPool>(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, maxThreads);

	// Max 1024 bodies, 0 mutexes, max 1024 body pairs, max 1024 contact constraints
	const JPH::uint cMaxBodies = 1024;
	const JPH::uint cNumBodyMutexes = 0;
	const JPH::uint cMaxBodyPairs = 1024;
	const JPH::uint cMaxContactConstraints = 1024;

	g_PhysicsSystem = std::make_unique<JPH::PhysicsSystem>();
	g_PhysicsSystem->Init(cMaxBodies, cNumBodyMutexes, cMaxBodyPairs, cMaxContactConstraints,
	                      g_BPLayerInterface, g_ObjectVsBPLayerFilter, g_ObjectLayerPairFilter);

	// Standard earth gravity
	g_PhysicsSystem->SetGravity(JPH::Vec3(0.0f, -9.81f, 0.0f));

	// Create static ground floor at Y = 0 (1000m x 1000m)
	JPH::BodyInterface& bodyInterface = g_PhysicsSystem->GetBodyInterface();
	JPH::BoxShapeSettings floorShapeSettings(JPH::Vec3(500.0f, 1.0f, 500.0f));
	JPH::ShapeSettings::ShapeResult floorResult = floorShapeSettings.Create();
	if (floorResult.IsValid())
	{
		JPH::BodyCreationSettings floorSettings(floorResult.Get(), JPH::RVec3(0.0f, -1.0f, 0.0f), JPH::Quat::sIdentity(), JPH::EMotionType::Static, Layers::NON_MOVING);
		JPH::Body* floor = bodyInterface.CreateBody(floorSettings);
		if (floor)
		{
			bodyInterface.AddBody(floor->GetID(), JPH::EActivation::DontActivate);
		}
	}

	g_PhysicsSystem->OptimizeBroadPhase();
	g_PhysicsInitialized = true;

	DBGC(0, "[JOLT] PhysicsWorld initialized with %u worker threads!", maxThreads);
	return TRUE;
}

void StepPhysicsWorld(FLOAT fDeltaTime)
{
	if (!g_PhysicsInitialized || !g_PhysicsSystem)
		return;

	// Clamp delta time to avoid large timesteps
	const float clampedDelta = std::min(fDeltaTime, 1.0f / 30.0f);
	g_PhysicsSystem->Update(clampedDelta, 1, g_TempAllocator.get(), g_JobSystem.get());

	JPH::BodyInterface& bodyInterface = g_PhysicsSystem->GetBodyInterface();
	for (UINT32 i = 0; i < kMaxTrackedDebris; ++i)
	{
		TrackedDebris& d = g_TrackedDebris[i];
		if (!d.bActive) continue;

		d.fAge += clampedDelta;
		JPH::Vec3 vel = bodyInterface.GetLinearVelocity(d.bodyID);
		if (vel.LengthSq() > 0.05f)
		{
			d.fAngle += d.fAngSpeed * clampedDelta;
		}

		if (d.fAge >= d.fMaxAge)
		{
			if (bodyInterface.IsAdded(d.bodyID))
			{
				bodyInterface.RemoveBody(d.bodyID);
				bodyInterface.DestroyBody(d.bodyID);
			}
			d.bActive = false;
		}
	}
}

void ShutdownPhysicsWorld(void)
{
	if (!g_PhysicsInitialized)
		return;

	for (UINT32 i = 0; i < kMaxTrackedDebris; ++i)
	{
		g_TrackedDebris[i].bActive = false;
	}

	g_PhysicsSystem.reset();
	g_JobSystem.reset();
	g_TempAllocator.reset();

	JPH::UnregisterTypes();
	delete JPH::Factory::sInstance;
	JPH::Factory::sInstance = nullptr;

	g_PhysicsInitialized = false;
	DBGC(0, "[JOLT] PhysicsWorld shutdown cleanly.");
}

BOOLEAN IsPhysicsWorldReady(void)
{
	return g_PhysicsInitialized ? TRUE : FALSE;
}

UINT32 PhysicsCreateGrenade(FLOAT fX, FLOAT fY, FLOAT fZ, FLOAT fVelX, FLOAT fVelY, FLOAT fVelZ, FLOAT fRadius)
{
	if (!g_PhysicsInitialized || !g_PhysicsSystem)
		return 0;

	JPH::BodyInterface& bodyInterface = g_PhysicsSystem->GetBodyInterface();

	// Create spherical grenade shape
	JPH::SphereShapeSettings sphereSettings(std::max(0.05f, fRadius));
	JPH::ShapeSettings::ShapeResult shapeResult = sphereSettings.Create();
	if (!shapeResult.IsValid())
		return 0;

	JPH::BodyCreationSettings grenadeSettings(
		shapeResult.Get(),
		JPH::RVec3(fX, fY, fZ),
		JPH::Quat::sIdentity(),
		JPH::EMotionType::Dynamic,
		Layers::MOVING
	);

	grenadeSettings.mRestitution = 0.5f; // Bouncy
	grenadeSettings.mFriction    = 0.4f;
	grenadeSettings.mLinearVelocity = JPH::Vec3(fVelX, fVelY, fVelZ);

	JPH::Body* pBody = bodyInterface.CreateBody(grenadeSettings);
	if (!pBody)
		return 0;

	const JPH::BodyID bodyID = pBody->GetID();
	bodyInterface.AddBody(bodyID, JPH::EActivation::Activate);

	return bodyID.GetIndexAndSequenceNumber();
}

BOOLEAN PhysicsGetBodyTransform(UINT32 uiBodyID, FLOAT* pfX, FLOAT* pfY, FLOAT* pfZ, FLOAT* pfVelX, FLOAT* pfVelY, FLOAT* pfVelZ)
{
	if (!g_PhysicsInitialized || !g_PhysicsSystem || uiBodyID == 0)
		return FALSE;

	JPH::BodyInterface& bodyInterface = g_PhysicsSystem->GetBodyInterface();
	const JPH::BodyID id(uiBodyID);

	if (!bodyInterface.IsAdded(id))
		return FALSE;

	JPH::RVec3 pos = bodyInterface.GetPosition(id);
	JPH::Vec3 vel  = bodyInterface.GetLinearVelocity(id);

	if (pfX) *pfX = (FLOAT)pos.GetX();
	if (pfY) *pfY = (FLOAT)pos.GetY();
	if (pfZ) *pfZ = (FLOAT)pos.GetZ();

	if (pfVelX) *pfVelX = (FLOAT)vel.GetX();
	if (pfVelY) *pfVelY = (FLOAT)vel.GetY();
	if (pfVelZ) *pfVelZ = (FLOAT)vel.GetZ();

	return TRUE;
}

void PhysicsDestroyBody(UINT32 uiBodyID)
{
	if (!g_PhysicsInitialized || !g_PhysicsSystem || uiBodyID == 0)
		return;

	JPH::BodyInterface& bodyInterface = g_PhysicsSystem->GetBodyInterface();
	const JPH::BodyID id(uiBodyID);

	if (bodyInterface.IsAdded(id))
	{
		bodyInterface.RemoveBody(id);
		bodyInterface.DestroyBody(id);
	}
}

void PhysicsSpawnMaterialDebris(INT32 sGridNo, INT32 sEpicenterGridNo, UINT32 uiCount, UINT8 ubMaterial, FLOAT fSpawnHeightM)
{
	if (!g_PhysicsInitialized || !g_PhysicsSystem)
		return;

	JPH::BodyInterface& bodyInterface = g_PhysicsSystem->GetBodyInterface();

	// Convert grid numbers to world coordinates (1 cell = 0.5 meters)
	const float wallX = (float)(sGridNo % 160) * 0.5f;
	const float wallZ = (float)(sGridNo / 160) * 0.5f;

	const float blastX = (float)(sEpicenterGridNo % 160) * 0.5f;
	const float blastZ = (float)(sEpicenterGridNo / 160) * 0.5f;

	float dirX = wallX - blastX;
	float dirZ = wallZ - blastZ;
	float len = std::sqrt(dirX * dirX + dirZ * dirZ);
	if (len > 0.001f) { dirX /= len; dirZ /= len; }
	else              { dirX = ((float)(rand() % 200) - 100.0f) * 0.01f; dirZ = ((float)(rand() % 200) - 100.0f) * 0.01f; }

	uiCount = std::min(uiCount, 16u);

	for (UINT32 i = 0; i < uiCount; ++i)
	{
		float hx = 0.08f + ((i % 3) * 0.03f);
		float hy = 0.05f + ((i % 2) * 0.02f);
		float hz = 0.10f + ((i % 4) * 0.02f);

		JPH::BoxShapeSettings boxShape(JPH::Vec3(hx, hy, hz));
		JPH::ShapeSettings::ShapeResult shapeResult = boxShape.Create();
		if (!shapeResult.IsValid()) continue;

		float spawnY = std::max(0.15f, fSpawnHeightM) + (float)(i % 5) * 0.25f;
		float offsetX = ((float)(rand() % 100) - 50.0f) * 0.006f;
		float offsetZ = ((float)(rand() % 100) - 50.0f) * 0.006f;

		JPH::BodyCreationSettings debrisSettings(
			shapeResult.Get(),
			JPH::RVec3(wallX + offsetX, spawnY, wallZ + offsetZ),
			JPH::Quat::sIdentity(),
			JPH::EMotionType::Dynamic,
			Layers::MOVING
		);

		debrisSettings.mRestitution = (ubMaterial == PHYSICS_MAT_WOOD) ? 0.42f : 0.28f;
		debrisSettings.mFriction    = 0.65f;

		float spreadX = ((float)(rand() % 100) - 50.0f) * 0.025f;
		float spreadZ = ((float)(rand() % 100) - 50.0f) * 0.025f;
		float speed   = 1.1f + (float)(rand() % 22) * 0.1f;
		float upSpeed = (ubMaterial == PHYSICS_MAT_ROOF) ? (0.4f + (float)(rand() % 18) * 0.08f) : (1.8f + (float)(rand() % 28) * 0.1f);
		debrisSettings.mLinearVelocity  = JPH::Vec3(dirX * speed + spreadX, upSpeed, dirZ * speed + spreadZ);
		debrisSettings.mAngularVelocity = JPH::Vec3((float)(rand() % 20) - 10.0f, (float)(rand() % 20) - 10.0f, (float)(rand() % 20) - 10.0f);

		JPH::Body* pBody = bodyInterface.CreateBody(debrisSettings);
		if (pBody)
		{
			JPH::BodyID bid = pBody->GetID();
			bodyInterface.AddBody(bid, JPH::EActivation::Activate);

			TrackedDebris& slot = g_TrackedDebris[g_NextDebrisSlot];
			g_NextDebrisSlot = (g_NextDebrisSlot + 1) % kMaxTrackedDebris;
			if (slot.bActive && bodyInterface.IsAdded(slot.bodyID))
			{
				bodyInterface.RemoveBody(slot.bodyID);
				bodyInterface.DestroyBody(slot.bodyID);
			}
			slot.bodyID     = bid;
			slot.ubMaterial = ubMaterial;
			slot.fSizePx    = 2.2f + (float)(i % 3) * 0.8f;
			slot.fAngle     = (float)(rand() % 628) * 0.01f;
			slot.fAngSpeed  = ((float)(rand() % 100) - 50.0f) * 0.25f;
			slot.fAge       = 0.0f;
			slot.fMaxAge    = 3.5f + (float)(rand() % 15) * 0.1f;
			slot.bActive    = true;
		}
	}
}

void PhysicsSpawnWallDebris(INT32 sWallGridNo, INT32 sEpicenterGridNo, UINT32 uiCount)
{
	PhysicsSpawnMaterialDebris(sWallGridNo, sEpicenterGridNo, uiCount, PHYSICS_MAT_BRICK, 0.8f);
}

UINT32 PhysicsGetActiveDebris(PhysicsDebrisRenderInfo* pOut, UINT32 uiMaxCount)
{
	if (!g_PhysicsInitialized || !g_PhysicsSystem || !pOut || uiMaxCount == 0)
		return 0;

	JPH::BodyInterface& bodyInterface = g_PhysicsSystem->GetBodyInterface();
	UINT32 written = 0;

	for (UINT32 i = 0; i < kMaxTrackedDebris && written < uiMaxCount; ++i)
	{
		const TrackedDebris& d = g_TrackedDebris[i];
		if (!d.bActive) continue;
		if (!bodyInterface.IsAdded(d.bodyID)) continue;

		JPH::RVec3 pos = bodyInterface.GetPosition(d.bodyID);
		FLOAT remain = d.fMaxAge - d.fAge;
		FLOAT alpha = (remain < 0.75f) ? std::max(0.0f, remain / 0.75f) : 1.0f;

		PhysicsDebrisRenderInfo& info = pOut[written++];
		info.fGridX     = (FLOAT)pos.GetX() * 2.0f; // 0.5m per cell -> *2.0
		info.fGridY     = (FLOAT)pos.GetZ() * 2.0f;
		info.fHeightM   = std::max(0.0f, (FLOAT)pos.GetY());
		info.fAngle     = d.fAngle;
		info.fSize      = d.fSizePx;
		info.fAlpha     = alpha;
		info.ubMaterial = d.ubMaterial;
	}
	return written;
}
