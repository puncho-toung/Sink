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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "Game_local.h"
#include "physics/Physics_SJWorld.h"
#include "physics/Physics_SJLight.h"
#include "physics/Physics_SJProjectile.h"
#include "physics/Physics_WeaponImpulse.h"

/*
===============================================================================

	idProjectile

===============================================================================
*/


idCVar g_projectileDebug( "g_projectileDebug", "0", CVAR_BOOL, "Debug projectiles" );


// This is used in MP to simulate frames to catchup a projectile's state. Similiar to how players work much lighter weight.

// This is used in MP to simulate frames to catchup a projectile's state. Similiar to how players work much lighter weight.
idCVar g_projectileCatchUp( "g_projectileCatchUp", "0", CVAR_GAME | CVAR_BOOL, "server projectile catch-up; actors are never rewound" );
int idProjectile::simulationDropped;

struct sjProjFluidTrack_t
{
	idVec3 org;
	int spawnId;
	bool valid;
};

static sjProjFluidTrack_t s_projFluidTrack[MAX_GENTITIES];

void SJ_ResetProjectileFluidCache()
{
	for( int i = 0; i < MAX_GENTITIES; ++i )
	{
		s_projFluidTrack[i].org.Zero();
		s_projFluidTrack[i].spawnId = -1;
		s_projFluidTrack[i].valid = false;
	}
}

static ID_INLINE void SJ_SeedProjFluidTrack( const idEntity* ent, const idVec3& org )
{
	if( ent != NULL && ent->entityNumber >= 0 && ent->entityNumber < MAX_GENTITIES )
	{
		sjProjFluidTrack_t& tr = s_projFluidTrack[ent->entityNumber];
		tr.org = org;
		tr.spawnId = gameLocal.GetSpawnId( ent );
		tr.valid = true;
	}
}

static ID_INLINE idVec3 SJ_GetProjFluidPrevOrg( const idEntity* ent, const idVec3& fallback )
{
	if( ent != NULL && ent->entityNumber >= 0 && ent->entityNumber < MAX_GENTITIES )
	{
		const sjProjFluidTrack_t& tr = s_projFluidTrack[ent->entityNumber];
		if( tr.valid && tr.spawnId == gameLocal.GetSpawnId( ent ) )
		{
			return tr.org;
		}
	}
	return fallback;
}

static bool SJ_AttenuateHitscanSegment( float& damagePower, float& accumNormDist, const idVec3& segStart, const idVec3& segEnd, idVec3& outStopPt )
{
	outStopPt = segEnd;
	if( ( segEnd - segStart ).LengthSqr() <= 1.0e-4f )
	{
		return false;
	}
	bool fluidStopped = false;
	idVec3 splashPos = vec3_origin;
	sjFluidElement_t splashElem = SJ_ELEM_NONE;
	const float segRemScale = SJ_FluidRayAttenuateHitscan( segStart, segEnd, outStopPt, fluidStopped, &splashPos, &splashElem );
	if( splashElem != SJ_ELEM_NONE && gameRenderWorld != NULL )
	{
		gameRenderWorld->AddFieldEvent( FIELD_EVENT_WAKE, splashPos, 24.0f, 18.0f );
	}
	const float prevNorm = idMath::ClampFloat( 0.0f, 1.0f, accumNormDist );
	const float segNorm = Max( 0.0f, 1.0f - segRemScale );
	const float nextNorm = prevNorm + segNorm;
	if( fluidStopped || nextNorm >= 0.99f )
	{
		if( !fluidStopped && segNorm > 1e-4f && prevNorm > 0.0f )
		{
			const float frac = idMath::ClampFloat( 0.0f, 1.0f, ( 1.0f - prevNorm ) / segNorm );
			const idVec3 entryPt = ( splashElem != SJ_ELEM_NONE ) ? splashPos : segStart;
			outStopPt = entryPt + ( segEnd - entryPt ) * frac;
		}
		accumNormDist = 1.0f;
		damagePower = 0.0f;
		return true;
	}
	accumNormDist = nextNorm;
	const float prevRem = Max( 0.01f, 1.0f - prevNorm );
	damagePower *= Max( 0.0f, ( 1.0f - nextNorm ) / prevRem );
	return false;
}

static bool SJ_IsBulletOrHitscanProjectile( const idProjectile* proj )
{
	if( proj == NULL )
	{
		return false;
	}
	if( proj->spawnArgs.GetBool( "net_instanthit" ) )
	{
		return true;
	}
	const char* defName = proj->GetEntityDefName();
	const char* dmgName = proj->spawnArgs.GetString( "def_damage" );
	return ( defName != NULL && idStr::FindText( defName, "bullet", false ) >= 0 ) ||
		   ( dmgName != NULL && idStr::FindText( dmgName, "bullet", false ) >= 0 );
}

static int SJ_ClassifyProjectileFluidStimulus( const idProjectile* proj )
{
	if( proj == NULL )
	{
		return SJ_STIM_NONE;
	}
	const char* stimArg = proj->spawnArgs.GetString( "fluid_stimulus", "" );
	if( stimArg != NULL && stimArg[0] != '\0' )
	{
		if( idStr::Icmp( stimArg, "cryo" ) == 0 || idStr::Icmp( stimArg, "freeze" ) == 0 )
		{
			return SJ_STIM_CRYO;
		}
		if( idStr::Icmp( stimArg, "fire" ) == 0 )
		{
			return SJ_STIM_FIRE;
		}
		if( idStr::Icmp( stimArg, "electric" ) == 0 || idStr::Icmp( stimArg, "spark" ) == 0 )
		{
			return SJ_STIM_SPARK_ELECTRIC;
		}
		if( idStr::Icmp( stimArg, "douse" ) == 0 || idStr::Icmp( stimArg, "water" ) == 0 )
		{
			return SJ_STIM_WATER_DOUSE;
		}
	}
	const char* defName = proj->GetEntityDefName();
	const char* dmgName = proj->spawnArgs.GetString( "def_damage" );
	auto hasAny = [&]( const char* kw ) -> bool
	{
		return ( defName != NULL && idStr::FindText( defName, kw, false ) >= 0 ) ||
			   ( dmgName != NULL && idStr::FindText( dmgName, kw, false ) >= 0 );
	};
	if( hasAny( "cryo" ) || hasAny( "freeze" ) || hasAny( "ice" ) )
	{
		return SJ_STIM_CRYO;
	}
	if( hasAny( "plasma" ) || hasAny( "bfg" ) || hasAny( "electric" ) )
	{
		return SJ_STIM_SPARK_ELECTRIC;
	}
	if( hasAny( "fireball" ) || hasAny( "rocket" ) || hasAny( "grenade" ) ||
		hasAny( "burn" ) || hasAny( "incendiary" ) || hasAny( "flame" ) )
	{
		return SJ_STIM_FIRE;
	}
	return SJ_STIM_NONE;
}

void idProjectile::ClearSimulationQueue()
{
	projectilesToSimulate.Zero();
	simulationDropped = 0;
}

idArray< idProjectile::simulatedProjectile_t, idProjectile::MAX_SIMULATED_PROJECTILES >	idProjectile::projectilesToSimulate;

static const int BFG_DAMAGE_FREQUENCY			= 333;
static const float BOUNCE_SOUND_MIN_VELOCITY	= 200.0f;
static const float BOUNCE_SOUND_MAX_VELOCITY	= 400.0f;

const idEventDef EV_Explode( "<explode>", NULL );
const idEventDef EV_Fizzle( "<fizzle>", NULL );
const idEventDef EV_RadiusDamage( "<radiusdmg>", "e" );
const idEventDef EV_GetProjectileState( "getProjectileState", NULL, 'd' );

const idEventDef EV_CreateProjectile( "projectileCreateProjectile", "evv" );
const idEventDef EV_LaunchProjectile( "projectileLaunchProjectile", "vvv" );
const idEventDef EV_SetGravity( "setGravity", "f" );

CLASS_DECLARATION( idEntity, idProjectile )
EVENT( EV_Explode,				idProjectile::Event_Explode )
EVENT( EV_Fizzle,				idProjectile::Event_Fizzle )
EVENT( EV_Touch,				idProjectile::Event_Touch )
EVENT( EV_RadiusDamage,			idProjectile::Event_RadiusDamage )
EVENT( EV_GetProjectileState,	idProjectile::Event_GetProjectileState )
EVENT( EV_CreateProjectile,		idProjectile::Event_CreateProjectile )
EVENT( EV_LaunchProjectile,		idProjectile::Event_LaunchProjectile )
EVENT( EV_SetGravity,			idProjectile::Event_SetGravity )
END_CLASS

/*
================
idProjectile::idProjectile
================
*/
idProjectile::idProjectile() :
	launchOrigin( 0.0f ),
	launchAxis( mat3_identity )
{
	owner				= NULL;
	lightDefHandle		= -1;
	shadowBudgetGranted	= false;
	thrust				= 0.0f;
	thrust_end			= 0;
	smokeFly			= NULL;
	smokeFlyTime		= 0;
	state				= SPAWNED;
	lightOffset			= vec3_zero;
	lightStartTime		= 0;
	lightEndTime		= 0;
	lightColor			= vec3_zero;
	damagePower			= 1.0f;
	fluidNormDist		= 0.0f;
	sjIsBulletOrHitscan	= false;
	sjFluidStimulus		= SJ_STIM_NONE;
	launchedFromGrabber = false;
	suppressCollisionImpulse = false;
	mTouchTriggers		= false;
	mNoExplodeDisappear = false;
	memset( &projectileFlags, 0, sizeof( projectileFlags ) );
	memset( &renderLight, 0, sizeof( renderLight ) );

	// note: for net_instanthit projectiles, we will force this back to false at spawn time
	fl.networkSync		= true;
}

/*
================
idProjectile::Spawn
================
*/
void idProjectile::Spawn()
{
	physicsObj.SetSelf( this );
	physicsObj.SetClipModel( new( TAG_PHYSICS_CLIP_ENTITY ) idClipModel( GetPhysics()->GetClipModel() ), 1.0f );
	physicsObj.SetContents( 0 );
	physicsObj.SetClipMask( 0 );
	physicsObj.PutToRest();
	SetPhysics( &physicsObj );
	mNoExplodeDisappear = spawnArgs.GetBool( "no_explode_disappear", mNoExplodeDisappear );
	mTouchTriggers = spawnArgs.GetBool( "touch_triggers", mTouchTriggers );
	sjIsBulletOrHitscan = SJ_IsBulletOrHitscanProjectile( this );
	sjFluidStimulus = SJ_ClassifyProjectileFluidStimulus( this );
	renderEntity.entityFlags |= RE_FLAG_PROJECTILE;
}

/*
================
idProjectile::Save
================
*/
void idProjectile::Save( idSaveGame* savefile ) const
{

	owner.Save( savefile );

	projectileFlags_s flags = projectileFlags;
	LittleBitField( &flags, sizeof( flags ) );
	savefile->Write( &flags, sizeof( flags ) );

	savefile->WriteFloat( thrust );
	savefile->WriteInt( thrust_end );

	savefile->WriteRenderLight( renderLight );
	savefile->WriteRenderHandle( ( int )lightDefHandle, "idProjectile::lightDefHandle" );	//puncho - saves (P1-m10b)
	savefile->WriteVec3( lightOffset );
	savefile->WriteInt( lightStartTime );
	savefile->WriteInt( lightEndTime );
	savefile->WriteVec3( lightColor );

	savefile->WriteParticle( smokeFly );
	savefile->WriteInt( smokeFlyTime );

	savefile->WriteInt( originalTimeGroup );

	savefile->WriteInt( ( int )state );

	savefile->WriteFloat( damagePower );
	savefile->WriteFloat( fluidNormDist );

	savefile->WriteStaticObject( physicsObj );
	savefile->WriteStaticObject( thruster );
}

static float Projectile_GetLightScale( const idDict& spawnArgs )
{
	return Max( 0.0f, g_projectileLightScale.GetFloat() ) * Max( 0.0f, spawnArgs.GetFloat( "light_intensity_scale", "1.0" ) );
}

/*
================
Projectile_EnforceMinEmitterRadius

Clamps light-emitting projectile and explosion radii up to g_projectileMinLightRadius
(default 128u) when g_dynamicEmitterLights is enabled.
================
*/
static void Projectile_EnforceMinEmitterRadius( renderLight_t& rl )
{
	if( !g_dynamicEmitterLights.GetBool() || !rl.emitter.enabled )
	{
		rl.dynamicShadowFlags = RL_DYNSHADOW_TRANSIENT;
		return;
	}
	rl.dynamicShadowFlags = RL_DYNSHADOW_LOD256 | RL_DYNSHADOW_FAST_PCF | RL_DYNSHADOW_TRANSIENT;
	const float maxAxis = Max( rl.lightRadius[0], Max( rl.lightRadius[1], rl.lightRadius[2] ) );
	if( !( maxAxis > 0.0f ) )
	{
		return;
	}
	const float minR = Max( g_projectileMinLightRadius.GetFloat(), 0.0f );
	if( maxAxis < minR )
	{
		rl.lightRadius *= ( minR / maxAxis );
	}
}

struct projectileFallbackLight_t
{
	const char*	defName;
	float		flightRadius;
	idVec3		flightColor;
	idVec3		flightOffset;
	float		explodeRadius;
	idVec3		explodeColor;
	float		explodeFadeSec;
};

static const projectileFallbackLight_t* Projectile_FindFallbackLight( const char* defName )
{
	if( defName == NULL || defName[0] == '\0' )
	{
		return NULL;
	}
	static const projectileFallbackLight_t table[] =
	{
		{ "projectile_plasmablast",     160.0f, idVec3( 0.22f, 0.76f, 1.00f ), idVec3( -8.0f, 0.0f, 0.0f ), 192.0f, idVec3( 0.30f, 0.90f, 1.15f ), 0.25f },
		{ "projectile_plasmablast_mp",  160.0f, idVec3( 0.22f, 0.76f, 1.00f ), idVec3( -8.0f, 0.0f, 0.0f ), 192.0f, idVec3( 0.30f, 0.90f, 1.15f ), 0.25f },
		{ "projectile_plasmatracer",    160.0f, idVec3( 0.22f, 0.76f, 1.00f ), idVec3( -8.0f, 0.0f, 0.0f ), 192.0f, idVec3( 0.30f, 0.90f, 1.15f ), 0.25f },
		{ "projectile_plasma",            0.0f, idVec3( 0.00f, 0.00f, 0.00f ), idVec3(  0.0f, 0.0f, 0.0f ), 192.0f, idVec3( 0.55f, 0.80f, 0.70f ), 0.25f },
		{ "projectile_mancubus_rocket", 200.0f, idVec3( 1.00f, 0.55f, 0.12f ), idVec3( -8.0f, 0.0f, 0.0f ), 280.0f, idVec3( 1.80f, 0.95f, 0.25f ), 0.40f },
		{ "projectile_fireball_invul",  200.0f, idVec3( 0.15f, 0.65f, 0.95f ), idVec3(  0.0f, 0.0f, 0.0f ), 320.0f, idVec3( 0.25f, 0.80f, 1.20f ), 0.80f },
		{ "projectile_guardian_smash",  200.0f, idVec3( 0.95f, 0.70f, 0.10f ), idVec3(  0.0f, 0.0f, 0.0f ), 320.0f, idVec3( 2.40f, 1.90f, 0.35f ), 0.80f },
		{ "projectile_guardian2_smash", 200.0f, idVec3( 0.95f, 0.70f, 0.10f ), idVec3(  0.0f, 0.0f, 0.0f ), 320.0f, idVec3( 2.40f, 1.90f, 0.35f ), 0.80f },
	};
	for( size_t i = 0; i < sizeof( table ) / sizeof( table[0] ); i++ )
	{
		if( idStr::Icmp( defName, table[i].defName ) == 0 )
		{
			return &table[i];
		}
	}
	return NULL;
}

static void Projectile_ConfigureFallbackOmniLight( renderLight_t& rl, float radius, const idVec3& color )
{
	rl.shader = NULL;
	rl.pointLight = true;
	rl.lightRadius.Set( radius, radius, radius );
#ifdef ID_PC
	rl.forceShadows = true;
#endif
	rl.shaderParms[SHADERPARM_RED] = color.x;
	rl.shaderParms[SHADERPARM_GREEN] = color.y;
	rl.shaderParms[SHADERPARM_BLUE] = color.z;
	rl.shaderParms[SHADERPARM_ALPHA] = 1.0f;
	Game_ConfigureDynamicOmniEmitter( rl );
	Projectile_EnforceMinEmitterRadius( rl );
}

