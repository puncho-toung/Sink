// stir_field.inc.hlsl - WP-M2 / B2: shared 64x64 RG16F departure-offset tile sampler & div/curl evaluator
// Shared cleanly by froxel_media_layers.cs.hlsl and froxel_billow_map.cs.hlsl (globbed in CMakeLists.txt media).

#ifndef STIR_FIELD_INC_HLSL
#define STIR_FIELD_INC_HLSL

struct mediaStirTileGpu_t
{
	float4	relOriginInvSizeSlice;	// xy = view-relative tile min corner, z = 1 / 256, w = slice index
};

void SampleStirTileField(
	Texture2DArray<float2> stirTiles,
	StructuredBuffer<mediaStirTileGpu_t> stirMeta,
	uint numTiles,
	float2 relXY,
	out float2 outDisp,
	out float outDiv,
	out float outCurl )
{
	outDisp = float2( 0.0, 0.0 );
	outDiv = 0.0;
	outCurl = 0.0;
	if( numTiles == 0u )
	{
		return;
	}
	const uint count = min( numTiles, 32u );
	[loop]
	for( uint t = 0u; t < count; t++ )
	{
		const float4 meta = stirMeta[ t ].relOriginInvSizeSlice;
		const float2 u = ( relXY - meta.xy ) * meta.z;
		if( u.x >= 0.0 && u.x < 1.0 && u.y >= 0.0 && u.y < 1.0 )
		{
			const int slice = int( meta.w + 0.5 );
			const float2 texF = clamp( u * 64.0 - 0.5, float2( 0.0, 0.0 ), float2( 63.0, 63.0 ) );
			const int2 p0 = int2( floor( texF ) );
			const int2 p1 = min( p0 + int2( 1, 1 ), int2( 63, 63 ) );
			const float2 f = texF - float2( p0 );

			const float2 c00 = stirTiles.Load( int4( p0.x, p0.y, slice, 0 ) );
			const float2 c10 = stirTiles.Load( int4( p1.x, p0.y, slice, 0 ) );
			const float2 c01 = stirTiles.Load( int4( p0.x, p1.y, slice, 0 ) );
			const float2 c11 = stirTiles.Load( int4( p1.x, p1.y, slice, 0 ) );
			outDisp = lerp( lerp( c00, c10, f.x ), lerp( c01, c11, f.x ), f.y );

			const int2 pm = int2( clamp( int2( floor( u * 64.0 ) ), int2( 0, 0 ), int2( 63, 63 ) ) );
			const int ix0 = max( pm.x - 1, 0 );
			const int ix1 = min( pm.x + 1, 63 );
			const int iy0 = max( pm.y - 1, 0 );
			const int iy1 = min( pm.y + 1, 63 );
			const float2 vx0 = stirTiles.Load( int4( ix0, pm.y, slice, 0 ) );
			const float2 vx1 = stirTiles.Load( int4( ix1, pm.y, slice, 0 ) );
			const float2 vy0 = stirTiles.Load( int4( pm.x, iy0, slice, 0 ) );
			const float2 vy1 = stirTiles.Load( int4( pm.x, iy1, slice, 0 ) );
			// 4 u per texel => symmetric interior span 8 u, boundary clamped span 4 u
			const float invDx = 1.0 / ( 4.0 * float( ix1 - ix0 ) );
			const float invDy = 1.0 / ( 4.0 * float( iy1 - iy0 ) );
			const float duDx = ( vx1.x - vx0.x ) * invDx;
			const float dvDx = ( vx1.y - vx0.y ) * invDx;
			const float duDy = ( vy1.x - vy0.x ) * invDy;
			const float dvDy = ( vy1.y - vy0.y ) * invDy;
			outDiv = duDx + dvDy;
			outCurl = dvDx - duDy;
			return;
		}
	}
}

#endif // STIR_FIELD_INC_HLSL
