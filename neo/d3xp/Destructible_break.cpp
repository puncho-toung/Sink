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

#include <cmath>
#include <memory>
#include "Game_local.h"
#include "Destructible_local.h"
#include "physics/Physics_SJWorld.h"
#include "physics/Physics_SJLight.h"

extern idCVar sj_weaponPushScale;

namespace
{
void WriteDestructObject( idSaveGame* savefile, const destructObject_t& obj )
{
	savefile->WriteString( obj.name );
	savefile->WriteInt( obj.mapEntityOrdinal );
	Destruct_WriteUint64( savefile, obj.sourceHash64 );
	savefile->WriteVec3( obj.entityOrigin );
	Destruct_WriteU16( savefile, obj.pieceCount );
	Destruct_WriteU16( savefile, obj.breakMode );
	Destruct_WriteU32( savefile, obj.fractureSeed );
	savefile->WriteInt( obj.health );
	savefile->WriteInt( obj.minDamage );
	savefile->WriteInt( obj.chunkHealth );
	savefile->WriteFloat( obj.chunkDecay );
	savefile->WriteFloat( obj.lightVolumeU3 );
	savefile->WriteFloat( obj.frictionStatic );
	savefile->WriteFloat( obj.frictionKinetic );
	savefile->WriteString( obj.cutMaterial );
	savefile->WriteString( obj.physicsMaterial );
	Destruct_WriteUint64( savefile, obj.fixedMask[0] );
	Destruct_WriteUint64( savefile, obj.fixedMask[1] );
	savefile->WriteBounds( obj.localBounds );

	savefile->WriteInt( obj.pieces.Num() );
	for( int i = 0; i < obj.pieces.Num(); ++i )
	{
		const destructPiece_t& pc = obj.pieces[i];
		Destruct_WriteU16( savefile, pc.id );
		Destruct_WriteU16( savefile, pc.flags );
		savefile->WriteInt( pc.structuralHealth );
		savefile->WriteInt( pc.chunkHealth );
		savefile->WriteFloat( pc.volumeU3 );
		savefile->WriteFloat( pc.massLb );
		savefile->WriteVec3( pc.comLocal );
		savefile->WriteMat3( pc.inertiaLocal );
		savefile->WriteBounds( pc.boundsLocal );
		Destruct_WriteU32( savefile, pc.firstHullVert );
		Destruct_WriteU32( savefile, pc.numHullVerts );
		Destruct_WriteU32( savefile, pc.firstHullFace );
		Destruct_WriteU32( savefile, pc.numHullFaces );
		Destruct_WriteU32( savefile, pc.firstRange );
		Destruct_WriteU32( savefile, pc.numRanges );
		Destruct_WriteUint64( savefile, pc.adjMask[0] );
		Destruct_WriteUint64( savefile, pc.adjMask[1] );
	}

	savefile->WriteInt( obj.ranges.Num() );
	for( int i = 0; i < obj.ranges.Num(); ++i )
	{
		const destructRange_t& rg = obj.ranges[i];
		savefile->WriteString( rg.materialName );
		Destruct_WriteU16( savefile, rg.ownerPiece );
		Destruct_WriteU16( savefile, rg.neighbourPiece );
		Destruct_WriteU32( savefile, rg.firstVert );
		Destruct_WriteU32( savefile, rg.numVerts );
		Destruct_WriteU32( savefile, rg.firstIndex );
		Destruct_WriteU32( savefile, rg.numIndexes );
		Destruct_WritePlaneSafe( savefile, rg.plane );
		savefile->WriteFloat( rg.area );
	}

	savefile->WriteInt( obj.hullVerts.Num() );
	for( int i = 0; i < obj.hullVerts.Num(); ++i )
	{
		savefile->WriteVec3( obj.hullVerts[i] );
	}

	savefile->WriteInt( obj.hullFaces.Num() );
	for( int i = 0; i < obj.hullFaces.Num(); ++i )
	{
		Destruct_WritePlaneSafe( savefile, obj.hullFaces[i].plane );
		Destruct_WriteU32( savefile, obj.hullFaces[i].firstRingVert );
		Destruct_WriteU32( savefile, obj.hullFaces[i].numRingVerts );
	}

	savefile->WriteInt( obj.hullFaceVerts.Num() );
	for( int i = 0; i < obj.hullFaceVerts.Num(); ++i )
	{
		Destruct_WriteU16( savefile, obj.hullFaceVerts[i] );
	}

	savefile->WriteInt( obj.verts.Num() );
	if( obj.verts.Num() > 0 )
	{
		savefile->Write( obj.verts.Ptr(), obj.verts.Num() * int( sizeof( idDrawVert ) ) );
	}

	savefile->WriteInt( obj.indexes.Num() );
	for( int i = 0; i < obj.indexes.Num(); ++i )
	{
		Destruct_WriteU16( savefile, static_cast<uint16_t>( obj.indexes[i] ) );
	}
}

void ReadDestructObject( idRestoreGame* savefile, destructObject_t& obj )
{
	obj = destructObject_t{};
	savefile->ReadString( obj.name );
	savefile->ReadInt( obj.mapEntityOrdinal );
	Destruct_ReadUint64( savefile, obj.sourceHash64 );
	savefile->ReadVec3( obj.entityOrigin );
	Destruct_ReadU16( savefile, obj.pieceCount );
	Destruct_ReadU16( savefile, obj.breakMode );
	Destruct_ReadU32( savefile, obj.fractureSeed );
	savefile->ReadInt( obj.health );
	savefile->ReadInt( obj.minDamage );
	savefile->ReadInt( obj.chunkHealth );
	savefile->ReadFloat( obj.chunkDecay );
	savefile->ReadFloat( obj.lightVolumeU3 );
	savefile->ReadFloat( obj.frictionStatic );
	savefile->ReadFloat( obj.frictionKinetic );
	savefile->ReadString( obj.cutMaterial );
	savefile->ReadString( obj.physicsMaterial );
	Destruct_ReadUint64( savefile, obj.fixedMask[0] );
	Destruct_ReadUint64( savefile, obj.fixedMask[1] );
	savefile->ReadBounds( obj.localBounds );

	int n = 0;
	savefile->ReadInt( n );
	if( n < 0 || n > int( DSTR_MAX_PIECES ) || obj.pieceCount != uint16_t( n ) )
	{
		savefile->Error( "ReadDestructObject: invalid pieces count %d (pieceCount=%u)", n, unsigned( obj.pieceCount ) );
	}
	obj.pieces.SetNum( n );
	for( int i = 0; i < n; ++i )
	{
		destructPiece_t& pc = obj.pieces[i];
		Destruct_ReadU16( savefile, pc.id );
		Destruct_ReadU16( savefile, pc.flags );
		savefile->ReadInt( pc.structuralHealth );
		savefile->ReadInt( pc.chunkHealth );
		savefile->ReadFloat( pc.volumeU3 );
		savefile->ReadFloat( pc.massLb );
		savefile->ReadVec3( pc.comLocal );
		savefile->ReadMat3( pc.inertiaLocal );
		savefile->ReadBounds( pc.boundsLocal );
		Destruct_ReadU32( savefile, pc.firstHullVert );
		Destruct_ReadU32( savefile, pc.numHullVerts );
		Destruct_ReadU32( savefile, pc.firstHullFace );
		Destruct_ReadU32( savefile, pc.numHullFaces );
		Destruct_ReadU32( savefile, pc.firstRange );
		Destruct_ReadU32( savefile, pc.numRanges );
		Destruct_ReadUint64( savefile, pc.adjMask[0] );
		Destruct_ReadUint64( savefile, pc.adjMask[1] );
	}

	savefile->ReadInt( n );
	if( n < 0 || n > int( DSTR_MAX_PIECES ) * 256 )
	{
		savefile->Error( "ReadDestructObject: invalid ranges count %d", n );
	}
	obj.ranges.SetNum( n );
	for( int i = 0; i < obj.ranges.Num(); ++i )
	{
		destructRange_t& rg = obj.ranges[i];
		savefile->ReadString( rg.materialName );
		Destruct_ReadU16( savefile, rg.ownerPiece );
		Destruct_ReadU16( savefile, rg.neighbourPiece );
		Destruct_ReadU32( savefile, rg.firstVert );
		Destruct_ReadU32( savefile, rg.numVerts );
		Destruct_ReadU32( savefile, rg.firstIndex );
		Destruct_ReadU32( savefile, rg.numIndexes );
		Destruct_ReadPlaneSafe( savefile, rg.plane );
		savefile->ReadFloat( rg.area );
	}

	savefile->ReadInt( n );
	if( n < 0 || n > int( DSTR_MAX_PIECES ) * 64 )
	{
		savefile->Error( "ReadDestructObject: invalid hullVerts count %d", n );
	}
	obj.hullVerts.SetNum( n );
	for( int i = 0; i < obj.hullVerts.Num(); ++i )
	{
		savefile->ReadVec3( obj.hullVerts[i] );
	}

	savefile->ReadInt( n );
	if( n < 0 || n > int( DSTR_MAX_PIECES ) * 64 )
	{
		savefile->Error( "ReadDestructObject: invalid hullFaces count %d", n );
	}
	obj.hullFaces.SetNum( n );
	for( int i = 0; i < obj.hullFaces.Num(); ++i )
	{
		Destruct_ReadPlaneSafe( savefile, obj.hullFaces[i].plane );
		Destruct_ReadU32( savefile, obj.hullFaces[i].firstRingVert );
		Destruct_ReadU32( savefile, obj.hullFaces[i].numRingVerts );
	}

	savefile->ReadInt( n );
	if( n < 0 || n > int( DSTR_MAX_PIECES ) * 1024 )
	{
		savefile->Error( "ReadDestructObject: invalid hullFaceVerts count %d", n );
	}
	obj.hullFaceVerts.SetNum( n );
	for( int i = 0; i < obj.hullFaceVerts.Num(); ++i )
	{
		Destruct_ReadU16( savefile, obj.hullFaceVerts[i] );
	}

	savefile->ReadInt( n );
	if( n < 0 || n > 262144 )
	{
		savefile->Error( "ReadDestructObject: invalid verts count %d", n );
	}
	obj.verts.SetNum( n );
	if( obj.verts.Num() > 0 )
	{
		savefile->Read( obj.verts.Ptr(), obj.verts.Num() * int( sizeof( idDrawVert ) ) );
	}

	savefile->ReadInt( n );
	if( n < 0 || n > 524288 )
	{
		savefile->Error( "ReadDestructObject: invalid indexes count %d", n );
	}
	obj.indexes.SetNum( n );
	for( int i = 0; i < obj.indexes.Num(); ++i )
	{
		uint16_t idx = 0;
		Destruct_ReadU16( savefile, idx );
		obj.indexes[i] = triIndex_t( idx );
	}

	// Validate piece, hull, and draw range slices to prevent OOB accesses on corrupt saves.
	const uint32_t totalHullVerts = uint32_t( obj.hullVerts.Num() );
	const uint32_t totalHullFaces = uint32_t( obj.hullFaces.Num() );
	const uint32_t totalHullFaceVerts = uint32_t( obj.hullFaceVerts.Num() );
	const uint32_t totalRanges = uint32_t( obj.ranges.Num() );
	const uint32_t totalVerts = uint32_t( obj.verts.Num() );
	const uint32_t totalIndexes = uint32_t( obj.indexes.Num() );
	for( int i = 0; i < obj.pieces.Num(); ++i )
	{
		const destructPiece_t& pc = obj.pieces[i];
		if( pc.firstHullVert > totalHullVerts || pc.numHullVerts > totalHullVerts - pc.firstHullVert ||
			pc.firstHullFace > totalHullFaces || pc.numHullFaces > totalHullFaces - pc.firstHullFace ||
			pc.firstRange > totalRanges || pc.numRanges > totalRanges - pc.firstRange )
		{
			savefile->Error( "ReadDestructObject: piece %d slice OOB", i );
		}
		for( uint32_t f = 0; f < pc.numHullFaces; ++f )
		{
			const destructHullFace_t& hf = obj.hullFaces[int( pc.firstHullFace + f )];
			if( hf.firstRingVert > totalHullFaceVerts || hf.numRingVerts > totalHullFaceVerts - hf.firstRingVert )
			{
				savefile->Error( "ReadDestructObject: piece %d face %u ring slice OOB", i, f );
			}
			for( uint32_t k = 0; k < hf.numRingVerts; ++k )
			{
				if( uint32_t( obj.hullFaceVerts[int( hf.firstRingVert + k )] ) >= pc.numHullVerts )
				{
					savefile->Error( "ReadDestructObject: piece %d face %u vert index OOB", i, f );
				}
			}
		}
	}
	for( int i = 0; i < obj.ranges.Num(); ++i )
	{
		const destructRange_t& rg = obj.ranges[i];
		if( rg.firstVert > totalVerts || rg.numVerts > totalVerts - rg.firstVert ||
			rg.firstIndex > totalIndexes || rg.numIndexes > totalIndexes - rg.firstIndex )
		{
			savefile->Error( "ReadDestructObject: range %d slice OOB", i );
		}
		for( uint32_t k = 0; k < rg.numIndexes; ++k )
		{
			const uint32_t idx = uint32_t( obj.indexes[int( rg.firstIndex + k )] );
			if( idx < rg.firstVert || idx >= rg.firstVert + rg.numVerts )
			{
				savefile->Error( "ReadDestructObject: range %d index %u OOB", i, idx );
			}
		}
	}
}
} // namespace