/*
================
idProjectile::Restore
================
*/
void idProjectile::Restore( idRestoreGame* savefile )
{

	owner.Restore( savefile );

	savefile->Read( &projectileFlags, sizeof( projectileFlags ) );
	LittleBitField( &projectileFlags, sizeof( projectileFlags ) );

	savefile->ReadFloat( thrust );
	savefile->ReadInt( thrust_end );

	savefile->ReadRenderLight( renderLight );
	savefile->ReadRenderHandle( ( int& )lightDefHandle, "idProjectile::lightDefHandle" );	//puncho - saves (P1-m10b)
	savefile->ReadVec3( lightOffset );
	savefile->ReadInt( lightStartTime );
	savefile->ReadInt( lightEndTime );
	savefile->ReadVec3( lightColor );

	savefile->ReadParticle( smokeFly );
	savefile->ReadInt( smokeFlyTime );

	savefile->ReadInt( originalTimeGroup );

	savefile->ReadInt( ( int& )state );

	savefile->ReadFloat( damagePower );
	if( savefile->GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_SUNKJOLT_V5 )
	{
		savefile->ReadFloat( fluidNormDist );
	}
	else
	{
		fluidNormDist = 0.0f;
	}

	savefile->ReadStaticObject( physicsObj );
	RestorePhysics( &physicsObj );

	savefile->ReadStaticObject( thruster );
	thruster.SetPhysics( &physicsObj );

	if( smokeFly != NULL )
	{
		idVec3 dir;
		dir = physicsObj.GetLinearVelocity();
		dir.NormalizeFast();
		gameLocal.smokeParticles->EmitSmoke( smokeFly, gameLocal.time, gameLocal.random.RandomFloat(), GetPhysics()->GetOrigin(), GetPhysics()->GetAxis(), GetTimeGroup() /*_D3XP*/ );
	}

	renderEntity.entityFlags |= RE_FLAG_PROJECTILE;
	if( modelDefHandle != -1 )
	{
		gameRenderWorld->UpdateEntityDef( modelDefHandle, &renderEntity );
	}

	const bool hasLightRadius = ( renderLight.lightRadius[0] > 0.0f || renderLight.lightRadius[1] > 0.0f || renderLight.lightRadius[2] > 0.0f );
	shadowBudgetGranted = false;
	if( !g_dynamicEmitterLights.GetBool() && renderLight.shader == NULL )
	{
		lightDefHandle = -1;
		renderLight.lightRadius.Zero();
		lightEndTime = 0;
		if( ( state == EXPLODED || state == FIZZLED ) && smokeFlyTime == 0 )
		{
			BecomeInactive( TH_THINK );
		}
	}
	else
	{
		if( hasLightRadius )
		{
			if( lightEndTime == 0 && lightColor.LengthSqr() == 0.0f )
			{
				lightColor.Set( renderLight.shaderParms[SHADERPARM_RED], renderLight.shaderParms[SHADERPARM_GREEN], renderLight.shaderParms[SHADERPARM_BLUE] );
			}
			if( renderLight.emitter.enabled )
			{
				renderLight.noShadows = false;
			}
			Game_ConfigureDynamicOmniEmitter( renderLight );
			Projectile_EnforceMinEmitterRadius( renderLight );

			const float lightScale = Projectile_GetLightScale( spawnArgs );
			idVec3 effColor = lightColor;
			if( lightEndTime > 0 )
			{
				if( gameLocal.time < lightEndTime && lightEndTime > lightStartTime )
				{
					const float frac = idMath::ClampFloat( 0.0f, 1.0f, ( float )( gameLocal.time - lightStartTime ) / ( float )( lightEndTime - lightStartTime ) );
					effColor.Lerp( lightColor, vec3_zero, frac );
				}
				else
				{
					effColor.Zero();
				}
			}
			renderLight.shaderParms[SHADERPARM_RED] = effColor.x * lightScale;
			renderLight.shaderParms[SHADERPARM_GREEN] = effColor.y * lightScale;
			renderLight.shaderParms[SHADERPARM_BLUE] = effColor.z * lightScale;
		}
		if( lightDefHandle >= 0 )
		{
			lightDefHandle = gameRenderWorld->AddLightDef( &renderLight );
		}
	}

	sjIsBulletOrHitscan = SJ_IsBulletOrHitscanProjectile( this );
	sjFluidStimulus = SJ_ClassifyProjectileFluidStimulus( this );
	SJ_SeedProjFluidTrack( this, GetPhysics()->GetOrigin() );
}

/*
================
idProjectile::GetOwner
================
*/
idEntity* idProjectile::GetOwner() const
{
	return owner.GetEntity();
}

/*
================
idProjectile::Create
================
*/
void idProjectile::Create( idEntity* owner, const idVec3& start, const idVec3& dir )
{
	idDict		args;
	idStr		shaderName;
	idVec3		light_color;
	idVec3		light_offset;
	idVec3		tmp;
	idMat3		axis;

	Unbind();

	// align z-axis of model with the direction
	idVec3 safeDir = dir;
	if( safeDir.Normalize() < 1e-4f )
	{
		safeDir.Set( 1.0f, 0.0f, 0.0f );
	}
	axis = safeDir.ToMat3();
	tmp = axis[2];
	axis[2] = axis[0];
	axis[0] = -tmp;

	physicsObj.SetOrigin( start );
	physicsObj.SetAxis( axis );

	physicsObj.GetClipModel()->SetOwner( owner );

	this->owner = owner;

	FreeLightDef();
	memset( &renderLight, 0, sizeof( renderLight ) );
	lightColor.Zero();
	const float lightScale = Projectile_GetLightScale( spawnArgs );
	shaderName = spawnArgs.GetString( "mtr_light_shader" );
	bool usedFallbackFlightLight = false;
	const projectileFallbackLight_t* fbFlight = NULL;
	if( *( const char* )shaderName )
	{
		renderLight.shader = declManager->FindMaterial( shaderName, false );
		renderLight.pointLight = true;
		renderLight.lightRadius[0] =
			renderLight.lightRadius[1] =
				renderLight.lightRadius[2] = spawnArgs.GetFloat( "light_radius" );
#ifdef ID_PC
		renderLight.lightRadius *= 1.5f;
		renderLight.forceShadows = true;
#endif
		spawnArgs.GetVector( "light_color", "1 1 1", light_color );
		lightColor = light_color;
		renderLight.shaderParms[0] = lightColor.x * lightScale;
		renderLight.shaderParms[1] = lightColor.y * lightScale;
		renderLight.shaderParms[2] = lightColor.z * lightScale;
		renderLight.shaderParms[3] = 1.0f;
		Game_ConfigureDynamicOmniEmitter( renderLight );
		Projectile_EnforceMinEmitterRadius( renderLight );
	}
	else if( g_dynamicEmitterLights.GetBool() )
	{
		const float defRadius = spawnArgs.GetFloat( "light_radius" );
		spawnArgs.GetVector( "light_color", "0 0 0", light_color );
		if( defRadius > 0.0f && ( light_color.x > 0.0f || light_color.y > 0.0f || light_color.z > 0.0f ) )
		{
			float flightRadius = defRadius;
#ifdef ID_PC
			flightRadius *= 1.5f;
#endif
			lightColor = light_color;
			Projectile_ConfigureFallbackOmniLight( renderLight, flightRadius, lightColor * lightScale );
		}
		else
		{
			fbFlight = Projectile_FindFallbackLight( GetEntityDefName() );
			if( fbFlight != NULL && fbFlight->flightRadius > 0.0f )
			{
				lightColor = fbFlight->flightColor;
				Projectile_ConfigureFallbackOmniLight( renderLight, fbFlight->flightRadius, lightColor * lightScale );
				usedFallbackFlightLight = true;
			}
		}
	}

	spawnArgs.GetVector( "light_offset", "0 0 0", lightOffset );
	if( usedFallbackFlightLight && !spawnArgs.FindKey( "light_offset" ) )
	{
		lightOffset = fbFlight->flightOffset;
	}

	lightStartTime = 0;
	lightEndTime = 0;
	smokeFlyTime = 0;

	damagePower = 1.0f;

	if( spawnArgs.GetBool( "reset_time_offset", "0" ) )
	{
		renderEntity.shaderParms[ SHADERPARM_TIMEOFFSET ] = -MS2SEC( gameLocal.time );
	}

	renderEntity.entityFlags |= RE_FLAG_PROJECTILE;
	UpdateVisuals();

	state = CREATED;
}

/*
=================
idProjectile::~idProjectile
=================
*/
idProjectile::~idProjectile()
{
	for( int i = 0; i < MAX_SIMULATED_PROJECTILES; i++ )
	{
		if( projectilesToSimulate[i].projectile == this )
		{
			projectilesToSimulate[i].projectile = NULL;
			projectilesToSimulate[i].startTime = 0;
		}
	}

	StopSound( SND_CHANNEL_ANY, false );
	FreeLightDef();
}

/*
=================
idProjectile::FreeLightDef
=================
*/
void idProjectile::FreeLightDef()
{
	if( lightDefHandle != -1 )
	{
		gameRenderWorld->FreeLightDef( lightDefHandle );
		lightDefHandle = -1;
	}
	shadowBudgetGranted = false;
}

/*
=================
idProjectile::Launch
=================
*/
void idProjectile::Launch( const idVec3& start, const idVec3& dir, const idVec3& pushVelocity, const float timeSinceFire, const float launchPower, const float dmgPower )
{
	float			fuse;
	float			startthrust;
	float			endthrust;
	idVec3			velocity;
	idAngles		angular_velocity;
	float			linear_friction;
	float			angular_friction;
	float			contact_friction;
	float			bounce;
	float			mass;
	float			speed;
	float			gravity;
	idVec3			gravVec;
	idVec3			tmp;
	idMat3			axis;
	int				thrust_start;
	int				contents;
	int				clipMask;

	// allow characters to throw projectiles during cinematics, but not the player
	if( owner.GetEntity() && !owner.GetEntity()->IsType( idPlayer::Type ) )
	{
		SetCinematic( owner.GetEntity()->IsCinematic() );	//puncho - P2b.2.1a
	}
	else
	{
		SetCinematic( false );	//puncho - P2b.2.1a
	}

	thrust				= spawnArgs.GetFloat( "thrust" );
	startthrust			= spawnArgs.GetFloat( "thrust_start" );
	endthrust			= spawnArgs.GetFloat( "thrust_end" );

	spawnArgs.GetVector( "velocity", "0 0 0", velocity );

	speed = velocity.Length() * launchPower;

	damagePower = dmgPower;
	fluidNormDist = 0.0f;

	spawnArgs.GetAngles( "angular_velocity", "0 0 0", angular_velocity );

	linear_friction		= spawnArgs.GetFloat( "linear_friction" );
	angular_friction	= spawnArgs.GetFloat( "angular_friction" );
	contact_friction	= spawnArgs.GetFloat( "contact_friction" );
	bounce				= spawnArgs.GetFloat( "bounce" );
	mass				= spawnArgs.GetFloat( "mass" );
	gravity				= spawnArgs.GetFloat( "gravity" );
	fuse				= spawnArgs.GetFloat( "fuse" );

	projectileFlags.detonate_on_world	= spawnArgs.GetBool( "detonate_on_world" );
	projectileFlags.detonate_on_actor	= spawnArgs.GetBool( "detonate_on_actor" );
	projectileFlags.randomShaderSpin	= spawnArgs.GetBool( "random_shader_spin" );

	if( mass <= 0 )
	{
		gameLocal.Error( "Invalid mass on '%s'\n", GetEntityDefName() );
	}

	thrust *= mass;
	thrust_start = SEC2MS( startthrust ) + gameLocal.time;
	thrust_end = SEC2MS( endthrust ) + gameLocal.time;

	lightStartTime = 0;
	lightEndTime = 0;

	if( health )
	{
		fl.takedamage = true;
	}

	gravVec = gameLocal.GetGravity();
	gravVec.NormalizeFast();

	Unbind();

	// align z-axis of model with the direction
	idVec3 safeDir = dir;
	if( safeDir.Normalize() < 1e-4f )
	{
		safeDir.Set( 1.0f, 0.0f, 0.0f );
	}
	axis = safeDir.ToMat3();
	tmp = axis[2];
	axis[2] = axis[0];
	axis[0] = -tmp;

	contents = 0;
	clipMask = MASK_SHOT_RENDERMODEL;
	if( spawnArgs.GetBool( "detonate_on_trigger" ) )
	{
		contents |= CONTENTS_TRIGGER;
	}
	if( !spawnArgs.GetBool( "no_contents" ) )
	{
		contents |= CONTENTS_PROJECTILE;
		clipMask |= CONTENTS_PROJECTILE;
	}

	if( !idStr::Cmp( this->GetEntityDefName(), "projectile_helltime_killer" ) )
	{
		contents = CONTENTS_MOVEABLECLIP;
		clipMask = CONTENTS_MOVEABLECLIP;
		fuse = 10.0f;
	}

	// don't do tracers on client, we don't know origin and direction
	if( spawnArgs.GetBool( "tracers" ) && gameLocal.random.RandomFloat() > 0.5f )
	{
		SetModel( spawnArgs.GetString( "model_tracer" ) );
		projectileFlags.isTracer = true;
	}

	physicsObj.SetMass( mass );
	physicsObj.SetFriction( linear_friction, angular_friction, contact_friction );
	if( contact_friction == 0.0f )
	{
		physicsObj.NoContact();
	}
	physicsObj.SetBouncyness( bounce );
	physicsObj.SetGravity( gravVec * gravity );
	physicsObj.SetContents( contents );
	physicsObj.SetClipMask( clipMask );
	physicsObj.SetLinearVelocity( axis[ 2 ] * speed + pushVelocity );
	physicsObj.SetAngularVelocity( angular_velocity.ToAngularVelocity() * axis );
	physicsObj.SetOrigin( start );
	physicsObj.SetAxis( axis );

	launchOrigin = start;
	launchAxis = axis;
	sjIsBulletOrHitscan = SJ_IsBulletOrHitscanProjectile( this );
	sjFluidStimulus = SJ_ClassifyProjectileFluidStimulus( this );
	SJ_SeedProjFluidTrack( this, start );

	thruster.SetPosition( &physicsObj, 0, idVec3( GetPhysics()->GetBounds()[ 0 ].x, 0, 0 ) );

	bool stoppedInFluid = false;
	if( !common->IsClient() || fl.skipReplication )
	{
		if( fuse <= 0 )
		{
			// run physics for 1 second
			RunPhysics();
			if( state != EXPLODED && state != FIZZLED && SJ_FluidHasAnyActiveOrWetState() && sjIsBulletOrHitscan )
			{
				const idVec3 segStart = SJ_GetProjFluidPrevOrg( this, start );
				idVec3 fluidStopPt;
				if( SJ_AttenuateHitscanSegment( damagePower, fluidNormDist, segStart, GetPhysics()->GetOrigin(), fluidStopPt ) )
				{
					SetOrigin( fluidStopPt );
					physicsObj.SetLinearVelocity( vec3_origin );
					Fizzle();
					stoppedInFluid = true;
				}
			}
			if( !stoppedInFluid )
			{
				PostEventMS( &EV_Remove, spawnArgs.GetInt( "remove_time", "1500" ) );
			}
		}
		else if( spawnArgs.GetBool( "detonate_on_fuse" ) )
		{
			fuse -= timeSinceFire;
			if( fuse < 0.0f )
			{
				fuse = 0.0f;
			}
			PostEventSec( &EV_Explode, fuse );
		}
		else
		{
			fuse -= timeSinceFire;
			if( fuse < 0.0f )
			{
				fuse = 0.0f;
			}
			PostEventSec( &EV_Fizzle, fuse );
		}
	}

	if( projectileFlags.isTracer )
	{
		StartSound( "snd_tracer", SND_CHANNEL_BODY, 0, false, NULL );
	}
	else
	{
		StartSound( "snd_fly", SND_CHANNEL_BODY, 0, false, NULL );
	}

	smokeFlyTime = 0;
	const char* smokeName = spawnArgs.GetString( "smoke_fly" );
	if( *smokeName != '\0' )
	{
		smokeFly = static_cast<const idDeclParticle*>( declManager->FindType( DECL_PARTICLE, smokeName ) );
		smokeFlyTime = gameLocal.time;
	}

	originalTimeGroup = GetTimeGroup();

	// used for the plasma bolts but may have other uses as well
	if( projectileFlags.randomShaderSpin )
	{
		float f = gameLocal.random.RandomFloat();
		f *= 0.5f;
		renderEntity.shaderParms[SHADERPARM_DIVERSITY] = f;
	}

	UpdateVisuals();

	if( !stoppedInFluid )
	{
		state = LAUNCHED;
	}
}

/*
================
idProjectile::Think
================
*/
void idProjectile::Think()
{
	if( !g_dynamicEmitterLights.GetBool() || ( state != EXPLODED && state != FIZZLED ) )
	{
		gameLocal.aiStats.projectilesAlive++;	//puncho - ai-combat (plans/ai-combat/00-PLAN.md §2.4): one per live projectile per tic, the entity load of the fight
	}

	if( GetThinkFlags() & TH_THINK )
	{
		if( ( !g_dynamicEmitterLights.GetBool() || state == LAUNCHED ) && thrust && ( gameLocal.time < thrust_end ) )
		{
			// evaluate force
			thruster.SetForce( GetPhysics()->GetAxis()[ 0 ] * thrust );
			thruster.Evaluate( gameLocal.time );
		}
	}

	if( mTouchTriggers )
	{
		TouchTriggers();
	}

	// if the projectile owner is a player
	if( owner.GetEntity() && owner.GetEntity()->IsType( idPlayer::Type ) )
	{
		idPlayer* player = static_cast<idPlayer*>( owner.GetEntity() );

		// Remove any projectiles spectators threw.
		if( player != NULL && player->spectating )
		{
			PostEventMS( &EV_Remove, 0 );
		}
	}

	// run physics
	const idVec3 prevFluidOrg = GetPhysics()->GetOrigin();
	SJ_SeedProjFluidTrack( this, prevFluidOrg );
	if( state == LAUNCHED && !( thrust != 0.0f && gameLocal.time < thrust_end ) &&
		SJ_ShouldUseBouncingProjectile( this, &physicsObj ) )
	{
		if( SJ_StepBouncingProjectile( this, &physicsObj, gameLocal.time - gameLocal.previousTime ) )
		{
			UpdateVisuals();
		}
	}
	else
	{
		RunPhysics();
	}

	if( StepFluidInteraction( prevFluidOrg, MS2SEC( Max( 1, gameLocal.time - gameLocal.previousTime ) ) ) )
	{
		return;
	}

	DecayOriginAndAxisDelta();

	Present();

	AddParticlesAndLight();
}

