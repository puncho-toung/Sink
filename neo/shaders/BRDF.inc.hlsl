/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2014-2020 Robert Beckebans
Copyright (C) 2026 Phillip Melnichenko

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 BFG Edition Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

// Normal Distribution Function ( NDF ) or D( h )
// GGX ( Trowbridge-Reitz )
float Distribution_GGX( float hdotN, float alpha )
{
	// alpha is assumed to be roughness^2
	float a2 = alpha * alpha;
	//float tmp = ( hdotN * hdotN ) * ( a2 - 1.0 ) + 1.0;
	float tmp = ( hdotN * a2 - hdotN ) * hdotN + 1.0;

	return ( a2 / ( PI * tmp * tmp ) );
}

float Distribution_GGX_Disney( float hdotN, float alphaG )
{
	float a2 = alphaG * alphaG;
	float tmp = ( hdotN * hdotN ) * ( a2 - 1.0 ) + 1.0;
	tmp *= tmp;

	//return ( a2 / ( PI * tmp ) );
	return ( a2 / tmp );
}

float Distribution_GGX_1886( float hdotN, float alpha )
{
	// alpha is assumed to be roughness^2
	return ( alpha / ( PI * pow( hdotN * hdotN * ( alpha - 1.0 ) + 1.0, 2.0 ) ) );
}

// Fresnel term F( v, h )
// Fnone( v, h ) = F(0) = specularColor
float3 Fresnel_Schlick( float3 specularColor, float vDotN )
{
	return specularColor + ( 1.0 - specularColor ) * pow( 1.0 - vDotN, 5.0 );
}

// Fresnel term that takes roughness into account so rough non-metal surfaces aren't too shiny [Lagarde11]
float3 Fresnel_SchlickRoughness( float3 specularColor, float vDotN, float roughness )
{
	float oneMinusRoughness = 1.0 - roughness;
	return specularColor + ( max( float3( oneMinusRoughness, oneMinusRoughness, oneMinusRoughness ), specularColor ) - specularColor ) * pow( 1.0 - vDotN, 5.0 );
}

// Lagarde specular occlusion
// does not have any physical basis but produces visually pleasant results
// See Sebastien Lagarde and Charles de Rousiers. 2014. Moving Frostbite to PBR.
float ComputeSpecularAO( float vDotN, float ao, float roughness )
{
	return clamp( pow( vDotN + ao, exp2( -16.0 * roughness - 1.0 ) ) - 1.0 + ao, 0.0, 1.0 );
}

// ---- WP-R6 ( Wave 3A ): Jimenez 2016 directional bent-normal specular AO & rough envprobe reflection steering ----
float ComputeBentSpecularAO( float3 reflDir, float3 bentN, float gtaoVis, float roughness )
{
	const float vis = saturate( gtaoVis );
	const float alphaOcc = acos( sqrt( saturate( 1.0 - vis ) ) );
	const float alphaV = lerp( alphaOcc, PI, smoothstep( 0.92, 1.0, vis ) );
	if( alphaV >= PI - 1e-4 )
	{
		return 1.0;
	}
	const float alphaR = clamp( roughness * roughness * ( 0.5 * PI ), 0.035, 0.5 * PI );
	const float cosD = clamp( dot( reflDir, bentN ), -1.0, 1.0 );
	const float delta = acos( cosD );

	const float sV = sin( 0.5 * alphaV );
	const float areaV = 2.0 * sV * sV;
	const float sR = sin( 0.5 * alphaR );
	const float areaR = max( 2.0 * sR * sR, 1e-5 );

	float interArea;
	if( delta >= alphaV + alphaR )
	{
		interArea = 0.0;
	}
	else if( delta <= abs( alphaV - alphaR ) )
	{
		interArea = min( areaV, areaR );
	}
	else
	{
		const float rMin = min( alphaV, alphaR );
		const float t = saturate( ( alphaV + alphaR - delta ) / max( 2.0 * rMin, 1e-5 ) );
		const float areaMin = 2.0 * sin( 0.5 * rMin ) * sin( 0.5 * rMin );
		interArea = smoothstep( 0.0, 1.0, t ) * areaMin;
	}
	return saturate( interArea / areaR );
}

float3 SteerBentReflection( float3 reflDir, float3 bentN, float roughness, float specVisDir )
{
	const float steerW = smoothstep( 0.25, 0.70, roughness ) * saturate( 1.0 - specVisDir ) * 0.65;
	const float3 s = lerp( reflDir, bentN, steerW );
	const float s2 = dot( s, s );
	return ( s2 > 1e-12 ) ? ( s * rsqrt( s2 ) ) : reflDir;
}
// ---- END WP-R6 ----

// ---- WP-R7 ( Wave 3B ): 32x32x8 3D cone EnvBRDF LUT lookup & micro-cavity split-sum ----
float2 SampleBrdfConeLut( Texture3D<float2> coneLut, SamplerState linearClamp, float vDotN, float roughness, float cosTheta )
{
	const float3 uvw = float3(
		( saturate( vDotN ) * 31.0 + 0.5 ) * ( 1.0 / 32.0 ),
		( saturate( roughness ) * 31.0 + 0.5 ) * ( 1.0 / 32.0 ),
		( saturate( cosTheta ) * 7.0 + 0.5 ) * ( 1.0 / 8.0 ) );
	return coneLut.SampleLevel( linearClamp, uvw, 0.0 ).rg;
}

float3 EvalConeSpecularScatter( float3 specularColor, float2 envBRDF0, float2 envBRDFMat, float matAO, out float3 unoccludedScatter )
{
	const float3 single0 = specularColor * envBRDF0.x + envBRDF0.y;
	const float singleEnergy0 = envBRDF0.x + envBRDF0.y;
	const float multiEnergy0 = max( 1.0 - singleEnergy0, 0.0 );
	const float3 avgFresnel = specularColor + ( 1.0 - specularColor ) * ( 1.0 / 21.0 );
	const float3 multiTerm0 = ( single0 * avgFresnel / max( 1.0 - multiEnergy0 * avgFresnel, 1e-4 ) ) * multiEnergy0;
	unoccludedScatter = single0 + multiTerm0;
	// Micro-cavity cone attenuates single-scatter via 3D GGX cone integral (killing grazing white Fresnel rims)
	// and scales roughness multi-scatter term by matAO without false Fdez-Aguera inflation on occluded metals.
	return specularColor * envBRDFMat.x + envBRDFMat.y + multiTerm0 * saturate( matAO );
}
// ---- END WP-R7 ----

// Analytic directional albedo of the GGX lobe (Karis/Lazarov env-BRDF fit).
// Used for multiscatter compensation in the direct path, where no DFG LUT is bound.
// ---- MS ( S-a F3 ) ----
// Exact algebraic reduction of the Karis/Lazarov sum AB.x + AB.y ( the +/-1.04*a004 terms cancel ).
float EnvBRDFEnergyApprox( float roughness, float vdotN )
{
	return 1.0 - 0.55 * roughness;
}
// ---- END MS ----

