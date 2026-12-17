// froxel_inject.cs.hlsl - the froxel inject ( track V ): what the air of each froxel scatters toward the camera and
// how much it takes out of a ray, sigma_s * L in rgb and sigma_t in a, both times the store scale.
//
// V4: the medium is the froxel's own: the media volume ( froxel_media.cs.hlsl ) where the view has media besides the
// global fog, else the global fog's constant, plus the fog lights the inject takes as media ( FroxelAddFogLight ).
// V2: the medium was the same everywhere ( the global fog ), and it is lit: by the view's ambient light and by
// the light records of the view ( renderer/LightLists.h, C1 ), each evaluated at the froxel's sample as the surface
// shaders evaluate it ( froxel_lights.inc.hlsl ). The sample is the froxel's centre ( its column's centre, half way
// through its slice in the slice coordinate ) moved by the frame's jitter ( V3: one offset for every froxel, and the
// history averages the frames ). V3: each light's shadow is looked up at the sample, one comparison against the shadow
// atlas ( FroxelShadowShare ), and beside what the air scatters and takes the inject writes the state of the history
// ( u_State: how much light the sample gained or lost since last frame, and whether the resolve clips the history here
// or does not read it ).
//
// A froxel's records are found one of three ways ( r_volumetricFogCull ), which give the same sum but for the cases
// named under 2, since a record adds exactly zero outside its light's volume and the records are walked in ascending
// order every time:
//   2  the light lists' tables: the tile bits of the tile under the sample and the three ranges of the sample's
//      Z-bin ( narrow, wide, fog-only ). A light's tile rectangle is its scissor and its bins are its depth range,
//      so a sample inside the light's volume and inside the view finds the light's bit. The tables are the view's,
//      and three things follow. A light's scissor is clipped by the portals its areas are seen through: outside
//      that rectangle ( behind a wall ) this way leaves a light out that the two others take. A column whose centre
//      lies past the view's right or bottom edge reads the view's last tile, where the others light the sample
//      itself. And the slices nearer than the view's near plane take way 1: a light's scissor and bins are those of
//      its volume cut at that plane, and do not hold in front of it
//   1  every record, behind one test of the record's sphere against the thread group's samples: the test's answer is
//      the same for every thread of a group, so the branch on it splits no wave
//   0  every record: the reference
// In all three the bits pass the take mask first: a bit per record that the pass sets where the fog can take the
// record's light at all ( R_FogCanTakeRecord, renderer/VolumetricFog.h ). A record without a bit is not read.
// V8 ( B1 ): the permutation FROXEL_CLEAR_AIR 1 ( r_volumetricFogBounds, where a view's only media are its fog lights, on V4's
// path ) returns before the lights in a froxel whose medium is nothing: what it would store is clear air whatever its lights
// give. Its test gathers the fog lights' medium once more, into a sum of its own ( FroxelGatherFogLights ); the kernel after
// the test, and the whole of the permutation 0, is the code before V8.
// Under the furnace radiance ( a test input of the pass ) the record count and the ambient lanes are zero, and what is
// written is the uniform medium alone.

#if defined( USE_WAVE_OPS ) && USE_WAVE_OPS && !defined( __hlsl_dx_compiler )
#undef USE_WAVE_OPS
#define USE_WAVE_OPS 0
#endif

#include "global_inc.hlsl"
#include "emitter.inc.hlsl"
#include "lightlists.inc.hlsl"
#include "builtin/volumetrics/froxel_grid.inc.hlsl"

// *INDENT-OFF*
VK_IMAGE_FORMAT( "rgba16f" ) RWTexture3D<float4> u_Injected : register( u0 );

StructuredBuffer<recordLight_t>	t_LightRecords		: register( t0 );
StructuredBuffer<shadowRow_t>	t_ShadowRows		: register( t1 );
StructuredBuffer<uint4>			t_LightBins			: register( t2 );	// per bin: narrow, wide, fog-only range ( lo | hi << 16 ), 0
StructuredBuffer<uint>			t_LightTileBits		: register( t3 );	// tile-major, words per tile each; bit i = record i
Texture2D						t_DefaultProjection	: register( t4 );
Texture2D						t_PointFalloff		: register( t5 );
Texture2D						t_ProjectedFalloff	: register( t6 );

SamplerState					s_LightBorder		: register( s0 );	// the light images, black beyond their edge
Texture2D						t_ShadowAtlas		: register( t7 );	// the shadow atlas ( V3 )
SamplerComparisonState			s_ShadowCompare		: register( s1 );	// compared, as the forward pass's s_Shadow
VK_IMAGE_FORMAT( "rgba16f" ) RWTexture3D<float4> u_State : register( u1 );		// V3: the light change and the history's use here
StructuredBuffer<recordLight_t>	t_PrevRecords		: register( t8 );	// V3: last frame's records, the pass's copy
StructuredBuffer<int>			t_Vanished			: register( t9 );	// V3: last frame's records whose lights have none now ( vanishedPrev, D82 )
StructuredBuffer<int>			t_Moved				: register( t10 );	// V3: last frame's records of the lights that moved
Texture2D<float4>				t_Columns			: register( t11 );	// V3: the farthest surface of each column ( froxel_columns.cs.hlsl )
StructuredBuffer<float4>		t_CasterBounds		: register( t12 );	// V3: by record, the boxes where a caster that changed shadows ( froxelView_t; RLF_FOG_CASTERMOVED )
Texture3D<float4>				t_Media				: register( t13 );	// V4: sigma_s ( rgb ) and sigma_t per froxel, times the store scale ( froxel_media.cs.hlsl )
StructuredBuffer<float4>		t_MediaMoved		: register( t14 );	// V4: by medium that moved, its last and its present bounds in this view's relative frame ( min, max, min, max )
Texture2D						t_ShadowCacheAtlas	: register( t15 );	// Wave 5A: direct static shadow cache atlas ( or fallback shadow atlas )
Texture2D<uint4>				t_SliceMask			: register( t16 );	// WP-R3: the 128-bit per-column slice mask ( froxel_slice_mask.cs.hlsl ); read only where froxel.r3Parms.x > 0.0
// ---- WP-R3 ( H2 ): future light-froxel compute sockets reserved across all inject permutations ( bound to 1x1 dummies ) ----
Texture2D						t_FogLightGrid0		: register( t25 );
Texture2D						t_FogLightGrid1		: register( t26 );
Texture2D						t_FogLightGrid2		: register( t27 );
Texture2D						t_FogLightGrid3		: register( t28 );
StructuredBuffer<float4>		t_LightFroxelRows	: register( t29 );
Texture3D<float>				t_LightFroxelAtlas	: register( t30 );
SamplerState					s_LightFroxelClamp	: register( s2 );
// ---- END WP-R3 ----
#if defined( USE_GLOW ) && USE_GLOW
// WP-J21, the fog's glow: the luminance of the part of what is stored in u_Injected that never glows ( the ambient, the
// medium's own term, the fog lights' emission, and the light of lights at emit_glow 0 ), in the same units and scale
VK_IMAGE_FORMAT( "r32f" ) RWTexture3D<float> u_NoGlow : register( u2 );
#endif
// ---- TRACK M ( WP-M1b ): the span forms ( froxel_inject_span.cs.hlsl defines FROXEL_MEDIA_SPAN 1; this file's own blob is unchanged ) ----
#if defined( FROXEL_MEDIA_SPAN ) && FROXEL_MEDIA_SPAN
Texture3D<float2>				t_MediaSpan			: register( t17 );	// where in each slice the placed volumes' layers lie ( froxel_media_layers.cs.hlsl )
Texture3D<float4>				t_MediaSpan2		: register( t18 );	// M1c: the second sample's span and its share, read where the first span is stored reversed
#endif
#if defined( FROXEL_MEDIA_SHADOW ) && FROXEL_MEDIA_SHADOW
// the look bite's self-shadow ( froxel_inject_shadow.cs.hlsl ): the view's placed volumes and their layers, as the layer kernel
// reads them, so that a light's addition to a sample is dimmed by the fog between the sample and the light
#include "builtin/media/media_volume.inc.hlsl"
StructuredBuffer<mediaGpuVolume_t>		t_ShadowVolumes		: register( t19 );
StructuredBuffer<mediaLayerStored_t>	t_ShadowLayers		: register( t20 );
StructuredBuffer<float4>				t_ShadowLayerLook	: register( t21 );
StructuredBuffer<mediaGpuElement_t>		t_ShadowElements	: register( t22 );
#if FROXEL_MEDIA_BILLOWS
// lane L B2 ( the billows rebuilt, the owner's ruling 37 ): the map of the map-wide mist's top ( froxel_billow_map.cs.hlsl: n - 0.5 and the
// gradient over the base frequency, at texel centres ) and its placement this frame ( renderer/Passes/FroxelMediaLayers.cpp, Fog/MediaBillowParms ): [ 0 ] xy the
// map's corner in the blanket's frame, z texels a unit, w its size in texels; [ 1 ] x the blanket's layer index + 1 ( 0: no billows ), y the
// relief share, z the finest cell in units, w the reach's fade band in units; [ 2 ] xy the eye's plan position in the blanket's frame, z the
// reach in units ( the B2 fix: a radius the map covers through its whole remake cycle )
Texture2D<float4>						t_ShadowBillowMap	: register( t23 );
StructuredBuffer<float4>				t_ShadowBillowParms	: register( t24 );

