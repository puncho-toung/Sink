/*
===========================================================================

SinkX Deterministic Physics Engine
Bodies: slot pool, mass construction, principal frames, point transforms,
world inverse inertia, authoritative velocity writes, candidate poses and
travel bounds (M1-A + SXR-7/60/71).

===========================================================================
*/

#include "SinkX_body.h"

#include <string.h>

namespace
{

static constexpr double	JACOBI_STOP = 0x1p-46;
static constexpr double	JACOBI_SKIP = 0x1p-48;
static constexpr double	EIGEN_NEGATIVE_TOL = 0x1p-40;
static constexpr double	EIGEN_CLUSTER_TOL = 0x1p-40;
static constexpr int	JACOBI_MAX_SWEEPS = 16;
static constexpr double	FRAME_ORTHO_TOL = 2e-6;
static constexpr double	FRAME_RESIDUAL_TOL = 2e-5;
static constexpr double	QUAT_UNIT_TOL = 4e-7;
static constexpr double	NORMAL_UNIT_TOL = 1e-3;
// Covers the few binary64 roundings in a bound before the upward binary32 narrowing.
static constexpr double	OUTWARD_SCALE = 1.0 + 0x1p-48;

inline uint32 FloatBits( const float f )
{
	uint32 bits = 0U;
	memcpy( &bits, &f, sizeof( bits ) );
	return bits;
}

inline bool IsFiniteF( const float f )
{
	return ( FloatBits( f ) & 0x7F800000U ) != 0x7F800000U;
}

inline bool IsFiniteD( const double d )
{
	uint64 bits = 0ULL;
	memcpy( &bits, &d, sizeof( bits ) );
	return ( bits & 0x7FF0000000000000ULL ) != 0x7FF0000000000000ULL;
}

inline double AbsD( const double d )
{
	return ( d < 0.0 ) ? -d : d;
}

inline float PositiveInfinity()
{
	const uint32 bits = 0x7F800000U;
	float f = 0.0f;
	memcpy( &f, &bits, sizeof( f ) );
	return f;
}

// Persistent binary32 write: rejects NaN/Inf, maps -0 and subnormals to +0.
inline bool CanonF( const float in, float& out )
{
	bool ok = false;
	const uint32 bits = SX_CanonicalFloatBits( in, ok );
	memcpy( &out, &bits, sizeof( out ) );
	return ok;
}

inline bool NarrowF( const double in, float& out )
{
	return CanonF( ( float )in, out );
}

inline bool CanonVec3( const idVec3& in, idVec3& out )
{
	const bool okX = CanonF( in.x, out.x );
	const bool okY = CanonF( in.y, out.y );
	const bool okZ = CanonF( in.z, out.z );
	return okX && okY && okZ;
}

inline bool CanonQuat( const idQuat& in, idQuat& out )
{
	const bool okX = CanonF( in.x, out.x );
	const bool okY = CanonF( in.y, out.y );
	const bool okZ = CanonF( in.z, out.z );
	const bool okW = CanonF( in.w, out.w );
	return okX && okY && okZ && okW;
}

inline bool CanonMat3( const idMat3& in, idMat3& out )
{
	bool ok = true;
	for( int i = 0; i < 3; i++ )
	{
		ok = CanonVec3( in[i], out[i] ) && ok;
	}
	return ok;
}

inline bool IsFiniteVec3( const idVec3& v )
{
	return IsFiniteF( v.x ) && IsFiniteF( v.y ) && IsFiniteF( v.z );
}

inline bool IsFiniteQuat( const idQuat& q )
{
	return IsFiniteF( q.x ) && IsFiniteF( q.y ) && IsFiniteF( q.z ) && IsFiniteF( q.w );
}

inline bool IsZeroVec3( const idVec3& v )
{
	return ( v.x == 0.0f ) && ( v.y == 0.0f ) && ( v.z == 0.0f );
}

inline bool SameBitsVec3( const idVec3& a, const idVec3& b )
{
	return memcmp( &a, &b, sizeof( idVec3 ) ) == 0;
}

inline double LengthD( const double x, const double y, const double z )
{
	return SX_SqrtD( ( ( x * x ) + ( y * y ) ) + ( z * z ) );
}

// Stored quaternions are unit within M1-0's normalization allowance.
inline bool QuatIsUnit( const idQuat& q )
{
	const double x = q.x;
	const double y = q.y;
	const double z = q.z;
	const double w = q.w;
	const double len = SX_SqrtD( ( ( ( x * x ) + ( y * y ) ) + ( z * z ) ) + ( w * w ) );
	return AbsD( len - 1.0 ) <= QUAT_UNIT_TOL;
}

inline uint32 BodyMotion( const sxBodyPool_t& pool, const uint32 index )
{
	return pool.flags[index] & SX_BODY_MOTION_MASK;
}

/*
================
PrincipalFrame

Cyclic Jacobi on T / max|Tij| (M1-A §4 Frames and mass 4-5). outE[i] is the
unit eigenvector of ascending moment outLambda[i]; the basis is canonical in
repeated eigenspaces and right-handed.
================
*/
bool PrincipalFrame( const double T[3][3], double outLambda[3], double outE[3][3] )
{
	double scale = 0.0;
	for( int a = 0; a < 3; a++ )
	{
		for( int b = 0; b < 3; b++ )
		{
			if( !IsFiniteD( T[a][b] ) )
			{
				return false;
			}
			const double m = AbsD( T[a][b] );
			scale = ( m > scale ) ? m : scale;
		}
	}
	if( !( scale > 0.0 ) || !IsFiniteD( scale ) )
	{
		return false;
	}

	double D[3][3];
	double V[3][3];
	for( int a = 0; a < 3; a++ )
	{
		for( int b = 0; b < 3; b++ )
		{
			D[a][b] = T[a][b] / scale;
			V[a][b] = ( a == b ) ? 1.0 : 0.0;
		}
	}

	static const int PAIR[3][2] = { { 0, 1 }, { 0, 2 }, { 1, 2 } };
	bool converged = false;
	for( int sweep = 0; ; sweep++ )
	{
		double off = AbsD( D[0][1] );
		off = ( AbsD( D[0][2] ) > off ) ? AbsD( D[0][2] ) : off;
		off = ( AbsD( D[1][2] ) > off ) ? AbsD( D[1][2] ) : off;
		if( off <= JACOBI_STOP )
		{
			converged = true;
			break;
		}
		if( sweep == JACOBI_MAX_SWEEPS )
		{
			break;
		}
		for( int pr = 0; pr < 3; pr++ )
		{
			const int p = PAIR[pr][0];
			const int q = PAIR[pr][1];
			const int k = 3 - p - q;
			const double b = D[p][q];
			if( AbsD( b ) <= JACOBI_SKIP )
			{
				continue;
			}
			const double tau = ( D[q][q] - D[p][p] ) / ( 2.0 * b );
			const double sgn = ( tau < 0.0 ) ? -1.0 : 1.0;
			const double t = sgn / ( AbsD( tau ) + SX_SqrtD( 1.0 + ( tau * tau ) ) );
			const double c = 1.0 / SX_SqrtD( 1.0 + ( t * t ) );
			const double s = t * c;

			const double dpp = D[p][p];
			const double dqq = D[q][q];
			D[p][p] = dpp - ( t * b );
			D[q][q] = dqq + ( t * b );
			D[p][q] = 0.0;
			D[q][p] = 0.0;

			// both expressions read the pre-rotation pair
			const double dkp = D[k][p];
			const double dkq = D[k][q];
			D[k][p] = ( c * dkp ) - ( s * dkq );
			D[k][q] = ( s * dkp ) + ( c * dkq );
			D[p][k] = D[k][p];
			D[q][k] = D[k][q];

			for( int r = 0; r < 3; r++ )
			{
				const double vrp = V[r][p];
				const double vrq = V[r][q];
				V[r][p] = ( c * vrp ) - ( s * vrq );
				V[r][q] = ( s * vrp ) + ( c * vrq );
			}
		}
	}
	if( !converged )
	{
		return false;
	}

	double lambda[3];
	for( int i = 0; i < 3; i++ )
	{
		lambda[i] = D[i][i];
		if( lambda[i] < -EIGEN_NEGATIVE_TOL )
		{
			return false;
		}
		if( lambda[i] < 0.0 )
		{
			lambda[i] = 0.0;
		}
	}

	// ascending by value, then original column index
	int order[3] = { 0, 1, 2 };
	for( int i = 1; i < 3; i++ )
	{
		for( int j = i; j > 0 && lambda[order[j - 1]] > lambda[order[j]]; j-- )
		{
			const int tmp = order[j - 1];
			order[j - 1] = order[j];
			order[j] = tmp;
		}
	}

	double sorted[3];
	double vec[3][3];
	for( int i = 0; i < 3; i++ )
	{
		sorted[i] = lambda[order[i]];
		for( int r = 0; r < 3; r++ )
		{
			vec[i][r] = V[r][order[i]];
		}
	}

	double e[3][3];
	int start = 0;
	while( start < 3 )
	{
		int end = start + 1;
		while( ( end < 3 ) && ( ( sorted[end] - sorted[start] ) <= EIGEN_CLUSTER_TOL ) )
		{
			end++;
		}

		if( end - start == 1 )
		{
			int big = 0;
			for( int r = 1; r < 3; r++ )
			{
				if( AbsD( vec[start][r] ) > AbsD( vec[start][big] ) )
				{
					big = r;
				}
			}
			const double sign = ( vec[start][big] < 0.0 ) ? -1.0 : 1.0;
			for( int r = 0; r < 3; r++ )
			{
				e[start][r] = sign * vec[start][r];
			}
		}
		else
		{
			// project X, Y, Z into the repeated eigenspace and take the largest remainders
			double proj[3][3];
			for( int a = 0; a < 3; a++ )
			{
				for( int b = 0; b < 3; b++ )
				{
					double sum = 0.0;
					for( int i = start; i < end; i++ )
					{
						sum += vec[i][a] * vec[i][b];
					}
					proj[a][b] = sum;
				}
			}
			for( int n = start; n < end; n++ )
			{
				double best[3] = { 0.0, 0.0, 0.0 };
				double bestNorm = -1.0;
				for( int a = 0; a < 3; a++ )
				{
					double r[3] = { proj[0][a], proj[1][a], proj[2][a] };
					for( int j = start; j < n; j++ )
					{
						const double d = ( ( e[j][0] * r[0] ) + ( e[j][1] * r[1] ) ) + ( e[j][2] * r[2] );
						r[0] -= d * e[j][0];
						r[1] -= d * e[j][1];
						r[2] -= d * e[j][2];
					}
					const double norm = ( ( r[0] * r[0] ) + ( r[1] * r[1] ) ) + ( r[2] * r[2] );
					if( norm > bestNorm )
					{
						bestNorm = norm;
						best[0] = r[0];
						best[1] = r[1];
						best[2] = r[2];
					}
				}
				if( !( bestNorm > 0.0 ) )
				{
					return false;
				}
				const double len = SX_SqrtD( bestNorm );
				e[n][0] = best[0] / len;
				e[n][1] = best[1] / len;
				e[n][2] = best[2] / len;
			}
		}
		start = end;
	}

	// handedness: e2 = e0 x e1, e1 = e2 x e0, both normalized
	double c2[3] =
	{
		( e[0][1] * e[1][2] ) - ( e[0][2] * e[1][1] ),
		( e[0][2] * e[1][0] ) - ( e[0][0] * e[1][2] ),
		( e[0][0] * e[1][1] ) - ( e[0][1] * e[1][0] )
	};
	double len = LengthD( c2[0], c2[1], c2[2] );
	if( !( len > 0.0 ) )
	{
		return false;
	}
	for( int r = 0; r < 3; r++ )
	{
		e[2][r] = c2[r] / len;
	}
	double c1[3] =
	{
		( e[2][1] * e[0][2] ) - ( e[2][2] * e[0][1] ),
		( e[2][2] * e[0][0] ) - ( e[2][0] * e[0][2] ),
		( e[2][0] * e[0][1] ) - ( e[2][1] * e[0][0] )
	};
	len = LengthD( c1[0], c1[1], c1[2] );
	if( !( len > 0.0 ) )
	{
		return false;
	}
	for( int r = 0; r < 3; r++ )
	{
		e[1][r] = c1[r] / len;
	}

	for( int i = 0; i < 3; i++ )
	{
		outLambda[i] = sorted[i] * scale;
		for( int r = 0; r < 3; r++ )
		{
			outE[i][r] = e[i][r];
		}
	}
	return true;
}

/*
================
QuatFromMat3

Matrix.cpp:189-225 branch algebra with deterministic roots at both sites, the
construction sign (first nonzero of w, x, y, z positive), then det.Normalize.
================
*/
bool QuatFromMat3( const idMat3& mat, idQuat& out )
{
	static const int next[3] = { 1, 2, 0 };
	float q[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

	const float trace = mat[0][0] + mat[1][1] + mat[2][2];
	if( trace > 0.0f )
	{
		const float t = trace + 1.0f;
		const float s = SX_InvSqrtF( t ) * 0.5f;

		q[3] = s * t;
		q[0] = ( mat[2][1] - mat[1][2] ) * s;
		q[1] = ( mat[0][2] - mat[2][0] ) * s;
		q[2] = ( mat[1][0] - mat[0][1] ) * s;
	}
	else
	{
		int i = 0;
		if( mat[1][1] > mat[0][0] )
		{
			i = 1;
		}
		if( mat[2][2] > mat[i][i] )
		{
			i = 2;
		}
		const int j = next[i];
		const int k = next[j];

		const float t = ( mat[i][i] - ( mat[j][j] + mat[k][k] ) ) + 1.0f;
		const float s = SX_InvSqrtF( t ) * 0.5f;

		q[i] = s * t;
		q[3] = ( mat[k][j] - mat[j][k] ) * s;
		q[j] = ( mat[j][i] + mat[i][j] ) * s;
		q[k] = ( mat[k][i] + mat[i][k] ) * s;
	}

	const float firstNonzero = ( q[3] != 0.0f ) ? q[3] : ( ( q[0] != 0.0f ) ? q[0] : ( ( q[1] != 0.0f ) ? q[1] : q[2] ) );
	if( firstNonzero < 0.0f )
	{
		q[0] = -q[0];
		q[1] = -q[1];
		q[2] = -q[2];
		q[3] = -q[3];
	}

	const idQuat raw( q[0], q[1], q[2], q[3] );
	idQuat unit( 0.0f, 0.0f, 0.0f, 1.0f );
	if( !SX_NormalizeQuat( raw, unit ) )
	{
		return false;
	}
	return CanonQuat( unit, out );
}

// R(A)b with sums in X, Y, Z order.
inline idVec3 RotateF( const idMat3& A, const idVec3& b )
{
	return idVec3( ( ( A[0].x * b.x ) + ( A[1].x * b.y ) ) + ( A[2].x * b.z ),
				   ( ( A[0].y * b.x ) + ( A[1].y * b.y ) ) + ( A[2].y * b.z ),
				   ( ( A[0].z * b.x ) + ( A[1].z * b.y ) ) + ( A[2].z * b.z ) );
}

// Canonical axis images of a canonical unit quaternion.
inline bool AxisFromQuat( const idQuat& q, idMat3& out )
{
	return CanonMat3( q.ToMat3(), out );
}

bool ValidateTraceModel( const idTraceModel& trm )
{
	if( ( trm.numVerts < 0 ) || ( trm.numVerts > MAX_TRACEMODEL_VERTS ) ||
			( trm.numEdges < 0 ) || ( trm.numEdges > MAX_TRACEMODEL_EDGES ) ||
			( trm.numPolys < 0 ) || ( trm.numPolys > MAX_TRACEMODEL_POLYS ) )
	{
		return false;
	}
	for( int i = 0; i < trm.numVerts; i++ )
	{
		if( !IsFiniteVec3( trm.verts[i] ) )
		{
			return false;
		}
	}
	for( int i = 1; i <= trm.numEdges; i++ )
	{
		const traceModelEdge_t& edge = trm.edges[i];
		if( ( edge.v[0] < 0 ) || ( edge.v[0] >= trm.numVerts ) || ( edge.v[1] < 0 ) || ( edge.v[1] >= trm.numVerts ) )
		{
			return false;
		}
	}
	for( int i = 0; i < trm.numPolys; i++ )
	{
		const traceModelPoly_t& poly = trm.polys[i];
		if( ( poly.numEdges < 0 ) || ( poly.numEdges > MAX_TRACEMODEL_POLYEDGES ) )
		{
			return false;
		}
		for( int j = 0; j < poly.numEdges; j++ )
		{
			const int e = poly.edges[j];
			if( ( e == 0 ) || ( e > trm.numEdges ) || ( e < -trm.numEdges ) )
			{
				return false;
			}
		}
		// the integrator projects each face along its normal
		if( !IsFiniteVec3( poly.normal ) )
		{
			return false;
		}
		const double nx = poly.normal.x;
		const double ny = poly.normal.y;
		const double nz = poly.normal.z;
		if( AbsD( ( ( ( nx * nx ) + ( ny * ny ) ) + ( nz * nz ) ) - 1.0 ) > NORMAL_UNIT_TOL )
		{
			return false;
		}
	}

	if( trm.type == TRM_POLYGON )
	{
		// VolumeFromPolygon writes 2n verts, 3n edges, n + 2 faces and n back-loop entries
		const int n = trm.numVerts;
		if( ( n < 3 ) || ( trm.numEdges != n ) || ( trm.numPolys != 2 ) ||
				( 2 * n > MAX_TRACEMODEL_VERTS ) || ( 3 * n > MAX_TRACEMODEL_EDGES ) ||
				( n + 2 > MAX_TRACEMODEL_POLYS ) || ( n > MAX_TRACEMODEL_POLYEDGES ) ||
				( trm.polys[0].numEdges != n ) || ( trm.polys[1].numEdges != n ) )
		{
			return false;
		}
	}
	return true;
}

inline bool IsExactFallback( const float mass, const idVec3& center, const idMat3& inertia )
{
	if( ( mass != 1.0f ) || !IsZeroVec3( center ) )
	{
		return false;
	}
	for( int a = 0; a < 3; a++ )
	{
		for( int b = 0; b < 3; b++ )
		{
			if( inertia[a][b] != ( ( a == b ) ? 1.0f : 0.0f ) )
			{
				return false;
			}
		}
	}
	return true;
}

struct bodyRecord_t
{
	idVec3		position;
	idQuat		orientation;
	idMat3		axis;
	sxVelocity_t	velocity;
	float		invMass;
	idVec3		invInertiaLocal;
	idMat3		invInertiaWorld;
	uint32		flags;
	float		mass;
	idVec3		inertiaLocal;
	sxPose_t	shapeToBody;
};

void WorldInvInertiaCore( const idMat3& axis, const idVec3& invInertiaLocal, idMat3& out )
{
	static const int ENTRY[6][2] = { { 0, 0 }, { 1, 1 }, { 2, 2 }, { 0, 1 }, { 0, 2 }, { 1, 2 } };
	const double invI[3] = { invInertiaLocal.x, invInertiaLocal.y, invInertiaLocal.z };
	for( int e = 0; e < 6; e++ )
	{
		const int a = ENTRY[e][0];
		const int b = ENTRY[e][1];
		const double tX = ( invI[0] * ( double )axis[0][a] ) * ( double )axis[0][b];
		const double tY = ( invI[1] * ( double )axis[1][a] ) * ( double )axis[1][b];
		const double tZ = ( invI[2] * ( double )axis[2][a] ) * ( double )axis[2][b];
		float f = 0.0f;
		NarrowF( ( tX + tY ) + tZ, f );
		out[a][b] = f;
		out[b][a] = f;
	}
}

bool GyroBoundaryVelocityCore( const idVec3& moments, const idMat3& preAxis, const idMat3& postAxis, const idVec3& angularVelocity, idVec3& outAngularVelocity )
{
	if( ( moments.x == moments.y ) && ( moments.y == moments.z ) )
	{
		outAngularVelocity = angularVelocity;
		return true;
	}
	if( !( moments.x > 0.0f ) || !( moments.y > 0.0f ) || !( moments.z > 0.0f ) )
	{
		return false;
	}

	const double I[3] = { moments.x, moments.y, moments.z };
	const double w[3] = { angularVelocity.x, angularVelocity.y, angularVelocity.z };

	double L[3] = { 0.0, 0.0, 0.0 };
	for( int i = 0; i < 3; i++ )
	{
		const double wb = ( ( ( double )preAxis[i][0] * w[0] ) + ( ( double )preAxis[i][1] * w[1] ) ) + ( ( double )preAxis[i][2] * w[2] );
		const double li = I[i] * wb;
		for( int a = 0; a < 3; a++ )
		{
			L[a] += li * ( double )preAxis[i][a];
		}
	}

	double ws[3] = { 0.0, 0.0, 0.0 };
	for( int i = 0; i < 3; i++ )
	{
		const double lb = ( ( ( double )postAxis[i][0] * L[0] ) + ( ( double )postAxis[i][1] * L[1] ) ) + ( ( double )postAxis[i][2] * L[2] );
		const double wi = lb / I[i];
		for( int a = 0; a < 3; a++ )
		{
			ws[a] += wi * ( double )postAxis[i][a];
		}
	}

	const double energy = 0.5 * ( ( ( w[0] * L[0] ) + ( w[1] * L[1] ) ) + ( w[2] * L[2] ) );
	const double energyStar = 0.5 * ( ( ( ws[0] * L[0] ) + ( ws[1] * L[1] ) ) + ( ws[2] * L[2] ) );
	if( energyStar > energy )
	{
		const double scale = SX_SqrtD( energy / energyStar );
		ws[0] *= scale;
		ws[1] *= scale;
		ws[2] *= scale;
	}

	idVec3 result( 0.0f, 0.0f, 0.0f );
	for( int a = 0; a < 3; a++ )
	{
		if( !NarrowF( ws[a], result[a] ) )
		{
			return false;
		}
	}
	outAngularVelocity = result;
	return true;
}

float ComputeSegmentTravelCore( const float h, const idVec3& linearVelocity, const idVec3& angularVelocity, const float surfaceRadius )
{
	const double speed = LengthD( linearVelocity.x, linearVelocity.y, linearVelocity.z );
	const double spin = LengthD( angularVelocity.x, angularVelocity.y, angularVelocity.z );
	const double bound = ( double )h * ( speed + ( ( double )surfaceRadius * spin ) );
	if( !IsFiniteD( bound ) )
	{
		return PositiveInfinity();
	}
	if( !( bound > 0.0 ) )
	{
		return 0.0f;
	}
	return SX_RoundUpF32( bound * OUTWARD_SCALE );
}

float ComputeEndpointTravelCore( const idVec3& startPosition, const idMat3& startAxis, const idVec3& endPosition, const idMat3& endAxis, const float surfaceRadius )
{
	const double dist = LengthD( ( double )endPosition.x - startPosition.x, ( double )endPosition.y - startPosition.y, ( double )endPosition.z - startPosition.z );

	// D = R_end - R_start; column i of R is axis[i], so column sums run over a and row sums over i
	double colMax = 0.0;
	double rowSum[3] = { 0.0, 0.0, 0.0 };
	for( int i = 0; i < 3; i++ )
	{
		double colSum = 0.0;
		for( int a = 0; a < 3; a++ )
		{
			const double d = AbsD( ( double )endAxis[i][a] - ( double )startAxis[i][a] );
			colSum += d;
			rowSum[a] += d;
		}
		colMax = ( colSum > colMax ) ? colSum : colMax;
	}
	double rowMax = rowSum[0];
	rowMax = ( rowSum[1] > rowMax ) ? rowSum[1] : rowMax;
	rowMax = ( rowSum[2] > rowMax ) ? rowSum[2] : rowMax;

	const double bound = dist + ( ( double )surfaceRadius * SX_SqrtD( colMax * rowMax ) );
	if( !IsFiniteD( bound ) )
	{
		return PositiveInfinity();
	}
	if( !( bound > 0.0 ) )
	{
		return 0.0f;
	}
	return SX_RoundUpF32( bound * OUTWARD_SCALE );
}

/*
================
BuildBodyRecord

Validates a complete definition and derives every A-owned live field without
touching the pool, so reservation can reject before consuming a slot and
activation can never publish a partial body.
================
*/
sxStatus_t BuildBodyRecord( const sxBodyPool_t& pool, const sxBodyAssets_t& assets, const sxBodyDef_t& def, bodyRecord_t& rec )
{
	memset( &rec, 0, sizeof( rec ) );
	rec.orientation.w = 1.0f;

	if( def.motion > SX_MOTION_PROJECTILE )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( def.motion > SX_MOTION_RIGID )
	{
		return SX_UNSUPPORTED;
	}
	if( ( def.startFlags & ~SX_BODY_START_MASK ) != 0U || def.massMode > SX_MASS_DENSITY )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( ( def.shape == 0U ) || ( def.shape > pool.shapeCount ) || ( def.shape > assets.shapeCount ) || ( assets.shapes == NULL ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( def.material >= assets.materialCount )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !IsFiniteF( def.massValue ) || !IsFiniteVec3( def.pose.position ) || !IsFiniteQuat( def.pose.orientation ) ||
			!IsFiniteVec3( def.velocity.linear ) || !IsFiniteVec3( def.velocity.angular ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	idQuat unit( 0.0f, 0.0f, 0.0f, 1.0f );
	if( !SX_NormalizeQuat( def.pose.orientation, unit ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !CanonQuat( unit, rec.orientation ) || !CanonVec3( def.pose.position, rec.position ) ||
			!CanonVec3( def.velocity.linear, rec.velocity.linear ) || !CanonVec3( def.velocity.angular, rec.velocity.angular ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	const bool moving = !IsZeroVec3( rec.velocity.linear ) || !IsZeroVec3( rec.velocity.angular );
	if( ( def.motion == SX_MOTION_STATIC ) && moving )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( ( def.motion == SX_MOTION_RIGID ) && ( ( def.startFlags & SX_START_ASLEEP ) != 0U ) && moving )
	{
		return SX_INVALID_ARGUMENT;
	}

	const sxShapeCache_t& cache = pool.shapeCache[def.shape - 1U];
	rec.shapeToBody = cache.shapeToBody;

	if( def.motion == SX_MOTION_RIGID )
	{
		const double volume = assets.shapes[def.shape - 1U].volume;
		if( !( def.massValue > 0.0f ) || !( volume > 0.0 ) )
		{
			return SX_INVALID_ARGUMENT;
		}

		// density mode: k = massValue (kg/u^3), m = k V; mass mode: m = massValue, k = m / V
		double k = 0.0;
		if( def.massMode == SX_MASS_DENSITY )
		{
			k = def.massValue;
			if( !NarrowF( k * volume, rec.mass ) )
			{
				return SX_NUMERICAL_FAILURE;
			}
		}
		else
		{
			rec.mass = def.massValue;
			k = ( double )def.massValue / volume;
		}
		if( !( rec.mass > 0.0f ) )
		{
			return SX_NUMERICAL_FAILURE;
		}

		// the floor acts on effective moments only, after the k scaling
		double J[3];
		double maxJ = 0.0;
		for( int i = 0; i < 3; i++ )
		{
			J[i] = k * ( double )cache.unitMoments[i];
			maxJ = ( J[i] > maxJ ) ? J[i] : maxJ;
		}
		const double floorJ = ( double )pool.inertiaFloor * maxJ;
		for( int i = 0; i < 3; i++ )
		{
			const double moment = ( J[i] > floorJ ) ? J[i] : floorJ;
			if( !NarrowF( moment, rec.inertiaLocal[i] ) || !( rec.inertiaLocal[i] > 0.0f ) )
			{
				return SX_NUMERICAL_FAILURE;
			}
			if( !CanonF( 1.0f / rec.inertiaLocal[i], rec.invInertiaLocal[i] ) || !( rec.invInertiaLocal[i] > 0.0f ) )
			{
				return SX_NUMERICAL_FAILURE;
			}
		}
		if( !CanonF( 1.0f / rec.mass, rec.invMass ) || !( rec.invMass > 0.0f ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
	}

	if( !AxisFromQuat( rec.orientation, rec.axis ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	WorldInvInertiaCore( rec.axis, rec.invInertiaLocal, rec.invInertiaWorld );

	rec.flags = def.motion | SX_BODY_VELOCITY_DIRTY | SX_BODY_BOUNDS_DIRTY;
	if( ( def.startFlags & SX_START_ASLEEP ) != 0U )
	{
		rec.flags |= SX_BODY_ASLEEP;
	}
	if( ( def.startFlags & SX_START_NO_CONTACT ) != 0U )
	{
		rec.flags |= SX_BODY_NO_CONTACT;
	}
	if( ( def.startFlags & SX_START_ROLLER ) != 0U )
	{
		rec.flags |= SX_BODY_ROLLER;
	}
	return SX_OK;
}

// Initial values of the fields other packages own; their owners overwrite them.
void InitForeignFields( sxBodyPool_t& pool, const uint32 index, const sxBodyHandle_t self )
{
	const idVec3 com = pool.position[index];
	pool.island[index] = SX_BodyHandleInvalid();
	pool.travel[index] = 0.0f;
	pool.firstPair[index] = SX_ABSENT_INDEX;
	pool.advertisedVelocity[index].Set( 0.0f, 0.0f, 0.0f );
	pool.advertisedTolerance[index] = 0.0f;
	pool.advertisedSpin[index] = 0.0f;
	pool.travelSinceInsert[index] = 0.0f;
	pool.lookAhead[index] = 0.0f;
	pool.fatBounds[index][0] = com;
	pool.fatBounds[index][1] = com;
	pool.calmRef[0][index] = com;
	pool.calmRef[1][index] = com;
	pool.calmRef[2][index] = com;
	pool.support[index].body = self;
	pool.support[index].normalLoad = 0.0f;
	pool.support[index].share = 0.0f;
	pool.support[index].supportNormal.Set( 0.0f, 0.0f, 0.0f );
	pool.support[index].effectiveMuS = 0.0f;
}

void WriteRecord( sxBodyPool_t& pool, const uint32 index, const bodyRecord_t& rec )
{
	pool.position[index] = rec.position;
	pool.orientation[index] = rec.orientation;
	pool.axis[index] = rec.axis;
	pool.linearVelocity[index] = rec.velocity.linear;
	pool.angularVelocity[index] = rec.velocity.angular;
	pool.invMass[index] = rec.invMass;
	pool.invInertiaLocal[index] = rec.invInertiaLocal;
	pool.invInertiaWorld[index] = rec.invInertiaWorld;
	pool.flags[index] = rec.flags;
	pool.mass[index] = rec.mass;
	pool.inertiaLocal[index] = rec.inertiaLocal;
	pool.shapeToBody[index] = rec.shapeToBody;
}

// Ordered reinsertion keeps the free list increasing, so reuse is lowest-index first.
void InsertFree( sxBodyPool_t& pool, const uint32 index )
{
	if( ( pool.freeTail != SX_ABSENT_INDEX ) && ( index > pool.freeTail ) )
	{
		pool.meta[pool.freeTail].nextFree = index;
		pool.meta[index].nextFree = SX_ABSENT_INDEX;
		pool.freeTail = index;
		return;
	}
	uint32 prev = SX_ABSENT_INDEX;
	uint32 cur = pool.freeHead;
	while( ( cur != SX_ABSENT_INDEX ) && ( cur < index ) )
	{
		prev = cur;
		cur = pool.meta[cur].nextFree;
	}
	pool.meta[index].nextFree = cur;
	if( prev == SX_ABSENT_INDEX )
	{
		pool.freeHead = index;
	}
	else
	{
		pool.meta[prev].nextFree = index;
	}
	if( cur == SX_ABSENT_INDEX )
	{
		pool.freeTail = index;
	}
}

/*
================
WriteVelocity

The single authoritative velocity writer. Validates and canonicalizes both
vectors before writing either; an effective bit change raises bits 6 and 7.
Restore mode writes the saved vectors and leaves the saved flags alone.
================
*/
sxStatus_t WriteVelocity( sxBodyPool_t& pool, const uint32 index, const sxVelocity_t& vel, const bool isRestore, bool* outDirtyChanged )
{
	if( outDirtyChanged != NULL )
	{
		*outDirtyChanged = false;
	}

	sxVelocity_t c;
	const bool okLinear = CanonVec3( vel.linear, c.linear );
	const bool okAngular = CanonVec3( vel.angular, c.angular );
	if( !okLinear || !okAngular )
	{
		return SX_NUMERICAL_FAILURE;
	}
	if( ( BodyMotion( pool, index ) == SX_MOTION_STATIC ) && ( !IsZeroVec3( c.linear ) || !IsZeroVec3( c.angular ) ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	const bool same = SameBitsVec3( c.linear, pool.linearVelocity[index] ) && SameBitsVec3( c.angular, pool.angularVelocity[index] );
	if( same )
	{
		return SX_OK;
	}
	pool.linearVelocity[index] = c.linear;
	pool.angularVelocity[index] = c.angular;
	if( isRestore )
	{
		return SX_OK;
	}

	const uint32 oldFlags = pool.flags[index];
	pool.flags[index] = oldFlags | SX_BODY_DIRTY_BITS;
	if( outDirtyChanged != NULL )
	{
		*outDirtyChanged = ( oldFlags & SX_BODY_DIRTY_BITS ) != SX_BODY_DIRTY_BITS;
	}
	return SX_OK;
}

uint64 CarveArray( uint64& cursor, const uint64 bytes )
{
	const uint64 offset = ( cursor + 15ULL ) & ~15ULL;
	cursor = offset + bytes;
	return offset;
}

} // namespace

// ============================================================================
// Pool lifecycle
// ============================================================================

sxStatus_t Body_InitPool( sxBodyPool_t& pool, const uint32 bodyCapacity, const uint32 shapeCapacity, const float inertiaFloor )
{
	memset( &pool, 0, sizeof( pool ) );
	if( ( bodyCapacity == 0U ) || ( bodyCapacity > SX_BODY_MAX_CAPACITY ) || ( shapeCapacity == 0U ) || ( shapeCapacity > SX_BODY_MAX_CAPACITY ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !IsFiniteF( inertiaFloor ) || ( inertiaFloor < 0.0f ) || ( inertiaFloor > 1.0f ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	const uint64 n = bodyCapacity;
	uint64 cursor = 0ULL;
	const uint64 offPosition = CarveArray( cursor, sizeof( idVec3 ) * n );
	const uint64 offOrientation = CarveArray( cursor, sizeof( idQuat ) * n );
	const uint64 offAxis = CarveArray( cursor, sizeof( idMat3 ) * n );
	const uint64 offLinearVelocity = CarveArray( cursor, sizeof( idVec3 ) * n );
	const uint64 offAngularVelocity = CarveArray( cursor, sizeof( idVec3 ) * n );
	const uint64 offInvMass = CarveArray( cursor, sizeof( float ) * n );
	const uint64 offInvInertiaLocal = CarveArray( cursor, sizeof( idVec3 ) * n );
	const uint64 offInvInertiaWorld = CarveArray( cursor, sizeof( idMat3 ) * n );
	const uint64 offFlags = CarveArray( cursor, sizeof( uint32 ) * n );
	const uint64 offIsland = CarveArray( cursor, sizeof( sxBodyHandle_t ) * n );
	const uint64 offTravel = CarveArray( cursor, sizeof( float ) * n );

	const uint64 offMass = CarveArray( cursor, sizeof( float ) * n );
	const uint64 offInertiaLocal = CarveArray( cursor, sizeof( idVec3 ) * n );
	const uint64 offShape = CarveArray( cursor, sizeof( uint32 ) * n );
	const uint64 offMaterial = CarveArray( cursor, sizeof( uint32 ) * n );
	const uint64 offGroup = CarveArray( cursor, sizeof( uint32 ) * n );
	const uint64 offOwner = CarveArray( cursor, sizeof( uint32 ) * n );
	const uint64 offShapeToBody = CarveArray( cursor, sizeof( sxPose_t ) * n );
	const uint64 offFirstPair = CarveArray( cursor, sizeof( uint32 ) * n );
	const uint64 offAdvertisedVelocity = CarveArray( cursor, sizeof( idVec3 ) * n );
	const uint64 offAdvertisedTolerance = CarveArray( cursor, sizeof( float ) * n );
	const uint64 offAdvertisedSpin = CarveArray( cursor, sizeof( float ) * n );
	const uint64 offTravelSinceInsert = CarveArray( cursor, sizeof( float ) * n );
	const uint64 offLookAhead = CarveArray( cursor, sizeof( float ) * n );
	const uint64 offFatBounds = CarveArray( cursor, sizeof( sxBounds_t ) * n );
	const uint64 offCalmRef0 = CarveArray( cursor, sizeof( idVec3 ) * n );
	const uint64 offCalmRef1 = CarveArray( cursor, sizeof( idVec3 ) * n );
	const uint64 offCalmRef2 = CarveArray( cursor, sizeof( idVec3 ) * n );
	const uint64 offSupport = CarveArray( cursor, sizeof( sxSupport_t ) * n );

	const uint64 offMeta = CarveArray( cursor, sizeof( sxSlotMeta_t ) * n );
	const uint64 offShapeCache = CarveArray( cursor, sizeof( sxShapeCache_t ) * ( uint64 )shapeCapacity );
	const uint64 totalBytes = ( cursor + 15ULL ) & ~15ULL;

	byte* base = ( byte* )Mem_ClearedAlloc( ( size_t )totalBytes, TAG_PHYSICS );
	if( base == NULL )
	{
		return SX_CAPACITY;
	}

	pool.position = ( idVec3* )( base + offPosition );
	pool.orientation = ( idQuat* )( base + offOrientation );
	pool.axis = ( idMat3* )( base + offAxis );
	pool.linearVelocity = ( idVec3* )( base + offLinearVelocity );
	pool.angularVelocity = ( idVec3* )( base + offAngularVelocity );
	pool.invMass = ( float* )( base + offInvMass );
	pool.invInertiaLocal = ( idVec3* )( base + offInvInertiaLocal );
	pool.invInertiaWorld = ( idMat3* )( base + offInvInertiaWorld );
	pool.flags = ( uint32* )( base + offFlags );
	pool.island = ( sxBodyHandle_t* )( base + offIsland );
	pool.travel = ( float* )( base + offTravel );

	pool.mass = ( float* )( base + offMass );
	pool.inertiaLocal = ( idVec3* )( base + offInertiaLocal );
	pool.shape = ( uint32* )( base + offShape );
	pool.material = ( uint32* )( base + offMaterial );
	pool.group = ( uint32* )( base + offGroup );
	pool.owner = ( uint32* )( base + offOwner );
	pool.shapeToBody = ( sxPose_t* )( base + offShapeToBody );
	pool.firstPair = ( uint32* )( base + offFirstPair );
	pool.advertisedVelocity = ( idVec3* )( base + offAdvertisedVelocity );
	pool.advertisedTolerance = ( float* )( base + offAdvertisedTolerance );
	pool.advertisedSpin = ( float* )( base + offAdvertisedSpin );
	pool.travelSinceInsert = ( float* )( base + offTravelSinceInsert );
	pool.lookAhead = ( float* )( base + offLookAhead );
	pool.fatBounds = ( sxBounds_t* )( base + offFatBounds );
	pool.calmRef[0] = ( idVec3* )( base + offCalmRef0 );
	pool.calmRef[1] = ( idVec3* )( base + offCalmRef1 );
	pool.calmRef[2] = ( idVec3* )( base + offCalmRef2 );
	pool.support = ( sxSupport_t* )( base + offSupport );

	pool.meta = ( sxSlotMeta_t* )( base + offMeta );
	pool.shapeCache = ( sxShapeCache_t* )( base + offShapeCache );

	pool.capacity = bodyCapacity;
	pool.shapeCapacity = shapeCapacity;
	pool.shapeCount = 0U;
	pool.inertiaFloor = inertiaFloor;
	pool.block = base;
	pool.blockBytes = totalBytes;

	for( uint32 i = 0; i < bodyCapacity; i++ )
	{
		pool.meta[i].nextFree = ( i + 1U < bodyCapacity ) ? ( i + 1U ) : SX_ABSENT_INDEX;
		pool.meta[i].generation = 1U;
		pool.meta[i].state = SX_SLOT_FREE;
		pool.meta[i].reserved = 0U;
		pool.firstPair[i] = SX_ABSENT_INDEX;
	}
	pool.freeHead = 0U;
	pool.freeTail = bodyCapacity - 1U;
	return SX_OK;
}

void Body_ShutdownPool( sxBodyPool_t& pool )
{
	if( pool.block != NULL )
	{
		Mem_Free16( pool.block );
	}
	memset( &pool, 0, sizeof( pool ) );
}

// ============================================================================
// Mass construction
// ============================================================================

sxStatus_t Body_MassFromTraceModel( const idTraceModel& trm, const float density, sxMass_t& outMass, bool* outIsFallback )
{
	sxFpScope_t fp;

	memset( &outMass, 0, sizeof( outMass ) );
	if( outIsFallback != NULL )
	{
		*outIsFallback = false;
	}
	if( !IsFiniteF( density ) || !( density > 0.0f ) || ( trm.type == TRM_INVALID ) || !ValidateTraceModel( trm ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	float mass = 0.0f;
	idVec3 center( 0.0f, 0.0f, 0.0f );
	idMat3 inertia( 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f );
	trm.GetMassProperties( density, mass, center, inertia );

	if( IsExactFallback( mass, center, inertia ) )
	{
		// a true volume scales to zero mass at density zero; the fallback stays one
		float probeMass = 0.0f;
		idVec3 probeCenter( 0.0f, 0.0f, 0.0f );
		idMat3 probeInertia( 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f );
		trm.GetMassProperties( 0.0f, probeMass, probeCenter, probeInertia );
		outMass.mass = mass;
		outMass.center = center;
		outMass.inertiaAtCenter = inertia;
		if( outIsFallback != NULL )
		{
			*outIsFallback = ( probeMass != 0.0f );
		}
		return SX_OK;
	}

	sxMass_t canon;
	if( !CanonF( mass, canon.mass ) || !CanonVec3( center, canon.center ) || !CanonMat3( inertia, canon.inertiaAtCenter ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	if( !( canon.mass > 0.0f ) )
	{
		return SX_NUMERICAL_FAILURE;
	}

	// a materially indefinite tensor fails the same eigen gate the shape cache uses
	double T[3][3];
	for( int a = 0; a < 3; a++ )
	{
		for( int b = 0; b < 3; b++ )
		{
			T[a][b] = canon.inertiaAtCenter[a][b];
		}
	}
	double lambda[3];
	double e[3][3];
	if( !PrincipalFrame( T, lambda, e ) )
	{
		return SX_NUMERICAL_FAILURE;
	}

	outMass = canon;
	return SX_OK;
}

sxStatus_t Body_MassFromBall( const float radius, const float density, sxMass_t& outMass )
{
	sxFpScope_t fp;

	memset( &outMass, 0, sizeof( outMass ) );
	if( !IsFiniteF( radius ) || !( radius > 0.0f ) || !IsFiniteF( density ) || !( density > 0.0f ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	const double r = radius;
	const double m = ( double )density * ( ( 4.0 * SX_PI_D * r * r * r ) / 3.0 );
	const double moment = 0.4 * m * r * r;

	sxMass_t out;
	memset( &out, 0, sizeof( out ) );
	float diag = 0.0f;
	if( !NarrowF( m, out.mass ) || !( out.mass > 0.0f ) || !NarrowF( moment, diag ) || !( diag > 0.0f ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	out.inertiaAtCenter[0][0] = diag;
	out.inertiaAtCenter[1][1] = diag;
	out.inertiaAtCenter[2][2] = diag;
	outMass = out;
	return SX_OK;
}

/*
================
Body_BuildShapeAggregate

Pass 1 finds the compound COM, pass 2 adds each rotated child tensor plus
exactly one COM-to-compound shift, all binary64 in fixed piece and X, Y, Z
order. The aggregate is narrowed once.
================
*/
sxStatus_t Body_BuildShapeAggregate( const sxMass_t* pieceMass, const bool* pieceIsFallback, sxShape_t& inOutShape )
{
	sxFpScope_t fp;

	const uint32 count = inOutShape.count;
	if( ( pieceMass == NULL ) || ( count == 0U ) || ( count > SX_MAX_SHAPE_PIECES ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	double s[SX_MAX_SHAPE_PIECES][3];
	double U[SX_MAX_SHAPE_PIECES][3][3];
	double totalMass = 0.0;
	double moment[3] = { 0.0, 0.0, 0.0 };
	for( uint32 p = 0; p < count; p++ )
	{
		const sxMass_t& pm = pieceMass[p];
		const sxPose_t& pose = inOutShape.pieces[p].pieceToShape;
		if( !IsFiniteF( pm.mass ) || ( pm.mass < 0.0f ) || !IsFiniteVec3( pm.center ) ||
				!IsFiniteVec3( pose.position ) || !IsFiniteQuat( pose.orientation ) )
		{
			return SX_INVALID_ARGUMENT;
		}
		for( int i = 0; i < 3; i++ )
		{
			if( !IsFiniteVec3( pm.inertiaAtCenter[i] ) )
			{
				return SX_INVALID_ARGUMENT;
			}
		}
		const idMat3 rot = pose.orientation.ToMat3();
		for( int i = 0; i < 3; i++ )
		{
			for( int a = 0; a < 3; a++ )
			{
				U[p][i][a] = rot[i][a];
			}
		}
		for( int a = 0; a < 3; a++ )
		{
			s[p][a] = ( double )pose.position[a] + ( ( ( U[p][0][a] * pm.center.x ) + ( U[p][1][a] * pm.center.y ) ) + ( U[p][2][a] * pm.center.z ) );
		}
		if( ( pieceIsFallback != NULL ) && pieceIsFallback[p] )
		{
			continue;
		}
		const double m = pm.mass;
		totalMass += m;
		moment[0] += m * s[p][0];
		moment[1] += m * s[p][1];
		moment[2] += m * s[p][2];
	}

	if( totalMass == 0.0 )
	{
		// collision-only aggregate
		inOutShape.volume = 0.0f;
		inOutShape.unitDensityCOM.Set( 0.0f, 0.0f, 0.0f );
		inOutShape.unitDensityInertiaAtCOM = idMat3( 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f );
		return SX_OK;
	}

	const double C[3] = { moment[0] / totalMass, moment[1] / totalMass, moment[2] / totalMass };

	static const int ENTRY[6][2] = { { 0, 0 }, { 1, 1 }, { 2, 2 }, { 0, 1 }, { 0, 2 }, { 1, 2 } };
	double T[6] = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
	for( uint32 p = 0; p < count; p++ )
	{
		if( ( pieceIsFallback != NULL ) && pieceIsFallback[p] )
		{
			continue;
		}
		const sxMass_t& pm = pieceMass[p];
		const double m = pm.mass;
		const double d[3] = { s[p][0] - C[0], s[p][1] - C[1], s[p][2] - C[2] };
		const double dd = ( ( d[0] * d[0] ) + ( d[1] * d[1] ) ) + ( d[2] * d[2] );
		for( int e = 0; e < 6; e++ )
		{
			const int a = ENTRY[e][0];
			const int b = ENTRY[e][1];
			// ( U I U^T )ab = sum_k sum_l U[k][a] I[k][l] U[l][b]
			double rotated = 0.0;
			for( int k = 0; k < 3; k++ )
			{
				for( int l = 0; l < 3; l++ )
				{
					rotated += ( U[p][k][a] * ( double )pm.inertiaAtCenter[k][l] ) * U[p][l][b];
				}
			}
			const double shift = m * ( ( ( a == b ) ? dd : 0.0 ) - ( d[a] * d[b] ) );
			T[e] += rotated + shift;
		}
	}

	float volume = 0.0f;
	idVec3 com( 0.0f, 0.0f, 0.0f );
	idMat3 tensor( 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f );
	if( !NarrowF( totalMass, volume ) || !( volume > 0.0f ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	for( int a = 0; a < 3; a++ )
	{
		if( !NarrowF( C[a], com[a] ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
	}
	for( int e = 0; e < 6; e++ )
	{
		float f = 0.0f;
		if( !NarrowF( T[e], f ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		tensor[ENTRY[e][0]][ENTRY[e][1]] = f;
		tensor[ENTRY[e][1]][ENTRY[e][0]] = f;
	}

	inOutShape.volume = volume;
	inOutShape.unitDensityCOM = com;
	inOutShape.unitDensityInertiaAtCOM = tensor;
	return SX_OK;
}

/*
================
Body_BuildShapeCache

Principal frame of the saved unit-density COM tensor, the fixed authored-shape
to body transform, and the outward surface radius about the COM.
================
*/
sxStatus_t Body_BuildShapeCache( const sxShape_t& shape, const sxHull_t* hulls, const uint32 hullCount, sxShapeCache_t& out )
{
	sxFpScope_t fp;

	memset( &out, 0, sizeof( out ) );
	out.shapeToBody.orientation.w = 1.0f;

	if( ( hulls == NULL ) || ( shape.count == 0U ) || ( shape.count > SX_MAX_SHAPE_PIECES ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !IsFiniteF( shape.volume ) || ( shape.volume < 0.0f ) || !IsFiniteVec3( shape.unitDensityCOM ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	for( int a = 0; a < 3; a++ )
	{
		if( !IsFiniteVec3( shape.unitDensityInertiaAtCOM[a] ) )
		{
			return SX_INVALID_ARGUMENT;
		}
	}

	const double C[3] = { shape.unitDensityCOM.x, shape.unitDensityCOM.y, shape.unitDensityCOM.z };
	idQuat rotation( 0.0f, 0.0f, 0.0f, 1.0f );
	idVec3 moments( 0.0f, 0.0f, 0.0f );
	idVec3 translation( 0.0f, 0.0f, 0.0f );
	idMat3 stored( 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f );

	if( shape.volume > 0.0f )
	{
		double T[3][3];
		for( int a = 0; a < 3; a++ )
		{
			for( int b = 0; b < 3; b++ )
			{
				if( shape.unitDensityInertiaAtCOM[a][b] != shape.unitDensityInertiaAtCOM[b][a] )
				{
					return SX_INVALID_ARGUMENT;
				}
				T[a][b] = shape.unitDensityInertiaAtCOM[a][b];
			}
		}

		double lambda[3];
		double e[3][3];
		if( !PrincipalFrame( T, lambda, e ) )
		{
			return SX_NUMERICAL_FAILURE;
		}

		// P = [e0 e1 e2] maps body to shape; shapeToBody stores P^T, whose image of shape axis i is ( e0[i], e1[i], e2[i] )
		idMat3 transpose;
		for( int i = 0; i < 3; i++ )
		{
			for( int j = 0; j < 3; j++ )
			{
				transpose[i][j] = ( float )e[j][i];
			}
		}
		if( !QuatFromMat3( transpose, rotation ) || !AxisFromQuat( rotation, stored ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		for( int i = 0; i < 3; i++ )
		{
			if( !NarrowF( lambda[i], moments[i] ) || ( moments[i] < 0.0f ) )
			{
				return SX_NUMERICAL_FAILURE;
			}
		}

		// acceptance gates on the stored rotation: handedness, orthogonality, pre-floor residual
		double A[3][3];
		for( int i = 0; i < 3; i++ )
		{
			for( int a = 0; a < 3; a++ )
			{
				A[i][a] = stored[i][a];
			}
		}
		const double det = ( A[0][0] * ( ( A[1][1] * A[2][2] ) - ( A[1][2] * A[2][1] ) ) ) -
						   ( A[0][1] * ( ( A[1][0] * A[2][2] ) - ( A[1][2] * A[2][0] ) ) ) +
						   ( A[0][2] * ( ( A[1][0] * A[2][1] ) - ( A[1][1] * A[2][0] ) ) );
		if( !( det > 0.0 ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		double scale = 0.0;
		for( int i = 0; i < 3; i++ )
		{
			for( int j = 0; j < 3; j++ )
			{
				const double dot = ( ( A[i][0] * A[j][0] ) + ( A[i][1] * A[j][1] ) ) + ( A[i][2] * A[j][2] );
				if( AbsD( dot - ( ( i == j ) ? 1.0 : 0.0 ) ) > FRAME_ORTHO_TOL )
				{
					return SX_NUMERICAL_FAILURE;
				}
				scale = ( AbsD( T[i][j] ) > scale ) ? AbsD( T[i][j] ) : scale;
			}
		}
		for( int j = 0; j < 3; j++ )
		{
			// body axis j in shape coordinates is ( A[0][j], A[1][j], A[2][j] )
			const double ej[3] = { A[0][j], A[1][j], A[2][j] };
			for( int a = 0; a < 3; a++ )
			{
				const double te = ( ( T[a][0] * ej[0] ) + ( T[a][1] * ej[1] ) ) + ( T[a][2] * ej[2] );
				if( AbsD( te - ( ( double )moments[j] * ej[a] ) ) > FRAME_RESIDUAL_TOL * scale )
				{
					return SX_NUMERICAL_FAILURE;
				}
			}
		}

		// translation from the stored rotation and -C
		for( int a = 0; a < 3; a++ )
		{
			const double t = ( ( A[0][a] * -C[0] ) + ( A[1][a] * -C[1] ) ) + ( A[2][a] * -C[2] );
			if( !NarrowF( t, translation[a] ) )
			{
				return SX_NUMERICAL_FAILURE;
			}
		}
	}
	else
	{
		// wholly collision-only geometry keeps the authored frame
		if( !IsZeroVec3( shape.unitDensityCOM ) )
		{
			return SX_INVALID_ARGUMENT;
		}
		for( int a = 0; a < 3; a++ )
		{
			if( !IsZeroVec3( shape.unitDensityInertiaAtCOM[a] ) )
			{
				return SX_INVALID_ARGUMENT;
			}
		}
	}

	// surface radius: every piece's core vertices placed in the body frame, plus that piece's radius
	double radius = 0.0;
	for( uint32 p = 0; p < shape.count; p++ )
	{
		const sxPiece_t& piece = shape.pieces[p];
		if( ( piece.hull == 0U ) || ( piece.hull > hullCount ) ||
				!IsFiniteVec3( piece.pieceToShape.position ) || !IsFiniteQuat( piece.pieceToShape.orientation ) )
		{
			return SX_INVALID_ARGUMENT;
		}
		const sxHull_t& hull = hulls[piece.hull - 1U];
		if( ( hull.numVerts == 0U ) || ( hull.numVerts > SX_MAX_HULL_VERTS ) || !IsFiniteF( hull.radius ) || ( hull.radius < 0.0f ) )
		{
			return SX_INVALID_ARGUMENT;
		}
		const idMat3 pieceRot = piece.pieceToShape.orientation.ToMat3();
		for( uint32 v = 0; v < hull.numVerts; v++ )
		{
			const double local[3] = { hull.x[v], hull.y[v], hull.z[v] };
			double sp[3];
			for( int a = 0; a < 3; a++ )
			{
				sp[a] = ( double )piece.pieceToShape.position[a] + ( ( ( ( double )pieceRot[0][a] * local[0] ) + ( ( double )pieceRot[1][a] * local[1] ) ) + ( ( double )pieceRot[2][a] * local[2] ) );
			}
			double bp[3];
			for( int a = 0; a < 3; a++ )
			{
				bp[a] = ( double )translation[a] + ( ( ( ( double )stored[0][a] * sp[0] ) + ( ( double )stored[1][a] * sp[1] ) ) + ( ( double )stored[2][a] * sp[2] ) );
			}
			const double r = LengthD( bp[0], bp[1], bp[2] ) + ( double )hull.radius;
			if( !IsFiniteD( r ) )
			{
				return SX_NUMERICAL_FAILURE;
			}
			radius = ( r > radius ) ? r : radius;
		}
	}
	const float surfaceRadius = ( radius > 0.0 ) ? SX_RoundUpF32( radius * OUTWARD_SCALE ) : 0.0f;
	if( !IsFiniteF( surfaceRadius ) )
	{
		return SX_NUMERICAL_FAILURE;
	}

	out.shapeToBody.position = translation;
	out.shapeToBody.orientation = rotation;
	out.unitMoments = moments;
	out.surfaceRadius = surfaceRadius;
	return SX_OK;
}

sxStatus_t Body_RegisterShape( sxBodyPool_t& pool, const sxShape_t& shape, const sxHull_t* hulls, const uint32 hullCount, uint32& outShapeId )
{
	outShapeId = 0U;
	if( pool.shapeCache == NULL )
	{
		return SX_NOT_INITIALIZED;
	}
	if( pool.shapeCount >= pool.shapeCapacity )
	{
		return SX_CAPACITY;
	}
	sxShapeCache_t entry;
	const sxStatus_t status = Body_BuildShapeCache( shape, hulls, hullCount, entry );
	if( status != SX_OK )
	{
		return status;
	}
	pool.shapeCache[pool.shapeCount] = entry;
	pool.shapeCount++;
	outShapeId = pool.shapeCount;
	return SX_OK;
}

// ============================================================================
// Slot lifecycle
// ============================================================================

sxStatus_t Body_Resolve( const sxBodyPool_t& pool, const sxBodyHandle_t h, const bool allowReserved, uint32& outIndex )
{
	outIndex = SX_ABSENT_INDEX;
	if( pool.meta == NULL )
	{
		return SX_NOT_INITIALIZED;
	}
	const uint32 generation = SX_HandleGen( h );
	if( generation == 0U )
	{
		return SX_INVALID_ARGUMENT;
	}
	const uint32 index = SX_HandleIndex( h );
	if( index >= pool.capacity )
	{
		return SX_INVALID_ARGUMENT;
	}
	const sxSlotMeta_t& m = pool.meta[index];
	if( m.generation != generation )
	{
		return SX_STALE;
	}
	if( ( m.state != SX_SLOT_LIVE ) && !( allowReserved && ( m.state == SX_SLOT_RESERVED ) ) )
	{
		return SX_STALE;
	}
	outIndex = index;
	return SX_OK;
}

sxStatus_t Body_ValidateDef( const sxBodyPool_t& pool, const sxBodyAssets_t& assets, const sxBodyDef_t& def )
{
	sxFpScope_t fp;

	if( pool.meta == NULL )
	{
		return SX_NOT_INITIALIZED;
	}
	bodyRecord_t rec;
	return BuildBodyRecord( pool, assets, def, rec );
}

sxStatus_t Body_Reserve( sxBodyPool_t& pool, const sxBodyAssets_t& assets, const sxBodyDef_t& def, sxBodyHandle_t& outHandle )
{
	sxFpScope_t fp;

	outHandle = SX_BodyHandleInvalid();
	if( pool.meta == NULL )
	{
		return SX_NOT_INITIALIZED;
	}
	bodyRecord_t rec;
	const sxStatus_t status = BuildBodyRecord( pool, assets, def, rec );
	if( status != SX_OK )
	{
		return status;
	}
	const uint32 index = pool.freeHead;
	if( index == SX_ABSENT_INDEX )
	{
		return SX_CAPACITY;
	}
	sxSlotMeta_t& m = pool.meta[index];
	pool.freeHead = m.nextFree;
	if( pool.freeHead == SX_ABSENT_INDEX )
	{
		pool.freeTail = SX_ABSENT_INDEX;
	}
	m.nextFree = SX_ABSENT_INDEX;
	m.state = SX_SLOT_RESERVED;
	outHandle = SX_MakeBodyHandle( index, m.generation );
	return SX_OK;
}

sxStatus_t Body_ActivateReserved( sxBodyPool_t& pool, const sxBodyAssets_t& assets, const sxBodyHandle_t h, const sxBodyDef_t& def )
{
	sxFpScope_t fp;

	uint32 index = SX_ABSENT_INDEX;
	const sxStatus_t resolved = Body_Resolve( pool, h, true, index );
	if( resolved != SX_OK )
	{
		return resolved;
	}
	if( pool.meta[index].state != SX_SLOT_RESERVED )
	{
		return SX_INVALID_ARGUMENT;
	}
	bodyRecord_t rec;
	const sxStatus_t status = BuildBodyRecord( pool, assets, def, rec );
	if( status != SX_OK )
	{
		return status;
	}
	WriteRecord( pool, index, rec );
	pool.shape[index] = def.shape;
	pool.material[index] = def.material;
	pool.group[index] = def.group;
	pool.owner[index] = def.owner;
	InitForeignFields( pool, index, h );
	pool.meta[index].state = SX_SLOT_LIVE;
	return SX_OK;
}

sxStatus_t Body_Create( sxBodyPool_t& pool, const sxBodyAssets_t& assets, const sxBodyDef_t& def, sxBodyHandle_t& outHandle )
{
	sxBodyHandle_t h = SX_BodyHandleInvalid();
	const sxStatus_t reserved = Body_Reserve( pool, assets, def, h );
	outHandle = SX_BodyHandleInvalid();
	if( reserved != SX_OK )
	{
		return reserved;
	}
	const sxStatus_t activated = Body_ActivateReserved( pool, assets, h, def );
	if( activated != SX_OK )
	{
		// never published: return the slot unchanged to the ordered free list
		const uint32 index = SX_HandleIndex( h );
		pool.meta[index].state = SX_SLOT_FREE;
		InsertFree( pool, index );
		return activated;
	}
	outHandle = h;
	return SX_OK;
}

sxStatus_t Body_Destroy( sxBodyPool_t& pool, const sxBodyHandle_t h )
{
	uint32 index = SX_ABSENT_INDEX;
	const sxStatus_t resolved = Body_Resolve( pool, h, true, index );
	if( resolved != SX_OK )
	{
		if( resolved == SX_STALE )
		{
			pool.staleCount++;
		}
		return resolved;
	}
	sxSlotMeta_t& m = pool.meta[index];
	if( m.generation >= SX_HANDLE_GEN_MAX )
	{
		// retire instead of wrapping the 12-bit generation
		m.state = SX_SLOT_RETIRED;
		m.nextFree = SX_ABSENT_INDEX;
		return SX_OK;
	}
	m.generation = ( uint16 )( m.generation + 1U );
	m.state = SX_SLOT_FREE;
	InsertFree( pool, index );
	return SX_OK;
}

sxStatus_t Body_RestoreSlot( sxBodyPool_t& pool, const uint32 index, const uint32 generation, const uint32 state, const sxBodySaved_t* saved )
{
	sxFpScope_t fp;

	if( pool.meta == NULL )
	{
		return SX_NOT_INITIALIZED;
	}
	if( ( index >= pool.capacity ) || ( generation == 0U ) || ( generation > SX_HANDLE_GEN_MAX ) || ( state > SX_SLOT_RETIRED ) )
	{
		return SX_CORRUPT;
	}
	// A destroyed gen-4094 slot is legally FREE at generation 4095; only RETIRED requires gen == 4095.
	if( ( state == SX_SLOT_RETIRED ) && ( generation != SX_HANDLE_GEN_MAX ) )
	{
		return SX_CORRUPT;
	}

	if( state != SX_SLOT_LIVE )
	{
		pool.meta[index].generation = ( uint16 )generation;
		pool.meta[index].state = ( uint8 )state;
		pool.meta[index].nextFree = SX_ABSENT_INDEX;
		return SX_OK;
	}
	if( saved == NULL )
	{
		return SX_CORRUPT;
	}

	// validate everything before writing anything
	const uint32 motion = saved->flags & SX_BODY_MOTION_MASK;
	if( ( ( saved->flags & ~SX_BODY_FLAG_MASK ) != 0U ) || ( motion > SX_MOTION_RIGID ) ||
			( saved->shape == 0U ) || ( saved->shape > pool.shapeCount ) )
	{
		return SX_CORRUPT;
	}
	if( !IsFiniteVec3( saved->pose.position ) || !IsFiniteQuat( saved->pose.orientation ) ||
			!IsFiniteVec3( saved->velocity.linear ) || !IsFiniteVec3( saved->velocity.angular ) ||
			!IsFiniteVec3( saved->inertiaLocal ) || !IsFiniteF( saved->mass ) || !IsFiniteF( saved->travel ) || ( saved->travel < 0.0f ) )
	{
		return SX_CORRUPT;
	}
	// an already-valid saved quaternion is kept bit for bit; renormalizing would fork replay
	if( !QuatIsUnit( saved->pose.orientation ) )
	{
		return SX_CORRUPT;
	}

	bodyRecord_t rec;
	memset( &rec, 0, sizeof( rec ) );
	if( !CanonVec3( saved->pose.position, rec.position ) || !CanonQuat( saved->pose.orientation, rec.orientation ) ||
			!CanonVec3( saved->inertiaLocal, rec.inertiaLocal ) || !CanonF( saved->mass, rec.mass ) )
	{
		return SX_CORRUPT;
	}
	if( motion == SX_MOTION_RIGID )
	{
		const idVec3& I = rec.inertiaLocal;
		if( !( rec.mass > 0.0f ) || !( I.x > 0.0f ) || ( I.x > I.y ) || ( I.y > I.z ) )
		{
			return SX_CORRUPT;
		}
		for( int i = 0; i < 3; i++ )
		{
			if( !CanonF( 1.0f / I[i], rec.invInertiaLocal[i] ) || !( rec.invInertiaLocal[i] > 0.0f ) )
			{
				return SX_CORRUPT;
			}
		}
		if( !CanonF( 1.0f / rec.mass, rec.invMass ) || !( rec.invMass > 0.0f ) )
		{
			return SX_CORRUPT;
		}
	}
	else
	{
		if( ( rec.mass != 0.0f ) || !IsZeroVec3( rec.inertiaLocal ) )
		{
			return SX_CORRUPT;
		}
		if( ( motion == SX_MOTION_STATIC ) && ( !IsZeroVec3( saved->velocity.linear ) || !IsZeroVec3( saved->velocity.angular ) ) )
		{
			return SX_CORRUPT;
		}
	}
	if( !AxisFromQuat( rec.orientation, rec.axis ) )
	{
		return SX_CORRUPT;
	}
	WorldInvInertiaCore( rec.axis, rec.invInertiaLocal, rec.invInertiaWorld );
	rec.flags = saved->flags;
	rec.shapeToBody = pool.shapeCache[saved->shape - 1U].shapeToBody;
	float travel = 0.0f;
	CanonF( saved->travel, travel );

	// velocities go through the restore-mode writer, which leaves the saved dirty bits in place
	rec.velocity.linear.Set( 0.0f, 0.0f, 0.0f );
	rec.velocity.angular.Set( 0.0f, 0.0f, 0.0f );
	WriteRecord( pool, index, rec );
	pool.shape[index] = saved->shape;
	pool.material[index] = saved->material;
	pool.group[index] = saved->group;
	pool.owner[index] = saved->owner;
	pool.meta[index].generation = ( uint16 )generation;
	pool.meta[index].state = SX_SLOT_LIVE;
	pool.meta[index].nextFree = SX_ABSENT_INDEX;
	InitForeignFields( pool, index, SX_MakeBodyHandle( index, generation ) );
	pool.travel[index] = travel;
	return WriteVelocity( pool, index, saved->velocity, true, NULL );
}

sxStatus_t Body_RestoreForeignFields( sxBodyPool_t& pool, const uint32 index, const sxBodyForeignSaved_t& foreign )
{
	sxFpScope_t fp;

	if( pool.meta == NULL )
	{
		return SX_NOT_INITIALIZED;
	}
	if( ( index >= pool.capacity ) || ( pool.meta[index].state != SX_SLOT_LIVE ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	idVec3 advVel( 0.0f, 0.0f, 0.0f );
	float advTol = 0.0f;
	float advSpin = 0.0f;
	float travelSinceInsert = 0.0f;
	float lookAhead = 0.0f;
	sxBounds_t fat;
	idVec3 calm0( 0.0f, 0.0f, 0.0f );
	idVec3 calm1( 0.0f, 0.0f, 0.0f );
	idVec3 calm2( 0.0f, 0.0f, 0.0f );
	sxSupport_t sup;
	memset( &sup, 0, sizeof( sup ) );

	if( !CanonVec3( foreign.advertisedVelocity, advVel ) ||
		!CanonF( foreign.advertisedTolerance, advTol ) ||
		!CanonF( foreign.advertisedSpin, advSpin ) ||
		!CanonF( foreign.travelSinceInsert, travelSinceInsert ) ||
		!CanonF( foreign.lookAhead, lookAhead ) ||
		!CanonVec3( foreign.fatBounds[0], fat[0] ) ||
		!CanonVec3( foreign.fatBounds[1], fat[1] ) ||
		!CanonVec3( foreign.calmRef[0], calm0 ) ||
		!CanonVec3( foreign.calmRef[1], calm1 ) ||
		!CanonVec3( foreign.calmRef[2], calm2 ) ||
		!CanonF( foreign.support.normalLoad, sup.normalLoad ) ||
		!CanonF( foreign.support.share, sup.share ) ||
		!CanonVec3( foreign.support.supportNormal, sup.supportNormal ) ||
		!CanonF( foreign.support.effectiveMuS, sup.effectiveMuS ) )
	{
		return SX_CORRUPT;
	}

	if( ( advTol < 0.0f ) || ( advSpin < 0.0f ) || ( travelSinceInsert < 0.0f ) || ( lookAhead < 0.0f ) ||
		( fat[0].x > fat[1].x ) || ( fat[0].y > fat[1].y ) || ( fat[0].z > fat[1].z ) ||
		( sup.normalLoad < 0.0f ) || ( sup.share < 0.0f ) || ( sup.share > 1.0f ) || ( sup.effectiveMuS < 0.0f ) )
	{
		return SX_CORRUPT;
	}
	if( ( foreign.support.body.bits != 0U ) && !SX_HandleValid( foreign.support.body ) )
	{
		return SX_CORRUPT;
	}
	sup.body = foreign.support.body;

	pool.advertisedVelocity[index] = advVel;
	pool.advertisedTolerance[index] = advTol;
	pool.advertisedSpin[index] = advSpin;
	pool.travelSinceInsert[index] = travelSinceInsert;
	pool.lookAhead[index] = lookAhead;
	pool.fatBounds[index] = fat;
	pool.calmRef[0][index] = calm0;
	pool.calmRef[1][index] = calm1;
	pool.calmRef[2][index] = calm2;
	pool.support[index] = sup;
	return SX_OK;
}

sxStatus_t Body_RestoreFinish( sxBodyPool_t& pool )
{
	if( pool.meta == NULL )
	{
		return SX_NOT_INITIALIZED;
	}
	pool.freeHead = SX_ABSENT_INDEX;
	pool.freeTail = SX_ABSENT_INDEX;
	uint32 tail = SX_ABSENT_INDEX;
	for( uint32 i = 0; i < pool.capacity; i++ )
	{
		sxSlotMeta_t& m = pool.meta[i];
		if( ( m.generation == 0U ) || ( m.generation > SX_HANDLE_GEN_MAX ) || ( m.state > SX_SLOT_RETIRED ) )
		{
			return SX_CORRUPT;
		}
		m.nextFree = SX_ABSENT_INDEX;
		if( m.state != SX_SLOT_FREE )
		{
			continue;
		}
		if( tail == SX_ABSENT_INDEX )
		{
			pool.freeHead = i;
		}
		else
		{
			pool.meta[tail].nextFree = i;
		}
		tail = i;
	}
	pool.freeTail = tail;
	return SX_OK;
}

// ============================================================================
// Velocity ownership
// ============================================================================

sxStatus_t Body_SetVelocity( sxBodyPool_t& pool, const sxBodyHandle_t h, const sxVelocity_t& vel, const bool isRestore, bool* outDirtyChanged )
{
	sxFpScope_t fp;

	if( outDirtyChanged != NULL )
	{
		*outDirtyChanged = false;
	}
	uint32 index = SX_ABSENT_INDEX;
	const sxStatus_t resolved = Body_Resolve( pool, h, false, index );
	if( resolved != SX_OK )
	{
		return resolved;
	}
	return WriteVelocity( pool, index, vel, isRestore, outDirtyChanged );
}

sxStatus_t Body_ApplyImpulse( sxBodyPool_t& pool, const sxBodyHandle_t h, const idVec3& worldPoint, const idVec3& impulse, bool* outDirtyChanged )
{
	sxFpScope_t fp;

	if( outDirtyChanged != NULL )
	{
		*outDirtyChanged = false;
	}
	uint32 index = SX_ABSENT_INDEX;
	const sxStatus_t resolved = Body_Resolve( pool, h, false, index );
	if( resolved != SX_OK )
	{
		return resolved;
	}
	if( !IsFiniteVec3( worldPoint ) || !IsFiniteVec3( impulse ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	// prescribed endpoints and a zero impulse have zero response
	if( ( BodyMotion( pool, index ) != SX_MOTION_RIGID ) || IsZeroVec3( impulse ) )
	{
		return SX_OK;
	}

	const idVec3& x = pool.position[index];
	const idVec3& v = pool.linearVelocity[index];
	const idVec3& w = pool.angularVelocity[index];
	const idMat3& W = pool.invInertiaWorld[index];
	const float im = pool.invMass[index];

	const idVec3 r( worldPoint.x - x.x, worldPoint.y - x.y, worldPoint.z - x.z );
	const idVec3 torque = r.Cross( impulse );

	sxVelocity_t next;
	next.linear.Set( v.x + ( im * impulse.x ), v.y + ( im * impulse.y ), v.z + ( im * impulse.z ) );
	next.angular.Set( w.x + ( ( ( W[0][0] * torque.x ) + ( W[0][1] * torque.y ) ) + ( W[0][2] * torque.z ) ),
					  w.y + ( ( ( W[1][0] * torque.x ) + ( W[1][1] * torque.y ) ) + ( W[1][2] * torque.z ) ),
					  w.z + ( ( ( W[2][0] * torque.x ) + ( W[2][1] * torque.y ) ) + ( W[2][2] * torque.z ) ) );
	return WriteVelocity( pool, index, next, false, outDirtyChanged );
}

sxStatus_t Body_SetSleeping( sxBodyPool_t& pool, const sxBodyHandle_t h, const bool asleep )
{
	uint32 index = SX_ABSENT_INDEX;
	const sxStatus_t resolved = Body_Resolve( pool, h, false, index );
	if( resolved != SX_OK )
	{
		return resolved;
	}
	if( asleep )
	{
		pool.flags[index] |= SX_BODY_ASLEEP;
	}
	else
	{
		pool.flags[index] &= ~SX_BODY_ASLEEP;
	}
	return SX_OK;
}

sxStatus_t Body_SetTravel( sxBodyPool_t& pool, const sxBodyHandle_t h, const float travel )
{
	uint32 index = SX_ABSENT_INDEX;
	const sxStatus_t resolved = Body_Resolve( pool, h, false, index );
	if( resolved != SX_OK )
	{
		return resolved;
	}
	float canon = 0.0f;
	if( !CanonF( travel, canon ) || ( canon < 0.0f ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	pool.travel[index] = canon;
	return SX_OK;
}

sxStatus_t Body_ResetTickTravel( sxBodyPool_t& pool, const sxBodyHandle_t h )
{
	sxFpScope_t fp;
	uint32 index = SX_ABSENT_INDEX;
	const sxStatus_t resolved = Body_Resolve( pool, h, false, index );
	if( resolved != SX_OK )
	{
		return resolved;
	}
	pool.travel[index] = 0.0f;
	return SX_OK;
}

// ============================================================================
// Point transforms and frames
// ============================================================================

sxStatus_t Body_WorldPoint( const sxBodyPool_t& pool, const sxBodyHandle_t h, const idVec3& localPoint, idVec3& out )
{
	sxFpScope_t fp;

	uint32 index = SX_ABSENT_INDEX;
	const sxStatus_t resolved = Body_Resolve( pool, h, false, index );
	if( resolved != SX_OK )
	{
		return resolved;
	}
	const idVec3 rb = RotateF( pool.axis[index], localPoint );
	const idVec3& x = pool.position[index];
	out.Set( x.x + rb.x, x.y + rb.y, x.z + rb.z );
	return SX_OK;
}

sxStatus_t Body_LocalPoint( const sxBodyPool_t& pool, const sxBodyHandle_t h, const idVec3& worldPoint, idVec3& out )
{
	sxFpScope_t fp;

	uint32 index = SX_ABSENT_INDEX;
	const sxStatus_t resolved = Body_Resolve( pool, h, false, index );
	if( resolved != SX_OK )
	{
		return resolved;
	}
	const idMat3& A = pool.axis[index];
	const idVec3& x = pool.position[index];
	const idVec3 d( worldPoint.x - x.x, worldPoint.y - x.y, worldPoint.z - x.z );
	out.Set( ( ( A[0].x * d.x ) + ( A[0].y * d.y ) ) + ( A[0].z * d.z ),
			 ( ( A[1].x * d.x ) + ( A[1].y * d.y ) ) + ( A[1].z * d.z ),
			 ( ( A[2].x * d.x ) + ( A[2].y * d.y ) ) + ( A[2].z * d.z ) );
	return SX_OK;
}

sxStatus_t Body_VelocityAt( const sxBodyPool_t& pool, const sxBodyHandle_t h, const idVec3& worldPoint, idVec3& out )
{
	sxFpScope_t fp;

	uint32 index = SX_ABSENT_INDEX;
	const sxStatus_t resolved = Body_Resolve( pool, h, false, index );
	if( resolved != SX_OK )
	{
		return resolved;
	}
	const idVec3& x = pool.position[index];
	const idVec3& v = pool.linearVelocity[index];
	const idVec3 r( worldPoint.x - x.x, worldPoint.y - x.y, worldPoint.z - x.z );
	const idVec3 wr = pool.angularVelocity[index].Cross( r );
	out.Set( v.x + wr.x, v.y + wr.y, v.z + wr.z );
	return SX_OK;
}

/*
================
Body_PoseFromAuthored

Authored shape->world (O, S) to body pose: R = S P, x = O + S C. With the
engine's R( a * b ) = R( b ) R( a ), q_body = conj( q_shapeToBody ) * q_S and
x = O - R_body t because t = -P^T C.
================
*/
bool Body_PoseFromAuthored( const sxShapeCache_t& cache, const sxPose_t& authored, sxPose_t& outBody )
{
	sxFpScope_t fp;

	const idQuat& qs2b = cache.shapeToBody.orientation;
	const idQuat inverse( -qs2b.x, -qs2b.y, -qs2b.z, qs2b.w );
	idQuat unit( 0.0f, 0.0f, 0.0f, 1.0f );
	if( !SX_NormalizeQuat( inverse * authored.orientation, unit ) )
	{
		return false;
	}
	sxPose_t body;
	idMat3 A;
	if( !CanonQuat( unit, body.orientation ) || !AxisFromQuat( body.orientation, A ) )
	{
		return false;
	}
	const idVec3 rt = RotateF( A, cache.shapeToBody.position );
	const idVec3 x( authored.position.x - rt.x, authored.position.y - rt.y, authored.position.z - rt.z );
	if( !CanonVec3( x, body.position ) )
	{
		return false;
	}
	outBody = body;
	return true;
}

bool Body_PoseToAuthored( const sxShapeCache_t& cache, const sxPose_t& body, sxPose_t& outAuthored )
{
	sxFpScope_t fp;

	idQuat unit( 0.0f, 0.0f, 0.0f, 1.0f );
	if( !SX_NormalizeQuat( cache.shapeToBody.orientation * body.orientation, unit ) )
	{
		return false;
	}
	idMat3 A;
	if( !AxisFromQuat( body.orientation, A ) )
	{
		return false;
	}
	sxPose_t authored;
	const idVec3 rt = RotateF( A, cache.shapeToBody.position );
	const idVec3 o( body.position.x + rt.x, body.position.y + rt.y, body.position.z + rt.z );
	if( !CanonQuat( unit, authored.orientation ) || !CanonVec3( o, authored.position ) )
	{
		return false;
	}
	outAuthored = authored;
	return true;
}

// ============================================================================
// World inverse inertia, gyro boundary, travel
// ============================================================================

void Body_WorldInvInertia( const idMat3& axis, const idVec3& invInertiaLocal, idMat3& out )
{
	sxFpScope_t fp;
	WorldInvInertiaCore( axis, invInertiaLocal, out );
}

/*
================
Body_GyroBoundaryVelocity

SXR-71: angular momentum L = Iw_pre w is held across the boundary and
re-expressed through the turned inertia, w* = Iw_post^-1 L. If the rotational
energy would grow, w* is scaled by sqrt( E / E* ). Binary64 throughout, one
canonical narrowing.
================
*/
bool Body_GyroBoundaryVelocity( const idVec3& moments, const idMat3& preAxis, const idMat3& postAxis, const idVec3& angularVelocity, idVec3& outAngularVelocity )
{
	sxFpScope_t fp;
	return GyroBoundaryVelocityCore( moments, preAxis, postAxis, angularVelocity, outAngularVelocity );
}

float Body_ComputeSegmentTravel( const float h, const idVec3& linearVelocity, const idVec3& angularVelocity, const float surfaceRadius )
{
	sxFpScope_t fp;
	return ComputeSegmentTravelCore( h, linearVelocity, angularVelocity, surfaceRadius );
}

float Body_ComputeEndpointTravel( const idVec3& startPosition, const idMat3& startAxis, const idVec3& endPosition, const idMat3& endAxis, const float surfaceRadius )
{
	sxFpScope_t fp;
	return ComputeEndpointTravelCore( startPosition, startAxis, endPosition, endAxis, surfaceRadius );
}

// ============================================================================
// Candidate poses and commit
// ============================================================================

/*
================
Body_Integrate

Drift with the final velocity, x' = x + h v, and the constant-world-spin
increment q' = det.Normalize( q * ( -w_hat sin b, cos b ) ), b = h |w| / 2.
The engine action makes R( q * d ) = R( d ) R( q ), so a world increment
multiplies on the right with a negative vector part. Writes no state.
================
*/
sxStatus_t Body_Integrate( sxBodyPool_t& pool, const sxBodyHandle_t h, const float dt, sxPose_t& outCandidatePose, float& outTravel )
{
	sxFpScope_t fp;

	outTravel = 0.0f;
	uint32 index = SX_ABSENT_INDEX;
	const sxStatus_t resolved = Body_Resolve( pool, h, false, index );
	if( resolved != SX_OK )
	{
		return resolved;
	}
	const idVec3& x = pool.position[index];
	const idQuat& q = pool.orientation[index];
	outCandidatePose.position = x;
	outCandidatePose.orientation = q;
	if( !IsFiniteF( dt ) || !( dt > 0.0f ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	pool.bodiesVisited++;
	if( BodyMotion( pool, index ) == SX_MOTION_STATIC )
	{
		return SX_OK;
	}

	const idVec3& v = pool.linearVelocity[index];
	const idVec3& w = pool.angularVelocity[index];

	sxPose_t candidate;
	const idVec3 drift( x.x + ( dt * v.x ), x.y + ( dt * v.y ), x.z + ( dt * v.z ) );
	if( !CanonVec3( drift, candidate.position ) )
	{
		return SX_NUMERICAL_FAILURE;
	}

	if( IsZeroVec3( w ) )
	{
		candidate.orientation = q;
	}
	else
	{
		const double spin = LengthD( w.x, w.y, w.z );
		const float b = ( float )( ( ( double )dt * spin ) * 0.5 );
		idVec3 spinAxis( 0.0f, 0.0f, 0.0f );
		if( !IsFiniteF( b ) || !SX_NormalizeVec3( w, spinAxis ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		float s = 0.0f;
		float c = 0.0f;
		SX_SinCos( b, s, c );
		const idQuat delta( -spinAxis.x * s, -spinAxis.y * s, -spinAxis.z * s, c );
		idQuat unit( 0.0f, 0.0f, 0.0f, 1.0f );
		if( !SX_NormalizeQuat( q * delta, unit ) || !CanonQuat( unit, candidate.orientation ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
	}

	idMat3 endAxis;
	if( !AxisFromQuat( candidate.orientation, endAxis ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	const float radius = pool.shapeCache[pool.shape[index] - 1U].surfaceRadius;
	const float segment = ComputeSegmentTravelCore( dt, v, w, radius );
	const float endpoint = ComputeEndpointTravelCore( x, pool.axis[index], candidate.position, endAxis, radius );
	const float travel = ( endpoint > segment ) ? endpoint : segment;
	if( !IsFiniteF( travel ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	outCandidatePose = candidate;
	outTravel = travel;
	return SX_OK;
}

sxStatus_t Body_ComposeCandidate( const sxBodyPool_t& pool, const sxBodyHandle_t h, const idVec3& displacement, const idQuat& deltaRotation, sxPose_t& outCandidatePose )
{
	sxFpScope_t fp;

	uint32 index = SX_ABSENT_INDEX;
	const sxStatus_t resolved = Body_Resolve( pool, h, false, index );
	if( resolved != SX_OK )
	{
		return resolved;
	}
	if( !IsFiniteVec3( displacement ) || !IsFiniteQuat( deltaRotation ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	const idVec3& x = pool.position[index];
	sxPose_t candidate;
	const idVec3 moved( x.x + displacement.x, x.y + displacement.y, x.z + displacement.z );
	idQuat unit( 0.0f, 0.0f, 0.0f, 1.0f );
	if( !CanonVec3( moved, candidate.position ) || !SX_NormalizeQuat( pool.orientation[index] * deltaRotation, unit ) ||
			!CanonQuat( unit, candidate.orientation ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	outCandidatePose = candidate;
	return SX_OK;
}

sxStatus_t Body_ApplyGyroStepBoundary( sxBodyPool_t& pool, const sxBodyHandle_t h, const sxPose_t& postPose, bool* outDirtyChanged )
{
	sxFpScope_t fp;

	if( outDirtyChanged != NULL )
	{
		*outDirtyChanged = false;
	}
	uint32 index = SX_ABSENT_INDEX;
	const sxStatus_t resolved = Body_Resolve( pool, h, false, index );
	if( resolved != SX_OK )
	{
		return resolved;
	}
	pool.bodiesVisited++;
	const idVec3& moments = pool.inertiaLocal[index];
	if( ( BodyMotion( pool, index ) != SX_MOTION_RIGID ) || ( ( moments.x == moments.y ) && ( moments.y == moments.z ) ) )
	{
		// isotropic and prescribed bodies keep their spin bit for bit
		return SX_OK;
	}
	idQuat post( 0.0f, 0.0f, 0.0f, 1.0f );
	idMat3 postAxis;
	if( !QuatIsUnit( postPose.orientation ) || !CanonQuat( postPose.orientation, post ) || !AxisFromQuat( post, postAxis ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	sxVelocity_t vel;
	vel.linear = pool.linearVelocity[index];
	if( !GyroBoundaryVelocityCore( moments, pool.axis[index], postAxis, pool.angularVelocity[index], vel.angular ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	return WriteVelocity( pool, index, vel, false, outDirtyChanged );
}

sxStatus_t Body_CommitPose( sxBodyPool_t& pool, const sxBodyHandle_t h, const sxPose_t& pose, const float travel )
{
	sxFpScope_t fp;

	uint32 index = SX_ABSENT_INDEX;
	const sxStatus_t resolved = Body_Resolve( pool, h, false, index );
	if( resolved != SX_OK )
	{
		return resolved;
	}
	sxPose_t canon;
	float canonTravel = 0.0f;
	if( !IsFiniteVec3( pose.position ) || !IsFiniteQuat( pose.orientation ) || !QuatIsUnit( pose.orientation ) ||
			!CanonF( travel, canonTravel ) || ( canonTravel < 0.0f ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	idMat3 axis;
	if( !CanonVec3( pose.position, canon.position ) || !CanonQuat( pose.orientation, canon.orientation ) || !AxisFromQuat( canon.orientation, axis ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	idMat3 invWorld;
	WorldInvInertiaCore( axis, pool.invInertiaLocal[index], invWorld );

	pool.bodiesVisited++;
	pool.position[index] = canon.position;
	pool.orientation[index] = canon.orientation;
	pool.axis[index] = axis;
	pool.invInertiaWorld[index] = invWorld;
	// a repeated commit within the tick retains the greater bound
	pool.travel[index] = ( canonTravel > pool.travel[index] ) ? canonTravel : pool.travel[index];
	return SX_OK;
}

// ============================================================================
// Copied donor helpers (controllers_buoyancy.h:141-193, rigidbody_core.cpp:726-730)
// ============================================================================

// Rodrigues: v turned by 'angle' radians about the unit vector k
idVec3 SX_RotateVectorAxisAngle( const idVec3& v, const idVec3& k, const float angle )
{
	sxFpScope_t fp;

	const float c = SX_Cos( angle );
	const float s = SX_Sin( angle );
	return v * c + k.Cross( v ) * s + k * ( ( k * v ) * ( 1.0f - c ) );
}

idMat3 SX_Mat3FromAxisAngle( const idVec3& k, const float angle )
{
	const idVec3 x = SX_RotateVectorAxisAngle( idVec3( 1.0f, 0.0f, 0.0f ), k, angle );
	const idVec3 y = SX_RotateVectorAxisAngle( idVec3( 0.0f, 1.0f, 0.0f ), k, angle );
	const idVec3 z = SX_RotateVectorAxisAngle( idVec3( 0.0f, 0.0f, 1.0f ), k, angle );
	return idMat3( x, y, z );
}

// rows forward, left, up for a view yaw
idMat3 SX_Mat3FromYaw( const float yaw )
{
	sxFpScope_t fp;

	const float c = SX_Cos( yaw );
	const float s = SX_Sin( yaw );
	return idMat3( c, s, 0.0f, -s, c, 0.0f, 0.0f, 0.0f, 1.0f );
}

/*
================
SX_Mat3ToRotationVector

The world rotation, as axis * angle with angle in [0, PI], that turns the axes
'from' into 'to'. Donor limitation kept (M1-A §8.4): near a half turn the
reconstructed axis sign comes from the largest diagonal, not the skew part.
================
*/
bool SX_Mat3ToRotationVector( const idMat3& from, const idMat3& to, idVec3& out )
{
	sxFpScope_t fp;

	idMat3 q = to.Transpose() * from;
	idVec3 twiceSinAxis( q[2][1] - q[1][2], q[0][2] - q[2][0], q[1][0] - q[0][1] );
	float sine = 0.5f * SX_SqrtF( twiceSinAxis * twiceSinAxis );
	float cosine = 0.5f * ( q[0][0] + q[1][1] + q[2][2] - 1.0f );
	float angle = SX_ATan2( sine, cosine );
	if( sine > 1e-4f )
	{
		out = twiceSinAxis * ( 0.5f * angle / sine );
		return true;
	}
	if( cosine > 0.0f )
	{
		out = twiceSinAxis * 0.5f;
		return true;
	}
	int i = ( q[0][0] >= q[1][1] && q[0][0] >= q[2][2] ) ? 0 : ( ( q[1][1] >= q[2][2] ) ? 1 : 2 );
	idVec3 axis( q[0][i], q[1][i], q[2][i] );
	axis[i] += 1.0f;
	if( !SX_NormalizeVec3( axis ) )
	{
		out.Set( 0.0f, 0.0f, 0.0f );
		return false;
	}
	out = axis * angle;
	return true;
}

// IVP's damping form: linear for small steps, exponential for large ones, so it never overshoots.
float SX_DampingFactor( const float damping, const float dt )
{
	sxFpScope_t fp;

	const float k = damping * dt;
	return ( k < 0.25f ) ? 1.0f - k : idMath::Exp( -k );
}
