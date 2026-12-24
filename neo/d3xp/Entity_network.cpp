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

   Network

***********************************************************************/

idCVar net_errorSmoothingMaxDecay( "net_errorSmoothingMaxDecay", "25.0", CVAR_FLOAT, "Max rate at which origin error smoothing decays (in units per game frame)" );
idCVar net_errorSmoothingDecay( "net_errorSmoothingDecay", "0.06", CVAR_FLOAT, "Rate at which error smoothing decays (in percent per game frame)" );

/*
================
idEntity::ClientThink
================
*/
void idEntity::ClientThink( const int curTime, const float fraction, const bool predict )
{
	InterpolatePhysics( fraction );
	Present();
}

/*
================
idEntity::ClientPredictionThink
================
*/
void idEntity::ClientPredictionThink()
{
	RunPhysics();
	Present();
}

/*
================
idEntity::WriteBindToSnapshot
================
*/
void idEntity::WriteBindToSnapshot( idBitMsg& msg ) const
{
	int bindInfo;

	if( bindMaster )
	{
		bindInfo = bindMaster->entityNumber;
		bindInfo |= ( fl.bindOrientated & 1 ) << GENTITYNUM_BITS;
		if( bindJoint != INVALID_JOINT )
		{
			bindInfo |= 1 << ( GENTITYNUM_BITS + 1 );
			bindInfo |= bindJoint << ( 3 + GENTITYNUM_BITS );
		}
		else if( bindBody != -1 )
		{
			bindInfo |= 2 << ( GENTITYNUM_BITS + 1 );
			bindInfo |= bindBody << ( 3 + GENTITYNUM_BITS );
		}
	}
	else
	{
		bindInfo = ENTITYNUM_NONE;
	}
	msg.WriteBits( bindInfo, GENTITYNUM_BITS + 3 + 9 );
}

/*
================
idEntity::ReadBindFromSnapshot
================
*/
void idEntity::ReadBindFromSnapshot( const idBitMsg& msg )
{
	int bindInfo, bindEntityNum, bindPos;
	bool bindOrientated;
	idEntity* master;

	bindInfo = msg.ReadBits( GENTITYNUM_BITS + 3 + 9 );
	bindEntityNum = bindInfo & ( ( 1 << GENTITYNUM_BITS ) - 1 );

	if( ( bindEntityNum != ENTITYNUM_NONE ) && ( bindEntityNum < MAX_GENTITIES ) )
	{
		master = gameLocal.entities[ bindEntityNum ];

		bindOrientated = ( bindInfo >> GENTITYNUM_BITS ) & 1;
		bindPos = ( bindInfo >> ( GENTITYNUM_BITS + 3 ) );
		switch( ( bindInfo >> ( GENTITYNUM_BITS + 1 ) ) & 3 )
		{
			case 1:
			{
				BindToJoint( master, ( jointHandle_t ) bindPos, bindOrientated );
				break;
			}
			case 2:
			{
				BindToBody( master, bindPos, bindOrientated );
				break;
			}
			default:
			{
				Bind( master, bindOrientated );
				break;
			}
		}
	}
	else if( bindMaster )
	{
		Unbind();
	}
}

/*
================
idEntity::WriteColorToSnapshot
================
*/
void idEntity::WriteColorToSnapshot( idBitMsg& msg ) const
{
	idVec4 color;

	color[0] = renderEntity.shaderParms[ SHADERPARM_RED ];
	color[1] = renderEntity.shaderParms[ SHADERPARM_GREEN ];
	color[2] = renderEntity.shaderParms[ SHADERPARM_BLUE ];
	color[3] = renderEntity.shaderParms[ SHADERPARM_ALPHA ];
	msg.WriteLong( PackColor( color ) );
}

/*
================
idEntity::ReadColorFromSnapshot
================
*/
void idEntity::ReadColorFromSnapshot( const idBitMsg& msg )
{
	idVec4 color;

	UnpackColor( msg.ReadLong(), color );
	renderEntity.shaderParms[ SHADERPARM_RED ] = color[0];
	renderEntity.shaderParms[ SHADERPARM_GREEN ] = color[1];
	renderEntity.shaderParms[ SHADERPARM_BLUE ] = color[2];
	renderEntity.shaderParms[ SHADERPARM_ALPHA ] = color[3];
}

/*
================
idEntity::WriteGUIToSnapshot
================
*/
void idEntity::WriteGUIToSnapshot( idBitMsg& msg ) const
{
	// no need to loop over MAX_RENDERENTITY_GUI at this time
	if( renderEntity.gui[ 0 ] )
	{
		msg.WriteByte( renderEntity.gui[ 0 ]->State().GetInt( "networkState" ) );
	}
	else
	{
		msg.WriteByte( 0 );
	}
}

/*
================
idEntity::ReadGUIFromSnapshot
================
*/
void idEntity::ReadGUIFromSnapshot( const idBitMsg& msg )
{
	int state;
	idUserInterface* gui;
	state = msg.ReadByte();
	gui = renderEntity.gui[ 0 ];
	if( gui && state != mpGUIState )
	{
		mpGUIState = state;
		gui->SetStateInt( "networkState", state );
		gui->HandleNamedEvent( "networkState" );
	}
}

/*
================
idEntity::WriteToSnapshot
================
*/
void idEntity::WriteToSnapshot( idBitMsg& msg ) const
{
}

/*
================
idEntity::ReadFromSnapshot
================
*/
void idEntity::ReadFromSnapshot( const idBitMsg& msg )
{
}