// the billows' plane for a piece pa -> pb of a lamp's shadow segment through the blanket's layer ( its frame ): x n at pa, y n's change to
// pb, z the plane's weight ( 0: the flat top ). The plane is the map's at X, where the piece meets the mean top ( MediaBillowCross; per piece,
// so that a piece beyond a winner's hole takes its own: Neon's design read ), read by one bilinear fetch ( s0, the light images' sampler,
// linear; its border reads as the mean top, and the reach keeps the fetch a texel inside ); the map holds n - 0.5 and the gradient over
// the base frequency. The weight is MediaBillowFade's, faded to 0 by X's plan distance from the eye over the reach's outer band ( the flat
// top beyond it ): a function of X and the eye alone, so that a remake of the map changes no weight ( the B2 review's remake pop: the first
// fade was measured from the map's border, which a remake moves ); the map's inset stays as a safety clamp the reach never meets. 0 without
// a fetch where the piece lies wholly under the top's reach or over the ceiling's ( MediaBillowOutside: the same depth either way )
float3 FroxelBillowLine( mediaLayerCore_t L, float3 pa, float3 pb )
{
	if( MediaBillowOutside( L, pa, pb, L.look1.z, L.look0.w ) )
	{
		return float3( 0.5, 0.0, 0.0 );
	}
	const float4 map = t_ShadowBillowParms[ 0 ];
	const float4 fade = t_ShadowBillowParms[ 1 ];
	const float4 eye = t_ShadowBillowParms[ 2 ];
	const float3 seg = pb - pa;
	const float tStar = MediaBillowCross( L, pa, pb, L.look1.z );
	const float2 X = pa.xy + tStar * seg.xy;
	const float2 uv = ( X - map.xy ) * map.z;		// texels from the map's corner
	const float inset = min( min( uv.x, uv.y ), map.w - max( uv.x, uv.y ) );
	// the clamp: both bilinear taps inside the map from 0.5 texels in; 0.75 keeps a quarter texel to spare ( the fix review, Carbon 7 )
	const float reach = ( inset >= 0.75 ) ? saturate( ( eye.z - length( X - eye.xy ) ) / fade.w ) : 0.0;
	if( !( reach > 0.0 ) )
	{
		return float3( 0.5, 0.0, 0.0 );		// past the reach: the flat top, without the fade's work ( Carbon 7 )
	}
	const float w = reach * MediaBillowFade( L, seg, L.look1.z, fade.y, fade.z, L.look0.w );
	if( !( w > 0.0 ) )
	{
		return float3( 0.5, 0.0, 0.0 );
	}
	const float3 m = t_ShadowBillowMap.SampleLevel( s_LightBorder, uv / map.w, 0.0 ).xyz;
	const float dn = dot( m.yz * L.edge.z, seg.xy );
	return float3( m.x + 0.5 - dn * tStar, dn, w );
}
#endif

// the transmittance from p to a light at lightPos through the view's placed volumes ( boundsParms.w of them ): each layer's
// optical depth along the segment by the layer core ( closed form a step, at most ML_MAX_STEPS 4 steps ) on the layer's MEAN
// shape: its edge noise at its middle ( plus bias ), no density slots, no outline noise, no held detail, no footprint widening
// ( Neon's read: a field that does not change with the segment's length, so no bright ring behind a billow and nothing that
// follows the jitter ); the rim, the penumbra and the tail are kept. Times its element's sigma_t; 1 where no volume's padded
// sphere meets the segment.
// Lane L B2 ( the billows rebuilt; the owner's rulings 7, "Shade the billows: go on, shade the billows", and 37, "Shaded billows: rebuild
// them the right way, then show me" ): in the billows' own forms ( FROXEL_MEDIA_BILLOWS, froxel_inject_shadow_billows.cs.hlsl; the pass runs
// them only where the map holds ), the map-wide mist's layer takes, per piece, its optical depth with the noisy top's tangent plane where the
// segment crosses the mean top ( FroxelBillowLine ) blended with the flat top's by the plane's weight ( MediaBillowSlabDepth ): a billow's
// side facing the lamp has a shorter path to it, the far side a longer one, and never a worse model than the flat top ( the S1 review's
// finding 1, "exitF" ). Every other layer, and a placement's top, keeps its mean top. froxelId and firstPass are not read ( the first form
// read a plane per froxel at the first sample's start ); the other forms have none of this code
float FroxelMediaSelfShadow( float3 p, float3 lightPos, uint3 froxelId, bool firstPass )
{
	const uint count = uint( froxel.boundsParms.w );
#if FROXEL_MEDIA_BILLOWS
	// the blanket's layer index + 1 ( 0 none ), the same in every thread; the map is read where that layer comes ( registers )
	const uint billowLayer = uint( t_ShadowBillowParms[ 1 ].x );
#endif
	const float3 d = lightPos - p;
	const float len2 = max( dot( d, d ), 1e-6 );
	float tau = 0.0;
	for( uint v = 0; v < count; v++ )
	{
		const mediaGpuVolume_t vol = t_ShadowVolumes[ v ];
		const float3 c = vol.sphere.xyz - p;
		const float3 q = c - saturate( dot( c, d ) / len2 ) * d;
		const float r = vol.sphere.w;
		if( dot( q, q ) > r * r )
		{
			continue;
		}
		const float3 a = MediaVolumeFrame( vol, p );
		const float3 b = MediaVolumeFrame( vol, lightPos );
		// review L-8: the innermost rule, as the field kernel takes it: inside a winner's outline this volume holds no fog, so the
		// segment's pieces outside the winners' plan boxes alone dim the light ( a hole or a thinner placement in the blanket no
		// longer takes the blanket's shadow )
		float2 pieces[4];
		uint numPieces = 1;
		pieces[0] = float2( 0.0, 1.0 );
		uint2 winners = vol.winners;
		// review L-19: r_fieldFogCutHeight ( boxMax.w: 0 off, else 1 + the blanket's index ): as the field kernel
		const bool cutHeight = froxel.boxMax.w > 0.0 && v + 1u != uint( froxel.boxMax.w );
		[loop]
		while( any( winners != 0 ) && numPieces > 0 )
		{
			const uint ww = ( winners.x != 0 ) ? 0 : 1;
			const uint wb = firstbitlow( winners[ ww ] );
			winners[ ww ] &= ~( 1u << wb );
			const mediaGpuVolume_t u = t_ShadowVolumes[ ww * 32 + wb ];
			{
				// lane L S1 ( the 16-placement view over 1.2 ms after the closed form ): a winner whose outline the segment's plan never meets
				// cuts nothing; its outline lies inside its padded sphere's disc about its own up axis ( frame[2] ), so a segment whose
				// projection along that axis misses the disc is left before the two frame transforms and the clip ( the same pieces )
				const float3 zw = u.frame[2].xyz;
				const float3 a0 = p - u.sphere.xyz;
				const float3 pa = a0 - dot( a0, zw ) * zw;
				const float3 pd = d - dot( d, zw ) * zw;
				const float pdd = dot( pd, pd );
				const float3 q = pa + ( ( pdd > 1e-12 ) ? saturate( -dot( pa, pd ) / pdd ) : 0.0 ) * pd;
				if( dot( q, q ) > 1.0001 * u.sphere.w * u.sphere.w )		// a hair of margin against rounding at the disc's edge
				{
					continue;
				}
			}
			const uint wl = uint( u.info.x );
			const float2 ext = t_ShadowLayers[ wl ].shape.yz;
			const float cutTop = cutHeight ? u.cut.x : 1e30;		// review S2: the CPU's, over every layer
			const float3 cut = MediaLayerClipBox( MediaVolumeFrame( u, p ), MediaVolumeFrame( u, lightPos ), float3( -ext, -1e30 ), float3( ext, cutTop ) );
			if( cut.z <= 0.0 )
			{
				continue;
			}
			float2 kept[4];
			uint numKept = 0;
			[unroll]
			for( uint k = 0; k < 4; k++ )
			{
				if( k < numPieces )
				{
					const float2 left = float2( pieces[k].x, min( pieces[k].y, cut.x ) );
					const float2 right = float2( max( pieces[k].x, cut.y ), pieces[k].y );
					// review S2-B1: past four pieces the last one widens to the hull of the rest ( the pieces run in order along the ray ): the
					// excess keeps a winner's gap as fog ( darker ), never drops the fog nearest the segment's end ( lighter )
					if( left.y > left.x )
					{
						if( numKept < 4 )
						{
							kept[ numKept++ ] = left;
						}
						else
						{
							kept[3].y = max( kept[3].y, left.y );
						}
					}
					if( right.y > right.x )
					{
						if( numKept < 4 )
						{
							kept[ numKept++ ] = right;
						}
						else
						{
							kept[3].y = max( kept[3].y, right.y );
						}
					}
				}
			}
			numPieces = numKept;
			[unroll]
			for( uint k2 = 0; k2 < 4; k2++ )
			{
				pieces[k2] = kept[k2];
			}
		}
		const uint first = uint( vol.info.x );
		const uint last = first + uint( vol.info.y );
		for( uint l = first; l < last && numPieces > 0; l++ )
		{
			mediaLayerCore_t L = MediaLayerFromStored( t_ShadowLayers[ l ], t_ShadowLayerLook[ 2 * l ], t_ShadowLayerLook[ 2 * l + 1 ] );
			const float sigmaT = t_ShadowElements[ uint( L.info.x ) ].sigma.a;
			if( L.span.z <= 0.0 || sigmaT <= 0.0 )
			{
				continue;		// review L-8: a hole ( sigma_t 0 ) dims nothing: its march is skipped
			}
			L.noise3.x = MEDIA_NOISE_NONE;		// the mean shape ( MediaLayerEdgeNoise gives its middle, 0.5 )
			L.noise1.x = MEDIA_NOISE_NONE;
			L.noise2.x = MEDIA_NOISE_NONE;
			L.look1.x = 0.0;
			// lane L S1 ( review 2, Proposal 1 ( a ) ): a box at its mean shape with no penumbra and no rim ( the blanket, a plain box ) is a
			// plain slab: its closed form, not the step march ( the same integral )
			const bool slab = int( L.shape.x ) == MEDIA_SHAPE_BOX && L.look0.x <= 0.0 && L.look0.y <= 0.0 && L.edge2.y <= 0.0;
			[loop]
			for( uint k = 0; k < numPieces; k++ )
			{
				// a whole piece keeps the segment's own ends ( lerp at 1 may round off b: the picture with no winner stays as it was )
				const float3 pa = ( pieces[k].x > 0.0 ) ? lerp( a, b, pieces[k].x ) : a;
				const float3 pb = ( pieces[k].y < 1.0 ) ? lerp( a, b, pieces[k].y ) : b;
				if( slab )
				{
					// the edge noise along the piece as a line: the mean shape's 0.5. Lane L B2: in the billows' forms, for the map-wide mist's
					// layer, the map's plane along a -> b cut to the piece, weighted against the mean top ( read here, inside the closed form's
					// branch: registers )
					float2 edgeLine = float2( 0.5, 0.0 );
#if FROXEL_MEDIA_BILLOWS
					float billowWeight = 0.0;
					if( l + 1u == billowLayer )
					{
						const float3 billow = FroxelBillowLine( L, pa, pb );
						edgeLine = billow.xy;
						billowWeight = billow.z;
					}
					// one call site of the closed form in these forms: weight 0 is the flat top's alone ( Neon's review )
					tau += sigmaT * MediaBillowSlabDepth( L, pa, pb, L.span.w, L.look0.w, L.look1.z, edgeLine, billowWeight );
#else
					tau += sigmaT * MediaLayerSlabDepth( L, pa, pb, L.span.w, L.look0.w, L.look1.z, edgeLine );
#endif
				}
				else
				{
					float3 stepInfo;
					tau += sigmaT * MediaLayerOpticalDepth( L, pa, pb, ML_MAX_STEPS, 0.0, 0.0, 1.0, stepInfo );
				}
			}
		}
		if( tau >= 7.0 )
		{
			break;		// exp( -7 ) < 1e-3
		}
	}
	return exp( -tau );
}
#endif
// ---- TRACK M end ----
// *INDENT-ON*

