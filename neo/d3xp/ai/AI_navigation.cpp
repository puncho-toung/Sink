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

#include "../Game_local.h"

/***********************************************************************

	navigation

***********************************************************************/

/*
============
idAI::KickObstacles
============
*/
void idAI::KickObstacles( const idVec3& dir, float force, idEntity* alwaysKick )
{
	int i, numListedClipModels;
	idBounds clipBounds;
	idEntity* obEnt;
	idClipModel* clipModel;
	int clipmask;
	idVec3 org;
	idVec3 forceVec;
	idVec3 delta;
	idVec2 perpendicular;

	org = physicsObj.GetOrigin();

	// find all possible obstacles
	clipBounds = physicsObj.GetAbsBounds();
	clipBounds.TranslateSelf( dir * 32.0f );
	clipBounds.ExpandSelf( 8.0f );
	clipBounds.AddPoint( org );
	clipmask = physicsObj.GetClipMask();
	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	const int maxGather = gameLocal.clip.GetMaxGatherClipModels();
	idScratchScope scratch( "idAI::KickObstacles" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( maxGather );
	numListedClipModels = gameLocal.clip.ClipModelsTouchingBounds( clipBounds, clipmask, clipModelList, maxGather );
	scratch.Trim( clipModelList, numListedClipModels );
	//puncho end
	for( i = 0; i < numListedClipModels; i++ )
	{
		clipModel = clipModelList[i];
		obEnt = clipModel->GetEntity();
		if( obEnt == alwaysKick )
		{
			// we'll kick this one outside the loop
			continue;
		}

		if( !clipModel->IsTraceModel() )
		{
			continue;
		}

		if( obEnt->IsType( idMoveable::Type ) && obEnt->GetPhysics()->IsPushable() )
		{
			delta = obEnt->GetPhysics()->GetOrigin() - org;
			delta.NormalizeFast();
			perpendicular.x = -delta.y;
			perpendicular.y = delta.x;
			delta.z += 0.5f;
			delta.ToVec2() += perpendicular * gameLocal.random.CRandomFloat() * 0.5f;
			forceVec = delta * force * obEnt->GetPhysics()->GetMass();
			obEnt->ApplyImpulse( this, 0, obEnt->GetPhysics()->GetOrigin(), forceVec );
		}
	}

	if( alwaysKick )
	{
		delta = alwaysKick->GetPhysics()->GetOrigin() - org;
		delta.NormalizeFast();
		perpendicular.x = -delta.y;
		perpendicular.y = delta.x;
		delta.z += 0.5f;
		delta.ToVec2() += perpendicular * gameLocal.random.CRandomFloat() * 0.5f;
		forceVec = delta * force * alwaysKick->GetPhysics()->GetMass();
		alwaysKick->ApplyImpulse( this, 0, alwaysKick->GetPhysics()->GetOrigin(), forceVec );
	}
}

/*
============
ValidForBounds
============
*/
bool ValidForBounds( const idAASSettings* settings, const idBounds& bounds )
{
	int i;

	for( i = 0; i < 3; i++ )
	{
		if( bounds[0][i] < settings->boundingBoxes[0][0][i] )
		{
			return false;
		}
		if( bounds[1][i] > settings->boundingBoxes[0][1][i] )
		{
			return false;
		}
	}
	return true;
}

/*
=====================
idAI::SetAAS
=====================
*/
void idAI::SetAAS()
{
	idStr use_aas;

	memset( static_cast<void*>( areaMemo ), 0, sizeof( areaMemo ) );

	spawnArgs.GetString( "use_aas", NULL, use_aas );
	aas = gameLocal.GetAAS( use_aas );
	if( aas )
	{
		const idAASSettings* settings = aas->GetSettings();
		if( settings )
		{
			if( !ValidForBounds( settings, physicsObj.GetBounds() ) )
			{
				gameLocal.Error( "%s cannot use use_aas %s\n", name.c_str(), use_aas.c_str() );
			}
			float height = settings->maxStepHeight;
			physicsObj.SetMaxStepHeight( height );
			return;
		}
		else
		{
			aas = NULL;
		}
	}
	gameLocal.Printf( "WARNING: %s has no AAS file\n", name.c_str() );
}

/*
=====================
idAI::DrawRoute
=====================
*/
void idAI::DrawRoute() const
{
	if( aas && move.toAreaNum && move.moveCommand != MOVE_NONE && move.moveCommand != MOVE_WANDER && move.moveCommand != MOVE_FACE_ENEMY && move.moveCommand != MOVE_FACE_ENTITY && move.moveCommand != MOVE_TO_POSITION_DIRECT )
	{
		if( move.moveType == MOVETYPE_FLY )
		{
			aas->ShowFlyPath( physicsObj.GetOrigin(), move.toAreaNum, move.moveDest );
		}
		else
		{
			aas->ShowWalkPath( physicsObj.GetOrigin(), move.toAreaNum, move.moveDest );
		}
	}
}

/*
=====================
idAI::ReachedPos
=====================
*/
bool idAI::ReachedPos( const idVec3& pos, const moveCommand_t moveCommand ) const
{
	if( move.moveType == MOVETYPE_SLIDE )
	{
		idBounds bnds( idVec3( -4, -4.0f, -8.0f ), idVec3( 4.0f, 4.0f, 64.0f ) );
		bnds.TranslateSelf( physicsObj.GetOrigin() );
		if( bnds.ContainsPoint( pos ) )
		{
			return true;
		}
	}
	else
	{
		if( ( moveCommand == MOVE_TO_ENEMY ) || ( moveCommand == MOVE_TO_ENTITY ) )
		{
			if( physicsObj.GetAbsBounds().IntersectsBounds( idBounds( pos ).Expand( 8.0f ) ) )
			{
				return true;
			}
		}
		else
		{
			idBounds bnds( idVec3( -16.0, -16.0f, -8.0f ), idVec3( 16.0, 16.0f, 64.0f ) );
			bnds.TranslateSelf( physicsObj.GetOrigin() );
			if( bnds.ContainsPoint( pos ) )
			{
				return true;
			}
		}
	}
	return false;
}

/*
=====================
idAI::PointReachableAreaNum
=====================
*/
int idAI::PointReachableAreaNum( const idVec3& pos, const float boundsScale ) const
{
	int areaNum;
	idVec3 size;
	idBounds bounds;

	if( !aas )
	{
		return 0;
	}

	if( !ai_cacheCurrentArea.GetBool() )
	{
		size = aas->GetSettings()->boundingBoxes[0][1] * boundsScale;
		bounds[0] = -size;
		size.z = 32.0f;
		bounds[1] = size;

		if( move.moveType == MOVETYPE_FLY )
		{
			areaNum = aas->PointReachableAreaNum( pos, bounds, AREA_REACHABLE_WALK | AREA_REACHABLE_FLY );
		}
		else
		{
			areaNum = aas->PointReachableAreaNum( pos, bounds, AREA_REACHABLE_WALK );
		}

		return areaNum;
	}

	const int areaFlags = ( move.moveType == MOVETYPE_FLY ) ? ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) : AREA_REACHABLE_WALK;
	const uint32 rev = aas->GetAreaStateRev();

	for( int i = 0; i < 2; i++ )
	{
		const aiAreaMemoSlot_t& slot = areaMemo[i];
		if( slot.aas == aas &&
			slot.areaFlags == areaFlags &&
			slot.aasRev == rev &&
			memcmp( &slot.boundsScale, &boundsScale, sizeof( float ) ) == 0 &&
			memcmp( static_cast<const void*>( &slot.origin ), static_cast<const void*>( &pos ), sizeof( idVec3 ) ) == 0 )
		{
#if !defined( ID_RETAIL )
			if( ai_cacheCurrentAreaVerify.GetBool() )
			{
				size = aas->GetSettings()->boundingBoxes[0][1] * boundsScale;
				bounds[0] = -size;
				size.z = 32.0f;
				bounds[1] = size;
				const int liveArea = aas->PointReachableAreaNum( pos, bounds, areaFlags );
				if( liveArea != slot.areaNum )
				{
					gameLocal.areaMemoVerifyMismatches++;
					common->Error( "ai_cacheCurrentAreaVerify: idAI memo mismatch for ent %d slot %d (cached=%d, live=%d, rev=%u)",
						entityNumber, i, slot.areaNum, liveArea, rev );
				}
			}
#endif
			gameLocal.areaMemoHits++;
			return slot.areaNum;
		}
	}

	size = aas->GetSettings()->boundingBoxes[0][1] * boundsScale;
	bounds[0] = -size;
	size.z = 32.0f;
	bounds[1] = size;

	areaNum = aas->PointReachableAreaNum( pos, bounds, areaFlags );

	const idVec3& selfOrigin = physicsObj.GetOrigin();
	const int slotIdx = ( memcmp( static_cast<const void*>( &pos ), static_cast<const void*>( &selfOrigin ), sizeof( idVec3 ) ) == 0 ) ? 0 : 1;
	aiAreaMemoSlot_t& dst = areaMemo[slotIdx];
	dst.aas = aas;
	memcpy( static_cast<void*>( &dst.origin ), static_cast<const void*>( &pos ), sizeof( idVec3 ) );
	memcpy( &dst.boundsScale, &boundsScale, sizeof( float ) );
	dst.areaFlags = areaFlags;
	dst.aasRev = rev;
	dst.reserved = 0;
	dst.areaNum = areaNum;
	gameLocal.areaMemoMisses++;

	return areaNum;
}