// Visibility term G( l, v, h )
// Very similar to Marmoset Toolbag 2 and gives almost the same results as Smith GGX
float Visibility_Schlick( float vdotN, float ldotN, float alpha )
{
	float k = alpha * 0.5;

	float schlickL = ( ldotN * ( 1.0 - k ) + k );
	float schlickV = ( vdotN * ( 1.0 - k ) + k );

	return ( 0.25 / max( 0.001, schlickL * schlickV ) );
	//return ( ( schlickL * schlickV ) / ( 4.0 * vdotN * ldotN ) );
}

// see s2013_pbs_rad_notes.pdf
// Crafting a Next-Gen Material Pipeline for The Order: 1886
// this visibility function also provides some sort of back lighting
float Visibility_SmithGGX( float vdotN, float ldotN, float alpha )
{
	// alpha is already roughness^2

	float V1 = ldotN + sqrt( alpha + ( 1.0 - alpha ) * ldotN * ldotN );
	float V2 = vdotN + sqrt( alpha + ( 1.0 - alpha ) * vdotN * vdotN );

	// RB: avoid too bright spots
    return (1.0 / max(V1 * V2, .0004f));
}

// Hammon height-correlated Smith approximation
// "PBR Diffuse Lighting for GGX+Smith Microsurfaces", GDC 2017
float Visibility_SmithGGXHammon(float vdotN, float ldotN, float alpha)
{
	// alpha is roughness^2
    float denom = lerp(2.0 * ldotN * vdotN, ldotN + vdotN, alpha);
    return (0.5 / max(denom, 1e-4));
}

// RB: HACK calculate roughness from D3 gloss maps
float EstimateLegacyRoughness( float3 specMapSRGB )
{
	float Y = dot( LUMINANCE_SRGB.rgb, specMapSRGB );

	//float glossiness = clamp( 1.0 - specMapSRGB.r, 0.0, 0.98 );
	float glossiness = clamp( pow( Y, 1.0 / 2.0 ), 0.0, 0.98 );

	float roughness = 1.0 - glossiness;

	return roughness;
}

#if !defined(USE_PBR) || !USE_PBR
// legacy fudgefactor spec+bump wrangling into "PBR", leave it alone unless touching backwards compat
#define KENNY_PBR 1
#endif

// Kennedith98 begin
// takes a gamma-space specular texture
// outputs F0 color and roughness for PBR
// ---- MS ( S4 ); the _def rows take the ramp too since the owner's defaults of 2026-12-05 ( r_legacyMetalRamp 0.3 ) ----
#if MS_LIVE || MS_DEF
void PBRFromSpecmap( float3 specMap, out float3 F0, out float roughness, float metalRamp )
#else
void PBRFromSpecmap( float3 specMap, out float3 F0, out float roughness )
#endif
// ---- END MS ----
{
	// desaturate specular
	//float specLum = max( specMap.r, max( specMap.g, specMap.b ) );
	float specLum = dot( LUMINANCE_SRGB.rgb, specMap );

	// fresnel base
	F0 = _float3( 0.04 );

	// fresnel contrast (will tighten low spec and broaden high spec, stops specular looking too flat or shiny)
	float contrastMid = 0.214;
	float contrastAmount = 2.0;
	float contrast = saturate( ( specLum - contrastMid ) / ( 1 - contrastMid ) ); //high spec
	contrast += saturate( specLum / contrastMid ) - 1.0; //low spec
	contrast = exp2( contrastAmount * contrast );
	F0 *= contrast;

	// reverse blinn BRDF to perfectly match vanilla specular brightness
	// fresnel is affected when specPow is 0, experimentation is desmos showed that happens at F0/4
	float linearBrightness = Linear1( 2.0 * specLum );
	float specPow = max( 0.0, ( ( 8 * linearBrightness ) / F0.y ) - 2.0 );
	F0 *= min( 1.0, linearBrightness / ( F0.y * 0.25 ) );

	// specular power to roughness
	roughness = sqrt( 2.0 / ( specPow + 2.0 ) );

#if 1
	// RB: try to distinct between dielectrics and metal materials
	float glossiness = saturate( 1.0 - roughness );
// ---- MS ( S4 ) ----
#if MS_LIVE
	const float metalW = clamp( metalRamp, 0.0, 0.3 );
	float metallic = ( metalW > 0.0 ) ? smoothstep( 0.7 - metalW, 0.7 + metalW, glossiness ) : step( 0.7, glossiness );
#elif MS_DEF
	// the _def rows: the ramp on ( the backend binds them only at a width above 0 ); the width is the caller's, the lane the
	// _ext arm reads ( rpShadingTune.z ), so the defaults draw the _ext arm's arithmetic
	const float metalW = clamp( metalRamp, 0.0, 0.3 );
	float metallic = smoothstep( 0.7 - metalW, 0.7 + metalW, glossiness );
#else
	float metallic = step( 0.7, glossiness );
#endif
// ---- END MS ----

	float3 glossColor = Linear3( specMap.rgb );
	F0 = lerp( F0, glossColor, metallic );
#endif

	// RB: do another sqrt because PBR shader squares it
	roughness = sqrt( roughness );
}
// Kennedith98 end

// https://yusuketokuyoshi.com/papers/2021/Tokuyoshi2021SAA.pdf

float2x2 NonAxisAlignedNDFFiltering( float3 halfvectorTS, float2 roughness2 )
{
	// Compute the derivatives of the halfvector in the projected space.
	float2 halfvector2D = halfvectorTS.xy / abs( halfvectorTS.z );
	float2 deltaU = ddx( halfvector2D );
	float2 deltaV = ddy( halfvector2D );

	// Compute 2 * covariance matrix for the filter kernel (Eq. (3)).
	float SIGMA2 = 0.15915494;
	float2x2 delta = {deltaU, deltaV};
	float2x2 kernelRoughnessMat = 2.0 * SIGMA2 * mul( transpose( delta ), delta );

	// Approximate NDF filtering (Eq. (9)).
	float2x2 roughnessMat = {roughness2.x, 0.0, 0.0, roughness2.y};
	float2x2 filteredRoughnessMat = roughnessMat + kernelRoughnessMat;

	return filteredRoughnessMat;
}

float2 AxisAlignedNDFFiltering( float3 halfvectorTS, float2 roughness2 )
{
	// Compute the bounding rectangle of halfvector derivatives.
	float2 halfvector2D = halfvectorTS.xy / abs( halfvectorTS.z );
	float2 bounds = fwidth( halfvector2D );

	// Compute an axis-aligned filter kernel from the bounding rectangle.
	float SIGMA2 = 0.15915494;
	float2 kernelRoughness2 = 2.0 * SIGMA2 * ( bounds * bounds );

	// Approximate NDF filtering (Eq. (9)).
	// We clamp the kernel size to avoid overfiltering.
	float KAPPA = 0.18;
	float2 clampedKernelRoughness2 = min( kernelRoughness2, KAPPA );
	float2 filteredRoughness2 = saturate( roughness2 + clampedKernelRoughness2 );
	return filteredRoughness2;
}


