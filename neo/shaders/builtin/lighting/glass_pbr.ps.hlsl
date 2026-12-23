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

You should have received a copy of the GNU General Public License
along with Doom 3 BFG Edition Source Code.  If not, see <http://www.gnu.org/licenses/>.

===========================================================================
*/

// Unified PBR + 3D volumetric architectural glass pixel stage (< 1 ms budget).
// Collapses refraction, smudge/crack masks, diffuse/filter grime, inline SSR + depth-cube parallax
// reflections, Forward+ direct/backlit GGX + 3D volume transmission, L2 SH ambient, AVBOIT guard,
// and single-application radiative FroxelFog into one shader pass.

#if USE_WAVE_OPS && !defined( __hlsl_dx_compiler )
#undef USE_WAVE_OPS
#define USE_WAVE_OPS 0
#endif

#include "global_inc.hlsl"
#include "renderParmSet9.inc.hlsl"
#include "BRDF.inc.hlsl"
#include "emitter.inc.hlsl"
#include "lightlists.inc.hlsl"
#include "lightfroxel.inc.hlsl"

// *INDENT-OFF*
struct llSurfLights_t
{
	float4 rpSurfLights;
};
VK_PUSH_CONSTANT ConstantBuffer<llSurfLights_t> pcSurf : register( b2 );

// Set 1: Material & Scene Refraction / SSR Inputs (glassPbrMaterialLayout)
Texture2D			t_Normal				: register( t0 VK_DESCRIPTOR_SET( 1 ) );
Texture2D			t_GlassMask				: register( t1 VK_DESCRIPTOR_SET( 1 ) );
Texture2D			t_GlassDirt				: register( t2 VK_DESCRIPTOR_SET( 1 ) );
Texture2D			t_VertexMask			: register( t27 VK_DESCRIPTOR_SET( 1 ) );
Texture2D			t_SceneColor			: register( t30 VK_DESCRIPTOR_SET( 1 ) );
Texture2D<float>	t_CszBuffer				: register( t31 VK_DESCRIPTOR_SET( 1 ) );
Texture2D			t_SceneFrost			: register( t32 VK_DESCRIPTOR_SET( 1 ) );
Texture2D			t_SsrColor				: register( t33 VK_DESCRIPTOR_SET( 1 ) );
TextureCube			t_CustomEnvCube			: register( t34 VK_DESCRIPTOR_SET( 1 ) );
Texture3D<float>	t_AvboitTransmittance	: register( t35 VK_DESCRIPTOR_SET( 1 ) );

// Set 2: Forward+ Light Lists, Shadow Atlases & Reflection Probes (forwardSsrLayout; t4 & t7 intentionally omitted)
Texture2D						t_BrdfLut			: register( t3 VK_DESCRIPTOR_SET( 2 ) );
Texture2D						t_ShadowAtlas		: register( t5 VK_DESCRIPTOR_SET( 2 ) );
Texture2D						t_Jitter			: register( t6 VK_DESCRIPTOR_SET( 2 ) );
TextureCube						t_RadianceCubeMap1	: register( t8 VK_DESCRIPTOR_SET( 2 ) );
TextureCube						t_RadianceCubeMap2	: register( t9 VK_DESCRIPTOR_SET( 2 ) );
TextureCube						t_RadianceCubeMap3	: register( t10 VK_DESCRIPTOR_SET( 2 ) );
TextureCube						t_DepthCubeMap		: register( t12 VK_DESCRIPTOR_SET( 2 ) );
TextureCube						t_DepthCubeMap2		: register( t13 VK_DESCRIPTOR_SET( 2 ) );
TextureCube						t_DepthCubeMap3		: register( t14 VK_DESCRIPTOR_SET( 2 ) );
StructuredBuffer<recordLight_t>	t_LightRecords		: register( t16 VK_DESCRIPTOR_SET( 2 ) );
StructuredBuffer<shadowRow_t>	t_ShadowRows		: register( t17 VK_DESCRIPTOR_SET( 2 ) );
StructuredBuffer<uint>			t_LightPool			: register( t18 VK_DESCRIPTOR_SET( 2 ) );
StructuredBuffer<uint4>			t_LightBins			: register( t19 VK_DESCRIPTOR_SET( 2 ) );
StructuredBuffer<uint>			t_LightTileBits		: register( t20 VK_DESCRIPTOR_SET( 2 ) );
Texture2D						t_DefaultProjection	: register( t21 VK_DESCRIPTOR_SET( 2 ) );
Texture2D						t_PointFalloff		: register( t22 VK_DESCRIPTOR_SET( 2 ) );
Texture2D						t_ProjectedFalloff	: register( t23 VK_DESCRIPTOR_SET( 2 ) );
Texture2D						t_ShadowCacheAtlas	: register( t24 VK_DESCRIPTOR_SET( 2 ) );
Texture3D<float2>				t_BrdfConeLut		: register( t25 VK_DESCRIPTOR_SET( 2 ) );
StructuredBuffer<float4>		t_LightFroxelRows	: register( t28 VK_DESCRIPTOR_SET( 2 ) );
Texture3D<float>				t_LightFroxelAtlas	: register( t29 VK_DESCRIPTOR_SET( 2 ) );
Texture3D<float4>				t_FroxelResolved	: register( t36 VK_DESCRIPTOR_SET( 2 ) );

// Set 3: Samplers (samplerFiveBindingLayout)
SamplerState					s_Material			: register( s0 VK_DESCRIPTOR_SET( 3 ) );
SamplerState					s_LinearClamp		: register( s1 VK_DESCRIPTOR_SET( 3 ) );
SamplerComparisonState			s_Shadow			: register( s2 VK_DESCRIPTOR_SET( 3 ) );
SamplerState					s_LightBorder		: register( s3 VK_DESCRIPTOR_SET( 3 ) );
SamplerState					s_PointWrap			: register( s4 VK_DESCRIPTOR_SET( 3 ) );
// *INDENT-ON*

#include "lightrecord_core.inc.hlsl"
#include "builtin/lighting/probe_parallax.inc.hlsl"

#if USE_FROXEL_FOG
#define FROXEL_FOG_SET 4
#include "froxel_fog.inc.hlsl"
#endif

static const uint GLASS_NORM_NONE        = 0u;
static const uint GLASS_NORM_VP1_ARCH    = 1u;
static const uint GLASS_NORM_CRACK_SHARD = 2u;
static const uint GLASS_NORM_CUSTOM_WARP = 3u;

static const uint GLASS_MASK_NONE        = 0u;
static const uint GLASS_MASK_MAKEALPHA   = 1u;
static const uint GLASS_MASK_CRACK_ALPHA = 2u;
static const uint GLASS_MASK_RMAO        = 3u;

static const uint GLASS_DIRT_NONE        = 0u;
static const uint GLASS_DIRT_FILTER      = 1u;
static const uint GLASS_DIRT_DIFFUSE     = 2u;

// *INDENT-OFF*
struct PS_IN
{
	float4 position				: SV_Position;
	centroid float4 texcoord0	: TEXCOORD0_centroid;
	centroid float4 texcoord1	: TEXCOORD1_centroid;
	centroid float4 texcoord2	: TEXCOORD2_centroid;
	centroid float4 texcoord3	: TEXCOORD3_centroid;
	centroid float4 texcoord4	: TEXCOORD4_centroid;
	centroid float4 texcoord5	: TEXCOORD5_centroid;
	float4 color				: COLOR0;
};

struct PS_OUT
{
	float4 color : SV_Target0;
};
// *INDENT-ON*

float GlassScrubFinite( float v )
{
	return ( ( asuint( v ) & 0x7FFFFFFFu ) <= 0x7F7FFFFFu ) ? max( v, 0.0 ) : 0.0;
}

float3 GlassScrub3( float3 v )
{
	return float3( GlassScrubFinite( v.r ), GlassScrubFinite( v.g ), GlassScrubFinite( v.b ) );
}

float GlassLinearizeDepth( float deviceZ, int2 px, float2 viewOrigin, float2 invVpSize, float2 obliqueTerms, float projZScale, float projZOffset )
{
	const float2 vUV = ( float2( px ) + 0.5 - viewOrigin ) * invVpSize;
	const float2 ndcXY = float2( vUV.x * 2.0 - 1.0, 1.0 - vUV.y * 2.0 );
	const float denom = deviceZ - dot( ndcXY, obliqueTerms ) + projZOffset;
	if( projZScale > 0.0 )
	{
		return ( denom > 1e-7 ) ? ( projZScale / denom ) : 1e5;
	}
	return ( denom < -1e-7 ) ? ( projZScale / denom ) : 1e5;
}

float GlassDepthSample( int2 px, float2 viewOrigin, float2 invVpSize, float2 obliqueTerms, float projZScale, float projZOffset, out float outDeviceZ )
{
	outDeviceZ = t_CszBuffer.Load( int3( px, 0 ) ).r;
	return GlassLinearizeDepth( outDeviceZ, px, viewOrigin, invVpSize, obliqueTerms, projZScale, projZOffset );
}

