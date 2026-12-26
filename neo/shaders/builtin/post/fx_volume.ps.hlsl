// WP-SPRITE-FX (Stage 4): Placeable 3D FX volume evaluator with animated 2D sprite sheets,
// linear-HDR 2-slot FX sandwich (Bottom <-> Middle Sprite <-> Top), PBR channel feed router,
// linear-HDR tonal + 3-point parametric curve grading, branchless 4-mode blending, and
// companion screen-space distortion (heatHaze / refraction / topWarpsBottom) with foreground guard.

#include "global_inc.hlsl"
#include "builtin/post/fx_volume_cb.h"

#if defined( USE_FROXEL_FOG ) && USE_FROXEL_FOG
#define FROXEL_FOG_SET 0
#include "froxel_fog.inc.hlsl"
#endif

// *INDENT-OFF*
cbuffer c_FxVolume : register( b0 )
{
	FxVolumeConstants g_Fx;
};

Texture2D			t_SceneColor			: register( t0 );
Texture2D<float>	t_SceneDepth			: register( t1 );
Texture2D			t_Sprite				: register( t2 );
Texture2D			t_Bottom				: register( t3 );
Texture2D			t_Top					: register( t4 );
Texture3D<float>	t_AvboitTransmittance	: register( t5 );

SamplerState		s_LinearClamp	: register( s0 );
SamplerState		s_LinearWrap	: register( s1 );

struct PS_IN
{
	float4 position : SV_Position;
};

struct PS_OUT
{
	float4 color : SV_Target0;
#if defined( USE_GLOW ) && USE_GLOW
	float4 glow  : SV_Target1;
#endif
};
// *INDENT-ON*

float FxScrubFinite( float v )
{
	return ( ( asuint( v ) & 0x7FFFFFFFu ) <= 0x7F7FFFFFu ) ? max( v, 0.0 ) : 0.0;
}

float3 FxScrubFinite3( float3 v )
{
	return float3( FxScrubFinite( v.r ), FxScrubFinite( v.g ), FxScrubFinite( v.b ) );
}

float FxLinearizeDepth( float deviceZ, float projZScale, float projZOffset )
{
	const float denom = deviceZ + projZOffset;
	if( projZScale > 0.0 )
	{
		return ( denom > 1e-7 ) ? ( projZScale / denom ) : 1e5;
	}
	return ( denom < -1e-7 ) ? ( projZScale / denom ) : 1e5;
}

float3 FxRotateHue( float3 col, float hueDeg )
{
	if( abs( hueDeg ) <= 1e-4 )
	{
		return col;
	}
	const float rad = hueDeg * 0.0174532925;
	const float cosA = cos( rad );
	const float sinA = sin( rad );
	const float3 k = float3( 0.57735027, 0.57735027, 0.57735027 );
	return col * cosA + cross( k, col ) * sinA + k * dot( k, col ) * ( 1.0 - cosA );
}

float3 FxApplyTonalAndCurve( float3 col, float4 tonal, float3 curve )
{
	// Linear HDR exposure, contrast around middle grey (0.18), Rec.709 saturation, hue rotate
	col = max( col, float3( 0.0, 0.0, 0.0 ) );
	col *= exp2( clamp( tonal.x, -12.0, 12.0 ) );

	const float pivot = 0.18;
	col = max( ( col - pivot ) * tonal.y + pivot, float3( 0.0, 0.0, 0.0 ) );

	const float lum = dot( col, float3( 0.2126, 0.7152, 0.0722 ) );
	col = max( lerp( float3( lum, lum, lum ), col, tonal.z ), float3( 0.0, 0.0, 0.0 ) );

	col = max( FxRotateHue( col, tonal.w ), float3( 0.0, 0.0, 0.0 ) );

	// 3-point parametric curve: x = lift, y = gamma, z = gain
	col = max( col * curve.z + curve.x, float3( 0.0, 0.0, 0.0 ) );
	const float invGamma = 1.0 / max( curve.y, 0.1 );
	col = float3(
		( col.r > 1e-6 ) ? pow( col.r, invGamma ) : 0.0,
		( col.g > 1e-6 ) ? pow( col.g, invGamma ) : 0.0,
		( col.b > 1e-6 ) ? pow( col.b, invGamma ) : 0.0 );
	return col;
}

