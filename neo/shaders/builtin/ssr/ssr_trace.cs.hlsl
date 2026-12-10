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
Texture2D<float>	t_Depth0	: register( t0 );	// _cszBuffer mip 0: the single-sampled depth, the render size
Texture2D<float>	t_DepthPyr	: register( t1 );	// _ssrDepth: pixel levels 1 .. 7 in mips 0 .. 6, the view's cells
Texture2D<float4>	t_Normals	: register( t2 );	// _currentNormals: rgb the normal * 0.5 + 0.5, a the roughness ( 1 untagged )
Texture2D<float4>	t_Chain		: register( t3 );	// _ssrColor: last frame's picture, 6 levels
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
bool	SsrAcceptHit( float3 o, int2 cell, float2 hitXY, float3 dirWorld, float3 startNormal )
{
	const float3 n = SsrLoadNormalRoughness( cell ).xyz;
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
bool	SsrMarchHiZ( float3 o, float3 d, float3 dirWorld, float3 startNormal, out float3 hitPos, out float hitT )
{
	const float3 invD = float3( SsrSafeRcp( d.x ), SsrSafeRcp( d.y ), SsrSafeRcp( d.z ) );
	const float2 exitSide = float2( d.x >= 0.0 ? 1.0 : 0.0, d.y >= 0.0 ? 1.0 : 0.0 );
	const float2 overshoot = float2( d.x >= 0.0 ? 0.005 : -0.005, d.y >= 0.0 ? 0.005 : -0.005 );
	const float2 cellMax = g_Ssr.viewSize.xy - 0.001;
	const int maxLevel = g_Ssr.parms3.y;

	int level = 0;
	int blockLevel = -1;						// the level and cell of the last failed climb ( K5b )
	int2 blockCell = int2( 0, 0 );
	float t;
	{
		const float2 exitPlane = floor( o.xy ) + exitSide + overshoot;
		const float2 te = ( exitPlane - o.xy ) * invD.xy;
		t = min( te.x, te.y );
	}

	bool found = false;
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
		const float size = float( 1u << uint( level ) );
		const float2 cell = floor( p.xy / size );
		const float surfaceZ = SsrLoadHiZ( int2( cell ), level );

		const float2 exitPlane = ( cell + exitSide ) * size + overshoot;
		const float2 te = ( exitPlane - o.xy ) * invD.xy;
		const float tExit = min( te.x, te.y );
		// review K-b ( Neon 1, 2 ): a ray whose depth step lies inside SsrSafeRcp's clamp ( |d.z| <= 1e-7 ) does not reach a
		// surface by depth ( its clamped reciprocal put the crossing BEFORE t ), and a crossing never lies before t; the cell
		// is left at its exact exit, not the overshot one, so a crossing in the overshoot strip belongs to the next cell
		const float tSurface = ( d.z < -1e-7 ) ? max( ( surfaceZ - o.z ) * invD.z, t ) : 3.4e38;
		const float2 teExact = ( ( cell + exitSide ) * size - o.xy ) * invD.xy;
		const float tExitExact = min( teExact.x, teExact.y );

		if( SSR_IsNearer( p.z, surfaceZ ) )
		{
			if( tExitExact < tSurface )
			{
				t = tExit;
				int up = min( level + 1, maxLevel );
				if( up == blockLevel )
				{
					const float2 q = o.xy + d.xy * t;
					if( all( int2( floor( q / float( 1u << uint( up ) ) ) ) == blockCell ) )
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
					if( SsrAcceptHit( o, int2( cell ), o.xy + d.xy * tSurface, dirWorld, startNormal ) )
					{
						t = tSurface;
						found = true;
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
			blockCell = int2( cell );
			budget++;
			level--;
		}
		else if( surfaceZ > SSR_DEPTH_FAR )
		{
			const float sceneDistance = SSR_Distance( surfaceZ );
			const float behind = SSR_Distance( p.z ) - sceneDistance;
			if( behind <= SsrThickness( sceneDistance ) && SsrAcceptHit( o, int2( cell ), p.xy, dirWorld, startNormal ) )
			{
				found = true;
				break;
			}
			t = tExit;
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
	if( dot( dir, normal ) <= 0.0 )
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
	if( !SsrMarchHiZ( o, d, dir, normal, hit, hitT ) )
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
	// the march took only a hit that faces the ray and, near its start, lies on another surface ( SsrAcceptHit, K5b ); the
	// texel under the hit is the march's cell but where the hit sits on its edge: the same tests again
	if( !SsrAcceptHit( o, texel, hit.xy, dir, normal ) )
	{
		return float4( 0.0, 0.0, 0.0, 0.0 );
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
		const float3 hitNormal = SsrLoadNormalRoughness( texel ).xyz;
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
	float3 colour = t_Chain.SampleLevel( s_LinearClamp, q * g_Ssr.chain.zw, level ).rgb;
#if PASS == 0
	// WP-R7 ( Wave 3B ): un-fog last frame's post-fog t_Chain hit colour and integrate volumetric
	// fog along the true 3D reflected segment P -> H through t_FroxelResolved ( handles forward,
	// backward, transverse, and localized/bounded media without double-fogging t_Chain ).
	if( froxelFogParms.fogParms.x > 0.0 && froxelFogParms.fogParms.y == 0.0 )
	{
		const float2 hitUV = saturate( hitAt.xy * g_Ssr.viewSize.zw );
		const float4 fogHit = FroxelFogSample( hitUV, FroxelFogViewDepth( surfaceZ ) );

		float3 segInScatter = float3( 0.0, 0.0, 0.0 );
		float segT = 1.0;

		const float4 c0 = SsrClip( position );
		const float4 c1 = SsrClip( hitWorld );
		const float segLen = length( hitWorld - position );
		const float invStoreScale = froxelFogParms.boundsParms.z;
		if( c0.w > 1e-3 && c1.w > 1e-3 && segLen > 1e-3 && invStoreScale > 0.0 )
		{
			const bool bounded = froxelFogParms.boundsParms.x > 0.0;
			static const int SSR_FOG_STEPS = 8;
			const float ds = segLen / float( SSR_FOG_STEPS );
			[unroll]
			for( int stepIdx = 0; stepIdx < SSR_FOG_STEPS; ++stepIdx )
			{
				const float u = ( float( stepIdx ) + 0.5 ) / float( SSR_FOG_STEPS );
				const float4 c = lerp( c0, c1, u );
				const float viewDepth = c.w;
				const float s = FroxelSliceOfWarped( viewDepth, froxelFogParms.depthParms.x, froxelFogParms.depthParms.y, froxelFogParms.warpParms, froxelFogParms.warpSeg );
				if( s < froxelFogParms.volumeParms.z )
				{
					const float2 uv = float2( 0.5 + 0.5 * c.x / viewDepth, 0.5 - 0.5 * c.y / viewDepth );
					if( !bounded || ( all( uv >= froxelFogParms.boundsRect.xy ) && all( uv <= froxelFogParms.boundsRect.zw ) && s >= froxelFogParms.boundsParms.y ) )
					{
						const float3 uvw = float3( min( saturate( uv ) * froxelFogParms.volumeParms.xy, froxelFogParms.reserved.zw ), s * froxelFogParms.volumeParms.w );
						const float4 raw = t_FroxelResolved.SampleLevel( s_FroxelLinearClamp, uvw, 0.0 );
						const float sigmaT = max( raw.a, 0.0 ) * invStoreScale;
						const float3 scatter = max( raw.rgb, 0.0 ) * invStoreScale;
						const float tau = sigmaT * ds;
						const float slabT = exp( -tau );
						const float slabW = ( tau > 1e-2 ) ? ( 1.0 - slabT ) / max( sigmaT, 1e-7 ) : ds * ( 1.0 - tau * ( 0.5 - tau / 6.0 ) );
						segInScatter += segT * scatter * slabW;
						segT *= slabT;
					}
				}
			}
		}

		const float hitT = max( fogHit.a, 0.05 );
		const float maxGain = lerp( 4.0, 1.0, saturate( level * 0.5 ) );
		const float unfogScale = min( segT / hitT, maxGain );
		colour = segInScatter + max( colour - fogHit.rgb, 0.0 ) * unfogScale;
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
// TRACK K ( K5b, form C ): an 8 x 8 group of view pixels reads the 5 x 5 half-size results round it ( their trace, and their
// start pixel's normal, roughness and depth ) once into groupshared memory, not four times a pixel; the weights and their
// order are the same, so the result is the same to the bit. A group none of whose pixels wants a reflection reads nothing
// more than its own pixels' roughness, as before
groupshared float4	gs_NormalRoughness[25];
groupshared float	gs_Depth[25];
groupshared float4	gs_Trace[25];
groupshared uint	gs_Wanted;

float4	SsrResolve( int2 pixel, int2 groupBase, float fade, float distance, float3 normal )
{
	const float cutoff = g_Ssr.parms0.y;

	// the half-size results sit at the view pixels 2h ( centres 2h + 0.5 ): pixel p lies at p / 2 among them
	const int2 base = pixel >> 1;
	const float2 f = float2( pixel & 1 ) * 0.5;
	float4 sum = float4( 0.0, 0.0, 0.0, 0.0 );
	float weightSum = 0.0;
	[unroll]
	for( int j = 0; j < 2; j++ )
	{
		[unroll]
		for( int i = 0; i < 2; i++ )
		{
			const int2 h = base + int2( i, j );
			const float wb = ( i == 0 ? 1.0 - f.x : f.x ) * ( j == 0 ? 1.0 - f.y : f.y );
			const int tile = ( h.y - groupBase.y ) * 5 + ( h.x - groupBase.x );
			if( wb <= 0.0 )
			{
				continue;
			}
			const float4 sNormalRoughness = gs_NormalRoughness[tile];		// roughness 2 outside the view: skipped below
			if( !( sNormalRoughness.w < cutoff ) )
			{
				continue;							// its ray was never traced: it carries nothing
			}
			const float zs = gs_Depth[tile];
			if( !( zs > SSR_DEPTH_FAR ) )
			{
				continue;
			}
			const float wd = saturate( 1.0 - abs( SSR_Distance( zs ) - distance ) / max( 0.02 * distance, 1e-4 ) );
			const float nd = saturate( dot( sNormalRoughness.xyz, normal ) );
			const float nd2 = nd * nd;
			const float nd4 = nd2 * nd2;
			const float w = wb * wd * nd4 * nd4;
			if( !( w > 0.0 ) )
			{
				continue;							// not read: 0 x a bad value would still be NaN ( Neon's review, 3 )
			}
			sum += gs_Trace[tile] * w;
			weightSum += w;
		}
	}
	return ( weightSum > 1e-4 ) ? sum * ( fade / weightSum ) : float4( 0.0, 0.0, 0.0, 0.0 );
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
	}
	GroupMemoryBarrierWithGroupSync();
	const bool inView = id.x < int( g_Ssr.viewSize.x ) && id.y < int( g_Ssr.viewSize.y );
	const float cutoff = g_Ssr.parms0.y;
	bool wanted = false;
	float fade = 0.0;
	float distance = 0.0;
	float3 normal = float3( 0.0, 0.0, 1.0 );
	if( inView )
	{
		const float4 normalRoughness = SsrLoadNormalRoughness( id );
		fade = 1.0 - smoothstep( cutoff - g_Ssr.parms0.z, cutoff, normalRoughness.w );
		if( fade > 0.0 )							// rough or untagged: nothing more is read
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
	if( wanted )
	{
		InterlockedOr( gs_Wanted, 1u );
	}
	GroupMemoryBarrierWithGroupSync();
	if( gs_Wanted == 0u )
	{
		if( inView )
		{
			u_Out[g_Ssr.viewOrigin.xy + id] = float4( 0.0, 0.0, 0.0, 0.0 );
		}
		return;									// the whole group: uniform, after the last barrier it reaches
	}
	const int2 groupBase = int2( groupId.xy ) * 4;
	if( groupIndex < 25u )
	{
		const int2 h = groupBase + int2( int( groupIndex ) % 5, int( groupIndex ) / 5 );
		const int2 s = h * 2;
		float4 tapNormalRoughness = float4( 0.0, 0.0, 1.0, 2.0 );
		float tapDepth = 0.0;
		float4 tapTrace = float4( 0.0, 0.0, 0.0, 0.0 );
		if( h.x < g_Ssr.viewOrigin.z && h.y < g_Ssr.viewOrigin.w && s.x < int( g_Ssr.viewSize.x ) && s.y < int( g_Ssr.viewSize.y ) )
		{
			tapNormalRoughness = SsrLoadNormalRoughness( s );
			tapDepth = SsrLoadDepth0( s );
			tapTrace = t_Trace.Load( int3( h, 0 ) );
		}
		gs_NormalRoughness[groupIndex] = tapNormalRoughness;
		gs_Depth[groupIndex] = tapDepth;
		gs_Trace[groupIndex] = tapTrace;
	}
	GroupMemoryBarrierWithGroupSync();
	if( inView )
	{
		u_Out[g_Ssr.viewOrigin.xy + id] = wanted ? SsrResolve( id, groupBase, fade, distance, normal ) : float4( 0.0, 0.0, 0.0, 0.0 );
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
