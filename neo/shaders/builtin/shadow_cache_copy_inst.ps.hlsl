// shadow_cache_copy_inst.ps.hlsl - pixel stage of batched instanced shadow-cache tile copy.

// *INDENT-OFF*
Texture2D<float> t_CacheDepth : register( t0 );

struct PS_IN
{
	float4 position					: SV_Position;
	nointerpolation int4 tileData	: TEXCOORD0;
	nointerpolation int4 srcData	: TEXCOORD1;
};
// *INDENT-ON*

float main( PS_IN fragment ) : SV_Depth
{
	const int2 tileOrigin = fragment.tileData.xy;
	const int res = fragment.tileData.z;
	const int tileRes = fragment.tileData.w;
	const int2 sourceOrigin = fragment.srcData.xy;
	const int2 wrap = fragment.srcData.zw;

	const int2 inTile = int2( fragment.position.xy ) - tileOrigin;
	int2 logical = inTile;
	if( res != tileRes )
	{
		logical = ( ( 2 * inTile + 1 ) * res ) / ( 2 * tileRes );
	}
	const int2 physical = sourceOrigin + int2( ( logical.x + wrap.x ) & ( res - 1 ), ( logical.y + wrap.y ) & ( res - 1 ) );
	return t_CacheDepth.Load( int3( physical, 0 ) );
}
