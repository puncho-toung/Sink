/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2026 Phillip Melnichenko

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 BFG Edition Source Code.  If not, see <http://www.gnu.org/licenses/>.

===========================================================================
*/

// gtao_depth.cs.hlsl - GTAO's depth levels ( GtaoPass.h ): the prepass depth as the distance in front of the eye, level 0
// a pixel, levels 1 to 4 each the weighted mean of four that leans to the farthest ( XeGTAO_PrefilterDepths16x16 and
// XeGTAO_DepthMIPFilter; the MIT notice is in gtao.inc.hlsl ). One thread a 2 x 2 of pixels, one group 16 x 16 pixels:
// the group's own memory carries levels 1 to 3 on to the next.
// A pixel the mask marks as casting no occlusion is written negative in level 0 and counted at the far distance above it.
// For quarter resolution ( GTAO_FLAG_SHADE ) it also writes _gtaoShade: the FARTHEST of each block of four pixels, a
// distance some pixel really has. Level 1 is a mean, and where a thing stands a little in front of a wall the mean lies
// in the air between them: a point shaded there drew a dark line along the thing's outline.

#include "vulkan.hlsli"
#include "builtin/SSAO/gtao.inc.hlsl"

// *INDENT-OFF*
Texture2D<float>	t_InputDepth	: register( t0 );	// _currentDepth: reversed-Z, zNear / distance, 0 the sky
Texture2D<float4>	t_Mask			: register( t1 );	// g over 0.5: casts no occlusion ( read only with GTAO_FLAG_MASK )
VK_IMAGE_FORMAT( "r16f" ) RWTexture2D<float>	u_Depth0	: register( u0 );
VK_IMAGE_FORMAT( "r16f" ) RWTexture2D<float>	u_Depth1	: register( u1 );
VK_IMAGE_FORMAT( "r16f" ) RWTexture2D<float>	u_Depth2	: register( u2 );
VK_IMAGE_FORMAT( "r16f" ) RWTexture2D<float>	u_Depth3	: register( u3 );
VK_IMAGE_FORMAT( "r16f" ) RWTexture2D<float>	u_Depth4	: register( u4 );
VK_IMAGE_FORMAT( "r16f" ) RWTexture2D<float>	u_Shade		: register( u5 );
// *INDENT-ON*

groupshared float g_scratchDepths[8][8];

float GtaoDistance( int2 pixel )
{
	const float deviceZ = t_InputDepth.Load( int3( pixel, 0 ) );
	return min( g_Gtao.depthParms.x / max( deviceZ, 1e-12 ), g_Gtao.depthParms.y );
}

float GtaoDepthMipFilter( float depth0, float depth1, float depth2, float depth3 )
{
	const float maxDepth = max( max( depth0, depth1 ), max( depth2, depth3 ) );

	// weight = saturate( ( maxDepth - depth ) * falloffMul + falloffAdd ), the main pass's falloff on 0.75 x its radius
	const float falloffAdd = g_Gtao.mipParms.y;
	const float falloffMul = -g_Gtao.mipParms.y / g_Gtao.mipParms.x;

	const float weight0 = saturate( ( maxDepth - depth0 ) * falloffMul + falloffAdd );
	const float weight1 = saturate( ( maxDepth - depth1 ) * falloffMul + falloffAdd );
	const float weight2 = saturate( ( maxDepth - depth2 ) * falloffMul + falloffAdd );
	const float weight3 = saturate( ( maxDepth - depth3 ) * falloffMul + falloffAdd );

	const float weightSum = weight0 + weight1 + weight2 + weight3;
	return ( weight0 * depth0 + weight1 * depth1 + weight2 * depth2 + weight3 * depth3 ) / weightSum;
}

