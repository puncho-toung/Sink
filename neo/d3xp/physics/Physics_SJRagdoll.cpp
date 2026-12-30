/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 BFG Edition Source Code.  If not, see <http://www.gnu.org/licenses/>.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "../Game_local.h"
#include "../FluidSystem.h"
#include "Physics_SJRagdoll.h"
#include "Physics_SJWorld.h"
#include "../../sunkjolt/SJ_Ragdoll.h"
#include "../../idlib/hashing/FNV64.h"
#include <cmath>
#include <cstring>

static_assert( idPhysics_SJRagdoll::MAX_PARTS == int( SJ_RAGDOLL_MAX_PARTS ), "idPhysics_SJRagdoll::MAX_PARTS must match SJ_RAGDOLL_MAX_PARTS" );

idCVar sj_ragdolls( "sj_ragdolls", "1", CVAR_GAME | CVAR_BOOL, "use sunkJolt Jolt Ragdoll backend for eligible articulated figures when sj_rigidBodies is active" );
idCVar sj_maxActiveRagdolls( "sj_maxActiveRagdolls", "64", CVAR_GAME | CVAR_INTEGER, "soft cap on simultaneous active Jolt ragdolls before falling back to idPhysics_AF" );
idCVar sj_ragdollToneTime( "sj_ragdollToneTime", "0.30", CVAR_GAME | CVAR_FLOAT, "death muscle-tone stiffness decay duration in seconds for Jolt ragdolls" );
idCVar sj_ragdollJointDamping( "sj_ragdollJointDamping", "1.0", CVAR_GAME | CVAR_FLOAT, "multiplier on Jolt ragdoll viscous joint damping" );
idCVar sj_ragdollSettleTime( "sj_ragdollSettleTime", "5.0", CVAR_GAME | CVAR_FLOAT, "target settle duration in seconds for Jolt ragdolls" );

CLASS_DECLARATION( idPhysics_Base, idPhysics_SJRagdoll )
END_CLASS

namespace
{

idList<idPhysics_SJRagdoll*, TAG_PHYSICS_AF> sjLiveRagdolls;

struct sjRagdollDefCacheEntry_t
{
	unsigned				mapGeneration;
	const idDeclAF*			file;
	const idRenderModel*	modelHandle;
	int						modifiedAnim;
	bool					removeOrigin;
	float					targetTotalMass;
	unsigned				defIndex;
	int						numBodies;
	float					scaledTotalMass;
	float					scaledMasses[SJ_RAGDOLL_MAX_PARTS];
};

idList<sjRagdollDefCacheEntry_t, TAG_PHYSICS_AF> sjRagdollDefCache;

bool IsFiniteVec3( const idVec3& v )
{
	return std::isfinite( v.x ) && std::isfinite( v.y ) && std::isfinite( v.z );
}

bool IsFiniteMat3( const idMat3& m )
{
	return IsFiniteVec3( m[0] ) && IsFiniteVec3( m[1] ) && IsFiniteVec3( m[2] );
}

idMat3 SanitizeAxis( const idMat3& inAxis )
{
	if( !IsFiniteMat3( inAxis ) )
	{
		return mat3_identity;
	}
	idMat3 out = inAxis;
	out.OrthoNormalizeSelf();
	if( !IsFiniteMat3( out ) || out[0].LengthSqr() < 0.25f || out[1].LengthSqr() < 0.25f || out[2].LengthSqr() < 0.25f )
	{
		return mat3_identity;
	}
	if( out[0].Cross( out[1] ) * out[2] < 0.0f )
	{
		out[2] = out[0].Cross( out[1] );
		out[2].Normalize();
	}
	return out;
}

void StoreVec3( float dst[3], const idVec3& v )
{
	dst[0] = v.x;
	dst[1] = v.y;
	dst[2] = v.z;
}

void StoreMat3( float dst[3][3], const idMat3& m )
{
	for( int i = 0; i < 3; ++i )
	{
		dst[i][0] = m[i].x;
		dst[i][1] = m[i].y;
		dst[i][2] = m[i].z;
	}
}

idVec3 LoadVec3( const float src[3] )
{
	return idVec3( src[0], src[1], src[2] );
}

idMat3 LoadMat3( const float src[3][3] )
{
	return idMat3(
		src[0][0], src[0][1], src[0][2],
		src[1][0], src[1][1], src[1][2],
		src[2][0], src[2][1], src[2][2] );
}

bool SJ_GetAFJointTransform( void* model, const idJointMat* frame, const char* jointName, idVec3& origin, idMat3& axis )
{
	idAnimator* anim = reinterpret_cast<idAnimator*>( model );
	const jointHandle_t joint = anim->GetJointHandle( jointName );
	if( joint >= 0 && joint < anim->NumJoints() )
	{
		origin = frame[joint].ToVec3();
		axis = frame[joint].ToMat3();
		return true;
	}
	return false;
}

bool BuildTraceInput( const idTraceModel& trm, sjTraceInput_t& in )
{
	if( trm.type == TRM_BOX && trm.numVerts == 8 )
	{
		int j = 1;
		while( j < 8 && trm.verts[j] == trm.verts[0] )
		{
			++j;
		}
		if( j == 8 )
		{
			return false;
		}
	}
	in = {};
	in.type = trm.type;
	in.convex = trm.isConvex;
	in.numVertices = trm.numVerts;
	in.numEdges = trm.numEdges;
	in.numFaces = trm.numPolys;
	if( in.numVertices < 3 || in.numVertices > 32 ||
		in.numEdges < 3 || in.numEdges > 32 ||
		in.numFaces < 1 || in.numFaces > 16 )
	{
		return false;
	}
	for( int i = 0; i < in.numVertices; ++i )
	{
		const idVec3& v = trm.verts[i];
		if( !IsFiniteVec3( v ) )
		{
			return false;
		}
		in.vertices[i] = { v.x, v.y, v.z };
	}
	for( int i = 1; i <= in.numEdges; ++i )
	{
		in.edges[i][0] = trm.edges[i].v[0];
		in.edges[i][1] = trm.edges[i].v[1];
	}
	for( int i = 0; i < in.numFaces; ++i )
	{
		const traceModelPoly_t& p = trm.polys[i];
		sjTraceFace_t& face = in.faces[i];
		if( p.numEdges < 3 || p.numEdges > 16 || !IsFiniteVec3( p.normal ) || !std::isfinite( p.dist ) )
		{
			return false;
		}
		face.numEdges = p.numEdges;
		face.dist = p.dist;
		for( int k = 0; k < 3; ++k )
		{
			face.normal[k] = p.normal[k];
		}
		for( int j = 0; j < p.numEdges; ++j )
		{
			face.edges[j] = p.edges[j];
		}
	}
	return true;
}

bool IsTorsoOrPelvisName( const idStr& bodyName )
{
	idStr lower = bodyName;
	lower.ToLower();
	return idStr::FindText( lower.c_str(), "waist", true ) >= 0 ||
		   idStr::FindText( lower.c_str(), "pelvis", true ) >= 0 ||
		   idStr::FindText( lower.c_str(), "chest", true ) >= 0 ||
		   idStr::FindText( lower.c_str(), "torso", true ) >= 0 ||
		   idStr::FindText( lower.c_str(), "body", true ) >= 0 ||
		   idStr::FindText( lower.c_str(), "spine", true ) >= 0;
}

float AnatomicalTwistHalfDeg( const idStr& constraintName )
{
	idStr lower = constraintName;
	lower.ToLower();
	if( idStr::FindText( lower.c_str(), "waist", true ) >= 0 )
	{
		return 20.0f;
	}
	if( idStr::FindText( lower.c_str(), "head", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "neck", true ) >= 0 )
	{
		return 45.0f;
	}
	if( idStr::FindText( lower.c_str(), "ruparm", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "luparm", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "shoulder", true ) >= 0 )
	{
		return 45.0f;
	}
	if( idStr::FindText( lower.c_str(), "rloarm", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "lloarm", true ) >= 0 )
	{
		return 35.0f;
	}
	if( idStr::FindText( lower.c_str(), "rupleg", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "lupleg", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "hip", true ) >= 0 )
	{
		return 30.0f;
	}
	return 25.0f;
}

void ClassifyJointProfile( const idStr& constraintName, float& outToneStiffness, float& outViscousDamping, float& outTorqueScale )
{
	idStr lower = constraintName;
	lower.ToLower();
	if( idStr::FindText( lower.c_str(), "waist", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "spine", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "pelvis", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "chest", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "torso", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "body", true ) >= 0 )
	{
		outToneStiffness = 42.0f;
		outViscousDamping = 4.2f;
		outTorqueScale = 1.4f;
		return;
	}
	if( idStr::FindText( lower.c_str(), "knee", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "loleg", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "ankle", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "foot", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "elbow", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "loarm", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "wrist", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "hand", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "neck", true ) >= 0 ||
		idStr::FindText( lower.c_str(), "head", true ) >= 0 )
	{
		outToneStiffness = 18.0f;
		outViscousDamping = 2.2f;
		outTorqueScale = 0.55f;
		return;
	}
	// Proximal (hips, shoulders, upper arms/legs) and default fallback.
	outToneStiffness = 30.0f;
	outViscousDamping = 3.4f;
	outTorqueScale = 1.0f;
}

void ApplyJointTorqueCaps( sjRagdollJointDef_t& joint, const sjRagdollPartDef_t& childPart, float torqueScale )
{
	const float childMassKg = Max( 0.25f, childPart.mass * 0.45359237f );
	const float limbHalfExtentU = ( childPart.shapeType == SJ_RSHAPE_CAPSULE )
		? ( childPart.halfHeight + childPart.radius )
		: Max( childPart.halfExtents[0], Max( childPart.halfExtents[1], childPart.halfExtents[2] ) );
	const float limbRadiusM = idMath::ClampFloat( 0.12f, 0.75f, limbHalfExtentU * 0.0254f );
	joint.toneTorqueCapNm = idMath::ClampFloat( 10.0f, 120.0f, 1.8f * childMassKg * 9.81f * limbRadiusM * torqueScale );
	joint.passiveTorqueCapNm = idMath::ClampFloat( 2.0f, 25.0f, 0.35f * childMassKg * 9.81f * limbRadiusM * torqueScale );
}

void MakeOrthonormalPair( const idVec3& rawPrimary, const idVec3& rawSecondary, const idVec3& fallbackDir, idVec3& outPrimary, idVec3& outSecondary )
{
	outPrimary = IsFiniteVec3( rawPrimary ) ? rawPrimary : vec3_zero;
	if( outPrimary.Normalize() < 1.0e-4f )
	{
		outPrimary = IsFiniteVec3( fallbackDir ) ? fallbackDir : idVec3( 1.0f, 0.0f, 0.0f );
		if( outPrimary.Normalize() < 1.0e-4f )
		{
			outPrimary.Set( 1.0f, 0.0f, 0.0f );
		}
	}

	outSecondary = IsFiniteVec3( rawSecondary ) ? rawSecondary : vec3_zero;
	outSecondary -= outPrimary * ( outSecondary * outPrimary );
	if( outSecondary.Normalize() < 1.0e-4f )
	{
		idVec3 tmp;
		outPrimary.OrthogonalBasis( outSecondary, tmp );
		outSecondary.Normalize();
	}
}

idVec3 RotatePlaneShortestArc( const idVec3& fromTwist, const idVec3& fromPlane, const idVec3& toTwist )
{
	const float dot = idMath::ClampFloat( -1.0f, 1.0f, fromTwist * toTwist );
	idVec3 outPlane = fromPlane;
	if( dot < -0.9999f )
	{
		// 180 deg rotation around fromPlane maps fromTwist -> -fromTwist and leaves fromPlane invariant.
		outPlane = fromPlane;
	}
	else if( dot < 0.999999f )
	{
		// Shortest-arc Rodrigues rotation from fromTwist to toTwist:
		// R(v) = v * cos + (u x v) + u * ((u . v) / (1 + cos)), where u = fromTwist x toTwist.
		const idVec3 rotAxis = fromTwist.Cross( toTwist );
		outPlane = fromPlane * dot + rotAxis.Cross( fromPlane ) + rotAxis * ( ( rotAxis * fromPlane ) / ( 1.0f + dot ) );
	}
	outPlane -= toTwist * ( outPlane * toTwist );
	if( outPlane.Normalize() < 1.0e-4f )
	{
		idVec3 tmp;
		toTwist.OrthogonalBasis( outPlane, tmp );
		outPlane.Normalize();
	}
	return outPlane;
}

uint64_t HashRagdollDef( const char* declName, const sjRagdollDef_t& def )
{
	uint64_t h = FNV64_Init();
	if( declName != NULL )
	{
		h = FNV64_Update( h, declName, std::strlen( declName ) );
	}
	h = FNV64_UpdateU32( h, def.numParts );
	h = FNV64_UpdateU32( h, def.numJoints );
	h = FNV64_UpdateU8( h, def.selfCollision ? 1u : 0u );
	h = FNV64_UpdateFloat( h, def.friction );
	h = FNV64_UpdateFloat( h, def.restitution );
	h = FNV64_UpdateFloat( h, def.linearDamping );
	h = FNV64_UpdateFloat( h, def.angularDamping );

	for( unsigned i = 0; i < def.numParts; ++i )
	{
		const sjRagdollPartDef_t& p = def.parts[i];
		h = FNV64_UpdateU32( h, unsigned( p.shapeType ) );
		h = FNV64_UpdateU32( h, p.traceShape.index );
		h = FNV64_UpdateFloat( h, p.halfHeight );
		h = FNV64_UpdateFloat( h, p.radius );
		for( int k = 0; k < 3; ++k )
		{
			h = FNV64_UpdateFloat( h, p.halfExtents[k] );
			h = FNV64_UpdateFloat( h, p.centerOfMass[k] );
			h = FNV64_UpdateFloat( h, p.bindOrigin[k] );
		}
		for( int r = 0; r < 3; ++r )
		{
			for( int c = 0; c < 3; ++c )
			{
				h = FNV64_UpdateFloat( h, p.bindAxis[r][c] );
			}
		}
		h = FNV64_UpdateFloat( h, p.mass );
		h = FNV64_UpdateI32( h, p.parentIdx );
		h = FNV64_UpdateU8( h, p.selfCollide ? 1u : 0u );
		h = FNV64_UpdateU8( h, p.linearCast ? 1u : 0u );
	}

	for( unsigned i = 0; i < def.numJoints; ++i )
	{
		const sjRagdollJointDef_t& j = def.joints[i];
		h = FNV64_UpdateU32( h, unsigned( j.type ) );
		h = FNV64_UpdateI32( h, j.parentIdx );
		h = FNV64_UpdateI32( h, j.childIdx );
		for( int k = 0; k < 3; ++k )
		{
			h = FNV64_UpdateFloat( h, j.anchor[k] );
			h = FNV64_UpdateFloat( h, j.twistAxis[k] );
			h = FNV64_UpdateFloat( h, j.planeAxis[k] );
			h = FNV64_UpdateFloat( h, j.twistAxis2[k] );
			h = FNV64_UpdateFloat( h, j.planeAxis2[k] );
		}
		h = FNV64_UpdateFloat( h, j.normalHalfConeRad );
		h = FNV64_UpdateFloat( h, j.planeHalfConeRad );
		h = FNV64_UpdateFloat( h, j.twistMinRad );
		h = FNV64_UpdateFloat( h, j.twistMaxRad );
		h = FNV64_UpdateFloat( h, j.viscousDamping );
		h = FNV64_UpdateFloat( h, j.toneStiffness );
		h = FNV64_UpdateFloat( h, j.toneTorqueCapNm );
		h = FNV64_UpdateFloat( h, j.passiveTorqueCapNm );
		h = FNV64_UpdateU8( h, j.pyramidSwing ? 1u : 0u );
		h = FNV64_UpdateU8( h, j.useSeparateChildAxes ? 1u : 0u );
	}

	return ( h != 0 ) ? h : 1ULL;
}

idPhysics_SJRagdoll* FindLiveRagdoll( unsigned generation, unsigned handle )
{
	if( generation == 0 || handle == 0 )
	{
		return NULL;
	}
	for( int i = 0; i < sjLiveRagdolls.Num(); ++i )
	{
		idPhysics_SJRagdoll* rag = sjLiveRagdolls[i];
		if( rag != NULL && rag->GetMapGeneration() == generation && rag->GetHandle() == handle )
		{
			return rag;
		}
	}
	return NULL;
}

idPhysics_SJRagdoll* ResolvePublishedRagdoll( unsigned generation, const sjRagdollPublished_t& pub )
{
	if( generation == 0 || pub.handle == 0 )
	{
		return NULL;
	}
	if( pub.entityTag != 0 )
	{
		const int entNum = int( pub.entityTag & ( MAX_GENTITIES - 1 ) );
		if( entNum >= 0 && entNum < ENTITYNUM_WORLD )
		{
			idEntity* ent = gameLocal.entities[entNum];
			if( ent != NULL && unsigned( gameLocal.GetSpawnId( ent ) ) == unsigned( pub.entityTag ) )
			{
				idPhysics* phys = ent->GetPhysics();
				if( phys != NULL && phys->IsType( idPhysics_SJRagdoll::Type ) )
				{
					idPhysics_SJRagdoll* rag = static_cast<idPhysics_SJRagdoll*>( phys );
					if( rag->GetMapGeneration() == generation && rag->GetHandle() == pub.handle )
					{
						return rag;
					}
				}
			}
		}
	}
	return FindLiveRagdoll( generation, pub.handle );
}

} // anonymous namespace

