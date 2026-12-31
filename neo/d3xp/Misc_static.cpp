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
/*

Various utility objects and functions.

*/

#include "precompiled.h"
#pragma hdrstop

#include "Game_local.h"
#include "FluidSystem.h"
#include "../idlib/MapInline.h"	//puncho - P2b.1.10b: dmap's inline rule, shared

/*
===============================================================================

	idStaticEntity

	Some static entities may be optimized into inline geometry by dmap

===============================================================================
*/

CLASS_DECLARATION( idEntity, idStaticEntity )
EVENT( EV_Activate,				idStaticEntity::Event_Activate )
END_CLASS

/*
===============
idStaticEntity::idStaticEntity
===============
*/
idStaticEntity::idStaticEntity()
{
	spawnTime = 0;
	active = false;
	fadeFrom.Set( 1, 1, 1, 1 );
	fadeTo.Set( 1, 1, 1, 1 );
	fadeStart = 0;
	fadeEnd	= 0;
	runGui = false;
}

/*
===============
idStaticEntity::~idStaticEntity
===============
*/
idStaticEntity::~idStaticEntity()
{
	if( GetPhysics() != NULL )
	{
		SJ_FluidInvalidateStaticGeometry( GetPhysics()->GetAbsBounds() );
	}
	gameLocal.NotifyObstacleRemove( this );
}

/*
===============
idStaticEntity::Save
===============
*/
void idStaticEntity::Save( idSaveGame* savefile ) const
{
	savefile->WriteInt( spawnTime );
	savefile->WriteBool( active );
	savefile->WriteVec4( fadeFrom );
	savefile->WriteVec4( fadeTo );
	savefile->WriteInt( fadeStart );
	savefile->WriteInt( fadeEnd );
	savefile->WriteBool( runGui );
}

/*
===============
idStaticEntity::Restore
===============
*/
void idStaticEntity::Restore( idRestoreGame* savefile )
{
	savefile->ReadInt( spawnTime );
	savefile->ReadBool( active );
	savefile->ReadVec4( fadeFrom );
	savefile->ReadVec4( fadeTo );
	savefile->ReadInt( fadeStart );
	savefile->ReadInt( fadeEnd );
	savefile->ReadBool( runGui );
}

/*
===============
idStaticEntity::Spawn
===============
*/
void idStaticEntity::Spawn()
{
	bool solid;
	bool hidden;

	// one solidity rule for every static, inlined or not: dmap draws an inline model into the world,
	// but the entity still owns the collision of that geometry
	solid = spawnArgs.GetBool( "solid" );
	hidden = spawnArgs.GetBool( "hide" );
	GetPhysics()->SetContents( ( solid && !hidden ) ? CONTENTS_SOLID : 0 );

	// WP-AD5: notify prop grid for runtime-spawned solid static props (before MapInlineEligible early return)
	if( gameLocal.GameState() == GAMESTATE_ACTIVE && ( GetPhysics()->GetContents() & CONTENTS_SOLID ) )
	{
		gameLocal.NotifyObstacleSleep( this );
	}

	// an inline static model will not do anything at all: dmap drew it into the world. idEntity::Hide,
	// because idStaticEntity::Hide would zero the contents set above
	//puncho - P2b.1.10b: hidden by the rule dmap inlined by, so a static dmap did not draw (a GUI, another format,
	// another class) is drawn here, and one dmap drew is never drawn twice
	const char* inlineReason;
	if( MapInlineEligible( gameLocal.world->spawnArgs, spawnArgs, inlineReason ) )
	{
		idEntity::Hide();
		return;
	}

	idStr model = spawnArgs.GetString( "model" );

	spawnTime = gameLocal.time;
	active = false;

	if( model.Find( ".prt" ) >= 0 )
	{
		// we want the parametric particles out of sync with each other
		renderEntity.shaderParms[ SHADERPARM_TIMEOFFSET ] = gameLocal.random.RandomInt( 32767 );
	}

	fadeFrom.Set( 1, 1, 1, 1 );
	fadeTo.Set( 1, 1, 1, 1 );
	fadeStart = 0;
	fadeEnd	= 0;

	// NOTE: this should be used very rarely because it is expensive
	runGui = spawnArgs.GetBool( "runGui" );
	if( runGui )
	{
		BecomeActive( TH_THINK );
	}
}

/*
================
idStaticEntity::ShowEditingDialog
================
*/
void idStaticEntity::ShowEditingDialog()
{
}
/*
================
idStaticEntity::Think
================
*/
void idStaticEntity::Think()
{
	idEntity::Think();
	if( GetThinkFlags() & TH_THINK )
	{
		if( runGui && renderEntity.gui[0] )
		{
			idPlayer* player = gameLocal.GetLocalPlayer();
			if( player )
			{
				if( !player->objectiveSystemOpen )
				{
					renderEntity.gui[0]->StateChanged( gameLocal.time, true );
					if( renderEntity.gui[1] )
					{
						renderEntity.gui[1]->StateChanged( gameLocal.time, true );
					}
					if( renderEntity.gui[2] )
					{
						renderEntity.gui[2]->StateChanged( gameLocal.time, true );
					}
				}
			}
		}
		if( fadeEnd > 0 )
		{
			idVec4 color;
			if( gameLocal.time < fadeEnd )
			{
				color.Lerp( fadeFrom, fadeTo, ( float )( gameLocal.time - fadeStart ) / ( float )( fadeEnd - fadeStart ) );
			}
			else
			{
				color = fadeTo;
				fadeEnd = 0;
				BecomeInactive( TH_THINK );
			}
			SetColor( color );
		}
	}
}

