/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 Phillip Melnichenko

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

#include <atomic>
#include <cmath>
#include <mutex>
#include <shared_mutex>
#include "RenderCommon.h"
#include "RenderWorld_splats.h"
#include "sys/DeviceManager.h"

extern DeviceManager* deviceManager;

idCVar r_worldSplatAtlas( "r_worldSplatAtlas", "1", CVAR_RENDERER | CVAR_BOOL, "WP-RR11: enable decoupled sparse world-space splat atlas (0 = disabled)" );
idCVar r_worldSplatMaxPages( "r_worldSplatMaxPages", "16", CVAR_RENDERER | CVAR_INTEGER, "WP-RR11: max 1024x1024 R8_UNORM splat atlas pages (1..16, 1 MB/page)", 1, WORLD_SPLAT_MAX_PAGES_HARD );

static const uint32 WORLD_SPLAT_RLE_MAGIC   = 0x4C505357u; // "WSPL"
static const uint32 WORLD_SPLAT_RLE_VERSION = 1u;
static const int    WORLD_SPLAT_ACTIVE_PX   = WORLD_SPLAT_SLOTS_PER_AXIS * WORLD_SPLAT_TILE_STRIDE; // 15 * 66 = 990
static const float  WORLD_SPLAT_SLOPE_TOL   = 0.35f; // max |dz_du| / |dz_dv| difference when merging into an existing tile plane

static ID_INLINE bool R_SplatFiniteVec3( const idVec3& v )
{
	return std::isfinite( v.x ) && std::isfinite( v.y ) && std::isfinite( v.z );
}

// Auxiliary per-atlas synchronization, compact active-slot index, cached BSP areas, and atomic telemetry.
// Stored out-of-line so RenderWorld_splats.h's ABI stays unchanged while eliminating exclusive mutex serialization
// across parallel R_AddSingleModel jobs and 3,600-tile BSP BoundsInAreas() eviction storms.
static const int SPLAT_TILE_AREA_CACHE_CAP = 32;

struct SplatTileAreaCache
{
	int count;		// -1 = uncached (including > SPLAT_TILE_AREA_CACHE_CAP overflow), 0..32 = cached area indices
	int areas[SPLAT_TILE_AREA_CACHE_CAP];
};

struct SplatAtlasExt
{
	mutable std::shared_mutex				rwMutex;
	idList<int, TAG_RENDER>					activeSlots;
	idList<int, TAG_RENDER>					slotToActiveIdx;
	idList<SplatTileAreaCache, TAG_RENDER>	tileAreas;
	std::atomic<int>						atomicAllocatedPages{ 0 };
	std::atomic<uint32>						atomicUploadRects{ 0 };
	std::atomic<uint64>						atomicUploadBytes{ 0 };
};

struct SplatAtlasExtEntry
{
	const idWorldSplatAtlas*	key;
	SplatAtlasExt*				ext;
};

static std::shared_mutex					g_splatExtTableMutex;
static idList<SplatAtlasExtEntry, TAG_RENDER> g_splatExtTable;
static idSysMutex							g_worldSplatCreateMutex;

static SplatAtlasExt* CreateSplatAtlasExt( const idWorldSplatAtlas* atlas )
{
	SplatAtlasExt* ext = new( TAG_RENDER ) SplatAtlasExt();
	ext->activeSlots.SetGranularity( 128 );
	ext->slotToActiveIdx.SetGranularity( WORLD_SPLAT_TILES_PER_PAGE );
	ext->tileAreas.SetGranularity( WORLD_SPLAT_TILES_PER_PAGE );
	std::unique_lock<std::shared_mutex> lock( g_splatExtTableMutex );
	SplatAtlasExtEntry entry;
	entry.key = atlas;
	entry.ext = ext;
	g_splatExtTable.Append( entry );
	return ext;
}

static SplatAtlasExt* FindSplatAtlasExt( const idWorldSplatAtlas* atlas )
{
	std::shared_lock<std::shared_mutex> lock( g_splatExtTableMutex );
	for( int i = 0; i < g_splatExtTable.Num(); ++i )
	{
		if( g_splatExtTable[i].key == atlas )
		{
			return g_splatExtTable[i].ext;
		}
	}
	return NULL;
}

static void DestroySplatAtlasExt( const idWorldSplatAtlas* atlas )
{
	SplatAtlasExt* toDelete = NULL;
	{
		std::unique_lock<std::shared_mutex> lock( g_splatExtTableMutex );
		for( int i = 0; i < g_splatExtTable.Num(); ++i )
		{
			if( g_splatExtTable[i].key == atlas )
			{
				toDelete = g_splatExtTable[i].ext;
				g_splatExtTable.RemoveIndexFast( i );
				break;
			}
		}
	}
	delete toDelete;
}

static void ExtEnsureSlotCapacity( SplatAtlasExt* ext, int numSlots )
{
	if( ext == NULL )
	{
		return;
	}
	const int oldNum = ext->slotToActiveIdx.Num();
	if( numSlots > oldNum )
	{
		ext->slotToActiveIdx.SetNum( numSlots );
		ext->tileAreas.SetNum( numSlots );
		for( int i = oldNum; i < numSlots; ++i )
		{
			ext->slotToActiveIdx[i] = -1;
			ext->tileAreas[i].count = -1;
		}
	}
}

static void ExtTrackActiveSlot( SplatAtlasExt* ext, int slotIdx )
{
	if( ext == NULL || slotIdx < 0 )
	{
		return;
	}
	ExtEnsureSlotCapacity( ext, slotIdx + 1 );
	if( ext->slotToActiveIdx[slotIdx] < 0 )
	{
		ext->slotToActiveIdx[slotIdx] = ext->activeSlots.Num();
		ext->activeSlots.Append( slotIdx );
	}
	ext->tileAreas[slotIdx].count = -1;
}

static void ExtUntrackActiveSlot( SplatAtlasExt* ext, int slotIdx )
{
	if( ext == NULL || slotIdx < 0 || slotIdx >= ext->slotToActiveIdx.Num() )
	{
		return;
	}
	const int activeIdx = ext->slotToActiveIdx[slotIdx];
	if( activeIdx >= 0 )
	{
		const int lastActiveIdx = ext->activeSlots.Num() - 1;
		if( activeIdx != lastActiveIdx )
		{
			const int movedSlot = ext->activeSlots[lastActiveIdx];
			ext->activeSlots[activeIdx] = movedSlot;
			ext->slotToActiveIdx[movedSlot] = activeIdx;
		}
		ext->activeSlots.SetNum( lastActiveIdx );
		ext->slotToActiveIdx[slotIdx] = -1;
	}
	ext->tileAreas[slotIdx].count = -1;
}

static void ExtClearActiveSlots( SplatAtlasExt* ext )
{
	if( ext == NULL )
	{
		return;
	}
	for( int i = 0; i < ext->activeSlots.Num(); ++i )
	{
		const int s = ext->activeSlots[i];
		if( s >= 0 && s < ext->slotToActiveIdx.Num() )
		{
			ext->slotToActiveIdx[s] = -1;
			ext->tileAreas[s].count = -1;
		}
	}
	ext->activeSlots.SetNum( 0 );
}

static idWorldSplatAtlas* GetOrCreateWorldSplats( idRenderWorldLocal* world )
{
	if( world == NULL )
	{
		return NULL;
	}
	idWorldSplatAtlas* atlas = world->worldSplats.load( std::memory_order_acquire );
	if( atlas != NULL )
	{
		return atlas;
	}
	idScopedCriticalSection createLock( g_worldSplatCreateMutex );
	atlas = world->worldSplats.load( std::memory_order_relaxed );
	if( atlas == NULL )
	{
		atlas = new( TAG_RENDER ) idWorldSplatAtlas();
		world->worldSplats.store( atlas, std::memory_order_release );
	}
	return atlas;
}

/*
================
WorldSplatProjectCoords
Maps a 3D world point onto (u, v, nCoord) for signed dominantAxis6.
Must match world_splat.inc.hlsl identically.
================
*/
static ID_INLINE void WorldSplatProjectCoords( const idVec3& p, uint32 axis6, float& outU, float& outV, float& outN )
{
	if( axis6 <= 1u )
	{
		// +Z / -Z
		outU = p.x;
		outV = p.y;
		outN = p.z;
	}
	else if( axis6 <= 3u )
	{
		// +X / -X
		outU = p.y;
		outV = p.z;
		outN = p.x;
	}
	else
	{
		// +Y / -Y
		outU = p.x;
		outV = p.z;
		outN = p.y;
	}
}

/*
================
WorldSplatUnprojectCoords
Inverse of WorldSplatProjectCoords.
================
*/
static ID_INLINE idVec3 WorldSplatUnprojectCoords( float u, float v, float nCoord, uint32 axis6 )
{
	if( axis6 <= 1u )
	{
		return idVec3( u, v, nCoord );
	}
	if( axis6 <= 3u )
	{
		return idVec3( nCoord, u, v );
	}
	return idVec3( u, nCoord, v );
}

/*
================
WorldSplatNoise2D
Deterministic fast organic hash-noise for splat disc rasterization.
================
*/
static ID_INLINE float WorldSplatHashF( int x, int y, uint32 seed )
{
	uint32 h = ( uint32 )x * 374761393u + ( uint32 )y * 668265263u + seed * 1442695041u;
	h = ( h ^ ( h >> 13u ) ) * 1274126177u;
	h ^= ( h >> 16u );
	return ( float )( h & 0x00ffffffu ) * ( 1.0f / 16777215.0f );
}

static float WorldSplatSmoothNoise( float x, float y, uint32 seed )
{
	const int ix = ( int )idMath::Floor( x );
	const int iy = ( int )idMath::Floor( y );
	const float fx = x - ( float )ix;
	const float fy = y - ( float )iy;
	const float sx = fx * fx * ( 3.0f - 2.0f * fx );
	const float sy = fy * fy * ( 3.0f - 2.0f * fy );

	const float v00 = WorldSplatHashF( ix,     iy,     seed );
	const float v10 = WorldSplatHashF( ix + 1, iy,     seed );
	const float v01 = WorldSplatHashF( ix,     iy + 1, seed );
	const float v11 = WorldSplatHashF( ix + 1, iy + 1, seed );

	const float a = v00 + ( v10 - v00 ) * sx;
	const float b = v01 + ( v11 - v01 ) * sx;
	return a + ( b - a ) * sy;
}

static ID_INLINE uint32 PackTileMeta( uint32 axis6, int page, int slotX, int slotY )
{
	return ( axis6 & 7u )
		   | ( ( ( uint32 )page & 31u ) << 3u )
		   | ( ( ( uint32 )slotX & 15u ) << 8u )
		   | ( ( ( uint32 )slotY & 15u ) << 12u )
		   | ( 1u << 16u );
}

static ID_INLINE void SlotIndexToCoords( int slotIndex, int& outPage, int& outSlotX, int& outSlotY, int& outBaseX, int& outBaseY )
{
	outPage = slotIndex / WORLD_SPLAT_TILES_PER_PAGE;
	const int local = slotIndex - outPage * WORLD_SPLAT_TILES_PER_PAGE;
	outSlotY = local / WORLD_SPLAT_SLOTS_PER_AXIS;
	outSlotX = local - outSlotY * WORLD_SPLAT_SLOTS_PER_AXIS;
	outBaseX = outSlotX * WORLD_SPLAT_TILE_STRIDE;
	outBaseY = outSlotY * WORLD_SPLAT_TILE_STRIDE;
}

/*
================
idWorldSplatAtlas::idWorldSplatAtlas
================
*/
idWorldSplatAtlas::idWorldSplatAtlas()
	: allocatedPages( 0 )
	, gpuAllocatedPages( 0 )
	, activeTileCount( 0 )
	, lruCounter( 0 )
	, tableDirty( false )
	, tableDirtyMin( ( int )WORLD_SPLAT_TABLE_ELEMENTS )
	, tableDirtyMax( 0 )
	, pendingGpuClear( false )
	, headerUploaded( false )
	, lastRenderOrigin( 0.0, 0.0, 0.0 )
	, atlasImage( NULL )
	, totalUploadRects( 0 )
	, totalUploadBytes( 0 )
{
	totalSplatBounds.Clear();
	for( int i = 0; i < WORLD_SPLAT_MAX_PAGES_HARD; ++i )
	{
		pageData[i] = NULL;
		dirtyRects[i].x0 = WORLD_SPLAT_PAGE_SIZE;
		dirtyRects[i].y0 = WORLD_SPLAT_PAGE_SIZE;
		dirtyRects[i].x1 = 0;
		dirtyRects[i].y1 = 0;
		dirtyRects[i].dirty = false;
	}

	tableCpu.SetNum( ( int )WORLD_SPLAT_TABLE_ELEMENTS );
	memset( tableCpu.Ptr(), 0, tableCpu.Num() * sizeof( splatTileEntry_t ) );
	CreateSplatAtlasExt( this );
}

