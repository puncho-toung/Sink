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

#include "SinkX_manifold.h"

#include <string.h>

static const double SX_MF_EPS = 0x1.0p-52;
static const double SX_MF_REL_EPSILON = 1e-10;
static const double SX_MF_CCW_ERR = ( 3.0 + 16.0 * 0x1.0p-53 ) * 0x1.0p-53;
static const double SX_MF_TINY = 0x1.0p-900;
static const double SX_MF_DEPTH_PREFERENCE = 0.01;
static const double SX_MF_AXIS_AGREE = 4e-7;
static const double SX_MF_NORMAL_ALLOWANCE = 1e-6;
static const double SX_MF_PARALLEL_REL = 1e-12;
static const double SX_MF_BOX_BIAS = 1e-6;
static const double SX_MF_BOX_PARALLEL = 1e-3;
static const double SX_MF_BOX_FEATURE = 0.1;
static const uint32 SX_MF_NONE = 0xFFU;
static const uint32 SX_MF_W = SX_MANIFOLD_EXACT_WORDS;

/*
==============================================================================

	Scalar and vector helpers (binary64, fixed X,Y,Z sum order)

==============================================================================
*/

static inline double MAbs( const double v )
{
	return ( v < 0.0 ) ? -v : v;
}

static inline double MMax( const double a, const double b )
{
	return ( a > b ) ? a : b;
}

static inline bool MFinite( const double v )
{
	uint64 bits;
	memcpy( &bits, &v, sizeof( bits ) );
	return ( bits & 0x7FF0000000000000ULL ) != 0x7FF0000000000000ULL;
}

static inline bool MFiniteF( const float v )
{
	uint32 bits;
	memcpy( &bits, &v, sizeof( bits ) );
	return ( bits & 0x7F800000U ) != 0x7F800000U;
}

static inline double MCanonD( const double v )
{
	uint64 bits;
	memcpy( &bits, &v, sizeof( bits ) );
	if( ( bits << 1 ) == 0ULL )
	{
		bits = 0ULL;
	}
	double out;
	memcpy( &out, &bits, sizeof( out ) );
	return out;
}

static inline float MCanonF( const float v, bool& ok )
{
	bool fine = true;
	const uint32 bits = SX_CanonicalFloatBits( v, fine );
	if( !fine )
	{
		ok = false;
	}
	float out;
	memcpy( &out, &bits, sizeof( out ) );
	return out;
}

static inline sxVec3d_t MV( const double x, const double y, const double z )
{
	sxVec3d_t v;
	v.x = x;
	v.y = y;
	v.z = z;
	return v;
}

static inline sxVec3d_t MWiden( const idVec3& v )
{
	return MV( v.x, v.y, v.z );
}

static inline sxVec3d_t MAdd( const sxVec3d_t& a, const sxVec3d_t& b )
{
	return MV( a.x + b.x, a.y + b.y, a.z + b.z );
}

static inline sxVec3d_t MSub( const sxVec3d_t& a, const sxVec3d_t& b )
{
	return MV( a.x - b.x, a.y - b.y, a.z - b.z );
}

static inline sxVec3d_t MScale( const sxVec3d_t& a, const double s )
{
	return MV( a.x * s, a.y * s, a.z * s );
}

static inline double MDot( const sxVec3d_t& a, const sxVec3d_t& b )
{
	return ( ( a.x * b.x ) + ( a.y * b.y ) ) + ( a.z * b.z );
}

static inline sxVec3d_t MCross( const sxVec3d_t& a, const sxVec3d_t& b )
{
	return MV( a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x );
}

static inline double MMaxAbs3( const sxVec3d_t& a )
{
	return MMax( MAbs( a.x ), MMax( MAbs( a.y ), MAbs( a.z ) ) );
}

static inline bool MFinite3( const sxVec3d_t& a )
{
	return MFinite( a.x ) && MFinite( a.y ) && MFinite( a.z );
}

static inline sxVec3d_t MLerp( const sxVec3d_t& a, const sxVec3d_t& b, const double t )
{
	return MV( a.x + ( ( b.x - a.x ) * t ), a.y + ( ( b.y - a.y ) * t ), a.z + ( ( b.z - a.z ) * t ) );
}

// R v with R given by its three basis images (identical to the GJK composition).
static inline sxVec3d_t MRotate( const sxVec3d_t r[3], const sxVec3d_t& v )
{
	return MV( ( ( r[0].x * v.x ) + ( r[1].x * v.y ) ) + ( r[2].x * v.z ),
			   ( ( r[0].y * v.x ) + ( r[1].y * v.y ) ) + ( r[2].y * v.z ),
			   ( ( r[0].z * v.x ) + ( r[1].z * v.y ) ) + ( r[2].z * v.z ) );
}

// R^T v.
static inline sxVec3d_t MRotateT( const sxVec3d_t r[3], const sxVec3d_t& v )
{
	return MV( ( ( r[0].x * v.x ) + ( r[0].y * v.y ) ) + ( r[0].z * v.z ),
			   ( ( r[1].x * v.x ) + ( r[1].y * v.y ) ) + ( r[1].z * v.z ),
			   ( ( r[2].x * v.x ) + ( r[2].y * v.y ) ) + ( r[2].z * v.z ) );
}

static inline bool MPoseFinite( const sxPose_t& p )
{
	return MFiniteF( p.position.x ) && MFiniteF( p.position.y ) && MFiniteF( p.position.z )
		   && MFiniteF( p.orientation.x ) && MFiniteF( p.orientation.y ) && MFiniteF( p.orientation.z )
		   && MFiniteF( p.orientation.w );
}

/*
==============================================================================

	Portable exact integer arithmetic (132 words, base 2^32, signed magnitude)

	A finite binary64 value scaled by 2^1074 is an integer below 2^2098, so a
	coordinate difference fits 66 words, a product 132 words, and an orientation
	determinant or the sum of two determinant magnitudes fits 4,224 bits.

==============================================================================
*/

static void MBigZero( uint32* a )
{
	memset( a, 0, SX_MF_W * sizeof( uint32 ) );
}

static bool MBigIsZero( const uint32* a )
{
	for( uint32 i = 0; i < SX_MF_W; i++ )
	{
		if( a[i] != 0U )
		{
			return false;
		}
	}
	return true;
}

static int MBigCmp( const uint32* a, const uint32* b )
{
	for( uint32 i = SX_MF_W; i > 0U; i-- )
	{
		if( a[i - 1U] != b[i - 1U] )
		{
			return ( a[i - 1U] < b[i - 1U] ) ? -1 : 1;
		}
	}
	return 0;
}

// out = a + b (elementwise, aliasing allowed).
static void MBigAddMag( uint32* out, const uint32* a, const uint32* b )
{
	uint64 carry = 0ULL;
	for( uint32 i = 0; i < SX_MF_W; i++ )
	{
		const uint64 t = ( uint64 )a[i] + ( uint64 )b[i] + carry;
		out[i] = ( uint32 )t;
		carry = t >> 32;
	}
}

// out = a - b with a >= b (elementwise, aliasing allowed).
static void MBigSubMag( uint32* out, const uint32* a, const uint32* b )
{
	uint64 borrow = 0ULL;
	for( uint32 i = 0; i < SX_MF_W; i++ )
	{
		const uint64 sub = ( uint64 )b[i] + borrow;
		const uint64 ai = ( uint64 )a[i];
		if( ai >= sub )
		{
			out[i] = ( uint32 )( ai - sub );
			borrow = 0ULL;
		}
		else
		{
			out[i] = ( uint32 )( ( ai + 0x100000000ULL ) - sub );
			borrow = 1ULL;
		}
	}
}

// Signed a + b (or a - b when subtract), signed magnitude; out may alias a or b.
static void MBigSigned( uint32* out, bool& outNeg, const uint32* a, const bool aNeg, const uint32* b, const bool bNegIn, const bool subtract )
{
	const bool bNeg = subtract ? !bNegIn : bNegIn;
	if( aNeg == bNeg )
	{
		MBigAddMag( out, a, b );
		outNeg = aNeg;
	}
	else if( MBigCmp( a, b ) >= 0 )
	{
		MBigSubMag( out, a, b );
		outNeg = aNeg;
	}
	else
	{
		MBigSubMag( out, b, a );
		outNeg = bNeg;
	}
	if( MBigIsZero( out ) )
	{
		outNeg = false;
	}
}

// out = a * b; out must not alias a or b; the product must fit 132 words.
static void MBigMul( uint32* out, const uint32* a, const uint32* b )
{
	MBigZero( out );
	uint32 la = 0;
	uint32 lb = 0;
	uint32 blo = SX_MF_W;
	for( uint32 i = 0; i < SX_MF_W; i++ )
	{
		if( a[i] != 0U )
		{
			la = i + 1U;
		}
		if( b[i] != 0U )
		{
			lb = i + 1U;
			if( blo == SX_MF_W )
			{
				blo = i;
			}
		}
	}
	if( la == 0U || lb == 0U || la + lb > SX_MF_W )
	{
		return;
	}
	for( uint32 i = 0; i < la; i++ )
	{
		if( a[i] == 0U )
		{
			continue;
		}
		uint64 carry = 0ULL;
		for( uint32 j = blo; j < lb; j++ )
		{
			const uint64 t = ( uint64 )a[i] * ( uint64 )b[j] + ( uint64 )out[i + j] + carry;
			out[i + j] = ( uint32 )t;
			carry = t >> 32;
		}
		uint32 p = i + lb;
		while( carry != 0ULL && p < SX_MF_W )
		{
			const uint64 t = ( uint64 )out[p] + carry;
			out[p] = ( uint32 )t;
			carry = t >> 32;
			p++;
		}
	}
}