float GlassSlabFresnel( float NdotV, float F0 )
{
	const float m = 1.0 - saturate( NdotV );
	const float m2 = m * m;
	const float F1 = F0 + ( 1.0 - F0 ) * ( m2 * m2 * m );
	return ( 2.0 * F1 ) / ( 1.0 + F1 );
}

float GlassSlabFresnelRoughness( float NdotV, float F0, float roughness )
{
	const float m = 1.0 - saturate( NdotV );
	const float m2 = m * m;
	const float Fmax = max( 1.0 - roughness, F0 );
	const float F1 = F0 + ( Fmax - F0 ) * ( m2 * m2 * m );
	return ( 2.0 * F1 ) / ( 1.0 + F1 );
}

float3 ShapeGlassEnvRadiance( float3 envRad, float contrastParm )
{
	const float lum = dot( envRad, float3( 0.2126, 0.7152, 0.0722 ) );
	const float shadowLift = smoothstep( 0.008, 0.085, lum );
	const float shapedScale = lerp( 1.0, 0.50 + 0.85 * shadowLift + contrastParm * saturate( lum ), saturate( contrastParm ) );
	return envRad * shapedScale;
}

void GlassShEvaluateL2( float3 d, out float y[9] )
{
	const float x = d.x, yv = d.y, z = d.z;
	y[0] = 1.0 / ( 2.0 * sqrt( 3.1415927 ) );
	y[1] = -sqrt( 3.0 / ( 4.0 * 3.1415927 ) ) * yv;
	y[2] = sqrt( 3.0 / ( 4.0 * 3.1415927 ) ) * z;
	y[3] = -sqrt( 3.0 / ( 4.0 * 3.1415927 ) ) * x;
	y[4] = sqrt( 15.0 / ( 4.0 * 3.1415927 ) ) * yv * x;
	y[5] = -sqrt( 15.0 / ( 4.0 * 3.1415927 ) ) * yv * z;
	y[6] = sqrt( 5.0 / ( 16.0 * 3.1415927 ) ) * ( 3.0 * z * z - 1.0 );
	y[7] = -sqrt( 15.0 / ( 4.0 * 3.1415927 ) ) * x * z;
	y[8] = sqrt( 15.0 / ( 16.0 * 3.1415927 ) ) * ( x * x - yv * yv );
}

bool GlassIsWeaponDepth( float devZ, float projZScale, bool allowWeaponReject )
{
	return allowWeaponReject && ( ( projZScale > 0.0 ) ? ( devZ > 0.75 ) : ( devZ < 0.25 ) );
}

#define ll_tileSize		uint( pc.rpZBinParms.x )
#define ll_tilesX		uint( pc.rpZBinParms.y )
#define ll_wordsPerTile	uint( pc.rpZBinParms.z )
#define ll_numBins		uint( pc.rpZBinParms.w )
#define ll_binScale		pc.rpZBinScale.x

struct LL_SURFACE
{
	float3	position;
	float3	dPdx;
	float3	dPdy;
	float3	V_ws;
	float3	N_ws;
	float	NdotV;
	float	viewDepth;
	uint	surfFlags;
	float	F0;
	float	baseRoughness;
	float	smudgeRoughness;
	float	smudgeWeight;
	float	crackEdge;
	float	specAAKernel;
	float	specBoost;
	float3	dustAlbedo;
	float	dustOp;
	float	volBlend;
	float3	T_vol;
	float3	volScatter;
};

float3 GlassParallaxProbeDir( TextureCube depthCube, SamplerState linearClamp, float3 worldPos, float3 reflDir,
							  float3 probeCentre, float probeFarDist, float contactFloor, out float occlusion, out float hitDist )
{
	occlusion = 1.0;
	hitDist = probeFarDist;

	const float seedDist = min( probeFarDist * ( 1.0 / 12.0 ), probeFarDist * 0.03 );
	const float stepLen = ( probeFarDist - seedDist ) * ( 1.0 / 6.0 );

	float3 rayPos = worldPos + reflDir * seedDist;
	float3 d = rayPos - probeCentre;
	float rayDist = length( d );
	float scnDist = depthCube.SampleLevel( linearClamp, d / max( rayDist, 1e-5 ), 0.0 ).r;
	float prevDiff = rayDist - scnDist;

	[loop]
	for( int i = 0; i < 6; i++ )
	{
		float3 nextPos = rayPos + reflDir * stepLen;
		d = nextPos - probeCentre;
		rayDist = length( d );
		scnDist = depthCube.SampleLevel( linearClamp, d / max( rayDist, 1e-5 ), 0.0 ).r;
		float diff = rayDist - scnDist;

		if( prevDiff <= 0.0 && diff > 0.0 )
		{
			float3 loPos = rayPos;
			float3 hiPos = nextPos;
			float loDiff = prevDiff;
			float hiDiff = diff;
			[unroll]
			for( int bi = 0; bi < 2; bi++ )
			{
				const float3 midPos = 0.5 * ( loPos + hiPos );
				const float3 dm = midPos - probeCentre;
				const float midLen = length( dm );
				const float midScn = depthCube.SampleLevel( linearClamp, dm / max( midLen, 1e-5 ), 0.0 ).r;
				const float midDiff = midLen - midScn;
				if( midDiff > 0.0 )
				{
					hiPos = midPos;
					hiDiff = midDiff;
				}
				else
				{
					loPos = midPos;
					loDiff = midDiff;
				}
			}
			const float t = saturate( loDiff / min( loDiff - hiDiff, -1e-4 ) );
			const float3 hitPos = lerp( loPos, hiPos, t );
			hitDist = length( hitPos - worldPos );
			const float contactRange = ( contactFloor > 0.0 ) ? min( probeFarDist * 0.15, 64.0 ) : ( probeFarDist * 0.5 );
			occlusion = lerp( contactFloor, 1.0, saturate( hitDist / max( contactRange, 1e-4 ) ) );
			const float3 hitD = hitPos - probeCentre;
			return hitD / max( length( hitD ), 1e-5 );
		}
		rayPos = nextPos;
		prevDiff = diff;
	}
	return reflDir;
}

float GlassEvalShadow( recordLight_t L, float4 P, float3 toLight, float viewDepth )
{
	if( L.shadowRow < 0 )
	{
		return 1.0;
	}
	const bool parallel = ( L.flags & RLF_PARALLEL ) != 0u;
	const bool pointLight = ( L.flags & RLF_POINT ) != 0u;
	uint row = uint( L.shadowRow );
	bool beyondCascades = false;
	if( parallel )
	{
		const uint cascades = max( uint( pc.rpShadowBias.z + 0.5 ), 1u );
		uint c = 0u;
		[loop]
		while( c + 1u < cascades && viewDepth >= t_ShadowRows[ row + c ].atlasRect.w )
		{
			c++;
		}
		row += c;
		beyondCascades = ( viewDepth > t_ShadowRows[ row ].atlasRect.w );
	}
	else if( pointLight )
	{
		row += LL_PointLightFace( toLight );
	}
	const shadowRow_t R = t_ShadowRows[ row ];
	if( R.atlasRect.z < 0.0 || beyondCascades )
	{
		return 1.0;
	}
	const float biasScale = parallel ? pc.rpShadowBias.x : pc.rpShadowBias.y;
	const float3 coord = LL_ShadowRowCoord( R, P, biasScale );
	const float2 org = LL_ShadowRowOrigin( R );
	const bool usesCache = LL_ShadowRowUsesCache( R );
	const float pad = ( pc.rpRecordCounts.w > 0.5 ) ? ( usesCache ? pc.rpRecordCounts.z : pc.rpRecordCounts.y ) : 0.0;
	const float2 uv = clamp( coord.xy, org + pad, org + R.atlasRect.z - pad );
	const float sh = usesCache
		? t_ShadowCacheAtlas.SampleCmpLevelZero( s_Shadow, uv, coord.z )
		: t_ShadowAtlas.SampleCmpLevelZero( s_Shadow, uv, coord.z );
	return saturate( max( sh, parallel ? pc.rpShadowBias.w : R.atlasRect.w ) );
}