/*
=====================
idAI::PointReachableAreaNumForEntity
=====================
*/
int idAI::PointReachableAreaNumForEntity( const idEntity* ent, const idVec3& pos, const float boundsScale ) const
{
	if( !aas )
	{
		return 0;
	}
	if( !ent || !ai_cacheCurrentArea.GetBool() )
	{
		return PointReachableAreaNum( pos, boundsScale );
	}

	// Fable M6: Only route through the shared entity slot when pos bitwise matches the entity's physics origin
	// so monster-specific projections (flyer offset, lastReachable/lastVisible) stay in per-AI areaMemo[1].
	const idVec3& entOrigin = ent->GetPhysics()->GetOrigin();
	if( memcmp( static_cast<const void*>( &pos ), static_cast<const void*>( &entOrigin ), sizeof( idVec3 ) ) != 0 )
	{
		return PointReachableAreaNum( pos, boundsScale );
	}

	const int areaFlags = ( move.moveType == MOVETYPE_FLY ) ? ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) : AREA_REACHABLE_WALK;
	return gameLocal.LookupActorAreaMemo( ent->entityNumber, aas, pos, areaFlags, boundsScale );
}

/*
=====================
idAI::PathToGoal
=====================
*/
bool idAI::PathToGoal( aasPath_t& path, int areaNum, const idVec3& origin, int goalAreaNum, const idVec3& goalOrigin ) const
{
	//puncho start - ai-harness: Path::Requests at the choke point, wherever it is called from (00-PLAN.md §2.1, D3);
	// pathFailed counts every false return, the three early outs included
	PROFILE_STATIC_DESC( descPath, "Path::Requests", ::Optick::Category::Navigation );
	idAIProfileScope scopePath( gameLocal.aiStats.usPath, descPath );
	gameLocal.aiStats.pathRequests++;
	//puncho end

	idVec3 org;
	idVec3 goal;

	if( !aas )
	{
		gameLocal.aiStats.pathFailed++;	//puncho - ai-harness
		return false;
	}

	org = origin;
	aas->PushPointIntoAreaNum( areaNum, org );
	if( !areaNum )
	{
		gameLocal.aiStats.pathFailed++;	//puncho - ai-harness
		return false;
	}

	goal = goalOrigin;
	aas->PushPointIntoAreaNum( goalAreaNum, goal );
	if( !goalAreaNum )
	{
		gameLocal.aiStats.pathFailed++;	//puncho - ai-harness
		return false;
	}

	//puncho start - ai-harness: the result is kept in a local so the failure can be counted
	bool found;
	if( move.moveType == MOVETYPE_FLY )
	{
		found = aas->FlyPathToGoal( path, areaNum, org, goalAreaNum, goal, travelFlags );
	}
	else
	{
		found = aas->WalkPathToGoal( path, areaNum, org, goalAreaNum, goal, travelFlags );
	}
	if( !found )
	{
		gameLocal.aiStats.pathFailed++;
	}
	return found;
	//puncho end
}

