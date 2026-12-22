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
#include "Entity_local.h"

/***********************************************************************

  Script functions

***********************************************************************/

/*
================
idEntity::ShouldConstructScriptObjectAtSpawn

Called during idEntity::Spawn to see if it should construct the script object or not.
Overridden by subclasses that need to spawn the script object themselves.
================
*/
bool idEntity::ShouldConstructScriptObjectAtSpawn() const
{
	return true;
}

/*
================
idEntity::ConstructScriptObject

Called during idEntity::Spawn.  Calls the constructor on the script object.
Can be overridden by subclasses when a thread doesn't need to be allocated.
================
*/
idThread* idEntity::ConstructScriptObject()
{
	idThread*		thread;
	const function_t* constructor;

	// init the script object's data
	scriptObject.ClearObject();

	// call script object's constructor
	constructor = scriptObject.GetConstructor();
	if( constructor )
	{
		// start a thread that will initialize after Spawn is done being called
		thread = new idThread();
		thread->SetThreadName( name.c_str() );
		thread->CallFunction( this, constructor, true );
		thread->DelayedStart( 0 );
	}
	else
	{
		thread = NULL;
	}

	// clear out the object's memory
	scriptObject.ClearObject();

	return thread;
}

/*
================
idEntity::DeconstructScriptObject

Called during idEntity::~idEntity.  Calls the destructor on the script object.
Can be overridden by subclasses when a thread doesn't need to be allocated.
Not called during idGameLocal::MapShutdown.
================
*/
void idEntity::DeconstructScriptObject()
{
	idThread*		thread;
	const function_t* destructor;

	// don't bother calling the script object's destructor on map shutdown
	if( gameLocal.GameState() == GAMESTATE_SHUTDOWN )
	{
		return;
	}

	// call script object's destructor
	destructor = scriptObject.GetDestructor();
	if( destructor )
	{
		// start a thread that will run immediately and be destroyed
		thread = new idThread();
		thread->SetThreadName( name.c_str() );
		thread->CallFunction( this, destructor, true );
		thread->Execute();
		delete thread;
	}
}

/*
================
idEntity::HasSignal
================
*/
bool idEntity::HasSignal( signalNum_t signalnum ) const
{
	if( !signals )
	{
		return false;
	}
	assert( ( signalnum >= 0 ) && ( signalnum < NUM_SIGNALS ) );
	return ( signals->signal[ signalnum ].Num() > 0 );
}

/*
================
idEntity::SetSignal
================
*/
void idEntity::SetSignal( signalNum_t signalnum, idThread* thread, const function_t* function )
{
	int			i;
	int			num;
	signal_t	sig;
	int			threadnum;

	assert( ( signalnum >= 0 ) && ( signalnum < NUM_SIGNALS ) );

	if( !signals )
	{
		signals = new( TAG_ENTITY ) signalList_t;
	}

	assert( thread );
	threadnum = thread->GetThreadNum();

	num = signals->signal[ signalnum ].Num();
	for( i = 0; i < num; i++ )
	{
		if( signals->signal[ signalnum ][ i ].threadnum == threadnum )
		{
			signals->signal[ signalnum ][ i ].function = function;
			return;
		}
	}

	if( num >= MAX_SIGNAL_THREADS )
	{
		thread->Error( "Exceeded maximum number of signals per object" );
	}

	sig.threadnum = threadnum;
	sig.function = function;
	signals->signal[ signalnum ].Append( sig );
}

/*
================
idEntity::ClearSignal
================
*/
void idEntity::ClearSignal( idThread* thread, signalNum_t signalnum )
{
	assert( thread );
	if( ( signalnum < 0 ) || ( signalnum >= NUM_SIGNALS ) )
	{
		gameLocal.Error( "Signal out of range" );
		return;
	}

	if( signals == NULL )
	{
		return;
	}

	signals->signal[ signalnum ].Clear();
}

/*
================
idEntity::ClearSignalThread
================
*/
void idEntity::ClearSignalThread( signalNum_t signalnum, idThread* thread )
{
	int	i;
	int	num;
	int	threadnum;

	assert( thread );

	if( ( signalnum < 0 ) || ( signalnum >= NUM_SIGNALS ) )
	{
		gameLocal.Error( "Signal out of range" );
		return;
	}

	if( signals == NULL )
	{
		return;
	}

	threadnum = thread->GetThreadNum();

	num = signals->signal[ signalnum ].Num();
	for( i = 0; i < num; i++ )
	{
		if( signals->signal[ signalnum ][ i ].threadnum == threadnum )
		{
			signals->signal[ signalnum ].RemoveIndex( i );
			return;
		}
	}
}

/*
================
idEntity::Signal
================
*/
void idEntity::Signal( signalNum_t signalnum )
{
	int			i;
	int			num;
	signal_t	sigs[ MAX_SIGNAL_THREADS ];
	idThread*	thread;

	assert( ( signalnum >= 0 ) && ( signalnum < NUM_SIGNALS ) );

	if( !signals )
	{
		return;
	}

	// we copy the signal list since each thread has the potential
	// to end any of the threads in the list.  By copying the list
	// we don't have to worry about the list changing as we're
	// processing it.
	num = signals->signal[ signalnum ].Num();
	for( i = 0; i < num; i++ )
	{
		sigs[ i ] = signals->signal[ signalnum ][ i ];
	}

	// clear out the signal list so that we don't get into an infinite loop
	signals->signal[ signalnum ].Clear();

	for( i = 0; i < num; i++ )
	{
		thread = idThread::GetThread( sigs[ i ].threadnum );
		if( thread )
		{
			thread->CallFunction( this, sigs[ i ].function, true );
			thread->Execute();
		}
	}
}