float IsotropicNDFFiltering( float3 normal, float roughness2 )
{
	const float SIGMA2 = 0.15915494;
	const float KAPPA = 0.18;
	float3 dndu = ddx( normal );
	float3 dndv = ddy( normal );
	float kernelRoughness2 = 2.0 * SIGMA2 * ( dot( dndu, dndu ) + dot( dndv, dndv ) );
	float clampedKernelRoughness2 = min( kernelRoughness2, KAPPA );
	float filteredRoughness2 = saturate( roughness2 + clampedKernelRoughness2 );

	return filteredRoughness2;
}

// ---- MS ( S1 ) ----
#if MS_LIVE
float Pow5( float x )
{
	const float x2 = x * x;
	return x2 * x2 * x;
}

float DiffuseModelFactor( int model, float value, float NdotL, float NdotV, float LdotV, float LdotH, float NdotH, float r )
{
	const float nl = saturate( NdotL );
	const float nv = saturate( NdotV );
	const float lv = clamp( LdotV, -1.0, 1.0 );
	const float lh = saturate( LdotH );
	const float nh = saturate( NdotH );
	const float rough = saturate( r );

	if( model == 1 )
	{
		// Oren-Nayar ( Fujii 2012 )
		const float sigma = saturate( rough * max( value, 0.0 ) );
		const float s = lv - nl * nv;
		const float t = ( s <= 0.0 ) ? 1.0 : max( max( nl, nv ), 1e-4 );
		const float denom = PI + ( PI * 0.5 - 2.0 / 3.0 ) * sigma;
		const float g = PI * ( 1.0 + sigma * ( s / t ) ) / denom;
		return clamp( g, 0.0, 4.0 );
	}
	else if( model == 2 )
	{
		// Minnaert ( 1941 ); k floored at 1.0 ( the rim rule )
		const float k = max( value, 1.0 );
		if( k <= 1.0 )
		{
			return 1.0;
		}
		return clamp( pow( max( nl * nv, 1e-6 ), k - 1.0 ), 0.0, 4.0 );
	}
	else if( model == 3 )
	{
		// Chan ( 2018, COD:WWII course notes eqs. 2, 64-69, Listing 1 )
		const float alpha = rough * rough;
		const float a2 = clamp( alpha * alpha, 1e-6, 1.0 );
		const float gamma = saturate( log2( 2.0 / a2 - 1.0 ) / 18.0 );
		const float f0 = lh + Pow5( 1.0 - lh );
		const float f1 = ( 1.0 - 0.75 * Pow5( 1.0 - nl ) ) * ( 1.0 - 0.75 * Pow5( 1.0 - nv ) );
		const float t = saturate( 2.2 * gamma - 0.5 );
		const float fd = lerp( f0, f1, t );
		const float fb = ( ( 34.5 * gamma - 59.0 ) * gamma + 24.5 ) * lh * exp2( -max( 73.2 * gamma - 21.2, 8.9 ) * sqrt( nh ) );
		const float g = fd + clamp( value, 0.0, 1.0 ) * fb;
		return clamp( g, 0.0, 4.0 );
	}
	else if( model == 4 )
	{
		// Burley ( Disney 2012 ) and Frostbite renormalised ( Lagarde & de Rousiers 2014 )
		const bool renorm = ( value > 0.5 );
		const float fd90 = ( renorm ? ( 0.5 * rough ) : 0.5 ) + 2.0 * rough * lh * lh;
		float g = ( 1.0 + ( fd90 - 1.0 ) * Pow5( 1.0 - nl ) ) * ( 1.0 + ( fd90 - 1.0 ) * Pow5( 1.0 - nv ) );
		if( renorm )
		{
			g *= 1.0 + ( 1.0 / 1.51 - 1.0 ) * rough;
		}
		return clamp( g, 0.0, 4.0 );
	}
	return 1.0;
}

// ---- WP-R2 ( Wave 1B ): precomputed Chan diffuse for the multi-light loops ( forward.ps.hlsl and lightrecord.inc.hlsl ).
// DiffuseModelFactor above stays for the single-light interaction stages; this splits the roughness-only terms ( gamma, t, the
// retro bump's scale and exponent ) out of the per-light body so a loop forms them once a pixel. Same arithmetic as model 3 ----
struct ChanDiffusePrecomp
{
	float t;
	float fbScale;
	float fbExp;
};

ChanDiffusePrecomp ChanDiffusePrecompute( float r )
{
	const float rough = saturate( r );
	const float alpha = rough * rough;
	const float a2 = clamp( alpha * alpha, 1e-6, 1.0 );
	const float gamma = saturate( log2( 2.0 / a2 - 1.0 ) / 18.0 );
	ChanDiffusePrecomp p;
	p.t = saturate( 2.2 * gamma - 0.5 );
	p.fbScale = ( 34.5 * gamma - 59.0 ) * gamma + 24.5;
	p.fbExp = -max( 73.2 * gamma - 21.2, 8.9 );
	return p;
}

