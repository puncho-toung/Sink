// acoustic_trace.cs.hlsl - GPU Vulkan RayQuery acoustic reverb baker matching Steam Audio v4.8.1 + local patches 0001/0002.
//
// One 256-thread workgroup per probe (ray-chunked across dispatches for TDR safety):
//   Phase A: Cooperatively zero groupshared Q11.52 fixed-point histogram (lo at [0..histLen-1], hi at [histLen..2*histLen-1];
//            19,968 B for USE_EXTENDED_BINS=0 <=208 bins or 39,936 B for USE_EXTENDED_BINS=1 <=416 bins), trace rays in
//            [rayOffset, min(numRays, rayOffset + rayCount)) with per-ray splitmix64 RNG (uint2 software 64-bit arithmetic,
//            zero Int64/Float64 capabilities), accumulate order-1 SH x 3-band energy histograms via associative signed 64-bit
//            two's-complement Q11.52 InterlockedAdd, and track thread-local patch-0002 probe stats.
//   Phase B: Cooperatively store (chunk 0) or u64_add-accumulate (flags & 1) the raw Q11.52 (lo, hi) histogram limbs in
//            u_OutHist[localProbeIdx * histProbeStride + ...], where histProbeStride = 2 * histLen.
//   Phase C: Reuse gsBuf[0..4095] (16,384 B) for deterministic 256->1 tree reduction of the 16-uint
//            probe stats record, stored (chunk 0) or associatively merged (flags & 1) by thread 0 in u_OutStats[localProbeIdx].
//
// Built only for Vulkan (SPIR-V, SM 6.0, --WX) via neo/shaders/bake.cfg (-D USE_EXTENDED_BINS={0,1}).

#include "vulkan.hlsli"

#ifndef USE_EXTENDED_BINS
#define USE_EXTENDED_BINS 0
#endif

#if USE_EXTENDED_BINS
static const uint ACOUSTIC_MAX_BINS = 416u;
#else
static const uint ACOUSTIC_MAX_BINS = 208u;
#endif

static const float ACOUSTIC_PI					= 3.14159265358979323846f;
static const float ACOUSTIC_SPEED_OF_SOUND		= 340.0f;
static const float ACOUSTIC_BIN_DURATION		= 0.01f;
static const float ACOUSTIC_HIT_SURFACE_OFFSET	= 0.01f;
static const float ACOUSTIC_LISTENER_RADIUS_SQ	= 0.01f;		// 0.1 m ^ 2
static const float ACOUSTIC_SPECULAR_EXPONENT	= 100.0f;
static const float ACOUSTIC_CEILING_ENERGY		= 3.16227766e-4f;	// 10^-3.5 (patch 0002)
static const uint  ACOUSTIC_GPU_FLAG_ACCUMULATE	= 1u;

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
	uint	histProbeStride;		// 2 * 12 * numBins (lo limbs, then hi limbs)
	uint	numTris;
	uint	numMaterials;

	uint	seedLo;					// 0x85A308D3u
	uint	seedHi;					// 0x243F6A88u
	uint	flags;					// bit 0: ACOUSTIC_GPU_FLAG_ACCUMULATE
	uint	pad0;					// 0

	uint	rayOffset;
	uint	rayCount;
	uint	pad1;
	uint	pad2;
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
RWStructuredBuffer<uint>					u_OutHist			: register( u0 VK_DESCRIPTOR_SET( 0 ) );
RWStructuredBuffer<AcousticGpuProbeStats>	u_OutStats			: register( u1 VK_DESCRIPTOR_SET( 0 ) );
// *INDENT-ON*

// Single groupshared buffer (19,968 B for USE_EXTENDED_BINS=0; 39,936 B for USE_EXTENDED_BINS=1):
//   Phases A-B: 12 * clampedBins deterministic signed Q11.52 two's-complement fixed-point sums
//               (lo limb at gsBuf[slot], hi limb at gsBuf[slot + histLen]).
//   Phase C:    gsBuf[0..4095] reused for 256 * 16 = 4,096 uints deterministic 256->1 binary tree reduction of probe stats.
#if USE_EXTENDED_BINS
groupshared uint gsBuf[9984];
#else
groupshared uint gsBuf[4992];
#endif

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

