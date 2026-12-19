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

// gtao_main.cs.hlsl - GTAO's search ( GtaoPass.h ): for each shaded pixel, slices through the view vector, and along each
// slice steps to both sides in the depth levels.
//   GTAO_BITMASK 0  the horizon search of XeGTAO_MainPass ( Jimenez et al. 2016; the MIT notice is in gtao.inc.hlsl ): each
//                   side keeps its highest horizon and the slice's visible arc is integrated in closed form. The depth
//                   buffer is taken as a height field: everything behind a sample is solid
//   GTAO_BITMASK 1  visibility bitmasks ( Therrien, Levesque and Gilet 2023 ): each sample is a slab from its surface to
//                   `thickness` behind it and blocks only the directions between the two, marked in 32 sectors of the
//                   slice; light passes behind a thin thing. Arithmetic of this file, no library. The sectors are equal
//                   steps of the sine of the angle from the slice's normal, so a set bit is an equal share of the cosine-
//                   weighted light; a slice counts by the share of the hemisphere it carries
//   GTAO_STEPS      steps a side as a constant ( the loop unrolls ), or 0: read from the constants
// Resolution ( workParms.z ): every pixel; every second pixel in a checkerboard ( a thread shades one of a pair and
// writes the edges of both; gtao_denoise's fill gives the other its value; countParms.w is the board's phase, which the
// pass turns each frame while the temporal filter runs ); or one value a block of four pixels, shaded at the block's
// farthest pixel ( _gtaoShade ).
// Out: the term / 1.5 in 8 bits, and the packed edges the denoise reads.

#include "vulkan.hlsli"
#include "builtin/SSAO/gtao.inc.hlsl"

// *INDENT-OFF*
Texture2D<float>	t_Depth		: register( t0 );	// _gtaoDepth, five levels
Texture2D<float>	t_Center	: register( t1 );	// what the pass shades: level 0, or _gtaoShade at quarter resolution
Texture2D<float4>	t_Normals	: register( t2 );	// _currentNormals: rgb the world normal * 0.5 + 0.5
Texture2D<float4>	t_Noise		: register( t3 );	// _blueNoise256
Texture2D<float4>	t_Mask		: register( t4 );	// r over 0.5: receives no occlusion ( read only with GTAO_FLAG_MASK )
SamplerState		s_Point		: register( s0 );
#if GTAO_BENT_NORMAL
VK_IMAGE_FORMAT( "rgba8" ) RWTexture2D<float4>	u_AO	: register( u0 );
#else
VK_IMAGE_FORMAT( "r8" ) RWTexture2D<float>	u_AO	: register( u0 );
#endif
VK_IMAGE_FORMAT( "r8" ) RWTexture2D<float>	u_Edges	: register( u1 );
// *INDENT-ON*

// a depth sample at a position of the images: xyz its view position, w 1 where it may occlude
float4 GtaoSample( float2 position, float mipLevel )
{
	position = clamp( position, g_Gtao.viewBounds.xy, g_Gtao.viewBounds.zw );
	const float z = t_Depth.SampleLevel( s_Point, position * g_Gtao.imagePixelSize.xy, mipLevel );
	return float4( GtaoViewPos( position, abs( z ) ), ( z > 0.0 ) ? 1.0 : 0.0 );
}

#if GTAO_BITMASK
uint GtaoSectorsBelow( uint count )
{
	return ( count >= 32u ) ? 0xFFFFFFFFu : ( ( 1u << count ) - 1u );
}

// The sectors one sample blocks. delta: from the shaded point to the sample's surface; side: +1 toward `across`, -1 away.
// A direction's place in the slice is 0.5 + 0.5 * sin( its angle from the projected normal ), 0 and 1 the two horizons of
// the surface's own plane; below that plane it sits on its side's horizon. The slab's far face lies `thickness` behind the
// surface, away from the eye. `weight` ( the distance falloff ) shortens the blocked span from its far face.
uint GtaoBlockedSectors( float3 delta, float dist, float side, float3 viewVec, float3 projN, float3 across, float thickness, float weight, float jitter )
{
	const float3 front = delta / dist;
	const float3 back = normalize( delta - viewVec * thickness );
	float uFront = ( dot( front, projN ) >= 0.0 ) ? dot( front, across ) : side;
	float uBack = ( dot( back, projN ) >= 0.0 ) ? dot( back, across ) : side;
	uFront = uFront * 0.5 + 0.5;
	uBack = uBack * 0.5 + 0.5;
	uBack = lerp( uFront, uBack, weight );
	// rounded with the pixel's noise: the count's mean is the span's exact width
	const uint a = uint( min( uFront, uBack ) * 32.0 + jitter );
	const uint b = uint( max( uFront, uBack ) * 32.0 + jitter );
	return GtaoSectorsBelow( b ) & ~GtaoSectorsBelow( a );
}
#endif

