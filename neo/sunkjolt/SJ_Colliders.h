#ifndef SJ_COLLIDERS_H
#define SJ_COLLIDERS_H

#include "SJ_Collider.h"
#include "SJ_Ragdoll.h"
#include "SJ_TraceShape.h"
#include <Jolt/Physics/Body/MotionProperties.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Constraints/Constraint.h>
#include <Jolt/Physics/PhysicsStepListener.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class idSJColliders;

class idSJRagdollManager
{
public:
	bool RegisterDef( const idSJColliders& owner, unsigned map, const sjRagdollDef_t& def, unsigned& outDefIndex, const char*& error );
	bool Create( JPH::PhysicsSystem& physics, const sjRagdollCreate_t& create, unsigned& outHandle, const char*& error );
	void Destroy( JPH::PhysicsSystem& physics, idSJColliders& owner, unsigned handle );
	bool SetPose( JPH::PhysicsSystem& physics, idSJColliders& owner, unsigned handle, const sjRagdollPartPose_t* poses, unsigned numParts, bool wake );
	bool QueueImpulse( JPH::PhysicsSystem& physics, unsigned handle, const sjRagdollImpulse_t& impulse );
	bool Wake( JPH::PhysicsSystem& physics, unsigned handle );
	bool PutToRest( JPH::PhysicsSystem& physics, unsigned handle );
	bool SetImpactEnabled( unsigned handle, bool enabled );
	bool SetMasks( JPH::PhysicsSystem& physics, idSJColliders& owner, unsigned handle, unsigned clipMask, unsigned contents );
	bool SetVelocity( JPH::PhysicsSystem& physics, unsigned handle, int partIdx, const float linear[3], const float angular[3], bool setLinear, bool setAngular );
	bool SetGravityFactor( JPH::PhysicsSystem& physics, unsigned handle, float gravityFactor );
	bool SetHeld( JPH::PhysicsSystem& physics, unsigned handle, bool held );
	void PreStep( JPH::PhysicsSystem& physics, float dt );
	void Publish( const JPH::PhysicsSystem& physics, const idSJColliders& owner, const idSJWorldMesh* ground, bool collectImpacts );
	void QueryFrame( const JPH::PhysicsSystem& physics, const idSJColliders& owner, const idSJWorldMesh* ground, sjRagdollFrame_t& outFrame );
	unsigned ActiveCount( const JPH::PhysicsSystem& physics ) const;
	unsigned TotalCount() const { return liveCount; }
	bool HasAny() const { return liveCount != 0; }
	bool OwnsConstraint( const JPH::Constraint* constraint ) const;
	unsigned ContentsForBody( const JPH::Body& body ) const;
	bool BodyContactInfo( const JPH::Body& body, unsigned& outSpawn, int& outClipId, unsigned& outContents ) const;
	void WakeByBody( JPH::PhysicsSystem& physics, const JPH::Body& body, unsigned triggerContents, unsigned triggerSpawn = 0u, unsigned triggerOwner = 0u );
	JPH::ValidateResult ValidateContact( const JPH::Body& a, const JPH::Body& b, const JPH::CollideShapeResult& hit,
		const idSJColliders& owner, const idSJWorldMesh* ground ) const;
	void Clear( JPH::PhysicsSystem& physics );

private:
	struct jointMotorMeta_t
	{
		sjRagdollJointType_t type = SJ_JOINT_FIXED;
		float viscousDamping = 0.0f;
		float toneStiffness = 0.0f;
	};
	struct def_t
	{
		std::uint64_t defHash = 0;
		unsigned numParts = 0;
		bool singleIsland = false;
		JPH::Ref<JPH::RagdollSettings> settings;
		unsigned partToJolt[SJ_RAGDOLL_MAX_PARTS]{};
		unsigned joltToPart[SJ_RAGDOLL_MAX_PARTS]{};
		std::vector<jointMotorMeta_t> constraintMeta;
	};
	struct instance_t
	{
		bool alive = false;
		unsigned handle = 0;
		unsigned defIndex = 0;
		unsigned numParts = 0;
		std::uint64_t entityTag = 0;
		unsigned clipMask = 0;
		unsigned contents = 0;
		float toneDurationSec = 0.0f;
		float toneElapsed = 0.0f;
		bool toneActive = false;
		float jointDampingScale = 1.0f;
		float settleTimeSec = 5.0f;
		bool impactEnabled = true;
		bool hasPublishedOnce = false;
		bool wasPublishedSleeping = false;
		bool activeAtStepStart = false;
		bool held = false;
		bool wasActiveBeforeHold = false;
		bool pendingMoved = false;
		float lastActiveTime = 0.0f;
		JPH::Ref<JPH::Ragdoll> ragdoll;
		sjRagdollImpact_t pendingImpact{};
		float pendingImpactScore = 0.0f;
		sjRagdollPartPose_t cachedPoses[SJ_RAGDOLL_MAX_PARTS]{};
		JPH::Vec3 prevOrigins[SJ_RAGDOLL_MAX_PARTS];
		JPH::Quat prevQuats[SJ_RAGDOLL_MAX_PARTS];
		JPH::Vec3 savedLinear[SJ_RAGDOLL_MAX_PARTS];
		JPH::Vec3 savedAngular[SJ_RAGDOLL_MAX_PARTS];
		JPH::MotionProperties::SJSupport savedSJ[SJ_RAGDOLL_MAX_PARTS]{};
	};

