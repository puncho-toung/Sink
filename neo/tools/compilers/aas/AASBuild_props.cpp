/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2022 Harrie van Ginneken
Copyright (C) 2022 Robert Beckebans

This file is part of the Doom 3 GPL Source Code (?Doom 3 Source Code?).

Doom 3 Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "AASBuild_local.h"
#include "../../../cm/CollisionModel.h"

#include <algorithm>


// WP-AD8: 2D CCW convex hull (Andrew's monotone chain) with containment-preserving reduction to <= 16 verts.
static float Cross2D( const idVec2& o, const idVec2& a, const idVec2& b )
{
	return ( a.x - o.x ) * ( b.y - o.y ) - ( a.y - o.y ) * ( b.x - o.x );
}


uint32 idAASBuild::CacheOrComputeBasePropCRC( const idMapFile* mapFile, const idHashIndex* refHash, const idList<aasMapStaticRef_t>* refs )
{
	if( mapFile == NULL )
	{
		return 0u;
	}
	const idStr mapName = mapFile->GetName();
	const unsigned int geomCRC = mapFile->GetGeometryCRC();
	if( hasCachedBasePropCRC && cachedCRCGeom == geomCRC && cachedCRCMapName.Icmp( mapName ) == 0 )
	{
		return cachedBasePropCRC;
	}
	cachedBasePropCRC = AAS_ComputeStaticPropBaseCRC( mapFile, collisionModelManager, -1, refHash, refs );
	cachedCRCMapName = mapName;
	cachedCRCGeom = geomCRC;
	hasCachedBasePropCRC = true;
	return cachedBasePropCRC;
}

