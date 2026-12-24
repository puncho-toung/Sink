// acoustic_trace.cs.hlsl - GPU Vulkan RayQuery acoustic reverb baker matching Steam Audio v4.8.1 + local patches 0001/0002.
//
// One 256-thread workgroup per probe:
//   Phase A: Cooperatively zero 39,936 B groupshared fixed-point histogram (lo + hi), trace numRays paths with per-ray
//            splitmix64 RNG (uint2 software 64-bit arithmetic, zero Int64/Float64 capabilities), accumulate order-1 SH x 3-band
//            energy histograms via associative signed 64-bit two's-complement Q31.32 InterlockedAdd, and track thread-local
//            patch-0002 probe stats.
//   Phase B: Cooperatively flush the 12 * numBins histogram to u_OutHist[localProbeIdx * histProbeStride + ...].
//   Phase C: Reuse gsBufLo (19,968 B) for deterministic 256->1 tree reduction of the 16-uint
//            probe stats record, written by thread 0 to u_OutStats[localProbeIdx].
//
// Built only for Vulkan (SPIR-V, SM 6.0, --WX) via neo/shaders/bake.cfg.

#include "vulkan.hlsli"

#define ACOUSTIC_GPU_MAX_BINS	416u
#define ACOUSTIC_GPU_HIST_SIZE	( 12u * ACOUSTIC_GPU_MAX_BINS )	// 4992 slots (gsBufLo + gsBufHi = 39,936 B LDS)

static const float ACOUSTIC_PI					= 3.14159265358979323846f;
static const float ACOUSTIC_SPEED_OF_SOUND		= 340.0f;
static const float ACOUSTIC_BIN_DURATION		= 0.01f;
static const float ACOUSTIC_HIT_SURFACE_OFFSET	= 0.01f;
static const float ACOUSTIC_LISTENER_RADIUS_SQ	= 0.01f;		// 0.1 m ^ 2
static const float ACOUSTIC_SPECULAR_EXPONENT	= 100.0f;
static const float ACOUSTIC_CEILING_ENERGY		= 3.16227766e-4f;	// 10^-3.5 (patch 0002)

// *INDENT-OFF*
cbuffer AcousticCb : register( b0 VK_DESCRIPTOR_SET( 0 ) )
{
	uint	probeOffset;
	uint	probeCount;
	uint	numRays;
	uint	numDiffuseSamples;

	uint	numBounces;
	uint	numBins;
	float	duration;
	float	irradianceMinDistance;

	float	scalar;					// (4.0f * PI) / (float)numRays
	uint	histProbeStride;		// 12 * numBins
	uint	numTris;
	uint	numMaterials;

	uint	seedLo;					// 0x85A308D3u
	uint	seedHi;					// 0x243F6A88u
	uint	flags;					// 0
	uint	pad0;					// 0
};

struct AcousticGpuTri
{
	float	nx;
	float	ny;
	float	nz;
	uint	matIdx;
};

struct AcousticGpuMaterial
{
	float	abs0;
	float	abs1;
	float	abs2;
	float	scattering;
};

struct AcousticGpuProbeStats
{
	uint	escapedRays;
	uint	segments;
	uint	segmentMmLo;
	uint	segmentMmHi;
	uint	firstEscapeKeyLo;
	uint	firstEscapeKeyHi;
	float	escapeOriginX;
	float	escapeOriginY;
	float	escapeOriginZ;
	float	escapeDirX;
	float	escapeDirY;
	float	escapeDirZ;
	uint	ceilingPathMmLo;
	uint	ceilingPathMmHi;
	uint	ceilingRays;
	uint	reserved0;
};