/*
================
idEntity::SignalEvent
================
*/
void idEntity::SignalEvent( idThread* thread, signalNum_t signalnum )
{
	if( ( signalnum < 0 ) || ( signalnum >= NUM_SIGNALS ) )
	{
		gameLocal.Error( "Signal out of range" );
	}

	if( !signals )
	{
		return;
	}

	Signal( signalnum );
}

/***********************************************************************

  Guis.

***********************************************************************/


/*
================
idEntity::TriggerGuis
================
*/
void idEntity::TriggerGuis()
{
	int i;
	for( i = 0; i < MAX_RENDERENTITY_GUI; i++ )
	{
		if( renderEntity.gui[ i ] )
		{
			renderEntity.gui[ i ]->Trigger( gameLocal.time );
		}
	}
}

/*
================
idEntity::HandleGuiCommands
================
*/
bool idEntity::HandleGuiCommands( idEntity* entityGui, const char* cmds )
{
	idEntity* targetEnt;
	bool ret = false;
	if( entityGui && cmds && *cmds )
	{
		idLexer src;
		idToken token, token2, token3, token4;
		src.LoadMemory( cmds, strlen( cmds ), "guiCommands" );
		while( 1 )
		{

			if( !src.ReadToken( &token ) )
			{
				return ret;
			}

			if( token == ";" )
			{
				continue;
			}

			if( token.Icmp( "activate" ) == 0 )
			{
				bool targets = true;
				if( src.ReadToken( &token2 ) )
				{
					if( token2 == ";" )
					{
						src.UnreadToken( &token2 );
					}
					else
					{
						targets = false;
					}
				}

				if( targets )
				{
					entityGui->ActivateTargets( this );
				}
				else
				{
					idEntity* ent = gameLocal.FindEntity( token2 );
					if( ent )
					{
						ent->Signal( SIG_TRIGGER );
						ent->PostEventMS( &EV_Activate, 0, this );
					}
				}

				entityGui->renderEntity.shaderParms[ SHADERPARM_MODE ] = 1.0f;
				continue;
			}


			if( token.Icmp( "runScript" ) == 0 )
			{
				if( src.ReadToken( &token2 ) )
				{
					while( src.CheckTokenString( "::" ) )
					{
						idToken token3;
						if( !src.ReadToken( &token3 ) )
						{
							gameLocal.Error( "Expecting function name following '::' in gui for entity '%s'", entityGui->name.c_str() );
						}
						token2 += "::" + token3;
					}
					const function_t* func = gameLocal.program.FindFunction( token2 );
					if( !func )
					{
						gameLocal.Error( "Can't find function '%s' for gui in entity '%s'", token2.c_str(), entityGui->name.c_str() );
					}
					else
					{
						idThread* thread = new idThread( func );
						thread->DelayedStart( 0 );
					}
				}
				continue;
			}

			if( token.Icmp( "play" ) == 0 )
			{
				if( src.ReadToken( &token2 ) )
				{
					const idSoundShader* shader = declManager->FindSound( token2 );
					entityGui->StartSoundShader( shader, SND_CHANNEL_ANY, 0, false, NULL );
				}
				continue;
			}

			if( token.Icmp( "setkeyval" ) == 0 )
			{
				if( src.ReadToken( &token2 ) && src.ReadToken( &token3 ) && src.ReadToken( &token4 ) )
				{
					idEntity* ent = gameLocal.FindEntity( token2 );
					if( ent )
					{
						ent->spawnArgs.Set( token3, token4 );
						ent->UpdateChangeableSpawnArgs( NULL );
						ent->UpdateVisuals();
					}
				}
				continue;
			}

			if( token.Icmp( "setshaderparm" ) == 0 )
			{
				if( src.ReadToken( &token2 ) && src.ReadToken( &token3 ) )
				{
					entityGui->SetShaderParm( atoi( token2 ), atof( token3 ) );
					entityGui->UpdateVisuals();
				}
				continue;
			}

			if( token.Icmp( "close" ) == 0 )
			{
				ret = true;
				continue;
			}

			if( !token.Icmp( "turkeyscore" ) )
			{
				if( src.ReadToken( &token2 ) && entityGui->renderEntity.gui[0] )
				{
					int score = entityGui->renderEntity.gui[0]->State().GetInt( "score" );
					score += atoi( token2 );
					entityGui->renderEntity.gui[0]->SetStateInt( "score", score );
					if( gameLocal.GetLocalPlayer() && score >= 25000 )
					{
						gameLocal.GetLocalPlayer()->GetAchievementManager().EventCompletesAchievement( ACHIEVEMENT_SCORE_25000_TURKEY_PUNCHER );
						gameLocal.GetLocalPlayer()->GiveEmail( static_cast<const idDeclEmail*>( declManager->FindType( DECL_EMAIL, "highScore", false ) ) );
					}
				}
				continue;
			}


			if( !token.Icmp( "martianbuddycomplete" ) )
			{
				gameLocal.GetLocalPlayer()->GiveEmail( static_cast<const idDeclEmail*>( declManager->FindType( DECL_EMAIL, "MartianBuddyGameComplete", false ) ) );
				continue;
			}



			// handy for debugging GUI stuff
			if( !token.Icmp( "print" ) )
			{
				idStr msg;
				while( src.ReadToken( &token2 ) )
				{
					if( token2 == ";" )
					{
						src.UnreadToken( &token2 );
						break;
					}
					msg += token2.c_str();
				}
				common->Printf( "ent gui 0x%x '%s': %s\n", entityNumber, name.c_str(), msg.c_str() );
				continue;
			}

			// if we get to this point we don't know how to handle it
			src.UnreadToken( &token );
			if( !HandleSingleGuiCommand( entityGui, &src ) )
			{
				// not handled there see if entity or any of its targets can handle it
				// this will only work for one target atm
				if( entityGui->HandleSingleGuiCommand( entityGui, &src ) )
				{
					continue;
				}

				int c = entityGui->targets.Num();
				int i;
				for( i = 0; i < c; i++ )
				{
					targetEnt = entityGui->targets[ i ].GetEntity();
					if( targetEnt && targetEnt->HandleSingleGuiCommand( entityGui, &src ) )
					{
						break;
					}
				}

				if( i == c )
				{
					// not handled
					common->DPrintf( "idEntity::HandleGuiCommands: '%s' not handled\n", token.c_str() );
					src.ReadToken( &token );
				}
			}

		}
	}
	return ret;
}

