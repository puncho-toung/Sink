#ifndef SJ_RAGDOLL_H
#define SJ_RAGDOLL_H

#include "SJ_Collider.h"
#include <cstdint>

// Pure POD boundary for SJ5 Jolt Ragdolls (no idLib or Jolt headers).
// All transforms, masses, and impulses use Doom units (lb, u, s) with row-major 3x3 basis matrices,
// matching SJ_Collider.h. Conversion to/from SI and Jolt column-major frames happens inside SJ_Ragdoll.cpp.

constexpr unsigned SJ_RAGDOLL_MAX_PARTS = 32u;
constexpr unsigned SJ_RAGDOLL_MAX_JOINTS = 32u;
constexpr std::uint64_t SJ_USERDATA_RAGDOLL_BIT = ( 1ULL << 63 );

enum sjRagdollJointType_t
{
	SJ_JOINT_FIXED = 0,
	SJ_JOINT_HINGE = 1,
	SJ_JOINT_SWINGTWIST = 2
};

enum sjRagdollShapeType_t
{
	SJ_RSHAPE_TRACE = 0,
	SJ_RSHAPE_CAPSULE = 1,
	SJ_RSHAPE_BOX = 2
};

struct sjRagdollPartDef_t
{
	sjRagdollShapeType_t shapeType = SJ_RSHAPE_BOX;
	sjShapeRef_t traceShape{};
	float halfHeight = 4.0f;			// Doom units (capsule cylinder half-height)
	float radius = 4.0f;				// Doom units (capsule radius)
	float halfExtents[3] = { 4.0f, 4.0f, 4.0f };	// Doom units (box half-extents)
	float mass = 10.0f;					// pounds
	float centerOfMass[3] = { 0.0f, 0.0f, 0.0f };	// body-local COM offset (Doom units)
	float bindOrigin[3] = { 0.0f, 0.0f, 0.0f };		// bind-pose world origin (Doom units)
	float bindAxis[3][3] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };
	int parentIdx = -1;					// -1 for root part
	bool selfCollide = true;
	bool linearCast = false;			// true for torso/pelvis CCD
};

struct sjRagdollJointDef_t
{
	sjRagdollJointType_t type = SJ_JOINT_SWINGTWIST;
	int parentIdx = 0;
	int childIdx = 1;
	float anchor[3] = { 0.0f, 0.0f, 0.0f };			// bind-pose world anchor (Doom units)
	float twistAxis[3] = { 1.0f, 0.0f, 0.0f };		// swing-twist primary axis OR hinge axis (world bind space)
	float planeAxis[3] = { 0.0f, 1.0f, 0.0f };		// swing-twist plane axis OR hinge ref axis (world bind space)
	float twistAxis2[3] = { 1.0f, 0.0f, 0.0f };		// child-side twist/shaft axis (world bind space, used when useSeparateChildAxes)
	float planeAxis2[3] = { 0.0f, 1.0f, 0.0f };		// child-side plane axis (world bind space, used when useSeparateChildAxes)
	float normalHalfConeRad = 0.785398f;			// swing-twist normal half cone (radians)
	float planeHalfConeRad = 0.785398f;				// swing-twist plane half cone (radians)
	float twistMinRad = -0.436332f;					// swing-twist min twist OR hinge min angle (radians)
	float twistMaxRad = 0.436332f;					// swing-twist max twist OR hinge max angle (radians)
	float viscousDamping = 5.0f;					// MassNormalizedStiffnessAndDamping damping (1/s)
	float toneStiffness = 28.0f;					// initial death muscle-tone stiffness (1/s^2), decays to 0
	float toneTorqueCapNm = 0.0f;					// <= 0 = auto biological ceiling; > 0 = explicit N*m cap
	float passiveTorqueCapNm = 0.0f;				// <= 0 = auto passive viscous ceiling; > 0 = explicit N*m cap
	bool pyramidSwing = false;						// true for Pyramid swing limits, false for Cone
	bool useSeparateChildAxes = false;				// CORR-4: separate parent cone frame and child shaft frame
};

struct sjRagdollDef_t
{
	std::uint64_t defHash = 0;
	unsigned numParts = 0;
	unsigned numJoints = 0;
	sjRagdollPartDef_t parts[SJ_RAGDOLL_MAX_PARTS]{};
	sjRagdollJointDef_t joints[SJ_RAGDOLL_MAX_JOINTS]{};
	bool selfCollision = true;
	float friction = 0.65f;
	float restitution = 0.05f;
	float linearDamping = 0.05f;
	float angularDamping = 0.08f;
};

