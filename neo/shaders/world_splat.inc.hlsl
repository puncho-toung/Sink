/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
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

===========================================================================
*/

// WP-RR11 (RR-D8): Decoupled world-atlas persistent splats & per-type kSplatPalette[8]
// meniscus PBR shading + analytical GatherRed gradient unpacking + parallax interior flecks.
//
// Caller macros before #include "world_splat.inc.hlsl":
//   WORLD_SPLAT_SRV_SET      : descriptor set index holding t39, t40, t41 (2=forward/ambient, 3=gbuffer/ssr_gbuffer/gbuffer_dual, 4=ssr_census)
//   WORLD_SPLAT_OWN_SAMPLERS : 1 if worldSplatLayout also provides s7 (clamp) & s8 (wrap) in WORLD_SPLAT_SRV_SET; 0 if reusing existing s1/s0.

#ifndef __WORLD_SPLAT_INC_HLSL__
#define __WORLD_SPLAT_INC_HLSL__

#ifndef WORLD_SPLAT_SRV_SET
#define WORLD_SPLAT_SRV_SET 2
#endif

#ifndef WORLD_SPLAT_OWN_SAMPLERS
#define WORLD_SPLAT_OWN_SAMPLERS 0
#endif

// Must match RenderWorld_splats.h byte-for-byte (32 B).
struct splatTileEntry_t
{
	int   uTile;
	int   vTile;
	uint  packedMeta;
	float n0;
	float dz_du;
	float dz_dv;
	uint  areaHint;
	uint  pad;
};

#if WORLD_SPLAT_SRV_SET == 4
Texture2DArray<float>              t_SplatAtlas      : register( t39 VK_DESCRIPTOR_SET( 4 ) );
StructuredBuffer<splatTileEntry_t> t_SplatTileTable  : register( t40 VK_DESCRIPTOR_SET( 4 ) );
Texture2D<float4>                  t_SplatDetailMask : register( t41 VK_DESCRIPTOR_SET( 4 ) );
#if WORLD_SPLAT_OWN_SAMPLERS
SamplerState s_SplatClamp : register( s7 VK_DESCRIPTOR_SET( 4 ) );
SamplerState s_SplatWrap  : register( s8 VK_DESCRIPTOR_SET( 4 ) );
#endif
#elif WORLD_SPLAT_SRV_SET == 3
Texture2DArray<float>              t_SplatAtlas      : register( t39 VK_DESCRIPTOR_SET( 3 ) );
StructuredBuffer<splatTileEntry_t> t_SplatTileTable  : register( t40 VK_DESCRIPTOR_SET( 3 ) );
Texture2D<float4>                  t_SplatDetailMask : register( t41 VK_DESCRIPTOR_SET( 3 ) );
#if WORLD_SPLAT_OWN_SAMPLERS
SamplerState s_SplatClamp : register( s7 VK_DESCRIPTOR_SET( 3 ) );
SamplerState s_SplatWrap  : register( s8 VK_DESCRIPTOR_SET( 3 ) );
#endif
#else
Texture2DArray<float>              t_SplatAtlas      : register( t39 VK_DESCRIPTOR_SET( 2 ) );
StructuredBuffer<splatTileEntry_t> t_SplatTileTable  : register( t40 VK_DESCRIPTOR_SET( 2 ) );
Texture2D<float4>                  t_SplatDetailMask : register( t41 VK_DESCRIPTOR_SET( 2 ) );
#if WORLD_SPLAT_OWN_SAMPLERS
SamplerState s_SplatClamp : register( s7 VK_DESCRIPTOR_SET( 2 ) );
SamplerState s_SplatWrap  : register( s8 VK_DESCRIPTOR_SET( 2 ) );
#endif
#endif

// Per-type PBR palette (RR-D8 / A-P2-20): prevents matte scorch halos and preserves underlying relief.
// Emitted via immediate-literal switch instead of static const float4[8] arrays so SPIR-V emits zero
// Function-scoped OpVariable / OpStore stack arrays before the splat-bit check in _ext shaders.
struct SplatPaletteEntry
{
	float3 albedo;
	float  roughness;
	float3 emissive;
	float  meniscusScale;
	float  baseNormalKeep;
	float  parallaxFleckStrength;
};