/*
================
idWorldSplatAtlas::~idWorldSplatAtlas
================
*/
idWorldSplatAtlas::~idWorldSplatAtlas()
{
	FreeGpuResources();
	DestroySplatAtlasExt( this );

	for( int i = 0; i < WORLD_SPLAT_MAX_PAGES_HARD; ++i )
	{
		if( pageData[i] != NULL )
		{
			Mem_Free( pageData[i] );
			pageData[i] = NULL;
		}
	}
}

/*
================
idWorldSplatAtlas::MaxPagesAllowed
================
*/
int idWorldSplatAtlas::MaxPagesAllowed() const
{
	return idMath::ClampInt( 1, WORLD_SPLAT_MAX_PAGES_HARD, r_worldSplatMaxPages.GetInteger() );
}

/*
================
idWorldSplatAtlas::FreeGpuResources
================
*/
void idWorldSplatAtlas::FreeGpuResources()
{
	SplatAtlasExt* ext = FindSplatAtlasExt( this );
	std::unique_lock<std::shared_mutex> rwLock( ext->rwMutex );
	if( atlasImage != NULL )
	{
		if( atlasImage->GetTextureHandle() != NULL )
		{
			backEnd.InvalidateWorldSplatBindings( atlasImage->GetTextureHandle() );
		}
		delete atlasImage;
		atlasImage = NULL;
	}
	if( tileTableBuffer )
	{
		backEnd.InvalidateWorldSplatBindings( tileTableBuffer.Get() );
		tileTableBuffer.Reset();
	}
	gpuAllocatedPages = 0;
	pendingGpuClear = false;
	headerUploaded = false;
	hasPendingGpuWork.store( false, std::memory_order_release );
}

/*
================
idWorldSplatAtlas::MarkTableRangeDirty
================
*/
void idWorldSplatAtlas::MarkTableRangeDirty( int firstIdx, int endIdx )
{
	firstIdx = idMath::ClampInt( 0, ( int )WORLD_SPLAT_TABLE_ELEMENTS, firstIdx );
	endIdx = idMath::ClampInt( 0, ( int )WORLD_SPLAT_TABLE_ELEMENTS, endIdx );
	if( endIdx <= firstIdx )
	{
		return;
	}
	if( !tableDirty )
	{
		tableDirtyMin = firstIdx;
		tableDirtyMax = endIdx;
		tableDirty = true;
	}
	else
	{
		tableDirtyMin = Min( tableDirtyMin, firstIdx );
		tableDirtyMax = Max( tableDirtyMax, endIdx );
	}
	hasPendingGpuWork.store( true, std::memory_order_release );
}

/*
================
idWorldSplatAtlas::ClearInternal
Caller must hold mutex.
================
*/
void idWorldSplatAtlas::ClearInternal( idRenderWorldLocal* world )
{
	const bool hadGpuState = ( gpuAllocatedPages > 0 ) || ( tileTableBuffer != nullptr );
	for( int p = 0; p < allocatedPages; ++p )
	{
		if( pageData[p] != NULL )
		{
			memset( pageData[p], 0, WORLD_SPLAT_PAGE_SIZE * WORLD_SPLAT_PAGE_SIZE );
		}
		if( hadGpuState )
		{
			// OA-08/OB-08: mark allocated pages dirty so pre-clear GPU texels can NEVER reappear on slot reuse
			dirtyRects[p].x0 = 0;
			dirtyRects[p].y0 = 0;
			dirtyRects[p].x1 = WORLD_SPLAT_PAGE_SIZE;
			dirtyRects[p].y1 = WORLD_SPLAT_PAGE_SIZE;
			dirtyRects[p].dirty = true;
		}
		else
		{
			dirtyRects[p].x0 = WORLD_SPLAT_PAGE_SIZE;
			dirtyRects[p].y0 = WORLD_SPLAT_PAGE_SIZE;
			dirtyRects[p].x1 = 0;
			dirtyRects[p].y1 = 0;
			dirtyRects[p].dirty = false;
		}
	}

	for( int i = 0; i < tiles.Num(); ++i )
	{
		tiles[i].occupied = false;
		tiles[i].tableBucket = -1;
	}
	ExtClearActiveSlots( FindSplatAtlasExt( this ) );

	activeTileCount = 0;
	totalActiveTiles.store( 0, std::memory_order_release );
	lruCounter = 0;
	areaSplats.SetNum( 0 );
	totalSplatBounds.Clear();
	memset( tableCpu.Ptr(), 0, tableCpu.Num() * sizeof( splatTileEntry_t ) );
	tableDirty = false;
	tableDirtyMin = ( int )WORLD_SPLAT_TABLE_ELEMENTS;
	tableDirtyMax = 0;
	if( hadGpuState )
	{
		MarkTableRangeDirty( 0, ( int )WORLD_SPLAT_TABLE_ELEMENTS );
		pendingGpuClear = true;
	}
	else
	{
		pendingGpuClear = false;
		hasPendingGpuWork.store( false, std::memory_order_release );
	}
	headerUploaded = false;

	if( world != NULL && world->portalAreas != NULL )
	{
		for( int a = 0; a < world->numPortalAreas; ++a )
		{
			world->portalAreas[a].areaHasSplats = false;
		}
	}
}

/*
================
idWorldSplatAtlas::Clear
================
*/
void idWorldSplatAtlas::Clear( idRenderWorldLocal* world )
{
	SplatAtlasExt* ext = FindSplatAtlasExt( this );
	std::unique_lock<std::shared_mutex> rwLock( ext->rwMutex );
	ClearInternal( world );
}

/*
================
idWorldSplatAtlas::GrowPagePool
Grows geometrically (0 -> 2 -> 4 -> 8 -> 16) up to MaxPagesAllowed() to avoid 1-page reallocation churn.
================
*/
bool idWorldSplatAtlas::GrowPagePool( int minPages )
{
	const int maxPages = MaxPagesAllowed();
	int desiredPages = allocatedPages;
	if( desiredPages < minPages )
	{
		if( desiredPages <= 0 )
		{
			desiredPages = Max( minPages, Min( maxPages, 2 ) );
		}
		else
		{
			desiredPages = Max( minPages, Min( maxPages, desiredPages * 2 ) );
		}
	}
	const int targetPages = Min( maxPages, desiredPages );
	if( targetPages <= allocatedPages )
	{
		return allocatedPages >= minPages;
	}

	for( int p = allocatedPages; p < targetPages; ++p )
	{
		pageData[p] = ( byte* )Mem_ClearedAlloc( WORLD_SPLAT_PAGE_SIZE * WORLD_SPLAT_PAGE_SIZE, TAG_RENDER );
		dirtyRects[p].x0 = 0;
		dirtyRects[p].y0 = 0;
		dirtyRects[p].x1 = WORLD_SPLAT_PAGE_SIZE;
		dirtyRects[p].y1 = WORLD_SPLAT_PAGE_SIZE;
		dirtyRects[p].dirty = true;
	}

	const int oldTiles = tiles.Num();
	const int newTiles = targetPages * WORLD_SPLAT_TILES_PER_PAGE;
	tiles.SetNum( newTiles );
	for( int i = oldTiles; i < newTiles; ++i )
	{
		memset( &tiles[i], 0, sizeof( tiles[i] ) );
		tiles[i].tableBucket = -1;
	}
	SplatAtlasExt* ext = FindSplatAtlasExt( this );
	ExtEnsureSlotCapacity( ext, newTiles );

	allocatedPages = targetPages;
	if( ext != NULL )
	{
		ext->atomicAllocatedPages.store( allocatedPages, std::memory_order_release );
	}
	return true;
}

/*
================
idWorldSplatAtlas::MarkPageDirty
================
*/
void idWorldSplatAtlas::MarkPageDirty( int page, int x0, int y0, int x1, int y1 )
{
	if( page < 0 || page >= allocatedPages )
	{
		return;
	}
	x0 = idMath::ClampInt( 0, WORLD_SPLAT_PAGE_SIZE, x0 );
	y0 = idMath::ClampInt( 0, WORLD_SPLAT_PAGE_SIZE, y0 );
	x1 = idMath::ClampInt( 0, WORLD_SPLAT_PAGE_SIZE, x1 );
	y1 = idMath::ClampInt( 0, WORLD_SPLAT_PAGE_SIZE, y1 );
	if( x1 <= x0 || y1 <= y0 )
	{
		return;
	}

	dirtyRect_t& dr = dirtyRects[page];
	if( !dr.dirty )
	{
		dr.x0 = x0;
		dr.y0 = y0;
		dr.x1 = x1;
		dr.y1 = y1;
		dr.dirty = true;
	}
	else
	{
		dr.x0 = Min( dr.x0, x0 );
		dr.y0 = Min( dr.y0, y0 );
		dr.x1 = Max( dr.x1, x1 );
		dr.y1 = Max( dr.y1, y1 );
	}
	hasPendingGpuWork.store( true, std::memory_order_release );
}

/*
================
idWorldSplatAtlas::ClearTilePixels
================
*/
void idWorldSplatAtlas::ClearTilePixels( int slotIndex )
{
	int page, slotX, slotY, baseX, baseY;
	SlotIndexToCoords( slotIndex, page, slotX, slotY, baseX, baseY );
	if( page < 0 || page >= allocatedPages || pageData[page] == NULL )
	{
		return;
	}
	byte* pageBuf = pageData[page];
	for( int row = 0; row < WORLD_SPLAT_TILE_STRIDE; ++row )
	{
		memset( pageBuf + ( baseY + row ) * WORLD_SPLAT_PAGE_SIZE + baseX, 0, WORLD_SPLAT_TILE_STRIDE );
	}
	MarkPageDirty( page, baseX, baseY, baseX + WORLD_SPLAT_TILE_STRIDE, baseY + WORLD_SPLAT_TILE_STRIDE );
}

/*
================
idWorldSplatAtlas::InsertIntoHashTable
================
*/
bool idWorldSplatAtlas::InsertIntoHashTable( int slotIndex )
{
	tileSlot_t& tile = tiles[slotIndex];
	int page, slotX, slotY, baseX, baseY;
	SlotIndexToCoords( slotIndex, page, slotX, slotY, baseX, baseY );

	const uint32 startBucket = WorldSplatHashKey( tile.uTile, tile.vTile, tile.axis6 ) & WORLD_SPLAT_TABLE_MASK;
	for( uint32 step = 0u; step < WORLD_SPLAT_MAX_PROBE; ++step )
	{
		const uint32 bucket = ( startBucket + step ) & WORLD_SPLAT_TABLE_MASK;
		splatTileEntry_t& entry = tableCpu[1u + bucket];
		if( ( entry.packedMeta & ( 1u << 16u ) ) == 0u )
		{
			entry.uTile = tile.uTile;
			entry.vTile = tile.vTile;
			entry.packedMeta = PackTileMeta( tile.axis6, page, slotX, slotY );
			entry.n0 = tile.n0;
			entry.dz_du = tile.dz_du;
			entry.dz_dv = tile.dz_dv;
			entry.areaHint = ( tile.areaHint >= 0 ) ? ( uint32 )tile.areaHint : 0xFFFFFFFFu;
			entry.pad = 0u;
			tile.tableBucket = ( int32 )bucket;
			MarkTableRangeDirty( ( int )( 1u + bucket ), ( int )( 2u + bucket ) );
			return true;
		}
	}
	return false;
}

/*
================
idWorldSplatAtlas::RebuildHashTable
================
*/
void idWorldSplatAtlas::RebuildHashTable()
{
	// Keep header[0] zeroed/refreshed; clear buckets [1..8192]
	memset( tableCpu.Ptr() + 1, 0, WORLD_SPLAT_TABLE_BUCKETS * sizeof( splatTileEntry_t ) );

	SplatAtlasExt* ext = FindSplatAtlasExt( this );
	if( ext != NULL )
	{
		for( int k = ext->activeSlots.Num() - 1; k >= 0; --k )
		{
			const int i = ext->activeSlots[k];
			if( i < 0 || i >= tiles.Num() || !tiles[i].occupied )
			{
				ExtUntrackActiveSlot( ext, i );
				continue;
			}
			tiles[i].tableBucket = -1;
			if( !InsertIntoHashTable( i ) )
			{
				// Probe overflow (extremely unlikely at <=44% load factor): drop tile cleanly
				tiles[i].occupied = false;
				ExtUntrackActiveSlot( ext, i );
				activeTileCount = Max( 0, activeTileCount - 1 );
			}
		}
	}
	else
	{
		for( int i = 0; i < tiles.Num(); ++i )
		{
			tiles[i].tableBucket = -1;
			if( !tiles[i].occupied )
			{
				continue;
			}
			if( !InsertIntoHashTable( i ) )
			{
				tiles[i].occupied = false;
				activeTileCount = Max( 0, activeTileCount - 1 );
			}
		}
	}
	totalActiveTiles.store( activeTileCount, std::memory_order_release );
	MarkTableRangeDirty( 0, ( int )WORLD_SPLAT_TABLE_ELEMENTS );
}

