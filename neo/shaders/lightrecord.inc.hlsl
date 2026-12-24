// lightrecord.inc.hlsl - one light record at one surface point ( track F, package F3 ): what a light loop adds for a
// pair ( light, surface ). It was part of builtin/lighting/forward.ps.hlsl and is a file of its own so that other
// passes that walk the light lists can include it ( the translucent pass, the decals ). The froxel inject cannot: a
// compute stage has none of what this file needs. What both need ( the planes, a point light's face, an emitter
// pattern's step ) is shaders/lightrecord_core.inc.hlsl's, which both include. It holds
// the per-light half only. FILLING an LL_SURFACE decides as much of the picture ( both bodies' normals and energy
// terms, the material, the stage colours, the shadow filter's set-up ) and is still the end of forward.ps.hlsl's
// main: a second includer has to fill it the same way to light alike.
//
// The includer has, in front of this file:
//   global_inc.hlsl, BRDF.inc.hlsl, emitter.inc.hlsl and lightlists.inc.hlsl ( recordLight_t, shadowRow_t, RLF_* )
//   pc.rpShadowBias and pc.rpShadowFilter ( render parm set 9 )
//   StructuredBuffer<recordLight_t> t_LightRecords      StructuredBuffer<shadowRow_t> t_ShadowRows
//   Texture2D t_ShadowAtlas with SamplerComparisonState s_Shadow
//   Texture2D t_DefaultProjection, t_PointFalloff, t_ProjectedFalloff with SamplerState s_LightBorder
// and fills one LL_SURFACE per pixel, outside every loop. lightloop.inc.hlsl, included behind this file, calls
// LL_EvaluateRecord. Nothing here takes a screen derivative or samples with an implicit one ( SampleGrad and
// SampleCmpLevelZero only ): the Z-bin loop's trip count differs between the pixels of a quad.
//
// TRACK J ( WP-J33 ): a light-grid bake by rays defines LL_BAKE_RAYTRACE and includes this file in a compute program.
// Under it there is no shadow atlas, no shadow rows' buffer, no s_Shadow and no parm set 9 ( the vogel fields and
// viewDepth of LL_SURFACE go too; bakeGeomNormal and bakeHitId come instead ), and the includer defines, after this
// file, bool LL_BakeShadowBody( recordLight_t L ) and float LL_BakeShadow( recordLight_t L, LL_SURFACE s, float3 toLight ).
// A line added here that reads the atlas, the rows or a screen goes inside #ifndef LL_BAKE_RAYTRACE
// ( lanes/j/J33/probe_bake.cs.hlsl is the check that the bake still compiles ).

#ifndef LIGHTRECORD_INC_HLSL
#define LIGHTRECORD_INC_HLSL

#include "lightrecord_core.inc.hlsl"
// ---- MS ( S-a F2 ) ----
// Compile-time Vogel disk constants for 16/8-tap unrolled paths + analytical rotation recurrence for fallback loop
// live directly in LL_SampleShadowRow so DXC SPIR-V never materializes a 512B Function-scoped %VOGEL64 stack array.
// ---- END MS ----
// ---- TRACK J ( WP-J9 ) ----
#include "lightkeys.inc.hlsl"
// ---- END TRACK J ----
#if defined( USE_SLOT_MODE ) && USE_SLOT_MODE > 0
#include "slot_rmaod.inc.hlsl"
#endif
#if MS_LIVE && !defined( LL_BAKE_RAYTRACE ) && !USE_TRANSLUCENT
#include "caustics.inc.hlsl"
#endif
#if defined( USE_SSS ) && USE_SSS && !defined( LL_BAKE_RAYTRACE )
#include "sss_transmission.inc.hlsl"
#endif
// ---- WP-BC7-SLOTS ( Stage 2 ): diffuseSlot / specSlot in the light loop ( the _ext rows; the bake by rays compiles as _def ) ----
#if MS_LIVE && !defined( LL_BAKE_RAYTRACE )
#include "material_slots.inc.hlsl"
#endif
// ---- END WP-BC7-SLOTS ----

// Compact LL_SURFACE for _def forward shaders: eliminates redundant/recomputable live VGPRs across the light loop
// and PCF shadow taps (nShadowed, vdotNPlain/Shadowed, energyFactor, diffuseColor, specularColor, vogelInvSqrtSamples).
#if MS_DEF && !defined( LL_BAKE_RAYTRACE ) && !( defined( USE_DUAL_LAYER ) && USE_DUAL_LAYER )
#define LL_COMPACT_SURFACE 1
#else
#define LL_COMPACT_SURFACE 0
#endif

// what a light needs of the pixel, set up once in main and not once per light
struct LL_SURFACE
{
	float3	position;				// the relative frame, as the records
	float3	dPdx;					// its screen derivatives, for the mip of the light images and for an emitter pattern's footprint
	float3	dPdy;
	float3	tangent;				// the vertex frame in the relative frame, interpolated and not normalised: the frame the legacy vertex stages multiply by
	float3	bitangent;
	float3	normal;
	float3	positionTS;				// frame . position, formed per vertex and interpolated ( forward.vs.hlsl's texcoord9 )
	float3	viewTS;					// the view vector in that frame, normalised
	float3	nPlain;					// the bump normal after the contrast of interaction.ps.hlsl
#if !LL_COMPACT_SURFACE
	float3	nShadowed;				// and after the contrast of interactionSM.ps.hlsl
	float	vdotNPlain;
	float	vdotNShadowed;
	// ---- MS ( S-a F3 ) ----
	float	energyFactor;			// Wave 3 ( F6 ): scalar 1 / max( EnvBRDFEnergyApprox, 1e-3 ) - 1; energy = 1 + specularColor * energyFactor
	// ---- END MS ----
	float3	diffuseColor;			// the interaction shaders' material
	float3	diffuseNoSpecular;		// its diffuse colour under a light with nospecular ( see LL_EvaluateRecord )
	float3	specularColor;
#else
	float3	diffuseNoSpecular;		// linear baseColor; diffuseColor/specularColor derived after shadow early-out
	float	metallic;
	float	roughness;				// llRoughness; avoids sqrt() in EnvBRDFEnergyApprox and kills llRrrr CSE across loop
#endif
#if !LL_COMPACT_SURFACE
	float	rr;						// roughness^2
#endif
	// ---- MS ( S1, A2; review fix ) ----
	// No field of the _ext programs: S1's roughness is sqrt( rr ) and A2's frame is formed per light from the
	// constant buffer and the body's normal, inside their own branches, so the default path carries no extra
	// register across the light loop ( Opus review 1, Neon review 2 )
	// ---- END MS ----
	// ---- TRACK J ( WP-J12b ) ----
#if MS_LIVE
	// the _ext programs only: the stretched pair of GGX alphas ( along the tangent, along the bitangent; before A2's ),
	// decided once per pixel and faded in from the round alpha ( fix F1 ); equal is the round path. It varies per pixel,
	// so it crosses the loop here
	float	nvAlphaX;
	float	nvAlphaY;
#endif
	// ---- END TRACK J ----
	// ---- WP-R2 ( Wave 1B ): the Chan diffuse precompute for the multi-light loop ( BRDF.inc.hlsl ); the bake's raytrace path compiles with USE_SHADING_EXT=2 ( MS_DEF ) ----
#if MS_LIVE && !defined( LL_BAKE_RAYTRACE )
	float	chanT;
	float	chanFbScale;
	float	chanFbExp;
#endif
	// ---- END WP-R2 ----
	// ---- WP-BC7-SLOTS ( Stage 2 ): the slots' per-pixel masks in ONE register across the loop ( MatSlotPackSurfaceMasks:
	// spec.g 12 bits, the diffuseSlot retroreflective mask 10 bits, the clearcoat's widened roughness 10 bits; the loop has no
	// screen derivatives for T1, so the coat's widening is formed in main ). The switches and parms stay uniform ( pc ) ----
#if MS_LIVE && !defined( LL_BAKE_RAYTRACE )
	uint	matSlotMasks;
#endif
	// ---- END WP-BC7-SLOTS ----
	float3	diffuseStage;			// the surface's stage colours: the legacy modifiers without the light's colour
	float3	specularStage;
	float3	vertexColor;
	// ---- MS ( S-a F2 ) ----
// ---- TRACK J ( WP-J33 ) ----
#ifndef LL_BAKE_RAYTRACE
// ---- END TRACK J ----
#if !LL_COMPACT_SURFACE
	float	vogelInvSqrtSamples;	// rsqrt( max( numSamples, 1.0 ) ), once per pixel
#endif
	float	vogelSinPhi;			// sin/cos of the shadow filter disk rotation at this pixel
	float	vogelCosPhi;
	// ---- END MS ----
	float	viewDepth;				// F4: the distance along the view axis ( the vertex stage's clip w ), which picks the sun's cascade
// ---- TRACK J ( WP-J33 ): what a shadow ray needs of the hit ( the bake fills it ) ----
#else
	float3	bakeGeomNormal;
	uint	bakeHitId;
#endif
// ---- END TRACK J ----
	// ---- TRACK J ( WP-J9 ) ----
	// every program ( all are PBR ): the material's half of the AO microshadow, the cosine of
	// its opening cone's half angle ( LK_MicroShadowCone ). 0 where the term is off: r_aoMicroShadows 0, a white map, a glossy
	// surface. It doubles as the switch, so the loop carries one value and tests it once a light. Any other includer that
	// fills an LL_SURFACE sets it too: 0 for no term ( HLSL gives a struct's field no default ), or forward.ps.hlsl's fill
	// for the term the forward pass draws ( a capture view draws it at the same strength as the main view )
	float	microCone;
	// ---- END TRACK J ----
#if defined( USE_SLOT_MODE ) && USE_SLOT_MODE == 2
	float2	slotUv;
	float	slotHeight;
	float	slotMip;
	float	slotFade;
#elif defined( USE_SLOT_MODE ) && USE_SLOT_MODE == 1
	float	slotAlpha;
#endif
#if defined( USE_SSS ) && USE_SSS && !defined( LL_BAKE_RAYTRACE )
	uint	sssProfileId;
	bool	sssHasRmaod;
	float	sssSlotAlpha;
	uint	sssDebugMode;
#endif
};

// ---- MS ( S-a F1 ) ----
// R_BuildShadowRows guarantees every row of a light carries the same shadowBody state ( >= 0 or -2 vs -1 ).
// ---- TRACK J ( WP-J33 ) ----
#ifndef LL_BAKE_RAYTRACE
// ---- END TRACK J ----
bool LL_RecordShadowBody( int shadowRow )
{
	if( shadowRow < 0 )
	{
		return false;
	}
	const float z0 = t_ShadowRows[ uint( shadowRow ) ].atlasRect.z;
	return ( z0 >= 0.0 || z0 < -1.5 );
}
// ---- END MS ----

// Compact dual-atlas shadow comparison tap (used only in rare border/custom-sample fallback loop).
float LL_TapShadowAtlas( bool useCache, float2 uv, float cmpZ )
{
	return useCache
		? t_ShadowCacheAtlas.SampleCmpLevelZero( s_Shadow, uv, cmpZ )
		: t_ShadowAtlas.SampleCmpLevelZero( s_Shadow, uv, cmpZ );
}