void idFuncDestruct::SpawnLightShard( int pieceId, const idVec3& linVel, const idVec3& angVel )
{
	if( activeObj == NULL || pieceId < 0 || pieceId >= activeObj->pieces.Num() )
	{
		return;
	}

	const destructPiece_t& pc = activeObj->pieces[pieceId];
	idTraceModel trm;
	Destruct_BuildPieceTraceModel( *activeObj, pieceId, true, trm );

	idClipModel* cm = new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( trm );
	if( activeObj->physicsMaterial.Length() > 0 )
	{
		cm->SetMaterial( declManager->FindMaterial( activeObj->physicsMaterial.c_str(), false ) );
	}

	const idPhysics* parentPhys = GetPhysics();
	const idVec3 shardWorldOrigin = parentPhys->GetOrigin() + pc.comLocal * parentPhys->GetAxis();
	const idMat3 shardWorldAxis = parentPhys->GetAxis();

	sjDestructLightShard_t* shard = new( TAG_PARTICLE ) sjDestructLightShard_t;
	shard->pieceId = pieceId;
	shard->droppedTimeMs = gameLocal.time;
	shard->solidCleared = true;
	shard->clipModel = cm;
	shard->comLocal = pc.comLocal;
	shard->clipId = 10000 + ( nextShardClipToken++ & 0x3FFFFFFF );
	lightShards.Append( shard );

	shard->physicsObj.SetSelf( this );
	shard->physicsObj.SetClipModel( cm, 0.5f );
	cm->SetId( shard->clipId );
	shard->physicsObj.SetOrigin( shardWorldOrigin );
	shard->physicsObj.SetAxis( shardWorldAxis );
	shard->physicsObj.SetMass( Max( 0.25f, pc.massLb ) );
	shard->physicsObj.SetGravity( gameLocal.GetGravity() );
	// NP-12a: Spawn M4-B light shards non-solid and unlinked from gameLocal.clip (no shard-vs-shard broadphase churn).
	shard->physicsObj.SetContents( 0 );
	shard->physicsObj.UnlinkClip();
	shard->physicsObj.SetClipMask( MASK_SOLID | CONTENTS_BODY | CONTENTS_MOVEABLECLIP );

	idVec3 vLin = linVel;
	idVec3 vAng = angVel;
	Destruct_ClampVelocities( vLin, vAng );
	shard->physicsObj.SetLinearVelocity( vLin );
	shard->physicsObj.SetWorldAngularVelocity( vAng );
	shard->physicsObj.Activate();

	shardVisualsChanged = true;
	shardBoundsDirty = true;
	UpdateShardRenderBounds();
	BecomeActive( TH_PHYSICS | TH_THINK | TH_UPDATEVISUALS );
}

