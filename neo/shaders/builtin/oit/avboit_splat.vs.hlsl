// avboit_splat.vs.hlsl - Wave 4D ( AVBOIT ): shared vertex stage for Pass 1 ( 1/8 splat ),
// Pass 3 ( 1x alpha accumulation ), and Pass 4b ( 1x additive particles ).

#include "builtin/oit/avboit_common.inc.hlsl"

// *INDENT-OFF*
struct VS_IN
{
	float4 position	: POSITION;
	float2 texcoord	: TEXCOORD0;
	float4 normal	: NORMAL;
	float4 tangent	: TANGENT;
	float4 color	: COLOR0;
	float4 color2	: COLOR1;
};

struct VS_OUT
{
	float4 position		: SV_Position;
	float3 texcoord0	: TEXCOORD0_centroid;
	float4 color		: COLOR0;
	float  viewZ		: TEXCOORD1;
	nointerpolation uint framePack : TEXCOORD2;
};
// *INDENT-ON*

void main( VS_IN vertex, out VS_OUT result )
{
	const AvboitDrawData draw = t_Draws[ pcAvboit.drawIndex ];
	const float4 modelPosition = vertex.position;

	float4 clipPos;
	clipPos.x = dot4( modelPosition, draw.mvp[0] );
	clipPos.y = dot4( modelPosition, draw.mvp[1] );
	clipPos.z = dot4( modelPosition, draw.mvp[2] );
	clipPos.w = dot4( modelPosition, draw.mvp[3] );

	// Linear clip-w view depth identical across SPIR-V and DXIL
	result.viewZ = clipPos.w;

	if( g_AvboitView.psxDistortions.x > 0.0 )
	{
		clipPos.xyz = psxVertexJitter( g_AvboitView.psxDistortions, g_AvboitView.projMatrixW, clipPos );
	}

	if( pcAvboit.passMode == 0u )
	{
		clipPos.xy = clipPos.xy * g_AvboitView.splatScaleOffset.xy + g_AvboitView.splatScaleOffset.zw * clipPos.w;
	}
	else if( pcAvboit.passMode == 1u )
	{
		clipPos.xy = clipPos.xy * g_AvboitView.accumScaleOffset.xy + g_AvboitView.accumScaleOffset.zw * clipPos.w;
	}

	result.position = clipPos;

	result.texcoord0.x = dot4( vertex.texcoord.xy, draw.texMatrixS );
	result.texcoord0.y = dot4( vertex.texcoord.xy, draw.texMatrixT );
	result.texcoord0.z = 1.0;

	if( g_AvboitView.psxDistortions.z > 0.0 )
	{
		const float distance = length( draw.localViewOrigin - modelPosition );
		const float warp = psxAffineWarp( distance );
		result.texcoord0.z = warp;
		result.texcoord0.xy *= warp;
	}

	float4 vertexColor = ( swizzleColor( vertex.color ) * draw.vertexColorModulate ) + draw.vertexColorAdd;
	// WP-EMISSIVE (SFX-D2): flag-gated linear vertex color decode (bit 4 of miscParms.z = STAGE_FLAG_LINEAR_COLOR)
	const uint sFlags = uint( draw.miscParms.z + 0.5 );
	if( ( sFlags & 16u ) != 0u )
	{
		vertexColor.rgb = sRGBToLinearRGB( vertexColor.rgb );
	}
	result.color = vertexColor * draw.color;

	// WP-SFX1 Stage 1A: unpack RGBA8_UNORM color2[4] into packed (f0:12, f1:12, blendFrac:8) uint
	const uint4 c2 = uint4( vertex.color2 * 255.0 + 0.5 );
	const uint f0 = c2.x | ( ( c2.y & 0x0Fu ) << 8u );
	const uint f1 = ( c2.y >> 4u ) | ( c2.z << 4u );
	const uint bf = c2.w;
	result.framePack = f0 | ( f1 << 12u ) | ( bf << 24u );
}
