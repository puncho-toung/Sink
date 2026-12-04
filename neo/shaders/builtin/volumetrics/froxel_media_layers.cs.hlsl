// froxel_media_layers.cs.hlsl - the froxel fog's media pass for placed volumes ( track M, WP-M1b ): the froxel fog's
// adapter to the layers ( renderer/Passes/FroxelMediaLayers.cpp ). For each froxel it takes the column's centre ray from the
// slice's near face to its far face, and adds each placed volume's optical depth along it over the length: the exact mean
// sigma of the slice ( proposal 4.4 ), which the integrate's slab formula turns into the exact transmittance at every
// slice face. It also writes where in the slice the layers lie ( the span volume ), so that the inject's span forms light
// a thin mist where it is.
//
// It runs after the plain media pass where the view also has V4's media ( accumulate: it adds to what that pass stored ),
// or alone, with the global fog's constant, where the view's other media are none. Only this kernel and its pass know the
// froxel grid: the volumes and the layer core ( builtin/media ) know nothing of it.

#include "vulkan.hlsli"
#include "builtin/volumetrics/froxel_grid.inc.hlsl"
#ifndef ML_MAX_STEPS
#define ML_MAX_STEPS 4			// a slice's piece of a ray is short: the step rule's cap for short pieces
#endif
#include "builtin/media/media_volume.inc.hlsl"

struct froxelLayerConstants_t
{
	float4 parms;		// x = the view's volumes, y = 1 where the plain media pass ran first ( add to its sum ), z = the store scale, w = the largest vertical footprint
	float4 origin;		// xyz = the dispatch's first column, row and slice ( V8's box, its column and row rounded down to 8 ), w = the span rule ( M1c: 0 M1b's union, else two samples where the weaker of two media holds more than this share of the scattering )
	float4 debug;		// M1c: x the debug view ( r_volumetricMediaDebug: 1 the samples' spans, 2 density, 3 edge noise ), yzw 0
#if MEDIA_LAYERS_LOOK
	float4 look;		// the look bite: x the steps a slice, y the step rule's tolerance scale, z 1 = the cut detail held over the piece, w 0
						// ( WP-B1, the field kernel: w = the blanket's volume index + 1, 0 none )
#endif
#if MEDIA_LAYERS_FIELD
	float4 field;		// WP-B1b: x 1 = the blanket's fast forms, y 1 = a top noise's cut octaves held, z review L-19's cut height, w 0 ( lane L S1: the billows' plane is written by the billows' own kernel, which runs only where they do )
#endif
};

// *INDENT-OFF*
cbuffer c_Layers : register( b0 )
{
	froxelLayerConstants_t layerConstants;
};
Texture2D<float> t_Columns : register( t1 );						// the farthest surface of each column ( froxel_columns.cs.hlsl )
StructuredBuffer<mediaGpuVolume_t> t_Volumes : register( t2 );		// the view's placed volumes ( renderer/MediaVolume.h )
#if MEDIA_LAYERS_LOOK
StructuredBuffer<mediaLayerStored_t> t_Layers : register( t3 );		// their layers ( the look bite: the M1c stride )
StructuredBuffer<float4> t_LayerLook : register( t5 );				// the look keys, two lanes a layer
#else
StructuredBuffer<mediaLayerCore_t> t_Layers : register( t3 );		// their layers
#endif
StructuredBuffer<mediaGpuElement_t> t_Elements : register( t4 );	// M1c: the view's element table ( a layer's info.x )
VK_IMAGE_FORMAT( "rgba16f" ) RWTexture3D<float4> u_Media : register( u0 );
VK_IMAGE_FORMAT( "rg8" ) RWTexture3D<float2> u_Span : register( u1 );
VK_IMAGE_FORMAT( "rgba8" ) RWTexture3D<float4> u_Span2 : register( u2 );		// M1c: the second sample's span, its share, the rule
#if MEDIA_LAYERS_FIELD
Texture2D<float> t_SceneDepth : register( t6 );					// WP-B1b: the depth the columns pass reads ( its column's centre pixel )
Texture2D<float> t_SkyMask : register( t7 );
#endif
#if MEDIA_LAYERS_FIELD && FROXEL_MEDIA_BILLOWS
// lane L S1 ( the billows ): per froxel, the noisy top whose layer holds fog here, read at the self-shadow's start ( pass 0's span middle on
// the column's centre ray ): x its n, yz its gradient ( byte 128 is 0, +-127 is +-2 x the layer's base frequency: the S1 review's finding 5,
// a top noise's largest component is 1.9 x at 8 octaves ), w its layer's index + 1 over 255 ( 0: none, the mean top ). Only the billows'
// own kernel declares and writes it ( froxel_media_layers_field_billows.cs.hlsl, the S1 review's finding 3 )
VK_IMAGE_FORMAT( "rgba8" ) RWTexture3D<float4> u_Billow : register( u3 );
#endif
// *INDENT-ON*

/*
	M1c: two media in one slice. The layers' contributions ( each its span of the slice and its scattering ) are kept in at
	most two groups; a third is merged into the pair whose spans are nearest ( the gap between them; an overlap is a negative
	gap ). The walk is in the volumes' and layers' fixed order, so a still view groups the same way every frame.
*/
float2 FroxelSpanHull( float2 a, float2 b )
{
	return float2( min( a.x, b.x ), max( a.y, b.y ) );
}