/*
=====================
idAI::TravelDistance

Returns the approximate travel distance from one position to the goal, or if no AAS, the straight line distance.

This is feakin' slow, so it's not good to do it too many times per frame.  It also is slower the further you
are from the goal, so try to break the goals up into shorter distances.
=====================
*/
float idAI::TravelDistance( const idVec3& start, const idVec3& end ) const
{
	int			fromArea;
	int			toArea;
	float		dist;
	idVec2		delta;
	aasPath_t	path;

	if( !aas )
	{
		// no aas, so just take the straight line distance
		delta = end.ToVec2() - start.ToVec2();
		dist = delta.LengthFast();

		if( ai_debugMove.GetBool() )
		{
			gameRenderWorld->DebugLine( colorBlue, start, end, 1, false );
			gameRenderWorld->DrawText( va( "%d", ( int )dist ), ( start + end ) * 0.5f, 0.1f, colorWhite, gameLocal.GetLocalPlayer()->viewAngles.ToMat3() );
		}

		return dist;
	}

	fromArea = PointReachableAreaNum( start );
	toArea = PointReachableAreaNum( end );

	if( !fromArea || !toArea )
	{
		// can't seem to get there
		return -1;
	}

	if( fromArea == toArea )
	{
		// same area, so just take the straight line distance
		delta = end.ToVec2() - start.ToVec2();
		dist = delta.LengthFast();

		if( ai_debugMove.GetBool() )
		{
			gameRenderWorld->DebugLine( colorBlue, start, end, 1, false );
			gameRenderWorld->DrawText( va( "%d", ( int )dist ), ( start + end ) * 0.5f, 0.1f, colorWhite, gameLocal.GetLocalPlayer()->viewAngles.ToMat3() );
		}

		return dist;
	}

	uint32 reachId = AAS_REACH_NONE;
	int travelTime;
	//puncho start - ai-harness: the direct route query is a Path::Requests leaf, braced at the call (00-PLAN.md §2.1)
	bool routed;
	{
		PROFILE_STATIC_DESC( descPath, "Path::Requests", ::Optick::Category::Navigation );
		idAIProfileScope scopePath( gameLocal.aiStats.usPath, descPath );
		routed = aas->RouteToGoalAreaId( fromArea, start, toArea, travelFlags, travelTime, reachId );
	}
	if( !routed )
	{
		return -1;
	}
	//puncho end

	if( ai_debugMove.GetBool() )
	{
		if( move.moveType == MOVETYPE_FLY )
		{
			aas->ShowFlyPath( start, toArea, end );
		}
		else
		{
			aas->ShowWalkPath( start, toArea, end );
		}
	}

	return travelTime;
}

/*
=====================
idAI::StopMove
=====================
*/
void idAI::StopMove( moveStatus_t status )
{
	AI_MOVE_DONE		= true;
	AI_FORWARD			= false;
	move.moveCommand	= MOVE_NONE;
	move.moveStatus		= status;
	move.toAreaNum		= 0;
	move.goalEntity		= NULL;
	move.moveDest		= physicsObj.GetOrigin();
	AI_DEST_UNREACHABLE	= false;
	AI_OBSTACLE_IN_PATH = false;
	AI_BLOCKED			= false;
	move.startTime		= gameLocal.time;
	move.duration		= 0;
	move.range			= 0.0f;
	move.speed			= 0.0f;
	move.anim			= 0;
	move.moveDir.Zero();
	move.lastMoveOrigin.Zero();
	move.lastMoveTime	= gameLocal.time;
}

/*
=====================
idAI::FaceEnemy

Continually face the enemy's last known position.  MoveDone is always true in this case.
=====================
*/
bool idAI::FaceEnemy()
{
	idActor* enemyEnt = enemy.GetEntity();
	if( !enemyEnt )
	{
		StopMove( MOVE_STATUS_DEST_NOT_FOUND );
		return false;
	}

	TurnToward( lastVisibleEnemyPos );
	move.goalEntity		= enemyEnt;
	move.moveDest		= physicsObj.GetOrigin();
	move.moveCommand	= MOVE_FACE_ENEMY;
	move.moveStatus		= MOVE_STATUS_WAITING;
	move.startTime		= gameLocal.time;
	move.speed			= 0.0f;
	AI_MOVE_DONE		= true;
	AI_FORWARD			= false;
	AI_DEST_UNREACHABLE = false;

	return true;
}

/*
=====================
idAI::FaceEntity

Continually face the entity position.  MoveDone is always true in this case.
=====================
*/
bool idAI::FaceEntity( idEntity* ent )
{
	if( !ent )
	{
		StopMove( MOVE_STATUS_DEST_NOT_FOUND );
		return false;
	}

	idVec3 entityOrg = ent->GetPhysics()->GetOrigin();
	TurnToward( entityOrg );
	move.goalEntity		= ent;
	move.moveDest		= physicsObj.GetOrigin();
	move.moveCommand	= MOVE_FACE_ENTITY;
	move.moveStatus		= MOVE_STATUS_WAITING;
	move.startTime		= gameLocal.time;
	move.speed			= 0.0f;
	AI_MOVE_DONE		= true;
	AI_FORWARD			= false;
	AI_DEST_UNREACHABLE = false;

	return true;
}

