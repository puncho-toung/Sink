/*
===========================================================================
sunkJolt SJ0. Standalone analytic and regression tests. Adapted from the
SinkX Deterministic Physics Engine M1-F1 acceptance harness, t_lcp.cpp,
gates 1-6 and 9-10. These exercise only the algebra, not the Jolt hook.
===========================================================================
*/
#include "../SJ_Lcp.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#ifdef SJ_LCP_SSE2
#include <xmmintrin.h>
#else
#include <cfenv>
#endif

namespace
{
struct test_t
{
	int passed = 0;
	int failed = 0;
	void Check( bool ok, int line, const char* condition )
	{
		if( ok ) ++passed;
		else
		{
			++failed;
			fprintf( stderr, "[LcpTest] line %d failed: %s\n", line, condition );
		}
	}
};
#define CHECK( condition ) t.Check( ( condition ), __LINE__, #condition )

bool Near( double a, double b, double tol = 2e-11 )
{
	return fabs( a - b ) <= tol * ( 1.0 + fabs( b ) );
}

double FromBits( uint64_t bits )
{
	double d;
	memcpy( &d, &bits, sizeof( d ) );
	return d;
}

void Reject( test_t& t, const sjLcpInput_t& input, sjLcpStatus_t expected, sjLcpWorkspace_t& work )
{
	sjLcpResult_t out;
	memset( &out, 0xab, sizeof( out ) );
	const sjLcpResult_t saved = out;
	CHECK( SJ_SolveLcp( input, work, out ) == expected );
	CHECK( memcmp( &saved, &out, sizeof( out ) ) == 0 );
}

void Gates( test_t& t )
{
	sjLcpWorkspace_t work;
	sjLcpResult_t out = {};
	const double nan = FromBits( 0x7ff8000000000001ULL );
	const double matrix[] = { 2, 0, 0, nan, 0, 4, 0, nan, 0, 0, 1, nan };
	const double b[] = { 4, -4, 3 };
	const double warm[] = { 100, 0, .5 };
	const double stale[] = { 0, 2, 0 };
	sjLcpInput_t in = { 3, 4, matrix, b, NULL };
	CHECK( SJ_SolveLcp( in, work, out ) == SJ_LCP_OK );
	CHECK( Near( out.lambda[0], 2 ) && out.lambda[1] == 0 && Near( out.lambda[2], 3 ) );
	CHECK( Near( out.w[0], 0 ) && out.w[1] == 4 && Near( out.w[2], 0 ) );
	CHECK( out.pivots == 2 && out.activeMask == 5 && !out.warmAccepted );
	const sjLcpResult_t cold = out;
	in.previous = warm;
	in.maxPivots = 0;
	CHECK( SJ_SolveLcp( in, work, out ) == SJ_LCP_OK && out.warmAccepted && !out.pivots );
	CHECK( !memcmp( out.lambda, cold.lambda, sizeof( out.lambda ) ) );
	in.previous = stale;
	Reject( t, in, SJ_LCP_PIVOT_LIMIT, work );
	in.maxPivots = SJ_LCP_MAX_PIVOTS;
	CHECK( SJ_SolveLcp( in, work, out ) == SJ_LCP_OK && !memcmp( &cold, &out, sizeof( out ) ) );

	// A previous positive basis can stay feasible after the right hand side
	// changes. Resolve against the new b, never reuse old impulse values.
	const double shifted[] = { 2, -4, 9 };
	in.previous = warm;
	in.b = shifted;
	CHECK( SJ_SolveLcp( in, work, out ) == SJ_LCP_OK && out.warmAccepted );
	CHECK( Near( out.lambda[0], 1 ) && Near( out.lambda[2], 9 ) );

	// An explicitly regularized pair is legal. The solver never adds a
	// diagonal of its own to accept an exactly redundant pair.
	const double e = 0x1p-30;
	const double nearRank[] = { 1 + e, 1, 1, 1 + e };
	const double ones[] = { 1, 1 };
	in = { 2, 2, nearRank, ones, NULL };
	CHECK( SJ_SolveLcp( in, work, out ) == SJ_LCP_OK );
	CHECK( Near( out.lambda[0], 1.0 / ( 2.0 + e ), 1e-8 ) && Near( out.lambda[1], out.lambda[0], 1e-8 ) );
	const double singular[] = { 1, 1, 1, 1 };
	Reject( t, { 2, 2, singular, ones, NULL }, SJ_LCP_NOT_SPD, work );

	// Both earlier rows hit zero simultaneously. The next event exchanges
	// the other row at zero length, leaving the driver as the sole support.
	const double tied[] = { 1, 0, 1, 0, 1, 1, 1, 1, 3 };
	const double loads[] = { 1, 1, 4 };
	in = { 3, 3, tied, loads, NULL };
	CHECK( SJ_SolveLcp( in, work, out ) == SJ_LCP_OK );
	CHECK( out.activeMask == 4 && out.pivots == 5 && Near( out.lambda[2], 4.0 / 3 ) );
	CHECK( Near( out.w[0], 1.0 / 3 ) && Near( out.w[1], 1.0 / 3 ) );

	const double exchange[] = { 2, -1, -1, 2 };
	const double load[] = { -1, 4 };
	Reject( t, { 2, 2, exchange, load, NULL, 1 }, SJ_LCP_PIVOT_LIMIT, work );
	in = { 2, 2, exchange, load, NULL, 2 };
	CHECK( SJ_SolveLcp( in, work, out ) == SJ_LCP_OK && out.pivots == 2 );
	CHECK( Near( out.lambda[0], 2.0 / 3 ) && Near( out.lambda[1], 7.0 / 3 ) );
	const double separate[] = { -2, -1 };
	const double zeroes[] = { 0, 0 };
	CHECK( SJ_SolveLcp( { 2, 2, exchange, separate, zeroes }, work, out ) == SJ_LCP_OK );
	CHECK( out.warmAccepted && !out.activeMask && out.w[0] == 2 && out.w[1] == 1 );
	CHECK( SJ_SolveLcp( {}, work, out ) == SJ_LCP_OK && !out.activeMask && !out.pivots && !out.w[0] );
}

// An ordinary flat patch can be singular even when the load is consistent.
// For unit inverse mass and unit transverse inverse inertia, four unit-offset
// corners have Jacobian rows [1, y, -x]. The fourth is a linear combination
// of the first three. A uniform 1/4 impulse solves the unit-load equations,
// but direct SPD factorization must hand the entire island back untouched.
void SquarePatch( test_t& t )
{
	const double x[] = { -1, 1, 1, -1 };
	const double y[] = { -1, -1, 1, 1 };
	const double b[] = { 1, 1, 1, 1 };
	double a[16];
	for( uint32_t i = 0; i < 4; ++i )
	{
		double w = -b[i];
		for( uint32_t j = 0; j < 4; ++j )
		{
			a[i * 4 + j] = 1.0 + y[i] * y[j] + x[i] * x[j];
			w += .25 * a[i * 4 + j];
		}
		CHECK( w == 0.0 );
	}
	sjLcpWorkspace_t work;
	Reject( t, { 4, 4, a, b, NULL }, SJ_LCP_NOT_SPD, work );
	for( uint32_t mask = 0; mask < 16; ++mask )
	{
		double previous[4];
		for( uint32_t j = 0; j < 4; ++j ) previous[j] = ( mask & ( 1U << j ) ) ? .25 : 0.0;
		Reject( t, { 4, 4, a, b, previous }, SJ_LCP_NOT_SPD, work );
	}
}

// An independently assembled stack Gram matrix. Each four-corner patch is
// rank three. Test the net force and both moments, since an individual
// corner's share need not be unique. A dense warm guess is also singular.
void ContactStack( test_t& t, uint32_t count )
{
	const uint32_t n = 4 * count;
	const double x[] = { -1, 1, 1, -1 }, y[] = { -1, -1, 1, 1 };
	double a[64 * 64] = {}, b[64] = {}, warm[64], mass[16];
	for( uint32_t i = 0; i < count; ++i )
		mass[i] = .45359237 * ( count == 3 && i == 2 ? 16000 : count == 3 && i == 1 ? 800 : 40 );
	for( uint32_t i = 0; i < n; ++i )
	{
		const uint32_t level = i / 4;
		if( level == 0 ) b[i] = 27.0764 / 120.0;
		warm[i] = 1.0;
		for( uint32_t j = 0; j <= i; ++j )
		{
			double inv = 0;
			if( j / 4 == level ) inv = 1 / mass[level] + ( level ? 1 / mass[level - 1] : 0 );
			else if( j / 4 + 1 == level ) inv = -1 / mass[level - 1];
			a[i * n + j] = a[j * n + i] = inv * ( 1 + 1.5 * ( x[i % 4] * x[j % 4] + y[i % 4] * y[j % 4] ) );
		}
	}
	sjLcpWorkspace_t work;
	sjLcpResult_t out = {};
	CHECK( SJ_SolveGramLcp( { n, n, a, b, warm }, work, out ) == SJ_LCP_OK );
	double force = 0;
	for( uint32_t k = count; k > 0; --k )
	{
		force += mass[k - 1] * b[0];
		double total = 0, mx = 0, my = 0;
		for( uint32_t j = 0; j < 4; ++j )
		{
			const uint32_t i = ( k - 1 ) * 4 + j;
			double residual = -b[i];
			for( uint32_t h = 0; h < n; ++h ) residual += a[i * n + h] * out.lambda[h];
			CHECK( out.lambda[i] >= 0 && Near( residual, 0 ) && Near( out.w[i], residual ) );
			total += out.lambda[i];
			mx += y[j] * out.lambda[i];
			my -= x[j] * out.lambda[i];
		}
		CHECK( Near( total, force ) && Near( mx, 0 ) && Near( my, 0 ) );
	}
	sjLcpResult_t replay = {};
	CHECK( SJ_SolveGramLcp( { n, n, a, b, out.lambda, 0 }, work, replay ) == SJ_LCP_OK );
	CHECK( replay.warmAccepted && replay.pivots == 0 );
}

void GramExchange( test_t& t )
{
	sjLcpWorkspace_t work;
	sjLcpResult_t out = {};
	// Jacobians 2 and 1. The larger initial violation enters first,
	// then the stricter second bound displaces it along the null space.
	const double a[] = { 4, 2, 2, 1 }, b[] = { 3, 2 };
	CHECK( SJ_SolveGramLcp( { 2, 2, a, b, NULL }, work, out ) == SJ_LCP_OK );
	CHECK( out.lambda[0] == 0 && Near( out.lambda[1], 2 ) && Near( out.w[0], 1 ) && Near( out.w[1], 0 ) );
	const sjLcpResult_t saved = out;
	const double opposing[] = { 1, -1, -1, 1 };
	CHECK( SJ_SolveGramLcp( { 2, 2, opposing, b, NULL }, work, out ) == SJ_LCP_NOT_SPD );
	CHECK( memcmp( &saved, &out, sizeof( out ) ) == 0 );
	CHECK( SJ_SolveGramLcp( { 2, 2, a, b, NULL, 1 }, work, out ) == SJ_LCP_PIVOT_LIMIT );
	CHECK( memcmp( &saved, &out, sizeof( out ) ) == 0 );
}

void Invalid( test_t& t )
{
	sjLcpWorkspace_t work;
	const double identity[] = { 1, 0, 0, 1 };
	const double load[] = { -1, -1 };
	const double nonsym[] = { 1, .25, .5, 1 };
	const double negative[] = { 1, 2, 2, 1 };
	const double tinyPivot[] = { 1, 0, 0, DBL_EPSILON };
	const double nan[] = { 1, 0, 0, FromBits( 0x7ff8000000000001ULL ) };
	const double badLoad[] = { 1, FromBits( 0x7ff0000000000000ULL ) };
	const double sub[] = { FromBits( 1 ), 0 };
	Reject( t, { 65, 65, NULL, NULL, NULL }, SJ_LCP_TOO_LARGE, work );
	Reject( t, { 2, 1, identity, load, NULL }, SJ_LCP_INVALID_INPUT, work );
	Reject( t, { 2, ~0U, identity, load, NULL }, SJ_LCP_INVALID_INPUT, work );
	Reject( t, { 2, 2, identity, NULL, NULL }, SJ_LCP_INVALID_INPUT, work );
	Reject( t, { 2, 2, NULL, load, NULL }, SJ_LCP_INVALID_INPUT, work );
	Reject( t, { 2, 2, nonsym, load, NULL }, SJ_LCP_INVALID_INPUT, work );
	Reject( t, { 2, 2, negative, load, NULL }, SJ_LCP_NOT_SPD, work );
	Reject( t, { 2, 2, tinyPivot, load, NULL }, SJ_LCP_NOT_SPD, work );
	Reject( t, { 2, 2, nan, load, NULL }, SJ_LCP_INVALID_INPUT, work );
	Reject( t, { 2, 2, identity, badLoad, NULL }, SJ_LCP_INVALID_INPUT, work );
	Reject( t, { 2, 2, identity, sub, NULL }, SJ_LCP_INVALID_INPUT, work );
	Reject( t, { 2, 2, identity, load, load }, SJ_LCP_INVALID_INPUT, work );
	Reject( t, { 2, 2, identity, load, badLoad }, SJ_LCP_INVALID_INPUT, work );
	Reject( t, { 2, 2, identity, load, NULL, ~0U }, SJ_LCP_INVALID_INPUT, work );
	Reject( t, { 2, 2, identity, work.x, NULL }, SJ_LCP_INVALID_INPUT, work );
	const double small = .25, large = DBL_MAX;
	Reject( t, { 1, 1, &small, &large, NULL }, SJ_LCP_NUMERICAL_FAILURE, work );
	sjLcpResult_t out = {};
	out.lambda[0] = 7;
	CHECK( SJ_SolveLcp( { 2, 2, identity, load, out.lambda }, work, out ) == SJ_LCP_INVALID_INPUT );
	CHECK( out.lambda[0] == 7 );
}

// Exhaust all faces independently using long-double Gaussian elimination.
// For SPD matrices each principal matrix is nonsingular.
bool Reference( const double* a, const double* b, uint32_t n, double* answer )
{
	for( uint32_t mask = 0; mask < ( 1U << n ); ++mask )
	{
		long double m[8][9] = {};
		long double x[8] = {};
		for( uint32_t i = 0; i < n; ++i )
		{
			if( mask & ( 1U << i ) )
			{
				for( uint32_t j = 0; j < n; ++j ) m[i][j] = a[i * n + j];
				m[i][n] = b[i];
			}
			else m[i][i] = 1;
		}
		for( uint32_t k = 0; k < n; ++k )
		{
			for( uint32_t i = k + 1; i < n; ++i )
			{
				const long double factor = m[i][k] / m[k][k];
				for( uint32_t j = k; j <= n; ++j ) m[i][j] -= factor * m[k][j];
			}
		}
		for( uint32_t k = n; k > 0; --k )
		{
			const uint32_t i = k - 1;
			long double rhs = m[i][n];
			for( uint32_t j = i + 1; j < n; ++j ) rhs -= m[i][j] * x[j];
			x[i] = rhs / m[i][i];
		}
		bool valid = true;
		for( uint32_t i = 0; i < n; ++i )
		{
			long double w = -b[i];
			for( uint32_t j = 0; j < n; ++j ) w += a[i * n + j] * x[j];
			if( x[i] < -1e-14L || w < -1e-14L || fabsl( x[i] * w ) > 1e-12L ) valid = false;
			answer[i] = (double)x[i];
		}
		if( valid ) return true;
	}
	return false;
}

uint32_t Next( uint32_t& state )
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state;
}