void FroxelSpanGroupAdd( float2 span, float s, inout float4 g, inout float2 gs, inout uint n )
{
	if( n == 0 )
	{
		g.xy = span;
		gs.x = s;
		n = 1;
		return;
	}
	if( n == 1 )
	{
		g.zw = span;
		gs.y = s;
		n = 2;
		return;
	}
	const float gapAB = max( g.x, g.z ) - min( g.y, g.w );
	const float gapAC = max( g.x, span.x ) - min( g.y, span.y );
	const float gapBC = max( g.z, span.x ) - min( g.w, span.y );
	if( gapAB <= gapAC && gapAB <= gapBC )
	{
		g.xy = FroxelSpanHull( g.xy, g.zw );
		gs.x += gs.y;
		g.zw = span;
		gs.y = s;
	}
	else if( gapAC <= gapBC )
	{
		g.xy = FroxelSpanHull( g.xy, span );
		gs.x += s;
	}
	else
	{
		g.zw = FroxelSpanHull( g.zw, span );
		gs.y += s;
	}
}

// a span rounded outward to the store's steps
float2 FroxelSpanStore( float2 span )
{
	return float2( floor( saturate( span.x ) * 255.0 ) / 255.0, ceil( saturate( span.y ) * 255.0 ) / 255.0 );
}

#if MEDIA_LAYERS_FIELD && FROXEL_MEDIA_BILLOWS
// lane L S1 ( the billows ): the plane of the first noisy top that holds fog in this froxel ( volume v, layer l: index + 1, 0 none ), read at
// the point the self-shadow starts from: the middle of the first sample's stored span on the centre ray ( its froxel's centre where the
// span is the whole slice ), as froxel_inject.cs.hlsl takes it ( review L-7 ). stored: what u_Span holds ( reversed where two samples ).
// The S1 review's finding 3: only the billows' own kernel has this code; the pass runs it only where the billows run
void FroxelBillowStore( uint3 froxelId, float2 stored, uint billowVolume, uint billowLayer, float3 ray, float nearDepth, float farDepth, float centreDepth, float footprintH )
{
	float4 billow = float4( 0.0, 0.0, 0.0, 0.0 );
	if( billowLayer != 0u )
	{
		const uint bl = billowLayer - 1u;
		const mediaLayerCore_t L = MediaLayerFromStored( t_Layers[ bl ], t_LayerLook[ 2 * bl ], t_LayerLook[ 2 * bl + 1 ] );
		g_MediaNoiseOffset = ( billowVolume + 1u == uint( layerConstants.look.w ) ) ? layerConstants.debug.zw : float2( 0.0, 0.0 );
		const float2 s = ( stored.x > stored.y ) ? stored.yx : stored;
		const float depth = ( s.x > 0.0 || s.y < 1.0 ) ? lerp( nearDepth, farDepth, 0.5 * ( s.x + s.y ) ) : centreDepth;
		const float3 c = MediaVolumeFrame( t_Volumes[ billowVolume ], froxel.viewOrigin.xyz + depth * ray );
		const float4 ng = MediaLayerEdgeNoiseGrad( L, c.x, c.y, footprintH );
		// the noise faded out ( n 0.5, no slope ) is the mean top itself: nothing stored ( Neon's review: no quantised tilt )
		if( ng.w > 0.0 && ( ng.x != 0.5 || any( ng.yz != 0.0 ) ) )
		{
			const float2 code = clamp( round( ng.yz * ( 127.0 / ( 2.0 * max( L.edge.z, 1e-12 ) ) ) ), -127.0, 127.0 );		// +-2 x the base frequency ( finding 5 )
			billow = float4( ng.x, ( 128.0 + code ) / 255.0, float( billowLayer ) / 255.0 );		// Neon's second review: the layer itself
		}
	}
	u_Billow[ froxelId ] = billow;
}
// the span's store; in the billows' kernel the stored span is kept for the billows' plane, read once at the end of main where the span puts
// the shadow's start ( one copy of the noise in the kernel ); the other kernels' text is the store alone. Under M1b's union span
// ( r_volumetricMediaSpanRule 0, a test form ) the plane is not read: nothing stored, the mean top
#define FROXEL_SPAN_STORE( s )	{ storedSpan = ( s ); u_Span[ froxelId ] = storedSpan; }
#define FROXEL_BILLOW_DECL		float2 storedSpan = float2( 0.0, 1.0 );
#define FROXEL_BILLOW_NONE		u_Billow[ froxelId ] = float4( 0.0, 0.0, 0.0, 0.0 );
#define FROXEL_BILLOW_STORE		FroxelBillowStore( froxelId, storedSpan, billowVolume, billowLayer, ray, nearDepth, farDepth, centreDepth, footprintH );
#else
#define FROXEL_SPAN_STORE( s )	u_Span[ froxelId ] = s		// the text before the billows ( an assignment: no parentheses needed )
#define FROXEL_BILLOW_DECL
#define FROXEL_BILLOW_NONE
#define FROXEL_BILLOW_STORE
#endif

#if MEDIA_LAYERS_FIELD
// WP-B1: a stored span kept in front of the column's surface ( solve, the share of the slice before it; 1 none ): its end rounded
// down to the store's step at or before the surface, at least one step wide
float2 FroxelSpanFront( float2 stored, float solve )
{
	if( solve >= 1.0 )
	{
		return stored;
	}
	const float front = max( floor( solve * 255.0 ) / 255.0, 1.0 / 255.0 );
	const float x = min( stored.x, front - 1.0 / 255.0 );
	return float2( x, max( min( stored.y, front ), x + 1.0 / 255.0 ) );
}
#define FROXEL_SPAN_FRONT( s )	FroxelSpanFront( ( s ), solve )
#else
#define FROXEL_SPAN_FRONT( s )	( s )
#endif

