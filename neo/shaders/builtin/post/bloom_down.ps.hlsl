// bloom_down.ps.hlsl - halves the bloom's source into the next level: thirteen bilinear taps of the source's
// rectangle, combined as five boxes ( an inner box of the four ( +-1, +-1 ) taps at weight 0.5 and four outer
// boxes of four taps each at 0.125, the centre tap shared by all four outer boxes ). Its marginal along either
// axis is [ 1 3 4 4 3 1 ] / 16 over six source texels ( the 2D kernel is not that row's outer product, but
// like it is zero at every frequency a halving folds back ). The passes after the first ( FIRST 0 ) read
// already scrubbed levels and just filter. The first pass of the chain ( FIRST 1, the frame into level 0 ) is
// the GLOW's ( WP-G3 ): it reads the footprint's thirty-six frame pixels one by one, scrubs each to the ceiling
// ( at most BLOOM_SCRUB_BOUND ), killing NaNs and infinities before they can spread, and thresholds each by
// itself before the same thirteen taps are formed from them, because a threshold on a bilinear tap ( the mean of
// four pixels ) depends on how a small lamp falls on the taps' grid, and its glow then pulses as it moves; and
// it weights every tap by the firefly knee, so a lone very bright pixel adds only about the knee to the bloom.
// Two shorter forms were measured and dropped: the same footprint in a loop over local arrays ( the chain cost five
// times as much ), and the texel's own four pixels alone ( cheap, but a two-by-two box is no filter: a small
// lamp's halo jumped as it moved ). A first pass on thirteen bilinear taps with no threshold was the MIX of
// v0001.3r, removed by WP-G4.
// The first pass writes a second target, the wide levels' source, which level 1's reduction reads instead of
// level 0: the texel's own four pixels' light under a box. FIRST 2 is FIRST 1 reading the frame's depth too: a
// pixel of the view weapon is black to the bloom ( WP-G4 ), and each of the four pixels' light enters the wide
// levels' source times its own nearness ( the distance tail ).

#include "vulkan.hlsli"
#include "bloom_cb.h"
#include "bloom.inc.hlsl"

// the first pass's permutations ( 1 to 4 ) write two targets from the frame's pixels; 0 and 5 reduce a level by the plain
// filter ( 5, WP-J21: level 1's, with the fog's glow added )
#define BLOOM_FIRST_PASS ( FIRST >= 1 && FIRST <= 4 )

// *INDENT-OFF*
Texture2D t_Source : register( t0 );
#if FIRST
Buffer<uint> t_Exposure : register( t1 );
#endif
#if FIRST == 2 || FIRST == 4
Texture2D<float> t_Depth : register( t2 );	// the frame's depth at full size ( the Hi-Z image's mip 0 )
#endif
#if FIRST == 5
// WP-J21, the fog's glow ( FIRST 5, level 1's reduction ): the Hi-Z image's mip 2 ( the farthest depth of each 4 x 4 of the
// frame's pixels ), the resolved frame, the fog's never-glowing integral, and the fog set ( b1, t15, s5 ) as the fogged
// shaders have it, here in this layout's one set
Texture2D<float> t_HiZ : register( t2 );
Texture2D t_Frame : register( t3 );
Texture3D<float> t_NoGlowVolume : register( t4 );
#define FROXEL_FOG_SET 0
#include "froxel_fog.inc.hlsl"
#endif
#if FIRST >= 3 && FIRST <= 4
// WP-J21, the bloom's gate: t_Source is the gate's output ( bloom_gate.cs.hlsl ), read through its tiles' flags, one a
// 16 x 16 tile of the view: 0 where no mask lies within 8 pixels of the tile, whose pixels then hold nothing that passes
Texture2D<uint> t_Flags : register( t3 );
#endif
SamplerState s_Linear : register( s0 );

VK_PUSH_CONSTANT ConstantBuffer<BloomConstants> g_Bloom : register( b0 );
// *INDENT-ON*

#if FIRST
// The scrub, per channel, on the value's bits rather than a float compare: a compare against 0 rejects a
// NaN only as long as no compiler or driver rewrites it under a fast-math rule, and a bit test cannot be
// rewritten. A positive finite value and +0 have bits up to 0x7F7FFFFF and take the min; +Inf is
// 0x7F800000 and becomes the ceiling; every NaN, and every negative value, -0 and -Inf with their sign
// bit, is above and becomes 0. The ceiling is what the C++ sends in exposure.z ( the cvar r_bloomCeiling,
// held to 1 .. BLOOM_SCRUB_BOUND there ): a value a few times the brightest emitter, which no light of
// the engine reaches and which holds a firefly of any size, where the knee below bounds only
// a lone bright pixel
float BloomScrub( float v )
{
	return ( asuint( v ) <= 0x7F800000u ) ? min( v, g_Bloom.exposure.z ) : 0.0;
}

