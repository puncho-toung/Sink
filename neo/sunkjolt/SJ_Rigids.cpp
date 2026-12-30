#include "SJ_Colliders.h"

#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/Constraints/SixDOFConstraint.h>
#include <Jolt/Physics/StateRecorderImpl.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <unordered_set>

using namespace JPH;

namespace
{
constexpr float inertiaScale = SJ_KG * SJ_METERS * SJ_METERS;

Vec3 Load( const float v[3] )
{
	return Vec3( v[0], v[1], v[2] );
}

void Store( float v[3], Vec3Arg xyz )
{
	for ( int i = 0; i < 3; ++i ) v[i] = xyz[i];
}

bool Bounded( const float v[3], float limit )
{
	return v &&
		std::isfinite( v[0] ) && std::isfinite( v[1] ) && std::isfinite( v[2] ) &&
		std::abs( v[0] ) <= limit && std::abs( v[1] ) <= limit && std::abs( v[2] ) <= limit;
}

bool ValidAxisFinite( const float a[3][3] )
{
	for ( int i = 0; i < 3; ++i )
		for ( int j = 0; j < 3; ++j )
			if ( !std::isfinite( a[i][j] ) ) return false;
	return true;
}

bool ValidPose( const sjColliderEdit_t& e, const char*& poseErr )
{
	constexpr float limit = 65504.0f / SJ_METERS;
	if ( !Bounded( e.origin, limit ) )
	{
		poseErr = "pose origin out of bounds";
		return false;
	}
	if ( !ValidAxisFinite( e.axis ) )
	{
		poseErr = "pose axis non-unit";
		return false;
	}
	const Vec3 x = Load( e.axis[0] ), y = Load( e.axis[1] ), z = Load( e.axis[2] );
	if ( !x.IsNormalized( .001f ) || !y.IsNormalized( .001f ) || !z.IsNormalized( .001f ) )
	{
		poseErr = "pose axis non-unit";
		return false;
	}
	if ( !( std::abs( x.Dot( y ) ) < .001f ) )
	{
		poseErr = "pose axis non-orthogonal";
		return false;
	}
	if ( !x.Cross( y ).IsClose( z, 1.0e-6f ) )
	{
		poseErr = "pose axis handedness/cross";
		return false;
	}
	if ( !Mat44( Vec4( x, 0 ), Vec4( y, 0 ), Vec4( z, 0 ), Vec4( 0, 0, 0, 1 ) ).GetQuaternion().Normalized().IsNormalized() )
	{
		poseErr = "pose invalid quaternion";
		return false;
	}
	return true;
}

// Jolt interprets an almost-zero SI tensor as a request for its fallback
// sphere. Diagonalize small tensors in units of their largest moment, then
// undo that scale on the inverse before assigning the new body an ID.
float InertiaUnit( const sjRigidInput_t& r )
{
	const float largest = std::max( { r.inertia[0][0], r.inertia[1][1], r.inertia[2][2] } ) * inertiaScale;
	return largest < 1.0e-5f ? largest : 1.0f;
}

MassProperties Properties( const sjRigidInput_t& r )
{
	MassProperties m;
	m.mMass = r.mass * SJ_KG;
	m.mInertia = Mat44::sIdentity();
	const float scale = 0.5f * inertiaScale / InertiaUnit( r );
	for ( int i = 0; i < 3; ++i )
		for ( int j = 0; j < 3; ++j )
			m.mInertia( i, j ) = ( r.inertia[i][j] + r.inertia[j][i] ) * scale;
	return m;
}

bool ValidMass( const sjRigidInput_t& r )
{
	if ( !( r.mass >= 1.0e-6f && r.mass <= 1.0e10f ) || !Bounded( r.center, 65504.0f / SJ_METERS ) ) return false;
	for ( int i = 0; i < 3; ++i )
	{
		if ( !( r.inertia[i][i] > 0.0f ) || !Bounded( r.inertia[i], 1.0e18f ) ) return false;
		for ( int j = i + 1; j < 3; ++j )
			if ( std::abs( r.inertia[i][j] - r.inertia[j][i] ) >
				1.0e-5f * std::max( 1.0f, std::abs( r.inertia[i][j] ) ) ) return false;
	}
	if ( !( InertiaUnit( r ) > 0.0f ) ) return false;
	const auto m = Properties( r );
	const auto& t = m.mInertia;
	const double a = t( 0, 0 ), b = t( 0, 1 ), c = t( 0, 2 ), d = t( 1, 1 ), e = t( 1, 2 ), f = t( 2, 2 );
	if ( a * d <= b * b || a * ( d * f - e * e ) + b * ( c * e - b * f ) + c * ( b * e - c * d ) <= 0 ) return false;
	Mat44 rotation;
	Vec3 diagonal;
	return m.DecomposePrincipalMomentsOfInertia( rotation, diagonal )
		&& diagonal.ReduceMin() * InertiaUnit( r ) > 1.0e-12f;
}

bool Excluded( const sjColliderEdit_t& a, const sjColliderEdit_t& b )
{
	return a.spawn == b.spawn || a.owner == b.spawn || b.owner == a.spawn ||
		( a.owner && a.owner == b.owner ) || ( a.group && a.group == b.group ) ||
		( a.team != 0u && a.team == b.team );
}
}

void idSJColliders::Attach( idSJWorld& world, const idSJWorldMesh& mesh )
{
	ground = &mesh;
	defaultGravitySI = Vec3( 0.0f, 0.0f, -27.0764f );
	fluidQueryFn = nullptr;
	fluidQueryUser = nullptr;
	fluidQueryStamp = 0;
	lastWakeFluidStamp = 0;
	idleSnapBatches = 0;
	activeMoversInBatch = 0;
	usePrescribedLayer = world.HasPrescribedLayer();
	pendingFloatSleepSlots.clear();
	stepListenerActive = false;
	lastHz = 60.0f;
	auto settings = world.physics.GetPhysicsSettings();
	settings.mSJMapRigids = true;
	world.physics.SetPhysicsSettings( settings );
	world.physics.SetContactListener( this );
	world.physics.SetCombineRestitution( []( const Body& a, const SubShapeID&, const Body& b, const SubShapeID& )
	{
		return std::min( a.IsDynamic() ? a.GetRestitution() : 0.05f, b.IsDynamic() ? b.GetRestitution() : 0.05f );
	} );
}

bool idSJColliders::CanSimulate( unsigned index, const sjRigidInput_t* mass ) const
{
	if ( !index || index > assets.size() ) return false;
	const auto& a = assets[index - 1];
	const bool okShape = ( a.trace && a.trace->IsSolid() && a.trace->Shape()->GetInnerRadius() > 0.0f ) ||
		( a.compound && a.compound->templateShape && a.compound->templateShape->GetInnerRadius() > 0.0f );
	return okShape && ( !mass || ValidMass( *mass ) );
}

const Shape* idSJColliders::FindTraceShape( unsigned map, sjShapeRef_t ref ) const
{
	if ( !map || ref.map != map || !ref.index || ref.index > assets.size() ) return nullptr;
	const auto& trace = assets[ref.index - 1].trace;
	return ( trace && trace->IsSolid() && trace->Shape()->GetInnerRadius() > 0.0f ) ? trace->Shape() : nullptr;
}

bool idSJColliders::PreflightEdits( const PhysicsSystem& physics, unsigned map,
	const sjColliderEdit_t* edits, unsigned count, const char*& error, unsigned& failSlot ) const
{
	failSlot = ~0u;
	error = "invalid batch header";
	if ( !map || ( count && !edits ) || count > SJ_CLIP_SLOTS ) return false;
	unsigned creates = 0, removals = 0;
	for ( unsigned i = 0; i < count; ++i )
	{
		const auto& e = edits[i];
		if ( e.serial < SJ_CLIP_SLOTS || e.serial % SJ_CLIP_SLOTS != e.slot ||
			 e.shape.map != map || ( i && edits[i - 1].slot >= e.slot ) )
		{
			error = "invalid slot serial";
			failSlot = e.slot;
			return false;
		}
		const slot_t* old = e.slot < slots.size() ? &slots[e.slot] : nullptr;
		if ( old && e.serial < old->edit.serial )
		{
			error = "invalid slot serial";
			failSlot = e.slot;
			return false;
		}
		const bool live = old && !old->body.IsInvalid();
		if ( !e.shape.index )
		{
			if ( live ) ++removals;
			continue;
		}
		const bool emptyCompound = e.shape.index <= assets.size() && assets[e.shape.index - 1].compound &&
			CountActiveCompoundParts( *assets[e.shape.index - 1].compound, e.compoundMaskLo, e.compoundMaskHi ) == 0;
		if ( e.shape.index > assets.size() || ( !e.contents && e.motion != SJ_RIGID && !emptyCompound ) || !e.spawn ||
			 ( e.motion != SJ_FIXED && e.motion != SJ_MOVER && e.motion != SJ_PROXY && e.motion != SJ_RIGID ) )
		{
			error = "invalid shape/contents/motion";
			failSlot = e.slot;
			return false;
		}
		if ( !ValidPose( e, error ) )
		{
			failSlot = e.slot;
			return false;
		}
		if ( old && old->edit.serial == e.serial && old->edit.shape.index &&
			 ( e.spawn != old->edit.spawn || e.shape.index != old->edit.shape.index ) )
		{
			error = "immutable shape or spawn changed";
			failSlot = e.slot;
			return false;
		}
		const auto& asset = assets[e.shape.index - 1];
		const unsigned activeCount = asset.compound
			? CountActiveCompoundParts( *asset.compound, e.compoundMaskLo, e.compoundMaskHi )
			: 1u;
		const bool nowEmpty = asset.compound && activeCount == 0;
		pending_t p{};
		p.create = !nowEmpty && ( !live || old->edit.serial != e.serial || old->edit.motion != e.motion );
		p.retire = live && ( nowEmpty || old->edit.serial != e.serial || old->edit.motion != e.motion );
		p.compoundActiveCount = activeCount;
		if ( e.motion == SJ_RIGID )
		{
			p.freshRigid = !live || old->edit.serial != e.serial || old->edit.motion != SJ_RIGID;
			if ( !PrepareRigid( e, old, p ) )
			{
				error = "invalid rigid input";
				failSlot = e.slot;
				return false;
			}
			if ( nowEmpty ) p.create = false;
			else if ( p.create ) p.retire = live;
		}
		if ( p.create ) ++creates;
		if ( p.retire ) ++removals;
	}
	if ( creates > physics.GetMaxBodies() - physics.GetNumBodies() + removals )
	{
		error = "collider body capacity";
		return false;
	}
	error = nullptr;
	return true;
}

sjUpdateResult_t idSJColliders::StepWithRagdolls( idSJWorld& world, idSJRuntime& runtime, unsigned map,
	const sjColliderEdit_t* edits, unsigned count, float hz, const char*& error, sjRigidFrame_t* frame )
{
	usePrescribedLayer = world.HasPrescribedLayer();
	if ( !ragdolls.HasAny() )
	{
		return Apply( world, runtime, map, edits, count, hz, error, frame );
	}
	if ( !map || !SJ_ValidRate( hz ) || ( count && !edits ) || count > SJ_CLIP_SLOTS )
	{
		error = "invalid batch header";
		return { sjUpdateResult_t::Rejected };
	}
	if ( count == 0 && stats.rigids == 0 )
	{
		if ( frame )
		{
			if ( fluidQueryFn != nullptr )
			{
				SyncStepListener( world.physics );
				WakeSleepingFluids( world.physics );
			}
			ragdolls.PreStep( world.physics, 1.0f / hz );
			bool stepped = false;
			if ( world.physics.GetNumActiveBodies( EBodyType::RigidBody ) != 0 )
			{
				idleSnapBatches = 0;
				lastHz = hz;
				++stats.steps;
				bool ok = world.Step( runtime, hz );
				if ( !ok && runtime.Temp()->IsEmpty() && world.updateError != EPhysicsUpdateError::None )
				{
					++stats.capacityWarnings;
					ok = true;
				}
				if ( !ok )
				{
					error = "Jolt collider update";
					return { sjUpdateResult_t::StepFailed };
				}
				stepped = true;
			}
			stats.awake = world.physics.GetNumActiveBodies( EBodyType::RigidBody );
			ragdolls.Publish( world.physics, *this, ground, stepped );
			CollectSleepEvents( world.physics, *frame );
		}
		error = nullptr;
		return { sjUpdateResult_t::Applied };
	}

	if ( count > 0 )
	{
		unsigned failSlot = ~0u;
		if ( !PreflightEdits( world.physics, map, edits, count, error, failSlot ) )
		{
			return { sjUpdateResult_t::Rejected, failSlot };
		}
	}

	if ( frame )
	{
		ragdolls.PreStep( world.physics, 1.0f / hz );
	}
	const unsigned stepsBefore = stats.steps;
	const sjUpdateResult_t res = Apply( world, runtime, map, edits, count, hz, error, frame, count > 0 );
	if ( !res )
	{
		return res;
	}

	const bool stepped = ( stats.steps != stepsBefore );
	if ( frame || stepped )
	{
		ragdolls.Publish( world.physics, *this, ground, stepped );
	}
	return res;
}

bool idSJColliders::PrepareRigid( const sjColliderEdit_t& e, const slot_t* old, pending_t& p, bool skipValidation ) const
{
	if ( !skipValidation && ( !CanSimulate( e.shape.index ) || !e.rigid ) ) return false;
	const auto& r = *e.rigid;
	if ( !skipValidation && ( !Bounded( r.linear, 1.0e8f ) || !Bounded( r.angular, 1.0e8f ) || !Bounded( r.gravity, 1.0e8f ) ||
		!Bounded( r.force, 1.0e16f ) || !Bounded( r.torque, 1.0e16f ) ) ) return false;
	if ( !p.create && !p.freshRigid && old != nullptr )
	{
		const auto& prev = old->rigid;
		p.massPropsChanged = prev.mass != r.mass || Load( prev.center ) != Load( r.center ) ||
			memcmp( prev.inertia, r.inertia, sizeof( r.inertia ) ) != 0;
		p.invalidate |= prev.mask != r.mask || prev.noContact != r.noContact ||
			prev.moverFrameSleepOk != r.moverFrameSleepOk || Load( prev.gravity ) != Load( r.gravity );
		if ( p.massPropsChanged && !r.setSleep )
		{
			p.wake = true;
		}
	}
	if ( skipValidation || ( !p.create && !p.freshRigid && !p.massPropsChanged ) ) return true;
	return ValidMass( r );
}

void idSJColliders::CreateRigid( const PhysicsSystem& physics, BodyCreationSettings& settings,
	const sjColliderEdit_t& e, const slot_t& old, pending_t& p ) const
{
	const auto& r = *e.rigid;
	const auto* shape = settings.GetShape();
	const Vec3 offset = Load( r.center ) * SJ_METERS - shape->GetCenterOfMass();
	if ( offset != Vec3::sZero() ) settings.SetShape( new OffsetCenterOfMassShape( shape, offset ) );
	settings.mOverrideMassProperties = EOverrideMassProperties::MassAndInertiaProvided;
	settings.mMassPropertiesOverride = Properties( r );
	p.inertiaUnit = InertiaUnit( r );
	settings.mMotionQuality = EMotionQuality::LinearCast;
	settings.mRestitution = r.mass >= 11.0f && r.mass < 220.0f ? 0.05f : 0.0f;
	p.wake = !r.sleeping;
	// A tensor/COM change recreates the body atomically. Retain authoritative
	// simulation state unless this is a new incarnation or a requested reset.
	if ( !old.body.IsInvalid() && old.edit.serial == e.serial && old.edit.motion == SJ_RIGID )
	{
		const Body& body = *physics.GetBodyLockInterfaceNoLock().TryGetBody( old.body );
		if ( !r.resetPose )
		{
			settings.mPosition = body.GetPosition();
			settings.mRotation = body.GetRotation();
		}
		if ( !r.resetVelocity && !old.rigid.held )
		{
			p.keepVelocity = true;
			// Translate the velocity field to the new center without
			// subtracting nearly equal world positions on large maps.
			const Vec3 shift = settings.mRotation * ( ( Load( r.center ) - Load( old.rigid.center ) ) * SJ_METERS );
			settings.mAngularVelocity = body.GetAngularVelocity();
			settings.mLinearVelocity = body.GetLinearVelocity() + settings.mAngularVelocity.Cross( shift );
		}
		// Changed mass properties invalidate the previous equilibrium.
		// The outgoing body's activity predates other edits in this batch
		// (including removal of a support). A hold defers that wake
		// until release, while an explicit sleep command overrides it.
		if ( !r.setSleep ) p.wake = true;
	}
}

void idSJColliders::UpdateRigid( PhysicsSystem& physics, const sjColliderEdit_t& e, const pending_t& p, bool emitInitialSleep )
{
	const auto& r = *e.rigid;
	auto& slot = slots[e.slot];
	const auto id = slot.body;
	auto& bodies = physics.GetBodyInterfaceNoLock();
	Body& body = *physics.GetBodyLockInterfaceNoLock().TryGetBody( id );
	body.SetFriction( r.noContact ? 0.0f : 0.6f );
	if ( !p.create && r.resetPose ) bodies.SetPositionAndRotation( id, p.position, p.rotation, EActivation::DontActivate );
	auto finalizeSleepTracking = [&]()
	{
		if ( p.freshRigid )
		{
			slot.sleepTracked = true;
			slot.sleepPoseReset = false;
			if ( emitInitialSleep && !body.IsActive() )
			{
				slot.reportedAsleep = false;
				MarkSleepCandidate( e.slot );
			}
			else
			{
				slot.reportedAsleep = !body.IsActive();
			}
		}
		else if ( slot.sleepTracked )
		{
			if ( r.resetPose && slot.reportedAsleep && !body.IsActive() )
			{
				slot.sleepPoseReset = true;
			}
			MarkSleepCandidate( e.slot );
		}
	};
	// A missed clock grant makes this an immovable contact partner. Jolt
	// retains the mass properties and clears forces on the kinematic switch.
	// Never feed the zeroed solver velocity back to the game.
	if ( r.held )
	{
		// A support can disappear on the very tick the hold starts,
		// before the body switches to kinematic, or on a later held tick.
		if ( r.setSleep ) slot.wakeOnRelease = !r.sleeping;
		else if ( r.sleeping && ( body.IsActive() || p.wake || p.invalidate ) ) slot.wakeOnRelease = true;
		if ( body.IsDynamic() )
		{
			bodies.DeactivateBody( id );
			body.SetLinearVelocity( Vec3::sZero() );
			body.SetAngularVelocity( Vec3::sZero() );
			bodies.SetMotionTypePreserveSJ( id, EMotionType::Kinematic, EActivation::DontActivate );
		}
		else if ( body.IsActive() )
		{
			bodies.DeactivateBody( id );
		}
		if ( p.freshRigid )
		{
			slot.reportedAsleep = emitInitialSleep ? false : r.sleeping;
			slot.sleepTracked = true;
			slot.sleepPoseReset = false;
		}
		return;
	}
	const bool released = body.IsKinematic();
	if ( released ) bodies.SetMotionTypePreserveSJ( id, EMotionType::Dynamic, EActivation::DontActivate );
	if ( body.GetAllowSleeping() != !slot.carried )
	{
		body.SetAllowSleeping( !slot.carried );
	}
	const bool resumeAwake = slot.wakeOnRelease || p.invalidate || p.wake;
	slot.wakeOnRelease = false;
	if ( ( p.create && !p.wake ) || ( r.sleeping && ( r.setSleep || ( released && !resumeAwake ) ) ) )
	{
		bodies.DeactivateBody( id );
		body.SetLinearVelocity( Vec3::sZero() );
		body.SetAngularVelocity( Vec3::sZero() );
		body.ResetForce();
		body.ResetTorque();
		finalizeSleepTracking();
		return;
	}
	if ( ( p.create && !p.keepVelocity ) || released || r.resetVelocity )
		bodies.SetLinearAndAngularVelocity( id, Load( r.linear ) * SJ_METERS, Load( r.angular ) );
	if ( p.wake || released || r.setSleep || r.resetPose || r.resetVelocity || p.invalidate ) bodies.ActivateBody( id );
	if ( Load( r.force ) != Vec3::sZero() || Load( r.torque ) != Vec3::sZero() )
		bodies.AddForceAndTorque( id, Load( r.force ) * ( SJ_KG * SJ_METERS ), Load( r.torque ) * inertiaScale );
	finalizeSleepTracking();
}

