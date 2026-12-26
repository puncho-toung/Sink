/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014 Robert Beckebans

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

#include <cmath>

#include "RenderCommon.h"
#include "RenderWorld_lightsets.h"	// TRACK J ( WP-J29 )
#include "VolumetricFog.h"			// WP-R5: R_VolumetricFogGatherLightGridAreas

// TRACK J ( WP-J17 ): the projection's centre offsets ( GLMatrix.cpp ), for the cascades' split radius ( R_SetupSplitFrustums )
extern idCVar r_centerX;
extern idCVar r_centerY;

/*
==========================================================================================

FRAME MEMORY ALLOCATION

==========================================================================================
*/

static const unsigned int FRAME_ALLOC_ALIGNMENT = 128;
//puncho - E-R43-15 (2R R4.3 follow-up): 128 MiB a frame, was 64; the three frames' buffers are allocated once. By the sizes
// Opus reviewer D measured, a view of all 65,536 definitions, each one surface lit and shadowed by the sun, takes about
// 69 MiB: 1,087 bytes a definition (a 512-byte view entity; 128 bytes each for its draw surface, the lit copy and the
// shadow copy; an 8-byte pointer and sort key; one byte for each of the 175 lights at the light walk), and the lists
static const unsigned int MAX_FRAME_MEMORY = 128 * 1024 * 1024;	// larger so that we can noclip on PC for dev purposes

idFrameData		smpFrameData[NUM_FRAME_DATA];
idFrameData* 	frameData;
unsigned int	smpFrame;

//#define TRACK_FRAME_ALLOCS

#if defined( TRACK_FRAME_ALLOCS )
	idSysInterlockedInteger frameAllocTypeCount[FRAME_ALLOC_MAX];
	int frameHighWaterTypeCount[FRAME_ALLOC_MAX];
#endif

/*
====================
R_ToggleSmpFrame
====================
*/
void R_ToggleSmpFrame()
{
	// update the highwater mark
	if( frameData->frameMemoryAllocated.GetValue() > frameData->highWaterAllocated )
	{
		frameData->highWaterAllocated = frameData->frameMemoryAllocated.GetValue();
#if defined( TRACK_FRAME_ALLOCS )
		frameData->highWaterUsed = frameData->frameMemoryUsed.GetValue();
		for( int i = 0; i < FRAME_ALLOC_MAX; i++ )
		{
			frameHighWaterTypeCount[i] = frameAllocTypeCount[i].GetValue();
		}
#endif
	}

	// switch to the next frame
	smpFrame++;
	R_SsrRtReclaimFramePayloads( smpFrame % NUM_FRAME_DATA );
	frameData = &smpFrameData[smpFrame % NUM_FRAME_DATA];

	// reset the memory allocation

	// RB: 64 bit fixes, changed unsigned int to uintptr_t
	const uintptr_t bytesNeededForAlignment = FRAME_ALLOC_ALIGNMENT - ( ( uintptr_t )frameData->frameMemory & ( FRAME_ALLOC_ALIGNMENT - 1 ) );
	// RB end

	frameData->frameMemoryAllocated.SetValue( bytesNeededForAlignment );
	frameData->frameMemoryUsed.SetValue( 0 );

#if defined( TRACK_FRAME_ALLOCS )
	for( int i = 0; i < FRAME_ALLOC_MAX; i++ )
	{
		frameAllocTypeCount[i].SetValue( 0 );
	}
#endif

	// clear the command chain and make a RC_NOP command the only thing on the list
	frameData->cmdHead = frameData->cmdTail = ( emptyCommand_t* )R_FrameAlloc( sizeof( *frameData->cmdHead ), FRAME_ALLOC_DRAW_COMMAND );
	frameData->cmdHead->commandId = RC_NOP;
	frameData->cmdHead->next = NULL;
}

/*
=====================
R_ShutdownFrameData
=====================
*/
void R_ShutdownFrameData()
{
	R_SsrRtReclaimAllPayloads();
	frameData = NULL;
	for( int i = 0; i < NUM_FRAME_DATA; i++ )
	{
		Mem_Free16( smpFrameData[i].frameMemory );
		smpFrameData[i].frameMemory = NULL;
	}
}

/*
=====================
R_InitFrameData
=====================
*/
void R_InitFrameData()
{
	R_ShutdownFrameData();

	for( int i = 0; i < NUM_FRAME_DATA; i++ )
	{
		smpFrameData[i].frameMemory = ( byte* ) Mem_Alloc16( MAX_FRAME_MEMORY, TAG_RENDER );
	}

	// must be set before calling R_ToggleSmpFrame()
	frameData = &smpFrameData[ 0 ];

	R_ToggleSmpFrame();
}

/*
================
R_FrameAlloc

This data will be automatically freed when the
current frame's back end completes.

This should only be called by the front end.  The
back end shouldn't need to allocate memory.

All temporary data, like dynamic tesselations
and local spaces are allocated here.

All memory is cache-line-cleared for the best performance.
================
*/
void* R_FrameAlloc( int bytes, frameAllocType_t type )
{
#if defined( TRACK_FRAME_ALLOCS )
	frameData->frameMemoryUsed.Add( bytes );
	frameAllocTypeCount[type].Add( bytes );
#endif

	bytes = ( bytes + FRAME_ALLOC_ALIGNMENT - 1 ) & ~( FRAME_ALLOC_ALIGNMENT - 1 );

	// thread safe add
	int	end = frameData->frameMemoryAllocated.Add( bytes );
	if( end > MAX_FRAME_MEMORY )
	{
		idLib::Error( "R_FrameAlloc ran out of memory. bytes = %d, end = %d, highWaterAllocated = %d\n", bytes, end, frameData->highWaterAllocated );
	}

	byte* ptr = frameData->frameMemory + end - bytes;

	// cache line clear the memory
	for( int offset = 0; offset < bytes; offset += CACHE_LINE_SIZE )
	{
		ZeroCacheLine( ptr, offset );
	}

	return ptr;
}

/*
==================
R_ClearedFrameAlloc
==================
*/
void* R_ClearedFrameAlloc( int bytes, frameAllocType_t type )
{
	// NOTE: every allocation is cache line cleared
	return R_FrameAlloc( bytes, type );
}

/*
==========================================================================================

FONT-END STATIC MEMORY ALLOCATION

==========================================================================================
*/

/*
=================
R_StaticAlloc
=================
*/
void* R_StaticAlloc( int bytes, const memTag_t tag )
{
	tr.pc.c_alloc++;

	void* buf = Mem_Alloc( bytes, tag );

	// don't exit on failure on zero length allocations since the old code didn't
	if( buf == NULL && bytes != 0 )
	{
		common->FatalError( "R_StaticAlloc failed on %i bytes", bytes );
	}
	return buf;
}

/*
=================
R_ClearedStaticAlloc
=================
*/
void* R_ClearedStaticAlloc( int bytes )
{
	void* buf = R_StaticAlloc( bytes );
	memset( buf, 0, bytes );
	return buf;
}

/*
=================
R_StaticFree
=================
*/
void R_StaticFree( void* data )
{
	tr.pc.c_free++;
	Mem_Free( data );
}

/*
==========================================================================================

FONT-END RENDERING

==========================================================================================
*/

//puncho start - camera-relative WP-CRV: dumpSortKeys (RenderVerify.cpp) sets this around one frame it builds on the main thread
extern bool verifySortKeys;
void R_VerifyPrintSortKeys( const viewDef_t* viewDef, drawSurf_t* const* drawSurfs, const uint64* keys, const int numDrawSurfs );
//puncho end

// track F ( F7j ): the opaque surfaces of a world area model sorted as one block at the area's depth ( see below )
idCVar r_sortAreaSurfaces( "r_sortAreaSurfaces", "1", CVAR_RENDERER | CVAR_BOOL, "sort the opaque surfaces of a world area together at the area's depth, in the model's order, so neighbouring chunks draw one after another; 0 = each surface at its own depth" );