// Evaluates a single PBR/RGBA/Distortion feed, returning linear color (.rgba) and tangent XY distortion vector
float4 FxSampleFeed( Texture2D tex, float2 uv, uint feed, bool isYCoCg, bool isNormalSwizzle, bool needsSrgbDecode, out float2 outDistortVec )
{
	const float4 raw = tex.Sample( s_LinearWrap, uv );
	outDistortVec = raw.rg * 2.0 - 1.0;

	if( feed == 3u )
	{
		// Normal map feed: TD_BUMP stores (R=variance, G=NY, B=aniso, A=NX) -> .wy = (NX, NY)
		float3 n;
		if( isNormalSwizzle )
		{
			const float2 nxy = clamp( raw.wy * 2.0 - 1.0, -0.995, 0.995 );
			const float nz = sqrt( saturate( 1.0 - dot( nxy, nxy ) ) );
			n = float3( nxy, nz );
		}
		else
		{
			const float3 nr = raw.rgb * 2.0 - 1.0;
			n = ( dot( nr, nr ) > 1e-6 ) ? normalize( nr ) : float3( 0.0, 0.0, 1.0 );
		}
		outDistortVec = n.xy;
		return float4( n * 0.5 + 0.5, 1.0 );
	}

	if( isYCoCg )
	{
		const float3 rgb = sRGBToLinearRGB( ConvertYCoCgToRGB( half4( raw ) ) );
		outDistortVec = rgb.rg * 2.0 - 1.0;
		if( feed == 2u )
		{
			return float4( 1.0, 1.0, 1.0, 1.0 );
		}
		return float4( rgb, 1.0 );
	}

	// Scalar channels auto-expand to .rrr
	if( feed == 2u )
	{
		return float4( raw.aaa, 1.0 );
	}
	if( feed == 4u )
	{
		return float4( raw.rrr, 1.0 );
	}
	if( feed == 5u )
	{
		return float4( raw.ggg, 1.0 );
	}
	if( feed == 6u )
	{
		return float4( raw.bbb, 1.0 );
	}
	if( feed == 7u )
	{
		return float4( raw.aaa, 1.0 );
	}
	return needsSrgbDecode ? float4( sRGBToLinearRGB( raw.rgb ), raw.a ) : raw;
}

float4 FxEvalLayer( Texture2D tex, float2 uv01, float4 typeFeedSize, float4 scrollDistort, float4 tonal, float4 curve,
					bool hasTex, bool isYCoCg, bool isNormalSwizzle, bool needsSrgbDecode, float timeSec, out float2 outDistort )
{
	const uint layerType = uint( typeFeedSize.x + 0.5 );
	const uint feed = uint( typeFeedSize.y + 0.5 );
	outDistort = float2( 0.0, 0.0 );
	if( layerType == 0u )
	{
		return float4( 0.0, 0.0, 0.0, 0.0 );
	}

	const float2 uv = ( uv01 - 0.5 ) / max( typeFeedSize.zw, float2( 0.01, 0.01 ) ) + 0.5 + scrollDistort.xy * timeSec;
	float4 sampleCol;
	float2 vec = float2( 0.0, 0.0 );
	if( hasTex )
	{
		sampleCol = FxSampleFeed( tex, uv, feed, isYCoCg, isNormalSwizzle, needsSrgbDecode, vec );
	}
	else
	{
		// Procedural animated distortion ripple fallback when heatHaze/refraction has no external map bound
		const float freq = max( scrollDistort.w, 0.1 ) * 6.2831853;
		const float w1 = sin( uv.x * freq + timeSec * 4.2 );
		const float w2 = cos( uv.y * freq * 1.17 - timeSec * 3.5 );
		vec = float2( w1, w2 );
		sampleCol = float4( 0.5 + 0.5 * vec.x, 0.5 + 0.5 * vec.y, 0.5, 1.0 );
	}

	outDistort = vec * scrollDistort.z;
	sampleCol.rgb = FxApplyTonalAndCurve( sampleCol.rgb, tonal, curve.xyz );
	return sampleCol;
}