/*
================
idStaticEntity::Fade
================
*/
void idStaticEntity::Fade( const idVec4& to, float fadeTime )
{
	GetColor( fadeFrom );
	fadeTo = to;
	fadeStart = gameLocal.time;
	fadeEnd = gameLocal.time + SEC2MS( fadeTime );
	BecomeActive( TH_THINK );
}

/*
================
idStaticEntity::Hide
================
*/
void idStaticEntity::Hide()
{
	idEntity::Hide();
	GetPhysics()->SetContents( 0 );
	SJ_FluidInvalidateStaticGeometry( GetPhysics()->GetAbsBounds() );
	gameLocal.NotifyObstacleRemove( this );
}

/*
================
idStaticEntity::Show
================
*/
void idStaticEntity::Show()
{
	idEntity::Show();
	if( spawnArgs.GetBool( "solid" ) )
	{
		GetPhysics()->SetContents( CONTENTS_SOLID );
		if( GetPhysics()->GetContents() & CONTENTS_SOLID )
		{
			gameLocal.NotifyObstacleSleep( this );
		}
	}
	SJ_FluidInvalidateStaticGeometry( GetPhysics()->GetAbsBounds() );
}

/*
================
idStaticEntity::Event_Activate
================
*/
void idStaticEntity::Event_Activate( idEntity* activator )
{
	idStr activateGui;

	spawnTime = gameLocal.time;
	active = !active;

	const idKeyValue* kv = spawnArgs.FindKey( "hide" );
	if( kv )
	{
		if( IsHidden() )
		{
			Show();
		}
		else
		{
			Hide();
		}
	}

	renderEntity.shaderParms[ SHADERPARM_TIMEOFFSET ] = -MS2SEC( spawnTime );
	renderEntity.shaderParms[5] = active;
	// this change should be a good thing, it will automatically turn on
	// lights etc.. when triggered so that does not have to be specifically done
	// with trigger parms.. it MIGHT break things so need to keep an eye on it
	renderEntity.shaderParms[ SHADERPARM_MODE ] = ( renderEntity.shaderParms[ SHADERPARM_MODE ] ) ?  0.0f : 1.0f;
	BecomeActive( TH_UPDATEVISUALS );
}

/*
================
idStaticEntity::WriteToSnapshot
================
*/
void idStaticEntity::WriteToSnapshot( idBitMsg& msg ) const
{
	GetPhysics()->WriteToSnapshot( msg );
	WriteBindToSnapshot( msg );
	WriteColorToSnapshot( msg );
	WriteGUIToSnapshot( msg );
	msg.WriteBits( IsHidden() ? 1 : 0, 1 );
}

/*
================
idStaticEntity::ReadFromSnapshot
================
*/
void idStaticEntity::ReadFromSnapshot( const idBitMsg& msg )
{
	bool hidden;

	GetPhysics()->ReadFromSnapshot( msg );
	ReadBindFromSnapshot( msg );
	ReadColorFromSnapshot( msg );
	ReadGUIFromSnapshot( msg );
	hidden = msg.ReadBits( 1 ) == 1;
	if( hidden != IsHidden() )
	{
		if( hidden )
		{
			Hide();
		}
		else
		{
			Show();
		}
	}
	if( msg.HasChanged() )
	{
		UpdateVisuals();
	}
}


/*
===============================================================================

idFuncEmitter

===============================================================================
*/


CLASS_DECLARATION( idStaticEntity, idFuncEmitter )
EVENT( EV_Activate,				idFuncEmitter::Event_Activate )
END_CLASS

/*
===============
idFuncEmitter::idFuncEmitter
===============
*/
idFuncEmitter::idFuncEmitter()
{
	hidden = false;
	sparkLightHandle = -1;
	memset( &sparkLight, 0, sizeof( sparkLight ) );
	hasSparkLight = false;
	sparkLightCastShadows = false;
}

/*
===============
idFuncEmitter::~idFuncEmitter
===============
*/
idFuncEmitter::~idFuncEmitter()
{
	if( sparkLightHandle != -1 )
	{
		gameRenderWorld->FreeLightDef( sparkLightHandle );
		sparkLightHandle = -1;
	}
}

/*
===============
idFuncEmitter::Spawn
===============
*/
void idFuncEmitter::Spawn()
{
	if( spawnArgs.GetBool( "start_off" ) )
	{
		hidden = true;
		renderEntity.shaderParms[SHADERPARM_PARTICLE_STOPTIME] = MS2SEC( 1 );
		UpdateVisuals();
	}
	else
	{
		hidden = false;
	}
}