float ChanDiffuseFactorPrecomp( float value, float NdotL, float NdotV, float LdotH, float NdotH, float t, float fbScale, float fbExp )
{
	const float nl = saturate( NdotL );
	const float nv = saturate( NdotV );
	const float lh = saturate( LdotH );
	const float nh = saturate( NdotH );
	const float f0 = lh + Pow5( 1.0 - lh );
	const float f1 = ( 1.0 - 0.75 * Pow5( 1.0 - nl ) ) * ( 1.0 - 0.75 * Pow5( 1.0 - nv ) );
	const float fd = lerp( f0, f1, t );
	const float fb = fbScale * lh * exp2( fbExp * sqrt( nh ) );
	const float g = fd + clamp( value, 0.0, 1.0 ) * fb;
	return clamp( g, 0.0, 4.0 );
}
// ---- END WP-R2 ----
#endif
// ---- MS ( T1 ) ----
// sigma2: the filter's screen-space variance, 1 / ( 2 pi ) = 0.15915494 at strength 1 ( Tokuyoshi's ), times
// r_specularAAStrength ( rpShadingTune.w, 2026-11-30 ); the widening stays capped at 0.18. The _def rows too since the
// owner's defaults of 2026-12-05 ( T1 on ); not the light-grid bake by rays ( RB_SCENE ), compute programs with no screen
// derivatives ( lightgrid_shade.cs.hlsl and lightgrid_bounce.cs.hlsl form the same kernel from their footprint )
#if MS_LIVE || ( MS_DEF && !defined( RB_SCENE ) )
float SpecularAAKernel( float3 n, float sigma2 )
{
	const float3 du = ddx( n );
	const float3 dv = ddy( n );
	return min( 2.0 * sigma2 * ( dot( du, du ) + dot( dv, dv ) ), 0.18 );
}
#endif
// ---- the _def rows too ( 2026-12-01 ): Distant Bump Roughness ( J12 ), round, is a ruled default, so they widen roughness
// by ApplySpecularAA and NormalVarianceKernel; its stretched mode ( J12b ) and A2 stay in the _ext twins ----
#if MS_LIVE || MS_DEF
float ApplySpecularAA( float r, float kernel )
{
	const float r2 = r * r;
	return sqrt( sqrt( saturate( r2 * r2 + kernel ) ) );
}
// ---- END MS ----
// ---- TRACK J ( WP-J12 ) ----
// the widening in GGX's alpha squared that a normal map's mip lost: its _nv side file's red holds
// e = sqrt( 2 sigma^2 / 0.18 ) ( NormalVariance.cpp ), 0 at level 0, in every base file and in _flat. The shaders add it
// to T1's kernel under the one 0.18 cap ( the owner's JC-1, 2026-11-30 )
float NormalVarianceKernel( float bumpRed )
{
	return 0.18 * bumpRed * bumpRed;
}
// ---- END TRACK J ----
#endif
#if MS_LIVE
// ---- TRACK J ( WP-J12b, "Stretched Distant Highlights" ) ----
// the same widening shaped by the direction of the bumps the mip lost: the _nv2 side file's blue holds a in [-1, 1]
// ( + along the map's x, the tangent; - along y; the bake's 5-bit 15, which the GPU expands to 123 / 255, is 0 ), and
// J12's k = 0.18 e^2 is split into k ( 1 + a ) along the tangent and k ( 1 - a ) along the bitangent, each added to T1's
// kernel under the one cap. Only the highlight's D takes the pair; everything else keeps the round roughness
#define NORMAL_VARIANCE_ANISO_MAX	0.85				// | a | held below 1: the narrow axis keeps 15 % of k ( no hairline highlight )
// fix F1 ( the reviews, 2026-12-01 ): no step where a pixel leaves the round path. A pixel enters the stretched branch
// on any split of the two axes; there the split fades in, from exactly the round pair, as it grows from 1x to 2x this
// share of the pixel's own round alpha^2 ( NormalVarianceAlphas ), so a glossy surface and a rough one start alike
#define NORMAL_VARIANCE_ANISO_ENTER	1.0e-6				// the two axes' widening differ by more: the pixel enters the branch
#define NORMAL_VARIANCE_ANISO_REL	0.02				// the fade's start, a share of the round alpha^2
// fix F2: and it fades out as the round alpha^2 nears 1, where ApplySpecularAA's saturate lost the material's own alpha^2
// ( a roughness of about 0.95 and up ): such a surface stays round, with no step where the saturate starts
#define NORMAL_VARIANCE_ANISO_SAT_BAND	0.1
// BC3 keeps a normal's y ( green: 6-bit endpoints, 4 steps a block ) coarser than its x ( alpha: 8-bit, 8 steps ), so the
// decoded level 0 of a round bump spreads more in y and the bake reads it as a = -0.17 to -0.20 ( the round egg-crate of
// ms/ms_grooves, the builder's finding 2, 2026-12-01 ). A dead zone keeps such bumps round; past it a ramps to 1 again
#define NORMAL_VARIANCE_ANISO_DEADZONE	0.25

float NormalVarianceAniso( float bumpBlue )
{
	const float a = clamp( ( bumpBlue * 255.0 - 123.0 ) / 123.0, -1.0, 1.0 );
	const float m = saturate( ( abs( a ) - NORMAL_VARIANCE_ANISO_DEADZONE ) / ( 1.0 - NORMAL_VARIANCE_ANISO_DEADZONE ) );
	return ( a < 0.0 ) ? -min( m, NORMAL_VARIANCE_ANISO_MAX ) : min( m, NORMAL_VARIANCE_ANISO_MAX );
}

// the two axes' widening in GGX's alpha squared: kT1 is T1's kernel ( 0 when T1 is off ). True where they differ at all
// ( more than NORMAL_VARIANCE_ANISO_ENTER; the dead zone and the caps give exactly equal axes ): the pixel enters the
// stretched branch, where NormalVarianceAlphas fades the split in. Its products are formed apart from
// NormalVarianceKernel's ( e e, not ( 0.18 e ) e ), so the round path's code keeps the form and the bits it has
bool NormalVarianceAxes( float kT1, float bumpRed, float bumpBlue, out float wx, out float wy )
{
	const float a = NormalVarianceAniso( bumpBlue );
	const float ee = bumpRed * bumpRed;
	wx = min( kT1 + ee * ( 0.18 * ( 1.0 + a ) ), 0.18 );
	wy = min( kT1 + ee * ( 0.18 * ( 1.0 - a ) ), 0.18 );
	return abs( wx - wy ) > NORMAL_VARIANCE_ANISO_ENTER;
}

// the stretched pair of GGX alphas, alpha = sqrt( min( alpha0^2 + w, 1 ) ) per axis as ApplySpecularAA widens the round one.
// alpha0^2, the material's before any widening, is taken from the round pair's own values: ApplySpecularAA makes
// rrrr = alpha0^2 + xSpecAdd ( saturated ), so alpha0^2 + w = rrrr + ( w - xSpecAdd ). Not from the material's roughness
// itself: a use of that value keeps the driver from simplifying the round path's rr = roughness^2 as it does today,
// and the round path's pictures would change by a rounding step ( found on ms_grooves, 2026-12-01 ).
// Fix F1: the split takes the share s of itself, s = saturate( ( | wx - wy | - t ) / t ), t = 0.02 rrrr ( held above 0 ),
// so at s = 0 both alphas are the round one, sqrt( rrrr ), and the callers take the round path where they are equal; the
// split is whole at twice t. Fix F2: s also fades to 0 as rrrr nears 1 ( NORMAL_VARIANCE_ANISO_SAT_BAND ), where the
// saturate held rrrr at 1 and rrrr - xSpecAdd would fall below the material's own alpha^2
void NormalVarianceAlphas( float rrrr, float xSpecAdd, float wx, float wy, out float alphaX, out float alphaY )
{
	const float t = max( NORMAL_VARIANCE_ANISO_REL * rrrr, 1.0e-6 );
	const float s = saturate( ( abs( wx - wy ) - t ) / t ) * saturate( ( 1.0 - rrrr ) / NORMAL_VARIANCE_ANISO_SAT_BAND );
	alphaX = sqrt( clamp( rrrr + s * ( wx - xSpecAdd ), 0.0, 1.0 ) );
	alphaY = sqrt( clamp( rrrr + s * ( wy - xSpecAdd ), 0.0, 1.0 ) );
}
// ---- END TRACK J ( WP-J12b ) ----
// ---- MS ( A2 ) ----
void AnisoRoughness( float alpha, float a, out float ax, out float ay )
{
	const float minAlpha = 0.002025;
	const float aniso = clamp( a, -1.0, 1.0 );
	ax = clamp( alpha * ( 1.0 + aniso ), minAlpha, 1.0 );
	ay = clamp( alpha * ( 1.0 - aniso ), minAlpha, 1.0 );
}