static uint32 MBigBitLen( const uint32* a )
{
	for( uint32 i = SX_MF_W; i > 0U; i-- )
	{
		const uint32 w = a[i - 1U];
		if( w != 0U )
		{
			uint32 bits = 0;
			uint32 t = w;
			while( t != 0U )
			{
				bits++;
				t >>= 1;
			}
			return 32U * ( i - 1U ) + bits;
		}
	}
	return 0U;
}

// a <<= k in place (bits shifted beyond the buffer are discarded).
static void MBigShl( uint32* a, const uint32 k )
{
	if( k == 0U )
	{
		return;
	}
	const uint32 ws = k >> 5;
	const uint32 bs = k & 31U;
	for( uint32 i = SX_MF_W; i > 0U; i-- )
	{
		const uint32 dst = i - 1U;
		uint32 v = 0U;
		if( dst >= ws )
		{
			const uint32 src = dst - ws;
			v = ( bs != 0U ) ? ( a[src] << bs ) : a[src];
			if( bs != 0U && src > 0U )
			{
				v |= a[src - 1U] >> ( 32U - bs );
			}
		}
		a[dst] = v;
	}
}

// Exact integer image of a binary64 value scaled by 2^1074.
static void MBigFromDouble( uint32* a, const double d, bool& neg )
{
	MBigZero( a );
	uint64 bits;
	memcpy( &bits, &d, sizeof( bits ) );
	neg = ( bits >> 63 ) != 0ULL;
	const uint32 e = ( uint32 )( ( bits >> 52 ) & 0x7FFULL );
	uint64 m = bits & 0xFFFFFFFFFFFFFULL;
	if( e == 0U )
	{
		neg = false;
		return;
	}
	m |= 1ULL << 52;
	const uint32 shift = e - 1U;
	const uint32 w = shift >> 5;
	const uint32 b = shift & 31U;
	const uint64 lowPart = ( m & 0xFFFFFFFFULL ) << b;
	const uint64 highPart = ( m >> 32 ) << b;
	const uint64 t = highPart + ( lowPart >> 32 );
	if( w < SX_MF_W )
	{
		a[w] = ( uint32 )lowPart;
	}
	if( w + 1U < SX_MF_W )
	{
		a[w + 1U] = ( uint32 )t;
	}
	if( w + 2U < SX_MF_W )
	{
		a[w + 2U] = ( uint32 )( t >> 32 );
	}
}

// Exact sign of (bx-ax)(py-ay) - (by-ay)(px-ax); the determinant is left in exact[outBuf].
static int MExactOrient( sxManifoldWorkspace_t& ws, const double ax, const double ay, const double bx, const double by,
						 const double px, const double py, const uint32 outBuf, bool& outNeg )
{
	bool n0 = false;
	bool n1 = false;
	bool nA = false;
	bool nB = false;
	bool nC = false;
	bool nD = false;
	MBigFromDouble( ws.exact[0], bx, n0 );
	MBigFromDouble( ws.exact[1], ax, n1 );
	MBigSigned( ws.exact[2], nA, ws.exact[0], n0, ws.exact[1], n1, true );
	MBigFromDouble( ws.exact[0], py, n0 );
	MBigFromDouble( ws.exact[1], ay, n1 );
	MBigSigned( ws.exact[3], nB, ws.exact[0], n0, ws.exact[1], n1, true );
	MBigFromDouble( ws.exact[0], by, n0 );
	MBigFromDouble( ws.exact[1], ay, n1 );
	MBigSigned( ws.exact[4], nC, ws.exact[0], n0, ws.exact[1], n1, true );
	MBigFromDouble( ws.exact[0], px, n0 );
	MBigFromDouble( ws.exact[1], ax, n1 );
	MBigSigned( ws.exact[5], nD, ws.exact[0], n0, ws.exact[1], n1, true );
	MBigMul( ws.exact[6], ws.exact[2], ws.exact[3] );
	MBigMul( ws.exact[7], ws.exact[4], ws.exact[5] );
	const bool n6 = ( nA != nB ) && !MBigIsZero( ws.exact[6] );
	const bool n7 = ( nC != nD ) && !MBigIsZero( ws.exact[7] );
	MBigSigned( ws.exact[outBuf], outNeg, ws.exact[6], n6, ws.exact[7], n7, true );
	if( MBigIsZero( ws.exact[outBuf] ) )
	{
		return 0;
	}
	return outNeg ? -1 : 1;
}

/*
==============================================================================

	Frames, sides and the per-call context

==============================================================================
*/

struct mfFrame_t
{
	sxHullXform_t	pa;			// piece A -> A COM
	sxHullXform_t	pb;			// piece B -> B COM
	sxHullXform_t	wa;			// A COM -> world
	sxHullXform_t	wb;			// B COM -> world
	sxVec3d_t		b;			// R_A^T ( D(X_B) - D(X_A) )
	sxVec3d_t		Q[3];		// R_A^T R_B as basis images
	sxHullXform_t	xfB;		// piece B -> A COM
};

struct mfSide_t
{
	const sxHull_t*	hull;
	sxHullXform_t	xf;
	sxVec3d_t		v[SX_MAX_HULL_VERTS];
	uint32			numVerts;
	double			radius;
	double			T;
	uint32			face;
	uint32			certified;
	double			align;
	double			extreme;
	uint32			extremeCount;
	uint32			extremeIds[2];
	sxVec3d_t		core;
	bool			hasFaces;
};

struct mfCtx_t
{
	sxManifoldWorkspace_t*	ws;
	sxManifoldDiag_t*		diag;
	const sxSettings_t*		settings;
	double					closing;
	uint32					pieceA;
	uint32					pieceB;
	mfFrame_t				frame;
	mfSide_t				side[2];
	sxVec3d_t				n;			// unit direction B toward A in A's frame
	idVec3					nWorld;		// published world normal
	sxVec3d_t				nW;			// widened published normal
	sxVec3d_t				t1;			// chart tangents in A's frame
	sxVec3d_t				t2;
	double					U;
	double					S;
	double					eta;
	double					delta;
	double					convErr;
	double					distance;
	bool					haveWitness;
	sxVec3d_t				wA;
	sxVec3d_t				wB;
	sxManifoldCandidate_t*	cand;
	uint32					candCap;
	uint32					limit;
	uint32					count;
	uint32					generated;
	bool					overflow;
	bool					numeric;
	bool					refIsB;
	bool					sole;
	bool					excluded;
	uint32					path;
	int32					edgeA;
	int32					edgeB;
};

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
static uint64 MFeature( const mfCtx_t& c, const uint32 kind, const uint32 idA, const uint32 idB, const uint32 faceA, const uint32 faceB )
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

static uint64 MVertexKey( const mfCtx_t& c, const uint32 s, const uint32 vid, const uint32 faceA, const uint32 faceB )
{
	if( s == 0U )
	{
		return MFeature( c, SX_FEATURE_VERTEX_A, vid, SX_ABSENT_ID, faceA, faceB );
	}
	return MFeature( c, SX_FEATURE_VERTEX_B, SX_ABSENT_ID, vid, faceA, faceB );
}

static inline bool MAdmit( const float g, const double closing, const sxSettings_t& s )
{
	return ( g <= s.contactBand ) || ( ( double )g - closing <= ( double )s.restGap );
}

// §4.1: narrow both anchors to their body COM frames and reconstruct g = RN32( nWorld . R_A ( localA - b - Q localB ) ).
static bool MGap( const mfFrame_t& f, const sxVec3d_t& nW, const sxVec3d_t& pA, const sxVec3d_t& pB, idVec3& lA, idVec3& lB, float& g )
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
static void MEmit( mfCtx_t& c, const sxVec3d_t& pA, const sxVec3d_t& pB, const uint64 feature )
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
static void MEmitCore( mfCtx_t& c, const uint32 sFirst, const sxVec3d_t& pFirst, const sxVec3d_t& pOther, const uint64 feature )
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

/*
==============================================================================

	Chart predicates

==============================================================================
*/

static inline double MDet( const sxManifoldChartVertex_t& a, const sxManifoldChartVertex_t& b, const sxManifoldChartVertex_t& p )
{
	return ( ( b.x - a.x ) * ( p.y - a.y ) ) - ( ( b.y - a.y ) * ( p.x - a.x ) );
}

// Binary64 filter: true when the sign of det is certain under the outward error bound.
static bool MOrientFilter( const sxManifoldChartVertex_t& a, const sxManifoldChartVertex_t& b, const sxManifoldChartVertex_t& p, double& det )
{
	const double l = ( b.x - a.x ) * ( p.y - a.y );
	const double r = ( b.y - a.y ) * ( p.x - a.x );
	det = l - r;
	const double sum = MAbs( l ) + MAbs( r );
	if( !MFinite( det ) || !MFinite( sum ) || !( sum >= SX_MF_TINY ) )
	{
		return false;
	}
	const double bound = SX_MF_CCW_ERR * sum;
	return ( det > bound ) || ( -det > bound );
}