float3 BloomScrub3( float3 v )
{
	return float3( BloomScrub( v.r ), BloomScrub( v.g ), BloomScrub( v.b ) );
}

// The firefly knee's weight for a tap of mean luminance L: k / ( k + L * E ), written so nothing divides by k. A
// tap of exposed luminance L survives at most about knee/(knee+L*E) of itself, so a lone very bright pixel adds
// at most about a third of the knee. k <= 0 turns the knee off: every weight is then 1, the plain filter on
// scrubbed taps
float BloomKneeWeightL( float L, float k, float E )
{
	return ( k > 0.0 ) ? k / ( k + L * E ) : 1.0;
}

// A box's weighted mean of its four taps. The floor on the weight sum keeps a box whose weights all came out 0
// at 0 instead of a NaN
float3 BloomBox( float3 c0, float w0, float3 c1, float w1, float3 c2, float w2, float3 c3, float w3 )
{
	return ( c0 * w0 + c1 * w1 + c2 * w2 + c3 * w3 ) / max( w0 + w1 + w2 + w3, 1e-30 );
}

// The glow ( WP-G3 ): what of a frame pixel enters the chain. A pixel of exposed brightness B
// ( its largest channel times E, the unit of the tonemapper's scaled luminance ) keeps the share of itself that
// stands above the threshold T, with a soft knee of half-width K round T so that a surface crossing it does not
// pop. The brightness is the largest channel, not the luminance, so that a saturated lamp ( a cyan panel, a red
// light ) glows as readily as a white one of the same strength. The C++ sends T in exposure.w ( above 0 )
// and K in srcInvSize.z. E is finite ( held where it is made ) and the pixel is scrubbed, so B is finite
// and the share lies in 0 .. 1
float3 BloomGlowPixel( float3 c, float E )
{
	const float T = g_Bloom.exposure.w;
	const float K = g_Bloom.srcInvSize.z;
	const float B = max( c.r, max( c.g, c.b ) ) * E;
	float soft = clamp( B - T + K, 0.0, 2.0 * K );
	const float denom4K = 4.0 * K + 1e-5;
	soft = soft * soft / denom4K;
	const float over = max( soft, B - T );
	return c * saturate( over / max( B, 1e-5 ) );
}
#endif

#if FIRST == 2 || FIRST == 4
// WP-G3, the distance tail. The first pass writes two targets: level 0 with all of the light ( the core, which
// every lamp keeps ) and the wide levels' source, which level 1's reduction reads instead of level 0. In FIRST 2 a
// pixel's light enters that source times its NEARNESS: a lamp nearer than the near distance keeps the whole tail the
// player set, one beyond the far distance the share in tailDist.z of it ( 0: its core alone ). The nearness is that
// of the OPAQUE surface at each lit pixel ( the depth prepass's depth: a translucent emitter, a flame or a flare,
// writes none and takes the distance of what is behind it ): a small solid lamp in front of a far wall is near, and
// the wall behind it is not lit. The distance along the view axis is the froxel fog's conversion
// ( FroxelFogViewDepth ), z / ( depth + w ) with the projection's two depth terms; the clear value comes back
// infinitely far ( the sky where nothing wrote depth; a lamp seen in a mirror or on a camera screen takes the
// distance of that surface, which is drawn into the depth prepass )
float BloomViewDistance( float deviceDepth )
{
	// F4: un-hack weapon-range depth (idRenderMatrix::ApplyDepthHack) before view distance so emissive weapon parts get
	// accurate nearness instead of ~3-unit max tail; tailDepth.x > 0 identifies reversed-Z independently of tailDepth.w
	float z = deviceDepth;
	if( g_Bloom.tailDepth.x > 0.0 )
	{
		if( z > 0.75 )
		{
			z = ( z - 0.75 ) * 4.0;
		}
	}
	else if( z < 0.25 )
	{
		z = z * 4.0;
	}
	const float denominator = z + g_Bloom.tailDepth.y;
	return ( denominator * g_Bloom.tailDepth.x > 0.0 ) ? g_Bloom.tailDepth.x / denominator : 1e30;
}

// the nearness of a device depth: 1 up to the near distance, the far share from the far distance on. Finite for
// every depth, so a pixel without light times it is still 0
float BloomNearness( float deviceDepth )
{
	const float d = BloomViewDistance( deviceDepth );
	return lerp( g_Bloom.tailDist.z, 1.0, saturate( ( g_Bloom.tailDist.x - d ) * g_Bloom.tailDist.y ) );
}