/*
================
idEntity::ReadFromSnapshot_Ex
Increments the snapshot counter for the entity.
================
*/
void idEntity::ReadFromSnapshot_Ex( const idBitMsg&  msg )
{
	snapshotsReceived += 1;
	ReadFromSnapshot( msg );
}

//puncho start - P2b.1.2: idEntity's map record section (ENTITY_SCHEMA's R rows, Record.h)

/*
================
RecordSpawnPose

The pose a map entity spawns with, from the keys idEntity::Spawn reads (ParseSpawnArgsToRenderEntity's origin and
rotation, plus an origin brush's offset for an entity with a model). A model scale or a key this misses makes the live
pose differ, which only writes a Pose the entity did not need: the safe direction.
================
*/
static void RecordSpawnPose( const idEntity* ent, idVec3& origin, idMat3& axis )
{
	const idDict& args = ent->spawnArgs;
	origin = args.GetVector( "origin" );
	if( args.GetString( "model" )[0] != '\0' )
	{
		origin += ent->GetOriginBrushOffset();
	}
	idVec3 unusedScale;
	idEntity::ParseSpawnTransform( args, axis, unusedScale, ent->GetName() );
}

/*
================
idEntity::WriteRecord

This level's section; an override sets what the root levels must know (SkipPose, SetCorpse) before it calls this.
================
*/
void idEntity::WriteRecord( idRecordOut& rec, const recordFrame_t& frame ) const
{
	assert( &frame == &rec.Frame() );
	rec.BeginSection( RECORD_SECTION_ENTITY, RECORD_VERSION_ENTITY );
	ENTITY_SCHEMA( SCHEMA_RECORD_DIFF, ( *this ) )
	ENTITY_SCHEMA( SCHEMA_RECORD_WRITE, ( *this ) )
	rec.EndSection();
}

/*
================
idEntity::ApplyRecord
================
*/
recordApply_t idEntity::ApplyRecord( idRecordIn& rec, const recordFrame_t& frame )
{
	assert( &frame == &rec.Frame() );
	if( rec.BeginSection( RECORD_SECTION_ENTITY ) )
	{
		ENTITY_SCHEMA( SCHEMA_RECORD_READ, ( *this ) )
		rec.EndSection();
	}
	return rec.good ? RECORD_APPLIED : RECORD_INVALID;
}

/*
================
idEntity::CheckRecordSection
================
*/
bool idEntity::CheckRecordSection( idRecordIn& rec )
{
	ENTITY_SCHEMA( SCHEMA_RECORD_CHECK, idEntity )
	return rec.good;
}

// A created entry always carries its pose (a bound child's world pose, bound again by Bind after), and so does an entry
// holding Corpse. An authored entry never does for a bound entity, which follows its master, nor for a class whose own
// row carries the pose or whose pose a write would ratchet (SkipPose). A map commit writes it for an entity at rest off
// its spawn pose, a cell commit for one off it at rest or not.
bool idEntity::RecordPoseChanged( const idRecordOut& rec ) const
{
	if( rec.IsCreated() || rec.IsCorpse() )
	{
		return true;
	}
	if( rec.PoseSkipped() || GetBindMaster() != NULL )
	{
		return false;
	}
	idVec3 spawnOrigin;
	idMat3 spawnAxis;
	RecordSpawnPose( this, spawnOrigin, spawnAxis );
	const bool moved = ( GetPhysics()->GetOrigin() - spawnOrigin ).LengthSqr() > 1.0f || !GetPhysics()->GetAxis().Compare( spawnAxis, 0.001f );
	return moved && ( rec.Frame().kind == RECORD_FRAME_CELL || GetPhysics()->IsAtRest() );
}

// cellId, the origin and the axis as an idCQuat, in the frame; a corpse's origin is the one its pose was built at
void idEntity::WriteRecordPose( idRecordOut& rec ) const
{
	const recordFrame_t& frame = rec.Frame();
	const idVec3 origin = RecordLocalPoint( frame, rec.IsCorpse() ? rec.CorpseOrigin() : GetPhysics()->GetOrigin() );
	const idCQuat axis = RecordLocalAxis( frame, GetPhysics()->GetAxis() ).ToCQuat();
	rec.WriteUnsignedInt( frame.cellId );
	for( int i = 0; i < 3; i++ )
	{
		rec.WriteFloat( origin[i] );
	}
	for( int i = 0; i < 3; i++ )
	{
		rec.WriteFloat( axis[i] );
	}
}

// The pose it takes stays on rec: a corpse built for the entry takes its origin from there.
bool idEntity::ApplyRecordPose( idRecordIn& rec )
{
	uint32 cell;
	idVec3 origin;
	idCQuat axis;
	if( !rec.ReadUnsignedInt( cell ) )
	{
		return false;
	}
	for( int i = 0; i < 3; i++ )
	{
		if( !rec.ReadFloat( origin[i] ) )
		{
			return false;
		}
	}
	for( int i = 0; i < 3; i++ )
	{
		if( !rec.ReadFloat( axis[i] ) )
		{
			return false;
		}
	}
	const recordFrame_t& frame = rec.Frame();
	rec.posed = true;
	rec.poseCellId = cell;
	rec.poseOrigin = frame.origin + origin * frame.axis;
	rec.poseAxis = axis.ToMat3() * frame.axis;
	SetOrigin( rec.poseOrigin );
	SetAxis( rec.poseAxis );
	GetPhysics()->PutToRest();
	return true;
}