/*
===============
idFuncEmitter::InitSparkLight

Restores flickering emitter light on short-circuited spark func_emitter entities
that lack a dedicated flickering map light nearby.
===============
*/
void idFuncEmitter::InitSparkLight()
{
	if( sparkLightHandle != -1 )
	{
		gameRenderWorld->FreeLightDef( sparkLightHandle );
		sparkLightHandle = -1;
	}
	hasSparkLight = false;
	sparkLightCastShadows = false;

	if( !g_dynamicEmitterLights.GetBool() )
	{
		return;
	}

	const char* mdl = spawnArgs.GetString( "model", "" );
	idVec3 color;
	bool castShadows = true;
	if( idStr::Icmp( mdl, "sparks_wires.prt" ) == 0 ||
			idStr::Icmp( mdl, "sparks_wires_b.prt" ) == 0 ||
			idStr::Icmp( mdl, "sparks.prt" ) == 0 )
	{
		color.Set( 1.0f, 0.85f, 0.55f );
		castShadows = true;
	}
	else if( idStr::Icmp( mdl, "electric1.prt" ) == 0 )
	{
		color.Set( 0.65f, 0.82f, 1.0f );
		castShadows = true;
	}
	else if( idStr::Icmp( mdl, "commoutside_railarc.prt" ) == 0 )
	{
		color.Set( 0.65f, 0.82f, 1.0f );
		castShadows = false;
	}
	else
	{
		return;
	}

	const idVec3& myOrigin = GetPhysics()->GetOrigin();
	for( idEntity* ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		if( !ent->IsType( idLight::Type ) )
		{
			continue;
		}
		if( ( ent->GetPhysics()->GetOrigin() - myOrigin ).LengthSqr() > Square( 64.0f ) )
		{
			continue;
		}
		const char* tex = ent->spawnArgs.GetString( "texture", "" );
		if( idStr::FindText( tex, "flicker", false ) >= 0 ||
				idStr::FindText( tex, "roundfire", false ) >= 0 ||
				idStr::FindText( tex, "blinky", false ) >= 0 ||
				idStr::FindText( tex, "spark", false ) >= 0 ||
				idStr::FindText( tex, "broken", false ) >= 0 ||
				idStr::FindText( tex, "strobe", false ) >= 0 ||
				idStr::FindText( tex, "sound", false ) >= 0 )
		{
			return;
		}
	}

	memset( &sparkLight, 0, sizeof( sparkLight ) );
	sparkLight.origin = myOrigin;
	sparkLight.axis = GetPhysics()->GetAxis();
	sparkLight.lightRadius.Set( 128.0f, 128.0f, 128.0f );
	sparkLight.shader = declManager->FindMaterial( "lights/square_flicker2", false );
	sparkLight.shaderParms[ SHADERPARM_RED ] = color.x;
	sparkLight.shaderParms[ SHADERPARM_GREEN ] = color.y;
	sparkLight.shaderParms[ SHADERPARM_BLUE ] = color.z;
	sparkLight.shaderParms[ SHADERPARM_TIMESCALE ] = 1.6f;
	sparkLight.shaderParms[ SHADERPARM_TIMEOFFSET ] = -( float )( entityNumber % 17 ) * 0.37f;
	sparkLight.pointLight = true;
	if( !Game_ConfigureDynamicOmniEmitter( sparkLight, 0.22f, castShadows ) )
	{
		return;
	}

	sparkLightCastShadows = castShadows;
	hasSparkLight = true;
	if( sparkLightCastShadows )
	{
		gameLocal.dynamicBounce.RegisterExtraSource( this );
	}
	UpdateSparkLight();
}

/*
===============
idFuncEmitter::UpdateSparkLight
===============
*/
void idFuncEmitter::UpdateSparkLight()
{
	const bool wantActive = hasSparkLight && g_dynamicEmitterLights.GetBool() && !hidden && !fl.hidden;
	if( wantActive )
	{
		sparkLight.origin = GetPhysics()->GetOrigin();
		sparkLight.axis = GetPhysics()->GetAxis();
		if( sparkLightHandle == -1 )
		{
			sparkLightHandle = gameRenderWorld->AddLightDef( &sparkLight );
		}
		else
		{
			gameRenderWorld->UpdateLightDef( sparkLightHandle, &sparkLight );
		}
	}
	else if( sparkLightHandle != -1 )
	{
		gameRenderWorld->FreeLightDef( sparkLightHandle );
		sparkLightHandle = -1;
	}
}

/*
===============
idFuncEmitter::Hide
===============
*/
void idFuncEmitter::Hide()
{
	idStaticEntity::Hide();
	UpdateSparkLight();
}

/*
===============
idFuncEmitter::Show
===============
*/
void idFuncEmitter::Show()
{
	idStaticEntity::Show();
	UpdateSparkLight();
}

/*
===============
idFuncEmitter::Think
===============
*/
void idFuncEmitter::Think()
{
	idStaticEntity::Think();
	if( hasSparkLight && GetBindMaster() != NULL && !hidden && !fl.hidden &&
			( GetPhysics()->GetOrigin() != sparkLight.origin || GetPhysics()->GetAxis() != sparkLight.axis ) )
	{
		UpdateSparkLight();
	}
}

