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
#include "physics/Physics_SJRagdoll.h"
#include "gamesys/Schema.h"	//puncho - schema (P1-A1a): expands ENTITY_BIND_SCHEMA
#include <cmath>

/*
===============================================================================

	idEntity

===============================================================================
*/

// overridable events
const idEventDef EV_PostSpawn( "<postspawn>", NULL );
const idEventDef EV_FindTargets( "<findTargets>", NULL );
const idEventDef EV_Touch( "<touch>", "et" );
const idEventDef EV_GetName( "getName", NULL, 's' );
const idEventDef EV_SetName( "setName", "s" );
const idEventDef EV_Activate( "activate", "e" );
const idEventDef EV_ActivateTargets( "activateTargets", "e" );
const idEventDef EV_NumTargets( "numTargets", NULL, 'f' );
const idEventDef EV_GetTarget( "getTarget", "f", 'e' );
const idEventDef EV_RandomTarget( "randomTarget", "s", 'e' );
const idEventDef EV_Bind( "bind", "e" );
const idEventDef EV_BindPosition( "bindPosition", "e" );
const idEventDef EV_BindToJoint( "bindToJoint", "esf" );
const idEventDef EV_Unbind( "unbind", NULL );
const idEventDef EV_RemoveBinds( "removeBinds" );
const idEventDef EV_SpawnBind( "<spawnbind>", NULL );
const idEventDef EV_SetOwner( "setOwner", "e" );
const idEventDef EV_SetModel( "setModel", "s" );
const idEventDef EV_SetSkin( "setSkin", "s" );
const idEventDef EV_GetWorldOrigin( "getWorldOrigin", NULL, 'v' );
const idEventDef EV_SetWorldOrigin( "setWorldOrigin", "v" );
const idEventDef EV_GetOrigin( "getOrigin", NULL, 'v' );
const idEventDef EV_SetOrigin( "setOrigin", "v" );
const idEventDef EV_GetAngles( "getAngles", NULL, 'v' );
const idEventDef EV_SetAngles( "setAngles", "v" );
const idEventDef EV_GetLinearVelocity( "getLinearVelocity", NULL, 'v' );
const idEventDef EV_SetLinearVelocity( "setLinearVelocity", "v" );
const idEventDef EV_GetAngularVelocity( "getAngularVelocity", NULL, 'v' );
const idEventDef EV_SetAngularVelocity( "setAngularVelocity", "v" );
const idEventDef EV_GetSize( "getSize", NULL, 'v' );
const idEventDef EV_SetSize( "setSize", "vv" );
const idEventDef EV_GetMins( "getMins", NULL, 'v' );
const idEventDef EV_GetMaxs( "getMaxs", NULL, 'v' );
const idEventDef EV_IsHidden( "isHidden", NULL, 'd' );
const idEventDef EV_Hide( "hide", NULL );
const idEventDef EV_Show( "show", NULL );
const idEventDef EV_Touches( "touches", "E", 'd' );
const idEventDef EV_ClearSignal( "clearSignal", "d" );
const idEventDef EV_GetShaderParm( "getShaderParm", "d", 'f' );
const idEventDef EV_SetShaderParm( "setShaderParm", "df" );
const idEventDef EV_SetShaderParms( "setShaderParms", "ffff" );
const idEventDef EV_SetColor( "setColor", "fff" );
const idEventDef EV_GetColor( "getColor", NULL, 'v' );
const idEventDef EV_CacheSoundShader( "cacheSoundShader", "s" );
const idEventDef EV_StartSoundShader( "startSoundShader", "sd", 'f' );
const idEventDef EV_StartSound( "startSound", "sdd", 'f' );
const idEventDef EV_StopSound( "stopSound", "dd" );
const idEventDef EV_FadeSound( "fadeSound", "dff" );
const idEventDef EV_SetGuiParm( "setGuiParm", "ss" );
const idEventDef EV_SetGuiFloat( "setGuiFloat", "sf" );
const idEventDef EV_GetNextKey( "getNextKey", "ss", 's' );
const idEventDef EV_SetKey( "setKey", "ss" );
const idEventDef EV_GetKey( "getKey", "s", 's' );
const idEventDef EV_GetIntKey( "getIntKey", "s", 'f' );
const idEventDef EV_GetFloatKey( "getFloatKey", "s", 'f' );
const idEventDef EV_GetVectorKey( "getVectorKey", "s", 'v' );
const idEventDef EV_GetEntityKey( "getEntityKey", "s", 'e' );
const idEventDef EV_RestorePosition( "restorePosition" );
const idEventDef EV_UpdateCameraTarget( "<updateCameraTarget>", NULL );
const idEventDef EV_DistanceTo( "distanceTo", "E", 'f' );
const idEventDef EV_DistanceToPoint( "distanceToPoint", "v", 'f' );
const idEventDef EV_StartFx( "startFx", "s" );
const idEventDef EV_HasFunction( "hasFunction", "s", 'd' );
const idEventDef EV_CallFunction( "callFunction", "s" );
const idEventDef EV_SetNeverDormant( "setNeverDormant", "d" );
const idEventDef EV_SetGui( "setGui", "ds" );
const idEventDef EV_PrecacheGui( "precacheGui", "s" );
const idEventDef EV_GetGuiParm( "getGuiParm", "ds", 's' );
const idEventDef EV_GetGuiParmFloat( "getGuiParmFloat", "ds", 'f' );
const idEventDef EV_MotionBlurOn( "motionBlurOn" );
const idEventDef EV_MotionBlurOff( "motionBlurOff" );
const idEventDef EV_GuiNamedEvent( "guiNamedEvent", "ds" );

ABSTRACT_DECLARATION( idClass, idEntity )
EVENT( EV_GetName,				idEntity::Event_GetName )
EVENT( EV_SetName,				idEntity::Event_SetName )
EVENT( EV_FindTargets,			idEntity::Event_FindTargets )
EVENT( EV_ActivateTargets,		idEntity::Event_ActivateTargets )
EVENT( EV_NumTargets,			idEntity::Event_NumTargets )
EVENT( EV_GetTarget,			idEntity::Event_GetTarget )
EVENT( EV_RandomTarget,			idEntity::Event_RandomTarget )
EVENT( EV_BindToJoint,			idEntity::Event_BindToJoint )
EVENT( EV_RemoveBinds,			idEntity::Event_RemoveBinds )
EVENT( EV_Bind,					idEntity::Event_Bind )
EVENT( EV_BindPosition,			idEntity::Event_BindPosition )
EVENT( EV_Unbind,				idEntity::Event_Unbind )
EVENT( EV_SpawnBind,			idEntity::Event_SpawnBind )
EVENT( EV_SetOwner,				idEntity::Event_SetOwner )
EVENT( EV_SetModel,				idEntity::Event_SetModel )
EVENT( EV_SetSkin,				idEntity::Event_SetSkin )
EVENT( EV_GetShaderParm,		idEntity::Event_GetShaderParm )
EVENT( EV_SetShaderParm,		idEntity::Event_SetShaderParm )
EVENT( EV_SetShaderParms,		idEntity::Event_SetShaderParms )
EVENT( EV_SetColor,				idEntity::Event_SetColor )
EVENT( EV_GetColor,				idEntity::Event_GetColor )
EVENT( EV_IsHidden,				idEntity::Event_IsHidden )
EVENT( EV_Hide,					idEntity::Event_Hide )
EVENT( EV_Show,					idEntity::Event_Show )
EVENT( EV_CacheSoundShader,		idEntity::Event_CacheSoundShader )
EVENT( EV_StartSoundShader,		idEntity::Event_StartSoundShader )
EVENT( EV_StartSound,			idEntity::Event_StartSound )
EVENT( EV_StopSound,			idEntity::Event_StopSound )
EVENT( EV_FadeSound,			idEntity::Event_FadeSound )
EVENT( EV_GetWorldOrigin,		idEntity::Event_GetWorldOrigin )
EVENT( EV_SetWorldOrigin,		idEntity::Event_SetWorldOrigin )
EVENT( EV_GetOrigin,			idEntity::Event_GetOrigin )
EVENT( EV_SetOrigin,			idEntity::Event_SetOrigin )
EVENT( EV_GetAngles,			idEntity::Event_GetAngles )
EVENT( EV_SetAngles,			idEntity::Event_SetAngles )
EVENT( EV_GetLinearVelocity,	idEntity::Event_GetLinearVelocity )
EVENT( EV_SetLinearVelocity,	idEntity::Event_SetLinearVelocity )
EVENT( EV_GetAngularVelocity,	idEntity::Event_GetAngularVelocity )
EVENT( EV_SetAngularVelocity,	idEntity::Event_SetAngularVelocity )
EVENT( EV_GetSize,				idEntity::Event_GetSize )
EVENT( EV_SetSize,				idEntity::Event_SetSize )
EVENT( EV_GetMins,				idEntity::Event_GetMins )
EVENT( EV_GetMaxs,				idEntity::Event_GetMaxs )
EVENT( EV_Touches,				idEntity::Event_Touches )
EVENT( EV_SetGuiParm, 			idEntity::Event_SetGuiParm )
EVENT( EV_SetGuiFloat, 			idEntity::Event_SetGuiFloat )
EVENT( EV_GetNextKey,			idEntity::Event_GetNextKey )
EVENT( EV_SetKey,				idEntity::Event_SetKey )
EVENT( EV_GetKey,				idEntity::Event_GetKey )
EVENT( EV_GetIntKey,			idEntity::Event_GetIntKey )
EVENT( EV_GetFloatKey,			idEntity::Event_GetFloatKey )
EVENT( EV_GetVectorKey,			idEntity::Event_GetVectorKey )
EVENT( EV_GetEntityKey,			idEntity::Event_GetEntityKey )
EVENT( EV_RestorePosition,		idEntity::Event_RestorePosition )
EVENT( EV_UpdateCameraTarget,	idEntity::Event_UpdateCameraTarget )
EVENT( EV_DistanceTo,			idEntity::Event_DistanceTo )
EVENT( EV_DistanceToPoint,		idEntity::Event_DistanceToPoint )
EVENT( EV_StartFx,				idEntity::Event_StartFx )
EVENT( EV_Thread_WaitFrame,		idEntity::Event_WaitFrame )
EVENT( EV_Thread_Wait,			idEntity::Event_Wait )
EVENT( EV_HasFunction,			idEntity::Event_HasFunction )
EVENT( EV_CallFunction,			idEntity::Event_CallFunction )
EVENT( EV_SetNeverDormant,		idEntity::Event_SetNeverDormant )
EVENT( EV_SetGui,				idEntity::Event_SetGui )
EVENT( EV_PrecacheGui,			idEntity::Event_PrecacheGui )
EVENT( EV_GetGuiParm,			idEntity::Event_GetGuiParm )
EVENT( EV_GetGuiParmFloat,		idEntity::Event_GetGuiParmFloat )
EVENT( EV_GuiNamedEvent,		idEntity::Event_GuiNamedEvent )
END_CLASS

CLASS_SCHEMA_KEYS( idEntity, ENTITY_SCHEMA )	//puncho - P2b.2.5b: the FGD's rows and the row checks (Schema.h)

/*
================
UpdateGuiParms
================
*/
void UpdateGuiParms( idUserInterface* gui, const idDict* args )
{
	if( gui == NULL || args == NULL )
	{
		return;
	}
	const idKeyValue* kv = args->MatchPrefix( "gui_parm", NULL );
	while( kv )
	{
		gui->SetStateString( kv->GetKey(), kv->GetValue() );
		kv = args->MatchPrefix( "gui_parm", kv );
	}
	gui->SetStateBool( "noninteractive",  args->GetBool( "gui_noninteractive" ) ) ;
	gui->StateChanged( gameLocal.time );
}

/*
================
AddRenderGui
================
*/
void AddRenderGui( const char* name, idUserInterface** gui, const idDict* args )
{
	const idKeyValue* kv = args->MatchPrefix( "gui_parm", NULL );
	*gui = uiManager->FindGui( name, true, ( kv != NULL ) );
	UpdateGuiParms( *gui, args );
}

