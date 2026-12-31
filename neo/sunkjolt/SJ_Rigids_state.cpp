#include "SJ_Rigids_local.h"

#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/StateRecorderImpl.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <unordered_set>

using namespace JPH;
using namespace sj_rigids_detail;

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
