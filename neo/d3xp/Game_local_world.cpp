/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2021 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel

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
#include "Game_local_priv.h"
#include "physics/Physics_SJWorld.h"
#include "physics/Physics_WeaponImpulse.h"
#include <cmath>

idCVar sj_weaponPushScale( "sj_weaponPushScale", "1.0", CVAR_GAME | CVAR_FLOAT, "impulse scale P for sunkJolt weapon/blast impulses" );

/*
========================
idGameLocal::GetAimAssistAngles
========================
*/
void idGameLocal::GetAimAssistAngles( idAngles& angles )
{
	angles.Zero();

	// Take a look at serializing this to the clients
	idPlayer* player = GetLocalPlayer();
	if( player == NULL )
	{
		return;
	}

	idAimAssist* aimAssist = player->GetAimAssist();
	if( aimAssist == NULL )
	{
		return;
	}

	aimAssist->GetAngleCorrection( angles );
}

/*
========================
idGameLocal::GetAimAssistSensitivity
========================
*/
float idGameLocal::GetAimAssistSensitivity()
{
	// Take a look at serializing this to the clients
	idPlayer* player = GetLocalPlayer();
	if( player == NULL )
	{
		return 1.0f;
	}

	idAimAssist* aimAssist = player->GetAimAssist();
	if( aimAssist == NULL )
	{
		return 1.0f;
	}

	return aimAssist->GetFrictionScalar();
}

/*
========================
idGameLocal::MapPeerToClient
========================
*/
int idGameLocal::MapPeerToClient( int peer ) const
{
	idLobbyBase& lobby = session->GetActingGameStateLobbyBase();
	for( int userNum = 0; userNum < lobbyUserIDs.Num(); ++userNum )
	{
		const int peerForUser = lobby.PeerIndexFromLobbyUser( lobbyUserIDs[userNum] );
		if( peerForUser == peer )
		{
			return userNum;
		}
	}

	return -1;
}

/*
========================
idGameLocal::GetLocalClientNum
========================
*/
int idGameLocal::GetLocalClientNum() const
{
	localUserHandle_t localUserHandle = session->GetSignInManager().GetMasterLocalUserHandle();
	if( !localUserHandle.IsValid() )
	{
		return 0;
	}

	for( int i = 0; i < lobbyUserIDs.Num(); i++ )
	{
		lobbyUserID_t lobbyUserID = lobbyUserIDs[i];
		if( localUserHandle == lobbyUserID.GetLocalUserHandle() )
		{
			return i;
		}
	}
	return 0;
}

/*
================
idGameLocal::GetLevelMap

  should only be used for in-game level editing
================
*/
idMapFile* idGameLocal::GetLevelMap()
{
	if( mapFile && mapFile->HasPrimitiveData() )
	{
		return mapFile;
	}
	if( !mapFileName.Length() )
	{
		return NULL;
	}

	if( mapFile )
	{
		delete mapFile;
	}

	mapFile = new( TAG_GAME ) idMapFile;
#if defined( USE_SOUND_MIXER )
	Lexer_ArmSourceRecord();	//puncho - DLE r5 (AXDLEB-4): this reparse's lexer records the file it reads
#endif
	if( !mapFile->Parse( mapFileName ) )
	{
		delete mapFile;
		mapFile = NULL;
	}
#if defined( USE_SOUND_MIXER )
	//puncho - DLE r4 (AXDLEB-4): an editor's reparse: the running world's source identity stays the gameplay parse's
	//puncho - DLE r5 (AXDLEB-4): its own record is kept for a later load that reuses this object
	ImGuiTools::dleParsedSource_t reparsed;
	reparsed.valid = Lexer_TakeSourceRecord( reparsed.path, reparsed.length, reparsed.crc ) && mapFile != NULL;
	ImGuiTools::SoundEditor::Instance().NoteLevelReparse( reparsed );
#endif

	return mapFile;
}

/*
================
idGameLocal::GetMapName
================
*/
const char* idGameLocal::GetMapName() const
{
	return mapFileName.c_str();
}

const gxClothBrush_t* idGameLocal::FindClothBrush( const char* name ) const
{
	if( name == NULL || name[0] == '\0' )
	{
		return NULL;
	}
	for( int i = 0; i < clothBrushes.Num(); i++ )
	{
		if( idStr::Icmp( clothBrushes[i].name, name ) == 0 )
		{
			return &clothBrushes[i];
		}
	}
	return NULL;
}

/*
================
idGameLocal::CallFrameCommand
================
*/
void idGameLocal::CallFrameCommand( idEntity* ent, const function_t* frameCommand )
{
	frameCommandThread->CallFunction( ent, frameCommand, true );
	frameCommandThread->Execute();
}

/*
================
idGameLocal::CallObjectFrameCommand
================
*/
void idGameLocal::CallObjectFrameCommand( idEntity* ent, const char* frameCommand )
{
	const function_t* func;

	func = ent->scriptObject.GetFunction( frameCommand );
	if( !func )
	{
		if( !ent->IsType( idTestModel::Type ) )
		{
			Error( "Unknown function '%s' called for frame command on entity '%s'", frameCommand, ent->name.c_str() );
		}
	}
	else
	{
		frameCommandThread->CallFunction( ent, func, true );
		frameCommandThread->Execute();
	}
}

/*
================
idGameLocal::ShowTargets
================
*/
void idGameLocal::ShowTargets()
{
	idMat3		axis = GetLocalPlayer()->viewAngles.ToMat3();
	idVec3		up = axis[ 2 ] * 5.0f;
	const idVec3& viewPos = GetLocalPlayer()->GetPhysics()->GetOrigin();
	idBounds	viewTextBounds( viewPos );
	idBounds	viewBounds( viewPos );
	idBounds	box( idVec3( -4.0f, -4.0f, -4.0f ), idVec3( 4.0f, 4.0f, 4.0f ) );
	idEntity*	ent;
	idEntity*	target;
	int			i;
	idBounds	totalBounds;

	viewTextBounds.ExpandSelf( 128.0f );
	viewBounds.ExpandSelf( 512.0f );
	for( ent = spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		totalBounds = ent->GetPhysics()->GetAbsBounds();
		for( i = 0; i < ent->targets.Num(); i++ )
		{
			target = ent->targets[ i ].GetEntity();
			if( target )
			{
				totalBounds.AddBounds( target->GetPhysics()->GetAbsBounds() );
			}
		}

		if( !viewBounds.IntersectsBounds( totalBounds ) )
		{
			continue;
		}

		float dist;
		idVec3 dir = totalBounds.GetCenter() - viewPos;
		dir.NormalizeFast();
		totalBounds.RayIntersection( viewPos, dir, dist );
		float frac = ( 512.0f - dist ) / 512.0f;
		if( frac < 0.0f )
		{
			continue;
		}

		gameRenderWorld->DebugBounds( ( ent->IsHidden() ? colorLtGrey : colorOrange ) * frac, ent->GetPhysics()->GetAbsBounds() );
		if( viewTextBounds.IntersectsBounds( ent->GetPhysics()->GetAbsBounds() ) )
		{
			idVec3 center = ent->GetPhysics()->GetAbsBounds().GetCenter();
			gameRenderWorld->DrawText( ent->name.c_str(), center - up, 0.1f, colorWhite * frac, axis, 1 );
			gameRenderWorld->DrawText( ent->GetEntityDefName(), center, 0.1f, colorWhite * frac, axis, 1 );
			gameRenderWorld->DrawText( va( "#%d", ent->entityNumber ), center + up, 0.1f, colorWhite * frac, axis, 1 );
		}

		for( i = 0; i < ent->targets.Num(); i++ )
		{
			target = ent->targets[ i ].GetEntity();
			if( target )
			{
				gameRenderWorld->DebugArrow( colorYellow * frac, ent->GetPhysics()->GetAbsBounds().GetCenter(), target->GetPhysics()->GetOrigin(), 10, 0 );
				gameRenderWorld->DebugBounds( colorGreen * frac, box, target->GetPhysics()->GetOrigin() );
			}
		}
	}
}

/*
================
idGameLocal::RunDebugInfo
================
*/
void idGameLocal::RunDebugInfo()
{
	idEntity* ent;
	idPlayer* player;

	player = GetLocalPlayer();
	if( !player )
	{
		return;
	}

	const idVec3& origin = player->GetPhysics()->GetOrigin();

	worldStore.DrawDebug();

	if( g_showEntityInfo.GetBool() )
	{
		idMat3		axis = player->viewAngles.ToMat3();
		idVec3		up = axis[ 2 ] * 5.0f;
		idBounds	viewTextBounds( origin );
		idBounds	viewBounds( origin );

		viewTextBounds.ExpandSelf( 128.0f );
		viewBounds.ExpandSelf( 512.0f );
		for( ent = spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
		{
			// don't draw the worldspawn
			if( ent == world )
			{
				continue;
			}

			// skip if the entity is very far away
			if( !viewBounds.IntersectsBounds( ent->GetPhysics()->GetAbsBounds() ) )
			{
				continue;
			}

			const idBounds& entBounds = ent->GetPhysics()->GetAbsBounds();
			int contents = ent->GetPhysics()->GetContents();
			if( contents & CONTENTS_BODY )
			{
				gameRenderWorld->DebugBounds( colorCyan, entBounds );
			}
			else if( contents & CONTENTS_TRIGGER )
			{
				gameRenderWorld->DebugBounds( colorOrange, entBounds );
			}
			else if( contents & CONTENTS_SOLID )
			{
				gameRenderWorld->DebugBounds( colorGreen, entBounds );
			}
			else
			{
				if( !entBounds.GetVolume() )
				{
					gameRenderWorld->DebugBounds( colorMdGrey, entBounds.Expand( 8.0f ) );
				}
				else
				{
					gameRenderWorld->DebugBounds( colorMdGrey, entBounds );
				}
			}
			if( viewTextBounds.IntersectsBounds( entBounds ) )
			{
				//if( ent->IsType( EnvironmentProbe::Type ) )
				{
					gameRenderWorld->DrawText( ent->name.c_str(), entBounds.GetCenter(), 0.1f, colorWhite, axis, 1 );
				}
				gameRenderWorld->DrawText( va( "#%d", ent->entityNumber ), entBounds.GetCenter() + up, 0.1f, colorWhite, axis, 1 );
			}
		}
	}

	// debug tool to draw bounding boxes around active entities
	if( g_showActiveEntities.GetBool() )
	{
		for( ent = activeEntities.Next(); ent != NULL; ent = ent->activeNode.Next() )
		{
			idBounds	b = ent->GetPhysics()->GetBounds();
			if( b.GetVolume() <= 0 )
			{
				b[0][0] = b[0][1] = b[0][2] = -8;
				b[1][0] = b[1][1] = b[1][2] = 8;
			}
			if( ent->fl.isDormant )
			{
				gameRenderWorld->DebugBounds( colorYellow, b, ent->GetPhysics()->GetOrigin() );
			}
			else
			{
				gameRenderWorld->DebugBounds( colorGreen, b, ent->GetPhysics()->GetOrigin() );
			}
		}
	}

	if( g_showTargets.GetBool() )
	{
		ShowTargets();
	}

	if( g_showTriggers.GetBool() )
	{
		idTrigger::DrawDebugInfo();
	}

	if( ai_showCombatNodes.GetBool() )
	{
		idCombatNode::DrawDebugInfo();
	}

	if( ai_showPaths.GetBool() )
	{
		idPathCorner::DrawDebugInfo();
	}

	if( g_editEntityMode.GetBool() )
	{
#if defined( USE_SOUND_MIXER )
		//puncho - DLE2h (R-DLE-2): the legacy mode-2 walk resolves every speaker's shader and resets light cvars,
		// so while a sound session is open it is skipped; the panel's own display stands instead
		if( !ImGuiTools::SoundEditor::Instance().IsSessionOpen() )
		{
#endif
			editEntities->DisplayEntities();
#if defined( USE_SOUND_MIXER )
		}
		else
		{
			ImGuiTools::SoundEditor::Instance().DrawWorldDebug();
		}
#endif
	}

	if( g_showCollisionWorld.GetBool() )
	{
		collisionModelManager->DrawModel( 0, vec3_origin, mat3_identity, origin, 128.0f );
	}

	if( g_showCollisionModels.GetBool() )
	{
		clip.DrawClipModels( player->GetEyePosition(), g_maxShowDistance.GetFloat(), pm_thirdPerson.GetBool() ? NULL : player );
	}

	if( g_showCollisionTraces.GetBool() )
	{
		clip.PrintStatistics();
	}

	if( g_showPVS.GetInteger() )
	{
		pvs.DrawPVS( origin, ( g_showPVS.GetInteger() == 2 ) ? PVS_ALL_PORTALS_OPEN : PVS_NORMAL );
	}

	if( aas_test.GetInteger() >= 0 )
	{
		idAAS* aas = GetAAS( aas_test.GetInteger() );
		if( aas )
		{
			aas->Test( origin );
			if( ai_testPredictPath.GetBool() )
			{
				idVec3 velocity;
				predictedPath_t path;

				velocity.x = cos( DEG2RAD( player->viewAngles.yaw ) ) * 100.0f;
				velocity.y = sin( DEG2RAD( player->viewAngles.yaw ) ) * 100.0f;
				velocity.z = 0.0f;
				idAI::PredictPath( player, aas, origin, velocity, 1000, 100, SE_ENTER_OBSTACLE | SE_BLOCKED | SE_ENTER_LEDGE_AREA, path );
			}
		}
	}
#if !defined( ID_RETAIL )
	AASVis_FrameEnd();	//puncho - Phase 2C K5.3: the AAS visualizer's view goes when aas_test names no loaded AAS
#endif

	if( ai_showObstacleAvoidance.GetInteger() == 2 )
	{
		idAAS* aas = GetAAS( 0 );
		if( aas )
		{
			idVec3 seekPos;
			obstaclePath_t path;

			seekPos = player->GetPhysics()->GetOrigin() + player->viewAxis[0] * 200.0f;
			idAI::FindPathAroundObstacles( player->GetPhysics(), aas, NULL, player->GetPhysics()->GetOrigin(), seekPos, path );
		}
	}

	// collision map debug output
	collisionModelManager->DebugOutput( player->GetEyePosition() );
}

/*
==================
idGameLocal::NumAAS
==================
*/
int	idGameLocal::NumAAS() const
{
	return aasList.Num();
}

/*
==================
idGameLocal::GetAASName
==================
*/
const char* idGameLocal::GetAASName( int i ) const
{
	if( i < 0 || i >= aasNames.Num() )
	{
		return "?";
	}
	return aasNames[i].c_str();
}

/*
==================
idGameLocal::GetAAS
==================
*/
idAAS* idGameLocal::GetAAS( int num ) const
{
	if( ( num >= 0 ) && ( num < aasList.Num() ) )
	{
		if( aasList[ num ] && aasList[ num ]->GetSettings() )
		{
			return aasList[ num ];
		}
	}
	return NULL;
}

/*
==================
idGameLocal::GetAAS
==================
*/
idAAS* idGameLocal::GetAAS( const char* name ) const
{
	int i;

	for( i = 0; i < aasNames.Num(); i++ )
	{
		if( aasNames[ i ] == name )
		{
			if( !aasList[ i ]->GetSettings() )
			{
				return NULL;
			}
			else
			{
				return aasList[ i ];
			}
		}
	}
	return NULL;
}

/*
==================
idGameLocal::SetAASAreaState
==================
*/
void idGameLocal::SetAASAreaState( const idBounds& bounds, const int areaContents, bool closed )
{
	int i;

	for( i = 0; i < aasList.Num(); i++ )
	{
		aasList[ i ]->SetAreaState( bounds, areaContents, closed );
	}
}

/*
==================
idGameLocal::BeginAASAreaStateBatch
==================
*/
void idGameLocal::BeginAASAreaStateBatch()
{
	for( int i = 0; i < aasList.Num(); i++ )
	{
		if( aasList[ i ] != NULL )
		{
			aasList[ i ]->BeginAreaStateBatch();
		}
	}
}

/*
==================
idGameLocal::EndAASAreaStateBatch
==================
*/
void idGameLocal::EndAASAreaStateBatch()
{
	for( int i = 0; i < aasList.Num(); i++ )
	{
		if( aasList[ i ] != NULL )
		{
			aasList[ i ]->EndAreaStateBatch();
		}
	}
}

/*
==================
idGameLocal::SetAASAreaStateOwned
==================
*/
bool idGameLocal::SetAASAreaStateOwned( const idEntity* owner, aasOwnerChannel_t channel, const idBounds& bounds, const int areaContents, bool closed )
{
	aasOwnerKey_t key;
	if( owner == NULL || owner->entityNumber < 0 || owner->entityNumber >= MAX_GENTITIES )
	{
		key.entityNumber = -1;
		key.spawnId = 0;
		key.channel = ( uint8 )AAS_OWNER_LEGACY;
	}
	else
	{
		key.entityNumber = owner->entityNumber;
		key.spawnId = spawnIds[ owner->entityNumber ];
		key.channel = ( uint8 )channel;
	}

	int loadedCount = 0;
	bool anyMatched = false;
	for( int i = 0; i < aasList.Num(); i++ )
	{
		if( aasList[ i ] == NULL || aasList[ i ]->GetSettings() == NULL )
		{
			continue;
		}
		loadedCount++;
		if( aasList[ i ]->SetAreaStateOwned( key, bounds, areaContents, closed ) )
		{
			anyMatched = true;
		}
	}
	return ( loadedCount == 0 ) ? true : anyMatched;
}

/*
==================
idGameLocal::ReleaseAASAreaState
==================
*/
void idGameLocal::ReleaseAASAreaState( const idEntity* owner )
{
	if( owner == NULL || owner->entityNumber < 0 || owner->entityNumber >= MAX_GENTITIES || aasList.Num() == 0 )
	{
		return;
	}
	const int entNum = owner->entityNumber;
	const int spawnId = spawnIds[ entNum ];
	for( int i = 0; i < aasList.Num(); i++ )
	{
		if( aasList[ i ] != NULL )
		{
			aasList[ i ]->ReleaseAllAreaStateForEntity( entNum, spawnId );
		}
	}
}

/*
==================
idGameLocal::ReleaseAASAreaStateChannel
==================
*/
void idGameLocal::ReleaseAASAreaStateChannel( const idEntity* owner, aasOwnerChannel_t channel )
{
	if( owner == NULL || owner->entityNumber < 0 || owner->entityNumber >= MAX_GENTITIES || aasList.Num() == 0 )
	{
		return;
	}
	aasOwnerKey_t key;
	key.entityNumber = owner->entityNumber;
	key.spawnId = spawnIds[ owner->entityNumber ];
	key.channel = ( uint8 )channel;
	for( int i = 0; i < aasList.Num(); i++ )
	{
		if( aasList[ i ] != NULL )
		{
			aasList[ i ]->ReleaseAreaStateOwner( key );
		}
	}
}

/*
==================
idGameLocal::AddAASObstacle
==================
*/
aasHandle_t idGameLocal::AddAASObstacle( const idBounds& bounds )
{
	if( !AAS_ObstacleFixActive() )
	{
		int i;
		aasHandle_t obstacle;
		aasHandle_t check;

		if( !aasList.Num() )
		{
			return -1;
		}

		obstacle = aasList[ 0 ]->AddObstacle( bounds );
		for( i = 1; i < aasList.Num(); i++ )
		{
			check = aasList[ i ]->AddObstacle( bounds );
			assert( check == obstacle );
		}

		return obstacle;
	}

	if( !aasList.Num() )
	{
		return -1;
	}

	uint16 slot = 0;
	if( aasObstacleFreeSlots.Num() > 0 )
	{
		slot = aasObstacleFreeSlots[ aasObstacleFreeSlots.Num() - 1 ];
		aasObstacleFreeSlots.SetNum( aasObstacleFreeSlots.Num() - 1 );
	}
	else if( aasObstacleSlots.Num() < MAX_AAS_OBSTACLE_SLOTS )
	{
		slot = ( uint16 )aasObstacleSlots.Num();
		aasObstacleAllocSlot_t newSlot;
		newSlot.gen = 0;
		newSlot.inUse = false;
		aasObstacleSlots.Append( newSlot );
	}
	else
	{
		if( !aasObstacleCapWarned )
		{
			aasObstacleCapWarned = true;
			Warning( "idGameLocal::AddAASObstacle: reached MAX_AAS_OBSTACLE_SLOTS (%d)", MAX_AAS_OBSTACLE_SLOTS );
		}
		return -1;
	}

	aasObstacleAllocSlot_t& s = aasObstacleSlots[ slot ];
	const uint16 nextGen = ( s.gen >= 32767 ) ? 1 : ( uint16 )( s.gen + 1 );
	s.gen = nextGen;
	s.inUse = true;

	for( int i = 0; i < aasList.Num(); i++ )
	{
		if( aasList[ i ] != NULL )
		{
			aasList[ i ]->AddObstacleAtSlot( slot, nextGen, bounds );
		}
	}

	return AAS_HandleMake( slot, nextGen );
}

/*
==================
idGameLocal::RemoveAASObstacle
==================
*/
void idGameLocal::RemoveAASObstacle( const aasHandle_t handle )
{
	if( !AAS_ObstacleFixActive() )
	{
		int i;

		for( i = 0; i < aasList.Num(); i++ )
		{
			aasList[ i ]->RemoveObstacle( handle );
		}
		return;
	}

	if( handle < 0 )
	{
		return;
	}

	const uint16 slot = AAS_HandleSlot( handle );
	const uint16 gen = AAS_HandleGen( handle );
	if( ( int )slot >= aasObstacleSlots.Num() || !aasObstacleSlots[ slot ].inUse || aasObstacleSlots[ slot ].gen != gen )
	{
		return;
	}

	aasObstacleSlots[ slot ].inUse = false;
	aasObstacleFreeSlots.Append( slot );

	for( int i = 0; i < aasList.Num(); i++ )
	{
		if( aasList[ i ] != NULL )
		{
			aasList[ i ]->RemoveObstacleAtSlot( slot, gen );
		}
	}
}

/*
==================
idGameLocal::RemoveAllAASObstacles
==================
*/
void idGameLocal::RemoveAllAASObstacles()
{
	for( int i = 0; i < aasObstacleSlots.Num(); i++ )
	{
		if( aasObstacleSlots[ i ].inUse )
		{
			aasObstacleSlots[ i ].inUse = false;
			aasObstacleFreeSlots.Append( ( uint16 )i );
		}
	}

	for( int i = 0; i < aasList.Num(); i++ )
	{
		if( aasList[ i ] != NULL )
		{
			aasList[ i ]->RemoveAllObstacles();
		}
	}
}

/*
==================
idGameLocal::CheatsOk
==================
*/
bool idGameLocal::CheatsOk( bool requirePlayer )
{
	extern idCVar net_allowCheats;
	if( common->IsMultiplayer() && !net_allowCheats.GetBool() )
	{
		Printf( "Not allowed in multiplayer.\n" );
		return false;
	}

	if( developer.GetBool() )
	{
		return true;
	}

	idPlayer* player = GetLocalPlayer();
	if( !requirePlayer || ( player != NULL && ( player->health > 0 ) ) )
	{
		return true;
	}

	Printf( "You must be alive to use this command.\n" );

	return false;
}

/*
============
idGameLocal::AlertAI
============
*/
void idGameLocal::AlertAI( idEntity* ent )
{
	if( ent && ent->IsType( idActor::Type ) )
	{
		// alert them for the next frame
		lastAIAlertTime = framenum + 1;
		lastAIAlertEntity = static_cast<idActor*>( ent );
	}
}

/*
============
idGameLocal::GetAlertEntity
============
*/
idActor* idGameLocal::GetAlertEntity()
{
	if( lastAIAlertTime >= framenum )
	{
		return lastAIAlertEntity.GetEntity();
	}

	return NULL;
}

/*
============
idGameLocal::RadiusDamage
============
*/
void idGameLocal::RadiusDamage( const idVec3& origin, idEntity* inflictor, idEntity* attacker, idEntity* ignoreDamage, idEntity* ignorePush, const char* damageDefName, float dmgPower )
{
	float		dist, damageScale, attackerDamageScale, attackerPushScale;
	idEntity* 	ent;
	int			numListedEntities;
	idBounds	bounds;
	idVec3 		v, damagePoint, dir;
	int			i, e, damage, radius;
	float		push;

	const idDict* damageDef = FindEntityDefDict( damageDefName, false );
	if( !damageDef )
	{
		Warning( "Unknown damageDef '%s'", damageDefName );
		return;
	}

	damageDef->GetInt( "damage", "20", damage );
	damageDef->GetInt( "radius", "50", radius );
	push = ( damageDef->FindKey( "push" ) != NULL ) ? damageDef->GetFloat( "push", "0" ) : ( float )( damage * 100 );
	damageDef->GetFloat( "attackerDamageScale", "0.5", attackerDamageScale );
	damageDef->GetFloat( "attackerPushScale", "0", attackerPushScale );

	if( radius < 1 )
	{
		radius = 1;
	}
	if( gameRenderWorld != NULL && damage > 0 )
	{
		const float r = ( float )radius;
		gameRenderWorld->AddFieldEvent( FIELD_EVENT_BLAST, origin, Max( r * 0.75f, 32.0f ), idMath::ClampFloat( 2.0f, 32.0f, r * 0.1f ) );
	}
	if( damage > 0 && SJ_FluidHasAnyActiveOrWetState() )
	{
		const float fRad = Max( 64.0f, ( float )radius );
		const float fPush = idMath::ClampFloat( 80.0f, 320.0f, push * 0.05f + 160.0f );
		SJ_FluidApplyBlastImpulse( origin, fRad, fPush );
		SJ_FluidTriggerStimulus( origin, Max( 48.0f, ( float )radius * 0.6f ), SJ_STIM_FIRE );
	}

	bounds = idBounds( origin ).Expand( radius );

	// get all entities touching the bounds
	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results; it stays live through Damage,
	// Killed and a chained RadiusDamage, so a chain level costs its results, not MAX_GENTITIES
	idScratchScope scratch( "idGameLocal::RadiusDamage" );
	idEntity** entityList = scratch.Alloc< idEntity* >( MAX_GENTITIES );
	numListedEntities = clip.EntitiesTouchingBounds( bounds, -1, entityList, MAX_GENTITIES );
	scratch.Trim( entityList, numListedEntities );
	//puncho end

	if( inflictor && inflictor->IsType( idAFAttachment::Type ) )
	{
		inflictor = static_cast<idAFAttachment*>( inflictor )->GetBody();
	}
	if( attacker && attacker->IsType( idAFAttachment::Type ) )
	{
		attacker = static_cast<idAFAttachment*>( attacker )->GetBody();
	}
	if( ignoreDamage && ignoreDamage->IsType( idAFAttachment::Type ) )
	{
		ignoreDamage = static_cast<idAFAttachment*>( ignoreDamage )->GetBody();
	}

	// apply damage to the entities
	for( e = 0; e < numListedEntities; e++ )
	{
		ent = entityList[ e ];
		assert( ent );

		if( !ent->fl.takedamage )
		{
			continue;
		}

		//puncho start - MP-C7 (plans/00-MASTER-PLAN.md stream C): a client damages players only, as in
		// idProjectile::Collide. The projectiles a client launches are not replicated (net_skip_replication), so
		// idProjectile::Explode does not return before the splash and it lands here on the client too
		if( !idEntity::MayDamageHere( ent ) )
		{
			continue;
		}
		//puncho end

		if( ent == inflictor || ( ent->IsType( idAFAttachment::Type ) && static_cast<idAFAttachment*>( ent )->GetBody() == inflictor ) )
		{
			continue;
		}

		if( ent == ignoreDamage || ( ent->IsType( idAFAttachment::Type ) && static_cast<idAFAttachment*>( ent )->GetBody() == ignoreDamage ) )
		{
			continue;
		}

		// don't damage a dead player
		if( common->IsMultiplayer() && ent->entityNumber < MAX_CLIENTS && ent->IsType( idPlayer::Type ) && static_cast< idPlayer* >( ent )->health < 0 )
		{
			continue;
		}

		// find the distance from the edge of the bounding box
		for( i = 0; i < 3; i++ )
		{
			if( origin[ i ] < ent->GetPhysics()->GetAbsBounds()[0][ i ] )
			{
				v[ i ] = ent->GetPhysics()->GetAbsBounds()[0][ i ] - origin[ i ];
			}
			else if( origin[ i ] > ent->GetPhysics()->GetAbsBounds()[1][ i ] )
			{
				v[ i ] = origin[ i ] - ent->GetPhysics()->GetAbsBounds()[1][ i ];
			}
			else
			{
				v[ i ] = 0;
			}
		}

		dist = v.Length();
		if( dist >= radius )
		{
			continue;
		}

		if( ent->CanDamage( origin, damagePoint ) )
		{
			// push the center of mass higher than the origin so players
			// get knocked into the air more
			dir = ent->GetPhysics()->GetOrigin() - origin;
			dir[ 2 ] += 24;

			// get the damage scale
			damageScale = dmgPower * ( 1.0f - dist / radius );
			if( ent == attacker || ( ent->IsType( idAFAttachment::Type ) && static_cast<idAFAttachment*>( ent )->GetBody() == attacker ) )
			{
				damageScale *= attackerDamageScale;
			}

			bool killedBySplash = true;

			if( ent->health <= 0 )
			{
				killedBySplash = false;
			}

			ent->Damage( inflictor, attacker, dir, damageDefName, damageScale, INVALID_JOINT );


			// If the player is local. SHAkkkkkkeeee!
			if( !common->IsMultiplayer() &&  ent->entityNumber == GetLocalClientNum() )
			{

				if( ent->IsType( idPlayer::Type ) )
				{
					idPlayer* player = static_cast< idPlayer* >( ent );
					if( player )
					{
						player->ControllerShakeFromDamage( damage );
					}
				}
			}

			// if our inflictor is a projectile, we want to count up how many kills the splash damage has chalked up.
			if( ent->health <= 0 && killedBySplash )
			{
				if( inflictor && inflictor->IsType( idProjectile::Type ) )
				{
					if( attacker && attacker->IsType( idPlayer::Type ) )
					{
						if( ent->IsType( idActor::Type ) && ent != attacker )
						{
							idPlayer* player = static_cast<idPlayer*>( attacker );
							player->AddProjectileKills();
						}
					}
				}
			}

		}
	}

	// push physics objects
	if( push > 0.0f )
	{
		float extraSourceScale = 1.0f;
		if( inflictor != NULL && inflictor->spawnArgs.FindKey( "push_scale" ) != NULL )
		{
			const float infScale = inflictor->spawnArgs.GetFloat( "push_scale", "1" );
			extraSourceScale = std::isfinite( infScale ) ? Max( 0.0f, infScale ) : 1.0f;
		}
		RadiusPush( origin, radius, push * dmgPower, attacker, ignorePush, attackerPushScale, false, damageDef, extraSourceScale );
	}
}

/*
==============
idGameLocal::RadiusPush
==============
*/
void idGameLocal::RadiusPush( const idVec3& origin, const float radius, const float push, const idEntity* inflictor, const idEntity* ignore, float inflictorScale, const bool quake, const idDict* damageDef, float extraSourceScale )
{
	int i, numListedClipModels;
	idClipModel* clipModel;
	idVec3 dir;
	idBounds bounds;
	modelTrace_t result;
	idEntity* ent;
	float scale;

	if( common->IsClient() && !quake )
	{
		return;
	}

	dir.Set( 0.0f, 0.0f, 1.0f );

	bounds = idBounds( origin ).Expand( radius );

	// get all clip models touching the bounds
	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	idScratchScope scratch( "idGameLocal::RadiusPush" );
	const int maxGather = clip.GetMaxGatherClipModels();
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( maxGather );
	numListedClipModels = clip.ClipModelsTouchingBounds( bounds, -1, clipModelList, maxGather );
	scratch.Trim( clipModelList, numListedClipModels );
	//puncho end

	weaponImpulseParams_t splashParams;
	idEntity** pushedEntities = NULL;
	int numPushedEntities = 0;
	if( !quake )
	{
		SJ_ResolveSplashWeaponImpulse( damageDef, push, extraSourceScale, splashParams );
		if( numListedClipModels > 0 )
		{
			pushedEntities = scratch.Alloc< idEntity* >( numListedClipModels );
		}
	}

	if( inflictor && inflictor->IsType( idAFAttachment::Type ) )
	{
		inflictor = static_cast<const idAFAttachment*>( inflictor )->GetBody();
	}
	if( ignore && ignore->IsType( idAFAttachment::Type ) )
	{
		ignore = static_cast<const idAFAttachment*>( ignore )->GetBody();
	}

	// apply impact to all the clip models through their associated physics objects
	for( i = 0; i < numListedClipModels; i++ )
	{

		clipModel = clipModelList[i];

		// never push render models
		if( clipModel->IsRenderModel() )
		{
			continue;
		}

		ent = clipModel->GetEntity();
		if( ent == NULL || ent == world )
		{
			continue;
		}

		// never push projectiles
		if( ent->IsType( idProjectile::Type ) )
		{
			continue;
		}

		// players use "knockback" in idPlayer::Damage
		if( ent->IsType( idPlayer::Type ) && !quake )
		{
			continue;
		}

		// don't push the ignore entity
		if( ent == ignore || ( ent->IsType( idAFAttachment::Type ) && static_cast<idAFAttachment*>( ent )->GetBody() == ignore ) )
		{
			continue;
		}

		// scale the push for the inflictor
		if( ent == inflictor || ( ent->IsType( idAFAttachment::Type ) && static_cast<idAFAttachment*>( ent )->GetBody() == inflictor ) )
		{
			scale = inflictorScale;
		}
		else
		{
			scale = 1.0f;
		}

		if( quake )
		{
			if( gameRenderWorld->FastWorldTrace( result, origin, clipModel->GetOrigin() ) )
			{
				continue;
			}
			clipModel->GetEntity()->ApplyImpulse( world, clipModel->GetId(), clipModel->GetOrigin(), scale * push * dir );
			continue;
		}

		if( scale <= 0.0f || splashParams.push <= 0.0f )
		{
			continue;
		}

		idEntity* dedupEnt = ent;
		if( dedupEnt->IsType( idAFAttachment::Type ) )
		{
			dedupEnt = static_cast<idAFAttachment*>( dedupEnt )->GetBody();
			if( dedupEnt == NULL )
			{
				continue;
			}
		}

		const bool shouldDedup = dedupEnt->DeduplicateSplashImpulse();
		if( shouldDedup && pushedEntities != NULL )
		{
			bool alreadyPushed = false;
			for( int p = 0; p < numPushedEntities; p++ )
			{
				if( pushedEntities[p] == dedupEnt )
				{
					alreadyPushed = true;
					break;
				}
			}
			if( alreadyPushed )
			{
				continue;
			}
		}

		const idBounds& absBounds = ( shouldDedup && dedupEnt->GetPhysics() != NULL ) ? dedupEnt->GetPhysics()->GetAbsBounds() : clipModel->GetAbsBounds();
		idVec3 boxDelta;
		for( int k = 0; k < 3; k++ )
		{
			if( origin[k] < absBounds[0][k] )
			{
				boxDelta[k] = absBounds[0][k] - origin[k];
			}
			else if( origin[k] > absBounds[1][k] )
			{
				boxDelta[k] = origin[k] - absBounds[1][k];
			}
			else
			{
				boxDelta[k] = 0.0f;
			}
		}
		const float dist = boxDelta.Length();
		if( dist >= radius )
		{
			continue;
		}

		const idVec3 boundsCenter = !absBounds.IsCleared() ? absBounds.GetCenter() : clipModel->GetOrigin();
		// LOS check before marking dedupEnt pushed so an occluded limb never blocks an exposed limb.
		if( gameRenderWorld->FastWorldTrace( result, origin, boundsCenter ) )
		{
			continue;
		}

		if( shouldDedup && pushedEntities != NULL )
		{
			pushedEntities[numPushedEntities++] = dedupEnt;
		}

		const float u = idMath::ClampFloat( 0.0f, 1.0f, dist / Max( 1.0f, radius ) );
		const float falloff = ( 1.0f - u ) * idMath::Sqrt( 1.0f - u );
		const idVec3 rawDir = boundsCenter - origin;
		idVec3 nearPt = boundsCenter;
		if( !absBounds.IsCleared() )
		{
			nearPt.Set(
				idMath::ClampFloat( absBounds[0].x, absBounds[1].x, origin.x ),
				idMath::ClampFloat( absBounds[0].y, absBounds[1].y, origin.y ),
				idMath::ClampFloat( absBounds[0].z, absBounds[1].z, origin.z ) );
		}
		const idVec3 applyPt = boundsCenter + ( nearPt - boundsCenter ) * 0.40f;
		SJ_ApplyWeaponImpulse( ent, world, clipModel->GetId(), applyPt, rawDir, splashParams, scale * falloff );
	}
}

/*
==============
idGameLocal::RadiusPushClipModel
==============
*/
void idGameLocal::RadiusPushClipModel( const idVec3& origin, const float push, const idClipModel* clipModel )
{
	int i, j;
	float dot, dist, area;
	const idTraceModel* trm;
	const traceModelPoly_t* poly;
	idFixedWinding w;
	idVec3 v, localOrigin, center, impulse;

	trm = clipModel->GetTraceModel();
	if( !trm || 1 )
	{
		impulse = clipModel->GetAbsBounds().GetCenter() - origin;
		impulse.Normalize();
		impulse.z += 1.0f;
		clipModel->GetEntity()->ApplyImpulse( world, clipModel->GetId(), clipModel->GetOrigin(), push * impulse );
		return;
	}

	localOrigin = ( origin - clipModel->GetOrigin() ) * clipModel->GetAxis().Transpose();
	for( i = 0; i < trm->numPolys; i++ )
	{
		poly = &trm->polys[i];

		center.Zero();
		for( j = 0; j < poly->numEdges; j++ )
		{
			v = trm->verts[ trm->edges[ abs( poly->edges[j] ) ].v[ INT32_SIGNBITSET( poly->edges[j] ) ] ];
			center += v;
			v -= localOrigin;
			v.NormalizeFast();	// project point on a unit sphere
			w.AddPoint( v );
		}
		center /= poly->numEdges;
		v = center - localOrigin;
		dist = v.NormalizeFast();
		dot = v * poly->normal;
		if( dot > 0.0f )
		{
			continue;
		}
		area = w.GetArea();
		// impulse in polygon normal direction
		impulse = poly->normal * clipModel->GetAxis();
		// always push up for nicer effect
		impulse.z -= 1.0f;
		// scale impulse based on visible surface area and polygon angle
		impulse *= push * ( dot * area * ( 1.0f / ( 4.0f * idMath::PI ) ) );
		// scale away distance for nicer effect
		impulse *= ( dist * 2.0f );
		// impulse is applied to the center of the polygon
		center = clipModel->GetOrigin() + center * clipModel->GetAxis();

		clipModel->GetEntity()->ApplyImpulse( world, clipModel->GetId(), center, impulse );
	}
}

/*
===============
idGameLocal::ProjectDecal
===============
*/
void idGameLocal::ProjectDecal( const idVec3& origin, const idVec3& dir, float depth, bool parallel, float size, const char* material, float angle )
{
	float s, c;
	idMat3 axis, axistemp;
	idFixedWinding winding;
	idVec3 windingOrigin, projectionOrigin;

	static idVec3 decalWinding[4] =
	{
		idVec3( 1.0f,  1.0f, 0.0f ),
		idVec3( -1.0f,  1.0f, 0.0f ),
		idVec3( -1.0f, -1.0f, 0.0f ),
		idVec3( 1.0f, -1.0f, 0.0f )
	};

	if( !g_decals.GetBool() )
	{
		return;
	}

	// randomly rotate the decal winding
	idMath::SinCos16( ( angle ) ? angle : random.RandomFloat() * idMath::TWO_PI, s, c );

	// winding orientation
	axis[2] = dir;
	axis[2].Normalize();
	axis[2].NormalVectors( axistemp[0], axistemp[1] );
	axis[0] = axistemp[ 0 ] * c + axistemp[ 1 ] * -s;
	axis[1] = axistemp[ 0 ] * -s + axistemp[ 1 ] * -c;

	windingOrigin = origin + depth * axis[2];
	if( parallel )
	{
		projectionOrigin = origin - depth * axis[2];
	}
	else
	{
		projectionOrigin = origin;
	}

	size *= 0.5f;

	winding.Clear();
	winding += idVec5( windingOrigin + ( axis * decalWinding[0] ) * size, idVec2( 1, 1 ) );
	winding += idVec5( windingOrigin + ( axis * decalWinding[1] ) * size, idVec2( 0, 1 ) );
	winding += idVec5( windingOrigin + ( axis * decalWinding[2] ) * size, idVec2( 0, 0 ) );
	winding += idVec5( windingOrigin + ( axis * decalWinding[3] ) * size, idVec2( 1, 0 ) );
	gameRenderWorld->ProjectDecalOntoWorld( winding, projectionOrigin, parallel, depth * 0.5f, declManager->FindMaterial( material ), gameLocal.slow.time /* _D3XP */ );
}

/*
==============
idGameLocal::BloodSplat
==============
*/
void idGameLocal::BloodSplat( const idVec3& origin, const idVec3& dir, float size, const char* material )
{
	float halfSize = size * 0.5f;
	idVec3 verts[] = {	idVec3( 0.0f, +halfSize, +halfSize ),
						idVec3( 0.0f, +halfSize, -halfSize ),
						idVec3( 0.0f, -halfSize, -halfSize ),
						idVec3( 0.0f, -halfSize, +halfSize )
					 };
	idTraceModel trm;
	idClipModel mdl;
	trace_t results;

	// FIXME: get from damage def
	if( !g_bloodEffects.GetBool() )
	{
		return;
	}

	size = halfSize + random.RandomFloat() * halfSize;
	trm.SetupPolygon( verts, 4 );
	mdl.LoadModel( trm );
	clip.Translation( results, origin, origin + dir * 64.0f, &mdl, mat3_identity, CONTENTS_SOLID, NULL );
	ProjectDecal( results.endpos, dir, 2.0f * size, true, size, material );
}

/*
=============
idGameLocal::SetCamera
=============
*/
void idGameLocal::SetCamera( idCamera* cam )
{
	int i;
	idEntity* ent;
	idAI* ai;

	// this should fix going into a cinematic when dead.. rare but happens
	idPlayer* client = GetLocalPlayer();
	if( client->health <= 0 || client->AI_DEAD )
	{
		return;
	}

	//puncho - R-E6-7: entry, exit or a change of cinematic camera moves the listener; latched until the view that shows it
	if( cam != camera )
	{
		listenerCutPending |= LCUT_CAMERA;
	}
	camera = cam;
	if( camera )
	{
		inCinematic = true;

		if( skipCinematic && camera->spawnArgs.GetBool( "disconnect" ) )
		{
			camera->spawnArgs.SetBool( "disconnect", false );
			cvarSystem->SetCVarFloat( "r_znear", 3.0f );
			cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "disconnect\n" );
			skipCinematic = false;
			return;
		}

		if( time > cinematicStopTime )
		{
			cinematicSkipTime = time + CINEMATIC_SKIP_DELAY;
		}

		// set r_znear so that transitioning into/out of the player's head doesn't clip through the view
		cvarSystem->SetCVarFloat( "r_znear", 1.0f );

		// hide all the player models
		for( i = 0; i < numClients; i++ )
		{
			if( entities[ i ] )
			{
				client = static_cast< idPlayer* >( entities[ i ] );
				client->EnterCinematic();
			}
		}

		if( !cam->spawnArgs.GetBool( "ignore_enemies" ) )
		{
			// kill any active monsters that are enemies of the player
			for( ent = spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
			{
				if( ent->IsCinematic() || ent->fl.isDormant )
				{
					// only kill entities that aren't needed for cinematics and aren't dormant
					continue;
				}

				if( ent->IsType( idAI::Type ) )
				{
					ai = static_cast<idAI*>( ent );
					if( !ai->GetEnemy() || !ai->IsActive() )
					{
						// no enemy, or inactive, so probably safe to ignore
						continue;
					}
				}
				else if( ent->IsType( idProjectile::Type ) )
				{
					// remove all projectiles
				}
				else if( ent->spawnArgs.GetBool( "cinematic_remove" ) )
				{
					// remove anything marked to be removed during cinematics
				}
				else
				{
					// ignore everything else
					continue;
				}

				// remove it
				DPrintf( "removing '%s' for cinematic\n", ent->GetName() );
				ent->PostEventMS( &EV_Remove, 0 );
			}
		}

	}
	else
	{
		inCinematic = false;
		cinematicStopTime = time + 1;

		// restore r_znear
		cvarSystem->SetCVarFloat( "r_znear", 3.0f );

		// show all the player models
		for( i = 0; i < numClients; i++ )
		{
			if( entities[ i ] )
			{
				idPlayer* client = static_cast< idPlayer* >( entities[ i ] );
				client->ExitCinematic();
			}
		}
	}
}

/*
=============
idGameLocal::GetCamera
=============
*/
idCamera* idGameLocal::GetCamera() const
{
	return camera;
}

/*
=============
idGameLocal::SkipCinematic
=============
*/
bool idGameLocal::SkipCinematic()
{
	if( camera )
	{
		if( camera->spawnArgs.GetBool( "disconnect" ) )
		{
			camera->spawnArgs.SetBool( "disconnect", false );
			cvarSystem->SetCVarFloat( "r_znear", 3.0f );
			cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "disconnect\n" );
			skipCinematic = false;
			return false;
		}

		if( camera->spawnArgs.GetBool( "instantSkip" ) )
		{
			camera->Stop();
			return false;
		}
	}

	soundSystem->SetMute( true );
	if( !skipCinematic )
	{
		skipCinematic = true;
		cinematicMaxSkipTime = gameLocal.time + SEC2MS( g_cinematicMaxSkipTime.GetFloat() );
		// SRS - Skip the remainder of the currently playing cinematic sound
		soundSystem->GetPlayingSoundWorld()->Skip( cinematicMaxSkipTime );
	}

	return true;
}
/*
=============
idGameLocal::SkipCinematicScene
=============
*/
bool idGameLocal::SkipCinematicScene()
{
	return SkipCinematic();
}
/*
=============
idGameLocal::CheckInCinematic
=============
*/
bool idGameLocal::CheckInCinematic()
{
	return inCinematic;
}

