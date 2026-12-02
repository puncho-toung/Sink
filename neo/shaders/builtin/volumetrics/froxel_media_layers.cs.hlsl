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
#define ML_MAX_STEPS 4			// a slice's piece of a ray is short: the step rule's cap for short pieces
#include "builtin/media/media_volume.inc.hlsl"

struct froxelLayerConstants_t
{
	float4 parms;		// x = the view's volumes, y = 1 where the plain media pass ran first ( add to its sum ), z = the store scale, w = the largest vertical footprint
	float4 origin;		// xyz = the dispatch's first column, row and slice ( V8's box, its column and row rounded down to 8 ), w = 0
};

// *INDENT-OFF*
cbuffer c_Layers : register( b0 )
{
	froxelLayerConstants_t layerConstants;
};
Texture2D<float> t_Columns : register( t1 );						// the farthest surface of each column ( froxel_columns.cs.hlsl )
StructuredBuffer<mediaGpuVolume_t> t_Volumes : register( t2 );		// the view's placed volumes ( renderer/MediaVolume.h )
StructuredBuffer<mediaLayerCore_t> t_Layers : register( t3 );		// their layers
VK_IMAGE_FORMAT( "rgba16f" ) RWTexture3D<float4> u_Media : register( u0 );
VK_IMAGE_FORMAT( "rg8" ) RWTexture3D<float2> u_Span : register( u1 );
// *INDENT-ON*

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

	float4 layered = float4( 0.0, 0.0, 0.0, 0.0 );
	float2 occupied = float2( 1.0, 0.0 );
	const uint count = uint( layerConstants.parms.x );
	for( uint v = 0; v < count; v++ )
	{
		if( FroxelGroupMissesSlab( t_Volumes[ v ].sphere, groupId, nearDepth, farDepth ) )
		{
			continue;
		}
		const mediaGpuVolume_t vol = t_Volumes[ v ];
		const float3 a = MediaVolumeFrame( vol, p0 );
		const float3 b = MediaVolumeFrame( vol, p1 );
		const float3 zAxis = vol.frame[2].xyz;
		const float footprintV = min( abs( dot( froxel.viewRight.xyz, zAxis ) ) * size.x + abs( dot( froxel.viewUp.xyz, zAxis ) ) * size.y, layerConstants.parms.w );
		float tau = 0.0;
		const uint first = uint( vol.info.x );
		const uint last = first + uint( vol.info.y );
		for( uint l = first; l < last; l++ )
		{
			float3 stepInfo;
			float2 occ;
			tau += MediaLayerOpticalDepthSpan( t_Layers[ l ], a, b, ML_MAX_STEPS, footprintH, footprintV, stepInfo, occ );
			if( occ.y > occ.x )
			{
				occupied = float2( min( occupied.x, occ.x ), max( occupied.y, occ.y ) );
			}
		}
		layered += vol.sigma * tau;
	}
	medium += layered * ( layerConstants.parms.z / max( pieceLength, 1e-6 ) );

	// the store's bound: a sum past it is scaled down whole, so that the medium keeps its albedo
	const float largest = max( medium.a, max( medium.r, max( medium.g, medium.b ) ) );
	u_Media[ froxelId ] = medium * min( 1.0, froxel.viewUp.w / max( largest, 1e-20 ) );
	// the span, rounded outward to the store's steps; the whole slice where another medium is or no layer is
	const bool whole = other || occupied.y <= occupied.x;
	u_Span[ froxelId ] = whole ? float2( 0.0, 1.0 ) : float2( floor( saturate( occupied.x ) * 255.0 ) / 255.0, ceil( saturate( occupied.y ) * 255.0 ) / 255.0 );
}
