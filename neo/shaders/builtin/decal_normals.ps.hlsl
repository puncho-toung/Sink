/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2025 Robert Beckebans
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

// decal_normals.ps.hlsl - WP-DEC1 ( Wave 3A / H5 ): the program a material with the keyword "decalNormals" stamps into
// _currentNormals after the G-buffer is filled and before GTAO and SSR read it. It runs on the gbuffer vertex program,
// so it reads the same parameters ( renderParmSet3 ) and the same vertex stage output as gbuffer.ps.hlsl.
//   rgb  the decal's world normal: the bump map through the tangent-space basis the vertex stage already carries in
//        texcoord2..4, or the surface's own geometric normal when the material has no bump map;
//   a    the stamp's coverage, and in DECAL_ROUGHNESS_RMW the surface's roughness with the decal's own blended in.
// The plain form ( DECAL_ROUGHNESS_RMW == 0 ) is drawn with GLS_ALPHAMASK and SRC_ALPHA/ONE_MINUS_SRC_ALPHA, so the colour
// is blended by the decal's alpha and the surface keeps its roughness. The RMW form reads the pixel it is about to
// overwrite ( t_PrevNormals ) and writes the blend itself, so one decal can leave a neighbour's stamp intact.
// The parms ride in pc.rpSpecularMatrixS, which the gbuffer vertex program does not read:
//   .x strength ( r_decalNormalsStrength ), .y the material's roughness, .z has a bump map, .w the alpha cutoff.

#include "global_inc.hlsl"
#include "renderParmSet3.inc.hlsl"

// *INDENT-OFF*
Texture2D t_NormalMap			: register( t0 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_MaskMap				: register( t1 VK_DESCRIPTOR_SET( 1 ) );
#if DECAL_ROUGHNESS_RMW
Texture2D<float4> t_PrevNormals	: register( t2 VK_DESCRIPTOR_SET( 1 ) );
#endif
SamplerState s_Normal			: register( s0 VK_DESCRIPTOR_SET( 2 ) );
SamplerState s_Mask				: register( s1 VK_DESCRIPTOR_SET( 2 ) );

// the gbuffer vertex program's output ( gbuffer.vs.hlsl )
struct PS_IN
{
	float4 position		: SV_Position;
	float3 texcoord0	: TEXCOORD0_centroid;
	float3 texcoord1	: TEXCOORD1_centroid;	// WP-RR11: must match gbuffer.vs.hlsl SPIR-V stage interface
	float3 texcoord2	: TEXCOORD2_centroid;
	float3 texcoord3	: TEXCOORD3_centroid;
	float3 texcoord4	: TEXCOORD4_centroid;
	float4 color		: COLOR0;
};

struct PS_OUT
{
	float4 color : SV_Target0;
};
// *INDENT-ON*

void main( PS_IN fragment, bool isFrontFace : SV_IsFrontFace, out PS_OUT result )
{
	float2 uv = fragment.texcoord0.xy;

	// PSX affine texture mapping
	if( pc.rpPSXDistortions.z > 0.0 )
	{
		uv /= fragment.texcoord0.z;
	}

	// the stamp's coverage: the mask map's alpha, the surface's own vertex alpha, and the global strength
	const float maskA = t_MaskMap.Sample( s_Mask, uv ).a;
	const float alpha = saturate( maskA * fragment.color.a * pc.rpSpecularMatrixS.x );
	if( alpha <= pc.rpSpecularMatrixS.w )
	{
		discard;
	}

	// the surface's geometric normal: the third row of the tangent-space basis the vertex stage hands over
	float3 geomN = float3( fragment.texcoord2.z, fragment.texcoord3.z, fragment.texcoord4.z );
	const float geomLen2 = dot( geomN, geomN );
	geomN = ( geomLen2 > 1e-12 ) ? ( geomN * rsqrt( geomLen2 ) ) : float3( 0.0f, 0.0f, 1.0f );

	// WP-RR1 (C-03): two-sided normal-axis orientation (Doom 3 CW-front with FrontCounterClockwise=true + GLS_MIRROR_VIEW)
	const bool twoSided = ( pc.rpSpecularMatrixT.x > 0.5 );
	const bool isMirror = ( pc.rpSpecularMatrixT.y > 0.5 );
	const bool flipBack = twoSided && ( isMirror ? !isFrontFace : isFrontFace );
	if( flipBack )
	{
		geomN = -geomN;
	}

	float3 decalN = geomN;
	if( pc.rpSpecularMatrixS.z > 0.5 )
	{
		float4 bump = t_NormalMap.Sample( s_Normal, uv ) * 2.0f - 1.0f;

		float3 localN = float3( bump.wy, 0.0f );
		localN.z = sqrt( max( 1.0f - dot( localN.xy, localN.xy ), 0.0f ) );
		if( flipBack )
		{
			localN.z = -localN.z;
		}

		// rotate the decal's normal into world space
		decalN.x = dot3( localN, fragment.texcoord2 );
		decalN.y = dot3( localN, fragment.texcoord3 );
		decalN.z = dot3( localN, fragment.texcoord4 );
		const float dn2 = dot( decalN, decalN );
		decalN = ( dn2 > 1e-12 ) ? ( decalN * rsqrt( dn2 ) ) : geomN;
	}

#if !DECAL_ROUGHNESS_RMW
	// normal-only: the blend state does the rest, and the surface keeps its own roughness
	result.color = float4( decalN * 0.5f + 0.5f, alpha );
#else
	// read-modify-write: blend with whatever the G-buffer, or an earlier decal, already left here
	const float4 dst = t_PrevNormals.Load( int3( int2( fragment.position.xy ), 0 ) );
	if( dot( dst.rgb, dst.rgb ) < 1e-6 )
	{
		discard;
	}

	float3 dstN = dst.rgb * 2.0f - 1.0f;
	const float dstLen2 = dot( dstN, dstN );
	dstN = ( dstLen2 > 1e-6 ) ? ( dstN * rsqrt( dstLen2 ) ) : decalN;

	float3 outN = ( pc.rpSpecularMatrixS.z > 0.5 ) ? lerp( dstN, decalN, alpha ) : dstN;
	const float outLen2 = dot( outN, outN );
	outN = ( outLen2 > 1e-8 ) ? ( outN * rsqrt( outLen2 ) ) : dstN;

	// alpha >= 1.75 marks an MF_PPR planar-reflection surface storing ( 2 + roughness ) with FP16 complement-blend margin; preserve that tag while blending roughness
	const float outA = ( dst.a >= 1.75 ) ? ( 2.0f + lerp( max( dst.a - 2.0f, 0.0f ), pc.rpSpecularMatrixS.y, alpha ) ) : lerp( dst.a, pc.rpSpecularMatrixS.y, alpha );
	result.color = float4( outN * 0.5f + 0.5f, outA );
#endif
}
