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

// ssr_trace.cs.hlsl - TRACK K ( WP-K5 ): the reflections' trace, resolve and debug views ( SsrPass.h; lanes/k/K5/NOTES.md ).
//   PASS 0  the trace: one mirror ray a half-size texel h of the view, from the view pixel 2h ( fixed: no history ), by the
//           Hi-Z march of the skill screen-space-reflections ( ssr_common.hlsli: ray_setup, march_hiz, hit_confidence, here
//           in the engine's render-origin-relative world and reversed-Z ), its hit's colour read from last frame's chain
//           ( _ssrColor ) at a level chosen by the roughness lobe's width over the ray's length. Out premultiplied:
//           ( colour x confidence, confidence ), _ssrTrace
//   PASS 1  the resolve: each view pixel takes the four nearest half-size results weighted by depth and normal agreement,
//           still premultiplied, times the fade toward the roughness cutoff on its OWN roughness; _ssrResolved at the render
//           size, at the view's origin + pixel ( the forward's SSR twins read it at their SV_Position )
//   PASS 2  r_ssrDebug 4 ( the resolved colour ), 5 ( its coverage ), 6 ( the trace ) into the debug image
//   PASS 3  the trace with its hit's position in place of its colour ( r_ssrTestHitPosition, a gate: ssrDump reads it )
// Pixels are the VIEW's, counted from its top-left ( r_screenFraction ): the render-size images ( _cszBuffer, _currentNormals,
// _ssrResolved ) are read and written at viewOrigin + pixel, the pass's own ( _ssrDepth, _ssrTrace, the chain ) by the view's
// pixel. Depth is reversed-Z with the far plane at infinity: device z = zNear / distance, 0 is the far plane ( GLMatrix.cpp ).

#include "vulkan.hlsli"

// *INDENT-OFF*
struct SsrTraceConstants
{
	float4	clipFromWorld[4];		// rows: the matrix that rasterized the depth ( worldSpace.mvp, jitter included )
	float4	worldFromClip[4];		// its inverse
	float4	prevClipFromWorld[4];	// last frame's unjittered MVP with the render origin's move folded in ( as the motion vectors )
	float4	eye;					// xyz the eye ( render-origin relative ), w zNear
	float4	viewSize;				// the view's width, height, 1 / width, 1 / height
	int4	viewOrigin;				// xy the view's top-left pixel in the render-size images; zw the trace's ( half ) size
	float4	chain;					// xy the chain's view size ( last frame's ), zw 1 / ( 2 x the chain image's width, height )
	float4	parms0;					// x the longest ray ( units ), y the roughness cutoff, z its fade width, w thickness ( units )
	float4	parms1;					// x thickness per unit of distance, y origin bias per unit, z screen-edge fade ( of the height ), w ray-end fade ( of the length )
	float4	parms2;					// x, y the toward-the-eye fade's start and end, z the lobe constant, w the pixels per unit at distance 1
	int4	parms3;					// x the march's iterations, y its coarsest level, z the debug mode ( PASS 2 ), w the chain's coarsest level
};
cbuffer c_Ssr : register( b0 )
{
	SsrTraceConstants g_Ssr;
};				// a cbuffer as the engine's other compute constants ( Neon's review, 6 )

#if PASS == 0 || PASS == 3
#define FROXEL_FOG_SET 0
#include "froxel_fog.inc.hlsl"
Texture2D<float>	t_Depth0		: register( t0 );	// _cszBuffer mip 0: the single-sampled depth, the render size
Texture2D<float>	t_DepthPyr		: register( t1 );	// _ssrDepth: pixel levels 1 .. 7 in mips 0 .. 6, the view's cells
Texture2D<float4>	t_Normals		: register( t2 );	// _currentNormals: rgb the normal * 0.5 + 0.5, a the roughness ( 1 untagged )
Texture2D<float4>	t_Chain			: register( t3 );	// _ssrColor: last frame's picture, 6 levels
Texture2D<float>	t_PrevDepthPyr	: register( t4 );	// _ssrDepth prev: last frame's nearest-depth pyramid
Texture3D<float4>	t_FroxelResolved : register( t16 );	// WP-R7: m_Resolved[m_ResolvedIndex] ( sigma_s * L_in, sigma_t ) * storeScale
SamplerState		s_LinearClamp : register( s0 );
VK_IMAGE_FORMAT( "rgba16f" ) RWTexture2D<float4> u_Out : register( u0 );	// _ssrTrace
#elif PASS == 1
Texture2D<float>	t_Depth0	: register( t0 );
Texture2D<float4>	t_Normals	: register( t2 );
Texture2D<float4>	t_Trace		: register( t4 );	// _ssrTrace
VK_IMAGE_FORMAT( "rgba16f" ) RWTexture2D<float4> u_Out : register( u0 );	// _ssrResolved
#elif PASS == 2
Texture2D<float4>	t_Trace		: register( t4 );
Texture2D<float4>	t_Resolved	: register( t5 );
VK_IMAGE_FORMAT( "rgba8" ) RWTexture2D<float4> u_Out : register( u0 );		// _ssrDebug
#else	// PASS 4 ( K5b, form A ): the wake test
Texture2D<float>	t_Depth0	: register( t0 );
Texture2D<float4>	t_Normals	: register( t2 );
RWByteAddressBuffer	u_Count		: register( u0 );	// the view's smooth tagged start pixels
groupshared uint	gs_WakeCount;
#endif
// *INDENT-ON*

#if PASS != 2
// ---- the depth convention ( the skill's region "depth", SSR_REVERSE_Z 1 ) ----
#define SSR_DEPTH_FAR 0.0
bool	SSR_IsNearer( float a, float b )
{
	return a > b;
}
bool	SSR_MovesAway( float dz )
{
	return dz < 0.0;
}
float	SSR_Distance( float deviceZ )		// the distance in front of the eye ( clip w )
{
	return g_Ssr.eye.w / max( deviceZ, 1e-20 );
}

float	SsrLoadDepth0( int2 pixel )			// a view pixel's depth
{
	// review K-b ( Carbon 1 ): the view weapon's squeezed depth ( above 0.75, BloomPass's bound ) is the far plane here: a ray
	// passes behind the weapon, never hits it, and its colour is never fetched ( the pyramid, ssr_reduce.cs.hlsl, agrees )
	const float z = t_Depth0.Load( int3( g_Ssr.viewOrigin.xy + pixel, 0 ) );
	return ( z > 0.75 ) ? SSR_DEPTH_FAR : z;
}

float4	SsrLoadNormalRoughness( int2 pixel )		// xyz the unit normal ( up where the stored one is degenerate ), w the roughness: one load
{
	const float4 g = t_Normals.Load( int3( g_Ssr.viewOrigin.xy + pixel, 0 ) );
	// review K-b ( the Qwen wave, Neon's NEW-1 ): a pixel no lit stage wrote ( an emissive-only panel, a screen ) holds the clear,
	// rgb 0, which decodes to ( -1, -1, -1 ), not to nothing: the stored value is tested before the decode, as the blood stage
	// does ( 3e8f71bc ). No normal is ( 0, 0, 0 ): a hit there faces no way ( SsrAcceptHit takes it ) and has no plane to move to
	if( dot( g.rgb, g.rgb ) <= 1e-4 )
	{
		return float4( 0.0, 0.0, 0.0, g.a );
	}
	const float3 n = g.rgb * 2.0 - 1.0;
	const float len = length( n );
	return float4( ( len > 1e-4 ) ? n / len : float3( 0.0, 0.0, 1.0 ), g.a );
}

// view pixel ( continuous, top-left origin ) and device depth <-> the render-origin-relative world ( ndc.y = 1 - 2 v, as
// motionBlur.ps.hlsl and froxel_apply.vs.hlsl read the engine's clip space )
float3	SsrUnproject( float3 p )
{
	const float4 ndc = float4( p.x * g_Ssr.viewSize.z * 2.0 - 1.0, 1.0 - p.y * g_Ssr.viewSize.w * 2.0, p.z, 1.0 );
	const float4 w = float4( dot( g_Ssr.worldFromClip[0], ndc ), dot( g_Ssr.worldFromClip[1], ndc ), dot( g_Ssr.worldFromClip[2], ndc ), dot( g_Ssr.worldFromClip[3], ndc ) );
	return w.xyz / ( abs( w.w ) > 1e-20 ? w.w : 1e-20 );
}