static bool ComputeConvexHull2D( const idList<idVec2>& pts, int maxVerts, idVec2 outHull[BAAS_PROP_MAX_HULL_VERTS], int& outNumVerts )
{
	outNumVerts = 0;
	if( pts.Num() < 3 )
	{
		return false;
	}

	idList<idVec2> sorted;
	sorted.Resize( pts.Num() );
	for( int i = 0; i < pts.Num(); i++ )
	{
		if( !IEEE_FLT_IS_INF_NAN( pts[i].x ) && !IEEE_FLT_IS_INF_NAN( pts[i].y ) )
		{
			sorted.Append( pts[i] );
		}
	}
	if( sorted.Num() < 3 )
	{
		return false;
	}

	std::sort( sorted.Ptr(), sorted.Ptr() + sorted.Num(), []( const idVec2& a, const idVec2& b )
	{
		if( a.x != b.x )
		{
			return a.x < b.x;
		}
		return a.y < b.y;
	} );

	int uniqueCount = 1;
	for( int i = 1; i < sorted.Num(); i++ )
	{
		if( idMath::Fabs( sorted[i].x - sorted[uniqueCount - 1].x ) > 1e-4f ||
				idMath::Fabs( sorted[i].y - sorted[uniqueCount - 1].y ) > 1e-4f )
		{
			sorted[uniqueCount++] = sorted[i];
		}
	}
	sorted.SetNum( uniqueCount );
	if( sorted.Num() < 3 )
	{
		return false;
	}

	idList<idVec2> lower;
	lower.Resize( sorted.Num() );
	for( int i = 0; i < sorted.Num(); i++ )
	{
		while( lower.Num() >= 2 && Cross2D( lower[lower.Num() - 2], lower[lower.Num() - 1], sorted[i] ) <= 1e-4f )
		{
			lower.SetNum( lower.Num() - 1 );
		}
		lower.Append( sorted[i] );
	}

	idList<idVec2> upper;
	upper.Resize( sorted.Num() );
	for( int i = sorted.Num() - 1; i >= 0; i-- )
	{
		while( upper.Num() >= 2 && Cross2D( upper[upper.Num() - 2], upper[upper.Num() - 1], sorted[i] ) <= 1e-4f )
		{
			upper.SetNum( upper.Num() - 1 );
		}
		upper.Append( sorted[i] );
	}

	idList<idVec2> hull;
	hull.Resize( lower.Num() + upper.Num() );
	for( int i = 0; i < lower.Num() - 1; i++ )
	{
		hull.Append( lower[i] );
	}
	for( int i = 0; i < upper.Num() - 1; i++ )
	{
		hull.Append( upper[i] );
	}

	if( hull.Num() < 3 )
	{
		return false;
	}

	const int targetMaxVerts = idMath::ClampInt( 3, ( int )BAAS_PROP_MAX_HULL_VERTS, maxVerts );

	// Prune near-straight jitter corners (turn angle < ~1.7 deg) that cause Plane2DIntersection
	// overshoot spikes and needless vertex-count bloat on rotated boxy meshes.
	for( ;; )
	{
		const int n = hull.Num();
		if( n <= 3 )
		{
			break;
		}
		int worstIdx = -1;
		float worstSin2 = 0.0009f; // (0.03)^2
		for( int i = 0; i < n; i++ )
		{
			const idVec2& vPrev = hull[( i + n - 1 ) % n];
			const idVec2& vCur = hull[i];
			const idVec2& vNext = hull[( i + 1 ) % n];
			const idVec2 ab = vCur - vPrev;
			const idVec2 bc = vNext - vCur;
			const float len2AB = ab.LengthSqr();
			const float len2BC = bc.LengthSqr();
			if( len2AB <= 1e-6f || len2BC <= 1e-6f )
			{
				worstIdx = i;
				break;
			}
			const float dot = ab.x * bc.x + ab.y * bc.y;
			if( dot <= 0.0f )
			{
				continue;
			}
			const float cross = ab.x * bc.y - ab.y * bc.x;
			const float sin2 = ( cross * cross ) / ( len2AB * len2BC );
			if( sin2 < worstSin2 )
			{
				worstSin2 = sin2;
				worstIdx = i;
			}
		}
		if( worstIdx < 0 )
		{
			break;
		}
		hull.RemoveIndex( worstIdx );
	}

	float minX = hull[0].x, maxX = hull[0].x;
	float minY = hull[0].y, maxY = hull[0].y;
	float signedArea2 = 0.0f;
	for( int i = 0; i < hull.Num(); i++ )
	{
		const idVec2& a = hull[i];
		const idVec2& b = hull[( i + 1 ) % hull.Num()];
		if( a.x < minX ) { minX = a.x; }
		if( a.x > maxX ) { maxX = a.x; }
		if( a.y < minY ) { minY = a.y; }
		if( a.y > maxY ) { maxY = a.y; }
		signedArea2 += a.x * b.y - b.x * a.y;
	}
	if( signedArea2 <= 2e-3f )
	{
		return false;
	}
	const float maxSpan = Max( 1.0f, Max( maxX - minX, maxY - minY ) );

	// Containment-preserving reduction: greedily collapse the edge whose removal adds the
	// smallest exterior triangle while strictly containing the original convex hull.
	while( hull.Num() > targetMaxVerts )
	{
		const int n = hull.Num();
		int bestIdx = -1;
		float bestArea = idMath::INFINITUM;
		idVec2 bestPt( 0.0f, 0.0f );

		for( int i = 0; i < n; i++ )
		{
			const idVec2& vPrev = hull[( i + n - 1 ) % n];
			const idVec2& v0 = hull[i];
			const idVec2& v1 = hull[( i + 1 ) % n];
			const idVec2& vNext = hull[( i + 2 ) % n];

			idVec2 d0 = v0 - vPrev;
			idVec2 d1 = vNext - v1;
			if( d0.Normalize() <= 1e-4f || d1.Normalize() <= 1e-4f )
			{
				continue;
			}
			const float denom = d0.x * d1.y - d0.y * d1.x;
			if( denom <= 1e-3f )
			{
				continue;
			}
			const idVec2 delta = v1 - v0;
			const float t = ( delta.x * d1.y - delta.y * d1.x ) / denom;
			const float u = ( delta.x * d0.y - delta.y * d0.x ) / denom;
			if( t <= 0.0f || u >= 0.0f || t > maxSpan * 2.0f || -u > maxSpan * 2.0f )
			{
				continue;
			}
			const idVec2 pStar = v0 + d0 * t;
			const float addedArea = 0.5f * Cross2D( v0, pStar, v1 );
			if( addedArea >= 0.0f && addedArea < bestArea )
			{
				bestArea = addedArea;
				bestIdx = i;
				bestPt = pStar;
			}
		}

		if( bestIdx < 0 )
		{
			break;
		}
		hull[bestIdx] = bestPt;
		hull.RemoveIndex( ( bestIdx + 1 ) % n );
	}

	// Fallback if edge collapse could not reach <= targetMaxVerts cleanly: targetMaxVerts-direction circumscribed polygon.
	if( hull.Num() > targetMaxVerts )
	{
		idVec2 dirs[BAAS_PROP_MAX_HULL_VERTS];
		float dists[BAAS_PROP_MAX_HULL_VERTS];
		for( int k = 0; k < targetMaxVerts; k++ )
		{
			const float ang = ( 2.0f * idMath::PI * ( float )k ) / ( float )targetMaxVerts;
			dirs[k].Set( idMath::Cos( ang ), idMath::Sin( ang ) );
			float maxD = -idMath::INFINITUM;
			for( int i = 0; i < hull.Num(); i++ )
			{
				const float d = hull[i].x * dirs[k].x + hull[i].y * dirs[k].y;
				if( d > maxD )
				{
					maxD = d;
				}
			}
			dists[k] = maxD;
		}
		idList<idVec2> boundPoly;
		boundPoly.Resize( targetMaxVerts );
		for( int k = 0; k < targetMaxVerts; k++ )
		{
			const int kn = ( k + 1 ) % targetMaxVerts;
			const float det = dirs[k].x * dirs[kn].y - dirs[k].y * dirs[kn].x;
			if( idMath::Fabs( det ) > 1e-5f )
			{
				const idVec2 v(
					( dists[k] * dirs[kn].y - dirs[k].y * dists[kn] ) / det,
					( dirs[k].x * dists[kn] - dists[k] * dirs[kn].x ) / det );
				if( boundPoly.Num() == 0 ||
						idMath::Fabs( v.x - boundPoly[boundPoly.Num() - 1].x ) > 1e-3f ||
						idMath::Fabs( v.y - boundPoly[boundPoly.Num() - 1].y ) > 1e-3f )
				{
					boundPoly.Append( v );
				}
			}
		}
		if( boundPoly.Num() > 1 &&
				idMath::Fabs( boundPoly[0].x - boundPoly[boundPoly.Num() - 1].x ) <= 1e-3f &&
				idMath::Fabs( boundPoly[0].y - boundPoly[boundPoly.Num() - 1].y ) <= 1e-3f )
		{
			boundPoly.SetNum( boundPoly.Num() - 1 );
		}
		hull = boundPoly;
	}

	// Ensure final polygon has strict convexity, valid edge lengths (>= 0.14u), and non-collinear corners.
	for( ;; )
	{
		const int n = hull.Num();
		if( n < 3 || n > targetMaxVerts )
		{
			return false;
		}
		int dropIdx = -1;
		for( int i = 0; i < n; i++ )
		{
			const idVec2& a = hull[i];
			const idVec2& b = hull[( i + 1 ) % n];
			const idVec2& c = hull[( i + 2 ) % n];
			const idVec2 ab = b - a;
			const idVec2 bc = c - b;
			const float len2AB = ab.LengthSqr();
			const float len2BC = bc.LengthSqr();
			const float cross = ab.x * bc.y - ab.y * bc.x;
			if( len2AB < 0.025f )
			{
				dropIdx = ( i + 1 ) % n;
				break;
			}
			if( cross <= 0.0f || cross * cross < 0.0009f * len2AB * len2BC )
			{
				dropIdx = ( i + 1 ) % n;
				break;
			}
		}
		if( dropIdx < 0 )
		{
			break;
		}
		if( n <= 3 )
		{
			return false;
		}
		hull.RemoveIndex( dropIdx );
	}

	if( hull.Num() < 3 || hull.Num() > targetMaxVerts || !AAS_IsStrictlyConvexCCWHull2D( hull.Ptr(), hull.Num() ) )
	{
		return false;
	}

	outNumVerts = hull.Num();
	for( int i = 0; i < outNumVerts; i++ )
	{
		outHull[i] = hull[i];
	}
	return true;
}

