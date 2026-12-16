/*
* Copyright (c) 2014-2021, NVIDIA CORPORATION. All rights reserved.
*
* Permission is hereby granted, free of charge, to any person obtaining a
* copy of this software and associated documentation files (the "Software"),
* to deal in the Software without restriction, including without limitation
* the rights to use, copy, modify, merge, publish, distribute, sublicense,
* and/or sell copies of the Software, and to permit persons to whom the
* Software is furnished to do so, subject to the following conditions:
*
* The above copyright notice and this permission notice shall be included in
* all copies or substantial portions of the Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
* IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
* FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
* THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
* LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
* FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
* DEALINGS IN THE SOFTWARE.
*/

#pragma pack_matrix(row_major)

#include "vulkan.hlsli"

//#include <donut/shaders/taa_cb.h>

struct TemporalAntiAliasingConstants
{
	float4x4 reprojectionMatrix;

	float2 inputViewOrigin;
	float2 inputViewSize;

	float2 outputViewOrigin;
	float2 outputViewSize;

	float2 inputPixelOffset;
	float2 outputTextureSizeInv;

	float2 inputOverOutputViewSize;
	float2 outputOverInputViewSize;

	float clampingFactor;
	float newFrameWeight;
	float pqC;
	float invPqC;

	uint stencilMask;

	// ---- TAA REPAIR ----
	float motionWeightAdd;		// added to the new frame's weight where the history is read half way between two of its pixels; 0 = as before
	uint repairFlags;			// bit 0: the clamp's box takes in this pixel's own colour; bit 1: five history taps for nine
	float sharpen;				// how far what is SHOWN is pushed from the mean of its nine; 0 = none
	// ---- END TAA REPAIR ----
};

#if USE_PUSH_CONSTANTS
VK_PUSH_CONSTANT ConstantBuffer<TemporalAntiAliasingConstants> g_TemporalAA :
register( b0 );
#else
cbuffer c_TemporalAA :
register( b0 )
{
	TemporalAntiAliasingConstants g_TemporalAA;
};
#endif

#ifndef SAMPLE_COUNT
	#define SAMPLE_COUNT 1
#endif

// TAA REPAIR: the permutation with the sharpening of what is shown ( the pass uses it while r_taaSharpen is above 0 )
#ifndef USE_SHARPEN
	#define USE_SHARPEN 0
#endif

// Wave 5B (M6): fuse _ssrColor mips 0..3 reduction directly from TAA's resolved output
#ifndef USE_SSR_COLOR
	#define USE_SSR_COLOR 0
#endif

#if SAMPLE_COUNT == 1
Texture2D<float4> t_UnfilteredRT :
register( t0 );
Texture2D<float2> t_MotionVectors :
register( t1 );
#else
Texture2DMS<float4> t_UnfilteredRT :
register( t0 );
Texture2DMS<float2> t_MotionVectors :
register( t1 );
#endif
Texture2D<float4> t_FeedbackInput :
register( t2 );
SamplerState s_Sampler :
register( s0 );
VK_IMAGE_FORMAT( "rgba16f" ) RWTexture2D<float4> u_ColorOutput :
register( u0 );
VK_IMAGE_FORMAT( "rgba16f" ) RWTexture2D<float4> u_FeedbackOutput :
register( u1 );
#if USE_SSR_COLOR
VK_IMAGE_FORMAT( "r11g11b10f" ) RWTexture2D<float3> u_SsrOut0 : register( u2 );
VK_IMAGE_FORMAT( "r11g11b10f" ) RWTexture2D<float3> u_SsrOut1 : register( u3 );
VK_IMAGE_FORMAT( "r11g11b10f" ) RWTexture2D<float3> u_SsrOut2 : register( u4 );
VK_IMAGE_FORMAT( "r11g11b10f" ) RWTexture2D<float3> u_SsrOut3 : register( u5 );
#endif

