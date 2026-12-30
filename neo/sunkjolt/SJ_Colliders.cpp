#include "SJ_Colliders.h"

#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/DecoratedShape.h>
#include <algorithm>
#include <cmath>
#include <cstring>

using namespace JPH;

size_t idSJColliders::keyHash_t::operator()( const std::vector<unsigned>& key ) const
{
	return size_t( HashBytes( key.data(), unsigned( key.size() * sizeof( unsigned ) ) ) );
}

bool idSJColliders::Trace( const sjTraceInput_t& in, unsigned& index, const char*& error )
{
	index = 0;
	error = "trace input limits";
	if ( in.numVertices < 3 || in.numVertices > 32 || in.numEdges < 3 || in.numEdges > 32 ||
		 in.numFaces < 1 || in.numFaces > 16 ) return false;
	// Only counted fields participate. Do not compare native object padding,
	// edge zero, spare array slots or per-placement material overrides.
	std::vector<unsigned> key{ unsigned( in.type ), unsigned( in.numVertices ), unsigned( in.numEdges ),
		unsigned( in.numFaces ), unsigned( in.convex ) };
	auto append = [&]( const void* data, size_t words )
	{
		const size_t start = key.size();
		key.resize( start + words );
		memcpy( key.data() + start, data, words * sizeof( unsigned ) );
	};
	static_assert( sizeof( sjMapVertex_t ) == 3 * sizeof( unsigned ) );
	append( in.vertices, 3 * in.numVertices );
	append( in.edges + 1, 2 * in.numEdges );
	for ( int i = 0; i < in.numFaces; ++i )
	{
		const auto& face = in.faces[i];
		if ( face.numEdges < 3 || face.numEdges > 16 ) return false;
		append( face.normal, 3 );
		append( &face.dist, 1 );
		key.push_back( unsigned( face.numEdges ) );
		append( face.edges, face.numEdges );
	}
	const auto it = traces.find( key );
	if ( it != traces.end() )
	{
		index = it->second;
		++stats.reused;
		error = nullptr;
		return true;
	}
	auto trace = std::make_unique<idSJTraceShape>();
	if ( !trace->Build( in ) )
	{
		error = trace->LastError();
		return false;
	}
	assets.push_back( { std::move( trace ), nullptr, nullptr } );
	index = stats.shapes = unsigned( assets.size() );
	traces.emplace( std::move( key ), index );
	error = nullptr;
	return true;
}

bool idSJColliders::Model( const sjMapInput_t& input, JobSystem* jobs, unsigned& index, const char*& error )
{
	index = 0;
	auto mesh = std::make_unique<idSJWorldMesh>();
	sjMeshStats_t info;
	if ( !mesh->Build( input, info, jobs, sjMeshSource::EntityCM ) )
	{
		error = mesh->LastError();
		return false;
	}
	if ( mesh->Shape() )
	{
		assets.push_back( { nullptr, std::move( mesh ), nullptr } );
		index = stats.shapes = unsigned( assets.size() );
	}
	error = nullptr;
	return true;
}

