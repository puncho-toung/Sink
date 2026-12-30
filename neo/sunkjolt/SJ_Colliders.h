#ifndef SJ_COLLIDERS_H
#define SJ_COLLIDERS_H

#include "SJ_Collider.h"
#include "SJ_Ragdoll.h"
#include "SJ_TraceShape.h"
#include <Jolt/Physics/Body/MotionProperties.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/Shape/MutableCompoundShape.h>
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
	bool GetDefPartMasses( unsigned defIndex, float* outMassesLb, unsigned maxParts, unsigned& outCount ) const;
	bool SetPartMass( JPH::PhysicsSystem& physics, unsigned handle, int partIdx, float massLb );
	void ApplyFluidBuoyancy( JPH::PhysicsSystem& physics, sjFluidQueryFn_t fluidQueryFn, void* fluidQueryUser, JPH::Vec3Arg defaultGravitySI, float dt );
	void WakeSleepingInFluid( JPH::PhysicsSystem& physics, sjFluidQueryFn_t fluidQueryFn, void* fluidQueryUser );
	void SeedFluidSleepState( const JPH::PhysicsSystem& physics, sjFluidQueryFn_t fluidQueryFn, void* fluidQueryUser );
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
		float toneTorqueCapNm = 0.0f;
		float passiveTorqueCapNm = 0.0f;
	};
	struct def_t
	{
		std::uint64_t defHash = 0;
		unsigned numParts = 0;
		bool singleIsland = false;
		bool selfCollision = true;
		JPH::Ref<JPH::RagdollSettings> settings;
		unsigned partToJolt[SJ_RAGDOLL_MAX_PARTS]{};
		unsigned joltToPart[SJ_RAGDOLL_MAX_PARTS]{};
		std::vector<jointMotorMeta_t> constraintMeta;
	};
	struct alignas( 64 ) ragdollFilter_t
	{
		std::uint64_t entityTag = 0;
		unsigned clipMask = 0;
		unsigned contents = 0;
		unsigned generation = 0;
		bool alive = false;
		bool selfCollide = true;
		bool impactEnabled = true;
		bool activeAtStepStart = false;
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
		bool impactEnabled = true;
		bool hasPublishedOnce = false;
		bool wasPublishedSleeping = false;
		bool activeAtStepStart = false;
		bool held = false;
		bool wasActiveBeforeHold = false;
		bool pendingMoved = false;
		float lastActiveTime = 0.0f;
		float lastFluidSurfaceZ = -1.0e30f;
		float lastFluidVel[3]{ 0.0f, 0.0f, 0.0f };
		bool hadFluidLastStep = false;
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
	void SyncFilterActive( unsigned slotIdx, bool active );
	bool IsInstanceActive( const JPH::BodyLockInterfaceNoLock& locks, const instance_t& inst ) const;
	void ResetPartSleepState( JPH::PhysicsSystem& physics, const instance_t& inst ) const;
	void WakeNeighborsForRagdoll( JPH::PhysicsSystem& physics, idSJColliders& owner, const instance_t& inst );

	std::vector<def_t> defs;
	std::unordered_map<std::uint64_t, unsigned> defHashMap;
	std::vector<instance_t> instances;
	std::vector<ragdollFilter_t> filterTable;
	std::vector<unsigned> freeSlots;
	std::unordered_map<unsigned, unsigned> handleToSlot;
	std::unordered_set<const JPH::Constraint*> ownedConstraints;
	std::vector<sjRagdollPublished_t> published;
	unsigned publishedActiveCount = 0;
	unsigned publishedTotalCount = 0;
	unsigned liveCount = 0;
	unsigned heldCount = 0;
	unsigned nextHandle = 0;
	JPH::CollisionGroup::GroupID nextGroupID = 0;
	bool publishedDirty = false;
	bool anyKnownActive = false;
	bool anyToneActive = false;
	bool allPublishedStablyAsleep = false;
};

class idSJColliders final : private JPH::ContactListener, private JPH::PhysicsStepListener
{
public:
	void Attach( idSJWorld& world, const idSJWorldMesh& mesh );
	bool CanSimulate( unsigned index, const sjRigidInput_t* mass = nullptr ) const;
	bool Trace( const sjTraceInput_t& input, unsigned& index, const char*& error );
	bool Model( const sjMapInput_t& input, JPH::JobSystem* jobs, unsigned& index, const char*& error );
	bool Compound( unsigned map, const sjCompoundPart_t* parts, unsigned numParts, unsigned& index, const char*& error );
	sjUpdateResult_t Apply( idSJWorld& world, idSJRuntime& runtime, unsigned map, const sjColliderEdit_t* edits, unsigned count, float hz, const char*& error, sjRigidFrame_t* frame = nullptr, bool skipPreflight = false );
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
	bool ShouldSaveBody( const JPH::Body& inBody ) const;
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
	void SetFluidQueryCallback( JPH::PhysicsSystem& physics, sjFluidQueryFn_t fn, void* user );
	void SetFluidQueryStamp( std::uint64_t stamp ) { fluidQueryStamp = stamp; }
	void SeedFluidSleepState( const JPH::PhysicsSystem& physics );
	sjUpdateResult_t StepWithRagdolls( idSJWorld& world, idSJRuntime& runtime, unsigned map, const sjColliderEdit_t* edits, unsigned count, float hz, const char*& error, sjRigidFrame_t* frame = nullptr );

private:
	friend class idSJRagdollManager;
	static constexpr unsigned kMaxSleepEvents = 16384u;