void AnisoFrameTS( float3 N, out float3 T, out float3 B )
{
	const float3 t0 = ( abs( N.x ) > 0.999 ) ? float3( 0.0, 1.0, 0.0 ) : float3( 1.0, 0.0, 0.0 );
	const float3 tProj = t0 - N * dot( N, t0 );
	const float  l2 = dot( tProj, tProj );
	T = ( l2 > 1e-8 ) ? ( tProj * rsqrt( l2 ) ) : float3( 1.0, 0.0, 0.0 );
	B = cross( N, T );
}

float Distribution_GGX_Aniso( float NdotH, float TdotH, float BdotH, float ax, float ay )
{
	const float a2 = ax * ay;
	const float3 v = float3( ay * TdotH, ax * BdotH, a2 * NdotH );
	const float w2 = a2 / max( dot( v, v ), 1e-12 );
	return a2 * w2 * w2 * ( 1.0 / PI );
}

float Visibility_SmithGGXAniso( float NdotV, float NdotL, float TdotV, float BdotV, float TdotL, float BdotL, float ax, float ay )
{
	const float lv = NdotL * length( float3( ax * TdotV, ay * BdotV, NdotV ) );
	const float ll = NdotV * length( float3( ax * TdotL, ay * BdotL, NdotL ) );
	return 0.5 / max( lv + ll, 1e-4 );
}

// Forward-loop form with view-side length hoisted once per pixel into LL_SURFACE
float Visibility_SmithGGXAnisoPreV( float NdotV, float NdotL, float lambdaV, float TdotL, float BdotL, float ax, float ay )
{
	const float lv = NdotL * lambdaV;
	const float ll = NdotV * length( float3( ax * TdotL, ay * BdotL, NdotL ) );
	return 0.5 / max( lv + ll, 1e-4 );
}
// ---- END MS ----
// ---- MS ( A2b ) ----
#if MS_LIVE
void AnisoFrameWS( float3 N, float3 rawT, float3 rawB, out float3 T, out float3 B )
{
	const float3 tProj = rawT - N * dot( N, rawT );
	const float  tLen2 = dot( tProj, tProj );
	if( tLen2 > 1e-8 )
	{
		T = tProj * rsqrt( tLen2 );
		const float3 bProj = rawB - N * dot( N, rawB ) - T * dot( T, rawB );
		const float  bLen2 = dot( bProj, bProj );
		B = ( bLen2 > 1e-8 ) ? ( bProj * rsqrt( bLen2 ) ) : cross( N, T );
	}
	else
	{
		const float3 bProj = rawB - N * dot( N, rawB );
		const float  bLen2 = dot( bProj, bProj );
		if( bLen2 > 1e-8 )
		{
			B = bProj * rsqrt( bLen2 );
			T = cross( B, N );
		}
		else
		{
			const float3 up = ( abs( N.z ) < 0.999 ) ? float3( 0.0, 0.0, 1.0 ) : float3( 1.0, 0.0, 0.0 );
			T = normalize( cross( up, N ) );
			B = cross( N, T );
		}
	}
}

float3 AnisoBentNormal( float3 N, float3 T, float3 B, float3 V, float roughness, float a )
{
	const float3 grooves = ( a >= 0.0 ) ? B : T;
	const float3 aN = cross( cross( grooves, V ), grooves );
	const float3 Nb = N + ( aN - N ) * ( abs( a ) * saturate( 5.0 * roughness ) );
	const float  l2 = dot( Nb, Nb );
	return ( l2 > 1e-6 ) ? ( Nb * rsqrt( l2 ) ) : N;
}

float3 AnisoBentReflection( float3 N, float3 T, float3 B, float3 V, float roughness, float a )
{
	return reflect( -V, AnisoBentNormal( N, T, B, V, roughness, a ) );
}
#endif
// ---- END MS ----
#endif
// ---- END MS ----

// ---- TRACK J ( WP-J10 ): the lamp's highlight, Karis's representative point ( Real Shading in Unreal Engine 4, 2013, sphere
// lights ), in the cone form ( Lagarde and de Rousiers, Moving Frostbite to PBR, 2014 ): for the specular term only the light
// direction is the direction, among those that reach the lamp, nearest the reflection ray. A sphere of radius R at distance d is
// seen in a cone of half-angle asin( s ), s = R / d; a sun's disc of angular radius theta has s = sin( theta ). Inside the cone the
// reflection ray itself; outside it, L turned toward the ray by the cone's angle ( unit length by construction ). L, V and N unit, in
// one frame; vdotN = clamp( dot( N, V ), 0, 1 ). Gives the specular half vector H', H'.N and V.H' ( the caller's diffuse, N.L and
// visibility keep the true L ). Every degenerate case is guarded: s >= 1 ( the surface at or inside the lamp's radius ) keeps
// the hemisphere around L as its cone, so the highlight runs on without a step where d passes R ( taking the ray there drew a
// hard-edged disc on a ceiling beside a 32-unit lamp, G4 on kD:jd10 ), L = -R takes L, and L' = -V takes N for the half
// vector. The callers multiply D( H', alpha ) by ( alpha / alpha' )^2, alpha' = min( alpha + s / 2, 1 ),
// which keeps the energy of a point light's highlight at s -> 0 and the lamp's own radiance in the mirror limit
// ( review/neon_highlight.md 1.5: s / 3, the D widening's constant, made glossy highlights 2.25 times too bright )
void LampSpecHalfVector( float3 L, float3 V, float3 N, float vdotN, float s, out float3 H, out float HdotN, out float VdotH )
{
	const float3 R = 2.0 * vdotN * N - V;
	const float sClamped = min( s, 1.0 );
	const float cosTheta = sqrt( max( 1.0 - sClamped * sClamped, 0.0 ) );
	const float LdotR = dot( L, R );
	float3 specL = R;
	if( LdotR < cosTheta )
	{
		const float3 perp = R - LdotR * L;
		const float perpLen2 = dot( perp, perp );
		specL = ( perpLen2 > 1e-8 ) ? ( cosTheta * L + perp * ( sClamped * rsqrt( perpLen2 ) ) ) : L;
	}
	const float3 hvRaw = specL + V;
	const float hvLen2 = dot( hvRaw, hvRaw );
	H = ( hvLen2 > 1e-8 ) ? ( hvRaw * rsqrt( hvLen2 ) ) : N;
	HdotN = clamp( dot( H, N ), 0.0, 1.0 );
	VdotH = clamp( dot( V, H ), 0.0, 1.0 );
}