// C1: the reserved layer (a zero top byte) holds only CELL_ID_NONE and CELL_ID_PERSISTENT, and a node map's record
// (CELL_ID_NONE) never migrates; six finite floats, the last three a unit quaternion's x y z (ToCQuat writes w >= 0), so
// ToMat3 takes a finite rotation from them
bool idEntity::CheckRecordPose( idRecordIn& rec )
{
	uint32 cell;
	if( !rec.ReadUnsignedInt( cell ) || ( ( cell >> 24 ) == 0 && cell > CELL_ID_PERSISTENT ) || ( rec.RecordCellId() == CELL_ID_NONE && cell != CELL_ID_NONE ) )
	{
		return false;
	}
	float value[6];
	for( int i = 0; i < 6; i++ )
	{
		if( !rec.ReadFiniteFloat( value[i] ) )
		{
			return false;
		}
	}
	if( value[3] * value[3] + value[4] * value[4] + value[5] * value[5] > 1.001f )
	{
		return false;
	}
	rec.posed = true;
	rec.poseCellId = cell;
	return true;
}

// a created entry has no baseline (SpawnCreatedEntry spawns from the def alone), so it always carries the health
bool idEntity::RecordHealthChanged( const idRecordOut& rec ) const
{
	return rec.IsCreated() || health != spawnArgs.GetInt( "health" );
}

void idEntity::WriteRecordHealth( idRecordOut& rec ) const
{
	rec.WriteInt( health );
}

bool idEntity::ApplyRecordHealth( idRecordIn& rec )
{
	return rec.ReadInt( health );
}

bool idEntity::CheckRecordHealth( idRecordIn& rec )
{
	int value;
	return rec.ReadInt( value );
}

// against the "hide" key the entity spawns with: a hide-until-triggered entity revealed in play comes back shown, one
// never revealed comes back as authored; a created entry, with no baseline, always carries it
bool idEntity::RecordVisibilityChanged( const idRecordOut& rec ) const
{
	return rec.IsCreated() || IsHidden() != spawnArgs.GetBool( "hide" );
}

void idEntity::WriteRecordVisibility( idRecordOut& rec ) const
{
	rec.WriteByte( IsHidden() ? 1 : 0 );
}

// The apply runs before the spawn's events, and Spawn posts EV_Hide for a "hide" entity, which would hide a revealed
// one again after this: a shown entry cancels it.
bool idEntity::ApplyRecordVisibility( idRecordIn& rec )
{
	byte hidden;
	if( !rec.ReadByte( hidden ) )
	{
		return false;
	}
	// only a change: a created entry always carries Visibility, and the subclasses' Show and Hide (idAI's takedamage,
	// contents and ambient sound, idActor's bound lights, idMoveable's contents) are not idempotent
	if( hidden )
	{
		if( !IsHidden() )
		{
			Hide();
		}
	}
	else
	{
		CancelEvents( &EV_Hide );
		if( IsHidden() )
		{
			Show();
		}
	}
	return true;
}

bool idEntity::CheckRecordVisibility( idRecordIn& rec )
{
	byte hidden;
	return rec.ReadByte( hidden ) && hidden <= 1;
}

// a carry's velocities only: a commit puts nothing in motion on return
bool idEntity::RecordMotionChanged( const idRecordOut& rec ) const
{
	return rec.Frame().kind == RECORD_FRAME_CARRY;
}

void idEntity::WriteRecordMotion( idRecordOut& rec ) const
{
	const idVec3 linear = RecordLocalVector( rec.Frame(), GetPhysics()->GetLinearVelocity() );
	const idVec3 angular = RecordLocalVector( rec.Frame(), GetPhysics()->GetAngularVelocity() );
	for( int i = 0; i < 3; i++ )
	{
		rec.WriteFloat( linear[i] );
	}
	for( int i = 0; i < 3; i++ )
	{
		rec.WriteFloat( angular[i] );
	}
}

bool idEntity::ApplyRecordMotion( idRecordIn& rec )
{
	idVec3 linear, angular;
	for( int i = 0; i < 3; i++ )
	{
		if( !rec.ReadFloat( linear[i] ) )
		{
			return false;
		}
	}
	for( int i = 0; i < 3; i++ )
	{
		if( !rec.ReadFloat( angular[i] ) )
		{
			return false;
		}
	}
	GetPhysics()->SetLinearVelocity( linear * rec.Frame().axis );
	GetPhysics()->SetAngularVelocity( angular * rec.Frame().axis );
	return true;
}

bool idEntity::CheckRecordMotion( idRecordIn& rec )
{
	if( rec.Frame().kind != RECORD_FRAME_CARRY )
	{
		return false;
	}
	for( int i = 0; i < 6; i++ )
	{
		float value;
		if( !rec.ReadFiniteFloat( value ) )
		{
			return false;
		}
	}
	return true;
}

// a created entry's bind master, by its created identity (the store passes it; 0 when the master records none)
bool idEntity::RecordBindChanged( const idRecordOut& rec ) const
{
	return rec.IsCreated() && GetBindMaster() != NULL && rec.BindParent() != 0;
}

void idEntity::WriteRecordBind( idRecordOut& rec ) const
{
	rec.Write64( rec.BindParent() );
	rec.WriteShort( GetBindJoint() );
	rec.WriteShort( GetBindBody() );
	rec.WriteByte( fl.bindOrientated ? 1 : 0 );
}

