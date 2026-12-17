/*
===========================================================================

SinkX Deterministic Physics Engine
Deterministic math, FP scope, arena, sort, and serialization kernels (M1-0).

===========================================================================
*/

#include "SinkX_det.h"
#include "SinkX.h"

#include <float.h>
#include <string.h>
#include <xmmintrin.h>

#ifdef _MSC_VER
	#include <intrin.h>
	#define SX_COMPILER_BARRIER() _ReadWriteBarrier()
#else
	#define SX_COMPILER_BARRIER() __asm__ __volatile__( "" ::: "memory" )
#endif

namespace
{
inline uint32 FloatToBits( const float f )
{
	uint32 bits = 0U;
	memcpy( &bits, &f, sizeof( bits ) );
	return bits;
}

inline float BitsToFloat( const uint32 bits )
{
	float f = 0.0f;
	memcpy( &f, &bits, sizeof( f ) );
	return f;
}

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

inline bool IsFiniteF32( const float f )
{
	return ( FloatToBits( f ) & 0x7F800000U ) != 0x7F800000U;
}

inline bool IsFiniteF64( const double d )
{
	return ( DoubleToBits( d ) & 0x7FF0000000000000ULL ) != 0x7FF0000000000000ULL;
}

// DAZ flushes binary32 subnormals to signed zero while preserving signed zero.
inline float ApplyDazF32( const float x )
{
	const uint32 bits = FloatToBits( x );
	const uint32 exp = bits & 0x7F800000U;
	if( exp == 0U )
	{
		return BitsToFloat( bits & 0x80000000U );
	}
	return x;
}

inline uint32 GetBit288( const uint32 words[9], const int bit )
{
	if( ( bit < 0 ) || ( bit >= 288 ) )
	{
		return 0U;
	}
	return ( words[bit >> 5] >> ( bit & 31 ) ) & 1U;
}

inline bool AnyLowBitsNonzero288( const uint32 words[9], const int numBits )
{
	if( numBits <= 0 )
	{
		return false;
	}
	const int fullWords = numBits >> 5;
	for( int i = 0; i < fullWords && i < 9; ++i )
	{
		if( words[i] != 0U )
		{
			return true;
		}
	}
	const int remBits = numBits & 31;
	if( ( remBits > 0 ) && ( fullWords < 9 ) )
	{
		const uint32 mask = ( 1U << remBits ) - 1U;
		if( ( words[fullWords] & mask ) != 0U )
		{
			return true;
		}
	}
	return false;
}

// Evaluate binary64 atan kernel on finite positive y <= x (or reflected), M1-0 §4.
double ATanKernelD( double t )
{
	static constexpr double ATAN_THRESH = 0x1.a827999fcef32p-2;
	static constexpr double ATAN_COEFFS[11] =
	{
		 0x1.0000000000000p+0,
		-0x1.5555555555555p-2,
		 0x1.999999999999ap-3,
		-0x1.2492492492492p-3,
		 0x1.c71c71c71c71cp-4,
		-0x1.745d1745d1746p-4,
		 0x1.3b13b13b13b14p-4,
		-0x1.1111111111111p-4,
		 0x1.e1e1e1e1e1e1ep-5,
		-0x1.af286bca1af28p-5,
		 0x1.8618618618618p-5
	};

	double base = 0.0;
	double z = t;
	if( t > ATAN_THRESH )
	{
		base = SX_QUARTER_PI_D;
		z = ( t - 1.0 ) / ( t + 1.0 );
	}

	const double z2 = z * z;
	double poly = ATAN_COEFFS[10];
	for( int k = 9; k >= 0; --k )
	{
		poly = poly * z2 + ATAN_COEFFS[k];
	}
	return base + z * poly;
}

double ATan2PosFirstQuadD( const double absY, const double absX )
{
	const bool swapped = absY > absX;
	const double num = swapped ? absX : absY;
	const double den = swapped ? absY : absX;
	const double t = num / den;
	const double kernel = ATanKernelD( t );
	return swapped ? ( SX_HALF_PI_D - kernel ) : kernel;
}
} // namespace

// ============================================================================
// FP scope guard
// ============================================================================

sxFpScope_t::sxFpScope_t() noexcept
{
	SX_COMPILER_BARRIER();
	savedMxcsr = _mm_getcsr();
	_mm_setcsr( SX_MXCSR_PHYSICS );
	SX_COMPILER_BARRIER();
}

sxFpScope_t::~sxFpScope_t() noexcept
{
	SX_COMPILER_BARRIER();
	_mm_setcsr( savedMxcsr );
	SX_COMPILER_BARRIER();
}

uint32 SX_GetMxcsr()
{
	SX_COMPILER_BARRIER();
	const uint32 w = _mm_getcsr();
	SX_COMPILER_BARRIER();
	return w;
}

// ============================================================================
// Roots & Normalization (M1-0 §4)
// ============================================================================

float SX_SqrtF( float x )
{
	const float dx = ApplyDazF32( x );
	const uint32 bits = FloatToBits( dx );
	const uint32 sign = bits & 0x80000000U;
	const uint32 mag = bits & 0x7FFFFFFFU;

	if( mag == 0U )
	{
		return dx;
	}
	if( ( bits & 0x7F800000U ) == 0x7F800000U )
	{
		// +inf -> +inf; -inf or any NaN -> canonical quiet NaN.
		if( bits == 0x7F800000U )
		{
			return dx;
		}
		return BitsToFloat( SX_QNAN_F32_BITS );
	}
	if( sign != 0U )
	{
		return BitsToFloat( SX_QNAN_F32_BITS );
	}

	const __m128 v = _mm_set_ss( dx );
	const __m128 r = _mm_sqrt_ss( v );
	return _mm_cvtss_f32( r );
}

float SX_InvSqrtF( float x )
{
	const float r = SX_SqrtF( x );
	const uint32 rbits = FloatToBits( r );
	const uint32 rmag = rbits & 0x7FFFFFFFU;

	if( ( rbits & 0x7F800000U ) == 0x7F800000U )
	{
		if( rbits == 0x7F800000U )
		{
			return 0.0f;
		}
		return BitsToFloat( SX_QNAN_F32_BITS );
	}
	if( rmag == 0U )
	{
		return BitsToFloat( ( rbits & 0x80000000U ) | 0x7F800000U );
	}

	const __m128 one = _mm_set_ss( 1.0f );
	const __m128 vr = _mm_set_ss( r );
	return _mm_cvtss_f32( _mm_div_ss( one, vr ) );
}

double SX_SqrtD( double x )
{
	const uint64 bits = DoubleToBits( x );
	const uint64 exp = bits & 0x7FF0000000000000ULL;
	const uint64 sign = bits & 0x8000000000000000ULL;

	if( exp == 0ULL )
	{
		// Preserve signed zero; treat subnormals consistently if DAZ active.
		return BitsToDouble( sign );
	}
	if( exp == 0x7FF0000000000000ULL )
	{
		if( bits == 0x7FF0000000000000ULL )
		{
			return x;
		}
		return BitsToDouble( SX_QNAN_F64_BITS );
	}
	if( sign != 0ULL )
	{
		return BitsToDouble( SX_QNAN_F64_BITS );
	}

	const __m128d v = _mm_set_sd( x );
	const __m128d r = _mm_sqrt_sd( v, v );
	return _mm_cvtsd_f64( r );
}

