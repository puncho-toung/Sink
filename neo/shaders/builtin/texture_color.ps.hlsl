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

// ---- WP-E1 ( Wave 2C ): the emissive stage's mask: the material's own specular map, bound by the stage loop ----
#if defined( USE_EMISSIVE ) && USE_EMISSIVE
#if defined( USE_SOFT_PARTICLE ) && USE_SOFT_PARTICLE
#error USE_EMISSIVE and USE_SOFT_PARTICLE cannot both be active in texture_color.ps.hlsl
#endif
Texture2D t_EmissiveMask : register( t1 VK_DESCRIPTOR_SET( 1 ) );
#endif
// ---- END WP-E1 ----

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

	const float4 texel = t_BaseColor.Sample( s_Sampler, uv );
	const float alpha = texel.a * fragment.color.a;
	// Hoist all implicit derivatives BEFORE clip() so Vulkan 1.2 OpKill cannot corrupt helper-lane derivatives.
#if defined( USE_ALPHA_TO_COVERAGE ) && USE_ALPHA_TO_COVERAGE
	const float alphaDeriv = max( fwidth( alpha ), 1.0 / 256.0 );
#endif
#if defined( USE_EMISSIVE ) && USE_EMISSIVE
	const float2 uvDx = ddx( uv );
	const float2 uvDy = ddy( uv );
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
	// WP-EMISSIVE (SFX-D2): flag-gated linear stage color (bit 4 = STAGE_FLAG_LINEAR_COLOR, bit 3 = FMT_BC7_SRGB hardware linear)
	const uint sFlags = uint( pc.rpTexGen0Enabled.w + 0.5 );
	if( ( sFlags & 16u ) != 0u )
	{
		const float3 baseLinear = ( ( sFlags & 8u ) != 0u ) ? texel.rgb : sRGBToLinearRGB( texel.rgb );
		result.color = float4( baseLinear * fragment.color.rgb, saturate( alpha ) );
	}
	else if( ( sFlags & 8u ) != 0u )
	{
		result.color = float4( saturate( texel.rgb * fragment.color.rgb ), saturate( alpha ) );
	}
	else
	{
		result.color = sRGBAToLinearRGBA( texel * fragment.color );
	}
#else
	result.color = sRGBAToLinearRGBA( texel * fragment.color );
#endif
#endif

	// ---- WP-E1 ( Wave 2C ): the baked emission. rpAlphaTest.y is the material's emissive expression times its per-entity
	// dial, so an HDR intensity above 1 passes straight through to the target and on into the fog and the glow terms below.
	// rpAlphaTest.z is how hard the mask bites and rpAlphaTest.w which channel of the specular map it reads ( 0 = none,
	// 1 = gloss, 2 = roughness, 3 = specular luminance ) ----
#if defined( USE_EMISSIVE ) && USE_EMISSIVE
	{
		float mask = 1.0;
		const float maskStrength = pc.rpAlphaTest.z;
		const float maskMode = pc.rpAlphaTest.w;
		if( maskStrength > 0.0 && maskMode >= 0.5 )
		{
			const float3 specSample = t_EmissiveMask.SampleGrad( s_Sampler, uv, uvDx, uvDy ).rgb;
			if( maskMode < 1.5 )
			{
				mask = 1.0 - specSample.r;
			}
			else if( maskMode < 2.5 )
			{
				mask = specSample.r;
			}
			else
			{
				mask = dot( specSample, float3( 0.2126, 0.7152, 0.0722 ) );
			}
		}
		result.color.rgb *= pc.rpAlphaTest.y * lerp( 1.0, mask, maskStrength );
	}
#endif
	// ---- END WP-E1 ----
// ---- TRACK T ( WP-T1 ) ----
#if defined( USE_SOFT_PARTICLE ) && USE_SOFT_PARTICLE
	result.color = SoftParticleApply( result.color, fragment.position );
	if( pc.rpAlphaTest.w >= 0.5 )
	{
#if defined( USE_GLOW ) && USE_GLOW
		result.glow = float4( 0.0, 0.0, 0.0, 0.0 );
#endif
		return;
	}
#endif
// ---- END TRACK T ----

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