SplatPaletteEntry GetSplatPalette( uint idx )
{
	SplatPaletteEntry e;
	switch( idx & 7u )
	{
		case 1u: // arterial blood - deep crimson glossy liquid, raised meniscus rim, subtle interior flecks
			e.albedo                = float3( 0.14,  0.008, 0.006 );
			e.roughness             = 0.06;
			e.emissive              = float3( 0.0,   0.0,   0.0 );
			e.meniscusScale         = 3.6;
			e.baseNormalKeep        = 0.25;
			e.parallaxFleckStrength = 0.35;
			break;
		case 2u: // glowing acid / ichor - vivid acid green glossy liquid, subtle emissive glow & meniscus
			e.albedo                = float3( 0.06,  0.28,  0.025 );
			e.roughness             = 0.10;
			e.emissive              = float3( 0.012, 0.11,  0.010 );
			e.meniscusScale         = 3.2;
			e.baseNormalKeep        = 0.30;
			e.parallaxFleckStrength = 0.45;
			break;
		case 3u: // matte soot / scorch - ZERO meniscus rim, 100% preserved underlying brick/metal normals, 0 flecks
			e.albedo                = float3( 0.018, 0.017, 0.016 );
			e.roughness             = 0.86;
			e.emissive              = float3( 0.0,   0.0,   0.0 );
			e.meniscusScale         = 0.0;
			e.baseNormalKeep        = 1.00;
			e.parallaxFleckStrength = 0.00;
			break;
		case 4u: // corruption / ooze - dark violet-magenta semi-glossy, subtle emissive
			e.albedo                = float3( 0.08,  0.015, 0.11 );
			e.roughness             = 0.22;
			e.emissive              = float3( 0.040, 0.006, 0.055 );
			e.meniscusScale         = 2.2;
			e.baseNormalKeep        = 0.45;
			e.parallaxFleckStrength = 0.30;
			break;
		case 5u: // oil / dark water - mirror-glossy dark liquid, raised meniscus
			e.albedo                = float3( 0.015, 0.018, 0.022 );
			e.roughness             = 0.04;
			e.emissive              = float3( 0.0,   0.0,   0.0 );
			e.meniscusScale         = 3.4;
			e.baseNormalKeep        = 0.25;
			e.parallaxFleckStrength = 0.15;
			break;
		case 6u: // frost / rime - pale icy semi-rough crust
			e.albedo                = float3( 0.58,  0.72,  0.84 );
			e.roughness             = 0.32;
			e.emissive              = float3( 0.0,   0.0,   0.0 );
			e.meniscusScale         = 0.8;
			e.baseNormalKeep        = 0.72;
			e.parallaxFleckStrength = 0.25;
			break;
		case 7u: // custom mud / rust palette entry
			e.albedo                = float3( 0.16,  0.09,  0.04 );
			e.roughness             = 0.68;
			e.emissive              = float3( 0.0,   0.0,   0.0 );
			e.meniscusScale         = 0.5;
			e.baseNormalKeep        = 0.78;
			e.parallaxFleckStrength = 0.00;
			break;
		default: // 0: clean (unused)
			e.albedo                = float3( 0.0,   0.0,   0.0 );
			e.roughness             = 1.00;
			e.emissive              = float3( 0.0,   0.0,   0.0 );
			e.meniscusScale         = 0.0;
			e.baseNormalKeep        = 1.00;
			e.parallaxFleckStrength = 0.00;
			break;
	}
	return e;
}

static const float WSPLAT_TILE_WORLD_SIZE = 128.0;
static const float WSPLAT_PLANE_TOLERANCE = 8.0;
static const uint  WSPLAT_MAX_PROBE       = 16u;

struct WorldSplatSample
{
	float  thickness;
	float  roughness;
	float3 albedo;
	float3 emissive;
	float3 normalWS;
	uint   splatType;
};

uint WorldSplatDominantAxis6( float3 n )
{
	float3 an = abs( n );
	if( an.z >= an.x && an.z >= an.y )
	{
		return ( n.z >= 0.0 ) ? 0u : 1u;
	}
	if( an.x >= an.y )
	{
		return ( n.x >= 0.0 ) ? 2u : 3u;
	}
	return ( n.y >= 0.0 ) ? 4u : 5u;
}

