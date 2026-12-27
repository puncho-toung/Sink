#ifndef SJ_COLLIDERS_H
#define SJ_COLLIDERS_H

#include "SJ_Collider.h"
#include "SJ_TraceShape.h"
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Constraints/Constraint.h>
#include <Jolt/Physics/PhysicsStepListener.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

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

private:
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
	void CreateRigid( const JPH::PhysicsSystem& physics, JPH::BodyCreationSettings& settings, const sjColliderEdit_t& e, const slot_t& old, pending_t& p ) const;
	void UpdateRigid( JPH::PhysicsSystem& physics, const sjColliderEdit_t& e, const pending_t& p, bool emitInitialSleep );

	const idSJWorldMesh* ground = nullptr;
	std::vector<unsigned> rigids, customGravity;
	std::vector<sjRigidPose_t> poses;
	std::vector<sjRigidContact_t> contacts;
	std::vector<sjSleepEvent_t> sleepEvents;
	std::vector<sjCrushEvent_t> crushes;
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
	std::uint64_t sleepEventsDropped = 0;
	float lastHz = 60.0f;
	bool stepListenerActive = false;
};

#endif
