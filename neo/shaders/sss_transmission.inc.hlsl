/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2026 Phillip Melnichenko

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

===========================================================================
*/

#ifndef SSS_TRANSMISSION_INC_HLSL
#define SSS_TRANSMISSION_INC_HLSL

// WP-SSS0/1 + WP-J14 + slot sss shared shading & shadow-chord thickness helpers.
// Keeps register count isolated inside USE_SSS == 1 permutations.

struct sssProfile_t
{
	float4 sigmaTr_g;     // xyz = sigma_tr (1/u), w = anisotropy g
	float4 alpha_sigmaT;  // xyz = single-scatter albedo alpha, w = sigma_t = 1/mfp
	float4 slabA_dMin;    // xyz = d'Eon exitance A(alpha), w = dMin (0.08 u)
	float4 color_mode;    // xyz = artist C, w = 1.0 when active else 0.0
};

void SssDecodeMeta( uint packed, out uint profileId, out bool hasRmaod, out uint dbgMode )
{
	profileId = ( packed >> 8u ) & 0x3Fu;
	hasRmaod = ( ( packed >> 14u ) & 1u ) != 0u;
	dbgMode = ( packed >> 15u ) & 3u;
}

void SssDecodeJ14( float4 slotParms, out int cls, out float str, out float thick )
{
	if( slotParms.z < 0.5 )
	{
		cls = 0;
		str = 0.0;
		thick = 0.0;
		return;
	}
	const float fCls = floor( slotParms.z );
	cls = int( fCls + 0.5 );
	str = saturate( ( slotParms.z - fCls ) * 2.0 );
	thick = max( slotParms.w, 0.0 );
}

// WP-BC7-SLOTS: material_slots.inc.hlsl holds the same body under the same guard ( specSlot sss runs it on spec.g in the
// _ext / _xpom rows, no USE_SSS ), so the two files include in either order without a redefinition
#ifndef SSS_FRONT_SLOT_WRAP_DEFINED
#define SSS_FRONT_SLOT_WRAP_DEFINED
// Form A (SL-4): channel-softened diffuse wrap over lit side, faded cleanly to 0 at lightTS.z <= 0
float3 SssFrontSlotWrap( float3 bumpN, float3 lightTS, float slotAlpha, float strength, float bleed, float ldotN )
{
	const float mask = saturate( slotAlpha ) * saturate( strength );
	if( mask <= 0.0 )
	{
		return float3( ldotN, ldotN, ldotN );
	}
	const float d = saturate( ldotN );
	const float3 w = mask * saturate( bleed ) * saturate( lightTS.z * 8.0 ) * smoothstep( 0.0, 0.20, d ) * float3( 1.0, 0.4, 0.15 );
	return saturate( ( d.xxx + w ) / ( 1.0 + 2.0 * w ) );
}
#endif

// Deterministic 4-tap clamped Load ignoring far clear texels (z >= 0.99999) on Texture2D atlas tiles
float SssSampleShadowDepthBilinear( Texture2D tex, float2 uv, float2 rectOrigin, float2 rectSize, out bool valid )
{
	if( rectSize.x <= 0.0 || rectSize.y <= 0.0 || any( uv < rectOrigin ) || any( uv > rectOrigin + rectSize ) )
	{
		valid = false;
		return 1.0;
	}
	uint texW, texH;
	tex.GetDimensions( texW, texH );
	const float2 fDim = float2( texW, texH );
	const int2 minPx = clamp( int2( floor( rectOrigin * fDim ) ), int2( 0, 0 ), int2( texW - 1u, texH - 1u ) );
	const int2 maxPx = clamp( int2( floor( ( rectOrigin + rectSize ) * fDim ) ) - int2( 1, 1 ), minPx, int2( texW - 1u, texH - 1u ) );
	const float2 pxCoord = clamp( uv * fDim - 0.5, float2( minPx ), float2( maxPx ) );
	const int2 p0 = int2( floor( pxCoord ) );
	const int2 p1 = min( p0 + int2( 1, 1 ), maxPx );
	const float2 f = pxCoord - float2( p0 );

	const float z00 = tex.Load( int3( p0.x, p0.y, 0 ) ).r;
	const float z10 = tex.Load( int3( p1.x, p0.y, 0 ) ).r;
	const float z01 = tex.Load( int3( p0.x, p1.y, 0 ) ).r;
	const float z11 = tex.Load( int3( p1.x, p1.y, 0 ) ).r;

	const float w00 = ( z00 < 0.99999 ) ? ( ( 1.0 - f.x ) * ( 1.0 - f.y ) ) : 0.0;
	const float w10 = ( z10 < 0.99999 ) ? ( f.x * ( 1.0 - f.y ) ) : 0.0;
	const float w01 = ( z01 < 0.99999 ) ? ( ( 1.0 - f.x ) * f.y ) : 0.0;
	const float w11 = ( z11 < 0.99999 ) ? ( f.x * f.y ) : 0.0;
	const float wSum = w00 + w10 + w01 + w11;
	if( wSum <= 1e-6 )
	{
		valid = false;
		return 1.0;
	}
	valid = true;
	return ( z00 * w00 + z10 * w10 + z01 * w01 + z11 * w11 ) / wSum;
}

