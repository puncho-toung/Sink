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

#if defined( DMAP )
	#include "Anim.h"

	idAnimManager				animationLib;
#else
	#include "../Game_local.h"
#endif

#include "Anim_Blend_local.h"

const char* channelNames[ ANIM_NumAnimChannels ] =
{
	"all", "torso", "legs", "head", "eyelids"
};

/***********************************************************************

	idAnim

***********************************************************************/

/*
=====================
idAnim::idAnim
=====================
*/
idAnim::idAnim()
{
	modelDef = NULL;
	numAnims = 0;
	memset( anims, 0, sizeof( anims ) );
	memset( &flags, 0, sizeof( flags ) );
}

/*
=====================
idAnim::idAnim
=====================
*/
idAnim::idAnim( const idDeclModelDef* modelDef, const idAnim* anim )
{
	int i;

	this->modelDef = modelDef;
	numAnims = anim->numAnims;
	name = anim->name;
	realname = anim->realname;
	flags = anim->flags;

	memset( anims, 0, sizeof( anims ) );
	for( i = 0; i < numAnims; i++ )
	{
		anims[ i ] = anim->anims[ i ];
		anims[ i ]->IncreaseRefs();
	}

	frameLookup.SetNum( anim->frameLookup.Num() );
	memcpy( frameLookup.Ptr(), anim->frameLookup.Ptr(), frameLookup.MemoryUsed() );

	frameCommands.SetNum( anim->frameCommands.Num() );
	for( i = 0; i < frameCommands.Num(); i++ )
	{
		frameCommands[ i ] = anim->frameCommands[ i ];
		if( anim->frameCommands[ i ].string )
		{
			frameCommands[ i ].string = new( TAG_ANIM ) idStr( *anim->frameCommands[ i ].string );
		}
	}
}

/*
=====================
idAnim::~idAnim
=====================
*/
idAnim::~idAnim()
{
	int i;

	for( i = 0; i < numAnims; i++ )
	{
		anims[ i ]->DecreaseRefs();
	}

	for( i = 0; i < frameCommands.Num(); i++ )
	{
		delete frameCommands[ i ].string;
	}
}

/*
=====================
idAnim::SetAnim
=====================
*/
void idAnim::SetAnim( const idDeclModelDef* modelDef, const char* sourcename, const char* animname, int num, const idMD5Anim* md5anims[ ANIM_MaxSyncedAnims ] )
{
	int i;

	this->modelDef = modelDef;

	for( i = 0; i < numAnims; i++ )
	{
		anims[ i ]->DecreaseRefs();
		anims[ i ] = NULL;
	}

	assert( ( num > 0 ) && ( num <= ANIM_MaxSyncedAnims ) );
	numAnims	= num;
	realname	= sourcename;
	name		= animname;

	for( i = 0; i < num; i++ )
	{
		anims[ i ] = md5anims[ i ];
		anims[ i ]->IncreaseRefs();
	}

	memset( &flags, 0, sizeof( flags ) );

	for( i = 0; i < frameCommands.Num(); i++ )
	{
		delete frameCommands[ i ].string;
	}

	frameLookup.Clear();
	frameCommands.Clear();
}

/*
=====================
idAnim::Name
=====================
*/
const char* idAnim::Name() const
{
	return name;
}

/*
=====================
idAnim::FullName
=====================
*/
const char* idAnim::FullName() const
{
	return realname;
}

/*
=====================
idAnim::MD5Anim

index 0 will never be NULL.  Any anim >= NumAnims will return NULL.
=====================
*/
const idMD5Anim* idAnim::MD5Anim( int num ) const
{
	if( anims[0] == NULL )
	{
		return NULL;
	}
	return anims[ num ];
}

/*
=====================
idAnim::ModelDef
=====================
*/
const idDeclModelDef* idAnim::ModelDef() const
{
	return modelDef;
}

/*
=====================
idAnim::Length
=====================
*/
int idAnim::Length() const
{
	if( !anims[ 0 ] )
	{
		return 0;
	}

	return anims[ 0 ]->Length();
}

/*
=====================
idAnim::NumFrames
=====================
*/
int	idAnim::NumFrames() const
{
	if( !anims[ 0 ] )
	{
		return 0;
	}

	return anims[ 0 ]->NumFrames();
}

/*
=====================
idAnim::NumAnims
=====================
*/
int	idAnim::NumAnims() const
{
	return numAnims;
}

/*
=====================
idAnim::TotalMovementDelta
=====================
*/
const idVec3& idAnim::TotalMovementDelta() const
{
	if( !anims[ 0 ] )
	{
		return vec3_zero;
	}

	return anims[ 0 ]->TotalMovementDelta();
}