float SX_RoundUpF32( const double v )
{
	const uint64 bits = DoubleToBits( v );
	const uint64 exp = bits & 0x7FF0000000000000ULL;
	if( exp == 0x7FF0000000000000ULL )
	{
		if( bits == 0x7FF0000000000000ULL )
		{
			return BitsToFloat( 0x7F800000U );
		}
		if( bits == 0xFFF0000000000000ULL )
		{
			return BitsToFloat( 0xFF800000U );
		}
		return BitsToFloat( SX_QNAN_F32_BITS );
	}
	if( v == 0.0 )
	{
		return 0.0f;
	}
	if( v > (double)FLT_MAX )
	{
		return BitsToFloat( 0x7F800000U );
	}
	if( v < -(double)FLT_MAX )
	{
		return -FLT_MAX;
	}
	if( ( v > 0.0 ) && ( v < (double)FLT_MIN ) )
	{
		return FLT_MIN;
	}
	if( ( v < 0.0 ) && ( v > -(double)FLT_MIN ) )
	{
		return 0.0f;
	}

	const float f = (float)v;
	if( (double)f >= v )
	{
		return f;
	}
	uint32 fbits = FloatToBits( f );
	fbits = ( f > 0.0f ) ? ( fbits + 1U ) : ( fbits - 1U );
	return BitsToFloat( fbits );
}

float SX_RoundDownF32( const double v )
{
	const uint64 bits = DoubleToBits( v );
	const uint64 exp = bits & 0x7FF0000000000000ULL;
	if( exp == 0x7FF0000000000000ULL )
	{
		if( bits == 0x7FF0000000000000ULL )
		{
			return BitsToFloat( 0x7F800000U );
		}
		if( bits == 0xFFF0000000000000ULL )
		{
			return BitsToFloat( 0xFF800000U );
		}
		return BitsToFloat( SX_QNAN_F32_BITS );
	}
	if( v == 0.0 )
	{
		return 0.0f;
	}
	if( v > (double)FLT_MAX )
	{
		return FLT_MAX;
	}
	if( v < -(double)FLT_MAX )
	{
		return BitsToFloat( 0xFF800000U );
	}
	if( ( v > 0.0 ) && ( v < (double)FLT_MIN ) )
	{
		return 0.0f;
	}
	if( ( v < 0.0 ) && ( v > -(double)FLT_MIN ) )
	{
		return -FLT_MIN;
	}

	const float f = (float)v;
	if( (double)f <= v )
	{
		return f;
	}
	uint32 fbits = FloatToBits( f );
	fbits = ( f < 0.0f ) ? ( fbits + 1U ) : ( fbits - 1U );
	return BitsToFloat( fbits );
}

bool SX_NormalizeVec3( const idVec3& in, idVec3& out )
{
	if( !IsFiniteF32( in.x ) || !IsFiniteF32( in.y ) || !IsFiniteF32( in.z ) )
	{
		out.Set( 0.0f, 0.0f, 0.0f );
		return false;
	}

	const float x = ApplyDazF32( in.x );
	const float y = ApplyDazF32( in.y );
	const float z = ApplyDazF32( in.z );

	const float ax = BitsToFloat( FloatToBits( x ) & 0x7FFFFFFFU );
	const float ay = BitsToFloat( FloatToBits( y ) & 0x7FFFFFFFU );
	const float az = BitsToFloat( FloatToBits( z ) & 0x7FFFFFFFU );

	float m = ( ax >= ay ) ? ax : ay;
	m = ( az > m ) ? az : m;
	if( m == 0.0f )
	{
		out.Set( 0.0f, 0.0f, 0.0f );
		return false;
	}

	const float sx = x / m;
	const float sy = y / m;
	const float sz = z / m;

	const float sum = ( ( sx * sx ) + ( sy * sy ) ) + ( sz * sz );
	const float inv = SX_InvSqrtF( sum );
	if( !IsFiniteF32( inv ) )
	{
		out.Set( 0.0f, 0.0f, 0.0f );
		return false;
	}

	out.Set( sx * inv, sy * inv, sz * inv );
	return true;
}

bool SX_NormalizeVec3( idVec3& v )
{
	return SX_NormalizeVec3( v, v );
}

bool SX_NormalizeQuat( const idQuat& in, idQuat& out )
{
	if( !IsFiniteF32( in.x ) || !IsFiniteF32( in.y ) || !IsFiniteF32( in.z ) || !IsFiniteF32( in.w ) )
	{
		out.Set( 0.0f, 0.0f, 0.0f, 1.0f );
		return false;
	}

	const float x = ApplyDazF32( in.x );
	const float y = ApplyDazF32( in.y );
	const float z = ApplyDazF32( in.z );
	const float w = ApplyDazF32( in.w );

	const float ax = BitsToFloat( FloatToBits( x ) & 0x7FFFFFFFU );
	const float ay = BitsToFloat( FloatToBits( y ) & 0x7FFFFFFFU );
	const float az = BitsToFloat( FloatToBits( z ) & 0x7FFFFFFFU );
	const float aw = BitsToFloat( FloatToBits( w ) & 0x7FFFFFFFU );

	float m = ( ax >= ay ) ? ax : ay;
	m = ( az > m ) ? az : m;
	m = ( aw > m ) ? aw : m;
	if( m == 0.0f )
	{
		out.Set( 0.0f, 0.0f, 0.0f, 1.0f );
		return false;
	}

	const float sx = x / m;
	const float sy = y / m;
	const float sz = z / m;
	const float sw = w / m;

	const float sum = ( ( ( sx * sx ) + ( sy * sy ) ) + ( sz * sz ) ) + ( sw * sw );
	const float inv = SX_InvSqrtF( sum );
	if( !IsFiniteF32( inv ) )
	{
		out.Set( 0.0f, 0.0f, 0.0f, 1.0f );
		return false;
	}

	out.Set( sx * inv, sy * inv, sz * inv, sw * inv );
	return true;
}

bool SX_NormalizeQuat( idQuat& q )
{
	return SX_NormalizeQuat( q, q );
}

