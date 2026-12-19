// lightgrid_tile.cs.hlsl - GPU cosine-sum octahedral irradiance tile + L1 dipole + bounce-0 store/add.
// One workgroup of 256 threads per probe (exact 1:1 with 16x16 octahedral tile texels, tid = y * 16 + x).
// Uses only 6 KiB of groupshared memory (fits Vulkan's 16 KiB guaranteed limit and maximizes RDNA occupancy)
// by reusing gs_BinFlux / gs_BinDir across disjoint lifetimes (24 tiled bin chunks -> dipole tree reduction ->
// coalesced 384-uint32 RGB16F tile packing). Uses bitwise saturating RB_F32toF16_Sat matching DrawVert.h:88-105
// so overflow saturates to 0x7BFF (65504) and never emits 0x7C00 (+Inf).

#include "raybake.inc.hlsl"

#define LIGHTGRID_BOUNCE0_NONE	0u
#define LIGHTGRID_BOUNCE0_STORE	1u
#define LIGHTGRID_BOUNCE0_ADD	2u
#define LIGHTGRID_BOUNCE0_TILE_FLOATS	768u
#define LIGHTGRID_BOUNCE0_FLOATS		777u
#define LIGHTGRID_TILE_UINTS			384u		// 256 * 3 half-floats = 768 halfs = 384 uint32 = 1536 bytes

struct projectConstants_t
{
	uint4	dims;		// x numProbes, y texelsPerProbe (6 F F), z tileOutBase (chunk-local), w bounce0Base (pass-global)
	uint4	flags;		// x bounce0Mode (0=NONE, 1=STORE, 2=ADD), y applyDirGain (0/1), z numBins (6144), w tileTexels (256)
	float4	parms;		// x lowest (0 or -FLT_MAX), y dirGain, z validFloor (2^-12), w unused
};

cbuffer c_Project : register( b0 VK_DESCRIPTOR_SET( 0 ) )
{
	projectConstants_t pc;
};