uint LL_SelectBallotWord( uint4 b, uint wordIdx )
{
#if USE_WAVE_OPS
	// On 32-lane waves (NVIDIA / RDNA Wave32 / Intel), WaveGetLaneCount() <= 32 folds to true so b.y/z/w die completely.
	if( WaveGetLaneCount() <= 32u )
	{
		return b.x;
	}
#endif
	return ( b.x & ( 0u - uint( wordIdx == 0u ) ) )
		 | ( b.y & ( 0u - uint( wordIdx == 1u ) ) )
		 | ( b.z & ( 0u - uint( wordIdx == 2u ) ) )
		 | ( b.w & ( 0u - uint( wordIdx == 3u ) ) );
}

// WP-RR3 (RR-D7): 2x2 SM 6.0 quad-agreement test on the 6-tap {0, N-5..N-1} early-out sum.
// Uses sequential WaveActiveBallot across the 4 aligned quad lanes (avoids SPIR-V OpGroupNonUniformQuadSwap cliff
// and keeps only one uint4 ballot live at a time; WaveGetLaneCount() <= 32 folds b.y/z/w out on 32-lane waves).
bool LL_QuadUniformEarlyOut( float earlySum )
{
#if USE_WAVE_OPS
	const uint quadBase = WaveGetLaneIndex() & ~3u;
	const uint wordIdx = quadBase >> 5u;
	const uint bitShift = quadBase & 31u;
	const uint mDark = ( LL_SelectBallotWord( WaveActiveBallot( earlySum <= 0.0001 ), wordIdx ) >> bitShift ) & 0xFu;
	const uint mLit  = ( LL_SelectBallotWord( WaveActiveBallot( earlySum >= 5.9999 ), wordIdx ) >> bitShift ) & 0xFu;
	return ( ( mDark == 0xFu ) | ( mLit == 0xFu ) );
#else
	return ( earlySum <= 0.0001 ) || ( earlySum >= 5.9999 );
#endif
}

// Immediate-literal Vogel disk tap helpers (bit-identical to VOGEL64[0..15] without any array variable in DXIL or SPIR-V).
// rpbGrad is pre-clamped in magnitude to maxSlopeBias once per shadow row so clamp(receiver + dot, receiver - maxSlopeBias, receiver)
// simplifies algebraically to min(receiver + dot, receiver), eliminating rpbMinZ and 16 fmax instructions.
#define LL_TAP_CONST( tex, vx, vy ) \
	shadow += tex.SampleCmpLevelZero( s_Shadow, \
		shadowTexcoordAtlas + float2( (vx) * vBasis.x - (vy) * vBasis.y, (vx) * vBasis.y + (vy) * vBasis.x ), \
		min( receiver + (vx) * rpbGradV.x + (vy) * rpbGradV.y, receiver ) )

#define LL_TAPS_16_PROBE( tex ) \
	LL_TAP_CONST( tex,  0.707106769f,  0.0f ); \
	LL_TAP_CONST( tex,  1.01361215f,   3.23613811f ); \
	LL_TAP_CONST( tex, -3.05820107f,  -1.77409303f ); \
	LL_TAP_CONST( tex,  3.58891273f,  -0.7872141f ); \
	LL_TAP_CONST( tex, -2.19163084f,   3.11396122f ); \
	LL_TAP_CONST( tex, -0.503793538f, -3.90463734f )

#define LL_TAPS_16_REM( tex ) \
	LL_TAP_CONST( tex, -0.903119147f,  0.827270091f ); \
	LL_TAP_CONST( tex,  0.138348043f, -1.57507455f ); \
	LL_TAP_CONST( tex,  1.13812113f,   1.48481667f ); \
	LL_TAP_CONST( tex, -2.08883834f,  -0.369802952f ); \
	LL_TAP_CONST( tex,  1.97901297f,  -1.25837505f ); \
	LL_TAP_CONST( tex, -0.662406862f,  2.46195388f ); \
	LL_TAP_CONST( tex, -1.26162028f,  -2.43070245f ); \
	LL_TAP_CONST( tex,  2.73827434f,   1.00092638f ); \
	LL_TAP_CONST( tex, -2.84941339f,   1.17509294f ); \
	LL_TAP_CONST( tex,  1.37449706f,  -2.93440938f )

#define LL_TAPS_8( tex ) \
	LL_TAP_CONST( tex,  0.707106769f,  0.0f ); \
	LL_TAP_CONST( tex, -0.903119147f,  0.827270091f ); \
	LL_TAP_CONST( tex,  0.138348043f, -1.57507455f ); \
	LL_TAP_CONST( tex,  1.13812113f,   1.48481667f ); \
	LL_TAP_CONST( tex, -2.08883834f,  -0.369802952f ); \
	LL_TAP_CONST( tex,  1.97901297f,  -1.25837505f ); \
	LL_TAP_CONST( tex, -0.662406862f,  2.46195388f ); \
	LL_TAP_CONST( tex, -1.26162028f,  -2.43070245f )

static const float LL_VOGEL_COS24 = -0.737393716f;
static const float LL_VOGEL_SIN24 =  0.675463181f;

// WP-RR3 (T1.5 / RR-D7): Sample one placed shadow row (atlasRect.z >= 0.0) with analytical s.dPdx/s.dPdy
// receiver-plane depth bias (ZERO hardware ddx/ddy inside divergent Forward+ loops) and 6-tap {0, N-5..N-1}
// + SM 6.0 quad-agreement Vogel PCF early-out (0 wasted taps on miss).
// Reads t_ShadowRows[row] one float4 row at a time so all 20 floats of shadowRow_t are never simultaneously live.
float LL_SampleShadowRow( uint row, bool parallel, float4 P, float3 dPdx, float3 dPdy, float vogelInvSqrtSamples, float vogelSinPhi, float vogelCosPhi, float4 spotDir )
{
	const float4 atlasRect = t_ShadowRows[ row ].atlasRect;
	const bool useCache = ( atlasRect.x >= 1.5 );
	const float2 rectOrigin = float2( useCache ? ( atlasRect.x - 2.0 ) : atlasRect.x, atlasRect.y );
	const float atlasSize = atlasRect.z;
	const float biasScale = parallel ? pv.rpShadowBias.x : pv.rpShadowBias.y;

	// Stream worldToShadow[3, 0, 1, 2] one float4 at a time to keep peak live VGPRs minimal during projection & RPB Jacobian.
	const float rpbScale = pv.rpLightFroxelParms.y;
	const float4 rowW = t_ShadowRows[ row ].worldToShadow[3];
	const float clipW = dot( P, rowW );
	const float invW = 1.0 / clipW;
	const float dWdx = dot( dPdx, rowW.xyz );
	const float dWdy = dot( dPdy, rowW.xyz );

	const float4 rowX = t_ShadowRows[ row ].worldToShadow[0];
	const float tileX = dot( P, rowX ) * invW;
	const float dTdx_x = dot( dPdx, rowX.xyz ) - tileX * dWdx;
	const float dTdy_x = dot( dPdy, rowX.xyz ) - tileX * dWdy;

	const float4 rowY = t_ShadowRows[ row ].worldToShadow[1];
	const float tileY = dot( P, rowY ) * invW;
	const float dTdx_y = dot( dPdx, rowY.xyz ) - tileY * dWdx;
	const float dTdy_y = dot( dPdy, rowY.xyz ) - tileY * dWdy;

	const float4 rowZ = t_ShadowRows[ row ].worldToShadow[2];
	const float tileZ = dot( P, rowZ ) * invW;
	const float dTdx_z = dot( dPdx, rowZ.xyz ) - tileZ * dWdx;
	const float dTdy_z = dot( dPdy, rowZ.xyz ) - tileZ * dWdy;

	const float2 shadowTexcoordAtlas = float2( tileX, tileY ) * atlasSize + rectOrigin;
	const float receiver = tileZ * biasScale;

	const float maxSlopeBias = parallel ? 0.005 : min( 0.005, max( 1.0 - receiver, 0.0 ) * 0.08 );
	float2 dz_dTileUV = float2( 0.0, 0.0 );
	if( rpbScale > 0.0 && maxSlopeBias > 0.0 )
	{
		const float3 jac = cross( float3( dTdx_x, dTdx_y, dTdx_z ), float3( dTdy_x, dTdy_y, dTdy_z ) );
		if( abs( jac.z ) > 1e-12 * ( clipW * clipW ) )
		{
			dz_dTileUV = jac.xy * ( -1.0 / jac.z );
		}
	}

	const bool useRecordSamples = ( spotDir.x > 0.0 );
	const uint sampleCount = useRecordSamples ? min( uint( spotDir.x ), 64u ) : min( uint( pv.rpShadowFilter.x ), 64u );
	const float invSqrtSamples = useRecordSamples ? spotDir.y : vogelInvSqrtSamples;

	// TRACK J ( WP-J10 ): the light's step share ( the record's spotDir.w, 1 = today, 0.4 to 1 ): the taps never spread
	// wider than today's; a softness above 1 is a smaller map, picked on the CPU
	float filterStep = pv.rpShadowFilter.y * spotDir.w;
	if( useCache )
	{
		filterStep *= pv.rpRecordCounts.x;
	}
	float2 rpbGrad = dz_dTileUV * ( ( biasScale * filterStep * rpbScale ) / max( atlasSize, 1e-6 ) );
	const float rpbLen2 = dot( rpbGrad, rpbGrad );
	if( rpbLen2 > maxSlopeBias * maxSlopeBias )
	{
		rpbGrad *= maxSlopeBias * rsqrt( rpbLen2 );
	}

	const bool tileClamp = ( pv.rpRecordCounts.w > 0.5 );
	const float clampPad = useCache ? pv.rpRecordCounts.z : pv.rpRecordCounts.y;
	bool needsClamp = false;
	if( tileClamp )
	{
		const float clampMargin = filterStep * 1.001 + clampPad;
		needsClamp = !( all( shadowTexcoordAtlas >= rectOrigin + clampMargin )
					 && all( shadowTexcoordAtlas <= rectOrigin + atlasSize - clampMargin ) );
	}
	const bool earlyOutEnabled = ( pv.rpLightFroxelParms.w > 0.5 ) && ( sampleCount >= 12u );

	// Pre-rotate & pre-scale Vogel basis once per shadow row:
	//   jitter * filterStep = float2( v.x * vBasis.x - v.y * vBasis.y, v.x * vBasis.y + v.y * vBasis.x )
	//   tapZ = min( receiver + dot( rpbGradV, v ), receiver ) (rpbGrad pre-clamped to maxSlopeBias)
	const float2 vBasis = float2( vogelCosPhi, vogelSinPhi ) * ( invSqrtSamples * filterStep );
	const float2 rpbGradV = float2(
		( rpbGrad.x * vogelCosPhi + rpbGrad.y * vogelSinPhi ) * invSqrtSamples,
		( -rpbGrad.x * vogelSinPhi + rpbGrad.y * vogelCosPhi ) * invSqrtSamples );

	float shadow = 0.0;
	[branch]
	if( !needsClamp && sampleCount == 16u )
	{
		[branch]
		if( useCache )
		{
			LL_TAPS_16_PROBE( t_ShadowCacheAtlas );
			[branch]
			if( earlyOutEnabled && LL_QuadUniformEarlyOut( shadow ) )
			{
				return shadow * ( 1.0 / 6.0 );
			}
			LL_TAPS_16_REM( t_ShadowCacheAtlas );
		}
		else
		{
			LL_TAPS_16_PROBE( t_ShadowAtlas );
			[branch]
			if( earlyOutEnabled && LL_QuadUniformEarlyOut( shadow ) )
			{
				return shadow * ( 1.0 / 6.0 );
			}
			LL_TAPS_16_REM( t_ShadowAtlas );
		}
		return shadow * ( 1.0 / 16.0 );
	}
	else if( !needsClamp && sampleCount == 8u )
	{
		[branch]
		if( useCache )
		{
			LL_TAPS_8( t_ShadowCacheAtlas );
		}
		else
		{
			LL_TAPS_8( t_ShadowAtlas );
		}
		return shadow * ( 1.0 / 8.0 );
	}
	else
	{
		// Rare border-clamped or custom/LOD-scaled sampleCount fallback: rotation-recurrence Vogel (0 sincos in loop, 0 array).
		const float2 clampMin = tileClamp ? ( rectOrigin + clampPad ) : float2( -1e30, -1e30 );
		const float2 clampMax = tileClamp ? ( rectOrigin + atlasSize - clampPad ) : float2( 1e30, 1e30 );
		float2 dir = float2( 1.0, 0.0 );
		uint si = 0u;
		[loop]
		for( uint k = 0u; k < sampleCount; ++k )
		{
			const float2 v = dir * sqrt( float( si ) + 0.5 );
			const float2 tapUV = clamp( shadowTexcoordAtlas + float2( v.x * vBasis.x - v.y * vBasis.y, v.x * vBasis.y + v.y * vBasis.x ), clampMin, clampMax );
			const float tapZ = min( receiver + v.x * rpbGradV.x + v.y * rpbGradV.y, receiver );
			shadow += LL_TapShadowAtlas( useCache, tapUV, tapZ );
			if( earlyOutEnabled && k == 0u )
			{
				si = sampleCount - 5u;
				float sa, ca;
				sincos( 2.4 * float( si ), sa, ca );
				dir = float2( ca, sa );
			}
			else if( earlyOutEnabled && k == 5u )
			{
				if( LL_QuadUniformEarlyOut( shadow ) )
				{
					return shadow * ( 1.0 / 6.0 );
				}
				si = 1u;
				dir = float2( LL_VOGEL_COS24, LL_VOGEL_SIN24 );
			}
			else
			{
				si++;
				dir = float2( dir.x * LL_VOGEL_COS24 - dir.y * LL_VOGEL_SIN24, dir.x * LL_VOGEL_SIN24 + dir.y * LL_VOGEL_COS24 );
			}
		}
		return shadow / max( float( sampleCount ), 1.0 );
	}
}

