#include "precompiled.h"
#pragma hdrstop

#include "../Game_local.h"
#include "../BrittleFracture.h"
#include "../Destructible.h"
#include "Physics_SJWorld.h"
#include "Physics_SJLight.h"
#include <algorithm>

static idCVar sj_lightDebris( "sj_lightDebris", "1", CVAR_GAME | CVAR_BOOL,
	"use fast swept idClip light-debris physics for debris and brittle fracture shards when sunkJolt is active" );

namespace
{
constexpr int SJ_LIGHT_DEBRIS_BUDGET = 4096;
constexpr float SJ_LIGHT_FLOOR_MIN_Z = 0.70710678f; // cos(45 deg)
constexpr float SJ_LIGHT_FIRST_BOUNCE_E = 0.4f;

struct sjLightRecord_t
{
	const idPhysics_RigidBody* key;
	int ownerEntityNum;
	int bounces;
	int supportEntity;
	unsigned supportSpawnId;
	idVec3 supportOrigin;
	idMat3 supportAxis;
	int lastTouchedFrame;
};

struct sjSavedLightRecord_t
{
	int entityNum;
	int shardIndex;
	int bounces;
	int supportEntity;
	unsigned supportSpawnId;
	idVec3 supportOrigin;
	idMat3 supportAxis;
};

idList<sjLightRecord_t> sjLightPool;
idHashIndex sjLightHash;
idList<sjSavedLightRecord_t> sjPendingLightRestore;
int sjLightEvictCursor = 0;

bool SJ_IsOutsideWorldBounds( const idClipModel* clipModel, const idVec3& origin, const idMat3& axis )
{
	idBounds absB;
	absB.FromTransformedBounds( clipModel->GetBounds(), origin, axis );
	return !gameLocal.clip.GetWorldBounds().IntersectsBounds( absB );
}

int SJ_LightKey( const idPhysics_RigidBody* body )
{
	return int( reinterpret_cast<uintptr_t>( body ) >> 4 );
}

int SJ_FindLightRecord( const idPhysics_RigidBody* body )
{
	if( body == NULL ) return -1;
	const int key = SJ_LightKey( body );
	for( int i = sjLightHash.First( key ); i != -1; i = sjLightHash.Next( i ) )
	{
		if( sjLightPool[i].key == body )
		{
			return i;
		}
	}
	return -1;
}

int SJ_AcquireLightRecord( const idPhysics_RigidBody* body, int ownerEntityNum )
{
	int idx = SJ_FindLightRecord( body );
	if( idx >= 0 )
	{
		sjLightPool[idx].ownerEntityNum = ownerEntityNum;
		return idx;
	}

	// Enforce the 4096 active light-mover budget cap with O(1) ring cursor eviction.
	if( sjLightPool.Num() >= SJ_LIGHT_DEBRIS_BUDGET )
	{
		const int evictIdx = sjLightEvictCursor % sjLightPool.Num();
		sjLightEvictCursor = ( evictIdx + 1 ) % SJ_LIGHT_DEBRIS_BUDGET;
		sjLightHash.Remove( SJ_LightKey( sjLightPool[evictIdx].key ), evictIdx );
		sjLightRecord_t& rec = sjLightPool[evictIdx];
		rec.key = body;
		rec.ownerEntityNum = ownerEntityNum;
		rec.bounces = 0;
		rec.supportEntity = -1;
		rec.supportSpawnId = 0;
		rec.supportOrigin.Zero();
		rec.supportAxis.Identity();
		rec.lastTouchedFrame = gameLocal.GetFrameNum();
		sjLightHash.Add( SJ_LightKey( body ), evictIdx );
		return evictIdx;
	}

	sjLightRecord_t rec;
	rec.key = body;
	rec.ownerEntityNum = ownerEntityNum;
	rec.bounces = 0;
	rec.supportEntity = -1;
	rec.supportSpawnId = 0;
	rec.supportOrigin.Zero();
	rec.supportAxis.Identity();
	rec.lastTouchedFrame = gameLocal.GetFrameNum();
	idx = sjLightPool.Append( rec );
	sjLightHash.Add( SJ_LightKey( body ), idx );
	return idx;
}

bool SJ_SupportInvalidOrMoved( const sjLightRecord_t& rec, int clipMask )
{
	if( rec.supportEntity < 0 || rec.supportEntity >= ENTITYNUM_WORLD )
	{
		return false;
	}
	const idEntity* sup = gameLocal.entities[rec.supportEntity];
	if( sup == NULL || unsigned( gameLocal.GetSpawnId( sup ) ) != rec.supportSpawnId || sup->IsHidden() )
	{
		return true;
	}
	const idPhysics* supPhys = sup->GetPhysics();
	if( supPhys == NULL || ( supPhys->GetContents() & clipMask ) == 0 )
	{
		return true;
	}
	if( ( supPhys->GetOrigin() - rec.supportOrigin ).LengthSqr() > 0.25f )
	{
		return true;
	}
	return !supPhys->GetAxis().Compare( rec.supportAxis, 1.0e-4f );
}
}