/*
================
idPhysics_SJRagdoll::idPhysics_SJRagdoll
================
*/
idPhysics_SJRagdoll::idPhysics_SJRagdoll()
{
	backingAFPhysics = NULL;
	mapGeneration = 0;
	ragdollHandle = 0;
	numParts = 0;
	atRest = true;
	restStartTime = -1;
	activeTime = 0.0f;
	noImpact = false;
	clipEnabled = false;
	dirtyForSave = false;
	held = false;
	gravityFactor = 1.0f;
	poseSerial = 1;
	totalMass = 0.0f;

	for( int i = 0; i < MAX_PARTS; ++i )
	{
		clipModels[i] = NULL;
		origins[i].Zero();
		axes[i].Identity();
		linearVels[i].Zero();
		angularVels[i].Zero();
		masses[i] = 10.0f;
		contents[i] = 0;
		partClipMasks[i] = 0;
	}
	cachedRelBounds.Zero();
	cachedAbsBounds.Zero();

	hasSavedState = false;
	savedPoseSerial = 0;
	savedAtRest = true;
	savedRestStartTime = -1;
	savedActiveTime = 0.0f;
	for( int i = 0; i < MAX_PARTS; ++i )
	{
		savedOrigins[i].Zero();
		savedAxes[i].Identity();
		savedLinearVels[i].Zero();
		savedAngularVels[i].Zero();
	}
}

/*
================
idPhysics_SJRagdoll::~idPhysics_SJRagdoll
================
*/
idPhysics_SJRagdoll::~idPhysics_SJRagdoll()
{
	Shutdown();
}

/*
================
idPhysics_SJRagdoll::RegisterLive
================
*/
void idPhysics_SJRagdoll::RegisterLive()
{
	sjLiveRagdolls.AddUnique( this );
}

/*
================
idPhysics_SJRagdoll::UnregisterLive
================
*/
void idPhysics_SJRagdoll::UnregisterLive()
{
	const int idx = sjLiveRagdolls.FindIndex( this );
	if( idx >= 0 )
	{
		sjLiveRagdolls.RemoveIndexFast( idx );
	}
}

/*
================
idPhysics_SJRagdoll::DetachJoltHandle
================
*/
void idPhysics_SJRagdoll::DetachJoltHandle()
{
	if( mapGeneration != 0 && ragdollHandle != 0 )
	{
		SJ_DestroyRagdoll( mapGeneration, ragdollHandle );
	}
	mapGeneration = 0;
	ragdollHandle = 0;
	held = false;
	gravityFactor = 1.0f;
	UnregisterLive();
}

/*
================
idPhysics_SJRagdoll::Shutdown
================
*/
void idPhysics_SJRagdoll::Shutdown()
{
	DetachJoltHandle();

	for( int i = 0; i < MAX_PARTS; ++i )
	{
		if( clipModels[i] != NULL )
		{
			clipModels[i]->Unlink();
			delete clipModels[i];
			clipModels[i] = NULL;
		}
	}
	numParts = 0;
	clipEnabled = false;
	dirtyForSave = false;
	backingAFPhysics = NULL;
}

/*
================
idPhysics_SJRagdoll::IsEligible
================
*/
bool idPhysics_SJRagdoll::IsEligible( const idEntity* ent, const idDeclAF* file, const idPhysics_AF& afPhys, bool hasBindConstraints, bool ignoreBudget, bool ignoreCvar )
{
	if( common->IsClient() || !SJ_RigidBackendActive() || ( !ignoreCvar && !sj_ragdolls.GetBool() ) )
	{
		return false;
	}

	const unsigned gen = SJ_GetCurrentMapGeneration();
	if( gen == 0 )
	{
		return false;
	}

	if( hasBindConstraints || file == NULL || ent == NULL )
	{
		return false;
	}

	// Static corpses and specialized vehicle/pipe/claw AFs stay on native idPhysics_AF.
	if( ent->IsType( idCorpse::Type ) ||
		ent->IsType( idAFEntity_Vehicle::Type ) ||
		ent->IsType( idAFEntity_SteamPipe::Type ) ||
		ent->IsType( idAFEntity_ClawFourFingers::Type ) )
	{
		return false;
	}

	// Entities authored with bindConstraint keys bind to world/master via PostBind -> AddBindConstraints.
	if( ent->spawnArgs.MatchPrefix( "bindConstraint ", NULL ) != NULL )
	{
		return false;
	}

	if( afPhys.GetMasterBody() != NULL )
	{
		return false;
	}

	const int numBodies = file->bodies.Num();
	if( numBodies < 1 || numBodies > int( SJ_RAGDOLL_MAX_PARTS ) || afPhys.GetNumBodies() != numBodies )
	{
		return false;
	}

	if( file->constraints.Num() > int( SJ_RAGDOLL_MAX_JOINTS ) )
	{
		return false;
	}

	for( int i = 0; i < file->constraints.Num(); ++i )
	{
		const idDeclAF_Constraint* fc = file->constraints[i];
		if( fc == NULL )
		{
			return false;
		}
		if( fc->type == DECLAF_CONSTRAINT_SLIDER ||
			fc->type == DECLAF_CONSTRAINT_SPRING ||
			fc->type == DECLAF_CONSTRAINT_INVALID )
		{
			return false;
		}
		if( fc->body1.IsEmpty() || fc->body2.IsEmpty() || fc->body2.Icmp( "world" ) == 0 )
		{
			return false;
		}
		if( fc->body1.Icmp( fc->body2 ) == 0 )
		{
			return false;
		}
		if( afPhys.GetBody( fc->body1 ) == NULL || afPhys.GetBody( fc->body2 ) == NULL )
		{
			return false;
		}
	}

	for( int i = 0; i < afPhys.GetNumConstraints(); ++i )
	{
		const idAFConstraint* c = afPhys.GetConstraint( i );
		if( c == NULL || c->GetBody2() == NULL )
		{
			return false;
		}
		const constraintType_t ct = c->GetType();
		if( ct != CONSTRAINT_FIXED &&
			ct != CONSTRAINT_BALLANDSOCKETJOINT &&
			ct != CONSTRAINT_UNIVERSALJOINT &&
			ct != CONSTRAINT_HINGE )
		{
			return false;
		}
	}

	if( !ignoreBudget )
	{
		const int maxActive = sj_maxActiveRagdolls.GetInteger();
		if( maxActive <= 0 || SJ_GetActiveRagdollCount( gen ) >= unsigned( maxActive ) )
		{
			return false;
		}
	}

	return true;
}

/*
================
idPhysics_SJRagdoll::HasAnyAwake
================
*/
bool idPhysics_SJRagdoll::HasAnyAwake( unsigned generation )
{
	if( generation == 0 )
	{
		return false;
	}
	for( int i = 0; i < sjLiveRagdolls.Num(); ++i )
	{
		const idPhysics_SJRagdoll* rag = sjLiveRagdolls[i];
		if( rag != NULL && rag->mapGeneration == generation && rag->ragdollHandle != 0 && !rag->atRest )
		{
			return true;
		}
	}
	return false;
}

/*
================
idPhysics_SJRagdoll::HasAnyFastGroupAwake
================
*/
bool idPhysics_SJRagdoll::HasAnyFastGroupAwake( unsigned generation )
{
	if( generation == 0 )
	{
		return false;
	}
	const bool cinematicFreeze = g_cinematic.GetBool() && gameLocal.inCinematic;
	for( int i = 0; i < sjLiveRagdolls.Num(); ++i )
	{
		const idPhysics_SJRagdoll* rag = sjLiveRagdolls[i];
		if( rag != NULL && rag->mapGeneration == generation && rag->ragdollHandle != 0 && !rag->atRest &&
			rag->self != NULL && rag->self->GetTimeGroup() != TIME_GROUP1 &&
			( !cinematicFreeze || rag->self->IsCinematic() ) )
		{
			return true;
		}
	}
	return false;
}

/*
================
idPhysics_SJRagdoll::WakeSleepingInFluid
================
*/
bool idPhysics_SJRagdoll::WakeSleepingInFluid( unsigned generation, const idBounds& changedFluidBounds )
{
	if( generation == 0 || sjLiveRagdolls.Num() == 0 || changedFluidBounds.IsCleared() )
	{
		return false;
	}
	bool wokeAny = false;
	for( int i = 0; i < sjLiveRagdolls.Num(); ++i )
	{
		idPhysics_SJRagdoll* rag = sjLiveRagdolls[i];
		if( rag == NULL || rag->mapGeneration != generation || rag->ragdollHandle == 0 || !rag->atRest )
		{
			continue;
		}
		const idBounds& b = rag->GetAbsBounds( -1 );
		if( b.IsCleared() || !b.IntersectsBounds( changedFluidBounds ) )
		{
			continue;
		}
		sjFluidSample_t sample;
		if( SJ_FluidSampleColumnBounds( b, sample ) && sample.hasSpan &&
			sample.totalLiquidDepth > 0.5f && sample.surfaceZ > b[0].z + 1.0f )
		{
			rag->Activate();
			wokeAny = true;
		}
	}
	return wokeAny;
}