/*
=================
R_SortDrawSurfs
=================
*/
static void R_SortDrawSurfs( drawSurf_t** drawSurfs, const int numDrawSurfs )
{
#if 1

	//puncho - sort index (2R R4.3): a key's low DRAWSURF_SORT_INDEX_BITS hold the surface's position, so one view sorts at
	// most MAX_SORTED_DRAW_SURFS. R_RenderView has cut the count to r_maxSortedDrawSurfs before; a count that is still
	// outside is refused here, before the keys are allocated, and the list stays in the order it was linked
	if( numDrawSurfs < 0 || numDrawSurfs > MAX_SORTED_DRAW_SURFS )
	{
		return;
	}

	// the keys come from frame memory (MAX_FRAME_MEMORY = 128 MiB). They were moved off the stack because at
	// 8 bytes a surface, 65k took 512 KiB (half of a 1 MiB thread stack) and 262,144 takes 2 MiB
	uint64* indices = ( uint64* )R_FrameAlloc( numDrawSurfs * sizeof( indices[0] ), FRAME_ALLOC_DRAW_SURFACE_POINTER );

	// sort the draw surfs in descending key order ( the quicksort below puts larger keys first ), so:
	// 1. sort value: SS_POST_PROCESS - sort, largest first, so the smallest material sort draws first
	// 2. dist: the depth of the bounds' nearest point, largest first, so within one sort value the
	//    surface whose nearest point is farthest draws first; under reversed-Z the key is built from
	//    1 - that depth, so the same surfaces keep the same order in both conventions
	// 3. index: numDrawSurfs - 1 - i, largest first, so equal keys keep their submission order; the last surface has 0
	for( int i = 0; i < numDrawSurfs; i++ )
	{
		float sort = SS_POST_PROCESS - drawSurfs[i]->sort;
		assert( sort >= 0.0f );
		if( !( sort > 0.0f ) )
		{
			sort = 0.0f;	// ensure positive +0.0f sign bit (and clamp NaN) so (sortBits >> 2) stays strictly non-negative
		}
		uint32 sortBits = 0;
		memcpy( &sortBits, &sort, sizeof( sortBits ) );

		uint64 dist = 0;
		if( drawSurfs[i]->frontEndGeo != NULL )
		{
			float min = 0.0f;
			float max = 1.0f;
			// track F ( F7j ): an opaque surface of a world area model takes its area's depth, so the area's surfaces stay
			// together in submission order ( the model's surface order, reversed ): neighbouring chunks of one material
			// draw one after another in the depth-equal passes and the frame changes state less. Between areas, and for
			// every other surface, the order is as before
			const idRenderEntityLocal* def = drawSurfs[i]->space->entityDef;
			const bool areaOrder = drawSurfs[i]->sort == SS_OPAQUE && def != NULL && def->parms.hModel != NULL &&
								   ( ( r_sortAreaSurfaces.GetBool() && def->parms.hModel->IsStaticWorldModel() ) ||
									 ( r_sortModelSurfaces.GetBool() && def->parms.hModel->IsDynamicModel() == DM_STATIC && !def->parms.hModel->IsStaticWorldModel() ) );
			idRenderMatrix::DepthBoundsForBounds( min, max, drawSurfs[i]->space->mvp, areaOrder ? def->localReferenceBounds : drawSurfs[i]->frontEndGeo->bounds );
#if ID_REVERSED_Z
			// the nearest point is the maximum depth; 1 - it keeps today's descending order
			dist = idMath::Ftoui16( ( 1.0f - max ) * 0xFFFF );
#else
			dist = idMath::Ftoui16( min * 0xFFFF );
#endif
		}

		indices[i] = ( ( uint64 )( numDrawSurfs - 1 - i ) & DRAWSURF_SORT_INDEX_MASK ) |
					 ( ( dist & 0xFFFFULL ) << DRAWSURF_SORT_INDEX_BITS ) |
					 ( ( uint64 )( sortBits >> DRAWSURF_SORT_FLOAT_RSHIFT ) << DRAWSURF_SORT_VALUE_SHIFT );
	}

	const int64 MAX_LEVELS = 128;
	int64 lo[MAX_LEVELS];
	int64 hi[MAX_LEVELS];

	// Keep the top of the stack in registers to avoid load-hit-stores.
	int64 st_lo = 0;
	int64 st_hi = numDrawSurfs - 1;
	int64 level = 0;

	for( ; ; )
	{
		int64 i = st_lo;
		int64 j = st_hi;
		if( j - i >= 4 && level < MAX_LEVELS - 1 )
		{
			uint64 pivot = indices[( i + j ) / 2];
			do
			{
				while( indices[i] > pivot )
				{
					i++;
				}
				while( indices[j] < pivot )
				{
					j--;
				}
				if( i > j )
				{
					break;
				}
				uint64 h = indices[i];
				indices[i] = indices[j];
				indices[j] = h;
			}
			while( ++i <= --j );

			// No need for these iterations because we are always sorting unique values.
			//while ( indices[j] == pivot && st_lo < j ) j--;
			//while ( indices[i] == pivot && i < st_hi ) i++;

			assert( level < MAX_LEVELS - 1 );
			lo[level] = i;
			hi[level] = st_hi;
			st_hi = j;
			level++;
		}
		else
		{
			for( ; i < j; j-- )
			{
				int64 m = i;
				for( int64 k = i + 1; k <= j; k++ )
				{
					if( indices[k] < indices[m] )
					{
						m = k;
					}
				}
				uint64 h = indices[m];
				indices[m] = indices[j];
				indices[j] = h;
			}
			if( --level < 0 )
			{
				break;
			}
			st_lo = lo[level];
			st_hi = hi[level];
		}
	}

	//puncho start - camera-relative WP-CRV: the keys exist only here, the loop below overwrites them with pointers
	if( verifySortKeys )
	{
		R_VerifyPrintSortKeys( tr.viewDef, drawSurfs, indices, numDrawSurfs );
	}
	//puncho end

	drawSurf_t** newDrawSurfs = ( drawSurf_t** ) indices;
	for( int i = 0; i < numDrawSurfs; i++ )
	{
		newDrawSurfs[i] = drawSurfs[numDrawSurfs - 1 - ( indices[i] & DRAWSURF_SORT_INDEX_MASK )];
	}
	memcpy( drawSurfs, newDrawSurfs, numDrawSurfs * sizeof( drawSurfs[0] ) );

#else

	struct local_t
	{
		static int R_QsortSurfaces( const void* a, const void* b )
		{
			const drawSurf_t* ea = *( drawSurf_t** )a;
			const drawSurf_t* eb = *( drawSurf_t** )b;
			if( ea->sort < eb->sort )
			{
				return -1;
			}
			if( ea->sort > eb->sort )
			{
				return 1;
			}
			return 0;
		}
	};

	// Add a sort offset so surfaces with equal sort orders still deterministically
	// draw in the order they were added, at least within a given model.
	float sorfOffset = 0.0f;
	for( int i = 0; i < numDrawSurfs; i++ )
	{
		drawSurf[i]->sort += sorfOffset;
		sorfOffset += 0.000001f;
	}

	// sort the drawsurfs
	qsort( drawSurfs, numDrawSurfs, sizeof( drawSurfs[0] ), local_t::R_QsortSurfaces );

#endif
}