bool SJ_LightDebrisActive()
{
	return SJ_RigidBackendActive() && sj_lightDebris.GetBool();
}

void SJ_ClearLightDebris()
{
	sjLightPool.Clear();
	sjLightHash.Free();
	sjPendingLightRestore.Clear();
	sjLightEvictCursor = 0;
}

void SJ_SaveLightDebris( idSaveGame* savefile )
{
	idList<sjSavedLightRecord_t> records;
	for( int i = 0; i < sjLightPool.Num(); ++i )
	{
		const sjLightRecord_t& rec = sjLightPool[i];
		if( rec.key == NULL || rec.ownerEntityNum < 0 || rec.ownerEntityNum >= ENTITYNUM_WORLD )
		{
			continue;
		}
		const idEntity* ent = gameLocal.entities[rec.ownerEntityNum];
		if( ent == NULL )
		{
			continue;
		}
		int shardIndex = -1;
		if( ent->GetPhysics() == rec.key )
		{
			shardIndex = -1;
		}
		else if( ent->IsType( idBrittleFracture::Type ) )
		{
			shardIndex = static_cast<const idBrittleFracture*>( ent )->FindShardIndex( rec.key );
			if( shardIndex < 0 )
			{
				continue;
			}
		}
		else if( ent->IsType( idFuncDestruct::Type ) )
		{
			shardIndex = static_cast<const idFuncDestruct*>( ent )->FindShardIndex( rec.key );
			if( shardIndex < 0 )
			{
				continue;
			}
		}
		else
		{
			continue;
		}

		sjSavedLightRecord_t saved;
		saved.entityNum = rec.ownerEntityNum;
		saved.shardIndex = shardIndex;
		saved.bounces = rec.bounces;
		saved.supportEntity = rec.supportEntity;
		saved.supportSpawnId = rec.supportSpawnId;
		saved.supportOrigin = rec.supportOrigin;
		saved.supportAxis = rec.supportAxis;
		records.Append( saved );
	}

	if( records.Num() > 1 )
	{
		std::sort( records.Ptr(), records.Ptr() + records.Num(),
			[]( const sjSavedLightRecord_t& a, const sjSavedLightRecord_t& b )
			{
				if( a.entityNum != b.entityNum ) return a.entityNum < b.entityNum;
				return a.shardIndex < b.shardIndex;
			} );
	}

	savefile->WriteInt( records.Num() );
	for( int i = 0; i < records.Num(); ++i )
	{
		const sjSavedLightRecord_t& s = records[i];
		savefile->WriteInt( s.entityNum );
		savefile->WriteInt( s.shardIndex );
		savefile->WriteInt( s.bounces );
		savefile->WriteInt( s.supportEntity );
		savefile->WriteInt( int( s.supportSpawnId ) );
		savefile->WriteVec3( s.supportOrigin );
		savefile->WriteMat3( s.supportAxis );
	}
}