	struct compoundPart_t
	{
		unsigned traceAssetIndex;
		JPH::Vec3 posSI;
		JPH::Quat rot;
		unsigned partId;
		unsigned contents;
		int material;
	};
	struct compoundAsset_t
	{
		std::vector<compoundPart_t> parts;
		JPH::RefConst<JPH::MutableCompoundShape> templateShape;
		std::uint64_t allMaskLo = 0, allMaskHi = 0;
		unsigned unionPartContents = 0;
		std::int16_t partIndexById[128]{};
	};
	struct compoundDecoded_t
	{
		const compoundPart_t* part = nullptr;
		const idSJTraceShape* childTrace = nullptr;
		JPH::SubShapeID remainder;
		unsigned partId = 0;
		unsigned contents = 0;
		unsigned material = 0;
	};
	struct asset_t
	{
		std::unique_ptr<idSJTraceShape> trace;
		std::unique_ptr<idSJWorldMesh> model;
		std::unique_ptr<compoundAsset_t> compound;
		const JPH::Shape* Shape() const { return trace ? trace->Shape() : ( model ? model->Shape() : compound->templateShape.GetPtr() ); }
	};
	struct slot_t
	{
		JPH::BodyID body;
		sjColliderEdit_t edit{};
		sjRigidInput_t rigid{};
		float inertiaUnit = 1.0f;
		float lastFluidSurfaceZ = -1.0e30f;
		float lastFluidVel[3]{ 0.0f, 0.0f, 0.0f };
		float floatEquilTimer = 0.0f;
		float carryContactShare = 0.0f;
		bool hadFluidLastStep = false;
		bool wakeOnRelease = false;
		bool reportedAsleep = false;
		bool sleepTracked = false;
		bool sleepPending = false;
		bool sleepPoseReset = false;
		bool carried = false;
		bool compoundEmpty = false;
		bool movedThisStep = false;
	};
	struct pending_t
	{
		JPH::Vec3 position;
		JPH::Quat rotation;
		JPH::Body* created = nullptr;
		JPH::RefConst<JPH::MutableCompoundShape> compoundShape;
		float inertiaUnit = 1.0f;
		unsigned compoundActiveCount = 0;
		bool create = false, retire = false, moved = false, wake = false, invalidate = false, keepVelocity = false;
		bool freshRigid = false, compoundMaskChanged = false, massPropsChanged = false;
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
		bool otherDynamic;
		unsigned otherSlot;
		std::uint64_t moverSerial;
		unsigned moverSpawn;
		JPH::BodyID otherID;
	};
	struct crushFace_t
	{
		JPH::Vec3 normal;
		float impulse;
		bool isMover;
		bool otherDynamic;
		unsigned otherSlot;
		std::uint64_t moverSerial;
		unsigned moverSpawn;
		JPH::BodyID otherID;
	};
	struct contactSortKey_t
	{
		std::uint64_t serial;
		std::uint64_t otherSerial;
		float approach;
		unsigned order;
		unsigned idx;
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
	void WakeSleepingFluids( JPH::PhysicsSystem& physics );
	void DrainPendingFloatSleepSlots( JPH::PhysicsSystem& physics );
	void MarkSleepCandidate( unsigned slotIdx );
	void MarkActiveRigids( const JPH::PhysicsSystem& physics );
	void CollectSleepEvents( const JPH::PhysicsSystem& physics, sjRigidFrame_t& frame );
	void RemoveCarryEntry( JPH::PhysicsSystem& physics, std::uint64_t rigidSerial );
	bool ApplyActorActions( JPH::PhysicsSystem& physics, std::vector<JPH::Ref<JPH::Constraint>>& transientConstraints );
	void Publish( const JPH::PhysicsSystem& physics, sjRigidFrame_t& frame, unsigned substeps );
	static JPH::ObjectLayer ObjectLayerFor( sjMotion_t motion, bool prescribed )
	{
		return motion == SJ_RIGID ? SJ_MOVING : ( motion == SJ_FIXED ? SJ_STATIC : ( prescribed ? SJ_PRESCRIBED : SJ_STATIC ) );
	}
	void WakeNeighbors( JPH::PhysicsSystem& physics, const slot_t& s );
	void WakeNeighborsInBox( JPH::PhysicsSystem& physics, const slot_t& s, const JPH::AABox& bounds );
	void WakeNeighborsInList( JPH::PhysicsSystem& physics, const slot_t& s, unsigned triggerContents );
	void WakeRemovedCompoundParts( JPH::PhysicsSystem& physics, const slot_t& s, const compoundAsset_t& comp,
		std::uint64_t oldEffLo, std::uint64_t oldEffHi, std::uint64_t newEffLo, std::uint64_t newEffHi );
	static unsigned Popcount64( std::uint64_t x )
	{
		x -= ( x >> 1 ) & std::uint64_t( 0x5555555555555555ULL );
		x = ( x & std::uint64_t( 0x3333333333333333ULL ) ) + ( ( x >> 2 ) & std::uint64_t( 0x3333333333333333ULL ) );
		x = ( x + ( x >> 4 ) ) & std::uint64_t( 0x0F0F0F0F0F0F0F0FULL );
		return unsigned( ( x * std::uint64_t( 0x0101010101010101ULL ) ) >> 56 );
	}
	static unsigned CountActiveCompoundParts( const compoundAsset_t& comp, std::uint64_t maskLo, std::uint64_t maskHi )
	{
		return Popcount64( maskLo & comp.allMaskLo ) + Popcount64( maskHi & comp.allMaskHi );
	}
	JPH::RefConst<JPH::MutableCompoundShape> BuildFilteredCompound( const compoundAsset_t& comp, std::uint64_t maskLo, std::uint64_t maskHi, unsigned& outActiveCount ) const;
	bool DecodeCompoundSubShape( const slot_t& s, const JPH::Shape* bodyShape, JPH::SubShapeID subId, compoundDecoded_t& out ) const;
	bool PrepareRigid( const sjColliderEdit_t& e, const slot_t* old, pending_t& p, bool skipValidation = false ) const;
	bool UpdateRigidMassProperties( JPH::PhysicsSystem& physics, slot_t& s, const sjRigidInput_t& r,
		const JPH::Shape* baseShape, bool shapeChanged, bool activateIfCompound );
	bool PreflightEdits( const JPH::PhysicsSystem& physics, unsigned map, const sjColliderEdit_t* edits, unsigned count, const char*& error, unsigned& failSlot ) const;
	void CreateRigid( const JPH::PhysicsSystem& physics, JPH::BodyCreationSettings& settings, const sjColliderEdit_t& e, const slot_t& old, pending_t& p ) const;
	void UpdateRigid( JPH::PhysicsSystem& physics, const sjColliderEdit_t& e, const pending_t& p, bool emitInitialSleep );

