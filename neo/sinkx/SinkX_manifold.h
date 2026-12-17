/*
===========================================================================

SinkX Deterministic Physics Engine
Manifolds: witness face selection, closed boundary-form clipping with feature
provenance, guarded OBB fast path, sole witness fallback, stable key sort,
donor reduction and one-exit publication (M1-D1 + SXR-7/15/26(c)).

===========================================================================
*/

#ifndef __SINKX_MANIFOLD_H__
#define __SINKX_MANIFOLD_H__

#include "SinkX_det.h"
#include "SinkX_hull.h"
#include "SinkX_gjk.h"

static constexpr uint32 SX_MANIFOLD_MAX_CANDIDATES = 128U;
static constexpr uint32 SX_MANIFOLD_CHART_VERTS = 64U;
static constexpr uint32 SX_MANIFOLD_BOX_RING = 16U;
static constexpr uint32 SX_MANIFOLD_EXACT_WORDS = 132U;
static constexpr uint32 SX_MANIFOLD_EXACT_BUFFERS = 12U;

// Test-only hook value honoured in sxManifoldWorkspace_t::hook; every other value is ignored.
static constexpr uint32 SX_MANIFOLD_HOOK_FORCE_EMPTY_CLIP = 0x45434C50U;

/*
================================================
Feature word unpack (M1-D1 §2). SX_PackFeature lives in SinkX_det.h.
Bits 63-58 pieceA, 57-52 pieceB, 51 canonicalRefSide, 50-44 faceA,
43-37 faceB, 36-34 kind, 33-26 idA, 25-18 idB, 17-0 reserved zero.
================================================
*/
inline uint32 SX_FeaturePieceA( const uint64 f )
{
	return ( uint32 )( ( f >> 58 ) & 0x3FULL );
}

inline uint32 SX_FeaturePieceB( const uint64 f )
{
	return ( uint32 )( ( f >> 52 ) & 0x3FULL );
}

inline uint32 SX_FeatureRefSide( const uint64 f )
{
	return ( uint32 )( ( f >> 51 ) & 0x1ULL );
}

inline uint32 SX_FeatureFaceA( const uint64 f )
{
	return ( uint32 )( ( f >> 44 ) & 0x7FULL );
}

inline uint32 SX_FeatureFaceB( const uint64 f )
{
	return ( uint32 )( ( f >> 37 ) & 0x7FULL );
}

inline uint32 SX_FeatureKind( const uint64 f )
{
	return ( uint32 )( ( f >> 34 ) & 0x7ULL );
}

inline uint32 SX_FeatureIdA( const uint64 f )
{
	return ( uint32 )( ( f >> 26 ) & 0xFFULL );
}

inline uint32 SX_FeatureIdB( const uint64 f )
{
	return ( uint32 )( ( f >> 18 ) & 0xFFULL );
}

inline uint32 SX_FeatureReserved( const uint64 f )
{
	return ( uint32 )( f & 0x3FFFFULL );
}

/*
================================================
sxManifoldCandidate_t
SXR-26(c) pre-reduction candidate, 64 bytes. Both anchors are in canonical
A's COM frame in binary64; gap is the widened published binary32 gap.
================================================
*/
struct sxManifoldCandidate_t
{
	sxVec3d_t	pA;
	sxVec3d_t	pB;
	double		gap;
	uint64		feature;
};

/*
================================================
sxManifoldPair_t
Borrowed geometry view of one canonically ordered piece pair at one pose.
pieceToCom composes piece->shape->body; comWorld is the body COM pose.
================================================
*/
struct sxManifoldPair_t
{
	sxBodyHandle_t	bodyA;
	sxBodyHandle_t	bodyB;
	uint32			pieceA;
	uint32			pieceB;
	sxPose_t		pieceToComA;
	sxPose_t		pieceToComB;
	sxPose_t		comWorldA;
	sxPose_t		comWorldB;
};

// Chart vertex (M1-D1 §2): posed point in A's frame, chart coordinates, vertex and outgoing registered edge IDs.
struct sxManifoldChartVertex_t
{
	sxVec3d_t	p;
	double		x;
	double		y;
	uint8		vertex;
	uint8		nextEdge;
	uint8		pad[6];
};

// Box clip node (M1-D1 §2): incident point, two defining (side,edge) pairs, optional (side,vertex), incoming segment.
struct sxManifoldBoxNode_t
{
	sxVec3d_t	incidentPoint;
	uint8		defSide0;
	uint8		defEdge0;
	uint8		defSide1;
	uint8		defEdge1;
	uint8		vertSide;
	uint8		vertId;
	uint8		segSide;
	uint8		segEdge;
};