float3 LL_EvaluateRecord( uint r, LL_SURFACE s )
{
	const float4 P = float4( s.position, 1.0 );
	float projS, projT, projQ, fallS;
	if( !LL_RecordPlanes( r, P, projS, projT, projQ, fallS ) )
	{
		return float3( 0.0, 0.0, 0.0 );
	}

	const recordLight_t L = t_LightRecords[ r ];
	if( ( L.flags & RLF_FOGLIGHT ) != 0u || ( L.channelMask & 1u ) == 0u )
	{
		return float3( 0.0, 0.0, 0.0 );
	}

	const bool emOn = ( ( L.flags & RLF_EMITTER ) != 0u ) && ( ( s.surfFlags & LLF_EMITTER ) != 0u ) && ( int( L.emitter[0].x + 0.5 ) >= 8 );
	if( emOn && EMShouldEarlyOut( float4( fallS, 0.5, 0.0, 1.0 ), float4( projS, projT, 0.0, projQ ), L.emitter[0], L.emitter[1] ) )
	{
		return float3( 0.0, 0.0, 0.0 );
	}

	const float3 toLight = L.originInvRadiusSq.xyz - s.position;
	const float toLightLen2 = max( dot( toLight, toLight ), 1e-6 );
	const float3 Ldir = toLight * rsqrt( toLightLen2 );
	const float NdotL_raw = dot( s.N_ws, Ldir );

	float shadow = 1.0;
	if( ( s.surfFlags & LLF_SHADOWED ) != 0u && L.shadowRow >= 0 )
	{
		const float4 Pshadow = ( NdotL_raw <= 0.0 && ( s.volBlend > 0.05 || s.dustOp > 0.05 ) )
			? float4( s.position - Ldir * 0.5, 1.0 )
			: P;
		shadow = GlassEvalShadow( L, Pshadow, toLight, s.viewDepth );
		if( NdotL_raw > 0.0 && shadow <= 1e-4 )
		{
			return float3( 0.0, 0.0, 0.0 );
		}
		if( NdotL_raw <= 0.0 )
		{
			shadow = max( shadow, 0.28 * saturate( s.volBlend ) );
		}
	}

	float3 lightFalloffRGB;
	float3 lightProjRGB;
	if( emOn )
	{
		float3 emFootprint = float3( 0.0, 0.0, 0.0 );
		if( EMHasPattern( L.emitter[0], L.emitter[2] ) )
		{
			const float3 emAxis = 2.0 * EMPatternAxisScale( L.emitter[0] );
			emFootprint = abs( LL_EmitterPatternStep( L, s.dPdx ) * emAxis )
						+ abs( LL_EmitterPatternStep( L, s.dPdy ) * emAxis );
		}
		bool emEarlyOut = false;
		EMEvaluateFootprint( float4( fallS, 0.5, 0.0, 1.0 ), float4( projS, projT, 0.0, projQ ), emFootprint, L.emitter[0], L.emitter[1], L.emitter[2], lightFalloffRGB, lightProjRGB, emEarlyOut );
		if( emEarlyOut )
		{
			return float3( 0.0, 0.0, 0.0 );
		}
	}
	else
	{
		const float invQ = 1.0 / max( projQ, 1e-6 );
		const float2 projUV = float2( projS, projT ) * invQ;
		const float dQdx = dot( s.dPdx, L.lightProject[2].xyz );
		const float dQdy = dot( s.dPdy, L.lightProject[2].xyz );
		const float2 projDx = ( float2( dot( s.dPdx, L.lightProject[0].xyz ), dot( s.dPdx, L.lightProject[1].xyz ) ) - projUV * dQdx ) * invQ;
		const float2 projDy = ( float2( dot( s.dPdy, L.lightProject[0].xyz ), dot( s.dPdy, L.lightProject[1].xyz ) ) - projUV * dQdy ) * invQ;
		const float2 fallUV = float2( fallS, 0.5 );
		const float2 fallDx = float2( dot( s.dPdx, L.lightProject[3].xyz ), 0.0 );
		const float2 fallDy = float2( dot( s.dPdy, L.lightProject[3].xyz ), 0.0 );
		lightProjRGB = t_DefaultProjection.SampleGrad( s_LightBorder, projUV, projDx, projDy ).rgb;
		if( ( L.flags & RLF_POINT ) != 0u )
		{
			lightFalloffRGB = t_PointFalloff.SampleGrad( s_LightBorder, fallUV, fallDx, fallDy ).rgb;
		}
		else
		{
			lightFalloffRGB = t_ProjectedFalloff.SampleGrad( s_LightBorder, fallUV, fallDx, fallDy ).rgb;
		}
	}

	float3 lightRGB = emOn ? ( lightProjRGB * lightFalloffRGB ) : sRGBToLinearRGB( lightProjRGB * lightFalloffRGB );
	lightRGB *= L.color.rgb * shadow;
	if( ( s.surfFlags & LLF_LIGHTFROXEL ) != 0u && ( L.flags & RLF_LIGHTFROXEL ) != 0u )
	{
		lightRGB *= LF_Transmittance( t_LightFroxelRows, t_LightFroxelAtlas, s_LinearClamp, uint( L.ids.w + 0.5 ), s.position );
	}
	if( all( lightRGB <= 1e-6 ) )
	{
		return float3( 0.0, 0.0, 0.0 );
	}

	float3 contrib = float3( 0.0, 0.0, 0.0 );
	if( NdotL_raw > 0.0 )
	{
		const float NdotL = saturate( NdotL_raw );
		const bool allowSpec = ( ( L.flags & ( RLF_NOSPECULAR | RLF_BOUNCE_NOSPEC ) ) == 0u ) && ( s.specBoost > 0.0 );
		if( allowSpec )
		{
			const float lampS = ( L.color.w > 0.0 )
				? LampGrazingFade( ( ( L.flags & RLF_PARALLEL ) != 0u ) ? L.color.w : ( L.color.w * rsqrt( toLightLen2 ) ), s.NdotV )
				: 0.0;
			const float3 halfRaw = Ldir + s.V_ws;
			const float halfLen2 = dot( halfRaw, halfRaw );
			float3 H = ( halfLen2 > 1e-8 ) ? ( halfRaw * rsqrt( halfLen2 ) ) : s.N_ws;
			float HdotN = saturate( dot( H, s.N_ws ) );
			float VdotH = saturate( dot( s.V_ws, H ) );
			if( lampS > 0.0 )
			{
				LampSpecHalfVector( Ldir, s.V_ws, s.N_ws, s.NdotV, lampS, H, HdotN, VdotH );
			}

			const float rClean = ApplySpecularAA( s.baseRoughness, s.specAAKernel );
			const float rrC = max( rClean * rClean, 0.0012 );
			const float rrrrC = rrC * rrC;
			const float DClean = ( lampS > 0.0 ) ? LampSpecD( rrC, rrrrC, HdotN, lampS, PI ) : Distribution_GGX( HdotN, rrC );
			const float VisClean = Visibility_SmithGGXHammon( s.NdotV, NdotL, rrC );
			const float specDvClean = ( lampS > 0.0 ) ? ( DClean * VisClean ) : min( DClean * VisClean, 256.0 );
			const float FClean = GlassSlabFresnel( VdotH, s.F0 );
			float specScalar = FClean * specDvClean * ( 1.0 - 0.5 * s.smudgeWeight );

			if( s.smudgeWeight > 0.01 )
			{
				const float rSmudge = ApplySpecularAA( s.smudgeRoughness, s.specAAKernel );
				const float rrS = max( rSmudge * rSmudge, 0.01 );
				const float rrrrS = rrS * rrS;
				const float DSmudge = ( lampS > 0.0 ) ? LampSpecD( rrS, rrrrS, HdotN, lampS, PI ) : Distribution_GGX( HdotN, rrS );
				const float VisSmudge = Visibility_SmithGGXHammon( s.NdotV, NdotL, rrS );
				const float specDvSmudge = ( lampS > 0.0 ) ? ( DSmudge * VisSmudge ) : min( DSmudge * VisSmudge, 256.0 );
				const float m = 1.0 - VdotH;
				const float m2 = m * m;
				const float F1 = s.F0 + ( 1.0 - s.F0 ) * ( m2 * m2 * m );
				specScalar += F1 * specDvSmudge * s.smudgeWeight * 0.70;
			}
			contrib += lightRGB * ( specScalar * NdotL * s.specBoost );
		}
		contrib += lightRGB * ( s.dustAlbedo * s.dustOp * ( 1.0 / PI ) * NdotL );
		if( s.volBlend > 0.02 )
		{
			contrib += lightRGB * s.volScatter * ( 0.045 * s.volBlend * NdotL );
		}
	}
	else
	{
		const float backCos = saturate( -NdotL_raw );
		const float hgCos = dot( s.V_ws, -Ldir );
		const float gDust = 0.78;
		const float hgDustDen = max( 1.0 + gDust * gDust - 2.0 * gDust * hgCos, 1e-4 );
		const float hgDust = min( ( 1.0 - gDust * gDust ) / ( 4.0 * PI * hgDustDen * sqrt( hgDustDen ) ), 1.2 );
		const float dustTrans = ( 0.16 * hgDust + 0.03 / PI ) * pow( backCos, 0.85 );

		const float gVol = 0.55;
		const float hgVolDen = max( 1.0 + gVol * gVol - 2.0 * gVol * hgCos, 1e-4 );
		const float hgVol = min( ( 1.0 - gVol * gVol ) / ( 4.0 * PI * hgVolDen * sqrt( hgVolDen ) ), 1.5 );
		const float volTrans = ( 0.48 * hgVol + 0.24 / PI ) * pow( backCos, 0.60 );

		const float3 surfBack = s.dustAlbedo * ( s.dustOp * 0.28 ) + float3( 0.85, 0.90, 0.96 ) * ( s.crackEdge * 0.42 );
		contrib += lightRGB * ( surfBack * dustTrans + s.volScatter * s.T_vol * volTrans );
	}
	return contrib;
}