// Sign of orient(a,b,p) on the exact dyadic chart coordinates.
static int MOrient( mfCtx_t& c, const sxManifoldChartVertex_t& a, const sxManifoldChartVertex_t& b, const sxManifoldChartVertex_t& p )
{
	c.diag->sideTests++;
	double det = 0.0;
	if( MOrientFilter( a, b, p, det ) )
	{
		return ( det > 0.0 ) ? 1 : -1;
	}
	c.diag->exactPredicateFallbacks++;
	bool neg = false;
	return MExactOrient( *c.ws, a.x, a.y, b.x, b.y, p.x, p.y, 8U, neg );
}

// Crossing fraction d0 / ( d0 - d1 ) of p0->p1 on the line ab; endpoints are strictly opposite.
// An ambiguous ratio is divided exactly and rounded once to nearest-even.
static double MFraction( mfCtx_t& c, const sxManifoldChartVertex_t& a, const sxManifoldChartVertex_t& b,
						 const sxManifoldChartVertex_t& p0, const sxManifoldChartVertex_t& p1 )
{
	double d0 = 0.0;
	double d1 = 0.0;
	const bool ok0 = MOrientFilter( a, b, p0, d0 );
	const bool ok1 = MOrientFilter( a, b, p1, d1 );
	if( ok0 && ok1 )
	{
		const double t = d0 / ( d0 - d1 );
		return ( t < 0.0 ) ? 0.0 : ( ( t > 1.0 ) ? 1.0 : t );
	}
	c.diag->exactQuotients++;
	sxManifoldWorkspace_t& ws = *c.ws;
	bool n0 = false;
	bool n1 = false;
	MExactOrient( ws, a.x, a.y, b.x, b.y, p0.x, p0.y, 10U, n0 );
	MExactOrient( ws, a.x, a.y, b.x, b.y, p1.x, p1.y, 11U, n1 );
	uint32* den = ws.exact[8];
	uint32* rem = ws.exact[9];
	MBigAddMag( den, ws.exact[10], ws.exact[11] );
	memcpy( rem, ws.exact[10], SX_MF_W * sizeof( uint32 ) );
	if( MBigIsZero( rem ) || MBigIsZero( den ) )
	{
		return 0.0;
	}
	const uint32 lenDen = MBigBitLen( den );
	const uint32 lenRem = MBigBitLen( rem );
	if( lenRem > lenDen )
	{
		return 1.0;
	}
	const uint32 k = lenDen - lenRem;
	MBigShl( rem, k );
	int32 e = -( int32 )k;
	if( MBigCmp( rem, den ) < 0 )
	{
		MBigShl( rem, 1U );
		e--;
	}
	uint64 m = 0ULL;
	for( uint32 i = 0; i < 54U; i++ )
	{
		m <<= 1;
		if( MBigCmp( rem, den ) >= 0 )
		{
			MBigSubMag( rem, rem, den );
			m |= 1ULL;
		}
		MBigShl( rem, 1U );
	}
	const uint64 roundBit = m & 1ULL;
	m >>= 1;
	const bool sticky = !MBigIsZero( rem );
	if( roundBit != 0ULL && ( sticky || ( m & 1ULL ) != 0ULL ) )
	{
		m++;
	}
	if( m == ( 1ULL << 53 ) )
	{
		m >>= 1;
		e++;
	}
	const int32 biased = e + 1023;
	if( biased <= 0 )
	{
		return 0.0;
	}
	if( biased >= 1023 )
	{
		return 1.0;
	}
	const uint64 bits = ( ( uint64 )biased << 52 ) | ( m & 0xFFFFFFFFFFFFFULL );
	double out;
	memcpy( &out, &bits, sizeof( out ) );
	return out;
}

static inline double MSegParam( const sxManifoldChartVertex_t& a, const sxManifoldChartVertex_t& b, const sxManifoldChartVertex_t& p )
{
	const double dx = b.x - a.x;
	const double dy = b.y - a.y;
	double u = 0.0;
	if( MAbs( dx ) >= MAbs( dy ) )
	{
		u = ( dx != 0.0 ) ? ( p.x - a.x ) / dx : 0.0;
	}
	else
	{
		u = ( p.y - a.y ) / dy;
	}
	return ( u < 0.0 ) ? 0.0 : ( ( u > 1.0 ) ? 1.0 : u );
}

static inline void MChartPoint( const mfCtx_t& c, const sxVec3d_t& p, const uint32 vertex, sxManifoldChartVertex_t& out )
{
	memset( ( void* )&out, 0, sizeof( out ) );
	out.p = p;
	out.x = MDot( p, c.t1 );
	out.y = MDot( p, c.t2 );
	out.vertex = ( uint8 )vertex;
	out.nextEdge = ( uint8 )SX_ABSENT_ID;
}

static bool MInside( const int8* row, const uint32 m )
{
	for( uint32 j = 0; j < m; j++ )
	{
		if( row[j] < 0 )
		{
			return false;
		}
	}
	return true;
}

static uint32 MCoincident( const sxManifoldChartVertex_t* poly, const uint32 m, const sxManifoldChartVertex_t& p )
{
	for( uint32 j = 0; j < m; j++ )
	{
		if( poly[j].x == p.x && poly[j].y == p.y )
		{
			return j;
		}
	}
	return SX_MF_NONE;
}

static int32 MFindEdge( const sxHull_t& h, const uint32 a, const uint32 b )
{
	const uint32 lo = ( a < b ) ? a : b;
	const uint32 hi = ( a < b ) ? b : a;
	int32 l = 0;
	int32 r = ( int32 )h.numEdges - 1;
	while( l <= r )
	{
		const int32 mid = l + ( ( r - l ) >> 1 );
		const uint32 e0 = h.edgeVerts[mid][0];
		const uint32 e1 = h.edgeVerts[mid][1];
		if( e0 == lo && e1 == hi )
		{
			return mid;
		}
		if( e0 < lo || ( e0 == lo && e1 < hi ) )
		{
			l = mid + 1;
		}
		else
		{
			r = mid - 1;
		}
	}
	return -1;
}

// §4.3: oriented CCW chart loop of one face, starting at its least vertex ID, with registered edge IDs.
static bool MBuildChart( mfCtx_t& c, const uint32 s, const uint32 face, sxManifoldChartVertex_t* out, uint32& outCount, const bool checkConvex )
{
	const mfSide_t& sd = c.side[s];
	const sxHull_t& h = *sd.hull;
	if( face >= h.numFaces )
	{
		return false;
	}
	const uint32 n = h.faceCount[face];
	const uint32 first = h.faceFirst[face];
	if( n < 3U || n > SX_MANIFOLD_CHART_VERTS )
	{
		return false;
	}
	sxManifoldChartVertex_t tmp[SX_MANIFOLD_CHART_VERTS];
	for( uint32 i = 0; i < n; i++ )
	{
		const uint32 id = h.faceVerts[first + i];
		MChartPoint( c, sd.v[id], id, tmp[i] );
	}
	double area = 0.0;
	for( uint32 i = 0; i < n; i++ )
	{
		const uint32 j = ( i + 1U ) % n;
		area += ( tmp[i].x * tmp[j].y ) - ( tmp[j].x * tmp[i].y );
	}
	if( !MFinite( area ) || area == 0.0 )
	{
		return false;
	}
	uint32 order[SX_MANIFOLD_CHART_VERTS];
	for( uint32 i = 0; i < n; i++ )
	{
		order[i] = ( area > 0.0 ) ? i : ( n - 1U - i );
	}
	uint32 least = 0;
	for( uint32 i = 1; i < n; i++ )
	{
		least = ( tmp[order[i]].vertex < tmp[order[least]].vertex ) ? i : least;
	}
	for( uint32 i = 0; i < n; i++ )
	{
		out[i] = tmp[order[( least + i ) % n]];
	}
	for( uint32 i = 0; i < n; i++ )
	{
		const int32 e = MFindEdge( h, out[i].vertex, out[( i + 1U ) % n].vertex );
		if( e < 0 )
		{
			return false;
		}
		out[i].nextEdge = ( uint8 )e;
	}
	if( checkConvex )
	{
		for( uint32 i = 0; i < n; i++ )
		{
			const uint32 i1 = ( i + 1U ) % n;
			for( uint32 j = 0; j < n; j++ )
			{
				if( j == i || j == i1 )
				{
					continue;
				}
				if( MOrient( c, out[i], out[i1], out[j] ) <= 0 )
				{
					return false;
				}
			}
		}
	}
	outCount = n;
	return true;
}