//puncho start - P2b.2.3b
/*
=============
GetSchemaKeys_r

A class's super first, then its own rows, so the chain's root lists first (idClass::CallSpawnFunc's order).
=============
*/
static void GetSchemaKeys_r( const idTypeInfo* c, idList<const schemaKey_t*>& keys )
{
	if( c->super != NULL )
	{
		GetSchemaKeys_r( c->super, keys );
	}
	for( int i = 0; i < c->numSchemaKeys; i++ )
	{
		keys.Append( &c->schemaKeys[i] );
	}
}

/*
=============
idGameLocal::GetSchemaKeys

The rows CLASS_SCHEMA_KEYS registered on each class of spawnclass's chain, the root first, each class's in list order.
=============
*/
bool idGameLocal::GetSchemaKeys( const char* spawnclass, idList<const schemaKey_t*>& keys ) const
{
	keys.SetNum( 0 );
	const idTypeInfo* type = idClass::GetClass( spawnclass );
	if( type == NULL )
	{
		return false;
	}
	GetSchemaKeys_r( type, keys );
	return true;
}
//puncho end
/*
======================
idGameLocal::SpreadLocations

Now that everything has been spawned, associate areas with location entities
======================
*/
void idGameLocal::SpreadLocations()
{
	idEntity* ent;

	// allocate the area table
	int	numAreas = gameRenderWorld->NumAreas();
	locationEntities = new( TAG_GAME ) idLocationEntity *[ numAreas ];
	memset( locationEntities, 0, numAreas * sizeof( *locationEntities ) );

	// for each location entity, make pointers from every area it touches
	for( ent = spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		if( !ent->IsType( idLocationEntity::Type ) )
		{
			continue;
		}
		idVec3	point = ent->spawnArgs.GetVector( "origin" );
		int areaNum = gameRenderWorld->PointInArea( point );
		if( areaNum < 0 )
		{
			Printf( "SpreadLocations: location '%s' is not in a valid area\n", ent->spawnArgs.GetString( "name" ) );
			continue;
		}
		if( areaNum >= numAreas )
		{
			Error( "idGameLocal::SpreadLocations: areaNum >= gameRenderWorld->NumAreas()" );
		}
		if( locationEntities[areaNum] )
		{
			Warning( "location entity '%s' overlaps '%s'", ent->spawnArgs.GetString( "name" ),
					 locationEntities[areaNum]->spawnArgs.GetString( "name" ) );
			continue;
		}
		locationEntities[areaNum] = static_cast<idLocationEntity*>( ent );

		// spread to all other connected areas
		for( int i = 0 ; i < numAreas ; i++ )
		{
			if( i == areaNum )
			{
				continue;
			}
			if( gameRenderWorld->AreasAreConnected( areaNum, i, PS_BLOCK_LOCATION ) )
			{
				locationEntities[i] = static_cast<idLocationEntity*>( ent );
			}
		}
	}
}

/*
===================
idGameLocal::LocationForPoint

The player checks the location each frame to update the HUD text display
May return NULL
===================
*/
idLocationEntity* idGameLocal::LocationForPoint( const idVec3& point )
{
	if( !locationEntities )
	{
		// before SpreadLocations() has been called
		return NULL;
	}

	int areaNum = gameRenderWorld->PointInArea( point );
	if( areaNum < 0 )
	{
		return NULL;
	}
	if( areaNum >= gameRenderWorld->NumAreas() )
	{
		Error( "idGameLocal::LocationForPoint: areaNum >= gameRenderWorld->NumAreas()" );
	}

	return locationEntities[ areaNum ];
}

/*
============
idGameLocal::SetPortalState
============
*/
void idGameLocal::SetPortalState( qhandle_t portal, int blockingBits )
{
	gameRenderWorld->SetPortalState( portal, blockingBits );
}

/*
============
idGameLocal::sortSpawnPoints
============
*/
int idGameLocal::sortSpawnPoints( const void* ptr1, const void* ptr2 )
{
	const spawnSpot_t* spot1 = static_cast<const spawnSpot_t*>( ptr1 );
	const spawnSpot_t* spot2 = static_cast<const spawnSpot_t*>( ptr2 );
	float diff;

	diff = spot1->dist - spot2->dist;
	if( diff < 0.0f )
	{
		return 1;
	}
	else if( diff > 0.0f )
	{
		return -1;
	}
	else
	{
		return 0;
	}
}

/*
===========
idGameLocal::RandomizeInitialSpawns
randomize the order of the initial spawns
prepare for a sequence of initial player spawns
============
*/
void idGameLocal::RandomizeInitialSpawns()
{
	spawnSpot_t	spot;
	int i, j;
	int k;

	idEntity* ent;

	if( !common->IsServer() )
	{
		return;
	}
	spawnSpots.Clear();
	initialSpots.Clear();
	teamSpawnSpots[0].Clear();
	teamSpawnSpots[1].Clear();
	teamInitialSpots[0].Clear();
	teamInitialSpots[1].Clear();

	spot.dist = 0.0f;
	spot.ent = FindEntityUsingDef( NULL, "info_player_deathmatch" );
	while( spot.ent )
	{
		spot.ent->spawnArgs.GetInt( "team", "-1", spot.team );

		if( mpGame.IsGametypeFlagBased() )  /* CTF */
		{
			if( spot.team == 0 || spot.team == 1 )
			{
				teamSpawnSpots[spot.team].Append( spot );
			}
			else
			{
				common->Warning( "info_player_deathmatch : invalid or no team attached to spawn point\n" );
			}
		}
		spawnSpots.Append( spot );
		if( spot.ent->spawnArgs.GetBool( "initial" ) )
		{
			if( mpGame.IsGametypeFlagBased() )  /* CTF */
			{
				assert( spot.team == 0 || spot.team == 1 );
				teamInitialSpots[ spot.team ].Append( spot.ent );
			}

			initialSpots.Append( spot.ent );
		}
		spot.ent = FindEntityUsingDef( spot.ent, "info_player_deathmatch" );
	}

	if( mpGame.IsGametypeFlagBased() )    /* CTF */
	{
		if( !teamSpawnSpots[0].Num() )
		{
			common->Warning( "red team : no info_player_deathmatch in map" );
		}
		if( !teamSpawnSpots[1].Num() )
		{
			common->Warning( "blue team : no info_player_deathmatch in map" );
		}

		if( !teamSpawnSpots[0].Num() || !teamSpawnSpots[1].Num() )
		{
			return;
		}
	}

	if( !spawnSpots.Num() )
	{
		common->Warning( "no info_player_deathmatch in map" );
		return;
	}

	if( mpGame.IsGametypeFlagBased() )    /* CTF */
	{
		common->Printf( "red team : %d spawns (%d initials)\n", teamSpawnSpots[ 0 ].Num(), teamInitialSpots[ 0 ].Num() );
		// if there are no initial spots in the map, consider they can all be used as initial
		if( !teamInitialSpots[ 0 ].Num() )
		{
			common->Warning( "red team : no info_player_deathmatch entities marked initial in map" );
			for( i = 0; i < teamSpawnSpots[ 0 ].Num(); i++ )
			{
				teamInitialSpots[ 0 ].Append( teamSpawnSpots[ 0 ][ i ].ent );
			}
		}

		common->Printf( "blue team : %d spawns (%d initials)\n", teamSpawnSpots[ 1 ].Num(), teamInitialSpots[ 1 ].Num() );
		// if there are no initial spots in the map, consider they can all be used as initial
		if( !teamInitialSpots[ 1 ].Num() )
		{
			common->Warning( "blue team : no info_player_deathmatch entities marked initial in map" );
			for( i = 0; i < teamSpawnSpots[ 1 ].Num(); i++ )
			{
				teamInitialSpots[ 1 ].Append( teamSpawnSpots[ 1 ][ i ].ent );
			}
		}
	}

	common->Printf( "%d spawns (%d initials)\n", spawnSpots.Num(), initialSpots.Num() );
	// if there are no initial spots in the map, consider they can all be used as initial
	if( !initialSpots.Num() )
	{
		common->Warning( "no info_player_deathmatch entities marked initial in map" );
		for( i = 0; i < spawnSpots.Num(); i++ )
		{
			initialSpots.Append( spawnSpots[ i ].ent );
		}
	}

	for( k = 0; k < 2; k++ )
	{
		for( i = 0; i < teamInitialSpots[ k ].Num(); i++ )
		{
			j = random.RandomInt( teamInitialSpots[ k ].Num() );
			ent = teamInitialSpots[ k ][ i ];
			teamInitialSpots[ k ][ i ] = teamInitialSpots[ k ][ j ];
			teamInitialSpots[ k ][ j ] = ent;
		}
	}

	for( i = 0; i < initialSpots.Num(); i++ )
	{
		j = random.RandomInt( initialSpots.Num() );
		ent = initialSpots[ i ];
		initialSpots[ i ] = initialSpots[ j ];
		initialSpots[ j ] = ent;
	}
	// reset the counter
	currentInitialSpot = 0;

	teamCurrentInitialSpot[0] = 0;
	teamCurrentInitialSpot[1] = 0;
}