/*
=====================
idAI::DirectMoveToPosition
=====================
*/
bool idAI::DirectMoveToPosition( const idVec3& pos )
{
	if( ReachedPos( pos, move.moveCommand ) )
	{
		StopMove( MOVE_STATUS_DONE );
		return true;
	}

	move.moveDest		= pos;
	move.goalEntity		= NULL;
	move.moveCommand	= MOVE_TO_POSITION_DIRECT;
	move.moveStatus		= MOVE_STATUS_MOVING;
	move.startTime		= gameLocal.time;
	move.speed			= fly_speed;
	AI_MOVE_DONE		= false;
	AI_DEST_UNREACHABLE = false;
	AI_FORWARD			= true;

	if( move.moveType == MOVETYPE_FLY )
	{
		idVec3 dir = pos - physicsObj.GetOrigin();
		dir.Normalize();
		dir *= fly_speed;
		physicsObj.SetLinearVelocity( dir );
	}

	return true;
}

/*
=====================
idAI::MoveToEnemyHeight
=====================
*/
bool idAI::MoveToEnemyHeight()
{
	idActor*	enemyEnt = enemy.GetEntity();

	if( !enemyEnt || ( move.moveType != MOVETYPE_FLY ) )
	{
		StopMove( MOVE_STATUS_DEST_NOT_FOUND );
		return false;
	}

	move.moveDest.z		= lastVisibleEnemyPos.z + enemyEnt->EyeOffset().z + fly_offset;
	move.goalEntity		= enemyEnt;
	move.moveCommand	= MOVE_TO_ENEMYHEIGHT;
	move.moveStatus		= MOVE_STATUS_MOVING;
	move.startTime		= gameLocal.time;
	move.speed			= 0.0f;
	AI_MOVE_DONE		= false;
	AI_DEST_UNREACHABLE = false;
	AI_FORWARD			= false;

	return true;
}

/*
=====================
idAI::MoveToEnemy
=====================
*/
bool idAI::MoveToEnemy()
{
	int			areaNum;
	aasPath_t	path;
	idActor*		enemyEnt = enemy.GetEntity();

	if( !enemyEnt )
	{
		StopMove( MOVE_STATUS_DEST_NOT_FOUND );
		return false;
	}

	if( ReachedPos( lastVisibleReachableEnemyPos, MOVE_TO_ENEMY ) )
	{
		if( !ReachedPos( lastVisibleEnemyPos, MOVE_TO_ENEMY ) || !AI_ENEMY_VISIBLE )
		{
			StopMove( MOVE_STATUS_DEST_UNREACHABLE );
			AI_DEST_UNREACHABLE = true;
			return false;
		}
		StopMove( MOVE_STATUS_DONE );
		return true;
	}

	idVec3 pos = lastVisibleReachableEnemyPos;

	move.toAreaNum = 0;
	if( aas )
	{
		move.toAreaNum = PointReachableAreaNumForEntity( enemyEnt, pos );
		aas->PushPointIntoAreaNum( move.toAreaNum, pos );

		areaNum	= PointReachableAreaNum( physicsObj.GetOrigin() );
		if( !PathToGoal( path, areaNum, physicsObj.GetOrigin(), move.toAreaNum, pos ) )
		{
			AI_DEST_UNREACHABLE = true;
			return false;
		}
	}

	if( !move.toAreaNum )
	{
		// if only trying to update the enemy position
		if( move.moveCommand == MOVE_TO_ENEMY )
		{
			if( !aas )
			{
				// keep the move destination up to date for wandering
				move.moveDest = pos;
			}
			return false;
		}

		if( !NewWanderDir( pos ) )
		{
			StopMove( MOVE_STATUS_DEST_UNREACHABLE );
			AI_DEST_UNREACHABLE = true;
			return false;
		}
	}

	if( move.moveCommand != MOVE_TO_ENEMY )
	{
		move.moveCommand	= MOVE_TO_ENEMY;
		move.startTime		= gameLocal.time;
	}

	move.moveDest		= pos;
	move.goalEntity		= enemyEnt;
	move.speed			= fly_speed;
	move.moveStatus		= MOVE_STATUS_MOVING;
	AI_MOVE_DONE		= false;
	AI_DEST_UNREACHABLE = false;
	AI_FORWARD			= true;

	return true;
}

/*
=====================
idAI::MoveToEntity
=====================
*/
bool idAI::MoveToEntity( idEntity* ent )
{
	int			areaNum;
	aasPath_t	path;
	idVec3		pos;

	if( !ent )
	{
		StopMove( MOVE_STATUS_DEST_NOT_FOUND );
		return false;
	}

	pos = ent->GetPhysics()->GetOrigin();
	if( ( move.moveType != MOVETYPE_FLY ) && ( ( move.moveCommand != MOVE_TO_ENTITY ) || ( move.goalEntityOrigin != pos ) ) )
	{
		ent->GetFloorPos( 64.0f, pos );
	}

	if( ReachedPos( pos, MOVE_TO_ENTITY ) )
	{
		StopMove( MOVE_STATUS_DONE );
		return true;
	}

	move.toAreaNum = 0;
	if( aas )
	{
		move.toAreaNum = PointReachableAreaNumForEntity( ent, pos );
		aas->PushPointIntoAreaNum( move.toAreaNum, pos );

		areaNum	= PointReachableAreaNum( physicsObj.GetOrigin() );
		if( !PathToGoal( path, areaNum, physicsObj.GetOrigin(), move.toAreaNum, pos ) )
		{
			AI_DEST_UNREACHABLE = true;
			return false;
		}
	}

	if( !move.toAreaNum )
	{
		// if only trying to update the entity position
		if( move.moveCommand == MOVE_TO_ENTITY )
		{
			if( !aas )
			{
				// keep the move destination up to date for wandering
				move.moveDest = pos;
			}
			return false;
		}

		if( !NewWanderDir( pos ) )
		{
			StopMove( MOVE_STATUS_DEST_UNREACHABLE );
			AI_DEST_UNREACHABLE = true;
			return false;
		}
	}

	if( ( move.moveCommand != MOVE_TO_ENTITY ) || ( move.goalEntity.GetEntity() != ent ) )
	{
		move.startTime		= gameLocal.time;
		move.goalEntity		= ent;
		move.moveCommand	= MOVE_TO_ENTITY;
	}

	move.moveDest			= pos;
	move.goalEntityOrigin	= ent->GetPhysics()->GetOrigin();
	move.moveStatus			= MOVE_STATUS_MOVING;
	move.speed				= fly_speed;
	AI_MOVE_DONE			= false;
	AI_DEST_UNREACHABLE		= false;
	AI_FORWARD				= true;

	return true;
}

