/*
===========================================================================

SinkX Deterministic Physics Engine
Convex piece registration: hull construction and validation (M1-B §4.1-§4.2).

===========================================================================
*/

#include "SinkX_hull.h"

#include <string.h>

/*
===============================================================================
	Private binary64 helpers. Every expression is written in evaluation order; the
	module is compiled without contraction or reassociation.
===============================================================================
*/

static const double SX_HULL_TAU_SCALE = 0x1.0p-20;
static const double SX_HULL_EPS = 0x1.0p-52;
static const uint32 SX_HULL_MAX_RAW_PLANES = 8192U;

static inline sxVec3d_t HV( const double x, const double y, const double z )
{
	sxVec3d_t v;
	v.x = x;
	v.y = y;
	v.z = z;
	return v;
}

static inline sxVec3d_t HV( const idVec3& f )
{
	return HV( ( double )f.x, ( double )f.y, ( double )f.z );
}

static inline sxVec3d_t HSub( const sxVec3d_t& a, const sxVec3d_t& b )
{
	return HV( a.x - b.x, a.y - b.y, a.z - b.z );
}

static inline sxVec3d_t HAdd( const sxVec3d_t& a, const sxVec3d_t& b )
{
	return HV( a.x + b.x, a.y + b.y, a.z + b.z );
}

static inline sxVec3d_t HScale( const sxVec3d_t& a, const double s )
{
	return HV( a.x * s, a.y * s, a.z * s );
}

static inline double HDot( const sxVec3d_t& a, const sxVec3d_t& b )
{
	return ( ( a.x * b.x ) + ( a.y * b.y ) ) + ( a.z * b.z );
}

static inline sxVec3d_t HCross( const sxVec3d_t& a, const sxVec3d_t& b )
{
	return HV( a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x );
}

static inline double HAbs( const double v )
{
	return ( v < 0.0 ) ? -v : v;
}

static inline double HMax( const double a, const double b )
{
	return ( a > b ) ? a : b;
}

static inline bool HFiniteF( const float v )
{
	uint32 bits;
	memcpy( &bits, &v, sizeof( bits ) );
	return ( bits & 0x7F800000U ) != 0x7F800000U;
}

static inline bool HFiniteD( const double v )
{
	uint64 bits;
	memcpy( &bits, &v, sizeof( bits ) );
	return ( bits & 0x7FF0000000000000ULL ) != 0x7FF0000000000000ULL;
}

static inline float HCanon( const float v )
{
	return ( v == 0.0f ) ? 0.0f : v;
}

// Rotation basis images (rows of idQuat::ToMat3) in binary64.
static void HQuatBasis( const idQuat& q, sxVec3d_t basis[3] )
{
	const double x = q.x;
	const double y = q.y;
	const double z = q.z;
	const double w = q.w;
	const double x2 = x + x;
	const double y2 = y + y;
	const double z2 = z + z;
	const double xx = x * x2;
	const double xy = x * y2;
	const double xz = x * z2;
	const double yy = y * y2;
	const double yz = y * z2;
	const double zz = z * z2;
	const double wx = w * x2;
	const double wy = w * y2;
	const double wz = w * z2;
	basis[0] = HV( 1.0 - ( yy + zz ), xy - wz, xz + wy );
	basis[1] = HV( xy + wz, 1.0 - ( xx + zz ), yz - wx );
	basis[2] = HV( xz - wy, yz + wx, 1.0 - ( xx + yy ) );
}

// Inverse of HQuatBasis (Shepperd), normalized with the deterministic root.
static bool HBasisQuat( const sxVec3d_t r[3], idQuat& out )
{
	const double m00 = r[0].x, m01 = r[0].y, m02 = r[0].z;
	const double m10 = r[1].x, m11 = r[1].y, m12 = r[1].z;
	const double m20 = r[2].x, m21 = r[2].y, m22 = r[2].z;
	const double t = ( m00 + m11 ) + m22;
	double x, y, z, w;
	if( t > 0.0 )
	{
		const double s = 2.0 * SX_SqrtD( t + 1.0 );
		w = 0.25 * s;
		x = ( m21 - m12 ) / s;
		y = ( m02 - m20 ) / s;
		z = ( m10 - m01 ) / s;
	}
	else if( m00 >= m11 && m00 >= m22 )
	{
		const double s = 2.0 * SX_SqrtD( ( ( 1.0 + m00 ) - m11 ) - m22 );
		x = 0.25 * s;
		w = ( m21 - m12 ) / s;
		y = ( m01 + m10 ) / s;
		z = ( m02 + m20 ) / s;
	}
	else if( m11 >= m22 )
	{
		const double s = 2.0 * SX_SqrtD( ( ( 1.0 + m11 ) - m00 ) - m22 );
		y = 0.25 * s;
		w = ( m02 - m20 ) / s;
		x = ( m01 + m10 ) / s;
		z = ( m12 + m21 ) / s;
	}
	else
	{
		const double s = 2.0 * SX_SqrtD( ( ( 1.0 + m22 ) - m00 ) - m11 );
		z = 0.25 * s;
		w = ( m10 - m01 ) / s;
		x = ( m02 + m20 ) / s;
		y = ( m12 + m21 ) / s;
	}
	const idQuat q( ( float )x, ( float )y, ( float )z, ( float )w );
	return SX_NormalizeQuat( q, out );
}

static void HSetPose( sxPose_t& pose, const double ox, const double oy, const double oz )
{
	pose.position.x = HCanon( ( float )ox );
	pose.position.y = HCanon( ( float )oy );
	pose.position.z = HCanon( ( float )oz );
	pose.orientation.x = 0.0f;
	pose.orientation.y = 0.0f;
	pose.orientation.z = 0.0f;
	pose.orientation.w = 1.0f;
}

// Least binary32 enclosing max|v| + radius about the piece origin.
static float HBoundRadius( const sxHull_t& h )
{
	double maxSqr = 0.0;
	for( uint32 i = 0; i < h.numVerts; i++ )
	{
		const sxVec3d_t v = HV( h.x[i], h.y[i], h.z[i] );
		const double d = HDot( v, v );
		maxSqr = HMax( maxSqr, d );
	}
	const double r = SX_SqrtD( maxSqr );
	const double padded = r + r * ( 4.0 * SX_HULL_EPS );
	return SX_RoundUpF32( padded + ( double )h.radius );
}

static void HCentroid( sxHull_t& h )
{
	double sx = 0.0;
	double sy = 0.0;
	double sz = 0.0;
	for( uint32 i = 0; i < h.numVerts; i++ )
	{
		sx += ( double )h.x[i];
		sy += ( double )h.y[i];
		sz += ( double )h.z[i];
	}
	const double inv = ( double )h.numVerts;
	h.centroid.x = HCanon( ( float )( sx / inv ) );
	h.centroid.y = HCanon( ( float )( sy / inv ) );
	h.centroid.z = HCanon( ( float )( sz / inv ) );
}