	instance_t* FindByHandle( unsigned handle );
	const instance_t* FindByBody( const JPH::Body& body ) const;
	instance_t* FindByBodyMutable( const JPH::Body& body );
	bool IsInstanceActive( const JPH::BodyLockInterfaceNoLock& locks, const instance_t& inst ) const;
	void ResetPartSleepState( JPH::PhysicsSystem& physics, const instance_t& inst ) const;
	void WakeNeighborsForRagdoll( JPH::PhysicsSystem& physics, idSJColliders& owner, const instance_t& inst );

	std::vector<def_t> defs;
	std::unordered_map<std::uint64_t, unsigned> defHashMap;
	std::vector<instance_t> instances;
	std::vector<unsigned> freeSlots;
	std::unordered_map<unsigned, unsigned> handleToSlot;
	std::unordered_set<const JPH::Constraint*> ownedConstraints;
	std::vector<sjRagdollPublished_t> published;
	unsigned publishedActiveCount = 0;
	unsigned publishedTotalCount = 0;
	unsigned liveCount = 0;
	unsigned nextHandle = 0;
	JPH::CollisionGroup::GroupID nextGroupID = 0;
	bool publishedDirty = false;
};

class idSJColliders final : private JPH::ContactListener, private JPH::PhysicsStepListener
{
public:
	void Attach( idSJWorld& world, const idSJWorldMesh& mesh );
	bool CanSimulate( unsigned index, const sjRigidInput_t* mass = nullptr ) const;
	bool Trace( const sjTraceInput_t& input, unsigned& index, const char*& error );
	bool Model( const sjMapInput_t& input, JPH::JobSystem* jobs, unsigned& index, const char*& error );
	sjUpdateResult_t Apply( idSJWorld& world, idSJRuntime& runtime, unsigned map, const sjColliderEdit_t* edits, unsigned count, float hz, const char*& error, sjRigidFrame_t* frame = nullptr );
	bool Ray( const idSJWorld& world, const float start[3], const float end[3], const sjColliderQuery_t& query, sjColliderHit_t& hit ) const;
	const sjColliderStats_t& Stats() const { return stats; }

	// WP-AD9 sleep/wake queries and overflow hooks.
	bool QueryRigidAsleep( const JPH::PhysicsSystem& physics, std::uint64_t serial, bool& asleep ) const;
	std::uint64_t SleepEventsDropped() const { return sleepEventsDropped; }
	void TestAdvanceSleepEventsDropped( std::uint64_t delta );

	// SJ2/SJ3 actor push motor, sleep-guarded standing weight, and HL2 carry servo.
	bool QueueActorPush( const sjActorPush_t& push );
	bool QueueActorWeight( const sjActorWeight_t& weight );
	void ClearActorActions();
	bool SetCarryDrive( JPH::PhysicsSystem& physics, const sjCarryDrive_t& drive );
	void ClearCarryDrive( JPH::PhysicsSystem& physics, std::uint64_t rigidSerial );
	bool CanLiftRigid( std::uint64_t rigidSerial, float carrierMass, float strengthMod ) const;

	// SJ2 deterministic state snapshot / restore.
	bool BuildStateBlob( const JPH::PhysicsSystem& physics, std::vector<std::uint8_t>& outBlob ) const;
	bool SaveStateBlob( const JPH::PhysicsSystem& physics, std::uint8_t* buffer, std::size_t capacity, std::size_t& outSize ) const;
	bool SaveStateBlobStream( const JPH::PhysicsSystem& physics, void ( *sink )( const void* data, std::size_t size, void* user ), void* user ) const;
	bool RestoreStateBlob( JPH::PhysicsSystem& physics, JPH::BodyID groundBody, const std::uint8_t* data, std::size_t size, const char*& error );

	// SJ5 Jolt Ragdoll manager access and stepping wrapper.
	idSJRagdollManager& Ragdolls() { return ragdolls; }
	const idSJRagdollManager& Ragdolls() const { return ragdolls; }
	const idSJWorldMesh* Ground() const { return ground; }
	void SetDefaultGravity( JPH::PhysicsSystem& physics, const float gravity[3] );
	const JPH::Shape* FindTraceShape( unsigned map, sjShapeRef_t ref ) const;
	void ClearRagdolls( JPH::PhysicsSystem& physics ) { ragdolls.Clear( physics ); }
	sjUpdateResult_t StepWithRagdolls( idSJWorld& world, idSJRuntime& runtime, unsigned map, const sjColliderEdit_t* edits, unsigned count, float hz, const char*& error, sjRigidFrame_t* frame = nullptr );

private:
	friend class idSJRagdollManager;
	static constexpr unsigned kMaxSleepEvents = 16384u;

