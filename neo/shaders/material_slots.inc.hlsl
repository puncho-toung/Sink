/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2026 Phillip Melnichenko

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

===========================================================================
*/

#ifndef MATERIAL_SLOTS_INC_HLSL
#define MATERIAL_SLOTS_INC_HLSL

// ---- WP-BC7-SLOTS ( Stage 2 ): the 3-slot PBR channel architecture ( Preset A BC7 ), shader half ----
//
// The three texture slots:
//   t_BaseColor.a ( BC7_UNORM_SRGB, alpha stays linear ) -> diffuseSlot: none | tint | wear | retroreflective
//   t_Specular.g  ( BC7_UNORM, shares the RGB block with R = roughness and B = AO ) -> specSlot: metallic | sheen | sss | clearcoat
//   t_Specular.a  ( BC7_UNORM ) -> slot ( WP-SLOT, slot_rmaod.inc.hlsl ): none | offset | pom | curvature | caustics | sss
//
// 1. rpShading.z switch bits ( sw = uint( pc.rpShading.z + 0.5 ); exact, sw < 2^15 ):
//   bit  0..8    1 S2, 2 S3, 4 A2, 8 T1, 16 J12, 32 J12b, 64 WP-RETRO, 128 slot inline SSR, 256 bounce no-spec ( before )
//   bit  9       512        SHADING_DIFFUSE_BC7: 1 = t_BaseColor is BC7_UNORM_SRGB ( hardware-linear RGB, alpha a mask );
//                           0 = legacy CFM_YCOCG_DXT5 ( ConvertYCoCgToRGB + sRGBToLinearRGB; alpha holds Y, never a mask )
//   bit 10..11   1024 2048  diffuseSlot ( ( sw >> 10 ) & 3 ): 0 none, 1 tint, 2 wear, 3 retroreflective. MatSlotDiffuseMode
//                           reads 0 when bit 9 is clear, so a YCoCg luminance alpha is never taken for a mask
//   bit 12..13   4096 8192  specSlot ( ( sw >> 12 ) & 3 ): 0 metallic ( default, spec.g is metalness ), 1 sheen, 2 sss,
//                           3 clearcoat
//   bit 14       16384      SHADING_METALLIC_SCALAR: 1 = metallic is rpSpecGParms.w; 0 = spec.g where specSlot is metallic,
//                           else 0.0 ( dielectric )
//
// 2. The two parm registers ( renderParmSet9 / 10 / 11, appended last; every packed integer is a float holding an exact
//    integer < 2^24, decoded with round() rather than + 0.5: above 2^23 a float's spacing is 1, so x + 0.5 is a tie that
//    rounds to even and would carry an odd value up by one; round( x ) of an exact integer is the integer itself ):
//   rpDiffuseSlotParms
//     tint             xyz = linear tint, w = strength 0..1
//                      baseColor = lerp( baseColor, baseColor * tint, saturate( alpha * strength ) )
//     wear             xyz = linear wear albedo, w = float( ( strQ << 12 ) | shiftQ )
//                      str = strQ / 4095; shift = ( shiftQ - 2047 ) / 2047 ( = shiftQ * 2 / 4094 - 1; 2047 is exactly 0,
//                      0 is -1, 4094 is +1 ); w = saturate( alpha * str ); baseColor = lerp( baseColor, wear, w );
//                      wearRoughShift = w * shift, added to the raw roughness BEFORE T1 / J12 ( ApplySpecularAA )
//     retroreflective  no parms: retroMask = ( alpha >= 0.992 ) ? 1.0 : saturate( alpha ) scales WP-RETRO's retroWeight
//                      ( BRDF.inc.hlsl, RetroDirectSpecular / RetroComputeIBLRays, their retroMask argument )
//   rpSpecGParms
//     w                the blanket scalar metallic 0..1 ( bit 14 ), whatever specSlot is
//     sheen            x = float( ( R12 << 12 ) | G12 ), y = float( ( B12 << 12 ) | rough12 ), z = strength 0..1
//                      ( 12-bit unorm each: v / 4095; rough clamped 0.05 .. 1 )
//     sss              x = strength 0..1, y = bleed 0..1, z = 0
//     clearcoat        x = strength 0..1, y = coat roughness 0.045 .. 1, z = 0
//
// 3. The per-pixel sequence ( every program that draws a material: forward.ps, interaction.ps, interactionSM.ps,
//    ambient_lighting_IBL.ps, ambient_lightgrid_IBL.ps, interactionAmbient.ps, and ssr_gbuffer.ps for its roughness ):
//   a. spec.a WP-SLOT offset / pom warps baseUV, bumpUV, specUV ( so every slot below reads the warped texels )
//   b. sample t_BaseColor, t_Specular, t_Normal
//   c. decode the base colour by bit 9 ( BC7 linear, or YCoCg -> sRGB -> linear ); diffuseAlpha = t_BaseColor.a
//   d. diffuseSlot ( MatSlotApplyDiffuse ): tint / wear change the albedo, wear gives wearRoughShift, retroreflective
//      gives retroMask ( 1 otherwise )
//   e. metallic ( MatSlotResolveMetallic ): scalar ( bit 14 ) > spec.g ( specSlot metallic ) > 0.0
//   f. roughness: direct lights clamp( max( 0.045, spec.r ) + wearRoughShift, 0.045, 1 ), the probe / ambient term
//      saturate( spec.r + wearRoughShift ) ( unfloored, as before ); then T1 / J12 ( ApplySpecularAA )
//   g. F0 / diffuse split from the tinted / worn albedo: diffuseColor = baseColor ( 1 - metallic ),
//      specularColor = lerp( 0.04, baseColor, metallic ) ( slotNoSpec: a nospecular light keeps the unsplit baseColor )
//   h. lighting: the base diffuse ( spec.a curvature / caustics / slot sss ) and the base GGX lobe ( WP-RETRO scaled by
//      retroMask ), then the specSlot lobe:
//        sheen      Charlie NDF ( Estevez-Kulla, alpha = sheen roughness itself ) x Neubelt visibility, tinted, weighted by
//                   sheenMask = saturate( spec.g * strength ); the diffuse is scaled by MatSlotSheenDiffuseAtten
//        sss        SssFrontSlotWrap on spec.g ( so spec.a stays free for pom / offset ); skipped where slot sss is live
//        clearcoat  coat = saturate( spec.g * strength ): base diffuse and base specular times ( 1 - coat F_coat ), plus an
//                   isotropic GGX lobe ( F0 0.04, coat roughness after T1 / J12 ); the probe term samples the cube at the
//                   coat's roughness
//
// Energy conservation:
//   - clearcoat: direct light ( 1 - coat max( F( N.V ), F( N.L ) ) ) on the base diffuse and specular ( N.V and N.L, not
//     V.H, so L = -V cannot blacken the base ); the probe term ( 1 - coat F( N.V ) ) on the diffuse and on the base
//     specular weight ( specularScatterMat ), which the SSR tap shares
//   - sheen: diffuse times saturate( 1 - max3( sheenColor ) sheenMask E( N.V ) ), E the lobe's directional albedo
//     ( MatSlotSheenDirAlbedo: a fit of the integral of D V ( N.L ) over the hemisphere, max abs error 0.014 after the clamp )
//   - tint / wear run before the split, so they colour the metallic F0 as well as the dielectric diffuse
//
// Includers: after global_inc.hlsl ( PI ) and BRDF.inc.hlsl ( Distribution_GGX, Visibility_SmithGGXHammon, LampSpecD: all
// three outside BRDF.inc.hlsl's MS_LIVE / MS_DEF guards ). Nothing here reads pc: every helper takes the parms, so it
// compiles under any renderParmSet and any USE_SHADING_EXT ( interactionAmbient.ps has no _ext twin and includes it plain;
// MatSlotCoatRoughness inlines T1's widening instead of calling ApplySpecularAA, which exists only for MS_LIVE || MS_DEF ).
// No new permutation: the _ext rows run the slots, the _def and plain rows never see the bits ( RenderBackend promotes a
// material with a slot, a non-metallic specSlot or a blanket metallic to _ext ).
//
// Forward+ ( LL_SURFACE.matSlotMasks, lightrecord.inc.hlsl ): one uint across the light loop, MatSlotPackSurfaceMasks:
//   bits  0..11  specGMask ( spec.g ) 12-bit unorm
//   bits 12..21  retroMask 10-bit unorm ( 1023 decodes to exactly 1.0 )
//   bits 22..31  the clearcoat roughness after T1 / J12 ( the loop has no screen derivatives ), 10-bit unorm, >= 0.045
// interactionSM.ps carries diffuseAlpha across the shadow taps as a float alongside live specMapSRGB ( keeping spec.g bit-exact ).