// BindCreatedRecords binds every created entity once all of them have spawned: the bind waits in the store's pending
// list until then (P2b.1.3). A carry's entry binds through the transition's own rows (ApplyTransitionCarry), after the
// map's BindCreatedRecords, so a carry's Bind field is read here and dropped: no pending bind
bool idEntity::ApplyRecordBind( idRecordIn& rec )
{
	uint64 parent;
	short joint, body;
	byte orientated;
	if( !rec.Read64( parent ) || !rec.ReadShort( joint ) || !rec.ReadShort( body ) || !rec.ReadByte( orientated ) )
	{
		return false;
	}
	if( rec.Frame().kind != RECORD_FRAME_CARRY )
	{
		worldStore.AddPendingBind( this, parent, joint, body, orientated != 0 );
	}
	return true;
}

// v2's rules: a created entry's, a master identity, a joint or a body or neither, an orientation flag
bool idEntity::CheckRecordBind( idRecordIn& rec )
{
	uint64 parent;
	short joint, body;
	byte orientated;
	if( !rec.IsCreated() )
	{
		return false;
	}
	if( !rec.Read64( parent ) || parent == 0 )
	{
		return false;
	}
	if( !rec.ReadShort( joint ) || !rec.ReadShort( body ) || joint < -1 || body < -1 || ( joint >= 0 && body >= 0 ) )
	{
		return false;
	}
	return rec.ReadByte( orientated ) && orientated <= 1;
}
//puncho end

/*
================
idEntity::FlagNewSnapshot
Updates the interpolationBehavior so that subclasses will know if it's safe to interpolate.
Only call this when a new snapshot has been received for this entity!
================
*/
void idEntity::FlagNewSnapshot()
{
	switch( interpolationBehavior )
	{
		case USE_NO_INTERPOLATION:
		{
			interpolationBehavior = USE_LATEST_SNAP_ONLY;
			break;
		}
		case USE_LATEST_SNAP_ONLY:
		{
			interpolationBehavior = USE_INTERPOLATION;
			break;
		}
		default:
		{
			break;
		}
	}
}

/*
================
idEntity::ServerSendEvent

   Saved events are also sent to any client that connects late so all clients
   always receive the events nomatter what time they join the game.
================
*/
void idEntity::ServerSendEvent( int eventId, const idBitMsg* msg, bool saveEvent, lobbyUserID_t excluding ) const
{
	idBitMsg	outMsg;
	byte		msgBuf[MAX_GAME_MESSAGE_SIZE];

	if( !common->IsServer() )
	{
		return;
	}

	// prevent dupe events caused by frame re-runs
	if( !gameLocal.isNewFrame )
	{
		return;
	}

	outMsg.InitWrite( msgBuf, sizeof( msgBuf ) );
	outMsg.BeginWriting();
	outMsg.WriteBits( gameLocal.GetSpawnId( this ), 32 );
	outMsg.WriteByte( eventId );
	outMsg.WriteLong( gameLocal.time );
	if( msg )
	{
		outMsg.WriteBits( msg->GetSize(), idMath::BitsForInteger( MAX_EVENT_PARAM_SIZE ) );
		outMsg.WriteData( msg->GetReadData(), msg->GetSize() );
	}
	else
	{
		outMsg.WriteBits( 0, idMath::BitsForInteger( MAX_EVENT_PARAM_SIZE ) );
	}

	idLobbyBase& lobby = session->GetActingGameStateLobbyBase();
	//puncho start - R6.3: the users the event goes to (Game_interest.cpp). The mask's bits are lobby user ordinals;
	// the old code built it as ~peerIndex, which for the excluded user's peer 0 excluded nobody and for peer 1
	// excluded the host's own user. With the filter on, a user whose peer does not hold the entity gets no event
	peerMask_t peerMask;
	if( gameLocal.NetInterestEventUsers( this, excluding, peerMask ) )
	{
		lobby.SendReliable( GAME_RELIABLE_MESSAGE_EVENT, outMsg, false, peerMask );
	}
	//puncho end

	if( saveEvent )
	{
		gameLocal.SaveEntityNetworkEvent( this, eventId, msg );
	}
}

/*
================
idEntity::ClientSendEvent
================
*/
void idEntity::ClientSendEvent( int eventId, const idBitMsg* msg ) const
{
	idBitMsg	outMsg;
	byte		msgBuf[MAX_GAME_MESSAGE_SIZE];

	if( !common->IsClient() )
	{
		return;
	}

	// prevent dupe events caused by frame re-runs
	if( !gameLocal.isNewFrame )
	{
		return;
	}

	outMsg.InitWrite( msgBuf, sizeof( msgBuf ) );
	outMsg.BeginWriting();
	outMsg.WriteBits( gameLocal.GetSpawnId( this ), 32 );
	outMsg.WriteByte( eventId );
	outMsg.WriteLong( gameLocal.serverTime );
	if( msg )
	{
		outMsg.WriteBits( msg->GetSize(), idMath::BitsForInteger( MAX_EVENT_PARAM_SIZE ) );
		outMsg.WriteData( msg->GetReadData(), msg->GetSize() );
	}
	else
	{
		outMsg.WriteBits( 0, idMath::BitsForInteger( MAX_EVENT_PARAM_SIZE ) );
	}

	session->GetActingGameStateLobbyBase().SendReliableToHost( GAME_RELIABLE_MESSAGE_EVENT, outMsg );
}

/*
================
idEntity::ServerReceiveEvent
================
*/
bool idEntity::ServerReceiveEvent( int event, int time, const idBitMsg& msg )
{
	switch( event )
	{
		case 0:
		{
		}
		default:
		{
			return false;
		}
	}
}