/*
================
idProjectile::StepFluidInteraction
================
*/
bool idProjectile::StepFluidInteraction( const idVec3& fallbackPrevOrg, float dtSec )
{
	if( state != LAUNCHED || !SJ_FluidHasAnyActiveOrWetState() )
	{
		return false;
	}

	const idVec3 segStart = SJ_GetProjFluidPrevOrg( this, fallbackPrevOrg );
	const idVec3 curOrg = GetPhysics()->GetOrigin();
	if( sjIsBulletOrHitscan )
	{
		idVec3 fluidStopPt;
		if( SJ_AttenuateHitscanSegment( damagePower, fluidNormDist, segStart, curOrg, fluidStopPt ) )
		{
			SetOrigin( fluidStopPt );
			physicsObj.SetLinearVelocity( vec3_origin );
			Fizzle();
			return true;
		}
	}

	sjFluidSample_t curSample;
	if( SJ_FluidSamplePoint( curOrg, curSample ) )
	{
		const bool touchingFluid = curSample.submersionDepth > 0.0f ||
								   ( curSample.totalLiquidDepth > 0.25f && curOrg.z <= curSample.surfaceZ + 8.0f );
		if( touchingFluid && sjFluidStimulus != SJ_STIM_NONE )
		{
			SJ_FluidTriggerStimulus( curOrg, ( sjFluidStimulus == SJ_STIM_SPARK_ELECTRIC ) ? 48.0f : 64.0f, sjFluidStimulus );
		}
		if( curSample.submersionDepth > 0.0f )
		{
			if( gameRenderWorld != NULL )
			{
				sjFluidSample_t prevSample;
				if( !SJ_FluidSamplePoint( segStart, prevSample ) || prevSample.submersionDepth <= 0.0f )
				{
					gameRenderWorld->AddFieldEvent( FIELD_EVENT_WAKE, curOrg, 20.0f, 14.0f );
				}
			}
			const float dt = Max( 0.001f, dtSec );
			const float damp = idMath::ClampFloat( 0.5f, 0.995f, 1.0f - dt * 2.0f * curSample.effectiveDensity );
			physicsObj.SetLinearVelocity( physicsObj.GetLinearVelocity() * damp );
		}
	}
	SJ_SeedProjFluidTrack( this, curOrg );
	return false;
}

/*
=================
idProjectile::AddParticlesAndLight
=================
*/
void idProjectile::AddParticlesAndLight()
{
	// add the particles
	if( smokeFly != NULL && smokeFlyTime && !IsHidden() )
	{
		idVec3 dir = -GetPhysics()->GetLinearVelocity();
		dir.Normalize();
		SetTimeState ts( originalTimeGroup );

		if( !gameLocal.smokeParticles->EmitSmoke( smokeFly, smokeFlyTime, gameLocal.random.RandomFloat(), GetPhysics()->GetOrigin(), dir.ToMat3(), GetTimeGroup() /*_D3XP*/ ) )
		{
			smokeFlyTime = gameLocal.time;
		}
	}

	// add the light
	if( ( g_dynamicEmitterLights.GetBool() || renderLight.shader == NULL ) && lightEndTime > 0 && gameLocal.time >= lightEndTime )
	{
		FreeLightDef();
		renderLight.lightRadius.Zero();
		lightEndTime = 0;
		if( ( state == EXPLODED || state == FIZZLED ) && smokeFlyTime == 0 )
		{
			BecomeInactive( TH_THINK );
		}
		return;
	}
	if( renderLight.lightRadius.x > 0.0f && g_projectileLights.GetBool() )
	{
		renderLight.origin = GetPhysics()->GetOrigin() + GetPhysics()->GetAxis() * lightOffset;
		renderLight.axis = GetPhysics()->GetAxis();

		if( lightEndTime == 0 && lightColor.LengthSqr() == 0.0f )
		{
			lightColor.Set( renderLight.shaderParms[SHADERPARM_RED], renderLight.shaderParms[SHADERPARM_GREEN], renderLight.shaderParms[SHADERPARM_BLUE] );
		}

		const float lightScale = Projectile_GetLightScale( spawnArgs );
		idVec3 effColor = lightColor;
		if( lightEndTime > 0 )
		{
			if( gameLocal.time < lightEndTime && lightEndTime > lightStartTime )
			{
				const float frac = idMath::ClampFloat( 0.0f, 1.0f, ( float )( gameLocal.time - lightStartTime ) / ( float )( lightEndTime - lightStartTime ) );
				effColor.Lerp( lightColor, vec3_zero, frac );
			}
			else
			{
				effColor.Zero();
			}
		}
		renderLight.shaderParms[SHADERPARM_RED] = effColor.x * lightScale;
		renderLight.shaderParms[SHADERPARM_GREEN] = effColor.y * lightScale;
		renderLight.shaderParms[SHADERPARM_BLUE] = effColor.z * lightScale;

		if( lightDefHandle != -1 )
		{
			gameRenderWorld->UpdateLightDef( lightDefHandle, &renderLight );
		}
		else
		{
			lightDefHandle = gameRenderWorld->AddLightDef( &renderLight );
		}
	}
}

/*
=================
idProjectile::Collide
=================
*/
bool idProjectile::Collide( const trace_t& collision, const idVec3& velocity )
{
	idEntity*	ent;
	idEntity*	ignore;
	const char*	damageDefName;
	idVec3		dir;
	float		damageScale;

	if( state == EXPLODED || state == FIZZLED )
	{
		suppressCollisionImpulse = true;
		return true;
	}

	suppressCollisionImpulse = false;

	const bool isHitscan = spawnArgs.GetBool( "net_instanthit" );

	// hanlde slow projectiles here.
	if( common->IsClient() && !isHitscan )
	{

		// This is a replicated slow projectile, predict the explosion.
		if( ClientPredictionCollide( this, spawnArgs, collision, velocity, !isHitscan ) )
		{
			suppressCollisionImpulse = true;
			Explode( collision, NULL );
			return true;
		}

	}

	// remove projectile when a 'noimpact' surface is hit
	if( ( collision.c.material != NULL ) && ( collision.c.material->GetSurfaceFlags() & SURF_NOIMPACT ) )
	{
		suppressCollisionImpulse = true;
		PostEventMS( &EV_Remove, 0 );
		common->DPrintf( "Projectile collision no impact\n" );
		return true;
	}

	// get the entity the projectile collided with
	ent = gameLocal.entities[ collision.c.entityNum ];
	if( ent == owner.GetEntity() )
	{
		suppressCollisionImpulse = true;
		assert( 0 );
		return true;
	}

	// just get rid of the projectile when it hits a player in noclip
	if( ent->IsType( idPlayer::Type ) && static_cast<idPlayer*>( ent )->noclip )
	{
		suppressCollisionImpulse = true;
		PostEventMS( &EV_Remove, 0 );
		return true;
	}

	// direction of projectile
	dir = velocity;
	dir.Normalize();

	if( SJ_FluidHasAnyActiveOrWetState() && sjIsBulletOrHitscan )
	{
		const idVec3 segStart = SJ_GetProjFluidPrevOrg( this, GetPhysics()->GetOrigin() );
		idVec3 fluidStopPt;
		if( SJ_AttenuateHitscanSegment( damagePower, fluidNormDist, segStart, collision.endpos, fluidStopPt ) )
		{
			SetOrigin( fluidStopPt );
			CreateDeltasFromOldOriginAndAxis( GetPhysics()->GetOrigin(), GetPhysics()->GetAxis() );
			GetPhysics()->UnlinkClip();
			physicsObj.SetLinearVelocity( vec3_origin );
			Fizzle();
			suppressCollisionImpulse = true;
			return true;
		}
	}

	// MP: projectiles open doors
	if( common->IsMultiplayer() && ent->IsType( idDoor::Type ) && !static_cast< idDoor* >( ent )->IsOpen() && !ent->spawnArgs.GetBool( "no_touch" ) )
	{
		if( !common->IsClient() )
		{
			ent->ProcessEvent( &EV_Activate , this );
		}
	}

	if( ent->IsType( idActor::Type ) || ( ent->IsType( idAFAttachment::Type ) && static_cast<const idAFAttachment*>( ent )->GetBody()->IsType( idActor::Type ) ) )
	{
		if( !projectileFlags.detonate_on_actor )
		{
			if( !common->IsClient() )
			{
				const float extraPower = ( damagePower > 0.0f ) ? damagePower : 1.0f;
				weaponImpulseParams_t bounceParams;
				SJ_ResolveDirectWeaponImpulse( &spawnArgs, NULL, extraPower, bounceParams );
				if( bounceParams.push > 0.0f )
				{
					suppressCollisionImpulse = true;
					SJ_ApplyWeaponImpulse( ent, this, collision.c.id, collision.c.point, dir, bounceParams );
				}
			}
			else
			{
				suppressCollisionImpulse = true;
			}
			SJ_SeedProjFluidTrack( this, collision.endpos );
			return false;
		}
	}
	else
	{
		if( !projectileFlags.detonate_on_world )
		{
			if( !common->IsClient() )
			{
				const float extraPower = ( damagePower > 0.0f ) ? damagePower : 1.0f;
				weaponImpulseParams_t bounceParams;
				SJ_ResolveDirectWeaponImpulse( &spawnArgs, NULL, extraPower, bounceParams );
				if( bounceParams.push > 0.0f )
				{
					suppressCollisionImpulse = true;
					SJ_ApplyWeaponImpulse( ent, this, collision.c.id, collision.c.point, dir, bounceParams );
				}
			}
			else
			{
				suppressCollisionImpulse = true;
			}
			if( !StartSound( "snd_ricochet", SND_CHANNEL_ITEM, 0, true, NULL ) )
			{
				float len = velocity.Length();
				if( len > BOUNCE_SOUND_MIN_VELOCITY )
				{
					SetSoundVolume( len > BOUNCE_SOUND_MAX_VELOCITY ? 1.0f : idMath::Sqrt( len - BOUNCE_SOUND_MIN_VELOCITY ) * ( 1.0f / idMath::Sqrt( BOUNCE_SOUND_MAX_VELOCITY - BOUNCE_SOUND_MIN_VELOCITY ) ) );
					StartSound( "snd_bounce", SND_CHANNEL_ANY, 0, true, NULL );
				}
			}
			SJ_SeedProjFluidTrack( this, collision.endpos );
			return false;
		}
	}

	SetOrigin( collision.endpos );
	SetAxis( collision.endAxis );

	// To see the explosion on the collision surface instead of
	// at the muzzle, clear the deltas.
	CreateDeltasFromOldOriginAndAxis( GetPhysics()->GetOrigin(), GetPhysics()->GetAxis() );

	// unlink the clip model because we no longer need it
	GetPhysics()->UnlinkClip();

	damageDefName = spawnArgs.GetString( "def_damage" );

	ignore = NULL;

	// if the projectile causes a damage effect
	if( spawnArgs.GetBool( "impact_damage_effect" ) )
	{
		// if the hit entity has a special damage effect
		if( ent->spawnArgs.GetBool( "bleed" ) )
		{
			ent->AddDamageEffect( collision, velocity, damageDefName );
		}
		else
		{
			AddDefaultDamageEffect( collision, velocity );
		}
	}

	idEntityPtr<idEntity> targetPtr;
	targetPtr = ent;

	// if the hit entity takes damage
	if( ent->fl.takedamage )
	{
		if( damagePower )
		{
			damageScale = damagePower;
		}
		else
		{
			damageScale = 1.0f;
		}

		// if the projectile owner is a player
		if( owner.GetEntity() && owner.GetEntity()->IsType( idPlayer::Type ) )
		{
			// if the projectile hit an actor
			if( ent->IsType( idActor::Type ) )
			{
				idPlayer* player = static_cast<idPlayer*>( owner.GetEntity() );
				player->AddProjectileHits( 1 );
				damageScale *= player->PowerUpModifier( PROJECTILE_DAMAGE );
			}
		}

		if( damageDefName[0] != '\0' )
		{

			bool killedByImpact = true;

			if( ent->health <= 0 )
			{
				killedByImpact = false;
			}

			//puncho start - MP-C7 (plans/00-MASTER-PLAN.md stream C): a client damages players only, whose
			// idPlayer::Damage sends the hit claim to the server (a head attachment passes it on to its body).
			// Everything else is the server's to damage: a client that ran Damage on its own copy of a monster
			// would kill it and fire its targets (idAI::Killed) where the server never did
			const bool clientHitPlayer = common->IsClient() && idEntity::MayDamageHere( ent );
			//puncho end

			// Only handle the server's own attacks here. Attacks by other players on the server occur through
			// reliable messages.
			if( !common->IsMultiplayer() || clientHitPlayer || ( common->IsServer() && owner.GetEntityNum() == gameLocal.GetLocalClientNum() ) || ( common->IsServer() && !isHitscan ) )
			{
				ent->Damage( this, owner.GetEntity(), dir, damageDefName, damageScale, CLIPMODEL_ID_TO_JOINT_HANDLE( collision.c.id ) );
			}
			else
			{
				if( ent->IsType( idPlayer::Type ) ==  false && common->IsServer() )
				{
					ent->Damage( this, owner.GetEntity(), dir, damageDefName, damageScale, CLIPMODEL_ID_TO_JOINT_HANDLE( collision.c.id ) );
				}
			}

			// Check if we are hitting an actor. and see if we killed him.
			ent = targetPtr.GetEntity();
			if( !common->IsClient() && ent != NULL && ent->health <= 0 && killedByImpact )
			{
				if( owner.GetEntity() && owner.GetEntity()->IsType( idPlayer::Type ) )
				{
					if( ent->IsType( idActor::Type ) && ent != owner.GetEntity() )
					{
						idPlayer* player = static_cast<idPlayer*>( owner.GetEntity() );
						player->AddProjectileKills();
					}
				}

			}

			ignore = ent;
		}
	}

	// Unified post-Damage weapon impulse (drives props, freshly-killed & resting ragdolls, breakables)
	if( !common->IsClient() )
	{
		const idDict* directDmgDict = ( damageDefName[0] != '\0' ) ? gameLocal.FindEntityDefDict( damageDefName, false ) : NULL;
		const float extraPower = ( damagePower > 0.0f ) ? damagePower : 1.0f;
		weaponImpulseParams_t impParams;
		SJ_ResolveDirectWeaponImpulse( &spawnArgs, directDmgDict, extraPower, impParams );
		if( impParams.push > 0.0f )
		{
			suppressCollisionImpulse = true;
			idEntity* postEnt = targetPtr.GetEntity();
			if( postEnt != NULL )
			{
				SJ_ApplyWeaponImpulse( postEnt, this, collision.c.id, collision.c.point, dir, impParams );
			}
		}
	}
	else
	{
		suppressCollisionImpulse = true;
	}

	Explode( collision, ignore );

	if( !common->IsClient() && owner.GetEntity() != NULL && owner.GetEntity()->IsType( idPlayer::Type ) )
	{
		idPlayer* player = static_cast<idPlayer*>( owner.GetEntity() );
		int kills = player->GetProjectileKills();

		if( kills >= 2 && common->IsMultiplayer() && strstr( GetName(), "projectile_rocket" ) != 0 )
		{
			player->GetAchievementManager().EventCompletesAchievement( ACHIEVEMENT_MP_KILL_2_GUYS_IN_ROOM_WITH_BFG );
		}

		// projectile is done dealing damage.
		player->ResetProjectileKills();
	}

	return true;
}

/*
=================
idProjectile::DefaultDamageEffect
=================
*/
void idProjectile::DefaultDamageEffect( idEntity* soundEnt, const idDict& projectileDef, const trace_t& collision, const idVec3& velocity )
{
	const char* decal, *sound;
	surfTypes_t materialType;
	bool isRicochet = false;

	if( collision.c.material != NULL )
	{
		materialType = collision.c.material->GetSurfaceType();
		isRicochet = ( materialType == SURFTYPE_RICOCHET ) || ( ( collision.c.material->GetSurfaceFlags() & SURF_RICOCHET ) != 0 );
	}
	else
	{
		materialType = SURFTYPE_METAL;
	}

	// play impact sound (SURF_RICOCHET takes precedence, then canonical surface type -> legacySurfType -> metal/impact)
	sound = "";
	if( isRicochet )
	{
		sound = projectileDef.GetString( "snd_ricochet" );
	}
	if( *sound == '\0' )
	{
		sound = gameLocal.GetSurfaceTypeString( projectileDef, "snd_", materialType );
	}
	if( *sound == '\0' )
	{
		sound = projectileDef.GetString( "snd_metal" );
	}
	if( *sound == '\0' )
	{
		sound = projectileDef.GetString( "snd_impact" );
	}
	if( *sound != '\0' )
	{
		soundEnt->StartSoundShader( declManager->FindSound( sound ), SND_CHANNEL_BODY, 0, false, NULL );
	}

	// project decal (suppress on open/fluid/foliage surfaces with decalType == "none"; else canonical -> legacySurfType -> mtr_detonate)
	if( idStr::Icmp( idMaterial::GetSurfaceTypeInfo( materialType ).decalType, "none" ) != 0 )
	{
		decal = gameLocal.GetSurfaceTypeString( projectileDef, "mtr_detonate_", materialType );
		if( *decal == '\0' )
		{
			decal = projectileDef.GetString( "mtr_detonate" );
		}
		if( *decal != '\0' )
		{
			gameLocal.ProjectDecal( collision.c.point, -collision.c.normal, 8.0f, true, projectileDef.GetFloat( "decal_size", "6.0" ), decal );
		}
	}
}

