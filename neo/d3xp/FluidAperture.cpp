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

#include "Game_local.h"
#include "FluidAperture.h"
#include <cmath>

namespace
{
constexpr int SJ_MAX_FLUID_APERTURES = 65534;
constexpr int SJ_MAX_PENDING_APERTURE_EVENTS = 4096;
constexpr float SJ_APERTURE_CELL_SIZE = 64.0f;
constexpr float SJ_APERTURE_INV_CELL_SIZE = 1.0f / SJ_APERTURE_CELL_SIZE;

struct sjApertureContext_t
{
	idList<sjFluidAperture_t>		apertures;
	idList<int>						freeSlots;
	idList<uint16_t>				generations;
	idList<sjFluidApertureEvent_t>	pendingEvents;

	idBounds						closedUnion;
	idHashIndex						closedHash;
	idList<int>						closedNodes;
	idList<int>						largeClosedSlots;
	bool							closedSpatialDirty = false;

	void Clear()
	{
		apertures.Clear();
		freeSlots.Clear();
		generations.Clear();
		pendingEvents.Clear();
		closedUnion.Clear();
		closedHash.Clear();
		closedNodes.Clear();
		largeClosedSlots.Clear();
		closedSpatialDirty = false;
	}
};

sjApertureContext_t				sjLiveApertureCtx;
sjApertureContext_t*			sjActiveApertureCtx = &sjLiveApertureCtx;
idList<sjApertureContext_t*>	sjApertureContextStack;

void SJ_WriteInt64( idSaveGame* savefile, int64_t v )
{
	const uint64_t u = static_cast<uint64_t>( v );
	savefile->WriteInt( static_cast<int>( static_cast<uint32_t>( u & 0xFFFFFFFFull ) ) );
	savefile->WriteInt( static_cast<int>( static_cast<uint32_t>( u >> 32 ) ) );
}

int64_t SJ_ReadInt64( idRestoreGame* savefile )
{
	int lo = 0, hi = 0;
	savefile->ReadInt( lo );
	savefile->ReadInt( hi );
	const uint64_t u = static_cast<uint64_t>( static_cast<uint32_t>( lo ) ) |
		( static_cast<uint64_t>( static_cast<uint32_t>( hi ) ) << 32 );
	return static_cast<int64_t>( u );
}

ID_INLINE int SJ_ApertureSpatialHashKey( int cx, int cy )
{
	return int( ( uint32_t( cx ) * 73856093u ) ^ ( uint32_t( cy ) * 19349663u ) );
}

void SJ_RebuildClosedSpatialIndex()
{
	sjApertureContext_t& ctx = *sjActiveApertureCtx;
	ctx.closedSpatialDirty = false;
	ctx.closedUnion.Clear();
	ctx.closedHash.Clear();
	ctx.closedNodes.SetNum( 0 );
	ctx.largeClosedSlots.SetNum( 0 );

	for( int i = 0; i < ctx.apertures.Num(); ++i )
	{
		const sjFluidAperture_t& ap = ctx.apertures[i];
		if( !ap.active || ap.isOpen || ap.worldBounds.IsCleared() )
		{
			continue;
		}
		ctx.closedUnion.AddBounds( ap.worldBounds );

		const int minX = idMath::Ftoi( idMath::Floor( ap.worldBounds[0].x * SJ_APERTURE_INV_CELL_SIZE ) );
		const int maxX = idMath::Ftoi( idMath::Floor( ap.worldBounds[1].x * SJ_APERTURE_INV_CELL_SIZE ) );
		const int minY = idMath::Ftoi( idMath::Floor( ap.worldBounds[0].y * SJ_APERTURE_INV_CELL_SIZE ) );
		const int maxY = idMath::Ftoi( idMath::Floor( ap.worldBounds[1].y * SJ_APERTURE_INV_CELL_SIZE ) );
		const int spanX = maxX - minX + 1;
		const int spanY = maxY - minY + 1;
		if( spanX <= 0 || spanY <= 0 || spanX > 16 || spanY > 16 || spanX * spanY > 64 )
		{
			ctx.largeClosedSlots.Append( i );
			continue;
		}
		for( int cy = minY; cy <= maxY; ++cy )
		{
			for( int cx = minX; cx <= maxX; ++cx )
			{
				const int key = SJ_ApertureSpatialHashKey( cx, cy );
				const int nodeIdx = ctx.closedNodes.Append( i );
				ctx.closedHash.Add( key, nodeIdx );
			}
		}
	}
}

void SJ_EnsureClosedSpatialIndex()
{
	if( sjActiveApertureCtx->closedSpatialDirty )
	{
		SJ_RebuildClosedSpatialIndex();
	}
}

int SJ_ResolveFluidApertureSlot( uint32_t handle )
{
	if( handle == 0u )
	{
		return -1;
	}
	const uint32_t slotPlusOne = handle & 0xFFFFu;
	const uint16_t gen = static_cast<uint16_t>( handle >> 16 );
	if( slotPlusOne == 0u || gen == 0u )
	{
		return -1;
	}
	const sjApertureContext_t& ctx = *sjActiveApertureCtx;
	const int slot = int( slotPlusOne - 1u );
	if( slot < 0 || slot >= ctx.apertures.Num() )
	{
		return -1;
	}
	const sjFluidAperture_t& ap = ctx.apertures[slot];
	if( !ap.active || ap.handle != handle || ctx.generations[slot] != gen )
	{
		return -1;
	}
	return slot;
}

void SJ_RecomputeApertureWorldBounds( sjFluidAperture_t& ap )
{
	if( ap.localBounds.IsCleared() )
	{
		ap.worldBounds.Clear();
		return;
	}
	ap.worldBounds.FromTransformedBounds( ap.localBounds, ap.worldOrigin, ap.worldAxis );

	// Widen ONLY along the thin horizontal wall-normal axis when < 16u thick so thin
	// walls/doors always seal a 16u grid face without widening tangential axes.
	int widenWorldAxis = -1;
	if( ap.thinNormalAxis == 0 || ap.thinNormalAxis == 1 )
	{
		const idVec3 worldNormal = ap.worldAxis[ap.thinNormalAxis];
		widenWorldAxis = ( idMath::Fabs( worldNormal.x ) >= idMath::Fabs( worldNormal.y ) ) ? 0 : 1;
	}
	else if( ap.fluidElement >= 0 )
	{
		const float ex = ap.worldBounds[1].x - ap.worldBounds[0].x;
		const float ey = ap.worldBounds[1].y - ap.worldBounds[0].y;
		if( ex < 16.0f && ey >= 16.0f )
		{
			widenWorldAxis = 0;
		}
		else if( ey < 16.0f && ex >= 16.0f )
		{
			widenWorldAxis = 1;
		}
	}

	if( widenWorldAxis >= 0 )
	{
		const float extent = ap.worldBounds[1][widenWorldAxis] - ap.worldBounds[0][widenWorldAxis];
		if( extent < 16.0f )
		{
			const float center = 0.5f * ( ap.worldBounds[0][widenWorldAxis] + ap.worldBounds[1][widenWorldAxis] );
			const float nearestGrid = 16.0f * idMath::Floor( ( center / 16.0f ) + 0.5f );
			if( idMath::Fabs( nearestGrid - center ) <= 8.5f )
			{
				ap.worldBounds[0][widenWorldAxis] = Min( ap.worldBounds[0][widenWorldAxis], nearestGrid - 0.6f );
				ap.worldBounds[1][widenWorldAxis] = Max( ap.worldBounds[1][widenWorldAxis], nearestGrid + 0.6f );
			}
		}
	}
}

void SJ_AppendApertureEvent( const sjFluidApertureEvent_t& ev )
{
	idList<sjFluidApertureEvent_t>& events = sjActiveApertureCtx->pendingEvents;
	if( events.Num() < SJ_MAX_PENDING_APERTURE_EVENTS )
	{
		events.Append( ev );
		return;
	}

	// Overflow coalescing: merge into an existing event with the same fluidElement (preserving volume conservation).
	int bestIdx = -1;
	for( int i = events.Num() - 1; i >= 0; --i )
	{
		if( events[i].fluidElement == ev.fluidElement )
		{
			bestIdx = i;
			if( events[i].entityNum == ev.entityNum )
			{
				break;
			}
		}
	}
	if( bestIdx >= 0 )
	{
		sjFluidApertureEvent_t& dst = events[bestIdx];
		dst.worldBounds.AddBounds( ev.worldBounds );
		dst.releasedVolumeQ += ev.releasedVolumeQ;
		dst.openedTimeMs = Max( dst.openedTimeMs, ev.openedTimeMs );
		return;
	}

	// Otherwise coalesce two existing same-element events to free a slot without dropping volume.
	for( int i = 0; i < events.Num(); ++i )
	{
		for( int j = i + 1; j < events.Num(); ++j )
		{
			if( events[i].fluidElement == events[j].fluidElement )
			{
				events[i].worldBounds.AddBounds( events[j].worldBounds );
				events[i].releasedVolumeQ += events[j].releasedVolumeQ;
				events[i].openedTimeMs = Max( events[i].openedTimeMs, events[j].openedTimeMs );
				events.RemoveIndexFast( j );
				events.Append( ev );
				return;
			}
		}
	}

	// Fallback if all slots hold distinct elements.
	events[0].worldBounds.AddBounds( ev.worldBounds );
	events[0].releasedVolumeQ += ev.releasedVolumeQ;
	events[0].openedTimeMs = Max( events[0].openedTimeMs, ev.openedTimeMs );
}

void SJ_EmitWakeOnlyApertureEvent( const sjFluidAperture_t& ap, const idBounds& wakeBounds )
{
	if( wakeBounds.IsCleared() )
	{
		return;
	}
	sjFluidApertureEvent_t ev;
	ev.handle = ap.handle;
	ev.entityNum = ap.entityNum;
	ev.spawnId = ap.spawnId;
	ev.pieceId = ap.pieceId;
	ev.worldBounds = wakeBounds;
	ev.breakPoint = wakeBounds.GetCenter();
	ev.breakNormal = vec3_origin;
	ev.fluidElement = -1;
	ev.releasedVolumeQ = 0;
	ev.openedTimeMs = gameLocal.time;
	SJ_AppendApertureEvent( ev );
}
} // namespace

