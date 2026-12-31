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

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include <cmath>
#include <cfloat>
#include <algorithm>
#include <vector>
#include "Game_local.h"
#include "FluidGrid_local.h"
#include "FluidAperture.h"
#include "FluidContainer.h"

bool SJ_TraceStaticHorizontalHit(
	const sjFluidSimState_t* sim,
	float srcX,
	float srcY,
	float dstX,
	float dstY,
	float z,
	idClipModel* const* staticCMs,
	int numStaticCMs )
{
	if( sim != NULL && sim->useSyntheticGeom )
	{
		const idVec3 start( srcX, srcY, z );
		const idVec3 delta( dstX - srcX, dstY - srcY, 0.0f );
		for( int i = 0; i < sim->synthSolids.Num(); ++i )
		{
			const idBounds& b = sim->synthSolids[i].bounds;
			if( start.z < b[0].z || start.z > b[1].z )
			{
				continue;
			}
			float t0 = 0.0f, t1 = 1.0f;
			for( int ax = 0; ax < 2; ++ax )
			{
				if( fabsf( delta[ax] ) < 1e-6f )
				{
					if( start[ax] <= b[0][ax] || start[ax] >= b[1][ax] ) { t0 = 2.0f; break; }
				}
				else
				{
					float ta = ( b[0][ax] - start[ax] ) / delta[ax];
					float tb = ( b[1][ax] - start[ax] ) / delta[ax];
					if( ta > tb ) { float tmp = ta; ta = tb; tb = tmp; }
					t0 = Max( t0, ta );
					t1 = Min( t1, tb );
				}
			}
			if( t0 <= t1 && t0 >= 0.0f && t1 <= 1.0f && t0 < 1.0f && t1 > 0.0f )
			{
				return true;
			}
		}
		return false;
	}
	if( collisionModelManager == NULL || !collisionModelManager->IsMapLoaded() )
	{
		return false;
	}
	trace_t tr;
	SJ_TraceWorldAndStaticEnts( idVec3( srcX, srcY, z ), idVec3( dstX, dstY, z ), NULL, staticCMs, numStaticCMs, tr );
	return ( tr.fraction < 1.0f );
}