void Oracle( test_t& t )
{
	uint32_t seed = 0x51a1c0deU;
	sjLcpWorkspace_t work;
	for( uint32_t n = 1; n <= 8; ++n )
	{
		for( uint32_t trial = 0; trial < 40; ++trial )
		{
			double a[64], b[8], r[64], expected[8], guess[8];
			for( uint32_t i = 0; i < n * n; ++i ) r[i] = ( (int)( Next( seed ) % 9U ) - 4 ) * .125;
			for( uint32_t i = 0; i < n; ++i )
			{
				b[i] = ( (int)( Next( seed ) % 33U ) - 16 ) * .25;
				guess[i] = (double)( Next( seed ) & 1U );
				for( uint32_t j = 0; j < n; ++j )
				{
					double dot = i == j ? 1.0 : 0.0;
					for( uint32_t k = 0; k < n; ++k ) dot += r[k * n + i] * r[k * n + j];
					a[i * n + j] = dot;
				}
			}
			CHECK( Reference( a, b, n, expected ) );
			for( uint32_t attempt = 0; attempt < 2; ++attempt )
			{
				sjLcpResult_t out = {};
				const sjLcpStatus_t status = SJ_SolveLcp( { n, n, a, b, attempt ? guess : NULL }, work, out );
				CHECK( status == SJ_LCP_OK );
				for( uint32_t i = 0; i < n; ++i ) CHECK( Near( out.lambda[i], expected[i] ) );
			}
		}
	}
}