void SJ_FluidAperturesClear()
{
	sjActiveApertureCtx->Clear();
}

void SJ_PushScratchFluidApertureContext()
{
	sjApertureContextStack.Append( sjActiveApertureCtx );
	sjActiveApertureCtx = new sjApertureContext_t();
}

void SJ_PopScratchFluidApertureContext()
{
	if( sjApertureContextStack.Num() <= 0 )
	{
		return;
	}
	if( sjActiveApertureCtx != &sjLiveApertureCtx )
	{
		delete sjActiveApertureCtx;
	}
	sjActiveApertureCtx = sjApertureContextStack[sjApertureContextStack.Num() - 1];
	sjApertureContextStack.SetNum( sjApertureContextStack.Num() - 1 );
}

uint32_t SJ_RegisterFluidAperture(
	int entityNum,
	unsigned spawnId,
	int pieceId,
	const idVec3& origin,
	const idMat3& axis,
	const idBounds& localBounds,
	int fluidElement,
	int64_t sealedVolumeQ,
	int thinNormalAxis )
{
	sjApertureContext_t& ctx = *sjActiveApertureCtx;
	int slot = -1;
	if( ctx.freeSlots.Num() > 0 )
	{
		slot = ctx.freeSlots[ctx.freeSlots.Num() - 1];
		ctx.freeSlots.SetNum( ctx.freeSlots.Num() - 1 );
	}
	else
	{
		if( ctx.apertures.Num() >= SJ_MAX_FLUID_APERTURES )
		{
			common->Warning( "SJ_RegisterFluidAperture: max aperture capacity (%d) reached", SJ_MAX_FLUID_APERTURES );
			return 0u;
		}
		slot = ctx.apertures.Append( sjFluidAperture_t{} );
		ctx.generations.Append( 0u );
	}

	uint16_t gen = static_cast<uint16_t>( ctx.generations[slot] + 1u );
	if( gen == 0u )
	{
		gen = 1u;
	}
	ctx.generations[slot] = gen;

	const uint32_t handle = ( static_cast<uint32_t>( gen ) << 16 ) | static_cast<uint32_t>( slot + 1 );

	sjFluidAperture_t& ap = ctx.apertures[slot];
	ap = sjFluidAperture_t{};
	ap.handle = handle;
	ap.active = true;
	ap.isOpen = false;
	ap.entityNum = entityNum;
	ap.spawnId = spawnId;
	ap.pieceId = pieceId;
	ap.worldOrigin = origin;
	ap.worldAxis = axis;
	ap.localBounds = localBounds;
	ap.fluidElement = fluidElement;
	ap.sealedVolumeQ = Max<int64_t>( 0, sealedVolumeQ );
	ap.thinNormalAxis = thinNormalAxis;
	ap.openedTimeMs = 0;
	SJ_RecomputeApertureWorldBounds( ap );
	ap.lastNotifiedBounds = ap.worldBounds;
	ctx.closedSpatialDirty = true;

	return handle;
}