// Lifts a chart point (an original vertex of the other body) onto a footprint: an original vertex or edge
// match uses that primitive directly, otherwise the least-ID anchored triangle fan with signed-area barycentrics.
static bool MLift( mfCtx_t& c, const sxManifoldChartVertex_t* poly, const uint32 m, const int8* row,
				   const sxManifoldChartVertex_t& p, sxVec3d_t& out )
{
	uint32 zeros = 0;
	uint32 zj = 0;
	for( uint32 j = 0; j < m; j++ )
	{
		if( row[j] == 0 )
		{
			if( zeros == 0U )
			{
				zj = j;
			}
			zeros++;
		}
	}
	if( zeros >= 2U )
	{
		const uint32 v = MCoincident( poly, m, p );
		if( v != SX_MF_NONE )
		{
			out = poly[v].p;
			return true;
		}
	}
	else if( zeros == 1U )
	{
		const sxManifoldChartVertex_t& a = poly[zj];
		const sxManifoldChartVertex_t& b = poly[( zj + 1U ) % m];
		out = MLerp( a.p, b.p, MSegParam( a, b, p ) );
		return true;
	}
	const sxManifoldChartVertex_t& o = poly[0];
	for( uint32 t = 1; t + 1U < m; t++ )
	{
		const sxManifoldChartVertex_t& q1 = poly[t];
		const sxManifoldChartVertex_t& q2 = poly[t + 1U];
		if( MOrient( c, o, q1, q2 ) <= 0 )
		{
			continue;
		}
		if( MOrient( c, q1, q2, p ) < 0 || MOrient( c, q2, o, p ) < 0 || MOrient( c, o, q1, p ) < 0 )
		{
			continue;
		}
		const double area = MDet( o, q1, q2 );
		if( !( area > 0.0 ) )
		{
			continue;
		}
		const double lO = MDet( q1, q2, p ) / area;
		const double l1 = MDet( q2, o, p ) / area;
		const double l2 = MDet( o, q1, p ) / area;
		out = MV( ( ( o.p.x * lO ) + ( q1.p.x * l1 ) ) + ( q2.p.x * l2 ),
				  ( ( o.p.y * lO ) + ( q1.p.y * l1 ) ) + ( q2.p.y * l2 ),
				  ( ( o.p.z * lO ) + ( q1.p.z * l1 ) ) + ( q2.p.z * l2 ) );
		return true;
	}
	return false;
}

static bool MChartAgree( const mfCtx_t& c, const sxVec3d_t& p, const sxVec3d_t& q )
{
	const double tol = c.side[0].T + c.side[1].T;
	const double dx = MDot( p, c.t1 ) - MDot( q, c.t1 );
	const double dy = MDot( p, c.t2 ) - MDot( q, c.t2 );
	return MAbs( dx ) <= tol && MAbs( dy ) <= tol;
}

/*
==============================================================================

	Closed boundary-form clip (§4.3)

==============================================================================
*/

// Incident face (chart[1]) against reference face (chart[0]): incident vertices inside every closed reference
// side, reference vertices inside every closed incident side, then proper crossings of original edges.
static bool MFaceClip( mfCtx_t& c, const uint32 ref )
{
	const uint32 inc = 1U - ref;
	sxManifoldWorkspace_t& ws = *c.ws;
	sxManifoldChartVertex_t* R = ws.chart[0];
	sxManifoldChartVertex_t* I = ws.chart[1];
	uint32 m = 0;
	uint32 k = 0;
	if( !MBuildChart( c, ref, c.side[ref].face, R, m, true ) || !MBuildChart( c, inc, c.side[inc].face, I, k, true ) )
	{
		return false;
	}
	const uint32 fA = c.side[0].face;
	const uint32 fB = c.side[1].face;
	for( uint32 i = 0; i < k; i++ )
	{
		for( uint32 j = 0; j < m; j++ )
		{
			ws.sideIR[i][j] = ( int8 )MOrient( c, R[j], R[( j + 1U ) % m], I[i] );
		}
	}
	for( uint32 j = 0; j < m; j++ )
	{
		for( uint32 i = 0; i < k; i++ )
		{
			ws.sideRI[j][i] = ( int8 )MOrient( c, I[i], I[( i + 1U ) % k], R[j] );
		}
	}
	uint8 partner[SX_MANIFOLD_CHART_VERTS];
	uint8 suppressed[SX_MANIFOLD_CHART_VERTS];
	memset( partner, ( int )SX_MF_NONE, sizeof( partner ) );
	memset( suppressed, 0, sizeof( suppressed ) );
	bool ok = true;

	// incident vertices inside all closed reference sides
	for( uint32 i = 0; i < k && ok; i++ )
	{
		if( !MInside( ws.sideIR[i], m ) )
		{
			continue;
		}
		const uint64 keyI = MVertexKey( c, inc, I[i].vertex, fA, fB );
		const uint32 j = MCoincident( R, m, I[i] );
		sxVec3d_t opposite;
		if( j != SX_MF_NONE )
		{
			const uint64 keyR = MVertexKey( c, ref, R[j].vertex, fA, fB );
			if( keyR < keyI )
			{
				partner[j] = ( uint8 )i;
				continue;
			}
			suppressed[j] = 1U;
			opposite = R[j].p;
		}
		else if( !MLift( c, R, m, ws.sideIR[i], I[i], opposite ) )
		{
			ok = false;
			break;
		}
		MEmitCore( c, inc, I[i].p, opposite, keyI );
	}

	// reference vertices inside all closed incident sides
	for( uint32 j = 0; j < m && ok; j++ )
	{
		if( suppressed[j] != 0U || !MInside( ws.sideRI[j], k ) )
		{
			continue;
		}
		const uint64 keyR = MVertexKey( c, ref, R[j].vertex, fA, fB );
		sxVec3d_t opposite;
		if( partner[j] != SX_MF_NONE )
		{
			opposite = I[partner[j]].p;
		}
		else if( !MLift( c, I, k, ws.sideRI[j], R[j], opposite ) )
		{
			ok = false;
			break;
		}
		MEmitCore( c, ref, R[j].p, opposite, keyR );
	}

	// proper crossings of original edges
	for( uint32 i = 0; i < k && ok; i++ )
	{
		const uint32 i1 = ( i + 1U ) % k;
		for( uint32 j = 0; j < m; j++ )
		{
			const uint32 j1 = ( j + 1U ) % m;
			const int s0 = ws.sideIR[i][j];
			const int s1 = ws.sideIR[i1][j];
			if( s0 * s1 >= 0 )
			{
				continue;
			}
			const int r0 = ws.sideRI[j][i];
			const int r1 = ws.sideRI[j1][i];
			if( r0 * r1 >= 0 )
			{
				continue;
			}
			const double tInc = MFraction( c, R[j], R[j1], I[i], I[i1] );
			const double tRef = MFraction( c, I[i], I[i1], R[j], R[j1] );
			const sxVec3d_t pInc = MLerp( I[i].p, I[i1].p, tInc );
			const sxVec3d_t pRef = MLerp( R[j].p, R[j1].p, tRef );
			if( !MChartAgree( c, pInc, pRef ) )
			{
				ok = false;
				break;
			}
			const uint32 eA = ( inc == 0U ) ? I[i].nextEdge : R[j].nextEdge;
			const uint32 eB = ( inc == 0U ) ? R[j].nextEdge : I[i].nextEdge;
			MEmitCore( c, inc, pInc, pRef, MFeature( c, SX_FEATURE_EDGE_EDGE, eA, eB, fA, fB ) );
		}
	}
	return ok && !c.numeric;
}

