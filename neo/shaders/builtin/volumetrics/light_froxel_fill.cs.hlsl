// light_froxel_fill.cs.hlsl - Track L (WP-L1 + WP-L2): Light Froxel Media Shadow Atlas Fill
// Marches front-to-back along each allocated 2D tile ray through active Track M volumes,
// blanket, swirl/stir fields, V4 media, and global uniform fog into a 512x512x32 R16F ping-pong atlas.

#include "vulkan.hlsli"

#ifndef MEDIA_LAYERS_LOOK
#define MEDIA_LAYERS_LOOK		1
#endif
#ifndef MEDIA_LAYERS_FIELD
#define MEDIA_LAYERS_FIELD		1
#endif
#ifndef ML_MAX_STEPS
#define ML_MAX_STEPS			4
#endif
#ifndef FROXEL_MEDIA_PLACEMENT
#define FROXEL_MEDIA_PLACEMENT	1
#endif

#include "lightfroxel.inc.hlsl"
#include "builtin/media/media_volume.inc.hlsl"
#include "builtin/media/stir_field.inc.hlsl"
#include "builtin/volumetrics/froxel_media.inc.hlsl"

struct lightFroxelFillCB_t
{
	float4 parms0;		// x = numMediaVolumes, y = blanketIndexPlus1, z = numV4Media, w = numSwirlEddies
	float4 parms1;		// x = numStirTiles, y = globalSigmaT (raw 1/unit), z = 1/1024 (V4 store scale inv), w = maxFootprint
	float4 parms2;		// xy = blanket noiseOffset, z = tolScale, w = detailFlag
	float4 parms3;		// x = topHeld, y = cutHeightFlag, z = stirClearScale, w = stirSpeedClearScale
	float4 parms4;		// x = numWorkGroups, yzw = 0
};

// *INDENT-OFF*
cbuffer c_Fill : register( b0 )
{
	lightFroxelFillCB_t c_Fill;
};

StructuredBuffer<float4>			t_Rows			: register( t0 );
StructuredBuffer<float4>			t_FillExtra		: register( t1 );
StructuredBuffer<uint4>				t_TileWork		: register( t2 );	// x = rowIdx, y = (localTileX<<16)|localTileY, z = (atlasOriginX<<16)|atlasOriginY, w = hemi (0 or 1)
Texture3D<float>					t_AtlasPrev		: register( t3 );
StructuredBuffer<mediaGpuVolume_t>	t_Volumes		: register( t4 );
StructuredBuffer<mediaLayerStored_t> t_Layers		: register( t5 );
StructuredBuffer<mediaGpuElement_t>	t_Elements		: register( t6 );
StructuredBuffer<float4>			t_LayerLook		: register( t7 );
StructuredBuffer<swirlEddy_t>		t_SwirlEddies	: register( t8 );
Texture2DArray<float2>				t_StirTiles		: register( t9 );
StructuredBuffer<mediaStirTileGpu_t> t_StirTileMeta	: register( t10 );
StructuredBuffer<fogMedium_t>		t_V4Media		: register( t11 );

VK_IMAGE_FORMAT( "r16f" ) RWTexture3D<float> u_AtlasCur : register( u0 );
// *INDENT-ON*

bool LF_SegmentMissesSphere( float4 sphere, float3 pA, float3 pB )
{
	const float3 d = pB - pA;
	const float dd = dot( d, d );
	const float3 toC = sphere.xyz - pA;
	const float t = ( dd > 1e-8 ) ? clamp( dot( toC, d ) / dd, 0.0, 1.0 ) : 0.0;
	const float3 closest = pA + t * d - sphere.xyz;
	return dot( closest, closest ) > sphere.w * sphere.w;
}