/*
================
idPhysics_SJRagdoll::GetActiveCount
================
*/
unsigned idPhysics_SJRagdoll::GetActiveCount()
{
	const unsigned gen = SJ_GetCurrentMapGeneration();
	if( gen == 0 )
	{
		return 0;
	}
	return SJ_GetActiveRagdollCount( gen );
}

/*
================
idPhysics_SJRagdoll::InitFromAF
================
*/
bool idPhysics_SJRagdoll::InitFromAF( idEntity* ent, const idDeclAF* file, const idPhysics_AF& afPhys, idAnimator* animator, int modifiedAnim,
									  bool startSleeping, int savedRestStartTime, float savedActiveTime, bool savedNoImpact )
{
	Shutdown();

	if( ent == NULL || file == NULL )
	{
		return false;
	}

	const unsigned gen = SJ_GetCurrentMapGeneration();
	if( gen == 0 )
	{
		return false;
	}

	const int numBodies = afPhys.GetNumBodies();
	if( numBodies < 1 || numBodies > int( SJ_RAGDOLL_MAX_PARTS ) || file->bodies.Num() != numBodies )
	{
		return false;
	}

	// Validate bodies and compute target total mass up front so the game-side def cache can skip bind-pose work on hit.
	float rawMasses[SJ_RAGDOLL_MAX_PARTS];
	float rawTotalMass = 0.0f;
	for( int i = 0; i < numBodies; ++i )
	{
		const idAFBody* afBody = afPhys.GetBody( i );
		if( afBody == NULL || afBody->GetClipModel() == NULL )
		{
			return false;
		}
		float m = afPhys.GetMass( i );
		if( !std::isfinite( m ) || m <= 0.01f )
		{
			m = 10.0f;
		}
		rawMasses[i] = m;
		rawTotalMass += m;
	}
	float targetTotalMass = rawTotalMass;
	const float spawnMassOverride = ent->spawnArgs.GetFloat( "mass", "-1" );
	if( spawnMassOverride > 0.0f && std::isfinite( spawnMassOverride ) )
	{
		targetTotalMass = spawnMassOverride;
	}
	else if( file->totalMass > 0.0f && std::isfinite( file->totalMass ) )
	{
		targetTotalMass = file->totalMass;
	}

	if( sjRagdollDefCache.Num() > 0 && sjRagdollDefCache[0].mapGeneration != gen )
	{
		sjRagdollDefCache.Clear();
	}

	const idRenderModel* modelHandle = ( animator != NULL ) ? animator->ModelHandle() : NULL;
	const bool removeOrigin = ( animator != NULL ) ? animator->RemoveOrigin() : false;
	unsigned defIndex = 0;
	float scaledTotalMass = 0.0f;
	bool defCacheHit = false;
	const char* err = NULL;

	for( int i = 0; i < sjRagdollDefCache.Num(); ++i )
	{
		const sjRagdollDefCacheEntry_t& cached = sjRagdollDefCache[i];
		if( cached.mapGeneration == gen &&
			cached.file == file &&
			cached.modelHandle == modelHandle &&
			cached.modifiedAnim == modifiedAnim &&
			cached.removeOrigin == removeOrigin &&
			cached.numBodies == numBodies &&
			cached.targetTotalMass == targetTotalMass )
		{
			defIndex = cached.defIndex;
			scaledTotalMass = cached.scaledTotalMass;
			for( int b = 0; b < numBodies; ++b )
			{
				masses[b] = cached.scaledMasses[b];
			}
			defCacheHit = true;
			break;
		}
	}

	if( !defCacheHit )
	{
		// Refresh decl AF vectors in this entity's bind pose (af_pose) so bind origins/anchors are exact.
		if( animator != NULL && modifiedAnim > 0 && modelHandle != NULL && animator->ModelDef() != NULL )
		{
			const idAnim* afAnim = animator->GetAnim( modifiedAnim );
			const int numJoints = animator->NumJoints();
			if( afAnim != NULL && afAnim->MD5Anim( 0 ) != NULL && numJoints > 0 )
			{
				idJointMat* joints = ( idJointMat* )_alloca16( numJoints * sizeof( joints[0] ) );
				gameEdit->ANIM_CreateAnimFrame( animator->ModelHandle(), afAnim->MD5Anim( 0 ), numJoints, joints, 1,
												animator->ModelDef()->GetVisualOffset(), removeOrigin );
				file->Finish( SJ_GetAFJointTransform, joints, animator );
			}
		}

		// Match each idPhysics_AF body index 1-to-1 with its idDeclAF_Body entry.
		const idDeclAF_Body* declBodies[SJ_RAGDOLL_MAX_PARTS];
		for( int i = 0; i < numBodies; ++i )
		{
			const idAFBody* afBody = afPhys.GetBody( i );
			declBodies[i] = NULL;
			for( int k = 0; k < file->bodies.Num(); ++k )
			{
				if( file->bodies[k] != NULL && file->bodies[k]->name.Icmp( afBody->GetName() ) == 0 )
				{
					declBodies[i] = file->bodies[k];
					break;
				}
			}
			if( declBodies[i] == NULL )
			{
				return false;
			}
		}

		auto findBodyIndex = [&]( const idStr& bodyName ) -> int
		{
			for( int i = 0; i < numBodies; ++i )
			{
				if( declBodies[i]->name.Icmp( bodyName ) == 0 )
				{
					return i;
				}
			}
			return -1;
		};

		// Build BFS parent tree from root body (0) across constraints.
		int parentIdx[SJ_RAGDOLL_MAX_PARTS];
		int depth[SJ_RAGDOLL_MAX_PARTS];
		bool visited[SJ_RAGDOLL_MAX_PARTS];
		int adjCount[SJ_RAGDOLL_MAX_PARTS];
		int adj[SJ_RAGDOLL_MAX_PARTS][SJ_RAGDOLL_MAX_PARTS];

		for( int i = 0; i < numBodies; ++i )
		{
			parentIdx[i] = -1;
			depth[i] = 0;
			visited[i] = false;
			adjCount[i] = 0;
		}

		for( int i = 0; i < file->constraints.Num(); ++i )
		{
			const idDeclAF_Constraint* fc = file->constraints[i];
			const int b1 = findBodyIndex( fc->body1 );
			const int b2 = findBodyIndex( fc->body2 );
			if( b1 < 0 || b2 < 0 || b1 == b2 )
			{
				return false;
			}
			if( adjCount[b1] < int( SJ_RAGDOLL_MAX_PARTS ) )
			{
				adj[b1][adjCount[b1]++] = b2;
			}
			if( adjCount[b2] < int( SJ_RAGDOLL_MAX_PARTS ) )
			{
				adj[b2][adjCount[b2]++] = b1;
			}
		}

		int queue[SJ_RAGDOLL_MAX_PARTS];
		int qHead = 0, qTail = 0;
		visited[0] = true;
		parentIdx[0] = -1;
		depth[0] = 0;
		queue[qTail++] = 0;

		while( qHead < qTail )
		{
			const int u = queue[qHead++];
			for( int e = 0; e < adjCount[u]; ++e )
			{
				const int v = adj[u][e];
				if( !visited[v] )
				{
					visited[v] = true;
					parentIdx[v] = u;
					depth[v] = depth[u] + 1;
					queue[qTail++] = v;
				}
			}
		}

		// Ensure every non-root body has a valid parentIdx < SJ_RAGDOLL_MAX_PARTS.
		for( int i = 1; i < numBodies; ++i )
		{
			if( !visited[i] || parentIdx[i] < 0 || parentIdx[i] >= numBodies )
			{
				parentIdx[i] = 0;
				depth[i] = 1;
			}
		}

		const float massScale = ( rawTotalMass > 1.0e-5f && targetTotalMass > 0.0f ) ? ( targetTotalMass / rawTotalMass ) : 1.0f;

		// Build sjRagdollDef_t parts.
		sjRagdollDef_t def{};
		def.numParts = unsigned( numBodies );
		def.selfCollision = file->selfCollision;
		def.friction = ( file->defaultContactFriction > 0.0f && std::isfinite( file->defaultContactFriction ) ) ?
			idMath::ClampFloat( 0.1f, 1.0f, file->defaultContactFriction ) : 0.65f;
		def.restitution = 0.05f;
		def.linearDamping = ( file->defaultLinearFriction > 0.0f && std::isfinite( file->defaultLinearFriction ) ) ?
			idMath::ClampFloat( 0.01f, 0.5f, file->defaultLinearFriction ) : 0.05f;
		def.angularDamping = ( file->defaultAngularFriction > 0.0f && std::isfinite( file->defaultAngularFriction ) ) ?
			idMath::ClampFloat( 0.01f, 0.5f, file->defaultAngularFriction ) : 0.08f;

		idVec3 partBindOrigins[SJ_RAGDOLL_MAX_PARTS];

		for( int i = 0; i < numBodies; ++i )
		{
			const idDeclAF_Body* fb = declBodies[i];
			const idAFBody* afBody = afPhys.GetBody( i );
			const idClipModel* srcClip = afBody->GetClipModel();
			sjRagdollPartDef_t& part = def.parts[i];

			idVec3 bindOrigin = fb->origin.ToVec3();
			idMat3 bindAxis = fb->angles.ToMat3();
			idBounds trmBounds;
			trmBounds[0] = fb->v1.ToVec3();
			trmBounds[1] = fb->v2.ToVec3();

			idTraceModel bindTrm;
			float boneLength = 0.0f;
			switch( fb->modelType )
			{
				case TRM_BOX:
					bindTrm.SetupBox( trmBounds );
					break;
				case TRM_OCTAHEDRON:
					bindTrm.SetupOctahedron( trmBounds );
					break;
				case TRM_DODECAHEDRON:
					bindTrm.SetupDodecahedron( trmBounds );
					break;
				case TRM_CYLINDER:
					bindTrm.SetupCylinder( trmBounds, fb->numSides );
					break;
				case TRM_CONE:
					trmBounds[0].z -= trmBounds[1].z;
					trmBounds[1].z = 0.0f;
					bindTrm.SetupCone( trmBounds, fb->numSides );
					break;
				case TRM_BONE:
				{
					bindAxis[2] = fb->v2.ToVec3() - fb->v1.ToVec3();
					boneLength = bindAxis[2].Normalize();
					if( !std::isfinite( boneLength ) || boneLength < 1.0e-3f )
					{
						bindAxis.Identity();
						boneLength = 4.0f;
					}
					else
					{
						bindAxis[2].NormalVectors( bindAxis[0], bindAxis[1] );
						bindAxis[1] = -bindAxis[1];
					}
					bindTrm.SetupBone( boneLength, fb->width );
					break;
				}
				default:
					bindTrm.SetupBox( srcClip->GetBounds() );
					break;
			}

			float tmpVolMass = 0.0f;
			idVec3 tmpCom = vec3_zero;
			idMat3 tmpInertia = mat3_identity;
			bindTrm.GetMassProperties( 1.0f, tmpVolMass, tmpCom, tmpInertia );
			if( IsFiniteVec3( tmpCom ) )
			{
				bindOrigin += tmpCom * bindAxis;
			}
			if( !IsFiniteVec3( bindOrigin ) )
			{
				bindOrigin.Zero();
			}
			bindAxis = SanitizeAxis( bindAxis );
			partBindOrigins[i] = bindOrigin;

			// Populate halfExtents from clip bounds for box fallback / diagnostics.
			const idBounds& clipBounds = srcClip->GetBounds();
			const idVec3 halfExt = ( clipBounds[1] - clipBounds[0] ) * 0.5f;
			part.halfExtents[0] = ( std::isfinite( halfExt.x ) && halfExt.x > 1.0f ) ? halfExt.x : 1.0f;
			part.halfExtents[1] = ( std::isfinite( halfExt.y ) && halfExt.y > 1.0f ) ? halfExt.y : 1.0f;
			part.halfExtents[2] = ( std::isfinite( halfExt.z ) && halfExt.z > 1.0f ) ? halfExt.z : 1.0f;

			if( fb->modelType == TRM_BONE )
			{
				const float width = ( std::isfinite( fb->width ) && fb->width > 1.0f ) ? fb->width : 4.0f;
				const float radius = Max( 1.0f, width * 0.5f );
				const float halfHeight = Max( 0.5f, boneLength * 0.5f - radius );
				part.shapeType = SJ_RSHAPE_CAPSULE;
				part.radius = radius;
				part.halfHeight = halfHeight;
			}
			else
			{
				const idTraceModel* bodyTrm = srcClip->GetTraceModel();
				sjTraceInput_t traceIn{};
				sjShapeRef_t shapeRef{};
				const char* shapeErr = NULL;
				if( bodyTrm != NULL && BuildTraceInput( *bodyTrm, traceIn ) &&
					SJ_TraceCollider( gen, traceIn, shapeRef, shapeErr ) &&
					shapeRef.index != 0 && SJ_CanSimulate( shapeRef ) )
				{
					part.shapeType = SJ_RSHAPE_TRACE;
					part.traceShape = shapeRef;
				}
				else
				{
					part.shapeType = SJ_RSHAPE_BOX;
				}
			}

			const float scaledMass = Max( 0.5f, rawMasses[i] * massScale );
			part.mass = scaledMass;
			masses[i] = scaledMass;
			scaledTotalMass += scaledMass;

			const idVec3 localCom = IsFiniteVec3( afBody->GetCenterOfMass() ) ? afBody->GetCenterOfMass() : vec3_zero;
			StoreVec3( part.centerOfMass, localCom );
			StoreVec3( part.bindOrigin, bindOrigin );
			StoreMat3( part.bindAxis, bindAxis );
			part.parentIdx = parentIdx[i];
			part.selfCollide = fb->selfCollision;
			part.linearCast = ( i == 0 ) || IsTorsoOrPelvisName( fb->name );
		}

		// Build sjRagdollDef_t joints.
		unsigned jointCount = 0;
		for( int i = 0; i < file->constraints.Num() && jointCount < SJ_RAGDOLL_MAX_JOINTS; ++i )
		{
			const idDeclAF_Constraint* fc = file->constraints[i];
			const int b1 = findBodyIndex( fc->body1 );
			const int b2 = findBodyIndex( fc->body2 );
			if( b1 < 0 || b2 < 0 || b1 == b2 )
			{
				return false;
			}

			sjRagdollJointDef_t& joint = def.joints[jointCount++];
			bool swapped = false;
			if( parentIdx[b1] == b2 )
			{
				joint.parentIdx = b2;
				joint.childIdx = b1;
				swapped = false;
			}
			else if( parentIdx[b2] == b1 )
			{
				joint.parentIdx = b1;
				joint.childIdx = b2;
				swapped = true;
			}
			else if( depth[b2] <= depth[b1] )
			{
				joint.parentIdx = b2;
				joint.childIdx = b1;
				swapped = false;
			}
			else
			{
				joint.parentIdx = b1;
				joint.childIdx = b2;
				swapped = true;
			}

			const idVec3 parentToChild = partBindOrigins[joint.childIdx] - partBindOrigins[joint.parentIdx];

			switch( fc->type )
			{
				case DECLAF_CONSTRAINT_BALLANDSOCKETJOINT:
				case DECLAF_CONSTRAINT_UNIVERSALJOINT:
				{
					joint.type = SJ_JOINT_SWINGTWIST;
					const idVec3 anchor = IsFiniteVec3( fc->anchor.ToVec3() ) ? fc->anchor.ToVec3() : ( partBindOrigins[joint.parentIdx] + partBindOrigins[joint.childIdx] ) * 0.5f;
					StoreVec3( joint.anchor, anchor );

					if( fc->limit == idDeclAF_Constraint::LIMIT_CONE || fc->limit == idDeclAF_Constraint::LIMIT_PYRAMID )
					{
						const idVec3 rawConeAxis = fc->limitAxis.ToVec3();
						idVec3 rawPlane = vec3_zero;
						if( fc->limit == idDeclAF_Constraint::LIMIT_PYRAMID && IsFiniteVec3( rawConeAxis ) && rawConeAxis.LengthSqr() > 1.0e-6f )
						{
							idAngles limAngles = rawConeAxis.ToAngles();
							limAngles.roll = std::isfinite( fc->limitAngles[2] ) ? fc->limitAngles[2] : 0.0f;
							const idMat3 limMat = limAngles.ToMat3();
							rawPlane = limMat[1];
						}

						idVec3 coneTwist, conePlane;
						MakeOrthonormalPair( rawConeAxis, rawPlane, parentToChild, coneTwist, conePlane );

						idVec3 shaftTwist = IsFiniteVec3( fc->shaft[0].ToVec3() ) ? fc->shaft[0].ToVec3() : vec3_zero;
						if( shaftTwist.Normalize() < 1.0e-4f )
						{
							shaftTwist = coneTwist;
						}
						const idVec3 shaftPlane = RotatePlaneShortestArc( coneTwist, conePlane, shaftTwist );

						if( !swapped )
						{
							StoreVec3( joint.twistAxis, coneTwist );
							StoreVec3( joint.planeAxis, conePlane );
							StoreVec3( joint.twistAxis2, shaftTwist );
							StoreVec3( joint.planeAxis2, shaftPlane );
						}
						else
						{
							StoreVec3( joint.twistAxis, shaftTwist );
							StoreVec3( joint.planeAxis, shaftPlane );
							StoreVec3( joint.twistAxis2, coneTwist );
							StoreVec3( joint.planeAxis2, conePlane );
						}
						joint.useSeparateChildAxes = true;
					}
					else
					{
						idVec3 rawTwist = vec3_zero;
						if( fc->shaft[0].ToVec3().LengthSqr() > 1.0e-6f )
						{
							rawTwist = fc->shaft[0].ToVec3();
						}
						idVec3 twistAxis, planeAxis;
						MakeOrthonormalPair( rawTwist, vec3_zero, parentToChild, twistAxis, planeAxis );
						StoreVec3( joint.twistAxis, twistAxis );
						StoreVec3( joint.planeAxis, planeAxis );
						StoreVec3( joint.twistAxis2, twistAxis );
						StoreVec3( joint.planeAxis2, planeAxis );
						joint.useSeparateChildAxes = false;
					}

					if( fc->limit == idDeclAF_Constraint::LIMIT_CONE )
					{
						const float halfRad = idMath::ClampFloat( 0.01f, idMath::PI - 0.05f, DEG2RAD( Max( 0.0f, fc->limitAngles[0] ) * 0.5f ) );
						joint.normalHalfConeRad = halfRad;
						joint.planeHalfConeRad = halfRad;
						joint.pyramidSwing = false;
					}
					else if( fc->limit == idDeclAF_Constraint::LIMIT_PYRAMID )
					{
						joint.planeHalfConeRad = idMath::ClampFloat( 0.01f, idMath::PI - 0.05f, DEG2RAD( Max( 0.0f, fc->limitAngles[0] ) * 0.5f ) );
						joint.normalHalfConeRad = idMath::ClampFloat( 0.01f, idMath::PI - 0.05f, DEG2RAD( Max( 0.0f, fc->limitAngles[1] ) * 0.5f ) );
						joint.pyramidSwing = true;
					}
					else
					{
						joint.normalHalfConeRad = idMath::PI - 0.05f;
						joint.planeHalfConeRad = idMath::PI - 0.05f;
						joint.pyramidSwing = false;
					}

					const float twistHalfRad = DEG2RAD( AnatomicalTwistHalfDeg( fc->name ) );
					joint.twistMinRad = -twistHalfRad;
					joint.twistMaxRad = twistHalfRad;
					float toneStiff = 30.0f;
					float viscDamp = 3.4f;
					float torqueScale = 1.0f;
					ClassifyJointProfile( fc->name, toneStiff, viscDamp, torqueScale );
					joint.viscousDamping = viscDamp;
					joint.toneStiffness = toneStiff;
					ApplyJointTorqueCaps( joint, def.parts[joint.childIdx], torqueScale );
					break;
				}
				case DECLAF_CONSTRAINT_HINGE:
				{
					joint.type = SJ_JOINT_HINGE;
					const idVec3 anchor = IsFiniteVec3( fc->anchor.ToVec3() ) ? fc->anchor.ToVec3() : ( partBindOrigins[joint.parentIdx] + partBindOrigins[joint.childIdx] ) * 0.5f;
					StoreVec3( joint.anchor, anchor );

					idVec3 hingeAxis, refAxis;
					MakeOrthonormalPair( fc->axis.ToVec3(), vec3_zero, idVec3( 1.0f, 0.0f, 0.0f ), hingeAxis, refAxis );

					if( fc->limit == idDeclAF_Constraint::LIMIT_CONE )
					{
						// Match native idAF::Load (AF.cpp:1174-1177) + idAFConstraint_Hinge::SetLimit:
						// body2 carries limitVec (limitAngles[0]), body1 carries shaftVec (limitAngles[2]),
						// full cone width is limitAngles[1]. In Jolt HingeConstraint, mNormalAxis1 is on
						// parentIdx and mNormalAxis2 is on childIdx, with angle 0 when they align.
						idVec3 left, up;
						hingeAxis.OrthogonalBasis( left, up );
						idVec3 limitVec = left * idRotation( vec3_origin, hingeAxis, fc->limitAngles[0] );
						idVec3 shaftVec = left * idRotation( vec3_origin, hingeAxis, fc->limitAngles[2] );
						limitVec -= hingeAxis * ( limitVec * hingeAxis );
						shaftVec -= hingeAxis * ( shaftVec * hingeAxis );
						if( limitVec.Normalize() < 1.0e-4f )
						{
							limitVec = refAxis;
						}
						if( shaftVec.Normalize() < 1.0e-4f )
						{
							shaftVec = refAxis;
						}
						const float halfWidthRad = idMath::ClampFloat( 0.01f, idMath::PI - 0.02f, DEG2RAD( Max( 1.0f, fc->limitAngles[1] * 0.5f ) ) );
						const idVec3& parentRef = swapped ? shaftVec : limitVec;
						const idVec3& childRef = swapped ? limitVec : shaftVec;
						StoreVec3( joint.twistAxis, hingeAxis );
						StoreVec3( joint.planeAxis, parentRef );
						StoreVec3( joint.twistAxis2, hingeAxis );
						StoreVec3( joint.planeAxis2, childRef );
						joint.useSeparateChildAxes = true;
						joint.twistMinRad = -halfWidthRad;
						joint.twistMaxRad = halfWidthRad;
					}
					else
					{
						StoreVec3( joint.twistAxis, hingeAxis );
						StoreVec3( joint.planeAxis, refAxis );
						StoreVec3( joint.twistAxis2, hingeAxis );
						StoreVec3( joint.planeAxis2, refAxis );
						joint.useSeparateChildAxes = false;
						joint.twistMinRad = -idMath::PI;
						joint.twistMaxRad = idMath::PI;
					}
					joint.normalHalfConeRad = 0.0f;
					joint.planeHalfConeRad = 0.0f;
					float toneStiff = 30.0f;
					float viscDamp = 3.4f;
					float torqueScale = 1.0f;
					ClassifyJointProfile( fc->name, toneStiff, viscDamp, torqueScale );
					joint.viscousDamping = viscDamp;
					joint.toneStiffness = toneStiff;
					ApplyJointTorqueCaps( joint, def.parts[joint.childIdx], torqueScale );
					joint.pyramidSwing = false;
					break;
				}
				case DECLAF_CONSTRAINT_FIXED:
				{
					joint.type = SJ_JOINT_FIXED;
					const idVec3 anchor = ( partBindOrigins[joint.parentIdx] + partBindOrigins[joint.childIdx] ) * 0.5f;
					StoreVec3( joint.anchor, anchor );
					joint.twistAxis[0] = 1.0f;
					joint.twistAxis[1] = 0.0f;
					joint.twistAxis[2] = 0.0f;
					joint.planeAxis[0] = 0.0f;
					joint.planeAxis[1] = 1.0f;
					joint.planeAxis[2] = 0.0f;
					joint.twistAxis2[0] = 1.0f;
					joint.twistAxis2[1] = 0.0f;
					joint.twistAxis2[2] = 0.0f;
					joint.planeAxis2[0] = 0.0f;
					joint.planeAxis2[1] = 1.0f;
					joint.planeAxis2[2] = 0.0f;
					joint.normalHalfConeRad = 0.0f;
					joint.planeHalfConeRad = 0.0f;
					joint.twistMinRad = 0.0f;
					joint.twistMaxRad = 0.0f;
					joint.viscousDamping = 0.0f;
					joint.toneStiffness = 0.0f;
					joint.pyramidSwing = false;
					joint.useSeparateChildAxes = false;
					break;
				}
				default:
					return false;
			}
		}
		def.numJoints = jointCount;
		def.defHash = HashRagdollDef( file->GetName(), def );

		if( !SJ_RegisterRagdollDef( gen, def, defIndex, err ) )
		{
			common->DWarning( "idPhysics_SJRagdoll: SJ_RegisterRagdollDef failed for '%s' (%s)", file->GetName(), err ? err : "unknown" );
			return false;
		}

		// NM-19: Read back post-Stabilize() per-part masses so GetMass/GetImpactInfo/impulses match Jolt.
		float stabilizedMasses[SJ_RAGDOLL_MAX_PARTS];
		unsigned stabilizedCount = 0;
		if( SJ_GetRagdollDefPartMasses( gen, defIndex, stabilizedMasses, SJ_RAGDOLL_MAX_PARTS, stabilizedCount ) &&
			int( stabilizedCount ) == numBodies )
		{
			scaledTotalMass = 0.0f;
			for( int b = 0; b < numBodies; ++b )
			{
				if( std::isfinite( stabilizedMasses[b] ) && stabilizedMasses[b] > 0.01f )
				{
					masses[b] = stabilizedMasses[b];
				}
				scaledTotalMass += masses[b];
			}
		}

		sjRagdollDefCacheEntry_t entry{};
		entry.mapGeneration = gen;
		entry.file = file;
		entry.modelHandle = modelHandle;
		entry.modifiedAnim = modifiedAnim;
		entry.removeOrigin = removeOrigin;
		entry.targetTotalMass = targetTotalMass;
		entry.defIndex = defIndex;
		entry.numBodies = numBodies;
		entry.scaledTotalMass = scaledTotalMass;
		for( int b = 0; b < numBodies; ++b )
		{
			entry.scaledMasses[b] = masses[b];
		}
		sjRagdollDefCache.Append( entry );
	}

	// Capture initial world poses & velocities from posed idPhysics_AF.
	sjRagdollPartPose_t initialPoses[SJ_RAGDOLL_MAX_PARTS];
	int combinedMask = afPhys.GetClipMask();
	int combinedContents = afPhys.GetContents();

	for( int i = 0; i < numBodies; ++i )
	{
		const idAFBody* afBody = afPhys.GetBody( i );
		const idVec3 orig = IsFiniteVec3( afBody->GetWorldOrigin() ) ? afBody->GetWorldOrigin() : vec3_zero;
		const idMat3 rawAx = IsFiniteMat3( afBody->GetWorldAxis() ) ? afBody->GetWorldAxis() : mat3_identity;
		const idMat3 ax = SanitizeAxis( rawAx );
		const idVec3 lin = ( !startSleeping && IsFiniteVec3( afBody->GetLinearVelocity() ) ) ? afBody->GetLinearVelocity() : vec3_zero;
		const idVec3 ang = ( !startSleeping && IsFiniteVec3( afBody->GetAngularVelocity() ) ) ? afBody->GetAngularVelocity() : vec3_zero;

		origins[i] = orig;
		axes[i] = rawAx;
		linearVels[i] = lin;
		angularVels[i] = ang;

		StoreVec3( initialPoses[i].origin, orig );
		StoreMat3( initialPoses[i].axis, ax );
		StoreVec3( initialPoses[i].linear, lin );
		StoreVec3( initialPoses[i].angular, ang );

		partClipMasks[i] = afBody->GetClipMask();
		combinedMask |= partClipMasks[i];
		contents[i] = afBody->GetClipModel()->GetContents();
		combinedContents |= contents[i];
	}

	sjRagdollCreate_t create{};
	create.defIndex = defIndex;
	create.entityTag = uint64_t( gameLocal.GetSpawnId( ent ) );
	create.clipMask = unsigned( combinedMask );
	create.contents = unsigned( combinedContents );
	create.toneDurationSec = Max( 0.0f, sj_ragdollToneTime.GetFloat() );
	create.jointDampingScale = Max( 0.0f, sj_ragdollJointDamping.GetFloat() );
	create.initialActiveTime = Max( 0.0f, savedActiveTime );
	create.startSleeping = startSleeping;
	create.numParts = unsigned( numBodies );
	create.initialPoses = initialPoses;

	unsigned handle = 0;
	if( !SJ_CreateRagdoll( gen, create, handle, err ) || handle == 0 )
	{
		common->DWarning( "idPhysics_SJRagdoll: SJ_CreateRagdoll failed for '%s' (%s)", ent->name.c_str(), err ? err : "unknown" );
		return false;
	}

	// Allocate owned per-part clip models in the unsaved trace model cache (zero SaveTraceModels impact).
	for( int i = 0; i < numBodies; ++i )
	{
		const idClipModel* srcClip = afPhys.GetBody( i )->GetClipModel();
		const idTraceModel* srcTrm = srcClip->GetTraceModel();
		idClipModel* cm = NULL;
		if( srcTrm != NULL )
		{
			cm = new( TAG_PHYSICS_CLIP_AF ) idClipModel( *srcTrm, false );
		}
		else
		{
			idTraceModel boxTrm( srcClip->GetBounds() );
			cm = new( TAG_PHYSICS_CLIP_AF ) idClipModel( boxTrm, false );
		}
		cm->SetContents( contents[i] );
		cm->SetMaterial( srcClip->GetMaterial() );
		cm->SetOwner( srcClip->GetOwner() );
		cm->SetGroup( srcClip->GetGroup() );
		cm->SetId( i );
		cm->SetEntity( ent );
		cm->Disable();
		cm->SetPosition( origins[i], axes[i] );
		clipModels[i] = cm;
	}

	self = ent;
	backingAFPhysics = const_cast<idPhysics_AF*>( &afPhys );
	clipMask = combinedMask;
	mapGeneration = gen;
	ragdollHandle = handle;
	numParts = numBodies;
	atRest = startSleeping;
	restStartTime = startSleeping ? ( ( savedRestStartTime >= 0 ) ? savedRestStartTime : gameLocal.time ) : -1;
	activeTime = Max( 0.0f, savedActiveTime );
	noImpact = savedNoImpact;
	clipEnabled = false;
	dirtyForSave = false;
	held = false;
	gravityFactor = 1.0f;
	poseSerial = 1;
	totalMass = scaledTotalMass;

	SetGravity( afPhys.GetGravity() );
	dirtyForSave = false;

	if( !IsImpactEnabled() )
	{
		SJ_SetRagdollImpactEnabled( mapGeneration, ragdollHandle, false );
	}

	RegisterLive();
	return true;
}