void SJ_UnregisterFluidAperture( uint32_t handle )
{
	const int slot = SJ_ResolveFluidApertureSlot( handle );
	if( slot < 0 )
	{
		return;
	}
	sjApertureContext_t& ctx = *sjActiveApertureCtx;
	const sjFluidAperture_t& ap = ctx.apertures[slot];
	if( !ap.isOpen && !ap.worldBounds.IsCleared() )
	{
		SJ_EmitWakeOnlyApertureEvent( ap, ap.worldBounds );
	}
	ctx.apertures[slot] = sjFluidAperture_t{};
	ctx.freeSlots.Append( slot );
	ctx.closedSpatialDirty = true;
}

void SJ_UnregisterEntityFluidApertures( int entityNum )
{
	if( entityNum < 0 )
	{
		return;
	}
	sjApertureContext_t& ctx = *sjActiveApertureCtx;
	bool removedAny = false;
	for( int i = 0; i < ctx.apertures.Num(); ++i )
	{
		if( ctx.apertures[i].active && ctx.apertures[i].entityNum == entityNum )
		{
			if( !ctx.apertures[i].isOpen && !ctx.apertures[i].worldBounds.IsCleared() )
			{
				SJ_EmitWakeOnlyApertureEvent( ctx.apertures[i], ctx.apertures[i].worldBounds );
			}
			ctx.apertures[i] = sjFluidAperture_t{};
			ctx.freeSlots.Append( i );
			removedAny = true;
		}
	}
	if( removedAny )
	{
		ctx.closedSpatialDirty = true;
	}
}