/*
================
idEntity::ClientReceiveEvent
================
*/
bool idEntity::ClientReceiveEvent( int event, int time, const idBitMsg& msg )
{
	int					index;
	const idSoundShader*	shader;
	s_channelType		channel;

	switch( event )
	{
		case EVENT_STARTSOUNDSHADER:
		{
			// the sound stuff would early out
			assert( gameLocal.isNewFrame );
			if( time < gameLocal.realClientTime - 1000 )
			{
				// too old, skip it ( reliable messages don't need to be parsed in full )
				common->DPrintf( "ent 0x%x: start sound shader too old (%d ms)\n", entityNumber, gameLocal.realClientTime - time );
				return true;
			}
			index = gameLocal.ClientRemapDecl( DECL_SOUND, msg.ReadLong() );
			if( index >= 0 && index < declManager->GetNumDecls( DECL_SOUND ) )
			{
				shader = declManager->SoundByIndex( index, false );
				channel = ( s_channelType )msg.ReadByte();
				StartSoundShader( shader, channel, 0, false, NULL );
			}
			return true;
		}
		case EVENT_STOPSOUNDSHADER:
		{
			// the sound stuff would early out
			assert( gameLocal.isNewFrame );
			channel = ( s_channelType )msg.ReadByte();
			StopSound( channel, false );
			return true;
		}
		default:
		{
			return false;
		}
	}
}

/*
================
idEntity::DetermineTimeGroup
================
*/
void idEntity::DetermineTimeGroup( bool slowmo )
{
	if( slowmo || common->IsMultiplayer() )
	{
		SetTimeGroup( TIME_GROUP1 );
	}
	else
	{
		SetTimeGroup( TIME_GROUP2 );
	}
}

/*
================
idEntity::SetGrabbedState
================
*/
void idEntity::SetGrabbedState( bool grabbed )
{
	fl.grabbed = grabbed;
}

/*
================
idEntity::IsGrabbed
================
*/
bool idEntity::IsGrabbed() const
{
	return fl.grabbed;
}

/*
========================
idEntity::DecayOriginAndAxisDelta
========================
*/
void idEntity::DecayOriginAndAxisDelta()
{
	idVec3 delta = vec3_zero - originDelta;
	float length = delta.Length();

	if( length > 0.01f )
	{
		length *= net_errorSmoothingDecay.GetFloat();
		if( length > net_errorSmoothingMaxDecay.GetFloat() )
		{
			length = net_errorSmoothingMaxDecay.GetFloat();
		}
		delta.Normalize();
		delta *= length;

		originDelta += delta;
	}
	else
	{
		originDelta = vec3_zero;
	}

	idQuat q;
	q.Slerp( axisDelta.ToQuat(), mat3_identity.ToQuat(), net_errorSmoothingDecay.GetFloat() );
	axisDelta = q.ToMat3();
}

/*
========================
idEntity::CreateDeltasFromOldOriginAndAxis
========================
*/
void idEntity::CreateDeltasFromOldOriginAndAxis( const idVec3& oldOrigin, const idMat3& oldAxis )
{
	// Set smooth values so we transition from the old position/axis to what we are now (visual only)
	if( GetPhysics() )
	{
		originDelta	= oldOrigin - GetPhysics()->GetOrigin();
		axisDelta	= oldAxis.Inverse() * GetPhysics()->GetAxis();
	}
}

/*
===============================================================================

  idAnimatedEntity

===============================================================================
*/

const idEventDef EV_GetJointHandle( "getJointHandle", "s", 'd' );
const idEventDef EV_ClearAllJoints( "clearAllJoints" );
const idEventDef EV_ClearJoint( "clearJoint", "d" );
const idEventDef EV_SetJointPos( "setJointPos", "ddv" );
const idEventDef EV_SetJointAngle( "setJointAngle", "ddv" );
const idEventDef EV_GetJointPos( "getJointPos", "d", 'v' );
const idEventDef EV_GetJointAngle( "getJointAngle", "d", 'v' );

CLASS_DECLARATION( idEntity, idAnimatedEntity )
EVENT( EV_GetJointHandle,		idAnimatedEntity::Event_GetJointHandle )
EVENT( EV_ClearAllJoints,		idAnimatedEntity::Event_ClearAllJoints )
EVENT( EV_ClearJoint,			idAnimatedEntity::Event_ClearJoint )
EVENT( EV_SetJointPos,			idAnimatedEntity::Event_SetJointPos )
EVENT( EV_SetJointAngle,		idAnimatedEntity::Event_SetJointAngle )
EVENT( EV_GetJointPos,			idAnimatedEntity::Event_GetJointPos )
EVENT( EV_GetJointAngle,		idAnimatedEntity::Event_GetJointAngle )
END_CLASS

/*
================
idAnimatedEntity::idAnimatedEntity
================
*/
idAnimatedEntity::idAnimatedEntity()
{
	animator.SetEntity( this );
	damageEffects = NULL;
}

/*
================
idAnimatedEntity::~idAnimatedEntity
================
*/
idAnimatedEntity::~idAnimatedEntity()
{
	damageEffect_t*	de;

	for( de = damageEffects; de; de = damageEffects )
	{
		damageEffects = de->next;
		delete de;
	}
}

