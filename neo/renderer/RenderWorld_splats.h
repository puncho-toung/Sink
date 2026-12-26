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

#ifndef __RENDERWORLD_SPLATS_H__
#define __RENDERWORLD_SPLATS_H__

// WP-RR11 (RR-D8): Decoupled sparse world-space splat atlas (1-byte/texel [3-bit type | 5-bit alpha])
// with signed dominantAxis6 + per-tile local plane (n0, dz_du, dz_dv) separation, 1-texel neighbor-synced
// gutters, coalesced per-page dirty-rect SubImageUpload, and optional dword RLE save serialization.
// NOTE: Do NOT #include this header from RenderCommon.h (keeps rbdmap isolated).

#include <atomic>
#include <nvrhi/nvrhi.h>

class idRenderWorldLocal;
class idImage;
struct viewDef_t;

extern idCVar r_worldSplatAtlas;
extern idCVar r_worldSplatMaxPages;

static const int   WORLD_SPLAT_PAGE_SIZE       = 1024;
static const int   WORLD_SPLAT_TILE_INNER      = 64;
static const int   WORLD_SPLAT_TILE_GUTTER     = 1;
static const int   WORLD_SPLAT_TILE_STRIDE     = WORLD_SPLAT_TILE_INNER + 2 * WORLD_SPLAT_TILE_GUTTER; // 66
static const int   WORLD_SPLAT_SLOTS_PER_AXIS  = WORLD_SPLAT_PAGE_SIZE / WORLD_SPLAT_TILE_STRIDE;      // 15
static const int   WORLD_SPLAT_TILES_PER_PAGE  = WORLD_SPLAT_SLOTS_PER_AXIS * WORLD_SPLAT_SLOTS_PER_AXIS; // 225
static const int   WORLD_SPLAT_MAX_PAGES_HARD  = 16;                                                   // 16 MB max VRAM
static const int   WORLD_SPLAT_MAX_TILES_HARD  = WORLD_SPLAT_MAX_PAGES_HARD * WORLD_SPLAT_TILES_PER_PAGE; // 3600
static const float WORLD_SPLAT_TILE_WORLD_SIZE = 128.0f;                                               // 2.0u / texel
static const float WORLD_SPLAT_PLANE_TOLERANCE = 8.0f;                                                 // +/- 8u plane match

static const uint32 WORLD_SPLAT_TABLE_BUCKETS  = 8192u;
static const uint32 WORLD_SPLAT_TABLE_MASK     = WORLD_SPLAT_TABLE_BUCKETS - 1u;
static const uint32 WORLD_SPLAT_TABLE_ELEMENTS = WORLD_SPLAT_TABLE_BUCKETS + 1u;                       // [0] = header, [1..8192] = hash buckets
static const uint32 WORLD_SPLAT_MAX_PROBE      = 16u;

// Packed GPU StructuredBuffer entry (32 bytes — must match world_splat.inc.hlsl byte-for-byte!).
// Element [0] is the view/table header:
//   uTile      = tableMask (8191)
//   vTile      = activeTileCount
//   packedMeta = numPages | (flags << 16)
//   n0         = renderOrigin.x  (updated per view via 32 B partial writeBuffer!)
//   dz_du      = renderOrigin.y
//   dz_dv      = renderOrigin.z
// Elements [1 + bucket] hold tile descriptors:
//   uTile, vTile = floor(u / 128), floor(v / 128)
//   packedMeta   = bits 0..2: dominantAxis6 (0:+Z,1:-Z,2:+X,3:-X,4:+Y,5:-Y)
//                  bits 3..7: page (0..15)
//                  bits 8..11: slotX (0..14)
//                  bits 12..15: slotY (0..14)
//                  bit 16: occupied (1)
//   n0, dz_du, dz_dv = fitted local surface plane: n(uLocal, vLocal) = n0 + dz_du * uLocal + dz_dv * vLocal
struct splatTileEntry_t
{
	int32  uTile;
	int32  vTile;
	uint32 packedMeta;
	float  n0;
	float  dz_du;
	float  dz_dv;
	uint32 areaHint;
	uint32 pad;
};
compile_time_assert( sizeof( splatTileEntry_t ) == 32 );

ID_INLINE uint32 WorldSplatDominantAxis6( const idVec3& n )
{
	const float ax = idMath::Fabs( n.x );
	const float ay = idMath::Fabs( n.y );
	const float az = idMath::Fabs( n.z );
	if( az >= ax && az >= ay )
	{
		return ( n.z >= 0.0f ) ? 0u : 1u;
	}
	if( ax >= ay )
	{
		return ( n.x >= 0.0f ) ? 2u : 3u;
	}
	return ( n.y >= 0.0f ) ? 4u : 5u;
}

ID_INLINE uint32 WorldSplatHashKey( int32 uTile, int32 vTile, uint32 axis6 )
{
	uint32 h = ( ( uint32 )uTile * 73856093u ) ^ ( ( uint32 )vTile * 19349663u ) ^ ( ( axis6 + 1u ) * 83492791u );
	h ^= ( h >> 16u );
	h *= 0x85ebca6bu;
	h ^= ( h >> 13u );
	return h;
}

