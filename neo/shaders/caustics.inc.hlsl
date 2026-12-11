#ifndef CAUSTICS_INC_HLSL
#define CAUSTICS_INC_HLSL

// WP-J16 ( Phase 4 Wave 4A ): analytical water caustics evaluated inline via 1-step Jacobian of H1 steerable waves.
#include "builtin/media/steerable_noise.inc.hlsl"

float2 CausticsWaveGrad( float2 q, float2 flowDir, float timeSec )
{
	const float2 perp = float2( -flowDir.y, flowDir.x );
	const float2 drift2 = normalize( perp * 0.65 - flowDir * 0.76 );
	const float2 g1 = SteerablePerlin2D( q + flowDir * ( timeSec * 0.35 ), flowDir, 1.6, 0.0, 17u ).yz;
	const float2 g2 = 0.55 * SteerablePerlin2D( q * 1.45 + drift2 * ( timeSec * 0.28 ), perp, 1.4, 0.0, 53u ).yz * 1.45;
	return g1 + g2;
}

float3 CausticsNorm( float cIn )
{
	// Empirical mean calibration per RGB channel for scalar-advected x1 = q - c * g0 (<= 0.26% error over c in [0.06, 0.34]).
	const float c = clamp( cIn, 0.06, 0.34 );
	const float3 a5 = float3( -1882.08909, -2512.68895, -3091.52267 );
	const float3 a4 = float3(  2254.00050,  2887.31843,  3441.64146 );
	const float3 a3 = float3(  -996.95880, -1222.86539, -1406.23972 );
	const float3 a2 = float3(   193.92813,   226.19219,   248.50793 );
	const float3 a1 = float3(   -14.62620,   -16.04537,   -16.51542 );
	const float3 a0 = float3(     1.37265,     1.38907,     1.37728 );
	return ( ( ( ( a5 * c + a4 ) * c + a3 ) * c + a2 ) * c + a1 ) * c + a0;
}

float3 CausticsEvaluate( recordLight_t L, float3 P, float3 dPdx, float3 dPdy, float causticScale, out int outDebugMode )
{
	const uint slot = ( L.flags & RLF_CAUSTIC_SLOT_MASK ) >> RLF_CAUSTIC_SLOT_SHIFT;
	const shadowRow_t crow = t_ShadowRows[ CAUSTIC_ROW_BASE + slot ];

	const float4 rectRel = crow.worldToShadow[0];
	const float planeZ = crow.worldToShadow[1].x;
	const float amp = crow.worldToShadow[1].y * causticScale;
	const float invDf = crow.worldToShadow[1].z;
	const bool hasWaterPlane = ( crow.worldToShadow[1].w > 0.5 );
	const float2 flowDir = crow.worldToShadow[2].xy;
	const float freqScale = crow.worldToShadow[2].z;
	const float timeSec = crow.worldToShadow[2].w;
	const float3 sigma = crow.worldToShadow[3].xyz;
	outDebugMode = int( crow.worldToShadow[3].w + 0.5 );
	const float2 worldOffsetXY = crow.atlasRect.xy;

	const float3 dirToLight = normalize( L.originInvRadiusSq.xyz - P );

	float2 rXY;
	float tDist;
	float tDistAbsorb = 0.0;
	float rectFade;
	float absorbFade = 0.0;
	float depthFade;
	float angleFade;
	bool underWater;

	if( hasWaterPlane )
	{
		const float depthZ = planeZ - P.z;
		if( depthZ <= 0.0 )
		{
			return ( outDebugMode == 2 ) ? float3( 0.15, 0.05, 0.05 ) : float3( 1.0, 1.0, 1.0 );
		}
		const float dMax = 2.0 / max( invDf, 1e-6 );
		const float safeDz = max( dirToLight.z, 0.001 );
		tDist = depthZ / safeDz;
		tDistAbsorb = min( tDist, dMax );
		rXY = P.xy + dirToLight.xy * tDist;
		const float edgeDist = min( min( rXY.x - rectRel.x, rectRel.z - rXY.x ), min( rXY.y - rectRel.y, rectRel.w - rXY.y ) );
		underWater = ( dirToLight.z > 0.001 && edgeDist > 0.0 );
		rectFade = ( edgeDist > 0.0 ) ? saturate( edgeDist / 8.0 ) : 0.0;
		absorbFade = rectFade * smoothstep( 0.0, 0.15, dirToLight.z );
		depthFade = saturate( depthZ / 6.0 ) * ( 1.0 - smoothstep( dMax * 0.75, dMax, tDist ) );
		angleFade = smoothstep( 0.25, 0.50, dirToLight.z );
	}
	else
	{
		const float effDz = max( abs( dirToLight.z ), 0.35 );
		tDist = 80.0;
		rXY = P.xy + dirToLight.xy * ( 64.0 / effDz );
		underWater = true;
		rectFade = 1.0;
		depthFade = 1.0;
		angleFade = 1.0;
	}

	if( outDebugMode == 2 )
	{
		if( !hasWaterPlane )
		{
			return float3( 0.2, 0.4, 0.9 );
		}
		return underWater ? float3( 0.1, 0.9, 0.4 ) : float3( 0.15, 0.05, 0.05 );
	}

	const float3 absorb = ( hasWaterPlane && outDebugMode == 0 )
		? lerp( float3( 1.0, 1.0, 1.0 ), exp( -sigma * tDistAbsorb ), absorbFade )
		: float3( 1.0, 1.0, 1.0 );

	const float aaFade = saturate( 1.0 - max( length( dPdx.xy ), length( dPdy.xy ) ) * freqScale * 3.0 );
	const float fade = ( outDebugMode == 3 ) ? 1.0 : ( rectFade * depthFade * angleFade * aaFade );

	if( fade <= 0.001 )
	{
		return absorb;
	}

	const float c = clamp( tDist * invDf * 0.30, 0.06, 0.34 );
	const float2 q = ( rXY + worldOffsetXY ) * freqScale;
	const float2 g0 = CausticsWaveGrad( q, flowDir, timeSec );
	const float2 x1 = q - c * g0;

	const float eps = 0.05;
	const float2 gC = CausticsWaveGrad( x1, flowDir, timeSec );
	const float2 gX = CausticsWaveGrad( x1 + float2( eps, 0.0 ), flowDir, timeSec );
	const float2 gY = CausticsWaveGrad( x1 + float2( 0.0, eps ), flowDir, timeSec );

	const float hxx = ( gX.x - gC.x ) / eps;
	const float hyy = ( gY.y - gC.y ) / eps;
	const float hxy = 0.5 * ( ( gX.y - gC.y ) + ( gY.x - gC.x ) ) / eps;
	const float trH = hxx + hyy;
	const float detH = hxx * hyy - hxy * hxy;

	const float3 cRGB = c * float3( 0.94, 1.00, 1.06 );
	const float3 detJ = 1.0 + cRGB * trH + ( cRGB * cRGB ) * detH;
	const float3 focus = min( 1.0 / max( abs( detJ ), 1.0 / 6.0 ), 6.0 ) / CausticsNorm( c );

	if( outDebugMode == 3 )
	{
		return focus;
	}

	const float3 caustic = lerp( float3( 1.0, 1.0, 1.0 ), max( float3( 0.0, 0.0, 0.0 ), 1.0 + ( focus - 1.0 ) * amp ), fade );
	return caustic * absorb;
}

#endif // CAUSTICS_INC_HLSL