/*
=================
idProjectile::AddDefaultDamageEffect
=================
*/
void idProjectile::AddDefaultDamageEffect( const trace_t& collision, const idVec3& velocity )
{

	DefaultDamageEffect( this, spawnArgs, collision, velocity );

	if( common->IsServer() && fl.networkSync )
	{
		idBitMsg	msg;
		byte		msgBuf[MAX_EVENT_PARAM_SIZE];
		lobbyUserID_t excluding;

		if( spawnArgs.GetBool( "net_instanthit" ) && owner.GetEntityNum() < MAX_PLAYERS )
		{
			excluding = gameLocal.lobbyUserIDs[owner.GetEntityNum()];
		}

		msg.InitWrite( msgBuf, sizeof( msgBuf ) );
		msg.BeginWriting();
		msg.WriteFloat( collision.c.point[0] );
		msg.WriteFloat( collision.c.point[1] );
		msg.WriteFloat( collision.c.point[2] );
		msg.WriteDir( collision.c.normal, 24 );
		msg.WriteLong( ( collision.c.material != NULL ) ? gameLocal.ServerRemapDecl( -1, DECL_MATERIAL, collision.c.material->Index() ) : -1 );
		msg.WriteFloat( velocity[0], 5, 10 );
		msg.WriteFloat( velocity[1], 5, 10 );
		msg.WriteFloat( velocity[2], 5, 10 );
		ServerSendEvent( EVENT_DAMAGE_EFFECT, &msg, false, excluding );
	}
}

/*
================
idProjectile::Killed
================
*/
void idProjectile::Killed( idEntity* inflictor, idEntity* attacker, int damage, const idVec3& dir, int location )
{
	if( spawnArgs.GetBool( "detonate_on_death" ) )
	{
		trace_t collision;

		memset( &collision, 0, sizeof( collision ) );
		collision.endAxis = GetPhysics()->GetAxis();
		collision.endpos = GetPhysics()->GetOrigin();
		collision.c.point = GetPhysics()->GetOrigin();
		collision.c.normal.Set( 0, 0, 1 );
		Explode( collision, NULL );
		physicsObj.ClearContacts();
		physicsObj.PutToRest();
	}
	else
	{
		Fizzle();
	}
}

/*
================
idProjectile::Fizzle
================
*/
void idProjectile::Fizzle()
{

	if( state == EXPLODED || state == FIZZLED )
	{
		return;
	}

	StopSound( SND_CHANNEL_BODY, false );
	StartSound( "snd_fizzle", SND_CHANNEL_BODY, 0, false, NULL );

	// fizzle FX
	const char* psystem = spawnArgs.GetString( "smoke_fuse" );
	if( psystem != NULL && *psystem != '\0' )
	{
//FIXME:SMOKE		gameLocal.particles->SpawnParticles( GetPhysics()->GetOrigin(), vec3_origin, psystem );
	}

	// we need to work out how long the effects last and then remove them at that time
	// for example, bullets have no real effects
	if( smokeFly && smokeFlyTime )
	{
		smokeFlyTime = 0;
	}

	fl.takedamage = false;
	physicsObj.SetContents( 0 );
	physicsObj.GetClipModel()->Unlink();
	physicsObj.PutToRest();

	Hide();
	FreeLightDef();
	if( g_dynamicEmitterLights.GetBool() || renderLight.shader == NULL )
	{
		renderLight.lightRadius.Zero();
		lightEndTime = 0;
	}

	state = FIZZLED;

	if( common->IsClient() && !fl.skipReplication )
	{
		return;
	}

	CancelEvents( &EV_Fizzle );
	PostEventMS( &EV_Remove, spawnArgs.GetInt( "remove_time", "1500" ) );
}

/*
================
idProjectile::Event_RadiusDamage
================
*/
void idProjectile::Event_RadiusDamage( idEntity* ignore )
{
	const char* splash_damage = spawnArgs.GetString( "def_splash_damage" );
	if( splash_damage[0] != '\0' )
	{
		gameLocal.RadiusDamage( physicsObj.GetOrigin(), this, owner.GetEntity(), ignore, this, splash_damage, damagePower );
	}
}

/*
================
idProjectile::Event_RadiusDamage
================
*/
void idProjectile::Event_GetProjectileState()
{
	idThread::ReturnInt( state );
}

/*
================
idProjectile::Explode
================
*/
void idProjectile::Explode( const trace_t& collision, idEntity* ignore )
{
	const char* fxname, *light_shader, *sndExplode;
	float		light_fadetime;
	idVec3		normal;
	int			removeTime;

	if( mNoExplodeDisappear )
	{
		PostEventMS( &EV_Remove, 0 );
		return;
	}

	if( state == EXPLODED || state == FIZZLED )
	{
		return;
	}

	// activate rumble for player
	idPlayer* player = gameLocal.GetLocalPlayer();
	const bool isHitscan = spawnArgs.GetBool( "net_instanthit" );
	if( player != NULL && isHitscan == false )
	{

		// damage
		const char* damageDefName = spawnArgs.GetString( "def_damage" );
		const idDict* damageDef = gameLocal.FindEntityDefDict( damageDefName );
		int damage;
		if( damageDef != NULL )
		{
			damage = damageDef->GetInt( "damage" );
		}
		else
		{
			damage = 200;
		}
		float damageScale = idMath::ClampFloat( 0.25f, 1.0f, ( float )damage * ( 1.0f / 200.0f ) );	// 50...200 -> min...max rumble

		// distance
		float dist = ( GetPhysics()->GetOrigin() - player->GetPhysics()->GetOrigin() ).LengthFast();
		float distScale = 1.0f - idMath::ClampFloat( 0.0f, 1.0f, ( dist * ( 1.0f / 4000.0f ) ) + 0.25f );		// 0...4000 -> max...min rumble

		distScale *= damageScale;	// apply damage scale here, weaker damage produces less rumble

		// determine rumble
		float highMag = distScale;
		int highDuration = idMath::Ftoi( 300.0f * distScale );
		float lowMag = distScale * 0.75f;
		int lowDuration = idMath::Ftoi( 500.0f * distScale );

		player->SetControllerShake( highMag, highDuration, lowMag, lowDuration );
	}

	// stop sound
	StopSound( SND_CHANNEL_BODY2, false );

	// play explode sound
	switch( ( int ) damagePower )
	{
		case 2:
			sndExplode = "snd_explode2";
			break;
		case 3:
			sndExplode = "snd_explode3";
			break;
		case 4:
			sndExplode = "snd_explode4";
			break;
		default:
			sndExplode = "snd_explode";
			break;
	}
	StartSound( sndExplode, SND_CHANNEL_BODY, 0, true, NULL );

	// we need to work out how long the effects last and then remove them at that time
	// for example, bullets have no real effects
	if( smokeFly && smokeFlyTime )
	{
		smokeFlyTime = 0;
	}

	Hide();
	FreeLightDef();
	if( g_dynamicEmitterLights.GetBool() || renderLight.shader == NULL )
	{
		renderLight.lightRadius.Zero();
		lightEndTime = 0;
	}

	if( spawnArgs.GetVector( "detonation_axis", "", normal ) )
	{
		idVec3 safeNormal = normal;
		if( safeNormal.Normalize() < 1e-4f )
		{
			safeNormal.Set( 0.0f, 0.0f, 1.0f );
		}
		GetPhysics()->SetAxis( safeNormal.ToMat3() );
	}
	GetPhysics()->SetOrigin( collision.endpos + 2.0f * collision.c.normal );

	// default remove time
	if( fl.skipReplication && !spawnArgs.GetBool( "net_instanthit" ) )
	{
		removeTime = spawnArgs.GetInt( "remove_time", "6000" );
	}
	else
	{
		removeTime = spawnArgs.GetInt( "remove_time", "1500" );
	}

	// change the model, usually to a PRT
	fxname = NULL;
	if( g_testParticle.GetInteger() == TEST_PARTICLE_IMPACT )
	{
		fxname = g_testParticleName.GetString();
	}
	else
	{
		fxname = spawnArgs.GetString( "model_detonate" );
	}

	const surfTypes_t surfaceType = collision.c.material != NULL ? collision.c.material->GetSurfaceType() : SURFTYPE_METAL;
	const bool isRicochet = ( surfaceType == SURFTYPE_RICOCHET ) || ( collision.c.material != NULL && ( collision.c.material->GetSurfaceFlags() & SURF_RICOCHET ) != 0 );
	const surfTypes_t legacyType = idMaterial::GetSurfaceTypeInfo( surfaceType ).legacySurfType;
	if( !( fxname != NULL && *fxname != '\0' ) )
	{
		if( isRicochet )
		{
			fxname = spawnArgs.GetString( "model_ricochet" );
		}
		else if( ( legacyType == SURFTYPE_NONE ) || ( legacyType == SURFTYPE_METAL ) || ( legacyType == SURFTYPE_STONE ) )
		{
			fxname = spawnArgs.GetString( "model_smokespark" );
		}
		else
		{
			fxname = spawnArgs.GetString( "model_smoke" );
		}
	}

	// If the explosion is in liquid, spawn a particle splash
	idVec3 testOrg = GetPhysics()->GetOrigin();
	if( SJ_FluidHasAnyActiveOrWetState() && sjFluidStimulus != SJ_STIM_NONE )
	{
		SJ_FluidTriggerStimulus( testOrg, ( sjFluidStimulus == SJ_STIM_SPARK_ELECTRIC ) ? 48.0f : 64.0f, sjFluidStimulus );
	}
	int testC = gameLocal.clip.Contents( testOrg, NULL, mat3_identity, CONTENTS_WATER, this );
	if( testC & CONTENTS_WATER )
	{
		idFuncEmitter* splashEnt;
		idDict splashArgs;

		splashArgs.Set( "model", "sludgebulletimpact.prt" );
		splashArgs.Set( "start_off", "1" );
		splashEnt = static_cast<idFuncEmitter*>( gameLocal.SpawnEntityType( idFuncEmitter::Type, &splashArgs ) );

		splashEnt->GetPhysics()->SetOrigin( testOrg );
		splashEnt->PostEventMS( &EV_Activate, 0, this );
		splashEnt->PostEventMS( &EV_Remove, 1500 );

		// HACK - if this is a chaingun bullet, don't do the normal effect
		if( !idStr::Cmp( spawnArgs.GetString( "def_damage" ), "damage_bullet_chaingun" ) )
		{
			fxname = NULL;
		}
	}

	if( fxname && *fxname )
	{
		SetModel( fxname );
		renderEntity.shaderParms[SHADERPARM_RED] =
			renderEntity.shaderParms[SHADERPARM_GREEN] =
				renderEntity.shaderParms[SHADERPARM_BLUE] =
					renderEntity.shaderParms[SHADERPARM_ALPHA] = 1.0f;
		renderEntity.shaderParms[SHADERPARM_TIMEOFFSET] = -MS2SEC( gameLocal.time );
		renderEntity.shaderParms[SHADERPARM_DIVERSITY] = gameLocal.random.CRandomFloat();
		Show();
		removeTime = ( removeTime > 3000 ) ? removeTime : 3000;
	}

	// explosion light
	const float lightScale = Projectile_GetLightScale( spawnArgs );
	light_shader = spawnArgs.GetString( "mtr_explode_light_shader" );

	if( gameLocal.mpGame.IsGametypeFlagBased() && gameLocal.serverInfo.GetBool( "si_midnight" ) )
	{
		light_shader = "lights/midnight_grenade";
	}

	if( *light_shader )
	{
		renderLight.shader = declManager->FindMaterial( light_shader, false );
		renderLight.pointLight = true;
		renderLight.lightRadius[0] =
			renderLight.lightRadius[1] =
				renderLight.lightRadius[2] = spawnArgs.GetFloat( "explode_light_radius" );
#ifdef ID_PC
		renderLight.lightRadius *= 2.0f;
		renderLight.forceShadows = true;
#endif

		// Midnight ctf
		if( gameLocal.mpGame.IsGametypeFlagBased() && gameLocal.serverInfo.GetBool( "si_midnight" ) )
		{
			renderLight.lightRadius[0] =
				renderLight.lightRadius[1] =
					renderLight.lightRadius[2] = spawnArgs.GetFloat( "explode_light_radius" ) * 2;
		}

		spawnArgs.GetVector( "explode_light_color", "1 1 1", lightColor );
		renderLight.shaderParms[SHADERPARM_RED] = lightColor.x * lightScale;
		renderLight.shaderParms[SHADERPARM_GREEN] = lightColor.y * lightScale;
		renderLight.shaderParms[SHADERPARM_BLUE] = lightColor.z * lightScale;
		renderLight.shaderParms[SHADERPARM_ALPHA] = 1.0f;
		renderLight.shaderParms[SHADERPARM_TIMEOFFSET] = -MS2SEC( gameLocal.time );
		renderLight.noShadows = false;
		Game_ConfigureDynamicOmniEmitter( renderLight );
		Projectile_EnforceMinEmitterRadius( renderLight );

		// Midnight ctf
		if( gameLocal.mpGame.IsGametypeFlagBased() && gameLocal.serverInfo.GetBool( "si_midnight" ) )
		{
			light_fadetime = 3.0f;
		}
		else
		{
			light_fadetime = spawnArgs.GetFloat( "explode_light_fadetime", "0.5" );
		}

		lightStartTime = gameLocal.time;
		lightEndTime = MSEC_ALIGN_TO_FRAME( gameLocal.time + SEC2MS( light_fadetime ) );
		BecomeActive( TH_THINK );
	}
	else if( g_dynamicEmitterLights.GetBool() )
	{
		const projectileFallbackLight_t* fb = Projectile_FindFallbackLight( GetEntityDefName() );
		if( fb != NULL && fb->explodeRadius > 0.0f )
		{
			lightColor = fb->explodeColor;
			renderLight.shaderParms[SHADERPARM_TIMEOFFSET] = -MS2SEC( gameLocal.time );
			Projectile_ConfigureFallbackOmniLight( renderLight, fb->explodeRadius, lightColor * lightScale );
			lightOffset.Zero();
			light_fadetime = fb->explodeFadeSec;
			lightStartTime = gameLocal.time;
			lightEndTime = MSEC_ALIGN_TO_FRAME( gameLocal.time + SEC2MS( light_fadetime ) );
			BecomeActive( TH_THINK );
		}
	}

	fl.takedamage = false;
	physicsObj.SetContents( 0 );
	physicsObj.PutToRest();

	state = EXPLODED;

	if( common->IsClient() && !fl.skipReplication )
	{
		return;
	}

	// alert the ai
	gameLocal.AlertAI( owner.GetEntity() );

	// bind the projectile to the impact entity if necesary
	if( gameLocal.entities[collision.c.entityNum] && spawnArgs.GetBool( "bindOnImpact" ) )
	{
		Bind( gameLocal.entities[collision.c.entityNum], true );
	}

	// splash damage
	if( !projectileFlags.noSplashDamage )
	{
		float delay = spawnArgs.GetFloat( "delay_splash" );
		if( delay )
		{
			if( removeTime < delay * 1000 )
			{
				removeTime = ( delay + 0.10 ) * 1000;
			}
			PostEventSec( &EV_RadiusDamage, delay, ignore );
		}
		else
		{
			Event_RadiusDamage( ignore );
		}
	}

	// spawn debris entities
	int fxdebris = spawnArgs.GetInt( "debris_count" );
	if( fxdebris )
	{
		const idDict* debris = gameLocal.FindEntityDefDict( "projectile_debris", false );
		if( debris )
		{
			int amount = gameLocal.random.RandomInt( fxdebris );
			for( int i = 0; i < amount; i++ )
			{
				idEntity* ent;
				idVec3 dir;
				dir.x = gameLocal.random.CRandomFloat() * 4.0f;
				dir.y = gameLocal.random.CRandomFloat() * 4.0f;
				dir.z = gameLocal.random.RandomFloat() * 8.0f;
				dir.Normalize();

				gameLocal.SpawnEntityDef( *debris, &ent, false );
				if( ent == NULL && gameLocal.SpawnRefused() )
				{
					break;	//puncho - entity budgets (P2 review): not return, the projectile must still post EV_Remove below
				}
				if( ent == NULL || !ent->IsType( idDebris::Type ) )
				{
					gameLocal.Error( "'projectile_debris' is not an idDebris" );
					return;
				}

				idDebris* debris = static_cast<idDebris*>( ent );
				debris->Create( owner.GetEntity(), physicsObj.GetOrigin(), dir.ToMat3() );
				debris->Launch();
			}
		}
		debris = gameLocal.FindEntityDefDict( "projectile_shrapnel", false );
		if( debris )
		{
			int amount = gameLocal.random.RandomInt( fxdebris );
			for( int i = 0; i < amount; i++ )
			{
				idEntity* ent;
				idVec3 dir;
				dir.x = gameLocal.random.CRandomFloat() * 8.0f;
				dir.y = gameLocal.random.CRandomFloat() * 8.0f;
				dir.z = gameLocal.random.RandomFloat() * 8.0f + 8.0f;
				dir.Normalize();

				gameLocal.SpawnEntityDef( *debris, &ent, false );
				if( ent == NULL && gameLocal.SpawnRefused() )
				{
					break;	//puncho - entity budgets (P2 review): not return, the projectile must still post EV_Remove below
				}
				if( ent == NULL || !ent->IsType( idDebris::Type ) )
				{
					gameLocal.Error( "'projectile_shrapnel' is not an idDebris" );
					break;
				}

				idDebris* debris = static_cast<idDebris*>( ent );
				debris->Create( owner.GetEntity(), physicsObj.GetOrigin(), dir.ToMat3() );
				debris->Launch();
			}
		}
	}

	CancelEvents( &EV_Explode );
	PostEventMS( &EV_Remove, removeTime );
}

/*
================
idProjectile::GetVelocity
================
*/
idVec3 idProjectile::GetVelocity( const idDict* projectile )
{
	idVec3 velocity;

	projectile->GetVector( "velocity", "0 0 0", velocity );
	return velocity;
}