// The lamp's s as the callers use it: faded to 0 ( a point light, today's highlight ) as the view grazes, full from N.V = 1 / 8
// ( about 83 degrees from the normal ) up. Without it a grazing or back-facing bump pixel ( N.V clamped to 0, so the ray is -V )
// whose ray falls inside the lamp's cone took H' = N and V.H' = 0: D at its peak, Fresnel 1 and a visibility that does not
// vanish at N.V = 0, millions of times today's value under a backlit sun ( review/neon_review2.md 1 ). The representative point
// is a poor model at grazing anyway ( the true reflection there stretches ); a point light's highlight is today's
float LampGrazingFade( float s, float vdotN )
{
	return s * saturate( vdotN * 8.0 );
}

// D of a round GGX lobe at the representative point's half vector, times ( alpha / alpha' )^2: alpha^4 / ( pi alpha'^2 denom^2 ),
// alpha^2 = rrrr, one division; pi as the caller's body takes it
float LampSpecD( float rr, float rrrr, float HdotN, float s, float piValue )
{
	const float lampAlpha = min( rr + 0.5 * s, 1.0 );
	const float denom = ( HdotN * HdotN ) * ( rrrr - 1.0 ) + 1.0;
	return ( rrrr * rrrr ) / max( piValue * ( lampAlpha * lampAlpha ) * denom * denom, 1e-30 );
}
// ---- END TRACK J ----

// ---- WP-RETRO ( Wave 1A ): the minimal retroreflective microfacet model ( Portsmouth et al., JCGT 2026 ).
// Placed after LampSpec* / Aniso* so HLSL declarations precede RetroDirectSpecular & RetroComputeIBLRays.
// The material's three parms ride to the shaders in rpDiffuseModifier.w, packed by RB_PackRetroParms
// ( RenderBackend.cpp ) as w7 | f7 << 7 | d7 << 14: one exact float32, decoded here. RetroFresnelAtten is the
// lobe's grazing form: the plain Schlick at falloff 0, F0 times ( 1 - Pow5( 1 - V.H ) )^2 at 1 ( the sheeting
// keeps its colour instead of flaring white as the view grazes ) ----
#if MS_LIVE
void RetroDecodeParms( float packedFloat, out float weight, out float falloff, out float dispersion )
{
	const uint p = uint( packedFloat + 0.5 );
	weight     = float( p & 127u ) * ( 1.0 / 127.0 );
	falloff    = float( ( p >> 7 ) & 127u ) * ( 1.0 / 127.0 );
	dispersion = float( ( p >> 14 ) & 127u ) * ( 1.0 / 127.0 );
}

float3 RetroFresnelAtten( float3 F0, float vpDotBr, float falloff )
{
	const float g = 1.0 - Pow5( 1.0 - saturate( vpDotBr ) );
	return lerp( Fresnel_Schlick( F0, vpDotBr ), F0 * ( g * g ), falloff );
}

// Evaluate and blend the direct MRM retroreflective specular lobe into specularLight (Portsmouth et al., JCGT 2026).
float3 RetroDirectSpecular(
	float3 specularFwd,
	float3 n,
	float3 L,
	float3 V,
	float vdotN,
	float ldotN,
	float VisFwd,
	float rr,
	float rrrr,
	float3 specularColor,
	float3 specMod,
	float3 energyCompensation,
	float piValue,
	float kennyScale,
	bool lampOn,
	float lampS,
	float aniso,
	bool nvAniso,
	float nvAlphaX,
	float nvAlphaY,
	float packedRetro )
{
	float retroWeight;
	float retroFalloff;
	float retroDisp;
	RetroDecodeParms( packedRetro, retroWeight, retroFalloff, retroDisp );

	// Fade retroreflective contribution cleanly as vdotN -> 0 (matches LampGrazingFade) so
	// back-facing bump normals with clamped vdotN == 0 cannot mirror V to -V and cause backlit HDR fireflies.
	const float grazingFade = saturate( vdotN * 8.0 );
	[branch]
	if( grazingFade <= 0.0 )
	{
		return ( retroWeight >= 0.995 ) ? float3( 0.0, 0.0, 0.0 ) : lerp( specularFwd, float3( 0.0, 0.0, 0.0 ), retroWeight );
	}

	const float3 viewRetro = 2.0 * vdotN * n - V;
	const float3 brRaw = L + viewRetro;
	const float brLen2 = dot( brRaw, brRaw );
	const float3 br = ( brLen2 > 1e-8 ) ? ( brRaw * rsqrt( brLen2 ) ) : n;
	float brDotN = saturate( dot( br, n ) );
	float vpDotBr = saturate( dot( viewRetro, br ) );
	float3 brUsed = br;
	[branch]
	if( lampOn )
	{
		LampSpecHalfVector( L, viewRetro, n, vdotN, lampS, brUsed, brDotN, vpDotBr );
	}

	const bool retroAniso = ( aniso != 0.0 || nvAniso );
	float3 anisoT = float3( 1.0, 0.0, 0.0 );
	float3 anisoB = float3( 0.0, 1.0, 0.0 );
	float ax = rr;
	float ay = rr;
	[branch]
	if( retroAniso )
	{
		AnisoFrameTS( n, anisoT, anisoB );
		AnisoRoughness( rr, aniso, ax, ay );
		[branch]
		if( nvAniso )
		{
			float unused;
			AnisoRoughness( nvAlphaX, aniso, ax, unused );
			AnisoRoughness( nvAlphaY, aniso, unused, ay );
		}
	}

	const float TdotBr = retroAniso ? dot( anisoT, brUsed ) : 0.0;
	const float BdotBr = retroAniso ? dot( anisoB, brUsed ) : 0.0;
	// Preserve WP-J12b Fix F1: only material anisotropy switches to exact Smith aniso visibility.
	const float VisRetro = ( aniso != 0.0 )
		? Visibility_SmithGGXAniso( vdotN, ldotN, dot( anisoT, viewRetro ), dot( anisoB, viewRetro ), dot( anisoT, L ), dot( anisoB, L ), ax, ay )
		: VisFwd;

	float3 DV;
	[branch]
	if( retroDisp > 0.0 )
	{
		const float3 disp = float3( 1.0 - 0.18 * retroDisp, 1.0, 1.0 + 0.22 * retroDisp );
		[branch]
		if( retroAniso )
		{
			DV = float3( 0.0, 0.0, 0.0 );
			[unroll]
			for( int c = 0; c < 3; c++ )
			{
				const float sc = ( c == 0 ) ? disp.x : ( ( c == 1 ) ? disp.y : disp.z );
				const float axc = clamp( ax * sc, 0.002025, 1.0 );
				const float ayc = clamp( ay * sc, 0.002025, 1.0 );
				DV[c] = Distribution_GGX_Aniso( brDotN, TdotBr, BdotBr, axc, ayc );
				[branch]
				if( lampOn )
				{
					DV[c] *= ( axc * ayc ) / ( min( axc + 0.5 * lampS, 1.0 ) * min( ayc + 0.5 * lampS, 1.0 ) );
				}
			}
		}
		else
		{
			const float3 alpha3 = clamp( rr * disp, 0.002025, 1.0 );
			const float3 a2 = alpha3 * alpha3;
			const float3 denom = ( brDotN * brDotN ) * ( a2 - 1.0 ) + 1.0;
			DV = a2 / ( piValue * denom * denom );
			[branch]
			if( lampOn )
			{
				const float3 lampAlpha = min( alpha3 + 0.5 * lampS, 1.0 );
				DV *= a2 / ( lampAlpha * lampAlpha );
			}
		}
		DV *= VisRetro;
	}
	else
	{
		float Dr;
		[branch]
		if( retroAniso )
		{
			[branch]
			if( lampOn )
			{
				const float lampAx = min( ax + 0.5 * lampS, 1.0 );
				const float lampAy = min( ay + 0.5 * lampS, 1.0 );
				Dr = Distribution_GGX_Aniso( brDotN, TdotBr, BdotBr, ax, ay ) * ( ( ax * ay ) / ( lampAx * lampAy ) );
			}
			else
			{
				Dr = Distribution_GGX_Aniso( brDotN, TdotBr, BdotBr, ax, ay );
			}
		}
		else
		{
			[branch]
			if( lampOn )
			{
				Dr = LampSpecD( rr, rrrr, brDotN, lampS, piValue );
			}
			else
			{
				const float D_denom = ( brDotN * brDotN ) * ( rrrr - 1.0 ) + 1.0;
				Dr = rrrr / ( piValue * D_denom * D_denom );
			}
		}
		const float drVis = Dr * VisRetro;
		DV = float3( drVis, drVis, drVis );
	}

	const float3 specRetro = DV * RetroFresnelAtten( specularColor, vpDotBr, retroFalloff ) * ldotN * specMod * kennyScale * energyCompensation * grazingFade;
	return ( retroWeight >= 0.995 ) ? specRetro : lerp( specularFwd, specRetro, retroWeight );
}