/*
================
idPhysics_SJRagdoll::PushPoseToJolt
================
*/
void idPhysics_SJRagdoll::PushPoseToJolt( bool wake )
{
	dirtyForSave = true;
	if( ++poseSerial == 0 )
	{
		poseSerial = 1;
	}
	if( mapGeneration == 0 || ragdollHandle == 0 || numParts <= 0 )
	{
		return;
	}
	sjRagdollPartPose_t poses[SJ_RAGDOLL_MAX_PARTS];
	for( int i = 0; i < numParts; ++i )
	{
		StoreVec3( poses[i].origin, origins[i] );
		StoreMat3( poses[i].axis, SanitizeAxis( axes[i] ) );
		StoreVec3( poses[i].linear, linearVels[i] );
		StoreVec3( poses[i].angular, angularVels[i] );
	}
	SJ_SetRagdollPose( mapGeneration, ragdollHandle, poses, unsigned( numParts ), wake );
}

/*
================
idPhysics_SJRagdoll::SyncMasksToJolt
================
*/
void idPhysics_SJRagdoll::SyncMasksToJolt()
{
	if( mapGeneration != 0 && ragdollHandle != 0 )
	{
		SJ_SetRagdollMasks( mapGeneration, ragdollHandle, unsigned( GetClipMask( -1 ) ), unsigned( GetContents( -1 ) ) );
	}
}