bool LF_SegmentMissesFogSphere( float4 sphere, float3 pA, float3 pB )
{
	if( sphere.w <= 0.0 )
	{
		return false;
	}
	const float3 d = pB - pA;
	const float dd = dot( d, d );
	const float3 toC = sphere.xyz - pA;
	const float t = ( dd > 1e-8 ) ? clamp( dot( toC, d ) / dd, 0.0, 1.0 ) : 0.0;
	const float3 closest = pA + t * d - sphere.xyz;
	return dot( closest, closest ) * sphere.w > 1.0;
}

bool LF_LayerMissesHeight( mediaLayerCore_t L, float z0, float z1, float footprintV )
{
	const float w = sqrt( L.span.w * L.span.w + footprintV * footprintV );
	const float reach = 0.5 * max( L.edge.x, L.edge.y ) * ( 1.0 + 2.0 * abs( L.edge2.x ) ) + 0.5 * w + 1e-3 + ( ( int( L.shape.x ) == MEDIA_SHAPE_BOX ) ? 5.54 * L.look0.w : 0.0 );
	const float ez = L.shape.w;
	float lo = ez * ( 2.0 * L.span.x - 1.0 );
	float hi = ez * ( 2.0 * L.span.y - 1.0 );
	if( int( L.shape.x ) != MEDIA_SHAPE_BOX )
	{
		lo = min( lo, 0.0 );
		hi = max( hi, 0.0 );
	}
	return max( z0, z1 ) < lo - reach || min( z0, z1 ) > hi + reach;
}