void idFuncDestruct::ReleasePieces( const uint64_t releaseMask[2], const idVec3& hitPoint, const idVec3& breakDir, float impulseMag, bool forceAllLightShards )
{
	if( activeObj == NULL )
	{
		return;
	}
	if( releaseMask[0] == 0ull && releaseMask[1] == 0ull )
	{
		return;
	}

	const int n = GetPieceCount();
	const idPhysics* parentPhys = GetPhysics();
	const idVec3 parentOrigin = parentPhys->GetOrigin();
	const idMat3 parentAxis = parentPhys->GetAxis();
	const idVec3 parentLinVel = parentPhys->GetLinearVelocity();
	const idVec3 parentAngVel = parentPhys->GetAngularVelocity();
	const idVec3 parentWorldCOM = dynamicVessel ? ( parentOrigin + vesselComLocal * parentAxis ) : parentOrigin;

	idVec3 dirNorm = breakDir;
	if( dirNorm.Normalize() < 1.0e-4f )
	{
		dirNorm.Set( 0.0f, 0.0f, 1.0f );
	}

	idBounds combinedReleasedBounds;
	combinedReleasedBounds.Clear();
	bool clipsRemoved = false;

	for( int p = 0; p < n; ++p )
	{
		if( !TestAttachedBit( releaseMask, p ) || !IsPieceAttached( p ) )
		{
			continue;
		}

		ClearPieceAttached( p );
		const destructPiece_t& pc = activeObj->pieces[p];
		const idVec3 pieceWorldCOM = parentOrigin + pc.comLocal * parentAxis;

		// 1. Synchronous hydraulic aperture unsealing for SJ4-B
		if( p < pieceApertures.Num() && pieceApertures[p] != 0u )
		{
			const idBounds pwBounds = PieceWorldBounds( p );
			idVec3 clampedBreakPoint = hitPoint;
			if( !pwBounds.IsCleared() )
			{
				clampedBreakPoint.x = idMath::ClampFloat( pwBounds[0].x, pwBounds[1].x, hitPoint.x );
				clampedBreakPoint.y = idMath::ClampFloat( pwBounds[0].y, pwBounds[1].y, hitPoint.y );
				clampedBreakPoint.z = idMath::ClampFloat( pwBounds[0].z, pwBounds[1].z, hitPoint.z );
			}
			SJ_OpenFluidAperture( pieceApertures[p], clampedBreakPoint, dirNorm );
		}

		// 2. Remove from native idClip multi-part wall
		if( !dynamicVessel && p < staticPhysics.GetNumClipModels() )
		{
			staticPhysics.SetClipModel( NULL, 1.0f, p, true );
			clipsRemoved = true;
		}
		else
		{
			clipsRemoved = true;
		}

		combinedReleasedBounds.AddBounds( PieceWorldBounds( p ) );

		// 3. Inherited rigid velocity + outward break velocity (NM-16 signed lever arm & gyration scaling)
		const idVec3 rArm = pieceWorldCOM - parentWorldCOM;
		const idVec3 vInherit = parentLinVel + parentAngVel.Cross( rArm );

		idVec3 radial = pieceWorldCOM - hitPoint;
		const float rawDist = radial.Normalize();
		const float radialDist = Max( 8.0f, rawDist );
		const float falloff = 1.0f / ( 1.0f + 0.02f * radialDist );
		const float speedPush = Min( 240.0f, Max( 20.0f, impulseMag * falloff / Max( 1.0f, pc.massLb ) ) );
		idVec3 pushDir = ( rawDist > 1.0e-3f ) ? ( dirNorm * 0.65f + radial * 0.35f ) : dirNorm;
		if( pushDir.Normalize() < 1.0e-4f )
		{
			pushDir = dirNorm;
		}
		idVec3 pieceLinVel = vInherit + pushDir * speedPush;

		const idBounds pieceWorldBnd = PieceWorldBounds( p );
		idVec3 hitOnPiece = hitPoint;
		if( !pieceWorldBnd.IsCleared() )
		{
			hitOnPiece.x = idMath::ClampFloat( pieceWorldBnd[0].x, pieceWorldBnd[1].x, hitPoint.x );
			hitOnPiece.y = idMath::ClampFloat( pieceWorldBnd[0].y, pieceWorldBnd[1].y, hitPoint.y );
			hitOnPiece.z = idMath::ClampFloat( pieceWorldBnd[0].z, pieceWorldBnd[1].z, hitPoint.z );
		}
		const idVec3 leverArm = hitOnPiece - pieceWorldCOM;
		const float pieceRadius = Max( 4.0f, 0.5f * ( pc.boundsLocal[1] - pc.boundsLocal[0] ).Length() );
		idVec3 pieceAngVel = parentAngVel + leverArm.Cross( dirNorm ) * ( speedPush / ( 0.45f * pieceRadius * pieceRadius ) );
		Destruct_ClampVelocities( pieceLinVel, pieceAngVel );

		// 4. Two-tier DQ6 debris spawn: < lightVolumeU3 (or explicit light flag, or budget refusal) -> M4-B light shard
		const bool isLightPiece = forceAllLightShards ||
								  ( pc.volumeU3 < activeObj->lightVolumeU3 ) ||
								  ( ( pc.flags & DSTR_PIECE_FLAG_LIGHT_DEBRIS ) != 0 );

		bool spawnedChunkEntity = false;
		if( !isLightPiece )
		{
			idDict pieceArgs;
			pieceArgs.Set( "classname", "func_destruct_piece" );
			pieceArgs.SetVector( "origin", pieceWorldCOM );
			pieceArgs.SetInt( "health", Max( 1, pc.chunkHealth ) );
			pieceArgs.SetBool( "nodrop", true );
			pieceArgs.SetBool( "_init_from_piece", true );

			idEntity* spawned = NULL;
			if( gameLocal.SpawnEntityDef( pieceArgs, &spawned ) && spawned != NULL && spawned->IsType( idDestructPiece::Type ) )
			{
				idDestructPiece* chunk = static_cast<idDestructPiece*>( spawned );
				chunk->InitFromPiece( this, *activeObj, p, pieceWorldCOM, parentAxis, pieceLinVel, pieceAngVel, activeObj->chunkDecay );
				spawnedChunkEntity = true;
			}
		}

		if( !spawnedChunkEntity )
		{
			SpawnLightShard( p, pieceLinVel, pieceAngVel );
		}
	}

	const bool anyAttached = ( attachedMask[0] | attachedMask[1] ) != 0ull;
	health = anyAttached ? structuralHealth : 0;

	if( clipsRemoved )
	{
		if( dynamicVessel )
		{
			if( !anyAttached )
			{
				rigidPhysics.SetContents( 0 );
				rigidPhysics.SetClipMask( 0 );
				rigidPhysics.PutToRest();
			}
			else
			{
				UpdateRigidVesselClipBoundsAndMass( false );
			}
		}
		else
		{
			if( !anyAttached )
			{
				staticPhysics.SetContents( 0 );
			}
			WakeTouchingRigidProps( combinedReleasedBounds );
		}

		SJ_EntityClipsChanged( this, false );
	}

	if( !anyAttached )
	{
		gameLocal.NotifyObstacleRemove( this );
	}
	else if( dynamicVessel )
	{
		if( rigidPhysics.IsAtRest() )
		{
			gameLocal.NotifyObstacleSleep( this );
		}
		else
		{
			gameLocal.NotifyObstacleWake( this );
		}
	}
	else
	{
		gameLocal.NotifyObstacleWake( this );
	}

	if( lightShards.Num() > 0 )
	{
		UpdateShardRenderBounds();
		shardVisualsChanged = true;
		BecomeActive( TH_PHYSICS | TH_THINK | TH_UPDATEVISUALS );
	}

	// NP-7: Defer wall render-model rebuild to once per frame in Think()/Present() (and Save()) so multi-hit blasts coalesce.
	wallModelDirty = true;
	if( !anyAttached )
	{
		RebuildWallRenderModel();
		UpdateVisuals();
		Present();
	}
	else
	{
		BecomeActive( TH_THINK | TH_UPDATEVISUALS );
	}

	if( !anyAttached )
	{
		fl.takedamage = false;
		ActivateTargets( this );
		if( removeOnBreak && lightShards.Num() == 0 )
		{
			PostEventMS( &EV_Remove, 0 );
		}
	}
}