struct sjRagdollPartPose_t
{
	float origin[3] = { 0.0f, 0.0f, 0.0f };
	float axis[3][3] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };
	float linear[3] = { 0.0f, 0.0f, 0.0f };
	float angular[3] = { 0.0f, 0.0f, 0.0f };
};

struct sjRagdollCreate_t
{
	unsigned defIndex = 0;
	std::uint64_t entityTag = 0;		// caller-owned identifier (e.g. spawnId)
	unsigned clipMask = 0;
	unsigned contents = 0;
	float toneDurationSec = 0.30f;
	float jointDampingScale = 1.0f;
	float initialActiveTime = 0.0f;
	bool startSleeping = false;
	unsigned numParts = 0;
	const sjRagdollPartPose_t* initialPoses = nullptr;
};

struct sjRagdollImpulse_t
{
	int hitPartIdx = 0;
	float point[3] = { 0.0f, 0.0f, 0.0f };
	float dir[3] = { 1.0f, 0.0f, 0.0f };
	float mag = 0.0f;					// lb*u/s
	float spread = 0.5f;				// [0..1] whole-ragdoll vs hit-part split
	float maxDeltaV = 600.0f;			// u/s (0 = uncapped)
	float maxDeltaW = 20.0f;			// rad/s (0 = uncapped)
};

struct sjRagdollImpact_t
{
	bool valid = false;
	int partIdx = 0;
	unsigned otherSpawn = 0;
	int otherClipId = 0;
	int otherPartId = -1;
	sjMapHit_t hit{};
	float velocity[3] = { 0.0f, 0.0f, 0.0f };
	float impulse = 0.0f;
	float approach = 0.0f;
};

struct sjRagdollPublished_t
{
	unsigned handle = 0;
	std::uint64_t entityTag = 0;
	unsigned numParts = 0;
	bool sleeping = false;
	bool moved = false;
	float activeTime = 0.0f;
	const sjRagdollPartPose_t* parts = nullptr;
	sjRagdollImpact_t impact{};
};

struct sjRagdollFrame_t
{
	const sjRagdollPublished_t* ragdolls = nullptr;
	unsigned numRagdolls = 0;
	unsigned activeCount = 0;
	unsigned totalCount = 0;
};

bool SJ_RegisterRagdollDef( unsigned map, const sjRagdollDef_t& def, unsigned& outDefIndex, const char*& error );
bool SJ_CreateRagdoll( unsigned map, const sjRagdollCreate_t& create, unsigned& outHandle, const char*& error );
void SJ_DestroyRagdoll( unsigned map, unsigned handle );
bool SJ_SetRagdollPose( unsigned map, unsigned handle, const sjRagdollPartPose_t* poses, unsigned numParts, bool wake );
bool SJ_QueueRagdollImpulse( unsigned map, unsigned handle, const sjRagdollImpulse_t& impulse );
bool SJ_WakeRagdoll( unsigned map, unsigned handle );
bool SJ_PutRagdollToRest( unsigned map, unsigned handle );
bool SJ_SetRagdollImpactEnabled( unsigned map, unsigned handle, bool enabled );
bool SJ_QueryRagdollFrame( unsigned map, sjRagdollFrame_t& outFrame );
unsigned SJ_GetActiveRagdollCount( unsigned map );
bool SJ_SetRagdollMasks( unsigned map, unsigned handle, unsigned clipMask, unsigned contents );
bool SJ_SetRagdollVelocity( unsigned map, unsigned handle, int partIdx, const float linear[3], const float angular[3], bool setLinear, bool setAngular );
bool SJ_SetRagdollGravityFactor( unsigned map, unsigned handle, float gravityFactor );
bool SJ_SetRagdollHeld( unsigned map, unsigned handle, bool held );
void SJ_SetRagdollDefaultGravity( unsigned map, const float gravity[3] );
void SJ_SetRagdollSettleTime( unsigned map, float settleTimeSec );
bool SJ_GetRagdollDefPartMasses( unsigned map, unsigned defIndex, float* outMassesLb, unsigned maxParts, unsigned& outCount );
bool SJ_SetRagdollPartMass( unsigned map, unsigned handle, int partIdx, float massLb );

#endif