bool idSJColliders::UpdateRigidMassProperties( PhysicsSystem& physics, slot_t& s, const sjRigidInput_t& r,
	const Shape* baseShape, bool shapeChanged, bool activateIfCompound )
{
	auto& bodies = physics.GetBodyInterfaceNoLock();
	Body* body = physics.GetBodyLockInterfaceNoLock().TryGetBody( s.body );
	if ( !body || body->IsStatic() )
	{
		return false;
	}

	bool didSetShape = false;
	if ( baseShape != nullptr )
	{
		RefConst<Shape> wrappedShape = baseShape;
		const Vec3 offset = Load( r.center ) * SJ_METERS - baseShape->GetCenterOfMass();
		if ( offset != Vec3::sZero() )
		{
			wrappedShape = new OffsetCenterOfMassShape( baseShape, offset );
		}

		const Shape* curShape = body->GetShape();
		bool sameComOffset = !shapeChanged && ( curShape == wrappedShape.GetPtr() );
		if ( !sameComOffset && !shapeChanged && curShape != nullptr )
		{
			const Shape* curBase = ( curShape->GetSubType() == EShapeSubType::OffsetCenterOfMass )
				? static_cast<const OffsetCenterOfMassShape*>( curShape )->GetInnerShape()
				: curShape;
			if ( curBase == baseShape && curShape->GetCenterOfMass().IsClose( wrappedShape->GetCenterOfMass(), 1.0e-7f ) )
			{
				sameComOffset = true;
			}
		}

		if ( !sameComOffset )
		{
			const Quat bodyRot = body->GetRotation();
			const Vec3 oldLinear = body->GetLinearVelocity();
			const Vec3 oldAngular = body->GetAngularVelocity();
			const Vec3 oldShapeCom = body->GetShape()->GetCenterOfMass();
			const EActivation activation = ( activateIfCompound && !r.held && !s.rigid.held && !r.setSleep )
				? EActivation::Activate
				: EActivation::DontActivate;
			bodies.SetShape( s.body, wrappedShape.GetPtr(), false, activation );
			didSetShape = true;
			const Vec3 actualDeltaCom = body->GetShape()->GetCenterOfMass() - oldShapeCom;
			if ( !s.rigid.held && !r.held && body->IsDynamic() && !r.resetVelocity && actualDeltaCom != Vec3::sZero() )
			{
				const Vec3 shift = bodyRot * actualDeltaCom;
				body->SetLinearVelocityClamped( oldLinear + oldAngular.Cross( shift ) );
			}
		}
	}

	const MassProperties m = Properties( r );
	const float unit = InertiaUnit( r );
	Mat44 rot;
	Vec3 diag;
	if ( m.mMass > 0.0f && m.DecomposePrincipalMomentsOfInertia( rot, diag ) && !diag.IsNearZero() )
	{
		MotionProperties* mp = body->GetMotionProperties();
		mp->SetInverseMass( 1.0f / m.mMass );
		mp->SetInverseInertia( diag.Reciprocal() / unit, rot.GetQuaternion() );
	}
	body->SetRestitution( r.mass >= 11.0f && r.mass < 220.0f ? 0.05f : 0.0f );
	s.inertiaUnit = unit;
	return didSetShape;
}

const idSJColliders::slot_t* idSJColliders::Find( const Body& body ) const
{
	const uint64 tag = body.GetUserData();
	if ( !tag || ( tag & SJ_USERDATA_RAGDOLL_BIT ) != 0 || tag > slots.size() ) return nullptr;
	const auto& s = slots[size_t( tag - 1 )];
	return s.body == body.GetID() ? &s : nullptr;
}

// Worker callbacks only read the committed snapshot. Mesh triangles can
// have different masks even within a single pair, including during CCD.
ValidateResult idSJColliders::OnContactValidate( const Body& a, const Body& b, RVec3Arg, const CollideShapeResult& hit )
{
	if ( ( ( a.GetUserData() | b.GetUserData() ) & SJ_USERDATA_RAGDOLL_BIT ) != 0 )
	{
		return ragdolls.ValidateContact( a, b, hit, *this, ground );
	}
	const auto* x = Find( a );
	const auto* y = Find( b );
	if ( x && y && Excluded( x->edit, y->edit ) ) return ValidateResult::RejectAllContactsForThisBodyPair;
	if ( x && y && ( ( x->edit.motion == SJ_PROXY && x->edit.groundSupportSerial != 0u ) ||
					 ( y->edit.motion == SJ_PROXY && y->edit.groundSupportSerial != 0u ) ) )
	{
		auto rejectRidingSupport = [&]( const slot_t* proxy, const slot_t* rigid, Vec3Arg normalIntoProxy ) -> bool
		{
			if ( !proxy || !rigid || proxy->edit.motion != SJ_PROXY || rigid->edit.motion != SJ_RIGID ) return false;
			if ( proxy->edit.groundSupportSerial == 0u || proxy->edit.groundSupportSerial != rigid->edit.serial ) return false;
			const Vec3 up = -defaultGravitySI.NormalizedOr( Vec3( 0.0f, 0.0f, -1.0f ) );
			return normalIntoProxy.Dot( up ) > 0.5f;
		};
		const Vec3 penAxis = hit.mPenetrationAxis.NormalizedOr( Vec3::sZero() );
		if ( rejectRidingSupport( x, y, -penAxis ) || rejectRidingSupport( y, x, penAxis ) )
		{
			return ValidateResult::RejectContact;
		}
	}
	auto accept = [&]( const slot_t* self, const slot_t* other, const Body& otherBody, SubShapeID sub )
	{
		if ( !self || self->edit.motion != SJ_RIGID ) return true;
		const unsigned mask = self->rigid.mask;
		if ( !other ) return ground && ground->Source( sub, mask );
		const auto& otherAsset = assets[other->edit.shape.index - 1];
		if ( otherAsset.compound )
		{
			compoundDecoded_t decoded{};
			if ( !DecodeCompoundSubShape( *other, otherBody.GetShape(), sub, decoded ) ) return false;
			return ( decoded.contents & mask ) != 0;
		}
		if ( !( other->edit.contents & mask ) ) return false;
		const auto& model = otherAsset.model;
		return !model || model->Source( sub, mask );
	};
	return accept( x, y, b, hit.mSubShapeID2 ) && accept( y, x, a, hit.mSubShapeID1 )
		? ValidateResult::AcceptContact : ValidateResult::RejectContact;
}

void idSJColliders::ApplyContactSettings( const Body& a, const Body& b, ContactSettings& ioSettings ) const
{
	const auto* sa = Find( a );
	const auto* sb = Find( b );
	if ( ( sa && sa->carried ) || ( sb && sb->carried ) )
	{
		ioSettings.mSJVolatile = true;
	}
	auto allowKinematicSleep = []( const Body& kinBody, const slot_t* kinSlot, const slot_t* dynSlot ) -> bool
	{
		if ( !kinBody.IsKinematic() || !kinSlot || !dynSlot || dynSlot->edit.motion != SJ_RIGID ) return false;
		if ( kinSlot->edit.motion == SJ_RIGID && kinSlot->rigid.held ) return false;
		if ( kinSlot->edit.motion == SJ_MOVER && dynSlot->rigid.moverFrameSleepOk ) return true;
		return !kinSlot->movedThisStep &&
			kinBody.GetLinearVelocity().IsNearZero() &&
			kinBody.GetAngularVelocity().IsNearZero();
	};
	if ( allowKinematicSleep( a, sa, sb ) || allowKinematicSleep( b, sb, sa ) )
	{
		ioSettings.mSJMoverFrameSleepOK = true;
	}
}

void idSJColliders::OnContactAdded( const Body& a, const Body& b, const ContactManifold&, ContactSettings& ioSettings )
{
	ApplyContactSettings( a, b, ioSettings );
}

void idSJColliders::OnContactPersisted( const Body& a, const Body& b, const ContactManifold&, ContactSettings& ioSettings )
{
	ApplyContactSettings( a, b, ioSettings );
}

void idSJColliders::WakeNeighborsInList( PhysicsSystem& physics, const slot_t& s, unsigned triggerContents )
{
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	for ( const auto id : neighbors )
	{
		const auto* body = locks.TryGetBody( id );
		if ( !body || id == s.body || body->IsActive() ) continue;
		if ( ( body->GetUserData() & SJ_USERDATA_RAGDOLL_BIT ) != 0 )
		{
			ragdolls.WakeByBody( physics, *body, triggerContents, s.edit.spawn, s.edit.owner );
			continue;
		}
		const auto* n = Find( *body );
		if ( !n || n->edit.motion != SJ_RIGID || Excluded( s.edit, n->edit ) || !( n->rigid.mask & triggerContents ) ) continue;
		unsigned nContents = n->edit.contents;
		if ( nContents != 0u && n->edit.shape.index > 0 && n->edit.shape.index <= assets.size() && assets[n->edit.shape.index - 1].compound )
		{
			nContents |= assets[n->edit.shape.index - 1].compound->unionPartContents;
		}
		if ( s.edit.motion == SJ_RIGID && !( s.rigid.mask & nContents ) ) continue;
		if ( body->IsDynamic() )
		{
			physics.GetBodyInterfaceNoLock().ActivateBody( id );
			MarkSleepCandidate( n->edit.slot );
		}
		else if ( n->rigid.sleeping ) slots[n->edit.slot].wakeOnRelease = true;
	}
}

void idSJColliders::WakeNeighborsInBox( PhysicsSystem& physics, const slot_t& s, const AABox& inBounds )
{
	if ( ( !stats.rigids && !ragdolls.HasAny() ) || s.body.IsInvalid() ) return;
	if ( !ragdolls.HasAny() && activeMoversInBatch == 0 && physics.GetNumActiveBodies( EBodyType::RigidBody ) >= stats.rigids ) return;
	AABox bounds = inBounds;
	bounds.ExpandBy( Vec3::sReplicate( physics.GetPhysicsSettings().mSpeculativeContactDistance ) );
	struct collector_t final : CollideShapeBodyCollector
	{
		explicit collector_t( std::vector<BodyID>& v ) : ids( v ) {}
		void AddHit( const BodyID& id ) override { ids.push_back( id ); }
		std::vector<BodyID>& ids;
	};
	neighbors.clear();
	collector_t collector( neighbors );
	physics.GetBroadPhaseQuery().CollideAABox( bounds, collector, SpecifiedBroadPhaseLayerFilter( BroadPhaseLayer( SJ_MOVING ) ) );
	std::sort( neighbors.begin(), neighbors.end() );
	unsigned triggerContents = s.edit.contents;
	if ( triggerContents != 0u && s.edit.shape.index > 0 && s.edit.shape.index <= assets.size() && assets[s.edit.shape.index - 1].compound )
	{
		triggerContents |= assets[s.edit.shape.index - 1].compound->unionPartContents;
	}
	WakeNeighborsInList( physics, s, triggerContents );
}

void idSJColliders::WakeNeighbors( PhysicsSystem& physics, const slot_t& s )
{
	if ( ( !stats.rigids && !ragdolls.HasAny() ) || s.body.IsInvalid() ) return;
	if ( !ragdolls.HasAny() && activeMoversInBatch == 0 && physics.GetNumActiveBodies( EBodyType::RigidBody ) >= stats.rigids ) return;
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	const Body* sBody = locks.TryGetBody( s.body );
	if ( !sBody ) return;
	WakeNeighborsInBox( physics, s, sBody->GetWorldSpaceBounds() );
}

void idSJColliders::WakeRemovedCompoundParts( PhysicsSystem& physics, const slot_t& s, const compoundAsset_t& comp,
	std::uint64_t oldEffLo, std::uint64_t oldEffHi, std::uint64_t newEffLo, std::uint64_t newEffHi )
{
	if ( ( !stats.rigids && !ragdolls.HasAny() ) || s.body.IsInvalid() ) return;
	const std::uint64_t removedLo = oldEffLo & ~newEffLo;
	const std::uint64_t removedHi = oldEffHi & ~newEffHi;
	if ( removedLo == 0 && removedHi == 0 ) return;
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	const Body* sBody = locks.TryGetBody( s.body );
	if ( !sBody ) return;
	const RVec3 bodyPos = sBody->GetPosition();
	const Quat bodyRot = sBody->GetRotation();
	const Vec3 expand = Vec3::sReplicate( std::max( 0.05f, physics.GetPhysicsSettings().mSpeculativeContactDistance ) );
	struct collector_t final : CollideShapeBodyCollector
	{
		explicit collector_t( std::vector<BodyID>& v ) : ids( v ) {}
		void AddHit( const BodyID& id ) override { ids.push_back( id ); }
		std::vector<BodyID>& ids;
	};
	neighbors.clear();
	collector_t collector( neighbors );
	const SpecifiedBroadPhaseLayerFilter movingFilter{ BroadPhaseLayer( SJ_MOVING ) };
	unsigned triggerContents = 0;
	for ( const compoundPart_t& part : comp.parts )
	{
		const std::uint64_t bit = std::uint64_t( 1 ) << ( part.partId & 63u );
		const std::uint64_t word = ( part.partId < 64u ) ? removedLo : removedHi;
		if ( ( word & bit ) == 0 ) continue;
		triggerContents |= ( s.edit.contents == 0u ) ? 0u : ( part.contents ? part.contents : s.edit.contents );
		const Shape* childShape = assets[part.traceAssetIndex - 1].trace->Shape();
		const Vec3 childComWorld = Vec3( bodyPos ) + bodyRot * ( part.posSI + part.rot * childShape->GetCenterOfMass() );
		const Mat44 childTransform = Mat44::sRotationTranslation( bodyRot * part.rot, childComWorld );
		AABox partBounds = childShape->GetWorldSpaceBounds( childTransform, Vec3::sOne() );
		partBounds.ExpandBy( expand );
		physics.GetBroadPhaseQuery().CollideAABox( partBounds, collector, movingFilter );
	}
	if ( neighbors.empty() ) return;
	std::sort( neighbors.begin(), neighbors.end() );
	neighbors.erase( std::unique( neighbors.begin(), neighbors.end() ), neighbors.end() );
	WakeNeighborsInList( physics, s, triggerContents );
}

void idSJColliders::SetDefaultGravity( PhysicsSystem& physics, const float gravity[3] )
{
	if ( !gravity || !std::isfinite( gravity[0] ) || !std::isfinite( gravity[1] ) || !std::isfinite( gravity[2] ) ||
		 !Bounded( gravity, 1.0e8f ) )
	{
		return;
	}
	defaultGravitySI = Load( gravity ) * SJ_METERS;
	if ( rigids.empty() || physics.GetGravity().IsNearZero() )
	{
		physics.SetGravity( defaultGravitySI );
	}
}

void idSJColliders::SetGravity( PhysicsSystem& physics )
{
	// The solver needs one world "up" for its support and damping rules.
	// Pick the first nonzero gravity in stable slot order. Common-direction
	// bodies can then use Jolt's gravity factor even in rotated worlds.
	Vec3 gravity = Vec3::sZero();
	for ( unsigned index : rigids )
	{
		gravity = Load( slots[index].rigid.gravity ) * SJ_METERS;
		if ( !gravity.IsNearZero() ) break;
	}
	if ( gravity.IsNearZero() )
	{
		gravity = defaultGravitySI;
	}
	physics.SetGravity( gravity );
	customGravity.clear();
	for ( unsigned index : rigids )
	{
		const auto& s = slots[index];
		const Vec3 g = Load( s.rigid.gravity ) * SJ_METERS;
		float factor = g == gravity ? 1.0f : gravity.IsNearZero() ? 0.0f : g.Dot( gravity ) / gravity.LengthSq();
		if ( factor < 0 || !( factor * gravity ).IsClose( g, 1.0e-10f ) )
		{
			customGravity.push_back( index );
			factor = 0;
		}
		auto* mp = physics.GetBodyLockInterfaceNoLock().TryGetBody( s.body )->GetMotionProperties();
		if ( mp->GetGravityFactor() != factor ) mp->mSJ = {};
		mp->SetGravityFactor( factor );
	}
	SyncStepListener( physics );
}

void idSJColliders::SyncStepListener( PhysicsSystem& physics )
{
	const bool need = !customGravity.empty() || !carryDrives.empty() || !queuedWeights.empty() ||
		( fluidQueryFn != nullptr && ( !rigids.empty() || ragdolls.HasAny() ) );
	if ( !stepListenerActive && need )
	{
		physics.AddStepListener( this );
		stepListenerActive = true;
	}
	else if ( stepListenerActive && !need )
	{
		physics.RemoveStepListener( this );
		stepListenerActive = false;
	}
}

void idSJColliders::SetFluidQueryCallback( PhysicsSystem& physics, sjFluidQueryFn_t fn, void* user )
{
	fluidQueryFn = fn;
	fluidQueryUser = user;
	lastWakeFluidStamp = 0;
	if ( !fn )
	{
		fluidQueryStamp = 0;
		pendingFloatSleepSlots.clear();
		for ( unsigned index : rigids )
		{
			auto& s = slots[index];
			s.lastFluidSurfaceZ = -1.0e30f;
			s.lastFluidVel[0] = s.lastFluidVel[1] = s.lastFluidVel[2] = 0.0f;
			s.floatEquilTimer = 0.0f;
			s.hadFluidLastStep = false;
		}
	}
	SyncStepListener( physics );
}

namespace
{
void SeedFluidSlotFromProbe( sjFluidQueryFn_t fluidQueryFn, void* fluidQueryUser, const Body& body,
	float& lastSurfaceZ, float lastVel[3], float& floatEquilTimer, bool& hadFluidLastStep )
{
	const AABox bounds = body.GetWorldSpaceBounds();
	const float boundsMinDoom[3]{ bounds.mMin.GetX() / SJ_METERS, bounds.mMin.GetY() / SJ_METERS, bounds.mMin.GetZ() / SJ_METERS };
	const float boundsMaxDoom[3]{ bounds.mMax.GetX() / SJ_METERS, bounds.mMax.GetY() / SJ_METERS, bounds.mMax.GetZ() / SJ_METERS };

	sjFluidProbe_t probe{};
	fluidQueryFn( boundsMinDoom, boundsMaxDoom, probe, fluidQueryUser );

	const bool nowInFluid = probe.hasFluid && probe.surfaceZ > boundsMinDoom[2] + 0.1f;
	hadFluidLastStep = nowInFluid;
	floatEquilTimer = 0.0f;
	if ( nowInFluid )
	{
		lastSurfaceZ = probe.surfaceZ;
		lastVel[0] = probe.velocity[0];
		lastVel[1] = probe.velocity[1];
		lastVel[2] = probe.velocity[2];
	}
	else
	{
		lastSurfaceZ = -1.0e30f;
		lastVel[0] = lastVel[1] = lastVel[2] = 0.0f;
	}
}
}