/*
================
idPhysics_SJRagdoll::SyncHeldState
================
*/
void idPhysics_SJRagdoll::SyncHeldState( bool shouldHold )
{
	if( held == shouldHold )
	{
		return;
	}
	held = shouldHold;
	if( mapGeneration != 0 && ragdollHandle != 0 )
	{
		SJ_SetRagdollHeld( mapGeneration, ragdollHandle, held );
	}
}

/*
================
idPhysics_SJRagdoll::SyncImpactStateToJolt
================
*/
void idPhysics_SJRagdoll::SyncImpactStateToJolt()
{
	if( mapGeneration != 0 && ragdollHandle != 0 )
	{
		SJ_SetRagdollImpactEnabled( mapGeneration, ragdollHandle, IsImpactEnabled() );
	}
}

/*
================
idPhysics_SJRagdoll::EnableImpact
================
*/
void idPhysics_SJRagdoll::EnableImpact()
{
	noImpact = false;
	dirtyForSave = true;
	SyncImpactStateToJolt();
}

/*
================
idPhysics_SJRagdoll::DisableImpact
================
*/
void idPhysics_SJRagdoll::DisableImpact()
{
	noImpact = true;
	dirtyForSave = true;
	SyncImpactStateToJolt();
}

/*
================
idPhysics_SJRagdoll::IsImpactEnabled
================
*/
bool idPhysics_SJRagdoll::IsImpactEnabled() const
{
	return !noImpact && ( GetClipMask() != 0 || GetContents() != 0 );
}

/*
================
idPhysics_SJRagdoll::ApplyDistributedWeaponImpulse
================
*/
void idPhysics_SJRagdoll::ApplyDistributedWeaponImpulse( const int hitBodyId, const idVec3& point, const idVec3& dir,
														 const float mag, const float spread, const float maxDeltaV, const float maxDeltaW )
{
	if( !IsImpactEnabled() || numParts <= 0 || mapGeneration == 0 || ragdollHandle == 0 )
	{
		return;
	}
	if( !IsFiniteVec3( point ) || !IsFiniteVec3( dir ) || !std::isfinite( mag ) || mag <= 1.0e-5f )
	{
		return;
	}

	idVec3 unitDir = dir;
	const float unitLen = unitDir.Normalize();
	if( !std::isfinite( unitLen ) || unitLen <= 1.0e-5f )
	{
		return;
	}

	const int partIdx = ( hitBodyId >= 0 && hitBodyId < numParts ) ? hitBodyId : 0;
	const float clampedSpread = idMath::ClampFloat( 0.0f, 1.0f, std::isfinite( spread ) ? spread : 0.5f );
	const float clampedMaxV = ( std::isfinite( maxDeltaV ) && maxDeltaV > 0.0f ) ? maxDeltaV : 0.0f;
	const float clampedMaxW = ( std::isfinite( maxDeltaW ) && maxDeltaW > 0.0f ) ? maxDeltaW : 0.0f;

	sjRagdollImpulse_t imp{};
	imp.hitPartIdx = partIdx;
	StoreVec3( imp.point, point );
	StoreVec3( imp.dir, unitDir );
	imp.mag = mag;
	imp.spread = clampedSpread;
	imp.maxDeltaV = clampedMaxV;
	imp.maxDeltaW = clampedMaxW;

	SJ_QueueRagdollImpulse( mapGeneration, ragdollHandle, imp );
	dirtyForSave = true;

	// Mirror bounded linear velocity delta into cached game velocities so same-tic queries
	// (prior to post-think SJ_RunRigidTick -> SJ_PublishRagdolls) observe finite, bounded motion.
	const float movableMass = ( std::isfinite( totalMass ) && totalMass > 1.0e-5f ) ? totalMass : 1.0f;
	const bool hasLinCap = clampedMaxV > 0.0f;
	const float totalMag = hasLinCap ? Min( mag, clampedMaxV * movableMass ) : mag;
	const float wholeSpeed = ( totalMag * clampedSpread ) / movableMass;
	const float localMag = totalMag * ( 1.0f - clampedSpread );

	if( std::isfinite( wholeSpeed ) && wholeSpeed > 1.0e-5f )
	{
		for( int i = 0; i < numParts; ++i )
		{
			float addSpeed = wholeSpeed;
			if( hasLinCap )
			{
				const float curProj = IsFiniteVec3( linearVels[i] ) ? Max( 0.0f, linearVels[i] * unitDir ) : 0.0f;
				addSpeed = Min( addSpeed, Max( 0.0f, clampedMaxV - curProj ) );
			}
			if( std::isfinite( addSpeed ) && addSpeed > 1.0e-5f )
			{
				linearVels[i] += unitDir * addSpeed;
			}
		}
	}

	if( std::isfinite( localMag ) && localMag > 1.0e-5f )
	{
		const float partMass = Max( 0.5f, masses[partIdx] );
		float addSpeed = localMag / partMass;
		if( hasLinCap )
		{
			const float curProj = IsFiniteVec3( linearVels[partIdx] ) ? Max( 0.0f, linearVels[partIdx] * unitDir ) : 0.0f;
			addSpeed = Min( addSpeed, Max( 0.0f, clampedMaxV - curProj ) );
		}
		if( std::isfinite( addSpeed ) && addSpeed > 1.0e-5f )
		{
			linearVels[partIdx] += unitDir * addSpeed;
		}
	}

	Activate();
}

/*
================
idPhysics_SJRagdoll::SyncToAFPhysics
================
*/
void idPhysics_SJRagdoll::SyncToAFPhysics( idPhysics_AF& dst ) const
{
	if( numParts <= 0 )
	{
		return;
	}
	if( !dirtyForSave && &dst == backingAFPhysics && dst.GetNumBodies() == numParts )
	{
		return;
	}
	dst.SyncStateFromSJ( atRest, restStartTime, activeTime, noImpact );
	dst.SetClipMask( clipMask );
	dst.SetGravity( GetGravity() );

	const int count = Min( numParts, dst.GetNumBodies() );
	for( int i = 0; i < count; ++i )
	{
		idAFBody* body = dst.GetBody( i );
		if( body == NULL )
		{
			continue;
		}
		body->SetWorldOrigin( origins[i] );
		body->SetWorldAxis( axes[i] );
		body->SetLinearVelocity( linearVels[i] );
		body->SetAngularVelocity( angularVels[i] );
		body->SetClipMask( partClipMasks[i] );
		idClipModel* cm = body->GetClipModel();
		if( cm != NULL )
		{
			cm->SetPosition( origins[i], axes[i] );
			cm->SetContents( contents[i] );
		}
	}
	if( &dst == backingAFPhysics )
	{
		const_cast<idPhysics_SJRagdoll*>( this )->dirtyForSave = false;
	}
}