/*
=====================
idAI::MoveOutOfRange
=====================
*/
bool idAI::MoveOutOfRange( idEntity* ent, float range )
{
	int				areaNum;
	aasObstacle_t	obstacle;
	aasGoal_t		goal;
	idBounds		bounds;
	idVec3			pos;

	if( !aas || !ent )
	{
		StopMove( MOVE_STATUS_DEST_UNREACHABLE );
		AI_DEST_UNREACHABLE = true;
		return false;
	}

	const idVec3& org = physicsObj.GetOrigin();
	areaNum	= PointReachableAreaNum( org );

	// consider the entity the monster is getting close to as an obstacle
	obstacle.absBounds = ent->GetPhysics()->GetAbsBounds();

	if( ent == enemy.GetEntity() )
	{
		pos = lastVisibleEnemyPos;
	}
	else
	{
		pos = ent->GetPhysics()->GetOrigin();
	}

	idAASFindAreaOutOfRange findGoal( pos, range );
	if( !aas->FindNearestGoal( goal, areaNum, org, pos, travelFlags, &obstacle, 1, findGoal ) )
	{
		StopMove( MOVE_STATUS_DEST_UNREACHABLE );
		AI_DEST_UNREACHABLE = true;
		return false;
	}

	if( ReachedPos( goal.origin, move.moveCommand ) )
	{
		StopMove( MOVE_STATUS_DONE );
		return true;
	}

	move.moveDest		= goal.origin;
	move.toAreaNum		= goal.areaNum;
	move.goalEntity		= ent;
	move.moveCommand	= MOVE_OUT_OF_RANGE;
	move.moveStatus		= MOVE_STATUS_MOVING;
	move.range			= range;
	move.speed			= fly_speed;
	move.startTime		= gameLocal.time;
	AI_MOVE_DONE		= false;
	AI_DEST_UNREACHABLE = false;
	AI_FORWARD			= true;

	return true;
}

/*
=====================
idAI::MoveToAttackPosition
=====================
*/
bool idAI::MoveToAttackPosition( idEntity* ent, int attack_anim )
{
	int				areaNum;
	aasObstacle_t	obstacle;
	aasGoal_t		goal;
	idBounds		bounds;
	idVec3			pos;

	if( !aas || !ent )
	{
		StopMove( MOVE_STATUS_DEST_UNREACHABLE );
		AI_DEST_UNREACHABLE = true;
		return false;
	}

	const idVec3& org = physicsObj.GetOrigin();
	areaNum	= PointReachableAreaNum( org );

	// consider the entity the monster is getting close to as an obstacle
	obstacle.absBounds = ent->GetPhysics()->GetAbsBounds();

	if( ent == enemy.GetEntity() )
	{
		pos = lastVisibleEnemyPos;
	}
	else
	{
		pos = ent->GetPhysics()->GetOrigin();
	}

	gameLocal.aiStats.attackPosSearches++;	//puncho - ai-combat (plans/ai-combat/00-PLAN.md §2.4): one FindNearestGoal per call from here
	idAASFindAttackPosition findGoal( this, physicsObj.GetGravityAxis(), ent, pos, missileLaunchOffset[ attack_anim ] );
	if( !aas->FindNearestGoal( goal, areaNum, org, pos, travelFlags, &obstacle, 1, findGoal ) )
	{
		StopMove( MOVE_STATUS_DEST_UNREACHABLE );
		AI_DEST_UNREACHABLE = true;
		return false;
	}

	move.moveDest		= goal.origin;
	move.toAreaNum		= goal.areaNum;
	move.goalEntity		= ent;
	move.moveCommand	= MOVE_TO_ATTACK_POSITION;
	move.moveStatus		= MOVE_STATUS_MOVING;
	move.speed			= fly_speed;
	move.startTime		= gameLocal.time;
	move.anim			= attack_anim;
	AI_MOVE_DONE		= false;
	AI_DEST_UNREACHABLE = false;
	AI_FORWARD			= true;

	return true;
}

/*
=====================
idAI::MoveToPosition
=====================
*/
bool idAI::MoveToPosition( const idVec3& pos )
{
	idVec3		org;
	int			areaNum;
	aasPath_t	path;

	if( ReachedPos( pos, move.moveCommand ) )
	{
		StopMove( MOVE_STATUS_DONE );
		return true;
	}

	org = pos;
	move.toAreaNum = 0;
	if( aas )
	{
		move.toAreaNum = PointReachableAreaNum( org );
		aas->PushPointIntoAreaNum( move.toAreaNum, org );

		areaNum	= PointReachableAreaNum( physicsObj.GetOrigin() );
		if( !PathToGoal( path, areaNum, physicsObj.GetOrigin(), move.toAreaNum, org ) )
		{
			StopMove( MOVE_STATUS_DEST_UNREACHABLE );
			AI_DEST_UNREACHABLE = true;
			return false;
		}
	}

	if( !move.toAreaNum && !NewWanderDir( org ) )
	{
		StopMove( MOVE_STATUS_DEST_UNREACHABLE );
		AI_DEST_UNREACHABLE = true;
		return false;
	}

	move.moveDest		= org;
	move.goalEntity		= NULL;
	move.moveCommand	= MOVE_TO_POSITION;
	move.moveStatus		= MOVE_STATUS_MOVING;
	move.startTime		= gameLocal.time;
	move.speed			= fly_speed;
	AI_MOVE_DONE		= false;
	AI_DEST_UNREACHABLE = false;
	AI_FORWARD			= true;

	return true;
}

