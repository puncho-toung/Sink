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

#include <cmath>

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


constexpr int SJ_FLUID_CLIP_MASK = CONTENTS_WATER | CONTENTS_SLIME | CONTENTS_LAVA | CONTENTS_BLOOD;


/*
============
idClip::TraceModelForClipModel
============
*/
ID_INLINE const idTraceModel* idClip::TraceModelForClipModel( const idClipModel* mdl ) const
{
	if( !mdl )
	{
		return NULL;
	}
	else
	{
		if( !mdl->IsTraceModel() )
		{
			if( mdl->GetEntity() )
			{
				gameLocal.Error( "TraceModelForClipModel: clip model %d on '%s' is not a trace model\n", mdl->GetId(), mdl->GetEntity()->name.c_str() );
			}
			else
			{
				gameLocal.Error( "TraceModelForClipModel: clip model %d is not a trace model\n", mdl->GetId() );
			}
		}
		return idClipModel::GetCachedTraceModel( mdl->traceModelIndex );
	}
}

// WP-CQ1: swept world/local OBB slab culling helpers.
// Matrix convention verified against neo/idlib/math/Matrix.h:547-660, Bounds.cpp:271-287,
// and neo/cm/CollisionModel_translate.cpp:896,907,997-1035:
//   - idMat3 stores basis vectors in mat[0..2]; v * M == M * v == v.x*M[0] + v.y*M[1] + v.z*M[2].
//   - (A * B)[i] = A[i] * B, so (v * A) * B == v * (A * B).
//   - CM inverse transform for orthonormal modelAxis: invModelAxis = modelAxis.Transpose(),
//     v_local = (v_world - modelOrigin) * invModelAxis, R_local = trmAxis * invModelAxis.
//   - Projected half-extent along target axis j: sum_k |R[k][j]| * e[k].
static const float CLIP_CULL_MAX_COORD = 131072.0f;

enum clipCullStage_t
{
	CLIP_CULL_NONE = 0,
	CLIP_CULL_WORLD_RENDER = 1,
	CLIP_CULL_WORLD_AABB = 2,
	CLIP_CULL_LOCAL_OBB = 3
};


typedef struct clipCullQuery_s
{
	bool		valid;				// false -> bypass all fast culls
	bool		isPoint;			// true for point trace or degenerate zero-size trm
	bool		trmRotated;			// true if !isPoint && trmAxis.IsRotated()
	idVec3		start;				// raw query start (used by render-model Stage 1)
	idVec3		dir;				// end - start
	float		radius;				// render-model trace sphere radius
	idVec3		p0;					// world center of trm at t=0 (= start + c * trmAxis)
	idVec3		e;					// local half-extents of 1e-3f-expanded trmBounds
	idVec3		wExt;				// world half-extents of (trmAxis, e) + 1e-3f
	idMat3		trmAxis;			// query trmAxis
} clipCullQuery_t;

static ID_INLINE bool Clip_IsFiniteCoord( const float v )
{
	return std::isfinite( v ) && idMath::Fabs( v ) < CLIP_CULL_MAX_COORD;
}

static ID_INLINE bool Clip_IsFiniteVec3( const idVec3& v )
{
	return Clip_IsFiniteCoord( v.x ) && Clip_IsFiniteCoord( v.y ) && Clip_IsFiniteCoord( v.z );
}

static ID_INLINE bool Clip_IsFiniteBounds( const idBounds& b )
{
	return Clip_IsFiniteVec3( b[0] ) && Clip_IsFiniteVec3( b[1] ) &&
		   b[0][0] <= b[1][0] && b[0][1] <= b[1][1] && b[0][2] <= b[1][2];
}

static const float CLIP_AXIS_ORTHO_EPS = 1e-4f;

static ID_INLINE bool Clip_IsAxisOrthonormal( const idMat3& axis )
{
	for( int k = 0; k < 3; k++ )
	{
		if( !std::isfinite( axis[k].x ) || !std::isfinite( axis[k].y ) || !std::isfinite( axis[k].z ) )
		{
			return false;
		}
		if( idMath::Fabs( axis[k].LengthSqr() - 1.0f ) > CLIP_AXIS_ORTHO_EPS )
		{
			return false;
		}
	}
	if( idMath::Fabs( axis[0] * axis[1] ) > CLIP_AXIS_ORTHO_EPS ||
		idMath::Fabs( axis[0] * axis[2] ) > CLIP_AXIS_ORTHO_EPS ||
		idMath::Fabs( axis[1] * axis[2] ) > CLIP_AXIS_ORTHO_EPS )
	{
		return false;
	}
	return true;
}

