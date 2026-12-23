/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2026 Robert Beckebans & Unified Renderer contributors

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

#ifndef __TRACESKINCACHE_H__
#define __TRACESKINCACHE_H__

class idRenderEntityLocal;
class idRenderModel;
class idDrawVert;
class idJointMat;
class idVec3;
class idCVar;
struct localTrace_t;
struct traceSkinCacheEntry_t;

#if !defined( DMAP )

extern idCVar r_traceSurfaceCull;
extern idCVar r_traceSkinCache;
extern idCVar r_traceSkinCacheMaxMB;
extern idCVar r_traceSkinZeroWeight;
extern idCVar r_traceVerify;

/*
===============================================================================

	WP-CQ3: Thread-safe bounded position-only skinning cache & trace helpers

===============================================================================
*/

struct traceSkinPin_t
{
	const idVec3*			positions;
	int						numVerts;
	idBounds				bounds;
	bool					hasBounds;

	traceSkinPin_t()
		: positions( NULL )
		, numVerts( 0 )
		, hasBounds( false )
		, entry( NULL )
		, ownedPositions( NULL )
	{
		bounds.Clear();
	}

	~traceSkinPin_t()
	{
		Release();
	}

	void					Release();
	bool					IsValid() const
	{
		return positions != NULL && numVerts > 0;
	}

	// Internal binding helpers used by tr_trace.cpp
	void					BindCacheEntry( traceSkinCacheEntry_t* inEntry, const idVec3* inPositions, int inNumVerts, const idBounds& inBounds );
	void					BindOwnedFallback( idVec3* inOwnedPositions, int inNumVerts, const idBounds& inBounds );

private:
	traceSkinCacheEntry_t*	entry;
	idVec3*					ownedPositions;

	traceSkinPin_t( const traceSkinPin_t& ) = delete;
	traceSkinPin_t&			operator=( const traceSkinPin_t& ) = delete;
};

// Single-pass line trace against pre-skinned local-space idVec3 vertex positions.
localTrace_t R_LocalTracePositions( const idVec3& start, const idVec3& end, const float radius,
									const idVec3* positions, int numVerts,
									const triIndex_t* indexes, int numIndexes );

// Computes skinMats[j] = posedJoints[j] * invDefaultPose[j] respecting com_simdMode.
// outSkinMats must have capacity >= SIMD_ROUND_JOINTS( numJoints ) and be 16-byte aligned.
void R_TraceSkinComputeJoints( idJointMat* outSkinMats, int numJoints,
							   const idJointMat* posedJoints, const idJointMat* invDefaultPose );

// Skins vertex positions only using precomputed skinMats, respecting com_simdMode and r_traceSkinZeroWeight.
void R_TraceSkinPositions( idVec3* outPositions, const idDrawVert* verts, int numVerts,
						   const idJointMat* skinMats, int numJoints );

// Fast O(1) lookup + MRU pin for an already-cached surface. Returns false on cache miss.
bool R_TraceSkinCache_TryPinSurface( const idRenderEntityLocal* owner, const idRenderModel* model,
									 uint64 poseVersion, int surfaceNum, int numVerts,
									 traceSkinPin_t& outPin );

// Skins and caches (or binds an owned fallback for) local-space positions for a surface after a cache miss.
bool R_TraceSkinCache_AcquireSurface( const idRenderEntityLocal* owner, const idRenderModel* model,
									  uint64 poseVersion, int surfaceNum,
									  const idDrawVert* verts, int numVerts,
									  const idJointMat* skinMats,
									  int numJoints, traceSkinPin_t& outPin );

void R_TraceSkinCache_InvalidateEntity( const idRenderEntityLocal* owner );
void R_TraceSkinCache_PurgeModel( const idRenderModel* model );
void R_TraceSkinCache_PurgeAll();
void R_TraceSkinCacheStats_f( const idCmdArgs& args );

#else // defined( DMAP )

ID_INLINE void R_TraceSkinCache_InvalidateEntity( const idRenderEntityLocal* owner )
{
	( void )owner;
}
ID_INLINE void R_TraceSkinCache_PurgeModel( const idRenderModel* model )
{
	( void )model;
}
ID_INLINE void R_TraceSkinCache_PurgeAll()
{
}

#endif // !defined( DMAP )

#endif /* !__TRACESKINCACHE_H__ */