/*
================
idWorldSplatAtlas::FindMatchingTile
Matches BOTH (uTile, vTile, axis6) AND |sampleN - plane(uLocal, vLocal)| <= 8.0f.
================
*/
int idWorldSplatAtlas::FindMatchingTile( int32 uTile, int32 vTile, uint32 axis6, float sampleULocal, float sampleVLocal, float sampleN ) const
{
	if( activeTileCount <= 0 )
	{
		return -1;
	}

	const uint32 startBucket = WorldSplatHashKey( uTile, vTile, axis6 ) & WORLD_SPLAT_TABLE_MASK;
	int bestSlot = -1;
	float bestErr = WORLD_SPLAT_PLANE_TOLERANCE + 1.0f;

	for( uint32 step = 0u; step < WORLD_SPLAT_MAX_PROBE; ++step )
	{
		const uint32 bucket = ( startBucket + step ) & WORLD_SPLAT_TABLE_MASK;
		const splatTileEntry_t& entry = tableCpu[1u + bucket];
		if( ( entry.packedMeta & ( 1u << 16u ) ) == 0u )
		{
			break;
		}
		if( entry.uTile != uTile || entry.vTile != vTile || ( entry.packedMeta & 7u ) != axis6 )
		{
			continue;
		}
		const float planeN = entry.n0 + entry.dz_du * sampleULocal + entry.dz_dv * sampleVLocal;
		const float err = idMath::Fabs( sampleN - planeN );
		if( err <= WORLD_SPLAT_PLANE_TOLERANCE && err < bestErr )
		{
			const int page = ( int )( ( entry.packedMeta >> 3u ) & 31u );
			const int slotX = ( int )( ( entry.packedMeta >> 8u ) & 15u );
			const int slotY = ( int )( ( entry.packedMeta >> 12u ) & 15u );
			const int slotIndex = page * WORLD_SPLAT_TILES_PER_PAGE + slotY * WORLD_SPLAT_SLOTS_PER_AXIS + slotX;
			if( slotIndex >= 0 && slotIndex < tiles.Num() && tiles[slotIndex].occupied
					&& tiles[slotIndex].uTile == uTile && tiles[slotIndex].vTile == vTile && tiles[slotIndex].axis6 == axis6 )
			{
				bestErr = err;
				bestSlot = slotIndex;
			}
		}
	}

	return bestSlot;
}

/*
================
idWorldSplatAtlas::AllocateTileSlot
================
*/
int idWorldSplatAtlas::AllocateTileSlot( int32 uTile, int32 vTile, uint32 axis6, float n0, float dz_du, float dz_dv, int32 areaHint, bool deferHashRebuild, bool& outEvicted )
{
	outEvicted = false;
	const int maxPages = MaxPagesAllowed();
	const int maxSlots = maxPages * WORLD_SPLAT_TILES_PER_PAGE;

	int freeSlot = -1;
	const int currentCap = Min( tiles.Num(), maxSlots );
	for( int i = 0; i < currentCap; ++i )
	{
		if( !tiles[i].occupied )
		{
			freeSlot = i;
			break;
		}
	}

	// Grow page pool lazily if no free slot yet and below r_worldSplatMaxPages
	if( freeSlot < 0 && allocatedPages < maxPages )
	{
		const int oldCap = tiles.Num();
		if( GrowPagePool( allocatedPages + 1 ) )
		{
			freeSlot = oldCap;
		}
	}

	SplatAtlasExt* ext = FindSplatAtlasExt( this );
	bool evicted = false;

	// P2 3A-P2-3: if r_worldSplatMaxPages was lowered at runtime, evict any stranded tiles >= maxSlots
	if( ext != NULL && tiles.Num() > maxSlots )
	{
		bool trimmedAny = false;
		for( int k = ext->activeSlots.Num() - 1; k >= 0; --k )
		{
			const int sIdx = ext->activeSlots[k];
			if( sIdx >= maxSlots && sIdx < tiles.Num() && tiles[sIdx].occupied )
			{
				if( deferHashRebuild && tiles[sIdx].tableBucket >= 0 && tiles[sIdx].tableBucket < ( int )WORLD_SPLAT_TABLE_BUCKETS )
				{
					splatTileEntry_t& tomb = tableCpu[1u + ( uint32 )tiles[sIdx].tableBucket];
					tomb.uTile = INT32_MIN;
					tomb.vTile = INT32_MIN;
					tomb.packedMeta = ( 1u << 16u ) | 7u;
				}
				ClearTilePixels( sIdx );
				tiles[sIdx].occupied = false;
				tiles[sIdx].tableBucket = -1;
				ExtUntrackActiveSlot( ext, sIdx );
				activeTileCount = Max( 0, activeTileCount - 1 );
				trimmedAny = true;
			}
		}
		if( trimmedAny )
		{
			evicted = true;
		}
	}

	if( freeSlot < 0 )
	{
		// Evict oldest LRU slot within allowed page cap
		uint32 oldestStamp = 0xFFFFFFFFu;
		for( int i = 0; i < currentCap; ++i )
		{
			if( tiles[i].occupied && tiles[i].lruStamp <= oldestStamp )
			{
				oldestStamp = tiles[i].lruStamp;
				freeSlot = i;
			}
		}
		if( freeSlot < 0 )
		{
			return -1;
		}
		if( deferHashRebuild && tiles[freeSlot].tableBucket >= 0 && tiles[freeSlot].tableBucket < ( int )WORLD_SPLAT_TABLE_BUCKETS )
		{
			// Leave an inert tombstone (bit 16 set, axis6=7 invalid) so open-addressing probe chains stay intact until coalesced rebuild
			splatTileEntry_t& tomb = tableCpu[1u + ( uint32 )tiles[freeSlot].tableBucket];
			tomb.uTile = INT32_MIN;
			tomb.vTile = INT32_MIN;
			tomb.packedMeta = ( 1u << 16u ) | 7u;
		}
		tiles[freeSlot].occupied = false;
		tiles[freeSlot].tableBucket = -1;
		ExtUntrackActiveSlot( ext, freeSlot );
		activeTileCount = Max( 0, activeTileCount - 1 );
		evicted = true;
	}

	// OA-08/OB-08: ALWAYS clear CPU pixels and dirty the full tile rect on every new/reused slot
	ClearTilePixels( freeSlot );

	tileSlot_t& tile = tiles[freeSlot];
	tile.occupied = true;
	tile.uTile = uTile;
	tile.vTile = vTile;
	tile.axis6 = axis6;
	tile.n0 = n0;
	tile.dz_du = dz_du;
	tile.dz_dv = dz_dv;
	tile.areaHint = areaHint;
	tile.lruStamp = ++lruCounter;
	tile.tableBucket = -1;
	tile.worldBounds = ComputeTileWorldBounds( tile );
	ExtTrackActiveSlot( ext, freeSlot );
	activeTileCount++;
	totalActiveTiles.store( activeTileCount, std::memory_order_release );

	if( evicted )
	{
		outEvicted = true;
		if( !deferHashRebuild )
		{
			// Rebuild open-addressing chains cleanly after eviction so no probe chains ever break
			RebuildHashTable();
			return tile.occupied ? freeSlot : -1;
		}
		return freeSlot;
	}

	if( !InsertIntoHashTable( freeSlot ) )
	{
		tile.occupied = false;
		ExtUntrackActiveSlot( ext, freeSlot );
		activeTileCount = Max( 0, activeTileCount - 1 );
		totalActiveTiles.store( activeTileCount, std::memory_order_release );
		return -1;
	}

	return freeSlot;
}

/*
================
idWorldSplatAtlas::SyncTileGutters
1-texel border dilation + neighbor seam synchronization so GatherRed and meniscus gradients
are 100% seamless across adjacent 128u tiles with zero dark boundary fringes.
================
*/
void idWorldSplatAtlas::SyncTileGutters( int slotIndex )
{
	if( slotIndex < 0 || slotIndex >= tiles.Num() || !tiles[slotIndex].occupied )
	{
		return;
	}

	const tileSlot_t& t = tiles[slotIndex];
	int page, slotX, slotY, baseX, baseY;
	SlotIndexToCoords( slotIndex, page, slotX, slotY, baseX, baseY );
	byte* buf = pageData[page];
	if( buf == NULL )
	{
		return;
	}

	// Step 1: Clamp-duplicate own interior edges into 1-texel gutter (default when no matching neighbor exists)
	for( int i = 0; i < WORLD_SPLAT_TILE_INNER; ++i )
	{
		// Top & bottom gutters (gy = 0, gy = 65)
		buf[( baseY + 0 ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 1 + i )] =
			buf[( baseY + 1 ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 1 + i )];
		buf[( baseY + 65 ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 1 + i )] =
			buf[( baseY + 64 ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 1 + i )];

		// Left & right gutters (gx = 0, gx = 65)
		buf[( baseY + 1 + i ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 0 )] =
			buf[( baseY + 1 + i ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 1 )];
		buf[( baseY + 1 + i ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 65 )] =
			buf[( baseY + 1 + i ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 64 )];
	}
	// 4 corners
	buf[( baseY + 0 ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 0 )]   = buf[( baseY + 1 ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 1 )];
	buf[( baseY + 0 ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 65 )]  = buf[( baseY + 1 ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 64 )];
	buf[( baseY + 65 ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 0 )]  = buf[( baseY + 64 ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 1 )];
	buf[( baseY + 65 ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 65 )] = buf[( baseY + 64 ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 64 )];

	// Step 2: Sync with 4 cardinal neighbors that share a continuous plane along the shared edge
	const float halfW = WORLD_SPLAT_TILE_WORLD_SIZE * 0.5f;

	// -U neighbor (uTile - 1, vTile): shared edge is this uLocal=0 <-> neighbor uLocal=128
	{
		const float edgeN = t.n0 + t.dz_dv * halfW;
		const int nSlot = FindMatchingTile( t.uTile - 1, t.vTile, t.axis6, WORLD_SPLAT_TILE_WORLD_SIZE, halfW, edgeN );
		if( nSlot >= 0 )
		{
			int np, nsx, nsy, nbx, nby;
			SlotIndexToCoords( nSlot, np, nsx, nsy, nbx, nby );
			byte* nbuf = pageData[np];
			for( int y = 0; y < WORLD_SPLAT_TILE_INNER; ++y )
			{
				buf[( baseY + 1 + y ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 0 )] =
					nbuf[( nby + 1 + y ) * WORLD_SPLAT_PAGE_SIZE + ( nbx + 64 )];
				nbuf[( nby + 1 + y ) * WORLD_SPLAT_PAGE_SIZE + ( nbx + 65 )] =
					buf[( baseY + 1 + y ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 1 )];
			}
			MarkPageDirty( np, nbx + 65, nby, nbx + 66, nby + WORLD_SPLAT_TILE_STRIDE );
		}
	}
	// +U neighbor (uTile + 1, vTile): shared edge is this uLocal=128 <-> neighbor uLocal=0
	{
		const float edgeN = t.n0 + t.dz_du * WORLD_SPLAT_TILE_WORLD_SIZE + t.dz_dv * halfW;
		const int nSlot = FindMatchingTile( t.uTile + 1, t.vTile, t.axis6, 0.0f, halfW, edgeN );
		if( nSlot >= 0 )
		{
			int np, nsx, nsy, nbx, nby;
			SlotIndexToCoords( nSlot, np, nsx, nsy, nbx, nby );
			byte* nbuf = pageData[np];
			for( int y = 0; y < WORLD_SPLAT_TILE_INNER; ++y )
			{
				buf[( baseY + 1 + y ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 65 )] =
					nbuf[( nby + 1 + y ) * WORLD_SPLAT_PAGE_SIZE + ( nbx + 1 )];
				nbuf[( nby + 1 + y ) * WORLD_SPLAT_PAGE_SIZE + ( nbx + 0 )] =
					buf[( baseY + 1 + y ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 64 )];
			}
			MarkPageDirty( np, nbx, nby, nbx + 1, nby + WORLD_SPLAT_TILE_STRIDE );
		}
	}
	// -V neighbor (uTile, vTile - 1): shared edge is this vLocal=0 <-> neighbor vLocal=128
	{
		const float edgeN = t.n0 + t.dz_du * halfW;
		const int nSlot = FindMatchingTile( t.uTile, t.vTile - 1, t.axis6, halfW, WORLD_SPLAT_TILE_WORLD_SIZE, edgeN );
		if( nSlot >= 0 )
		{
			int np, nsx, nsy, nbx, nby;
			SlotIndexToCoords( nSlot, np, nsx, nsy, nbx, nby );
			byte* nbuf = pageData[np];
			for( int x = 0; x < WORLD_SPLAT_TILE_INNER; ++x )
			{
				buf[( baseY + 0 ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 1 + x )] =
					nbuf[( nby + 64 ) * WORLD_SPLAT_PAGE_SIZE + ( nbx + 1 + x )];
				nbuf[( nby + 65 ) * WORLD_SPLAT_PAGE_SIZE + ( nbx + 1 + x )] =
					buf[( baseY + 1 ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 1 + x )];
			}
			MarkPageDirty( np, nbx, nby + 65, nbx + WORLD_SPLAT_TILE_STRIDE, nby + 66 );
		}
	}
	// +V neighbor (uTile, vTile + 1): shared edge is this vLocal=128 <-> neighbor vLocal=0
	{
		const float edgeN = t.n0 + t.dz_du * halfW + t.dz_dv * WORLD_SPLAT_TILE_WORLD_SIZE;
		const int nSlot = FindMatchingTile( t.uTile, t.vTile + 1, t.axis6, halfW, 0.0f, edgeN );
		if( nSlot >= 0 )
		{
			int np, nsx, nsy, nbx, nby;
			SlotIndexToCoords( nSlot, np, nsx, nsy, nbx, nby );
			byte* nbuf = pageData[np];
			for( int x = 0; x < WORLD_SPLAT_TILE_INNER; ++x )
			{
				buf[( baseY + 65 ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 1 + x )] =
					nbuf[( nby + 1 ) * WORLD_SPLAT_PAGE_SIZE + ( nbx + 1 + x )];
				nbuf[( nby + 0 ) * WORLD_SPLAT_PAGE_SIZE + ( nbx + 1 + x )] =
					buf[( baseY + 64 ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + 1 + x )];
			}
			MarkPageDirty( np, nbx, nby, nbx + WORLD_SPLAT_TILE_STRIDE, nby + 1 );
		}
	}

	// Step 3: Sync 4 diagonal corners when diagonal neighbors exist
	static const int diagOff[4][2] = { { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, 1 } };
	for( int c = 0; c < 4; ++c )
	{
		const int du = diagOff[c][0];
		const int dv = diagOff[c][1];
		const float thisU = ( du < 0 ) ? 0.0f : WORLD_SPLAT_TILE_WORLD_SIZE;
		const float thisV = ( dv < 0 ) ? 0.0f : WORLD_SPLAT_TILE_WORLD_SIZE;
		const float nbrU  = ( du < 0 ) ? WORLD_SPLAT_TILE_WORLD_SIZE : 0.0f;
		const float nbrV  = ( dv < 0 ) ? WORLD_SPLAT_TILE_WORLD_SIZE : 0.0f;
		const float cornerN = t.n0 + t.dz_du * thisU + t.dz_dv * thisV;
		const int nSlot = FindMatchingTile( t.uTile + du, t.vTile + dv, t.axis6, nbrU, nbrV, cornerN );
		if( nSlot >= 0 )
		{
			int np, nsx, nsy, nbx, nby;
			SlotIndexToCoords( nSlot, np, nsx, nsy, nbx, nby );
			byte* nbuf = pageData[np];
			const int thisGx = ( du < 0 ) ? 0 : 65;
			const int thisGy = ( dv < 0 ) ? 0 : 65;
			const int thisIx = ( du < 0 ) ? 1 : 64;
			const int thisIy = ( dv < 0 ) ? 1 : 64;
			const int nbrGx  = ( du < 0 ) ? 65 : 0;
			const int nbrGy  = ( dv < 0 ) ? 65 : 0;
			const int nbrIx  = ( du < 0 ) ? 64 : 1;
			const int nbrIy  = ( dv < 0 ) ? 64 : 1;
			buf[( baseY + thisGy ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + thisGx )] =
				nbuf[( nby + nbrIy ) * WORLD_SPLAT_PAGE_SIZE + ( nbx + nbrIx )];
			nbuf[( nby + nbrGy ) * WORLD_SPLAT_PAGE_SIZE + ( nbx + nbrGx )] =
				buf[( baseY + thisIy ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + thisIx )];
			MarkPageDirty( np, nbx + nbrGx, nby + nbrGy, nbx + nbrGx + 1, nby + nbrGy + 1 );
		}
	}

	MarkPageDirty( page, baseX, baseY, baseX + WORLD_SPLAT_TILE_STRIDE, baseY + WORLD_SPLAT_TILE_STRIDE );
}