// IEEE-754 NaN-safe swept slab test on t in [0, tLimit] against [boxMin, boxMax].
// Any NaN or grazing intersection within SLAB_EPS conservatively returns true (never false-culls).
static ID_INLINE bool Clip_SweptSlabIntersectsAABB(
	const idVec3& p0,
	const idVec3& dir,
	const idVec3& boxMin,
	const idVec3& boxMax,
	const float tLimit )
{
	static const float SLAB_EPS = 1e-5f;
	float tMin = -SLAB_EPS;
	float tMax = tLimit + SLAB_EPS;

	for( int i = 0; i < 3; i++ )
	{
		const float d = dir[i];
		const float o = p0[i];
		const float bMin = boxMin[i];
		const float bMax = boxMax[i];

		if( idMath::Fabs( d ) <= 1e-20f )
		{
			const float o1 = o + d * tLimit;
			const float segMin = ( o < o1 ) ? o : o1;
			const float segMax = ( o > o1 ) ? o : o1;
			if( segMax < bMin || segMin > bMax )
			{
				return false;
			}
			continue;
		}

		const float invD = 1.0f / d;
		float t0 = ( bMin - o ) * invD;
		float t1 = ( bMax - o ) * invD;
		if( t0 > t1 )
		{
			const float tmp = t0;
			t0 = t1;
			t1 = tmp;
		}

		if( t0 > tMin )
		{
			tMin = t0;
		}
		if( t1 < tMax )
		{
			tMax = t1;
		}

		if( tMin > tMax + SLAB_EPS )
		{
			return false;
		}
	}

	return true;
}

static ID_INLINE void Clip_InitCullQuery(
	clipCullQuery_t& q,
	const idVec3& start,
	const idVec3& end,
	const idTraceModel* trm,
	const idBounds* cachedExpandedBounds,
	const idMat3& trmAxis,
	const float radius )
{
	q.valid = false;
	q.isPoint = true;
	q.trmRotated = false;
	q.start = start;
	q.dir = end - start;
	q.radius = radius;
	q.p0 = start;
	q.e.Set( CLIP_TRM_BOUNDS_EXPAND, CLIP_TRM_BOUNDS_EXPAND, CLIP_TRM_BOUNDS_EXPAND );
	q.wExt.Set( CLIP_TRM_BOUNDS_EXPAND + 1e-3f, CLIP_TRM_BOUNDS_EXPAND + 1e-3f, CLIP_TRM_BOUNDS_EXPAND + 1e-3f );
	q.trmAxis = mat3_identity;

	// Guard 1: finite world coordinate guard (< 131072.0f) on start, end, dir, radius
	if( !Clip_IsFiniteVec3( start ) || !Clip_IsFiniteVec3( end ) ||
		!std::isfinite( q.dir.x ) || !std::isfinite( q.dir.y ) || !std::isfinite( q.dir.z ) ||
		!std::isfinite( radius ) || radius < 0.0f || radius >= CLIP_CULL_MAX_COORD )
	{
		return;
	}

	if( trm != NULL )
	{
		// Match CollisionModel_translate.cpp:902 degenerate zero-size point-trace branch
		const bool degenerateZero = ( trm->bounds[1][0] - trm->bounds[0][0] <= 0.0f &&
									  trm->bounds[1][1] - trm->bounds[0][1] <= 0.0f &&
									  trm->bounds[1][2] - trm->bounds[0][2] <= 0.0f );
		if( !degenerateZero )
		{
			if( trm->numVerts <= 0 || !Clip_IsFiniteBounds( trm->bounds ) )
			{
				return;
			}
			const bool trmRotated = trmAxis.IsRotated();
			if( trmRotated && !Clip_IsAxisOrthonormal( trmAxis ) )
			{
				return;
			}

			const idBounds trmBounds = ( cachedExpandedBounds != NULL )
				? *cachedExpandedBounds
				: Clip_ExpandTraceModelBounds( *trm );
			if( !Clip_IsFiniteBounds( trmBounds ) )
			{
				return;
			}

			const idVec3 c = ( trmBounds[0] + trmBounds[1] ) * 0.5f;
			const idVec3 e = ( trmBounds[1] - trmBounds[0] ) * 0.5f;
			const idVec3 cWorld = trmRotated ? ( c * trmAxis ) : c;
			const idVec3 p0 = start + cWorld;
			const idVec3 p1 = end + cWorld;
			if( !Clip_IsFiniteVec3( p0 ) || !Clip_IsFiniteVec3( p1 ) )
			{
				return;
			}

			idVec3 wExt;
			if( trmRotated )
			{
				for( int j = 0; j < 3; j++ )
				{
					wExt[j] = idMath::Fabs( trmAxis[0][j] ) * e[0] +
							  idMath::Fabs( trmAxis[1][j] ) * e[1] +
							  idMath::Fabs( trmAxis[2][j] ) * e[2] + 1e-3f;
				}
			}
			else
			{
				wExt[0] = e[0] + 1e-3f;
				wExt[1] = e[1] + 1e-3f;
				wExt[2] = e[2] + 1e-3f;
			}

			q.isPoint = false;
			q.trmRotated = trmRotated;
			q.p0 = p0;
			q.e = e;
			q.wExt = wExt;
			q.trmAxis = trmAxis;
		}
		else if( trm->bounds[0][0] > trm->bounds[1][0] ||
				 trm->bounds[0][1] > trm->bounds[1][1] ||
				 trm->bounds[0][2] > trm->bounds[1][2] )
		{
			return;
		}
	}

	q.valid = true;
}