#undef LL_TAP_CONST
#undef LL_TAPS_16_PROBE
#undef LL_TAPS_16_REM
#undef LL_TAPS_8

// Ultra-compact secondary sun cascade sampler (WP-RR3 F-10a): only runs in the trailing r_shadowCascadeBlend strip
// of parallel sun cascades (always t_ShadowAtlas per RR-G4). Streams t_ShadowRows[nextRowIdx] one row at a time,
// single loop, 1 SampleCmpLevelZero, 0 sincos, 0 ballot copy.
float LL_SampleSunCascadeBlendRow( uint nextRowIdx, float4 P, float3 dPdx, float3 dPdy, float vogelInvSqrtSamples, float vogelSinPhi, float vogelCosPhi, float4 spotDir, out bool outValid )
{
	outValid = false;
	const float4 atlasRect = t_ShadowRows[ nextRowIdx ].atlasRect;
	const float atlasSize = atlasRect.z;
	if( atlasSize < 0.0 )
	{
		return 1.0;
	}
	const float4 rowW = t_ShadowRows[ nextRowIdx ].worldToShadow[3];
	const float nextW = dot( P, rowW );
	if( nextW <= 1e-6 )
	{
		return 1.0;
	}
	const float invNextW = 1.0 / nextW;
	const float rpbScale = pv.rpLightFroxelParms.y;
	const float dWdx = dot( dPdx, rowW.xyz );
	const float dWdy = dot( dPdy, rowW.xyz );

	const float4 rowX = t_ShadowRows[ nextRowIdx ].worldToShadow[0];
	const float tileX = dot( P, rowX ) * invNextW;
	const float dTdx_x = dot( dPdx, rowX.xyz ) - tileX * dWdx;
	const float dTdy_x = dot( dPdy, rowX.xyz ) - tileX * dWdy;

	const float4 rowY = t_ShadowRows[ nextRowIdx ].worldToShadow[1];
	const float tileY = dot( P, rowY ) * invNextW;
	const float dTdx_y = dot( dPdx, rowY.xyz ) - tileY * dWdx;
	const float dTdy_y = dot( dPdy, rowY.xyz ) - tileY * dWdy;

	const float4 rowZ = t_ShadowRows[ nextRowIdx ].worldToShadow[2];
	const float tileZ = dot( P, rowZ ) * invNextW;
	const float dTdx_z = dot( dPdx, rowZ.xyz ) - tileZ * dWdx;
	const float dTdy_z = dot( dPdy, rowZ.xyz ) - tileZ * dWdy;

	if( !( tileX > 0.005 && tileX < 0.995 && tileY > 0.005 && tileY < 0.995 && tileZ > 0.0 && tileZ < 1.0 ) )
	{
		return 1.0;
	}
	outValid = true;

	const float2 rectOrigin = float2( ( atlasRect.x >= 1.5 ) ? ( atlasRect.x - 2.0 ) : atlasRect.x, atlasRect.y );
	const float biasScale = pv.rpShadowBias.x;
	const float2 shadowTexcoordAtlas = float2( tileX, tileY ) * atlasSize + rectOrigin;
	const float receiver = tileZ * biasScale;

	float2 dz_dTileUV = float2( 0.0, 0.0 );
	if( rpbScale > 0.0 )
	{
		const float3 jac = cross( float3( dTdx_x, dTdx_y, dTdx_z ), float3( dTdy_x, dTdy_y, dTdy_z ) );
		if( abs( jac.z ) > 1e-12 * ( nextW * nextW ) )
		{
			dz_dTileUV = jac.xy * ( -1.0 / jac.z );
		}
	}

	const bool useRecordSamples = ( spotDir.x > 0.0 );
	const uint sampleCount = useRecordSamples ? min( uint( spotDir.x ), 64u ) : min( uint( pv.rpShadowFilter.x ), 64u );
	const float invSqrtSamples = useRecordSamples ? spotDir.y : vogelInvSqrtSamples;
	const float filterStep = pv.rpShadowFilter.y * spotDir.w;
	float2 rpbGrad = dz_dTileUV * ( ( biasScale * filterStep * rpbScale ) / max( atlasSize, 1e-6 ) );
	const float rpbLen2 = dot( rpbGrad, rpbGrad );
	if( rpbLen2 > 0.005 * 0.005 )
	{
		rpbGrad *= 0.005 * rsqrt( rpbLen2 );
	}
	const float2 vBasis = float2( vogelCosPhi, vogelSinPhi ) * ( invSqrtSamples * filterStep );
	const float2 rpbGradV = float2(
		( rpbGrad.x * vogelCosPhi + rpbGrad.y * vogelSinPhi ) * invSqrtSamples,
		( -rpbGrad.x * vogelSinPhi + rpbGrad.y * vogelCosPhi ) * invSqrtSamples );
	const bool tileClamp = ( pv.rpRecordCounts.w > 0.5 );
	const float clampPad = pv.rpRecordCounts.y;
	const float2 clampMin = tileClamp ? ( rectOrigin + clampPad ) : float2( -1e30, -1e30 );
	const float2 clampMax = tileClamp ? ( rectOrigin + atlasSize - clampPad ) : float2( 1e30, 1e30 );
	const bool earlyOutEnabled = ( pv.rpLightFroxelParms.w > 0.5 ) && ( sampleCount >= 12u );
	float shadow = 0.0;
	float2 dir = float2( 1.0, 0.0 );
	uint si = 0u;
	[loop]
	for( uint k = 0u; k < sampleCount; ++k )
	{
		const float2 v = dir * sqrt( float( si ) + 0.5 );
		const float2 tapUV = clamp( shadowTexcoordAtlas + float2( v.x * vBasis.x - v.y * vBasis.y, v.x * vBasis.y + v.y * vBasis.x ), clampMin, clampMax );
		const float tapZ = min( receiver + v.x * rpbGradV.x + v.y * rpbGradV.y, receiver );
		shadow += t_ShadowAtlas.SampleCmpLevelZero( s_Shadow, tapUV, tapZ );
		if( earlyOutEnabled && k == 0u )
		{
			si = sampleCount - 5u;
			float sa, ca;
			sincos( 2.4 * float( si ), sa, ca );
			dir = float2( ca, sa );
		}
		else if( earlyOutEnabled && k == 5u )
		{
			if( LL_QuadUniformEarlyOut( shadow ) )
			{
				return shadow * ( 1.0 / 6.0 );
			}
			si = 1u;
			dir = float2( LL_VOGEL_COS24, LL_VOGEL_SIN24 );
		}
		else
		{
			si++;
			dir = float2( dir.x * LL_VOGEL_COS24 - dir.y * LL_VOGEL_SIN24, dir.x * LL_VOGEL_SIN24 + dir.y * LL_VOGEL_COS24 );
		}
	}
	return shadow / max( float( sampleCount ), 1.0 );
}

