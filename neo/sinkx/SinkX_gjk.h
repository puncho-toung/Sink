/*
===========================================================================

SinkX Deterministic Physics Engine
Scalar support and warm-started GJK distance between two convex pieces (M1-B §4.3).

===========================================================================
*/

#ifndef __SINKX_GJK_H__
#define __SINKX_GJK_H__

#include "SinkX_det.h"

static constexpr uint32 SX_GJK_MAX_ITERATIONS = 32U;

// Rigid transform as three binary64 basis images plus a translation: X = R[0]x + R[1]y + R[2]z + origin.
struct sxHullXform_t
{
	sxVec3d_t	basis[3];
	sxVec3d_t	origin;
};

// Basis images are the rows of idQuat::ToMat3, evaluated in binary64.
void		SX_PoseToXform( const sxPose_t& pose, sxHullXform_t& out );

// Gathers stored vertices by ID, widens, and transforms once.
void		SX_HullTransform( const sxHull_t& hull, const sxHullXform_t& xf, sxVec3d_t* outVerts );

// Maximizing vertex: score ((x*dx)+(y*dy))+(z*dz), strict improvement only, lowest ID on ties.
uint32		SX_HullSupport( const sxVec3d_t* verts, uint32 numVerts, const sxVec3d_t& dir, double& outScore );

// Distance with both piece transforms already expressed in A's COM frame. Normal points B toward A,
// witnesses are radius-offset surface points in A's COM coordinates.
sxStatus_t	SX_GJK_DistanceInA( const sxHull_t& hullA, const sxHullXform_t& xfA, const sxHull_t& hullB, const sxHullXform_t& xfB,
								const sxSimplexCache_t& cache, sxGjkResult_t& out );

// Distance from piece-to-COM and COM world poses. B's relative COM translation is R_A^T ( D(X_B) - D(X_A) ).
sxStatus_t	SX_GJK_Distance( const sxHull_t& hullA, const sxPose_t& pieceToComA, const sxPose_t& comWorldA,
							 const sxHull_t& hullB, const sxPose_t& pieceToComB, const sxPose_t& comWorldB,
							 const sxSimplexCache_t& cache, sxGjkResult_t& out );

#endif /* !__SINKX_GJK_H__ */