/*
=====================
idAI::MoveToCover
=====================
*/
bool idAI::MoveToCover( idEntity* entity, const idVec3& hideFromPos )
{
	int				areaNum;
	aasObstacle_t	obstacle;
	aasGoal_t		hideGoal;
	idBounds		bounds;

	if( !aas || !entity )
	{
		StopMove( MOVE_STATUS_DEST_UNREACHABLE );
		AI_DEST_UNREACHABLE = true;
		return false;
	}

	const idVec3& org = physicsObj.GetOrigin();
	areaNum	= PointReachableAreaNum( org );

	// consider the entity the monster tries to hide from as an obstacle
	obstacle.absBounds = entity->GetPhysics()->GetAbsBounds();

	gameLocal.aiStats.coverSearches++;	//puncho - ai-combat (plans/ai-combat/00-PLAN.md §2.4): one FindNearestGoal per call from here
	idAASFindCover findCover( hideFromPos );
	if( !aas->FindNearestGoal( hideGoal, areaNum, org, hideFromPos, travelFlags, &obstacle, 1, findCover ) )
	{
		StopMove( MOVE_STATUS_DEST_UNREACHABLE );
		AI_DEST_UNREACHABLE = true;
		return false;
	}

	if( ReachedPos( hideGoal.origin, move.moveCommand ) )
	{
		StopMove( MOVE_STATUS_DONE );
		return true;
	}

	move.moveDest		= hideGoal.origin;
	move.toAreaNum		= hideGoal.areaNum;
	move.goalEntity		= entity;
	move.moveCommand	= MOVE_TO_COVER;
	move.moveStatus		= MOVE_STATUS_MOVING;
	move.startTime		= gameLocal.time;
	move.speed			= fly_speed;
	AI_MOVE_DONE		= false;
	AI_DEST_UNREACHABLE = false;
	AI_FORWARD			= true;

	return true;
}

/*
=====================
idAI::SlideToPosition
=====================
*/
bool idAI::SlideToPosition( const idVec3& pos, float time )
{
	StopMove( MOVE_STATUS_DONE );

	move.moveDest		= pos;
	move.goalEntity		= NULL;
	move.moveCommand	= MOVE_SLIDE_TO_POSITION;
	move.moveStatus		= MOVE_STATUS_MOVING;
	move.startTime		= gameLocal.time;
	move.duration		= idPhysics::SnapTimeToPhysicsFrame( SEC2MS( time ) );
	AI_MOVE_DONE		= false;
	AI_DEST_UNREACHABLE = false;
	AI_FORWARD			= false;

	if( move.duration > 0 )
	{
		move.moveDir = ( pos - physicsObj.GetOrigin() ) / MS2SEC( move.duration );
		if( move.moveType != MOVETYPE_FLY )
		{
			move.moveDir.z = 0.0f;
		}
		move.speed = move.moveDir.LengthFast();
	}

	return true;
}

/*
=====================
idAI::WanderAround
=====================
*/
bool idAI::WanderAround()
{
	StopMove( MOVE_STATUS_DONE );

	move.moveDest = physicsObj.GetOrigin() + viewAxis[ 0 ] * physicsObj.GetGravityAxis() * 256.0f;
	if( !NewWanderDir( move.moveDest ) )
	{
		StopMove( MOVE_STATUS_DEST_UNREACHABLE );
		AI_DEST_UNREACHABLE = true;
		return false;
	}

	move.moveCommand	= MOVE_WANDER;
	move.moveStatus		= MOVE_STATUS_MOVING;
	move.startTime		= gameLocal.time;
	move.speed			= fly_speed;
	AI_MOVE_DONE		= false;
	AI_FORWARD			= true;

	return true;
}

/*
=====================
idAI::MoveDone
=====================
*/
bool idAI::MoveDone() const
{
	return ( move.moveCommand == MOVE_NONE );
}

/*
================
idAI::StepDirection
================
*/
bool idAI::StepDirection( float dir )
{
	predictedPath_t path;
	idVec3 org;

	move.wanderYaw = dir;
	move.moveDir = idAngles( 0, move.wanderYaw, 0 ).ToForward();

	org = physicsObj.GetOrigin();

	idAI::PredictPath( this, aas, org, move.moveDir * 48.0f, 1000, 1000, ( move.moveType == MOVETYPE_FLY ) ? SE_BLOCKED : ( SE_ENTER_OBSTACLE | SE_BLOCKED | SE_ENTER_LEDGE_AREA ), path );

	if( path.blockingEntity && ( ( move.moveCommand == MOVE_TO_ENEMY ) || ( move.moveCommand == MOVE_TO_ENTITY ) ) && ( path.blockingEntity == move.goalEntity.GetEntity() ) )
	{
		// don't report being blocked if we ran into our goal entity
		return true;
	}

	if( ( move.moveType == MOVETYPE_FLY ) && ( path.endEvent == SE_BLOCKED ) )
	{
		float z;

		move.moveDir = path.endVelocity * 1.0f / 48.0f;

		// trace down to the floor and see if we can go forward
		idAI::PredictPath( this, aas, org, idVec3( 0.0f, 0.0f, -1024.0f ), 1000, 1000, SE_BLOCKED, path );

		idVec3 floorPos = path.endPos;
		idAI::PredictPath( this, aas, floorPos, move.moveDir * 48.0f, 1000, 1000, SE_BLOCKED, path );
		if( !path.endEvent )
		{
			move.moveDir.z = -1.0f;
			return true;
		}

		// trace up to see if we can go over something and go forward
		idAI::PredictPath( this, aas, org, idVec3( 0.0f, 0.0f, 256.0f ), 1000, 1000, SE_BLOCKED, path );

		idVec3 ceilingPos = path.endPos;

		for( z = org.z; z <= ceilingPos.z + 64.0f; z += 64.0f )
		{
			idVec3 start;
			if( z <= ceilingPos.z )
			{
				start.x = org.x;
				start.y = org.y;
				start.z = z;
			}
			else
			{
				start = ceilingPos;
			}
			idAI::PredictPath( this, aas, start, move.moveDir * 48.0f, 1000, 1000, SE_BLOCKED, path );
			if( !path.endEvent )
			{
				move.moveDir.z = 1.0f;
				return true;
			}
		}
		return false;
	}

	return ( path.endEvent == 0 );
}