// the volumes whose sphere meets the thread group's slab, one bit a volume ( at most 64: one a thread tests them )
groupshared uint s_Hits[2];

// whether a piece of a ray from z0 to z1 ( the volume's frame ) can meet a layer at all: the layer's floor and ceiling lie
// between the shape's height times its fractions ( a box ) or between 0 and that ( a dome ), moved by the edge noise's
// reach and blurred over half the widened softness ( the core's own clip, media_layers.inc.hlsl )
bool FroxelLayerMissesHeight( mediaLayerCore_t L, float z0, float z1, float footprintV )
{
	const float w = sqrt( L.span.w * L.span.w + footprintV * footprintV );
#if MEDIA_LAYERS_LOOK
	const float reach = 0.5 * max( L.edge.x, L.edge.y ) * ( 1.0 + 2.0 * abs( L.edge2.x ) ) + 0.5 * w + 1e-3 + ( ( int( L.shape.x ) == MEDIA_SHAPE_BOX ) ? 5.54 * L.look0.w : 0.0 );
#else
	const float reach = 0.5 * max( L.edge.x, L.edge.y ) * ( 1.0 + 2.0 * abs( L.edge2.x ) ) + 0.5 * w + 1e-3;
#endif
	const float ez = L.shape.w;
	float lo = ez * ( 2.0 * L.span.x - 1.0 );
	float hi = ez * ( 2.0 * L.span.y - 1.0 );
	if( int( L.shape.x ) != MEDIA_SHAPE_BOX )
	{
		lo = min( lo, 0.0 );
		hi = max( hi, 0.0 );
	}
	return max( z0, z1 ) < lo - reach || min( z0, z1 ) > hi + reach;
}

#if MEDIA_LAYERS_FIELD
// WP-B1b: the blanket's fast forms ( r_fieldFogFast; the brief's form ( a ) ). The blanket is a plane: a box with no rim, penumbra,
// density slot or torn floor. Where it takes a piece it returns true and its optical depth in the core's units ( density share
// times length; the piece wholly occupied ): ( 1 ) wholly under the top's band ( the edge noise's reach and half the widened
// softness ) and above the floor's: the density is the same everywhere, exact; ( 2 ) in a tail, wholly above the band, rising by
// at most a quarter of the tail and short against the noise's cell: the tail's density at the piece's middle times its length
// ( the older fog's point sample: a relative error under ( rise / tail )^2 / 24, 0.3 % of the piece's depth )
bool FroxelBlanketFast( mediaLayerCore_t L, float3 pa, float3 pb, float footprintH, float footprintV, out float tau )
{
	tau = 0.0;
	if( int( L.shape.x ) != MEDIA_SHAPE_BOX || L.edge.y > 0.0 || L.edge2.y > 0.0 || MediaLayerHasDensitySlots( L ) || uint( L.noise3.x ) == MEDIA_NOISE_TEST )
	{
		return false;
	}
	const float tail = L.look0.w;
	const float w = sqrt( L.span.w * L.span.w + footprintV * footprintV );
	const float lift = 0.5 * L.edge.x * ( 1.0 + 2.0 * abs( L.edge2.x ) );
	const float lo = L.shape.w * ( 2.0 * L.span.x - 1.0 );
	const float hi = L.shape.w * ( 2.0 * L.span.y - 1.0 );
	const float zLo = min( pa.z, pb.z );
	const float zHi = max( pa.z, pb.z );
	const float len = length( pb - pa );
	// with a tail the top has no softness ramp ( the tail replaces it: MediaLayerRampIntegral ); the floor keeps its own
	if( zHi < hi - lift - ( ( tail > 0.0 ) ? 0.0 : 0.5 * w ) - 1e-3 && zLo > lo + 0.5 * w + 1e-3 )
	{
		tau = L.span.z * len;
		return true;
	}
	// the tail's point form: wholly above the noisy top, wholly under the tail's end ( 5.54 tails above the top, where the core
	// stops: Neon's review ), rising by at most a quarter tail; with the top noise also short against its finest octave and the
	// noise low against the tail ( its factor exp( lift / tail ) varies along the piece )
	const float finest = L.edge.z * exp2( max( L.noise3.y - 1.0, 0.0 ) );
	if( tail > 0.0 && zLo > max( hi + lift, lo + 0.5 * w ) + 1e-3 && zHi < hi - lift + 5.54 * tail && zHi - zLo <= 0.25 * tail
			&& ( L.edge.x <= 0.0 || ( uint( L.noise3.x ) == MEDIA_NOISE_FBM && L.edge.x <= 0.25 * tail && length( pb.xy - pa.xy ) * finest <= 0.125 ) ) )
	{
		const float3 mid = 0.5 * ( pa + pb );
		float ceiling = hi;
		if( L.edge.x > 0.0 )
		{
			ceiling += min( 2.0 * L.shape.w, L.edge.x ) * ( MediaLayerEdgeNoise( L, mid.x, mid.y, footprintH ) - 0.5 + L.edge2.x );		// the core's thin-layer scale ( Neon )
		}
		tau = L.span.z * len * exp( -max( mid.z - ceiling, 0.0 ) / tail );
		return true;
	}
	return false;
}
#endif