/*
================
idEntity::HandleSingleGuiCommand
================
*/
bool idEntity::HandleSingleGuiCommand( idEntity* entityGui, idLexer* src )
{
	return false;
}

/***********************************************************************

  Targets

***********************************************************************/

/*
===============
idEntity::FindTargets

We have to wait until all entities are spawned
Used to build lists of targets after the entity is spawned.  Since not all entities
have been spawned when the entity is created at map load time, we have to wait
===============
*/
void idEntity::FindTargets()
{
	int			i;

	// targets can be a list of multiple names
	gameLocal.GetTargets( spawnArgs, targets, "target" );

	// ensure that we don't target ourselves since that could cause an infinite loop when activating entities
	for( i = 0; i < targets.Num(); i++ )
	{
		if( targets[ i ].GetEntity() == this )
		{
			gameLocal.Error( "Entity '%s' is targeting itself", name.c_str() );
		}
	}
}

/*
================
idEntity::RemoveNullTargets
================
*/
void idEntity::RemoveNullTargets()
{
	int i;

	for( i = targets.Num() - 1; i >= 0; i-- )
	{
		if( !targets[ i ].GetEntity() )
		{
			targets.RemoveIndex( i );
		}
	}
}

/*
==============================
idEntity::ActivateTargets

"activator" should be set to the entity that initiated the firing.
==============================
*/
void idEntity::ActivateTargets( idEntity* activator ) const
{
	idEntity*	ent;
	int			i, j;

	//puncho start - map scripts on clients (P1-I2)
	if( g_scriptCensus.GetBool() )
	{
		gameLocal.Printf( "census %c activate %s by %s targets %d\n", common->IsClient() ? 'C' : 'S', name.c_str(), activator != NULL ? activator->name.c_str() : "none", targets.Num() );
	}
	//puncho end

	for( i = 0; i < targets.Num(); i++ )
	{
		ent = targets[ i ].GetEntity();
		if( !ent )
		{
			continue;
		}
		if( ent->RespondsTo( EV_Activate ) || ent->HasSignal( SIG_TRIGGER ) )
		{
			ent->Signal( SIG_TRIGGER );
			ent->ProcessEvent( &EV_Activate, activator );
		}
		for( j = 0; j < MAX_RENDERENTITY_GUI; j++ )
		{
			if( ent->renderEntity.gui[ j ] )
			{
				ent->renderEntity.gui[ j ]->Trigger( gameLocal.time );
			}
		}
	}
}

/***********************************************************************

  Misc.

***********************************************************************/

/*
================
idEntity::Teleport
================
*/
void idEntity::Teleport( const idVec3& origin, const idAngles& angles, idEntity* destination )
{
	GetPhysics()->SetOrigin( origin );
	GetPhysics()->SetAxis( angles.ToMat3() );

	UpdateVisuals();
}

/*
============
idEntity::TouchTriggers

  Activate all trigger entities touched at the current position.
============
*/
bool idEntity::TouchTriggers() const
{
	int				i, numClipModels, numEntities;
	idClipModel* 	cm;
	idEntity* 		ent;
	trace_t			trace;

	memset( &trace, 0, sizeof( trace ) );
	trace.endpos = GetPhysics()->GetOrigin();
	trace.endAxis = GetPhysics()->GetAxis();

	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	idScratchScope scratch( "idEntity::TouchTriggers" );
	idClipModel** clipModels = scratch.Alloc< idClipModel* >( MAX_GENTITIES );
	numClipModels = gameLocal.clip.ClipModelsTouchingBounds( GetPhysics()->GetAbsBounds(), CONTENTS_TRIGGER, clipModels, MAX_GENTITIES );
	scratch.Trim( clipModels, numClipModels );
	//puncho end
	numEntities = 0;

	for( i = 0; i < numClipModels; i++ )
	{
		cm = clipModels[ i ];

		// don't touch it if we're the owner
		if( cm->GetOwner() == this )
		{
			continue;
		}

		ent = cm->GetEntity();

		if( !ent->RespondsTo( EV_Touch ) && !ent->HasSignal( SIG_TOUCH ) )
		{
			continue;
		}

		if( !GetPhysics()->ClipContents( cm ) )
		{
			continue;
		}

		SetTimeState ts( ent->timeGroup );

		numEntities++;

		trace.c.contents = cm->GetContents();
		trace.c.entityNum = cm->GetEntity()->entityNumber;
		trace.c.id = cm->GetId();

		ent->Signal( SIG_TOUCH );
		ent->ProcessEvent( &EV_Touch, this, &trace );

		if( !gameLocal.entities[ entityNumber ] )
		{
			gameLocal.Printf( "entity was removed while touching triggers\n" );
			return true;
		}
	}

	return ( numEntities != 0 );
}