float LF_EvalExtinctionSegment(
	float3 pA,
	float3 pB,
	float footprintH,
	uint numMediaVolumes,
	uint blanketIndexPlus1,
	uint numV4Media,
	uint numSwirlEddies,
	uint numStirTiles,
	float jitterPhase )
{
	const float3 segVec = pB - pA;
	const float segLen = length( segVec );
	if( segLen <= 1e-5 )
	{
		return 0.0;
	}

	float totalTau = max( c_Fill.parms1.y, 0.0 ) * segLen;

	// V4 media (2 midpoint sub-samples along segment for thin height layers & drifting dust)
	if( numV4Media > 0u )
	{
		const float storeInv = c_Fill.parms1.z;
		const float halfLen = 0.5 * segLen;
		const float t0 = clamp( 0.25 + jitterPhase * 0.2, 0.01, 0.99 );
		const float t1 = clamp( 0.75 + jitterPhase * 0.2, 0.01, 0.99 );
		const float3 pMid0 = lerp( pA, pB, t0 );
		const float3 pMid1 = lerp( pA, pB, t1 );
		[loop]
		for( uint i = 0u; i < numV4Media; i++ )
		{
			if( LF_SegmentMissesFogSphere( t_V4Media[ i ].sphere, pA, pB ) )
			{
				continue;
			}
			const fogMedium_t m = t_V4Media[ i ];
			const float sA = m.sigma.a * storeInv;
			if( sA <= 0.0 )
			{
				continue;
			}
			const float d0 = FroxelMediumDensity( m, pMid0, footprintH );
			const float d1 = FroxelMediumDensity( m, pMid1, footprintH );
			totalTau += sA * halfLen * ( d0 + d1 );
		}
	}

	// Track M placed volumes + blanket
	if( numMediaVolumes > 0u )
	{
		float4 eddyFlow = float4( 0.0, 0.0, 0.0, 0.0 );
		float2 stirDisp = float2( 0.0, 0.0 );
		float stirDiv = 0.0;
		float stirCurl = 0.0;
		if( numSwirlEddies > 0u || numStirTiles > 0u )
		{
			const float3 eddyPos = 0.5 * ( pA + pB );
			[loop]
			for( uint eIdx = 0u; eIdx < numSwirlEddies; eIdx++ )
			{
				eddyFlow += SteerableEvalEddy( eddyPos, t_SwirlEddies[ eIdx ] );
			}
			if( numStirTiles > 0u )
			{
				SampleStirTileField( t_StirTiles, t_StirTileMeta, numStirTiles, eddyPos.xy, stirDisp, stirDiv, stirCurl );
			}
		}
		const float stirThickness = ( numStirTiles > 0u && ( dot( stirDisp, stirDisp ) > 1e-8 || abs( stirDiv ) > 1e-5 ) )
			? clamp( 1.0 - c_Fill.parms3.z * stirDiv - c_Fill.parms3.w * length( stirDisp ), 0.05, 1.75 )
			: 1.0;
		const bool stirActive = ( numSwirlEddies > 0u ) || ( numStirTiles > 0u && ( abs( stirThickness - 1.0 ) >= 1e-4 || dot( stirDisp, stirDisp ) >= 1e-6 ) );

		const float3 rayUnit = segVec / segLen;
		const float3 anyPerp = ( abs( rayUnit.z ) < 0.9 ) ? float3( 0.0, 0.0, 1.0 ) : float3( 1.0, 0.0, 0.0 );
		const float3 orthoA = normalize( cross( anyPerp, rayUnit ) );
		const float3 orthoB = cross( rayUnit, orthoA );

		const float volSpherePad = 0.5 * min( footprintH, c_Fill.parms1.w );
		[loop]
		for( uint v = 0u; v < numMediaVolumes; v++ )
		{
			const mediaGpuVolume_t vol = t_Volumes[ v ];
			const bool isBlanket = ( v + 1u ) == blanketIndexPlus1;
			if( !isBlanket && LF_SegmentMissesSphere( float4( vol.sphere.xyz, vol.sphere.w + volSpherePad ), pA, pB ) )
			{
				continue;
			}

			g_MediaSteerOverride = float4( 0.0, 0.0, 0.0, 0.0 );
			g_MediaNoiseShift = float2( 0.0, 0.0 );
			if( stirActive )
			{
				const float2 localV = float2( dot( vol.frame[0].xyz, eddyFlow.xyz ), dot( vol.frame[1].xyz, eddyFlow.xyz ) );
				const float2 localStir = float2( dot( vol.frame[0].xyz, float3( stirDisp, 0.0 ) ), dot( vol.frame[1].xyz, float3( stirDisp, 0.0 ) ) );
				g_MediaNoiseShift = -localStir;
				const float2 combined = localV + 0.25 * localStir;
				const float speed = length( combined );
				if( speed > 1e-4 )
				{
					const float2 dir = combined / speed;
					g_MediaSteerOverride = float4( dir, clamp( 1.0 + speed, 1.0, 4.0 ), eddyFlow.w + 0.5 * stirCurl );
				}
			}
			g_MediaNoiseOffset = isBlanket ? c_Fill.parms2.xy : float2( 0.0, 0.0 );

			const float3 a = MediaVolumeFrame( vol, pA );
			const float3 b = MediaVolumeFrame( vol, pB );

			// Carve out any higher-priority winning placements overlapping this volume/blanket
			float2 pieces[4];
			uint numPieces = 1u;
			pieces[0] = float2( 0.0, 1.0 );
			uint2 winners = vol.winners;
			[loop]
			while( any( winners != 0 ) && numPieces > 0u )
			{
				const uint ww = ( winners.x != 0u ) ? 0u : 1u;
				const uint wb = firstbitlow( winners[ ww ] );
				winners[ ww ] &= ~( 1u << wb );
				const uint winIdx = ww * 32u + wb;
				if( winIdx >= numMediaVolumes )
				{
					continue;
				}
				const mediaGpuVolume_t u = t_Volumes[ winIdx ];
				const uint wl = uint( u.info.x );
				const float2 ext = t_Layers[ wl ].shape.yz;
				const float cutTop = ( c_Fill.parms3.y > 0.0 && !isBlanket ) ? u.cut.x : 1e30;
				const float3 cut = MediaLayerClipBox( MediaVolumeFrame( u, pA ), MediaVolumeFrame( u, pB ), float3( -ext, -1e30 ), float3( ext, cutTop ) );
				if( cut.z <= 0.0 )
				{
					continue;
				}
				float2 kept[4];
				uint numKept = 0u;
				[unroll]
				for( uint k = 0u; k < 4u; k++ )
				{
					if( k < numPieces )
					{
						const float2 left = float2( pieces[k].x, min( pieces[k].y, cut.x ) );
						const float2 right = float2( max( pieces[k].x, cut.y ), pieces[k].y );
						if( left.y > left.x )
						{
							if( numKept < 4u )
							{
								kept[ numKept++ ] = left;
							}
							else
							{
								kept[3].y = max( kept[3].y, left.y );
							}
						}
						if( right.y > right.x )
						{
							if( numKept < 4u )
							{
								kept[ numKept++ ] = right;
							}
							else
							{
								kept[3].y = max( kept[3].y, right.y );
							}
						}
					}
				}
				numPieces = numKept;
				[unroll]
				for( uint k2 = 0u; k2 < 4u; k2++ )
				{
					pieces[k2] = kept[k2];
				}
			}
			if( numPieces == 0u )
			{
				continue;
			}

			const float3 zAxis = vol.frame[2].xyz;
			const float footprintV = min( ( abs( dot( orthoA, zAxis ) ) + abs( dot( orthoB, zAxis ) ) ) * footprintH * 0.5, c_Fill.parms1.w );
			const uint first = uint( vol.info.x );
			const uint last = first + uint( vol.info.y );
			for( uint l = first; l < last; l++ )
			{
				const mediaLayerCore_t L = MediaLayerFromStored( t_Layers[ l ], t_LayerLook[ 2u * l ], t_LayerLook[ 2u * l + 1u ] );
				const uint element = uint( L.info.x );
				const float sigmaT = t_Elements[ element ].sigma.a;
				if( L.span.z <= 0.0 || sigmaT <= 0.0 || LF_LayerMissesHeight( L, a.z, b.z, footprintV ) )
				{
					continue;
				}
				float tauLayer = 0.0;
				[loop]
				for( uint k = 0u; k < numPieces; k++ )
				{
					const float3 pa = lerp( a, b, pieces[k].x );
					const float3 pb = lerp( a, b, pieces[k].y );
					float3 stepInfo;
					tauLayer += MediaLayerOpticalDepth( L, pa, pb, ML_MAX_STEPS, footprintH, footprintV, stirThickness, stepInfo );
				}
				totalTau += sigmaT * tauLayer;
			}
		}
	}

	return max( totalTau, 0.0 );
}