// WP-AD8: Concave / passable archway walkthrough guard.
// Sweeps an AI corridor box along both local horizontal OBB axes across 3 interior lateral lanes.
static bool IsPropWalkthroughArch(
	idCollisionModelManager* cmMgr,
	cmHandle_t cmHandle,
	const idVec3& origin,
	const idMat3& axis,
	const idBounds& worldBounds,
	const idList<idVec2>& ptsXY,
	const idAASSettings* settings )
{
	if( cmMgr == NULL || settings == NULL || settings->numBoundingBoxes <= 0 || ptsXY.Num() < 3 )
	{
		return false;
	}

	const idBounds& bb = settings->boundingBoxes[0];
	const float stepH = Max( 0.0f, settings->maxStepHeight );
	const float propHeight = worldBounds[1].z - worldBounds[0].z;
	if( propHeight <= stepH + 4.0f )
	{
		return false;
	}

	const float rawH = bb[1].z - bb[0].z;
	const float corridorH = Max( 32.0f, rawH - stepH );
	const float halfX = Max( 1.0f, 0.5f * ( bb[1].x - bb[0].x ) );
	const float halfY = Max( 1.0f, 0.5f * ( bb[1].y - bb[0].y ) );

	idBounds corridorBounds( idVec3( -halfX, -halfY, 0.0f ), idVec3( halfX, halfY, corridorH ) );
	idTraceModel corridorTrm( corridorBounds );

	// Pick local horizontal OBB axes from axis rows with strongest XY projection.
	int bestRow = 0;
	float bestLenSqr = -1.0f;
	for( int r = 0; r < 3; r++ )
	{
		const float lenSqr = axis[r].x * axis[r].x + axis[r].y * axis[r].y;
		if( lenSqr > bestLenSqr )
		{
			bestLenSqr = lenSqr;
			bestRow = r;
		}
	}
	idVec3 horizAxis[2];
	if( bestLenSqr > 1e-6f )
	{
		const float invLen = idMath::InvSqrt( bestLenSqr );
		horizAxis[0].Set( axis[bestRow].x * invLen, axis[bestRow].y * invLen, 0.0f );
		horizAxis[1].Set( -horizAxis[0].y, horizAxis[0].x, 0.0f );
	}
	else
	{
		horizAxis[0].Set( 1.0f, 0.0f, 0.0f );
		horizAxis[1].Set( 0.0f, 1.0f, 0.0f );
	}

	const float baseZHeights[2] =
	{
		worldBounds[0].z + stepH,
		worldBounds[0].z + stepH + Min( 16.0f, Max( 0.0f, propHeight - ( stepH + corridorH ) ) )
	};
	const int numZHeights = ( propHeight > stepH + corridorH + 4.0f ) ? 2 : 1;

	for( int axisIdx = 0; axisIdx < 2; axisIdx++ )
	{
		const idVec3& sweepDir = horizAxis[axisIdx];
		const idVec3& latDir = horizAxis[1 - axisIdx];

		float minS = idMath::INFINITUM, maxS = -idMath::INFINITUM;
		float minL = idMath::INFINITUM, maxL = -idMath::INFINITUM;
		for( int i = 0; i < ptsXY.Num(); i++ )
		{
			const float s = ptsXY[i].x * sweepDir.x + ptsXY[i].y * sweepDir.y;
			const float l = ptsXY[i].x * latDir.x + ptsXY[i].y * latDir.y;
			if( s < minS ) { minS = s; }
			if( s > maxS ) { maxS = s; }
			if( l < minL ) { minL = l; }
			if( l > maxL ) { maxL = l; }
		}

		const float latHalfBox = halfX * idMath::Fabs( latDir.x ) + halfY * idMath::Fabs( latDir.y );
		const float sweepHalfBox = halfX * idMath::Fabs( sweepDir.x ) + halfY * idMath::Fabs( sweepDir.y );
		const float spanL = maxL - minL;
		if( spanL <= 2.0f * latHalfBox + 1.0f )
		{
			continue;
		}

		const float midL = 0.5f * ( minL + maxL );
		const float availHalf = 0.5f * spanL - latHalfBox;
		const float laneOffsets[5] = { 0.0f, -0.33f * availHalf, 0.33f * availHalf, -0.67f * availHalf, 0.67f * availHalf };

		const float startS = minS - sweepHalfBox - 4.0f;
		const float endS = maxS + sweepHalfBox + 4.0f;
		const float totalDist = endS - startS;
		const int numSegs = Max( 1, ( int )idMath::Ceil( totalDist / 3072.0f ) );

		for( int zi = 0; zi < numZHeights; zi++ )
		{
			const float baseZ = baseZHeights[zi];
			for( int lane = 0; lane < 5; lane++ )
			{
				const float latPos = midL + laneOffsets[lane];
				const idVec3 laneStart( sweepDir.x * startS + latDir.x * latPos, sweepDir.y * startS + latDir.y * latPos, baseZ );
				const idVec3 laneEnd( sweepDir.x * endS + latDir.x * latPos, sweepDir.y * endS + latDir.y * latPos, baseZ );

				bool clear = true;
				for( int seg = 0; seg < numSegs; seg++ )
				{
					const float f0 = ( float )seg / ( float )numSegs;
					const float f1 = ( float )( seg + 1 ) / ( float )numSegs;
					const idVec3 segStart = laneStart + ( laneEnd - laneStart ) * f0;
					const idVec3 segEnd = laneStart + ( laneEnd - laneStart ) * f1;
					trace_t tr;
					cmMgr->Translation( &tr, segStart, segEnd, &corridorTrm, mat3_identity, CONTENTS_SOLID, cmHandle, origin, axis );
					if( tr.fraction < 1.0f )
					{
						clear = false;
						break;
					}
				}
				if( clear )
				{
					return true;
				}
			}
		}
	}

	return false;
}

