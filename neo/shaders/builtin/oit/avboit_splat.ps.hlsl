// avboit_splat.ps.hlsl - Wave 4D ( AVBOIT ) Pass 1:
// 1/8-resolution particle extinction splat with 4-tap corner-sampled tile depth occlusion test against
// _currentDepth and fixed-point InterlockedAdd into R32_UINT 3D extinction volume.

#include "builtin/oit/avboit_common.inc.hlsl"

// *INDENT-OFF*
Texture2D			t_BaseColor		: register( t1 );
Texture2D<float>	t_CurrentDepth	: register( t2 );
SamplerState		s_Material		: register( s0 );

VK_IMAGE_FORMAT( "r32ui" ) RWTexture3D<uint> u_Extinction : register( u0 );

struct PS_IN
{
	float4 position		: SV_Position;
	float3 texcoord0	: TEXCOORD0_centroid;
	float4 color		: COLOR0;
	float  viewZ		: TEXCOORD1;
	nointerpolation uint framePack : TEXCOORD2;
};

struct PS_OUT
{
	float4 color : SV_Target0;
};
// *INDENT-ON*

void main( PS_IN fragment, out PS_OUT result )
{
	result.color = float4( 0.0, 0.0, 0.0, 0.0 );

	const AvboitDrawData draw = t_Draws[ pcAvboit.drawIndex ];

	// Compute UV and screen-space gradients before conditional depth discard (Vulkan 1.2 OpKill terminates helper lanes)
	float2 uv = fragment.texcoord0.xy;
	if( g_AvboitView.psxDistortions.z > 0.0 )
	{
		uv /= fragment.texcoord0.z;
	}
	const float2 uvDdx = ddx( uv );
	const float2 uvDdy = ddy( uv );

	// Approximate 4-tap corner-sampled depth test across the 8x8 tile corresponding to fragment.position.xy
	// (samples the four tile corners rather than a full 8x8 Hi-Z reduction, since r_hiZFastDispatch skips mip 3 on standard views)
	const int2 tile = int2( fragment.position.xy );
	const int2 vpMin = g_AvboitView.viewOriginSize.xy;
	const int2 vpMax = vpMin + g_AvboitView.viewOriginSize.zw - 1;
	const int2 basePx = vpMin + tile * 8;

	const float z0 = t_CurrentDepth.Load( int3( clamp( basePx + int2( 0, 0 ), vpMin, vpMax ), 0 ) );
	const float z1 = t_CurrentDepth.Load( int3( clamp( basePx + int2( 7, 0 ), vpMin, vpMax ), 0 ) );
	const float z2 = t_CurrentDepth.Load( int3( clamp( basePx + int2( 0, 7 ), vpMin, vpMax ), 0 ) );
	const float z3 = t_CurrentDepth.Load( int3( clamp( basePx + int2( 7, 7 ), vpMin, vpMax ), 0 ) );
#if ID_REVERSED_Z
	const float farDeviceZ = min( min( z0, z1 ), min( z2, z3 ) );
	if( fragment.position.z < farDeviceZ )
	{
		discard;
	}
#else
	const float farDeviceZ = max( max( z0, z1 ), max( z2, z3 ) );
	if( fragment.position.z > farDeviceZ )
	{
		discard;
	}
#endif

	float rawAlpha;
	float4 color = AvboitSampleStageTexture( t_BaseColor, s_Material, uv, uvDdx, uvDdy, fragment.framePack, draw, fragment.color, rawAlpha );
	clip( rawAlpha - draw.alphaTestParms.x );

	if( draw.softStageParms.y > 0.0 )
	{
		const float f = AvboitSoftParticleFade( fragment.viewZ, farDeviceZ, draw.softStageParms.y );
		if( draw.softStageParms.z < 0.5 || draw.softStageParms.z > 2.5 )
		{
			color.a *= f;
		}
	}

	const float alpha = saturate( color.a );
	if( alpha <= 1e-4 )
	{
		return;
	}

	const float tau = -log( max( 1.0 - alpha, 1e-4 ) );
	const uint qTau = uint( clamp( round( tau * AVBOIT_EXTINCTION_SCALE ), 1.0, 65535.0 ) );

	const int2 clampedTile = clamp( tile, int2( 0, 0 ), int2( g_AvboitView.gridParms.xy ) - 1 );
	const int slice = clamp( int( floor( AvboitSliceOf( fragment.viewZ ) ) ), 0, int( g_AvboitView.gridParms.z ) - 1 );

	InterlockedAdd( u_Extinction[ uint3( uint2( clampedTile ), uint( slice ) ) ], qTau );
}