void SX_ContactTangentBasis( const idVec3& normal, idVec3& outT1, idVec3& outT2 )
{
	const float ax = BitsToFloat( FloatToBits( normal.x ) & 0x7FFFFFFFU );
	const float ay = BitsToFloat( FloatToBits( normal.y ) & 0x7FFFFFFFU );
	const float az = BitsToFloat( FloatToBits( normal.z ) & 0x7FFFFFFFU );

	idVec3 axis( 0.0f, 0.0f, 0.0f );
	if( ( ax <= ay ) && ( ax <= az ) )
	{
		axis.x = 1.0f;
	}
	else if( ay <= az )
	{
		axis.y = 1.0f;
	}
	else
	{
		axis.z = 1.0f;
	}

	const idVec3 rawT1 = axis.Cross( normal );
	if( !SX_NormalizeVec3( rawT1, outT1 ) )
	{
		outT1.Set( 1.0f, 0.0f, 0.0f );
		outT2.Set( 0.0f, 1.0f, 0.0f );
		return;
	}
	outT2 = normal.Cross( outT1 );
}

// ============================================================================
// Deterministic Trigonometry (M1-0 §4)
// ============================================================================

void SX_SinCos( float angle, float& outSin, float& outCos )
{
	const float dx = ApplyDazF32( angle );
	const uint32 bits = FloatToBits( dx );
	const uint32 sign = bits & 0x80000000U;
	const uint32 absBits = bits & 0x7FFFFFFFU;

	if( ( absBits & 0x7F800000U ) == 0x7F800000U )
	{
		const float nanVal = BitsToFloat( SX_QNAN_F32_BITS );
		outSin = nanVal;
		outCos = nanVal;
		return;
	}
	if( absBits == 0U )
	{
		outSin = BitsToFloat( sign );
		outCos = 1.0f;
		return;
	}

	// K = floor((2/pi) * 2^256) in 8 little-endian 32-bit limbs (M1-0 §4).
	static constexpr uint32 K_LIMBS[8] =
	{
		0xdebbc561U, 0xfe5163abU, 0x3c439041U, 0xdb629599U,
		0xf534ddc0U, 0xfc2757d1U, 0x4e441529U, 0xa2f9836eU
	};

	const uint32 mant = ( absBits & 0x007FFFFFU ) | 0x00800000U;
	const int unbiasedExp = (int)( absBits >> 23 ) - 127;
	const int e = unbiasedExp - 23;
	const int b = 256 - e; // a * (2/pi) == (mant * K) / 2^b

	uint32 p[9] = {};
	uint64 carry = 0ULL;
	for( int i = 0; i < 8; ++i )
	{
		const uint64 prod = (uint64)mant * (uint64)K_LIMBS[i] + carry;
		p[i] = (uint32)( prod & 0xFFFFFFFFULL );
		carry = prod >> 32;
	}
	p[8] = (uint32)carry;

	uint32 qMod4 = 0U;
	bool negR = false;
	uint32 rem[9] = {};

	if( b >= 288 )
	{
		qMod4 = 0U;
		negR = false;
		for( int i = 0; i < 9; ++i )
		{
			rem[i] = p[i];
		}
	}
	else
	{
		const uint32 q0 = GetBit288( p, b ) | ( GetBit288( p, b + 1 ) << 1 );
		const uint32 halfBit = GetBit288( p, b - 1 );
		const bool sticky = AnyLowBitsNonzero288( p, b - 1 );
		const bool roundUp = ( halfBit != 0U ) && ( sticky || ( ( q0 & 1U ) != 0U ) );

		const int topRemWord = ( b - 1 ) >> 5;
		const int topBits = b & 31;
		const uint32 topMask = ( topBits == 0 ) ? 0xFFFFFFFFU : ( ( 1U << topBits ) - 1U );

		for( int i = 0; i <= topRemWord && i < 9; ++i )
		{
			rem[i] = p[i];
		}
		if( topRemWord < 9 )
		{
			rem[topRemWord] &= topMask;
		}

		if( roundUp )
		{
			qMod4 = ( q0 + 1U ) & 3U;
			negR = true;
			// Magnitude is 2^b - (p mod 2^b)
			uint64 borrowCarry = 1ULL;
			for( int i = 0; i <= topRemWord && i < 9; ++i )
			{
				const uint32 inv = ~rem[i];
				const uint64 sum = (uint64)inv + borrowCarry;
				rem[i] = (uint32)( sum & 0xFFFFFFFFULL );
				borrowCarry = sum >> 32;
			}
			if( topRemWord < 9 )
			{
				rem[topRemWord] &= topMask;
			}
		}
		else
		{
			qMod4 = q0;
			negR = false;
		}
	}

	double r = 0.0;
	int topWord = 8;
	while( ( topWord >= 0 ) && ( rem[topWord] == 0U ) )
	{
		--topWord;
	}
	if( topWord >= 0 )
	{
		uint32 w = rem[topWord];
		int bitInWord = 31;
		while( ( bitInWord > 0 ) && ( ( ( w >> bitInWord ) & 1U ) == 0U ) )
		{
			--bitInWord;
		}
		const int msb = ( topWord << 5 ) + bitInWord;

		uint64 sig = 0ULL;
		for( int k = 0; k < 53; ++k )
		{
			sig = ( sig << 1 ) | (uint64)GetBit288( rem, msb - k );
		}
		const uint32 roundBit = GetBit288( rem, msb - 53 );
		const bool remSticky = AnyLowBitsNonzero288( rem, msb - 53 );
		int expUnbiased = msb - b;

		if( ( roundBit != 0U ) && ( remSticky || ( ( sig & 1ULL ) != 0ULL ) ) )
		{
			sig += 1ULL;
			if( sig == ( 1ULL << 53 ) )
			{
				sig >>= 1;
				expUnbiased += 1;
			}
		}

		const uint64 dbits = ( (uint64)( expUnbiased + 1023 ) << 52 ) | ( sig & 0x000FFFFFFFFFFFFFULL );
		const double magFrac = BitsToDouble( dbits );
		const double signedFrac = negR ? -magFrac : magFrac;
		r = signedFrac * SX_HALF_PI_D;
	}

	static constexpr double SIN_COEFFS[7] =
	{
		 0x1.0000000000000p+0,
		-0x1.5555555555555p-3,
		 0x1.1111111111111p-7,
		-0x1.a01a01a01a01ap-13,
		 0x1.71de3a556c734p-19,
		-0x1.ae64567f544e4p-26,
		 0x1.6124613a86d09p-33
	};
	static constexpr double COS_COEFFS[8] =
	{
		 0x1.0000000000000p+0,
		-0x1.0000000000000p-1,
		 0x1.5555555555555p-5,
		-0x1.6c16c16c16c17p-10,
		 0x1.a01a01a01a01ap-16,
		-0x1.27e4fb7789f5cp-22,
		 0x1.1eed8eff8d898p-29,
		-0x1.93974a8c07c9dp-37
	};

	const double r2 = r * r;
	double polyS = SIN_COEFFS[6];
	for( int k = 5; k >= 0; --k )
	{
		polyS = polyS * r2 + SIN_COEFFS[k];
	}
	const double sVal = r * polyS;

	double cVal = COS_COEFFS[7];
	for( int k = 6; k >= 0; --k )
	{
		cVal = cVal * r2 + COS_COEFFS[k];
	}

	double quadSin = 0.0;
	double quadCos = 0.0;
	switch( qMod4 )
	{
	case 0U:
		quadSin = sVal;
		quadCos = cVal;
		break;
	case 1U:
		quadSin = cVal;
		quadCos = -sVal;
		break;
	case 2U:
		quadSin = -sVal;
		quadCos = -cVal;
		break;
	default:
		quadSin = -cVal;
		quadCos = sVal;
		break;
	}

	if( sign != 0U )
	{
		quadSin = -quadSin;
	}

	outSin = (float)quadSin;
	outCos = (float)quadCos;
}

