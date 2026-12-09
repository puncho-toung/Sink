// froxel_slice_mask.cs.hlsl - WP-R3: build the 128-bit per-column slice occupancy mask ( up to 128 slices )
// cleanly in one pass of ( groupsX, groupsY, 1 ), once per column, so froxel_media_layers avoids
// InterlockedOr data races across Z slices. Clear-air slices that hold neither non-zero media in
// t_Media nor any active RLF_FOGLIGHT sphere get bit 0, letting inject, resolve and integrate skip them.

#include "global_inc.hlsl"
#include "lightlists.inc.hlsl"
#include "builtin/volumetrics/froxel_grid.inc.hlsl"

// *INDENT-OFF*
Texture3D<float4>				t_Media			: register( t0 );
Texture2D<float>				t_Columns		: register( t1 );
StructuredBuffer<recordLight_t>	t_LightRecords	: register( t2 );
VK_IMAGE_FORMAT( "rgba32ui" ) RWTexture2D<uint4> u_SliceMask : register( u0 );
// *INDENT-ON*

uint SliceMaskBitsInWord( uint w, uint lo, uint hi )
{
	const int first = max( int( lo ) - int( w * 32u ), 0 );
	const int last = min( int( hi ) - int( w * 32u ), 31 );
	if( first > last )
	{
		return 0u;
	}
	return ( 0xFFFFFFFFu >> uint( 31 - ( last - first ) ) ) << uint( first );
}

uint4 SliceMaskRangeBits( uint lo, uint hi )
{
	uint4 r = uint4( 0u, 0u, 0u, 0u );
	[unroll]
	for( uint w = 0u; w < 4u; w++ )
	{
		r[ w ] = SliceMaskBitsInWord( w, lo, hi );
	}
	return r;
}

[numthreads( 8, 8, 1 )]
void main( uint3 dispatchThreadId : SV_DispatchThreadID )
{
	const uint2 col = dispatchThreadId.xy;
	if( any( col >= uint2( froxel.gridSize.xy ) ) )
	{
		return;
	}
	if( froxel.boxMin.w > 0.0 && ( any( float2( col ) < froxel.boxMin.xy ) || any( float2( col ) > froxel.boxMax.xy ) ) )
	{
		u_SliceMask[ col ] = uint4( 0u, 0u, 0u, 0u );
		return;
	}

	const uint gridSlices = uint( froxel.gridSize.z );
	if( gridSlices == 0u )
	{
		u_SliceMask[ col ] = uint4( 0u, 0u, 0u, 0u );
		return;
	}

	const uint zFirst = ( froxel.boxMin.w > 0.0 ) ? uint( max( froxel.boxMin.z, 0.0 ) ) : 0u;
	uint zLast = min( ( froxel.boxMin.w > 0.0 ) ? uint( max( froxel.boxMax.z, 0.0 ) ) : ( gridSlices - 1u ), 127u );
	if( froxel.skipParms.x > 0.0 )
	{
		zLast = min( zLast, uint( floor( FroxelColumnReach( t_Columns, col ) ) ) );
	}
	if( zFirst > zLast )
	{
		u_SliceMask[ col ] = uint4( 0u, 0u, 0u, 0u );
		return;
	}

	uint4 mask = uint4( 0u, 0u, 0u, 0u );

	// Placed media / V4 media volume occupancy
	if( froxel.mediaParms.x > 0.0 )
	{
		for( uint z = zFirst; z <= zLast; z++ )
		{
			if( any( t_Media.Load( int4( int2( col ), int( z ), 0 ) ) != 0.0 ) )
			{
				mask[ z >> 5u ] |= ( 1u << ( z & 31u ) );
			}
		}
	}

	// Conservative jitter-padded frustum-sphere overlap for RLF_FOGLIGHT records (up to MAX_RECORD_LIGHTS = 1024)
	const uint numRecords = min( uint( froxel.gridSize.w ), 1024u );
	if( froxel.mediaParms2.w > 0.0 && numRecords > 1u )
	{
		const float2 latMin = FroxelColumnLateral( float2( col ) - 0.5 );
		const float2 latMax = FroxelColumnLateral( float2( col ) + 1.5 );
		const uint numWords = ( numRecords + 31u ) / 32u;
		bool fillAll = false;
		for( uint w = 0u; w < numWords; w++ )
		{
			uint bits = froxel.takeMask[ w >> 2u ][ w & 3u ];
			if( w == 0u )
			{
				bits &= ~1u;	// slot 0 is sun, never a foglight
			}
			while( bits != 0u )
			{
				const uint b = firstbitlow( bits );
				bits &= bits - 1u;
				const uint r = w * 32u + b;
				if( r >= numRecords )
				{
					break;
				}
				const recordLight_t rec = t_LightRecords[ r ];
				if( ( rec.flags & RLF_FOGLIGHT ) == 0u || rec.color.w <= 0.0 )
				{
					continue;
				}
				const float4 sphere = rec.originInvRadiusSq;
				if( sphere.w <= 1e-20 )
				{
					mask |= SliceMaskRangeBits( zFirst, zLast );
					fillAll = true;
					break;
				}
				const float r2 = 1.001 / sphere.w;
				const float radius = sqrt( r2 );
				const float3 d = sphere.xyz - froxel.viewOrigin.xyz;
				const float3 c = float3( dot( d, froxel.viewRight.xyz ), -dot( d, froxel.viewUp.xyz ), dot( d, froxel.viewForward.xyz ) );
				const float dHi = c.z + radius;
				if( dHi < 0.0 )
				{
					continue;
				}
				const float dLo = max( 0.0, c.z - radius );
				const float xMin = min( latMin.x * dLo, latMin.x * dHi );
				const float xMax = max( latMax.x * dLo, latMax.x * dHi );
				const float yMin = min( latMin.y * dLo, latMin.y * dHi );
				const float yMax = max( latMax.y * dLo, latMax.y * dHi );
				const float2 gap = max( max( float2( xMin, yMin ) - c.xy, c.xy - float2( xMax, yMax ) ), 0.0 );
				if( dot( gap, gap ) > r2 )
				{
					continue;
				}
				const float sLoF = ( dLo > 0.0 ) ? max( FroxelSliceOf( dLo, froxel.sliceParms.x, froxel.sliceParms.y ) - 1.5, 0.0 ) : 0.0;
				const float sHiF = FroxelSliceOf( dHi, froxel.sliceParms.x, froxel.sliceParms.y ) + 1.5;
				const uint sLo = max( zFirst, uint( floor( sLoF ) ) );
				const uint sHi = min( zLast, uint( floor( sHiF ) ) );
				if( sLo <= sHi )
				{
					mask |= SliceMaskRangeBits( sLo, sHi );
				}
			}
			if( fillAll )
			{
				break;
			}
		}
	}

	u_SliceMask[ col ] = mask;
}
