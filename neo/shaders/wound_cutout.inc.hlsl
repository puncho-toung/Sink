/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 Robert Beckebans

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

===========================================================================
*/

#ifndef WOUND_CUTOUT_INC_HLSL
#define WOUND_CUTOUT_INC_HLSL

// WP-RR10 ( RR-D6 ): Dual Object-Space Bind-Pose Ellipsoid Gore Cutouts + Wet-Blood PBR Rim.
//
// Resource contract (Set 0, ShaderType::All):
//   - t37: StructuredBuffer<gpuWoundRecord_t> t_EntityWounds (slot 0 = inactive sentinel)
//   - t38: Texture2D t_WoundCutoutMask (_woundCutoutMask procedural organic splatter heightfield)
//   - pc.rpJointOffset.y: raw uint32 woundSlot decoded via asuint( pc.rpJointOffset.y )
//   - Samplers: depth_wound reuses s6 (Set 0); all other wound-capable shaders reuse s0 (Set 2/3).

struct gpuWoundRecord_t
{
	float4	invRows0[3];	// ellipsoid 0 bind-pose -> unit-sphere 3x4 affine rows
	float4	parms0;			// ( rimWidth, cutoutBias, cullType, bloodRoughness )
	float4	invRows1[3];	// ellipsoid 1 bind-pose -> unit-sphere 3x4 affine rows
	float4	parms1;			// ( rimWidth, cutoutBias, cullType, bloodRoughness )
};

StructuredBuffer<gpuWoundRecord_t>	t_EntityWounds		: register( t37 VK_DESCRIPTOR_SET( 0 ) );
Texture2D							t_WoundCutoutMask	: register( t38 VK_DESCRIPTOR_SET( 0 ) );

// Transform bind-pose vertex position (BEFORE GPU skinning!) into both ellipsoid unit-sphere spaces.
// Unwounded entities (woundSlot == 0u) skip the SSBO fetch completely.
void WoundEvalVertex( float3 bindPos, uint woundSlot, out float3 outPos0, out float3 outPos1 )
{
	outPos0 = float3( 1e6, 0.0, 0.0 );
	outPos1 = float3( 1e6, 0.0, 0.0 );
	[branch]
	if( woundSlot != 0u )
	{
		const gpuWoundRecord_t rec = t_EntityWounds[ woundSlot ];
		const float4 p = float4( bindPos, 1.0 );
		outPos0 = float3( dot( rec.invRows0[0], p ), dot( rec.invRows0[1], p ), dot( rec.invRows0[2], p ) );
		outPos1 = float3( dot( rec.invRows1[0], p ), dot( rec.invRows1[1], p ), dot( rec.invRows1[2], p ) );
	}
}

void WoundEvalSingle( float3 wPos, float4 parms, SamplerState sampMask, inout float clipVal, inout float bloodMask, inout float bloodRoughness )
{
	const float rSq = dot( wPos, wPos );
	const float rimWidth = max( parms.x, 0.0 );
	const float outerR = 1.0 + rimWidth;
	if( rSq < outerR * outerR )
	{
		const float r = sqrt( rSq );
		const float cutoutBias = clamp( parms.y, 0.02, 0.98 );
		const float cullType = parms.z;
		const float bRough = clamp( parms.w, 0.04, 1.0 );

		float dist;
		float blood;
		if( cullType < 0.5 )
		{
			// Clean ellipsoid cut
			dist = r - 1.0;
			blood = ( rimWidth > 0.001 ) ? ( 1.0 - smoothstep( 1.0, 1.0 + rimWidth, r ) ) : 0.0;
		}
		else
		{
			// Organic splatter cutout using pole-safe ellipsoid UV projection + Z/radial envelope.
			// Bounds-check and clamp projUV so wrap samplers (s_Material / s_Sampler) match depth.ps's clamp sampler
			// without wrap-around holes, and fade cleanly before _woundCutoutMask's r = 0.96 radial falloff.
			const float2 projUV = wPos.xy * rsqrt( max( 1.0 - wPos.z * wPos.z, 0.04 ) ) * 0.5 + 0.5;
			const bool uvInBounds = all( projUV >= 0.0 ) && all( projUV <= 1.0 );
			const float rawMask = uvInBounds ? t_WoundCutoutMask.SampleLevel( sampMask, clamp( projUV, 0.002, 0.998 ), 0.0 ).r : 0.0;
			const float envZ = 1.0 - smoothstep( 0.72, 1.0, abs( wPos.z ) );
			const float envR = 1.0 - smoothstep( 0.85, 0.96, r );
			const float mask = rawMask * envZ * envR;
			dist = cutoutBias - mask;
			const float rimLo = max( cutoutBias - rimWidth, cutoutBias * 0.15 );
			const float rimFade = 1.0 - smoothstep( 0.82, 0.96, r );
			blood = ( rimWidth > 0.001 && cutoutBias > rimLo ) ? ( smoothstep( rimLo, cutoutBias, mask ) * rimFade ) : 0.0;
		}

		clipVal = min( clipVal, dist );
		if( blood > bloodMask )
		{
			bloodMask = blood;
			bloodRoughness = bRough;
		}
	}
}

// Returns clip() distance (< 0 discards pixel) and wet-blood rim factor/roughness.
float WoundEvalFragment( float3 woundPos0, float3 woundPos1, uint woundSlot, SamplerState sampMask, out float outBloodMask, out float outBloodRoughness )
{
	float clipVal = 1.0;
	outBloodMask = 0.0;
	outBloodRoughness = 0.06;
	[branch]
	if( woundSlot != 0u )
	{
		const gpuWoundRecord_t rec = t_EntityWounds[ woundSlot ];
		WoundEvalSingle( woundPos0, rec.parms0, sampMask, clipVal, outBloodMask, outBloodRoughness );
		WoundEvalSingle( woundPos1, rec.parms1, sampMask, clipVal, outBloodMask, outBloodRoughness );
	}
	return clipVal;
}

// Overrides PBR albedo / metallic / roughness toward glistening wet arterial blood along the wound rim.
void WoundApplyWetBlood( float bloodMask, float bloodRoughness, inout float3 baseColor, inout float metallic, inout float roughness )
{
	if( bloodMask > 0.001 )
	{
		const float3 arterialCrimson = float3( 0.18, 0.012, 0.010 );
		baseColor = lerp( baseColor, arterialCrimson, bloodMask );
		metallic = lerp( metallic, 0.0, bloodMask );
		roughness = lerp( roughness, bloodRoughness, bloodMask );
	}
}

#endif // WOUND_CUTOUT_INC_HLSL