float SX_Sin( float angle )
{
	float s = 0.0f;
	float c = 0.0f;
	SX_SinCos( angle, s, c );
	return s;
}

float SX_Cos( float angle )
{
	float s = 0.0f;
	float c = 0.0f;
	SX_SinCos( angle, s, c );
	return c;
}

float SX_ATan2( float y, float x )
{
	const float dy = ApplyDazF32( y );
	const float dx = ApplyDazF32( x );
	const uint32 yBits = FloatToBits( dy );
	const uint32 xBits = FloatToBits( dx );
	const uint32 ySign = yBits & 0x80000000U;
	const uint32 xSign = xBits & 0x80000000U;
	const uint32 yMag = yBits & 0x7FFFFFFFU;
	const uint32 xMag = xBits & 0x7FFFFFFFU;

	const bool yNaN = ( yMag > 0x7F800000U );
	const bool xNaN = ( xMag > 0x7F800000U );
	if( yNaN || xNaN )
	{
		return BitsToFloat( SX_QNAN_F32_BITS );
	}

	const bool yZero = ( yMag == 0U );
	const bool xZero = ( xMag == 0U );
	const bool yInf = ( yMag == 0x7F800000U );
	const bool xInf = ( xMag == 0x7F800000U );

	if( yZero )
	{
		if( xSign != 0U )
		{
			return BitsToFloat( FloatToBits( (float)SX_PI_D ) | ySign );
		}
		return BitsToFloat( ySign );
	}
	if( xZero )
	{
		return BitsToFloat( FloatToBits( (float)SX_HALF_PI_D ) | ySign );
	}

	if( yInf && xInf )
	{
		const double ang = ( xSign != 0U ) ? ( 3.0 * SX_QUARTER_PI_D ) : SX_QUARTER_PI_D;
		return (float)( ( ySign != 0U ) ? -ang : ang );
	}
	if( yInf )
	{
		return (float)( ( ySign != 0U ) ? -SX_HALF_PI_D : SX_HALF_PI_D );
	}
	if( xInf )
	{
		const double ang = ( xSign != 0U ) ? SX_PI_D : 0.0;
		return (float)( ( ySign != 0U ) ? -ang : ang );
	}

	const double absY = (double)BitsToFloat( yMag );
	const double absX = (double)BitsToFloat( xMag );
	double res = ATan2PosFirstQuadD( absY, absX );
	if( xSign != 0U )
	{
		res = SX_PI_D - res;
	}
	if( ySign != 0U )
	{
		res = -res;
	}
	return (float)res;
}

float SX_ACos( float x )
{
	const float dx = ApplyDazF32( x );
	const uint32 bits = FloatToBits( dx );
	const uint32 mag = bits & 0x7FFFFFFFU;

	if( mag > 0x7F800000U )
	{
		return BitsToFloat( SX_QNAN_F32_BITS );
	}
	if( dx >= 1.0f )
	{
		return 0.0f;
	}
	if( dx <= -1.0f )
	{
		return (float)SX_PI_D;
	}
	if( mag == 0U )
	{
		return (float)SX_HALF_PI_D;
	}

	const double xd = (double)dx;
	const double root = SX_SqrtD( ( 1.0 - xd ) * ( 1.0 + xd ) );
	const double absX = ( xd < 0.0 ) ? -xd : xd;
	double res = ATan2PosFirstQuadD( root, absX );
	if( xd < 0.0 )
	{
		res = SX_PI_D - res;
	}
	return (float)res;
}

// ============================================================================
// Frame Arena & 8-Pass Radix Sort (M1-0 §4)
// ============================================================================

void SX_ArenaInit( sxArena_t& arena, void* buffer, uint32 capacityBytes )
{
	arena.base = static_cast<byte*>( buffer );
	arena.capacity = capacityBytes;
	arena.used = 0U;
	arena.peak = 0U;
	arena.failed = 0U;
}

void SX_ArenaReset( sxArena_t& arena )
{
	arena.used = 0U;
	arena.peak = 0U;
	arena.failed = 0U;
}

uint32 SX_ArenaMark( const sxArena_t& arena )
{
	return arena.used;
}

void SX_ArenaRewind( sxArena_t& arena, uint32 mark )
{
	if( mark <= arena.used )
	{
		arena.used = mark;
	}
}

sxSpan_t SX_ArenaAllocSpan( sxArena_t& arena, uint32 bytes, uint32 alignment )
{
	const sxSpan_t empty = { 0U, 0U };
	if( bytes == 0U )
	{
		return empty;
	}

	const bool validAlign =
		( alignment == 1U ) ||
		( alignment == 2U ) ||
		( alignment == 4U ) ||
		( alignment == 8U ) ||
		( alignment == 16U );

	if( !validAlign || ( arena.base == NULL ) )
	{
		arena.failed = 1U;
		return empty;
	}

	const uint64 mask = (uint64)alignment - 1ULL;
	const uint64 start = ( (uint64)arena.used + mask ) & ~mask;
	const uint64 end = start + (uint64)bytes;
	if( ( end < start ) || ( end > (uint64)arena.capacity ) )
	{
		arena.failed = 1U;
		return empty;
	}

	arena.used = (uint32)end;
	if( arena.used > arena.peak )
	{
		arena.peak = arena.used;
	}

	const sxSpan_t span = { (uint32)start, bytes };
	return span;
}

void* SX_ArenaAlloc( sxArena_t& arena, uint32 bytes, uint32 alignment )
{
	const sxSpan_t span = SX_ArenaAllocSpan( arena, bytes, alignment );
	if( span.count == 0U )
	{
		return NULL;
	}
	return arena.base + span.first;
}