static idBrush* CreatePropPrismBrush(
	const idVec2* hullVerts,
	int numHullVerts,
	const idBounds& worldBounds,
	int entityIdx )
{
	float zMin = worldBounds[0].z;
	float zMax = worldBounds[1].z;
	if( zMax - zMin < 0.5f )
	{
		const float midZ = 0.5f * ( zMin + zMax );
		zMin = midZ - 0.25f;
		zMax = midZ + 0.25f;
	}

	if( hullVerts != NULL && numHullVerts >= 3 && numHullVerts <= ( int )BAAS_PROP_MAX_HULL_VERTS )
	{
		idList<idBrushSide*> sideList;
		sideList.Resize( numHullVerts + 2 );

		idPlane topPlane( idVec3( 0.0f, 0.0f, 1.0f ), zMax );
		topPlane.FixDegeneracies( DEGENERATE_DIST_EPSILON );
		sideList.Append( new idBrushSide( topPlane, -1 ) );

		idPlane botPlane( idVec3( 0.0f, 0.0f, -1.0f ), -zMin );
		botPlane.FixDegeneracies( DEGENERATE_DIST_EPSILON );
		sideList.Append( new idBrushSide( botPlane, -1 ) );

		for( int i = 0; i < numHullVerts; i++ )
		{
			const idVec2& v0 = hullVerts[i];
			const idVec2& v1 = hullVerts[( i + 1 ) % numHullVerts];
			idVec3 normal( v1.y - v0.y, -( v1.x - v0.x ), 0.0f );
			if( normal.Normalize() < 1e-4f )
			{
				continue;
			}
			idPlane sidePlane;
			sidePlane.SetNormal( normal );
			sidePlane.FitThroughPoint( idVec3( v0.x, v0.y, zMin ) );
			sidePlane.FixDegeneracies( DEGENERATE_DIST_EPSILON );
			sideList.Append( new idBrushSide( sidePlane, -1 ) );
		}

		if( sideList.Num() >= 5 )
		{
			idBrush* brush = new idBrush();
			brush->SetContents( AREACONTENTS_SOLID );
			if( brush->FromSides( sideList ) )
			{
				brush->SetEntityNum( entityIdx );
				brush->SetPrimitiveNum( -1 );
				return brush;
			}
			delete brush;
		}
		else
		{
			for( int i = 0; i < sideList.Num(); i++ )
			{
				delete sideList[i];
			}
		}
	}

	// Fallback to world AABB box brush if prism winding was degenerate.
	idBounds box = worldBounds;
	for( int a = 0; a < 3; a++ )
	{
		if( box[1][a] - box[0][a] < 0.5f )
		{
			const float mid = 0.5f * ( box[0][a] + box[1][a] );
			box[0][a] = mid - 0.25f;
			box[1][a] = mid + 0.25f;
		}
	}
	idBrush* boxBrush = new idBrush();
	boxBrush->SetContents( AREACONTENTS_SOLID );
	if( boxBrush->FromBounds( box ) )
	{
		boxBrush->SetEntityNum( entityIdx );
		boxBrush->SetPrimitiveNum( -1 );
		return boxBrush;
	}
	delete boxBrush;
	return NULL;
}