namespace
{
Vec3 LoadVec3( const float v[3] ) { return Vec3( v[0], v[1], v[2] ); }

bool ValidPoint( const float v[3] )
{
	constexpr float limit = 65504.0f / SJ_METERS;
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

bool ValidTransform( const float origin[3], const float axis[3][3], Vec3& position, Quat& rotation, const char*& poseErr )
{
	if ( !ValidPoint( origin ) )
	{
		poseErr = "pose origin out of bounds";
		return false;
	}
	position = LoadVec3( origin ) * SJ_METERS;
	if ( !ValidAxisFinite( axis ) )
	{
		poseErr = "pose axis non-unit";
		return false;
	}
	const Vec3 x = LoadVec3( axis[0] ), y = LoadVec3( axis[1] ), z = LoadVec3( axis[2] );
	// Reject scale, skew and handedness changes. Normalizing the quaternion
	// only removes accumulated roundoff from a native rotation.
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
	rotation = Mat44( Vec4( x, 0 ), Vec4( y, 0 ), Vec4( z, 0 ), Vec4( 0, 0, 0, 1 ) ).GetQuaternion().Normalized();
	if ( !rotation.IsNormalized() )
	{
		poseErr = "pose invalid quaternion";
		return false;
	}
	return true;
}

bool Pose( const sjColliderEdit_t& e, Vec3& position, Quat& rotation, const char*& poseErr )
{
	return ValidTransform( e.origin, e.axis, position, rotation, poseErr );
}
}

bool idSJColliders::Compound( unsigned map, const sjCompoundPart_t* parts, unsigned numParts, unsigned& index, const char*& error )
{
	index = 0;
	if ( !map || !parts || numParts < 1u || numParts > 128u )
	{
		error = "invalid compound part count";
		return false;
	}

	std::vector<unsigned> key;
	key.reserve( 1u + size_t( numParts ) * 16u );
	key.push_back( numParts );
	auto pushFloatBits = [&]( float f )
	{
		unsigned bits = 0;
		static_assert( sizeof( float ) == sizeof( unsigned ) );
		std::memcpy( &bits, &f, sizeof( bits ) );
		if ( ( bits & 0x7FFFFFFFu ) == 0u ) bits = 0u;
		key.push_back( bits );
	};

	std::uint64_t seenLo = 0, seenHi = 0;
	for ( unsigned i = 0; i < numParts; ++i )
	{
		const auto& inPart = parts[i];
		if ( inPart.shape.map != map || !inPart.shape.index || inPart.shape.index > assets.size() )
		{
			error = "invalid compound part shape";
			return false;
		}
		const auto& childAsset = assets[inPart.shape.index - 1];
		if ( !childAsset.trace || !childAsset.trace->IsSolid() || !( childAsset.trace->Shape()->GetInnerRadius() > 0.0f ) )
		{
			error = "compound part must be solid trace";
			return false;
		}
		if ( inPart.partId >= 128u )
		{
			error = "compound partId out of range";
			return false;
		}
		const std::uint64_t bit = std::uint64_t( 1 ) << ( inPart.partId & 63u );
		std::uint64_t& word = ( inPart.partId < 64u ) ? seenLo : seenHi;
		if ( ( word & bit ) != 0 )
		{
			error = "duplicate compound partId";
			return false;
		}
		word |= bit;

		Vec3 posSI;
		Quat rot;
		if ( !ValidTransform( inPart.origin, inPart.axis, posSI, rot, error ) )
		{
			return false;
		}

		key.push_back( inPart.shape.index );
		for ( int c = 0; c < 3; ++c ) pushFloatBits( inPart.origin[c] );
		for ( int r = 0; r < 3; ++r )
			for ( int c = 0; c < 3; ++c ) pushFloatBits( inPart.axis[r][c] );
		key.push_back( inPart.partId );
		key.push_back( inPart.contents );
		key.push_back( unsigned( inPart.material ) );
	}

	const auto it = compounds.find( key );
	if ( it != compounds.end() )
	{
		index = it->second;
		++stats.reused;
		error = nullptr;
		return true;
	}

	auto comp = std::make_unique<compoundAsset_t>();
	comp->parts.reserve( numParts );
	std::fill( std::begin( comp->partIndexById ), std::end( comp->partIndexById ), std::int16_t( -1 ) );

	MutableCompoundShapeSettings settings;
	for ( unsigned i = 0; i < numParts; ++i )
	{
		const auto& inPart = parts[i];
		const auto& childAsset = assets[inPart.shape.index - 1];
		Vec3 posSI;
		Quat rot;
		if ( !ValidTransform( inPart.origin, inPart.axis, posSI, rot, error ) )
		{
			return false;
		}

		comp->partIndexById[inPart.partId] = std::int16_t( i );
		comp->unionPartContents |= inPart.contents;
		comp->parts.push_back( { inPart.shape.index, posSI, rot, inPart.partId, inPart.contents, inPart.material } );
		settings.AddShape( posSI, rot, childAsset.trace->Shape(), uint32( inPart.partId ) );
	}

	const ShapeSettings::ShapeResult res = settings.Create();
	if ( res.HasError() || !res.Get() )
	{
		error = "Jolt rejected compound shape";
		return false;
	}
	const auto* createdShape = static_cast<const MutableCompoundShape*>( res.Get().GetPtr() );
	if ( !( createdShape->GetInnerRadius() > 0.0f ) )
	{
		error = "collapsed compound shape";
		return false;
	}
	comp->templateShape = createdShape;
	comp->allMaskLo = seenLo;
	comp->allMaskHi = seenHi;

	assets.push_back( { nullptr, nullptr, std::move( comp ) } );
	index = stats.shapes = unsigned( assets.size() );
	compounds.emplace( std::move( key ), index );
	error = nullptr;
	return true;
}

RefConst<MutableCompoundShape> idSJColliders::BuildFilteredCompound(
	const compoundAsset_t& comp, std::uint64_t maskLo, std::uint64_t maskHi, unsigned& outActiveCount ) const
{
	const std::uint64_t effLo = maskLo & comp.allMaskLo;
	const std::uint64_t effHi = maskHi & comp.allMaskHi;
	if ( effLo == comp.allMaskLo && effHi == comp.allMaskHi )
	{
		outActiveCount = unsigned( comp.parts.size() );
		return comp.templateShape;
	}
	if ( effLo == 0 && effHi == 0 )
	{
		outActiveCount = 0;
		return nullptr;
	}
	Ref<MutableCompoundShape> cloned = comp.templateShape->Clone();
	unsigned active = 0;
	for ( int idx = int( comp.parts.size() ) - 1; idx >= 0; --idx )
	{
		const unsigned pid = comp.parts[size_t( idx )].partId;
		const std::uint64_t bit = std::uint64_t( 1 ) << ( pid & 63u );
		const std::uint64_t word = ( pid < 64u ) ? effLo : effHi;
		if ( ( word & bit ) == 0 )
		{
			cloned->RemoveShape( unsigned( idx ) );
		}
		else
		{
			++active;
		}
	}
	outActiveCount = active;
	return RefConst<MutableCompoundShape>( cloned.GetPtr() );
}

bool idSJColliders::DecodeCompoundSubShape( const slot_t& s, const Shape* bodyShape, SubShapeID subId, compoundDecoded_t& out ) const
{
	if ( !bodyShape || !s.edit.shape.index || s.edit.shape.index > assets.size() ) return false;
	const auto& comp = assets[s.edit.shape.index - 1].compound;
	if ( !comp ) return false;
	const Shape* shape = bodyShape;
	while ( shape && shape->GetType() == EShapeType::Decorated )
	{
		shape = static_cast<const DecoratedShape*>( shape )->GetInnerShape();
	}
	if ( !shape || shape->GetSubType() != EShapeSubType::MutableCompound ) return false;
	const auto* liveCompound = static_cast<const MutableCompoundShape*>( shape );
	if ( !liveCompound->IsSubShapeIDValid( subId ) ) return false;
	SubShapeID remainder;
	const uint32 subIdx = liveCompound->GetSubShapeIndexFromID( subId, remainder );
	const unsigned partId = liveCompound->GetCompoundUserData( subIdx );
	if ( partId >= 128u ) return false;
	const int partIdx = comp->partIndexById[partId];
	if ( partIdx < 0 || size_t( partIdx ) >= comp->parts.size() ) return false;
	const compoundPart_t& part = comp->parts[size_t( partIdx )];
	if ( !part.traceAssetIndex || part.traceAssetIndex > assets.size() ) return false;
	const idSJTraceShape* childTrace = assets[part.traceAssetIndex - 1].trace.get();
	if ( !childTrace ) return false;
	out.part = &part;
	out.childTrace = childTrace;
	out.remainder = remainder;
	out.partId = partId;
	out.contents = ( s.edit.contents == 0u ) ? 0u : ( part.contents ? part.contents : s.edit.contents );
	out.material = part.material >= 0 ? unsigned( part.material ) : s.edit.material;
	return true;
}

sjUpdateResult_t idSJColliders::Apply( idSJWorld& world, idSJRuntime& runtime, unsigned map,
						   const sjColliderEdit_t* edits, unsigned count, float hz, const char*& error, sjRigidFrame_t* frame, bool skipPreflight )
{
	error = "invalid batch header";
	auto& physics = world.physics;
	auto& bodies = physics.GetBodyInterface();
	usePrescribedLayer = world.HasPrescribedLayer();
	activeMoversInBatch = 0;
	if ( !skipPreflight && ( !map || !SJ_ValidRate( hz ) || ( count && !edits ) || count > SJ_CLIP_SLOTS ) ) return { sjUpdateResult_t::Rejected };
	pending.clear();
	pending.resize( count );
	insertions.clear();
	pendingFloatSleepSlots.clear();
	auto population = [&]( sjMotion_t m ) -> unsigned&
	{
		return m == SJ_FIXED ? stats.fixed : m == SJ_MOVER ? stats.movers : m == SJ_PROXY ? stats.proxies : stats.rigids;
	};
	// Preflight the whole batch before changing any existing placement.
	unsigned creates = 0, removals = 0;
	bool rigidBatch = stats.rigids != 0, rigidEdits = false, gravityChanged = false;
	for ( unsigned i = 0; i < count; ++i )
	{
		const auto& e = edits[i];
		const sjUpdateResult_t rejected{ sjUpdateResult_t::Rejected, e.slot };
		if ( !skipPreflight && ( e.serial < SJ_CLIP_SLOTS || e.serial % SJ_CLIP_SLOTS != e.slot ||
			 e.shape.map != map || ( i && edits[i-1].slot >= e.slot ) ) )
		{
			error = "invalid slot serial";
			return rejected;
		}
		const slot_t* old = e.slot < slots.size() ? &slots[e.slot] : nullptr;
		if ( !skipPreflight && old && e.serial < old->edit.serial )
		{
			error = "invalid slot serial";
			return rejected;
		}
		const bool live = old && !old->body.IsInvalid();
		if ( !e.shape.index )
		{
			if ( live ) ++removals;
			continue;
		}
		if ( !skipPreflight )
		{
			const bool emptyCompound = e.shape.index <= assets.size() && assets[e.shape.index - 1].compound &&
				CountActiveCompoundParts( *assets[e.shape.index - 1].compound, e.compoundMaskLo, e.compoundMaskHi ) == 0;
			if ( e.shape.index > assets.size() || ( !e.contents && e.motion != SJ_RIGID && !emptyCompound ) || !e.spawn ||
				 ( e.motion != SJ_FIXED && e.motion != SJ_MOVER && e.motion != SJ_PROXY && e.motion != SJ_RIGID ) )
			{
				error = "invalid shape/contents/motion";
				return rejected;
			}
			if ( !Pose( e, pending[i].position, pending[i].rotation, error ) ) return rejected;
			if ( old && old->edit.serial == e.serial && old->edit.shape.index &&
				( e.spawn != old->edit.spawn || e.shape.index != old->edit.shape.index ) )
			{
				error = "immutable shape or spawn changed";
				return rejected;
			}
		}
		else
		{
			pending[i].position = LoadVec3( e.origin ) * SJ_METERS;
			const Vec3 ax = LoadVec3( e.axis[0] ), ay = LoadVec3( e.axis[1] ), az = LoadVec3( e.axis[2] );
			pending[i].rotation = Mat44( Vec4( ax, 0 ), Vec4( ay, 0 ), Vec4( az, 0 ), Vec4( 0, 0, 0, 1 ) ).GetQuaternion().Normalized();
		}
		auto& p = pending[i];
		const auto& asset = assets[e.shape.index - 1];
		if ( asset.compound )
		{
			p.compoundActiveCount = CountActiveCompoundParts( *asset.compound, e.compoundMaskLo, e.compoundMaskHi );
			if ( old && old->edit.serial == e.serial && old->edit.shape.index == e.shape.index )
			{
				const std::uint64_t oldLo = old->edit.compoundMaskLo & asset.compound->allMaskLo;
				const std::uint64_t oldHi = old->edit.compoundMaskHi & asset.compound->allMaskHi;
				const std::uint64_t newLo = e.compoundMaskLo & asset.compound->allMaskLo;
				const std::uint64_t newHi = e.compoundMaskHi & asset.compound->allMaskHi;
				p.compoundMaskChanged = ( oldLo != newLo || oldHi != newHi );
			}
		}
		const bool nowEmpty = asset.compound && p.compoundActiveCount == 0;
		p.create = !nowEmpty && ( !live || old->edit.serial != e.serial || old->edit.motion != e.motion );
		p.retire = live && ( nowEmpty || old->edit.serial != e.serial || old->edit.motion != e.motion );
		p.invalidate = !p.create && !nowEmpty && ( e.owner != old->edit.owner || e.group != old->edit.group ||
			e.contents != old->edit.contents || e.team != old->edit.team ||
			e.groundSupportSerial != old->edit.groundSupportSerial || p.compoundMaskChanged );
		if ( e.motion == SJ_RIGID )
		{
			p.freshRigid = !live || old->edit.serial != e.serial || old->edit.motion != SJ_RIGID;
			if ( !PrepareRigid( e, old, p, skipPreflight ) )
			{
				error = "invalid rigid input";
				return rejected;
			}
			if ( nowEmpty ) p.create = false;
			else if ( p.create ) p.retire = live;
			if ( !nowEmpty )
			{
				gravityChanged |= p.create || p.retire || ( live && LoadVec3( e.rigid->gravity ) != LoadVec3( old->rigid.gravity ) );
				rigidBatch = rigidEdits = true;
			}
			else if ( p.retire )
			{
				rigidBatch = true;
			}
		}
		if ( asset.compound && !nowEmpty && ( p.create || p.compoundMaskChanged ) )
		{
			unsigned builtActiveCount = 0;
			p.compoundShape = BuildFilteredCompound( *asset.compound, e.compoundMaskLo, e.compoundMaskHi, builtActiveCount );
		}
		if ( p.create ) ++creates;
		if ( p.retire ) ++removals;
	}
	error = "collider body capacity";
	if ( !skipPreflight && creates > physics.GetMaxBodies() - physics.GetNumBodies() + removals ) return { sjUpdateResult_t::Rejected };
	if ( count && slots.size() <= edits[count-1].slot ) slots.resize( edits[count-1].slot + 1 );
	insertions.reserve( creates );
	for ( unsigned i = 0; i < count; ++i )
	{
		const auto& e = edits[i];
		const auto& old = slots[e.slot];
		if ( !pending[i].create ) continue;
		auto& p = pending[i];
		const Shape* createShape = p.compoundShape ? p.compoundShape.GetPtr() : assets[e.shape.index - 1].Shape();
		// All prescribed objects collide with rigids only. When the opt-in 3rd
		// broadphase layer is active, movers and proxies live in SJ_PRESCRIBED
		// so actor motion never dirties the static world QuadTree.
		BodyCreationSettings settings( createShape, p.position, p.rotation,
			e.motion == SJ_FIXED ? EMotionType::Static : e.motion == SJ_RIGID ? EMotionType::Dynamic : EMotionType::Kinematic,
			ObjectLayerFor( e.motion, usePrescribedLayer ) );
		SJ_ApplyBodySettings( settings );
		settings.mUserData = uint64( e.slot ) + 1;
		if ( e.motion == SJ_RIGID )
		{
			CreateRigid( physics, settings, e, old, p );
		}
		else if ( e.motion != SJ_FIXED )
		{
			// Mesh shapes have no volume. Jolt requires a nonsingular mass
			// record when allocating motion properties even for a prescribed
			// body. No mass or inertia from this record participates in solving.
			settings.mOverrideMassProperties = EOverrideMassProperties::MassAndInertiaProvided;
			settings.mMassPropertiesOverride.mMass = 1;
			settings.mMassPropertiesOverride.mInertia = Mat44::sIdentity();
		}
		p.created = bodies.CreateBodyWithoutID( settings );
		if ( p.created && p.inertiaUnit != 1.0f )
		{
			auto* mp = p.created->GetMotionProperties();
			mp->SetInverseInertia( mp->GetInverseInertiaDiagonal() / p.inertiaUnit, mp->GetInertiaRotation() );
		}
		if ( !p.created )
		{
			for ( auto& item : pending ) if ( item.created ) bodies.DestroyBodyWithoutID( item.created );
			return { sjUpdateResult_t::Rejected, e.slot };
		}
	}
	// Allocate all objects before retirement, then release all outgoing
	// IDs before assigning new IDs. A full world can replace an entire
	// batch. The owner holds exclusive access throughout both passes.
	for ( unsigned i = 0; i < count; ++i )
	{
		const auto& e = edits[i];
		auto& s = slots[e.slot];
		if ( s.body.IsInvalid() || ( e.shape.index && !pending[i].created && !pending[i].retire ) ) continue;
		const bool preserveRigidIncarnation = e.shape.index && e.motion == SJ_RIGID && !pending[i].freshRigid && pending[i].created != nullptr;
		if ( e.shape.index && pending[i].retire && !pending[i].created && s.edit.shape.index > 0 &&
			 s.edit.shape.index <= assets.size() && assets[s.edit.shape.index - 1].compound )
		{
			const auto& comp = *assets[s.edit.shape.index - 1].compound;
			WakeRemovedCompoundParts( physics, s, comp, s.edit.compoundMaskLo & comp.allMaskLo, s.edit.compoundMaskHi & comp.allMaskHi, 0, 0 );
		}
		else
		{
			WakeNeighbors( physics, s );
		}
		if ( s.edit.motion == SJ_RIGID )
		{
			rigids.erase( std::lower_bound( rigids.begin(), rigids.end(), s.edit.slot ) );
			gravityChanged = true;
			if ( !preserveRigidIncarnation )
			{
				s.reportedAsleep = false;
				s.sleepTracked = false;
				s.sleepPoseReset = false;
				s.lastFluidSurfaceZ = -1.0e30f;
				s.lastFluidVel[0] = s.lastFluidVel[1] = s.lastFluidVel[2] = 0.0f;
				s.floatEquilTimer = 0.0f;
				s.carryContactShare = 0.0f;
				s.hadFluidLastStep = false;
				if ( s.carried )
				{
					s.carried = false;
					RemoveCarryEntry( physics, s.edit.serial );
				}
			}
		}
		bodies.RemoveBody( s.body );
		bodies.DestroyBody( s.body );
		s.body = BodyID();
		s.wakeOnRelease = false;
		s.movedThisStep = false;
		--population( s.edit.motion );
		++stats.destroyed;
	}
	const unsigned snaps = stats.snaps;
	bool advance = false;
	bool shapeMutated = false;
	for ( unsigned i = 0; i < count; ++i )
	{
		const auto& e = edits[i];
		auto& s = slots[e.slot];
		auto& p = pending[i];
		const bool isCompound = e.shape.index > 0 && assets[e.shape.index - 1].compound != nullptr;
		const bool nowEmpty = isCompound && p.compoundActiveCount == 0;
		if ( p.created )
		{
			// The only assign failure for a fresh, ID-less body is lack
			// of capacity. The serialized preflight reserves that space.
			if ( !bodies.AssignBodyID( p.created ) )
			{
				error = "collider ID allocation invariant";
				for ( auto& item : pending ) if ( item.created ) bodies.DestroyBodyWithoutID( item.created );
				for ( auto id : insertions ) bodies.DestroyBody( id );
				return { sjUpdateResult_t::StepFailed, e.slot };
			}
			s.body = p.created->GetID();
			s.inertiaUnit = p.inertiaUnit;
			s.compoundEmpty = false;
			s.movedThisStep = false;
			p.created = nullptr;
			insertions.push_back( s.body );
			if ( e.motion == SJ_RIGID )
			{
				rigids.insert( std::lower_bound( rigids.begin(), rigids.end(), e.slot ), e.slot );
				if ( pending[i].freshRigid )
				{
					s.lastFluidSurfaceZ = -1.0e30f;
					s.lastFluidVel[0] = s.lastFluidVel[1] = s.lastFluidVel[2] = 0.0f;
					s.floatEquilTimer = 0.0f;
					s.carryContactShare = 0.0f;
					s.hadFluidLastStep = false;
				}
			}
			++population( e.motion );
			++stats.created;
		}
		else if ( e.shape.index && !s.body.IsInvalid() && p.compoundMaskChanged && p.compoundShape )
		{
			const auto& comp = *assets[e.shape.index - 1].compound;
			const std::uint64_t oldEffLo = s.edit.compoundMaskLo & comp.allMaskLo;
			const std::uint64_t oldEffHi = s.edit.compoundMaskHi & comp.allMaskHi;
			const std::uint64_t newEffLo = e.compoundMaskLo & comp.allMaskLo;
			const std::uint64_t newEffHi = e.compoundMaskHi & comp.allMaskHi;
			WakeRemovedCompoundParts( physics, s, comp, oldEffLo, oldEffHi, newEffLo, newEffHi );
			if ( e.motion == SJ_RIGID )
			{
				UpdateRigidMassProperties( physics, s, *e.rigid, p.compoundShape.GetPtr(), true, true );
				MarkSleepCandidate( e.slot );
			}
			else
			{
				bodies.SetShape( s.body, p.compoundShape.GetPtr(), false, EActivation::DontActivate );
			}
			if ( ( newEffLo & ~oldEffLo ) != 0 || ( newEffHi & ~oldEffHi ) != 0 )
			{
				WakeNeighbors( physics, s );
			}
			shapeMutated = true;
			s.compoundEmpty = false;
		}
		else if ( e.shape.index && !s.body.IsInvalid() && e.motion == SJ_RIGID && p.massPropsChanged )
		{
			const auto& asset = assets[e.shape.index - 1];
			const Shape* baseShape = nullptr;
			if ( asset.compound )
			{
				const Body* body = physics.GetBodyLockInterfaceNoLock().TryGetBody( s.body );
				if ( body )
				{
					baseShape = body->GetShape();
					if ( baseShape && baseShape->GetSubType() == EShapeSubType::OffsetCenterOfMass )
					{
						baseShape = static_cast<const DecoratedShape*>( baseShape )->GetInnerShape();
					}
				}
			}
			else
			{
				baseShape = asset.Shape();
			}
			if ( UpdateRigidMassProperties( physics, s, *e.rigid, baseShape, false, false ) )
			{
				shapeMutated = true;
			}
			if ( !e.rigid->setSleep )
			{
				p.wake = true;
				if ( e.rigid->held )
				{
					s.wakeOnRelease = true;
				}
			}
			if ( p.invalidate )
			{
				WakeNeighbors( physics, s );
				bodies.InvalidateContactCache( s.body );
			}
		}
		else if ( e.shape.index && !s.body.IsInvalid() && p.invalidate )
		{
			WakeNeighbors( physics, s );
			bodies.InvalidateContactCache( s.body );
		}
		else if ( nowEmpty || !e.shape.index )
		{
			s.compoundEmpty = nowEmpty;
		}
		if ( !p.create && e.shape.index && !s.body.IsInvalid() && e.motion == SJ_RIGID && e.rigid->resetPose )
		{
			WakeNeighbors( physics, s );
			++stats.snaps;
		}
		if ( !p.create && e.shape.index && !s.body.IsInvalid() && e.motion != SJ_RIGID && ( LoadVec3( e.origin ) != LoadVec3( s.edit.origin ) ||
			LoadVec3( e.axis[0] ) != LoadVec3( s.edit.axis[0] ) || LoadVec3( e.axis[1] ) != LoadVec3( s.edit.axis[1] ) ||
			LoadVec3( e.axis[2] ) != LoadVec3( s.edit.axis[2] ) ) )
		{
			s.movedThisStep = true;
			if ( e.motion == SJ_MOVER && e.continuous && ( frame || ( !rigidBatch && !ragdolls.HasAny() ) ) )
			{
				WakeNeighbors( physics, s );
				bodies.MoveKinematic( s.body, p.position, p.rotation, 1.0f / hz );
				++activeMoversInBatch;
				advance = p.moved = true;
				++stats.targets;
			}
			else
			{
				const Body* sBody = physics.GetBodyLockInterfaceNoLock().TryGetBody( s.body );
				const bool hadOldBounds = ( sBody != nullptr );
				AABox combinedBounds = hadOldBounds ? sBody->GetWorldSpaceBounds() : AABox();
				bodies.SetPositionAndRotation( s.body, p.position, p.rotation, EActivation::DontActivate );
				if ( sBody != nullptr )
				{
					if ( hadOldBounds ) combinedBounds.Encapsulate( sBody->GetWorldSpaceBounds() );
					else combinedBounds = sBody->GetWorldSpaceBounds();
					WakeNeighborsInBox( physics, s, combinedBounds );
				}
				else
				{
					WakeNeighbors( physics, s );
				}
				++stats.snaps;
			}
		}
		// A temporary withdrawal retains the incarnation's immutable
		// geometry and spawn identity for a future enable/relink.
		if ( e.shape.index || e.serial != s.edit.serial )
		{
			s.edit = e;
			s.edit.rigid = nullptr;
			if ( e.shape.index && e.motion == SJ_RIGID ) s.rigid = *e.rigid;
		}
	}
	if ( !insertions.empty() )
	{
		// The assigned bodies have bounds, but are not yet in the tree.
		// Wake existing neighbors without waking other sleeping spawns.
		if ( stats.rigids || ragdolls.HasAny() )
			for ( unsigned i = 0; i < count; ++i )
				if ( pending[i].create ) WakeNeighbors( physics, slots[edits[i].slot] );
		const int n = int( insertions.size() );
		auto state = bodies.AddBodiesPrepare( insertions.data(), n );
		bodies.AddBodiesFinalize( insertions.data(), n, state, EActivation::DontActivate );
	}
	if ( gravityChanged ) SetGravity( physics );
	std::vector<Ref<Constraint>> transientConstraints;
	struct transientCleanup_t
	{
		idSJColliders& self;
		PhysicsSystem& physics;
		std::vector<Ref<Constraint>>& constraints;
		std::vector<sjActorPush_t>& pushes;
		std::vector<sjActorWeight_t>& weights;
		bool clearQueues;
		~transientCleanup_t()
		{
			for ( auto& c : constraints ) physics.RemoveConstraint( c.GetPtr() );
			constraints.clear();
			if ( clearQueues )
			{
				const bool hadWeights = !weights.empty();
				pushes.clear();
				weights.clear();
				if ( hadWeights ) self.SyncStepListener( physics );
			}
		}
	} cleanup{ *this, physics, transientConstraints, queuedPushes, queuedWeights, frame != nullptr };
	if ( stats.rigids || ragdolls.HasAny() )
	{
		// Evaluate new filter relationships before applying explicit
		// sleep commands. The result must not depend on slot ordering.
		for ( unsigned i = 0; i < count; ++i )
			if ( pending[i].invalidate && !pending[i].create )
				WakeNeighbors( physics, slots[edits[i].slot] );
	}
	if ( frame && fluidQueryFn != nullptr && ( !rigids.empty() || ragdolls.HasAny() ) )
	{
		SyncStepListener( physics );
	}
	if ( stats.rigids )
	{
		for ( unsigned i = 0; i < count; ++i )
			if ( edits[i].shape.index && edits[i].motion == SJ_RIGID && !slots[edits[i].slot].body.IsInvalid() )
				UpdateRigid( physics, edits[i], pending[i], frame != nullptr );
		if ( frame )
		{
			if ( fluidQueryFn != nullptr && ( !rigids.empty() || ragdolls.HasAny() ) )
			{
				WakeSleepingFluids( physics );
			}
			const auto& locks = physics.GetBodyLockInterfaceNoLock();
			for ( const auto& entry : carryDrives )
			{
				const unsigned slotIdx = unsigned( entry.drive.rigidSerial % SJ_CLIP_SLOTS );
				if ( slotIdx >= slots.size() ) continue;
				auto& s = slots[slotIdx];
				if ( s.edit.serial != entry.drive.rigidSerial || s.edit.motion != SJ_RIGID ||
					 s.body.IsInvalid() || s.rigid.held ) continue;
				Body* body = locks.TryGetBody( s.body );
				if ( !body || !body->IsDynamic() ) continue;
				body->SetAllowSleeping( false );
				bodies.ActivateBody( s.body );
				MarkSleepCandidate( slotIdx );
				advance = true;
			}
			if ( !queuedPushes.empty() || !queuedWeights.empty() )
			{
				if ( ApplyActorActions( physics, transientConstraints ) ) advance = true;
				if ( !queuedWeights.empty() ) SyncStepListener( physics );
			}
			advance |= physics.GetNumActiveBodies( EBodyType::RigidBody ) != 0;
		}
	}
	else if ( frame && fluidQueryFn != nullptr && ragdolls.HasAny() )
	{
		WakeSleepingFluids( physics );
	}
	if ( frame && !advance && ragdolls.HasAny() )
	{
		advance = physics.GetNumActiveBodies( EBodyType::RigidBody ) != 0;
	}
	if ( advance )
	{
		idleSnapBatches = 0;
		lastHz = hz;
		if ( stats.rigids ) MarkActiveRigids( physics );
		++stats.steps;
		pendingFloatSleepSlots.clear();
		bool ok = world.Step( runtime, hz );
		if ( !ok && runtime.Temp()->IsEmpty() && world.updateError != EPhysicsUpdateError::None )
		{
			++stats.capacityWarnings;
			ok = true;
		}
		if ( ok && stats.rigids && !pendingFloatSleepSlots.empty() )
		{
			DrainPendingFloatSleepSlots( physics );
		}
		if ( ok && frame && stats.rigids )
		{
			MarkActiveRigids( physics );
			Publish( physics, *frame, hz <= 60 ? 2 : 1 );
		}
		for ( unsigned i = 0; i < count; ++i )
		{
			slots[edits[i].slot].movedThisStep = false;
			const auto& p = pending[i];
			if ( !p.moved ) continue;
			const auto id = slots[edits[i].slot].body;
			bodies.DeactivateBody( id );
			bodies.SetLinearAndAngularVelocity( id, Vec3::sZero(), Vec3::sZero() );
			bodies.SetPositionAndRotation( id, p.position, p.rotation, EActivation::DontActivate );
		}
		activeMoversInBatch = 0;
		error = "Jolt collider update";
		if ( !ok ) return { sjUpdateResult_t::StepFailed };
	}
	else
	{
		for ( unsigned i = 0; i < count; ++i )
		{
			slots[edits[i].slot].movedThisStep = false;
		}
		activeMoversInBatch = 0;
		if ( creates || removals || shapeMutated )
		{
			// FrameSync retires old broadphase nodes even while all bodies
			// sleep. Zero dt runs tree maintenance without advancing the clock.
			idleSnapBatches = 0;
			error = "Jolt broadphase maintenance";
			if ( physics.Update( 0.0f, 1, runtime.Temp(), runtime.Jobs() ) != EPhysicsUpdateError::None ) return { sjUpdateResult_t::StepFailed };
		}
		else if ( stats.snaps != snaps )
		{
			if ( ++idleSnapBatches >= 16u )
			{
				idleSnapBatches = 0;
				error = "Jolt broadphase maintenance";
				if ( physics.Update( 0.0f, 1, runtime.Temp(), runtime.Jobs() ) != EPhysicsUpdateError::None ) return { sjUpdateResult_t::StepFailed };
			}
		}
	}
	stats.awake = ( stats.rigids || ragdolls.HasAny() ) ? physics.GetNumActiveBodies( EBodyType::RigidBody ) : 0;
	// The player proxy can relink every tick, even on an idle map.
	// Only an explicit rigid edit needs a pose when the solver did no work.
	if ( !advance && frame && rigidEdits ) Publish( physics, *frame, 0 );
	if ( frame ) CollectSleepEvents( physics, *frame );
	error = nullptr;
	return { sjUpdateResult_t::Applied };
}

bool idSJColliders::Ray( const idSJWorld& world, const float start[3], const float end[3],
						const sjColliderQuery_t& query, sjColliderHit_t& hit ) const
{
	hit = {};
	if ( !ValidPoint( start ) || !ValidPoint( end ) || !query.mask ) return false;
	const RRayCast ray( LoadVec3( start ) * SJ_METERS, ( LoadVec3( end ) - LoadVec3( start ) ) * SJ_METERS );
	if ( ray.mDirection.LengthSq() == 0 ) return false;
	// The map owner serializes intake and diagnostics. An unfiltered closest
	// hit cannot be discarded afterwards, as it hides valid farther surfaces.
	struct collector_t final : CastRayCollector, BodyFilter
	{
		const idSJColliders& registry;
		const sjColliderQuery_t& filter;
		const BodyInterface& bodies;
		const BodyLockInterfaceNoLock& locks;
		RayCastResult best;
		const slot_t* selected = nullptr;

		collector_t( const idSJColliders& r, const sjColliderQuery_t& q, const BodyInterface& b, const BodyLockInterfaceNoLock& l ) :
			registry( r ), filter( q ), bodies( b ), locks( l ) {}

		const slot_t* Find( BodyID id ) const
		{
			const uint64 tag = bodies.GetUserData( id );
			if ( !tag || tag > registry.slots.size() ) return nullptr;
			const auto& s = registry.slots[size_t( tag - 1 )];
			return s.body == id ? &s : nullptr;
		}

		bool ShouldCollide( const BodyID& id ) const override
		{
			const auto* s = Find( id );
			if ( !s ) return false;
			const auto& e = s->edit;
			const auto& asset = registry.assets[e.shape.index - 1];
			const unsigned contents = ( e.contents == 0u ) ? 0u : ( asset.compound ? ( e.contents | asset.compound->unionPartContents ) : e.contents );
			if ( !( contents & filter.mask ) || ( filter.only && e.serial != filter.only ) ||
				 ( filter.group && e.group == filter.group ) ) return false;
			auto skip = [&]( unsigned spawn ) { return spawn && ( e.spawn == spawn || e.owner == spawn ); };
			return !filter.pass || ( !skip( filter.pass ) && !skip( filter.passOwner ) );
		}

		void AddHit( const RayCastResult& r ) override
		{
			const auto* s = Find( r.mBodyID );
			if ( !s || r.mFraction > best.mFraction ) return;
			const auto& asset = registry.assets[s->edit.shape.index - 1];
			compoundDecoded_t cur{};
			if ( asset.model )
			{
				if ( !asset.model->Source( r.mSubShapeID2, filter.mask ) ) return;
			}
			else if ( asset.compound )
			{
				const Body* body = locks.TryGetBody( r.mBodyID );
				if ( !body || !registry.DecodeCompoundSubShape( *s, body->GetShape(), r.mSubShapeID2, cur ) ) return;
				if ( !( cur.contents & filter.mask ) ) return;
			}
			if ( selected && r.mFraction == best.mFraction )
			{
				if ( s->edit.serial > selected->edit.serial ) return;
				if ( s == selected )
				{
					if ( asset.model )
					{
						if ( asset.model->Source( r.mSubShapeID2, filter.mask )->polygonID >=
							 asset.model->Source( best.mSubShapeID2, filter.mask )->polygonID ) return;
					}
					else if ( asset.compound )
					{
						compoundDecoded_t prev{};
						const Body* body = locks.TryGetBody( r.mBodyID );
						if ( !body || !registry.DecodeCompoundSubShape( *s, body->GetShape(), best.mSubShapeID2, prev ) ||
							 cur.partId >= prev.partId ) return;
					}
					else
					{
						return;
					}
				}
			}
			selected = s;
			best = r;
			// Jolt uses a strict comparison. Keep equally close candidates
			// eligible for a stable serial / source-polygon tie break.
			UpdateEarlyOutFraction( std::nextafter( r.mFraction, 2.0f ) );
		}
	};
	const auto& bodies = world.physics.GetBodyInterfaceNoLock();
	const auto& locks = world.physics.GetBodyLockInterfaceNoLock();
	collector_t result( *this, query, bodies, locks );
	RayCastSettings settings;
	settings.mBackFaceModeTriangles = EBackFaceMode::IgnoreBackFaces;
	settings.mTreatConvexAsSolid = false;
	world.physics.GetNarrowPhaseQuery().CastRay( ray, settings, result, {}, {}, result );
	if ( !result.selected ) return false;
	const auto& e = result.selected->edit;
	const auto& asset = assets[e.shape.index - 1];
	const auto sub = result.best.mSubShapeID2;
	const Vec3 point = ray.GetPointOnRay( result.best.mFraction );
	const auto transform = bodies.GetTransformedShape( result.best.mBodyID );
	const Vec3 normal = transform.GetWorldSpaceSurfaceNormal( sub, point );
	for ( int k = 0; k < 3; ++k )
	{
		hit.hit.point[k] = point[k] / SJ_METERS;
		hit.hit.normal[k] = normal[k];
	}
	hit.slot = e.slot;
	hit.serial = e.serial;
	hit.clipId = e.clipId;
	hit.map = e.shape.map;
	hit.spawn = e.spawn;
	hit.partId = -1;
	if ( asset.model )
	{
		const auto* p = asset.model->Source( sub, query.mask );
		hit.hit.polygonID = p->polygonID;
		hit.hit.materialID = p->materialID;
		hit.hit.contents = p->contents;
	}
	else if ( asset.compound )
	{
		compoundDecoded_t decoded{};
		const Body* body = locks.TryGetBody( result.best.mBodyID );
		if ( !body || !DecodeCompoundSubShape( *result.selected, body->GetShape(), sub, decoded ) ) return false;
		hit.partId = int( decoded.partId );
		hit.hit.polygonID = unsigned( decoded.childTrace->Face( decoded.remainder, ( transform.mShapeRotation * decoded.part->rot ).Conjugated() * normal ) );
		hit.hit.materialID = decoded.material;
		hit.hit.contents = decoded.contents;
	}
	else
	{
		hit.hit.polygonID = unsigned( asset.trace->Face( sub, transform.mShapeRotation.Conjugated() * normal ) );
		hit.hit.materialID = e.material;
		hit.hit.contents = e.contents;
	}
	return true;
}