void AtomicAddFixed64GS( uint slot, uint histLen, float val )
{
	const uint uval = asuint( val );
	if( ( uval & 0x7FFFFFFFu ) == 0u || ( uval & 0x7F800000u ) == 0x7F800000u )
	{
		return;
	}
	const float a = min( abs( val ), 16.0f );
	const float t = a * 1048576.0f; // exact 2^20 exponent shift
	const float fl = floor( t );
	uint magHi = uint( fl );
	uint magLo = uint( ( t - fl ) * 4294967296.0f + 0.5f );
	if( magHi == 0u && magLo == 0u )
	{
		return;
	}
	uint qLo = magLo;
	uint qHi = magHi;
	if( val < 0.0f )
	{
		qLo = ~magLo + 1u;
		qHi = ~magHi + ( ( qLo == 0u ) ? 1u : 0u );
	}
	uint oldLo = 0u;
	InterlockedAdd( gsBuf[slot], qLo, oldLo );
	const uint carry = ( ( oldLo + qLo ) < oldLo ) ? 1u : 0u;
	const uint addHi = qHi + carry;
	if( addHi != 0u )
	{
		InterlockedAdd( gsBuf[slot + histLen], addHi );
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
	const uint clampedBins = min( numBins, ACOUSTIC_MAX_BINS );
	const uint histLen = clampedBins * 12u;

	// ---- Phase A: Zero groupshared histogram, trace rays, accumulate energy & thread-local stats ----
	const uint totalHistWords = 2u * histLen;
	for( uint idx = tid; idx < totalHistWords; idx += 256u )
	{
		gsBuf[idx] = 0u;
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

	const uint rayEnd = min( numRays, rayOffset + rayCount );
	for( uint slotIdx = rayOffset + tid; slotIdx < rayEnd; slotIdx += 256u )
	{
		const float4 dirAndIdx = t_ListenerDirs[slotIdx];
		const uint rayIdx = uint( dirAndIdx.w + 0.5f );
		uint2 rngState = uint2( seedLo, seedHi + rayIdx );

		float3 rayOrigin = probeOrigin;
		float3 rayDir = dirAndIdx.xyz;
		const float4 coeffs = t_ListenerCoeffs[slotIdx];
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
									AtomicAddFixed64GS( ( ch * 3u + band ) * clampedBins + ubin, histLen, c * energy[band] );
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

	// ---- Phase B: Flush / accumulate groupshared Q11.52 histogram into u_OutHist ----
	GroupMemoryBarrierWithGroupSync();

	const bool accumulate = ( ( flags & ACOUSTIC_GPU_FLAG_ACCUMULATE ) != 0u );
	const uint outBase = localProbeIdx * histProbeStride;
	for( uint idx = tid; idx < histLen; idx += 256u )
	{
		const uint2 cur = uint2( gsBuf[idx], gsBuf[idx + histLen] );
		if( accumulate )
		{
			const uint2 prev = uint2( u_OutHist[outBase + idx], u_OutHist[outBase + histLen + idx] );
			const uint2 sum = u64_add( prev, cur );
			u_OutHist[outBase + idx]           = sum.x;
			u_OutHist[outBase + histLen + idx] = sum.y;
		}
		else
		{
			u_OutHist[outBase + idx]           = cur.x;
			u_OutHist[outBase + histLen + idx] = cur.y;
		}
	}

	GroupMemoryBarrierWithGroupSync();

	// ---- Phase C: Reuse gsBuf[0..4095] for deterministic 256->1 binary tree reduction of probe stats ----
	const uint myBase = tid * 16u;
	gsBuf[myBase + 0u]	= localEscapedRays;
	gsBuf[myBase + 1u]	= localSegments;
	gsBuf[myBase + 2u]	= localSegmentMm.x;
	gsBuf[myBase + 3u]	= localSegmentMm.y;
	gsBuf[myBase + 4u]	= localFirstEscapeKey.x;
	gsBuf[myBase + 5u]	= localFirstEscapeKey.y;
	gsBuf[myBase + 6u]	= asuint( localEscapeOrigin.x );
	gsBuf[myBase + 7u]	= asuint( localEscapeOrigin.y );
	gsBuf[myBase + 8u]	= asuint( localEscapeOrigin.z );
	gsBuf[myBase + 9u]	= asuint( localEscapeDir.x );
	gsBuf[myBase + 10u]	= asuint( localEscapeDir.y );
	gsBuf[myBase + 11u]	= asuint( localEscapeDir.z );
	gsBuf[myBase + 12u]	= localCeilingPathMm.x;
	gsBuf[myBase + 13u]	= localCeilingPathMm.y;
	gsBuf[myBase + 14u]	= localCeilingRays;
	gsBuf[myBase + 15u]	= 0u;
	GroupMemoryBarrierWithGroupSync();

	[unroll]
	for( uint stride = 128u; stride > 0u; stride >>= 1u )
	{
		if( tid < stride )
		{
			const uint dst = tid * 16u;
			const uint src = ( tid + stride ) * 16u;

			gsBuf[dst + 0u] += gsBuf[src + 0u];
			gsBuf[dst + 1u] += gsBuf[src + 1u];

			const uint2 segSum = u64_add(
				uint2( gsBuf[dst + 2u], gsBuf[dst + 3u] ),
				uint2( gsBuf[src + 2u], gsBuf[src + 3u] ) );
			gsBuf[dst + 2u] = segSum.x;
			gsBuf[dst + 3u] = segSum.y;

			const uint2 dstEscKey = uint2( gsBuf[dst + 4u], gsBuf[dst + 5u] );
			const uint2 srcEscKey = uint2( gsBuf[src + 4u], gsBuf[src + 5u] );
			if( u64_lt( srcEscKey, dstEscKey ) )
			{
				gsBuf[dst + 4u]		= srcEscKey.x;
				gsBuf[dst + 5u]		= srcEscKey.y;
				gsBuf[dst + 6u]		= gsBuf[src + 6u];
				gsBuf[dst + 7u]		= gsBuf[src + 7u];
				gsBuf[dst + 8u]		= gsBuf[src + 8u];
				gsBuf[dst + 9u]		= gsBuf[src + 9u];
				gsBuf[dst + 10u]	= gsBuf[src + 10u];
				gsBuf[dst + 11u]	= gsBuf[src + 11u];
			}

			const uint2 dstCeil = uint2( gsBuf[dst + 12u], gsBuf[dst + 13u] );
			const uint2 srcCeil = uint2( gsBuf[src + 12u], gsBuf[src + 13u] );
			if( u64_lt( srcCeil, dstCeil ) )
			{
				gsBuf[dst + 12u]	= srcCeil.x;
				gsBuf[dst + 13u]	= srcCeil.y;
			}

			gsBuf[dst + 14u] += gsBuf[src + 14u];
		}
		GroupMemoryBarrierWithGroupSync();
	}

	if( tid == 0u )
	{
		AcousticGpuProbeStats outStats;
		outStats.escapedRays		= gsBuf[0u];
		outStats.segments			= gsBuf[1u];
		outStats.segmentMmLo		= gsBuf[2u];
		outStats.segmentMmHi		= gsBuf[3u];
		outStats.firstEscapeKeyLo	= gsBuf[4u];
		outStats.firstEscapeKeyHi	= gsBuf[5u];
		outStats.escapeOriginX		= asfloat( gsBuf[6u] );
		outStats.escapeOriginY		= asfloat( gsBuf[7u] );
		outStats.escapeOriginZ		= asfloat( gsBuf[8u] );
		outStats.escapeDirX			= asfloat( gsBuf[9u] );
		outStats.escapeDirY			= asfloat( gsBuf[10u] );
		outStats.escapeDirZ			= asfloat( gsBuf[11u] );
		outStats.ceilingPathMmLo	= gsBuf[12u];
		outStats.ceilingPathMmHi	= gsBuf[13u];
		outStats.ceilingRays		= gsBuf[14u];
		outStats.reserved0			= 0u;

		if( accumulate )
		{
			const AcousticGpuProbeStats prev = u_OutStats[localProbeIdx];

			outStats.escapedRays += prev.escapedRays;
			outStats.segments    += prev.segments;

			const uint2 segSum = u64_add(
				uint2( prev.segmentMmLo, prev.segmentMmHi ),
				uint2( outStats.segmentMmLo, outStats.segmentMmHi ) );
			outStats.segmentMmLo = segSum.x;
			outStats.segmentMmHi = segSum.y;

			const uint2 prevEscKey = uint2( prev.firstEscapeKeyLo, prev.firstEscapeKeyHi );
			const uint2 curEscKey  = uint2( outStats.firstEscapeKeyLo, outStats.firstEscapeKeyHi );
			if( !u64_lt( curEscKey, prevEscKey ) )
			{
				outStats.firstEscapeKeyLo = prev.firstEscapeKeyLo;
				outStats.firstEscapeKeyHi = prev.firstEscapeKeyHi;
				outStats.escapeOriginX    = prev.escapeOriginX;
				outStats.escapeOriginY    = prev.escapeOriginY;
				outStats.escapeOriginZ    = prev.escapeOriginZ;
				outStats.escapeDirX       = prev.escapeDirX;
				outStats.escapeDirY       = prev.escapeDirY;
				outStats.escapeDirZ       = prev.escapeDirZ;
			}

			const uint2 prevCeil = uint2( prev.ceilingPathMmLo, prev.ceilingPathMmHi );
			const uint2 curCeil  = uint2( outStats.ceilingPathMmLo, outStats.ceilingPathMmHi );
			if( u64_lt( prevCeil, curCeil ) )
			{
				outStats.ceilingPathMmLo = prev.ceilingPathMmLo;
				outStats.ceilingPathMmHi = prev.ceilingPathMmHi;
			}

			outStats.ceilingRays += prev.ceilingRays;
			outStats.reserved0    = 0u;
		}

		u_OutStats[localProbeIdx]	= outStats;
	}
}