float4	SsrClip( float3 x )
{
	const float4 h = float4( x, 1.0 );
	return float4( dot( g_Ssr.clipFromWorld[0], h ), dot( g_Ssr.clipFromWorld[1], h ), dot( g_Ssr.clipFromWorld[2], h ), dot( g_Ssr.clipFromWorld[3], h ) );
}

float3	SsrProject( float3 x )				// ( pixel.x, pixel.y, device z ): all three are linear along a projected line
{
	const float4 c = SsrClip( x );
	const float invW = 1.0 / c.w;
	return float3( ( c.x * invW * 0.5 + 0.5 ) * g_Ssr.viewSize.x, ( 0.5 - c.y * invW * 0.5 ) * g_Ssr.viewSize.y, c.z * invW );
}
#endif

#if PASS == 0 || PASS == 3
// the march's level 0 is the depth itself at the view's origin + cell; levels 1 .. 7 the pyramid's cells, the view's
float	SsrLoadHiZ( int2 cell, int level )
{
	return ( level == 0 ) ? SsrLoadDepth0( cell ) : t_DepthPyr.Load( int3( cell, level - 1 ) );
}

float	SsrSafeRcp( float x )
{
	return 1.0 / ( abs( x ) > 1e-7 ? x : ( x >= 0.0 ? 1e-7 : -1e-7 ) );
}

float	SsrThickness( float sceneDistance )
{
	return g_Ssr.parms0.w + g_Ssr.parms1.x * sceneDistance;
}

// TRACK K ( K5b ): a level-0 candidate is a hit only on a surface that faces the ray, and, within 2 pixels of the ray's start,
// only on another surface than the start's ( its normal turned by more than about 18 degrees ). A candidate that is not goes on
// marching: before K5b the trace stopped there and wrote nothing ( black dashes where a floor ray met the wall at its foot )
bool	SsrAcceptHit( float3 o, int2 cell, float2 hitXY, float3 dirWorld, float3 startNormal, out float3 outHitNormal )
{
	const float3 n = SsrLoadNormalRoughness( cell ).xyz;
	outHitNormal = n;
	if( !( dot( n, dirWorld ) <= 0.0 ) )
	{
		return false;							// the back of a surface: the ray leaves it ( a positive test: NaN fails it )
	}
	const bool nearStart = abs( hitXY.x - o.x ) < 2.0 && abs( hitXY.y - o.y ) < 2.0;
	return !nearStart || dot( n, startNormal ) < 0.95;
}

// the skill's region "march_hiz": in a cell whose nearest surface is still behind the ray, jump to the cell's exit and climb;
// where the ray reaches that nearest depth inside the cell, move to it and descend; at level 0 a ray behind a surface is a hit
// within the surface's assumed thickness, else it passed behind a thin object and goes on. Cells are clamped inside the view
// ( the screen clip ends a ray exactly on the view's edge ).
// TRACK K ( K5b, the dashes ): a climb that fails ( the coarser cell's nearest surface is not behind the ray ) costs no step of
// r_ssrTraceSteps, and the march does not climb again into the cell it just failed in. Before K5b a ray grazing a surface spent
// every second step on such a climb, and rays from the foot of a mirror pillar ran out of steps ( one in two, by the start's
// sub-pixel phase: the dashes ). The loop is bounded: a failed climb follows a step or a descent, so at most 2 x the steps + 8
bool	SsrMarchHiZ( float3 o, float3 d, float3 dirWorld, float3 startNormal, out float3 hitPos, out float hitT, out float3 outHitNormal, out int2 outHitCell )
{
	const float3 invD = float3( SsrSafeRcp( d.x ), SsrSafeRcp( d.y ), SsrSafeRcp( d.z ) );
	const float2 exitSide = float2( d.x >= 0.0 ? 1.0 : 0.0, d.y >= 0.0 ? 1.0 : 0.0 );
	const float2 overshoot = float2( d.x >= 0.0 ? 0.005 : -0.005, d.y >= 0.0 ? 0.005 : -0.005 );
	const float2 ovStep = overshoot * invD.xy;
	const float2 cellMax = g_Ssr.viewSize.xy - 0.001;
	const int maxLevel = g_Ssr.parms3.y;

	int level = 0;
	int blockLevel = -1;						// the level and cell of the last failed climb ( K5b )
	int2 blockCell = int2( 0, 0 );
	float t;
	{
		const float2 te = ( floor( o.xy ) + exitSide - o.xy ) * invD.xy + ovStep;
		t = min( te.x, te.y );
	}

	bool found = false;
	outHitNormal = float3( 0.0, 0.0, 0.0 );
	outHitCell = int2( -1, -1 );
	const int iterations = g_Ssr.parms3.x;
	int budget = iterations;
	[loop]
	for( int i = 0; i < 2 * iterations + 8 && budget > 0 && t <= 1.0; ++i )
	{
		budget--;
		const float3 p = o + d * t;
		if( !( p.x >= 0.0 && p.y >= 0.0 && p.x <= cellMax.x && p.y <= cellMax.y ) )
		{
			break;							// left the view ( Neon's review, 1 )
		}
		const uint uLevel = uint( level );
		const int2 cellInt = int2( p.xy ) >> uLevel;
		const float surfaceZ = SsrLoadHiZ( cellInt, level );

		const float size = float( 1u << uLevel );
		const float2 cell = float2( cellInt );
		const float2 teExact = ( ( cell + exitSide ) * size - o.xy ) * invD.xy;
		const float tExitExact = min( teExact.x, teExact.y );
		const float2 te = teExact + ovStep;
		const float tExit = min( te.x, te.y );
		// review K-b ( Neon 1, 2 ): a ray whose depth step lies inside SsrSafeRcp's clamp ( |d.z| <= 1e-7 ) does not reach a
		// surface by depth ( its clamped reciprocal put the crossing BEFORE t ), and a crossing never lies before t; the cell
		// is left at its exact exit, not the overshot one, so a crossing in the overshoot strip belongs to the next cell
		const float tSurface = ( d.z < -1e-7 ) ? max( ( surfaceZ - o.z ) * invD.z, t ) : 3.4e38;

		if( SSR_IsNearer( p.z, surfaceZ ) )
		{
			if( tExitExact < tSurface )
			{
				t = tExit;
				int up = min( level + 1, maxLevel );
				if( up == blockLevel )
				{
					const float2 q = o.xy + d.xy * t;
					if( all( ( int2( q ) >> uint( up ) ) == blockCell ) )
					{
						up = level;				// the cell a climb just failed in ( K5b )
					}
				}
				level = up;
			}
			else
			{
				if( level == 0 && tSurface > 1.0 )
				{
					break;						// the surface lies past the ray's end
				}
				if( level == 0 )
				{
					float3 candNormal;
					if( SsrAcceptHit( o, cellInt, o.xy + d.xy * tSurface, dirWorld, startNormal, candNormal ) )
					{
						t = tSurface;
						found = true;
						outHitNormal = candNormal;
						outHitCell = cellInt;
						break;
					}
					t = tExit;					// not a hit: on past it ( K5b )
					continue;
				}
				t = tSurface;
				level--;
			}
		}
		else if( level > 0 )
		{
			blockLevel = level;					// a failed climb: no step spent ( K5b )
			blockCell = cellInt;
			budget++;
			level--;
		}
		else if( surfaceZ > SSR_DEPTH_FAR )
		{
			const float sceneDistance = SSR_Distance( surfaceZ );
			const float behind = SSR_Distance( p.z ) - sceneDistance;
			const float thickness = SsrThickness( sceneDistance );
			float3 candNormal;
			if( behind <= thickness && SsrAcceptHit( o, cellInt, p.xy, dirWorld, startNormal, candNormal ) )
			{
				found = true;
				outHitNormal = candNormal;
				outHitCell = cellInt;
				break;
			}
			if( SSR_MovesAway( d.z ) && behind > thickness * 3.0 )
			{
				const float stride = 3.0 / max( max( abs( d.x ), abs( d.y ) ), 1e-4 );
				t = max( tExit, t + stride );
			}
			else
			{
				t = tExit;
			}
		}
		else
		{
			t = tExit;							// the sky at level 0: go on past it
		}
	}
	hitT = min( t, 1.0 );
	hitPos = o + d * hitT;
	return found;
}

float	SsrEdgeFade( float2 px, float2 size )
{
	const float border = max( g_Ssr.parms1.z * size.y, 1e-3 );
	return smoothstep( 0.0, border, px.x ) * ( 1.0 - smoothstep( size.x - border, size.x, px.x ) ) *
		   smoothstep( 0.0, border, px.y ) * ( 1.0 - smoothstep( size.y - border, size.y, px.y ) );
}