/*
================
HBuildSolid

Closed convex shell from stored vertices and face loops (§4.1 items 4-7). Loops are
oriented away from the vertex mean and rotated to their least vertex ID.
================
*/
static sxStatus_t HBuildSolid( const float* vx, const float* vy, const float* vz, const uint32 numVerts, const uint32* loopCounts,
							   const uint32 numFaces, const uint32* loopVerts, const double tau, sxHull_t& h )
{
	memset( ( void* )&h, 0, sizeof( h ) );
	if( numVerts > SX_MAX_HULL_VERTS || numFaces > SX_MAX_HULL_FACES )
	{
		return SX_CAPACITY;
	}
	if( numVerts < 4U || numFaces < 4U || loopCounts == NULL || loopVerts == NULL )
	{
		return SX_INVALID_ARGUMENT;
	}
	uint64 total = 0;
	for( uint32 f = 0; f < numFaces; f++ )
	{
		if( loopCounts[f] > SX_MAX_HULL_VERTS )
		{
			return SX_CAPACITY;
		}
		if( loopCounts[f] < 3U )
		{
			return SX_INVALID_ARGUMENT;
		}
		total += loopCounts[f];
	}
	if( total > SX_MAX_HULL_LOOPS )
	{
		return SX_CAPACITY;
	}
	for( uint64 i = 0; i < total; i++ )
	{
		if( loopVerts[i] >= numVerts )
		{
			return SX_INVALID_ARGUMENT;
		}
	}

	h.kind = SX_HULL_SOLID;
	h.numVerts = ( uint16 )numVerts;
	for( uint32 i = 0; i < numVerts; i++ )
	{
		if( !HFiniteF( vx[i] ) || !HFiniteF( vy[i] ) || !HFiniteF( vz[i] ) )
		{
			return SX_INVALID_ARGUMENT;
		}
		h.x[i] = HCanon( vx[i] );
		h.y[i] = HCanon( vy[i] );
		h.z[i] = HCanon( vz[i] );
	}
	HCentroid( h );
	const sxVec3d_t c = HV( h.centroid );

	uint8 dirFace[SX_MAX_HULL_VERTS][SX_MAX_HULL_VERTS];
	memset( dirFace, 0xFF, sizeof( dirFace ) );

	uint32 offset = 0;
	for( uint32 f = 0; f < numFaces; f++ )
	{
		const uint32 n = loopCounts[f];
		uint32 loop[SX_MAX_HULL_VERTS];
		for( uint32 i = 0; i < n; i++ )
		{
			loop[i] = loopVerts[offset + i];
			for( uint32 j = 0; j < i; j++ )
			{
				if( loop[j] == loop[i] )
				{
					return SX_INVALID_ARGUMENT;
				}
			}
		}
		// Newell area vector and loop mean
		sxVec3d_t area = HV( 0.0, 0.0, 0.0 );
		sxVec3d_t mean = HV( 0.0, 0.0, 0.0 );
		for( uint32 i = 0; i < n; i++ )
		{
			const sxVec3d_t a = HV( h.x[loop[i]], h.y[loop[i]], h.z[loop[i]] );
			const uint32 nb = loop[( i + 1 ) % n];
			const sxVec3d_t b = HV( h.x[nb], h.y[nb], h.z[nb] );
			area.x += ( a.y - b.y ) * ( a.z + b.z );
			area.y += ( a.z - b.z ) * ( a.x + b.x );
			area.z += ( a.x - b.x ) * ( a.y + b.y );
			mean = HAdd( mean, a );
		}
		mean = HScale( mean, 1.0 / ( double )n );
		const double areaSqr = HDot( area, area );
		if( !( areaSqr > 0.0 ) || !HFiniteD( areaSqr ) )
		{
			return SX_INVALID_ARGUMENT;
		}
		if( HDot( area, HSub( mean, c ) ) < 0.0 )
		{
			for( uint32 i = 0; i < n / 2; i++ )
			{
				const uint32 t = loop[i];
				loop[i] = loop[n - 1 - i];
				loop[n - 1 - i] = t;
			}
			area = HScale( area, -1.0 );
		}
		uint32 least = 0;
		for( uint32 i = 1; i < n; i++ )
		{
			least = ( loop[i] < loop[least] ) ? i : least;
		}
		uint32 rotated[SX_MAX_HULL_VERTS];
		for( uint32 i = 0; i < n; i++ )
		{
			rotated[i] = loop[( least + i ) % n];
		}

		const sxVec3d_t nd = HScale( area, 1.0 / SX_SqrtD( areaSqr ) );
		const float nx = HCanon( ( float )nd.x );
		const float ny = HCanon( ( float )nd.y );
		const float nz = HCanon( ( float )nd.z );
		const sxVec3d_t ns = HV( nx, ny, nz );

		// conservative upward plane distance from the face's own vertices
		double dMax = -1e300;
		for( uint32 i = 0; i < n; i++ )
		{
			const uint32 v = rotated[i];
			const double px = ( double )nx * h.x[v];
			const double py = ( double )ny * h.y[v];
			const double pz = ( double )nz * h.z[v];
			const double d = ( px + py ) + pz;
			const double err = ( ( HAbs( px ) + HAbs( py ) ) + HAbs( pz ) ) * ( 2.0 * SX_HULL_EPS );
			dMax = HMax( dMax, d + err );
		}
		const float dStored = HCanon( SX_RoundUpF32( dMax ) );
		for( uint32 v = 0; v < numVerts; v++ )
		{
			const double s = HDot( ns, HV( h.x[v], h.y[v], h.z[v] ) ) - ( double )dStored;
			if( s > tau )
			{
				return SX_UNSUPPORTED;
			}
		}
		for( uint32 i = 0; i < n; i++ )
		{
			const uint32 v = rotated[i];
			const double s = ( double )dStored - HDot( ns, HV( h.x[v], h.y[v], h.z[v] ) );
			if( s > tau )
			{
				return SX_INVALID_ARGUMENT;
			}
		}
		// strictly convex, simple projected order: every other loop vertex strictly left of every side
		for( uint32 i = 0; i < n; i++ )
		{
			const uint32 va = rotated[i];
			const uint32 vb = rotated[( i + 1 ) % n];
			const sxVec3d_t a = HV( h.x[va], h.y[va], h.z[va] );
			const sxVec3d_t e = HSub( HV( h.x[vb], h.y[vb], h.z[vb] ), a );
			for( uint32 j = 0; j < n; j++ )
			{
				if( j == i || j == ( i + 1 ) % n )
				{
					continue;
				}
				const uint32 vq = rotated[j];
				const double side = HDot( HCross( e, HSub( HV( h.x[vq], h.y[vq], h.z[vq] ), a ) ), nd );
				if( !( side > 0.0 ) )
				{
					return SX_INVALID_ARGUMENT;
				}
			}
		}
		h.plane[f][0] = nx;
		h.plane[f][1] = ny;
		h.plane[f][2] = nz;
		h.plane[f][3] = dStored;
		h.faceFirst[f] = ( uint16 )offset;
		h.faceCount[f] = ( uint8 )n;
		for( uint32 i = 0; i < n; i++ )
		{
			h.faceVerts[offset + i] = ( uint8 )rotated[i];
			const uint32 a = rotated[i];
			const uint32 b = rotated[( i + 1 ) % n];
			if( dirFace[a][b] != 0xFF )
			{
				return SX_INVALID_ARGUMENT;
			}
			dirFace[a][b] = ( uint8 )f;
		}
		offset += n;
	}
	h.numFaces = ( uint16 )numFaces;
	h.numLoop = ( uint16 )offset;

	// edges by sorted (min,max); each undirected edge used exactly once per direction
	uint32 numEdges = 0;
	uint32 degree[SX_MAX_HULL_VERTS];
	memset( degree, 0, sizeof( degree ) );
	for( uint32 a = 0; a < numVerts; a++ )
	{
		for( uint32 b = a + 1; b < numVerts; b++ )
		{
			const bool ab = dirFace[a][b] != 0xFF;
			const bool ba = dirFace[b][a] != 0xFF;
			if( ab != ba )
			{
				return SX_INVALID_ARGUMENT;
			}
			if( !ab )
			{
				continue;
			}
			if( numEdges >= SX_MAX_HULL_EDGES )
			{
				return SX_CAPACITY;
			}
			const uint8 f0 = dirFace[a][b];
			const uint8 f1 = dirFace[b][a];
			h.edgeVerts[numEdges][0] = ( uint8 )a;
			h.edgeVerts[numEdges][1] = ( uint8 )b;
			h.edgeFaces[numEdges][0] = ( f0 < f1 ) ? f0 : f1;
			h.edgeFaces[numEdges][1] = ( f0 < f1 ) ? f1 : f0;
			numEdges++;
			degree[a]++;
			degree[b]++;
		}
	}
	h.numEdges = ( uint16 )numEdges;
	if( ( int )numVerts - ( int )numEdges + ( int )numFaces != 2 )
	{
		return SX_INVALID_ARGUMENT;
	}
	// connected shell
	uint8 seen[SX_MAX_HULL_VERTS];
	uint8 stack[SX_MAX_HULL_VERTS];
	memset( seen, 0, sizeof( seen ) );
	uint32 top = 0;
	uint32 reached = 1;
	seen[0] = 1;
	stack[top++] = 0;
	while( top > 0 )
	{
		const uint32 v = stack[--top];
		for( uint32 w = 0; w < numVerts; w++ )
		{
			if( !seen[w] && dirFace[v][w] != 0xFF )
			{
				seen[w] = 1;
				stack[top++] = ( uint8 )w;
				reached++;
			}
		}
	}
	if( reached != numVerts )
	{
		return SX_INVALID_ARGUMENT;
	}
	// single cyclic face fan at each vertex
	for( uint32 v = 0; v < numVerts; v++ )
	{
		if( degree[v] < 3U )
		{
			return SX_INVALID_ARGUMENT;
		}
		uint32 w0 = 0;
		while( dirFace[v][w0] == 0xFF )
		{
			w0++;
		}
		uint32 w = w0;
		uint32 steps = 0;
		do
		{
			const uint32 f = dirFace[v][w];
			const uint32 first = h.faceFirst[f];
			const uint32 n = h.faceCount[f];
			uint32 pos = 0;
			while( h.faceVerts[first + pos] != v )
			{
				pos++;
			}
			w = h.faceVerts[first + ( pos + n - 1 ) % n];
			steps++;
		}
		while( w != w0 && steps <= degree[v] );
		if( steps != degree[v] )
		{
			return SX_INVALID_ARGUMENT;
		}
	}

	// conservative inscribed radius about the stored centroid from every supporting vertex triple
	double inner = 1e300;
	bool anyPlane = false;
	for( uint32 i = 0; i < numVerts; i++ )
	{
		const sxVec3d_t a = HV( h.x[i], h.y[i], h.z[i] );
		for( uint32 j = i + 1; j < numVerts; j++ )
		{
			const sxVec3d_t e = HSub( HV( h.x[j], h.y[j], h.z[j] ), a );
			for( uint32 k = j + 1; k < numVerts; k++ )
			{
				const sxVec3d_t g = HSub( HV( h.x[k], h.y[k], h.z[k] ), a );
				const sxVec3d_t hn = HCross( e, g );
				const double lenSqr = HDot( hn, hn );
				if( !( lenSqr > 1e-24 * HDot( e, e ) * HDot( g, g ) ) )
				{
					continue;
				}
				bool pos = false;
				bool neg = false;
				for( uint32 m = 0; m < numVerts && !( pos && neg ); m++ )
				{
					const double s = HDot( hn, HSub( HV( h.x[m], h.y[m], h.z[m] ), a ) );
					pos |= s > 0.0;
					neg |= s < 0.0;
				}
				if( pos == neg )
				{
					continue;
				}
				anyPlane = true;
				const double sc = HDot( hn, HSub( c, a ) );
				const double dist = ( neg ? -sc : sc ) / SX_SqrtD( lenSqr );
				inner = ( dist < inner ) ? dist : inner;
			}
		}
	}
	if( !anyPlane )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !( inner > 0.0 ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	h.innerRadius = SX_RoundDownF32( inner - inner * ( 4.0 * SX_HULL_EPS ) );
	if( !( h.innerRadius > 0.0f ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	h.radius = 0.0f;
	h.boundRadius = HBoundRadius( h );
	return HFiniteF( h.boundRadius ) ? SX_OK : SX_NUMERICAL_FAILURE;
}

/*
================
HBuildFlat

One oriented convex boundary in the chart plane z=0, vertex IDs as given, loop in the given order.
================
*/
static sxStatus_t HBuildFlat( const float* cx, const float* cy, const uint32 n, const uint32* loopIn, sxHull_t& h )
{
	memset( ( void* )&h, 0, sizeof( h ) );
	if( n > SX_MAX_HULL_VERTS )
	{
		return SX_CAPACITY;
	}
	if( n < 3U )
	{
		return SX_INVALID_ARGUMENT;
	}
	uint32 loop[SX_MAX_HULL_VERTS];
	for( uint32 i = 0; i < n; i++ )
	{
		if( loopIn[i] >= n || !HFiniteF( cx[loopIn[i]] ) || !HFiniteF( cy[loopIn[i]] ) )
		{
			return SX_INVALID_ARGUMENT;
		}
		loop[i] = loopIn[i];
		for( uint32 j = 0; j < i; j++ )
		{
			if( loop[j] == loop[i] )
			{
				return SX_INVALID_ARGUMENT;
			}
		}
	}
	double area = 0.0;
	for( uint32 i = 0; i < n; i++ )
	{
		const uint32 a = loop[i];
		const uint32 b = loop[( i + 1 ) % n];
		area += ( double )cx[a] * ( double )cy[b] - ( double )cx[b] * ( double )cy[a];
	}
	if( !( area != 0.0 ) || !HFiniteD( area ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( area < 0.0 )
	{
		for( uint32 i = 0; i < n / 2; i++ )
		{
			const uint32 t = loop[i];
			loop[i] = loop[n - 1 - i];
			loop[n - 1 - i] = t;
		}
	}
	for( uint32 i = 0; i < n; i++ )
	{
		const uint32 a = loop[i];
		const uint32 b = loop[( i + 1 ) % n];
		const double ex = ( double )cx[b] - ( double )cx[a];
		const double ey = ( double )cy[b] - ( double )cy[a];
		for( uint32 j = 0; j < n; j++ )
		{
			if( j == i || j == ( i + 1 ) % n )
			{
				continue;
			}
			const uint32 q = loop[j];
			const double side = ex * ( ( double )cy[q] - ( double )cy[a] ) - ey * ( ( double )cx[q] - ( double )cx[a] );
			if( !( side > 0.0 ) )
			{
				return SX_INVALID_ARGUMENT;
			}
		}
	}
	uint32 least = 0;
	for( uint32 i = 1; i < n; i++ )
	{
		least = ( loop[i] < loop[least] ) ? i : least;
	}
	h.kind = SX_HULL_FLAT;
	h.numVerts = ( uint16 )n;
	h.numFaces = 1;
	h.numEdges = ( uint16 )n;
	h.numLoop = ( uint16 )n;
	for( uint32 i = 0; i < n; i++ )
	{
		h.x[i] = HCanon( cx[i] );
		h.y[i] = HCanon( cy[i] );
		h.z[i] = 0.0f;
		h.faceVerts[i] = ( uint8 )loop[( least + i ) % n];
	}
	h.plane[0][0] = 0.0f;
	h.plane[0][1] = 0.0f;
	h.plane[0][2] = 1.0f;
	h.plane[0][3] = 0.0f;
	h.faceFirst[0] = 0;
	h.faceCount[0] = ( uint8 )n;
	// edges sorted by (min,max): insertion sort of the n boundary sides
	for( uint32 i = 0; i < n; i++ )
	{
		const uint8 a = h.faceVerts[i];
		const uint8 b = h.faceVerts[( i + 1 ) % n];
		const uint8 lo = ( a < b ) ? a : b;
		const uint8 hi = ( a < b ) ? b : a;
		uint32 k = i;
		while( k > 0 && ( h.edgeVerts[k - 1][0] > lo || ( h.edgeVerts[k - 1][0] == lo && h.edgeVerts[k - 1][1] > hi ) ) )
		{
			h.edgeVerts[k][0] = h.edgeVerts[k - 1][0];
			h.edgeVerts[k][1] = h.edgeVerts[k - 1][1];
			k--;
		}
		h.edgeVerts[k][0] = lo;
		h.edgeVerts[k][1] = hi;
	}
	for( uint32 i = 0; i < n; i++ )
	{
		h.edgeFaces[i][0] = 0;
		h.edgeFaces[i][1] = ( uint8 )SX_ABSENT_ID;
	}
	HCentroid( h );
	h.innerRadius = 0.0f;
	h.radius = 0.0f;
	h.boundRadius = HBoundRadius( h );
	return SX_OK;
}

/*
================
HFlatFromPoints

Chart (U0,V0,N) with the first loop vertex as origin; validated against the stored pose.
================
*/
static sxStatus_t HFlatFromPoints( const idVec3* pts, const uint32 n, const uint32* loop, const idVec3& normal, sxHull_t& out, sxPose_t& pose )
{
	memset( ( void* )&out, 0, sizeof( out ) );
	if( n > SX_MAX_HULL_VERTS )
	{
		return SX_CAPACITY;
	}
	if( n < 3U || pts == NULL )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !HFiniteF( normal.x ) || !HFiniteF( normal.y ) || !HFiniteF( normal.z ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	for( uint32 i = 0; i < n; i++ )
	{
		if( !HFiniteF( pts[i].x ) || !HFiniteF( pts[i].y ) || !HFiniteF( pts[i].z ) )
		{
			return SX_INVALID_ARGUMENT;
		}
	}
	const sxVec3d_t nRaw = HV( normal );
	const double nLenSqr = HDot( nRaw, nRaw );
	if( !( nLenSqr > 0.0 ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	const sxVec3d_t N = HScale( nRaw, 1.0 / SX_SqrtD( nLenSqr ) );
	const double ax = HAbs( N.x );
	const double ay = HAbs( N.y );
	const double az = HAbs( N.z );
	sxVec3d_t axis = HV( 1.0, 0.0, 0.0 );
	if( ay < ax && ay <= az )
	{
		axis = HV( 0.0, 1.0, 0.0 );
	}
	else if( az < ax && az < ay )
	{
		axis = HV( 0.0, 0.0, 1.0 );
	}
	const sxVec3d_t uRaw = HSub( axis, HScale( N, HDot( axis, N ) ) );
	const sxVec3d_t U = HScale( uRaw, 1.0 / SX_SqrtD( HDot( uRaw, uRaw ) ) );
	const sxVec3d_t V = HCross( N, U );
	sxVec3d_t basis[3] = { U, V, N };
	idQuat q;
	if( !HBasisQuat( basis, q ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	const idVec3 p0 = pts[loop[0]];
	pose.position.x = HCanon( p0.x );
	pose.position.y = HCanon( p0.y );
	pose.position.z = HCanon( p0.z );
	pose.orientation = q;
	sxVec3d_t stored[3];
	HQuatBasis( q, stored );

	double L = 1.0;
	for( uint32 i = 0; i < n; i++ )
	{
		const sxVec3d_t d = HSub( HV( pts[i] ), HV( p0 ) );
		L = HMax( L, HMax( HAbs( d.x ), HMax( HAbs( d.y ), HAbs( d.z ) ) ) );
	}
	const double tau = SX_HULL_TAU_SCALE * L;
	float cx[SX_MAX_HULL_VERTS];
	float cy[SX_MAX_HULL_VERTS];
	for( uint32 i = 0; i < n; i++ )
	{
		const sxVec3d_t d = HSub( HV( pts[i] ), HV( p0 ) );
		cx[i] = HCanon( ( float )HDot( d, stored[0] ) );
		cy[i] = HCanon( ( float )HDot( d, stored[1] ) );
		if( HAbs( HDot( d, stored[2] ) ) > tau )
		{
			return SX_INVALID_ARGUMENT;
		}
		const sxVec3d_t r = HAdd( HScale( stored[0], cx[i] ), HScale( stored[1], cy[i] ) );
		const sxVec3d_t err = HSub( r, d );
		if( HDot( err, err ) > tau * tau )
		{
			return SX_NUMERICAL_FAILURE;
		}
	}
	return HBuildFlat( cx, cy, n, loop, out );
}

/*
===============================================================================
	Exact determinant signs on binary32 coefficients (§4.2 item 3). Each float is
	M*2^E with |M| < 2^24; products of four mantissas fit in 128 bits and are added
	into a 1280-bit two's-complement accumulator at their relative exponent.
===============================================================================
*/
static const uint32 SX_EXACT_LIMBS = 40U;

struct sxExactAcc_t
{
	uint32	limb[SX_EXACT_LIMBS];
};

static inline void HSplitFloat( const float f, int64& mant, int& expo )
{
	uint32 bits;
	memcpy( &bits, &f, sizeof( bits ) );
	const uint32 e = ( bits >> 23 ) & 0xFFU;
	int64 m = ( int64 )( bits & 0x7FFFFFU );
	if( e == 0U )
	{
		expo = -149;
	}
	else
	{
		m |= 0x800000LL;
		expo = ( int )e - 150;
	}
	mant = ( bits & 0x80000000U ) ? -m : m;
}

static void HExactAddMag128( sxExactAcc_t& acc, const bool neg, const uint32 mag[4], const uint32 shift )
{
	const uint32 word = shift >> 5;
	const uint32 bitShift = shift & 31U;
	uint32 shifted[5] = {};
	if( bitShift == 0U )
	{
		shifted[0] = mag[0];
		shifted[1] = mag[1];
		shifted[2] = mag[2];
		shifted[3] = mag[3];
	}
	else
	{
		uint32 hi = 0U;
		for( int i = 0; i < 4; i++ )
		{
			shifted[i] = ( mag[i] << bitShift ) | hi;
			hi = mag[i] >> ( 32U - bitShift );
		}
		shifted[4] = hi;
	}

	uint64 carry = 0ULL;
	for( uint32 i = word; i < SX_EXACT_LIMBS; i++ )
	{
		const uint32 k = i - word;
		const uint64 chunk = ( k < 5U ) ? ( uint64 )shifted[k] : 0ULL;
		if( !neg )
		{
			const uint64 sum = ( uint64 )acc.limb[i] + chunk + carry;
			acc.limb[i] = ( uint32 )sum;
			carry = sum >> 32;
		}
		else
		{
			const uint64 sub = chunk + carry;
			const uint64 cur = acc.limb[i];
			acc.limb[i] = ( uint32 )( cur - sub );
			carry = ( cur < sub ) ? 1ULL : 0ULL;
		}
		if( ( k >= 5U ) && ( carry == 0ULL ) )
		{
			break;
		}
	}
}

static bool HExactMulFactors( const int initSign, const int64* factors, const int nFactors, bool& outNeg, uint32 outMag[4] )
{
	outNeg = ( initSign < 0 );
	outMag[0] = 1U;
	outMag[1] = 0U;
	outMag[2] = 0U;
	outMag[3] = 0U;
	for( int f = 0; f < nFactors; f++ )
	{
		const int64 v = factors[f];
		if( v == 0 )
		{
			return false;
		}
		uint32 u = 0U;
		if( v < 0 )
		{
			outNeg = !outNeg;
			u = ( uint32 )( -v );
		}
		else
		{
			u = ( uint32 )v;
		}
		uint64 carry = 0ULL;
		for( int i = 0; i < 4; i++ )
		{
			const uint64 prod = ( uint64 )outMag[i] * ( uint64 )u + carry;
			outMag[i] = ( uint32 )prod;
			carry = prod >> 32;
		}
	}
	return true;
}

static int HExactSign( const sxExactAcc_t& acc )
{
	if( acc.limb[SX_EXACT_LIMBS - 1] & 0x80000000U )
	{
		return -1;
	}
	for( uint32 i = 0; i < SX_EXACT_LIMBS; i++ )
	{
		if( acc.limb[i] != 0U )
		{
			return 1;
		}
	}
	return 0;
}

static int HExactDet3( const float m[3][3] )
{
	static const int perm[6][3] = { { 0, 1, 2 }, { 1, 2, 0 }, { 2, 0, 1 }, { 0, 2, 1 }, { 2, 1, 0 }, { 1, 0, 2 } };
	sxExactAcc_t acc;
	memset( &acc, 0, sizeof( acc ) );
	for( int p = 0; p < 6; p++ )
	{
		int64 factors[3];
		int expo = 0;
		for( int r = 0; r < 3; r++ )
		{
			int e = 0;
			HSplitFloat( m[r][perm[p][r]], factors[r], e );
			expo += e;
		}
		bool neg = false;
		uint32 mag[4];
		if( HExactMulFactors( ( p < 3 ) ? 1 : -1, factors, 3, neg, mag ) )
		{
			HExactAddMag128( acc, neg, mag, ( uint32 )( expo + 447 ) );
		}
	}
	return HExactSign( acc );
}

static int HExactDet4( const float m[4][4] )
{
	sxExactAcc_t acc;
	memset( &acc, 0, sizeof( acc ) );
	int idx[4] = { 0, 1, 2, 3 };
	// Heap's algorithm visits all 24 permutations; parity flips on every swap.
	int cnt[4] = { 0, 0, 0, 0 };
	int parity = 1;
	for( ; ; )
	{
		int64 factors[4];
		int expo = 0;
		for( int r = 0; r < 4; r++ )
		{
			int e = 0;
			HSplitFloat( m[r][idx[r]], factors[r], e );
			expo += e;
		}
		bool neg = false;
		uint32 mag[4];
		if( HExactMulFactors( parity, factors, 4, neg, mag ) )
		{
			HExactAddMag128( acc, neg, mag, ( uint32 )( expo + 596 ) );
		}
		int i = 1;
		while( i < 4 && cnt[i] >= i )
		{
			cnt[i] = 0;
			i++;
		}
		if( i >= 4 )
		{
			break;
		}
		const int j = ( i & 1 ) ? cnt[i] : 0;
		const int t = idx[i];
		idx[i] = idx[j];
		idx[j] = t;
		parity = -parity;
		cnt[i]++;
	}
	return HExactSign( acc );
}

struct sxPlaneIn_t
{
	float		m[3];
	float		negH;
	sxVec3d_t	md;
	double		q;		// local distance h - m.O
	double		len;	// |m|
};

static void HLoadPlane( const idPlane& p, const sxVec3d_t& origin, sxPlaneIn_t& out )
{
	const idVec3 n = p.Normal();
	out.m[0] = n.x;
	out.m[1] = n.y;
	out.m[2] = n.z;
	out.negH = -p.Dist();
	out.md = HV( n );
	out.q = ( double )p.Dist() - HDot( out.md, origin );
	out.len = SX_SqrtD( HDot( out.md, out.md ) );
}

// sign( m_l . X - h_l ) for X the intersection of planes i,j,k.
static int HExactSide( const sxPlaneIn_t& pi, const sxPlaneIn_t& pj, const sxPlaneIn_t& pk, const sxPlaneIn_t& pl )
{
	const float m3[3][3] = { { pi.m[0], pi.m[1], pi.m[2] }, { pj.m[0], pj.m[1], pj.m[2] }, { pk.m[0], pk.m[1], pk.m[2] } };
	const int d0 = HExactDet3( m3 );
	if( d0 == 0 )
	{
		return 0;
	}
	const float m4[4][4] =
	{
		{ pi.m[0], pi.m[1], pi.m[2], pi.negH },
		{ pj.m[0], pj.m[1], pj.m[2], pj.negH },
		{ pk.m[0], pk.m[1], pk.m[2], pk.negH },
		{ pl.m[0], pl.m[1], pl.m[2], pl.negH }
	};
	return HExactDet4( m4 ) * d0;
}

static int HDet3Sign( const sxPlaneIn_t& a, const sxPlaneIn_t& b, const sxPlaneIn_t& c )
{
	const double v = HDot( a.md, HCross( b.md, c.md ) );
	const double err = 1e-14 * ( ( a.len * b.len ) * c.len );
	if( v > err )
	{
		return 1;
	}
	if( v < -err )
	{
		return -1;
	}
	const float m3[3][3] = { { a.m[0], a.m[1], a.m[2] }, { b.m[0], b.m[1], b.m[2] }, { c.m[0], c.m[1], c.m[2] } };
	return HExactDet3( m3 );
}

static bool HSamePlane( const idPlane& a, const idPlane& b )
{
	const idVec3 na = a.Normal();
	const idVec3 nb = b.Normal();
	const double ax = na.x, ay = na.y, az = na.z, ah = a.Dist();
	const double bx = nb.x, by = nb.y, bz = nb.z, bh = b.Dist();
	if( ay * bz != az * by || az * bx != ax * bz || ax * by != ay * bx )
	{
		return false;
	}
	if( ( ( ax * bx + ay * by ) + az * bz ) <= 0.0 )
	{
		return false;
	}
	return ( ah * bx == bh * ax ) && ( ah * by == bh * ay ) && ( ah * bz == bh * az );
}

struct sxBrushVert_t
{
	sxVec3d_t	xd;
	float		xf[3];
	uint32		tri[3];
};

static int HLexCompare( const float* a, const float* b )
{
	for( int k = 0; k < 3; k++ )
	{
		if( a[k] != b[k] )
		{
			return ( a[k] < b[k] ) ? -1 : 1;
		}
	}
	return 0;
}

/*
===============================================================================
	Public entry points
===============================================================================
*/

sxStatus_t SX_HullFromPolyhedron( const idVec3* verts, uint32 numVerts, const uint32* loopCounts, uint32 numFaces, const uint32* loopVerts, sxHull_t& out )
{
	sxFpScope_t fp;
	memset( ( void* )&out, 0, sizeof( out ) );
	if( verts == NULL )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( numVerts > SX_MAX_HULL_VERTS )
	{
		return SX_CAPACITY;
	}
	float vx[SX_MAX_HULL_VERTS];
	float vy[SX_MAX_HULL_VERTS];
	float vz[SX_MAX_HULL_VERTS];
	double L = 1.0;
	for( uint32 i = 0; i < numVerts; i++ )
	{
		vx[i] = verts[i].x;
		vy[i] = verts[i].y;
		vz[i] = verts[i].z;
		L = HMax( L, HMax( HAbs( vx[i] ), HMax( HAbs( vy[i] ), HAbs( vz[i] ) ) ) );
	}
	const sxStatus_t st = HBuildSolid( vx, vy, vz, numVerts, loopCounts, numFaces, loopVerts, SX_HULL_TAU_SCALE * L, out );
	if( st != SX_OK )
	{
		memset( ( void* )&out, 0, sizeof( out ) );
	}
	return st;
}

sxStatus_t SX_HullFromBall( float radius, sxHull_t& out )
{
	memset( ( void* )&out, 0, sizeof( out ) );
	if( !HFiniteF( radius ) || !( radius > 0.0f ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	out.kind = SX_HULL_BALL;
	out.numVerts = 1;
	out.x[0] = 0.0f;
	out.y[0] = 0.0f;
	out.z[0] = 0.0f;
	out.centroid.x = 0.0f;
	out.centroid.y = 0.0f;
	out.centroid.z = 0.0f;
	out.innerRadius = radius;
	out.boundRadius = radius;
	out.radius = radius;
	return SX_OK;
}

sxStatus_t SX_HullFromWinding( const idVec3* points, uint32 count, const idVec3& frontNormal, sxHull_t& out, sxPose_t& outPieceToShape )
{
	sxFpScope_t fp;
	memset( ( void* )&out, 0, sizeof( out ) );
	if( count > SX_MAX_HULL_VERTS )
	{
		return SX_CAPACITY;
	}
	if( points == NULL || count < 3U )
	{
		return SX_INVALID_ARGUMENT;
	}
	uint32 loop[SX_MAX_HULL_VERTS];
	for( uint32 i = 0; i < count; i++ )
	{
		loop[i] = i;
	}
	sxPose_t pose;
	const sxStatus_t st = HFlatFromPoints( points, count, loop, frontNormal, out, pose );
	if( st != SX_OK )
	{
		memset( ( void* )&out, 0, sizeof( out ) );
		return st;
	}
	outPieceToShape = pose;
	return SX_OK;
}

// Decodes a signed-edge polygon loop (§4.1 trace adapter). successor selects the directed chain walk.
static sxStatus_t HDecodeTraceLoop( const idTraceModel& trm, const int poly, const bool successor, uint32* loop, uint32& count )
{
	const traceModelPoly_t& p = trm.polys[poly];
	if( p.numEdges < 3 || p.numEdges > MAX_TRACEMODEL_POLYEDGES )
	{
		return SX_INVALID_ARGUMENT;
	}
	const int n = p.numEdges;
	uint32 starts[MAX_TRACEMODEL_POLYEDGES];
	uint32 ends[MAX_TRACEMODEL_POLYEDGES];
	for( int j = 0; j < n; j++ )
	{
		const int s = p.edges[j];
		if( s == 0 || s < -trm.numEdges || s > trm.numEdges )
		{
			return SX_INVALID_ARGUMENT;
		}
		const traceModelEdge_t& e = trm.edges[( s < 0 ) ? -s : s];
		const int a = e.v[( s < 0 ) ? 1 : 0];
		const int b = e.v[( s > 0 ) ? 1 : 0];
		if( a < 0 || a >= trm.numVerts || b < 0 || b >= trm.numVerts )
		{
			return SX_INVALID_ARGUMENT;
		}
		starts[j] = ( uint32 )a;
		ends[j] = ( uint32 )b;
	}
	if( !successor )
	{
		for( int j = 0; j < n; j++ )
		{
			if( ends[j] != starts[( j + 1 ) % n] )
			{
				return SX_INVALID_ARGUMENT;
			}
			loop[j] = starts[j];
		}
		count = ( uint32 )n;
		return SX_OK;
	}
	int cur = 0;
	for( int j = 1; j < n; j++ )
	{
		cur = ( starts[j] < starts[cur] ) ? j : cur;
	}
	uint32 used = 0;
	for( int step = 0; step < n; step++ )
	{
		loop[step] = starts[cur];
		used |= 1U << cur;
		if( step == n - 1 )
		{
			break;
		}
		int next = -1;
		for( int j = 0; j < n; j++ )
		{
			if( starts[j] == ends[cur] )
			{
				if( next >= 0 )
				{
					return SX_INVALID_ARGUMENT;
				}
				next = j;
			}
		}
		if( next < 0 || ( used & ( 1U << next ) ) )
		{
			return SX_INVALID_ARGUMENT;
		}
		cur = next;
	}
	if( ends[cur] != loop[0] )
	{
		return SX_INVALID_ARGUMENT;
	}
	count = ( uint32 )n;
	return SX_OK;
}

sxStatus_t SX_HullFromTraceModel( const idTraceModel& trm, sxHull_t& out, sxPose_t& outPieceToShape )
{
	sxFpScope_t fp;
	memset( ( void* )&out, 0, sizeof( out ) );
	if( trm.type <= TRM_INVALID || trm.type > TRM_CUSTOM )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( trm.numVerts < 1 || trm.numVerts > MAX_TRACEMODEL_VERTS || trm.numEdges < 1 || trm.numEdges > MAX_TRACEMODEL_EDGES
			|| trm.numPolys < 1 || trm.numPolys > MAX_TRACEMODEL_POLYS )
	{
		return SX_INVALID_ARGUMENT;
	}
	for( int i = 0; i < trm.numVerts; i++ )
	{
		if( !HFiniteF( trm.verts[i].x ) || !HFiniteF( trm.verts[i].y ) || !HFiniteF( trm.verts[i].z ) )
		{
			return SX_INVALID_ARGUMENT;
		}
	}
	uint32 loops[MAX_TRACEMODEL_POLYS * MAX_TRACEMODEL_POLYEDGES];
	uint32 counts[MAX_TRACEMODEL_POLYS];
	uint32 total = 0;
	const bool successor = ( trm.type == TRM_POLYGONVOLUME );
	for( int f = 0; f < trm.numPolys; f++ )
	{
		const sxStatus_t st = HDecodeTraceLoop( trm, f, successor, &loops[total], counts[f] );
		if( st != SX_OK )
		{
			return st;
		}
		total += counts[f];
	}

	if( trm.type == TRM_POLYGON )
	{
		if( trm.numPolys != 2 || counts[0] != counts[1] || counts[0] != ( uint32 )trm.numVerts )
		{
			return SX_INVALID_ARGUMENT;
		}
		const uint32 n = counts[0];
		const uint32* front = &loops[0];
		const uint32* back = &loops[n];
		uint32 p = 0;
		while( p < n && back[p] != front[0] )
		{
			p++;
		}
		if( p == n )
		{
			return SX_INVALID_ARGUMENT;
		}
		for( uint32 i = 0; i < n; i++ )
		{
			if( back[( p + i ) % n] != front[( n - i ) % n] )
			{
				return SX_INVALID_ARGUMENT;
			}
		}
		idVec3 pts[MAX_TRACEMODEL_VERTS];
		for( uint32 i = 0; i < n; i++ )
		{
			pts[i] = trm.verts[i];
		}
		sxPose_t pose;
		const sxStatus_t st = HFlatFromPoints( pts, n, front, trm.polys[0].normal, out, pose );
		if( st != SX_OK )
		{
			memset( ( void* )&out, 0, sizeof( out ) );
			return st;
		}
		outPieceToShape = pose;
		return SX_OK;
	}

	double lo[3] = { 1e300, 1e300, 1e300 };
	double hi[3] = { -1e300, -1e300, -1e300 };
	for( int i = 0; i < trm.numVerts; i++ )
	{
		for( int k = 0; k < 3; k++ )
		{
			const double v = trm.verts[i][k];
			lo[k] = ( v < lo[k] ) ? v : lo[k];
			hi[k] = ( v > hi[k] ) ? v : hi[k];
		}
	}
	float origin[3];
	double L = 1.0;
	for( int k = 0; k < 3; k++ )
	{
		origin[k] = HCanon( ( float )( 0.5 * ( lo[k] + hi[k] ) ) );
		L = HMax( L, HMax( HAbs( lo[k] - origin[k] ), HAbs( hi[k] - origin[k] ) ) );
	}
	float vx[MAX_TRACEMODEL_VERTS];
	float vy[MAX_TRACEMODEL_VERTS];
	float vz[MAX_TRACEMODEL_VERTS];
	for( int i = 0; i < trm.numVerts; i++ )
	{
		vx[i] = ( float )( ( double )trm.verts[i].x - origin[0] );
		vy[i] = ( float )( ( double )trm.verts[i].y - origin[1] );
		vz[i] = ( float )( ( double )trm.verts[i].z - origin[2] );
	}
	const sxStatus_t st = HBuildSolid( vx, vy, vz, ( uint32 )trm.numVerts, counts, ( uint32 )trm.numPolys, loops, SX_HULL_TAU_SCALE * L, out );
	if( st != SX_OK )
	{
		memset( ( void* )&out, 0, sizeof( out ) );
		return st;
	}
	HSetPose( outPieceToShape, origin[0], origin[1], origin[2] );
	return SX_OK;
}

/*
================
SX_HullFromPlanes

SXR-16 streaming triple enumeration over the distinct inequalities with exact
fallback on every ambiguous incidence decision (§4.2).
================
*/
sxStatus_t SX_HullFromPlanes( const idPlane* planes, uint32 numPlanes, const sxBounds_t& bounds, sxHull_t& out, sxPose_t& outPieceToShape )
{
	sxFpScope_t fp;
	memset( ( void* )&out, 0, sizeof( out ) );
	if( planes == NULL || numPlanes < 4U )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( numPlanes > SX_HULL_MAX_RAW_PLANES )
	{
		return SX_CAPACITY;
	}
	float origin[3];
	double L = 1.0;
	for( int k = 0; k < 3; k++ )
	{
		const float b0 = bounds[0][k];
		const float b1 = bounds[1][k];
		if( !HFiniteF( b0 ) || !HFiniteF( b1 ) || b0 > b1 )
		{
			return SX_INVALID_ARGUMENT;
		}
		origin[k] = HCanon( ( float )( 0.5 * ( ( double )b0 + ( double )b1 ) ) );
		L = HMax( L, HMax( HAbs( ( double )b0 - origin[k] ), HAbs( ( double )b1 - origin[k] ) ) );
	}
	const double tau = SX_HULL_TAU_SCALE * L;
	const sxVec3d_t O = HV( origin[0], origin[1], origin[2] );

	// distinct inequalities: a positively proportional later copy carries no new meaning
	uint8 dupBits[SX_HULL_MAX_RAW_PLANES / 8];
	memset( dupBits, 0, sizeof( dupBits ) );
	for( uint32 i = 0; i < numPlanes; i++ )
	{
		const idVec3 n = planes[i].Normal();
		const float d = planes[i].Dist();
		if( !HFiniteF( n.x ) || !HFiniteF( n.y ) || !HFiniteF( n.z ) || !HFiniteF( d ) )
		{
			return SX_INVALID_ARGUMENT;
		}
		if( n.x == 0.0f && n.y == 0.0f && n.z == 0.0f )
		{
			return SX_INVALID_ARGUMENT;
		}
		for( uint32 j = 0; j < i; j++ )
		{
			if( !( dupBits[j >> 3] & ( 1U << ( j & 7U ) ) ) && HSamePlane( planes[i], planes[j] ) )
			{
				dupBits[i >> 3] |= ( uint8 )( 1U << ( i & 7U ) );
				break;
			}
		}
	}
#define SX_PLANE_LIVE( idx ) ( ( dupBits[( idx ) >> 3] & ( 1U << ( ( idx ) & 7U ) ) ) == 0 )

	// boundedness: no nonzero recession direction along any pair of boundaries
	for( uint32 i = 0; i < numPlanes; i++ )
	{
		if( !SX_PLANE_LIVE( i ) )
		{
			continue;
		}
		sxPlaneIn_t pi;
		HLoadPlane( planes[i], O, pi );
		for( uint32 j = i + 1; j < numPlanes; j++ )
		{
			if( !SX_PLANE_LIVE( j ) )
			{
				continue;
			}
			sxPlaneIn_t pj;
			HLoadPlane( planes[j], O, pj );
			const sxVec3d_t r = HCross( pi.md, pj.md );
			if( r.x == 0.0 && r.y == 0.0 && r.z == 0.0 )
			{
				continue;
			}
			bool posOk = true;
			bool negOk = true;
			for( uint32 k = 0; k < numPlanes && ( posOk || negOk ); k++ )
			{
				if( !SX_PLANE_LIVE( k ) )
				{
					continue;
				}
				sxPlaneIn_t pk;
				HLoadPlane( planes[k], O, pk );
				const int s = HDet3Sign( pk, pi, pj );
				posOk &= ( s <= 0 );
				negOk &= ( s >= 0 );
			}
			if( posOk || negOk )
			{
				return SX_INVALID_ARGUMENT;
			}
		}
	}

	sxBrushVert_t reps[SX_MAX_HULL_VERTS];
	uint32 numReps = 0;
	bool rank3 = false;
	for( uint32 i = 0; i < numPlanes; i++ )
	{
		if( !SX_PLANE_LIVE( i ) )
		{
			continue;
		}
		sxPlaneIn_t pi;
		HLoadPlane( planes[i], O, pi );
		for( uint32 j = i + 1; j < numPlanes; j++ )
		{
			if( !SX_PLANE_LIVE( j ) )
			{
				continue;
			}
			sxPlaneIn_t pj;
			HLoadPlane( planes[j], O, pj );
			for( uint32 k = j + 1; k < numPlanes; k++ )
			{
				if( !SX_PLANE_LIVE( k ) )
				{
					continue;
				}
				sxPlaneIn_t pk;
				HLoadPlane( planes[k], O, pk );
				if( HDet3Sign( pi, pj, pk ) == 0 )
				{
					continue;
				}
				rank3 = true;
				const sxVec3d_t cjk = HCross( pj.md, pk.md );
				const sxVec3d_t cki = HCross( pk.md, pi.md );
				const sxVec3d_t cij = HCross( pi.md, pj.md );
				const double D0 = HDot( pi.md, cjk );
				const sxVec3d_t num = HAdd( HAdd( HScale( cjk, pi.q ), HScale( cki, pj.q ) ), HScale( cij, pk.q ) );
				const sxVec3d_t x = HScale( num, 1.0 / D0 );
				const bool finite = HFiniteD( x.x ) && HFiniteD( x.y ) && HFiniteD( x.z ) && D0 != 0.0;
				const double xMag = finite ? HMax( HAbs( x.x ), HMax( HAbs( x.y ), HAbs( x.z ) ) ) : 0.0;
				const double ex = finite ? 1e-13 * ( ( ( HAbs( pi.q ) * SX_SqrtD( HDot( cjk, cjk ) ) + HAbs( pj.q ) * SX_SqrtD( HDot( cki, cki ) ) )
											   + HAbs( pk.q ) * SX_SqrtD( HDot( cij, cij ) ) ) / HAbs( D0 ) + xMag ) : 0.0;
				bool inside = true;
				for( uint32 l = 0; l < numPlanes && inside; l++ )
				{
					if( l == i || l == j || l == k || !SX_PLANE_LIVE( l ) )
					{
						continue;
					}
					sxPlaneIn_t pl;
					HLoadPlane( planes[l], O, pl );
					if( finite )
					{
						const double r = ( HDot( pl.md, x ) - pl.q ) / pl.len;
						const double el = ex + 1e-15 * ( xMag + HAbs( pl.q ) / pl.len );
						if( r - el > tau )
						{
							inside = false;
							continue;
						}
						if( r + el < -tau )
						{
							continue;
						}
					}
					inside = HExactSide( pi, pj, pk, pl ) <= 0;
				}
				if( !inside )
				{
					continue;
				}
				if( !finite )
				{
					return SX_NUMERICAL_FAILURE;
				}
				float xf[3] = { HCanon( ( float )x.x ), HCanon( ( float )x.y ), HCanon( ( float )x.z ) };
				if( !HFiniteF( xf[0] ) || !HFiniteF( xf[1] ) || !HFiniteF( xf[2] ) )
				{
					return SX_NUMERICAL_FAILURE;
				}
				bool merged = false;
				for( uint32 r = 0; r < numReps && !merged; r++ )
				{
					const sxBrushVert_t& rep = reps[r];
					const double dm = HMax( HAbs( rep.xd.x - x.x ), HMax( HAbs( rep.xd.y - x.y ), HAbs( rep.xd.z - x.z ) ) );
					if( dm > tau && HLexCompare( rep.xf, xf ) != 0 )
					{
						continue;
					}
					bool same = true;
					for( int t = 0; t < 3 && same; t++ )
					{
						const uint32 pid = rep.tri[t];
						if( pid == i || pid == j || pid == k )
						{
							continue;
						}
						sxPlaneIn_t pr;
						HLoadPlane( planes[pid], O, pr );
						same = HExactSide( pi, pj, pk, pr ) == 0;
					}
					if( !same )
					{
						return SX_NUMERICAL_FAILURE;
					}
					merged = true;
				}
				if( merged )
				{
					continue;
				}
				if( numReps >= SX_MAX_HULL_VERTS )
				{
					return SX_CAPACITY;
				}
				sxBrushVert_t& nv = reps[numReps++];
				nv.xd = x;
				nv.xf[0] = xf[0];
				nv.xf[1] = xf[1];
				nv.xf[2] = xf[2];
				nv.tri[0] = i;
				nv.tri[1] = j;
				nv.tri[2] = k;
			}
		}
	}
	if( !rank3 || numReps < 4U )
	{
		return SX_INVALID_ARGUMENT;
	}

	// canonical vertex IDs: lexicographic (x,y,z) in the piece frame
	uint32 order[SX_MAX_HULL_VERTS];
	for( uint32 i = 0; i < numReps; i++ )
	{
		uint32 k = i;
		while( k > 0 && HLexCompare( reps[order[k - 1]].xf, reps[i].xf ) > 0 )
		{
			order[k] = order[k - 1];
			k--;
		}
		order[k] = i;
	}
	float vx[SX_MAX_HULL_VERTS];
	float vy[SX_MAX_HULL_VERTS];
	float vz[SX_MAX_HULL_VERTS];
	for( uint32 i = 0; i < numReps; i++ )
	{
		vx[i] = reps[order[i]].xf[0];
		vy[i] = reps[order[i]].xf[1];
		vz[i] = reps[order[i]].xf[2];
	}

	// faces: exact incidence per source plane, dominant-axis monotone chain, collapse identical loops
	uint8 faceLoop[SX_MAX_HULL_FACES][SX_MAX_HULL_VERTS];
	uint32 faceLen[SX_MAX_HULL_FACES];
	uint32 numFaces = 0;
	uint32 totalLoop = 0;
	for( uint32 l = 0; l < numPlanes; l++ )
	{
		if( !SX_PLANE_LIVE( l ) )
		{
			continue;
		}
		sxPlaneIn_t pl;
		HLoadPlane( planes[l], O, pl );
		uint32 inc[SX_MAX_HULL_VERTS];
		uint32 numInc = 0;
		for( uint32 v = 0; v < numReps; v++ )
		{
			const sxBrushVert_t& rep = reps[order[v]];
			bool on = ( rep.tri[0] == l || rep.tri[1] == l || rep.tri[2] == l );
			if( !on )
			{
				const double r = ( HDot( pl.md, rep.xd ) - pl.q ) / pl.len;
				if( HAbs( r ) <= tau )
				{
					sxPlaneIn_t a, b, c;
					HLoadPlane( planes[rep.tri[0]], O, a );
					HLoadPlane( planes[rep.tri[1]], O, b );
					HLoadPlane( planes[rep.tri[2]], O, c );
					on = HExactSide( a, b, c, pl ) == 0;
				}
			}
			if( on )
			{
				inc[numInc++] = v;
			}
		}
		if( numInc < 3U )
		{
			continue;
		}
		int axis = 0;
		const double am[3] = { HAbs( pl.md.x ), HAbs( pl.md.y ), HAbs( pl.md.z ) };
		if( am[1] > am[axis] )
		{
			axis = 1;
		}
		if( am[2] > am[axis] )
		{
			axis = 2;
		}
		const int iu = ( axis + 1 ) % 3;
		const int iv = ( axis + 2 ) % 3;
		double pu[SX_MAX_HULL_VERTS];
		double pv[SX_MAX_HULL_VERTS];
		uint32 sorted[SX_MAX_HULL_VERTS];
		for( uint32 s = 0; s < numInc; s++ )
		{
			const float* p = reps[order[inc[s]]].xf;
			pu[s] = p[iu];
			pv[s] = p[iv];
			uint32 k = s;
			while( k > 0 && ( pu[sorted[k - 1]] > pu[s] || ( pu[sorted[k - 1]] == pu[s] && pv[sorted[k - 1]] > pv[s] ) ) )
			{
				sorted[k] = sorted[k - 1];
				k--;
			}
			sorted[k] = s;
		}
		uint32 hull[2 * SX_MAX_HULL_VERTS];
		uint32 hn = 0;
		for( int pass = 0; pass < 2; pass++ )
		{
			const uint32 base = hn;
			for( uint32 t = 0; t < numInc; t++ )
			{
				const uint32 s = sorted[pass == 0 ? t : numInc - 1 - t];
				while( hn >= base + 2 )
				{
					const uint32 a = hull[hn - 2];
					const uint32 b = hull[hn - 1];
					const double cr = ( pu[b] - pu[a] ) * ( pv[s] - pv[a] ) - ( pv[b] - pv[a] ) * ( pu[s] - pu[a] );
					if( cr > 0.0 )
					{
						break;
					}
					hn--;
				}
				hull[hn++] = s;
			}
			hn--;
		}
		if( hn < 3U )
		{
			continue;
		}
		uint32 loop[SX_MAX_HULL_VERTS];
		for( uint32 t = 0; t < hn; t++ )
		{
			loop[t] = inc[hull[( pl.md.x * ( axis == 0 ) + pl.md.y * ( axis == 1 ) + pl.md.z * ( axis == 2 ) ) < 0.0 ? hn - 1 - t : t]];
		}
		uint32 least = 0;
		for( uint32 t = 1; t < hn; t++ )
		{
			least = ( loop[t] < loop[least] ) ? t : least;
		}
		uint8 canon[SX_MAX_HULL_VERTS];
		for( uint32 t = 0; t < hn; t++ )
		{
			canon[t] = ( uint8 )loop[( least + t ) % hn];
		}
		bool dup = false;
		for( uint32 f = 0; f < numFaces && !dup; f++ )
		{
			dup = ( faceLen[f] == hn ) && memcmp( faceLoop[f], canon, hn ) == 0;
		}
		if( dup )
		{
			continue;
		}
		if( numFaces >= SX_MAX_HULL_FACES || totalLoop + hn > SX_MAX_HULL_LOOPS )
		{
			return SX_CAPACITY;
		}
		// insert in lexicographic loop order
		uint32 at = numFaces;
		while( at > 0 )
		{
			const uint32 pl2 = faceLen[at - 1];
			const uint32 mn = ( pl2 < hn ) ? pl2 : hn;
			int cmp = memcmp( faceLoop[at - 1], canon, mn );
			if( cmp == 0 )
			{
				cmp = ( pl2 < hn ) ? -1 : 1;
			}
			if( cmp < 0 )
			{
				break;
			}
			memcpy( faceLoop[at], faceLoop[at - 1], sizeof( faceLoop[0] ) );
			faceLen[at] = faceLen[at - 1];
			at--;
		}
		memcpy( faceLoop[at], canon, hn );
		faceLen[at] = hn;
		numFaces++;
		totalLoop += hn;
	}
	uint32 counts[SX_MAX_HULL_FACES];
	uint32 loops[SX_MAX_HULL_LOOPS];
	uint32 off = 0;
	for( uint32 f = 0; f < numFaces; f++ )
	{
		counts[f] = faceLen[f];
		for( uint32 t = 0; t < faceLen[f]; t++ )
		{
			loops[off++] = faceLoop[f][t];
		}
	}
	const sxStatus_t st = HBuildSolid( vx, vy, vz, numReps, counts, numFaces, loops, tau, out );
	if( st != SX_OK )
	{
		memset( ( void* )&out, 0, sizeof( out ) );
		return st;
	}
	// stored points against every source halfspace within tau
	for( uint32 l = 0; l < numPlanes; l++ )
	{
		if( !SX_PLANE_LIVE( l ) )
		{
			continue;
		}
		sxPlaneIn_t pl;
		HLoadPlane( planes[l], O, pl );
		for( uint32 v = 0; v < out.numVerts; v++ )
		{
			const double r = ( HDot( pl.md, HV( out.x[v], out.y[v], out.z[v] ) ) - pl.q ) / pl.len;
			if( r > tau )
			{
				memset( ( void* )&out, 0, sizeof( out ) );
				return SX_NUMERICAL_FAILURE;
			}
		}
	}
#undef SX_PLANE_LIVE
	HSetPose( outPieceToShape, origin[0], origin[1], origin[2] );
	return SX_OK;
}

/*
================
SX_HullValidate

Rebuilds the record from its own vertices and loops and requires bit-identical output,
including cleared unused storage.
================
*/
sxStatus_t SX_HullValidate( const sxHull_t& hull )
{
	sxFpScope_t fp;
	sxHull_t rebuilt;
	if( hull.kind == SX_HULL_BALL )
	{
		const sxStatus_t st = SX_HullFromBall( hull.radius, rebuilt );
		if( st != SX_OK )
		{
			return st;
		}
	}
	else if( hull.kind == SX_HULL_FLAT )
	{
		if( hull.numVerts > SX_MAX_HULL_VERTS || hull.numFaces != 1 || hull.numLoop != hull.numVerts || hull.faceFirst[0] != 0 || hull.faceCount[0] != hull.numVerts )
		{
			return ( hull.numVerts > SX_MAX_HULL_VERTS ) ? SX_CAPACITY : SX_INVALID_ARGUMENT;
		}
		uint32 loop[SX_MAX_HULL_VERTS];
		for( uint32 i = 0; i < hull.numVerts; i++ )
		{
			loop[i] = hull.faceVerts[i];
		}
		const sxStatus_t st = HBuildFlat( hull.x, hull.y, hull.numVerts, loop, rebuilt );
		if( st != SX_OK )
		{
			return st;
		}
	}
	else if( hull.kind == SX_HULL_SOLID )
	{
		if( hull.numVerts > SX_MAX_HULL_VERTS || hull.numFaces > SX_MAX_HULL_FACES || hull.numLoop > SX_MAX_HULL_LOOPS )
		{
			return SX_CAPACITY;
		}
		uint32 counts[SX_MAX_HULL_FACES];
		uint32 loops[SX_MAX_HULL_LOOPS];
		uint32 off = 0;
		for( uint32 f = 0; f < hull.numFaces; f++ )
		{
			if( hull.faceFirst[f] != off || off + hull.faceCount[f] > hull.numLoop )
			{
				return SX_INVALID_ARGUMENT;
			}
			counts[f] = hull.faceCount[f];
			for( uint32 t = 0; t < hull.faceCount[f]; t++ )
			{
				loops[off + t] = hull.faceVerts[off + t];
			}
			off += hull.faceCount[f];
		}
		if( off != hull.numLoop )
		{
			return SX_INVALID_ARGUMENT;
		}
		double L = 1.0;
		for( uint32 i = 0; i < hull.numVerts; i++ )
		{
			L = HMax( L, HMax( HAbs( hull.x[i] ), HMax( HAbs( hull.y[i] ), HAbs( hull.z[i] ) ) ) );
		}
		const sxStatus_t st = HBuildSolid( hull.x, hull.y, hull.z, hull.numVerts, counts, hull.numFaces, loops, SX_HULL_TAU_SCALE * L, rebuilt );
		if( st != SX_OK )
		{
			return st;
		}
	}
	else
	{
		return SX_INVALID_ARGUMENT;
	}
	return ( memcmp( &rebuilt, &hull, sizeof( hull ) ) == 0 ) ? SX_OK : SX_INVALID_ARGUMENT;
}