#define GROUP_X 16
#define GROUP_Y 16
#define BUFFER_X (GROUP_X + 3)
#define BUFFER_Y (GROUP_Y + 3)
#define RENAMED_GROUP_Y ((GROUP_X * GROUP_Y) / BUFFER_X)

groupshared float4 s_ColorsAndLengths[BUFFER_Y][BUFFER_X];
groupshared float2 s_MotionVectors[BUFFER_Y][BUFFER_X];
#if USE_SSR_COLOR

static const float SSR_COLOR_CEILING = 256.0; // must match SSR_COLOR_CEILING in neo/renderer/Passes/SsrPass.h

float SsrScrub( float v )
{
	return ( asuint( v ) <= 0x7F800000u ) ? min( v, SSR_COLOR_CEILING ) : 0.0;
}

float SsrRoundMantissa( float v, uint bits )
{
	const uint drop = 23u - bits;
	const uint u = asuint( v );
	return ( v > 0.0 ) ? asfloat( ( u + ( 1u << ( drop - 1u ) ) - 1u + ( ( u >> drop ) & 1u ) ) & ~( ( 1u << drop ) - 1u ) ) : 0.0;
}

float3 SsrRoundR11G11B10( float3 v )
{
	return float3( SsrRoundMantissa( v.r, 6u ), SsrRoundMantissa( v.g, 6u ), SsrRoundMantissa( v.b, 5u ) );
}

int SsrSpan( int texel, int level, int n )
{
	const int step = int( 1u << uint( level + 1 ) );
	return clamp( n - texel * step, 0, step );
}

int2 SsrColorLevelDim( int vw, int vh, int level )
{
	const uint shift = uint( level + 1 );
	const int step = int( 1u << shift );
	return int2( max( 1, ( vw + step - 1 ) >> shift ), max( 1, ( vh + step - 1 ) >> shift ) );
}

#define SSR_WRITE_COLOR( tex, p, sz, val ) \
	{ \
		const int2 _p = (p); \
		const int2 _sz = (sz); \
		const float3 _v = (val); \
		const bool _ex = ( _p.x + 1 == _sz.x ); \
		const bool _ey = ( _p.y + 1 == _sz.y ); \
		tex[_p] = _v; \
		if( _ex ) { tex[int2( _p.x + 1, _p.y )] = _v; } \
		if( _ey ) { tex[int2( _p.x, _p.y + 1 )] = _v; } \
		if( _ex && _ey ) { tex[int2( _p.x + 1, _p.y + 1 )] = _v; } \
	}
#endif

static const float pq_m1 = 0.1593017578125;
static const float pq_m2 = 78.84375;
static const float pq_c1 = 0.8359375;
static const float pq_c2 = 18.8515625;
static const float pq_c3 = 18.6875;

float3 PQDecode( float3 image )
{
	float3 Np = pow( max( image, 0.0 ), 1.0 / pq_m2 );
	float3 L = Np - pq_c1;
	L = L / ( pq_c2 - pq_c3 * Np );
	L = pow( max( L, 0.0 ), 1.0 / pq_m1 );

	return L * g_TemporalAA.pqC; // returns cd/m^2
}

float TaaScrubFinite( float v )
{
	return ( ( asuint( v ) & 0x7FFFFFFFu ) <= 0x7F7FFFFFu ) ? max( v, 0.0 ) : 0.0;
}

float3 PQEncode( float3 image )
{
	image = float3( TaaScrubFinite( image.r ), TaaScrubFinite( image.g ), TaaScrubFinite( image.b ) );
	float3 L = image * g_TemporalAA.invPqC;
	float3 Lm = pow( max( L, 0.0 ), pq_m1 );
	float3 N = ( pq_c1 + pq_c2 * Lm ) / ( 1.0 + pq_c3 * Lm );
	image = pow( N, pq_m2 );

	return saturate( image );
}