sxStatus_t SX_RadixSort( sxSortItem_t* items, sxSortItem_t* scratch, uint32 count )
{
	if( count == 0U )
	{
		return SX_OK;
	}
	if( items == NULL )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( count == 1U )
	{
		return SX_OK;
	}
	if( ( scratch == NULL ) || ( scratch == items ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	uint32 hist[8][256] = {};
	for( uint32 i = 0U; i < count; ++i )
	{
		const uint64 k = items[i].key;
		for( uint32 pass = 0U; pass < 8U; ++pass )
		{
			++hist[pass][(uint32)( ( k >> ( pass * 8U ) ) & 0xFFULL )];
		}
	}

	sxSortItem_t* src = items;
	sxSortItem_t* dst = scratch;

	for( uint32 pass = 0U; pass < 8U; ++pass )
	{
		const uint32 shift = pass * 8U;
		const uint32 firstDigit = (uint32)( ( src[0].key >> shift ) & 0xFFULL );
		if( hist[pass][firstDigit] == count )
		{
			continue;
		}

		uint32 offsets[256];
		uint32 offset = 0U;
		for( uint32 b = 0U; b < 256U; ++b )
		{
			const uint32 c = hist[pass][b];
			offsets[b] = offset;
			offset += c;
		}

		for( uint32 i = 0U; i < count; ++i )
		{
			const uint32 digit = (uint32)( ( src[i].key >> shift ) & 0xFFULL );
			dst[offsets[digit]++] = src[i];
		}

		sxSortItem_t* tmp = src;
		src = dst;
		dst = tmp;
	}

	if( src != items )
	{
		memcpy( items, src, (size_t)count * sizeof( sxSortItem_t ) );
	}

	return SX_OK;
}

// ============================================================================
// Feature Keys, Settings Defaults/Validation, Canonical Streams & Hash
// ============================================================================

uint64 SX_PackFeature(
	uint32 pieceA,
	uint32 pieceB,
	uint32 canonicalRefSide,
	uint32 faceA,
	uint32 faceB,
	uint32 kind,
	uint32 idA,
	uint32 idB )
{
	uint64 key = 0ULL;
	key |= ( (uint64)( pieceA & 0x3FU ) ) << 58;
	key |= ( (uint64)( pieceB & 0x3FU ) ) << 52;
	key |= ( (uint64)( canonicalRefSide & 0x1U ) ) << 51;
	key |= ( (uint64)( faceA & 0x7FU ) ) << 44;
	key |= ( (uint64)( faceB & 0x7FU ) ) << 37;
	key |= ( (uint64)( kind & 0x7U ) ) << 34;
	key |= ( (uint64)( idA & 0xFFU ) ) << 26;
	key |= ( (uint64)( idB & 0xFFU ) ) << 18;
	return key;
}

sxSettings_t SX_DefaultSettings()
{
	sxFpScope_t fp;
	sxSettings_t s;
	memset( &s, 0, sizeof( s ) );

	s.dt = 1.0f / 60.0f;
	s.gravity.Set( 0.0f, 0.0f, -1066.0f );

	s.restGap = 0.125f;
	s.contactBand = 2.0f * s.restGap;
	s.contactDrop = 4.0f * s.restGap;
	s.recoverySpeed = 64.0f;
	s.fastFraction = 0.75f;

	s.restSpeed = 16.0f;
	s.restSpin = 0.5f;
	s.balanceDwell = 0.1f;
	s.brakeTau = 0.185f;
	s.brakeTime = 0.4f;
	s.calmTime = 4.0f;
	s.calmEnvelope = 1.0f;

	s.dampLinearSupported = 1.0f;
	s.dampAngularSupported = 0.25f;
	s.rollingLength = 0.125f;

	s.noBounceMass = 100.0f;
	s.lightMass = 5.0f;
	s.maxRestitution = 0.05f;
	s.restitutionSpeed = 65.0f;
	s.lightStopSpeed = 299.5f;
	s.lightSlope = (float)SX_QUARTER_PI_D;
	s.lightRestitution = 0.4f;

	s.frictionStatic = 0.8f;
	s.frictionKinetic = 0.6f;
	s.inertiaFloor = 0.05f;

	s.actorPushForce = 60000.0f;
	s.actorFullMass = 20.0f;
	s.actorZeroMass = 970.0f;
	s.carryTau = 0.06f;
	s.carryRefMass = 5.0f;
	s.blastUp = 0.45f;
	s.hitDeltaV = 600.0f;
	s.hitDeltaSpin = 20.0f;

	s.onePointSpinRadius = 0.125f;
	s.lcpDiagonal = BitsToFloat( 0x30800000U ); // 2^-30
	s.anchorSpeedTol = 1e-4f;
	s.coneImpulseTol = 1e-6f;
	s.normalSpeedTol = 1e-5f;
	s.normalImpulseTol = 1e-6f;
	s.balanceAccelTol = 1e-3f;

	s.maxEventsPerBody = 4U;
	s.lightMaxBounces = 1U;
	s.largeSubsteps = 4U;

	s.directRowLimit = 96U;
	s.rowLimitMargin = 8U;
	s.frictionRepeatCap = 8U;
	s.lcpPivotsPerRow = 32U;

	s.solverMode = SX_SOLVER_AUTOMATIC;
	s.lawFlags = SX_LAW_SUPPORTED_DAMPING | SX_LAW_REST;

	s.bodyCap = 2048U;
	s.pairCap = 32768U;
	s.pointCap = 131072U;
	s.rowsPerIslandCap = 131072U;
	s.arenaBytes = 67108864U;
	s.denseDiagnosticCap = 200U;
	s.hullCap = 4096U;
	s.shapeCap = 2048U;
	s.requestCap = 8192U;
	s.eventCap = 65536U;
	s.materialCap = 256U;
	s.overrideCap = 1024U;
	s.worldPieceCap = 4096U;

	return s;
}

bool SX_ValidateSettings( const sxSettings_t& s )
{
	sxFpScope_t fp;

	const float floats[44] =
	{
		s.dt, s.gravity.x, s.gravity.y, s.gravity.z,
		s.restGap, s.contactBand, s.contactDrop, s.recoverySpeed, s.fastFraction,
		s.restSpeed, s.restSpin, s.balanceDwell, s.brakeTau, s.brakeTime, s.calmTime, s.calmEnvelope,
		s.dampLinearSupported, s.dampAngularSupported, s.rollingLength,
		s.noBounceMass, s.lightMass, s.maxRestitution, s.restitutionSpeed, s.lightStopSpeed, s.lightSlope, s.lightRestitution,
		s.frictionStatic, s.frictionKinetic, s.inertiaFloor,
		s.actorPushForce, s.actorFullMass, s.actorZeroMass, s.carryTau, s.carryRefMass, s.blastUp, s.hitDeltaV, s.hitDeltaSpin,
		s.onePointSpinRadius, s.lcpDiagonal, s.anchorSpeedTol, s.coneImpulseTol, s.normalSpeedTol, s.normalImpulseTol, s.balanceAccelTol
	};

	for( int i = 0; i < 44; ++i )
	{
		if( !IsFiniteF32( floats[i] ) )
		{
			return false;
		}
	}

	if( ( s.dt <= 0.0f ) || ( s.restGap <= 0.0f ) )
	{
		return false;
	}
	if( ( s.contactBand != 2.0f * s.restGap ) || ( s.contactDrop != 4.0f * s.restGap ) )
	{
		return false;
	}
	if( ( s.balanceDwell <= 0.0f ) || ( s.brakeTau <= 0.0f ) || ( s.brakeTime <= 0.0f ) || ( s.calmTime <= 0.0f ) )
	{
		return false;
	}
	if( ( s.dampLinearSupported <= 0.0f ) || ( s.dampAngularSupported <= 0.0f ) || ( s.carryTau <= 0.0f ) )
	{
		return false;
	}
	if( ( s.carryRefMass <= 0.0f ) || ( s.lcpDiagonal <= 0.0f ) )
	{
		return false;
	}
	if( !( ( 0.0f < s.lightMass ) && ( s.lightMass < s.noBounceMass ) ) )
	{
		return false;
	}
	if( !( ( 0.0f < s.actorFullMass ) && ( s.actorFullMass < s.actorZeroMass ) ) )
	{
		return false;
	}
	if( ( s.frictionKinetic < 0.0f ) || ( s.frictionStatic < s.frictionKinetic ) )
	{
		return false;
	}
	if( ( s.fastFraction < 0.0f ) || ( s.fastFraction > 1.0f ) ||
		( s.maxRestitution < 0.0f ) || ( s.maxRestitution > 1.0f ) ||
		( s.lightRestitution < 0.0f ) || ( s.lightRestitution > 1.0f ) ||
		( s.inertiaFloor < 0.0f ) || ( s.inertiaFloor > 1.0f ) ||
		( s.blastUp < 0.0f ) || ( s.blastUp > 1.0f ) )
	{
		return false;
	}
	if( ( s.lightSlope < 0.0f ) || ( s.lightSlope > (float)SX_HALF_PI_D ) )
	{
		return false;
	}
	if( ( s.recoverySpeed < 0.0f ) || ( s.restSpeed < 0.0f ) || ( s.restSpin < 0.0f ) ||
		( s.calmEnvelope < 0.0f ) || ( s.rollingLength < 0.0f ) || ( s.restitutionSpeed < 0.0f ) ||
		( s.lightStopSpeed < 0.0f ) || ( s.actorPushForce < 0.0f ) || ( s.hitDeltaV < 0.0f ) ||
		( s.hitDeltaSpin < 0.0f ) || ( s.onePointSpinRadius < 0.0f ) ||
		( s.anchorSpeedTol < 0.0f ) || ( s.coneImpulseTol < 0.0f ) ||
		( s.normalSpeedTol < 0.0f ) || ( s.normalImpulseTol < 0.0f ) || ( s.balanceAccelTol < 0.0f ) )
	{
		return false;
	}

	if( ( s.solverMode > SX_SOLVER_FORCE_LARGE ) || ( ( s.lawFlags & ~3U ) != 0U ) )
	{
		return false;
	}

	if( ( s.maxEventsPerBody == 0U ) || ( s.lightMaxBounces == 0U ) || ( s.largeSubsteps == 0U ) ||
		( s.directRowLimit == 0U ) || ( s.lcpPivotsPerRow == 0U ) )
	{
		return false;
	}
	if( ( s.bodyCap == 0U ) || ( s.pairCap == 0U ) || ( s.pointCap == 0U ) ||
		( s.rowsPerIslandCap == 0U ) || ( s.arenaBytes == 0U ) || ( s.denseDiagnosticCap == 0U ) ||
		( s.hullCap == 0U ) || ( s.shapeCap == 0U ) || ( s.requestCap == 0U ) ||
		( s.eventCap == 0U ) || ( s.materialCap == 0U ) || ( s.overrideCap == 0U ) ||
		( s.worldPieceCap == 0U ) )
	{
		return false;
	}

	if( ( s.rowLimitMargin >= s.directRowLimit ) ||
		( (uint64)s.directRowLimit + (uint64)s.rowLimitMargin > (uint64)s.denseDiagnosticCap ) ||
		( s.denseDiagnosticCap > s.rowsPerIslandCap ) )
	{
		return false;
	}
	if( ( s.bodyCap > ( 1U << SX_HANDLE_INDEX_BITS ) ) ||
		( (uint64)4ULL * (uint64)s.pairCap > (uint64)s.pointCap ) ||
		( s.materialCap > 65536U ) )
	{
		return false;
	}

	// Verify widened pool/record byte products and dense diagnostic stride do not overflow 64 bits or arena index limits.
	auto mulFits64 = []( const uint64 count, const uint64 elemSize, uint64& out ) -> bool
	{
		if( ( elemSize != 0ULL ) && ( count > ( 0xFFFFFFFFFFFFFFFFULL / elemSize ) ) )
		{
			return false;
		}
		out = count * elemSize;
		return true;
	};
	auto addFits64 = []( const uint64 a, const uint64 b, uint64& out ) -> bool
	{
		if( a > ( 0xFFFFFFFFFFFFFFFFULL - b ) )
		{
			return false;
		}
		out = a + b;
		return true;
	};

	const uint64 denseStride = ( (uint64)s.denseDiagnosticCap + 3ULL ) & ~3ULL;
	uint64 denseElems = 0ULL;
	uint64 denseBytes = 0ULL;
	if( !mulFits64( (uint64)s.denseDiagnosticCap, denseStride, denseElems ) ||
		!mulFits64( denseElems, 8ULL, denseBytes ) ||
		( denseBytes > (uint64)s.arenaBytes ) )
	{
		return false;
	}

	uint64 bodyBytes = 0ULL, pairBytes = 0ULL, pointBytes = 0ULL;
	uint64 hullBytes = 0ULL, shapeBytes = 0ULL, eventBytes = 0ULL;
	uint64 reqBytes = 0ULL, rowBytes = 0ULL;
	if( !mulFits64( (uint64)s.bodyCap, 340ULL, bodyBytes ) ||
		!mulFits64( (uint64)s.pairCap, (uint64)sizeof( sxPair_t ), pairBytes ) ||
		!mulFits64( (uint64)s.pointCap, (uint64)sizeof( sxContactPoint_t ), pointBytes ) ||
		!mulFits64( (uint64)s.hullCap, (uint64)sizeof( sxHull_t ), hullBytes ) ||
		!mulFits64( (uint64)s.shapeCap, (uint64)sizeof( sxShape_t ), shapeBytes ) ||
		!mulFits64( (uint64)s.eventCap, (uint64)sizeof( sxEvent_t ), eventBytes ) ||
		!mulFits64( (uint64)s.requestCap, (uint64)sizeof( sxRequest_t ), reqBytes ) ||
		!mulFits64( (uint64)s.rowsPerIslandCap, (uint64)sizeof( sxRow_t ), rowBytes ) )
	{
		return false;
	}

	uint64 totalCheck = 0ULL;
	if( !addFits64( bodyBytes, pairBytes, totalCheck ) ||
		!addFits64( totalCheck, pointBytes, totalCheck ) ||
		!addFits64( totalCheck, hullBytes, totalCheck ) ||
		!addFits64( totalCheck, shapeBytes, totalCheck ) ||
		!addFits64( totalCheck, eventBytes, totalCheck ) ||
		!addFits64( totalCheck, reqBytes, totalCheck ) ||
		!addFits64( totalCheck, rowBytes, totalCheck ) ||
		!addFits64( totalCheck, (uint64)s.arenaBytes, totalCheck ) )
	{
		return false;
	}

	return true;
}

uint32 SX_CanonicalFloatBits( const float v, bool& ok )
{
	const uint32 bits = FloatToBits( v );
	const uint32 exp = bits & 0x7F800000U;
	if( exp == 0x7F800000U )
	{
		ok = false;
		return 0U;
	}
	ok = true;
	if( exp == 0U )
	{
		return 0U;
	}
	return bits;
}

uint64 SX_CanonicalDoubleBits( const double v, bool& ok )
{
	const uint64 bits = DoubleToBits( v );
	const uint64 exp = bits & 0x7FF0000000000000ULL;
	if( exp == 0x7FF0000000000000ULL )
	{
		ok = false;
		return 0ULL;
	}
	ok = true;
	if( exp == 0ULL )
	{
		return 0ULL;
	}
	return bits;
}

uint64 SX_Fnv1a64( uint64 seed, const void* data, uint64 len )
{
	if( len == 0ULL )
	{
		return seed;
	}
	const byte* p = static_cast<const byte*>( data );
	uint64 h = seed;
	for( uint64 i = 0ULL; i < len; ++i )
	{
		h = ( h ^ (uint64)p[i] ) * SX_FNV1A64_PRIME;
	}
	return h;
}

void SX_WriterInit( sxWriter_t& w, byte* buffer, uint64 capacity )
{
	w.base = buffer;
	w.capacity = capacity;
	w.cursor = 0ULL;
	w.status = SX_OK;
	w.reserved = 0U;
}

void SX_ReaderInit( sxReader_t& r, const byte* buffer, uint64 length )
{
	r.base = buffer;
	r.length = length;
	r.cursor = 0ULL;
	r.status = SX_OK;
	r.reserved = 0U;
}

sxStatus_t SX_WriteBytes( sxWriter_t& w, const void* data, uint64 len )
{
	if( w.status != SX_OK )
	{
		return (sxStatus_t)w.status;
	}
	if( len == 0ULL )
	{
		return SX_OK;
	}
	if( ( data == NULL ) || ( w.base == NULL ) )
	{
		w.status = SX_INVALID_ARGUMENT;
		return SX_INVALID_ARGUMENT;
	}
	if( ( w.cursor > w.capacity ) || ( len > ( w.capacity - w.cursor ) ) )
	{
		w.status = SX_CAPACITY;
		return SX_CAPACITY;
	}
	memcpy( w.base + w.cursor, data, (size_t)len );
	w.cursor += len;
	return SX_OK;
}

sxStatus_t SX_ReadBytes( sxReader_t& r, void* data, uint64 len )
{
	if( r.status != SX_OK )
	{
		return (sxStatus_t)r.status;
	}
	if( len == 0ULL )
	{
		return SX_OK;
	}
	if( ( data == NULL ) || ( r.base == NULL ) )
	{
		r.status = SX_INVALID_ARGUMENT;
		return SX_INVALID_ARGUMENT;
	}
	if( ( r.cursor > r.length ) || ( len > ( r.length - r.cursor ) ) )
	{
		r.status = SX_CORRUPT;
		return SX_CORRUPT;
	}
	memcpy( data, r.base + r.cursor, (size_t)len );
	r.cursor += len;
	return SX_OK;
}

sxStatus_t SX_WriteSaveHeader( sxWriter_t& w, uint64 payloadBytes )
{
	byte header[16] = { 'S', 'X', 'R', '1', 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
	for( uint32 i = 0U; i < 8U; ++i )
	{
		header[8U + i] = (byte)( ( payloadBytes >> ( i * 8U ) ) & 0xFFULL );
	}
	return SX_WriteBytes( w, header, sizeof( header ) );
}

sxStatus_t SX_ReadSaveHeader( sxReader_t& r, sxSaveHeader_t& out )
{
	byte header[16] = {};
	const sxStatus_t st = SX_ReadBytes( r, header, sizeof( header ) );
	if( st != SX_OK )
	{
		return st;
	}

	if( ( header[0] != 'S' ) || ( header[1] != 'X' ) || ( header[2] != 'R' ) || ( header[3] != '1' ) )
	{
		r.status = SX_CORRUPT;
		return SX_CORRUPT;
	}

	const uint32 version =
		( (uint32)header[4] ) |
		( (uint32)header[5] << 8 ) |
		( (uint32)header[6] << 16 ) |
		( (uint32)header[7] << 24 );
	if( version != 1U )
	{
		r.status = SX_UNSUPPORTED;
		return SX_UNSUPPORTED;
	}

	uint64 payload = 0ULL;
	for( uint32 i = 0U; i < 8U; ++i )
	{
		payload |= ( (uint64)header[8U + i] ) << ( i * 8U );
	}
	if( payload != ( r.length - r.cursor ) )
	{
		r.status = SX_CORRUPT;
		return SX_CORRUPT;
	}

	memcpy( out.magic, header, 4 );
	out.version = version;
	out.payloadBytes = payload;
	return SX_OK;
}

void SX_SinkInitWrite( sxStreamSink_t& s, sxWriter_t& writer )
{
	s.mode = SX_SINK_WRITE;
	s.writer = &writer;
	s.bytesWritten = 0ULL;
	s.hash = SX_FNV1A64_OFFSET;
	s.status = (sxStatus_t)writer.status;
}

void SX_SinkInitCount( sxStreamSink_t& s )
{
	s.mode = SX_SINK_COUNT;
	s.writer = NULL;
	s.bytesWritten = 0ULL;
	s.hash = SX_FNV1A64_OFFSET;
	s.status = SX_OK;
}

void SX_SinkInitHash( sxStreamSink_t& s )
{
	s.mode = SX_SINK_HASH;
	s.writer = NULL;
	s.bytesWritten = 0ULL;
	s.hash = SX_FNV1A64_OFFSET;
	s.status = SX_OK;
}

void SX_SinkBytes( sxStreamSink_t& s, const void* data, uint64 len )
{
	if( s.status != SX_OK )
	{
		return;
	}
	if( len == 0ULL )
	{
		return;
	}
	if( data == NULL )
	{
		s.status = SX_INVALID_ARGUMENT;
		return;
	}

	s.bytesWritten += len;
	if( s.mode == SX_SINK_HASH )
	{
		s.hash = SX_Fnv1a64( s.hash, data, len );
	}
	else if( s.mode == SX_SINK_WRITE )
	{
		if( s.writer == NULL )
		{
			s.status = SX_INVALID_ARGUMENT;
			return;
		}
		s.status = SX_WriteBytes( *s.writer, data, len );
	}
}

void SX_SinkU8( sxStreamSink_t& s, uint8 v )
{
	SX_SinkBytes( s, &v, 1ULL );
}

void SX_SinkU16( sxStreamSink_t& s, uint16 v )
{
	const byte buf[2] =
	{
		(byte)( v & 0xFFU ),
		(byte)( ( v >> 8 ) & 0xFFU )
	};
	SX_SinkBytes( s, buf, sizeof( buf ) );
}

void SX_SinkU32( sxStreamSink_t& s, uint32 v )
{
	const byte buf[4] =
	{
		(byte)( v & 0xFFU ),
		(byte)( ( v >> 8 ) & 0xFFU ),
		(byte)( ( v >> 16 ) & 0xFFU ),
		(byte)( ( v >> 24 ) & 0xFFU )
	};
	SX_SinkBytes( s, buf, sizeof( buf ) );
}

void SX_SinkU64( sxStreamSink_t& s, uint64 v )
{
	byte buf[8] = {};
	for( uint32 i = 0U; i < 8U; ++i )
	{
		buf[i] = (byte)( ( v >> ( i * 8U ) ) & 0xFFULL );
	}
	SX_SinkBytes( s, buf, sizeof( buf ) );
}

void SX_SinkF32( sxStreamSink_t& s, float v )
{
	if( s.status != SX_OK )
	{
		return;
	}
	bool ok = false;
	const uint32 bits = SX_CanonicalFloatBits( v, ok );
	if( !ok )
	{
		s.status = SX_NUMERICAL_FAILURE;
		if( s.writer != NULL )
		{
			s.writer->status = SX_NUMERICAL_FAILURE;
		}
		return;
	}
	SX_SinkU32( s, bits );
}

void SX_SinkF64( sxStreamSink_t& s, double v )
{
	if( s.status != SX_OK )
	{
		return;
	}
	bool ok = false;
	const uint64 bits = SX_CanonicalDoubleBits( v, ok );
	if( !ok )
	{
		s.status = SX_NUMERICAL_FAILURE;
		if( s.writer != NULL )
		{
			s.writer->status = SX_NUMERICAL_FAILURE;
		}
		return;
	}
	SX_SinkU64( s, bits );
}

void SX_SinkVec2( sxStreamSink_t& s, const idVec2& v )
{
	SX_SinkF32( s, v.x );
	SX_SinkF32( s, v.y );
}

void SX_SinkVec3( sxStreamSink_t& s, const idVec3& v )
{
	SX_SinkF32( s, v.x );
	SX_SinkF32( s, v.y );
	SX_SinkF32( s, v.z );
}

void SX_SinkQuat( sxStreamSink_t& s, const idQuat& q )
{
	SX_SinkF32( s, q.x );
	SX_SinkF32( s, q.y );
	SX_SinkF32( s, q.z );
	SX_SinkF32( s, q.w );
}

void SX_SinkMat3( sxStreamSink_t& s, const idMat3& m )
{
	SX_SinkVec3( s, m[0] );
	SX_SinkVec3( s, m[1] );
	SX_SinkVec3( s, m[2] );
}

void SX_SinkBounds( sxStreamSink_t& s, const sxBounds_t& b )
{
	SX_SinkVec3( s, b[0] );
	SX_SinkVec3( s, b[1] );
}

void SX_SinkPose( sxStreamSink_t& s, const sxPose_t& p )
{
	SX_SinkVec3( s, p.position );
	SX_SinkQuat( s, p.orientation );
}

void SX_SinkVelocity( sxStreamSink_t& s, const sxVelocity_t& v )
{
	SX_SinkVec3( s, v.linear );
	SX_SinkVec3( s, v.angular );
}

void SX_SinkSettings( sxStreamSink_t& s, const sxSettings_t& st )
{
	SX_SinkF32( s, st.dt );
	SX_SinkVec3( s, st.gravity );

	SX_SinkF32( s, st.restGap );
	SX_SinkF32( s, st.contactBand );
	SX_SinkF32( s, st.contactDrop );
	SX_SinkF32( s, st.recoverySpeed );
	SX_SinkF32( s, st.fastFraction );

	SX_SinkF32( s, st.restSpeed );
	SX_SinkF32( s, st.restSpin );
	SX_SinkF32( s, st.balanceDwell );
	SX_SinkF32( s, st.brakeTau );
	SX_SinkF32( s, st.brakeTime );
	SX_SinkF32( s, st.calmTime );
	SX_SinkF32( s, st.calmEnvelope );

	SX_SinkF32( s, st.dampLinearSupported );
	SX_SinkF32( s, st.dampAngularSupported );
	SX_SinkF32( s, st.rollingLength );

	SX_SinkF32( s, st.noBounceMass );
	SX_SinkF32( s, st.lightMass );
	SX_SinkF32( s, st.maxRestitution );
	SX_SinkF32( s, st.restitutionSpeed );
	SX_SinkF32( s, st.lightStopSpeed );
	SX_SinkF32( s, st.lightSlope );
	SX_SinkF32( s, st.lightRestitution );

	SX_SinkF32( s, st.frictionStatic );
	SX_SinkF32( s, st.frictionKinetic );
	SX_SinkF32( s, st.inertiaFloor );

	SX_SinkF32( s, st.actorPushForce );
	SX_SinkF32( s, st.actorFullMass );
	SX_SinkF32( s, st.actorZeroMass );
	SX_SinkF32( s, st.carryTau );
	SX_SinkF32( s, st.carryRefMass );
	SX_SinkF32( s, st.blastUp );
	SX_SinkF32( s, st.hitDeltaV );
	SX_SinkF32( s, st.hitDeltaSpin );

	SX_SinkF32( s, st.onePointSpinRadius );
	SX_SinkF32( s, st.lcpDiagonal );
	SX_SinkF32( s, st.anchorSpeedTol );
	SX_SinkF32( s, st.coneImpulseTol );
	SX_SinkF32( s, st.normalSpeedTol );
	SX_SinkF32( s, st.normalImpulseTol );
	SX_SinkF32( s, st.balanceAccelTol );

	SX_SinkU32( s, st.maxEventsPerBody );
	SX_SinkU32( s, st.lightMaxBounces );
	SX_SinkU32( s, st.largeSubsteps );

	SX_SinkU32( s, st.directRowLimit );
	SX_SinkU32( s, st.rowLimitMargin );
	SX_SinkU32( s, st.frictionRepeatCap );
	SX_SinkU32( s, st.lcpPivotsPerRow );

	SX_SinkU32( s, st.solverMode );
	SX_SinkU32( s, st.lawFlags );

	SX_SinkU32( s, st.bodyCap );
	SX_SinkU32( s, st.pairCap );
	SX_SinkU32( s, st.pointCap );
	SX_SinkU32( s, st.rowsPerIslandCap );
	SX_SinkU32( s, st.arenaBytes );
	SX_SinkU32( s, st.denseDiagnosticCap );
	SX_SinkU32( s, st.hullCap );
	SX_SinkU32( s, st.shapeCap );
	SX_SinkU32( s, st.requestCap );
	SX_SinkU32( s, st.eventCap );
	SX_SinkU32( s, st.materialCap );
	SX_SinkU32( s, st.overrideCap );
	SX_SinkU32( s, st.worldPieceCap );
}