void SJ_UpdateFluidApertureTransform( uint32_t handle, const idVec3& origin, const idMat3& axis )
{
	const int slot = SJ_ResolveFluidApertureSlot( handle );
	if( slot < 0 )
	{
		return;
	}
	sjApertureContext_t& ctx = *sjActiveApertureCtx;
	sjFluidAperture_t& ap = ctx.apertures[slot];
	const idBounds oldBounds = ap.worldBounds;
	ap.worldOrigin = origin;
	ap.worldAxis = axis;
	SJ_RecomputeApertureWorldBounds( ap );
	if( !ap.isOpen )
	{
		const bool geomChanged = oldBounds.IsCleared() != ap.worldBounds.IsCleared() ||
			( !oldBounds.IsCleared() && !oldBounds.Compare( ap.worldBounds, 1.0e-4f ) );
		if( geomChanged )
		{
			ctx.closedSpatialDirty = true;
		}
		const bool accumMoved = ap.lastNotifiedBounds.IsCleared() != ap.worldBounds.IsCleared() ||
			( !ap.lastNotifiedBounds.IsCleared() && !ap.lastNotifiedBounds.Compare( ap.worldBounds, 0.25f ) );
		const bool stoppedWithPending = !geomChanged &&
			( ap.lastNotifiedBounds.IsCleared() != ap.worldBounds.IsCleared() ||
			  ( !ap.lastNotifiedBounds.IsCleared() && !ap.lastNotifiedBounds.Compare( ap.worldBounds, 1.0e-3f ) ) );
		if( accumMoved || stoppedWithPending )
		{
			idBounds wakeBounds = ap.lastNotifiedBounds;
			if( !ap.worldBounds.IsCleared() )
			{
				wakeBounds.AddBounds( ap.worldBounds );
			}
			SJ_EmitWakeOnlyApertureEvent( ap, wakeBounds );
			ap.lastNotifiedBounds = ap.worldBounds;
		}
	}
}