void idSJColliders::SeedFluidSleepState( const PhysicsSystem& physics )
{
	if ( fluidQueryFn == nullptr ) return;
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	for ( unsigned index : rigids )
	{
		auto& s = slots[index];
		if ( s.body.IsInvalid() || s.rigid.held ) continue;
		const Body* body = locks.TryGetBody( s.body );
		if ( !body || !body->IsDynamic() || body->IsActive() ) continue;
		SeedFluidSlotFromProbe( fluidQueryFn, fluidQueryUser, *body, s.lastFluidSurfaceZ, s.lastFluidVel, s.floatEquilTimer, s.hadFluidLastStep );
	}
	if ( ragdolls.HasAny() )
	{
		ragdolls.SeedFluidSleepState( physics, fluidQueryFn, fluidQueryUser );
	}
}

void idSJColliders::DrainPendingFloatSleepSlots( PhysicsSystem& physics )
{
	if ( pendingFloatSleepSlots.empty() ) return;
	std::sort( pendingFloatSleepSlots.begin(), pendingFloatSleepSlots.end() );
	pendingFloatSleepSlots.erase( std::unique( pendingFloatSleepSlots.begin(), pendingFloatSleepSlots.end() ), pendingFloatSleepSlots.end() );

	auto& bodies = physics.GetBodyInterfaceNoLock();
	const auto& locks = physics.GetBodyLockInterfaceNoLock();

	floatReadySlots.clear();
	floatReadyBodyIds.clear();
	floatReadySlots.reserve( pendingFloatSleepSlots.size() );
	floatReadyBodyIds.reserve( pendingFloatSleepSlots.size() );

	for ( unsigned slotIdx : pendingFloatSleepSlots )
	{
		if ( slotIdx >= slots.size() ) continue;
		auto& s = slots[slotIdx];
		if ( s.body.IsInvalid() || s.edit.motion != SJ_RIGID || s.rigid.held || s.carried )
		{
			s.floatEquilTimer = 0.0f;
			continue;
		}
		Body* body = locks.TryGetBody( s.body );
		if ( !body || !body->IsDynamic() || !body->IsActive() )
		{
			s.floatEquilTimer = 0.0f;
			continue;
		}
		const Vec3 vComSI = body->GetLinearVelocity();
		const Vec3 omegaSI = body->GetAngularVelocity();
		if ( s.floatEquilTimer >= 0.65f &&
			 vComSI.LengthSq() < ( 0.16f * 0.16f ) &&
			 omegaSI.LengthSq() < ( 0.4f * 0.4f ) )
		{
			floatReadySlots.push_back( slotIdx );
			floatReadyBodyIds.push_back( s.body.GetIndexAndSequenceNumber() );
		}
		else
		{
			s.floatEquilTimer = 0.0f;
		}
	}

	// Only deactivate bodies when every active dynamic body in contact with the cluster is also ready.
	// Deferred bodies keep their accumulated floatEquilTimer so contacting floaters sleep together.
	const uint32 numActive = physics.GetNumActiveBodies( EBodyType::RigidBody );
	const BodyID* activeIDs = numActive ? physics.GetActiveBodiesUnsafe( EBodyType::RigidBody ) : nullptr;
	if ( !floatReadySlots.empty() && activeIDs != nullptr )
	{
		std::sort( floatReadyBodyIds.begin(), floatReadyBodyIds.end() );
		floatNonReadyActive.clear();
		floatNonReadyActive.reserve( numActive );
		for ( uint32 i = 0; i < numActive; ++i )
		{
			const BodyID aid = activeIDs[i];
			if ( std::binary_search( floatReadyBodyIds.begin(), floatReadyBodyIds.end(), aid.GetIndexAndSequenceNumber() ) ) continue;
			const Body* b = locks.TryGetBody( aid );
			if ( b && b->IsDynamic() )
			{
				floatNonReadyActive.push_back( b );
			}
		}

		if ( !floatNonReadyActive.empty() )
		{
			const Vec3 contactPad = Vec3::sReplicate( 0.05f );
			bool removedAny = true;
			while ( removedAny && !floatReadySlots.empty() )
			{
				removedAny = false;
				for ( size_t i = 0; i < floatReadySlots.size(); )
				{
					const Body* rb = locks.TryGetBody( slots[floatReadySlots[i]].body );
					bool blocked = false;
					if ( rb )
					{
						AABox rbBox = rb->GetWorldSpaceBounds();
						rbBox.ExpandBy( contactPad );
						for ( const Body* other : floatNonReadyActive )
						{
							if ( rbBox.Overlaps( other->GetWorldSpaceBounds() ) &&
								 physics.WereBodiesInContact( rb->GetID(), other->GetID() ) )
							{
								blocked = true;
								break;
							}
						}
					}
					if ( blocked )
					{
						if ( rb ) floatNonReadyActive.push_back( rb );
						floatReadySlots[i] = floatReadySlots.back();
						floatReadySlots.pop_back();
						removedAny = true;
					}
					else
					{
						++i;
					}
				}
			}
		}
	}

	for ( unsigned slotIdx : floatReadySlots )
	{
		auto& s = slots[slotIdx];
		Body* body = locks.TryGetBody( s.body );
		if ( !body || !body->IsDynamic() || !body->IsActive() ) continue;
		body->SetLinearVelocity( Vec3::sZero() );
		body->SetAngularVelocity( Vec3::sZero() );
		body->ResetForce();
		body->ResetTorque();
		bodies.DeactivateBody( s.body );
		MarkSleepCandidate( slotIdx );
		s.floatEquilTimer = 0.0f;
	}
	pendingFloatSleepSlots.clear();
}

void idSJColliders::WakeSleepingFluids( PhysicsSystem& physics )
{
	if ( fluidQueryFn == nullptr || ( rigids.empty() && !ragdolls.HasAny() ) ) return;
	if ( fluidQueryStamp != 0u && fluidQueryStamp == lastWakeFluidStamp ) return;
	auto& bodies = physics.GetBodyInterfaceNoLock();
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	bool haveActiveBounds = false;
	float activeMin[3]{ 0.0f, 0.0f, 0.0f };
	float activeMax[3]{ 0.0f, 0.0f, 0.0f };

	for ( unsigned index : rigids )
	{
		auto& s = slots[index];
		if ( s.body.IsInvalid() || s.rigid.held ) continue;
		Body* body = locks.TryGetBody( s.body );
		if ( !body || !body->IsDynamic() || body->IsActive() ) continue;

		const AABox bounds = body->GetWorldSpaceBounds();
		const float boundsMinDoom[3]{ bounds.mMin.GetX() / SJ_METERS, bounds.mMin.GetY() / SJ_METERS, bounds.mMin.GetZ() / SJ_METERS };
		const float boundsMaxDoom[3]{ bounds.mMax.GetX() / SJ_METERS, bounds.mMax.GetY() / SJ_METERS, bounds.mMax.GetZ() / SJ_METERS };

		if ( haveActiveBounds && !s.hadFluidLastStep )
		{
			if ( boundsMaxDoom[0] < activeMin[0] || boundsMinDoom[0] > activeMax[0] ||
				 boundsMaxDoom[1] < activeMin[1] || boundsMinDoom[1] > activeMax[1] ||
				 boundsMaxDoom[2] < activeMin[2] || boundsMinDoom[2] > activeMax[2] )
			{
				continue;
			}
		}

		sjFluidProbe_t probe{};
		fluidQueryFn( boundsMinDoom, boundsMaxDoom, probe, fluidQueryUser );
		if ( !haveActiveBounds && probe.hasActiveBounds )
		{
			for ( int k = 0; k < 3; ++k )
			{
				activeMin[k] = probe.activeBoundsMin[k];
				activeMax[k] = probe.activeBoundsMax[k];
			}
			haveActiveBounds = true;
		}

		const float wf = std::clamp( probe.wetFraction, 0.0f, 1.0f );
		const bool nowInFluid = probe.hasFluid && wf > 1.0e-4f && probe.surfaceZ > boundsMinDoom[2] + 0.1f;
		const bool stateChanged = ( nowInFluid != s.hadFluidLastStep );
		const bool surfaceChanged = nowInFluid && ( std::fabs( probe.surfaceZ - s.lastFluidSurfaceZ ) > 0.25f );
		const float dvx = probe.velocity[0] - s.lastFluidVel[0];
		const float dvy = probe.velocity[1] - s.lastFluidVel[1];
		const float dvz = probe.velocity[2] - s.lastFluidVel[2];
		const bool velChanged = nowInFluid && ( ( dvx * dvx + dvy * dvy + dvz * dvz ) > ( 2.0f * 2.0f ) );

		if ( !stateChanged && !surfaceChanged && !velChanged )
		{
			continue;
		}

		if ( nowInFluid )
		{
			const MotionProperties* mp = body->GetMotionProperties();
			const float invMass = mp ? mp->GetInverseMass() : 0.0f;
			const float bodyMassKg = ( invMass > 0.0f ) ? ( 1.0f / invMass ) : 0.0f;
			const Vec3 boundsSizeSI = bounds.GetSize();
			float fullBoxVolSI = boundsSizeSI.GetX() * boundsSizeSI.GetY() * boundsSizeSI.GetZ();
			if ( s.rigid.hasBuoyancyHull )
			{
				const Vec3 hullSizeSI = ( Load( s.rigid.buoyancyHullMax ) - Load( s.rigid.buoyancyHullMin ) ) * SJ_METERS;
				if ( hullSizeSI.GetX() > 1.0e-5f && hullSizeSI.GetY() > 1.0e-5f && hullSizeSI.GetZ() > 1.0e-5f )
				{
					fullBoxVolSI = hullSizeSI.GetX() * hullSizeSI.GetY() * hullSizeSI.GetZ();
				}
			}
			const float rhoSI = 1000.0f * std::max( 0.05f, probe.relDensity );
			const float displacedMassOnFullBoxKg = rhoSI * fullBoxVolSI * wf;
			const float speedSqDoom = probe.velocity[0] * probe.velocity[0] +
				probe.velocity[1] * probe.velocity[1] + probe.velocity[2] * probe.velocity[2];
			if ( s.rigid.mass >= 141.0f && displacedMassOnFullBoxKg < 0.85f * bodyMassKg && speedSqDoom < ( 48.0f * 48.0f ) )
			{
				continue;
			}
		}

		bodies.ActivateBody( s.body );
		MarkSleepCandidate( index );
		s.hadFluidLastStep = nowInFluid;
		s.floatEquilTimer = 0.0f;
		if ( nowInFluid )
		{
			s.lastFluidSurfaceZ = probe.surfaceZ;
			s.lastFluidVel[0] = probe.velocity[0];
			s.lastFluidVel[1] = probe.velocity[1];
			s.lastFluidVel[2] = probe.velocity[2];
		}
		else
		{
			s.lastFluidSurfaceZ = -1.0e30f;
			s.lastFluidVel[0] = s.lastFluidVel[1] = s.lastFluidVel[2] = 0.0f;
		}
	}

	if ( ragdolls.HasAny() )
	{
		ragdolls.WakeSleepingInFluid( physics, fluidQueryFn, fluidQueryUser );
	}
	lastWakeFluidStamp = fluidQueryStamp;
}

void idSJColliders::MarkSleepCandidate( unsigned slotIdx )
{
	if ( slotIdx >= slots.size() ) return;
	auto& s = slots[slotIdx];
	if ( !s.sleepPending )
	{
		s.sleepPending = true;
		sleepCandidates.push_back( slotIdx );
	}
}

void idSJColliders::MarkActiveRigids( const PhysicsSystem& physics )
{
	const uint32 numActive = physics.GetNumActiveBodies( EBodyType::RigidBody );
	if ( !numActive ) return;
	const BodyID* activeIDs = physics.GetActiveBodiesUnsafe( EBodyType::RigidBody );
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	for ( uint32 i = 0; i < numActive; ++i )
	{
		const Body* body = locks.TryGetBody( activeIDs[i] );
		if ( !body || !body->IsDynamic() ) continue;
		const auto* s = Find( *body );
		if ( s && s->sleepTracked && s->edit.motion == SJ_RIGID )
		{
			MarkSleepCandidate( s->edit.slot );
		}
	}
}

void idSJColliders::CollectSleepEvents( const PhysicsSystem& physics, sjRigidFrame_t& frame )
{
	sleepEvents.clear();
	if ( !sleepCandidates.empty() )
	{
		const auto& locks = physics.GetBodyLockInterfaceNoLock();
		std::sort( sleepCandidates.begin(), sleepCandidates.end() );
		for ( unsigned slotIdx : sleepCandidates )
		{
			if ( slotIdx >= slots.size() ) continue;
			auto& s = slots[slotIdx];
			s.sleepPending = false;
			if ( !s.sleepTracked || s.body.IsInvalid() || s.edit.motion != SJ_RIGID || s.rigid.held ) continue;
			const Body* body = locks.TryGetBody( s.body );
			if ( !body ) continue;
			const bool nowAsleep = !body->IsActive();
			const bool forceEmit = s.sleepPoseReset;
			s.sleepPoseReset = false;
			if ( nowAsleep == s.reportedAsleep && !forceEmit ) continue;
			s.reportedAsleep = nowAsleep;
			if ( sleepEvents.size() < kMaxSleepEvents )
			{
				sleepEvents.push_back( { s.edit.serial, s.edit.spawn, s.edit.slot, nowAsleep } );
			}
			else
			{
				++sleepEventsDropped;
				stats.sleepEventsDropped = sleepEventsDropped;
			}
		}
		sleepCandidates.clear();
		std::sort( sleepEvents.begin(), sleepEvents.end(), []( const sjSleepEvent_t& a, const sjSleepEvent_t& b )
		{
			return a.slot != b.slot ? a.slot < b.slot : a.serial < b.serial;
		} );
	}
	frame.sleepEvents = sleepEvents.empty() ? nullptr : sleepEvents.data();
	frame.numSleepEvents = unsigned( sleepEvents.size() );
	frame.totalSleepEventsDropped = sleepEventsDropped;
}

bool idSJColliders::QueryRigidAsleep( const PhysicsSystem& physics, std::uint64_t serial, bool& asleep ) const
{
	if ( serial < SJ_CLIP_SLOTS ) return false;
	const unsigned slotIdx = unsigned( serial % SJ_CLIP_SLOTS );
	if ( slotIdx >= slots.size() ) return false;
	const auto& s = slots[slotIdx];
	if ( s.edit.serial != serial || s.edit.motion != SJ_RIGID || s.body.IsInvalid() ) return false;
	const Body* body = physics.GetBodyLockInterfaceNoLock().TryGetBody( s.body );
	if ( !body ) return false;
	asleep = s.rigid.held ? s.reportedAsleep : !body->IsActive();
	return true;
}

void idSJColliders::TestAdvanceSleepEventsDropped( std::uint64_t delta )
{
	sleepEventsDropped += delta;
	stats.sleepEventsDropped = sleepEventsDropped;
}

bool idSJColliders::QueueActorPush( const sjActorPush_t& push )
{
	if ( push.rigidSerial < SJ_CLIP_SLOTS || !Bounded( push.dir, 1.0e8f ) ||
		 !std::isfinite( push.desiredSpeed ) || std::abs( push.desiredSpeed ) > 1.0e8f ||
		 !std::isfinite( push.maxForce ) || push.maxForce < 0.0f || push.maxForce > 1.0e16f ||
		 !Bounded( push.bargeImpulse, 1.0e16f ) || !Bounded( push.bargePoint, 65504.0f / SJ_METERS ) ||
		 ( push.hasPushPoint && !Bounded( push.pushPoint, 65504.0f / SJ_METERS ) ) )
	{
		return false;
	}
	if ( push.maxForce > 0.0f && push.desiredSpeed != 0.0f && Load( push.dir ).Length() <= 1.0e-6f )
	{
		return false;
	}
	queuedPushes.push_back( push );
	return true;
}

bool idSJColliders::QueueActorWeight( const sjActorWeight_t& weight )
{
	if ( weight.rigidSerial < SJ_CLIP_SLOTS || !Bounded( weight.point, 65504.0f / SJ_METERS ) ||
		 !Bounded( weight.force, 1.0e16f ) )
	{
		return false;
	}
	queuedWeights.push_back( weight );
	return true;
}

void idSJColliders::ClearActorActions()
{
	queuedPushes.clear();
	queuedWeights.clear();
}

bool idSJColliders::CanLiftRigid( std::uint64_t rigidSerial, float carrierMass, float strengthMod ) const
{
	if ( rigidSerial < SJ_CLIP_SLOTS || !std::isfinite( carrierMass ) || !( carrierMass > 0.0f ) ||
		 !std::isfinite( strengthMod ) || !( strengthMod > 0.0f ) )
	{
		return false;
	}
	const unsigned slotIdx = unsigned( rigidSerial % SJ_CLIP_SLOTS );
	if ( slotIdx >= slots.size() ) return false;
	const auto& s = slots[slotIdx];
	if ( s.edit.serial != rigidSerial || s.edit.motion != SJ_RIGID || s.body.IsInvalid() )
	{
		return false;
	}
	return std::isfinite( s.rigid.mass ) && s.rigid.mass > 0.0f && s.rigid.mass <= carrierMass * strengthMod;
}

void idSJColliders::RemoveCarryEntry( PhysicsSystem& physics, std::uint64_t rigidSerial )
{
	auto it = std::lower_bound( carryDrives.begin(), carryDrives.end(), rigidSerial,
		[]( const carryEntry_t& e, std::uint64_t serial ) { return e.drive.rigidSerial < serial; } );
	if ( it != carryDrives.end() && it->drive.rigidSerial == rigidSerial )
	{
		carryDrives.erase( it );
		SyncStepListener( physics );
	}
}

bool idSJColliders::SetCarryDrive( PhysicsSystem& physics, const sjCarryDrive_t& drive )
{
	if ( drive.rigidSerial < SJ_CLIP_SLOTS ) return false;
	if ( !drive.active )
	{
		ClearCarryDrive( physics, drive.rigidSerial );
		return true;
	}
	if ( !Bounded( drive.targetPos, 65504.0f / SJ_METERS ) ||
		 !Bounded( drive.carrierVel, 1.0e8f ) ||
		 !std::isfinite( drive.carrierMass ) || drive.carrierMass < 0.0f ||
		 !std::isfinite( drive.strengthMod ) || drive.strengthMod < 0.0f ||
		 !std::isfinite( drive.maxForce ) || !std::isfinite( drive.maxSpin ) ||
		 !std::isfinite( drive.damping ) || drive.maxSpin < 0.0f || drive.damping < 0.0f )
	{
		return false;
	}
	Quat targetQuat = Quat::sIdentity();
	const Vec3 ax = Load( drive.targetAxis[0] );
	const Vec3 ay = Load( drive.targetAxis[1] );
	const Vec3 az = Load( drive.targetAxis[2] );
	if ( ax != Vec3::sZero() || ay != Vec3::sZero() || az != Vec3::sZero() )
	{
		if ( !ax.IsNormalized( 0.001f ) || !ay.IsNormalized( 0.001f ) || !az.IsNormalized( 0.001f ) ||
			 !ax.Cross( ay ).IsClose( az, 1.0e-6f ) || !( std::abs( ax.Dot( ay ) ) < 0.001f ) )
		{
			return false;
		}
		targetQuat = Mat44( Vec4( ax, 0 ), Vec4( ay, 0 ), Vec4( az, 0 ), Vec4( 0, 0, 0, 1 ) ).GetQuaternion().Normalized();
		if ( !targetQuat.IsNormalized() ) return false;
	}
	const unsigned slotIdx = unsigned( drive.rigidSerial % SJ_CLIP_SLOTS );
	if ( slotIdx >= slots.size() ) return false;
	auto& s = slots[slotIdx];
	if ( s.edit.serial != drive.rigidSerial || s.edit.motion != SJ_RIGID || s.body.IsInvalid() )
	{
		return false;
	}
	Body* body = physics.GetBodyLockInterfaceNoLock().TryGetBody( s.body );
	if ( !body ) return false;

	carryEntry_t entry{ drive, Load( drive.targetPos ) * SJ_METERS, targetQuat };
	auto it = std::lower_bound( carryDrives.begin(), carryDrives.end(), drive.rigidSerial,
		[]( const carryEntry_t& e, std::uint64_t serial ) { return e.drive.rigidSerial < serial; } );
	if ( it != carryDrives.end() && it->drive.rigidSerial == drive.rigidSerial ) *it = entry;
	else carryDrives.insert( it, entry );

	s.carried = true;
	if ( body->IsDynamic() )
	{
		body->SetAllowSleeping( false );
		physics.GetBodyInterfaceNoLock().ActivateBody( s.body );
		MarkSleepCandidate( slotIdx );
	}
	SyncStepListener( physics );
	return true;
}