/*
================
idGameEdit::ParseSpawnArgsToRenderEntity

parse the static model parameters
this is the canonical renderEntity parm parsing,
which should be used by dmap and the editor
================
*/
void idGameEdit::ParseSpawnArgsToRenderEntity( const idDict* args, renderEntity_t* renderEntity, const idDeclEntityDef* def )
{
	int			i;
	idStr		temp;
	idVec3		color;
	const idDeclModelDef* modelDef;

	memset( renderEntity, 0, sizeof( *renderEntity ) );
	const float distanceScale = gameLocal.world != NULL ? gameLocal.world->spawnArgs.GetFloat( "maxVisDistScale", "1" ) : 1.0f;
	const float pixelScale = gameLocal.world != NULL ? gameLocal.world->spawnArgs.GetFloat( "minVisPixelsScale", "1" ) : 1.0f;
	renderEntity->maxVisDist = Max( 0.0f, args->GetFloat( "maxVisDist", "0" ) * distanceScale );
	renderEntity->minVisPixels = Max( 0.0f, args->GetFloat( "minVisPixels", "0" ) * pixelScale );
	renderEntity->cullShadow = args->GetBool( "cullShadow", "0" ) ? 1 : 0;
	renderEntity->lodScale = args->GetFloat( "lodScale", "1" );

	temp = args->GetString( "model" );

	modelDef = NULL;
	if( temp.Length() > 0 )
	{
		modelDef = static_cast<const idDeclModelDef*>( declManager->FindType( DECL_MODELDEF, temp, false ) );
		if( modelDef )
		{
			renderEntity->hModel = modelDef->ModelHandle();
		}
		if( !renderEntity->hModel )
		{
			renderEntity->hModel = renderModelManager->FindModel( temp );
		}
	}
	// RB: TrenchBroom interop
	else if( def != NULL )
	{
		// if the name starts with genmodel_ it means that it was generated by exportModelsToTrenchBroom
		// and we have a special entityDef for it in base/def/_tb_models.def

		temp = args->GetString( "name" );
		if( idStr::Icmpn( temp, "genmodel_", 9 ) == 0 )
		{
			// grab the model key from the definition instead
			temp = def->dict.GetString( "model" );
			if( temp.Length() > 0 )
			{
				modelDef = static_cast<const idDeclModelDef*>( declManager->FindType( DECL_MODELDEF, temp, false ) );
				if( modelDef )
				{
					renderEntity->hModel = modelDef->ModelHandle();
				}
				if( !renderEntity->hModel )
				{
					renderEntity->hModel = renderModelManager->FindModel( temp );
				}
			}
		}
	}
	// RB end

	if( renderEntity->hModel )
	{
		// RB: glTF2 models can be static and cached
		if( renderEntity->hModel->IsDynamicModel() == DM_STATIC )
		{
			renderEntity->bounds = renderEntity->hModel->Bounds( NULL );
		}
		else
		{
			renderEntity->bounds = renderEntity->hModel->Bounds( renderEntity );
		}
	}
	else
	{
		renderEntity->bounds.Zero();
	}

	temp = args->GetString( "skin" );
	if( temp.Length() > 0 )
	{
		renderEntity->customSkin = declManager->FindSkin( temp );
	}
	else if( modelDef )
	{
		renderEntity->customSkin = modelDef->GetDefaultSkin();
	}

	temp = args->GetString( "shader" );
	if( temp.Length() > 0 )
	{
		renderEntity->customShader = declManager->FindMaterial( temp );
	}

	args->GetVector( "origin", "0 0 0", renderEntity->origin );

	// get the rotation matrix in either full form, or single angle form
	idMat3 physAxis;
	idVec3 scaleVec;
	idEntity::ParseSpawnTransform( *args, physAxis, scaleVec, args->GetString( "name" ) );
	renderEntity->axis = physAxis;
	if( !idCollisionModelManager::IsUnitModelScale( scaleVec ) )
	{
		renderEntity->axis[0] *= scaleVec.x;
		renderEntity->axis[1] *= scaleVec.y;
		renderEntity->axis[2] *= scaleVec.z;
	}

	renderEntity->referenceSound = NULL;

	// get shader parms
	args->GetVector( "_color", "1 1 1", color );
	renderEntity->shaderParms[ SHADERPARM_RED ]		= color[0];
	renderEntity->shaderParms[ SHADERPARM_GREEN ]	= color[1];
	renderEntity->shaderParms[ SHADERPARM_BLUE ]	= color[2];
	renderEntity->shaderParms[ 3 ]					= args->GetFloat( "shaderParm3", "1" );
	renderEntity->shaderParms[ 4 ]					= args->GetFloat( "shaderParm4", "0" );
	renderEntity->shaderParms[ 5 ]					= args->GetFloat( "shaderParm5", "0" );
	renderEntity->shaderParms[ 6 ]					= args->GetFloat( "shaderParm6", "0" );
	renderEntity->shaderParms[ 7 ]					= args->GetFloat( "shaderParm7", "0" );
	renderEntity->shaderParms[ 8 ]					= args->GetFloat( "shaderParm8", "0" );
	renderEntity->shaderParms[ 9 ]					= args->GetFloat( "shaderParm9", "0" );
	renderEntity->shaderParms[ 10 ]					= args->GetFloat( "shaderParm10", "0" );
	renderEntity->shaderParms[ 11 ]					= args->GetFloat( "shaderParm11", "0" );

	// check noDynamicInteractions flag
	renderEntity->noDynamicInteractions = args->GetBool( "noDynamicInteractions" );

	// check noshadows flag
	renderEntity->noShadow = args->GetBool( "noshadows" );

	// check noselfshadows flag
	renderEntity->noSelfShadow = args->GetBool( "noselfshadows" );

	// init any guis, including entity-specific states
	for( i = 0; i < MAX_RENDERENTITY_GUI; i++ )
	{
		temp = args->GetString( i == 0 ? "gui" : va( "gui%d", i + 1 ) );
		if( temp.Length() > 0 )
		{
			AddRenderGui( temp, &renderEntity->gui[ i ], args );
		}
	}
}

/*
================
idGameEdit::ParseSpawnArgsToRefSound

parse the sound parameters
this is the canonical refSound parm parsing,
which should be used by dmap and the editor
================
*/
void idGameEdit::ParseSpawnArgsToRefSound( const idDict* args, refSound_t* refSound )
{
	const char*	temp;

	memset( refSound, 0, sizeof( *refSound ) );

	refSound->parms.minDistance = args->GetFloat( "s_mindistance" );
	refSound->parms.maxDistance = args->GetFloat( "s_maxdistance" );
	refSound->parms.volume = args->GetFloat( "s_volume" );
	refSound->parms.shakes = args->GetFloat( "s_shakes" );
#if defined( USE_SOUND_MIXER )
	refSound->parms.energy = args->GetFloat( "s_energy" );	//puncho - DL2 (R-DL-4): the speaker's raw reach, metres
#endif

	args->GetVector( "origin", "0 0 0", refSound->origin );

	refSound->referenceSound  = NULL;

	// if a diversity is not specified, every sound start will make
	// a random one.  Specifying diversity is usefull to make multiple
	// lights all share the same buzz sound offset, for instance.
	refSound->diversity = args->GetFloat( "s_diversity", "-1" );
	refSound->waitfortrigger = args->GetBool( "s_waitfortrigger" );

	if( args->GetBool( "s_omni" ) )
	{
		refSound->parms.soundShaderFlags |= SSF_OMNIDIRECTIONAL;
	}
	if( args->GetBool( "s_looping" ) )
	{
		refSound->parms.soundShaderFlags |= SSF_LOOPING;
	}
	if( args->GetBool( "s_occlusion" ) )
	{
		refSound->parms.soundShaderFlags |= SSF_NO_OCCLUSION;
	}
	if( args->GetBool( "s_global" ) )
	{
		refSound->parms.soundShaderFlags |= SSF_GLOBAL;
	}
	if( args->GetBool( "s_unclamped" ) )
	{
		refSound->parms.soundShaderFlags |= SSF_UNCLAMPED;
	}
	refSound->parms.soundClass = args->GetInt( "s_soundClass" );

	temp = args->GetString( "s_shader" );
	if( temp[0] != '\0' )
	{
		refSound->shader = declManager->FindSound( temp );
	}
}

/*
===============
idEntity::UpdateChangeableSpawnArgs

Any key val pair that might change during the course of the game ( via a gui or whatever )
should be initialize here so a gui or other trigger can change something and have it updated
properly. An optional source may be provided if the values reside in an outside dictionary and
first need copied over to spawnArgs
===============
*/
void idEntity::UpdateChangeableSpawnArgs( const idDict* source )
{
	int i;
	const char* target;

	if( !source )
	{
		source = &spawnArgs;
	}
	cameraTarget = NULL;
	target = source->GetString( "cameraTarget" );
	if( target != NULL && target[0] != '\0' )
	{
		// update the camera taget
		PostEventMS( &EV_UpdateCameraTarget, 0 );
	}

	for( i = 0; i < MAX_RENDERENTITY_GUI; i++ )
	{
		UpdateGuiParms( renderEntity.gui[ i ], source );
	}
}

/*
================
idEntity::idEntity
================
*/
idEntity::idEntity():
	useClientInterpolation( true ),
	predictionKey( INVALID_PREDICTION_KEY ),
	originDelta( vec3_zero ),
	axisDelta( mat3_identity ),
	interpolationBehavior( USE_NO_INTERPOLATION ),
	modelScale( 1.0f, 1.0f, 1.0f )
{

	entityNumber	= ENTITYNUM_NONE;
	entityDefNumber = -1;

	budgetNode.SetOwner( this );
	mapSpawnIndex = -1;
	budgetClass = BUDGET_NONE;
	worldCreatedId = 0;
	worldCreatedTime = 0;
	budgetJoinSeq = 0;
	worldFlags = 0;
	spawnNode.SetOwner( this );
	activeNode.SetOwner( this );

	snapshotNode.SetOwner( this );
	snapshotChanged = -1;
	snapshotStale = false;
	snapshotBits = 0;

	thinkFlags		= 0;
	dormantStart	= 0;
	dormantRadius = 0.0f;
	dormantHysteresis = 1024.0f;
	dormantEngagedScale = 2.0f;
	dormantWakeDeferredAt = 0;
	dormantWakeRequested = false;
	cinematic		= false;
	renderView		= NULL;
	cameraTarget	= NULL;
	health			= 0;

	physics			= NULL;
	bindMaster		= NULL;
	bindJoint		= INVALID_JOINT;
	bindBody		= -1;
	teamMaster		= NULL;
	teamChain		= NULL;
	signals			= NULL;

	snapshotsReceived = 0;

	memset( PVSAreas, 0, sizeof( PVSAreas ) );
	numPVSAreas		= -1;

	memset( &fl, 0, sizeof( fl ) );
	fl.neverDormant	= true;			// most entities never go dormant

	memset( &renderEntity, 0, sizeof( renderEntity ) );
	modelDefHandle	= -1;
	memset( &refSound, 0, sizeof( refSound ) );

	mpGUIState = -1;

	memset( &xrayEntity, 0, sizeof( xrayEntity ) );

	timeGroup = TIME_GROUP1;
	xrayEntityHandle = -1;
	xraySkin = NULL;

	noGrab = false;
}

/*
================
idEntity::FixupLocalizedStrings
================
*/
void idEntity::FixupLocalizedStrings()
{
	for( int i = 0; i < spawnArgs.GetNumKeyVals(); i++ )
	{
		const idKeyValue* kv = spawnArgs.GetKeyVal( i );
		if( idStr::Cmpn( kv->GetValue(), STRTABLE_ID, STRTABLE_ID_LENGTH ) == 0 )
		{
			spawnArgs.Set( kv->GetKey(), idLocalization::GetString( kv->GetValue() ) );
		}
	}
}

