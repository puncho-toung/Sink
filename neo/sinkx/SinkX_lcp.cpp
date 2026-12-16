/*
===========================================================================

SinkX Deterministic Physics Engine
Deterministic scalar boxed LCP, dense Cholesky / LDL^T factorization,
incremental rank-1 factor updates, and triangular solves (M1-F1).

===========================================================================
*/

#include "SinkX_lcp.h"

#include <float.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>

namespace
{
static constexpr uint64 SX_F64_SIGN_MASK = 0x8000000000000000ULL;
static constexpr uint64 SX_F64_ABS_MASK  = 0x7FFFFFFFFFFFFFFFULL;
static constexpr uint64 SX_F64_EXP_MASK  = 0x7FF0000000000000ULL;
static constexpr uint64 SX_F64_MANT_MASK = 0x000FFFFFFFFFFFFFULL;
static constexpr uint64 SX_F64_POS_INF   = 0x7FF0000000000000ULL;
static constexpr uint64 SX_F64_NEG_INF   = 0xFFF0000000000000ULL;

static constexpr double SX_LCP_REL_DIAG_SCALE = 0x1.0p-40;
static constexpr double SX_LCP_PIVOT_SCALE    = 0x1.0p-52;
static constexpr double SX_LCP_PIVOT_MIN      = DBL_MIN; // 2^-1022

static constexpr uint32 SX_LCP_PUBLIC_FLAG_MASK  = 0x00000007U;
static constexpr uint32 SX_LCP_PRIV_REPAIR_SPENT = 1U << 31;

enum sxLcpRowState_t : uint32
{
	SX_LCP_STATE_PENDING  = 0U,
	SX_LCP_STATE_EQUALITY = 1U,
	SX_LCP_STATE_LOW      = 2U,
	SX_LCP_STATE_HIGH     = 3U,
	SX_LCP_STATE_FIXED    = 4U,
	SX_LCP_STATE_DRIVING  = 5U,
	SX_LCP_STATE_DROPPED  = 6U
};

enum sxLcpEventKind_t : uint32
{
	SX_LCP_EVENT_NONE    = 0U,
	SX_LCP_EVENT_TO_LOW  = 1U,
	SX_LCP_EVENT_TO_HIGH = 2U,
	SX_LCP_EVENT_TO_EQ   = 3U
};

// M1-F1 §2 Private control record (40 B).
struct sxLcpControl_t
{
	sxSpan_t	block;
	uint32		n;
	uint32		stride;
	uint32		k;
	uint32		drive;
	uint32		attempt;
	uint32		flags;
	double		pivotFloor;
};

static_assert( sizeof( sxLcpControl_t ) == 40, "sxLcpControl_t ABI size" );

inline uint64 DoubleToBits( const double d )
{
	uint64 bits = 0ULL;
	memcpy( &bits, &d, sizeof( bits ) );
	return bits;
}

inline double BitsToDouble( const uint64 bits )
{
	double d = 0.0;
	memcpy( &d, &bits, sizeof( d ) );
	return d;
}

inline bool IsFiniteD( const double d )
{
	return ( DoubleToBits( d ) & SX_F64_EXP_MASK ) != SX_F64_EXP_MASK;
}

inline bool IsNaND( const double d )
{
	const uint64 bits = DoubleToBits( d );
	return ( ( bits & SX_F64_EXP_MASK ) == SX_F64_EXP_MASK ) &&
		( ( bits & SX_F64_MANT_MASK ) != 0ULL );
}

inline bool IsPosInfD( const double d )
{
	return DoubleToBits( d ) == SX_F64_POS_INF;
}

inline bool IsNegInfD( const double d )
{
	return DoubleToBits( d ) == SX_F64_NEG_INF;
}

inline double AbsD( const double d )
{
	return BitsToDouble( DoubleToBits( d ) & SX_F64_ABS_MASK );
}

inline double CanonicalZeroD( const double d )
{
	const uint64 bits = DoubleToBits( d );
	if( ( bits & SX_F64_EXP_MASK ) == 0ULL )
	{
		return 0.0;
	}
	return d;
}

inline bool MulFitsU64( const uint64 a, const uint64 b, uint64& out )
{
	if( ( b != 0ULL ) && ( a > ( 0xFFFFFFFFFFFFFFFFULL / b ) ) )
	{
		out = 0ULL;
		return false;
	}
	out = a * b;
	return true;
}

inline bool AddFitsU64( const uint64 a, const uint64 b, uint64& out )
{
	if( a > ( 0xFFFFFFFFFFFFFFFFULL - b ) )
	{
		out = 0ULL;
		return false;
	}
	out = a + b;
	return true;
}

inline bool MatrixBytesU64( const uint32 rows, const uint32 stride, uint64& outBytes )
{
	uint64 elems = 0ULL;
	if( !MulFitsU64( (uint64)rows, (uint64)stride, elems ) )
	{
		outBytes = 0ULL;
		return false;
	}
	return MulFitsU64( elems, (uint64)sizeof( double ), outBytes );
}

inline bool RangesOverlap( const void* ptrA, const uint64 bytesA, const void* ptrB, const uint64 bytesB )
{
	if( ( ptrA == NULL ) || ( ptrB == NULL ) || ( bytesA == 0ULL ) || ( bytesB == 0ULL ) )
	{
		return false;
	}
	const uintptr_t a0 = reinterpret_cast<uintptr_t>( ptrA );
	const uintptr_t b0 = reinterpret_cast<uintptr_t>( ptrB );
	const uintptr_t a1 = a0 + (uintptr_t)bytesA;
	const uintptr_t b1 = b0 + (uintptr_t)bytesB;
	if( ( a1 < a0 ) || ( b1 < b0 ) )
	{
		return true;
	}
	return ( a0 < b1 ) && ( b0 < a1 );
}

inline void ClearMatrixD( double* mat, const uint32 rows, const uint32 stride )
{
	if( ( mat == NULL ) || ( rows == 0U ) || ( stride == 0U ) )
	{
		return;
	}
	for( uint32 i = 0U; i < rows; ++i )
	{
		double* row = mat + (size_t)i * (size_t)stride;
		for( uint32 j = 0U; j < stride; ++j )
		{
			row[j] = 0.0;
		}
	}
}

inline void ClearVectorD( double* v, const uint32 count )
{
	if( v == NULL )
	{
		return;
	}
	for( uint32 i = 0U; i < count; ++i )
	{
		v[i] = 0.0;
	}
}

inline void RecordMinBadRow( uint32& badRow, const uint32 id )
{
	if( id == SX_ABSENT_INDEX )
	{
		return;
	}
	if( ( badRow == SX_ABSENT_INDEX ) || ( id < badRow ) )
	{
		badRow = id;
	}
}

inline uint32 SaturateU32( const uint64 v )
{
	return ( v > (uint64)UINT32_MAX ) ? UINT32_MAX : (uint32)v;
}

inline double SeqDotD( const double* a, const double* b, const uint32 count )
{
	double acc = 0.0;
	for( uint32 i = 0U; i < count; ++i )
	{
		acc = acc + ( a[i] * b[i] );
	}
	return acc;
}

inline bool IsBetterEventImpl(
	const double candLen,
	const uint32 candID,
	const sxLcpEventKind_t candKind,
	const double bestLen,
	const uint32 bestID,
	const sxLcpEventKind_t bestKind )
{
	if( bestKind == SX_LCP_EVENT_NONE )
	{
		return true;
	}
	if( candLen < bestLen )
	{
		return true;
	}
	if( candLen > bestLen )
	{
		return false;
	}
	if( candID < bestID )
	{
		return true;
	}
	if( candID > bestID )
	{
		return false;
	}
	const bool candIsBound = ( candKind == SX_LCP_EVENT_TO_LOW ) || ( candKind == SX_LCP_EVENT_TO_HIGH );
	const bool bestIsBound = ( bestKind == SX_LCP_EVENT_TO_LOW ) || ( bestKind == SX_LCP_EVENT_TO_HIGH );
	return candIsBound && !bestIsBound;
}

// Internal Cholesky factorization (caller holds sxFpScope_t).
sxStatus_t FactorCholeskyImpl(
	const double* A,
	const uint32 n,
	const uint32 stride,
	const uint32* activeIDs,
	const uint32 k,
	const double pivotFloor,
	double* outL,
	const uint32 outStride,
	uint32& outFailedID,
	bool& outNonFinite )
{
	outFailedID = SX_ABSENT_INDEX;
	outNonFinite = false;

	if( k == 0U )
	{
		return SX_OK;
	}
	if( ( A == NULL ) || ( activeIDs == NULL ) || ( outL == NULL ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( ( n == 0U ) || ( k > n ) || ( stride < n ) || ( outStride < k ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !IsFiniteD( pivotFloor ) || ( pivotFloor < 0.0 ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	uint64 aBytes = 0ULL;
	uint64 lBytes = 0ULL;
	const uint64 idBytes = (uint64)k * (uint64)sizeof( uint32 );
	if( !MatrixBytesU64( n, stride, aBytes ) || !MatrixBytesU64( k, outStride, lBytes ) )
	{
		return SX_CAPACITY;
	}
	if( RangesOverlap( outL, lBytes, A, aBytes ) || RangesOverlap( outL, lBytes, activeIDs, idBytes ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	// Validate active IDs: in range and distinct.
	for( uint32 i = 0U; i < k; ++i )
	{
		const uint32 idI = activeIDs[i];
		if( idI >= n )
		{
			return SX_INVALID_ARGUMENT;
		}
		for( uint32 j = 0U; j < i; ++j )
		{
			if( activeIDs[j] == idI )
			{
				return SX_INVALID_ARGUMENT;
			}
		}
	}

	// Scan referenced principal entries for nonfinite values and symmetry before writing output.
	bool hasNonFinite = false;
	uint32 badNonFiniteID = SX_ABSENT_INDEX;
	for( uint32 i = 0U; i < k; ++i )
	{
		const uint32 idI = activeIDs[i];
		const double* rowAi = A + (size_t)idI * (size_t)stride;
		for( uint32 j = 0U; j <= i; ++j )
		{
			const uint32 idJ = activeIDs[j];
			const double aij = rowAi[idJ];
			const double aji = A[(size_t)idJ * (size_t)stride + (size_t)idI];
			if( !IsFiniteD( aij ) || !IsFiniteD( aji ) )
			{
				hasNonFinite = true;
				const uint32 loID = ( idI < idJ ) ? idI : idJ;
				RecordMinBadRow( badNonFiniteID, loID );
			}
			else if( aij != aji )
			{
				return SX_INVALID_ARGUMENT;
			}
		}
	}
	if( hasNonFinite )
	{
		ClearMatrixD( outL, k, outStride );
		outFailedID = badNonFiniteID;
		outNonFinite = true;
		return SX_NUMERICAL_FAILURE;
	}

	ClearMatrixD( outL, k, outStride );

	for( uint32 i = 0U; i < k; ++i )
	{
		const uint32 idI = activeIDs[i];
		const double* rowAi = A + (size_t)idI * (size_t)stride;
		double* rowLi = outL + (size_t)i * (size_t)outStride;

		for( uint32 j = 0U; j < i; ++j )
		{
			const uint32 idJ = activeIDs[j];
			const double* rowLj = outL + (size_t)j * (size_t)outStride;
			double sum = rowAi[idJ];
			for( uint32 h = 0U; h < j; ++h )
			{
				sum = sum - ( rowLi[h] * rowLj[h] );
			}
			const double val = sum / rowLj[j];
			if( !IsFiniteD( val ) )
			{
				ClearMatrixD( outL, k, outStride );
				outFailedID = idI;
				outNonFinite = true;
				return SX_NUMERICAL_FAILURE;
			}
			rowLi[j] = CanonicalZeroD( val );
		}

		double diag = rowAi[idI];
		for( uint32 h = 0U; h < i; ++h )
		{
			const double v = rowLi[h];
			diag = diag - ( v * v );
		}

		if( !IsFiniteD( diag ) )
		{
			ClearMatrixD( outL, k, outStride );
			outFailedID = idI;
			outNonFinite = true;
			return SX_NUMERICAL_FAILURE;
		}
		if( !( diag > pivotFloor ) )
		{
			ClearMatrixD( outL, k, outStride );
			outFailedID = idI;
			outNonFinite = false;
			return SX_NUMERICAL_FAILURE;
		}

		const double root = SX_SqrtD( diag );
		if( !IsFiniteD( root ) || !( root > 0.0 ) )
		{
			ClearMatrixD( outL, k, outStride );
			outFailedID = idI;
			outNonFinite = !IsFiniteD( root );
			return SX_NUMERICAL_FAILURE;
		}
		rowLi[i] = CanonicalZeroD( root );
	}

	return SX_OK;
}

// Internal Cholesky triangular solve (caller holds sxFpScope_t).
sxStatus_t SolveCholeskyImpl(
	const double* L,
	const uint32 k,
	const uint32 stride,
	const double* rhs,
	double* outX )
{
	if( k == 0U )
	{
		return SX_OK;
	}
	if( ( L == NULL ) || ( rhs == NULL ) || ( outX == NULL ) || ( stride < k ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	uint64 lBytes = 0ULL;
	const uint64 vBytes = (uint64)k * (uint64)sizeof( double );
	if( !MatrixBytesU64( k, stride, lBytes ) )
	{
		return SX_CAPACITY;
	}
	if( RangesOverlap( outX, vBytes, L, lBytes ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( ( outX != rhs ) && RangesOverlap( outX, vBytes, rhs, vBytes ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	// Forward sweep: L y = rhs
	for( uint32 i = 0U; i < k; ++i )
	{
		const double ri = rhs[i];
		if( !IsFiniteD( ri ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		const double* rowLi = L + (size_t)i * (size_t)stride;
		const double diag = rowLi[i];
		if( !IsFiniteD( diag ) || !( diag > 0.0 ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		double sum = ri;
		for( uint32 j = 0U; j < i; ++j )
		{
			sum = sum - ( rowLi[j] * outX[j] );
		}
		const double yi = sum / diag;
		if( !IsFiniteD( yi ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		outX[i] = yi;
	}

	// Backward sweep: L^T x = y (inner index j strictly increasing)
	for( uint32 ii = k; ii > 0U; --ii )
	{
		const uint32 i = ii - 1U;
		const double diag = L[(size_t)i * (size_t)stride + (size_t)i];
		double sum = outX[i];
		for( uint32 j = i + 1U; j < k; ++j )
		{
			sum = sum - ( L[(size_t)j * (size_t)stride + (size_t)i] * outX[j] );
		}
		const double xi = sum / diag;
		if( !IsFiniteD( xi ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		outX[i] = CanonicalZeroD( xi );
	}

	return SX_OK;
}

// Internal dense unit-lower LDL^T factorization by repeated bordering (caller holds sxFpScope_t).
sxStatus_t FactorLDLTImpl(
	const double* A,
	const uint32 n,
	const uint32 stride,
	const uint32* orderedIDs,
	const uint32 k,
	const double pivotFloor,
	double* outLD,
	const uint32 outStride,
	uint32& outFailedID,
	bool& outNonFinite )
{
	outFailedID = SX_ABSENT_INDEX;
	outNonFinite = false;

	if( k == 0U )
	{
		return SX_OK;
	}
	if( ( A == NULL ) || ( orderedIDs == NULL ) || ( outLD == NULL ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( ( n == 0U ) || ( k > n ) || ( stride < n ) || ( outStride < k ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !IsFiniteD( pivotFloor ) || ( pivotFloor < 0.0 ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	uint64 aBytes = 0ULL;
	uint64 ldBytes = 0ULL;
	const uint64 idBytes = (uint64)k * (uint64)sizeof( uint32 );
	if( !MatrixBytesU64( n, stride, aBytes ) || !MatrixBytesU64( k, outStride, ldBytes ) )
	{
		return SX_CAPACITY;
	}
	if( RangesOverlap( outLD, ldBytes, A, aBytes ) || RangesOverlap( outLD, ldBytes, orderedIDs, idBytes ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	for( uint32 i = 0U; i < k; ++i )
	{
		const uint32 idI = orderedIDs[i];
		if( idI >= n )
		{
			return SX_INVALID_ARGUMENT;
		}
		for( uint32 j = 0U; j < i; ++j )
		{
			if( orderedIDs[j] == idI )
			{
				return SX_INVALID_ARGUMENT;
			}
		}
	}

	bool hasNonFinite = false;
	uint32 badNonFiniteID = SX_ABSENT_INDEX;
	for( uint32 i = 0U; i < k; ++i )
	{
		const uint32 idI = orderedIDs[i];
		const double* rowAi = A + (size_t)idI * (size_t)stride;
		for( uint32 j = 0U; j <= i; ++j )
		{
			const uint32 idJ = orderedIDs[j];
			const double aij = rowAi[idJ];
			const double aji = A[(size_t)idJ * (size_t)stride + (size_t)idI];
			if( !IsFiniteD( aij ) || !IsFiniteD( aji ) )
			{
				hasNonFinite = true;
				const uint32 loID = ( idI < idJ ) ? idI : idJ;
				RecordMinBadRow( badNonFiniteID, loID );
			}
			else if( aij != aji )
			{
				return SX_INVALID_ARGUMENT;
			}
		}
	}
	if( hasNonFinite )
	{
		ClearMatrixD( outLD, k, outStride );
		outFailedID = badNonFiniteID;
		outNonFinite = true;
		return SX_NUMERICAL_FAILURE;
	}

	ClearMatrixD( outLD, k, outStride );

	for( uint32 i = 0U; i < k; ++i )
	{
		const uint32 idI = orderedIDs[i];
		double* rowLi = outLD + (size_t)i * (size_t)outStride;

		// Step 1: solve unit-lower L_{0..i-1} y = A[orderedIDs[0..i-1], idI] into rowLi[0..i-1].
		for( uint32 j = 0U; j < i; ++j )
		{
			const uint32 idJ = orderedIDs[j];
			double sum = A[(size_t)idJ * (size_t)stride + (size_t)idI];
			const double* rowLj = outLD + (size_t)j * (size_t)outStride;
			for( uint32 h = 0U; h < j; ++h )
			{
				sum = sum - ( rowLj[h] * rowLi[h] );
			}
			if( !IsFiniteD( sum ) )
			{
				ClearMatrixD( outLD, k, outStride );
				outFailedID = idI;
				outNonFinite = true;
				return SX_NUMERICAL_FAILURE;
			}
			rowLi[j] = sum;
		}

		// Step 2: z[j] = y[j] / D[j], dot = sum_{j=0..i-1} z[j] * y[j], store L[i,j] = z[j].
		double dot = 0.0;
		for( uint32 j = 0U; j < i; ++j )
		{
			const double yj = rowLi[j];
			const double dj = outLD[(size_t)j * (size_t)outStride + (size_t)j];
			const double zj = yj / dj;
			if( !IsFiniteD( zj ) )
			{
				ClearMatrixD( outLD, k, outStride );
				outFailedID = idI;
				outNonFinite = true;
				return SX_NUMERICAL_FAILURE;
			}
			dot = dot + ( zj * yj );
			rowLi[j] = CanonicalZeroD( zj );
		}

		const double q = A[(size_t)idI * (size_t)stride + (size_t)idI] - dot;
		if( !IsFiniteD( q ) )
		{
			ClearMatrixD( outLD, k, outStride );
			outFailedID = idI;
			outNonFinite = true;
			return SX_NUMERICAL_FAILURE;
		}
		if( !( q > pivotFloor ) )
		{
			ClearMatrixD( outLD, k, outStride );
			outFailedID = idI;
			outNonFinite = false;
			return SX_NUMERICAL_FAILURE;
		}
		rowLi[i] = q;
	}

	return SX_OK;
}

// Internal unit-lower LDL^T solve (caller holds sxFpScope_t).
sxStatus_t SolveLDLTImpl(
	const double* LD,
	const uint32 k,
	const uint32 stride,
	const double* rhs,
	double* outX )
{
	if( k == 0U )
	{
		return SX_OK;
	}
	if( ( LD == NULL ) || ( rhs == NULL ) || ( outX == NULL ) || ( stride < k ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	uint64 ldBytes = 0ULL;
	const uint64 vBytes = (uint64)k * (uint64)sizeof( double );
	if( !MatrixBytesU64( k, stride, ldBytes ) )
	{
		return SX_CAPACITY;
	}
	if( RangesOverlap( outX, vBytes, LD, ldBytes ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( ( outX != rhs ) && RangesOverlap( outX, vBytes, rhs, vBytes ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	// Unit-lower forward sweep: L y = rhs
	for( uint32 i = 0U; i < k; ++i )
	{
		const double ri = rhs[i];
		if( !IsFiniteD( ri ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		const double* rowLi = LD + (size_t)i * (size_t)stride;
		double sum = ri;
		for( uint32 j = 0U; j < i; ++j )
		{
			sum = sum - ( rowLi[j] * outX[j] );
		}
		if( !IsFiniteD( sum ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		outX[i] = sum;
	}

	// Diagonal divide: z = D^-1 y
	for( uint32 i = 0U; i < k; ++i )
	{
		const double diag = LD[(size_t)i * (size_t)stride + (size_t)i];
		if( !IsFiniteD( diag ) || !( diag > 0.0 ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		const double zi = outX[i] / diag;
		if( !IsFiniteD( zi ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		outX[i] = zi;
	}

	// Unit-upper backward sweep: L^T x = z (inner index j strictly increasing)
	for( uint32 ii = k; ii > 0U; --ii )
	{
		const uint32 i = ii - 1U;
		double sum = outX[i];
		for( uint32 j = i + 1U; j < k; ++j )
		{
			sum = sum - ( LD[(size_t)j * (size_t)stride + (size_t)i] * outX[j] );
		}
		if( !IsFiniteD( sum ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		outX[i] = CanonicalZeroD( sum );
	}

	return SX_OK;
}

// Internal incremental LDL^T solve storing intermediates y and z for optional Border reuse.
sxStatus_t IncSolveImpl( sxLcpIncremental_t& inc, const double* rhs, double* outX )
{
	if( inc.k == 0U )
	{
		return SX_OK;
	}
	if( ( inc.LD == NULL ) || ( inc.y == NULL ) || ( inc.z == NULL ) ||
		( rhs == NULL ) || ( outX == NULL ) || ( inc.stride < inc.k ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	const uint32 k = inc.k;
	const uint32 stride = inc.stride;

	// Unit-lower forward sweep into inc.y
	for( uint32 i = 0U; i < k; ++i )
	{
		const double ri = rhs[i];
		if( !IsFiniteD( ri ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		const double* rowLi = inc.LD + (size_t)i * (size_t)stride;
		double sum = ri;
		for( uint32 j = 0U; j < i; ++j )
		{
			sum = sum - ( rowLi[j] * inc.y[j] );
		}
		if( !IsFiniteD( sum ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		inc.y[i] = sum;
	}

	// Diagonal divide into inc.z
	for( uint32 i = 0U; i < k; ++i )
	{
		const double diag = inc.LD[(size_t)i * (size_t)stride + (size_t)i];
		if( !IsFiniteD( diag ) || !( diag > 0.0 ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		const double zi = inc.y[i] / diag;
		if( !IsFiniteD( zi ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		inc.z[i] = zi;
	}

	// Unit-upper backward sweep into outX (inner index j strictly increasing)
	for( uint32 ii = k; ii > 0U; --ii )
	{
		const uint32 i = ii - 1U;
		double sum = inc.z[i];
		for( uint32 j = i + 1U; j < k; ++j )
		{
			sum = sum - ( inc.LD[(size_t)j * (size_t)stride + (size_t)i] * outX[j] );
		}
		if( !IsFiniteD( sum ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		outX[i] = CanonicalZeroD( sum );
	}

	return SX_OK;
}

// Internal incremental LDL^T border (M1-F1 §4 step 1; caller holds sxFpScope_t).
sxStatus_t IncBorderImpl(
	sxLcpIncremental_t& inc,
	const double* A,
	const uint32 newRowID,
	const bool reuseYZ,
	uint32& outFailedID,
	bool& outNonFinite )
{
	outFailedID = SX_ABSENT_INDEX;
	outNonFinite = false;

	const uint32 matStride = ( inc.aStride != 0U ) ? inc.aStride : inc.stride;
	if( ( A == NULL ) || ( inc.LD == NULL ) || ( inc.idOrder == NULL ) ||
		( inc.idToPos == NULL ) || ( inc.y == NULL ) || ( inc.z == NULL ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( ( inc.n == 0U ) || ( inc.k >= inc.n ) || ( newRowID >= inc.n ) ||
		( inc.stride < inc.n ) || ( matStride < inc.n ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !IsFiniteD( inc.pivotFloor ) || ( inc.pivotFloor < 0.0 ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( inc.idToPos[newRowID] != SX_ABSENT_INDEX )
	{
		return SX_INVALID_ARGUMENT;
	}

	const uint32 k = inc.k;
	const uint32 stride = inc.stride;

	if( !reuseYZ )
	{
		for( uint32 j = 0U; j < k; ++j )
		{
			const uint32 idJ = inc.idOrder[j];
			const double aJR = A[(size_t)idJ * (size_t)matStride + (size_t)newRowID];
			if( !IsFiniteD( aJR ) )
			{
				outFailedID = ( idJ < newRowID ) ? idJ : newRowID;
				outNonFinite = true;
				return SX_NUMERICAL_FAILURE;
			}
			double sum = aJR;
			const double* rowLj = inc.LD + (size_t)j * (size_t)stride;
			for( uint32 h = 0U; h < j; ++h )
			{
				sum = sum - ( rowLj[h] * inc.y[h] );
			}
			if( !IsFiniteD( sum ) )
			{
				outFailedID = newRowID;
				outNonFinite = true;
				return SX_NUMERICAL_FAILURE;
			}
			inc.y[j] = sum;
		}

		for( uint32 j = 0U; j < k; ++j )
		{
			const double dj = inc.LD[(size_t)j * (size_t)stride + (size_t)j];
			if( !IsFiniteD( dj ) || !( dj > 0.0 ) )
			{
				outFailedID = inc.idOrder[j];
				outNonFinite = !IsFiniteD( dj );
				return SX_NUMERICAL_FAILURE;
			}
			const double zj = inc.y[j] / dj;
			if( !IsFiniteD( zj ) )
			{
				outFailedID = newRowID;
				outNonFinite = true;
				return SX_NUMERICAL_FAILURE;
			}
			inc.z[j] = zj;
		}
	}

	const double diagA = A[(size_t)newRowID * (size_t)matStride + (size_t)newRowID];
	if( !IsFiniteD( diagA ) )
	{
		outFailedID = newRowID;
		outNonFinite = true;
		return SX_NUMERICAL_FAILURE;
	}

	const double dot = SeqDotD( inc.z, inc.y, k );
	const double q = diagA - dot;
	if( !IsFiniteD( q ) )
	{
		outFailedID = newRowID;
		outNonFinite = true;
		return SX_NUMERICAL_FAILURE;
	}
	if( !( q > inc.pivotFloor ) )
	{
		outFailedID = newRowID;
		outNonFinite = false;
		return SX_NUMERICAL_FAILURE;
	}

	double* rowLk = inc.LD + (size_t)k * (size_t)stride;
	for( uint32 j = 0U; j < k; ++j )
	{
		rowLk[j] = CanonicalZeroD( inc.z[j] );
	}
	rowLk[k] = q;
	for( uint32 j = k + 1U; j < stride; ++j )
	{
		rowLk[j] = 0.0;
	}

	inc.idOrder[k] = newRowID;
	inc.idToPos[newRowID] = k;
	inc.k = k + 1U;
	return SX_OK;
}

// Internal incremental LDL^T swap-last removal with simultaneous rank-1 update/downdate (M1-F1 §4 steps 2-4).
sxStatus_t IncRemoveImpl(
	sxLcpIncremental_t& inc,
	const double* A,
	const uint32 posInFactor,
	uint32& outFailedID,
	bool& outNonFinite )
{
	outFailedID = SX_ABSENT_INDEX;
	outNonFinite = false;

	const uint32 matStride = ( inc.aStride != 0U ) ? inc.aStride : inc.stride;
	if( ( A == NULL ) || ( inc.LD == NULL ) || ( inc.idOrder == NULL ) ||
		( inc.idToPos == NULL ) || ( inc.y == NULL ) || ( inc.z == NULL ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( ( inc.n == 0U ) || ( inc.k == 0U ) || ( inc.k > inc.n ) || ( posInFactor >= inc.k ) ||
		( inc.stride < inc.n ) || ( matStride < inc.n ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !IsFiniteD( inc.pivotFloor ) || ( inc.pivotFloor < 0.0 ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	const uint32 r = posInFactor;
	const uint32 m = inc.k - 1U;
	const uint32 stride = inc.stride;

	// Case 1: removing last position truncates cleanly.
	if( r == m )
	{
		const uint32 removedID = inc.idOrder[m];
		inc.idToPos[removedID] = SX_ABSENT_INDEX;
		inc.idOrder[m] = SX_ABSENT_INDEX;
		double* rowLm = inc.LD + (size_t)m * (size_t)stride;
		for( uint32 j = 0U; j < stride; ++j )
		{
			rowLm[j] = 0.0;
		}
		inc.k = m;
		return SX_OK;
	}

	// Case 2: swap-last into position r so idOrder[0..m-1] holds the requested new list.
	const uint32 removedID = inc.idOrder[r];
	const uint32 lastID = inc.idOrder[m];
	inc.idToPos[removedID] = SX_ABSENT_INDEX;
	inc.idOrder[r] = lastID;
	inc.idToPos[lastID] = r;
	inc.idOrder[m] = SX_ABSENT_INDEX;
	double* rowLm = inc.LD + (size_t)m * (size_t)stride;
	for( uint32 j = 0U; j < stride; ++j )
	{
		rowLm[j] = 0.0;
	}
	inc.k = m;

	// Rebuild columns [0, r) of replacement row r using leading [0, r) subfactor.
	double* rowLr = inc.LD + (size_t)r * (size_t)stride;
	for( uint32 j = 0U; j < r; ++j )
	{
		const uint32 idJ = inc.idOrder[j];
		const double aJR = A[(size_t)idJ * (size_t)matStride + (size_t)lastID];
		if( !IsFiniteD( aJR ) )
		{
			outFailedID = ( idJ < lastID ) ? idJ : lastID;
			outNonFinite = true;
			return SX_NUMERICAL_FAILURE;
		}
		double sum = aJR;
		const double* rowLj = inc.LD + (size_t)j * (size_t)stride;
		for( uint32 h = 0U; h < j; ++h )
		{
			sum = sum - ( rowLj[h] * inc.y[h] );
		}
		if( !IsFiniteD( sum ) )
		{
			outFailedID = lastID;
			outNonFinite = true;
			return SX_NUMERICAL_FAILURE;
		}
		inc.y[j] = sum;
	}

	for( uint32 j = 0U; j < r; ++j )
	{
		const double dj = inc.LD[(size_t)j * (size_t)stride + (size_t)j];
		if( !IsFiniteD( dj ) || !( dj > 0.0 ) )
		{
			outFailedID = inc.idOrder[j];
			outNonFinite = !IsFiniteD( dj );
			return SX_NUMERICAL_FAILURE;
		}
		const double zj = inc.y[j] / dj;
		if( !IsFiniteD( zj ) )
		{
			outFailedID = lastID;
			outNonFinite = true;
			return SX_NUMERICAL_FAILURE;
		}
		rowLr[j] = CanonicalZeroD( zj );
	}

	// Penultimate removal (r == m - 1): single new border pivot finishes the update.
	if( r == ( m - 1U ) )
	{
		const double diagA = A[(size_t)lastID * (size_t)matStride + (size_t)lastID];
		if( !IsFiniteD( diagA ) )
		{
			outFailedID = lastID;
			outNonFinite = true;
			return SX_NUMERICAL_FAILURE;
		}
		double dot = 0.0;
		for( uint32 j = 0U; j < r; ++j )
		{
			dot = dot + ( rowLr[j] * inc.y[j] );
		}
		const double q = diagA - dot;
		if( !IsFiniteD( q ) )
		{
			outFailedID = lastID;
			outNonFinite = true;
			return SX_NUMERICAL_FAILURE;
		}
		if( !( q > inc.pivotFloor ) )
		{
			outFailedID = lastID;
			outNonFinite = false;
			return SX_NUMERICAL_FAILURE;
		}
		rowLr[r] = q;
		return SX_OK;
	}

	// Interior removal (r < m - 1): reconstruct discrepancy vector v[r..m-1] and form y, z.
	// Store D[l] * L[r, l] in inc.z[0..r-1] (disjoint from inc.y[r..m-1] and inc.z[r..m-1]).
	for( uint32 l = 0U; l < r; ++l )
	{
		const double dl = inc.LD[(size_t)l * (size_t)stride + (size_t)l];
		inc.z[l] = dl * rowLr[l];
	}

	const double dR = rowLr[r];
	const double c = 1.0 / SX_SqrtD( 2.0 );

	for( uint32 j = r; j < m; ++j )
	{
		const uint32 idJ = inc.idOrder[j];
		const double* rowLj = inc.LD + (size_t)j * (size_t)stride;
		double h = ( j == r ) ? dR : ( rowLj[r] * dR );
		for( uint32 l = 0U; l < r; ++l )
		{
			h = h + ( rowLj[l] * inc.z[l] );
		}
		const double aJR = A[(size_t)idJ * (size_t)matStride + (size_t)lastID];
		if( !IsFiniteD( aJR ) || !IsFiniteD( h ) )
		{
			outFailedID = ( idJ < lastID ) ? idJ : lastID;
			outNonFinite = true;
			return SX_NUMERICAL_FAILURE;
		}
		const double vj = aJR - h;
		if( !IsFiniteD( vj ) )
		{
			outFailedID = idJ;
			outNonFinite = true;
			return SX_NUMERICAL_FAILURE;
		}
		if( j == r )
		{
			const double halfVr = 0.5 * vj;
			inc.y[r] = ( halfVr + 1.0 ) * c;
			inc.z[r] = ( halfVr - 1.0 ) * c;
		}
		else
		{
			const double scaled = vj * c;
			inc.y[j] = scaled;
			inc.z[j] = scaled;
		}
	}

	// Simultaneous positive (+1) and negative (-1) scalar rank-1 update/downdate across columns r..m-1.
	double alphaPlus = 1.0;
	double alphaMinus = -1.0;

	for( uint32 i = r; i < m; ++i )
	{
		const uint32 idI = inc.idOrder[i];
		const double oldD = inc.LD[(size_t)i * (size_t)stride + (size_t)i];
		const double a = inc.y[i];
		const double b = inc.z[i];

		const double midD = oldD + ( ( alphaPlus * a ) * a );
		if( !IsFiniteD( midD ) )
		{
			outFailedID = idI;
			outNonFinite = true;
			return SX_NUMERICAL_FAILURE;
		}
		if( !( midD > inc.pivotFloor ) )
		{
			outFailedID = idI;
			outNonFinite = false;
			return SX_NUMERICAL_FAILURE;
		}
		const double tPlus = alphaPlus / midD;
		const double betaPlus = a * tPlus;
		alphaPlus = tPlus * oldD;

		const double newD = midD + ( ( alphaMinus * b ) * b );
		if( !IsFiniteD( newD ) )
		{
			outFailedID = idI;
			outNonFinite = true;
			return SX_NUMERICAL_FAILURE;
		}
		if( !( newD > inc.pivotFloor ) )
		{
			outFailedID = idI;
			outNonFinite = false;
			return SX_NUMERICAL_FAILURE;
		}
		const double tMinus = alphaMinus / newD;
		const double betaMinus = b * tMinus;
		alphaMinus = tMinus * midD;

		if( !IsFiniteD( betaPlus ) || !IsFiniteD( alphaPlus ) ||
			!IsFiniteD( betaMinus ) || !IsFiniteD( alphaMinus ) )
		{
			outFailedID = idI;
			outNonFinite = true;
			return SX_NUMERICAL_FAILURE;
		}

		inc.LD[(size_t)i * (size_t)stride + (size_t)i] = newD;

		for( uint32 j = i + 1U; j < m; ++j )
		{
			double lji = inc.LD[(size_t)j * (size_t)stride + (size_t)i];
			inc.y[j] = inc.y[j] - ( a * lji );
			lji = lji + ( betaPlus * inc.y[j] );
			inc.z[j] = inc.z[j] - ( b * lji );
			lji = lji + ( betaMinus * inc.z[j] );
			if( !IsFiniteD( lji ) || !IsFiniteD( inc.y[j] ) || !IsFiniteD( inc.z[j] ) )
			{
				outFailedID = inc.idOrder[j];
				outNonFinite = true;
				return SX_NUMERICAL_FAILURE;
			}
			inc.LD[(size_t)j * (size_t)stride + (size_t)i] = CanonicalZeroD( lji );
		}
	}

	return SX_OK;
}

// Compute canonical residual w = A*x - b and boxed residual metrics (M1-F1 §4).
// Returns false if any residual or metric becomes nonfinite (sets outBadNonFiniteRow).
bool EvaluateCanonicalResiduals(
	const double* A,
	const double* b,
	const double* lo,
	const double* hi,
	const double* x,
	const uint32 n,
	const uint32 aStride,
	const double speedTol,
	double* outW,
	double& outMaxBoundErr,
	double& outMaxVelErr,
	double& outMaxComp,
	uint32& outCertDropped,
	uint32& outMinCertBadRow,
	uint32& outNonFiniteRow )
{
	outMaxBoundErr = 0.0;
	outMaxVelErr = 0.0;
	outMaxComp = 0.0;
	outCertDropped = 0U;
	outMinCertBadRow = SX_ABSENT_INDEX;
	outNonFiniteRow = SX_ABSENT_INDEX;

	for( uint32 i = 0U; i < n; ++i )
	{
		if( !IsFiniteD( x[i] ) )
		{
			outNonFiniteRow = i;
			return false;
		}
	}

	for( uint32 i = 0U; i < n; ++i )
	{
		const double* rowAi = A + (size_t)i * (size_t)aStride;
		const double dot = SeqDotD( rowAi, x, n );
		const double wi = dot - b[i];
		if( !IsFiniteD( wi ) )
		{
			outNonFiniteRow = i;
			return false;
		}
		outW[i] = CanonicalZeroD( wi );
	}

	for( uint32 i = 0U; i < n; ++i )
	{
		const double xi = x[i];
		const double wi = outW[i];
		const double loi = lo[i];
		const double hii = hi[i];
		const bool hasLo = !IsNegInfD( loi );
		const bool hasHi = !IsPosInfD( hii );
		const bool isFixed = hasLo && hasHi && ( loi == hii );

		bool rowFailed = false;

		if( hasLo && ( xi < loi ) )
		{
			const double be = loi - xi;
			if( !IsFiniteD( be ) )
			{
				outNonFiniteRow = i;
				return false;
			}
			if( be > outMaxBoundErr )
			{
				outMaxBoundErr = be;
			}
			rowFailed = true;
		}
		if( hasHi && ( xi > hii ) )
		{
			const double be = xi - hii;
			if( !IsFiniteD( be ) )
			{
				outNonFiniteRow = i;
				return false;
			}
			if( be > outMaxBoundErr )
			{
				outMaxBoundErr = be;
			}
			rowFailed = true;
		}

		double velErr = 0.0;
		if( isFixed )
		{
			velErr = 0.0;
		}
		else if( hasLo && ( xi <= loi ) )
		{
			velErr = ( wi < 0.0 ) ? -wi : 0.0;
			if( wi < -speedTol )
			{
				rowFailed = true;
			}
		}
		else if( hasHi && ( xi >= hii ) )
		{
			velErr = ( wi > 0.0 ) ? wi : 0.0;
			if( wi > speedTol )
			{
				rowFailed = true;
			}
		}
		else
		{
			velErr = AbsD( wi );
			if( velErr > speedTol )
			{
				rowFailed = true;
			}
		}

		if( !IsFiniteD( velErr ) )
		{
			outNonFiniteRow = i;
			return false;
		}
		if( velErr > outMaxVelErr )
		{
			outMaxVelErr = velErr;
		}

		double comp = 0.0;
		if( hasLo && ( wi > 0.0 ) )
		{
			const double distLo = AbsD( xi - loi );
			comp = distLo * wi;
		}
		else if( hasHi && ( wi < 0.0 ) )
		{
			const double distHi = AbsD( hii - xi );
			comp = distHi * ( -wi );
		}

		if( !IsFiniteD( comp ) )
		{
			outNonFiniteRow = i;
			return false;
		}
		if( comp > outMaxComp )
		{
			outMaxComp = comp;
		}

		if( rowFailed )
		{
			++outCertDropped;
			RecordMinBadRow( outMinCertBadRow, i );
		}
	}

	outMaxBoundErr = CanonicalZeroD( outMaxBoundErr );
	outMaxVelErr = CanonicalZeroD( outMaxVelErr );
	outMaxComp = CanonicalZeroD( outMaxComp );
	return true;
}

inline void InitOutcomeDefaults( sxSolveOutcome_t& o, const uint32 path )
{
	o.path = path;
	o.status = SX_SOLVE_OK;
	o.iterations = 0U;
	o.rowsDropped = 0U;
	o.flags = 0U;
	o.badRow = SX_ABSENT_INDEX;
	o.maxBoundError = 0.0;
	o.maxVelocityError = 0.0;
	o.maxComplementarity = 0.0;
	o.maxGapError = 0.0;
	o.maxDiagonalSpeed = 0.0;
}
} // namespace

// ============================================================================
// Public Sizing, Regularization, Pivot Floor, Dot & Event Selector Helpers
// ============================================================================

uint32 SX_LCP_PaddedStride( const uint32 n )
{
	if( n > 0xFFFFFFFCU )
	{
		return 0U;
	}
	return ( n + 3U ) & ~3U;
}

bool SX_LCP_WorkspaceBytes( const uint32 n, uint64& outBytes )
{
	if( n == 0U )
	{
		outBytes = 0ULL;
		return true;
	}

	const uint64 n64 = (uint64)n;
	const uint64 p64 = ( n64 + 3ULL ) & ~3ULL;

	uint64 rowBytes = 0ULL;
	uint64 matBytes = 0ULL;
	uint64 vecBytes = 0ULL;
	if( !MulFitsU64( 8ULL, p64, rowBytes ) ||
		!MulFitsU64( n64, rowBytes, matBytes ) ||
		!MulFitsU64( 76ULL, p64, vecBytes ) ||
		!AddFitsU64( matBytes, vecBytes, outBytes ) )
	{
		outBytes = 0ULL;
		return false;
	}
	return true;
}

void SX_LCP_RegularizeDiagonal(
	const double physDiag,
	const float lcpDiagonal,
	double& outRegDiag,
	double& outActualAdded )
{
	sxFpScope_t fp;

	const double baseDiag = (double)lcpDiagonal;
	if( !IsFiniteD( physDiag ) || !IsFiniteD( baseDiag ) )
	{
		const double qnan = BitsToDouble( SX_QNAN_F64_BITS );
		outRegDiag = qnan;
		outActualAdded = qnan;
		return;
	}

	const double relDiag = SX_LCP_REL_DIAG_SCALE * physDiag;
	const double r = ( baseDiag >= relDiag ) ? baseDiag : relDiag;
	const double regDiag = physDiag + r;
	const double actualAdded = regDiag - physDiag;

	if( !IsFiniteD( regDiag ) || !IsFiniteD( actualAdded ) )
	{
		outRegDiag = regDiag;
		outActualAdded = actualAdded;
		return;
	}

	outRegDiag = CanonicalZeroD( regDiag );
	outActualAdded = CanonicalZeroD( actualAdded );
}

double SX_LCP_ComputePivotFloor( const double* A, const uint32 n, const uint32 stride )
{
	sxFpScope_t fp;

	if( ( A == NULL ) || ( n == 0U ) || ( stride < n ) )
	{
		return SX_LCP_PIVOT_MIN;
	}

	double maxDiag = 0.0;
	for( uint32 i = 0U; i < n; ++i )
	{
		const double d = A[(size_t)i * (size_t)stride + (size_t)i];
		if( !IsFiniteD( d ) )
		{
			return BitsToDouble( SX_QNAN_F64_BITS );
		}
		if( d > maxDiag )
		{
			maxDiag = d;
		}
	}

	const double scaled = SX_LCP_PIVOT_SCALE * maxDiag;
	return ( scaled > SX_LCP_PIVOT_MIN ) ? scaled : SX_LCP_PIVOT_MIN;
}

double SX_LCP_Dot( const double* a, const double* b, const uint32 count )
{
	sxFpScope_t fp;

	if( ( count == 0U ) || ( a == NULL ) || ( b == NULL ) )
	{
		return 0.0;
	}
	return CanonicalZeroD( SeqDotD( a, b, count ) );
}

bool SX_LCP_IsBetterEvent(
	const double candLen,
	const uint32 candID,
	const bool candIsBound,
	const double bestLen,
	const uint32 bestID,
	const bool bestIsBound )
{
	sxFpScope_t fp;

	const sxLcpEventKind_t candKind = candIsBound ? SX_LCP_EVENT_TO_LOW : SX_LCP_EVENT_TO_EQ;
	const sxLcpEventKind_t bestKind = bestIsBound ? SX_LCP_EVENT_TO_LOW : SX_LCP_EVENT_TO_EQ;
	return IsBetterEventImpl( candLen, candID, candKind, bestLen, bestID, bestKind );
}

// ============================================================================
// Public Dense Cholesky & LDL^T Factorizations and Solves
// ============================================================================

sxStatus_t SX_LCP_FactorCholesky(
	const double* A,
	const uint32 n,
	const uint32 stride,
	const uint32* activeIDs,
	const uint32 k,
	const double pivotFloor,
	double* outL,
	const uint32 outStride,
	uint32& outFailedID,
	bool& outNonFinite )
{
	sxFpScope_t fp;
	return FactorCholeskyImpl( A, n, stride, activeIDs, k, pivotFloor, outL, outStride, outFailedID, outNonFinite );
}

sxStatus_t SX_LCP_SolveCholesky(
	const double* L,
	const uint32 k,
	const uint32 stride,
	const double* rhs,
	double* outX )
{
	sxFpScope_t fp;
	return SolveCholeskyImpl( L, k, stride, rhs, outX );
}

sxStatus_t SX_LCP_FactorLDLT(
	const double* A,
	const uint32 n,
	const uint32 stride,
	const uint32* orderedIDs,
	const uint32 k,
	const double pivotFloor,
	double* outLD,
	const uint32 outStride,
	uint32& outFailedID,
	bool& outNonFinite )
{
	sxFpScope_t fp;
	return FactorLDLTImpl( A, n, stride, orderedIDs, k, pivotFloor, outLD, outStride, outFailedID, outNonFinite );
}

sxStatus_t SX_LCP_SolveLDLT(
	const double* LD,
	const uint32 k,
	const uint32 stride,
	const double* rhs,
	double* outX )
{
	sxFpScope_t fp;
	return SolveLDLTImpl( LD, k, stride, rhs, outX );
}

// ============================================================================
// Public Incremental LDL^T Methods
// ============================================================================

sxStatus_t sxLcpIncremental_t::Border(
	const double* A,
	const uint32 newRowID,
	const bool reuseYZ,
	uint32& outFailedID,
	bool& outNonFinite )
{
	sxFpScope_t fp;
	return IncBorderImpl( *this, A, newRowID, reuseYZ, outFailedID, outNonFinite );
}

sxStatus_t sxLcpIncremental_t::Remove(
	const double* A,
	const uint32 posInFactor,
	uint32& outFailedID,
	bool& outNonFinite )
{
	sxFpScope_t fp;
	return IncRemoveImpl( *this, A, posInFactor, outFailedID, outNonFinite );
}

sxStatus_t sxLcpIncremental_t::Solve( const double* rhs, double* outX )
{
	sxFpScope_t fp;
	return IncSolveImpl( *this, rhs, outX );
}

// ============================================================================
// Public Cold Deterministic Scalar Boxed LCP Solver (M1-F1 §4)
// ============================================================================

inline bool IsAlignedPtr( const void* p, const size_t align )
{
	return ( p == NULL ) || ( ( reinterpret_cast<uintptr_t>( p ) & ( align - 1U ) ) == 0U );
}

struct sxLcpArenaScope_t
{
	sxArena_t&	arena;
	uint32		mark;
	bool		active;

	explicit sxLcpArenaScope_t( sxArena_t& a, const uint32 m ) : arena( a ), mark( m ), active( true ) {}
	~sxLcpArenaScope_t()
	{
		if( active )
		{
			SX_ArenaRewind( arena, mark );
		}
	}
};

static void ResetLcpOutMetadata( sxLcpOutput_t& out, const uint32 path, const uint32 status )
{
	out.nActive = 0U;
	out.factorStride = 0U;
	out.factorKind = SX_FACTOR_ABSENT;
	InitOutcomeDefaults( out.outcome, path );
	out.outcome.status = status;
	if( out.traceCount != NULL )
	{
		*out.traceCount = 0U;
	}
}

sxStatus_t SX_LCP_Solve( const sxLcpInput_t& in, sxArena_t& arena, sxLcpOutput_t& out )
{
	sxFpScope_t fp;

	if( !IsAlignedPtr( out.traceCount, sizeof( uint32 ) ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	// Empty island: zero reads of A, b, lo, hi, x, or arena.
	if( in.n == 0U )
	{
		ResetLcpOutMetadata( out, SX_PATH_EMPTY, SX_SOLVE_OK );
		return SX_OK;
	}

	// Structural argument validation before touching out or dereferencing matrices.
	if( ( in.A == NULL ) || ( in.b == NULL ) || ( in.lo == NULL ) || ( in.hi == NULL ) || ( out.x == NULL ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( in.gatherFinalCholesky && ( ( out.factor == NULL ) || ( out.activeIDs == NULL ) ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( ( out.traceWinners != NULL ) && ( out.traceCount == NULL ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( ( out.traceCap > 0U ) && ( out.traceWinners == NULL ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( ( in.pivotsPerRow == 0U ) ||
		!IsFiniteD( in.impulseTol ) || ( in.impulseTol < 0.0 ) ||
		!IsFiniteD( in.speedTol ) || ( in.speedTol < 0.0 ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !IsAlignedPtr( arena.base, 16U ) ||
		!IsAlignedPtr( in.A, sizeof( double ) ) ||
		!IsAlignedPtr( in.b, sizeof( double ) ) ||
		!IsAlignedPtr( in.lo, sizeof( double ) ) ||
		!IsAlignedPtr( in.hi, sizeof( double ) ) ||
		!IsAlignedPtr( out.x, sizeof( double ) ) ||
		!IsAlignedPtr( out.w, sizeof( double ) ) ||
		!IsAlignedPtr( in.loCoeff, sizeof( double ) ) ||
		!IsAlignedPtr( in.hiCoeff, sizeof( double ) ) ||
		!IsAlignedPtr( out.factor, sizeof( double ) ) ||
		!IsAlignedPtr( out.traceLengths, sizeof( double ) ) ||
		!IsAlignedPtr( in.boxIndex, sizeof( uint32 ) ) ||
		!IsAlignedPtr( out.activeIDs, sizeof( uint32 ) ) ||
		!IsAlignedPtr( out.traceWinners, sizeof( uint32 ) ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	// Capacity preflight: dimension ceiling and widened workspace / input byte products.
	uint64 wsBytes = 0ULL;
	if( ( in.n > SX_LCP_MAX_ROWS ) ||
		!SX_LCP_WorkspaceBytes( in.n, wsBytes ) ||
		( wsBytes > (uint64)UINT32_MAX ) )
	{
		ResetLcpOutMetadata( out, SX_PATH_FULL, SX_SOLVE_CAPACITY );
		return SX_CAPACITY;
	}

	const uint32 n = in.n;
	const uint32 p = SX_LCP_PaddedStride( n );

	if( ( p == 0U ) || ( in.stride < p ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	uint64 aBytes = 0ULL;
	uint64 factorMaxBytes = 0ULL;
	if( !MatrixBytesU64( n, in.stride, aBytes ) || !MatrixBytesU64( n, p, factorMaxBytes ) )
	{
		ResetLcpOutMetadata( out, SX_PATH_FULL, SX_SOLVE_CAPACITY );
		return SX_CAPACITY;
	}
	const uint64 vecDBytes = (uint64)n * (uint64)sizeof( double );
	const uint64 vecUBytes = (uint64)n * (uint64)sizeof( uint32 );

	// Validate boxIndex structure: absent, or strictly in-range non-self independent reference.
	bool hasIndexedRows = false;
	if( in.boxIndex != NULL )
	{
		for( uint32 i = 0U; i < n; ++i )
		{
			const uint32 ref = in.boxIndex[i];
			if( ref == SX_ABSENT_INDEX )
			{
				continue;
			}
			hasIndexedRows = true;
			if( ( ref >= n ) || ( ref == i ) || ( in.boxIndex[ref] != SX_ABSENT_INDEX ) )
			{
				return SX_INVALID_ARGUMENT;
			}
		}
		if( hasIndexedRows && ( ( in.loCoeff == NULL ) || ( in.hiCoeff == NULL ) ) )
		{
			return SX_INVALID_ARGUMENT;
		}
	}

	// Verify disjointness of writable output buffers against each other and read-only inputs.
	const void* writePtrs[7] =
	{
		out.x,
		out.w,
		in.gatherFinalCholesky ? out.factor : NULL,
		out.activeIDs,
		( out.traceCap > 0U ) ? out.traceWinners : NULL,
		( ( out.traceCap > 0U ) && ( out.traceLengths != NULL ) ) ? out.traceLengths : NULL,
		out.traceCount
	};
	const uint64 writeSizes[7] =
	{
		vecDBytes,
		( out.w != NULL ) ? vecDBytes : 0ULL,
		in.gatherFinalCholesky ? factorMaxBytes : 0ULL,
		( out.activeIDs != NULL ) ? vecUBytes : 0ULL,
		( out.traceCap > 0U ) ? ( (uint64)out.traceCap * (uint64)sizeof( uint32 ) ) : 0ULL,
		( ( out.traceCap > 0U ) && ( out.traceLengths != NULL ) ) ? ( (uint64)out.traceCap * (uint64)sizeof( double ) ) : 0ULL,
		( out.traceCount != NULL ) ? (uint64)sizeof( uint32 ) : 0ULL
	};
	const void* readPtrs[7] =
	{
		in.A,
		in.b,
		in.lo,
		in.hi,
		in.boxIndex,
		hasIndexedRows ? in.loCoeff : NULL,
		hasIndexedRows ? in.hiCoeff : NULL
	};
	const uint64 readSizes[7] =
	{
		aBytes,
		vecDBytes,
		vecDBytes,
		vecDBytes,
		( in.boxIndex != NULL ) ? vecUBytes : 0ULL,
		hasIndexedRows ? vecDBytes : 0ULL,
		hasIndexedRows ? vecDBytes : 0ULL
	};

	for( uint32 a = 0U; a < 7U; ++a )
	{
		if( ( writePtrs[a] == NULL ) || ( writeSizes[a] == 0ULL ) )
		{
			continue;
		}
		for( uint32 b = a + 1U; b < 7U; ++b )
		{
			if( RangesOverlap( writePtrs[a], writeSizes[a], writePtrs[b], writeSizes[b] ) )
			{
				return SX_INVALID_ARGUMENT;
			}
		}
		for( uint32 r = 0U; r < 7U; ++r )
		{
			if( RangesOverlap( writePtrs[a], writeSizes[a], readPtrs[r], readSizes[r] ) )
			{
				return SX_INVALID_ARGUMENT;
			}
		}
	}

	// Scan live numerical inputs for nonfinite values, exact symmetry of A, and reversed intervals.
	bool hasNonFinite = false;
	uint32 nonFiniteBadRow = SX_ABSENT_INDEX;
	bool hasInvalidInput = false;

	for( uint32 i = 0U; i < n; ++i )
	{
		const double* rowAi = in.A + (size_t)i * (size_t)in.stride;
		for( uint32 j = 0U; j <= i; ++j )
		{
			const double aij = rowAi[j];
			const double aji = in.A[(size_t)j * (size_t)in.stride + (size_t)i];
			if( !IsFiniteD( aij ) || !IsFiniteD( aji ) )
			{
				hasNonFinite = true;
				RecordMinBadRow( nonFiniteBadRow, ( j < i ) ? j : i );
			}
			else if( aij != aji )
			{
				hasInvalidInput = true;
			}
		}

		if( !IsFiniteD( in.b[i] ) )
		{
			hasNonFinite = true;
			RecordMinBadRow( nonFiniteBadRow, i );
		}

		const bool isIndexed = ( in.boxIndex != NULL ) && ( in.boxIndex[i] != SX_ABSENT_INDEX );
		if( !isIndexed )
		{
			const double loi = in.lo[i];
			const double hii = in.hi[i];
			const bool badLo = IsNaND( loi ) || IsPosInfD( loi );
			const bool badHi = IsNaND( hii ) || IsNegInfD( hii );
			if( badLo || badHi )
			{
				hasNonFinite = true;
				RecordMinBadRow( nonFiniteBadRow, i );
			}
			else if( loi > hii )
			{
				hasInvalidInput = true;
			}
		}
		else
		{
			const double lc = in.loCoeff[i];
			const double hc = in.hiCoeff[i];
			if( IsNaND( lc ) || IsPosInfD( lc ) || IsNaND( hc ) || IsNegInfD( hc ) )
			{
				hasNonFinite = true;
				RecordMinBadRow( nonFiniteBadRow, i );
			}
		}
	}

	if( hasInvalidInput )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( hasNonFinite )
	{
		ClearVectorD( out.x, n );
		ClearVectorD( out.w, n );
		ResetLcpOutMetadata( out, SX_PATH_FULL, SX_SOLVE_NONFINITE );
		out.outcome.badRow = nonFiniteBadRow;
		out.outcome.maxBoundError = DBL_MAX;
		out.outcome.maxVelocityError = DBL_MAX;
		out.outcome.maxComplementarity = DBL_MAX;
		return SX_NUMERICAL_FAILURE;
	}

	// Preflight workspace overlap before advancing arena cursor.
	if( arena.base != NULL )
	{
		const uint64 predStart = ( (uint64)arena.used + 15ULL ) & ~15ULL;
		const uint64 predEnd = predStart + wsBytes;
		if( ( predEnd >= predStart ) && ( predEnd <= (uint64)arena.capacity ) )
		{
			const byte* predBase = arena.base + predStart;
			for( uint32 a = 0U; a < 7U; ++a )
			{
				if( RangesOverlap( predBase, wsBytes, writePtrs[a], writeSizes[a] ) )
				{
					return SX_INVALID_ARGUMENT;
				}
			}
			for( uint32 r = 0U; r < 7U; ++r )
			{
				if( RangesOverlap( predBase, wsBytes, readPtrs[r], readSizes[r] ) )
				{
					return SX_INVALID_ARGUMENT;
				}
			}
		}
	}

	// Allocate the single 16-byte-aligned 8np + 76p private workspace block atomically, rewound on every exit.
	const uint32 arenaMark = SX_ArenaMark( arena );
	const sxSpan_t wsSpan = SX_ArenaAllocSpan( arena, (uint32)wsBytes, 16U );
	if( wsSpan.count == 0U )
	{
		ResetLcpOutMetadata( out, SX_PATH_FULL, SX_SOLVE_CAPACITY );
		return SX_CAPACITY;
	}
	const sxLcpArenaScope_t arenaScope( arena, arenaMark );
	ResetLcpOutMetadata( out, SX_PATH_FULL, SX_SOLVE_OK );

	byte* wsBase = arena.base + wsSpan.first;

	// Zero-initialize entire private workspace including padding.
	memset( wsBase, 0, (size_t)wsBytes );

	// Carve aligned arrays: 1x D[n][p], 8x D[p], 3x U[p] -> 8np + 76p bytes exact.
	size_t off = 0U;
	double* LD = reinterpret_cast<double*>( wsBase + off );
	off += (size_t)n * (size_t)p * sizeof( double );
	double* x = reinterpret_cast<double*>( wsBase + off );
	off += (size_t)p * sizeof( double );
	double* w = reinterpret_cast<double*>( wsBase + off );
	off += (size_t)p * sizeof( double );
	double* dx = reinterpret_cast<double*>( wsBase + off );
	off += (size_t)p * sizeof( double );
	double* dw = reinterpret_cast<double*>( wsBase + off );
	off += (size_t)p * sizeof( double );
	double* lo = reinterpret_cast<double*>( wsBase + off );
	off += (size_t)p * sizeof( double );
	double* hi = reinterpret_cast<double*>( wsBase + off );
	off += (size_t)p * sizeof( double );
	double* y = reinterpret_cast<double*>( wsBase + off );
	off += (size_t)p * sizeof( double );
	double* z = reinterpret_cast<double*>( wsBase + off );
	off += (size_t)p * sizeof( double );
	uint32* idOrder = reinterpret_cast<uint32*>( wsBase + off );
	off += (size_t)p * sizeof( uint32 );
	uint32* idToPos = reinterpret_cast<uint32*>( wsBase + off );
	off += (size_t)p * sizeof( uint32 );
	uint32* rowState = reinterpret_cast<uint32*>( wsBase + off );

	for( uint32 i = 0U; i < p; ++i )
	{
		idOrder[i] = SX_ABSENT_INDEX;
		idToPos[i] = SX_ABSENT_INDEX;
		rowState[i] = SX_LCP_STATE_PENDING;
	}

	sxLcpControl_t ctrl;
	ctrl.block = wsSpan;
	ctrl.n = n;
	ctrl.stride = p;
	ctrl.k = 0U;
	ctrl.drive = SX_ABSENT_INDEX;
	ctrl.attempt = 0U;
	ctrl.flags = 0U;

	// Compute common squared-pivot floor from canonical diagonal before any elimination.
	double maxDiag = 0.0;
	for( uint32 i = 0U; i < n; ++i )
	{
		const double d = in.A[(size_t)i * (size_t)in.stride + (size_t)i];
		if( d > maxDiag )
		{
			maxDiag = d;
		}
	}
	const double scaledFloor = SX_LCP_PIVOT_SCALE * maxDiag;
	ctrl.pivotFloor = ( scaledFloor > SX_LCP_PIVOT_MIN ) ? scaledFloor : SX_LCP_PIVOT_MIN;

	sxLcpIncremental_t inc;
	inc.LD = LD;
	inc.idOrder = idOrder;
	inc.idToPos = idToPos;
	inc.y = y;
	inc.z = z;
	inc.n = n;
	inc.stride = p;
	inc.k = 0U;
	inc.pivotFloor = ctrl.pivotFloor;
	inc.aStride = in.stride;

	uint64 totalIterations = 0ULL;
	uint32 rowsDropped = 0U;
	uint32 badRow = SX_ABSENT_INDEX;
	bool forceFailPending = in.forceFirstIncrementalFail;

	auto finishNonFinite = [&]() -> sxStatus_t
	{
		ClearVectorD( out.x, n );
		ClearVectorD( out.w, n );
		out.nActive = 0U;
		out.factorStride = 0U;
		out.factorKind = SX_FACTOR_ABSENT;
		out.outcome.path = SX_PATH_FULL;
		out.outcome.status = SX_SOLVE_NONFINITE;
		out.outcome.iterations = SaturateU32( totalIterations );
		out.outcome.rowsDropped = rowsDropped;
		out.outcome.flags = ctrl.flags & SX_LCP_PUBLIC_FLAG_MASK;
		out.outcome.badRow = badRow;
		out.outcome.maxBoundError = DBL_MAX;
		out.outcome.maxVelocityError = DBL_MAX;
		out.outcome.maxComplementarity = DBL_MAX;
		out.outcome.maxGapError = 0.0;
		out.outcome.maxDiagonalSpeed = 0.0;
		return SX_NUMERICAL_FAILURE;
	};

	auto finishFiniteFailure = [&]( const uint32 failStatus ) -> sxStatus_t
	{
		double maxBE = 0.0;
		double maxVE = 0.0;
		double maxComp = 0.0;
		uint32 certDropped = 0U;
		uint32 certBadRow = SX_ABSENT_INDEX;
		uint32 nfRow = SX_ABSENT_INDEX;
		const bool evalOk = EvaluateCanonicalResiduals(
			in.A, in.b, lo, hi, x, n, in.stride, in.speedTol,
			w, maxBE, maxVE, maxComp, certDropped, certBadRow, nfRow );

		ClearVectorD( out.x, n );
		ClearVectorD( out.w, n );
		out.nActive = 0U;
		out.factorStride = 0U;
		out.factorKind = SX_FACTOR_ABSENT;
		out.outcome.path = SX_PATH_FULL;
		out.outcome.status = failStatus;
		out.outcome.iterations = SaturateU32( totalIterations );
		out.outcome.rowsDropped = rowsDropped;
		out.outcome.flags = ctrl.flags & SX_LCP_PUBLIC_FLAG_MASK;
		out.outcome.badRow = badRow;
		if( evalOk )
		{
			out.outcome.maxBoundError = maxBE;
			out.outcome.maxVelocityError = maxVE;
			out.outcome.maxComplementarity = maxComp;
		}
		else
		{
			out.outcome.maxBoundError = DBL_MAX;
			out.outcome.maxVelocityError = DBL_MAX;
			out.outcome.maxComplementarity = DBL_MAX;
		}
		out.outcome.maxGapError = 0.0;
		out.outcome.maxDiagonalSpeed = 0.0;
		return SX_NUMERICAL_FAILURE;
	};

	// Incremental border with single dense-repair recovery policy (M1-F1 §4 step 5).
	auto borderWithRepair = [&]( const uint32 newID, const bool reuseYZ, uint32& outTermStatus ) -> bool
	{
		uint32 failID = SX_ABSENT_INDEX;
		bool nonFin = false;
		sxStatus_t st = SX_OK;

		if( forceFailPending )
		{
			forceFailPending = false;
			failID = newID;
			nonFin = false;
			st = SX_NUMERICAL_FAILURE;
		}
		else
		{
			st = IncBorderImpl( inc, in.A, newID, reuseYZ, failID, nonFin );
		}

		if( st == SX_OK )
		{
			ctrl.k = inc.k;
			return true;
		}

		ctrl.flags |= SX_SOLVE_FLAG_FACTOR_FAILURE;
		RecordMinBadRow( badRow, failID );

		if( nonFin )
		{
			outTermStatus = SX_SOLVE_NONFINITE;
			return false;
		}
		if( ( ctrl.flags & SX_LCP_PRIV_REPAIR_SPENT ) != 0U )
		{
			outTermStatus = SX_SOLVE_FACTOR_FAILURE;
			return false;
		}

		// Spend the single dense repair on the requested new list (old C + newID).
		ctrl.flags |= SX_LCP_PRIV_REPAIR_SPENT;
		inc.idOrder[inc.k] = newID;
		inc.idToPos[newID] = inc.k;
		++inc.k;
		ctrl.k = inc.k;

		uint32 repFailID = SX_ABSENT_INDEX;
		bool repNonFin = false;
		const sxStatus_t repSt = FactorLDLTImpl(
			in.A, n, in.stride, inc.idOrder, inc.k, ctrl.pivotFloor, inc.LD, inc.stride, repFailID, repNonFin );
		if( repSt != SX_OK )
		{
			RecordMinBadRow( badRow, repFailID );
			outTermStatus = repNonFin ? SX_SOLVE_NONFINITE : SX_SOLVE_FACTOR_FAILURE;
			return false;
		}
		return true;
	};

	// Incremental remove with single dense-repair recovery policy (M1-F1 §4 step 5).
	auto removeWithRepair = [&]( const uint32 pos, uint32& outTermStatus ) -> bool
	{
		uint32 failID = SX_ABSENT_INDEX;
		bool nonFin = false;
		sxStatus_t st = SX_OK;

		if( forceFailPending )
		{
			forceFailPending = false;
			const uint32 m = inc.k - 1U;
			const uint32 remID = inc.idOrder[pos];
			const uint32 lastID = inc.idOrder[m];
			inc.idToPos[remID] = SX_ABSENT_INDEX;
			if( pos != m )
			{
				inc.idOrder[pos] = lastID;
				inc.idToPos[lastID] = pos;
				failID = lastID;
			}
			else
			{
				failID = remID;
			}
			inc.idOrder[m] = SX_ABSENT_INDEX;
			inc.k = m;
			nonFin = false;
			st = SX_NUMERICAL_FAILURE;
		}
		else
		{
			st = IncRemoveImpl( inc, in.A, pos, failID, nonFin );
		}

		ctrl.k = inc.k;
		if( st == SX_OK )
		{
			return true;
		}

		ctrl.flags |= SX_SOLVE_FLAG_FACTOR_FAILURE;
		RecordMinBadRow( badRow, failID );

		if( nonFin )
		{
			outTermStatus = SX_SOLVE_NONFINITE;
			return false;
		}
		if( ( ctrl.flags & SX_LCP_PRIV_REPAIR_SPENT ) != 0U )
		{
			outTermStatus = SX_SOLVE_FACTOR_FAILURE;
			return false;
		}

		// Spend the single dense repair on the requested new list (already updated in inc.idOrder[0..inc.k-1]).
		ctrl.flags |= SX_LCP_PRIV_REPAIR_SPENT;
		uint32 repFailID = SX_ABSENT_INDEX;
		bool repNonFin = false;
		const sxStatus_t repSt = FactorLDLTImpl(
			in.A, n, in.stride, inc.idOrder, inc.k, ctrl.pivotFloor, inc.LD, inc.stride, repFailID, repNonFin );
		if( repSt != SX_OK )
		{
			RecordMinBadRow( badRow, repFailID );
			outTermStatus = repNonFin ? SX_SOLVE_NONFINITE : SX_SOLVE_FACTOR_FAILURE;
			return false;
		}
		return true;
	};

	// Step 1: Initialize bounds and feasible starting origin x = clamp(0, lo, hi) for independent rows, 0 for indexed rows.
	uint32 numUnbounded = 0U;
	for( uint32 i = 0U; i < n; ++i )
	{
		const bool isIndexed = ( in.boxIndex != NULL ) && ( in.boxIndex[i] != SX_ABSENT_INDEX );
		if( !isIndexed )
		{
			lo[i] = CanonicalZeroD( in.lo[i] );
			hi[i] = CanonicalZeroD( in.hi[i] );
			if( 0.0 < lo[i] )
			{
				x[i] = lo[i];
			}
			else if( 0.0 > hi[i] )
			{
				x[i] = hi[i];
			}
			else
			{
				x[i] = 0.0;
			}

			if( IsNegInfD( lo[i] ) && IsPosInfD( hi[i] ) )
			{
				inc.idOrder[numUnbounded] = i;
				inc.idToPos[i] = numUnbounded;
				rowState[i] = SX_LCP_STATE_EQUALITY;
				++numUnbounded;
			}
		}
		else
		{
			lo[i] = BitsToDouble( SX_F64_NEG_INF );
			hi[i] = BitsToDouble( SX_F64_POS_INF );
			x[i] = 0.0;
		}
	}

	// Step 2: Group 1 — factor and solve all fully unbounded independent rows together.
	inc.k = numUnbounded;
	ctrl.k = numUnbounded;
	if( numUnbounded > 0U )
	{
		uint32 failID = SX_ABSENT_INDEX;
		bool nonFin = false;
		const sxStatus_t fSt = FactorLDLTImpl(
			in.A, n, in.stride, inc.idOrder, numUnbounded, ctrl.pivotFloor, inc.LD, inc.stride, failID, nonFin );
		if( fSt != SX_OK )
		{
			ctrl.flags |= SX_SOLVE_FLAG_FACTOR_FAILURE;
			RecordMinBadRow( badRow, failID );
			return nonFin ? finishNonFinite() : finishFiniteFailure( SX_SOLVE_FACTOR_FAILURE );
		}

		// Form rhs[pos] = b[id] - A[id, out] * x[out] accumulating out-of-block terms in canonical order.
		for( uint32 pos = 0U; pos < numUnbounded; ++pos )
		{
			const uint32 id = inc.idOrder[pos];
			const double* rowA = in.A + (size_t)id * (size_t)in.stride;
			double outDot = 0.0;
			for( uint32 j = 0U; j < n; ++j )
			{
				if( rowState[j] != SX_LCP_STATE_EQUALITY )
				{
					outDot = outDot + ( rowA[j] * x[j] );
				}
			}
			const double rhsVal = in.b[id] - outDot;
			if( !IsFiniteD( rhsVal ) )
			{
				RecordMinBadRow( badRow, id );
				return finishNonFinite();
			}
			dx[pos] = rhsVal;
		}

		const sxStatus_t sSt = IncSolveImpl( inc, dx, dw );
		if( sSt != SX_OK )
		{
			RecordMinBadRow( badRow, inc.idOrder[0] );
			return finishNonFinite();
		}

		for( uint32 pos = 0U; pos < numUnbounded; ++pos )
		{
			x[inc.idOrder[pos]] = CanonicalZeroD( dw[pos] );
		}
		ClearVectorD( dx, n );
		ClearVectorD( dw, n );
	}

	// Helper to drive a single pending row d (M1-F1 §4 steps 4-8).
	auto driveRow = [&]( const uint32 d, uint32& outFailStatus ) -> bool
	{
		ctrl.drive = d;
		ctrl.attempt = 0U;
		rowState[d] = SX_LCP_STATE_DRIVING;

		// Step 4: compute w[d] = dot(A[d,:], x) - b[d] in canonical order.
		const double* rowAd = in.A + (size_t)d * (size_t)in.stride;
		const double initDot = SeqDotD( rowAd, x, n );
		const double wdInit = initDot - in.b[d];
		if( !IsFiniteD( wdInit ) )
		{
			RecordMinBadRow( badRow, d );
			outFailStatus = SX_SOLVE_NONFINITE;
			return false;
		}
		w[d] = wdInit;

		// Fixed row finishes immediately without consuming an attempt.
		if( !IsNegInfD( lo[d] ) && !IsPosInfD( hi[d] ) && ( lo[d] == hi[d] ) )
		{
			x[d] = CanonicalZeroD( lo[d] );
			rowState[d] = SX_LCP_STATE_FIXED;
			ctrl.drive = SX_ABSENT_INDEX;
			return true;
		}

		for( ;; )
		{
			// Exact sign completion tests (no speedTol during driving).
			if( !IsNegInfD( lo[d] ) && ( x[d] == lo[d] ) && ( w[d] >= 0.0 ) )
			{
				rowState[d] = SX_LCP_STATE_LOW;
				ctrl.drive = SX_ABSENT_INDEX;
				return true;
			}
			if( !IsPosInfD( hi[d] ) && ( x[d] == hi[d] ) && ( w[d] <= 0.0 ) )
			{
				rowState[d] = SX_LCP_STATE_HIGH;
				ctrl.drive = SX_ABSENT_INDEX;
				return true;
			}
			const bool inInterior =
				( IsNegInfD( lo[d] ) || ( x[d] > lo[d] ) ) &&
				( IsPosInfD( hi[d] ) || ( x[d] < hi[d] ) );
			if( inInterior && ( w[d] == 0.0 ) )
			{
				uint32 termSt = SX_SOLVE_OK;
				if( !borderWithRepair( d, false, termSt ) )
				{
					outFailStatus = termSt;
					return false;
				}
				rowState[d] = SX_LCP_STATE_EQUALITY;
				ctrl.drive = SX_ABSENT_INDEX;
				return true;
			}

			// Step 6: check per-driver attempt budget before entering step 5.
			if( ctrl.attempt >= in.pivotsPerRow )
			{
				ctrl.flags |= SX_SOLVE_FLAG_CAPPED;
				RecordMinBadRow( badRow, d );
				outFailStatus = SX_SOLVE_CAPPED;
				return false;
			}
			++ctrl.attempt;
			++totalIterations;

			// Step 5: direction and derivatives.
			const double dir = ( w[d] < 0.0 ) ? 1.0 : -1.0;
			dx[d] = dir;

			if( inc.k > 0U )
			{
				for( uint32 pos = 0U; pos < inc.k; ++pos )
				{
					const uint32 cid = inc.idOrder[pos];
					dw[pos] = in.A[(size_t)cid * (size_t)in.stride + (size_t)d];
				}
				if( IncSolveImpl( inc, dw, dw ) != SX_OK )
				{
					RecordMinBadRow( badRow, d );
					outFailStatus = SX_SOLVE_NONFINITE;
					return false;
				}
				for( uint32 pos = 0U; pos < inc.k; ++pos )
				{
					const uint32 cid = inc.idOrder[pos];
					const double dxi = ( -dir ) * dw[pos];
					if( !IsFiniteD( dxi ) )
					{
						RecordMinBadRow( badRow, cid );
						outFailStatus = SX_SOLVE_NONFINITE;
						return false;
					}
					dx[cid] = dxi;
				}
			}

			// Compute dw[j] = dot(A[j, C], dx[C]) + A[j, d] * dir for processed LOW/HIGH rows and driver d.
			for( uint32 j = 0U; j < n; ++j )
			{
				const uint32 stJ = rowState[j];
				if( ( j != d ) && ( stJ != SX_LCP_STATE_LOW ) && ( stJ != SX_LCP_STATE_HIGH ) )
				{
					continue;
				}
				const double* rowAj = in.A + (size_t)j * (size_t)in.stride;
				double dotC = 0.0;
				for( uint32 pos = 0U; pos < inc.k; ++pos )
				{
					const uint32 cid = inc.idOrder[pos];
					dotC = dotC + ( rowAj[cid] * dx[cid] );
				}
				const double dwj = dotC + ( rowAj[d] * dir );
				if( !IsFiniteD( dwj ) )
				{
					RecordMinBadRow( badRow, j );
					outFailStatus = SX_SOLVE_NONFINITE;
					return false;
				}
				dw[j] = dwj;
			}

			// Step 6-7: limiting event construction and canonical lexicographic minimum selection.
			double bestLen = 0.0;
			uint32 bestID = SX_ABSENT_INDEX;
			sxLcpEventKind_t bestKind = SX_LCP_EVENT_NONE;
			bool wrongSideDrop = false;
			bool eventNonFinite = false;
			uint32 eventBadRow = SX_ABSENT_INDEX;

			auto considerCandidate = [&]( const double len, const uint32 id, const sxLcpEventKind_t kind )
			{
				if( IsBetterEventImpl( len, id, kind, bestLen, bestID, bestKind ) )
				{
					bestLen = len;
					bestID = id;
					bestKind = kind;
				}
			};

			auto evalDriverZeroSlack = [&]()
			{
				if( ( ( w[d] < 0.0 ) && ( dw[d] > 0.0 ) ) || ( ( w[d] > 0.0 ) && ( dw[d] < 0.0 ) ) )
				{
					const double len = ( -w[d] ) / dw[d];
					if( IsFiniteD( len ) && ( len > 0.0 ) )
					{
						considerCandidate( len, d, SX_LCP_EVENT_TO_EQ );
					}
				}
			};

			auto evalRowEvent = [&]( const uint32 j )
			{
				const uint32 stJ = rowState[j];
				if( ( stJ == SX_LCP_STATE_EQUALITY ) || ( j == d ) )
				{
					const double dxj = dx[j];
					if( ( dxj > 0.0 ) && !IsPosInfD( hi[j] ) )
					{
						const double num = hi[j] - x[j];
						if( !IsFiniteD( num ) )
						{
							eventNonFinite = true;
							RecordMinBadRow( eventBadRow, j );
							return;
						}
						if( num > 0.0 )
						{
							const double len = num / dxj;
							if( IsFiniteD( len ) && ( len > 0.0 ) )
							{
								considerCandidate( len, j, SX_LCP_EVENT_TO_HIGH );
							}
						}
						else if( num == 0.0 )
						{
							considerCandidate( 0.0, j, SX_LCP_EVENT_TO_HIGH );
						}
						else if( ( -num ) <= in.impulseTol )
						{
							considerCandidate( 0.0, j, SX_LCP_EVENT_TO_HIGH );
						}
						else
						{
							wrongSideDrop = true;
						}
					}
					else if( ( dxj < 0.0 ) && !IsNegInfD( lo[j] ) )
					{
						const double num = lo[j] - x[j];
						if( !IsFiniteD( num ) )
						{
							eventNonFinite = true;
							RecordMinBadRow( eventBadRow, j );
							return;
						}
						if( num < 0.0 )
						{
							const double len = num / dxj;
							if( IsFiniteD( len ) && ( len > 0.0 ) )
							{
								considerCandidate( len, j, SX_LCP_EVENT_TO_LOW );
							}
						}
						else if( num == 0.0 )
						{
							considerCandidate( 0.0, j, SX_LCP_EVENT_TO_LOW );
						}
						else if( num <= in.impulseTol )
						{
							considerCandidate( 0.0, j, SX_LCP_EVENT_TO_LOW );
						}
						else
						{
							wrongSideDrop = true;
						}
					}
				}
				else if( ( stJ == SX_LCP_STATE_LOW ) && ( dw[j] < 0.0 ) )
				{
					const double wj = w[j];
					if( wj > 0.0 )
					{
						const double len = ( -wj ) / dw[j];
						if( IsFiniteD( len ) && ( len > 0.0 ) )
						{
							considerCandidate( len, j, SX_LCP_EVENT_TO_EQ );
						}
					}
					else if( wj == 0.0 )
					{
						considerCandidate( 0.0, j, SX_LCP_EVENT_TO_EQ );
					}
					else if( ( -wj ) <= in.speedTol )
					{
						considerCandidate( 0.0, j, SX_LCP_EVENT_TO_EQ );
					}
					else
					{
						wrongSideDrop = true;
					}
				}
				else if( ( stJ == SX_LCP_STATE_HIGH ) && ( dw[j] > 0.0 ) )
				{
					const double wj = w[j];
					if( wj < 0.0 )
					{
						const double len = ( -wj ) / dw[j];
						if( IsFiniteD( len ) && ( len > 0.0 ) )
						{
							considerCandidate( len, j, SX_LCP_EVENT_TO_EQ );
						}
					}
					else if( wj == 0.0 )
					{
						considerCandidate( 0.0, j, SX_LCP_EVENT_TO_EQ );
					}
					else if( wj <= in.speedTol )
					{
						considerCandidate( 0.0, j, SX_LCP_EVENT_TO_EQ );
					}
					else
					{
						wrongSideDrop = true;
					}
				}
			};

			if( !in.reverseCandidateScan )
			{
				evalDriverZeroSlack();
				for( uint32 j = 0U; j < n; ++j )
				{
					evalRowEvent( j );
				}
			}
			else
			{
				for( uint32 jj = n; jj > 0U; --jj )
				{
					evalRowEvent( jj - 1U );
				}
				evalDriverZeroSlack();
			}

			if( eventNonFinite )
			{
				RecordMinBadRow( badRow, eventBadRow );
				outFailStatus = SX_SOLVE_NONFINITE;
				return false;
			}
			if( wrongSideDrop || ( bestKind == SX_LCP_EVENT_NONE ) )
			{
				rowState[d] = SX_LCP_STATE_DROPPED;
				++rowsDropped;
				ctrl.flags |= SX_SOLVE_FLAG_DROPPED;
				RecordMinBadRow( badRow, d );
				outFailStatus = SX_SOLVE_DROPPED;
				return false;
			}

			// Optional winner trace publication.
			if( out.traceCount != NULL )
			{
				const uint32 idx = *out.traceCount;
				if( ( out.traceWinners != NULL ) && ( idx < out.traceCap ) )
				{
					out.traceWinners[idx] = bestID;
					if( out.traceLengths != NULL )
					{
						out.traceLengths[idx] = CanonicalZeroD( bestLen );
					}
				}
				*out.traceCount = idx + 1U;
			}

			// Step 8: advance x on C and driver, and w on LOW/HIGH and driver.
			if( bestLen > 0.0 )
			{
				for( uint32 pos = 0U; pos < inc.k; ++pos )
				{
					const uint32 cid = inc.idOrder[pos];
					const double nx = x[cid] + ( bestLen * dx[cid] );
					if( !IsFiniteD( nx ) )
					{
						RecordMinBadRow( badRow, cid );
						outFailStatus = SX_SOLVE_NONFINITE;
						return false;
					}
					x[cid] = nx;
				}
				{
					const double nxd = x[d] + ( bestLen * dx[d] );
					if( !IsFiniteD( nxd ) )
					{
						RecordMinBadRow( badRow, d );
						outFailStatus = SX_SOLVE_NONFINITE;
						return false;
					}
					x[d] = nxd;
				}
				for( uint32 j = 0U; j < n; ++j )
				{
					const uint32 stJ = rowState[j];
					if( ( j != d ) && ( stJ != SX_LCP_STATE_LOW ) && ( stJ != SX_LCP_STATE_HIGH ) )
					{
						continue;
					}
					const double nw = w[j] + ( bestLen * dw[j] );
					if( !IsFiniteD( nw ) )
					{
						RecordMinBadRow( badRow, j );
						outFailStatus = SX_SOLVE_NONFINITE;
						return false;
					}
					w[j] = nw;
				}
			}

			// Snap ONLY the winning surface and update active set / factor.
			if( bestKind == SX_LCP_EVENT_TO_EQ )
			{
				w[bestID] = 0.0;
				const bool reuseYZ = ( bestID == d );
				uint32 termSt = SX_SOLVE_OK;
				if( !borderWithRepair( bestID, reuseYZ, termSt ) )
				{
					outFailStatus = termSt;
					return false;
				}
				rowState[bestID] = SX_LCP_STATE_EQUALITY;
				if( bestID == d )
				{
					ctrl.drive = SX_ABSENT_INDEX;
					return true;
				}
			}
			else if( bestKind == SX_LCP_EVENT_TO_LOW )
			{
				x[bestID] = lo[bestID];
				if( bestID == d )
				{
					rowState[d] = SX_LCP_STATE_LOW;
					ctrl.drive = SX_ABSENT_INDEX;
					return true;
				}
				w[bestID] = 0.0;
				const uint32 pos = inc.idToPos[bestID];
				uint32 termSt = SX_SOLVE_OK;
				if( !removeWithRepair( pos, termSt ) )
				{
					outFailStatus = termSt;
					return false;
				}
				rowState[bestID] = SX_LCP_STATE_LOW;
			}
			else // SX_LCP_EVENT_TO_HIGH
			{
				x[bestID] = hi[bestID];
				if( bestID == d )
				{
					rowState[d] = SX_LCP_STATE_HIGH;
					ctrl.drive = SX_ABSENT_INDEX;
					return true;
				}
				w[bestID] = 0.0;
				const uint32 pos = inc.idToPos[bestID];
				uint32 termSt = SX_SOLVE_OK;
				if( !removeWithRepair( pos, termSt ) )
				{
					outFailStatus = termSt;
					return false;
				}
				rowState[bestID] = SX_LCP_STATE_HIGH;
			}
		}
	};

	// Step 2-3: Drive Group 2 (bounded independent rows) in ascending canonical ID order.
	if( numUnbounded < n )
	{
		for( uint32 d = 0U; d < n; ++d )
		{
			const bool isIndexed = ( in.boxIndex != NULL ) && ( in.boxIndex[d] != SX_ABSENT_INDEX );
			if( isIndexed || ( rowState[d] != SX_LCP_STATE_PENDING ) )
			{
				continue;
			}
			uint32 failSt = SX_SOLVE_OK;
			if( !driveRow( d, failSt ) )
			{
				return ( failSt == SX_SOLVE_NONFINITE ) ? finishNonFinite() : finishFiniteFailure( failSt );
			}
		}

		// Step 3: Freeze finite bounds ONCE for all indexed rows before driving Group 3.
		if( hasIndexedRows )
		{
			for( uint32 j = 0U; j < n; ++j )
			{
				const uint32 ref = in.boxIndex[j];
				if( ref == SX_ABSENT_INDEX )
				{
					continue;
				}
				const double xref = x[ref];
				if( !IsNegInfD( in.loCoeff[j] ) )
				{
					const double prod = in.loCoeff[j] * xref;
					if( !IsFiniteD( prod ) )
					{
						RecordMinBadRow( badRow, j );
						return finishNonFinite();
					}
					lo[j] = CanonicalZeroD( -AbsD( prod ) );
				}
				else
				{
					lo[j] = BitsToDouble( SX_F64_NEG_INF );
				}

				if( !IsPosInfD( in.hiCoeff[j] ) )
				{
					const double prod = in.hiCoeff[j] * xref;
					if( !IsFiniteD( prod ) )
					{
						RecordMinBadRow( badRow, j );
						return finishNonFinite();
					}
					hi[j] = CanonicalZeroD( AbsD( prod ) );
				}
				else
				{
					hi[j] = BitsToDouble( SX_F64_POS_INF );
				}
			}

			// Drive Group 3 (indexed rows) in ascending canonical ID order.
			for( uint32 d = 0U; d < n; ++d )
			{
				if( in.boxIndex[d] == SX_ABSENT_INDEX )
				{
					continue;
				}
				uint32 failSt = SX_SOLVE_OK;
				if( !driveRow( d, failSt ) )
				{
					return ( failSt == SX_SOLVE_NONFINITE ) ? finishNonFinite() : finishFiniteFailure( failSt );
				}
			}
		}
	}

	// Step 9: Canonical Residual Certification (M1-F1 §4).
	// Snap out-of-bound trial entries ONLY within impulseTol, then recompute all canonical slacks.
	for( uint32 i = 0U; i < n; ++i )
	{
		if( !IsFiniteD( x[i] ) )
		{
			RecordMinBadRow( badRow, i );
			return finishNonFinite();
		}
		if( !IsNegInfD( lo[i] ) && ( x[i] < lo[i] ) )
		{
			const double err = lo[i] - x[i];
			if( err <= in.impulseTol )
			{
				x[i] = lo[i];
			}
		}
		if( !IsPosInfD( hi[i] ) && ( x[i] > hi[i] ) )
		{
			const double err = x[i] - hi[i];
			if( err <= in.impulseTol )
			{
				x[i] = hi[i];
			}
		}
		x[i] = CanonicalZeroD( x[i] );
	}

	double maxBE = 0.0;
	double maxVE = 0.0;
	double maxComp = 0.0;
	uint32 certDropped = 0U;
	uint32 certBadRow = SX_ABSENT_INDEX;
	uint32 nfRow = SX_ABSENT_INDEX;
	if( !EvaluateCanonicalResiduals(
		in.A, in.b, lo, hi, x, n, in.stride, in.speedTol,
		w, maxBE, maxVE, maxComp, certDropped, certBadRow, nfRow ) )
	{
		RecordMinBadRow( badRow, nfRow );
		return finishNonFinite();
	}

	if( certDropped > 0U )
	{
		rowsDropped = certDropped;
		ctrl.flags |= SX_SOLVE_FLAG_DROPPED;
		RecordMinBadRow( badRow, certBadRow );

		ClearVectorD( out.x, n );
		ClearVectorD( out.w, n );
		out.nActive = 0U;
		out.factorStride = 0U;
		out.factorKind = SX_FACTOR_ABSENT;
		out.outcome.path = SX_PATH_FULL;
		out.outcome.status = SX_SOLVE_DROPPED;
		out.outcome.iterations = SaturateU32( totalIterations );
		out.outcome.rowsDropped = rowsDropped;
		out.outcome.flags = ctrl.flags & SX_LCP_PUBLIC_FLAG_MASK;
		out.outcome.badRow = badRow;
		out.outcome.maxBoundError = maxBE;
		out.outcome.maxVelocityError = maxVE;
		out.outcome.maxComplementarity = maxComp;
		out.outcome.maxGapError = 0.0;
		out.outcome.maxDiagonalSpeed = 0.0;
		return SX_NUMERICAL_FAILURE;
	}

	// Gather strictly interior (and all unbounded) rows in ascending canonical ID order into workspace first
	// so a final Cholesky failure never dirties out.activeIDs.
	uint32 nActive = 0U;
	for( uint32 i = 0U; i < n; ++i )
	{
		const bool strictlyAboveLo = IsNegInfD( lo[i] ) || ( x[i] > lo[i] );
		const bool strictlyBelowHi = IsPosInfD( hi[i] ) || ( x[i] < hi[i] );
		if( strictlyAboveLo && strictlyBelowHi )
		{
			rowState[nActive++] = i;
		}
	}

	// Optional final active Cholesky factorization (fail closed if factorization fails).
	uint32 finalFactorStride = 0U;
	uint32 finalFactorKind = SX_FACTOR_ABSENT;
	if( in.gatherFinalCholesky && ( nActive > 0U ) )
	{
		const uint32 fStride = SX_LCP_PaddedStride( nActive );
		uint32 failID = SX_ABSENT_INDEX;
		bool nonFin = false;
		const sxStatus_t cSt = FactorCholeskyImpl(
			in.A, n, in.stride, rowState, nActive, ctrl.pivotFloor, out.factor, fStride, failID, nonFin );
		if( cSt != SX_OK )
		{
			ctrl.flags |= SX_SOLVE_FLAG_FACTOR_FAILURE;
			RecordMinBadRow( badRow, failID );
			if( nonFin )
			{
				return finishNonFinite();
			}
			ClearVectorD( out.x, n );
			ClearVectorD( out.w, n );
			out.nActive = 0U;
			out.factorStride = 0U;
			out.factorKind = SX_FACTOR_ABSENT;
			out.outcome.path = SX_PATH_FULL;
			out.outcome.status = SX_SOLVE_FACTOR_FAILURE;
			out.outcome.iterations = SaturateU32( totalIterations );
			out.outcome.rowsDropped = 0U;
			out.outcome.flags = ctrl.flags & SX_LCP_PUBLIC_FLAG_MASK;
			out.outcome.badRow = badRow;
			out.outcome.maxBoundError = maxBE;
			out.outcome.maxVelocityError = maxVE;
			out.outcome.maxComplementarity = maxComp;
			out.outcome.maxGapError = 0.0;
			out.outcome.maxDiagonalSpeed = 0.0;
			return SX_NUMERICAL_FAILURE;
		}
		finalFactorStride = fStride;
		finalFactorKind = SX_FACTOR_CHOLESKY;
	}

	// Publish certified solution and active metadata.
	if( out.activeIDs != NULL )
	{
		for( uint32 k = 0U; k < nActive; ++k )
		{
			out.activeIDs[k] = rowState[k];
		}
	}
	for( uint32 i = 0U; i < n; ++i )
	{
		out.x[i] = CanonicalZeroD( x[i] );
	}
	if( out.w != NULL )
	{
		for( uint32 i = 0U; i < n; ++i )
		{
			out.w[i] = CanonicalZeroD( w[i] );
		}
	}

	out.nActive = nActive;
	out.factorStride = finalFactorStride;
	out.factorKind = finalFactorKind;
	out.outcome.path = SX_PATH_FULL;
	out.outcome.status = SX_SOLVE_OK;
	out.outcome.iterations = SaturateU32( totalIterations );
	out.outcome.rowsDropped = 0U;
	out.outcome.flags = ctrl.flags & SX_LCP_PUBLIC_FLAG_MASK;
	out.outcome.badRow = badRow;
	out.outcome.maxBoundError = maxBE;
	out.outcome.maxVelocityError = maxVE;
	out.outcome.maxComplementarity = maxComp;
	out.outcome.maxGapError = 0.0;
	out.outcome.maxDiagonalSpeed = 0.0;

	return SX_OK;
}