// RB begin
static void R_SetupSplitFrustums( viewDef_t* viewDef )
{
	idVec3			planeOrigin;

	const float zNearStart = ( viewDef->renderView.cramZNear ) ? ( r_znear.GetFloat() * 0.25f ) : r_znear.GetFloat();
	float zFarEnd = r_shadowMapSplitFar.GetFloat();

	float zNear = zNearStart;
	float zFar = zFarEnd;

	float lambda = r_shadowMapSplitWeight.GetFloat();
	float ratio = zFarEnd / zNearStart;

	for( int i = 0; i < 6; i++ )
	{
		tr.viewDef->frustumSplitDistances[i] = idMath::INFINITUM;
	}
	// TRACK J ( WP-J17 ): 0 for a frustum the loop below does not make ( the snap then measures the corners )
	memset( tr.viewDef->frustumSplitRadius, 0, sizeof( tr.viewDef->frustumSplitRadius ) );

	for( int i = 1; i <= ( r_shadowMapSplits.GetInteger() + 1 ) && i < MAX_FRUSTUMS; i++ )
	{
		float si = i / ( float )( r_shadowMapSplits.GetInteger() + 1 );

		if( i > FRUSTUM_CASCADE1 )
		{
			zNear = zFar - ( zFar * 0.005f );
		}

		zFar = 1.005f * lambda * ( zNearStart * powf( ratio, si ) ) + ( 1 - lambda ) * ( zNearStart + ( zFarEnd - zNearStart ) * si );

		if( i <= r_shadowMapSplits.GetInteger() )
		{
			tr.viewDef->frustumSplitDistances[i - 1] = zFar;
		}

		float projectionMatrix[16];
		R_SetupProjectionMatrix2( tr.viewDef, zNear, zFar, projectionMatrix );

		// ---- TRACK J ( WP-J17 ): the split's radius about its corners' centre, in view space from the frustum R_SetupProjectionMatrix2
		// makes ( its tangents, the centre offsets it adds ), in double: the same every frame the view's field of view is ----
		{
			const double tx = tan( tr.viewDef->renderView.fov_x * idMath::PI / 360.0 );
			const double ty = tan( tr.viewDef->renderView.fov_y * idMath::PI / 360.0 );
			const double ox = 2.0 * tx * ( r_centerX.GetFloat() + tr.viewDef->renderView.stereoScreenSeparation );
			const double oy = 2.0 * ty * r_centerY.GetFloat();
			const double distances[2] = { zNear, zFar };
			double corners[8][3];
			double centre[3] = { 0.0, 0.0, 0.0 };
			for( int c = 0; c < 8; c++ )
			{
				const double d = distances[c >> 2];
				corners[c][0] = d;
				corners[c][1] = d * ( ( ( c & 1 ) ? tx : -tx ) + ox );
				corners[c][2] = d * ( ( ( c & 2 ) ? ty : -ty ) + oy );
				for( int k = 0; k < 3; k++ )
				{
					centre[k] += corners[c][k] * ( 1.0 / 8.0 );
				}
			}
			double radiusSqr = 0.0;
			for( int c = 0; c < 8; c++ )
			{
				const double dx = corners[c][0] - centre[0];
				const double dy = corners[c][1] - centre[1];
				const double dz = corners[c][2] - centre[2];
				radiusSqr = Max( radiusSqr, dx * dx + dy * dy + dz * dz );
			}
			tr.viewDef->frustumSplitRadius[i] = ( float )sqrt( radiusSqr );
		}
		// ---- END TRACK J ----

		// setup render matrices for faster culling
		// NOTE: built from the relative view ( the backend inverts them into cascade corners next
		// to relative light data ), so the cascade planes below are relative too. Nothing reads
		// those planes; never test absolute data against them
		idRenderMatrix projectionRenderMatrix;
		idRenderMatrix::Transpose( *( idRenderMatrix* )projectionMatrix, projectionRenderMatrix );
		idRenderMatrix viewRenderMatrix;
		idRenderMatrix::Transpose( *( idRenderMatrix* )tr.viewDef->worldSpace.modelViewMatrix, viewRenderMatrix );
		idRenderMatrix::Multiply( projectionRenderMatrix, viewRenderMatrix, tr.viewDef->frustumMVPs[i] );

		// the planes of the view frustum are needed for portal visibility culling
		idRenderMatrix::GetFrustumPlanes( tr.viewDef->frustums[i], tr.viewDef->frustumMVPs[i], false, true );

		// the DOOM 3 frustum planes point outside the frustum
		for( int j = 0; j < 6; j++ )
		{
			tr.viewDef->frustums[i][j] = - tr.viewDef->frustums[i][j];
		}

		// remove the Z-near to avoid portals from being near clipped
		if( i == FRUSTUM_CASCADE1 )
		{
			tr.viewDef->frustums[i][4][3] -= r_znear.GetFloat();
		}
	}

	// the last pass ( i == splits + 1 ) is the last real cascade, and its far is not one of the
	// split distances above; keep it as frame data so the backend's cascade select matches
	// these crops even when the cvar changes before the backend runs
	tr.viewDef->shadowCascadeFar = zFar;
}

class idSort_CompareEnvprobe : public idSort_Quick< RenderEnvprobeLocal*, idSort_CompareEnvprobe >
{
	idVec3	viewOrigin;

public:
	idSort_CompareEnvprobe( const idVec3& origin )
	{
		viewOrigin = origin;
	}

	int Compare( RenderEnvprobeLocal* const& a, RenderEnvprobeLocal* const& b ) const
	{
		float adist = ( viewOrigin - a->parms.origin ).LengthSqr();
		float bdist = ( viewOrigin - b->parms.origin ).LengthSqr();

		if( adist < bdist )
		{
			return -1;
		}

		if( adist > bdist )
		{
			return 1;
		}

		return 0;
	}
};

// ---- TRACK J ( WP-J35 ): a lower bound of the minimum over the unit sphere of f( n ) = sum_j a[j] m_j( n ),
// m = ( 1, y, z, x, xy, yz, 3z^2 - 1, xz, x^2 - y^2 ) ( the guard's folded basis ). On the sphere 3z^2 - 1 = 2z^2 - x^2 - y^2,
// so f = n.A.n + g.n + h, and for every mu with A - mu I positive definite min f >= h + mu - g.( A - mu I )^-1.g / 4 ( the
// Lagrangian dual; any such mu gives a valid bound, the best one the exact minimum ). mu by bisection on the dual's slope
// 1 - |x|^2 / 4, x = ( A - mu I )^-1 g, from below the smallest eigenvalue ( Gershgorin, less a margin ) to the smallest
// diagonal entry. Plain arithmetic, no library ( review stage 2 ) ----
static double R_J35SphereMinLowerBound( const double a[9] )
{
	// first the cheap certificate: each basis term's largest magnitude on the sphere is 1, 1, 1, 1/2, 1/2, 2, 1/2, 1 ( j = 1..8 );
	// a channel that cannot go below zero needs no solve, and one that is zero gives exactly 0 ( no rounding below it )
	const double termMax[9] = { 0.0, 1.0, 1.0, 1.0, 0.5, 0.5, 2.0, 0.5, 1.0 };
	double cert = a[0];
	for( int j = 1; j < 9; j++ )
	{
		cert -= fabs( a[j] ) * termMax[j];
	}
	if( cert >= 0.0 )
	{
		return cert;
	}
	const double A[3][3] = { { a[8] - a[6], 0.5 * a[4], 0.5 * a[7] }, { 0.5 * a[4], -a[8] - a[6], 0.5 * a[5] }, { 0.5 * a[7], 0.5 * a[5], 2.0 * a[6] } };
	const double g[3] = { a[3], a[1], a[2] };
	double lo = 1e300, hi = 1e300;
	for( int i = 0; i < 3; i++ )
	{
		lo = Min( lo, A[i][i] - fabs( A[i][( i + 1 ) % 3] ) - fabs( A[i][( i + 2 ) % 3] ) );
		hi = Min( hi, A[i][i] );
	}
	lo -= 1.0 + fabs( g[0] ) + fabs( g[1] ) + fabs( g[2] );
	double best = -1e300;
	for( int it = 0; it < 64; it++ )
	{
		const double mu = ( it == 0 ) ? lo : 0.5 * ( lo + hi );
		const double m00 = A[0][0] - mu, m11 = A[1][1] - mu, m22 = A[2][2] - mu, m01 = A[0][1], m02 = A[0][2], m12 = A[1][2];
		const double c00 = m11 * m22 - m12 * m12, c01 = m02 * m12 - m01 * m22, c02 = m01 * m12 - m02 * m11;
		const double det = m00 * c00 + m01 * c01 + m02 * c02;
		if( !( m00 > 0.0 && m00 * m11 - m01 * m01 > 0.0 && det > 0.0 ) )
		{
			hi = mu;		// not positive definite: mu is at or above the smallest eigenvalue
			continue;
		}
		const double c11 = m00 * m22 - m02 * m02, c12 = m01 * m02 - m00 * m12, c22 = m00 * m11 - m01 * m01;
		const double x[3] = { ( c00 * g[0] + c01 * g[1] + c02 * g[2] ) / det, ( c01 * g[0] + c11 * g[1] + c12 * g[2] ) / det,
							  ( c02 * g[0] + c12 * g[1] + c22 * g[2] ) / det };
		best = Max( best, a[0] + mu - 0.25 * ( g[0] * x[0] + g[1] * x[1] + g[2] * x[2] ) );
		if( 1.0 - 0.25 * ( x[0] * x[0] + x[1] * x[1] + x[2] * x[2] ) > 0.0 )
		{
			lo = mu;
		}
		else
		{
			hi = mu;
		}
	}
	return best;
}
// ---- END TRACK J ----