// Rank-one (segment) or point incident feature of side 1-ref against a prebuilt reference chart.
static bool MRankOneClipWithChart( mfCtx_t& c, const uint32 ref, const sxManifoldChartVertex_t* R, const uint32 m )
{
	const uint32 s = 1U - ref;
	const mfSide_t& sd = c.side[s];
	sxManifoldWorkspace_t& ws = *c.ws;
	const uint32 fA = ( ref == 0U ) ? c.side[0].face : ( c.side[0].certified ? c.side[0].face : SX_ABSENT_FACE );
	const uint32 fB = ( ref == 1U ) ? c.side[1].face : ( c.side[1].certified ? c.side[1].face : SX_ABSENT_FACE );
	sxManifoldChartVertex_t P[2];
	uint32 np = 0;
	int32 segEdge = -1;
	if( sd.extremeCount == 1U )
	{
		MChartPoint( c, sd.v[sd.extremeIds[0]], sd.extremeIds[0], P[0] );
		np = 1;
	}
	else if( sd.extremeCount == 2U )
	{
		segEdge = MFindEdge( *sd.hull, sd.extremeIds[0], sd.extremeIds[1] );
		if( segEdge < 0 )
		{
			return false;
		}
		const uint32 v0 = sd.hull->edgeVerts[segEdge][0];
		const uint32 v1 = sd.hull->edgeVerts[segEdge][1];
		MChartPoint( c, sd.v[v0], v0, P[0] );
		MChartPoint( c, sd.v[v1], v1, P[1] );
		P[0].nextEdge = ( uint8 )segEdge;
		P[1].nextEdge = ( uint8 )segEdge;
		if( P[0].x == P[1].x && P[0].y == P[1].y )
		{
			return false;
		}
		np = 2;
	}
	else
	{
		return false;
	}
	for( uint32 q = 0; q < np; q++ )
	{
		for( uint32 j = 0; j < m; j++ )
		{
			ws.sideIR[q][j] = ( int8 )MOrient( c, R[j], R[( j + 1U ) % m], P[q] );
		}
	}
	uint8 partner[SX_MANIFOLD_CHART_VERTS];
	uint8 suppressed[SX_MANIFOLD_CHART_VERTS];
	memset( partner, ( int )SX_MF_NONE, sizeof( partner ) );
	memset( suppressed, 0, sizeof( suppressed ) );
	bool ok = true;

	// incident endpoints inside all closed reference sides
	for( uint32 q = 0; q < np && ok; q++ )
	{
		if( !MInside( ws.sideIR[q], m ) )
		{
			continue;
		}
		const uint64 keyP = MVertexKey( c, s, P[q].vertex, fA, fB );
		const uint32 j = MCoincident( R, m, P[q] );
		sxVec3d_t opposite;
		if( j != SX_MF_NONE )
		{
			const uint64 keyR = MVertexKey( c, ref, R[j].vertex, fA, fB );
			if( keyR < keyP )
			{
				partner[j] = ( uint8 )q;
				continue;
			}
			suppressed[j] = 1U;
			opposite = R[j].p;
		}
		else if( !MLift( c, R, m, ws.sideIR[q], P[q], opposite ) )
		{
			ok = false;
			break;
		}
		MEmitCore( c, s, P[q].p, opposite, keyP );
	}
	if( np == 1U )
	{
		for( uint32 j = 0; j < m && ok; j++ )
		{
			if( partner[j] != SX_MF_NONE )
			{
				MEmitCore( c, ref, R[j].p, P[0].p, MVertexKey( c, ref, R[j].vertex, fA, fB ) );
			}
		}
		return ok && !c.numeric;
	}

	// reference vertices on the closed segment
	const bool spanX = MAbs( P[1].x - P[0].x ) >= MAbs( P[1].y - P[0].y );
	for( uint32 j = 0; j < m; j++ )
	{
		ws.sideRI[j][0] = ( int8 )MOrient( c, P[0], P[1], R[j] );
	}
	for( uint32 j = 0; j < m && ok; j++ )
	{
		if( suppressed[j] != 0U || ws.sideRI[j][0] != 0 )
		{
			continue;
		}
		const double lo = spanX ? ( ( P[0].x < P[1].x ) ? P[0].x : P[1].x ) : ( ( P[0].y < P[1].y ) ? P[0].y : P[1].y );
		const double hi = spanX ? ( ( P[0].x < P[1].x ) ? P[1].x : P[0].x ) : ( ( P[0].y < P[1].y ) ? P[1].y : P[0].y );
		const double v = spanX ? R[j].x : R[j].y;
		if( v < lo || v > hi )
		{
			continue;
		}
		const sxVec3d_t opposite = ( partner[j] != SX_MF_NONE ) ? P[partner[j]].p : MLerp( P[0].p, P[1].p, MSegParam( P[0], P[1], R[j] ) );
		MEmitCore( c, ref, R[j].p, opposite, MVertexKey( c, ref, R[j].vertex, fA, fB ) );
	}

	// proper crossings of the segment with reference edges
	for( uint32 j = 0; j < m && ok; j++ )
	{
		const uint32 j1 = ( j + 1U ) % m;
		if( ws.sideIR[0][j] * ws.sideIR[1][j] >= 0 || ws.sideRI[j][0] * ws.sideRI[j1][0] >= 0 )
		{
			continue;
		}
		const double tSeg = MFraction( c, R[j], R[j1], P[0], P[1] );
		const double tRef = MFraction( c, P[0], P[1], R[j], R[j1] );
		const sxVec3d_t pS = MLerp( P[0].p, P[1].p, tSeg );
		const sxVec3d_t pR = MLerp( R[j].p, R[j1].p, tRef );
		if( !MChartAgree( c, pS, pR ) )
		{
			ok = false;
			break;
		}
		const uint32 eA = ( s == 0U ) ? ( uint32 )segEdge : R[j].nextEdge;
		const uint32 eB = ( s == 0U ) ? R[j].nextEdge : ( uint32 )segEdge;
		MEmitCore( c, s, pS, pR, MFeature( c, SX_FEATURE_EDGE_EDGE, eA, eB, fA, fB ) );
	}
	return ok && !c.numeric;
}

static bool MRankOneClip( mfCtx_t& c, const uint32 ref )
{
	sxManifoldChartVertex_t* R = c.ws->chart[0];
	uint32 m = 0U;
	if( !MBuildChart( c, ref, c.side[ref].face, R, m, true ) )
	{
		return false;
	}
	return MRankOneClipWithChart( c, ref, R, m );
}

/*
==============================================================================

	Extremes, witness faces and exposed edges (§4.2, §4.3)

==============================================================================
*/

// A's least and B's greatest core projection on n; vertices within delta of each extreme.
static void MExtremes( mfCtx_t& c )
{
	for( uint32 s = 0; s < 2U; s++ )
	{
		mfSide_t& sd = c.side[s];
		double best = MDot( sd.v[0], c.n );
		for( uint32 i = 1; i < sd.numVerts; i++ )
		{
			const double p = MDot( sd.v[i], c.n );
			if( ( s == 0U ) ? ( p < best ) : ( p > best ) )
			{
				best = p;
			}
		}
		sd.extreme = best;
		sd.extremeCount = 0U;
		sd.extremeIds[0] = SX_MF_NONE;
		sd.extremeIds[1] = SX_MF_NONE;
		for( uint32 i = 0; i < sd.numVerts; i++ )
		{
			const double p = MDot( sd.v[i], c.n );
			const double d = ( s == 0U ) ? ( p - best ) : ( best - p );
			if( d <= c.delta )
			{
				if( sd.extremeCount < 2U )
				{
					sd.extremeIds[sd.extremeCount] = i;
				}
				sd.extremeCount++;
			}
		}
	}
}

// Per-piece tolerance T = max( 2^-20 L, max residual ) + delta (§4.2 item 2); fills planeDist with residual-free
// signed distances of point pl when requested. Returns T.
static double MPieceTolerance( const mfCtx_t& c, const mfSide_t& sd )
{
	const sxHull_t& h = *sd.hull;
	double L = 1.0;
	for( uint32 i = 0; i < h.numVerts; i++ )
	{
		L = MMax( L, MMax( MAbs( ( double )h.x[i] ), MMax( MAbs( ( double )h.y[i] ), MAbs( ( double )h.z[i] ) ) ) );
	}
	double rho = 0.0;
	if( sd.hasFaces )
	{
		for( uint32 f = 0; f < h.numFaces; f++ )
		{
			const sxVec3d_t N = MV( h.plane[f][0], h.plane[f][1], h.plane[f][2] );
			const double hh = h.plane[f][3];
			const double nl = SX_SqrtD( MDot( N, N ) );
			for( uint32 k = 0; k < h.faceCount[f]; k++ )
			{
				const uint32 v = h.faceVerts[h.faceFirst[f] + k];
				const double r = ( MDot( N, MV( h.x[v], h.y[v], h.z[v] ) ) - hh ) / nl;
				rho = MMax( rho, MAbs( r ) );
			}
		}
	}
	return MMax( 0x1.0p-20 * L, rho ) + c.delta;
}

// Desired outward direction in piece coordinates: -n on A, +n on B.
static sxVec3d_t MDesiredLocal( const mfCtx_t& c, const uint32 s )
{
	const sxVec3d_t want = ( s == 0U ) ? MScale( c.n, -1.0 ) : c.n;
	return MRotateT( c.side[s].xf.basis, want );
}

// Flat sidedness: the single face presents the side facing the desired direction.
static double MFlatFlip( const mfSide_t& sd, const sxVec3d_t& dl )
{
	if( sd.hull->kind != SX_HULL_FLAT )
	{
		return 1.0;
	}
	const sxVec3d_t N = MV( sd.hull->plane[0][0], sd.hull->plane[0][1], sd.hull->plane[0][2] );
	return ( MDot( N, dl ) < 0.0 ) ? -1.0 : 1.0;
}

static uint32 MPickFaceCore( const double* d, const double* a, const uint32 numFaces, const double T, bool& outIsHint )
{
	outIsHint = false;
	uint32 minFace = SX_ABSENT_FACE;
	double minPD = 0.0;
	for( uint32 i = 0; i < numFaces; i++ )
	{
		if( d[i] >= -T )
		{
			const double pd = ( d[i] < 0.0 ) ? -d[i] : d[i];
			if( minFace == SX_ABSENT_FACE || pd < minPD )
			{
				minFace = i;
				minPD = pd;
			}
		}
	}
	if( minFace == SX_ABSENT_FACE )
	{
		outIsHint = true;
		if( numFaces == 0U )
		{
			return SX_ABSENT_FACE;
		}
		uint32 best = 0;
		for( uint32 i = 1; i < numFaces; i++ )
		{
			if( d[i] > d[best] )
			{
				best = i;
			}
		}
		return best;
	}
	uint32 best = minFace;
	double bestAlign = a[minFace];
	bool have = false;
	for( uint32 i = 0; i < numFaces; i++ )
	{
		bool eligible = ( i == minFace );
		if( !eligible && d[i] >= -T )
		{
			const double pd = ( d[i] < 0.0 ) ? -d[i] : d[i];
			eligible = ( pd - minPD ) < T;
		}
		if( !eligible )
		{
			continue;
		}
		if( !have || a[i] > bestAlign )
		{
			best = i;
			bestAlign = a[i];
			have = true;
		}
	}
	return best;
}