bool SJ_OpenFluidAperture( uint32_t handle, const idVec3& breakPoint, const idVec3& breakNormal )
{
	const int slot = SJ_ResolveFluidApertureSlot( handle );
	if( slot < 0 )
	{
		return false;
	}
	sjApertureContext_t& ctx = *sjActiveApertureCtx;
	sjFluidAperture_t& ap = ctx.apertures[slot];
	if( ap.isOpen )
	{
		return false;
	}

	ap.isOpen = true;
	ap.breakPoint = breakPoint;
	ap.breakNormal = breakNormal;
	ap.openedTimeMs = gameLocal.time;
	ctx.closedSpatialDirty = true;

	sjFluidApertureEvent_t ev;
	ev.handle = ap.handle;
	ev.entityNum = ap.entityNum;
	ev.spawnId = ap.spawnId;
	ev.pieceId = ap.pieceId;
	ev.worldBounds = ap.worldBounds;
	ev.breakPoint = breakPoint;
	ev.breakNormal = breakNormal;
	ev.fluidElement = ap.fluidElement;
	ev.releasedVolumeQ = ap.sealedVolumeQ;
	ev.openedTimeMs = ap.openedTimeMs;
	SJ_AppendApertureEvent( ev );

	return true;
}

void SJ_SetFluidApertureOpenState( uint32_t handle, bool isOpen )
{
	const int slot = SJ_ResolveFluidApertureSlot( handle );
	if( slot < 0 )
	{
		return;
	}
	sjApertureContext_t& ctx = *sjActiveApertureCtx;
	sjFluidAperture_t& ap = ctx.apertures[slot];
	if( ap.isOpen == isOpen )
	{
		return;
	}
	ap.isOpen = isOpen;
	ap.lastNotifiedBounds = ap.worldBounds;
	ctx.closedSpatialDirty = true;
	if( !ap.worldBounds.IsCleared() )
	{
		SJ_EmitWakeOnlyApertureEvent( ap, ap.worldBounds );
	}
}

bool SJ_IsFluidApertureOpen( uint32_t handle )
{
	const int slot = SJ_ResolveFluidApertureSlot( handle );
	if( slot < 0 )
	{
		return false;
	}
	return sjActiveApertureCtx->apertures[slot].isOpen;
}

bool SJ_FluidFaceBlockedByClosedAperture( const idBounds& faceWorldBounds )
{
	if( faceWorldBounds.IsCleared() )
	{
		return false;
	}
	SJ_EnsureClosedSpatialIndex();
	const sjApertureContext_t& ctx = *sjActiveApertureCtx;
	if( ctx.closedUnion.IsCleared() || !ctx.closedUnion.IntersectsBounds( faceWorldBounds ) )
	{
		return false;
	}

	for( int k = 0; k < ctx.largeClosedSlots.Num(); ++k )
	{
		const sjFluidAperture_t& ap = ctx.apertures[ctx.largeClosedSlots[k]];
		if( ap.active && !ap.isOpen && !ap.worldBounds.IsCleared() && ap.worldBounds.IntersectsBounds( faceWorldBounds ) )
		{
			return true;
		}
	}

	const int minX = idMath::Ftoi( idMath::Floor( faceWorldBounds[0].x * SJ_APERTURE_INV_CELL_SIZE ) );
	const int maxX = idMath::Ftoi( idMath::Floor( faceWorldBounds[1].x * SJ_APERTURE_INV_CELL_SIZE ) );
	const int minY = idMath::Ftoi( idMath::Floor( faceWorldBounds[0].y * SJ_APERTURE_INV_CELL_SIZE ) );
	const int maxY = idMath::Ftoi( idMath::Floor( faceWorldBounds[1].y * SJ_APERTURE_INV_CELL_SIZE ) );

	for( int cy = minY; cy <= maxY; ++cy )
	{
		for( int cx = minX; cx <= maxX; ++cx )
		{
			const int key = SJ_ApertureSpatialHashKey( cx, cy );
			for( int nodeIdx = ctx.closedHash.First( key ); nodeIdx != -1; nodeIdx = ctx.closedHash.Next( nodeIdx ) )
			{
				const int slot = ctx.closedNodes[nodeIdx];
				const sjFluidAperture_t& ap = ctx.apertures[slot];
				if( ap.active && !ap.isOpen && !ap.worldBounds.IsCleared() && ap.worldBounds.IntersectsBounds( faceWorldBounds ) )
				{
					return true;
				}
			}
		}
	}
	return false;
}