class idWorldSplatAtlas
{
public:
	idWorldSplatAtlas();
	~idWorldSplatAtlas();

	bool	ProjectSplat( idRenderWorldLocal* world, const idVec3& origin, const idVec3& dir, float radius, byte splatType, float strength );
	bool	ProjectSplatOnSurface( idRenderWorldLocal* world, const idVec3& hitPoint, const idVec3& hitNormal, const idVec3& streakDir, float radius, byte splatType, float strength );

	void	Clear( idRenderWorldLocal* world );
	void	FreeGpuResources();

	bool	HasActiveSplats() const { return totalActiveTiles.load( std::memory_order_acquire ) > 0; }
	bool	HasPendingGpuWork() const { return hasPendingGpuWork.load( std::memory_order_acquire ); }
	int		GetActiveTileCount() const { return totalActiveTiles.load( std::memory_order_acquire ); }
	int		GetAllocatedPages() const { return allocatedPages; }
	uint32	GetTotalUploadRects() const { return totalUploadRects; }
	uint64	GetTotalUploadBytes() const { return totalUploadBytes; }

	// OA-06: per-area + tile AABB intersection test (lock-free fast-path when 0 active tiles)
	bool	BoundsTouchWorldSplats( int areaIndex, const idBounds& worldBounds ) const;

	// Called in DrawViewInternal BEFORE FillDepthBufferFast / AmbientPass (never inside a render pass!).
	void	FlushToGpu( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, nvrhi::ITexture*& outAtlasTex, nvrhi::IBuffer*& outTileTableBuf );

	void	EncodeRLE( idList<byte>& outBytes ) const;
	bool	DecodeRLE( idRenderWorldLocal* world, const byte* data, int len );

private:
	struct tileSlot_t
	{
		bool     occupied;
		int32    uTile;
		int32    vTile;
		uint32   axis6;
		float    n0;
		float    dz_du;
		float    dz_dv;
		int32    areaHint;
		uint32   lruStamp;
		int32    tableBucket;
		idBounds worldBounds;
	};

	struct areaSplatInfo_t
	{
		int      tileCount;
		idBounds bounds;
	};

	struct dirtyRect_t
	{
		int  x0;
		int  y0;
		int  x1;
		int  y1;
		bool dirty;
	};

	int		MaxPagesAllowed() const;
	void	ClearInternal( idRenderWorldLocal* world );
	int		FindMatchingTile( int32 uTile, int32 vTile, uint32 axis6, float sampleULocal, float sampleVLocal, float sampleN ) const;
	int		AllocateTileSlot( int32 uTile, int32 vTile, uint32 axis6, float n0, float dz_du, float dz_dv, int32 areaHint, bool deferHashRebuild, bool& outEvicted );
	bool	GrowPagePool( int minPages );
	void	RebuildHashTable();
	bool	InsertIntoHashTable( int slotIndex );
	void	ClearTilePixels( int slotIndex );
	void	MarkPageDirty( int page, int x0, int y0, int x1, int y1 );
	void	MarkTableRangeDirty( int firstIdx, int endIdx );
	void	SyncTileGutters( int slotIndex );
	void	AddTileToAreaBounds( idRenderWorldLocal* world, const tileSlot_t& tile );
	void	RebuildAreaSplatBounds( idRenderWorldLocal* world );
	idBounds ComputeTileWorldBounds( const tileSlot_t& tile ) const;

	mutable idSysMutex		mutex;
	std::atomic<int>		totalActiveTiles{ 0 };
	std::atomic<bool>		hasPendingGpuWork{ false };

	byte*					pageData[WORLD_SPLAT_MAX_PAGES_HARD];
	dirtyRect_t				dirtyRects[WORLD_SPLAT_MAX_PAGES_HARD];
	int						allocatedPages;
	int						gpuAllocatedPages;

	idList<tileSlot_t, TAG_RENDER>			tiles;
	idList<splatTileEntry_t, TAG_RENDER>	tableCpu;
	idList<areaSplatInfo_t, TAG_RENDER>		areaSplats;
	idBounds				totalSplatBounds;
	int						activeTileCount;
	uint32					lruCounter;
	bool					tableDirty;
	int						tableDirtyMin;
	int						tableDirtyMax;
	bool					pendingGpuClear;
	bool					headerUploaded;
	idVec3d					lastRenderOrigin;

	idImage*				atlasImage;
	nvrhi::BufferHandle		tileTableBuffer;

	uint32					totalUploadRects;
	uint64					totalUploadBytes;
};

// Lifecycle & console command hooks
void R_WorldSplatsFree( idRenderWorldLocal* world );
void R_WorldSplatsClear( idRenderWorldLocal* world );
void R_WorldSplatsFlushForView( idRenderWorldLocal* world, nvrhi::ICommandList* commandList, const viewDef_t* viewDef, nvrhi::ITexture*& outAtlasTex, nvrhi::IBuffer*& outTileTableBuf );

void R_TestWorldSplats_f( const idCmdArgs& args );
void R_ClearWorldSplats_f( const idCmdArgs& args );
void R_WorldSplatInfo_f( const idCmdArgs& args );

#endif /* !__RENDERWORLD_SPLATS_H__ */