/*
===============
idFuncEmitter::Save
===============
*/
void idFuncEmitter::Save( idSaveGame* savefile ) const
{
	savefile->WriteBool( hidden );
}

/*
===============
idFuncEmitter::Restore
===============
*/
void idFuncEmitter::Restore( idRestoreGame* savefile )
{
	savefile->ReadBool( hidden );
	sparkLightHandle = -1;
	memset( &sparkLight, 0, sizeof( sparkLight ) );
	hasSparkLight = false;
	sparkLightCastShadows = false;
}

/*
================
idFuncEmitter::Event_Activate
================
*/
void idFuncEmitter::Event_Activate( idEntity* activator )
{
	if( hidden || spawnArgs.GetBool( "cycleTrigger" ) )
	{
		renderEntity.shaderParms[SHADERPARM_PARTICLE_STOPTIME] = 0;
		renderEntity.shaderParms[SHADERPARM_TIMEOFFSET] = -MS2SEC( gameLocal.time );
		hidden = false;
	}
	else
	{
		renderEntity.shaderParms[SHADERPARM_PARTICLE_STOPTIME] = MS2SEC( gameLocal.time );
		hidden = true;
	}
	UpdateVisuals();
	UpdateSparkLight();
}

/*
================
idFuncEmitter::WriteToSnapshot
================
*/
void idFuncEmitter::WriteToSnapshot( idBitMsg& msg ) const
{
	msg.WriteBits( hidden ? 1 : 0, 1 );
	msg.WriteFloat( renderEntity.shaderParms[ SHADERPARM_PARTICLE_STOPTIME ] );
	msg.WriteFloat( renderEntity.shaderParms[ SHADERPARM_TIMEOFFSET ] );
}

/*
================
idFuncEmitter::ReadFromSnapshot
================
*/
void idFuncEmitter::ReadFromSnapshot( const idBitMsg& msg )
{
	hidden = msg.ReadBits( 1 ) != 0;
	renderEntity.shaderParms[ SHADERPARM_PARTICLE_STOPTIME ] = msg.ReadFloat();
	renderEntity.shaderParms[ SHADERPARM_TIMEOFFSET ] = msg.ReadFloat();
	if( msg.HasChanged() )
	{
		UpdateVisuals();
	}
	UpdateSparkLight();
}

/*
===============================================================================

idFuncShootProjectile

===============================================================================
*/


CLASS_DECLARATION( idStaticEntity, idFuncShootProjectile )
EVENT( EV_Activate,				idFuncShootProjectile::Event_Activate )
END_CLASS

/*
===============
idFuncShootProjectile::idFuncShootProjectile
===============
*/
idFuncShootProjectile::idFuncShootProjectile()
{
	mRespawnDelay = 1000;
	mRespawnTime = 0;
	mShootSpeed = 1000;
	mShootDir = idVec3( 0.0f, 0.0f, 1.0f );
}

/*
===============
idFuncShootProjectile::Spawn
===============
*/
void idFuncShootProjectile::Spawn()
{
}

/*
===============
idFuncShootProjectile::Think
===============
*/
void idFuncShootProjectile::Think()
{
	if( GetThinkFlags() & TH_THINK )
	{
		// time to spawn a new projectile?
		if( mRespawnTime > 0 && mRespawnTime <= gameLocal.GetTime() )
		{
			const idDict* dict = gameLocal.FindEntityDefDict( mEntityDefName );
			idEntity* ent = NULL;
			gameLocal.SpawnEntityDef( *dict, &ent );
			if( ent != NULL )
			{
				idProjectile* proj = static_cast<idProjectile*>( ent );

				idVec3 pushVel = mShootDir * mShootSpeed;
				proj->Create( this, GetPhysics()->GetOrigin(), mShootDir );
				proj->Launch( GetPhysics()->GetOrigin(), mShootDir, pushVel );
				if( mShootSpeed == 0.0f )
				{
					proj->GetPhysics()->SetLinearVelocity( vec3_zero );
				}
				else
				{
					proj->GetPhysics()->SetLinearVelocity( pushVel );
				}

				mLastProjectile = proj;
			}
			if( mShootSpeed == 0.0f )
			{
				mRespawnTime = 0;	// stationary, respawn when triggered
			}
			else
			{
				mRespawnTime = gameLocal.GetTime() + mRespawnDelay;		// moving, respawn after delay
			}
		}
	}
}

/*
===============
idFuncShootProjectile::Save
===============
*/
void idFuncShootProjectile::Save( idSaveGame* savefile ) const
{
	savefile->WriteInt( mRespawnDelay );
	savefile->WriteInt( mRespawnTime );
	savefile->WriteFloat( mShootSpeed );
	savefile->WriteVec3( mShootDir );
	savefile->WriteString( mEntityDefName );
}