bool SJ_FluidQueryClosedApertureSill( const idBounds& faceSlabBounds, float wettedBottomZ, float wettedTopZ, float& outSillTopZ )
{
	outSillTopZ = wettedBottomZ;
	if( faceSlabBounds.IsCleared() || wettedTopZ <= wettedBottomZ )
	{
		return false;
	}
	SJ_EnsureClosedSpatialIndex();
	const sjApertureContext_t& ctx = *sjActiveApertureCtx;
	if( ctx.closedUnion.IsCleared() || !ctx.closedUnion.IntersectsBounds( faceSlabBounds ) )
	{
		return false;
	}

	idBounds queryBounds = faceSlabBounds;
	queryBounds[0].z = Min( queryBounds[0].z, wettedBottomZ );
	queryBounds[1].z = Max( queryBounds[1].z, wettedTopZ );

	idStaticList<idVec2, 32> intervals;
	auto considerAperture = [&]( const sjFluidAperture_t& ap ) -> bool
	{
		if( !ap.active || ap.isOpen || ap.worldBounds.IsCleared() || !ap.worldBounds.IntersectsBounds( queryBounds ) )
		{
			return false;
		}
		if( ap.worldBounds[0].z <= wettedBottomZ + 0.5f && ap.worldBounds[1].z >= wettedTopZ - 0.5f )
		{
			outSillTopZ = wettedTopZ;
			return true;
		}
		const float z0 = Max( wettedBottomZ, ap.worldBounds[0].z );
		const float z1 = Min( wettedTopZ, ap.worldBounds[1].z );
		if( z1 > z0 && intervals.Num() < intervals.Max() )
		{
			intervals.Append( idVec2( z0, z1 ) );
		}
		return false;
	};

	for( int k = 0; k < ctx.largeClosedSlots.Num(); ++k )
	{
		if( considerAperture( ctx.apertures[ctx.largeClosedSlots[k]] ) )
		{
			return true;
		}
	}

	const int minX = idMath::Ftoi( idMath::Floor( queryBounds[0].x * SJ_APERTURE_INV_CELL_SIZE ) );
	const int maxX = idMath::Ftoi( idMath::Floor( queryBounds[1].x * SJ_APERTURE_INV_CELL_SIZE ) );
	const int minY = idMath::Ftoi( idMath::Floor( queryBounds[0].y * SJ_APERTURE_INV_CELL_SIZE ) );
	const int maxY = idMath::Ftoi( idMath::Floor( queryBounds[1].y * SJ_APERTURE_INV_CELL_SIZE ) );

	for( int cy = minY; cy <= maxY; ++cy )
	{
		for( int cx = minX; cx <= maxX; ++cx )
		{
			const int key = SJ_ApertureSpatialHashKey( cx, cy );
			for( int nodeIdx = ctx.closedHash.First( key ); nodeIdx != -1; nodeIdx = ctx.closedHash.Next( nodeIdx ) )
			{
				const int slot = ctx.closedNodes[nodeIdx];
				if( considerAperture( ctx.apertures[slot] ) )
				{
					return true;
				}
			}
		}
	}

	bool advanced = true;
	while( advanced )
	{
		advanced = false;
		for( int i = 0; i < intervals.Num(); ++i )
		{
			if( intervals[i].x <= outSillTopZ + 0.5f && intervals[i].y > outSillTopZ )
			{
				outSillTopZ = intervals[i].y;
				advanced = true;
			}
		}
	}
	if( outSillTopZ >= wettedTopZ - 0.5f )
	{
		outSillTopZ = wettedTopZ;
		return true;
	}
	return false;
}