/*
================
idEntity::GetSpline
================
*/
idCurve_Spline<idVec3>* idEntity::GetSpline() const
{
	int i, numPoints, t;
	const idKeyValue* kv;
	idLexer lex;
	idVec3 v;
	idCurve_Spline<idVec3>* spline;
	const char* curveTag = "curve_";

	kv = spawnArgs.MatchPrefix( curveTag );
	if( !kv )
	{
		return NULL;
	}

	idStr str = kv->GetKey().Right( kv->GetKey().Length() - strlen( curveTag ) );
	if( str.Icmp( "CatmullRomSpline" ) == 0 )
	{
		spline = new( TAG_ENTITY ) idCurve_CatmullRomSpline<idVec3>();
	}
	else if( str.Icmp( "nubs" ) == 0 )
	{
		spline = new( TAG_ENTITY ) idCurve_NonUniformBSpline<idVec3>();
	}
	else if( str.Icmp( "nurbs" ) == 0 )
	{
		spline = new( TAG_ENTITY ) idCurve_NURBS<idVec3>();
	}
	else
	{
		spline = new( TAG_ENTITY ) idCurve_BSpline<idVec3>();
	}

	spline->SetBoundaryType( idCurve_Spline<idVec3>::BT_CLAMPED );

	lex.LoadMemory( kv->GetValue(), kv->GetValue().Length(), curveTag );
	numPoints = lex.ParseInt();
	lex.ExpectTokenString( "(" );
	for( t = i = 0; i < numPoints; i++, t += 100 )
	{
		v.x = lex.ParseFloat();
		v.y = lex.ParseFloat();
		v.z = lex.ParseFloat();
		spline->AddValue( t, v );
	}
	lex.ExpectTokenString( ")" );

	return spline;
}

/*
===============
idEntity::ShowEditingDialog
===============
*/
void idEntity::ShowEditingDialog()
{
}

idVec3 idEntity::GetOriginBrushOffset() const
{
	return spawnArgs.GetVector( BRUSH_ORIGIN_KEY, "0 0 0" );
}

idVec3 idEntity::GetEditOrigin() const
{
	return GetPhysics()->GetOrigin();
}


/***********************************************************************

   Events

***********************************************************************/

/*
================
idEntity::Event_GetName
================
*/
void idEntity::Event_GetName()
{
	idThread::ReturnString( name.c_str() );
}

/*
================
idEntity::Event_SetName
================
*/
void idEntity::Event_SetName( const char* newname )
{
	SetName( newname );
}

/*
===============
idEntity::Event_FindTargets
===============
*/
void idEntity::Event_FindTargets()
{
	FindTargets();
}

/*
============
idEntity::Event_ActivateTargets

Activates any entities targeted by this entity.  Mainly used as an
event to delay activating targets.
============
*/
void idEntity::Event_ActivateTargets( idEntity* activator )
{
	ActivateTargets( activator );
}

/*
================
idEntity::Event_NumTargets
================
*/
void idEntity::Event_NumTargets()
{
	idThread::ReturnFloat( targets.Num() );
}

/*
================
idEntity::Event_GetTarget
================
*/
void idEntity::Event_GetTarget( float index )
{
	int i;

	i = ( int )index;
	if( ( i < 0 ) || i >= targets.Num() )
	{
		idThread::ReturnEntity( NULL );
	}
	else
	{
		idThread::ReturnEntity( targets[ i ].GetEntity() );
	}
}

/*
================
idEntity::Event_RandomTarget
================
*/
void idEntity::Event_RandomTarget( const char* ignore )
{
	int			num;
	idEntity*	ent;
	int			i;
	int			ignoreNum;

	RemoveNullTargets();
	if( !targets.Num() )
	{
		idThread::ReturnEntity( NULL );
		return;
	}

	ignoreNum = -1;
	if( ignore && ( ignore[ 0 ] != 0 ) && ( targets.Num() > 1 ) )
	{
		for( i = 0; i < targets.Num(); i++ )
		{
			ent = targets[ i ].GetEntity();
			if( ent && ( ent->name == ignore ) )
			{
				ignoreNum = i;
				break;
			}
		}
	}

	if( ignoreNum >= 0 )
	{
		num = gameLocal.random.RandomInt( targets.Num() - 1 );
		if( num >= ignoreNum )
		{
			num++;
		}
	}
	else
	{
		num = gameLocal.random.RandomInt( targets.Num() );
	}

	ent = targets[ num ].GetEntity();
	idThread::ReturnEntity( ent );
}

/*
================
idEntity::Event_BindToJoint
================
*/
void idEntity::Event_BindToJoint( idEntity* master, const char* jointname, float orientated )
{
	BindToJoint( master, jointname, ( orientated != 0.0f ) );
}

/*
================
idEntity::Event_RemoveBinds
================
*/
void idEntity::Event_RemoveBinds()
{
	RemoveBinds();
}

/*
================
idEntity::Event_Bind
================
*/
void idEntity::Event_Bind( idEntity* master )
{
	Bind( master, true );
}