	struct asset_t
	{
		std::unique_ptr<idSJTraceShape> trace;
		std::unique_ptr<idSJWorldMesh> model;
		const JPH::Shape* Shape() const { return trace ? trace->Shape() : model->Shape(); }
	};
	struct slot_t
	{
		JPH::BodyID body;
		sjColliderEdit_t edit{};
		sjRigidInput_t rigid{};
		float inertiaUnit = 1.0f;
		bool wakeOnRelease = false;
		bool reportedAsleep = false;
		bool sleepTracked = false;
		bool sleepPending = false;
		bool sleepPoseReset = false;
		bool carried = false;
	};
	struct pending_t
	{
		JPH::Vec3 position;
		JPH::Quat rotation;
		JPH::Body* created = nullptr;
		float inertiaUnit = 1.0f;
		bool create = false, moved = false, wake = false, invalidate = false, keepVelocity = false;
		bool freshRigid = false;
	};
	struct carryEntry_t
	{
		sjCarryDrive_t drive{};
		JPH::Vec3 targetPosSI = JPH::Vec3::sZero();
		JPH::Quat targetQuat = JPH::Quat::sIdentity();
	};
	struct crushWitness_t
	{
		unsigned rigidSlot;
		unsigned substep;
		JPH::Vec3 normal;
		float impulse;
		bool isMover;
		std::uint64_t moverSerial;
		unsigned moverSpawn;
		JPH::BodyID otherID;
	};
	struct keyHash_t
	{
		size_t operator()( const std::vector<unsigned>& key ) const;
	};
	const slot_t* Find( const JPH::Body& body ) const;
	JPH::ValidateResult OnContactValidate( const JPH::Body& a, const JPH::Body& b, JPH::RVec3Arg base, const JPH::CollideShapeResult& hit ) override;
	void OnContactAdded( const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold, JPH::ContactSettings& ioSettings ) override;
	void OnContactPersisted( const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold, JPH::ContactSettings& ioSettings ) override;
	void ApplyContactSettings( const JPH::Body& a, const JPH::Body& b, JPH::ContactSettings& ioSettings ) const;
	void OnStep( const JPH::PhysicsStepListenerContext& context ) override;
	void SetGravity( JPH::PhysicsSystem& physics );
	void SyncStepListener( JPH::PhysicsSystem& physics );
	void MarkSleepCandidate( unsigned slotIdx );
	void MarkActiveRigids( const JPH::PhysicsSystem& physics );
	void CollectSleepEvents( const JPH::PhysicsSystem& physics, sjRigidFrame_t& frame );
	void RemoveCarryEntry( JPH::PhysicsSystem& physics, std::uint64_t rigidSerial );
	bool ApplyActorActions( JPH::PhysicsSystem& physics, std::vector<JPH::Ref<JPH::Constraint>>& transientConstraints );
	void Publish( const JPH::PhysicsSystem& physics, sjRigidFrame_t& frame, unsigned substeps );
	void WakeNeighbors( JPH::PhysicsSystem& physics, const slot_t& s );
	bool PrepareRigid( const sjColliderEdit_t& e, const slot_t* old, pending_t& p ) const;
	bool PreflightEdits( const JPH::PhysicsSystem& physics, unsigned map, const sjColliderEdit_t* edits, unsigned count, const char*& error, unsigned& failSlot ) const;
	void CreateRigid( const JPH::PhysicsSystem& physics, JPH::BodyCreationSettings& settings, const sjColliderEdit_t& e, const slot_t& old, pending_t& p ) const;
	void UpdateRigid( JPH::PhysicsSystem& physics, const sjColliderEdit_t& e, const pending_t& p, bool emitInitialSleep );

	const idSJWorldMesh* ground = nullptr;
	idSJRagdollManager ragdolls;
	std::vector<unsigned> rigids, customGravity;
	std::vector<sjRigidPose_t> poses;
	std::vector<sjRigidContact_t> contacts;
	std::vector<sjSleepEvent_t> sleepEvents;
	std::vector<sjCrushEvent_t> crushes;
	std::vector<crushWitness_t> witnesses;
	std::vector<unsigned> sleepCandidates;
	std::vector<sjActorPush_t> queuedPushes;
	std::vector<sjActorWeight_t> queuedWeights;
	std::vector<carryEntry_t> carryDrives;
	std::vector<JPH::BodyID> neighbors;
	std::unordered_map<std::vector<unsigned>, unsigned, keyHash_t> traces;
	std::vector<asset_t> assets;
	std::vector<slot_t> slots;
	std::vector<pending_t> pending;
	std::vector<JPH::BodyID> insertions;
	sjColliderStats_t stats{};
	JPH::Vec3 defaultGravitySI = JPH::Vec3( 0.0f, 0.0f, -27.0764f );
	std::uint64_t sleepEventsDropped = 0;
	float lastHz = 60.0f;
	bool stepListenerActive = false;
};

#endif