#include "lightfroxel.inc.hlsl"
#include "builtin/volumetrics/froxel_lights.inc.hlsl"

// The ambient light that the air scatters toward the camera along a ray of direction d ( from the camera to the
// sample ). The lanes hold the view's blended SH of the radiance around it, in the basis of the engine's probes
// ( shEvaluateL2 of builtin/lighting/ambient_lighting_IBL.ps.hlsl: the same order and signs ), each band already
// multiplied by the phase function's weight and by the scale of the surfaces' ambient ( the pass does both ). The
// radiance from every direction, weighted by a phase function that peaks for light travelling toward the camera, is
// that weighted SH read in the direction d. An SH of two bands can dip below zero: cut there
float3 FroxelAmbient( float3 d )
{
	float3 a = froxel.ambient[0].rgb * 0.2820948;
	a += froxel.ambient[1].rgb * ( -0.4886025 * d.y );
	a += froxel.ambient[2].rgb * ( 0.4886025 * d.z );
	a += froxel.ambient[3].rgb * ( -0.4886025 * d.x );
	a += froxel.ambient[4].rgb * ( 1.0925484 * d.y * d.x );
	a += froxel.ambient[5].rgb * ( -1.0925484 * d.y * d.z );
	a += froxel.ambient[6].rgb * ( 0.3153916 * ( 3.0 * d.z * d.z - 1.0 ) );
	a += froxel.ambient[7].rgb * ( -1.0925484 * d.x * d.z );
	a += froxel.ambient[8].rgb * ( 0.5462742 * ( d.x * d.x - d.y * d.y ) );
	return max( a, 0.0 );
}

// WP-R5: 4-area Wave-LDS LightGrid volumetric GI ( matches ambient_lightgrid_IBL.ps.hlsl border-padded octahedral UV math )
int FroxelLgFindArea( float3 posRel )
{
	const int areaCount = min( int( froxel.lgParms.x + 0.5 ), 4 );
	int bestArea = -1;
	float bestVol = 1e38;
	for( int a = 0; a < areaCount; a++ )
	{
		if( all( posRel >= froxel.lgAabbMin[ a ].xyz ) && all( posRel <= froxel.lgAabbMax[ a ].xyz ) )
		{
			const float vol = froxel.lgAabbMax[ a ].w;
			if( bestArea < 0 || vol < bestVol )
			{
				bestVol = vol;
				bestArea = a;
			}
		}
	}
	return bestArea;
}

int3 FroxelLgGridCoord( int area, float3 posRel, out float3 frac )
{
	const float3 rel = posRel - froxel.lgOrigin[ area ].xyz;
	const float3 v = max( float3( 0.0, 0.0, 0.0 ), rel * froxel.lgInvSize[ area ].xyz );
	const int3 b = int3( froxel.lgBounds[ area ].xyz + 0.5 );
	int3 c = int3( floor( v ) );
	frac = v - float3( c );
	c = clamp( c, int3( 0, 0, 0 ), max( b - 1, int3( 0, 0, 0 ) ) );
	return c;
}

float3 FroxelLgSampleAtlas( int area, float2 uv )
{
	if( area == 0 )
	{
		return t_FogLightGrid0.SampleLevel( s_LightFroxelClamp, uv, 0 ).rgb;
	}
	if( area == 1 )
	{
		return t_FogLightGrid1.SampleLevel( s_LightFroxelClamp, uv, 0 ).rgb;
	}
	if( area == 2 )
	{
		return t_FogLightGrid2.SampleLevel( s_LightFroxelClamp, uv, 0 ).rgb;
	}
	return t_FogLightGrid3.SampleLevel( s_LightFroxelClamp, uv, 0 ).rgb;
}

float2 FroxelLgAtlasCoord( int3 c2, int3 b, float invXZ, float invY, float4 atlas, float2 oct01 )
{
	const float tileX = float( c2.x + c2.z * b.x );
	const float tileY = float( c2.y );
	const float2 atlasOffset = float2( tileX * invXZ, tileY * invY );
	const float2 probeTopLeft = ( float2( tileX, tileY ) * atlas.z + 0.5 * atlas.z ) * atlas.xy;
	return probeTopLeft + ( oct01 + atlasOffset ) * atlas.w;
}

void FroxelLgAccumColor( float3 colorP, float3 colorN, float factor, float minWallSum, bool needOpp, inout float3 irrP, inout float wP, inout float3 irrN, inout float wN )
{
	if( ( colorP.r + colorP.g + colorP.b ) >= minWallSum )
	{
		irrP += colorP * factor;
		wP += factor;
	}
	if( needOpp && ( colorN.r + colorN.g + colorN.b ) >= minWallSum )
	{
		irrN += colorN * factor;
		wN += factor;
	}
}