enum sxManifoldPath_t : uint32
{
	SX_MANIFOLD_PATH_NONE = 0U,
	SX_MANIFOLD_PATH_EXCLUDED = 1U,
	SX_MANIFOLD_PATH_FACE_CLIP = 2U,
	SX_MANIFOLD_PATH_EDGE_PAIR = 3U,
	SX_MANIFOLD_PATH_BOX_FAST = 4U,
	SX_MANIFOLD_PATH_SOLE = 5U,
	SX_MANIFOLD_PATH_PLANE = 6U,
	SX_MANIFOLD_PATH_AXIS = 7U
};

/*
================================================
sxManifoldDiag_t
Observational per-call counters (M1-D1 §9 measurements). Never canonical.
================================================
*/
struct sxManifoldDiag_t
{
	uint32	path;
	uint32	rawCandidates;
	uint32	candidatesBeforeReduce;
	uint32	peakCandidates;
	uint32	sideTests;
	uint32	exactPredicateFallbacks;
	uint32	exactQuotients;
	uint32	boxFastPathUsed;
	uint32	boxFastPathRejected;
	uint32	soleFallbackUsed;
	uint32	edgePairUsed;
	uint32	earlyExcluded;
	uint32	faceA;
	uint32	faceB;
	uint32	certifiedA;
	uint32	certifiedB;
	uint32	refIsB;
	uint32	reserved;
};

/*
================================================
sxManifoldWorkspace_t
Fixed private working storage for one concurrent call (M1-D1 §2, §5 I7):
chart 2x64x48, candidates 128x64, side tables 2x64x64, plane distances
124x8, box rings 2x16x32, sort 2x128x16 + 256x4, exact scratch 12x132x4
= 36,000 bytes, plus diagnostics. No heap; reuse serially per worker.
candidateLimit values 1..128 lower the admitted-candidate capacity (forced
SX_CAPACITY tests); any other value means 128. hook is test-only.
================================================
*/
struct sxManifoldWorkspace_t
{
	sxManifoldChartVertex_t	chart[2][SX_MANIFOLD_CHART_VERTS];
	sxManifoldCandidate_t	candidates[SX_MANIFOLD_MAX_CANDIDATES];
	int8					sideIR[SX_MANIFOLD_CHART_VERTS][SX_MANIFOLD_CHART_VERTS];
	int8					sideRI[SX_MANIFOLD_CHART_VERTS][SX_MANIFOLD_CHART_VERTS];
	double					planeDist[SX_MAX_HULL_FACES];
	sxManifoldBoxNode_t		boxRing[2][SX_MANIFOLD_BOX_RING];
	sxSortItem_t			sortItems[2][SX_MANIFOLD_MAX_CANDIDATES];
	uint32					order[256];		// histogram budget; SX_RadixSort keeps its own, so this holds the sorted unique order
	uint32					exact[SX_MANIFOLD_EXACT_BUFFERS][SX_MANIFOLD_EXACT_WORDS];
	sxManifoldDiag_t		diag;
	uint32					candidateLimit;
	uint32					hook;
};

static_assert( sizeof( sxManifoldCandidate_t ) == 64, "sxManifoldCandidate_t ABI size" );
static_assert( sizeof( sxManifoldPair_t ) == 128, "sxManifoldPair_t size" );
static_assert( sizeof( sxManifoldChartVertex_t ) == 48, "sxManifoldChartVertex_t size" );
static_assert( sizeof( sxManifoldBoxNode_t ) == 32, "sxManifoldBoxNode_t size" );
static_assert( sizeof( sxManifoldDiag_t ) == 72, "sxManifoldDiag_t size" );
static_assert( offsetof( sxManifoldWorkspace_t, diag ) == 36000, "D1 private array budget" );

// Resets diagnostics, the capacity override and the hook.
void		SX_Manifold_WorkspaceInit( sxManifoldWorkspace_t& ws );

// §4.2 items 3-4: PhysX two-pass shortlist over signed plane distances and outward alignments.
// Returns the selected face; outIsHint reports the all-below-minus-T maximum-distance hint,
// which never certifies a face.
uint32		SX_Manifold_PickFace( const double* signedDist, const double* alignment, uint32 numFaces, double T, bool& outIsHint );