	const idSJWorldMesh* ground = nullptr;
	idSJRagdollManager ragdolls;
	std::vector<unsigned> rigids, customGravity;
	std::vector<sjRigidPose_t> poses;
	std::vector<sjRigidContact_t> contacts;
	std::vector<sjRigidContact_t> contactsRaw;
	std::vector<contactSortKey_t> contactKeys;
	std::vector<sjSleepEvent_t> sleepEvents;
	std::vector<sjCrushEvent_t> crushes;
	std::vector<crushWitness_t> witnesses;
	std::vector<crushFace_t> crushFaces;
	std::vector<unsigned> sleepCandidates;
	std::vector<unsigned> pendingFloatSleepSlots;
	std::vector<unsigned> floatReadySlots;
	std::vector<std::uint32_t> floatReadyBodyIds;
	std::vector<const JPH::Body*> floatNonReadyActive;
	std::vector<sjActorPush_t> queuedPushes;
	std::vector<sjActorWeight_t> queuedWeights;
	std::vector<carryEntry_t> carryDrives;
	std::vector<JPH::BodyID> neighbors;
	std::unordered_map<std::vector<unsigned>, unsigned, keyHash_t> traces;
	std::unordered_map<std::vector<unsigned>, unsigned, keyHash_t> compounds;
	std::vector<asset_t> assets;
	std::vector<slot_t> slots;
	std::vector<pending_t> pending;
	std::vector<JPH::BodyID> insertions;
	sjColliderStats_t stats{};
	JPH::Vec3 defaultGravitySI = JPH::Vec3( 0.0f, 0.0f, -27.0764f );
	sjFluidQueryFn_t fluidQueryFn = nullptr;
	void* fluidQueryUser = nullptr;
	std::uint64_t fluidQueryStamp = 0;
	std::uint64_t lastWakeFluidStamp = 0;
	std::uint64_t sleepEventsDropped = 0;
	float lastHz = 60.0f;
	unsigned idleSnapBatches = 0;
	unsigned activeMoversInBatch = 0;
	bool stepListenerActive = false;
	bool usePrescribedLayer = false;
};

#endif