/*
===========
idGameLocal::SelectInitialSpawnPoint
spectators are spawned randomly anywhere
in-game clients are spawned based on distance to active players (randomized on the first half)
upon map restart, initial spawns are used (randomized ordered list of spawns flagged "initial")
  if there are more players than initial spots, overflow to regular spawning
============
*/
idEntity* idGameLocal::SelectInitialSpawnPoint( idPlayer* player )
{
	int				i, j, which;
	spawnSpot_t		spot;
	idVec3			pos;
	float			dist;
	bool			alone;

	if( !common->IsMultiplayer() || !spawnSpots.Num() || ( mpGame.IsGametypeFlagBased() && ( !teamSpawnSpots[0].Num() || !teamSpawnSpots[1].Num() ) ) )    /* CTF */
	{
		spot.ent = FindEntityUsingDef( NULL, "info_player_start" );
		if( !spot.ent )
		{
			Error( "No info_player_start on map.\n" );
		}
		return spot.ent;
	}

	bool useInitialSpots = false;
	if( mpGame.IsGametypeFlagBased() )    /* CTF */
	{
		assert( player->team == 0 || player->team == 1 );
		useInitialSpots = player->useInitialSpawns && teamCurrentInitialSpot[ player->team ] < teamInitialSpots[ player->team ].Num();
	}
	else
	{
		useInitialSpots = player->useInitialSpawns && currentInitialSpot < initialSpots.Num();
	}

	if( player->spectating )
	{
		// plain random spot, don't bother
		return spawnSpots[ random.RandomInt( spawnSpots.Num() ) ].ent;
	}
	else if( useInitialSpots )
	{
		if( mpGame.IsGametypeFlagBased() )    /* CTF */
		{
			assert( player->team == 0 || player->team == 1 );
			player->useInitialSpawns = false;							// only use the initial spawn once
			return teamInitialSpots[ player->team ][ teamCurrentInitialSpot[ player->team ]++ ];
		}
		return initialSpots[ currentInitialSpot++ ];
	}
	else
	{
		// check if we are alone in map
		alone = true;
		for( j = 0; j < MAX_CLIENTS; j++ )
		{
			if( entities[ j ] && entities[ j ] != player )
			{
				alone = false;
				break;
			}
		}
		if( alone )
		{
			if( mpGame.IsGametypeFlagBased() )    /* CTF */
			{
				assert( player->team == 0 || player->team == 1 );
				return teamSpawnSpots[ player->team ][ random.RandomInt( teamSpawnSpots[ player->team ].Num() ) ].ent;
			}
			// don't do distance-based
			return spawnSpots[ random.RandomInt( spawnSpots.Num() ) ].ent;
		}

		if( mpGame.IsGametypeFlagBased() )    /* CTF */
		{
			// TODO : make as reusable method, same code as below
			int team = player->team;
			assert( team == 0 || team == 1 );

			// find the distance to the closest active player for each spawn spot
			for( i = 0; i < teamSpawnSpots[ team ].Num(); i++ )
			{
				pos = teamSpawnSpots[ team ][ i ].ent->GetPhysics()->GetOrigin();

				// skip initial spawn points for CTF
				if( teamSpawnSpots[ team ][ i ].ent->spawnArgs.GetBool( "initial" ) )
				{
					teamSpawnSpots[ team ][ i ].dist = 0.0f;
					continue;
				}

				teamSpawnSpots[ team ][ i ].dist = idMath::INFINITUM;

				for( j = 0; j < MAX_CLIENTS; j++ )
				{
					if( !entities[ j ] || !entities[ j ]->IsType( idPlayer::Type )
							|| entities[ j ] == player
							|| static_cast< idPlayer* >( entities[ j ] )->spectating )
					{
						continue;
					}

					dist = ( pos - entities[ j ]->GetPhysics()->GetOrigin() ).LengthSqr();
					if( dist < teamSpawnSpots[ team ][ i ].dist )
					{
						teamSpawnSpots[ team ][ i ].dist = dist;
					}
				}
			}

			// sort the list
			qsort( ( void* )teamSpawnSpots[ team ].Ptr(), teamSpawnSpots[ team ].Num(), sizeof( spawnSpot_t ), ( int ( * )( const void*, const void* ) )sortSpawnPoints );

			// choose a random one in the top half
			which = random.RandomInt( teamSpawnSpots[ team ].Num() / 2 );
			spot = teamSpawnSpots[ team ][ which ];
//			assert( teamSpawnSpots[ team ][ which ].dist != 0 );

			return spot.ent;
		}

		// find the distance to the closest active player for each spawn spot
		for( i = 0; i < spawnSpots.Num(); i++ )
		{
			pos = spawnSpots[ i ].ent->GetPhysics()->GetOrigin();
			spawnSpots[ i ].dist = idMath::INFINITUM;
			for( j = 0; j < MAX_CLIENTS; j++ )
			{
				if( !entities[ j ] || !entities[ j ]->IsType( idPlayer::Type )
						|| entities[ j ] == player
						|| static_cast< idPlayer* >( entities[ j ] )->spectating )
				{
					continue;
				}

				dist = ( pos - entities[ j ]->GetPhysics()->GetOrigin() ).LengthSqr();
				if( dist < spawnSpots[ i ].dist )
				{
					spawnSpots[ i ].dist = dist;
				}
			}
		}

		// sort the list
		qsort( ( void* )spawnSpots.Ptr(), spawnSpots.Num(), sizeof( spawnSpot_t ), ( int ( * )( const void*, const void* ) )sortSpawnPoints );

		// choose a random one in the top half
		which = random.RandomInt( spawnSpots.Num() / 2 );
		spot = spawnSpots[ which ];
	}
	return spot.ent;
}

/*
================
idGameLocal::SetGlobalMaterial
================
*/
void idGameLocal::SetGlobalMaterial( const idMaterial* mat )
{
	globalMaterial = mat;
}

/*
================
idGameLocal::GetGlobalMaterial
================
*/
const idMaterial* idGameLocal::GetGlobalMaterial()
{
	return globalMaterial;
}

/*
================
idGameLocal::GetSpawnId
================
*/
int idGameLocal::GetSpawnId( const idEntity* ent ) const
{
	return ( gameLocal.spawnIds[ ent->entityNumber ] << GENTITYNUM_BITS ) | ent->entityNumber;
}


/*
=================
idPlayer::SetPortalSkyEnt
=================
*/
void idGameLocal::SetPortalSkyEnt( idEntity* ent )
{
	portalSkyEnt = ent;
}

/*
=================
idPlayer::IsPortalSkyAcive
=================
*/
bool idGameLocal::IsPortalSkyAcive()
{
	return portalSkyActive;
}

/*
===========
idGameLocal::SelectTimeGroup
============
*/
void idGameLocal::SelectTimeGroup( int timeGroup )
{
	if( timeGroup )
	{
		fast.Get( time, previousTime, realClientTime );
	}
	else
	{
		slow.Get( time, previousTime, realClientTime );
	}

	selectedGroup = timeGroup;
}

/*
===========
idGameLocal::GetTimeGroupTime
============
*/
int idGameLocal::GetTimeGroupTime( int timeGroup )
{
	if( timeGroup )
	{
		return fast.time;
	}
	else
	{
		return slow.time;
	}
}

/*
===========
idGameLocal::ComputeSlowScale
============
*/
void idGameLocal::ComputeSlowScale()
{

	// check if we need to do a quick reset
	if( quickSlowmoReset )
	{
		quickSlowmoReset = false;

		// stop the sounds
		if( gameSoundWorld )
		{
			gameSoundWorld->SetSlowmoSpeed( 1.0f );
		}

		// stop the state
		slowmoState = SLOWMO_STATE_OFF;
		slowmoScale = 1.0f;
	}

	// check the player state
	idPlayer* player = GetLocalPlayer();
	bool powerupOn = false;

	if( player != NULL && player->PowerUpActive( HELLTIME ) )
	{
		powerupOn = true;
	}
	else if( g_enableSlowmo.GetBool() )
	{
		powerupOn = true;
	}

	// determine proper slowmo state
	if( powerupOn && slowmoState == SLOWMO_STATE_OFF )
	{
		slowmoState = SLOWMO_STATE_RAMPUP;

		if( gameSoundWorld )
		{
			gameSoundWorld->SetSlowmoSpeed( slowmoScale );
		}
	}
	else if( !powerupOn && slowmoState == SLOWMO_STATE_ON )
	{
		slowmoState = SLOWMO_STATE_RAMPDOWN;

		// play the stop sound
		if( player != NULL )
		{
			player->PlayHelltimeStopSound();
		}
	}

	// do any necessary ramping
	if( slowmoState == SLOWMO_STATE_RAMPUP )
	{
		float delta = ( 0.25f - slowmoScale );

		if( fabs( delta ) < g_slowmoStepRate.GetFloat() )
		{
			slowmoScale = 0.25f;
			slowmoState = SLOWMO_STATE_ON;
		}
		else
		{
			slowmoScale += delta * g_slowmoStepRate.GetFloat();
		}

		if( gameSoundWorld != NULL )
		{
			gameSoundWorld->SetSlowmoSpeed( slowmoScale );
		}
	}
	else if( slowmoState == SLOWMO_STATE_RAMPDOWN )
	{
		float delta = ( 1.0f - slowmoScale );

		if( fabs( delta ) < g_slowmoStepRate.GetFloat() )
		{
			slowmoScale = 1.0f;
			slowmoState = SLOWMO_STATE_OFF;
		}
		else
		{
			slowmoScale += delta * g_slowmoStepRate.GetFloat();
		}

		if( gameSoundWorld != NULL )
		{
			gameSoundWorld->SetSlowmoSpeed( slowmoScale );
		}
	}
}

/*
===========
idGameLocal::ResetSlowTimeVars
============
*/
void idGameLocal::ResetSlowTimeVars()
{
	slowmoScale			= 1.0f;
	slowmoState			= SLOWMO_STATE_OFF;

	fast.previousTime	= 0;
	fast.time			= 0;

	slow.previousTime	= 0;
	slow.time			= 0;
}

/*
===========
idGameLocal::QuickSlowmoReset
============
*/
void idGameLocal::QuickSlowmoReset()
{
	quickSlowmoReset = true;
}


/*
================
idGameLocal::GetClientStats
================
*/
void idGameLocal::GetClientStats( int clientNum, char* data, const int len )
{
	mpGame.PlayerStats( clientNum, data, len );
}

/*
================
idGameLocal::GetMPGameModes
================
*/
int idGameLocal::GetMPGameModes( const char** * gameModes, const char** * gameModesDisplay )
{
	return mpGame.GetGameModes( gameModes, gameModesDisplay );
}

/*
========================
idGameLocal::IsPDAOpen
========================
*/
bool idGameLocal::IsPDAOpen() const
{
	return GetLocalPlayer() && GetLocalPlayer()->objectiveSystemOpen;
}

/*
========================
idGameLocal::IsPlayerChatting
========================
*/
bool idGameLocal::IsPlayerChatting() const
{
	return GetLocalPlayer() && ( GetLocalPlayer()->isChatting > 0 ) && !GetLocalPlayer()->spectating;
}

/*
========================
idGameLocal::InhibitControls
========================
*/
bool idGameLocal::InhibitControls()
{
	return ( Shell_IsActive() || IsPDAOpen() || IsPlayerChatting() || ( common->IsMultiplayer() && mpGame.IsScoreboardActive() ) );
}

/*
===============================
idGameLocal::Leaderboards_Init
===============================
*/
void idGameLocal::Leaderboards_Init()
{
	LeaderboardLocal_Init();
}

/*
===============================
idGameLocal::Leaderboards_Shutdown
===============================
*/
void idGameLocal::Leaderboards_Shutdown()
{
	LeaderboardLocal_Shutdown();
}

/*
========================
idGameLocal::Shell_ClearRepeater
========================
*/
void idGameLocal::Shell_ClearRepeater()
{
	if( shellHandler != NULL )
	{
		shellHandler->ClearWidgetActionRepeater();
	}
}

/*
========================
idGameLocal::Shell_Init
========================
*/
void idGameLocal::Shell_Init( const char* filename, idSoundWorld* sw )
{
	if( shellHandler != NULL )
	{
		shellHandler->Initialize( filename, sw );
	}
}

/*
========================
idGameLocal::Shell_Init
========================
*/
void idGameLocal::Shell_Cleanup()
{
	if( shellHandler != NULL )
	{
		delete shellHandler;
		shellHandler = NULL;
	}

	mpGame.CleanupScoreboard();
}

/*
========================
idGameLocal::Shell_CreateMenu
========================
*/
void idGameLocal::Shell_CreateMenu( bool inGame )
{
	Shell_ResetMenu();

	if( shellHandler != NULL )
	{
		if( !inGame )
		{
			shellHandler->SetInGame( false );
			Shell_Init( "shell", common->MenuSW() );
		}
		else
		{
			shellHandler->SetInGame( true );
			if( common->IsMultiplayer() )
			{
				Shell_Init( "pause", common->SW() );
			}
			else
			{
				Shell_Init( "pause", common->MenuSW() );
			}
		}
	}
}

/*
========================
idGameLocal::Shell_ClosePause
========================
*/
void idGameLocal::Shell_ClosePause()
{
	if( shellHandler != NULL )
	{

		if( !common->IsMultiplayer() && GetLocalPlayer() && GetLocalPlayer()->health <= 0 )
		{
			return;
		}

		if( shellHandler->GetGameComplete() )
		{
			return;
		}

		shellHandler->SetNextScreen( SHELL_AREA_INVALID, MENU_TRANSITION_SIMPLE );
	}
}

/*
========================
idGameLocal::Shell_Show
========================
*/
void idGameLocal::Shell_Show( bool show )
{
	if( shellHandler != NULL )
	{
		shellHandler->ActivateMenu( show );
	}
}

/*
========================
idGameLocal::Shell_IsActive
========================
*/
bool idGameLocal::Shell_IsActive() const
{
	if( shellHandler != NULL )
	{
		return shellHandler->IsActive();
	}
	return false;
}

/*
========================
idGameLocal::Shell_HandleGuiEvent
========================
*/
bool idGameLocal::Shell_HandleGuiEvent( const sysEvent_t* sev )
{
	if( shellHandler != NULL )
	{
		return shellHandler->HandleGuiEvent( sev );
	}
	return false;
}

/*
========================
idGameLocal::Shell_Render
========================
*/
void idGameLocal::Shell_Render()
{
	if( shellHandler != NULL )
	{
		shellHandler->Update();
	}
}

/*
========================
idGameLocal::Shell_ResetMenu
========================
*/
void idGameLocal::Shell_ResetMenu()
{
	if( shellHandler != NULL )
	{
		delete shellHandler;
		shellHandler = new( TAG_SWF ) idMenuHandler_Shell();
	}
}

/*
=================
idGameLocal::Shell_SyncWithSession
=================
*/
void idGameLocal::Shell_SyncWithSession()
{
	if( shellHandler == NULL )
	{
		return;
	}
	switch( session->GetState() )
	{
#if defined( USE_DOOMCLASSIC)
		case idSession::PRESS_START:
			shellHandler->SetShellState( SHELL_STATE_PRESS_START );
			break;
#endif
		case idSession::INGAME:
			shellHandler->SetShellState( SHELL_STATE_PAUSED );
			break;
		case idSession::IDLE:
			shellHandler->SetShellState( SHELL_STATE_IDLE );
			break;
		case idSession::PARTY_LOBBY:
			shellHandler->SetShellState( SHELL_STATE_PARTY_LOBBY );
			break;
		case idSession::GAME_LOBBY:
			shellHandler->SetShellState( SHELL_STATE_GAME_LOBBY );
			break;
		case idSession::SEARCHING:
			shellHandler->SetShellState( SHELL_STATE_SEARCHING );
			break;
		case idSession::LOADING:
			shellHandler->SetShellState( SHELL_STATE_LOADING );
			break;
		case idSession::CONNECTING:
			shellHandler->SetShellState( SHELL_STATE_CONNECTING );
			break;
		case idSession::BUSY:
			shellHandler->SetShellState( SHELL_STATE_BUSY );
			break;
	}
}

void idGameLocal::Shell_SetGameComplete()
{
	if( shellHandler != NULL )
	{
		shellHandler->SetGameComplete();
		Shell_Show( true );
	}
}

/*
========================
idGameLocal::Shell_SetState_GameLobby
========================
*/
void idGameLocal::Shell_UpdateSavedGames()
{
	if( shellHandler != NULL )
	{
		shellHandler->UpdateSavedGames();
	}
}

/*
========================
idGameLocal::Shell_SetCanContinue
========================
*/
void idGameLocal::Shell_SetCanContinue( bool valid )
{
	if( shellHandler != NULL )
	{
		shellHandler->SetCanContinue( valid );
	}
}

/*
========================
idGameLocal::Shell_SetState_GameLobby
========================
*/
void idGameLocal::Shell_UpdateClientCountdown( int countdown )
{
	if( shellHandler != NULL )
	{
		shellHandler->SetTimeRemaining( countdown );
	}
}

/*
========================
idGameLocal::Shell_SetState_GameLobby
========================
*/
void idGameLocal::Shell_UpdateLeaderboard( const idLeaderboardCallback* callback )
{
	if( shellHandler != NULL )
	{
		shellHandler->UpdateLeaderboard( callback );
	}
}

/*
========================
idGameLocal::SimulateProjectiles
========================
*/
bool idGameLocal::SimulateProjectiles()
{
	bool moreProjectiles = false;
	// Simulate projectiles
	for( int i = 0; i < idProjectile::MAX_SIMULATED_PROJECTILES; i++ )
	{
		if( idProjectile::projectilesToSimulate[i].projectile != NULL )
		{
			const int startTime = idProjectile::projectilesToSimulate[i].startTime;
			const int startFrame = MSEC_TO_FRAME_FLOOR( startTime );
			const int endFrame = startFrame + 1;
			const int endTime = FRAME_TO_MSEC( endFrame );

			idProjectile::projectilesToSimulate[i].projectile->SimulateProjectileFrame( endTime - startTime, endTime );

			if( idProjectile::projectilesToSimulate[i].projectile != NULL )
			{
				if( endTime >= previousServerTime )
				{
					idProjectile::projectilesToSimulate[i].projectile->PostSimulate( endTime );
					idProjectile::projectilesToSimulate[i].startTime = 0;
					idProjectile::projectilesToSimulate[i].projectile = NULL;
				}
				else
				{
					idProjectile::projectilesToSimulate[i].startTime = endTime;
					moreProjectiles = true;
				}
			}
		}
	}

	return moreProjectiles;
}

bool idGameLocal::RefusesMapWithPeers() const
{
	return net_refuseMapWithPeers.GetBool();
}

/*
================
Game_ClearDynamicEmitterState

Clears stale emitter fields (and forced shadow override) when a previously
upgraded dynamic light falls back to legacy rendering or a refused material.
================
*/
static void Game_ClearDynamicEmitterState( renderLight_t& rl )
{
	if( rl.emitter.enabled )
	{
		memset( &rl.emitter, 0, sizeof( rl.emitter ) );
		rl.forceShadows = false;
	}
	rl.dynamicShadowFlags = RL_DYNSHADOW_NONE;
}

/*
================
Game_ComputeSpotBeamFrame

Computes the local orthonormal frame rotating joint-space projected frustum axes
into emitter +X forward, along with range and clamped horizontal/vertical angles.
================
*/
bool Game_ComputeSpotBeamFrame( const idVec3& target, const idVec3& right, const idVec3& up, idMat3& outBeamFrame, float& outRange, float& outConeH, float& outConeV )
{
	outBeamFrame.Identity();
	outRange = 1280.0f;
	outConeH = 60.0f;
	outConeV = 60.0f;

	const float targetLen = target.Length();
	if( targetLen < 1e-3f )
	{
		return false;
	}

	outRange = Max( targetLen, 16.0f );
	const idVec3 n = target / targetLen;
	const idVec3 rightPerp = right - n * ( right * n );
	const idVec3 upPerp = up - n * ( up * n );

	idVec3 left = -rightPerp;
	if( left.LengthSqr() < 1e-6f )
	{
		if( upPerp.LengthSqr() >= 1e-6f )
		{
			left = upPerp.Cross( n );
		}
		if( left.LengthSqr() < 1e-6f )
		{
			idVec3 unusedUp;
			n.OrthogonalBasis( left, unusedUp );
		}
	}
	left.Normalize();
	outBeamFrame = idMat3( n, left, n.Cross( left ) );
	outConeH = idMath::ClampFloat( 1.0f, 120.0f, RAD2DEG( 2.0f * idMath::ATan( rightPerp.Length() / targetLen ) ) );
	outConeV = idMath::ClampFloat( 1.0f, 120.0f, RAD2DEG( 2.0f * idMath::ATan( upPerp.Length() / targetLen ) ) );
	return true;
}

/*
================
Game_ConfigureDynamicOmniEmitter

Upgrades a dynamic game light to an EM_OMNI emitter when g_dynamicEmitterLights
is enabled and the material is not fog/blend/ambient. Clears any stale emitter
state when disabled, refused, or zero-range, and returns true if active.
================
*/
bool Game_ConfigureDynamicOmniEmitter( renderLight_t& rl, float sizeFraction, bool castShadows )
{
	if( !g_dynamicEmitterLights.GetBool() || EM_TextureMaterialRefused( rl.shader ) )
	{
		Game_ClearDynamicEmitterState( rl );
		return false;
	}
	const float range = EM_Range( rl.lightRadius );
	if( !( range > 0.0f ) )
	{
		Game_ClearDynamicEmitterState( rl );
		return false;
	}
	const bool spectrum = ( rl.shader != NULL && rl.shader->Spectrum() );
	rl.pointLight = true;
	rl.noShadows = !castShadows || spectrum;
	rl.forceShadows = castShadows && !spectrum;
	rl.volumetricMode = 0;

	memset( &rl.emitter, 0, sizeof( rl.emitter ) );
	rl.emitter.enabled = true;
	rl.emitter.shape = EM_OMNI;
	rl.emitter.falloff = EMF_INVSQUARE;
	rl.emitter.size = Max( range * sizeFraction, 1.0f );
	rl.emitter.start = 0.0f;
	rl.emitter.coneH = 60.0f;
	rl.emitter.coneV = 60.0f;
	rl.emitter.tanHalfH = 0.577350259f;
	rl.emitter.tanHalfV = 0.577350259f;
	rl.emitter.penumbra = 0.2f;
	rl.emitter.squareness = 2.0f;
	rl.emitter.patternScale = 1.0f;
	rl.emitter.effectSpeed = 1.0f;
	rl.emitter.effectAmount = 1.0f;
	rl.emitter.energyClamp = false;
	rl.emitter.textureMode = ( rl.shader != NULL ) ? EMT_COLOR : EMT_OWN;
	return true;
}

/*
================
Game_ConfigureDynamicSpotEmitter

Converts a legacy projected light frustum (target/right/up in joint space) to a
shadow-casting EM_SPOT emitter along +X, returning the local beam rotation frame.
Returns true if configured as an emitter, false if disabled or material refused.
================
*/
bool Game_ConfigureDynamicSpotEmitter( renderLight_t& rl, const idVec3& target, const idVec3& right, const idVec3& up, idMat3& outBeamFrame, float sizeFraction, float penumbra, float opticalStrength )
{
	outBeamFrame.Identity();
	if( !g_dynamicEmitterLights.GetBool() || EM_TextureMaterialRefused( rl.shader ) )
	{
		Game_ClearDynamicEmitterState( rl );
		return false;
	}

	float range = 1280.0f;
	float coneH = 60.0f;
	float coneV = 60.0f;
	Game_ComputeSpotBeamFrame( target, right, up, outBeamFrame, range, coneH, coneV );
	const float tanHalfH = idMath::Tan( DEG2RAD( coneH * 0.5f ) );
	const float tanHalfV = idMath::Tan( DEG2RAD( coneV * 0.5f ) );
	const bool spectrum = ( rl.shader != NULL && rl.shader->Spectrum() );

	rl.pointLight = false;
	rl.noShadows = spectrum;
	rl.forceShadows = !spectrum;
	rl.volumetricMode = 0;
	rl.lightRadius.Set( range, range, range );
	rl.target.Set( range, 0.0f, 0.0f );
	rl.right.Set( 0.0f, -range * tanHalfH, 0.0f );
	rl.up.Set( 0.0f, 0.0f, range * tanHalfV );
	rl.end = rl.target;
	rl.start.Zero();

	memset( &rl.emitter, 0, sizeof( rl.emitter ) );
	rl.emitter.enabled = true;
	rl.emitter.shape = EM_SPOT;
	rl.emitter.falloff = EMF_INVSQUARE;
	rl.emitter.size = Max( range * sizeFraction, 1.0f );
	rl.emitter.start = 0.0f;
	rl.emitter.coneH = coneH;
	rl.emitter.coneV = coneV;
	rl.emitter.tanHalfH = tanHalfH;
	rl.emitter.tanHalfV = tanHalfV;
	rl.emitter.penumbra = idMath::ClampFloat( 0.0f, 1.0f, penumbra );
	rl.emitter.squareness = 2.0f;
	if( opticalStrength > 0.0f && g_flashlightOpticalPattern.GetBool() )
	{
		rl.emitter.pattern = EMP_OPTICAL;
		rl.emitter.patternStrength = idMath::ClampFloat( 0.0f, 1.0f, opticalStrength );
	}
	rl.emitter.patternScale = 1.0f;
	rl.emitter.effectSpeed = 1.0f;
	rl.emitter.effectAmount = 1.0f;
	rl.emitter.energyClamp = false;
	rl.emitter.textureMode = ( rl.shader != NULL ) ? EMT_COLOR : EMT_OWN;
	return true;
}

// ============================================================================
// WP-AD5: Dynamically Sized Persistent 64u OBB Prop Grid & Settle-Triggered
//         Two-Tier Dynamic Obstacle Overlay
// ============================================================================

static const int	AI_PROP_MAX_CELLS_PER_PROP	= 4096;
static const float	AI_PROP_AUTO_MAX_SPAN		= 512.0f;	// Fable M8: compact auto static prop cap (override with aas_obstacle 1 / ai_obstacle_tier)
static const float	AI_PROP_MAX_ABS_COORD		= 1048576.0f;	// Carbon MINOR-3: integer-overflow guard for cell coord conversion
static const int	AI_DYNOBS_TIER2A_BUDGET		= 32;
static const float	AI_DYNOBS_JITTER_DEADBAND	= 4.0f;
static const float	AI_DYNOBS_WAKE_DEADBAND_2A	= 8.0f;
static const float	AI_DYNOBS_WAKE_DEADBAND_2B	= 18.0f;

static ID_INLINE bool ObsIsFiniteFloat( const float v )
{
	return ( v >= -AI_PROP_MAX_ABS_COORD && v <= AI_PROP_MAX_ABS_COORD );
}

static ID_INLINE int ObsEntityTime( const idEntity* ent )
{
	return ( ent != NULL && ent->GetTimeGroup() == TIME_GROUP2 ) ? gameLocal.fast.time : gameLocal.time;
}

struct obs2DOBB_t
{
	idVec2	center;
	idVec2	axisX;
	idVec2	axisY;
	idVec2	halfExtents;
	float	zMin;
	float	zMax;
	float	radius;
};

struct obsScopedRebuildGuard_t
{
	bool& flag;
	explicit obsScopedRebuildGuard_t( bool& f ) : flag( f ) { flag = true; }
	~obsScopedRebuildGuard_t() { flag = false; }
private:
	obsScopedRebuildGuard_t( const obsScopedRebuildGuard_t& );
	obsScopedRebuildGuard_t& operator=( const obsScopedRebuildGuard_t& );
};

/*
================
ObsSpawnGenForEntity
================
*/
static ID_INLINE uint16 ObsSpawnGenForEntity( const int entNum )
{
	if( entNum < 0 || entNum >= MAX_GENTITIES )
	{
		return 0;
	}
	const int sid = gameLocal.spawnIds[entNum];
	return ( sid > 0 ) ? ( uint16 )( sid & 0xFFFF ) : 0;
}

/*
================
ObsPropCellCoord
================
*/
static ID_INLINE int ObsPropCellCoord( const float coord )
{
	return idMath::Ftoi( idMath::Floor( coord * ( 1.0f / AI_PROP_CELL_SIZE ) ) );
}

/*
================
ObsPropCellBucket
================
*/
static ID_INLINE int ObsPropCellBucket( const int cellX, const int cellY, const int mask )
{
	const uint32 h = ( ( uint32 )cellX * 73856093u ) ^ ( ( uint32 )cellY * 19349663u );
	return ( int )( h & ( uint32 )mask );
}

/*
================
ObsExtract2DOBB

  Projects an oriented 3D bounding box onto the horizontal XY plane without
  degenerating when the entity is pitched or rolled on its side.
================
*/
static bool ObsExtract2DOBB( const idBounds& localBounds, const idVec3& origin, const idMat3& axis, obs2DOBB_t& out )
{
	if( localBounds.IsCleared() )
	{
		return false;
	}
	const idVec3 localCenter = ( localBounds[0] + localBounds[1] ) * 0.5f;
	const idVec3 localHalf = localBounds[1] - localCenter;
	if( localHalf.x < 0.0f || localHalf.y < 0.0f || localHalf.z < 0.0f )
	{
		return false;
	}

	const idVec3 worldCenter = origin + localCenter * axis;
	const idVec3 e0 = axis[0] * localHalf.x;
	const idVec3 e1 = axis[1] * localHalf.y;
	const idVec3 e2 = axis[2] * localHalf.z;

	const idVec2 v0( e0.x, e0.y );
	const idVec2 v1( e1.x, e1.y );
	const idVec2 v2( e2.x, e2.y );

	const float l0 = v0.LengthSqr();
	const float l1 = v1.LengthSqr();
	const float l2 = v2.LengthSqr();

	idVec2 best = v0;
	float bestLenSqr = l0;
	if( l1 > bestLenSqr )
	{
		best = v1;
		bestLenSqr = l1;
	}
	if( l2 > bestLenSqr )
	{
		best = v2;
		bestLenSqr = l2;
	}

	if( bestLenSqr > 1e-8f )
	{
		out.axisX = best * idMath::InvSqrt( bestLenSqr );
	}
	else
	{
		out.axisX.Set( 1.0f, 0.0f );
	}
	out.axisY.Set( -out.axisX.y, out.axisX.x );

	const float hx = idMath::Fabs( v0 * out.axisX ) + idMath::Fabs( v1 * out.axisX ) + idMath::Fabs( v2 * out.axisX );
	const float hy = idMath::Fabs( v0 * out.axisY ) + idMath::Fabs( v1 * out.axisY ) + idMath::Fabs( v2 * out.axisY );
	const float hz = idMath::Fabs( e0.z ) + idMath::Fabs( e1.z ) + idMath::Fabs( e2.z );

	out.center.Set( worldCenter.x, worldCenter.y );
	out.halfExtents.Set( hx, hy );
	out.zMin = worldCenter.z - hz;
	out.zMax = worldCenter.z + hz;
	out.radius = idMath::Sqrt( hx * hx + hy * hy );
	return true;
}

