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
#include "renderParmSet4.inc.hlsl"
#if defined( USE_WOUND_CUTOUT ) && USE_WOUND_CUTOUT
#include "wound_cutout.inc.hlsl"
#endif


// *INDENT-OFF*
Texture2D	 t_BaseColor	: register( t0 VK_DESCRIPTOR_SET( 1 ) );
SamplerState s_Sampler		: register( s0 VK_DESCRIPTOR_SET( 2 ) );

// ---- WP-E1 ( Wave 2C ) + WP-SFX2: the emissive stage's mask: the material's own specular map, bound by the stage loop ----
#if defined( USE_EMISSIVE ) && USE_EMISSIVE
Texture2D t_EmissiveMask : register( t1 VK_DESCRIPTOR_SET( 1 ) );
#endif
// ---- END WP-E1 / WP-SFX2 ----

#if defined( USE_FROXEL_FOG ) && USE_FROXEL_FOG
	// the froxel fog permutation ( D33 ): bound by the stage loop after the fog view's apply ( V5, D20, D35 )
#define FROXEL_FOG_SET 3
#include "froxel_fog.inc.hlsl"
#endif
// ---- TRACK T ( WP-T1 ) ----
#if defined( USE_SOFT_PARTICLE ) && USE_SOFT_PARTICLE
#if defined( USE_FROXEL_FOG ) && USE_FROXEL_FOG
#define SOFT_PARTICLE_SET 4
#else
#define SOFT_PARTICLE_SET 3
#endif
#include "softparticle.inc.hlsl"
#endif
// ---- END TRACK T ----

struct PS_IN {
	float4 position		: SV_POSITION;
	float3 texcoord0	: TEXCOORD0_centroid;
	float4 color		: COLOR0;
#if defined( USE_WOUND_CUTOUT ) && USE_WOUND_CUTOUT
	float3 woundPos0	: TEXCOORD10;
	float3 woundPos1	: TEXCOORD11;
#endif
#if ( !defined( USE_GPU_SKINNING ) || !USE_GPU_SKINNING ) && ( !defined( USE_SRGB ) || !USE_SRGB )
	nointerpolation uint framePack : TEXCOORD2;
#endif
};

struct PS_OUT {
	float4 color : SV_Target0;
#if defined( USE_GLOW ) && USE_GLOW
	// WP-J21: the glow twin's second output, the glow mask: the stage's luminance with its alpha, blended as the colour is
	float4 glow : SV_Target1;
#endif
};
// *INDENT-ON*

