// supersample_shrink.cs.hlsl - WP-J32, supersampling's shrink ( plans/renderer-upgrade/supersample-2026-11-27/00-PROPOSAL.md,
// 2.3 ). A scaled view's scene and TAA ran at the render size; this pass writes the view's place in the window, which the
// tonemap and the bloom then read in place of the scene's images:
//   colour    the mean over the window pixel's footprint ( the render pixels it covers, each weighted by the area covered;
//             the scale is the viewport's size over the place's on each axis ), taken on PQ-encoded values and decoded,
//             alpha 1. It is the mean TAA's history holds: the curve below is TAA's, copied from taa.cs.hlsl. A mean in
//             linear light lets one very bright sample own its pixel ( a lamp of 20 on a quarter of a pixel over a wall of
//             0.05 gives 0.58 by the PQ mean and 5.0 by the linear one ). PQEncode clips at r_taaMaxRadiance, so a view
//             without TAA is clipped there too
//   mask      the footprint's texel with the largest red, both its channels: the mask vouches for an emitter, and its green
//             carries that texel's style slot ( red times 2^slot ), which a mean would turn into a style no light has
//   depth 0   one render pixel, the nearest to the window pixel's centre ( at an even factor the one up and left of it ):
//             the bloom reads one depth a pixel
//   depth 2   the farthest depth of everything under each of its texels ( 4 x 4 window pixels ): what the fog's glow reads
//             at that level of the Hi-Z at factor 1
// SHRINK_2X2 1 is the form for a viewport exactly twice its place on both axes ( every view at 2 an axis ): 2 x 2 render
// pixels of equal weight, and the depth's level 2 from one texel of the Hi-Z's level 3. SHRINK_2X2 0 is the general loop:
// at most 3 x 3 render pixels a window pixel at the factors 1 to 2. One thread a window pixel, 16 x 16 a group ( TAA's form ).
// SHRINK_OUTPUTS 0 writes the colour alone and binds nothing else ( a view whose bloom wants neither the mask nor the
// depth ); 1 the colour, the mask and the depth as the flags ask. Every value read from the frame is made safe for TAA's
// curve first ( ShrinkInput ), and a window pixel outside the output images is not written.

#include "vulkan.hlsli"

// *INDENT-OFF*
struct SupersampleShrinkConstants
{
	int4	srcRect;	// xy the view's viewport origin in the render-size images, zw its size
	int4	dstRect;	// xy the view's place in the window, zw its size
	float2	scale;		// render pixels a window pixel on each axis
	float	pqC;		// TAA's PQ range ( r_taaMaxRadiance ) and its inverse, under the names TAA's functions read
	float	invPqC;
	uint	flags;		// 1 the glow mask, 2 the depth's two levels
	uint	pad0;
	uint	pad1;
	uint	pad2;
};
VK_PUSH_CONSTANT ConstantBuffer<SupersampleShrinkConstants> g_Shrink : register( b0 );

#ifndef SHRINK_2X2
	#define SHRINK_2X2 0
#endif
#ifndef SHRINK_OUTPUTS
	#define SHRINK_OUTPUTS 1
#endif

Texture2D<float4> t_Frame : register( t0 );		// _taaResolved, or _currentRenderHDR where TAA did not run
VK_IMAGE_FORMAT( "rgba16f" ) RWTexture2D<float4> u_Color : register( u0 );
#if SHRINK_OUTPUTS
Texture2D<float2> t_Mask : register( t1 );		// _glowMask
Texture2D<float> t_HiZ : register( t2 );		// the Hi-Z, every level
VK_IMAGE_FORMAT( "rg16f" ) RWTexture2D<float2> u_Mask : register( u1 );
VK_IMAGE_FORMAT( "r32f" ) RWTexture2D<float> u_Depth0 : register( u2 );
VK_IMAGE_FORMAT( "r32f" ) RWTexture2D<float> u_Depth2 : register( u3 );
#endif
// *INDENT-ON*

#define SHRINK_MASK		1u
#define SHRINK_DEPTH	2u

// ---- TAA's PQ curve, copied from taa.cs.hlsl as it stands there ( that file is not edited; the package's tools compare
// the two texts ). Its functions read g_TemporalAA.pqC and .invPqC, which are this pass's constants of the same names ----
#define g_TemporalAA g_Shrink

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

float3 PQEncode( float3 image )
{
	float3 L = image * g_TemporalAA.invPqC;
	float3 Lm = pow( max( L, 0.0 ), pq_m1 );
	float3 N = ( pq_c1 + pq_c2 * Lm ) / ( 1.0 + pq_c3 * Lm );
	image = pow( N, pq_m2 );

	return saturate( image );
}