/*
================
idProjectile::GetGravity
================
*/
idVec3 idProjectile::GetGravity( const idDict* projectile )
{
	float gravity;

	gravity = projectile->GetFloat( "gravity" );
	return idVec3( 0, 0, -gravity );
}

/*
================
idProjectile::Event_Explode
================
*/
void idProjectile::Event_Explode()
{
	trace_t collision;

	memset( &collision, 0, sizeof( collision ) );
	collision.endAxis = GetPhysics()->GetAxis();
	collision.endpos = GetPhysics()->GetOrigin();
	collision.c.point = GetPhysics()->GetOrigin();
	collision.c.normal.Set( 0, 0, 1 );
	AddDefaultDamageEffect( collision, collision.c.normal );
	Explode( collision, NULL );
}

/*
================
idProjectile::Event_Fizzle
================
*/
void idProjectile::Event_Fizzle()
{
	Fizzle();
}

/*
================
idProjectile::Event_Touch
================
*/
void idProjectile::Event_Touch( idEntity* other, trace_t* trace )
{
	if( common->IsClient() )
	{
		return;
	}

	if( IsHidden() )
	{
		return;
	}

	// Projectiles do not collide with flags
	if( other->IsType( idItemTeam::Type ) )
	{
		return;
	}

	if( other != owner.GetEntity() )
	{
		trace_t collision;

		memset( &collision, 0, sizeof( collision ) );
		collision.endAxis = GetPhysics()->GetAxis();
		collision.endpos = GetPhysics()->GetOrigin();
		collision.c.point = GetPhysics()->GetOrigin();
		collision.c.normal.Set( 0, 0, 1 );
		AddDefaultDamageEffect( collision, collision.c.normal );
		Explode( collision, NULL );
	}
}

/*
================
idProjectile::CatchProjectile
================
*/
void idProjectile::CatchProjectile( idEntity* o, const char* reflectName )
{
	idEntity* prevowner = owner.GetEntity();

	owner = o;
	physicsObj.GetClipModel()->SetOwner( o );

	if( this->IsType( idGuidedProjectile::Type ) )
	{
		idGuidedProjectile* proj = static_cast<idGuidedProjectile*>( this );

		proj->SetEnemy( prevowner );
	}

	idStr s = spawnArgs.GetString( "def_damage" );
	s += reflectName;

	const idDict* damageDef = gameLocal.FindEntityDefDict( s, false );
	if( damageDef )
	{
		spawnArgs.Set( "def_damage", s );
	}
}

/*
================
idProjectile::GetProjectileState
================
*/
int idProjectile::GetProjectileState()
{

	return ( int )state;
}

/*
================
idProjectile::Event_CreateProjectile
================
*/
void idProjectile::Event_CreateProjectile( idEntity* owner, const idVec3& start, const idVec3& dir )
{
	Create( owner, start, dir );
}

/*
================
idProjectile::Event_LaunchProjectile
================
*/
void idProjectile::Event_LaunchProjectile( const idVec3& start, const idVec3& dir, const idVec3& pushVelocity )
{
	Launch( start, dir, pushVelocity );
}

/*
================
idProjectile::Event_SetGravity
================
*/
void idProjectile::Event_SetGravity( float gravity )
{
	idVec3 gravVec;

	gravVec = gameLocal.GetGravity();
	gravVec.NormalizeFast();
	physicsObj.SetGravity( gravVec * gravity );
}

/*
=================
idProjectile::ClientPredictionCollide
=================
*/
bool idProjectile::ClientPredictionCollide( idEntity* soundEnt, const idDict& projectileDef, const trace_t& collision, const idVec3& velocity, bool addDamageEffect )
{
	idEntity* ent;

	// remove projectile when a 'noimpact' surface is hit
	if( collision.c.material && ( collision.c.material->GetSurfaceFlags() & SURF_NOIMPACT ) )
	{
		return false;
	}

	// get the entity the projectile collided with
	ent = gameLocal.entities[ collision.c.entityNum ];
	if( ent == NULL )
	{
		return false;
	}

	// don't do anything if hitting a noclip player
	if( ent->IsType( idPlayer::Type ) && static_cast<idPlayer*>( ent )->noclip )
	{
		return false;
	}

	if( ent->IsType( idActor::Type ) || ( ent->IsType( idAFAttachment::Type ) && static_cast<const idAFAttachment*>( ent )->GetBody()->IsType( idActor::Type ) ) )
	{
		if( !projectileDef.GetBool( "detonate_on_actor" ) )
		{
			return false;
		}
	}
	else
	{
		if( !projectileDef.GetBool( "detonate_on_world" ) )
		{
			return false;
		}
	}

	// if the projectile causes a damage effect
	if( addDamageEffect && projectileDef.GetBool( "impact_damage_effect" ) )
	{
		// if the hit entity does not have a special damage effect
		if( !ent->spawnArgs.GetBool( "bleed" ) )
		{
			// predict damage effect
			DefaultDamageEffect( soundEnt, projectileDef, collision, velocity );
		}
	}
	return true;
}

/*
================
idProjectile::ClientThink
================
*/
void idProjectile::ClientThink( const int curTime, const float fraction, const bool predict )
{
	if( fl.skipReplication )
	{
		Think();
	}
	else
	{
		if( !renderEntity.hModel )
		{
			return;
		}
		InterpolatePhysicsOnly( fraction );
		Present();
		AddParticlesAndLight();
	}
}

/*
================
idProjectile::ClientPredictionThink
================
*/
void idProjectile::ClientPredictionThink()
{
	if( !renderEntity.hModel )
	{
		return;
	}
	Think();
}

/*
================
idProjectile::WriteToSnapshot
================
*/
void idProjectile::WriteToSnapshot( idBitMsg& msg ) const
{
	msg.WriteBits( owner.GetSpawnId(), 32 );
	msg.WriteBits( state, 3 );
	msg.WriteBits( fl.hidden, 1 );

	physicsObj.WriteToSnapshot( msg );
}

/*
================
idProjectile::ReadFromSnapshot
================
*/
void idProjectile::ReadFromSnapshot( const idBitMsg& msg )
{
	projectileState_t newState;

	owner.SetSpawnId( msg.ReadBits( 32 ) );
	//puncho start - F4-m1: a state the walk below can never reach (ReadBits gives -1 past the end of the message, and 5-7
	// are not states) spun the client forever, so the walk is skipped and the state kept. The bits are tested before the
	// cast, since -1 is outside the enum's range
	const int stateBits = msg.ReadBits( 3 );
	if( stateBits < SPAWNED || stateBits > EXPLODED )
	{
		static int badStateWarnings = 0;
		if( badStateWarnings < 8 )
		{
			badStateWarnings++;
			gameLocal.Warning( "idProjectile::ReadFromSnapshot: entity %d (%s) has projectile state %d, kept %d", entityNumber, GetEntityDefName(), stateBits, ( int )state );
		}
		newState = state;
	}
	else
	{
		newState = ( projectileState_t )stateBits;
	}
	//puncho end

	if( msg.ReadBits( 1 ) )
	{
		Hide();
	}
	else
	{
		Show();
	}

	while( state != newState )
	{
		switch( state )
		{
			case SPAWNED:
			{
				Create( owner.GetEntity(), vec3_origin, idVec3( 1, 0, 0 ) );
				break;
			}
			case CREATED:
			{
				// the right origin and direction are required if you want bullet traces
				Launch( vec3_origin, idVec3( 1, 0, 0 ), vec3_origin );
				break;
			}
			case LAUNCHED:
			{
				if( newState == FIZZLED )
				{
					Fizzle();
				}
				else
				{
					trace_t collision;
					memset( &collision, 0, sizeof( collision ) );
					collision.endAxis = GetPhysics()->GetAxis();
					collision.endpos = GetPhysics()->GetOrigin();
					collision.c.point = GetPhysics()->GetOrigin();
					collision.c.normal.Set( 0, 0, 1 );
					Explode( collision, NULL );
				}
				break;
			}
			case FIZZLED:
			case EXPLODED:
			{
				StopSound( SND_CHANNEL_BODY2, false );
				gameEdit->ParseSpawnArgsToRenderEntity( &spawnArgs, &renderEntity );
				renderEntity.entityFlags |= RE_FLAG_PROJECTILE;
				state = SPAWNED;
				break;
			}
		}
	}

	physicsObj.ReadFromSnapshot( msg );

	if( msg.HasChanged() )
	{
		UpdateVisuals();
	}
}

/*
================
idProjectile::ClientReceiveEvent
================
*/
bool idProjectile::ClientReceiveEvent( int event, int time, const idBitMsg& msg )
{
	trace_t collision;
	idVec3 velocity;

	switch( event )
	{
		case EVENT_DAMAGE_EFFECT:
		{
			memset( &collision, 0, sizeof( collision ) );
			collision.c.point[0] = msg.ReadFloat();
			collision.c.point[1] = msg.ReadFloat();
			collision.c.point[2] = msg.ReadFloat();
			collision.c.normal = msg.ReadDir( 24 );
			int index = gameLocal.ClientRemapDecl( DECL_MATERIAL, msg.ReadLong() );
			collision.c.material = ( index != -1 ) ? static_cast<const idMaterial*>( declManager->DeclByIndex( DECL_MATERIAL, index ) ) : NULL;
			velocity[0] = msg.ReadFloat( 5, 10 );
			velocity[1] = msg.ReadFloat( 5, 10 );
			velocity[2] = msg.ReadFloat( 5, 10 );
			DefaultDamageEffect( this, spawnArgs, collision, velocity );
			return true;
		}
		default:
		{
			return idEntity::ClientReceiveEvent( event, time, msg );
		}
	}
}


/*
========================
idProjectile::QueueToSimulate
========================
*/
void idProjectile::QueueToSimulate( int startTime )
{
	assert( common->IsMultiplayer() && common->IsServer() );

	for( int i = 0; i < MAX_SIMULATED_PROJECTILES; i++ )
	{
		if( projectilesToSimulate[i].projectile == NULL )
		{
			projectilesToSimulate[i].projectile = this;
			projectilesToSimulate[i].startTime = startTime;
			if( g_projectileDebug.GetBool() )
			{
				int delta = gameLocal.GetServerGameTimeMs() - startTime;
				idLib::Printf( "Simulating projectile %d. Approx %d delay.\n", GetEntityNumber(), delta );
			}
			return;
		}
	}

	if( simulationDropped++ == 0 )
	{
		idLib::Warning( "Unable to simulate more projectiles this frame" );
	}
}

/*
========================
idProjectile::SimulateProjectileFrame
========================
*/
void idProjectile::SimulateProjectileFrame( int msec, int endTime )
{
	idVec3 oldOrigin = GetPhysics()->GetOrigin();
	SJ_SeedProjFluidTrack( this, oldOrigin );

	if( state == LAUNCHED && !( thrust != 0.0f && endTime < thrust_end ) &&
		SJ_ShouldUseBouncingProjectile( this, &physicsObj ) )
	{
		SJ_StepBouncingProjectile( this, &physicsObj, msec );
	}
	else
	{
		GetPhysics()->Evaluate( msec, endTime );
	}
	SetOrigin( GetPhysics()->GetOrigin() );
	SetAxis( GetPhysics()->GetAxis() );

	if( StepFluidInteraction( oldOrigin, MS2SEC( Max( 1, msec ) ) ) )
	{
		return;
	}

	if( g_projectileDebug.GetBool() )
	{
		float delta = ( GetPhysics()->GetOrigin() - oldOrigin ).Length();
		idLib::Printf( "Simulated projectile %d. Delta: %.2f \n", GetEntityNumber(), delta );
		//clientGame->renderWorld->DebugLine( idColor::colorYellow, oldOrigin, GetPhysics()->GetOrigin(), 5000 );
	}
}

/*
========================
idProjectile::PostSimulate
========================
*/
void idProjectile::PostSimulate( int endTime )
{
	if( state == EXPLODED || state == FIZZLED )
	{
		// Already exploded. To see the explosion on the collision surface instead of
		// at the muzzle, don't set the deltas to the launch origin and axis.
		CreateDeltasFromOldOriginAndAxis( GetPhysics()->GetOrigin(), GetPhysics()->GetAxis() );
	}
	else
	{
		CreateDeltasFromOldOriginAndAxis( launchOrigin, launchAxis );
	}
}



/*
===============================================================================

	idGuidedProjectile

===============================================================================
*/

const idEventDef EV_SetEnemy( "setEnemy", "E" );

CLASS_DECLARATION( idProjectile, idGuidedProjectile )
EVENT( EV_SetEnemy,		idGuidedProjectile::Event_SetEnemy )
END_CLASS

/*
================
idGuidedProjectile::idGuidedProjectile
================
*/
idGuidedProjectile::idGuidedProjectile()
{
	enemy			= NULL;
	speed			= 0.0f;
	turn_max		= 0.0f;
	clamp_dist		= 0.0f;
	rndScale		= ang_zero;
	rndAng			= ang_zero;
	rndUpdateTime	= 0;
	angles			= ang_zero;
	burstMode		= false;
	burstDist		= 0;
	burstVelocity	= 0.0f;
	unGuided		= false;
}

/*
=================
idGuidedProjectile::~idGuidedProjectile
=================
*/
idGuidedProjectile::~idGuidedProjectile()
{
}

/*
================
idGuidedProjectile::Spawn
================
*/
void idGuidedProjectile::Spawn()
{
}

/*
================
idGuidedProjectile::Save
================
*/
void idGuidedProjectile::Save( idSaveGame* savefile ) const
{
	enemy.Save( savefile );
	savefile->WriteFloat( speed );
	savefile->WriteAngles( rndScale );
	savefile->WriteAngles( rndAng );
	savefile->WriteInt( rndUpdateTime );
	savefile->WriteFloat( turn_max );
	savefile->WriteFloat( clamp_dist );
	savefile->WriteAngles( angles );
	savefile->WriteBool( burstMode );
	savefile->WriteBool( unGuided );
	savefile->WriteFloat( burstDist );
	savefile->WriteFloat( burstVelocity );
}

/*
================
idGuidedProjectile::Restore
================
*/
void idGuidedProjectile::Restore( idRestoreGame* savefile )
{
	enemy.Restore( savefile );
	savefile->ReadFloat( speed );
	savefile->ReadAngles( rndScale );
	savefile->ReadAngles( rndAng );
	savefile->ReadInt( rndUpdateTime );
	savefile->ReadFloat( turn_max );
	savefile->ReadFloat( clamp_dist );
	savefile->ReadAngles( angles );
	savefile->ReadBool( burstMode );
	savefile->ReadBool( unGuided );
	savefile->ReadFloat( burstDist );
	savefile->ReadFloat( burstVelocity );
}


/*
================
idGuidedProjectile::GetSeekPos
================
*/
void idGuidedProjectile::GetSeekPos( idVec3& out )
{
	idEntity* enemyEnt = enemy.GetEntity();
	if( enemyEnt )
	{
		if( enemyEnt->IsType( idActor::Type ) )
		{
			out = static_cast<idActor*>( enemyEnt )->GetEyePosition();
			out.z -= 12.0f;
		}
		else
		{
			out = enemyEnt->GetPhysics()->GetOrigin();
		}
	}
	else
	{
		out = GetPhysics()->GetOrigin() + physicsObj.GetLinearVelocity() * 2.0f;
	}
}

/*
================
idGuidedProjectile::Think
================
*/
void idGuidedProjectile::Think()
{
	idVec3		dir;
	idVec3		seekPos;
	idVec3		velocity;
	idVec3		nose;
	idVec3		tmp;
	idMat3		axis;
	idAngles	dirAng;
	idAngles	diff;
	float		dist;
	float		frac;
	int			i;

	if( state == LAUNCHED && !unGuided )
	{

		GetSeekPos( seekPos );

		if( rndUpdateTime < gameLocal.time )
		{
			rndAng[ 0 ] = rndScale[ 0 ] * gameLocal.random.CRandomFloat();
			rndAng[ 1 ] = rndScale[ 1 ] * gameLocal.random.CRandomFloat();
			rndAng[ 2 ] = rndScale[ 2 ] * gameLocal.random.CRandomFloat();
			rndUpdateTime = gameLocal.time + 200;
		}

		nose = physicsObj.GetOrigin() + 10.0f * physicsObj.GetAxis()[0];

		dir = seekPos - nose;
		dist = dir.Normalize();
		dirAng = dir.ToAngles();

		// make it more accurate as it gets closer
		frac = dist / clamp_dist;
		if( frac > 1.0f )
		{
			frac = 1.0f;
		}

		diff = dirAng - angles + rndAng * frac;

		// clamp the to the max turn rate
		diff.Normalize180();
		for( i = 0; i < 3; i++ )
		{
			if( diff[ i ] > turn_max )
			{
				diff[ i ] = turn_max;
			}
			else if( diff[ i ] < -turn_max )
			{
				diff[ i ] = -turn_max;
			}
		}
		angles += diff;

		// make the visual model always points the dir we're traveling
		dir = angles.ToForward();
		velocity = dir * speed;

		if( burstMode && dist < burstDist )
		{
			unGuided = true;
			velocity *= burstVelocity;
		}

		physicsObj.SetLinearVelocity( velocity );

		// align z-axis of model with the direction
		axis = dir.ToMat3();
		tmp = axis[2];
		axis[2] = axis[0];
		axis[0] = -tmp;

		GetPhysics()->SetAxis( axis );
	}

	idProjectile::Think();
}