/*
================
idEntity::Event_BindPosition
================
*/
void idEntity::Event_BindPosition( idEntity* master )
{
	Bind( master, false );
}

/*
================
idEntity::Event_Unbind
================
*/
void idEntity::Event_Unbind()
{
	Unbind();
}

/*
================
idEntity::Event_SpawnBind
================
*/
void idEntity::Event_SpawnBind()
{
	idEntity*		parent;
	const char*		bind, *joint, *bindanim;
	jointHandle_t	bindJoint;
	bool			bindOrientated;
	int				id;
	const idAnim*	anim;
	int				animNum;
	idAnimator*		parentAnimator;

	if( spawnArgs.GetString( "bind", "", &bind ) )
	{
		if( idStr::Icmp( bind, "worldspawn" ) == 0 )
		{
			//FIXME: Completely unneccessary since the worldspawn is called "world"
			parent = gameLocal.world;
		}
		else
		{
			parent = gameLocal.FindEntity( bind );
		}
		bindOrientated = spawnArgs.GetBool( "bindOrientated", "1" );
		if( parent )
		{
			// bind to a joint of the skeletal model of the parent
			if( spawnArgs.GetString( "bindToJoint", "", &joint ) && *joint )
			{
				parentAnimator = parent->GetAnimator();
				if( parentAnimator == NULL )
				{
					gameLocal.Error( "Cannot bind to joint '%s' on '%s'.  Entity does not support skeletal models.", joint, name.c_str() );
					return;
				}
				bindJoint = parentAnimator->GetJointHandle( joint );
				if( bindJoint == INVALID_JOINT )
				{
					gameLocal.Error( "Joint '%s' not found for bind on '%s'", joint, name.c_str() );
				}

				// bind it relative to a specific anim
				if( ( parent->spawnArgs.GetString( "bindanim", "", &bindanim ) || parent->spawnArgs.GetString( "anim", "", &bindanim ) ) && *bindanim )
				{
					animNum = parentAnimator->GetAnim( bindanim );
					if( !animNum )
					{
						gameLocal.Error( "Anim '%s' not found for bind on '%s'", bindanim, name.c_str() );
					}
					anim = parentAnimator->GetAnim( animNum );
					if( !anim )
					{
						gameLocal.Error( "Anim '%s' not found for bind on '%s'", bindanim, name.c_str() );
					}

					// make sure parent's render origin has been set
					parent->UpdateModelTransform();

					//FIXME: need a BindToJoint that accepts a joint position
					parentAnimator->CreateFrame( gameLocal.time, true );
					idJointMat* frame = parent->renderEntity.joints;
					gameEdit->ANIM_CreateAnimFrame( parentAnimator->ModelHandle(), anim->MD5Anim( 0 ), parent->renderEntity.numJoints, frame, 0, parentAnimator->ModelDef()->GetVisualOffset(), parentAnimator->RemoveOrigin() );
					BindToJoint( parent, joint, bindOrientated );
					parentAnimator->ForceUpdate();
					parentAnimator->BumpPoseVersion();
				}
				else
				{
					BindToJoint( parent, joint, bindOrientated );
				}
			}
			// bind to a body of the physics object of the parent
			else if( spawnArgs.GetInt( "bindToBody", "0", id ) )
			{
				BindToBody( parent, id, bindOrientated );
			}
			// bind to the parent
			else
			{
				Bind( parent, bindOrientated );
			}
		}
	}
}

/*
================
idEntity::Event_SetOwner
================
*/
void idEntity::Event_SetOwner( idEntity* owner )
{
	int i;

	for( i = 0; i < GetPhysics()->GetNumClipModels(); i++ )
	{
		GetPhysics()->GetClipModel( i )->SetOwner( owner );
	}
}

/*
================
idEntity::Event_SetModel
================
*/
void idEntity::Event_SetModel( const char* modelname )
{
	SetModel( modelname );
}

/*
================
idEntity::Event_SetSkin
================
*/
void idEntity::Event_SetSkin( const char* skinname )
{
	renderEntity.customSkin = declManager->FindSkin( skinname );
	UpdateVisuals();
}

/*
================
idEntity::Event_GetShaderParm
================
*/
void idEntity::Event_GetShaderParm( int parmnum )
{
	if( ( parmnum < 0 ) || ( parmnum >= MAX_ENTITY_SHADER_PARMS ) )
	{
		gameLocal.Error( "shader parm index (%d) out of range", parmnum );
		return;
	}

	idThread::ReturnFloat( renderEntity.shaderParms[ parmnum ] );
}

/*
================
idEntity::Event_SetShaderParm
================
*/
void idEntity::Event_SetShaderParm( int parmnum, float value )
{
	SetShaderParm( parmnum, value );
}

/*
================
idEntity::Event_SetShaderParms
================
*/
void idEntity::Event_SetShaderParms( float parm0, float parm1, float parm2, float parm3 )
{
	renderEntity.shaderParms[ SHADERPARM_RED ]		= parm0;
	renderEntity.shaderParms[ SHADERPARM_GREEN ]	= parm1;
	renderEntity.shaderParms[ SHADERPARM_BLUE ]		= parm2;
	renderEntity.shaderParms[ SHADERPARM_ALPHA ]	= parm3;
	UpdateVisuals();
}


/*
================
idEntity::Event_SetColor
================
*/
void idEntity::Event_SetColor( float red, float green, float blue )
{
	SetColor( red, green, blue );
}

