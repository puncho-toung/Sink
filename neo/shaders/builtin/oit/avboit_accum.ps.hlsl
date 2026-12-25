// avboit_accum.ps.hlsl - Wave 4D ( AVBOIT ) Pass 3 & Pass 4b:
// AVBOIT_ADDITIVE=0: 1x order-independent alpha accumulation into m_AccumColor / m_AccumWeight / optional m_AccumGlow / optional m_AccumDepth.
// AVBOIT_ADDITIVE=1: 1x additive particle pass directly into hdrFBO/msaaFBO (with optional glow) attenuated by 3D smoke transmittance.

#include "builtin/oit/avboit_common.inc.hlsl"

#if defined( USE_FROXEL_FOG ) && USE_FROXEL_FOG
#define FROXEL_FOG_SET 0
#include "froxel_fog.inc.hlsl"
#endif

// *INDENT-OFF*
Texture2D			t_BaseColor		: register( t1 );
Texture2D<float>	t_CurrentDepth	: register( t2 );
Texture3D<float>	t_Transmittance	: register( t3 );
SamplerState		s_Material		: register( s0 );
SamplerState		s_LinearClamp	: register( s1 );

struct PS_IN
{
	float4 position		: SV_Position;
	float3 texcoord0	: TEXCOORD0_centroid;
	float4 color		: COLOR0;
	float  viewZ		: TEXCOORD1;
};

struct PS_OUT
{
#if AVBOIT_ADDITIVE
	float4 color : SV_Target0;
#if defined( USE_GLOW ) && USE_GLOW
	float4 glow  : SV_Target1;
#endif
#else
	float4 color  : SV_Target0;
	float  weight : SV_Target1;
#if defined( USE_GLOW ) && USE_GLOW && defined( USE_MSAA_DEPTH ) && USE_MSAA_DEPTH
	float2 glow   : SV_Target2;
	float  depth  : SV_Target3;
#elif defined( USE_GLOW ) && USE_GLOW
	float2 glow   : SV_Target2;
#elif defined( USE_MSAA_DEPTH ) && USE_MSAA_DEPTH
	float  depth  : SV_Target2;
#endif
#endif
};
// *INDENT-ON*