void idFuncDestruct::Damage( idEntity* inflictor, idEntity* attacker, const idVec3& dir, const char* damageDefName, const float damageScale, const int location )
{
	if( !fl.takedamage || activeObj == NULL )
	{
		return;
	}
	if( ( attachedMask[0] | attachedMask[1] ) == 0ull )
	{
		return;
	}

	const idDict* damageDef = gameLocal.FindEntityDefDict( damageDefName, false );
	const float baseDamage = damageDef ? damageDef->GetFloat( "damage", "0" ) : 0.0f;
	const int dHit = int( std::floor( Max( 0.0f, baseDamage * damageScale ) ) );

	// DQ5 minimum damage gate (default 10; no fractional chip accumulation).
	if( dHit <= 0 || dHit < activeObj->minDamage )
	{
		return;
	}

	const int n = GetPieceCount();
	idVec3 dirNorm = dir;
	if( dirNorm.Normalize() < 1.0e-4f )
	{
		dirNorm.Set( 0.0f, 0.0f, 1.0f );
	}

	int hitPiece = -1;
	idVec3 hitPoint = GetPhysics()->GetAbsBounds().GetCenter();

	if( !dynamicVessel && location >= 0 && location < n && IsPieceAttached( location ) )
	{
		hitPiece = location;
		hitPoint = PieceWorldCOM( hitPiece );
	}
	else if( !dynamicVessel && lastImpulseTime == gameLocal.time && lastImpulsePiece >= 0 && IsPieceAttached( lastImpulsePiece ) )
	{
		hitPiece = lastImpulsePiece;
		hitPoint = lastImpulsePoint;
	}
	else if( inflictor != NULL && inflictor != attacker )
	{
		const idVec3 inflictorOrigin = inflictor->GetPhysics()->GetAbsBounds().GetCenter();
		hitPiece = RaycastAttachedPieces( inflictorOrigin - dirNorm * 24.0f, inflictorOrigin + dirNorm * 96.0f, &hitPoint );
		if( hitPiece < 0 )
		{
			hitPoint = inflictorOrigin;
			hitPiece = ResolveHitPiece( hitPoint, INVALID_JOINT );
		}
	}
	else if( dir.LengthSqr() > 1.05f )
	{
		const idVec3 explosionOrigin = GetPhysics()->GetAbsBounds().GetCenter() - dir;
		hitPoint = explosionOrigin;
		hitPiece = ResolveHitPiece( hitPoint, INVALID_JOINT );
	}
	else
	{
		if( attacker != NULL )
		{
			const idVec3 rayStart = attacker->IsType( idPlayer::Type )
				? static_cast<const idPlayer*>( attacker )->GetEyePosition()
				: attacker->GetPhysics()->GetAbsBounds().GetCenter();
			hitPiece = RaycastAttachedPieces( rayStart, rayStart + dirNorm * 4096.0f, &hitPoint );
		}
		if( hitPiece < 0 )
		{
			hitPoint = ( inflictor != NULL ) ? inflictor->GetPhysics()->GetAbsBounds().GetCenter() : GetPhysics()->GetAbsBounds().GetCenter();
			hitPiece = ResolveHitPiece( hitPoint, INVALID_JOINT );
		}
	}

	if( hitPiece < 0 )
	{
		return;
	}

	uint64_t toRelease[2] = { 0ull, 0ull };

	if( activeObj->breakMode == DSTR_BREAK_ALL )
	{
		structuralHealth -= dHit;
		if( structuralHealth <= 0 )
		{
			toRelease[0] = attachedMask[0] & ~activeObj->fixedMask[0];
			toRelease[1] = attachedMask[1] & ~activeObj->fixedMask[1];
			// NB-23: Only release all pieces when the object actually has no fixed anchors (never shatter anchors on hit 2).
			if( ( activeObj->fixedMask[0] | activeObj->fixedMask[1] ) == 0ull )
			{
				// Dynamic vessels or walls without fixed anchors release everything on structural failure.
				toRelease[0] = attachedMask[0];
				toRelease[1] = attachedMask[1];
			}
		}
	}
	else
	{
		// DSTR_BREAK_SUPPORTED
		pieceHealth[hitPiece] -= dHit;
		if( pieceHealth[hitPiece] <= 0 )
		{
			uint64_t remaining[2] = { attachedMask[0], attachedMask[1] };
			ClearAttachedBit( remaining, hitPiece );

			const uint64_t fixedSeedLo = remaining[0] & activeObj->fixedMask[0];
			const uint64_t fixedSeedHi = remaining[1] & activeObj->fixedMask[1];
			const bool hasAnyFixedAnchor = ( ( activeObj->fixedMask[0] | activeObj->fixedMask[1] ) != 0ull ) || requireSupport;

			if( hasAnyFixedAnchor )
			{
				// 128-bit BFS from intact anchored pieces along adjMask edges.
				uint64_t reachable[2] = { fixedSeedLo, fixedSeedHi };
				uint64_t frontier[2] = { fixedSeedLo, fixedSeedHi };

				while( ( frontier[0] | frontier[1] ) != 0ull )
				{
					uint64_t nextFrontier[2] = { 0ull, 0ull };
					for( int p = 0; p < n; ++p )
					{
						if( !TestAttachedBit( frontier, p ) )
						{
							continue;
						}
						const destructPiece_t& pc = activeObj->pieces[p];
						const uint64_t addLo = ( pc.adjMask[0] & remaining[0] ) & ~reachable[0];
						const uint64_t addHi = ( pc.adjMask[1] & remaining[1] ) & ~reachable[1];
						reachable[0] |= addLo;
						reachable[1] |= addHi;
						nextFrontier[0] |= addLo;
						nextFrontier[1] |= addHi;
					}
					frontier[0] = nextFrontier[0];
					frontier[1] = nextFrontier[1];
				}

				toRelease[0] = attachedMask[0] & ~reachable[0];
				toRelease[1] = attachedMask[1] & ~reachable[1];
			}
			else
			{
				// No anchors defined: break only the destroyed piece.
				SetAttachedBit( toRelease, hitPiece );
			}
		}
	}

	health = ( ( attachedMask[0] | attachedMask[1] ) == 0ull ) ? 0 : structuralHealth;

	if( ( toRelease[0] | toRelease[1] ) != 0ull )
	{
		const float pushScale = idMath::ClampFloat( 0.25f, 4.0f, damageScale ) * Max( 0.0f, sj_weaponPushScale.GetFloat() );
		const float basePush = damageDef ? Max( 50.0f, damageDef->GetFloat( "push", "400" ) * 0.25f ) : 100.0f;
		const float pushImpulse = basePush * pushScale;
		ReleasePieces( toRelease, hitPoint, dir, pushImpulse, false );
	}
}

bool idFuncDestruct::Collide( const trace_t& collision, const idVec3& velocity )
{
	if( steppingFallbackShards || !dynamicVessel || activeObj == NULL || !fl.takedamage )
	{
		return false;
	}

	const float impactSpeed = -( velocity * collision.c.normal );
	const float breakSpeed = spawnArgs.GetFloat( "break_velocity", "180" );
	if( impactSpeed <= breakSpeed )
	{
		return false;
	}

	const float relImpact = ( impactSpeed - breakSpeed ) * 0.25f + float( activeObj->minDamage );
	if( int( std::floor( relImpact ) ) < activeObj->minDamage )
	{
		return false;
	}

	const int hitPiece = ResolveHitPiece( collision.c.point, collision.c.id );
	if( hitPiece < 0 )
	{
		return false;
	}

	uint64_t toRelease[2] = { 0ull, 0ull };
	if( activeObj->breakMode == DSTR_BREAK_ALL || impactSpeed >= breakSpeed * 1.75f )
	{
		toRelease[0] = attachedMask[0];
		toRelease[1] = attachedMask[1];
	}
	else
	{
		SetAttachedBit( toRelease, hitPiece );
	}

	ReleasePieces( toRelease, collision.c.point, -collision.c.normal, impactSpeed * 2.0f, false );
	return true;
}

void idFuncDestruct::ApplyImpulse( idEntity* ent, int id, const idVec3& point, const idVec3& impulse )
{
	( void )ent;
	if( id >= 10000 )
	{
		for( int k = 0; k < lightShards.Num(); ++k )
		{
			if( lightShards[k] != NULL && lightShards[k]->clipId == id )
			{
				lightShards[k]->physicsObj.ApplyImpulse( 0, point, impulse );
				return;
			}
		}
		return;
	}
	if( dynamicVessel )
	{
		rigidPhysics.ApplyImpulse( 0, point, impulse );
		return;
	}
	if( id >= 0 && id < GetPieceCount() )
	{
		lastImpulsePiece = id;
		lastImpulsePoint = point;
		lastImpulseTime = gameLocal.time;
	}
}

void idFuncDestruct::AddForce( idEntity* ent, int id, const idVec3& point, const idVec3& force )
{
	( void )ent;
	if( id >= 10000 )
	{
		for( int k = 0; k < lightShards.Num(); ++k )
		{
			if( lightShards[k] != NULL && lightShards[k]->clipId == id )
			{
				lightShards[k]->physicsObj.AddForce( 0, point, force );
				return;
			}
		}
		return;
	}
	if( dynamicVessel )
	{
		rigidPhysics.AddForce( 0, point, force );
		return;
	}
	if( id >= 0 && id < GetPieceCount() )
	{
		lastImpulsePiece = id;
		lastImpulsePoint = point;
		lastImpulseTime = gameLocal.time;
	}
}