static void R_FindClosestEnvironmentProbes()
{
	// set safe defaults
	tr.viewDef->probeBoundsRel.Clear();

	tr.viewDef->irradianceImage = globalImages->defaultUACIrradianceCube;
	tr.viewDef->radianceImageBlends.Set( 1, 0, 0, 0 );
	for( int i = 0; i < 3; i++ )
	{
		tr.viewDef->radianceImages[i] = globalImages->defaultUACRadianceCube;
	}
	tr.viewDef->depthImage = globalImages->defaultUACRadianceCube;	
	tr.viewDef->probeDepthImages[0] = globalImages->defaultUACRadianceCube;	
	tr.viewDef->probeDepthImages[1] = globalImages->defaultUACRadianceCube;	
	for (int i = 0; i < 3; i++)
	{
		tr.viewDef->probePositionsRel[i].Set(0.0f, 0.0f, 0.0f, 0.0f);			
	}

	for (int i = 0; i < 9; i++)
	{
		tr.viewDef->shIrradiance[i].Zero();
		tr.viewDef->probeGuardSH[i].Zero();		// TRACK J ( WP-J35 ): no probe, no harmonics ( subviews and views outside an area keep these zeros: the factor is 1 )
	}

	// ---- WP-J25 ( Wave 4C ): hero planar mirror inherits parent probes instead of decaying to zero/default cubes ----
	if( tr.viewDef->isRefractMirror && tr.viewDef->superView != NULL )
	{
		const viewDef_t* parent = tr.viewDef->superView;
		tr.viewDef->irradianceImage = parent->irradianceImage;
		tr.viewDef->radianceImageBlends = parent->radianceImageBlends;
		for( int i = 0; i < 3; i++ )
		{
			tr.viewDef->radianceImages[i] = parent->radianceImages[i];
			tr.viewDef->probePositionsRel[i] = parent->probePositionsRel[i];
		}
		tr.viewDef->depthImage = parent->depthImage;
		tr.viewDef->probeDepthImages[0] = parent->probeDepthImages[0];
		tr.viewDef->probeDepthImages[1] = parent->probeDepthImages[1];
		tr.viewDef->probeBoundsRel = parent->probeBoundsRel;
		for( int i = 0; i < 9; i++ )
		{
			tr.viewDef->shIrradiance[i] = parent->shIrradiance[i];
			tr.viewDef->probeGuardSH[i] = parent->probeGuardSH[i];
		}
		if( !tr.viewDef->probeBoundsRel.IsCleared() && !( parent->renderOrigin - tr.viewDef->renderOrigin ).IsZero() )
		{
			const idVec3d delta = parent->renderOrigin - tr.viewDef->renderOrigin;
			for( int i = 0; i < 2; i++ )
			{
				tr.viewDef->probeBoundsRel[i] = ( idVec3d( tr.viewDef->probeBoundsRel[i] ) + delta ).ToVec3();
			}
			for( int i = 0; i < 3; i++ )
			{
				idVec3& pos = tr.viewDef->probePositionsRel[i].ToVec3();
				pos = ( idVec3d( pos ) + delta ).ToVec3();
			}
		}
		return;
	}
	// ---- END WP-J25 ----

	// early out
	if( tr.viewDef->areaNum == -1 || tr.viewDef->isSubview )
	{
		return;
	}

	// ---- TRACK J ( WP-J28 ) ----
	if( R_LightGridCaptureView( tr.viewDef ) )
	{
		return;
	}
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J34 ): nor a probe capture: no probe cubes, gate, depth darkening, blend or harmonics ----
	if( R_ProbeCaptureView( tr.viewDef ) )
	{
		return;
	}
	// ---- END TRACK J ----

	if( tr.viewDef->renderWorld == NULL )
	{
		return;
	}

	const int probeCapacity = tr.viewDef->renderWorld->envprobeDefs.Num();
	RenderEnvprobeLocal** viewEnvprobes = ( RenderEnvprobeLocal** )R_FrameAlloc( probeCapacity * sizeof( viewEnvprobes[0] ) );
	int numViewEnvprobes = 0;
	for( int i = 0; i < tr.viewDef->renderWorld->envprobeDefs.Num(); i++ )
	{
		RenderEnvprobeLocal* vProbe = tr.viewDef->renderWorld->envprobeDefs[i];
		if( vProbe )
		{
			// check for being closed off behind a door
			if( r_useLightAreaCulling.GetBool() && vProbe->areaNum != -1 && !tr.viewDef->connectedAreas[ vProbe->areaNum ] )
			{
				continue;
			}

			viewEnvprobes[numViewEnvprobes++] = vProbe;
			tr.pc.c_probesConsidered++;
		}
	}

	if( numViewEnvprobes == 0 )
	{
		return;
	}

	idVec3 testOrigin = tr.viewDef->renderView.vieworg;

	// sort by distance
	// RB: each Doom 3 level has ~50 - 150 probes so this should be ok for each frame
	idSort_CompareEnvprobe( testOrigin ).Sort( viewEnvprobes, numViewEnvprobes );

	RenderEnvprobeLocal* nearest = viewEnvprobes[0];
	tr.viewDef->probeBoundsRel = nearest->globalProbeBounds;

	if( nearest->irradianceImage != NULL && nearest->irradianceImage->IsLoaded() && !nearest->irradianceImage->IsDefaulted() && nearest->irradianceImage->GetTextureID() != NULL )
	{
		tr.viewDef->irradianceImage = nearest->irradianceImage;
	}
	
	if (nearest->depthImage && nearest->depthImage->IsLoaded() && !nearest->depthImage->IsDefaulted() && nearest->depthImage->GetTextureID() != NULL)
	{
		tr.viewDef->depthImage = nearest->depthImage;
	}

	// form a triangle of the 3 closest probes
	idVec3 verts[3];
	for( int i = 0; i < 3; i++ )
	{
		verts[i] = viewEnvprobes[0]->parms.origin;
	}

	for( int i = 0; i < numViewEnvprobes && i < 3; i++ )
	{
		RenderEnvprobeLocal* vProbe = viewEnvprobes[i];

		verts[i] = vProbe->parms.origin;
	}

	// indexes correctly (old form decayed to [0] three times) 
	// carries per-probe depth-cube validity in .w for the shader's visibility/reprojection gates.
	for ( int i = 0; i < 3; i++ )
	{
		float depthValid = 0.0f;
		if ( i < numViewEnvprobes &&
			viewEnvprobes[i]->depthImage &&
			viewEnvprobes[i]->depthImage->IsLoaded() && !viewEnvprobes[i]->depthImage->IsDefaulted() )
		{
			depthValid = 1.0f;
		}
		tr.viewDef->probePositionsRel[i].Set( verts[i].x, verts[i].y, verts[i].z, depthValid );
	}

	// Distance-falloff blend weights. Anchoring the cutoff radius to the 4th-nearest
	// probe guarantees the current 3rd probe's weight reaches exactly 0 at the instant
	// it would be swapped out for the 4th, so the active set can change with no pop and
	// without needing a triangulation. The same weights drive the diffuse SH blend
	// below, which the old triangle path only did in the degenerate (collinear) case.
	const int numProbes = numViewEnvprobes;

	float probeDist[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	for (int i = 0; i < 4 && i < numProbes; i++)
	{
		probeDist[i] = (viewEnvprobes[i]->parms.origin - testOrigin).Length();
	}

	// cutoff = 4th-nearest distance when present; with < 4 candidates the set cannot
	// change through motion, so keep the farthest active probe alive.
	const float dCut = (numProbes > 3)
		? Max(probeDist[3], 1e-4f)
		: Max(probeDist[Max(0, numProbes - 1)] * 1.5f, 1e-4f);

	// OB-06: Decouple diffuse L2 SH weights (shBary, over all valid irradiance probes) from
	// specular radiance cube weights (radBary, zeroing missing _spec probes).
	idVec3 shBary( 0.0f, 0.0f, 0.0f );
	float  shWeightSum = 0.0f;
	int    firstValidShProbe = -1;
	idVec3 radBary( 0.0f, 0.0f, 0.0f );
	float  radWeightSum = 0.0f;
	int    firstValidRadProbe = -1;
	for( int i = 0; i < 3 && i < numProbes; i++ )
	{
		float w = Max( 0.0f, 1.0f - probeDist[i] / dCut );
		w *= w;												// squared -> weight AND its slope reach 0 at dCut (tunable)

		const idImage* irrImg = viewEnvprobes[i]->irradianceImage;
		const bool hasShData = ( irrImg != NULL && !irrImg->IsDefaulted() )
							   || ( viewEnvprobes[i]->shIrradiance[0].LengthSqr() > 0.0f );
		if( hasShData )
		{
			if( firstValidShProbe < 0 )
			{
				firstValidShProbe = i;
			}
			shBary[i] = w;
			shWeightSum += w;
		}

		idImage* radImg = viewEnvprobes[i]->radianceImage;
		if( radImg != NULL && !radImg->IsDefaulted() && ( !radImg->IsLoaded() || radImg->GetTextureID() != NULL ) )
		{
			if( firstValidRadProbe < 0 )
			{
				firstValidRadProbe = i;
			}
			radBary[i] = w;
			radWeightSum += w;
		}
	}

	if( shWeightSum > 1e-4f )
	{
		shBary /= shWeightSum;
	}
	else if( firstValidShProbe >= 0 )
	{
		shBary[firstValidShProbe] = 1.0f;
	}
	else
	{
		shBary.Set( 1.0f, 0.0f, 0.0f );
	}

	if( radWeightSum > 1e-4f )
	{
		radBary /= radWeightSum;
	}
	else if( firstValidRadProbe >= 0 )
	{
		radBary[firstValidRadProbe] = 1.0f;					// degenerate -> nearest valid radiance probe only
	}
	else
	{
		radBary.Set( 1.0f, 0.0f, 0.0f );					// all radiance probes defaulted -> fallback to default slot 0
	}

	// Diffuse SH irradiance: blend the L2 coefficients with shBary (independent of _spec radiance cube presence).
	for (int i = 0; i < 9; i++)
	{
		idVec3 s(0.0f, 0.0f, 0.0f);
		for (int p = 0; p < 3 && p < numProbes; p++)
		{
			const idVec3& c = viewEnvprobes[p]->shIrradiance[i];
			if (std::isfinite(c.x) && std::isfinite(c.y) && std::isfinite(c.z))
			{
				s += c * shBary[p];
			}
		}
		if (!std::isfinite(s.x)) s.x = 0.0f;
		if (!std::isfinite(s.y)) s.y = 0.0f;
		if (!std::isfinite(s.z)) s.z = 0.0f;
		tr.viewDef->shIrradiance[i].Set(s.x, s.y, s.z, 0.0f);
	}

	tr.viewDef->radianceImageBlends.Set(radBary.x, radBary.y, radBary.z, 0.0f);

	// ---- TRACK J ( WP-J35 ): the guard's numbers. For each of the three probes p ( the order of bary, probePositionsRel,
	// radianceImages and the depth cubes ), the Rec. 709 luminance of each of its nine harmonic coefficients, folded with the
	// shader's own evaluation ( shEvaluateL2's basis constant and sign, shEvaluateDiffuseL2RGB's band factor ) and the 1 / pi
	// the shaders divide by, into lane p of slot j: the shader's evaluation is then nine multiply-adds on
	// ( 1, y, z, x, xy, yz, 3z^2 - 1, xz, x^2 - y^2 ). Slot p's .w is 1 where probe p has harmonics ( a finite, non-zero
	// coefficient ). The no-grid path keeps shIrradiance; the backend uploads this on the grid path only ----
	{
		const double invSqrtPi = 1.0 / idMath::Sqrt( idMath::PI );
		const double k1 = idMath::Sqrt( 3.0f ) * 0.5 * invSqrtPi;		// sqrt( 3 / 4pi )
		const double k2 = idMath::Sqrt( 15.0f ) * 0.5 * invSqrtPi;		// sqrt( 15 / 4pi )
		const double k6 = idMath::Sqrt( 5.0f ) * 0.25 * invSqrtPi;		// sqrt( 5 / 16pi )
		const double k8 = idMath::Sqrt( 15.0f ) * 0.25 * invSqrtPi;	// sqrt( 15 / 16pi )
		// basis constant x sign x band factor / pi ( 1, 2/3, 1/4 )
		const double fold[9] = { 0.5 * invSqrtPi, -k1 * ( 2.0 / 3.0 ), k1 * ( 2.0 / 3.0 ), -k1 * ( 2.0 / 3.0 ),
								 k2 * 0.25, -k2 * 0.25, k6 * 0.25, -k2 * 0.25, k8 * 0.25 };
		for( int p = 0; p < 3; p++ )
		{
			bool has = false;
			for( int j = 0; j < 9; j++ )
			{
				double v = 0.0;
				if( p < numProbes )
				{
					const idVec3& c = viewEnvprobes[p]->shIrradiance[j];
					v = ( 0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z ) * fold[j];
					const float vf = ( float )v;
					if( !IsValid( vf ) )
					{
						v = 0.0;
					}
				}
				tr.viewDef->probeGuardSH[j][p] = ( float )v;
				has = has || ( ( float )v != 0.0f );
			}
			tr.viewDef->probeGuardSH[p][3] = has ? 1.0f : 0.0f;
		}

		// K ( slot 3's .w ): the most WP-J8's per-channel clamp of the camera blend can add to the blend's luminance for any
		// normal, sum_c W_c max( 0, -min_n B_c( n ) ). Compute B using radBary (matching the shader's eBlendRaw = dot(e, cameraBlend)
		// where cameraBlend == radianceImageBlends == radBary) rather than shBary.
		const double lumW[3] = { 0.2126, 0.7152, 0.0722 };
		double K = 0.0;
		for( int c = 0; c < 3; c++ )
		{
			double a[9];
			for( int j = 0; j < 9; j++ )
			{
				double blended = 0.0;
				for( int p = 0; p < 3 && p < numProbes; p++ )
				{
					const float coeff = viewEnvprobes[p]->shIrradiance[j][c];
					if( std::isfinite( coeff ) )
					{
						blended += ( double )coeff * ( double )radBary[p];
					}
				}
				a[j] = blended * fold[j];
			}
			K += lumW[c] * Max( 0.0, -R_J35SphereMinLowerBound( a ) );
		}
		const float Kf = ( float )( K * ( 1.0 + 1e-5 ) );					// headroom for the shader's float sums
		tr.viewDef->probeGuardSH[3][3] = IsValid( Kf ) ? Kf : 1e30f;
	}
	// ---- END TRACK J ----

	for( int i = 0; i < numViewEnvprobes && i < 3; i++ )
	{
		idImage* radImg = viewEnvprobes[i]->radianceImage;
		if( radImg != NULL && !radImg->IsDefaulted() && ( !radImg->IsLoaded() || radImg->GetTextureID() != NULL ) )
		{
			tr.viewDef->radianceImages[i] = radImg;
		}
	}

	// depth cubes for radiance probes 1 and 2 (probe 0 == nearest == depthImage)
	for (int i = 1; i < numViewEnvprobes && i < 3; i++)
	{
		if (viewEnvprobes[i]->depthImage && viewEnvprobes[i]->depthImage->IsLoaded() && !viewEnvprobes[i]->depthImage->IsDefaulted() && viewEnvprobes[i]->depthImage->GetTextureID() != NULL)
		{
			tr.viewDef->probeDepthImages[i - 1] = viewEnvprobes[i]->depthImage;
		}
	}

	if( tr.viewDef->radianceImages[0] == globalImages->defaultUACRadianceCube &&
			tr.viewDef->radianceImages[1] == globalImages->defaultUACRadianceCube &&
			tr.viewDef->radianceImages[2] == globalImages->defaultUACRadianceCube )
	{
		// this didn't work so this is the way to tell the backend and avoid blood reflections
		tr.viewDef->probeBoundsRel.Clear();
	}

	// no usable depth cube -> disable the march (placeholder is zeros and must never be marched)
	if (tr.viewDef->depthImage == globalImages->defaultUACRadianceCube)
	{
		tr.viewDef->probeBoundsRel.Clear();
	}

	// the backend pairs the bounds and positions with relative shading positions, so they move to
	// the render origin here, after their last write; the sort and the weights above stay absolute.
	// Cleared bounds are the backend's "no probe" flag and are not converted: the shaders then read
	// neither the bounds nor the positions ( the WOBBLESKY_X.w gate )
	const idVec3d& renderOrigin = tr.viewDef->renderOrigin;
	if( !renderOrigin.IsZero() && !tr.viewDef->probeBoundsRel.IsCleared() )
	{
		for( int i = 0; i < 2; i++ )
		{
			tr.viewDef->probeBoundsRel[i] = ( idVec3d( tr.viewDef->probeBoundsRel[i] ) - renderOrigin ).ToVec3();
		}
		for( int i = 0; i < 3; i++ )
		{
			// .w, the depth-cube valid flag, is kept
			idVec3& position = tr.viewDef->probePositionsRel[i].ToVec3();
			position = ( idVec3d( position ) - renderOrigin ).ToVec3();
		}
	}
}