/*
================
idWorldSplatAtlas::ComputeTileWorldBounds
================
*/
idBounds idWorldSplatAtlas::ComputeTileWorldBounds( const tileSlot_t& tile ) const
{
	const float u0 = ( float )tile.uTile * WORLD_SPLAT_TILE_WORLD_SIZE;
	const float v0 = ( float )tile.vTile * WORLD_SPLAT_TILE_WORLD_SIZE;
	idBounds b;
	b.Clear();
	for( int cu = 0; cu <= 1; ++cu )
	{
		for( int cv = 0; cv <= 1; ++cv )
		{
			const float lu = cu ? WORLD_SPLAT_TILE_WORLD_SIZE : 0.0f;
			const float lv = cv ? WORLD_SPLAT_TILE_WORLD_SIZE : 0.0f;
			const float nVal = tile.n0 + tile.dz_du * lu + tile.dz_dv * lv;
			b.AddPoint( WorldSplatUnprojectCoords( u0 + lu, v0 + lv, nVal - WORLD_SPLAT_PLANE_TOLERANCE, tile.axis6 ) );
			b.AddPoint( WorldSplatUnprojectCoords( u0 + lu, v0 + lv, nVal + WORLD_SPLAT_PLANE_TOLERANCE, tile.axis6 ) );
		}
	}
	return b;
}

/*
================
idWorldSplatAtlas::AddTileToAreaBounds
================
*/
void idWorldSplatAtlas::AddTileToAreaBounds( idRenderWorldLocal* world, const tileSlot_t& tile )
{
	totalSplatBounds.AddBounds( tile.worldBounds );

	if( world == NULL || world->portalAreas == NULL || world->numPortalAreas <= 0 )
	{
		return;
	}

	if( areaSplats.Num() != world->numPortalAreas )
	{
		const int oldNum = areaSplats.Num();
		areaSplats.SetNum( world->numPortalAreas );
		for( int a = oldNum; a < world->numPortalAreas; ++a )
		{
			areaSplats[a].tileCount = 0;
			areaSplats[a].bounds.Clear();
		}
	}

	// Cache BSP areas once per tile slot so RebuildAreaSplatBounds on eviction performs 0 BSP traversals.
	SplatAtlasExt* ext = FindSplatAtlasExt( this );
	const int slotIdx = ( tiles.Num() > 0 && &tile >= tiles.Ptr() && &tile < tiles.Ptr() + tiles.Num() )
						? ( int )( &tile - tiles.Ptr() )
						: -1;
	SplatTileAreaCache* cache = ( ext != NULL && slotIdx >= 0 && slotIdx < ext->tileAreas.Num() ) ? &ext->tileAreas[slotIdx] : NULL;
	if( cache != NULL && cache->count >= 0 )
	{
		for( int i = 0; i < cache->count; ++i )
		{
			const int a = cache->areas[i];
			if( a >= 0 && a < world->numPortalAreas )
			{
				areaSplats[a].tileCount++;
				areaSplats[a].bounds.AddBounds( tile.worldBounds );
				world->portalAreas[a].areaHasSplats = true;
			}
		}
		return;
	}

	int areas[64];
	const int numAreas = world->BoundsInAreas( tile.worldBounds, areas, 64 );
	bool cacheOverflow = false;
	if( cache != NULL )
	{
		cache->count = 0;
	}
	bool addedFallback = false;
	for( int i = 0; i < numAreas; ++i )
	{
		const int a = areas[i];
		if( a >= 0 && a < world->numPortalAreas )
		{
			areaSplats[a].tileCount++;
			areaSplats[a].bounds.AddBounds( tile.worldBounds );
			world->portalAreas[a].areaHasSplats = true;
			if( cache != NULL && !cacheOverflow )
			{
				if( cache->count < SPLAT_TILE_AREA_CACHE_CAP )
				{
					cache->areas[cache->count++] = a;
				}
				else
				{
					cacheOverflow = true;
				}
			}
			if( a == tile.areaHint )
			{
				addedFallback = true;
			}
		}
	}
	if( !addedFallback && tile.areaHint >= 0 && tile.areaHint < world->numPortalAreas )
	{
		areaSplats[tile.areaHint].tileCount++;
		areaSplats[tile.areaHint].bounds.AddBounds( tile.worldBounds );
		world->portalAreas[tile.areaHint].areaHasSplats = true;
		if( cache != NULL && !cacheOverflow )
		{
			if( cache->count < SPLAT_TILE_AREA_CACHE_CAP )
			{
				cache->areas[cache->count++] = tile.areaHint;
			}
			else
			{
				cacheOverflow = true;
			}
		}
	}
	if( cache != NULL && cacheOverflow )
	{
		cache->count = -1;
	}
}

/*
================
idWorldSplatAtlas::RebuildAreaSplatBounds
Recomputes exact per-area tile counts, bounds, totalSplatBounds, and areaHasSplats using per-tile cached areas
(eliminating 3,600 BSP BoundsInAreas() traversals per eviction).
================
*/
void idWorldSplatAtlas::RebuildAreaSplatBounds( idRenderWorldLocal* world )
{
	totalSplatBounds.Clear();
	if( world != NULL && world->portalAreas != NULL && world->numPortalAreas > 0 )
	{
		areaSplats.SetNum( world->numPortalAreas );
		for( int a = 0; a < world->numPortalAreas; ++a )
		{
			areaSplats[a].tileCount = 0;
			areaSplats[a].bounds.Clear();
			world->portalAreas[a].areaHasSplats = false;
		}
	}
	else
	{
		areaSplats.SetNum( 0 );
	}

	SplatAtlasExt* ext = FindSplatAtlasExt( this );
	if( ext != NULL )
	{
		for( int k = 0; k < ext->activeSlots.Num(); ++k )
		{
			const int i = ext->activeSlots[k];
			if( i >= 0 && i < tiles.Num() && tiles[i].occupied )
			{
				AddTileToAreaBounds( world, tiles[i] );
			}
		}
	}
	else
	{
		for( int i = 0; i < tiles.Num(); ++i )
		{
			if( tiles[i].occupied )
			{
				AddTileToAreaBounds( world, tiles[i] );
			}
		}
	}
}

/*
================
idWorldSplatAtlas::BoundsTouchWorldSplats
================
*/
bool idWorldSplatAtlas::BoundsTouchWorldSplats( int areaIndex, const idBounds& worldBounds ) const
{
	if( totalActiveTiles.load( std::memory_order_acquire ) <= 0 || worldBounds.IsCleared() )
	{
		return false;
	}

	SplatAtlasExt* ext = FindSplatAtlasExt( this );
	std::shared_lock<std::shared_mutex> rwLock( ext->rwMutex );
	if( activeTileCount <= 0 || totalSplatBounds.IsCleared() || !totalSplatBounds.IntersectsBounds( worldBounds ) )
	{
		return false;
	}
	if( areaIndex >= 0 && areaIndex < areaSplats.Num() )
	{
		if( areaSplats[areaIndex].tileCount <= 0 || !areaSplats[areaIndex].bounds.IntersectsBounds( worldBounds ) )
		{
			return false;
		}
	}
	// When few tiles are active (e.g. localized combat in a large room), test exact tile AABBs
	// via the compact activeSlots list (<= 48 iterations instead of scanning all 3,600 slots).
	if( activeTileCount <= 48 )
	{
		for( int k = 0; k < ext->activeSlots.Num(); ++k )
		{
			const int i = ext->activeSlots[k];
			if( i >= 0 && i < tiles.Num() && tiles[i].occupied && tiles[i].worldBounds.IntersectsBounds( worldBounds ) )
			{
				return true;
			}
		}
		return false;
	}
	return true;
}

/*
================
idWorldSplatAtlas::ProjectSplat
Traces against world geometry along dir (or reverse short trace if origin is already on surface)
and rasterizes an organic splat into the sparse world-space atlas.
================
*/
bool idWorldSplatAtlas::ProjectSplat( idRenderWorldLocal* world, const idVec3& origin, const idVec3& dir, float radius, byte splatType, float strength )
{
	if( !r_worldSplatAtlas.GetBool() || world == NULL
			|| !R_SplatFiniteVec3( origin ) || !R_SplatFiniteVec3( dir )
			|| !std::isfinite( radius ) || !std::isfinite( strength )
			|| radius <= 0.5f || splatType == 0 || splatType > 7 || strength <= 0.0f )
	{
		return false;
	}

	idVec3 rayDir = dir;
	if( rayDir.Normalize() < 1e-5f )
	{
		rayDir.Set( 0.0f, 0.0f, -1.0f );
	}

	modelTrace_t hit;
	const float traceDist = Max( radius * 2.0f, 48.0f );
	if( world->Trace( hit, origin - rayDir * 2.0f, origin + rayDir * traceDist, 0.0f, true, true ) )
	{
		return ProjectSplatOnSurface( world, hit.point, hit.normal, rayDir, radius, splatType, strength );
	}

	// Fallback if caller passed (hitPoint, outwardNormal) directly
	if( world->Trace( hit, origin + rayDir * 2.0f, origin - rayDir * 8.0f, 0.0f, true, true ) )
	{
		return ProjectSplatOnSurface( world, hit.point, hit.normal, vec3_origin, radius, splatType, strength );
	}

	return false;
}