// Whether a sphere ( xyz its centre in the relative frame, w its radius ) misses the slab of a thread group: the centre rays
// of its 8 x 8 columns between the slice's near and far faces ( proposal 13, B5: the slab, not the middle plane ), bounded by
// the box of that piece of the frustum in the view frame
bool FroxelGroupMissesSlab( float4 sphere, uint2 groupId, float nearDepth, float farDepth )
{
	const float3 d = sphere.xyz - froxel.viewOrigin.xyz;
	const float3 c = float3( dot( d, froxel.viewRight.xyz ), -dot( d, froxel.viewUp.xyz ), dot( d, froxel.viewForward.xyz ) );
	const float2 first = FroxelColumnLateral( float2( groupId ) * 8.0 + 0.5 );
	const float2 last = FroxelColumnLateral( float2( groupId ) * 8.0 + 7.5 );
	const float2 lo = min( first * nearDepth, first * farDepth );
	const float2 hi = max( last * nearDepth, last * farDepth );
	const float3 gap = max( max( float3( lo, nearDepth ) - c, c - float3( hi, farDepth ) ), 0.0 );
	return dot( gap, gap ) > sphere.w * sphere.w;
}

[numthreads( 8, 8, 1 )]
void main( uint3 threadId : SV_DispatchThreadID, uint3 groupThreadId : SV_GroupThreadID, uint3 groupIdIn : SV_GroupID )
{
	// V8's box: the pass dispatches its thread groups alone, from its first column and row rounded down to 8 ( as the inject )
	const uint3 origin = uint3( layerConstants.origin.xyz );
	const uint3 froxelId = threadId + origin;
	const uint2 groupId = groupIdIn.xy + origin.xy / 8;
	// the group's cull, before any thread leaves: thread i tests volume i against the slab ( one slice: the same faces for the
	// whole group ), and the hits are walked in the volumes' order, so the sums keep one order every frame
	const uint count = uint( layerConstants.parms.x );
#if MEDIA_LAYERS_LOOK
	g_MediaTolScale = layerConstants.look.y;
	g_MediaDetail = layerConstants.look.z;
#endif
#if MEDIA_LAYERS_FIELD
	g_MediaTopHeld = layerConstants.field.y > 0.0;		// WP-B1b
#endif
	const uint lane = groupThreadId.y * 8 + groupThreadId.x;
	if( lane < 2 )
	{
		s_Hits[ lane ] = 0;
	}
	GroupMemoryBarrierWithGroupSync();
	{
		const float sliceNear = FroxelSliceFar( float( froxelId.z ) - 1.0 );
		const float sliceFar = FroxelSliceFar( float( froxelId.z ) );
		// the sphere grown by half the widest footprint that widens a layer's softness at the slice's far face
		const float pad = min( sliceFar * max( froxel.rayParms.x, froxel.rayParms.y ), 0.5 * layerConstants.parms.w );
		if( lane < count && !FroxelGroupMissesSlab( t_Volumes[ lane ].sphere + float4( 0.0, 0.0, 0.0, pad ), groupId, sliceNear, sliceFar ) )
		{
			InterlockedOr( s_Hits[ lane >> 5 ], 1u << ( lane & 31 ) );
		}
	}
	GroupMemoryBarrierWithGroupSync();
	uint2 hits = uint2( s_Hits[0], s_Hits[1] );

	if( any( froxelId >= uint3( froxel.gridSize.xyz ) ) )
	{
		return;
	}
	if( froxel.skipParms.x > 0.0 && float( froxelId.z ) > FroxelColumnReach( t_Columns, froxelId.xy ) )
	{
		return;		// nothing reads a skipped froxel's medium
	}
	// the plain pass's sum where it ran, else the global fog's constant ( froxel_media.cs.hlsl )
	float4 medium = ( layerConstants.parms.y > 0.0 ) ? u_Media[ froxelId ] : float4( froxel.viewOrigin.www, froxel.medium.a );
	const bool other = any( medium != 0.0 );

	// the column's centre ray through the slice
	const float2 lateral = FroxelColumnLateral( float2( froxelId.xy ) + 0.5 );
	const float3 ray = froxel.viewForward.xyz + lateral.x * froxel.viewRight.xyz - lateral.y * froxel.viewUp.xyz;
	const float nearDepth = FroxelSliceFar( float( froxelId.z ) - 1.0 );
	const float farDepth = FroxelSliceFar( float( froxelId.z ) );
	const float centreDepth = FroxelSliceFar( float( froxelId.z ) - 0.5 );
	const float3 p0 = froxel.viewOrigin.xyz + nearDepth * ray;
	const float3 p1 = froxel.viewOrigin.xyz + farDepth * ray;
	const float pieceLength = ( farDepth - nearDepth ) * length( ray );
	// the footprints: across the view the froxel's width ( the noise keeps no period under two of it ); up and down its
	// size across the view projected on the volume's z axis widens the softness ( proposal 4.6, 13 M3 )
	const float2 size = centreDepth * froxel.rayParms.xy;
	const float footprintH = max( size.x, size.y );
#if MEDIA_LAYERS_FIELD
	// WP-B1 ( the unified design's 3.6, 5.1 ): the froxel that holds its column's farthest opaque surface is solved for that surface:
	// the slice's piece ends there, the mean is taken over the part in front of it ( a placement has no stored bottom: without this
	// dry ground just above the top takes fog from under the ground ), and every light sample's span is kept in front of it ( a
	// sample under the floor falls in the floor's own shadow ). A froxel wholly beyond its own column's surface keeps the whole
	// slice: a neighbouring column's pixels may read it. The columns are valid only with the skip on ( V3 )
	// WP-B1b: the centre ray ends at its own pixel's surface ( the column's centre pixel, read here ), not at the column's farthest:
	// past its own hit the centre ray runs under the floor, where none of the column's pixels look ( B1's dry ground read the fog
	// under it ). The slice that holds the hit is solved for it; it is matched to the apply's lerp only where no pixel of the column
	// lies deeper than the slice ( else the plain mean of the part in front of the hit, carried over the slice: Neon's review ); the
	// slices beyond keep the whole slice ( r_fieldFogSurface 2: B1's form, the column's farthest surface alone ). The hit's height
	// also bounds the vertical widening of the softness below ( no ray of the column runs under its centre's surface )
	float solve = 1.0;
	float applyShare = 1.0;		// the apply's weight of this slice's far face at the surface ( its slice coordinate less the slice's ); 0 = no match
	float3 pEnd = p1;
	float hitT = -1.0;		// the centre's surface along this froxel's piece ( 1 its far end, past 1 beyond it ); < 0 none
	if( layerConstants.debug.y > 0.0 && froxel.skipParms.x > 0.0 )
	{
		const float farthest = t_Columns.Load( int3( froxelId.xy, 0 ) );
		float hit = farthest;
		if( layerConstants.debug.y < 1.5 )
		{
			const uint side = uint( froxel.skipParms.y );
			const uint2 inView = min( froxelId.xy * side + side / 2, uint2( froxel.skipParms.zw ) - 1 );
			const int3 pixel = int3( int2( inView ) + int2( froxel.pixelParms.zw ), 0 );
			const float denominator = t_SceneDepth.Load( pixel ) + froxel.pixelParms.y;
			if( denominator * froxel.pixelParms.x > 0.0 && t_SkyMask.Load( pixel ) <= 0.5 )
			{
				hit = min( farthest, froxel.pixelParms.x / denominator );
				hitT = 0.0;		// set below, once the piece is known
			}
		}
		if( hit > nearDepth && hit < farDepth )
		{
			solve = max( ( hit - nearDepth ) / ( farDepth - nearDepth ), 1.0 / 255.0 );
			applyShare = ( farthest < farDepth ) ? clamp( FroxelSliceOf( hit, froxel.sliceParms.x, froxel.sliceParms.y ) - float( froxelId.z ), 1.0 / 255.0, 1.0 ) : 0.0;
			pEnd = lerp( p0, p1, solve );
		}
		hitT = ( hitT >= 0.0 && hit > nearDepth ) ? ( hit - nearDepth ) / ( solve * ( farDepth - nearDepth ) ) : -1.0;
	}
	const float meanLength = pieceLength * solve;
#else
	const float3 pEnd = p1;
	const float meanLength = pieceLength;
#endif

	float4 layered = float4( 0.0, 0.0, 0.0, 0.0 );
	float2 occupied = float2( 1.0, 0.0 );
	// M1c: the placed layers' groups; the other medium ( the global fog, V4's list: over the whole slice ) is held apart and
	// joins at the end ( Neon's read: a faint global fog must not take a group's place or swallow a thin layer's span )
	float4 groups = float4( 1.0, 0.0, 1.0, 0.0 );
	float2 groupScatter = float2( 0.0, 0.0 );
	uint numGroups = 0;
	const float otherScatter = dot( medium.rgb, ( 1.0 / 3.0 ).xxx ) * pieceLength / layerConstants.parms.z;	// in the layers' units ( sigma_s tau )
	const uint debugMode = uint( layerConstants.debug.x );		// M1c: r_volumetricMediaDebug
	float2 edgeDebug = float2( 0.0, 0.0 );						// the edge noise weighted by the optical depth, the weight
#if MEDIA_LAYERS_FIELD
	// WP-B1: the blanket ( the map's placement ) is not in the group's mask: it meets every slab
	uint blanketPending = ( layerConstants.look.w > 0.0 ) ? 1u : 0u;
#if FROXEL_MEDIA_BILLOWS
	uint billowLayer = 0u;		// lane L S1: the first layer with an fBm top noise that holds fog in this froxel ( index + 1 ), and its volume
	uint billowVolume = 0u;
#endif
	[loop]
	while( any( hits != 0 ) || blanketPending != 0 )
	{
		uint v;
		if( any( hits != 0 ) )
		{
			const uint word = ( hits.x != 0 ) ? 0 : 1;
			const uint bit = firstbitlow( hits[ word ] );
			hits[ word ] &= ~( 1u << bit );
			v = word * 32 + bit;
		}
		else
		{
			v = uint( layerConstants.look.w ) - 1u;
			blanketPending = 0u;
		}
#else
	[loop]
	while( any( hits != 0 ) )
	{
		const uint word = ( hits.x != 0 ) ? 0 : 1;
		const uint bit = firstbitlow( hits[ word ] );
		hits[ word ] &= ~( 1u << bit );
		const uint v = word * 32 + bit;
#endif
		const mediaGpuVolume_t vol = t_Volumes[ v ];
#if MEDIA_LAYERS_FIELD
		// WP-B1b: the blanket's frame is recentred on the eye: its noise takes its plan origin in the world back
		const bool isBlanket = v + 1u == uint( layerConstants.look.w );
		g_MediaNoiseOffset = isBlanket ? layerConstants.debug.zw : float2( 0.0, 0.0 );
#endif
		const float3 a = MediaVolumeFrame( vol, p0 );
		const float3 b = MediaVolumeFrame( vol, pEnd );
#if MEDIA_LAYERS_FIELD
		// review L-18: a one-layer volume with winners ( a placement inside a larger one, the blanket ) whose layer the slice's piece misses in height is left
		// before the winners' loop, which fetched and clipped every winner for it ( the blanket over a sky full of froxels ). The
		// test is the one below with the footprint's full widening ( fpV <= footprintV below ): where it misses, the test below misses
		// too, so the picture is the same
		if( uint( vol.info.y ) == 1u && any( vol.winners != 0 ) )		// only where it can spare the winners' loop ( a lone blanket would run the height test twice )
		{
			const uint l0 = uint( vol.info.x );
			const mediaLayerCore_t L0 = MediaLayerFromStored( t_Layers[ l0 ], t_LayerLook[ 2 * l0 ], t_LayerLook[ 2 * l0 + 1 ] );
			const float3 z0 = vol.frame[2].xyz;
			const float footprint0 = min( abs( dot( froxel.viewRight.xyz, z0 ) ) * size.x + abs( dot( froxel.viewUp.xyz, z0 ) ) * size.y, layerConstants.parms.w );
			if( L0.span.z <= 0.0 || FroxelLayerMissesHeight( L0, a.z, b.z, footprint0 ) )
			{
				continue;
			}
		}
		// WP-B1, the innermost rule ( the unified design's 3.6 ): inside a winner's outline ( a placement with a smaller one, the
		// CPU's mask in info.zw ) this placement holds no fog, at every height: the segment's pieces outside the winners' plan boxes
		float2 pieces[4];
		uint numPieces = 1;
		pieces[0] = float2( 0.0, 1.0 );
		uint2 winners = vol.winners;		// review L-5
		[loop]
		while( any( winners != 0 ) && numPieces > 0 )
		{
			const uint ww = ( winners.x != 0 ) ? 0 : 1;
			const uint wb = firstbitlow( winners[ ww ] );
			winners[ ww ] &= ~( 1u << wb );
			const mediaGpuVolume_t u = t_Volumes[ ww * 32 + wb ];
			const uint wl = uint( u.info.x );
			const float2 ext = t_Layers[ wl ].shape.yz;
			// review L-19: r_fieldFogCutHeight ( field.z ): a placement's fog is taken away only up to the winner's top and tail; the
			// blanket's at every height
			const float cutTop = ( layerConstants.field.z > 0.0 && !isBlanket ) ? u.cut.x : 1e30;		// review S2: the CPU's, over every layer
			const float3 cut = MediaLayerClipBox( MediaVolumeFrame( u, p0 ), MediaVolumeFrame( u, pEnd ), float3( -ext, -1e30 ), float3( ext, cutTop ) );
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
		if( numPieces == 0 )
		{
			continue;
		}
#endif
		const float3 zAxis = vol.frame[2].xyz;
#if MEDIA_LAYERS_FIELD
		const float footprintV = min( abs( dot( froxel.viewRight.xyz, zAxis ) ) * size.x + abs( dot( froxel.viewUp.xyz, zAxis ) ) * size.y, layerConstants.parms.w );
		const float hitZ = ( hitT >= 0.0 ) ? a.z + hitT * ( b.z - a.z ) : -1e30;		// WP-B1b: the centre's surface in the volume's frame
#else
		const float footprintV = min( abs( dot( froxel.viewRight.xyz, zAxis ) ) * size.x + abs( dot( froxel.viewUp.xyz, zAxis ) ) * size.y, layerConstants.parms.w );
#endif
		// M1c: each layer its own element; the optical depths of consecutive layers of one element are summed first and
		// multiplied once ( a volume whose layers share an element sums as M1b did )
		float tau = 0.0;
		uint runElement = 0xFFFFFFFFu;
		const uint first = uint( vol.info.x );
		const uint last = first + uint( vol.info.y );
		for( uint l = first; l < last; l++ )
		{
#if MEDIA_LAYERS_LOOK
			const mediaLayerCore_t L = MediaLayerFromStored( t_Layers[ l ], t_LayerLook[ 2 * l ], t_LayerLook[ 2 * l + 1 ] );
#else
			const mediaLayerCore_t L = t_Layers[ l ];
#endif
#if MEDIA_LAYERS_FIELD
			// WP-B1b: where the centre's surface lies above the layer's top, no ray of the column runs under it: the softness is widened
			// by at most twice the surface's height above the top ( dry ground just above a mist takes none of it )
			// only on a piece wholly above the top ( a ray from inside the fog up through its top keeps the widening: Neon's review )
			const float ceilingZ = ( int( L.shape.x ) == MEDIA_SHAPE_BOX ) ? L.shape.w * ( 2.0 * L.span.y - 1.0 ) : max( L.shape.w * ( 2.0 * L.span.y - 1.0 ), 0.0 );
			const float fpV = ( hitZ > ceilingZ && min( a.z, b.z ) > ceilingZ ) ? min( footprintV, 2.0 * ( hitZ - ceilingZ ) ) : footprintV;
			// review L-11: a hole's layer ( sigma_t 0: it is listed only to win over the blanket ) adds nothing: its march is skipped
			if( L.span.z <= 0.0 || t_Elements[ uint( L.info.x ) ].sigma.a <= 0.0 || FroxelLayerMissesHeight( L, a.z, b.z, fpV ) )
#else
			if( L.span.z <= 0.0 || FroxelLayerMissesHeight( L, a.z, b.z, footprintV ) )
#endif
			{
				continue;
			}
			float3 stepInfo;
			float2 occ;
			const uint element = uint( L.info.x );
			if( element != runElement )
			{
				if( runElement != 0xFFFFFFFFu )
				{
					layered += t_Elements[ runElement ].sigma * tau;
				}
				tau = 0.0;
				runElement = element;
			}
#if MEDIA_LAYERS_FIELD
			// WP-B1: the layer over each piece the innermost rule left; its span in the slice's share ( the solved part )
			float tauLayer = 0.0;
			occ = float2( 1.0, 0.0 );
			stepInfo = float3( -1.0, 0.0, 0.0 );
			[loop]
			for( uint k = 0; k < numPieces; k++ )
			{
				float2 o;
				float3 si;
				const float3 pa = lerp( a, b, pieces[k].x );
				const float3 pb = lerp( a, b, pieces[k].y );
				float tauFast;
				if( isBlanket && layerConstants.field.x > 0.0 && FroxelBlanketFast( L, pa, pb, footprintH, fpV, tauFast ) )
				{
					tauLayer += tauFast;		// WP-B1b: the blanket's fast forms
					si = float3( -1.0, 0.0, 0.0 );
					o = float2( 0.0, 1.0 );
				}
				else
				{
					tauLayer += MediaLayerOpticalDepthSpan( L, pa, pb, int( layerConstants.look.x ), footprintH, fpV, 1.0, si, o );
				}
				stepInfo = ( si.x >= 0.0 ) ? si : stepInfo;
				if( o.y > o.x )
				{
					const float2 share = solve * lerp( pieces[k].xx, pieces[k].yy, o );
					occ = float2( min( occ.x, share.x ), max( occ.y, share.y ) );
				}
			}
#elif MEDIA_LAYERS_LOOK
			const float tauLayer = MediaLayerOpticalDepthSpan( L, a, b, int( layerConstants.look.x ), footprintH, footprintV, 1.0, stepInfo, occ );
#else
			const float tauLayer = MediaLayerOpticalDepthSpan( L, a, b, ML_MAX_STEPS, footprintH, footprintV, 1.0, stepInfo, occ );
#endif
			tau += tauLayer;
#if MEDIA_LAYERS_FIELD && FROXEL_MEDIA_BILLOWS
			// only a layer the self-shadow takes in closed form ( a box with no soft sides and no rim: the blanket, a plain box ); index + 1 within a
			// byte. renderer/Passes/FroxelMediaLayers.cpp R_MediaViewHasBillowLayer is this test on the CPU ( the S1 review's finding 6 )
			if( billowLayer == 0u && l < 255u && tauLayer > 0.0 && L.edge.x > 0.0 && uint( L.noise3.x ) == MEDIA_NOISE_FBM && L.look1.w > 0.5
					&& int( L.shape.x ) == MEDIA_SHAPE_BOX && L.look0.x <= 0.0 && L.look0.y <= 0.0 && L.edge2.y <= 0.0 )
			{
				billowLayer = l + 1u;
				billowVolume = v;
			}
#endif
			if( debugMode == 3 && tauLayer > 0.0 )
			{
				const float3 mid = 0.5 * ( a + b );
				edgeDebug += float2( MediaLayerAt( L, mid.x, mid.y, stepInfo.yz, 1.0 ).w * tauLayer, tauLayer );
			}
			if( occ.y > occ.x )
			{
				occupied = float2( min( occupied.x, occ.x ), max( occupied.y, occ.y ) );
				// M1c: the layer's scattering ( the mean of its sigma_s over the channels: no hue weighs more ) joins a group
				const float scatter = dot( t_Elements[ element ].sigma.rgb, ( 1.0 / 3.0 ).xxx ) * tauLayer;
				if( scatter > 0.0 )
				{
					FroxelSpanGroupAdd( occ, scatter, groups, groupScatter, numGroups );
				}
			}
		}
		if( runElement != 0xFFFFFFFFu )
		{
			layered += t_Elements[ runElement ].sigma * tau;
		}
	}
#if MEDIA_LAYERS_FIELD
	if( solve < 1.0 && layered.a > 0.0 && applyShare > 0.0 )		// WP-B1b: 0 = a deeper pixel of the column reads past this slice
	{
		// WP-B1: the apply reads a pixel inside this slice as the lerp of its two faces by applyShare, which is not the exponential
		// the slice holds ( Neon's read: the plain tau / length of the shortened piece leaves the floor's pixel up to a few / 255
		// light ). The slice's optical depth is chosen so that the lerp at the surface gives exactly exp( -tau ) of the part in
		// front of it: 1 - a ( 1 - exp( -tauSlice ) ) = exp( -tau ), over the whole slice's length; capped where no such depth
		// exists ( a thin share against dense fog: the store's bound then )
		// capped at twice the shortened piece's own mean over the whole slice ( Neon's review: an unbounded depth darkens the column's
		// deeper slices, which neighbouring columns' pixels may read, into a halo at silhouettes )
		const float target = ( 1.0 - exp( -layered.a ) ) / applyShare;
		const float tauCap = 2.0 * layered.a / solve;
		const float tauSlice = ( target < 0.999 ) ? min( -log( 1.0 - target ), tauCap ) : tauCap;
		layered *= tauSlice / layered.a;
		medium += layered * ( layerConstants.parms.z / max( pieceLength, 1e-6 ) );
	}
	else
	{
		medium += layered * ( layerConstants.parms.z / max( meanLength, 1e-6 ) );
	}
#else
	medium += layered * ( layerConstants.parms.z / max( meanLength, 1e-6 ) );
#endif
	if( debugMode >= 2 )
	{
		// M1c: the debug views: the layers' extinction as white fog ( 2 ), or tinted by the edge noise ( 3 )
#if MEDIA_LAYERS_FIELD
		// review L-14: a solved slice's layered was rescaled to the whole slice above: its length is the piece's, not the shortened one's
		const float t = layered.a * ( layerConstants.parms.z / max( ( solve < 1.0 && applyShare > 0.0 ) ? pieceLength : meanLength, 1e-6 ) );
#else
		const float t = layered.a * ( layerConstants.parms.z / max( meanLength, 1e-6 ) );
#endif
		const float n = ( edgeDebug.y > 0.0 ) ? edgeDebug.x / edgeDebug.y : 0.0;
		medium = ( debugMode == 2 ) ? t.xxxx : float4( t * saturate( 0.5 + 2.0 * n ), 0.3 * t, t * saturate( 0.5 - 2.0 * n ), t );
	}

	// the store's bound: a sum past it is scaled down whole, so that the medium keeps its albedo
	const float largest = max( medium.a, max( medium.r, max( medium.g, medium.b ) ) );
	u_Media[ froxelId ] = medium * min( 1.0, froxel.viewUp.w / max( largest, 1e-20 ) );
	// the span, rounded outward to the store's steps; the whole slice where another medium is or no layer is
	FROXEL_BILLOW_DECL		// lane L S1
	if( layerConstants.origin.w <= 0.0 )
	{
		// M1b's rule: the union of everything in the slice, one sample
		const bool whole = other || occupied.y <= occupied.x;
		FROXEL_SPAN_STORE( FROXEL_SPAN_FRONT( whole ? float2( 0.0, 1.0 ) : float2( floor( saturate( occupied.x ) * 255.0 ) / 255.0, ceil( saturate( occupied.y ) * 255.0 ) / 255.0 ) ) );
		FROXEL_BILLOW_NONE		// lane L S1
		return;
	}
	// M1c ( the unified design's 5.1 ): the other medium is a group over the whole slice. Beside two placed groups it adds its
	// weight to the stronger where it is the weakest of the three, else the weaker placed group joins it ( the whole slice ).
	// Where both groups left hold more than a fifth of the scattering, a sample in each, the second weighted by its share; else
	// one sample in the stronger group ( the union is the failing form: a sample in the gap between two media ). Two samples
	// are flagged by the first span stored reversed ( x > y ): the inject reads the second span volume only there
	if( other )
	{
		const float otherWeight = max( otherScatter, 1e-20 );
		if( numGroups < 2 )
		{
			FroxelSpanGroupAdd( float2( 0.0, 1.0 ), otherWeight, groups, groupScatter, numGroups );
		}
		else if( otherWeight <= min( groupScatter.x, groupScatter.y ) )
		{
			groupScatter += ( groupScatter.x >= groupScatter.y ) ? float2( otherWeight, 0.0 ) : float2( 0.0, otherWeight );
		}
		else if( groupScatter.x <= groupScatter.y )
		{
			groups.xy = float2( 0.0, 1.0 );
			groupScatter.x += otherWeight;
		}
		else
		{
			groups.zw = float2( 0.0, 1.0 );
			groupScatter.y += otherWeight;
		}
	}
	// two groups whose spans nearly coincide take one sample over their hull ( a second pass at the same depth buys nothing:
	// Neon's review )
	if( numGroups == 2 )
	{
		const float2 hull = FroxelSpanHull( groups.xy, groups.zw );
		if( hull.y - hull.x <= 1.25 * max( groups.y - groups.x, groups.w - groups.z ) )
		{
			groups.xy = hull;
			groupScatter = float2( groupScatter.x + groupScatter.y, 0.0 );
			numGroups = 1;
		}
	}
	const float total = groupScatter.x + groupScatter.y;
	uint spanKind = 0;		// M1c debug 1: 0 the whole slice, 1 one span, 2 two samples
	if( numGroups == 0 )
	{
		FROXEL_SPAN_STORE( FROXEL_SPAN_FRONT( float2( 0.0, 1.0 ) ) );
	}
	else if( numGroups == 2 && min( groupScatter.x, groupScatter.y ) > layerConstants.origin.w * total )
	{
		const float2 first = FROXEL_SPAN_FRONT( FroxelSpanStore( groups.xy ) );
		// reversed; at least one step wide, so that it reads reversed
		const float lo = min( first.x, 254.0 / 255.0 );
		FROXEL_SPAN_STORE( float2( max( first.y, lo + 1.0 / 255.0 ), lo ) );
		u_Span2[ froxelId ] = float4( FROXEL_SPAN_FRONT( FroxelSpanStore( groups.zw ) ), groupScatter.y / total, 0.0 );
		spanKind = 2;
	}
	else
	{
		const float2 strong = ( numGroups == 2 && groupScatter.y > groupScatter.x ) ? groups.zw : groups.xy;
		FROXEL_SPAN_STORE( FROXEL_SPAN_FRONT( FroxelSpanStore( strong ) ) );
		spanKind = ( strong.x > 0.0 || strong.y < 1.0 ) ? 1 : 0;
	}
	if( debugMode == 1 && medium.a > 0.0 )
	{
		const float3 tint = ( spanKind == 2 ) ? float3( 1.0, 0.1, 0.1 ) : ( ( spanKind == 1 ) ? float3( 0.1, 1.0, 0.1 ) : float3( 0.1, 0.1, 1.0 ) );
		const float t = min( medium.a, froxel.viewUp.w );
		u_Media[ froxelId ] = float4( tint * t, t );
	}
	FROXEL_BILLOW_STORE		// lane L S1: the billows' plane at the shadow's start of the span just stored
}