/*
=================
idGuidedProjectile::Launch
=================
*/
void idGuidedProjectile::Launch( const idVec3& start, const idVec3& dir, const idVec3& pushVelocity, const float timeSinceFire, const float launchPower, float dmgPower )
{
	idProjectile::Launch( start, dir, pushVelocity, timeSinceFire, launchPower, dmgPower );
	if( owner.GetEntity() )
	{
		if( owner.GetEntity()->IsType( idAI::Type ) )
		{
			enemy = static_cast<idAI*>( owner.GetEntity() )->GetEnemy();
		}
		else if( owner.GetEntity()->IsType( idPlayer::Type ) )
		{
			trace_t tr;
			idPlayer* player = static_cast<idPlayer*>( owner.GetEntity() );
			idVec3 start = player->GetEyePosition();
			idVec3 end = start + player->viewAxis[0] * 1000.0f;
			gameLocal.clip.TracePoint( tr, start, end, MASK_SHOT_RENDERMODEL | CONTENTS_BODY, owner.GetEntity() );
			if( tr.fraction < 1.0f )
			{
				enemy = gameLocal.GetTraceEntity( tr );
			}
			// ignore actors on the player's team
			if( enemy.GetEntity() == NULL || !enemy.GetEntity()->IsType( idActor::Type ) || ( static_cast<idActor*>( enemy.GetEntity() )->team == player->team ) )
			{
				enemy = player->EnemyWithMostHealth();
			}
		}
	}
	const idVec3& vel = physicsObj.GetLinearVelocity();
	angles = vel.ToAngles();
	speed = vel.Length();
	rndScale = spawnArgs.GetAngles( "random", "15 15 0" );
	turn_max = spawnArgs.GetFloat( "turn_max", "180" ) / com_engineHz_latched;
	clamp_dist = spawnArgs.GetFloat( "clamp_dist", "256" );
	burstMode = spawnArgs.GetBool( "burstMode" );
	unGuided = false;
	burstDist = spawnArgs.GetFloat( "burstDist", "64" );
	burstVelocity = spawnArgs.GetFloat( "burstVelocity", "1.25" );
	UpdateVisuals();
}

void idGuidedProjectile::SetEnemy( idEntity* ent )
{
	enemy = ent;
}
void idGuidedProjectile::Event_SetEnemy( idEntity* ent )
{
	SetEnemy( ent );
}

/*
===============================================================================

idSoulCubeMissile

===============================================================================
*/

CLASS_DECLARATION( idGuidedProjectile, idSoulCubeMissile )
END_CLASS

/*
================
idSoulCubeMissile::Spawn()
================
*/
void idSoulCubeMissile::Spawn()
{
	startingVelocity.Zero();
	endingVelocity.Zero();
	accelTime = 0.0f;
	launchTime = 0;
	killPhase = false;
	returnPhase = false;
	smokeKillTime = 0;
	smokeKill = NULL;
}

/*
=================
idSoulCubeMissile::~idSoulCubeMissile
=================
*/
idSoulCubeMissile::~idSoulCubeMissile()
{
}

/*
================
idSoulCubeMissile::Save
================
*/
void idSoulCubeMissile::Save( idSaveGame* savefile ) const
{
	savefile->WriteVec3( startingVelocity );
	savefile->WriteVec3( endingVelocity );
	savefile->WriteFloat( accelTime );
	savefile->WriteInt( launchTime );
	savefile->WriteBool( killPhase );
	savefile->WriteBool( returnPhase );
	savefile->WriteVec3( destOrg );
	savefile->WriteInt( orbitTime );
	savefile->WriteVec3( orbitOrg );
	savefile->WriteInt( smokeKillTime );
	savefile->WriteParticle( smokeKill );
}

/*
================
idSoulCubeMissile::Restore
================
*/
void idSoulCubeMissile::Restore( idRestoreGame* savefile )
{
	savefile->ReadVec3( startingVelocity );
	savefile->ReadVec3( endingVelocity );
	savefile->ReadFloat( accelTime );
	savefile->ReadInt( launchTime );
	savefile->ReadBool( killPhase );
	savefile->ReadBool( returnPhase );
	savefile->ReadVec3( destOrg );
	savefile->ReadInt( orbitTime );
	savefile->ReadVec3( orbitOrg );
	savefile->ReadInt( smokeKillTime );
	savefile->ReadParticle( smokeKill );
}

/*
================
idSoulCubeMissile::KillTarget
================
*/
void idSoulCubeMissile::KillTarget( const idVec3& dir )
{
	idEntity*	ownerEnt;
	const char*	smokeName;
	idActor*		act;

	ReturnToOwner();
	if( enemy.GetEntity() && enemy.GetEntity()->IsType( idActor::Type ) )
	{
		act = static_cast<idActor*>( enemy.GetEntity() );
		killPhase = true;
		orbitOrg = act->GetPhysics()->GetAbsBounds().GetCenter();
		orbitTime = gameLocal.time;
		smokeKillTime = 0;
		smokeName = spawnArgs.GetString( "smoke_kill" );
		if( *smokeName != '\0' )
		{
			smokeKill = static_cast<const idDeclParticle*>( declManager->FindType( DECL_PARTICLE, smokeName ) );
			smokeKillTime = gameLocal.time;
		}
		ownerEnt = owner.GetEntity();
		if( ( act->health > 0 ) && ownerEnt != NULL && ownerEnt->IsType( idPlayer::Type ) && ( ownerEnt->health > 0 ) && !act->spawnArgs.GetBool( "boss" ) )
		{
			static_cast<idPlayer*>( ownerEnt )->GiveHealthPool( act->health );
		}
		if( idEntity::MayDamageHere( act ) )	//puncho - MP-C7 (P0-M2): a client's cube kills on the server only
		{
			act->Damage( this, owner.GetEntity(), dir,  spawnArgs.GetString( "def_damage" ), 1.0f, INVALID_JOINT );
		}
		act->GetAFPhysics()->SetTimeScale( 0.25 );
		StartSound( "snd_explode", SND_CHANNEL_BODY, 0, false, NULL );
	}
}

/*
================
idSoulCubeMissile::Think
================
*/
void idSoulCubeMissile::Think()
{
	float		pct;
	idVec3		seekPos;
	idEntity*	ownerEnt;

	if( state == LAUNCHED )
	{
		if( killPhase )
		{
			// orbit the mob, cascading down
			if( gameLocal.time < orbitTime + 1500 )
			{
				if( !gameLocal.smokeParticles->EmitSmoke( smokeKill, smokeKillTime, gameLocal.random.CRandomFloat(), orbitOrg, mat3_identity, GetTimeGroup() /*_D3XP*/ ) )
				{
					smokeKillTime = gameLocal.time;
				}
			}
		}
		else
		{
			if( accelTime && gameLocal.time < launchTime + accelTime * 1000 )
			{
				pct = ( gameLocal.time - launchTime ) / ( accelTime * 1000 );
				speed = ( startingVelocity + ( startingVelocity + endingVelocity ) * pct ).Length();
			}
		}
		idGuidedProjectile::Think();
		GetSeekPos( seekPos );
		if( ( seekPos - physicsObj.GetOrigin() ).Length() < 32.0f )
		{
			if( returnPhase )
			{
				StopSound( SND_CHANNEL_ANY, false );
				StartSound( "snd_return", SND_CHANNEL_BODY2, 0, false, NULL );
				Hide();
				if( g_dynamicEmitterLights.GetBool() || renderLight.shader == NULL )
				{
					FreeLightDef();
					renderLight.lightRadius.Zero();
					lightEndTime = 0;
				}
				PostEventSec( &EV_Remove, 2.0f );

				ownerEnt = owner.GetEntity();
				if( ownerEnt != NULL && ownerEnt->IsType( idPlayer::Type ) )
				{
					static_cast<idPlayer*>( ownerEnt )->SetSoulCubeProjectile( NULL );
				}

				state = FIZZLED;
			}
			else if( !killPhase )
			{
				KillTarget( physicsObj.GetAxis()[0] );
			}
		}
	}
}

/*
================
idSoulCubeMissile::GetSeekPos
================
*/
void idSoulCubeMissile::GetSeekPos( idVec3& out )
{
	if( returnPhase && owner.GetEntity() && owner.GetEntity()->IsType( idActor::Type ) )
	{
		idActor* act = static_cast<idActor*>( owner.GetEntity() );
		out = act->GetEyePosition();
		return;
	}
	if( destOrg != vec3_zero )
	{
		out = destOrg;
		return;
	}
	idGuidedProjectile::GetSeekPos( out );
}


/*
================
idSoulCubeMissile::Event_ReturnToOwner
================
*/
void idSoulCubeMissile::ReturnToOwner()
{
	speed *= 0.65f;
	killPhase = false;
	returnPhase = true;
	smokeFlyTime = 0;
}


/*
=================
idSoulCubeMissile::Launch
=================
*/
void idSoulCubeMissile::Launch( const idVec3& start, const idVec3& dir, const idVec3& pushVelocity, const float timeSinceFire, const float launchPower, float dmgPower )
{
	idVec3		newStart;
	idVec3		offs;
	idEntity*	ownerEnt;

	// push it out a little
	newStart = start + dir * spawnArgs.GetFloat( "launchDist" );
	offs = spawnArgs.GetVector( "launchOffset", "0 0 -4" );
	newStart += offs;
	idGuidedProjectile::Launch( newStart, dir, pushVelocity, timeSinceFire, launchPower, dmgPower );
	if( enemy.GetEntity() == NULL || !enemy.GetEntity()->IsType( idActor::Type ) )
	{
		destOrg = start + dir * 256.0f;
	}
	else
	{
		destOrg.Zero();
	}
	physicsObj.SetClipMask( 0 ); // never collide.. think routine will decide when to detonate
	startingVelocity = spawnArgs.GetVector( "startingVelocity", "15 0 0" );
	endingVelocity = spawnArgs.GetVector( "endingVelocity", "1500 0 0" );
	accelTime = spawnArgs.GetFloat( "accelTime", "5" );
	physicsObj.SetLinearVelocity( startingVelocity.Length() * physicsObj.GetAxis()[2] );
	launchTime = gameLocal.time;
	killPhase = false;
	UpdateVisuals();

	ownerEnt = owner.GetEntity();
	if( ownerEnt != NULL && ownerEnt->IsType( idPlayer::Type ) )
	{
		static_cast<idPlayer*>( ownerEnt )->SetSoulCubeProjectile( this );
	}

}


/*
===============================================================================

idBFGProjectile

===============================================================================
*/
const idEventDef EV_RemoveBeams( "<removeBeams>", NULL );

CLASS_DECLARATION( idProjectile, idBFGProjectile )
EVENT( EV_RemoveBeams,		idBFGProjectile::Event_RemoveBeams )
END_CLASS


/*
=================
idBFGProjectile::idBFGProjectile
=================
*/
idBFGProjectile::idBFGProjectile()
{
	memset( &secondModel, 0, sizeof( secondModel ) );
	secondModelDefHandle = -1;
	nextDamageTime = 0;
}

/*
=================
idBFGProjectile::~idBFGProjectile
=================
*/
idBFGProjectile::~idBFGProjectile()
{
	FreeBeams();

	if( secondModelDefHandle >= 0 )
	{
		gameRenderWorld->FreeEntityDef( secondModelDefHandle );
		secondModelDefHandle = -1;
	}
}

/*
================
idBFGProjectile::Spawn
================
*/
void idBFGProjectile::Spawn()
{
	beamTargets.Clear();
	memset( &secondModel, 0, sizeof( secondModel ) );
	secondModelDefHandle = -1;
	const char* temp = spawnArgs.GetString( "model_two" );
	if( temp != NULL && *temp != '\0' )
	{
		secondModel.hModel = renderModelManager->FindModel( temp );
		secondModel.bounds = secondModel.hModel->Bounds( &secondModel );
		secondModel.shaderParms[ SHADERPARM_RED ] =
			secondModel.shaderParms[ SHADERPARM_GREEN ] =
				secondModel.shaderParms[ SHADERPARM_BLUE ] =
					secondModel.shaderParms[ SHADERPARM_ALPHA ] = 1.0f;
		secondModel.noSelfShadow = true;
		secondModel.noShadow = true;
		secondModel.entityFlags |= RE_FLAG_PROJECTILE;
	}
	nextDamageTime = 0;
	damageFreq = NULL;
}

/*
================
idBFGProjectile::Save
================
*/
void idBFGProjectile::Save( idSaveGame* savefile ) const
{
	int i;

	savefile->WriteInt( beamTargets.Num() );
	for( i = 0; i < beamTargets.Num(); i++ )
	{
		beamTargets[i].target.Save( savefile );
		savefile->WriteRenderEntity( beamTargets[i].renderEntity );
		savefile->WriteRenderHandle( beamTargets[i].modelDefHandle, "idBFGProjectile::beamTargets.modelDefHandle" );	//puncho - saves (P1-m10b)
	}

	savefile->WriteRenderEntity( secondModel );
	savefile->WriteRenderHandle( secondModelDefHandle, "idBFGProjectile::secondModelDefHandle" );	//puncho - saves (P1-m10b)
	savefile->WriteInt( nextDamageTime );
	savefile->WriteString( damageFreq );
}

/*
================
idBFGProjectile::Restore
================
*/
void idBFGProjectile::Restore( idRestoreGame* savefile )
{
	int i, num;

	savefile->ReadInt( num );
	beamTargets.SetNum( num );
	for( i = 0; i < num; i++ )
	{
		beamTargets[i].target.Restore( savefile );
		savefile->ReadRenderEntity( beamTargets[i].renderEntity );
		savefile->ReadRenderHandle( beamTargets[i].modelDefHandle, "idBFGProjectile::beamTargets.modelDefHandle" );	//puncho - saves (P1-m10b)

		beamTargets[i].renderEntity.entityFlags |= RE_FLAG_PROJECTILE;
		if( beamTargets[i].modelDefHandle >= 0 )
		{
			beamTargets[i].modelDefHandle = gameRenderWorld->AddEntityDef( &beamTargets[i].renderEntity );
		}
	}

	savefile->ReadRenderEntity( secondModel );
	savefile->ReadRenderHandle( secondModelDefHandle, "idBFGProjectile::secondModelDefHandle" );	//puncho - saves (P1-m10b)
	savefile->ReadInt( nextDamageTime );
	savefile->ReadString( damageFreq );

	secondModel.entityFlags |= RE_FLAG_PROJECTILE;
	if( secondModelDefHandle >= 0 )
	{
		secondModelDefHandle = gameRenderWorld->AddEntityDef( &secondModel );
	}
}

/*
=================
idBFGProjectile::FreeBeams
=================
*/
void idBFGProjectile::FreeBeams()
{
	for( int i = 0; i < beamTargets.Num(); i++ )
	{
		if( beamTargets[i].modelDefHandle >= 0 )
		{
			gameRenderWorld->FreeEntityDef( beamTargets[i].modelDefHandle );
			beamTargets[i].modelDefHandle = -1;
		}
	}

	idPlayer* player = gameLocal.GetLocalPlayer();
	if( player )
	{
		player->playerView.EnableBFGVision( false );
	}
}

/*
================
idBFGProjectile::Think
================
*/
void idBFGProjectile::Think()
{
	if( state == LAUNCHED )
	{

		// update beam targets
		for( int i = 0; i < beamTargets.Num(); i++ )
		{
			if( beamTargets[i].target.GetEntity() == NULL )
			{
				continue;
			}
			idPlayer* player = ( beamTargets[i].target.GetEntity()->IsType( idPlayer::Type ) ) ? static_cast<idPlayer*>( beamTargets[i].target.GetEntity() ) : NULL;
			// Major hack for end boss.  :(
			idAnimatedEntity*	beamEnt;
			idVec3				org;
			bool				forceDamage = false;

			beamEnt = static_cast<idAnimatedEntity*>( beamTargets[i].target.GetEntity() );
			if( !idStr::Cmp( beamEnt->GetEntityDefName(), "monster_boss_d3xp_maledict" ) )
			{
				SetTimeState	ts( beamEnt->GetTimeGroup() );
				idMat3			temp;
				jointHandle_t	bodyJoint;

				bodyJoint = beamEnt->GetAnimator()->GetJointHandle( "Chest1" );
				beamEnt->GetJointWorldTransform( bodyJoint, gameLocal.time, org, temp );

				forceDamage = true;
			}
			else
			{
				org = beamEnt->GetPhysics()->GetAbsBounds().GetCenter();
			}
			beamTargets[i].renderEntity.origin = GetPhysics()->GetOrigin();
			beamTargets[i].renderEntity.shaderParms[ SHADERPARM_BEAM_END_X ] = org.x;
			beamTargets[i].renderEntity.shaderParms[ SHADERPARM_BEAM_END_Y ] = org.y;
			beamTargets[i].renderEntity.shaderParms[ SHADERPARM_BEAM_END_Z ] = org.z;
			beamTargets[i].renderEntity.shaderParms[ SHADERPARM_RED ] =
				beamTargets[i].renderEntity.shaderParms[ SHADERPARM_GREEN ] =
					beamTargets[i].renderEntity.shaderParms[ SHADERPARM_BLUE ] =
						beamTargets[i].renderEntity.shaderParms[ SHADERPARM_ALPHA ] = 1.0f;
			if( gameLocal.time > nextDamageTime )
			{
				bool bfgVision = true;
				if( damageFreq && *( const char* )damageFreq && beamTargets[i].target.GetEntity() && ( forceDamage || beamTargets[i].target.GetEntity()->CanDamage( GetPhysics()->GetOrigin(), org ) ) )
				{
					org = beamTargets[i].target.GetEntity()->GetPhysics()->GetOrigin() - GetPhysics()->GetOrigin();
					org.Normalize();
					if( idEntity::MayDamageHere( beamTargets[i].target.GetEntity() ) )	//puncho - MP-C7 (P0-M2): a client's beam damages players only
					{
						beamTargets[i].target.GetEntity()->Damage( this, owner.GetEntity(), org, damageFreq, ( damagePower ) ? damagePower : 1.0f, INVALID_JOINT );
					}
				}
				else
				{
					beamTargets[i].renderEntity.shaderParms[ SHADERPARM_RED ] =
						beamTargets[i].renderEntity.shaderParms[ SHADERPARM_GREEN ] =
							beamTargets[i].renderEntity.shaderParms[ SHADERPARM_BLUE ] =
								beamTargets[i].renderEntity.shaderParms[ SHADERPARM_ALPHA ] = 0.0f;
					bfgVision = false;
				}
				if( player )
				{
					player->playerView.EnableBFGVision( bfgVision );
				}
				nextDamageTime = gameLocal.time + BFG_DAMAGE_FREQUENCY;
			}
			gameRenderWorld->UpdateEntityDef( beamTargets[i].modelDefHandle, &beamTargets[i].renderEntity );
		}

		if( secondModelDefHandle >= 0 )
		{
			secondModel.origin = GetPhysics()->GetOrigin();
			gameRenderWorld->UpdateEntityDef( secondModelDefHandle, &secondModel );
		}

		idAngles ang;

		ang.pitch = ( gameLocal.time & 4095 ) * 360.0f / -4096.0f;
		ang.yaw = ang.pitch;
		ang.roll = 0.0f;
		SetAngles( ang );

		ang.pitch = ( gameLocal.time & 2047 ) * 360.0f / -2048.0f;
		ang.yaw = ang.pitch;
		ang.roll = 0.0f;
		secondModel.axis = ang.ToMat3();

		UpdateVisuals();
	}

	idProjectile::Think();
}