void idSJColliders::ClearCarryDrive( PhysicsSystem& physics, std::uint64_t rigidSerial )
{
	RemoveCarryEntry( physics, rigidSerial );
	if ( rigidSerial < SJ_CLIP_SLOTS ) return;
	const unsigned slotIdx = unsigned( rigidSerial % SJ_CLIP_SLOTS );
	if ( slotIdx >= slots.size() ) return;
	auto& s = slots[slotIdx];
	if ( s.edit.serial != rigidSerial ) return;
	s.carried = false;
	s.carryContactShare = 0.0f;
	if ( !s.body.IsInvalid() )
	{
		Body* body = physics.GetBodyLockInterfaceNoLock().TryGetBody( s.body );
		if ( body && !body->IsStatic() )
		{
			body->SetAllowSleeping( true );
			body->GetMotionProperties()->mSJ.mVolatile = false;
			if ( body->IsDynamic() )
			{
				physics.GetBodyInterfaceNoLock().ActivateBody( s.body );
				MarkSleepCandidate( slotIdx );
			}
			else
			{
				s.wakeOnRelease = true;
			}
		}
	}
}

bool idSJColliders::ApplyActorActions( PhysicsSystem& physics, std::vector<Ref<Constraint>>& transientConstraints )
{
	bool anyActive = false;
	auto& bodies = physics.GetBodyInterfaceNoLock();
	const auto& locks = physics.GetBodyLockInterfaceNoLock();

	if ( !queuedPushes.empty() )
	{
		std::stable_sort( queuedPushes.begin(), queuedPushes.end(), []( const sjActorPush_t& a, const sjActorPush_t& b )
		{
			return a.rigidSerial != b.rigidSerial ? a.rigidSerial < b.rigidSerial : a.actorSerial < b.actorSerial;
		} );
		for ( const auto& push : queuedPushes )
		{
			const unsigned slotIdx = unsigned( push.rigidSerial % SJ_CLIP_SLOTS );
			if ( slotIdx >= slots.size() ) continue;
			auto& s = slots[slotIdx];
			if ( s.edit.serial != push.rigidSerial || s.edit.motion != SJ_RIGID ||
				 s.body.IsInvalid() || s.rigid.held ) continue;
			Body* body = locks.TryGetBody( s.body );
			if ( !body || !body->IsDynamic() ) continue;

			const Vec3 barge = Load( push.bargeImpulse );
			if ( barge != Vec3::sZero() )
			{
				bodies.AddImpulse( s.body, barge * ( SJ_KG * SJ_METERS ), Load( push.bargePoint ) * SJ_METERS );
				MarkSleepCandidate( slotIdx );
				anyActive = true;
			}

			const Vec3 dir = Load( push.dir );
			const float dirLen = dir.Length();
			if ( push.maxForce > 0.0f && dirLen > 1.0e-6f && push.desiredSpeed != 0.0f )
			{
				Vec3 dirNorm = dir / dirLen;
				float speed = push.desiredSpeed;
				if ( speed < 0.0f )
				{
					dirNorm = -dirNorm;
					speed = -speed;
				}
				const float maxForceSI = push.maxForce * ( SJ_KG * SJ_METERS );
				const float speedSI = speed * SJ_METERS;
				SixDOFConstraintSettings settings;
				settings.mSpace = EConstraintSpace::WorldSpace;
				settings.mNumVelocityStepsOverride = 16;
				const RVec3 com = body->GetCenterOfMassPosition();
				RVec3 attachPt = com;
				if ( push.hasPushPoint )
				{
					const Vec3 up = -defaultGravitySI.NormalizedOr( Vec3( 0.0f, 0.0f, -1.0f ) );
					const Vec3 rawOff = Vec3( Load( push.pushPoint ) * SJ_METERS ) - Vec3( com );
					const Vec3 horizOff = rawOff - up * rawOff.Dot( up );
					const Vec3 halfExtents = body->GetShape()->GetLocalBounds().GetExtent();
					const Quat bodyRot = body->GetRotation();
					Vec3 localOff = bodyRot.Conjugated() * ( horizOff * 0.45f );
					localOff = Vec3::sClamp( localOff, -halfExtents, halfExtents );
					Vec3 clampedWorld = bodyRot * localOff;
					clampedWorld -= up * clampedWorld.Dot( up );
					attachPt = com + clampedWorld;
				}
				settings.mPosition1 = attachPt;
				settings.mPosition2 = attachPt;
				settings.mAxisX1 = settings.mAxisX2 = dirNorm;
				settings.mAxisY1 = settings.mAxisY2 = dirNorm.GetNormalizedPerpendicular();
				settings.mMotorSettings[SixDOFConstraintSettings::TranslationX] = MotorSettings( 0.0f, 0.0f );
				settings.mMotorSettings[SixDOFConstraintSettings::TranslationX].SetForceLimits( 0.0f, maxForceSI );
				Ref<SixDOFConstraint> c = static_cast<SixDOFConstraint*>( settings.Create( Body::sFixedToWorld, *body ) );
				c->SetMotorState( SixDOFConstraintSettings::TranslationX, EMotorState::Velocity );
				c->SetTargetVelocityCS( Vec3( speedSI, 0.0f, 0.0f ) );
				bodies.ActivateBody( s.body );
				MarkSleepCandidate( slotIdx );
				physics.AddConstraint( c.GetPtr() );
				transientConstraints.emplace_back( c.GetPtr() );
				anyActive = true;
			}
		}
	}

	if ( !queuedWeights.empty() )
	{
		std::stable_sort( queuedWeights.begin(), queuedWeights.end(), []( const sjActorWeight_t& a, const sjActorWeight_t& b )
		{
			return a.rigidSerial < b.rigidSerial;
		} );
		for ( const auto& weight : queuedWeights )
		{
			const unsigned slotIdx = unsigned( weight.rigidSerial % SJ_CLIP_SLOTS );
			if ( slotIdx >= slots.size() ) continue;
			auto& s = slots[slotIdx];
			if ( s.edit.serial != weight.rigidSerial || s.edit.motion != SJ_RIGID ||
				 s.body.IsInvalid() || s.rigid.held ) continue;
			Body* body = locks.TryGetBody( s.body );
			if ( !body || !body->IsDynamic() ) continue;
			if ( !weight.wakeSupport && !body->IsActive() ) continue;
			if ( weight.wakeSupport )
			{
				bodies.ActivateBody( s.body );
				MarkSleepCandidate( slotIdx );
			}
			bodies.AddForce( s.body, Load( weight.force ) * ( SJ_KG * SJ_METERS ), Load( weight.point ) * SJ_METERS,
				weight.wakeSupport ? EActivation::Activate : EActivation::DontActivate );
			anyActive = true;
		}
	}

	return anyActive;
}