// §4.2 items 1-4: PhysX shortlist over the core witness, then loop membership certification.
static void MSelectWitnessFace( mfCtx_t& c, const uint32 s )
{
	mfSide_t& sd = c.side[s];
	sd.T = MPieceTolerance( c, sd );
	if( !sd.hasFaces )
	{
		return;
	}
	const sxHull_t& h = *sd.hull;
	const uint32 nf = h.numFaces;
	const sxVec3d_t pl = MRotateT( sd.xf.basis, MSub( sd.core, sd.xf.origin ) );
	const sxVec3d_t dl = MDesiredLocal( c, s );
	const double flip = MFlatFlip( sd, dl );
	double align[SX_MAX_HULL_FACES];
	double* dist = c.ws->planeDist;
	for( uint32 f = 0; f < nf; f++ )
	{
		const sxVec3d_t N = MV( h.plane[f][0], h.plane[f][1], h.plane[f][2] );
		const double hh = h.plane[f][3];
		const double nl = SX_SqrtD( MDot( N, N ) );
		dist[f] = flip * ( ( MDot( N, pl ) - hh ) / nl );
		align[f] = flip * ( MDot( N, dl ) / nl );
	}
	bool hint = false;
	const uint32 face = MPickFaceCore( dist, align, nf, sd.T, hint );
	if( face >= nf )
	{
		return;
	}
	sd.face = face;
	sd.align = align[face];
	if( hint || !( MAbs( dist[face] ) <= sd.T ) )
	{
		return;
	}
	const sxVec3d_t N = MV( h.plane[face][0], h.plane[face][1], h.plane[face][2] );
	const uint32 cnt = h.faceCount[face];
	const uint32 first = h.faceFirst[face];
	for( uint32 k = 0; k < cnt; k++ )
	{
		const uint32 va = h.faceVerts[first + k];
		const uint32 vb = h.faceVerts[first + ( k + 1U ) % cnt];
		const sxVec3d_t a = MV( h.x[va], h.y[va], h.z[va] );
		const sxVec3d_t b = MV( h.x[vb], h.y[vb], h.z[vb] );
		const sxVec3d_t out = MCross( MSub( b, a ), N );
		const double ol = SX_SqrtD( MDot( out, out ) );
		if( !( ol > 0.0 ) )
		{
			return;
		}
		if( !( MDot( out, MSub( pl, a ) ) / ol <= sd.T ) )
		{
			return;
		}
	}
	sd.certified = 1U;
}

// §4.5 item 2: faces incident to the extreme features, greatest outward alignment, ties lowest ID.
static void MSelectAxisFace( mfCtx_t& c, const uint32 s )
{
	mfSide_t& sd = c.side[s];
	sd.T = MPieceTolerance( c, sd );
	if( !sd.hasFaces )
	{
		return;
	}
	const sxHull_t& h = *sd.hull;
	const sxVec3d_t dl = MDesiredLocal( c, s );
	const double flip = MFlatFlip( sd, dl );
	const uint32 numIds = ( sd.extremeCount < 2U ) ? sd.extremeCount : 2U;
	uint32 best = SX_ABSENT_FACE;
	double bestAlign = 0.0;
	for( uint32 f = 0; f < h.numFaces; f++ )
	{
		bool incident = false;
		for( uint32 k = 0; k < h.faceCount[f] && !incident; k++ )
		{
			const uint32 v = h.faceVerts[h.faceFirst[f] + k];
			for( uint32 q = 0; q < numIds; q++ )
			{
				incident = incident || ( v == sd.extremeIds[q] );
			}
		}
		if( !incident )
		{
			continue;
		}
		const sxVec3d_t N = MV( h.plane[f][0], h.plane[f][1], h.plane[f][2] );
		const double a = flip * ( MDot( N, dl ) / SX_SqrtD( MDot( N, N ) ) );
		if( best == SX_ABSENT_FACE || a > bestAlign )
		{
			best = f;
			bestAlign = a;
		}
	}
	if( best == SX_ABSENT_FACE )
	{
		return;
	}
	sd.face = best;
	sd.align = bestAlign;
	sd.certified = ( bestAlign > 0.0 ) ? 1U : 0U;
}

static double MSegDistSqr( const sxVec3d_t& p, const sxVec3d_t& a, const sxVec3d_t& b )
{
	const sxVec3d_t d = MSub( b, a );
	const double dd = MDot( d, d );
	double t = ( dd > 0.0 ) ? MDot( MSub( p, a ), d ) / dd : 0.0;
	t = ( t < 0.0 ) ? 0.0 : ( ( t > 1.0 ) ? 1.0 : t );
	const sxVec3d_t q = MLerp( a, b, t );
	const sxVec3d_t r = MSub( p, q );
	return MDot( r, r );
}

// Two exposed edges with interior closest parameters and a proper chart crossing emit one kind-2 pair.
// Returns true when that pair was constructed (whether or not it was admitted).
static bool MExposedEdgePair( mfCtx_t& c, const bool useWitness )
{
	const mfSide_t& A = c.side[0];
	const mfSide_t& B = c.side[1];
	if( A.extremeCount != 2U || B.extremeCount != 2U || !A.hasFaces || !B.hasFaces )
	{
		return false;
	}
	const int32 eA = MFindEdge( *A.hull, A.extremeIds[0], A.extremeIds[1] );
	const int32 eB = MFindEdge( *B.hull, B.extremeIds[0], B.extremeIds[1] );
	if( eA < 0 || eB < 0 )
	{
		return false;
	}
	const sxVec3d_t a0 = A.v[A.hull->edgeVerts[eA][0]];
	const sxVec3d_t a1 = A.v[A.hull->edgeVerts[eA][1]];
	const sxVec3d_t b0 = B.v[B.hull->edgeVerts[eB][0]];
	const sxVec3d_t b1 = B.v[B.hull->edgeVerts[eB][1]];
	const sxVec3d_t d1 = MSub( a1, a0 );
	const sxVec3d_t d2 = MSub( b1, b0 );
	const sxVec3d_t r = MSub( a0, b0 );
	const double aa = MDot( d1, d1 );
	const double ee = MDot( d2, d2 );
	const double bb = MDot( d1, d2 );
	const double cc = MDot( d1, r );
	const double ff = MDot( d2, r );
	const double denom = aa * ee - bb * bb;
	if( !( aa > 0.0 ) || !( ee > 0.0 ) || !( denom > SX_MF_PARALLEL_REL * aa * ee ) )
	{
		return false;
	}
	const double s = ( bb * ff - cc * ee ) / denom;
	const double t = ( aa * ff - bb * cc ) / denom;
	if( !( s > 0.0 && s < 1.0 && t > 0.0 && t < 1.0 ) )
	{
		return false;
	}
	const sxVec3d_t pA = MLerp( a0, a1, s );
	const sxVec3d_t pB = MLerp( b0, b1, t );
	if( useWitness )
	{
		if( !( MSegDistSqr( A.core, a0, a1 ) <= A.T * A.T ) || !( MSegDistSqr( B.core, b0, b1 ) <= B.T * B.T ) )
		{
			return false;
		}
		if( !( MAbs( MDot( MSub( pA, pB ), c.n ) - c.U ) <= A.T + B.T ) )
		{
			return false;
		}
	}
	sxManifoldChartVertex_t ca0;
	sxManifoldChartVertex_t ca1;
	sxManifoldChartVertex_t cb0;
	sxManifoldChartVertex_t cb1;
	MChartPoint( c, a0, A.hull->edgeVerts[eA][0], ca0 );
	MChartPoint( c, a1, A.hull->edgeVerts[eA][1], ca1 );
	MChartPoint( c, b0, B.hull->edgeVerts[eB][0], cb0 );
	MChartPoint( c, b1, B.hull->edgeVerts[eB][1], cb1 );
	if( MOrient( c, cb0, cb1, ca0 ) * MOrient( c, cb0, cb1, ca1 ) >= 0 )
	{
		return false;
	}
	if( MOrient( c, ca0, ca1, cb0 ) * MOrient( c, ca0, ca1, cb1 ) >= 0 )
	{
		return false;
	}
	const uint32 fA = A.certified ? A.face : SX_ABSENT_FACE;
	const uint32 fB = B.certified ? B.face : SX_ABSENT_FACE;
	c.edgeA = eA;
	c.edgeB = eB;
	MEmitCore( c, 0U, pA, pB, MFeature( c, SX_FEATURE_EDGE_EDGE, ( uint32 )eA, ( uint32 )eB, fA, fB ) );
	return true;
}

/*
==============================================================================

	Sole witness fallback (§4.5 item 1)

==============================================================================
*/

static void MSole( mfCtx_t& c )
{
	if( !c.haveWitness )
	{
		return;
	}
	idVec3 lA;
	idVec3 lB;
	float g = 0.0f;
	if( !MGap( c.frame, c.nW, c.wA, c.wB, lA, lB, g ) )
	{
		return;
	}
	const double allow = ( c.eta + c.convErr ) + 0x1.0p-23 * MAbs( c.distance ) + 0x1.0p-126;
	if( !( MAbs( ( double )g - c.distance ) <= allow ) )
	{
		return;
	}
	const uint32 fA = c.side[0].certified ? c.side[0].face : SX_ABSENT_FACE;
	const uint32 fB = c.side[1].certified ? c.side[1].face : SX_ABSENT_FACE;
	// the witnesses already carry their radius offsets: never offset them again
	MEmit( c, c.wA, c.wB, MFeature( c, SX_FEATURE_SOLE, SX_ABSENT_ID, SX_ABSENT_ID, fA, fB ) );
}


/*
==============================================================================

	Guarded OBB box fast path (§4.4)

==============================================================================
*/