/*
================
idEntity::Spawn
================
*/
void idEntity::Spawn()
{
	int					i;
	idStr				temp;
	idVec3				origin;
	idMat3				axis;
	const idKeyValue*	networkSync;
	const char*			classname;
	const char*			scriptObjectName;

	gameLocal.RegisterEntity( this, -1, gameLocal.GetSpawnArgs() );

	spawnArgs.GetString( "classname", NULL, &classname );	// HAND: a pointer, the entity def's name
	const idDeclEntityDef* def = gameLocal.FindEntityDef( classname, false );
	if( def )
	{
		entityDefNumber = def->Index();
	}

	FixupLocalizedStrings();

	// parse static models the same way the editor display does
	gameEdit->ParseSpawnArgsToRenderEntity( &spawnArgs, &renderEntity );

	renderEntity.entityNum = entityNumber;

	xraySkin = NULL;
	renderEntity.xrayIndex = 1;

	idStr str;
	if( spawnArgs.GetString( "skin_xray", "", str ) )	// HAND: a local, applied only when present
	{
		xraySkin = declManager->FindSkin( str.c_str() );
	}

	// go dormant within 100ms so that when the map starts most monsters are dormant
	dormantStart = gameLocal.time - DELAY_DORMANT_TIME + 100;

	origin = renderEntity.origin;
	const char* spawnName = spawnArgs.GetString( "name", "" );
	ParseSpawnTransform( spawnArgs, axis, modelScale, ( spawnName[0] != '\0' ) ? spawnName : classname, true );

	// do the audio parsing the same way dmap and the editor do
	gameEdit->ParseSpawnArgsToRefSound( &spawnArgs, &refSound );

	// only play SCHANNEL_PRIVATE when sndworld->PlaceListener() is called with this listenerId
	// don't spatialize sounds from the same entity
	refSound.listenerId = entityNumber + 1;

	cameraTarget = NULL;
	temp = spawnArgs.GetString( "cameraTarget" );	// HAND: a local, looked up late (EV_UpdateCameraTarget)
	if( temp.Length() > 0 )
	{
		// update the camera taget
		PostEventMS( &EV_UpdateCameraTarget, 0 );
	}

	for( i = 0; i < MAX_RENDERENTITY_GUI; i++ )
	{
		UpdateGuiParms( renderEntity.gui[ i ], &spawnArgs );
	}

	fl.solidForTeam = spawnArgs.GetBool( "solidForTeam", "0" );	// HAND: fl bitfield
	fl.neverDormant = spawnArgs.GetBool( "neverDormant", "0" );	// HAND: fl bitfield
	//puncho start - P2b.2.5b: ENTITY_SCHEMA's keyed rows (Entity.h), noGrab, the dormancy slice and health, read where the
	// dormancy keys were; the dormancy values are clamped after it, as before
	ENTITY_SCHEMA( SCHEMA_SPAWN, ( *this ) )
	dormantRadius = Max( 0.0f, dormantRadius );
	dormantHysteresis = Max( 0.0f, dormantHysteresis );
	dormantEngagedScale = Max( 0.0f, dormantEngagedScale );
	//puncho end
	dormantWakeDeferredAt = 0;
	dormantWakeRequested = false;
	fl.hidden = spawnArgs.GetBool( "hide", "0" );	// HAND: fl bitfield
	if( fl.hidden )
	{
		// make sure we're hidden, since a spawn function might not set it up right
		PostEventMS( &EV_Hide, 0 );
	}
	//puncho - P2b.2.1a
	SetCinematic( spawnArgs.GetBool( "cinematic", "0" ) );	// HAND: an argument, the setter writes the think column

	networkSync = spawnArgs.FindKey( "networkSync" );	// HAND: a pointer, applied only when present
	if( networkSync )
	{
		fl.networkSync = ( atoi( networkSync->GetValue() ) != 0 );
	}

#if 0
	if( !common->IsClient() )
	{
		// common->DPrintf( "NET: DBG %s - %s is synced: %s\n", spawnArgs.GetString( "classname", "" ), GetType()->classname, fl.networkSync ? "true" : "false" );
		if( spawnArgs.GetString( "classname", "" )[ 0 ] == '\0' && !fl.networkSync )
		{
			common->DPrintf( "NET: WRN %s entity, no classname, and no networkSync?\n", GetType()->classname );
		}
	}
#endif

	// every object will have a unique name
	temp = spawnArgs.GetString( "name", va( "%s_%s_%d", GetClassname(), spawnArgs.GetString( "classname" ), entityNumber ) );	// HAND: a local, a computed default
	SetName( temp );

	// if we have targets, wait until all entities are spawned to get them
	if( spawnArgs.MatchPrefix( "target" ) || spawnArgs.MatchPrefix( "guiTarget" ) )	// HAND: prefixes
	{
		if( gameLocal.GameState() == GAMESTATE_STARTUP )
		{
			PostEventMS( &EV_FindTargets, 0 );
		}
		else
		{
			// not during spawn, so it's ok to get the targets
			FindTargets();
		}
	}

	InitDefaultPhysics( origin, axis, def );

	SetOrigin( origin );
	SetAxis( axis );

	temp = spawnArgs.GetString( "model" );	// HAND: a local
	if( temp.Length() > 0 )
	{
		SetModel( temp );

		// Entities without models don't have origin brushes,
		// so it makes sense to apply this only IF there is a model
		origin += GetOriginBrushOffset();
		SetOrigin( origin );
	}
	// RB: TrenchBroom interop
	else if( def != NULL )
	{
		// if the name starts with genmodel_ it means that it was generated by exportModelsToTrenchBroom
		// and we have a special entityDef for it in base/def/_tb_models.def
		if( idStr::Icmpn( name.c_str(), "genmodel_", 9 ) == 0 )
		{
			// grab the model key from the definition instead
			temp = def->dict.GetString( "model" );
			if( temp.Length() > 0 )
			{
				SetModel( temp );

				// Entities without models don't have origin brushes,
				// so it makes sense to apply this only IF there is a model
				origin += GetOriginBrushOffset();
				SetOrigin( origin );
			}
		}
	}
	// RB end

	if( spawnArgs.GetString( "bind", "", temp ) )	// HAND: a local, bound late (EV_SpawnBind)
	{
		PostEventMS( &EV_SpawnBind, 0 );
	}

	// auto-start a sound on the entity
	if( IsType( idSound::Type ) && spawnArgs.GetBool( "s_transition" ) && spawnArgs.GetBool( "s_global" ) )	// HAND: tested in place
	{
		refSound.referenceSound = gameSoundWorld->AdoptCarriedEmitter( spawnArgs.GetString( "s_shader" ) );	// HAND: an argument
		renderEntity.referenceSound = refSound.referenceSound;
	}
	if( refSound.shader && !refSound.waitfortrigger && refSound.referenceSound == NULL )
	{
		StartSoundShader( refSound.shader, SND_CHANNEL_ANY, 0, false, NULL );
	}

	// setup script object
	if( ShouldConstructScriptObjectAtSpawn() && spawnArgs.GetString( "scriptobject", NULL, &scriptObjectName ) )	// HAND: a pointer
	{
		if( !scriptObject.SetType( scriptObjectName ) )
		{
			gameLocal.Error( "Script object '%s' not found on entity '%s'.", scriptObjectName, name.c_str() );
		}

		ConstructScriptObject();
	}

	// determine time group
	DetermineTimeGroup( spawnArgs.GetBool( "slowmo", "1" ) );	// HAND: an argument
}

/*
================
idEntity::~idEntity
================
*/
idEntity::~idEntity()
{
	DeconstructScriptObject();
	scriptObject.Free();

	if( thinkFlags )
	{
		BecomeInactive( thinkFlags );
	}
	activeNode.Remove();
	//puncho - P2b.2.1a: the mirror loses the entry with the node, since the slot can be reused before the next rebuild
	if( gameLocal.entityHot.activeMaintained )
	{
		gameLocal.entityHot.ActiveTombstone( entityNumber );
	}

	Signal( SIG_REMOVED );

	// we have to set back the default physics object before unbinding because the entity
	// specific physics object might be an entity variable and as such could already be destroyed.
	SetPhysics( NULL );

	// remove any entities that are bound to me
	RemoveBinds();

	// unbind from master
	Unbind();
	QuitTeam();

	gameLocal.RemoveEntityFromHash( name.c_str(), this );

	delete renderView;
	renderView = NULL;

	delete signals;
	signals = NULL;

	FreeModelDef();
	FreeSoundEmitter( false );

	if( xrayEntityHandle != -1 )
	{
		gameRenderWorld->FreeEntityDef( xrayEntityHandle );
		xrayEntityHandle = -1;
	}

	gameLocal.UnregisterEntity( this );
}

/*
================
idEntity::Save
================
*/
//puncho - dormancy (P2 review): the wake request and the wake deferral time ride the save from DORMANT_WAKE
static const int SAVE_VERSION_DORMANT_WAKE = BUILD_NUMBER_SAVE_VERSION_DORMANT_WAKE;

void idEntity::Save( idSaveGame* savefile ) const
{
	int i, j;

	savefile->WriteInt( entityNumber );
	savefile->WriteInt( entityDefNumber );

	// spawnNode and activeNode are restored by gameLocal
	savefile->WriteDict( &spawnArgs );
	savefile->WriteString( name );
	scriptObject.Save( savefile );

	savefile->WriteInt( thinkFlags );
	savefile->WriteInt( dormantStart );
	//puncho start - dormancy (P2 review): a wake requested after the entity's own think, saved before the next tic,
	// must survive the load, or the entity sleeps on while unseen or outside its radius
	if( savefile->GetBuildNumber() >= SAVE_VERSION_DORMANT_WAKE )
	{
		savefile->WriteBool( dormantWakeRequested );
		savefile->WriteInt( dormantWakeDeferredAt );
	}
	//puncho end
	savefile->WriteBool( cinematic );

	savefile->WriteObject( cameraTarget );

	savefile->WriteInt( health );

	savefile->WriteInt( targets.Num() );
	for( i = 0; i < targets.Num(); i++ )
	{
		targets[ i ].Save( savefile );
	}

	entityFlags_s flags = fl;
	LittleBitField( &flags, sizeof( flags ) );
	savefile->Write( &flags, sizeof( flags ) );

	savefile->WriteInt( timeGroup );
	savefile->WriteBool( noGrab );
	savefile->WriteRenderEntity( xrayEntity );
	savefile->WriteRenderHandle( xrayEntityHandle, "idEntity::xrayEntityHandle" );	//puncho - saves (P1-m10b)
	savefile->WriteSkin( xraySkin );

	savefile->WriteRenderEntity( renderEntity );
	savefile->WriteRenderHandle( modelDefHandle, "idEntity::modelDefHandle" );	//puncho - saves (P1-m10b)
	savefile->WriteRefSound( refSound );

	ENTITY_BIND_SCHEMA( SCHEMA_SAVE, ( *this ) )	//puncho - schema (P1-A1a): the bind branch (Entity.h)

	savefile->WriteStaticObject( defaultPhysicsObj );

	savefile->WriteInt( numPVSAreas );
	for( i = 0; i < MAX_PVS_AREAS; i++ )
	{
		savefile->WriteInt( PVSAreas[ i ] );
	}

	if( !signals )
	{
		savefile->WriteBool( false );
	}
	else
	{
		savefile->WriteBool( true );
		for( i = 0; i < NUM_SIGNALS; i++ )
		{
			savefile->WriteInt( signals->signal[ i ].Num() );
			for( j = 0; j < signals->signal[ i ].Num(); j++ )
			{
				savefile->WriteInt( signals->signal[ i ][ j ].threadnum );
				savefile->WriteString( signals->signal[ i ][ j ].function->Name() );
			}
		}
	}

	savefile->WriteInt( mpGUIState );

	ENTITY_WORLD_SCHEMA( SCHEMA_SAVE, ( *this ) )	//puncho - P2b.1.3: the world identity (Entity.h)
}