void idSJColliders::OnStep( const PhysicsStepListenerContext& context )
{
	// Use a velocity kick before each gravity job, including newly woken
	// bodies. Factor zero prevents damping along the wrong support axis.
	const auto& locks = context.mPhysicsSystem->GetBodyLockInterfaceNoLock();
	for ( unsigned index : customGravity )
	{
		const auto& s = slots[index];
		Body* body = locks.TryGetBody( s.body );
		if ( body->IsDynamic() && body->IsActive() )
			body->SetLinearVelocityClamped( body->GetLinearVelocity() + Load( s.rigid.gravity ) * ( context.mDeltaTime * SJ_METERS ) );
	}

	const float dt = context.mDeltaTime;
	if ( !( dt > 0.0f ) ) return;

	if ( !context.mIsFirstStep && !queuedWeights.empty() )
	{
		for ( const auto& weight : queuedWeights )
		{
			const unsigned slotIdx = unsigned( weight.rigidSerial % SJ_CLIP_SLOTS );
			if ( slotIdx >= slots.size() ) continue;
			const auto& s = slots[slotIdx];
			if ( s.edit.serial != weight.rigidSerial || s.edit.motion != SJ_RIGID ||
				 s.body.IsInvalid() || s.rigid.held ) continue;
			Body* body = locks.TryGetBody( s.body );
			if ( !body || !body->IsDynamic() || !body->IsActive() ) continue;
			body->AddForce( Load( weight.force ) * ( SJ_KG * SJ_METERS ), RVec3( Load( weight.point ) * SJ_METERS ) );
		}
	}

	if ( fluidQueryFn != nullptr && ( !rigids.empty() || ragdolls.HasAny() ) )
	{
		if ( !rigids.empty() )
		{
			const uint32 numActive = context.mPhysicsSystem->GetNumActiveBodies( EBodyType::RigidBody );
			const BodyID* activeIDs = numActive ? context.mPhysicsSystem->GetActiveBodiesUnsafe( EBodyType::RigidBody ) : nullptr;
			for ( uint32 ai = 0; ai < numActive; ++ai )
			{
				Body* body = locks.TryGetBody( activeIDs[ai] );
				if ( !body || !body->IsDynamic() ) continue;
				const uint64 userData = body->GetUserData();
				if ( userData == 0 || ( userData & SJ_USERDATA_RAGDOLL_BIT ) != 0 || userData > slots.size() ) continue;
				const unsigned slotIdx = unsigned( userData - 1 );
				auto& s = slots[slotIdx];
				if ( s.body != activeIDs[ai] || s.edit.motion != SJ_RIGID || s.rigid.held ) continue;

				const AABox bounds = body->GetWorldSpaceBounds();
				const float boundsMinDoom[3]{ bounds.mMin.GetX() / SJ_METERS, bounds.mMin.GetY() / SJ_METERS, bounds.mMin.GetZ() / SJ_METERS };
				const float boundsMaxDoom[3]{ bounds.mMax.GetX() / SJ_METERS, bounds.mMax.GetY() / SJ_METERS, bounds.mMax.GetZ() / SJ_METERS };

				sjFluidProbe_t probe{};
				fluidQueryFn( boundsMinDoom, boundsMaxDoom, probe, fluidQueryUser );

				const float wf = std::clamp( probe.wetFraction, 0.0f, 1.0f );
				const bool inFluid = probe.hasFluid && wf > 1.0e-4f && probe.surfaceZ > boundsMinDoom[2];
				if ( !inFluid )
				{
					s.hadFluidLastStep = false;
					s.floatEquilTimer = 0.0f;
					s.lastFluidSurfaceZ = -1.0e30f;
					s.lastFluidVel[0] = s.lastFluidVel[1] = s.lastFluidVel[2] = 0.0f;
					continue;
				}

				s.hadFluidLastStep = ( probe.surfaceZ > boundsMinDoom[2] + 0.1f );
				s.lastFluidSurfaceZ = probe.surfaceZ;
				s.lastFluidVel[0] = probe.velocity[0];
				s.lastFluidVel[1] = probe.velocity[1];
				s.lastFluidVel[2] = probe.velocity[2];

				const float surfaceZ_SI = probe.surfaceZ * SJ_METERS;
				float totalVolSI = 0.0f;
				float submergedVolSI = 0.0f;
				Vec3 relCenterOfBuoyancySI = Vec3::sZero();
				body->GetSubmergedVolume( RVec3( 0.0f, 0.0f, surfaceZ_SI ), Vec3( 0.0f, 0.0f, 1.0f ), totalVolSI, submergedVolSI, relCenterOfBuoyancySI );

				if ( totalVolSI <= 1.0e-8f )
				{
					const Vec3 sizeSI = bounds.GetSize();
					totalVolSI = std::max( 1.0e-8f, sizeSI.GetX() * sizeSI.GetY() * sizeSI.GetZ() );
					const float subHeightSI = std::clamp( surfaceZ_SI - bounds.mMin.GetZ(), 0.0f, sizeSI.GetZ() );
					const float frac = sizeSI.GetZ() > 1.0e-6f ? ( subHeightSI / sizeSI.GetZ() ) : 0.0f;
					submergedVolSI = totalVolSI * frac;
					const Vec3 cobWorldSI( bounds.GetCenter().GetX(), bounds.GetCenter().GetY(), bounds.mMin.GetZ() + 0.5f * subHeightSI );
					relCenterOfBuoyancySI = cobWorldSI - Vec3( body->GetCenterOfMassPosition() );
				}

				bool usedBuoyancyHull = false;
				Vec3 hullSizeSI = Vec3::sZero();
				if ( s.rigid.hasBuoyancyHull )
				{
					const Vec3 hullMinSI = Load( s.rigid.buoyancyHullMin ) * SJ_METERS;
					const Vec3 hullMaxSI = Load( s.rigid.buoyancyHullMax ) * SJ_METERS;
					hullSizeSI = hullMaxSI - hullMinSI;
					const Vec3 hullHalfExtSI = hullSizeSI * 0.5f;
					if ( std::isfinite( hullHalfExtSI.GetX() ) && std::isfinite( hullHalfExtSI.GetY() ) && std::isfinite( hullHalfExtSI.GetZ() ) &&
						 hullHalfExtSI.GetX() > 1.0e-5f && hullHalfExtSI.GetY() > 1.0e-5f && hullHalfExtSI.GetZ() > 1.0e-5f )
					{
						usedBuoyancyHull = true;
						const float wallTotalVolSI = totalVolSI;
						const float wallSubVolSI = submergedVolSI;
						const Vec3 wallRelCOBSI = relCenterOfBuoyancySI;

						const Quat bodyRot = body->GetRotation();
						const Vec3 hullCenterLocalSI = ( hullMinSI + hullMaxSI ) * 0.5f;
						const Vec3 dHullRelCom = bodyRot * ( hullCenterLocalSI - body->GetShape()->GetCenterOfMass() );
						const Plane surfaceRelCom = Plane::sFromPointAndNormal(
							Vec3( RVec3( 0.0f, 0.0f, surfaceZ_SI ) - body->GetCenterOfMassPosition() ),
							Vec3( 0.0f, 0.0f, 1.0f ) );

						BoxShape hullBox( hullHalfExtSI, 0.0f );
						float hullTotalVolSI = 0.0f;
						float hullSubVolSI = 0.0f;
						Vec3 hullRelCOBSI = Vec3::sZero();
						hullBox.GetSubmergedVolume( Mat44::sRotationTranslation( bodyRot, dHullRelCom ), Vec3::sOne(), surfaceRelCom,
							hullTotalVolSI, hullSubVolSI, hullRelCOBSI JPH_IF_DEBUG_RENDERER(, body->GetCenterOfMassPosition()) );

						const float cavSubVolSI = std::max( 0.0f, hullSubVolSI - wallSubVolSI );
						const float liqVolSI = std::max( 0.0f, s.rigid.buoyancyInternalLiquidU3 ) * ( SJ_METERS * SJ_METERS * SJ_METERS );
						float alphaAir = 1.0f;
						if ( s.rigid.buoyancyOpenTop )
						{
							const Vec3 upW = bodyRot * Vec3::sAxisZ();
							const Vec3 exW = bodyRot * Vec3::sAxisX();
							const Vec3 eyW = bodyRot * Vec3::sAxisY();
							const Vec3 rimCenterLocalSI( hullCenterLocalSI.GetX(), hullCenterLocalSI.GetY(), s.rigid.buoyancyRimLocalZ * SJ_METERS );
							const Vec3 rimCenterW = Vec3( body->GetPosition() ) + bodyRot * rimCenterLocalSI;
							const float lowestRimZ_SI = rimCenterW.GetZ() -
								( std::abs( exW.GetZ() ) * hullHalfExtSI.GetX() + std::abs( eyW.GetZ() ) * hullHalfExtSI.GetY() );
							alphaAir = std::clamp( upW.GetZ() * 2.0f, 0.0f, 1.0f ) *
								std::clamp( ( lowestRimZ_SI - surfaceZ_SI ) / 0.03f, 0.0f, 1.0f );
						}

						const float effCavSubSI = std::max( alphaAir * cavSubVolSI, std::min( cavSubVolSI, liqVolSI ) );
						const float newSubVolSI = wallSubVolSI + effCavSubSI;
						if ( newSubVolSI > 1.0e-9f )
						{
							relCenterOfBuoyancySI = ( wallRelCOBSI * wallSubVolSI + hullRelCOBSI * effCavSubSI ) / newSubVolSI;
						}
						submergedVolSI = newSubVolSI;
						totalVolSI = std::max( wallTotalVolSI, wallTotalVolSI + alphaAir * std::max( 0.0f, hullTotalVolSI - wallTotalVolSI ) );
					}
				}

				submergedVolSI *= wf;
				if ( probe.hasWetCentroid && wf < 0.99f && submergedVolSI > 1.0e-9f )
				{
					const Vec3 comSI = Vec3( body->GetCenterOfMassPosition() );
					const Vec3 minRel = bounds.mMin - comSI;
					const Vec3 maxRel = bounds.mMax - comSI;
					const float wetRelX = std::clamp( probe.wetCentroid[0] * SJ_METERS - comSI.GetX(), minRel.GetX(), maxRel.GetX() );
					const float wetRelY = std::clamp( probe.wetCentroid[1] * SJ_METERS - comSI.GetY(), minRel.GetY(), maxRel.GetY() );
					const float blend = 1.0f - wf;
					relCenterOfBuoyancySI.SetX( relCenterOfBuoyancySI.GetX() + ( wetRelX - relCenterOfBuoyancySI.GetX() ) * blend );
					relCenterOfBuoyancySI.SetY( relCenterOfBuoyancySI.GetY() + ( wetRelY - relCenterOfBuoyancySI.GetY() ) * blend );
				}

				if ( submergedVolSI <= 1.0e-9f )
				{
					s.floatEquilTimer = 0.0f;
					continue;
				}

				MotionProperties* mp = body->GetMotionProperties();
				const float invMass = mp ? mp->GetInverseMass() : 0.0f;
				if ( !( invMass > 0.0f ) )
				{
					s.floatEquilTimer = 0.0f;
					continue;
				}

				const float rhoSI = 1000.0f * std::max( 0.05f, probe.relDensity );
				const Vec3 gravSI = Load( s.rigid.gravity ) * SJ_METERS;
				const float bodyMassKg = 1.0f / invMass;
				const float dispMassKg = rhoSI * submergedVolSI;
				const float addedMassKg = 0.65f * dispMassKg;

				// 1. Evaluate anisotropic shape-projected hydrodynamic drag FIRST on start-of-substep velocity.
				const Vec3 vFluidSI( probe.velocity[0] * SJ_METERS, probe.velocity[1] * SJ_METERS, probe.velocity[2] * SJ_METERS );
				const Vec3 vPointSI = body->GetPointVelocityCOM( relCenterOfBuoyancySI );
				const Vec3 vRelSI = vFluidSI - vPointSI;
				const float subFrac = std::clamp( submergedVolSI / std::max( totalVolSI, 1.0e-6f ), 0.0f, 1.0f );

				const Quat bodyRot = body->GetRotation();
				const Quat invBodyRot = bodyRot.Conjugated();
				const Vec3 localSize = usedBuoyancyHull ? hullSizeSI : body->GetShape()->GetLocalBounds().GetSize();
				const float sx = std::max( 1.0e-3f, localSize.GetX() );
				const float sy = std::max( 1.0e-3f, localSize.GetY() );
				const float sz = std::max( 1.0e-3f, localSize.GetZ() );
				const Vec3 faceAreas( sy * sz, sz * sx, sx * sy );
				const float charLen = std::max( 0.05f, std::cbrt( std::max( 1.0e-6f, sx * sy * sz ) ) );
				const float charArea = charLen * charLen;
				const float vRelLen = vRelSI.Length();
				float areaFactor = 1.0f;
				if ( vRelLen > 1.0e-4f )
				{
					const Vec3 uLocal = invBodyRot * ( vRelSI / vRelLen );
					areaFactor = std::clamp( uLocal.Abs().Dot( faceAreas ) / charArea, 0.25f, 4.0f );
				}
				const float zAreaFactor = std::clamp( ( invBodyRot * Vec3::sAxisZ() ).Abs().Dot( faceAreas ) / charArea, 0.25f, 4.0f );

				const float massRatio = std::min( 12.0f, std::max( 1.0f, dispMassKg * invMass ) );
				const float linDrag = std::max( 0.0f, probe.linearDrag );
				const float rateLin = linDrag * subFrac * std::sqrt( massRatio ) * areaFactor * ( 2.0f + 2.0f * vRelLen );
				const float alpha = 1.0f - std::exp( -std::min( 40.0f, rateLin ) * dt );
				Vec3 deltaV = vRelSI * alpha;

				float rateVert = linDrag * subFrac * std::sqrt( massRatio ) * zAreaFactor * ( 2.0f + 2.0f * vRelLen );
				if ( subFrac > 0.02f && subFrac < 0.98f )
				{
					const float surfaceHeave = 4.0f * subFrac * ( 1.0f - subFrac );
					const float rateHeave = linDrag * std::sqrt( massRatio ) * zAreaFactor *
						( 2.0f * subFrac + 6.0f * surfaceHeave + 2.5f * subFrac * std::abs( vRelSI.GetZ() ) );
					rateVert = std::max( rateVert, rateHeave );
				}
				const Vec3 vCOM = body->GetLinearVelocity();
				if ( vCOM.GetZ() > vFluidSI.GetZ() )
				{
					const float vUp = vCOM.GetZ() - vFluidSI.GetZ();
					const float rateRise = linDrag * subFrac * massRatio * zAreaFactor * ( 0.45f * vUp );
					rateVert += rateRise;
				}
				const float alphaVert = 1.0f - std::exp( -std::min( 60.0f, rateVert ) * dt );
				deltaV.SetZ( vRelSI.GetZ() * std::min( 0.65f, alphaVert ) );

				const Vec3 jDrag = deltaV / invMass;
				body->SetLinearVelocityClamped( body->GetLinearVelocity() + deltaV );

				Vec3 dOmegaDrag = mp->MultiplyWorldSpaceInverseInertiaByVector(
					bodyRot, relCenterOfBuoyancySI.Cross( jDrag ) );
				const float maxOmegaKick = std::min( 1.0f, 20.0f * dt );
				const float dOmegaLen = dOmegaDrag.Length();
				if ( dOmegaLen > maxOmegaKick && dOmegaLen > 0.0f )
				{
					dOmegaDrag *= ( maxOmegaKick / dOmegaLen );
				}
				body->SetAngularVelocityClamped( body->GetAngularVelocity() + dOmegaDrag );

				// Anisotropic angular water damping.
				const float angDrag = std::max( 0.0f, probe.angularDrag );
				const float sMeanSq = std::max( 1.0e-6f, ( sx * sx + sy * sy + sz * sz ) / 3.0f );
				const float axAniso = std::clamp( ( sy * sy + sz * sz ) / ( 2.0f * sMeanSq ), 0.35f, 2.5f );
				const float ayAniso = std::clamp( ( sz * sz + sx * sx ) / ( 2.0f * sMeanSq ), 0.35f, 2.5f );
				const float azAniso = std::clamp( ( sx * sx + sy * sy ) / ( 2.0f * sMeanSq ), 0.35f, 2.5f );
				Vec3 wLocal = invBodyRot * body->GetAngularVelocity();
				wLocal.SetX( wLocal.GetX() * std::exp( -angDrag * subFrac * 4.0f * axAniso * dt ) );
				wLocal.SetY( wLocal.GetY() * std::exp( -angDrag * subFrac * 4.0f * ayAniso * dt ) );
				wLocal.SetZ( wLocal.GetZ() * std::exp( -angDrag * subFrac * 4.0f * azAniso * dt ) );
				body->SetAngularVelocityClamped( bodyRot * wLocal );

				// 2. Hydrodynamic added virtual mass linear buoyancy + pure Archimedes righting torque.
				const float effBuoyMassKg = bodyMassKg * ( dispMassKg + addedMassKg ) / ( bodyMassKg + addedMassKg );
				const Vec3 jBuoyLinear = -gravSI * ( effBuoyMassKg * dt );
				body->AddImpulse( jBuoyLinear );

				const float rotAddedScale = bodyMassKg / ( bodyMassKg + 0.35f * dispMassKg );
				const Vec3 jArchimedesSI = -gravSI * ( dispMassKg * dt );
				Vec3 tauImpulse = relCenterOfBuoyancySI.Cross( jArchimedesSI ) * rotAddedScale;
				const Vec3 dOmegaBuoy = mp->MultiplyWorldSpaceInverseInertiaByVector( bodyRot, tauImpulse );
				const float maxBuoyOmegaKick = std::min( 1.5f, 35.0f * dt );
				const float dOmegaBuoyLen = dOmegaBuoy.Length();
				if ( dOmegaBuoyLen > maxBuoyOmegaKick && dOmegaBuoyLen > 0.0f )
				{
					tauImpulse *= ( maxBuoyOmegaKick / dOmegaBuoyLen );
				}
				body->AddAngularImpulse( tauImpulse );

				// 3. External-load-guarded floating equilibrium damp-to-sleep (deferred to owner thread in Apply).
				const bool hasExternalLoad = !body->GetAccumulatedForce().IsNearZero( 1.0e-4f ) ||
					!body->GetAccumulatedTorque().IsNearZero( 1.0e-4f );
				if ( hasExternalLoad && subFrac > 0.01f && ( !mp->mSJ.mSupported || ( rhoSI * totalVolSI * wf > bodyMassKg ) ) )
				{
					body->ResetSleepTimer();
					mp->mSJ.mBrakeTime = 0.0f;
					mp->mSJ.mLongTime = 0.0f;
				}
				const float gravLenSI = gravSI.Length();
				const float netAccelZ = std::abs( ( dispMassKg - bodyMassKg ) / ( bodyMassKg + addedMassKg ) ) * gravLenSI;
				if ( s.hadFluidLastStep && subFrac > 0.01f && !hasExternalLoad && !s.carried && netAccelZ < 0.5f * gravLenSI )
				{
					const Vec3 gravDeltaV = ( mp->GetGravityFactor() > 0.0f ) ? ( gravSI * dt ) : Vec3::sZero();
					const Vec3 vPostGrav = body->GetLinearVelocity() + gravDeltaV;
					const Vec3 omegaSI = body->GetAngularVelocity();
					const Vec3 vRelCom = vPostGrav - vFluidSI;
					const float horizSlipSq = vRelCom.GetX() * vRelCom.GetX() + vRelCom.GetY() * vRelCom.GetY();
					if ( std::abs( vPostGrav.GetZ() ) < 0.16f && horizSlipSq < ( 0.16f * 0.16f ) && omegaSI.LengthSq() < ( 0.4f * 0.4f ) )
					{
						s.floatEquilTimer += dt;
						if ( s.floatEquilTimer >= 0.20f )
						{
							const float settleDecay = std::exp( -dt / 0.15f );
							const Vec3 vSettled(
								vFluidSI.GetX() + vRelCom.GetX() * settleDecay,
								vFluidSI.GetY() + vRelCom.GetY() * settleDecay,
								vPostGrav.GetZ() * settleDecay );
							body->SetLinearVelocityClamped( vSettled - gravDeltaV );
							body->SetAngularVelocityClamped( omegaSI * settleDecay );
						}
						if ( s.hadFluidLastStep && s.floatEquilTimer >= 0.65f && vFluidSI.LengthSq() < ( 0.03f * 0.03f ) )
						{
							body->SetLinearVelocityClamped( -gravDeltaV );
							body->SetAngularVelocityClamped( Vec3::sZero() );
							body->ResetForce();
							body->ResetTorque();
							pendingFloatSleepSlots.push_back( slotIdx );
						}
					}
					else
					{
						s.floatEquilTimer = 0.0f;
					}
				}
				else
				{
					s.floatEquilTimer = 0.0f;
				}
			}
		}

		if ( ragdolls.HasAny() )
		{
			ragdolls.ApplyFluidBuoyancy( *context.mPhysicsSystem, fluidQueryFn, fluidQueryUser, defaultGravitySI, dt );
		}
	}

	if ( carryDrives.empty() ) return;
	const Vec3 worldGravity = context.mPhysicsSystem->GetGravity();
	for ( const auto& entry : carryDrives )
	{
		const auto& drive = entry.drive;
		const unsigned slotIdx = unsigned( drive.rigidSerial % SJ_CLIP_SLOTS );
		if ( slotIdx >= slots.size() ) continue;
		const auto& s = slots[slotIdx];
		if ( s.edit.serial != drive.rigidSerial || s.edit.motion != SJ_RIGID ||
			 s.body.IsInvalid() || s.rigid.held ) continue;
		Body* body = locks.TryGetBody( s.body );
		if ( !body || !body->IsDynamic() ) continue;
		MotionProperties* mp = body->GetMotionProperties();
		body->SetAllowSleeping( false );

		const float massLb = std::max( 1.0e-3f, s.rigid.mass );
		const float massKg = massLb * SJ_KG;
		const float damping = drive.damping > 0.0f ? std::clamp( drive.damping, 0.1f, 2.0f ) : 0.5f;
		const float tau = std::max( dt, 0.06f * std::sqrt( std::max( 0.1f, massLb ) / 11.0231f ) );

		const float cm = drive.carrierMass > 0.0f ? drive.carrierMass : 100.0f;
		const float sm = std::max( 0.0f, drive.strengthMod );
		const float gCarry = std::max( 250.0f, std::max( defaultGravitySI.Length() / SJ_METERS, Load( s.rigid.gravity ).Length() ) );
		float maxForceLbU = drive.maxForce;
		if ( maxForceLbU < 0.0f )
		{
			maxForceLbU = 2.0f * cm * gCarry * sm;
		}
		const float maxForceSI = maxForceLbU * ( SJ_KG * SJ_METERS );
		if ( maxForceSI <= 0.0f )
		{
			continue;
		}

		// COM-matched linear velocity servo with carrier velocity feedforward & gravity-priority 2*g*m sphere clamp.
		const Vec3 targetComSI = entry.targetPosSI + entry.targetQuat * body->GetShape()->GetCenterOfMass();
		const Vec3 posErr = targetComSI - Vec3( body->GetCenterOfMassPosition() );
		const float ffGain = std::clamp( 0.92f - 0.002f * massLb, 0.65f, 0.92f );
		const Vec3 vDes = Load( drive.carrierVel ) * ( ffGain * SJ_METERS ) + posErr / tau;
		const float gFactor = mp->GetGravityFactor();
		const Vec3 pendingGravity = gFactor > 0.0f ? ( gFactor * worldGravity ) : Vec3::sZero();
		const float linAlpha = 1.0f - std::exp( -8.0f * damping * ( dt / tau ) );
		const float maxLiftMassKg = cm * sm * SJ_KG;
		const float gravCompMassKg = std::min( massKg, maxLiftMassKg );
		const Vec3 fGrav = -gravCompMassKg * pendingGravity;
		const Vec3 fTrack = massKg * ( ( ( vDes - body->GetLinearVelocity() ) * linAlpha ) / dt );
		Vec3 force = fGrav + fTrack;
		if ( force.LengthSq() > maxForceSI * maxForceSI )
		{
			Vec3 fGravClamped = fGrav;
			const float gLen = fGravClamped.Length();
			if ( gLen > maxForceSI && gLen > 0.0f )
			{
				fGravClamped *= ( maxForceSI / gLen );
			}
			const float a = fTrack.LengthSq();
			const float b = 2.0f * fGravClamped.Dot( fTrack );
			const float c = fGravClamped.LengthSq() - maxForceSI * maxForceSI;
			float t = 0.0f;
			if ( a > 1.0e-12f )
			{
				const float disc = std::max( 0.0f, b * b - 4.0f * a * c );
				t = std::clamp( ( -b + std::sqrt( disc ) ) / ( 2.0f * a ), 0.0f, 1.0f );
			}
			force = fGravClamped + fTrack * t;
		}
		body->SetLinearVelocityClamped( body->GetLinearVelocity() + ( force / massKg ) * dt );

		// Angular velocity servo with wall/ceiling/floor contact^3 spin falloff & rate-invariant exponential smoothing.
		Quat qErr = entry.targetQuat * body->GetRotation().Conjugated();
		if ( qErr.GetW() < 0.0f ) qErr = -qErr;
		Vec3 rotAxis = Vec3::sZero();
		float angle = 0.0f;
		qErr.GetAxisAngle( rotAxis, angle );
		const float maxSpin = drive.maxSpin > 0.0f ? drive.maxSpin : 12.0f;
		Vec3 wDes = angle > 1.0e-5f ? ( rotAxis * ( angle / tau ) ) : Vec3::sZero();
		const float wDesLen = wDes.Length();
		if ( wDesLen > maxSpin && wDesLen > 0.0f ) wDes *= ( maxSpin / wDesLen );

		const float contactShare = std::clamp( std::max( s.carryContactShare, mp->mSJ.mShare ), 0.0f, 1.0f );
		const float contactGain = std::pow( 1.0f - 0.85f * contactShare, 3.0f );
		const float angAlpha = contactGain * ( 1.0f - std::exp( -8.0f * damping * ( dt / tau ) ) );
		Vec3 wNew = body->GetAngularVelocity() + ( wDes - body->GetAngularVelocity() ) * angAlpha;
		const float wNewLen = wNew.Length();
		if ( wNewLen > maxSpin && wNewLen > 0.0f ) wNew *= ( maxSpin / wNewLen );
		body->SetAngularVelocityClamped( wNew );
	}
}