#if PASS == 0
float SsrLoadDepth0Safe( int2 pixel, int2 viewDim )
{
	return SsrLoadDepth0( clamp( pixel, int2( 0, 0 ), viewDim - 1 ) );
}

float SsrDepthPyrQuadMax( float2 srcCrd, int mip, int2 viewDim )
{
	const int m = clamp( mip, 0, g_Ssr.parms3.w );
	const uint sh = uint( m + 1 );
	const float scale = float( 1u << sh );
	const int2 maxCell = max( int2( 0, 0 ), ( viewDim - 1 ) >> sh );
	const int2 c00 = int2( floor( srcCrd / scale - 0.5 ) );
	float zMax = 0.0;
	[unroll]
	for( int qy = 0; qy < 2; ++qy )
	{
		[unroll]
		for( int qx = 0; qx < 2; ++qx )
		{
			const int2 cell = clamp( c00 + int2( qx, qy ), int2( 0, 0 ), maxCell );
			zMax = max( zMax, t_DepthPyr.Load( int3( cell, m ) ) );
		}
	}
	return zMax;
}

float SsrPrevDepthPyrQuadMax( float2 prevCrd, int mip, int2 prevDim )
{
	const int m = clamp( mip, 0, g_Ssr.parms3.w );
	const uint sh = uint( m + 1 );
	const float scale = float( 1u << sh );
	const int2 maxCell = max( int2( 0, 0 ), ( prevDim - 1 ) >> sh );
	const int2 c00 = int2( floor( prevCrd / scale - 0.5 ) );
	float zMax = 0.0;
	[unroll]
	for( int qy = 0; qy < 2; ++qy )
	{
		[unroll]
		for( int qx = 0; qx < 2; ++qx )
		{
			const int2 cell = clamp( c00 + int2( qx, qy ), int2( 0, 0 ), maxCell );
			zMax = max( zMax, t_PrevDepthPyr.Load( int3( cell, m ) ) );
		}
	}
	return zMax;
}