/*
============
idAASBuild::CollectModelProps

WP-AD8: Two-tier static model prop bake.
- Tier 1 (>= aas_propBakeMinRadius, aas_solid, or ai_obstacle_tier "aas"): carved into AAS BSP as convex prism brushes.
- Tier 2 (< aas_propBakeMinRadius): stored in pendingProps for .baas 'PROP' section emission.
Passable concave archways/frames are filtered from both tiers unless aas_solid or aas_obstacle is set.
============
*/
void idAASBuild::CollectModelProps( const idMapFile* mapFile, idBrushList* brushList, const idHashIndex* prebuiltRefHash, const idList<aasMapStaticRef_t>* prebuiltRefs )
{
	pendingProps.Clear();
	if( mapFile == NULL || mapFile->GetNumEntities() <= 1 || collisionModelManager == NULL || aasSettings == NULL )
	{
		return;
	}

	const bool mapHasRows = mapFile->GetEntity( 0 )->epairs.GetBool( "staticPropRows" );
	idHashIndex localRefHash;
	idList<aasMapStaticRef_t> localRefs;
	if( mapHasRows && ( prebuiltRefHash == NULL || prebuiltRefs == NULL ) )
	{
		AAS_BuildMapStaticRefs( mapFile, localRefHash, localRefs );
		prebuiltRefHash = &localRefHash;
		prebuiltRefs = &localRefs;
	}

	const float minBakeRadius = aas_propBakeMinRadius.GetFloat();
	const idDict* funcStaticDef = AASBuild_FindEntityDefDict( "func_static", false );
	const idDict* miscModelDef = AASBuild_FindEntityDefDict( "misc_model", false );

	int bakedPropBrushes = 0;
	int skippedArchProps = 0;
	idStr reason;
	idList<idVec2> ptsXY;

	for( int e = 1; e < mapFile->GetNumEntities(); e++ )
	{
		const idMapEntity* mapEnt = mapFile->GetEntity( e );
		const idDict& args = mapEnt->epairs;
		if( !AAS_IsMapEntityMeshProp( mapEnt, args ) )
		{
			continue;
		}

		const bool isAASSolid = args.GetBool( "aas_solid" );
		if( !isAASSolid && !mapHasRows )
		{
			continue;
		}

		const char* classname = args.GetString( "classname" );
		if( !isAASSolid )
		{
			const idDict* entityDefDict = ( idStr::Icmp( classname, "func_static" ) == 0 ) ? funcStaticDef : miscModelDef;
			if( !AAS_MapStaticPropRowEligible( mapFile, e, *prebuiltRefHash, *prebuiltRefs, entityDefDict, reason ) )
			{
				continue;
			}
		}

		idStr aasTypesStr = args.GetString( "aas_types" );
		aasTypesStr.StripTrailingWhitespace();
		while( aasTypesStr.Length() > 0 && ( unsigned char )aasTypesStr[0] <= ' ' )
		{
			aasTypesStr.StripLeading( aasTypesStr[0] );
		}
		if( !aasTypesStr.IsEmpty() )
		{
			if( !AASBuild_SolidListsType( mapEnt, mapEnt->GetFileNumber(), aasSettings->fileExtension ) )
			{
				continue;
			}
		}

		const char* modelName = args.GetString( "model" );
		if( modelName[0] == '\0' )
		{
			continue;
		}

		// WP-CQ6 §4.5 documented exception: staticPropRows / aas_solid loads prop collision models.
		cmHandle_t cmHandle = -1;
		if( !collisionModelManager->LoadModel( modelName, false, cmHandle ) )
		{
			continue;
		}

		int contents = 0;
		if( !collisionModelManager->GetModelContents( cmHandle, contents ) )
		{
			continue;
		}
		if( ( contents & CONTENTS_SOLID ) == 0 && !( isAASSolid && ( contents & ( CONTENTS_AAS_SOLID | CONTENTS_MONSTERCLIP ) ) != 0 ) )
		{
			continue;
		}

		const int numVerts = collisionModelManager->GetModelNumVertices( cmHandle );
		if( numVerts <= 0 )
		{
			continue;
		}

		idVec3 origin;
		idMat3 axis;
		idVec3 scaleVec;
		bool hasNonUnitScale = false;
		bool hasNonOrthonormalRot = false;
		AAS_ExtractMapEntityTransform( args, origin, axis, hasNonUnitScale, hasNonOrthonormalRot, scaleVec );

		idBounds worldBounds;
		worldBounds.Clear();
		ptsXY.SetNum( 0 );
		ptsXY.Resize( numVerts );
		for( int v = 0; v < numVerts; v++ )
		{
			idVec3 lv;
			if( !collisionModelManager->GetModelVertex( cmHandle, v, lv ) )
			{
				continue;
			}
			const idVec3 scaled( lv.x * scaleVec.x, lv.y * scaleVec.y, lv.z * scaleVec.z );
			const idVec3 wv = origin + scaled * axis;
			if( IEEE_FLT_IS_INF_NAN( wv.x ) || IEEE_FLT_IS_INF_NAN( wv.y ) || IEEE_FLT_IS_INF_NAN( wv.z ) )
			{
				continue;
			}
			worldBounds.AddPoint( wv );
			ptsXY.Append( idVec2( wv.x, wv.y ) );
		}
		if( ptsXY.Num() < 3 || worldBounds.IsCleared() )
		{
			continue;
		}

		const bool forceObstacle = args.GetBool( "aas_obstacle" );
		const char* obstacleTier = args.GetString( "ai_obstacle_tier" );

		// Concave / passable arch guard applies to both tiers unless explicitly forced solid/obstacle.
		if( !isAASSolid && !forceObstacle && !hasNonUnitScale && !hasNonOrthonormalRot )
		{
			if( IsPropWalkthroughArch( collisionModelManager, cmHandle, origin, axis, worldBounds, ptsXY, aasSettings ) )
			{
				skippedArchProps++;
				continue;
			}
		}

		const float dx = worldBounds[1].x - worldBounds[0].x;
		const float dy = worldBounds[1].y - worldBounds[0].y;
		const float propHeight = worldBounds[1].z - worldBounds[0].z;
		float radius = 0.5f * idMath::Sqrt( dx * dx + dy * dy );
		idBounds localBounds;
		if( idMath::Fabs( axis[2].z ) > 0.9f && !hasNonOrthonormalRot &&
				collisionModelManager->GetModelBounds( cmHandle, localBounds ) && !localBounds.IsCleared() )
		{
			const float ldx = ( localBounds[1].x - localBounds[0].x ) * scaleVec.x;
			const float ldy = ( localBounds[1].y - localBounds[0].y ) * scaleVec.y;
			radius = 0.5f * idMath::Sqrt( ldx * ldx + ldy * ldy );
		}

		if( !isAASSolid && idStr::Icmp( obstacleTier, "ignore" ) == 0 )
		{
			continue;
		}

		const bool isCrowdTier = ( idStr::Icmp( obstacleTier, "crowd" ) == 0 );
		const bool isAASTier = ( idStr::Icmp( obstacleTier, "aas" ) == 0 );
		const bool tier1Structural = isAASSolid || isAASTier || ( !isCrowdTier && radius >= minBakeRadius );

		idVec2 hullVerts[BAAS_PROP_MAX_HULL_VERTS];
		int numHullVerts = 0;
		const int hullCap = tier1Structural ? ( int )BAAS_PROP_MAX_HULL_VERTS : 11;
		const bool hullOk = ComputeConvexHull2D( ptsXY, hullCap, hullVerts, numHullVerts );

		if( tier1Structural )
		{
			if( brushList != NULL )
			{
				idBrush* propBrush = CreatePropPrismBrush( hullOk ? hullVerts : NULL, numHullVerts, worldBounds, e );
				if( propBrush != NULL )
				{
					brushList->AddToTail( propBrush );
					bakedPropBrushes++;
				}
			}
		}
		else
		{
			if( !forceObstacle && !isCrowdTier && ( propHeight <= aasSettings->maxStepHeight || Max( dx, dy ) > 512.0f ) )
			{
				continue;
			}
			aasBuildPendingProp_t& pending = pendingProps.Alloc();
			pending.mapEntityIndex = ( int32 )e;
			pending.minZ = worldBounds[0].z;
			pending.maxZ = worldBounds[1].z;
			pending.flags = ( uint16 )( BAAS_PROP_FLAG_SOLID | ( ( forceObstacle || isCrowdTier ) ? BAAS_PROP_FLAG_FORCE_OBSTACLE : 0u ) );

			if( hullOk )
			{
				pending.numHullVerts = numHullVerts;
				idVec2 bMin( worldBounds[0].x, worldBounds[0].y );
				idVec2 bMax( worldBounds[1].x, worldBounds[1].y );
				for( int h = 0; h < numHullVerts; h++ )
				{
					pending.hullVerts[h] = hullVerts[h];
					if( hullVerts[h].x < bMin.x ) { bMin.x = hullVerts[h].x; }
					if( hullVerts[h].y < bMin.y ) { bMin.y = hullVerts[h].y; }
					if( hullVerts[h].x > bMax.x ) { bMax.x = hullVerts[h].x; }
					if( hullVerts[h].y > bMax.y ) { bMax.y = hullVerts[h].y; }
				}
				pending.boundsMin = bMin;
				pending.boundsMax = bMax;
			}
			else
			{
				float x0 = worldBounds[0].x;
				float x1 = worldBounds[1].x;
				float y0 = worldBounds[0].y;
				float y1 = worldBounds[1].y;
				if( x1 - x0 < 0.5f )
				{
					const float mx = 0.5f * ( x0 + x1 );
					x0 = mx - 0.25f;
					x1 = mx + 0.25f;
				}
				if( y1 - y0 < 0.5f )
				{
					const float my = 0.5f * ( y0 + y1 );
					y0 = my - 0.25f;
					y1 = my + 0.25f;
				}
				pending.boundsMin.Set( x0, y0 );
				pending.boundsMax.Set( x1, y1 );
				pending.numHullVerts = 4;
				pending.hullVerts[0].Set( x0, y0 );
				pending.hullVerts[1].Set( x1, y0 );
				pending.hullVerts[2].Set( x1, y1 );
				pending.hullVerts[3].Set( x0, y1 );
			}
		}
	}

	if( brushList != NULL && ( bakedPropBrushes > 0 || pendingProps.Num() > 0 || skippedArchProps > 0 ) )
	{
		common->Printf( "%6d structural prop brushes, %d runtime PROP footprints (%d passable arches skipped) for %s\n",
						bakedPropBrushes, pendingProps.Num(), skippedArchProps, aasSettings->fileExtension.c_str() );
	}
}

