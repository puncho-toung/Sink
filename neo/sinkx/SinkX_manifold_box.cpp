/*
===========================================================================

SinkX Deterministic Physics Engine
Manifolds: guarded OBB box recognition and fast-path clipping (§4.4).

===========================================================================
*/

#include "SinkX_manifold_local.h"

#include <string.h>

namespace sxManifold
{

/*
==============================================================================

	Guarded OBB box fast path (§4.4)

==============================================================================
*/

// §4.4: exact 8-vertex, 6-quad-face, 12-edge sharp axis-aligned box recognition with full ID maps.
bool MRecognizeBox( const mfSide_t& sd, mfBox_t& out )
{
	const sxHull_t& h = *sd.hull;
	if( h.kind != SX_HULL_SOLID || h.radius != 0.0f || h.numVerts != 8U || h.numFaces != 6U || h.numEdges != 12U )
	{
		return false;
	}
	double minX = h.x[0];
	double maxX = h.x[0];
	double minY = h.y[0];
	double maxY = h.y[0];
	double minZ = h.z[0];
	double maxZ = h.z[0];
	for( uint32 i = 1; i < 8U; i++ )
	{
		const double vx = h.x[i];
		const double vy = h.y[i];
		const double vz = h.z[i];
		if( vx < minX ) { minX = vx; }
		if( vx > maxX ) { maxX = vx; }
		if( vy < minY ) { minY = vy; }
		if( vy > maxY ) { maxY = vy; }
		if( vz < minZ ) { minZ = vz; }
		if( vz > maxZ ) { maxZ = vz; }
	}
	if( !( maxX > minX ) || !( maxY > minY ) || !( maxZ > minZ ) )
	{
		return false;
	}
	bool seen[8];
	uint8 vertMask[8];
	memset( seen, 0, sizeof( seen ) );
	memset( vertMask, 0, sizeof( vertMask ) );
	for( uint32 i = 0; i < 8U; i++ )
	{
		const double vx = h.x[i];
		const double vy = h.y[i];
		const double vz = h.z[i];
		const bool px = ( vx == maxX );
		const bool nx = ( vx == minX );
		const bool py = ( vy == maxY );
		const bool ny = ( vy == minY );
		const bool pz = ( vz == maxZ );
		const bool nz = ( vz == minZ );
		if( !( px || nx ) || !( py || ny ) || !( pz || nz ) )
		{
			return false;
		}
		const uint32 mask = ( px ? 1U : 0U ) | ( py ? 2U : 0U ) | ( pz ? 4U : 0U );
		if( seen[mask] )
		{
			return false;
		}
		seen[mask] = true;
		out.vertId[mask] = ( uint8 )i;
		vertMask[i] = ( uint8 )mask;
	}
	for( int a = 0; a < 3; a++ )
	{
		out.faceId[a][0] = ( uint8 )SX_MF_NONE;
		out.faceId[a][1] = ( uint8 )SX_MF_NONE;
	}
	for( uint32 f = 0; f < 6U; f++ )
	{
		if( h.faceCount[f] != 4U )
		{
			return false;
		}
		const uint32 first = h.faceFirst[f];
		uint32 m[4];
		uint32 allAnd = 7U;
		uint32 allOr = 0U;
		for( uint32 k = 0; k < 4U; k++ )
		{
			const uint32 vid = h.faceVerts[first + k];
			m[k] = vertMask[vid];
			allAnd &= m[k];
			allOr |= m[k];
		}
		for( uint32 k = 0; k < 4U; k++ )
		{
			for( uint32 j = k + 1U; j < 4U; j++ )
			{
				if( m[k] == m[j] )
				{
					return false;
				}
			}
			const uint32 diff = m[k] ^ m[( k + 1U ) & 3U];
			if( diff != 1U && diff != 2U && diff != 4U )
			{
				return false;
			}
		}
		const uint32 fixedBits = ( ~( allAnd ^ allOr ) ) & 7U;
		int axis = -1;
		if( fixedBits == 1U )
		{
			axis = 0;
		}
		else if( fixedBits == 2U )
		{
			axis = 1;
		}
		else if( fixedBits == 4U )
		{
			axis = 2;
		}
		else
		{
			return false;
		}
		const uint32 sg = ( allAnd >> ( uint32 )axis ) & 1U;
		const sxVec3d_t pn = MV( h.plane[f][0], h.plane[f][1], h.plane[f][2] );
		const double pl = SX_SqrtD( MDot( pn, pn ) );
		if( !( pl > 0.0 ) )
		{
			return false;
		}
		const double nComp = ( axis == 0 ) ? pn.x : ( ( axis == 1 ) ? pn.y : pn.z );
		const double signedComp = ( sg != 0U ) ? nComp : -nComp;
		if( !( signedComp > 0.999999 * pl ) )
		{
			return false;
		}
		if( out.faceId[axis][sg] != SX_MF_NONE )
		{
			return false;
		}
		out.faceId[axis][sg] = ( uint8 )f;
	}
	for( int a = 0; a < 3; a++ )
	{
		if( out.faceId[a][0] == SX_MF_NONE || out.faceId[a][1] == SX_MF_NONE )
		{
			return false;
		}
		const uint32 u = ( uint32 )( ( a + 1 ) % 3 );
		const uint32 v = ( uint32 )( ( a + 2 ) % 3 );
		for( uint32 su = 0; su < 2U; su++ )
		{
			for( uint32 sv = 0; sv < 2U; sv++ )
			{
				const uint32 m0 = ( su << u ) | ( sv << v );
				const uint32 m1 = m0 | ( 1U << ( uint32 )a );
				const int32 e = MFindEdge( h, out.vertId[m0], out.vertId[m1] );
				if( e < 0 )
				{
					return false;
				}
				out.edgeId[a][su][sv] = ( uint8 )e;
			}
		}
	}
	const sxVec3d_t localCenter = MV( 0.5 * ( minX + maxX ), 0.5 * ( minY + maxY ), 0.5 * ( minZ + maxZ ) );
	out.halfSize[0] = 0.5 * ( maxX - minX );
	out.halfSize[1] = 0.5 * ( maxY - minY );
	out.halfSize[2] = 0.5 * ( maxZ - minZ );
	if( !( out.halfSize[0] > 0.0 ) || !( out.halfSize[1] > 0.0 ) || !( out.halfSize[2] > 0.0 ) || !MFinite3( localCenter ) )
	{
		return false;
	}
	for( int k = 0; k < 3; k++ )
	{
		out.axis[k] = sd.xf.basis[k];
		if( !MFinite3( out.axis[k] ) || MAbs( MDot( out.axis[k], out.axis[k] ) - 1.0 ) > 1e-5 )
		{
			return false;
		}
	}
	if( MAbs( MDot( out.axis[0], out.axis[1] ) ) > 1e-5
		|| MAbs( MDot( out.axis[1], out.axis[2] ) ) > 1e-5
		|| MAbs( MDot( out.axis[2], out.axis[0] ) ) > 1e-5 )
	{
		return false;
	}
	out.center = MAdd( MRotate( sd.xf.basis, localCenter ), sd.xf.origin );
	return MFinite3( out.center );
}

static uint32 MSharedEdgeVertex( const sxHull_t& h, const uint32 e0, const uint32 e1 )
{
	if( e0 >= h.numEdges || e1 >= h.numEdges || e0 == e1 )
	{
		return SX_MF_NONE;
	}
	const uint32 a0 = h.edgeVerts[e0][0];
	const uint32 a1 = h.edgeVerts[e0][1];
	const uint32 b0 = h.edgeVerts[e1][0];
	const uint32 b1 = h.edgeVerts[e1][1];
	if( a0 == b0 || a0 == b1 )
	{
		return a0;
	}
	if( a1 == b0 || a1 == b1 )
	{
		return a1;
	}
	return SX_MF_NONE;
}

// Adapted donor RB_ClipPolygon: cyclic half-plane clip (normal . p <= dist) with provenance,
// keeping equality once, never truncating the ring silently, rejecting near-degenerate grazing cuts.
static int MBoxClipPolygon( const sxManifoldBoxNode_t* in, const int numIn, sxManifoldBoxNode_t* out,
							const sxVec3d_t& planeNormal, const double planeDist,
							const uint32 refSide, const uint32 refEdge, const double nearTol )
{
	if( numIn < 3 || numIn > ( int )SX_MANIFOLD_BOX_RING )
	{
		return -1;
	}
	double dist[SX_MANIFOLD_BOX_RING];
	for( int i = 0; i < numIn; i++ )
	{
		const double d = MDot( planeNormal, in[i].incidentPoint ) - planeDist;
		if( !MFinite( d ) )
		{
			return -1;
		}
		if( d != 0.0 && MAbs( d ) <= nearTol )
		{
			return -1;
		}
		dist[i] = d;
	}
	int numOut = 0;
	for( int i = 0; i < numIn; i++ )
	{
		const int i1 = ( i + 1 ) % numIn;
		const sxManifoldBoxNode_t& p0 = in[i];
		const sxManifoldBoxNode_t& p1 = in[i1];
		const double d0 = dist[i];
		const double d1 = dist[i1];

		if( d0 <= 0.0 && d1 <= 0.0 )
		{
			if( numOut >= ( int )SX_MANIFOLD_BOX_RING )
			{
				return -1;
			}
			out[numOut++] = p1;
		}
		else if( d0 < 0.0 && d1 > 0.0 )
		{
			const double t = d0 / ( d0 - d1 );
			if( !MFinite( t ) || !( t > 1e-12 && t < 1.0 - 1e-12 ) )
			{
				return -1;
			}
			if( numOut >= ( int )SX_MANIFOLD_BOX_RING )
			{
				return -1;
			}
			sxManifoldBoxNode_t& nd = out[numOut++];
			nd.incidentPoint = MLerp( p0.incidentPoint, p1.incidentPoint, t );
			nd.defSide0 = p1.segSide;
			nd.defEdge0 = p1.segEdge;
			nd.defSide1 = ( uint8 )refSide;
			nd.defEdge1 = ( uint8 )refEdge;
			nd.vertSide = ( uint8 )SX_ABSENT_ID;
			nd.vertId = ( uint8 )SX_ABSENT_ID;
			nd.segSide = p1.segSide;
			nd.segEdge = p1.segEdge;
		}
		else if( d0 > 0.0 && d1 < 0.0 )
		{
			const double t = d0 / ( d0 - d1 );
			if( !MFinite( t ) || !( t > 1e-12 && t < 1.0 - 1e-12 ) )
			{
				return -1;
			}
			if( numOut + 2 > ( int )SX_MANIFOLD_BOX_RING )
			{
				return -1;
			}
			sxManifoldBoxNode_t& nd = out[numOut++];
			nd.incidentPoint = MLerp( p0.incidentPoint, p1.incidentPoint, t );
			nd.defSide0 = p1.segSide;
			nd.defEdge0 = p1.segEdge;
			nd.defSide1 = ( uint8 )refSide;
			nd.defEdge1 = ( uint8 )refEdge;
			nd.vertSide = ( uint8 )SX_ABSENT_ID;
			nd.vertId = ( uint8 )SX_ABSENT_ID;
			nd.segSide = ( uint8 )refSide;
			nd.segEdge = ( uint8 )refEdge;
			out[numOut++] = p1;
		}
		else if( d0 > 0.0 && d1 == 0.0 )
		{
			if( numOut >= ( int )SX_MANIFOLD_BOX_RING )
			{
				return -1;
			}
			sxManifoldBoxNode_t nd = p1;
			nd.segSide = ( uint8 )refSide;
			nd.segEdge = ( uint8 )refEdge;
			out[numOut++] = nd;
		}
		// (d0 == 0.0 && d1 > 0.0) and (d0 > 0.0 && d1 > 0.0) emit nothing
	}
	return numOut;
}

// Adapted donor RB_FaceContact using ws.boxRing[2][16] with exact registered IDs and guards.
static bool MBoxFaceContact( mfCtx_t& c, const mfBox_t& boxA, const mfBox_t& boxB,
							 const uint32 ref, const int refAxis, const int refSign, const sxVec3d_t& nRefToInc )
{
	const uint32 inc = 1U - ref;
	const mfBox_t& boxRef = ( ref == 0U ) ? boxA : boxB;
	const mfBox_t& boxInc = ( ref == 0U ) ? boxB : boxA;
	const sxHull_t& hRef = *c.side[ref].hull;
	const sxHull_t& hInc = *c.side[inc].hull;

	// Donor most-opposed incident axis scan (rigidbody_core.cpp:498-505)
	int incAxis = 0;
	double mostOpposed = -1.0;
	for( int k = 0; k < 3; k++ )
	{
		const double dot = MAbs( MDot( boxInc.axis[k], nRefToInc ) );
		if( dot > mostOpposed )
		{
			mostOpposed = dot;
			incAxis = k;
		}
	}
	const int incSign = ( MDot( boxInc.axis[incAxis], nRefToInc ) > 0.0 ) ? 0 : 1;
	const uint32 refFace = boxRef.faceId[refAxis][refSign];
	const uint32 incFace = boxInc.faceId[incAxis][incSign];
	const uint32 fA = ( ref == 0U ) ? refFace : incFace;
	const uint32 fB = ( ref == 0U ) ? incFace : refFace;

	// Guard: must agree with certified witness-selected face pair and reference side (§4.4)
	if( c.haveWitness )
	{
		if( c.side[0].certified == 0U || c.side[1].certified == 0U || !( c.side[0].align > 0.0 ) || !( c.side[1].align > 0.0 ) )
		{
			return false;
		}
		const uint32 witnessRef = ( c.side[1].align > c.side[0].align ) ? 1U : 0U;
		if( ref != witnessRef || fA != c.side[0].face || fB != c.side[1].face )
		{
			return false;
		}
	}
	const double denom = MDot( nRefToInc, c.n );
	if( !MFinite( denom ) || !( MAbs( denom ) > 0.99 ) )
	{
		return false;
	}

	// Build initial 4-node incident quad in donor order: (+u,+v), (-u,+v), (-u,-v), (+u,-v)
	const int u = ( incAxis + 1 ) % 3;
	const int v = ( incAxis + 2 ) % 3;
	static const uint32 suTab[4] = { 1U, 0U, 0U, 1U };
	static const uint32 svTab[4] = { 1U, 1U, 0U, 0U };
	uint32 incVerts[4];
	double incX[4];
	double incY[4];
	for( uint32 k = 0; k < 4U; k++ )
	{
		const uint32 mask = ( ( uint32 )incSign << ( uint32 )incAxis ) | ( suTab[k] << ( uint32 )u ) | ( svTab[k] << ( uint32 )v );
		incVerts[k] = boxInc.vertId[mask];
		incX[k] = MDot( c.side[inc].v[incVerts[k]], c.t1 );
		incY[k] = MDot( c.side[inc].v[incVerts[k]], c.t2 );
	}
	uint8 incEdgeOut[4];
	for( uint32 k = 0; k < 4U; k++ )
	{
		const int32 e = MFindEdge( hInc, incVerts[k], incVerts[( k + 1U ) & 3U] );
		if( e < 0 )
		{
			return false;
		}
		incEdgeOut[k] = ( uint8 )e;
	}

	sxManifoldBoxNode_t* ring0 = c.ws->boxRing[0];
	sxManifoldBoxNode_t* ring1 = c.ws->boxRing[1];
	for( uint32 k = 0; k < 4U; k++ )
	{
		const uint8 inEdge = incEdgeOut[( k + 3U ) & 3U];
		ring0[k].incidentPoint = c.side[inc].v[incVerts[k]];
		ring0[k].defSide0 = ( uint8 )inc;
		ring0[k].defEdge0 = inEdge;
		ring0[k].defSide1 = ( uint8 )inc;
		ring0[k].defEdge1 = incEdgeOut[k];
		ring0[k].vertSide = ( uint8 )inc;
		ring0[k].vertId = ( uint8 )incVerts[k];
		ring0[k].segSide = ( uint8 )inc;
		ring0[k].segEdge = inEdge;
	}

	// Collect the 4 reference face corners for coincidence & vertex checks
	const int ru = ( refAxis + 1 ) % 3;
	const int rv = ( refAxis + 2 ) % 3;
	uint32 refVerts[4];
	double refX[4];
	double refY[4];
	for( uint32 k = 0; k < 4U; k++ )
	{
		const uint32 mask = ( ( uint32 )refSign << ( uint32 )refAxis ) | ( suTab[k] << ( uint32 )ru ) | ( svTab[k] << ( uint32 )rv );
		refVerts[k] = boxRef.vertId[mask];
		refX[k] = MDot( c.side[ref].v[refVerts[k]], c.t1 );
		refY[k] = MDot( c.side[ref].v[refVerts[k]], c.t2 );
	}

	// Clip against the four reference side planes in donor order (rigidbody_core.cpp:518-524)
	const double nearTol = 1e-11 * c.S;
	int num = 4;
	sxManifoldBoxNode_t* cur = ring0;
	sxManifoldBoxNode_t* nxt = ring1;
	for( int k = 1; k <= 2; k++ )
	{
		const int sAxis = ( refAxis + k ) % 3;
		const int tAxis = 3 - refAxis - sAxis;
		const double centerDist = MDot( boxRef.axis[sAxis], boxRef.center );

		// Side +sAxis
		const uint32 mPos0 = ( ( uint32 )refSign << ( uint32 )refAxis ) | ( 1U << ( uint32 )sAxis );
		const uint32 mPos1 = mPos0 | ( 1U << ( uint32 )tAxis );
		const int32 ePos = MFindEdge( hRef, boxRef.vertId[mPos0], boxRef.vertId[mPos1] );
		if( ePos < 0 )
		{
			return false;
		}
		num = MBoxClipPolygon( cur, num, nxt, boxRef.axis[sAxis], centerDist + boxRef.halfSize[sAxis], ref, ( uint32 )ePos, nearTol );
		if( num < 3 )
		{
			return false;
		}
		sxManifoldBoxNode_t* sw = cur;
		cur = nxt;
		nxt = sw;

		// Side -sAxis
		const uint32 mNeg0 = ( ( uint32 )refSign << ( uint32 )refAxis );
		const uint32 mNeg1 = mNeg0 | ( 1U << ( uint32 )tAxis );
		const int32 eNeg = MFindEdge( hRef, boxRef.vertId[mNeg0], boxRef.vertId[mNeg1] );
		if( eNeg < 0 )
		{
			return false;
		}
		num = MBoxClipPolygon( cur, num, nxt, MScale( boxRef.axis[sAxis], -1.0 ), -centerDist + boxRef.halfSize[sAxis], ref, ( uint32 )eNeg, nearTol );
		if( num < 3 )
		{
			return false;
		}
		sw = cur;
		cur = nxt;
		nxt = sw;
	}

	const double faceDist = MDot( nRefToInc, boxRef.center ) + boxRef.halfSize[refAxis];
	for( int i = 0; i < num; i++ )
	{
		const sxManifoldBoxNode_t& nd = cur[i];
		const sxVec3d_t pInc = nd.incidentPoint;
		if( !MFinite3( pInc ) )
		{
			return false;
		}
		const double nx = MDot( pInc, c.t1 );
		const double ny = MDot( pInc, c.t2 );
		uint32 matchRef = SX_MF_NONE;
		for( uint32 k = 0; k < 4U; k++ )
		{
			if( nx == refX[k] && ny == refY[k] )
			{
				matchRef = refVerts[k];
				break;
			}
		}
		uint32 matchInc = SX_MF_NONE;
		for( uint32 k = 0; k < 4U; k++ )
		{
			if( nx == incX[k] && ny == incY[k] )
			{
				matchInc = incVerts[k];
				break;
			}
		}

		if( nd.vertSide == inc )
		{
			const uint32 vInc = nd.vertId;
			const uint64 keyInc = MVertexKey( c, inc, vInc, fA, fB );
			if( matchRef != SX_MF_NONE )
			{
				const uint64 keyRef = MVertexKey( c, ref, matchRef, fA, fB );
				const sxVec3d_t pRef = c.side[ref].v[matchRef];
				if( !MChartAgree( c, pInc, pRef ) )
				{
					return false;
				}
				if( keyRef < keyInc )
				{
					MEmitCore( c, ref, pRef, pInc, keyRef );
				}
				else
				{
					MEmitCore( c, inc, pInc, pRef, keyInc );
				}
			}
			else
			{
				const double s = MDot( nRefToInc, pInc ) - faceDist;
				const sxVec3d_t pRef = MSub( pInc, MScale( c.n, s / denom ) );
				if( !MChartAgree( c, pInc, pRef ) )
				{
					return false;
				}
				MEmitCore( c, inc, pInc, pRef, keyInc );
			}
		}
		else if( nd.defSide0 == ref && nd.defSide1 == ref )
		{
			const uint32 rVert = MSharedEdgeVertex( hRef, nd.defEdge0, nd.defEdge1 );
			bool onRefFace = false;
			for( uint32 k = 0; k < 4U; k++ )
			{
				onRefFace = onRefFace || ( rVert == refVerts[k] );
			}
			if( !onRefFace )
			{
				return false;
			}
			const sxVec3d_t pRef = c.side[ref].v[rVert];
			if( !MChartAgree( c, pInc, pRef ) )
			{
				return false;
			}
			const uint64 keyRef = MVertexKey( c, ref, rVert, fA, fB );
			if( matchInc != SX_MF_NONE )
			{
				const uint64 keyInc = MVertexKey( c, inc, matchInc, fA, fB );
				if( keyInc < keyRef )
				{
					MEmitCore( c, inc, c.side[inc].v[matchInc], pRef, keyInc );
					continue;
				}
			}
			MEmitCore( c, ref, pRef, pInc, keyRef );
		}
		else if( ( nd.defSide0 == inc && nd.defSide1 == ref ) || ( nd.defSide0 == ref && nd.defSide1 == inc ) )
		{
			const uint32 eInc = ( nd.defSide0 == inc ) ? nd.defEdge0 : nd.defEdge1;
			const uint32 eRef = ( nd.defSide0 == ref ) ? nd.defEdge0 : nd.defEdge1;
			if( matchRef != SX_MF_NONE || matchInc != SX_MF_NONE )
			{
				if( matchRef != SX_MF_NONE && matchInc != SX_MF_NONE )
				{
					const uint64 keyRef = MVertexKey( c, ref, matchRef, fA, fB );
					const uint64 keyInc = MVertexKey( c, inc, matchInc, fA, fB );
					const sxVec3d_t pRef = c.side[ref].v[matchRef];
					const sxVec3d_t pI = c.side[inc].v[matchInc];
					if( !MChartAgree( c, pI, pRef ) )
					{
						return false;
					}
					if( keyRef < keyInc )
					{
						MEmitCore( c, ref, pRef, pI, keyRef );
					}
					else
					{
						MEmitCore( c, inc, pI, pRef, keyInc );
					}
				}
				else if( matchRef != SX_MF_NONE )
				{
					const sxVec3d_t pRef = c.side[ref].v[matchRef];
					if( !MChartAgree( c, pInc, pRef ) )
					{
						return false;
					}
					MEmitCore( c, ref, pRef, pInc, MVertexKey( c, ref, matchRef, fA, fB ) );
				}
				else
				{
					const sxVec3d_t pI = c.side[inc].v[matchInc];
					const double s = MDot( nRefToInc, pI ) - faceDist;
					const sxVec3d_t pRef = MSub( pI, MScale( c.n, s / denom ) );
					if( !MChartAgree( c, pI, pRef ) )
					{
						return false;
					}
					MEmitCore( c, inc, pI, pRef, MVertexKey( c, inc, matchInc, fA, fB ) );
				}
				continue;
			}
			if( eRef >= hRef.numEdges || eInc >= hInc.numEdges )
			{
				return false;
			}
			const sxVec3d_t r0 = c.side[ref].v[hRef.edgeVerts[eRef][0]];
			const sxVec3d_t r1 = c.side[ref].v[hRef.edgeVerts[eRef][1]];
			const sxVec3d_t er = MSub( r1, r0 );
			const double er2 = MDot( er, er );
			if( !( er2 > 0.0 ) )
			{
				return false;
			}
			const double tRef = MDot( MSub( pInc, r0 ), er ) / er2;
			if( !MFinite( tRef ) )
			{
				return false;
			}
			if( MAbs( tRef ) <= 1e-12 )
			{
				if( !MChartAgree( c, pInc, r0 ) )
				{
					return false;
				}
				MEmitCore( c, ref, r0, pInc, MVertexKey( c, ref, hRef.edgeVerts[eRef][0], fA, fB ) );
				continue;
			}
			if( MAbs( tRef - 1.0 ) <= 1e-12 )
			{
				if( !MChartAgree( c, pInc, r1 ) )
				{
					return false;
				}
				MEmitCore( c, ref, r1, pInc, MVertexKey( c, ref, hRef.edgeVerts[eRef][1], fA, fB ) );
				continue;
			}
			if( !( tRef > 1e-12 && tRef < 1.0 - 1e-12 ) )
			{
				return false;
			}
			const sxVec3d_t pRef = MLerp( r0, r1, tRef );
			if( !MChartAgree( c, pInc, pRef ) )
			{
				return false;
			}
			const uint32 eA = ( inc == 0U ) ? eInc : eRef;
			const uint32 eB = ( inc == 0U ) ? eRef : eInc;
			MEmitCore( c, inc, pInc, pRef, MFeature( c, SX_FEATURE_EDGE_EDGE, eA, eB, fA, fB ) );
		}
		else
		{
			return false;
		}
	}
	if( c.numeric )
	{
		return false;
	}
	c.refIsB = ( ref == 1U );
	return true;
}

// Adapted donor RB_EdgeContact with ordered clamping, registered edge IDs and full witness/chart guards.
static bool MBoxEdgeContact( mfCtx_t& c, const mfBox_t& boxA, const mfBox_t& boxB,
							 const int edgeA, const int edgeB, const sxVec3d_t& L )
{
	// L points A toward B (donor convention)
	const int uA = ( edgeA + 1 ) % 3;
	const int vA = ( edgeA + 2 ) % 3;
	const uint32 suA = ( MDot( boxA.axis[uA], L ) > 0.0 ) ? 1U : 0U;
	const uint32 svA = ( MDot( boxA.axis[vA], L ) > 0.0 ) ? 1U : 0U;
	const uint32 regEdgeA = boxA.edgeId[edgeA][suA][svA];

	const int uB = ( edgeB + 1 ) % 3;
	const int vB = ( edgeB + 2 ) % 3;
	const uint32 suB = ( MDot( boxB.axis[uB], L ) > 0.0 ) ? 0U : 1U;
	const uint32 svB = ( MDot( boxB.axis[vB], L ) > 0.0 ) ? 0U : 1U;
	const uint32 regEdgeB = boxB.edgeId[edgeB][suB][svB];

	// Guard: must agree with exposed edge pair on both bodies (§4.4)
	if( c.side[0].extremeCount != 2U || c.side[1].extremeCount != 2U )
	{
		return false;
	}
	const int32 expA = MFindEdge( *c.side[0].hull, c.side[0].extremeIds[0], c.side[0].extremeIds[1] );
	const int32 expB = MFindEdge( *c.side[1].hull, c.side[1].extremeIds[0], c.side[1].extremeIds[1] );
	if( expA != ( int32 )regEdgeA || expB != ( int32 )regEdgeB )
	{
		return false;
	}

	sxVec3d_t pA = boxA.center;
	sxVec3d_t pB = boxB.center;
	for( int k = 0; k < 3; k++ )
	{
		if( k != edgeA )
		{
			pA = MAdd( pA, MScale( boxA.axis[k], ( MDot( boxA.axis[k], L ) > 0.0 ) ? boxA.halfSize[k] : -boxA.halfSize[k] ) );
		}
		if( k != edgeB )
		{
			pB = MAdd( pB, MScale( boxB.axis[k], ( MDot( boxB.axis[k], L ) > 0.0 ) ? -boxB.halfSize[k] : boxB.halfSize[k] ) );
		}
	}

	const sxVec3d_t& dA = boxA.axis[edgeA];
	const sxVec3d_t& dB = boxB.axis[edgeB];
	const double lenA = boxA.halfSize[edgeA];
	const double lenB = boxB.halfSize[edgeB];
	const sxVec3d_t r = MSub( pA, pB );
	const double b = MDot( dA, dB );
	const double c0 = MDot( dA, r );
	const double f = MDot( dB, r );
	const double denom = 1.0 - b * b;
	double s = ( denom > SX_MF_BOX_BIAS ) ? MClampD( ( b * f - c0 ) / denom, -lenA, lenA ) : 0.0;
	const double tB = MClampD( b * s + f, -lenB, lenB );
	s = MClampD( b * tB - c0, -lenA, lenA );

	// Endpoint contact belongs to original-vertex precedence on the general path
	if( !( MAbs( s ) < lenA ) || !( MAbs( tB ) < lenB ) )
	{
		return false;
	}
	const sxVec3d_t onA = MAdd( pA, MScale( dA, s ) );
	const sxVec3d_t onB = MAdd( pB, MScale( dB, tB ) );
	if( !MChartAgree( c, onA, onB ) )
	{
		return false;
	}

	const sxHull_t& hA = *c.side[0].hull;
	const sxHull_t& hB = *c.side[1].hull;
	const sxVec3d_t a0 = c.side[0].v[hA.edgeVerts[regEdgeA][0]];
	const sxVec3d_t a1 = c.side[0].v[hA.edgeVerts[regEdgeA][1]];
	const sxVec3d_t b0 = c.side[1].v[hB.edgeVerts[regEdgeB][0]];
	const sxVec3d_t b1 = c.side[1].v[hB.edgeVerts[regEdgeB][1]];
	if( c.haveWitness )
	{
		if( !( MSegDistSqr( c.side[0].core, a0, a1 ) <= c.side[0].T * c.side[0].T )
			|| !( MSegDistSqr( c.side[1].core, b0, b1 ) <= c.side[1].T * c.side[1].T ) )
		{
			return false;
		}
		if( !( MAbs( MDot( MSub( onA, onB ), c.n ) - c.U ) <= c.side[0].T + c.side[1].T ) )
		{
			return false;
		}
	}
	sxManifoldChartVertex_t ca0;
	sxManifoldChartVertex_t ca1;
	sxManifoldChartVertex_t cb0;
	sxManifoldChartVertex_t cb1;
	MChartPoint( c, a0, hA.edgeVerts[regEdgeA][0], ca0 );
	MChartPoint( c, a1, hA.edgeVerts[regEdgeA][1], ca1 );
	MChartPoint( c, b0, hB.edgeVerts[regEdgeB][0], cb0 );
	MChartPoint( c, b1, hB.edgeVerts[regEdgeB][1], cb1 );
	if( MOrient( c, cb0, cb1, ca0 ) * MOrient( c, cb0, cb1, ca1 ) >= 0 )
	{
		return false;
	}
	if( MOrient( c, ca0, ca1, cb0 ) * MOrient( c, ca0, ca1, cb1 ) >= 0 )
	{
		return false;
	}

	const uint32 fA = c.side[0].certified ? c.side[0].face : SX_ABSENT_FACE;
	const uint32 fB = c.side[1].certified ? c.side[1].face : SX_ABSENT_FACE;
	c.edgeA = ( int32 )regEdgeA;
	c.edgeB = ( int32 )regEdgeB;
	c.refIsB = false;
	MEmitCore( c, 0U, onA, onB, MFeature( c, SX_FEATURE_EDGE_EDGE, regEdgeA, regEdgeB, fA, fB ) );
	return !c.numeric;
}

// Adapted donor RB_CollideBoxes with SAT screening margin and strict witness/axis guards (§4.4).
bool MBoxFastPath( mfCtx_t& c, const mfBox_t& boxA, const mfBox_t& boxB )
{
	const double band = ( double )c.settings->contactBand;
	const double rest = ( double )c.settings->restGap;
	const double margin = MMax( MMax( 2.0 * band, band + c.closing ), MMax( band, rest + c.closing ) );
	const sxVec3d_t d = MSub( boxB.center, boxA.center );

	double absC[3][3];
	for( int i = 0; i < 3; i++ )
	{
		for( int j = 0; j < 3; j++ )
		{
			absC[i][j] = MAbs( MDot( boxA.axis[i], boxB.axis[j] ) ) + SX_MF_BOX_BIAS;
		}
	}

	int faceA = 0;
	double sepA = -1e300;
	for( int i = 0; i < 3; i++ )
	{
		const double projB = ( ( boxB.halfSize[0] * absC[i][0] ) + ( boxB.halfSize[1] * absC[i][1] ) ) + ( boxB.halfSize[2] * absC[i][2] );
		const double s = MAbs( MDot( d, boxA.axis[i] ) ) - boxA.halfSize[i] - projB;
		if( !MFinite( s ) || s > margin )
		{
			return false;
		}
		if( s > sepA )
		{
			sepA = s;
			faceA = i;
		}
	}

	int faceB = 0;
	double sepB = -1e300;
	for( int j = 0; j < 3; j++ )
	{
		const double projA = ( ( boxA.halfSize[0] * absC[0][j] ) + ( boxA.halfSize[1] * absC[1][j] ) ) + ( boxA.halfSize[2] * absC[2][j] );
		const double s = MAbs( MDot( d, boxB.axis[j] ) ) - boxB.halfSize[j] - projA;
		if( !MFinite( s ) || s > margin )
		{
			return false;
		}
		if( s > sepB )
		{
			sepB = s;
			faceB = j;
		}
	}

	int edgeA = -1;
	int edgeB = -1;
	double sepE = -1e300;
	sxVec3d_t edgeAxis = MV( 0.0, 0.0, 0.0 );
	for( int i = 0; i < 3; i++ )
	{
		for( int j = 0; j < 3; j++ )
		{
			sxVec3d_t L = MCross( boxA.axis[i], boxB.axis[j] );
			const double len = SX_SqrtD( MDot( L, L ) );
			if( !( len >= SX_MF_BOX_PARALLEL ) )
			{
				continue;
			}
			L = MScale( L, 1.0 / len );
			const double rA = ( ( boxA.halfSize[0] * MAbs( MDot( boxA.axis[0], L ) ) )
								+ ( boxA.halfSize[1] * MAbs( MDot( boxA.axis[1], L ) ) ) )
							  + ( boxA.halfSize[2] * MAbs( MDot( boxA.axis[2], L ) ) );
			const double rB = ( ( boxB.halfSize[0] * MAbs( MDot( boxB.axis[0], L ) ) )
								+ ( boxB.halfSize[1] * MAbs( MDot( boxB.axis[1], L ) ) ) )
							  + ( boxB.halfSize[2] * MAbs( MDot( boxB.axis[2], L ) ) );
			const double s = MAbs( MDot( d, L ) ) - rA - rB;
			if( !MFinite( s ) || s > margin )
			{
				return false;
			}
			if( s > sepE )
			{
				sepE = s;
				edgeA = i;
				edgeB = j;
				edgeAxis = L;
			}
		}
	}

	// Select winning feature and map donor A->B normal to SinkX B->A normal
	if( edgeA != -1 && sepE > MMax( sepA, sepB ) + SX_MF_BOX_FEATURE )
	{
		sxVec3d_t L = edgeAxis;
		if( MDot( L, d ) < 0.0 )
		{
			L = MScale( L, -1.0 );
		}
		const sxVec3d_t axisBtoA = MScale( L, -1.0 );
		const sxVec3d_t diff = MSub( axisBtoA, c.n );
		if( !( SX_SqrtD( MDot( diff, diff ) ) <= SX_MF_AXIS_AGREE ) )
		{
			return false;
		}
		return MBoxEdgeContact( c, boxA, boxB, edgeA, edgeB, L );
	}
	if( sepB > sepA + SX_MF_BOX_FEATURE )
	{
		// Reference B, incident A: nRefToInc points B -> A
		const bool flip = MDot( MSub( boxA.center, boxB.center ), boxB.axis[faceB] ) < 0.0;
		const int refSign = flip ? 0 : 1;
		const sxVec3d_t nRefToInc = flip ? MScale( boxB.axis[faceB], -1.0 ) : boxB.axis[faceB];
		const sxVec3d_t diff = MSub( nRefToInc, c.n );
		if( !( SX_SqrtD( MDot( diff, diff ) ) <= SX_MF_AXIS_AGREE ) )
		{
			return false;
		}
		return MBoxFaceContact( c, boxA, boxB, 1U, faceB, refSign, nRefToInc );
	}
	// Reference A, incident B: nRefToInc points A -> B, so B -> A is -nRefToInc
	const bool flip = MDot( d, boxA.axis[faceA] ) < 0.0;
	const int refSign = flip ? 0 : 1;
	const sxVec3d_t nRefToInc = flip ? MScale( boxA.axis[faceA], -1.0 ) : boxA.axis[faceA];
	const sxVec3d_t axisBtoA = MScale( nRefToInc, -1.0 );
	const sxVec3d_t diff = MSub( axisBtoA, c.n );
	if( !( SX_SqrtD( MDot( diff, diff ) ) <= SX_MF_AXIS_AGREE ) )
	{
		return false;
	}
	return MBoxFaceContact( c, boxA, boxB, 0U, faceA, refSign, nRefToInc );
}

} // namespace sxManifold