/*
================
ObsMaxBoundsDelta
================
*/
static float ObsMaxBoundsDelta( const idBounds& a, const idBounds& b )
{
	const float d0 = Max3( idMath::Fabs( a[0].x - b[0].x ), idMath::Fabs( a[0].y - b[0].y ), idMath::Fabs( a[0].z - b[0].z ) );
	const float d1 = Max3( idMath::Fabs( a[1].x - b[1].x ), idMath::Fabs( a[1].y - b[1].y ), idMath::Fabs( a[1].z - b[1].z ) );
	return Max( d0, d1 );
}

/*
================
ObsGetEntityAbsBounds
================
*/
static idBounds ObsGetEntityAbsBounds( const idEntity* ent )
{
	idBounds empty;
	empty.Clear();
	if( ent == NULL )
	{
		return empty;
	}
	const idPhysics* phys = ent->GetPhysics();
	if( phys == NULL )
	{
		return empty;
	}
	if( ent->IsType( idBrittleFracture::Type ) ||
		( ent->IsType( idFuncDestruct::Type ) && !static_cast<const idFuncDestruct*>( ent )->IsDynamicVessel() ) )
	{
		return phys->GetAbsBounds( -1 );
	}
	const idClipModel* cm = phys->GetClipModel( 0 );
	if( cm == NULL )
	{
		return empty;
	}
	return cm->GetAbsBounds();
}

/*
================
ObsIsOutsideWorld

  Matches idPhysics_Base::IsOutsideWorld() without requiring protected physics access.
================
*/
static bool ObsIsOutsideWorld( const idEntity* ent )
{
	const idBounds absBounds = ObsGetEntityAbsBounds( ent );
	if( absBounds.IsCleared() )
	{
		return true;
	}
	return !gameLocal.clip.GetWorldBounds().Expand( 128.0f ).IntersectsBounds( absBounds );
}

#if !defined( ID_RETAIL )
static void ObsTest_Reset();
#endif

/*
================
idGameLocal::InitPropGrid
================
*/
void idGameLocal::InitPropGrid( int expectedProps )
{
	const int targetBuckets = idMath::CeilPowerOfTwo( Max( AI_PROP_GRID_MIN_BUCKETS, expectedProps / 2 ) );
	aiPropGridCells.SetNum( targetBuckets );
	for( int i = 0; i < targetBuckets; i++ )
	{
		aiPropGridCells[i] = -1;
	}
	aiPropGridMask = targetBuckets - 1;
	aiPropObstacles.SetNum( 0 );
	aiPropCellNodes.SetNum( 0 );
	aiPropFreeSlots.SetNum( 0 );
	aiPropFreeNodes.SetNum( 0 );
	aiPropObstacles.SetGranularity( 256 );
	aiPropCellNodes.SetGranularity( 512 );
	aiPropFreeSlots.SetGranularity( 128 );
	aiPropFreeNodes.SetGranularity( 256 );
	if( expectedProps > 0 )
	{
		aiPropObstacles.AssureSize( expectedProps );
		aiPropObstacles.SetNum( 0 );
		aiPropCellNodes.AssureSize( expectedProps * 2 );
		aiPropCellNodes.SetNum( 0 );
	}
	numActivePropObstacles = 0;
	aiPropGridMaxRadius = 0.0f;
}

/*
================
idGameLocal::RehashPropGrid
================
*/
void idGameLocal::RehashPropGrid( int newBucketCount )
{
	const int targetBuckets = idMath::CeilPowerOfTwo( Max( AI_PROP_GRID_MIN_BUCKETS, newBucketCount ) );
	aiPropGridCells.SetNum( targetBuckets );
	for( int i = 0; i < targetBuckets; i++ )
	{
		aiPropGridCells[i] = -1;
	}
	aiPropGridMask = targetBuckets - 1;

	for( int p = 0; p < aiPropObstacles.Num(); p++ )
	{
		if( !aiPropObstacles[p].active )
		{
			continue;
		}
		int nodeIdx = aiPropObstacles[p].firstNode;
		while( nodeIdx >= 0 )
		{
			aiPropCellNode_t& node = aiPropCellNodes[nodeIdx];
			const int bucket = ObsPropCellBucket( node.cellX, node.cellY, aiPropGridMask );
			const int oldHead = aiPropGridCells[bucket];
			node.prevInBucket = -1;
			node.nextInBucket = oldHead;
			if( oldHead >= 0 )
			{
				aiPropCellNodes[oldHead].prevInBucket = nodeIdx;
			}
			aiPropGridCells[bucket] = nodeIdx;
			nodeIdx = node.nextForProp;
		}
	}
}

/*
================
idGameLocal::RegisterStaticPropRow
================
*/
int idGameLocal::RegisterStaticPropRow( int entityNumber, const idBounds& localBounds, const idVec3& origin, const idMat3& axis, uint8 propFlags )
{
	obs2DOBB_t obb;
	if( !ObsExtract2DOBB( localBounds, origin, axis, obb ) )
	{
		return -1;
	}
	if( Max( obb.halfExtents.x, obb.halfExtents.y ) < 0.5f )
	{
		return -1;
	}

	const float aabbHalfX = idMath::Fabs( obb.axisX.x ) * obb.halfExtents.x + idMath::Fabs( obb.axisY.x ) * obb.halfExtents.y;
	const float aabbHalfY = idMath::Fabs( obb.axisX.y ) * obb.halfExtents.x + idMath::Fabs( obb.axisY.y ) * obb.halfExtents.y;
	// Carbon MINOR-3: reject non-finite or astronomical coordinates before integer cell conversion
	if( !ObsIsFiniteFloat( obb.center.x ) || !ObsIsFiniteFloat( obb.center.y )
		|| !ObsIsFiniteFloat( aabbHalfX ) || !ObsIsFiniteFloat( aabbHalfY )
		|| idMath::Fabs( obb.center.x ) + aabbHalfX > AI_PROP_MAX_ABS_COORD
		|| idMath::Fabs( obb.center.y ) + aabbHalfY > AI_PROP_MAX_ABS_COORD )
	{
		return -1;
	}

	const int cellX0 = ObsPropCellCoord( obb.center.x - aabbHalfX );
	const int cellY0 = ObsPropCellCoord( obb.center.y - aabbHalfY );
	const int cellX1 = ObsPropCellCoord( obb.center.x + aabbHalfX );
	const int cellY1 = ObsPropCellCoord( obb.center.y + aabbHalfY );

	const int64 spanX = ( int64 )cellX1 - ( int64 )cellX0 + 1;
	const int64 spanY = ( int64 )cellY1 - ( int64 )cellY0 + 1;
	if( spanX <= 0 || spanY <= 0 || spanX > AI_PROP_MAX_CELLS_PER_PROP || spanY > AI_PROP_MAX_CELLS_PER_PROP || spanX * spanY > AI_PROP_MAX_CELLS_PER_PROP )
	{
		return -1;
	}

	if( aiPropGridCells.Num() == 0 )
	{
		InitPropGrid( 0 );
	}
	else
	{
		const int activeNodes = aiPropCellNodes.Num() - aiPropFreeNodes.Num();
		if( numActivePropObstacles >= aiPropGridCells.Num() * 2 || activeNodes >= aiPropGridCells.Num() * 4 )
		{
			RehashPropGrid( aiPropGridCells.Num() * 2 );
		}
	}

	int slot = -1;
	if( aiPropFreeSlots.Num() > 0 )
	{
		slot = aiPropFreeSlots[aiPropFreeSlots.Num() - 1];
		aiPropFreeSlots.SetNum( aiPropFreeSlots.Num() - 1 );
	}
	else
	{
		slot = aiPropObstacles.Num();
		aiPropObstacle_t emptyProp;
		memset( &emptyProp, 0, sizeof( emptyProp ) );
		aiPropObstacles.Append( emptyProp );
	}

	{
		aiPropObstacle_t& pr = aiPropObstacles[slot];
		pr.center = obb.center;
		pr.axisX = obb.axisX;
		pr.axisY = obb.axisY;
		pr.halfExtents = obb.halfExtents;
		pr.zMin = obb.zMin;
		pr.zMax = obb.zMax;
		pr.radius = obb.radius;
		pr.entityNumber = entityNumber;
		pr.cellX0 = cellX0;
		pr.cellY0 = cellY0;
		pr.cellX1 = cellX1;
		pr.cellY1 = cellY1;
		pr.firstNode = -1;
		pr.active = 1;
		pr.flags = propFlags;
		pr.pad = 0;
	}

	int firstNode = -1;
	for( int cy = cellY0; cy <= cellY1; cy++ )
	{
		for( int cx = cellX0; cx <= cellX1; cx++ )
		{
			int nodeIdx = -1;
			if( aiPropFreeNodes.Num() > 0 )
			{
				nodeIdx = aiPropFreeNodes[aiPropFreeNodes.Num() - 1];
				aiPropFreeNodes.SetNum( aiPropFreeNodes.Num() - 1 );
			}
			else
			{
				nodeIdx = aiPropCellNodes.Num();
				aiPropCellNode_t emptyNode;
				emptyNode.propIndex = -1;
				emptyNode.cellX = 0;
				emptyNode.cellY = 0;
				emptyNode.nextInBucket = -1;
				emptyNode.prevInBucket = -1;
				emptyNode.nextForProp = -1;
				aiPropCellNodes.Append( emptyNode );
			}

			const int bucket = ObsPropCellBucket( cx, cy, aiPropGridMask );
			const int oldHead = aiPropGridCells[bucket];

			aiPropCellNode_t& node = aiPropCellNodes[nodeIdx];
			node.propIndex = slot;
			node.cellX = cx;
			node.cellY = cy;
			node.prevInBucket = -1;
			node.nextInBucket = oldHead;
			node.nextForProp = firstNode;

			if( oldHead >= 0 )
			{
				aiPropCellNodes[oldHead].prevInBucket = nodeIdx;
			}
			aiPropGridCells[bucket] = nodeIdx;
			firstNode = nodeIdx;
		}
	}

	aiPropObstacles[slot].firstNode = firstNode;
	aiPropGridMaxRadius = Max( aiPropGridMaxRadius, obb.radius );
	numActivePropObstacles++;
	return slot;
}

/*
================
idGameLocal::UnregisterPropObstacle
================
*/
void idGameLocal::UnregisterPropObstacle( int slot )
{
	if( slot < 0 || slot >= aiPropObstacles.Num() || !aiPropObstacles[slot].active )
	{
		return;
	}

	int nodeIdx = aiPropObstacles[slot].firstNode;
	while( nodeIdx >= 0 )
	{
		aiPropCellNode_t& node = aiPropCellNodes[nodeIdx];
		const int nextForProp = node.nextForProp;
		const int prevInBucket = node.prevInBucket;
		const int nextInBucket = node.nextInBucket;

		if( prevInBucket >= 0 )
		{
			aiPropCellNodes[prevInBucket].nextInBucket = nextInBucket;
		}
		else if( aiPropGridCells.Num() > 0 )
		{
			const int bucket = ObsPropCellBucket( node.cellX, node.cellY, aiPropGridMask );
			if( aiPropGridCells[bucket] == nodeIdx )
			{
				aiPropGridCells[bucket] = nextInBucket;
			}
		}

		if( nextInBucket >= 0 )
		{
			aiPropCellNodes[nextInBucket].prevInBucket = prevInBucket;
		}

		node.propIndex = -1;
		node.prevInBucket = -1;
		node.nextInBucket = -1;
		node.nextForProp = -1;
		aiPropFreeNodes.Append( nodeIdx );
		nodeIdx = nextForProp;
	}

	const float removedRadius = aiPropObstacles[slot].radius;
	aiPropObstacles[slot].active = 0;
	aiPropObstacles[slot].firstNode = -1;
	aiPropObstacles[slot].entityNumber = -1;
	aiPropFreeSlots.Append( slot );

	numActivePropObstacles--;
	if( numActivePropObstacles <= 0 )
	{
		numActivePropObstacles = 0;
		aiPropGridMaxRadius = 0.0f;
	}
	else if( removedRadius >= aiPropGridMaxRadius - 0.01f )
	{
		// Fable m2: shrink max radius when the largest prop is removed
		float newMax = 0.0f;
		for( int i = 0; i < aiPropObstacles.Num(); i++ )
		{
			if( aiPropObstacles[i].active && aiPropObstacles[i].radius > newMax )
			{
				newMax = aiPropObstacles[i].radius;
			}
		}
		aiPropGridMaxRadius = newMax;
	}
}

/*
================
idGameLocal::GatherPropObstacles
================
*/
int idGameLocal::GatherPropObstacles( const idVec2& minXY, const idVec2& maxXY, int* indices, int maxIndices ) const
{
	if( indices == NULL || maxIndices <= 0 || aiPropGridCells.Num() == 0 || numActivePropObstacles == 0 )
	{
		return 0;
	}

	const int qX0 = ObsPropCellCoord( Min( minXY.x, maxXY.x ) );
	const int qY0 = ObsPropCellCoord( Min( minXY.y, maxXY.y ) );
	const int qX1 = ObsPropCellCoord( Max( minXY.x, maxXY.x ) );
	const int qY1 = ObsPropCellCoord( Max( minXY.y, maxXY.y ) );

	int count = 0;
	for( int cy = qY0; cy <= qY1; cy++ )
	{
		for( int cx = qX0; cx <= qX1; cx++ )
		{
			const int bucket = ObsPropCellBucket( cx, cy, aiPropGridMask );
			for( int nodeIdx = aiPropGridCells[bucket]; nodeIdx >= 0; nodeIdx = aiPropCellNodes[nodeIdx].nextInBucket )
			{
				const aiPropCellNode_t& node = aiPropCellNodes[nodeIdx];
				if( node.cellX != cx || node.cellY != cy )
				{
					continue;
				}
				const int propIdx = node.propIndex;
				if( propIdx < 0 || propIdx >= aiPropObstacles.Num() )
				{
					continue;
				}
				const aiPropObstacle_t& pr = aiPropObstacles[propIdx];
				if( !pr.active )
				{
					continue;
				}
				// O(1) deduplication: emit only at the unique minimum corner of (prop cells intersect query cells)
				if( cx != Max( pr.cellX0, qX0 ) || cy != Max( pr.cellY0, qY0 ) )
				{
					continue;
				}
				indices[count++] = propIdx;
				if( count >= maxIndices )
				{
					return count;
				}
			}
		}
	}
	return count;
}

/*
================
idGameLocal::RegisterEntityInPropGrid
================
*/
int idGameLocal::RegisterEntityInPropGrid( const idEntity* ent, uint8 propFlags )
{
	if( ent == NULL )
	{
		return -1;
	}
	const idPhysics* phys = ent->GetPhysics();
	if( phys == NULL )
	{
		return -1;
	}
	if( ent->IsType( idBrittleFracture::Type ) ||
		( ent->IsType( idFuncDestruct::Type ) && !static_cast<const idFuncDestruct*>( ent )->IsDynamicVessel() ) )
	{
		const idBounds absBounds = phys->GetAbsBounds( -1 );
		if( absBounds.IsCleared() )
		{
			return -1;
		}
		return RegisterStaticPropRow( ent->entityNumber, absBounds, vec3_origin, mat3_identity, propFlags );
	}
	const idClipModel* cm = phys->GetClipModel( 0 );
	if( cm == NULL )
	{
		return -1;
	}
	return RegisterStaticPropRow( ent->entityNumber, cm->GetBounds(), cm->GetOrigin(), cm->GetAxis(), propFlags );
}

/*
================
ObsIsArchPassThroughClipModel

  Sweeps an AI-sized corridor box along both horizontal OBB axes to detect
  hollow doorways, arches, and gantries whose bounding box spans an open lane.
  Shared by both idEntity* (idStaticEntity) and WP-AD8 compact staticPropRows.
================
*/
static bool ObsIsArchPassThroughClipModel( idGameLocal& game, const idClipModel* cm, int ownerEntNum, bool forceObstacle )
{
	if( forceObstacle )
	{
		return false;
	}
	if( cm == NULL || !cm->IsEnabled() || ( cm->GetContents() & CONTENTS_SOLID ) == 0 )
	{
		return false;
	}

	obs2DOBB_t obb;
	if( !ObsExtract2DOBB( cm->GetBounds(), cm->GetOrigin(), cm->GetAxis(), obb ) )
	{
		return false;
	}

	// Fable M2: size corridor box from smallest loaded AAS settings (fallback: stock aas48 48x48x82, step 18)
	float agentHalfW = 24.0f;
	float stepH = 18.0f;
	float agentH = 82.0f;
	bool foundAAS = false;
	const int numAAS = game.NumAAS();
	for( int a = 0; a < numAAS; a++ )
	{
		const idAAS* aas = game.GetAAS( a );
		if( aas != NULL && aas->GetSettings() != NULL )
		{
			const idAASSettings* settings = aas->GetSettings();
			const idBounds& bb = settings->boundingBoxes[0];
			const float hw = Max( Max( -bb[0].x, bb[1].x ), Max( -bb[0].y, bb[1].y ) );
			const float h = bb[1].z - bb[0].z;
			if( hw > 0.0f && h > 0.0f && ( !foundAAS || hw < agentHalfW ) )
			{
				agentHalfW = hw;
				stepH = Max( 1.0f, settings->maxStepHeight );
				agentH = h;
				foundAAS = true;
			}
		}
	}
	const float corridorH = Max( 32.0f, agentH - stepH );

	// Quick reject: anything shorter than stepH+corridorH or narrower than 2*agentHalfW cannot be a walk-through arch
	if( ( obb.zMax - obb.zMin ) < ( stepH + corridorH ) || Max( obb.halfExtents.x, obb.halfExtents.y ) < agentHalfW )
	{
		return false;
	}

	// Only loaded collision meshes (not trace models or render models) have an immutable collisionModelHandle > 0.
	// Checking IsTraceModel()/IsRenderModel() before Handle() avoids SetupTrmModel() and Handle()'s render-model assert.
	const bool isTraceOrRender = ( cm->IsTraceModel() || cm->IsRenderModel() );
	const cmHandle_t meshHandle = ( !isTraceOrRender ) ? cm->Handle() : -1;
	const bool hasMeshHandle = ( meshHandle > 0 );
	if( !hasMeshHandle && cm->IsLinked() )
	{
		return false;
	}

	const idBounds traceBox( idVec3( -agentHalfW, -agentHalfW, 0.0f ), idVec3( agentHalfW, agentHalfW, corridorH ) );
	const idTraceModel corridorTrm( traceBox );

	// Find floor Z against immutable world model 0 (clamped near obb.zMin)
	float floorZ = obb.zMin;
	{
		trace_t floorTr;
		const idVec3 probeStart( obb.center.x, obb.center.y, obb.zMin + stepH + 4.0f );
		const idVec3 probeEnd( obb.center.x, obb.center.y, obb.zMin - 32.0f );
		collisionModelManager->Translation( &floorTr, probeStart, probeEnd, NULL, mat3_identity, CONTENTS_SOLID, 0, vec3_origin, mat3_identity );
		if( floorTr.fraction < 1.0f && floorTr.fraction > 0.0f )
		{
			floorZ = idMath::ClampFloat( obb.zMin - 4.0f, obb.zMin + 24.0f, floorTr.endpos.z );
		}
	}
	const idVec3 basePos( obb.center.x, obb.center.y, floorZ + stepH );

	const idVec3 axes[2] =
	{
		idVec3( obb.axisX.x, obb.axisX.y, 0.0f ),
		idVec3( obb.axisY.x, obb.axisY.y, 0.0f )
	};
	const float halfs[2] = { obb.halfExtents.x, obb.halfExtents.y };

	for( int a = 0; a < 2; a++ )
	{
		const int perp = 1 - a;
		const float span = halfs[a] + agentHalfW + 1.0f;
		float laneOffsets[5] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
		int numLanes = 1;
		if( halfs[perp] > agentHalfW + 0.5f )
		{
			const float availHalf = halfs[perp] - agentHalfW;
			laneOffsets[1] = -0.33f * availHalf;
			laneOffsets[2] = 0.33f * availHalf;
			laneOffsets[3] = -0.67f * availHalf;
			laneOffsets[4] = 0.67f * availHalf;
			numLanes = 5;
		}

		for( int lane = 0; lane < numLanes; lane++ )
		{
			const idVec3 laneCenter = basePos + axes[perp] * laneOffsets[lane];
			const idVec3 start = laneCenter - axes[a] * span;
			const idVec3 end = laneCenter + axes[a] * span;

			if( hasMeshHandle )
			{
				// Carbon MAJOR-1 / Fable M1: sweep ONLY immutable geometry (prop's own CM + world model 0),
				// completely immune to 2-leaf doors, movers, crates, and actors.
				trace_t trSelf;
				collisionModelManager->Translation( &trSelf, start, end, &corridorTrm, mat3_identity, CONTENTS_SOLID, meshHandle, cm->GetOrigin(), cm->GetAxis() );
				if( trSelf.fraction < 1.0f )
				{
					continue;
				}
				trace_t trWorld;
				collisionModelManager->Translation( &trWorld, start, end, &corridorTrm, mat3_identity, CONTENTS_SOLID, 0, vec3_origin, mat3_identity );
				if( trWorld.fraction >= 1.0f )
				{
					return true;
				}
			}
			else
			{
				// Unlinked probe fallback: bounded loop disabling transient idDoor / idMoveable clip models
				idClipModel* tempDisabled[16];
				int numDisabled = 0;
				trace_t tr;
				for( int attempt = 0; attempt < 16; attempt++ )
				{
					game.clip.TraceBounds( tr, start, end, traceBox, CONTENTS_SOLID, NULL );
					if( tr.fraction >= 1.0f )
					{
						break;
					}
					if( tr.c.entityNum < 0 || tr.c.entityNum >= MAX_GENTITIES || tr.c.entityNum == ownerEntNum )
					{
						break;
					}
					idEntity* hitEnt = game.entities[tr.c.entityNum];
					if( hitEnt == NULL || ( !hitEnt->IsType( idDoor::Type ) && !hitEnt->IsType( idMoveable::Type ) ) )
					{
						break;
					}
					idPhysics* hitPhys = hitEnt->GetPhysics();
					bool disabledAny = false;
					if( hitPhys != NULL )
					{
						const int numCm = hitPhys->GetNumClipModels();
						for( int ci = 0; ci < numCm && numDisabled < 16; ci++ )
						{
							idClipModel* hcm = hitPhys->GetClipModel( ci );
							if( hcm != NULL && hcm->IsEnabled() )
							{
								hcm->Disable();
								tempDisabled[numDisabled++] = hcm;
								disabledAny = true;
							}
						}
					}
					if( !disabledAny )
					{
						break;
					}
				}
				for( int di = 0; di < numDisabled; di++ )
				{
					tempDisabled[di]->Enable();
				}
				if( tr.fraction >= 1.0f )
				{
					return true;
				}
			}
		}
	}
	return false;
}

/*
================
idGameLocal::IsArchPassThrough
================
*/
bool idGameLocal::IsArchPassThrough( const idEntity* ent )
{
	if( ent == NULL )
	{
		return false;
	}
	if( ent->spawnArgs.GetBool( "aas_obstacle", "0" ) )
	{
		return false;
	}
	const idPhysics* phys = ent->GetPhysics();
	if( phys == NULL )
	{
		return false;
	}
	return ObsIsArchPassThroughClipModel( *this, phys->GetClipModel( 0 ), ent->entityNumber, false );
}

/*
================
idGameLocal::IsTier1LightProp
================
*/
bool idGameLocal::IsTier1LightProp( const idEntity* ent ) const
{
	const bool isDynDestruct = ( ent != NULL && ent->IsType( idFuncDestruct::Type ) && static_cast<const idFuncDestruct*>( ent )->IsDynamicVessel() );
	if( ent == NULL || ( !ent->IsType( idMoveable::Type ) && !isDynDestruct ) )
	{
		return false;
	}
	const char* tierStr = ent->spawnArgs.GetString( "ai_obstacle_tier", "auto" );
	if( idStr::Icmp( tierStr, "ignore" ) == 0 )
	{
		return true;
	}
	if( ent->spawnArgs.GetBool( "aas_obstacle", "0" ) || idStr::Icmp( tierStr, "crowd" ) == 0 || idStr::Icmp( tierStr, "aas" ) == 0 )
	{
		return false;
	}

	const idPhysics* phys = ent->GetPhysics();
	if( phys == NULL )
	{
		return true;
	}
	const idClipModel* cm = phys->GetClipModel( 0 );
	if( cm == NULL || !cm->IsEnabled() || ( cm->GetContents() & CONTENTS_SOLID ) == 0 )
	{
		return true;
	}

	// Carbon MINOR-1 / Fable m6: use yaw-invariant oriented OBB extents rather than world AABB
	obs2DOBB_t obb;
	if( !ObsExtract2DOBB( cm->GetBounds(), cm->GetOrigin(), cm->GetAxis(), obb ) )
	{
		return true;
	}

	const float dx = obb.halfExtents.x * 2.0f;
	const float dy = obb.halfExtents.y * 2.0f;
	const float height = obb.zMax - obb.zMin;
	if( height <= 18.0f )
	{
		return true;
	}
	const float maxDim = Max3( dx, dy, height );
	if( phys->IsPushable() && phys->GetMass() <= ai_lightPropMass.GetFloat() && maxDim <= 40.0f )
	{
		return true;
	}
	return false;
}

/*
================
ObsEvaluateStaticPropAvoidable

  Tic-boundary / rebuild evaluation of static prop avoidability with arch-guard caching.
  Never called from the AI think path (Fable m5).
================
*/
static bool ObsEvaluateStaticPropAvoidable( idGameLocal& game, const idEntity* ent )
{
	if( ent == NULL || !ent->IsType( idStaticEntity::Type ) || ent->GetBindMaster() != NULL || ObsIsOutsideWorld( ent ) )
	{
		return false;
	}
	const idPhysics* phys = ent->GetPhysics();
	if( phys == NULL )
	{
		return false;
	}
	const idClipModel* cm = phys->GetClipModel( 0 );
	// Note: do NOT reject ent->IsHidden() on idStaticEntity — dmap-inlined solid statics call idEntity::Hide()
	// while keeping CONTENTS_SOLID, whereas "hide" "1" and idStaticEntity::Hide() clear contents to 0.
	if( cm == NULL || !cm->IsEnabled() || ( cm->GetContents() & CONTENTS_SOLID ) == 0 )
	{
		return false;
	}

	const char* tierStr = ent->spawnArgs.GetString( "ai_obstacle_tier", "auto" );
	if( idStr::Icmp( tierStr, "ignore" ) == 0 )
	{
		return false;
	}
	const bool explicitSolid = ent->spawnArgs.GetBool( "aas_obstacle", "0" )
		|| idStr::Icmp( tierStr, "aas" ) == 0
		|| idStr::Icmp( tierStr, "crowd" ) == 0;
	if( explicitSolid )
	{
		return true;
	}

	obs2DOBB_t obb;
	if( !ObsExtract2DOBB( cm->GetBounds(), cm->GetOrigin(), cm->GetAxis(), obb ) )
	{
		return false;
	}
	const float height = obb.zMax - obb.zMin;
	const float spanX = obb.halfExtents.x * 2.0f;
	const float spanY = obb.halfExtents.y * 2.0f;
	if( height <= 18.0f || Max( spanX, spanY ) < 1.0f )
	{
		return false;
	}
	// Fable M8 / m10: do not auto-stamp giant architectural shells (>512u span or >4096 cells);
	// mappers can opt in explicitly via aas_obstacle 1 or ai_obstacle_tier crowd/aas.
	if( spanX > AI_PROP_AUTO_MAX_SPAN || spanY > AI_PROP_AUTO_MAX_SPAN )
	{
		return false;
	}

	const int entNum = ent->entityNumber;
	const uint16 curGen = ObsSpawnGenForEntity( entNum );
	bool isArch = false;
	if( entNum >= 0 && entNum < MAX_GENTITIES && curGen != 0 )
	{
		aiDynObstacleTrack_t& tr = game.obsTrack[entNum];
		const bool sameGen = ( tr.spawnGen == curGen );
		if( sameGen && ( tr.reserved & OBS_TRACK_ARCH_CHECKED ) != 0 )
		{
			isArch = ( ( tr.reserved & OBS_TRACK_ARCH_PASS ) != 0 );
		}
		else
		{
			isArch = game.IsArchPassThrough( ent );
			if( tr.state == OBS_STATE_NONE || sameGen )
			{
				if( tr.state == OBS_STATE_NONE )
				{
					tr.spawnGen = curGen;
				}
				tr.reserved = ( tr.reserved & ~( OBS_TRACK_ARCH_CHECKED | OBS_TRACK_ARCH_PASS ) )
					| OBS_TRACK_ARCH_CHECKED
					| ( isArch ? OBS_TRACK_ARCH_PASS : 0u );
			}
		}
	}
	else
	{
		isArch = game.IsArchPassThrough( ent );
	}
	return !isArch;
}

