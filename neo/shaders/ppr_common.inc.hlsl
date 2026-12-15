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

// ppr_common.inc.hlsl - WP-PPR0..2 ( Wave 3C ): shared constants, 8K-safe 32-bit offset packing,
// HDR-safe YCoCg anti-bleeding, and CPU-mirrored PprPlaneGPU layout ( 96 B, 16-byte aligned ).

#ifndef PPR_COMMON_INC_HLSL
#define PPR_COMMON_INC_HLSL

#define PPR_CLEAR_VALUE			0xFFFFFFFFu
#define PPR_MAX_PLANES			8
#define PPR_OFFSET_RANGE_X		4320.0
#define PPR_OFFSET_MAX_Y		8190.0

struct PprPlaneGPU
{
	float4	plane;			// xyz = unit normal ( renderOrigin-relative ), w = d ( dot( n, x ) + d = 0 )
	float4	centerAndExtU;	// xyz = cluster center ( renderOrigin-relative ), w = halfExtentU
	float4	axisUAndExtV;	// xyz = unit axis U, w = halfExtentV
	float4	axisVAndPad;	// xyz = unit axis V, w = 0
	int4	scissor;		// top-down pixel rect [ x1, y1, x2, y2 ] inclusive in view coords
	uint4	meta;			// x = occluderMask, y = atlasOffset, z = atlasStride, w = flags
};

struct PprTransDataGPU
{
	PprPlaneGPU	planes[ PPR_MAX_PLANES ];	// 8 * 96 = 768 B
	float4		worldFromClip[ 4 ];			// 64 B
	float4		clipFromWorld[ 4 ];			// 64 B
	float4		colorUvParms;				// 16 B: xy = 1 / srcTexSize, zw = vpOrigin / srcTexSize
	float4		pprParms;					// 16 B: x = cutoff, y = fadeWidth, z = edgeFade, w = perturbScale
};

uint PPR_BasisIndex( const float2 offset )
{
	if( abs( offset.x ) >= abs( offset.y ) )
	{
		return ( offset.x >= 0.0 ) ? 0u : 1u;
	}
	return ( offset.y >= 0.0 ) ? 2u : 3u;
}

// Involutory orthonormal transforms: M == M^-1, always placing dominant component >= 0 into .y
float2 PPR_ToBasis( const uint basis, const float2 v )
{
	if( basis == 0u )
	{
		return float2( v.y, v.x );
	}
	if( basis == 1u )
	{
		return float2( -v.y, -v.x );
	}
	if( basis == 2u )
	{
		return v;
	}
	return -v;
}

float2 PPR_FromBasis( const uint basis, const float2 v )
{
	return PPR_ToBasis( basis & 3u, v );
}

// 8K-safe 32-bit packing ( <= 0.24 px error, exact (0,0), covers full 7680x4320 diagonal ):
//   [31:19] Y-int ( 13 bits unsigned, 0..8190; 8191 reserved so PPR_CLEAR_VALUE is never emitted )
//   [18:2]  17-bit base-9 payload: xWholeU * 9 + ( fyQ * 3 + fxQ ), xWholeU in 0..8640 ( -4320..+4320 )
//   [1:0]   basis ( 2 bits )
uint PPR_EncodeOffset( const float2 offset )
{
	const uint basis = PPR_BasisIndex( offset );
	const float2 wholeRaw = floor( offset + 0.5 );
	const float2 fractRaw = offset - wholeRaw;

	const float2 wholeB = PPR_ToBasis( basis, wholeRaw );
	const float2 fractB = PPR_ToBasis( basis, fractRaw );
	if( wholeB.y < 0.0 || wholeB.y > PPR_OFFSET_MAX_Y || abs( wholeB.x ) > PPR_OFFSET_RANGE_X )
	{
		return PPR_CLEAR_VALUE;
	}

	const uint yWholeU = uint( wholeB.y );
	const uint xWholeU = uint( wholeB.x + PPR_OFFSET_RANGE_X );
	const uint fxQ = min( uint( floor( saturate( fractB.x + 0.5 ) * 3.0 ) ), 2u );
	const uint fyQ = min( uint( floor( saturate( fractB.y + 0.5 ) * 3.0 ) ), 2u );

	const uint pay = xWholeU * 9u + ( fyQ * 3u + fxQ );
	return ( yWholeU << 19u ) | ( pay << 2u ) | basis;
}

void PPR_DecodeOffset( const uint packed, out float2 wholeOut, out float2 fractOut, out uint basisOut )
{
	wholeOut = float2( 0.0, 0.0 );
	fractOut = float2( 0.0, 0.0 );
	basisOut = 0u;
	if( packed == PPR_CLEAR_VALUE )
	{
		return;
	}
	basisOut = packed & 3u;
	const uint pay = ( packed >> 2u ) & 0x1FFFFu;
	const uint yWholeU = ( packed >> 19u ) & 0x1FFFu;

	const uint xWholeU = pay / 9u;
	const uint fQ = pay - xWholeU * 9u;
	const uint fxQ = fQ % 3u;
	const uint fyQ = fQ / 3u;

	wholeOut = float2( float( int( xWholeU ) - int( PPR_OFFSET_RANGE_X ) ), float( yWholeU ) );
	fractOut = float2( ( float( fxQ ) + 0.5 ) / 3.0 - 0.5, ( float( fyQ ) + 0.5 ) / 3.0 - 0.5 );
}

float3 PPR_RgbToYCoCg( const float3 c )
{
	return float3(
		0.25 * c.r + 0.5 * c.g + 0.25 * c.b,
		0.5 * c.r - 0.5 * c.b,
		-0.25 * c.r + 0.5 * c.g - 0.25 * c.b
	);
}

float3 PPR_YCoCgToRgb( const float3 ycocg )
{
	return float3(
		ycocg.x + ycocg.y - ycocg.z,
		ycocg.x + ycocg.z,
		ycocg.x - ycocg.y - ycocg.z
	);
}

// HDR-safe scalar-Reinhard YCoCg anti-bleeding: prevents luma > 1 singularity on bright emissives
float3 PPR_FixColorBleeding( const float3 colorFiltered, const float3 colorUnfiltered )
{
	const float3 yf = PPR_RgbToYCoCg( max( colorFiltered, 0.0 ) );
	const float3 yu = PPR_RgbToYCoCg( max( colorUnfiltered, 0.0 ) );
	const float2 cgf = yf.yz / max( 1e-4, yf.x );
	const float2 cgu = yu.yz / max( 1e-4, yu.x );

	const float lf = yf.x / ( 1.0 + yf.x );
	const float lu = yu.x / ( 1.0 + yu.x );
	const float lumaMix = saturate( 3.0 * abs( lf - lu ) );
	const float chromaMix = saturate( 1.4 * length( cgf - cgu ) );

	const float lOut = min( lerp( lf, lu, lumaMix ), 256.0 / 257.0 );
	const float yOut = lOut / max( 1.0 - lOut, 1.0 / 257.0 );
	const float2 cgOut = lerp( cgf, cgu, chromaMix );
	return max( PPR_YCoCgToRgb( float3( yOut, cgOut * yOut ) ), 0.0 );
}

#endif // PPR_COMMON_INC_HLSL
