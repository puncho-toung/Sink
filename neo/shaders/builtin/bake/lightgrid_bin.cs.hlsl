// lightgrid_bin.cs.hlsl - GPU cosine-sum bin accumulation for bakeLightGrids rays.
// One thread per (cosine bin 0..6143, probe): reads resolved FP16 face texels belonging to that bin
// (pre-sorted into contiguous slices by R_RayBakeSetupCosineProject in exact CPU addition order),
// scrubs any non-finite FP16 channel to 0 (matching CPU R_RayBakeTrace and counting RB_COUNT_NONFINITE),
// clamps against lowest (0.0 on bounce 0 / rayNoShortcut, -3.4e38 on later shortcut bounces), and writes
// float4(binFlux, 0) for lightgrid_tile.cs.hlsl.

#include "raybake.inc.hlsl"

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

StructuredBuffer<uint2>			t_Faces			: register( t0 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<uint2>			t_BinMeta		: register( t1 VK_DESCRIPTOR_SET( 0 ) );		// x firstSample, y sampleCount
StructuredBuffer<uint2>			t_BinSamples	: register( t2 VK_DESCRIPTOR_SET( 0 ) );		// x faceTexel, y asuint(texelArea)
RWStructuredBuffer<float4>		u_BinFlux		: register( u0 VK_DESCRIPTOR_SET( 0 ) );
RWStructuredBuffer<uint>		u_Counters		: register( u1 VK_DESCRIPTOR_SET( 0 ) );

[numthreads( 64, 1, 1 )]
void main( uint3 groupId : SV_GroupID, uint3 threadId : SV_GroupThreadID )
{
	const uint probe = groupId.y;
	const uint bin = groupId.x * 64u + threadId.x;
	if( probe >= pc.dims.x || bin >= pc.flags.z )
	{
		return;
	}

	const uint2 meta = t_BinMeta[bin];
	const uint faceBase = probe * pc.dims.y;
	const float lowest = pc.parms.x;
	float3 flux = float3( 0.0, 0.0, 0.0 );
	uint badCount = 0u;

	for( uint i = 0u; i < meta.y; i++ )
	{
		const uint2 samp = t_BinSamples[meta.x + i];
		const uint2 packed = t_Faces[faceBase + samp.x];
		uint r16 = packed.x & 0xFFFFu;
		uint g16 = packed.x >> 16u;
		uint b16 = packed.y & 0xFFFFu;
		if( ( r16 & 0x7C00u ) == 0x7C00u || ( g16 & 0x7C00u ) == 0x7C00u || ( b16 & 0x7C00u ) == 0x7C00u )
		{
			r16 = 0u;
			g16 = 0u;
			b16 = 0u;
			badCount++;
		}
		const float3 rad = max( float3( lowest, lowest, lowest ), float3( f16tof32( r16 ), f16tof32( g16 ), f16tof32( b16 ) ) );
		flux += rad * asfloat( samp.y );
	}

	if( badCount > 0u )
	{
		InterlockedAdd( u_Counters[RB_COUNT_NONFINITE], badCount );
	}

	u_BinFlux[probe * pc.flags.z + bin] = float4( flux, 0.0 );
}