/*
=====================
idAnim::GetOrigin
=====================
*/
bool idAnim::GetOrigin( idVec3& offset, int animNum, int currentTime, int cyclecount ) const
{
	if( !anims[ animNum ] )
	{
		offset.Zero();
		return false;
	}

	anims[ animNum ]->GetOrigin( offset, currentTime, cyclecount );
	return true;
}

/*
=====================
idAnim::GetOriginRotation
=====================
*/
bool idAnim::GetOriginRotation( idQuat& rotation, int animNum, int currentTime, int cyclecount ) const
{
	if( !anims[ animNum ] )
	{
		rotation.Set( 0.0f, 0.0f, 0.0f, 1.0f );
		return false;
	}

	anims[ animNum ]->GetOriginRotation( rotation, currentTime, cyclecount );
	return true;
}

/*
=====================
idAnim::GetBounds
=====================
*/
bool idAnim::GetBounds( idBounds& bounds, int animNum, int currentTime, int cyclecount ) const
{
	if( !anims[ animNum ] )
	{
		return false;
	}

	anims[ animNum ]->GetBounds( bounds, currentTime, cyclecount );
	return true;
}


/*
=====================
idAnim::AddFrameCommand

Returns NULL if no error.
=====================
*/
idStr idAnim::AddFrameCommand( const idDeclModelDef* modelDef, int framenum, idLexer& src, const idDict* def )
{
	int					i;
	int					index;
	idStr				text;
	idStr				funcname;
	frameCommand_t		fc;
	idToken				token;
	const jointInfo_t*	jointInfo;

	// make sure we're within bounds
	if( ( framenum < 1 ) || ( framenum > anims[ 0 ]->NumFrames() ) )
	{
		return va( "Frame %d out of range", framenum );
	}

	// frame numbers are 1 based in .def files, but 0 based internally
	framenum--;

	memset( &fc, 0, sizeof( fc ) );

	if( !src.ReadTokenOnLine( &token ) )
	{
		return "Unexpected end of line";
	}
	if( token == "call" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_SCRIPTFUNCTION;
#if !defined( DMAP )
		fc.function = gameLocal.program.FindFunction( token );
		if( !fc.function )
		{
			return va( "Function '%s' not found", token.c_str() );
		}
#endif
		fc.string = new( TAG_ANIM ) idStr( token );
	}
	else if( token == "object_call" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_SCRIPTFUNCTIONOBJECT;
		fc.string = new( TAG_ANIM ) idStr( token );
	}
	else if( token == "event" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_EVENTFUNCTION;
#if !defined( DMAP )
		const idEventDef* ev = idEventDef::FindEvent( token );
		if( !ev )
		{
			return va( "Event '%s' not found", token.c_str() );
		}
		if( ev->GetNumArgs() != 0 )
		{
			return va( "Event '%s' has arguments", token.c_str() );
		}
#endif
		fc.string = new( TAG_ANIM ) idStr( token );
	}
	else if( token == "sound" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_SOUND;
		if( !token.Cmpn( "snd_", 4 ) )
		{
			fc.string = new( TAG_ANIM ) idStr( token );
		}
		else
		{
#if !defined( DMAP )
			fc.soundShader = declManager->FindSound( token );
			if( fc.soundShader->GetState() == DS_DEFAULTED )
			{
				gameLocal.Warning( "Sound '%s' not found", token.c_str() );
			}
#endif
		}
	}
	else if( token == "sound_voice" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_SOUND_VOICE;
		if( !token.Cmpn( "snd_", 4 ) )
		{
			fc.string = new( TAG_ANIM ) idStr( token );
		}
		else
		{
#if !defined( DMAP )
			fc.soundShader = declManager->FindSound( token );
			if( fc.soundShader->GetState() == DS_DEFAULTED )
			{
				gameLocal.Warning( "Sound '%s' not found", token.c_str() );
			}
#endif
		}
	}
	else if( token == "sound_voice2" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_SOUND_VOICE2;
		if( !token.Cmpn( "snd_", 4 ) )
		{
			fc.string = new( TAG_ANIM ) idStr( token );
		}
		else
		{
#if !defined( DMAP )
			fc.soundShader = declManager->FindSound( token );
			if( fc.soundShader->GetState() == DS_DEFAULTED )
			{
				gameLocal.Warning( "Sound '%s' not found", token.c_str() );
			}
#endif
		}
	}
	else if( token == "sound_body" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_SOUND_BODY;
		if( !token.Cmpn( "snd_", 4 ) )
		{
			fc.string = new( TAG_ANIM ) idStr( token );
		}
		else
		{
#if !defined( DMAP )
			fc.soundShader = declManager->FindSound( token );
			if( fc.soundShader->GetState() == DS_DEFAULTED )
			{
				gameLocal.Warning( "Sound '%s' not found", token.c_str() );
			}
#endif
		}
	}
	else if( token == "sound_body2" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_SOUND_BODY2;
		if( !token.Cmpn( "snd_", 4 ) )
		{
			fc.string = new( TAG_ANIM ) idStr( token );
		}
		else
		{
#if !defined( DMAP )
			fc.soundShader = declManager->FindSound( token );
			if( fc.soundShader->GetState() == DS_DEFAULTED )
			{
				gameLocal.Warning( "Sound '%s' not found", token.c_str() );
			}
#endif
		}
	}
	else if( token == "sound_body3" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_SOUND_BODY3;
		if( !token.Cmpn( "snd_", 4 ) )
		{
			fc.string = new( TAG_ANIM ) idStr( token );
		}
		else
		{
#if !defined( DMAP )
			fc.soundShader = declManager->FindSound( token );
			if( fc.soundShader->GetState() == DS_DEFAULTED )
			{
				gameLocal.Warning( "Sound '%s' not found", token.c_str() );
			}
#endif
		}
	}
	else if( token == "sound_weapon" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_SOUND_WEAPON;
		if( !token.Cmpn( "snd_", 4 ) )
		{
			fc.string = new( TAG_ANIM ) idStr( token );
		}
		else
		{
#if !defined( DMAP )
			fc.soundShader = declManager->FindSound( token );
			if( fc.soundShader->GetState() == DS_DEFAULTED )
			{
				gameLocal.Warning( "Sound '%s' not found", token.c_str() );
			}
#endif
		}
	}
	else if( token == "sound_global" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_SOUND_GLOBAL;
		if( !token.Cmpn( "snd_", 4 ) )
		{
			fc.string = new( TAG_ANIM ) idStr( token );
		}
		else
		{
#if !defined( DMAP )
			fc.soundShader = declManager->FindSound( token );
			if( fc.soundShader->GetState() == DS_DEFAULTED )
			{
				gameLocal.Warning( "Sound '%s' not found", token.c_str() );
			}
#endif
		}
	}
	else if( token == "sound_item" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_SOUND_ITEM;
		if( !token.Cmpn( "snd_", 4 ) )
		{
			fc.string = new( TAG_ANIM ) idStr( token );
		}
		else
		{
#if !defined( DMAP )
			fc.soundShader = declManager->FindSound( token );
			if( fc.soundShader->GetState() == DS_DEFAULTED )
			{
				gameLocal.Warning( "Sound '%s' not found", token.c_str() );
			}
#endif
		}
	}
	else if( token == "sound_chatter" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_SOUND_CHATTER;
		if( !token.Cmpn( "snd_", 4 ) )
		{
			fc.string = new( TAG_ANIM ) idStr( token );
		}
		else
		{
#if !defined( DMAP )
			fc.soundShader = declManager->FindSound( token );
			if( fc.soundShader->GetState() == DS_DEFAULTED )
			{
				gameLocal.Warning( "Sound '%s' not found", token.c_str() );
			}
#endif
		}
	}
	else if( token == "skin" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_SKIN;
		if( token == "none" )
		{
			fc.skin = NULL;
		}
		else
		{
			fc.skin = declManager->FindSkin( token );
			if( !fc.skin )
			{
				return va( "Skin '%s' not found", token.c_str() );
			}
		}
	}
	else if( token == "fx" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_FX;
#if !defined( DMAP )
		if( !declManager->FindType( DECL_FX, token.c_str() ) )
		{
			return va( "fx '%s' not found", token.c_str() );
		}
#endif
		fc.string = new( TAG_ANIM ) idStr( token );
	}
	else if( token == "trigger" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_TRIGGER;
		fc.string = new( TAG_ANIM ) idStr( token );
	}
	else if( token == "triggerSmokeParticle" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_TRIGGER_SMOKE_PARTICLE;
#if !defined( DMAP )
		if( !declManager->FindType( DECL_PARTICLE, token.c_str() ) )
		{
			return va( "Particle '%s' not found", token.c_str() );
		}
#endif
		fc.string = new( TAG_ANIM ) idStr( token );
	}
	else if( token == "melee" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_MELEE;
#if !defined( DMAP )
		if( !gameLocal.FindEntityDef( token.c_str(), false ) )
		{
			return va( "Unknown entityDef '%s'", token.c_str() );
		}
#endif
		fc.string = new( TAG_ANIM ) idStr( token );
	}
	else if( token == "direct_damage" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_DIRECTDAMAGE;
#if !defined( DMAP )
		if( !gameLocal.FindEntityDef( token.c_str(), false ) )
		{
			return va( "Unknown entityDef '%s'", token.c_str() );
		}
#endif
		fc.string = new( TAG_ANIM ) idStr( token );
	}
	else if( token == "attack_begin" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_BEGINATTACK;
#if !defined( DMAP )
		if( !gameLocal.FindEntityDef( token.c_str(), false ) )
		{
			return va( "Unknown entityDef '%s'", token.c_str() );
		}
#endif
		fc.string = new( TAG_ANIM ) idStr( token );
	}
	else if( token == "attack_end" )
	{
		fc.type = FC_ENDATTACK;
	}
	else if( token == "muzzle_flash" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		if( ( token != "" ) && !modelDef->FindJoint( token ) )
		{
			return va( "Joint '%s' not found", token.c_str() );
		}
		fc.type = FC_MUZZLEFLASH;
		fc.string = new( TAG_ANIM ) idStr( token );
	}
	else if( token == "create_missile" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		if( !modelDef->FindJoint( token ) )
		{
			return va( "Joint '%s' not found", token.c_str() );
		}
		fc.type = FC_CREATEMISSILE;
		fc.string = new( TAG_ANIM ) idStr( token );
	}
	else if( token == "launch_missile" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		if( !modelDef->FindJoint( token ) )
		{
			return va( "Joint '%s' not found", token.c_str() );
		}
		fc.type = FC_LAUNCHMISSILE;
		fc.string = new( TAG_ANIM ) idStr( token );
	}
	else if( token == "fire_missile_at_target" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		jointInfo = modelDef->FindJoint( token );
		if( !jointInfo )
		{
			return va( "Joint '%s' not found", token.c_str() );
		}
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_FIREMISSILEATTARGET;
		fc.string = new( TAG_ANIM ) idStr( token );
		fc.index = jointInfo->num;
	}
	else if( token == "launch_projectile" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		if( !declManager->FindDeclWithoutParsing( DECL_ENTITYDEF, token, false ) )
		{
			return "Unknown projectile def";
		}
		fc.type = FC_LAUNCH_PROJECTILE;
		fc.string = new( TAG_ANIM ) idStr( token );
	}
	else if( token == "trigger_fx" )
	{

		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		jointInfo = modelDef->FindJoint( token );
		if( !jointInfo )
		{
			return va( "Joint '%s' not found", token.c_str() );
		}
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
#if !defined( DMAP )
		if( !declManager->FindType( DECL_FX, token, false ) )
		{
			return "Unknown FX def";
		}
#endif

		fc.type = FC_TRIGGER_FX;
		fc.string = new( TAG_ANIM ) idStr( token );
		fc.index = jointInfo->num;

	}
	else if( token == "start_emitter" )
	{

		idStr str;
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		str = token + " ";

		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		jointInfo = modelDef->FindJoint( token );
		if( !jointInfo )
		{
			return va( "Joint '%s' not found", token.c_str() );
		}
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		if( !declManager->FindType( DECL_PARTICLE, token.c_str() ) )
		{
			return va( "Particle '%s' not found", token.c_str() );
		}
		str += token;
		fc.type = FC_START_EMITTER;
		fc.string = new( TAG_ANIM ) idStr( str );
		fc.index = jointInfo->num;

	}
	else if( token == "stop_emitter" )
	{

		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_STOP_EMITTER;
		fc.string = new( TAG_ANIM ) idStr( token );
	}
	else if( token == "footstep" )
	{
		fc.type = FC_FOOTSTEP;
	}
	else if( token == "leftfoot" )
	{
		fc.type = FC_LEFTFOOT;
	}
	else if( token == "rightfoot" )
	{
		fc.type = FC_RIGHTFOOT;
	}
	else if( token == "enableEyeFocus" )
	{
		fc.type = FC_ENABLE_EYE_FOCUS;
	}
	else if( token == "disableEyeFocus" )
	{
		fc.type = FC_DISABLE_EYE_FOCUS;
	}
	else if( token == "disableGravity" )
	{
		fc.type = FC_DISABLE_GRAVITY;
	}
	else if( token == "enableGravity" )
	{
		fc.type = FC_ENABLE_GRAVITY;
	}
	else if( token == "jump" )
	{
		fc.type = FC_JUMP;
	}
	else if( token == "enableClip" )
	{
		fc.type = FC_ENABLE_CLIP;
	}
	else if( token == "disableClip" )
	{
		fc.type = FC_DISABLE_CLIP;
	}
	else if( token == "enableWalkIK" )
	{
		fc.type = FC_ENABLE_WALK_IK;
	}
	else if( token == "disableWalkIK" )
	{
		fc.type = FC_DISABLE_WALK_IK;
	}
	else if( token == "enableLegIK" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_ENABLE_LEG_IK;
		fc.index = atoi( token );
	}
	else if( token == "disableLegIK" )
	{
		if( !src.ReadTokenOnLine( &token ) )
		{
			return "Unexpected end of line";
		}
		fc.type = FC_DISABLE_LEG_IK;
		fc.index = atoi( token );
	}
	else if( token == "recordDemo" )
	{
		fc.type = FC_RECORDDEMO;
		if( src.ReadTokenOnLine( &token ) )
		{
			fc.string = new( TAG_ANIM ) idStr( token );
		}
	}
	else if( token == "aviGame" )
	{
		fc.type = FC_AVIGAME;
		if( src.ReadTokenOnLine( &token ) )
		{
			fc.string = new( TAG_ANIM ) idStr( token );
		}
	}
	else
	{
		return va( "Unknown command '%s'", token.c_str() );
	}

	// check if we've initialized the frame lookup table (or if a reloaded clip grew larger)
	const int animFrames = anims[ 0 ]->NumFrames();
	if( frameLookup.Num() < animFrames )
	{
		const int oldNum = frameLookup.Num();
		frameLookup.SetGranularity( 1 );
		frameLookup.SetNum( animFrames );
		for( i = oldNum; i < animFrames; i++ )
		{
			frameLookup[ i ].num = 0;
			frameLookup[ i ].firstCommand = frameCommands.Num();
		}
	}

	// allocate space for a new command
	frameCommands.Alloc();

	// calculate the index of the new command
	index = frameLookup[ framenum ].firstCommand + frameLookup[ framenum ].num;

	// move all commands from our index onward up one to give us space for our new command
	for( i = frameCommands.Num() - 1; i > index; i-- )
	{
		frameCommands[ i ] = frameCommands[ i - 1 ];
	}

	// fix the indices of any later frames to account for the inserted command
	for( i = framenum + 1; i < frameLookup.Num(); i++ )
	{
		frameLookup[ i ].firstCommand++;
	}

	// store the new command
	frameCommands[ index ] = fc;

	// increase the number of commands on this frame
	frameLookup[ framenum ].num++;

	// return with no error
	return NULL;
}