//puncho start - P2b.1.3: WorldIdentity, ENTITY_WORLD_SCHEMA's HAND entry
static const byte WORLD_IDENTITY_CREATED = 0x80;	// the flags byte's bit 7: the created id and time follow

/*
================
idEntity::SaveWorldIdentity
================
*/
void idEntity::SaveWorldIdentity( idSaveGame* savefile ) const
{
	const bool created = worldCreatedId != 0;
	savefile->WriteByte( ( byte )( worldFlags | ( created ? WORLD_IDENTITY_CREATED : 0 ) ) );
	savefile->WriteByte( ( byte )( budgetClass + 1 ) );
	if( budgetClass != BUDGET_NONE )
	{
		savefile->WriteInt( ( int )budgetJoinSeq );
	}
	if( created )
	{
		savefile->WriteInt( ( int )( uint32 )worldCreatedId );
		savefile->WriteInt( ( int )( uint32 )( worldCreatedId >> 32 ) );
		savefile->WriteInt( ( int )( uint32 )worldCreatedTime );
		savefile->WriteInt( ( int )( uint32 )( ( uint64 )worldCreatedTime >> 32 ) );
	}
}

/*
================
idEntity::RestoreWorldIdentity

A flag bit this build does not know, a budget class past NUM_BUDGETS (entityBudget_t) or a created id of 0
is a malformed save.
================
*/
void idEntity::RestoreWorldIdentity( idRestoreGame* savefile )
{
	byte flags, budget;
	savefile->ReadByte( flags );
	savefile->ReadByte( budget );
	if( ( flags & ~( WORLD_IDENTITY_CREATED | WORLD_FLAGS_ALL ) ) != 0 || budget > NUM_BUDGETS )
	{
		savefile->Error( "Invalid WorldIdentity of entity '%s' (flags %02x, budget %d)", name.c_str(), flags, budget );
	}
	worldFlags = flags & WORLD_FLAGS_ALL;
	budgetClass = budget - 1;
	budgetJoinSeq = 0;
	if( budgetClass != BUDGET_NONE )
	{
		int seq;
		savefile->ReadInt( seq );
		budgetJoinSeq = ( uint32 )seq;
	}
	worldCreatedId = 0;
	worldCreatedTime = 0;
	if( flags & WORLD_IDENTITY_CREATED )
	{
		int idLow, idHigh, timeLow, timeHigh;
		savefile->ReadInt( idLow );
		savefile->ReadInt( idHigh );
		savefile->ReadInt( timeLow );
		savefile->ReadInt( timeHigh );
		worldCreatedId = ( uint64 )( uint32 )idLow | ( ( uint64 )( uint32 )idHigh << 32 );
		worldCreatedTime = ( int64 )( ( uint64 )( uint32 )timeLow | ( ( uint64 )( uint32 )timeHigh << 32 ) );
		if( worldCreatedId == 0 )
		{
			savefile->Error( "Invalid WorldIdentity of entity '%s' (created id 0)", name.c_str() );
		}
	}
}

/*
================
idEntity::RestoreLegacyWorldKeys

A save before RECORD_IDENTITY kept the world identity in spawnArgs keys: each is parsed into its member and deleted,
so no dict holds one after the load. The created ids are kept, never zeroed: a bound pair of a 1429 save stays bound
through them (the commit's bind check, BindCreatedRecords), and a 1428 save's WSTO 3 keeps the nextCreatedId they were
taken from. Such a save has no join seq: its budget classes rejoin in spawn order (ResetEntityBudgets). The bind keys
lived only between an apply and its BindCreatedRecords, but a 1429 save kept them: they are deleted too.
================
*/
// every spawnArgs key a build before RECORD_IDENTITY wrote: RestoreLegacyWorldKeys deletes them, NumLegacyWorldKeys
// counts them (listMapRecords)
static const char* const legacyWorldKeys[] =
{
	"_worldCreatedId", "_worldCreatedTime", "_worldDeparted", "_worldTaken", "_budgetClass",
	"_worldBindParent", "_worldBindJoint", "_worldBindBody", "_worldBindOrientated"
};

void idEntity::RestoreLegacyWorldKeys()
{
	worldCreatedId = strtoull( spawnArgs.GetString( "_worldCreatedId", "0" ), NULL, 10 );
	worldCreatedTime = worldCreatedId != 0 ? strtoll( spawnArgs.GetString( "_worldCreatedTime", "0" ), NULL, 10 ) : 0;
	worldFlags = ( spawnArgs.GetBool( "_worldDeparted" ) ? WORLD_FLAG_DEPARTED : 0 ) | ( spawnArgs.GetBool( "_worldTaken" ) ? WORLD_FLAG_TAKEN : 0 );
	const int budget = spawnArgs.GetInt( "_budgetClass", "-1" );
	budgetClass = ( budget >= 0 && budget < BUDGET_CORPSE ) ? budget : BUDGET_NONE;	//puncho - c15b: such a save predates the corpse class
	budgetJoinSeq = 0;
	for( int i = 0; i < ( int )ARRAY_COUNT( legacyWorldKeys ); i++ )
	{
		spawnArgs.Delete( legacyWorldKeys[i] );
	}
}

/*
================
idEntity::NumLegacyWorldKeys

The legacy keys this entity's spawnArgs still hold: 0 once loaded, since a load deletes them and nothing writes them
================
*/
int idEntity::NumLegacyWorldKeys() const
{
	int count = 0;
	for( int i = 0; i < ( int )ARRAY_COUNT( legacyWorldKeys ); i++ )
	{
		count += spawnArgs.FindKey( legacyWorldKeys[i] ) != NULL ? 1 : 0;
	}
	return count;
}
//puncho end

/*
================
idEntity::Restore
================
*/
void idEntity::Restore( idRestoreGame* savefile )
{
	int			i, j;
	int			num;
	idStr		funcname;

	savefile->ReadInt( entityNumber );
	savefile->ReadInt( entityDefNumber );

	// spawnNode and activeNode are restored by gameLocal
	savefile->ReadDict( &spawnArgs );
	savefile->ReadString( name );
	SetName( name );

	scriptObject.Restore( savefile );

	savefile->ReadInt( thinkFlags );
	savefile->ReadInt( dormantStart );
	//puncho start - P2b.2.5b: the dormancy slice (Entity.h), which no save holds: read from spawnArgs and clamped, as Spawn
	ENTITY_DORMANCY_SCHEMA( SCHEMA_SPAWN, ( *this ) )
	dormantRadius = Max( 0.0f, dormantRadius );
	dormantHysteresis = Max( 0.0f, dormantHysteresis );
	dormantEngagedScale = Max( 0.0f, dormantEngagedScale );
	//puncho end
	dormantWakeDeferredAt = 0;
	dormantWakeRequested = false;
	//puncho start - dormancy (P2 review)
	if( savefile->GetBuildNumber() >= SAVE_VERSION_DORMANT_WAKE )
	{
		savefile->ReadBool( dormantWakeRequested );
		savefile->ReadInt( dormantWakeDeferredAt );
	}
	//puncho end
	savefile->ReadBool( cinematic );

	savefile->ReadObject( reinterpret_cast<idClass*&>( cameraTarget ) );

	savefile->ReadInt( health );

	targets.Clear();
	savefile->ReadInt( num );
	targets.SetNum( num );
	for( i = 0; i < num; i++ )
	{
		targets[ i ].Restore( savefile );
	}

	savefile->Read( &fl, sizeof( fl ) );
	LittleBitField( &fl, sizeof( fl ) );

	savefile->ReadInt( timeGroup );
	savefile->ReadBool( noGrab );
	savefile->ReadRenderEntity( xrayEntity );
	savefile->ReadRenderHandle( xrayEntityHandle, "idEntity::xrayEntityHandle" );	//puncho - saves (P1-m10b)
	if( xrayEntityHandle != -1 )
	{
		xrayEntityHandle =  gameRenderWorld->AddEntityDef( &xrayEntity );
	}
	savefile->ReadSkin( xraySkin );

	savefile->ReadRenderEntity( renderEntity );
	const float distanceScale = gameLocal.world != NULL ? gameLocal.world->spawnArgs.GetFloat( "maxVisDistScale", "1" ) : 1.0f;
	const float pixelScale = gameLocal.world != NULL ? gameLocal.world->spawnArgs.GetFloat( "minVisPixelsScale", "1" ) : 1.0f;
	renderEntity.maxVisDist = Max( 0.0f, spawnArgs.GetFloat( "maxVisDist", "0" ) * distanceScale );
	renderEntity.minVisPixels = Max( 0.0f, spawnArgs.GetFloat( "minVisPixels", "0" ) * pixelScale );
	renderEntity.cullShadow = spawnArgs.GetBool( "cullShadow", "0" ) ? 1 : 0;
	renderEntity.lodScale = spawnArgs.GetFloat( "lodScale", "1" );

	savefile->ReadRenderHandle( modelDefHandle, "idEntity::modelDefHandle" );	//puncho - saves (P1-m10b)
	savefile->ReadRefSound( refSound );
#if defined( USE_SOUND_MIXER )
	//puncho start - DL3r (R-DL-5): an untagged save holds no raw, so the old owner's s_energy epair is its speaker's again
	// (as ParseSpawnArgsToRefSound reads it), once the refSound is rebound. The emitter takes it as the entity's own
	// update would; UpdateEmitter re-resolves its channels only on a changed raw, so only the inheritors move
	if( !savefile->TaggedRecords() )
	{
		refSound.parms.energy = spawnArgs.GetFloat( "s_energy" );
		if( refSound.referenceSound != NULL && refSound.parms.energy != 0.0f )
		{
			refSound.referenceSound->UpdateEmitter( refSound.origin, refSound.listenerId, &refSound.parms );
		}
	}
	//puncho end
#endif

	ENTITY_BIND_SCHEMA( SCHEMA_RESTORE, ( *this ) )	//puncho - schema (P1-A1a)

	savefile->ReadStaticObject( defaultPhysicsObj );
	RestorePhysics( &defaultPhysicsObj );

	// Option 1: re-derive modelScale from spawnArgs (zero savegame format change).
	// Legacy pre-Option-1 axis/CM migration runs in PostRestoreMigrateLegacyScale() after all objects finish Restore().
	{
		idMat3 unusedAxis;
		ParseSpawnTransform( spawnArgs, unusedAxis, modelScale, name.c_str() );
	}

	savefile->ReadInt( numPVSAreas );
	for( i = 0; i < MAX_PVS_AREAS; i++ )
	{
		savefile->ReadInt( PVSAreas[ i ] );
	}

	bool readsignals;
	savefile->ReadBool( readsignals );
	if( readsignals )
	{
		signals = new( TAG_ENTITY ) signalList_t;
		for( i = 0; i < NUM_SIGNALS; i++ )
		{
			savefile->ReadInt( num );
			signals->signal[ i ].SetNum( num );
			for( j = 0; j < num; j++ )
			{
				savefile->ReadInt( signals->signal[ i ][ j ].threadnum );
				savefile->ReadString( funcname );
				signals->signal[ i ][ j ].function = gameLocal.program.FindFunction( funcname );
				if( !signals->signal[ i ][ j ].function )
				{
					savefile->Error( "Function '%s' not found", funcname.c_str() );
				}
			}
		}
	}

	savefile->ReadInt( mpGUIState );

	//puncho start - P2b.1.3: the world identity; an older save held it in spawnArgs, restored above
	ENTITY_WORLD_SCHEMA( SCHEMA_RESTORE, ( *this ) )
	if( savefile->GetBuildNumber() < BUILD_NUMBER_SAVE_VERSION_RECORD_IDENTITY )
	{
		RestoreLegacyWorldKeys();
	}
	//puncho end

	// restore must retrieve modelDefHandle from the renderer
	if( modelDefHandle != -1 )
	{
		modelDefHandle = gameRenderWorld->AddEntityDef( &renderEntity );
	}
}

