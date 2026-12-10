// lightfroxel.inc.hlsl - Track L (WP-L1 + WP-L2): Light Froxel Media Shadow Volumes
// Shared transmittance lookup and projection helpers for Forward+, interactionSM,
// volumetric froxel injection, and the light_froxel_fill compute pass.

#ifndef LIGHTFROXEL_INC_HLSL
#define LIGHTFROXEL_INC_HLSL

static const uint LF_KIND_NONE			= 0u;
static const uint LF_KIND_SPOT_PROJ		= 1u;
static const uint LF_KIND_SPOT_EMITTER	= 2u;
static const uint LF_KIND_POINT			= 3u;
static const uint LF_KIND_SUN			= 4u;

static const uint LFR_DIRTY				= 1u;	// bit 0: cut/moved/new -> clip froxel_inject history
static const uint LFR_TEMPORAL_VALID	= 2u;	// bit 1: prior atlas slot holds valid history for this row

static const float LF_ATLAS_SLICES		= 32.0;
static const uint  LF_ROW_STRIDE		= 8u;

float LF_SanitizeTransmittance( float t )
{
	return ( t >= 0.0 ) ? min( t, 1.0 ) : 1.0;
}

float LF_DepthToZNorm( float d, float nearZ, float invLogDenom, float knee )
{
	return saturate( log( 1.0 + max( d - nearZ, 0.0 ) / max( knee, 1e-3 ) ) * invLogDenom );
}

float LF_ZNormToDepth( float zNorm, float nearZ, float logDenom, float knee )
{
	return nearZ + knee * ( exp( saturate( zNorm ) * logDenom ) - 1.0 );
}

float2 LF_TileUV( float2 uvLocal, float4 atlasRect, float invTileW, float uOffset )
{
	const float halfTex = 0.5 * invTileW;
	const float2 clamped = clamp( uvLocal, halfTex, 1.0 - halfTex );
	return float2( atlasRect.x + clamped.x * atlasRect.z + uOffset, atlasRect.y + clamped.y * atlasRect.w );
}

