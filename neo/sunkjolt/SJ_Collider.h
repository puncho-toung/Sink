#ifndef SJ_COLLIDER_H
#define SJ_COLLIDER_H

#include "SJ_Trace.h"
#include <cstddef>
#include <cstdint>

// No idLib or Jolt objects cross the boundary. All transforms describe the
// native model origin in Doom units and three world-space basis vectors.
struct sjShapeRef_t
{
	unsigned map, index;
};

struct sjCompoundPart_t
{
	sjShapeRef_t shape;      // Solid child trace shape in the same map (index >= 1)
	float        origin[3];  // Part-local origin in Doom units relative to compound model origin
	float        axis[3][3]; // Part-local basis vectors
	unsigned     partId;     // Stable piece ID [0..127], stored in SubShape::mUserData
	unsigned     contents;   // Optional per-part contents mask (0 = inherit edit.contents)
	int          material;   // Optional per-part material ID (-1 = inherit edit.material)
};

enum sjMotion_t { SJ_FIXED, SJ_MOVER, SJ_PROXY, SJ_RIGID };

// Low bits name the registry slot. Upper bits increase on replacement,
// reassignment and slot reuse, including while the clip is disabled.
constexpr unsigned SJ_CLIP_SLOTS = 1u << 16;

struct sjUpdateResult_t
{
	enum status_t { Rejected, Applied, StepFailed } status;
	unsigned slot = ~0u;
	explicit operator bool() const { return status == Applied; }
};

// Pounds, Doom units and seconds. Center and the full inertia tensor about
// that center are model-local. Velocities, force and torque are world-space
// at the COM. Forces last one tick. Pose, velocity and sleep are consumed on
// creation and thereafter only when explicitly requested.
struct sjRigidInput_t
{
	float mass, center[3], inertia[3][3];
	float linear[3], angular[3], gravity[3], force[3], torque[3];
	unsigned mask;
	bool sleeping, resetPose, resetVelocity, setSleep, noContact;
	bool held = false; // Freeze for ungranted ticks. Release consumes velocity and sleep.
	bool moverFrameSleepOk = false; // Opt in when riding a mover with a tracked rest frame.
	bool hasBuoyancyHull = false;
	bool buoyancyOpenTop = false;
	float buoyancyHullMin[3]{ 0.0f, 0.0f, 0.0f };
	float buoyancyHullMax[3]{ 0.0f, 0.0f, 0.0f };
	float buoyancyRimLocalZ = 0.0f;
	float buoyancyInternalLiquidU3 = 0.0f;
};

struct sjRigidPose_t
{
	std::uint64_t serial;
	unsigned spawn, slot;
	float origin[3], axis[3][3], linear[3], angular[3];
	bool sleeping;
};

struct sjRigidContact_t
{
	std::uint64_t serial, otherSerial; // Zero otherSerial denotes the map.
	unsigned spawn, otherSpawn;
	int otherClipId;
	sjMapHit_t hit; // Normal points into self.
	float velocity[3], impulse, approach, energy; // Relative velocity, signed work per point.
	unsigned substep; // Zero based.
	unsigned order; // Canonical source order for equal-approach witnesses.
	bool touching; // Final-substep witness, pair still in the contact cache.
	bool fresh, ccd; // New manifold or CCD strike, and CCD strike respectively.
	int selfPartId = -1;
	int otherPartId = -1;
};

struct sjSleepEvent_t
{
	std::uint64_t serial;
	unsigned spawn, slot;
	bool asleep;
};

struct sjCrushEvent_t
{
	std::uint64_t rigidSerial;
	unsigned rigidSpawn;
	std::uint64_t moverSerial;
	unsigned moverSpawn;
	float squeezeForce;
	float thresholdForce;
};

struct sjActorPush_t
{
	std::uint64_t actorSerial;
	std::uint64_t rigidSerial;
	float dir[3];
	float desiredSpeed;
	float maxForce;
	float bargeImpulse[3];
	float bargePoint[3];
	bool hasPushPoint = false;
	float pushPoint[3]{ 0.0f, 0.0f, 0.0f };
};

struct sjActorWeight_t
{
	std::uint64_t rigidSerial;
	float point[3];
	float force[3];
	bool wakeSupport;
};

struct sjCarryDrive_t
{
	std::uint64_t rigidSerial;
	float targetPos[3];
	float targetAxis[3][3];
	float carrierMass;
	float strengthMod;
	float maxForce;
	float maxSpin;
	float damping;
	bool active;
	float carrierVel[3]{ 0.0f, 0.0f, 0.0f };
};

// Borrowed owner-thread views, valid until the next update or map release.
// An idle tick can return no rows. Contacts are directed, one per witness
// per participating rigid, including both sides of a rigid-rigid collision.
struct sjRigidFrame_t
{
	const sjRigidPose_t* poses = nullptr;
	unsigned numPoses = 0;
	const sjRigidContact_t* contacts = nullptr;
	unsigned numContacts = 0;
	const sjSleepEvent_t* sleepEvents = nullptr;
	unsigned numSleepEvents = 0;
	std::uint64_t totalSleepEventsDropped = 0;
	const sjCrushEvent_t* crushes = nullptr;
	unsigned numCrushes = 0;
};