// Compute forward and involutory probe rays for MS_LIVE ambient/forward IBL passes.
void RetroComputeIBLRays(
	float3 globalNormal,
	float3 rawT,
	float3 rawB,
	float3 globalView,
	float3 reflectionVector,
	float roughness,
	float vDotN,
	float anisoAmb,
	float packedRetro,
	bool retroEnabledView,
	out float3 outReflRay,
	out bool outRetroOn,
	out float outRetroWeight,
	out float outRetroAtten,
	out float3 outRetroRay )
{
	outReflRay = reflectionVector;
	outRetroOn = retroEnabledView && ( packedRetro >= 1.0 );
	outRetroWeight = 0.0;
	outRetroAtten = 1.0;
	outRetroRay = globalView;

	float3 anisoT = float3( 1.0, 0.0, 0.0 );
	float3 anisoB = float3( 0.0, 1.0, 0.0 );
	[branch]
	if( anisoAmb != 0.0 )
	{
		AnisoFrameWS( globalNormal, rawT, rawB, anisoT, anisoB );
		outReflRay = AnisoBentReflection( globalNormal, anisoT, anisoB, globalView, roughness, anisoAmb );
	}

	[branch]
	if( outRetroOn )
	{
		float retroFalloff;
		float retroDisp;
		RetroDecodeParms( packedRetro, outRetroWeight, retroFalloff, retroDisp );
		[branch]
		if( anisoAmb != 0.0 )
		{
			outRetroRay = AnisoBentReflection( globalNormal, anisoT, anisoB, reflectionVector, roughness, anisoAmb );
		}
		const float retroG = 1.0 - Pow5( 1.0 - saturate( vDotN ) );
		outRetroAtten = lerp( 1.0, retroG * retroG, retroFalloff );
		[branch]
		if( outRetroWeight >= 0.995 )
		{
			outReflRay = outRetroRay;
		}
	}
}
#endif
// ---- END WP-RETRO ----

// Environment BRDF approximations
// see s2013_pbs_black_ops_2_notes.pdf
/*
float a1vf( float g )
{
	return ( 0.25 * g + 0.75 );
}

float a004( float g, float vdotN )
{
	float t = min( 0.475 * g, exp2( -9.28 * vdotN ) );
	return ( t + 0.0275 ) * g + 0.015;
}

float a0r( float g, float vdotN )
{
	return ( ( a004( g, vdotN ) - a1vf( g ) * 0.04 ) / 0.96 );
}

float3 EnvironmentBRDF( float g, float vdotN, float3 rf0 )
{
	float4 t = float4( 1.0 / 0.96, 0.475, ( 0.0275 - 0.25 * 0.04 ) / 0.96, 0.25 );
	t *= float4( g, g, g, g );
	t += float4( 0.0, 0.0, ( 0.015 - 0.75 * 0.04 ) / 0.96, 0.75 );
	float a0 = t.x * min( t.y, exp2( -9.28 * vdotN ) ) + t.z;
	float a1 = t.w;

	return saturate( a0 + rf0 * ( a1 - a0 ) );
}


float3 EnvironmentBRDFApprox( float roughness, float vdotN, float3 specularColor )
{
	const float4 c0 = float4( -1, -0.0275, -0.572, 0.022 );
	const float4 c1 = float4( 1, 0.0425, 1.04, -0.04 );

	float4 r = roughness * c0 + c1;
	float a004 = min( r.x * r.x, exp2( -9.28 * vdotN ) ) * r.x + r.y;
	float2 AB = float2( -1.04, 1.04 ) * a004 + r.zw;

	return specularColor * AB.x + AB.y;
}
*/

// ---- WP-R2 ( Wave 1B ): Roughton ( SIGGRAPH 2024, ATVI-TR-24-01 p. 53 ) SH -> HLSH hemisphere/cone multiply ----
// Input sh[9] holds RBDOOM's raw stored L2 radiance SH (not divided by PI); output divides by PI so HLSH_Evaluate returns E(n)/PI directly.
// Outside MS_LIVE so both the _def and _ext rows can call it ( the lightgrid bake and ssr/bumpyenvironment stages leave it alone )
struct HLSHRGB
{
	float3 Ca;
	float3 cx;
	float3 cy;
	float3 cz;
	float3 iZ;
};