float3 SsrSampleChainSafe( float2 hitCrd, float hitZ, float2 q, float prevExpZ, float radiusPixels, float level, out bool sampleValid )
{
	const int2 viewDim = max( int2( 1, 1 ), int2( g_Ssr.viewSize.xy ) );
	const int2 prevDim = max( int2( 1, 1 ), int2( g_Ssr.chain.xy ) );
	const int2 srcInt = clamp( int2( floor( hitCrd ) ), int2( 0, 0 ), viewDim - 1 );
	const float zL = SsrLoadDepth0Safe( srcInt + int2( -1,  0 ), viewDim );
	const float zR = SsrLoadDepth0Safe( srcInt + int2(  1,  0 ), viewDim );
	const float zU = SsrLoadDepth0Safe( srcInt + int2(  0, -1 ), viewDim );
	const float zD = SsrLoadDepth0Safe( srcInt + int2(  0,  1 ), viewDim );
	float dzdx = 0.0;
	if( zL > 0.0 && zR > 0.0 )
	{
		dzdx = ( abs( zR - hitZ ) < abs( hitZ - zL ) ) ? ( zR - hitZ ) : ( hitZ - zL );
	}
	else if( zR > 0.0 ) { dzdx = zR - hitZ; }
	else if( zL > 0.0 ) { dzdx = hitZ - zL; }
	float dzdy = 0.0;
	if( zU > 0.0 && zD > 0.0 )
	{
		dzdy = ( abs( zD - hitZ ) < abs( hitZ - zU ) ) ? ( zD - hitZ ) : ( hitZ - zU );
	}
	else if( zD > 0.0 ) { dzdy = zD - hitZ; }
	else if( zU > 0.0 ) { dzdy = hitZ - zU; }
	const float maxSlope = 0.05 * hitZ;
	dzdx = clamp( dzdx, -maxSlope, maxSlope );
	dzdy = clamp( dzdy, -maxSlope, maxSlope );
	const float slopeSum = abs( dzdx ) + abs( dzdy );

	const float prevZScale = prevExpZ / max( hitZ, 1e-6 );
	const float prevSlopeSum = slopeSum * prevZScale;
	const int2 maxPrevCell0 = max( int2( 0, 0 ), ( prevDim - 1 ) >> 1u );
	const int2 maxCell0 = max( int2( 0, 0 ), ( viewDim - 1 ) >> 1u );
	const int2 maxChainCell0 = max( int2( 0, 0 ), ( int2( g_Ssr.chain.xy ) - 1 ) >> 1u );

	if( level <= 1e-4 )
	{
		float3 sumC0 = float3( 0.0, 0.0, 0.0 );
		float sumW0 = 0.0;
		const float2 f = q * 0.5 - 0.5;
		const int2 c00 = int2( floor( f ) );
		const float2 ff = f - float2( c00 );
		const int2 s00 = int2( floor( hitCrd * 0.5 - 0.5 ) );
		const float zMax0 = min( hitZ + slopeSum * 2.0, hitZ * 1.35 ) * 1.15;
		const float prevMax0 = min( prevExpZ + prevSlopeSum * 2.0, prevExpZ * 1.35 ) * 1.15;
		[unroll]
		for( int qy = 0; qy < 2; ++qy )
		{
			[unroll]
			for( int qx = 0; qx < 2; ++qx )
			{
				const int2 sc = clamp( s00 + int2( qx, qy ), int2( 0, 0 ), maxCell0 );
				const float zCell = t_DepthPyr.Load( int3( sc, 0 ) );
				const int2 tc = clamp( c00 + int2( qx, qy ), int2( 0, 0 ), maxChainCell0 );
				const float prevZCell = t_PrevDepthPyr.Load( int3( clamp( tc, int2( 0, 0 ), maxPrevCell0 ), 0 ) );
				if( zCell > 0.0 && zCell <= zMax0 && zCell >= hitZ * 0.65
					&& prevZCell > SSR_DEPTH_FAR && prevZCell <= prevMax0 && prevZCell >= prevExpZ * 0.65 )
				{
					const float wx = ( qx == 0 ) ? ( 1.0 - ff.x ) : ff.x;
					const float wy = ( qy == 0 ) ? ( 1.0 - ff.y ) : ff.y;
					const float wb = max( wx * wy, 1e-4 );
					sumC0 += t_Chain.Load( int3( tc, 0 ) ).rgb * wb;
					sumW0 += wb;
				}
			}
		}
		if( sumW0 > 1e-4 )
		{
			sampleValid = true;
			return sumC0 / sumW0;
		}
		sampleValid = false;
		return float3( 0.0, 0.0, 0.0 );
	}

	const float diskRadius = clamp( 1.5 * radiusPixels, 1.5, 48.0 );
	const int mCheck = clamp( int( ceil( level ) ), 0, g_Ssr.parms3.w );
	const float pyrFootprint = float( 1u << uint( mCheck + 1 ) );
	const float zExpPyrMax = min( hitZ + slopeSum * pyrFootprint, hitZ * 1.35 );
	const float2 chainPerSrc = g_Ssr.chain.xy * g_Ssr.viewSize.zw;

	bool fastChainOk = ( SsrDepthPyrQuadMax( hitCrd, mCheck, viewDim ) <= zExpPyrMax * 1.15 );
	if( fastChainOk )
	{
		const float zc0 = SsrLoadDepth0Safe( int2( floor( hitCrd + float2(  diskRadius, 0.0 ) ) ), viewDim );
		const float zc1 = SsrLoadDepth0Safe( int2( floor( hitCrd + float2( -diskRadius, 0.0 ) ) ), viewDim );
		const float zc2 = SsrLoadDepth0Safe( int2( floor( hitCrd + float2( 0.0,  diskRadius ) ) ), viewDim );
		const float zc3 = SsrLoadDepth0Safe( int2( floor( hitCrd + float2( 0.0, -diskRadius ) ) ), viewDim );
		const float minCardZ = min( min( zc0, zc1 ), min( zc2, zc3 ) );
		const float maxCardZ = max( max( zc0, zc1 ), max( zc2, zc3 ) );
		const float zExpDiskMin = max( hitZ - slopeSum * diskRadius, hitZ * 0.65 );
		const float zExpDiskMax = min( hitZ + slopeSum * diskRadius, hitZ * 1.35 );
		fastChainOk = ( minCardZ > 0.0 ) && ( minCardZ >= zExpDiskMin * 0.85 ) && ( maxCardZ <= zExpDiskMax * 1.15 );
	}
	if( fastChainOk )
	{
		const float prevZPyrMax = SsrPrevDepthPyrQuadMax( q, mCheck, prevDim );
		const float prevExpPyrMax = min( prevExpZ + prevSlopeSum * pyrFootprint, prevExpZ * 1.35 );
		fastChainOk = ( prevZPyrMax <= prevExpPyrMax * 1.15 );
	}
	if( fastChainOk )
	{
		const int2 qCell0 = clamp( int2( floor( q * 0.5 ) ), int2( 0, 0 ), maxPrevCell0 );
		const float prevZCenter = t_PrevDepthPyr.Load( int3( qCell0, 0 ) );
		fastChainOk = ( prevZCenter > SSR_DEPTH_FAR )
			&& ( prevZCenter <= min( prevExpZ + prevSlopeSum * 2.0, prevExpZ * 1.35 ) * 1.15 )
			&& ( prevZCenter >= prevExpZ * 0.65 );
	}
	if( fastChainOk )
	{
		const float2 prevDiskR = diskRadius * chainPerSrc;
		const float pzc0 = t_PrevDepthPyr.Load( int3( clamp( int2( floor( ( q + float2(  prevDiskR.x, 0.0 ) ) * 0.5 ) ), int2( 0, 0 ), maxPrevCell0 ), 0 ) );
		const float pzc1 = t_PrevDepthPyr.Load( int3( clamp( int2( floor( ( q + float2( -prevDiskR.x, 0.0 ) ) * 0.5 ) ), int2( 0, 0 ), maxPrevCell0 ), 0 ) );
		const float pzc2 = t_PrevDepthPyr.Load( int3( clamp( int2( floor( ( q + float2( 0.0,  prevDiskR.y ) ) * 0.5 ) ), int2( 0, 0 ), maxPrevCell0 ), 0 ) );
		const float pzc3 = t_PrevDepthPyr.Load( int3( clamp( int2( floor( ( q + float2( 0.0, -prevDiskR.y ) ) * 0.5 ) ), int2( 0, 0 ), maxPrevCell0 ), 0 ) );
		const float minPrevCardZ = min( min( pzc0, pzc1 ), min( pzc2, pzc3 ) );
		const float maxPrevCardZ = max( max( pzc0, pzc1 ), max( pzc2, pzc3 ) );
		fastChainOk = ( minPrevCardZ > SSR_DEPTH_FAR )
			&& ( minPrevCardZ >= max( prevExpZ - prevSlopeSum * diskRadius, prevExpZ * 0.65 ) * 0.85 )
			&& ( maxPrevCardZ <= min( prevExpZ + prevSlopeSum * diskRadius, prevExpZ * 1.35 ) * 1.15 );
	}
	if( fastChainOk )
	{
		const float2 directUV = clamp( q, float2( 0.5, 0.5 ), g_Ssr.chain.xy - 0.5 ) * g_Ssr.chain.zw;
		sampleValid = true;
		return t_Chain.SampleLevel( s_LinearClamp, directUV, level ).rgb;
	}

	const float subLevel = max( level - 1.8, 0.0 );
	const int subMip = clamp( int( ceil( subLevel ) ), 0, g_Ssr.parms3.w );
	const float subFootprint = float( 1u << uint( subMip + 1 ) );
	const uint subSh = uint( subMip + 1 );
	const int2 maxSubCell = max( int2( 0, 0 ), ( prevDim - 1 ) >> subSh );

	float3 sumC = float3( 0.0, 0.0, 0.0 );
	float sumW = 0.0;
	// Precomputed 8-tap Vogel disk (xy = cos/sin(k * goldenAngle) * sqrt((k + 0.5) / 8), z = exp(-2 * (k + 0.5) / 8))
	static const float3 kVogel8[8] = {
		float3(  0.25000000,  0.00000000,  0.88249690 ),
		float3( -0.31929009,  0.29249588,  0.68728928 ),
		float3(  0.04887247, -0.55687654,  0.53526143 ),
		float3(  0.40244448,  0.52491756,  0.41686202 ),
		float3( -0.73853511, -0.13063646,  0.32465247 ),
		float3(  0.69960493, -0.44503139,  0.25283960 ),
		float3( -0.23400416,  0.87048380,  0.19691168 ),
		float3( -0.44627131, -0.85926825,  0.15335497 )
	};
	[loop]
	for( int k = 0; k < 8; ++k )
	{
		const float3 tap = kVogel8[k];
		const float2 off = tap.xy * diskRadius;
		const float2 srcTap = hitCrd + off;
		if( srcTap.x < 0.0 || srcTap.y < 0.0 || srcTap.x >= g_Ssr.viewSize.x || srcTap.y >= g_Ssr.viewSize.y )
		{
			continue;
		}
		const float2 qTap = q + off * chainPerSrc;
		if( qTap.x < 0.0 || qTap.y < 0.0 || qTap.x >= g_Ssr.chain.x || qTap.y >= g_Ssr.chain.y )
		{
			continue;
		}
		const float zExp = clamp( hitZ + dzdx * off.x + dzdy * off.y, hitZ * 0.5, hitZ * 1.5 );
		const float zTap = SsrLoadDepth0Safe( int2( floor( srcTap ) ), viewDim );
		if( !( zTap > 0.0 ) || zTap > zExp * 1.15 || zTap < zExp * 0.65 )
		{
			continue;
		}
		const float prevExpTapZ = prevExpZ * ( zTap / max( hitZ, 1e-6 ) );
		const int2 prevCell = clamp( int2( floor( qTap * 0.5 ) ), int2( 0, 0 ), maxPrevCell0 );
		const float prevTapZ = t_PrevDepthPyr.Load( int3( prevCell, 0 ) );
		if( !( prevTapZ > SSR_DEPTH_FAR ) || prevTapZ > min( prevExpTapZ + prevSlopeSum * 2.0, prevExpTapZ * 1.35 ) * 1.15 || prevTapZ < prevExpTapZ * 0.65 )
		{
			continue;
		}

		float3 cTap;
		const float2 tapChainUV = clamp( qTap, float2( 0.5, 0.5 ), g_Ssr.chain.xy - 0.5 ) * g_Ssr.chain.zw;
		const int2 subCell = clamp( int2( floor( qTap ) ) >> subSh, int2( 0, 0 ), maxSubCell );
		if( subLevel >= 0.5 && t_PrevDepthPyr.Load( int3( subCell, subMip ) ) <= min( prevExpTapZ + prevSlopeSum * subFootprint, prevExpTapZ * 1.35 ) * 1.15 )
		{
			cTap = t_Chain.SampleLevel( s_LinearClamp, tapChainUV, subLevel ).rgb;
		}
		else if( prevTapZ <= min( prevExpTapZ + prevSlopeSum * 2.0, prevExpTapZ * 1.25 ) * 1.15 )
		{
			cTap = t_Chain.SampleLevel( s_LinearClamp, tapChainUV, 0.0 ).rgb;
		}
		else
		{
			const int2 chainCell = clamp( int2( floor( qTap * 0.5 ) ), int2( 0, 0 ), maxChainCell0 );
			cTap = t_Chain.Load( int3( chainCell, 0 ) ).rgb;
		}

		const float w = tap.z;
		sumC += cTap * w;
		sumW += w;
	}
	if( sumW > 1e-4 )
	{
		sampleValid = true;
		return sumC / sumW;
	}
	sampleValid = false;
	return float3( 0.0, 0.0, 0.0 );
}
#endif

