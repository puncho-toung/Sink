/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 Robert Beckebans

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

===========================================================================
*/

#ifndef FLOWMAP_INC_HLSL
#define FLOWMAP_INC_HLSL

// WP-RR10: Dual-Phase Valve/L4D2-style FLOWMAP Advection + Eddy/Rapid Normal Scaling
// + Dual-Regime Floating/Submerged Sludge.
//
// Shared by:
//   - refract.ps.hlsl (Set 1 t5/t6/t7, reusing s_MaterialWrap s0)
//   - ssr_gbuffer.ps.hlsl & forward.ps.hlsl under USE_FLOWMAP=1 (Set 1 t30/t31/t32, reusing s_Material s0)
//
// Uses explicit SampleGrad with pre-advection ddx/ddy derivatives so per-cycle pseudorandom
// UV jitter (+ floor(T) * float2(0.311, 0.173)) and phase wraps never introduce quad-derivative
// mip seams across flowNoise boundaries.

struct FlowAdvectResult
{
	float3	normalTS;
	float4	advectedBump;		// blended advected raw normal-map sample (carries normal variance for SpecularAA / NormalVariance)
	float	flowMagSq;
	float4	sludgeColor;		// rgb = linear sludge albedo, a = raw sludge density [0..1]
	float	submerged;			// saturate( sludge.a * 2.0 )
	float	floating;			// smoothstep( 0.5, 0.7, sludge.a )
	float	sludgeRoughness;
};

float2 FlowDecodeNormalXY( float4 bumpSample )
{
#if defined( USE_NORMAL_FMT_RGB8 )
	return bumpSample.rg * 2.0 - 1.0;
#else
	return bumpSample.wy * 2.0 - 1.0;
#endif
}

float3 FlowDecodeSludgeRGB( float4 raw, bool isLinearBC7, bool isYCoCg )
{
	if( isLinearBC7 )
	{
		return raw.rgb;
	}
	if( isYCoCg )
	{
		return sRGBToLinearRGB( ConvertYCoCgToRGB( raw ) );
	}
	return sRGBToLinearRGB( raw.rgb );
}