/*
================
idWorldSplatAtlas::ProjectSplatOnSurface
================
*/
bool idWorldSplatAtlas::ProjectSplatOnSurface( idRenderWorldLocal* world, const idVec3& hitPoint, const idVec3& hitNormal, const idVec3& streakDir, float radius, byte splatType, float strength )
{
	if( !r_worldSplatAtlas.GetBool() || world == NULL
			|| !R_SplatFiniteVec3( hitPoint ) || !R_SplatFiniteVec3( hitNormal )
			|| !std::isfinite( radius ) || !std::isfinite( strength )
			|| radius <= 0.5f || splatType == 0 || splatType > 7 || strength <= 0.0f )
	{
		return false;
	}

	const idVec3 safeStreakDir = R_SplatFiniteVec3( streakDir ) ? streakDir : vec3_origin;

	idVec3 N = hitNormal;
	if( N.Normalize() < 1e-5f )
	{
		return false;
	}

	const uint32 axis6 = WorldSplatDominantAxis6( N );
	float hitU, hitV, hitN;
	WorldSplatProjectCoords( hitPoint, axis6, hitU, hitV, hitN );

	// Fitted local surface plane slopes dz_du, dz_dv (bounded by [-1, 1] because axis6 is the dominant axis!)
	float nCompU, nCompV, nCompN;
	WorldSplatProjectCoords( N, axis6, nCompU, nCompV, nCompN );
	const float invCompN = ( idMath::Fabs( nCompN ) > 1e-4f ) ? ( -1.0f / nCompN ) : 0.0f;
	const float dz_du = idMath::ClampFloat( -1.0f, 1.0f, nCompU * invCompN );
	const float dz_dv = idMath::ClampFloat( -1.0f, 1.0f, nCompV * invCompN );

	// Directional streak elongation projected onto surface tangent plane
	idVec3 tangentStreak = safeStreakDir - N * ( safeStreakDir * N );
	float streakLen = tangentStreak.Normalize();
	float streakU = 1.0f, streakV = 0.0f;
	float stretchAlong = 1.0f;
	if( streakLen > 0.15f )
	{
		float su, sv, sn;
		WorldSplatProjectCoords( tangentStreak, axis6, su, sv, sn );
		const float uvLen = idMath::Sqrt( su * su + sv * sv );
		if( uvLen > 1e-4f )
		{
			streakU = su / uvLen;
			streakV = sv / uvLen;
			stretchAlong = idMath::ClampFloat( 1.0f, 1.85f, 1.0f + streakLen * 0.65f );
		}
	}

	const float effRadius = idMath::ClampFloat( 2.0f, 256.0f, radius );
	const float maxExtent = effRadius * stretchAlong * 1.33f;

	const int32 uTileMin = ( int32 )idMath::Floor( ( hitU - maxExtent ) / WORLD_SPLAT_TILE_WORLD_SIZE );
	const int32 uTileMax = ( int32 )idMath::Floor( ( hitU + maxExtent ) / WORLD_SPLAT_TILE_WORLD_SIZE );
	const int32 vTileMin = ( int32 )idMath::Floor( ( hitV - maxExtent ) / WORLD_SPLAT_TILE_WORLD_SIZE );
	const int32 vTileMax = ( int32 )idMath::Floor( ( hitV + maxExtent ) / WORLD_SPLAT_TILE_WORLD_SIZE );

	const int32 hitArea = world->PointInArea( hitPoint + N * 2.0f );
	const float clampedStrength = idMath::ClampFloat( 0.05f, 1.0f, strength );
	const uint32 splatSeed = ( ( uint32 )idMath::Ftoi( hitU * 13.0f ) * 73856093u ) ^ ( ( uint32 )idMath::Ftoi( hitV * 17.0f ) * 19349663u ) ^ ( ( uint32 )splatType * 83492791u );

	SplatAtlasExt* ext = FindSplatAtlasExt( this );
	std::unique_lock<std::shared_mutex> rwLock( ext->rwMutex );

	bool paintedAny = false;
	bool anyEvicted = false;
	// P2 3A-P2-3: if r_worldSplatMaxPages was shrunk since the last splat, evict tiles above the new cap
	{
		const int maxSlotsCap = MaxPagesAllowed() * WORLD_SPLAT_TILES_PER_PAGE;
		if( tiles.Num() > maxSlotsCap )
		{
			for( int k = ext->activeSlots.Num() - 1; k >= 0; --k )
			{
				const int sIdx = ext->activeSlots[k];
				if( sIdx >= maxSlotsCap && sIdx < tiles.Num() && tiles[sIdx].occupied )
				{
					ClearTilePixels( sIdx );
					tiles[sIdx].occupied = false;
					tiles[sIdx].tableBucket = -1;
					ExtUntrackActiveSlot( ext, sIdx );
					activeTileCount = Max( 0, activeTileCount - 1 );
					anyEvicted = true;
				}
			}
			if( anyEvicted )
			{
				totalActiveTiles.store( activeTileCount, std::memory_order_release );
				RebuildHashTable();
				RebuildAreaSplatBounds( world );
				if( activeTileCount <= 0 && ( gpuAllocatedPages > 0 || tileTableBuffer != nullptr ) )
				{
					pendingGpuClear = true;
					hasPendingGpuWork.store( true, std::memory_order_release );
				}
				anyEvicted = false;
			}
		}
	}
	idList<int, TAG_RENDER> touchedSlots;
	idList<int, TAG_RENDER> newlyAllocatedSlots;
	const float texelWorldSize = WORLD_SPLAT_TILE_WORLD_SIZE / ( float )WORLD_SPLAT_TILE_INNER; // 2.0u

	for( int32 vt = vTileMin; vt <= vTileMax; ++vt )
	{
		const float tileV0 = ( float )vt * WORLD_SPLAT_TILE_WORLD_SIZE;
		for( int32 ut = uTileMin; ut <= uTileMax; ++ut )
		{
			const float tileU0 = ( float )ut * WORLD_SPLAT_TILE_WORLD_SIZE;

			// Compute plane height at this tile's local origin (0, 0) from the hit point's plane
			const float tileN0 = hitN + dz_du * ( tileU0 - hitU ) + dz_dv * ( tileV0 - hitV );
			const float probeULocal = idMath::ClampFloat( 0.0f, WORLD_SPLAT_TILE_WORLD_SIZE, hitU - tileU0 );
			const float probeVLocal = idMath::ClampFloat( 0.0f, WORLD_SPLAT_TILE_WORLD_SIZE, hitV - tileV0 );
			const float probeN = tileN0 + dz_du * probeULocal + dz_dv * probeVLocal;

			// OA-08/OB-08: defer AllocateTileSlot until the first texel actually paints (alpha > 2e-3f).
			// P2 3A-P2-5: verify matching surface slopes (dz_du, dz_dv) so a ramp splat does not merge into a flat floor tile.
			int slotIndex = FindMatchingTile( ut, vt, axis6, probeULocal, probeVLocal, probeN );
			if( slotIndex >= 0 )
			{
				const tileSlot_t& existingTile = tiles[slotIndex];
				if( idMath::Fabs( existingTile.dz_du - dz_du ) > WORLD_SPLAT_SLOPE_TOL
						|| idMath::Fabs( existingTile.dz_dv - dz_dv ) > WORLD_SPLAT_SLOPE_TOL )
				{
					slotIndex = -1;
				}
			}
			int page = -1, slotX = 0, slotY = 0, baseX = 0, baseY = 0;
			byte* pageBuf = NULL;
			if( slotIndex >= 0 )
			{
				SlotIndexToCoords( slotIndex, page, slotX, slotY, baseX, baseY );
				pageBuf = ( page >= 0 && page < allocatedPages ) ? pageData[page] : NULL;
			}

			const int txMin = idMath::ClampInt( 0, WORLD_SPLAT_TILE_INNER - 1, ( int )idMath::Floor( ( hitU - maxExtent - tileU0 ) / texelWorldSize ) );
			const int txMax = idMath::ClampInt( 0, WORLD_SPLAT_TILE_INNER - 1, ( int )idMath::Floor( ( hitU + maxExtent - tileU0 ) / texelWorldSize ) );
			const int tyMin = idMath::ClampInt( 0, WORLD_SPLAT_TILE_INNER - 1, ( int )idMath::Floor( ( hitV - maxExtent - tileV0 ) / texelWorldSize ) );
			const int tyMax = idMath::ClampInt( 0, WORLD_SPLAT_TILE_INNER - 1, ( int )idMath::Floor( ( hitV + maxExtent - tileV0 ) / texelWorldSize ) );

			bool tileModified = false;
			bool allocFailed = false;
			for( int ty = tyMin; ty <= tyMax && !allocFailed; ++ty )
			{
				const float worldV = tileV0 + ( ( float )ty + 0.5f ) * texelWorldSize;
				const float dv = worldV - hitV;
				byte* dstRow = ( pageBuf != NULL ) ? ( pageBuf + ( baseY + WORLD_SPLAT_TILE_GUTTER + ty ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + WORLD_SPLAT_TILE_GUTTER ) ) : NULL;

				for( int tx = txMin; tx <= txMax; ++tx )
				{
					const float worldU = tileU0 + ( ( float )tx + 0.5f ) * texelWorldSize;
					const float du = worldU - hitU;

					// Project (du, dv) onto streak axis and perpendicular axis
					const float along = du * streakU + dv * streakV;
					const float across = -du * streakV + dv * streakU;
					const float scaledAlong = along / stretchAlong;
					const float dist = idMath::Sqrt( scaledAlong * scaledAlong + across * across );

					// Organic radial wobble + spatter lobes
					const float n1 = WorldSplatSmoothNoise( worldU * 0.08f, worldV * 0.08f, splatSeed );
					const float n2 = WorldSplatSmoothNoise( worldU * 0.22f, worldV * 0.22f, splatSeed + 37u );
					const float organicScale = 0.72f + 0.42f * n1 + 0.18f * n2;
					const float normDist = dist / ( effRadius * organicScale );
					if( normDist >= 1.0f )
					{
						continue;
					}

					// Smooth radial profile (thick interior, feathered rim for shader meniscus & detail breakup)
					const float falloff = 1.0f - normDist * normDist;
					const float newAlpha = idMath::ClampFloat( 0.0f, 1.0f, falloff * falloff * 1.35f * clampedStrength );
					if( newAlpha <= 2e-3f )
					{
						continue;
					}
					const uint32 newAlpha5 = ( uint32 )idMath::ClampInt( 0, 31, idMath::Ftoi( newAlpha * 31.0f + 0.5f ) );
					if( newAlpha5 == 0u )
					{
						continue;
					}

					if( slotIndex < 0 )
					{
						bool evictedSlot = false;
						slotIndex = AllocateTileSlot( ut, vt, axis6, tileN0, dz_du, dz_dv, hitArea, true, evictedSlot );
						if( slotIndex < 0 )
						{
							allocFailed = true;
							break;
						}
						if( evictedSlot )
						{
							anyEvicted = true;
						}
						newlyAllocatedSlots.Append( slotIndex );
						SlotIndexToCoords( slotIndex, page, slotX, slotY, baseX, baseY );
						pageBuf = ( page >= 0 && page < allocatedPages ) ? pageData[page] : NULL;
						if( pageBuf == NULL )
						{
							allocFailed = true;
							break;
						}
						dstRow = pageBuf + ( baseY + WORLD_SPLAT_TILE_GUTTER + ty ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + WORLD_SPLAT_TILE_GUTTER );
					}

					const byte existing = dstRow[tx];
					const uint32 oldType = ( uint32 )( existing >> 5u );
					const uint32 oldAlpha5 = ( uint32 )( existing & 31u );

					byte packed = existing;
					if( oldType == 0u || oldType == splatType )
					{
						const uint32 mergedAlpha5 = Min( 31u, Max( oldAlpha5, newAlpha5 ) );
						packed = ( byte )( ( ( ( uint32 )splatType & 7u ) << 5u ) | mergedAlpha5 );
					}
					else if( newAlpha5 >= oldAlpha5 )
					{
						// Stronger newer splat overwrites older different fluid type
						packed = ( byte )( ( ( ( uint32 )splatType & 7u ) << 5u ) | newAlpha5 );
					}

					if( packed != existing )
					{
						dstRow[tx] = packed;
						tileModified = true;
					}
				}
			}

			if( tileModified && slotIndex >= 0 )
			{
				tiles[slotIndex].lruStamp = ++lruCounter;
				paintedAny = true;
				touchedSlots.AddUnique( slotIndex );
			}
		}
	}

	// OA-21: coalesce hash & area-bounds rebuilds to at most once per ProjectSplat even at the 3,600-tile cap
	if( anyEvicted )
	{
		RebuildHashTable();
		RebuildAreaSplatBounds( world );
	}
	else if( newlyAllocatedSlots.Num() > 0 )
	{
		for( int i = 0; i < newlyAllocatedSlots.Num(); ++i )
		{
			const int sIdx = newlyAllocatedSlots[i];
			if( sIdx >= 0 && sIdx < tiles.Num() && tiles[sIdx].occupied )
			{
				AddTileToAreaBounds( world, tiles[sIdx] );
			}
		}
	}

	if( paintedAny )
	{
		for( int i = 0; i < touchedSlots.Num(); ++i )
		{
			SyncTileGutters( touchedSlots[i] );
		}
	}

	return paintedAny;
}