static ID_INLINE clipCullStage_t Clip_ShouldCullCandidate(
	const clipCullQuery_t& q,
	const idClipModel* touch,
	const bool touchHasCollisionModel )
{
	if( !q.valid )
	{
		return CLIP_CULL_NONE;
	}

	const idBounds& absBounds = touch->GetAbsBounds();
	if( !Clip_IsFiniteBounds( absBounds ) )
	{
		return CLIP_CULL_NONE;
	}

	// Render-model candidate: run ONLY Stage 1 world-space slab test against touch->absBounds
	// matching TraceRenderModel's touch->absBounds.Expand( radius ).LineIntersection( start, end ).
	// 0.125f safety slack covers > 8 float32 ULPs even near the 131072 world coordinate boundary.
	if( touch->IsRenderModel() )
	{
		const float rMargin = q.radius + 0.125f;
		const idVec3 bMin( absBounds[0].x - rMargin, absBounds[0].y - rMargin, absBounds[0].z - rMargin );
		const idVec3 bMax( absBounds[1].x + rMargin, absBounds[1].y + rMargin, absBounds[1].z + rMargin );
		if( !Clip_SweptSlabIntersectsAABB( q.start, q.dir, bMin, bMax, 1.0f ) )
		{
			return CLIP_CULL_WORLD_RENDER;
		}
		return CLIP_CULL_NONE;
	}

	// Guard: a clip model with neither a loaded CM nor a trace model falls back to world handle 0 in Handle().
	if( !touchHasCollisionModel )
	{
		return CLIP_CULL_NONE;
	}

	const idVec3& touchOrigin = touch->GetOrigin();
	const idBounds& touchBounds = touch->GetBounds();
	if( !Clip_IsFiniteVec3( touchOrigin ) || !Clip_IsFiniteBounds( touchBounds ) )
	{
		return CLIP_CULL_NONE;
	}

	const idMat3& touchAxis = touch->GetAxis();
	const bool touchRotated = touchAxis.IsRotated();

	// Contract 5.1 non-orthonormal touch->axis guard:
	// Scaled idStaticEntity packs scale into touch->axis while CollisionModel_translate.cpp:896 uses Transpose(),
	// inverting scale (e.g. a 0.5x entity collides at 2.0x in CM, larger than absBounds).
	// Bypass BOTH Stage 1 and Stage 2 whenever touch->axis is non-orthonormal.
	if( touchRotated && !Clip_IsAxisOrthonormal( touchAxis ) )
	{
		return CLIP_CULL_NONE;
	}

	// Stage 1: World-space swept AABB slab test on [0, 1.0f] for UNROTATED candidates only.
	// Full [0, 1.0f] range is required because Clip passes full (start, end) to CM::Translation and shallow-angle
	// CM_CLIP_EPSILON backup can yield trace.fraction < results.fraction from a polygon entered at t > results.fraction.
	// Rotated candidates skip Stage 1 and go straight to Stage 2 (candidate local-space OBB), avoiding both
	// forward-vs-Transpose divergence on offset near-unit axes and world-AABB non-conservatism on Motion's
	// rotation-inflated gathers (where CM prefilters in candidate local axes).
	if( !touchRotated )
	{
		const idVec3 p1 = q.p0 + q.dir;
		const float maxWorldCoord = Max(
			Max( Max( idMath::Fabs( q.p0.x ), idMath::Fabs( q.p0.y ) ), Max( idMath::Fabs( q.p0.z ), idMath::Fabs( p1.x ) ) ),
			Max( Max( idMath::Fabs( p1.y ), idMath::Fabs( p1.z ) ),
				 Max( Max( idMath::Fabs( absBounds[0].x ), idMath::Fabs( absBounds[1].x ) ),
					  Max( Max( idMath::Fabs( absBounds[0].y ), idMath::Fabs( absBounds[1].y ) ),
						   Max( idMath::Fabs( absBounds[0].z ), idMath::Fabs( absBounds[1].z ) ) ) ) ) );
		const float worldSlack = Max( 2e-3f, 2e-6f * maxWorldCoord );
		const idVec3 wPad( q.wExt.x + worldSlack, q.wExt.y + worldSlack, q.wExt.z + worldSlack );
		const idVec3 wMin = absBounds[0] - wPad;
		const idVec3 wMax = absBounds[1] + wPad;
		if( !Clip_SweptSlabIntersectsAABB( q.p0, q.dir, wMin, wMax, 1.0f ) )
		{
			return CLIP_CULL_WORLD_AABB;
		}
		return CLIP_CULL_NONE;
	}

	// Stage 2: Candidate local-space OBB slab test (touch->axis is rotated & orthonormal).
	const idMat3 invModelAxis = touchAxis.Transpose();
	const idVec3 lp0 = ( q.p0 - touchOrigin ) * invModelAxis;
	const idVec3 ldir = q.dir * invModelAxis;
	if( !std::isfinite( lp0.x ) || !std::isfinite( lp0.y ) || !std::isfinite( lp0.z ) ||
		!std::isfinite( ldir.x ) || !std::isfinite( ldir.y ) || !std::isfinite( ldir.z ) )
	{
		return CLIP_CULL_NONE;
	}

	const idVec3 lp1 = lp0 + ldir;
	const float maxLocalCoord = Max(
		Max( Max( idMath::Fabs( lp0.x ), idMath::Fabs( lp0.y ) ), Max( idMath::Fabs( lp0.z ), idMath::Fabs( lp1.x ) ) ),
		Max( Max( idMath::Fabs( lp1.y ), idMath::Fabs( lp1.z ) ),
			 Max( Max( idMath::Fabs( touchBounds[0].x ), idMath::Fabs( touchBounds[1].x ) ),
				  Max( Max( idMath::Fabs( touchBounds[0].y ), idMath::Fabs( touchBounds[1].y ) ),
					   Max( idMath::Fabs( touchBounds[0].z ), idMath::Fabs( touchBounds[1].z ) ) ) ) ) );
	const float floatSlack = Max( 2e-3f, 2e-6f * maxLocalCoord );

	idVec3 lExt;
	if( q.isPoint )
	{
		const float pointPad = CM_BOX_EPSILON + floatSlack;
		lExt.Set( pointPad, pointPad, pointPad );
	}
	else
	{
		const idMat3 rLocal = q.trmRotated ? ( q.trmAxis * invModelAxis ) : invModelAxis;
		for( int j = 0; j < 3; j++ )
		{
			lExt[j] = idMath::Fabs( rLocal[0][j] ) * q.e[0] +
					  idMath::Fabs( rLocal[1][j] ) * q.e[1] +
					  idMath::Fabs( rLocal[2][j] ) * q.e[2] + CM_BOX_EPSILON + floatSlack;
		}
	}

	const idVec3 lMin = touchBounds[0] - lExt;
	const idVec3 lMax = touchBounds[1] + lExt;
	if( !Clip_SweptSlabIntersectsAABB( lp0, ldir, lMin, lMax, 1.0f ) )
	{
		return CLIP_CULL_LOCAL_OBB;
	}

	return CLIP_CULL_NONE;
}