/*
================
idEntity::GetEntityDefName
================
*/
const char* idEntity::GetEntityDefName() const
{
	if( entityDefNumber < 0 )
	{
		return "*unknown*";
	}
	return declManager->DeclByIndex( DECL_ENTITYDEF, entityDefNumber, false )->GetName();
}

/*
================
idEntity::SetName
================
*/
void idEntity::SetName( const char* newname )
{
	if( name.Length() )
	{
		gameLocal.RemoveEntityFromHash( name.c_str(), this );
		gameLocal.program.SetEntity( name, NULL );
	}

	name = newname;
	if( name.Length() )
	{
		if( ( name == "NULL" ) || ( name == "null_entity" ) )
		{
			gameLocal.Error( "Cannot name entity '%s'.  '%s' is reserved for script.", name.c_str(), name.c_str() );
		}
		gameLocal.AddEntityToHash( name.c_str(), this );
		gameLocal.program.SetEntity( name, this );
	}
}

/*
================
idEntity::GetName
================
*/
const char* idEntity::GetName() const
{
	return name.c_str();
}


/***********************************************************************

	Thinking

***********************************************************************/

/*
================
idEntity::Think
================
*/
void idEntity::Think()
{
	RunPhysics();
	Present();
}

/*
================
idEntity::DormantRadiusScale
================
*/
float idEntity::DormantRadiusScale() const
{
	return 1.0f;
}

void idEntity::DormantCatchUp( int elapsedMs )
{
}

//puncho start - P2b.1.10d: DoDormantTests in its parts, which run the tests in the order the one function did: never
// dormant; then, in a player's connected area with the authored distance tier on, the tier; else the area tests (closed
// off from every player, or the PVS wake). Each part draws g_showDormancy's bounds where the one function did. Under
// g_dormantDistanceFirst (P2b.2.2b-ii) the tier runs first, connected or not, by the def's or the world radius
/*
================
idEntity::DoDormantTests

Monsters and other expensive entities that are completely closed
off from the player can skip all of their work
================
*/
bool idEntity::DoDormantTests()
{
	gameLocal.aiStats.dormTests++;

	if( fl.neverDormant )
	{
		return false;
	}

	//puncho start - P2b.2.2b-ii (plans/map-graph/math-2b/S2b-2/core/Dormancy.cpp DormancyEvaluate): distance first, on
	// every map. The radius is the def's when positive (a NaN takes the world's too), else the world radius LoadMap
	// read; the tier runs whether or not the area is connected, so a monster behind a closed door inside the radius
	// stays awake and one past it sleeps in a connected area. g_dormantDistance 0 or a radius of 0 keeps the area test
	if( g_dormantDistanceFirst.GetBool() )
	{
		const float radius = ( dormantRadius > 0.0f ) ? dormantRadius : gameLocal.dormantWorldRadius;
		if( g_dormantDistance.GetBool() && radius > 0.0f )
		{
			return DormantDistanceTier( radius );
		}
		return DormantAreaTest( gameLocal.InPlayerConnectedArea( this ) );
	}
	//puncho end

	const bool connected = gameLocal.InPlayerConnectedArea( this );
	if( connected && g_dormantDistance.GetBool() && dormantRadius > 0.0f )
	{
		return DormantDistanceTier( dormantRadius );
	}
	return DormantAreaTest( connected );
}

/*
================
idEntity::DormantAreaTest

The stock tests. Closed off from every player's connected areas, dormant once DELAY_DORMANT_TIME has passed; in a
connected area, a never-woken entity stays dormant out of every player's PVS, and a woken one wakes for good.
================
*/
bool idEntity::DormantAreaTest( bool connected )
{
	// if the monster area is not topologically connected to a player
	if( !connected )
	{
		gameLocal.aiStats.dormClosedOff++;
		dormantWakeDeferredAt = 0;
		if( g_showDormancy.GetInteger() > 0 )
		{
			DormantDebugDraw( colorYellow, -1.0f, 0.0f );
		}
		if( dormantStart == 0 )
		{
			dormantStart = gameLocal.time;
		}
		if( gameLocal.time - dormantStart < DELAY_DORMANT_TIME )
		{
			// just got closed off, don't go dormant yet
			return false;
		}
		return true;
	}

	// the monster area is topologically connected to a player, but if
	// the monster hasn't been woken up before, do the more precise PVS check
	if( !fl.hasAwakened )
	{
		if( !gameLocal.InPlayerPVS( this ) )
		{
			return true;		// stay dormant
		}
	}

	// The legacy path also consumes a completed wake. Do not retain a
	// request or budget timestamp if distance dormancy is enabled later.
	dormantStart = 0;
	dormantWakeRequested = false;
	dormantWakeDeferredAt = 0;
	fl.hasAwakened = true;		// only go dormant when area closed off now, not just out of PVS
	return false;
}

/*
================
idEntity::DormantDistanceTier

The distance tier (g_dormantDistance): the distance to the nearest dormancy source against the scaled radius, with
hysteresis on the way out, a wake budget per tic and the deferred and forced wakes. effectiveRadius is the authored
dormant_radius in a player's connected area, or under g_dormantDistanceFirst the def's or the world's anywhere.
================
*/
bool idEntity::DormantDistanceTier( float effectiveRadius )
{
	//puncho - P2b.2.2b-ii: the unseen test made once, here, so a never-woken sleeper out of every player's PVS returns before
	// the scale, the origin and the distance, for both callers (the 0 path's authored tier and distance first). Ahead of its
	// unseen return the full path only counts a violation, which needs hasAwakened or a deferral, draws, which needs
	// g_showDormancy, and resets dormantWakeDeferredAt, already 0. InPlayerPVS runs on exactly the rows it ran on below
	const bool unseen = !fl.hasAwakened && !dormantWakeRequested && !gameLocal.InPlayerPVS( this );
	if( unseen && dormantWakeDeferredAt == 0 && g_showDormancy.GetInteger() <= 0 )
	{
		gameLocal.aiStats.dormUnseen++;
		return true;
	}
	const float scale = Max( 0.0f, g_dormantRadiusScale.GetFloat() ) * DormantRadiusScale();
	const float radius = effectiveRadius * scale;
	const float outerRadius = radius + dormantHysteresis * scale;
	float distanceSqr = idMath::INFINITUM;
	for( int i = 0; i < gameLocal.numDormantSources; i++ )
	{
		distanceSqr = Min( distanceSqr, ( GetPhysics()->GetOrigin() - gameLocal.dormantSources[i] ).LengthSqr() );
	}
	const float distance = idMath::Sqrt( distanceSqr );
	const int ticMs = Max( 1, gameLocal.time - gameLocal.previousTime );
	if( ( fl.hasAwakened && !fl.isDormant && distance > outerRadius && dormantStart > 0 &&
		gameLocal.time - dormantStart > DELAY_DORMANT_TIME + ticMs ) ||
		( fl.isDormant && distance < radius && dormantWakeDeferredAt > 0 &&
		gameLocal.time - dormantWakeDeferredAt > 250 + ticMs ) )
	{
		gameLocal.aiStats.dormViolations++;
	}

	if( g_showDormancy.GetInteger() > 0 )
	{
		DormantDebugDraw( dormantWakeDeferredAt != 0 ? colorRed : ( distance >= radius ? colorBlue : colorGreen ), distance, radius );
	}
	if( fl.hasAwakened && !fl.isDormant )
	{
		dormantWakeRequested = false;
		if( distance > outerRadius )
		{
			if( dormantStart == 0 )
			{
				dormantStart = gameLocal.time;
			}
			if( gameLocal.time - dormantStart >= DELAY_DORMANT_TIME )
			{
				gameLocal.aiStats.dormFar++;
				return true;
			}
		}
		else
		{
			dormantStart = 0;
		}
		if( g_dormantStats.GetBool() )
		{
			if( distance < 2048.0f )
			{
				gameLocal.aiStats.awakeNear2k++;
			}
			else if( distance < 4096.0f )
			{
				gameLocal.aiStats.awakeNear4k++;
			}
			else if( distance < 8192.0f )
			{
				gameLocal.aiStats.awakeNear8k++;
			}
			else
			{
				gameLocal.aiStats.awakeFar++;
			}
		}
		return false;
	}
	if( !dormantWakeRequested )
	{
		if( unseen )	//puncho - P2b.2.2b-ii: was !fl.hasAwakened && !gameLocal.InPlayerPVS( this ), the same rows (above)
		{
			gameLocal.aiStats.dormUnseen++;
			dormantWakeDeferredAt = 0;
			return true;
		}
		if( distance >= radius )
		{
			gameLocal.aiStats.dormFar++;
			dormantWakeDeferredAt = 0;
			return true;
		}
	}
	const bool forced = dormantWakeRequested || distance < g_dormantWakeUrgent.GetFloat() ||
		( dormantWakeDeferredAt != 0 && gameLocal.time - dormantWakeDeferredAt >= Max( 0, g_dormantWakeMaxDelay.GetInteger() ) );
	if( !forced && g_dormantWakeBudget.GetInteger() > 0 && gameLocal.dormantWakesRemaining == 0 )
	{
		if( dormantWakeDeferredAt == 0 )
		{
			dormantWakeDeferredAt = Max( 1, gameLocal.time );
		}
		gameLocal.aiStats.dormDeferred++;
		return true;
	}
	if( forced )
	{
		gameLocal.aiStats.dormForced++;
	}
	else if( gameLocal.dormantWakesRemaining > 0 )
	{
		gameLocal.dormantWakesRemaining--;
	}
	dormantStart = 0;
	dormantWakeDeferredAt = 0;
	dormantWakeRequested = false;
	fl.hasAwakened = true;
	return false;
}

/*
================
idEntity::DormantDebugDraw

g_showDormancy: the bounds in the test's colour, and at 2 the distance tier's distance and radius (a distance below 0,
the closed-off test's, has no label).
================
*/
void idEntity::DormantDebugDraw( const idVec4& color, float distance, float radius ) const
{
	gameRenderWorld->DebugBounds( color, GetPhysics()->GetAbsBounds() );
	if( distance >= 0.0f && g_showDormancy.GetInteger() > 1 )
	{
		gameRenderWorld->DrawText( va( "%.0f / %.0f", distance, radius ), GetPhysics()->GetOrigin(), 0.2f, color, mat3_identity );
	}
}
//puncho end

//puncho start - P2b.0.3 (plans/map-graph/stages/S2b-0-gates-measurements.md §6): the timed twins of CheckDormant,
// UpdatePVSAreas() and Present, entered only inside a level-1 TIME_GROUP1 walk (gameLocal.passTag == PASS_TAG_WALK).
// CheckDormantTimed and UpdatePVSAreasTimed call the untimed site through its own entry with their bit set here, so
// that body stays the parent's and a site nested in it (UpdatePVSAreas() from CheckDormant's area tests) is still
// timed. Each clock pair a twin makes is counted in nNestedClock: the thinks holding them are netted by it.
static int passTwinBusy = 0;
static const int PASS_TWIN_DORMANT = 1;
static const int PASS_TWIN_PVSAREAS = 2;

/*
================
idEntity::CheckDormantTimed

  CheckDormant timed whole, split by its result (DormantBegin, DormantEnd and the catch-up included).
================
*/
bool idEntity::CheckDormantTimed()
{
	passTwinBusy |= PASS_TWIN_DORMANT;
	const double start = Sys_GetClockTicks();
	const bool dormant = CheckDormant();
	const double ticks = Sys_GetClockTicks() - start;
	passTwinBusy &= ~PASS_TWIN_DORMANT;

	passTicStats_t& ps = gameLocal.passStats;
	ps.nNestedClock++;
	if( dormant )
	{
		ps.tDormantAsleep += ticks;
		ps.nDormantAsleep++;
	}
	else
	{
		ps.tDormantAwake += ticks;
		ps.nDormantAwake++;
	}
	return dormant;
}