static void SJ_EnsureStaticFaceSampled(
	const sjFluidSimState_t* sim,
	sjFluidSpan_t& srcSpan,
	sjFluidSpan_t* dstSpan,
	int cx,
	int cy,
	int nx,
	int ny,
	int dir )
{
	if( dir < 0 || dir >= 4 || dstSpan == NULL )
	{
		return;
	}
	const uint8_t bit = static_cast<uint8_t>( 1u << dir );
	if( ( srcSpan.staticFaceSampledMask & bit ) != 0u )
	{
		return;
	}
	srcSpan.staticFaceSampledMask |= bit;

	const int oppDir = dir ^ 1;
	const uint8_t oppBit = static_cast<uint8_t>( 1u << oppDir );
	const bool mirrorDst = ( ( dstSpan->staticFaceSampledMask & oppBit ) == 0u );

	const float loFloor = Max( srcSpan.floorZ, dstSpan->floorZ );
	const float hiCeil = Min( srcSpan.ceilingZ, dstSpan->ceilingZ );
	srcSpan.staticFaceSillZ[dir] = loFloor;
	if( hiCeil <= loFloor + 0.5f )
	{
		srcSpan.staticFaceBlockedMask |= bit;
		srcSpan.staticFaceMidBlockedMask |= bit;
		srcSpan.staticFaceHighBlockedMask |= bit;
		if( mirrorDst )
		{
			dstSpan->staticFaceSampledMask |= oppBit;
			dstSpan->staticFaceBlockedMask |= oppBit;
			dstSpan->staticFaceMidBlockedMask |= oppBit;
			dstSpan->staticFaceHighBlockedMask |= oppBit;
			dstSpan->staticFaceSillZ[oppDir] = loFloor;
		}
		return;
	}
	const float zLow = Min( loFloor + 2.0f, hiCeil - 0.5f );
	const float zMid = 0.5f * ( loFloor + hiCeil );
	const float zHigh = Max( zMid, hiCeil - 2.0f );

	const float srcX = ( float( cx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
	const float srcY = ( float( cy ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
	const float dstX = ( float( nx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
	const float dstY = ( float( ny ) + 0.5f ) * SJ_FLUID_CELL_SIZE;

	idClipModel* staticCMs[16];
	int numStaticCMs = 0;
	if( SJ_IsLiveClipReady( sim ) )
	{
		idBounds traceBounds;
		traceBounds.Clear();
		traceBounds.AddPoint( idVec3( srcX, srcY, loFloor - 1.0f ) );
		traceBounds.AddPoint( idVec3( dstX, dstY, hiCeil + 1.0f ) );
		traceBounds.ExpandSelf( 1.0f );
		numStaticCMs = SJ_GatherStaticEntityClipModels( sim, traceBounds, staticCMs, 16 );
	}

	const bool hitLow = SJ_TraceStaticHorizontalHit( sim, srcX, srcY, dstX, dstY, zLow, staticCMs, numStaticCMs );
	const bool hitMid = SJ_TraceStaticHorizontalHit( sim, srcX, srcY, dstX, dstY, zMid, staticCMs, numStaticCMs );
	const bool hitHigh = SJ_TraceStaticHorizontalHit( sim, srcX, srcY, dstX, dstY, zHigh, staticCMs, numStaticCMs );

	if( hitMid )
	{
		srcSpan.staticFaceMidBlockedMask |= bit;
	}
	if( hitHigh )
	{
		srcSpan.staticFaceHighBlockedMask |= bit;
	}

	if( hitLow && hitMid && hitHigh )
	{
		// Full-height thin wall / glass pane
		srcSpan.staticFaceBlockedMask |= bit;
	}
	else if( hitLow )
	{
		// Low or mid-height curb: binary search curb top so rising water can overtop
		float lo = hitMid ? zMid : zLow;
		float hi = hitMid ? zHigh : zMid;
		for( int step = 0; step < 5; ++step )
		{
			const float probeZ = 0.5f * ( lo + hi );
			if( SJ_TraceStaticHorizontalHit( sim, srcX, srcY, dstX, dstY, probeZ, staticCMs, numStaticCMs ) )
			{
				lo = probeZ;
			}
			else
			{
				hi = probeZ;
			}
		}
		srcSpan.staticFaceSillZ[dir] = hi;
	}

	if( mirrorDst )
	{
		dstSpan->staticFaceSampledMask |= oppBit;
		if( ( srcSpan.staticFaceBlockedMask & bit ) != 0u ) dstSpan->staticFaceBlockedMask |= oppBit;
		if( ( srcSpan.staticFaceMidBlockedMask & bit ) != 0u ) dstSpan->staticFaceMidBlockedMask |= oppBit;
		if( ( srcSpan.staticFaceHighBlockedMask & bit ) != 0u ) dstSpan->staticFaceHighBlockedMask |= oppBit;
		dstSpan->staticFaceSillZ[oppDir] = srcSpan.staticFaceSillZ[dir];
	}
}

bool SJ_EvaluateFaceObstruction(
	const sjFluidSimState_t* sim,
	int cx,
	int cy,
	int nx,
	int ny,
	float wettedBottomZ,
	float wettedTopZ,
	float& outSillTopZ,
	sjFluidSpan_t* srcSpan,
	sjFluidSpan_t* dstSpan,
	int dir,
	const sjFluidTile_t* srcTile,
	bool updateFaceBlockCache )
{
	auto finish = [&]( bool blocked ) -> bool
	{
		if( updateFaceBlockCache && srcSpan != NULL && dir >= 0 && dir < 4 )
		{
			const uint8_t bit = static_cast<uint8_t>( 1u << dir );
			const uint8_t prevMask = srcSpan->lastBlockedFaceMask;
			if( blocked )
			{
				srcSpan->lastBlockedFaceMask |= bit;
			}
			else
			{
				srcSpan->lastBlockedFaceMask &= static_cast<uint8_t>( ~bit );
			}
			if( srcSpan->lastBlockedFaceMask != prevMask && srcTile != NULL )
			{
				const_cast<sjFluidTile_t*>( srcTile )->cachedSnapValid = false;
			}
		}
		return blocked;
	};

	outSillTopZ = wettedBottomZ;
	if( wettedTopZ <= wettedBottomZ + 0.25f )
	{
		return finish( true );
	}

	float openBot = wettedBottomZ;
	float openTop = wettedTopZ;

	if( srcSpan != NULL && dir >= 0 && dir < 4 )
	{
		if( dstSpan != NULL )
		{
			SJ_EnsureStaticFaceSampled( sim, *srcSpan, dstSpan, cx, cy, nx, ny, dir );
		}
		const uint8_t bit = static_cast<uint8_t>( 1u << dir );
		if( ( srcSpan->staticFaceSampledMask & bit ) != 0u )
		{
			if( ( srcSpan->staticFaceBlockedMask & bit ) != 0u )
			{
				return finish( true );
			}
			if( srcSpan->staticFaceSillZ[dir] > openBot )
			{
				openBot = srcSpan->staticFaceSillZ[dir];
			}
			const float loFloor = ( dstSpan != NULL ) ? Max( srcSpan->floorZ, dstSpan->floorZ ) : srcSpan->floorZ;
			const float hiCeil = ( dstSpan != NULL ) ? Min( srcSpan->ceilingZ, dstSpan->ceilingZ ) : srcSpan->ceilingZ;
			// Upper lintel / ceiling baffle (when low face is open)
			if( srcSpan->staticFaceSillZ[dir] <= loFloor + 0.5f )
			{
				if( ( srcSpan->staticFaceMidBlockedMask & bit ) != 0u )
				{
					const float zMid = 0.5f * ( loFloor + hiCeil );
					openTop = Min( openTop, zMid );
				}
				else if( ( srcSpan->staticFaceHighBlockedMask & bit ) != 0u && openBot >= hiCeil - 20.0f )
				{
					return finish( true );
				}
			}
			if( openTop <= openBot + 0.25f )
			{
				return finish( true );
			}
		}
	}

	const idBounds faceSlab = SJ_MakeFaceBounds( cx, cy, nx, ny, openBot + 0.25f, openTop - 0.25f );
	if( faceSlab[0].z >= faceSlab[1].z )
	{
		return finish( true );
	}

	float apSillZ = openBot;
	if( SJ_FluidQueryClosedApertureSill( faceSlab, openBot, openTop, apSillZ ) )
	{
		return finish( true );
	}
	openBot = Max( openBot, apSillZ );
	if( openTop <= openBot + 0.25f )
	{
		return finish( true );
	}

	if( sim->dynamicDams.Num() > 0 && sim->dynamicDamsUnion.IntersectsBounds( faceSlab ) )
	{
		const bool useTileSlice = ( srcTile != NULL && srcTile->damSpatialStamp == sim->damSpatialStamp && sim->builtDamSpatialStamp == sim->damSpatialStamp );
		const int damLoopCount = useTileSlice ? int( srcTile->damSliceCount ) : sim->dynamicDams.Num();
		if( damLoopCount > 0 )
		{
			const float preDamBot = openBot;
			const int sliceStart = useTileSlice ? int( srcTile->damSliceStart ) : 0;
			for( int di = 0; di < damLoopCount; ++di )
			{
				const int i = useTileSlice ? sim->tileDamIndices[sliceStart + di] : di;
				const idBounds& db = sim->dynamicDams[i].worldBounds;
				if( db[1].x < faceSlab[0].x || db[0].x > faceSlab[1].x ||
					db[1].y < faceSlab[0].y || db[0].y > faceSlab[1].y )
				{
					continue;
				}
				const float b0 = db[0].z;
				const float b1 = db[1].z;
				if( b1 <= openBot + 0.05f || b0 >= openTop - 0.05f )
				{
					continue;
				}
				if( b0 <= openBot + 2.0f && b1 >= openTop - 0.05f )
				{
					return finish( true );
				}
				if( b0 <= openBot + 2.0f && b1 < openTop )
				{
					openBot = Max( openBot, b1 );
				}
				else if( b0 > openBot + 2.0f && b1 >= openTop - 0.05f )
				{
					openTop = Min( openTop, b0 );
				}
				else
				{
					openTop = Min( openTop, b0 );
				}
				if( openTop <= openBot + 0.25f )
				{
					return finish( true );
				}
			}
			if( openBot > preDamBot )
			{
				const idBounds reSlab = SJ_MakeFaceBounds( cx, cy, nx, ny, openBot + 0.25f, openTop - 0.25f );
				float reSill = openBot;
				if( reSlab[0].z >= reSlab[1].z || SJ_FluidQueryClosedApertureSill( reSlab, openBot, openTop, reSill ) )
				{
					return finish( true );
				}
				openBot = Max( openBot, reSill );
				if( openTop <= openBot + 0.25f )
				{
					return finish( true );
				}
			}
		}
	}

	outSillTopZ = openBot;
	return finish( false );
}

static bool SJ_IsFaceBlocked( const sjFluidSimState_t* sim, int cx, int cy, int nx, int ny, float zBot, float zTop )
{
	float dummySill = zBot;
	return SJ_EvaluateFaceObstruction( sim, cx, cy, nx, ny, zBot, zTop, dummySill );
}

static bool SJ_IsDiagonalLPathBlocked(
	const sjFluidSimState_t* sim,
	int cx,
	int cy,
	sjFluidSpan_t* srcSpan,
	int ncx,
	int ncy,
	sjFluidSpan_t* dstSpan,
	float zBot,
	float zTop )
{
	if( srcSpan == NULL || dstSpan == NULL || zTop <= zBot + 0.25f )
	{
		return true;
	}
	const int dx = ncx - cx;
	const int dy = ncy - cy;
	if( abs( dx ) != 1 || abs( dy ) != 1 )
	{
		const bool ax1 = ( dx != 0 ) ? SJ_IsFaceBlocked( sim, cx, cy, ncx, cy, zBot, zTop ) : false;
		const bool ax2 = ( dy != 0 ) ? SJ_IsFaceBlocked( sim, ncx, cy, ncx, ncy, zBot, zTop ) : false;
		const bool by1 = ( dy != 0 ) ? SJ_IsFaceBlocked( sim, cx, cy, cx, ncy, zBot, zTop ) : false;
		const bool by2 = ( dx != 0 ) ? SJ_IsFaceBlocked( sim, cx, ncy, ncx, ncy, zBot, zTop ) : false;
		return ( ax1 || ax2 ) && ( by1 || by2 );
	}

	const int dirX = ( dx > 0 ) ? 0 : 1;
	const int dirY = ( dy > 0 ) ? 2 : 3;

	auto isPathBlocked = [&]( int midCx, int midCy, int hop1Dir, int hop2Dir ) -> bool
	{
		sjFluidSimState_t* mutSim = const_cast<sjFluidSimState_t*>( sim );
		sjFluidColumn_t* midCol = SJ_GetExistingPopulatedColumn( mutSim, midCx, midCy );
		const int midIdx = SJ_FindMatchingNeighborSpan( midCol, *srcSpan, false );
		if( midIdx >= 0 )
		{
			sjFluidSpan_t& midSp = midCol->spans[midIdx];
			const float ov1Bot = Max( zBot, midSp.CrustTopZ() );
			const float ov1Top = Min( zTop, midSp.ceilingZ );
			float sill1 = ov1Bot;
			if( SJ_EvaluateFaceObstruction( sim, cx, cy, midCx, midCy, ov1Bot, ov1Top, sill1, srcSpan, &midSp, hop1Dir ) )
			{
				return true;
			}
			const float ov2Bot = Max( zBot, midSp.CrustTopZ() );
			const float ov2Top = Min( zTop, midSp.ceilingZ );
			float sill2 = ov2Bot;
			if( SJ_EvaluateFaceObstruction( sim, midCx, midCy, ncx, ncy, ov2Bot, ov2Top, sill2, &midSp, dstSpan, hop2Dir ) )
			{
				return true;
			}
			return false;
		}
		int mtx, mty, mci;
		SJ_CellToTileLocal( midCx, midCy, mtx, mty, mci );
		sjFluidTile_t* mTile = SJ_FindTile( mutSim, mtx, mty );
		if( mTile != NULL && mTile->cols[mci].geometrySampled )
		{
			return true;
		}
		if( SJ_IsFaceBlocked( sim, cx, cy, midCx, midCy, zBot, zTop ) ||
			SJ_IsFaceBlocked( sim, midCx, midCy, ncx, ncy, zBot, zTop ) )
		{
			return true;
		}
		const float probeZ = 0.5f * ( zBot + zTop );
		const float srcX = ( float( cx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
		const float srcY = ( float( cy ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
		const float midX = ( float( midCx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
		const float midY = ( float( midCy ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
		const float dstX = ( float( ncx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
		const float dstY = ( float( ncy ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
		idClipModel* staticCMs[16];
		int numStaticCMs = 0;
		if( SJ_IsLiveClipReady( sim ) )
		{
			idBounds b;
			b.Clear();
			b.AddPoint( idVec3( srcX, srcY, probeZ ) );
			b.AddPoint( idVec3( midX, midY, probeZ ) );
			b.AddPoint( idVec3( dstX, dstY, probeZ ) );
			b.ExpandSelf( 2.0f );
			numStaticCMs = SJ_GatherStaticEntityClipModels( sim, b, staticCMs, 16 );
		}
		return SJ_TraceStaticHorizontalHit( sim, srcX, srcY, midX, midY, probeZ, staticCMs, numStaticCMs ) ||
			   SJ_TraceStaticHorizontalHit( sim, midX, midY, dstX, dstY, probeZ, staticCMs, numStaticCMs );
	};

	return isPathBlocked( ncx, cy, dirX, dirY ) && isPathBlocked( cx, ncy, dirY, dirX );
}

// ---------------------------------------------------------------------------
// Capacity-Capped Deposit & Ballistic Weir Stream Stepping (R2-C2, R2-M1)
// ---------------------------------------------------------------------------
int64_t SJ_DepositLiquidWithCap(
	sjFluidSimState_t* sim,
	int startCx,
	int startCy,
	int startSpanIdx,
	sjFluidElement_t elem,
	int64_t amountQ,
	uint32_t bodyId,
	uint32_t bodyGen,
	const idVec2& velXY,
	bool blendVelByWeight,
	int upstreamCx,
	int upstreamCy,
	int upstreamSpanIdx,
	uint8_t bloodDist )
{
	if( sim == NULL || amountQ <= 0 || elem < 0 || elem >= SJ_NUM_LIQUID_ELEMS )
	{
		return 0;
	}

	auto depositIntoSpan = [&]( int cx, int cy, sjFluidSpan_t& dst, int64_t wantQ ) -> int64_t
	{
		const int64_t maxQ = dst.MaxLiquidQ();
		const int64_t oldTotQ = dst.TotalLiquidQ();
		const int64_t roomQ = Max<int64_t>( 0, maxQ - oldTotQ );
		const int64_t acceptQ = Min( wantQ, roomQ );
		if( acceptQ <= 0 )
		{
			return 0;
		}
		const bool wasEmpty = ( dst.liquidQ[elem] == 0 );
		dst.liquidQ[elem] += acceptQ;
		if( wasEmpty && bodyId > 0u )
		{
			dst.bodyId[elem] = bodyId;
			dst.bodyGen[elem] = ( bodyGen > 0u ) ? bodyGen : 1u;
			if( bodyId >= sim->nextBodyId )
			{
				sim->nextBodyId = bodyId + 1u;
			}
		}
		if( elem == SJ_ELEM_WATER && dst.burning )
		{
			dst.dousePending = true;
		}
		if( elem == SJ_ELEM_BLOOD )
		{
			dst.bloodSourceDist = uint8_t( Min( int( dst.bloodSourceDist ), int( bloodDist ) ) );
		}
		dst.wetLastTimeMs = sim->simTimeMs;
		dst.highWaterZ = Max( dst.highWaterZ, dst.SurfaceZ() );
		if( blendVelByWeight )
		{
			const int64_t newTotQ = oldTotQ + acceptQ;
			if( newTotQ > 0 )
			{
				dst.velX = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP,
					( float( oldTotQ ) * dst.velX + float( acceptQ ) * velXY.x ) / float( newTotQ ) );
				dst.velY = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP,
					( float( oldTotQ ) * dst.velY + float( acceptQ ) * velXY.y ) / float( newTotQ ) );
			}
		}
		else if( velXY.LengthSqr() > 1e-4f )
		{
			dst.velX = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP, dst.velX + velXY.x );
			dst.velY = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP, dst.velY + velXY.y );
		}

		int tx, ty, colIdx;
		SJ_CellToTileLocal( cx, cy, tx, ty, colIdx );
		SJ_WakeTileAndNeighbors( sim, tx, ty );
		SJ_BumpCellAndBorderVisualStamps( sim, cx, cy );
		SJ_AddCellSteppedBounds( sim, cx, cy, dst.floorZ, dst.ceilingZ );
		if( wasEmpty )
		{
			sim->bodiesDirty = true;
		}
		else
		{
			sim->bodyVolumesDirty = true;
		}
		return acceptQ;
	};

	int64_t deposited = 0;
	int64_t remQ = amountQ;

	sjFluidColumn_t* startCol = SJ_GetExistingPopulatedColumn( sim, startCx, startCy );
	if( startCol != NULL && startSpanIdx >= 0 && startSpanIdx < startCol->numSpans )
	{
		const int64_t got = depositIntoSpan( startCx, startCy, startCol->spans[startSpanIdx], remQ );
		deposited += got;
		remQ -= got;
	}

	// If full, back excess up into upstream span if provided
	if( remQ > 0 && upstreamSpanIdx >= 0 )
	{
		sjFluidColumn_t* upCol = SJ_GetExistingPopulatedColumn( sim, upstreamCx, upstreamCy );
		if( upCol != NULL && upstreamSpanIdx < upCol->numSpans )
		{
			const int64_t got = depositIntoSpan( upstreamCx, upstreamCy, upCol->spans[upstreamSpanIdx], remQ );
			deposited += got;
			remQ -= got;
		}
	}

	// Spill remaining excess into nearby connected open spans via bounded BFS
	if( remQ > 0 && startCol != NULL && startSpanIdx >= 0 && startSpanIdx < startCol->numSpans )
	{
		struct bfsCell_t { int cx; int cy; int si; };
		idStaticList<bfsCell_t, 64> queue;
		queue.Append( { startCx, startCy, startSpanIdx } );
		static const int kDx[4] = { 1, -1, 0, 0 };
		static const int kDy[4] = { 0, 0, 1, -1 };

		for( int qi = 0; qi < queue.Num() && remQ > 0; ++qi )
		{
			const bfsCell_t cur = queue[qi];
			sjFluidColumn_t* curCol = SJ_GetExistingPopulatedColumn( sim, cur.cx, cur.cy );
			if( curCol == NULL || cur.si >= curCol->numSpans )
			{
				continue;
			}
			sjFluidSpan_t& curSp = curCol->spans[cur.si];
			for( int d = 0; d < 4 && remQ > 0; ++d )
			{
				const int nx = cur.cx + kDx[d];
				const int ny = cur.cy + kDy[d];
				sjFluidColumn_t* ncol = SJ_EnsureColumnSampled( sim, nx, ny, curSp.CrustTopZ() + 2.0f, true, true );
				const int nsi = SJ_FindMatchingNeighborSpan( ncol, curSp, true );
				if( nsi < 0 )
				{
					continue;
				}
				sjFluidSpan_t& nsp = ncol->spans[nsi];
				const float ovBot = Max( curSp.floorZ, nsp.floorZ );
				const float ovTop = Min( curSp.ceilingZ, nsp.ceilingZ );
				float dummySill = ovBot;
				if( SJ_EvaluateFaceObstruction( sim, cur.cx, cur.cy, nx, ny, ovBot, ovTop, dummySill, &curSp, &nsp, d ) )
				{
					continue;
				}
				const int64_t got = depositIntoSpan( nx, ny, nsp, remQ );
				deposited += got;
				remQ -= got;

				bool alreadyQueued = false;
				for( int k = 0; k < queue.Num(); ++k )
				{
					if( queue[k].cx == nx && queue[k].cy == ny && queue[k].si == nsi )
					{
						alreadyQueued = true;
						break;
					}
				}
				if( !alreadyQueued && queue.Num() < queue.Max() )
				{
					queue.Append( { nx, ny, nsi } );
				}
			}
		}
	}

	return deposited;
}

static int SJ_FindOpenSpanContainingZ( const sjFluidColumn_t* col, float z )
{
	if( col == NULL || col->numSpans == 0 )
	{
		return -1;
	}
	int bestIdx = -1;
	float bestDist = 1e30f;
	for( int i = 0; i < col->numSpans; ++i )
	{
		const sjFluidSpan_t& sp = col->spans[i];
		if( z >= sp.floorZ - 0.5f && z <= sp.ceilingZ + 0.5f )
		{
			const float midZ = 0.5f * ( sp.floorZ + sp.ceilingZ );
			const float d = fabsf( z - midZ );
			if( bestIdx < 0 || d < bestDist )
			{
				bestIdx = i;
				bestDist = d;
			}
		}
	}
	return bestIdx;
}

static bool SJ_IsStreamStepBlocked(
	sjFluidSimState_t* sim,
	const idVec3& fromPos,
	const idVec3& toPos,
	int fromCx,
	int fromCy,
	int fromSpanIdx,
	int toCx,
	int toCy,
	int toSpanIdx,
	bool skipWorldTrace = false )
{
	sjFluidColumn_t* fromCol = SJ_GetExistingPopulatedColumn( sim, fromCx, fromCy );
	sjFluidColumn_t* toCol = SJ_GetExistingPopulatedColumn( sim, toCx, toCy );
	if( fromCol == NULL || toCol == NULL || fromSpanIdx < 0 || fromSpanIdx >= fromCol->numSpans || toSpanIdx < 0 || toSpanIdx >= toCol->numSpans )
	{
		return true;
	}
	sjFluidSpan_t& fromSp = fromCol->spans[fromSpanIdx];
	sjFluidSpan_t& toSp = toCol->spans[toSpanIdx];

	// Vertical span overlap check at current Z so stream cannot jump across a solid floor/ceiling slab
	const float ovBot = Max( fromSp.floorZ, toSp.floorZ );
	const float ovTop = Min( fromSp.ceilingZ, toSp.ceilingZ );
	if( ovTop <= ovBot + 0.5f || toPos.z < ovBot - 0.5f || toPos.z > ovTop + 0.5f )
	{
		return true;
	}

	const float zLo = Min( fromPos.z, toPos.z ) - 0.5f;
	const float zHi = Max( fromPos.z, toPos.z ) + 0.5f;
	if( fromCx != toCx || fromCy != toCy )
	{
		const int dx = toCx - fromCx;
		const int dy = toCy - fromCy;
		if( abs( dx ) + abs( dy ) == 1 )
		{
			const int dir = ( dx > 0 ) ? 0 : ( ( dx < 0 ) ? 1 : ( ( dy > 0 ) ? 2 : 3 ) );
			float dummySill = zLo;
			if( SJ_EvaluateFaceObstruction( sim, fromCx, fromCy, toCx, toCy, zLo, zHi, dummySill, &fromSp, &toSp, dir ) )
			{
				return true;
			}
		}
		else if( SJ_IsDiagonalLPathBlocked( sim, fromCx, fromCy, &fromSp, toCx, toCy, &toSp, zLo, zHi ) )
		{
			return true;
		}
	}

	if( !skipWorldTrace && !sim->useSyntheticGeom && collisionModelManager != NULL && collisionModelManager->IsMapLoaded() )
	{
		idClipModel* staticCMs[16];
		int numStaticCMs = 0;
		if( SJ_IsLiveClipReady( sim ) )
		{
			idBounds tb;
			tb.Clear();
			tb.AddPoint( fromPos );
			tb.AddPoint( toPos );
			tb.ExpandSelf( 1.0f );
			numStaticCMs = SJ_GatherStaticEntityClipModels( sim, tb, staticCMs, 16 );
		}
		trace_t tr;
		SJ_TraceWorldAndStaticEnts( fromPos, toPos, NULL, staticCMs, numStaticCMs, tr );
		if( tr.fraction < 1.0f )
		{
			return true;
		}
	}
	else if( sim->useSyntheticGeom )
	{
		if( SJ_PointInsideSynthSolids( sim, toPos.x, toPos.y, toPos.z ) )
		{
			return true;
		}
		// Check synthetic solid crossing along segment
		const idVec3 delta = toPos - fromPos;
		for( int si = 0; si < sim->synthSolids.Num(); ++si )
		{
			float te = 0.0f, tx = 1.0f;
			if( SJ_ClipSegmentToBounds( fromPos, delta, sim->synthSolids[si].bounds, te, tx ) && tx > te )
			{
				return true;
			}
		}
	}
	return false;
}

static void SJ_StepBallisticStreams( sjFluidSimState_t* sim, float dtSec )
{
	if( sim->streams.Num() == 0 )
	{
		return;
	}
	for( int i = sim->streams.Num() - 1; i >= 0; --i )
	{
		sjFluidStream_t& st = sim->streams[i];
		if( st.volumeQ <= 0 )
		{
			sim->streams.RemoveIndex( i );
			continue;
		}

		const idVec3 prevPos = st.currentPos;
		const float newAge = st.ageSec + dtSec;
		idVec3 nextPos;
		nextPos.x = st.startPos.x + st.initialVel.x * newAge;
		nextPos.y = st.startPos.y + st.initialVel.y * newAge;
		nextPos.z = st.startPos.z + st.initialVel.z * newAge - 0.5f * SJ_FLUID_GRAVITY_U * newAge * newAge;
		const idVec3 nextVel( st.initialVel.x, st.initialVel.y, st.initialVel.z - SJ_FLUID_GRAVITY_U * newAge );

		if( sim == &g_fgLiveSim && !sim->useSyntheticGeom )
		{
			const int64_t caughtQ = SJ_ContainerInterceptOverheadFluid( prevPos, nextPos, st.element, st.volumeQ, false );
			if( caughtQ > 0 )
			{
				st.volumeQ -= caughtQ;
				sim->stats.totalDrainedQ += caughtQ;
				if( st.volumeQ <= 0 )
				{
					sim->streams.RemoveIndex( i );
					continue;
				}
			}
		}

		// Sub-step segment against 16u columns to find exact landing span/floor or wall hit
		const float segLen = ( nextPos - prevPos ).Length();
		const int steps = idMath::ClampInt( 1, 64, idMath::Ftoi( idMath::Ceil( segLen / 4.0f ) ) );
		bool landed = false;
		idVec3 landPos = nextPos;
		int prevOpenCx = SJ_FloorCell( prevPos.x );
		int prevOpenCy = SJ_FloorCell( prevPos.y );
		sjFluidColumn_t* initCol = SJ_EnsureColumnSampled( sim, prevOpenCx, prevOpenCy, prevPos.z, true, true );
		int prevOpenSpanIdx = SJ_FindOpenSpanContainingZ( initCol, prevPos.z );
		if( prevOpenSpanIdx < 0 )
		{
			// Lip positions sit right on cell edge; step slightly back along launch dir to seed valid open cell
			idVec2 backDir( st.initialVel.x, st.initialVel.y );
			if( backDir.Normalize() > 1e-3f )
			{
				const idVec3 backPt = prevPos - idVec3( backDir.x * 2.0f, backDir.y * 2.0f, 0.0f );
				const int bx = SJ_FloorCell( backPt.x );
				const int by = SJ_FloorCell( backPt.y );
				sjFluidColumn_t* bcol = SJ_EnsureColumnSampled( sim, bx, by, prevPos.z, true, true );
				const int bsi = SJ_FindOpenSpanContainingZ( bcol, prevPos.z );
				if( bsi >= 0 )
				{
					prevOpenCx = bx;
					prevOpenCy = by;
					prevOpenSpanIdx = bsi;
				}
			}
			if( prevOpenSpanIdx < 0 )
			{
				prevOpenSpanIdx = SJ_FindBestSpanForZ( initCol, prevPos.z );
			}
		}

		int landCx = prevOpenCx;
		int landCy = prevOpenCy;
		int landSpanIdx = prevOpenSpanIdx;
		int upstreamCx = prevOpenCx;
		int upstreamCy = prevOpenCy;
		int upstreamSpanIdx = prevOpenSpanIdx;
		idVec3 prevP = prevPos;

		// FS2-22: Trace world/static CMs ONCE per tick per stream instead of every 4u substep.
		float worldHitFrac = 1.0f;
		if( !sim->useSyntheticGeom && collisionModelManager != NULL && collisionModelManager->IsMapLoaded() )
		{
			idClipModel* staticCMs[16];
			int numStaticCMs = 0;
			if( SJ_IsLiveClipReady( sim ) )
			{
				idBounds tb;
				tb.Clear();
				tb.AddPoint( prevPos );
				tb.AddPoint( nextPos );
				tb.ExpandSelf( 1.0f );
				numStaticCMs = SJ_GatherStaticEntityClipModels( sim, tb, staticCMs, 16 );
			}
			trace_t tr;
			SJ_TraceWorldAndStaticEnts( prevPos, nextPos, NULL, staticCMs, numStaticCMs, tr );
			worldHitFrac = tr.fraction;
		}

		for( int s = 1; s <= steps; ++s )
		{
			const float f = float( s ) / float( steps );
			const idVec3 p = prevPos + ( nextPos - prevPos ) * f;
			const int cx = SJ_FloorCell( p.x );
			const int cy = SJ_FloorCell( p.y );
			sjFluidColumn_t* col = SJ_EnsureColumnSampled( sim, cx, cy, p.z, true, true );
			const int openSpanIdx = SJ_FindOpenSpanContainingZ( col, p.z );

			bool hitObstacle = ( col == NULL || col->numSpans == 0 || openSpanIdx < 0 );
			if( !hitObstacle && worldHitFrac < 1.0f && f >= worldHitFrac )
			{
				hitObstacle = true;
			}
			if( !hitObstacle && prevOpenSpanIdx >= 0 && ( cx != prevOpenCx || cy != prevOpenCy ) )
			{
				hitObstacle = SJ_IsStreamStepBlocked( sim, prevP, p, prevOpenCx, prevOpenCy, prevOpenSpanIdx, cx, cy, openSpanIdx, true );
			}

			if( hitObstacle )
			{
				// Hit solid rock/wall/ceiling/dam: deposit into last valid open span (never advance prevOpen* into solid!)
				landCx = prevOpenCx;
				landCy = prevOpenCy;
				landSpanIdx = prevOpenSpanIdx;
				landPos = prevP;
				landed = true;
				break;
			}

			const sjFluidSpan_t& sp = col->spans[openSpanIdx];
			if( p.z <= sp.SurfaceZ() + 0.5f )
			{
				upstreamCx = prevOpenCx;
				upstreamCy = prevOpenCy;
				upstreamSpanIdx = prevOpenSpanIdx;
				landCx = cx;
				landCy = cy;
				landSpanIdx = openSpanIdx;
				landPos = p;
				landPos.z = sp.SurfaceZ();
				landed = true;
				break;
			}

			prevOpenCx = cx;
			prevOpenCy = cy;
			prevOpenSpanIdx = openSpanIdx;
			prevP = p;
		}

		// Failsafe if stream fell below world bounds
		if( !landed && newAge > 10.0f )
		{
			landCx = prevOpenCx;
			landCy = prevOpenCy;
			landSpanIdx = prevOpenSpanIdx;
			landPos = prevPos;
			landed = true;
		}

		if( landed )
		{
			const int64_t depositedQ = SJ_DepositLiquidWithCap(
				sim, landCx, landCy, landSpanIdx,
				st.element, st.volumeQ, st.bodyId, st.bodyGen,
				idVec2( nextVel.x * 0.25f, nextVel.y * 0.25f ), false,
				upstreamCx, upstreamCy, upstreamSpanIdx );
			if( depositedQ < st.volumeQ )
			{
				// Nowhere valid to store remaining excess: credit drained so ledger stays exact
				sim->stats.totalDrainedQ += ( st.volumeQ - depositedQ );
			}
			if( depositedQ > 0 && gameRenderWorld != NULL && !sim->useSyntheticGeom )
			{
				const int slot = SJ_FluidGetElementSpec( st.element ).renderMediaSlot;
				gameRenderWorld->AddFieldEvent( FIELD_EVENT_WAKE, landPos, 32.0f, 8.0f, slot );
			}
			sim->streams.RemoveIndex( i );
		}
		else
		{
			st.ageSec = newAge;
			st.currentPos = nextPos;
			st.vel = nextVel;
		}
	}
}

static bool SJ_SpawnOrMergeStream(
	sjFluidSimState_t* sim,
	sjFluidElement_t elem,
	int64_t volumeQ,
	uint32_t bodyId,
	uint32_t bodyGen,
	const idVec3& startPos,
	const idVec3& initialVel )
{
	if( volumeQ <= 0 )
	{
		return true;
	}
	// Merge with freshly launched stream at the same lip (< 0.02s age) with same element, bodyId, and aligned horizontal direction (NB-17)
	for( int i = 0; i < sim->streams.Num(); ++i )
	{
		sjFluidStream_t& s = sim->streams[i];
		if( s.element == elem && s.bodyId == bodyId && s.ageSec < 0.02f &&
			( s.startPos - startPos ).LengthSqr() <= 256.0f &&
			( s.initialVel.x * initialVel.x + s.initialVel.y * initialVel.y ) > 0.0f )
		{
			const int64_t totalQ = s.volumeQ + volumeQ;
			const float w0 = float( s.volumeQ ) / float( totalQ );
			const float w1 = float( volumeQ ) / float( totalQ );
			s.startPos = s.startPos * w0 + startPos * w1;
			s.currentPos = s.startPos;
			s.initialVel = s.initialVel * w0 + initialVel * w1;
			s.vel = s.initialVel;
			s.ageSec = s.ageSec * w0;
			s.volumeQ = totalQ;
			return true;
		}
	}
	if( sim->streams.Num() >= SJ_FLUID_MAX_STREAMS )
	{
		// R2-m4: At 512-stream cap, only merge within 32u of startPos and same element + bodyId;
		// otherwise return false so caller retains volume in the weir lip cell.
		int best = -1;
		float bestDist = 32.0f * 32.0f;
		for( int i = 0; i < sim->streams.Num(); ++i )
		{
			const sjFluidStream_t& s = sim->streams[i];
			if( s.element == elem && s.bodyId == bodyId )
			{
				const float d = ( s.currentPos - startPos ).LengthSqr();
				if( d <= bestDist )
				{
					bestDist = d;
					best = i;
				}
			}
		}
		if( best >= 0 )
		{
			sim->streams[best].volumeQ += volumeQ;
			return true;
		}
		return false;
	}
	sjFluidStream_t ns;
	ns.element = elem;
	ns.volumeQ = volumeQ;
	ns.bodyId = bodyId;
	ns.bodyGen = bodyGen;
	ns.startPos = startPos;
	ns.initialVel = initialVel;
	ns.currentPos = startPos;
	ns.vel = initialVel;
	ns.ageSec = 0.0f;
	sim->streams.Append( ns );
	return true;
}

// ---------------------------------------------------------------------------
// 5. Phase 3 Fluid Step, Visual Export & Save/Restore
// ---------------------------------------------------------------------------
void SJ_FluidStepTick( int dtMs, const idVec3& activeCenter )
{
	sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == NULL || !sim->initialized || dtMs <= 0 )
	{
		return;
	}

	const uint64 startUs = Sys_Microseconds();
	sim->activeCenter = activeCenter;
	sim->simTimeMs += dtMs;
	sim->tickCounter++;

	// 1. Same-tick aperture unsealing (R2-m8 / FS2-17 / NB-27)
	idList<sjFluidApertureEvent_t> apEvents;
	SJ_ConsumeFluidApertureEvents( apEvents );
	bool anyApertureAffectedFluid = false;
	for( int i = 0; i < apEvents.Num(); ++i )
	{
		const sjFluidApertureEvent_t& ev = apEvents[i];
		const bool wokeTile = SJ_WakeBoundsTiles( sim, ev.worldBounds );
		const bool hasRelease = ( ev.fluidElement >= 0 && ev.fluidElement < SJ_NUM_LIQUID_ELEMS && ev.releasedVolumeQ > 0 );
		if( wokeTile || hasRelease )
		{
			anyApertureAffectedFluid = true;
			sim->bodiesDirty = true;
			sim->statsDirty = true;
			sim->snapshotDirty = true;
			SJ_BumpSimChangeStamp( sim );
			SJ_BumpVisualStamp( sim );
		}
		if( hasRelease )
		{
			const sjFluidElement_t relElem = static_cast<sjFluidElement_t>( ev.fluidElement );
			const int64_t relQ = ev.releasedVolumeQ;
			const idVec3 injectVel = ev.breakNormal * 128.0f;
			const float hintZ = !ev.worldBounds.IsCleared() ? ev.worldBounds.GetCenter().z : ev.breakPoint.z;

			struct openCell_t { int cx; int cy; float z; };
			idList<openCell_t> targets;
			if( !ev.worldBounds.IsCleared() )
			{
				const int minCx = SJ_FloorCell( ev.worldBounds[0].x );
				const int maxCx = SJ_FloorCell( ev.worldBounds[1].x );
				const int minCy = SJ_FloorCell( ev.worldBounds[0].y );
				const int maxCy = SJ_FloorCell( ev.worldBounds[1].y );
				for( int cy = minCy; cy <= maxCy && targets.Num() < 64; ++cy )
				{
					for( int cx = minCx; cx <= maxCx && targets.Num() < 64; ++cx )
					{
						sjFluidColumn_t* col = SJ_EnsureColumnSampled( sim, cx, cy, hintZ, true, true );
						if( col != NULL && col->numSpans > 0 && SJ_FindBestSpanForZ( col, hintZ ) >= 0 )
						{
							targets.Append( { cx, cy, hintZ } );
						}
					}
				}
			}
			if( targets.Num() == 0 )
			{
				const idVec3 centerPt = !ev.worldBounds.IsCleared() ? ev.worldBounds.GetCenter() : ev.breakPoint;
				const idVec3 candidates[10] =
				{
					ev.breakPoint,
					ev.breakPoint + ev.breakNormal * SJ_FLUID_CELL_SIZE,
					centerPt + ev.breakNormal * SJ_FLUID_CELL_SIZE,
					centerPt - ev.breakNormal * SJ_FLUID_CELL_SIZE,
					centerPt + idVec3( SJ_FLUID_CELL_SIZE, 0.0f, 0.0f ),
					centerPt - idVec3( SJ_FLUID_CELL_SIZE, 0.0f, 0.0f ),
					centerPt + idVec3( 0.0f, SJ_FLUID_CELL_SIZE, 0.0f ),
					centerPt - idVec3( 0.0f, SJ_FLUID_CELL_SIZE, 0.0f ),
					centerPt + idVec3( 0.0f, 0.0f, SJ_FLUID_CELL_SIZE ),
					centerPt
				};
				for( int k = 0; k < 10; ++k )
				{
					const int cx = SJ_FloorCell( candidates[k].x );
					const int cy = SJ_FloorCell( candidates[k].y );
					sjFluidColumn_t* col = SJ_EnsureColumnSampled( sim, cx, cy, candidates[k].z, true, true );
					if( col != NULL && col->numSpans > 0 )
					{
						targets.Append( { cx, cy, candidates[k].z } );
						break;
					}
				}
			}

			int64_t remainingQ = relQ;
			if( targets.Num() > 0 )
			{
				const int64_t shareQ = relQ / int64_t( targets.Num() );
				int64_t remMod = relQ % int64_t( targets.Num() );
				for( int t = 0; t < targets.Num() && remainingQ > 0; ++t )
				{
					const int64_t want = shareQ + ( remMod > 0 ? 1 : 0 );
					if( remMod > 0 ) remMod--;
					if( want <= 0 ) continue;
					const idVec3 pos( ( float( targets[t].cx ) + 0.5f ) * SJ_FLUID_CELL_SIZE,
									  ( float( targets[t].cy ) + 0.5f ) * SJ_FLUID_CELL_SIZE,
									  targets[t].z );
					remainingQ -= SJ_FluidInjectVolume( pos, relElem, want, injectVel );
				}
				// NB-27: If some cells were ceiling-full, retry across all targets[0..N-1] (each BFS-spills) before draining.
				for( int t = 0; t < targets.Num() && remainingQ > 0; ++t )
				{
					const idVec3 pos( ( float( targets[t].cx ) + 0.5f ) * SJ_FLUID_CELL_SIZE,
									  ( float( targets[t].cy ) + 0.5f ) * SJ_FLUID_CELL_SIZE,
									  targets[t].z );
					remainingQ -= SJ_FluidInjectVolume( pos, relElem, remainingQ, injectVel );
				}
			}
			if( remainingQ > 0 )
			{
				sim->stats.totalInjectedQ += remainingQ;
				sim->stats.totalDrainedQ += remainingQ;
			}
		}
	}

	// 2. Step ballistic fall streams
	const bool hadStreams = ( sim->streams.Num() > 0 );
	if( hadStreams )
	{
		SJ_StepBallisticStreams( sim, float( dtMs ) * 0.001f );
		sim->statsDirty = true;
		sim->snapshotDirty = true;
		SJ_BumpSimChangeStamp( sim );
		SJ_BumpVisualStamp( sim );
	}

	// 2b. Authoritative Archimedes solid-occupancy volume displacement & momentum wakes
	SJ_UpdateSolidOccupancy( sim, true, float( dtMs ) * 0.001f );

	// 3. Collect active (non-sleeping) tiles & enforce 64,000 cell budget + 2048u half-rate LOD
	std::vector<sjFluidActiveTileEntry_t>& activeList = sim->scratchActiveList;
	activeList.clear();
	if( activeList.capacity() < size_t( sim->tiles.Num() ) )
	{
		activeList.reserve( size_t( sim->tiles.Num() ) );
	}

	const float halfRateDistSq = SJ_FLUID_LOD_HALF_RATE_DIST * SJ_FLUID_LOD_HALF_RATE_DIST;
	for( int ti = 0; ti < sim->tiles.Num(); ++ti )
	{
		sjFluidTile_t* t = sim->tiles[ti];
		if( t->sleeping )
		{
			continue;
		}
		const float tcx = ( float( t->tileX ) + 0.5f ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
		const float tcy = ( float( t->tileY ) + 0.5f ) * float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
		const float dx = tcx - activeCenter.x;
		const float dy = tcy - activeCenter.y;
		const float dSq = dx * dx + dy * dy;

		if( dSq > halfRateDistSq )
		{
			t->lodAccumDtMs += dtMs;
			if( ( sim->tickCounter & 1 ) != 0 )
			{
				continue;
			}
		}

		int wetOrGasCols = 0;
		for( int c = 0; c < SJ_FLUID_TILE_COLS; ++c )
		{
			const sjFluidColumn_t& col = t->cols[c];
			for( int si = 0; si < col.numSpans; ++si )
			{
				if( col.spans[si].TotalLiquidQ() > 0 || col.spans[si].burning || col.spans[si].HasAnyGas() )
				{
					wetOrGasCols++;
					break;
				}
			}
		}

		sjFluidActiveTileEntry_t entry;
		entry.tile = t;
		entry.distSq = dSq;
		entry.cellCount = wetOrGasCols;
		if( dSq > halfRateDistSq )
		{
			entry.effDtMs = Max( dtMs, t->lodAccumDtMs );
			t->lodAccumDtMs = 0;
		}
		else
		{
			entry.effDtMs = dtMs;
			t->lodAccumDtMs = 0;
		}
		activeList.push_back( entry );
	}

	// True 0 ms sleeping-lake fast path: zero cell scans and zero snapshot rebuilds when calm (FS2-17)
	const bool sleepTimerDue = ( sim->nextSleepExpiryMs >= 0 && sim->simTimeMs >= sim->nextSleepExpiryMs );
	if( sleepTimerDue )
	{
		sim->statsDirty = true;
		sim->snapshotDirty = true;
	}
	if( !anyApertureAffectedFluid && sim->streams.Num() == 0 && activeList.empty() &&
		!sim->bodiesDirty && !sim->bodyVolumesDirty && !sim->statsDirty && !sim->snapshotDirty )
	{
		sim->lastSteppedActiveCells = 0;
		sim->hasSteppedTick = true;
		sim->stats.lastStepTimeUs = float( Sys_Microseconds() - startUs );
		return;
	}

	if( activeList.empty() )
	{
		sim->lastSteppedActiveCells = 0;
		sim->hasSteppedTick = true;
		SJ_EnsureBodiesAndStatsCurrent( sim );
		// Reclaim completely dry, scorch/wet-expired sleeping tiles (> 5s empty)
		bool reclaimedAny = false;
		for( int ti = sim->tiles.Num() - 1; ti >= 0; --ti )
		{
			sjFluidTile_t* t = sim->tiles[ti];
			if( t->sleeping && t->cachedStatsValid && t->cachedEmptySinceMs >= 0 &&
				( sim->simTimeMs - t->cachedEmptySinceMs ) > 5000 )
			{
				delete t;
				sim->tiles.RemoveIndexFast( ti );
				reclaimedAny = true;
			}
		}
		if( reclaimedAny )
		{
			SJ_BuildTileHashTable( sim->tiles, sim->tileHashSlots, sim->tileHashMask );
			SJ_InvalidateDamSpatialIndex( sim );
			SJ_UpdateSimStats( sim );
			sim->snapshotDirty = true;
			SJ_BumpSimChangeStamp( sim );
		}
		if( sim->snapshotDirty )
		{
			SJ_PublishSnapshot( sim );
		}
		sim->stats.lastStepTimeUs = float( Sys_Microseconds() - startUs );
		return;
	}

	// Sort closest tiles first (strict weak ordering; deterministic tie-breaker on tileY, tileX)
	std::sort( activeList.begin(), activeList.end(), []( const sjFluidActiveTileEntry_t& a, const sjFluidActiveTileEntry_t& b )
	{
		if( a.distSq != b.distSq )
		{
			return a.distSq < b.distSq;
		}
		if( a.tile->tileY != b.tile->tileY )
		{
			return a.tile->tileY < b.tile->tileY;
		}
		return a.tile->tileX < b.tile->tileX;
	} );

	// Enforce maxActiveCells (64,000) budget
	const int budget = ( sim->mapConfig.maxActiveCells > 0 ) ? sim->mapConfig.maxActiveCells : SJ_FLUID_MAX_ACTIVE_CELLS;
	int usedCells = 0;
	int stepTileCount = 0;
	for( size_t i = 0; i < activeList.size(); ++i )
	{
		const int cCount = Max( 1, activeList[i].cellCount );
		if( stepTileCount > 0 && usedCells + cCount > budget )
		{
			break;
		}
		usedCells += cCount;
		stepTileCount++;
	}
	sim->lastSteppedActiveCells = usedCells;
	sim->hasSteppedTick = true;

	std::vector<sjFluidFluxTransfer_t>& fluxList = sim->scratchFluxList;
	std::vector<sjFluidGasTransfer_t>& gasList = sim->scratchGasList;
	fluxList.clear();
	gasList.clear();
	if( fluxList.capacity() < 1024 ) fluxList.reserve( 1024 );
	if( gasList.capacity() < 512 ) gasList.reserve( 512 );

	static const int kDx[4] = { 1, -1, 0, 0 };
	static const int kDy[4] = { 0, 0, 1, -1 };
	static const int kDiagDx[8] = { 1, -1, 0, 0, 1, -1, 1, -1 };
	static const int kDiagDy[8] = { 0, 0, 1, -1, 1, 1, -1, -1 };
	const sjFluidElement_t* orderTop = SJ_FluidGetDensityOrderTopToBottom();
	const int reach = ( sim->mapConfig.bloodWaterReach > 0 ) ? sim->mapConfig.bloodWaterReach : SJ_FluidGetReactionConfig().bloodWaterReach;
	const float lavaYieldU = SJ_FluidGetElementSpec( SJ_ELEM_LAVA ).yieldDepthU;

	// Track which tiles had activity/changes this tick (bit 1 = sim/sleep dirty, bit 2 = visual dirty)
	std::vector<uint8_t>& tileDirty = sim->scratchTileDirty;
	std::vector<float>& tileMaxGrad = sim->scratchTileMaxGrad;
	tileDirty.assign( size_t( stepTileCount ), 0 );
	tileMaxGrad.assign( size_t( stepTileCount ), 0.0f );

	SJ_EnsureTileDamSlices( sim );

	// R2-M1 / NP-4: Relax piezometric pressureHeadZ for ceiling-full confined spans; collect confined spans on sweep 0
	// and skip sweeps 1..3 completely if none exist, else relax sweeps 1..3 strictly over scratchConfinedSpans.
	std::vector<sjFluidConfinedSpanRef_t>& confinedSpans = sim->scratchConfinedSpans;
	confinedSpans.clear();
	for( int ai = 0; ai < stepTileCount; ++ai )
	{
		sjFluidTile_t* tile = activeList[ai].tile;
		sjFluidTile_t* adjTiles[4] = {
			SJ_FindTile( sim, tile->tileX + 1, tile->tileY ),
			SJ_FindTile( sim, tile->tileX - 1, tile->tileY ),
			SJ_FindTile( sim, tile->tileX, tile->tileY + 1 ),
			SJ_FindTile( sim, tile->tileX, tile->tileY - 1 )
		};
		for( int colIdx = 0; colIdx < SJ_FLUID_TILE_COLS; ++colIdx )
		{
			sjFluidColumn_t& col = tile->cols[colIdx];
			if( col.numSpans == 0 )
			{
				continue;
			}
			const int lx = colIdx & 15;
			const int ly = colIdx >> 4;
			const int cx = tile->tileX * SJ_FLUID_TILE_DIM + lx;
			const int cy = tile->tileY * SJ_FLUID_TILE_DIM + ly;
			for( int si = 0; si < col.numSpans; ++si )
			{
				sjFluidSpan_t& sp = col.spans[si];
				const int64_t maxQ = sp.MaxLiquidQ();
				if( maxQ <= 0 || sp.TotalLiquidQ() < maxQ )
				{
					sp.pressureHeadZ = sp.SurfaceZ();
					continue;
				}
				confinedSpans.push_back( { ai, colIdx, si } );
				float sumH = 0.0f;
				int cnt = 0;
				for( int d = 0; d < 4; ++d )
				{
					const int ncx = cx + kDx[d];
					const int ncy = cy + kDy[d];
					sjFluidTile_t* ntile = NULL;
					int ncolIdx = 0;
					if( d == 0 ) { if( lx < 15 ) { ntile = tile; ncolIdx = colIdx + 1; } else { ntile = adjTiles[0]; ncolIdx = ( ly << 4 ); } }
					else if( d == 1 ) { if( lx > 0 ) { ntile = tile; ncolIdx = colIdx - 1; } else { ntile = adjTiles[1]; ncolIdx = ( ly << 4 ) | 15; } }
					else if( d == 2 ) { if( ly < 15 ) { ntile = tile; ncolIdx = colIdx + 16; } else { ntile = adjTiles[2]; ncolIdx = lx; } }
					else { if( ly > 0 ) { ntile = tile; ncolIdx = colIdx - 16; } else { ntile = adjTiles[3]; ncolIdx = ( 15 << 4 ) | lx; } }
					if( ntile == NULL )
					{
						continue;
					}
					sjFluidColumn_t& ncol = ntile->cols[ncolIdx];
					if( !ncol.geometrySampled || ncol.numSpans == 0 )
					{
						continue;
					}
					const int nsi = SJ_FindMatchingNeighborSpan( &ncol, sp, false );
					if( nsi < 0 )
					{
						continue;
					}
					sjFluidSpan_t& nsp = ncol.spans[nsi];
					const float ovBot = Max( sp.CrustTopZ(), nsp.CrustTopZ() );
					const float ovTop = Min( sp.ceilingZ, nsp.ceilingZ );
					float dummySill = ovBot;
					if( SJ_EvaluateFaceObstruction( sim, cx, cy, ncx, ncy, ovBot, ovTop, dummySill, &sp, &nsp, d, tile ) )
					{
						continue;
					}
					sumH += nsp.EffectiveHeadZ();
					cnt++;
				}
				sp.pressureHeadZ = ( cnt > 0 ) ? Max( sp.SurfaceZ(), sumH / float( cnt ) ) : sp.SurfaceZ();
			}
		}
	}
	if( !confinedSpans.empty() )
	{
		for( int sweep = 1; sweep < 4; ++sweep )
		{
			for( size_t ci = 0; ci < confinedSpans.size(); ++ci )
			{
				const sjFluidConfinedSpanRef_t& ref = confinedSpans[ci];
				sjFluidTile_t* tile = activeList[ref.ai].tile;
				sjFluidSpan_t& sp = tile->cols[ref.colIdx].spans[ref.si];
				const int cx = tile->tileX * SJ_FLUID_TILE_DIM + ( ref.colIdx & 15 );
				const int cy = tile->tileY * SJ_FLUID_TILE_DIM + ( ref.colIdx >> 4 );
				float sumH = 0.0f;
				int cnt = 0;
				for( int d = 0; d < 4; ++d )
				{
					const int ncx = cx + kDx[d];
					const int ncy = cy + kDy[d];
					sjFluidColumn_t* ncol = SJ_GetExistingPopulatedColumn( sim, ncx, ncy );
					const int nsi = SJ_FindMatchingNeighborSpan( ncol, sp, false );
					if( nsi < 0 )
					{
						continue;
					}
					sjFluidSpan_t& nsp = ncol->spans[nsi];
					const float ovBot = Max( sp.CrustTopZ(), nsp.CrustTopZ() );
					const float ovTop = Min( sp.ceilingZ, nsp.ceilingZ );
					float dummySill = ovBot;
					if( SJ_EvaluateFaceObstruction( sim, cx, cy, ncx, ncy, ovBot, ovTop, dummySill, &sp, &nsp, d, tile ) )
					{
						continue;
					}
					sumH += nsp.EffectiveHeadZ();
					cnt++;
				}
				sp.pressureHeadZ = ( cnt > 0 ) ? Max( sp.SurfaceZ(), sumH / float( cnt ) ) : sp.SurfaceZ();
			}
		}
	}

	// 4. Pass 1: Snapshot prevSurfaceZ, compute outgoing liquid fluxes, gas fluxes, and reactions
	for( int ai = 0; ai < stepTileCount; ++ai )
	{
		sjFluidTile_t* tile = activeList[ai].tile;
		const int tileDtMs = activeList[ai].effDtMs;
		const float dtSec = float( tileDtMs ) * 0.001f;
		tile->lastStepTick = uint32_t( sim->tickCounter );
		SJ_AddTileSteppedBounds( sim, tile );

		// NP-1 / FS2-18: Cache 4 cardinal neighbor tile pointers once per active tile for O(1) face resolution.
		sjFluidTile_t* adjTiles[4] = {
			SJ_FindTile( sim, tile->tileX + 1, tile->tileY ),
			SJ_FindTile( sim, tile->tileX - 1, tile->tileY ),
			SJ_FindTile( sim, tile->tileX, tile->tileY + 1 ),
			SJ_FindTile( sim, tile->tileX, tile->tileY - 1 )
		};

		for( int colIdx = 0; colIdx < SJ_FLUID_TILE_COLS; ++colIdx )
		{
			sjFluidColumn_t& col = tile->cols[colIdx];
			if( col.numSpans == 0 )
			{
				continue;
			}
			const int lx = colIdx & 15;
			const int ly = colIdx >> 4;
			const int cx = tile->tileX * SJ_FLUID_TILE_DIM + lx;
			const int cy = tile->tileY * SJ_FLUID_TILE_DIM + ly;

			for( int si = 0; si < col.numSpans; ++si )
			{
				sjFluidSpan_t& sp = col.spans[si];
				sp.prevSurfaceZ = sp.SurfaceZ();

				// 4a. Local reactions (oil fire, douse, lava+water, same-span blood+water)
				sjFluidReactionSpan_t srcRx = SJ_MakeReactionSpan( sp, cx, cy );
				int64_t reactedQ = 0;
				bool notifyScorch = false;
				bool triggerScaldSpread = false;
				uint8_t prevLocalMask = 0u;
				for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
				{
					if( sp.liquidQ[e] > 0 ) prevLocalMask |= uint8_t( 1u << e );
				}
				if( SJ_FluidStepSpanLocalReactions( srcRx, tileDtMs, sim->simTimeMs, sim->tickCounter, reach, reactedQ, notifyScorch, triggerScaldSpread ) )
				{
					sim->stats.totalReactedQ += reactedQ;
					tileDirty[ai] |= 3u;
					SJ_BumpCellAndBorderVisualStamps( sim, cx, cy );
					uint8_t newLocalMask = 0u;
					for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
					{
						if( sp.liquidQ[e] > 0 ) newLocalMask |= uint8_t( 1u << e );
					}
					if( newLocalMask != prevLocalMask )
					{
						sim->bodiesDirty = true;
						if( sp.liquidQ[SJ_ELEM_BLOOD] == 0 )
						{
							sp.bloodSourceDist = 255;
						}
					}
					if( notifyScorch && !sim->useSyntheticGeom )
					{
						SJ_FluidNotifyWorldScorchOrWet( srcRx.worldCenter, idVec3( 0.0f, 0.0f, 1.0f ), SJ_FLUID_CELL_SIZE, true, 1.0f );
					}
					if( triggerScaldSpread )
					{
						for( int d = 0; d < 8; ++d )
						{
							const int ncx = cx + kDiagDx[d];
							const int ncy = cy + kDiagDy[d];
							sjFluidColumn_t* ncol = SJ_GetExistingPopulatedColumn( sim, ncx, ncy );
							const int nsi = SJ_FindMatchingNeighborSpan( ncol, sp, false );
							if( nsi >= 0 )
							{
								sjFluidSpan_t& nsp = ncol->spans[nsi];
								const float ovBot = Max( sp.CrustTopZ(), nsp.CrustTopZ() );
								const float ovTop = Min( sp.ceilingZ, nsp.ceilingZ );
								if( d < 4 )
								{
									float dummySill = ovBot;
									if( SJ_EvaluateFaceObstruction( sim, cx, cy, ncx, ncy, ovBot, ovTop, dummySill, &sp, &nsp, d, tile ) )
									{
										continue;
									}
								}
								else if( SJ_IsDiagonalLPathBlocked( sim, cx, cy, &sp, ncx, ncy, &nsp, ovBot, ovTop ) )
								{
									continue;
								}
								nsp.scaldingSteam = true;
								nsp.scaldDps = Max( nsp.scaldDps, sp.scaldDps );
								nsp.scaldExpireMs = Max( nsp.scaldExpireMs, sp.scaldExpireMs );
								// NB-27: Wake neighbor tile & bump visualStamp so cross-tile scald renders and expires.
								int ntx, nty, nci;
								SJ_CellToTileLocal( ncx, ncy, ntx, nty, nci );
								SJ_WakeTileAndNeighbors( sim, ntx, nty );
								SJ_BumpCellAndBorderVisualStamps( sim, ncx, ncy );
							}
						}
					}
				}

				// 4b. Neighbor reactions (fire spread within 24u, blood+water reach-8, lava contact)
				if( sp.burning || sp.liquidQ[SJ_ELEM_LAVA] > 0 || sp.liquidQ[SJ_ELEM_BLOOD] > 0 )
				{
					for( int d = 0; d < 8; ++d )
					{
						const bool isCardinal = ( d < 4 );
						const int ncx = cx + kDiagDx[d];
						const int ncy = cy + kDiagDy[d];
						sjFluidColumn_t* ncol = SJ_GetExistingPopulatedColumn( sim, ncx, ncy );
						if( ncol == NULL && sp.burning )
						{
							if( !sim->useSyntheticGeom && collisionModelManager != NULL && collisionModelManager->IsMapLoaded() )
							{
								const float wx = ( float( ncx ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
								const float wy = ( float( ncy ) + 0.5f ) * SJ_FLUID_CELL_SIZE;
								const float probeTop = sp.floorZ + 24.0f;
								const float probeBot = sp.floorZ - 24.0f;
								idClipModel* staticCMs[16];
								const int numStaticCMs = SJ_GatherStaticEntityClipModels( sim, idBounds( idVec3( wx - 1.0f, wy - 1.0f, probeBot ), idVec3( wx + 1.0f, wy + 1.0f, probeTop ) ), staticCMs, 16 );
								trace_t trFuel;
								SJ_TraceWorldAndStaticEnts( idVec3( wx, wy, probeTop ), idVec3( wx, wy, probeBot ), NULL, staticCMs, numStaticCMs, trFuel );
								if( trFuel.fraction > 0.0f && trFuel.fraction < 1.0f &&
									trFuel.c.material != NULL && trFuel.c.material->GetSurfaceFuelKind() != idMaterial::SURF_FUEL_NONE )
								{
									ncol = SJ_EnsureColumnSampled( sim, ncx, ncy, sp.floorZ + 4.0f, true, true );
								}
							}
							else if( sim->useSyntheticGeom && sp.surfaceFuelKind != 0u )
							{
								ncol = SJ_EnsureColumnSampled( sim, ncx, ncy, sp.floorZ + 4.0f, true, true );
							}
						}
						const int nsi = SJ_FindMatchingNeighborSpan( ncol, sp, false );
						if( nsi < 0 )
						{
							continue;
						}
						sjFluidSpan_t& nsp = ncol->spans[nsi];
						if( isCardinal )
						{
							const float ovBot = Max( sp.CrustTopZ(), nsp.CrustTopZ() );
							const float ovTop = Min( sp.ceilingZ, nsp.ceilingZ );
							float dummySill = ovBot;
							if( SJ_EvaluateFaceObstruction( sim, cx, cy, ncx, ncy, ovBot, ovTop, dummySill, &sp, &nsp, d, tile ) )
							{
								continue;
							}
						}
						else
						{
							const float ovBot = Max( sp.CrustTopZ(), nsp.CrustTopZ() );
							const float ovTop = Min( sp.ceilingZ, nsp.ceilingZ );
							if( SJ_IsDiagonalLPathBlocked( sim, cx, cy, &sp, ncx, ncy, &nsp, ovBot, ovTop ) )
							{
								continue;
							}
						}
						sjFluidReactionSpan_t dstRx = SJ_MakeReactionSpan( nsp, ncx, ncy );
						int64_t nReactQ = 0;
						uint8_t prevSrcMask = 0u, prevDstMask = 0u;
						for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
						{
							if( sp.liquidQ[e] > 0 ) prevSrcMask |= uint8_t( 1u << e );
							if( nsp.liquidQ[e] > 0 ) prevDstMask |= uint8_t( 1u << e );
						}
						if( SJ_FluidStepSpanNeighborReaction( srcRx, dstRx, tileDtMs, sim->simTimeMs, sim->tickCounter, reach,
								true, isCardinal, isCardinal, nReactQ ) )
						{
							sim->stats.totalReactedQ += nReactQ;
							uint8_t newSrcMask = 0u, newDstMask = 0u;
							for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
							{
								if( sp.liquidQ[e] > 0 ) newSrcMask |= uint8_t( 1u << e );
								if( nsp.liquidQ[e] > 0 ) newDstMask |= uint8_t( 1u << e );
							}
							if( newSrcMask != prevSrcMask || newDstMask != prevDstMask )
							{
								sim->bodiesDirty = true;
							}
							int ntx, nty, ncolIdx;
							SJ_CellToTileLocal( ncx, ncy, ntx, nty, ncolIdx );
							SJ_WakeTileAndNeighbors( sim, ntx, nty );
							SJ_BumpCellAndBorderVisualStamps( sim, ncx, ncy );
							tileDirty[ai] |= 3u;
						}
					}
				}

				// 4c. Ceiling Gas rise, upside-down hydrostatic spread, and thinning (FL7-C2)
				if( sp.HasAnyGas() )
				{
					for( int g = 0; g < SJ_NUM_GAS_ELEMS; ++g )
					{
						const sjFluidGasSpec_t& gspec = SJ_FluidGetGasSpec( static_cast<sjFluidGas_t>( g ) );
						if( sp.gasRisingU[g] > 0.0f )
						{
							sp.gasPlumeZ[g] = Min( sp.ceilingZ, sp.gasPlumeZ[g] + gspec.riseSpeedU * dtSec );
							if( sp.gasPlumeZ[g] >= sp.ceilingZ - 0.5f )
							{
								sp.gasCeilingU[g] = Min( sp.ceilingZ - sp.floorZ, sp.gasCeilingU[g] + sp.gasRisingU[g] );
								sp.gasRisingU[g] = 0.0f;
							}
							tileDirty[ai] |= 3u;
							tile->visualStamp++;
						}
						if( sp.gasCeilingU[g] > 0.005f )
						{
							const float srcBot = sp.ceilingZ - sp.gasCeilingU[g];
							float outU[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
							float totalOutU = 0.0f;
							sjFluidSpan_t* dstSpans[4] = { NULL, NULL, NULL, NULL };
							int dstTx[4]{}, dstTy[4]{};

							for( int d = 0; d < 4; ++d )
							{
								const int ncx = cx + kDx[d];
								const int ncy = cy + kDy[d];
								sjFluidTile_t* ntile = NULL;
								int ncolIdx = 0;
								int ntx = tile->tileX;
								int nty = tile->tileY;
								if( d == 0 ) { if( lx < 15 ) { ntile = tile; ncolIdx = colIdx + 1; } else { ntile = adjTiles[0]; ncolIdx = ( ly << 4 ); ntx = tile->tileX + 1; } }
								else if( d == 1 ) { if( lx > 0 ) { ntile = tile; ncolIdx = colIdx - 1; } else { ntile = adjTiles[1]; ncolIdx = ( ly << 4 ) | 15; ntx = tile->tileX - 1; } }
								else if( d == 2 ) { if( ly < 15 ) { ntile = tile; ncolIdx = colIdx + 16; } else { ntile = adjTiles[2]; ncolIdx = lx; nty = tile->tileY + 1; } }
								else { if( ly > 0 ) { ntile = tile; ncolIdx = colIdx - 16; } else { ntile = adjTiles[3]; ncolIdx = ( 15 << 4 ) | lx; nty = tile->tileY - 1; } }

								if( ntile == NULL )
								{
									const float preGasBot = Max( sp.CrustTopZ(), sp.ceilingZ - 16.0f );
									float preGasSill = preGasBot;
									if( SJ_EvaluateFaceObstruction( sim, cx, cy, ncx, ncy, preGasBot, sp.ceilingZ, preGasSill, &sp, NULL, d, tile ) )
									{
										continue;
									}
									ntile = SJ_GetOrCreateTile( sim, ntx, nty );
									adjTiles[d] = ntile;
									if( sim->dynamicDams.Num() > 0 )
									{
										SJ_EnsureTileDamSlices( sim );
									}
								}
								sjFluidColumn_t& ncol = ntile->cols[ncolIdx];
								if( !ncol.geometrySampled )
								{
									if( sim->useSyntheticGeom )
									{
										SJ_SampleSyntheticColumn( sim, ncx, ncy, ncol );
									}
									else
									{
										SJ_SampleWorldCMColumn( ncol, ncx, ncy, sp.ceilingZ - 4.0f, true );
									}
								}
								const int nsi = SJ_FindMatchingNeighborSpan( &ncol, sp, false );
								if( nsi < 0 )
								{
									continue;
								}
								sjFluidSpan_t& nsp = ncol.spans[nsi];
								const float ovBot = Max( sp.floorZ, nsp.floorZ );
								const float ovTop = Min( sp.ceilingZ, nsp.ceilingZ );
								if( ovTop <= ovBot + 2.0f || srcBot >= nsp.ceilingZ )
								{
									continue;
								}
								const float gasSlabBot = Max( ovBot, ovTop - 16.0f );
								float gasSill = gasSlabBot;
								if( SJ_EvaluateFaceObstruction( sim, cx, cy, ncx, ncy, gasSlabBot, ovTop, gasSill, &sp, &nsp, d, tile ) )
								{
									continue;
								}
								const float dstBot = nsp.ceilingZ - nsp.gasCeilingU[g];
								const float dZ = dstBot - srcBot;
								if( dZ > 0.02f )
								{
									const float flux = Min( 0.22f * dZ, gspec.spreadSpeedU * dtSec );
									outU[d] = flux;
									totalOutU += flux;
									dstSpans[d] = &nsp;
									dstTx[d] = ntx;
									dstTy[d] = nty;
								}
							}
							if( totalOutU > 0.0f )
							{
								const float scale = ( totalOutU > sp.gasCeilingU[g] ) ? ( sp.gasCeilingU[g] / totalOutU ) : 1.0f;
								for( int d = 0; d < 4; ++d )
								{
									if( dstSpans[d] != NULL && outU[d] > 0.0f )
									{
										sjFluidGasTransfer_t gt;
										gt.src = &sp;
										gt.dst = dstSpans[d];
										gt.dstTileX = dstTx[d];
										gt.dstTileY = dstTy[d];
										gt.u[g] = outU[d] * scale;
										gasList.push_back( gt );
									}
								}
								tileDirty[ai] |= 3u;
							}
							// Thinning
							const float thin = gspec.thinRateU * dtSec;
							sp.gasCeilingU[g] = Max( 0.0f, sp.gasCeilingU[g] - thin );
							if( sp.gasCeilingU[g] < 0.005f )
							{
								sp.gasCeilingU[g] = 0.0f;
							}
							else
							{
								tileDirty[ai] |= 3u;
							}
							tile->visualStamp++;
						}
						else
						{
							sp.gasCeilingU[g] = 0.0f;
						}
					}
				}

				// 4d. Hydrostatic pipe flux & weir fall stream launch
				const int64_t totalQ = sp.TotalLiquidQ();
				const float prevVx = sp.velX;
				const float prevVy = sp.velY;
				const float velDamp = expf( -3.5f * dtSec );
				sp.velX *= velDamp;
				sp.velY *= velDamp;
				if( fabsf( sp.velX ) < 1.0f ) sp.velX = 0.0f;
				if( fabsf( sp.velY ) < 1.0f ) sp.velY = 0.0f;
				// NP-5: Pure horizontal velocity decay updates snapshot without bumping visualStamp (no mesh rebuild storm).
				if( sp.velX != prevVx || sp.velY != prevVy )
				{
					tile->cachedSnapValid = false;
					tileDirty[ai] |= 1u;
				}
				if( totalQ <= 0 )
				{
					continue;
				}

				const float srcCrust = sp.CrustTopZ();
				const float srcSurf = sp.SurfaceZ();
				const float srcHead = sp.EffectiveHeadZ();
				const float srcDepth = srcSurf - srcCrust;

				// Bingham yield early-out: settled pure lava <= yieldDepthU never flows or allocates dry neighbors
				if( sp.liquidQ[SJ_ELEM_LAVA] == totalQ && lavaYieldU > 0.0f && srcDepth <= lavaYieldU && srcHead <= srcSurf + 0.01f )
				{
					continue;
				}

				// Compute per-face outgoing integer Q per element
				struct dirReq_t
				{
					sjFluidSpan_t*	dst			= NULL;
					int				dstCx		= 0;
					int				dstCy		= 0;
					int				dstTx		= 0;
					int				dstTy		= 0;
					bool			isWeir		= false;
					float			dH			= 0.0f;
					float			sillTopZ	= 0.0f;
					float			ovCeilZ		= 0.0f;
					int64_t			reqQ[SJ_NUM_LIQUID_ELEMS]{};
				};
				dirReq_t reqs[4];
				int64_t totalReqByElem[SJ_NUM_LIQUID_ELEMS]{};
				bool anyFaceReq = false;

				for( int d = 0; d < 4; ++d )
				{
					const int ncx = cx + kDx[d];
					const int ncy = cy + kDy[d];
					sjFluidTile_t* ntile = NULL;
					int ncolIdx = 0;
					int ntx = tile->tileX;
					int nty = tile->tileY;
					if( d == 0 ) { if( lx < 15 ) { ntile = tile; ncolIdx = colIdx + 1; } else { ntile = adjTiles[0]; ncolIdx = ( ly << 4 ); ntx = tile->tileX + 1; } }
					else if( d == 1 ) { if( lx > 0 ) { ntile = tile; ncolIdx = colIdx - 1; } else { ntile = adjTiles[1]; ncolIdx = ( ly << 4 ) | 15; ntx = tile->tileX - 1; } }
					else if( d == 2 ) { if( ly < 15 ) { ntile = tile; ncolIdx = colIdx + 16; } else { ntile = adjTiles[2]; ncolIdx = lx; nty = tile->tileY + 1; } }
					else { if( ly > 0 ) { ntile = tile; ncolIdx = colIdx - 16; } else { ntile = adjTiles[3]; ncolIdx = ( 15 << 4 ) | lx; nty = tile->tileY - 1; } }

					if( ntile == NULL )
					{
						// Only run dst==NULL pre-check when crossing into an unallocated neighbor tile
						const float preWettedTop = Min( sp.ceilingZ, srcHead );
						float preSill = srcCrust;
						if( SJ_EvaluateFaceObstruction( sim, cx, cy, ncx, ncy, srcCrust, preWettedTop, preSill, &sp, NULL, d, tile, true ) )
						{
							continue;
						}
						ntile = SJ_GetOrCreateTile( sim, ntx, nty );
						adjTiles[d] = ntile;
						if( sim->dynamicDams.Num() > 0 )
						{
							SJ_EnsureTileDamSlices( sim );
						}
					}
					sjFluidColumn_t& ncol = ntile->cols[ncolIdx];
					if( !ncol.geometrySampled )
					{
						if( sim->useSyntheticGeom )
						{
							SJ_SampleSyntheticColumn( sim, ncx, ncy, ncol );
						}
						else
						{
							SJ_SampleWorldCMColumn( ncol, ncx, ncy, srcCrust + 2.0f, true );
						}
					}
					const int nsi = SJ_FindMatchingNeighborSpan( &ncol, sp, true );
					if( nsi < 0 )
					{
						sp.lastBlockedFaceMask |= static_cast<uint8_t>( 1u << d );
						continue;
					}
					sjFluidSpan_t& nsp = ncol.spans[nsi];
					const float dstCrust = nsp.CrustTopZ();
					const float dstSurf = nsp.SurfaceZ();
					const float dstHead = nsp.EffectiveHeadZ();
					const float ovBot = Max( srcCrust, dstCrust );
					const float ovCeil = Min( sp.ceilingZ, nsp.ceilingZ );
					const float wettedTop = Min( ovCeil, Max( srcHead, dstHead ) );
					float sillTopZ = ovBot;
					if( SJ_EvaluateFaceObstruction( sim, cx, cy, ncx, ncy, ovBot, wettedTop, sillTopZ, &sp, &nsp, d, tile, true ) )
					{
						continue;
					}
					const float effDstCrust = Max( dstCrust, sillTopZ );
					const float effDstHead = Max( dstHead, sillTopZ );
					const float dH = srcHead - effDstHead;
					const float minOpenFrac = Min( sp.surfaceOpenFrac, nsp.surfaceOpenFrac );
					const float minDh = ( minOpenFrac < 0.999f )
						? Max( 0.002f, ( 1.5f / float( SJ_FLUID_Q_PER_CELL_UNIT ) ) / Max( 0.10f, minOpenFrac ) )
						: 0.001f;
					if( dH <= minDh )
					{
						continue;
					}
					// If neighbor floor/sill is higher than our head, cannot flow
					if( effDstCrust >= srcHead - 0.001f )
					{
						continue;
					}

					tileMaxGrad[ai] = Max( tileMaxGrad[ai], dH );

					const bool isWeir = ( Max( srcCrust, sillTopZ ) - dstSurf ) > SJ_FLUID_WEIR_DROP_MIN_U;

					reqs[d].dst = &nsp;
					reqs[d].dstCx = ncx;
					reqs[d].dstCy = ncy;
					reqs[d].dstTx = ntx;
					reqs[d].dstTy = nty;
					reqs[d].isWeir = isWeir;
					reqs[d].dH = dH;
					reqs[d].sillTopZ = sillTopZ;
					reqs[d].ovCeilZ = ovCeil;

					// FS2-1 / NB-16: Prevent dam siphoning by bounding weir head to liquid strictly above crestZ.
					const float crestZ = Max( srcCrust, sillTopZ );
					const float overSillHead = Max( 0.0f, Min( srcHead, ovCeil ) - crestZ );
					float availHead = isWeir ? overSillHead : Min( dH, srcHead - Max( srcCrust, effDstCrust ) );
					for( int oi = 0; oi < SJ_NUM_LIQUID_ELEMS && availHead > 0.0f; ++oi )
					{
						const sjFluidElement_t e = orderTop[oi];
						const int64_t elemQ = sp.liquidQ[e];
						if( elemQ <= 0 )
						{
							continue;
						}
						const sjFluidElementSpec_t& spec = SJ_FluidGetElementSpec( e );
						const float elemDepth = float( elemQ ) * ( 1.0f / float( SJ_FLUID_Q_PER_CELL_UNIT ) );
						// Bingham yield check (lava yieldDepthU = 2.0u)
						if( spec.yieldDepthU > 0.0f && elemDepth <= spec.yieldDepthU && dH <= spec.yieldDepthU )
						{
							continue;
						}

						const float layerCapU = Min( elemDepth, availHead );
						const float openScale = isWeir ? sp.surfaceOpenFrac : Min( sp.surfaceOpenFrac, nsp.surfaceOpenFrac );
						float fluxU = ( SJ_FLUID_PIPE_CONDUCTANCE * dH * dtSec * openScale ) / Max( 1.0f, spec.viscosity );
						if( isWeir )
						{
							fluxU = Max( fluxU, Min( layerCapU * 0.24f, 6.0f * dtSec ) );
						}
						const float cflCapU = isWeir ? ( 0.24f * layerCapU ) : Min( 0.24f * layerCapU, 0.22f * dH * openScale );
						const float maxStepU = Min( cflCapU, ( SJ_FLUID_FACE_SPEED_CAP * dtSec / SJ_FLUID_CELL_SIZE ) * Max( 1.0f, layerCapU ) );
						fluxU = Min( fluxU, maxStepU );

						int64_t wantQ = int64_t( fluxU * float( SJ_FLUID_Q_PER_CELL_UNIT ) );
						if( wantQ == 0 && dH > SJ_FLUID_CALM_GRADIENT_U && spec.yieldDepthU <= 0.0f && elemQ > 0 )
						{
							// Small integer trickle for low-depth leveling
							wantQ = 1;
						}
						wantQ = Min( wantQ, elemQ );
						if( wantQ > 0 )
						{
							reqs[d].reqQ[e] = wantQ;
							totalReqByElem[e] += wantQ;
							anyFaceReq = true;
							availHead -= fluxU;
						}
					}
				}

				if( anyFaceReq )
				{
					// Normalize outgoing per element so totalReqByElem[e] NEVER exceeds sp.liquidQ[e]
					for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
					{
						if( totalReqByElem[e] > sp.liquidQ[e] && totalReqByElem[e] > 0 )
						{
							const int64_t capQ = sp.liquidQ[e];
							const int64_t sumR = totalReqByElem[e];
							int64_t assigned = 0;
							for( int d = 0; d < 4; ++d )
							{
								if( reqs[d].reqQ[e] > 0 )
								{
									const int64_t scaled = ( reqs[d].reqQ[e] * capQ ) / sumR;
									reqs[d].reqQ[e] = scaled;
									assigned += scaled;
								}
							}
							// Distribute any remaining integer 1 Q cleanly if needed
							int64_t rem = capQ - assigned;
							for( int d = 0; d < 4 && rem > 0; ++d )
							{
								if( reqs[d].reqQ[e] > 0 )
								{
									reqs[d].reqQ[e] += 1;
									rem -= 1;
								}
							}
						}
					}

					for( int d = 0; d < 4; ++d )
					{
						if( reqs[d].dst == NULL )
						{
							continue;
						}
						int64_t dirSum = 0;
						for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
						{
							dirSum += reqs[d].reqQ[e];
						}
						if( dirSum <= 0 )
						{
							continue;
						}
						sjFluidFluxTransfer_t ft;
						ft.src = &sp;
						ft.dst = reqs[d].dst;
						ft.srcCx = cx;
						ft.srcCy = cy;
						ft.srcSpanIdx = si;
						ft.dstCx = reqs[d].dstCx;
						ft.dstCy = reqs[d].dstCy;
						ft.dstTileX = reqs[d].dstTx;
						ft.dstTileY = reqs[d].dstTy;
						ft.dir = d;
						ft.srcBloodDist = sp.bloodSourceDist;
						ft.dtSec = dtSec;
						ft.isWeir = reqs[d].isWeir;
						for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
						{
							ft.q[e] = reqs[d].reqQ[e];
						}
						if( reqs[d].isWeir )
						{
							// FS2-1 / NB-16: Launch nudged into destination cell, above crestZ and below ovCeilZ.
							const float crestZ = Max( srcCrust, reqs[d].sillTopZ );
							const float topZ = Min( reqs[d].ovCeilZ, srcHead );
							const float overHead = Max( 0.0f, topZ - crestZ );
							const float lipX = ( float( cx ) + 0.5f + 0.5f * float( kDx[d] ) ) * SJ_FLUID_CELL_SIZE + 0.05f * float( kDx[d] );
							const float lipY = ( float( cy ) + 0.5f + 0.5f * float( kDy[d] ) ) * SJ_FLUID_CELL_SIZE + 0.05f * float( kDy[d] );
							const float lipZ = Min( reqs[d].ovCeilZ - 0.25f, Max( crestZ + 0.5f * overHead, crestZ + 0.35f ) );
							const float vOut = idMath::ClampFloat( 96.0f, SJ_FLUID_FACE_SPEED_CAP,
								idMath::Sqrt( 2.0f * SJ_FLUID_GRAVITY_U * Max( 1.0f, overHead ) ) * 0.25f + 96.0f );
							ft.weirPos.Set( lipX, lipY, lipZ );
							ft.weirVel.Set( float( kDx[d] ) * vOut, float( kDy[d] ) * vOut, 0.0f );
						}
						fluxList.push_back( ft );
					}
					tileDirty[ai] |= 3u;
				}
			}
		}
	}

	// 5. Pass 2: Apply exact integer liquid fluxes & gas transfers
	// Keep track of netInflowQ per span via wet/fluxed cells so film drying only dries isolated zero-inflow films
	std::vector<sjFluidSpan_t*>& inflowSpans = sim->scratchInflowSpans;
	inflowSpans.clear();
	if( inflowSpans.capacity() < fluxList.size() )
	{
		inflowSpans.reserve( fluxList.size() );
	}

	// Pass 2a: Deduct all outgoing quantities from source spans first so confined pipe cells make room for inflow.
	// NB-15: srcBloodDist was snapshotted on ft before Pass 2a resets emptied sources.
	for( size_t fi = 0; fi < fluxList.size(); ++fi )
	{
		sjFluidFluxTransfer_t& ft = fluxList[fi];
		for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
		{
			const int64_t q = Min( ft.q[e], ft.src->liquidQ[e] );
			ft.q[e] = q;
			if( q > 0 )
			{
				ft.src->liquidQ[e] -= q;
				if( ft.src->liquidQ[e] == 0 )
				{
					sim->bodiesDirty = true;
					if( e == SJ_ELEM_BLOOD )
					{
						ft.src->bloodSourceDist = 255;
					}
				}
			}
		}
	}

	auto refundCappedToSrc = [&]( const sjFluidFluxTransfer_t& ft, int e, int64_t refundQ )
	{
		if( refundQ <= 0 )
		{
			return;
		}
		// NB-5: Never push ft.src above MaxLiquidQ(); spill any overflow via SJ_DepositLiquidWithCap.
		const int64_t directQ = Min( refundQ, ft.src->RemainingCapQ() );
		if( directQ > 0 )
		{
			const bool srcWasEmpty = ( ft.src->liquidQ[e] == 0 );
			ft.src->liquidQ[e] += directQ;
			if( srcWasEmpty )
			{
				sim->bodiesDirty = true;
			}
			// NB-15: Restore blood reach provenance on refund.
			if( e == SJ_ELEM_BLOOD )
			{
				ft.src->bloodSourceDist = uint8_t( Min( int( ft.src->bloodSourceDist ), int( ft.srcBloodDist ) ) );
			}
		}
		const int64_t overflowQ = refundQ - directQ;
		if( overflowQ > 0 )
		{
			const int64_t spilledQ = SJ_DepositLiquidWithCap(
				sim, ft.srcCx, ft.srcCy, ft.srcSpanIdx,
				static_cast<sjFluidElement_t>( e ), overflowQ,
				ft.src->bodyId[e], ft.src->bodyGen[e], vec2_zero, false,
				0, 0, -1, ft.srcBloodDist );
			int64_t stillRemQ = overflowQ - spilledQ;
			if( stillRemQ > 0 )
			{
				// Confined/ceiling-squeezed zero-drift invariant: never discard existing source liquid
				// simply because transient solidDisplacedQ reduced MaxLiquidQ() below RawMaxLiquidQ().
				const int64_t rawRoomQ = Max<int64_t>( 0, ft.src->RawMaxLiquidQ() - ft.src->TotalLiquidQ() );
				const int64_t retainQ = Min( stillRemQ, rawRoomQ );
				if( retainQ > 0 )
				{
					const bool srcWasEmpty = ( ft.src->liquidQ[e] == 0 );
					ft.src->liquidQ[e] += retainQ;
					if( srcWasEmpty )
					{
						sim->bodiesDirty = true;
					}
					if( e == SJ_ELEM_BLOOD )
					{
						ft.src->bloodSourceDist = uint8_t( Min( int( ft.src->bloodSourceDist ), int( ft.srcBloodDist ) ) );
					}
					stillRemQ -= retainQ;
				}
			}
			// If a neighboring confined span had its MaxLiquidQ() reduced by solidDisplacedQ and donated
			// Pass-2a volume into ft.src before its own outgoing flux was rejected, restore into connected
			// spans up to RawMaxLiquidQ() so sealed confined squeezes preserve 100% zero ledger loss.
			if( stillRemQ > 0 )
			{
				sjFluidColumn_t* startCol = SJ_GetExistingPopulatedColumn( sim, ft.srcCx, ft.srcCy );
				if( startCol != NULL && ft.srcSpanIdx >= 0 && ft.srcSpanIdx < startCol->numSpans )
				{
					struct rawBfsCell_t { int cx; int cy; int si; };
					idStaticList<rawBfsCell_t, 64> rawQueue;
					rawQueue.Append( { ft.srcCx, ft.srcCy, ft.srcSpanIdx } );
					for( int qi = 0; qi < rawQueue.Num() && stillRemQ > 0; ++qi )
					{
						const rawBfsCell_t cur = rawQueue[qi];
						sjFluidColumn_t* curCol = SJ_GetExistingPopulatedColumn( sim, cur.cx, cur.cy );
						if( curCol == NULL || cur.si >= curCol->numSpans )
						{
							continue;
						}
						sjFluidSpan_t& curSp = curCol->spans[cur.si];
						for( int d = 0; d < 4 && stillRemQ > 0; ++d )
						{
							const int nx = cur.cx + kDx[d];
							const int ny = cur.cy + kDy[d];
							sjFluidColumn_t* ncol = SJ_GetExistingPopulatedColumn( sim, nx, ny );
							const int nsi = SJ_FindMatchingNeighborSpan( ncol, curSp, false );
							if( nsi < 0 )
							{
								continue;
							}
							sjFluidSpan_t& nsp = ncol->spans[nsi];
							const float ovBot = Max( curSp.floorZ, nsp.floorZ );
							const float ovTop = Min( curSp.ceilingZ, nsp.ceilingZ );
							float dummySill = ovBot;
							if( SJ_EvaluateFaceObstruction( sim, cur.cx, cur.cy, nx, ny, ovBot, ovTop, dummySill, &curSp, &nsp, d ) )
							{
								continue;
							}
							const int64_t nRawRoomQ = Max<int64_t>( 0, nsp.RawMaxLiquidQ() - nsp.TotalLiquidQ() );
							const int64_t nAcceptQ = Min( stillRemQ, nRawRoomQ );
							if( nAcceptQ > 0 )
							{
								const bool nWasEmpty = ( nsp.liquidQ[e] == 0 );
								nsp.liquidQ[e] += nAcceptQ;
								if( nWasEmpty )
								{
									sim->bodiesDirty = true;
									if( ft.src->bodyId[e] > 0u )
									{
										nsp.bodyId[e] = ft.src->bodyId[e];
										nsp.bodyGen[e] = ft.src->bodyGen[e];
									}
								}
								if( e == SJ_ELEM_BLOOD )
								{
									nsp.bloodSourceDist = uint8_t( Min( int( nsp.bloodSourceDist ), Min( 254, int( ft.srcBloodDist ) + 1 ) ) );
								}
								stillRemQ -= nAcceptQ;
							}
							bool seen = false;
							for( int k = 0; k < rawQueue.Num(); ++k )
							{
								if( rawQueue[k].cx == nx && rawQueue[k].cy == ny && rawQueue[k].si == nsi )
								{
									seen = true;
									break;
								}
							}
							if( !seen && rawQueue.Num() < rawQueue.Max() )
							{
								rawQueue.Append( { nx, ny, nsi } );
							}
						}
					}
				}
			}
			if( stillRemQ > 0 )
			{
				sim->stats.totalDrainedQ += stillRemQ;
			}
		}
	};

	// Pass 2b: Accept into destination spans up to MaxLiquidQ() (capped refund to src + overflow spill) or launch weir streams
	for( size_t fi = 0; fi < fluxList.size(); ++fi )
	{
		const sjFluidFluxTransfer_t& ft = fluxList[fi];
		const float fluxDtSec = Max( 1e-4f, ft.dtSec );
		int64_t movedSum = 0;
		for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
		{
			const int64_t q = ft.q[e];
			if( q <= 0 )
			{
				continue;
			}
			if( ft.isWeir )
			{
				if( SJ_SpawnOrMergeStream(
						sim,
						static_cast<sjFluidElement_t>( e ),
						q,
						ft.src->bodyId[e],
						ft.src->bodyGen[e],
						ft.weirPos,
						ft.weirVel ) )
				{
					movedSum += q;
				}
				else
				{
					// R2-m4 / NB-5 / NB-15: At 512-stream cap with no close match, retain volume capped in lip cell
					refundCappedToSrc( ft, e, q );
				}
			}
			else
			{
				const int64_t roomQ = ft.dst->RemainingCapQ();
				const int64_t acceptQ = Min( q, roomQ );
				const int64_t rejectQ = q - acceptQ;
				if( rejectQ > 0 )
				{
					refundCappedToSrc( ft, e, rejectQ );
				}
				if( acceptQ > 0 )
				{
					const bool dstWasEmpty = ( ft.dst->liquidQ[e] == 0 );
					ft.dst->liquidQ[e] += acceptQ;
					if( dstWasEmpty )
					{
						sim->bodiesDirty = true;
						if( ft.src->bodyId[e] > 0u )
						{
							ft.dst->bodyId[e] = ft.src->bodyId[e];
							ft.dst->bodyGen[e] = ft.src->bodyGen[e];
						}
					}
					if( e == SJ_ELEM_BLOOD )
					{
						ft.dst->bloodSourceDist = uint8_t( Min( int( ft.dst->bloodSourceDist ), Min( 254, int( ft.srcBloodDist ) + 1 ) ) );
					}
					movedSum += acceptQ;
				}
			}
		}
		if( movedSum > 0 )
		{
			const float faceVel = Min( SJ_FLUID_FACE_SPEED_CAP, ( float( movedSum ) / float( SJ_FLUID_Q_PER_CELL_UNIT ) ) * ( SJ_FLUID_CELL_SIZE / fluxDtSec ) * 0.5f );
			ft.src->velX = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP, ft.src->velX + float( kDx[ft.dir] ) * faceVel );
			ft.src->velY = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP, ft.src->velY + float( kDy[ft.dir] ) * faceVel );
			// R2-m9 / R2-m13: Wake sleeping upstream neighbor tiles on border gradient & bump border visualStamps
			{
				int stx, sty, scolIdx;
				SJ_CellToTileLocal( ft.srcCx, ft.srcCy, stx, sty, scolIdx );
				const int slx = scolIdx & 15;
				const int sly = scolIdx >> 4;
				if( slx == 0 || slx == 15 || sly == 0 || sly == 15 )
				{
					SJ_WakeTileAndNeighbors( sim, stx, sty );
				}
				SJ_BumpCellAndBorderVisualStamps( sim, ft.srcCx, ft.srcCy );
			}
			if( !ft.isWeir && ft.dst != NULL )
			{
				ft.dst->velX = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP, ft.dst->velX + float( kDx[ft.dir] ) * faceVel );
				ft.dst->velY = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP, ft.dst->velY + float( kDy[ft.dir] ) * faceVel );
				ft.dst->wetLastTimeMs = sim->simTimeMs;
				ft.dst->highWaterZ = Max( ft.dst->highWaterZ, ft.dst->SurfaceZ() );
				inflowSpans.push_back( ft.dst );
				SJ_WakeTileAndNeighbors( sim, ft.dstTileX, ft.dstTileY );
				SJ_BumpCellAndBorderVisualStamps( sim, ft.dstCx, ft.dstCy );
			}
		}
	}

	std::sort( inflowSpans.begin(), inflowSpans.end() );

	for( size_t gi = 0; gi < gasList.size(); ++gi )
	{
		const sjFluidGasTransfer_t& gt = gasList[gi];
		for( int g = 0; g < SJ_NUM_GAS_ELEMS; ++g )
		{
			const float u = Min( gt.u[g], gt.src->gasCeilingU[g] );
			if( u > 0.0f )
			{
				gt.src->gasCeilingU[g] -= u;
				gt.dst->gasCeilingU[g] = Min( gt.dst->ceilingZ - gt.dst->floorZ, gt.dst->gasCeilingU[g] + u );
			}
		}
		SJ_WakeTileAndNeighbors( sim, gt.dstTileX, gt.dstTileY );
		sjFluidTile_t* dtile = SJ_FindTile( sim, gt.dstTileX, gt.dstTileY );
		if( dtile != NULL )
		{
			dtile->visualStamp++;
		}
	}

	// Refresh transient solid displacement against post-flux liquidQ so Pass 3 highWaterZ,
	// connected-body meanSurfaceZ, and the published snapshot see mutually consistent heights.
	if( sim->displacers.Num() > 0 && ( !fluxList.empty() || hadStreams ) )
	{
		SJ_UpdateSolidOccupancy( sim, false, 0.0f, true );
	}

	// 6. Pass 3: Thin-film drying (FQ46: < 0.125u, non-lava, zero inflow, 8 Q/s) & Sleep evaluation
	bool anyOccupiedDried = false;
	for( int ai = 0; ai < stepTileCount; ++ai )
	{
		sjFluidTile_t* tile = activeList[ai].tile;
		const int tileDtMs = activeList[ai].effDtMs;
		bool anyLiquidOrActive = false;

		for( int colIdx = 0; colIdx < SJ_FLUID_TILE_COLS; ++colIdx )
		{
			sjFluidColumn_t& col = tile->cols[colIdx];
			for( int si = 0; si < col.numSpans; ++si )
			{
				sjFluidSpan_t& sp = col.spans[si];
				const int64_t tot = sp.TotalLiquidQ();

				if( sim->mapConfig.enableFilmDrying && tot > 0 && tot < 512 && sp.liquidQ[SJ_ELEM_LAVA] == 0 )
				{
					const bool hasInflow = std::binary_search( inflowSpans.begin(), inflowSpans.end(), &sp );
					if( !hasInflow && !sp.burning )
					{
						sp.drySubQ += 8 * tileDtMs;
						int64_t dryQ = int64_t( sp.drySubQ / 1000 );
						sp.drySubQ %= 1000;
						if( dryQ > 0 )
						{
							dryQ = Min( dryQ, tot );
							int64_t rem = dryQ;
							for( int oi = 0; oi < SJ_NUM_LIQUID_ELEMS && rem > 0; ++oi )
							{
								const sjFluidElement_t e = orderTop[oi];
								if( e == SJ_ELEM_LAVA || sp.liquidQ[e] <= 0 )
								{
									continue;
								}
								const int64_t take = Min( rem, sp.liquidQ[e] );
								sp.liquidQ[e] -= take;
								rem -= take;
								if( sp.liquidQ[e] == 0 )
								{
									sim->bodiesDirty = true;
									if( e == SJ_ELEM_BLOOD )
									{
										sp.bloodSourceDist = 255;
									}
								}
							}
							if( sp.solidDisplacedQ > 0 )
							{
								anyOccupiedDried = true;
							}
							sim->stats.totalDriedQ += dryQ;
							tileDirty[ai] |= 3u;
							const int dcx = tile->tileX * SJ_FLUID_TILE_DIM + ( colIdx & 15 );
							const int dcy = tile->tileY * SJ_FLUID_TILE_DIM + ( colIdx >> 4 );
							SJ_BumpCellAndBorderVisualStamps( sim, dcx, dcy );
						}
						// NB-20: Keep thin-film drying tiles awake while sub-quantum remainder accumulates at high Hz / slowmo.
						if( sp.drySubQ > 0 && sp.TotalLiquidQ() > 0 )
						{
							tileDirty[ai] |= 1u;
						}
					}
				}

				if( sp.TotalLiquidQ() > 0 )
				{
					sp.wetLastTimeMs = sim->simTimeMs;
					sp.highWaterZ = Max( sp.highWaterZ, sp.SurfaceZ() );
				}
				else if( sp.wetLastTimeMs >= 0 &&
						 ( sim->simTimeMs - sp.wetLastTimeMs ) >= int( SJ_FLUID_WET_DECAY_SEC * 1000.0f ) )
				{
					sp.wetLastTimeMs = -1;
					tileDirty[ai] |= 3u;
					tile->visualStamp++;
				}
				if( sp.burning || sp.scaldingSteam || sp.electricShocked || sp.HasAnyGas() )
				{
					anyLiquidOrActive = true;
				}
			}
		}

		// Calmness & sleep check (0 ms still lakes)
		if( tileDirty[ai] == 0 && !anyLiquidOrActive && tileMaxGrad[ai] < SJ_FLUID_CALM_GRADIENT_U )
		{
			if( tile->calmTicks < 255 )
			{
				tile->calmTicks++;
			}
			if( tile->calmTicks >= SJ_FLUID_CALM_TICKS_TO_SLEEP )
			{
				tile->sleeping = true;
				bool zeroedAnyVel = false;
				for( int colIdx = 0; colIdx < SJ_FLUID_TILE_COLS; ++colIdx )
				{
					sjFluidColumn_t& col = tile->cols[colIdx];
					for( int si = 0; si < col.numSpans; ++si )
					{
						if( col.spans[si].velX != 0.0f || col.spans[si].velY != 0.0f )
						{
							col.spans[si].velX = 0.0f;
							col.spans[si].velY = 0.0f;
							zeroedAnyVel = true;
						}
					}
				}
				if( zeroedAnyVel )
				{
					tile->cachedSnapValid = false;
				}
			}
		}
		else
		{
			tile->calmTicks = 0;
		}
	}
	if( anyOccupiedDried && sim->displacers.Num() > 0 )
	{
		SJ_UpdateSolidOccupancy( sim, false, 0.0f, true );
	}

	bool anyVisualChanged = hadStreams || !fluxList.empty() || !gasList.empty() || anyApertureAffectedFluid;
	bool anySimChanged = anyVisualChanged;
	for( int ai = 0; ai < stepTileCount; ++ai )
	{
		if( ( tileDirty[ai] & 2u ) != 0u )
		{
			anyVisualChanged = true;
			anySimChanged = true;
		}
		else if( tileDirty[ai] != 0u )
		{
			anySimChanged = true;
		}
	}
	if( anyVisualChanged )
	{
		SJ_BumpVisualStamp( sim );
	}
	if( anySimChanged )
	{
		SJ_BumpSimChangeStamp( sim );
	}

	// 7. Reconcile connected water bodies, stats, reclaim empty sleeping tiles, and publish immutable snapshot
	if( sim->bodiesDirty )
	{
		SJ_ReconcileConnectedBodies( sim );
	}
	else
	{
		SJ_RefreshBodyVolumesOnly( sim );
	}
	SJ_UpdateSimStats( sim );

	bool reclaimedAny = false;
	for( int ti = sim->tiles.Num() - 1; ti >= 0; --ti )
	{
		sjFluidTile_t* t = sim->tiles[ti];
		if( t->sleeping && t->cachedStatsValid && t->cachedEmptySinceMs >= 0 &&
			( sim->simTimeMs - t->cachedEmptySinceMs ) > 5000 )
		{
			delete t;
			sim->tiles.RemoveIndexFast( ti );
			reclaimedAny = true;
		}
	}
	if( reclaimedAny )
	{
		SJ_BuildTileHashTable( sim->tiles, sim->tileHashSlots, sim->tileHashMask );
		SJ_InvalidateDamSpatialIndex( sim );
		SJ_UpdateSimStats( sim );
		SJ_BumpSimChangeStamp( sim );
	}

	SJ_PublishSnapshot( sim );
	sim->stats.lastStepTimeUs = float( Sys_Microseconds() - startUs );
}