/*
============
idClip::TestHugeTranslation
============
*/
static ID_INLINE bool TestHugeTranslation( trace_t& results, const idClipModel* mdl, const idTraceModel* trm, const idVec3& start, const idVec3& end, const idMat3& trmAxis )
{
	if( ( mdl != NULL || trm != NULL ) && ( end - start ).LengthSqr() > Square( CM_MAX_TRACE_DIST ) )
	{
#ifndef CTF
		// May be important: This occurs in CTF when a player connects and spawns
		// in the PVS of a player that has a flag that is spawning the idMoveableItem
		// "nuggets".  The error seems benign and the assert was getting in the way
		// of testing.
		assert( 0 );
#endif

		results.fraction = 0.0f;
		results.endpos = start;
		results.endAxis = trmAxis;
		memset( &results.c, 0, sizeof( results.c ) );
		results.c.point = start;

		if( mdl != NULL )
		{
			if( mdl->GetEntity() )
			{
				gameLocal.Printf( "huge translation for clip model %d on entity %d '%s'\n", mdl->GetId(), mdl->GetEntity()->entityNumber, mdl->GetEntity()->GetName() );
			}
			else
			{
				gameLocal.Printf( "huge translation for clip model %d\n", mdl->GetId() );
			}
		}
		else
		{
			gameLocal.Printf( "huge translation for stack trace model\n" );
		}
		return true;
	}
	return false;
}

#endif /* !__CLIP_LOCAL_H__ */
