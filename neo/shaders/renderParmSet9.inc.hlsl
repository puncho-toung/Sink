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

struct renderParmSet9_t
{
	float4 rpScreenCorrectionFactor;
	float4 rpWindowCoord;
	float4 rpDiffuseModifier;
	float4 rpSpecularModifier;

	float4 rpLocalLightOrigin;
	float4 rpLocalViewOrigin;

	float4 rpBumpMatrixS;
	float4 rpBumpMatrixT;

	float4 rpDiffuseMatrixS;
	float4 rpDiffuseMatrixT;

	float4 rpSpecularMatrixS;
	float4 rpSpecularMatrixT;

	float4 rpVertexColorModulate;
	float4 rpVertexColorAdd;

	float4 rpGlobalEyePos;

	float4 rpMVPmatrixX;
	float4 rpMVPmatrixY;
	float4 rpMVPmatrixZ;
	float4 rpMVPmatrixW;

	float4 rpModelMatrixX;
	float4 rpModelMatrixY;
	float4 rpModelMatrixZ;
	float4 rpModelMatrixW;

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
	// ---- MS ( S-b1 EXT ) ----
	float4 rpShading;			// x = diffuse model (0..4), y = model value, z = switch bits (1 S2, 2 S3, 4 A2, 8 T1), w = bump contrast scale
	float4 rpShadingTune;		// x = horizon bend strength, y = horizon bend offset, z = S4 metal ramp half-width, w = T1's filter variance ( 0.159 x r_specularAAStrength; S2's steepness is MS_FACING_STEEPNESS )
	// ---- END MS ----
	float4 rpLightFroxelParms;	// WP-L1: reserved on Forward+ (light rows use record.ids.w)
	// ---- WP-DL0/1 ( Wave 3D ): Layer-B PBR & func_decal planar projection parms ( 60/64 vec4s, 1024 B stride unchanged ) ----
	float4 rpLayerBDiffuseModifier;		// rgb = Layer-B diffuse tint * lightScale; w > 0: height sharpness; w < 0: -sharpness in WP-DL1 mode
	float4 rpLayerBSpecularModifier;	// rgb = Layer-B specular tint * lightScale; w = packed flags (bit0: rmaodB, bit1: ssr, bit2: blendRed, bit3: pbrB, bit4: rmaodA, [8..15]: bias/opacity byte, [16..17]: decalMode)
	float4 rpLayerBBumpMatrixS;			// DL0: Layer-B bump S row; DL1: decal sPlane
	float4 rpLayerBBumpMatrixT;			// DL0: Layer-B bump T row; DL1: decal tPlane
	float4 rpLayerBDiffuseMatrixS;		// DL0: Layer-B diffuse S row; DL1: decal farFadePlane
	float4 rpLayerBDiffuseMatrixT;		// DL0: Layer-B diffuse T row; DL1: decal (normalX, normalY, normalZ, invFadeDepth)
	float4 rpSlotParms;					// WP-SLOT ( Wave 4A ): packed float4 slot parms (x,y,z,w)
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

static float2 vposToScreenPosTexCoord( float2 vpos )
{
	return vpos.xy * pc.rpWindowCoord.xy;
}