// Gate 9's manufactured-solution approach extends to the entire size range.
// A = I + R^T R, with dyadic R and strictly complementary known x and w.
// Construct b = Ax - w before solving with unrelated previous active sets.
void Manufactured( test_t& t )
{
	uint32_t seed = 43;
	sjLcpWorkspace_t work;
	double a[64 * 64], r[64 * 64], x[64], w[64], b[64], previous[64];
	for( uint32_t trial = 0; trial < 1024; ++trial )
	{
		const uint32_t n = 1U + trial % 64U;
		for( uint32_t i = 0; i < n * n; ++i ) r[i] = ( (int)( Next( seed ) % 17U ) - 8 ) * .125;
		for( uint32_t i = 0; i < n; ++i )
		{
			const bool active = ( Next( seed ) & 1U ) != 0;
			x[i] = active ? 1U + Next( seed ) % 8U : 0U;
			w[i] = active ? 0U : 1U + Next( seed ) % 8U;
			previous[i] = Next( seed ) & 1U;
			for( uint32_t j = 0; j < n; ++j )
			{
				double sum = i == j ? 1.0 : 0.0;
				for( uint32_t k = 0; k < n; ++k ) sum += r[k * n + i] * r[k * n + j];
				a[i * n + j] = sum;
			}
		}
		for( uint32_t i = 0; i < n; ++i )
		{
			b[i] = -w[i];
			for( uint32_t j = 0; j < n; ++j ) b[i] += a[i * n + j] * x[j];
		}
		sjLcpResult_t out = {};
		CHECK( SJ_SolveLcp( { n, n, a, b, previous }, work, out ) == SJ_LCP_OK );
		sjLcpResult_t gram = {};
		CHECK( SJ_SolveGramLcp( { n, n, a, b, previous }, work, gram ) == SJ_LCP_OK );
		for( uint32_t i = 0; i < n; ++i )
		{
			CHECK( Near( out.lambda[i], x[i], 1e-9 ) && Near( out.w[i], w[i], 1e-9 ) );
			CHECK( Near( gram.lambda[i], x[i], 1e-9 ) && Near( gram.w[i], w[i], 1e-9 ) );
		}
	}
}