// One record's shadow at a point: the legacy pass's lookup of the atlas ( interactionSM.ps.hlsl's atlas branch ) from
// the record's rows. Returns the lit share, 1 where the light is unshadowed at the point; whether the light is on the
// shadow-map body is LL_RecordShadowBody's. shadowRow and flags are the record's; P is the point in the relative frame;
// toLight the direction itself ( origin - point ), which picks a point light's face; viewDepth the point's distance
// along the view axis, which picks the sun's cascade; vogelInvSqrtSamples, vogelSinPhi and vogelCosPhi are the filter's
// set-up at the pixel ( LL_SURFACE ). A function of its own so that a pass without a surface can take a light's shadow
// alone ( not the froxel inject, which cannot include this file )
float LL_RecordShadowEx( uint lightIdx, int shadowRow, uint flags, float4 P, float3 dPdx, float3 dPdy, float3 toLight, float viewDepth, float vogelInvSqrtSamples, float vogelSinPhi, float vogelCosPhi, out float outRaw, out bool outTapped, out float outFade, out uint outRow, out bool outBeyond )
{
	outRaw = 1.0;
	outTapped = false;
	outFade = 0.0;
	outRow = 0u;
	outBeyond = false;
	// the shadow rows: one for a projected light, six for a point light, one per cascade for the sun. A row without a
	// place leaves the light unshadowed there; a light none of whose maps has a place is on the plain body, as the
	// legacy pass binds the plain program then
	float shadow = 1.0;
	if( shadowRow >= 0 )
	{
		uint row = uint( shadowRow );
		const bool parallel = ( flags & RLF_PARALLEL ) != 0;
		bool beyondCascades = false;
		if( parallel )
		{
			// F4: the sun, the one parallel light the lists hold ( record 0 ). interactionSM.ps.hlsl's LIGHT_PARALLEL
			// select: the first cascade whose far end lies beyond the point, else the last; past the last one's far end
			// the light is unshadowed, on the shadow-map body. A sun's row holds its cascade's far end in w ( C2; the
			// last row the view's shadowCascadeFar ), and rpShadowBias.z is the count of its rows. Tested before the
			// point light's face: a parallel light is a point light too in this engine
			const uint cascades = uint( pv.rpShadowBias.z );
			uint c = 0u;
			while( c + 1u < cascades && viewDepth >= t_ShadowRows[ row + c ].atlasRect.w )
			{
				c++;
			}
			row += c;
			beyondCascades = viewDepth > t_ShadowRows[ row ].atlasRect.w;		// only the last cascade can be passed
		}
		else if( ( flags & RLF_POINT ) != 0 )
		{
			row += LL_PointLightFace( toLight );
		}
		outRow = row;
		outBeyond = beyondCascades;
		const float rowAtlasZ = t_ShadowRows[ row ].atlasRect.z;
		// The body follows the LIGHT, as the legacy pass binds its program per light: -2 marks a row whose own face
		// or cascade was not drawn while the light's maps have places. The shadow-map body then, unshadowed
		if( rowAtlasZ >= 0.0 && !beyondCascades )
		{
			outTapped = true;
			const float rowAtlasW = t_ShadowRows[ row ].atlasRect.w;
			shadow = LL_SampleShadowRow( row, parallel, P, dPdx, dPdy, vogelInvSqrtSamples, vogelSinPhi, vogelCosPhi, t_LightRecords[ lightIdx ].spotDir );
			// WP-RR3 (F-10a): smooth cascade transition blend over the trailing r_shadowCascadeBlend fraction of cascade c.
			// Re-derives c = row - uint(shadowRow) and cascades from pv so neither c, cascades, nor spotDir cross LL_SampleShadowRow!
			const float blendFrac = pv.rpLightFroxelParms.x;
			[branch]
			if( parallel && blendFrac > 0.0 )
			{
				const uint c = row - uint( shadowRow );
				if( ( c + 1u ) < uint( pv.rpShadowBias.z ) )
				{
					const float cNear = ( c > 0u ) ? t_ShadowRows[ row - 1u ].atlasRect.w : 0.0;
					const float cFar = rowAtlasW;
					const float blendSpan = ( cFar - cNear ) * blendFrac;
					if( blendSpan > 1e-4 && viewDepth > ( cFar - blendSpan ) )
					{
						bool nextValid = false;
						const float shadowNext = LL_SampleSunCascadeBlendRow( row + 1u, P, dPdx, dPdy, vogelInvSqrtSamples, vogelSinPhi, vogelCosPhi, t_LightRecords[ lightIdx ].spotDir, nextValid );
						if( nextValid )
						{
							const float tBlend = smoothstep( cFar - blendSpan, cFar, viewDepth );
							shadow = lerp( shadow, shadowNext, tBlend );
						}
					}
				}
			}
			outRaw = shadow;
			// the fade of a light on its last shadow LOD: a row's w, but a sun's rows hold their cascade's far end
			// there, and the sun's fade comes in rpShadowBias.w ( the legacy pass's rpJitterTexScale.z )
			outFade = parallel ? pv.rpShadowBias.w : rowAtlasW;
			shadow = saturate( max( shadow, outFade ) );
		}
	}
	return shadow;
}

float LL_RecordShadow( uint lightIdx, int shadowRow, uint flags, float4 P, float3 dPdx, float3 dPdy, float3 toLight, float viewDepth, float vogelInvSqrtSamples, float vogelSinPhi, float vogelCosPhi )
{
	float unusedRaw, unusedFade;
	bool unusedTapped, unusedBeyond;
	uint unusedRow;
	return LL_RecordShadowEx( lightIdx, shadowRow, flags, P, dPdx, dPdy, toLight, viewDepth, vogelInvSqrtSamples, vogelSinPhi, vogelCosPhi, unusedRaw, unusedTapped, unusedFade, unusedRow, unusedBeyond );
}

#if defined( USE_SSS ) && USE_SSS

float3 LL_EvalLightColorSSS( recordLight_t L, LL_SURFACE s, float4 P, float projS, float projT, float projQ, float fallS, bool emOn, out bool outCausticDbg, out float3 outCausticVal )
{
	outCausticDbg = false;
	outCausticVal = float3( 0.0, 0.0, 0.0 );
	float3 lightFalloffRGB;
	float3 lightProjRGB;
	if( emOn )
	{
		float3 emFootprint = float3( 0.0, 0.0, 0.0 );
		if( EMHasPattern( L.emitter[0], L.emitter[2] ) )
		{
			const float3 emAxis = 2.0 * EMPatternAxisScale( L.emitter[0] );
			const float3 emDx = LL_EmitterPatternStep( L, s.dPdx ) * emAxis;
			const float3 emDy = LL_EmitterPatternStep( L, s.dPdy ) * emAxis;
			emFootprint = abs( emDx ) + abs( emDy );
		}
		bool emEarlyOut;
		EMEvaluateFootprint( float4( fallS, 0.5, 0.0, 1.0 ), float4( projS, projT, 0.0, projQ ), emFootprint, L.emitter[0], L.emitter[1], L.emitter[2], lightFalloffRGB, lightProjRGB, emEarlyOut );
	}
	else
	{
		const float invQ = 1.0 / projQ;
		const float2 projUV = float2( projS, projT ) * invQ;
		const float dQdx = dot( s.dPdx, L.lightProject[2].xyz );
		const float dQdy = dot( s.dPdy, L.lightProject[2].xyz );
		const float2 projDx = ( float2( dot( s.dPdx, L.lightProject[0].xyz ), dot( s.dPdx, L.lightProject[1].xyz ) ) - projUV * dQdx ) * invQ;
		const float2 projDy = ( float2( dot( s.dPdy, L.lightProject[0].xyz ), dot( s.dPdy, L.lightProject[1].xyz ) ) - projUV * dQdy ) * invQ;
		const float2 fallUV = float2( fallS, 0.5 );
		const float2 fallDx = float2( dot( s.dPdx, L.lightProject[3].xyz ), 0.0 );
		const float2 fallDy = float2( dot( s.dPdy, L.lightProject[3].xyz ), 0.0 );
		lightProjRGB = t_DefaultProjection.SampleGrad( s_LightBorder, projUV, projDx, projDy ).xyz;
		if( ( L.flags & RLF_POINT ) != 0 )
		{
			lightFalloffRGB = t_PointFalloff.SampleGrad( s_LightBorder, fallUV, fallDx, fallDy ).xyz;
		}
		else
		{
			lightFalloffRGB = t_ProjectedFalloff.SampleGrad( s_LightBorder, fallUV, fallDx, fallDy ).xyz;
		}
	}
	float3 lightColor = emOn ? ( lightProjRGB * lightFalloffRGB ) : sRGBToLinearRGB( lightProjRGB * lightFalloffRGB );
#if MS_LIVE && !USE_TRANSLUCENT
	[branch]
	if( ( uint( pcSurf.rpSurfLights.w ) & LLF_CAUSTIC ) != 0u && ( L.flags & RLF_CAUSTIC ) != 0u && pv.rpLightFroxelParms.z > 0.0 )
	{
		int cDbgMode = 0;
		const float3 causticEval = CausticsEvaluate( L, P.xyz, s.dPdx, s.dPdy, pv.rpLightFroxelParms.z, cDbgMode );
		if( cDbgMode == 0 )
		{
			lightColor *= causticEval;
		}
		else
		{
			outCausticDbg = true;
			outCausticVal = causticEval;
		}
	}
#endif
	return lightColor;
}
#endif
// ---- TRACK J ( WP-J33 ) ----
#else
// the bake's own ( declared here, defined by the bake program after this file ): the body and the shadow by a ray
bool LL_BakeShadowBody( recordLight_t L );
float LL_BakeShadow( recordLight_t L, LL_SURFACE s, float3 toLight );
float LL_BakeMicroShadowStrength();		// WP-J9 at the GTAO merge: r_aoMicroShadows, from the bake's constants
#endif
// ---- END TRACK J ----