HLSHRGB SH_ProjectToHLSHConeMultiplyRGB( float3 sh[9], float3 N, float cosAlpha )
{
	const float cosAlpha2 = cosAlpha * cosAlpha;
	const float cosAlpha3 = cosAlpha2 * cosAlpha;
	const float cosAlpha4 = cosAlpha2 * cosAlpha2;

	const float3 Nsh = float3( -N.y, N.z, -N.x );
	const float3 l1VectorR = float3( sh[1].r, sh[2].r, sh[3].r );
	const float3 l1VectorG = float3( sh[1].g, sh[2].g, sh[3].g );
	const float3 l1VectorB = float3( sh[1].b, sh[2].b, sh[3].b );
	const float3 l1Dot = float3( dot( Nsh, l1VectorR ), dot( Nsh, l1VectorG ), dot( Nsh, l1VectorB ) );

	const float3 l1TangentComponentsR = l1VectorR - l1Dot.r * Nsh;
	const float3 l1TangentComponentsG = l1VectorG - l1Dot.g * Nsh;
	const float3 l1TangentComponentsB = l1VectorB - l1Dot.b * Nsh;

	const float x2 = N.x * N.x;
	const float y2 = N.y * N.y;
	const float z2 = N.z * N.z;
	const float y0 = 1.0 / ( 2.0 * sqrt( PI ) );
	const float sqrt15Over4Pi = sqrt( 15.0 / ( 4.0 * PI ) );
	const float inDir4 = sqrt15Over4Pi * ( N.y * N.x );
	const float inDir5 = -sqrt15Over4Pi * ( N.y * N.z );
	const float inDir6 = sqrt( 5.0 / ( 16.0 * PI ) ) * ( 3.0 * z2 - 1.0 );
	const float inDir7 = -sqrt15Over4Pi * ( N.x * N.z );
	const float inDir8 = sqrt( 15.0 / ( 16.0 * PI ) ) * ( x2 - y2 );

	const float3 pZ2 = ( inDir4 * sh[4] + inDir5 * sh[5] + inDir6 * sh[6] + inDir7 * sh[7] + inDir8 * sh[8] ) * sqrt( 4.0 * PI / 5.0 );

	const float3 iZ = sh[0] * ( 1.0 - cosAlpha2 ) * y0
		+ ( 2.0 / 3.0 ) * ( 1.0 - cosAlpha3 ) * sqrt( 0.75 / PI ) * l1Dot
		+ 0.25 * ( 1.0 + 2.0 * cosAlpha2 - 3.0 * cosAlpha4 ) * 0.5 * sqrt( 5.0 / PI ) * pZ2;

	float3 Ca = ( 1.0 / ( 4096.0 * sqrt( PI ) ) ) * ( 1024.0 + cosAlpha * ( -1767.0 + cosAlpha * ( 512.0 + 21.0 * cosAlpha * ( 10.0 + cosAlpha2 ) ) ) ) * sh[0];
	Ca += ( 1.0 / ( 8192.0 * sqrt( 3.0 * PI ) ) ) * ( 2203.0 + cosAlpha2 * ( -5301.0 + cosAlpha * ( 2048.0 + 105.0 * cosAlpha * ( 9.0 + cosAlpha2 ) ) ) ) * l1Dot;
	Ca += ( sqrt( 5.0 ) / ( 8192.0 * sqrt( PI ) ) ) * ( -448.0 + cosAlpha * ( 1767.0 + cosAlpha * ( -512.0 + 3.0 * cosAlpha * ( -659.0 + cosAlpha * ( 256.0 + 119.0 * cosAlpha + 15.0 * cosAlpha3 ) ) ) ) ) * pZ2;

	const float Nxyz = 2.0 * N.x * N.y * N.z;
	const float Ny2MinusNx2 = y2 - x2;
	float3 l2Components[3];
	l2Components[0] = -Nxyz * sh[7] + N.y * z2 * sqrt( 3.0 ) * sh[6] - ( 2.0 * y2 - 1.0 ) * ( N.z * sh[5] - N.x * sh[4] ) - ( Ny2MinusNx2 - 1.0 ) * N.y * sh[8];
	l2Components[1] = -Nxyz * sh[4] + N.z * ( 1.0 - z2 ) * sqrt( 3.0 ) * sh[6] + ( 2.0 * z2 - 1.0 ) * ( N.x * sh[7] + N.y * sh[5] ) + Ny2MinusNx2 * N.z * sh[8];
	l2Components[2] = -Nxyz * sh[5] + N.x * z2 * sqrt( 3.0 ) * sh[6] - ( 2.0 * x2 - 1.0 ) * ( N.z * sh[7] - N.y * sh[4] ) - ( Ny2MinusNx2 + 1.0 ) * N.x * sh[8];

	const float l1TangentComponentsScale = ( 1.0 / ( 4096.0 * sqrt( 3.0 * PI ) ) ) * ( cosAlpha - 1.0 ) * ( cosAlpha - 1.0 ) * ( 2573.0 + cosAlpha * ( 2074.0 + 105.0 * cosAlpha * ( 6.0 + cosAlpha * ( 2.0 + cosAlpha ) ) ) );
	float3 tangentComponents[3];
	tangentComponents[0] = l1TangentComponentsScale * float3( l1TangentComponentsR[0], l1TangentComponentsG[0], l1TangentComponentsB[0] );
	tangentComponents[1] = l1TangentComponentsScale * float3( l1TangentComponentsR[1], l1TangentComponentsG[1], l1TangentComponentsB[1] );
	tangentComponents[2] = l1TangentComponentsScale * float3( l1TangentComponentsR[2], l1TangentComponentsG[2], l1TangentComponentsB[2] );

	const float l2TangentComponentsScale = ( sqrt( 15.0 ) / ( 2048.0 * sqrt( PI ) ) ) * ( 176.0 + cosAlpha2 * ( -256.0 + cosAlpha * ( -105.0 + cosAlpha * ( 128.0 + 42.0 * cosAlpha + 15.0 * cosAlpha3 ) ) ) );
	tangentComponents[0] += l2TangentComponentsScale * l2Components[0];
	tangentComponents[1] += l2TangentComponentsScale * l2Components[1];
	tangentComponents[2] += l2TangentComponentsScale * l2Components[2];

	const float3 iZMinusCa = iZ - Ca;
	tangentComponents[0] += iZMinusCa * Nsh.x;
	tangentComponents[1] += iZMinusCa * Nsh.y;
	tangentComponents[2] += iZMinusCa * Nsh.z;

	HLSHRGB result;
	result.Ca = Ca;
	result.cx = -tangentComponents[2];
	result.cy = -tangentComponents[0];
	result.cz = tangentComponents[1];
	result.iZ = iZ;
	return result;
}

float3 HLSH_Evaluate( HLSHRGB h, float3 n )
{
	return h.Ca + n.x * h.cx + n.y * h.cy + n.z * h.cz;
}
// ---- END WP-R2 ----