#if !defined( DMAP )
/*
=====================
idAnim::CallFrameCommands
=====================
*/
void idAnim::CallFrameCommands( idEntity* ent, int from, int to ) const
{
	int index;
	int end;
	int frame;
	int numframes;

	if( !anims[ 0 ] || !frameLookup.Num() )
	{
		return;
	}

	numframes = anims[ 0 ]->NumFrames();
	if( numframes <= 0 || to < 0 || to >= numframes )
	{
		return;
	}

	frame = ( from < -1 ) ? -1 : from;
	while( frame != to )
	{
		frame++;
		if( frame >= numframes )
		{
			frame = 0;
		}

		// reloadAnims may reload a clip with more frames than frameLookup was sized for
		if( frame >= frameLookup.Num() )
		{
			continue;
		}

		index = frameLookup[ frame ].firstCommand;
		end = index + frameLookup[ frame ].num;
		while( index < end )
		{
			const frameCommand_t& command = frameCommands[ index++ ];
			switch( command.type )
			{
				case FC_SCRIPTFUNCTION:
				{
					if( command.function != NULL )
					{
						gameLocal.CallFrameCommand( ent, command.function );
					}
					break;
				}
				case FC_SCRIPTFUNCTIONOBJECT:
				{
					gameLocal.CallObjectFrameCommand( ent, command.string->c_str() );
					break;
				}
				case FC_EVENTFUNCTION:
				{
					const idEventDef* ev = idEventDef::FindEvent( command.string->c_str() );
					ent->ProcessEvent( ev );
					break;
				}
				case FC_SOUND:
				{
					if( !command.soundShader )
					{
						if( !ent->StartSound( command.string->c_str(), SND_CHANNEL_ANY, 0, false, NULL ) )
						{
							gameLocal.Warning( "Framecommand 'sound' on entity '%s', anim '%s', frame %d: Could not find sound '%s'",
											   ent->name.c_str(), FullName(), frame + 1, command.string->c_str() );
						}
					}
					else
					{
						ent->StartSoundShader( command.soundShader, SND_CHANNEL_ANY, 0, false, NULL );
					}
					break;
				}
				case FC_SOUND_VOICE:
				{
					if( !command.soundShader )
					{
						if( !ent->StartSound( command.string->c_str(), SND_CHANNEL_VOICE, 0, false, NULL ) )
						{
							gameLocal.Warning( "Framecommand 'sound_voice' on entity '%s', anim '%s', frame %d: Could not find sound '%s'",
											   ent->name.c_str(), FullName(), frame + 1, command.string->c_str() );
						}
					}
					else
					{
						ent->StartSoundShader( command.soundShader, SND_CHANNEL_VOICE, 0, false, NULL );
					}
					break;
				}
				case FC_SOUND_VOICE2:
				{
					if( !command.soundShader )
					{
						if( !ent->StartSound( command.string->c_str(), SND_CHANNEL_VOICE2, 0, false, NULL ) )
						{
							gameLocal.Warning( "Framecommand 'sound_voice2' on entity '%s', anim '%s', frame %d: Could not find sound '%s'",
											   ent->name.c_str(), FullName(), frame + 1, command.string->c_str() );
						}
					}
					else
					{
						ent->StartSoundShader( command.soundShader, SND_CHANNEL_VOICE2, 0, false, NULL );
					}
					break;
				}
				case FC_SOUND_BODY:
				{
					if( !command.soundShader )
					{
						if( !ent->StartSound( command.string->c_str(), SND_CHANNEL_BODY, 0, false, NULL ) )
						{
							gameLocal.Warning( "Framecommand 'sound_body' on entity '%s', anim '%s', frame %d: Could not find sound '%s'",
											   ent->name.c_str(), FullName(), frame + 1, command.string->c_str() );
						}
					}
					else
					{
						ent->StartSoundShader( command.soundShader, SND_CHANNEL_BODY, 0, false, NULL );
					}
					break;
				}
				case FC_SOUND_BODY2:
				{
					if( !command.soundShader )
					{
						if( !ent->StartSound( command.string->c_str(), SND_CHANNEL_BODY2, 0, false, NULL ) )
						{
							gameLocal.Warning( "Framecommand 'sound_body2' on entity '%s', anim '%s', frame %d: Could not find sound '%s'",
											   ent->name.c_str(), FullName(), frame + 1, command.string->c_str() );
						}
					}
					else
					{
						ent->StartSoundShader( command.soundShader, SND_CHANNEL_BODY2, 0, false, NULL );
					}
					break;
				}
				case FC_SOUND_BODY3:
				{
					if( !command.soundShader )
					{
						if( !ent->StartSound( command.string->c_str(), SND_CHANNEL_BODY3, 0, false, NULL ) )
						{
							gameLocal.Warning( "Framecommand 'sound_body3' on entity '%s', anim '%s', frame %d: Could not find sound '%s'",
											   ent->name.c_str(), FullName(), frame + 1, command.string->c_str() );
						}
					}
					else
					{
						ent->StartSoundShader( command.soundShader, SND_CHANNEL_BODY3, 0, false, NULL );
					}
					break;
				}
				case FC_SOUND_WEAPON:
				{
					if( !command.soundShader )
					{
						if( !ent->StartSound( command.string->c_str(), SND_CHANNEL_WEAPON, 0, false, NULL ) )
						{
							gameLocal.Warning( "Framecommand 'sound_weapon' on entity '%s', anim '%s', frame %d: Could not find sound '%s'",
											   ent->name.c_str(), FullName(), frame + 1, command.string->c_str() );
						}
					}
					else
					{
						ent->StartSoundShader( command.soundShader, SND_CHANNEL_WEAPON, 0, false, NULL );
					}
					break;
				}
				case FC_SOUND_GLOBAL:
				{
					if( !command.soundShader )
					{
						if( !ent->StartSound( command.string->c_str(), SND_CHANNEL_ANY, SSF_GLOBAL, false, NULL ) )
						{
							gameLocal.Warning( "Framecommand 'sound_global' on entity '%s', anim '%s', frame %d: Could not find sound '%s'",
											   ent->name.c_str(), FullName(), frame + 1, command.string->c_str() );
						}
					}
					else
					{
						ent->StartSoundShader( command.soundShader, SND_CHANNEL_ANY, SSF_GLOBAL, false, NULL );
					}
					break;
				}
				case FC_SOUND_ITEM:
				{
					if( !command.soundShader )
					{
						if( !ent->StartSound( command.string->c_str(), SND_CHANNEL_ITEM, 0, false, NULL ) )
						{
							gameLocal.Warning( "Framecommand 'sound_item' on entity '%s', anim '%s', frame %d: Could not find sound '%s'",
											   ent->name.c_str(), FullName(), frame + 1, command.string->c_str() );
						}
					}
					else
					{
						ent->StartSoundShader( command.soundShader, SND_CHANNEL_ITEM, 0, false, NULL );
					}
					break;
				}
				case FC_SOUND_CHATTER:
				{
					if( ent->CanPlayChatterSounds() )
					{
						if( !command.soundShader )
						{
							if( !ent->StartSound( command.string->c_str(), SND_CHANNEL_VOICE, 0, false, NULL ) )
							{
								gameLocal.Warning( "Framecommand 'sound_chatter' on entity '%s', anim '%s', frame %d: Could not find sound '%s'",
												   ent->name.c_str(), FullName(), frame + 1, command.string->c_str() );
							}
						}
						else
						{
							ent->StartSoundShader( command.soundShader, SND_CHANNEL_VOICE, 0, false, NULL );
						}
					}
					break;
				}
				case FC_FX:
				{
					idEntityFx::StartFx( command.string->c_str(), NULL, NULL, ent, true );
					break;
				}
				case FC_SKIN:
				{
					ent->SetSkin( command.skin );
					break;
				}
				case FC_TRIGGER:
				{
					idEntity* target;

					target = gameLocal.FindEntity( command.string->c_str() );
					if( target )
					{
						//puncho start - map scripts on clients (P1-I2)
						if( g_scriptCensus.GetBool() )
						{
							gameLocal.Printf( "census %c frametrigger %s from %s\n", common->IsClient() ? 'C' : 'S', target->name.c_str(), ent->name.c_str() );
						}
						//puncho end
						SetTimeState ts( target->GetTimeGroup() );
						target->Signal( SIG_TRIGGER );
						target->ProcessEvent( &EV_Activate, ent );
						target->TriggerGuis();
					}
					else
					{
						gameLocal.Warning( "Framecommand 'trigger' on entity '%s', anim '%s', frame %d: Could not find entity '%s'",
										   ent->name.c_str(), FullName(), frame + 1, command.string->c_str() );
					}
					break;
				}
				case FC_TRIGGER_SMOKE_PARTICLE:
				{
					ent->ProcessEvent( &AI_TriggerParticles, command.string->c_str() );
					break;
				}
				case FC_MELEE:
				{
					ent->ProcessEvent( &AI_AttackMelee, command.string->c_str() );
					break;
				}
				case FC_DIRECTDAMAGE:
				{
					ent->ProcessEvent( &AI_DirectDamage, command.string->c_str() );
					break;
				}
				case FC_BEGINATTACK:
				{
					ent->ProcessEvent( &AI_BeginAttack, command.string->c_str() );
					break;
				}
				case FC_ENDATTACK:
				{
					ent->ProcessEvent( &AI_EndAttack );
					break;
				}
				case FC_MUZZLEFLASH:
				{
					ent->ProcessEvent( &AI_MuzzleFlash, command.string->c_str() );
					break;
				}
				case FC_CREATEMISSILE:
				{
					ent->ProcessEvent( &AI_CreateMissile, command.string->c_str() );
					break;
				}
				case FC_LAUNCHMISSILE:
				{
					ent->ProcessEvent( &AI_AttackMissile, command.string->c_str() );
					break;
				}
				case FC_FIREMISSILEATTARGET:
				{
					ent->ProcessEvent( &AI_FireMissileAtTarget, modelDef->GetJointName( command.index ), command.string->c_str() );
					break;
				}
				case FC_LAUNCH_PROJECTILE:
				{
					ent->ProcessEvent( &AI_LaunchProjectile, command.string->c_str() );
					break;
				}
				case FC_TRIGGER_FX:
				{
					ent->ProcessEvent( &AI_TriggerFX, modelDef->GetJointName( command.index ), command.string->c_str() );
					break;
				}
				case FC_START_EMITTER:
				{
					int index = command.string->Find( " " );
					if( index >= 0 )
					{
						idStr name = command.string->Left( index );
						idStr particle = command.string->Right( command.string->Length() - index - 1 );
						ent->ProcessEvent( &AI_StartEmitter, name.c_str(), modelDef->GetJointName( command.index ), particle.c_str() );
					}
					break;
				}

				case FC_STOP_EMITTER:
				{
					ent->ProcessEvent( &AI_StopEmitter, command.string->c_str() );
					break;
				}
				case FC_FOOTSTEP :
				{
					ent->ProcessEvent( &EV_Footstep );
					break;
				}
				case FC_LEFTFOOT:
				{
					ent->ProcessEvent( &EV_FootstepLeft );
					break;
				}
				case FC_RIGHTFOOT:
				{
					ent->ProcessEvent( &EV_FootstepRight );
					break;
				}
				case FC_ENABLE_EYE_FOCUS:
				{
					ent->ProcessEvent( &AI_EnableEyeFocus );
					break;
				}
				case FC_DISABLE_EYE_FOCUS:
				{
					ent->ProcessEvent( &AI_DisableEyeFocus );
					break;
				}
				case FC_DISABLE_GRAVITY:
				{
					ent->ProcessEvent( &AI_DisableGravity );
					break;
				}
				case FC_ENABLE_GRAVITY:
				{
					ent->ProcessEvent( &AI_EnableGravity );
					break;
				}
				case FC_JUMP:
				{
					ent->ProcessEvent( &AI_JumpFrame );
					break;
				}
				case FC_ENABLE_CLIP:
				{
					ent->ProcessEvent( &AI_EnableClip );
					break;
				}
				case FC_DISABLE_CLIP:
				{
					ent->ProcessEvent( &AI_DisableClip );
					break;
				}
				case FC_ENABLE_WALK_IK:
				{
					ent->ProcessEvent( &EV_EnableWalkIK );
					break;
				}
				case FC_DISABLE_WALK_IK:
				{
					ent->ProcessEvent( &EV_DisableWalkIK );
					break;
				}
				case FC_ENABLE_LEG_IK:
				{
					ent->ProcessEvent( &EV_EnableLegIK, command.index );
					break;
				}
				case FC_DISABLE_LEG_IK:
				{
					ent->ProcessEvent( &EV_DisableLegIK, command.index );
					break;
				}
				case FC_RECORDDEMO:
				{
					if( command.string )
					{
						cmdSystem->BufferCommandText( CMD_EXEC_NOW, va( "recordDemo %s", command.string->c_str() ) );
					}
					else
					{
						cmdSystem->BufferCommandText( CMD_EXEC_NOW, "stoprecording" );
					}
					break;
				}
				case FC_AVIGAME:
				{
					if( command.string )
					{
						cmdSystem->BufferCommandText( CMD_EXEC_NOW, va( "aviGame %s", command.string->c_str() ) );
					}
					else
					{
						cmdSystem->BufferCommandText( CMD_EXEC_NOW, "aviGame" );
					}
					break;
				}
			}
		}
	}
}
#endif // #if !defined( DMAP )

