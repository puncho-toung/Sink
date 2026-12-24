/*
===========================================================================
sunkJolt SJ0. Normal-only direct LCP for small contact islands.
Adapted from SinkX Deterministic Physics Engine, SinkX_lcp.h (M1-F1).
===========================================================================
*/
#ifndef SJ_LCP_H
#define SJ_LCP_H

#include <stdint.h>

// Define SJ_LCP_PORTABLE to exercise the standard fenv path on an SSE2 host.
#if !defined( SJ_LCP_PORTABLE ) && ( defined( __SSE2__ ) || defined( _M_X64 ) || ( defined( _M_IX86_FP ) && _M_IX86_FP >= 2 ) )
#define SJ_LCP_SSE2 1
#endif

static constexpr uint32_t SJ_LCP_MAX_ROWS = 64;
static constexpr uint32_t SJ_LCP_MAX_PIVOTS = 32 * SJ_LCP_MAX_ROWS;

enum sjLcpStatus_t : uint32_t
{
	SJ_LCP_OK,
	SJ_LCP_INVALID_INPUT,
	SJ_LCP_TOO_LARGE,
	SJ_LCP_NOT_SPD,
	SJ_LCP_PIVOT_LIMIT,
	SJ_LCP_NUMERICAL_FAILURE
};

struct sjLcpInput_t
{
	uint32_t		n;
	uint32_t		stride;		// Row stride in doubles, n through SJ_LCP_MAX_ROWS.
	const double*	A;			// Symmetric positive-definite, in canonical row order.
	const double*	b;
	const double*	previous;	// Optional nonnegative impulses, positive entries select the warm basis.
	uint32_t		maxPivots = SJ_LCP_MAX_PIVOTS;
};

// One private scratch block per concurrent solve. No initialization needed.
struct sjLcpWorkspace_t
{
	double		L[SJ_LCP_MAX_ROWS][SJ_LCP_MAX_ROWS];
	double		x[SJ_LCP_MAX_ROWS];
	double		w[SJ_LCP_MAX_ROWS];
	double		dx[SJ_LCP_MAX_ROWS];
	double		dw[SJ_LCP_MAX_ROWS];
	double		rhs[SJ_LCP_MAX_ROWS];
	uint32_t	ids[SJ_LCP_MAX_ROWS];
	uint32_t	pos[SJ_LCP_MAX_ROWS];
};

struct sjLcpResult_t
{
	double		lambda[SJ_LCP_MAX_ROWS];
	double		w[SJ_LCP_MAX_ROWS];	// Recomputed residual, including signed roundoff.
	uint64_t	activeMask;			// Positive final impulses.
	uint32_t	pivots;
	uint32_t	warmAccepted;
};

// Solve lambda >= 0, w = A lambda - b >= 0, lambda_i w_i = 0. No softness,
// row dropping, or velocity writes. A failure leaves out unchanged so the
// caller can fall back to its ordinary solver. Inputs must be finite, normal
// or zero, and independent of work and out. n=0 is an empty success.
// Compile with strict scalar IEEE arithmetic and FP contraction disabled.
sjLcpStatus_t SJ_SolveLcp( const sjLcpInput_t& in, sjLcpWorkspace_t& work, sjLcpResult_t& out );

// For a contact Gram matrix J M^-1 J^T, PSD by construction. May
// exchange dependent rows, but accepts only a fully certified solution.
// General matrices must use the stricter positive-definite entry point.
sjLcpStatus_t SJ_SolveGramLcp( const sjLcpInput_t& in, sjLcpWorkspace_t& work, sjLcpResult_t& out );

#endif