#define MAT_SLOT_SW_DIFFUSE_BC7			512u
#define MAT_SLOT_SW_METALLIC_SCALAR		16384u

#define MAT_SLOT_DIFFUSE_NONE			0u
#define MAT_SLOT_DIFFUSE_TINT			1u
#define MAT_SLOT_DIFFUSE_WEAR			2u
#define MAT_SLOT_DIFFUSE_RETRO			3u

#define MAT_SLOT_SPECG_METALLIC			0u
#define MAT_SLOT_SPECG_SHEEN			1u
#define MAT_SLOT_SPECG_SSS				2u
#define MAT_SLOT_SPECG_CLEARCOAT		3u

#define MAT_SLOT_RETRO_FULL_ALPHA		0.992		// a BC7 alpha at or above this is a full retroreflective texel
#define MAT_SLOT_SHEEN_ALPHA_MIN		0.05
#define MAT_SLOT_COAT_ROUGH_MIN			0.045

// ---- the switches ----

// diffuseSlot, 0 ( none ) unless the base colour is BC7 ( bit 9 ): a YCoCg alpha is luminance, never a mask
uint MatSlotDiffuseMode( uint sw )
{
	return ( ( sw & MAT_SLOT_SW_DIFFUSE_BC7 ) != 0u ) ? ( ( sw >> 10u ) & 3u ) : MAT_SLOT_DIFFUSE_NONE;
}