struct mfBox_t
{
	sxVec3d_t	center;
	sxVec3d_t	axis[3];
	double		halfSize[3];
	uint8		vertId[8];
	uint8		faceId[3][2];
	uint8		edgeId[3][2][2];
};

static inline double MClampD( const double v, const double lo, const double hi )
{
	return ( v < lo ) ? lo : ( ( v > hi ) ? hi : v );
}

static void MRecordPeak( mfCtx_t& c )
{
	if( c.diag != NULL && c.count > c.diag->peakCandidates )
	{
		c.diag->peakCandidates = c.count;
	}
}

// §4.4: exact 8-vertex, 6-quad-face, 12-edge sharp axis-aligned box recognition with full ID maps.
static bool MRecognizeBox( const mfSide_t& sd, mfBox_t& out )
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
static bool MBoxFastPath( mfCtx_t& c, const mfBox_t& boxA, const mfBox_t& boxB )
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

/*
==============================================================================

	Lower-dimensional and subdivided rim clipping (§4.3)

==============================================================================
*/

static inline bool MIsExtremeVert( const mfCtx_t& c, const uint32 s, const uint32 vid )
{
	const mfSide_t& sd = c.side[s];
	const double p = MDot( sd.v[vid], c.n );
	const double d = ( s == 0U ) ? ( p - sd.extreme ) : ( sd.extreme - p );
	return d <= c.delta;
}

// Collects registered edges of a straight exposed rim (all extreme vertices collinear in chart).
static bool MCollectStraightRimEdges( mfCtx_t& c, const uint32 s, uint8* outEdges, uint32& outCount )
{
	const mfSide_t& sd = c.side[s];
	const sxHull_t& h = *sd.hull;
	outCount = 0U;
	if( !sd.hasFaces || sd.extremeCount < 2U )
	{
		return false;
	}
	if( sd.extremeCount == 2U )
	{
		const int32 e = MFindEdge( h, sd.extremeIds[0], sd.extremeIds[1] );
		if( e < 0 )
		{
			return false;
		}
		outEdges[0] = ( uint8 )e;
		outCount = 1U;
		return true;
	}
	sxManifoldChartVertex_t pts[SX_MAX_HULL_VERTS];
	uint32 np = 0U;
	for( uint32 i = 0; i < sd.numVerts; i++ )
	{
		if( MIsExtremeVert( c, s, i ) )
		{
			MChartPoint( c, sd.v[i], i, pts[np++] );
		}
	}
	if( np < 3U )
	{
		return false;
	}
	// Find two distinct chart points to define the line, then require all others collinear
	uint32 anchor = 1U;
	while( anchor < np && pts[anchor].x == pts[0].x && pts[anchor].y == pts[0].y )
	{
		anchor++;
	}
	if( anchor >= np )
	{
		return false;
	}
	for( uint32 i = 1U; i < np; i++ )
	{
		if( i == anchor )
		{
			continue;
		}
		if( MOrient( c, pts[0], pts[anchor], pts[i] ) != 0 )
		{
			return false;
		}
	}
	for( uint32 e = 0; e < h.numEdges; e++ )
	{
		if( MIsExtremeVert( c, s, h.edgeVerts[e][0] ) && MIsExtremeVert( c, s, h.edgeVerts[e][1] ) )
		{
			outEdges[outCount++] = ( uint8 )e;
		}
	}
	return outCount > 0U;
}

// Clips a rank-one, point, or straight subdivided exposed rim on side 1-ref against ref's face.
static bool MRankOneOrRimClip( mfCtx_t& c, const uint32 ref )
{
	const uint32 s = 1U - ref;
	mfSide_t& sd = c.side[s];
	if( sd.extremeCount == 1U || sd.extremeCount == 2U )
	{
		return MRankOneClip( c, ref );
	}
	uint8 edges[SX_MAX_HULL_EDGES];
	uint32 numEdges = 0U;
	if( !MCollectStraightRimEdges( c, s, edges, numEdges ) )
	{
		return false;
	}
	sxManifoldChartVertex_t* R = c.ws->chart[0];
	uint32 m = 0U;
	if( !MBuildChart( c, ref, c.side[ref].face, R, m, true ) )
	{
		return false;
	}
	const uint32 savedCount = sd.extremeCount;
	const uint32 savedId0 = sd.extremeIds[0];
	const uint32 savedId1 = sd.extremeIds[1];
	bool anyOk = false;
	for( uint32 k = 0; k < numEdges; k++ )
	{
		const uint32 e = edges[k];
		sd.extremeCount = 2U;
		sd.extremeIds[0] = sd.hull->edgeVerts[e][0];
		sd.extremeIds[1] = sd.hull->edgeVerts[e][1];
		if( MRankOneClipWithChart( c, ref, R, m ) )
		{
			anyOk = true;
		}
		if( c.overflow || c.numeric )
		{
			break;
		}
	}
	sd.extremeCount = savedCount;
	sd.extremeIds[0] = savedId0;
	sd.extremeIds[1] = savedId1;
	return anyOk && !c.numeric;
}

static bool MOnChartSeg( const sxManifoldChartVertex_t& a, const sxManifoldChartVertex_t& b, const sxManifoldChartVertex_t& p )
{
	const bool spanX = MAbs( b.x - a.x ) >= MAbs( b.y - a.y );
	const double lo = spanX ? ( ( a.x < b.x ) ? a.x : b.x ) : ( ( a.y < b.y ) ? a.y : b.y );
	const double hi = spanX ? ( ( a.x < b.x ) ? b.x : a.x ) : ( ( a.y < b.y ) ? b.y : a.y );
	const double v = spanX ? p.x : p.y;
	return v >= lo && v <= hi;
}

static void MEmitCoincidentPair( mfCtx_t& c, const uint32 vA, const uint32 vB, const uint32 fA, const uint32 fB )
{
	const uint64 keyA = MVertexKey( c, 0U, vA, fA, fB );
	const uint64 keyB = MVertexKey( c, 1U, vB, fA, fB );
	if( keyA < keyB )
	{
		MEmitCore( c, 0U, c.side[0].v[vA], c.side[1].v[vB], keyA );
	}
	else
	{
		MEmitCore( c, 1U, c.side[1].v[vB], c.side[0].v[vA], keyB );
	}
}