float4	SsrTrace( int2 h )
{
	const int2 pixel = h * 2;
	if( pixel.x >= int( g_Ssr.viewSize.x ) || pixel.y >= int( g_Ssr.viewSize.y ) )
	{
		return float4( 0.0, 0.0, 0.0, 0.0 );
	}
	const float4 normalRoughness = SsrLoadNormalRoughness( pixel );
	const float roughness = normalRoughness.w;
	if( !( roughness < g_Ssr.parms0.y ) )
	{
		return float4( 0.0, 0.0, 0.0, 0.0 );		// rough: every untagged pixel holds 1
	}
	const float z0 = SsrLoadDepth0( pixel );
	if( !( z0 > SSR_DEPTH_FAR ) )
	{
		return float4( 0.0, 0.0, 0.0, 0.0 );		// the sky
	}

	// the ray: the mirror of the view ray about the G-buffer's normal
	const float3 position = SsrUnproject( float3( float2( pixel ) + 0.5, z0 ) );
	const float3 normal = normalRoughness.xyz;
	const float3 toPixel = normalize( position - g_Ssr.eye.xyz );
	const float3 dir = reflect( toPixel, normal );
	if( dot( dir, normal ) <= 0.0 || dot( dir, -toPixel ) >= max( g_Ssr.parms2.y, g_Ssr.parms2.x + 1e-4 ) )
	{
		return float4( 0.0, 0.0, 0.0, 0.0 );
	}
	const float distance0 = SSR_Distance( z0 );
	const float3 origin = position + normal * ( g_Ssr.parms1.y * distance0 );

	// the skill's region "ray_setup": the end clipped in front of the near plane ( clip w is the distance, affine along the ray )
	float len = g_Ssr.parms0.x;
	const float4 clipOrigin = SsrClip( origin );
	const float4 clipDir = float4( dot( g_Ssr.clipFromWorld[0].xyz, dir ), dot( g_Ssr.clipFromWorld[1].xyz, dir ), dot( g_Ssr.clipFromWorld[2].xyz, dir ), dot( g_Ssr.clipFromWorld[3].xyz, dir ) );
	const float wOrigin = clipOrigin.w;
	const float wEnd = wOrigin + clipDir.w * len;
	const float wNear = g_Ssr.eye.w * 1.01;
	if( !( wOrigin > wNear ) )
	{
		return float4( 0.0, 0.0, 0.0, 0.0 );		// the start itself at the near plane ( Neon's design read, A )
	}
	if( wEnd < wNear )
	{
		len *= ( wOrigin - wNear ) / max( wOrigin - wEnd, 1e-6 );
	}
	const float4 clipEnd = clipOrigin + clipDir * len;
	const float3 o = float3( ( clipOrigin.x / wOrigin * 0.5 + 0.5 ) * g_Ssr.viewSize.x, ( 0.5 - clipOrigin.y / wOrigin * 0.5 ) * g_Ssr.viewSize.y, clipOrigin.z / wOrigin );
	if( !( o.x >= 0.0 && o.y >= 0.0 && o.x < g_Ssr.viewSize.x && o.y < g_Ssr.viewSize.y ) )
	{
		return float4( 0.0, 0.0, 0.0, 0.0 );		// the start pushed off the view ( Neon's review, 1 )
	}
	float3 d = float3( ( clipEnd.x / clipEnd.w * 0.5 + 0.5 ) * g_Ssr.viewSize.x, ( 0.5 - clipEnd.y / clipEnd.w * 0.5 ) * g_Ssr.viewSize.y, clipEnd.z / clipEnd.w ) - o;
	float tClip = 1.0;
	if( d.x > 0.0 )
	{
		tClip = min( tClip, ( g_Ssr.viewSize.x - o.x ) / d.x );
	}
	if( d.x < 0.0 )
	{
		tClip = min( tClip, -o.x / d.x );
	}
	if( d.y > 0.0 )
	{
		tClip = min( tClip, ( g_Ssr.viewSize.y - o.y ) / d.y );
	}
	if( d.y < 0.0 )
	{
		tClip = min( tClip, -o.y / d.y );
	}
	d *= max( tClip, 0.0 );

	float3 hit;
	float hitT;
	float3 marchHitNormal;
	int2 marchHitCell;
	if( !SsrMarchHiZ( o, d, dir, normal, hit, hitT, marchHitNormal, marchHitCell ) )
	{
		return float4( 0.0, 0.0, 0.0, 0.0 );
	}

	// the skill's region "hit_confidence"
	if( hit.x < 0.0 || hit.y < 0.0 || hit.x >= g_Ssr.viewSize.x || hit.y >= g_Ssr.viewSize.y )
	{
		return float4( 0.0, 0.0, 0.0, 0.0 );
	}
	const int2 texel = int2( floor( hit.xy ) );
	const float sceneZ = SsrLoadDepth0( texel );
	if( sceneZ <= SSR_DEPTH_FAR )
	{
		return float4( 0.0, 0.0, 0.0, 0.0 );		// the sky: the probe knows better
	}
	float3 hitNormal = marchHitNormal;
	if( any( texel != marchHitCell ) )
	{
		if( !SsrAcceptHit( o, texel, hit.xy, dir, normal, hitNormal ) )
		{
			return float4( 0.0, 0.0, 0.0, 0.0 );
		}
	}
	// TRACK K ( K5b ): the hit's surface as the plane of its texel ( the centre's position, the G-buffer's normal ): on the screen
	// a world plane's device depth is affine in the pixel, zp = A x + B y + C, and so is the ray's, so where the ray meets that
	// plane is one division. A hit is moved there when that lies within 1.5 pixels, and its gap to the surface is measured to
	// the plane, not to the texel's centre depth: before K5b a surface seen at a slant ( a floor, a wall from its side ) took a
	// gap of up to the thickness from where in its texel the march stopped, which faded the reflection in a fixed pattern of
	// lines and columns. A ray that passes behind a thin object meets its plane further off and keeps its gap ( and its fade )
	float3 hitAt = hit;
	float surfaceZ = sceneZ;
	{
		const float3 x0 = SsrUnproject( float3( float2( texel ) + 0.5, sceneZ ) );
		const float4 pw = float4( hitNormal, -dot( hitNormal, x0 ) );
		const float4 pc = pw.x * g_Ssr.worldFromClip[0] + pw.y * g_Ssr.worldFromClip[1] + pw.z * g_Ssr.worldFromClip[2] + pw.w * g_Ssr.worldFromClip[3];
		if( abs( pc.z ) > 1e-20 )
		{
			const float a = -pc.x * 2.0 * g_Ssr.viewSize.z / pc.z;
			const float b = pc.y * 2.0 * g_Ssr.viewSize.w / pc.z;
			// about the texel's centre, where the plane's depth is sceneZ ( no constant term: no cancellation on a plane seen
			// nearly edge-on; Neon's review of K5b, 5 )
			const float2 centre = float2( texel ) + 0.5;
			const float f = ( hit.z - sceneZ ) - a * ( hit.x - centre.x ) - b * ( hit.y - centre.y );
			const float slope = d.z - a * d.x - b * d.y;
			if( abs( slope ) > 1e-20 )
			{
				const float dt = -f / slope;
				const float2 move = d.xy * dt;
				// within 1.5 pixels and on the ray between its start and its end ( Neon's review of K5b, 4 )
				bool onPlane = dot( move, move ) <= 2.25;
				// ---- TRACK K ( review K-b, stage 2, 2 ): a mirror's ray meets a floor at a grazing angle with nearly the floor's
				// depth slope on the screen, so the true crossing can lie 1.6 to 8 pixels along the ray ( either way ) from the
				// box hit; refused, the gap was taken where the hit sat in its texel, which repeats with the floor's texel grid:
				// the faint arcs at a mirror pillar's foot. A longer move is taken when the texel it lands on lies on the same
				// plane: its centre depth within a tenth of the thickness of the plane's there, and the same normal ----
				if( !onPlane )
				{
					const float2 land = hit.xy + move;
					if( all( land >= 0.0 ) && all( land < g_Ssr.viewSize.xy ) )
					{
						const int2 landTexel = int2( floor( land ) );
						const float landZ = SsrLoadDepth0( landTexel );
						const float planeZ = sceneZ + a * ( float( landTexel.x ) + 0.5 - centre.x ) + b * ( float( landTexel.y ) + 0.5 - centre.y );
						onPlane = landZ > SSR_DEPTH_FAR && planeZ > SSR_DEPTH_FAR
								  && abs( SSR_Distance( landZ ) - SSR_Distance( planeZ ) ) < 0.1 * SsrThickness( SSR_Distance( sceneZ ) )
								  && dot( SsrLoadNormalRoughness( landTexel ).xyz, hitNormal ) > 0.99;
					}
				}
				// ---- TRACK K end ----
				if( onPlane && hitT + dt >= 0.0 && hitT + dt <= 1.0 )
				{
					hitAt = hit + d * dt;
				}
			}
			const float zp = sceneZ + a * ( hitAt.x - centre.x ) + b * ( hitAt.y - centre.y );
			surfaceZ = ( zp > SSR_DEPTH_FAR ) ? zp : sceneZ;
		}
	}
	const float3 hitWorld = SsrUnproject( hitAt );
	const float sceneDistance = SSR_Distance( sceneZ );
	const float gap = abs( SSR_Distance( hitAt.z ) - SSR_Distance( surfaceZ ) );
	const float thick = 1.0 - smoothstep( 0.0, SsrThickness( sceneDistance ), gap );
	const float edge = SsrEdgeFade( hitAt.xy, g_Ssr.viewSize.xy );
	const float rayLength = length( hitWorld - origin );
	const float travel = rayLength / g_Ssr.parms0.x;
	const float ending = 1.0 - smoothstep( 1.0 - max( g_Ssr.parms1.w, 1e-4 ), 1.0, travel );
	const float facing = 1.0 - smoothstep( g_Ssr.parms2.x, max( g_Ssr.parms2.y, g_Ssr.parms2.x + 1e-4 ), dot( dir, -toPixel ) );
	float confidence;

	// the hit in last frame's picture: through last frame's matrix into the chain's view
	const float4 prevClip = float4( dot( g_Ssr.prevClipFromWorld[0], float4( hitWorld, 1.0 ) ), dot( g_Ssr.prevClipFromWorld[1], float4( hitWorld, 1.0 ) ),
									dot( g_Ssr.prevClipFromWorld[2], float4( hitWorld, 1.0 ) ), dot( g_Ssr.prevClipFromWorld[3], float4( hitWorld, 1.0 ) ) );
	if( !( prevClip.w > 1e-4 ) )
	{
		return float4( 0.0, 0.0, 0.0, 0.0 );
	}
	const float prevExpZ = prevClip.z / prevClip.w;
	if( !( prevExpZ > SSR_DEPTH_FAR ) )
	{
		return float4( 0.0, 0.0, 0.0, 0.0 );
	}
	const float2 q = float2( ( prevClip.x / prevClip.w * 0.5 + 0.5 ) * g_Ssr.chain.x, ( 0.5 - prevClip.y / prevClip.w * 0.5 ) * g_Ssr.chain.y );
	if( !( q.x >= 0.0 && q.y >= 0.0 && q.x <= g_Ssr.chain.x && q.y <= g_Ssr.chain.y ) )
	{
		return float4( 0.0, 0.0, 0.0, 0.0 );
	}
	// one edge fade: the nearer of this frame's and last frame's edges ( Neon's review, 1: not their product )
	confidence = thick * thick * min( edge, SsrEdgeFade( q, g_Ssr.chain.xy ) ) * ending * facing;
	if( !( confidence > 0.0 ) )
	{
		return float4( 0.0, 0.0, 0.0, 0.0 );
	}

	// roughness is a blur: the reflected GGX lobe's half width at half maximum ( twice the half vector's, whose tangent at half
	// maximum is a sqrt( ( sqrt( 2 ) - 1 ) / ( 1 - sqrt( 2 ) a^2 ) ), a = roughness^2: the lobe the probe's mip is filtered with
	// at this roughness ) over the ray's length, on the screen at the hit's distance; a level-L texel of the chain covers
	// 2^( L + 1 ) pixels. Below the cutoff ( 0.6 ) a^2 < 0.13, far from the formula's pole at 0.71
	const float alpha = roughness * roughness;
	const float tanHalf = alpha * sqrt( g_Ssr.parms2.z / max( 1.0 - 1.41421356 * alpha * alpha, 0.05 ) );
	const float tanLobe = 2.0 * tanHalf / max( 1.0 - tanHalf * tanHalf, 0.05 );
	// in the chain's pixels: last frame's distance and view height ( parms2.w is this view's pixels per unit at distance 1 )
	const float radiusPixels = rayLength * tanLobe * g_Ssr.parms2.w * ( g_Ssr.chain.y * g_Ssr.viewSize.w ) / max( prevClip.w, 1e-3 );
	const float level = clamp( log2( max( 2.0 * radiusPixels, 1.0 ) ) - 1.0, 0.0, float( g_Ssr.parms3.w ) );
#if PASS == 0
	bool sampleValid = false;
	float3 colour = SsrSampleChainSafe( hitAt.xy, surfaceZ, q, prevExpZ, radiusPixels, level, sampleValid );
	if( !sampleValid )
	{
		return float4( 0.0, 0.0, 0.0, 0.0 );
	}
#else
	float3 colour = t_Chain.SampleLevel( s_LinearClamp, q * g_Ssr.chain.zw, level ).rgb;
#endif
#if PASS == 0
	// WP-R7 ( Wave 3B ): un-fog last frame's post-fog t_Chain hit colour and integrate volumetric
	// fog along the true 3D reflected segment P -> H through t_FroxelResolved ( handles forward,
	// backward, transverse, and localized/bounded media without double-fogging t_Chain ).
	if( froxelFogParms.fogParms.x > 0.0 && froxelFogParms.boundsParms.w > 0.0 && froxelFogParms.fogParms.y == 0.0 )
	{
		float3 segInScatter = float3( 0.0, 0.0, 0.0 );
		float segT = 1.0;
		FroxelMarchReflectedSegment( t_FroxelResolved, position, hitWorld, 4, segInScatter, segT );

		if( froxelFogParms.boundsParms.w > 1.5 )
		{
			colour = segInScatter + colour * segT;
		}
		else
		{
			const float2 hitUV = saturate( hitAt.xy * g_Ssr.viewSize.zw );
			const float4 fogHit = FroxelFogSample( hitUV, FroxelFogViewDepth( surfaceZ ) );
			const float hitT = max( fogHit.a, 0.02 );
			const float maxGain = 12.0;
			const float unfogScale = min( segT / hitT, maxGain );
			colour = segInScatter + max( colour - fogHit.rgb, 0.0 ) * unfogScale;
		}
	}
#endif
#if PASS == 3
	return float4( hitWorld, confidence );
#else
	const float4 result = float4( colour * confidence, confidence );
	// nothing but finite, non-negative values reaches the frame ( the chain feeds back ): a positive test, so a NaN fails it
	return ( all( result >= 0.0 ) && all( result <= 65504.0 ) ) ? result : float4( 0.0, 0.0, 0.0, 0.0 );
#endif
}
#endif