// One record's light at this pixel: what the legacy pass adds for the pair ( surface, light ). Two bodies ( D48 ):
// a light whose shadow map has a place in the atlas takes interactionSM.ps.hlsl's ( contrast up to 1.0, the horizon
// bend, the shadow ), every other light interaction.ps.hlsl's ( contrast up to 1.2, no bend ); on both an emitter's
// output stays linear and the images are decoded ( //puncho - reconcile: emitter in place of the math light ).
// The two vectors are the legacy vertex stages' interpolants: the view vector comes
// interpolated from the forward vertex stage, and the light vector is frame . origin - frame . position, whose two
// halves interpolate exactly as the legacy product does. Outside the light's volume the result is exactly zero, so
// the two loops add the same terms.
float3 LL_EvaluateRecord( uint r, LL_SURFACE s )
{
	// the light's texgens at the pixel: projection S, T, Q and the falloff ( the legacy vertex stages' texcoord3 and
	// texcoord2 ). Outside the light's volume the light is exactly zero ( the two loops then add the same terms )
	const float4 P = float4( s.position, 1.0 );
	float projS, projT, projQ, fallS;
	if( !LL_RecordPlanes( r, P, projS, projT, projQ, fallS ) )
	{
		return float3( 0.0, 0.0, 0.0 );
	}
	// Read only minimal fields of t_LightRecords[r] before shadow sampling so lightProject[0..3] (16 floats),
	// emitter[0..2] (12 floats), color (4 floats), and ids (4 floats) never cross PCF shadow taps!
	const uint lFlags = t_LightRecords[ r ].flags;
	const float3 lightOrigin = t_LightRecords[ r ].originInvRadiusSq.xyz;

	// ---- MS ( S-a F1 ) ----
	// the light vector in the vertex frame: interaction.vs.hlsl's frame . ( origin - position ), interpolated. The
	// frame is linear in the pixel and the origin is one for the draw, so frame . origin interpolates as the product
	// does; frame . position was formed per vertex. Normalised per pixel, as the legacy pixel stage does
	const float3 toLight = lightOrigin - s.position;		// the direction itself, for the shadow face
	const float3 lightVector = normalize( float3( dot( s.tangent, lightOrigin ), dot( s.bitangent, lightOrigin ), dot( s.normal, lightOrigin ) ) - s.positionTS );

// ---- TRACK J ( WP-J33 ): the bake decides the body from the record ( every shadow-casting light is shadowed by rays ) ----
#ifndef LL_BAKE_RAYTRACE
// ---- END TRACK J ----
	// Wave 3 ( F4 ): hoisted LL_RecordShadowBody( L.shadowRow ) from R_BuildShadowRows
	const bool shadowBody = ( ( lFlags & RLF_SHADOW_BODY ) != 0u );
// ---- TRACK J ( WP-J33 ) ----
#else
	const bool shadowBody = LL_BakeShadowBody( t_LightRecords[ r ] );
#endif
// ---- END TRACK J ----
	// the body's normal; the shadow-map body bends it towards the vertex normal near the horizon, for ldotN only
#if LL_COMPACT_SURFACE
	const float3 n = s.nPlain;
#else
	const float3 n = shadowBody ? s.nShadowed : s.nPlain;
	const float vdotN = shadowBody ? s.vdotNShadowed : s.vdotNPlain;
#endif
#if defined( USE_SSS ) && USE_SSS && !defined( LL_BAKE_RAYTRACE )
	int j14Class = 0;
	float j14Str = 0.0;
	float j14Thick = 0.0;
	SssDecodeJ14( pc.rpSlotParms, j14Class, j14Str, j14Thick );
	const float slotSssStr = pc.rpSlotParms.x;
	const float slotSssBleed = pc.rpSlotParms.y;
	const bool isBackLit = ( j14Class == 4 ) ? ( lightVector.z * s.viewTS.z < 0.0 ) : ( lightVector.z < 0.0 );
	[branch]
	if( isBackLit )
	{
		if( !shadowBody || ( j14Class == 0 && s.sssProfileId == 0u ) )
		{
			return float3( 0.0, 0.0, 0.0 );
		}
		const recordLight_t L = t_LightRecords[ r ];
		bool emOnBack = false;
		if( ( L.flags & RLF_EMITTER ) != 0 )
		{
			emOnBack = ( int( L.emitter[0].x + 0.5 ) >= 8 );
		}
		if( emOnBack && EMShouldEarlyOut( float4( fallS, 0.5, 0.0, 1.0 ), float4( projS, projT, 0.0, projQ ), L.emitter[0], L.emitter[1] ) )
		{
			return float3( 0.0, 0.0, 0.0 );
		}
		float lfTrans = 1.0;
		[branch]
		if( ( uint( pcSurf.rpSurfLights.w ) & LLF_LIGHTFROXEL ) != 0u && ( L.flags & RLF_LIGHTFROXEL ) != 0u )
		{
			lfTrans = LF_Transmittance( t_LightFroxelRows, t_LightFroxelAtlas, s_LinearClamp, uint( L.ids.w + 0.5 ), P.xyz );
		}
		const float sssMask = ( slotSssStr > 0.0 ) ? s.sssSlotAlpha : 1.0;
		float3 j14Add = float3( 0.0, 0.0, 0.0 );
		float shadowTrans = 0.0;
		if( j14Class > 0 )
		{
			const float toLightLen = length( toLight );
			const float j14Step = ( ( L.flags & RLF_PARALLEL ) != 0u ) ? j14Thick : min( j14Thick, toLightLen * 0.5 );
			const float4 Pshadow = ( j14Class <= 3 && toLightLen > 1e-6 ) ? float4( P.xyz + ( toLight / toLightLen ) * j14Step, 1.0 ) : P;
			float rawSh, fadeSh;
			bool tappedSh, beyondSh;
			uint rowIdxSh;
			LL_RecordShadowEx( r, L.shadowRow, L.flags, Pshadow, s.dPdx, s.dPdy, toLight, s.viewDepth, s.vogelInvSqrtSamples, s.vogelSinPhi, s.vogelCosPhi, rawSh, tappedSh, fadeSh, rowIdxSh, beyondSh );
			shadowTrans = ( j14Class == 4 ) ? ( tappedSh ? saturate( max( rawSh, fadeSh ) ) : 1.0 ) : ( tappedSh ? ( saturate( 2.0 * rawSh - 1.0 ) * ( 1.0 - fadeSh ) ) : 0.0 );
			const float3 nRef = ( j14Class == 4 && s.viewTS.z < 0.0 ) ? -n : n;
			j14Add = SssEvalJ14Term( j14Class, j14Str * sssMask, nRef, lightVector, s.viewTS ) * ( shadowTrans * lfTrans );
		}
		float3 sssAdd = float3( 0.0, 0.0, 0.0 );
		float dbgChord = 0.0;
		bool hasValidSss = false;
		if( s.sssProfileId > 0u && j14Class != 4 )
		{
			const sssProfile_t profile = t_SssProfiles[ min( s.sssProfileId, 63u ) ];
			if( profile.color_mode.w > 0.5 && L.shadowRow >= 0 )
			{
				const bool parallel = ( L.flags & RLF_PARALLEL ) != 0u;
				uint row = uint( L.shadowRow );
				bool beyond = false;
				if( parallel )
				{
					const uint cascades = uint( pv.rpShadowBias.z );
					uint c = 0u;
					while( c + 1u < cascades && s.viewDepth >= t_ShadowRows[ row + c ].atlasRect.w )
					{
						c++;
					}
					row += c;
					beyond = s.viewDepth > t_ShadowRows[ row ].atlasRect.w;
				}
				else if( ( L.flags & RLF_POINT ) != 0u )
				{
					row += LL_PointLightFace( toLight );
				}
				const shadowRow_t R = t_ShadowRows[ row ];
				if( R.atlasRect.z >= 0.0 && !beyond )
				{
					const float nLen2 = dot( s.normal, s.normal );
					const float3 gN = ( nLen2 > 1e-8 ) ? ( s.normal * rsqrt( nLen2 ) ) : float3( 0.0, 0.0, 1.0 );
					const float4 Pshrunk = float4( P.xyz - 0.08 * gN, 1.0 );
					if( dot( R.worldToShadow[3], Pshrunk ) > 1e-6 )
					{
						const float2 uvCaster = LL_ShadowRowCoord( R, Pshrunk, 1.0 ).xy;
						bool zValid = false;
						const float2 rectOrigin = LL_ShadowRowOrigin( R );
						const float2 rectSize = float2( R.atlasRect.z, R.atlasRect.z );
						const float zMap = LL_ShadowRowUsesCache( R )
							? SssSampleShadowDepthBilinear( t_ShadowCacheAtlas, uvCaster, rectOrigin, rectSize, zValid )
							: SssSampleShadowDepthBilinear( t_ShadowAtlas, uvCaster, rectOrigin, rectSize, zValid );
						if( zValid )
						{
							const float d0 = SssComputeChordThickness( R.worldToShadow[2], R.worldToShadow[3], P, length( toLight ), zMap, L.spotDir.z, parallel );
							if( d0 < 1e5 )
							{
								const float dEff = max( d0, profile.slabA_dMin.w );
								const float fade = parallel ? pv.rpShadowBias.w : R.atlasRect.w;
								const float back = saturate( -dot( n, lightVector ) );
								const float3 Tslab = SssEvalSlabTransmittance( profile, dEff, dot( s.viewTS, -lightVector ) );
								sssAdd = Tslab * ( back * ( 1.0 - fade ) * lfTrans * sssMask ) * saturate( 1.0 - s.specularColor );
								dbgChord = saturate( dEff / 4.0 );
								hasValidSss = true;
							}
						}
					}
				}
			}
		}
		if( s.sssDebugMode == 2u )
		{
			const float dOut = hasValidSss ? dbgChord : shadowTrans;
			return float3( dOut, dOut, dOut );
		}
		if( s.sssDebugMode == 3u )
		{
			return ( slotSssStr > 0.0 ) ? float3( s.sssSlotAlpha, 0.0, 0.0 ) : float3( 0.0, 0.0, 0.0 );
		}
		const float3 totalTrans = j14Add + sssAdd;
		if( all( totalTrans <= 0.0 ) )
		{
			return float3( 0.0, 0.0, 0.0 );
		}
		bool causticDbg = false;
		float3 causticVal = float3( 0.0, 0.0, 0.0 );
		const float3 backLightColor = LL_EvalLightColorSSS( L, s, P, projS, projT, projQ, fallS, emOnBack, causticDbg, causticVal );
		if( causticDbg )
		{
			return causticVal;
		}
		const float3 backDiffMod = L.color.rgb * s.diffuseStage;
		const float3 backDiffCol = ( ( L.flags & RLF_NOSPECULAR ) != 0 ) ? s.diffuseNoSpecular : s.diffuseColor;
		return totalTrans * backDiffCol * backDiffMod * backLightColor * s.vertexColor;
	}
	if( s.sssDebugMode == 1u || s.sssDebugMode == 2u )
	{
		return float3( 0.0, 0.0, 0.0 );
	}
#endif
	// ---- MS ( S-b2 BEND ) ----
#if MS_LIVE
	float3 N_lit = n;
#endif
	float ldotN;
	if( shadowBody )
	{
#if MS_LIVE
		const float horizonBlendStrength = pv.rpShadingTune.x;
		const float horizonBlendOffset = pv.rpShadingTune.y;
		const float NbL = dot( n, lightVector );
		const float NgL = lightVector.z;
		if( ( horizonBlendStrength > 0.0 ) && ( NbL < horizonBlendOffset ) && ( NgL > 0.0 ) )
		{
			const float blend = saturate( ( horizonBlendOffset - NbL ) * horizonBlendStrength / max( NgL, 0.001 ) );
			N_lit = normalize( lerp( n, float3( 0.0, 0.0, 1.0 ), blend ) );
		}
		ldotN = saturate( dot( N_lit, lightVector ) );
#elif MS_DEF
		// the _def rows ( and the light-grid bake by rays, compiled as them ): r_horizonBendStrength 0 by the owner's defaults of
		// 2026-12-05, no bend ( the _ext arm's test fails at 0 )
		ldotN = saturate( dot( n, lightVector ) );
#else
		const float horizonBlendStrength = 2.5;
		const float horizonBlendOffset = 0.15;
		const float NbL = dot( n, lightVector );
		const float NgL = lightVector.z;
		float3 N_lit = n;
		if( ( NbL < horizonBlendOffset ) && ( NgL > 0.0 ) )
		{
			const float blend = saturate( ( horizonBlendOffset - NbL ) * horizonBlendStrength / max( NgL, 0.001 ) );
			N_lit = normalize( lerp( n, float3( 0.0, 0.0, 1.0 ), blend ) );
		}
		ldotN = saturate( dot( N_lit, lightVector ) );
#endif
	}
	else
	{
		ldotN = saturate( dot( n, lightVector ) );
	}
	// ---- END MS ----
	// ---- MS ( S2 ) ----
#if MS_LIVE
	float facingGate = 1.0;
	if( ( uint( round( pc.rpShading.z ) ) & 1u ) != 0u )
	{
		facingGate = saturate( 1.0 + MS_FACING_STEEPNESS * lightVector.z );
		if( facingGate <= 0.0 )
		{
			return float3( 0.0, 0.0, 0.0 );
		}
	}
#elif MS_DEF
	// the _def rows: S2 on by ruling. Compare directly against -1/MS_FACING_STEEPNESS so DXC does not CSE
	// (1 + MS_FACING_STEEPNESS * lightVector.z) and hold an extra VGPR live across the shadow taps.
	if( !( lightVector.z > ( -1.0 / MS_FACING_STEEPNESS ) ) )
	{
		return float3( 0.0, 0.0, 0.0 );
	}
#endif
	// ---- END MS ----
	if( ldotN <= 0.0 )
	{
		return float3( 0.0, 0.0, 0.0 );
	}
	// ---- END MS ----

	//puncho start - reconcile: emitter in place of the math light. The interaction shaders' call, the same
	// interpolants: texcoord2 = ( falloff S, 0.5, 0, 1 ) and texcoord3 = ( S, T, 0, Q ), from the same planes ( an
	// emitter's are its box, so Q is 1 ) and the same lanes ( viewEmitter_t::parms, r_showEmitters included ).
	// F3 ( D61 ): the core with an explicit footprint. The interaction shaders take the pattern's footprint as
	// fwidth of its position; a screen derivative is defined only where every pixel of a quad reaches it, which
	// the Z-bin loop cannot promise ( each pixel walks its own bits ). The pattern's position is affine in the
	// pixel's position ( 2 * texgen - 1, scaled per axis ), so its screen step follows from the position's
	// derivatives, which main takes once outside every loop, and the directions of the three planes. Nothing
	// here takes a derivative, so the call stands BEHIND the volume's return: a pixel outside an emitter's
	// volume pays nothing for it
	bool emOn = false;
	if( ( lFlags & RLF_EMITTER ) != 0 )
	{
		const float4 em0Check = t_LightRecords[ r ].emitter[0];
		emOn = ( int( em0Check.x + 0.5 ) >= 8 );
		// EMShouldEarlyOut is the same test as the core's emEarlyOut ( mode 24 and falloff * mask 0 ), without the
		// pattern: interactionSM.ps.hlsl returns black there before its shadow taps ( r_emitterEarlyOut ), and the
		// light is zero there on both bodies, so leaving here skips the taps and changes nothing
		if( emOn && EMShouldEarlyOut( float4( fallS, 0.5, 0.0, 1.0 ), float4( projS, projT, 0.0, projQ ), em0Check, t_LightRecords[ r ].emitter[1] ) )
		{
			return float3( 0.0, 0.0, 0.0 );
		}
	}
	//puncho end

	// ---- MS ( S-a F1 ) ----
// ---- TRACK J ( WP-J33 ): the shadow by a shadow ray ----
#ifndef LL_BAKE_RAYTRACE
// ---- END TRACK J ----
#if LL_COMPACT_SURFACE
	const float vogelInvSqrtSamples = rsqrt( max( pv.rpShadowFilter.x, 1.0 ) );
	float shadow = shadowBody ? LL_RecordShadow( r, t_LightRecords[ r ].shadowRow, lFlags, P, s.dPdx, s.dPdy, toLight, s.viewDepth, vogelInvSqrtSamples, s.vogelSinPhi, s.vogelCosPhi ) : 1.0;
#else
	float shadow = shadowBody ? LL_RecordShadow( r, t_LightRecords[ r ].shadowRow, lFlags, P, s.dPdx, s.dPdy, toLight, s.viewDepth, s.vogelInvSqrtSamples, s.vogelSinPhi, s.vogelCosPhi ) : 1.0;
#endif
	// WP-L1: per-light volumetric media transmittance (skipped when LLF_LIGHTFROXEL == 0 or RLF_LIGHTFROXEL == 0 or in irradiance bake)
	[branch]
	if( ( uint( pcSurf.rpSurfLights.w ) & LLF_LIGHTFROXEL ) != 0u && ( lFlags & RLF_LIGHTFROXEL ) != 0u )
	{
		shadow *= LF_Transmittance( t_LightFroxelRows, t_LightFroxelAtlas, s_LinearClamp, uint( t_LightRecords[ r ].ids.w + 0.5 ), P.xyz );
	}
	// F2: the taps were the cost, and every term below is multiplied by shadow, so a point wholly in shadow
	// adds nothing ( the same exit the bake has below )
	if( shadow <= 0.0 )
	{
		return float3( 0.0, 0.0, 0.0 );
	}
#if defined( USE_SSS ) && USE_SSS && !defined( LL_BAKE_RAYTRACE )
	if( s.sssDebugMode == 3u )
	{
		return ( slotSssStr > 0.0 ) ? ( SssFrontSlotWrap( n, lightVector, s.sssSlotAlpha, slotSssStr, slotSssBleed, ldotN ) * shadow ) : float3( 0.0, 0.0, 0.0 );
	}
#endif
#if defined( USE_SLOT_MODE ) && USE_SLOT_MODE == 2 && !defined( LL_BAKE_RAYTRACE )
	shadow *= SlotPomSelfShadow( s.slotUv, s.slotHeight, lightVector, pc.rpSlotParms, s.slotMip, s.slotFade, t_Specular, s_Material );
	if( shadow <= 0.0 )
	{
		return float3( 0.0, 0.0, 0.0 );
	}
#endif
// ---- TRACK J ( WP-J33 ) ----
#else
	const recordLight_t Lbake = t_LightRecords[ r ];
	// WP-J33 review stage 2 ( half B, 2 ): a bake pays for a shadow ray, not for taps: the light's two images first, the same
	// reads as below, and no ray where their product is 0 ( the result is then 0 by the last line's product, the same bytes;
	// a non-finite product is not 0 and goes on )
	if( shadowBody && !emOn )
	{
		const float bkInvQ = 1.0 / projQ;
		const float2 bkProjUV = float2( projS, projT ) * bkInvQ;
		const float bkQdx = dot( s.dPdx, Lbake.lightProject[2].xyz );
		const float bkQdy = dot( s.dPdy, Lbake.lightProject[2].xyz );
		const float2 bkProjDx = ( float2( dot( s.dPdx, Lbake.lightProject[0].xyz ), dot( s.dPdx, Lbake.lightProject[1].xyz ) ) - bkProjUV * bkQdx ) * bkInvQ;
		const float2 bkProjDy = ( float2( dot( s.dPdy, Lbake.lightProject[0].xyz ), dot( s.dPdy, Lbake.lightProject[1].xyz ) ) - bkProjUV * bkQdy ) * bkInvQ;
		const float2 bkFallUV = float2( fallS, 0.5 );
		const float2 bkFallDx = float2( dot( s.dPdx, Lbake.lightProject[3].xyz ), 0.0 );
		const float2 bkFallDy = float2( dot( s.dPdy, Lbake.lightProject[3].xyz ), 0.0 );
		const float3 bkProj = t_DefaultProjection.SampleGrad( s_LightBorder, bkProjUV, bkProjDx, bkProjDy ).xyz;
		const float3 bkFall = ( ( lFlags & RLF_POINT ) != 0 ) ? t_PointFalloff.SampleGrad( s_LightBorder, bkFallUV, bkFallDx, bkFallDy ).xyz
							  : t_ProjectedFalloff.SampleGrad( s_LightBorder, bkFallUV, bkFallDx, bkFallDy ).xyz;
		if( all( bkProj * bkFall == 0.0 ) )
		{
			return float3( 0.0, 0.0, 0.0 );
		}
	}
	const float shadow = shadowBody ? LL_BakeShadow( Lbake, s, toLight ) : 1.0;
	if( shadow <= 0.0 )
	{
		return float3( 0.0, 0.0, 0.0 );
	}
#endif
// ---- END TRACK J ----
	// ---- END MS ----
	// ---- MS ( S1; the _def rows keep the guard the defaults have had since S-b2: no NaN where L = -V ) ----
	const float3 s_viewTS = s.viewTS;
#if MS_LIVE || MS_DEF
	const float3 hvRaw = lightVector + s_viewTS;
	const float hvLen2 = dot( hvRaw, hvRaw );
	const float3 halfAngleVector = ( hvLen2 > 1e-8 ) ? ( hvRaw * rsqrt( hvLen2 ) ) : n;
#else
	const float3 halfAngleVector = normalize( lightVector + s_viewTS );
#endif
	// ---- END MS ----
	const float hdotN = clamp( dot( halfAngleVector, n ), 0.0, 1.0 );
	const float vdotH = clamp( dot( s_viewTS, halfAngleVector ), 0.0, 1.0 );

	// Wave 3 ( F6 ): recompute rr/rrrr/diffuseColor/specularColor/energyFactor after shadow early-out.
	// Using saturate(1 - metallic) and explicit mad avoids DXC CSE'ing with ambient pass's diffuseColor/specularColor
	// (which otherwise holds 6 extra VGPRs live across 4,000+ lines of IBL + light loop + shadow taps).
#if LL_COMPACT_SURFACE
	const float s_rr = s.roughness * s.roughness;
	const float s_microCone = s.microCone;
	const float rrrr = s_rr * s_rr;
	const float vdotN = clamp( dot( s_viewTS, n ), 0.0, 1.0 );
	const float3 s_diffuseNoSpecular = s.diffuseNoSpecular;
	const float oneMinusMetal = saturate( 1.0 - s.metallic );
	const float3 s_diffuseColor = s_diffuseNoSpecular * oneMinusMetal;
	const float3 s_specularColor = s_diffuseNoSpecular * s.metallic + ( 0.04 * oneMinusMetal );
	const float s_energyFactor = 1.0 / max( EnvBRDFEnergyApprox( s.roughness, 0.0 ), 1e-3 ) - 1.0;
	const float3 s_vertexColor = s.vertexColor;
#else
	const float s_rr = s.rr;
	const float s_microCone = s.microCone;
	const float rrrr = s_rr * s_rr;
	const float3 s_diffuseNoSpecular = s.diffuseNoSpecular;
	const float3 s_specularColor = s.specularColor;
	const float3 s_diffuseColor = s.diffuseColor;
	const float s_energyFactor = s.energyFactor;
	const float3 s_vertexColor = s.vertexColor;
#endif

	// Load remaining light color/lamp/projection/emitter fields ONLY AFTER shadow early-out.
	const float4 lColor = t_LightRecords[ r ].color;

	// ---- TRACK J ( WP-J10 ): the lamp's highlight, Karis's representative point ( BRDF.inc.hlsl, LampSpecHalfVector ). The record's
	// color.w holds the lamp: its radius R, s = R / d, or on the sun's record ( RLF_PARALLEL ) s itself, sin of its angular radius.
	// lampOn is uniform per record: a light without a lamp runs today's code below, untouched ( D, F and the half vector as they
	// were: an expression that merely added 0 let the driver round today's D differently ). The lamp's scale comes from the
	// record's origin and the surface's position, both live through the loop, so nothing of it crossed the shadow taps above;
	// in the _def and plain rows its D and V.H' are formed here, where L, V and N are live, and only those two scalars go on
	const bool lampOn = lColor.w > 0.0;
	float lampS = 0.0;
#if !MS_LIVE
	float lampD = 0.0;
	float lampVdotH = vdotH;
#endif
	[branch]
	if( lampOn )
	{
		if( ( lFlags & RLF_PARALLEL ) != 0 )
		{
			lampS = lColor.w;
		}
		else
		{
			const float3 lampVec = t_LightRecords[ r ].originInvRadiusSq.xyz - s.position;
			lampS = lColor.w * rsqrt( max( dot( lampVec, lampVec ), 1e-6 ) );
		}
		lampS = LampGrazingFade( lampS, vdotN );		// a point light as the view grazes ( BRDF.inc.hlsl )
#if !MS_LIVE
		float3 lampH;
		float lampHdotN;
		LampSpecHalfVector( lightVector, s_viewTS, n, vdotN, lampS, lampH, lampHdotN, lampVdotH );
		lampD = LampSpecD( s_rr, rrrr, lampHdotN, lampS, shadowBody ? PI : 3.14159f );
#endif
	}
	// ---- END TRACK J ----

	// the light's colour at the pixel: an emitter's curve, or the default
	// projection and falloff images of the light's kind through the black-bordered sampler. The images' mip is chosen
	// from the texgens' own derivatives ( the loop may not take implicit ones ). The emitter's core stands HERE,
	// behind the shadow taps: its early-out was taken above by EMShouldEarlyOut, so nothing of it crosses them
	float3 lightFalloffRGB;
	float3 lightProjRGB;
	if( emOn )	//puncho - reconcile: emitter in place of the math light
	{
		const float4 em0 = t_LightRecords[ r ].emitter[0];
		const float4 em1 = t_LightRecords[ r ].emitter[1];
		float4 emPat = t_LightRecords[ r ].emitter[2];
		float3 emFootprint = float3( 0.0, 0.0, 0.0 );
		if( EMHasPattern( em0, emPat ) )			// only a pattern reads the footprint
		{
			const recordLight_t Lem = t_LightRecords[ r ];
			const float3 emAxis = 2.0 * EMPatternAxisScale( em0 );
			const float3 emDx = LL_EmitterPatternStep( Lem, s.dPdx ) * emAxis;
			const float3 emDy = LL_EmitterPatternStep( Lem, s.dPdy ) * emAxis;
			emFootprint = abs( emDx ) + abs( emDy );
		}
		bool emEarlyOut;
#if defined( USE_SLOT_MODE ) && USE_SLOT_MODE == 1
		if( int( pc.rpSlotParms.w + 0.5 ) == SLOT_KIND_CAUSTICS && ( int( em0.y + 0.5 ) >> 6 ) == EMP_CAUSTIC )
		{
			emPat.x *= saturate( s.slotAlpha * saturate( pc.rpSlotParms.x ) );
		}
#endif
		EMEvaluateFootprint( float4( fallS, 0.5, 0.0, 1.0 ), float4( projS, projT, 0.0, projQ ), emFootprint, em0, em1, emPat, lightFalloffRGB, lightProjRGB, emEarlyOut );
	}
	else
	{
		const float3 lp0 = t_LightRecords[ r ].lightProject[0].xyz;
		const float3 lp1 = t_LightRecords[ r ].lightProject[1].xyz;
		const float3 lp2 = t_LightRecords[ r ].lightProject[2].xyz;
		const float3 lp3 = t_LightRecords[ r ].lightProject[3].xyz;
		const float invQ = 1.0 / projQ;
		const float2 projUV = float2( projS, projT ) * invQ;
		const float dQdx = dot( s.dPdx, lp2 );
		const float dQdy = dot( s.dPdy, lp2 );
		const float2 projDx = ( float2( dot( s.dPdx, lp0 ), dot( s.dPdx, lp1 ) ) - projUV * dQdx ) * invQ;
		const float2 projDy = ( float2( dot( s.dPdy, lp0 ), dot( s.dPdy, lp1 ) ) - projUV * dQdy ) * invQ;
		const float2 fallUV = float2( fallS, 0.5 );
		const float2 fallDx = float2( dot( s.dPdx, lp3 ), 0.0 );
		const float2 fallDy = float2( dot( s.dPdy, lp3 ), 0.0 );
		lightProjRGB = t_DefaultProjection.SampleGrad( s_LightBorder, projUV, projDx, projDy ).xyz;
		if( ( lFlags & RLF_POINT ) != 0 )
		{
			lightFalloffRGB = t_PointFalloff.SampleGrad( s_LightBorder, fallUV, fallDx, fallDy ).xyz;
		}
		else
		{
			lightFalloffRGB = t_ProjectedFalloff.SampleGrad( s_LightBorder, fallUV, fallDx, fallDy ).xyz;
		}
	}
	//puncho start - reconcile: emitter in place of the math light. Both interaction shaders leave an emitter's
	// output linear ( the math light was decoded by interaction.ps.hlsl ); the images are decoded as a product
	float3 lightColor = emOn ? ( lightProjRGB * lightFalloffRGB ) : sRGBToLinearRGB( lightProjRGB * lightFalloffRGB );
	//puncho end

#if MS_LIVE && !defined( LL_BAKE_RAYTRACE ) && !USE_TRANSLUCENT
	[branch]
	if( ( uint( pcSurf.rpSurfLights.w ) & LLF_CAUSTIC ) != 0u && ( lFlags & RLF_CAUSTIC ) != 0u && pv.rpLightFroxelParms.z > 0.0 )
	{
		int cDbgMode = 0;
		float3 causticEval = CausticsEvaluate( t_LightRecords[ r ], P.xyz, s.dPdx, s.dPdy, pv.rpLightFroxelParms.z, cDbgMode );
#if defined( USE_SLOT_MODE ) && USE_SLOT_MODE == 1
		if( cDbgMode == 0 && int( pc.rpSlotParms.w + 0.5 ) == SLOT_KIND_CAUSTICS )
		{
			causticEval = SlotCausticsApplyMask( causticEval, s.slotAlpha, pc.rpSlotParms.x );
		}
#endif
		if( cDbgMode == 0 )
		{
			lightColor *= causticEval;
		}
		else
		{
			return causticEval;
		}
	}
#endif

	// the modifiers of the legacy draw: the light stage's colour ( the record's ) times the surface stage's
	const float3 diffuseModifier = lColor.rgb * s.diffuseStage;
	const float3 specularModifier = ( ( lFlags & ( RLF_NOSPECULAR | RLF_BOUNCE_NOSPEC ) ) != 0 ) ? float3( 0.0, 0.0, 0.0 ) : lColor.rgb * s.specularStage;
	// ---- WP-BC7-SLOTS ( Stage 2 ): the draw's slot switches ( uniform ) and the pixel's masks ----
#if MS_LIVE && !defined( LL_BAKE_RAYTRACE )
	const uint matSlotSw = uint( round( pc.rpShading.z ) );
	const uint specGMode = MatSlotSpecGMode( matSlotSw );
	const float specGMask = MatSlotSurfaceSpecGMask( s.matSlotMasks );
#endif
	// ---- END WP-BC7-SLOTS ----

	// ---- MS ( A2 ) ----
#if MS_LIVE
	float D;
	float Vis;
	// the draw's anisotropy is uniform: read here, it stays out of the per-pixel record
	const float aniso = ( ( uint( round( pc.rpShading.z ) ) & 4u ) != 0u ) ? pc.rpSpecularModifier.w : 0.0;
	// WP-J12b: the stretched pair, decided per pixel ( LL_SURFACE )
	const bool nvStretched = ( s.nvAlphaX != s.nvAlphaY );
	// ---- TRACK J ( WP-J10 ): the lamp's half vector for the arms below ( N and L are live here in the _ext rows ) ----
	float3 lampH = halfAngleVector;
	float lampHdotN = hdotN;
	float lampVdotH = vdotH;
	[branch]
	if( lampOn )
	{
		LampSpecHalfVector( lightVector, s.viewTS, n, vdotN, lampS, lampH, lampHdotN, lampVdotH );
	}
	// ---- END TRACK J ----
	[branch]
	if( aniso != 0.0 )
	{
		float ax;
		float ay;
		AnisoRoughness( s.rr, aniso, ax, ay );
		// ---- TRACK J ( WP-J12b ) ----
		[branch]
		if( nvStretched )
		{
			// the material's pair on the stretched one: each axis's alpha times ( 1 +- the material's anisotropy ), A2's
			// visibility kept, so where the two axes agree this is the line above
			float unused;
			AnisoRoughness( s.nvAlphaX, aniso, ax, unused );
			AnisoRoughness( s.nvAlphaY, aniso, unused, ay );
		}
		// ---- END TRACK J ----
		float3 anisoT;
		float3 anisoB;
		AnisoFrameTS( n, anisoT, anisoB );				// the body's normal, as the per-light shaders' bump normal
		const float lambdaV = length( float3( ax * dot( anisoT, s.viewTS ), ay * dot( anisoB, s.viewTS ), vdotN ) );
		// ---- TRACK J ( WP-J10 ): a lamp's D at its representative half vector, times ( ax ay ) / ( ax' ay' ); the visibility stays ----
		[branch]
		if( lampOn )
		{
			const float lampAx = min( ax + 0.5 * lampS, 1.0 );
			const float lampAy = min( ay + 0.5 * lampS, 1.0 );
			D = Distribution_GGX_Aniso( lampHdotN, dot( anisoT, lampH ), dot( anisoB, lampH ), ax, ay ) * ( ( ax * ay ) / ( lampAx * lampAy ) );
		}
		else
		// ---- END TRACK J ----
		{
			D = Distribution_GGX_Aniso( hdotN, dot( anisoT, halfAngleVector ), dot( anisoB, halfAngleVector ), ax, ay );
		}
		Vis = Visibility_SmithGGXAnisoPreV( vdotN, ldotN, lambdaV, dot( anisoT, lightVector ), dot( anisoB, lightVector ), ax, ay );
	}
	else
	{
		// ---- TRACK J ( WP-J12b ) ----
		[branch]
		if( nvStretched )
		{
			// D from the stretched pair in A2's frame on the body's normal; the visibility stays the round one ( below ), and
			// the pair starts from the round alpha ( fix F1 ), so D has no step where a pixel enters this branch
			float3 anisoT;
			float3 anisoB;
			AnisoFrameTS( n, anisoT, anisoB );
			// ---- TRACK J ( WP-J10 ) ----
			[branch]
			if( lampOn )
			{
				const float lampAx = min( s.nvAlphaX + 0.5 * lampS, 1.0 );
				const float lampAy = min( s.nvAlphaY + 0.5 * lampS, 1.0 );
				D = Distribution_GGX_Aniso( lampHdotN, dot( anisoT, lampH ), dot( anisoB, lampH ), s.nvAlphaX, s.nvAlphaY ) * ( ( s.nvAlphaX * s.nvAlphaY ) / ( lampAx * lampAy ) );
			}
			else
			// ---- END TRACK J ----
			{
				D = Distribution_GGX_Aniso( hdotN, dot( anisoT, halfAngleVector ), dot( anisoB, halfAngleVector ), s.nvAlphaX, s.nvAlphaY );
			}
		}
		else
		// ---- END TRACK J ----
		{
			// ---- TRACK J ( WP-J10 ) ----
			[branch]
			if( lampOn )
			{
				D = LampSpecD( s.rr, rrrr, lampHdotN, lampS, shadowBody ? PI : 3.14159f );
			}
			else
			// ---- END TRACK J ----
			{
				const float D_denom = ( hdotN * hdotN ) * ( rrrr - 1.0 ) + 1.0;
				D = shadowBody ? rrrr / ( PI * D_denom * D_denom ) : rrrr / ( 3.14159f * D_denom * D_denom );
			}
		}
		Vis = Visibility_SmithGGXHammon( vdotN, ldotN, s.rr );
	}
#else
	float D;
	// ---- TRACK J ( WP-J10 ): a light with a lamp takes the D formed above; every other light today's D, bit for bit ----
	[branch]
	if( lampOn )
	{
		D = lampD;
	}
	else
	// ---- END TRACK J ----
	{
		const float D_denom = ( hdotN * hdotN ) * ( rrrr - 1.0 ) + 1.0;
		D = shadowBody ? rrrr / ( PI * D_denom * D_denom ) : rrrr / ( 3.14159f * D_denom * D_denom );
	}
	const float Vis = Visibility_SmithGGXHammon( vdotN, ldotN, s_rr );
#endif
	// ---- END MS ----
	const float3 F = Fresnel_Schlick( s_specularColor, vdotH );
	const float ptGrazing = smoothstep( 0.0, 0.05, vdotN ) * smoothstep( 0.0, 0.02, ldotN );
	float3 specularLight = ( min( D * Vis, 256.0 ) * ptGrazing ) * F * ldotN * specularModifier;
	// ---- TRACK J ( WP-J10 ): a lamp's highlight takes the Fresnel of its own microfacet, the product formed again in its branch so
	// that today's line above stays as it was ( the form the byte gates passed; in the legacy programs a new variable for F, with
	// V.H' carried out of an earlier branch, moved one _ext pixel ); the diffuse share ( S3 ) keeps F ----
	[branch]
	if( lampOn )
	{
		specularLight = D * Vis * Fresnel_Schlick( s_specularColor, lampVdotH ) * ldotN * specularModifier;
	}
	// ---- END TRACK J ----
	// ---- MS ( S-a F3 ) ----
	specularLight *= ( 1.0 + s_specularColor * s_energyFactor );
	// ---- END MS ----
	// ---- WP-RETRO ( Wave 1A ) ----
#if MS_LIVE && !defined( LL_BAKE_RAYTRACE )
	[branch]
	if( ( ( uint( round( pc.rpShading.z ) ) & 64u ) != 0u ) && ( pc.rpDiffuseModifier.w >= 1.0 ) )
	{
		specularLight = RetroDirectSpecular(
			specularLight, n, lightVector, s.viewTS, vdotN, ldotN,
			Vis, s.rr, rrrr, s_specularColor, specularModifier, ( 1.0 + s_specularColor * s_energyFactor ),
			shadowBody ? PI : 3.14159f, lampOn, lampS, aniso, nvStretched, s.nvAlphaX, s.nvAlphaY, pc.rpDiffuseModifier.w,
			( MatSlotDiffuseMode( matSlotSw ) == MAT_SLOT_DIFFUSE_RETRO ) ? MatSlotSurfaceRetroMask( s.matSlotMasks ) : 1.0 );
	}
#endif
	// ---- END WP-RETRO ----
	// ---- WP-RR10: retroEyeGlow (dark-room animal tapetum sheen; obeys direct light attenuation & shadows) ----
#if MS_LIVE && !defined( LL_BAKE_RAYTRACE )
	[branch]
	if( pc.rpDiffuseModifier.w < 0.0 )
	{
		const float retroEyeLobe = pow( saturate( vdotN ), 30.0 ) * ( -pc.rpDiffuseModifier.w ) * ldotN;
		specularLight += s.diffuseNoSpecular * retroEyeLobe * diffuseModifier;
	}
#endif
	// ---- END WP-RR10 ----
	// A light with nospecular: the legacy pass skips the surface's specular stage for it and draws the interaction with
	// the default specular map ( _defaultRmao: metal 0, WP-DROP-LEGACY-PBR ), whose diffuse colour is the base colour
	// with no metal share taken out. Kept, so that the two passes light alike. Only on the legacy pass's slow path,
	// the default ( r_skipInteractionFastPath 1 ): its fast path keeps the material's own image and zeroes the
	// specular modifier, so there a metallic PBR material is brighter here by 1 / ( 1 - metal ) ( review O1-2 of F4 )
	const float3 diffuseColor = ( ( lFlags & RLF_NOSPECULAR ) != 0 ) ? s_diffuseNoSpecular : s_diffuseColor;
	// ---- MS ( S1 ) ----
#if MS_LIVE
	float ldotNDiff = ldotN;
#if defined( USE_SLOT_MODE ) && USE_SLOT_MODE == 1
	if( int( pc.rpSlotParms.w + 0.5 ) == SLOT_KIND_CURVATURE )
	{
		ldotNDiff = SlotCurvatureLdotN( ldotN, s.slotAlpha, pc.rpSlotParms.x, pc.rpSlotParms.y );
	}
#endif
#if defined( USE_SSS ) && USE_SSS && !defined( LL_BAKE_RAYTRACE )
	float3 sssDiffFactor = float3( ldotNDiff, ldotNDiff, ldotNDiff );
	if( slotSssStr > 0.0 )
	{
		sssDiffFactor = SssFrontSlotWrap( n, lightVector, s.sssSlotAlpha, slotSssStr, slotSssBleed, ldotNDiff );
	}
	// ---- WP-BC7-SLOTS: specSlot sss on spec.g where slot sss is not live ( the parser keeps slot sss when both are given ) ----
	else if( specGMode == MAT_SLOT_SPECG_SSS )
	{
		sssDiffFactor = SssFrontSlotWrap( n, lightVector, specGMask, pc.rpSpecGParms.x, pc.rpSpecGParms.y, ldotNDiff );
	}
	float3 diffuseLight = diffuseColor * sssDiffFactor * diffuseModifier;
#elif !defined( LL_BAKE_RAYTRACE )
	// ---- WP-BC7-SLOTS: specSlot sss, the SL-4 wrap on spec.g ( spec.a free for pom / offset ); under a nospecular light too,
	// as slot sss ----
	float3 diffuseLight;
	[branch]
	if( specGMode == MAT_SLOT_SPECG_SSS )
	{
		diffuseLight = diffuseColor * SssFrontSlotWrap( n, lightVector, specGMask, pc.rpSpecGParms.x, pc.rpSpecGParms.y, ldotNDiff ) * diffuseModifier;
	}
	else
	{
		diffuseLight = diffuseColor * ldotNDiff * diffuseModifier;
	}
#else
	float3 diffuseLight = diffuseColor * ldotNDiff * diffuseModifier;
#endif
	const int diffuseModel = int( pc.rpShading.x + 0.5 );
	[branch]
	if( diffuseModel > 0 )
	{
		const float nvLit = saturate( dot( s.viewTS, N_lit ) );
		const float nhLit = saturate( dot( halfAngleVector, N_lit ) );
#if !defined( LL_BAKE_RAYTRACE )
		if( diffuseModel == 3 )
		{
			diffuseLight *= ChanDiffuseFactorPrecomp( pc.rpShading.y, ldotN, nvLit, vdotH, nhLit, s.chanT, s.chanFbScale, s.chanFbExp );
		}
		else
#endif
		{
			diffuseLight *= DiffuseModelFactor( diffuseModel, pc.rpShading.y, ldotN, nvLit, dot( lightVector, s.viewTS ), vdotH, nhLit, sqrt( s.rr ) );
		}
	}
#elif MS_DEF
	float3 diffuseLight = diffuseColor * ldotN * diffuseModifier;		// S2 and S3 scale it below
#else
	const float3 diffuseLight = diffuseColor * ldotN * diffuseModifier;
#endif
	// ---- END MS ----
	// ---- MS ( S3 ) ----
#if MS_LIVE
	// as the per-light shaders: only where a highlight is drawn ( a nospecular light's modifier is 0 above )
	if( ( ( uint( round( pc.rpShading.z ) ) & 2u ) != 0u ) && ( diffuseModel < 3 ) && any( specularModifier > 0.0 ) )
	{
		diffuseLight *= saturate( 1.0 - F );
	}
#elif MS_DEF
	// the _def rows: S3 on by ruling, the diffuse model Lambert
	if( any( specularModifier > 0.0 ) )
	{
		diffuseLight *= saturate( 1.0 - F );
	}
#endif
	// ---- END MS ----
	// ---- WP-BC7-SLOTS ( Stage 2 ): the specSlot sheen / clearcoat lobes, only where a highlight is drawn ( a nospecular or
	// bounce-nospec light's modifier is 0 above, so it draws the base alone, as S3 ). S2's gate and WP-J9's microshadow below
	// take the sum ----
#if MS_LIVE && !defined( LL_BAKE_RAYTRACE )
	[branch]
	if( specGMode == MAT_SLOT_SPECG_SHEEN && any( specularModifier > 0.0 ) )
	{
		float3 sheenColor;
		float sheenRough;
		float sheenStr;
		MatSlotUnpackSheen( pc.rpSpecGParms, sheenColor, sheenRough, sheenStr );
		const float sheenMask = saturate( specGMask * sheenStr );
		[branch]
		if( sheenMask > 0.0 )
		{
			diffuseLight *= MatSlotSheenDiffuseAtten( sheenColor, sheenMask, vdotN, sheenRough );
			specularLight += MatSlotEvalSheenDirect( sheenColor, sheenRough, sheenMask, hdotN, ldotN, vdotN ) * ldotN * specularModifier;
		}
	}
	else if( specGMode == MAT_SLOT_SPECG_CLEARCOAT && any( specularModifier > 0.0 ) )
	{
		const float coatMask = saturate( specGMask * pc.rpSpecGParms.x );
		[branch]
		if( coatMask > 0.001 )
		{
			// the coat's roughness, widened by T1 / J12 in main ( MatSlotPackSurfaceMasks )
			const float coatRough = MatSlotSurfaceCoatRough( s.matSlotMasks );
			const float coatAtten = MatSlotCoatDirectAtten( coatMask, vdotN, ldotN );
			diffuseLight *= coatAtten;
			specularLight *= coatAtten;
			specularLight += MatSlotEvalCoatDirect( coatMask, coatRough, hdotN, ldotN, vdotN, vdotH, lampOn, lampHdotN, lampVdotH, lampS, shadowBody ? PI : 3.14159f ) * ldotN * specularModifier;
		}
	}
#endif
	// ---- END WP-BC7-SLOTS ----
	// ---- MS ( S2 ) ----
#if MS_LIVE
	diffuseLight *= facingGate;
	specularLight *= facingGate;
#elif MS_DEF
	{
		const float facingGate = saturate( 1.0 + MS_FACING_STEEPNESS * lightVector.z );
		diffuseLight *= facingGate;
		specularLight *= facingGate;
	}
#endif
	// ---- END MS ----

	// ---- TRACK J ( WP-J9 ): the AO microshadow, on the light's diffuse and specular alike, behind its shadow. The product of
	// today's line is formed first and as it was; with the term off ( microCone 0 ) it is what returns ----
	[branch]
	if( s_microCone > 0.0 )
	{
// ---- TRACK J ( WP-J33 with WP-J9, the GTAO merge ): a bake by rays has no render parms; its includer defines
// LL_BakeMicroShadowStrength() from its own constants ( r_aoMicroShadows, as a capture view's rpPSXDistortions.w ) ----
#ifndef LL_BAKE_RAYTRACE
// ---- END TRACK J ----
		return ( ( diffuseLight + specularLight ) * lightColor * s_vertexColor * shadow ) * LK_MicroShadow( s_microCone, vdotN, ldotN, pv.rpPSXDistortions.w );
// ---- TRACK J ( WP-J33 with WP-J9 ) ----
#else
		return ( ( diffuseLight + specularLight ) * lightColor * s_vertexColor * shadow ) * LK_MicroShadow( s_microCone, vdotN, ldotN, LL_BakeMicroShadowStrength() );
#endif
// ---- END TRACK J ----
	}
	// ---- END TRACK J ----
	return ( diffuseLight + specularLight ) * lightColor * s_vertexColor * shadow;
}

#endif // LIGHTRECORD_INC_HLSL