void main( in PS_IN fragment, out PS_OUT result )
{
	float2 uv = fragment.texcoord0.xy;

	// PSX affine texture mapping
	if( pc.rpPSXDistortions.z > 0.0 )
	{
		uv /= fragment.texcoord0.z;
	}

#if defined( USE_EMISSIVE ) && USE_EMISSIVE
	// Hoist implicit derivatives BEFORE clip() so t_EmissiveMask.SampleGrad stays Vulkan 1.2 OpKill-safe.
	const float2 baseUvDx = ddx( uv );
	const float2 baseUvDy = ddy( uv );
	float2 sampleUV0 = uv;
#if ( !defined( USE_GPU_SKINNING ) || !USE_GPU_SKINNING ) && ( !defined( USE_SRGB ) || !USE_SRGB )
	float2 sampleUV1 = uv;
#endif
	float2 sampleDx = baseUvDx;
	float2 sampleDy = baseUvDy;
#endif

#if !defined( USE_SRGB ) || !USE_SRGB
	const uint sFlags = uint( pc.rpTexGen0Enabled.w + 0.5 );
#endif
	float4 texel0;
#if ( !defined( USE_GPU_SKINNING ) || !USE_GPU_SKINNING ) && ( !defined( USE_SRGB ) || !USE_SRGB )
	float4 texel1 = float4( 0.0, 0.0, 0.0, 0.0 );
	float spriteBlendFrac = 0.0;
	bool spriteActive = false;

	// WP-SFX1 (SFX-D5/D6): single-quad GPU flipbook decode gated strictly on bit 0 (NEVER > 0.5)
	if( ( sFlags & 1u ) != 0u )
	{
		spriteActive = true;
#if defined( USE_EMISSIVE ) && USE_EMISSIVE
		const float2 uvDx = baseUvDx;
		const float2 uvDy = baseUvDy;
#else
		const float2 uvDx = ddx( uv );
		const float2 uvDy = ddy( uv );
#endif
		const float2 grid = max( pc.rpTexGen0S.xy, float2( 1.0, 1.0 ) );
		const float2 invGrid = 1.0 / grid;
		const float2 cellDx = uvDx * invGrid;
		const float2 cellDy = uvDy * invGrid;
		// Mip-aware half-texel inset prevents adjacent cell bleed at every mip level
		uint texW = 1u;
		uint texH = 1u;
		t_BaseColor.GetDimensions( texW, texH );
		const float2 insetBase = 0.5 / max( float2( texW, texH ), float2( 1.0, 1.0 ) );
		const float mipScale = max( 1.0, max( length( cellDx / max( insetBase * 2.0, 1e-6 ) ),
											  length( cellDy / max( insetBase * 2.0, 1e-6 ) ) ) );
		const float2 inset = min( insetBase * mipScale, invGrid * 0.49 );

		uint f0, f1;
		if( ( sFlags & 2u ) != 0u )
		{
			f0 = fragment.framePack & 0xFFFu;
			f1 = ( fragment.framePack >> 12u ) & 0xFFFu;
			spriteBlendFrac = ( ( sFlags & 4u ) != 0u ) ? ( float( fragment.framePack >> 24u ) * ( 1.0 / 255.0 ) ) : 0.0;
		}
		else
		{
			const float cf = max( pc.rpTexGen0T.w, 0.0 );
			const uint total = max( uint( pc.rpTexGen0S.z + 0.5 ), 1u );
			const bool isLoop = ( pc.rpTexGen0S.w >= 0.5 );
			f0 = min( uint( floor( cf ) ), total - 1u );
			f1 = isLoop ? ( ( f0 + 1u ) % total ) : min( f0 + 1u, total - 1u );
			spriteBlendFrac = ( ( sFlags & 4u ) != 0u ) ? frac( cf ) : 0.0;
		}

		const uint gridX = max( uint( grid.x + 0.5 ), 1u );
		const float2 localUV = saturate( uv );
		const float2 cellUV0 = ( float2( f0 % gridX, f0 / gridX ) * invGrid ) + lerp( inset, invGrid - inset, localUV );
		const float2 cellUV1 = ( float2( f1 % gridX, f1 / gridX ) * invGrid ) + lerp( inset, invGrid - inset, localUV );
#if defined( USE_EMISSIVE ) && USE_EMISSIVE
		sampleUV0 = cellUV0;
		sampleUV1 = cellUV1;
		sampleDx = cellDx;
		sampleDy = cellDy;
#endif

		texel0 = t_BaseColor.SampleGrad( s_Sampler, cellUV0, cellDx, cellDy );
		[branch]
		if( spriteBlendFrac > 0.0 )
		{
			texel1 = t_BaseColor.SampleGrad( s_Sampler, cellUV1, cellDx, cellDy );
		}
	}
	else
#endif
	{
		texel0 = t_BaseColor.Sample( s_Sampler, uv );
	}

#if ( !defined( USE_GPU_SKINNING ) || !USE_GPU_SKINNING ) && ( !defined( USE_SRGB ) || !USE_SRGB )
	const float alpha = ( ( spriteActive && spriteBlendFrac > 0.0 ) ? lerp( texel0.a, texel1.a, spriteBlendFrac ) : texel0.a ) * fragment.color.a;
#else
	const float alpha = texel0.a * fragment.color.a;
#endif
#if defined( USE_ALPHA_TO_COVERAGE ) && USE_ALPHA_TO_COVERAGE
	const float alphaDeriv = max( fwidth( alpha ), 1.0 / 256.0 );
#endif
#if defined( USE_WOUND_CUTOUT ) && USE_WOUND_CUTOUT
	float unusedBloodMask;
	float unusedBloodRough;
	const float woundClip = WoundEvalFragment( fragment.woundPos0, fragment.woundPos1, asuint( pc.rpJointOffset.y ), s_Sampler, unusedBloodMask, unusedBloodRough );
	clip( woundClip );
#endif
#if defined( USE_ALPHA_TO_COVERAGE ) && USE_ALPHA_TO_COVERAGE
	// ---- TRACK J ( WP-J17 ): the multisampled prepass's alpha-tested stage with alpha to coverage: the alpha's distance from
	// the test's value in units of its own screen-space change, so the cut-out edge is about a pixel wide whatever the
	// texture's scale and mip, centred on the edge the plain test cuts. Its alpha then masks the samples written ( the
	// pipeline's alpha to coverage ), so N samples give N + 1 levels along the edge, and every later pass draws depth-equal
	// against them. The colour is the prepass's black, as the plain test writes for a stage whose colour is black ----
	// an alpha of 0 under a test above 0 covers nothing, as the plain test cuts it, even where the alpha does not change
	// over the pixel and the test is within half a step of 0 ( a fade's first frames; the Neon review's 5 )
	const float coverage = ( alpha - pc.rpAlphaTest.x ) / alphaDeriv + 0.5;
	clip( ( alpha <= 0.0 && pc.rpAlphaTest.x > 0.0 ) ? -1.0 : coverage );
	result.color = float4( 0.0, 0.0, 0.0, saturate( coverage ) );
	// ---- END TRACK J ----
#else
	clip( alpha - pc.rpAlphaTest.x );
#if !defined( USE_SRGB ) || !USE_SRGB
	// WP-EMISSIVE (SFX-D2) + WP-SFX1 Option B (F2 P0-5): flag-gated linear stage color & true physical linear cross-fade lerp
	const bool isLinearStage = ( ( sFlags & 16u ) != 0u );
	const bool texAlreadyLinear = ( ( sFlags & 8u ) != 0u );
	float4 c0;
	if( isLinearStage )
	{
		const float3 baseLin0 = texAlreadyLinear ? texel0.rgb : sRGBToLinearRGB( texel0.rgb );
		c0 = float4( baseLin0 * fragment.color.rgb, saturate( texel0.a * fragment.color.a ) );
	}
	else if( texAlreadyLinear )
	{
		c0 = float4( saturate( texel0.rgb * fragment.color.rgb ), saturate( texel0.a * fragment.color.a ) );
	}
	else
	{
		c0 = sRGBAToLinearRGBA( texel0 * fragment.color );
	}
#if !defined( USE_GPU_SKINNING ) || !USE_GPU_SKINNING
	if( spriteActive && spriteBlendFrac > 0.0 )
	{
		float4 c1;
		if( isLinearStage )
		{
			const float3 baseLin1 = texAlreadyLinear ? texel1.rgb : sRGBToLinearRGB( texel1.rgb );
			c1 = float4( baseLin1 * fragment.color.rgb, saturate( texel1.a * fragment.color.a ) );
		}
		else if( texAlreadyLinear )
		{
			c1 = float4( saturate( texel1.rgb * fragment.color.rgb ), saturate( texel1.a * fragment.color.a ) );
		}
		else
		{
			c1 = sRGBAToLinearRGBA( texel1 * fragment.color );
		}
		result.color = lerp( c0, c1, spriteBlendFrac );
	}
	else
#endif
	{
		result.color = c0;
	}
#else
	result.color = sRGBAToLinearRGBA( texel0 * fragment.color );
#endif
#endif

	// ---- WP-E1 ( Wave 2C ) + WP-SFX1 (F2 P1-5): the baked emission. t_EmissiveMask samples atlas cell UV0/UV1 when spriteSheet is active. ----
#if defined( USE_EMISSIVE ) && USE_EMISSIVE
	{
		float mask = 1.0;
		const float maskStrength = pc.rpAlphaTest.z;
		const float maskMode = pc.rpAlphaTest.w;
		if( maskStrength > 0.0 && maskMode >= 0.5 )
		{
			const float3 specSample0 = t_EmissiveMask.SampleGrad( s_Sampler, sampleUV0, sampleDx, sampleDy ).rgb;
			float mask0;
			if( maskMode < 1.5 )
			{
				mask0 = 1.0 - specSample0.r;
			}
			else if( maskMode < 2.5 )
			{
				mask0 = specSample0.r;
			}
			else
			{
				mask0 = dot( specSample0, float3( 0.2126, 0.7152, 0.0722 ) );
			}
			mask = mask0;
#if ( !defined( USE_GPU_SKINNING ) || !USE_GPU_SKINNING ) && ( !defined( USE_SRGB ) || !USE_SRGB )
			[branch]
			if( spriteActive && spriteBlendFrac > 0.0 )
			{
				const float3 specSample1 = t_EmissiveMask.SampleGrad( s_Sampler, sampleUV1, sampleDx, sampleDy ).rgb;
				float mask1;
				if( maskMode < 1.5 )
				{
					mask1 = 1.0 - specSample1.r;
				}
				else if( maskMode < 2.5 )
				{
					mask1 = specSample1.r;
				}
				else
				{
					mask1 = dot( specSample1, float3( 0.2126, 0.7152, 0.0722 ) );
				}
				mask = lerp( mask0, mask1, spriteBlendFrac );
			}
#endif
		}
		result.color.rgb *= pc.rpAlphaTest.y * lerp( 1.0, mask, maskStrength );
	}
#endif
	// ---- END WP-E1 ----
// ---- TRACK T ( WP-T1 ) + WP-SFX2 (P0-4) ----
#if defined( USE_SOFT_PARTICLE ) && USE_SOFT_PARTICLE
	result.color = SoftParticleApply( result.color, fragment.position );
	if( pc.rpTexGen0T.z >= 0.5 )
	{
#if defined( USE_GLOW ) && USE_GLOW
		result.glow = float4( 0.0, 0.0, 0.0, 0.0 );
#endif
		return;
	}
#endif
// ---- END TRACK T / WP-SFX2 ----

#if defined( USE_FROXEL_FOG ) && USE_FROXEL_FOG
	// V5: the stage seen through the fog to its own depth, by the blend kind the stage loop set in rpTexGen0Enabled.y
	result.color = FroxelFogTranslucent( result.color, FroxelFogSamplePixel( fragment.position.xy, FroxelFogPixelViewDepth( fragment.position ) ), pc.rpTexGen0Enabled.y );
#endif

#if defined( USE_GLOW ) && USE_GLOW
	// WP-J21: after the colour is final ( fogged too: the fog in front of a lamp dims its glow as it dims the lamp ). WP-J27: the
	// green is the luminance times 2^slot, the source's style slot ( rpTexGen0Enabled.z, 0 for the view's bloom ), so the gate
	// reads the slot back as log2( green / red ); both blend alike, so the ratio holds under the stage's blend, and two slots
	// blended in a pixel give a ratio between powers of two, which the gate reads as the view's ( review R2-F2 )
	// WP-EMISSIVE (SFX-D3 / P1-1): peak-channel glow mask (clamped to 1024 for 8x FP16 headroom at style slot 3)
	const float glowPeak = min( max( result.color.r, max( result.color.g, result.color.b ) ), 1024.0 );
	result.glow = float4( glowPeak, glowPeak * exp2( pc.rpTexGen0Enabled.z ), 0.0, result.color.a );
#endif
}