/*
================
idEntity::UpdatePVSAreasTimed
================
*/
void idEntity::UpdatePVSAreasTimed()
{
	passTwinBusy |= PASS_TWIN_PVSAREAS;
	const double start = Sys_GetClockTicks();
	UpdatePVSAreas();
	const double ticks = Sys_GetClockTicks() - start;
	passTwinBusy &= ~PASS_TWIN_PVSAREAS;

	passTicStats_t& ps = gameLocal.passStats;
	ps.tPVSAreas += ticks;
	ps.nPVSAreas++;
	ps.nNestedClock++;
}

/*
================
idEntity::PresentTimed

  Present's body past its TH_UPDATEVISUALS test, timed, with the AddEntityDef / UpdateEntityDef call timed apart and
  apart again for an entity whose render origin is beyond maxVisDist of every player origin (dormantSources are
  physics origins, not vieworg). A copy, not a call: the renderer call needs its own bracket inside. Keep it Present's.
================
*/
void idEntity::PresentTimed()
{
	passTicStats_t& ps = gameLocal.passStats;
	const double start = Sys_GetClockTicks();
	BecomeInactive( TH_UPDATEVISUALS );

	// camera target for remote render views
	if( cameraTarget && gameLocal.InPlayerPVS( this ) )
	{
		renderEntity.remoteRenderView = cameraTarget->GetRenderView();
	}

	// if set to invisible, skip
	if( !renderEntity.hModel || IsHidden() )
	{
		ps.tPresent += Sys_GetClockTicks() - start;
		ps.nPresent++;
		ps.nNestedClock++;
		return;
	}

	// WP-F1 / WP-AD2 B2.3: keep animator poseVersionPtr and poseSortKey synced before submission
	{
		idAnimator* animator = GetAnimator();
		if( animator != NULL && animator->ModelHandle() != NULL )
		{
			if( renderEntity.callback != NULL )
			{
				renderEntity.poseVersionPtr = animator->PoseVersionPtr();
				renderEntity.poseVersion = 0;
				renderEntity.poseSortKey = animator->GetPoseSortKey();
			}
			else if( renderEntity.poseVersionPtr == NULL && renderEntity.poseVersion == 0 && renderEntity.joints != NULL )
			{
				renderEntity.poseVersionPtr = animator->PoseVersionPtr();
				renderEntity.poseSortKey = 0;
			}
		}
	}

	// add to refresh list
	const double defStart = Sys_GetClockTicks();
	if( modelDefHandle == -1 )
	{
		modelDefHandle = gameRenderWorld->AddEntityDef( &renderEntity );
	}
	else
	{
		gameRenderWorld->UpdateEntityDef( modelDefHandle, &renderEntity );
	}
	const double now = Sys_GetClockTicks();

	ps.tPresent += now - start;
	ps.nPresent++;
	ps.tPresentDef += now - defStart;
	ps.nPresentDef++;
	ps.nNestedClock += 2;
	const float maxVisDist = renderEntity.maxVisDist;
	if( maxVisDist > 0.0f )
	{
		bool beyond = true;
		for( int i = 0; i < gameLocal.numDormantSources; i++ )
		{
			if( ( renderEntity.origin - gameLocal.dormantSources[ i ] ).LengthSqr() <= maxVisDist * maxVisDist )
			{
				beyond = false;
				break;
			}
		}
		if( beyond )
		{
			ps.tPresentFar += now - defStart;
			ps.nPresentFar++;
		}
	}
}
//puncho end

/*
================
idEntity::CheckDormant

Monsters and other expensive entities that are completely closed
off from the player can skip all of their work
================
*/
bool idEntity::CheckDormant()
{
	//puncho start - P2b.0.3: inside a level-1 timed walk the out-of-line twin times it; otherwise this one test
	if( gameLocal.passTag == PASS_TAG_WALK && ( passTwinBusy & PASS_TWIN_DORMANT ) == 0 )
	{
		return CheckDormantTimed();
	}
	//puncho end

	//puncho start - P2b.2.2b-i: with the lift latched, a test from a row without HOT_DORMANCY is one RunEntityThink did
	// not lift: its class opens its Think with CheckDormant but is missing from idEntityHot::ClassBits
	if( gameLocal.entityHot.dormancyOn && ( gameLocal.entityHot.think[ entityNumber ].bits & HOT_DORMANCY ) == 0 )
	{
		gameLocal.entityHot.dormancyUnlifted++;
	}
	//puncho end

	bool dormant;

	const int sleepStart = dormantStart;
	const bool catchUp = fl.hasAwakened && fl.isDormant && !dormantWakeRequested && sleepStart > 0;
	dormant = DoDormantTests();
	gameLocal.aiStats.dormAsleep += dormant;
	if( dormant && !fl.isDormant )
	{
		fl.isDormant = true;
		gameLocal.aiStats.dormSleeps++;
		DormantBegin();
	}
	else if( !dormant && fl.isDormant )
	{
		fl.isDormant = false;
		gameLocal.aiStats.dormWakes++;
		DormantEnd();
		const int elapsed = gameLocal.time - sleepStart - DELAY_DORMANT_TIME;
		if( catchUp && g_dormantCatchUp.GetBool() && elapsed >= g_dormantCatchUpMinMs.GetInteger() )
		{
			DormantCatchUp( elapsed );
		}
	}

	return dormant;
}

/*
================
idEntity::DormantBegin

called when entity becomes dormant
================
*/
void idEntity::DormantBegin()
{
}

/*
================
idEntity::DormantEnd

called when entity wakes from being dormant
================
*/
void idEntity::DormantEnd()
{
}

/*
================
idEntity::IsActive
================
*/
bool idEntity::IsActive() const
{
	return activeNode.InList();
}

/*
================
idEntity::BecomeActive
================
*/
void idEntity::BecomeActive( int flags )
{
	if( ( flags & TH_PHYSICS ) )
	{
		// enable the team master if this entity is part of a physics team
		if( teamMaster && teamMaster != this )
		{
			teamMaster->BecomeActive( TH_PHYSICS );
		}
		else if( !( thinkFlags & TH_PHYSICS ) )
		{
			// if this is a pusher
			if( physics->IsType( idPhysics_Parametric::Type ) || physics->IsType( idPhysics_Actor::Type ) )
			{
				gameLocal.sortPushers = true;
			}
		}
	}

	int oldFlags = thinkFlags;
	//puncho - P2b.2.1a: the test reads a local: the setter's byte store to the column may alias the member, so a test of
	// thinkFlags after it would load the member again
	const int newFlags = thinkFlags | flags;
	SetThinkFlags( newFlags );
	if( newFlags )
	{
		if( !IsActive() )
		{
			activeNode.AddToEnd( gameLocal.activeEntities );
			//puncho - P2b.2.1a: appended in the list's order, so a walk over the mirror meets it as the list walk would
			if( gameLocal.entityHot.activeMaintained )
			{
				gameLocal.entityHot.ActiveAppend( entityNumber );
			}
		}
		else if( !oldFlags )
		{
			// we became inactive this frame, so we have to decrease the count of entities to deactivate
			gameLocal.numEntitiesToDeactivate--;
		}
	}
}

/*
================
idEntity::BecomeInactive
================
*/
void idEntity::BecomeInactive( int flags )
{
	if( ( flags & TH_PHYSICS ) )
	{
		// may only disable physics on a team master if no team members are running physics or bound to a joints
		if( teamMaster == this )
		{
			for( idEntity* ent = teamMaster->teamChain; ent; ent = ent->teamChain )
			{
				if( ( ent->thinkFlags & TH_PHYSICS ) || ( ( ent->bindMaster == this ) && ( ent->bindJoint != INVALID_JOINT ) ) )
				{
					flags &= ~TH_PHYSICS;
					break;
				}
			}
		}
	}

	if( thinkFlags )
	{
		//puncho - P2b.2.1a: as BecomeActive
		const int newFlags = thinkFlags & ~flags;
		SetThinkFlags( newFlags );
		if( !newFlags && IsActive() )
		{
			gameLocal.numEntitiesToDeactivate++;
		}
	}

	if( ( flags & TH_PHYSICS ) )
	{
		// if this entity has a team master
		if( teamMaster && teamMaster != this )
		{
			// if the team master is at rest
			if( teamMaster->IsAtRest() )
			{
				teamMaster->BecomeInactive( TH_PHYSICS );
			}
		}
		// Becoming inactive automagically turns on motion blur again
		renderEntity.skipMotionBlur = false;
		BecomeActive( TH_UPDATEVISUALS );
	}
}

/***********************************************************************

	Visuals

***********************************************************************/

/*
================
idEntity::SetShaderParm
================
*/
void idEntity::SetShaderParm( int parmnum, float value )
{
	if( ( parmnum < 0 ) || ( parmnum >= MAX_ENTITY_SHADER_PARMS ) )
	{
		gameLocal.Warning( "shader parm index (%d) out of range", parmnum );
		return;
	}

	renderEntity.shaderParms[ parmnum ] = value;
	UpdateVisuals();
}

/*
================
idEntity::SetColor
================
*/
void idEntity::SetColor( float red, float green, float blue )
{
	renderEntity.shaderParms[ SHADERPARM_RED ]		= red;
	renderEntity.shaderParms[ SHADERPARM_GREEN ]	= green;
	renderEntity.shaderParms[ SHADERPARM_BLUE ]		= blue;
	UpdateVisuals();
}

/*
================
idEntity::SetColor
================
*/
void idEntity::SetColor( const idVec3& color )
{
	SetColor( color[ 0 ], color[ 1 ], color[ 2 ] );
	UpdateVisuals();
}

/*
================
idEntity::GetColor
================
*/
void idEntity::GetColor( idVec3& out ) const
{
	out[ 0 ] = renderEntity.shaderParms[ SHADERPARM_RED ];
	out[ 1 ] = renderEntity.shaderParms[ SHADERPARM_GREEN ];
	out[ 2 ] = renderEntity.shaderParms[ SHADERPARM_BLUE ];
}

/*
================
idEntity::SetColor
================
*/
void idEntity::SetColor( const idVec4& color )
{
	renderEntity.shaderParms[ SHADERPARM_RED ]		= color[ 0 ];
	renderEntity.shaderParms[ SHADERPARM_GREEN ]	= color[ 1 ];
	renderEntity.shaderParms[ SHADERPARM_BLUE ]		= color[ 2 ];
	renderEntity.shaderParms[ SHADERPARM_ALPHA ]	= color[ 3 ];
	UpdateVisuals();
}

/*
================
idEntity::GetColor
================
*/
void idEntity::GetColor( idVec4& out ) const
{
	out[ 0 ] = renderEntity.shaderParms[ SHADERPARM_RED ];
	out[ 1 ] = renderEntity.shaderParms[ SHADERPARM_GREEN ];
	out[ 2 ] = renderEntity.shaderParms[ SHADERPARM_BLUE ];
	out[ 3 ] = renderEntity.shaderParms[ SHADERPARM_ALPHA ];
}

/*
================
idEntity::UpdateAnimationControllers
================
*/
bool idEntity::UpdateAnimationControllers()
{
	// any ragdoll and IK animation controllers should be updated here
	return false;
}

/*
================
idEntity::SetModel
================
*/
void idEntity::SetModel( const char* modelname )
{
	assert( modelname );

	FreeModelDef();

	renderEntity.hModel = renderModelManager->FindModel( modelname );

	if( renderEntity.hModel )
	{
		renderEntity.hModel->Reset();

		// FindModel silently makes a default cube for an extensionless name it can't find,
		// which for a brush entity means dmap wrote no .proc model for it
		if( renderEntity.hModel->IsDefaultModel() )
		{
			idStr extension;
			idStr( modelname ).ExtractFileExtension( extension );
			if( extension.Length() == 0 )
			{
				gameLocal.Warning( "entity '%s': inline model '%s' not in the .proc; dmap dropped its brushes?", name.c_str(), modelname );
			}
		}
	}

	renderEntity.callback = NULL;
	renderEntity.numJoints = 0;
	renderEntity.joints = NULL;
	renderEntity.poseSortKey = 0;
	renderEntity.poseVersionPtr = NULL;
	renderEntity.poseVersion = 0;
	if( renderEntity.hModel )
	{
		renderEntity.bounds = renderEntity.hModel->Bounds( &renderEntity );
	}
	else
	{
		renderEntity.bounds.Zero();
	}

	UpdateVisuals();
}