float3 FroxelVolumetricAmbient( float3 posRel, float3 viewDir )
{
	const float3 unitViewDir = normalize( viewDir );
	if( froxel.lgParms.x <= 0.5 )
	{
		return FroxelAmbient( unitViewDir );
	}
	const int area = FroxelLgFindArea( posRel );
	if( area < 0 )
	{
		return FroxelAmbient( unitViewDir );
	}
	float3 frac;
	const int3 cell = FroxelLgGridCoord( area, posRel, frac );
	const int3 b = int3( froxel.lgBounds[ area ].xyz + 0.5 );
	const int3 bMax = max( b - 1, int3( 0, 0, 0 ) );
	const float invXZ = froxel.lgOrigin[ area ].w;
	const float invY = froxel.lgInvSize[ area ].w;
	const float4 atlas = froxel.lgAtlas[ area ];
	const float minWallSum = froxel.lgParms.z;

	const float3 sampleDir = ( froxel.viewForward.w >= 0.0 ) ? unitViewDir : -unitViewDir;
	const float dirMix = saturate( 1.5 * abs( froxel.viewForward.w ) );
	const bool needOpp = dirMix < 0.999;

	const float2 octBaseP = ( octEncode( sampleDir ) + float2( 1.0, 1.0 ) ) * 0.5;
	const float2 oct01P = float2( octBaseP.x * invXZ, octBaseP.y * invY );
	const float2 octBaseN = needOpp ? ( ( octEncode( -sampleDir ) + float2( 1.0, 1.0 ) ) * 0.5 ) : float2( 0.0, 0.0 );
	const float2 oct01N = float2( octBaseN.x * invXZ, octBaseN.y * invY );

	// 4-corner Kuhn tetrahedral interpolation (exact C0 continuous barycentric lerp over 4 simplex vertices)
	int3 o1, o2;
	float w0, w1, w2, w3;
	if( frac.x >= frac.y )
	{
		if( frac.y >= frac.z )
		{
			o1 = int3( 1, 0, 0 ); o2 = int3( 1, 1, 0 );
			w0 = 1.0 - frac.x; w1 = frac.x - frac.y; w2 = frac.y - frac.z; w3 = frac.z;
		}
		else if( frac.x >= frac.z )
		{
			o1 = int3( 1, 0, 0 ); o2 = int3( 1, 0, 1 );
			w0 = 1.0 - frac.x; w1 = frac.x - frac.z; w2 = frac.z - frac.y; w3 = frac.y;
		}
		else
		{
			o1 = int3( 0, 0, 1 ); o2 = int3( 1, 0, 1 );
			w0 = 1.0 - frac.z; w1 = frac.z - frac.x; w2 = frac.x - frac.y; w3 = frac.y;
		}
	}
	else
	{
		if( frac.z >= frac.y )
		{
			o1 = int3( 0, 0, 1 ); o2 = int3( 0, 1, 1 );
			w0 = 1.0 - frac.z; w1 = frac.z - frac.y; w2 = frac.y - frac.x; w3 = frac.x;
		}
		else if( frac.z >= frac.x )
		{
			o1 = int3( 0, 1, 0 ); o2 = int3( 0, 1, 1 );
			w0 = 1.0 - frac.y; w1 = frac.y - frac.z; w2 = frac.z - frac.x; w3 = frac.x;
		}
		else
		{
			o1 = int3( 0, 1, 0 ); o2 = int3( 1, 1, 0 );
			w0 = 1.0 - frac.y; w1 = frac.y - frac.x; w2 = frac.x - frac.z; w3 = frac.z;
		}
	}

	const int3 offsets[4] = { int3( 0, 0, 0 ), o1, o2, int3( 1, 1, 1 ) };
	const float weights[4] = { w0, w1, w2, w3 };

	float3 irrP = float3( 0.0, 0.0, 0.0 );
	float wP = 0.0;
	float3 irrN = float3( 0.0, 0.0, 0.0 );
	float wN = 0.0;

	if( area == 0 )
	{
		[unroll]
		for( uint k = 0u; k < 4u; k++ )
		{
			const int3 c2 = min( cell + offsets[ k ], bMax );
			const float2 uvP = FroxelLgAtlasCoord( c2, b, invXZ, invY, atlas, oct01P );
			const float3 cP = t_FogLightGrid0.SampleLevel( s_LightFroxelClamp, uvP, 0 ).rgb;
			float3 cN = float3( 0.0, 0.0, 0.0 );
			if( needOpp )
			{
				const float2 uvN = FroxelLgAtlasCoord( c2, b, invXZ, invY, atlas, oct01N );
				cN = t_FogLightGrid0.SampleLevel( s_LightFroxelClamp, uvN, 0 ).rgb;
			}
			FroxelLgAccumColor( cP, cN, weights[ k ], minWallSum, needOpp, irrP, wP, irrN, wN );
		}
	}
	else
	{
		[loop]
		for( uint k = 0u; k < 4u; k++ )
		{
			const int3 c2 = min( cell + offsets[ k ], bMax );
			const float2 uvP = FroxelLgAtlasCoord( c2, b, invXZ, invY, atlas, oct01P );
			const float3 cP = FroxelLgSampleAtlas( area, uvP );
			float3 cN = float3( 0.0, 0.0, 0.0 );
			if( needOpp )
			{
				const float2 uvN = FroxelLgAtlasCoord( c2, b, invXZ, invY, atlas, oct01N );
				cN = FroxelLgSampleAtlas( area, uvN );
			}
			FroxelLgAccumColor( cP, cN, weights[ k ], minWallSum, needOpp, irrP, wP, irrN, wN );
		}
	}

	const bool hasP = wP > 1e-6;
	const bool hasN = needOpp && ( wN > 1e-6 );
	if( !hasP && !hasN )
	{
		return FroxelAmbient( unitViewDir );
	}
	if( hasP && wP < 0.9999 )
	{
		irrP *= ( 1.0 / wP );
	}
	if( hasN && wN < 0.9999 )
	{
		irrN *= ( 1.0 / wN );
	}
	if( !hasP )
	{
		irrP = irrN;
	}
	else if( !hasN )
	{
		irrN = irrP;
	}
	const float3 eIso = 0.5 * ( irrP + irrN );
	const float3 irradiance = needOpp ? lerp( eIso, irrP, dirMix ) : irrP;
	return max( irradiance * froxel.lgParms.y, float3( 0.0, 0.0, 0.0 ) );
}

// the bits of word w whose record indices lie in [ lo, hi ]: LL_WordMask of shaders/lightloop.inc.hlsl, the same text
uint FroxelWordMask( uint w, uint lo, uint hi )
{
	const int first = max( int( lo ) - int( w * 32 ), 0 );
	const int last = min( int( hi ) - int( w * 32 ), 31 );
	if( first > last )
	{
		return 0;
	}
	return ( 0xFFFFFFFFu >> uint( 31 - ( last - first ) ) ) << uint( first );
}

// r_volumetricFogCull 1: whether a record's sphere misses every sample of this thread group: its binning sphere, which
// holds the light's volume ( FroxelGroupMissesSphere, froxel_grid.inc.hlsl )
bool FroxelGroupMisses( uint r, uint2 groupId, float viewDepth )
{
	return FroxelGroupMissesSphere( t_LightRecords[ r ].originInvRadiusSq, groupId, viewDepth, froxel.jitter.xy );
}

#if FROXEL_CLEAR_AIR
// V8 ( B1 ): the fog lights' medium at a froxel's centre, gathered as main() gathers it ( the same records in the same order,
// the same group test, under the Z-bins V4g's walk through the centre's tile and bin ), for clear air's test alone: main()
// gathers it again where the test does not return, so that the lights' loop keeps the registers it had ( review CN1-1's cost
// of the reference ways stands: they walk the words once more )
void FroxelGatherFogLights( uint2 froxelId, uint2 groupId, float viewDepth, float3 centre, float centreDepth, inout FROXEL_FOG fog )
{
	const uint numRecords = uint( froxel.gridSize.w );
	if( numRecords <= 1 || froxel.mediaParms2.w <= 0.0 )
	{
		return;			// only the inject that takes fog lights has their bits
	}
	uint cullMode = uint( froxel.viewRight.w );
	if( cullMode == 2 && viewDepth < froxel.binParms.w )
	{
		cullMode = 1;
	}
	const uint wordsPerTile = uint( froxel.tileParms.w );
	bool clip = false;		// where the test returns, the history's clip changes nothing
	if( cullMode == 2 )
	{
		const uint2 centrePixel = uint2( ( float2( froxelId.xy ) + 0.5 ) * froxel.binParms.z );
		const uint2 centreTile = min( centrePixel / uint( froxel.tileParms.x ), uint2( froxel.tileParms.yz ) - 1 );
		const uint centreBase = ( centreTile.y * uint( froxel.tileParms.y ) + centreTile.x ) * wordsPerTile;
		const uint fogRange = t_LightBins[ uint( clamp( centreDepth * froxel.binParms.x, 0.0, froxel.binParms.y - 1.0 ) ) ].z;
		const uint fogLo = fogRange & 0xFFFFu;
		const uint fogHi = fogRange >> 16;
		if( fogLo <= fogHi )
		{
			for( uint w = fogLo / 32; w <= fogHi / 32; w++ )
			{
				uint bits = t_LightTileBits[ centreBase + w ] & FroxelWordMask( w, fogLo, fogHi ) & froxel.takeMask[ w >> 2 ][ w & 3 ];
				while( bits != 0 )
				{
					const uint r = w * 32 + firstbitlow( bits );
					bits &= bits - 1;
					if( ( t_LightRecords[ r ].flags & RLF_FOGLIGHT ) != 0 )
					{
						FroxelAddFogLight( r, centre, fog, clip );
					}
				}
			}
		}
	}
	else
	{
		for( uint w = 0; w < wordsPerTile; w++ )
		{
			uint bits = FroxelWordMask( w, 1, numRecords - 1 ) & froxel.takeMask[ w >> 2 ][ w & 3 ];
			while( bits != 0 )
			{
				const uint r = w * 32 + firstbitlow( bits );
				bits &= bits - 1;
				if( ( t_LightRecords[ r ].flags & RLF_FOGLIGHT ) != 0
						&& ( cullMode == 0 || !FroxelGroupMissesSphere( t_LightRecords[ r ].originInvRadiusSq, groupId, centreDepth, float2( 0.0, 0.0 ) ) ) )
				{
					FroxelAddFogLight( r, centre, fog, clip );
				}
			}
		}
	}
}
#endif