/*
================
idAnimatedEntity::Save

archives object for save game file
================
*/
void idAnimatedEntity::Save( idSaveGame* savefile ) const
{
	animator.Save( savefile );

	// Wounds are very temporary, ignored at this time
	//damageEffect_t			*damageEffects;
}

/*
================
idAnimatedEntity::Restore

unarchives object from save game file
================
*/
void idAnimatedEntity::Restore( idRestoreGame* savefile )
{
	animator.Restore( savefile );

	// check if the entity has an MD5 model
	if( animator.ModelHandle() )
	{
		// set the callback to update the joints
		renderEntity.callback = idEntity::ModelCallback;
		animator.GetJoints( &renderEntity.numJoints, &renderEntity.joints );
		renderEntity.poseVersionPtr = animator.PoseVersionPtr();
		renderEntity.poseVersion = 0;
		renderEntity.poseSortKey = animator.GetPoseSortKey();
		animator.GetBounds( gameLocal.time, renderEntity.bounds );
		if( modelDefHandle != -1 )
		{
			gameRenderWorld->UpdateEntityDef( modelDefHandle, &renderEntity );
		}
		if( xrayEntityHandle != -1 )
		{
			xrayEntity.callback = renderEntity.callback;
			xrayEntity.numJoints = renderEntity.numJoints;
			xrayEntity.joints = renderEntity.joints;
			xrayEntity.poseVersionPtr = renderEntity.poseVersionPtr;
			xrayEntity.poseVersion = 0;
			xrayEntity.poseSortKey = renderEntity.poseSortKey;
			xrayEntity.bounds = renderEntity.bounds;
			gameRenderWorld->UpdateEntityDef( xrayEntityHandle, &xrayEntity );
		}
	}
}

/*
================
idAnimatedEntity::ClientPredictionThink
================
*/
void idAnimatedEntity::ClientPredictionThink()
{
	RunPhysics();
	UpdateAnimation();
	Present();
}

/*
================
idAnimatedEntity::ClientThink
================
*/
void idAnimatedEntity::ClientThink( const int curTime, const float fraction, const bool predict )
{
	InterpolatePhysics( fraction );
	UpdateAnimation();
	Present();
}

/*
================
idAnimatedEntity::Think
================
*/
void idAnimatedEntity::Think()
{
	RunPhysics();
	UpdateAnimation();
	Present();
	UpdateDamageEffects();
}

/*
================
idAnimatedEntity::UpdateAnimation
================
*/
void idAnimatedEntity::UpdateAnimation()
{
	UpdateAnimationRange( gameLocal.previousTime, gameLocal.time );
}

/*
================
idAnimatedEntity::UpdateAnimationRange
================
*/
void idAnimatedEntity::UpdateAnimationRange( int fromTime, int toTime )
{
	// don't do animations if they're not enabled
	if( !( GetThinkFlags() & TH_ANIMATE ) )
	{
		return;
	}

	// is the model an MD5?
	if( !animator.ModelHandle() )
	{
		// no, so nothing to do
		return;
	}

	// call any frame commands that have happened in the past frame
	if( !fl.hidden )
	{
		animator.ServiceAnims( fromTime, toTime );
	}

	// if the model is animating then we have to update it
	if( !animator.FrameHasChanged( toTime ) )
	{
		// still fine the way it was
		return;
	}

	// get the latest frame bounds
	animator.GetBounds( toTime, renderEntity.bounds );
	if( renderEntity.bounds.IsCleared() && !fl.hidden )
	{
		gameLocal.DPrintf( "%d: inside out bounds\n", toTime );
	}

	// update the renderEntity
	UpdateVisuals();

	// the animation is updated
	animator.ClearForceUpdate();
}

/*
================
idAnimatedEntity::GetAnimator
================
*/
idAnimator* idAnimatedEntity::GetAnimator()
{
	return &animator;
}

/*
================
idAnimatedEntity::SetModel
================
*/
void idAnimatedEntity::SetModel( const char* modelname )
{
	FreeModelDef();

	renderEntity.hModel = animator.SetModel( modelname );
	if( !renderEntity.hModel )
	{
		idEntity::SetModel( modelname );
		return;
	}

	if( !renderEntity.customSkin )
	{
		renderEntity.customSkin = animator.ModelDef()->GetDefaultSkin();
	}

	// set the callback to update the joints
	renderEntity.callback = idEntity::ModelCallback;
	animator.GetJoints( &renderEntity.numJoints, &renderEntity.joints );
	renderEntity.poseVersionPtr = animator.PoseVersionPtr();
	renderEntity.poseVersion = 0;
	renderEntity.poseSortKey = animator.GetPoseSortKey();
	animator.GetBounds( gameLocal.time, renderEntity.bounds );

	UpdateVisuals();
}

/*
=====================
idAnimatedEntity::GetJointWorldTransform
=====================
*/
bool idAnimatedEntity::GetJointWorldTransform( jointHandle_t jointHandle, int currentTime, idVec3& offset, idMat3& axis )
{
	if( !animator.GetJointTransform( jointHandle, currentTime, offset, axis ) )
	{
		return false;
	}

	ConvertLocalToWorldTransform( offset, axis );
	return true;
}