/*
================
idEntity::Event_GetColor
================
*/
void idEntity::Event_GetColor()
{
	idVec3 out;

	GetColor( out );
	idThread::ReturnVector( out );
}

/*
================
idEntity::Event_IsHidden
================
*/
void idEntity::Event_IsHidden()
{
	idThread::ReturnInt( fl.hidden );
}

/*
================
idEntity::Event_Hide
================
*/
void idEntity::Event_Hide()
{
	Hide();
}

/*
================
idEntity::Event_Show
================
*/
void idEntity::Event_Show()
{
	Show();
}

/*
================
idEntity::Event_CacheSoundShader
================
*/
void idEntity::Event_CacheSoundShader( const char* soundName )
{
	declManager->FindSound( soundName );
}

/*
================
idEntity::Event_StartSoundShader
================
*/
void idEntity::Event_StartSoundShader( const char* soundName, int channel )
{
	int length = 0;
	if( soundName == NULL || soundName[0] == 0 )
	{
		StopSound( channel, false );
	}
	else
	{
		StartSoundShader( declManager->FindSound( soundName ), ( s_channelType )channel, 0, false, &length );
	}
	idThread::ReturnFloat( MS2SEC( length ) );
}

/*
================
idEntity::Event_StopSound
================
*/
void idEntity::Event_StopSound( int channel, int netSync )
{
	StopSound( channel, ( netSync != 0 ) );
}

/*
================
idEntity::Event_StartSound
================
*/
void idEntity::Event_StartSound( const char* soundName, int channel, int netSync )
{
	int time;

	StartSound( soundName, ( s_channelType )channel, 0, ( netSync != 0 ), &time );
	idThread::ReturnFloat( MS2SEC( time ) );
}

/*
================
idEntity::Event_FadeSound
================
*/
void idEntity::Event_FadeSound( int channel, float to, float over )
{
	if( refSound.referenceSound )
	{
		refSound.referenceSound->FadeSound( channel, to, over );
	}
}

/*
================
idEntity::Event_GetWorldOrigin
================
*/
void idEntity::Event_GetWorldOrigin()
{
	idThread::ReturnVector( GetPhysics()->GetOrigin() );
}

/*
================
idEntity::Event_SetWorldOrigin
================
*/
void idEntity::Event_SetWorldOrigin( idVec3 const& org )
{
	idVec3 neworg = GetLocalCoordinates( org );
	SetOrigin( neworg );
}

/*
================
idEntity::Event_SetOrigin
================
*/
void idEntity::Event_SetOrigin( idVec3 const& org )
{
	SetOrigin( org );
}

/*
================
idEntity::Event_GetOrigin
================
*/
void idEntity::Event_GetOrigin()
{
	idThread::ReturnVector( GetLocalCoordinates( GetPhysics()->GetOrigin() ) );
}

/*
================
idEntity::Event_SetAngles
================
*/
void idEntity::Event_SetAngles( idAngles const& ang )
{
	SetAngles( ang );
}

/*
================
idEntity::Event_GetAngles
================
*/
void idEntity::Event_GetAngles()
{
	idAngles ang = GetPhysics()->GetAxis().ToAngles();
	idThread::ReturnVector( idVec3( ang[0], ang[1], ang[2] ) );
}

/*
================
idEntity::Event_SetLinearVelocity
================
*/
void idEntity::Event_SetLinearVelocity( const idVec3& velocity )
{
	GetPhysics()->SetLinearVelocity( velocity );
}

/*
================
idEntity::Event_GetLinearVelocity
================
*/
void idEntity::Event_GetLinearVelocity()
{
	idThread::ReturnVector( GetPhysics()->GetLinearVelocity() );
}

/*
================
idEntity::Event_SetAngularVelocity
================
*/
void idEntity::Event_SetAngularVelocity( const idVec3& velocity )
{
	GetPhysics()->SetAngularVelocity( velocity );
}

/*
================
idEntity::Event_GetAngularVelocity
================
*/
void idEntity::Event_GetAngularVelocity()
{
	idThread::ReturnVector( GetPhysics()->GetAngularVelocity() );
}

/*
================
idEntity::Event_SetSize
================
*/
void idEntity::Event_SetSize( idVec3 const& mins, idVec3 const& maxs )
{
	GetPhysics()->SetClipBox( idBounds( mins, maxs ), 1.0f );
}

/*
================
idEntity::Event_GetSize
================
*/
void idEntity::Event_GetSize()
{
	idBounds bounds;

	bounds = GetPhysics()->GetBounds();
	idThread::ReturnVector( bounds[1] - bounds[0] );
}

/*
================
idEntity::Event_GetMins
================
*/
void idEntity::Event_GetMins()
{
	idThread::ReturnVector( GetPhysics()->GetBounds()[0] );
}

/*
================
idEntity::Event_GetMaxs
================
*/
void idEntity::Event_GetMaxs()
{
	idThread::ReturnVector( GetPhysics()->GetBounds()[1] );
}

/*
================
idEntity::Event_Touches
================
*/
void idEntity::Event_Touches( idEntity* ent )
{
	if( !ent )
	{
		idThread::ReturnInt( false );
		return;
	}

	const idBounds& myBounds = GetPhysics()->GetAbsBounds();
	const idBounds& entBounds = ent->GetPhysics()->GetAbsBounds();

	idThread::ReturnInt( myBounds.IntersectsBounds( entBounds ) );
}