/*
================
idPhysics_SJRagdoll::ApplyPublishedPose
================
*/
void idPhysics_SJRagdoll::ApplyPublishedPose( const sjRagdollPublished_t& pub )
{
	if( self == NULL || self->GetPhysics() != this || pub.parts == nullptr || int( pub.numParts ) != numParts )
	{
		return;
	}

	activeTime = ( std::isfinite( pub.activeTime ) && pub.activeTime >= 0.0f ) ? pub.activeTime : activeTime;
	const bool stateChanged = ( atRest != pub.sleeping );
	const bool moved = pub.moved;
	if( !moved && !stateChanged )
	{
		return;
	}
	dirtyForSave = true;
	if( ++poseSerial == 0 )
	{
		poseSerial = 1;
	}

	idBounds unionAbsBounds;
	unionAbsBounds.Clear();

	for( int i = 0; i < numParts; ++i )
	{
		const sjRagdollPartPose_t& p = pub.parts[i];
		const idVec3 newOrigin = LoadVec3( p.origin );
		const idMat3 rawAxis = LoadMat3( p.axis );
		const idMat3 newAxis = IsFiniteMat3( rawAxis ) ? rawAxis : mat3_identity;
		const idVec3 newLin = LoadVec3( p.linear );
		const idVec3 newAng = LoadVec3( p.angular );

		const idVec3 prevOrigin = origins[i];
		const idMat3 prevAxis = axes[i];

		if( IsFiniteVec3( newOrigin ) )
		{
			origins[i] = newOrigin;
		}
		axes[i] = newAxis;
		linearVels[i] = IsFiniteVec3( newLin ) ? newLin : vec3_zero;
		angularVels[i] = IsFiniteVec3( newAng ) ? newAng : vec3_zero;

		const bool partMoved = !prevOrigin.Compare( origins[i], 1.0e-4f ) || !prevAxis.Compare( axes[i], 1.0e-4f );
		if( clipModels[i] != NULL )
		{
			if( partMoved )
			{
				if( clipModels[i]->IsLinked() )
				{
					SJ_RelinkRagdollClip( clipModels[i], self, i, origins[i], axes[i] );
				}
				else
				{
					clipModels[i]->SetPosition( origins[i], axes[i] );
				}
			}
			if( clipModels[i]->IsLinked() )
			{
				unionAbsBounds.AddBounds( clipModels[i]->GetAbsBounds() );
			}
			else
			{
				idBounds partAbs;
				partAbs.FromTransformedBounds( clipModels[i]->GetBounds(), origins[i], axes[i] );
				unionAbsBounds.AddBounds( partAbs );
			}
		}
	}
	if( !unionAbsBounds.IsCleared() )
	{
		cachedAbsBounds = unionAbsBounds;
	}

	if( stateChanged )
	{
		if( pub.sleeping )
		{
			atRest = true;
			restStartTime = gameLocal.time;
			for( int i = 0; i < numParts; ++i )
			{
				linearVels[i].Zero();
				angularVels[i].Zero();
			}
			self->BecomeInactive( TH_PHYSICS );
		}
		else
		{
			atRest = false;
			restStartTime = -1;
			self->BecomeActive( TH_PHYSICS );
		}
	}

	if( moved && !unionAbsBounds.IsCleared() && !gameLocal.clip.GetWorldBounds().Expand( 128.0f ).IntersectsBounds( unionAbsBounds ) )
	{
		gameLocal.Warning( "sunkJolt ragdoll '%s' outside world bounds", self->name.c_str() );
		PutToRest();
	}

	// Update visual animation pose, model transform, render submission, bound children, and combat clip model.
	if( self->IsType( idAFEntity_Base::Type ) )
	{
		idAFEntity_Base* afEnt = static_cast<idAFEntity_Base*>( self );
		afEnt->UpdateAFAnimationFromSJ();
		if( self->GetAnimator() != NULL && self->GetRenderEntity() != NULL )
		{
			self->GetAnimator()->GetBounds( gameLocal.time, self->GetRenderEntity()->bounds );
			self->GetAnimator()->ClearForceUpdate();
		}
		self->UpdateVisuals();
		self->Present();

		// Reproject static bound attachments (e.g., attached head) in lockstep before linking combat models.
		for( idEntity* part = self->GetNextTeamEntity(); part != NULL; part = part->GetNextTeamEntity() )
		{
			if( !part->IsBoundTo( self ) )
			{
				continue;
			}
			idPhysics* partPhys = part->GetPhysics();
			if( partPhys != NULL && ( partPhys->IsType( idPhysics_Static::Type ) || partPhys->IsType( idPhysics_StaticMulti::Type ) ) )
			{
				if( partPhys->Evaluate( gameLocal.time - gameLocal.previousTime, gameLocal.time ) )
				{
					part->UpdateVisuals();
					part->Present();
				}
			}
		}

		afEnt->LinkCombat();
	}
	else
	{
		self->UpdateVisuals();
		self->Present();
	}
}

/*
================
idPhysics_SJRagdoll::GetClipModel
================
*/
idClipModel* idPhysics_SJRagdoll::GetClipModel( int id ) const
{
	if( id >= 0 && id < numParts )
	{
		return clipModels[id];
	}
	return NULL;
}

/*
================
idPhysics_SJRagdoll::GetNumClipModels
================
*/
int idPhysics_SJRagdoll::GetNumClipModels() const
{
	return numParts;
}

/*
================
idPhysics_SJRagdoll::SetMass
================
*/
void idPhysics_SJRagdoll::SetMass( float mass, int id )
{
	if( !std::isfinite( mass ) || mass <= 0.0f || numParts <= 0 )
	{
		return;
	}
	if( id >= 0 && id < numParts )
	{
		masses[id] = mass;
		totalMass = 0.0f;
		for( int i = 0; i < numParts; ++i )
		{
			totalMass += masses[i];
		}
		if( mapGeneration != 0 && ragdollHandle != 0 )
		{
			SJ_SetRagdollPartMass( mapGeneration, ragdollHandle, id, masses[id] );
		}
		dirtyForSave = true;
	}
	else if( totalMass > 1.0e-5f )
	{
		const float scale = mass / totalMass;
		totalMass = 0.0f;
		for( int i = 0; i < numParts; ++i )
		{
			masses[i] = Max( 0.5f, masses[i] * scale );
			totalMass += masses[i];
			if( mapGeneration != 0 && ragdollHandle != 0 )
			{
				SJ_SetRagdollPartMass( mapGeneration, ragdollHandle, i, masses[i] );
			}
		}
		dirtyForSave = true;
	}
}

/*
================
idPhysics_SJRagdoll::GetMass
================
*/
float idPhysics_SJRagdoll::GetMass( int id ) const
{
	if( id >= 0 && id < numParts )
	{
		return masses[id];
	}
	return totalMass;
}

/*
================
idPhysics_SJRagdoll::SetContents
================
*/
void idPhysics_SJRagdoll::SetContents( int newContents, int id )
{
	if( id >= 0 && id < numParts )
	{
		contents[id] = newContents;
		if( clipModels[id] != NULL )
		{
			clipModels[id]->SetContents( newContents );
		}
	}
	else
	{
		for( int i = 0; i < numParts; ++i )
		{
			contents[i] = newContents;
			if( clipModels[i] != NULL )
			{
				clipModels[i]->SetContents( newContents );
			}
		}
	}
	dirtyForSave = true;
	SyncMasksToJolt();
	SyncImpactStateToJolt();
}

/*
================
idPhysics_SJRagdoll::GetContents
================
*/
int idPhysics_SJRagdoll::GetContents( int id ) const
{
	if( id >= 0 && id < numParts )
	{
		return ( clipModels[id] != NULL ) ? clipModels[id]->GetContents() : contents[id];
	}
	int mask = 0;
	for( int i = 0; i < numParts; ++i )
	{
		mask |= ( clipModels[i] != NULL ) ? clipModels[i]->GetContents() : contents[i];
	}
	return mask;
}

/*
================
idPhysics_SJRagdoll::SetClipMask
================
*/
void idPhysics_SJRagdoll::SetClipMask( int mask, int id )
{
	if( id >= 0 && id < numParts )
	{
		partClipMasks[id] = mask;
		int combined = 0;
		for( int i = 0; i < numParts; ++i )
		{
			combined |= partClipMasks[i];
		}
		clipMask = combined;
	}
	else
	{
		clipMask = mask;
		for( int i = 0; i < numParts; ++i )
		{
			partClipMasks[i] = mask;
		}
	}
	dirtyForSave = true;
	SyncMasksToJolt();
	SyncImpactStateToJolt();
}

/*
================
idPhysics_SJRagdoll::GetClipMask
================
*/
int idPhysics_SJRagdoll::GetClipMask( int id ) const
{
	if( id >= 0 && id < numParts )
	{
		return partClipMasks[id];
	}
	return clipMask;
}

/*
================
idPhysics_SJRagdoll::GetBounds
================
*/
const idBounds& idPhysics_SJRagdoll::GetBounds( int id ) const
{
	if( id >= 0 && id < numParts && clipModels[id] != NULL )
	{
		return clipModels[id]->GetBounds();
	}
	if( numParts <= 0 || clipModels[0] == NULL )
	{
		cachedRelBounds.Zero();
		return cachedRelBounds;
	}
	cachedRelBounds = clipModels[0]->GetBounds();
	const idMat3 invRootAxis = axes[0].Transpose();
	for( int i = 1; i < numParts; ++i )
	{
		if( clipModels[i] == NULL )
		{
			continue;
		}
		idBounds b;
		const idVec3 relOrig = ( origins[i] - origins[0] ) * invRootAxis;
		const idMat3 relAx = axes[i] * invRootAxis;
		b.FromTransformedBounds( clipModels[i]->GetBounds(), relOrig, relAx );
		cachedRelBounds += b;
	}
	return cachedRelBounds;
}

/*
================
idPhysics_SJRagdoll::GetAbsBounds
================
*/
const idBounds& idPhysics_SJRagdoll::GetAbsBounds( int id ) const
{
	if( id >= 0 && id < numParts && clipModels[id] != NULL )
	{
		if( clipModels[id]->IsLinked() )
		{
			return clipModels[id]->GetAbsBounds();
		}
		cachedAbsBounds.FromTransformedBounds( clipModels[id]->GetBounds(), origins[id], axes[id] );
		return cachedAbsBounds;
	}
	if( numParts <= 0 )
	{
		cachedAbsBounds.Zero();
		return cachedAbsBounds;
	}
	cachedAbsBounds.Clear();
	for( int i = 0; i < numParts; ++i )
	{
		if( clipModels[i] == NULL )
		{
			continue;
		}
		if( clipModels[i]->IsLinked() )
		{
			cachedAbsBounds += clipModels[i]->GetAbsBounds();
		}
		else
		{
			idBounds b;
			b.FromTransformedBounds( clipModels[i]->GetBounds(), origins[i], axes[i] );
			cachedAbsBounds += b;
		}
	}
	if( cachedAbsBounds.IsCleared() )
	{
		cachedAbsBounds.Zero();
	}
	return cachedAbsBounds;
}

/*
================
idPhysics_SJRagdoll::Evaluate
================
*/
bool idPhysics_SJRagdoll::Evaluate( int timeStepMSec, int endTimeMSec )
{
	// Stepped centrally by Jolt during SJ_RunRigidTick -> SJ_StepColliders -> SJ_PublishRagdolls.
	return false;
}

/*
================
idPhysics_SJRagdoll::UpdateTime
================
*/
void idPhysics_SJRagdoll::UpdateTime( int endTimeMSec )
{
}

/*
================
idPhysics_SJRagdoll::GetTime
================
*/
int idPhysics_SJRagdoll::GetTime() const
{
	return gameLocal.time;
}

/*
================
idPhysics_SJRagdoll::GetImpactInfo
================
*/
void idPhysics_SJRagdoll::GetImpactInfo( const int id, const idVec3& point, impactInfo_t* info ) const
{
	if( info == NULL )
	{
		return;
	}
	if( numParts <= 0 )
	{
		memset( info, 0, sizeof( *info ) );
		return;
	}
	const int partIdx = ( id >= 0 && id < numParts ) ? id : 0;
	const float m = Max( 0.5f, masses[partIdx] );
	info->invMass = 1.0f / m;

	idVec3 size( 8.0f, 8.0f, 8.0f );
	if( clipModels[partIdx] != NULL )
	{
		const idBounds& b = clipModels[partIdx]->GetBounds();
		size = b[1] - b[0];
		size.x = Max( 2.0f, size.x );
		size.y = Max( 2.0f, size.y );
		size.z = Max( 2.0f, size.z );
	}
	const float ixx = ( m / 12.0f ) * ( size.y * size.y + size.z * size.z );
	const float iyy = ( m / 12.0f ) * ( size.x * size.x + size.z * size.z );
	const float izz = ( m / 12.0f ) * ( size.x * size.x + size.y * size.y );
	idMat3 invLocalI = mat3_zero;
	invLocalI[0][0] = ( ixx > 1.0e-5f ) ? ( 1.0f / ixx ) : 0.0f;
	invLocalI[1][1] = ( iyy > 1.0e-5f ) ? ( 1.0f / iyy ) : 0.0f;
	invLocalI[2][2] = ( izz > 1.0e-5f ) ? ( 1.0f / izz ) : 0.0f;

	info->invInertiaTensor = axes[partIdx].Transpose() * invLocalI * axes[partIdx];
	info->position = point - origins[partIdx];
	info->velocity = linearVels[partIdx] + angularVels[partIdx].Cross( info->position );
}