int SJ_GetFluidApertures( const sjFluidAperture_t*& outArray )
{
	const sjApertureContext_t& ctx = *sjActiveApertureCtx;
	outArray = ( ctx.apertures.Num() > 0 ) ? ctx.apertures.Ptr() : NULL;
	return ctx.apertures.Num();
}

int SJ_GetPendingFluidApertureEventCount()
{
	return sjActiveApertureCtx->pendingEvents.Num();
}

void SJ_PeekFluidApertureEvents( idList<sjFluidApertureEvent_t>& outEvents )
{
	outEvents = sjActiveApertureCtx->pendingEvents;
}

void SJ_ConsumeFluidApertureEvents( idList<sjFluidApertureEvent_t>& outEvents )
{
	outEvents = sjActiveApertureCtx->pendingEvents;
	sjActiveApertureCtx->pendingEvents.SetNum( 0 );
}

void SJ_SaveFluidApertures( idSaveGame* savefile )
{
	if( savefile == NULL )
	{
		return;
	}

	const sjApertureContext_t& ctx = *sjActiveApertureCtx;
	savefile->WriteInt( ctx.apertures.Num() );
	for( int i = 0; i < ctx.apertures.Num(); ++i )
	{
		const sjFluidAperture_t& ap = ctx.apertures[i];
		savefile->WriteInt( int( ctx.generations[i] ) );
		savefile->WriteInt( int( ap.handle ) );
		savefile->WriteBool( ap.active );
		savefile->WriteBool( ap.isOpen );
		savefile->WriteInt( ap.entityNum );
		savefile->WriteInt( int( ap.spawnId ) );
		savefile->WriteInt( ap.pieceId );
		savefile->WriteVec3( ap.worldOrigin );
		savefile->WriteMat3( ap.worldAxis );
		savefile->WriteBounds( ap.localBounds );
		savefile->WriteBounds( ap.worldBounds );
		savefile->WriteVec3( ap.breakPoint );
		savefile->WriteVec3( ap.breakNormal );
		savefile->WriteInt( ap.fluidElement );
		SJ_WriteInt64( savefile, ap.sealedVolumeQ );
		savefile->WriteInt( ap.thinNormalAxis );
		savefile->WriteInt( ap.openedTimeMs );
	}

	savefile->WriteInt( ctx.freeSlots.Num() );
	for( int i = 0; i < ctx.freeSlots.Num(); ++i )
	{
		savefile->WriteInt( ctx.freeSlots[i] );
	}

	savefile->WriteInt( ctx.pendingEvents.Num() );
	for( int i = 0; i < ctx.pendingEvents.Num(); ++i )
	{
		const sjFluidApertureEvent_t& ev = ctx.pendingEvents[i];
		savefile->WriteInt( int( ev.handle ) );
		savefile->WriteInt( ev.entityNum );
		savefile->WriteInt( int( ev.spawnId ) );
		savefile->WriteInt( ev.pieceId );
		savefile->WriteBounds( ev.worldBounds );
		savefile->WriteVec3( ev.breakPoint );
		savefile->WriteVec3( ev.breakNormal );
		savefile->WriteInt( ev.fluidElement );
		SJ_WriteInt64( savefile, ev.releasedVolumeQ );
		savefile->WriteInt( ev.openedTimeMs );
	}
}