void idSJColliders::Publish( const PhysicsSystem& physics, sjRigidFrame_t& frame, unsigned substeps )
{
	poses.clear();
	contacts.clear();
	crushes.clear();
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	for ( unsigned index : rigids )
	{
		const auto& s = slots[index];
		if ( s.rigid.held || s.body.IsInvalid() ) continue;
		const auto* bodyPtr = locks.TryGetBody( s.body );
		if ( !bodyPtr ) continue;
		const auto& body = *bodyPtr;
		auto& out = poses.emplace_back();
		out.slot = index;
		out.serial = s.edit.serial;
		out.spawn = s.edit.spawn;
		Store( out.origin, body.GetPosition() / SJ_METERS );
		const Mat44 basis = Mat44::sRotation( body.GetRotation() );
		for ( int i = 0; i < 3; ++i ) Store( out.axis[i], basis.GetColumn3( i ) );
		Store( out.linear, body.GetLinearVelocity() / SJ_METERS );
		Store( out.angular, body.GetAngularVelocity() );
		out.sleeping = !body.IsActive();
	}
	if ( substeps )
	{
		const auto& events = physics.GetSJEvents();
		const bool hasCarries = !carryDrives.empty();
		if ( hasCarries )
		{
			for ( const auto& entry : carryDrives )
			{
				const unsigned slotIdx = unsigned( entry.drive.rigidSerial % SJ_CLIP_SLOTS );
				if ( slotIdx < slots.size() && slots[slotIdx].edit.serial == entry.drive.rigidSerial )
				{
					slots[slotIdx].carryContactShare = 0.0f;
				}
			}
		}

		const bool collectWitnesses = ( stats.movers > 0u );
		bool sawMoverWitness = false;
		witnesses.clear();
		contactsRaw.clear();
		contactKeys.clear();

		for ( const auto& event : events )
		{
			const Body& a = *locks.TryGetBody( event.mPair.GetBody1ID() );
			const Body& b = *locks.TryGetBody( event.mPair.GetBody2ID() );
			const auto* sa = a.IsDynamic() ? Find( a ) : nullptr;
			const auto* sb = b.IsDynamic() ? Find( b ) : nullptr;
			if ( !sa && !sb ) continue;

			const bool finalSub = ( event.mStep + 1 == substeps );
			if ( hasCarries && finalSub && event.mImpulse > 0.0f )
			{
				if ( sa && sa->carried ) slots[sa->edit.slot].carryContactShare += event.mImpulse;
				if ( sb && sb->carried ) slots[sb->edit.slot].carryContactShare += event.mImpulse;
			}

			const bool touching = finalSub && physics.WereBodiesInContact( a.GetID(), b.GetID() );
			const bool keepContact = touching || event.mNew || event.IsCCD();
			const float impulseLbUS = event.mImpulse / ( SJ_KG * SJ_METERS );
			if ( !keepContact && !( collectWitnesses && impulseLbUS > 0.0f ) ) continue;

			Vec3 velocity = Vec3::sZero();
			if ( keepContact )
			{
				const Vec3 relative = a.GetPointVelocity( event.mPoint ) - b.GetPointVelocity( event.mPoint );
				// The ring records pre-solve approach. Only the tangential component
				// comes from the final point velocity, before stopping any movers.
				velocity = relative + event.mNormal * ( event.mApproach - relative.Dot( event.mNormal ) );
			}

			auto emit = [&]( const slot_t* s, const Body& selfBody, SubShapeID selfSub, const Body& other, SubShapeID sub, Vec3Arg normal, Vec3Arg v )
			{
				if ( !s ) return;
				const auto* target = Find( other );
				if ( collectWitnesses && impulseLbUS > 0.0f && s->edit.motion == SJ_RIGID && !s->rigid.held )
				{
					const bool isMover = target && target->edit.motion == SJ_MOVER;
					if ( isMover ) sawMoverWitness = true;
					witnesses.push_back( {
						s->edit.slot,
						event.mStep,
						normal,
						impulseLbUS,
						isMover,
						other.IsDynamic(),
						target ? target->edit.slot : ~0u,
						isMover ? target->edit.serial : 0ULL,
						isMover ? target->edit.spawn : 0u,
						other.GetID()
					} );
				}
				if ( !keepContact ) return;

				// GetSJEvents is sorted by body and subshape pair, witness
				// ordinal and substep. Retain that order through equal-speed
				// ties without allocating stable-sort scratch every frame.
				const unsigned order = unsigned( contactsRaw.size() );
				auto& c = contactsRaw.emplace_back();
				c.order = order;
				c.serial = s->edit.serial;
				c.spawn = s->edit.spawn;
				c.selfPartId = -1;
				c.otherPartId = -1;
				if ( s->edit.shape.index > 0 && s->edit.shape.index <= assets.size() && assets[s->edit.shape.index - 1].compound )
				{
					compoundDecoded_t selfDecoded{};
					if ( DecodeCompoundSubShape( *s, selfBody.GetShape(), selfSub, selfDecoded ) )
					{
						c.selfPartId = int( selfDecoded.partId );
					}
				}
				c.touching = touching;
				c.substep = event.mStep;
				c.fresh = event.mNew;
				c.ccd = event.IsCCD();
				c.impulse = impulseLbUS;
				c.approach = event.mApproach / SJ_METERS;
				c.energy = event.mSignedWork / inertiaScale;
				Store( c.velocity, v / SJ_METERS );
				Store( c.hit.point, event.mPoint / SJ_METERS );
				Store( c.hit.normal, normal );
				const idSJWorldMesh* mesh = ground;
				if ( target )
				{
					const auto& e = target->edit;
					c.otherSerial = e.serial;
					c.otherSpawn = e.spawn;
					c.otherClipId = e.clipId;
					const auto& asset = assets[e.shape.index - 1];
					mesh = asset.model.get();
					if ( asset.compound )
					{
						compoundDecoded_t otherDecoded{};
						if ( DecodeCompoundSubShape( *target, other.GetShape(), sub, otherDecoded ) )
						{
							c.otherPartId = int( otherDecoded.partId );
							c.hit.contents = otherDecoded.contents;
							c.hit.materialID = otherDecoded.material;
							c.hit.polygonID = unsigned( otherDecoded.childTrace->Face( otherDecoded.remainder, ( other.GetRotation() * otherDecoded.part->rot ).Conjugated() * normal ) );
						}
						else
						{
							c.hit.contents = e.contents;
							c.hit.materialID = e.material;
						}
					}
					else if ( !mesh )
					{
						c.hit.contents = e.contents;
						c.hit.materialID = e.material;
						c.hit.polygonID = unsigned( asset.trace->Face( sub, other.GetRotation().Conjugated() * normal ) );
					}
				}
				else if ( ( other.GetUserData() & SJ_USERDATA_RAGDOLL_BIT ) != 0 )
				{
					mesh = nullptr;
					unsigned ragdollSpawn = 0;
					int ragdollClipId = 0;
					unsigned ragdollContents = 0;
					if ( ragdolls.BodyContactInfo( other, ragdollSpawn, ragdollClipId, ragdollContents ) )
					{
						c.otherSpawn = ragdollSpawn;
						c.otherClipId = ragdollClipId;
						c.hit.contents = ragdollContents;
					}
				}
				if ( mesh )
				{
					const auto* p = mesh->Source( sub, s->rigid.mask );
					if ( p )
					{
						c.hit.contents = p->contents;
						c.hit.materialID = p->materialID;
						c.hit.polygonID = p->polygonID;
					}
				}
				contactKeys.push_back( { c.serial, c.otherSerial, c.approach, c.order, order } );
			};
			emit( sa, a, event.mPair.GetSubShapeID1(), b, event.mPair.GetSubShapeID2(), -event.mNormal, velocity );
			emit( sb, b, event.mPair.GetSubShapeID2(), a, event.mPair.GetSubShapeID1(), event.mNormal, -velocity );
		}

		const float substepDt = ( 1.0f / lastHz ) / float( substeps );
		if ( hasCarries )
		{
			const float worldGMagSI = physics.GetGravity().Length();
			for ( const auto& entry : carryDrives )
			{
				const unsigned slotIdx = unsigned( entry.drive.rigidSerial % SJ_CLIP_SLOTS );
				if ( slotIdx >= slots.size() ) continue;
				auto& s = slots[slotIdx];
				if ( s.edit.serial != entry.drive.rigidSerial ) continue;
				const float massKg = std::max( 1.0e-3f, s.rigid.mass ) * SJ_KG;
				const float bodyGMagSI = Load( s.rigid.gravity ).Length() * SJ_METERS;
				const float gMagSI = std::max( { 250.0f * SJ_METERS, worldGMagSI, bodyGMagSI } );
				const float denom = std::max( 1.0e-4f, massKg * gMagSI * substepDt );
				s.carryContactShare = std::clamp( s.carryContactShare / denom, 0.0f, 1.0f );
			}
		}

		// Mover 5x crush detection: directional non-dynamic backstop across ALL substeps
		// pushed by an active SJ_MOVER with min-substep squeezeForce > 5 * m * gRef.
		if ( sawMoverWitness )
		{
			std::stable_sort( witnesses.begin(), witnesses.end(), []( const crushWitness_t& x, const crushWitness_t& y )
			{
				if ( x.rigidSlot != y.rigidSlot ) return x.rigidSlot < y.rigidSlot;
				if ( x.substep != y.substep ) return x.substep < y.substep;
				return x.otherID.GetIndexAndSequenceNumber() < y.otherID.GetIndexAndSequenceNumber();
			} );

			auto findWitnessRange = [&]( unsigned slot, unsigned sub, size_t& outBegin, size_t& outEnd )
			{
				const std::pair<unsigned, unsigned> key{ slot, sub };
				auto it = std::lower_bound( witnesses.begin(), witnesses.end(), key,
					[]( const crushWitness_t& w, const std::pair<unsigned, unsigned>& k )
					{
						return w.rigidSlot != k.first ? w.rigidSlot < k.first : w.substep < k.second;
					} );
				outBegin = size_t( it - witnesses.begin() );
				outEnd = outBegin;
				while ( outEnd < witnesses.size() && witnesses[outEnd].rigidSlot == slot && witnesses[outEnd].substep == sub )
				{
					++outEnd;
				}
			};

			auto hasDirectionalBackstop = [&]( unsigned startOtherSlot, unsigned sub, Vec3Arg axis, BodyID moverID, unsigned rootSlot ) -> bool
			{
				if ( startOtherSlot == ~0u || startOtherSlot == rootSlot ) return false;
				struct dfsFrame_t { unsigned slot; unsigned depth; };
				dfsFrame_t stack[16];
				unsigned stackTop = 0;
				unsigned visited[16];
				unsigned numVisited = 0;
				visited[numVisited++] = rootSlot;
				visited[numVisited++] = startOtherSlot;
				stack[stackTop++] = { startOtherSlot, 1u };
				while ( stackTop > 0 )
				{
					const dfsFrame_t cur = stack[--stackTop];
					size_t b = 0, e = 0;
					findWitnessRange( cur.slot, sub, b, e );
					for ( size_t k = b; k < e; ++k )
					{
						const auto& w = witnesses[k];
						if ( w.otherID == moverID ) continue;
						if ( w.normal.Dot( axis ) >= -0.5f ) continue;
						if ( !w.otherDynamic ) return true;
						if ( cur.depth < 4u && w.otherSlot != ~0u && stackTop < 16u && numVisited < 16u )
						{
							bool seen = false;
							for ( unsigned vi = 0; vi < numVisited; ++vi )
							{
								if ( visited[vi] == w.otherSlot ) { seen = true; break; }
							}
							if ( !seen )
							{
								visited[numVisited++] = w.otherSlot;
								stack[stackTop++] = { w.otherSlot, cur.depth + 1u };
							}
						}
					}
				}
				return false;
			};

			size_t idx = 0;
			while ( idx < witnesses.size() )
			{
				const unsigned rigidSlot = witnesses[idx].rigidSlot;
				size_t rigidEnd = idx;
				while ( rigidEnd < witnesses.size() && witnesses[rigidEnd].rigidSlot == rigidSlot ) ++rigidEnd;

				const auto& s = slots[rigidSlot];
				const float gRef = std::max( { 1066.0f, defaultGravitySI.Length() / SJ_METERS, Load( s.rigid.gravity ).Length() } );
				const float thresholdForce = 5.0f * s.rigid.mass * gRef;

				struct moverSqueeze_t
				{
					std::uint64_t serial;
					unsigned spawn;
					float force;
					unsigned subsMatched;
				};
				moverSqueeze_t moverSqueezes[8]{};
				unsigned numMoverSqueezes = 0;

				for ( unsigned sub = 0; sub < substeps; ++sub )
				{
					size_t subStart = 0, subEnd = 0;
					findWitnessRange( rigidSlot, sub, subStart, subEnd );
					if ( subStart == subEnd ) break;

					bool hasMover = false;
					for ( size_t k = subStart; k < subEnd; ++k )
					{
						if ( witnesses[k].isMover ) { hasMover = true; break; }
					}
					if ( !hasMover ) break;

					crushFaces.clear();
					for ( size_t k = subStart; k < subEnd; ++k )
					{
						const auto& w = witnesses[k];
						bool merged = false;
						for ( auto& f : crushFaces )
						{
							if ( f.otherID == w.otherID && f.normal.Dot( w.normal ) > 0.9f )
							{
								f.impulse += w.impulse;
								merged = true;
								break;
							}
						}
						if ( !merged )
						{
							crushFaces.push_back( { w.normal, w.impulse, w.isMover, w.otherDynamic, w.otherSlot, w.moverSerial, w.moverSpawn, w.otherID } );
						}
					}

					moverSqueeze_t subMovers[8]{};
					unsigned numSubMovers = 0;

					for ( size_t i = 0; i < crushFaces.size(); ++i )
					{
						if ( !crushFaces[i].isMover ) continue;
						const slot_t* moverSlot = ( crushFaces[i].otherSlot < slots.size() ) ? &slots[crushFaces[i].otherSlot] : nullptr;
						bool moverActive = ( moverSlot != nullptr && moverSlot->movedThisStep );
						if ( !moverActive )
						{
							const Body* mb = locks.TryGetBody( crushFaces[i].otherID );
							if ( mb && ( !mb->GetLinearVelocity().IsNearZero() || !mb->GetAngularVelocity().IsNearZero() ) )
							{
								moverActive = true;
							}
						}
						if ( !moverActive ) continue;

						const Vec3 axis = crushFaces[i].normal;
						float posImp = 0.0f;
						float negImp = 0.0f;
						bool hasOpposing = false;
						for ( size_t j = 0; j < crushFaces.size(); ++j )
						{
							const float proj = crushFaces[j].normal.Dot( axis );
							if ( proj > 0.5f )
							{
								posImp += crushFaces[j].impulse * proj;
							}
							else if ( proj < -0.5f && crushFaces[j].otherID != crushFaces[i].otherID )
							{
								const bool backed = !crushFaces[j].otherDynamic ||
									hasDirectionalBackstop( crushFaces[j].otherSlot, sub, axis, crushFaces[i].otherID, rigidSlot );
								if ( backed )
								{
									negImp += crushFaces[j].impulse * ( -proj );
									hasOpposing = true;
								}
							}
						}
						if ( !hasOpposing ) continue;
						const float squeezeForce = std::min( posImp, negImp ) / substepDt;
						bool updated = false;
						for ( unsigned mi = 0; mi < numSubMovers; ++mi )
						{
							if ( subMovers[mi].serial == crushFaces[i].moverSerial )
							{
								subMovers[mi].force = std::max( subMovers[mi].force, squeezeForce );
								updated = true;
								break;
							}
						}
						if ( !updated && numSubMovers < 8u )
						{
							subMovers[numSubMovers++] = { crushFaces[i].moverSerial, crushFaces[i].moverSpawn, squeezeForce, 1u };
						}
					}

					if ( sub == 0 )
					{
						for ( unsigned mi = 0; mi < numSubMovers && numMoverSqueezes < 8u; ++mi )
						{
							moverSqueezes[numMoverSqueezes++] = subMovers[mi];
						}
						if ( numMoverSqueezes == 0 ) break;
					}
					else
					{
						for ( unsigned mi = 0; mi < numMoverSqueezes; ++mi )
						{
							for ( unsigned si = 0; si < numSubMovers; ++si )
							{
								if ( subMovers[si].serial == moverSqueezes[mi].serial )
								{
									moverSqueezes[mi].force = std::min( moverSqueezes[mi].force, subMovers[si].force );
									++moverSqueezes[mi].subsMatched;
									break;
								}
							}
						}
					}
				}

				float bestSqueezeForce = 0.0f;
				std::uint64_t bestMoverSerial = 0;
				unsigned bestMoverSpawn = 0;
				for ( unsigned mi = 0; mi < numMoverSqueezes; ++mi )
				{
					if ( moverSqueezes[mi].subsMatched != substeps ) continue;
					if ( moverSqueezes[mi].force > bestSqueezeForce ||
						 ( moverSqueezes[mi].force == bestSqueezeForce && moverSqueezes[mi].serial < bestMoverSerial ) )
					{
						bestSqueezeForce = moverSqueezes[mi].force;
						bestMoverSerial = moverSqueezes[mi].serial;
						bestMoverSpawn = moverSqueezes[mi].spawn;
					}
				}

				if ( bestSqueezeForce > thresholdForce && bestMoverSerial != 0 )
				{
					crushes.push_back( { s.edit.serial, s.edit.spawn, bestMoverSerial, bestMoverSpawn, bestSqueezeForce, thresholdForce } );
				}
				idx = rigidEnd;
			}
			std::sort( crushes.begin(), crushes.end(), []( const sjCrushEvent_t& a, const sjCrushEvent_t& b )
			{
				return a.rigidSerial < b.rigidSerial;
			} );
		}

		if ( contactKeys.size() <= 1 )
		{
			contacts.swap( contactsRaw );
		}
		else
		{
			std::sort( contactKeys.begin(), contactKeys.end(), []( const contactSortKey_t& a, const contactSortKey_t& b )
			{
				if ( a.serial != b.serial ) return a.serial < b.serial;
				if ( a.otherSerial != b.otherSerial ) return a.otherSerial < b.otherSerial;
				if ( a.approach != b.approach ) return a.approach > b.approach;
				return a.order < b.order;
			} );
			contacts.resize( contactKeys.size() );
			for ( size_t k = 0; k < contactKeys.size(); ++k )
			{
				contacts[k] = contactsRaw[contactKeys[k].idx];
			}
		}
	}
	frame.poses = poses.empty() ? nullptr : poses.data();
	frame.numPoses = unsigned( poses.size() );
	frame.contacts = contacts.empty() ? nullptr : contacts.data();
	frame.numContacts = unsigned( contacts.size() );
	frame.crushes = crushes.empty() ? nullptr : crushes.data();
	frame.numCrushes = unsigned( crushes.size() );
}

namespace
{
constexpr std::uint32_t kStateBlobMagic = 0x534A5354u; // "SJST"
constexpr std::uint32_t kStateBlobVersion = 5u;
constexpr std::size_t kStateHeaderBytes = 20;
constexpr std::size_t kStateSlotBytesV3 = 16;
constexpr std::size_t kStateSlotBytesV4 = 32;
constexpr std::size_t kStateSlotBytesV5 = 53;

void WriteU8( std::vector<std::uint8_t>& out, std::uint8_t v )
{
	out.push_back( v );
}

void WriteU32( std::vector<std::uint8_t>& out, std::uint32_t v )
{
	out.push_back( std::uint8_t( v & 0xFFu ) );
	out.push_back( std::uint8_t( ( v >> 8 ) & 0xFFu ) );
	out.push_back( std::uint8_t( ( v >> 16 ) & 0xFFu ) );
	out.push_back( std::uint8_t( ( v >> 24 ) & 0xFFu ) );
}

void WriteI32( std::vector<std::uint8_t>& out, std::int32_t v )
{
	std::uint32_t u = 0;
	memcpy( &u, &v, sizeof( u ) );
	WriteU32( out, u );
}

void WriteU64( std::vector<std::uint8_t>& out, std::uint64_t v )
{
	WriteU32( out, std::uint32_t( v & 0xFFFFFFFFu ) );
	WriteU32( out, std::uint32_t( v >> 32 ) );
}

void WriteF32( std::vector<std::uint8_t>& out, float v )
{
	std::uint32_t u = 0;
	static_assert( sizeof( float ) == sizeof( std::uint32_t ) );
	memcpy( &u, &v, sizeof( u ) );
	WriteU32( out, u );
}

bool ReadU8( const std::uint8_t* data, std::size_t size, std::size_t& offset, std::uint8_t& out )
{
	if ( offset + 1 > size ) return false;
	out = data[offset++];
	return true;
}

bool ReadU32( const std::uint8_t* data, std::size_t size, std::size_t& offset, std::uint32_t& out )
{
	if ( offset + 4 > size ) return false;
	out = std::uint32_t( data[offset] ) |
		  ( std::uint32_t( data[offset + 1] ) << 8 ) |
		  ( std::uint32_t( data[offset + 2] ) << 16 ) |
		  ( std::uint32_t( data[offset + 3] ) << 24 );
	offset += 4;
	return true;
}

bool ReadI32( const std::uint8_t* data, std::size_t size, std::size_t& offset, std::int32_t& out )
{
	std::uint32_t u = 0;
	if ( !ReadU32( data, size, offset, u ) ) return false;
	memcpy( &out, &u, sizeof( out ) );
	return true;
}

bool ReadU64( const std::uint8_t* data, std::size_t size, std::size_t& offset, std::uint64_t& out )
{
	std::uint32_t lo = 0, hi = 0;
	if ( !ReadU32( data, size, offset, lo ) || !ReadU32( data, size, offset, hi ) ) return false;
	out = std::uint64_t( lo ) | ( std::uint64_t( hi ) << 32 );
	return true;
}

bool ReadF32( const std::uint8_t* data, std::size_t size, std::size_t& offset, float& out )
{
	std::uint32_t u = 0;
	if ( !ReadU32( data, size, offset, u ) ) return false;
	memcpy( &out, &u, sizeof( out ) );
	return true;
}

class sjRigidOnlyStateFilter_t final : public StateRecorderFilter
{
public:
	sjRigidOnlyStateFilter_t( const PhysicsSystem& inPhysics, const idSJRagdollManager& inRagdolls, const idSJColliders& inColliders ) :
		locks( inPhysics.GetBodyLockInterfaceNoLock() ),
		ragdolls( inRagdolls ),
		colliders( inColliders ) {}

	bool ShouldSaveBody( const Body& inBody ) const override
	{
		return colliders.ShouldSaveBody( inBody );
	}

	bool ShouldSaveConstraint( const Constraint& inConstraint ) const override
	{
		return !ragdolls.OwnsConstraint( &inConstraint );
	}

	bool ShouldSaveContact( const BodyID& inBody1, const BodyID& inBody2 ) const override
	{
		const Body* b1 = locks.TryGetBody( inBody1 );
		const Body* b2 = locks.TryGetBody( inBody2 );
		return b1 != nullptr && b2 != nullptr && ShouldSaveBody( *b1 ) && ShouldSaveBody( *b2 );
	}

	bool ShouldRestoreContact( const BodyID& inBody1, const BodyID& inBody2 ) const override
	{
		const Body* b1 = locks.TryGetBody( inBody1 );
		const Body* b2 = locks.TryGetBody( inBody2 );
		return b1 != nullptr && b2 != nullptr && ShouldSaveBody( *b1 ) && ShouldSaveBody( *b2 );
	}

private:
	const BodyLockInterfaceNoLock& locks;
	const idSJRagdollManager& ragdolls;
	const idSJColliders& colliders;
};
}

bool idSJColliders::ShouldSaveBody( const Body& inBody ) const
{
	const uint64 tag = inBody.GetUserData();
	if ( ( tag & SJ_USERDATA_RAGDOLL_BIT ) != 0 ) return false;
	if ( tag == 0 ) return true;
	const slot_t* s = Find( inBody );
	return s != nullptr && !s->compoundEmpty && s->edit.shape.index != 0;
}