/*
============
idAASBuild::PopulatePropSection

WP-AD8: Computes propBakeCRC and builds the area-indexed 'PROP' CSR on file.
============
*/
void idAASBuild::PopulatePropSection( const idMapFile* mapFile, const idHashIndex* refHash, const idList<aasMapStaticRef_t>* refs, bool isReachRebuild, bool prevLoadedBinary, uint32 prevPropBakeCRC )
{
	if( file == NULL || aasSettings == NULL )
	{
		return;
	}

	const uint32 basePropCRC = CacheOrComputeBasePropCRC( mapFile, refHash, refs );
	const uint32 computedCRC = AAS_FinalizeStaticPropBakeCRC( basePropCRC, aasSettings->fileExtension.c_str() );
	uint32 storedCRC = computedCRC;
	if( isReachRebuild )
	{
		if( !prevLoadedBinary )
		{
			storedCRC = 0u;
			if( computedCRC != 0u )
			{
				common->Warning( "aas %s: runReach skipped from text AAS; structural prop carves unverified (propBakeCRC kept 0; run runAAS)", aasSettings->fileExtension.c_str() );
			}
		}
		else if( prevPropBakeCRC != computedCRC )
		{
			storedCRC = prevPropBakeCRC;
			common->Warning( "aas %s: static-prop structural carves are stale (previous propBakeCRC=0x%08x preserved vs map=0x%08x; run runAAS)",
							 aasSettings->fileExtension.c_str(), prevPropBakeCRC, computedCRC );
		}
	}
	file->SetPropBakeCRC( storedCRC );

	const int numProps = pendingProps.Num();
	const int numAreas = file->GetNumAreas();
	if( numProps == 0 || numAreas <= 1 || aasSettings->numBoundingBoxes <= 0 )
	{
		idList<baasPropRecord_t, TAG_AAS> emptyRecords;
		idList<idVec2, TAG_AAS> emptyVerts;
		idList<uint32, TAG_AAS> emptyOffsets;
		idList<uint32, TAG_AAS> emptyIds;
		file->SetPropSectionData( emptyRecords, emptyVerts, emptyOffsets, emptyIds );
		return;
	}

	const idBounds& bb = aasSettings->boundingBoxes[0];

	idList<baasPropRecord_t, TAG_AAS> records;
	idList<idVec2, TAG_AAS> hullVerts;
	records.SetNum( numProps );

	idList<uint32, TAG_AAS> areaCount;
	areaCount.SetNum( numAreas );
	memset( areaCount.Ptr(), 0, ( size_t )numAreas * sizeof( uint32 ) );

	struct areaPropPair_t
	{
		int		areaNum;
		uint32	propId;
	};
	idList<areaPropPair_t, TAG_AAS> pairs;
	idList<int> areasTmp;

	for( int pIdx = 0; pIdx < numProps; pIdx++ )
	{
		const aasBuildPendingProp_t& src = pendingProps[pIdx];
		baasPropRecord_t& rec = records[pIdx];
		rec.mapEntityIndex = src.mapEntityIndex;
		rec.boundsMin = src.boundsMin;
		rec.boundsMax = src.boundsMax;
		rec.minZ = src.minZ;
		rec.maxZ = src.maxZ;
		rec.firstHullVert = ( uint32 )hullVerts.Num();
		rec.numHullVerts = ( uint16 )src.numHullVerts;
		rec.flags = src.flags;
		rec.reserved = 0u;

		for( int h = 0; h < src.numHullVerts; h++ )
		{
			hullVerts.Append( src.hullVerts[h] );
		}

		// Expand prop world AABB by Minkowski negation of AI bounding box (-bb[1], -bb[0]) + CM_BOX_EPSILON.
		idBounds expBounds;
		expBounds[0].Set( src.boundsMin.x - bb[1].x - CM_BOX_EPSILON, src.boundsMin.y - bb[1].y - CM_BOX_EPSILON, src.minZ - bb[1].z );
		expBounds[1].Set( src.boundsMax.x - bb[0].x + CM_BOX_EPSILON, src.boundsMax.y - bb[0].y + CM_BOX_EPSILON, src.maxZ - bb[0].z );

		areasTmp.SetNum( 0 );
		file->GetBoundsAreas_r( 1, expBounds, areasTmp );

		int validCount = 0;
		for( int k = 0; k < areasTmp.Num(); k++ )
		{
			const int a = areasTmp[k];
			if( a >= 1 && a < numAreas )
			{
				areasTmp[validCount++] = a;
			}
		}
		areasTmp.SetNum( validCount );
		if( areasTmp.Num() > 1 )
		{
			std::sort( areasTmp.Ptr(), areasTmp.Ptr() + areasTmp.Num() );
			int uniqueCount = 1;
			for( int k = 1; k < areasTmp.Num(); k++ )
			{
				if( areasTmp[k] != areasTmp[uniqueCount - 1] )
				{
					areasTmp[uniqueCount++] = areasTmp[k];
				}
			}
			areasTmp.SetNum( uniqueCount );
		}

		for( int k = 0; k < areasTmp.Num(); k++ )
		{
			const int a = areasTmp[k];
			areaCount[a]++;
			areaPropPair_t pair = { a, ( uint32 )pIdx };
			pairs.Append( pair );
		}
	}

	idList<uint32, TAG_AAS> areaPropOffset;
	areaPropOffset.SetNum( numAreas + 1 );
	uint32 running = 0u;
	for( int a = 0; a < numAreas; a++ )
	{
		areaPropOffset[a] = running;
		running += areaCount[a];
	}
	areaPropOffset[numAreas] = running;

	idList<uint32, TAG_AAS> areaPropIds;
	areaPropIds.SetNum( ( int )running );
	idList<uint32, TAG_AAS> cursor;
	cursor.SetNum( numAreas );
	for( int a = 0; a < numAreas; a++ )
	{
		cursor[a] = areaPropOffset[a];
	}
	for( int k = 0; k < pairs.Num(); k++ )
	{
		const int a = pairs[k].areaNum;
		const uint32 dst = cursor[a]++;
		areaPropIds[( int )dst] = pairs[k].propId;
	}

	file->SetPropSectionData( records, hullVerts, areaPropOffset, areaPropIds );
}