void SJ_RestoreFluidApertures( idRestoreGame* savefile )
{
	SJ_FluidAperturesClear();
	if( savefile == NULL )
	{
		return;
	}

	const bool v5Save = ( savefile->GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_SUNKJOLT_V5 );
	sjApertureContext_t& ctx = *sjActiveApertureCtx;

	int count = 0;
	savefile->ReadInt( count );
	if( count < 0 || count > SJ_MAX_FLUID_APERTURES )
	{
		savefile->Error( "SJ_RestoreFluidApertures: invalid aperture count %d", count );
	}
	ctx.apertures.SetNum( count );
	ctx.generations.SetNum( count );
	for( int i = 0; i < count; ++i )
	{
		int genInt = 0;
		int handleInt = 0;
		int spawnIdInt = 0;
		sjFluidAperture_t& ap = ctx.apertures[i];

		savefile->ReadInt( genInt );
		ctx.generations[i] = static_cast<uint16_t>( genInt );

		savefile->ReadInt( handleInt );
		ap.handle = static_cast<uint32_t>( handleInt );
		savefile->ReadBool( ap.active );
		savefile->ReadBool( ap.isOpen );
		savefile->ReadInt( ap.entityNum );
		savefile->ReadInt( spawnIdInt );
		ap.spawnId = static_cast<unsigned>( spawnIdInt );
		savefile->ReadInt( ap.pieceId );
		savefile->ReadVec3( ap.worldOrigin );
		savefile->ReadMat3( ap.worldAxis );
		savefile->ReadBounds( ap.localBounds );
		savefile->ReadBounds( ap.worldBounds );
		savefile->ReadVec3( ap.breakPoint );
		savefile->ReadVec3( ap.breakNormal );
		savefile->ReadInt( ap.fluidElement );
		if( v5Save )
		{
			ap.sealedVolumeQ = SJ_ReadInt64( savefile );
			savefile->ReadInt( ap.thinNormalAxis );
		}
		else
		{
			float legacyVolQ = 0.0f;
			savefile->ReadFloat( legacyVolQ );
			ap.sealedVolumeQ = static_cast<int64_t>( std::llround( Max( 0.0f, legacyVolQ ) ) );
			ap.thinNormalAxis = -1;
		}
		savefile->ReadInt( ap.openedTimeMs );
		ap.lastNotifiedBounds = ap.worldBounds;
	}

	int freeCount = 0;
	savefile->ReadInt( freeCount );
	if( freeCount < 0 || freeCount > SJ_MAX_FLUID_APERTURES )
	{
		savefile->Error( "SJ_RestoreFluidApertures: invalid free slot count %d", freeCount );
	}
	idList<uint8_t> seenFree;
	seenFree.SetNum( count );
	for( int i = 0; i < count; ++i )
	{
		seenFree[i] = 0u;
	}
	// Preserve validated LIFO freeSlots order from savefile (FS3-8b), appending any missing !active slots safely.
	ctx.freeSlots.SetNum( 0 );
	for( int i = 0; i < freeCount; ++i )
	{
		int savedFreeSlot = -1;
		savefile->ReadInt( savedFreeSlot );
		if( savedFreeSlot >= 0 && savedFreeSlot < count && !ctx.apertures[savedFreeSlot].active && seenFree[savedFreeSlot] == 0u )
		{
			seenFree[savedFreeSlot] = 1u;
			ctx.freeSlots.Append( savedFreeSlot );
		}
	}
	for( int i = 0; i < count; ++i )
	{
		if( !ctx.apertures[i].active && seenFree[i] == 0u )
		{
			ctx.freeSlots.Append( i );
		}
	}

	int eventCount = 0;
	savefile->ReadInt( eventCount );
	if( eventCount < 0 || eventCount > SJ_MAX_FLUID_APERTURES )
	{
		savefile->Error( "SJ_RestoreFluidApertures: invalid event count %d", eventCount );
	}
	ctx.pendingEvents.SetNum( eventCount );
	for( int i = 0; i < eventCount; ++i )
	{
		int handleInt = 0;
		int spawnIdInt = 0;
		sjFluidApertureEvent_t& ev = ctx.pendingEvents[i];

		savefile->ReadInt( handleInt );
		ev.handle = static_cast<uint32_t>( handleInt );
		savefile->ReadInt( ev.entityNum );
		savefile->ReadInt( spawnIdInt );
		ev.spawnId = static_cast<unsigned>( spawnIdInt );
		savefile->ReadInt( ev.pieceId );
		savefile->ReadBounds( ev.worldBounds );
		savefile->ReadVec3( ev.breakPoint );
		savefile->ReadVec3( ev.breakNormal );
		savefile->ReadInt( ev.fluidElement );
		if( v5Save )
		{
			ev.releasedVolumeQ = SJ_ReadInt64( savefile );
		}
		else
		{
			float legacyVolQ = 0.0f;
			savefile->ReadFloat( legacyVolQ );
			ev.releasedVolumeQ = static_cast<int64_t>( std::llround( Max( 0.0f, legacyVolQ ) ) );
		}
		savefile->ReadInt( ev.openedTimeMs );
	}
	SJ_RebuildClosedSpatialIndex();
}