/*
================
idPhysics_SJRagdoll::ApplyImpulse
================
*/
void idPhysics_SJRagdoll::ApplyImpulse( const int id, const idVec3& point, const idVec3& impulse )
{
	if( !IsImpactEnabled() || numParts <= 0 || !IsFiniteVec3( point ) || !IsFiniteVec3( impulse ) )
	{
		return;
	}
	const float mag = impulse.Length();
	if( !std::isfinite( mag ) || mag <= 1.0e-5f )
	{
		return;
	}
	const idVec3 dir = impulse * ( 1.0f / mag );
	ApplyDistributedWeaponImpulse( id, point, dir, mag, 0.0f, 0.0f, 0.0f );
}

/*
================
idPhysics_SJRagdoll::AddForce
================
*/
void idPhysics_SJRagdoll::AddForce( const int id, const idVec3& point, const idVec3& force )
{
	if( !IsImpactEnabled() || numParts <= 0 || !IsFiniteVec3( point ) || !IsFiniteVec3( force ) )
	{
		return;
	}
	const float hz = ( com_engineHz_latched > 0 ) ? float( com_engineHz_latched ) : 60.0f;
	const idVec3 impulse = force * ( 1.0f / hz );
	ApplyImpulse( id, point, impulse );
}

/*
================
idPhysics_SJRagdoll::Activate
================
*/
void idPhysics_SJRagdoll::Activate()
{
	if( atRest )
	{
		activeTime = 0.0f;
	}
	atRest = false;
	restStartTime = -1;
	dirtyForSave = true;
	if( mapGeneration != 0 && ragdollHandle != 0 )
	{
		SJ_WakeRagdoll( mapGeneration, ragdollHandle );
	}
	if( self != NULL )
	{
		self->BecomeActive( TH_PHYSICS );
	}
}

/*
================
idPhysics_SJRagdoll::PutToRest
================
*/
void idPhysics_SJRagdoll::PutToRest()
{
	atRest = true;
	restStartTime = gameLocal.time;
	dirtyForSave = true;
	for( int i = 0; i < numParts; ++i )
	{
		linearVels[i].Zero();
		angularVels[i].Zero();
	}
	if( mapGeneration != 0 && ragdollHandle != 0 )
	{
		SJ_PutRagdollToRest( mapGeneration, ragdollHandle );
	}
	if( self != NULL )
	{
		self->BecomeInactive( TH_PHYSICS );
	}
}

/*
================
idPhysics_SJRagdoll::IsAtRest
================
*/
bool idPhysics_SJRagdoll::IsAtRest() const
{
	return atRest;
}

/*
================
idPhysics_SJRagdoll::GetRestStartTime
================
*/
int idPhysics_SJRagdoll::GetRestStartTime() const
{
	return restStartTime;
}

/*
================
idPhysics_SJRagdoll::IsPushable
================
*/
bool idPhysics_SJRagdoll::IsPushable() const
{
	return !noImpact;
}

/*
================
idPhysics_SJRagdoll::SetOrigin
================
*/
void idPhysics_SJRagdoll::SetOrigin( const idVec3& newOrigin, int id )
{
	if( numParts <= 0 || !IsFiniteVec3( newOrigin ) )
	{
		return;
	}
	if( id >= 0 && id < numParts )
	{
		origins[id] = newOrigin;
		PushPoseToJolt( true );
		Activate();
		LinkClip();
	}
	else
	{
		Translate( newOrigin - origins[0], -1 );
	}
}

/*
================
idPhysics_SJRagdoll::SaveState
================
*/
void idPhysics_SJRagdoll::SaveState()
{
	if( numParts <= 0 )
	{
		hasSavedState = false;
		return;
	}
	hasSavedState = true;
	savedPoseSerial = poseSerial;
	savedAtRest = atRest;
	savedRestStartTime = restStartTime;
	savedActiveTime = activeTime;
	for( int i = 0; i < numParts; ++i )
	{
		savedOrigins[i] = origins[i];
		savedAxes[i] = axes[i];
		savedLinearVels[i] = linearVels[i];
		savedAngularVels[i] = angularVels[i];
	}
}

/*
================
idPhysics_SJRagdoll::RestoreState
================
*/
void idPhysics_SJRagdoll::RestoreState()
{
	if( !hasSavedState || numParts <= 0 )
	{
		return;
	}
	// Only push pose back to Jolt if poseSerial actually changed since SaveState (avoids resetting warm contacts / mActiveTime).
	if( poseSerial == savedPoseSerial )
	{
		return;
	}
	atRest = savedAtRest;
	restStartTime = savedRestStartTime;
	activeTime = savedActiveTime;
	for( int i = 0; i < numParts; ++i )
	{
		origins[i] = savedOrigins[i];
		axes[i] = savedAxes[i];
		linearVels[i] = savedLinearVels[i];
		angularVels[i] = savedAngularVels[i];
		if( clipModels[i] != NULL )
		{
			if( clipEnabled && self != NULL )
			{
				SJ_RelinkRagdollClip( clipModels[i], self, i, origins[i], axes[i] );
			}
			else
			{
				clipModels[i]->SetPosition( origins[i], axes[i] );
			}
		}
	}
	PushPoseToJolt( !savedAtRest );
	if( savedAtRest )
	{
		if( mapGeneration != 0 && ragdollHandle != 0 )
		{
			SJ_PutRagdollToRest( mapGeneration, ragdollHandle );
		}
		if( self != NULL )
		{
			self->BecomeInactive( TH_PHYSICS );
		}
	}
	else if( self != NULL )
	{
		self->BecomeActive( TH_PHYSICS );
	}
}

/*
================
idPhysics_SJRagdoll::SetAxis
================
*/
void idPhysics_SJRagdoll::SetAxis( const idMat3& newAxis, int id )
{
	if( numParts <= 0 || !IsFiniteMat3( newAxis ) )
	{
		return;
	}
	const idMat3 cleanAxis = SanitizeAxis( newAxis );
	if( id >= 0 && id < numParts )
	{
		axes[id] = cleanAxis;
		PushPoseToJolt( true );
		Activate();
		LinkClip();
	}
	else
	{
		idRotation rot = ( axes[0].Transpose() * cleanAxis ).ToRotation();
		rot.SetOrigin( origins[0] );
		Rotate( rot, -1 );
	}
}

/*
================
idPhysics_SJRagdoll::Translate
================
*/
void idPhysics_SJRagdoll::Translate( const idVec3& translation, int id )
{
	if( numParts <= 0 || !IsFiniteVec3( translation ) )
	{
		return;
	}
	if( id >= 0 && id < numParts )
	{
		origins[id] += translation;
	}
	else
	{
		for( int i = 0; i < numParts; ++i )
		{
			origins[i] += translation;
		}
	}
	PushPoseToJolt( true );
	Activate();
	LinkClip();
}

/*
================
idPhysics_SJRagdoll::Rotate
================
*/
void idPhysics_SJRagdoll::Rotate( const idRotation& rotation, int id )
{
	if( numParts <= 0 )
	{
		return;
	}
	const idMat3 rotMat = rotation.ToMat3();
	if( id >= 0 && id < numParts )
	{
		origins[id] *= rotation;
		axes[id] = SanitizeAxis( axes[id] * rotMat );
	}
	else
	{
		for( int i = 0; i < numParts; ++i )
		{
			origins[i] *= rotation;
			axes[i] = SanitizeAxis( axes[i] * rotMat );
		}
	}
	PushPoseToJolt( true );
	Activate();
	LinkClip();
}

/*
================
idPhysics_SJRagdoll::GetOrigin
================
*/
const idVec3& idPhysics_SJRagdoll::GetOrigin( int id ) const
{
	if( id >= 0 && id < numParts )
	{
		return origins[id];
	}
	if( numParts > 0 )
	{
		return origins[0];
	}
	return vec3_origin;
}

/*
================
idPhysics_SJRagdoll::GetAxis
================
*/
const idMat3& idPhysics_SJRagdoll::GetAxis( int id ) const
{
	if( id >= 0 && id < numParts )
	{
		return axes[id];
	}
	if( numParts > 0 )
	{
		return axes[0];
	}
	return mat3_identity;
}

/*
================
idPhysics_SJRagdoll::SetLinearVelocity
================
*/
void idPhysics_SJRagdoll::SetLinearVelocity( const idVec3& newLinearVelocity, int id )
{
	if( numParts <= 0 || !IsFiniteVec3( newLinearVelocity ) )
	{
		return;
	}
	int targetPart = -1;
	if( id >= 0 && id < numParts )
	{
		linearVels[id] = newLinearVelocity;
		targetPart = id;
	}
	else
	{
		for( int i = 0; i < numParts; ++i )
		{
			linearVels[i] = newLinearVelocity;
		}
	}
	if( atRest )
	{
		activeTime = 0.0f;
	}
	atRest = false;
	restStartTime = -1;
	dirtyForSave = true;
	if( mapGeneration != 0 && ragdollHandle != 0 )
	{
		float lin[3];
		StoreVec3( lin, newLinearVelocity );
		SJ_SetRagdollVelocity( mapGeneration, ragdollHandle, targetPart, lin, nullptr, true, false );
	}
	if( self != NULL )
	{
		self->BecomeActive( TH_PHYSICS );
	}
}

/*
================
idPhysics_SJRagdoll::SetAngularVelocity
================
*/
void idPhysics_SJRagdoll::SetAngularVelocity( const idVec3& newAngularVelocity, int id )
{
	if( numParts <= 0 || !IsFiniteVec3( newAngularVelocity ) )
	{
		return;
	}
	int targetPart = -1;
	if( id >= 0 && id < numParts )
	{
		angularVels[id] = newAngularVelocity;
		targetPart = id;
	}
	else
	{
		for( int i = 0; i < numParts; ++i )
		{
			angularVels[i] = newAngularVelocity;
		}
	}
	if( atRest )
	{
		activeTime = 0.0f;
	}
	atRest = false;
	restStartTime = -1;
	dirtyForSave = true;
	if( mapGeneration != 0 && ragdollHandle != 0 )
	{
		float ang[3];
		StoreVec3( ang, newAngularVelocity );
		SJ_SetRagdollVelocity( mapGeneration, ragdollHandle, targetPart, nullptr, ang, false, true );
	}
	if( self != NULL )
	{
		self->BecomeActive( TH_PHYSICS );
	}
}

/*
================
idPhysics_SJRagdoll::SetGravity
================
*/
void idPhysics_SJRagdoll::SetGravity( const idVec3& newGravity )
{
	const bool changed = ( newGravity != GetGravity() );
	idPhysics_Base::SetGravity( newGravity );
	if( changed )
	{
		dirtyForSave = true;
	}
	if( mapGeneration != 0 && ragdollHandle != 0 )
	{
		const idVec3 worldG = gameLocal.GetGravity();
		const float worldGLenSq = worldG.LengthSqr();
		const float factor = ( worldGLenSq > 1.0e-4f )
			? idMath::ClampFloat( 0.0f, 10.0f, ( newGravity * worldG ) / worldGLenSq )
			: 0.0f;
		if( idMath::Fabs( factor - gravityFactor ) > 1.0e-4f )
		{
			gravityFactor = factor;
			SJ_SetRagdollGravityFactor( mapGeneration, ragdollHandle, factor );
		}
	}
}

/*
================
idPhysics_SJRagdoll::GetLinearVelocity
================
*/
const idVec3& idPhysics_SJRagdoll::GetLinearVelocity( int id ) const
{
	if( id >= 0 && id < numParts )
	{
		return linearVels[id];
	}
	if( numParts > 0 )
	{
		return linearVels[0];
	}
	return vec3_origin;
}

/*
================
idPhysics_SJRagdoll::GetAngularVelocity
================
*/
const idVec3& idPhysics_SJRagdoll::GetAngularVelocity( int id ) const
{
	if( id >= 0 && id < numParts )
	{
		return angularVels[id];
	}
	if( numParts > 0 )
	{
		return angularVels[0];
	}
	return vec3_origin;
}

/*
================
idPhysics_SJRagdoll::ClipTranslation
================
*/
void idPhysics_SJRagdoll::ClipTranslation( trace_t& results, const idVec3& translation, const idClipModel* model ) const
{
	memset( &results, 0, sizeof( results ) );
	results.fraction = 1.0f;
	for( int i = 0; i < numParts; ++i )
	{
		if( clipModels[i] == NULL || !clipModels[i]->IsTraceModel() )
		{
			continue;
		}
		trace_t bodyResults;
		if( model != NULL )
		{
			gameLocal.clip.TranslationModel( bodyResults, origins[i], origins[i] + translation,
											 clipModels[i], axes[i], partClipMasks[i],
											 model->Handle(), model->GetOrigin(), model->GetAxis() );
		}
		else
		{
			gameLocal.clip.Translation( bodyResults, origins[i], origins[i] + translation,
										clipModels[i], axes[i], partClipMasks[i], self );
		}
		if( bodyResults.fraction < results.fraction )
		{
			results = bodyResults;
		}
	}
	if( numParts > 0 )
	{
		results.endpos = origins[0] + results.fraction * translation;
		results.endAxis = axes[0];
	}
}