void FroxelApplyInjectRecord(
	uint r,
	uint cullMode,
	uint2 groupXY,
	float viewDepth,
	float3 centre,
	float centreDepth,
	FROXEL_SAMPLE s,
	float3 shadowStart,
	uint3 froxelId,
	bool firstPass,
	inout FROXEL_FOG fog,
	inout float3 light,
	inout float3 change,
	inout bool clip,
	inout float3 noGlowLight )
{
	if( r > 0u )
	{
		// V4: a fog light is a medium, not a light ( D81 ): only the inject that takes fog lights has its bit.
		// V4g: its medium is taken at the froxel's centre, and its group test is the centres' ( review F1-1 ); under the
		// Z-bins the loop below finds it through the centre's tile and bin ( review G-1 )
		if( ( t_LightRecords[ r ].flags & RLF_FOGLIGHT ) != 0 )
		{
			if( cullMode == 0 || ( cullMode == 1 && !FroxelGroupMissesSphere( t_LightRecords[ r ].originInvRadiusSq, groupXY, centreDepth, float2( 0.0, 0.0 ) ) ) )
			{
				FroxelAddFogLight( r, centre, fog, clip );
			}
			return;
		}
		if( cullMode == 1 && FroxelGroupMisses( r, groupXY, viewDepth ) )
		{
			return;
		}
	}
#if defined( USE_GLOW ) && USE_GLOW
	const uint noGlowFlags = RLF_FOG_NOGLOW | RLF_AMBIENT;
#endif
#if defined( FROXEL_MEDIA_SHADOW ) && FROXEL_MEDIA_SHADOW
	{
		// TRACK M, the look bite: the light's addition and its change dimmed by the fog toward the light ( T in 0..1 )
		const float3 lightBefore = light;
		const float3 changeBefore = change;
		FroxelAddRecord( r, s, light, change, clip );
		if( ( any( light != lightBefore ) || any( change != changeBefore ) ) && ( t_LightRecords[ r ].flags & ( RLF_AMBIENT | RLF_PARALLEL | RLF_SUN | RLF_LIGHTFROXEL ) ) == 0 )
		{
			const float T = FroxelMediaSelfShadow( shadowStart, t_LightRecords[ r ].originInvRadiusSq.xyz, froxelId, firstPass );
			if( T < 1.0 )
			{
				light = lightBefore + ( light - lightBefore ) * T;
				change = changeBefore + ( change - changeBefore ) * T;
			}
		}
#if defined( USE_GLOW ) && USE_GLOW
		if( ( t_LightRecords[ r ].flags & noGlowFlags ) != 0 )
		{
			noGlowLight += light - lightBefore;
		}
#endif
	}
#elif defined( USE_GLOW ) && USE_GLOW
	const float3 lightBefore = light;
	FroxelAddRecord( r, s, light, change, clip );
	if( ( t_LightRecords[ r ].flags & noGlowFlags ) != 0 )
	{
		noGlowLight += light - lightBefore;
	}
#else
	FroxelAddRecord( r, s, light, change, clip );
#endif
}

float3 FroxelPrevToEye( float3 pos, float3 fallbackToEye )
{
	if( froxel.jitter.w > 0.0 && froxel.prevViewOrigin.w > 0.0 )
	{
		const float3 dPrev = froxel.prevViewOrigin.xyz - pos;
		const float dPrevLen2 = dot( dPrev, dPrev );
		if( dPrevLen2 > 1e-8 )
		{
			return dPrev * rsqrt( dPrevLen2 );
		}
	}
	return fallbackToEye;
}