[numthreads( 8, 8, 1 )]
void main( uint2 threadId : SV_DispatchThreadID )
{
	const int mode = g_Gtao.workParms.z;
	const int2 w = int2( threadId ) + g_Gtao.workParms.xy;

	int2 ip = w;								// the image pixel shaded ( at quarter resolution the first of its block )
	int2 ct = w;								// its texel of t_Center, of u_AO and of u_Edges
	float2 centerPos = float2( w ) + 0.5;		// the shaded point
	float2 sampleBase = centerPos;				// what the samples' offsets are counted from: a pixel's centre
	if( mode == GTAO_RES_CHECKER )
	{
		ip = int2( w.x * 2 + ( ( w.y + g_Gtao.countParms.w ) & 1 ), w.y );
		ct = ip;
		centerPos = float2( ip ) + 0.5;
		sampleBase = centerPos;
	}
	else if( mode == GTAO_RES_QUARTER )
	{
		// the block's farthest pixel: the one _gtaoShade took its distance from. Its normal, its place
		const float4 block = abs( t_Depth.GatherRed( s_Point, float2( w * 2 + 1 ) * g_Gtao.imagePixelSize.xy ) );		// ( 0, 1 ) ( 1, 1 ) ( 1, 0 ) ( 0, 0 )
		const float farthest = max( max( block.x, block.y ), max( block.z, block.w ) );
		const int2 inBlock = ( block.w == farthest ) ? int2( 0, 0 ) : ( ( block.z == farthest ) ? int2( 1, 0 ) : ( ( block.x == farthest ) ? int2( 0, 1 ) : int2( 1, 1 ) ) );
		ip = w * 2 + inBlock;
		centerPos = float2( ip ) + 0.5;
		sampleBase = centerPos;
	}

	// the shaded texel's distance and its four neighbours', two gathers; the edges the denoise will not blur across
	const float2 gatherUV = float2( ct ) * g_Gtao.imagePixelSize.zw;
	const float4 valuesUL = abs( t_Center.GatherRed( s_Point, gatherUV ) );
	const float4 valuesBR = abs( t_Center.GatherRed( s_Point, gatherUV, int2( 1, 1 ) ) );

	float viewspaceZ = valuesUL.y;
	const float pixLZ = valuesUL.x;
	const float pixTZ = valuesUL.z;
	const float pixRZ = valuesBR.z;
	const float pixBZ = valuesBR.x;

	const float4 edgesLRTB = GtaoCalculateEdges( viewspaceZ, pixLZ, pixRZ, pixTZ, pixBZ );
	u_Edges[ct] = GtaoPackEdges( edgesLRTB );

	if( mode == GTAO_RES_CHECKER )
	{
		// the pair's other pixel: right of the shaded one on even rows, left of it on odd rows ( the other way in an odd phase )
		const bool right = ( ( w.y + g_Gtao.countParms.w ) & 1 ) == 0;
		const float otherZ = right ? pixRZ : pixLZ;
		const float beyondZ = abs( t_Center.Load( int3( ct + int2( right ? 2 : -2, 0 ), 0 ) ) );
		const float otherTZ = right ? abs( t_Center.Load( int3( ct + int2( 1, -1 ), 0 ) ) ) : valuesUL.w;
		const float otherBZ = right ? valuesBR.y : abs( t_Center.Load( int3( ct + int2( -1, 1 ), 0 ) ) );
		const float4 otherEdges = right ? GtaoCalculateEdges( otherZ, viewspaceZ, beyondZ, otherTZ, otherBZ ) : GtaoCalculateEdges( otherZ, beyondZ, viewspaceZ, otherTZ, otherBZ );
		u_Edges[ct + int2( right ? 1 : -1, 0 )] = GtaoPackEdges( otherEdges );
	}

	// the sky, what lies past the fade, and what the mask keeps clear: fully visible
	const float fade = saturate( viewspaceZ * g_Gtao.fadeParms.x + g_Gtao.fadeParms.y );
	bool maskedPixel = false;
	if( g_Gtao.countParms.z & GTAO_FLAG_MASK )
	{
		maskedPixel = t_Mask.Load( int3( ip, 0 ) ).r > 0.5;
	}
	bool clearPixel = viewspaceZ >= g_Gtao.depthParms.y || fade >= 1.0 || maskedPixel;

	// a pixel's width at this distance, and the search radius on screen, held between the least and the most pixels
	const float pixelViewSize = viewspaceZ * g_Gtao.pixToView.x;
	const float screenspaceRadius = clamp( g_Gtao.radiusParms.x / pixelViewSize, g_Gtao.pixelParms.x, g_Gtao.pixelParms.y );
	clearPixel = clearPixel || screenspaceRadius < g_Gtao.depthParms.z;

	[branch]
	if( clearPixel )
	{
#if GTAO_BENT_NORMAL
		if( viewspaceZ >= g_Gtao.depthParms.y || maskedPixel )
		{
			u_AO[ct] = float4( 0.5, 0.5, 0.5, 1.0 / GTAO_TERM_SCALE );
		}
		else
		{
			float3 clearN = t_Normals.Load( int3( ip, 0 ) ).rgb * 2.0 - 1.0;
			const float cn2 = dot( clearN, clearN );
			clearN = ( cn2 > GTAO_BENT_ZERO_LEN2 ) ? ( clearN * rsqrt( cn2 ) ) : float3( 0.0, 0.0, 0.0 );
			u_AO[ct] = float4( clearN * 0.5 + 0.5, 1.0 / GTAO_TERM_SCALE );
		}
		return;
#else
		u_AO[ct] = 1.0 / GTAO_TERM_SCALE;
		return;
#endif
	}

	// Move center pixel slightly towards camera to avoid imprecision artifacts due to depth buffer imprecision ( FP16 )
	viewspaceZ *= 0.99920;

	const float3 pixCenterPos = GtaoViewPos( centerPos, viewspaceZ );
	const float3 viewVec = normalize( -pixCenterPos );

	// the G-buffer's normal ( bump mapped ) in view space; one that faces away from the eye is bent back to the silhouette
	const float3 worldNormal = t_Normals.Load( int3( ip, 0 ) ).rgb * 2.0 - 1.0;
	float3 viewspaceNormal = float3( dot( g_Gtao.worldToView[0].xyz, worldNormal ), dot( g_Gtao.worldToView[1].xyz, worldNormal ), dot( g_Gtao.worldToView[2].xyz, worldNormal ) );
	float normalLength = length( viewspaceNormal );
	viewspaceNormal = ( normalLength > 1e-4 ) ? viewspaceNormal / normalLength : viewVec;
	viewspaceNormal += max( 0.0, -dot( viewspaceNormal, viewVec ) ) * viewVec;
	normalLength = length( viewspaceNormal );
	viewspaceNormal = ( normalLength > 1e-4 ) ? viewspaceNormal / normalLength : viewVec;

	const float effectRadius = screenspaceRadius * pixelViewSize;
	const float sampleDistributionPower = g_Gtao.radiusParms.z;
	const float thinOccluderCompensation = g_Gtao.shapeParms.x;

	// weight = saturate( distance * falloffMul + falloffAdd ): 1 up to the radius less the falloff range, 0 at the radius
	const float falloffAdd = g_Gtao.radiusParms.y;
	const float falloffMul = -g_Gtao.radiusParms.y / effectRadius;

	// blue noise by the working texel ( not by the pixel: every second pixel of a blue pattern is no longer blue ), moved a
	// golden-ratio step a frame where something averages the frames
	float2 localNoise = t_Noise.Load( int3( w & 255, 0 ) ).rg;
	localNoise = frac( localNoise + float( g_Gtao.workParms.w ) * float2( 0.6180339887, 0.7548776662 ) );
	const float noiseSlice = localNoise.x;
	const float noiseSample = localNoise.y;

	const int sliceCountInt = g_Gtao.countParms.x;
	const float sliceCount = float( sliceCountInt );
#if GTAO_STEPS > 0
	const int stepCountInt = GTAO_STEPS;
#else
	const int stepCountInt = g_Gtao.countParms.y;
#endif
	const float stepsPerSlice = float( stepCountInt );

	// this is the min distance to start sampling from to avoid sampling from the center pixel
	const float minS = g_Gtao.depthParms.z / screenspaceRadius;

#if GTAO_BITMASK
	float visibility = 0.0;
	float weightSum = 0.0;
	const float thickness = g_Gtao.pixelParms.z + g_Gtao.pixelParms.w * viewspaceZ;
#else
	// fade out for small screen radii
	float visibility = saturate( ( 10.0 - screenspaceRadius ) / 100.0 ) * 0.5;
#endif

#if GTAO_BENT_NORMAL
	float3 bentNormalView = float3( 0.0, 0.0, 0.0 );
#endif

	// see "Algorithm 1" in Practical Real-Time Strategies for Accurate Indirect Occlusion
	for( int sliceIndex = 0; sliceIndex < sliceCountInt; sliceIndex++ )
	{
		const float slice = float( sliceIndex );
		const float sliceK = ( slice + noiseSlice ) / sliceCount;
		// lines 5, 6 from the paper
		const float phi = sliceK * GTAO_PI;
		const float cosPhi = cos( phi );
		const float sinPhi = sin( phi );
		// on screen y runs down; in pixels
		const float2 omega = float2( cosPhi, -sinPhi ) * screenspaceRadius;

		// line 8 from the paper
		const float3 directionVec = float3( cosPhi, sinPhi, 0.0 );

		// line 9 from the paper
		const float3 orthoDirectionVec = directionVec - ( dot( directionVec, viewVec ) * viewVec );

		// line 10 from the paper: axisVec is orthogonal to directionVec and viewVec, used to define projectedNormal
		const float3 axisVec = normalize( cross( orthoDirectionVec, viewVec ) );

		// line 11 from the paper
		const float3 projectedNormalVec = viewspaceNormal - axisVec * dot( viewspaceNormal, axisVec );
		float projectedNormalVecLength = length( projectedNormalVec );

#if GTAO_BITMASK
		// the slice's frame: the projected normal, and `across` it in the slice, toward the +omega side
		const float3 tangent = normalize( orthoDirectionVec );
		const float3 projN = projectedNormalVec / max( projectedNormalVecLength, 1e-5 );
		const float cosNorm = saturate( dot( projN, viewVec ) );
		const float sinNorm = dot( projN, tangent );
		const float3 across = tangent * cosNorm - viewVec * sinNorm;
		uint blocked = 0u;
#else
		// line 13 from the paper
		const float signNorm = sign( dot( orthoDirectionVec, projectedNormalVec ) );

		// line 14 from the paper
		const float cosNorm = saturate( dot( projectedNormalVec, viewVec ) / projectedNormalVecLength );

		// line 15 from the paper
		const float n = signNorm * GtaoFastACos( cosNorm );

		// this is a lower weight target; not using -1 as in the original paper because it is under horizon, so a 'weight' has different meaning based on the normal
		const float lowHorizonCos0 = cos( n + GTAO_PI_HALF );
		const float lowHorizonCos1 = cos( n - GTAO_PI_HALF );

		// lines 17, 18 from the paper, manually unrolled the 'side' loop
		float horizonCos0 = lowHorizonCos0;
		float horizonCos1 = lowHorizonCos1;
#endif

#if GTAO_STEPS > 0
		[unroll]
#else
		[loop]
#endif
		for( int stepIndex = 0; stepIndex < stepCountInt; stepIndex++ )
		{
			const float step = float( stepIndex );
			// R1 sequence (http://extremelearning.com.au/unreasonable-effectiveness-of-quasirandom-sequences/)
			const float stepBaseNoise = ( slice + step * stepsPerSlice ) * 0.6180339887498948482;
			const float stepNoise = frac( noiseSample + stepBaseNoise );

			// approx line 20 from the paper, with added noise
			float s = ( step + stepNoise ) / stepsPerSlice;

			// additional distribution modifier
			s = pow( s, sampleDistributionPower );

			// avoid sampling center pixel
			s += minS;

			// approx lines 21-22 from the paper, unrolled
			float2 sampleOffset = s * omega;
			const float sampleOffsetLength = length( sampleOffset );

			// note: when sampling, using point_point_point or point_point_linear sampler works, but linear_linear_linear will cause unwanted interpolation between neighbouring depth values on the same MIP level!
			const float mipLevel = clamp( log2( sampleOffsetLength ) - g_Gtao.radiusParms.w, 0.0, float( GTAO_DEPTH_LEVELS - 1 ) );

			// Snap to pixel center (more correct direction math, avoids artifacts due to sampling pos not matching depth texel center - messes up slope - but adds other
			// artifacts due to them being pushed off the slice)
			sampleOffset = round( sampleOffset );

			const float4 sample0 = GtaoSample( sampleBase + sampleOffset, mipLevel );
			const float4 sample1 = GtaoSample( sampleBase - sampleOffset, mipLevel );

			const float3 sampleDelta0 = sample0.xyz - pixCenterPos;
			const float3 sampleDelta1 = sample1.xyz - pixCenterPos;
			const float sampleDist0 = length( sampleDelta0 );
			const float sampleDist1 = length( sampleDelta1 );

#if GTAO_BITMASK
			const float weight0 = saturate( sampleDist0 * falloffMul + falloffAdd ) * sample0.w;
			const float weight1 = saturate( sampleDist1 * falloffMul + falloffAdd ) * sample1.w;
			blocked |= GtaoBlockedSectors( sampleDelta0, sampleDist0, 1.0, viewVec, projN, across, thickness, weight0, stepNoise );
			blocked |= GtaoBlockedSectors( sampleDelta1, sampleDist1, -1.0, viewVec, projN, across, thickness, weight1, stepNoise );
#else
			// approx lines 23, 24 from the paper, unrolled
			const float3 sampleHorizonVec0 = sampleDelta0 / sampleDist0;
			const float3 sampleHorizonVec1 = sampleDelta1 / sampleDist1;

			// any sample out of radius should be discarded - also use fallof range for smooth transitions; this is a modified idea from "4.3 Implementation details, Bounding the sampling area"
			// this is our own thickness heuristic that relies on sooner discarding samples behind the center
			const float falloffBase0 = length( float3( sampleDelta0.x, sampleDelta0.y, sampleDelta0.z * ( 1.0 + thinOccluderCompensation ) ) );
			const float falloffBase1 = length( float3( sampleDelta1.x, sampleDelta1.y, sampleDelta1.z * ( 1.0 + thinOccluderCompensation ) ) );
			const float weight0 = saturate( falloffBase0 * falloffMul + falloffAdd ) * sample0.w;
			const float weight1 = saturate( falloffBase1 * falloffMul + falloffAdd ) * sample1.w;

			// sample horizon cos
			float shc0 = dot( sampleHorizonVec0, viewVec );
			float shc1 = dot( sampleHorizonVec1, viewVec );

			// discard unwanted samples
			shc0 = lerp( lowHorizonCos0, shc0, weight0 );
			shc1 = lerp( lowHorizonCos1, shc1, weight1 );

			horizonCos0 = max( horizonCos0, shc0 );
			horizonCos1 = max( horizonCos1, shc1 );
#endif
		}

#if GTAO_BITMASK
		// the slice's share of the cosine-weighted hemisphere: its unoccluded integral in the horizon search
		const float sliceWeight = projectedNormalVecLength * ( cosNorm + GtaoFastACos( cosNorm ) * abs( sinNorm ) );
		visibility += sliceWeight * ( 1.0 - float( countbits( blocked ) ) * ( 1.0 / 32.0 ) );
		weightSum += sliceWeight;
#if GTAO_BENT_NORMAL
		// the slice's cosine-weighted bent normal: the open sectors' projected and across weights ( the sector bins are
		// equal steps of the sine of the angle from the projected normal ), plus the axis share the open fraction carries
		const uint open = ~blocked;
		const float c0 = float( countbits( open & 0x000000FFu ) );
		const float c1 = float( countbits( open & 0x0000FF00u ) );
		const float c2 = float( countbits( open & 0x00FF0000u ) );
		const float c3 = float( countbits( open & 0xFF000000u ) );
		const float wProj = ( ( c0 + c3 ) * 0.661438 + ( c1 + c2 ) * 0.968246 ) * ( 1.0 / 26.0749 );
		const float wAcross = ( ( c3 - c0 ) * 0.75 + ( c2 - c1 ) * 0.25 ) * ( 1.0 / 26.0749 );
		const float openFrac = ( c0 + c1 + c2 + c3 ) * ( 1.0 / 32.0 );
		bentNormalView += projectedNormalVecLength * ( wProj * projN + wAcross * across ) + axisVec * ( dot( viewspaceNormal, axisVec ) * openFrac );
#endif
#else
		// I can't figure out the slight overdarkening on high slopes, so I'm adding this fudge - in the training set, 0.05 is close (PSNR 21.34) to disabled (PSNR 21.45)
		projectedNormalVecLength = lerp( projectedNormalVecLength, 1.0, 0.05 );

		// line ~27, unrolled
		const float h0 = -GtaoFastACos( horizonCos1 );
		const float h1 = GtaoFastACos( horizonCos0 );
		const float iarc0 = ( cosNorm + 2.0 * h0 * sin( n ) - cos( 2.0 * h0 - n ) ) / 4.0;
		const float iarc1 = ( cosNorm + 2.0 * h1 * sin( n ) - cos( 2.0 * h1 - n ) ) / 4.0;
		const float localVisibility = projectedNormalVecLength * ( iarc0 + iarc1 );
		visibility += localVisibility;
#if GTAO_BENT_NORMAL
		// the slice's exact closed-form cosine-weighted bent normal over the open arc [ h0, h1 ]: the direction at angle
		// theta from viewVec toward the slice tangent is cos(theta)*viewVec + sin(theta)*sliceTangent, weighted by
		// cos(theta - n); integrated against dtheta. The axis share is the visible fraction of the unoccluded arc
		const float tLen2 = dot( orthoDirectionVec, orthoDirectionVec );
		const float3 sliceTangent = ( tLen2 > 1e-12 ) ? ( orthoDirectionVec * rsqrt( tLen2 ) ) : float3( 1.0, 0.0, 0.0 );
		const float sinN = sin( n );
		const float tCos = ( 2.0 * ( h1 - h0 ) * cosNorm + sin( 2.0 * h1 - n ) - sin( 2.0 * h0 - n ) ) * ( 0.25 * ( 2.0 / GTAO_PI ) );
		const float tSin = ( 2.0 * ( h1 - h0 ) * sinN - cos( 2.0 * h1 - n ) + cos( 2.0 * h0 - n ) ) * ( 0.25 * ( 2.0 / GTAO_PI ) );
		const float unoccludedArc = max( cosNorm + abs( n ) * abs( sinN ), 1e-4 );
		const float axisVis = saturate( ( iarc0 + iarc1 ) / unoccludedArc );
		bentNormalView += projectedNormalVecLength * ( tCos * viewVec + tSin * sliceTangent ) + axisVec * ( dot( viewspaceNormal, axisVec ) * axisVis );
#endif
#endif
	}

#if GTAO_BITMASK
	visibility /= max( weightSum, 1e-4 );
#else
	visibility /= sliceCount;
#endif
	visibility = pow( max( visibility, 0.0 ), g_Gtao.shapeParms.y );
	visibility = max( 0.03, visibility );		// disallow total occlusion (which wouldn't make any sense anyhow since pixel is visible)

	// the strength, and the fade to none over distance
	visibility = lerp( 1.0, visibility, g_Gtao.shapeParms.z * ( 1.0 - fade ) );

#if GTAO_BENT_NORMAL
	const float bnLen2 = dot( bentNormalView, bentNormalView );
	bentNormalView = ( bnLen2 > GTAO_BENT_ZERO_LEN2 ) ? ( bentNormalView * rsqrt( bnLen2 ) ) : viewspaceNormal;
	const float bentWeight = saturate( g_Gtao.shapeParms.z ) * ( 1.0 - fade );
	bentNormalView = lerp( viewspaceNormal, bentNormalView, bentWeight );
	const float bwv2 = dot( bentNormalView, bentNormalView );
	bentNormalView = ( bwv2 > GTAO_BENT_ZERO_LEN2 ) ? ( bentNormalView * rsqrt( bwv2 ) ) : viewspaceNormal;
	// Transpose of orthonormal worldToView[3] rows transforms view -> world
	float3 bentWorld = bentNormalView.x * g_Gtao.worldToView[0].xyz
					 + bentNormalView.y * g_Gtao.worldToView[1].xyz
					 + bentNormalView.z * g_Gtao.worldToView[2].xyz;
	const float bwLen2 = dot( bentWorld, bentWorld );
	bentWorld = ( bwLen2 > GTAO_BENT_ZERO_LEN2 ) ? ( bentWorld * rsqrt( bwLen2 ) ) : float3( 0.0, 0.0, 0.0 );
	u_AO[ct] = float4( bentWorld * 0.5 + 0.5, saturate( visibility / GTAO_TERM_SCALE ) );
#else
	u_AO[ct] = saturate( visibility / GTAO_TERM_SCALE );
#endif
}
