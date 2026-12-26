/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2020 Robert Beckebans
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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "vulkan.hlsli"

// WP-RR7 Stage 2 (R-11 / RR-D3): Set 9 is split into:
//   pc (b0, Set 0): 32 vec4s (512 B, exact 2x256 B aligned) per-draw / per-entity / per-material parms
//   pv (b3, Set 0): 34 vec4s (544 B) view / area / probe / Forward+ view parms (uploaded only when dirty)
struct renderParmSet9_t
{
	float4 rpDiffuseModifier;
	float4 rpSpecularModifier;

	float4 rpLocalViewOrigin;

	float4 rpBumpMatrixS;
	float4 rpBumpMatrixT;

	float4 rpDiffuseMatrixS;
	float4 rpDiffuseMatrixT;

	float4 rpSpecularMatrixS;
	float4 rpSpecularMatrixT;

	float4 rpVertexColorModulate;
	float4 rpVertexColorAdd;

	float4 rpMVPmatrixX;
	float4 rpMVPmatrixY;
	float4 rpMVPmatrixZ;
	float4 rpMVPmatrixW;

	float4 rpModelMatrixX;
	float4 rpModelMatrixY;
	float4 rpModelMatrixZ;
	float4 rpModelMatrixW;

	// ---- MS ( S-b1 EXT ) ----
	float4 rpShading;			// x = diffuse model (0..4), y = model value, z = switch bits (1 S2, 2 S3, 4 A2, 8 T1; per draw: 128 slot inline SSR, 256 bounce no-spec, 512 base color is BC7_SRGB ( linear, no YCoCg ), 1024..2048 diffuseSlot ( ( z >> 10 ) & 3: 0 none, 1 tint, 2 wear, 3 retroreflective ), 4096..8192 specSlot ( ( z >> 12 ) & 3: 0 metallic, 1 sheen, 2 sss, 3 clearcoat ), 16384 blanket scalar metallic in rpSpecGParms.w; see material_slots.inc.hlsl), w = bump contrast scale
	// ---- END MS ----
	// ---- WP-DL0/1 ( Wave 3D ): Layer-B PBR & func_decal planar projection parms ----
	float4 rpLayerBDiffuseModifier;		// rgb = Layer-B diffuse tint * lightScale; w > 0: height sharpness; w < 0: -sharpness in WP-DL1 mode
	float4 rpLayerBSpecularModifier;	// rgb = Layer-B specular tint * lightScale; w = packed flags (bit0: rmaodB, bit1: ssr, bit2: blendRed, bit3: pbrB, bit4: rmaodA, [8..15]: bias/opacity byte, [16..17]: decalMode)
	float4 rpLayerBBumpMatrixS;			// DL0: Layer-B bump S row; DL1: decal sPlane
	float4 rpLayerBBumpMatrixT;			// DL0: Layer-B bump T row; DL1: decal tPlane
	float4 rpLayerBDiffuseMatrixS;		// DL0: Layer-B diffuse S row; DL1: decal farFadePlane
	float4 rpLayerBDiffuseMatrixT;		// DL0: Layer-B diffuse T row; DL1: decal (normalX, normalY, normalZ, invFadeDepth)
	float4 rpSlotParms;					// WP-SLOT ( Wave 4A ): packed float4 slot parms (x,y,z,w)
	// ---- WP-BC7-SLOTS ( Stage 2 ): diffuseSlot / specSlot / blanket metallic parms ( material_slots.inc.hlsl decodes both ) ----
	float4 rpDiffuseSlotParms;	// tint: xyz linear tint, w strength 0..1; wear: xyz linear wear albedo, w = float( ( strQ << 12 ) | shiftQ ) ( 12-bit strength, 12-bit roughness shift, 2047 = 0 ); none / retroreflective: unused
	float4 rpSpecGParms;		// w = blanket scalar metallic 0..1 ( read when rpShading.z bit 14 ); sheen: x = ( R12 << 12 ) | G12, y = ( B12 << 12 ) | rough12, z = strength; sss: x strength, y bleed; clearcoat: x strength, y coat roughness 0.045..1
	float4 rpJointOffset;		// F9: raw uint32 vec4 base offset in .x ( decoded via asuint() ), woundSlot in .y, pbrStatusPacked in .z, global roughness scale (r_roughnessScale) in .w
	float4 rpWindDirPhaseOS;	// WP-RR9: .xyz = object-space windDir * intensity, .w = entity spatial phase
	float4 rpWindAmpsAndTime;	// WP-RR9: Mode 1/2 wind amps & time (0 = off)
};

struct renderParmViewSet9_t
{
	float4 rpScreenCorrectionFactor;
	float4 rpWindowCoord;
	float4 rpLocalLightOrigin;
	float4 rpGlobalEyePos;
	float4 rpProjectionMatrixW;

	float4 rpAmbientColor;
	float4 rpGlobalLightOrigin;
	float4 rpJitterTexScale;
	float4 rpJitterTexOffset;
	float4 rpPSXDistortions;
	float4 rpCascadeDistances;

	float4 rpWobbleSkyX;
	float4 rpWobbleSkyY;
	float4 rpWobbleSkyZ;

	float4 rpTexGen0S;
	float4 rpTexGen0T;
	float4 rpTexGen0Q;

	float4 rpSHIrradiance[9];

	float4 rpZBinParms;			// F: tile size, tiles X, words per tile, bin count
	float4 rpZBinScale;			// F: scale, near, far, 0
	float4 rpRecordCounts;		// F: records, rows, sun present, vanished count; Wave 5A forward: x = atlas/cache scale, y = atlas clamp pad, z = cache clamp pad, w = tileClamp on
	float4 rpShadowBias;		// S: sun bias scale, regular bias scale; F4: the sun's rows ( its cascades ), the sun's fade
	float4 rpShadowFilter;		// S: sample count, texel step ( jitter scale / atlas size ), noise scale, frame index
	float4 rpForwardView;		// F: x, y = the view's top-left pixel in the target, z = 1 / r_lightScale, w = 1: the light loop adds nothing
	float4 rpShadingTune;		// x = horizon bend strength, y = horizon bend offset, z = unused ( was S4's legacy metal ramp half-width, retired with WP-DROP-LEGACY-PBR ), w = T1's filter variance ( 0.159 x r_specularAAStrength; S2's steepness is MS_FACING_STEEPNESS )
	float4 rpLightFroxelParms;	// WP-L1 + WP-RR3: x = cascade blend frac, y = analytical receiver-plane bias scale, z = caustics scale, w = PCF 6-tap early-out enable
};

#if USE_PUSH_CONSTANTS

VK_PUSH_CONSTANT ConstantBuffer<renderParmSet9_t> pc :
register( b0 );

#else

cbuffer pc :
register( b0 VK_DESCRIPTOR_SET( 0 ) )
{
	renderParmSet9_t pc;
}

#endif

cbuffer pv :
register( b3 VK_DESCRIPTOR_SET( 0 ) )
{
	renderParmViewSet9_t pv;
}

static float2 vposToScreenPosTexCoord( float2 vpos )
{
	return vpos.xy * pv.rpWindowCoord.xy;
}