[numthreads( 8, 8, 1 )]
void main( uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID )
{
	if( groupId.x >= uint( c_Fill.parms4.x + 0.5 ) )
	{
		return;
	}

	const uint4 work = t_TileWork[ groupId.x ];
	const uint rowIdx = work.x;
	const uint2 localOrigin = uint2( work.y >> 16u, work.y & 0xFFFFu );
	const uint2 atlasOrigin = uint2( work.z >> 16u, work.z & 0xFFFFu );
	const uint hemi = work.w;

	const uint baseIdx = rowIdx * LF_ROW_STRIDE;
	const float4 r0 = t_Rows[ baseIdx + 0u ];
	const float4 r1 = t_Rows[ baseIdx + 1u ];
	const float4 r2 = t_Rows[ baseIdx + 2u ];
	const float4 r3 = t_Rows[ baseIdx + 3u ];
	const float4 r4 = t_Rows[ baseIdx + 4u ];
	const float4 r5 = t_Rows[ baseIdx + 5u ];
	const float4 r6 = t_Rows[ baseIdx + 6u ];
	const float4 r7 = t_Rows[ baseIdx + 7u ];

	const uint tileW = uint( r6.w + 0.5 );
	const uint2 localXY = localOrigin + groupThreadId.xy;
	if( any( localXY >= tileW ) )
	{
		return;
	}

	const uint kind = uint( r6.x + 0.5 );
	const uint flags = uint( r6.y + 0.5 );
	const float temporalAlpha = r6.z;
	const uint2 atlasXY = atlasOrigin + localXY + uint2( ( kind == LF_KIND_POINT ) ? ( hemi * tileW ) : 0u, 0u );

	const float invW = r4.w;
	const float2 uvLocal = ( float2( localXY ) + 0.5 ) * invW;
	const float nearZ = r3.w;
	const float farZ = r4.x;
	const float invLogDenom = max( r4.y, 1e-6 );
	const float logDenom = 1.0 / invLogDenom;
	const float knee = max( r4.z, 1e-3 );

	const float4 e0 = t_FillExtra[ rowIdx * 4u + 0u ];
	const float4 e1 = t_FillExtra[ rowIdx * 4u + 1u ];
	const float4 e2 = t_FillExtra[ rowIdx * 4u + 2u ];
	const float4 e3 = t_FillExtra[ rowIdx * 4u + 3u ];

	// Construct parametric ray P(d) = rayBase + d * rayDir (or clamped [qN, qF] for SpotProj)
	float3 rayBase = float3( 0.0, 0.0, 0.0 );
	float3 raySlope = float3( 0.0, 0.0, 1.0 );
	float rayMinD = nearZ;
	float rayMaxD = farZ;

	if( kind == LF_KIND_SPOT_PROJ )
	{
		const float4 cNear = float4( uvLocal.x, uvLocal.y, 0.0, 1.0 );
		const float4 cFar  = float4( uvLocal.x, uvLocal.y, 1.0, 1.0 );
		const float4 p4N = float4( dot( e0, cNear ), dot( e1, cNear ), dot( e2, cNear ), dot( e3, cNear ) );
		const float4 p4F = float4( dot( e0, cFar ),  dot( e1, cFar ),  dot( e2, cFar ),  dot( e3, cFar ) );
		const float3 nearPt = p4N.xyz / ( ( p4N.w >= 0.0 ) ? max( p4N.w, 1e-6 ) : min( p4N.w, -1e-6 ) );
		const float3 farPt  = p4F.xyz / ( ( p4F.w >= 0.0 ) ? max( p4F.w, 1e-6 ) : min( p4F.w, -1e-6 ) );
		const float qN = dot( r2.xyz, nearPt ) + r2.w;
		const float qF = dot( r2.xyz, farPt ) + r2.w;
		const float qSpan = max( qF - qN, 1e-4 );
		raySlope = ( farPt - nearPt ) / qSpan;
		rayBase = nearPt - qN * raySlope;
		rayMinD = max( nearZ, qN );
		rayMaxD = min( farZ, qF );
	}
	else if( kind == LF_KIND_SPOT_EMITTER )
	{
		rayBase = r3.xyz;
		raySlope = e0.xyz + ( 2.0 * uvLocal.x - 1.0 ) * e1.xyz + ( 2.0 * uvLocal.y - 1.0 ) * e2.xyz;
	}
	else if( kind == LF_KIND_POINT )
	{
		const float seamScale = max( ( float( tileW ) - 2.0 ) * invW, 1e-3 );
		const float2 p = ( uvLocal - 0.5 ) / ( 0.5 * seamScale );
		const float r2p = dot( p, p );
		const float zSign = ( hemi != 0u ) ? -1.0 : 1.0;
		const float3 dir = float3( 2.0 * p, zSign * ( 1.0 - r2p ) ) / ( 1.0 + r2p );
		rayBase = r3.xyz;
		raySlope = dir;
	}
	else if( kind == LF_KIND_SUN )
	{
		rayBase = r3.xyz + ( uvLocal.x - 0.5 ) * e0.xyz + ( uvLocal.y - 0.5 ) * e1.xyz;
		raySlope = e2.xyz;
		rayMinD = 0.0;
		rayMaxD = e2.w;
	}

	g_MediaTolScale = c_Fill.parms2.z;
	g_MediaDetail = c_Fill.parms2.w;
	g_MediaTopHeld = c_Fill.parms3.x > 0.0;
	g_MediaSteerOverride = float4( 0.0, 0.0, 0.0, 0.0 );
	g_MediaNoiseShift = float2( 0.0, 0.0 );
	g_MediaNoiseOffset = float2( 0.0, 0.0 );

	const uint numMediaVolumes = uint( c_Fill.parms0.x + 0.5 );
	const uint blanketIndexPlus1 = uint( c_Fill.parms0.y + 0.5 );
	const uint numV4Media = min( uint( c_Fill.parms0.z + 0.5 ), 64u );
	const uint numSwirlEddies = min( uint( c_Fill.parms0.w + 0.5 ), 16u );
	const uint numStirTiles = min( uint( c_Fill.parms1.x + 0.5 ), 32u );

	float jitterPhase = 0.0;
	if( ( flags & LFR_TEMPORAL_VALID ) != 0u && r7.z > 0.0 )
	{
		const uint3 h = SteerablePcg3d( uint3( atlasXY, uint( r7.z * 997.0 + 0.5 ) ) );
		jitterPhase = float( h.x & 255u ) * ( 1.0 / 256.0 ) - 0.5;
	}

	float tau = 0.0;
	float prevD = ( kind == LF_KIND_SUN ) ? 0.0 : nearZ;

	// Slice 0 represents exact near face / bulb origin (T = 1.0)
	{
		const float T0 = 1.0;
		float out0 = T0;
		if( ( flags & LFR_TEMPORAL_VALID ) != 0u && temporalAlpha < 0.999 )
		{
			const float prevT0 = LF_SanitizeTransmittance( t_AtlasPrev.Load( int4( atlasXY, 0, 0 ) ) );
			out0 = LF_SanitizeTransmittance( lerp( prevT0, T0, temporalAlpha ) );
		}
		u_AtlasCur[ uint3( atlasXY, 0u ) ] = out0;
	}

	for( uint z = 1u; z < 32u; z++ )
	{
		const float zNorm = float( z ) / ( LF_ATLAS_SLICES - 1.0 );
		const float nextD = ( kind == LF_KIND_SUN )
			? ( zNorm * rayMaxD )
			: LF_ZNormToDepth( zNorm, nearZ, logDenom, knee );

		const float segStart = max( prevD, rayMinD );
		const float segEnd = min( nextD, rayMaxD );
		if( segEnd > segStart )
		{
			const float3 pA = rayBase + segStart * raySlope;
			const float3 pB = rayBase + segEnd * raySlope;
			const float midD = clamp( 0.5 * ( segStart + segEnd ) + jitterPhase * 0.25 * ( segEnd - segStart ), segStart, segEnd );
			const float lateralSpan = ( kind == LF_KIND_SUN ) ? ( e0.w ) : ( midD * invW );
			const float footprintH = max( lateralSpan, 0.25 * ( segEnd - segStart ) );

			const float dTau = LF_EvalExtinctionSegment(
				pA, pB, footprintH,
				numMediaVolumes, blanketIndexPlus1, numV4Media, numSwirlEddies, numStirTiles,
				jitterPhase );
			tau = min( tau + dTau, 20.0 );
		}
		prevD = nextD;

		const float T_cur = LF_SanitizeTransmittance( exp( -tau ) );
		float T_out = T_cur;
		if( ( flags & LFR_TEMPORAL_VALID ) != 0u && temporalAlpha < 0.999 )
		{
			const float T_prev = LF_SanitizeTransmittance( t_AtlasPrev.Load( int4( atlasXY, z, 0 ) ) );
			T_out = LF_SanitizeTransmittance( lerp( T_prev, T_cur, temporalAlpha ) );
		}
		u_AtlasCur[ uint3( atlasXY, z ) ] = T_out;
	}
}
