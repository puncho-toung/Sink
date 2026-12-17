/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2024 Robert Beckebans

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
#include "renderParmSet14.inc.hlsl"


// ---- TRACK K ( WP-K6 ): the blood stage repaired ( the skill screen-space-reflections' list, references/05 ) and its colour
// read moved to WP-K5's chain. t1 is _ssrColor ( last frame's finished picture, R11G11B10F, level 0 half the view ) in the SSR
// form, reached through rpShadowMatrices[ 8..11 ] ( this view's camera space -> last frame's clip, the render origin's move
// folded in ) and rpJitterTexOffset ( the chain's view size, 1 / ( 2 x the image's size ) ), as ssr_trace.cs.hlsl reads it.
// The radiance images are cube maps in this fork ( defect 12 ). rpJitterTexScale: x the march's steps ( r_ssrMaxSteps,
// defect 2 ), y: 0 opaque blood, 1 translucent blood ( defect 6 ), 2 glass SSR without RMAO, 3 glass SSR with RMAO on t7,
// z the frame ( defect 10 ), w the strength's form ( r_ssrBloodTone ) ----
// *INDENT-OFF*
Texture2D t_NormalMap			: register( t0 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_ScreenColor			: register( t1 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_ScreenNormals		: register( t2 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_Depth				: register( t3 VK_DESCRIPTOR_SET( 1 ) );
TextureCube t_RadianceCubeMap1	: register( t4 VK_DESCRIPTOR_SET( 1 ) );
TextureCube t_RadianceCubeMap2	: register( t5 VK_DESCRIPTOR_SET( 1 ) );
TextureCube t_RadianceCubeMap3	: register( t6 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_GlassRmao			: register( t7 VK_DESCRIPTOR_SET( 1 ) );
// ---- TRACK K end ----

SamplerState s_Material			: register( s0 VK_DESCRIPTOR_SET( 2 ) );
SamplerState s_LinearClamp		: register( s1 VK_DESCRIPTOR_SET( 2 ) );

struct PS_IN 
{
	float4 position		: SV_Position;
	float2 texcoord0	: TEXCOORD0_centroid;
	float3 texcoord1	: TEXCOORD1_centroid;
	float3 texcoord2	: TEXCOORD2_centroid;
	float3 texcoord3	: TEXCOORD3_centroid;
	float3 texcoord4	: TEXCOORD4_centroid;
	float4 texcoord5	: TEXCOORD5_centroid;
	float4 color		: COLOR0;
};

struct PS_OUT
{
	float4 color : SV_Target0;
};
// *INDENT-ON*


// ---- TRACK K ( bloodcost, C4, C5, C11 ): the reconstruction in parts: the depth load ( DepthOfPixel, so the march can load a
// sample ahead ), the clip-space point ( ClipOfDepth ), the camera-space point ( CameraOfClip ); ReconstructPositionCS joins
// them with the same arithmetic as before, and a march sample takes its depth alone and its x and y only where it tests the
// start's surface ----
// TRACK K ( bloodcost, C5 ): the depth load alone, so the march can load its next sample's depth a sample ahead
float DepthOfPixel( int2 hitPixel )
{
	// Load returns 0 for any value accessed out of bounds
	// TRACK K ( WP-K6 ): hitPixel counts the viewport's pixels; the render-size images hold the view at its origin
	// ( rpWobbleSkyY.w, rpWobbleSkyZ.w: viewport x1, y1; r_screenFraction puts it off the corner )
	return texelFetch( t_Depth, hitPixel + int2( pc.rpWobbleSkyY.w, pc.rpWobbleSkyZ.w ), 0 ).r;
}

float4 ClipOfDepth( int2 hitPixel, float depth )
{
	float2 uv = ( float2( hitPixel ) + 0.5 ) * pc.rpWindowCoord.xy;	// TRACK K ( WP-K6 ): the texel's centre ( defect 8 )

	// derive clip space from the depth buffer and screen position
	// the sky test comes before the division
	float3 ndc = float3( uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, SkyGuardedDepth( depth, pc.rpProjectionMatrixZ ) );
	float clipW = -pc.rpProjectionMatrixZ.w / ( -pc.rpProjectionMatrixZ.z - ndc.z );

	return float4( ndc * clipW, clipW );
}

float4 ClipOfPixel( int2 hitPixel )
{
	return ClipOfDepth( hitPixel, DepthOfPixel( hitPixel ) );
}

// C8 ( Neon's review, 3 ): the second half, the inverse projection and the vector division as they were, so a march sample
// takes its point by the same expression as before ( C4's depth-alone form saved nothing and is gone )
float3 CameraOfClip( float4 clip )
{
	// camera space position
	float4 csP;
	csP.x = dot4( pc.rpShadowMatrices[0], clip );
	csP.y = dot4( pc.rpShadowMatrices[1], clip );
	csP.z = dot4( pc.rpShadowMatrices[2], clip );
	csP.w = dot4( pc.rpShadowMatrices[3], clip );

	csP.xyz /= csP.w;
	//csP.z = abs( csP.z );	// this is still negative Z like for OpenGL

	return csP.xyz;
}

float3 ReconstructPositionCS( int2 hitPixel )
{
	return CameraOfClip( ClipOfPixel( hitPixel ) );
}

// C8 ( Neon's review, 4 ): a load ahead of the march clamps its position into the view: a sample the march takes lies in
// it ( the loop leaves first ), so its texel is the same; the one after the last may lie outside, and then reads a texel
// that is not used rather than an out-of-bounds one
float PrefetchDepth( float2 p )
{
	return DepthOfPixel( int2( clamp( p, float2( 0.0, 0.0 ), pc.rpWindowCoord.zw - 1.0 ) ) );
}
// ---- TRACK K end ----


float DistanceSquared( float2 a, float2 b )
{
	a -= b;
	return dot( a, a );
}

void Swap( inout float a, inout float b )
{
	float t = a;
	a = b;
	b = t;
}

bool IntersectsDepthBuffer( float z, float minZ, float maxZ, float zThickness )
{
	/*
	 * Based on how far away from the camera the depth is,
	 * adding a bit of extra thickness can help improve some
	 * artifacts. Driving this value up too high can cause
	 * artifacts of its own.
	 */
	const float strideZCutoff = 100.0 * METERS_TO_DOOM;

	//float depthScale = min( 1.0, z * strideZCutoff );
	//z += zThickness + lerp( 0.0, 2.0, depthScale );

	//return ( maxZ >= z ) && ( minZ - zThickness <= z );

	// like original version with negative linear Z
	return ( maxZ >= z - zThickness ) && ( minZ <= z );
}

// ---- TRACK K ( review K-b, stage 2, finding 1 ): whether a scene point is the start's own surface. Low on the start's plane
// is not enough: a corpse lying in its pool and the foot of a wall beside it are low too, and were walked past. The point
// is the start's own surface only if it lies within the tolerance above that plane AND its G-buffer normal ( world space,
// the bumped one ) is within 45 degrees of the plane's: a wall's foot or a body's side is a hit at any height, a bumped floor
// tile still counts as the floor. A pixel without a G-buffer normal is judged by its height alone, as before ----
bool OnStartSurface( float3 scenePoint, float2 viewPixel, float3 rayStart, float3 planeNormal, float planeTolerance, float3 planeNormalWS )
{
	if( dot( scenePoint - rayStart, planeNormal ) > planeTolerance )
	{
		return false;
	}
	const float3 raw = texelFetch( t_ScreenNormals, int2( viewPixel ) + int2( pc.rpWobbleSkyY.w, pc.rpWobbleSkyZ.w ), 0 ).rgb;
	if( dot( raw, raw ) <= 1e-4 )
	{
		return true;
	}
	return dot( normalize( 2.0 * raw - 1.0 ), planeNormalWS ) > 0.7;
}
// ---- TRACK K end ----

// From the Efficient GPU Screen-Space Ray Tracing paper
// By Morgan McGuire and Michael Mara at Williams College 2014
// Released as open source under the BSD 2-Clause License
// http://opensource.org/licenses/BSD-2-Clause

// Returns true if the ray hit something
bool TraceScreenSpaceRay(
	// Camera-space ray origin, which must be within the view volume
	float3 rayStart,

	// Unit length camera-space ray direction
	float3 rayDir,

	// Camera space thickness to ascribe to each pixel in the depth buffer
	float zThickness,

	// Stride samples trades quality for performance
	float _stride,

	// Number between 0 and 1 for how far to bump the ray in stride units
	// to conceal banding artifacts. Not needed if stride == 1.
	float jitter,

	// Maximum number of iterations. Higher gives better images but may be slow
	const float maxSteps,

	// Maximum camera-space distance to trace before returning a miss
	const float maxDistance,

	// Pixel coordinates of the first intersection with the scene
	out float2 hitPixel,

	// Camera space location of the ray hit
	out float3 hitPoint,

	out float3 rayDebug,

	// TRACK K ( review K-b, 4a ): the plane of the surface under the start ( camera space ) and how far in front of it a
	// sample must lie to count; a sample on that plane is the start's own surface and the march goes on past it
	float3 planeNormal,
	float planeTolerance,
	// review K-b, stage 2, 1: the same plane's normal in world space, the G-buffer's space
	float3 planeNormalWS )
{
	// TRACK K ( WP-K6 ): camera space looks down -Z, so the near plane is z = -zNear ( reversed-Z, far at infinity: the
	// projection's z row holds zNear in w ). Upstream compared with +3.0 and '<', true for every visible point: every ray got
	// a negative length, its end behind the eye ( defect 1 )
	const float nearPlaneZ = -abs( pc.rpProjectionMatrixZ.w );

	// Clip to the near plane
	float rayLength = ( rayDir.z > 1e-6 && ( rayStart.z + rayDir.z * maxDistance ) > nearPlaneZ ) ?
					  max( ( nearPlaneZ - rayStart.z ) / rayDir.z, 0.0 ) : maxDistance;

	//float rayLength = 10000;
	float4 rayEnd = float4( rayStart + rayDir * rayLength, 1.0 );

	// Project into homogeneous clip space
	float4 ray4D = float4( rayStart, 1.0 );
	float4 H0;
	H0.x = dot4( ray4D, pc.rpShadowMatrices[4] );
	H0.y = dot4( ray4D, pc.rpShadowMatrices[5] );
	H0.z = dot4( ray4D, pc.rpShadowMatrices[6] );
	H0.w = dot4( ray4D, pc.rpShadowMatrices[7] );

	float4 H1;
	H1.x = dot4( rayEnd, pc.rpShadowMatrices[4] );
	H1.y = dot4( rayEnd, pc.rpShadowMatrices[5] );
	H1.z = dot4( rayEnd, pc.rpShadowMatrices[6] );
	H1.w = dot4( rayEnd, pc.rpShadowMatrices[7] );

	float k0 = 1.0f / H0.w;
	float k1 = 1.0f / H1.w;

	// Switch the original points to values that interpolate linearly in 2D
	float3 Q0 = rayStart * k0;
	float3 Q1 = rayEnd.xyz * k1;

	// Screen-space endpoints
	float2 P0 = H0.xy * k0;
	float2 P1 = H1.xy * k1;

	// Initialize to off screen
	hitPixel = float2( -1.0, -1.0 );

	// If the line is degenerate, make it cover at least one pixel
	// to avoid handling zero-pixel extent as a special case later
	P1 += ( DistanceSquared( P0, P1 ) < 0.0001 ) ? float2( 0.01, 0.01 ) : 0.0;
	float2 delta = P1 - P0;

	// Permute so that the primary iteration is in x to collapse
	// all quadrant-specific DDA cases later
	bool permute = false;
	if( abs( delta.x ) < abs( delta.y ) )
	{
		// This is a more-vertical line
		permute = true;
		delta = delta.yx;
		P0 = P0.yx;
		P1 = P1.yx;
	}

	// From now on, "x" is the primary iteration direction and "y" is the secondary one
	float stepDir = sign( delta.x );
	float invdx = stepDir / delta.x;
	float2 dP = float2( stepDir, delta.y * invdx );

	// Track the derivatives of Q and k
	float3 dQ = ( Q1 - Q0 ) * invdx;
	float dk = ( k1 - k0 ) * invdx;

	const float strideZCutoff = 100.0 * METERS_TO_DOOM;

	// Scale derivatives by the desired pixel stride and then
	// offset the starting values by the jitter fraction
	//float strideScale = 1.0f - min( 1.0f, rayStart.z * strideZCutoff );
	//float stride = 1.0f + strideScale * _stride;
	float stride = _stride;
	dP *= stride;
	dQ *= stride;
	dk *= stride;

	P0 += dP * jitter;
	Q0 += dQ * jitter;
	k0 += dk * jitter;

	// Slide P from P0 to P1, (now-homogeneous) Q from Q0 to Q1, k from k0 to k1
	float3 Q = Q0;
	float  k = k0;

	// We track the ray depth at +/- 1/2 pixel to treat pixels as clip-space solid
	// voxels. Because the depth at -1/2 for a given pixel will be the same as at
	// +1/2 for the previous iteration, we actually only have to compute one value
	// per iteration.
	float stepCount = 0.0;
	float prevZMaxEstimate = rayStart.z;
	float rayZMin = prevZMaxEstimate;
	float rayZMax = prevZMaxEstimate;
	float sceneZMax = rayZMax + 1.0 * METERS_TO_DOOM;

	// P1.x is never modified after this point, so pre-scale it by
	// the step direction for a signed comparison
	float end = P1.x * stepDir;

	// We only advance the z field of Q in the inner loop, since
	// Q.xy is never used until after the loop terminates.

	// TRACK K ( WP-K6 ): the loop leaves when its pixel leaves the view ( defect 9: an out-of-bounds load reads depth 0,
	// which reconstructs to the near plane, so upstream's "sceneZMax != 0" exit never fired )
	bool inside = true;
	// TRACK K ( review K-b, 4a ): whether the last sample's depth is the start's own surface. A ray leaving a slope at a low
	// angle stays within a stride's depth of it for several samples; the loop took that as a hit, the hit was then refused as
	// a self-hit and the pixel showed the probe, rows apart by the stride's phase: the stripes on blood on a slope
	bool sceneOnPlane = false;
	// TRACK K ( review K-b, 4a, the second cause ): a ray that was in front of the depth buffer at one sample and is behind it
	// by more than the thickness at the next crossed a surface inside the stride. Upstream went on and missed it; with the
	// stride of 12 pixels whether a row's rays land within the 2-unit thickness depends on the stride's phase, rows apart:
	// the lines left on the far part of a slope ( gone at r_ssrStride 1 ). The crossing is bisected ( five halvings ) and taken
	// where the ray lies within the thickness behind a surface that is not the start's; a thin object the ray passed behind
	// gives no such point and the march goes on
	bool prevInFront = false;
	// review K-b, stage 2, 8: a sample whose crossing test ran and found nothing ( the ray passed behind a thin object or
	// the view weapon ) keeps the flag of the sample before it for one sample, so a wall crossed in the next stride is
	// still bisected; one sample only, so a ray lost behind a wall does not bisect at every step
	bool carriedFront = false;
	bool crossHit = false;
	float crossIndex = 0.0;
	// TRACK K ( bloodcost, C5 ): each sample's depth is loaded one sample ahead ( the first one here ), so the load's wait
	// overlaps the sample before it; the same texel, read for the same sample, as before ( the position is the loop's own
	// sum, P + dP ). The load after the last sample is not used ( C8: clamped into the view ). C9: one ahead, not C7's two,
	// which saved nothing more
	float nextDepth = PrefetchDepth( permute ? P0.yx : P0 );
	for( float2 P = P0;
			( ( P.x * stepDir ) <= end ) &&
			( stepCount < maxSteps ) &&
			//!IntersectsDepthBuffer( sceneZMax, rayZMin, rayZMax, zThickness ) &&
			( ( rayZMax < sceneZMax - zThickness ) || ( rayZMin > sceneZMax ) || sceneOnPlane );
			P += dP, Q.z += dQ.z, k += dk, stepCount += 1.0 )
	{
		hitPixel = permute ? P.yx : P;
		if( any( hitPixel < 0.0 ) || any( hitPixel >= pc.rpWindowCoord.zw ) )
		{
			inside = false;
			break;
		}
		const float sampleDepth = nextDepth;		// TRACK K ( bloodcost, C5, C9 )
		const float2 nextP = P + dP;
		nextDepth = PrefetchDepth( permute ? nextP.yx : nextP );

		// The depth range that the ray covers within this loop
		// iteration.  Assume that the ray is moving in increasing z
		// and swap if backwards.  Because one end of the interval is
		// shared between adjacent iterations, we track the previous
		// value and then swap as needed to ensure correct ordering
		rayZMin = prevZMaxEstimate;

		// Compute the value at 1/2 pixel into the future
		rayZMax = ( dQ.z * 0.5 + Q.z ) / ( dk * 0.5 + k );
		prevZMaxEstimate = rayZMax;

		if( rayZMin > rayZMax )
		{
			Swap( rayZMin, rayZMax );
		}

		// You may need hitPixel.y = depthBufferSize.y - hitPixel.y; here if your vertical axis
		// is different than ours in screen space
		//hitPixel.x = pc.rpWindowCoord.z - hitPixel.x;
		//hitPixel.y = pc.rpWindowCoord.w - hitPixel.y;

		// TRACK K ( bloodcost, C11 ): the sample's camera-space depth alone ( the w and z rows ); its x and y, the same rows over
		// the same w, only where the ray is not wholly in front of it, the one place they are read. C4 had this and it saved
		// nothing while the march waited on its loads; with each load a sample ahead ( C5 ) the march's arithmetic counts.
		// On RADV the code is the base's: x and y each fuse with the start's subtraction, z does not, as before
		const float4 sceneClip = ClipOfDepth( hitPixel, sampleDepth );		// TRACK K ( bloodcost, C5 )
		const float sceneW = dot4( pc.rpShadowMatrices[3], sceneClip );
		sceneZMax = dot4( pc.rpShadowMatrices[2], sceneClip ) / sceneW;
		// TRACK K ( review K-b, 4a; stage 2, 1: low AND facing as the plane )
		// only where it matters: a sample the ray is wholly in front of neither stops the march nor starts a bisection, so its
		// normal is not read ( the cost: about 90 us on K6's blood floor at 1080p when every low sample read it )
		sceneOnPlane = false;
		if( !( rayZMin > sceneZMax ) )
		{
			const float3 scenePoint = float3( dot4( pc.rpShadowMatrices[0], sceneClip ) / sceneW, dot4( pc.rpShadowMatrices[1], sceneClip ) / sceneW, sceneZMax );
			sceneOnPlane = OnStartSurface( scenePoint, hitPixel, rayStart, planeNormal, planeTolerance, planeNormalWS );
		}

		// ---- TRACK K ( review K-b, 4a, the second cause ): the crossing inside the stride ----
		bool crossTried = false;		// review K-b, stage 2, 8
		if( stride > 1.0 && prevInFront && !sceneOnPlane && rayZMax < sceneZMax - zThickness )
		{
			crossTried = true;
			float lo = max( stepCount - 1.0, -jitter );
			float hi = stepCount;
			bool found = false;
			float at = hi;
			[loop]
			for( int c = 0; c < 5; c++ )
			{
				const float mid = 0.5 * ( lo + hi );
				const float2 midP = P0 + dP * mid;
				const float midZ = ( Q0.z + dQ.z * mid ) / ( k0 + dk * mid );
				const float3 midScene = ReconstructPositionCS( permute ? midP.yx : midP );
				if( midZ > midScene.z )
				{
					lo = mid;			// still in front
				}
				else
				{
					hi = mid;
					if( midZ >= midScene.z - zThickness && !OnStartSurface( midScene, permute ? midP.yx : midP, rayStart, planeNormal, planeTolerance, planeNormalWS ) )
					{
						found = true;	// within the thickness behind a surface that is not the start's
						at = mid;
					}
				}
			}
			// review K-b, stage 2, 3: far away a ray gains more depth over the last bracket ( 12 / 32 of a pixel ) than the
			// thickness, so whether a mid fell within it depended on the stride's phase ( rows again at distance ). The last
			// bracket is taken by the main loop's own test: the ray's depth span across it, from lo ( in front ) to hi
			// ( behind ), overlaps [ surface - thickness, surface ] at hi. A thin object the ray passed behind does not: at lo
			// the ray is already behind it by more than the thickness
			if( !found )
			{
				const float2 hiP = P0 + dP * hi;
				const float3 hiScene = ReconstructPositionCS( permute ? hiP.yx : hiP );
				const float loZ = ( Q0.z + dQ.z * lo ) / ( k0 + dk * lo );
				const float hiZ = ( Q0.z + dQ.z * hi ) / ( k0 + dk * hi );
				if( hiZ <= hiScene.z && loZ >= hiScene.z - zThickness && !OnStartSurface( hiScene, permute ? hiP.yx : hiP, rayStart, planeNormal, planeTolerance, planeNormalWS ) )
				{
					found = true;
					at = hi;
				}
			}
			if( found )
			{
				crossHit = true;
				crossIndex = at;
				break;
			}
		}
		// review K-b, stage 2, 8: a sample that passed behind something keeps the flag before it, for one sample
		const bool inFront = rayZMin > sceneZMax;
		const bool carry = !inFront && crossTried && !carriedFront;
		prevInFront = inFront || carry;
		carriedFront = carry;
		// ---- TRACK K end ----
	}

	// ---- TRACK K ( WP-K6 ): a hit found by a stride of several pixels is refined inside its last stride ( four halvings ),
	// so that a reflected edge does not move in steps of the stride; the hit sample is h = stepCount - 1 ( the loop counts
	// after each body ), the sample before it lay in front of the depth buffer. Positions along the line are linear in the
	// sample index: P, Q and k are P0 + i dP, Q0 + i dQ, k0 + i dk ----
	// Neon's review, 3: no step taken is no hit; the crossing lies between the sample before ( in front ) and half a sample past
	// the hit one ( the loop tests the ray half a sample ahead ); a point counts as "reached" only within the thickness behind
	// the depth buffer, so the search cannot settle on a nearer object the ray passed behind; the refined point is checked
	// once more and the unrefined sample kept where it fails
	const bool hit = crossHit || ( inside && stepCount > 0.0 && !sceneOnPlane && IntersectsDepthBuffer( sceneZMax, rayZMin, rayZMax, zThickness ) );
	float hiIndex = crossHit ? crossIndex : stepCount - 1.0;		// review K-b, 4a: a crossing is refined already
	if( hit && !crossHit && stride > 1.0 )
	{
		const float hitIndex = hiIndex;
		float loIndex = max( hiIndex - 1.0, -jitter );
		hiIndex = hiIndex + 0.5;
		[loop]
		for( int r = 0; r < 4; r++ )
		{
			const float midIndex = 0.5 * ( loIndex + hiIndex );
			const float2 midP = P0 + dP * midIndex;
			const float midZ = ( Q0.z + dQ.z * midIndex ) / ( k0 + dk * midIndex );
			const float3 scenePoint = ReconstructPositionCS( permute ? midP.yx : midP );
			const float sceneZ = scenePoint.z;
			// TRACK K ( review K-b, 4a ): the start's own surface is not reached
			if( midZ <= sceneZ && midZ >= sceneZ - zThickness && !OnStartSurface( scenePoint, permute ? midP.yx : midP, rayStart, planeNormal, planeTolerance, planeNormalWS ) )
			{
				hiIndex = midIndex;		// at the depth buffer, within the thickness behind it
			}
			else
			{
				loIndex = midIndex;
			}
		}
		const float2 endP = P0 + dP * hiIndex;
		const float endZ = ( Q0.z + dQ.z * hiIndex ) / ( k0 + dk * hiIndex );
		const float3 endPoint = ReconstructPositionCS( permute ? endP.yx : endP );
		const float endScene = endPoint.z;
		if( !( endZ <= endScene + 0.5 * zThickness && endZ >= endScene - zThickness ) || OnStartSurface( endPoint, permute ? endP.yx : endP, rayStart, planeNormal, planeTolerance, planeNormalWS ) )
		{
			hiIndex = hitIndex;
		}
	}
	const float2 hitP = P0 + dP * hiIndex;
	hitPixel = permute ? hitP.yx : hitP;
	hitPoint = ( Q0 + dQ * hiIndex ) * ( 1.0f / ( k0 + dk * hiIndex ) );

	//rayDebug.xyz = _float3( stepCount );

	return hit;
	// ---- TRACK K end ----
}


float2 GetSampleVector( float3 reflectionVector )
{
	float2 normalizedOctCoord = octEncode( reflectionVector );
	float2 normalizedOctCoordZeroOne = ( normalizedOctCoord + _float2( 1.0 ) ) * 0.5;

	return normalizedOctCoordZeroOne;
}

// ---- TRACK K ( bloodcost, C3 ): the probe's colour along the world mirror direction, the parallax box correction by the
// portal area's bounds where the view uses a local cube map; main's own code before, moved here unchanged ----
float3 ProbeRadiance( float3 globalPosition, float3 reflectionVector, float mip )
{
	// TRACK K ( WP-K6 ): directions into the cube maps ( defect 12 ), not octahedral coordinates
	float3 probeDir = reflectionVector;

	float3 rayStart = globalPosition;

#if 1
	// parallax box correction using portal area bounds
	float hitScale = 0.0;
	float3 bounds[2];
	bounds[0].x = pc.rpWobbleSkyX.x;
	bounds[0].y = pc.rpWobbleSkyX.y;
	bounds[0].z = pc.rpWobbleSkyX.z;

	bounds[1].x = pc.rpWobbleSkyY.x;
	bounds[1].y = pc.rpWobbleSkyY.y;
	bounds[1].z = pc.rpWobbleSkyY.z;

	// we can't start inside the box so move this outside and use the reverse path
	rayStart += reflectionVector * 10000.0;

	// only do a box <-> ray intersection test if we use a local cubemap
	if( ( pc.rpWobbleSkyX.w > 0.0 ) && AABBRayIntersection( bounds, rayStart, -reflectionVector, hitScale ) )
	{
		float3 hitPoint = rayStart - reflectionVector * hitScale;

		// pc.rpWobbleSkyZ is cubemap center
#if 1
		probeDir = hitPoint - pc.rpWobbleSkyZ.xyz;		// TRACK K ( WP-K6 ): a direction into the cubes
#else
		// this should look better but only works in the case all 3 probes are in this area bbox
		octCoord0 = GetSampleVector( hitPoint - pc.rpTexGen0S.xyz );
		octCoord1 = GetSampleVector( hitPoint - pc.rpTexGen0T.xyz );
		octCoord2 = GetSampleVector( hitPoint - pc.rpTexGen0Q.xyz );
#endif
	}
#endif

	float3 radiance = t_RadianceCubeMap1.SampleLevel( s_LinearClamp, probeDir, mip ).rgb * pc.rpLocalLightOrigin.x;
	radiance += t_RadianceCubeMap2.SampleLevel( s_LinearClamp, probeDir, mip ).rgb * pc.rpLocalLightOrigin.y;
	radiance += t_RadianceCubeMap3.SampleLevel( s_LinearClamp, probeDir, mip ).rgb * pc.rpLocalLightOrigin.z;
	return radiance;
}
// ---- TRACK K end ----

void main( PS_IN fragment, out PS_OUT result )
{
	const bool isGlass = ( pc.rpJitterTexScale.y > 1.5 );
	const bool hasGlassRmao = ( pc.rpJitterTexScale.y > 2.5 );
	const bool blendDeferredNormals = ( pc.rpJitterTexScale.y > 0.5 ) && !isGlass;

	// globalPosition, rpGlobalEyePos and the probe parms (rpWobbleSky*, rpTexGen0*) are relative
	// to the render origin (eye-centred world axes)
	float3 globalPosition = fragment.texcoord5.xyz;
	float3 globalView = normalize( globalPosition - pc.rpGlobalEyePos.xyz );
	const float3 toEyeWS = -globalView;

	// Material.cpp converts twoSided reflection materials to CT_FRONT_SIDED with shouldCreateBackSides, so back-side
	// triangles already have reversed winding, negated normals, and re-derived tangents; do not flip interpolated normals
	// per-pixel (which creates a reflection seam and Specular AA ring on curved glass silhouettes).
	const float3 geoNormalWS = normalize( float3( fragment.texcoord2.z, fragment.texcoord3.z, fragment.texcoord4.z ) );

	float4 bump = t_NormalMap.Sample( s_Material, fragment.texcoord0 ) * 2.0f - 1.0f;

	// RB begin
	float3 localNormal;
#if defined(USE_NORMAL_FMT_RGB8)
	localNormal = float3( bump.rg, 0.0f );
#else
	localNormal = float3( bump.wy, 0.0f );
#endif
	// RB end
	localNormal.z = sqrt( max( 0.0f, 1.0f - dot3( localNormal, localNormal ) ) );	// TRACK K ( WP-K6 ): no NaN ( Neon's review, 1 )

	float3 globalNormal;

	globalNormal.x = dot3( localNormal, fragment.texcoord2 );
	globalNormal.y = dot3( localNormal, fragment.texcoord3 );
	globalNormal.z = dot3( localNormal, fragment.texcoord4 );

	// ---- TRACK K ( WP-K6 ): defect 6. An opaque material wrote this pixel's G-buffer normal itself: its own normal, not a
	// blend of it with itself. A translucent one ( the blood decals ) blends its bump onto the surface beneath in its own
	// tangent frame ( whiteout there ); the world-space whiteout was exact on level floors only and flipped ceilings.
	// Dedicated glass SSR skips blending background opaque G-buffer normals onto the glass pane. ----
	globalNormal = normalize( globalNormal );
	if( blendDeferredNormals )
	{
		// review K-b ( Neon's K6 review, 4 ): a pixel without a G-buffer normal holds 0, which decodes to ( -1, -1, -1 ), not to
		// nothing: the stored value is tested before the decode, as the hit's and the start's normals are
		const float3 screenNormalRaw = t_ScreenNormals.Load( int3( int2( fragment.position.xy ), 0 ) ).rgb;
		const float3 screenNormalWS = 2.0 * screenNormalRaw - 1.0;
		const float screenLength = ( dot( screenNormalRaw, screenNormalRaw ) > 1e-4 ) ? length( screenNormalWS ) : 0.0;
		// the rows hold the world x, y and z of T, B and N; taken as orthonormal, their transpose takes world to tangent space.
		// Where the surface beneath faces away from the decal's frame ( a corner, an edge pixel ) the decal keeps its own
		const float3 baseTangent = fragment.texcoord2 * screenNormalWS.x + fragment.texcoord3 * screenNormalWS.y + fragment.texcoord4 * screenNormalWS.z;
		if( screenLength > 1e-4 && baseTangent.z > 1e-4 * screenLength )
		{
			const float3 blended = normalize( float3( baseTangent.xy + localNormal.xy, baseTangent.z * localNormal.z ) );
			globalNormal = normalize( float3( dot( fragment.texcoord2, blended ), dot( fragment.texcoord3, blended ), dot( fragment.texcoord4, blended ) ) );
		}
	}
	// ---- TRACK K end ----

	// Glass roughness from RMAO .r (clean fallback 0.045 when no RMAO stage is bound); blood keeps 0.04 base roughness
	const float baseRoughness = isGlass
								? ( hasGlassRmao ? clamp( t_GlassRmao.Sample( s_Material, fragment.texcoord0 ).r, 0.045, 0.98 ) : 0.045 )
								: 0.04;

	float3 reflectionVector = reflect( globalView, globalNormal );
	reflectionVector = normalize( reflectionVector );

	const float3 mirrorWS = reflectionVector;		// the world mirror direction, for the horizon fade

	// TRACK K ( bloodcost, C3 ): the probe's colour is taken after the screen trace ( ProbeRadiance, the same arithmetic ), so
	// its three values are not held through the march

#if USE_SSR
	// Screen Space Reflections
	// ---- TRACK K ( WP-K6 ): the stage's own trace ( the blood is translucent: not in the G-buffer, so WP-K5's resolved
	// reflection under it is the floor's ), repaired; the hit's colour from WP-K5's chain, last frame's picture ----

	float3 rayStart;
	float3 rayDir;

	float3 viewNormal;

	// world -> view: the back end sets the view's own matrix for this stage ( defect 3: the space's model-view turned the
	// normal of any rotated surface wrongly ) and puts the space's back after it
	viewNormal.x = dot3( pc.rpModelViewMatrixX, globalNormal );
	viewNormal.y = dot3( pc.rpModelViewMatrixY, globalNormal );
	viewNormal.z = dot3( pc.rpModelViewMatrixZ, globalNormal );
	viewNormal = normalize( viewNormal );

	const float2 viewOrigin = float2( pc.rpWobbleSkyY.w, pc.rpWobbleSkyZ.w );
	const float2 viewPixel = fragment.position.xy - viewOrigin;
	// Glass reconstructs its ray origin from its own rasterized fragment depth rather than background opaque t_Depth
	rayStart = isGlass
			   ? CameraOfClip( ClipOfDepth( int2( viewPixel ), fragment.position.z ) )
			   : ReconstructPositionCS( int2( viewPixel ) );
	// the sky, or a multisampled edge pixel whose single-sampled centre is the sky, traces nothing ( Neon's design read, B3, G2 );
	// glass panes may sit in front of sky and are valid whenever their own fragment depth is finite
	const bool startOnSurface = isGlass
								? ( fragment.position.z != DEPTH_CONVENTION_CLEAR )
								: ( texelFetch( t_Depth, int2( fragment.position.xy ), 0 ).r != DEPTH_CONVENTION_CLEAR );

	float3 V;
	V = normalize( rayStart );
	reflectionVector = reflect( V, viewNormal );
	rayDir = normalize( reflectionVector );

	// use forward vector instead of V to avoid bending
	float vDotR = ( dot3( float3( 0, 0, 1 ), reflectionVector ) );

	const float maxSteps = pc.rpJitterTexScale.x;
	const float maxDistance = pc.rpGlobalLightOrigin.y * METERS_TO_DOOM;

	float2 hitPixel;
	float3 hitPoint;
	float3 rayDebug = float3( 0, 0, 1 );
	bool intersection = false;

	// r_ssrJitter 0 ( the default ): a fixed offset of one stride, nothing moves on a still camera; above 0 the noise moves
	// with the frame ( defect 10 ), for TAA to average
	float jitter = 1.0;
	if( pc.rpGlobalLightOrigin.w > 0.0 )
	{
		jitter = lerp( 1.0, InterleavedGradientNoiseAnim( fragment.position.xy, pc.rpJitterTexScale.z ), pc.rpGlobalLightOrigin.w );
	}

	// the surface under the start ( the G-buffer's normal, in view space ): a ray the bump turns below it would hit that
	// surface itself; such rays are not traced, and a hit must lie in front of that plane ( on the rig: rows of self-hits,
	// stripes on blood on a slope )
	// TRACK K ( review K-b, 4a ): the plane is the decal's own geometric normal ( its triangle lies on that surface ), not the
	// G-buffer's: the surface beneath writes its BUMPED normal there, which tilts the plane by the bump, so self-hits on a
	// bumped floor passed the test and true hits failed it. The march goes on past samples on this plane
	const float3 startNormal = normalize( float3( dot3( pc.rpModelViewMatrixX, geoNormalWS ), dot3( pc.rpModelViewMatrixY, geoNormalWS ), dot3( pc.rpModelViewMatrixZ, geoNormalWS ) ) );
	const float planeTolerance = 1.0 + 0.01 * length( rayStart );
	const float glassSsrFade = isGlass ? saturate( ( 0.60 - baseRoughness ) / 0.15 ) : 1.0;
	if( vDotR <= 0 && startOnSurface && dot( rayDir, startNormal ) > 0.02 && glassSsrFade > 0.0 )
	{
		intersection = TraceScreenSpaceRay(
						   rayStart,
						   rayDir,
						   pc.rpGlobalLightOrigin.z,	// zThickness
						   pc.rpGlobalLightOrigin.x,	// stride
						   jitter,					// jitter
						   maxSteps,				// max steps
						   maxDistance,				// max Distance
						   hitPixel,
						   hitPoint,
						   rayDebug,
						   startNormal,
						   planeTolerance,
						   geoNormalWS );		// review K-b, stage 2, 1
	}

	// Specular AA (Tokuyoshi T1 normal variance + reflection divergence): computed post-march in uniform
	// control flow so bloodRoughness/reflSpread are not held live across the SSR ray-march loop.
	const float specAASigma2 = pc.rpLocalLightOrigin.w;
	float bloodRoughness = isGlass ? baseRoughness : 0.0;
	float reflSpread = 0.0;
	if( specAASigma2 > 0.0 )
	{
		const float3 gnDx = ddx( globalNormal );
		const float3 gnDy = ddy( globalNormal );
		const float specAAKernel = min( 2.0 * specAASigma2 * ( dot( gnDx, gnDx ) + dot( gnDy, gnDy ) ), 0.18 );
		const float3 rDx = ddx( mirrorWS );
		const float3 rDy = ddy( mirrorWS );
		reflSpread = sqrt( max( dot( rDx, rDx ) + dot( rDy, rDy ), 0.0 ) );
		const float r0 = baseRoughness;
		const float r0_4 = r0 * r0 * r0 * r0;
		bloodRoughness = sqrt( sqrt( saturate( r0_4 + specAAKernel ) ) );
	}

	float3 radiance = ProbeRadiance( globalPosition, mirrorWS, clamp( bloodRoughness * 9.0, 0.0, 9.0 ) );		// TRACK K ( bloodcost, C3 )

	// the hit pixel's own surface ( the ray's point can lie up to the thickness behind it ), not the sky
	// review K-b ( Neon's K6 review, 2 ): a hit off the viewport or on the sky is no hit ( the test only skipped the
	// reconstruction before, and the ray's own point went on to the chain )
	const int2 hitTexel = int2( floor( hitPixel + viewOrigin ) );
	if( intersection )
	{
		const bool inViewport = all( hitPixel >= 0.0 ) && all( hitPixel < pc.rpWindowCoord.zw );
		if( inViewport && texelFetch( t_Depth, hitTexel, 0 ).r != DEPTH_CONVENTION_CLEAR )
		{
			hitPoint = ReconstructPositionCS( int2( floor( hitPixel ) ) );
			// in front of the start's own plane by more than a unit and a hundredth of the distance, else a self-hit;
			// review K-b, stage 2, 1: or lower, on a surface that does not face as that plane ( a body in the pool, a wall's foot ).
			// For glass, also reject hits strictly behind the pane's plane so background geometry cannot bleed into reflections.
			intersection = !OnStartSurface( hitPoint, floor( hitPixel ), rayStart, startNormal, planeTolerance, geoNormalWS )
						   && ( !isGlass || dot( hitPoint - rayStart, startNormal ) > 0.0 );
		}
		else
		{
			intersection = false;
		}
	}
	if( intersection )
	{
		// the hit in last frame's picture: through last frame's matrix into the chain's view ( ssr_trace.cs.hlsl )
		const float4 hitCS = float4( hitPoint, 1.0 );
		const float4 prevClip = float4( dot( pc.rpShadowMatrices[8], hitCS ), dot( pc.rpShadowMatrices[9], hitCS ),
										dot( pc.rpShadowMatrices[10], hitCS ), dot( pc.rpShadowMatrices[11], hitCS ) );
		const float2 chainSize = pc.rpJitterTexOffset.xy;
		float2 q = float2( -1.0, -1.0 );
		if( prevClip.w > 1e-4 )
		{
			q = float2( ( prevClip.x / prevClip.w * 0.5 + 0.5 ) * chainSize.x, ( 0.5 - prevClip.y / prevClip.w * 0.5 ) * chainSize.y );
		}
		if( q.x >= 0.0 && q.y >= 0.0 && q.x <= chainSize.x && q.y <= chainSize.y )
		{
			// the weight ( defect 4 ): fades at the nearer of this frame's and last frame's screen edges ( 5 % of the height,
			// WP-K5's ), over the last quarter of the ray's reach, and none on the back of a surface
			const float2 border = min( hitPixel, pc.rpWindowCoord.zw - hitPixel );
			const float2 prevBorder = min( q, chainSize - q );
			const float edge = saturate( min( min( border.x, border.y ) / max( 0.05 * pc.rpWindowCoord.w, 1.0 ), min( prevBorder.x, prevBorder.y ) / max( 0.05 * chainSize.y, 1.0 ) ) );
			const float travel = length( hitPoint - rayStart );
			const float distanceFade = saturate( ( 1.0 - travel / max( maxDistance, 1.0 ) ) * 4.0 );
			const float3 hitNormalRaw = t_ScreenNormals.Load( int3( hitTexel, 0 ) ).xyz;
			float3 hitNormal = hitNormalRaw * 2.0 - 1.0;
			hitNormal = float3( dot3( pc.rpModelViewMatrixX, hitNormal ), dot3( pc.rpModelViewMatrixY, hitNormal ), dot3( pc.rpModelViewMatrixZ, hitNormal ) );
			// a hit pixel without a G-buffer normal ( the clear, 0, decodes to -1 ) is not judged a back face ( Neon's review, 8 )
			const bool hasNormal = dot( hitNormalRaw, hitNormalRaw ) > 1e-4;
			const float frontFace = ( !hasNormal || dot( hitNormal, rayDir ) < 0.0 ) ? 1.0 : 0.0;
			// rays near the camera plane fade out rather than end at it ( only rays away from the camera are traced )
			const float awayFade = saturate( -rayDir.z * 10.0 );
			const float weight = edge * edge * ( 3.0 - 2.0 * edge ) * distanceFade * frontFace * awayFade * glassSsrFade;

			float colorMip = 0.0;
			if( specAASigma2 > 0.0 || isGlass )
			{
				const float alpha = bloodRoughness * bloodRoughness;
				const float tanHalf = alpha * sqrt( 0.41421356 / max( 1.0 - 1.41421356 * alpha * alpha, 0.05 ) );
				const float tanLobe = max( tanHalf, 0.5 * reflSpread );
				const float pixelsPerUnit = abs( pc.rpShadowMatrices[5].y );
				const float radiusPixels = travel * tanLobe * pixelsPerUnit * ( chainSize.y * pc.rpWindowCoord.y ) / max( prevClip.w, 1e-3 );
				colorMip = clamp( log2( max( 2.0 * radiusPixels, 1.0 ) ), 0.0, 5.0 );
			}
			const float3 hitRadiance = t_ScreenColor.SampleLevel( s_LinearClamp, q * pc.rpJitterTexOffset.zw, colorMip ).rgb;
			// only finite, non-negative colour ( the chain is scrubbed; a positive test lets no NaN through )
			if( weight > 0.0 && all( hitRadiance >= 0.0 ) && all( hitRadiance <= 65504.0 ) )
			{
				radiance = lerp( radiance, hitRadiance, weight );
			}
		}
	}
	// ---- TRACK K end ----
#else
	const float specAASigma2 = pc.rpLocalLightOrigin.w;
	float bloodRoughness = isGlass ? baseRoughness : 0.0;
	if( specAASigma2 > 0.0 )
	{
		const float3 gnDx = ddx( globalNormal );
		const float3 gnDy = ddy( globalNormal );
		const float specAAKernel = min( 2.0 * specAASigma2 * ( dot( gnDx, gnDx ) + dot( gnDy, gnDy ) ), 0.18 );
		const float r0 = baseRoughness;
		const float r0_4 = r0 * r0 * r0 * r0;
		bloodRoughness = sqrt( sqrt( saturate( r0_4 + specAAKernel ) ) );
	}
	float3 radiance = ProbeRadiance( globalPosition, mirrorWS, clamp( bloodRoughness * 9.0, 0.0, 9.0 ) );		// TRACK K ( bloodcost, C3 )
#endif

	// give it a red blood tint
	//radiance *= float3( 0.5, 0.25, 0.25 );

	// ---- TRACK K ( WP-K6 ): the strength ( defect 5 ). r_ssrBloodTone 1 ( default ): the reflection is weighted as the forward
	// shader weights any non-metal's: Schlick's Fresnel with F0 0.04 ( capped at 0.85 ), on the linear radiance, nothing clamped. 0: upstream's
	// curve, sRGBToLinearRGB on linear radiance ( clamped at 1 ). Glass SSR always uses linear Schlick Fresnel weighted by bloodRoughness. ----
	float glassFresnelHoriz = 1.0;
	if( isGlass || pc.rpJitterTexScale.w > 0.5 )
	{
		// Schlick's Fresnel with its roughness form ( BRDF.inc.hlsl Fresnel_SchlickRoughness ):
		// blood ( r_ssrBloodTone 1 ) uses wet roughness 0.15 ( 0.04 seen from above, at most 0.85 at grazing );
		// glass uses per-pixel bloodRoughness from t_GlassRmao so clean glass reflects crisply while grime attenuates grazing Fresnel;
		// and the forward shader's horizon fade on the geometric normal, so no ray turned under the surface reflects
		const float cosTheta = saturate( dot( toEyeWS, globalNormal ) );
		const float m = 1.0 - cosTheta;
		const float fresnelRoughness = isGlass ? bloodRoughness : 0.15;
		const float f1 = 0.04 + ( max( 1.0 - fresnelRoughness, 0.04 ) - 0.04 ) * ( m * m ) * ( m * m ) * m;
		const float fresnel = isGlass ? ( ( 2.0 * f1 ) / ( 1.0 + f1 ) ) : f1;
		float horiz = saturate( 1.0 + dot( mirrorWS, geoNormalWS ) );
		horiz *= horiz;
		const float fresnelHoriz = fresnel * horiz;
		radiance *= fresnelHoriz;
		if( isGlass )
		{
			glassFresnelHoriz = fresnelHoriz;
			// Chroma-gated volumetric tint scatter for colored/glowing glass tubes (e.g. alphalabs2 bio-tubes with
			// _color cyan on glass1 + makealpha dst_alpha blend). Neutral clear windows (Parm0..2 = 1,1,1 -> chroma 0)
			// add 0 so outdoor_glass1 stays crystal-clear with pure SSR; fading shards (vertexColor -> 0) fade to 0.
			const float3 tintRgb = max( fragment.color.rgb, float3( 0.0, 0.0, 0.0 ) );
			const float tintChroma = max( tintRgb.r, max( tintRgb.g, tintRgb.b ) )
								   - min( tintRgb.r, min( tintRgb.g, tintRgb.b ) );
			const float glassTintGlow = 0.22 * saturate( tintChroma * 2.5 ) * ( 0.25 + 0.75 * fresnel ) * horiz;
			radiance += glassTintGlow * tintRgb;
		}
	}
	else
	{
		// make this really dark although it is already in linear RGB
		radiance = sRGBToLinearRGB( radiance.xyz );
	}
	// ---- TRACK K end ----

	// TRACK K ( WP-K6 ): the blood is drawn before TAA and the chain: only finite, non-negative colour reaches the frame
	// ( Neon's review, 1; a positive test, so a NaN fails it )
	radiance = ( all( radiance >= 0.0 ) && all( radiance <= 65504.0 ) ) ? radiance : float3( 0.0, 0.0, 0.0 );
	if( isGlass )
	{
		// Premultiplied Fresnel over-blend (blend gl_one, gl_one_minus_src_alpha): dst*(1 - F*horiz*vAlpha) + F*horiz*L*vRGB
		const float safeFresnelHoriz = ( glassFresnelHoriz >= 0.0 && glassFresnelHoriz <= 1.0 ) ? glassFresnelHoriz : 0.0;
		const float outAlpha = saturate( safeFresnelHoriz * fragment.color.a );
		result.color = float4( radiance * fragment.color.rgb, outAlpha );
	}
	else
	{
		result.color = float4( radiance, 1.0 ) * fragment.color;
	}
}
