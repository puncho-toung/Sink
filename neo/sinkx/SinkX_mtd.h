/*
===========================================================================

SinkX Deterministic Physics Engine
Overlap depth / minimum translation distance between two convex pieces (M1-D2).

===========================================================================
*/

#ifndef __SINKX_MTD_H__
#define __SINKX_MTD_H__

#include "SinkX_det.h"
#include "SinkX_hull.h"
#include "SinkX_gjk.h"

// Geometric result classification written to sxMtd_t::status (M1-D2 §2).
enum sxMtdStatus_t : uint32
{
	SX_MTD_SEPARATED = 0U,
	SX_MTD_TOUCHING = 1U,
	SX_MTD_OVERLAP = 2U,
	SX_MTD_INDETERMINATE = 3U
};

static constexpr uint32 SX_MTD_EXACT_LIMBS = 128U;
static constexpr uint32 SX_MTD_EXACT_REGS = 64U;
static constexpr uint32 SX_MTD_NO_FACE = 255U;

/*
================================================
sxMtdDiagnostics_t
Per-query write-only counters.
================================================
*/
struct sxMtdDiagnostics_t
{
	uint32	parallelEdgePairs;
	uint32	strictEdgePairs;
	uint32	boundaryEdgePairs;
	uint32	outsideEdgePairs;
	uint32	reconstructionsA;
	uint32	reconstructionsB;
	uint32	exactFallbacks;
	uint32	exhausted;
	uint32	testedAxes;
	uint32	reserved;
};

// Physical facet: all incident stored vertices, ordering key, first noncollinear triple, bit 0 = flipped.
struct sxMtdFace_t
{
	uint64	vertexMask;
	uint32	orderKey;
	uint8	verts[3];
	uint8	flags;
};

// Maximal physical edge: sorted endpoints, incident physical faces and wing vertices (255 = absent flat side).
struct sxMtdEdge_t
{
	uint8	verts[2];
	uint8	faces[2];
	uint8	wings[2];
	uint8	pad[2];
};

// Signed exact dyadic: sign * limbs * 2^exp2, little-endian limbs, odd significand when nonzero.
struct sxMtdDyadic_t
{
	uint32	limbs[SX_MTD_EXACT_LIMBS];
	int32	exp2;
	uint16	used;
	uint8	sign;
	uint8	pad;
};

/*
================================================
sxMtdWorkspace_t
Fixed reusable query workspace. Every field is written and read by one query
and expires on return; nothing allocates during a query.
================================================
*/
struct sxMtdWorkspace_t
{
	sxVec3d_t		basis[2][3];								// piece basis images in A's COM frame
	sxVec3d_t		origin[2];									// piece origins in A's COM frame
	double			vertIv[2][SX_MAX_HULL_VERTS][6];			// outward enclosures of basis * v: lo/hi per X,Y,Z
	sxMtdFace_t		faces[2][SX_MAX_HULL_FACES];
	sxMtdEdge_t		edges[2][SX_MAX_HULL_EDGES];
	sxMtdDyadic_t	exact[SX_MTD_EXACT_REGS];
	uint32			stage[2][SX_MTD_EXACT_LIMBS];				// exact addition staging
	double			projLo[2][SX_MAX_HULL_VERTS];				// streamed projection enclosures
	double			projHi[2][SX_MAX_HULL_VERTS];
	uint16			numFaces[2];
	uint16			numEdges[2];
	uint32			forceExactExhaustOps;
	uint32			reserved;
};

static_assert( sizeof( sxMtdFace_t ) == 16, "sxMtdFace_t layout" );
static_assert( sizeof( sxMtdEdge_t ) == 8, "sxMtdEdge_t layout" );
static_assert( sizeof( sxMtdDyadic_t ) == 520, "sxMtdDyadic_t layout" );
static_assert( sizeof( sxMtdWorkspace_t ) <= 65536, "M1-D2 fixed workspace budget" );

void		SX_MTD_WorkspaceInit( sxMtdWorkspace_t& ws );

// Shortest translation of A (B fixed) reaching the boundary of collision, published in world axes.
// Invalid hulls or poses return SX_INVALID_ARGUMENT and leave outMtd untouched; a valid but undecidable
// query returns SX_OK with the complete indeterminate record.
sxStatus_t	SX_MTD_Query( const sxHull_t& hullA, const sxPose_t& pieceToComA, const sxPose_t& comWorldA,
						  const sxHull_t& hullB, const sxPose_t& pieceToComB, const sxPose_t& comWorldB,
						  sxMtd_t& outMtd, sxMtdWorkspace_t* workspace = NULL, sxMtdDiagnostics_t* outDiag = NULL );

#endif /* !__SINKX_MTD_H__ */