// Deterministic 4-tap clamped Load ignoring far clear texels (z >= 0.99999) on Texture2DArray shadow maps
float SssSampleShadowDepthArrayBilinear( Texture2DArray<float> tex, float2 uv, int slice, out bool valid )
{
	if( any( uv < 0.0 ) || any( uv > 1.0 ) )
	{
		valid = false;
		return 1.0;
	}
	uint texW, texH, elements;
	tex.GetDimensions( texW, texH, elements );
	const float2 fDim = float2( texW, texH );
	const int2 minPx = int2( 0, 0 );
	const int2 maxPx = int2( texW - 1u, texH - 1u );
	const float2 pxCoord = clamp( uv * fDim - 0.5, float2( minPx ), float2( maxPx ) );
	const int2 p0 = int2( floor( pxCoord ) );
	const int2 p1 = min( p0 + int2( 1, 1 ), maxPx );
	const float2 f = pxCoord - float2( p0 );

	const float z00 = tex.Load( int4( p0.x, p0.y, slice, 0 ) ).r;
	const float z10 = tex.Load( int4( p1.x, p0.y, slice, 0 ) ).r;
	const float z01 = tex.Load( int4( p0.x, p1.y, slice, 0 ) ).r;
	const float z11 = tex.Load( int4( p1.x, p1.y, slice, 0 ) ).r;

	const float w00 = ( z00 < 0.99999 ) ? ( ( 1.0 - f.x ) * ( 1.0 - f.y ) ) : 0.0;
	const float w10 = ( z10 < 0.99999 ) ? ( f.x * ( 1.0 - f.y ) ) : 0.0;
	const float w01 = ( z01 < 0.99999 ) ? ( ( 1.0 - f.x ) * f.y ) : 0.0;
	const float w11 = ( z11 < 0.99999 ) ? ( f.x * f.y ) : 0.0;
	const float wSum = w00 + w10 + w01 + w11;
	if( wSum <= 1e-6 )
	{
		valid = false;
		return 1.0;
	}
	valid = true;
	return ( z00 * w00 + z10 * w10 + z01 * w01 + z11 * w11 ) / wSum;
}

// Forward-Z shadow chord thickness unprojection, invariant to rigid transforms & R_SoftShadowDepthShift
float SssComputeChordThickness( float4 row2, float4 row3, float4 P, float lightDist, float zMap, float softInvShift, bool isParallel, float parallelWorldR2Len = 0.0 )
{
	if( isParallel )
	{
		const float r2Len = ( parallelWorldR2Len > 1e-6 ) ? parallelWorldR2Len : length( row2.xyz );
		if( r2Len < 1e-6 )
		{
			return 1e6;
		}
		const float zRecv = dot( row2, P );
		const float dSigned = ( zRecv - zMap ) / r2Len;
		if( dSigned < -0.25 )
		{
			return 1e6;
		}
		return max( 0.0, dSigned );
	}
	const float w2 = dot( row3.xyz, row3.xyz );
	if( w2 < 1e-10 )
	{
		return 1e6;
	}
	const float invSoft = ( softInvShift > 1e-4 ) ? softInvShift : 1.0;
	const float A = dot( row2.xyz, row3.xyz ) / w2;
	const float B0 = ( row2.w - A * row3.w ) * invSoft;
	const float wRecv = dot( row3, P );
	const float denom = zMap - A;
	if( abs( denom ) < 1e-6 || abs( wRecv ) < 1e-6 )
	{
		return 1e6;
	}
	const float wCaster = B0 / denom;
	const float ratio = wCaster / wRecv;
	if( ratio <= 0.0 )
	{
		return 1e6;
	}
	const float dSigned = lightDist * ( 1.0 - ratio );
	if( dSigned < -0.25 )
	{
		return 1e6;
	}
	return max( 0.0, dSigned );
}

// Kulla-Conty 0+1-scatter slab transmittance with peak-normalized HG phase, strictly <= 1.0 per channel
float3 SssEvalSlabTransmittance( sssProfile_t prof, float dEff, float cosPhase )
{
	const float g = clamp( prof.sigmaTr_g.w, -0.85, 0.85 );
	const float gAbs = abs( g );
	const float oneMinusG = 1.0 - gAbs;
	const float hgDenom = max( 1.0 + g * g - 2.0 * g * cosPhase, oneMinusG * oneMinusG );
	const float hgRatio = ( oneMinusG * oneMinusG ) / hgDenom;
	const float phase01 = saturate( hgRatio * sqrt( hgRatio ) );

	const float T0 = exp( -dEff * prof.alpha_sigmaT.w );
	const float3 Tm = prof.slabA_dMin.xyz * ( 1.0 - T0 ) * exp( -dEff * prof.sigmaTr_g.xyz );
	return saturate( float3( T0, T0, T0 ) * phase01 + Tm );
}

// WP-J14 4-class thin transmission with both lobes scaled by back = saturate(-dot(nRef, lightTS))
float3 SssEvalJ14Term( int cls, float str, float3 nRef, float3 lightTS, float3 viewTS )
{
	float delta = 0.0;
	float p = 3.0;
	float kb = 0.4;
	float kf = 1.0;
	float3 tint = float3( 1.0, 1.0, 1.0 );
	if( cls == 1 )
	{
		delta = 0.2; p = 12.0; kb = 0.3; kf = 1.0;
		tint = float3( 1.0, 0.35, 0.2 );
	}
	else if( cls == 2 )
	{
		delta = 0.4; p = 4.0; kb = 0.75; kf = 0.5;
	}
	else if( cls == 3 )
	{
		delta = 0.3; p = 6.0; kb = 0.75; kf = 0.6;
	}
	const float3 lt = normalize( lightTS + nRef * delta );
	const float fwd = exp2( p * ( dot( viewTS, -lt ) - 1.0 ) );
	const float back = saturate( -dot( nRef, lightTS ) );
	const float T = saturate( saturate( str ) * back * ( kb + kf * fwd ) / ( kb + kf ) );
	return T * tint;
}

#endif // SSS_TRANSMISSION_INC_HLSL