float LF_TransmittanceEx(
	StructuredBuffer<float4> rows,
	Texture3D<float> atlas,
	SamplerState samp,
	uint row1Based,
	float3 posRel,
	out bool outDirty )
{
	outDirty = false;
	if( row1Based == 0u )
	{
		return 1.0;
	}

	const uint baseIdx = ( row1Based - 1u ) * LF_ROW_STRIDE;
	const float4 r0 = rows[ baseIdx + 0u ];
	const float4 r1 = rows[ baseIdx + 1u ];
	const float4 r2 = rows[ baseIdx + 2u ];
	const float4 r3 = rows[ baseIdx + 3u ];
	const float4 r4 = rows[ baseIdx + 4u ];
	const float4 r5 = rows[ baseIdx + 5u ];
	const float4 r6 = rows[ baseIdx + 6u ];
	const float4 r7 = rows[ baseIdx + 7u ];

	const uint kind = uint( r6.x + 0.5 );
	const uint flags = uint( r6.y + 0.5 );
	outDirty = ( flags & LFR_DIRTY ) != 0u;

	if( kind == LF_KIND_SPOT_PROJ )
	{
		const float q = dot( r2.xyz, posRel ) + r2.w;
		if( q <= max( r3.w, 1e-3 ) )
		{
			return 1.0;
		}
		const float invQ = 1.0 / q;
		const float u = ( dot( r0.xyz, posRel ) + r0.w ) * invQ;
		const float v = ( dot( r1.xyz, posRel ) + r1.w ) * invQ;
		if( u <= 0.0 || u >= 1.0 || v <= 0.0 || v >= 1.0 )
		{
			return 1.0;
		}
		const float zNorm = LF_DepthToZNorm( q, r3.w, r4.y, r4.z );
		const float2 tileUV = LF_TileUV( float2( u, v ), r5, r4.w, 0.0 );
		const float3 uvw = float3( tileUV.x, tileUV.y, ( zNorm * ( LF_ATLAS_SLICES - 1.0 ) + 0.5 ) * r7.w );
		return LF_SanitizeTransmittance( atlas.SampleLevel( samp, uvw, 0.0 ) );
	}

	if( kind == LF_KIND_SPOT_EMITTER )
	{
		const float3 toP = posRel - r3.xyz;
		const float q = dot( toP, r2.xyz );
		if( q <= max( r3.w, 1e-3 ) )
		{
			return 1.0;
		}
		const float invQ = 1.0 / q;
		const float u = 0.5 + dot( toP, r0.xyz ) * invQ;
		const float v = 0.5 + dot( toP, r1.xyz ) * invQ;
		if( u <= 0.0 || u >= 1.0 || v <= 0.0 || v >= 1.0 )
		{
			return 1.0;
		}
		const float zNorm = LF_DepthToZNorm( q, r3.w, r4.y, r4.z );
		const float2 tileUV = LF_TileUV( float2( u, v ), r5, r4.w, 0.0 );
		const float3 uvw = float3( tileUV.x, tileUV.y, ( zNorm * ( LF_ATLAS_SLICES - 1.0 ) + 0.5 ) * r7.w );
		return LF_SanitizeTransmittance( atlas.SampleLevel( samp, uvw, 0.0 ) );
	}

	if( kind == LF_KIND_POINT )
	{
		const float3 toP = posRel - r3.xyz;
		const float d = length( toP );
		if( d <= max( r3.w, 1e-3 ) )
		{
			return 1.0;
		}
		const float3 dir = toP / d;
		const bool isBack = ( dir.z < 0.0 );
		const float2 p = dir.xy / ( 1.0 + abs( dir.z ) );
		const float seamScale = ( r6.w - 2.0 ) * r4.w;
		const float2 uvLocal = saturate( p * ( 0.5 * seamScale ) + 0.5 );
		const float zNorm = LF_DepthToZNorm( d, r3.w, r4.y, r4.z );
		const float2 tileUV = LF_TileUV( uvLocal, r5, r4.w, isBack ? r7.x : 0.0 );
		const float3 uvw = float3( tileUV.x, tileUV.y, ( zNorm * ( LF_ATLAS_SLICES - 1.0 ) + 0.5 ) * r7.w );
		return LF_SanitizeTransmittance( atlas.SampleLevel( samp, uvw, 0.0 ) );
	}

	if( kind == LF_KIND_SUN )
	{
		const float3 rel = posRel - r3.xyz;
		const float u = 0.5 + dot( rel, r0.xyz );
		const float v = 0.5 + dot( rel, r1.xyz );
		const float d = dot( rel, r2.xyz );
		const float zNorm = d * r4.y;
		const float edgeXY = min( min( u, 1.0 - u ), min( v, 1.0 - v ) );
		if( edgeXY <= 0.0 || d <= 0.0 || zNorm >= 1.0 )
		{
			return 1.0;
		}
		const float fade = smoothstep( 0.0, 0.1, min( edgeXY, 1.0 - zNorm ) );
		const float2 tileUV = LF_TileUV( float2( u, v ), r5, r4.w, 0.0 );
		const float3 uvw = float3( tileUV.x, tileUV.y, ( saturate( zNorm ) * ( LF_ATLAS_SLICES - 1.0 ) + 0.5 ) * r7.w );
		const float texT = LF_SanitizeTransmittance( atlas.SampleLevel( samp, uvw, 0.0 ) );
		return lerp( 1.0, texT, fade );
	}

	return 1.0;
}

float LF_Transmittance(
	StructuredBuffer<float4> rows,
	Texture3D<float> atlas,
	SamplerState samp,
	uint row1Based,
	float3 posRel )
{
	bool unusedDirty;
	return LF_TransmittanceEx( rows, atlas, samp, row1Based, posRel, unusedDirty );
}

#endif // LIGHTFROXEL_INC_HLSL