uint WorldSplatHashKey( int uTile, int vTile, uint axis6 )
{
	uint h = ( asuint( uTile ) * 73856093u ) ^ ( asuint( vTile ) * 19349663u ) ^ ( ( axis6 + 1u ) * 83492791u );
	h ^= ( h >> 16u );
	h *= 0x85ebca6bu;
	h ^= ( h >> 13u );
	return h;
}

// Evaluates sparse world-space splat coverage, normal perturbation, and PBR palette at a surface point
// using caller-hoisted world-position derivatives (safe after clip() and inside divergent branches).
// relPosWS is camera-relative (fragment.texcoord7.xyz / gbuffer texcoord1.xyz); header[0] adds view renderOrigin.
// Returns true if splat thickness > 0.005.
bool WorldSplatEvaluateWithGrad(
	float3 relPosWS,
	float3 relPosDx,
	float3 relPosDy,
	float3 geomNormalWS,
	float3 shadedNormalWS,
	float3 viewDirWS,
	bool   computeLightingDetails,
	SamplerState clampSamp,
	SamplerState wrapSamp,
	out WorldSplatSample outSplat )
{
	outSplat.thickness = 0.0;
	outSplat.roughness = 1.0;
	outSplat.albedo    = float3( 0.0, 0.0, 0.0 );
	outSplat.emissive  = float3( 0.0, 0.0, 0.0 );
	outSplat.normalWS  = shadedNormalWS;
	outSplat.splatType = 0u;

	const splatTileEntry_t hdr = t_SplatTileTable[0];
	const uint tableMask = asuint( hdr.uTile );
	if( tableMask == 0u || hdr.vTile <= 0 )
	{
		return false;
	}

	// Reconstruct absolute world position using per-view renderOrigin anchored in header[0]
	const float3 absPos = relPosWS + float3( hdr.n0, hdr.dz_du, hdr.dz_dv );

	const uint axis6 = WorldSplatDominantAxis6( geomNormalWS );
	float uCoord, vCoord, nCoord;
	float3 T_axis, B_axis;
	if( axis6 <= 1u )
	{
		uCoord = absPos.x;
		vCoord = absPos.y;
		nCoord = absPos.z;
		T_axis = float3( 1.0, 0.0, 0.0 );
		B_axis = float3( 0.0, 1.0, 0.0 );
	}
	else if( axis6 <= 3u )
	{
		uCoord = absPos.y;
		vCoord = absPos.z;
		nCoord = absPos.x;
		T_axis = float3( 0.0, 1.0, 0.0 );
		B_axis = float3( 0.0, 0.0, 1.0 );
	}
	else
	{
		uCoord = absPos.x;
		vCoord = absPos.z;
		nCoord = absPos.y;
		T_axis = float3( 1.0, 0.0, 0.0 );
		B_axis = float3( 0.0, 0.0, 1.0 );
	}

	const float uScaled = uCoord * ( 1.0 / WSPLAT_TILE_WORLD_SIZE );
	const float vScaled = vCoord * ( 1.0 / WSPLAT_TILE_WORLD_SIZE );
	const int uTile = int( floor( uScaled ) );
	const int vTile = int( floor( vScaled ) );
	const float uLocal = uCoord - float( uTile ) * WSPLAT_TILE_WORLD_SIZE;
	const float vLocal = vCoord - float( vTile ) * WSPLAT_TILE_WORLD_SIZE;

	// Probe open-addressing hash table keyed ONLY by (uTile, vTile, axis6), selecting the entry whose
	// fitted local plane matches |nCoord - (n0 + dz_du * uLocal + dz_dv * vLocal)| <= 8.0u.
	const uint startBucket = WorldSplatHashKey( uTile, vTile, axis6 ) & tableMask;
	bool found = false;
	uint foundMeta = 0u;
	float bestErr = WSPLAT_PLANE_TOLERANCE + 1.0;

	[loop]
	for( uint step = 0u; step < WSPLAT_MAX_PROBE; ++step )
	{
		const uint bucket = ( startBucket + step ) & tableMask;
		const splatTileEntry_t e = t_SplatTileTable[1u + bucket];
		if( ( e.packedMeta & ( 1u << 16u ) ) == 0u )
		{
			break;
		}
		if( e.uTile == uTile && e.vTile == vTile && ( e.packedMeta & 7u ) == axis6 )
		{
			const float planeN = e.n0 + e.dz_du * uLocal + e.dz_dv * vLocal;
			const float err = abs( nCoord - planeN );
			if( err <= WSPLAT_PLANE_TOLERANCE && err < bestErr )
			{
				bestErr = err;
				foundMeta = e.packedMeta;
				found = true;
			}
		}
	}

	if( !found )
	{
		return false;
	}

	const float page = float( ( foundMeta >> 3u ) & 31u );
	const float slotX = float( ( foundMeta >> 8u ) & 15u );
	const float slotY = float( ( foundMeta >> 12u ) & 15u );

	// Compute exact texel-quad center UV for GatherRed (never hardware-linear-filter bit-packed texels!)
	const float2 slotOriginPx = float2( slotX * 66.0, slotY * 66.0 );
	const float2 pagePx = slotOriginPx + 1.0 + float2( uLocal, vLocal ) * ( 64.0 / WSPLAT_TILE_WORLD_SIZE );
	const float2 baseIdx = floor( pagePx - 0.5 );
	const float2 f = saturate( ( pagePx - 0.5 ) - baseIdx );
	const float2 gatherUV = ( baseIdx + 1.0 ) * ( 1.0 / 1024.0 );

	// GatherRed order: w=(0,0), z=(1,0), x=(0,1), y=(1,1)
	const float4 g = t_SplatAtlas.GatherRed( clampSamp, float3( gatherUV, page ) );
	if( dot( g, float4( 1.0, 1.0, 1.0, 1.0 ) ) <= 0.0 )
	{
		return false;
	}

	// Unpack all 4 bit-packed corners [3-bit type | 5-bit alpha] in SIMD
	const uint4 rawBytes = uint4( round( g * 255.0 ) );
	const uint4 cornerTypes = rawBytes >> 5u;
	float4 cornerAlphas = float4( rawBytes & 31u ) * ( 1.0 / 31.0 );
	cornerAlphas *= float4( cornerTypes.x != 0u ? 1.0 : 0.0,
							cornerTypes.y != 0u ? 1.0 : 0.0,
							cornerTypes.z != 0u ? 1.0 : 0.0,
							cornerTypes.w != 0u ? 1.0 : 0.0 );

	const float a00 = cornerAlphas.w;
	const float a10 = cornerAlphas.z;
	const float a01 = cornerAlphas.x;
	const float a11 = cornerAlphas.y;
	const float atlasAlpha = lerp( lerp( a00, a10, f.x ), lerp( a01, a11, f.x ), f.y );
	if( atlasAlpha < 0.01 )
	{
		return false;
	}

	// Select dominant non-zero splat type from weighted corners (zero type-bit corruption across borders!)
	const float w00 = ( 1.0 - f.x ) * ( 1.0 - f.y ) * a00;
	const float w10 = f.x * ( 1.0 - f.y ) * a10;
	const float w01 = ( 1.0 - f.x ) * f.y * a01;
	const float w11 = f.x * f.y * a11;

	uint domType = 0u;
	float bestW = 0.0;
	if( cornerTypes.w != 0u && w00 > bestW ) { bestW = w00; domType = cornerTypes.w; }
	if( cornerTypes.z != 0u && w10 > bestW ) { bestW = w10; domType = cornerTypes.z; }
	if( cornerTypes.x != 0u && w01 > bestW ) { bestW = w01; domType = cornerTypes.x; }
	if( cornerTypes.y != 0u && w11 > bestW ) { bestW = w11; domType = cornerTypes.y; }
	if( domType == 0u )
	{
		return false;
	}

	// High-frequency tiled organic breakup detail mask (world-space UVs, 1 repeat per 48u).
	// Project hoisted world-position derivatives onto the tile tangent plane and use SampleGrad
	// so divergent axis6 / early-out branches never corrupt hardware implicit derivatives.
	const float2 detailUV = float2( uCoord, vCoord ) * ( 1.0 / 48.0 );
	const float2 detailDx = float2( dot( relPosDx, T_axis ), dot( relPosDx, B_axis ) ) * ( 1.0 / 48.0 );
	const float2 detailDy = float2( dot( relPosDy, T_axis ), dot( relPosDy, B_axis ) ) * ( 1.0 / 48.0 );
	const float4 detailMask = t_SplatDetailMask.SampleGrad( wrapSamp, detailUV, detailDx, detailDy );

	const float combined  = ( atlasAlpha + detailMask.a ) * 0.5;
	const float thickness = smoothstep( 0.34, 0.63, combined );
	if( thickness <= 0.005 )
	{
		return false;
	}

	const float rimMask = ( 1.0 - smoothstep( 0.30, 0.60, combined ) ) * thickness;
	const SplatPaletteEntry pal = GetSplatPalette( domType );

	// Free analytical meniscus gradients directly from the 4 GatherRed corners (zero 2x2 quad block artifacts!)
	const float gradU = lerp( a10 - a00, a11 - a01, f.y );
	const float gradV = lerp( a01 - a00, a11 - a10, f.x );

	// Blend normal: matte scorch keeps 100% of underlying relief and adds ZERO meniscus rim!
	const float keepUnderlying = lerp( 1.0, pal.baseNormalKeep, thickness );
	float3 splatN = normalize( lerp( geomNormalWS, shadedNormalWS, keepUnderlying ) );
	if( pal.meniscusScale > 0.0 )
	{
		const float2 microRipple = ( detailMask.rg - 0.5 ) * ( 0.08 * thickness );
		const float2 slope = float2( gradU, gradV ) * ( pal.meniscusScale * rimMask ) + microRipple;
		splatN = normalize( splatN - slope.x * T_axis - slope.y * B_axis );
	}

	float3 splatAlbedo = pal.albedo;
	float3 splatEmissive = pal.emissive * thickness;

	// Optional 2-layer camera-facing parallax interior flecks/bubbles (P2-S1) for glossy liquids in lighting passes
	if( computeLightingDetails && pal.parallaxFleckStrength > 0.0 && thickness > 0.6 )
	{
		const float interiorMask = saturate( ( thickness - 0.6 ) * 2.5 ) * pal.parallaxFleckStrength;
		const float nDotV = max( abs( dot( viewDirWS, geomNormalWS ) ), 0.35 );
		const float2 viewProj = float2( dot( viewDirWS, T_axis ), dot( viewDirWS, B_axis ) ) / nDotV;
		const float fleck1 = t_SplatDetailMask.SampleGrad( wrapSamp, detailUV * 1.75 - viewProj * 0.018, detailDx * 1.75, detailDy * 1.75 ).b;
		const float fleck2 = t_SplatDetailMask.SampleGrad( wrapSamp, detailUV * 3.10 - viewProj * 0.038 + float2( 0.37, 0.61 ), detailDx * 3.10, detailDy * 3.10 ).b;
		const float flecks = saturate( fleck1 * 0.6 + fleck2 * 0.4 );
		// Deepen translucent liquid interior while highlighting suspended flecks/bubbles
		splatAlbedo *= lerp( 1.0, 0.68 + 0.55 * flecks, interiorMask );
		splatEmissive *= lerp( 1.0, 0.85 + 0.65 * flecks, interiorMask );
	}

	outSplat.thickness = thickness;
	outSplat.roughness = pal.roughness;
	outSplat.albedo    = splatAlbedo;
	outSplat.emissive  = splatEmissive;
	outSplat.normalWS  = splatN;
	outSplat.splatType = domType;
	return true;
}

// Convenience wrapper that hoists ddx/ddy of relPosWS before any divergent early-out or axis6 branch.
bool WorldSplatEvaluate(
	float3 relPosWS,
	float3 geomNormalWS,
	float3 shadedNormalWS,
	float3 viewDirWS,
	bool   computeLightingDetails,
	SamplerState clampSamp,
	SamplerState wrapSamp,
	out WorldSplatSample outSplat )
{
	const float3 relPosDx = ddx( relPosWS );
	const float3 relPosDy = ddy( relPosWS );
	return WorldSplatEvaluateWithGrad( relPosWS, relPosDx, relPosDy, geomNormalWS, shadedNormalWS, viewDirWS, computeLightingDetails, clampSamp, wrapSamp, outSplat );
}

#endif // __WORLD_SPLAT_INC_HLSL__