[numthreads( 8, 8, 1 )]
void main( uint2 dispatchThreadID : SV_DispatchThreadID, uint2 groupThreadID : SV_GroupThreadID )
{
	// level 0
	const int2 baseCoord = int2( dispatchThreadID ) + g_Gtao.workParms.xy;
	const int2 pixCoord = baseCoord * 2;
	float depth0 = GtaoDistance( pixCoord + int2( 0, 0 ) );
	float depth1 = GtaoDistance( pixCoord + int2( 1, 0 ) );
	float depth2 = GtaoDistance( pixCoord + int2( 0, 1 ) );
	float depth3 = GtaoDistance( pixCoord + int2( 1, 1 ) );

	float4 cast = float4( 1.0, 1.0, 1.0, 1.0 );
	if( g_Gtao.countParms.z & GTAO_FLAG_MASK )
	{
		cast.x = ( t_Mask.Load( int3( pixCoord + int2( 0, 0 ), 0 ) ).g > 0.5 ) ? -1.0 : 1.0;
		cast.y = ( t_Mask.Load( int3( pixCoord + int2( 1, 0 ), 0 ) ).g > 0.5 ) ? -1.0 : 1.0;
		cast.z = ( t_Mask.Load( int3( pixCoord + int2( 0, 1 ), 0 ) ).g > 0.5 ) ? -1.0 : 1.0;
		cast.w = ( t_Mask.Load( int3( pixCoord + int2( 1, 1 ), 0 ) ).g > 0.5 ) ? -1.0 : 1.0;
	}

	u_Depth0[ pixCoord + int2( 0, 0 ) ] = depth0 * cast.x;
	u_Depth0[ pixCoord + int2( 1, 0 ) ] = depth1 * cast.y;
	u_Depth0[ pixCoord + int2( 0, 1 ) ] = depth2 * cast.z;
	u_Depth0[ pixCoord + int2( 1, 1 ) ] = depth3 * cast.w;

	if( g_Gtao.countParms.z & GTAO_FLAG_SHADE )
	{
		u_Shade[ baseCoord ] = max( max( depth0, depth1 ), max( depth2, depth3 ) );
	}

	// what casts nothing stands at the far distance for the levels above
	depth0 = ( cast.x < 0.0 ) ? g_Gtao.depthParms.y : depth0;
	depth1 = ( cast.y < 0.0 ) ? g_Gtao.depthParms.y : depth1;
	depth2 = ( cast.z < 0.0 ) ? g_Gtao.depthParms.y : depth2;
	depth3 = ( cast.w < 0.0 ) ? g_Gtao.depthParms.y : depth3;

	// level 1
	const float dm1 = GtaoDepthMipFilter( depth0, depth1, depth2, depth3 );
	u_Depth1[ baseCoord ] = dm1;
	g_scratchDepths[ groupThreadID.x ][ groupThreadID.y ] = dm1;

	GroupMemoryBarrierWithGroupSync();

	// level 2
	[branch]
	if( all( ( groupThreadID.xy % 2u ) == 0u ) )
	{
		const float inTL = g_scratchDepths[groupThreadID.x + 0][groupThreadID.y + 0];
		const float inTR = g_scratchDepths[groupThreadID.x + 1][groupThreadID.y + 0];
		const float inBL = g_scratchDepths[groupThreadID.x + 0][groupThreadID.y + 1];
		const float inBR = g_scratchDepths[groupThreadID.x + 1][groupThreadID.y + 1];

		const float dm2 = GtaoDepthMipFilter( inTL, inTR, inBL, inBR );
		u_Depth2[ baseCoord / 2 ] = dm2;
		g_scratchDepths[ groupThreadID.x ][ groupThreadID.y ] = dm2;
	}

	GroupMemoryBarrierWithGroupSync();

	// level 3
	[branch]
	if( all( ( groupThreadID.xy % 4u ) == 0u ) )
	{
		const float inTL = g_scratchDepths[groupThreadID.x + 0][groupThreadID.y + 0];
		const float inTR = g_scratchDepths[groupThreadID.x + 2][groupThreadID.y + 0];
		const float inBL = g_scratchDepths[groupThreadID.x + 0][groupThreadID.y + 2];
		const float inBR = g_scratchDepths[groupThreadID.x + 2][groupThreadID.y + 2];

		const float dm3 = GtaoDepthMipFilter( inTL, inTR, inBL, inBR );
		u_Depth3[ baseCoord / 4 ] = dm3;
		g_scratchDepths[ groupThreadID.x ][ groupThreadID.y ] = dm3;
	}

	GroupMemoryBarrierWithGroupSync();

	// level 4
	[branch]
	if( all( ( groupThreadID.xy % 8u ) == 0u ) )
	{
		const float inTL = g_scratchDepths[groupThreadID.x + 0][groupThreadID.y + 0];
		const float inTR = g_scratchDepths[groupThreadID.x + 4][groupThreadID.y + 0];
		const float inBL = g_scratchDepths[groupThreadID.x + 0][groupThreadID.y + 4];
		const float inBR = g_scratchDepths[groupThreadID.x + 4][groupThreadID.y + 4];

		const float dm4 = GtaoDepthMipFilter( inTL, inTR, inBL, inBR );
		u_Depth4[ baseCoord / 8 ] = dm4;
	}
}