uint MatSlotSpecGMode( uint sw )
{
	return ( sw >> 12u ) & 3u;
}

// ---- WP-RR1 ( T1.8 / RR-D6 ): ephemeral per-entity runtime PBR status overrides ( packed R8G8B8A8_UNORM in rpJointOffset.z ) ----
//   r (bits  0..7)  = wetness     : darkens dielectric albedo toward 0.55x, pulls roughness toward 0.06
//   g (bits  8..15) = bloodSoak   : arterial crimson coat (0.18, 0.012, 0.010), pulls roughness toward 0.07, dielectric F0
//   b (bits 16..23) = charAmount  : carbonized matte (0.03), pulls roughness toward 0.88, suppresses metallic toward 0
//   a (bits 24..31) = frostAmount : icy/frosty coat (0.72, 0.82, 0.90), modulates roughness toward 0.28, suppresses metallic
void MatSlotApplyPbrStatus( uint packedStatus, inout float3 baseColor, inout float metallic, inout float roughness )
{
	[branch]
	if( packedStatus == 0u )
	{
		return;
	}
	const float wetness   = float( packedStatus & 0xFFu ) * ( 1.0 / 255.0 );
	const float bloodSoak = float( ( packedStatus >> 8u ) & 0xFFu ) * ( 1.0 / 255.0 );
	const float charAmt   = float( ( packedStatus >> 16u ) & 0xFFu ) * ( 1.0 / 255.0 );
	const float frostAmt  = float( ( packedStatus >> 24u ) & 0xFFu ) * ( 1.0 / 255.0 );

	if( wetness > 0.0 )
	{
		baseColor *= lerp( 1.0, 0.55, wetness * ( 1.0 - metallic ) );
		roughness = lerp( roughness, 0.06, wetness );
	}
	if( bloodSoak > 0.0 )
	{
		baseColor = lerp( baseColor, float3( 0.18, 0.012, 0.010 ), bloodSoak );
		metallic = lerp( metallic, 0.0, bloodSoak );
		roughness = lerp( roughness, 0.07, bloodSoak );
	}
	if( charAmt > 0.0 )
	{
		baseColor = lerp( baseColor, float3( 0.03, 0.03, 0.03 ), charAmt );
		metallic = lerp( metallic, 0.0, charAmt );
		roughness = lerp( roughness, 0.88, charAmt );
	}
	if( frostAmt > 0.0 )
	{
		baseColor = lerp( baseColor, float3( 0.72, 0.82, 0.90 ), frostAmt * 0.75 );
		metallic = lerp( metallic, 0.0, frostAmt * 0.85 );
		roughness = lerp( roughness, 0.28, frostAmt );
	}
}