void idFuncDestruct::Hide()
{
	const idBounds prevBounds = GetPhysics()->GetAbsBounds();
	idEntity::Hide();
	FreeShardModelDef();
	if( dynamicVessel )
	{
		rigidPhysics.SetContents( 0 );
	}
	else
	{
		staticPhysics.SetContents( 0 );
	}
	SJ_EntityClipsChanged( this, false );
	gameLocal.NotifyObstacleRemove( this );
	WakeTouchingRigidProps( prevBounds );
}

void idFuncDestruct::Show()
{
	idEntity::Show();
	if( ( attachedMask[0] | attachedMask[1] ) != 0ull )
	{
		if( dynamicVessel )
		{
			rigidPhysics.SetContents( CONTENTS_SOLID );
		}
		else
		{
			staticPhysics.SetContents( CONTENTS_SOLID );
		}
		SJ_EntityClipsChanged( this, false );
		if( !dynamicVessel || rigidPhysics.IsAtRest() )
		{
			gameLocal.NotifyObstacleSleep( this );
		}
	}
	Present();
}

void idFuncDestruct::RebuildWallRenderModel()
{
	if( activeObj == NULL )
	{
		return;
	}

	const bool hasAttached = ( attachedMask[0] | attachedMask[1] ) != 0ull;
	if( !hasAttached )
	{
		FreeModelDef();
		if( ownedRenderModel != NULL )
		{
			if( renderEntity.hModel == ownedRenderModel )
			{
				renderEntity.hModel = NULL;
			}
			renderModelManager->FreeModel( ownedRenderModel );
			ownedRenderModel = NULL;
		}
		visualBounds.Clear();
		wallModelDirty = false;
		wallDefNeedsUpdate = false;
		return;
	}

	if( ownedRenderModel == NULL )
	{
		ownedRenderModel = renderModelManager->AllocModel();
	}
	ownedRenderModel->InitEmpty( DESTRUCT_SNAPSHOT_MODEL );

	const idMaterial* cutMat = defaultCutMaterial;
	if( cutMat == NULL )
	{
		cutMat = declManager->FindMaterial( "_default" );
	}

	struct drawBatch_t
	{
		const idMaterial*		mat;
		idList<int>				rangeIndices;
	};
	idList<drawBatch_t> batches;
	auto findOrCreateBatch = [&]( const idMaterial* mat ) -> int
	{
		for( int b = 0; b < batches.Num(); ++b )
		{
			if( batches[b].mat == mat )
			{
				return b;
			}
		}
		return batches.Append( drawBatch_t{ mat, {} } );
	};

	// Collect visible faces of attached pieces (exterior faces + faces whose neighbour broke off)
	for( int r = 0; r < activeObj->ranges.Num(); ++r )
	{
		const destructRange_t& rg = activeObj->ranges[r];
		if( rg.numVerts == 0 || rg.numIndexes == 0 )
		{
			continue;
		}
		if( !IsPieceAttached( int( rg.ownerPiece ) ) )
		{
			continue;
		}
		if( rg.neighbourPiece != DSTR_NEIGHBOUR_EXTERIOR && IsPieceAttached( int( rg.neighbourPiece ) ) )
		{
			continue;
		}
		const idMaterial* m = ( r < rangeMaterials.Num() && rangeMaterials[r] != NULL ) ? rangeMaterials[r] : cutMat;
		batches[findOrCreateBatch( m )].rangeIndices.Append( r );
	}

	visualBounds.Clear();

	for( int b = 0; b < batches.Num(); ++b )
	{
		const drawBatch_t& batch = batches[b];
		int totalVerts = 0;
		int totalIdx = 0;
		for( int k = 0; k < batch.rangeIndices.Num(); ++k )
		{
			const destructRange_t& rg = activeObj->ranges[batch.rangeIndices[k]];
			totalVerts += int( rg.numVerts );
			totalIdx += int( rg.numIndexes );
		}
		if( totalVerts <= 0 || totalIdx <= 0 )
		{
			continue;
		}

		srfTriangles_t* tris = ownedRenderModel->AllocSurfaceTriangles( totalVerts, totalIdx );
		for( int k = 0; k < batch.rangeIndices.Num(); ++k )
		{
			const destructRange_t& rg = activeObj->ranges[batch.rangeIndices[k]];
			const int baseVert = tris->numVerts;
			const uint32_t vEnd = Min( uint32_t( activeObj->verts.Num() ), rg.firstVert + rg.numVerts );
			for( uint32_t v = rg.firstVert; v < vEnd; ++v )
			{
				tris->verts[tris->numVerts++] = activeObj->verts[int( v )];
			}
			const uint32_t iEnd = Min( uint32_t( activeObj->indexes.Num() ), rg.firstIndex + rg.numIndexes );
			for( uint32_t idx = rg.firstIndex; idx < iEnd; ++idx )
			{
				const uint32_t rel = uint32_t( activeObj->indexes[int( idx )] ) - rg.firstVert;
				tris->indexes[tris->numIndexes++] = triIndex_t( baseVert + int( rel ) );
			}
		}

		tris->tangentsCalculated = true;
		SIMDProcessor->MinMax( tris->bounds[0], tris->bounds[1], tris->verts, tris->numVerts );
		visualBounds.AddBounds( tris->bounds );

		modelSurface_t surf = {};
		surf.id = b;
		surf.shader = batch.mat;
		surf.geometry = tris;
		ownedRenderModel->AddSurface( surf );
	}

	ownedRenderModel->FinishSurfaces( false );
	renderEntity.hModel = ownedRenderModel;
	renderEntity.bounds = visualBounds.IsCleared() ? idBounds( vec3_origin ) : visualBounds;
	wallModelDirty = false;
	wallDefNeedsUpdate = true;
}

void idFuncDestruct::UpdateShardRenderBounds()
{
	shardRenderBounds.Clear();
	for( int i = 0; i < lightShards.Num(); ++i )
	{
		const sjDestructLightShard_t* shard = lightShards[i];
		if( shard == NULL || shard->clipModel == NULL )
		{
			continue;
		}
		idBounds wb;
		wb.FromTransformedBounds( shard->clipModel->GetBounds(), shard->physicsObj.GetOrigin(), shard->physicsObj.GetAxis() );
		shardRenderBounds.AddBounds( wb );
	}
	if( shardRenderBounds.IsCleared() )
	{
		shardRenderBounds = idBounds( vec3_origin ).Expand( 1.0f );
	}
	shardBoundsDirty = false;
}