[numthreads( 8, 8, 1 )]
void main( uint3 froxelId : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex )
{
#if FROXEL_CLEAR_AIR
	// V8 ( B4 ): where the kernels follow the box ( boxMin.w ) the pass dispatches the box's thread groups alone, from its first
	// column and row rounded down to a multiple of 8 ( so the groups and their group tests are today's ) and its first slice
	if( froxel.boxMin.w > 0.0 )
	{
		const uint3 origin = uint3( uint( froxel.boxMin.x ) & ~7u, uint( froxel.boxMin.y ) & ~7u, uint( froxel.boxMin.z ) );
		froxelId += origin;
		groupId += uint3( origin.xy / 8, origin.z );
	}
#endif
	bool laneActive = !any( froxelId >= uint3( froxel.gridSize.xyz ) );
	// V3: a froxel no pixel's lookup reaches is not lit: it keeps the medium, and its state tells the resolve so
	if( laneActive && froxel.skipParms.x > 0.0 && float( froxelId.z ) > FroxelColumnReach( t_Columns, froxelId.xy ) )
	{
		// V4: on V4's path the medium is the froxel's own ( the furnace leaves no froxel out, so there is no furnace share )
		// ( review O2-5: on V4's path the resolve stores clear air for it and reads only its neighbours' in-scatter )
		u_Injected[ froxelId ] = ( froxel.mediaParms.z > 0.0 ) ? float4( 0.0, 0.0, 0.0, 0.0 ) : froxel.medium;
		u_State[ froxelId ] = float4( 0.0, 0.0, 0.0, 3.0 );
#if defined( USE_GLOW ) && USE_GLOW
		// WP-J21 ( review R1-4 ): the resolve stores clear air here, so nothing of it never glows either; a stale value
		// would enter the integral beyond the column's reach
		u_NoGlow[ froxelId ] = 0.0;
#endif
		laneActive = false;
	}
	// WP-R3: if the slice mask says this slice holds clear air ( no placed media and no active foglights ), write
	// clear air immediately while keeping the wave converged for WaveActive*
	if( laneActive && froxel.r3Parms.x > 0.0 && !FroxelSliceMaskAllows( t_SliceMask, froxelId ) )
	{
		u_Injected[ froxelId ] = ( froxel.mediaParms.z > 0.0 ) ? float4( 0.0, 0.0, 0.0, 0.0 ) : froxel.medium;
		u_State[ froxelId ] = float4( 0.0, 0.0, 0.0, 0.0 );
#if defined( USE_GLOW ) && USE_GLOW
		u_NoGlow[ froxelId ] = 0.0;
#endif
		laneActive = false;
	}

#if defined( USE_WAVE_OPS ) && USE_WAVE_OPS
	if( !WaveActiveAnyTrue( laneActive ) )
	{
		return;
	}
#else
	if( !laneActive )
	{
		return;
	}
#endif

	// Precompute slice faces & column centre once per thread group slice
	const float sliceNear = FroxelSliceFar( float( froxelId.z ) - 1.0 );
	const float sliceCentre = FroxelSliceFar( float( froxelId.z ) - 0.5 );
	const float sliceFar = FroxelSliceFar( float( froxelId.z ) );
	const float centreDepth = sliceCentre;
	const float2 centreLat = FroxelColumnLateral( float2( froxelId.xy ) + 0.5 );
	const float3 centreRay = froxel.viewForward.xyz + centreLat.x * froxel.viewRight.xyz - centreLat.y * froxel.viewUp.xyz;
	const float3 centre = froxel.viewOrigin.xyz + sliceCentre * centreRay;

	// the froxel's sample and its three edges
	// V3: the sample is moved by the frame's jitter, the same for every froxel ( the group test of way 1 moves with it )
	const float2 columnCoord = float2( froxelId.xy ) + 0.5 + froxel.jitter.xy;
	const float2 lateral = FroxelColumnLateral( columnCoord );
	const float3 ray = froxel.viewForward.xyz + lateral.x * froxel.viewRight.xyz - lateral.y * froxel.viewUp.xyz;
#if defined( FROXEL_MEDIA_SPAN ) && FROXEL_MEDIA_SPAN
	// ---- TRACK M ( WP-M1b ): where the slice holds only placed layers, the depth jitter is narrowed to the part of the slice they
	// occupy ( the span, along the column's centre ray from the slice's near face to its far face ), so that a thin mist is lit
	// where it lies; a whole span ( 0, 1 ), or the span forms off ( boundsParms.y ), keeps today's sample exactly ----
	float2 cachedSpan1 = float2( 0.0, 1.0 );
	float viewDepth = FroxelSliceFar( float( froxelId.z ) - 0.5 + froxel.jitter.z );
	if( laneActive && froxel.boundsParms.y > 0.0 )
	{
		cachedSpan1 = t_MediaSpan[ froxelId ];
		if( cachedSpan1.x > 0.0 || cachedSpan1.y < 1.0 )
		{
			viewDepth = lerp( sliceNear, sliceFar, lerp( cachedSpan1.x, cachedSpan1.y, saturate( 0.5 + froxel.jitter.z ) ) );
		}
	}
	// ---- TRACK M end ----
#else
	const float viewDepth = FroxelSliceFar( float( froxelId.z ) - 0.5 + froxel.jitter.z );
#endif
	FROXEL_SAMPLE s;
	s.position = froxel.viewOrigin.xyz + viewDepth * ray;
	s.toEye = -normalize( ray );
	s.prevToEye = FroxelPrevToEye( s.position, s.toEye );
	s.stepX = ( viewDepth * froxel.rayParms.x ) * froxel.viewRight.xyz;
	s.stepY = ( -viewDepth * froxel.rayParms.y ) * froxel.viewUp.xyz;
	s.stepZ = ( sliceFar - sliceNear ) * ray;
	s.viewDepth = viewDepth;

	float4 cachedMedia = float4( 0.0, 0.0, 0.0, 0.0 );
	bool hasCachedMedia = false;

#if FROXEL_CLEAR_AIR
	if( laneActive )
	{
		const bool skipClearMediaTest = ( froxel.r3Parms.x > 0.0 && froxel.mediaParms2.w <= 0.0 );
		if( !skipClearMediaTest )
		{
			FROXEL_FOG fogHere = ( FROXEL_FOG )0;
			FroxelGatherFogLights( froxelId.xy, groupId.xy, viewDepth, centre, centreDepth, fogHere );
			if( froxel.mediaParms.x > 0.0 )
			{
				cachedMedia = t_Media[ froxelId ];
				hasCachedMedia = true;
			}
			const float4 medium = ( froxel.mediaParms.x > 0.0 ) ? cachedMedia : float4( froxel.viewOrigin.www, froxel.medium.a );
			if( medium.a == 0.0 && fogHere.sigmaT == 0.0 && all( medium.rgb == 0.0 ) && fogHere.sigmaS == 0.0 && all( fogHere.emission == 0.0 )
					&& ( froxel.mediaParms.x > 0.0 || all( froxel.medium.rgb == 0.0 ) ) )
			{
				u_Injected[ froxelId ] = float4( 0.0, 0.0, 0.0, 0.0 );
				u_State[ froxelId ] = float4( 0.0, 0.0, 0.0, 0.0 );
#if defined( USE_GLOW ) && USE_GLOW
				u_NoGlow[ froxelId ] = 0.0;
#endif
				laneActive = false;
			}
		}
	}

#if defined( USE_WAVE_OPS ) && USE_WAVE_OPS
	if( !WaveActiveAnyTrue( laneActive ) )
	{
		return;
	}
#else
	if( !laneActive )
	{
		return;
	}
#endif
#endif

	// Evaluate volumetric ambient GI once at froxel centre (shared across M1c span passes & noGlowLight)
	const float3 ambientLight = laneActive ? FroxelVolumetricAmbient( centre, centreRay ) : float3( 0.0, 0.0, 0.0 );

#if defined( FROXEL_MEDIA_SPAN ) && FROXEL_MEDIA_SPAN
	// ---- TRACK M ( WP-M1c ): two media in one slice ( the unified design's 5.1 ) ----
	float2 span1 = laneActive ? cachedSpan1 : float2( 0.0, 1.0 );
	float4 span2 = float4( 0.0, 0.0, 0.0, 0.0 );
	const bool twoSamples = span1.x > span1.y;
	if( twoSamples )
	{
		span1 = span1.yx;
		if( laneActive )
		{
			span2 = t_MediaSpan2[ froxelId ];
		}
	}
	const bool narrowed = span1.x > 0.0 || span1.y < 1.0;
	uint passes = twoSamples ? 2u : 1u;
	bool fogWhole = false;
	float3 passLight0 = float3( 0.0, 0.0, 0.0 );
	float3 passChange0 = float3( 0.0, 0.0, 0.0 );
	bool passClip0 = false;
	FROXEL_FOG passFog0 = ( FROXEL_FOG )0;
	float3 passLight1 = float3( 0.0, 0.0, 0.0 );
	float3 passChange1 = float3( 0.0, 0.0, 0.0 );
	bool passClip1 = false;
#if defined( USE_GLOW ) && USE_GLOW
	float3 passNoGlow0 = float3( 0.0, 0.0, 0.0 );
	float3 passNoGlow1 = float3( 0.0, 0.0, 0.0 );
#endif
	[loop]
	for( uint passIndex = 0u; passIndex < 2u; passIndex++ )
	{
		const bool passActive = laneActive && ( passIndex < passes );
		if( passActive && ( twoSamples || passIndex == 1u ) )
		{
			// the pass's sample: in its medium's span, or today's whole-slice sample where the span is the whole slice
			const float2 passSpan = ( passIndex == 0u ) ? span1 : ( fogWhole ? float2( 0.0, 1.0 ) : span2.xy );
			viewDepth = ( passSpan.x <= 0.0 && passSpan.y >= 1.0 ) ? FroxelSliceFar( float( froxelId.z ) - 0.5 + froxel.jitter.z )
						: lerp( sliceNear, sliceFar, lerp( passSpan.x, passSpan.y, saturate( 0.5 + froxel.jitter.z ) ) );
			s.position = froxel.viewOrigin.xyz + viewDepth * ray;
			s.prevToEye = FroxelPrevToEye( s.position, s.toEye );
			s.stepX = ( viewDepth * froxel.rayParms.x ) * froxel.viewRight.xyz;
			s.stepY = ( -viewDepth * froxel.rayParms.y ) * froxel.viewUp.xyz;
			s.viewDepth = viewDepth;
		}
		float3 shadowStart = float3( 0.0, 0.0, 0.0 );
#if defined( FROXEL_MEDIA_SHADOW ) && FROXEL_MEDIA_SHADOW
		if( passActive )
		{
			shadowStart = centre;
			const float2 shadowSpan = ( passIndex == 0u ) ? span1 : ( fogWhole ? float2( 0.0, 1.0 ) : span2.xy );
			if( shadowSpan.x > 0.0 || shadowSpan.y < 1.0 )
			{
				shadowStart = froxel.viewOrigin.xyz + lerp( sliceNear, sliceFar, 0.5 * ( shadowSpan.x + shadowSpan.y ) ) * centreRay;
			}
		}
#endif
	// ---- TRACK M end ----
#else
	const bool passActive = laneActive;
	const uint passIndex = 0u;
	const float3 shadowStart = float3( 0.0, 0.0, 0.0 );
#endif

	// what falls through the sample to be scattered toward the camera: the ambient light, then the records
	float3 light = passActive ? ambientLight : float3( 0.0, 0.0, 0.0 );
#if defined( USE_GLOW ) && USE_GLOW
	float3 noGlowLight = passActive ? ambientLight : float3( 0.0, 0.0, 0.0 );
	const uint noGlowFlags = RLF_FOG_NOGLOW | RLF_AMBIENT;
#else
	float3 noGlowLight = float3( 0.0, 0.0, 0.0 );
#endif
	float3 change = float3( 0.0, 0.0, 0.0 );		// V3: the light change since last frame, in the same units
	bool clip = false;
	FROXEL_FOG fog = ( FROXEL_FOG )0;				// V4: the fog lights' medium ( FroxelAddFogLight )

	const uint numRecords = uint( froxel.gridSize.w );
	const bool wantSun = ( numRecords > 0u ) && ( ( froxel.takeMask[0].x & 1u ) != 0u );
	const bool haveExtras = ( numRecords > 1u );
	if( wantSun || haveExtras )
	{
		const uint baseCullMode = uint( froxel.viewRight.w );
		const uint wordsPerTile = uint( froxel.tileParms.w );
#if defined( USE_WAVE_OPS ) && USE_WAVE_OPS
		uint lo = 0xFFFFu;
		uint hi = 0u;
		uint wordFirst = 0xFFFFu;
		uint wordLast = 0u;
		uint tileBase = 0u;
		uint3 ranges = uint3( 0u, 0u, 0u );
		bool hasRange = false;
		uint laneCull = baseCullMode;
		if( haveExtras && passActive )
		{
			if( laneCull == 2u && viewDepth < froxel.binParms.w )
			{
				laneCull = 1u;
			}
			if( laneCull == 2u )
			{
				const uint2 pixel = uint2( columnCoord * froxel.binParms.z );
				const uint2 tile = min( pixel / uint( froxel.tileParms.x ), uint2( froxel.tileParms.yz ) - 1 );
				tileBase = ( tile.y * uint( froxel.tileParms.y ) + tile.x ) * wordsPerTile;
				ranges = t_LightBins[ uint( clamp( viewDepth * froxel.binParms.x, 0.0, froxel.binParms.y - 1.0 ) ) ].xyz;
				[unroll]
				for( uint c = 0u; c < 3u; c++ )
				{
					const uint classLo = ranges[ c ] & 0xFFFFu;
					const uint classHi = ranges[ c ] >> 16;
					if( classLo <= classHi )
					{
						lo = min( lo, classLo );
						hi = max( hi, classHi );
					}
				}
				hasRange = ( lo <= hi );
				if( hasRange )
				{
					wordFirst = lo / 32u;
					wordLast = hi / 32u;
				}
			}
			else
			{
				hasRange = true;
				wordFirst = 0u;
				wordLast = ( numRecords - 1u ) / 32u;
			}
		}
		const uint waveWordFirst = wantSun ? 0u : WaveReadLaneFirst( WaveActiveMin( wordFirst ) );
		const uint waveWordLast = WaveReadLaneFirst( WaveActiveMax( wordLast ) );
		if( waveWordFirst <= waveWordLast )
		{
			for( uint w = waveWordFirst; w <= waveWordLast; w++ )
			{
				uint mine = 0u;
				if( passActive )
				{
					if( haveExtras && hasRange && w >= wordFirst && w <= wordLast )
					{
						if( laneCull == 2u )
						{
							mine = t_LightTileBits[ tileBase + w ] & ( FroxelWordMask( w, ranges.x & 0xFFFFu, ranges.x >> 16 )
									| FroxelWordMask( w, ranges.y & 0xFFFFu, ranges.y >> 16 ) | FroxelWordMask( w, ranges.z & 0xFFFFu, ranges.z >> 16 ) );
						}
						else
						{
							mine = FroxelWordMask( w, 1u, numRecords - 1u );
						}
						mine &= froxel.takeMask[ w >> 2 ][ w & 3 ];
					}
					if( w == 0u && wantSun )
					{
						mine |= 1u;
					}
				}
				uint waveBits = WaveReadLaneFirst( WaveActiveBitOr( mine ) );
				while( waveBits != 0u )
				{
					const uint b = firstbitlow( waveBits );
					waveBits &= waveBits - 1u;
					if( ( mine & ( 1u << b ) ) != 0u )
					{
						FroxelApplyInjectRecord( w * 32u + b, laneCull, groupId.xy, viewDepth, centre, centreDepth, s, shadowStart, froxelId, passIndex == 0u, fog, light, change, clip, noGlowLight );
					}
				}
			}
		}
		if( baseCullMode == 2u && haveExtras && froxel.mediaParms2.w > 0.0 )
		{
			uint fogLo = 0xFFFFu;
			uint fogHi = 0u;
			uint centreBase = 0u;
			if( passActive && laneCull == 2u )
			{
				const uint2 centrePixel = uint2( ( float2( froxelId.xy ) + 0.5 ) * froxel.binParms.z );
				const uint2 centreTile = min( centrePixel / uint( froxel.tileParms.x ), uint2( froxel.tileParms.yz ) - 1 );
				centreBase = ( centreTile.y * uint( froxel.tileParms.y ) + centreTile.x ) * wordsPerTile;
				const uint fogRange = t_LightBins[ uint( clamp( centreDepth * froxel.binParms.x, 0.0, froxel.binParms.y - 1.0 ) ) ].z;
				fogLo = fogRange & 0xFFFFu;
				fogHi = fogRange >> 16;
				if( fogLo > fogHi )
				{
					fogLo = 0xFFFFu;
					fogHi = 0u;
				}
			}
			const uint waveFogLo = WaveReadLaneFirst( WaveActiveMin( fogLo ) );
			const uint waveFogHi = WaveReadLaneFirst( WaveActiveMax( fogHi ) );
			if( waveFogLo <= waveFogHi )
			{
				const uint wf0 = waveFogLo / 32u;
				const uint wf1 = waveFogHi / 32u;
				for( uint w = wf0; w <= wf1; w++ )
				{
					uint mine = 0u;
					if( passActive && laneCull == 2u && fogLo <= fogHi && w >= ( fogLo / 32u ) && w <= ( fogHi / 32u ) )
					{
						mine = t_LightTileBits[ centreBase + w ] & FroxelWordMask( w, fogLo, fogHi ) & froxel.takeMask[ w >> 2 ][ w & 3 ];
					}
					uint waveBits = WaveReadLaneFirst( WaveActiveBitOr( mine ) );
					while( waveBits != 0u )
					{
						const uint b = firstbitlow( waveBits );
						waveBits &= waveBits - 1u;
						if( ( mine & ( 1u << b ) ) != 0u )
						{
							const uint r = w * 32u + b;
							if( ( t_LightRecords[ r ].flags & RLF_FOGLIGHT ) != 0 )
							{
								FroxelAddFogLight( r, centre, fog, clip );
							}
						}
					}
				}
			}
		}
#else
		if( passActive )
		{
			uint cullMode = baseCullMode;
			if( cullMode == 2 && viewDepth < froxel.binParms.w )
			{
				cullMode = 1;
			}
			uint wordFirst = wantSun ? 0u : 0xFFFFu;
			uint wordLast = 0u;
			uint tileBase = 0u;
			uint3 ranges = uint3( 0u, 0u, 0u );
			bool hasRange = false;
			if( haveExtras )
			{
				if( cullMode == 2 )
				{
					const uint2 pixel = uint2( columnCoord * froxel.binParms.z );
					const uint2 tile = min( pixel / uint( froxel.tileParms.x ), uint2( froxel.tileParms.yz ) - 1 );
					tileBase = ( tile.y * uint( froxel.tileParms.y ) + tile.x ) * wordsPerTile;
					ranges = t_LightBins[ uint( clamp( viewDepth * froxel.binParms.x, 0.0, froxel.binParms.y - 1.0 ) ) ].xyz;
					uint lo = 0xFFFFu;
					uint hi = 0;
					for( uint c = 0; c < 3; c++ )
					{
						const uint classLo = ranges[ c ] & 0xFFFFu;
						const uint classHi = ranges[ c ] >> 16;
						if( classLo <= classHi )
						{
							lo = min( lo, classLo );
							hi = max( hi, classHi );
						}
					}
					hasRange = ( lo <= hi );
					if( hasRange )
					{
						wordFirst = wantSun ? 0u : ( lo / 32u );
						wordLast = hi / 32u;
					}
				}
				else
				{
					hasRange = true;
					wordFirst = 0u;
					wordLast = ( numRecords - 1u ) / 32u;
				}
			}
			if( wordFirst <= wordLast )
			{
				for( uint w = wordFirst; w <= wordLast; w++ )
				{
					uint bits = 0u;
					if( haveExtras && hasRange )
					{
						if( cullMode == 2 )
						{
							bits = t_LightTileBits[ tileBase + w ] & ( FroxelWordMask( w, ranges.x & 0xFFFFu, ranges.x >> 16 )
									| FroxelWordMask( w, ranges.y & 0xFFFFu, ranges.y >> 16 ) | FroxelWordMask( w, ranges.z & 0xFFFFu, ranges.z >> 16 ) );
						}
						else
						{
							bits = FroxelWordMask( w, 1, numRecords - 1 );
						}
						bits &= froxel.takeMask[ w >> 2 ][ w & 3 ];
					}
					if( w == 0u && wantSun )
					{
						bits |= 1u;
					}
					while( bits != 0 )
					{
						const uint r = w * 32 + firstbitlow( bits );
						bits &= bits - 1;
						FroxelApplyInjectRecord( r, cullMode, groupId.xy, viewDepth, centre, centreDepth, s, shadowStart, froxelId, passIndex == 0u, fog, light, change, clip, noGlowLight );
					}
				}
			}
			if( cullMode == 2 && haveExtras && froxel.mediaParms2.w > 0.0 )
			{
				const uint2 centrePixel = uint2( ( float2( froxelId.xy ) + 0.5 ) * froxel.binParms.z );
				const uint2 centreTile = min( centrePixel / uint( froxel.tileParms.x ), uint2( froxel.tileParms.yz ) - 1 );
				const uint centreBase = ( centreTile.y * uint( froxel.tileParms.y ) + centreTile.x ) * wordsPerTile;
				const uint fogRange = t_LightBins[ uint( clamp( centreDepth * froxel.binParms.x, 0.0, froxel.binParms.y - 1.0 ) ) ].z;
				const uint fogLo = fogRange & 0xFFFFu;
				const uint fogHi = fogRange >> 16;
				if( fogLo <= fogHi )
				{
					for( uint w = fogLo / 32; w <= fogHi / 32; w++ )
					{
						uint bits = t_LightTileBits[ centreBase + w ] & FroxelWordMask( w, fogLo, fogHi ) & froxel.takeMask[ w >> 2 ][ w & 3 ];
						while( bits != 0 )
						{
							const uint r = w * 32 + firstbitlow( bits );
							bits &= bits - 1;
							if( ( t_LightRecords[ r ].flags & RLF_FOGLIGHT ) != 0 )
							{
								FroxelAddFogLight( r, centre, fog, clip );
							}
						}
					}
				}
			}
		}
#endif
	}

#if defined( FROXEL_MEDIA_SPAN ) && FROXEL_MEDIA_SPAN
		// ---- TRACK M ( WP-M1c ): the pass's light kept; after the first, a fog light's own pass where it is due ----
		if( passActive )
		{
			if( passIndex == 0u )
			{
				passLight0 = light;
				passChange0 = change;
				passClip0 = clip;
				passFog0 = fog;
#if defined( USE_GLOW ) && USE_GLOW
				passNoGlow0 = noGlowLight;
#endif
				if( passes == 1u && narrowed && froxel.boundsParms.z > 0.0 && fog.sigmaS > 0.0 )
				{
					if( froxel.mediaParms.z > 0.0 && froxel.mediaParms.x > 0.0 && !hasCachedMedia )
					{
						cachedMedia = t_Media[ froxelId ];
						hasCachedMedia = true;
					}
					const float3 mediaHere = ( froxel.mediaParms.z > 0.0 && froxel.mediaParms.x > 0.0 ) ? cachedMedia.rgb : froxel.viewOrigin.www;
					if( fog.sigmaS > froxel.boundsParms.z * ( fog.sigmaS + dot( mediaHere, ( 1.0 / 3.0 ).xxx ) ) )
					{
						passes = 2u;
						fogWhole = true;
					}
				}
			}
			else
			{
				passLight1 = light;
				passChange1 = change;
				passClip1 = clip;
#if defined( USE_GLOW ) && USE_GLOW
				passNoGlow1 = noGlowLight;
#endif
			}
		}
		if( passIndex == 0u )
		{
#if defined( USE_WAVE_OPS ) && USE_WAVE_OPS
			if( !WaveActiveAnyTrue( laneActive && ( passes > 1u ) ) )
			{
				break;
			}
#else
			if( passes <= 1u )
			{
				break;
			}
#endif
		}
	}
	if( !laneActive )
	{
		return;
	}
	// the media's light: the two passes by the second medium's share; the fog lights': their own pass, or the pass whose span
	// is the whole slice, or the media's
	const bool span1Whole = !narrowed;
	const bool span2Whole = twoSamples && span2.x <= 0.0 && span2.y >= 1.0;
	float3 light = twoSamples ? lerp( passLight0, passLight1, span2.z ) : passLight0;
	const float3 lightFog = ( fogWhole || span2Whole ) ? passLight1 : ( ( twoSamples && span1Whole ) ? passLight0 : light );
	float3 change = twoSamples ? lerp( passChange0, passChange1, span2.z ) : passChange0;
	const float3 changeFog = ( fogWhole || span2Whole ) ? passChange1 : ( ( twoSamples && span1Whole ) ? passChange0 : change );
	bool clip = passClip0 || ( passes == 2u && passClip1 );
	FROXEL_FOG fog = passFog0;
#if defined( USE_GLOW ) && USE_GLOW
	float3 noGlowLight = twoSamples ? lerp( passNoGlow0, passNoGlow1, span2.z ) : passNoGlow0;
	const float3 noGlowFog = ( fogWhole || span2Whole ) ? passNoGlow1 : ( ( twoSamples && span1Whole ) ? passNoGlow0 : noGlowLight );
#endif
	const bool fogOwnLight = fogWhole || ( twoSamples && ( span1Whole || span2Whole ) );
	// ---- TRACK M end ----
#else
	if( !laneActive )
	{
		return;
	}
#endif

	// sigma_s * L: the furnace's share comes in formed, the lit share is sigma_s times the light. Both are times the
	// store scale, and what is stored stays below the half floats' end ( the pass's bound ): a value past it is
	// scaled down as a whole, so that it keeps its colour.
	// V4: on V4's path ( r_volumetricFogMedia ) sigma_s ( rgb ) and sigma_t are the froxel's own, and where the media pass
	// ran the furnace's share is sigma_s times the furnace radiance; V3's path and a view without the media pass take the
	// global fog's constant as V3 did
	float3 sigmaS = froxel.viewOrigin.www;
	float sigmaT = froxel.medium.a;
	float3 inScatter;
#if defined( USE_GLOW ) && USE_GLOW
	float3 noGlow;		// WP-J21: inScatter's part that never glows, summed beside it
#endif
	if( froxel.mediaParms.z > 0.0 && froxel.mediaParms.x > 0.0 )
	{
		const float4 m = hasCachedMedia ? cachedMedia : t_Media[ froxelId ];
		sigmaS = m.rgb;
		sigmaT = m.a;
		inScatter = sigmaS * ( froxel.mediaParms.y + light );
#if defined( USE_GLOW ) && USE_GLOW
		noGlow = sigmaS * ( froxel.mediaParms.y + noGlowLight );		// WP-J21: the furnace and the ambient never glow
#endif
	}
	else
	{
		inScatter = froxel.medium.rgb + froxel.viewOrigin.w * light;
#if defined( USE_GLOW ) && USE_GLOW
		noGlow = froxel.medium.rgb + froxel.viewOrigin.w * noGlowLight;	// WP-J21: the medium's own term and the ambient
#endif
	}
	// V4: the fog lights' medium ( D81 ): their sigma_t, their grey sigma_s, which scatters the light, and their colour's
	// emission; nothing unless the inject takes fog lights ( mediaParms2.w, on V4's path alone )
	float cap = 1.0;		// V4g: the store bound's scale, which the emission's change takes too ( review F1-8 )
	if( froxel.mediaParms2.w > 0.0 )
	{
		sigmaS += fog.sigmaS;
		inScatter += fog.sigmaS * light + fog.emission;
#if defined( USE_GLOW ) && USE_GLOW
		noGlow += fog.sigmaS * noGlowLight + fog.emission;		// WP-J21: a fog light's own colour never glows ( row 337 )
#endif
#if defined( FROXEL_MEDIA_SPAN ) && FROXEL_MEDIA_SPAN
		if( fogOwnLight )
		{
			// TRACK M ( WP-M1c ): the fog light's share lit by a whole-slice sample, its light change too ( the change rides in the
			// emission's change, which the state takes times the same cap; Neon's review ), never below 0 by rounding
			inScatter = max( inScatter + fog.sigmaS * ( lightFog - light ), 0.0 );
			fog.emissionChange += fog.sigmaS * ( changeFog - change );
#if defined( USE_GLOW ) && USE_GLOW
			noGlow = max( noGlow + fog.sigmaS * ( noGlowFog - noGlowLight ), 0.0 );
#endif
		}
#endif
		// past the store's bound sigma_t is scaled down, and sigma_s and the in-scatter with it, so that the albedo stays at most 1
		// ( review O1-12 )
		cap = min( 1.0, froxel.viewUp.w / max( sigmaT + fog.sigmaT, 1e-20 ) );
		sigmaT = ( sigmaT + fog.sigmaT ) * cap;
		sigmaS *= cap;
		inScatter *= cap;
#if defined( USE_GLOW ) && USE_GLOW
		noGlow *= cap;
#endif
	}
	const float largest = max( inScatter.r, max( inScatter.g, inScatter.b ) );
	const float storeScale = min( 1.0, froxel.viewUp.w / max( largest, 1e-20 ) );
	u_Injected[ froxelId ] = float4( inScatter * storeScale, sigmaT );
#if defined( USE_GLOW ) && USE_GLOW
	// WP-J21: the part that never glows, by the same sums with the light that never glows, scaled as the in-scatter is,
	// as a luminance and at most the in-scatter's own
	u_NoGlow[ froxelId ] = min( dot( noGlow * storeScale, float3( 0.2126, 0.7152, 0.0722 ) ), dot( inScatter * storeScale, float3( 0.2126, 0.7152, 0.0722 ) ) );
#endif

	// V3: the lights of last frame whose fog the history holds where this frame's records cannot say how it changed,
	// tested at the froxel's centre in last frame's relative frame: inside the last volume of a light that vanished the
	// history is not read ( D82: its shadow is gone, so its fog cannot be taken out ), inside the last volume of a light
	// that moved it is clipped ( no trail )
	float use = clip ? 1.0 : 0.0;
	if( froxel.jitter.w > 0.0 )
	{
		const float3 here = centre;			// V4: this frame's relative frame
		if( froxel.prevViewOrigin.w > 0.0 )
		{
			const float3 dPrevC = froxel.prevViewOrigin.xyz - here;
			const float dPrevCLen2 = dot( dPrevC, dPrevC );
			if( dPrevCLen2 > 1e-8 )
			{
				const float rayCos = dot( s.toEye, dPrevC * rsqrt( dPrevCLen2 ) );
				if( rayCos < 0.5 )
				{
					use = 2.0;
				}
				else if( rayCos < 0.866 )
				{
					use = max( use, 1.0 );
				}
			}
		}
		const float3 prevHere = here + froxel.prevOrigin.xyz;
		for( uint m = 0; m < uint( froxel.prevOrigin.w ); m++ )
		{
			if( FroxelInPrevVolume( t_Moved[ m ], prevHere ) )
			{
				use = max( use, 1.0 );
			}
		}
		for( uint v = 0; v < uint( froxel.historyParms.w ); v++ )
		{
			if( FroxelInPrevVolume( t_Vanished[ v ], prevHere ) )
			{
				use = 2.0;
			}
		}
		// V4: where a medium that moved, came or went was and is not, or is and was not, the history is clipped, as near a
		// light that moved: no trail. Where it was and is, the history is kept: the resolve carries its light per unit of
		// medium. Each such medium has its last and its present bounds, in this frame's relative frame ( an empty box where
		// it had or has none )
		if( froxel.mediaParms2.x > 0.5 )
		{
#if defined( FROXEL_MEDIA_SPAN ) && FROXEL_MEDIA_SPAN
			// TRACK M ( WP-M1b ): the slice's piece of the column's centre ray, once for every box ( Neon's review of M1b )
			const float3 segP0 = froxel.viewOrigin.xyz + centreRay * sliceNear;
			const float3 segD = centreRay * ( sliceFar - sliceNear );
			const float3 segInv = 1.0 / select( abs( segD ) > 1e-12, segD, float3( 1e-12, 1e-12, 1e-12 ) );
#endif
			for( uint b = 0; b < uint( froxel.mediaParms2.x ); b++ )
			{
#if defined( FROXEL_MEDIA_SPAN ) && FROXEL_MEDIA_SPAN
				// ---- TRACK M ( WP-M1b ): a placed volume's box ( flag in the min's w ) is met by the slice's piece of the column's
				// centre ray, not by its centre ( a thin layer ), and wherever it was or is the history is not read: its light
				// sample moves with the narrowed jitter, so a kept history would trail ( proposal B5; Neon's read of M1b's plan, 7 ) ----
				if( t_MediaMoved[ 4 * b ].w > 0.0 )
				{
					for( int k = 0; k < 2; k++ )
					{
						const float3 lo = t_MediaMoved[ 4 * b + 2 * k ].xyz;
						const float3 hi = t_MediaMoved[ 4 * b + 2 * k + 1 ].xyz;
						const float3 ta = ( lo - segP0 ) * segInv;
						const float3 tb = ( hi - segP0 ) * segInv;
						const float t0 = max( max( max( min( ta.x, tb.x ), min( ta.y, tb.y ) ), min( ta.z, tb.z ) ), 0.0 );
						const float t1 = min( min( min( max( ta.x, tb.x ), max( ta.y, tb.y ) ), max( ta.z, tb.z ) ), 1.0 );
						if( t1 >= t0 && all( lo <= hi ) )
						{
							use = 2.0;
						}
					}
					continue;
				}
				// ---- TRACK M end ----
#endif
				const bool was = all( here >= t_MediaMoved[ 4 * b ].xyz ) && all( here <= t_MediaMoved[ 4 * b + 1 ].xyz );
				const bool is = all( here >= t_MediaMoved[ 4 * b + 2 ].xyz ) && all( here <= t_MediaMoved[ 4 * b + 3 ].xyz );
				if( was != is )
				{
					use = max( use, 1.0 );
				}
			}
		}
	}
	// the change in the store's units and scale, as the injected value; past the store's bound it is cut
	// V4: V3's path keeps V3's statement ( review O1-9: a compiler may contract the other differently )
	if( froxel.mediaParms.z > 0.0 )
	{
		u_State[ froxelId ] = float4( clamp( ( sigmaS * change + fog.emissionChange * cap ) * storeScale, -froxel.viewUp.w, froxel.viewUp.w ), use );
	}
	else
	{
		u_State[ froxelId ] = float4( clamp( froxel.viewOrigin.w * change * storeScale, -froxel.viewUp.w, froxel.viewUp.w ), use );
	}
}
