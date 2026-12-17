/*
===========================================================================

SinkX Deterministic Physics Engine
Deterministic scalar boxed LCP, dense Cholesky / LDL^T factorization,
incremental rank-1 factor updates, and triangular solves (M1-F1).

===========================================================================
*/

#ifndef __SINKX_LCP_H__
#define __SINKX_LCP_H__

#include "SinkX_det.h"

static constexpr uint32 SX_LCP_MAX_ROWS = 200U;
static constexpr uint32 SX_LCP_DEFAULT_PIVOTS_PER_ROW = 32U;

// Public outcome diagnostic flag bits for sxSolveOutcome_t::flags (M1-F1 §2).
enum sxSolveFlagBits_t : uint32
{
	SX_SOLVE_FLAG_CAPPED         = 1U << 0,
	SX_SOLVE_FLAG_DROPPED        = 1U << 1,
	SX_SOLVE_FLAG_FACTOR_FAILURE = 1U << 2
};

// ============================================================================
// Sizing, Regularization, Pivot Floor, Sequential Dot & Event Selector Helpers
// ============================================================================

// Round row count up to a multiple of 4 doubles (32 bytes); returns 0 on uint32 overflow.
uint32		SX_LCP_PaddedStride( uint32 n );

// Exact private workspace byte size 8np + 76p (p = padded(n)) in widened arithmetic.
bool		SX_LCP_WorkspaceBytes( uint32 n, uint64& outBytes );

// Regularize diagonal once in binary64: r = max( double(lcpDiagonal), 2^-40 * physDiag ),
// outRegDiag = RN64( physDiag + r ), outActualAdded = outRegDiag - physDiag.
void		SX_LCP_RegularizeDiagonal( double physDiag, float lcpDiagonal, double& outRegDiag, double& outActualAdded );

// Common squared-pivot floor: max( 2^-52 * max_i A[i,i], DBL_MIN ).
double		SX_LCP_ComputePivotFloor( const double* A, uint32 n, uint32 stride );

// Single-accumulator left-to-right sequential binary64 dot product (starts at +0.0).
double		SX_LCP_Dot( const double* a, const double* b, uint32 count );

// Canonical lexicographic event comparator: min( length, canonicalID ), bound beats zero-slack on same ID.
bool		SX_LCP_IsBetterEvent(
				double candLen,
				uint32 candID,
				bool candIsBound,
				double bestLen,
				uint32 bestID,
				bool bestIsBound );

// ============================================================================
// Dense Cholesky & LDL^T Factorizations and Triangular Solves (M1-F1 §4)
// ============================================================================

sxStatus_t	SX_LCP_FactorCholesky(
				const double* A,
				uint32 n,
				uint32 stride,
				const uint32* activeIDs,
				uint32 k,
				double pivotFloor,
				double* outL,
				uint32 outStride,
				uint32& outFailedID,
				bool& outNonFinite );

sxStatus_t	SX_LCP_SolveCholesky(
				const double* L,
				uint32 k,
				uint32 stride,
				const double* rhs,
				double* outX );

sxStatus_t	SX_LCP_FactorLDLT(
				const double* A,
				uint32 n,
				uint32 stride,
				const uint32* orderedIDs,
				uint32 k,
				double pivotFloor,
				double* outLD,
				uint32 outStride,
				uint32& outFailedID,
				bool& outNonFinite );

sxStatus_t	SX_LCP_SolveLDLT(
				const double* LD,
				uint32 k,
				uint32 stride,
				const double* rhs,
				double* outX );

// ============================================================================
// Incremental Unit-Lower LDL^T Factor (M1-F1 §4)
// ============================================================================

struct sxLcpIncremental_t
{
	double*	LD;
	uint32*	idOrder;
	uint32*	idToPos;
	double*	y;
	double*	z;
	uint32	n;
	uint32	stride;
	uint32	k;
	double	pivotFloor;
	uint32	aStride = 0U;	// Optional stride of canonical A (0 => use stride).

	sxStatus_t	Border( const double* A, uint32 newRowID, bool reuseYZ, uint32& outFailedID, bool& outNonFinite );
	sxStatus_t	Remove( const double* A, uint32 posInFactor, uint32& outFailedID, bool& outNonFinite );
	sxStatus_t	Solve( const double* rhs, double* outX );
};

// ============================================================================
// Cold Deterministic Scalar Boxed LCP Solver (M1-F1 §4)
// ============================================================================

struct sxLcpInput_t
{
	uint32			n = 0U;
	uint32			stride = 0U;
	const double*	A = NULL;
	const double*	b = NULL;
	const double*	lo = NULL;
	const double*	hi = NULL;
	const uint32*	boxIndex = NULL;
	const double*	loCoeff = NULL;
	const double*	hiCoeff = NULL;
	uint32			pivotsPerRow = SX_LCP_DEFAULT_PIVOTS_PER_ROW;
	double			impulseTol = (double)1e-6f;
	double			speedTol = (double)1e-5f;
	bool			gatherFinalCholesky = false;
	bool			forceFirstIncrementalFail = false;
	bool			reverseCandidateScan = false;
};

struct sxLcpOutput_t
{
	double*				x = NULL;
	double*				w = NULL;
	double*				factor = NULL;
	uint32*				activeIDs = NULL;
	uint32				nActive = 0U;
	uint32				factorStride = 0U;
	uint32				factorKind = SX_FACTOR_ABSENT;
	sxSolveOutcome_t	outcome = {};
	uint32*				traceWinners = NULL;
	uint32*				traceCount = NULL;
	uint32				traceCap = 0U;
	double*				traceLengths = NULL;
};

sxStatus_t	SX_LCP_Solve( const sxLcpInput_t& in, sxArena_t& arena, sxLcpOutput_t& out );

#endif /* !__SINKX_LCP_H__ */