/*
================
idWorldSplatAtlas::FlushToGpu
Called in DrawViewInternal BEFORE FillDepthBufferFast / AmbientPass (never inside a render pass).
================
*/
void idWorldSplatAtlas::FlushToGpu( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, nvrhi::ITexture*& outAtlasTex, nvrhi::IBuffer*& outTileTableBuf )
{
	outAtlasTex = NULL;
	outTileTableBuf = NULL;

	if( commandList == NULL || viewDef == NULL )
	{
		return;
	}

	// OA-14: lock-free fast-path when no active tiles and no pending GPU clear/upload work
	if( totalActiveTiles.load( std::memory_order_acquire ) <= 0 && !hasPendingGpuWork.load( std::memory_order_acquire ) )
	{
		return;
	}

	SplatAtlasExt* ext = FindSplatAtlasExt( this );
	std::unique_lock<std::shared_mutex> rwLock( ext->rwMutex );

	auto uploadDirtyPage = [&]( int p )
	{
		dirtyRect_t& dr = dirtyRects[p];
		if( !dr.dirty || pageData[p] == NULL )
		{
			dr.x0 = WORLD_SPLAT_PAGE_SIZE;
			dr.y0 = WORLD_SPLAT_PAGE_SIZE;
			dr.x1 = 0;
			dr.y1 = 0;
			dr.dirty = false;
			return;
		}
		int x0 = dr.x0;
		int y0 = dr.y0;
		int w = dr.x1 - dr.x0;
		int h = dr.y1 - dr.y0;
		if( w > 0 && h > 0 )
		{
			// 15 * 66 = 990 < 1024: promote active-grid or >=50%-page dirty rects to full 1024x1024
			// so SubImageUpload takes the zero-staging cl->writeTexture full-slice fast path.
			const bool coversActiveGrid = ( x0 == 0 && y0 == 0 && dr.x1 >= WORLD_SPLAT_ACTIVE_PX && dr.y1 >= WORLD_SPLAT_ACTIVE_PX );
			const bool largeRect = ( ( int64 )w * ( int64 )h * 2 >= ( int64 )WORLD_SPLAT_PAGE_SIZE * ( int64 )WORLD_SPLAT_PAGE_SIZE );
			if( coversActiveGrid || largeRect )
			{
				x0 = 0;
				y0 = 0;
				w = WORLD_SPLAT_PAGE_SIZE;
				h = WORLD_SPLAT_PAGE_SIZE;
			}
			const byte* srcPtr = pageData[p] + ( size_t )y0 * WORLD_SPLAT_PAGE_SIZE + ( size_t )x0;
			atlasImage->SubImageUpload( 0, x0, y0, p, w, h, srcPtr, commandList, WORLD_SPLAT_PAGE_SIZE );
			totalUploadRects++;
			totalUploadBytes += ( uint64 )w * ( uint64 )h;
			ext->atomicUploadRects.store( totalUploadRects, std::memory_order_release );
			ext->atomicUploadBytes.store( totalUploadBytes, std::memory_order_release );
		}
		dr.x0 = WORLD_SPLAT_PAGE_SIZE;
		dr.y0 = WORLD_SPLAT_PAGE_SIZE;
		dr.x1 = 0;
		dr.y1 = 0;
		dr.dirty = false;
	};

	// P2 3A-P2-3: if r_worldSplatMaxPages was lowered at runtime, immediately evict stranded tiles >= maxSlotsCap
	{
		const int maxSlotsCap = MaxPagesAllowed() * WORLD_SPLAT_TILES_PER_PAGE;
		if( tiles.Num() > maxSlotsCap && activeTileCount > 0 )
		{
			bool trimmedAny = false;
			for( int k = ext->activeSlots.Num() - 1; k >= 0; --k )
			{
				const int sIdx = ext->activeSlots[k];
				if( sIdx >= maxSlotsCap && sIdx < tiles.Num() && tiles[sIdx].occupied )
				{
					ClearTilePixels( sIdx );
					tiles[sIdx].occupied = false;
					tiles[sIdx].tableBucket = -1;
					ExtUntrackActiveSlot( ext, sIdx );
					activeTileCount = Max( 0, activeTileCount - 1 );
					trimmedAny = true;
				}
			}
			if( trimmedAny )
			{
				totalActiveTiles.store( activeTileCount, std::memory_order_release );
				RebuildHashTable();
				RebuildAreaSplatBounds( viewDef->renderWorld );
				if( activeTileCount <= 0 && ( gpuAllocatedPages > 0 || tileTableBuffer != nullptr ) )
				{
					pendingGpuClear = true;
				}
			}
		}
	}

	if( activeTileCount <= 0 )
	{
		if( pendingGpuClear )
		{
			// OA-08/OB-08: flush zeroed CPU pages and table to existing GPU resources so stale texels never reappear
			if( atlasImage != NULL && atlasImage->GetTextureHandle() != NULL )
			{
				const int clearPages = Min( allocatedPages, gpuAllocatedPages );
				for( int p = 0; p < clearPages; ++p )
				{
					uploadDirtyPage( p );
				}
			}
			if( tileTableBuffer && tableDirty && tableDirtyMin < tableDirtyMax )
			{
				const size_t byteOff = ( size_t )tableDirtyMin * sizeof( splatTileEntry_t );
				const size_t byteSize = ( size_t )( tableDirtyMax - tableDirtyMin ) * sizeof( splatTileEntry_t );
				commandList->writeBuffer( tileTableBuffer, tableCpu.Ptr() + tableDirtyMin, byteSize, byteOff );
			}
			tableDirty = false;
			tableDirtyMin = ( int )WORLD_SPLAT_TABLE_ELEMENTS;
			tableDirtyMax = 0;
			pendingGpuClear = false;
			headerUploaded = false;
			hasPendingGpuWork.store( false, std::memory_order_release );
		}
		else
		{
			tableDirty = false;
			headerUploaded = false;
			hasPendingGpuWork.store( false, std::memory_order_release );
		}
		return;
	}

	if( allocatedPages <= 0 )
	{
		return;
	}

	// 1. Lazily create or grow the R8_UNORM 2D array texture
	if( atlasImage == NULL || gpuAllocatedPages < allocatedPages || atlasImage->GetTextureHandle() == NULL )
	{
		if( atlasImage != NULL && atlasImage->GetTextureHandle() != NULL )
		{
			backEnd.InvalidateWorldSplatBindings( atlasImage->GetTextureHandle() );
		}
		if( atlasImage == NULL )
		{
			atlasImage = globalImages->AllocStandaloneImage( "_worldSplatAtlas" );
			atlasImage->DeferredPurgeImage();
		}

		idImageOpts imgOpts;
		imgOpts.textureType    = DTT_2D_ARRAY;
		imgOpts.format         = FMT_R8F;
		imgOpts.colorFormat    = CFM_DEFAULT;
		imgOpts.width          = WORLD_SPLAT_PAGE_SIZE;
		imgOpts.height         = WORLD_SPLAT_PAGE_SIZE;
		imgOpts.numLevels      = 1;
		imgOpts.arraySize      = allocatedPages;
		imgOpts.isDynamic      = true;
		imgOpts.isRenderTarget = false;
		imgOpts.isUAV          = false;

		atlasImage->AllocImage( imgOpts, TF_LINEAR, TR_CLAMP );
		gpuAllocatedPages = allocatedPages;

		// Full-slice upload every page after creation/reallocation so every array slice is cleanly initialized on GPU
		for( int p = 0; p < allocatedPages; ++p )
		{
			dirtyRects[p].x0 = 0;
			dirtyRects[p].y0 = 0;
			dirtyRects[p].x1 = WORLD_SPLAT_PAGE_SIZE;
			dirtyRects[p].y1 = WORLD_SPLAT_PAGE_SIZE;
			dirtyRects[p].dirty = true;
		}
	}

	// 2. Upload coalesced per-page dirty sub-rects via idImage::SubImageUpload
	for( int p = 0; p < allocatedPages; ++p )
	{
		uploadDirtyPage( p );
	}

	// 3. Lazily create the GPU tile-indirection StructuredBuffer
	if( !tileTableBuffer )
	{
		nvrhi::BufferDesc bd;
		bd.byteSize         = ( uint64 )WORLD_SPLAT_TABLE_ELEMENTS * sizeof( splatTileEntry_t );
		bd.structStride     = sizeof( splatTileEntry_t );
		bd.canHaveRawViews  = false;
		bd.initialState     = nvrhi::ResourceStates::ShaderResource;
		bd.keepInitialState = true;
		bd.debugName        = "WorldSplatTileTable";
		tileTableBuffer     = deviceManager->GetDevice()->createBuffer( bd );
		MarkTableRangeDirty( 0, ( int )WORLD_SPLAT_TABLE_ELEMENTS );
		headerUploaded      = false;
	}

	// 4. Populate header [0] with camera-relative viewDef->renderOrigin
	const idVec3d& ro = viewDef->renderOrigin;
	splatTileEntry_t& hdr = tableCpu[0];
	hdr.uTile      = ( int32 )WORLD_SPLAT_TABLE_MASK;
	hdr.vTile      = activeTileCount;
	hdr.packedMeta = ( uint32 )allocatedPages;
	hdr.n0         = ( float )ro.x;
	hdr.dz_du      = ( float )ro.y;
	hdr.dz_dv      = ( float )ro.z;
	hdr.areaHint   = 0u;
	hdr.pad        = 0u;

	// OA-13 (narrowed): upload only the dirty [tableDirtyMin..tableDirtyMax) slice of tileTableBuffer
	if( tableDirty && tableDirtyMin < tableDirtyMax )
	{
		if( tableDirtyMin == 0 )
		{
			const size_t byteSize = ( size_t )tableDirtyMax * sizeof( splatTileEntry_t );
			commandList->writeBuffer( tileTableBuffer, tableCpu.Ptr(), byteSize, 0 );
		}
		else
		{
			// Update 32 B header [0] plus dirty bucket slice [tableDirtyMin..tableDirtyMax)
			commandList->writeBuffer( tileTableBuffer, &tableCpu[0], sizeof( splatTileEntry_t ), 0 );
			const size_t byteOff = ( size_t )tableDirtyMin * sizeof( splatTileEntry_t );
			const size_t byteSize = ( size_t )( tableDirtyMax - tableDirtyMin ) * sizeof( splatTileEntry_t );
			commandList->writeBuffer( tileTableBuffer, tableCpu.Ptr() + tableDirtyMin, byteSize, byteOff );
		}
		tableDirty = false;
		tableDirtyMin = ( int )WORLD_SPLAT_TABLE_ELEMENTS;
		tableDirtyMax = 0;
		headerUploaded = true;
		lastRenderOrigin = ro;
	}
	else if( !headerUploaded || lastRenderOrigin.x != ro.x || lastRenderOrigin.y != ro.y || lastRenderOrigin.z != ro.z )
	{
		// 32-byte partial writeBuffer updating only header slot [0] for per-view renderOrigin anchoring
		commandList->writeBuffer( tileTableBuffer, &tableCpu[0], sizeof( splatTileEntry_t ), 0 );
		headerUploaded = true;
		lastRenderOrigin = ro;
	}

	pendingGpuClear = false;
	hasPendingGpuWork.store( false, std::memory_order_release );
	outAtlasTex = atlasImage->GetTextureHandle();
	outTileTableBuf = tileTableBuffer.Get();
}

/*
================
Helpers for compact dword RLE serialization
================
*/
static void ReserveBytesForAppend( idList<byte>& out, int extraBytes )
{
	const int needed = out.Num() + extraBytes;
	if( needed > out.NumAllocated() )
	{
		const int gran = Max( out.GetGranularity(), 16384 );
		const int curCap = out.NumAllocated();
		const int growStep = Min( Max( curCap, gran ), 1024 * 1024 ); // bounded geometric <= 1 MiB step
		int newCap = Max( needed, curCap + growStep );
		newCap += gran - 1;
		newCap -= newCap % gran;
		out.Resize( newCap );
	}
}

static void AppendU32( idList<byte>& out, uint32 v )
{
	const int pos = out.Num();
	ReserveBytesForAppend( out, 4 );
	out.SetNum( pos + 4 );
	memcpy( out.Ptr() + pos, &v, 4 );
}

static void AppendI32( idList<byte>& out, int32 v )
{
	const int pos = out.Num();
	ReserveBytesForAppend( out, 4 );
	out.SetNum( pos + 4 );
	memcpy( out.Ptr() + pos, &v, 4 );
}