/*
================
idGameLocal::IsStaticPropAvoidable

  Fable m5 (Invariant 6): pure read-only O(1) lookup safe for AI think / GetObstacles.
  Reads the tic-boundary / rebuild classification cached on obsTrack[] with zero traces or mutations.
================
*/
bool idGameLocal::IsStaticPropAvoidable( const idEntity* ent ) const
{
	if( ent == NULL || !ent->IsType( idStaticEntity::Type ) || ent->GetBindMaster() != NULL )
	{
		return false;
	}
	const int entNum = ent->entityNumber;
	if( entNum < 0 || entNum >= MAX_GENTITIES )
	{
		return false;
	}
	const uint16 curGen = ObsSpawnGenForEntity( entNum );
	if( curGen == 0 )
	{
		return false;
	}
	if( obsOverlayStaticActive )
	{
		const aiDynObstacleTrack_t& tr = obsTrack[entNum];
		if( tr.spawnGen == curGen )
		{
			if( tr.state == OBS_STATE_REGISTERED_2A || tr.state == OBS_STATE_REGISTERED_2B )
			{
				return true;
			}
			if( ( tr.reserved & OBS_TRACK_ARCH_CHECKED ) != 0 )
			{
				return false;
			}
		}
		// Static props are registered on RebuildObstacleOverlay / DrainDynamicObstacleQueue; anything
		// unclassified (hidden, arch, >512u, ignored, or not yet drained) is not avoided in GetObstacles.
		return false;
	}
	return false;
}

/*
================
idGameLocal::InitStaticPropRowMetadata

  WP-AD8: Precomputes cached avoidability/force flags for staticProps[] rows once
  per map LoadMap so IsStaticPropRowAvoidable() and RebuildObstacleOverlay() avoid
  repeated OBB extractions and redundant LocalMapRestart work.
================
*/
void idGameLocal::InitStaticPropRowMetadata( const idMapFile* mapFile )
{
	const int count = staticProps.Num();
	if( count <= 0 )
	{
		return;
	}
	const int numMapEnts = ( mapFile != NULL ) ? mapFile->GetNumEntities() : 0;
	const char* primaryAASType = ( aasNames.Num() > 0 ) ? aasNames[0].c_str() : NULL;

	for( int r = 0; r < count; r++ )
	{
		staticPropMeta_t& meta = staticProps.GetMetaMutable( r );
		meta.propGridSlot = -1;
		meta.flags = 0;

		if( mapFile == NULL || meta.mapEntityIndex < 1 || meta.mapEntityIndex >= numMapEnts )
		{
			continue;
		}

		const idDict& epairs = mapFile->GetEntity( meta.mapEntityIndex )->epairs;
		const char* tierStr = epairs.GetString( "ai_obstacle_tier", "auto" );
		const bool isAASSolid = epairs.GetBool( "aas_solid", "0" );
		const bool forceObstacle = isAASSolid
			|| epairs.GetBool( "aas_obstacle", "0" )
			|| idStr::Icmp( tierStr, "aas" ) == 0
			|| idStr::Icmp( tierStr, "crowd" ) == 0;

		if( isAASSolid || epairs.GetBool( "aas_obstacle", "0" ) )
		{
			meta.flags |= STATICPROP_FLAG_AAS_SOLID;
		}
		if( forceObstacle )
		{
			meta.flags |= STATICPROP_FLAG_FORCE_OBSTACLE;
		}

		if( !isAASSolid && idStr::Icmp( tierStr, "ignore" ) == 0 )
		{
			continue;
		}

		const char* aasTypesStr = epairs.GetString( "aas_types", "" );
		if( aasTypesStr[0] != '\0' && primaryAASType != NULL && primaryAASType[0] != '\0' )
		{
			if( !AAS_TypeListContains( aasTypesStr, primaryAASType ) )
			{
				continue;
			}
		}

		if( forceObstacle )
		{
			meta.flags |= STATICPROP_FLAG_AVOIDABLE;
			continue;
		}

		const idClipModel* cm = staticProps.GetClipModel( r );
		obs2DOBB_t obb;
		if( cm == NULL || !ObsExtract2DOBB( cm->GetBounds(), cm->GetOrigin(), cm->GetAxis(), obb ) )
		{
			continue;
		}
		const float height = obb.zMax - obb.zMin;
		const float spanX = obb.halfExtents.x * 2.0f;
		const float spanY = obb.halfExtents.y * 2.0f;
		if( height <= 18.0f || Max( spanX, spanY ) < 1.0f )
		{
			continue;
		}
		if( spanX > AI_PROP_AUTO_MAX_SPAN || spanY > AI_PROP_AUTO_MAX_SPAN )
		{
			continue;
		}
		meta.flags |= STATICPROP_FLAG_AVOIDABLE;
	}
}

/*
================
idGameLocal::IsStaticPropRowAvoidable

  WP-AD8: pure read-only O(1) avoidability check for compact staticProps rows.
  Safe for AI think / GetObstacles (zero OBB math, traces, or mutations).
================
*/
bool idGameLocal::IsStaticPropRowAvoidable( int row ) const
{
	if( row < 0 || row >= staticProps.Num() )
	{
		return false;
	}
	const staticPropMeta_t& meta = staticProps.GetMeta( row );
	if( ( meta.flags & ( STATICPROP_FLAG_AVOIDABLE | STATICPROP_FLAG_ARCH ) ) != STATICPROP_FLAG_AVOIDABLE )
	{
		return false;
	}
	const idClipModel* cm = staticProps.GetClipModel( row );
	if( cm == NULL || !cm->IsEnabled() || ( cm->GetContents() & CONTENTS_SOLID ) == 0 )
	{
		return false;
	}
	return true;
}

/*
================
idGameLocal::ClassifyObstacleTier
================
*/
aiObstacleTier_t idGameLocal::ClassifyObstacleTier( const idEntity* ent )
{
	if( ent == NULL || ent->GetBindMaster() != NULL || ObsIsOutsideWorld( ent ) )
	{
		return OBS_TIER_IGNORE;
	}

	const bool allowTier2B = AAS_ObstacleFixActive();

	if( ent->IsType( idStaticEntity::Type ) )
	{
		if( !ai_avoidStaticProps.GetBool() )
		{
			return OBS_TIER_IGNORE;
		}
		if( !ObsEvaluateStaticPropAvoidable( *this, ent ) )
		{
			return OBS_TIER_IGNORE;
		}
		const char* tierStr = ent->spawnArgs.GetString( "ai_obstacle_tier", "auto" );
		if( ent->spawnArgs.GetBool( "aas_obstacle", "0" ) || idStr::Icmp( tierStr, "aas" ) == 0 )
		{
			return allowTier2B ? OBS_TIER_2B : OBS_TIER_2A;
		}
		return OBS_TIER_2A;
	}

	const bool isDestruct = ent->IsType( idFuncDestruct::Type );
	const bool isStaticDestruct = isDestruct && !static_cast<const idFuncDestruct*>( ent )->IsDynamicVessel();
	const bool isDynamicDestruct = isDestruct && static_cast<const idFuncDestruct*>( ent )->IsDynamicVessel();

	if( ent->IsType( idBrittleFracture::Type ) || isStaticDestruct )
	{
		// Fable m12: classify brittle fracture / static func_destruct by !broken and CONTENTS_SOLID (not IsHidden)
		if( !ai_dynObstacles.GetBool() )
		{
			return OBS_TIER_IGNORE;
		}
		if( ent->IsType( idBrittleFracture::Type ) )
		{
			const idBrittleFracture* frac = static_cast<const idBrittleFracture*>( ent );
			if( frac->IsBroken() )
			{
				return OBS_TIER_IGNORE;
			}
		}
		else
		{
			uint64_t lo = 0ull, hi = 0ull;
			static_cast<const idFuncDestruct*>( ent )->GetAttachedMask( lo, hi );
			if( ( lo | hi ) == 0ull )
			{
				return OBS_TIER_IGNORE;
			}
		}
		const idPhysics* phys = ent->GetPhysics();
		if( phys == NULL || ( phys->GetContents( -1 ) & CONTENTS_SOLID ) == 0 )
		{
			return OBS_TIER_IGNORE;
		}
		const idBounds absBounds = phys->GetAbsBounds( -1 );
		if( absBounds.IsCleared() )
		{
			return OBS_TIER_IGNORE;
		}
		const char* tierStr = ent->spawnArgs.GetString( "ai_obstacle_tier", "auto" );
		if( idStr::Icmp( tierStr, "ignore" ) == 0 )
		{
			return OBS_TIER_IGNORE;
		}
		if( ent->spawnArgs.GetBool( "aas_obstacle", "0" ) || idStr::Icmp( tierStr, "aas" ) == 0 )
		{
			return allowTier2B ? OBS_TIER_2B : OBS_TIER_2A;
		}
		if( idStr::Icmp( tierStr, "crowd" ) == 0 )
		{
			return OBS_TIER_2A;
		}
		return OBS_TIER_IGNORE;
	}

	if( ent->IsType( idMoveable::Type ) || isDynamicDestruct )
	{
		if( !ai_dynObstacles.GetBool() || ent->IsHidden() )
		{
			return OBS_TIER_IGNORE;
		}
		if( isDynamicDestruct )
		{
			uint64_t lo = 0ull, hi = 0ull;
			static_cast<const idFuncDestruct*>( ent )->GetAttachedMask( lo, hi );
			if( ( lo | hi ) == 0ull )
			{
				return OBS_TIER_IGNORE;
			}
		}
		const idPhysics* phys = ent->GetPhysics();
		if( phys == NULL )
		{
			return OBS_TIER_IGNORE;
		}
		const idClipModel* cm = phys->GetClipModel( 0 );
		if( cm == NULL || !cm->IsEnabled() || ( cm->GetContents() & CONTENTS_SOLID ) == 0 )
		{
			return OBS_TIER_IGNORE;
		}

		obs2DOBB_t obb;
		if( !ObsExtract2DOBB( cm->GetBounds(), cm->GetOrigin(), cm->GetAxis(), obb ) )
		{
			return OBS_TIER_IGNORE;
		}

		const char* tierStr = ent->spawnArgs.GetString( "ai_obstacle_tier", "auto" );
		if( idStr::Icmp( tierStr, "ignore" ) == 0 )
		{
			return OBS_TIER_IGNORE;
		}
		if( ent->spawnArgs.GetBool( "aas_obstacle", "0" ) || idStr::Icmp( tierStr, "aas" ) == 0 )
		{
			return allowTier2B ? OBS_TIER_2B : OBS_TIER_2A;
		}
		if( idStr::Icmp( tierStr, "crowd" ) == 0 )
		{
			return OBS_TIER_2A;
		}

		if( IsTier1LightProp( ent ) )
		{
			return OBS_TIER_IGNORE;
		}

		// Carbon MINOR-1 / Fable m6: yaw-invariant horizontal OBB extent for 72u Tier-2B threshold
		const float maxHoriz = Max( obb.halfExtents.x, obb.halfExtents.y ) * 2.0f;
		if( !phys->IsPushable() || phys->GetMass() >= ai_heavyPropMass.GetFloat() || maxHoriz >= 72.0f )
		{
			return allowTier2B ? OBS_TIER_2B : OBS_TIER_2A;
		}
		return OBS_TIER_2A;
	}

	return OBS_TIER_IGNORE;
}

/*
================
idGameLocal::RequeueObstacleEntity
================
*/
void idGameLocal::RequeueObstacleEntity( int entNum )
{
	if( entNum < 0 || entNum >= MAX_GENTITIES )
	{
		return;
	}
	aiDynObstacleTrack_t& tr = obsTrack[entNum];
	if( ( tr.dirtyMask & OBS_DIRTY_QUEUED ) == 0 )
	{
		tr.dirtyMask |= OBS_DIRTY_QUEUED;
		obsDirtyQueues[obsDirtyActive].Append( entNum );
	}
}

/*
================
idGameLocal::TeardownObstacleTrack
================
*/
void idGameLocal::TeardownObstacleTrack( int entNum, bool clearArchCache )
{
	if( entNum < 0 || entNum >= MAX_GENTITIES )
	{
		return;
	}
	aiDynObstacleTrack_t& tr = obsTrack[entNum];
	if( tr.aasHandle >= 0 )
	{
		RemoveAASObstacle( tr.aasHandle );
		tr.aasHandle = -1;
	}
	if( tr.gridSlot >= 0 )
	{
		UnregisterPropObstacle( tr.gridSlot );
		tr.gridSlot = -1;
	}
	tr.registeredBounds.Clear();
	tr.cumBounds.Clear();
	tr.state = OBS_STATE_NONE;
	if( clearArchCache )
	{
		tr.reserved &= ~( OBS_TRACK_ARCH_CHECKED | OBS_TRACK_ARCH_PASS );
		tr.spawnGen = 0;
	}
}

/*
================
idGameLocal::NotifyObstacleSleep
================
*/
void idGameLocal::NotifyObstacleSleep( idEntity* ent )
{
	if( ent == NULL || gamestate != GAMESTATE_ACTIVE || rebuildingObstacles || common->IsClient() )
	{
		return;
	}
	const int entNum = ent->entityNumber;
	if( entNum < 0 || entNum >= MAX_GENTITIES )
	{
		return;
	}

	aiDynObstacleTrack_t& tr = obsTrack[entNum];
	const uint16 curGen = ObsSpawnGenForEntity( entNum );

	if( ent->IsType( idStaticEntity::Type ) )
	{
		if( tr.state == OBS_STATE_NONE || tr.spawnGen == curGen )
		{
			tr.reserved &= ~( OBS_TRACK_ARCH_CHECKED | OBS_TRACK_ARCH_PASS );
		}
		if( !ai_avoidStaticProps.GetBool() && tr.state == OBS_STATE_NONE )
		{
			return;
		}
	}
	else if( ent->IsType( idMoveable::Type ) || ent->IsType( idBrittleFracture::Type ) || ent->IsType( idFuncDestruct::Type ) )
	{
		if( !ai_dynObstacles.GetBool() && tr.state == OBS_STATE_NONE )
		{
			return;
		}
	}
	else
	{
		return;
	}

	// Never overwrite spawnGen while a previous generation's track is still active.
	if( tr.state == OBS_STATE_NONE || tr.spawnGen == curGen )
	{
		tr.dirtyMask &= ~OBS_DIRTY_REMOVE;
	}
	RequeueObstacleEntity( entNum );
}

/*
================
idGameLocal::NotifyObstacleWake
================
*/
void idGameLocal::NotifyObstacleWake( idEntity* ent )
{
	if( ent == NULL || gamestate != GAMESTATE_ACTIVE || rebuildingObstacles || common->IsClient() )
	{
		return;
	}
	const int entNum = ent->entityNumber;
	if( entNum < 0 || entNum >= MAX_GENTITIES )
	{
		return;
	}

	aiDynObstacleTrack_t& tr = obsTrack[entNum];
	if( tr.state == OBS_STATE_NONE && ( tr.dirtyMask & OBS_DIRTY_QUEUED ) == 0 )
	{
		return;
	}
	tr.dirtyMask |= OBS_DIRTY_WAKE;
	RequeueObstacleEntity( entNum );
}

/*
================
idGameLocal::NotifyObstacleRemove
================
*/
void idGameLocal::NotifyObstacleRemove( idEntity* ent )
{
	if( ent == NULL || gamestate != GAMESTATE_ACTIVE || rebuildingObstacles || common->IsClient() )
	{
		return;
	}
	const int entNum = ent->entityNumber;
	if( entNum < 0 || entNum >= MAX_GENTITIES )
	{
		return;
	}

	aiDynObstacleTrack_t& tr = obsTrack[entNum];
	const uint16 curGen = ObsSpawnGenForEntity( entNum );
	if( tr.state == OBS_STATE_NONE || tr.spawnGen == curGen )
	{
		tr.reserved &= ~( OBS_TRACK_ARCH_CHECKED | OBS_TRACK_ARCH_PASS );
	}
	if( tr.state == OBS_STATE_NONE && ( tr.dirtyMask & OBS_DIRTY_QUEUED ) == 0 )
	{
		return;
	}
	tr.dirtyMask |= OBS_DIRTY_REMOVE;
	RequeueObstacleEntity( entNum );
}

/*
================
idGameLocal::DrainDynamicObstacleQueue
================
*/
void idGameLocal::DrainDynamicObstacleQueue()
{
	if( common->IsClient() )
	{
		return;
	}

	const bool wantDyn = ai_dynObstacles.GetBool();
	const bool wantStatic = ai_avoidStaticProps.GetBool();
	const float wantLightMass = ai_lightPropMass.GetFloat();
	const float wantHeavyMass = ai_heavyPropMass.GetFloat();
	if( wantDyn != obsOverlayDynActive || wantStatic != obsOverlayStaticActive
		|| ( wantDyn && ( wantLightMass != obsOverlayLightMass || wantHeavyMass != obsOverlayHeavyMass ) ) )
	{
		RebuildObstacleOverlay( false );
		return;
	}

	// WP-AD9: drain authoritative sunkJolt sleep/wake transition events directly into obsTrack
	// with zero idEvent schedules/cancels, plus delta-checked overflow reconciliation.
	if( SJ_RigidBackendActive() && obsOverlayDynActive )
	{
		sjGameSleepEvent_t buf[256];
		uint64 totalDropped = SJ_GetGameSleepEventsDropped();
		for( ;; )
		{
			const int drained = SJ_DrainSleepEvents( buf, 256, totalDropped );
			for( int e = 0; e < drained; e++ )
			{
				const sjGameSleepEvent_t& ev = buf[e];
				const int entNum = ( int )( ev.spawnId & ( MAX_GENTITIES - 1 ) );
				if( entNum < 0 || entNum >= MAX_GENTITIES )
				{
					continue;
				}
				idEntity* ent = entities[entNum];
				const bool isDynObs = ( ent != NULL ) && ( ent->IsType( idMoveable::Type ) ||
					( ent->IsType( idFuncDestruct::Type ) && static_cast<const idFuncDestruct*>( ent )->IsDynamicVessel() ) );
				if( !isDynObs || ( unsigned )GetSpawnId( ent ) != ev.spawnId )
				{
					continue;
				}
				obsTrack[entNum].dirtyMask |= ( ev.asleep ? OBS_DIRTY_SLEEP : OBS_DIRTY_WAKE );
				RequeueObstacleEntity( entNum );
			}
			if( drained < 256 )
			{
				break;
			}
		}

		if( totalDropped != prevSJSleepEventsDropped )
		{
			prevSJSleepEventsDropped = totalDropped;
			for( int entNum = 0; entNum < MAX_GENTITIES; entNum++ )
			{
				idEntity* ent = entities[entNum];
				const bool isDynObs = ( ent != NULL ) && ( ent->IsType( idMoveable::Type ) ||
					( ent->IsType( idFuncDestruct::Type ) && static_cast<const idFuncDestruct*>( ent )->IsDynamicVessel() ) );
				if( !isDynObs )
				{
					continue;
				}
				const idPhysics* phys = ent->GetPhysics();
				if( phys == NULL || !phys->IsType( idPhysics_RigidBody::Type ) ||
					!static_cast<const idPhysics_RigidBody*>( phys )->UsesSunkJolt() )
				{
					continue;
				}
				bool sjAsleep = phys->IsAtRest();
				if( !SJ_QueryEntityAsleep( ent, sjAsleep ) )
				{
					continue;
				}
				const aiDynObstacleTrack_t& tr = obsTrack[entNum];
				const bool registered = ( tr.state == OBS_STATE_REGISTERED_2A || tr.state == OBS_STATE_REGISTERED_2B );
				const bool pending = ( tr.state == OBS_STATE_PENDING_SETTLE );
				if( sjAsleep )
				{
					if( !registered )
					{
						obsTrack[entNum].dirtyMask |= OBS_DIRTY_SLEEP;
						RequeueObstacleEntity( entNum );
					}
					else
					{
						const idBounds curBounds = ObsGetEntityAbsBounds( ent );
						if( !curBounds.IsCleared() && ObsMaxBoundsDelta( tr.registeredBounds, curBounds ) >= AI_DYNOBS_JITTER_DEADBAND )
						{
							obsTrack[entNum].dirtyMask |= OBS_DIRTY_SLEEP;
							RequeueObstacleEntity( entNum );
						}
					}
				}
				else if( registered || pending )
				{
					obsTrack[entNum].dirtyMask |= OBS_DIRTY_WAKE;
					RequeueObstacleEntity( entNum );
				}
			}
		}
	}
	else if( !obsOverlayDynActive && SJ_RigidBackendActive() )
	{
		SJ_ClearSleepEvents();
	}

	if( obsDirtyQueues[obsDirtyActive].Num() == 0 )
	{
		return;
	}

	const int cur = obsDirtyActive;
	obsDirtyActive = 1 - cur;
	idList<int, TAG_AI>& queue = obsDirtyQueues[cur];
	queue.SortWithTemplate( idSort_QuickDefault<int>() );

	const int settleMs = Max( 0, ai_dynObsSettleMs.GetInteger() );
	int tier2BBudget = Max( 1, ai_dynObsBudgetPerTic.GetInteger() );
	int tier2ABudget = AI_DYNOBS_TIER2A_BUDGET;

	scopedAASBatch_t aasBatch;

	for( int i = 0; i < queue.Num(); i++ )
	{
		const int entNum = queue[i];
		if( entNum < 0 || entNum >= MAX_GENTITIES )
		{
			continue;
		}

		aiDynObstacleTrack_t& tr = obsTrack[entNum];
		uint8 dirty = tr.dirtyMask;
		tr.dirtyMask = 0;

		idEntity* ent = entities[entNum];
		const uint16 curGen = ObsSpawnGenForEntity( entNum );

		// 1. Deleted entity or slot generation mismatch (recycled entity slot)
		if( tr.state != OBS_STATE_NONE && ( ent == NULL || curGen == 0 || tr.spawnGen != curGen ) )
		{
			const bool needs2B = ( tr.aasHandle >= 0 );
			if( needs2B && tier2BBudget <= 0 )
			{
				tr.dirtyMask |= ( dirty & ( OBS_DIRTY_REMOVE | OBS_DIRTY_WAKE ) ) | OBS_DIRTY_REMOVE;
				RequeueObstacleEntity( entNum );
				continue;
			}
			if( needs2B )
			{
				tier2BBudget--;
			}
			else if( tr.gridSlot >= 0 )
			{
				if( tier2ABudget > 0 )
				{
					tier2ABudget--;
				}
			}
			TeardownObstacleTrack( entNum, true );
			if( ent == NULL || curGen == 0 )
			{
				continue;
			}
			// Clear stale dirty flags belonging to the previous generation before evaluating the new occupant.
			dirty = 0;
		}

		if( ent == NULL || curGen == 0 )
		{
			tr.reserved &= ~( OBS_TRACK_ARCH_CHECKED | OBS_TRACK_ARCH_PASS );
			tr.spawnGen = 0;
			continue;
		}

		// 2. Explicit removal or ineligible entity (hidden, non-solid, broken, bound, ignored, Tier 1)
		const aiObstacleTier_t tier = ClassifyObstacleTier( ent );
		if( ( dirty & OBS_DIRTY_REMOVE ) != 0 || tier == OBS_TIER_IGNORE )
		{
			if( tr.state != OBS_STATE_NONE )
			{
				const bool needs2B = ( tr.aasHandle >= 0 );
				if( needs2B && tier2BBudget <= 0 )
				{
					tr.dirtyMask |= ( dirty & ( OBS_DIRTY_REMOVE | OBS_DIRTY_WAKE ) );
					RequeueObstacleEntity( entNum );
					continue;
				}
				if( !needs2B && tr.gridSlot >= 0 && tier2ABudget <= 0 )
				{
					tr.dirtyMask |= ( dirty & ( OBS_DIRTY_REMOVE | OBS_DIRTY_WAKE ) );
					RequeueObstacleEntity( entNum );
					continue;
				}
				if( needs2B )
				{
					tier2BBudget--;
				}
				else if( tr.gridSlot >= 0 )
				{
					tier2ABudget--;
				}
				TeardownObstacleTrack( entNum, ( dirty & OBS_DIRTY_REMOVE ) != 0 );
			}
			continue;
		}

		// 3. Static props and intact brittle fractures / static func_destruct (register directly without rigid-body dwell)
		const bool isStaticDestruct = ent->IsType( idFuncDestruct::Type ) && !static_cast<const idFuncDestruct*>( ent )->IsDynamicVessel();
		if( ent->IsType( idStaticEntity::Type ) || ent->IsType( idBrittleFracture::Type ) || isStaticDestruct )
		{
			const uint8 desiredState = ( tier == OBS_TIER_2B ) ? OBS_STATE_REGISTERED_2B : OBS_STATE_REGISTERED_2A;
			const idBounds curBounds = ObsGetEntityAbsBounds( ent );
			if( curBounds.IsCleared() )
			{
				if( tr.state != OBS_STATE_NONE )
				{
					TeardownObstacleTrack( entNum, false );
				}
				continue;
			}

			if( tr.state == desiredState && tr.registeredBounds == curBounds && ( dirty & OBS_DIRTY_WAKE ) == 0 )
			{
				continue;
			}

			const bool needs2B = ( desiredState == OBS_STATE_REGISTERED_2B || tr.aasHandle >= 0 );
			if( needs2B )
			{
				if( tier2BBudget <= 0 )
				{
					tr.dirtyMask |= ( dirty & ( OBS_DIRTY_REMOVE | OBS_DIRTY_WAKE ) );
					RequeueObstacleEntity( entNum );
					continue;
				}
				tier2BBudget--;
			}
			else
			{
				if( tier2ABudget <= 0 )
				{
					tr.dirtyMask |= ( dirty & ( OBS_DIRTY_REMOVE | OBS_DIRTY_WAKE ) );
					RequeueObstacleEntity( entNum );
					continue;
				}
				tier2ABudget--;
			}

			TeardownObstacleTrack( entNum, false );
			const uint8 propFlags = ( ent->IsType( idStaticEntity::Type ) ? AI_PROP_FLAG_STATIC : 0 )
				| ( ( desiredState == OBS_STATE_REGISTERED_2B ) ? AI_PROP_FLAG_TIER2B : 0 );
			const int slot = RegisterEntityInPropGrid( ent, propFlags );
			uint8 committedState = desiredState;
			if( desiredState == OBS_STATE_REGISTERED_2B )
			{
				tr.aasHandle = AddAASObstacle( curBounds );
				if( aasList.Num() > 0 && tr.aasHandle < 0 )
				{
					committedState = OBS_STATE_REGISTERED_2A;
				}
			}
			if( slot >= 0 || tr.aasHandle >= 0 )
			{
				tr.gridSlot = slot;
				tr.registeredBounds = curBounds;
				tr.cumBounds = curBounds;
				tr.spawnGen = curGen;
				tr.state = committedState;
			}
			continue;
		}

		// 4. idMoveable: settle dwell + OpenMW OM05.3 deadband hysteresis
		const idPhysics* phys = ent->GetPhysics();
		if( phys == NULL )
		{
			if( tr.state != OBS_STATE_NONE )
			{
				TeardownObstacleTrack( entNum, false );
			}
			continue;
		}

		const idBounds curBounds = ObsGetEntityAbsBounds( ent );
		if( curBounds.IsCleared() )
		{
			if( tr.state != OBS_STATE_NONE )
			{
				TeardownObstacleTrack( entNum, false );
			}
			continue;
		}

		const bool usesSJ = phys->IsType( idPhysics_RigidBody::Type ) &&
			static_cast<const idPhysics_RigidBody*>( phys )->UsesSunkJolt();
		bool isAtRest = phys->IsAtRest();
		if( usesSJ )
		{
			bool sjAsleep = isAtRest;
			if( SJ_QueryEntityAsleep( ent, sjAsleep ) )
			{
				isAtRest = sjAsleep;
			}
		}
		const int entTime = ObsEntityTime( ent );
		const int restStart = phys->GetRestStartTime();
		const bool dwellElapsed = usesSJ ? isAtRest : ( restStart >= 0 && ( entTime - restStart >= settleMs ) );
		const uint8 desiredState = ( tier == OBS_TIER_2B ) ? OBS_STATE_REGISTERED_2B : OBS_STATE_REGISTERED_2A;

		if( !isAtRest )
		{
			if( tr.state == OBS_STATE_PENDING_SETTLE )
			{
				tr.state = OBS_STATE_NONE;
				tr.cumBounds.Clear();
				continue;
			}
			if( tr.state == OBS_STATE_REGISTERED_2A || tr.state == OBS_STATE_REGISTERED_2B )
			{
				tr.cumBounds.AddBounds( curBounds );
				const float wakeDeadband = ( tr.state == OBS_STATE_REGISTERED_2B ) ? AI_DYNOBS_WAKE_DEADBAND_2B : AI_DYNOBS_WAKE_DEADBAND_2A;
				const float drift = ObsMaxBoundsDelta( tr.registeredBounds, curBounds );
				const float cumDrift = ObsMaxBoundsDelta( tr.registeredBounds, tr.cumBounds );
				if( Max( drift, cumDrift ) >= wakeDeadband )
				{
					const bool needs2B = ( tr.aasHandle >= 0 );
					if( needs2B && tier2BBudget <= 0 )
					{
						tr.dirtyMask |= OBS_DIRTY_WAKE;
						RequeueObstacleEntity( entNum );
						continue;
					}
					if( !needs2B && tier2ABudget <= 0 )
					{
						tr.dirtyMask |= OBS_DIRTY_WAKE;
						RequeueObstacleEntity( entNum );
						continue;
					}
					if( needs2B )
					{
						tier2BBudget--;
					}
					else
					{
						tier2ABudget--;
					}
					TeardownObstacleTrack( entNum, false );
				}
				else
				{
					// Stay queued while awake inside the wake deadband so subsequent motion past 8u/18u is caught.
					RequeueObstacleEntity( entNum );
				}
			}
			continue;
		}

		// Moveable is at rest.
		if( tr.state == OBS_STATE_REGISTERED_2A || tr.state == OBS_STATE_REGISTERED_2B )
		{
			const float drift = ObsMaxBoundsDelta( tr.registeredBounds, curBounds );
			if( tr.state == desiredState && drift < AI_DYNOBS_JITTER_DEADBAND )
			{
				if( curBounds == tr.registeredBounds && ( dirty & OBS_DIRTY_WAKE ) == 0 )
				{
					tr.cumBounds = tr.registeredBounds;
					continue;
				}
				// Fable M5: after a sub-4u nudge settles past dwell, refresh the cheap Tier-2A OBB and
				// commit exact curBounds so steady-state save/load parity (Gate B3) holds with zero AAS churn.
				if( !dwellElapsed )
				{
					tr.dirtyMask |= ( dirty & OBS_DIRTY_WAKE );
					RequeueObstacleEntity( entNum );
					continue;
				}
				if( tier2ABudget <= 0 )
				{
					tr.dirtyMask |= ( dirty & OBS_DIRTY_WAKE );
					RequeueObstacleEntity( entNum );
					continue;
				}
				tier2ABudget--;
				if( tr.gridSlot >= 0 )
				{
					UnregisterPropObstacle( tr.gridSlot );
					tr.gridSlot = -1;
				}
				const uint8 propFlags = ( tr.state == OBS_STATE_REGISTERED_2B ) ? AI_PROP_FLAG_TIER2B : 0;
				tr.gridSlot = RegisterEntityInPropGrid( ent, propFlags );
				tr.registeredBounds = curBounds;
				tr.cumBounds = curBounds;
				continue;
			}

			// Pose shifted >= 4u (e.g., SetOrigin+PutToRest) or tier changed: tear down old pose immediately.
			const bool needs2B = ( tr.aasHandle >= 0 );
			if( needs2B && tier2BBudget <= 0 )
			{
				tr.dirtyMask |= ( dirty & OBS_DIRTY_WAKE );
				RequeueObstacleEntity( entNum );
				continue;
			}
			if( !needs2B && tier2ABudget <= 0 )
			{
				tr.dirtyMask |= ( dirty & OBS_DIRTY_WAKE );
				RequeueObstacleEntity( entNum );
				continue;
			}
			if( needs2B )
			{
				tier2BBudget--;
			}
			else
			{
				tier2ABudget--;
			}
			TeardownObstacleTrack( entNum, false );
			// Fall through to enter PENDING_SETTLE / register at the new pose.
		}

		if( !dwellElapsed )
		{
			tr.state = OBS_STATE_PENDING_SETTLE;
			tr.spawnGen = curGen;
			tr.cumBounds = curBounds;
			RequeueObstacleEntity( entNum );
			continue;
		}

		if( desiredState == OBS_STATE_REGISTERED_2B )
		{
			if( tier2BBudget <= 0 )
			{
				tr.state = OBS_STATE_PENDING_SETTLE;
				tr.spawnGen = curGen;
				tr.cumBounds = curBounds;
				RequeueObstacleEntity( entNum );
				continue;
			}
			tier2BBudget--;
		}
		else
		{
			if( tier2ABudget <= 0 )
			{
				tr.state = OBS_STATE_PENDING_SETTLE;
				tr.spawnGen = curGen;
				tr.cumBounds = curBounds;
				RequeueObstacleEntity( entNum );
				continue;
			}
			tier2ABudget--;
		}

		const uint8 propFlags = ( desiredState == OBS_STATE_REGISTERED_2B ) ? AI_PROP_FLAG_TIER2B : 0;
		const int slot = RegisterEntityInPropGrid( ent, propFlags );
		uint8 committedState = desiredState;
		if( desiredState == OBS_STATE_REGISTERED_2B )
		{
			tr.aasHandle = AddAASObstacle( curBounds );
			if( aasList.Num() > 0 && tr.aasHandle < 0 )
			{
				committedState = OBS_STATE_REGISTERED_2A;
			}
		}
		if( slot >= 0 || tr.aasHandle >= 0 )
		{
			tr.gridSlot = slot;
			tr.registeredBounds = curBounds;
			tr.cumBounds = curBounds;
			tr.spawnGen = curGen;
			tr.state = committedState;
		}
		else
		{
			tr.state = OBS_STATE_NONE;
		}
	}

	obsDirtyQueues[cur].SetNum( 0 );
}