// Orders a physical pair canonically by (SX_HandleIndex, SX_HandleGen), carrying each piece, pose and
// hull with its body. Equal handles are rejected. Call before GJK and before SX_Manifold_Build.
sxStatus_t	SX_Manifold_CanonicalizeOrder( const sxManifoldPair_t& inPair, const sxHull_t& hullA, const sxHull_t& hullB,
										   sxManifoldPair_t& outPair, const sxHull_t*& outHullA, const sxHull_t*& outHullB,
										   bool& outSwapped );

// Accepted producer boundary (M1-0 §4, M1-D1 §1). measurement is SX_GJK_Distance on the same canonical pair and
// pose. Errors leave outManifold untouched; a successful exclusion publishes the zeroed empty result.
sxStatus_t	SX_Manifold_Build( const sxManifoldPair_t& pair, const sxHull_t& hullA, const sxHull_t& hullB,
							   const sxGjkResult_t& measurement, double closingTravel, const sxSettings_t& settings,
							   sxManifold_t& outManifold, sxManifoldWorkspace_t* workspace = NULL,
							   sxManifoldDiag_t* outDiag = NULL, bool forceGeneralPath = false );

// SXR-15 / M1-E §4.3: retention-only call on the same certified sample with
// C_keep = max( closingTravel, contactDrop - restGap ) (3*restGap at defaults).
// Supplies finite-feature geometry for old-point matching only; callers must never open an episode.
sxStatus_t	SX_Manifold_BuildRetention( const sxManifoldPair_t& pair, const sxHull_t& hullA, const sxHull_t& hullB,
										const sxGjkResult_t& measurement, double closingTravel, const sxSettings_t& settings,
										sxManifold_t& outManifold, sxManifoldWorkspace_t* workspace = NULL,
										sxManifoldDiag_t* outDiag = NULL, bool forceGeneralPath = false );

// SXR-26(c): admitted, key-sorted, deduplicated candidates before the four-point reduction, the published world
// normal, the actual reference side and whether the result is the sole kind-3 witness. Outputs untouched on error.
sxStatus_t	SX_Manifold_BuildCandidates( const sxManifoldPair_t& pair, const sxHull_t& hullA, const sxHull_t& hullB,
										 const sxGjkResult_t& measurement, double closingTravel, const sxSettings_t& settings,
										 sxManifoldCandidate_t* outCandidates, uint32 capacity, uint32& outCount,
										 idVec3& outNormal, bool& outRefIsB, bool& outSole,
										 sxManifoldWorkspace_t* workspace = NULL, sxManifoldDiag_t* outDiag = NULL,
										 bool forceGeneralPath = false );

// §4.5 items 3-5 on a strictly increasing candidate list of one pair: donor reduction and publication.
sxStatus_t	SX_Manifold_ReduceCandidates( const sxManifoldPair_t& pair, const sxManifoldCandidate_t* candidates, uint32 count,
										  const idVec3& worldNormalBtoA, bool refIsB, const sxSettings_t& settings,
										  sxManifold_t& outManifold );

// SXR-15 / §8.2: typed axis entry for a certified D2 direction (world, B toward A). No witness is used; only the
// independently constructed finite feature pair can be emitted, otherwise SX_NUMERICAL_FAILURE.
sxStatus_t	SX_Manifold_BuildFromAxis( const sxManifoldPair_t& pair, const sxHull_t& hullA, const sxHull_t& hullB,
									   const idVec3& worldNormalBtoA, double closingTravel, const sxSettings_t& settings,
									   sxManifold_t& outManifold, sxManifoldWorkspace_t* workspace = NULL,
									   sxManifoldDiag_t* outDiag = NULL );

// §4.4 / §8.1: hull against the analytic infinite plane N.x <= h given in the plane body's COM frame, N toward the
// allowed side. The plane is always the actual reference and contributes virtual face 0 and no edge ID.
sxStatus_t	SX_Manifold_BuildPlane( sxBodyHandle_t hullBody, uint32 hullPiece, const sxHull_t& hull,
									const sxPose_t& hullPieceToCom, const sxPose_t& hullComWorld, bool hullIsCanonicalA,
									sxBodyHandle_t planeBody, uint32 planePiece, const idVec3& planeLocalNormal,
									float planeLocalDist, const sxPose_t& planeComWorld, double closingTravel,
									const sxSettings_t& settings, sxManifold_t& outManifold );

#endif /* !__SINKX_MANIFOLD_H__ */
