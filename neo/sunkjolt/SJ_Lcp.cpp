/*
===========================================================================
sunkJolt SJ0. Trimmed from the SinkX Deterministic Physics Engine M1-F1
scalar boxed LCP, dense Cholesky factor and triangular solves (SinkX_lcp.cpp).
This specialization has one lower bound at zero. A principal pivot either
adds an equality or releases it. No friction boxes or singular-row repair.
===========================================================================
*/
#include "SJ_Lcp.h"

#include <float.h>
#include <stddef.h>
#include <string.h>
#ifdef SJ_LCP_SSE2
#include <emmintrin.h>
#else
#include <cfenv>
#include <cmath>
#endif

#if defined( __FAST_MATH__ ) || defined( _M_FP_FAST )
#error SJ_Lcp requires strict floating point
#endif

namespace
{
constexpr uint32_t INACTIVE = SJ_LCP_MAX_ROWS;

struct sjLcpFpScope_t
{
#ifdef SJ_LCP_SSE2
	uint32_t saved;
	sjLcpFpScope_t() : saved( _mm_getcsr() ) { _mm_setcsr( 0x9fc0U ); }
	~sjLcpFpScope_t() { _mm_setcsr( saved ); }
	bool Ready() const { return true; }
#else
	// Preserve the platform's denormal convention. Standard fenv controls
	// rounding and exceptions but cannot portably select FTZ and DAZ.
	std::fenv_t saved;
	bool held;
	bool ready;
	sjLcpFpScope_t() : held( std::feholdexcept( &saved ) == 0 ),
		ready( held && std::fesetround( FE_TONEAREST ) == 0 ) {}
	~sjLcpFpScope_t() { if( held ) std::fesetenv( &saved ); }
	bool Ready() const { return ready; }
#endif
};

// Bit inspection precedes arithmetic so DAZ cannot turn a malformed input
// into an apparently valid zero. The same check rejects overflow in a solve.
bool Valid( double value )
{
	uint64_t bits;
	memcpy( &bits, &value, sizeof( bits ) );
	bits &= 0x7fffffffffffffffULL;
	return bits == 0 || ( bits >= 0x0010000000000000ULL && bits < 0x7ff0000000000000ULL );
}

double Abs( double x )
{
	return x < 0.0 ? -x : x;
}

bool Overlap( const void* a, size_t aBytes, const void* b, size_t bBytes )
{
	const uintptr_t x = (uintptr_t)a;
	const uintptr_t y = (uintptr_t)b;
	return x <= y ? y - x < aBytes : x - y < bBytes;
}

bool Readable( const double* data, size_t size, const sjLcpWorkspace_t& work, const sjLcpResult_t& out )
{
	return data != NULL && (uintptr_t)data % alignof( double ) == 0 &&
		(uintptr_t)data <= UINTPTR_MAX - size &&
		!Overlap( data, size, &work, sizeof( work ) ) && !Overlap( data, size, &out, sizeof( out ) );
}

// FactorCholeskyImpl, specialized for a validated principal submatrix.
// Appending a row retains the entire prefix. On deletion, refactor only the
// suffix whose row order changed. The upper triangle is never read.
sjLcpStatus_t Factor( const sjLcpInput_t& in, sjLcpWorkspace_t& s, uint32_t first,
	uint32_t count, double pivotFloor )
{
	for( uint32_t i = first; i < count; ++i )
	{
		const double* rowAi = in.A + s.ids[i] * in.stride;
		double* rowLi = s.L[i];
		for( uint32_t j = 0; j < i; ++j )
		{
			const double* rowLj = s.L[j];
			double sum = rowAi[s.ids[j]];
			for( uint32_t h = 0; h < j; ++h )
			{
				sum -= rowLi[h] * rowLj[h];
			}
			rowLi[j] = sum / rowLj[j];
			if( !Valid( rowLi[j] ) ) return SJ_LCP_NUMERICAL_FAILURE;
		}
		double diag = rowAi[s.ids[i]];
		for( uint32_t h = 0; h < i; ++h )
		{
			diag -= rowLi[h] * rowLi[h];
		}
		if( !Valid( diag ) ) return SJ_LCP_NUMERICAL_FAILURE;
		if( !( diag > pivotFloor ) ) return SJ_LCP_NOT_SPD;
#ifdef SJ_LCP_SSE2
		rowLi[i] = _mm_cvtsd_f64( _mm_sqrt_sd( _mm_setzero_pd(), _mm_set_sd( diag ) ) );
#else
		rowLi[i] = std::sqrt( diag );
#endif
	}
	return SJ_LCP_OK;
}

// SolveCholeskyImpl, with the gathered right hand side solved in place.
// Both inner sums run in increasing index order.
bool BackSolve( sjLcpWorkspace_t& s, uint32_t count )
{
	for( uint32_t i = 0; i < count; ++i )
	{
		double sum = s.rhs[i];
		for( uint32_t j = 0; j < i; ++j ) sum -= s.L[i][j] * s.rhs[j];
		s.rhs[i] = sum / s.L[i][i];
		if( !Valid( s.rhs[i] ) ) return false;
	}
	for( uint32_t ii = count; ii > 0; --ii )
	{
		const uint32_t i = ii - 1U;
		double sum = s.rhs[i];
		for( uint32_t j = i + 1; j < count; ++j ) sum -= s.L[j][i] * s.rhs[j];
		s.rhs[i] = sum / s.L[i][i];
		if( !Valid( s.rhs[i] ) ) return false;
	}
	return true;
}

// A basis is only a proposal. Resolve it against b and re-evaluate every
// original row in canonical order. Bound roundoff by the row's own sum of
// absolute terms, with no additive velocity floor or diagonal perturbation.
bool Certify( const sjLcpInput_t& in, sjLcpWorkspace_t& s, uint32_t count, bool gram )
{
	for( uint32_t i = 0; i < count; ++i ) s.rhs[i] = in.b[s.ids[i]];
	if( !BackSolve( s, count ) ) return false;
	for( uint32_t i = 0; i < in.n; ++i ) s.x[i] = 0.0;
	for( uint32_t i = 0; i < count; ++i )
	{
		if( !gram && s.rhs[i] < 0.0 ) return false;
		if( s.rhs[i] > 0.0 ) s.x[s.ids[i]] = s.rhs[i];
	}
	for( uint32_t i = 0; i < in.n; ++i )
	{
		double dot = 0.0;
		double scale = Abs( in.b[i] );
		for( uint32_t j = 0; j < in.n; ++j )
		{
			const double term = in.A[i * in.stride + j] * s.x[j];
			dot += term;
			scale += Abs( term );
		}
		const double w = dot - in.b[i];
		if( !Valid( w ) || !Valid( scale ) ) return false;
		const double bound = 16.0 * ( in.n + 1U ) * DBL_EPSILON * scale;
		if( w < -bound || ( s.x[i] > 0.0 && w > bound ) ) return false;
		s.w[i] = w == 0.0 ? 0.0 : w;
	}
	return true;
}

// M1-F1's canonical drive-row algorithm, specialized to nonnegative normals.
// Starting from zero, keep earlier rows complementary as each new impulse
// increases. A limiting event swaps its row between bound and equality.
sjLcpStatus_t ColdSolve( const sjLcpInput_t& in, sjLcpWorkspace_t& s, double floor, uint32_t& pivots )
{
	uint32_t count = 0;
	for( uint32_t i = 0; i < in.n; ++i )
	{
		s.pos[i] = INACTIVE;
		s.x[i] = 0.0;
	}
	for( uint32_t d = 0; d < in.n; ++d )
	{
		const double* row = in.A + d * in.stride;
		double dot = 0.0;
		for( uint32_t j = 0; j < d; ++j ) dot += row[j] * s.x[j];
		s.w[d] = dot - in.b[d];
		if( !Valid( s.w[d] ) ) return SJ_LCP_NUMERICAL_FAILURE;
		if( s.w[d] >= 0.0 ) continue;
		for( ;; )
		{
			if( pivots == in.maxPivots ) return SJ_LCP_PIVOT_LIMIT;
			++pivots;
			for( uint32_t k = 0; k < count; ++k ) s.rhs[k] = row[s.ids[k]];
			if( !BackSolve( s, count ) ) return SJ_LCP_NUMERICAL_FAILURE;
			for( uint32_t k = 0; k < count; ++k ) s.dx[s.ids[k]] = -s.rhs[k];
			s.dx[d] = 1.0;
			for( uint32_t i = 0; i <= d; ++i )
			{
				if( s.pos[i] != INACTIVE ) continue;
				const double* a = in.A + i * in.stride;
				double sum = 0.0;
				for( uint32_t k = 0; k < count; ++k ) sum += a[s.ids[k]] * s.dx[s.ids[k]];
				s.dw[i] = sum + a[d];
				if( !Valid( s.dw[i] ) ) return SJ_LCP_NUMERICAL_FAILURE;
			}
			if( !( s.dw[d] > floor ) ) return SJ_LCP_NOT_SPD;

			// Each row has exactly one possible event. Increasing canonical
			// row ID wins on an exact tie, including zero-length exchanges.
			uint32_t winner = d;
			double step = -s.w[d] / s.dw[d];
			for( uint32_t i = 0; i < d; ++i )
			{
				const bool active = s.pos[i] != INACTIVE;
				const double delta = active ? s.dx[i] : s.dw[i];
				if( delta >= 0.0 ) continue;
				const double gap = active ? s.x[i] : s.w[i];
				const double distance = gap > 0.0 ? -gap / delta : 0.0;
				if( distance < step || ( distance == step && i < winner ) )
				{
					step = distance;
					winner = i;
				}
			}
			if( !Valid( step ) || step < 0.0 ) return SJ_LCP_NUMERICAL_FAILURE;
			for( uint32_t i = 0; i <= d; ++i )
			{
				if( s.pos[i] != INACTIVE || i == d )
				{
					s.x[i] += step * s.dx[i];
					if( !Valid( s.x[i] ) ) return SJ_LCP_NUMERICAL_FAILURE;
				}
				if( s.pos[i] == INACTIVE )
				{
					s.w[i] += step * s.dw[i];
					if( !Valid( s.w[i] ) ) return SJ_LCP_NUMERICAL_FAILURE;
				}
			}

			const uint32_t changed = s.pos[winner];
			const uint32_t first = changed == INACTIVE ? count : changed;
			s.w[winner] = 0.0;
			if( changed == INACTIVE )
			{
				s.pos[winner] = count;
				s.ids[count++] = winner;
			}
			else
			{
				s.x[winner] = 0.0;
				s.pos[winner] = INACTIVE;
				--count;
				for( uint32_t i = changed; i < count; ++i )
				{
					s.ids[i] = s.ids[i + 1U];
					s.pos[s.ids[i]] = i;
				}
			}
			const sjLcpStatus_t status = Factor( in, s, first, count, floor );
			if( status != SJ_LCP_OK ) return status;
			if( winner == d ) break;
		}
	}
	return Certify( in, s, count, false ) ? SJ_LCP_OK : SJ_LCP_NUMERICAL_FAILURE;
}

// Active-set minimization of 1/2 x^T A x - b^T x on x >= 0 for a
// Gram matrix. Keep x feasible and only factor independent principal rows.
// Unlike the SPD drive-row path, a new row can be a linear combination of
// earlier ones. Its negative residual then gives descent along a null vector
// until a blocking active impulse reaches zero, exchanging the two rows.
sjLcpStatus_t GramSolve( const sjLcpInput_t& in, sjLcpWorkspace_t& s, double floor, uint32_t& pivots )
{
	uint32_t count = 0;
	for( uint32_t i = 0; i < in.n; ++i )
	{
		s.pos[i] = INACTIVE;
		s.x[i] = 0;
	}
	auto remove = [&]( uint32_t at )
	{
		s.x[s.ids[at]] = 0;
		s.pos[s.ids[at]] = INACTIVE;
		for( uint32_t i = at; i + 1 < count; ++i )
		{
			s.ids[i] = s.ids[i + 1];
			s.pos[s.ids[i]] = i;
		}
		--count;
	};
	for( ;; )
	{
		// Move toward the equality minimum. If the step would leave the
		// admissible orthant, stop at the first blocking bound and refactor.
		for( uint32_t k = 0; k < count; ++k ) s.rhs[k] = in.b[s.ids[k]];
		if( !BackSolve( s, count ) ) return SJ_LCP_NUMERICAL_FAILURE;
		uint32_t block = INACTIVE;
		double step = 1.0;
		for( uint32_t k = 0; k < count; ++k )
		{
			if( s.rhs[k] >= 0.0 ) continue;
			double x = s.x[s.ids[k]];
			double alpha = x / ( x - s.rhs[k] );
			if( alpha < step || ( alpha == step && ( block == INACTIVE || s.ids[k] < s.ids[block] ) ) )
			{
				step = alpha;
				block = k;
			}
		}
		for( uint32_t k = 0; k < count; ++k )
		{
			double& x = s.x[s.ids[k]];
			x = block == INACTIVE ? s.rhs[k] : x + step * ( s.rhs[k] - x );
			if( !Valid( x ) ) return SJ_LCP_NUMERICAL_FAILURE;
			if( x < 0 ) x = 0;
		}
		if( block != INACTIVE )
		{
			if( pivots == in.maxPivots ) return SJ_LCP_PIVOT_LIMIT;
			++pivots;
			remove( block );
			if( Factor( in, s, block, count, floor ) != SJ_LCP_OK ) return SJ_LCP_NOT_SPD;
			continue;
		}

		uint32_t d = INACTIVE;
		double worst = 0;
		for( uint32_t i = 0; i < in.n; ++i )
		{
			if( s.pos[i] != INACTIVE ) continue;
			double dot = 0, scale = Abs( in.b[i] );
			for( uint32_t j = 0; j < in.n; ++j )
			{
				double term = in.A[i * in.stride + j] * s.x[j];
				dot += term;
				scale += Abs( term );
			}
			double w = dot - in.b[i];
			if( w < worst && w < -16.0 * ( in.n + 1U ) * DBL_EPSILON * scale )
			{
				d = i;
				worst = w;
			}
		}
		if( d == INACTIVE ) return Certify( in, s, count, true ) ? SJ_LCP_OK : SJ_LCP_NUMERICAL_FAILURE;
		if( pivots == in.maxPivots ) return SJ_LCP_PIVOT_LIMIT;
		++pivots;
		s.ids[count] = d;
		sjLcpStatus_t status = Factor( in, s, count, count + 1, floor );
		if( status == SJ_LCP_NOT_SPD )
		{
			// p_d = 1, p_K = -A_KK^-1 A_Kd. No blocking row means the
			// system is either inconsistent or numerically unresolved.
			for( uint32_t k = 0; k < count; ++k ) s.rhs[k] = in.A[d * in.stride + s.ids[k]];
			if( !BackSolve( s, count ) ) return SJ_LCP_NUMERICAL_FAILURE;
			step = DBL_MAX;
			for( uint32_t k = 0; k < count; ++k )
			{
				if( s.rhs[k] <= 0 ) continue;
				double alpha = s.x[s.ids[k]] / s.rhs[k];
				if( alpha < step || ( alpha == step && ( block == INACTIVE || s.ids[k] < s.ids[block] ) ) )
				{
					step = alpha;
					block = k;
				}
			}
			if( block == INACTIVE || !Valid( step ) ) return SJ_LCP_NOT_SPD;
			for( uint32_t k = 0; k < count; ++k )
			{
				double& x = s.x[s.ids[k]];
				x -= step * s.rhs[k];
				if( !Valid( x ) ) return SJ_LCP_NUMERICAL_FAILURE;
				if( x < 0 ) x = 0;
			}
			s.x[d] = step;
			remove( block );
			s.ids[count] = d;
			status = Factor( in, s, block, count + 1, floor );
		}
		if( status != SJ_LCP_OK ) return status;
		s.pos[d] = count++;
	}
}

sjLcpStatus_t Solve( const sjLcpInput_t& in, sjLcpWorkspace_t& work, sjLcpResult_t& out, bool gram )
{
	if( in.n > SJ_LCP_MAX_ROWS ) return SJ_LCP_TOO_LARGE;
	if( Overlap( &work, sizeof( work ), &out, sizeof( out ) ) ||
		Overlap( &work, sizeof( work ), &in, sizeof( in ) ) ||
		Overlap( &out, sizeof( out ), &in, sizeof( in ) ) ) return SJ_LCP_INVALID_INPUT;
	if( in.n == 0 )
	{
		out = {};
		return SJ_LCP_OK;
	}
	const size_t vectorBytes = in.n * sizeof( double );
	if( in.stride < in.n || in.stride > SJ_LCP_MAX_ROWS || in.maxPivots > SJ_LCP_MAX_PIVOTS ||
		!Readable( in.A, ( ( in.n - 1U ) * in.stride + in.n ) * sizeof( double ), work, out ) ||
		!Readable( in.b, vectorBytes, work, out ) ||
		( in.previous && !Readable( in.previous, vectorBytes, work, out ) ) ) return SJ_LCP_INVALID_INPUT;

	sjLcpFpScope_t fp;
	if( !fp.Ready() ) return SJ_LCP_NUMERICAL_FAILURE;
	double maxDiagonal = 0.0;
	uint32_t warmCount = 0;
	for( uint32_t i = 0; i < in.n; ++i )
	{
		if( !Valid( in.b[i] ) || ( in.previous && ( !Valid( in.previous[i] ) || in.previous[i] < 0.0 ) ) )
			return SJ_LCP_INVALID_INPUT;
		if( in.previous && in.previous[i] > 0.0 ) work.ids[warmCount++] = i;
		for( uint32_t j = 0; j <= i; ++j )
		{
			const double a = in.A[i * in.stride + j];
			const double b = in.A[j * in.stride + i];
			if( !Valid( a ) || !Valid( b ) || a != b ) return SJ_LCP_INVALID_INPUT;
			if( i == j && a > maxDiagonal ) maxDiagonal = a;
		}
	}

	// Validate the complete matrix even if all bad rows are currently
	// separating. A positive prefix doubles as the warm Cholesky factor.
	uint32_t next = warmCount;
	for( uint32_t i = 0; i < in.n; ++i )
	{
		if( !in.previous || in.previous[i] == 0.0 ) work.ids[next++] = i;
	}
	const double relative = DBL_EPSILON * maxDiagonal * ( gram ? 16.0 * ( in.n + 1U ) : 1.0 );
	const double floor = relative > DBL_MIN ? relative : DBL_MIN;
	const sjLcpStatus_t status = Factor( in, work, 0, gram ? warmCount : in.n, floor );
	if( !gram && status != SJ_LCP_OK ) return status;
	const bool warm = in.previous && status == SJ_LCP_OK && Certify( in, work, warmCount, gram );
	uint32_t pivots = 0;
	if( !warm )
	{
		const sjLcpStatus_t cold = gram ? GramSolve( in, work, floor, pivots ) : ColdSolve( in, work, floor, pivots );
		if( cold != SJ_LCP_OK ) return cold;
	}

	out = {};
	for( uint32_t i = 0; i < in.n; ++i )
	{
		out.lambda[i] = work.x[i];
		out.w[i] = work.w[i];
		if( work.x[i] > 0.0 ) out.activeMask |= uint64_t( 1 ) << i;
	}
	out.pivots = pivots;
	out.warmAccepted = warm ? 1U : 0U;
	return SJ_LCP_OK;
}
} // namespace

sjLcpStatus_t SJ_SolveLcp( const sjLcpInput_t& in, sjLcpWorkspace_t& work, sjLcpResult_t& out )
{
	return Solve( in, work, out, false );
}

sjLcpStatus_t SJ_SolveGramLcp( const sjLcpInput_t& in, sjLcpWorkspace_t& work, sjLcpResult_t& out )
{
	return Solve( in, work, out, true );
}