/*
=====================
idAnim::FindFrameForFrameCommand
=====================
*/
int	idAnim::FindFrameForFrameCommand( frameCommandType_t framecommand, const frameCommand_t** command ) const
{
	int frame;
	int index;
	int numframes;
	int end;

	if( !frameCommands.Num() || !anims[ 0 ] || !frameLookup.Num() )
	{
		return -1;
	}

	numframes = Min( anims[ 0 ]->NumFrames(), frameLookup.Num() );
	for( frame = 0; frame < numframes; frame++ )
	{
		end = frameLookup[ frame ].firstCommand + frameLookup[ frame ].num;
		for( index = frameLookup[ frame ].firstCommand; index < end; index++ )
		{
			if( frameCommands[ index ].type == framecommand )
			{
				if( command )
				{
					*command = &frameCommands[ index ];
				}
				return frame;
			}
		}
	}

	if( command )
	{
		*command = NULL;
	}

	return -1;
}

/*
=====================
idAnim::HasFrameCommands
=====================
*/
bool idAnim::HasFrameCommands() const
{
	if( !frameCommands.Num() )
	{
		return false;
	}
	return true;
}

/*
=====================
idAnim::SetAnimFlags
=====================
*/
void idAnim::SetAnimFlags( const animFlags_t& animflags )
{
	flags = animflags;
}