FlowAdvectResult FlowEvaluateSurface(
	Texture2D texFlowMap,
	Texture2D texFlowNoise,
	Texture2D texSludgeMap,
	Texture2D texNormal,
	SamplerState sampWrap,
	float2 baseUV,
	float2 normalUV,
	float3 viewTS,
	float timeSec,
	float4 flowParams,		// ( speed, interval >= 0.05, uvScale, bumpScale )
	float4 sludgeParams,	// ( scale, parallax, flowMult, roughness )
	bool hasSludge,
	bool sludgeIsLinearBC7,
	bool sludgeIsYCoCg )
{
	FlowAdvectResult outRes;

	const float2 flowRaw = texFlowMap.Sample( sampWrap, baseUV ).rg;
	const float2 flowUnscaled = flowRaw * 2.0 - 1.0;
	// Compute flow magnitude from the raw unscaled flow vector BEFORE multiplying by speed (default 0.15)
	// so eddyScale does not crush water normals down to ~12%.
	const float flowMagSq = dot( flowUnscaled, flowUnscaled );
	const float2 flow = flowUnscaled * flowParams.x;

	// Tileable phase-decorrelation noise breaks visible half-cycle pulsing waves
	const float noise = texFlowNoise.Sample( sampWrap, baseUV * 0.5 ).r;

	const float invInterval = 1.0 / max( flowParams.y, 0.05 );
	const float T0 = timeSec * invInterval + noise;
	const float T1 = T0 + 0.5;
	const float p0 = frac( T0 );
	const float p1 = frac( T1 );

	// Per-cycle pseudorandom UV offset prevents visible repeating texture patterns at stagnant/slow spots
	const float2 jitter0 = frac( floor( T0 ) * float2( 0.311, 0.173 ) );
	const float2 jitter1 = frac( floor( T1 ) * float2( 0.311, 0.173 ) );

	// Seamless triangle blend weight: 1.0 when p0 wraps (0 or 1), 0.0 when p1 wraps (p0 == 0.5)
	const float blendW = abs( 2.0 * p0 - 1.0 );

	const float uvScale = max( flowParams.z, 0.01 );
	const float2 scaledNormalUV = normalUV * uvScale;
	const float2 nDx = ddx( scaledNormalUV );
	const float2 nDy = ddy( scaledNormalUV );

	const float2 uv0 = scaledNormalUV - flow * p0 + jitter0;
	const float2 uv1 = scaledNormalUV - flow * p1 + jitter1;

	const float4 bumpSample0 = texNormal.SampleGrad( sampWrap, uv0, nDx, nDy );
	const float4 bumpSample1 = texNormal.SampleGrad( sampWrap, uv1, nDx, nDy );
	const float2 nXY0 = FlowDecodeNormalXY( bumpSample0 );
	const float2 nXY1 = FlowDecodeNormalXY( bumpSample1 );
	outRes.advectedBump = lerp( bumpSample0, bumpSample1, blendW );

	// Eddy / rapid normal scaling: calm eddies flatten softly, rapids intensify turbulence
	const float eddyScale = ( flowMagSq + 0.1 ) * max( flowParams.w, 0.0 );
	float2 nXY = lerp( nXY0, nXY1, blendW ) * eddyScale;
	const float xyLen2 = dot( nXY, nXY );
	if( xyLen2 > 0.96 )
	{
		nXY *= rsqrt( xyLen2 ) * sqrt( 0.96 );
	}
	outRes.normalTS = normalize( float3( nXY, sqrt( max( 1.0 - dot( nXY, nXY ), 1e-4 ) ) ) );
	outRes.flowMagSq = flowMagSq;

	outRes.sludgeColor = float4( 0.0, 0.0, 0.0, 0.0 );
	outRes.submerged = 0.0;
	outRes.floating = 0.0;
	outRes.sludgeRoughness = clamp( sludgeParams.w, 0.04, 1.0 );

	// Hoist sludge UV derivatives outside the branch to guarantee zero compiler gradient-in-branch warnings
	const float sScale = max( sludgeParams.x, 0.01 );
	const float2 sludgeBaseUV = baseUV * sScale;
	const float2 sDx = ddx( sludgeBaseUV );
	const float2 sDy = ddy( sludgeBaseUV );

	[branch]
	if( hasSludge )
	{
		// Gentle tangent-space parallax so submerged sludge recesses visually below the water meniscus
		const float2 parallaxOff = ( viewTS.xy / max( abs( viewTS.z ), 0.35 ) ) * sludgeParams.y;
		const float2 sFlow = flow * sludgeParams.z;
		const float2 sUV0 = sludgeBaseUV - parallaxOff - sFlow * p0 + jitter0;
		const float2 sUV1 = sludgeBaseUV - parallaxOff - sFlow * p1 + jitter1;

		const float4 sRaw0 = texSludgeMap.SampleGrad( sampWrap, sUV0, sDx, sDy );
		const float4 sRaw1 = texSludgeMap.SampleGrad( sampWrap, sUV1, sDx, sDy );
		const float3 sRGB0 = FlowDecodeSludgeRGB( sRaw0, sludgeIsLinearBC7, sludgeIsYCoCg );
		const float3 sRGB1 = FlowDecodeSludgeRGB( sRaw1, sludgeIsLinearBC7, sludgeIsYCoCg );
		const float3 sRGB = lerp( sRGB0, sRGB1, blendW );
		// YCoCg-DXT5 stores luminance Y in .a (no alpha channel); never misread luminance as sludge density.
		const float sA = sludgeIsYCoCg ? 0.0 : lerp( sRaw0.a, sRaw1.a, blendW );

		outRes.sludgeColor = float4( sRGB, sA );
		outRes.submerged = saturate( sA * 2.0 );
		outRes.floating = smoothstep( 0.5, 0.7, sA );
	}

	return outRes;
}

#endif // FLOWMAP_INC_HLSL