/*
===============
idFuncShootProjectile::Restore
===============
*/
void idFuncShootProjectile::Restore( idRestoreGame* savefile )
{
	savefile->ReadInt( mRespawnDelay );
	savefile->ReadInt( mRespawnTime );
	savefile->ReadFloat( mShootSpeed );
	savefile->ReadVec3( mShootDir );
	savefile->ReadString( mEntityDefName );
}

/*
================
idFuncShootProjectile::Event_Activate
================
*/
void idFuncShootProjectile::Event_Activate( idEntity* activator )
{
	if( ( GetThinkFlags() & TH_THINK ) != 0 )
	{
		if( mShootSpeed == 0.0f && mRespawnTime == 0 )
		{
			mRespawnTime = gameLocal.GetTime();
			return;
		}
	}

	mRespawnDelay = spawnArgs.GetInt( "spawn_delay_ms" );
	mShootSpeed = spawnArgs.GetFloat( "speed" );
	mEntityDefName = spawnArgs.GetString( "def_projectile" );
	if( targets.Num() > 0 && targets[0].IsValid() )
	{
		mShootDir = targets[0]->GetPhysics()->GetOrigin() - GetPhysics()->GetOrigin();
		mShootDir.Normalize();
	}
	else
	{
		// stationary projectile, doesn't move and only respawns when triggered
		mShootSpeed = 0.0f;
		mRespawnTime = 0;
	}

	if( ( GetThinkFlags() & TH_THINK ) != 0 )
	{
		// currently active, deactivate
		BecomeInactive( TH_THINK );
	}
	else
	{
		// currently inactive, activate
		BecomeActive( TH_THINK );
		mRespawnTime = gameLocal.GetTime();
	}
}

/*
================
idFuncShootProjectile::WriteToSnapshot
================
*/
void idFuncShootProjectile::WriteToSnapshot( idBitMsg& msg ) const
{
	// 	msg.WriteBits( hidden ? 1 : 0, 1 );
	// 	msg.WriteFloat( renderEntity.shaderParms[ SHADERPARM_PARTICLE_STOPTIME ] );
	// 	msg.WriteFloat( renderEntity.shaderParms[ SHADERPARM_TIMEOFFSET ] );
}

/*
================
idFuncShootProjectile::ReadFromSnapshot
================
*/
void idFuncShootProjectile::ReadFromSnapshot( const idBitMsg& msg )
{
	// 	hidden = msg.ReadBits( 1 ) != 0;
	// 	renderEntity.shaderParms[ SHADERPARM_PARTICLE_STOPTIME ] = msg.ReadFloat();
	// 	renderEntity.shaderParms[ SHADERPARM_TIMEOFFSET ] = msg.ReadFloat();
	// 	if ( msg.HasChanged() ) {
	// 		UpdateVisuals();
	// 	}
}


/*
===============================================================================

idFuncSplat

===============================================================================
*/


const idEventDef EV_Splat( "<Splat>" );
CLASS_DECLARATION( idFuncEmitter, idFuncSplat )
EVENT( EV_Activate,		idFuncSplat::Event_Activate )
EVENT( EV_Splat,		idFuncSplat::Event_Splat )
END_CLASS

/*
===============
idFuncSplat::idFuncSplat
===============
*/
idFuncSplat::idFuncSplat()
{
}

/*
===============
idFuncSplat::Spawn
===============
*/
void idFuncSplat::Spawn()
{
}

/*
================
idFuncSplat::Event_Splat
================
*/
void idFuncSplat::Event_Splat()
{
	const char* splat = NULL;
	int count = spawnArgs.GetInt( "splatCount", "1" );
	for( int i = 0; i < count; i++ )
	{
		splat = spawnArgs.RandomPrefix( "mtr_splat", gameLocal.random );
		if( splat != NULL && *splat != '\0' )
		{
			float size = spawnArgs.GetFloat( "splatSize", "128" );
			float dist = spawnArgs.GetFloat( "splatDistance", "128" );
			float angle = spawnArgs.GetFloat( "splatAngle", "0" );
			gameLocal.ProjectDecal( GetPhysics()->GetOrigin(), GetPhysics()->GetAxis()[2], dist, true, size, splat, angle );
		}
	}
	StartSound( "snd_splat", SND_CHANNEL_ANY, 0, false, NULL );
}

/*
================
idFuncSplat::Event_Activate
================
*/
void idFuncSplat::Event_Activate( idEntity* activator )
{
	idFuncEmitter::Event_Activate( activator );
	PostEventSec( &EV_Splat, spawnArgs.GetFloat( "splatDelay", "0.25" ) );
	StartSound( "snd_spurt", SND_CHANNEL_ANY, 0, false, NULL );
}

/*
===============================================================================

idFuncSmoke

===============================================================================
*/

CLASS_DECLARATION( idEntity, idFuncSmoke )
EVENT( EV_Activate,				idFuncSmoke::Event_Activate )
END_CLASS

/*
===============
idFuncSmoke::idFuncSmoke
===============
*/
idFuncSmoke::idFuncSmoke()
{
	smokeTime = 0;
	smoke = NULL;
	restart = false;
}