#if PASS == 1
// 7 x 7 half-size LDS tile per 8 x 8 full-res pixel block (49 <= 64 threads, 1 load/thread):
// covers symmetric +/-1.5 half-texel roughness-driven bilateral footprints with zero corner bleed
groupshared float4	gs_NormalRoughness[49];
groupshared float	gs_Dist[49];
groupshared float4	gs_Trace[49];
groupshared uint	gs_Wanted;
groupshared uint	gs_AnyPprWanted;
groupshared uint	gs_AnyTrace;

float SsrMinAbsDistSlope( float dNeg, float dPos, float stepNeg, float stepPos, float distance )
{
	const bool okNeg = ( dNeg > 0.0 );
	const bool okPos = ( dPos > 0.0 );
	float slope = 0.0;
	if( okNeg && okPos )
	{
		const float gNeg = ( distance - dNeg ) / stepNeg;
		const float gPos = ( dPos - distance ) / stepPos;
		slope = ( abs( gPos ) < abs( gNeg ) ) ? gPos : gNeg;
	}
	else if( okPos )
	{
		slope = ( dPos - distance ) / stepPos;
	}
	else if( okNeg )
	{
		slope = ( distance - dNeg ) / stepNeg;
	}
	const float maxSlope = 0.08 * distance;
	return clamp( slope, -maxSlope, maxSlope );
}

