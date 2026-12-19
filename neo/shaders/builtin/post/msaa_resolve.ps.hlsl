// msaa_resolve.ps.hlsl - WP-J17, MSAA's colour resolve: the main view's multisampled HDR colour into _currentRenderHDR, before
// the post process, motion vectors, TAA, the bloom and the tonemap, all of which then read it as a picture of one sample a
// pixel ( plans/renderer-upgrade/picture-2026-11-25/sections/06-antialiasing.md, "MSAA", the design's step 6 ).
//
// A plain mean of HDR samples averages radiance: one sample of a lamp beside three of a dark wall resolves near the lamp's
// quarter, which the tonemap maps close to white, and the bright edge keeps its stair step. The timing prototype weighted each
// sample by 1 / ( 1 + E max( r, g, b ) ), which leans so far toward the dark samples that the step stays too. This resolve
// matches the engine's own tone curve instead: each sample goes through the tonemap's response before its saturate
// ( tonemapping.ps.hlsl: the luminance's Reinhard with the white point at exposure k, then ACESFilm per channel ), the pixel is
// the mean of those display values, and that mean goes back through the inverse of the curve to linear HDR. The tonemap of
// the result is then the mean of the samples' tonemaps: the edge pixel shows what the screen would show for the covered
// fractions. The gamma, WP-J3's response, a colour strip, the bloom mixed in before the curve and TAA in between are not
// part of the match. A pixel whose samples show alike ( a surface's inside ) takes the plain mean, so a lamp's radiance, and
// with it its bloom, is kept exactly there; at an edge the result is below the mean, so a bright edge glows a little less.
//
// Phase B: the matched mean is also held between the samples' least and largest per channel ( near the curve's top its
// inverse is steep ), and a pixel whose samples are all equal skips it. With RESOLVE_GLOW, a pixel where any sample is in
// the bloom's glow mask takes the plain mean: the bloom ( bloom_gate.cs.hlsl ) reads the frame's luminance there, and a lamp
// that covers one sample of four keeps its quarter of the light, so a thin or far light keeps its glow and does not strobe
// as its coverage changes ( the reviews' sub-pixel lamp finding ); the edge of a lamp is then the plain mean's.
//
// The alpha is the samples' mean ( the weapon's mask for the motion vectors is drawn after this resolve, single-sampled,
// as without MSAA ). With RESOLVE_GLOW the glow mask, WP-J21's, comes out of its sample with the largest finite red, both
// channels whole, as supersampling's shrink keeps it: WP-J27's style slot ( green over red ) is not mixed between two
// lights. SAMPLE_COUNT 2, 4, 8.

#include "vulkan.hlsli"

// *INDENT-OFF*
struct MsaaResolveConstants
{
	float	toneExposure;			// k: the tonemap's exposure over its adapted luminance
	float	whitePointInvSquared;	// the tonemap's white point term
	float	maxRadiance;			// a channel above this counts as this; an infinity as this, a NaN or a negative as 0
	float	weightMode;				// 2: matched to the tone curve; 1: 1 / ( 1 + E max ), the prototype's; 0: the plain mean
	float	weightExposure;			// E of mode 1: the tonemap's exposure scale
	float	pad0;
	float	pad1;
	float	pad2;
	int4	glowRect;				// Wave 5B (M7): inclusive [x1, y1, x2, y2] of emitting stages in top-down pixels
};
VK_PUSH_CONSTANT ConstantBuffer<MsaaResolveConstants> g_Resolve : register( b0 );

#ifndef SAMPLE_COUNT
	#define SAMPLE_COUNT 4
#endif

Texture2DMS<float4> t_Color : register( t0 );
#if RESOLVE_GLOW
	Texture2DMS<float4> t_Glow : register( t1 );
#endif

struct PS_OUT
{
	float4 color : SV_Target0;
#if RESOLVE_GLOW
	float4 glow : SV_Target1;
#endif
};
// *INDENT-ON*

float ResolveScrubChannel( float v )
{
	// finite and not negative ( a NaN fails the compare ); +infinity counts as the top
	return ( ( asuint( v ) & 0x7FFFFFFFu ) <= 0x7F800000u ) ? clamp( v, 0.0, g_Resolve.maxRadiance ) : 0.0;
}