StructuredBuffer<float4>		t_BinFlux	: register( t0 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<float4>		t_BinDirs	: register( t1 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<float4>		t_TileDirs	: register( t2 VK_DESCRIPTOR_SET( 0 ) );
RWStructuredBuffer<uint>		u_Tiles		: register( u0 VK_DESCRIPTOR_SET( 0 ) );
RWStructuredBuffer<float>		u_Bounce0	: register( u1 VK_DESCRIPTOR_SET( 0 ) );

// Exact port of DrawVert.h F32toF16(float) with NaN -> 0 guard: truncates mantissa and saturates > 65504 to 0x7BFF.
uint RB_F32toF16_Sat( float a )
{
	const uint f = asuint( a );
	if( ( f & 0x7FFFFFFFu ) > 0x7F800000u )
	{
		return 0u;
	}
	const uint signbit = ( f & 0x80000000u ) >> 16u;
	const int exponent = int( ( f & 0x7F800000u ) >> 23u ) - 112;
	if( exponent <= 0 )
	{
		return 0u;
	}
	if( exponent > 30 )
	{
		return signbit | 0x7BFFu;
	}
	return signbit | ( uint( exponent ) << 10u ) | ( ( f & 0x007FFFFFu ) >> 13u );
}

groupshared float3 gs_BinFlux[256];		// 3 KiB: bin flux tile -> dipole tree reduction
groupshared float3 gs_BinDir[256];		// 3 KiB: bin direction tile -> final reduced dipole[0..2] in slots 0..2
groupshared uint   gs_StagedHalfs[768];	// 3 KiB: pure integer 16-bit half staging (avoids FP32 subnormal FTZ on Vulkan; 9 KiB total LDS <= 16 KiB limit)

[numthreads( 256, 1, 1 )]
void main( uint3 groupId : SV_GroupID, uint3 threadId : SV_GroupThreadID )
{
	const uint p = groupId.x;
	const uint tid = threadId.x;
	if( p >= pc.dims.x )
	{
		return;
	}

	const uint numBins = pc.flags.z;
	const uint bounce0Mode = pc.flags.x;
	const bool storeBounce0 = ( bounce0Mode == LIGHTGRID_BOUNCE0_STORE );
	const bool addBounce0 = ( bounce0Mode == LIGHTGRID_BOUNCE0_ADD );
	const bool applyDirGain = ( pc.flags.y != 0u );
	const bool needDipoles = applyDirGain || storeBounce0;

	const float3 dir = t_TileDirs[tid].xyz;
	const uint binBase = p * numBins;

	float3 irrad = float3( 0.0, 0.0, 0.0 );
	float3 dipR = float3( 0.0, 0.0, 0.0 );
	float3 dipG = float3( 0.0, 0.0, 0.0 );
	float3 dipB = float3( 0.0, 0.0, 0.0 );

	for( uint chunk = 0u; chunk < numBins; chunk += 256u )
	{
		const uint b = chunk + tid;
		const float3 f = ( b < numBins ) ? t_BinFlux[binBase + b].xyz : float3( 0.0, 0.0, 0.0 );
		const float3 w = ( b < numBins ) ? t_BinDirs[b].xyz : float3( 0.0, 0.0, 1.0 );
		gs_BinFlux[tid] = f;
		gs_BinDir[tid] = w;
		if( needDipoles && b < numBins )
		{
			dipR += w * f.x;
			dipG += w * f.y;
			dipB += w * f.z;
		}
		GroupMemoryBarrierWithGroupSync();

		const uint count = min( 256u, numBins - chunk );
		for( uint k = 0u; k < count; k++ )
		{
			const float ndotl = dot( dir, gs_BinDir[k] );
			if( ndotl > 0.0 )
			{
				irrad += gs_BinFlux[k] * ndotl;
			}
		}
		GroupMemoryBarrierWithGroupSync();
	}

	if( needDipoles )
	{
		// Reuse gs_BinFlux[256] for parallel tree reduction of R, G, B dipoles; store results in gs_BinDir[0..2].
		for( uint ch = 0u; ch < 3u; ch++ )
		{
			gs_BinFlux[tid] = ( ch == 0u ) ? dipR : ( ( ch == 1u ) ? dipG : dipB );
			GroupMemoryBarrierWithGroupSync();
			[unroll]
			for( uint stride = 128u; stride > 0u; stride >>= 1u )
			{
				if( tid < stride )
				{
					gs_BinFlux[tid] += gs_BinFlux[tid + stride];
				}
				GroupMemoryBarrierWithGroupSync();
			}
			if( tid == 0u )
			{
				gs_BinDir[ch] = gs_BinFlux[0];
			}
			GroupMemoryBarrierWithGroupSync();
		}
	}

	const float invPi = 1.0 / 3.14159265358979323846;
	const float invTwoPi = 1.0 / ( 2.0 * 3.14159265358979323846 );
	irrad *= invPi;

	if( ( storeBounce0 || addBounce0 ) && pc.dims.w != 0xFFFFFFFFu )
	{
		const uint slot = pc.dims.w + p;
		const uint b0 = slot * LIGHTGRID_BOUNCE0_FLOATS;
		const uint tOff = b0 + tid * 3u;
		if( storeBounce0 )
		{
			u_Bounce0[tOff + 0u] = irrad.x;
			u_Bounce0[tOff + 1u] = irrad.y;
			u_Bounce0[tOff + 2u] = irrad.z;
			if( tid == 0u )
			{
				const uint dOff = b0 + LIGHTGRID_BOUNCE0_TILE_FLOATS;
				const float3 d0 = gs_BinDir[0];
				const float3 d1 = gs_BinDir[1];
				const float3 d2 = gs_BinDir[2];
				u_Bounce0[dOff + 0u] = d0.x;
				u_Bounce0[dOff + 1u] = d0.y;
				u_Bounce0[dOff + 2u] = d0.z;
				u_Bounce0[dOff + 3u] = d1.x;
				u_Bounce0[dOff + 4u] = d1.y;
				u_Bounce0[dOff + 5u] = d1.z;
				u_Bounce0[dOff + 6u] = d2.x;
				u_Bounce0[dOff + 7u] = d2.y;
				u_Bounce0[dOff + 8u] = d2.z;
			}
		}
		else
		{
			// addBounce0: strictly read-only on u_Bounce0 so later bounces read original bounce-0 values.
			irrad.x += u_Bounce0[tOff + 0u];
			irrad.y += u_Bounce0[tOff + 1u];
			irrad.z += u_Bounce0[tOff + 2u];
			if( applyDirGain && tid == 0u )
			{
				const uint dOff = b0 + LIGHTGRID_BOUNCE0_TILE_FLOATS;
				gs_BinDir[0] += float3( u_Bounce0[dOff + 0u], u_Bounce0[dOff + 1u], u_Bounce0[dOff + 2u] );
				gs_BinDir[1] += float3( u_Bounce0[dOff + 3u], u_Bounce0[dOff + 4u], u_Bounce0[dOff + 5u] );
				gs_BinDir[2] += float3( u_Bounce0[dOff + 6u], u_Bounce0[dOff + 7u], u_Bounce0[dOff + 8u] );
			}
			if( applyDirGain )
			{
				GroupMemoryBarrierWithGroupSync();
			}
		}
	}

	if( applyDirGain )
	{
		const float gain = pc.parms.y - 1.0;
		const float e0 = dot( gs_BinDir[0], dir ) * invTwoPi;
		const float e1 = dot( gs_BinDir[1], dir ) * invTwoPi;
		const float e2 = dot( gs_BinDir[2], dir ) * invTwoPi;
		if( e0 < 0.0 ) { irrad.x += gain * e0; }
		if( e1 < 0.0 ) { irrad.y += gain * e1; }
		if( e2 < 0.0 ) { irrad.z += gain * e2; }
	}

	const float vf = pc.parms.z;
	const float3 outColor = max( float3( vf, vf, vf ), irrad );

	// Stage 256 * 3 = 768 packed 16-bit half-floats in integer LDS (zero float bit-punning / FTZ risk),
	// then write 384 coalesced uint32 words to u_Tiles[(tileOutBase + p) * 384 + wIdx].
	gs_StagedHalfs[tid * 3u + 0u] = RB_F32toF16_Sat( outColor.x );
	gs_StagedHalfs[tid * 3u + 1u] = RB_F32toF16_Sat( outColor.y );
	gs_StagedHalfs[tid * 3u + 2u] = RB_F32toF16_Sat( outColor.z );
	GroupMemoryBarrierWithGroupSync();

	const uint tileBase = ( pc.dims.z + p ) * LIGHTGRID_TILE_UINTS;
	{
		const uint lo = gs_StagedHalfs[tid * 2u + 0u];
		const uint hi = gs_StagedHalfs[tid * 2u + 1u];
		u_Tiles[tileBase + tid] = lo | ( hi << 16u );
	}
	if( tid < 128u )
	{
		const uint wIdx = 256u + tid;
		const uint lo = gs_StagedHalfs[wIdx * 2u + 0u];
		const uint hi = gs_StagedHalfs[wIdx * 2u + 1u];
		u_Tiles[tileBase + wIdx] = lo | ( hi << 16u );
	}
}
