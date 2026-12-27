#include "precompiled.h"
#pragma hdrstop

#include "../Game_local.h"
#include "Physics_SJWorld.h"
#include "Physics_SJProjectile.h"
#include "Physics_WeaponImpulse.h"

static idCVar sj_projectiles( "sj_projectiles", "1", CVAR_GAME | CVAR_BOOL,
	"use exact-arc per-surface multi-bounce idClip physics for bouncing projectiles when sunkJolt is active" );

bool SJ_ProjectileActive()
{
	return SJ_RigidBackendActive() && sj_projectiles.GetBool();
}

bool SJ_ShouldUseBouncingProjectile( const idProjectile* proj, const idPhysics_RigidBody* body )
{
	if( !SJ_ProjectileActive() || proj == NULL || body == NULL )
	{
		return false;
	}
	if( proj->GetBindMaster() != NULL || proj->GetNextTeamEntity() != NULL || proj->IsGrabbed() || body->IsAtRest() ||
		body->GetClipModel() == NULL || body->HasExternalForce() )
	{
		return false;
	}
	return proj->spawnArgs.GetFloat( "bounce", "0" ) > 0.0f &&
		( !proj->spawnArgs.GetBool( "detonate_on_world" ) || !proj->spawnArgs.GetBool( "detonate_on_actor" ) );
}

bool SJ_StepBouncingProjectile( idProjectile* proj, idPhysics_RigidBody* body, int timeStepMSec )
{
	if( proj == NULL || body == NULL || timeStepMSec <= 0 || body->IsAtRest() )
	{
		return false;
	}
	idClipModel* clipModel = body->GetClipModel();
	if( clipModel == NULL )
	{
		return false;
	}

	float remaining = MS2SEC( timeStepMSec );
	if( remaining <= 0.0f )
	{
		return false;
	}

	idVec3 pos = body->GetOrigin();
	idMat3 axis = body->GetAxis();
	idVec3 vel = body->GetLinearVelocity();
	idVec3 angVel = body->GetAngularVelocity();
	const idVec3 grav = body->GetGravity();
	const int clipMask = body->GetClipMask();

	static const int MAX_BOUNCES_PER_TICK = 10;
	int zeroFractionStreak = 0;

	for( int bounce = 0; bounce < MAX_BOUNCES_PER_TICK && remaining > 1.0e-5f; ++bounce )
	{
		// Exact quadratic ballistic arc with 0 air damping.
		const idVec3 endPos = pos + vel * remaining + grav * ( 0.5f * remaining * remaining );

		trace_t tr;
		gameLocal.clip.Translation( tr, pos, endPos, clipModel, axis, clipMask, proj );

		const float stepDt = remaining * tr.fraction;
		const float angSpeed = angVel.Length();
		if( angSpeed > 1.0e-4f && stepDt > 0.0f )
		{
			const idRotation rot( vec3_origin, angVel / angSpeed, RAD2DEG( angSpeed * stepDt ) );
			axis = axis * rot.ToMat3();
			axis.OrthoNormalizeSelf();
		}

		if( tr.fraction >= 1.0f )
		{
			pos = endPos;
			vel += grav * remaining;
			remaining = 0.0f;
			break;
		}

		pos = tr.endpos;
		const idVec3 hitVel = vel + grav * stepDt;
		remaining -= stepDt;

		idEntityPtr<idEntity> hitEntPtr;
		if( tr.c.entityNum >= 0 && tr.c.entityNum < MAX_GENTITIES )
		{
			hitEntPtr = gameLocal.entities[tr.c.entityNum];
		}

		// Notify projectile of impact; true means exploded, fizzled, or removed.
		if( proj->Collide( tr, hitVel ) )
		{
			if( !common->IsClient() && !proj->ShouldSuppressCollisionImpulse() )
			{
				idEntity* hitEnt = hitEntPtr.GetEntity();
				if( hitEnt != NULL && hitEnt != gameLocal.world )
				{
					SJ_ApplyKineticProjectileImpulse( hitEnt, proj, tr.c.id, tr.c.point, body->GetMass() * hitVel );
				}
			}
			return true;
		}

		// Per-surface restitution & tangential friction table.
		float e = 0.9f;
		float friction = 0.1f;
		bool softSurface = false;
		if( tr.c.material != NULL )
		{
			const surfTypes_t st = tr.c.material->GetSurfaceType();
			const char* matName = tr.c.material->GetName();
			if( st == SURFTYPE_CARPET || st == SURFTYPE_FLESH )
			{
				e = 0.15f;
				friction = 0.8f;
				softSurface = true;
			}
			else if( st == SURFTYPE_STONE || st == SURFTYPE_RICOCHET ||
				( matName != NULL && idStr::FindText( matName, "concrete", false ) >= 0 ) )
			{
				e = 0.6f;
				friction = 0.25f;
			}
		}

		const idVec3& normal = tr.c.normal;
		const float vn = hitVel * normal;
		const idVec3 vNormal = ( vn < 0.0f ) ? ( -e * vn ) * normal : vn * normal;
		idVec3 vTangent = hitVel - vn * normal;
		vTangent *= ( 1.0f - friction );
		vel = vNormal + vTangent;
		angVel *= ( 1.0f - 0.5f * friction );

		if( !common->IsClient() && !proj->ShouldSuppressCollisionImpulse() )
		{
			idEntity* hitEnt = hitEntPtr.GetEntity();
			if( hitEnt != NULL && hitEnt != gameLocal.world )
			{
				SJ_ApplyKineticProjectileImpulse( hitEnt, proj, tr.c.id, tr.c.point, -body->GetMass() * ( vel - hitVel ) );
			}
		}

		const float postSpeed = vel.Length();
		const float floorDot = ( grav.LengthSqr() > 1.0e-4f ) ? -( normal * body->GetGravityNormal() ) : -1.0f;
		if( softSurface && postSpeed < 30.0f && floorDot >= 0.7f )
		{
			body->SetOriginAndAxis( pos, axis );
			body->SetLinearVelocity( ( grav.LengthSqr() > 1.0e-4f ) ? grav : -normal );
			body->SetWorldAngularVelocity( vec3_zero );
			body->EvaluateContacts();
			body->PutToRest();
			return true;
		}
		if( floorDot >= 0.7f && postSpeed < 15.0f && idMath::Fabs( vn ) < 25.0f )
		{
			body->SetOriginAndAxis( pos, axis );
			body->SetLinearVelocity( ( grav.LengthSqr() > 1.0e-4f ) ? grav : -normal );
			body->SetWorldAngularVelocity( vec3_zero );
			body->EvaluateContacts();
			body->PutToRest();
			return true;
		}

		if( tr.fraction <= 1.0e-5f )
		{
			if( ++zeroFractionStreak >= 2 )
			{
				break;
			}
		}
		else
		{
			zeroFractionStreak = 0;
		}
	}

	body->SetOriginAndAxis( pos, axis );
	body->SetLinearVelocity( vel );
	body->SetWorldAngularVelocity( angVel );
	if( !gameLocal.clip.GetWorldBounds().IntersectsBounds( body->GetAbsBounds() ) )
	{
		body->PutToRest();
	}
	return true;
}