#undef g_TemporalAA
// ---- end of TAA's curve ----

// the frame's value made safe for the curve above, which is TAA's text unchanged: a NaN or a negative to 0, a value above
// the curve's range ( an infinity among them, which PQEncode would turn into a NaN ) to its top, r_taaMaxRadiance, where
// PQEncode clips anyway. SSAA alone reads the scene's frame raw, where TAA's own pass would have done the same
float ShrinkInputChannel( float v )
{
	return ( ( asuint( v ) & 0x7FFFFFFFu ) <= 0x7F800000u ) ? clamp( v, 0.0, g_Shrink.pqC ) : 0.0;
}

float3 ShrinkInput( float3 c )
{
	return float3( ShrinkInputChannel( c.r ), ShrinkInputChannel( c.g ), ShrinkInputChannel( c.b ) );
}

#if SHRINK_OUTPUTS
// the farther of two depths in the engine's depth convention ( DepthConvention.h: the less as reversed-Z keeps it )
float ShrinkFarther( float a, float b )
{
	return DEPTH_CONVENTION_NEARER( a, b ) ? b : a;
}

// the farthest depth of the viewport's render pixels lo to hi ( inclusive, from the viewport's corner ), from the Hi-Z's
// level 0
float ShrinkFarthest( int2 lo, int2 hi )
{
	const int2 org = g_Shrink.srcRect.xy;
	float farthest = t_HiZ.Load( int3( org + lo, 0 ) );
	for( int y = lo.y; y <= hi.y; y++ )
	{
		for( int x = lo.x; x <= hi.x; x++ )
		{
			farthest = ShrinkFarther( farthest, t_HiZ.Load( int3( org + int2( x, y ), 0 ) ) );
		}
	}
	return farthest;
}
#endif