/*
=====================
idAnim::GetAnimFlags
=====================
*/
const animFlags_t& idAnim::GetAnimFlags() const
{
	return flags;
}

void idAnim::TouchMedia()
{
	for( int i = 0; i < frameCommands.Num(); i++ )
	{
		frameCommand_t& command = frameCommands[i];
		if( command.type >= FC_SOUND && command.type <= FC_SOUND_CHATTER )
		{
			if( command.string == NULL && command.soundShader != NULL )
			{
				declManager->FindSound( command.soundShader->GetName() );
			}
		}
		else if( command.type == FC_SKIN && command.skin != NULL )
		{
			declManager->FindSkin( command.skin->GetName() );
		}
		else if( ( command.type == FC_FX || command.type == FC_TRIGGER_FX ) && command.string != NULL )
		{
			declManager->FindType( DECL_FX, command.string->c_str() );
		}
		else if( command.type == FC_TRIGGER_SMOKE_PARTICLE && command.string != NULL )
		{
			declManager->FindType( DECL_PARTICLE, command.string->c_str() );
		}
		else if( command.type == FC_START_EMITTER && command.string != NULL )
		{
			const int space = command.string->Find( ' ' );
			if( space >= 0 )
			{
				declManager->FindType( DECL_PARTICLE, command.string->c_str() + space + 1 );
			}
		}
#if !defined( DMAP )
		else if( command.type == FC_SCRIPTFUNCTION )
		{
			// Script storage is reset at map shutdown; never dereference the old function.
			command.function = command.string != NULL ? gameLocal.program.FindFunction( command.string->c_str() ) : NULL;
			if( command.function == NULL )
			{
				gameLocal.Warning( "retained anim %s cannot rebind script callback %s", FullName(), command.string != NULL ? command.string->c_str() : "<missing name>" );
			}
		}
#endif
	}
}