/*
===============
idFuncSmoke::Save
===============
*/
void idFuncSmoke::Save(	idSaveGame* savefile ) const
{
	savefile->WriteInt( smokeTime );
	savefile->WriteParticle( smoke );
	savefile->WriteBool( restart );
}

/*
===============
idFuncSmoke::Restore
===============
*/
void idFuncSmoke::Restore( idRestoreGame* savefile )
{
	savefile->ReadInt( smokeTime );
	savefile->ReadParticle( smoke );
	savefile->ReadBool( restart );
}

/*
===============
idFuncSmoke::Spawn
===============
*/
void idFuncSmoke::Spawn()
{
	const char* smokeName = spawnArgs.GetString( "smoke" );
	if( *smokeName != '\0' )
	{
		smoke = static_cast<const idDeclParticle*>( declManager->FindType( DECL_PARTICLE, smokeName ) );
	}
	else
	{
		smoke = NULL;
	}
	if( spawnArgs.GetBool( "start_off" ) )
	{
		smokeTime = 0;
		restart = false;
	}
	else if( smoke )
	{
		smokeTime = gameLocal.time;
		BecomeActive( TH_UPDATEPARTICLES );
		restart = true;
	}
	GetPhysics()->SetContents( 0 );
}

/*
================
idFuncSmoke::Event_Activate
================
*/
void idFuncSmoke::Event_Activate( idEntity* activator )
{
	dormantWakeRequested = true;
	if( GetThinkFlags() & TH_UPDATEPARTICLES )
	{
		restart = false;
		return;
	}
	else
	{
		BecomeActive( TH_UPDATEPARTICLES );
		restart = true;
		smokeTime = gameLocal.time;
	}
}

/*
===============
idFuncSmoke::Think
================
*/
void idFuncSmoke::Think()
{

	// if we are completely closed off from the player, don't do anything at all
	if( ( gameLocal.entityHot.dormancyCheckedFor != entityNumber && CheckDormant() ) || smoke == NULL || smokeTime == -1 )	//puncho - P2b.2.2b-i: unless RunEntityThink's lifted test ran it
	{
		return;
	}

	if( ( GetThinkFlags() & TH_UPDATEPARTICLES ) && !IsHidden() )
	{
		if( !gameLocal.smokeParticles->EmitSmoke( smoke, smokeTime, gameLocal.random.CRandomFloat(), GetPhysics()->GetOrigin(), GetPhysics()->GetAxis(), GetTimeGroup() /*_D3XP*/ ) )
		{
			if( restart )
			{
				smokeTime = gameLocal.time;
			}
			else
			{
				smokeTime = 0;
				BecomeInactive( TH_UPDATEPARTICLES );
			}
		}
	}

}


/*
===============================================================================

	idTextEntity

===============================================================================
*/

CLASS_DECLARATION( idEntity, idTextEntity )
END_CLASS

/*
================
idTextEntity::Spawn
================
*/
void idTextEntity::Spawn()
{
	// these are cached as the are used each frame
	text = spawnArgs.GetString( "text" );
	playerOriented = spawnArgs.GetBool( "playerOriented" );
	bool force = spawnArgs.GetBool( "force" );
	if( developer.GetBool() || force )
	{
		BecomeActive( TH_THINK );
	}
}

/*
================
idTextEntity::Save
================
*/
void idTextEntity::Save( idSaveGame* savefile ) const
{
	savefile->WriteString( text );
	savefile->WriteBool( playerOriented );
}

/*
================
idTextEntity::Restore
================
*/
void idTextEntity::Restore( idRestoreGame* savefile )
{
	savefile->ReadString( text );
	savefile->ReadBool( playerOriented );
}

/*
================
idTextEntity::Think
================
*/
void idTextEntity::Think()
{
	if( GetThinkFlags() & TH_THINK )
	{
		gameRenderWorld->DrawText( text, GetPhysics()->GetOrigin(), 0.25, colorWhite, playerOriented ? gameLocal.GetLocalPlayer()->viewAngles.ToMat3() : GetPhysics()->GetAxis().Transpose(), 1 );
		for( int i = 0; i < targets.Num(); i++ )
		{
			if( targets[i].GetEntity() )
			{
				gameRenderWorld->DebugArrow( colorBlue, GetPhysics()->GetOrigin(), targets[i].GetEntity()->GetPhysics()->GetOrigin(), 1 );
			}
		}
	}
	else
	{
		BecomeInactive( TH_ALL );
	}
}


/*
===============================================================================

	idVacuumSeperatorEntity

	Can be triggered to let vacuum through a portal (blown out window)

===============================================================================
*/

CLASS_DECLARATION( idEntity, idVacuumSeparatorEntity )
EVENT( EV_Activate,		idVacuumSeparatorEntity::Event_Activate )
END_CLASS


/*
================
idVacuumSeparatorEntity::idVacuumSeparatorEntity
================
*/
idVacuumSeparatorEntity::idVacuumSeparatorEntity()
{
	portal = 0;
}