struct sjColliderEdit_t
{
	std::uint64_t serial;
	unsigned slot, spawn, owner, contents, material; // A zero-contents rigid still integrates and tests its own mask.
	int clipId;
	short group;
	sjMotion_t motion;
	sjShapeRef_t shape; // Zero index withdraws this placement.
	float origin[3], axis[3][3];
	bool continuous;
	const sjRigidInput_t* rigid = nullptr; // Required for live SJ_RIGID edits only.
	std::uint64_t compoundMaskLo = ~std::uint64_t( 0 );
	std::uint64_t compoundMaskHi = ~std::uint64_t( 0 );
	unsigned team = 0;
	std::uint64_t groundSupportSerial = 0;
};

struct sjColliderQuery_t
{
	unsigned mask, pass, passOwner;
	short group;
	std::uint64_t only; // Zero selects every eligible placement.
};

struct sjColliderHit_t
{
	sjMapHit_t hit;
	std::uint64_t serial;
	unsigned spawn, slot, map;
	int clipId;
	int partId = -1;
};

struct sjColliderStats_t
{
	unsigned fixed, movers, proxies, shapes, reused;
	unsigned created, destroyed, targets, snaps, steps;
	unsigned rigids, awake;
	std::uint64_t sleepEventsDropped = 0;
	std::uint64_t capacityWarnings = 0;
};

// Owner thread, between updates. Shapes are immutable and map-local.
// Edits are coalesced and ordered by increasing slot. Step is the sole
// advancing call with live rigids. Update preserves the mover-only path
// when no rigids are present, otherwise it synchronizes without advancing.
bool SJ_TraceCollider( unsigned map, const sjTraceInput_t& input, sjShapeRef_t& shape, const char*& error );
bool SJ_ModelCollider( unsigned map, const sjMapInput_t& input, sjShapeRef_t& shape, const char*& error );
bool SJ_CompoundCollider( unsigned map, const sjCompoundPart_t* parts, unsigned numParts, sjShapeRef_t& shape, const char*& error );
sjUpdateResult_t SJ_UpdateColliders( unsigned map, const sjColliderEdit_t* edits, unsigned count, float hz, const char*& error );
sjUpdateResult_t SJ_StepColliders( unsigned map, const sjColliderEdit_t* edits, unsigned count, float hz, sjRigidFrame_t& frame, const char*& error );
// When provided, mass checks only the mass, center and inertia fields.
bool SJ_CanSimulate( sjShapeRef_t shape, const sjRigidInput_t* mass = nullptr );
bool SJ_ColliderRay( const float start[3], const float end[3], const sjColliderQuery_t& query, sjColliderHit_t& hit );
bool SJ_ColliderStats( sjColliderStats_t& stats );

// WP-AD9 sleep/wake transition queries and overflow hooks.
bool SJ_QueryRigidAsleep( std::uint64_t serial, bool& asleep );
std::uint64_t SJ_GetSleepEventsDropped();
void SJ_TestAdvanceSleepEventsDropped( std::uint64_t delta );

// SJ2/SJ3 actor push motor, sleep-guarded standing weight, and HL2 carry servo.
bool SJ_QueueActorPush( unsigned map, const sjActorPush_t& push );
bool SJ_QueueActorWeight( unsigned map, const sjActorWeight_t& weight );
void SJ_ClearActorActions( unsigned map );
bool SJ_SetCarryDrive( unsigned map, const sjCarryDrive_t& drive );
void SJ_ClearCarryDrive( unsigned map, std::uint64_t rigidSerial );
bool SJ_CanLiftRigid( std::uint64_t rigidSerial, float carrierMass, float strengthMod );

// SJ4-B Jolt polyhedral buoyancy & current drag probe (POD, Doom units & seconds).
struct sjFluidProbe_t
{
	float surfaceZ = -1.0e30f;
	float floorZ = -1.0e30f;
	float relDensity = 1.0f;      // 1.0 = water (0.0361273 lb/u^3 = 1000 kg/m^3)
	float velocity[3]{ 0.0f, 0.0f, 0.0f };
	float linearDrag = 0.8f;
	float angularDrag = 0.4f;
	bool hasFluid = false;
	bool hasActiveBounds = false;
	float activeBoundsMin[3]{ 0.0f, 0.0f, 0.0f };
	float activeBoundsMax[3]{ 0.0f, 0.0f, 0.0f };
	float wetFraction = 1.0f;
	bool hasWetCentroid = false;
	float wetCentroid[2]{ 0.0f, 0.0f };
};
typedef bool ( *sjFluidQueryFn_t )( const float worldBoundsMin[3], const float worldBoundsMax[3], sjFluidProbe_t& outProbe, void* user );
void SJ_SetFluidQueryCallback( unsigned map, sjFluidQueryFn_t fn, void* user );
void SJ_SetFluidQueryStamp( unsigned map, std::uint64_t stamp );
void SJ_SeedFluidSleepState( unsigned map );

// SJ2 deterministic state snapshot / restore. Pass buffer == nullptr to query outSize.
bool SJ_SaveStateBlob( unsigned map, std::uint8_t* buffer, std::size_t capacity, std::size_t& outSize );
bool SJ_SaveStateBlobStream( unsigned map, void ( *sink )( const void* data, std::size_t size, void* user ), void* user );
bool SJ_RestoreStateBlob( unsigned map, const std::uint8_t* data, std::size_t size, const char*& error );

#endif