float3 BicubicSampleCatmullRom( Texture2D tex, SamplerState samp, float2 samplePos, float2 invTextureSize )
{
	float2 tc = floor( samplePos - 0.5 ) + 0.5;
	float2 f = saturate( samplePos - tc );
	float2 f2 = f * f;
	float2 f3 = f2 * f;

	float2 w0 = f2 - 0.5 * ( f3 + f );
	float2 w1 = 1.5 * f3 - 2.5 * f2 + 1;
	float2 w3 = 0.5 * ( f3 - f2 );
	float2 w2 = 1 - w0 - w1 - w3;

	float2 w12 = w1 + w2;

	float2 tc0 = ( tc - 1 ) * invTextureSize;
	float2 tc12 = ( tc + w2 / w12 ) * invTextureSize;
	float2 tc3 = ( tc + 2 ) * invTextureSize;

	float3 result =
		tex.SampleLevel( samp, float2( tc0.x,  tc0.y ), 0 ).rgb  * ( w0.x  * w0.y ) +
		tex.SampleLevel( samp, float2( tc0.x,  tc12.y ), 0 ).rgb * ( w0.x  * w12.y ) +
		tex.SampleLevel( samp, float2( tc0.x,  tc3.y ), 0 ).rgb  * ( w0.x  * w3.y ) +
		tex.SampleLevel( samp, float2( tc12.x, tc0.y ), 0 ).rgb  * ( w12.x * w0.y ) +
		tex.SampleLevel( samp, float2( tc12.x, tc12.y ), 0 ).rgb * ( w12.x * w12.y ) +
		tex.SampleLevel( samp, float2( tc12.x, tc3.y ), 0 ).rgb  * ( w12.x * w3.y ) +
		tex.SampleLevel( samp, float2( tc3.x,  tc0.y ), 0 ).rgb  * ( w3.x  * w0.y ) +
		tex.SampleLevel( samp, float2( tc3.x,  tc12.y ), 0 ).rgb * ( w3.x  * w12.y ) +
		tex.SampleLevel( samp, float2( tc3.x,  tc3.y ), 0 ).rgb  * ( w3.x  * w3.y );

	return max( 0, result );
}

// ---- TAA REPAIR: the same read without its four corner taps. A corner's weight is the product of two of the
// filter's negative side lobes, at most 0.0055 of the sum each; the five taps left are divided by their own sum ----
float3 BicubicSampleCatmullRom5( Texture2D tex, SamplerState samp, float2 samplePos, float2 invTextureSize )
{
	float2 tc = floor( samplePos - 0.5 ) + 0.5;
	float2 f = saturate( samplePos - tc );
	float2 f2 = f * f;
	float2 f3 = f2 * f;

	float2 w0 = f2 - 0.5 * ( f3 + f );
	float2 w1 = 1.5 * f3 - 2.5 * f2 + 1;
	float2 w3 = 0.5 * ( f3 - f2 );
	float2 w2 = 1 - w0 - w1 - w3;

	float2 w12 = w1 + w2;

	float2 tc0 = ( tc - 1 ) * invTextureSize;
	float2 tc12 = ( tc + w2 / w12 ) * invTextureSize;
	float2 tc3 = ( tc + 2 ) * invTextureSize;

	float wUp = w12.x * w0.y;
	float wLeft = w0.x * w12.y;
	float wMid = w12.x * w12.y;
	float wRight = w3.x * w12.y;
	float wDown = w12.x * w3.y;

	float3 result =
		tex.SampleLevel( samp, float2( tc12.x, tc0.y ), 0 ).rgb  * wUp +
		tex.SampleLevel( samp, float2( tc0.x,  tc12.y ), 0 ).rgb * wLeft +
		tex.SampleLevel( samp, float2( tc12.x, tc12.y ), 0 ).rgb * wMid +
		tex.SampleLevel( samp, float2( tc3.x,  tc12.y ), 0 ).rgb * wRight +
		tex.SampleLevel( samp, float2( tc12.x, tc3.y ), 0 ).rgb  * wDown;

	return max( 0, result / ( wUp + wLeft + wMid + wRight + wDown ) );
}
// ---- END TAA REPAIR ----