bool idFuncDestruct::UpdateShardRenderEntity( renderEntity_s* renderEntityArg, const renderView_t* renderView ) const
{
	if( renderView == NULL || activeObj == NULL || lightShards.Num() <= 0 )
	{
		return false;
	}
	if( lastShardRenderUpdate == gameLocal.time || !shardVisualsChanged )
	{
		return false;
	}

	lastShardRenderUpdate = gameLocal.time;
	shardVisualsChanged = false;

	renderEntityArg->hModel->InitEmpty( DESTRUCT_SNAPSHOT_MODEL );

	const idMaterial* cutMat = defaultCutMaterial;
	if( cutMat == NULL )
	{
		cutMat = declManager->FindMaterial( "_default" );
	}

	struct shardBatch_t
	{
		const idMaterial*	mat;
		idList<int>			shardIndices;
		idList<int>			shardRangeIndices;
	};
	idList<shardBatch_t> batches;
	auto findOrCreateBatch = [&]( const idMaterial* mat ) -> int
	{
		for( int b = 0; b < batches.Num(); ++b )
		{
			if( batches[b].mat == mat )
			{
				return b;
			}
		}
		return batches.Append( shardBatch_t{ mat, {}, {} } );
	};

	for( int s = 0; s < lightShards.Num(); ++s )
	{
		const sjDestructLightShard_t* shard = lightShards[s];
		if( shard == NULL || shard->pieceId < 0 || shard->pieceId >= activeObj->pieces.Num() )
		{
			continue;
		}
		const destructPiece_t& pc = activeObj->pieces[shard->pieceId];
		const uint32_t endR = Min( uint32_t( activeObj->ranges.Num() ), pc.firstRange + pc.numRanges );
		for( uint32_t r = pc.firstRange; r < endR; ++r )
		{
			const destructRange_t& rg = activeObj->ranges[int( r )];
			if( rg.numVerts == 0 || rg.numIndexes == 0 )
			{
				continue;
			}
			const idMaterial* m = ( int( r ) < rangeMaterials.Num() && rangeMaterials[int( r )] != NULL ) ? rangeMaterials[int( r )] : cutMat;
			const int b = findOrCreateBatch( m );
			batches[b].shardIndices.Append( s );
			batches[b].shardRangeIndices.Append( int( r ) );
		}
	}

	for( int b = 0; b < batches.Num(); ++b )
	{
		const shardBatch_t& batch = batches[b];
		int totalVerts = 0;
		int totalIdx = 0;
		for( int k = 0; k < batch.shardRangeIndices.Num(); ++k )
		{
			const destructRange_t& rg = activeObj->ranges[batch.shardRangeIndices[k]];
			totalVerts += int( rg.numVerts );
			totalIdx += int( rg.numIndexes );
		}
		if( totalVerts <= 0 || totalIdx <= 0 )
		{
			continue;
		}

		srfTriangles_t* tris = renderEntityArg->hModel->AllocSurfaceTriangles( totalVerts, totalIdx );
		for( int k = 0; k < batch.shardIndices.Num(); ++k )
		{
			const sjDestructLightShard_t* shard = lightShards[batch.shardIndices[k]];
			const destructRange_t& rg = activeObj->ranges[batch.shardRangeIndices[k]];
			const int ageMs = gameLocal.time - shard->droppedTimeMs;
			float fade = 1.0f;
			float shrink = 1.0f;
			if( ageMs > DESTRUCT_SHARD_SOLID_MS )
			{
				const float t = idMath::ClampFloat( 0.0f, 1.0f, float( ageMs - DESTRUCT_SHARD_SOLID_MS ) / float( DESTRUCT_SHARD_LIFETIME_MS - DESTRUCT_SHARD_SOLID_MS ) );
				fade = 1.0f - t;
				shrink = 1.0f - 0.65f * t;
			}
			const dword packedCol = PackColor( idVec4(
				renderEntityArg->shaderParms[SHADERPARM_RED] * fade,
				renderEntityArg->shaderParms[SHADERPARM_GREEN] * fade,
				renderEntityArg->shaderParms[SHADERPARM_BLUE] * fade,
				fade ) );

			const idVec3 shardOrigin = shard->physicsObj.GetOrigin() - renderEntityArg->origin;
			const idMat3& shardAxis = shard->physicsObj.GetAxis();

			const int baseVert = tris->numVerts;
			const uint32_t vEnd = Min( uint32_t( activeObj->verts.Num() ), rg.firstVert + rg.numVerts );
			for( uint32_t v = rg.firstVert; v < vEnd; ++v )
			{
				idDrawVert& dst = tris->verts[tris->numVerts++];
				dst = activeObj->verts[int( v )];
				const idVec3 localToCom = ( dst.xyz - shard->comLocal ) * shrink;
				dst.xyz = shardOrigin + localToCom * shardAxis;
				// NB-24: Rotate normals & tangents into world space so tumbling shards shade accurately.
				dst.SetNormal( dst.GetNormal() * shardAxis );
				dst.SetTangent( dst.GetTangent() * shardAxis );
				dst.SetColor( packedCol );
			}
			const uint32_t iEnd = Min( uint32_t( activeObj->indexes.Num() ), rg.firstIndex + rg.numIndexes );
			for( uint32_t idx = rg.firstIndex; idx < iEnd; ++idx )
			{
				const uint32_t rel = uint32_t( activeObj->indexes[int( idx )] ) - rg.firstVert;
				tris->indexes[tris->numIndexes++] = triIndex_t( baseVert + int( rel ) );
			}
		}

		tris->tangentsCalculated = true;
		SIMDProcessor->MinMax( tris->bounds[0], tris->bounds[1], tris->verts, tris->numVerts );

		modelSurface_t surf = {};
		surf.id = b;
		surf.shader = batch.mat;
		surf.geometry = tris;
		renderEntityArg->hModel->AddSurface( surf );
	}

	return true;
}

bool idFuncDestruct::ShardModelCallback( renderEntity_s* renderEntityArg, const renderView_t* renderView )
{
	if( renderEntityArg == NULL || renderEntityArg->entityNum < 0 || renderEntityArg->entityNum >= MAX_GENTITIES )
	{
		return false;
	}
	const idEntity* ent = gameLocal.entities[renderEntityArg->entityNum];
	if( ent == NULL || !ent->IsType( idFuncDestruct::Type ) )
	{
		return false;
	}
	return static_cast<const idFuncDestruct*>( ent )->UpdateShardRenderEntity( renderEntityArg, renderView );
}

void idFuncDestruct::PresentShards()
{
	if( lightShards.Num() <= 0 || IsHidden() )
	{
		FreeShardModelDef();
		return;
	}
	if( shardModelDefHandle != -1 && !shardVisualsChanged && !shardBoundsDirty )
	{
		return;
	}

	if( shardRenderModel == NULL )
	{
		shardRenderModel = renderModelManager->AllocModel();
		shardRenderModel->InitEmpty( DESTRUCT_SNAPSHOT_MODEL );
	}
	if( shardBoundsDirty || shardRenderBounds.IsCleared() )
	{
		UpdateShardRenderBounds();
	}

	shardRenderEntity.entityNum = entityNumber;
	shardRenderEntity.hModel = shardRenderModel;
	shardRenderEntity.callback = idFuncDestruct::ShardModelCallback;
	shardRenderEntity.noShadow = true;
	shardRenderEntity.noSelfShadow = true;
	shardRenderEntity.noDynamicInteractions = false;
	shardRenderEntity.entityFlags = RE_FLAG_DEBRIS_PIECE | RE_FLAG_NO_STATIC_SHADOW_CACHE;
	shardRenderEntity.origin = vec3_origin;
	shardRenderEntity.axis = mat3_identity;
	shardRenderEntity.bounds = shardRenderBounds;
	shardRenderEntity.shaderParms[SHADERPARM_RED] = renderEntity.shaderParms[SHADERPARM_RED];
	shardRenderEntity.shaderParms[SHADERPARM_GREEN] = renderEntity.shaderParms[SHADERPARM_GREEN];
	shardRenderEntity.shaderParms[SHADERPARM_BLUE] = renderEntity.shaderParms[SHADERPARM_BLUE];
	shardRenderEntity.shaderParms[SHADERPARM_ALPHA] = renderEntity.shaderParms[SHADERPARM_ALPHA];
	shardRenderEntity.timeGroup = GetTimeGroup();
	shardRenderEntity.maxVisDist = renderEntity.maxVisDist;
	shardRenderEntity.minVisPixels = renderEntity.minVisPixels;
	shardRenderEntity.forceUpdate = 1;

	if( shardModelDefHandle == -1 )
	{
		shardModelDefHandle = gameRenderWorld->AddEntityDef( &shardRenderEntity );
	}
	else
	{
		gameRenderWorld->UpdateEntityDef( shardModelDefHandle, &shardRenderEntity );
	}
	shardRenderEntity.forceUpdate = 0;
	shardVisualsChanged = true;
}

void idFuncDestruct::Present()
{
	if( !gameLocal.isNewFrame )
	{
		return;
	}

	BecomeInactive( TH_UPDATEVISUALS );

	if( pieceApertures.Num() > 0 &&
		( GetPhysics()->GetOrigin() != renderEntity.origin || !GetPhysics()->GetAxis().Compare( renderEntity.axis, 1.0e-5f ) ) )
	{
		SyncFluidApertureTransforms();
	}

	if( IsHidden() )
	{
		FreeModelDef();
		FreeShardModelDef();
		return;
	}

	const bool hasAttached = ( attachedMask[0] | attachedMask[1] ) != 0ull;
	if( hasAttached )
	{
		if( wallModelDirty )
		{
			RebuildWallRenderModel();
		}
		if( renderEntity.hModel != NULL )
		{
			renderEntity.origin = GetPhysics()->GetOrigin();
			renderEntity.axis = GetPhysics()->GetAxis();
			renderEntity.forceUpdate = wallDefNeedsUpdate ? 1 : 0;

			if( modelDefHandle == -1 )
			{
				modelDefHandle = gameRenderWorld->AddEntityDef( &renderEntity );
			}
			else
			{
				gameRenderWorld->UpdateEntityDef( modelDefHandle, &renderEntity );
			}
			renderEntity.forceUpdate = 0;
			wallDefNeedsUpdate = false;
		}
	}
	else
	{
		FreeModelDef();
		wallModelDirty = false;
		wallDefNeedsUpdate = false;
	}

	if( lightShards.Num() > 0 )
	{
		PresentShards();
	}
	else
	{
		FreeShardModelDef();
	}
}