/*
==============
idAnimatedEntity::GetJointTransformForAnim
==============
*/
bool idAnimatedEntity::GetJointTransformForAnim( jointHandle_t jointHandle, int animNum, int frameTime, idVec3& offset, idMat3& axis ) const
{
	const idAnim*	anim;
	int				numJoints;
	idJointMat*		frame;

	anim = animator.GetAnim( animNum );
	if( !anim )
	{
		assert( 0 );
		return false;
	}

	numJoints = animator.NumJoints();
	if( ( jointHandle < 0 ) || ( jointHandle >= numJoints ) )
	{
		assert( 0 );
		return false;
	}

	frame = ( idJointMat* )_alloca16( numJoints * sizeof( idJointMat ) );
	gameEdit->ANIM_CreateAnimFrame( animator.ModelHandle(), anim->MD5Anim( 0 ), renderEntity.numJoints, frame, frameTime, animator.ModelDef()->GetVisualOffset(), animator.RemoveOrigin() );

	offset = frame[ jointHandle ].ToVec3();
	axis = frame[ jointHandle ].ToMat3();

	return true;
}

/*
==============
idAnimatedEntity::AddDamageEffect

  Dammage effects track the animating impact position, spitting out particles.
==============
*/
void idAnimatedEntity::AddDamageEffect( const trace_t& collision, const idVec3& velocity, const char* damageDefName )
{
	jointHandle_t jointNum;
	idVec3 origin, dir, localDir, localOrigin, localNormal;
	idMat3 axis;

	if( !g_bloodEffects.GetBool() || renderEntity.joints == NULL )
	{
		return;
	}

	const idDeclEntityDef* def = gameLocal.FindEntityDef( damageDefName, false );
	if( def == NULL )
	{
		return;
	}

	jointNum = CLIPMODEL_ID_TO_JOINT_HANDLE( collision.c.id );
	if( jointNum == INVALID_JOINT )
	{
		return;
	}

	dir = velocity;
	dir.Normalize();

	axis = renderEntity.joints[jointNum].ToMat3() * GetUnscaledVisualAxis();
	origin = renderEntity.origin + renderEntity.joints[jointNum].ToVec3() * renderEntity.axis;

	localOrigin = ( collision.c.point - origin ) * axis.Transpose();
	localNormal = collision.c.normal * axis.Transpose();
	localDir = dir * axis.Transpose();

	AddLocalDamageEffect( jointNum, localOrigin, localNormal, localDir, def, collision.c.material );
}

/*
==============
idAnimatedEntity::GetDefaultSurfaceType
==============
*/
int	idAnimatedEntity::GetDefaultSurfaceType() const
{
	return SURFTYPE_METAL;
}

/*
==============
idAnimatedEntity::AddLocalDamageEffect
==============
*/
void idAnimatedEntity::AddLocalDamageEffect( jointHandle_t jointNum, const idVec3& localOrigin, const idVec3& localNormal, const idVec3& localDir, const idDeclEntityDef* def, const idMaterial* collisionMaterial )
{
	const char* sound, *splat, *decal, *bleed;
	damageEffect_t*	de;
	idVec3 origin, dir;
	idMat3 axis;

	SetTimeState ts( GetTimeGroup() );

	axis = renderEntity.joints[jointNum].ToMat3() * GetUnscaledVisualAxis();
	origin = renderEntity.origin + renderEntity.joints[jointNum].ToVec3() * renderEntity.axis;

	origin = origin + localOrigin * axis;
	dir = localDir * axis;

	surfTypes_t type = ( collisionMaterial != NULL ) ? collisionMaterial->GetSurfaceType() : SURFTYPE_NONE;
	if( type == SURFTYPE_NONE )
	{
		type = static_cast<surfTypes_t>( GetDefaultSurfaceType() );
	}
	const bool isRicochet = ( collisionMaterial != NULL ) && ( ( collisionMaterial->GetSurfaceFlags() & SURF_RICOCHET ) != 0 );

	// start impact sound based on material type (with SURF_RICOCHET + legacySurfType fallback)
	sound = "";
	if( isRicochet )
	{
		sound = spawnArgs.GetString( "snd_ricochet" );
		if( *sound == '\0' )
		{
			sound = def->dict.GetString( "snd_ricochet" );
		}
	}
	if( *sound == '\0' )
	{
		sound = gameLocal.GetSurfaceTypeString( spawnArgs, def->dict, "snd_", type );
	}
	if( *sound != '\0' )
	{
		StartSoundShader( declManager->FindSound( sound ), SND_CHANNEL_BODY, 0, false, NULL );
	}

	// blood splats are thrown onto nearby surfaces
	splat = gameLocal.RandomSurfaceTypePrefix( spawnArgs, def->dict, "mtr_splat_", type );
	if( *splat != '\0' )
	{
		gameLocal.BloodSplat( origin, dir, 64.0f, splat );
	}

	// can't see wounds on the player model in single player mode
	if( !( IsType( idPlayer::Type ) && !common->IsMultiplayer() ) )
	{
		// place a wound overlay on the model
		decal = gameLocal.RandomSurfaceTypePrefix( spawnArgs, def->dict, "mtr_wound_", type );
		if( *decal != '\0' )
		{
			ProjectOverlay( origin, dir, 20.0f, decal );
		}
	}

	// a blood spurting wound is added
	bleed = gameLocal.GetSurfaceTypeString( spawnArgs, def->dict, "smoke_wound_", type );
	if( *bleed != '\0' )
	{
		de = new( TAG_ENTITY ) damageEffect_t;
		de->next = this->damageEffects;
		this->damageEffects = de;

		de->jointNum = jointNum;
		de->localOrigin = localOrigin;
		de->localNormal = localNormal;
		de->type = static_cast<const idDeclParticle*>( declManager->FindType( DECL_PARTICLE, bleed ) );
		de->time = gameLocal.time;
	}
}