bool idSJColliders::BuildStateBlob( const PhysicsSystem& physics, std::vector<std::uint8_t>& outBlob ) const
{
	outBlob.clear();
	struct slotRecord_t
	{
		std::uint32_t spawn;
		std::int32_t clipId;
		std::uint64_t serial;
		std::uint32_t bodyIDRaw;
		std::uint8_t motion;
		std::uint8_t reportedAsleep;
		std::uint8_t wakeOnRelease;
		std::uint8_t held;
		std::uint64_t compoundMaskLo;
		std::uint64_t compoundMaskHi;
		float floatEquilTimer;
		float lastFluidSurfaceZ;
		float lastFluidVel[3];
		std::uint8_t hadFluidLastStep;
		bool hasCompoundRigidProps;
		float mass;
		float center[3];
		float inertia[3][3];
	};
	std::vector<slotRecord_t> records;
	records.reserve( slots.size() );
	std::size_t compoundRigidCount = 0;
	for ( const auto& s : slots )
	{
		if ( s.body.IsInvalid() && !s.compoundEmpty ) continue;
		if ( s.edit.shape.index == 0 ) continue;
		const bool isCompound = s.edit.shape.index <= assets.size() && assets[s.edit.shape.index - 1].compound != nullptr;
		const bool hasCompoundRigidProps = ( s.edit.motion == SJ_RIGID ) && isCompound;
		const std::uint8_t heldByte = std::uint8_t( ( ( s.edit.motion == SJ_RIGID && s.rigid.held ) ? 1u : 0u ) |
			( hasCompoundRigidProps ? 0x80u : 0u ) );
		if ( hasCompoundRigidProps ) ++compoundRigidCount;
		slotRecord_t rec{
			std::uint32_t( s.edit.spawn ),
			std::int32_t( s.edit.clipId ),
			s.edit.serial,
			s.body.IsInvalid() ? BodyID::cInvalidBodyID : std::uint32_t( s.body.GetIndexAndSequenceNumber() ),
			static_cast<std::uint8_t>( s.edit.motion ),
			std::uint8_t( s.reportedAsleep ? 1u : 0u ),
			std::uint8_t( s.wakeOnRelease ? 1u : 0u ),
			heldByte,
			s.edit.compoundMaskLo,
			s.edit.compoundMaskHi,
			s.floatEquilTimer,
			s.lastFluidSurfaceZ,
			{ s.lastFluidVel[0], s.lastFluidVel[1], s.lastFluidVel[2] },
			std::uint8_t( s.hadFluidLastStep ? 1u : 0u ),
			hasCompoundRigidProps,
			s.rigid.mass,
			{},
			{}
		};
		if ( hasCompoundRigidProps )
		{
			memcpy( rec.center, s.rigid.center, sizeof( rec.center ) );
			memcpy( rec.inertia, s.rigid.inertia, sizeof( rec.inertia ) );
		}
		records.push_back( rec );
	}
	std::sort( records.begin(), records.end(), []( const slotRecord_t& a, const slotRecord_t& b )
	{
		if ( a.spawn != b.spawn ) return a.spawn < b.spawn;
		if ( a.clipId != b.clipId ) return a.clipId < b.clipId;
		return a.serial < b.serial;
	} );

	std::string joltData;
	{
		StateRecorderImpl recorder;
		sjRigidOnlyStateFilter_t filter( physics, ragdolls, *this );
		physics.SaveState( recorder, EStateRecorderState::All, &filter );
		if ( recorder.IsFailed() ) return false;
		joltData = recorder.GetData();
	}
	if ( joltData.size() > std::size_t( UINT32_MAX ) ) return false;

	constexpr std::size_t kCompoundRigidPropsBytes = 13u * sizeof( float );
	const std::size_t totalSize = kStateHeaderBytes + records.size() * kStateSlotBytesV5 +
		compoundRigidCount * kCompoundRigidPropsBytes + sizeof( std::uint32_t ) + joltData.size();
	outBlob.reserve( totalSize );
	WriteU32( outBlob, kStateBlobMagic );
	WriteU32( outBlob, kStateBlobVersion );
	WriteU32( outBlob, std::uint32_t( records.size() ) );
	WriteU64( outBlob, sleepEventsDropped );
	for ( const auto& r : records )
	{
		WriteU32( outBlob, r.spawn );
		WriteI32( outBlob, r.clipId );
		WriteU32( outBlob, r.bodyIDRaw );
		WriteU8( outBlob, r.motion );
		WriteU8( outBlob, r.reportedAsleep );
		WriteU8( outBlob, r.wakeOnRelease );
		WriteU8( outBlob, r.held );
		WriteU64( outBlob, r.compoundMaskLo );
		WriteU64( outBlob, r.compoundMaskHi );
		WriteF32( outBlob, r.floatEquilTimer );
		WriteF32( outBlob, r.lastFluidSurfaceZ );
		WriteF32( outBlob, r.lastFluidVel[0] );
		WriteF32( outBlob, r.lastFluidVel[1] );
		WriteF32( outBlob, r.lastFluidVel[2] );
		WriteU8( outBlob, r.hadFluidLastStep );
	}
	for ( const auto& r : records )
	{
		if ( !r.hasCompoundRigidProps ) continue;
		WriteF32( outBlob, r.mass );
		for ( int c = 0; c < 3; ++c ) WriteF32( outBlob, r.center[c] );
		for ( int row = 0; row < 3; ++row )
			for ( int col = 0; col < 3; ++col ) WriteF32( outBlob, r.inertia[row][col] );
	}
	records.clear();
	records.shrink_to_fit();

	WriteU32( outBlob, std::uint32_t( joltData.size() ) );
	if ( !joltData.empty() )
	{
		const auto* bytes = reinterpret_cast<const std::uint8_t*>( joltData.data() );
		outBlob.insert( outBlob.end(), bytes, bytes + joltData.size() );
		joltData.clear();
		joltData.shrink_to_fit();
	}
	return true;
}

bool idSJColliders::SaveStateBlobStream( const PhysicsSystem& physics, void ( *sink )( const void* data, std::size_t size, void* user ), void* user ) const
{
	if ( !sink ) return false;
	std::vector<std::uint8_t> blob;
	if ( !BuildStateBlob( physics, blob ) ) return false;
	sink( blob.empty() ? nullptr : blob.data(), blob.size(), user );
	return true;
}

bool idSJColliders::SaveStateBlob( const PhysicsSystem& physics, std::uint8_t* buffer, std::size_t capacity, std::size_t& outSize ) const
{
	outSize = 0;
	std::vector<std::uint8_t> blob;
	if ( !BuildStateBlob( physics, blob ) ) return false;
	outSize = blob.size();
	if ( !buffer ) return true;
	if ( capacity < outSize ) return false;
	memcpy( buffer, blob.data(), outSize );
	return true;
}

