// lightsets_mix.cs.hlsl - TRACK J ( WP-J29 ): light sets ( renderer/RenderWorld_lightsets.cpp ). An area's live light grid
// atlas ( RGBA16F, the baked atlas's size and layout ) is the baked BC6H atlas plus, at each probe a light set reaches, the
// set's weight now times its order-2 harmonics evaluated in the texel's direction, never below 0 ( a set sends no light that is
// negative ). LIGHTSETS_FILL 1: the whole atlas copied from the baked one ( one thread a texel, a group a 16 x 16 block );
// 0: the tiles of the probes that sets reach ( a group a tile, a thread a texel; the directions are the bake's own, from
// the C++ side ). No history: every texel is made from the baked atlas and this frame's weights alone.
#include "vulkan.hlsli"

// *INDENT-OFF*
Texture2D<float4>			t_Base		: register( t0 );	// the baked atlas ( BC6H )
StructuredBuffer<uint4>		t_Tiles		: register( t1 );	// a tile: its texel x, y in the atlas, its first term, its terms
StructuredBuffer<float4>	t_Terms		: register( t2 );	// 7 a term: 9 coefficients red, green, blue, then the set's slot ( uint bits )
StructuredBuffer<float4>	t_Weights	: register( t3 );	// a slot: the set's weight now, rgb
StructuredBuffer<float4>	t_Dirs		: register( t4 );	// a tile texel ( y * 16 + x ): its direction
#if LIGHTSETS_PACKED
// the packed test form ( r_lightSetsFormat 1 ): R11G11B10F, 4 bytes a texel; alpha reads 1 without it
VK_IMAGE_FORMAT( "r11g11b10f" ) RWTexture2D<float3>	u_Live	: register( u0 );
#define LIVE_TEXEL( c ) ( c )
// the largest finite values: 11-bit red and green 65024, 10-bit blue 64512 ( Neon's fix check 4 )
#define LIVE_MAX float3( 65024.0, 65024.0, 64512.0 )
#else
// the image format named, as the packed form's: without it the SPIR-V says Rgba32f, which an RGBA16F storage view does not
// match ( validation level 2: "undefined values to the whole image" )
VK_IMAGE_FORMAT( "rgba16f" ) RWTexture2D<float4>	u_Live	: register( u0 );
#define LIVE_TEXEL( c ) float4( c, 1.0 )
#define LIVE_MAX float3( 65504.0, 65504.0, 65504.0 )
#endif
// *INDENT-ON*

#define LIGHTSETS_TILE 16

// a texel the live format keeps: each channel held to its largest finite value ( an Inf would spread through the grid's
// filtering, J29 review 6 ), and an ordered compare first, so a NaN or a negative becomes 0, which min alone does not do ( SPIR-V
// FMin of a NaN is undefined; the sets' coefficients come from a file: Carbon's review of the fixes 6 ). Scalar selects: no
// vector ternary, whatever the HLSL version
float3 LiveClamp( float3 c )
{
	return float3( ( c.x > 0.0 ) ? min( c.x, LIVE_MAX.x ) : 0.0,
				   ( c.y > 0.0 ) ? min( c.y, LIVE_MAX.y ) : 0.0,
				   ( c.z > 0.0 ) ? min( c.z, LIVE_MAX.z ) : 0.0 );
}

// a set's light at a texel, never below 0 ( a set sends no light that is negative ), and a NaN coefficient's term 0, so one bad
// term does not wipe the texel's other light ( Neon's read of the fixes 9: max of a NaN is undefined as min's is )
float3 PositivePart( float3 e )
{
	return float3( ( e.x > 0.0 ) ? e.x : 0.0, ( e.y > 0.0 ) ? e.y : 0.0, ( e.z > 0.0 ) ? e.z : 0.0 );
}

[numthreads( LIGHTSETS_TILE, LIGHTSETS_TILE, 1 )]
void main( uint3 groupId : SV_GroupID, uint3 threadId : SV_GroupThreadID, uint3 dispatchId : SV_DispatchThreadID )
{
#if LIGHTSETS_FILL
	const uint2 texel = dispatchId.xy;
	u_Live[texel] = LIVE_TEXEL( LiveClamp( t_Base.Load( int3( texel, 0 ) ).rgb ) );
#else
	const uint4 tile = t_Tiles[groupId.x];
	const uint2 texel = tile.xy + threadId.xy;
	const float3 n = t_Dirs[threadId.y * LIGHTSETS_TILE + threadId.x].xyz;
	// the basis of the C++ fit ( R_LightSetsBasis ): 1, x, y, z, xy, yz, xz, x^2 - y^2, 3 z^2 - 1
	float bas[9];
	bas[0] = 1.0;
	bas[1] = n.x;
	bas[2] = n.y;
	bas[3] = n.z;
	bas[4] = n.x * n.y;
	bas[5] = n.y * n.z;
	bas[6] = n.x * n.z;
	bas[7] = n.x * n.x - n.y * n.y;
	bas[8] = 3.0 * n.z * n.z - 1.0;
	float3 c = t_Base.Load( int3( texel, 0 ) ).rgb;
	for( uint i = 0; i < tile.w; i++ )
	{
		const uint t = ( tile.z + i ) * 7;
		float k[28];
		[unroll] for( uint q = 0; q < 7; q++ )
		{
			const float4 v = t_Terms[t + q];
			k[q * 4 + 0] = v.x;
			k[q * 4 + 1] = v.y;
			k[q * 4 + 2] = v.z;
			k[q * 4 + 3] = v.w;
		}
		float3 e = float3( 0.0, 0.0, 0.0 );
		[unroll] for( uint j = 0; j < 9; j++ )
		{
			e += float3( k[j], k[9 + j], k[18 + j] ) * bas[j];
		}
		c += t_Weights[asuint( k[27] )].rgb * PositivePart( e );
	}
	u_Live[texel] = LIVE_TEXEL( LiveClamp( c ) );
#endif
}