/*
================
idGameLocal::RebuildObstacleOverlay
================
*/
void idGameLocal::RebuildObstacleOverlay( bool immediateMapRest )
{
	if( common->IsClient() )
	{
		return;
	}

	obsScopedRebuildGuard_t rebuildGuard( rebuildingObstacles );
	scopedAASBatch_t aasBatch;

	// Fable m26: release only this subsystem's own AAS obstacle handles
	const bool hasAAS = ( aasList.Num() > 0 );
	for( int i = 0; i < MAX_GENTITIES; i++ )
	{
		aiDynObstacleTrack_t& tr = obsTrack[i];
		if( hasAAS && tr.aasHandle >= 0 )
		{
			RemoveAASObstacle( tr.aasHandle );
		}
		tr.registeredBounds.Clear();
		tr.cumBounds.Clear();
		tr.aasHandle = -1;
		tr.gridSlot = -1;
		tr.spawnGen = 0;
		tr.state = OBS_STATE_NONE;
		tr.dirtyMask = 0;
		tr.reserved = 0;
	}
	const int numStaticPropRows = staticProps.Num();
	for( int r = 0; r < numStaticPropRows; r++ )
	{
		staticProps.GetMetaMutable( r ).propGridSlot = -1;
	}
	obsDirtyQueues[0].SetNum( 0 );
	obsDirtyQueues[1].SetNum( 0 );
	obsDirtyActive = 0;

	obsOverlayDynActive = ai_dynObstacles.GetBool();
	obsOverlayStaticActive = ai_avoidStaticProps.GetBool();
	obsOverlayLightMass = ai_lightPropMass.GetFloat();
	obsOverlayHeavyMass = ai_heavyPropMass.GetFloat();
	SJ_ClearSleepEvents();
	prevSJSleepEventsDropped = SJ_GetGameSleepEventsDropped();

	if( !obsOverlayDynActive && !obsOverlayStaticActive )
	{
		aiPropObstacles.SetNum( 0 );
		aiPropCellNodes.SetNum( 0 );
		aiPropGridCells.SetNum( 0 );
		aiPropFreeSlots.SetNum( 0 );
		aiPropFreeNodes.SetNum( 0 );
		aiPropGridMask = 0;
		numActivePropObstacles = 0;
		aiPropGridMaxRadius = 0.0f;
		return;
	}

	// WP-AD8: prefer .baas 'PROP' section from smallest-width loaded AAS when staticPropRows are active
	const idAAS* propAAS = NULL;
	if( obsOverlayStaticActive && numStaticPropRows > 0 )
	{
		float bestHalfW = idMath::INFINITUM;
		for( int a = 0; a < aasList.Num(); a++ )
		{
			const idAAS* candidate = aasList[a];
			if( candidate == NULL || !candidate->HasPropObstacles() )
			{
				continue;
			}
			float hw = idMath::INFINITUM;
			const idAASSettings* settings = candidate->GetSettings();
			if( settings != NULL )
			{
				const idBounds& bb = settings->boundingBoxes[0];
				hw = Max( Max( -bb[0].x, bb[1].x ), Max( -bb[0].y, bb[1].y ) );
			}
			if( propAAS == NULL || hw < bestHalfW )
			{
				propAAS = candidate;
				bestHalfW = hw;
			}
		}
	}

	int expectedProps = 0;
	for( int entNum = 0; entNum < MAX_GENTITIES; entNum++ )
	{
		const idEntity* ent = entities[entNum];
		if( ent == NULL )
		{
			continue;
		}
		if( obsOverlayStaticActive && ent->IsType( idStaticEntity::Type ) )
		{
			expectedProps++;
		}
		else if( obsOverlayDynActive && ( ent->IsType( idMoveable::Type ) || ent->IsType( idBrittleFracture::Type ) || ent->IsType( idFuncDestruct::Type ) ) )
		{
			expectedProps++;
		}
	}
	if( obsOverlayStaticActive && numStaticPropRows > 0 )
	{
		expectedProps += numStaticPropRows;
	}

	InitPropGrid( expectedProps );

	const int settleMs = Max( 0, ai_dynObsSettleMs.GetInteger() );

	// Deterministic ascending entityNumber walk for save/load & MapRestart parity (Gate B3).
	for( int entNum = 0; entNum < MAX_GENTITIES; entNum++ )
	{
		idEntity* ent = entities[entNum];
		if( ent == NULL )
		{
			continue;
		}
		const uint16 curGen = ObsSpawnGenForEntity( entNum );
		if( curGen == 0 )
		{
			continue;
		}

		const aiObstacleTier_t tier = ClassifyObstacleTier( ent );
		if( tier == OBS_TIER_IGNORE )
		{
			continue;
		}

		const idBounds curBounds = ObsGetEntityAbsBounds( ent );
		if( curBounds.IsCleared() )
		{
			continue;
		}

		const uint8 desiredState = ( tier == OBS_TIER_2B ) ? OBS_STATE_REGISTERED_2B : OBS_STATE_REGISTERED_2A;
		aiDynObstacleTrack_t& tr = obsTrack[entNum];

		if( ent->IsType( idMoveable::Type ) ||
			( ent->IsType( idFuncDestruct::Type ) && static_cast<const idFuncDestruct*>( ent )->IsDynamicVessel() ) )
		{
			const idPhysics* phys = ent->GetPhysics();
			if( phys == NULL )
			{
				continue;
			}
			const bool usesSJ = phys->IsType( idPhysics_RigidBody::Type ) &&
				static_cast<const idPhysics_RigidBody*>( phys )->UsesSunkJolt();
			bool isAtRest = phys->IsAtRest();
			if( usesSJ )
			{
				bool sjAsleep = isAtRest;
				if( SJ_QueryEntityAsleep( ent, sjAsleep ) )
				{
					isAtRest = sjAsleep;
				}
			}
			if( !isAtRest )
			{
				continue;
			}
			if( !usesSJ )
			{
				const int entTime = ObsEntityTime( ent );
				const int restStart = phys->GetRestStartTime();
				// Carbon MAJOR-2 / Fable m18: immediateMapRest covers LocalMapRestart where time != 0
				const bool readyNow = immediateMapRest || ( entTime == 0 ) || ( restStart >= 0 && ( entTime - restStart >= settleMs ) );
				if( !readyNow )
				{
					tr.state = OBS_STATE_PENDING_SETTLE;
					tr.spawnGen = curGen;
					tr.cumBounds = curBounds;
					RequeueObstacleEntity( entNum );
					continue;
				}
			}
		}

		const uint8 propFlags = ( ent->IsType( idStaticEntity::Type ) ? AI_PROP_FLAG_STATIC : 0 )
			| ( ( desiredState == OBS_STATE_REGISTERED_2B ) ? AI_PROP_FLAG_TIER2B : 0 );
		const int slot = RegisterEntityInPropGrid( ent, propFlags );
		uint8 committedState = desiredState;
		if( desiredState == OBS_STATE_REGISTERED_2B )
		{
			tr.aasHandle = AddAASObstacle( curBounds );
			if( hasAAS && tr.aasHandle < 0 )
			{
				committedState = OBS_STATE_REGISTERED_2A;
			}
		}
		if( slot >= 0 || tr.aasHandle >= 0 )
		{
			tr.gridSlot = slot;
			tr.registeredBounds = curBounds;
			tr.cumBounds = curBounds;
			tr.spawnGen = curGen;
			tr.state = committedState;
		}
	}

	// WP-AD8: register all avoidable static-prop rows uniformly into the 64u OBB prop grid.
	// Rows already proven non-arch by valid .baas 'PROP' skip runtime arch sweeps;
	// remaining rows cache STATICPROP_FLAG_ARCH_CHECKED once across LocalMapRestart.
	if( obsOverlayStaticActive && numStaticPropRows > 0 )
	{
		if( propAAS != NULL )
		{
			const int numPropRecs = propAAS->GetNumPropRecords();
			for( int p = 0; p < numPropRecs; p++ )
			{
				const baasPropRecord_t& rec = propAAS->GetPropRecord( p );
				const int row = staticProps.MapEntityToRow( rec.mapEntityIndex );
				if( row >= 0 )
				{
					staticPropMeta_t& meta = staticProps.GetMetaMutable( row );
					meta.flags = ( meta.flags & ~STATICPROP_FLAG_ARCH ) | STATICPROP_FLAG_ARCH_CHECKED;
				}
			}
		}

		for( int r = 0; r < numStaticPropRows; r++ )
		{
			staticPropMeta_t& meta = staticProps.GetMetaMutable( r );
			if( ( meta.flags & STATICPROP_FLAG_AVOIDABLE ) == 0 )
			{
				continue;
			}
			const idClipModel* cm = staticProps.GetClipModel( r );
			if( cm == NULL || !cm->IsEnabled() || ( cm->GetContents() & CONTENTS_SOLID ) == 0 )
			{
				continue;
			}
			if( ( meta.flags & STATICPROP_FLAG_ARCH_CHECKED ) == 0 )
			{
				const bool forceObstacle = ( ( meta.flags & ( STATICPROP_FLAG_AAS_SOLID | STATICPROP_FLAG_FORCE_OBSTACLE ) ) != 0 );
				const bool isArch = ObsIsArchPassThroughClipModel( *this, cm, ENTITYNUM_WORLD, forceObstacle );
				meta.flags = ( meta.flags & ~STATICPROP_FLAG_ARCH )
					| STATICPROP_FLAG_ARCH_CHECKED
					| ( isArch ? STATICPROP_FLAG_ARCH : 0 );
			}
			if( ( meta.flags & STATICPROP_FLAG_ARCH ) != 0 )
			{
				continue;
			}
			meta.propGridSlot = RegisterStaticPropRow( -( meta.mapEntityIndex + 1 ), cm->GetBounds(), cm->GetOrigin(), cm->GetAxis(), AI_PROP_FLAG_STATIC );
		}
	}
}

/*
================
idGameLocal::ClearObstacleOverlay
================
*/
void idGameLocal::ClearObstacleOverlay()
{
	// Fable m14/m26: release any live Tier-2B handles owned by obsTrack when AAS is active
	if( aasList.Num() > 0 && gamestate == GAMESTATE_ACTIVE )
	{
		scopedAASBatch_t aasBatch;
		for( int i = 0; i < MAX_GENTITIES; i++ )
		{
			if( obsTrack[i].aasHandle >= 0 )
			{
				RemoveAASObstacle( obsTrack[i].aasHandle );
				obsTrack[i].aasHandle = -1;
			}
		}
	}

	aiPropObstacles.Clear();
	aiPropCellNodes.Clear();
	aiPropGridCells.Clear();
	aiPropFreeSlots.Clear();
	aiPropFreeNodes.Clear();
	aiPropGridMask = 0;
	numActivePropObstacles = 0;
	aiPropGridMaxRadius = 0.0f;
	rebuildingObstacles = false;
	obsOverlayDynActive = false;
	obsOverlayStaticActive = false;
	obsOverlayLightMass = 0.0f;
	obsOverlayHeavyMass = 0.0f;
	obsDirtyQueues[0].Clear();
	obsDirtyQueues[1].Clear();
	obsDirtyActive = 0;

	for( int i = 0; i < MAX_GENTITIES; i++ )
	{
		aiDynObstacleTrack_t& tr = obsTrack[i];
		tr.registeredBounds.Clear();
		tr.cumBounds.Clear();
		tr.aasHandle = -1;
		tr.gridSlot = -1;
		tr.spawnGen = 0;
		tr.state = OBS_STATE_NONE;
		tr.dirtyMask = 0;
		tr.reserved = 0;
	}

	const int numStaticRows = staticProps.Num();
	for( int r = 0; r < numStaticRows; r++ )
	{
		staticProps.GetMetaMutable( r ).propGridSlot = -1;
	}

#if !defined( ID_RETAIL )
	ObsTest_Reset();
#endif
}

// ============================================================================
// WP-AD5 Automated Gate Test Harness (Gate B1 / B2-stress / B3 dump_hash)
// ============================================================================

#if defined( ID_RETAIL )

void idGameLocal::TickAIDynObsTest()
{
}

#else

enum obsTestPhase_t
{
	OBSTEST_IDLE = 0,
	OBSTEST_B1_PREDWELL = 1,
	OBSTEST_B1_POSTDWELL = 2,
	OBSTEST_B1_MUTATIONS = 3
};

struct obsTestState_t
{
	obsTestPhase_t				phase;
	int							spawnTime;
	int							mutateTime;
	bool						checkedImmediateMutate;
	bool						barrelKickedUnreg;
	bool						hasFracture;
	bool						savedDynObsCvar;
	bool						hasSavedDynObsCvar;
	int							savedBrokenGridSlot;
	idBounds					savedBrokenBounds;
	idVec3						teleportP0;
	idVec3						teleportP1;
	idVec3						kickStartOrigin;
	idVec3						kickDir;
	idList<idEntityPtr<idEntity> >	crates;
	idList<idEntityPtr<idEntity> >	barrels;
	idList<idEntityPtr<idEntity> >	cans;
	idEntityPtr<idEntity>		heavyBarricade;
	idEntityPtr<idEntity>		bindMaster;
	idEntityPtr<idEntity>		boundCrate;
	idEntityPtr<idEntity>		brokenCrate;
	idEntityPtr<idEntity>		teleportCrate;
	idEntityPtr<idEntity>		fractureEnt;

	obsTestState_t() :
		phase( OBSTEST_IDLE ),
		spawnTime( 0 ),
		mutateTime( 0 ),
		checkedImmediateMutate( false ),
		barrelKickedUnreg( false ),
		hasFracture( false ),
		savedDynObsCvar( false ),
		hasSavedDynObsCvar( false ),
		savedBrokenGridSlot( -1 ),
		teleportP0( vec3_zero ),
		teleportP1( vec3_zero ),
		kickStartOrigin( vec3_zero ),
		kickDir( 1.0f, 0.0f, 0.0f )
	{
		savedBrokenBounds.Clear();
	}
};

static obsTestState_t& ObsTest_State()
{
	static obsTestState_t state;
	return state;
}

static void ObsTest_Reset()
{
	obsTestState_t& st = ObsTest_State();
	st.phase = OBSTEST_IDLE;
	st.spawnTime = 0;
	st.mutateTime = 0;
	st.checkedImmediateMutate = false;
	st.barrelKickedUnreg = false;
	st.hasFracture = false;
	st.savedDynObsCvar = false;
	st.hasSavedDynObsCvar = false;
	st.savedBrokenGridSlot = -1;
	st.savedBrokenBounds.Clear();
	st.teleportP0.Zero();
	st.teleportP1.Zero();
	st.kickStartOrigin.Zero();
	st.kickDir.Set( 1.0f, 0.0f, 0.0f );
	st.crates.Clear();
	st.barrels.Clear();
	st.cans.Clear();
	st.heavyBarricade = NULL;
	st.bindMaster = NULL;
	st.boundCrate = NULL;
	st.brokenCrate = NULL;
	st.teleportCrate = NULL;
	st.fractureEnt = NULL;
}

static void ObsTest_DeleteEnt( idEntityPtr<idEntity>& ptr )
{
	idEntity* ent = ptr.GetEntity();
	if( ent != NULL )
	{
		delete ent;
	}
	ptr = NULL;
}

static void ObsTest_Cleanup()
{
	obsTestState_t& st = ObsTest_State();
	ObsTest_DeleteEnt( st.boundCrate );
	ObsTest_DeleteEnt( st.bindMaster );
	ObsTest_DeleteEnt( st.heavyBarricade );
	ObsTest_DeleteEnt( st.brokenCrate );
	ObsTest_DeleteEnt( st.teleportCrate );
	ObsTest_DeleteEnt( st.fractureEnt );
	for( int i = 0; i < st.crates.Num(); i++ )
	{
		ObsTest_DeleteEnt( st.crates[i] );
	}
	for( int i = 0; i < st.barrels.Num(); i++ )
	{
		ObsTest_DeleteEnt( st.barrels[i] );
	}
	for( int i = 0; i < st.cans.Num(); i++ )
	{
		ObsTest_DeleteEnt( st.cans[i] );
	}
	if( st.hasSavedDynObsCvar )
	{
		ai_dynObstacles.SetBool( st.savedDynObsCvar );
	}
	ObsTest_Reset();
}

static void ObsTest_FailB1( const char* reason )
{
	gameLocal.Printf( "GATE_B1: FAIL (%s)\n", reason );
	ObsTest_Cleanup();
}

static bool ObsTest_PropGridContainsEntity( const idVec3& pos, const float halfRange, const int targetEntNum )
{
	int indices[128];
	const idVec2 c( pos.x, pos.y );
	const int n = gameLocal.GatherPropObstacles( c - idVec2( halfRange, halfRange ), c + idVec2( halfRange, halfRange ), indices, 128 );
	for( int i = 0; i < n; i++ )
	{
		const int slot = indices[i];
		if( slot >= 0 && slot < gameLocal.aiPropObstacles.Num()
			&& gameLocal.aiPropObstacles[slot].active
			&& gameLocal.aiPropObstacles[slot].entityNumber == targetEntNum )
		{
			return true;
		}
	}
	return false;
}

static void ObsTest_SetMoveableBoxHull( idEntity* ent, const idBounds& boxBounds, float mass )
{
	if( ent == NULL || ent->GetPhysics() == NULL )
	{
		return;
	}
	idPhysics* phys = ent->GetPhysics();
	idClipModel* cm = new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( idTraceModel( boxBounds ) );
	phys->SetClipModel( cm, 0.5f );
	phys->SetMass( mass );
	phys->SetContents( CONTENTS_SOLID );
	phys->PutToRest();
}

static idVec3 ObsTest_FindClearOrigin( bool requireArchClear )
{
	idList<idVec3> candidates;
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( player != NULL )
	{
		const idVec3 p = player->GetPhysics()->GetOrigin();
		// Prefer spots well clear of the player's body; include elevated flat air candidates for arch probe on sloped maps
		if( requireArchClear )
		{
			candidates.Append( p + idVec3( 0.0f, 0.0f, 64.0f ) );
			candidates.Append( p + idVec3( 160.0f, 0.0f, 64.0f ) );
			candidates.Append( p + idVec3( -160.0f, 0.0f, 64.0f ) );
			candidates.Append( p + idVec3( 0.0f, 160.0f, 64.0f ) );
			candidates.Append( p + idVec3( 0.0f, -160.0f, 64.0f ) );
			candidates.Append( p + idVec3( 0.0f, 0.0f, 128.0f ) );
		}
		candidates.Append( p + idVec3( 160.0f, 0.0f, 0.0f ) );
		candidates.Append( p + idVec3( -160.0f, 0.0f, 0.0f ) );
		candidates.Append( p + idVec3( 0.0f, 160.0f, 0.0f ) );
		candidates.Append( p + idVec3( 0.0f, -160.0f, 0.0f ) );
		candidates.Append( p + idVec3( 160.0f, 160.0f, 0.0f ) );
		candidates.Append( p + idVec3( -160.0f, 160.0f, 0.0f ) );
		candidates.Append( p + idVec3( 160.0f, -160.0f, 0.0f ) );
		candidates.Append( p + idVec3( -160.0f, -160.0f, 0.0f ) );
		candidates.Append( p + idVec3( 96.0f, 0.0f, 0.0f ) );
		candidates.Append( p + idVec3( -96.0f, 0.0f, 0.0f ) );
		candidates.Append( p + idVec3( 0.0f, 96.0f, 0.0f ) );
		candidates.Append( p + idVec3( 0.0f, -96.0f, 0.0f ) );
		if( requireArchClear )
		{
			candidates.Append( p );
		}
		else
		{
			candidates.Append( p + idVec3( 0.0f, 0.0f, 96.0f ) );
		}
	}
	else
	{
		candidates.Append( idVec3( 0.0f, 0.0f, 64.0f ) );
	}

	const idBounds testBox = requireArchClear
		? idBounds( idVec3( -24.0f, -24.0f, 0.0f ), idVec3( 24.0f, 24.0f, 64.0f ) )
		: idBounds( idVec3( -24.0f, -24.0f, 0.0f ), idVec3( 24.0f, 24.0f, 56.0f ) );
	const int mask = requireArchClear ? CONTENTS_SOLID : ( CONTENTS_SOLID | CONTENTS_BODY );

	for( int i = 0; i < candidates.Num(); i++ )
	{
		const idVec3& c = candidates[i];
		if( !gameLocal.clip.GetWorldBounds().ContainsPoint( c ) )
		{
			continue;
		}
		if( requireArchClear )
		{
			// Check the exact floor-adjusted corridor Z that IsArchPassThrough will sweep
			float floorZ = c.z;
			trace_t floorTr;
			collisionModelManager->Translation( &floorTr, idVec3( c.x, c.y, c.z + 22.0f ), idVec3( c.x, c.y, c.z - 32.0f ), NULL, mat3_identity, CONTENTS_SOLID, 0, vec3_origin, mat3_identity );
			if( floorTr.fraction < 1.0f && floorTr.fraction > 0.0f )
			{
				floorZ = idMath::ClampFloat( c.z - 4.0f, c.z + 24.0f, floorTr.endpos.z );
			}
			const idVec3 mid( c.x, c.y, floorZ + 18.0f );
			trace_t trY;
			gameLocal.clip.TraceBounds( trY, mid - idVec3( 0.0f, 44.0f, 0.0f ), mid + idVec3( 0.0f, 44.0f, 0.0f ), testBox, mask, NULL );
			if( trY.fraction >= 1.0f )
			{
				return c;
			}
		}
		else
		{
			trace_t tr;
			gameLocal.clip.TraceBounds( tr, c + idVec3( 0.0f, 0.0f, 8.0f ), c + idVec3( 0.0f, 0.0f, 12.0f ), testBox, mask, NULL );
			if( tr.fraction >= 1.0f )
			{
				return c;
			}
		}
	}
	return ( candidates.Num() > 0 ) ? candidates[0] : vec3_zero;
}

static idVec3 ObsTest_FindClearKickDir( const idVec3& origin )
{
	static const idVec3 dirs[4] =
	{
		idVec3( 1.0f, 0.0f, 0.0f ),
		idVec3( -1.0f, 0.0f, 0.0f ),
		idVec3( 0.0f, 1.0f, 0.0f ),
		idVec3( 0.0f, -1.0f, 0.0f )
	};
	const idBounds box( idVec3( -16.0f, -16.0f, 2.0f ), idVec3( 16.0f, 16.0f, 44.0f ) );
	float bestFrac = -1.0f;
	idVec3 bestDir = dirs[0];
	for( int i = 0; i < 4; i++ )
	{
		trace_t tr;
		gameLocal.clip.TraceBounds( tr, origin, origin + dirs[i] * 128.0f, box, CONTENTS_SOLID | CONTENTS_BODY, NULL );
		if( tr.fraction > bestFrac )
		{
			bestFrac = tr.fraction;
			bestDir = dirs[i];
		}
	}
	return bestDir;
}