// WP-G4, the view weapon ( the owner, 2026-11-26: the bloom was "haloing the weapons in total darkness" ): 1 for a
// pixel of the world, 0 for one of the first-person weapon, which is then black to the bloom ( no light into any
// level, no luminance into a tap's knee weight ). The weapon is drawn with idRenderMatrix::ApplyDepthHack, which
// puts all of it in the nearest quarter of the depth range; the C++ sends that bound in tailDepth.z and the depth
// convention's sign in tailDepth.w ( z 1 and w 0: no pixel is the weapon's, and the weapon glows like the world ).
// A translucent surface in front of the weapon ( a muzzle flash over the barrel ) writes no depth and is left out
// with it; over the world it glows
float BloomWorldPixel( float deviceDepth )
{
	return ( deviceDepth * g_Bloom.tailDepth.w > g_Bloom.tailDepth.z ) ? 0.0 : 1.0;
}
#endif

#if FIRST == 5
// WP-J21: the never-glowing integral at a point of the fog view, read as FroxelFogSample reads the fog's own
float BloomFogNoGlow( float2 screenUV, float viewDepth )
{
	if( froxelFogParms.fogParms.x <= 0.0 )
	{
		return 0.0;
	}
	const float s = FroxelFogSlice( viewDepth );
	const float3 uvw = float3( min( screenUV * froxelFogParms.volumeParms.xy, froxelFogParms.reserved.zw ), ( max( s, 1.0 ) - 0.5 ) * froxelFogParms.volumeParms.w );
	return t_NoGlowVolume.SampleLevel( s_FroxelLinearClamp, uvw, 0.0 ) * saturate( s );
}
#endif

#if FIRST >= 3 && FIRST <= 4
bool BloomTileFlag( int2 q, int2 splitCoord, bool allLit, uint f00, uint f10, uint f01, uint f11 )
{
	if( allLit )
	{
		return true;
	}
	const uint row0 = ( q.x >= splitCoord.x ) ? f10 : f00;
	const uint row1 = ( q.x >= splitCoord.x ) ? f11 : f01;
	return ( ( q.y >= splitCoord.y ) ? row1 : row0 ) != 0u;
}

// WP-J27, the hot-pixel boost: a pixel's light in the wide levels' source times the boost the gate wrote beside it ( its
// alpha; 1 where its slot has none, so the light keeps its bits ), the boosted pixel held to the ceiling by one factor for
// its three channels ( its colour kept ). The core, level 0, is not boosted
float3 BloomBoostValue( float3 light, float boost )
{
	if( !( boost > 1.0 ) )
	{
		return light;
	}
	const float top = max( light.r, max( light.g, light.b ) );
	return light * min( boost, g_Bloom.exposure.z / max( top, 1e-30 ) );
}
#endif

void main(
	in float4 pos : SV_Position,
	in float2 uv : UV,
#if BLOOM_FIRST_PASS
	out float4 o_rgba : SV_Target,
	out float4 o_wide : SV_Target1 )
#else
	out float4 o_rgba : SV_Target )