void SJ_ReadLightDebrisSave( idRestoreGame* savefile )
{
	sjPendingLightRestore.Clear();
	int count = 0;
	savefile->ReadInt( count );
	if( count < 0 || count > SJ_LIGHT_DEBRIS_BUDGET )
	{
		savefile->Error( "SJ_ReadLightDebrisSave: invalid light debris count %d", count );
	}
	sjPendingLightRestore.SetNum( count );
	for( int i = 0; i < count; ++i )
	{
		sjSavedLightRecord_t& s = sjPendingLightRestore[i];
		int savedSupportSpawn = 0;
		savefile->ReadInt( s.entityNum );
		savefile->ReadInt( s.shardIndex );
		savefile->ReadInt( s.bounces );
		savefile->ReadInt( s.supportEntity );
		savefile->ReadInt( savedSupportSpawn );
		s.supportSpawnId = unsigned( savedSupportSpawn );
		savefile->ReadVec3( s.supportOrigin );
		savefile->ReadMat3( s.supportAxis );
	}
}

void SJ_FinishLightDebrisRestore()
{
	sjLightPool.Clear();
	sjLightHash.Free();
	sjLightEvictCursor = 0;

	for( int i = 0; i < sjPendingLightRestore.Num(); ++i )
	{
		const sjSavedLightRecord_t& s = sjPendingLightRestore[i];
		if( s.entityNum < 0 || s.entityNum >= ENTITYNUM_WORLD )
		{
			continue;
		}
		idEntity* ent = gameLocal.entities[s.entityNum];
		if( ent == NULL )
		{
			continue;
		}
		const idPhysics_RigidBody* body = NULL;
		if( s.shardIndex < 0 )
		{
			const idPhysics* phys = ent->GetPhysics();
			if( phys != NULL && phys->IsType( idPhysics_RigidBody::Type ) )
			{
				body = static_cast<const idPhysics_RigidBody*>( phys );
			}
		}
		else if( ent->IsType( idBrittleFracture::Type ) )
		{
			body = static_cast<const idBrittleFracture*>( ent )->GetDroppedShardPhysics( s.shardIndex );
		}
		else if( ent->IsType( idFuncDestruct::Type ) )
		{
			body = static_cast<const idFuncDestruct*>( ent )->GetDroppedShardPhysics( s.shardIndex );
		}
		if( body == NULL )
		{
			continue;
		}

		const int idx = SJ_AcquireLightRecord( body, s.entityNum );
		if( idx < 0 )
		{
			continue;
		}
		sjLightRecord_t& rec = sjLightPool[idx];
		rec.bounces = s.bounces;
		rec.supportEntity = s.supportEntity;
		rec.supportSpawnId = s.supportSpawnId;
		rec.supportOrigin = s.supportOrigin;
		rec.supportAxis = s.supportAxis;
		rec.lastTouchedFrame = gameLocal.GetFrameNum();
		if( s.shardIndex < 0 && ent->IsType( idDebris::Type ) && body->IsAtRest() &&
			rec.supportEntity >= 0 && rec.supportEntity < ENTITYNUM_WORLD )
		{
			ent->BecomeActive( TH_THINK );
		}
	}

	sjPendingLightRestore.Clear();
}

void SJ_ReleaseLightRigidBody( const idPhysics_RigidBody* body )
{
	const int idx = SJ_FindLightRecord( body );
	if( idx < 0 )
	{
		return;
	}
	const int lastIdx = sjLightPool.Num() - 1;
	sjLightHash.Remove( SJ_LightKey( body ), idx );
	if( idx != lastIdx )
	{
		const sjLightRecord_t moved = sjLightPool[lastIdx];
		sjLightHash.Remove( SJ_LightKey( moved.key ), lastIdx );
		sjLightPool[idx] = moved;
		sjLightHash.Add( SJ_LightKey( moved.key ), idx );
	}
	sjLightPool.SetNum( lastIdx );
}

bool SJ_LightRigidHasNonWorldSupport( const idPhysics_RigidBody* body )
{
	const int idx = SJ_FindLightRecord( body );
	if( idx < 0 )
	{
		return false;
	}
	const int sup = sjLightPool[idx].supportEntity;
	return sup >= 0 && sup < ENTITYNUM_WORLD;
}