/*
================
idEntity::Event_SetGuiParm
================
*/
void idEntity::Event_SetGuiParm( const char* key, const char* val )
{
	for( int i = 0; i < MAX_RENDERENTITY_GUI; i++ )
	{
		if( renderEntity.gui[ i ] )
		{
			if( idStr::Icmpn( key, "gui_", 4 ) == 0 )
			{
				spawnArgs.Set( key, val );
			}
			renderEntity.gui[ i ]->SetStateString( key, val );
			renderEntity.gui[ i ]->StateChanged( gameLocal.time );
		}
	}
}

/*
================
idEntity::Event_SetGuiParm
================
*/
void idEntity::Event_SetGuiFloat( const char* key, float f )
{
	for( int i = 0; i < MAX_RENDERENTITY_GUI; i++ )
	{
		if( renderEntity.gui[ i ] )
		{
			renderEntity.gui[ i ]->SetStateString( key, va( "%f", f ) );
			renderEntity.gui[ i ]->StateChanged( gameLocal.time );
		}
	}
}

/*
================
idEntity::Event_GetNextKey
================
*/
void idEntity::Event_GetNextKey( const char* prefix, const char* lastMatch )
{
	const idKeyValue* kv;
	const idKeyValue* previous;

	if( *lastMatch )
	{
		previous = spawnArgs.FindKey( lastMatch );
	}
	else
	{
		previous = NULL;
	}

	kv = spawnArgs.MatchPrefix( prefix, previous );
	if( !kv )
	{
		idThread::ReturnString( "" );
	}
	else
	{
		idThread::ReturnString( kv->GetKey() );
	}
}

/*
================
idEntity::Event_SetKey
================
*/
void idEntity::Event_SetKey( const char* key, const char* value )
{
	spawnArgs.Set( key, value );
	UpdateChangeableSpawnArgs( NULL );
}

/*
================
idEntity::Event_GetKey
================
*/
void idEntity::Event_GetKey( const char* key )
{
	const char* value;

	spawnArgs.GetString( key, "", &value );
	idThread::ReturnString( value );
}

/*
================
idEntity::Event_GetIntKey
================
*/
void idEntity::Event_GetIntKey( const char* key )
{
	int value;

	spawnArgs.GetInt( key, "0", value );

	// scripts only support floats
	idThread::ReturnFloat( value );
}

/*
================
idEntity::Event_GetFloatKey
================
*/
void idEntity::Event_GetFloatKey( const char* key )
{
	float value;

	spawnArgs.GetFloat( key, "0", value );
	idThread::ReturnFloat( value );
}

/*
================
idEntity::Event_GetVectorKey
================
*/
void idEntity::Event_GetVectorKey( const char* key )
{
	idVec3 value;

	spawnArgs.GetVector( key, "0 0 0", value );
	idThread::ReturnVector( value );
}

/*
================
idEntity::Event_GetEntityKey
================
*/
void idEntity::Event_GetEntityKey( const char* key )
{
	idEntity* ent;
	const char* entname;

	if( !spawnArgs.GetString( key, NULL, &entname ) )
	{
		idThread::ReturnEntity( NULL );
		return;
	}

	ent = gameLocal.FindEntity( entname );
	if( !ent )
	{
		gameLocal.Warning( "Couldn't find entity '%s' specified in '%s' key in entity '%s'", entname, key, name.c_str() );
	}

	idThread::ReturnEntity( ent );
}