/*
================
idVacuumSeparatorEntity::Save
================
*/
void idVacuumSeparatorEntity::Save( idSaveGame* savefile ) const
{
	savefile->WriteInt( ( int )portal );
	savefile->WriteInt( gameRenderWorld->GetPortalState( portal ) );
}

/*
================
idVacuumSeparatorEntity::Restore
================
*/
void idVacuumSeparatorEntity::Restore( idRestoreGame* savefile )
{
	int state;

	savefile->ReadInt( ( int& )portal );
	savefile->ReadInt( state );

	gameLocal.SetPortalState( portal, state );
}

/*
================
idVacuumSeparatorEntity::Spawn
================
*/
void idVacuumSeparatorEntity::Spawn()
{
	idBounds b;

	b = idBounds( spawnArgs.GetVector( "origin" ) ).Expand( 16 );
	portal = gameRenderWorld->FindPortal( b );
	if( !portal )
	{
		gameLocal.Warning( "VacuumSeparator '%s' didn't contact a portal", spawnArgs.GetString( "name" ) );
		return;
	}
	gameLocal.SetPortalState( portal, PS_BLOCK_AIR | PS_BLOCK_LOCATION );
}

/*
================
idVacuumSeparatorEntity::Event_Activate
================
*/
void idVacuumSeparatorEntity::Event_Activate( idEntity* activator )
{
	if( !portal )
	{
		return;
	}
	gameLocal.SetPortalState( portal, PS_BLOCK_NONE );
}


/*
===============================================================================

idLocationSeparatorEntity

===============================================================================
*/

CLASS_DECLARATION( idEntity, idLocationSeparatorEntity )
END_CLASS

/*
================
idLocationSeparatorEntity::Spawn
================
*/
void idLocationSeparatorEntity::Spawn()
{
	idBounds b;

	b = idBounds( spawnArgs.GetVector( "origin" ) ).Expand( 16 );
	qhandle_t portal = gameRenderWorld->FindPortal( b );
	if( !portal )
	{
		gameLocal.Warning( "LocationSeparator '%s' didn't contact a portal", spawnArgs.GetString( "name" ) );
	}
	gameLocal.SetPortalState( portal, PS_BLOCK_LOCATION );
}


/*
===============================================================================

	idVacuumEntity

	Levels should only have a single vacuum entity.

===============================================================================
*/

CLASS_DECLARATION( idEntity, idVacuumEntity )
END_CLASS

/*
================
idVacuumEntity::Spawn
================
*/
void idVacuumEntity::Spawn()
{
	if( gameLocal.vacuumAreaNum != -1 )
	{
		gameLocal.Warning( "idVacuumEntity::Spawn: multiple idVacuumEntity in level" );
		return;
	}

	idVec3 org = spawnArgs.GetVector( "origin" );

	gameLocal.vacuumAreaNum = gameRenderWorld->PointInArea( org );
}


/*
===============================================================================

idLocationEntity

===============================================================================
*/

CLASS_DECLARATION( idEntity, idLocationEntity )
END_CLASS

/*
======================
idLocationEntity::Spawn
======================
*/
void idLocationEntity::Spawn()
{
	idStr realName;

	// this just holds dict information

	// if "location" not already set, use the entity name.
	if( !spawnArgs.GetString( "location", "", realName ) )
	{
		spawnArgs.Set( "location", name );
	}
}

/*
======================
idLocationEntity::GetLocation
======================
*/
const char* idLocationEntity::GetLocation() const
{
	return spawnArgs.GetString( "location" );
}

/*
===============================================================================

	idBeam

===============================================================================
*/

CLASS_DECLARATION( idEntity, idBeam )
EVENT( EV_PostSpawn,			idBeam::Event_MatchTarget )
EVENT( EV_Activate,				idBeam::Event_Activate )
END_CLASS

/*
===============
idBeam::idBeam
===============
*/
idBeam::idBeam()
{
	target = NULL;
	master = NULL;
}

/*
===============
idBeam::Save
===============
*/
void idBeam::Save( idSaveGame* savefile ) const
{
	target.Save( savefile );
	master.Save( savefile );
}

/*
===============
idBeam::Restore
===============
*/
void idBeam::Restore( idRestoreGame* savefile )
{
	target.Restore( savefile );
	master.Restore( savefile );
}

/*
===============
idBeam::Spawn
===============
*/
void idBeam::Spawn()
{
	float width;

	if( spawnArgs.GetFloat( "width", "0", width ) )
	{
		renderEntity.shaderParms[ SHADERPARM_BEAM_WIDTH ] = width;
	}

	SetModel( "_BEAM" );
	Hide();
	PostEventMS( &EV_PostSpawn, 0 );
}

/*
================
idBeam::Think
================
*/
void idBeam::Think()
{
	idBeam* masterEnt;

	if( !IsHidden() && !target.GetEntity() )
	{
		// hide if our target is removed
		Hide();
	}

	RunPhysics();

	masterEnt = master.GetEntity();
	if( masterEnt )
	{
		const idVec3& origin = GetPhysics()->GetOrigin();
		masterEnt->SetBeamTarget( origin );
	}
	Present();
}

