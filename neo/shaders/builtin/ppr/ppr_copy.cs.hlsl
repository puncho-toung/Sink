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

// ppr_copy.cs.hlsl - WP-PPR1 ( Wave 3C ): copy & scrub full-res SsrFrameTexture into 1x _pprPrevColor

#include "vulkan.hlsli"

// *INDENT-OFF*
struct PprCopyConstants
{
	int4	viewOriginSize;		// xy = view top-left in source frame, zw = view width, height
	float4	parms;				// x = ceiling ( 256.0 ), yzw = 0
};
VK_PUSH_CONSTANT ConstantBuffer<PprCopyConstants> g_Copy : register( b0 );

Texture2D<float4> t_Source : register( t0 );
Texture2D<float> t_Depth0 : register( t1 );
VK_IMAGE_FORMAT( "rgba16f" ) RWTexture2D<float4> u_Dest : register( u0 );
// *INDENT-ON*

float PprScrub( float v, float ceiling )
{
	return ( asuint( v ) <= 0x7F800000u ) ? min( v, ceiling ) : 0.0;
}

[numthreads( 8, 8, 1 )]
void main( uint3 dispatchId : SV_DispatchThreadID )
{
	const int2 p = int2( dispatchId.xy );
	if( p.x >= g_Copy.viewOriginSize.z || p.y >= g_Copy.viewOriginSize.w )
	{
		return;
	}
	const float3 raw = t_Source.Load( int3( g_Copy.viewOriginSize.xy + p, 0 ) ).rgb;
	const float ceiling = g_Copy.parms.x;
	const float3 clean = float3( PprScrub( raw.r, ceiling ), PprScrub( raw.g, ceiling ), PprScrub( raw.b, ceiling ) );
	const float rawZ = t_Depth0.Load( int3( g_Copy.viewOriginSize.xy + p, 0 ) );
	const float prevZ = ( rawZ > 0.75 ) ? 0.0 : rawZ;
	u_Dest[ p ] = float4( clean, prevZ );
}