RaytracingAccelerationStructure				t_Scene				: register( t0 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<AcousticGpuTri>			t_Tris				: register( t1 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<AcousticGpuMaterial>		t_Materials			: register( t2 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<float4>					t_Probes			: register( t3 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<float4>					t_ListenerDirs		: register( t4 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<float4>					t_ListenerCoeffs	: register( t5 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<float4>					t_DiffuseSamples	: register( t6 VK_DESCRIPTOR_SET( 0 ) );
RWStructuredBuffer<float>					u_OutHist			: register( u0 VK_DESCRIPTOR_SET( 0 ) );
RWStructuredBuffer<AcousticGpuProbeStats>	u_OutStats			: register( u1 VK_DESCRIPTOR_SET( 0 ) );
// *INDENT-ON*

// Dual groupshared buffers (39,936 bytes total: 2 * 4992 * 4 B):
//   Phases A-B: 12 * numBins deterministic signed Q31.32 two's-complement fixed-point sums
//               (gsBufLo = low 32-bit unsigned fractional limb, gsBufHi = high 32-bit signed integer limb).
//   Phase C:    gsBufLo reused for 256 * 16 = 4,096 uints deterministic 256->1 binary tree reduction of probe stats.
groupshared uint gsBufLo[ACOUSTIC_GPU_HIST_SIZE];
groupshared uint gsBufHi[ACOUSTIC_GPU_HIST_SIZE];

// --------------------------------------------------------------------------------------------------------------------
// Pure 32-bit uint2 (lo=x, hi=y) 64-bit unsigned arithmetic & splitmix64 (no Int64/Float64 capability)
// --------------------------------------------------------------------------------------------------------------------

uint2 u64_add( uint2 a, uint2 b )
{
	const uint lo = a.x + b.x;
	const uint carry = ( lo < a.x ) ? 1u : 0u;
	const uint hi = a.y + b.y + carry;
	return uint2( lo, hi );
}

bool u64_lt( uint2 a, uint2 b )
{
	return ( a.y < b.y ) || ( ( a.y == b.y ) && ( a.x < b.x ) );
}

uint2 u64_shr( uint2 a, uint s )
{
	return uint2( ( a.x >> s ) | ( a.y << ( 32u - s ) ), a.y >> s );
}

// Exact 64-bit unsigned multiply using 16-bit schoolbook limbs for a.x * b.x (zero 32-bit intermediate overflow).
uint2 u64_mul( uint2 a, uint2 b )
{
	const uint a0 = a.x & 0xFFFFu;
	const uint a1 = a.x >> 16u;
	const uint b0 = b.x & 0xFFFFu;
	const uint b1 = b.x >> 16u;

	const uint p00 = a0 * b0;
	const uint p01 = a0 * b1;
	const uint p10 = a1 * b0;
	const uint p11 = a1 * b1;

	const uint mid0 = ( p00 >> 16u ) + ( p01 & 0xFFFFu ) + ( p10 & 0xFFFFu );
	const uint lo = ( p00 & 0xFFFFu ) | ( ( mid0 & 0xFFFFu ) << 16u );
	const uint carry = p11 + ( p01 >> 16u ) + ( p10 >> 16u ) + ( mid0 >> 16u );
	const uint hi = carry + a.x * b.y + a.y * b.x;
	return uint2( lo, hi );
}

uint2 f32_to_u64( float v )
{
	const float clamped = max( v, 0.0f );
	if( clamped < 4294967296.0f )
	{
		return uint2( uint( clamped ), 0u );
	}
	if( clamped >= 18446742974197923840.0f ) // largest exact FP32 < 2^64 (0x5F7FFFFF)
	{
		return uint2( 0xFFFFFFFFu, 0xFFFFFFFFu );
	}
	const float hiF = floor( clamped * ( 1.0f / 4294967296.0f ) );
	const uint hi = uint( min( hiF, 4294967040.0f ) ); // largest exact FP32 < 2^32 (0x4F7FFFFF)
	const float rem = clamp( clamped - hiF * 4294967296.0f, 0.0f, 4294967040.0f );
	return uint2( uint( rem ), hi );
}

uint2 splitmix64_next( inout uint2 state )
{
	state = u64_add( state, uint2( 0x7F4A7C15u, 0x9E3779B9u ) );
	uint2 z = state;
	const uint2 s30 = u64_shr( z, 30u );
	z = u64_mul( uint2( z.x ^ s30.x, z.y ^ s30.y ), uint2( 0x1CE4E5B9u, 0xBF58476Du ) );
	const uint2 s27 = u64_shr( z, 27u );
	z = u64_mul( uint2( z.x ^ s27.x, z.y ^ s27.y ), uint2( 0x133111EBu, 0x94D049BBu ) );
	const uint2 s31 = u64_shr( z, 31u );
	return uint2( z.x ^ s31.x, z.y ^ s31.y );
}

uint rngUniformInt( inout uint2 state )
{
	return splitmix64_next( state ).y >> 1u;
}

float rngUniformNormalized( inout uint2 state )
{
	return float( splitmix64_next( state ).y >> 8u ) * ( 1.0f / 16777216.0f );
}

// --------------------------------------------------------------------------------------------------------------------
// Math & Groupshared Deterministic Fixed-Point 64-Bit Accumulation Helper
// --------------------------------------------------------------------------------------------------------------------

float3 SafeUnit( float3 v )
{
	const float len = length( v );
	return ( len > 1e-12f ) ? ( v / len ) : float3( 0.0f, 0.0f, 0.0f );
}

void AtomicAddFixed64GS( uint slot, float val )
{
	const uint uval = asuint( val );
	if( ( uval & 0x7F800000u ) == 0x7F800000u || abs( val ) < 1e-12f )
	{
		return;
	}
	val = clamp( val, -1.0e8f, 1.0e8f );

	const float fl = floor( val );
	int qHi = int( fl );
	const float frac = val - fl; // strictly in [0.0, 1.0)
	uint qLo;
	if( frac >= 0.99999994f )
	{
		qLo = 0u;
		qHi += 1;
	}
	else
	{
		qLo = uint( frac * 4294967296.0f + 0.5f );
	}
	if( qLo == 0u && qHi == 0 )
	{
		return;
	}

	uint oldLo;
	InterlockedAdd( gsBufLo[slot], qLo, oldLo );
	const uint carry = ( ( oldLo + qLo ) < oldLo ) ? 1u : 0u;
	const uint addHi = asuint( qHi ) + carry;
	if( addHi != 0u )
	{
		InterlockedAdd( gsBufHi[slot], addHi );
	}
}

// --------------------------------------------------------------------------------------------------------------------
// Entry Point
// --------------------------------------------------------------------------------------------------------------------

[numthreads( 256, 1, 1 )]
void main( uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID )
{
	const uint localProbeIdx = groupId.x;
	if( localProbeIdx >= probeCount )
	{
		return;
	}

	const uint tid = groupThreadId.x;
	const uint globalProbeIdx = probeOffset + localProbeIdx;
	const uint clampedBins = min( numBins, ACOUSTIC_GPU_MAX_BINS );
	const uint histLen = 12u * clampedBins;

	// ---- Phase A: Zero groupshared histogram, trace rays, accumulate energy & thread-local stats ----
	for( uint idx = tid; idx < histLen; idx += 256u )
	{
		gsBufLo[idx] = 0u;
		gsBufHi[idx] = 0u;
	}
	GroupMemoryBarrierWithGroupSync();

	const float3 probeOrigin = t_Probes[globalProbeIdx].xyz;
	const float maxTraceDist = duration * ACOUSTIC_SPEED_OF_SOUND;
	const float minShadeDist = max( irradianceMinDistance, 0.0f );

	uint	localEscapedRays	= 0u;
	uint	localSegments		= 0u;
	uint2	localSegmentMm		= uint2( 0u, 0u );
	uint2	localFirstEscapeKey	= uint2( 0xFFFFFFFFu, 0xFFFFFFFFu );
	float3	localEscapeOrigin	= float3( 0.0f, 0.0f, 0.0f );
	float3	localEscapeDir		= float3( 0.0f, 0.0f, 0.0f );
	uint2	localCeilingPathMm	= uint2( 0xFFFFFFFFu, 0xFFFFFFFFu );
	uint	localCeilingRays	= 0u;

	for( uint rayIdx = tid; rayIdx < numRays; rayIdx += 256u )
	{
		uint2 rngState = uint2( seedLo, seedHi + rayIdx );

		float3 rayOrigin = probeOrigin;
		float3 rayDir = t_ListenerDirs[rayIdx].xyz;
		const float4 coeffs = t_ListenerCoeffs[rayIdx];
		float3 accumEnergy = float3( 1.0f, 1.0f, 1.0f );
		float accumDistance = 0.0f;

		for( uint b = 0u; b < numBounces; ++b )
		{
			if( dot( rayDir, rayDir ) <= 0.0f )
			{
				break;
			}

			RayDesc rd;
			rd.Origin = rayOrigin;
			rd.Direction = rayDir;
			rd.TMin = 0.0f;
			rd.TMax = 1e30f;

			RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> rq;
			rq.TraceRayInline( t_Scene, RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES, 0xFFu, rd );
			rq.Proceed();

			if( rq.CommittedStatus() != COMMITTED_TRIANGLE_HIT )
			{
				localEscapedRays += 1u;
				const uint2 key = u64_add( uint2( rayIdx << 8u, rayIdx >> 24u ), uint2( b, 0u ) );
				if( u64_lt( key, localFirstEscapeKey ) )
				{
					localFirstEscapeKey = key;
					localEscapeOrigin = rayOrigin;
					localEscapeDir = rayDir;
				}
				break;
			}

			const float hitDist = rq.CommittedRayT();
			if( b >= 1u )
			{
				localSegments += 1u;
				const float segMmF = floor( max( hitDist, 0.0f ) * 1000.0f + 0.5f );
				localSegmentMm = u64_add( localSegmentMm, f32_to_u64( segMmF ) );
			}

			bool traced = ( accumDistance <= maxTraceDist ) && ( hitDist > 0.1f );

			const uint triIdx = ( numTris > 0u ) ? min( rq.CommittedPrimitiveIndex(), numTris - 1u ) : 0u;
			const AcousticGpuTri tri = t_Tris[triIdx];
			float3 normal = float3( tri.nx, tri.ny, tri.nz );
			if( dot( normal, rayDir ) > 0.0f )
			{
				normal = -normal;
			}
			const float3 hitPoint = rayOrigin + rayDir * hitDist + ACOUSTIC_HIT_SURFACE_OFFSET * normal;

			if( traced && b > 0u )
			{
				const float3 sv = rayOrigin - probeOrigin;
				const float sB = 2.0f * dot( sv, rayDir );
				const float sC = dot( sv, sv ) - ACOUSTIC_LISTENER_RADIUS_SQ;
				const float sD = sB * sB - 4.0f * sC;
				if( sD >= 0.0f )
				{
					const float st = -0.5f * ( sB + sqrt( sD ) );
					if( st >= 0.0f && st < hitDist )
					{
						traced = false;
					}
				}
			}

			if( traced && b == ( numBounces - 1u ) )
			{
				const float maxE = max( accumEnergy.x, max( accumEnergy.y, accumEnergy.z ) );
				if( maxE > ACOUSTIC_CEILING_ENERGY )
				{
					localCeilingRays += 1u;
					const float pathMmF = floor( max( accumDistance + hitDist, 0.0f ) * 1000.0f + 0.5f );
					const uint2 pathMm64 = f32_to_u64( pathMmF );
					if( u64_lt( pathMm64, localCeilingPathMm ) )
					{
						localCeilingPathMm = pathMm64;
					}
				}
			}

			if( !traced )
			{
				break;
			}

			const uint matIdx = ( numMaterials > 0u ) ? min( tri.matIdx, numMaterials - 1u ) : 0u;
			const AcousticGpuMaterial mat = t_Materials[matIdx];
			const float3 refl = 1.0f - float3( mat.abs0, mat.abs1, mat.abs2 );

			// Shade (no air absorption: Steam Audio applies air absorption later in the estimator).
			const float3 hitToSource = probeOrigin - hitPoint;
			if( dot( normal, hitToSource ) >= 0.0f )
			{
				const float dist = length( hitToSource );
				if( dist > minShadeDist )
				{
					const float3 shadowDir = hitToSource / dist;
					RayDesc sd;
					sd.Origin = hitPoint;
					sd.Direction = shadowDir;
					sd.TMin = 0.0f;
					sd.TMax = dist;

					RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> sq;
					sq.TraceRayInline( t_Scene, RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES, 0xFFu, sd );
					sq.Proceed();

					if( sq.CommittedStatus() == COMMITTED_NOTHING )
					{
						const float diffuseTerm = ( 1.0f / ACOUSTIC_PI ) * mat.scattering * max( dot( normal, shadowDir ), 0.0f );
						const float3 halfVec = SafeUnit( ( shadowDir - rayDir ) * 0.5f );
						const float ndoth = saturate( dot( halfVec, normal ) );
						const float specPow = ( ndoth > 0.0f ) ? pow( ndoth, ACOUSTIC_SPECULAR_EXPONENT ) : 0.0f;
						const float specularTerm = ( 102.0f / ( 8.0f * ACOUSTIC_PI ) ) * ( 1.0f - mat.scattering ) * specPow;
						const float atten = 1.0f / max( dist, irradianceMinDistance );
						const float distTerm = ( 1.0f / ( 4.0f * ACOUSTIC_PI ) ) * ( atten * atten );
						const float freqIndep = scalar * distTerm * ( diffuseTerm + specularTerm );
						const float3 energy = freqIndep * refl * accumEnergy;

						const float delay = ( accumDistance + hitDist + dist ) / ACOUSTIC_SPEED_OF_SOUND;
						const float binF = floor( delay / ACOUSTIC_BIN_DURATION );
						if( binF >= 0.0f && binF < float( clampedBins ) )
						{
							const uint ubin = uint( binF );
							[unroll]
							for( uint ch = 0u; ch < 4u; ++ch )
							{
								const float c = coeffs[ch];
								[unroll]
								for( uint band = 0u; band < 3u; ++band )
								{
									AtomicAddFixed64GS( ( ch * 3u + band ) * clampedBins + ubin, c * energy[band] );
								}
							}
						}
					}
				}
			}

			// Bounce
			if( b + 1u < numBounces )
			{
				accumEnergy *= refl;
				accumDistance += hitDist;
				rayOrigin = hitPoint;

				if( rngUniformNormalized( rngState ) < mat.scattering )
				{
					const uint dIdx = ( numDiffuseSamples > 0u ) ? ( rngUniformInt( rngState ) % numDiffuseSamples ) : 0u;
					const float3 s = t_DiffuseSamples[dIdx].xyz;
					// Hughes-Moller basis matching Steam Audio CoordinateSpace3f(normal, 0).
					const float3 right = ( abs( normal.x ) > abs( normal.z ) )
						? SafeUnit( float3( -normal.y, normal.x, 0.0f ) )
						: SafeUnit( float3( 0.0f, -normal.z, normal.y ) );
					const float3 up = cross( right, normal );
					rayDir = SafeUnit( s.x * right + s.y * up - s.z * normal );
				}
				else
				{
					rayDir = SafeUnit( rayDir - normal * ( 2.0f * dot( rayDir, normal ) ) );
				}
			}
		}
	}

	// ---- Phase B: Flush groupshared histogram to u_OutHist ----
	GroupMemoryBarrierWithGroupSync();

	const uint outBase = localProbeIdx * histProbeStride;
	for( uint idx = tid; idx < histLen; idx += 256u )
	{
		u_OutHist[outBase + idx] = float( asint( gsBufHi[idx] ) ) + float( gsBufLo[idx] ) * ( 1.0f / 4294967296.0f );
	}

	GroupMemoryBarrierWithGroupSync();

	// ---- Phase C: Reuse gsBufLo for deterministic 256->1 binary tree reduction of probe stats ----
	const uint myBase = tid * 16u;
	gsBufLo[myBase + 0u]	= localEscapedRays;
	gsBufLo[myBase + 1u]	= localSegments;
	gsBufLo[myBase + 2u]	= localSegmentMm.x;
	gsBufLo[myBase + 3u]	= localSegmentMm.y;
	gsBufLo[myBase + 4u]	= localFirstEscapeKey.x;
	gsBufLo[myBase + 5u]	= localFirstEscapeKey.y;
	gsBufLo[myBase + 6u]	= asuint( localEscapeOrigin.x );
	gsBufLo[myBase + 7u]	= asuint( localEscapeOrigin.y );
	gsBufLo[myBase + 8u]	= asuint( localEscapeOrigin.z );
	gsBufLo[myBase + 9u]	= asuint( localEscapeDir.x );
	gsBufLo[myBase + 10u]	= asuint( localEscapeDir.y );
	gsBufLo[myBase + 11u]	= asuint( localEscapeDir.z );
	gsBufLo[myBase + 12u]	= localCeilingPathMm.x;
	gsBufLo[myBase + 13u]	= localCeilingPathMm.y;
	gsBufLo[myBase + 14u]	= localCeilingRays;
	gsBufLo[myBase + 15u]	= 0u;
	GroupMemoryBarrierWithGroupSync();

	[unroll]
	for( uint stride = 128u; stride > 0u; stride >>= 1u )
	{
		if( tid < stride )
		{
			const uint dst = tid * 16u;
			const uint src = ( tid + stride ) * 16u;

			gsBufLo[dst + 0u] += gsBufLo[src + 0u];
			gsBufLo[dst + 1u] += gsBufLo[src + 1u];

			const uint2 segSum = u64_add(
				uint2( gsBufLo[dst + 2u], gsBufLo[dst + 3u] ),
				uint2( gsBufLo[src + 2u], gsBufLo[src + 3u] ) );
			gsBufLo[dst + 2u] = segSum.x;
			gsBufLo[dst + 3u] = segSum.y;

			const uint2 dstEscKey = uint2( gsBufLo[dst + 4u], gsBufLo[dst + 5u] );
			const uint2 srcEscKey = uint2( gsBufLo[src + 4u], gsBufLo[src + 5u] );
			if( u64_lt( srcEscKey, dstEscKey ) )
			{
				gsBufLo[dst + 4u]		= srcEscKey.x;
				gsBufLo[dst + 5u]		= srcEscKey.y;
				gsBufLo[dst + 6u]		= gsBufLo[src + 6u];
				gsBufLo[dst + 7u]		= gsBufLo[src + 7u];
				gsBufLo[dst + 8u]		= gsBufLo[src + 8u];
				gsBufLo[dst + 9u]		= gsBufLo[src + 9u];
				gsBufLo[dst + 10u]		= gsBufLo[src + 10u];
				gsBufLo[dst + 11u]		= gsBufLo[src + 11u];
			}

			const uint2 dstCeil = uint2( gsBufLo[dst + 12u], gsBufLo[dst + 13u] );
			const uint2 srcCeil = uint2( gsBufLo[src + 12u], gsBufLo[src + 13u] );
			if( u64_lt( srcCeil, dstCeil ) )
			{
				gsBufLo[dst + 12u]	= srcCeil.x;
				gsBufLo[dst + 13u]	= srcCeil.y;
			}

			gsBufLo[dst + 14u] += gsBufLo[src + 14u];
		}
		GroupMemoryBarrierWithGroupSync();
	}

	if( tid == 0u )
	{
		AcousticGpuProbeStats outStats;
		outStats.escapedRays		= gsBufLo[0u];
		outStats.segments			= gsBufLo[1u];
		outStats.segmentMmLo		= gsBufLo[2u];
		outStats.segmentMmHi		= gsBufLo[3u];
		outStats.firstEscapeKeyLo	= gsBufLo[4u];
		outStats.firstEscapeKeyHi	= gsBufLo[5u];
		outStats.escapeOriginX		= asfloat( gsBufLo[6u] );
		outStats.escapeOriginY		= asfloat( gsBufLo[7u] );
		outStats.escapeOriginZ		= asfloat( gsBufLo[8u] );
		outStats.escapeDirX			= asfloat( gsBufLo[9u] );
		outStats.escapeDirY			= asfloat( gsBufLo[10u] );
		outStats.escapeDirZ			= asfloat( gsBufLo[11u] );
		outStats.ceilingPathMmLo	= gsBufLo[12u];
		outStats.ceilingPathMmHi	= gsBufLo[13u];
		outStats.ceilingRays		= gsBufLo[14u];
		outStats.reserved0			= 0u;
		u_OutStats[localProbeIdx]	= outStats;
	}
}