void Preload( int2 sharedID, int2 globalID )
{
#if SAMPLE_COUNT == 1
	float3 color = PQEncode( t_UnfilteredRT[globalID].rgb );
	//float3 color = ( t_UnfilteredRT[globalID].rgb );
	float2 motion = t_MotionVectors[globalID].rg;
	float motionLength = dot( motion, motion );
#else
	float3 color = 0;
	float2 motion = 0;
	float motionLength = -1;

	// Resolve MSAA color using average filter, motion vectors using max filter

	[unroll]
	for( int nSample = 0; nSample < SAMPLE_COUNT; nSample++ )
	{
		float3 sampleColor = PQEncode( t_UnfilteredRT.Load( globalID, nSample ).rgb );
		float2 sampleMotion = t_MotionVectors.Load( globalID, nSample ).rg;
		float sampleMotionLength = dot( sampleMotion, sampleMotion );

		color += sampleColor;

		if( sampleMotionLength > motionLength )
		{
			motion = sampleMotion;
			motionLength = sampleMotionLength;
		}
	}

	color /= float( SAMPLE_COUNT );
#endif

	s_ColorsAndLengths[sharedID.y][sharedID.x] = float4( color.rgb, motionLength );
	s_MotionVectors[sharedID.y][sharedID.x] = motion;
}

float2 OutputToInput( int2 pixelPosRelativeToOrigin )
{
	return ( float2( pixelPosRelativeToOrigin ) + 0.5 ) * g_TemporalAA.inputOverOutputViewSize
		   - 0.5 + g_TemporalAA.inputViewOrigin + g_TemporalAA.inputPixelOffset;
}