[numthreads( 16, 16, 1 )]
void main( uint3 globalId : SV_DispatchThreadID )
{
	const int2 q = int2( globalId.xy );				// the window pixel, from the corner of the view's place
	const int2 dstOrigin = g_Shrink.dstRect.xy;
	const int2 dstSize = g_Shrink.dstRect.zw;
	if( any( q >= dstSize ) )
	{
		return;
	}
	const int2 dstPixel = dstOrigin + q;
	uint outWidth, outHeight;
	u_Color.GetDimensions( outWidth, outHeight );
	if( any( dstPixel >= int2( outWidth, outHeight ) ) )
	{
		return;		// a place in the window past the images ( a window that shrank under the frame )
	}
	const int2 srcOrigin = g_Shrink.srcRect.xy;
	const int2 srcLast = g_Shrink.srcRect.zw - 1;	// the viewport's last pixel, from its corner
	const float2 s = g_Shrink.scale;
	const uint flags = g_Shrink.flags;

#if SHRINK_2X2
	// the four render pixels of equal weight
	const int2 base = 2 * q;
	const int3 p00 = int3( srcOrigin + base, 0 );
	const int3 p10 = int3( srcOrigin + base + int2( 1, 0 ), 0 );
	const int3 p01 = int3( srcOrigin + base + int2( 0, 1 ), 0 );
	const int3 p11 = int3( srcOrigin + base + int2( 1, 1 ), 0 );
	const float3 meanPQ = 0.25 * ( PQEncode( ShrinkInput( t_Frame.Load( p00 ).rgb ) ) + PQEncode( ShrinkInput( t_Frame.Load( p10 ).rgb ) )
								   + PQEncode( ShrinkInput( t_Frame.Load( p01 ).rgb ) ) + PQEncode( ShrinkInput( t_Frame.Load( p11 ).rgb ) ) );
	u_Color[dstPixel] = float4( PQDecode( meanPQ ), 1.0 );

#if SHRINK_OUTPUTS
	if( ( flags & SHRINK_MASK ) != 0 )
	{
		// the largest red of the four, the first of equals; a NaN never wins, as in the general loop
		const float2 m00 = t_Mask.Load( p00 );
		const float2 m10 = t_Mask.Load( p10 );
		const float2 m01 = t_Mask.Load( p01 );
		const float2 m11 = t_Mask.Load( p11 );
		float2 best = float2( -1.0, 0.0 );
		best = ( m00.r > best.r ) ? m00 : best;
		best = ( m10.r > best.r ) ? m10 : best;
		best = ( m01.r > best.r ) ? m01 : best;
		best = ( m11.r > best.r ) ? m11 : best;
		u_Mask[dstPixel] = max( best, float2( 0.0, 0.0 ) );
	}
#endif

	// level 0: the up and left of the four, the pixel nearest the centre at an even factor
	const int2 nearest = base;
#else
	// the footprint: render pixels a to b on each axis ( from the viewport's corner ), each weighted by the area covered
	const float2 a = float2( q ) * s;
	const float2 b = float2( q + 1 ) * s;
	const int2 lo = int2( floor( a ) );
	const int2 hi = min( int2( ceil( b ) ) - 1, srcLast );

	float3 sumPQ = float3( 0.0, 0.0, 0.0 );
	float weightSum = 0.0;
#if SHRINK_OUTPUTS
	float2 best = float2( -1.0, 0.0 );
#endif
	for( int y = lo.y; y <= hi.y; y++ )
	{
		const float wy = min( b.y, float( y + 1 ) ) - max( a.y, float( y ) );
		for( int x = lo.x; x <= hi.x; x++ )
		{
			const float w = wy * ( min( b.x, float( x + 1 ) ) - max( a.x, float( x ) ) );
			if( w > 0.0 )
			{
				const int3 p = int3( srcOrigin + int2( x, y ), 0 );
				sumPQ += w * PQEncode( ShrinkInput( t_Frame.Load( p ).rgb ) );
				weightSum += w;
#if SHRINK_OUTPUTS
				if( ( flags & SHRINK_MASK ) != 0 )
				{
					// the largest red of the footprint, the first of equals
					const float2 m = t_Mask.Load( p );
					best = ( m.r > best.r ) ? m : best;
				}
#endif
			}
		}
	}
	u_Color[dstPixel] = float4( PQDecode( sumPQ / max( weightSum, 1e-6 ) ), 1.0 );

#if SHRINK_OUTPUTS
	if( ( flags & SHRINK_MASK ) != 0 )
	{
		u_Mask[dstPixel] = max( best, float2( 0.0, 0.0 ) );
	}
#endif

	// level 0: the render pixel that holds the window pixel's centre, the up and left one where the centre is on an edge
	const int2 nearest = clamp( int2( ceil( ( float2( q ) + 0.5 ) * s ) ) - 1, int2( 0, 0 ), srcLast );
#endif

#if SHRINK_OUTPUTS
	if( ( flags & SHRINK_DEPTH ) != 0 )
	{
		u_Depth0[dstPixel] = t_HiZ.Load( int3( srcOrigin + nearest, 0 ) );

		// level 2: written by the thread of each texel's first window pixel in the view
		if( ( ( dstPixel.x & 3 ) == 0 || q.x == 0 ) && ( ( dstPixel.y & 3 ) == 0 || q.y == 0 ) )
		{
			const int2 texel = dstPixel >> 2;
			uint level2Width, level2Height;
			u_Depth2.GetDimensions( level2Width, level2Height );
			if( all( texel < int2( level2Width, level2Height ) ) )
			{
				// the texel's window pixels in the view, from the view's corner ( hiWindow is past the last )
				const int2 loWindow = max( texel * 4, dstOrigin ) - dstOrigin;
				const int2 hiWindow = min( texel * 4 + 4, dstOrigin + dstSize ) - dstOrigin;
				float farthest;
#if SHRINK_2X2
				// a whole texel lies on 8 x 8 render pixels, one texel of the Hi-Z's level 3 where they are aligned to it
				const int2 renderLo = srcOrigin + 2 * loWindow;
				uint level0Width, level0Height, levels;
				t_HiZ.GetDimensions( 0, level0Width, level0Height, levels );
				const int2 level3Size = int2( level0Width >> 3, level0Height >> 3 );
				if( levels > 3 && all( hiWindow - loWindow == int2( 4, 4 ) ) && all( ( renderLo & 7 ) == int2( 0, 0 ) )
						&& all( ( renderLo >> 3 ) < level3Size ) )
				{
					farthest = t_HiZ.Load( int3( renderLo >> 3, 3 ) );
				}
				else
				{
					farthest = ShrinkFarthest( 2 * loWindow, min( 2 * hiWindow - 1, srcLast ) );
				}
#else
				farthest = ShrinkFarthest( int2( floor( float2( loWindow ) * s ) ), min( int2( ceil( float2( hiWindow ) * s ) ) - 1, srcLast ) );
#endif
				u_Depth2[texel] = farthest;
			}
		}
	}
#endif
}