// this one tries to interpolate between probes over time
// uncalled; unlike R_FindClosestEnvironmentProbes it leaves the probe bounds and positions absolute
static void R_FindClosestEnvironmentProbes2()
{
	// set safe defaults
	tr.viewDef->probeBoundsRel.Clear();

	tr.viewDef->irradianceImage = globalImages->defaultUACIrradianceCube;
	tr.viewDef->radianceImageBlends.Set( 1, 0, 0, 0 );
	for( int i = 0; i < 3; i++ )
	{
		tr.viewDef->radianceImages[i] = globalImages->defaultUACRadianceCube;
	}

	// early out
	if( tr.viewDef->areaNum == -1 || tr.viewDef->isSubview )
	{
		return;
	}

	if( tr.viewDef->renderWorld == NULL )
	{
		return;
	}

	idList<RenderEnvprobeLocal*, TAG_RENDER_ENVPROBE> viewEnvprobes;
	for( int i = 0; i < tr.viewDef->renderWorld->envprobeDefs.Num(); i++ )
	{
		RenderEnvprobeLocal* vProbe = tr.viewDef->renderWorld->envprobeDefs[i];
		if( vProbe )
		{
			// check for being closed off behind a door
			if( r_useLightAreaCulling.GetBool() && vProbe->areaNum != -1 && !tr.viewDef->connectedAreas[ vProbe->areaNum ] )
			{
				continue;
			}

			viewEnvprobes.AddUnique( vProbe );
		}
	}

	if( viewEnvprobes.Num() == 0 )
	{
		return;
	}

	idVec3 testOrigin = tr.viewDef->renderView.vieworg;

	// sort by distance
	// RB: each Doom 3 level has ~50 - 150 probes so this should be ok for each frame
	viewEnvprobes.SortWithTemplate( idSort_CompareEnvprobe( testOrigin ) );

	RenderEnvprobeLocal* nearest = viewEnvprobes[0];
	tr.viewDef->probeBoundsRel = nearest->globalProbeBounds;

	if( nearest->irradianceImage->IsLoaded() && !nearest->irradianceImage->IsDefaulted() )
	{
		tr.viewDef->irradianceImage = nearest->irradianceImage;
	}

	static float oldBarycentricWeights[3] = {0};
	static int oldIndexes[3] = {0};
	static int timeInterpolateStart = 0;

	// form a triangle of the 3 closest probes
	int triIndexes[3];
	idVec3 verts[3];
	for( int i = 0; i < 3; i++ )
	{
		verts[i] = viewEnvprobes[0]->parms.origin;
		triIndexes[i] =  viewEnvprobes[0]->index;
	}

	bool triChanged = false;
	for( int i = 0; i < viewEnvprobes.Num() && i < 3; i++ )
	{
		RenderEnvprobeLocal* vProbe = viewEnvprobes[i];

		verts[i] = vProbe->parms.origin;
		triIndexes[i] = vProbe->index;
	}

	// per-probe depth-cube validit, for the shader's visibility/reprojection gates.
	for (int i = 0; i < 3; i++)
	{
		float depthValid = 0.0f;
		if (i < viewEnvprobes.Num() &&
			viewEnvprobes[i]->depthImage &&
			viewEnvprobes[i]->depthImage->IsLoaded() && !viewEnvprobes[i]->depthImage->IsDefaulted())
		{
			depthValid = 1.0f;
		}
		tr.viewDef->probePositionsRel[i].Set(verts[i].x, verts[i].y, verts[i].z, depthValid);
	}

	// don't assume tri changed if we just moved inside a triangle and only the indixes switched
	// because one vertex is closer than before

	static int numInterpolantsDuringChange = 0;
	int numInterpolants = 0;
	int interpolants[3];
	int mapIndexes[3] = {0, 1, 2};

	for( int i = 0; i < 3; i++ )
	{
		for( int j = 0; j < 3; j++ )
		{
			if( oldIndexes[i] == triIndexes[j] && numInterpolants < 3 )
			{
				interpolants[numInterpolants] = i;
				mapIndexes[numInterpolants] = j;
				numInterpolants++;
			}
		}
	}

	if( numInterpolants != 3 )
	{
		triChanged = true;
		timeInterpolateStart = Sys_Milliseconds();
		numInterpolantsDuringChange = numInterpolants;

		//idLib::Printf( "env_probe triangle changed!\n" );
	}

	const int c_interpolationTimeframe = 2000.0f;

	idVec3 closest = R_ClosestPointPointTriangle( testOrigin, verts[0], verts[1], verts[2] );
	idVec3 barycentricWeights;

	int time = Sys_Milliseconds();

	// find the barycentric coordinates
	float denom = idWinding::TriangleArea( verts[0], verts[1], verts[2] );
	if( denom == 0 )
	{
		// triangle is a line
		// this can be the case in long corridors
		float t;

		R_ClosestPointOnLineSegment( testOrigin, verts[0], verts[1], t );

		barycentricWeights.Set( 1.0f - t, t, 0 );

		oldBarycentricWeights[0] = barycentricWeights[0];
		oldBarycentricWeights[1] = barycentricWeights[1];
		oldBarycentricWeights[2] = barycentricWeights[2];
	}
	else
	{
		float	a, b, c;

		a = idWinding::TriangleArea( closest, verts[1], verts[2] ) / denom;
		b = idWinding::TriangleArea( closest, verts[2], verts[0] ) / denom;
		c = idWinding::TriangleArea( closest, verts[0], verts[1] ) / denom;

		barycentricWeights.Set( a, b, c );

		// are there at least 2 old matching indices then interpolate from the old barycentrics over time
		if( numInterpolantsDuringChange == 2 && ( time < ( timeInterpolateStart + c_interpolationTimeframe ) ) )
		{
			float t = -float( timeInterpolateStart - time ) / c_interpolationTimeframe;

			t = idMath::ClampFloat( 0.0f, 1.0f, t );

			barycentricWeights[mapIndexes[0]] = Lerp( oldBarycentricWeights[interpolants[0]], barycentricWeights[mapIndexes[0]], t );
			barycentricWeights[mapIndexes[1]] = Lerp( oldBarycentricWeights[interpolants[1]], barycentricWeights[mapIndexes[1]], t );
			barycentricWeights.z = 1.0f - idMath::Sqrt( idMath::Fabs( barycentricWeights.x * barycentricWeights.x + barycentricWeights.y * barycentricWeights.y ) );

#if 0
			idLib::Printf( "start %i time %i lerp %.2f old[ %.2f %.2f %.2f] new [ %.2f %.2f %.2f]\n", timeInterpolateStart, time, t,
						   oldBarycentricWeights[0], oldBarycentricWeights[1], oldBarycentricWeights[2],
						   barycentricWeights.x, barycentricWeights.y, barycentricWeights.z );
#endif
		}
		else
		{
			oldBarycentricWeights[0] = barycentricWeights[0];
			oldBarycentricWeights[1] = barycentricWeights[1];
			oldBarycentricWeights[2] = barycentricWeights[2];
		}
	}

	oldIndexes[0] = triIndexes[0];
	oldIndexes[1] = triIndexes[1];
	oldIndexes[2] = triIndexes[2];

	tr.viewDef->radianceImageBlends.Set( barycentricWeights.x, barycentricWeights.y, barycentricWeights.z, 0.0f );

	for( int i = 0; i < viewEnvprobes.Num() && i < 3; i++ )
	{
		if( !viewEnvprobes[i]->radianceImage->IsDefaulted() )
		{
			tr.viewDef->radianceImages[i] = viewEnvprobes[i]->radianceImage;
		}
	}

	if( tr.viewDef->radianceImages[0] == globalImages->defaultUACRadianceCube &&
			tr.viewDef->radianceImages[1] == globalImages->defaultUACRadianceCube &&
			tr.viewDef->radianceImages[2] == globalImages->defaultUACRadianceCube )
	{
		// this didn't work so this is the way to tell the backend and avoid blood reflections
		tr.viewDef->probeBoundsRel.Clear();
	}
}
// RB end

