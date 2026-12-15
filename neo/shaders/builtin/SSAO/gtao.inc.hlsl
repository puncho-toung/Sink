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

The horizon search, the depth prefilter, the edge packing and the 3 x 3 denoiser in the gtao_* shaders are ported from
XeGTAO 1.30 ( https://github.com/GameTechDev/XeGTAO ), which carries this notice:

	Copyright (C) 2016-2021, Intel Corporation

	Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
	documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
	rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
	persons to whom the Software is furnished to do so, subject to the following conditions:

	The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
	Software.

	THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
	WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
	COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
	OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

===========================================================================
*/

// gtao.inc.hlsl - what the gtao_* compute shaders share ( renderer/Passes/GtaoPass.h tells the whole pass ).
//
// Positions are continuous positions in the render-size images: pixel i covers [ i, i + 1 ), its centre is i + 0.5. The
// view is a rectangle of those images ( viewRect ). View space is XeGTAO's: x right, y up, z forward ( the distance in
// front of the eye ). Depth is the engine's reversed-Z with the far plane at infinity: device z = zNear / distance.
//
// _gtaoDepth holds the distance, five levels, R16F. A NEGATIVE distance in level 0 marks a surface that casts no
// occlusion ( a material with aoNoCast, the view weapon by r_gtaoWeapon ): its own pixel reads abs(), a sample that
// lands on it is dropped, and the coarser levels were filtered as if it stood at the far distance.
//
// ShaderMake does not follow includes: after a change here build with BLOBS=1 and touch every gtao_*.cs.hlsl.

#ifndef GTAO_INC_HLSL
#define GTAO_INC_HLSL

// *INDENT-OFF*
struct GtaoConstants
{
	int4	viewRect;			// xy the view's top-left pixel in the render-size images, zw its size
	float4	viewBounds;			// xy the first, zw the last position a depth sample may take ( the view's own pixel centres )
	float4	imagePixelSize;		// xy 1 / the render size; zw 1 / the size of the image the pass shades ( level 0, or _gtaoShade at quarter resolution )
	float4	pixToView;			// view position.xy = ( position * xy + zw ) * distance
	float4	depthParms;			// x zNear, y the distance written for the sky, z the nearest sample ( pixels ), w the shaded level's texel in pixels ( 1 or 2 )
	float4	radiusParms;		// x radius ( units ), y 1 / falloff range ( of the radius ), z sample distribution power, w depth mip sampling offset
	float4	shapeParms;			// x thin occluder compensation, y final value power, z intensity, w dither amplitude
	float4	pixelParms;			// x least radius ( pixels ), y most radius ( pixels ), z thickness ( units ), w thickness per unit of distance
	float4	fadeParms;			// xy fade = saturate( distance * x + y ); z denoise blur beta; w the scale the pass's input is stored at
	int4	workParms;			// xy the first texel the dispatch shades, z the resolution ( GTAO_RES_* ), w the noise index
	int4	countParms;			// x slices, y steps a side, z flags ( GTAO_FLAG_* ), w the checkerboard's phase ( 0 or 1 )
	float4	worldToView[3];		// rows: right, up, forward in the render world
	float4	reproject[4];		// rows: this frame's view position -> last frame's clip
	float4	temporalParms;		// x most history frames, y clamp slack ( of the stored term ), z depth tolerance ( of the distance ), w 1 / the motion ( pixels ) that leaves the shortest history
	float4	mipParms;			// x 0.75 x radius ( the depth levels' filter ), y its 1 / falloff range, z shortest history ( frames ), w unused
	float4	jitterParms;		// xy prevJitterShiftPx - currJitterShiftPx ( pixels )
};

cbuffer c_Gtao : register( b0 )
{
	GtaoConstants g_Gtao;
};
// *INDENT-ON*

#define GTAO_RES_FULL		0
#define GTAO_RES_CHECKER	1		// every second pixel in a checkerboard; the first denoise pass fills the others
#define GTAO_RES_QUARTER	2		// one value a block of four pixels, at the block's farthest pixel ( _gtaoShade ); gtao_upscale brings it back

#define GTAO_FLAG_MASK		1		// t_Mask is drawn this frame
#define GTAO_FLAG_FINAL		2		// the pass writes the finished term ( unpacked, dithered )
#define GTAO_FLAG_HISTORY	4		// last frame's history may be read
#define GTAO_FLAG_LANCZOS	8		// the upscale's twelve-tap kernel ( else the four nearest )
#define GTAO_FLAG_SHADE		16		// the depth stage writes _gtaoShade ( quarter resolution )

#define GTAO_PI				3.1415926535897932
#define GTAO_PI_HALF		1.5707963267948966
#define GTAO_TERM_SCALE		1.5		// the working term is stored / 1.5: before the denoise it can pass 1 ( XE_GTAO_OCCLUSION_TERM_SCALE )
#define GTAO_DEPTH_LEVELS	5
#define GTAO_BENT_ZERO_LEN2	1e-3	// squared-length threshold above UNORM quantization noise (~4.6e-5 in RGBA8) of the (0.5,0.5,0.5) sentinel

float3 GtaoViewPos( float2 position, float distance )
{
	return float3( ( position * g_Gtao.pixToView.xy + g_Gtao.pixToView.zw ) * distance, distance );
}

// XeGTAO_CalculateEdges: 1 where the neighbour continues the centre's surface, 0 across a depth edge; a steady slope is no edge
float4 GtaoCalculateEdges( float centerZ, float leftZ, float rightZ, float topZ, float bottomZ )
{
	float4 edgesLRTB = float4( leftZ, rightZ, topZ, bottomZ ) - centerZ;
	const float slopeLR = ( edgesLRTB.y - edgesLRTB.x ) * 0.5;
	const float slopeTB = ( edgesLRTB.w - edgesLRTB.z ) * 0.5;
	const float4 edgesLRTBSlopeAdjusted = edgesLRTB + float4( slopeLR, -slopeLR, slopeTB, -slopeTB );
	edgesLRTB = min( abs( edgesLRTB ), abs( edgesLRTBSlopeAdjusted ) );
	return saturate( 1.25 - edgesLRTB / ( centerZ * 0.011 ) );
}

// two bits an edge: 0, 1/3, 2/3, 1
float GtaoPackEdges( float4 edgesLRTB )
{
	edgesLRTB = round( saturate( edgesLRTB ) * 2.9 );
	return dot( edgesLRTB, float4( 64.0 / 255.0, 16.0 / 255.0, 4.0 / 255.0, 1.0 / 255.0 ) );
}

float4 GtaoUnpackEdges( float packedVal )
{
	const uint v = uint( packedVal * 255.5 );
	float4 edgesLRTB;
	edgesLRTB.x = float( ( v >> 6 ) & 0x03u ) / 3.0;
	edgesLRTB.y = float( ( v >> 4 ) & 0x03u ) / 3.0;
	edgesLRTB.z = float( ( v >> 2 ) & 0x03u ) / 3.0;
	edgesLRTB.w = float( ( v >> 0 ) & 0x03u ) / 3.0;
	return saturate( edgesLRTB );
}

float GtaoFastSqrt( float x )
{
	return asfloat( 0x1fbd1df5 + ( asint( x ) >> 1 ) );
}

// input [ -1, 1 ], output [ 0, PI ]
float GtaoFastACos( float inX )
{
	const float x = abs( inX );
	float res = -0.156583 * x + GTAO_PI_HALF;
	res *= GtaoFastSqrt( 1.0 - x );
	return ( inX >= 0.0 ) ? res : GTAO_PI - res;
}

// interleaved gradient noise ( Jimenez 2014 ), 0 .. 1
float GtaoGradientNoise( float2 pixel )
{
	return frac( 52.9829189 * frac( dot( pixel, float2( 0.06711056, 0.00583715 ) ) ) );
}

// the finished term as it is stored in the 8-bit image the lit passes read: dithered by under one step, so a smooth
// gradient of the term does not band
float GtaoFinish( float visibility, int2 pixel )
{
	return saturate( visibility + ( GtaoGradientNoise( float2( pixel ) + 0.5 ) - 0.5 ) * g_Gtao.shapeParms.w );
}

#endif
