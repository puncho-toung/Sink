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

#ifndef __CLIP_LOCAL_H__
#define __CLIP_LOCAL_H__

// CQ2: contiguous hot/cold leaf storage so misses never dereference idClipModel or clipLink_t.
// Kept pure POD so rebuild copies stay warning-free on every compiler.
typedef struct clipPackHot_s
{
	float					minX;
	float					minY;
	float					minZ;
	float					maxX;
	float					maxY;
	float					maxZ;
	int						activeContents;	// enabled ? contents : 0; 0 for disabled models and tombstones
	int						live;			// 1 while occupied, 0 for tombstone (read only by CENSUS and rebuild)
} clipPackHot_t;
compile_time_assert( sizeof( clipPackHot_t ) == 32 );

typedef struct clipPackCold_s
{
	idClipModel* 			clipModel;
	struct clipLink_s* 		link;
} clipPackCold_t;

// Stored immediately ahead of packHot in one Mem_Alloc block so clipSector_t stays 32 bytes
// and queries never touch this header.
typedef struct clipPackHeader_s
{
	int						live;			// live entries in the sector
	int						cap;			// allocated slots in packHot and packCold
	int						pad[2];
} clipPackHeader_t;
compile_time_assert( sizeof( clipPackHeader_t ) == 16 );

typedef struct clipSector_s
{
	int						axis;			// -1 = leaf node
	union
	{
		float				dist;			// internal node: split plane distance
		int					packUsed;		// leaf node: high-water slot count in leaf.packHot
	};
	union
	{
		struct clipSector_s* children[2];	// internal node
		struct
		{
			clipPackHot_t* 	packHot;		// leaf node: contiguous 32-byte hot entries (NULL if empty)
			clipPackCold_t* packCold;		// leaf node: parallel cold entries (clipModel, link)
		} leaf;
	};
	struct clipLink_s* 		clipLinks;		// leaf node: legacy doubly linked list
} clipSector_t;

typedef struct clipLink_s
{
	idClipModel* 			clipModel;
	struct clipSector_s* 	sector;
	struct clipLink_s* 		prevInSector;
	struct clipLink_s* 		nextInSector;
	struct clipLink_s* 		nextLink;
	int						packSlot;		// CQ2: index into sector->leaf.packHot / packCold (fits in 16B allocator padding)
} clipLink_t;

typedef struct listParms_s
{
	idBounds		bounds;
	int				contentMask;
	idClipModel**		list;
	int				count;
	int				maxCount;
	//puncho start - WP-U0: set and counted only by the CENSUS walk
	int				nodes;
	int				sectors;
	int				links;
	int				repeats;
	//puncho end
} listParms_t;

// WP-CQ4: thread-safe gather parameters writing exclusively into a worker clipQueryContext_t.
typedef struct ctxListParms_s
{
	idBounds		bounds;
	int				contentMask;
	idClipModel**	list;
	int				count;
	int				maxCount;
	uint32*			touchStamps;
	int				touchStampsCap;
	uint32			touchCount;
	uint64*			capHits;
	bool			parallelWorker;
} ctxListParms_t;

typedef struct trmCache_s
{
	idTraceModel			trm;
	idBounds				expandedBounds;	// WP-CQ1: trm.bounds (enclosing all verts) expanded by 1e-3f
	int						refCount;
	float					volume;
	idVec3					centerOfMass;
	idMat3					inertiaTensor;
} trmCache_t;

static const float CLIP_TRM_BOUNDS_EXPAND = 1e-3f;

static ID_INLINE idBounds Clip_ExpandTraceModelBounds( const idTraceModel& trm )
{
	idBounds b = trm.bounds;
	if( !b.IsCleared() )
	{
		for( int i = 0; i < trm.numVerts; i++ )
		{
			b.AddPoint( trm.verts[i] );
		}
		b.ExpandSelf( CLIP_TRM_BOUNDS_EXPAND );
	}
	return b;
}

extern idCVar g_clipSectorPack;
extern idCVar g_clipCull;
extern idCVar g_clipCullVerify;
#if !defined( ID_RETAIL )
extern idCVar g_clipSectorVerify;
#endif

extern idVec3 vec3_boxEpsilon;
extern idBlockAlloc<clipLink_t, 1024> clipLinkAllocator;

void Clip_FreeSectorPacks( clipSector_t* sectors, int count );
int Clip_GetUnsavedTraceModelCacheCount();

#if !defined( ID_RETAIL )
void Clip_GetSectorVerifyCounts( uint64& checks, uint64& diffs );
void Clip_SetSectorVerifyCounts( uint64 checks, uint64 diffs );
void Clip_GetCullCounts( uint64& passed, uint64& activeCulled, uint64& dryCulled, uint64& violation );
void Clip_SetCullCounts( uint64 passed, uint64 activeCulled, uint64 dryCulled, uint64 violation );
#endif

#endif /* !__CLIP_LOCAL_H__ */
