/*
===========================================================================

SinkX Deterministic Physics Engine
Private internal declarations shared across SinkX_manifold*.cpp.

===========================================================================
*/

#ifndef SINKX_MANIFOLD_LOCAL_H
#define SINKX_MANIFOLD_LOCAL_H

#include "SinkX_manifold.h"

#include <string.h>

namespace sxManifold
{

constexpr double SX_MF_EPS = 0x1.0p-52;
constexpr double SX_MF_REL_EPSILON = 1e-10;
constexpr double SX_MF_CCW_ERR = ( 3.0 + 16.0 * 0x1.0p-53 ) * 0x1.0p-53;
constexpr double SX_MF_TINY = 0x1.0p-900;
constexpr double SX_MF_DEPTH_PREFERENCE = 0.01;
constexpr double SX_MF_AXIS_AGREE = 4e-7;
constexpr double SX_MF_NORMAL_ALLOWANCE = 1e-6;
constexpr double SX_MF_PARALLEL_REL = 1e-12;
constexpr double SX_MF_BOX_BIAS = 1e-6;
constexpr double SX_MF_BOX_PARALLEL = 1e-3;
constexpr double SX_MF_BOX_FEATURE = 0.1;
constexpr uint32 SX_MF_NONE = 0xFFU;
constexpr uint32 SX_MF_W = SX_MANIFOLD_EXACT_WORDS;

/*
==============================================================================

	Scalar and vector helpers (binary64, fixed X,Y,Z sum order)

==============================================================================
*/

inline double MAbs( const double v )
{
	return ( v < 0.0 ) ? -v : v;
}

inline double MMax( const double a, const double b )
{
	return ( a > b ) ? a : b;
}

inline bool MFinite( const double v )
{
	uint64 bits;
	memcpy( &bits, &v, sizeof( bits ) );
	return ( bits & 0x7FF0000000000000ULL ) != 0x7FF0000000000000ULL;
}

inline bool MFiniteF( const float v )
{
	uint32 bits;
	memcpy( &bits, &v, sizeof( bits ) );
	return ( bits & 0x7F800000U ) != 0x7F800000U;
}

inline double MCanonD( const double v )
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

inline float MCanonF( const float v, bool& ok )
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

inline sxVec3d_t MV( const double x, const double y, const double z )
{
	sxVec3d_t v;
	v.x = x;
	v.y = y;
	v.z = z;
	return v;
}

inline sxVec3d_t MWiden( const idVec3& v )
{
	return MV( v.x, v.y, v.z );
}

inline sxVec3d_t MAdd( const sxVec3d_t& a, const sxVec3d_t& b )
{
	return MV( a.x + b.x, a.y + b.y, a.z + b.z );
}

inline sxVec3d_t MSub( const sxVec3d_t& a, const sxVec3d_t& b )
{
	return MV( a.x - b.x, a.y - b.y, a.z - b.z );
}

inline sxVec3d_t MScale( const sxVec3d_t& a, const double s )
{
	return MV( a.x * s, a.y * s, a.z * s );
}

inline double MDot( const sxVec3d_t& a, const sxVec3d_t& b )
{
	return ( ( a.x * b.x ) + ( a.y * b.y ) ) + ( a.z * b.z );
}

inline sxVec3d_t MCross( const sxVec3d_t& a, const sxVec3d_t& b )
{
	return MV( a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x );
}

inline double MMaxAbs3( const sxVec3d_t& a )
{
	return MMax( MAbs( a.x ), MMax( MAbs( a.y ), MAbs( a.z ) ) );
}

inline bool MFinite3( const sxVec3d_t& a )
{
	return MFinite( a.x ) && MFinite( a.y ) && MFinite( a.z );
}

inline sxVec3d_t MLerp( const sxVec3d_t& a, const sxVec3d_t& b, const double t )
{
	return MV( a.x + ( ( b.x - a.x ) * t ), a.y + ( ( b.y - a.y ) * t ), a.z + ( ( b.z - a.z ) * t ) );
}

// R v with R given by its three basis images (identical to the GJK composition).
inline sxVec3d_t MRotate( const sxVec3d_t r[3], const sxVec3d_t& v )
{
	return MV( ( ( r[0].x * v.x ) + ( r[1].x * v.y ) ) + ( r[2].x * v.z ),
			   ( ( r[0].y * v.x ) + ( r[1].y * v.y ) ) + ( r[2].y * v.z ),
			   ( ( r[0].z * v.x ) + ( r[1].z * v.y ) ) + ( r[2].z * v.z ) );
}

// R^T v.
inline sxVec3d_t MRotateT( const sxVec3d_t r[3], const sxVec3d_t& v )
{
	return MV( ( ( r[0].x * v.x ) + ( r[0].y * v.y ) ) + ( r[0].z * v.z ),
			   ( ( r[1].x * v.x ) + ( r[1].y * v.y ) ) + ( r[1].z * v.z ),
			   ( ( r[2].x * v.x ) + ( r[2].y * v.y ) ) + ( r[2].z * v.z ) );
}

inline bool MPoseFinite( const sxPose_t& p )
{
	return MFiniteF( p.position.x ) && MFiniteF( p.position.y ) && MFiniteF( p.position.z )
		   && MFiniteF( p.orientation.x ) && MFiniteF( p.orientation.y ) && MFiniteF( p.orientation.z )
		   && MFiniteF( p.orientation.w );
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

struct mfBox_t
{
	sxVec3d_t	center;
	sxVec3d_t	axis[3];
	double		halfSize[3];
	uint8		vertId[8];
	uint8		faceId[3][2];
	uint8		edgeId[3][2][2];
};

inline bool MAdmit( const float g, const double closing, const sxSettings_t& s )
{
	return ( g <= s.contactBand ) || ( ( double )g - closing <= ( double )s.restGap );
}

inline double MDet( const sxManifoldChartVertex_t& a, const sxManifoldChartVertex_t& b, const sxManifoldChartVertex_t& p )
{
	return ( ( b.x - a.x ) * ( p.y - a.y ) ) - ( ( b.y - a.y ) * ( p.x - a.x ) );
}

inline double MSegParam( const sxManifoldChartVertex_t& a, const sxManifoldChartVertex_t& b, const sxManifoldChartVertex_t& p )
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

inline void MChartPoint( const mfCtx_t& c, const sxVec3d_t& p, const uint32 vertex, sxManifoldChartVertex_t& out )
{
	memset( ( void* )&out, 0, sizeof( out ) );
	out.p = p;
	out.x = MDot( p, c.t1 );
	out.y = MDot( p, c.t2 );
	out.vertex = ( uint8 )vertex;
	out.nextEdge = ( uint8 )SX_ABSENT_ID;
}

inline double MClampD( const double v, const double lo, const double hi )
{
	return ( v < lo ) ? lo : ( ( v > hi ) ? hi : v );
}

// Defined in SinkX_manifold.cpp
uint64 MFeature( const mfCtx_t& c, const uint32 kind, const uint32 idA, const uint32 idB, const uint32 faceA, const uint32 faceB );
uint64 MVertexKey( const mfCtx_t& c, const uint32 s, const uint32 vid, const uint32 faceA, const uint32 faceB );
bool MGap( const mfFrame_t& f, const sxVec3d_t& nW, const sxVec3d_t& pA, const sxVec3d_t& pB, idVec3& lA, idVec3& lB, float& g );
void MEmit( mfCtx_t& c, const sxVec3d_t& pA, const sxVec3d_t& pB, const uint64 feature );
void MEmitCore( mfCtx_t& c, const uint32 sFirst, const sxVec3d_t& pFirst, const sxVec3d_t& pOther, const uint64 feature );
void MRecordPeak( mfCtx_t& c );

// Defined in SinkX_manifold_clip.cpp
int MOrient( mfCtx_t& c, const sxManifoldChartVertex_t& a, const sxManifoldChartVertex_t& b, const sxManifoldChartVertex_t& p );
bool MInside( const int8* row, const uint32 m );
int32 MFindEdge( const sxHull_t& h, const uint32 a, const uint32 b );
bool MBuildChart( mfCtx_t& c, const uint32 s, const uint32 face, sxManifoldChartVertex_t* out, uint32& outCount, const bool checkConvex );
bool MLift( mfCtx_t& c, const sxManifoldChartVertex_t* poly, const uint32 m, const int8* row,
			const sxManifoldChartVertex_t& p, sxVec3d_t& out );
bool MChartAgree( const mfCtx_t& c, const sxVec3d_t& p, const sxVec3d_t& q );
bool MFaceClip( mfCtx_t& c, const uint32 ref );
void MExtremes( mfCtx_t& c );
double MPieceTolerance( const mfCtx_t& c, const mfSide_t& sd );
double MFlatFlip( const mfSide_t& sd, const sxVec3d_t& dl );
uint32 MPickFaceCore( const double* d, const double* a, const uint32 numFaces, const double T, bool& outIsHint );
void MSelectWitnessFace( mfCtx_t& c, const uint32 s );
void MSelectAxisFace( mfCtx_t& c, const uint32 s );
double MSegDistSqr( const sxVec3d_t& p, const sxVec3d_t& a, const sxVec3d_t& b );
bool MExposedEdgePair( mfCtx_t& c, const bool useWitness );
void MSole( mfCtx_t& c );
bool MRankOneOrRimClip( mfCtx_t& c, const uint32 ref );
bool MOnChartSeg( const sxManifoldChartVertex_t& a, const sxManifoldChartVertex_t& b, const sxManifoldChartVertex_t& p );
bool MExposedLowerDim( mfCtx_t& c, const bool useWitness );

// Defined in SinkX_manifold_box.cpp
bool MRecognizeBox( const mfSide_t& sd, mfBox_t& out );
bool MBoxFastPath( mfCtx_t& c, const mfBox_t& boxA, const mfBox_t& boxB );

} // namespace sxManifold

#endif // SINKX_MANIFOLD_LOCAL_H
