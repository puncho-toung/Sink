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
