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
#include <cmath>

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
bool Game_ObsExtract2DOBB( const idBounds& localBounds, const idVec3& origin, const idMat3& axis, obs2DOBB_t& out )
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
	if( !Game_ObsExtract2DOBB( localBounds, origin, axis, obb ) )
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
	if( !Game_ObsExtract2DOBB( cm->GetBounds(), cm->GetOrigin(), cm->GetAxis(), obb ) )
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
	if( !Game_ObsExtract2DOBB( cm->GetBounds(), cm->GetOrigin(), cm->GetAxis(), obb ) )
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
	if( !Game_ObsExtract2DOBB( cm->GetBounds(), cm->GetOrigin(), cm->GetAxis(), obb ) )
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
		if( cm == NULL || !Game_ObsExtract2DOBB( cm->GetBounds(), cm->GetOrigin(), cm->GetAxis(), obb ) )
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
		if( !Game_ObsExtract2DOBB( cm->GetBounds(), cm->GetOrigin(), cm->GetAxis(), obb ) )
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
	Game_ObsTest_Reset();
#endif
}
