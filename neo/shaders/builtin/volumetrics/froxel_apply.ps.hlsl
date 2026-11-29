// froxel_apply.ps.hlsl - pixel stage of the froxel fog apply ( track V, package V1 ): the fog between the camera and
// the opaque surface of each pixel of the fog view. It returns the in-scatter in rgb and the transmittance in a; the
// pass blends source * ONE + destination * SRC_ALPHA, which is picture = in-scatter + picture * transmittance.

// the fog set is this shader's only set: its three items, the scene depth and the sky mask
#define FROXEL_FOG_SET 0
#include "froxel_fog.inc.hlsl"

// ---- TRACK J ( WP-J17 ): APPLY_SAMPLES 1 is the per-sample form for a multisampled main view ( r_msaaFogSamples ): it runs once
// a sample ( SV_SampleIndex ) on the multisampled depth, so at a silhouette against fog each sample takes the fog to its own
// surface. A sample shows the sky where the pixel's centre does ( the single-sampled mask ) and the samples lie on one surface,
// or, at an edge, the sample is at the pixel's farthest depth: the sky stands behind whatever covers part of the pixel ----
#ifndef APPLY_SAMPLES
	#define APPLY_SAMPLES 0
#endif
// ---- END TRACK J ----

// *INDENT-OFF*
#if APPLY_SAMPLES
Texture2DMS<float> t_SceneDepth : register( t0 );	// TRACK J ( WP-J17 ): the multisampled depth
#else
Texture2D<float> t_SceneDepth : register( t0 );		// mip 0 of the Hi-Z pyramid; the depth image where the pyramid is off
#endif
Texture2D<float> t_SkyMask : register( t1 );		// 1 where the view shows a sky surface

struct PS_IN
{
	float4 posClip	: SV_Position;
	float2 uv		: TEXCOORD0;
};
// *INDENT-ON*

#if APPLY_SAMPLES		// TRACK J ( WP-J17 )
float4 main( PS_IN fragment, uint sampleIndex : SV_SampleIndex ) : SV_Target
{
	const int3 pixel = int3( int2( fragment.posClip.xy ), 0 );
	// the pixel's samples' depths: where they lie on one surface ( within 1 % ) every sample takes the nearest, so all write
	// the same value as the pass a pixel at a time does and the target keeps its compression; at an edge each its own
	uint width, height, samples;
	t_SceneDepth.GetDimensions( width, height, samples );
	const float own = FroxelFogViewDepth( t_SceneDepth.Load( pixel.xy, sampleIndex ) );
	float nearest = own;
	float farthest = own;
	for( uint s = 0; s < samples; s++ )
	{
		const float sampleDepth = FroxelFogViewDepth( t_SceneDepth.Load( pixel.xy, s ) );
		nearest = min( nearest, sampleDepth );
		farthest = max( farthest, sampleDepth );
	}
	// The sky, by one rule ( both reviews of phase B, 2 ): where the samples lie on one surface the pixel's sky mask alone
	// decides, as a pixel at a time; at an edge a sample is sky where the mask says sky and the sample is the pixel's farthest
	// within the same 1 %. The mask is the pixel centre's, so a sky sample in a pixel whose centre is not sky takes the
	// brush's depth ( a one-pixel rim; a multisampled mask would cure it, at the cost phase B removed )
	const bool oneSurface = ( farthest - nearest <= 0.01 * nearest );
	float viewDepth = oneSurface ? nearest : own;
	if( t_SkyMask.Load( pixel ).r > 0.5 && ( oneSurface || farthest - own <= 0.01 * own ) )
	{
		viewDepth = 1e30;
	}
	// the fog is looked up at the pixel's centre for every sample ( a froxel column is many pixels wide )
	const float2 lookupPosition = float2( pixel.xy ) + 0.5;
#else
float4 main( PS_IN fragment ) : SV_Target
{
	const int3 pixel = int3( int2( fragment.posClip.xy ), 0 );
	const float depth = t_SceneDepth.Load( pixel ).r;

	float viewDepth = FroxelFogViewDepth( depth );
	// a sky surface writes depth, but what it shows is infinitely far ( the pass's sky mask )
	if( t_SkyMask.Load( pixel ).r > 0.5 )
	{
		viewDepth = 1e30;
	}
	const float2 lookupPosition = fragment.posClip.xy;
#endif

	const float4 fog = FroxelFogSamplePixel( lookupPosition, viewDepth );

	// the debug views replace the picture: their alpha, the factor of the destination, is 0
	if( froxelFogParms.fogParms.y == 1.0 )
	{
		// the transmittance to the pixel as grey
		return float4( fog.a, fog.a, fog.a, 0.0 );
	}
	if( froxelFogParms.fogParms.y == 2.0 )
	{
		// The slices as bands, every eighth one red, over the volume's columns as a checkerboard. The bands show the
		// depth distribution. The checkerboard is of the volume's own texels, found the way the lookup finds them
		// ( the fog view's screen UV times volumeParms.xy, times the volume's size ): its squares are the cvar's
		// number of pixels wide from the view's first pixel on only if the volume and that scale are what the pass
		// says they are
		uint volumeWidth, volumeHeight, volumeDepth;
		t_FroxelVolume.GetDimensions( volumeWidth, volumeHeight, volumeDepth );
		const float slice = floor( FroxelFogSlice( viewDepth ) );
		const float2 column = floor( FroxelFogScreenUV( lookupPosition ) * froxelFogParms.volumeParms.xy * float2( volumeWidth, volumeHeight ) );	// TRACK J ( WP-J17 ): the pixel's centre also a sample at a time
		const float band = ( fmod( slice, 2.0 ) < 1.0 ) ? 0.5 : 0.2;
		const float checker = ( fmod( column.x + column.y, 2.0 ) < 1.0 ) ? 1.0 : 0.6;
		const float3 tint = ( fmod( slice, 8.0 ) < 1.0 ) ? float3( 1.0, 0.25, 0.25 ) : float3( 1.0, 1.0, 1.0 );
		return float4( tint * ( band * checker ), 0.0 );
	}
	return fog;
}