float4	SsrResolve( int2 pixel, int2 tileOrigin, float fade, float effRough, float distance, float3 normal, bool isPpr )
{
	const float cutoff = g_Ssr.parms0.y;

	// the half-size results sit at the view pixels 2h ( centres 2h + 0.5 ): pixel p lies at p / 2 among them
	const int2 base = pixel >> 1;
	const float2 f = float2( pixel & 1 ) * 0.5;
	// a planar pixel whose whole reflection is the fill's ( forceRt: r_ssrRtDebug 2, r_pprRays ) takes the 3 x 3 kernel at a
	// width of 0.7 half-size texels or more: the fill's rays, one a half-size texel or every second of them ( r_pprRays 2 ),
	// then make one smooth image and not blocks ( 2026-12-13 )
	const bool rayFloor = isPpr && ( ( g_Ssr.parms3.z & 1 ) != 0 );
	const bool rayChecker = rayFloor && ( ( g_Ssr.parms3.z & 4 ) != 0 );
	const bool mirrorFast = ( ( effRough <= 0.04 ) || ( isPpr && !rayFloor ) ) && !rayChecker;
	const float roughT = smoothstep( 0.04, 0.35, effRough );
	const float sigmaBase = ( isPpr && effRough > 0.05 ) ? lerp( 0.50, 1.50, roughT ) : lerp( 0.35, 1.35, roughT );
	const float sigma = rayChecker ? max( sigmaBase, 0.80 ) : ( rayFloor ? max( sigmaBase, 0.70 ) : sigmaBase );
	const float invTwoSig2 = 0.5 / ( sigma * sigma );
	const float depthTol = max( lerp( 0.02, 0.05, roughT ) * distance, 1e-4 );
	const float normPow = lerp( 6.0, 1.5, smoothstep( 0.05, 0.30, effRough ) );

	const int2 baseLocal = base - tileOrigin;
	const float dDdx = SsrMinAbsDistSlope(
		gs_Dist[baseLocal.y * 7 + ( baseLocal.x - 1 )],
		gs_Dist[baseLocal.y * 7 + ( baseLocal.x + 1 )],
		1.0 + f.x, 1.0 - f.x, distance );
	const float dDdy = SsrMinAbsDistSlope(
		gs_Dist[( baseLocal.y - 1 ) * 7 + baseLocal.x],
		gs_Dist[( baseLocal.y + 1 ) * 7 + baseLocal.x],
		1.0 + f.y, 1.0 - f.y, distance );

	float4 sum = float4( 0.0, 0.0, 0.0, 0.0 );
	float weightSum = 0.0;
	if( mirrorFast )
	{
		[unroll]
		for( int j = 0; j < 2; j++ )
		{
			[unroll]
			for( int i = 0; i < 2; i++ )
			{
				const int2 h = base + int2( i, j );
				const float wb = ( i == 0 ? 1.0 - f.x : f.x ) * ( j == 0 ? 1.0 - f.y : f.y );
				const int tile = ( h.y - tileOrigin.y ) * 7 + ( h.x - tileOrigin.x );
				if( wb <= 0.0 )
				{
					continue;
				}
				const float4 sNormalRoughness = gs_NormalRoughness[tile];
				const bool tileIsPpr = ( sNormalRoughness.w >= 1.75 );
				if( isPpr )
				{
					if( !tileIsPpr || !( max( sNormalRoughness.w - 2.0, 0.0 ) < cutoff ) || !( gs_Trace[tile].a > 1e-5 ) )
					{
						continue;
					}
				}
				else if( tileIsPpr || !( sNormalRoughness.w < cutoff ) )
				{
					continue;
				}
				const float ds = gs_Dist[tile];
				if( !( ds > 0.0 ) )
				{
					continue;
				}
				const float2 dH = float2( h ) - float2( pixel ) * 0.5;
				const float distExp = distance + dDdx * dH.x + dDdy * dH.y;
				const float wd = saturate( 1.0 - abs( ds - distExp ) / depthTol );
				const float nd = saturate( dot( sNormalRoughness.xyz, normal ) );
				const float wn = pow( saturate( ( nd - 0.25 ) / 0.75 ), normPow );
				const float w = wb * wd * wn;
				if( !( w > 0.0 ) )
				{
					continue;							// not read: 0 x a bad value would still be NaN ( Neon's review, 3 )
				}
				sum += gs_Trace[tile] * w;
				weightSum += w;
			}
		}
	}
	else
	{
		// on a ray-only floor the kernel's centre stays inside the trace image: at the view's last row or column it would
		// else hold one in-view tap, which r_pprRays 2's checkerboard may have left out ( Neon's review, 2026-12-13 )
		const int2 centerRaw = int2( floor( float2( pixel ) * 0.5 + 0.5 ) );
		const int2 center = rayFloor ? min( centerRaw, g_Ssr.viewOrigin.zw - 1 ) : centerRaw;
		[unroll]
		for( int j = -1; j <= 1; j++ )
		{
			[unroll]
			for( int i = -1; i <= 1; i++ )
			{
				const int2 h = center + int2( i, j );
				const float2 dH = float2( h ) - float2( pixel ) * 0.5;
				const int tile = ( h.y - tileOrigin.y ) * 7 + ( h.x - tileOrigin.x );
				const float4 sNormalRoughness = gs_NormalRoughness[tile];
				const bool tileIsPpr = ( sNormalRoughness.w >= 1.75 );
				if( isPpr )
				{
					if( !tileIsPpr || !( max( sNormalRoughness.w - 2.0, 0.0 ) < cutoff ) || !( gs_Trace[tile].a > 1e-5 ) )
					{
						continue;
					}
				}
				else if( tileIsPpr || !( sNormalRoughness.w < cutoff ) )
				{
					continue;
				}
				const float ds = gs_Dist[tile];
				if( !( ds > 0.0 ) )
				{
					continue;
				}
				const float distExp = distance + dDdx * dH.x + dDdy * dH.y;
				const float ws = exp2( -dot( dH, dH ) * invTwoSig2 * 1.442695 );
				const float wd = saturate( 1.0 - abs( ds - distExp ) / depthTol );
				const float nd = saturate( dot( sNormalRoughness.xyz, normal ) );
				const float wn = pow( saturate( ( nd - 0.25 ) / 0.75 ), normPow );
				const float w = ws * wd * wn;
				if( !( w > 0.0 ) )
				{
					continue;							// not read: 0 x a bad value would still be NaN ( Neon's review, 3 )
				}
				sum += gs_Trace[tile] * w;
				weightSum += w;
			}
		}
	}
	if( weightSum > 1e-4 )
	{
		return sum * ( fade / weightSum );
	}
	const int baseTile = ( base.y - tileOrigin.y ) * 7 + ( base.x - tileOrigin.x );
	const float4 baseNr = gs_NormalRoughness[baseTile];
	const bool baseIsPpr = ( baseNr.w >= 1.75 );
	const bool baseClassOk = isPpr ? ( baseIsPpr && ( max( baseNr.w - 2.0, 0.0 ) < cutoff ) && ( gs_Trace[baseTile].a > 1e-5 ) ) : ( !baseIsPpr && ( baseNr.w < cutoff ) );
	const float baseDist = gs_Dist[baseTile];
	const float baseNd = saturate( dot( baseNr.xyz, normal ) );
	const float baseWn = pow( saturate( ( baseNd - 0.25 ) / 0.75 ), normPow );
	if( baseClassOk && ( baseDist > 0.0 ) && ( baseWn > 0.0 ) )
	{
		const float2 baseDH = float2( base ) - float2( pixel ) * 0.5;
		const float baseDistExp = distance + dDdx * baseDH.x + dDdy * baseDH.y;
		const float baseWd = saturate( 1.0 - abs( baseDist - baseDistExp ) / depthTol ) * baseWn;
		if( baseWd > 0.0 )
		{
			return gs_Trace[baseTile] * fade;
		}
	}
	if( ( g_Ssr.parms3.z & 4 ) != 0 && isPpr )
	{
		static const int2 kAxial[4] = { int2( -1, 0 ), int2( 1, 0 ), int2( 0, -1 ), int2( 0, 1 ) };
		float bestW = 0.0;
		float4 bestCol = float4( 0.0, 0.0, 0.0, 0.0 );
		[unroll]
		for( int a = 0; a < 4; ++a )
		{
			const int2 nb = clamp( base + kAxial[a], tileOrigin, tileOrigin + 6 );
			const int nbTile = ( nb.y - tileOrigin.y ) * 7 + ( nb.x - tileOrigin.x );
			const float4 nbNr = gs_NormalRoughness[nbTile];
			if( nbNr.w >= 1.75 && max( nbNr.w - 2.0, 0.0 ) < cutoff && gs_Trace[nbTile].a > 1e-5 && gs_Dist[nbTile] > 0.0 )
			{
				const float nbNd = saturate( dot( nbNr.xyz, normal ) );
				const float nbWn = pow( saturate( ( nbNd - 0.25 ) / 0.75 ), normPow );
				const float2 nbDH = float2( nb ) - float2( pixel ) * 0.5;
				const float nbDistExp = distance + dDdx * nbDH.x + dDdy * nbDH.y;
				const float nbWd = saturate( 1.0 - abs( gs_Dist[nbTile] - nbDistExp ) / depthTol ) * nbWn;
				if( nbWd > bestW )
				{
					bestW = nbWd;
					bestCol = gs_Trace[nbTile];
				}
			}
		}
		if( bestW > 0.0 )
		{
			return bestCol * fade;
		}
	}
	return float4( 0.0, 0.0, 0.0, 0.0 );
}
#endif