#endif
{
	// the tap centre: level pixel p reads the source at 2 * p, in source texels relative to its rectangle
	const float2 c = 2.0 * pos.xy;
	const float2 origin = g_Bloom.srcRect.xy;
	const float2 size = g_Bloom.srcRect.zw;
	const float2 invSize = g_Bloom.srcInvSize.xy;

#if BLOOM_FIRST_PASS
	// The first pass. Each of the thirteen taps is the mean of four frame pixels, and the footprint's thirty-six frame
	// pixels are read one by one: pixel ( i, j ), named gij, is the one at c + ( i - 3, j - 3 ) in the rectangle's pixel
	// indices ( the tap at c + d is the mean of the pixels c + d - 1 and c + d along either axis ), and a pixel beyond
	// the rectangle is the rectangle's edge pixel. Each is scrubbed and thresholded BY ITSELF ( BloomGlowPixel ), and the
	// thirteen taps and five boxes are then formed from the results: what passes the threshold is a sum over pixels,
	// the same wherever a small lamp stands, behind the same filter. Written out as thirty-six named values, with no
	// loop and no array: the loop over local arrays this first was cost five times as much
	const int2 base = int2( c ) - int2( 3, 3 );
	const int2 last = int2( size ) - int2( 1, 1 );
	const int2 org = int2( origin );
#if FIRST >= 3 && FIRST <= 4
	// WP-J21: where no tile under the footprint holds light that passed the gate there is nothing to add ( the footprint
	// spans at most two tiles an axis, so its corners' tiles are all of them; reuse those four corner flags for all
	// thirty-six pixels and the four centre boosts )
	const int2 lo = clamp( base, int2( 0, 0 ), last ) >> 4;
	const int2 hi = clamp( base + int2( 5, 5 ), int2( 0, 0 ), last ) >> 4;
	const uint f00 = t_Flags.Load( int3( lo, 0 ) );
	const uint f10 = ( hi.x != lo.x ) ? t_Flags.Load( int3( hi.x, lo.y, 0 ) ) : f00;
	const uint f01 = ( hi.y != lo.y ) ? t_Flags.Load( int3( lo.x, hi.y, 0 ) ) : f00;
	const uint f11 = ( hi.x != lo.x && hi.y != lo.y ) ? t_Flags.Load( int3( hi, 0 ) ) : ( ( hi.x != lo.x ) ? f10 : f01 );
	[branch]
	if( ( f00 | f10 | f01 | f11 ) == 0u )
	{
		o_rgba = float4( 0.0, 0.0, 0.0, 1.0 );
		o_wide = float4( 0.0, 0.0, 0.0, 1.0 );
		return;
	}
	const bool allLit = ( f00 != 0u ) && ( f10 != 0u ) && ( f01 != 0u ) && ( f11 != 0u );
	const int2 splitCoord = hi << 4;
#endif
	// The thirty-six pixels, each loaded and scrubbed, and the largest channel among them
	float top = 0.0;
#if FIRST >= 3 && FIRST <= 4
#define BLOOM_PIXEL( i, j ) float3 v##i##j = float3( 0.0, 0.0, 0.0 ); \
	{ \
		const int2 q = clamp( base + int2( i, j ), int2( 0, 0 ), last ); \
		if( BloomTileFlag( q, splitCoord, allLit, f00, f10, f01, f11 ) ) \
		{ \
			v##i##j = min( t_Source.Load( int3( org + q, 0 ) ).rgb, g_Bloom.exposure.z ); \
			top = max( top, max( v##i##j.r, max( v##i##j.g, v##i##j.b ) ) ); \
		} \
	}
#define BLOOM_CENTER_PIXEL( i, j ) float3 v##i##j = float3( 0.0, 0.0, 0.0 ); float b##i##j = 1.0; \
	{ \
		const int2 q = clamp( base + int2( i, j ), int2( 0, 0 ), last ); \
		if( BloomTileFlag( q, splitCoord, allLit, f00, f10, f01, f11 ) ) \
		{ \
			const float4 px = t_Source.Load( int3( org + q, 0 ) ); \
			v##i##j = min( px.rgb, g_Bloom.exposure.z ); \
			b##i##j = px.a; \
			top = max( top, max( v##i##j.r, max( v##i##j.g, v##i##j.b ) ) ); \
		} \
	}
#else
#define BLOOM_PIXEL( i, j ) float3 v##i##j = BloomScrub3( t_Source.Load( int3( org + clamp( base + int2( i, j ), int2( 0, 0 ), last ), 0 ) ).rgb ); top = max( top, max( v##i##j.r, max( v##i##j.g, v##i##j.b ) ) )
#define BLOOM_CENTER_PIXEL( i, j ) BLOOM_PIXEL( i, j )
#endif
	BLOOM_PIXEL( 0, 0 ); BLOOM_PIXEL( 1, 0 ); BLOOM_PIXEL( 2, 0 ); BLOOM_PIXEL( 3, 0 ); BLOOM_PIXEL( 4, 0 ); BLOOM_PIXEL( 5, 0 );
	BLOOM_PIXEL( 0, 1 ); BLOOM_PIXEL( 1, 1 ); BLOOM_PIXEL( 2, 1 ); BLOOM_PIXEL( 3, 1 ); BLOOM_PIXEL( 4, 1 ); BLOOM_PIXEL( 5, 1 );
	BLOOM_PIXEL( 0, 2 ); BLOOM_PIXEL( 1, 2 ); BLOOM_CENTER_PIXEL( 2, 2 ); BLOOM_CENTER_PIXEL( 3, 2 ); BLOOM_PIXEL( 4, 2 ); BLOOM_PIXEL( 5, 2 );
	BLOOM_PIXEL( 0, 3 ); BLOOM_PIXEL( 1, 3 ); BLOOM_CENTER_PIXEL( 2, 3 ); BLOOM_CENTER_PIXEL( 3, 3 ); BLOOM_PIXEL( 4, 3 ); BLOOM_PIXEL( 5, 3 );
	BLOOM_PIXEL( 0, 4 ); BLOOM_PIXEL( 1, 4 ); BLOOM_PIXEL( 2, 4 ); BLOOM_PIXEL( 3, 4 ); BLOOM_PIXEL( 4, 4 ); BLOOM_PIXEL( 5, 4 );
	BLOOM_PIXEL( 0, 5 ); BLOOM_PIXEL( 1, 5 ); BLOOM_PIXEL( 2, 5 ); BLOOM_PIXEL( 3, 5 ); BLOOM_PIXEL( 4, 5 ); BLOOM_PIXEL( 5, 5 );
#undef BLOOM_PIXEL
#undef BLOOM_CENTER_PIXEL

	// The exposure factor after the t_Flags early-out ( and before the threshold branch )
	float adapted = asfloat( t_Exposure[0] );
	if( !( adapted > 0.0 ) )
	{
		adapted = g_Bloom.exposure.y;
	}
	const float E = min( g_Bloom.exposure.x / max( adapted, 0.0001 ), 1.0e9 );

	// Review O2-4: most of a frame is under the threshold, and such a texel has nothing to add. BloomGlowPixel keeps
	// a share above 0 only of a pixel whose B - T + K is above 0 ( the knee's lower end ); the test below is that
	// expression for the brightest of the thirty-six, so where it fails every pixel's share is exactly 0, every tap
	// and box is exactly 0, and the zeros written here are the bits the arithmetic below would write. A NaN in E
	// fails the test too and writes zeros
	[branch]
	if( !( top * E - g_Bloom.exposure.w + g_Bloom.srcInvSize.z > 0.0 ) )
	{
		o_rgba = float4( 0.0, 0.0, 0.0, 1.0 );
		o_wide = float4( 0.0, 0.0, 0.0, 1.0 );
		return;
	}
	const float knee = g_Bloom.srcInvSize.w;

#if FIRST == 2 || FIRST == 4
	// WP-G4: always load the four centre depths ( needed by BloomNearness and centre weapon mask ); guard the
	// thirty-two outer depth reads under tailDepth.w != 0.0 so distance-tail-only frames skip 32 depth loads
#define BLOOM_DEPTH_READ( i, j ) t_Depth.Load( int3( org + clamp( base + int2( i, j ), int2( 0, 0 ), last ), 0 ) )
	const float z22 = BLOOM_DEPTH_READ( 2, 2 );
	const float z32 = BLOOM_DEPTH_READ( 3, 2 );
	const float z23 = BLOOM_DEPTH_READ( 2, 3 );
	const float z33 = BLOOM_DEPTH_READ( 3, 3 );
	const float m22 = BloomWorldPixel( z22 );
	const float m32 = BloomWorldPixel( z32 );
	const float m23 = BloomWorldPixel( z23 );
	const float m33 = BloomWorldPixel( z33 );
	float m00 = 1.0, m10 = 1.0, m20 = 1.0, m30 = 1.0, m40 = 1.0, m50 = 1.0;
	float m01 = 1.0, m11 = 1.0, m21 = 1.0, m31 = 1.0, m41 = 1.0, m51 = 1.0;
	float m02 = 1.0, m12 = 1.0,                                 m42 = 1.0, m52 = 1.0;
	float m03 = 1.0, m13 = 1.0,                                 m43 = 1.0, m53 = 1.0;
	float m04 = 1.0, m14 = 1.0, m24 = 1.0, m34 = 1.0, m44 = 1.0, m54 = 1.0;
	float m05 = 1.0, m15 = 1.0, m25 = 1.0, m35 = 1.0, m45 = 1.0, m55 = 1.0;
	[branch]
	if( g_Bloom.tailDepth.w != 0.0 )
	{
#define BLOOM_WM( i, j ) m##i##j = BloomWorldPixel( BLOOM_DEPTH_READ( i, j ) )
		BLOOM_WM( 0, 0 ); BLOOM_WM( 1, 0 ); BLOOM_WM( 2, 0 ); BLOOM_WM( 3, 0 ); BLOOM_WM( 4, 0 ); BLOOM_WM( 5, 0 );
		BLOOM_WM( 0, 1 ); BLOOM_WM( 1, 1 ); BLOOM_WM( 2, 1 ); BLOOM_WM( 3, 1 ); BLOOM_WM( 4, 1 ); BLOOM_WM( 5, 1 );
		BLOOM_WM( 0, 2 ); BLOOM_WM( 1, 2 );                                     BLOOM_WM( 4, 2 ); BLOOM_WM( 5, 2 );
		BLOOM_WM( 0, 3 ); BLOOM_WM( 1, 3 );                                     BLOOM_WM( 4, 3 ); BLOOM_WM( 5, 3 );
		BLOOM_WM( 0, 4 ); BLOOM_WM( 1, 4 ); BLOOM_WM( 2, 4 ); BLOOM_WM( 3, 4 ); BLOOM_WM( 4, 4 ); BLOOM_WM( 5, 4 );
		BLOOM_WM( 0, 5 ); BLOOM_WM( 1, 5 ); BLOOM_WM( 2, 5 ); BLOOM_WM( 3, 5 ); BLOOM_WM( 4, 5 ); BLOOM_WM( 5, 5 );
#undef BLOOM_WM
	}
#undef BLOOM_DEPTH_READ
	// each pixel's luminance BEFORE the threshold and its light in place ( freeing the unscrubbed v registers )
#define BLOOM_LIT( i, j ) const float l##i##j = dot( v##i##j, float3( 0.2126, 0.7152, 0.0722 ) ) * m##i##j; v##i##j = BloomGlowPixel( v##i##j, E ) * m##i##j
#else
	// each pixel's luminance BEFORE the threshold and its light in place ( freeing the unscrubbed v registers )
#define BLOOM_LIT( i, j ) const float l##i##j = dot( v##i##j, float3( 0.2126, 0.7152, 0.0722 ) ); v##i##j = BloomGlowPixel( v##i##j, E )
#endif
	BLOOM_LIT( 0, 0 ); BLOOM_LIT( 1, 0 ); BLOOM_LIT( 2, 0 ); BLOOM_LIT( 3, 0 ); BLOOM_LIT( 4, 0 ); BLOOM_LIT( 5, 0 );
	BLOOM_LIT( 0, 1 ); BLOOM_LIT( 1, 1 ); BLOOM_LIT( 2, 1 ); BLOOM_LIT( 3, 1 ); BLOOM_LIT( 4, 1 ); BLOOM_LIT( 5, 1 );
	BLOOM_LIT( 0, 2 ); BLOOM_LIT( 1, 2 ); BLOOM_LIT( 2, 2 ); BLOOM_LIT( 3, 2 ); BLOOM_LIT( 4, 2 ); BLOOM_LIT( 5, 2 );
	BLOOM_LIT( 0, 3 ); BLOOM_LIT( 1, 3 ); BLOOM_LIT( 2, 3 ); BLOOM_LIT( 3, 3 ); BLOOM_LIT( 4, 3 ); BLOOM_LIT( 5, 3 );
	BLOOM_LIT( 0, 4 ); BLOOM_LIT( 1, 4 ); BLOOM_LIT( 2, 4 ); BLOOM_LIT( 3, 4 ); BLOOM_LIT( 4, 4 ); BLOOM_LIT( 5, 4 );
	BLOOM_LIT( 0, 5 ); BLOOM_LIT( 1, 5 ); BLOOM_LIT( 2, 5 ); BLOOM_LIT( 3, 5 ); BLOOM_LIT( 4, 5 ); BLOOM_LIT( 5, 5 );
#undef BLOOM_LIT

	// the thirteen taps, each the mean of its four pixels, and its knee weight from the pixels' luminance BEFORE the
	// threshold, so the firefly bound is the knee's own for level 0 ( review O3-9: the wide levels' source
	// below weighs each of its four pixels by itself, so a lone pixel brighter than the knee is cut harder in the
	// tail than in the core )
	const float3 ctr = 0.25 * ( v22 + v32 + v23 + v33 );
	const float wctr = BloomKneeWeightL( 0.25 * ( l22 + l32 + l23 + l33 ), knee, E );
	const float3 i00 = 0.25 * ( v11 + v21 + v12 + v22 );
	const float wi00 = BloomKneeWeightL( 0.25 * ( l11 + l21 + l12 + l22 ), knee, E );
	const float3 i10 = 0.25 * ( v31 + v41 + v32 + v42 );
	const float wi10 = BloomKneeWeightL( 0.25 * ( l31 + l41 + l32 + l42 ), knee, E );
	const float3 i01 = 0.25 * ( v13 + v23 + v14 + v24 );
	const float wi01 = BloomKneeWeightL( 0.25 * ( l13 + l23 + l14 + l24 ), knee, E );
	const float3 i11 = 0.25 * ( v33 + v43 + v34 + v44 );
	const float wi11 = BloomKneeWeightL( 0.25 * ( l33 + l43 + l34 + l44 ), knee, E );
	const float3 xm2 = 0.25 * ( v02 + v12 + v03 + v13 );
	const float wxm2 = BloomKneeWeightL( 0.25 * ( l02 + l12 + l03 + l13 ), knee, E );
	const float3 xp2 = 0.25 * ( v42 + v52 + v43 + v53 );
	const float wxp2 = BloomKneeWeightL( 0.25 * ( l42 + l52 + l43 + l53 ), knee, E );
	const float3 ym2 = 0.25 * ( v20 + v30 + v21 + v31 );
	const float wym2 = BloomKneeWeightL( 0.25 * ( l20 + l30 + l21 + l31 ), knee, E );
	const float3 yp2 = 0.25 * ( v24 + v34 + v25 + v35 );
	const float wyp2 = BloomKneeWeightL( 0.25 * ( l24 + l34 + l25 + l35 ), knee, E );
	const float3 xm2ym2 = 0.25 * ( v00 + v10 + v01 + v11 );
	const float wxm2ym2 = BloomKneeWeightL( 0.25 * ( l00 + l10 + l01 + l11 ), knee, E );
	const float3 xp2ym2 = 0.25 * ( v40 + v50 + v41 + v51 );
	const float wxp2ym2 = BloomKneeWeightL( 0.25 * ( l40 + l50 + l41 + l51 ), knee, E );
	const float3 xm2yp2 = 0.25 * ( v04 + v14 + v05 + v15 );
	const float wxm2yp2 = BloomKneeWeightL( 0.25 * ( l04 + l14 + l05 + l15 ), knee, E );
	const float3 xp2yp2 = 0.25 * ( v44 + v54 + v45 + v55 );
	const float wxp2yp2 = BloomKneeWeightL( 0.25 * ( l44 + l54 + l45 + l55 ), knee, E );

	// the five boxes
	const float3 inner = BloomBox( i00, wi00, i10, wi10, i01, wi01, i11, wi11 );
	const float3 boxA = BloomBox( xm2ym2, wxm2ym2, ym2, wym2, xm2, wxm2, ctr, wctr );
	const float3 boxB = BloomBox( ym2, wym2, xp2ym2, wxp2ym2, ctr, wctr, xp2, wxp2 );
	const float3 boxC = BloomBox( xm2, wxm2, ctr, wctr, xm2yp2, wxm2yp2, yp2, wyp2 );
	const float3 boxD = BloomBox( ctr, wctr, xp2, wxp2, yp2, wyp2, xp2yp2, wxp2yp2 );
	o_rgba.rgb = 0.5 * inner + 0.125 * ( boxA + boxB + boxC + boxD );
	// The wide levels' source ( level 1 is reduced from it, not from level 0 ): the knee-weighted mean of the texel's OWN
	// four pixels' light ( the centre block of the footprint ), each times its own nearness. Every frame pixel is in
	// exactly one texel's four ( on an odd last row or column the four are two distinct pixels, the centre tap's
	// clamped ones ), so the wide levels hold each pixel's light times that pixel's nearness wherever a lamp
	// stands; this box is no filter by itself and is followed by level 1's thirteen taps. With every lit pixel near
	// and none the view weapon's ( and in FIRST 1, where the nearness is 1 ) the two permutations write the same bits
	float3 s22 = v22;
	float3 s32 = v32;
	float3 s23 = v23;
	float3 s33 = v33;
#if FIRST == 2 || FIRST == 4
	// each of the four pixels' light times its own nearness ( its depth was read above ). A pixel without light is 0
	// times a finite nearness, 0
	s22 = v22 * BloomNearness( z22 );
	s32 = v32 * BloomNearness( z32 );
	s23 = v23 * BloomNearness( z23 );
	s33 = v33 * BloomNearness( z33 );
#endif
#if FIRST >= 3 && FIRST <= 4
	// WP-J27: the four pixels' boost, after the nearness ( a far lamp's tail stays short ), where the gate wrote one
	// ( tailDist.w 1 )
	[branch]
	if( g_Bloom.tailDist.w > 0.0 )
	{
		s22 = BloomBoostValue( s22, b22 );
		s32 = BloomBoostValue( s32, b32 );
		s23 = BloomBoostValue( s23, b23 );
		s33 = BloomBoostValue( s33, b33 );
	}
#endif
	o_wide.rgb = BloomBox( s22, BloomKneeWeightL( l22, knee, E ), s32, BloomKneeWeightL( l32, knee, E ), s23, BloomKneeWeightL( l23, knee, E ), s33, BloomKneeWeightL( l33, knee, E ) );
	o_wide.a = 1.0;
#else
	// The plain filter: the same thirteen taps with the boxes' means folded into their weights: the centre and
	// the four diagonals 0.125 each, the four axis taps 0.0625 each ( two boxes ), the four corners 0.03125
	// each. The weights sum to 1
	const float3 ctr = BloomFetch( t_Source, s_Linear, c, origin, size, invSize );
	const float3 i00 = BloomFetch( t_Source, s_Linear, c + float2( -1.0, -1.0 ), origin, size, invSize );
	const float3 i10 = BloomFetch( t_Source, s_Linear, c + float2( 1.0, -1.0 ), origin, size, invSize );
	const float3 i01 = BloomFetch( t_Source, s_Linear, c + float2( -1.0, 1.0 ), origin, size, invSize );
	const float3 i11 = BloomFetch( t_Source, s_Linear, c + float2( 1.0, 1.0 ), origin, size, invSize );
	const float3 xm2 = BloomFetch( t_Source, s_Linear, c + float2( -2.0, 0.0 ), origin, size, invSize );
	const float3 xp2 = BloomFetch( t_Source, s_Linear, c + float2( 2.0, 0.0 ), origin, size, invSize );
	const float3 ym2 = BloomFetch( t_Source, s_Linear, c + float2( 0.0, -2.0 ), origin, size, invSize );
	const float3 yp2 = BloomFetch( t_Source, s_Linear, c + float2( 0.0, 2.0 ), origin, size, invSize );
	const float3 xm2ym2 = BloomFetch( t_Source, s_Linear, c + float2( -2.0, -2.0 ), origin, size, invSize );
	const float3 xp2ym2 = BloomFetch( t_Source, s_Linear, c + float2( 2.0, -2.0 ), origin, size, invSize );
	const float3 xm2yp2 = BloomFetch( t_Source, s_Linear, c + float2( -2.0, 2.0 ), origin, size, invSize );
	const float3 xp2yp2 = BloomFetch( t_Source, s_Linear, c + float2( 2.0, 2.0 ), origin, size, invSize );
	o_rgba.rgb = 0.125 * ( ctr + i00 + i10 + i01 + i11 )
	           + 0.0625 * ( xm2 + xp2 + ym2 + yp2 )
	           + 0.03125 * ( xm2ym2 + xp2ym2 + xm2yp2 + xp2yp2 );
#if FIRST == 5
	// WP-J21, the fog's glow ( plan section 07, "The fog's glow", 3 ): light the fog scatters toward the eye glows, the part
	// that never glows ( its ambient, its own term, a fog light's colour, lights at emit_glow 0 ) taken out. This level-1
	// texel covers the view's pixels 4p to 4p + 3; the fog is read at the farthest depth of the sixteen ( the Hi-Z image's
	// mip 2 ), which keeps a silhouette in fog steady, put through today's threshold at the exposure, held to the mean of
	// the resolved frame there ( four bilinear taps ) and times r_bloomFogGlow. tailDepth: the view's origin in the frame
	// and 1 / the frame's size; tailDist.x the factor
	{
		const float2 viewOrigin = g_Bloom.tailDepth.xy;
		const float2 framePixel = viewOrigin + 4.0 * pos.xy;
		// the binding is mip 2 alone; level 1 has ceil( ceil( H / 2 ) / 2 ) rows, mip 2 floor( H / 4 ): the last row or
		// column is held to mip 2's ( review R1-5: 1023 lines read row 255 of 255 )
		uint hizW, hizH;
		t_HiZ.GetDimensions( hizW, hizH );
		const int2 hizTexel = min( ( int2( viewOrigin ) >> 2 ) + int2( pos.xy ), int2( hizW, hizH ) - 1 );
		const float deviceDepth = t_HiZ.Load( int3( hizTexel, 0 ) );
		const float viewDepth = FroxelFogViewDepth( deviceDepth );
		const float4 fog = FroxelFogSamplePixel( framePixel, viewDepth );
		const float noGlow = BloomFogNoGlow( FroxelFogScreenUV( framePixel ), viewDepth );
		const float lumS = dot( fog.rgb, float3( 0.2126, 0.7152, 0.0722 ) );
		float adapted = asfloat( t_Exposure[0] );
		if( !( adapted > 0.0 ) )
		{
			adapted = g_Bloom.exposure.y;
		}
		const float E = min( g_Bloom.exposure.x / max( adapted, 0.0001 ), 1.0e9 );
		float3 glow = BloomScrub3( fog.rgb * max( 0.0, 1.0 - noGlow / max( lumS, 1e-20 ) ) );
		glow = BloomGlowPixel( glow, E );
		const float2 inv = g_Bloom.tailDepth.zw;
		const float3 frameMean = 0.25 * ( t_Frame.SampleLevel( s_Linear, ( framePixel + float2( -1.0, -1.0 ) ) * inv, 0 ).rgb
										  + t_Frame.SampleLevel( s_Linear, ( framePixel + float2( 1.0, -1.0 ) ) * inv, 0 ).rgb
										  + t_Frame.SampleLevel( s_Linear, ( framePixel + float2( -1.0, 1.0 ) ) * inv, 0 ).rgb
										  + t_Frame.SampleLevel( s_Linear, ( framePixel + float2( 1.0, 1.0 ) ) * inv, 0 ).rgb );
		o_rgba.rgb += min( glow, BloomScrub3( frameMean ) ) * g_Bloom.tailDist.x;
	}
#endif
#endif
	o_rgba.a = 1.0;
}