void MatSlotApplyPbrStatusRoughness( uint packedStatus, inout float roughness )
{
	[branch]
	if( packedStatus == 0u )
	{
		return;
	}
	const float wetness   = float( packedStatus & 0xFFu ) * ( 1.0 / 255.0 );
	const float bloodSoak = float( ( packedStatus >> 8u ) & 0xFFu ) * ( 1.0 / 255.0 );
	const float charAmt   = float( ( packedStatus >> 16u ) & 0xFFu ) * ( 1.0 / 255.0 );
	const float frostAmt  = float( ( packedStatus >> 24u ) & 0xFFu ) * ( 1.0 / 255.0 );

	if( wetness > 0.0 )
	{
		roughness = lerp( roughness, 0.06, wetness );
	}
	if( bloodSoak > 0.0 )
	{
		roughness = lerp( roughness, 0.07, bloodSoak );
	}
	if( charAmt > 0.0 )
	{
		roughness = lerp( roughness, 0.88, charAmt );
	}
	if( frostAmt > 0.0 )
	{
		roughness = lerp( roughness, 0.28, frostAmt );
	}
}

// ---- diffuseSlot ----

// tint / wear on the albedo ( before the metallic split ), wear's roughness shift, retroreflective's mask. none leaves
// baseColor as it is, wearRoughShift 0 and retroMask 1, so an untagged material draws exactly as before
void MatSlotApplyDiffuse( uint sw, float4 diffuseSlotParms, float diffuseAlpha, inout float3 baseColor, out float wearRoughShift, out float retroMask )
{
	wearRoughShift = 0.0;
	retroMask = 1.0;
	const uint mode = MatSlotDiffuseMode( sw );
	[branch]
	if( mode == MAT_SLOT_DIFFUSE_TINT )
	{
		const float w = saturate( diffuseAlpha * diffuseSlotParms.w );
		baseColor = lerp( baseColor, baseColor * diffuseSlotParms.xyz, w );
	}
	else if( mode == MAT_SLOT_DIFFUSE_WEAR )
	{
		const uint packed = uint( round( diffuseSlotParms.w ) );
		const float str = float( ( packed >> 12u ) & 4095u ) * ( 1.0 / 4095.0 );
		const float shift = clamp( ( float( packed & 4095u ) - 2047.0 ) * ( 1.0 / 2047.0 ), -1.0, 1.0 );
		const float w = saturate( diffuseAlpha * str );
		baseColor = lerp( baseColor, diffuseSlotParms.xyz, w );
		wearRoughShift = w * shift;
	}
	else if( mode == MAT_SLOT_DIFFUSE_RETRO )
	{
		retroMask = ( diffuseAlpha >= MAT_SLOT_RETRO_FULL_ALPHA ) ? 1.0 : saturate( diffuseAlpha );
	}
}

// ---- metallic ----

// the blanket scalar ( bit 14 ) wins; else spec.g where specSlot is metallic; else a dielectric 0
float MatSlotResolveMetallic( uint sw, float4 specGParms, float specG )
{
	return ( ( sw & MAT_SLOT_SW_METALLIC_SCALAR ) != 0u ) ? saturate( specGParms.w ) : ( ( MatSlotSpecGMode( sw ) == MAT_SLOT_SPECG_METALLIC ) ? specG : 0.0 );
}

// ---- specSlot sheen: Charlie NDF ( Estevez and Kulla 2017, alpha = the roughness itself, not its square ) with
// Neubelt's cloth visibility ( 2013 ). Every term is finite and non-negative for any input ----