static void AppendF32( idList<byte>& out, float v )
{
	const int pos = out.Num();
	ReserveBytesForAppend( out, 4 );
	out.SetNum( pos + 4 );
	memcpy( out.Ptr() + pos, &v, 4 );
}

static bool ReadU32( const byte* data, int len, int& offset, uint32& outVal )
{
	if( offset + 4 > len )
	{
		return false;
	}
	memcpy( &outVal, data + offset, 4 );
	offset += 4;
	return true;
}

static bool ReadI32( const byte* data, int len, int& offset, int32& outVal )
{
	if( offset + 4 > len )
	{
		return false;
	}
	memcpy( &outVal, data + offset, 4 );
	offset += 4;
	return true;
}

static bool ReadF32( const byte* data, int len, int& offset, float& outVal )
{
	if( offset + 4 > len )
	{
		return false;
	}
	memcpy( &outVal, data + offset, 4 );
	offset += 4;
	return true;
}

/*
================
idWorldSplatAtlas::EncodeRLE
Prefetch-friendly dword RLE encoding of all active tiles (interior 64x64 bytes = 1024 dwords/tile).
Emits 0 bytes when activeTileCount == 0.
================
*/
void idWorldSplatAtlas::EncodeRLE( idList<byte>& outBytes ) const
{
	SplatAtlasExt* ext = FindSplatAtlasExt( this );
	std::shared_lock<std::shared_mutex> rwLock( ext->rwMutex );
	outBytes.Clear();
	if( activeTileCount <= 0 )
	{
		return;
	}

	// Collect live tiles via compact activeSlots list
	idList<int, TAG_RENDER> liveSlots;
	liveSlots.SetGranularity( 256 );
	for( int k = 0; k < ext->activeSlots.Num(); ++k )
	{
		const int i = ext->activeSlots[k];
		if( i >= 0 && i < tiles.Num() && tiles[i].occupied )
		{
			liveSlots.Append( i );
		}
	}
	if( liveSlots.Num() == 0 )
	{
		return;
	}

	outBytes.SetGranularity( 16384 );
	const int estBytes = Min( 12 + liveSlots.Num() * 256, 256 * 1024 );
	outBytes.Resize( estBytes );

	AppendU32( outBytes, WORLD_SPLAT_RLE_MAGIC );
	AppendU32( outBytes, WORLD_SPLAT_RLE_VERSION );
	AppendU32( outBytes, ( uint32 )liveSlots.Num() );

	static const int TILE_DWORDS = ( WORLD_SPLAT_TILE_INNER * WORLD_SPLAT_TILE_INNER ) / 4; // 1024
	uint32 rawDwords[TILE_DWORDS];
	idList<uint32, TAG_RENDER> rleTokens;
	rleTokens.SetGranularity( 256 );

	for( int idx = 0; idx < liveSlots.Num(); ++idx )
	{
		const int slotIndex = liveSlots[idx];
		const tileSlot_t& tile = tiles[slotIndex];
		int page, slotX, slotY, baseX, baseY;
		SlotIndexToCoords( slotIndex, page, slotX, slotY, baseX, baseY );
		const byte* pageBuf = pageData[page];

		// Pack interior 64x64 rows into 1024 contiguous dwords
		for( int y = 0; y < WORLD_SPLAT_TILE_INNER; ++y )
		{
			const byte* srcRow = pageBuf + ( baseY + WORLD_SPLAT_TILE_GUTTER + y ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + WORLD_SPLAT_TILE_GUTTER );
			memcpy( &rawDwords[y * ( WORLD_SPLAT_TILE_INNER / 4 )], srcRow, WORLD_SPLAT_TILE_INNER );
		}

		// Encode 1024 dwords using dword RLE:
		//   bit 31 set: repeat run of (token & 0x7FFFFFFF) copies of next dword
		//   bit 31 clear: literal run of (token) verbatim dwords
		rleTokens.SetNum( 0 );
		int pos = 0;
		while( pos < TILE_DWORDS )
		{
			int runLen = 1;
			while( pos + runLen < TILE_DWORDS && rawDwords[pos + runLen] == rawDwords[pos] )
			{
				runLen++;
			}

			if( runLen >= 2 )
			{
				rleTokens.Append( 0x80000000u | ( uint32 )runLen );
				rleTokens.Append( rawDwords[pos] );
				pos += runLen;
			}
			else
			{
				const int litStart = pos;
				pos++;
				while( pos < TILE_DWORDS )
				{
					if( pos + 1 < TILE_DWORDS && rawDwords[pos] == rawDwords[pos + 1] )
					{
						break;
					}
					pos++;
				}
				const int litLen = pos - litStart;
				rleTokens.Append( ( uint32 )litLen );
				for( int k = 0; k < litLen; ++k )
				{
					rleTokens.Append( rawDwords[litStart + k] );
				}
			}
		}

		const int tokBytes = rleTokens.Num() * 4;
		ReserveBytesForAppend( outBytes, 8 * 4 + tokBytes );

		AppendI32( outBytes, tile.uTile );
		AppendI32( outBytes, tile.vTile );
		AppendU32( outBytes, tile.axis6 );
		AppendF32( outBytes, tile.n0 );
		AppendF32( outBytes, tile.dz_du );
		AppendF32( outBytes, tile.dz_dv );
		AppendI32( outBytes, tile.areaHint );
		AppendU32( outBytes, ( uint32 )rleTokens.Num() );

		const int bytePos = outBytes.Num();
		outBytes.SetNum( bytePos + tokBytes );
		memcpy( outBytes.Ptr() + bytePos, rleTokens.Ptr(), tokBytes );
	}
}

/*
================
idWorldSplatAtlas::DecodeRLE
================
*/
bool idWorldSplatAtlas::DecodeRLE( idRenderWorldLocal* world, const byte* data, int len )
{
	SplatAtlasExt* ext = FindSplatAtlasExt( this );
	std::unique_lock<std::shared_mutex> rwLock( ext->rwMutex );
	ClearInternal( world );
	if( data == NULL || len <= 0 )
	{
		return true;
	}

	int offset = 0;
	uint32 magic = 0u, version = 0u, tileCount = 0u;
	if( !ReadU32( data, len, offset, magic ) || magic != WORLD_SPLAT_RLE_MAGIC )
	{
		common->Warning( "idWorldSplatAtlas::DecodeRLE: invalid magic 0x%08x", magic );
		return false;
	}
	if( !ReadU32( data, len, offset, version ) || version != WORLD_SPLAT_RLE_VERSION )
	{
		common->Warning( "idWorldSplatAtlas::DecodeRLE: unsupported version %u", version );
		return false;
	}
	if( !ReadU32( data, len, offset, tileCount ) )
	{
		common->Warning( "idWorldSplatAtlas::DecodeRLE: truncated tile count" );
		return false;
	}

	const int maxAllowedTiles = MaxPagesAllowed() * WORLD_SPLAT_TILES_PER_PAGE;
	if( tileCount > ( uint32 )WORLD_SPLAT_MAX_TILES_HARD )
	{
		common->Warning( "idWorldSplatAtlas::DecodeRLE: bogus tile count %u", tileCount );
		return false;
	}

	const int neededPages = ( ( int )Min( tileCount, ( uint32 )maxAllowedTiles ) + WORLD_SPLAT_TILES_PER_PAGE - 1 ) / WORLD_SPLAT_TILES_PER_PAGE;
	if( neededPages > 0 )
	{
		GrowPagePool( neededPages );
	}

	static const int TILE_DWORDS = ( WORLD_SPLAT_TILE_INNER * WORLD_SPLAT_TILE_INNER ) / 4; // 1024
	uint32 rawDwords[TILE_DWORDS];
	idList<int, TAG_RENDER> loadedSlots;
	loadedSlots.SetGranularity( 256 );

	for( uint32 t = 0u; t < tileCount; ++t )
	{
		int32 uTile = 0, vTile = 0, areaHint = -1;
		uint32 axis6 = 0u, rleCount = 0u;
		float n0 = 0.0f, dz_du = 0.0f, dz_dv = 0.0f;

		if( !ReadI32( data, len, offset, uTile )
			|| !ReadI32( data, len, offset, vTile )
			|| !ReadU32( data, len, offset, axis6 )
			|| !ReadF32( data, len, offset, n0 )
			|| !ReadF32( data, len, offset, dz_du )
			|| !ReadF32( data, len, offset, dz_dv )
			|| !ReadI32( data, len, offset, areaHint )
			|| !ReadU32( data, len, offset, rleCount ) )
		{
			common->Warning( "idWorldSplatAtlas::DecodeRLE: truncated tile header at %u/%u", t, tileCount );
			ClearInternal( world );
			return false;
		}
		// OB-04 + P2 3A-P2-2: validate finite plane floats, coordinate/plane bounds, and unsigned token counts
		const uint32 remainingDwordsInBuf = ( offset <= len ) ? ( uint32 )( len - offset ) / 4u : 0u;
		if( axis6 >= 6u
			|| uTile < -1024 || uTile > 1024 || vTile < -1024 || vTile > 1024
			|| !std::isfinite( n0 ) || !std::isfinite( dz_du ) || !std::isfinite( dz_dv )
			|| idMath::Fabs( n0 ) > 131072.0f
			|| rleCount > ( uint32 )( TILE_DWORDS * 2 + 4 )
			|| rleCount > remainingDwordsInBuf )
		{
			common->Warning( "idWorldSplatAtlas::DecodeRLE: malformed tile stream at %u/%u", t, tileCount );
			ClearInternal( world );
			return false;
		}
		dz_du = idMath::ClampFloat( -1.0f, 1.0f, dz_du );
		dz_dv = idMath::ClampFloat( -1.0f, 1.0f, dz_dv );
		if( world != NULL && ( areaHint < -1 || areaHint >= world->numPortalAreas ) )
		{
			areaHint = -1;
		}

		// Decode dword RLE stream
		int outPos = 0;
		uint32 tokIdx = 0u;
		while( tokIdx < rleCount )
		{
			uint32 ctrl = 0u;
			if( !ReadU32( data, len, offset, ctrl ) )
			{
				common->Warning( "idWorldSplatAtlas::DecodeRLE: truncated control word in tile %u", t );
				ClearInternal( world );
				return false;
			}
			tokIdx++;

			if( ( ctrl & 0x80000000u ) != 0u )
			{
				const uint32 runLen = ctrl & 0x7FFFFFFFu;
				const uint32 remainingOut = ( uint32 )( TILE_DWORDS - outPos );
				if( tokIdx >= rleCount || runLen == 0u || runLen > remainingOut )
				{
					common->Warning( "idWorldSplatAtlas::DecodeRLE: invalid repeat run in tile %u", t );
					ClearInternal( world );
					return false;
				}
				uint32 val = 0u;
				if( !ReadU32( data, len, offset, val ) )
				{
					common->Warning( "idWorldSplatAtlas::DecodeRLE: truncated repeat value in tile %u", t );
					ClearInternal( world );
					return false;
				}
				tokIdx++;
				for( uint32 k = 0u; k < runLen; ++k )
				{
					rawDwords[outPos++] = val;
				}
			}
			else
			{
				const uint32 litLen = ctrl;
				const uint32 remainingToks = rleCount - tokIdx;
				const uint32 remainingOut = ( uint32 )( TILE_DWORDS - outPos );
				const uint32 remainingBufDwords = ( offset <= len ) ? ( uint32 )( len - offset ) / 4u : 0u;
				if( litLen == 0u || litLen > remainingToks || litLen > remainingOut || litLen > remainingBufDwords )
				{
					common->Warning( "idWorldSplatAtlas::DecodeRLE: invalid literal run in tile %u", t );
					ClearInternal( world );
					return false;
				}
				memcpy( &rawDwords[outPos], data + offset, ( size_t )litLen * 4u );
				offset += ( int )( litLen * 4u );
				tokIdx += litLen;
				outPos += ( int )litLen;
			}
		}

		if( outPos != TILE_DWORDS )
		{
			common->Warning( "idWorldSplatAtlas::DecodeRLE: decoded %d dwords (expected %d) in tile %u", outPos, TILE_DWORDS, t );
			ClearInternal( world );
			return false;
		}

		if( activeTileCount >= maxAllowedTiles )
		{
			continue; // Respect lowered r_worldSplatMaxPages safely
		}

		bool evictedUnused = false;
		const int slotIndex = AllocateTileSlot( uTile, vTile, axis6, n0, dz_du, dz_dv, areaHint, false, evictedUnused );
		if( slotIndex < 0 )
		{
			continue;
		}

		int page, slotX, slotY, baseX, baseY;
		SlotIndexToCoords( slotIndex, page, slotX, slotY, baseX, baseY );
		byte* pageBuf = pageData[page];
		for( int y = 0; y < WORLD_SPLAT_TILE_INNER; ++y )
		{
			byte* dstRow = pageBuf + ( baseY + WORLD_SPLAT_TILE_GUTTER + y ) * WORLD_SPLAT_PAGE_SIZE + ( baseX + WORLD_SPLAT_TILE_GUTTER );
			memcpy( dstRow, &rawDwords[y * ( WORLD_SPLAT_TILE_INNER / 4 )], WORLD_SPLAT_TILE_INNER );
		}
		loadedSlots.Append( slotIndex );
	}

	// Sync all gutters and rebuild exact per-area bounds + areaHasSplats flags
	for( int i = 0; i < loadedSlots.Num(); ++i )
	{
		SyncTileGutters( loadedSlots[i] );
	}
	RebuildAreaSplatBounds( world );

	for( int p = 0; p < allocatedPages; ++p )
	{
		MarkPageDirty( p, 0, 0, WORLD_SPLAT_PAGE_SIZE, WORLD_SPLAT_PAGE_SIZE );
	}
	MarkTableRangeDirty( 0, ( int )WORLD_SPLAT_TABLE_ELEMENTS );
	headerUploaded = false;

	return true;
}