// Lower-dimensional exposed feature pairs when no certified face clip applies:
// point-point, point-segment, parallel overlapping segments, endpoint touches, and subdivided rims.
static bool MExposedLowerDim( mfCtx_t& c, const bool useWitness )
{
	const mfSide_t& A = c.side[0];
	const mfSide_t& B = c.side[1];
	if( !A.hasFaces || !B.hasFaces )
	{
		return false;
	}
	const uint32 fA = A.certified ? A.face : SX_ABSENT_FACE;
	const uint32 fB = B.certified ? B.face : SX_ABSENT_FACE;

	// Point vs point
	if( A.extremeCount == 1U && B.extremeCount == 1U )
	{
		const uint32 vA = A.extremeIds[0];
		const uint32 vB = B.extremeIds[0];
		const sxVec3d_t pA = A.v[vA];
		const sxVec3d_t pB = B.v[vB];
		if( !MChartAgree( c, pA, pB ) )
		{
			return false;
		}
		if( useWitness )
		{
			const sxVec3d_t dA = MSub( pA, A.core );
			const sxVec3d_t dB = MSub( pB, B.core );
			if( !( MDot( dA, dA ) <= A.T * A.T ) || !( MDot( dB, dB ) <= B.T * B.T ) )
			{
				return false;
			}
			if( !( MAbs( MDot( MSub( pA, pB ), c.n ) - c.U ) <= A.T + B.T ) )
			{
				return false;
			}
		}
		MEmitCoincidentPair( c, vA, vB, fA, fB );
		return !c.numeric;
	}

	// Point vs segment (or straight rim)
	if( A.extremeCount == 1U || B.extremeCount == 1U )
	{
		const uint32 pSide = ( A.extremeCount == 1U ) ? 0U : 1U;
		const uint32 eSide = 1U - pSide;
		const mfSide_t& sp = c.side[pSide];
		const mfSide_t& se = c.side[eSide];
		const uint32 vP = sp.extremeIds[0];
		uint8 edges[SX_MAX_HULL_EDGES];
		uint32 numEdges = 0U;
		if( !MCollectStraightRimEdges( c, eSide, edges, numEdges ) )
		{
			return false;
		}
		if( useWitness )
		{
			const sxVec3d_t dP = MSub( sp.v[vP], sp.core );
			if( !( MDot( dP, dP ) <= sp.T * sp.T ) )
			{
				return false;
			}
		}
		sxManifoldChartVertex_t cP;
		MChartPoint( c, sp.v[vP], vP, cP );
		bool emitted = false;
		for( uint32 k = 0; k < numEdges; k++ )
		{
			const uint32 e = edges[k];
			const uint32 ev0 = se.hull->edgeVerts[e][0];
			const uint32 ev1 = se.hull->edgeVerts[e][1];
			sxManifoldChartVertex_t c0;
			sxManifoldChartVertex_t c1;
			MChartPoint( c, se.v[ev0], ev0, c0 );
			MChartPoint( c, se.v[ev1], ev1, c1 );
			if( MOrient( c, c0, c1, cP ) != 0 || !MOnChartSeg( c0, c1, cP ) )
			{
				continue;
			}
			if( useWitness && !( MSegDistSqr( se.core, c0.p, c1.p ) <= se.T * se.T ) )
			{
				continue;
			}
			if( cP.x == c0.x && cP.y == c0.y )
			{
				MEmitCoincidentPair( c, ( pSide == 0U ) ? vP : ev0, ( pSide == 0U ) ? ev0 : vP, fA, fB );
				emitted = true;
			}
			else if( cP.x == c1.x && cP.y == c1.y )
			{
				MEmitCoincidentPair( c, ( pSide == 0U ) ? vP : ev1, ( pSide == 0U ) ? ev1 : vP, fA, fB );
				emitted = true;
			}
			else
			{
				const sxVec3d_t pOther = MLerp( c0.p, c1.p, MSegParam( c0, c1, cP ) );
				if( MChartAgree( c, cP.p, pOther ) )
				{
					MEmitCore( c, pSide, cP.p, pOther, MVertexKey( c, pSide, vP, fA, fB ) );
					emitted = true;
				}
			}
		}
		return emitted && !c.numeric;
	}

	// Segment / straight rim vs segment / straight rim
	uint8 edgesA[SX_MAX_HULL_EDGES];
	uint8 edgesB[SX_MAX_HULL_EDGES];
	uint32 nEA = 0U;
	uint32 nEB = 0U;
	if( !MCollectStraightRimEdges( c, 0U, edgesA, nEA ) || !MCollectStraightRimEdges( c, 1U, edgesB, nEB ) )
	{
		return false;
	}
	bool emitted = false;
	for( uint32 ia = 0; ia < nEA; ia++ )
	{
		const uint32 ea = edgesA[ia];
		const uint32 va0 = A.hull->edgeVerts[ea][0];
		const uint32 va1 = A.hull->edgeVerts[ea][1];
		sxManifoldChartVertex_t ca0;
		sxManifoldChartVertex_t ca1;
		MChartPoint( c, A.v[va0], va0, ca0 );
		MChartPoint( c, A.v[va1], va1, ca1 );
		if( ca0.x == ca1.x && ca0.y == ca1.y )
		{
			continue;
		}
		for( uint32 ib = 0; ib < nEB; ib++ )
		{
			const uint32 eb = edgesB[ib];
			const uint32 vb0 = B.hull->edgeVerts[eb][0];
			const uint32 vb1 = B.hull->edgeVerts[eb][1];
			sxManifoldChartVertex_t cb0;
			sxManifoldChartVertex_t cb1;
			MChartPoint( c, B.v[vb0], vb0, cb0 );
			MChartPoint( c, B.v[vb1], vb1, cb1 );
			if( cb0.x == cb1.x && cb0.y == cb1.y )
			{
				continue;
			}
			const int oB0 = MOrient( c, ca0, ca1, cb0 );
			const int oB1 = MOrient( c, ca0, ca1, cb1 );
			const int oA0 = MOrient( c, cb0, cb1, ca0 );
			const int oA1 = MOrient( c, cb0, cb1, ca1 );

			if( oB0 == 0 && oB1 == 0 )
			{
				// Collinear parallel segments on the same line: intersect along greater span, tie X
				const bool spanX = MAbs( ca1.x - ca0.x ) >= MAbs( ca1.y - ca0.y );
				const double aVal0 = spanX ? ca0.x : ca0.y;
				const double aVal1 = spanX ? ca1.x : ca1.y;
				const double bVal0 = spanX ? cb0.x : cb0.y;
				const double bVal1 = spanX ? cb1.x : cb1.y;
				const bool flipA = aVal0 > aVal1;
				const bool flipB = bVal0 > bVal1;
				const sxManifoldChartVertex_t& aLo = flipA ? ca1 : ca0;
				const sxManifoldChartVertex_t& aHi = flipA ? ca0 : ca1;
				const sxManifoldChartVertex_t& bLo = flipB ? cb1 : cb0;
				const sxManifoldChartVertex_t& bHi = flipB ? cb0 : cb1;
				const double avLo = flipA ? aVal1 : aVal0;
				const double avHi = flipA ? aVal0 : aVal1;
				const double bvLo = flipB ? bVal1 : bVal0;
				const double bvHi = flipB ? bVal0 : bVal1;
				const double ovLo = ( avLo > bvLo ) ? avLo : bvLo;
				const double ovHi = ( avHi < bvHi ) ? avHi : bvHi;
				if( ovLo > ovHi )
				{
					continue;
				}
				const double ends[2] = { ovLo, ovHi };
				const uint32 nEnds = ( ovHi > ovLo ) ? 2U : 1U;
				for( uint32 q = 0; q < nEnds; q++ )
				{
					const double ev = ends[q];
					const bool hitALo = ( ev == avLo );
					const bool hitAHi = ( ev == avHi );
					const bool hitBLo = ( ev == bvLo );
					const bool hitBHi = ( ev == bvHi );
					const bool hitA = hitALo || hitAHi;
					const bool hitB = hitBLo || hitBHi;
					if( hitA && hitB )
					{
						const sxManifoldChartVertex_t& pa = hitALo ? aLo : aHi;
						const sxManifoldChartVertex_t& pb = hitBLo ? bLo : bHi;
						if( MChartAgree( c, pa.p, pb.p ) )
						{
							MEmitCoincidentPair( c, pa.vertex, pb.vertex, fA, fB );
							emitted = true;
						}
					}
					else if( hitA )
					{
						const sxManifoldChartVertex_t& pa = hitALo ? aLo : aHi;
						const sxVec3d_t pB = MLerp( cb0.p, cb1.p, MSegParam( cb0, cb1, pa ) );
						if( MChartAgree( c, pa.p, pB ) )
						{
							MEmitCore( c, 0U, pa.p, pB, MVertexKey( c, 0U, pa.vertex, fA, fB ) );
							emitted = true;
						}
					}
					else if( hitB )
					{
						const sxManifoldChartVertex_t& pb = hitBLo ? bLo : bHi;
						const sxVec3d_t pA = MLerp( ca0.p, ca1.p, MSegParam( ca0, ca1, pb ) );
						if( MChartAgree( c, pA, pb.p ) )
						{
							MEmitCore( c, 1U, pb.p, pA, MVertexKey( c, 1U, pb.vertex, fA, fB ) );
							emitted = true;
						}
					}
				}
			}
			else if( oB0 * oB1 < 0 && oA0 * oA1 < 0 )
			{
				const double tA = MFraction( c, cb0, cb1, ca0, ca1 );
				const double tB = MFraction( c, ca0, ca1, cb0, cb1 );
				const sxVec3d_t pA = MLerp( ca0.p, ca1.p, tA );
				const sxVec3d_t pB = MLerp( cb0.p, cb1.p, tB );
				if( MChartAgree( c, pA, pB ) )
				{
					if( !useWitness || MAbs( MDot( MSub( pA, pB ), c.n ) - c.U ) <= A.T + B.T )
					{
						MEmitCore( c, 0U, pA, pB, MFeature( c, SX_FEATURE_EDGE_EDGE, ea, eb, fA, fB ) );
						emitted = true;
					}
				}
			}
			else
			{
				// Endpoint touch between non-collinear segments
				const sxManifoldChartVertex_t aPts[2] = { ca0, ca1 };
				const sxManifoldChartVertex_t bPts[2] = { cb0, cb1 };
				const int oA[2] = { oA0, oA1 };
				const int oB[2] = { oB0, oB1 };
				bool handledB[2] = { false, false };
				for( uint32 p = 0; p < 2U; p++ )
				{
					if( oA[p] != 0 || !MOnChartSeg( cb0, cb1, aPts[p] ) )
					{
						continue;
					}
					if( aPts[p].x == cb0.x && aPts[p].y == cb0.y )
					{
						handledB[0] = true;
						MEmitCoincidentPair( c, aPts[p].vertex, cb0.vertex, fA, fB );
						emitted = true;
					}
					else if( aPts[p].x == cb1.x && aPts[p].y == cb1.y )
					{
						handledB[1] = true;
						MEmitCoincidentPair( c, aPts[p].vertex, cb1.vertex, fA, fB );
						emitted = true;
					}
					else
					{
						const sxVec3d_t pB = MLerp( cb0.p, cb1.p, MSegParam( cb0, cb1, aPts[p] ) );
						if( MChartAgree( c, aPts[p].p, pB ) )
						{
							MEmitCore( c, 0U, aPts[p].p, pB, MVertexKey( c, 0U, aPts[p].vertex, fA, fB ) );
							emitted = true;
						}
					}
				}
				for( uint32 p = 0; p < 2U; p++ )
				{
					if( handledB[p] || oB[p] != 0 || !MOnChartSeg( ca0, ca1, bPts[p] ) )
					{
						continue;
					}
					const sxVec3d_t pA = MLerp( ca0.p, ca1.p, MSegParam( ca0, ca1, bPts[p] ) );
					if( MChartAgree( c, pA, bPts[p].p ) )
					{
						MEmitCore( c, 1U, bPts[p].p, pA, MVertexKey( c, 1U, bPts[p].vertex, fA, fB ) );
						emitted = true;
					}
				}
			}
			if( c.overflow || c.numeric )
			{
				return false;
			}
		}
	}
	return emitted && !c.numeric;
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
