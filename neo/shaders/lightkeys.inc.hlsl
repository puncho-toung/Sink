// ---- TRACK J ( WP-J9 ) ----
#ifndef LIGHTKEYS_INC_HLSL
#define LIGHTKEYS_INC_HLSL

// lightkeys.inc.hlsl - AO microshadows ( WP-J9, 2026-12-03; plans/renderer-upgrade/gtao-2026-12-03/README.md, section 7 ):
// a material's own occlusion map cuts a light that grazes the surface, and leaves a light that shines into the crevice whole.
//
// The form is the opening cone of Call of Duty: WWII ( Chan, "Material Advances in Call of Duty: WWII", SIGGRAPH 2018,
// section 4.6, equation 58, Listings 3 and 4 ): an occlusion value AO is read as a cone of open sky around the normal whose
// half angle has the cosine sqrt( 1 - AO ). A light inside the cone ( N.L at or above that cosine ) is multiplied by exactly
// 1; from the cone's edge to the horizon it falls as ( N.L / cosine )^2. So a light shining straight at the surface is never
// cut, whatever the map holds, and a white map ( AO 1 ) cuts nothing. The arithmetic is taken from the paper's listings
// whole; nothing is linked.
//
// The cone is a poor stand-in for the real opening on glossy surfaces and at grazing views, and the paper widens it there
// ( Listing 3 ): by 1 - gloss'^8 with gloss' = saturate( 1.5 gloss ), and by 1 - ( 1 - N.V )^4. Gloss is the paper's own
// ( its equation 2: GGX alpha = sqrt( 2 / ( 1 + 2^( 18 gloss ) ) ) ), taken back from this engine's alpha: with roughness
// 0.42 the cone is narrowed by under half a percent, below roughness 0.15 the term is off.
//
// Two halves, so that the forward pass's light loop carries one value across its lights: the material's half once a pixel,
// the view's and the light's half once a light. The two legacy interaction shaders call both for their one light, with the
// same arguments, so the passes light alike. Neither half takes a screen derivative or reads a texture: the occlusion is the
// blue channel of the specular image's texel ( an _rmao map ), which all three shaders have already read.

// the material's half: the cosine of the cone's half angle with the gloss's widening. 0 = an open cone, the term is off there.
// ao the material's occlusion ( 1 = open ), alpha2 the GGX alpha squared ( roughness^4, LL_SURFACE::rrrr )
float LK_MicroShadowCone( float ao, float alpha2 )
{
	// the paper's gloss from alpha^2 = 2 / ( 1 + 2^( 18 gloss ) ), times 1.5 ( Listing 3, line 6 ); the max keeps the
	// logarithm's argument at 1 or more for an alpha above 1
	const float gloss = saturate( log2( max( 2.0 / alpha2 - 1.0, 1.0 ) ) * ( 1.5 / 18.0 ) );
	const float gloss2 = gloss * gloss;
	const float gloss4 = gloss2 * gloss2;
	const float gloss8 = gloss4 * gloss4;
	return sqrt( saturate( 1.0 - ao ) ) * ( 1.0 - gloss8 );
}

// the light's half: the share of one light that reaches the surface, 1 inside the cone. cone is LK_MicroShadowCone's and
// above 0 ( the caller's test: at 0 the paper's floor of 0.001 would still cut a light within 0.06 degrees of the horizon, on
// a material whose map is white ); vdotN and ldotN the body's, ldotN after the horizon bend; strength r_aoMicroShadows
float LK_MicroShadow( float cone, float vdotN, float ldotN, float strength )
{
	const float oneMinusVdotN = 1.0 - vdotN;
	const float oneMinusVdotN2 = oneMinusVdotN * oneMinusVdotN;
	const float oneMinusVdotN4 = oneMinusVdotN2 * oneMinusVdotN2;
	const float adjusted = max( cone * ( 1.0 - oneMinusVdotN4 ), 0.001 );		// Listing 4, line 11
	const float vis = saturate( ldotN / adjusted );
	return lerp( 1.0, vis * vis, strength );
}

#endif // LIGHTKEYS_INC_HLSL
// ---- END TRACK J ----