/*
================
idAI::NewWanderDir
================
*/
bool idAI::NewWanderDir( const idVec3& dest )
{
	float	deltax, deltay;
	float	d[ 3 ];
	float	tdir, olddir, turnaround;

	move.nextWanderTime = gameLocal.time + ( gameLocal.random.RandomFloat() * 500 + 500 );

	olddir = idMath::AngleNormalize360( ( int )( current_yaw / 45 ) * 45 );
	turnaround = idMath::AngleNormalize360( olddir - 180 );

	idVec3 org = physicsObj.GetOrigin();
	deltax = dest.x - org.x;
	deltay = dest.y - org.y;
	if( deltax > 10 )
	{
		d[ 1 ] = 0;
	}
	else if( deltax < -10 )
	{
		d[ 1 ] = 180;
	}
	else
	{
		d[ 1 ] = DI_NODIR;
	}

	if( deltay < -10 )
	{
		d[ 2 ] = 270;
	}
	else if( deltay > 10 )
	{
		d[ 2 ] = 90;
	}
	else
	{
		d[ 2 ] = DI_NODIR;
	}

	// try direct route
	if( d[ 1 ] != DI_NODIR && d[ 2 ] != DI_NODIR )
	{
		if( d[ 1 ] == 0 )
		{
			tdir = d[ 2 ] == 90 ? 45 : 315;
		}
		else
		{
			tdir = d[ 2 ] == 90 ? 135 : 215;
		}

		if( tdir != turnaround && StepDirection( tdir ) )
		{
			return true;
		}
	}

	// try other directions
	if( ( gameLocal.random.RandomInt() & 1 ) || idMath::Fabs( deltay ) > idMath::Fabs( deltax ) )
	{
		tdir = d[ 1 ];
		d[ 1 ] = d[ 2 ];
		d[ 2 ] = tdir;
	}

	if( d[ 1 ] != DI_NODIR && d[ 1 ] != turnaround && StepDirection( d[1] ) )
	{
		return true;
	}

	if( d[ 2 ] != DI_NODIR && d[ 2 ] != turnaround	&& StepDirection( d[ 2 ] ) )
	{
		return true;
	}

	// there is no direct path to the player, so pick another direction
	if( olddir != DI_NODIR && StepDirection( olddir ) )
	{
		return true;
	}

	// randomly determine direction of search
	if( gameLocal.random.RandomInt() & 1 )
	{
		for( tdir = 0; tdir <= 315; tdir += 45 )
		{
			if( tdir != turnaround && StepDirection( tdir ) )
			{
				return true;
			}
		}
	}
	else
	{
		for( tdir = 315; tdir >= 0; tdir -= 45 )
		{
			if( tdir != turnaround && StepDirection( tdir ) )
			{
				return true;
			}
		}
	}

	if( turnaround != DI_NODIR && StepDirection( turnaround ) )
	{
		return true;
	}

	// can't move
	StopMove( MOVE_STATUS_DEST_UNREACHABLE );
	return false;
}