/*
================
idBeam::SetMaster
================
*/
void idBeam::SetMaster( idBeam* masterbeam )
{
	master = masterbeam;
}

/*
================
idBeam::SetBeamTarget
================
*/
void idBeam::SetBeamTarget( const idVec3& origin )
{
	if( ( renderEntity.shaderParms[ SHADERPARM_BEAM_END_X ] != origin.x ) || ( renderEntity.shaderParms[ SHADERPARM_BEAM_END_Y ] != origin.y ) || ( renderEntity.shaderParms[ SHADERPARM_BEAM_END_Z ] != origin.z ) )
	{
		renderEntity.shaderParms[ SHADERPARM_BEAM_END_X ] = origin.x;
		renderEntity.shaderParms[ SHADERPARM_BEAM_END_Y ] = origin.y;
		renderEntity.shaderParms[ SHADERPARM_BEAM_END_Z ] = origin.z;
		UpdateVisuals();
	}
}

/*
================
idBeam::Show
================
*/
void idBeam::Show()
{
	idBeam* targetEnt;

	idEntity::Show();

	targetEnt = target.GetEntity();
	if( targetEnt )
	{
		const idVec3& origin = targetEnt->GetPhysics()->GetOrigin();
		SetBeamTarget( origin );
	}
}

/*
================
idBeam::Event_MatchTarget
================
*/
void idBeam::Event_MatchTarget()
{
	int i;
	idEntity* targetEnt;
	idBeam* targetBeam;

	if( !targets.Num() )
	{
		return;
	}

	targetBeam = NULL;
	for( i = 0; i < targets.Num(); i++ )
	{
		targetEnt = targets[ i ].GetEntity();
		if( targetEnt != NULL && targetEnt->IsType( idBeam::Type ) )
		{
			targetBeam = static_cast<idBeam*>( targetEnt );
			break;
		}
	}

	if( targetBeam == NULL )
	{
		gameLocal.Error( "Could not find valid beam target for '%s'", name.c_str() );
		return;
	}

	target = targetBeam;
	targetBeam->SetMaster( this );
	if( !spawnArgs.GetBool( "start_off" ) )
	{
		Show();
	}
}

/*
================
idBeam::Event_Activate
================
*/
void idBeam::Event_Activate( idEntity* activator )
{
	if( IsHidden() )
	{
		Show();
	}
	else
	{
		Hide();
	}
}

/*
================
idBeam::WriteToSnapshot
================
*/
void idBeam::WriteToSnapshot( idBitMsg& msg ) const
{
	GetPhysics()->WriteToSnapshot( msg );
	WriteBindToSnapshot( msg );
	WriteColorToSnapshot( msg );
	msg.WriteFloat( renderEntity.shaderParms[SHADERPARM_BEAM_END_X] );
	msg.WriteFloat( renderEntity.shaderParms[SHADERPARM_BEAM_END_Y] );
	msg.WriteFloat( renderEntity.shaderParms[SHADERPARM_BEAM_END_Z] );
}

/*
================
idBeam::ReadFromSnapshot
================
*/
void idBeam::ReadFromSnapshot( const idBitMsg& msg )
{
	GetPhysics()->ReadFromSnapshot( msg );
	ReadBindFromSnapshot( msg );
	ReadColorFromSnapshot( msg );
	renderEntity.shaderParms[SHADERPARM_BEAM_END_X] = msg.ReadFloat();
	renderEntity.shaderParms[SHADERPARM_BEAM_END_Y] = msg.ReadFloat();
	renderEntity.shaderParms[SHADERPARM_BEAM_END_Z] = msg.ReadFloat();
	if( msg.HasChanged() )
	{
		UpdateVisuals();
	}
}


/*
===============================================================================

	idLiquid

===============================================================================
*/

CLASS_DECLARATION( idEntity, idLiquid )
EVENT( EV_Touch,			idLiquid::Event_Touch )
END_CLASS

/*
================
idLiquid::Save
================
*/
void idLiquid::Save( idSaveGame* savefile ) const
{
	// Nothing to save
}

/*
================
idLiquid::Restore
================
*/
void idLiquid::Restore( idRestoreGame* savefile )
{
	//FIXME: NO!
	Spawn();
}

/*
================
idLiquid::Spawn
================
*/
void idLiquid::Spawn()
{
	/*
		model = dynamic_cast<idRenderModelLiquid *>( renderEntity.hModel );
		if ( !model ) {
			gameLocal.Error( "Entity '%s' must have liquid model", name.c_str() );
		}
		model->Reset();
		GetPhysics()->SetContents( CONTENTS_TRIGGER );
	*/
}

/*
================
idLiquid::Event_Touch
================
*/
void idLiquid::Event_Touch( idEntity* other, trace_t* trace )
{
	// FIXME: for QuakeCon
	/*
		if ( common->IsClient() ) {
			return;
		}

		idVec3 pos;

		pos = other->GetPhysics()->GetOrigin() - GetPhysics()->GetOrigin();
		model->IntersectBounds( other->GetPhysics()->GetBounds().Translate( pos ), -10.0f );
	*/
}
