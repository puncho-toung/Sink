// avboit_composite.ps.hlsl - Wave 4D ( AVBOIT ) Pass 4:
// Depthless composite of accumulated particle OIT color/weight/glow onto hdrFBO / msaaFBO
// with optional half-res depth-aware bilateral upsample and full-res per-sample MSAA SV_Coverage cutout.

#define AVBOIT_NO_DRAW_BINDINGS
#define AVBOIT_CUSTOM_VIEW_CB
#include "builtin/oit/avboit_common.inc.hlsl"

// *INDENT-OFF*
struct AvboitCompositeCB
{
	int2	viewOrigin;
	int		sampleCount;
	int		debugMode;
	float2	uvScale;
	float	hasAccumGlow;
	float	hasTransmittance;
	float2	invViewSize;
	uint2	viewGridSize;
	float2	uvClampMin;
	float2	uvClampMax;
	uint2	accumSize;
	uint	isHalfRes;
	uint	pad0;
};
VK_PUSH_CONSTANT ConstantBuffer<AvboitCompositeCB> pcComp : register( b0 );

Texture2D<float4>	t_AccumColor	: register( t0 );
Texture2D<float>	t_AccumWeight	: register( t1 );
Texture3D<float>	t_Transmittance	: register( t2 );
Texture3D<uint>		t_Extinction	: register( t3 );
#if defined( USE_GLOW ) && USE_GLOW
Texture2D<float4>	t_AccumGlow		: register( t4 );
#endif
Texture2D<float>	t_AccumDepth	: register( t5 );
#if defined( USE_MSAA_DEPTH ) && USE_MSAA_DEPTH
Texture2DMS<float>	t_MsaaDepth		: register( t6 );
#else
Texture2D<float>	t_CurrentDepth	: register( t6 );
#endif
SamplerState		s_LinearClamp	: register( s0 );

struct PS_OUT
{
	float4 color : SV_Target0;
#if defined( USE_GLOW ) && USE_GLOW
	float4 glow  : SV_Target1;
#endif
#if defined( USE_MSAA_DEPTH ) && USE_MSAA_DEPTH
	uint coverage : SV_Coverage;
#endif
};
// *INDENT-ON*

float3 AvboitHeatColor( float t )
{
	const float x = saturate( t );
	const float r = saturate( x * 2.0 - 0.5 );
	const float g = saturate( 1.5 - abs( x * 2.0 - 1.0 ) * 1.5 );
	const float b = saturate( 1.0 - x * 2.0 );
	return float3( r, g, b );
}

bool AvboitHasParticleDepth( float d )
{
#if ID_REVERSED_Z
	return d > 0.0;
#else
	return d < 1.0;
#endif
}

bool AvboitDepthInFrontOrEqual( float particleZ, float sceneZ )
{
#if ID_REVERSED_Z
	return particleZ >= sceneZ;
#else
	return particleZ <= sceneZ;
#endif
}

bool AvboitSceneStrictlyInFront( float sceneZ, float particleZ )
{
#if ID_REVERSED_Z
	return sceneZ > particleZ;
#else
	return sceneZ < particleZ;
#endif
}

