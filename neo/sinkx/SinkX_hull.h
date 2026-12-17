/*
===========================================================================

SinkX Deterministic Physics Engine
Convex piece registration: hull construction and validation (M1-B §4.1-§4.2).

===========================================================================
*/

#ifndef __SINKX_HULL_H__
#define __SINKX_HULL_H__

#include "SinkX_det.h"

class idTraceModel;
class idPlane;

// Validates a complete hull record, including hand-filled ones (M1-B §4.1, I1-I3).
sxStatus_t	SX_HullValidate( const sxHull_t& hull );

// Builds a solid from a closed polyhedral mesh in the given coordinates. Vertex IDs are the input
// indices; loops may arrive in either winding and are oriented outward. No origin shift is applied.
sxStatus_t	SX_HullFromPolyhedron( const idVec3* verts, uint32 numVerts, const uint32* loopCounts, uint32 numFaces,
								   const uint32* loopVerts, sxHull_t& out );

// Trace model adapter. The piece origin is the binary32 midpoint of the vertex bounds (or the flat chart
// origin for TRM_POLYGON); outPieceToShape carries it.
sxStatus_t	SX_HullFromTraceModel( const idTraceModel& trm, sxHull_t& out, sxPose_t& outPieceToShape );

// Oriented convex winding (up to 64 points, numbered in input order) as a flat on (U0,V0,+Z=0).
sxStatus_t	SX_HullFromWinding( const idVec3* points, uint32 count, const idVec3& frontNormal, sxHull_t& out, sxPose_t& outPieceToShape );

// Brush from outward halfspaces m.X <= Dist() with model-space bounds as origin and scale hint (SXR-16).
sxStatus_t	SX_HullFromPlanes( const idPlane* planes, uint32 numPlanes, const sxBounds_t& bounds, sxHull_t& out, sxPose_t& outPieceToShape );

// Ball core: one explicit zero vertex swept by radius.
sxStatus_t	SX_HullFromBall( float radius, sxHull_t& out );

#endif /* !__SINKX_HULL_H__ */