bool idSJColliders::RestoreStateBlob( PhysicsSystem& physics, BodyID groundBody, const std::uint8_t* data, std::size_t size, const char*& error )
{
	error = "invalid state blob";
	if ( !data || size < kStateHeaderBytes + sizeof( std::uint32_t ) ) return false;
	std::size_t offset = 0;
	std::uint32_t magic = 0, version = 0, numLiveSlots = 0;
	std::uint64_t savedDropped = 0;
	if ( !ReadU32( data, size, offset, magic ) ||
		 !ReadU32( data, size, offset, version ) ||
		 !ReadU32( data, size, offset, numLiveSlots ) ||
		 !ReadU64( data, size, offset, savedDropped ) )
	{
		return false;
	}
	if ( magic != kStateBlobMagic )
	{
		error = "state blob magic mismatch";
		return false;
	}
	if ( version != 3u && version != 4u && version != kStateBlobVersion )
	{
		error = "unsupported state blob version";
		return false;
	}
	const std::size_t slotBytes = ( version == 3u ) ? kStateSlotBytesV3 : ( version == 4u ) ? kStateSlotBytesV4 : kStateSlotBytesV5;
	if ( std::size_t( numLiveSlots ) > ( size - offset - sizeof( std::uint32_t ) ) / slotBytes )
	{
		error = "truncated state blob slot table";
		return false;
	}

	struct savedRecord_t
	{
		std::uint32_t bodyIDRaw;
		std::uint8_t motion;
		std::uint8_t reportedAsleep;
		std::uint8_t wakeOnRelease;
		std::uint8_t held;
		std::uint64_t compoundMaskLo;
		std::uint64_t compoundMaskHi;
		float floatEquilTimer = 0.0f;
		float lastFluidSurfaceZ = -1.0e30f;
		float lastFluidVel[3]{};
		bool hadFluidLastStep = false;
		bool hasFluidSleepState = false;
		bool hasCompoundRigidProps = false;
		float mass = 0.0f;
		float center[3]{};
		float inertia[3][3]{};
		bool used = false;
	};
	struct parsedEntry_t
	{
		std::uint32_t spawn = 0;
		std::int32_t clipId = 0;
		savedRecord_t rec{};
	};
	std::vector<parsedEntry_t> parsed;
	parsed.reserve( numLiveSlots );
	for ( std::uint32_t i = 0; i < numLiveSlots; ++i )
	{
		std::uint32_t spawn = 0, bodyIDRaw = 0;
		std::int32_t clipId = 0;
		std::uint8_t motion = 0, reportedAsleep = 0, wakeOnRelease = 0, heldByte = 0;
		std::uint64_t compoundMaskLo = ~std::uint64_t( 0 );
		std::uint64_t compoundMaskHi = ~std::uint64_t( 0 );
		float floatEquilTimer = 0.0f;
		float lastFluidSurfaceZ = -1.0e30f;
		float lastFluidVel[3]{};
		std::uint8_t hadFluidLastStep = 0;
		if ( !ReadU32( data, size, offset, spawn ) ||
			 !ReadI32( data, size, offset, clipId ) ||
			 !ReadU32( data, size, offset, bodyIDRaw ) ||
			 !ReadU8( data, size, offset, motion ) ||
			 !ReadU8( data, size, offset, reportedAsleep ) ||
			 !ReadU8( data, size, offset, wakeOnRelease ) ||
			 !ReadU8( data, size, offset, heldByte ) )
		{
			error = "truncated state blob record";
			return false;
		}
		if ( version >= 4u && ( !ReadU64( data, size, offset, compoundMaskLo ) || !ReadU64( data, size, offset, compoundMaskHi ) ) )
		{
			error = "truncated state blob record";
			return false;
		}
		if ( version >= 5u )
		{
			if ( !ReadF32( data, size, offset, floatEquilTimer ) ||
				 !ReadF32( data, size, offset, lastFluidSurfaceZ ) ||
				 !ReadF32( data, size, offset, lastFluidVel[0] ) ||
				 !ReadF32( data, size, offset, lastFluidVel[1] ) ||
				 !ReadF32( data, size, offset, lastFluidVel[2] ) ||
				 !ReadU8( data, size, offset, hadFluidLastStep ) )
			{
				error = "truncated state blob record";
				return false;
			}
			if ( !std::isfinite( floatEquilTimer ) || floatEquilTimer < 0.0f ||
				 !std::isfinite( lastFluidSurfaceZ ) ||
				 !std::isfinite( lastFluidVel[0] ) || !std::isfinite( lastFluidVel[1] ) || !std::isfinite( lastFluidVel[2] ) )
			{
				error = "invalid fluid sleep state in blob";
				return false;
			}
		}
		const bool hasCompoundRigidProps = ( version >= 4u ) && ( ( heldByte & 0x80u ) != 0u );
		const std::uint8_t held = std::uint8_t( heldByte & 0x7Fu );
		if ( hasCompoundRigidProps && motion != std::uint8_t( SJ_RIGID ) )
		{
			error = "invalid state blob record";
			return false;
		}
		savedRecord_t srec{};
		srec.bodyIDRaw = bodyIDRaw;
		srec.motion = motion;
		srec.reportedAsleep = reportedAsleep;
		srec.wakeOnRelease = wakeOnRelease;
		srec.held = held;
		srec.compoundMaskLo = compoundMaskLo;
		srec.compoundMaskHi = compoundMaskHi;
		srec.floatEquilTimer = floatEquilTimer;
		srec.lastFluidSurfaceZ = lastFluidSurfaceZ;
		srec.lastFluidVel[0] = lastFluidVel[0];
		srec.lastFluidVel[1] = lastFluidVel[1];
		srec.lastFluidVel[2] = lastFluidVel[2];
		srec.hadFluidLastStep = ( hadFluidLastStep != 0 );
		srec.hasFluidSleepState = ( version >= 5u );
		srec.hasCompoundRigidProps = hasCompoundRigidProps;
		parsed.push_back( { spawn, clipId, srec } );
	}
	for ( auto& entry : parsed )
	{
		if ( !entry.rec.hasCompoundRigidProps ) continue;
		if ( !ReadF32( data, size, offset, entry.rec.mass ) )
		{
			error = "truncated state blob record";
			return false;
		}
		for ( int c = 0; c < 3; ++c )
		{
			if ( !ReadF32( data, size, offset, entry.rec.center[c] ) )
			{
				error = "truncated state blob record";
				return false;
			}
		}
		for ( int row = 0; row < 3; ++row )
		{
			for ( int col = 0; col < 3; ++col )
			{
				if ( !ReadF32( data, size, offset, entry.rec.inertia[row][col] ) )
				{
					error = "truncated state blob record";
					return false;
				}
			}
		}
		sjRigidInput_t checkRigid{};
		checkRigid.mass = entry.rec.mass;
		memcpy( checkRigid.center, entry.rec.center, sizeof( entry.rec.center ) );
		memcpy( checkRigid.inertia, entry.rec.inertia, sizeof( entry.rec.inertia ) );
		if ( !ValidMass( checkRigid ) )
		{
			error = "invalid compound rigid mass properties";
			return false;
		}
	}
	std::map<std::pair<std::uint32_t, std::int32_t>, std::vector<savedRecord_t>> lookup;
	for ( const auto& entry : parsed )
	{
		lookup[{ entry.spawn, entry.clipId }].push_back( entry.rec );
	}
	parsed.clear();
	parsed.shrink_to_fit();
	std::uint32_t joltBytes = 0;
	if ( !ReadU32( data, size, offset, joltBytes ) || joltBytes == 0 || std::size_t( joltBytes ) != size - offset )
	{
		error = "invalid state blob Jolt payload length";
		return false;
	}

	auto& bodies = physics.GetBodyInterfaceNoLock();
	const auto& locks = physics.GetBodyLockInterfaceNoLock();

	struct liveRebuild_t
	{
		unsigned slotIdx = 0;
		BodyCreationSettings settings;
		Body* created = nullptr;
		BodyID targetID;
		bool hasCustomID = false;
		bool wasActive = false;
		bool hasMotionProps = false;
		float invMass = 0.0f;
		Vec3 invInertiaDiag = Vec3::sZero();
		Quat inertiaRot = Quat::sIdentity();
		bool reportedAsleep = false;
		bool wakeOnRelease = false;
		bool held = false;
		bool targetEmpty = false;
		std::uint64_t compoundMaskLo = ~std::uint64_t( 0 );
		std::uint64_t compoundMaskHi = ~std::uint64_t( 0 );
		bool hasFluidSleepState = false;
		float floatEquilTimer = 0.0f;
		float lastFluidSurfaceZ = -1.0e30f;
		float lastFluidVel[3]{};
		bool hadFluidLastStep = false;
		bool hasCompoundRigidProps = false;
		float mass = 0.0f;
		float center[3]{};
		float inertia[3][3]{};
		float inertiaUnit = 1.0f;
	};

	std::vector<liveRebuild_t> live;
	std::unordered_set<std::uint32_t> claimedIndices;
	const std::uint32_t maxBodies = physics.GetMaxBodies();

	// Collect all live entity slots in deterministic (spawn, clipId, serial) order for lookup matching.
	std::vector<unsigned> liveSlots;
	for ( unsigned i = 0; i < slots.size(); ++i )
	{
		if ( !slots[i].body.IsInvalid() || slots[i].compoundEmpty ) liveSlots.push_back( i );
	}
	std::sort( liveSlots.begin(), liveSlots.end(), [&]( unsigned a, unsigned b )
	{
		if ( slots[a].edit.spawn != slots[b].edit.spawn ) return slots[a].edit.spawn < slots[b].edit.spawn;
		if ( slots[a].edit.clipId != slots[b].edit.clipId ) return slots[a].edit.clipId < slots[b].edit.clipId;
		return slots[a].edit.serial < slots[b].edit.serial;
	} );

	live.reserve( liveSlots.size() );
	std::uint32_t matchedCount = 0;
	for ( unsigned slotIdx : liveSlots )
	{
		const auto& s = slots[slotIdx];
		liveRebuild_t item;
		item.slotIdx = slotIdx;
		item.targetEmpty = s.compoundEmpty;
		item.compoundMaskLo = s.edit.compoundMaskLo;
		item.compoundMaskHi = s.edit.compoundMaskHi;
		item.inertiaUnit = s.inertiaUnit;
		const bool isCompound = s.edit.shape.index > 0 && s.edit.shape.index <= assets.size() && assets[s.edit.shape.index - 1].compound != nullptr;

		if ( !s.body.IsInvalid() )
		{
			const Body* body = locks.TryGetBody( s.body );
			if ( !body )
			{
				error = "missing live body during restore";
				return false;
			}
			item.wasActive = body->IsActive();
			item.settings = body->GetBodyCreationSettings();
			if ( body->IsDynamic() )
			{
				const MotionProperties* mp = body->GetMotionProperties();
				item.hasMotionProps = true;
				item.invMass = mp->GetInverseMassUnchecked();
				item.invInertiaDiag = mp->GetInverseInertiaDiagonal();
				item.inertiaRot = mp->GetInertiaRotation();
			}
			else if ( s.edit.motion == SJ_RIGID && !body->IsStatic() )
			{
				// Held SJ_RIGID bodies are currently Kinematic in Jolt; never call
				// GetInverseInertiaDiagonal() on Kinematic (hits JPH_ASSERT).
				const MassProperties m = Properties( s.rigid );
				Mat44 rot;
				Vec3 diag;
				if ( m.mMass > 0.0f && m.DecomposePrincipalMomentsOfInertia( rot, diag ) && !diag.IsNearZero() )
				{
					item.hasMotionProps = true;
					item.invMass = 1.0f / m.mMass;
					item.invInertiaDiag = diag.Reciprocal() / s.inertiaUnit;
					item.inertiaRot = rot.GetQuaternion();
				}
				else
				{
					const MotionProperties* mp = body->GetMotionProperties();
					const Quat iRot = mp->GetInertiaRotation();
					const Mat44 rMat = Mat44::sRotation( iRot );
					item.hasMotionProps = true;
					item.invMass = mp->GetInverseMassUnchecked();
					item.invInertiaDiag = ( rMat.Transposed3x3() * mp->GetLocalSpaceInverseInertiaUnchecked() * rMat ).GetDiagonal3();
					item.inertiaRot = iRot;
				}
			}
		}
		else
		{
			const Vec3 pos = Load( s.edit.origin ) * SJ_METERS;
			const Quat rot = Mat44( Vec4( Load( s.edit.axis[0] ), 0 ), Vec4( Load( s.edit.axis[1] ), 0 ),
				Vec4( Load( s.edit.axis[2] ), 0 ), Vec4( 0, 0, 0, 1 ) ).GetQuaternion().Normalized();
			item.settings = BodyCreationSettings( assets[s.edit.shape.index - 1].Shape(), pos, rot,
				s.edit.motion == SJ_FIXED ? EMotionType::Static : s.edit.motion == SJ_RIGID ? EMotionType::Dynamic : EMotionType::Kinematic,
				ObjectLayerFor( s.edit.motion, usePrescribedLayer ) );
			SJ_ApplyBodySettings( item.settings );
			item.settings.mUserData = uint64( s.edit.slot ) + 1;
			if ( s.edit.motion == SJ_RIGID )
			{
				item.settings.mOverrideMassProperties = EOverrideMassProperties::MassAndInertiaProvided;
				item.settings.mMassPropertiesOverride = Properties( s.rigid );
				item.settings.mMotionQuality = EMotionQuality::LinearCast;
				item.settings.mRestitution = s.rigid.mass >= 11.0f && s.rigid.mass < 220.0f ? 0.05f : 0.0f;
				item.settings.mFriction = s.rigid.noContact ? 0.0f : 0.6f;
				const MassProperties m = Properties( s.rigid );
				const float unit = InertiaUnit( s.rigid );
				Mat44 mRot;
				Vec3 diag;
				if ( m.mMass > 0.0f && m.DecomposePrincipalMomentsOfInertia( mRot, diag ) && !diag.IsNearZero() )
				{
					item.hasMotionProps = true;
					item.invMass = 1.0f / m.mMass;
					item.invInertiaDiag = diag.Reciprocal() / unit;
					item.inertiaRot = mRot.GetQuaternion();
				}
			}
			else if ( s.edit.motion != SJ_FIXED )
			{
				item.settings.mOverrideMassProperties = EOverrideMassProperties::MassAndInertiaProvided;
				item.settings.mMassPropertiesOverride.mMass = 1;
				item.settings.mMassPropertiesOverride.mInertia = Mat44::sIdentity();
			}
		}
		item.reportedAsleep = s.reportedAsleep;
		item.wakeOnRelease = s.wakeOnRelease;
		item.held = ( s.edit.motion == SJ_RIGID && s.rigid.held );

		auto it = lookup.find( { std::uint32_t( s.edit.spawn ), std::int32_t( s.edit.clipId ) } );
		if ( it != lookup.end() )
		{
			for ( auto& rec : it->second )
			{
				if ( rec.used ) continue;
				if ( rec.motion != std::uint8_t( s.edit.motion ) ) continue;
				unsigned savedActiveCount = 1;
				RefConst<MutableCompoundShape> savedCompound;
				if ( isCompound )
				{
					savedCompound = BuildFilteredCompound( *assets[s.edit.shape.index - 1].compound, rec.compoundMaskLo, rec.compoundMaskHi, savedActiveCount );
				}
				const bool savedEmpty = isCompound && savedActiveCount == 0;
				if ( savedEmpty )
				{
					if ( rec.bodyIDRaw != BodyID::cInvalidBodyID )
					{
						error = "invalid or conflicting saved BodyID";
						return false;
					}
					rec.used = true;
					++matchedCount;
					item.targetEmpty = true;
					item.compoundMaskLo = rec.compoundMaskLo;
					item.compoundMaskHi = rec.compoundMaskHi;
					item.reportedAsleep = rec.reportedAsleep != 0;
					item.wakeOnRelease = rec.wakeOnRelease != 0;
					item.hasFluidSleepState = rec.hasFluidSleepState;
					if ( rec.hasFluidSleepState )
					{
						item.floatEquilTimer = rec.floatEquilTimer;
						item.lastFluidSurfaceZ = rec.lastFluidSurfaceZ;
						memcpy( item.lastFluidVel, rec.lastFluidVel, sizeof( rec.lastFluidVel ) );
						item.hadFluidLastStep = rec.hadFluidLastStep;
					}
					if ( s.edit.motion == SJ_RIGID )
					{
						item.held = rec.held != 0;
						if ( rec.hasCompoundRigidProps )
						{
							sjRigidInput_t restoredRigid = s.rigid;
							restoredRigid.mass = rec.mass;
							memcpy( restoredRigid.center, rec.center, sizeof( rec.center ) );
							memcpy( restoredRigid.inertia, rec.inertia, sizeof( rec.inertia ) );
							item.hasCompoundRigidProps = true;
							item.mass = rec.mass;
							memcpy( item.center, rec.center, sizeof( rec.center ) );
							memcpy( item.inertia, rec.inertia, sizeof( rec.inertia ) );
							item.inertiaUnit = InertiaUnit( restoredRigid );
						}
					}
					break;
				}
				if ( rec.bodyIDRaw == BodyID::cInvalidBodyID || ( rec.bodyIDRaw & BodyID::cBroadPhaseBit ) != 0 )
				{
					error = "invalid or conflicting saved BodyID";
					return false;
				}
				const BodyID id( rec.bodyIDRaw );
				if ( id.IsInvalid() || id.GetIndex() >= maxBodies ||
					 ( !groundBody.IsInvalid() && id.GetIndex() == groundBody.GetIndex() ) ||
					 !claimedIndices.insert( id.GetIndex() ).second )
				{
					error = "invalid or conflicting saved BodyID";
					return false;
				}
				rec.used = true;
				++matchedCount;
				item.targetEmpty = false;
				item.compoundMaskLo = rec.compoundMaskLo;
				item.compoundMaskHi = rec.compoundMaskHi;
				item.targetID = id;
				item.hasCustomID = true;
				item.reportedAsleep = rec.reportedAsleep != 0;
				item.wakeOnRelease = rec.wakeOnRelease != 0;
				item.hasFluidSleepState = rec.hasFluidSleepState;
				if ( rec.hasFluidSleepState )
				{
					item.floatEquilTimer = rec.floatEquilTimer;
					item.lastFluidSurfaceZ = rec.lastFluidSurfaceZ;
					memcpy( item.lastFluidVel, rec.lastFluidVel, sizeof( rec.lastFluidVel ) );
					item.hadFluidLastStep = rec.hadFluidLastStep;
				}
				if ( isCompound )
				{
					RefConst<Shape> restoredShape = savedCompound.GetPtr();
					if ( s.edit.motion == SJ_RIGID )
					{
						const float* centerPtr = rec.hasCompoundRigidProps ? rec.center : s.rigid.center;
						const Vec3 offset = Load( centerPtr ) * SJ_METERS - savedCompound->GetCenterOfMass();
						if ( offset != Vec3::sZero() )
						{
							restoredShape = new OffsetCenterOfMassShape( savedCompound.GetPtr(), offset );
						}
					}
					item.settings.SetShape( restoredShape.GetPtr() );
				}
				if ( s.edit.motion == SJ_RIGID )
				{
					item.held = rec.held != 0;
					item.settings.mMotionType = item.held ? EMotionType::Kinematic : EMotionType::Dynamic;
					if ( item.held )
					{
						item.settings.mLinearVelocity = Vec3::sZero();
						item.settings.mAngularVelocity = Vec3::sZero();
					}
					if ( rec.hasCompoundRigidProps && isCompound )
					{
						sjRigidInput_t restoredRigid = s.rigid;
						restoredRigid.mass = rec.mass;
						memcpy( restoredRigid.center, rec.center, sizeof( rec.center ) );
						memcpy( restoredRigid.inertia, rec.inertia, sizeof( rec.inertia ) );
						const MassProperties m = Properties( restoredRigid );
						const float unit = InertiaUnit( restoredRigid );
						item.settings.mOverrideMassProperties = EOverrideMassProperties::MassAndInertiaProvided;
						item.settings.mMassPropertiesOverride = m;
						item.settings.mRestitution = restoredRigid.mass >= 11.0f && restoredRigid.mass < 220.0f ? 0.05f : 0.0f;
						Mat44 mRot;
						Vec3 diag;
						if ( m.mMass > 0.0f && m.DecomposePrincipalMomentsOfInertia( mRot, diag ) && !diag.IsNearZero() )
						{
							item.hasMotionProps = true;
							item.invMass = 1.0f / m.mMass;
							item.invInertiaDiag = diag.Reciprocal() / unit;
							item.inertiaRot = mRot.GetQuaternion();
						}
						else
						{
							item.hasMotionProps = false;
						}
						item.inertiaUnit = unit;
						item.hasCompoundRigidProps = true;
						item.mass = rec.mass;
						memcpy( item.center, rec.center, sizeof( rec.center ) );
						memcpy( item.inertia, rec.inertia, sizeof( rec.inertia ) );
					}
				}
				break;
			}
		}
		live.push_back( std::move( item ) );
	}

	if ( matchedCount != numLiveSlots )
	{
		error = "saved slot mismatch";
		return false;
	}

	// Verify no saved targetID collides with an existing non-entity body (e.g. a live ragdoll body)
	// before removing/destroying any live entity bodies.
	{
		std::unordered_set<std::uint32_t> liveEntityIndices;
		liveEntityIndices.reserve( live.size() );
		for ( const auto& item : live )
		{
			const BodyID curID = slots[item.slotIdx].body;
			if ( !curID.IsInvalid() )
			{
				liveEntityIndices.insert( curID.GetIndex() );
			}
		}
		BodyIDVector existingBodies;
		physics.GetBodies( existingBodies );
		for ( const BodyID existing : existingBodies )
		{
			const std::uint32_t idx = existing.GetIndex();
			if ( claimedIndices.find( idx ) != claimedIndices.end() &&
				 liveEntityIndices.find( idx ) == liveEntityIndices.end() )
			{
				error = "saved BodyID conflicts with non-entity body";
				return false;
			}
		}
		for ( const auto& item : live )
		{
			if ( item.targetEmpty || !item.hasCustomID ) continue;
			if ( bodies.IsAdded( item.targetID ) &&
				 liveEntityIndices.find( item.targetID.GetIndex() ) == liveEntityIndices.end() )
			{
				error = "saved BodyID conflicts with non-entity body";
				return false;
			}
		}
	}

	// Pre-allocate all replacement bodies before retiring any existing body.
	for ( auto& item : live )
	{
		if ( item.targetEmpty ) continue;
		item.created = bodies.CreateBodyWithoutID( item.settings );
		if ( !item.created )
		{
			for ( auto& cleanupItem : live )
			{
				if ( cleanupItem.created ) bodies.DestroyBodyWithoutID( cleanupItem.created );
			}
			error = "failed to allocate body during restore";
			return false;
		}
		if ( item.hasMotionProps )
		{
			MotionProperties* mp = item.created->GetMotionProperties();
			mp->SetInverseMass( item.invMass );
			mp->SetInverseInertia( item.invInertiaDiag, item.inertiaRot );
		}
	}

	// Remove and destroy all live entity bodies (leaving ground intact).
	for ( const auto& item : live )
	{
		auto& s = slots[item.slotIdx];
		if ( s.body.IsInvalid() ) continue;
		bodies.RemoveBody( s.body );
		bodies.DestroyBody( s.body );
		s.body = BodyID();
	}

	// Assign exact saved BodyIDs first, then allocate IDs for any unmatched slots.
	std::vector<BodyID> toAdd;
	toAdd.reserve( live.size() );
	auto abortRestore = [&]( const char* why, bool removeFromBroadphase )
	{
		for ( auto& item : live )
		{
			if ( item.created )
			{
				bodies.DestroyBodyWithoutID( item.created );
				item.created = nullptr;
			}
		}
		for ( BodyID id : toAdd )
		{
			if ( removeFromBroadphase ) bodies.RemoveBody( id );
			bodies.DestroyBody( id );
		}
		for ( const auto& item : live )
		{
			auto& s = slots[item.slotIdx];
			s.body = BodyID();
			s.reportedAsleep = false;
			s.sleepTracked = false;
			s.sleepPending = false;
			s.sleepPoseReset = false;
			s.wakeOnRelease = false;
			s.carried = false;
			s.compoundEmpty = false;
		}
		for ( auto& s : slots )
		{
			s.sleepPending = false;
			s.sleepPoseReset = false;
			s.carried = false;
			s.carryContactShare = 0.0f;
			s.movedThisStep = false;
			s.lastFluidSurfaceZ = -1.0e30f;
			s.lastFluidVel[0] = s.lastFluidVel[1] = s.lastFluidVel[2] = 0.0f;
			s.floatEquilTimer = 0.0f;
			s.hadFluidLastStep = false;
		}
		rigids.clear();
		customGravity.clear();
		carryDrives.clear();
		queuedPushes.clear();
		queuedWeights.clear();
		sleepCandidates.clear();
		pendingFloatSleepSlots.clear();
		sleepEvents.clear();
		crushes.clear();
		lastWakeFluidStamp = 0;
		idleSnapBatches = 0;
		SyncStepListener( physics );
		stats.fixed = stats.movers = stats.proxies = stats.rigids = stats.awake = 0;
		error = why;
		return false;
	};
	for ( auto& item : live )
	{
		if ( item.targetEmpty || !item.hasCustomID ) continue;
		if ( !bodies.AssignBodyID( item.created, item.targetID ) )
		{
			return abortRestore( "failed to assign saved BodyID during restore", false );
		}
		slots[item.slotIdx].body = item.created->GetID();
		toAdd.push_back( item.created->GetID() );
		item.created = nullptr;
	}
	for ( auto& item : live )
	{
		if ( item.targetEmpty || item.hasCustomID ) continue;
		if ( !bodies.AssignBodyID( item.created ) )
		{
			return abortRestore( "failed to assign BodyID during restore", false );
		}
		slots[item.slotIdx].body = item.created->GetID();
		toAdd.push_back( item.created->GetID() );
		item.created = nullptr;
	}

	if ( !toAdd.empty() )
	{
		const int n = int( toAdd.size() );
		auto state = bodies.AddBodiesPrepare( toAdd.data(), n );
		bodies.AddBodiesFinalize( toAdd.data(), n, state, EActivation::DontActivate );
	}

	// Clear transient queues / carry drives and rebuild slot/rigids/stats tables.
	carryDrives.clear();
	queuedPushes.clear();
	queuedWeights.clear();
	sleepCandidates.clear();
	pendingFloatSleepSlots.clear();
	sleepEvents.clear();
	crushes.clear();
	rigids.clear();
	stats.fixed = stats.movers = stats.proxies = stats.rigids = 0;

	for ( auto& s : slots )
	{
		s.sleepPending = false;
		s.sleepPoseReset = false;
		s.carried = false;
		s.carryContactShare = 0.0f;
		s.movedThisStep = false;
		s.lastFluidSurfaceZ = -1.0e30f;
		s.lastFluidVel[0] = s.lastFluidVel[1] = s.lastFluidVel[2] = 0.0f;
		s.floatEquilTimer = 0.0f;
		s.hadFluidLastStep = false;
		if ( s.body.IsInvalid() )
		{
			s.reportedAsleep = false;
			s.sleepTracked = false;
			s.wakeOnRelease = false;
		}
	}
	lastWakeFluidStamp = 0;
	idleSnapBatches = 0;
	for ( const auto& item : live )
	{
		auto& s = slots[item.slotIdx];
		s.compoundEmpty = item.targetEmpty;
		s.edit.compoundMaskLo = item.compoundMaskLo;
		s.edit.compoundMaskHi = item.compoundMaskHi;
		if ( item.hasCompoundRigidProps && s.edit.motion == SJ_RIGID )
		{
			s.rigid.mass = item.mass;
			memcpy( s.rigid.center, item.center, sizeof( item.center ) );
			memcpy( s.rigid.inertia, item.inertia, sizeof( item.inertia ) );
			s.inertiaUnit = item.inertiaUnit;
		}
		if ( item.targetEmpty )
		{
			if ( s.edit.motion == SJ_RIGID ) s.rigid.held = item.held;
			continue;
		}
		if ( s.edit.motion == SJ_FIXED ) ++stats.fixed;
		else if ( s.edit.motion == SJ_MOVER ) ++stats.movers;
		else if ( s.edit.motion == SJ_PROXY ) ++stats.proxies;
		else
		{
			++stats.rigids;
			rigids.push_back( item.slotIdx );
			s.rigid.held = item.held;
		}
		s.reportedAsleep = item.reportedAsleep;
		s.wakeOnRelease = item.wakeOnRelease;
		s.sleepTracked = ( s.edit.motion == SJ_RIGID );
	}
	std::sort( rigids.begin(), rigids.end() );

	// Feed saved Jolt binary state into StateRecorderImpl and restore.
	StateRecorderImpl recorder;
	recorder.WriteBytes( data + offset, joltBytes );
	recorder.Rewind();
	sjRigidOnlyStateFilter_t filter( physics, ragdolls, *this );
	if ( !physics.RestoreState( recorder, &filter ) || recorder.IsFailed() )
	{
		return abortRestore( "Jolt RestoreState failed", true );
	}

	// Recompute per-rigid gravity factors and customGravity relative to the restored
	// world gravity without modifying physics.mGravity or clearing mp->mSJ.
	const Vec3 restoredGravity = physics.GetGravity();
	customGravity.clear();
	for ( unsigned index : rigids )
	{
		const auto& s = slots[index];
		const Vec3 g = Load( s.rigid.gravity ) * SJ_METERS;
		float factor = g == restoredGravity ? 1.0f : restoredGravity.IsNearZero() ? 0.0f : g.Dot( restoredGravity ) / restoredGravity.LengthSq();
		if ( factor < 0.0f || !( factor * restoredGravity ).IsClose( g, 1.0e-10f ) )
		{
			customGravity.push_back( index );
			factor = 0.0f;
		}
		Body* body = locks.TryGetBody( s.body );
		if ( body && !body->IsStatic() )
		{
			body->GetMotionProperties()->SetGravityFactor( factor );
		}
	}
	SyncStepListener( physics );

	// Preserve unmatched non-static body activation / zero velocity, restore sleeping
	// permissions after clearing carryDrives, and re-seed pending sleep transitions.
	for ( const auto& item : live )
	{
		auto& s = slots[item.slotIdx];
		if ( s.body.IsInvalid() ) continue;
		Body* body = locks.TryGetBody( s.body );
		if ( !body ) continue;

		if ( !item.hasCustomID )
		{
			if ( !body->IsStatic() )
			{
				if ( item.wasActive )
				{
					bodies.ActivateBody( s.body );
				}
				else
				{
					body->SetLinearVelocity( Vec3::sZero() );
					body->SetAngularVelocity( Vec3::sZero() );
				}
			}
			if ( s.edit.motion == SJ_RIGID && !s.rigid.held )
			{
				s.reportedAsleep = !body->IsActive();
			}
		}

		if ( s.edit.motion == SJ_RIGID && !body->IsStatic() )
		{
			if ( !body->GetAllowSleeping() )
			{
				body->SetAllowSleeping( true );
			}
			body->GetMotionProperties()->mSJ.mVolatile = false;
			if ( item.hasCustomID && !s.rigid.held && s.reportedAsleep != !body->IsActive() )
			{
				MarkSleepCandidate( item.slotIdx );
			}
			if ( item.hasFluidSleepState )
			{
				s.floatEquilTimer = item.floatEquilTimer;
				s.lastFluidSurfaceZ = item.lastFluidSurfaceZ;
				memcpy( s.lastFluidVel, item.lastFluidVel, sizeof( item.lastFluidVel ) );
				s.hadFluidLastStep = item.hadFluidLastStep;
			}
			else if ( fluidQueryFn != nullptr && !s.rigid.held && !body->IsActive() )
			{
				SeedFluidSlotFromProbe( fluidQueryFn, fluidQueryUser, *body, s.lastFluidSurfaceZ, s.lastFluidVel, s.floatEquilTimer, s.hadFluidLastStep );
			}
		}
	}

	sleepEventsDropped = savedDropped;
	stats.sleepEventsDropped = sleepEventsDropped;
	stats.awake = ( stats.rigids || ragdolls.HasAny() ) ? physics.GetNumActiveBodies( EBodyType::RigidBody ) : 0;
	error = nullptr;
	return true;
}
