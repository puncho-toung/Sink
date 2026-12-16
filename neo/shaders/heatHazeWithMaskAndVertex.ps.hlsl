/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "global_inc.hlsl"
#include "renderParmSet8.inc.hlsl"


// *INDENT-OFF*
Texture2D t_CurrentRender				: register( t0 VK_DESCRIPTOR_SET( 0 ) );
Texture2D t_NormalMap					: register( t1 VK_DESCRIPTOR_SET( 0 ) );
Texture2D t_Mask						: register( t2 VK_DESCRIPTOR_SET( 0 ) );
Texture3D<float> t_AvboitTransmittance	: register( t3 VK_DESCRIPTOR_SET( 0 ) );
Texture2D<float> t_Depth				: register( t4 VK_DESCRIPTOR_SET( 0 ) );

SamplerState LinearSampler : register( s0 VK_DESCRIPTOR_SET( 1 ) );
SamplerState MaterialSampler : register( s1 VK_DESCRIPTOR_SET( 1 ) );

struct PS_IN 
{
	float4 position		: SV_Position;
	float4 texcoord0	: TEXCOORD0_centroid;
	float4 texcoord1	: TEXCOORD1_centroid;
	float4 texcoord2	: TEXCOORD2_centroid;
	float4 color		: COLOR0;
};

struct PS_OUT
{
	float4 color : SV_Target0;
};
// *INDENT-ON*

void main( PS_IN fragment, out PS_OUT result )
{
	// load the distortion map
	float4 mask = t_Mask.Sample( MaterialSampler, fragment.texcoord0.xy );

	// kill the pixel if the distortion wound up being very small
	mask.xy *= fragment.color.xy;
	mask.xy -= 0.01f;
	clip( mask );

	// load the filtered normal map and convert to -1 to 1 range
	float4 bumpMap = ( t_NormalMap.Sample( MaterialSampler, fragment.texcoord1.xy ) * 2.0f ) - 1.0f;
	float2 localNormal = bumpMap.wy;
	localNormal *= mask.xy;

	// calculate the screen texcoord in the 0.0 to 1.0 range
	float2 screenTexCoord = vposToScreenPosTexCoord( fragment.position.xy );
	float2 distortion = localNormal * fragment.texcoord2.xy;
	if( pc.rpAlphaTest.x > 0.0f )
	{
		const float s = saturate( log( 1.0f + max( fragment.texcoord2.z, 0.0f ) * pc.rpAlphaTest.x ) * pc.rpAlphaTest.y ) * 64.0f;
		const float wCoord = ( max( s, 1.0f ) - 0.5f ) * ( 1.0f / 64.0f );
		const float trans = lerp( 1.0f, t_AvboitTransmittance.SampleLevel( LinearSampler, float3( saturate( screenTexCoord ) * pc.rpAlphaTest.zw, wCoord ), 0.0f ), saturate( s ) );
		distortion *= trans;
	}
	const float2 screenTexCoord0 = saturate( screenTexCoord );
	screenTexCoord += distortion;
	screenTexCoord = saturate( screenTexCoord );
	if( pc.rpEnableSkinning.y > 0.5f )
	{
		const int2 maxPx = max( int2( pc.rpWindowCoord.zw ) - int2( 1, 1 ), int2( 0, 0 ) );
		const int2 px1 = clamp( int2( screenTexCoord * pc.rpWindowCoord.zw ), int2( 0, 0 ), maxPx );
		const float tapDepth = t_Depth.Load( int3( px1, 0 ) );
#if ID_REVERSED_Z
		const float depthEps = clamp( fragment.position.z * fragment.position.z * 0.16f, 1e-7f, 1e-2f );
		if( tapDepth > fragment.position.z + depthEps )
#else
		const float invZ = max( 1.0f - fragment.position.z, 1e-4f );
		const float depthEps = clamp( invZ * invZ * 0.16f, 1e-7f, 1e-2f );
		if( tapDepth < fragment.position.z - depthEps )
#endif
		{
			screenTexCoord = screenTexCoord0;
		}
	}

	result.color = ( t_CurrentRender.Sample( LinearSampler, screenTexCoord ) );
}