/*
==============
idAnimatedEntity::UpdateDamageEffects
==============
*/
void idAnimatedEntity::UpdateDamageEffects()
{
	damageEffect_t*	de, **prev;

	// free any that have timed out
	prev = &this->damageEffects;
	while( *prev )
	{
		de = *prev;
		if( de->time == 0 )  	// FIXME:SMOKE
		{
			*prev = de->next;
			delete de;
		}
		else
		{
			prev = &de->next;
		}
	}

	if( !g_bloodEffects.GetBool() )
	{
		return;
	}

	// emit a particle for each bleeding wound
	for( de = this->damageEffects; de; de = de->next )
	{
		idVec3 origin, start;
		idMat3 axis;

		animator.GetJointTransform( de->jointNum, gameLocal.time, origin, axis );
		axis *= GetUnscaledVisualAxis();
		origin = renderEntity.origin + origin * renderEntity.axis;
		start = origin + de->localOrigin * axis;
		if( !gameLocal.smokeParticles->EmitSmoke( de->type, de->time, gameLocal.random.CRandomFloat(), start, axis, GetTimeGroup() /*_D3XP*/ ) )
		{
			de->time = 0;
		}
	}
}

/*
================
idAnimatedEntity::ClientReceiveEvent
================
*/
bool idAnimatedEntity::ClientReceiveEvent( int event, int time, const idBitMsg& msg )
{
	int damageDefIndex;
	int materialIndex;
	jointHandle_t jointNum;
	idVec3 localOrigin, localNormal, localDir;

	switch( event )
	{
		case EVENT_ADD_DAMAGE_EFFECT:
		{
			jointNum = ( jointHandle_t ) msg.ReadShort();
			localOrigin[0] = msg.ReadFloat();
			localOrigin[1] = msg.ReadFloat();
			localOrigin[2] = msg.ReadFloat();
			localNormal = msg.ReadDir( 24 );
			localDir = msg.ReadDir( 24 );
			damageDefIndex = gameLocal.ClientRemapDecl( DECL_ENTITYDEF, msg.ReadLong() );
			materialIndex = gameLocal.ClientRemapDecl( DECL_MATERIAL, msg.ReadLong() );
			const idDeclEntityDef* damageDef = static_cast<const idDeclEntityDef*>( declManager->DeclByIndex( DECL_ENTITYDEF, damageDefIndex ) );
			const idMaterial* collisionMaterial = static_cast<const idMaterial*>( declManager->DeclByIndex( DECL_MATERIAL, materialIndex ) );
			AddLocalDamageEffect( jointNum, localOrigin, localNormal, localDir, damageDef, collisionMaterial );
			return true;
		}
		default:
		{
			return idEntity::ClientReceiveEvent( event, time, msg );
		}
	}
}

/*
================
idAnimatedEntity::Event_GetJointHandle

looks up the number of the specified joint.  returns INVALID_JOINT if the joint is not found.
================
*/
void idAnimatedEntity::Event_GetJointHandle( const char* jointname )
{
	jointHandle_t joint;

	joint = animator.GetJointHandle( jointname );
	idThread::ReturnInt( joint );
}

/*
================
idAnimatedEntity::Event_ClearAllJoints

removes any custom transforms on all joints
================
*/
void idAnimatedEntity::Event_ClearAllJoints()
{
	animator.ClearAllJoints();
}

/*
================
idAnimatedEntity::Event_ClearJoint

removes any custom transforms on the specified joint
================
*/
void idAnimatedEntity::Event_ClearJoint( jointHandle_t jointnum )
{
	animator.ClearJoint( jointnum );
}

/*
================
idAnimatedEntity::Event_SetJointPos

modifies the position of the joint based on the transform type
================
*/
void idAnimatedEntity::Event_SetJointPos( jointHandle_t jointnum, jointModTransform_t transform_type, const idVec3& pos )
{
	animator.SetJointPos( jointnum, transform_type, pos );
}

/*
================
idAnimatedEntity::Event_SetJointAngle

modifies the orientation of the joint based on the transform type
================
*/
void idAnimatedEntity::Event_SetJointAngle( jointHandle_t jointnum, jointModTransform_t transform_type, const idAngles& angles )
{
	idMat3 mat;

	mat = angles.ToMat3();
	animator.SetJointAxis( jointnum, transform_type, mat );
}

/*
================
idAnimatedEntity::Event_GetJointPos

returns the position of the joint in worldspace
================
*/
void idAnimatedEntity::Event_GetJointPos( jointHandle_t jointnum )
{
	idVec3 offset;
	idMat3 axis;

	if( !GetJointWorldTransform( jointnum, gameLocal.time, offset, axis ) )
	{
		gameLocal.Warning( "Joint # %d out of range on entity '%s'",  jointnum, name.c_str() );
	}

	idThread::ReturnVector( offset );
}

/*
================
idAnimatedEntity::Event_GetJointAngle

returns the orientation of the joint in worldspace
================
*/
void idAnimatedEntity::Event_GetJointAngle( jointHandle_t jointnum )
{
	idVec3 offset;
	idMat3 axis;

	if( !GetJointWorldTransform( jointnum, gameLocal.time, offset, axis ) )
	{
		gameLocal.Warning( "Joint # %d out of range on entity '%s'",  jointnum, name.c_str() );
	}

	idAngles ang = axis.ToAngles();
	idVec3 vec( ang[ 0 ], ang[ 1 ], ang[ 2 ] );
	idThread::ReturnVector( vec );
}