/*
================
R_RenderView

A view may be either the actual camera view,
a mirror / remote location, or a 3D view on a gui surface.

Parms will typically be allocated with R_FrameAlloc
================
*/
void R_RenderView( viewDef_t* parms )
{
	// save view in case we are a subview
	viewDef_t* oldView = tr.viewDef;
	//puncho start - L-D1 (E-R4-4; the Fable reviewer of R4.3): tr.viewDef is set back whenever this function is left, also
	// by an error raised inside it (an R_FrameAlloc that runs out). It pointed at the abandoned view's frame memory, and
	// R_EnsureEntityDefCallback hands tr.viewDef to the game
	struct viewDefRestore_t
	{
		viewDef_t* view;
		~viewDefRestore_t()
		{
			tr.viewDef = view;
		}
	} viewDefRestore = { oldView };
	//puncho end

	tr.viewDef = parms;

	// ---- TRACK T ( WP-T1 ) ----
	parms->softParticles = r_softParticles.GetBool();
	parms->softParticlesDebug = r_softParticlesDebug.GetInteger();
	parms->softParticlesDistance = Max( r_softParticlesDistance.GetFloat(), 1.0f );
	parms->softParticlesNearStart = Max( r_softParticlesNearStart.GetFloat(), 0.0f );
	parms->softParticlesNearLength = Max( r_softParticlesNearLength.GetFloat(), 0.0f );
	// ---- END TRACK T ----

	// X0 ( S35 ): subviews and GUI worlds are copies of their parent's viewDef, so what the tracks hang on a view is cleared per view
	parms->shadowCacheView = NULL;
	parms->lightListView = NULL;
	parms->froxelView = NULL;
	parms->fogMediaList = NULL;
	parms->lightFroxelView = NULL;
	parms->mediaView = NULL;		// TRACK M ( WP-M1b )
	parms->mediaFallback = NULL;		// TRACK M ( WP-B1, review L-1 )
	parms->mediaFallbackStamps = NULL;
	parms->numMediaFallback = 0;
	parms->recordLights = NULL;
	parms->numRecordLights = 0;
	parms->shadowRows = NULL;
	parms->numShadowRows = 0;
	parms->causticRows = NULL;
	parms->numCausticRows = 0;
	parms->shadowOps = NULL;
	parms->numShadowOps = 0;
	memset( &parms->shadowSkipSet, 0, sizeof( parms->shadowSkipSet ) );	// valid = false too ( D36 )
	parms->listsBuilt = false;

	// ---- TRACK K ( WP-K4 ): set again by this view's own surfaces ( R_LinkDrawSurfToView ); a subview is a copy of its parent ----
	parms->ssrSurfaces = false;
	parms->ssrBlood = false;		// WP-K6
	parms->ssrGlass = false;
	parms->hasBumpyEnv2 = false;
	parms->hasDecalNormals = false;
	parms->hasDecalRoughness = false;
	parms->pprOpaqueSurfaces = false;
	parms->pprTranslucentSurfaces = false;
	parms->pprView = NULL;
	parms->ssrRtView = NULL;
	parms->hasSssSurfaces = false;
	parms->hasFractalSurfaces = false;
	parms->readsCurrentRender = false;
	// ---- WP-J15 & WP-J25 ( Wave 4C ): reset per-view refract flags; preserve isRefractMirror set on subview parms ----
	parms->hasRefractSurfaces = false;
	parms->hasRefractFrostSurfaces = false;
	parms->hasRefractMirrorSurfaces = false;
	parms->hasHeroMirrorPlane = false;
	parms->heroMirrorPlane.Zero();
	// ---- END WP-J15 & WP-J25 ----
	// ---- WP-RR10 ( RR-D6 ): subviews never inherit parent wound snapshot ----
	parms->woundRecords = NULL;
	parms->numWoundRecords = 0;
	// ---- END WP-RR10 ----
	// ---- TRACK K end ----

	// Parse once before entity jobs; cached until r_modelLodPixels changes (WP-RR6 / F-09).
	static float cachedModelLodPixels[3] = { 256.0f, 128.0f, 64.0f };
	static bool cachedModelLodPixelsInit = false;
	if( !cachedModelLodPixelsInit || r_modelLodPixels.IsModified() )
	{
		if( sscanf( r_modelLodPixels.GetString(), "%f %f %f", &cachedModelLodPixels[0], &cachedModelLodPixels[1], &cachedModelLodPixels[2] ) != 3 )
		{
			cachedModelLodPixels[0] = 256.0f;
			cachedModelLodPixels[1] = 128.0f;
			cachedModelLodPixels[2] = 64.0f;
		}
		r_modelLodPixels.ClearModified();
		cachedModelLodPixelsInit = true;
	}
	parms->modelLodPixels[0] = cachedModelLodPixels[0];
	parms->modelLodPixels[1] = cachedModelLodPixels[1];
	parms->modelLodPixels[2] = cachedModelLodPixels[2];
	parms->modelLodScale = Max( 0.0f, r_modelLodScale.GetFloat() );

	// every view, subviews included, measures its relative quantities from its own eye; a subview
	// is a copy of its parent, so these fields are set here and never inherited
	tr.viewDef->renderOrigin = r_cameraRelative.GetInteger() ? idVec3d( parms->renderView.vieworg ) : idVec3d();

	// the game marks the player's view; a subview keeps its parent's rdflags, so it is excluded here
	tr.viewDef->isMainView = ( parms->renderView.rdflags & RDF_MAINVIEW ) != 0 && !parms->isSubview;

	// the map-load flag stays set until a main view takes it, so the portal sky, a GUI world or a
	// loading screen rendered first cannot swallow it; only the backend acts on it
	tr.viewDef->invalidateHistory = tr.viewDef->isMainView && tr.invalidateViewHistory;
	if( tr.viewDef->isMainView )
	{
		tr.invalidateViewHistory = false;
	}

	// use this same frame index for the projection matrix jittering here and in the backend!
	tr.viewDef->taaFrameCount = tr.frameCount;

	// ---- WP-RR9: deterministic per-view GPU procedural wind sway snapshot ----
	{
		static float s_prevMainWindTime = 10.0f;
		const float curWindTime = ( float )Max( 0, parms->renderView.time[0] ) * 0.001f + 10.0f;
		tr.viewDef->windDirWorld.Set( 0.8f, 0.6f, 0.0f );
		tr.viewDef->windIntensity = r_windSway.GetBool() ? 1.0f : 0.0f;
		tr.viewDef->windTime = curWindTime;
		if( tr.viewDef->isMainView )
		{
			tr.viewDef->prevWindTime = tr.viewDef->invalidateHistory ? curWindTime : s_prevMainWindTime;
			s_prevMainWindTime = curWindTime;
		}
		else
		{
			tr.viewDef->prevWindTime = curWindTime;
		}
	}
	// ---- END WP-RR9 ----

	// setup the matrix for world space to eye space. The frontend culls keep this absolute view
	// ( a zero origin ); worldSpace is then rebuilt relative to the render origin unless it is zero
	R_SetupViewMatrix( tr.viewDef, idVec3d() );
	float worldCullViewMatrix[16];
	memcpy( worldCullViewMatrix, tr.viewDef->worldSpace.modelViewMatrix, sizeof( worldCullViewMatrix ) );
	if( !tr.viewDef->renderOrigin.IsZero() )
	{
		R_SetupViewMatrix( tr.viewDef, tr.viewDef->renderOrigin );
	}

	// we need to set the projection matrix before doing
	// portal-to-screen scissor calculations
	R_SetupProjectionMatrix( tr.viewDef, true );
	R_SetupProjectionMatrix( tr.viewDef, false );

	// RB: we need a unprojection matrix to calculate the vertex position based on the depth image value
	// for some post process shaders
	R_SetupUnprojection( tr.viewDef );

	// setup render matrices for faster culling
	idRenderMatrix::Transpose( *( idRenderMatrix* )tr.viewDef->projectionMatrix, tr.viewDef->projectionRenderMatrix );
	idRenderMatrix viewRenderMatrix;
	idRenderMatrix::Transpose( *( idRenderMatrix* )tr.viewDef->worldSpace.modelViewMatrix, viewRenderMatrix );
	idRenderMatrix::Multiply( tr.viewDef->projectionRenderMatrix, viewRenderMatrix, tr.viewDef->worldSpace.mvp );

	idRenderMatrix::Transpose( *( idRenderMatrix* )tr.viewDef->unjitteredProjectionMatrix, tr.viewDef->unjitteredProjectionRenderMatrix );
	idRenderMatrix::Multiply( tr.viewDef->unjitteredProjectionRenderMatrix, viewRenderMatrix, tr.viewDef->worldSpace.unjitteredMVP );

	// the same products with the absolute view, for everything culled against absolute data
	// ( bit-identical to worldSpace.mvp / unjitteredMVP at a zero render origin )
	//puncho - F-FRONTEND-ND: culling takes worldCullUnjitteredMVP; worldCullMVP now serves the NVRHI debug draws only
	idRenderMatrix worldCullViewRenderMatrix;
	idRenderMatrix::Transpose( *( idRenderMatrix* )worldCullViewMatrix, worldCullViewRenderMatrix );
	idRenderMatrix::Multiply( tr.viewDef->projectionRenderMatrix, worldCullViewRenderMatrix, tr.viewDef->worldCullMVP );
	idRenderMatrix::Multiply( tr.viewDef->unjitteredProjectionRenderMatrix, worldCullViewRenderMatrix, tr.viewDef->worldCullUnjitteredMVP );

	// the planes of the view frustum are needed for portal visibility culling; they stay
	// absolute ( the portal flood and the subview cull test absolute windings against them )
	//puncho - F-FRONTEND-ND: every visibility decision takes the unjittered matrices; the TAA jitter phase is
	// tr.frameCount, which differs between processes, so a jittered cull made the visible set differ per process
	idRenderMatrix::GetFrustumPlanes( tr.viewDef->frustums[FRUSTUM_PRIMARY], tr.viewDef->worldCullUnjitteredMVP, false, true );

	// the DOOM 3 frustum planes point outside the frustum
	for( int i = 0; i < 6; i++ )
	{
		tr.viewDef->frustums[FRUSTUM_PRIMARY][i] = - tr.viewDef->frustums[FRUSTUM_PRIMARY][i];
	}
	// remove the Z-near to avoid portals from being near clipped
	tr.viewDef->frustums[FRUSTUM_PRIMARY][4][3] -= r_znear.GetFloat();

	// RB: prepare subfrustums for cascaded shadow mapping of sun lights
	R_SetupSplitFrustums( tr.viewDef );

	// identify all the visible portal areas, and create view lights and view entities
	// for all the the entityDefs and lightDefs that are in the visible portal areas
	//puncho - instruments (P2 review): summed over the frame's views like the other tr.pc counters (zeroed per
	// frame); subviews render inside this R_RenderView, and assigning let a camera screen's cost replace the view's
	const uint64 findViewStart = Sys_Microseconds();
	static_cast<idRenderWorldLocal*>( parms->renderWorld )->FindViewLightsAndEntities();
	tr.pc.usFindView += Sys_Microseconds() - findViewStart;
	// ---- TRACK J ( WP-J29 ): the light sets' weights for the areas this view sees, taken after its flood ( a subview's flood
	// changes the screen rects ); sent just before its own draw command, after its subviews' ( review 9 ) ----
	const lightSetsCommand_t* lightSetsCmd = R_LightSetsUpdateView( tr.viewDef );
	// ---- END TRACK J ----
	if( r_showOpenStats.GetBool() )
	{
		for( const viewEntity_t* entity = tr.viewDef->viewEntitys; entity != NULL; entity = entity->next )
		{
			const idBounds& bounds = entity->entityDef->globalReferenceBounds;
			const float pixels = R_ProjectedBoundsPixels( bounds, tr.viewDef );
			tr.pc.c_viewEntsUnder4px += pixels < 4.0f;
			tr.pc.c_viewEntsUnder16px += pixels < 16.0f;
			tr.pc.c_viewEntsBeyond8k += ( bounds.GetCenter() - tr.viewDef->renderView.vieworg ).LengthSqr() > Square( 8192.0f );
		}
	}


	// wait for any shadow volume jobs from the previous frame to finish
	tr.frontEndJobList->Wait();

	// RB: render worldspawn geometry to the software culling buffer
	R_FillMaskedOcclusionBufferWithModels( tr.viewDef );

	// make sure that interactions exist for all light / entity combinations that are visible
	// add any pre-generated light shadows, and calculate the light shader values
	const uint64 addLightsStart = Sys_Microseconds();
	R_AddLights();
	tr.pc.usAddLights += Sys_Microseconds() - addLightsStart;

	// ---- TRACK M ( WP-M1b ): the view's placed fog volumes, before the records, whose fog predicates ask for them ----
	R_MediaVolumesCullView( tr.viewDef );
	// ---- TRACK M end ----

	// ---- TRACK L ( WP-L1 ): snapshot light-froxel eligibility, uniqueIds, and V4 media list once on frontend ----
	R_LightFroxelPrepareView( tr.viewDef );
	// ---- END TRACK L ----

	// ---- WP-SPRITE-FX ( Stage 4 ): cull visible 3D FX volumes into viewDef->fxVolumes (0 B / 0 us idle) ----
	R_FxVolumesCullView( tr.viewDef );
	// ---- END WP-SPRITE-FX ----

	// ---- GX1 / GX1-3: admit visible GPU cloth panels (nearest panel exempt from pixel cap) ----
	R_ClothAdmitView( tr.viewDef );
	// ---- END GX1 ----

	R_NumberRecordLights();		// F1: numbers the lights that get a record ( a view with lists, or the fog's records )
	R_VolumetricFogGatherLightGridAreas( tr.viewDef );	// WP-R5: up to 4 visible portal-area LightGrids for volumetric GI

	// adds ambient surfaces and create any necessary interaction surfaces to add to the light lists
	const uint64 addModelsStart = Sys_Microseconds();		// track F ( F7a ): like usAddLights
	R_AddModels();
	tr.pc.usAddModels += Sys_Microseconds() - addModelsStart;

	// build up the GUIs on world surfaces
	R_AddInGameGuis( tr.viewDef->drawSurfs, tr.viewDef->numDrawSurfs );

	// WP-SFX4 (Lane A): emit standard frontend quad drawSurfs for pure-sprite fx_volume defs before R_SortDrawSurfs
	R_EmitLaneAFxVolumeDrawSurfs( tr.viewDef );

	//puncho start - R5 join: the cut of a view above the sort's space comes before the light lists are built, so a
	// surface that is cut takes no pool words, no upload and keeps no light's shadow maps alive ( the cut stood behind
	// R_OptimizeViewLightsList; the surfaces kept are the first in link order either way )
	// The packed sort key has only 18 bits for the draw-surface index.
	tr.pc.c_drawSurfs += tr.viewDef->numDrawSurfs;
	const int maxSorted = r_maxSortedDrawSurfs.GetInteger();
	if( tr.viewDef->numDrawSurfs > maxSorted )
	{
		tr.pc.c_drawSurfsClamped += tr.viewDef->numDrawSurfs - maxSorted;
		if( !tr.drawSurfClampWarned )
		{
			common->Warning( "draw surfaces clamped from %d to %d", tr.viewDef->numDrawSurfs, maxSorted );
			tr.drawSurfClampWarned = true;
		}
		tr.viewDef->numDrawSurfs = maxSorted;
	}
	//puncho end

	R_BuildLightLists();		// F1: fills the listed-surface counts the optimize below reads ( a view with records )

	// any viewLight that didn't have visible surfaces can have it's shadows removed
	R_OptimizeViewLightsList();

	// sort all the ambient surfaces for translucency ordering
	R_SortDrawSurfs( tr.viewDef->drawSurfs, tr.viewDef->numDrawSurfs );

	// ---- WP-PPR0 / H4 ( Wave 3C ): cluster visible MF_PPR planes + external H4 planes ----
	R_ExtractPprPlanes( tr.viewDef );
	// ---- END WP-PPR0 / H4 ----

	// RB: find closest environment probes before subviews so WP-J25 hero mirror can inherit them cleanly
	R_FindClosestEnvironmentProbes();

	// generate any subviews (mirrors, cameras, etc) before adding this view
	if( R_GenerateSubViews( tr.viewDef->drawSurfs, tr.viewDef->numDrawSurfs ) )
	{
		// if we are debugging subviews, allow the skipping of the main view draw
		if( r_subviewOnly.GetBool() )
		{
			return;
		}
	}

	R_ShadowCacheDecide();		// S: decides this view's shadow ops and skip set; no-op until then

	R_LightSetsEmit( lightSetsCmd );		// TRACK J ( WP-J29 ): the live atlases rewritten before this view draws

	R_GatherSsrRtView( tr.viewDef );

	// add the rendering commands for this viewDef
	R_AddDrawViewCmd( parms, false );

	// restore view in case we are a subview
	tr.viewDef = oldView;
}

/*
================
R_RenderPostProcess

Because R_RenderView may be called by subviews we have to make sure the post process
pass happens after the active view and its subviews is done rendering.
================
*/
void R_RenderPostProcess( viewDef_t* parms )
{
	viewDef_t* oldView = tr.viewDef;

	if( !( parms->renderView.rdflags & RDF_IRRADIANCE ) )
	{
		R_AddDrawPostProcess( parms );
	}

	tr.viewDef = oldView;
}