float3 ResolveScrub( float3 c )
{
	return float3( ResolveScrubChannel( c.r ), ResolveScrubChannel( c.g ), ResolveScrubChannel( c.b ) );
}

float ResolveLuminance( float3 c )
{
	return dot( c, float3( 0.2126, 0.7152, 0.0722 ) );
}

// ACESFilm without its saturate: still increasing past 1, toward 2.51 / 2.43, so the mean of bright samples stays invertible
float3 ResolveCurve( float3 x )
{
	return ( x * ( 2.51 * x + 0.03 ) ) / ( x * ( 2.43 * x + 0.59 ) + 0.14 );
}

// its inverse on [ 0, 2.51 / 2.43 ): the root of ( 2.51 - 2.43 y ) x^2 + ( 0.03 - 0.59 y ) x - 0.14 y = 0, in the form that
// does not cancel for either sign of the middle term
float ResolveCurveInverse( float y )
{
	y = clamp( y, 0.0, 1.0329194 );		// x about 1e5 at the top
	const float a = 2.51 - 2.43 * y;
	const float b = 0.03 - 0.59 * y;
	const float root = sqrt( b * b + 0.56 * a * y );
	return ( b >= 0.0 ) ? ( 0.28 * y ) / max( b + root, 1e-20 ) : ( root - b ) / ( 2.0 * a );
}

// the tonemap's display value of a sample, before the saturate
float3 ResolveToDisplay( float3 c )
{
	const float luminance = ResolveLuminance( c );
	if( luminance <= 0.0 )
	{
		return float3( 0.0, 0.0, 0.0 );
	}
	const float s = g_Resolve.toneExposure * luminance;
	const float mapped = ( s * ( 1.0 + s * g_Resolve.whitePointInvSquared ) ) / ( 1.0 + s );
	return ResolveCurve( c * ( mapped / luminance ) );
}

// linear HDR whose display value is d: the curve undone per channel gives the colour after the luminance's Reinhard, q; its
// luminance is the mapped luminance, which the Reinhard undone gives the scene's luminance of, and q scaled to that is the colour
float3 ResolveFromDisplay( float3 d )
{
	const float3 q = float3( ResolveCurveInverse( d.r ), ResolveCurveInverse( d.g ), ResolveCurveInverse( d.b ) );
	const float mapped = ResolveLuminance( q );
	if( !( mapped > 0.0 ) )
	{
		return float3( 0.0, 0.0, 0.0 );
	}
	const float w = g_Resolve.whitePointInvSquared;
	float s;
	if( w > 0.0 )
	{
		// w s^2 + ( 1 - m ) s - m = 0
		const float root = sqrt( ( 1.0 - mapped ) * ( 1.0 - mapped ) + 4.0 * w * mapped );
		s = ( mapped <= 1.0 ) ? ( 2.0 * mapped ) / ( ( 1.0 - mapped ) + root ) : ( ( mapped - 1.0 ) + root ) / ( 2.0 * w );
	}
	else
	{
		const float m = min( mapped, 0.999999 );
		s = m / ( 1.0 - m );
	}
	const float luminance = s / g_Resolve.toneExposure;
	return min( q * ( luminance / mapped ), g_Resolve.maxRadiance );
}