void main( PS_IN fragment, out PS_OUT result )
{
	const AvboitDrawData draw = t_Draws[ pcAvboit.drawIndex ];
	const int2 vpMin = g_AvboitView.viewOriginSize.xy;
	const int2 vpMax = vpMin + g_AvboitView.viewOriginSize.zw - 1;
#if AVBOIT_ADDITIVE
	const float2 fullPos = fragment.position.xy;
	const int2 fullPx = int2( fullPos );
#else
	const float2 fullPos = float2( vpMin ) + fragment.position.xy * g_AvboitView.accumToView.xy;
	const int2 fullPx = clamp( int2( fullPos ), vpMin, vpMax );
#endif

	// Compute UV and screen-space gradients before conditional depth discard (Vulkan 1.2 OpKill terminates helper lanes)
	float2 uv = fragment.texcoord0.xy;
	if( g_AvboitView.psxDistortions.z > 0.0 )
	{
		uv /= fragment.texcoord0.z;
	}
	const float2 uvDdx = ddx( uv );
	const float2 uvDdy = ddy( uv );

#if !AVBOIT_ADDITIVE && ( !defined( USE_MSAA_DEPTH ) || !USE_MSAA_DEPTH )
	const float sceneDeviceZ = t_CurrentDepth.Load( int3( fullPx, 0 ) );
	#if ID_REVERSED_Z
	if( fragment.position.z < sceneDeviceZ )
	{
		discard;
	}
	#else
	if( fragment.position.z > sceneDeviceZ )
	{
		discard;
	}
	#endif
#endif

	const float4 texel = t_BaseColor.SampleGrad( s_Material, uv, uvDdx, uvDdy );
	const float rawAlpha = texel.a * fragment.color.a;
	clip( rawAlpha - draw.alphaTestParms.x );
	const uint sFlags = uint( draw.miscParms.z + 0.5 );
	float4 color;
	if( ( sFlags & 16u ) != 0u )
	{
		const float3 baseLinear = ( ( sFlags & 8u ) != 0u ) ? texel.rgb : sRGBToLinearRGB( texel.rgb );
		color = float4( baseLinear * fragment.color.rgb, saturate( rawAlpha ) );
	}
	else if( ( sFlags & 8u ) != 0u )
	{
		color = float4( saturate( texel.rgb * fragment.color.rgb ), saturate( rawAlpha ) );
	}
	else
	{
		color = sRGBAToLinearRGBA( texel * fragment.color );
	}

	if( draw.softStageParms.y > 0.0 )
	{
#if AVBOIT_ADDITIVE
		const float softDeviceZ = t_CurrentDepth.Load( int3( fullPx, 0 ) );
#else
		float softDeviceZ;
		if( g_AvboitView.accumToView.z > 0.5 )
		{
			const int2 basePx = vpMin + int2( fragment.position.xy ) * 2;
			const float z0 = t_CurrentDepth.Load( int3( clamp( basePx + int2( 0, 0 ), vpMin, vpMax ), 0 ) );
			const float z1 = t_CurrentDepth.Load( int3( clamp( basePx + int2( 1, 0 ), vpMin, vpMax ), 0 ) );
			const float z2 = t_CurrentDepth.Load( int3( clamp( basePx + int2( 0, 1 ), vpMin, vpMax ), 0 ) );
			const float z3 = t_CurrentDepth.Load( int3( clamp( basePx + int2( 1, 1 ), vpMin, vpMax ), 0 ) );
		#if ID_REVERSED_Z
			softDeviceZ = min( min( z0, z1 ), min( z2, z3 ) );
		#else
			softDeviceZ = max( max( z0, z1 ), max( z2, z3 ) );
		#endif
		}
		else
		{
		#if defined( USE_MSAA_DEPTH ) && USE_MSAA_DEPTH
			softDeviceZ = t_CurrentDepth.Load( int3( fullPx, 0 ) );
		#else
			softDeviceZ = sceneDeviceZ;
		#endif
		}
#endif
		const float f = AvboitSoftParticleFade( fragment.viewZ, softDeviceZ, draw.softStageParms.y );
		const float rule = draw.softStageParms.z;
		if( rule < 0.5 )
		{
			color.a *= f;
		}
		else if( rule < 1.5 )
		{
			color.rgb *= f;
		}
		else
		{
			color *= f;
		}
	}

#if !AVBOIT_ADDITIVE
	const bool isPremul = ( draw.miscParms.y > 0.5 );
	const float alpha = saturate( color.a );
	if( alpha <= 1e-4 && ( !isPremul || max( color.r, max( color.g, color.b ) ) <= 1e-5 ) )
	{
		discard;
	}
#endif

#if defined( USE_FROXEL_FOG ) && USE_FROXEL_FOG
	if( draw.miscParms.x >= -0.5 )
	{
		color = FroxelFogTranslucent( color, FroxelFogSamplePixel( fullPos, fragment.viewZ ), draw.miscParms.x );
	}
#endif

	const float2 viewUV = ( fullPos - float2( vpMin ) ) / float2( g_AvboitView.viewOriginSize.zw );
	const float T_vox = AvboitSampleTransmittance( t_Transmittance, s_LinearClamp, viewUV, fragment.viewZ );

#if AVBOIT_ADDITIVE
	if( draw.miscParms.y > 0.5 )
	{
		color.rgb *= color.a;
	}
	color.rgb *= T_vox;
	result.color = float4( color.rgb, 1.0 );
	#if defined( USE_GLOW ) && USE_GLOW
	if( draw.miscParms.w >= -0.5 )
	{
		const float glowPeak = min( max( color.r, max( color.g, color.b ) ), 1024.0 );
		result.glow = float4( glowPeak, glowPeak * exp2( draw.miscParms.w ), 0.0, 1.0 );
	}
	else
	{
		result.glow = float4( 0.0, 0.0, 0.0, 1.0 );
	}
	#endif
#else
	if( !isPremul )
	{
		color.rgb *= alpha;
	}
	result.color = float4( T_vox * color.rgb, alpha );
	result.weight = T_vox * alpha;

	#if defined( USE_GLOW ) && USE_GLOW
	if( draw.miscParms.w >= -0.5 )
	{
		const float glowPeak = min( max( color.r, max( color.g, color.b ) ), 1024.0 );
		result.glow = T_vox * float2( glowPeak, glowPeak * exp2( draw.miscParms.w ) );
	}
	else
	{
		result.glow = float2( 0.0, 0.0 );
	}
	#endif

	#if defined( USE_MSAA_DEPTH ) && USE_MSAA_DEPTH
	result.depth = fragment.position.z;
	#endif
#endif
}