bool SJ_CheckLightRigidSupport( idPhysics_RigidBody* body )
{
	if( body == NULL || !body->IsAtRest() )
	{
		return false;
	}
	const int idx = SJ_FindLightRecord( body );
	if( idx < 0 )
	{
		return false;
	}
	sjLightRecord_t& rec = sjLightPool[idx];
	if( SJ_SupportInvalidOrMoved( rec, body->GetClipMask() ) )
	{
		rec.bounces = 0;
		rec.supportEntity = -1;
		rec.supportSpawnId = 0;
		rec.supportOrigin.Zero();
		rec.supportAxis.Identity();
		body->Activate();
		return true;
	}
	return false;
}

bool SJ_StepLightRigidBody( idEntity* owner, idPhysics_RigidBody* body, int timeStepMSec, bool callCollide )
{
	if( owner == NULL || body == NULL || timeStepMSec <= 0 )
	{
		return false;
	}
	idClipModel* clipModel = body->GetClipModel();
	if( clipModel == NULL )
	{
		return false;
	}

	int idx = SJ_AcquireLightRecord( body, owner->entityNumber );
	if( idx < 0 )
	{
		body->PutToRest();
		return false;
	}
	sjLightPool[idx].lastTouchedFrame = gameLocal.GetFrameNum();

	const int clipMask = body->GetClipMask();
	if( body->IsAtRest() )
	{
		if( SJ_SupportInvalidOrMoved( sjLightPool[idx], clipMask ) )
		{
			sjLightPool[idx].bounces = 0;
			sjLightPool[idx].supportEntity = -1;
			sjLightPool[idx].supportSpawnId = 0;
			sjLightPool[idx].supportOrigin.Zero();
			sjLightPool[idx].supportAxis.Identity();
			body->Activate();
		}
		else
		{
			return false;
		}
	}
	else if( sjLightPool[idx].supportEntity >= 0 )
	{
		sjLightPool[idx].bounces = 0;
		sjLightPool[idx].supportEntity = -1;
		sjLightPool[idx].supportSpawnId = 0;
		sjLightPool[idx].supportOrigin.Zero();
		sjLightPool[idx].supportAxis.Identity();
	}

	// NP-12: Unlink moving light debris shards and clear solid contents so 4,096 shards
	// neither mutate gameLocal.clip every tick nor narrowphase-collide against each other (O(S^2)).
	if( clipModel->IsLinked() )
	{
		clipModel->Unlink();
	}
	if( clipModel->GetContents() != 0 )
	{
		clipModel->SetContents( 0 );
	}

	const float dt = MS2SEC( timeStepMSec );
	if( dt <= 0.0f )
	{
		return false;
	}

	const idVec3 pos = body->GetOrigin();
	const idMat3 axis = body->GetAxis();
	const idVec3 vel = body->GetLinearVelocity();
	idVec3 angVel = body->GetAngularVelocity();
	const idVec3 grav = body->GetGravity();

	// Exact gravity integration with 0 air damping.
	const idVec3 endPos = pos + vel * dt + grav * ( 0.5f * dt * dt );
	idVec3 nextVel = vel + grav * dt;

	idMat3 nextAxis = axis;
	const float angSpeed = angVel.Length();
	if( angSpeed > 1.0e-4f )
	{
		const idRotation rot( vec3_origin, angVel / angSpeed, RAD2DEG( angSpeed * dt ) );
		nextAxis = axis * rot.ToMat3();
		nextAxis.OrthoNormalizeSelf();
	}

	// Single idClip::Translation sweep per tick.
	const idEntity* passEntity = ( owner->entityNumber == ENTITYNUM_WORLD ) ? NULL : owner;
	trace_t tr;
	gameLocal.clip.Translation( tr, pos, endPos, clipModel, axis, clipMask, passEntity );

	if( tr.fraction >= 1.0f )
	{
		body->SetOriginAndAxisNoLink( endPos, nextAxis );
		body->SetLinearVelocity( nextVel );
		body->SetWorldAngularVelocity( angVel );
		if( SJ_IsOutsideWorldBounds( clipModel, endPos, nextAxis ) )
		{
			body->PutToRest();
		}
		return true;
	}

	const float hitDt = dt * tr.fraction;
	const idVec3 hitVel = vel + grav * hitDt;
	const idVec3& normal = tr.c.normal;

	if( callCollide )
	{
		if( owner->Collide( tr, hitVel ) )
		{
			return true;
		}
		// Re-lookup record after Collide(): callbacks may release this record or reallocate sjLightPool.
		idx = SJ_FindLightRecord( body );
		if( idx < 0 || owner->IsHidden() || body->GetClipModel() == NULL )
		{
			return true;
		}
	}

	sjLightRecord_t& rec = sjLightPool[idx];
	if( rec.bounces == 0 )
	{
		const float vn = hitVel * normal;
		idVec3 reflected = hitVel;
		if( vn < 0.0f )
		{
			reflected -= ( 1.0f + SJ_LIGHT_FIRST_BOUNCE_E ) * vn * normal;
		}
		angVel *= 0.5f;
		rec.bounces = 1;
		body->SetOriginAndAxisNoLink( tr.endpos, nextAxis );
		body->SetLinearVelocity( reflected );
		body->SetWorldAngularVelocity( angVel );
		if( SJ_IsOutsideWorldBounds( clipModel, tr.endpos, nextAxis ) )
		{
			body->PutToRest();
		}
		return true;
	}

	// Second or subsequent contact: rest dead on <= 45 deg slopes relative to gravity, slide down steeper walls without sticking.
	const float floorDot = ( grav.LengthSqr() > 1.0e-4f ) ? -( normal * body->GetGravityNormal() ) : -1.0f;
	if( floorDot >= SJ_LIGHT_FLOOR_MIN_Z )
	{
		body->SetOriginAndAxisNoLink( tr.endpos, axis );
		body->SetLinearVelocity( vec3_zero );
		body->SetWorldAngularVelocity( vec3_zero );
		body->PutToRest();

		rec.supportEntity = tr.c.entityNum;
		if( rec.supportEntity >= 0 && rec.supportEntity < ENTITYNUM_WORLD && gameLocal.entities[rec.supportEntity] != NULL )
		{
			const idEntity* sup = gameLocal.entities[rec.supportEntity];
			rec.supportSpawnId = unsigned( gameLocal.GetSpawnId( sup ) );
			rec.supportOrigin = sup->GetPhysics() ? sup->GetPhysics()->GetOrigin() : vec3_zero;
			rec.supportAxis = sup->GetPhysics() ? sup->GetPhysics()->GetAxis() : mat3_identity;
			if( owner->IsType( idDebris::Type ) )
			{
				owner->BecomeActive( TH_THINK );
			}
		}
		else
		{
			if( rec.supportEntity >= 0 && rec.supportEntity < ENTITYNUM_WORLD )
			{
				rec.supportEntity = -1;
			}
			rec.supportSpawnId = 0;
			rec.supportOrigin.Zero();
			rec.supportAxis.Identity();
		}
		return true;
	}

	// Steep wall (floorDot < cos(45)): slide down without sticking.
	idVec3 slideVel = hitVel - ( hitVel * normal ) * normal;
	const float remDt = dt * ( 1.0f - tr.fraction );
	if( remDt > 0.0f )
	{
		idVec3 remGrav = grav * remDt;
		remGrav -= ( remGrav * normal ) * normal;
		slideVel += remGrav;
	}
	angVel *= 0.5f;
	body->SetOriginAndAxisNoLink( tr.endpos, axis );
	body->SetLinearVelocity( slideVel );
	body->SetWorldAngularVelocity( angVel );
	if( SJ_IsOutsideWorldBounds( clipModel, tr.endpos, axis ) )
	{
		body->PutToRest();
	}
	return true;
}