static idVec3 ObsTest_FindTeleportTarget( const idVec3& p0 )
{
	static const idVec3 offsets[12] =
	{
		idVec3( 256.0f, 0.0f, 0.0f ),
		idVec3( -256.0f, 0.0f, 0.0f ),
		idVec3( 0.0f, 256.0f, 0.0f ),
		idVec3( 0.0f, -256.0f, 0.0f ),
		idVec3( 181.0f, 181.0f, 0.0f ),
		idVec3( -181.0f, 181.0f, 0.0f ),
		idVec3( 181.0f, -181.0f, 0.0f ),
		idVec3( -181.0f, -181.0f, 0.0f ),
		idVec3( 128.0f, 0.0f, 0.0f ),
		idVec3( -128.0f, 0.0f, 0.0f ),
		idVec3( 0.0f, 128.0f, 0.0f ),
		idVec3( 0.0f, -128.0f, 0.0f )
	};
	const idBounds& wb = gameLocal.clip.GetWorldBounds();
	for( int i = 0; i < 12; i++ )
	{
		const idVec3 cand = p0 + offsets[i];
		if( wb.ContainsPoint( cand ) )
		{
			return cand;
		}
	}
	return p0 + idVec3( 256.0f, 0.0f, 0.0f );
}

static void ObsHashMixInt( uint64& h, int32 v )
{
	const uint32 u = ( uint32 )v;
	for( int b = 0; b < 4; b++ )
	{
		h ^= ( ( u >> ( b * 8 ) ) & 0xFFu );
		h *= 1099511628211ULL;
	}
}

static void ObsHashMixByte( uint64& h, uint8 v )
{
	h ^= ( uint64 )v;
	h *= 1099511628211ULL;
}

static void ObsTest_DumpHash()
{
	uint64 hash = 14695981039346656037ULL;
	ObsHashMixInt( hash, BUILD_NUMBER );

	int static2A = 0;
	int static2B = 0;
	int dyn2A = 0;
	int dyn2B = 0;
	int frac2B = 0;

	for( int entNum = 0; entNum < MAX_GENTITIES; entNum++ )
	{
		const aiDynObstacleTrack_t& tr = gameLocal.obsTrack[entNum];
		if( tr.state != OBS_STATE_REGISTERED_2A && tr.state != OBS_STATE_REGISTERED_2B )
		{
			continue;
		}

		const idEntity* ent = gameLocal.entities[entNum];
		if( ent != NULL && ent->IsType( idBrittleFracture::Type ) )
		{
			if( tr.state == OBS_STATE_REGISTERED_2B )
			{
				frac2B++;
			}
			else
			{
				dyn2A++;
			}
		}
		else if( ent != NULL && ent->IsType( idStaticEntity::Type ) )
		{
			if( tr.state == OBS_STATE_REGISTERED_2A )
			{
				static2A++;
			}
			else
			{
				static2B++;
			}
		}
		else if( tr.state == OBS_STATE_REGISTERED_2A )
		{
			dyn2A++;
		}
		else
		{
			dyn2B++;
		}

		ObsHashMixInt( hash, entNum );
		ObsHashMixByte( hash, tr.state );
		ObsHashMixByte( hash, ( tr.aasHandle >= 0 ) ? 1 : 0 );
		ObsHashMixByte( hash, ( tr.gridSlot >= 0 ) ? 1 : 0 );

		for( int k = 0; k < 2; k++ )
		{
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( tr.registeredBounds[k].x * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( tr.registeredBounds[k].y * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( tr.registeredBounds[k].z * 16.0f + 0.5f ) ) );
		}

		// Fable M7: also hash the committed prop-grid OBB row so grid corruption or OBB drift is detected
		if( tr.gridSlot >= 0 && tr.gridSlot < gameLocal.aiPropObstacles.Num() && gameLocal.aiPropObstacles[tr.gridSlot].active )
		{
			const aiPropObstacle_t& pr = gameLocal.aiPropObstacles[tr.gridSlot];
			ObsHashMixByte( hash, pr.flags );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.center.x * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.center.y * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.halfExtents.x * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.halfExtents.y * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.zMin * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.zMax * 16.0f + 0.5f ) ) );
		}
	}

	// WP-AD8: also hash committed compact static-prop rows in deterministic row order
	const int numStaticRows = gameLocal.staticProps.Num();
	for( int r = 0; r < numStaticRows; r++ )
	{
		const staticPropMeta_t& meta = gameLocal.staticProps.GetMeta( r );
		if( meta.propGridSlot >= 0 && meta.propGridSlot < gameLocal.aiPropObstacles.Num() && gameLocal.aiPropObstacles[meta.propGridSlot].active )
		{
			const aiPropObstacle_t& pr = gameLocal.aiPropObstacles[meta.propGridSlot];
			static2A++;
			ObsHashMixInt( hash, pr.entityNumber );
			ObsHashMixByte( hash, pr.flags );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.center.x * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.center.y * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.halfExtents.x * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.halfExtents.y * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.zMin * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.zMax * 16.0f + 0.5f ) ) );
		}
	}

	const int backlog = gameLocal.obsDirtyQueues[gameLocal.obsDirtyActive].Num();
	gameLocal.Printf( "OBS_HASH: static2A=%d static2B=%d dyn2A=%d dyn2B=%d frac2B=%d activeProps=%d backlog=%d build=%d hash=0x%016llx\n",
		static2A, static2B, dyn2A, dyn2B, frac2B, gameLocal.NumActivePropObstacles(), backlog, BUILD_NUMBER, ( unsigned long long )hash );
}

static void ObsTest_VerifyOverlay()
{
	int errors = 0;
	int activeTracks = 0;
	for( int entNum = 0; entNum < MAX_GENTITIES; entNum++ )
	{
		const aiDynObstacleTrack_t& tr = gameLocal.obsTrack[entNum];
		if( tr.state == OBS_STATE_REGISTERED_2A || tr.state == OBS_STATE_REGISTERED_2B )
		{
			if( tr.gridSlot >= 0 )
			{
				activeTracks++;
				if( tr.gridSlot >= gameLocal.aiPropObstacles.Num()
					|| !gameLocal.aiPropObstacles[tr.gridSlot].active
					|| gameLocal.aiPropObstacles[tr.gridSlot].entityNumber != entNum )
				{
					errors++;
				}
			}
			if( tr.state == OBS_STATE_REGISTERED_2B && gameLocal.NumAAS() > 0 && tr.aasHandle < 0 )
			{
				errors++;
			}
		}
		else if( tr.gridSlot >= 0 || tr.aasHandle >= 0 )
		{
			errors++;
		}
	}
	int trackedStaticRows = 0;
	const int numStaticRows = gameLocal.staticProps.Num();
	for( int r = 0; r < numStaticRows; r++ )
	{
		const staticPropMeta_t& meta = gameLocal.staticProps.GetMeta( r );
		if( meta.propGridSlot >= 0 )
		{
			trackedStaticRows++;
			if( meta.propGridSlot >= gameLocal.aiPropObstacles.Num()
				|| !gameLocal.aiPropObstacles[meta.propGridSlot].active
				|| gameLocal.aiPropObstacles[meta.propGridSlot].entityNumber != -( meta.mapEntityIndex + 1 ) )
			{
				errors++;
			}
		}
	}
	int activeEntitySlots = 0;
	int activeStaticRowSlots = 0;
	for( int i = 0; i < gameLocal.aiPropObstacles.Num(); i++ )
	{
		if( gameLocal.aiPropObstacles[i].active )
		{
			if( gameLocal.aiPropObstacles[i].entityNumber >= 0 )
			{
				activeEntitySlots++;
			}
			else
			{
				activeStaticRowSlots++;
			}
		}
	}
	const int activeSlots = activeEntitySlots + activeStaticRowSlots;
	if( activeSlots != gameLocal.NumActivePropObstacles() || activeEntitySlots != activeTracks || activeStaticRowSlots != trackedStaticRows )
	{
		errors++;
	}
	gameLocal.Printf( "OBS_VERIFY: %s (errors=%d activeTracks=%d staticRows=%d activeSlots=%d reported=%d)\n",
		( errors == 0 ) ? "PASS" : "FAIL", errors, activeTracks, activeStaticRowSlots, activeSlots, gameLocal.NumActivePropObstacles() );
}

static void ObsTest_RunB2Stress()
{
	ObsTest_Cleanup();

	// Part 1: 10,000-prop dynamic rehash, zero drops, multi-cell dedup, full unregister
	gameLocal.ClearObstacleOverlay();

	const int totalProps = 10000;
	idList<int> slots;
	slots.SetGranularity( 1024 );

	const idBounds smallBox( idVec3( -20.0f, -20.0f, 0.0f ), idVec3( 20.0f, 20.0f, 48.0f ) );
	const idBounds multiCellBox( idVec3( -72.0f, -72.0f, 0.0f ), idVec3( 72.0f, 72.0f, 64.0f ) );
	const idMat3 rotAxis = idAngles( 0.0f, 30.0f, 0.0f ).ToMat3();

	// RegisterStaticPropRow auto-initializes to AI_PROP_GRID_MIN_BUCKETS (2048) on first call and rehashes as needed
	for( int i = 0; i < totalProps; i++ )
	{
		const bool isLarge = ( ( i % 5 ) == 0 );
		const idVec3 origin( ( float )( i % 100 ) * 96.0f, ( float )( i / 100 ) * 96.0f, 0.0f );
		const int slot = gameLocal.RegisterStaticPropRow( i, isLarge ? multiCellBox : smallBox, origin, isLarge ? rotAxis : mat3_identity, AI_PROP_FLAG_STATIC );
		if( slot < 0 )
		{
			gameLocal.RebuildObstacleOverlay();
			gameLocal.Printf( "GATE_B2_STRESS: FAIL (prop %d dropped)\n", i );
			return;
		}
		if( i == 0 && gameLocal.aiPropGridCells.Num() != AI_PROP_GRID_MIN_BUCKETS )
		{
			gameLocal.RebuildObstacleOverlay();
			gameLocal.Printf( "GATE_B2_STRESS: FAIL (initial bucket count %d != %d)\n", gameLocal.aiPropGridCells.Num(), AI_PROP_GRID_MIN_BUCKETS );
			return;
		}
		slots.Append( slot );
	}

	if( gameLocal.aiPropGridCells.Num() < 8192 )
	{
		gameLocal.RebuildObstacleOverlay();
		gameLocal.Printf( "GATE_B2_STRESS: FAIL (bucket count %d < 8192)\n", gameLocal.aiPropGridCells.Num() );
		return;
	}
	if( gameLocal.NumActivePropObstacles() != totalProps )
	{
		gameLocal.RebuildObstacleOverlay();
		gameLocal.Printf( "GATE_B2_STRESS: FAIL (activeProps %d != %d)\n", gameLocal.NumActivePropObstacles(), totalProps );
		return;
	}

	// Verify multi-cell props across origin, middle, and far corner with zero duplicates (Fable M7)
	int gathered[256];
	const int sampleIds[3] = { 0, 5050, 9999 };
	for( int s = 0; s < 3; s++ )
	{
		const int sid = sampleIds[s];
		const idVec2 sc( ( float )( sid % 100 ) * 96.0f, ( float )( sid / 100 ) * 96.0f );
		const int ng = gameLocal.GatherPropObstacles( sc - idVec2( 128.0f, 128.0f ), sc + idVec2( 128.0f, 128.0f ), gathered, 256 );
		if( ng <= 0 )
		{
			gameLocal.RebuildObstacleOverlay();
			gameLocal.Printf( "GATE_B2_STRESS: FAIL (GatherPropObstacles returned 0 near prop %d)\n", sid );
			return;
		}
		bool foundSample = false;
		for( int a = 0; a < ng; a++ )
		{
			if( gameLocal.aiPropObstacles[gathered[a]].entityNumber == sid )
			{
				foundSample = true;
			}
			for( int b = a + 1; b < ng; b++ )
			{
				if( gathered[a] == gathered[b] )
				{
					gameLocal.RebuildObstacleOverlay();
					gameLocal.Printf( "GATE_B2_STRESS: FAIL (duplicate prop slot %d in GatherPropObstacles)\n", gathered[a] );
					return;
				}
			}
		}
		if( !foundSample )
		{
			gameLocal.RebuildObstacleOverlay();
			gameLocal.Printf( "GATE_B2_STRESS: FAIL (prop %d missing from GatherPropObstacles)\n", sid );
			return;
		}
	}

	for( int i = 0; i < slots.Num(); i++ )
	{
		gameLocal.UnregisterPropObstacle( slots[i] );
	}
	if( gameLocal.NumActivePropObstacles() != 0 )
	{
		gameLocal.RebuildObstacleOverlay();
		gameLocal.Printf( "GATE_B2_STRESS: FAIL (activeProps %d != 0 after full unregister)\n", gameLocal.NumActivePropObstacles() );
		return;
	}
	// Fable M7: inspect every bucket directly (cannot be masked by numActivePropObstacles == 0 early-out)
	for( int bi = 0; bi < gameLocal.aiPropGridCells.Num(); bi++ )
	{
		if( gameLocal.aiPropGridCells[bi] != -1 )
		{
			gameLocal.RebuildObstacleOverlay();
			gameLocal.Printf( "GATE_B2_STRESS: FAIL (stale bucket %d head=%d after full unregister)\n", bi, gameLocal.aiPropGridCells[bi] );
			return;
		}
	}

	gameLocal.RebuildObstacleOverlay();

	// Part 2: TraceBounds arch pass-through guard (solid block vs hollow arch fitting full AAS48 corridor vs aas_obstacle override)
	const idVec3 testOrigin = ObsTest_FindClearOrigin( true );

	// 2a. Solid block: must NOT pass through
	idDict solidArgs;
	solidArgs.Set( "classname", "func_static" );
	solidArgs.Set( "solid", "1" );
	solidArgs.Set( "mins", "-32 -32 0" );
	solidArgs.Set( "maxs", "32 32 112" );
	solidArgs.Set( "aas_obstacle", "0" );
	solidArgs.SetVector( "origin", testOrigin );
	idEntity* solidEnt = NULL;
	if( !gameLocal.SpawnEntityDef( solidArgs, &solidEnt ) || solidEnt == NULL )
	{
		gameLocal.Printf( "GATE_B2_STRESS: FAIL (failed to spawn solid func_static)\n" );
		return;
	}
	const bool solidIsArch = gameLocal.IsArchPassThrough( solidEnt );
	delete solidEnt;
	if( solidIsArch )
	{
		gameLocal.RebuildObstacleOverlay();
		gameLocal.Printf( "GATE_B2_STRESS: FAIL (solid block misclassified as arch pass-through)\n" );
		return;
	}

	// 2b. Hollow arch (2 side pillars + overhead lintel forming a 96u x 104u open corridor along Y for full 48x82 AAS48 body)
	idEntity* pillarL = NULL;
	idEntity* pillarR = NULL;
	idEntity* lintel = NULL;
	idEntity* archEnt = NULL;

	idDict pillarArgs;
	pillarArgs.Set( "classname", "func_static" );
	pillarArgs.Set( "solid", "1" );
	pillarArgs.Set( "mins", "-16 -16 0" );
	pillarArgs.Set( "maxs", "16 16 136" );
	pillarArgs.SetVector( "origin", testOrigin + idVec3( -64.0f, 0.0f, 0.0f ) );
	gameLocal.SpawnEntityDef( pillarArgs, &pillarL );

	pillarArgs.SetVector( "origin", testOrigin + idVec3( 64.0f, 0.0f, 0.0f ) );
	gameLocal.SpawnEntityDef( pillarArgs, &pillarR );

	idDict lintelArgs;
	lintelArgs.Set( "classname", "func_static" );
	lintelArgs.Set( "solid", "1" );
	lintelArgs.Set( "mins", "-80 -16 0" );
	lintelArgs.Set( "maxs", "80 16 24" );
	lintelArgs.SetVector( "origin", testOrigin + idVec3( 0.0f, 0.0f, 112.0f ) );
	gameLocal.SpawnEntityDef( lintelArgs, &lintel );

	idDict archArgs;
	archArgs.Set( "classname", "func_static" );
	archArgs.Set( "solid", "1" );
	archArgs.Set( "mins", "-80 -16 0" );
	archArgs.Set( "maxs", "80 16 136" );
	archArgs.Set( "aas_obstacle", "0" );
	archArgs.SetVector( "origin", testOrigin );
	gameLocal.SpawnEntityDef( archArgs, &archEnt );

	bool archOk = false;
	const char* archFailReason = "failed to spawn hollow arch test entities";
	if( pillarL != NULL && pillarR != NULL && lintel != NULL && archEnt != NULL && archEnt->GetPhysics()->GetClipModel( 0 ) != NULL )
	{
		// Unlink the enclosing box so gameLocal.clip holds the real hollow 3-piece arch geometry
		archEnt->GetPhysics()->GetClipModel( 0 )->Unlink();
		const bool hollowPass = gameLocal.IsArchPassThrough( archEnt );
		archEnt->spawnArgs.SetBool( "aas_obstacle", true );
		const bool overridePass = gameLocal.IsArchPassThrough( archEnt );
		if( !hollowPass )
		{
			archFailReason = "hollow arch corridor was not detected as pass-through";
		}
		else if( overridePass )
		{
			archFailReason = "aas_obstacle 1 did not override arch pass-through";
		}
		else
		{
			archOk = true;
		}
	}

	delete archEnt;
	delete lintel;
	delete pillarR;
	delete pillarL;
	gameLocal.RebuildObstacleOverlay();

	if( !archOk )
	{
		gameLocal.Printf( "GATE_B2_STRESS: FAIL (%s)\n", archFailReason );
		return;
	}

	gameLocal.Printf( "GATE_B2_STRESS: PASS\n" );
}

static void ObsTest_StartB1()
{
	ObsTest_Cleanup();
	obsTestState_t& st = ObsTest_State();

	st.savedDynObsCvar = ai_dynObstacles.GetBool();
	st.hasSavedDynObsCvar = true;
	if( !st.savedDynObsCvar )
	{
		ai_dynObstacles.SetBool( true );
	}
	if( !gameLocal.obsOverlayDynActive )
	{
		gameLocal.RebuildObstacleOverlay();
	}

	const idVec3 base = ObsTest_FindClearOrigin( false );
	const idVec3 kickOrigin = base + idVec3( 0.0f, 0.0f, 8.0f );
	st.kickDir = ObsTest_FindClearKickDir( kickOrigin );

	const idBounds crateBox( idVec3( -20.0f, -20.0f, 0.0f ), idVec3( 20.0f, 20.0f, 40.0f ) );
	const idBounds barrelBox( idVec3( -16.0f, -16.0f, 0.0f ), idVec3( 16.0f, 16.0f, 44.0f ) );
	const idBounds canBox( idVec3( -6.0f, -6.0f, 0.0f ), idVec3( 6.0f, 6.0f, 14.0f ) );
	const idBounds heavyBox( idVec3( -48.0f, -24.0f, 0.0f ), idVec3( 48.0f, 24.0f, 64.0f ) );

	// 20 crates (Tier 2A: 40x40x40u, mass 80)
	for( int i = 0; i < 20; i++ )
	{
		idDict args;
		args.Set( "classname", "moveable_metalbox1" );
		args.Set( "mass", "80" );
		args.Set( "nodrop", "1" );
		args.SetVector( "origin", base + idVec3( -240.0f + ( float )( i % 5 ) * 48.0f, 128.0f + ( float )( i / 5 ) * 48.0f, 8.0f ) );
		idEntity* ent = NULL;
		if( !gameLocal.SpawnEntityDef( args, &ent ) || ent == NULL )
		{
			ObsTest_FailB1( "failed to spawn crate" );
			return;
		}
		ObsTest_SetMoveableBoxHull( ent, crateBox, 80.0f );
		idEntityPtr<idEntity> ptr;
		ptr = ent;
		st.crates.Append( ptr );
	}

	// 20 barrels (Tier 2A: 32x32x44u, mass 80); barrel[0] placed at kickOrigin with clear runway
	for( int i = 0; i < 20; i++ )
	{
		idDict args;
		args.Set( "classname", "moveable_barrel1" );
		args.Set( "mass", "80" );
		args.Set( "nodrop", "1" );
		const idVec3 pos = ( i == 0 )
			? kickOrigin
			: ( base + idVec3( 128.0f + ( float )( i % 5 ) * 48.0f, 128.0f + ( float )( i / 5 ) * 48.0f, 8.0f ) );
		args.SetVector( "origin", pos );
		idEntity* ent = NULL;
		if( !gameLocal.SpawnEntityDef( args, &ent ) || ent == NULL )
		{
			ObsTest_FailB1( "failed to spawn barrel" );
			return;
		}
		ObsTest_SetMoveableBoxHull( ent, barrelBox, 80.0f );
		idEntityPtr<idEntity> ptr;
		ptr = ent;
		st.barrels.Append( ptr );
	}

	// 10 light cans (Tier 1 -> NONE: 12x12x14u, mass 10)
	for( int i = 0; i < 10; i++ )
	{
		idDict args;
		args.Set( "classname", "moveable_cannister" );
		args.Set( "mass", "10" );
		args.Set( "nodrop", "1" );
		args.SetVector( "origin", base + idVec3( -120.0f + ( float )i * 24.0f, -128.0f, 8.0f ) );
		idEntity* ent = NULL;
		if( !gameLocal.SpawnEntityDef( args, &ent ) || ent == NULL )
		{
			ObsTest_FailB1( "failed to spawn can" );
			return;
		}
		ObsTest_SetMoveableBoxHull( ent, canBox, 10.0f );
		idEntityPtr<idEntity> ptr;
		ptr = ent;
		st.cans.Append( ptr );
	}

	// 1 heavy barricade (natural heuristic Tier 2B via 96x48x64u + mass 300 + notPushable 1)
	{
		idDict args;
		args.Set( "classname", "moveable_metalbox1" );
		args.Set( "mass", "300" );
		args.Set( "notPushable", "1" );
		args.Set( "nodrop", "1" );
		args.SetVector( "origin", base + idVec3( -240.0f, -128.0f, 8.0f ) );
		idEntity* ent = NULL;
		if( !gameLocal.SpawnEntityDef( args, &ent ) || ent == NULL )
		{
			ObsTest_FailB1( "failed to spawn heavy barricade" );
			return;
		}
		ObsTest_SetMoveableBoxHull( ent, heavyBox, 300.0f );
		st.heavyBarricade = ent;
	}

	// 1 mover/static-bound crate (must be excluded -> NONE)
	{
		idDict masterArgs;
		masterArgs.Set( "classname", "func_static" );
		masterArgs.Set( "solid", "0" );
		masterArgs.Set( "mins", "-8 -8 0" );
		masterArgs.Set( "maxs", "8 8 16" );
		masterArgs.SetVector( "origin", base + idVec3( -240.0f, -192.0f, 8.0f ) );
		idEntity* masterEnt = NULL;
		if( !gameLocal.SpawnEntityDef( masterArgs, &masterEnt ) || masterEnt == NULL )
		{
			ObsTest_FailB1( "failed to spawn bind master" );
			return;
		}
		st.bindMaster = masterEnt;

		idDict crateArgs;
		crateArgs.Set( "classname", "moveable_metalbox1" );
		crateArgs.Set( "mass", "80" );
		crateArgs.Set( "nodrop", "1" );
		crateArgs.SetVector( "origin", base + idVec3( -240.0f, -192.0f, 24.0f ) );
		idEntity* boundEnt = NULL;
		if( !gameLocal.SpawnEntityDef( crateArgs, &boundEnt ) || boundEnt == NULL )
		{
			ObsTest_FailB1( "failed to spawn bound crate" );
			return;
		}
		ObsTest_SetMoveableBoxHull( boundEnt, crateBox, 80.0f );
		boundEnt->Bind( masterEnt, true );
		st.boundCrate = boundEnt;
	}

	// 1 brokenModel crate (Killed() swaps visual model but preserves collision -> stays registered with identical bounds & gridSlot)
	{
		idDict args;
		args.Set( "classname", "moveable_metalbox1" );
		args.Set( "mass", "80" );
		args.Set( "nodrop", "1" );
		args.Set( "health", "10" );
		args.Set( "broken", "models/mapobjects/lofi/suzanne/suzanne.obj" );
		args.SetVector( "origin", base + idVec3( -160.0f, -192.0f, 8.0f ) );
		idEntity* ent = NULL;
		if( !gameLocal.SpawnEntityDef( args, &ent ) || ent == NULL )
		{
			ObsTest_FailB1( "failed to spawn brokenModel crate" );
			return;
		}
		ObsTest_SetMoveableBoxHull( ent, crateBox, 80.0f );
		st.brokenCrate = ent;
	}

	// 1 SetOrigin-teleported resting crate
	{
		st.teleportP0 = base + idVec3( -80.0f, -192.0f, 8.0f );
		st.teleportP1 = ObsTest_FindTeleportTarget( st.teleportP0 );
		idDict args;
		args.Set( "classname", "moveable_metalbox1" );
		args.Set( "mass", "80" );
		args.Set( "nodrop", "1" );
		args.SetVector( "origin", st.teleportP0 );
		idEntity* ent = NULL;
		if( !gameLocal.SpawnEntityDef( args, &ent ) || ent == NULL )
		{
			ObsTest_FailB1( "failed to spawn teleport crate" );
			return;
		}
		ObsTest_SetMoveableBoxHull( ent, crateBox, 80.0f );
		st.teleportCrate = ent;
	}

	// 1 intact brittle fracture barrier (tagged aas_obstacle 1; use planar ceilingsign.obj present in farm assets)
	{
		idDict args;
		args.Set( "classname", "func_fracture" );
		args.Set( "model", "models/mapobjects/signs/ceilingsign/ceilingsign.obj" );
		args.Set( "aas_obstacle", "1" );
		args.Set( "maxShardArea", "4096" );
		args.Set( "health", "10" );
		args.SetVector( "origin", base + idVec3( 0.0f, -192.0f, 8.0f ) );
		idEntity* ent = NULL;
		if( gameLocal.SpawnEntityDef( args, &ent ) && ent != NULL && ent->IsType( idBrittleFracture::Type ) )
		{
			const idBrittleFracture* frac = static_cast<const idBrittleFracture*>( ent );
			if( !frac->IsBroken() && ( ent->GetPhysics()->GetContents( -1 ) & CONTENTS_SOLID ) != 0 )
			{
				st.fractureEnt = ent;
				st.hasFracture = true;
			}
			else
			{
				delete ent;
			}
		}
		if( !st.hasFracture )
		{
			ObsTest_FailB1( "failed to spawn intact solid func_fracture" );
			return;
		}
	}

	st.spawnTime = gameLocal.time;
	st.phase = OBSTEST_B1_PREDWELL;
	gameLocal.Printf( "aiDynObsTest b1: started at t=%d ms (waiting for pre-dwell, post-dwell, and mutations)\n", gameLocal.time );
}

