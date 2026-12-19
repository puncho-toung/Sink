/*
===========================================================================

SinkX Deterministic Physics Engine
Manifolds: witness face selection, closed boundary-form clipping with feature
provenance, guarded OBB fast path, sole witness fallback, stable key sort,
donor reduction and one-exit publication (M1-D1 + SXR-7/15/26(c)).

All geometry is evaluated in canonical A's COM frame in binary64, composed
exactly as SX_GJK_Distance composes it. Chart orientation predicates use a
binary64 filter with an exact 132-word base-2^32 integer fallback. The FP
scope is entered once per public entry; every internal helper is unscoped.

===========================================================================
*/

#include "SinkX_manifold_local.h"

#include <string.h>

namespace sxManifold
{

static void MFrameSetup( const sxPose_t& p2cA, const sxPose_t& cwA, const sxPose_t& p2cB, const sxPose_t& cwB, mfFrame_t& f )
{
	SX_PoseToXform( p2cA, f.pa );
	SX_PoseToXform( p2cB, f.pb );
	SX_PoseToXform( cwA, f.wa );
	SX_PoseToXform( cwB, f.wb );
	// widen world origins, subtract, then rotate into A's COM frame (SX_GJK_Distance order)
	const sxVec3d_t dWorld = MV( f.wb.origin.x - f.wa.origin.x, f.wb.origin.y - f.wa.origin.y, f.wb.origin.z - f.wa.origin.z );
	f.b = MRotateT( f.wa.basis, dWorld );
	for( int k = 0; k < 3; k++ )
	{
		f.Q[k] = MRotateT( f.wa.basis, f.wb.basis[k] );
	}
	for( int k = 0; k < 3; k++ )
	{
		f.xfB.basis[k] = MRotate( f.Q, f.pb.basis[k] );
	}
	const sxVec3d_t off = MRotate( f.Q, f.pb.origin );
	f.xfB.origin = MV( f.b.x + off.x, f.b.y + off.y, f.b.z + off.z );
}

static void MPoseSide( mfSide_t& s, const sxHull_t& h, const sxHullXform_t& xf )
{
	s.hull = &h;
	s.xf = xf;
	s.numVerts = h.numVerts;
	s.radius = h.radius;
	for( uint32 i = 0; i < s.numVerts; i++ )
	{
		const sxVec3d_t local = MV( h.x[i], h.y[i], h.z[i] );
		const sxVec3d_t r = MRotate( xf.basis, local );
		s.v[i] = MV( r.x + xf.origin.x, r.y + xf.origin.y, r.z + xf.origin.z );
	}
	s.T = 0.0;
	s.face = SX_ABSENT_FACE;
	s.certified = 0U;
	s.align = 0.0;
	s.extreme = 0.0;
	s.extremeCount = 0U;
	s.extremeIds[0] = SX_MF_NONE;
	s.extremeIds[1] = SX_MF_NONE;
	s.core = MV( 0.0, 0.0, 0.0 );
	s.hasFaces = ( h.kind != SX_HULL_BALL ) && ( h.numFaces > 0U );
}

static double MMaxPosed( const mfSide_t& s )
{
	double m = 0.0;
	for( uint32 i = 0; i < s.numVerts; i++ )
	{
		m = MMax( m, MMaxAbs3( s.v[i] ) );
	}
	return m;
}

static void MContextInit( mfCtx_t& c, sxManifoldWorkspace_t* ws, sxManifoldDiag_t* diag, const sxSettings_t& settings,
						  const double closing, const uint32 pieceA, const uint32 pieceB )
{
	memset( ( void* )&c, 0, sizeof( c ) );
	c.ws = ws;
	c.diag = diag;
	c.settings = &settings;
	c.closing = closing;
	c.pieceA = pieceA;
	c.pieceB = pieceB;
	if( ws != NULL )
	{
		c.cand = ws->candidates;
		c.candCap = SX_MANIFOLD_MAX_CANDIDATES;
		c.limit = ( ws->candidateLimit >= 1U && ws->candidateLimit <= SX_MANIFOLD_MAX_CANDIDATES ) ? ws->candidateLimit : SX_MANIFOLD_MAX_CANDIDATES;
	}
	c.path = SX_MANIFOLD_PATH_NONE;
	c.side[0].face = SX_ABSENT_FACE;
	c.side[1].face = SX_ABSENT_FACE;
	c.edgeA = -1;
	c.edgeB = -1;
}

/*
==============================================================================

	Validation

==============================================================================
*/

static bool MHullOk( const sxHull_t& h )
{
	if( h.numVerts < 1U || h.numVerts > SX_MAX_HULL_VERTS || h.kind > SX_HULL_BALL )
	{
		return false;
	}
	if( h.numFaces > SX_MAX_HULL_FACES || h.numEdges > SX_MAX_HULL_EDGES || h.numLoop > SX_MAX_HULL_LOOPS )
	{
		return false;
	}
	if( !MFiniteF( h.radius ) || h.radius < 0.0f )
	{
		return false;
	}
	for( uint32 i = 0; i < h.numVerts; i++ )
	{
		if( !MFiniteF( h.x[i] ) || !MFiniteF( h.y[i] ) || !MFiniteF( h.z[i] ) )
		{
			return false;
		}
	}
	if( h.kind == SX_HULL_BALL )
	{
		return ( h.numVerts == 1U ) && ( h.numFaces == 0U ) && ( h.radius > 0.0f );
	}
	if( h.numFaces < 1U || ( h.kind == SX_HULL_FLAT && h.numFaces != 1U ) )
	{
		return false;
	}
	for( uint32 f = 0; f < h.numFaces; f++ )
	{
		const uint32 cnt = h.faceCount[f];
		const uint32 first = h.faceFirst[f];
		if( cnt < 3U || first + cnt > h.numLoop )
		{
			return false;
		}
		for( int k = 0; k < 4; k++ )
		{
			if( !MFiniteF( h.plane[f][k] ) )
			{
				return false;
			}
		}
		if( h.plane[f][0] == 0.0f && h.plane[f][1] == 0.0f && h.plane[f][2] == 0.0f )
		{
			return false;
		}
		for( uint32 k = 0; k < cnt; k++ )
		{
			if( h.faceVerts[first + k] >= h.numVerts )
			{
				return false;
			}
		}
	}
	for( uint32 e = 0; e < h.numEdges; e++ )
	{
		if( h.edgeVerts[e][0] >= h.edgeVerts[e][1] || h.edgeVerts[e][1] >= h.numVerts )
		{
			return false;
		}
	}
	return true;
}

static bool MSettingsOk( const sxSettings_t& s )
{
	return MFiniteF( s.restGap ) && MFiniteF( s.contactBand ) && MFiniteF( s.contactDrop )
		&& ( s.restGap > 0.0f ) && ( s.contactBand >= s.restGap ) && ( s.contactDrop >= s.contactBand );
}

static bool MPairOk( const sxManifoldPair_t& p )
{
	if( !SX_HandleValid( p.bodyA ) || !SX_HandleValid( p.bodyB ) || SX_CompareHandles( p.bodyA, p.bodyB ) >= 0 )
	{
		return false;
	}
	if( p.pieceA >= SX_MAX_SHAPE_PIECES || p.pieceB >= SX_MAX_SHAPE_PIECES )
	{
		return false;
	}
	return MPoseFinite( p.pieceToComA ) && MPoseFinite( p.pieceToComB ) && MPoseFinite( p.comWorldA ) && MPoseFinite( p.comWorldB );
}

/*
==============================================================================

	Features, admission and candidate emission

==============================================================================
*/

// §2: a vertex references its opposite side; otherwise two faces -> A, one face -> present side, none -> A.
uint64 MFeature( const mfCtx_t& c, const uint32 kind, const uint32 idA, const uint32 idB, const uint32 faceA, const uint32 faceB )
{
	uint32 ref = 0U;
	if( kind == SX_FEATURE_VERTEX_A )
	{
		ref = 1U;
	}
	else if( kind == SX_FEATURE_VERTEX_B )
	{
		ref = 0U;
	}
	else
	{
		const bool hasA = faceA != SX_ABSENT_FACE;
		const bool hasB = faceB != SX_ABSENT_FACE;
		ref = ( !hasA && hasB ) ? 1U : 0U;
	}
	return SX_PackFeature( c.pieceA, c.pieceB, ref, faceA, faceB, kind, idA, idB );
}

uint64 MVertexKey( const mfCtx_t& c, const uint32 s, const uint32 vid, const uint32 faceA, const uint32 faceB )
{
	if( s == 0U )
	{
		return MFeature( c, SX_FEATURE_VERTEX_A, vid, SX_ABSENT_ID, faceA, faceB );
	}
	return MFeature( c, SX_FEATURE_VERTEX_B, SX_ABSENT_ID, vid, faceA, faceB );
}

// §4.1: narrow both anchors to their body COM frames and reconstruct g = RN32( nWorld . R_A ( localA - b - Q localB ) ).
bool MGap( const mfFrame_t& f, const sxVec3d_t& nW, const sxVec3d_t& pA, const sxVec3d_t& pB, idVec3& lA, idVec3& lB, float& g )
{
	lA.Set( ( float )pA.x, ( float )pA.y, ( float )pA.z );
	const sxVec3d_t lb = MRotateT( f.Q, MSub( pB, f.b ) );
	lB.Set( ( float )lb.x, ( float )lb.y, ( float )lb.z );
	if( !MFiniteF( lA.x ) || !MFiniteF( lA.y ) || !MFiniteF( lA.z ) || !MFiniteF( lB.x ) || !MFiniteF( lB.y ) || !MFiniteF( lB.z ) )
	{
		return false;
	}
	const sxVec3d_t dA = MWiden( lA );
	const sxVec3d_t dB = MWiden( lB );
	const sxVec3d_t v = MSub( MSub( dA, f.b ), MRotate( f.Q, dB ) );
	const sxVec3d_t w = MRotate( f.wa.basis, v );
	const double gd = MDot( nW, w );
	if( !MFinite( gd ) )
	{
		return false;
	}
	g = ( float )gd;
	return MFiniteF( g );
}

// Admits one fully constructed pair (anchors already radius-adjusted) into the raw candidate store.
void MEmit( mfCtx_t& c, const sxVec3d_t& pA, const sxVec3d_t& pB, const uint64 feature )
{
	c.generated++;
	idVec3 lA;
	idVec3 lB;
	float g = 0.0f;
	if( !MFinite3( pA ) || !MFinite3( pB ) || !MGap( c.frame, c.nW, pA, pB, lA, lB, g ) )
	{
		c.numeric = true;
		return;
	}
	if( !MAdmit( g, c.closing, *c.settings ) )
	{
		return;
	}
	if( c.count >= c.limit || c.count >= c.candCap )
	{
		c.overflow = true;
		return;
	}
	sxManifoldCandidate_t& o = c.cand[c.count];
	o.pA = MV( MCanonD( pA.x ), MCanonD( pA.y ), MCanonD( pA.z ) );
	o.pB = MV( MCanonD( pB.x ), MCanonD( pB.y ), MCanonD( pB.z ) );
	o.gap = MCanonD( ( double )g );
	o.feature = feature;
	c.count++;
}

// Core-feature pair: incident/reference anchors on their own bodies, then the radius offsets.
void MEmitCore( mfCtx_t& c, const uint32 sFirst, const sxVec3d_t& pFirst, const sxVec3d_t& pOther, const uint64 feature )
{
	sxVec3d_t pA = ( sFirst == 0U ) ? pFirst : pOther;
	sxVec3d_t pB = ( sFirst == 0U ) ? pOther : pFirst;
	if( c.side[0].radius != 0.0 )
	{
		pA = MSub( pA, MScale( c.n, c.side[0].radius ) );
	}
	if( c.side[1].radius != 0.0 )
	{
		pB = MAdd( pB, MScale( c.n, c.side[1].radius ) );
	}
	MEmit( c, pA, pB, feature );
}

static void MDiscard( mfCtx_t& c, const uint32 start )
{
	c.count = start;
	c.overflow = false;
	c.numeric = false;
}

void MRecordPeak( mfCtx_t& c )
{
	if( c.diag != NULL && c.count > c.diag->peakCandidates )
	{
		c.diag->peakCandidates = c.count;
	}
}

/*
==============================================================================

	Candidate sort, deduplication, donor reduction and publication (§4.5)

==============================================================================
*/

// §4.5 item 3 tie-break on equal feature key: smaller published gap, then lexicographically
// smaller (pA.x, pA.y, pA.z, pB.x, pB.y, pB.z).
static bool MCandBetter( const sxManifoldCandidate_t& a, const sxManifoldCandidate_t& b )
{
	if( a.gap != b.gap )
	{
		return a.gap < b.gap;
	}
	if( a.pA.x != b.pA.x ) { return a.pA.x < b.pA.x; }
	if( a.pA.y != b.pA.y ) { return a.pA.y < b.pA.y; }
	if( a.pA.z != b.pA.z ) { return a.pA.z < b.pA.z; }
	if( a.pB.x != b.pB.x ) { return a.pB.x < b.pB.x; }
	if( a.pB.y != b.pB.y ) { return a.pB.y < b.pB.y; }
	return a.pB.z < b.pB.z;
}

// Stable radix sort by unsigned feature key + deduplication into ws.order[0..outUniqueCount-1].
// Returns false if distinct disjoint points claim the same provenance key (certificate violation).
static bool MSortAndDedup( mfCtx_t& c, uint32& outUniqueCount, const bool checkDisjoint )
{
	outUniqueCount = 0U;
	if( c.count == 0U )
	{
		return true;
	}
	sxManifoldWorkspace_t& ws = *c.ws;
	for( uint32 i = 0; i < c.count; i++ )
	{
		ws.sortItems[0][i].key = c.cand[i].feature;
		ws.sortItems[0][i].source = i;
		ws.sortItems[0][i].reserved = 0U;
	}
	if( SX_RadixSort( ws.sortItems[0], ws.sortItems[1], c.count ) != SX_OK )
	{
		return false;
	}
	const double tol = c.side[0].T + c.side[1].T;
	uint32 i = 0U;
	while( i < c.count )
	{
		const uint64 key = ws.sortItems[0][i].key;
		uint32 best = ws.sortItems[0][i].source;
		uint32 j = i + 1U;
		while( j < c.count && ws.sortItems[0][j].key == key )
		{
			const uint32 idx = ws.sortItems[0][j].source;
			if( checkDisjoint )
			{
				const double errA = MMaxAbs3( MSub( c.cand[idx].pA, c.cand[best].pA ) );
				const double errB = MMaxAbs3( MSub( c.cand[idx].pB, c.cand[best].pB ) );
				if( !( errA <= tol ) || !( errB <= tol ) )
				{
					return false;
				}
			}
			if( MCandBetter( c.cand[idx], c.cand[best] ) )
			{
				best = idx;
			}
			j++;
		}
		ws.order[outUniqueCount++] = best;
		i = j;
	}
	return true;
}

// §4.5 item 4: donor four-point reduction in ascending key order using incident-side 3D positions P
// and oriented reference normal N (reference outward normal pointing toward the incident side).
static uint32 MReduceIndices( const sxManifoldCandidate_t* candidates, const uint32* order, const uint32 count,
							  const sxVec3d_t& nInA, const bool refIsB, uint32 keep[SX_MAX_MANIFOLD_POINTS] )
{
	if( count == 0U )
	{
		return 0U;
	}
	if( count <= SX_MAX_MANIFOLD_POINTS )
	{
		for( uint32 i = 0; i < count; i++ )
		{
			keep[i] = ( order != NULL ) ? order[i] : i;
		}
		return count;
	}
	// Reference outward normal toward incident side: +n (B->A) when B is ref, -n (A->B) when A is ref
	const sxVec3d_t refNormal = refIsB ? nInA : MScale( nInA, -1.0 );

	// Deepest point (minimum gap), replacing only on strict gap_i < gap_{i0} - 0.01 u
	uint32 i0 = 0U;
	double gap0 = candidates[( order != NULL ) ? order[0] : 0U].gap;
	for( uint32 i = 1U; i < count; i++ )
	{
		const uint32 idx = ( order != NULL ) ? order[i] : i;
		const double gi = candidates[idx].gap;
		if( gi < gap0 - SX_MF_DEPTH_PREFERENCE )
		{
			i0 = i;
			gap0 = gi;
		}
	}

	const sxManifoldCandidate_t& c0 = candidates[( order != NULL ) ? order[i0] : i0];
	const sxVec3d_t p0 = refIsB ? c0.pA : c0.pB;

	// Farthest point from i0 (strictly greatest positive squared distance)
	int32 i1 = -1;
	double farthest = 0.0;
	for( uint32 i = 0; i < count; i++ )
	{
		const sxManifoldCandidate_t& ci = candidates[( order != NULL ) ? order[i] : i];
		const sxVec3d_t pi = refIsB ? ci.pA : ci.pB;
		const sxVec3d_t diff = MSub( pi, p0 );
		const double d2 = MDot( diff, diff );
		if( d2 > farthest )
		{
			farthest = d2;
			i1 = ( int32 )i;
		}
	}

	uint32 sel[SX_MAX_MANIFOLD_POINTS];
	uint32 numKeep = 0U;
	sel[numKeep++] = i0;
	if( i1 >= 0 )
	{
		sel[numKeep++] = ( uint32 )i1;
		const sxManifoldCandidate_t& c1 = candidates[( order != NULL ) ? order[i1] : ( uint32 )i1];
		const sxVec3d_t p1 = refIsB ? c1.pA : c1.pB;
		const sxVec3d_t diag = MSub( p1, p0 );
		int32 i2 = -1;
		int32 i3 = -1;
		double maxArea = 0.0;
		double minArea = 0.0;
		for( uint32 i = 0; i < count; i++ )
		{
			const sxManifoldCandidate_t& ci = candidates[( order != NULL ) ? order[i] : i];
			const sxVec3d_t pi = refIsB ? ci.pA : ci.pB;
			const double area = MDot( MCross( diag, MSub( pi, p0 ) ), refNormal );
			if( area > maxArea )
			{
				maxArea = area;
				i2 = ( int32 )i;
			}
			if( area < minArea )
			{
				minArea = area;
				i3 = ( int32 )i;
			}
		}
		if( i2 >= 0 )
		{
			sel[numKeep++] = ( uint32 )i2;
		}
		if( i3 >= 0 )
		{
			sel[numKeep++] = ( uint32 )i3;
		}
	}

	// Sort selected slots into strictly ascending key order (input is already strictly ascending)
	for( uint32 a = 1U; a < numKeep; a++ )
	{
		const uint32 keySlot = sel[a];
		uint32 b = a;
		while( b > 0U && sel[b - 1U] > keySlot )
		{
			sel[b] = sel[b - 1U];
			b--;
		}
		sel[b] = keySlot;
	}
	for( uint32 k = 0; k < numKeep; k++ )
	{
		keep[k] = ( order != NULL ) ? order[sel[k]] : sel[k];
	}
	return numKeep;
}

// §4.5 item 5: one-exit publication. Leaves outManifold untouched on nonfinite failure.
static sxStatus_t MPublishManifold( const mfFrame_t& frame, const sxManifoldCandidate_t* candidates,
									const uint32* keep, const uint32 numKeep, const idVec3& worldNormalBtoA,
									const bool refIsB, const sxSettings_t& settings, sxManifold_t& outManifold )
{
	sxManifold_t result;
	memset( ( void* )&result, 0, sizeof( result ) );
	if( numKeep == 0U )
	{
		outManifold = result;
		return SX_OK;
	}
	if( numKeep > SX_MAX_MANIFOLD_POINTS )
	{
		return SX_INVALID_ARGUMENT;
	}
	const sxVec3d_t nW = MWiden( worldNormalBtoA );
	const double nLen = MFinite3( nW ) ? SX_SqrtD( MDot( nW, nW ) ) : 0.0;
	if( !MFinite( nLen ) || !( nLen > 0.0 ) || !( MAbs( nLen - 1.0 ) <= SX_MF_NORMAL_ALLOWANCE ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	bool ok = true;
	result.normal.x = MCanonF( worldNormalBtoA.x, ok );
	result.normal.y = MCanonF( worldNormalBtoA.y, ok );
	result.normal.z = MCanonF( worldNormalBtoA.z, ok );
	if( !ok )
	{
		return SX_NUMERICAL_FAILURE;
	}

	uint32 flags = refIsB ? SX_MANIFOLD_REF_IS_B : 0U;
	for( uint32 k = 0; k < numKeep; k++ )
	{
		const sxManifoldCandidate_t& cand = candidates[keep[k]];
		if( !MFinite3( cand.pA ) || !MFinite3( cand.pB ) || !MFinite( cand.gap ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		const sxVec3d_t lb = MRotateT( frame.Q, MSub( cand.pB, frame.b ) );
		if( !MFinite3( lb ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		sxManifoldPoint_t& pt = result.point[k];
		pt.feature = cand.feature;
		pt.localA.x = MCanonF( ( float )cand.pA.x, ok );
		pt.localA.y = MCanonF( ( float )cand.pA.y, ok );
		pt.localA.z = MCanonF( ( float )cand.pA.z, ok );
		pt.localB.x = MCanonF( ( float )lb.x, ok );
		pt.localB.y = MCanonF( ( float )lb.y, ok );
		pt.localB.z = MCanonF( ( float )lb.z, ok );
		pt.gap = MCanonF( ( float )cand.gap, ok );
		pt.reserved = 0U;
		if( !ok )
		{
			return SX_NUMERICAL_FAILURE;
		}
		if( pt.gap > settings.contactBand )
		{
			flags |= SX_MANIFOLD_SPECULATIVE;
		}
	}
	result.count = numKeep;
	result.flags = flags;
	result.reserved = 0U;
	outManifold = result;
	return SX_OK;
}

static sxStatus_t MReduceCandidatesCore( const sxManifoldPair_t& pair, const sxManifoldCandidate_t* candidates,
										 const uint32 count, const idVec3& worldNormalBtoA, const bool refIsB,
										 const sxSettings_t& settings, sxManifold_t& outManifold )
{
	if( !MPairOk( pair ) || !MSettingsOk( settings ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !MFiniteF( worldNormalBtoA.x ) || !MFiniteF( worldNormalBtoA.y ) || !MFiniteF( worldNormalBtoA.z ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( count == 0U )
	{
		sxManifold_t empty;
		memset( ( void* )&empty, 0, sizeof( empty ) );
		outManifold = empty;
		return SX_OK;
	}
	if( candidates == NULL )
	{
		return SX_INVALID_ARGUMENT;
	}
	for( uint32 i = 1U; i < count; i++ )
	{
		if( !( candidates[i].feature > candidates[i - 1U].feature ) )
		{
			return SX_INVALID_ARGUMENT;
		}
	}
	const sxVec3d_t nW = MWiden( worldNormalBtoA );
	const double nLen = MFinite3( nW ) ? SX_SqrtD( MDot( nW, nW ) ) : 0.0;
	if( !MFinite( nLen ) || !( nLen > 0.0 ) || !( MAbs( nLen - 1.0 ) <= SX_MF_AXIS_AGREE ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	bool canonOk = true;
	const idVec3 normW( MCanonF( worldNormalBtoA.x, canonOk ), MCanonF( worldNormalBtoA.y, canonOk ), MCanonF( worldNormalBtoA.z, canonOk ) );
	if( !canonOk )
	{
		return SX_INVALID_ARGUMENT;
	}
	mfFrame_t frame;
	MFrameSetup( pair.pieceToComA, pair.comWorldA, pair.pieceToComB, pair.comWorldB, frame );
	const sxVec3d_t nInA = MRotateT( frame.wa.basis, MWiden( normW ) );
	if( !MFinite3( nInA ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	uint32 keep[SX_MAX_MANIFOLD_POINTS];
	const uint32 numKeep = MReduceIndices( candidates, NULL, count, nInA, refIsB, keep );
	return MPublishManifold( frame, candidates, keep, numKeep, normW, refIsB, settings, outManifold );
}

/*
==============================================================================

	Normal setup, general dispatch and core entry pipelines

==============================================================================
*/

static bool MCheckPosedFinite( const mfCtx_t& c )
{
	if( !MFinite3( c.frame.b ) )
	{
		return false;
	}
	for( int k = 0; k < 3; k++ )
	{
		if( !MFinite3( c.frame.Q[k] ) || !MFinite3( c.frame.wa.basis[k] ) || !MFinite3( c.frame.wb.basis[k] ) )
		{
			return false;
		}
	}
	for( uint32 s = 0; s < 2U; s++ )
	{
		for( uint32 i = 0; i < c.side[s].numVerts; i++ )
		{
			if( !MFinite3( c.side[s].v[i] ) )
			{
				return false;
			}
		}
	}
	return true;
}

static bool MSetupBasisFromWorld( mfCtx_t& c, const idVec3& normW )
{
	bool ok = true;
	c.nWorld.x = MCanonF( normW.x, ok );
	c.nWorld.y = MCanonF( normW.y, ok );
	c.nWorld.z = MCanonF( normW.z, ok );
	if( !ok )
	{
		return false;
	}
	c.nW = MWiden( c.nWorld );
	idVec3 wt1;
	idVec3 wt2;
	SX_ContactTangentBasis( c.nWorld, wt1, wt2 );
	c.t1 = MRotateT( c.frame.wa.basis, MWiden( wt1 ) );
	c.t2 = MRotateT( c.frame.wa.basis, MWiden( wt2 ) );
	return MFinite3( c.t1 ) && MFinite3( c.t2 );
}

static bool MSetupNormalFromA( mfCtx_t& c, const sxVec3d_t& nInA )
{
	if( !MFinite3( nInA ) )
	{
		return false;
	}
	const double nLen = SX_SqrtD( MDot( nInA, nInA ) );
	if( !MFinite( nLen ) || !( nLen > 0.0 ) || !( MAbs( nLen - 1.0 ) <= SX_MF_NORMAL_ALLOWANCE ) )
	{
		return false;
	}
	c.n = ( MAbs( nLen - 1.0 ) <= 16.0 * SX_MF_EPS ) ? nInA : MScale( nInA, 1.0 / nLen );
	const sxVec3d_t nwD = MRotate( c.frame.wa.basis, c.n );
	if( !MFinite3( nwD ) )
	{
		return false;
	}
	idVec3 rawW( ( float )nwD.x, ( float )nwD.y, ( float )nwD.z );
	idVec3 normW;
	if( !SX_NormalizeVec3( rawW, normW ) )
	{
		return false;
	}
	return MSetupBasisFromWorld( c, normW );
}

static bool MSetupNormalFromWorld( mfCtx_t& c, const idVec3& worldNormalBtoA )
{
	idVec3 normW;
	if( !SX_NormalizeVec3( worldNormalBtoA, normW ) )
	{
		return false;
	}
	if( !MSetupBasisFromWorld( c, normW ) )
	{
		return false;
	}
	const sxVec3d_t nRaw = MRotateT( c.frame.wa.basis, c.nW );
	const double nLen = SX_SqrtD( MDot( nRaw, nRaw ) );
	if( !MFinite3( nRaw ) || !MFinite( nLen ) || !( nLen > 0.0 ) )
	{
		return false;
	}
	c.n = MScale( nRaw, 1.0 / nLen );
	return MFinite3( c.n );
}

static bool MFaceExposedWithinT( const mfCtx_t& c, const uint32 s )
{
	const mfSide_t& sd = c.side[s];
	if( !sd.hasFaces || sd.certified == 0U || !( sd.align > 0.0 ) || sd.face >= sd.hull->numFaces )
	{
		return false;
	}
	const sxHull_t& h = *sd.hull;
	const uint32 cnt = h.faceCount[sd.face];
	const uint32 first = h.faceFirst[sd.face];
	if( cnt < 3U )
	{
		return false;
	}
	for( uint32 k = 0; k < cnt; k++ )
	{
		const uint32 v = h.faceVerts[first + k];
		const double p = MDot( sd.v[v], c.n );
		const double d = ( s == 0U ) ? ( p - sd.extreme ) : ( sd.extreme - p );
		if( !( d <= sd.T ) )
		{
			return false;
		}
	}
	return true;
}

// General path for two face-bearing hulls: exposed edge pair, closed face-face clip,
// rank-one/rim clip, and lower-dimensional exposed feature fallback.
static sxStatus_t MRunGeneralPatch( mfCtx_t& c, const bool useWitness, bool& outHavePatch )
{
	outHavePatch = false;

	// 1. Exposed edge-edge proper crossing (§4.3: test before tiling a face patch)
	if( c.side[0].extremeCount == 2U && c.side[1].extremeCount == 2U
		&& !MFaceExposedWithinT( c, 0U ) && !MFaceExposedWithinT( c, 1U ) )
	{
		const uint32 start = c.count;
		if( MExposedEdgePair( c, useWitness ) )
		{
			MRecordPeak( c );
			if( c.overflow )
			{
				return SX_CAPACITY;
			}
			if( !c.numeric )
			{
				c.refIsB = false;
				c.path = SX_MANIFOLD_PATH_EDGE_PAIR;
				if( c.count > start )
				{
					c.diag->edgePairUsed++;
				}
				outHavePatch = true;
				return SX_OK;
			}
			MDiscard( c, start );
		}
	}

	// 2. Both faces certified with positive outward alignment -> closed boundary-form clip
	if( c.side[0].certified != 0U && c.side[1].certified != 0U
		&& c.side[0].align > 0.0 && c.side[1].align > 0.0 )
	{
		const uint32 ref = ( c.side[1].align > c.side[0].align ) ? 1U : 0U;
		const uint32 start = c.count;
		const uint32 genStart = c.generated;
		if( MFaceClip( c, ref ) )
		{
			MRecordPeak( c );
			if( c.overflow )
			{
				return SX_CAPACITY;
			}
			if( c.count > start || c.generated > genStart )
			{
				c.refIsB = ( ref == 1U );
				c.path = SX_MANIFOLD_PATH_FACE_CLIP;
				outHavePatch = true;
				return SX_OK;
			}
		}
		else
		{
			MRecordPeak( c );
			if( c.overflow )
			{
				return SX_CAPACITY;
			}
			MDiscard( c, start );
		}
	}

	// 3. One certified face vs rank-one, point, or straight subdivided exposed rim
	const bool okA = ( c.side[0].certified != 0U ) && ( c.side[0].align > 0.0 );
	const bool okB = ( c.side[1].certified != 0U ) && ( c.side[1].align > 0.0 );
	if( okA || okB )
	{
		uint32 ref = okA ? 0U : 1U;
		if( okA && okB )
		{
			ref = ( c.side[1].align > c.side[0].align ) ? 1U : 0U;
		}
		const uint32 start = c.count;
		const uint32 genStart = c.generated;
		if( MRankOneOrRimClip( c, ref ) )
		{
			MRecordPeak( c );
			if( c.overflow )
			{
				return SX_CAPACITY;
			}
			if( c.count > start || c.generated > genStart )
			{
				c.refIsB = ( ref == 1U );
				c.path = SX_MANIFOLD_PATH_FACE_CLIP;
				outHavePatch = true;
				return SX_OK;
			}
		}
		else
		{
			MRecordPeak( c );
			if( c.overflow )
			{
				return SX_CAPACITY;
			}
			MDiscard( c, start );
		}
	}

	// 4. Lower-dimensional exposed feature pair without certified face clip
	const uint32 start = c.count;
	const uint32 genStart = c.generated;
	if( MExposedLowerDim( c, useWitness ) )
	{
		MRecordPeak( c );
		if( c.overflow )
		{
			return SX_CAPACITY;
		}
		if( c.count > start || c.generated > genStart )
		{
			c.refIsB = false;
			c.path = SX_MANIFOLD_PATH_EDGE_PAIR;
			if( c.count > start )
			{
				c.diag->edgePairUsed++;
			}
			outHavePatch = true;
			return SX_OK;
		}
	}
	else
	{
		MRecordPeak( c );
		if( c.overflow )
		{
			return SX_CAPACITY;
		}
		MDiscard( c, start );
	}
	return SX_OK;
}

static void MFinalizeDiag( mfCtx_t& c, const uint32 uniqueCount )
{
	c.diag->path = c.path;
	c.diag->rawCandidates = c.generated;
	c.diag->candidatesBeforeReduce = uniqueCount;
	MRecordPeak( c );
	c.diag->faceA = c.side[0].face;
	c.diag->faceB = c.side[1].face;
	c.diag->certifiedA = c.side[0].certified;
	c.diag->certifiedB = c.side[1].certified;
	c.diag->refIsB = ( uniqueCount > 0U && c.refIsB ) ? 1U : 0U;
}

// I6: verifies that side s's core witness actually lies on/inside the posed hull (rejects stale-pose witnesses).
static bool MWitnessOnHull( const mfCtx_t& c, const uint32 s )
{
	const mfSide_t& sd = c.side[s];
	const sxHull_t& h = *sd.hull;
	const double T = MPieceTolerance( c, sd );
	const double tol = T + c.convErr;
	if( !MFinite( tol ) )
	{
		return false;
	}
	if( h.kind == SX_HULL_BALL )
	{
		const sxVec3d_t diff = MSub( sd.core, sd.v[0] );
		const double d2 = MDot( diff, diff );
		return MFinite( d2 ) && ( d2 <= tol * tol );
	}
	const sxVec3d_t pl = MRotateT( sd.xf.basis, MSub( sd.core, sd.xf.origin ) );
	if( !MFinite3( pl ) )
	{
		return false;
	}
	if( h.kind == SX_HULL_FLAT )
	{
		const sxVec3d_t N = MV( h.plane[0][0], h.plane[0][1], h.plane[0][2] );
		const double hh = h.plane[0][3];
		const double nl = SX_SqrtD( MDot( N, N ) );
		if( !( nl > 0.0 ) || !( MAbs( ( MDot( N, pl ) - hh ) / nl ) <= tol ) )
		{
			return false;
		}
		const uint32 cnt = h.faceCount[0];
		const uint32 first = h.faceFirst[0];
		for( uint32 k = 0; k < cnt; k++ )
		{
			const uint32 va = h.faceVerts[first + k];
			const uint32 vb = h.faceVerts[first + ( k + 1U ) % cnt];
			const sxVec3d_t a = MV( h.x[va], h.y[va], h.z[va] );
			const sxVec3d_t b = MV( h.x[vb], h.y[vb], h.z[vb] );
			const sxVec3d_t out = MCross( MSub( b, a ), N );
			const double ol = SX_SqrtD( MDot( out, out ) );
			if( !( ol > 0.0 ) || !( MDot( out, MSub( pl, a ) ) / ol <= tol ) )
			{
				return false;
			}
		}
		return true;
	}
	for( uint32 f = 0; f < h.numFaces; f++ )
	{
		const sxVec3d_t N = MV( h.plane[f][0], h.plane[f][1], h.plane[f][2] );
		const double hh = h.plane[f][3];
		const double nl = SX_SqrtD( MDot( N, N ) );
		if( !( nl > 0.0 ) || !( ( MDot( N, pl ) - hh ) / nl <= tol ) )
		{
			return false;
		}
	}
	return true;
}

// Core measured-pair candidate builder shared by SX_Manifold_Build and SX_Manifold_BuildCandidates.
static sxStatus_t MBuildCore( const sxManifoldPair_t& pair, const sxHull_t& hullA, const sxHull_t& hullB,
							  const sxGjkResult_t& measurement, const double closingTravel,
							  const sxSettings_t& settings, const bool forceGeneralPath,
							  sxManifoldWorkspace_t& ws, mfCtx_t& c, uint32& outUniqueCount )
{
	outUniqueCount = 0U;
	memset( ( void* )&ws.diag, 0, sizeof( ws.diag ) );
	MContextInit( c, &ws, &ws.diag, settings, closingTravel, pair.pieceA, pair.pieceB );
	MFrameSetup( pair.pieceToComA, pair.comWorldA, pair.pieceToComB, pair.comWorldB, c.frame );
	MPoseSide( c.side[0], hullA, c.frame.pa );
	MPoseSide( c.side[1], hullB, c.frame.xfB );
	if( !MCheckPosedFinite( c ) )
	{
		return SX_NUMERICAL_FAILURE;
	}

	// SXR-8 status and witness validation (§4.1)
	if( measurement.status == SX_GJK_INDETERMINATE || !MFinite( measurement.distance )
		|| !MFinite3( measurement.witnessA ) || !MFinite3( measurement.witnessB ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	const double rA = c.side[0].radius;
	const double rB = c.side[1].radius;
	const double rSum = rA + rB;
	const double U = measurement.distance + rSum;
	if( !MFinite( U ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	if( measurement.status == SX_GJK_SEPARATED )
	{
		if( !( measurement.distance > 0.0 ) || !( U > 0.0 ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
	}
	else if( measurement.status == SX_GJK_TOUCHING )
	{
		if( !( U >= 0.0 ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
	}
	else if( measurement.status == SX_GJK_OVERLAP )
	{
		if( !( measurement.distance < 0.0 ) || !( U > 0.0 ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
	}
	else
	{
		return SX_INVALID_ARGUMENT;
	}

	if( !MSetupNormalFromA( c, measurement.normal ) )
	{
		return SX_NUMERICAL_FAILURE;
	}

	const double maxPosed = MMax( MMaxPosed( c.side[0] ), MMaxPosed( c.side[1] ) );
	c.distance = measurement.distance;
	c.U = U;
	c.S = MMax( MMax( 1.0, MAbs( U ) ), MMax( rSum, maxPosed ) );
	c.eta = 128.0 * SX_MF_EPS * c.S;
	c.delta = SX_MF_REL_EPSILON * MMax( 0.0, U ) + c.eta;
	const sxVec3d_t dn = MSub( MRotateT( c.frame.wa.basis, c.nW ), c.n );
	const double dnLen = SX_SqrtD( MDot( dn, dn ) );
	const double scale = MMax( c.S, MMaxAbs3( c.frame.b ) );
	c.convErr = 0x1.0p-20 * scale + dnLen * ( 4.0 * c.S ) + 0x1.0p-120;
	if( !MFinite( c.S ) || !MFinite( c.convErr ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	if( measurement.status == SX_GJK_TOUCHING && !( MAbs( measurement.distance ) <= c.eta + c.convErr ) )
	{
		return SX_NUMERICAL_FAILURE;
	}

	c.wA = measurement.witnessA;
	c.wB = measurement.witnessB;
	c.side[0].core = ( rA != 0.0 ) ? MAdd( c.wA, MScale( c.n, rA ) ) : c.wA;
	c.side[1].core = ( rB != 0.0 ) ? MSub( c.wB, MScale( c.n, rB ) ) : c.wB;
	if( !MFinite3( c.side[0].core ) || !MFinite3( c.side[1].core ) )
	{
		return SX_NUMERICAL_FAILURE;
	}

	// Verify witness projection consistency and compute support lower bound along n
	MExtremes( c );
	const double lowerCore = c.side[0].extreme - c.side[1].extreme;
	const double lowerGap = ( lowerCore - rSum ) - c.eta;
	const double wGap = MDot( MSub( c.wA, c.wB ), c.n );
	const double gapAllow = c.delta + c.convErr + 0x1.0p-23 * MAbs( c.distance ) + 0x1.0p-126;
	if( !MFinite( lowerGap ) || !MFinite( wGap ) || !( MAbs( wGap - c.distance ) <= gapAllow ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	const double coreSlack = c.delta + c.convErr + 0x1.0p-20 * c.S;
	if( !( MDot( c.side[0].core, c.n ) >= c.side[0].extreme - coreSlack )
		|| !( MDot( c.side[1].core, c.n ) <= c.side[1].extreme + coreSlack ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	if( !MWitnessOnHull( c, 0U ) || !MWitnessOnHull( c, 1U ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	c.haveWitness = true;

	// Conservative lower-bound early exclusion (§4.1)
	const double lowerAllow = c.convErr + 0x1.0p-23 * MAbs( lowerGap ) + 0x1.0p-126;
	const double conservativeLower = lowerGap - lowerAllow;
	if( measurement.status == SX_GJK_SEPARATED
		&& conservativeLower > ( double )settings.contactBand
		&& ( conservativeLower - closingTravel ) > ( double )settings.restGap )
	{
		c.excluded = true;
		c.path = SX_MANIFOLD_PATH_EXCLUDED;
		c.diag->earlyExcluded++;
		MFinalizeDiag( c, 0U );
		return SX_OK;
	}

	// Face selection (§4.2)
	MSelectWitnessFace( c, 0U );
	MSelectWitnessFace( c, 1U );

	const bool forceEmpty = ( ws.hook == SX_MANIFOLD_HOOK_FORCE_EMPTY_CLIP );
	bool havePatch = false;
	uint32 uniqueCount = 0U;

	if( !forceEmpty && c.side[0].hasFaces && c.side[1].hasFaces )
	{
		// 1. Guarded OBB box fast path (§4.4)
		if( !forceGeneralPath )
		{
			mfBox_t boxA;
			mfBox_t boxB;
			if( MRecognizeBox( c.side[0], boxA ) && MRecognizeBox( c.side[1], boxB ) )
			{
				const uint32 start = c.count;
				if( MBoxFastPath( c, boxA, boxB ) )
				{
					MRecordPeak( c );
					if( c.overflow )
					{
						MFinalizeDiag( c, 0U );
						return SX_CAPACITY;
					}
					if( c.count > start && !c.numeric && MSortAndDedup( c, uniqueCount, true ) && uniqueCount > 0U )
					{
						c.path = SX_MANIFOLD_PATH_BOX_FAST;
						c.diag->boxFastPathUsed++;
						havePatch = true;
					}
					else
					{
						MDiscard( c, start );
						c.diag->boxFastPathRejected++;
					}
				}
				else
				{
					MRecordPeak( c );
					MDiscard( c, start );
					c.diag->boxFastPathRejected++;
				}
			}
		}

		// 2. General boundary-form / edge / lower-dim path (§4.3)
		if( !havePatch )
		{
			const sxStatus_t st = MRunGeneralPatch( c, true, havePatch );
			if( st != SX_OK )
			{
				MFinalizeDiag( c, 0U );
				return st;
			}
			if( havePatch && c.count > 0U )
			{
				if( !MSortAndDedup( c, uniqueCount, true ) )
				{
					MDiscard( c, 0U );
					havePatch = false;
					uniqueCount = 0U;
				}
			}
		}
	}

	// 3. Sole witness fallback (§4.5 item 1): balls, empty/singular/failed clip, or 0 admitted points
	if( uniqueCount == 0U )
	{
		MDiscard( c, 0U );
		const uint32 soleGenBefore = c.generated;
		MSole( c );
		MRecordPeak( c );
		if( c.overflow )
		{
			MFinalizeDiag( c, 0U );
			return SX_CAPACITY;
		}
		if( c.count > 0U && !c.numeric )
		{
			c.refIsB = false;
			c.sole = true;
			c.path = SX_MANIFOLD_PATH_SOLE;
			c.diag->soleFallbackUsed++;
			if( !MSortAndDedup( c, uniqueCount, false ) || uniqueCount == 0U )
			{
				MFinalizeDiag( c, 0U );
				return SX_NUMERICAL_FAILURE;
			}
		}
		else
		{
			if( c.numeric )
			{
				MFinalizeDiag( c, 0U );
				return SX_NUMERICAL_FAILURE;
			}
			// Certify exclusion only when witness is tight and lower bound strictly exceeds admission (§4.1)
			const double etaQual = c.eta + 4.0 * SX_MF_REL_EPSILON * c.S;
			const bool tight = ( c.U - lowerCore ) <= ( SX_MF_REL_EPSILON * MMax( 0.0, c.U ) + etaQual );
			const bool lowerExcludes = ( lowerGap > ( double )settings.contactBand )
									   && ( ( lowerGap - closingTravel ) > ( double )settings.restGap );
			if( measurement.status == SX_GJK_SEPARATED && tight && lowerExcludes && ( c.generated > soleGenBefore ) )
			{
				c.excluded = true;
				c.refIsB = false;
				c.sole = false;
				c.path = SX_MANIFOLD_PATH_EXCLUDED;
				uniqueCount = 0U;
			}
			else
			{
				MFinalizeDiag( c, 0U );
				return SX_NUMERICAL_FAILURE;
			}
		}
	}

	MFinalizeDiag( c, uniqueCount );
	outUniqueCount = uniqueCount;
	return SX_OK;
}

// SXR-15 / §8.2: certified axis entry without witness fallback.
static sxStatus_t MBuildFromAxisCore( const sxManifoldPair_t& pair, const sxHull_t& hullA, const sxHull_t& hullB,
									  const idVec3& worldNormalBtoA, const double closingTravel,
									  const sxSettings_t& settings, sxManifoldWorkspace_t& ws,
									  sxManifold_t& outManifold, sxManifoldDiag_t* outDiag )
{
	mfCtx_t c;
	memset( ( void* )&ws.diag, 0, sizeof( ws.diag ) );
	MContextInit( c, &ws, &ws.diag, settings, closingTravel, pair.pieceA, pair.pieceB );
	MFrameSetup( pair.pieceToComA, pair.comWorldA, pair.pieceToComB, pair.comWorldB, c.frame );
	MPoseSide( c.side[0], hullA, c.frame.pa );
	MPoseSide( c.side[1], hullB, c.frame.xfB );
	if( !MCheckPosedFinite( c ) || !MSetupNormalFromWorld( c, worldNormalBtoA ) )
	{
		if( outDiag != NULL )
		{
			*outDiag = ws.diag;
		}
		return SX_NUMERICAL_FAILURE;
	}

	const double rSum = c.side[0].radius + c.side[1].radius;
	const double maxPosed = MMax( MMaxPosed( c.side[0] ), MMaxPosed( c.side[1] ) );
	c.S = MMax( 1.0, MMax( rSum, maxPosed ) );
	c.eta = 128.0 * SX_MF_EPS * c.S;
	// Binary32 axis input carries up to 2^-20 angular quantization across piece scale
	c.delta = 0x1.0p-20 * c.S + c.eta;
	c.haveWitness = false;

	MExtremes( c );
	MSelectAxisFace( c, 0U );
	MSelectAxisFace( c, 1U );

	const bool forceEmpty = ( ws.hook == SX_MANIFOLD_HOOK_FORCE_EMPTY_CLIP );
	bool havePatch = false;
	if( !forceEmpty )
	{
		if( c.side[0].hasFaces && c.side[1].hasFaces )
		{
			const sxStatus_t st = MRunGeneralPatch( c, false, havePatch );
			if( st != SX_OK )
			{
				MFinalizeDiag( c, 0U );
				if( outDiag != NULL )
				{
					*outDiag = ws.diag;
				}
				return st;
			}
		}
		else if( !c.side[0].hasFaces && !c.side[1].hasFaces )
		{
			// Two balls along certified axis
			c.refIsB = false;
			MEmitCore( c, 0U, c.side[0].v[0], c.side[1].v[0],
					   MFeature( c, SX_FEATURE_SOLE, SX_ABSENT_ID, SX_ABSENT_ID, SX_ABSENT_FACE, SX_ABSENT_FACE ) );
			MRecordPeak( c );
			if( c.overflow )
			{
				MFinalizeDiag( c, 0U );
				if( outDiag != NULL )
				{
					*outDiag = ws.diag;
				}
				return SX_CAPACITY;
			}
			havePatch = ( c.count > 0U && !c.numeric );
		}
		else
		{
			// Ball vs face-bearing hull along certified axis
			const uint32 ballSide = c.side[0].hasFaces ? 1U : 0U;
			const uint32 hullSide = 1U - ballSide;
			const mfSide_t& sb = c.side[ballSide];
			const mfSide_t& sh = c.side[hullSide];
			sxManifoldChartVertex_t cBall;
			MChartPoint( c, sb.v[0], 0U, cBall );
			bool built = false;
			sxVec3d_t pHull = MV( 0.0, 0.0, 0.0 );
			if( sh.certified != 0U && sh.align > 0.0 )
			{
				sxManifoldChartVertex_t* R = ws.chart[0];
				uint32 m = 0U;
				if( MBuildChart( c, hullSide, sh.face, R, m, true ) )
				{
					for( uint32 j = 0; j < m; j++ )
					{
						ws.sideIR[0][j] = ( int8 )MOrient( c, R[j], R[( j + 1U ) % m], cBall );
					}
					if( MInside( ws.sideIR[0], m ) && MLift( c, R, m, ws.sideIR[0], cBall, pHull ) )
					{
						built = true;
					}
				}
			}
			if( !built && sh.extremeCount == 1U )
			{
				pHull = sh.v[sh.extremeIds[0]];
				built = MChartAgree( c, sb.v[0], pHull );
			}
			else if( !built && sh.extremeCount == 2U )
			{
				const int32 e = MFindEdge( *sh.hull, sh.extremeIds[0], sh.extremeIds[1] );
				if( e >= 0 )
				{
					sxManifoldChartVertex_t c0;
					sxManifoldChartVertex_t c1;
					MChartPoint( c, sh.v[sh.hull->edgeVerts[e][0]], sh.hull->edgeVerts[e][0], c0 );
					MChartPoint( c, sh.v[sh.hull->edgeVerts[e][1]], sh.hull->edgeVerts[e][1], c1 );
					if( MOrient( c, c0, c1, cBall ) == 0 && MOnChartSeg( c0, c1, cBall ) )
					{
						pHull = MLerp( c0.p, c1.p, MSegParam( c0, c1, cBall ) );
						built = MChartAgree( c, sb.v[0], pHull );
					}
				}
			}
			if( built )
			{
				const uint32 fA = c.side[0].certified ? c.side[0].face : SX_ABSENT_FACE;
				const uint32 fB = c.side[1].certified ? c.side[1].face : SX_ABSENT_FACE;
				c.refIsB = false;
				MEmitCore( c, ballSide, sb.v[0], pHull,
						   MFeature( c, SX_FEATURE_SOLE, SX_ABSENT_ID, SX_ABSENT_ID, fA, fB ) );
				MRecordPeak( c );
				if( c.overflow )
				{
					MFinalizeDiag( c, 0U );
					if( outDiag != NULL )
					{
						*outDiag = ws.diag;
					}
					return SX_CAPACITY;
				}
				havePatch = ( c.count > 0U && !c.numeric );
			}
		}
	}

	uint32 uniqueCount = 0U;
	if( !havePatch || c.numeric || !MSortAndDedup( c, uniqueCount, true ) )
	{
		c.path = SX_MANIFOLD_PATH_NONE;
		MFinalizeDiag( c, 0U );
		if( outDiag != NULL )
		{
			*outDiag = ws.diag;
		}
		return SX_NUMERICAL_FAILURE;
	}
	if( uniqueCount == 0U )
	{
		if( c.generated == 0U )
		{
			c.path = SX_MANIFOLD_PATH_NONE;
			MFinalizeDiag( c, 0U );
			if( outDiag != NULL )
			{
				*outDiag = ws.diag;
			}
			return SX_NUMERICAL_FAILURE;
		}
		c.path = SX_MANIFOLD_PATH_EXCLUDED;
		MFinalizeDiag( c, 0U );
		sxManifold_t empty;
		memset( ( void* )&empty, 0, sizeof( empty ) );
		outManifold = empty;
		if( outDiag != NULL )
		{
			*outDiag = ws.diag;
		}
		return SX_OK;
	}

	c.path = SX_MANIFOLD_PATH_AXIS;
	MFinalizeDiag( c, uniqueCount );
	uint32 keep[SX_MAX_MANIFOLD_POINTS];
	const uint32 numKeep = MReduceIndices( c.cand, ws.order, uniqueCount, c.n, c.refIsB, keep );
	const sxStatus_t pubSt = MPublishManifold( c.frame, c.cand, keep, numKeep, c.nWorld, c.refIsB, settings, outManifold );
	if( outDiag != NULL )
	{
		*outDiag = ws.diag;
	}
	return pubSt;
}

// §4.4 / §8.1: analytic infinite plane N.x <= h in plane body COM frame, N toward allowed side.
static sxStatus_t MBuildPlaneCore( const sxBodyHandle_t hullBody, const uint32 hullPiece, const sxHull_t& hull,
								   const sxPose_t& hullPieceToCom, const sxPose_t& hullComWorld,
								   const bool hullIsCanonicalA, const sxBodyHandle_t planeBody,
								   const uint32 planePiece, const idVec3& planeLocalNormal,
								   const float planeLocalDist, const sxPose_t& planeComWorld,
								   const double closingTravel, const sxSettings_t& settings,
								   sxManifold_t& outManifold )
{
	if( !SX_HandleValid( hullBody ) || !SX_HandleValid( planeBody ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	const sxBodyHandle_t bodyA = hullIsCanonicalA ? hullBody : planeBody;
	const sxBodyHandle_t bodyB = hullIsCanonicalA ? planeBody : hullBody;
	if( SX_CompareHandles( bodyA, bodyB ) >= 0 )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( hullPiece >= SX_MAX_SHAPE_PIECES || planePiece >= SX_MAX_SHAPE_PIECES )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !MHullOk( hull ) || !MSettingsOk( settings ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !MPoseFinite( hullPieceToCom ) || !MPoseFinite( hullComWorld ) || !MPoseFinite( planeComWorld ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !MFiniteF( planeLocalNormal.x ) || !MFiniteF( planeLocalNormal.y ) || !MFiniteF( planeLocalNormal.z )
		|| !MFiniteF( planeLocalDist ) || !MFinite( closingTravel ) || closingTravel < 0.0 )
	{
		return SX_INVALID_ARGUMENT;
	}

	const sxVec3d_t nLocalRaw = MWiden( planeLocalNormal );
	const double nLocalLen = SX_SqrtD( MDot( nLocalRaw, nLocalRaw ) );
	if( !MFinite( nLocalLen ) || !( nLocalLen > 0.0 ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	const sxVec3d_t nPlane = ( MAbs( nLocalLen - 1.0 ) <= 16.0 * SX_MF_EPS ) ? nLocalRaw : MScale( nLocalRaw, 1.0 / nLocalLen );
	const double hPlane = ( MAbs( nLocalLen - 1.0 ) <= 16.0 * SX_MF_EPS ) ? ( double )planeLocalDist : ( ( double )planeLocalDist / nLocalLen );
	if( !MFinite3( nPlane ) || !MFinite( hPlane ) )
	{
		return SX_NUMERICAL_FAILURE;
	}

	sxPose_t idPose;
	idPose.position.Set( 0.0f, 0.0f, 0.0f );
	idPose.orientation.Set( 0.0f, 0.0f, 0.0f, 1.0f );

	mfCtx_t c;
	MContextInit( c, NULL, NULL, settings, closingTravel,
				  hullIsCanonicalA ? hullPiece : planePiece,
				  hullIsCanonicalA ? planePiece : hullPiece );
	sxManifoldCandidate_t localCand[SX_MAX_HULL_VERTS];
	c.cand = localCand;
	c.candCap = SX_MAX_HULL_VERTS;
	c.limit = SX_MAX_HULL_VERTS;

	if( hullIsCanonicalA )
	{
		MFrameSetup( hullPieceToCom, hullComWorld, idPose, planeComWorld, c.frame );
	}
	else
	{
		MFrameSetup( idPose, planeComWorld, hullPieceToCom, hullComWorld, c.frame );
	}

	const uint32 hullIdx = hullIsCanonicalA ? 0U : 1U;
	MPoseSide( c.side[hullIdx], hull, hullIsCanonicalA ? c.frame.pa : c.frame.xfB );
	for( uint32 i = 0; i < c.side[hullIdx].numVerts; i++ )
	{
		if( !MFinite3( c.side[hullIdx].v[i] ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
	}

	// Plane outward normal (toward allowed side) in world and in canonical A's COM frame
	const sxHullXform_t& xfPlaneW = hullIsCanonicalA ? c.frame.wb : c.frame.wa;
	const sxVec3d_t nPlaneWorld = MRotate( xfPlaneW.basis, nPlane );
	const sxVec3d_t nWorldDir = hullIsCanonicalA ? nPlaneWorld : MScale( nPlaneWorld, -1.0 );
	if( !MFinite3( nWorldDir ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	idVec3 rawW( ( float )nWorldDir.x, ( float )nWorldDir.y, ( float )nWorldDir.z );
	idVec3 normW;
	if( !SX_NormalizeVec3( rawW, normW ) || !MSetupBasisFromWorld( c, normW ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	// nPlaneInA points from plane solid toward the allowed side, in canonical A's COM frame
	const sxVec3d_t nPlaneInA = hullIsCanonicalA ? MRotate( c.frame.Q, nPlane ) : nPlane;
	if( !MFinite3( nPlaneInA ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	// c.n points B -> A in canonical A's COM frame
	c.n = hullIsCanonicalA ? nPlaneInA : MScale( nPlaneInA, -1.0 );
	const double r = c.side[hullIdx].radius;

	if( hull.kind == SX_HULL_BALL )
	{
		const sxVec3d_t center = c.side[hullIdx].v[0];
		const sxVec3d_t pHull = MSub( center, MScale( nPlaneInA, r ) );
		const sxVec3d_t qPlane = hullIsCanonicalA ? MRotateT( c.frame.Q, MSub( pHull, c.frame.b ) ) : pHull;
		const double s = MDot( nPlane, qPlane ) - hPlane;
		if( !MFinite( s ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		const sxVec3d_t pPlane = MSub( pHull, MScale( nPlaneInA, s ) );
		const sxVec3d_t pA = hullIsCanonicalA ? pHull : pPlane;
		const sxVec3d_t pB = hullIsCanonicalA ? pPlane : pHull;
		const uint32 fA = hullIsCanonicalA ? SX_ABSENT_FACE : 0U;
		const uint32 fB = hullIsCanonicalA ? 0U : SX_ABSENT_FACE;
		MEmit( c, pA, pB, MFeature( c, SX_FEATURE_SOLE, SX_ABSENT_ID, SX_ABSENT_ID, fA, fB ) );
	}
	else
	{
		const mfSide_t& sd = c.side[hullIdx];
		const sxVec3d_t wantHullLocal = MRotateT( sd.xf.basis, MScale( nPlaneInA, -1.0 ) );
		const double flatFlip = MFlatFlip( sd, wantHullLocal );
		double faceAlign[SX_MAX_HULL_FACES];
		for( uint32 f = 0; f < hull.numFaces; f++ )
		{
			const sxVec3d_t fn = MV( hull.plane[f][0], hull.plane[f][1], hull.plane[f][2] );
			faceAlign[f] = flatFlip * ( MDot( fn, wantHullLocal ) / SX_SqrtD( MDot( fn, fn ) ) );
		}
		for( uint32 vi = 0; vi < hull.numVerts; vi++ )
		{
			const sxVec3d_t pHull = ( r != 0.0 ) ? MSub( sd.v[vi], MScale( nPlaneInA, r ) ) : sd.v[vi];
			const sxVec3d_t qPlane = hullIsCanonicalA ? MRotateT( c.frame.Q, MSub( pHull, c.frame.b ) ) : pHull;
			const double s = MDot( nPlane, qPlane ) - hPlane;
			if( !MFinite( s ) )
			{
				return SX_NUMERICAL_FAILURE;
			}
			const sxVec3d_t pPlane = MSub( pHull, MScale( nPlaneInA, s ) );
			// Incident hull face most aligned with -N, ties lowest face ID (§4.4)
			uint32 bestFace = SX_ABSENT_FACE;
			double bestAlign = 0.0;
			for( uint32 f = 0; f < hull.numFaces; f++ )
			{
				bool incident = false;
				const uint32 first = hull.faceFirst[f];
				const uint32 cnt = hull.faceCount[f];
				for( uint32 k = 0; k < cnt && !incident; k++ )
				{
					incident = ( hull.faceVerts[first + k] == vi );
				}
				if( !incident )
				{
					continue;
				}
				if( bestFace == SX_ABSENT_FACE || faceAlign[f] > bestAlign )
				{
					bestFace = f;
					bestAlign = faceAlign[f];
				}
			}
			const uint32 fA = hullIsCanonicalA ? bestFace : 0U;
			const uint32 fB = hullIsCanonicalA ? 0U : bestFace;
			const sxVec3d_t pA = hullIsCanonicalA ? pHull : pPlane;
			const sxVec3d_t pB = hullIsCanonicalA ? pPlane : pHull;
			MEmit( c, pA, pB, MVertexKey( c, hullIdx, vi, fA, fB ) );
		}
	}

	if( c.numeric )
	{
		return SX_NUMERICAL_FAILURE;
	}
	if( c.overflow )
	{
		return SX_CAPACITY;
	}
	if( c.count == 0U )
	{
		sxManifold_t empty;
		memset( ( void* )&empty, 0, sizeof( empty ) );
		outManifold = empty;
		return SX_OK;
	}

	sxSortItem_t sortA[SX_MAX_HULL_VERTS];
	sxSortItem_t sortB[SX_MAX_HULL_VERTS];
	uint32 order[SX_MAX_HULL_VERTS];
	for( uint32 i = 0; i < c.count; i++ )
	{
		sortA[i].key = localCand[i].feature;
		sortA[i].source = i;
		sortA[i].reserved = 0U;
	}
	if( SX_RadixSort( sortA, sortB, c.count ) != SX_OK )
	{
		return SX_NUMERICAL_FAILURE;
	}
	for( uint32 i = 0; i < c.count; i++ )
	{
		order[i] = sortA[i].source;
	}
	// Plane is always the actual reference surface
	const bool refIsB = hullIsCanonicalA;
	uint32 keep[SX_MAX_MANIFOLD_POINTS];
	const uint32 numKeep = MReduceIndices( localCand, order, c.count, c.n, refIsB, keep );
	return MPublishManifold( c.frame, localCand, keep, numKeep, c.nWorld, refIsB, settings, outManifold );
}

/*
==============================================================================

	Public entry points (SinkX_manifold.h)

==============================================================================
*/

static sxStatus_t MBuildRun( const sxManifoldPair_t& pair, const sxHull_t& hullA, const sxHull_t& hullB,
							 const sxGjkResult_t& measurement, const double closingTravel,
							 const sxSettings_t& settings, sxManifold_t& outManifold,
							 sxManifoldWorkspace_t& ws, sxManifoldDiag_t* outDiag, const bool forceGeneralPath )
{
	mfCtx_t c;
	uint32 uniqueCount = 0U;
	const sxStatus_t st = MBuildCore( pair, hullA, hullB, measurement, closingTravel, settings, forceGeneralPath, ws, c, uniqueCount );
	if( st != SX_OK )
	{
		if( outDiag != NULL )
		{
			*outDiag = ws.diag;
		}
		return st;
	}
	if( uniqueCount == 0U )
	{
		sxManifold_t empty;
		memset( ( void* )&empty, 0, sizeof( empty ) );
		outManifold = empty;
		if( outDiag != NULL )
		{
			*outDiag = ws.diag;
		}
		return SX_OK;
	}
	uint32 keep[SX_MAX_MANIFOLD_POINTS];
	const uint32 numKeep = MReduceIndices( c.cand, ws.order, uniqueCount, c.n, c.refIsB, keep );
	const sxStatus_t pubSt = MPublishManifold( c.frame, c.cand, keep, numKeep, c.nWorld, c.refIsB, settings, outManifold );
	if( outDiag != NULL )
	{
		*outDiag = ws.diag;
	}
	return pubSt;
}

static sxStatus_t MBuildLocal( const sxManifoldPair_t& pair, const sxHull_t& hullA, const sxHull_t& hullB,
							   const sxGjkResult_t& measurement, const double closingTravel,
							   const sxSettings_t& settings, sxManifold_t& outManifold,
							   sxManifoldDiag_t* outDiag, const bool forceGeneralPath )
{
	sxManifoldWorkspace_t local;
	SX_Manifold_WorkspaceInit( local );
	return MBuildRun( pair, hullA, hullB, measurement, closingTravel, settings, outManifold, local, outDiag, forceGeneralPath );
}

static sxStatus_t MBuildCandidatesRun( const sxManifoldPair_t& pair, const sxHull_t& hullA, const sxHull_t& hullB,
									   const sxGjkResult_t& measurement, const double closingTravel,
									   const sxSettings_t& settings, sxManifoldCandidate_t* outCandidates,
									   const uint32 capacity, uint32& outCount, idVec3& outNormal,
									   bool& outRefIsB, bool& outSole, sxManifoldWorkspace_t& ws,
									   sxManifoldDiag_t* outDiag, const bool forceGeneralPath )
{
	mfCtx_t c;
	uint32 uniqueCount = 0U;
	const sxStatus_t st = MBuildCore( pair, hullA, hullB, measurement, closingTravel, settings, forceGeneralPath, ws, c, uniqueCount );
	if( st != SX_OK )
	{
		if( outDiag != NULL )
		{
			*outDiag = ws.diag;
		}
		return st;
	}
	if( uniqueCount > capacity )
	{
		if( outDiag != NULL )
		{
			*outDiag = ws.diag;
		}
		return SX_CAPACITY;
	}
	for( uint32 i = 0; i < uniqueCount; i++ )
	{
		outCandidates[i] = c.cand[ws.order[i]];
	}
	outCount = uniqueCount;
	outNormal = ( uniqueCount > 0U ) ? c.nWorld : idVec3( 0.0f, 0.0f, 0.0f );
	outRefIsB = ( uniqueCount > 0U ) ? c.refIsB : false;
	outSole = ( uniqueCount > 0U ) ? c.sole : false;
	if( outDiag != NULL )
	{
		*outDiag = ws.diag;
	}
	return SX_OK;
}

static sxStatus_t MBuildCandidatesLocal( const sxManifoldPair_t& pair, const sxHull_t& hullA, const sxHull_t& hullB,
										 const sxGjkResult_t& measurement, const double closingTravel,
										 const sxSettings_t& settings, sxManifoldCandidate_t* outCandidates,
										 const uint32 capacity, uint32& outCount, idVec3& outNormal,
										 bool& outRefIsB, bool& outSole, sxManifoldDiag_t* outDiag,
										 const bool forceGeneralPath )
{
	sxManifoldWorkspace_t local;
	SX_Manifold_WorkspaceInit( local );
	return MBuildCandidatesRun( pair, hullA, hullB, measurement, closingTravel, settings, outCandidates, capacity,
								outCount, outNormal, outRefIsB, outSole, local, outDiag, forceGeneralPath );
}

static sxStatus_t MBuildFromAxisLocal( const sxManifoldPair_t& pair, const sxHull_t& hullA, const sxHull_t& hullB,
									   const idVec3& worldNormalBtoA, const double closingTravel,
									   const sxSettings_t& settings, sxManifold_t& outManifold,
									   sxManifoldDiag_t* outDiag )
{
	sxManifoldWorkspace_t local;
	SX_Manifold_WorkspaceInit( local );
	return MBuildFromAxisCore( pair, hullA, hullB, worldNormalBtoA, closingTravel, settings, local, outManifold, outDiag );
}

} // namespace sxManifold

using namespace sxManifold;

void SX_Manifold_WorkspaceInit( sxManifoldWorkspace_t& ws )
{
	memset( ( void* )&ws.diag, 0, sizeof( ws.diag ) );
	ws.candidateLimit = 0U;
	ws.hook = 0U;
}

uint32 SX_Manifold_PickFace( const double* signedDist, const double* alignment, const uint32 numFaces, const double T, bool& outIsHint )
{
	sxFpScope_t fp;
	outIsHint = false;
	if( signedDist == NULL || alignment == NULL || numFaces == 0U || !MFinite( T ) || T < 0.0 )
	{
		outIsHint = true;
		return SX_ABSENT_FACE;
	}
	return MPickFaceCore( signedDist, alignment, numFaces, T, outIsHint );
}

sxStatus_t SX_Manifold_CanonicalizeOrder( const sxManifoldPair_t& inPair, const sxHull_t& hullA, const sxHull_t& hullB,
										  sxManifoldPair_t& outPair, const sxHull_t*& outHullA, const sxHull_t*& outHullB,
										  bool& outSwapped )
{
	if( !SX_HandleValid( inPair.bodyA ) || !SX_HandleValid( inPair.bodyB ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	const int cmp = SX_CompareHandles( inPair.bodyA, inPair.bodyB );
	if( cmp == 0 )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( inPair.pieceA >= SX_MAX_SHAPE_PIECES || inPair.pieceB >= SX_MAX_SHAPE_PIECES )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !MPoseFinite( inPair.pieceToComA ) || !MPoseFinite( inPair.pieceToComB )
		|| !MPoseFinite( inPair.comWorldA ) || !MPoseFinite( inPair.comWorldB ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	const sxManifoldPair_t src = inPair;
	if( cmp < 0 )
	{
		outPair = src;
		outHullA = &hullA;
		outHullB = &hullB;
		outSwapped = false;
	}
	else
	{
		outPair.bodyA = src.bodyB;
		outPair.bodyB = src.bodyA;
		outPair.pieceA = src.pieceB;
		outPair.pieceB = src.pieceA;
		outPair.pieceToComA = src.pieceToComB;
		outPair.pieceToComB = src.pieceToComA;
		outPair.comWorldA = src.comWorldB;
		outPair.comWorldB = src.comWorldA;
		outHullA = &hullB;
		outHullB = &hullA;
		outSwapped = true;
	}
	return SX_OK;
}

sxStatus_t SX_Manifold_Build( const sxManifoldPair_t& pair, const sxHull_t& hullA, const sxHull_t& hullB,
							  const sxGjkResult_t& measurement, const double closingTravel, const sxSettings_t& settings,
							  sxManifold_t& outManifold, sxManifoldWorkspace_t* workspace,
							  sxManifoldDiag_t* outDiag, const bool forceGeneralPath )
{
	sxFpScope_t fp;
	if( !MPairOk( pair ) || !MHullOk( hullA ) || !MHullOk( hullB ) || !MSettingsOk( settings ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !MFinite( closingTravel ) || closingTravel < 0.0 || measurement.status > SX_GJK_INDETERMINATE )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( workspace == NULL )
	{
		return MBuildLocal( pair, hullA, hullB, measurement, closingTravel, settings, outManifold, outDiag, forceGeneralPath );
	}
	return MBuildRun( pair, hullA, hullB, measurement, closingTravel, settings, outManifold, *workspace, outDiag, forceGeneralPath );
}

sxStatus_t SX_Manifold_BuildRetention( const sxManifoldPair_t& pair, const sxHull_t& hullA, const sxHull_t& hullB,
									   const sxGjkResult_t& measurement, const double closingTravel, const sxSettings_t& settings,
									   sxManifold_t& outManifold, sxManifoldWorkspace_t* workspace,
									   sxManifoldDiag_t* outDiag, const bool forceGeneralPath )
{
	sxFpScope_t fp;
	if( !MPairOk( pair ) || !MHullOk( hullA ) || !MHullOk( hullB ) || !MSettingsOk( settings ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !MFinite( closingTravel ) || closingTravel < 0.0 || measurement.status > SX_GJK_INDETERMINATE )
	{
		return SX_INVALID_ARGUMENT;
	}
	const double keepClosing = MMax( closingTravel, ( double )settings.contactDrop - ( double )settings.restGap );
	if( workspace == NULL )
	{
		return MBuildLocal( pair, hullA, hullB, measurement, keepClosing, settings, outManifold, outDiag, forceGeneralPath );
	}
	return MBuildRun( pair, hullA, hullB, measurement, keepClosing, settings, outManifold, *workspace, outDiag, forceGeneralPath );
}

sxStatus_t SX_Manifold_BuildCandidates( const sxManifoldPair_t& pair, const sxHull_t& hullA, const sxHull_t& hullB,
										const sxGjkResult_t& measurement, const double closingTravel, const sxSettings_t& settings,
										sxManifoldCandidate_t* outCandidates, const uint32 capacity, uint32& outCount,
										idVec3& outNormal, bool& outRefIsB, bool& outSole,
										sxManifoldWorkspace_t* workspace, sxManifoldDiag_t* outDiag,
										const bool forceGeneralPath )
{
	sxFpScope_t fp;
	if( !MPairOk( pair ) || !MHullOk( hullA ) || !MHullOk( hullB ) || !MSettingsOk( settings ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !MFinite( closingTravel ) || closingTravel < 0.0 || measurement.status > SX_GJK_INDETERMINATE )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( capacity > 0U && outCandidates == NULL )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( workspace == NULL )
	{
		return MBuildCandidatesLocal( pair, hullA, hullB, measurement, closingTravel, settings, outCandidates, capacity,
									  outCount, outNormal, outRefIsB, outSole, outDiag, forceGeneralPath );
	}
	return MBuildCandidatesRun( pair, hullA, hullB, measurement, closingTravel, settings, outCandidates, capacity,
								outCount, outNormal, outRefIsB, outSole, *workspace, outDiag, forceGeneralPath );
}

sxStatus_t SX_Manifold_ReduceCandidates( const sxManifoldPair_t& pair, const sxManifoldCandidate_t* candidates, const uint32 count,
										 const idVec3& worldNormalBtoA, const bool refIsB, const sxSettings_t& settings,
										 sxManifold_t& outManifold )
{
	sxFpScope_t fp;
	return MReduceCandidatesCore( pair, candidates, count, worldNormalBtoA, refIsB, settings, outManifold );
}

sxStatus_t SX_Manifold_BuildFromAxis( const sxManifoldPair_t& pair, const sxHull_t& hullA, const sxHull_t& hullB,
									  const idVec3& worldNormalBtoA, const double closingTravel, const sxSettings_t& settings,
									  sxManifold_t& outManifold, sxManifoldWorkspace_t* workspace,
									  sxManifoldDiag_t* outDiag )
{
	sxFpScope_t fp;
	if( !MPairOk( pair ) || !MHullOk( hullA ) || !MHullOk( hullB ) || !MSettingsOk( settings ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !MFinite( closingTravel ) || closingTravel < 0.0 )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !MFiniteF( worldNormalBtoA.x ) || !MFiniteF( worldNormalBtoA.y ) || !MFiniteF( worldNormalBtoA.z ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( workspace == NULL )
	{
		return MBuildFromAxisLocal( pair, hullA, hullB, worldNormalBtoA, closingTravel, settings, outManifold, outDiag );
	}
	return MBuildFromAxisCore( pair, hullA, hullB, worldNormalBtoA, closingTravel, settings, *workspace, outManifold, outDiag );
}

sxStatus_t SX_Manifold_BuildPlane( const sxBodyHandle_t hullBody, const uint32 hullPiece, const sxHull_t& hull,
								   const sxPose_t& hullPieceToCom, const sxPose_t& hullComWorld, const bool hullIsCanonicalA,
								   const sxBodyHandle_t planeBody, const uint32 planePiece, const idVec3& planeLocalNormal,
								   const float planeLocalDist, const sxPose_t& planeComWorld, const double closingTravel,
								   const sxSettings_t& settings, sxManifold_t& outManifold )
{
	sxFpScope_t fp;
	return MBuildPlaneCore( hullBody, hullPiece, hull, hullPieceToCom, hullComWorld, hullIsCanonicalA,
							planeBody, planePiece, planeLocalNormal, planeLocalDist, planeComWorld,
							closingTravel, settings, outManifold );
}