/*
=====================
idAI::GetMovePos
=====================
*/
bool idAI::GetMovePos( idVec3& seekPos )
{
	//puncho start - ai-harness: Minions::Move::Path, the per-think routing; contains Path::Requests (00-PLAN.md §2.1)
	PROFILE_STATIC_DESC( descMovePath, "Minions::Move::Path", ::Optick::Category::Navigation );
	idAIProfileScope scopeMovePath( gameLocal.aiStats.usMovePath, descMovePath );
	//puncho end

	int			areaNum;
	aasPath_t	path;
	bool		result;
	idVec3		org;

	org = physicsObj.GetOrigin();
	seekPos = org;

	switch( move.moveCommand )
	{
		case MOVE_NONE :
			seekPos = move.moveDest;
			return false;
			break;

		case MOVE_FACE_ENEMY :
		case MOVE_FACE_ENTITY :
			seekPos = move.moveDest;
			return false;
			break;

		case MOVE_TO_POSITION_DIRECT :
			seekPos = move.moveDest;
			if( ReachedPos( move.moveDest, move.moveCommand ) )
			{
				StopMove( MOVE_STATUS_DONE );
			}
			return false;
			break;

		case MOVE_SLIDE_TO_POSITION :
			seekPos = org;
			return false;
			break;
	}

	if( move.moveCommand == MOVE_TO_ENTITY )
	{
		MoveToEntity( move.goalEntity.GetEntity() );
	}

	move.moveStatus = MOVE_STATUS_MOVING;
	result = false;
	flowOnField = false;	//puncho - ai-avoidance (WP-A6): never stale from an earlier tic when the field branch below is not reached
	if( gameLocal.time > move.blockTime )
	{
		if( move.moveCommand == MOVE_WANDER )
		{
			move.moveDest = org + viewAxis[ 0 ] * physicsObj.GetGravityAxis() * 256.0f;
		}
		else
		{
			if( ReachedPos( move.moveDest, move.moveCommand ) )
			{
				StopMove( MOVE_STATUS_DONE );
				seekPos	= org;
				return false;
			}
		}

		if( aas && move.toAreaNum )
		{
			areaNum	= PointReachableAreaNum( org );
			//puncho start - ai-avoidance (plans/ai-avoidance/00-PLAN.md §3.5, WP-A6): a follower reads its area's exit from the
			// goal's flow field instead of string-pulling and planning; the goal's own area, a stuck promotion and a cell
			// without a walk exit take the stock path below
			flowAreaNum = areaNum;
			const bool forceDetour = ( ai_blockedFailSafeNoEnemy.GetBool() && gameLocal.time < blockedDetourUntil );
			if( FlowFollower() && !forceDetour && areaNum != move.toAreaNum && gameLocal.framenum >= flowPromotedUntil )
			{
				int exitAreaNum;
				const idBounds& bounds = physicsObj.GetBounds();
				const float radius = Max( Max( -bounds[0].x, bounds[1].x ), Max( -bounds[0].y, bounds[1].y ) );
				if( aas->FlowFieldExit( areaNum, org, radius, move.toAreaNum, travelFlags, seekPos, exitAreaNum ) )
				{
					flowOnField = true;
					result = true;
					move.nextWanderTime = 0;
					gameLocal.aiStats.flowSteps++;
				}
			}
			if( flowOnField )
			{
				// steered by the field
			}
			else if( PathToGoal( path, areaNum, org, move.toAreaNum, move.moveDest ) )
			//puncho end
			{
				seekPos = path.moveGoal;
				result = true;
				move.nextWanderTime = 0;
			}
			else
			{
				AI_DEST_UNREACHABLE = true;
			}
		}
	}

	if( !result )
	{
		// wander around
		if( ( gameLocal.time > move.nextWanderTime ) || !StepDirection( move.wanderYaw ) )
		{
			result = NewWanderDir( move.moveDest );
			if( !result )
			{
				StopMove( MOVE_STATUS_DEST_UNREACHABLE );
				AI_DEST_UNREACHABLE = true;
				seekPos	= org;
				return false;
			}
		}
		else
		{
			result = true;
		}

		seekPos = org + move.moveDir * 2048.0f;
		if( ai_debugMove.GetBool() )
		{
			gameRenderWorld->DebugLine( colorYellow, org, seekPos, 1, true );
		}
	}
	else
	{
		AI_DEST_UNREACHABLE = false;
	}

	if( result && ( ai_debugMove.GetBool() ) )
	{
		gameRenderWorld->DebugLine( colorCyan, physicsObj.GetOrigin(), seekPos );
	}

	return result;
}

/*
=====================
idAI::EntityCanSeePos
=====================
*/
bool idAI::EntityCanSeePos( idActor* actor, const idVec3& actorOrigin, const idVec3& pos )
{
	idVec3 eye, point;
	trace_t results;
	pvsHandle_t handle;

	handle = gameLocal.pvs.SetupCurrentPVS( actor->GetPVSAreas(), actor->GetNumPVSAreas() );

	if( !gameLocal.pvs.InCurrentPVS( handle, GetPVSAreas(), GetNumPVSAreas() ) )
	{
		gameLocal.pvs.FreeCurrentPVS( handle );
		return false;
	}

	gameLocal.pvs.FreeCurrentPVS( handle );

	eye = actorOrigin + actor->EyeOffset();

	point = pos;
	point[2] += 1.0f;

	physicsObj.DisableClip();

	gameLocal.clip.TracePoint( results, eye, point, MASK_SOLID, actor );
	if( results.fraction >= 1.0f || ( gameLocal.GetTraceEntity( results ) == this ) )
	{
		physicsObj.EnableClip();
		return true;
	}

	const idBounds& bounds = physicsObj.GetBounds();
	point[2] += bounds[1][2] - bounds[0][2];

	gameLocal.clip.TracePoint( results, eye, point, MASK_SOLID, actor );
	physicsObj.EnableClip();
	if( results.fraction >= 1.0f || ( gameLocal.GetTraceEntity( results ) == this ) )
	{
		return true;
	}
	return false;
}

/*
=====================
idAI::BlockedFailSafe
=====================
*/
void idAI::BlockedFailSafe()
{
	const bool noEnemyFix = ai_blockedFailSafeNoEnemy.GetBool();
	if( !ai_blockedFailSafe.GetBool() || ( !noEnemyFix && blockedRadius < 0.0f ) )
	{
		return;
	}
	const float effectiveRadius = ( blockedRadius <= 0.0f ) ? 16.0f : blockedRadius;
	const bool isMoving = ( move.moveCommand >= NUM_NONMOVING_COMMANDS
							&& move.moveCommand != MOVE_SLIDE_TO_POSITION
							&& move.moveCommand != MOVE_TO_POSITION_DIRECT
							&& allowMove
							&& !gameLocal.inCinematic );
	const bool newPath = noEnemyFix && ( blockedRadius <= 0.0f || enemy.GetEntity() == NULL );
	const bool missingGoal = newPath ? !isMoving : ( enemy.GetEntity() == NULL );
	if( !physicsObj.OnGround() || missingGoal ||
			( physicsObj.GetOrigin() - move.lastMoveOrigin ).LengthSqr() > Square( effectiveRadius ) )
	{
		move.lastMoveOrigin = physicsObj.GetOrigin();
		move.lastMoveTime = gameLocal.time;
	}
	if( move.lastMoveTime < gameLocal.time - blockedMoveTime )
	{
		if( lastAttackTime < gameLocal.time - blockedAttackTime )
		{
			AI_BLOCKED = true;
			if( noEnemyFix )
			{
				// WP-AD5: force full OBB obstacle-avoidance detour for stalled followers/patrollers
				blockedDetourUntil = gameLocal.time + Max( blockedMoveTime * 3, 2000 );
				flowPromotedUntil = Max( flowPromotedUntil, gameLocal.framenum + Max( AvoidPeriod() * 2, 15 ) );
				avoidBlocked = true;
			}
			move.lastMoveTime = gameLocal.time;
		}
	}
}