/*
================
idEntity::SetSkin
================
*/
void idEntity::SetSkin( const idDeclSkin* skin )
{
	renderEntity.customSkin = skin;
	UpdateVisuals();
}

/*
================
idEntity::GetSkin
================
*/
const idDeclSkin* idEntity::GetSkin() const
{
	return renderEntity.customSkin;
}

/*
================
idEntity::FreeModelDef
================
*/
void idEntity::FreeModelDef()
{
	if( modelDefHandle != -1 )
	{
		gameRenderWorld->FreeEntityDef( modelDefHandle );
		modelDefHandle = -1;
	}
}

/*
================
idEntity::FreeLightDef
================
*/
void idEntity::FreeLightDef()
{
}

/*
================
idEntity::IsHidden
================
*/
bool idEntity::IsHidden() const
{
	return fl.hidden;
}

/*
================
idEntity::Hide
================
*/
void idEntity::Hide()
{
	if( !IsHidden() )
	{
		fl.hidden = true;
		FreeModelDef();
		UpdateVisuals();
	}
}

/*
================
idEntity::Show
================
*/
void idEntity::Show()
{
	if( IsHidden() )
	{
		fl.hidden = false;
		UpdateVisuals();
	}
}

/*
================
idEntity::HasModelScale
================
*/
bool idEntity::HasModelScale() const
{
	return !idCollisionModelManager::IsUnitModelScale( modelScale );
}

/*
================
idEntity::ScaledCollisionModelName
================
*/
idStr idEntity::ScaledCollisionModelName( const char* modelName ) const
{
	if( modelName == NULL || modelName[0] == '\0' || !HasModelScale() )
	{
		return idStr( modelName != NULL ? modelName : "" );
	}
	idStr outName;
	if( idCollisionModelManager::FormatScaledModelName( modelName, modelScale, outName ) )
	{
		return outName;
	}
	return idStr( modelName );
}

/*
================
idEntity::GetUnscaledVisualAxis
================
*/
idMat3 idEntity::GetUnscaledVisualAxis() const
{
	idMat3 axis = renderEntity.axis;
	if( HasModelScale() )
	{
		axis[0] /= modelScale.x;
		axis[1] /= modelScale.y;
		axis[2] /= modelScale.z;
		axis.OrthoNormalizeSelf();
	}
	return axis;
}

/*
================
idEntity::PostRestoreMigrateLegacyScale

Runs after all objects complete CallRestore_r (before UpdateVisuals/Present) to safely
migrate pre-Option-1 savegames without restore-order races or S^2 visual double-scaling.
================
*/
void idEntity::PostRestoreMigrateLegacyScale()
{
	if( !HasModelScale() || physics == NULL )
	{
		return;
	}

	idMat3 spawnAxis;
	idVec3 unusedScale;
	ParseSpawnTransform( spawnArgs, spawnAxis, unusedScale, name.c_str() );

	if( physics == &defaultPhysicsObj )
	{
		idStr scaledName;
		idClipModel* cm = defaultPhysicsObj.GetClipModel();
		if( cm != NULL && cm != gameLocal.clip.DefaultClipModel() && !cm->IsTraceModel() && !cm->IsRenderModel() && cm->Handle() >= 0 )
		{
			const char* cmName = collisionModelManager->GetModelName( cm->Handle() );
			if( cmName != NULL && cmName[0] != '\0' && strstr( cmName, "?scale=" ) == NULL )
			{
				scaledName = ScaledCollisionModelName( cmName );
			}
		}
		defaultPhysicsObj.MigrateLegacyScaledAxes( modelScale, spawnAxis, scaledName.c_str() );
	}
	else
	{
		// Subclasses with dedicated physicsObj (idMover/idMoveable/idSecurityCamera/etc.) restored
		// from a pre-Option-1 save already carry scale in physics->GetAxis(). Prevent S^2 double-scaling.
		const idMat3& physAxis = physics->GetAxis();
		for( int k = 0; k < 3; k++ )
		{
			if( !std::isfinite( physAxis[k].x ) || !std::isfinite( physAxis[k].y ) || !std::isfinite( physAxis[k].z ) ||
				idMath::Fabs( physAxis[k].LengthSqr() - 1.0f ) > 1e-3f )
			{
				modelScale.Set( 1.0f, 1.0f, 1.0f );
				break;
			}
		}
	}
}