/*
=================
idBFGProjectile::Launch
=================
*/
void idBFGProjectile::Launch( const idVec3& start, const idVec3& dir, const idVec3& pushVelocity, const float timeSinceFire, const float power, const float dmgPower )
{
	idProjectile::Launch( start, dir, pushVelocity, 0.0f, power, dmgPower );

	// dmgPower * radius is the target acquisition area
	// acquisition should make sure that monsters are not dormant
	// which will cut down on hitting monsters not actively fighting
	// but saves on the traces making sure they are visible
	// damage is not applied until the projectile explodes

	idEntity* 	ent;
	int			numListedEntities;
	idBounds	bounds;
	idVec3		damagePoint;

	float radius;
	spawnArgs.GetFloat( "damageRadius", "512", radius );
	bounds = idBounds( GetPhysics()->GetOrigin() ).Expand( radius );

	float beamWidth = spawnArgs.GetFloat( "beam_WidthFly" );
	const char* skin = spawnArgs.GetString( "skin_beam" );

	memset( &secondModel, 0, sizeof( secondModel ) );
	secondModelDefHandle = -1;
	const char* temp = spawnArgs.GetString( "model_two" );
	if( temp != NULL && *temp != '\0' )
	{
		secondModel.hModel = renderModelManager->FindModel( temp );
		secondModel.bounds = secondModel.hModel->Bounds( &secondModel );
		secondModel.shaderParms[ SHADERPARM_RED ] =
			secondModel.shaderParms[ SHADERPARM_GREEN ] =
				secondModel.shaderParms[ SHADERPARM_BLUE ] =
					secondModel.shaderParms[ SHADERPARM_ALPHA ] = 1.0f;
		secondModel.noSelfShadow = true;
		secondModel.noShadow = true;
		secondModel.entityFlags |= RE_FLAG_PROJECTILE;
		secondModel.origin = GetPhysics()->GetOrigin();
		secondModel.axis = GetPhysics()->GetAxis();
		secondModelDefHandle = gameRenderWorld->AddEntityDef( &secondModel );
	}

	idVec3 delta( 15.0f, 15.0f, 15.0f );
	//physicsObj.SetAngularExtrapolation( extrapolation_t(EXTRAPOLATION_LINEAR|EXTRAPOLATION_NOSTOP), gameLocal.time, 0, physicsObj.GetAxis().ToAngles(), delta, ang_zero );

	// get all entities touching the bounds
	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	idScratchScope scratch( "idBFGProjectile::Launch" );
	idEntity** entityList = scratch.Alloc< idEntity* >( MAX_GENTITIES );
	numListedEntities = gameLocal.clip.EntitiesTouchingBounds( bounds, CONTENTS_BODY, entityList, MAX_GENTITIES );
	scratch.Trim( entityList, numListedEntities );
	//puncho end
	for( int e = 0; e < numListedEntities; e++ )
	{
		ent = entityList[ e ];
		assert( ent );

		if( ent == this || ent == owner.GetEntity() || ent->IsHidden() || !ent->IsActive() || !ent->fl.takedamage || ent->health <= 0 || !ent->IsType( idActor::Type ) )
		{
			continue;
		}

		if( !ent->CanDamage( GetPhysics()->GetOrigin(), damagePoint ) )
		{
			continue;
		}

		if( ent->IsType( idPlayer::Type ) )
		{
			idPlayer* player = static_cast<idPlayer*>( ent );
			player->playerView.EnableBFGVision( true );
		}

		beamTarget_t bt;
		memset( &bt.renderEntity, 0, sizeof( renderEntity_t ) );
		bt.renderEntity.origin = GetPhysics()->GetOrigin();
		bt.renderEntity.axis = GetPhysics()->GetAxis();
		bt.renderEntity.shaderParms[ SHADERPARM_BEAM_WIDTH ] = beamWidth;
		bt.renderEntity.shaderParms[ SHADERPARM_RED ] = 1.0f;
		bt.renderEntity.shaderParms[ SHADERPARM_GREEN ] = 1.0f;
		bt.renderEntity.shaderParms[ SHADERPARM_BLUE ] = 1.0f;
		bt.renderEntity.shaderParms[ SHADERPARM_ALPHA ] = 1.0f;
		bt.renderEntity.shaderParms[ SHADERPARM_DIVERSITY] = gameLocal.random.CRandomFloat() * 0.75;
		bt.renderEntity.hModel = renderModelManager->FindModel( "_beam" );
		bt.renderEntity.callback = NULL;
		bt.renderEntity.numJoints = 0;
		bt.renderEntity.joints = NULL;
		bt.renderEntity.poseSortKey = 0;
		bt.renderEntity.poseVersionPtr = NULL;
		bt.renderEntity.poseVersion = 0;
		bt.renderEntity.bounds.Clear();
		bt.renderEntity.customSkin = declManager->FindSkin( skin );
		bt.renderEntity.entityFlags |= RE_FLAG_PROJECTILE;
		bt.target = ent;
		bt.modelDefHandle = gameRenderWorld->AddEntityDef( &bt.renderEntity );
		beamTargets.Append( bt );
	}

	// Major hack for end boss.  :(
	idAnimatedEntity* maledict = static_cast<idAnimatedEntity*>( gameLocal.FindEntity( "monster_boss_d3xp_maledict_1" ) );

	if( maledict )
	{
		SetTimeState	ts( maledict->GetTimeGroup() );

		idVec3			realPoint;
		idMat3			temp;
		float			dist;
		jointHandle_t	bodyJoint;

		bodyJoint = maledict->GetAnimator()->GetJointHandle( "Chest1" );
		maledict->GetJointWorldTransform( bodyJoint, gameLocal.time, realPoint, temp );

		dist = idVec3( realPoint - GetPhysics()->GetOrigin() ).Length();

		if( dist < radius )
		{
			beamTarget_t bt;
			memset( &bt.renderEntity, 0, sizeof( renderEntity_t ) );
			bt.renderEntity.origin = GetPhysics()->GetOrigin();
			bt.renderEntity.axis = GetPhysics()->GetAxis();
			bt.renderEntity.shaderParms[ SHADERPARM_BEAM_WIDTH ] = beamWidth;
			bt.renderEntity.shaderParms[ SHADERPARM_RED ] = 1.0f;
			bt.renderEntity.shaderParms[ SHADERPARM_GREEN ] = 1.0f;
			bt.renderEntity.shaderParms[ SHADERPARM_BLUE ] = 1.0f;
			bt.renderEntity.shaderParms[ SHADERPARM_ALPHA ] = 1.0f;
			bt.renderEntity.shaderParms[ SHADERPARM_DIVERSITY] = gameLocal.random.CRandomFloat() * 0.75;
			bt.renderEntity.hModel = renderModelManager->FindModel( "_beam" );
			bt.renderEntity.callback = NULL;
			bt.renderEntity.numJoints = 0;
			bt.renderEntity.joints = NULL;
			bt.renderEntity.poseSortKey = 0;
			bt.renderEntity.poseVersionPtr = NULL;
			bt.renderEntity.poseVersion = 0;
			bt.renderEntity.bounds.Clear();
			bt.renderEntity.customSkin = declManager->FindSkin( skin );
			bt.renderEntity.entityFlags |= RE_FLAG_PROJECTILE;
			bt.target = maledict;
			bt.modelDefHandle = gameRenderWorld->AddEntityDef( &bt.renderEntity );
			beamTargets.Append( bt );

			numListedEntities++;
		}
	}

	if( numListedEntities )
	{
		StartSound( "snd_beam", SND_CHANNEL_BODY2, 0, false, NULL );
	}
	damageFreq = spawnArgs.GetString( "def_damageFreq" );
	nextDamageTime = gameLocal.time + BFG_DAMAGE_FREQUENCY;
	UpdateVisuals();
}

/*
================
idProjectile::Event_RemoveBeams
================
*/
void idBFGProjectile::Event_RemoveBeams()
{
	FreeBeams();
	UpdateVisuals();
}

/*
================
idProjectile::Explode
================
*/
void idBFGProjectile::Explode( const trace_t& collision, idEntity* ignore )
{
	int			i;
	idVec3		dmgPoint;
	idVec3		dir;
	float		beamWidth;
	float		damageScale;
	const char* damage;
	idPlayer* 	player;
	idEntity* 	ownerEnt;

	ownerEnt = owner.GetEntity();
	if( ownerEnt != NULL && ownerEnt->IsType( idPlayer::Type ) )
	{
		player = static_cast< idPlayer* >( ownerEnt );
	}
	else
	{
		player = NULL;
	}

	beamWidth = spawnArgs.GetFloat( "beam_WidthExplode" );
	damage = spawnArgs.GetString( "def_damage" );

	for( i = 0; i < beamTargets.Num(); i++ )
	{
		if( ( beamTargets[i].target.GetEntity() == NULL ) || ( ownerEnt == NULL ) )
		{
			continue;
		}

		if( !beamTargets[i].target.GetEntity()->CanDamage( GetPhysics()->GetOrigin(), dmgPoint ) )
		{
			continue;
		}

		beamTargets[i].renderEntity.shaderParms[SHADERPARM_BEAM_WIDTH] = beamWidth;

		// if the hit entity takes damage
		if( damagePower )
		{
			damageScale = damagePower;
		}
		else
		{
			damageScale = 1.0f;
		}

		// if the projectile owner is a player
		if( player )
		{
			// if the projectile hit an actor
			if( beamTargets[i].target.GetEntity()->IsType( idActor::Type ) )
			{
				player->SetLastHitTime( gameLocal.time );
				player->AddProjectileHits( 1 );
				damageScale *= player->PowerUpModifier( PROJECTILE_DAMAGE );
			}
		}

		//puncho - MP-C7 (P0-M2): on a client nothing here: players are excluded by entity number, everything else by MayDamageHere
		if( damage[0] && ( beamTargets[i].target.GetEntity()->entityNumber > gameLocal.numClients - 1 ) && idEntity::MayDamageHere( beamTargets[i].target.GetEntity() ) )
		{
			dir = beamTargets[i].target.GetEntity()->GetPhysics()->GetOrigin() - GetPhysics()->GetOrigin();
			dir.Normalize();
			beamTargets[i].target.GetEntity()->Damage( this, ownerEnt, dir, damage, damageScale, ( collision.c.id < 0 ) ? CLIPMODEL_ID_TO_JOINT_HANDLE( collision.c.id ) : INVALID_JOINT );
		}
	}

	if( secondModelDefHandle >= 0 )
	{
		gameRenderWorld->FreeEntityDef( secondModelDefHandle );
		secondModelDefHandle = -1;
	}

	if( ignore == NULL )
	{
		projectileFlags.noSplashDamage = true;
	}

	if( !common->IsClient() || fl.skipReplication )
	{
		if( ignore != NULL )
		{
			PostEventMS( &EV_RemoveBeams, 750 );
		}
		else
		{
			PostEventMS( &EV_RemoveBeams, 0 );
		}
	}

	return idProjectile::Explode( collision, ignore );
}


/*
===============================================================================

	idDebris

===============================================================================
*/

CLASS_DECLARATION( idEntity, idDebris )
EVENT( EV_Explode,			idDebris::Event_Explode )
EVENT( EV_Fizzle,			idDebris::Event_Fizzle )
END_CLASS

/*
================
idDebris::Spawn
================
*/
void idDebris::Spawn()
{
	owner = NULL;
	// Unlaunched debris can be saved too; physics teardown needs its owning entity.
	physicsObj.SetSelf( this );
	smokeFly = NULL;
	smokeFlyTime = 0;
}

/*
================
idDebris::Create
================
*/
void idDebris::Create( idEntity* owner, const idVec3& start, const idMat3& axis )
{
	Unbind();
	GetPhysics()->SetOrigin( start );
	GetPhysics()->SetAxis( axis );
	GetPhysics()->SetContents( 0 );
	this->owner = owner;
	smokeFly = NULL;
	smokeFlyTime = 0;
	sndBounce = NULL;
	noGrab = true;
	UpdateVisuals();
}

/*
=================
idDebris::idDebris
=================
*/
idDebris::idDebris()
{
	owner = NULL;
	smokeFly = NULL;
	smokeFlyTime = 0;
	sndBounce = NULL;
}

/*
=================
idDebris::~idDebris
=================
*/
idDebris::~idDebris()
{
	SJ_ReleaseLightRigidBody( &physicsObj );
}

/*
=================
idDebris::Save
=================
*/
void idDebris::Save( idSaveGame* savefile ) const
{
	owner.Save( savefile );

	savefile->WriteStaticObject( physicsObj );

	savefile->WriteParticle( smokeFly );
	savefile->WriteInt( smokeFlyTime );
	savefile->WriteSoundShader( sndBounce );
}

/*
=================
idDebris::Restore
=================
*/
void idDebris::Restore( idRestoreGame* savefile )
{
	owner.Restore( savefile );

	savefile->ReadStaticObject( physicsObj );
	// Older unlaunched debris saves may contain a NULL physics owner.
	physicsObj.SetSelf( this );
	//puncho - entity budgets (P2 review): only Launch gives physicsObj a clip model and makes it current; an unlaunched
	// debris keeps the defaultPhysicsObj idEntity::Restore relinked, or its physics would be an uninitialised body
	if( physicsObj.GetClipModel() != NULL )
	{
		RestorePhysics( &physicsObj );
	}

	savefile->ReadParticle( smokeFly );
	savefile->ReadInt( smokeFlyTime );
	savefile->ReadSoundShader( sndBounce );
}

/*
=================
idDebris::Launch
=================
*/
void idDebris::Launch()
{
	float		fuse;
	idVec3		velocity;
	idAngles	angular_velocity;
	float		linear_friction;
	float		angular_friction;
	float		contact_friction;
	float		bounce;
	float		mass;
	float		gravity;
	idVec3		gravVec;
	bool		randomVelocity;
	idMat3		axis;

	renderEntity.shaderParms[ SHADERPARM_TIMEOFFSET ] = -MS2SEC( gameLocal.time );

	spawnArgs.GetVector( "velocity", "0 0 0", velocity );
	spawnArgs.GetAngles( "angular_velocity", "0 0 0", angular_velocity );

	linear_friction		= spawnArgs.GetFloat( "linear_friction" );
	angular_friction	= spawnArgs.GetFloat( "angular_friction" );
	contact_friction	= spawnArgs.GetFloat( "contact_friction" );
	bounce				= spawnArgs.GetFloat( "bounce" );
	mass				= spawnArgs.GetFloat( "mass" );
	gravity				= spawnArgs.GetFloat( "gravity" );
	fuse				= spawnArgs.GetFloat( "fuse" );
	randomVelocity		= spawnArgs.GetBool( "random_velocity" );

	if( mass <= 0 )
	{
		gameLocal.Error( "Invalid mass on '%s'\n", GetEntityDefName() );
	}

	if( randomVelocity )
	{
		velocity.x *= gameLocal.random.RandomFloat() + 0.5f;
		velocity.y *= gameLocal.random.RandomFloat() + 0.5f;
		velocity.z *= gameLocal.random.RandomFloat() + 0.5f;
	}

	if( health )
	{
		fl.takedamage = true;
	}

	gravVec = gameLocal.GetGravity();
	gravVec.NormalizeFast();
	axis = GetPhysics()->GetAxis();

	Unbind();

	physicsObj.SetSelf( this );

	// check if a clip model is set
	const char* clipModelName;
	idTraceModel trm;
	spawnArgs.GetString( "clipmodel", "", &clipModelName );
	if( !clipModelName[0] )
	{
		clipModelName = spawnArgs.GetString( "model" );		// use the visual model
	}

	// load the trace model
	const idStr scaledClipModel = ScaledCollisionModelName( clipModelName );
	if( !collisionModelManager->TrmFromModel( scaledClipModel.c_str(), trm ) )
	{
		// default to a box
		idBounds clipBounds = renderEntity.bounds;
		if( HasModelScale() )
		{
			for( int k = 0; k < 3; k++ )
			{
				clipBounds[0][k] *= GetModelScale()[k];
				clipBounds[1][k] *= GetModelScale()[k];
			}
		}
		physicsObj.SetClipBox( clipBounds, 1.0f );
	}
	else
	{
		physicsObj.SetClipModel( new( TAG_PHYSICS_CLIP_ENTITY ) idClipModel( trm ), 1.0f );
	}

	physicsObj.GetClipModel()->SetOwner( owner.GetEntity() );
	physicsObj.SetMass( mass );
	physicsObj.SetFriction( linear_friction, angular_friction, contact_friction );
	if( contact_friction == 0.0f )
	{
		physicsObj.NoContact();
	}
	physicsObj.SetBouncyness( bounce );
	physicsObj.SetGravity( gravVec * gravity );
	physicsObj.SetContents( 0 );
	physicsObj.SetClipMask( MASK_SOLID | CONTENTS_MOVEABLECLIP );
	physicsObj.SetLinearVelocity( axis[ 0 ] * velocity[ 0 ] + axis[ 1 ] * velocity[ 1 ] + axis[ 2 ] * velocity[ 2 ] );
	physicsObj.SetAngularVelocity( angular_velocity.ToAngularVelocity() * axis );
	physicsObj.SetOrigin( GetPhysics()->GetOrigin() );
	physicsObj.SetAxis( axis );
	SetPhysics( &physicsObj );

	if( !common->IsClient() )
	{
		if( fuse <= 0 )
		{
			// run physics for 1 second
			RunPhysics();
			PostEventMS( &EV_Remove, 0 );
		}
		else if( spawnArgs.GetBool( "detonate_on_fuse" ) )
		{
			if( fuse < 0.0f )
			{
				fuse = 0.0f;
			}
			RunPhysics();
			PostEventSec( &EV_Explode, fuse );
		}
		else
		{
			if( fuse < 0.0f )
			{
				fuse = 0.0f;
			}
			PostEventSec( &EV_Fizzle, fuse );
		}
	}

	StartSound( "snd_fly", SND_CHANNEL_BODY, 0, false, NULL );

	smokeFly = NULL;
	smokeFlyTime = 0;
	const char* smokeName = spawnArgs.GetString( "smoke_fly" );
	if( *smokeName != '\0' )
	{
		smokeFly = static_cast<const idDeclParticle*>( declManager->FindType( DECL_PARTICLE, smokeName ) );
		smokeFlyTime = gameLocal.time;
		gameLocal.smokeParticles->EmitSmoke( smokeFly, smokeFlyTime, gameLocal.random.CRandomFloat(), GetPhysics()->GetOrigin(), GetPhysics()->GetAxis(), GetTimeGroup() /*_D3XP*/ );
	}

	const char* sndName = spawnArgs.GetString( "snd_bounce" );
	if( *sndName != '\0' )
	{
		sndBounce = declManager->FindSound( sndName );
	}

	UpdateVisuals();
}