/*
================
idGameLocal::TickAIDynObsTest
================
*/
void idGameLocal::TickAIDynObsTest()
{
	obsTestState_t& st = ObsTest_State();
	if( st.phase == OBSTEST_IDLE )
	{
		return;
	}

	const int settleMs = Max( 0, ai_dynObsSettleMs.GetInteger() );

	if( st.phase == OBSTEST_B1_PREDWELL )
	{
		// First tic after spawn (DrainDynamicObstacleQueue just ran)
		if( settleMs >= 50 && ( time - st.spawnTime ) < settleMs )
		{
			for( int i = 0; i < st.crates.Num(); i++ )
			{
				idEntity* e = st.crates[i].GetEntity();
				if( e == NULL || obsTrack[e->entityNumber].state != OBS_STATE_PENDING_SETTLE )
				{
					ObsTest_FailB1( "pre-dwell crate not PENDING_SETTLE" );
					return;
				}
			}
			for( int i = 0; i < st.barrels.Num(); i++ )
			{
				idEntity* e = st.barrels[i].GetEntity();
				if( e == NULL || obsTrack[e->entityNumber].state != OBS_STATE_PENDING_SETTLE )
				{
					ObsTest_FailB1( "pre-dwell barrel not PENDING_SETTLE" );
					return;
				}
			}
			for( int i = 0; i < st.cans.Num(); i++ )
			{
				idEntity* e = st.cans[i].GetEntity();
				if( e == NULL || obsTrack[e->entityNumber].state != OBS_STATE_NONE )
				{
					ObsTest_FailB1( "pre-dwell light can not NONE" );
					return;
				}
			}
			idEntity* bound = st.boundCrate.GetEntity();
			if( bound == NULL || obsTrack[bound->entityNumber].state != OBS_STATE_NONE )
			{
				ObsTest_FailB1( "pre-dwell bound crate not NONE" );
				return;
			}
		}
		st.phase = OBSTEST_B1_POSTDWELL;
		return;
	}

	if( st.phase == OBSTEST_B1_POSTDWELL )
	{
		const int elapsed = time - st.spawnTime;
		if( elapsed < settleMs + 80 )
		{
			return;
		}
		if( obsDirtyQueues[obsDirtyActive].Num() > 0 && elapsed < settleMs + 2000 )
		{
			return;
		}

		// Verify post-dwell registrations
		for( int i = 0; i < st.cans.Num(); i++ )
		{
			idEntity* e = st.cans[i].GetEntity();
			if( e == NULL || obsTrack[e->entityNumber].state != OBS_STATE_NONE )
			{
				ObsTest_FailB1( "post-dwell light can not NONE" );
				return;
			}
		}
		idEntity* bound = st.boundCrate.GetEntity();
		if( bound == NULL || obsTrack[bound->entityNumber].state != OBS_STATE_NONE )
		{
			ObsTest_FailB1( "post-dwell bound crate not NONE" );
			return;
		}
		for( int i = 0; i < st.crates.Num(); i++ )
		{
			idEntity* e = st.crates[i].GetEntity();
			if( e == NULL || obsTrack[e->entityNumber].state != OBS_STATE_REGISTERED_2A || obsTrack[e->entityNumber].gridSlot < 0 )
			{
				ObsTest_FailB1( "post-dwell crate not REGISTERED_2A" );
				return;
			}
		}
		for( int i = 0; i < st.barrels.Num(); i++ )
		{
			idEntity* e = st.barrels[i].GetEntity();
			if( e == NULL || obsTrack[e->entityNumber].state != OBS_STATE_REGISTERED_2A || obsTrack[e->entityNumber].gridSlot < 0 )
			{
				ObsTest_FailB1( "post-dwell barrel not REGISTERED_2A" );
				return;
			}
		}
		idEntity* heavy = st.heavyBarricade.GetEntity();
		if( heavy == NULL || obsTrack[heavy->entityNumber].state != OBS_STATE_REGISTERED_2B
			|| obsTrack[heavy->entityNumber].gridSlot < 0
			|| ( aasList.Num() > 0 && obsTrack[heavy->entityNumber].aasHandle < 0 ) )
		{
			ObsTest_FailB1( "post-dwell heavy barricade not REGISTERED_2B with valid aasHandle" );
			return;
		}
		idEntity* broken = st.brokenCrate.GetEntity();
		if( broken == NULL || obsTrack[broken->entityNumber].state != OBS_STATE_REGISTERED_2A || obsTrack[broken->entityNumber].gridSlot < 0 )
		{
			ObsTest_FailB1( "post-dwell brokenModel crate not REGISTERED_2A" );
			return;
		}
		st.savedBrokenGridSlot = obsTrack[broken->entityNumber].gridSlot;
		st.savedBrokenBounds = obsTrack[broken->entityNumber].registeredBounds;

		idEntity* tele = st.teleportCrate.GetEntity();
		if( tele == NULL || obsTrack[tele->entityNumber].state != OBS_STATE_REGISTERED_2A
			|| !ObsTest_PropGridContainsEntity( st.teleportP0, 48.0f, tele->entityNumber ) )
		{
			ObsTest_FailB1( "post-dwell teleport crate not registered at P0" );
			return;
		}

		if( st.hasFracture )
		{
			idEntity* frac = st.fractureEnt.GetEntity();
			if( frac == NULL || obsTrack[frac->entityNumber].state != OBS_STATE_REGISTERED_2B
				|| ( aasList.Num() > 0 && obsTrack[frac->entityNumber].aasHandle < 0 ) )
			{
				ObsTest_FailB1( "post-dwell intact brittle fracture not REGISTERED_2B" );
				return;
			}
		}

		// Trigger mutations
		broken->Killed( NULL, NULL, 100, vec3_zero, 0 );

		tele->GetPhysics()->SetOrigin( st.teleportP1 );
		tele->GetPhysics()->PutToRest();

		// Fable M7: move the bind master and verify boundCrate stays excluded with 0 ghost walls
		idEntity* masterEnt = st.bindMaster.GetEntity();
		if( masterEnt != NULL )
		{
			masterEnt->SetOrigin( masterEnt->GetPhysics()->GetOrigin() + idVec3( 64.0f, 0.0f, 0.0f ) );
		}

		// Fable M7: hide crates[1] to verify Hide() removes its prop grid slot cleanly
		if( st.crates.Num() > 1 && st.crates[1].GetEntity() != NULL )
		{
			st.crates[1].GetEntity()->Hide();
		}

		idEntity* barrel0 = st.barrels[0].GetEntity();
		st.kickStartOrigin = barrel0->GetPhysics()->GetOrigin();
		barrel0->GetPhysics()->ApplyImpulse( 0, st.kickStartOrigin, st.kickDir * ( barrel0->GetPhysics()->GetMass() * 450.0f ) );

		if( st.hasFracture )
		{
			idEntity* frac = st.fractureEnt.GetEntity();
			if( frac != NULL )
			{
				frac->Killed( NULL, NULL, 100, vec3_zero, 0 );
			}
		}

		st.mutateTime = time;
		st.checkedImmediateMutate = false;
		st.barrelKickedUnreg = false;
		st.phase = OBSTEST_B1_MUTATIONS;
		return;
	}

	if( st.phase == OBSTEST_B1_MUTATIONS )
	{
		idEntity* broken = st.brokenCrate.GetEntity();
		idEntity* tele = st.teleportCrate.GetEntity();
		idEntity* barrel0 = st.barrels[0].GetEntity();
		if( broken == NULL || tele == NULL || barrel0 == NULL )
		{
			ObsTest_FailB1( "test entity disappeared during mutation phase" );
			return;
		}

		// Immediate post-mutation check (first tic after mutations drained)
		if( !st.checkedImmediateMutate && time > st.mutateTime )
		{
			st.checkedImmediateMutate = true;

			if( ObsTest_PropGridContainsEntity( st.teleportP0, 48.0f, tele->entityNumber ) )
			{
				ObsTest_FailB1( "ghost obstacle left at P0 after SetOrigin+PutToRest" );
				return;
			}
			if( obsTrack[broken->entityNumber].state != OBS_STATE_REGISTERED_2A
				|| obsTrack[broken->entityNumber].gridSlot != st.savedBrokenGridSlot
				|| obsTrack[broken->entityNumber].registeredBounds != st.savedBrokenBounds )
			{
				ObsTest_FailB1( "brokenModel crate changed registration/bounds/slot after Killed()" );
				return;
			}
			if( st.hasFracture )
			{
				idEntity* frac = st.fractureEnt.GetEntity();
				if( frac != NULL && ( obsTrack[frac->entityNumber].state != OBS_STATE_NONE
					|| obsTrack[frac->entityNumber].aasHandle >= 0
					|| obsTrack[frac->entityNumber].gridSlot >= 0 ) )
				{
					ObsTest_FailB1( "broken brittle fracture was not unregistered" );
					return;
				}
			}
			if( st.crates.Num() > 1 && st.crates[1].GetEntity() != NULL )
			{
				const int hidNum = st.crates[1].GetEntity()->entityNumber;
				if( obsTrack[hidNum].state != OBS_STATE_NONE || obsTrack[hidNum].gridSlot >= 0 )
				{
					ObsTest_FailB1( "hidden crate was not unregistered" );
					return;
				}
			}
			idEntity* bound = st.boundCrate.GetEntity();
			if( bound == NULL || obsTrack[bound->entityNumber].state != OBS_STATE_NONE || obsTrack[bound->entityNumber].gridSlot >= 0 )
			{
				ObsTest_FailB1( "moved bound crate did not remain excluded" );
				return;
			}
		}

		// Track kicked barrel moving > 20u and unregistering with zero ghost at kickStartOrigin
		if( !st.barrelKickedUnreg )
		{
			const float movedDist = ( barrel0->GetPhysics()->GetOrigin() - st.kickStartOrigin ).Length();
			if( movedDist > 20.0f
				&& obsTrack[barrel0->entityNumber].state == OBS_STATE_NONE
				&& !ObsTest_PropGridContainsEntity( st.kickStartOrigin, 48.0f, barrel0->entityNumber ) )
			{
				st.barrelKickedUnreg = true;
			}
		}

		const int elapsed = time - st.mutateTime;
		if( elapsed < settleMs + 150 )
		{
			return;
		}
		if( !st.barrelKickedUnreg && elapsed < settleMs + 2000 )
		{
			return;
		}

		if( !st.barrelKickedUnreg )
		{
			ObsTest_FailB1( "kicked barrel did not unregister after moving > 20u" );
			return;
		}
		if( obsTrack[broken->entityNumber].state != OBS_STATE_REGISTERED_2A
			|| obsTrack[broken->entityNumber].gridSlot != st.savedBrokenGridSlot
			|| obsTrack[broken->entityNumber].registeredBounds != st.savedBrokenBounds )
		{
			ObsTest_FailB1( "brokenModel crate registration drifted after dwell" );
			return;
		}
		if( obsTrack[tele->entityNumber].state != OBS_STATE_REGISTERED_2A
			|| obsTrack[tele->entityNumber].gridSlot < 0
			|| !ObsTest_PropGridContainsEntity( st.teleportP1, 48.0f, tele->entityNumber )
			|| ObsTest_PropGridContainsEntity( st.teleportP0, 48.0f, tele->entityNumber ) )
		{
			ObsTest_FailB1( "teleport crate failed to re-register cleanly at P1 with 0 ghost at P0" );
			return;
		}

		Printf( "GATE_B1: PASS\n" );
		ObsTest_Cleanup();
	}
}

/*
================
ObsTest_SeedB3
================
*/
static void ObsTest_SeedB3()
{
	const idVec3 base = ObsTest_FindClearOrigin( false );
	const idBounds crateBox( idVec3( -20.0f, -20.0f, 0.0f ), idVec3( 20.0f, 20.0f, 40.0f ) );
	const idBounds heavyBox( idVec3( -48.0f, -24.0f, 0.0f ), idVec3( 48.0f, 24.0f, 64.0f ) );

	int spawned2A = 0;
	int spawned2B = 0;
	int spawnedFrac = 0;

	// 2 Tier-2A crates (40x40x40, mass 80)
	for( int i = 0; i < 2; i++ )
	{
		idDict args;
		args.Set( "classname", "moveable_metalbox1" );
		args.Set( "mass", "80" );
		args.Set( "nodrop", "1" );
		args.SetVector( "origin", base + idVec3( -128.0f + ( float )i * 96.0f, 128.0f, 8.0f ) );
		idEntity* ent = NULL;
		if( gameLocal.SpawnEntityDef( args, &ent ) && ent != NULL )
		{
			ObsTest_SetMoveableBoxHull( ent, crateBox, 80.0f );
			spawned2A++;
		}
	}

	// 1 Tier-2B heavy barricade (96x48x64, mass 300, notPushable 1)
	{
		idDict args;
		args.Set( "classname", "moveable_metalbox1" );
		args.Set( "mass", "300" );
		args.Set( "notPushable", "1" );
		args.Set( "nodrop", "1" );
		args.SetVector( "origin", base + idVec3( -128.0f, -128.0f, 8.0f ) );
		idEntity* ent = NULL;
		if( gameLocal.SpawnEntityDef( args, &ent ) && ent != NULL )
		{
			ObsTest_SetMoveableBoxHull( ent, heavyBox, 300.0f );
			spawned2B++;
		}
	}

	// 1 intact solid brittle fracture barrier (aas_obstacle 1)
	{
		idDict args;
		args.Set( "classname", "func_fracture" );
		args.Set( "model", "models/mapobjects/signs/ceilingsign/ceilingsign.obj" );
		args.Set( "aas_obstacle", "1" );
		args.Set( "maxShardArea", "4096" );
		args.Set( "health", "10" );
		args.SetVector( "origin", base + idVec3( 64.0f, -128.0f, 8.0f ) );
		idEntity* ent = NULL;
		if( gameLocal.SpawnEntityDef( args, &ent ) && ent != NULL && ent->IsType( idBrittleFracture::Type ) )
		{
			const idBrittleFracture* frac = static_cast<const idBrittleFracture*>( ent );
			if( !frac->IsBroken() && ( ent->GetPhysics()->GetContents( -1 ) & CONTENTS_SOLID ) != 0 )
			{
				spawnedFrac++;
			}
			else
			{
				delete ent;
			}
		}
	}

	gameLocal.Printf( "OBS_B3_SEED: spawned dyn2A=%d dyn2B=%d frac2B=%d\n", spawned2A, spawned2B, spawnedFrac );
}

/*
================
AIDynObsTest_Command_f
================
*/
void AIDynObsTest_Command_f( const idCmdArgs& args )
{
	if( gameLocal.GameState() != GAMESTATE_ACTIVE || gameLocal.world == NULL )
	{
		gameLocal.Printf( "aiDynObsTest: requires an active loaded map\n" );
		return;
	}
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	if( common->IsClient() )
	{
		gameLocal.Printf( "aiDynObsTest: server/host only\n" );
		return;
	}
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "Usage: aiDynObsTest <b1 | b2_stress | b3_seed | dump_hash | verify>\n" );
		return;
	}

	const char* mode = args.Argv( 1 );
	if( idStr::Icmp( mode, "dump_hash" ) == 0 )
	{
		ObsTest_DumpHash();
	}
	else if( idStr::Icmp( mode, "verify" ) == 0 )
	{
		ObsTest_VerifyOverlay();
	}
	else if( idStr::Icmp( mode, "b2_stress" ) == 0 )
	{
		ObsTest_RunB2Stress();
	}
	else if( idStr::Icmp( mode, "b1" ) == 0 )
	{
		ObsTest_StartB1();
	}
	else if( idStr::Icmp( mode, "b3_seed" ) == 0 )
	{
		ObsTest_SeedB3();
	}
	else
	{
		gameLocal.Printf( "aiDynObsTest: unknown subcommand '%s' (expected b1, b2_stress, b3_seed, dump_hash, or verify)\n", mode );
	}
}

// ============================================================================
// WP-AD8 Automated Gate Test Harness (aasStaticPropTest d1 | d2 | verify)
// ============================================================================

static void StaticPropTest_RunD1()
{
	const int numRows = gameLocal.staticProps.Num();
	if( numRows <= 0 )
	{
		gameLocal.Printf( "GATE_AD8_D1: FAIL (staticProps.Num() == 0; enable staticPropRows or g_staticPropRows 1)\n" );
		return;
	}
	if( !gameLocal.staticProps.IsLinked() )
	{
		gameLocal.Printf( "GATE_AD8_D1: FAIL (staticProps.IsLinked() == false; rows=%d)\n", numRows );
		return;
	}

	const size_t tableBytes = gameLocal.staticProps.MemoryBytes();
	const double perRowBytes = ( ( double )tableBytes / ( double )numRows ) + 96.0;
	const double staticEntBytes = ( double )sizeof( idStaticEntity );
	const double ratio = ( staticEntBytes > 0.0 ) ? ( perRowBytes / staticEntBytes ) : 1.0;
	if( ratio > 0.60 )
	{
		gameLocal.Printf( "GATE_AD8_D1: FAIL (memory ratio %.3f > 0.60; perRow=%.1fB vs sizeof(idStaticEntity)=%uB)\n",
						  ratio, perRowBytes, ( unsigned int )sizeof( idStaticEntity ) );
		return;
	}

	static const idVec3 probeDirs[14] =
	{
		idVec3(  1.0f,  0.0f,  0.0f ),
		idVec3( -1.0f,  0.0f,  0.0f ),
		idVec3(  0.0f,  1.0f,  0.0f ),
		idVec3(  0.0f, -1.0f,  0.0f ),
		idVec3(  0.0f,  0.0f,  1.0f ),
		idVec3(  0.0f,  0.0f, -1.0f ),
		idVec3(  1.0f,  1.0f,  0.5f ),
		idVec3( -1.0f,  1.0f,  0.5f ),
		idVec3(  1.0f, -1.0f,  0.5f ),
		idVec3( -1.0f, -1.0f,  0.5f ),
		idVec3(  1.0f,  1.0f, -0.5f ),
		idVec3( -1.0f,  1.0f, -0.5f ),
		idVec3(  1.0f, -1.0f, -0.5f ),
		idVec3( -1.0f, -1.0f, -0.5f )
	};

	const idTraceModel boxTrm( idBounds( idVec3( -2.0f, -2.0f, -2.0f ), idVec3( 2.0f, 2.0f, 2.0f ) ) );
	idClipModel probeMdl( boxTrm, false );

	const int targetRows = Min( 8, numRows );
	const int stride = Max( 1, numRows / targetRows );
	int testedRows = 0;

	// Pass 0 samples evenly across the map; pass 1 fills from remaining rows if any sampled prop was fully embedded in world solid
	for( int pass = 0; pass < 2 && testedRows < targetRows; pass++ )
	{
		for( int r = 0; r < numRows && testedRows < targetRows; r++ )
		{
			const bool isStrideSample = ( ( r % stride ) == 0 );
			if( pass == 0 && !isStrideSample )
			{
				continue;
			}
			if( pass == 1 && isStrideSample )
			{
				continue;
			}

			const idClipModel* cm = gameLocal.staticProps.GetClipModel( r );
			if( cm == NULL || !cm->IsEnabled() || ( cm->GetContents() & CONTENTS_SOLID ) == 0 )
			{
				continue;
			}
			const cmHandle_t handle = cm->Handle();
			if( handle <= 0 )
			{
				gameLocal.Printf( "GATE_AD8_D1: FAIL (row %d has invalid cmHandle %d)\n", r, ( int )handle );
				return;
			}

			const idBounds& ab = cm->GetAbsBounds();
			if( ab.IsCleared() )
			{
				gameLocal.Printf( "GATE_AD8_D1: FAIL (row %d has cleared absBounds)\n", r );
				return;
			}

			const idVec3 center = ab.GetCenter();
			const idVec3 half = ( ab[1] - ab[0] ) * 0.5f;
			const float probeDist = half.Length() + 16.0f;

			for( int d = 0; d < 14; d++ )
			{
				idVec3 dir = probeDirs[d];
				dir.Normalize();
				const idVec3 localStart = center + dir * probeDist;

				trace_t localTr;
				collisionModelManager->Translation( &localTr, localStart, center, NULL, mat3_identity, CONTENTS_SOLID, handle, cm->GetOrigin(), cm->GetAxis() );
				if( localTr.fraction <= 0.0f || localTr.fraction >= 1.0f )
				{
					continue;
				}

				const idVec3 hitPt = localTr.endpos;
				const idVec3 ptStart = hitPt + dir * 4.0f;
				const idVec3 ptEnd = hitPt - dir * 2.0f;

				trace_t trPt;
				gameLocal.clip.TracePoint( trPt, ptStart, ptEnd, CONTENTS_SOLID, NULL );
				if( trPt.fraction <= 0.0f || trPt.fraction >= 1.0f || trPt.c.entityNum != ENTITYNUM_WORLD || trPt.c.id != r + 1 )
				{
					continue;
				}

				const idVec3 boxStart = hitPt + dir * 8.0f;
				trace_t trBox;
				gameLocal.clip.Translation( trBox, boxStart, ptEnd, &probeMdl, mat3_identity, CONTENTS_SOLID, NULL );
				if( trBox.fraction <= 0.0f || trBox.fraction >= 1.0f || trBox.c.entityNum != ENTITYNUM_WORLD || trBox.c.id != r + 1 )
				{
					continue;
				}

				if( trPt.c.id < 1 || trBox.c.id < 1
					|| CLIPMODEL_ID_TO_JOINT_HANDLE( trPt.c.id ) != INVALID_JOINT
					|| CLIPMODEL_ID_TO_JOINT_HANDLE( trBox.c.id ) != INVALID_JOINT )
				{
					gameLocal.Printf( "GATE_AD8_D1: FAIL (row %d invalid id/joint: ptId=%d boxId=%d)\n", r, trPt.c.id, trBox.c.id );
					return;
				}

				idFixedWinding ptWinding;
				if( !gameLocal.clip.GetModelContactFeature( trPt.c, NULL, ptWinding ) || ptWinding.GetNumPoints() <= 0 )
				{
					gameLocal.Printf( "GATE_AD8_D1: FAIL (row %d TracePoint GetModelContactFeature failed; pts=%d)\n", r, ptWinding.GetNumPoints() );
					return;
				}

				idFixedWinding boxWinding;
				if( !gameLocal.clip.GetModelContactFeature( trBox.c, NULL, boxWinding ) || boxWinding.GetNumPoints() <= 0 )
				{
					gameLocal.Printf( "GATE_AD8_D1: FAIL (row %d Translation GetModelContactFeature failed; pts=%d)\n", r, boxWinding.GetNumPoints() );
					return;
				}

				testedRows++;
				break;
			}
		}
	}

	if( testedRows <= 0 )
	{
		gameLocal.Printf( "GATE_AD8_D1: FAIL (0 of %d static prop rows hit via TracePoint+Translation)\n", numRows );
		return;
	}

	gameLocal.Printf( "GATE_AD8_D1: PASS (rows=%d tested=%d perRow=%.1fB staticEnt=%uB ratio=%.3f bytes=%" PRIuSIZE ")\n",
					  numRows, testedRows, perRowBytes, ( unsigned int )sizeof( idStaticEntity ), ratio, tableBytes );
}

static void StaticPropTest_RunD2()
{
	const idMapFile* mapFile = gameLocal.GetLoadedMap();
	if( mapFile == NULL )
	{
		gameLocal.Printf( "GATE_AD8_D2: FAIL (no loaded mapFile)\n" );
		return;
	}
	const int numAAS = gameLocal.NumAAS();
	if( numAAS <= 0 )
	{
		gameLocal.Printf( "GATE_AD8_D2: FAIL (no AAS loaded)\n" );
		return;
	}

	int numBinaryAAS = 0;
	int crcMatchedAAS = 0;
	int propObstacleAAS = 0;
	int totalPropRecords = 0;
	int verifiedGathers = 0;

	for( int i = 0; i < numAAS; i++ )
	{
		const idAAS* aas = gameLocal.GetAAS( i );
		if( aas == NULL || !aas->LoadedFromBinary() )
		{
			continue;
		}
		numBinaryAAS++;

		const uint32 baasCRC = aas->GetPropBakeCRC();
		if( baasCRC == 0u )
		{
			gameLocal.Printf( "GATE_AD8_D2: FAIL (AAS '%s' has propBakeCRC == 0)\n", gameLocal.GetAASName( i ) );
			return;
		}
		const uint32 expectedCRC = AAS_ComputeStaticPropBakeCRC( mapFile, collisionModelManager, gameLocal.GetAASName( i ), gameLocal.staticPropRowsActive ? 1 : 0 );
		if( baasCRC != expectedCRC )
		{
			gameLocal.Printf( "GATE_AD8_D2: FAIL (AAS '%s' propBakeCRC mismatch: baas=0x%08x vs map=0x%08x)\n",
							  gameLocal.GetAASName( i ), baasCRC, expectedCRC );
			return;
		}
		crcMatchedAAS++;

		if( aas->HasPropObstacles() )
		{
			propObstacleAAS++;
			const int nRecs = aas->GetNumPropRecords();
			totalPropRecords += nRecs;

			const idVec2* hullVerts = aas->GetPropHullVerts();
			if( hullVerts == NULL || aas->GetNumPropHullVerts() <= 0 )
			{
				gameLocal.Printf( "GATE_AD8_D2: FAIL (AAS '%s' has %d PROP records but no hull verts)\n", gameLocal.GetAASName( i ), nRecs );
				return;
			}

			int aasGatheredHits = 0;
			const int sampleCount = Min( 8, nRecs );
			for( int r = 0; r < sampleCount; r++ )
			{
				const baasPropRecord_t& rec = aas->GetPropRecord( r );
				const idBounds qBounds(
					idVec3( rec.boundsMin.x - 4.0f, rec.boundsMin.y - 4.0f, rec.minZ - 4.0f ),
					idVec3( rec.boundsMax.x + 4.0f, rec.boundsMax.y + 4.0f, rec.maxZ + 4.0f ) );
				int gathered[64];
				const int nGathered = aas->GatherPropObstaclesInBounds( qBounds, gathered, 64 );
				if( nGathered > 0 )
				{
					aasGatheredHits++;
					verifiedGathers += nGathered;
				}
			}
			if( nRecs > 0 && aasGatheredHits == 0 )
			{
				gameLocal.Printf( "GATE_AD8_D2: FAIL (AAS '%s' GatherPropObstaclesInBounds returned 0 around %d sampled PROP records)\n",
								  gameLocal.GetAASName( i ), sampleCount );
				return;
			}
		}
	}

	if( numBinaryAAS == 0 || crcMatchedAAS == 0 )
	{
		gameLocal.Printf( "GATE_AD8_D2: FAIL (no binary .baas with valid propBakeCRC loaded; binaryAAS=%d)\n", numBinaryAAS );
		return;
	}

	if( propObstacleAAS == 0 )
	{
		int smallPropRows = 0;
		const float minBakeRadius = aas_propBakeMinRadius.GetFloat();
		const int numRows = gameLocal.staticProps.Num();
		for( int r = 0; r < numRows; r++ )
		{
			if( !gameLocal.IsStaticPropRowAvoidable( r ) )
			{
				continue;
			}
			const idClipModel* cm = gameLocal.staticProps.GetClipModel( r );
			obs2DOBB_t obb;
			if( cm != NULL && ObsExtract2DOBB( cm->GetBounds(), cm->GetOrigin(), cm->GetAxis(), obb ) && obb.radius < minBakeRadius )
			{
				smallPropRows++;
			}
		}
		if( smallPropRows > 0 )
		{
			gameLocal.Printf( "GATE_AD8_D2: FAIL (map has %d <%.1fu static prop rows but no AAS has PROP obstacles)\n", smallPropRows, minBakeRadius );
			return;
		}
	}

	if( gameLocal.NumActivePropObstacles() <= 0 )
	{
		gameLocal.Printf( "GATE_AD8_D2: FAIL (NumActivePropObstacles() == 0)\n" );
		return;
	}

	gameLocal.Printf( "GATE_AD8_D2: PASS (binaryAAS=%d crcMatched=%d propAAS=%d propRecords=%d gathered=%d activeGridProps=%d)\n",
					  numBinaryAAS, crcMatchedAAS, propObstacleAAS, totalPropRecords, verifiedGathers, gameLocal.NumActivePropObstacles() );
}

static void StaticPropTest_RunVerify()
{
	const int numRows = gameLocal.staticProps.Num();
	int linkedCount = 0;
	int errors = 0;

	for( int r = 0; r < numRows; r++ )
	{
		const idClipModel* cm = gameLocal.staticProps.GetClipModel( r );
		if( cm == NULL )
		{
			errors++;
			continue;
		}
		if( cm->IsLinked() )
		{
			linkedCount++;
		}
		if( cm->GetEntity() != gameLocal.world || cm->GetId() != r + 1 || !cm->IsLinked() || !cm->IsEnabled() )
		{
			errors++;
		}
	}

	if( numRows > 0 && !gameLocal.staticProps.IsLinked() )
	{
		errors++;
	}

	if( errors == 0 )
	{
		gameLocal.Printf( "GATE_AD8_VERIFY: PASS (rows=%d, linked=%d, bytes=%" PRIuSIZE ")\n",
						  numRows, linkedCount, gameLocal.staticProps.MemoryBytes() );
	}
	else
	{
		gameLocal.Printf( "GATE_AD8_VERIFY: FAIL (errors=%d, rows=%d, linked=%d, isLinked=%d, bytes=%" PRIuSIZE ")\n",
						  errors, numRows, linkedCount, gameLocal.staticProps.IsLinked() ? 1 : 0, gameLocal.staticProps.MemoryBytes() );
	}
}

/*
================
AASStaticPropTest_Command_f
================
*/
void AASStaticPropTest_Command_f( const idCmdArgs& args )
{
	if( gameLocal.GameState() != GAMESTATE_ACTIVE || gameLocal.world == NULL )
	{
		gameLocal.Printf( "aasStaticPropTest: requires an active loaded map\n" );
		return;
	}
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	if( common->IsClient() )
	{
		gameLocal.Printf( "aasStaticPropTest: server/host only\n" );
		return;
	}
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "Usage: aasStaticPropTest <d1 | d2 | verify>\n" );
		return;
	}

	const char* mode = args.Argv( 1 );
	if( idStr::Icmp( mode, "d1" ) == 0 )
	{
		StaticPropTest_RunD1();
	}
	else if( idStr::Icmp( mode, "d2" ) == 0 )
	{
		StaticPropTest_RunD2();
	}
	else if( idStr::Icmp( mode, "verify" ) == 0 )
	{
		StaticPropTest_RunVerify();
	}
	else
	{
		gameLocal.Printf( "aasStaticPropTest: unknown subcommand '%s' (expected d1, d2, or verify)\n", mode );
	}
}

#endif // !defined( ID_RETAIL )