/*
================
idPhysics_SJRagdoll::ClipRotation
================
*/
void idPhysics_SJRagdoll::ClipRotation( trace_t& results, const idRotation& rotation, const idClipModel* model ) const
{
	memset( &results, 0, sizeof( results ) );
	results.fraction = 1.0f;
	for( int i = 0; i < numParts; ++i )
	{
		if( clipModels[i] == NULL || !clipModels[i]->IsTraceModel() )
		{
			continue;
		}
		trace_t bodyResults;
		if( model != NULL )
		{
			gameLocal.clip.RotationModel( bodyResults, origins[i], rotation,
										  clipModels[i], axes[i], partClipMasks[i],
										  model->Handle(), model->GetOrigin(), model->GetAxis() );
		}
		else
		{
			gameLocal.clip.Rotation( bodyResults, origins[i], rotation,
									 clipModels[i], axes[i], partClipMasks[i], self );
		}
		if( bodyResults.fraction < results.fraction )
		{
			results = bodyResults;
		}
	}
	if( numParts > 0 )
	{
		const idRotation partial = rotation * results.fraction;
		results.endpos = origins[0] * partial;
		results.endAxis = axes[0] * partial.ToMat3();
	}
}

/*
================
idPhysics_SJRagdoll::ClipContents
================
*/
int idPhysics_SJRagdoll::ClipContents( const idClipModel* model ) const
{
	int res = 0;
	for( int i = 0; i < numParts; ++i )
	{
		if( clipModels[i] == NULL || !clipModels[i]->IsTraceModel() )
		{
			continue;
		}
		if( model != NULL )
		{
			res |= gameLocal.clip.ContentsModel( origins[i], clipModels[i], axes[i], -1,
												 model->Handle(), model->GetOrigin(), model->GetAxis() );
		}
		else
		{
			res |= gameLocal.clip.Contents( origins[i], clipModels[i], axes[i], -1, NULL );
		}
	}
	return res;
}

/*
================
idPhysics_SJRagdoll::DisableClip
================
*/
void idPhysics_SJRagdoll::DisableClip()
{
	clipEnabled = false;
	for( int i = 0; i < numParts; ++i )
	{
		if( clipModels[i] != NULL )
		{
			clipModels[i]->Disable();
		}
	}
}

/*
================
idPhysics_SJRagdoll::EnableClip
================
*/
void idPhysics_SJRagdoll::EnableClip()
{
	clipEnabled = true;
	for( int i = 0; i < numParts; ++i )
	{
		if( clipModels[i] != NULL )
		{
			clipModels[i]->Enable();
			if( self != NULL && !clipModels[i]->IsLinked() )
			{
				SJ_RelinkRagdollClip( clipModels[i], self, i, origins[i], axes[i] );
			}
		}
	}
}

/*
================
idPhysics_SJRagdoll::UnlinkClip
================
*/
void idPhysics_SJRagdoll::UnlinkClip()
{
	for( int i = 0; i < numParts; ++i )
	{
		if( clipModels[i] != NULL )
		{
			clipModels[i]->Unlink();
		}
	}
}

/*
================
idPhysics_SJRagdoll::LinkClip
================
*/
void idPhysics_SJRagdoll::LinkClip()
{
	if( self == NULL )
	{
		return;
	}
	for( int i = 0; i < numParts; ++i )
	{
		if( clipModels[i] != NULL )
		{
			SJ_RelinkRagdollClip( clipModels[i], self, i, origins[i], axes[i] );
		}
	}
}

/*
================
idPhysics_SJRagdoll::WriteToSnapshot
================
*/
void idPhysics_SJRagdoll::WriteToSnapshot( idBitMsg& msg ) const
{
	idPhysics_AF::WriteCompactSnapshot( msg, atRest, origins, axes, numParts );
}

/*
================
idPhysics_SJRagdoll::ReadFromSnapshot
================
*/
void idPhysics_SJRagdoll::ReadFromSnapshot( const idBitMsg& msg )
{
	bool newAtRest = false;
	idVec3 decodedOrigins[MAX_PARTS];
	idQuat decodedQuats[MAX_PARTS];
	const int count = idPhysics_AF::ReadCompactSnapshot( msg, newAtRest, decodedOrigins, decodedQuats, MAX_PARTS );

	atRest = newAtRest;
	restStartTime = atRest ? gameLocal.time : -1;

	const int copyCount = Min( numParts, Min( count, MAX_PARTS ) );
	for( int i = 0; i < copyCount; ++i )
	{
		if( IsFiniteVec3( decodedOrigins[i] ) )
		{
			origins[i] = decodedOrigins[i];
		}
		axes[i] = SanitizeAxis( decodedQuats[i].ToMat3() );
		linearVels[i].Zero();
		angularVels[i].Zero();

		if( clipModels[i] != NULL )
		{
			if( clipEnabled && self != NULL )
			{
				SJ_RelinkRagdollClip( clipModels[i], self, i, origins[i], axes[i] );
			}
			else
			{
				clipModels[i]->SetPosition( origins[i], axes[i] );
			}
		}
		if( backingAFPhysics != NULL && i < backingAFPhysics->GetNumBodies() )
		{
			idAFBody* afBody = backingAFPhysics->GetBody( i );
			if( afBody != NULL )
			{
				afBody->SetWorldOrigin( origins[i] );
				afBody->SetWorldAxis( axes[i] );
				afBody->SetLinearVelocity( linearVels[i] );
				afBody->SetAngularVelocity( angularVels[i] );
				idClipModel* afClip = afBody->GetClipModel();
				if( afClip != NULL )
				{
					afClip->SetPosition( origins[i], axes[i] );
				}
			}
		}
	}

	if( backingAFPhysics != NULL )
	{
		backingAFPhysics->SyncStateFromSJ( atRest, restStartTime, activeTime, noImpact );
		backingAFPhysics->UnlinkClip();
	}

	if( self != NULL )
	{
		if( atRest )
		{
			self->BecomeInactive( TH_PHYSICS );
		}
		else
		{
			self->BecomeActive( TH_PHYSICS );
		}
	}

	GetAbsBounds( -1 );

	if( ragdollHandle != 0 )
	{
		PushPoseToJolt( !atRest );
		if( atRest && mapGeneration != 0 )
		{
			SJ_PutRagdollToRest( mapGeneration, ragdollHandle );
		}
	}
	else
	{
		if( ++poseSerial == 0 )
		{
			poseSerial = 1;
		}
		dirtyForSave = true;
	}
}

namespace
{
struct pendingRagdollImpact_t
{
	idEntityPtr<idEntity>	entPtr;
	unsigned				handle;
	sjRagdollImpact_t		impact;
};

idList<pendingRagdollImpact_t, TAG_PHYSICS_AF> sjPendingRagdollImpacts;
} // anonymous namespace

/*
================
SJ_CommitPublishedRagdollPoses
================
*/
void SJ_CommitPublishedRagdollPoses( unsigned generation )
{
	sjPendingRagdollImpacts.SetNum( 0 );
	if( generation == 0 || sjLiveRagdolls.Num() == 0 )
	{
		return;
	}

	sjRagdollFrame_t frame{};
	if( !SJ_QueryRagdollFrame( generation, frame ) || frame.ragdolls == nullptr || frame.numRagdolls == 0 )
	{
		return;
	}

	// Pass 1: commit all moved/state-changed ragdoll poses and clip links before invoking entity callbacks.
	for( unsigned i = 0; i < frame.numRagdolls; ++i )
	{
		const sjRagdollPublished_t& pub = frame.ragdolls[i];
		idPhysics_SJRagdoll* rag = ResolvePublishedRagdoll( generation, pub );
		if( rag == NULL )
		{
			continue;
		}
		rag->ApplyPublishedPose( pub );
		if( pub.impact.valid && rag->GetSelf() != NULL )
		{
			pendingRagdollImpact_t item;
			item.entPtr = rag->GetSelf();
			item.handle = pub.handle;
			item.impact = pub.impact;
			sjPendingRagdollImpacts.Append( item );
		}
	}
}

/*
================
SJ_DispatchPublishedRagdollImpacts
================
*/
void SJ_DispatchPublishedRagdollImpacts( unsigned generation )
{
	if( sjPendingRagdollImpacts.Num() == 0 )
	{
		return;
	}

	idList<pendingRagdollImpact_t, TAG_PHYSICS_AF> pendingImpacts = sjPendingRagdollImpacts;
	sjPendingRagdollImpacts.SetNum( 0 );

	if( generation == 0 )
	{
		return;
	}

	// Pass 2: dispatch buffered fresh ragdoll impacts after every pose and clip is consistent.
	for( int i = 0; i < pendingImpacts.Num(); ++i )
	{
		const pendingRagdollImpact_t& item = pendingImpacts[i];
		idEntity* ent = item.entPtr.GetEntity();
		if( ent == NULL || ent->GetPhysics() == NULL || !ent->GetPhysics()->IsType( idPhysics_SJRagdoll::Type ) )
		{
			continue;
		}
		idPhysics_SJRagdoll* rag = static_cast<idPhysics_SJRagdoll*>( ent->GetPhysics() );
		if( rag->GetMapGeneration() != generation || rag->GetHandle() != item.handle )
		{
			continue;
		}

		const sjRagdollImpact_t& imp = item.impact;
		const int partIdx = ( imp.partIdx >= 0 && imp.partIdx < rag->GetNumBodies() ) ? imp.partIdx : 0;

		int otherEntityNum = ENTITYNUM_WORLD;
		int otherClipId = 0;
		if( imp.otherSpawn != 0 )
		{
			const int idx = int( imp.otherSpawn & ( MAX_GENTITIES - 1 ) );
			if( idx >= 0 && idx < ENTITYNUM_WORLD )
			{
				idEntity* otherEnt = gameLocal.entities[idx];
				if( otherEnt != NULL && unsigned( gameLocal.GetSpawnId( otherEnt ) ) == imp.otherSpawn )
				{
					otherEntityNum = otherEnt->entityNumber;
					otherClipId = ( imp.otherPartId >= 0 ) ? imp.otherPartId : imp.otherClipId;
				}
			}
		}

		const idVec3 rawPoint = LoadVec3( imp.hit.point );
		const idVec3 point = IsFiniteVec3( rawPoint ) ? rawPoint : rag->GetOrigin( partIdx );
		const idVec3 rawNormal = LoadVec3( imp.hit.normal );
		const idVec3 normal = IsFiniteVec3( rawNormal ) ? rawNormal : idVec3( 0.0f, 0.0f, 1.0f );
		const idVec3 rawVel = LoadVec3( imp.velocity );
		const idVec3 vel = IsFiniteVec3( rawVel ) ? rawVel : vec3_zero;

		trace_t tr = {};
		tr.fraction = 0.0f;
		tr.endpos = point;
		tr.endAxis = rag->GetAxis( partIdx );
		tr.c.type = CONTACT_TRMVERTEX;
		tr.c.point = point;
		tr.c.normal = normal;
		tr.c.dist = point * normal;
		tr.c.contents = int( imp.hit.contents );
		tr.c.modelFeature = int( imp.hit.polygonID );
		tr.c.trmFeature = -1;
		tr.c.material = ( imp.hit.materialID < unsigned( declManager->GetNumDecls( DECL_MATERIAL ) ) ) ?
			static_cast<const idMaterial*>( declManager->DeclByIndex( DECL_MATERIAL, imp.hit.materialID, false ) ) : NULL;
		tr.c.id = otherClipId;
		tr.c.entityNum = otherEntityNum;

		ent->Collide( tr, vel );
	}
}

/*
================
SJ_PublishRagdolls
================
*/
void SJ_PublishRagdolls( unsigned generation )
{
	SJ_CommitPublishedRagdollPoses( generation );
	SJ_DispatchPublishedRagdollImpacts( generation );
}

/*
================
SJ_SetRagdollsHeld
================
*/
void SJ_SetRagdollsHeld( unsigned generation, bool holdSlowGroup )
{
	if( generation == 0 || sjLiveRagdolls.Num() == 0 )
	{
		return;
	}
	const bool cinematicFreeze = g_cinematic.GetBool() && gameLocal.inCinematic;
	for( int i = 0; i < sjLiveRagdolls.Num(); ++i )
	{
		idPhysics_SJRagdoll* rag = sjLiveRagdolls[i];
		if( rag == NULL || rag->GetMapGeneration() != generation || rag->GetHandle() == 0 )
		{
			continue;
		}
		idEntity* ent = rag->GetSelf();
		if( ent == NULL )
		{
			continue;
		}
		const bool shouldHold = ( holdSlowGroup && ( ent->GetTimeGroup() == TIME_GROUP1 ) ) ||
								( cinematicFreeze && !ent->IsCinematic() );
		rag->SyncHeldState( shouldHold );
	}
}

/*
================
SJ_DestroyAllRagdolls
================
*/
void SJ_DestroyAllRagdolls()
{
	sjPendingRagdollImpacts.Clear();
	while( sjLiveRagdolls.Num() > 0 )
	{
		idPhysics_SJRagdoll* rag = sjLiveRagdolls[sjLiveRagdolls.Num() - 1];
		if( rag != NULL )
		{
			rag->DetachJoltHandle();
		}
		else
		{
			sjLiveRagdolls.SetNum( sjLiveRagdolls.Num() - 1 );
		}
	}
	sjRagdollDefCache.Clear();
}