void MatSlotUnpackSheen( float4 specGParms, out float3 sheenColor, out float sheenRough, out float sheenStr )
{
	const uint p0 = uint( round( specGParms.x ) );
	const uint p1 = uint( round( specGParms.y ) );
	sheenColor = float3( float( ( p0 >> 12u ) & 4095u ), float( p0 & 4095u ), float( ( p1 >> 12u ) & 4095u ) ) * ( 1.0 / 4095.0 );
	sheenRough = clamp( float( p1 & 4095u ) * ( 1.0 / 4095.0 ), MAT_SLOT_SHEEN_ALPHA_MIN, 1.0 );
	sheenStr = saturate( specGParms.z );
}

float MatSlotSheenD( float hdotN, float sheenRough )
{
	const float alpha = clamp( sheenRough, MAT_SLOT_SHEEN_ALPHA_MIN, 1.0 );
	const float invAlpha = 1.0 / alpha;
	const float sinH = max( sqrt( max( 1.0 - hdotN * hdotN, 0.0 ) ), 1e-5 );
	return ( 2.0 + invAlpha ) * pow( sinH, invAlpha ) * ( 1.0 / ( 2.0 * PI ) );
}

float MatSlotSheenV( float ldotN, float vdotN )
{
	const float l = saturate( ldotN );
	const float v = saturate( vdotN );
	return 1.0 / max( 4.0 * ( l + v - l * v ), 1e-4 );
}

// the directional albedo E( N.V, alpha ) of the lobe above ( its D V ( N.L ) over the hemisphere ): exp of a polynomial in
// sqrt( N.V ) ( degree 4 ) whose coefficients are quadratics in log( alpha ), least squares on a numerically integrated
// table ( alpha 0.05 .. 1 ), max abs error 0.014 against the integral once both are clamped to 1. Neubelt's visibility lets
// the raw albedo pass 1 at grazing ( 1.85 at alpha 0.05 ); the clamp keeps the energy budget
float MatSlotSheenDirAlbedo( float ndotv, float alpha )
{
	const float s = sqrt( saturate( ndotv ) );
	const float u = log( clamp( alpha, MAT_SLOT_SHEEN_ALPHA_MIN, 1.0 ) );
	const float c0 = -0.457411 + u * ( -0.214227 + u * 0.0485015 );
	const float c1 = -0.31576 + u * ( -0.353404 + u * -0.0872518 );
	const float c2 = -2.24052 + u * ( 2.68255 + u * -0.0873112 );
	const float c3 = 2.57345 + u * ( -5.01764 + u * -0.154593 );
	const float c4 = -1.5304 + u * ( 3.26263 + u * -0.188824 );
	const float p = ( ( ( c4 * s + c3 ) * s + c2 ) * s + c1 ) * s + c0;
	return saturate( exp( p ) );
}

// the share of the base diffuse the sheen layer leaves: 1 - max3( tint ) mask E( N.V )
float MatSlotSheenDiffuseAtten( float3 sheenColor, float sheenMask, float vdotN, float sheenRough )
{
	const float tintMax = max( sheenColor.r, max( sheenColor.g, sheenColor.b ) );
	return saturate( 1.0 - tintMax * saturate( sheenMask ) * MatSlotSheenDirAlbedo( vdotN, sheenRough ) );
}

// a light's sheen BRDF ( no N.L, no light colour: the caller multiplies by N.L and its specular modifier, as its GGX lobe )
float3 MatSlotEvalSheenDirect( float3 sheenColor, float sheenRough, float sheenMask, float hdotN, float ldotN, float vdotN )
{
	return sheenColor * ( saturate( sheenMask ) * MatSlotSheenD( hdotN, sheenRough ) * MatSlotSheenV( ldotN, vdotN ) );
}

// the ambient sheen: the lobe's albedo under the irradiance the diffuse term takes ( in the diffuse term's units: the
// caller multiplies by its AO and diffuse modifier, as its diffuseLight )
float3 MatSlotEvalSheenIBL( float3 sheenColor, float sheenRough, float sheenMask, float vdotN, float3 sheenIrradiance )
{
	return sheenColor * ( saturate( sheenMask ) * MatSlotSheenDirAlbedo( vdotN, sheenRough ) ) * sheenIrradiance;
}

