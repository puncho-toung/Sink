// froxel_columns.cs.hlsl - the froxel columns ( track V, package V3 ): for each column of the view's grid, the farthest
// distance along the view axis of the surfaces its pixels show. The inject skips the froxels that lie beyond the reach of
// a column and its neighbours ( r_volumetricFogSkip ): no pixel's lookup reads them.
//
// The depth is the one the apply reads ( the Hi-Z pyramid's mip 0, or the depth image where the pyramid is off ), with
// the apply's conversion to a distance. A pixel that shows sky reaches without bound: the apply fogs it as infinitely
// far ( the sky mask, D52 ); so does a pixel that shows no surface. One thread group per column: its threads share the
// column's pixels and take the largest distance together.

#include "vulkan.hlsli"
#include "builtin/volumetrics/froxel_grid.inc.hlsl"

#ifndef PASS
#define PASS 0
#endif

#if PASS == 0
// *INDENT-OFF*
Texture2D<float> t_SceneDepth : register( t0 );
Texture2D<float> t_SkyMask : register( t1 );
VK_IMAGE_FORMAT( "rgba32f" ) RWTexture2D<float4> u_Columns : register( u0 );
// *INDENT-ON*

groupshared float s_Farthest[64];

[numthreads( 8, 8, 1 )]
void main( uint3 groupId : SV_GroupID, uint threadIndex : SV_GroupIndex )
{
	const uint side = uint( froxel.skipParms.y );
	const uint2 viewSize = uint2( froxel.skipParms.zw );
	float farthest = 0.0;
	for( uint i = threadIndex; i < side * side; i += 64 )
	{
		const uint2 inView = groupId.xy * side + uint2( i % side, i / side );
		if( all( inView < viewSize ) )
		{
			const int3 pixel = int3( int2( inView ) + int2( froxel.pixelParms.zw ), 0 );
			const float depth = t_SceneDepth.Load( pixel );
			const float denominator = depth + froxel.pixelParms.y;
			float distance = ( denominator * froxel.pixelParms.x > 0.0 ) ? froxel.pixelParms.x / denominator : 1e30;
			if( t_SkyMask.Load( pixel ) > 0.5 )
			{
				distance = 1e30;
			}
			farthest = max( farthest, distance );
		}
	}
	s_Farthest[ threadIndex ] = farthest;
	GroupMemoryBarrierWithGroupSync();
	for( uint stride = 32; stride > 0; stride >>= 1 )
	{
		if( threadIndex < stride )
		{
			s_Farthest[ threadIndex ] = max( s_Farthest[ threadIndex ], s_Farthest[ threadIndex + stride ] );
		}
		GroupMemoryBarrierWithGroupSync();
	}
	if( threadIndex == 0 )
	{
		u_Columns[ groupId.xy ] = float4( s_Farthest[0], s_Farthest[0], s_Farthest[0], 0.0 );
	}
}
#elif PASS == 1
// *INDENT-OFF*
Texture2D<float4> t_ColumnsIn : register( t0 );
VK_IMAGE_FORMAT( "rgba32f" ) RWTexture2D<float4> u_ColumnsOut : register( u0 );
// *INDENT-ON*

groupshared float s_Row[128];

[numthreads( 64, 1, 1 )]
void main( uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex )
{
	const uint2 gridDim = uint2( froxel.gridSize.xy );
	if( groupId.y >= gridDim.y || gridDim.x == 0u )
	{
		return;
	}
	const int maxX = int( gridDim.x ) - 1;
	const int baseX = int( groupId.x ) * 64 - 32;
	const int rowY = int( groupId.y );
	const int tid = int( groupIndex );

	s_Row[tid] = t_ColumnsIn.Load( int3( clamp( baseX + tid, 0, maxX ), rowY, 0 ) ).r;
	s_Row[tid + 64] = t_ColumnsIn.Load( int3( clamp( baseX + tid + 64, 0, maxX ), rowY, 0 ) ).r;
	GroupMemoryBarrierWithGroupSync();

	const int colX = int( groupId.x ) * 64 + tid;
	if( colX < int( gridDim.x ) )
	{
		const float nearMax = max( s_Row[tid + 31], max( s_Row[tid + 32], s_Row[tid + 33] ) );
		float wideMax = nearMax;
		if( froxel.skipParms.x > 1.5 )
		{
			[unroll]
			for( int d = 0; d <= 64; ++d )
			{
				wideMax = max( wideMax, s_Row[tid + d] );
			}
		}
		u_ColumnsOut[ int2( colX, rowY ) ] = float4( s_Row[tid + 32], wideMax, nearMax, 0.0 );
	}
}
#else
// *INDENT-OFF*
Texture2D<float4> t_ColumnsIn : register( t0 );
VK_IMAGE_FORMAT( "rgba32f" ) RWTexture2D<float4> u_ColumnsOut : register( u0 );
// *INDENT-ON*

groupshared float2 s_Col[128];

[numthreads( 1, 64, 1 )]
void main( uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex )
{
	const uint2 gridDim = uint2( froxel.gridSize.xy );
	if( groupId.x >= gridDim.x || gridDim.y == 0u )
	{
		return;
	}
	const int maxY = int( gridDim.y ) - 1;
	const int baseY = int( groupId.y ) * 64 - 32;
	const int colX = int( groupId.x );
	const int tid = int( groupIndex );

	s_Col[tid] = t_ColumnsIn.Load( int3( colX, clamp( baseY + tid, 0, maxY ), 0 ) ).gb;
	s_Col[tid + 64] = t_ColumnsIn.Load( int3( colX, clamp( baseY + tid + 64, 0, maxY ), 0 ) ).gb;
	GroupMemoryBarrierWithGroupSync();

	const int colY = int( groupId.y ) * 64 + tid;
	if( colY < int( gridDim.y ) )
	{
		const float selfRaw = t_ColumnsIn.Load( int3( colX, colY, 0 ) ).r;
		const float nearMax = max( s_Col[tid + 31].y, max( s_Col[tid + 32].y, s_Col[tid + 33].y ) );
		float wideMax = nearMax;
		if( froxel.skipParms.x > 1.5 )
		{
			[unroll]
			for( int d = 0; d <= 64; ++d )
			{
				wideMax = max( wideMax, s_Col[tid + d].x );
			}
		}
		const float primaryReach = ceil( FroxelSliceOfCurrent( nearMax ) - 0.5 ) + 1.0;
		const float reflReach = ( froxel.skipParms.x > 1.5 ) ? ( ceil( FroxelSliceOfCurrent( wideMax ) - 0.5 ) + 2.0 ) : primaryReach;
		u_ColumnsOut[ int2( colX, colY ) ] = float4( selfRaw, reflReach, primaryReach, 0.0 );
	}
}
#endif