[numthreads( GROUP_X, GROUP_Y, 1 )]
void main(
	in int2 i_groupIdx : SV_GroupID,
	in int2 i_threadIdx : SV_GroupThreadID,
	in int2 i_globalIdx : SV_DispatchThreadID
)
{
	// Rename the 16x16 group into a 19x13 group + 9 idle threads in the end

	int2 newID;
	float linearID = i_threadIdx.y * GROUP_X + i_threadIdx.x;
	linearID = ( linearID + 0.5 ) / float( BUFFER_X );
	newID.y = int( floor( linearID ) );
	newID.x = int( floor( frac( linearID ) * BUFFER_X ) );

	int2 groupBase = int2( OutputToInput( i_groupIdx * int2( GROUP_X, GROUP_Y ) ) - 1 );

	// Preload the colors and motion vectors into shared memory

	if( newID.y < RENAMED_GROUP_Y )
	{
		Preload( newID, groupBase + newID );
	}

	newID.y += RENAMED_GROUP_Y;

	if( newID.y < BUFFER_Y )
	{
		Preload( newID, groupBase + newID );
	}

	GroupMemoryBarrierWithGroupSync();

	// Calculate the color distribution and find the longest MV in the neighbourhood

	int2 outputPixelPosition = i_globalIdx + int2( g_TemporalAA.outputViewOrigin );
	float2 inputPos = OutputToInput( i_globalIdx );
	int2 inputPosInt = int2( round( inputPos ) );
	int2 inputPosShared = inputPosInt - groupBase - 1;

	float3 colorMoment1 = 0;
	float3 colorMoment2 = 0;
	float longestMVLength = -1;
	int2 longestMVPos = 0;
	float3 thisPixelColor = 0;

	[unroll]
	for( int dy = 0; dy <= 2; dy++ )
	{
		[unroll]
		for( int dx = 0; dx <= 2; dx++ )
		{
			int2 pos = inputPosShared + int2( dx, dy );

			float4 colorAndLength = s_ColorsAndLengths[pos.y][pos.x];
			float3 color = colorAndLength.rgb;
			float motionLength = colorAndLength.a;

			if( dx == 1 && dy == 1 )
			{
				thisPixelColor = color;
			}

			colorMoment1 += color;
			colorMoment2 += color * color;

			if( motionLength > longestMVLength )
			{
				longestMVPos = pos;
				longestMVLength = motionLength;
			}
		}
	}

	float2 longestMV = s_MotionVectors[longestMVPos.y][longestMVPos.x];

	colorMoment1 /= 9.0;
	colorMoment2 /= 9.0;
	float3 colorVariance = colorMoment2 - colorMoment1 * colorMoment1;
	float3 colorSigma = sqrt( max( 0, colorVariance ) ) * g_TemporalAA.clampingFactor;
	float3 colorMin = colorMoment1 - colorSigma;
	float3 colorMax = colorMoment1 + colorSigma;

	// ---- TAA REPAIR: the box takes in this pixel's own colour. A pixel that stands more than one deviation from
	// the mean of its nine ( a line or a light one pixel wide, a texel of a fine texture ) lies outside the box of
	// before, and its history was pulled to the box's edge every frame: it kept 0.9 of a deviation and a tenth of
	// its own. A history between the edge and this frame's colour now stays. The result is never further from
	// this frame's colour than before, channel by channel ----
	if( ( g_TemporalAA.repairFlags & 1u ) != 0u )
	{
		colorMin = min( colorMin, thisPixelColor );
		colorMax = max( colorMax, thisPixelColor );
	}
	// ---- END TAA REPAIR ----

	// Sample the previous frame using the longest MV

	longestMV *= g_TemporalAA.outputOverInputViewSize;
	float2 sourcePos = float2( outputPixelPosition.xy ) + longestMV + 0.5;

	float3 resultPQ;
	if( g_TemporalAA.newFrameWeight < 1.0 && all( sourcePos.xy > g_TemporalAA.outputViewOrigin )
			&& all( sourcePos.xy < g_TemporalAA.outputViewOrigin + g_TemporalAA.outputViewSize ) )
	{
#if USE_CATMULL_ROM_FILTER
		// ---- TAA REPAIR: five taps for nine ( bit 1 ) ----
		float3 history;
		if( ( g_TemporalAA.repairFlags & 2u ) != 0u )
		{
			history = BicubicSampleCatmullRom5( t_FeedbackInput, s_Sampler, sourcePos, g_TemporalAA.outputTextureSizeInv );
		}
		else
		{
			history = BicubicSampleCatmullRom( t_FeedbackInput, s_Sampler, sourcePos, g_TemporalAA.outputTextureSizeInv );
		}
		// ---- END TAA REPAIR ----
#else
		float3 history = t_FeedbackInput.SampleLevel( s_Sampler, sourcePos * g_TemporalAA.outputTextureSizeInv, 0 ).rgb;
#endif

		// Clamp the old color to the new color distribution

		float3 historyClamped = history;
		if( g_TemporalAA.clampingFactor >= 0 )
		{
			historyClamped = min( colorMax, max( colorMin, history ) );
		}

		// Blend the old color with the new color and store output

		float motionWeight = smoothstep( 0, 1, length( longestMV ) );
		float2 distanceToLowResPixel = inputPos - float2( inputPosInt );
		float upscalingFactor = g_TemporalAA.outputOverInputViewSize.x;
		float sampleWeight = saturate( 1.0 - upscalingFactor * dot( distanceToLowResPixel, distanceToLowResPixel ) );
		// ---- TAA REPAIR: a history read BETWEEN its pixels is softened by the filter, and nine tenths of the pixel
		// are that read, frame after frame. The loss is none where the read falls on a pixel ( a still camera, a
		// motion of whole pixels ) and greatest half way between two; the new frame's weight rises by that
		// measure ( the larger of the two axes ) times motionWeightAdd. 0 = the weight of before, bit for bit ----
		float2 readPlace = frac( longestMV );
		float2 readLoss = 4.0 * readPlace * ( 1.0 - readPlace );
		float blendWeight = saturate( max( motionWeight, sampleWeight ) * g_TemporalAA.newFrameWeight + max( readLoss.x, readLoss.y ) * g_TemporalAA.motionWeightAdd );
		// ---- END TAA REPAIR ----

		resultPQ = lerp( historyClamped, thisPixelColor, blendWeight );
	}
	else
	{
		resultPQ = thisPixelColor;
	}

	float3 result = PQDecode( resultPQ );
	//float3 result = resultPQ;

	// ---- TAA REPAIR: a slight sharpening of what is SHOWN, at the owner's word. Where the pixel has a history, the
	// resolved colour is pushed away from the mean of this frame's nine by the share `sharpen`, and held within
	// what the nine and the resolved colour span, so no edge gets a rim brighter or darker than the frame itself
	// has there. The HISTORY keeps the colour as resolved ( resultPQ below ): a sharpening that went back into the
	// history would be sharpened again every frame.
	// It is a permutation of its own ( USE_SHARPEN ), which the pass runs only while r_taaSharpen is above 0. Compiled
	// into the one shader, even behind a branch that was not taken, these lines changed the rounding of the lines
	// above in a few pixels of a frame ( one level, at most 24 pixels of two million ): without them in the
	// program, r_taaSharpen 0 is the resolve of before bit for bit ----
#if USE_SHARPEN
	if( g_TemporalAA.newFrameWeight < 1.0 && all( sourcePos.xy > g_TemporalAA.outputViewOrigin )
			&& all( sourcePos.xy < g_TemporalAA.outputViewOrigin + g_TemporalAA.outputViewSize ) )
	{
		float3 nineMean = 0;
		float3 nineMin = 1e30;
		float3 nineMax = -1e30;

		[unroll]
		for( int sy = 0; sy <= 2; sy++ )
		{
			[unroll]
			for( int sx = 0; sx <= 2; sx++ )
			{
				float3 nineColor = s_ColorsAndLengths[inputPosShared.y + sy][inputPosShared.x + sx].rgb;
				nineMean += nineColor;
				nineMin = min( nineMin, nineColor );
				nineMax = max( nineMax, nineColor );
			}
		}
		nineMean /= 9.0;

		float3 sharpened = resultPQ + ( resultPQ - nineMean ) * g_TemporalAA.sharpen;
		result = PQDecode( clamp( sharpened, min( nineMin, resultPQ ), max( nineMax, resultPQ ) ) );
	}
#endif
	// ---- END TAA REPAIR ----

#if 0
	// Show motion vectors
	result = float3( longestMV, 0.0 );
	resultPQ = PQEncode( result );

#endif

	u_ColorOutput[outputPixelPosition] = float4( result, 1.0 );
	u_FeedbackOutput[outputPixelPosition] = float4( resultPQ, 0.0 );

#if USE_SSR_COLOR
	const uint2 tid = uint2( i_threadIdx.xy );
	const uint flatTid = tid.y * 16u + tid.x;
	const int2 gid = int2( i_groupIdx.xy );
	const int vw = int( g_TemporalAA.outputViewSize.x );
	const int vh = int( g_TemporalAA.outputViewSize.y );
	const int2 sz0 = SsrColorLevelDim( vw, vh, 0 );
	const int2 sz1 = SsrColorLevelDim( vw, vh, 1 );
	const int2 sz2 = SsrColorLevelDim( vw, vh, 2 );
	const int2 sz3 = SsrColorLevelDim( vw, vh, 3 );
	const bool interiorGroup = ( gid.x * 16 + 16 < vw ) && ( gid.y * 16 + 16 < vh );

	float3 ssrPix = float3( 0.0, 0.0, 0.0 );
	if( i_globalIdx.x < vw && i_globalIdx.y < vh )
	{
		const float3 q16 = f16tof32( f32tof16( result ) );
		ssrPix = float3( SsrScrub( q16.r ), SsrScrub( q16.g ), SsrScrub( q16.b ) );
	}
	GroupMemoryBarrierWithGroupSync();
	s_ColorsAndLengths[tid.y][tid.x].rgb = ssrPix;
	GroupMemoryBarrierWithGroupSync();

	if( flatTid < 64u )
	{
		const uint2 rtid = uint2( flatTid & 7u, flatTid >> 3u );
		const int2 dst0 = gid * 8 + int2( rtid );
		if( interiorGroup )
		{
			const uint sx = rtid.x * 2u;
			const uint sy = rtid.y * 2u;
			const float3 sum = ( s_ColorsAndLengths[sy][sx].rgb + s_ColorsAndLengths[sy][sx + 1u].rgb )
							 + s_ColorsAndLengths[sy + 1u][sx].rgb + s_ColorsAndLengths[sy + 1u][sx + 1u].rgb;
			const float3 val0 = SsrRoundR11G11B10( sum * 0.25 );
			s_MotionVectors[rtid.y][rtid.x] = val0.rg;
			s_MotionVectors[rtid.y + 8u][rtid.x].x = val0.b;
			u_SsrOut0[dst0] = val0;
		}
		else if( dst0.x < sz0.x && dst0.y < sz0.y )
		{
			const int2 s = dst0 * 2;
			float3 sum = float3( 0.0, 0.0, 0.0 );
			float count = 0.0;
			[unroll]
			for( int j = 0; j < 2; j++ )
			{
				[unroll]
				for( int i = 0; i < 2; i++ )
				{
					const int2 p = s + int2( i, j );
					if( p.x < vw && p.y < vh )
					{
						sum += s_ColorsAndLengths[rtid.y * 2u + uint( j )][rtid.x * 2u + uint( i )].rgb;
						count += 1.0;
					}
				}
			}
			const float3 val0 = SsrRoundR11G11B10( sum / max( count, 1.0 ) );
			s_MotionVectors[rtid.y][rtid.x] = val0.rg;
			s_MotionVectors[rtid.y + 8u][rtid.x].x = val0.b;
			SSR_WRITE_COLOR( u_SsrOut0, dst0, sz0, val0 );
		}
	}
	GroupMemoryBarrierWithGroupSync();

	if( flatTid < 16u )
	{
		const uint2 rtid = uint2( flatTid & 3u, flatTid >> 2u );
		const int2 dst1 = gid * 4 + int2( rtid );
		if( interiorGroup )
		{
			const uint rx0 = rtid.x * 2u;
			const uint ry0 = rtid.y * 2u;
			const float3 s00 = float3( s_MotionVectors[ry0][rx0], s_MotionVectors[ry0 + 8u][rx0].x );
			const float3 s10 = float3( s_MotionVectors[ry0][rx0 + 1u], s_MotionVectors[ry0 + 8u][rx0 + 1u].x );
			const float3 s01 = float3( s_MotionVectors[ry0 + 1u][rx0], s_MotionVectors[ry0 + 9u][rx0].x );
			const float3 s11 = float3( s_MotionVectors[ry0 + 1u][rx0 + 1u], s_MotionVectors[ry0 + 9u][rx0 + 1u].x );
			const float3 val1 = SsrRoundR11G11B10( ( ( s00 + s10 ) + s01 + s11 ) * 0.25 );
			s_ColorsAndLengths[rtid.y][rtid.x].rgb = val1;
			u_SsrOut1[dst1] = val1;
		}
		else if( dst1.x < sz1.x && dst1.y < sz1.y )
		{
			float3 sum = float3( 0.0, 0.0, 0.0 );
			float weight = 0.0;
			[unroll]
			for( int j = 0; j < 2; j++ )
			{
				[unroll]
				for( int i = 0; i < 2; i++ )
				{
					const int2 p = dst1 * 2 + int2( i, j );
					if( p.x < sz0.x && p.y < sz0.y )
					{
						const uint rx = rtid.x * 2u + uint( i );
						const uint ry = rtid.y * 2u + uint( j );
						const float3 src0 = float3( s_MotionVectors[ry][rx], s_MotionVectors[ry + 8u][rx].x );
						const float w = float( SsrSpan( p.x, 0, vw ) * SsrSpan( p.y, 0, vh ) );
						sum += src0 * w;
						weight += w;
					}
				}
			}
			const float3 val1 = SsrRoundR11G11B10( sum / max( weight, 1.0 ) );
			s_ColorsAndLengths[rtid.y][rtid.x].rgb = val1;
			SSR_WRITE_COLOR( u_SsrOut1, dst1, sz1, val1 );
		}
	}
	GroupMemoryBarrierWithGroupSync();

	if( flatTid < 4u )
	{
		const uint2 rtid = uint2( flatTid & 1u, flatTid >> 1u );
		const int2 dst2 = gid * 2 + int2( rtid );
		if( interiorGroup )
		{
			const uint sx = rtid.x * 2u;
			const uint sy = rtid.y * 2u;
			const float3 sum = ( s_ColorsAndLengths[sy][sx].rgb + s_ColorsAndLengths[sy][sx + 1u].rgb )
							 + s_ColorsAndLengths[sy + 1u][sx].rgb + s_ColorsAndLengths[sy + 1u][sx + 1u].rgb;
			const float3 val2 = SsrRoundR11G11B10( sum * 0.25 );
			s_ColorsAndLengths[rtid.y][rtid.x + 4u].rgb = val2;
			u_SsrOut2[dst2] = val2;
		}
		else if( dst2.x < sz2.x && dst2.y < sz2.y )
		{
			float3 sum = float3( 0.0, 0.0, 0.0 );
			float weight = 0.0;
			[unroll]
			for( int j = 0; j < 2; j++ )
			{
				[unroll]
				for( int i = 0; i < 2; i++ )
				{
					const int2 p = dst2 * 2 + int2( i, j );
					if( p.x < sz1.x && p.y < sz1.y )
					{
						const float w = float( SsrSpan( p.x, 1, vw ) * SsrSpan( p.y, 1, vh ) );
						sum += s_ColorsAndLengths[rtid.y * 2u + uint( j )][rtid.x * 2u + uint( i )].rgb * w;
						weight += w;
					}
				}
			}
			const float3 val2 = SsrRoundR11G11B10( sum / max( weight, 1.0 ) );
			s_ColorsAndLengths[rtid.y][rtid.x + 4u].rgb = val2;
			SSR_WRITE_COLOR( u_SsrOut2, dst2, sz2, val2 );
		}
	}
	GroupMemoryBarrierWithGroupSync();

	if( flatTid == 0u )
	{
		if( interiorGroup )
		{
			const float3 sum = ( s_ColorsAndLengths[0u][4u].rgb + s_ColorsAndLengths[0u][5u].rgb )
							 + s_ColorsAndLengths[1u][4u].rgb + s_ColorsAndLengths[1u][5u].rgb;
			const float3 val3 = SsrRoundR11G11B10( sum * 0.25 );
			u_SsrOut3[gid] = val3;
		}
		else if( gid.x < sz3.x && gid.y < sz3.y )
		{
			float3 sum = float3( 0.0, 0.0, 0.0 );
			float weight = 0.0;
			[unroll]
			for( int j = 0; j < 2; j++ )
			{
				[unroll]
				for( int i = 0; i < 2; i++ )
				{
					const int2 p = gid * 2 + int2( i, j );
					if( p.x < sz2.x && p.y < sz2.y )
					{
						const float w = float( SsrSpan( p.x, 2, vw ) * SsrSpan( p.y, 2, vh ) );
						sum += s_ColorsAndLengths[uint( j )][4u + uint( i )].rgb * w;
						weight += w;
					}
				}
			}
			const float3 val3 = SsrRoundR11G11B10( sum / max( weight, 1.0 ) );
			SSR_WRITE_COLOR( u_SsrOut3, gid, sz3, val3 );
		}
	}
#endif
}