#include "lightloop.inc.hlsl"

void main( PS_IN fragment, out PS_OUT result )
{
	// 1. Unpack uniforms and glass feature flags
	const uint flagsMask = uint( pc.rpSlotParms.x + 0.5 );
	const uint debugMode = uint( pc.rpSlotParms.y + 0.5 );
	const float frostScale = max( pc.rpSlotParms.z, 0.0 );
	const float ssrFogScale = saturate( pc.rpSlotParms.w );

	const uint normalRegime    = flagsMask & 3u;
	const uint maskEncoding    = ( flagsMask >> 2u ) & 3u;
	const uint dirtMode        = ( flagsMask >> 4u ) & 3u;
	const bool useCustomCube   = ( flagsMask & ( 1u << 6u ) ) != 0u;
	const bool hasFrost        = ( flagsMask & ( 1u << 7u ) ) != 0u;
	const bool hasMask         = ( flagsMask & ( 1u << 8u ) ) != 0u;
	const bool hasVertexMask   = ( flagsMask & ( 1u << 9u ) ) != 0u;
	const bool noSceneCopy     = ( flagsMask & ( 1u << 10u ) ) != 0u;
	const bool ssrActive       = ( flagsMask & ( 1u << 11u ) ) != 0u;
	const bool probesActive    = ( flagsMask & ( 1u << 12u ) ) != 0u;
	const bool useVtxColor     = ( flagsMask & ( 1u << 13u ) ) != 0u;
	const bool hiZValid        = ( flagsMask & ( 1u << 14u ) ) != 0u;
	const bool ssrAlreadyFogged = ( flagsMask & ( 1u << 15u ) ) != 0u;
	const bool taaActive       = ( flagsMask & ( 1u << 16u ) ) != 0u;
	const bool allowWeaponReject = ( flagsMask & ( 1u << 17u ) ) != 0u;
	const float2 obliqueTerms  = pc.rpShadingTune.xy;

	const float3 entTint       = max( pc.rpDiffuseModifier.rgb, float3( 0.0, 0.0, 0.0 ) );
	const float slabThickness  = max( pc.rpDiffuseModifier.w, 0.05 );
	const float ior            = clamp( pc.rpSpecularModifier.x, 1.05, 2.5 );
	const float dispBase       = max( pc.rpSpecularModifier.y, 0.0 );
	const float normalScale    = max( pc.rpSpecularModifier.z, 0.0 );
	const float baseRoughness  = clamp( pc.rpSpecularModifier.w, 0.02, 0.6 );

	const float envBoost       = max( pc.rpAmbientColor.x, 0.0 );
	const float specBoost      = max( pc.rpAmbientColor.y, 0.0 );
	const float dustStrength   = max( pc.rpAmbientColor.z, 0.0 );
	const float refractThick   = max( pc.rpAmbientColor.w, 0.0 );

	const float3 camRight      = pc.rpLayerBBumpMatrixS.xyz;
	const float  projX         = pc.rpLayerBBumpMatrixS.w;
	const float3 camUp         = pc.rpLayerBBumpMatrixT.xyz;
	const float  projY         = pc.rpLayerBBumpMatrixT.w;
	const float3 camFwd        = pc.rpLayerBDiffuseMatrixS.xyz;
	const float  projZScale    = pc.rpLayerBDiffuseMatrixS.w;
	const float2 viewOrigin    = pc.rpLayerBDiffuseMatrixT.xy;
	const float2 invSceneSize  = pc.rpLayerBDiffuseMatrixT.zw;
	const float2 sceneMinUV    = pc.rpCascadeDistances.xy;
	const float2 sceneMaxUV    = pc.rpCascadeDistances.zw;
	const float2 frostMinUV    = pc.rpDiffuseSlotParms.xy;
	const float2 frostMaxUV    = pc.rpDiffuseSlotParms.zw;
	const float2 frostUvScale  = pc.rpSpecGParms.xy;
	const float  projZOffset   = pc.rpSpecGParms.z;
	const float  volumeStr     = max( pc.rpSpecGParms.w, 0.0 );
	const float2 frostMip0Inv  = pc.rpLightFroxelParms.xy;
	const float  waveAmp       = max( pc.rpLightFroxelParms.z, 0.0 );
	const float  envContrast   = max( pc.rpLightFroxelParms.w, 0.0 );
	const float2 ssrChainSize  = pc.rpLayerBDiffuseModifier.xy;
	const float2 ssrInv2Tex    = pc.rpLayerBDiffuseModifier.zw;

	const float3 P_rel = fragment.texcoord5.xyz;
	const float3 dPdx  = ddx( P_rel );
	const float3 dPdy  = ddy( P_rel );
	const float  zSurf = max( fragment.texcoord1.z, 0.1 );

	// 2. Geometry basis and distance/resolution-invariant 3D curvature
	const float3 rawT = fragment.texcoord2.xyz;
	const float3 rawB = fragment.texcoord3.xyz;
	const float3 rawGeoN = fragment.texcoord4.xyz;
	float3 T_ws = ( dot( rawT, rawT ) > 1e-10 ) ? normalize( rawT ) : float3( 1.0, 0.0, 0.0 );
	float3 B_ws = ( dot( rawB, rawB ) > 1e-10 ) ? normalize( rawB ) : float3( 0.0, 1.0, 0.0 );
	float3 geoN_ws = ( dot( rawGeoN, rawGeoN ) > 1e-10 ) ? normalize( rawGeoN ) : float3( 0.0, 0.0, 1.0 );
	const float3 eyeDelta = pc.rpGlobalEyePos.xyz - P_rel;
	const float3 V_ws = ( dot( eyeDelta, eyeDelta ) > 1e-10 ) ? normalize( eyeDelta ) : -camFwd;
	if( dot( geoN_ws, V_ws ) < 0.0 )
	{
		geoN_ws = -geoN_ws;
		T_ws = -T_ws;
		B_ws = -B_ws;
	}
	const float worldCurv = length( fwidth( geoN_ws ) ) / max( length( fwidth( P_rel ) ), 1e-4 );
	const float geoCurv = smoothstep( 1.0 / 400.0, 1.0 / 48.0, worldCurv );

	// 3. Mask / Smudge / Crack / Dirt decoding and normal regime
	const float2 bumpUV = fragment.texcoord0.xy;
	const float2 maskUV = fragment.texcoord0.zw;
	const float2 dirtUV = fragment.texcoord1.xy;

	const float4 maskSample = hasMask ? t_GlassMask.Sample( s_Material, maskUV ) : float4( 0.0, 0.0, 0.0, 0.0 );
	// Match heatHazeWithMaskAndVertex.ps.hlsl:60-71 using unscrolled maskUV; support both .rg (textures/glass/4x4) and alpha-only masks
	const float4 vmSamp = hasVertexMask ? t_VertexMask.Sample( s_Material, maskUV ) : float4( 1.0, 1.0, 1.0, 1.0 );
	const float vtxMask = hasVertexMask ? min( max( vmSamp.r, vmSamp.g ), vmSamp.a ) : 1.0;

	float2 nXY = float2( 0.0, 0.0 );
	float2 nRefrXY = float2( 0.0, 0.0 );
	if( normalRegime == GLASS_NORM_VP1_ARCH )
	{
		const float3 P_model = float3( fragment.texcoord2.w, fragment.texcoord3.w, fragment.texcoord4.w );
		const float ph1 = dot( P_model, float3( 0.019, 0.014, 0.017 ) );
		const float ph2 = dot( P_model, float3( -0.013, 0.021, 0.011 ) );
		const float2 rollerWave = float2( cos( ph1 ) * 0.70 + sin( ph2 ) * 0.30, sin( ph1 * 0.85 ) * 0.65 - cos( ph2 * 1.15 ) * 0.35 ) * waveAmp;
		// Blend two smooth octaves so 64x64 textures/sfx/vp1 yields silky architectural optical waves
		const float4 nLow  = t_Normal.SampleLevel( s_Material, bumpUV * 0.42, 1.0 );
		const float4 nHigh = t_Normal.Sample( s_Material, bumpUV );
		const float2 vp1XY = ( ( nLow.wy * 2.0 - 1.0 ) * 0.65 + ( nHigh.wy * 2.0 - 1.0 ) * 0.35 ) * normalScale;
		nRefrXY = vp1XY + rollerWave;
		nXY = rollerWave + vp1XY * 0.45; // coherent reflection + refraction normal coupling
		if( hasMask )
		{
			const float2 mGrad = float2( ddx( maskSample.a ), ddy( maskSample.a ) );
			nXY += clamp( mGrad * 0.25, -0.022, 0.022 );
		}
	}
	else if( normalRegime == GLASS_NORM_CRACK_SHARD )
	{
		const float4 nSamp = t_Normal.Sample( s_Material, bumpUV );
		nXY = ( nSamp.wy * 2.0 - 1.0 ) * ( normalScale * vtxMask );
		nRefrXY = nXY;
	}
	else if( normalRegime == GLASS_NORM_CUSTOM_WARP )
	{
		const float4 nSamp = t_Normal.Sample( s_Material, bumpUV );
		nXY = ( nSamp.wy * 2.0 - 1.0 ) * normalScale;
		nRefrXY = nXY;
	}
	const float nXYLenSq = dot( nXY, nXY );
	if( nXYLenSq > ( 0.92 * 0.92 ) )
	{
		nXY *= 0.92 * rsqrt( nXYLenSq );
	}
	const float nRefrLenSq = dot( nRefrXY, nRefrXY );
	if( nRefrLenSq > ( 0.92 * 0.92 ) )
	{
		nRefrXY *= 0.92 * rsqrt( nRefrLenSq );
	}

	float smudge = 0.0;
	float crackEdge = 0.0;
	float effRoughness = baseRoughness;
	float smudgeRoughness = 0.32;
	float dustOp = 0.008;
	float3 dustAlbedo = float3( 0.42, 0.44, 0.45 );
	float frostFactor = 0.0;

	if( maskEncoding == GLASS_MASK_MAKEALPHA && hasMask )
	{
		smudge = smoothstep( 0.12, 0.65, maskSample.a );
		effRoughness = lerp( baseRoughness, 0.24, smudge * smudge );
		smudgeRoughness = lerp( 0.18, 0.42, smudge );
		dustOp = saturate( 0.008 + smudge * smudge * dustStrength * 0.65 );
		frostFactor = smudge * smudge * 0.18;
	}
	else if( maskEncoding == GLASS_MASK_CRACK_ALPHA )
	{
		const float rawMask = hasMask ? maskSample.a : 0.667;
		const float maskDelta = smoothstep( 0.04, 0.25, abs( rawMask - 0.667 ) );
		crackEdge = saturate( length( fwidth( nXY ) ) * 3.2 + saturate( length( nXY ) - 0.18 ) * 1.4 + maskDelta * 0.9 ) * vtxMask;
		smudge = crackEdge;
		effRoughness = lerp( baseRoughness, 0.52, crackEdge );
		smudgeRoughness = 0.28;
		dustAlbedo = lerp( dustAlbedo, float3( 0.80, 0.86, 0.92 ), crackEdge );
		dustOp = saturate( 0.015 + crackEdge * 0.55 );
		frostFactor = crackEdge * 0.65;
	}
	else if( maskEncoding == GLASS_MASK_RMAO && hasMask )
	{
		smudge = smoothstep( 0.08, 0.75, maskSample.r );
		effRoughness = clamp( maskSample.r, baseRoughness, 0.92 );
		smudgeRoughness = lerp( 0.25, 0.65, smudge );
		dustOp = saturate( 0.015 + smudge * dustStrength );
		frostFactor = smudge * 0.45;
	}

	float3 T_filter = float3( 1.0, 1.0, 1.0 );
	if( dirtMode == GLASS_DIRT_FILTER )
	{
		const float3 filtRgb = saturate( sRGBToLinearRGB( t_GlassDirt.Sample( s_Material, dirtUV ).rgb ) );
		T_filter = filtRgb;
		const float filterGrime = saturate( 1.0 - min( filtRgb.r, min( filtRgb.g, filtRgb.b ) ) );
		dustAlbedo = lerp( dustAlbedo, float3( 0.14, 0.11, 0.09 ), filterGrime * 0.85 );
		dustOp = max( dustOp, filterGrime * dustStrength * 0.25 );
		effRoughness = max( effRoughness, lerp( baseRoughness, 0.30, filterGrime * filterGrime ) );
		frostFactor = max( frostFactor, filterGrime * filterGrime * 0.16 );
	}
	else if( dirtMode == GLASS_DIRT_DIFFUSE )
	{
		const float4 diffSamp = t_GlassDirt.Sample( s_Material, dirtUV );
		const float3 diffLin = saturate( sRGBToLinearRGB( diffSamp.rgb ) );
		const float patternCov = saturate( max( diffLin.r, max( diffLin.g, diffLin.b ) ) );
		dustAlbedo = lerp( dustAlbedo, diffLin, saturate( patternCov * 1.4 ) );
		dustOp = saturate( max( dustOp, patternCov * 0.60 ) );
		effRoughness = max( effRoughness, lerp( baseRoughness, 0.58, patternCov ) );
		frostFactor = max( frostFactor, patternCov * 0.30 );
	}

	const float nZ = sqrt( max( 1.0 - saturate( dot( nXY, nXY ) ), 0.04 ) );
	const float3 N_ws = normalize( T_ws * nXY.x + B_ws * nXY.y + geoN_ws * nZ );
	const float NdotV = saturate( dot( N_ws, V_ws ) );
	const float smudgeWeight = saturate( smudge * 1.35 + crackEdge );
	const float F0 = ( ( ior - 1.0 ) / ( ior + 1.0 ) ) * ( ( ior - 1.0 ) / ( ior + 1.0 ) );

	// 4. Hi-Z depth gap, slab/3D volumetric optics & Beer-Lambert transmittance (before heavy light loop for low VGPR lifetime)
	const int2 pxMin = int2( viewOrigin );
	const int2 pxMax = int2( viewOrigin + pc.rpWindowCoord.zw - 1.0 );
	const int2 px0 = clamp( int2( fragment.position.xy ), pxMin, pxMax );
	float devZ0 = 0.0;
	const float zBehind0 = hiZValid ? GlassDepthSample( px0, viewOrigin, pc.rpWindowCoord.xy, obliqueTerms, projZScale, projZOffset, devZ0 ) : zSurf;
	const float gap0 = hiZValid ? max( zBehind0 - zSurf, 0.0 ) : 0.0;

	const float3 n_vs = normalize( float3( dot( N_ws, camRight ), dot( N_ws, camUp ), -dot( N_ws, camFwd ) ) );
	const float3 v_vs = float3( dot( V_ws, camRight ), dot( V_ws, camUp ), -dot( V_ws, camFwd ) );
	const float3 refrDirSurfVS = refract( -v_vs, n_vs, 1.0 / ior );
	const float cosThetaI = max( dot( n_vs, v_vs ), 0.08 );
	const float cosThetaT = max( dot( -refrDirSurfVS, n_vs ), 0.25 );
	const float oneMinusCosI = saturate( 1.0 - cosThetaI );
	const float oneMinusNdotV = saturate( 1.0 - NdotV );

	// Perspective-scaled screen-space normal refraction + smooth contact fade (computed before light loop to reduce VGPR lifetime)
	const float3 deltaN_ws = T_ws * nRefrXY.x + B_ws * nRefrXY.y;
	float2 deltaN_screen = float2( dot( deltaN_ws, camRight ), -dot( deltaN_ws, camUp ) );
	// Curved 3D glass cylinders/bio-tanks: add smooth geometric rim lens bend (zero on flat windows)
	if( geoCurv > 0.05 )
	{
		deltaN_screen += float2( dot( geoN_ws, camRight ), -dot( geoN_ws, camUp ) ) * ( geoCurv * oneMinusNdotV * 0.50 );
	}
	const float iorBend = saturate( ( 1.0 - 1.0 / ior ) / 0.34 );
	const float contactFade = hiZValid ? smoothstep( 0.0, 12.0, gap0 ) : 1.0;
	const float perspScale = clamp( 96.0 / max( zSurf, 24.0 ), 0.35, 1.45 );
	const float grazingBoost = 1.0 + 0.45 * oneMinusNdotV;
	const float curvBoost = lerp( 1.0, 1.35, geoCurv );
	const float refractAmt = ( refractThick > 1e-4 )
		? ( 0.026 * ( refractThick / 6.0 ) * iorBend * contactFade * perspScale * grazingBoost * curvBoost )
		: 0.0;
	const float2 fovScale = float2( abs( projX ), abs( projY ) ) * 0.85;
	const float2 viewFrac = pc.rpWindowCoord.zw * invSceneSize;
	const float2 refractUvBase = clamp( -deltaN_screen * ( refractAmt * fovScale ), -0.12, 0.12 ) * viewFrac;
	const float dispEff = ( refractAmt > 1e-5 ) ? ( dispBase * smoothstep( 0.005, 0.15, length( nRefrXY ) ) ) : 0.0;

	const float dustOpAngle = saturate( dustOp * ( 0.55 + 0.45 * oneMinusNdotV ) );
	const float R_slab_env = GlassSlabFresnelRoughness( NdotV, F0, effRoughness * 0.45 ) * ( 1.0 - 0.50 * dustOpAngle );
	const float tintMax = max( entTint.r, max( entTint.g, entTint.b ) );
	const float tintMin = min( entTint.r, min( entTint.g, entTint.b ) );
	const float tintChroma = tintMax - tintMin;

	const float slabPath = ( 1.0 / cosThetaT ) * ( 1.0 + 1.35 * oneMinusCosI * oneMinusCosI );
	const float volBlend = saturate( max( geoCurv, saturate( tintChroma * 2.5 ) ) * volumeStr );
	const float volChord = min( gap0, 48.0 ) * 0.065 + slabPath * ( 1.0 + 2.5 * pow( oneMinusCosI, 1.8 ) );
	const float opticalPath = lerp( slabPath, volChord, volBlend );

	const float3 sigmaIron = float3( 0.028, 0.008, 0.014 );
	const float3 tubeAbsorb = -log( clamp( entTint / max( tintMax, 1.0 ), 0.08, 1.0 ) ) * 0.28;
	const float3 sigmaVol = lerp( sigmaIron, tubeAbsorb + sigmaIron, saturate( tintChroma * 2.5 ) );
	const float3 T_vol = exp( -sigmaVol * opticalPath );
	const float3 volScatterTint = lerp( float3( 0.85, 0.92, 0.96 ), entTint / max( tintMax, 1e-4 ), saturate( tintChroma * 2.5 ) );
	const float3 volScatter = ( 0.05 + 0.22 * pow( oneMinusNdotV, 1.6 ) ) * volBlend * volScatterTint;

	const float3 T_noFilter = saturate( ( 1.0 - R_slab_env ) * ( 1.0 - dustOpAngle ) * T_vol );
	const float3 T_total = saturate( T_noFilter * T_filter );

	// 5. Forward+ clustered lighting (1-tap PCF + Tokuyoshi AA + Karis lamps + 3D backlit HG) + L2 SH ambient
	LL_SURFACE surf;
	surf.position        = P_rel;
	surf.dPdx            = dPdx;
	surf.dPdy            = dPdy;
	surf.V_ws            = V_ws;
	surf.N_ws            = N_ws;
	surf.NdotV           = NdotV;
	surf.viewDepth       = zSurf;
	surf.surfFlags       = uint( pcSurf.rpSurfLights.w + 0.5 );
	surf.F0              = F0;
	surf.baseRoughness   = baseRoughness;
	surf.smudgeRoughness = smudgeRoughness;
	surf.smudgeWeight    = smudgeWeight;
	surf.crackEdge       = crackEdge;
	surf.specAAKernel    = SpecularAAKernel( N_ws, pc.rpShadingTune.w );
	surf.specBoost       = specBoost;
	surf.dustAlbedo      = dustAlbedo;
	surf.dustOp          = dustOpAngle;
	surf.volBlend        = volBlend;
	surf.T_vol           = T_vol;
	surf.volScatter      = volScatter;

	float3 L_direct = float3( 0.0, 0.0, 0.0 );
	if( pc.rpForwardView.w < 0.5 && pcSurf.rpSurfLights.y > 0.0 && pc.rpRecordCounts.x > 0.0 )
	{
		const uint2 llPixel = uint2( max( fragment.position.xy - pc.rpForwardView.xy, 0.0 ) );
		L_direct = LL_AccumulateLights( uint( pcSurf.rpSurfLights.z + 0.5 ), uint( pcSurf.rpSurfLights.x + 0.5 ), uint( pcSurf.rpSurfLights.y + 0.5 ), llPixel, zSurf, surf );
	}

	float3 shCoeffs[9];
	[unroll]
	for( int shIdx = 0; shIdx < 9; shIdx++ )
	{
		shCoeffs[shIdx] = pc.rpSHIrradiance[shIdx].rgb;
	}
	// A-P3: evaluate L2 SH basis once for N_ws and derive -N_ws by negating odd (band-1) harmonics.
	float shBasis[9];
	GlassShEvaluateL2( N_ws, shBasis );
	const float3 shEven  = shCoeffs[0] * shBasis[0]
						 + ( shCoeffs[4] * shBasis[4] + shCoeffs[5] * shBasis[5] + shCoeffs[6] * shBasis[6] + shCoeffs[7] * shBasis[7] + shCoeffs[8] * shBasis[8] ) * 0.25;
	const float3 shOdd   = ( shCoeffs[1] * shBasis[1] + shCoeffs[2] * shBasis[2] + shCoeffs[3] * shBasis[3] ) * ( 2.0 / 3.0 );
	const float3 shFront = max( shEven + shOdd, 0.0 );
	const float3 shBack  = max( shEven - shOdd, 0.0 );
	const float3 shAvg   = 0.5 * ( shFront + shBack );
	const float3 reflWS  = reflect( -V_ws, N_ws );
	const float horizRaw = saturate( 1.0 + 1.3 * min( dot( reflWS, N_ws ), dot( reflWS, geoN_ws ) ) );
	const float horizFade = horizRaw * horizRaw;

	const float curvedTintVol = geoCurv * smoothstep( 0.22, 0.45, tintChroma ) * volumeStr;
	const float maskCloud = hasMask ? ( 0.30 + 0.95 * maskSample.a ) : 0.65;
	const float cylEdge = 0.28 + 0.72 * pow( oneMinusNdotV, 1.35 );
	const float3 volBioGlow = ( 0.065 * curvedTintVol * ( cylEdge * maskCloud + 0.85 * R_slab_env ) * horizFade ) * entTint;
	const float3 L_amb = ( shFront * dustOpAngle + shBack * dustOpAngle * 0.45 ) * dustAlbedo
					   + shAvg * volScatter * T_vol
					   + shAvg * ( 0.22 * saturate( tintChroma * 2.5 ) * ( 0.30 + 0.70 * R_slab_env ) * horizFade ) * entTint
					   + volBioGlow;

	// 6. Reflections: lean 10-step inline SSR + 6-step depth-cube parallax 3-probe fallback
	float3 envRad = float3( 0.0, 0.0, 0.0 );
	const float envVis = R_slab_env * envBoost;
	if( useCustomCube )
	{
		if( envVis >= 1e-3 )
		{
			envRad = sRGBToLinearRGB( GlassScrub3( t_CustomEnvCube.SampleLevel( s_LinearClamp, reflWS, effRoughness * 6.0 ).rgb ) );
			envRad = ShapeGlassEnvRadiance( envRad, envContrast );
		}
	}
	else if( envVis >= 1e-3 )
	{
		const float3 reflVS = float3( dot( reflWS, camRight ), dot( reflWS, camUp ), -dot( reflWS, camFwd ) );
		float ssrConf = 0.0;
		float ssrHitDist = 0.0;
		float3 ssrRad = float3( 0.0, 0.0, 0.0 );

		// A-P3: gate 12-tap inline SSR Hi-Z march on Fresnel / roughness cutoff; A-P4: animate IGN only when TAA is active.
		[branch]
		if( hiZValid && ssrActive && envVis >= 0.01 && effRoughness < 0.36 && reflVS.z < -0.05 && ssrChainSize.x > 0.0 )
		{
			const float3 dEye = P_rel - pc.rpGlobalEyePos.xyz;
			const float3 posVS = float3( dot( dEye, camRight ), dot( dEye, camUp ), -dot( dEye, camFwd ) );
			const float maxTraceDist = min( max( zSurf * 4.0, 180.0 ), 512.0 );
			const float stepDist = maxTraceDist * ( 1.0 / 10.0 );
			float stepOffset = 0.75;
			if( taaActive )
			{
				const float frameIdx = pc.rpShadingTune.z;
				const float2 ignPx = fragment.position.xy + float2( 5.588238 * frameIdx, 5.588238 * frameIdx );
				const float ign = frac( 52.9829189 * frac( dot( ignPx, float2( 0.06711056, 0.00583715 ) ) ) );
				stepOffset = 0.5 + 0.5 * ign;
			}
			float tPrev = 0.0;
			float tHit = 0.0;
			bool found = false;

			[loop]
			for( int si = 0; si < 10; si++ )
			{
				const float tCur = stepDist * ( float( si ) + stepOffset );
				const float3 pVS = posVS + reflVS * tCur;
				const float depthRay = -pVS.z;
				if( depthRay <= 1.0 )
				{
					break;
				}
				const float2 vUV = float2( 0.5 + 0.5 * ( pVS.x * projX / depthRay ), 0.5 - 0.5 * ( pVS.y * projY / depthRay ) );
				if( any( vUV < 0.0 ) || any( vUV > 1.0 ) )
				{
					break;
				}
				const int2 pxRay = clamp( int2( viewOrigin + vUV * pc.rpWindowCoord.zw ), pxMin, pxMax );
				float devZRay = 0.0;
				const float depthScene = GlassDepthSample( pxRay, viewOrigin, pc.rpWindowCoord.xy, obliqueTerms, projZScale, projZOffset, devZRay );
				const float diff = depthRay - depthScene;
				const bool nonSkyRay = ( projZScale > 0.0 ) ? ( devZRay > 1e-6 ) : ( devZRay < ( 1.0 - 1e-6 ) );
				if( diff > 0.0 && diff < max( 8.0, tCur * 0.25 ) && nonSkyRay && !GlassIsWeaponDepth( devZRay, projZScale, allowWeaponReject ) )
				{
					tHit = tCur;
					found = true;
					break;
				}
				tPrev = tCur;
			}

			if( found )
			{
				float lo = tPrev;
				float hi = tHit;
				[unroll]
				for( int bi = 0; bi < 2; bi++ )
				{
					const float mid = 0.5 * ( lo + hi );
					const float3 pVS = posVS + reflVS * mid;
					const float depthRay = -pVS.z;
					const float2 vUV = clamp( float2( 0.5 + 0.5 * ( pVS.x * projX / depthRay ), 0.5 - 0.5 * ( pVS.y * projY / depthRay ) ), 0.0, 1.0 );
					const int2 pxRay = clamp( int2( viewOrigin + vUV * pc.rpWindowCoord.zw ), pxMin, pxMax );
					float devZRay = 0.0;
					const float depthScene = GlassDepthSample( pxRay, viewOrigin, pc.rpWindowCoord.xy, obliqueTerms, projZScale, projZOffset, devZRay );
					if( depthRay > depthScene && !GlassIsWeaponDepth( devZRay, projZScale, allowWeaponReject ) )
					{
						hi = mid;
					}
					else
					{
						lo = mid;
					}
				}
				const float3 hitPosRel = P_rel + reflWS * hi;
				if( dot( hitPosRel - P_rel, geoN_ws ) > 0.5 )
				{
					const float4 hitH = float4( hitPosRel, 1.0 );
					const float4 clipSSR = float4(
						dot( pc.rpGlobalLightOrigin, hitH ),
						dot( pc.rpJitterTexScale, hitH ),
						dot( pc.rpJitterTexOffset, hitH ),
						dot( pc.rpShading, hitH ) );
					if( clipSSR.w > 1e-3 )
					{
						const float2 ndcSSR = clipSSR.xy / clipSSR.w;
						const float2 qSSR = float2( ( ndcSSR.x * 0.5 + 0.5 ) * ssrChainSize.x, ( 0.5 - ndcSSR.y * 0.5 ) * ssrChainSize.y );
						if( all( qSSR >= 0.0 ) && all( qSSR <= ssrChainSize ) )
						{
							const float2 border = min( qSSR, ssrChainSize - qSSR );
							const float edge = smoothstep( 0.0, max( 0.05 * ssrChainSize.y, 1.0 ), min( border.x, border.y ) );
							const float awayFade = smoothstep( 0.05, 0.22, -reflVS.z );
							const float roughFade = 1.0 - smoothstep( 0.20, 0.36, effRoughness );
							const float mipSSR = clamp( effRoughness * 5.0, 0.0, 4.0 );
							ssrRad = GlassScrub3( t_SsrColor.SampleLevel( s_LinearClamp, qSSR * ssrInv2Tex, mipSSR ).rgb );
							ssrConf = edge * awayFade * roughFade;
							ssrHitDist = hi;
						}
					}
				}
			}
		}

		float3 probeRad = float3( 0.0, 0.0, 0.0 );
		const bool canMarchDepth = probesActive && ( pc.rpWobbleSkyX.w > 0.5 );
		const float probeFarDist = canMarchDepth ? length( pc.rpWobbleSkyY.xyz - pc.rpWobbleSkyZ.xyz ) : 0.0;
		const bool marchDepthActive = canMarchDepth && ( probeFarDist > 1e-2 );
		float reflHitDist = marchDepthActive ? probeFarDist : 256.0;
		// A-P3: skip envprobe reflection block when inline SSR already returned full coverage (>= 0.995).
		[branch]
		if( probesActive && ssrConf < 0.995 )
		{
			float3 blend = pc.rpLocalLightOrigin.xyz;
			float reflOcc = 1.0;
			float3 dir1 = reflWS;
			float3 dir2 = reflWS;
			float3 dir3 = reflWS;
			if( marchDepthActive )
			{
				const float v1 = ( blend.x > 1e-4 && pc.rpTexGen0S.w > 0.0 ) ? ProbeVisibility( t_DepthCubeMap, s_LinearClamp, P_rel, pc.rpTexGen0S.xyz, probeFarDist ) : 1.0;
				const float v2 = ( blend.y > 1e-4 && pc.rpTexGen0T.w > 0.0 ) ? ProbeVisibility( t_DepthCubeMap2, s_LinearClamp, P_rel, pc.rpTexGen0T.xyz, probeFarDist ) : 1.0;
				const float v3 = ( blend.z > 1e-4 && pc.rpTexGen0Q.w > 0.0 ) ? ProbeVisibility( t_DepthCubeMap3, s_LinearClamp, P_rel, pc.rpTexGen0Q.xyz, probeFarDist ) : 1.0;
				const float3 w = blend * float3( v1, v2, v3 );
				const float wSum = w.x + w.y + w.z;
				blend = lerp( blend, w / max( wSum, 1e-4 ), smoothstep( 0.005, 0.05, wSum ) );

				const float3 marchDir = GlassParallaxProbeDir( t_DepthCubeMap, s_LinearClamp, P_rel, reflWS, pc.rpTexGen0S.xyz, probeFarDist, pc.rpWobbleSkyZ.w, reflOcc, reflHitDist );
				const float3 hitPos = P_rel + reflWS * reflHitDist;
				dir1 = ( pc.rpTexGen0S.w > 0.0 ) ? normalize( hitPos - pc.rpTexGen0S.xyz ) : marchDir;
				dir2 = ( pc.rpTexGen0T.w > 0.0 ) ? normalize( hitPos - pc.rpTexGen0T.xyz ) : marchDir;
				dir3 = ( pc.rpTexGen0Q.w > 0.0 ) ? normalize( hitPos - pc.rpTexGen0Q.xyz ) : marchDir;
			}
			const float mipCube = clamp( effRoughness * 9.0, 0.0, 9.0 );

			if( blend.x > 1e-4 )
			{
				probeRad += t_RadianceCubeMap1.SampleLevel( s_LinearClamp, dir1, mipCube ).rgb * blend.x;
			}
			if( blend.y > 1e-4 )
			{
				probeRad += t_RadianceCubeMap2.SampleLevel( s_LinearClamp, dir2, mipCube ).rgb * blend.y;
			}
			if( blend.z > 1e-4 )
			{
				probeRad += t_RadianceCubeMap3.SampleLevel( s_LinearClamp, dir3, mipCube ).rgb * blend.z;
			}
			probeRad = GlassScrub3( probeRad ) * reflOcc;
		}

		envRad = lerp( probeRad, ssrRad, ssrConf );
	#if USE_FROXEL_FOG
		if( ssrFogScale > 0.0 && froxelFogParms.boundsParms.w > 0.0 )
		{
			const float probeMarchLen = min( reflHitDist, 256.0 );
			if( !ssrAlreadyFogged )
			{
				const float marchLen = max( lerp( probeMarchLen, min( ssrHitDist, 256.0 ), ssrConf ), 1.0 );
				float3 segIn = float3( 0.0, 0.0, 0.0 );
				float segT = 1.0;
				FroxelMarchReflectedSegment( t_FroxelResolved, P_rel, P_rel + reflWS * marchLen, 4, segIn, segT );
				envRad = envRad * lerp( 1.0, segT, ssrFogScale ) + segIn * ssrFogScale;
			}
			else if( probesActive && ssrConf < 0.99 )
			{
				float3 segIn = float3( 0.0, 0.0, 0.0 );
				float segT = 1.0;
				FroxelMarchReflectedSegment( t_FroxelResolved, P_rel, P_rel + reflWS * max( probeMarchLen, 1.0 ), 4, segIn, segT );
				const float3 probeFogged = probeRad * lerp( 1.0, segT, ssrFogScale ) + segIn * ssrFogScale;
				envRad = lerp( probeFogged, ssrRad, ssrConf );
			}
		}
	#endif
		envRad = ShapeGlassEnvRadiance( envRad, envContrast );
	}

	const float3 L_env = envRad * R_slab_env * lerp( float3( 1.0, 1.0, 1.0 ), entTint, 0.45 * saturate( tintChroma * 2.5 ) ) * horizFade * envBoost;

	// 7. AVBOIT foreground particle guard + scene refraction/frost fetch
	float fgTrans = 1.0;
	if( !noSceneCopy && pc.rpLayerBSpecularModifier.x > 0.0 )
	{
		const float2 viewUV0 = ( fragment.position.xy - viewOrigin ) * pc.rpWindowCoord.xy;
		const float sSlice = saturate( log( 1.0 + max( zSurf, 0.0 ) * pc.rpLayerBSpecularModifier.x ) * pc.rpLayerBSpecularModifier.y ) * 64.0;
		const float wCoord = ( max( sSlice, 1.0 ) - 0.5 ) * ( 1.0 / 64.0 );
		fgTrans = lerp( 1.0, t_AvboitTransmittance.SampleLevel( s_LinearClamp, float3( saturate( viewUV0 ) * pc.rpLayerBSpecularModifier.zw, wCoord ), 0.0 ), saturate( sSlice ) );
	}

	const float3 surfaceAdd = ( L_direct + L_amb + L_env ) * fgTrans;

	// 8. Debug visualizations or single-application radiative FroxelFog composite
	const float shardAlpha = useVtxColor ? saturate( fragment.color.a ) : 1.0;

	if( debugMode == 1u )
	{
		result.color = float4( float3( R_slab_env, R_slab_env, R_slab_env ), 1.0 );
		return;
	}
	else if( debugMode == 2u )
	{
		result.color = float4( GlassScrub3( L_env ), 1.0 );
		return;
	}
	else if( debugMode == 3u )
	{
		result.color = float4( GlassScrub3( L_direct + L_amb ), 1.0 );
		return;
	}
	else if( debugMode == 4u )
	{
		result.color = float4( effRoughness, smudgeWeight, crackEdge, 1.0 );
		return;
	}
	else if( debugMode == 5u )
	{
		result.color = float4( volBlend, saturate( gap0 / 24.0 ), geoCurv, 1.0 );
		return;
	}

	float3 bgColor = float3( 0.0, 0.0, 0.0 );
	if( !noSceneCopy )
	{
		const float2 rawUvOffset = refractUvBase * fgTrans;
		const float2 sceneUV0 = clamp( fragment.position.xy * invSceneSize, sceneMinUV, sceneMaxUV );
		float2 sampleUV = clamp( sceneUV0 + rawUvOffset, sceneMinUV, sceneMaxUV );
		float guardScale = 1.0;
		const float fgCutoff = zSurf - max( 1.5, zSurf * 0.015 );
		if( hiZValid )
		{
			// 2-step progressive foreground depth guard (full -> half -> unrefracted) to prevent foreground bleeding & hard silhouette jumps
			const int2 px1 = clamp( int2( sampleUV / invSceneSize ), pxMin, pxMax );
			float devZ1 = 0.0;
			const float zBehind1 = GlassDepthSample( px1, viewOrigin, pc.rpWindowCoord.xy, obliqueTerms, projZScale, projZOffset, devZ1 );
			if( zBehind1 < fgCutoff || GlassIsWeaponDepth( devZ1, projZScale, allowWeaponReject ) )
			{
				const float2 halfUV = clamp( sceneUV0 + rawUvOffset * 0.5, sceneMinUV, sceneMaxUV );
				const int2 pxHalf = clamp( int2( halfUV / invSceneSize ), pxMin, pxMax );
				float devZHalf = 0.0;
				const float zBehindHalf = GlassDepthSample( pxHalf, viewOrigin, pc.rpWindowCoord.xy, obliqueTerms, projZScale, projZOffset, devZHalf );
				if( zBehindHalf < fgCutoff || GlassIsWeaponDepth( devZHalf, projZScale, allowWeaponReject ) )
				{
					sampleUV = sceneUV0;
					guardScale = 0.0;
				}
				else
				{
					sampleUV = halfUV;
					guardScale = 0.5;
				}
			}
		}

		// Engage dispersion against actual refraction normal nRefrXY; depth-guard both uvR and uvB taps per-channel.
		if( dispEff >= 0.004 && guardScale > 0.0 )
		{
			const float2 effOffset = rawUvOffset * guardScale;
			float2 uvR = clamp( sceneUV0 + effOffset * ( 1.0 + dispEff ), sceneMinUV, sceneMaxUV );
			float2 uvB = clamp( sceneUV0 + effOffset * max( 1.0 - dispEff, 0.0 ), sceneMinUV, sceneMaxUV );
			if( hiZValid )
			{
				const int2 pxR = clamp( int2( uvR / invSceneSize ), pxMin, pxMax );
				float devZR = 0.0;
				const float zBehindR = GlassDepthSample( pxR, viewOrigin, pc.rpWindowCoord.xy, obliqueTerms, projZScale, projZOffset, devZR );
				if( zBehindR < fgCutoff || GlassIsWeaponDepth( devZR, projZScale, allowWeaponReject ) )
				{
					uvR = sampleUV;
				}
				const int2 pxB = clamp( int2( uvB / invSceneSize ), pxMin, pxMax );
				float devZB = 0.0;
				const float zBehindB = GlassDepthSample( pxB, viewOrigin, pc.rpWindowCoord.xy, obliqueTerms, projZScale, projZOffset, devZB );
				if( zBehindB < fgCutoff || GlassIsWeaponDepth( devZB, projZScale, allowWeaponReject ) )
				{
					uvB = sampleUV;
				}
			}
			bgColor.r = GlassScrubFinite( t_SceneColor.SampleLevel( s_LinearClamp, uvR, 0.0 ).r );
			bgColor.g = GlassScrubFinite( t_SceneColor.SampleLevel( s_LinearClamp, sampleUV, 0.0 ).g );
			bgColor.b = GlassScrubFinite( t_SceneColor.SampleLevel( s_LinearClamp, uvB, 0.0 ).b );
		}
		else
		{
			bgColor = GlassScrub3( t_SceneColor.SampleLevel( s_LinearClamp, sampleUV, 0.0 ).rgb );
		}

		if( hasFrost && frostScale > 1e-4 && frostFactor > 0.02 )
		{
			const float frostBlend = saturate( frostFactor * frostScale ) * fgTrans;
			const float frostMip = clamp( frostBlend * 1.4, 0.0, 1.5 );
			const float2 halfF = frostMip0Inv * exp2( frostMip ) * 0.5;
			const float2 extraInset = max( halfF - 2.0 * frostMip0Inv, float2( 0.0, 0.0 ) );
			const float2 frostUV = clamp( sampleUV * frostUvScale, frostMinUV + extraInset, max( frostMaxUV - extraInset, frostMinUV + extraInset ) );
			const float3 frostCol = GlassScrub3( t_SceneFrost.SampleLevel( s_LinearClamp, frostUV, frostMip ).rgb );
			bgColor = lerp( bgColor, frostCol, frostBlend );
		}
	}

#if USE_FROXEL_FOG
	const float4 fog = FroxelFogSamplePixel( fragment.position.xy, zSurf );
#else
	const float4 fog = float4( 0.0, 0.0, 0.0, 1.0 );
#endif

	if( noSceneCopy )
	{
		const float3 T_blend = ( dirtMode == GLASS_DIRT_FILTER ) ? T_noFilter : T_total;
		const float T_scalar = saturate( dot( T_blend, float3( 0.2126, 0.7152, 0.0722 ) ) );
		const float3 outRgb = GlassScrub3( surfaceAdd * fog.a + ( 1.0 - T_scalar ) * fog.rgb );
		const float rawAlpha = lerp( 1.0, T_scalar, shardAlpha );
		const float outDstAlpha = ( ( asuint( rawAlpha ) & 0x7FFFFFFFu ) <= 0x7F7FFFFFu ) ? saturate( rawAlpha ) : 1.0;
		result.color = float4( outRgb * shardAlpha, outDstAlpha );
	}
	else
	{
		const float3 T_eff = lerp( float3( 1.0, 1.0, 1.0 ), T_total, fgTrans );
		float3 sceneRgb = bgColor * T_eff + ( ( 1.0 - T_total ) * fgTrans ) * fog.rgb + fog.a * surfaceAdd;
		if( shardAlpha < 0.999 )
		{
			// A-m3: fade glass shard edges toward unrefracted scene background instead of refracted bgColor.
			const float2 bgUV0 = clamp( fragment.position.xy * invSceneSize, sceneMinUV, sceneMaxUV );
			const float3 bgUnrefracted = GlassScrub3( t_SceneColor.SampleLevel( s_LinearClamp, bgUV0, 0.0 ).rgb );
			sceneRgb = lerp( bgUnrefracted, sceneRgb, shardAlpha );
		}
		result.color = float4( GlassScrub3( sceneRgb ), 1.0 );
	}
}