/*
================
idDebris::Think
================
*/
void idDebris::Think()
{
	const bool useLightDebris = SJ_LightDebrisActive() && GetPhysics() == &physicsObj && GetBindMaster() == NULL;
	if( useLightDebris && physicsObj.IsAtRest() )
	{
		if( SJ_CheckLightRigidSupport( &physicsObj ) )
		{
			BecomeInactive( TH_THINK );
		}
		else if( !SJ_LightRigidHasNonWorldSupport( &physicsObj ) && smokeFlyTime == 0 )
		{
			BecomeInactive( TH_THINK );
		}
	}

	// run physics
	if( useLightDebris )
	{
		if( !physicsObj.IsAtRest() &&
			SJ_StepLightRigidBody( this, &physicsObj, gameLocal.time - gameLocal.previousTime, true ) )
		{
			UpdateVisuals();
		}
	}
	else
	{
		RunPhysics();
	}
	Present();

	if( smokeFly && smokeFlyTime )
	{
		if( !gameLocal.smokeParticles->EmitSmoke( smokeFly, smokeFlyTime, gameLocal.random.CRandomFloat(), GetPhysics()->GetOrigin(), GetPhysics()->GetAxis(), GetTimeGroup() /*_D3XP*/ ) )
		{
			smokeFlyTime = 0;
		}
	}
}

/*
================
idDebris::Killed
================
*/
void idDebris::Killed( idEntity* inflictor, idEntity* attacker, int damage, const idVec3& dir, int location )
{
	if( spawnArgs.GetBool( "detonate_on_death" ) )
	{
		Explode();
	}
	else
	{
		Fizzle();
	}
}

/*
=================
idDebris::Collide
=================
*/
bool idDebris::Collide( const trace_t& collision, const idVec3& velocity )
{
	if( sndBounce != NULL )
	{
		StartSoundShader( sndBounce, SND_CHANNEL_BODY, 0, false, NULL );
	}
	sndBounce = NULL;
	return false;
}


/*
================
idDebris::Fizzle
================
*/
void idDebris::Fizzle()
{
	if( IsHidden() )
	{
		// already exploded
		return;
	}

	StopSound( SND_CHANNEL_ANY, false );
	StartSound( "snd_fizzle", SND_CHANNEL_BODY, 0, false, NULL );

	// fizzle FX
	const char* smokeName = spawnArgs.GetString( "smoke_fuse" );
	if( *smokeName != '\0' )
	{
		smokeFly = static_cast<const idDeclParticle*>( declManager->FindType( DECL_PARTICLE, smokeName ) );
		smokeFlyTime = gameLocal.time;
		gameLocal.smokeParticles->EmitSmoke( smokeFly, smokeFlyTime, gameLocal.random.CRandomFloat(), GetPhysics()->GetOrigin(), GetPhysics()->GetAxis(), GetTimeGroup() /*_D3XP*/ );
	}

	fl.takedamage = false;
	SJ_ReleaseLightRigidBody( &physicsObj );
	physicsObj.SetContents( 0 );
	physicsObj.PutToRest();

	Hide();

	if( common->IsClient() && !fl.skipReplication )
	{
		return;
	}

	CancelEvents( &EV_Fizzle );
	PostEventMS( &EV_Remove, 0 );
}

/*
================
idDebris::Explode
================
*/
void idDebris::Explode()
{
	if( IsHidden() )
	{
		// already exploded
		return;
	}

	StopSound( SND_CHANNEL_ANY, false );
	StartSound( "snd_explode", SND_CHANNEL_BODY, 0, false, NULL );

	Hide();

	// these must not be "live forever" particle systems
	smokeFly = NULL;
	smokeFlyTime = 0;
	const char* smokeName = spawnArgs.GetString( "smoke_detonate" );
	if( *smokeName != '\0' )
	{
		smokeFly = static_cast<const idDeclParticle*>( declManager->FindType( DECL_PARTICLE, smokeName ) );
		smokeFlyTime = gameLocal.time;
		gameLocal.smokeParticles->EmitSmoke( smokeFly, smokeFlyTime, gameLocal.random.CRandomFloat(), GetPhysics()->GetOrigin(), GetPhysics()->GetAxis(), GetTimeGroup() /*_D3XP*/ );
	}

	fl.takedamage = false;
	SJ_ReleaseLightRigidBody( &physicsObj );
	physicsObj.SetContents( 0 );
	physicsObj.PutToRest();

	CancelEvents( &EV_Explode );
	PostEventMS( &EV_Remove, 0 );
}

/*
================
idDebris::Event_Explode
================
*/
void idDebris::Event_Explode()
{
	Explode();
}

/*
================
idDebris::Event_Fizzle
================
*/
void idDebris::Event_Fizzle()
{
	Fizzle();
}

/*
===============================================================================

	idHomingProjectile

===============================================================================
*/

CLASS_DECLARATION( idProjectile, idHomingProjectile )
EVENT( EV_SetEnemy,		idHomingProjectile::Event_SetEnemy )
END_CLASS

/*
================
idHomingProjectile::idHomingProjectile
================
*/
idHomingProjectile::idHomingProjectile()
{
	enemy			= NULL;
	speed			= 0.0f;
	turn_max		= 0.0f;
	clamp_dist		= 0.0f;
	rndScale		= ang_zero;
	rndAng			= ang_zero;
	angles			= ang_zero;
	burstMode		= false;
	burstDist		= 0;
	burstVelocity	= 0.0f;
	unGuided		= false;
	seekPos			= vec3_origin;
}

/*
=================
idHomingProjectile::~idHomingProjectile
=================
*/
idHomingProjectile::~idHomingProjectile()
{
}

/*
================
idHomingProjectile::Spawn
================
*/
void idHomingProjectile::Spawn()
{
}

/*
================
idHomingProjectile::Save
================
*/
void idHomingProjectile::Save( idSaveGame* savefile ) const
{
	enemy.Save( savefile );
	savefile->WriteFloat( speed );
	savefile->WriteAngles( rndScale );
	savefile->WriteAngles( rndAng );
	savefile->WriteFloat( turn_max );
	savefile->WriteFloat( clamp_dist );
	savefile->WriteAngles( angles );
	savefile->WriteBool( burstMode );
	savefile->WriteBool( unGuided );
	savefile->WriteFloat( burstDist );
	savefile->WriteFloat( burstVelocity );
	savefile->WriteVec3( seekPos );
}

/*
================
idHomingProjectile::Restore
================
*/
void idHomingProjectile::Restore( idRestoreGame* savefile )
{
	enemy.Restore( savefile );
	savefile->ReadFloat( speed );
	savefile->ReadAngles( rndScale );
	savefile->ReadAngles( rndAng );
	savefile->ReadFloat( turn_max );
	savefile->ReadFloat( clamp_dist );
	savefile->ReadAngles( angles );
	savefile->ReadBool( burstMode );
	savefile->ReadBool( unGuided );
	savefile->ReadFloat( burstDist );
	savefile->ReadFloat( burstVelocity );
	savefile->ReadVec3( seekPos );
}


/*
================
idHomingProjectile::Think
================
*/
void idHomingProjectile::Think()
{
	if( seekPos == vec3_zero || ( ( g_dynamicEmitterLights.GetBool() || renderLight.shader == NULL ) && state != LAUNCHED ) )
	{
		// ai def uses a single def_projectile .. guardian has two projectile types so when seekPos is zero, just run regular projectile
		idProjectile::Think();
		return;
	}

	idVec3		dir;
	idVec3		velocity;
	idVec3		nose;
	idVec3		tmp;
	idMat3		axis;
	idAngles	dirAng;
	idAngles	diff;
	float		dist;
	float		frac;
	int			i;


	nose = physicsObj.GetOrigin() + 10.0f * physicsObj.GetAxis()[0];

	dir = seekPos - nose;
	dist = dir.Normalize();
	dirAng = dir.ToAngles();

	// make it more accurate as it gets closer
	frac = ( dist * 2.0f ) / clamp_dist;
	if( frac > 1.0f )
	{
		frac = 1.0f;
	}

	diff = dirAng - angles * frac;

	// clamp the to the max turn rate
	diff.Normalize180();
	for( i = 0; i < 3; i++ )
	{
		if( diff[ i ] > turn_max )
		{
			diff[ i ] = turn_max;
		}
		else if( diff[ i ] < -turn_max )
		{
			diff[ i ] = -turn_max;
		}
	}
	angles += diff;

	// make the visual model always points the dir we're traveling
	dir = angles.ToForward();
	velocity = dir * speed;

	if( burstMode && dist < burstDist )
	{
		unGuided = true;
		velocity *= burstVelocity;
	}

	physicsObj.SetLinearVelocity( velocity );

	// align z-axis of model with the direction
	axis = dir.ToMat3();
	tmp = axis[2];
	axis[2] = axis[0];
	axis[0] = -tmp;

	GetPhysics()->SetAxis( axis );

	idProjectile::Think();
}

/*
=================
idHomingProjectile::Launch
=================
*/
void idHomingProjectile::Launch( const idVec3& start, const idVec3& dir, const idVec3& pushVelocity, const float timeSinceFire, const float launchPower, float dmgPower )
{
	idProjectile::Launch( start, dir, pushVelocity, timeSinceFire, launchPower, dmgPower );
	if( owner.GetEntity() )
	{
		if( owner.GetEntity()->IsType( idAI::Type ) )
		{
			enemy = static_cast<idAI*>( owner.GetEntity() )->GetEnemy();
		}
		else if( owner.GetEntity()->IsType( idPlayer::Type ) )
		{
			trace_t tr;
			idPlayer* player = static_cast<idPlayer*>( owner.GetEntity() );
			idVec3 start = player->GetEyePosition();
			idVec3 end = start + player->viewAxis[0] * 1000.0f;
			gameLocal.clip.TracePoint( tr, start, end, MASK_SHOT_RENDERMODEL | CONTENTS_BODY, owner.GetEntity() );
			if( tr.fraction < 1.0f )
			{
				enemy = gameLocal.GetTraceEntity( tr );
			}
			// ignore actors on the player's team
			if( enemy.GetEntity() == NULL || !enemy.GetEntity()->IsType( idActor::Type ) || ( static_cast<idActor*>( enemy.GetEntity() )->team == player->team ) )
			{
				enemy = player->EnemyWithMostHealth();
			}
		}
	}
	const idVec3& vel = physicsObj.GetLinearVelocity();
	angles = vel.ToAngles();
	speed = vel.Length();
	rndScale = spawnArgs.GetAngles( "random", "15 15 0" );
	turn_max = spawnArgs.GetFloat( "turn_max", "180" ) / com_engineHz_latched;
	clamp_dist = spawnArgs.GetFloat( "clamp_dist", "256" );
	burstMode = spawnArgs.GetBool( "burstMode" );
	unGuided = false;
	burstDist = spawnArgs.GetFloat( "burstDist", "64" );
	burstVelocity = spawnArgs.GetFloat( "burstVelocity", "1.25" );
	UpdateVisuals();
}

void idHomingProjectile::SetEnemy( idEntity* ent )
{
	enemy = ent;
}
void idHomingProjectile::SetSeekPos( idVec3 pos )
{
	seekPos = pos;
}
void idHomingProjectile::Event_SetEnemy( idEntity* ent )
{
	SetEnemy( ent );
}

/*
================
idProjectile::UpdateShadowBudget

Caps simultaneous shadow-casting dynamic projectile emitters to the top g_projectileMaxShadows
closest/brightest lights in the view; remaining active projectiles stay unshadowed.
================
*/
void idProjectile::UpdateShadowBudget( const renderView_t* view )
{
	if( !g_dynamicEmitterLights.GetBool() || view == NULL || gameRenderWorld == NULL )
	{
		return;
	}

	struct projShadowCandidate_t
	{
		idProjectile*	proj;
		float			score;
		int				entityNumber;
	};

	idList<projShadowCandidate_t> candidates;
	for( idEntity* ent = gameLocal.activeEntities.Next(); ent != NULL; ent = ent->activeNode.Next() )
	{
		if( !ent->IsType( idProjectile::Type ) )
		{
			continue;
		}
		idProjectile* proj = static_cast<idProjectile*>( ent );
		renderLight_t& rl = proj->renderLight;
		if( proj->lightDefHandle == -1 || !rl.emitter.enabled )
		{
			continue;
		}
		if( rl.shader != NULL && rl.shader->Spectrum() )
		{
			continue;
		}
		if( ( rl.suppressLightInViewID && rl.suppressLightInViewID == view->viewID ) ||
			( rl.allowLightInViewID && rl.allowLightInViewID != view->viewID ) )
		{
			continue;
		}
		const float range = Max( rl.lightRadius.x, Max( rl.lightRadius.y, rl.lightRadius.z ) );
		if( !( range > 0.0f ) )
		{
			continue;
		}

		const float r = Max( rl.shaderParms[SHADERPARM_RED], 0.0f );
		const float g = Max( rl.shaderParms[SHADERPARM_GREEN], 0.0f );
		const float b = Max( rl.shaderParms[SHADERPARM_BLUE], 0.0f );
		const float maxCol = Max( r, Max( g, b ) );
		float score = 0.0f;
		if( maxCol > 1e-4f )
		{
			const float luma = 0.2126f * r + 0.7152f * g + 0.0722f * b;
			const float brightness = Max( luma, 0.5f * maxCol );
			const idVec3 toProj = rl.origin - view->vieworg;
			const float dist = toProj.Length();
			score = brightness * range / Max( dist, 48.0f );
			if( ( toProj * view->viewaxis[0] ) < -range )
			{
				score *= 0.25f;
			}
			if( proj->shadowBudgetGranted && !rl.noShadows )
			{
				score *= 1.15f;
			}
		}

		projShadowCandidate_t cand;
		cand.proj = proj;
		cand.score = score;
		cand.entityNumber = proj->entityNumber;
		candidates.Append( cand );
	}

	for( int i = 1; i < candidates.Num(); i++ )
	{
		const projShadowCandidate_t key = candidates[i];
		int j = i - 1;
		while( j >= 0 && ( candidates[j].score < key.score ||
			( candidates[j].score == key.score && candidates[j].entityNumber > key.entityNumber ) ) )
		{
			candidates[j + 1] = candidates[j];
			j--;
		}
		candidates[j + 1] = key;
	}

	const int maxShadows = idMath::ClampInt( 0, 32, g_projectileMaxShadows.GetInteger() );
	for( int i = 0; i < candidates.Num(); i++ )
	{
		const bool wantShadow = ( i < maxShadows && candidates[i].score > 0.0f );
		const bool wantNoShadows = !wantShadow;
		const bool wantForceShadows = wantShadow;
		candidates[i].proj->shadowBudgetGranted = wantShadow;
		renderLight_t& rl = candidates[i].proj->renderLight;
		if( rl.noShadows != wantNoShadows || rl.forceShadows != wantForceShadows )
		{
			rl.noShadows = wantNoShadows;
			rl.forceShadows = wantForceShadows;
			gameRenderWorld->UpdateLightDef( candidates[i].proj->lightDefHandle, &rl );
		}
	}
}