/*
================
Lifecycle hooks called from RenderWorld_load.cpp & RenderBackend.cpp
================
*/
void R_WorldSplatsFree( idRenderWorldLocal* world )
{
	if( world == NULL )
	{
		return;
	}
	idWorldSplatAtlas* atlas = world->worldSplats.exchange( NULL, std::memory_order_acq_rel );
	if( atlas == NULL )
	{
		return;
	}
	atlas->Clear( world );
	delete atlas;
}

void R_WorldSplatsShutdownWorlds()
{
	for( int i = 0; i < tr.worlds.Num(); ++i )
	{
		idRenderWorldLocal* w = tr.worlds[i];
		if( w == NULL )
		{
			continue;
		}
		idWorldSplatAtlas* atlas = w->worldSplats.load( std::memory_order_acquire );
		if( atlas != NULL )
		{
			atlas->FreeGpuResources();
		}
	}
	if( tr.primaryWorld != NULL )
	{
		idWorldSplatAtlas* atlas = tr.primaryWorld->worldSplats.load( std::memory_order_acquire );
		if( atlas != NULL )
		{
			atlas->FreeGpuResources();
		}
	}
}

void R_WorldSplatsClear( idRenderWorldLocal* world )
{
	if( world == NULL )
	{
		return;
	}
	idWorldSplatAtlas* atlas = world->worldSplats.load( std::memory_order_acquire );
	if( atlas != NULL )
	{
		atlas->Clear( world );
	}
	else if( world->portalAreas != NULL )
	{
		for( int a = 0; a < world->numPortalAreas; ++a )
		{
			world->portalAreas[a].areaHasSplats = false;
		}
	}
}

bool R_WorldSplatsNeedsFlush( const idRenderWorldLocal* world )
{
	if( world == NULL )
	{
		return false;
	}
	const idWorldSplatAtlas* atlas = world->worldSplats.load( std::memory_order_acquire );
	if( atlas == NULL )
	{
		return false;
	}
	return atlas->HasActiveSplats() || atlas->HasPendingGpuWork();
}

void R_WorldSplatsFlushForView( idRenderWorldLocal* world, nvrhi::ICommandList* commandList, const viewDef_t* viewDef, nvrhi::ITexture*& outAtlasTex, nvrhi::IBuffer*& outTileTableBuf )
{
	outAtlasTex = NULL;
	outTileTableBuf = NULL;
	if( world == NULL )
	{
		return;
	}
	idWorldSplatAtlas* atlas = world->worldSplats.load( std::memory_order_acquire );
	if( atlas == NULL )
	{
		return;
	}
	const bool enabled = r_worldSplatAtlas.GetBool();
	const bool hasPending = atlas->HasPendingGpuWork();
	if( !enabled && !hasPending )
	{
		return;
	}
	if( !atlas->HasActiveSplats() && !hasPending )
	{
		return;
	}
	nvrhi::ITexture* tex = NULL;
	nvrhi::IBuffer* buf = NULL;
	atlas->FlushToGpu( commandList, viewDef, tex, buf );
	if( enabled )
	{
		outAtlasTex = tex;
		outTileTableBuf = buf;
	}
}

/*
================
idRenderWorldLocal world-splat virtual overrides
================
*/
bool idRenderWorldLocal::ProjectWorldSplat( const idVec3& origin, const idVec3& dir, float radius, byte splatType, float strength )
{
	if( !r_worldSplatAtlas.GetBool() )
	{
		return false;
	}
	idWorldSplatAtlas* atlas = GetOrCreateWorldSplats( this );
	return ( atlas != NULL ) && atlas->ProjectSplat( this, origin, dir, radius, splatType, strength );
}

void idRenderWorldLocal::ClearWorldSplats()
{
	R_WorldSplatsClear( this );
}

bool idRenderWorldLocal::HasAnyWorldSplats() const
{
	const idWorldSplatAtlas* atlas = worldSplats.load( std::memory_order_acquire );
	return ( atlas != NULL && atlas->HasActiveSplats() );
}

bool idRenderWorldLocal::BoundsTouchWorldSplats( int areaIndex, const idBounds& worldBounds ) const
{
	const idWorldSplatAtlas* atlas = worldSplats.load( std::memory_order_acquire );
	return ( atlas != NULL && atlas->BoundsTouchWorldSplats( areaIndex, worldBounds ) );
}

void idRenderWorldLocal::SerializeWorldSplatsRLE( idList<byte>& outBytes ) const
{
	const idWorldSplatAtlas* atlas = worldSplats.load( std::memory_order_acquire );
	if( atlas == NULL || !atlas->HasActiveSplats() )
	{
		outBytes.Clear();
		return;
	}
	atlas->EncodeRLE( outBytes );
}

bool idRenderWorldLocal::DeserializeWorldSplatsRLE( const byte* data, int len )
{
	if( data == NULL || len <= 0 )
	{
		ClearWorldSplats();
		return true;
	}
	idWorldSplatAtlas* atlas = GetOrCreateWorldSplats( this );
	return ( atlas != NULL ) && atlas->DecodeRLE( this, data, len );
}

/*
================
Console Commands: testWorldSplats, clearWorldSplats, worldSplatInfo
================
*/
void R_TestWorldSplats_f( const idCmdArgs& args )
{
	if( tr.primaryWorld == NULL )
	{
		common->Printf( "testWorldSplats: no primaryWorld loaded\n" );
		return;
	}

	const int count = ( args.Argc() >= 2 ) ? idMath::ClampInt( 1, 20000, atoi( args.Argv( 1 ) ) ) : 200;
	const int requestedType = ( args.Argc() >= 3 ) ? idMath::ClampInt( 0, 7, atoi( args.Argv( 2 ) ) ) : 1;

	idVec3 baseOrg = tr.primaryRenderView.vieworg;
	if( tr.primaryWorld->PointInArea( baseOrg ) < 0 && tr.primaryWorld->numPortalAreas > 0 && tr.primaryWorld->portalAreas != NULL )
	{
		baseOrg = tr.primaryWorld->portalAreas[0].globalBounds.GetCenter();
	}

	idWorldSplatAtlas* atlas = GetOrCreateWorldSplats( tr.primaryWorld );
	if( atlas == NULL )
	{
		return;
	}

	idRandom rng( 0x5753504Cu ^ ( count * 31 + requestedType ) );
	int placed = 0;

	for( int i = 0; i < count; ++i )
	{
		// Sample ray origin either near camera or spread across portal areas so stress tests cover multi-room geometry
		idVec3 rayOrigin = baseOrg;
		if( ( i & 3 ) == 3 && tr.primaryWorld->numPortalAreas > 1 && tr.primaryWorld->portalAreas != NULL )
		{
			const int areaIdx = i % tr.primaryWorld->numPortalAreas;
			const idBounds& ab = tr.primaryWorld->portalAreas[areaIdx].globalBounds;
			if( !ab.IsCleared() )
			{
				const idVec3 center = ab.GetCenter();
				const idVec3 ext = ( ab[1] - ab[0] ) * 0.35f;
				rayOrigin.x = center.x + rng.CRandomFloat() * ext.x;
				rayOrigin.y = center.y + rng.CRandomFloat() * ext.y;
				rayOrigin.z = center.z + rng.CRandomFloat() * ext.z;
			}
		}
		else
		{
			rayOrigin.x += rng.CRandomFloat() * 192.0f;
			rayOrigin.y += rng.CRandomFloat() * 192.0f;
			rayOrigin.z += rng.CRandomFloat() * 64.0f;
		}

		// Spherical ray direction with slight downward/wall bias
		const float z = rng.CRandomFloat();
		const float phi = rng.RandomFloat() * idMath::TWO_PI;
		const float rXY = idMath::Sqrt( Max( 0.0f, 1.0f - z * z ) );
		idVec3 dir( rXY * idMath::Cos( phi ), rXY * idMath::Sin( phi ), z - 0.15f );
		dir.Normalize();

		modelTrace_t hit;
		if( tr.primaryWorld->Trace( hit, rayOrigin, rayOrigin + dir * 1024.0f, 0.0f, true, true ) )
		{
			const byte splatType = ( requestedType == 0 ) ? ( byte )( ( i % 6 ) + 1 ) : ( byte )requestedType;
			const float radius = 16.0f + rng.RandomFloat() * 38.0f;
			const float strength = 0.80f + rng.RandomFloat() * 0.20f;
			if( atlas->ProjectSplatOnSurface( tr.primaryWorld, hit.point, hit.normal, dir, radius, splatType, strength ) )
			{
				placed++;
			}
		}
	}

	const SplatAtlasExt* ext = FindSplatAtlasExt( atlas );
	const int pages = ( ext != NULL ) ? ext->atomicAllocatedPages.load( std::memory_order_acquire ) : 0;
	const uint32 uploadRects = ( ext != NULL ) ? ext->atomicUploadRects.load( std::memory_order_acquire ) : 0u;
	common->Printf( "testWorldSplats: placed %d/%d splats (type=%d) -> activeTiles=%d, pages=%d/%d (%.2f MB), uploadRects=%u\n",
		placed, count, requestedType,
		atlas->GetActiveTileCount(),
		pages,
		idMath::ClampInt( 1, WORLD_SPLAT_MAX_PAGES_HARD, r_worldSplatMaxPages.GetInteger() ),
		( float )pages,
		uploadRects );
}

void R_ClearWorldSplats_f( const idCmdArgs& args )
{
	if( tr.primaryWorld == NULL )
	{
		common->Printf( "clearWorldSplats: no primaryWorld loaded\n" );
		return;
	}
	tr.primaryWorld->ClearWorldSplats();
	common->Printf( "clearWorldSplats: cleared all world splats\n" );
}

void R_WorldSplatInfo_f( const idCmdArgs& args )
{
	const idWorldSplatAtlas* atlas = ( tr.primaryWorld != NULL ) ? tr.primaryWorld->worldSplats.load( std::memory_order_acquire ) : NULL;
	if( atlas == NULL )
	{
		common->Printf( "worldSplatInfo: enabled=%d activeTiles=0 pages=0/%d vramKB=0 totalUploadRects=0 totalUploadKB=0.0 rleBytes=0\n",
			r_worldSplatAtlas.GetBool() ? 1 : 0,
			idMath::ClampInt( 1, WORLD_SPLAT_MAX_PAGES_HARD, r_worldSplatMaxPages.GetInteger() ) );
		return;
	}

	idList<byte> rleTmp;
	atlas->EncodeRLE( rleTmp );

	int splattedAreas = 0;
	if( tr.primaryWorld->portalAreas != NULL )
	{
		for( int a = 0; a < tr.primaryWorld->numPortalAreas; ++a )
		{
			if( tr.primaryWorld->portalAreas[a].areaHasSplats )
			{
				splattedAreas++;
			}
		}
	}

	const SplatAtlasExt* ext = FindSplatAtlasExt( atlas );
	const int pages = ( ext != NULL ) ? ext->atomicAllocatedPages.load( std::memory_order_acquire ) : 0;
	const uint32 uploadRects = ( ext != NULL ) ? ext->atomicUploadRects.load( std::memory_order_acquire ) : 0u;
	const uint64 uploadBytes = ( ext != NULL ) ? ext->atomicUploadBytes.load( std::memory_order_acquire ) : 0ull;
	common->Printf( "worldSplatInfo: enabled=%d activeTiles=%d pages=%d/%d vramKB=%d splattedAreas=%d/%d totalUploadRects=%u totalUploadKB=%.1f rleBytes=%d\n",
		r_worldSplatAtlas.GetBool() ? 1 : 0,
		atlas->GetActiveTileCount(),
		pages,
		idMath::ClampInt( 1, WORLD_SPLAT_MAX_PAGES_HARD, r_worldSplatMaxPages.GetInteger() ),
		pages * 1024,
		splattedAreas,
		tr.primaryWorld->numPortalAreas,
		uploadRects,
		( double )uploadBytes / 1024.0,
		rleTmp.Num() );
}