/*
================
idEntity::ParseSpawnTransform

Canonical extraction of orthonormal physics axis and positive model-local scale
matching ParseSpawnArgsToRenderEntity, dmap (usurface/tritjunction/acoustic_mesh), and AAS:
  - "rotation" takes precedence over "angles"/"angle"/"modelscale"/"modelscale_vec".
  - Orthogonal right-handed scaled "rotation" factors into scaleMat * rotMat.
  - Sheared/mirrored/singular "rotation" warns and keeps legacy transform safely.
  - Otherwise "angles" (else "angle") sets rotMat and "modelscale_vec" (else "modelscale") sets modelScale.
================
*/
void idEntity::ParseSpawnTransform( const idDict& args, idMat3& outPhysAxis, idVec3& outModelScale, const char* entityName, bool warnOnInvalid )
{
	outPhysAxis.Identity();
	outModelScale.Set( 1.0f, 1.0f, 1.0f );

	idMat3 rot;
	if( args.GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", rot ) )
	{
		float s[3];
		bool allFinite = true;
		bool positiveScale = true;
		for( int k = 0; k < 3; k++ )
		{
			if( !std::isfinite( rot[k].x ) || !std::isfinite( rot[k].y ) || !std::isfinite( rot[k].z ) )
			{
				allFinite = false;
				positiveScale = false;
				break;
			}
			s[k] = rot[k].Length();
			if( !std::isfinite( s[k] ) || s[k] <= idCollisionModelManager::CM_SCALE_MIN || s[k] > idCollisionModelManager::CM_SCALE_MAX )
			{
				positiveScale = false;
			}
		}

		if( allFinite && positiveScale )
		{
			idMat3 u;
			u[0] = rot[0] / s[0];
			u[1] = rot[1] / s[1];
			u[2] = rot[2] / s[2];
			const bool orthogonal =
				idMath::Fabs( u[0] * u[1] ) <= 1e-3f &&
				idMath::Fabs( u[0] * u[2] ) <= 1e-3f &&
				idMath::Fabs( u[1] * u[2] ) <= 1e-3f;
			const float det = u.Determinant();
			if( orthogonal && det > 0.99f )
			{
				const idVec3 scaleVec( s[0], s[1], s[2] );
				if( !idCollisionModelManager::IsUnitModelScale( scaleVec ) )
				{
					outModelScale = scaleVec;
					outPhysAxis = u;
					outPhysAxis.OrthoNormalizeSelf();
				}
				else
				{
					outPhysAxis = rot;
					const bool needsOrtho =
						idMath::Fabs( rot[0].LengthSqr() - 1.0f ) > 1e-4f ||
						idMath::Fabs( rot[1].LengthSqr() - 1.0f ) > 1e-4f ||
						idMath::Fabs( rot[2].LengthSqr() - 1.0f ) > 1e-4f ||
						idMath::Fabs( rot[0] * rot[1] ) > 1e-4f ||
						idMath::Fabs( rot[0] * rot[2] ) > 1e-4f ||
						idMath::Fabs( rot[1] * rot[2] ) > 1e-4f;
					if( needsOrtho )
					{
						outPhysAxis.OrthoNormalizeSelf();
					}
				}
				return;
			}
		}

		if( warnOnInvalid )
		{
			common->Warning( "Entity '%s': non-orthogonal or mirrored 'rotation' matrix cannot be factored into positive scale; falling back to legacy transform",
							 ( entityName != NULL && entityName[0] != '\0' ) ? entityName : "<unknown>" );
		}
		// Never propagate NaN/Inf or singular/zero matrices into physics or clip sectors
		if( allFinite && idMath::Fabs( rot.Determinant() ) > 1e-6f )
		{
			outPhysAxis = rot;
		}
		else
		{
			outPhysAxis.Identity();
		}
		return;
	}

	idAngles angles;
	if( args.GetAngles( "angles", "0 0 0", angles ) )
	{
		if( angles.pitch != 0.0f || angles.yaw != 0.0f || angles.roll != 0.0f )
		{
			outPhysAxis = angles.ToMat3();
		}
	}
	else
	{
		const float angle = args.GetFloat( "angle" );
		if( angle != 0.0f )
		{
			outPhysAxis = idAngles( 0.0f, angle, 0.0f ).ToMat3();
		}
	}

	idVec3 scaleVec;
	if( args.GetVector( "modelscale_vec", "1 1 1", scaleVec ) )
	{
		if( idCollisionModelManager::IsValidModelScale( scaleVec ) && !idCollisionModelManager::IsUnitModelScale( scaleVec ) )
		{
			outModelScale = scaleVec;
		}
	}
	else
	{
		const float scale = args.GetFloat( "modelscale", 1.0f );
		const idVec3 uniformScale( scale, scale, scale );
		if( idCollisionModelManager::IsValidModelScale( uniformScale ) && !idCollisionModelManager::IsUnitModelScale( uniformScale ) )
		{
			outModelScale = uniformScale;
		}
	}
}

/*
================
idEntity::UpdateModelTransform
================
*/
void idEntity::UpdateModelTransform()
{
	idVec3 origin;
	idMat3 axis;

	if( GetPhysicsToVisualTransform( origin, axis ) )
	{
		renderEntity.axis = axis * GetPhysics()->GetAxis();
		// Active idAF ragdolls write 1x world body poses directly into joints in idAF::UpdateAnimation;
		// keep renderEntity.axis unscaled while idPhysics_AF or idPhysics_SJRagdoll drives the entity so root & limbs stay aligned.
		if( HasModelScale() && !GetPhysics()->IsType( idPhysics_AF::Type ) && !GetPhysics()->IsType( idPhysics_SJRagdoll::Type ) )
		{
			renderEntity.axis[0] *= modelScale.x;
			renderEntity.axis[1] *= modelScale.y;
			renderEntity.axis[2] *= modelScale.z;
		}
		renderEntity.origin = GetPhysics()->GetOrigin() + origin * renderEntity.axis;
	}
	else
	{
		// Add the deltas here, used for projectiles in MP. These deltas should only affect the visuals.
		renderEntity.axis = GetPhysics()->GetAxis() * axisDelta;
		if( HasModelScale() )
		{
			renderEntity.axis[0] *= modelScale.x;
			renderEntity.axis[1] *= modelScale.y;
			renderEntity.axis[2] *= modelScale.z;
		}
		renderEntity.origin = GetPhysics()->GetOrigin() + originDelta;
	}
}

/*
================
idEntity::UpdateModel
================
*/
void idEntity::UpdateModel()
{
	renderEntity.timeGroup = timeGroup;

	UpdateModelTransform();

	// check if the entity has an MD5 model
	idAnimator* animator = GetAnimator();
	if( animator != NULL && animator->ModelHandle() != NULL )
	{
		// set the callback to update the joints
		renderEntity.callback = idEntity::ModelCallback;
		renderEntity.poseVersionPtr = animator->PoseVersionPtr();
		renderEntity.poseVersion = 0;
		renderEntity.poseSortKey = animator->GetPoseSortKey();
	}
	else if( renderEntity.joints == NULL )
	{
		renderEntity.poseSortKey = 0;
		renderEntity.poseVersionPtr = NULL;
		renderEntity.poseVersion = 0;
	}

	// set to invalid number to force an update the next time the PVS areas are retrieved
	ClearPVSAreas();

	// ensure that we call Present this frame
	BecomeActive( TH_UPDATEVISUALS );

	// If the entity has an xray skin, go ahead and add it
	if( xraySkin != NULL )
	{
		xrayEntity = renderEntity;
		xrayEntity.xrayIndex = 2;
		xrayEntity.customSkin = xraySkin;

		if( xrayEntityHandle == -1 )
		{
			xrayEntityHandle = gameRenderWorld->AddEntityDef( &xrayEntity );
		}
		else
		{
			gameRenderWorld->UpdateEntityDef( xrayEntityHandle, &xrayEntity );
		}
	}
}

/*
================
idEntity::UpdateVisuals
================
*/
void idEntity::UpdateVisuals()
{
	UpdateModel();
	UpdateSound();
}

/*
================
idEntity::UpdatePVSAreas
================
*/
void idEntity::UpdatePVSAreas()
{
	//puncho start - P2b.0.3: inside a level-1 timed walk the out-of-line twin times it (counted there only: it also runs
	// lazily from any GetPVSAreas, SetupPlayerPVS's and the events' among them); otherwise this one test
	if( gameLocal.passTag == PASS_TAG_WALK && ( passTwinBusy & PASS_TWIN_PVSAREAS ) == 0 )
	{
		UpdatePVSAreasTimed();
		return;
	}
	//puncho end

	int localNumPVSAreas, localPVSAreas[32];
	idBounds modelAbsBounds;
	int i;

	modelAbsBounds.FromTransformedBounds( renderEntity.bounds, renderEntity.origin, renderEntity.axis );
	localNumPVSAreas = gameLocal.pvs.GetPVSAreas( modelAbsBounds, localPVSAreas, sizeof( localPVSAreas ) / sizeof( localPVSAreas[0] ) );

	// FIXME: some particle systems may have huge bounds and end up in many PVS areas
	// the first MAX_PVS_AREAS may not be visible to a network client and as a result the particle system may not show up when it should
	if( localNumPVSAreas > MAX_PVS_AREAS )
	{
		localNumPVSAreas = gameLocal.pvs.GetPVSAreas( idBounds( renderEntity.origin ).Expand( 64.0f ), localPVSAreas, sizeof( localPVSAreas ) / sizeof( localPVSAreas[0] ) );
	}

	for( numPVSAreas = 0; numPVSAreas < MAX_PVS_AREAS && numPVSAreas < localNumPVSAreas; numPVSAreas++ )
	{
		PVSAreas[numPVSAreas] = localPVSAreas[numPVSAreas];
	}

	for( i = numPVSAreas; i < MAX_PVS_AREAS; i++ )
	{
		PVSAreas[ i ] = 0;
	}
}

/*
================
idEntity::UpdatePVSAreas
================
*/
void idEntity::UpdatePVSAreas( const idVec3& pos )
{
	int i;

	numPVSAreas = gameLocal.pvs.GetPVSAreas( idBounds( pos ), PVSAreas, MAX_PVS_AREAS );
	i = numPVSAreas;
	while( i < MAX_PVS_AREAS )
	{
		PVSAreas[ i++ ] = 0;
	}
}

/*
================
idEntity::GetNumPVSAreas
================
*/
int idEntity::GetNumPVSAreas()
{
	if( numPVSAreas < 0 )
	{
		UpdatePVSAreas();
	}
	return numPVSAreas;
}

/*
================
idEntity::GetPVSAreas
================
*/
const int* idEntity::GetPVSAreas()
{
	if( numPVSAreas < 0 )
	{
		UpdatePVSAreas();
	}
	return PVSAreas;
}

/*
================
idEntity::ClearPVSAreas
================
*/
void idEntity::ClearPVSAreas()
{
	numPVSAreas = -1;
	gameLocal.entityHot.MarkMoved( entityNumber );	//puncho - P2b.2.1a: the spatial pass refreshes the row (K5)
}

/*
================
idEntity::PhysicsTeamInPVS

  FIXME: for networking also return true if any of the entity shadows is in the PVS
================
*/
bool idEntity::PhysicsTeamInPVS( pvsHandle_t pvsHandle )
{
	idEntity* part;

	if( teamMaster )
	{
		for( part = teamMaster; part; part = part->teamChain )
		{
			if( gameLocal.pvs.InCurrentPVS( pvsHandle, part->GetPVSAreas(), part->GetNumPVSAreas() ) )
			{
				return true;
			}
		}
	}
	else
	{
		return gameLocal.pvs.InCurrentPVS( pvsHandle, GetPVSAreas(), GetNumPVSAreas() );
	}
	return false;
}

/*
==============
idEntity::BecomeReplicated
==============
*/
void idEntity::BecomeReplicated()
{
	fl.skipReplication = false;

	if( GetPhysics() )
	{
		GetPhysics()->ResetInterpolationState( GetPhysics()->GetOrigin(), GetPhysics()->GetAxis() );
	}
}

/*
==============
idEntity::ProjectOverlay
==============
*/
void idEntity::ProjectOverlay( const idVec3& origin, const idVec3& dir, float size, const char* material )
{
	float s, c;
	idMat3 axis, axistemp;
	idVec3 localOrigin, localAxis[2];
	idPlane localPlane[2];

	// make sure the entity has a valid model handle
	if( modelDefHandle < 0 )
	{
		return;
	}

	// only do this on dynamic md5 models
	if( renderEntity.hModel->IsDynamicModel() != DM_CACHED )
	{
		return;
	}

	idMath::SinCos16( gameLocal.random.RandomFloat() * idMath::TWO_PI, s, c );

	axis[2] = -dir;
	axis[2].NormalVectors( axistemp[0], axistemp[1] );
	axis[0] = axistemp[ 0 ] * c + axistemp[ 1 ] * -s;
	axis[1] = axistemp[ 0 ] * -s + axistemp[ 1 ] * -c;

	if( HasModelScale() )
	{
		const idMat3 unscaledAxis = GetUnscaledVisualAxis();
		unscaledAxis.ProjectVector( origin - renderEntity.origin, localOrigin );
		localOrigin.x /= modelScale.x;
		localOrigin.y /= modelScale.y;
		localOrigin.z /= modelScale.z;
	}
	else
	{
		renderEntity.axis.ProjectVector( origin - renderEntity.origin, localOrigin );
	}
	renderEntity.axis.ProjectVector( axis[0], localAxis[0] );
	renderEntity.axis.ProjectVector( axis[1], localAxis[1] );

	size = 1.0f / size;
	localAxis[0] *= size;
	localAxis[1] *= size;

	localPlane[0] = localAxis[0];
	localPlane[0][3] = -( localOrigin * localAxis[0] ) + 0.5f;

	localPlane[1] = localAxis[1];
	localPlane[1][3] = -( localOrigin * localAxis[1] ) + 0.5f;

	const idMaterial* mtr = declManager->FindMaterial( material );

	// project an overlay onto the model
	gameRenderWorld->ProjectOverlay( modelDefHandle, localPlane, mtr, gameLocal.slow.time );

	// make sure non-animating models update their overlay
	UpdateVisuals();
}

/*
================
idEntity::Present

Present is called to allow entities to generate refEntities, lights, etc for the renderer.
================
*/
void idEntity::Present()
{

	if( !gameLocal.isNewFrame )
	{
		return;
	}

	// don't present to the renderer if the entity hasn't changed
	if( !( thinkFlags & TH_UPDATEVISUALS ) )
	{
		return;
	}
	//puncho start - P2b.0.3: past the parent's two tests, a present that does work inside a level-1 timed walk takes the
	// out-of-line twin; otherwise this third test is the whole cost
	if( gameLocal.passTag == PASS_TAG_WALK )
	{
		PresentTimed();
		return;
	}
	//puncho end
	BecomeInactive( TH_UPDATEVISUALS );

	// camera target for remote render views
	if( cameraTarget && gameLocal.InPlayerPVS( this ) )
	{
		renderEntity.remoteRenderView = cameraTarget->GetRenderView();
	}

	// if set to invisible, skip
	if( !renderEntity.hModel || IsHidden() )
	{
		return;
	}

	// WP-F1 / WP-AD2 B2.3: keep animator poseVersionPtr and poseSortKey synced before submission
	{
		idAnimator* animator = GetAnimator();
		if( animator != NULL && animator->ModelHandle() != NULL )
		{
			if( renderEntity.callback != NULL )
			{
				renderEntity.poseVersionPtr = animator->PoseVersionPtr();
				renderEntity.poseVersion = 0;
				renderEntity.poseSortKey = animator->GetPoseSortKey();
			}
			else if( renderEntity.poseVersionPtr == NULL && renderEntity.poseVersion == 0 && renderEntity.joints != NULL )
			{
				renderEntity.poseVersionPtr = animator->PoseVersionPtr();
				renderEntity.poseSortKey = 0;
			}
		}
	}

	// add to refresh list
	if( modelDefHandle == -1 )
	{
		modelDefHandle = gameRenderWorld->AddEntityDef( &renderEntity );
	}
	else
	{
		gameRenderWorld->UpdateEntityDef( modelDefHandle, &renderEntity );
	}
}

/*
================
idEntity::GetRenderEntity
================
*/
renderEntity_t* idEntity::GetRenderEntity()
{
	return &renderEntity;
}

/*
================
idEntity::GetModelDefHandle
================
*/
int idEntity::GetModelDefHandle()
{
	return modelDefHandle;
}

/*
================
idEntity::UpdateRenderEntity
================
*/
bool idEntity::UpdateRenderEntity( renderEntity_t* renderEntity, const renderView_t* renderView )
{
	if( gameLocal.inCinematic && gameLocal.skipCinematic )
	{
		return false;
	}

	idAnimator* animator = GetAnimator();
	if( animator != NULL )
	{
		// the front-end model jobs run this side by side, so the time is read and never selected: SetTimeState writes
		// gameLocal.time, which the callbacks of the smoke and of the glass read in other jobs
		const int currentTime = gameLocal.GetTimeGroupTime( renderEntity != NULL ? renderEntity->timeGroup : timeGroup );
		return animator->CreateFrame( currentTime, false );
	}

	return false;
}

/*
================
idEntity::ModelCallback

	NOTE: may not change the game state whatsoever!
================
*/
bool idEntity::ModelCallback( renderEntity_t* renderEntity, const renderView_t* renderView )
{
	idEntity* ent;

	ent = gameLocal.entities[ renderEntity->entityNum ];
	if( ent == NULL )
	{
		gameLocal.Error( "idEntity::ModelCallback: callback with NULL game entity" );
		return false;
	}

	return ent->UpdateRenderEntity( renderEntity, renderView );
}

/*
================
idEntity::GetAnimator

Subclasses will be responsible for allocating animator.
================
*/
idAnimator* idEntity::GetAnimator()
{
	return NULL;
}

/*
=============
idEntity::GetRenderView

This is used by remote camera views to look from an entity
=============
*/
renderView_t* idEntity::GetRenderView()
{
	if( !renderView )
	{
		renderView = new( TAG_ENTITY ) renderView_t;
	}
	memset( renderView, 0, sizeof( *renderView ) );

	renderView->vieworg = GetPhysics()->GetOrigin();
	renderView->fov_x = 120;
	renderView->fov_y = 120;
	renderView->viewaxis = GetPhysics()->GetAxis();

	// copy global shader parms
	for( int i = 0; i < MAX_GLOBAL_SHADER_PARMS; i++ )
	{
		renderView->shaderParms[ i ] = gameLocal.globalShaderParms[ i ];
	}

	renderView->globalMaterial = gameLocal.GetGlobalMaterial();

	renderView->time[0] = gameLocal.slow.time;
	renderView->time[1] = gameLocal.fast.time;

	return renderView;
}