float4 FxSampleSpriteFrame( float2 sheetUV, float2 sheetDDX, float2 sheetDDY, float frameIdx, float cols, float rows )
{
	const float fi = floor( frameIdx );
	const float row = floor( ( fi + 0.5 ) / cols );
	const float col = clamp( fi - row * cols, 0.0, cols - 1.0 );
	const float2 invGrid = float2( 1.0 / cols, 1.0 / rows );

	uint texW = 1u;
	uint texH = 1u;
	t_Sprite.GetDimensions( texW, texH );
	const float2 texSize = max( float2( texW, texH ), float2( 1.0, 1.0 ) );
	const float2 tilePx = texSize * invGrid;
	const float2 derivPx = max( abs( sheetDDX ), abs( sheetDDY ) ) * tilePx;
	const float mipScale = max( max( derivPx.x, derivPx.y ), 1.0 );
	const float2 inset = min( ( 0.5 / texSize ) * mipScale, 0.45 * invGrid );

	const float2 tileMin = float2( col, row ) * invGrid + inset;
	const float2 tileMax = float2( col + 1.0, row + 1.0 ) * invGrid - inset;
	const float2 atlasUV = clamp( ( float2( col, row ) + saturate( sheetUV ) ) * invGrid, tileMin, tileMax );
	return t_Sprite.SampleGrad( s_LinearClamp, atlasUV, sheetDDX * invGrid, sheetDDY * invGrid );
}

float4 FxDecodeSpriteTexel( float4 texel, bool spriteYCoCg, bool spriteNeedsSrgb )
{
	if( spriteYCoCg )
	{
		return float4( sRGBToLinearRGB( ConvertYCoCgToRGB( half4( texel ) ) ), 1.0 );
	}
	return spriteNeedsSrgb ? float4( sRGBToLinearRGB( texel.rgb ), texel.a ) : texel;
}

// Branchless linear-HDR sandwich blend acting on bottom/base (b) and top/fx (t):
// 0=add, 1=subtract, 2=overlay (HDR headroom preserved), 3=add/subtract centered at 0.5, 4=alpha
float3 FxBlend( float3 b, float3 t, uint blendMode, float opacity )
{
	if( blendMode == 4u )
	{
		return lerp( b, t, saturate( opacity ) );
	}

	const float4 w = float4(
		( blendMode == 0u ) ? 1.0 : 0.0,
		( blendMode == 1u ) ? 1.0 : 0.0,
		( blendMode == 2u ) ? 1.0 : 0.0,
		( blendMode == 3u ) ? 1.0 : 0.0 );

	const float3 addCol = b + t * opacity;
	const float3 subCol = max( b - t * opacity, float3( 0.0, 0.0, 0.0 ) );

	const float3 bc = saturate( b );
	const float3 tc = saturate( t );
	const float3 ovCore = lerp( 2.0 * bc * tc, 1.0 - 2.0 * ( 1.0 - bc ) * ( 1.0 - tc ), step( 0.5, bc ) );
	const float3 ovHeadroom = max( b - 1.0, float3( 0.0, 0.0, 0.0 ) );
	const float3 ovCol = lerp( b, ovCore + ovHeadroom, opacity );

	// mad(t, 2*opacity, b - opacity) = b + (2*t - 1) * opacity
	const float3 addSubCol = max( mad( t, 2.0 * opacity, b - opacity ), float3( 0.0, 0.0, 0.0 ) );

	return w.x * addCol + w.y * subCol + w.z * ovCol + w.w * addSubCol;
}