[numthreads( 8, 8, 1 )]
void main( uint3 dispatchId : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex )
{
	const int2 id = int2( dispatchId.xy );
#if PASS == 0 || PASS == 3
	if( id.x >= g_Ssr.viewOrigin.z || id.y >= g_Ssr.viewOrigin.w )
	{
		return;
	}
	u_Out[id] = SsrTrace( id );
#elif PASS == 1
	// K5b, form C: every thread reaches each barrier; the pixel's own early-outs are as before
	if( groupIndex == 0 )
	{
		gs_Wanted = 0;
		gs_AnyPprWanted = 0;
		gs_AnyTrace = 0;
	}
	GroupMemoryBarrierWithGroupSync();
	const bool inView = id.x < int( g_Ssr.viewSize.x ) && id.y < int( g_Ssr.viewSize.y );
	const int2 outCoord = g_Ssr.viewOrigin.xy + id;
	const float cutoff = g_Ssr.parms0.y;
	const bool forceRt = ( ( g_Ssr.parms3.z & 1 ) != 0 );
	const bool hasPprRt = ( ( g_Ssr.parms3.z & 2 ) != 0 );
	bool wanted = false;
	bool isPpr = false;
	float effRough = 1.0;
	float fade = 0.0;
	float distance = 0.0;
	float3 normal = float3( 0.0, 0.0, 1.0 );
	float4 pprVal = float4( 0.0, 0.0, 0.0, 0.0 );
	float pprRemain = 0.0;
	if( inView )
	{
		const float4 normalRoughness = SsrLoadNormalRoughness( id );
		isPpr = ( normalRoughness.w >= 1.75 );
		effRough = isPpr ? max( normalRoughness.w - 2.0, 0.0 ) : normalRoughness.w;
		fade = 1.0 - smoothstep( cutoff - g_Ssr.parms0.z, cutoff, effRough );
		if( fade > 0.0 )							// rough or untagged: nothing more is read
		{
			bool needPixel = true;
			if( isPpr )
			{
				if( !hasPprRt )
				{
					needPixel = false;
				}
				else
				{
					pprVal = forceRt ? float4( 0.0, 0.0, 0.0, 0.0 ) : u_Out[outCoord];
					const float pprCov = ( fade > 1e-4 ) ? saturate( pprVal.a / fade ) : 1.0;
					pprRemain = saturate( 1.0 - pprCov );
					needPixel = forceRt || ( pprRemain > 1e-4 );
				}
			}
			if( needPixel )
			{
				const float z = SsrLoadDepth0( id );
				if( z > SSR_DEPTH_FAR )
				{
					wanted = true;
					distance = SSR_Distance( z );
					normal = normalRoughness.xyz;
				}
			}
		}
	}
	if( wanted )
	{
		InterlockedOr( gs_Wanted, 1u );
		if( isPpr )
		{
			InterlockedOr( gs_AnyPprWanted, 1u );
		}
	}
	GroupMemoryBarrierWithGroupSync();
	if( gs_Wanted == 0u )
	{
		// a planar pixel is left as the planar pass wrote it, except where the fill makes its whole reflection ( forceRt:
		// r_ssrRtDebug 2, r_pprRays ): with r_pprRays no planar pass has written it, and it would keep an old frame's value
		if( inView && ( !isPpr || forceRt ) )
		{
			u_Out[outCoord] = float4( 0.0, 0.0, 0.0, 0.0 );
		}
		return;									// the whole group: uniform, after the last barrier it reaches
	}
	const int2 tileOrigin = int2( groupId.xy ) * 4 - 1;
	if( groupIndex < 49u )
	{
		const int2 h = tileOrigin + int2( int( groupIndex ) % 7, int( groupIndex ) / 7 );
		const int2 s = h * 2;
		float4 tapNormalRoughness = float4( 0.0, 0.0, 1.0, 1.5 );
		float tapDepth = 0.0;
		float4 tapTrace = float4( 0.0, 0.0, 0.0, 0.0 );
		if( h.x >= 0 && h.y >= 0 && h.x < g_Ssr.viewOrigin.z && h.y < g_Ssr.viewOrigin.w && s.x < int( g_Ssr.viewSize.x ) && s.y < int( g_Ssr.viewSize.y ) )
		{
			tapTrace = t_Trace.Load( int3( h, 0 ) );
			if( tapTrace.a > 1e-5 )
			{
				InterlockedOr( gs_AnyTrace, 1u );
			}
			tapNormalRoughness = SsrLoadNormalRoughness( s );
			tapDepth = SsrLoadDepth0( s );
			if( gs_AnyPprWanted != 0u && tapTrace.a > 1e-5 )
			{
				const bool sActive = ( tapNormalRoughness.w < cutoff ) || ( tapNormalRoughness.w >= 1.75 && max( tapNormalRoughness.w - 2.0, 0.0 ) < cutoff );
				if( !sActive || !( tapDepth > SSR_DEPTH_FAR ) )
				{
					[unroll]
					for( int sub = 1; sub < 4; ++sub )
					{
						const int2 p = min( s + int2( sub & 1, sub >> 1 ), int2( g_Ssr.viewSize.xy ) - 1 );
						const float4 nrSub = SsrLoadNormalRoughness( p );
						if( nrSub.w >= 1.75 && max( nrSub.w - 2.0, 0.0 ) < cutoff )
						{
							const float zSub = SsrLoadDepth0( p );
							if( zSub > SSR_DEPTH_FAR )
							{
								tapNormalRoughness = nrSub;
								tapDepth = zSub;
								break;
							}
						}
					}
				}
			}
		}
		gs_NormalRoughness[groupIndex] = tapNormalRoughness;
		gs_Dist[groupIndex] = ( tapDepth > SSR_DEPTH_FAR ) ? SSR_Distance( tapDepth ) : 0.0;
		gs_Trace[groupIndex] = tapTrace;
	}
	GroupMemoryBarrierWithGroupSync();
	if( inView )
	{
		if( !wanted )
		{
			if( !isPpr || forceRt )
			{
				u_Out[outCoord] = float4( 0.0, 0.0, 0.0, 0.0 );
			}
		}
		else if( !isPpr )
		{
			u_Out[outCoord] = ( gs_AnyTrace != 0u ) ? SsrResolve( id, tileOrigin, fade, effRough, distance, normal, false ) : float4( 0.0, 0.0, 0.0, 0.0 );
		}
		else if( ( gs_AnyTrace != 0u || forceRt ) && ( forceRt || pprRemain > 1e-4 ) )
		{
			if( forceRt && gs_AnyTrace == 0u )
			{
				u_Out[outCoord] = float4( 0.0, 0.0, 0.0, 0.0 );
			}
			else
			{
				const float4 rtVal = SsrResolve( id, tileOrigin, fade, effRough, distance, normal, true );
				if( rtVal.a > 0.0 || forceRt )
				{
					u_Out[outCoord] = pprVal + pprRemain * rtVal;
				}
			}
		}
	}
#elif PASS == 4
	// K5b, form A: the trace's first test at its start pixel 2h ( smooth, not the sky ), counted a wave at a time
	const int2 start = id * 2;
	bool smooth = false;
	if( id.x < g_Ssr.viewOrigin.z && id.y < g_Ssr.viewOrigin.w && start.x < int( g_Ssr.viewSize.x ) && start.y < int( g_Ssr.viewSize.y ) )
	{
		smooth = SsrLoadNormalRoughness( start ).w < g_Ssr.parms0.y && SsrLoadDepth0( start ) > SSR_DEPTH_FAR;
	}
	// summed in the group's shared memory, one atomic a group ( no wave intrinsics: FXC / SM 5 and devices without subgroup
	// ballot compile and run it; Neon's review of K5b, 1 )
	if( groupIndex == 0 )
	{
		gs_WakeCount = 0;
	}
	GroupMemoryBarrierWithGroupSync();
	if( smooth )
	{
		InterlockedAdd( gs_WakeCount, 1u );
	}
	GroupMemoryBarrierWithGroupSync();
	if( groupIndex == 0 && gs_WakeCount > 0u )
	{
		u_Count.InterlockedAdd( 0, gs_WakeCount );
	}
#else
	if( id.x >= int( g_Ssr.viewSize.x ) || id.y >= int( g_Ssr.viewSize.y ) )
	{
		return;
	}
	const int mode = g_Ssr.parms3.z;
	float4 v;
	if( mode == 4 )
	{
		v = t_Resolved.Load( int3( g_Ssr.viewOrigin.xy + id, 0 ) );
		v.rgb = v.rgb / ( 1.0 + v.rgb );
	}
	else if( mode == 5 )
	{
		v = t_Resolved.Load( int3( g_Ssr.viewOrigin.xy + id, 0 ) ).aaaa;
	}
	else
	{
		v = t_Trace.Load( int3( id >> 1, 0 ) );
		v.rgb = v.rgb / ( 1.0 + v.rgb );
	}
	u_Out[g_Ssr.viewOrigin.xy + id] = float4( saturate( v.rgb ), 1.0 );
#endif
}