void Stack( test_t& t, uint32_t n )
{
	// Contact Jacobian rows are bottom support, then each upper body minus
	// its lower neighbor. The solution carries the weight of all bodies above.
	double mass[64], a[64 * 64] = {}, b[64] = {}, expected[64];
	const double lb[] = { 40, 800, 16000 };
	const double kick = 27.0764 / 120.0;
	for( uint32_t i = 0; i < n; ++i )
	{
		mass[i] = ( n == 3 ? lb[i] : 40.0 ) * .45359237;
		a[i * n + i] = 1.0 / mass[i];
		if( i )
		{
			a[i * n + i] += 1.0 / mass[i - 1];
			a[i * n + i - 1] = a[( i - 1 ) * n + i] = -1.0 / mass[i - 1];
		}
	}
	b[0] = kick;
	double supported = 0;
	for( uint32_t i = n; i > 0; --i )
	{
		supported += mass[i - 1];
		expected[i - 1] = supported * kick;
	}
	sjLcpResult_t result = {};
	sjLcpWorkspace_t work;
	const sjLcpInput_t input = { n, n, a, b, NULL };
	CHECK( SJ_SolveLcp( input, work, result ) == SJ_LCP_OK );
	for( uint32_t i = 0; i < n; ++i )
	{
		CHECK( Near( result.lambda[i], expected[i] ) && Near( result.w[i], 0 ) );
	}
	CHECK( result.activeMask == ( n == 64 ? UINT64_MAX : ( uint64_t( 1 ) << n ) - 1U ) );
#ifdef SJ_LCP_SSE2
	const uint32_t modes[] = { 0x1f80, 0x3f80, 0xdfc0, 0xff80 };
	const uint32_t saved = _mm_getcsr();
	for( uint32_t mode : modes )
	{
		memset( &work, 0xab, sizeof( work ) );
		sjLcpResult_t replay = {};
		_mm_setcsr( mode );
		const sjLcpStatus_t status = SJ_SolveLcp( input, work, replay );
		const uint32_t restored = _mm_getcsr();
		_mm_setcsr( saved );
		CHECK( status == SJ_LCP_OK && restored == mode && !memcmp( &result, &replay, sizeof( result ) ) );
	}
#else
	const int saved = std::fegetround();
	const int modes[] = { FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO };
	for( int mode : modes )
	{
		memset( &work, 0xab, sizeof( work ) );
		sjLcpResult_t replay = {};
		std::fesetround( mode );
		const sjLcpStatus_t status = SJ_SolveLcp( input, work, replay );
		const int restored = std::fegetround();
		std::fesetround( saved );
		CHECK( status == SJ_LCP_OK && restored == mode && !memcmp( &result, &replay, sizeof( result ) ) );
	}
#endif
	sjLcpResult_t warm = {};
	CHECK( SJ_SolveLcp( { n, n, a, b, result.lambda }, work, warm ) == SJ_LCP_OK );
	CHECK( warm.warmAccepted && !warm.pivots && !memcmp( warm.lambda, result.lambda, sizeof( warm.lambda ) ) );
}
} // namespace

int main()
{
	test_t t;
	Gates( t );
	SquarePatch( t );
	GramExchange( t );
	ContactStack( t, 3 );
	ContactStack( t, 10 );
	ContactStack( t, 16 );
	Invalid( t );
	Oracle( t );
	Manufactured( t );
	Stack( t, 3 );
	Stack( t, 10 );
	Stack( t, 64 );
	printf( "[LcpTest] passed=%d failed=%d workspace=%zu bytes\n", t.passed, t.failed, sizeof( sjLcpWorkspace_t ) );
	return t.failed ? 1 : 0;
}