/*
================
idEntity::Event_RestorePosition
================
*/
void idEntity::Event_RestorePosition()
{
	idVec3		org;
	idAngles	angles;
	idMat3		axis;
	idEntity* 	part;

	spawnArgs.GetVector( "origin", "0 0 0", org );

	// get the rotation matrix in either full form, or single angle form
	if( spawnArgs.GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", axis ) )
	{
		angles = axis.ToAngles();
	}
	else
	{
		angles[ 0 ] = 0;
		angles[ 1 ] = spawnArgs.GetFloat( "angle" );
		angles[ 2 ] = 0;
	}

	Teleport( org, angles, NULL );

	for( part = teamChain; part != NULL; part = part->teamChain )
	{
		if( part->bindMaster != this )
		{
			continue;
		}
		if( part->GetPhysics()->IsType( idPhysics_Parametric::Type ) )
		{
			if( static_cast<idPhysics_Parametric*>( part->GetPhysics() )->IsPusher() )
			{
				gameLocal.Warning( "teleported '%s' which has the pushing mover '%s' bound to it\n", GetName(), part->GetName() );
			}
		}
		else if( part->GetPhysics()->IsType( idPhysics_AF::Type ) )
		{
			gameLocal.Warning( "teleported '%s' which has the articulated figure '%s' bound to it\n", GetName(), part->GetName() );
		}
	}
}

/*
================
idEntity::Event_UpdateCameraTarget
================
*/
void idEntity::Event_UpdateCameraTarget()
{
	const char* target;
	const idKeyValue* kv;
	idVec3 dir;

	target = spawnArgs.GetString( "cameraTarget" );

	cameraTarget = gameLocal.FindEntity( target );

	if( cameraTarget != NULL )
	{
		kv = cameraTarget->spawnArgs.MatchPrefix( "target", NULL );
		while( kv )
		{
			idEntity* ent = gameLocal.FindEntity( kv->GetValue() );
			if( ent != NULL && idStr::Icmp( ent->GetEntityDefName(), "target_null" ) == 0 )
			{
				dir = ent->GetPhysics()->GetOrigin() - cameraTarget->GetPhysics()->GetOrigin();
				dir.Normalize();
				cameraTarget->SetAxis( dir.ToMat3() );
				SetAxis( dir.ToMat3() );
				break;
			}
			kv = cameraTarget->spawnArgs.MatchPrefix( "target", kv );
		}
	}
	UpdateVisuals();
}

/*
================
idEntity::Event_DistanceTo
================
*/
void idEntity::Event_DistanceTo( idEntity* ent )
{
	if( !ent )
	{
		// just say it's really far away
		idThread::ReturnFloat( MAX_WORLD_SIZE );
	}
	else
	{
		float dist = ( GetPhysics()->GetOrigin() - ent->GetPhysics()->GetOrigin() ).LengthFast();
		idThread::ReturnFloat( dist );
	}
}

/*
================
idEntity::Event_DistanceToPoint
================
*/
void idEntity::Event_DistanceToPoint( const idVec3& point )
{
	float dist = ( GetPhysics()->GetOrigin() - point ).LengthFast();
	idThread::ReturnFloat( dist );
}

/*
================
idEntity::Event_StartFx
================
*/
void idEntity::Event_StartFx( const char* fx )
{
	idEntityFx::StartFx( fx, NULL, NULL, this, true );
}

/*
================
idEntity::Event_WaitFrame
================
*/
void idEntity::Event_WaitFrame()
{
	idThread* thread;

	thread = idThread::CurrentThread();
	if( thread )
	{
		thread->WaitFrame();
	}
}

/*
=====================
idEntity::Event_Wait
=====================
*/
void idEntity::Event_Wait( float time )
{
	idThread* thread = idThread::CurrentThread();

	if( thread == NULL )
	{
		gameLocal.Error( "Event 'wait' called from outside thread" );
		return;
	}

	thread->WaitSec( time );
}

/*
=====================
idEntity::Event_HasFunction
=====================
*/
void idEntity::Event_HasFunction( const char* name )
{
	const function_t* func;

	func = scriptObject.GetFunction( name );
	if( func )
	{
		idThread::ReturnInt( true );
	}
	else
	{
		idThread::ReturnInt( false );
	}
}

/*
=====================
idEntity::Event_CallFunction
=====================
*/
void idEntity::Event_CallFunction( const char* funcname )
{
	const function_t* func;
	idThread* thread;

	thread = idThread::CurrentThread();
	if( thread == NULL )
	{
		gameLocal.Error( "Event 'callFunction' called from outside thread" );
		return;
	}

	func = scriptObject.GetFunction( funcname );
	if( func == NULL )
	{
		gameLocal.Error( "Unknown function '%s' in '%s'", funcname, scriptObject.GetTypeName() );
		return;
	}

	if( func->type->NumParameters() != 1 )
	{
		gameLocal.Error( "Function '%s' has the wrong number of parameters for 'callFunction'", funcname );
		return;
	}
	if( !scriptObject.GetTypeDef()->Inherits( func->type->GetParmType( 0 ) ) )
	{
		gameLocal.Error( "Function '%s' is the wrong type for 'callFunction'", funcname );
		return;
	}

	// function args will be invalid after this call
	thread->CallFunction( this, func, false );
}

/*
================
idEntity::Event_SetNeverDormant
================
*/
void idEntity::Event_SetNeverDormant( int enable )
{
	fl.neverDormant	= ( enable != 0 );
	dormantStart = 0;
}

/*
================
idEntity::Event_SetGui
================
* BSM Nerve: Allows guis to be changed at runtime. Guis that are
* loaded after the level loads should be precahced using PrecacheGui.
*/
void idEntity::Event_SetGui( int guiNum, const char* guiName )
{
	idUserInterface** gui = NULL;

	if( guiNum >= 1 && guiNum <= MAX_RENDERENTITY_GUI )
	{
		gui = &renderEntity.gui[ guiNum - 1 ];
	}

	if( gui )
	{
		*gui = uiManager->FindGui( guiName, true, false );
		UpdateGuiParms( *gui, &spawnArgs );
		UpdateChangeableSpawnArgs( NULL );
		gameRenderWorld->UpdateEntityDef( modelDefHandle, &renderEntity );

	}
	else
	{
		gameLocal.Error( "Entity '%s' doesn't have a GUI %d", name.c_str(), guiNum );
	}

}

/*
================
idEntity::Event_PrecacheGui
================
* BSM Nerve: Forces the engine to initialize a gui even if it is not specified as used in a level.
* This is useful for preventing load hitches when switching guis during the game using "setGui"
*/
void idEntity::Event_PrecacheGui( const char* guiName )
{
	uiManager->FindGui( guiName, true, true );
}

void idEntity::Event_GetGuiParm( int guiNum, const char* key )
{
	if( renderEntity.gui[guiNum - 1] )
	{
		idThread::ReturnString( renderEntity.gui[guiNum - 1]->GetStateString( key ) );
		return;
	}
	idThread::ReturnString( "" );
}

void idEntity::Event_GetGuiParmFloat( int guiNum, const char* key )
{
	if( renderEntity.gui[guiNum - 1] )
	{
		idThread::ReturnFloat( renderEntity.gui[guiNum - 1]->GetStateFloat( key ) );
		return;
	}
	idThread::ReturnFloat( 0.0f );
}

void idEntity::Event_GuiNamedEvent( int guiNum, const char* event )
{
	if( renderEntity.gui[guiNum - 1] )
	{
		renderEntity.gui[guiNum - 1]->HandleNamedEvent( event );
	}
}