void idFuncDestruct::Think()
{
	const int dtMs = gameLocal.time - gameLocal.previousTime;
	const bool useLightDebris = SJ_LightDebrisActive();

	// 1. Step and expire M4-B light shards
	bool anyShardMovingOrFading = false;
	for( int i = 0; i < lightShards.Num(); ++i )
	{
		sjDestructLightShard_t* shard = lightShards[i];
		const int ageMs = gameLocal.time - shard->droppedTimeMs;
		if( ageMs >= DESTRUCT_SHARD_LIFETIME_MS )
		{
			RemoveLightShard( i );
			--i;
			continue;
		}
		if( !shard->solidCleared && ageMs >= DESTRUCT_SHARD_SOLID_MS )
		{
			shard->solidCleared = true;
			shard->physicsObj.SetContents( 0 );
			shard->physicsObj.UnlinkClip();
		}

		if( dtMs > 0 )
		{
			if( useLightDebris )
			{
				SJ_CheckLightRigidSupport( &shard->physicsObj );
				SJ_StepLightRigidBody( this, &shard->physicsObj, dtMs, false );
			}
			else
			{
				struct scopedFallbackShardStepGuard_t
				{
					bool& flag;
					explicit scopedFallbackShardStepGuard_t( bool& f ) : flag( f ) { flag = true; }
					~scopedFallbackShardStepGuard_t() { flag = false; }
					scopedFallbackShardStepGuard_t( const scopedFallbackShardStepGuard_t& ) = delete;
					scopedFallbackShardStepGuard_t& operator=( const scopedFallbackShardStepGuard_t& ) = delete;
				} guard( steppingFallbackShards );
				shard->physicsObj.Evaluate( dtMs, gameLocal.time );
			}
		}

		if( !shard->physicsObj.IsAtRest() || ageMs >= DESTRUCT_SHARD_SOLID_MS )
		{
			anyShardMovingOrFading = true;
		}
	}

	if( lightShards.Num() == 0 )
	{
		FreeShardModelDef();
	}
	else if( anyShardMovingOrFading || shardBoundsDirty )
	{
		UpdateShardRenderBounds();
		shardVisualsChanged = true;
		BecomeActive( TH_UPDATEVISUALS );
	}

	// 2. Step parent physics (static / bound / dynamic_vessel)
	const idVec3 prevOrigin = GetPhysics()->GetOrigin();
	const idMat3 prevAxis = GetPhysics()->GetAxis();
	RunPhysics();
	if( GetPhysics()->GetOrigin() != prevOrigin || !GetPhysics()->GetAxis().Compare( prevAxis, 1.0e-5f ) )
	{
		SyncFluidApertureTransforms();
	}

	if( lightShards.Num() > 0 || ( dynamicVessel && !rigidPhysics.IsAtRest() ) )
	{
		BecomeActive( TH_THINK );
	}
	else
	{
		BecomeInactive( TH_THINK | TH_PHYSICS );
	}

	if( wallModelDirty )
	{
		RebuildWallRenderModel();
	}

	if( ( attachedMask[0] | attachedMask[1] ) == 0ull && lightShards.Num() == 0 )
	{
		FreeModelDef();
		FreeShardModelDef();
		BecomeInactive( TH_THINK | TH_PHYSICS | TH_UPDATEVISUALS );
		if( removeOnBreak )
		{
			PostEventMS( &EV_Remove, 0 );
		}
		return;
	}

	Present();
}

void idFuncDestruct::Save( idSaveGame* savefile ) const
{
	if( wallModelDirty )
	{
		const_cast<idFuncDestruct*>( this )->RebuildWallRenderModel();
	}

	savefile->WriteBool( usesOwnedCookedObj );
	if( usesOwnedCookedObj )
	{
		WriteDestructObject( savefile, localCookedObj );
	}
	const uint64_t savedSourceHash64 = ( activeObj != NULL ) ? activeObj->sourceHash64 : 0ull;
	Destruct_WriteUint64( savefile, savedSourceHash64 );

	savefile->WriteBool( dynamicVessel );
	savefile->WriteBool( requireSupport );
	savefile->WriteBool( removeOnBreak );
	savefile->WriteInt( fluidElement );
	Destruct_WriteUint64( savefile, uint64_t( sealedVolumeQ ) );
	Destruct_WriteUint64( savefile, uint64_t( perPieceBaseQ ) );
	savefile->WriteInt( perPieceRemQ );
	Destruct_WriteUint64( savefile, attachedMask[0] );
	Destruct_WriteUint64( savefile, attachedMask[1] );
	savefile->WriteInt( structuralHealth );
	savefile->WriteInt( nextShardClipToken );

	savefile->WriteInt( pieceHealth.Num() );
	for( int i = 0; i < pieceHealth.Num(); ++i )
	{
		savefile->WriteInt( pieceHealth[i] );
	}

	savefile->WriteInt( pieceApertures.Num() );
	for( int i = 0; i < pieceApertures.Num(); ++i )
	{
		Destruct_WriteU32( savefile, pieceApertures[i] );
	}

	savefile->WriteFloat( vesselMass );
	savefile->WriteVec3( vesselComLocal );
	savefile->WriteMat3( vesselInertiaLocal );
	savefile->WriteBounds( visualBounds );

	if( dynamicVessel )
	{
		savefile->WriteStaticObject( rigidPhysics );
	}
	else
	{
		savefile->WriteStaticObject( staticPhysics );
	}

	savefile->WriteInt( lightShards.Num() );
	for( int i = 0; i < lightShards.Num(); ++i )
	{
		const sjDestructLightShard_t* shard = lightShards[i];
		savefile->WriteInt( shard->pieceId );
		savefile->WriteInt( shard->droppedTimeMs );
		savefile->WriteBool( shard->solidCleared );
		savefile->WriteVec3( shard->comLocal );
		savefile->WriteInt( shard->clipId );
		savefile->WriteStaticObject( shard->physicsObj );
	}
}