void main( in float4 position : SV_Position, out PS_OUT result )
{
	const int2 pixel = int2( position.xy );

	float4 raw[SAMPLE_COUNT];
	float alpha = 0.0;
	bool rawAlike = true;

	[unroll]
	for( int s = 0; s < SAMPLE_COUNT; s++ )
	{
		raw[s] = t_Color.Load( pixel, s );
		alpha += raw[s].a;
		if( s > 0 )
		{
			rawAlike = rawAlike && all( asuint( raw[s].rgb ) == asuint( raw[0].rgb ) );
		}
	}
	alpha *= ( 1.0 / SAMPLE_COUNT );

#if RESOLVE_GLOW
	// F4: track the sample with the largest finite red and scale .rg by sub-pixel glow coverage (preserving g/r style ratio)
	float4 glow = float4( 0.0, 0.0, 0.0, 0.0 );
	float glowRed = 0.0;
	int glowCount = 0;
	const bool inGlowRect = all( pixel >= g_Resolve.glowRect.xy ) && all( pixel <= g_Resolve.glowRect.zw );
	[branch]
	if( inGlowRect )
	{
		[unroll]
		for( int s = 0; s < SAMPLE_COUNT; s++ )
		{
			const float4 g = t_Glow.Load( pixel, s );
			const bool finite = ( asuint( g.r ) & 0x7FFFFFFFu ) < 0x7F800000u;
			if( finite && g.r > 0.0 )
			{
				glowCount++;
				if( g.r > glowRed )
				{
					glowRed = g.r;
					glow = g;
				}
			}
		}
		if( glowCount > 0 )
		{
			glow.rg *= ( float( glowCount ) / float( SAMPLE_COUNT ) );
		}
	}
	const bool glowing = glowCount > 0;
#else
	const bool glowing = false;
#endif

	float3 resolved;
	[branch]
	if( rawAlike )
	{
		resolved = ResolveScrub( raw[0].rgb );
	}
	else
	{
		float3 colors[SAMPLE_COUNT];
		float3 mean = float3( 0.0, 0.0, 0.0 );
		float3 least = float3( 1e30, 1e30, 1e30 );
		float3 largest = float3( 0.0, 0.0, 0.0 );
		bool alike = true;

		[unroll]
		for( int s = 0; s < SAMPLE_COUNT; s++ )
		{
			colors[s] = ResolveScrub( raw[s].rgb );
			mean += colors[s];
			least = min( least, colors[s] );
			largest = max( largest, colors[s] );
			if( s > 0 )
			{
				alike = alike && all( colors[s] == colors[0] );
			}
		}
		mean *= ( 1.0 / SAMPLE_COUNT );

		resolved = alike ? colors[0] : mean;
		if( g_Resolve.weightMode > 1.5 && !alike && !glowing )
		{
			// matched to the tone curve; edge pixels with <= 2 unique sample values invoke ResolveToDisplay twice
			float3 secondColor = colors[0];
			int count0 = 1;
			int count1 = 0;
			bool twoColors = true;
			[unroll]
			for( int s = 1; s < SAMPLE_COUNT; s++ )
			{
				if( all( colors[s] == colors[0] ) )
				{
					count0++;
				}
				else if( count1 == 0 || all( colors[s] == secondColor ) )
				{
					secondColor = colors[s];
					count1++;
				}
				else
				{
					twoColors = false;
				}
			}
			float3 displayMean;
			float spread = 0.0;
			[branch]
			if( twoColors )
			{
				const float3 d0 = ResolveToDisplay( colors[0] );
				const float3 d1 = ResolveToDisplay( secondColor );
				displayMean = ( d0 * ( float )count0 + d1 * ( float )count1 ) * ( 1.0 / SAMPLE_COUNT );
				const float3 d = abs( d1 - d0 );
				spread = max( d.r, max( d.g, d.b ) );
			}
			else
			{
				float3 display[SAMPLE_COUNT];
				displayMean = float3( 0.0, 0.0, 0.0 );
				[unroll]
				for( int s = 0; s < SAMPLE_COUNT; s++ )
				{
					display[s] = ResolveToDisplay( colors[s] );
					displayMean += display[s];
				}
				displayMean *= ( 1.0 / SAMPLE_COUNT );
				[unroll]
				for( int s = 1; s < SAMPLE_COUNT; s++ )
				{
					const float3 d = abs( display[s] - display[0] );
					spread = max( spread, max( d.r, max( d.g, d.b ) ) );
				}
			}
			if( spread > ( 1.0 / 1024.0 ) )
			{
				resolved = clamp( ResolveFromDisplay( displayMean ), least, largest );
			}
		}
		else if( g_Resolve.weightMode > 0.5 && g_Resolve.weightMode < 1.5 && !alike )
		{
			// the timing prototype's weight, for comparison
			float3 sum = float3( 0.0, 0.0, 0.0 );
			float weights = 0.0;
			[unroll]
			for( int s = 0; s < SAMPLE_COUNT; s++ )
			{
				const float w = 1.0 / ( 1.0 + g_Resolve.weightExposure * max( colors[s].r, max( colors[s].g, colors[s].b ) ) );
				sum += colors[s] * w;
				weights += w;
			}
			resolved = sum / weights;
		}
	}

	result.color = float4( resolved, alpha );
#if RESOLVE_GLOW
	result.glow = glow;
#endif
}