void main( in float4 position : SV_Position, out PS_OUT result )
{
	const int2 px = int2( position.xy );
	const int2 accumMax = max( int2( pcComp.accumSize ) - 1, int2( 0, 0 ) );

#if defined( USE_MSAA_DEPTH ) && USE_MSAA_DEPTH
	const uint fullMask = ( 1u << uint( clamp( pcComp.sampleCount, 1, 8 ) ) ) - 1u;
#endif

	if( pcComp.debugMode == 1 )
	{
		const float2 viewUV = ( position.xy - float2( pcComp.viewOrigin ) ) * pcComp.invViewSize;
		const float2 uv = clamp( viewUV * pcComp.uvScale, pcComp.uvClampMin, pcComp.uvClampMax );
		const float T_vox = ( pcComp.hasTransmittance > 0.5 )
							? t_Transmittance.SampleLevel( s_LinearClamp, float3( uv, ( float( AVBOIT_SLICES ) - 0.5 ) / float( AVBOIT_SLICES ) ), 0.0 )
							: 1.0;
		const float3 tint = ( T_vox < 0.999 ) ? float3( T_vox * 0.5, T_vox, T_vox ) : float3( T_vox, T_vox, T_vox );
		result.color = float4( tint, 0.0 );
#if defined( USE_GLOW ) && USE_GLOW
		result.glow = float4( 0.0, 0.0, 0.0, 1.0 );
#endif
#if defined( USE_MSAA_DEPTH ) && USE_MSAA_DEPTH
		result.coverage = fullMask;
#endif
		return;
	}
	if( pcComp.debugMode == 2 )
	{
		const int2 tile = clamp( ( px - pcComp.viewOrigin ) >> 3, int2( 0, 0 ), int2( pcComp.viewGridSize ) - 1 );
		uint occCount = 0u;
		for( uint k = 0u; k < AVBOIT_SLICES; ++k )
		{
			if( t_Extinction.Load( int4( tile, int( k ), 0 ) ) > 0u )
			{
				occCount++;
			}
		}
		const float3 col = ( occCount > 0u ) ? AvboitHeatColor( float( occCount ) / 8.0 ) : float3( 0.02, 0.02, 0.04 );
		result.color = float4( col, 0.0 );
#if defined( USE_GLOW ) && USE_GLOW
		result.glow = float4( 0.0, 0.0, 0.0, 1.0 );
#endif
#if defined( USE_MSAA_DEPTH ) && USE_MSAA_DEPTH
		result.coverage = fullMask;
#endif
		return;
	}

	float3 outColor = float3( 0.0, 0.0, 0.0 );
	float T_pixel = 1.0;
	float2 outGlow = float2( 0.0, 0.0 );
	bool hasParticle = false;
#if defined( USE_MSAA_DEPTH ) && USE_MSAA_DEPTH
	uint covMask = 0u;
#endif

	if( pcComp.isHalfRes == 0u )
	{
		const int2 accumPx = clamp( px - pcComp.viewOrigin, int2( 0, 0 ), accumMax );
#if defined( USE_MSAA_DEPTH ) && USE_MSAA_DEPTH
		const float partDepth = t_AccumDepth.Load( int3( accumPx, 0 ) );
		hasParticle = AvboitHasParticleDepth( partDepth );
		if( !hasParticle )
		{
			if( pcComp.debugMode == 0 )
			{
				discard;
			}
		}
		else
		{
			const int n = clamp( pcComp.sampleCount, 1, 8 );
			[loop]
			for( int s = 0; s < n; ++s )
			{
				const float msaaZ = t_MsaaDepth.Load( px, s );
				if( AvboitDepthInFrontOrEqual( partDepth, msaaZ ) )
				{
					covMask |= ( 1u << uint( s ) );
				}
			}
			if( covMask == 0u && pcComp.debugMode == 0 )
			{
				discard;
			}
		}
		result.coverage = ( pcComp.debugMode == 0 ) ? covMask : fullMask;
#endif

		const float4 accum = t_AccumColor.Load( int3( accumPx, 0 ) );
		const float accumWeight = t_AccumWeight.Load( int3( accumPx, 0 ) );
		T_pixel = saturate( accum.a );
		const float cov = 1.0 - T_pixel;
		const float norm = ( accumWeight > 1e-5 ) ? ( cov / accumWeight ) : 1.0;
		outColor = accum.rgb * norm;
#if defined( USE_GLOW ) && USE_GLOW
		if( pcComp.hasAccumGlow > 0.5 )
		{
			outGlow = t_AccumGlow.Load( int3( accumPx, 0 ) ).rg * norm;
		}
#endif
#if !defined( USE_MSAA_DEPTH ) || !USE_MSAA_DEPTH
		if( pcComp.debugMode == 0 && T_pixel >= ( 1.0 - 1e-5 ) && max( accum.r, max( accum.g, accum.b ) ) <= 1e-6 )
		{
			discard;
		}
#endif
	}
	else
	{
		const float2 hCoord = ( position.xy - float2( pcComp.viewOrigin ) ) * 0.5 - 0.5;
		const int2 h0 = int2( floor( hCoord ) );
		const float2 f = saturate( hCoord - float2( h0 ) );

		const int2 c[4] =
		{
			clamp( h0 + int2( 0, 0 ), int2( 0, 0 ), accumMax ),
			clamp( h0 + int2( 1, 0 ), int2( 0, 0 ), accumMax ),
			clamp( h0 + int2( 0, 1 ), int2( 0, 0 ), accumMax ),
			clamp( h0 + int2( 1, 1 ), int2( 0, 0 ), accumMax )
		};
		const float bw[4] =
		{
			( 1.0 - f.x ) * ( 1.0 - f.y ),
			f.x * ( 1.0 - f.y ),
			( 1.0 - f.x ) * f.y,
			f.x * f.y
		};

#if defined( USE_MSAA_DEPTH ) && USE_MSAA_DEPTH
		const int n = clamp( pcComp.sampleCount, 1, 8 );
		float msaaZ[8];
	#if ID_REVERSED_Z
		float sceneFarZ = 1.0;
	#else
		float sceneFarZ = 0.0;
	#endif
		[loop]
		for( int s = 0; s < n; ++s )
		{
			const float z = t_MsaaDepth.Load( px, s );
			msaaZ[s] = z;
		#if ID_REVERSED_Z
			sceneFarZ = min( sceneFarZ, z );
		#else
			sceneFarZ = max( sceneFarZ, z );
		#endif
		}
#else
		const float sceneFarZ = t_CurrentDepth.Load( int3( px, 0 ) );
#endif

	#if ID_REVERSED_Z
		float partDepth = 0.0;
	#else
		float partDepth = 1.0;
	#endif
		float3 sumC = float3( 0.0, 0.0, 0.0 );
		float sumT = 0.0;
		float2 sumG = float2( 0.0, 0.0 );
		float wSum = 0.0;
		uint emptyMask = 0u;

		[unroll]
		for( int k = 0; k < 4; ++k )
		{
			const float d_k = t_AccumDepth.Load( int3( c[k], 0 ) );
			if( AvboitHasParticleDepth( d_k ) )
			{
				if( AvboitDepthInFrontOrEqual( d_k, sceneFarZ ) )
				{
					const float4 accC = t_AccumColor.Load( int3( c[k], 0 ) );
					const float accW = t_AccumWeight.Load( int3( c[k], 0 ) );
					const float T_k = saturate( accC.a );
					const float norm_k = ( accW > 1e-5 ) ? ( ( 1.0 - T_k ) / accW ) : 1.0;
					sumC += bw[k] * ( accC.rgb * norm_k );
					sumT += bw[k] * T_k;
				#if defined( USE_GLOW ) && USE_GLOW
					if( pcComp.hasAccumGlow > 0.5 )
					{
						sumG += bw[k] * ( t_AccumGlow.Load( int3( c[k], 0 ) ).rg * norm_k );
					}
				#endif
					wSum += bw[k];
					hasParticle = true;
				#if ID_REVERSED_Z
					partDepth = max( partDepth, d_k );
				#else
					partDepth = min( partDepth, d_k );
				#endif
				}
			}
			else
			{
				emptyMask |= ( 1u << uint( k ) );
			}
		}

		// Distinguish genuinely empty air corners from foreground-occluded half-res cells
		if( hasParticle && emptyMask != 0u )
		{
			const int2 vpMin = pcComp.viewOrigin;
			const int2 vpMax = vpMin + int2( pcComp.invViewSize.x > 0.0 ? round( 1.0 / pcComp.invViewSize ) : float2( accumMax + 1 ) * 2.0 ) - 1;
			[unroll]
			for( int k = 0; k < 4; ++k )
			{
				if( ( emptyMask & ( 1u << uint( k ) ) ) != 0u )
				{
					const int2 p = clamp( vpMin + c[k] * 2, vpMin, vpMax );
				#if defined( USE_MSAA_DEPTH ) && USE_MSAA_DEPTH
					const float zEmpty = t_MsaaDepth.Load( p, 0 );
				#else
					const float zEmpty = t_CurrentDepth.Load( int3( p, 0 ) );
				#endif
					if( !AvboitSceneStrictlyInFront( zEmpty, partDepth ) )
					{
						sumT += bw[k];
						wSum += bw[k];
					}
				}
			}
		}

		if( !hasParticle || wSum <= 1e-5 )
		{
			if( pcComp.debugMode == 0 )
			{
				discard;
			}
			outColor = float3( 0.0, 0.0, 0.0 );
			T_pixel = 1.0;
			outGlow = float2( 0.0, 0.0 );
			hasParticle = false;
		#if defined( USE_MSAA_DEPTH ) && USE_MSAA_DEPTH
			covMask = 0u;
			result.coverage = fullMask;
		#endif
		}
		else
		{
			const float invW = 1.0 / wSum;
			outColor = sumC * invW;
			T_pixel = saturate( sumT * invW );
			outGlow = sumG * invW;
		#if defined( USE_MSAA_DEPTH ) && USE_MSAA_DEPTH
			[loop]
			for( int s = 0; s < n; ++s )
			{
				if( AvboitDepthInFrontOrEqual( partDepth, msaaZ[s] ) )
				{
					covMask |= ( 1u << uint( s ) );
				}
			}
			if( covMask == 0u && pcComp.debugMode == 0 )
			{
				discard;
			}
			result.coverage = ( pcComp.debugMode == 0 ) ? covMask : fullMask;
		#endif
		}
	}

	if( pcComp.debugMode == 3 )
	{
		result.color = float4( outColor, 0.0 );
#if defined( USE_GLOW ) && USE_GLOW
		result.glow = float4( 0.0, 0.0, 0.0, 1.0 );
#endif
		return;
	}
	if( pcComp.debugMode == 4 )
	{
		const float cov = 1.0 - T_pixel;
		float3 col = float3( cov, cov, cov );
#if defined( USE_MSAA_DEPTH ) && USE_MSAA_DEPTH
		if( hasParticle && covMask != fullMask )
		{
			col = float3( 1.0, 0.0, 1.0 );
		}
#endif
		result.color = float4( col, 0.0 );
#if defined( USE_GLOW ) && USE_GLOW
		result.glow = float4( 0.0, 0.0, 0.0, 1.0 );
#endif
		return;
	}

	result.color = float4( outColor, T_pixel );

#if defined( USE_GLOW ) && USE_GLOW
	result.glow = float4( outGlow, 0.0, T_pixel );
#endif
}