// ---- specSlot clearcoat: an isotropic GGX dielectric lobe ( F0 0.04 ) over the base ----

// the coat's roughness, widened by T1 / J12's kernel as the base is ( ApplySpecularAA's math, inlined so this compiles in
// every set )
float MatSlotCoatRoughness( float4 specGParms, bool specAAOn, float xSpecAdd )
{
	float r = clamp( specGParms.y, MAT_SLOT_COAT_ROUGH_MIN, 1.0 );
	[flatten]
	if( specAAOn )
	{
		const float r2 = r * r;
		r = sqrt( sqrt( saturate( r2 * r2 + xSpecAdd ) ) );
	}
	return r;
}

float MatSlotCoatFresnel( float cosTheta )
{
	const float m = saturate( 1.0 - cosTheta );
	const float m2 = m * m;
	return 0.04 + 0.96 * ( m2 * m2 * m );
}

// what a light leaves the base under the coat: the larger of the view's and the light's Fresnel ( N.V, N.L: never V.H,
// which reaches 1 where L = -V and would blacken the base's diffuse there )
float MatSlotCoatDirectAtten( float coatMask, float vdotN, float ldotN )
{
	return saturate( 1.0 - saturate( coatMask ) * max( MatSlotCoatFresnel( vdotN ), MatSlotCoatFresnel( ldotN ) ) );
}

float MatSlotCoatIBLAtten( float coatMask, float vdotN )
{
	return saturate( 1.0 - saturate( coatMask ) * MatSlotCoatFresnel( vdotN ) );
}

// a light's coat BRDF times its mask ( no N.L, no light colour ): D at the lamp's representative half vector ( WP-J10,
// LampSpecD ) when the light has a lamp, else the round GGX; Hammon's visibility; the coat's Fresnel at the half vector used
float MatSlotEvalCoatDirect( float coatMask, float coatRough, float hdotN, float ldotN, float vdotN, float vdotH, bool lampOn, float lampHdotN, float lampVdotH, float lampS, float piValue )
{
	const float coatRR = coatRough * coatRough;
	const float coatRRRR = coatRR * coatRR;
	float D;
	[branch]
	if( lampOn )
	{
		D = LampSpecD( coatRR, coatRRRR, lampHdotN, lampS, piValue );
	}
	else
	{
		D = Distribution_GGX( hdotN, coatRR );
	}
	const float Vis = Visibility_SmithGGXHammon( vdotN, ldotN, coatRR );
	const float F = MatSlotCoatFresnel( lampOn ? lampVdotH : vdotH );
	return saturate( coatMask ) * D * Vis * F;
}

// ---- specSlot sss: the SL-4 front wrap, shared with slot sss ( sss_transmission.inc.hlsl holds the same body under the same
// guard ), so a pom / offset program ( spec.a taken ) runs the wrap on spec.g with no USE_SSS permutation ----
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

// ---- Forward+: the per-pixel masks across the light loop ( LL_SURFACE.matSlotMasks, layout above ) ----

uint MatSlotPackSurfaceMasks( float specGMask, float retroMask, float coatRough )
{
	return uint( round( saturate( specGMask ) * 4095.0 ) )
		   | ( uint( round( saturate( retroMask ) * 1023.0 ) ) << 12u )
		   | ( uint( round( saturate( coatRough ) * 1023.0 ) ) << 22u );
}

float MatSlotSurfaceSpecGMask( uint masks )
{
	return float( masks & 4095u ) * ( 1.0 / 4095.0 );
}

float MatSlotSurfaceRetroMask( uint masks )
{
	const uint q = ( masks >> 12u ) & 1023u;
	return ( q == 1023u ) ? 1.0 : float( q ) * ( 1.0 / 1023.0 );
}

float MatSlotSurfaceCoatRough( uint masks )
{
	return max( float( masks >> 22u ) * ( 1.0 / 1023.0 ), MAT_SLOT_COAT_ROUGH_MIN );
}
// ---- END WP-BC7-SLOTS ----

#endif // MATERIAL_SLOTS_INC_HLSL