void main( PS_IN fragment, out PS_OUT result )
{
	result.color = float4( 0.0, 0.0, 0.0, 0.0 );
#if defined( USE_GLOW ) && USE_GLOW
	result.glow = float4( 0.0, 0.0, 0.0, 0.0 );
#endif

	const uint texFlags = uint( g_Fx.spriteSizeAndFlags.z + 0.5 );
	const uint modeFlags = uint( g_Fx.spriteSizeAndFlags.w + 0.5 );
	const bool hasSpriteTex = ( texFlags & 1u ) != 0u;
	const bool spriteYCoCg = ( texFlags & 2u ) != 0u;
	const bool bottomHasTex = ( texFlags & 4u ) != 0u;
	const bool bottomYCoCg = ( texFlags & 8u ) != 0u;
	const bool bottomNormalSwizzle = ( texFlags & 16u ) != 0u;
	const bool topHasTex = ( texFlags & 32u ) != 0u;
	const bool topYCoCg = ( texFlags & 64u ) != 0u;
	const bool topNormalSwizzle = ( texFlags & 128u ) != 0u;
	const bool spriteNeedsSrgb = ( texFlags & 256u ) != 0u;
	const bool bottomNeedsSrgb = ( texFlags & 512u ) != 0u;
	const bool topNeedsSrgb = ( texFlags & 1024u ) != 0u;

	// WP-SFX4 (P0-7): 3-bit blendMode (& 7u), billboard bit 3 (8u), debugMode << 4u
	const uint blendMode = modeFlags & 7u;
	const bool isBillboard = ( modeFlags & 8u ) != 0u;
	const uint debugMode = ( modeFlags >> 4u ) & 3u;

	// Reconstruct primary world ray for this fragment (unit distance along camFwd == linear view depth Z)
	const float2 vpUV = ( fragment.position.xy - g_Fx.viewportParms.xy ) * g_Fx.viewportParms.zw;
	const float ndcX = vpUV.x * 2.0 - 1.0;
	const float ndcY = 1.0 - vpUV.y * 2.0;
	const float latX = ( ndcX + g_Fx.projParms.y ) * g_Fx.camRight.w;
	const float latY = ( ndcY + g_Fx.projParms.z ) * g_Fx.camUp.w;
	const float3 rayDirWorld = g_Fx.camFwd.xyz + latX * g_Fx.camRight.xyz + latY * g_Fx.camUp.xyz;

	const int2 pxMin = int2( g_Fx.viewportParms.xy );
	const int2 pxSize = max( int2( 1.0 / g_Fx.viewportParms.zw + 0.5 ), int2( 1, 1 ) );
	const int2 pxMax = pxMin + pxSize - 1;
	const int2 px0 = clamp( int2( fragment.position.xy ), pxMin, pxMax );

	const float sceneDepth0 = FxLinearizeDepth( t_SceneDepth.Load( int3( px0, 0 ) ).r, g_Fx.camFwd.w, g_Fx.projParms.x );
	const float zNear = max( g_Fx.camOrigin.w, 0.1 );

	const float3 radius = max( float3( g_Fx.volAxis0.w, g_Fx.volAxis1.w, g_Fx.volAxis2.w ), float3( 0.01, 0.01, 0.01 ) );
	const float3 relOrigin = g_Fx.camOrigin.xyz - g_Fx.volOrigin.xyz;

	// Evaluate OBB / billboard intersection without early discard so 2x2 quad derivatives (ddx/ddy) remain valid
	bool hitVolume = true;
	float2 uv01 = float2( 0.0, 0.0 );
	float tSlice = 0.0;

	if( isBillboard )
	{
		tSlice = dot( g_Fx.volOrigin.xyz - g_Fx.camOrigin.xyz, g_Fx.camFwd.xyz );
		const float3 hitRel = relOrigin + tSlice * rayDirWorld;
		const float3 cR = float3( dot( g_Fx.camRight.xyz, g_Fx.volAxis0.xyz ), dot( g_Fx.camRight.xyz, g_Fx.volAxis1.xyz ), dot( g_Fx.camRight.xyz, g_Fx.volAxis2.xyz ) ) * radius;
		const float3 cU = float3( dot( g_Fx.camUp.xyz, g_Fx.volAxis0.xyz ), dot( g_Fx.camUp.xyz, g_Fx.volAxis1.xyz ), dot( g_Fx.camUp.xyz, g_Fx.volAxis2.xyz ) ) * radius;
		const float bbHalfW = max( length( cR ), 0.01 );
		const float bbHalfH = max( length( cU ), 0.01 );
		const float localU = dot( hitRel, g_Fx.camRight.xyz ) / bbHalfW;
		const float localV = dot( hitRel, g_Fx.camUp.xyz ) / bbHalfH;
		hitVolume = ( tSlice >= zNear ) && ( sceneDepth0 > tSlice ) && ( max( abs( localU ), abs( localV ) ) <= 1.0 );
		uv01 = float2( 0.5 + 0.5 * localU, 0.5 - 0.5 * localV );
	}
	else
	{
		const float3 invRadius = 1.0 / radius;
		const float3 rayOriginLocal = float3(
			dot( relOrigin, g_Fx.volAxis0.xyz ),
			dot( relOrigin, g_Fx.volAxis1.xyz ),
			dot( relOrigin, g_Fx.volAxis2.xyz ) ) * invRadius;
		const float3 rayDirLocal = float3(
			dot( rayDirWorld, g_Fx.volAxis0.xyz ),
			dot( rayDirWorld, g_Fx.volAxis1.xyz ),
			dot( rayDirWorld, g_Fx.volAxis2.xyz ) ) * invRadius;

		const float safeDirX = ( abs( rayDirLocal.x ) >= 1e-4 ) ? rayDirLocal.x : 1e-4;
		tSlice = -rayOriginLocal.x / safeDirX;
		const float3 hitLocal = rayOriginLocal + tSlice * rayDirLocal;
		hitVolume = ( abs( rayDirLocal.x ) >= 1e-4 ) && ( tSlice >= zNear ) && ( sceneDepth0 > tSlice ) && ( max( abs( hitLocal.y ), abs( hitLocal.z ) ) <= 1.0 );
		uv01 = float2( 0.5 - 0.5 * hitLocal.y, 0.5 - 0.5 * hitLocal.z );
	}

	const float depthFeather = g_Fx.volumeFeather.x;
	const float edgeFeather = g_Fx.volumeFeather.y;
	const float depthAlpha = ( depthFeather > 1e-3 ) ? saturate( ( sceneDepth0 - tSlice ) / depthFeather ) : 1.0;
	const float edgeDist = min( min( uv01.x, 1.0 - uv01.x ), min( uv01.y, 1.0 - uv01.y ) );
	const float edgeAlpha = ( edgeFeather > 1e-4 ) ? smoothstep( 0.0, edgeFeather, edgeDist ) : 1.0;
	const float volMask = hitVolume ? saturate( depthAlpha * edgeAlpha * g_Fx.entityColor.a ) : 0.0;

	const float timeSec = g_Fx.sceneClampParms.z;
	const float opacity = saturate( g_Fx.volOrigin.w );

	// 1. Evaluate Top FX layer first (supports top-warps-bottom UV distortion)
	float2 topDistort = float2( 0.0, 0.0 );
	const float4 topCol = FxEvalLayer( t_Top, uv01, g_Fx.topTypeFeedSize, g_Fx.topScrollDistort,
									   g_Fx.topTonal, g_Fx.topCurve, topHasTex, topYCoCg, topNormalSwizzle, topNeedsSrgb, timeSec, topDistort );

	// 2. Evaluate Bottom FX layer with optional top-warps-bottom UV offset
	const float2 warpedBottomUV = uv01 + topDistort * ( g_Fx.volumeFeather.z * 0.15 );
	float2 bottomDistort = float2( 0.0, 0.0 );
	const float4 bottomCol = FxEvalLayer( t_Bottom, warpedBottomUV, g_Fx.bottomTypeFeedSize, g_Fx.bottomScrollDistort,
										  g_Fx.bottomTonal, g_Fx.bottomCurve, bottomHasTex, bottomYCoCg, bottomNormalSwizzle, bottomNeedsSrgb, timeSec, bottomDistort );

	// 4. Screen-space derivatives computed before conditional discard
	const float2 spriteUV = ( uv01 - 0.5 ) / max( g_Fx.spriteSizeAndFlags.xy, float2( 0.01, 0.01 ) ) + 0.5;
	const float2 spriteDDX = ddx( spriteUV );
	const float2 spriteDDY = ddy( spriteUV );

	if( !hitVolume || volMask <= 1e-4 )
	{
		discard;
	}

	// 3. Companion post-Forward+ scene distortion with foreground depth guard
	const uint bottomType = uint( g_Fx.bottomTypeFeedSize.x + 0.5 );
	const uint topType = uint( g_Fx.topTypeFeedSize.x + 0.5 );
	const float2 bottomScreenDistort = ( bottomType >= 2u ) ? bottomDistort : float2( 0.0, 0.0 );
	const float2 topScreenDistort = ( topType >= 2u ) ? topDistort : float2( 0.0, 0.0 );
	const float2 totalDistort = ( bottomScreenDistort + topScreenDistort ) * ( volMask * opacity );

	const float2 copyUvScale = g_Fx.sceneTexParms.xy;
	const float2 copyUvOffset = float2( g_Fx.projParms.w, g_Fx.volumeFeather.w );
	const float2 sceneMinUV = g_Fx.sceneTexParms.zw;
	const float2 sceneMaxUV = g_Fx.sceneClampParms.xy;
	const float2 viewUV0 = ( fragment.position.xy - g_Fx.viewportParms.xy ) * g_Fx.viewportParms.zw;
	const float2 sceneUV0 = clamp( viewUV0 * copyUvScale + copyUvOffset, sceneMinUV, sceneMaxUV );
	const float2 rawOffsetUV = clamp( totalDistort * 0.04, float2( -0.15, -0.15 ), float2( 0.15, 0.15 ) );
	float2 sampleUV = clamp( sceneUV0 + rawOffsetUV * copyUvScale, sceneMinUV, sceneMaxUV );

	const float2 vpSizePx = float2( pxSize );
	const int2 px1 = clamp( int2( fragment.position.xy + rawOffsetUV * vpSizePx ), pxMin, pxMax );
	const float sceneDepth1 = FxLinearizeDepth( t_SceneDepth.Load( int3( px1, 0 ) ).r, g_Fx.camFwd.w, g_Fx.projParms.x );
	if( sceneDepth1 < tSlice - 2.0 )
	{
		sampleUV = sceneUV0;
	}

	const bool hasRefraction = ( bottomType == 3u ) || ( topType == 3u );
	const float2 dispUV = hasRefraction ? ( ( sampleUV - sceneUV0 ) * 0.18 ) : float2( 0.0, 0.0 );
	const float3 sceneCol = hasRefraction
		? float3(
			t_SceneColor.SampleLevel( s_LinearClamp, clamp( sampleUV + dispUV, sceneMinUV, sceneMaxUV ), 0.0 ).r,
			t_SceneColor.SampleLevel( s_LinearClamp, sampleUV, 0.0 ).g,
			t_SceneColor.SampleLevel( s_LinearClamp, clamp( sampleUV - dispUV, sceneMinUV, sceneMaxUV ), 0.0 ).b )
		: t_SceneColor.SampleLevel( s_LinearClamp, sampleUV, 0.0 ).rgb;

	// Middle animated 2D sprite sheet
	float4 spriteCol = float4( 0.0, 0.0, 0.0, 0.0 );
	const bool insideSprite = ( spriteUV.x >= 0.0 && spriteUV.x <= 1.0 && spriteUV.y >= 0.0 && spriteUV.y <= 1.0 );

	if( hasSpriteTex )
	{
		const float cols = max( g_Fx.spriteGrid.x, 1.0 );
		const float rows = max( g_Fx.spriteGrid.y, 1.0 );
		const float frameCount = clamp( g_Fx.spriteGrid.z, 1.0, cols * rows );
		const float fps = g_Fx.spriteGrid.w;
		const float phase = g_Fx.spriteAnim.x;
		const uint playMode = uint( g_Fx.spriteAnim.y + 0.5 );
		const float scrubVal = g_Fx.spriteAnim.z;
		const bool crossFade = ( g_Fx.spriteAnim.w > 0.5 );

		float continuousFrame = 0.0;
		if( playMode == 3u )
		{
			continuousFrame = clamp( scrubVal + phase, 0.0, 0.99999 ) * frameCount;
		}
		else if( playMode == 2u )
		{
			const float elapsed = max( timeSec - g_Fx.sceneClampParms.w, 0.0 );
			continuousFrame = clamp( elapsed * max( fps, 0.0 ) + phase, 0.0, frameCount - 1.0 );
		}
		else if( playMode == 1u )
		{
			const float period = max( frameCount - 1.0, 1.0 );
			const float rawF = max( timeSec * abs( fps ) + phase, 0.0 );
			const float cycle = fmod( rawF, 2.0 * period );
			continuousFrame = ( cycle <= period ) ? cycle : ( 2.0 * period - cycle );
		}
		else
		{
			continuousFrame = frac( ( timeSec * fps + phase ) / frameCount ) * frameCount;
		}

		const float f0 = clamp( floor( continuousFrame ), 0.0, frameCount - 1.0 );
		float4 s0 = FxDecodeSpriteTexel( FxSampleSpriteFrame( spriteUV, spriteDDX, spriteDDY, f0, cols, rows ), spriteYCoCg, spriteNeedsSrgb );
		if( crossFade && frameCount > 1.0 )
		{
			float f1 = f0 + 1.0;
			if( playMode == 2u || playMode == 1u )
			{
				f1 = min( f1, frameCount - 1.0 );
			}
			else
			{
				f1 = fmod( f1, frameCount );
			}
			const float4 s1 = FxDecodeSpriteTexel( FxSampleSpriteFrame( spriteUV, spriteDDX, spriteDDY, f1, cols, rows ), spriteYCoCg, spriteNeedsSrgb );
			s0 = lerp( s0, s1, frac( continuousFrame ) );
		}

		if( insideSprite )
		{
			spriteCol = float4( s0.rgb * g_Fx.entityColor.rgb, saturate( s0.a ) );
		}
	}

	// Debug overlay modes
	if( debugMode == 1u )
	{
		const float border = ( edgeDist < 0.025 ) ? 1.0 : 0.25;
		result.color = float4( FxScrubFinite3( float3( uv01.x, uv01.y, border ) ), volMask * 0.85 );
		return;
	}
	if( debugMode == 2u )
	{
		result.color = float4( FxScrubFinite3( float3( depthAlpha, edgeAlpha, volMask ) ), volMask );
		return;
	}
	if( debugMode == 3u )
	{
		const float3 dbg = ( uv01.y < 0.5 )
			? ( ( uv01.x < 0.5 ) ? sceneCol : topCol.rgb )
			: ( ( uv01.x < 0.5 ) ? bottomCol.rgb : spriteCol.rgb );
		result.color = float4( FxScrubFinite3( dbg ), volMask );
		return;
	}

	// 5. Compose Bottom <-> Middle Sprite <-> Top HDR sandwich with Froxel Fog & AVBOIT Transmittance (WP-SFX4)
	const bool bottomShowsGrade = ( bottomType == 1u );
	const bool topShowsGrade = ( topType == 1u );

	float avboitT = 1.0;
	if( g_Fx.avboitParms.x > 0.0 )
	{
		const float sAv = saturate( log( 1.0 + max( tSlice, 0.0 ) * g_Fx.avboitParms.x ) * g_Fx.avboitParms.y ) * 64.0;
		const float wAv = ( max( sAv, 1.0 ) - 0.5 ) * ( 1.0 / 64.0 );
		const float sampAv = t_AvboitTransmittance.SampleLevel( s_LinearClamp, float3( saturate( viewUV0 ) * g_Fx.avboitParms.zw, wAv ), 0.0 );
		avboitT = lerp( 1.0, sampAv, saturate( sAv ) );
	}

	float fogTrans = 1.0;
	float3 spriteRgbEff = spriteCol.rgb;
	float3 bottomRgbEff = bottomCol.rgb;
	float3 topRgbEff = topCol.rgb;
#if defined( USE_FROXEL_FOG ) && USE_FROXEL_FOG
	const float4 fogSample = FroxelFogSamplePixel( fragment.position.xy, tSlice );
	fogTrans = fogSample.a;
	if( blendMode == 4u )
	{
		// FX_BLEND_ALPHA lays over sceneCol: apply full fog transmittance + in-scatter to volume colors
		spriteRgbEff = FroxelFogTranslucent( float4( spriteCol.rgb, 1.0 ), fogSample, 1.0 ).rgb;
		bottomRgbEff = FroxelFogTranslucent( float4( bottomCol.rgb, 1.0 ), fogSample, 1.0 ).rgb;
		topRgbEff = FroxelFogTranslucent( float4( topCol.rgb, 1.0 ), fogSample, 1.0 ).rgb;
	}
#endif

	float3 outRgb = sceneCol;
	if( bottomShowsGrade && topShowsGrade && !hasSpriteTex )
	{
		outRgb = FxBlend( FxBlend( sceneCol, bottomRgbEff, blendMode, opacity ), topRgbEff, blendMode, opacity );
	}
	else if( bottomShowsGrade && !hasSpriteTex )
	{
		outRgb = FxBlend( sceneCol, bottomRgbEff, blendMode, opacity );
	}
	else if( topShowsGrade && !hasSpriteTex )
	{
		outRgb = FxBlend( sceneCol, topRgbEff, blendMode, opacity );
	}
	else if( hasSpriteTex )
	{
		if( !bottomShowsGrade && !topShowsGrade )
		{
			outRgb = FxBlend( sceneCol, spriteRgbEff, blendMode, spriteCol.a * opacity );
		}
		else
		{
			float3 stageRgb = sceneCol;
			if( bottomShowsGrade )
			{
				stageRgb = FxBlend( stageRgb, bottomRgbEff, blendMode, opacity );
			}
			// WP-SFX4: honor authored blendMode inside sandwich instead of hard-coded lerp
			stageRgb = FxBlend( stageRgb, spriteRgbEff, blendMode, spriteCol.a * opacity );
			if( topShowsGrade )
			{
				stageRgb = FxBlend( stageRgb, topRgbEff, blendMode, opacity );
			}
			outRgb = stageRgb;
		}
	}

	if( blendMode == 4u )
	{
		outRgb = lerp( sceneCol, outRgb, avboitT );
	}
	else
	{
		outRgb = sceneCol + ( outRgb - sceneCol ) * ( fogTrans * avboitT );
	}

	const float3 safeOutRgb = FxScrubFinite3( outRgb );
	result.color = float4( safeOutRgb, volMask );

#if defined( USE_GLOW ) && USE_GLOW
	// WP-SFX4 (SFX-D10): MRT1 IndependentBlend (One / InvSrcAlpha, Red|Green)
	const float3 emittedRgb = max( safeOutRgb - FxScrubFinite3( sceneCol ), float3( 0.0, 0.0, 0.0 ) );
	const float glowPeak = ( g_Fx.glowParms.x >= -0.5 ) ? min( max( emittedRgb.r, max( emittedRgb.g, emittedRgb.b ) ), 1024.0 ) : 0.0;
	const float glowSlotScale = ( g_Fx.glowParms.x >= -0.5 ) ? exp2( g_Fx.glowParms.x ) : 1.0;
	const float occludeAlpha = ( blendMode == 4u && hasSpriteTex ) ? saturate( spriteCol.a * opacity * avboitT ) : 0.0;
	result.glow = float4( glowPeak * volMask, glowPeak * volMask * glowSlotScale, 0.0, occludeAlpha * volMask );
#endif
}
