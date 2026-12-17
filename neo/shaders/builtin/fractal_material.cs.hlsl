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

#include "vulkan.hlsli"

struct FractalConstants
{
	int4	c_center;	// x = cxQ12, y = cyQ12, z = centerXQ12, w = centerYQ12
	uint4	params;		// x = halfSpanQ12, y = side, z = limit, w = mode + 2 * palette
};

cbuffer c_Fractal : register( b0 )
{
	FractalConstants g_Fractal;
};

VK_IMAGE_FORMAT( "rgba8" ) RWTexture2D<float4> u_output : register( u0 );

static const uint3 EMBER_STOPS[7] =
{
	uint3( 15u, 2u, 66u ),
	uint3( 191u, 41u, 12u ),
	uint3( 222u, 99u, 11u ),
	uint3( 229u, 208u, 14u ),
	uint3( 255u, 255u, 255u ),
	uint3( 102u, 173u, 183u ),
	uint3( 14u, 29u, 104u )
};

[numthreads( 8, 8, 1 )]
void main( uint3 dispatchThreadId : SV_DispatchThreadID )
{
	uint N = g_Fractal.params.y;
	if( dispatchThreadId.x >= N || dispatchThreadId.y >= N )
	{
		return;
	}

	const float inv4096 = 1.0f / 4096.0f;
	float2 center = float2( g_Fractal.c_center.zw ) * inv4096;
	float2 cConst = float2( g_Fractal.c_center.xy ) * inv4096;
	float H = float( g_Fractal.params.x ) * inv4096;

	float invN = 1.0f / float( N );
	int x = int( dispatchThreadId.x );
	int y = int( dispatchThreadId.y );
	int iN = int( N );

	precise float px = center.x + H * ( float( 2 * x + 1 - iN ) * invN );
	precise float py = center.y + H * ( float( iN - 2 * y - 1 ) * invN );
	precise float2 p = float2( px, py );

	uint limit = g_Fractal.params.z;
	uint flags = g_Fractal.params.w;
	uint mode = flags & 1u;
	uint palette = ( flags >> 1u ) & 1u;

	precise float2 z = ( mode == 0u ) ? p : float2( 0.0f, 0.0f );
	precise float2 k = ( mode == 0u ) ? cConst : p;

	bool escaped = false;
	uint escapeN = 0u;

	if( ( z.x * z.x + z.y * z.y ) > 4.0f )
	{
		escaped = true;
		escapeN = 0u;
	}
	else
	{
		[loop]
		for( uint n = 1u; n <= limit; n++ )
		{
			precise float x0 = z.x;
			precise float y0 = z.y;
			precise float nx = x0 * x0 - y0 * y0 + k.x;
			precise float ny = 2.0f * x0 * y0 + k.y;
			z = float2( nx, ny );
			if( ( z.x * z.x + z.y * z.y ) > 4.0f )
			{
				escaped = true;
				escapeN = n;
				break;
			}
		}
	}

	uint3 rgb8 = uint3( 0u, 0u, 0u );
	if( palette == 0u )
	{
		if( escaped )
		{
			uint j = ( escapeN / 20u ) % 7u;
			uint w = escapeN % 20u;
			uint3 c0 = EMBER_STOPS[j];
			uint3 c1 = EMBER_STOPS[( j + 1u ) % 7u];
			rgb8 = ( ( 20u - w ) * c0 + w * c1 ) / 20u;
		}
	}
	else
	{
		if( !escaped )
		{
			rgb8 = uint3( 255u, 192u, 0u );
		}
	}

	u_output[dispatchThreadId.xy] = float4( float3( rgb8 ) * ( 1.0f / 255.0f ), 1.0f );
}