void idFuncDestruct::Restore( idRestoreGame* savefile )
{
	ClearLightShards();
	FreeModelDef();
	FreeShardModelDef();
	if( shardRenderModel != NULL )
	{
		renderModelManager->FreeModel( shardRenderModel );
		shardRenderModel = NULL;
	}
	ownedRenderModel = NULL;
	renderEntity.hModel = NULL;
	shardRenderEntity = {};
	shardRenderBounds.Clear();
	lastShardRenderUpdate = -1;
	shardVisualsChanged = false;
	shardBoundsDirty = false;
	wallModelDirty = false;
	wallDefNeedsUpdate = false;
	steppingFallbackShards = false;
	lastImpulsePiece = -1;
	lastImpulsePoint = vec3_origin;
	lastImpulseTime = -1;
	activeObj = NULL;

	savefile->ReadBool( usesOwnedCookedObj );
	if( usesOwnedCookedObj )
	{
		ReadDestructObject( savefile, localCookedObj );
		activeObj = &localCookedObj;
	}

	uint64_t savedSourceHash64 = 0ull;
	if( savefile->GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_SUNKJOLT_V6 )
	{
		Destruct_ReadUint64( savefile, savedSourceHash64 );
	}

	if( !usesOwnedCookedObj )
	{
		const char* entName = spawnArgs.GetString( "name", "" );
		activeObj = SJ_FindCapturedDestructObject( entName, savedSourceHash64 );
		if( activeObj == NULL )
		{
			activeObj = Destruct_FindLoadedBprocObject( entName, savedSourceHash64 );
		}
		if( activeObj == NULL && savedSourceHash64 != 0ull )
		{
			const destructObject_t* fallbackObj = SJ_FindCapturedDestructObject( entName, 0ull );
			if( fallbackObj == NULL )
			{
				fallbackObj = Destruct_FindLoadedBprocObject( entName, 0ull );
			}
			if( fallbackObj != NULL && fallbackObj->sourceHash64 != 0ull && fallbackObj->sourceHash64 != savedSourceHash64 )
			{
				savefile->Error( "idFuncDestruct::Restore: '%s' sourceHash64 mismatch (saved 0x%llx != loaded 0x%llx)",
					GetName(), ( unsigned long long )savedSourceHash64, ( unsigned long long )fallbackObj->sourceHash64 );
			}
			activeObj = fallbackObj;
		}
	}
	else if( savedSourceHash64 != 0ull && activeObj != NULL && activeObj->sourceHash64 != 0ull && activeObj->sourceHash64 != savedSourceHash64 )
	{
		savefile->Error( "idFuncDestruct::Restore: '%s' owned sourceHash64 mismatch (saved 0x%llx != loaded 0x%llx)",
			GetName(), ( unsigned long long )savedSourceHash64, ( unsigned long long )activeObj->sourceHash64 );
	}

	const int pieceCount = GetPieceCount();

	savefile->ReadBool( dynamicVessel );
	savefile->ReadBool( requireSupport );
	savefile->ReadBool( removeOnBreak );
	savefile->ReadInt( fluidElement );
	if( savefile->GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_SUNKJOLT_V5 )
	{
		uint64_t sq = 0ull, pb = 0ull;
		Destruct_ReadUint64( savefile, sq );
		Destruct_ReadUint64( savefile, pb );
		savefile->ReadInt( perPieceRemQ );
		sealedVolumeQ = int64_t( sq );
		perPieceBaseQ = int64_t( pb );
	}
	else
	{
		float oldSealed = 0.0f, oldPerPiece = 0.0f;
		savefile->ReadFloat( oldSealed );
		savefile->ReadFloat( oldPerPiece );
		sealedVolumeQ = ( oldSealed > 0.0f ) ? int64_t( std::llround( double( oldSealed ) ) ) : 0;
		perPieceBaseQ = ( oldPerPiece > 0.0f ) ? int64_t( std::llround( double( oldPerPiece ) ) ) : 0;
		perPieceRemQ = 0;
	}
	Destruct_ReadUint64( savefile, attachedMask[0] );
	Destruct_ReadUint64( savefile, attachedMask[1] );
	// NB-22: Mask restored attachedMask strictly to valid [0, pieceCount) bits (zeros out when activeObj == NULL).
	if( pieceCount <= 0 )
	{
		attachedMask[0] = 0ull;
		attachedMask[1] = 0ull;
	}
	else if( pieceCount < 64 )
	{
		attachedMask[0] &= ( ( 1ull << pieceCount ) - 1ull );
		attachedMask[1] = 0ull;
	}
	else if( pieceCount == 64 )
	{
		attachedMask[1] = 0ull;
	}
	else if( pieceCount < 128 )
	{
		attachedMask[1] &= ( ( 1ull << ( pieceCount - 64 ) ) - 1ull );
	}
	savefile->ReadInt( structuralHealth );
	savefile->ReadInt( nextShardClipToken );

	int count = 0;
	savefile->ReadInt( count );
	if( count < 0 || count > int( DSTR_MAX_PIECES ) )
	{
		savefile->Error( "idFuncDestruct::Restore: invalid pieceHealth count %d", count );
	}
	if( activeObj != NULL && count != pieceCount )
	{
		savefile->Error( "idFuncDestruct::Restore: pieceHealth count %d != pieceCount %d", count, pieceCount );
	}
	pieceHealth.SetNum( count );
	for( int i = 0; i < count; ++i )
	{
		savefile->ReadInt( pieceHealth[i] );
	}
	if( activeObj == NULL )
	{
		pieceHealth.Clear();
	}

	savefile->ReadInt( count );
	if( count < 0 || count > int( DSTR_MAX_PIECES ) )
	{
		savefile->Error( "idFuncDestruct::Restore: invalid pieceApertures count %d", count );
	}
	if( count != 0 && activeObj != NULL && count != pieceCount )
	{
		savefile->Error( "idFuncDestruct::Restore: pieceApertures count %d != pieceCount %d", count, pieceCount );
	}
	pieceApertures.SetNum( count );
	for( int i = 0; i < count; ++i )
	{
		Destruct_ReadU32( savefile, pieceApertures[i] );
	}
	if( activeObj == NULL )
	{
		pieceApertures.Clear();
	}

	savefile->ReadFloat( vesselMass );
	savefile->ReadVec3( vesselComLocal );
	savefile->ReadMat3( vesselInertiaLocal );
	savefile->ReadBounds( visualBounds );

	if( dynamicVessel )
	{
		savefile->ReadStaticObject( rigidPhysics );
		RestorePhysics( &rigidPhysics );
	}
	else
	{
		savefile->ReadStaticObject( staticPhysics );
		RestorePhysics( &staticPhysics );
	}

	int numShards = 0;
	savefile->ReadInt( numShards );
	if( numShards < 0 || numShards > int( DSTR_MAX_PIECES ) )
	{
		savefile->Error( "idFuncDestruct::Restore: invalid shard count %d", numShards );
	}

	struct scopedRestoreShardGuard_t
	{
		bool& flag;
		explicit scopedRestoreShardGuard_t( bool& f ) : flag( f ) { flag = true; }
		~scopedRestoreShardGuard_t() { flag = false; }
		scopedRestoreShardGuard_t( const scopedRestoreShardGuard_t& ) = delete;
		scopedRestoreShardGuard_t& operator=( const scopedRestoreShardGuard_t& ) = delete;
	};

	for( int i = 0; i < numShards; ++i )
	{
		std::unique_ptr<sjDestructLightShard_t> shard( new( TAG_PARTICLE ) sjDestructLightShard_t );
		savefile->ReadInt( shard->pieceId );
		savefile->ReadInt( shard->droppedTimeMs );
		savefile->ReadBool( shard->solidCleared );
		savefile->ReadVec3( shard->comLocal );
		savefile->ReadInt( shard->clipId );
		if( shard->clipId < 10000 )
		{
			shard->clipId = 10000 + ( nextShardClipToken++ & 0x3FFFFFFF );
		}
		else
		{
			nextShardClipToken = Max( nextShardClipToken, ( shard->clipId - 10000 ) + 1 );
		}

		shard->physicsObj.SetSelf( this );
		{
			scopedRestoreShardGuard_t guard( restoringLightShard );
			savefile->ReadStaticObject( shard->physicsObj );
		}
		shard->physicsObj.SetSelf( this );
		shard->clipModel = shard->physicsObj.GetClipModel();
		if( shard->clipModel != NULL )
		{
			shard->clipModel->SetId( shard->clipId );
		}
		// NB-22: Validate restored shard pieceId against [0, pieceCount) before keeping shard.
		if( activeObj == NULL || shard->pieceId < 0 || shard->pieceId >= pieceCount )
		{
			SJ_ReleaseLightRigidBody( &shard->physicsObj );
			continue;
		}
		if( shard->solidCleared || SJ_LightDebrisActive() )
		{
			shard->solidCleared = true;
			shard->physicsObj.SetContents( 0 );
			shard->physicsObj.UnlinkClip();
		}
		lightShards.Append( shard.release() );
	}

	if( activeObj == NULL )
	{
		gameLocal.Warning( "idFuncDestruct::Restore: '%s' missing cooked object; disabling entity cleanly", GetName() );
		fl.takedamage = false;
		if( dynamicVessel )
		{
			rigidPhysics.SetContents( 0 );
			rigidPhysics.PutToRest();
		}
		else
		{
			staticPhysics.SetContents( 0 );
		}
		BecomeInactive( TH_THINK | TH_PHYSICS | TH_UPDATEVISUALS );
		return;
	}

	CacheRangeMaterials();
	ActivateForShardsOrRestore();
}

void idFuncDestruct::ActivateForShardsOrRestore()
{
	FreeModelDef();
	FreeShardModelDef();

	const bool hasAttached = ( attachedMask[0] | attachedMask[1] ) != 0ull;
	wallModelDirty = hasAttached;
	RebuildWallRenderModel();

	if( lightShards.Num() > 0 )
	{
		UpdateShardRenderBounds();
		shardVisualsChanged = true;
	}

	UpdateVisuals();
	Present();

	if( lightShards.Num() > 0 || ( dynamicVessel && !rigidPhysics.IsAtRest() ) )
	{
		BecomeActive( TH_THINK );
	}
	else
	{
		BecomeInactive( TH_THINK | TH_PHYSICS );
	}

	if( removeOnBreak && !hasAttached && lightShards.Num() == 0 )
	{
		PostEventMS( &EV_Remove, 0 );
	}
}
