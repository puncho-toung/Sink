// lightgrid_bounce.cs.hlsl - WP-J33, the light grid by rays: a later bounce ( part D, bite 9 ). One thread a ray: at its hit,
// what a grid capture's ambient pass draws there on a bounce after the first ( WP-J28's term, NOTES.md B.2 ): per
// interaction of the hit's surface, ambient_lightgrid_IBL.ps.hlsl in the _def set with the capture's parameters ( the
// diffuse modifier the stage's colour clamped, the specular modifier 0, the ambient colour the bounce gain, no SSAO, no
// probe term, J8's and J35's flags 0 ), the grid read by WP-J6's reader from the hit surface's area ( the bounds' centre
// rule, the first valid grid as fallback; no area: 0 ) out of the previous bounce's atlas ( an RGBA16F copy of the bake's
// own atlas, or the BC6H atlas a capture reads: rayBounceBC6H ). The ambient pass draws a group with no vertex colour
// over the one before ( one / zero ) and a vertex-coloured one on top ( one / one ): followed.
//
// Then that term goes through what the capture draws after the lit colour, by its slope alone ( RB_BlendSlope ): the
// unlit stages, the blend and fog lights of the surface, the fog volumes' far faces. Everything there is affine in the lit
// colour, so a later bounce of the capture is bounce 0's picture plus this; the light grid job adds bounce 0's stored tile
// ( the shortcut, NOTES.md B.3 item 3 ). With RB_EXTRA_BOUNCE_ADD the term is added to the shades' radiance instead
// ( rayNoShortcut: the full re-trace gate 3b compares with ).

#define RB_SCENE 1
#define USE_SHADING_EXT 2

#include "global_inc.hlsl"
#include "BRDF.inc.hlsl"
#include "lightlists.inc.hlsl"
#include "raybake.inc.hlsl"

StructuredBuffer<uint4>			t_Hits			: register( t2 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<uint>			t_LightList		: register( t5 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<bakeLight_t>	t_Lights		: register( t6 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<bakeInter_t>	t_Inters		: register( t10 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<recordLight_t>	t_LightRecords	: register( t11 VK_DESCRIPTOR_SET( 0 ) );
RWStructuredBuffer<float4>		u_Radiance		: register( u0 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<float4>		t_Additive		: register( t13 VK_DESCRIPTOR_SET( 0 ) );	// part E: [2 x ray + 1] the filter surfaces' slope over the hit

// an area's grid as the ambient pass's parameters give it ( RenderBackend.cpp DrawSingleInteraction's grid branch )
struct bakeGridArea_t
{
	float4	origin;		// rpGlobalLightOrigin ( lightGridOrigin )
	float4	size;		// rpJitterTexScale ( lightGridSize )
	float4	bounds;		// rpJitterTexOffset ( lightGridBounds )
	float4	tile;		// rpScreenCorrectionFactor ( R_LightGridTileParms )
	float4	texSize;	// rpCascadeDistances ( the atlas's size, its inverse )
	uint4	image;		// x the atlas ( texture table ), y 1 = valid
};
StructuredBuffer<bakeGridArea_t>	t_GridAreas		: register( t14 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<uint>				t_SurfaceAreas	: register( t15 VK_DESCRIPTOR_SET( 0 ) );	// a surface's area in t_GridAreas, RB_NO_INDEX = none


// ambient_lightgrid_IBL.ps.hlsl lines 511-655: the trilinear read of eight probes, black ones skipped and the rest renormalised
float3 RB_GridIrradiance( bakeGridArea_t G, float3 globalPosition, float3 globalNormal )
{
	const float2 normalizedOctCoord = octEncode( globalNormal );
	float2 normalizedOctCoordZeroOne = ( normalizedOctCoord + float2( 1.0, 1.0 ) ) * 0.5;

	const float3 lightGridOrigin = G.origin.xyz;
	const float3 lightGridSize = G.size.xyz;
	const int3 lightGridBounds = int3( G.bounds.x, G.bounds.y, G.bounds.z );

	const float invXZ = ( 1.0 / ( lightGridBounds[0] * lightGridBounds[2] ) );
	const float invY = ( 1.0 / lightGridBounds[1] );

	normalizedOctCoordZeroOne.x *= invXZ;
	normalizedOctCoordZeroOne.y *= invY;

	int3 gridCoord = int3( 0, 0, 0 );
	float3 frac;
	const float3 lightOrigin = globalPosition - lightGridOrigin;
	for( int j = 0; j < 3; j++ )
	{
		const float v = max( 0, lightOrigin[j] * ( 1.0 / lightGridSize[j] ) );
		gridCoord[j] = int( floor( v ) );
		frac[j] = v - gridCoord[j];
		if( gridCoord[j] < 0 )
		{
			gridCoord[j] = 0;
		}
		else if( gridCoord[j] >= lightGridBounds[j] - 1 )
		{
			gridCoord[j] = lightGridBounds[j] - 1;
		}
	}

	const int3 gridStep = int3( 1, lightGridBounds[0], lightGridBounds[0] * lightGridBounds[1] );
	float totalFactor = 0.0;
	float3 irradiance = float3( 0.0, 0.0, 0.0 );
	for( int i = 0; i < 8; i++ )
	{
		float factor = 1.0;
		int3 gridCoord2 = gridCoord;
		for( int j = 0; j < 3; j++ )
		{
			if( ( ( uint( i ) >> uint( j ) ) & 1u ) != 0u )		// the shader's cornerOffsets: x 1, y 2, z 4
			{
				factor *= frac[j];
				gridCoord2[j] = min( gridCoord2[j] + 1, lightGridBounds[j] - 1 );
			}
			else
			{
				factor *= ( 1.0 - frac[j] );
			}
		}

		float2 atlasOffset;
		atlasOffset.x = ( gridCoord2[0] * gridStep[0] + gridCoord2[2] * gridStep[1] ) * invXZ;
		atlasOffset.y = ( gridCoord2[1] * invY );
		const float2 octCoordNormalizedToTextureDimensions = ( normalizedOctCoordZeroOne + atlasOffset ) * G.tile.w;
		float2 probeTopLeftPosition;
		probeTopLeftPosition.x = ( gridCoord2[0] * gridStep[0] + gridCoord2[2] * gridStep[1] ) * G.tile.z + G.tile.z * 0.5;
		probeTopLeftPosition.y = ( gridCoord2[1] ) * G.tile.z + G.tile.z * 0.5;
		const float2 normalizedProbeTopLeftPosition = probeTopLeftPosition * G.texSize.zw;
		const float2 atlasCoord = normalizedProbeTopLeftPosition + octCoordNormalizedToTextureDimensions;

		const float3 color = t_Tex2D[NonUniformResourceIndex( G.image.x )].SampleLevel( s_LinearClamp, atlasCoord, 0 ).rgb;
		if( ( color.r + color.g + color.b ) < 0.0001 )
		{
			continue;		// ignore samples in walls
		}
		irradiance += color * factor;
		totalFactor += factor;
	}
	if( totalFactor > 0.0 && totalFactor < 0.9999 )
	{
		irradiance *= 1.0 / totalFactor;
	}
	return irradiance;
}

// lightgrid_shade.cs's RB_LightImages ( a blend light's images by the planes' own derivatives )
float4 RB_BounceLightImages( recordLight_t L, uint projImage, uint falloffImage, float projS, float projT, float projQ, float fallS, float3 dPdx, float3 dPdy )
{
	const float invQ = 1.0 / projQ;
	const float2 projUV = float2( projS, projT ) * invQ;
	const float dQdx = dot( dPdx, L.lightProject[2].xyz );
	const float dQdy = dot( dPdy, L.lightProject[2].xyz );
	const float2 projDx = ( float2( dot( dPdx, L.lightProject[0].xyz ), dot( dPdx, L.lightProject[1].xyz ) ) - projUV * dQdx ) * invQ;
	const float2 projDy = ( float2( dot( dPdy, L.lightProject[0].xyz ), dot( dPdy, L.lightProject[1].xyz ) ) - projUV * dQdy ) * invQ;
	const float2 fallUV = float2( fallS, 0.5 );
	const float2 fallDx = float2( dot( dPdx, L.lightProject[3].xyz ), 0.0 );
	const float2 fallDy = float2( dot( dPdy, L.lightProject[3].xyz ), 0.0 );
	return t_Tex2D[NonUniformResourceIndex( projImage )].SampleGrad( s_LightBorder, projUV, projDx, projDy ) *
		   t_Tex2D[NonUniformResourceIndex( falloffImage )].SampleGrad( s_LightBorder, fallUV, fallDx, fallDy );
}

// lightgrid_shade.cs's plane step and gradient
float3 RB_BouncePlaneStep( float3 dirRaw, float3 dStep, float3 n, float s )
{
	const float dn = min( dot( n, dirRaw ), -1e-4 );
	return s * ( dStep - dirRaw * ( dot( n, dStep ) / dn ) );
}

float2 RB_BouncePlaneGradient( float3 e1, float3 e2, float2 d1, float2 d2, float3 dP )
{
	const float a11 = dot( e1, e1 );
	const float a12 = dot( e1, e2 );
	const float a22 = dot( e2, e2 );
	const float det = a11 * a22 - a12 * a12;
	if( abs( det ) < 1e-20 )
	{
		return float2( 0.0, 0.0 );
	}
	const float r1 = dot( e1, dP );
	const float r2 = dot( e2, dP );
	const float a = ( a22 * r1 - a12 * r2 ) / det;
	const float b = ( a11 * r2 - a12 * r1 ) / det;
	return a * d1 + b * d2;
}

[numthreads( 64, 1, 1 )]
void main( uint3 groupId : SV_GroupID, uint3 threadId : SV_GroupThreadID )
{
	const uint probe = groupId.y;
	const uint r = groupId.x * 64 + threadId.x;
	const uint index = probe * bc.batch.w + r;
	const bool addMode = ( bc.extra.w & RB_EXTRA_BOUNCE_ADD ) != 0;

	float3 term = float3( 0.0, 0.0, 0.0 );
	const uint4 hit = t_Hits[index];
	if( hit.x != RB_NO_HIT )
	{
		const uint tri = hit.x;
		const float4 triRec = t_Tris[tri];
		const uint surfIndex = asuint( triRec.w );
		const bakeSurface_t surf = t_Surfaces[surfIndex];
		const uint numInter = surf.lights.w & RB_SURF_COUNT;
		const uint areaIndex = t_SurfaceAreas[surfIndex];
		if( numInter > 0 && areaIndex != RB_NO_INDEX )
		{
			const bakeGridArea_t G = t_GridAreas[areaIndex];

			// the ray, the hit and its plane ( lightgrid_shade.cs's lines )
			uint side;
			float fx, fy;
			RB_RayFacePoint( r, side, fx, fy );
			const float faceSize = float( bc.batch.x );
			const float step = 1.0 / float( bc.batch.y );
			const float3 dirRaw = RB_FaceDirectionRaw( side, fx, fy, faceSize );
			const float rawLen = length( dirRaw );
			const float3 dir = dirRaw / rawLen;
			const float t = asfloat( hit.y );
			const float3 origin = t_Probes[probe].xyz;
			const float3 P = origin + dir * t;
			float3 geomN = triRec.xyz;
			if( dot( geomN, dir ) > 0.0 )
			{
				geomN = -geomN;
			}
			const float sScale = t / rawLen;
			const float3 dPdx = RB_BouncePlaneStep( dirRaw, RB_FaceDirectionRaw( side, fx + step, fy, faceSize ) - dirRaw, geomN, sScale );
			const float3 dPdy = RB_BouncePlaneStep( dirRaw, RB_FaceDirectionRaw( side, fx, fy + step, faceSize ) - dirRaw, geomN, sScale );

			const float2 bary = RB_HitBarycentrics( hit.z );		// review stage 2: 16-bit UNORMs
			const float3 b = RB_Bary3( bary );
			const uint3 vi = t_TriVerts[tri].xyz;
			const bakeVertex_t v0 = t_Vertexes[vi.x];
			const bakeVertex_t v1 = t_Vertexes[vi.y];
			const bakeVertex_t v2 = t_Vertexes[vi.z];
			// the frame as the ambient vertex stage hands it on: texcoord4..6 are the rows of ( T B N ) in the world
			const float3 T = b.x * v0.tangentT.xyz + b.y * v1.tangentT.xyz + b.z * v2.tangentT.xyz;
			const float3 B = b.x * v0.bitangent.xyz + b.y * v1.bitangent.xyz + b.z * v2.bitangent.xyz;
			const float3 N = b.x * v0.normalS.xyz + b.y * v1.normalS.xyz + b.z * v2.normalS.xyz;
			const float3 p0 = v0.pos;
			const float3 p1 = v1.pos;
			const float3 p2 = v2.pos;
			const float4 vcol = b.x * RB_UnpackColor( v0.color ) + b.y * RB_UnpackColor( v1.color ) + b.z * RB_UnpackColor( v2.color );
			const float2 st0 = float2( v0.normalS.w, v0.tangentT.w );
			const float2 st1 = float2( v1.normalS.w, v1.tangentT.w );
			const float2 st2 = float2( v2.normalS.w, v2.tangentT.w );
			const float2 st = b.x * st0 + b.y * st1 + b.z * st2;
			const float2 stDx = RB_BouncePlaneGradient( p1 - p0, p2 - p0, st1 - st0, st2 - st0, dPdx );
			const float2 stDy = RB_BouncePlaneGradient( p1 - p0, p2 - p0, st1 - st0, st2 - st0, dPdy );
			const float3 globalView = normalize( origin - P );

			// the ambient pass, one draw an interaction ( AmbientPass's slow path ): ambient_lightgrid_IBL.ps.hlsl's main in _def
			float3 lit = float3( 0.0, 0.0, 0.0 );
			const uint lastInter = surf.lights.z + numInter;
			for( uint g = surf.lights.z; g < lastInter; g++ )
			{
				const bakeInter_t I = t_Inters[g];
				if( ( I.images.w & RB_INTER_DIFFUSE_BLACK ) != 0 )
				{
					continue;		// DrawSingleInteraction returns: its diffuse is black, its specular 0 in a grid capture
				}
				const float2 bumpUV = RB_StageUV( st, I.bumpS, I.bumpT );
				const float2 baseUV = RB_StageUV( st, I.diffuseS, I.diffuseT );
				const float2 specUV = RB_StageUV( st, I.specularS, I.specularT );
				// the bump's step across one texel of the capture, kept for T1 below
				const float2 bumpDx = float2( dot( I.bumpS.xy, stDx ), dot( I.bumpT.xy, stDx ) );
				const float2 bumpDy = float2( dot( I.bumpS.xy, stDy ), dot( I.bumpT.xy, stDy ) );
				const float4 bumpMap = t_Tex2D[NonUniformResourceIndex( I.images.x )].SampleGrad( s_Material, bumpUV, bumpDx, bumpDy );
				const float4 YCoCG = t_Tex2D[NonUniformResourceIndex( I.images.y )].SampleGrad( s_Material, baseUV,
									 float2( dot( I.diffuseS.xy, stDx ), dot( I.diffuseT.xy, stDx ) ), float2( dot( I.diffuseS.xy, stDy ), dot( I.diffuseT.xy, stDy ) ) );
				const float4 specMapSRGB = t_Tex2D[NonUniformResourceIndex( I.images.z )].SampleGrad( s_Material, specUV,
										   float2( dot( I.specularS.xy, stDx ), dot( I.specularT.xy, stDx ) ), float2( dot( I.specularS.xy, stDy ), dot( I.specularT.xy, stDy ) ) );
				const float3 diffuseMap = sRGBToLinearRGB( ConvertYCoCgToRGB( YCoCG ) );

				float3 localNormal;
				localNormal.xy = bumpMap.wy - 0.5;
				localNormal.z = sqrt( abs( dot( localNormal.xy, localNormal.xy ) - 0.25 ) );
				localNormal = normalize( localNormal );
				// the _def rows' widening: T1 on ( the owner's defaults of 2026-12-05 ) and J12 on, round. T1 from the bump read again one
				// capture texel along each axis, as lightgrid_shade.cs.hlsl forms it ( a capture takes the screen derivatives ), at the
				// default strength ( r_specularAAStrength 1: 1 / ( 2 pi ) )
				float3 t1X, t1Y;
				{
					const float4 bumpX = t_Tex2D[NonUniformResourceIndex( I.images.x )].SampleGrad( s_Material, bumpUV + bumpDx, bumpDx, bumpDy );
					const float4 bumpY = t_Tex2D[NonUniformResourceIndex( I.images.x )].SampleGrad( s_Material, bumpUV + bumpDy, bumpDx, bumpDy );
					t1X.xy = bumpX.wy - 0.5;
					t1X.z = sqrt( abs( dot( t1X.xy, t1X.xy ) - 0.25 ) );
					t1Y.xy = bumpY.wy - 0.5;
					t1Y.z = sqrt( abs( dot( t1Y.xy, t1Y.xy ) - 0.25 ) );
					t1X = normalize( t1X ) - localNormal;
					t1Y = normalize( t1Y ) - localNormal;
				}
				const float t1Kernel = min( 2.0 * 0.15915494 * ( dot( t1X, t1X ) + dot( t1Y, t1Y ) ), 0.18 );
				const float xSpecAdd = min( t1Kernel + NormalVarianceKernel( bumpMap.x ), 0.18 );

				// the _def rows' flat contrast ( r_normalContrastScale 0, the owner's defaults of 2026-12-05 ): the block's last
				// normalize, as ambient_lightgrid_IBL.ps.hlsl's _def arm keeps it
				localNormal = normalize( localNormal );
				const float3 globalNormal = normalize( localNormal.x * T + localNormal.y * B + localNormal.z * N );
				const float vDotN = saturate( dot( globalView, globalNormal ) );

				float roughness;
				float ao;
				float3 diffuseColor;
				float3 specularColor;
				if( ( I.images.w & RB_INTER_PBR ) != 0 )
				{
					// the PBR program ( USE_PBR 1 )
					const float metallic = specMapSRGB.g;
					roughness = ApplySpecularAA( specMapSRGB.r, xSpecAdd );
					ao = specMapSRGB.b;
					diffuseColor = diffuseMap * ( 1.0 - metallic );
					specularColor = lerp( _float3( 0.04 ), diffuseMap, metallic );
				}
				else
				{
					// the other ( USE_PBR 0: KENNY_PBR )
					ao = 1.0;
					diffuseColor = diffuseMap;
					PBRFromSpecmap( specMapSRGB.rgb, specularColor, roughness, 0.3 );		// the _def rows' metal ramp: r_legacyMetalRamp's default
					roughness = ApplySpecularAA( roughness, xSpecAdd );
				}

				// ---- WP-R2 ( Wave 1B ): clamp bounce-bake irradiance lookup above geomN's horizon ( dot >= -0.05 ) ----
				float3 bounceNormal = globalNormal;
				const float gnd = dot( bounceNormal, geomN );
				if( gnd < -0.05 )
				{
					const float3 tangent = bounceNormal - gnd * geomN;
					const float tLen2 = dot( tangent, tangent );
					bounceNormal = ( tLen2 > 1e-12 ) ? ( tangent * ( sqrt( 1.0 - 0.05 * 0.05 ) * rsqrt( tLen2 ) ) - 0.05 * geomN ) : geomN;
				}
				const float3 irradiance = RB_GridIrradiance( G, P, bounceNormal );
				// ---- END WP-R2 ----
				const float2 envBRDF = t_Tex2D[NonUniformResourceIndex( bc.extra.x )].SampleLevel( s_LinearClamp, float2( max( vDotN, 0.0 ), roughness ), 0 ).rg;
				const float3 singleScatterSpec = specularColor * envBRDF.x + envBRDF.y;
				const float singleScatterEnergy = envBRDF.x + envBRDF.y;
				const float multiScatterEnergy = 1.0 - singleScatterEnergy;
				const float3 averageFresnel = specularColor + ( 1.0 - specularColor ) * ( 1.0 / 21.0 );
				const float3 multiScatterSpec = singleScatterSpec * averageFresnel / ( 1.0 - multiScatterEnergy * averageFresnel );
				const float3 specularScatter = singleScatterSpec + multiScatterSpec * multiScatterEnergy;
				const float3 diffuseEnergy = float3( 1.0, 1.0, 1.0 ) - specularScatter;
				const float3 diffuseLight = ( diffuseEnergy * irradiance * diffuseColor ) * ao * I.diffuseColor.rgb;
				const float3 vertexColor = vcol.rgb * I.vertexColor.x + I.vertexColor.y;
				const float3 amb = diffuseLight * bc.parms.w * vertexColor;

				// AmbientPass's blend: one / zero for a group with no vertex colour, one / one otherwise
				const bool ignoresVertexColor = ( I.vertexColor.x == 0.0 && I.vertexColor.y == 1.0 );
				lit = ignoresVertexColor ? amb : lit + amb;
			}

			// the chain after the lit colour, by its slope ( lightgrid_shade.cs USE_PBR 1's tail, in its order )
			float3 slope = float3( 1.0, 1.0, 1.0 );
			const uint lastStage = surf.extra.z + surf.extra.w;
			for( uint si = surf.extra.z; si < lastStage; si++ )
			{
				const bakeStage_t S = t_Stages[si];
				slope *= RB_BlendSlope( RB_HitStageColor( S, st, stDx, stDy, vcol, dirRaw, RB_FaceDirectionRaw( side, fx + step, fy, faceSize ) - dirRaw, RB_FaceDirectionRaw( side, fx, fy + step, faceSize ) - dirRaw ), S.image.y );		// part F: a sky stage by its cube
			}
			slope *= t_Additive[index * 2 + 1].rgb;		// part E: the filter surfaces ( stain decals ) over the hit
			const uint lastLight = surf.lights.x + surf.lights.y;
			for( uint bi = surf.lights.x; bi < lastLight; bi++ )
			{
				const uint rec = t_LightList[bi];
				const bakeLight_t BL = t_Lights[rec];
				const uint bflags = asuint( BL.originFlags.w );
				if( ( bflags & RB_LIGHT_FOG ) != 0 )
				{
					const bakeFog_t F = t_Fogs[BL.ext.x];
					// inside the volume by the same segment the far faces use, so a wall flush with the volume's side is fogged once ( Neon D4 )
					uint fogSide;
					float fogEnter, fogExit;
					const float3 fogDir = RB_RayDirection( r, fogSide );
					if( RB_FogSegment( F, origin, fogDir, fogEnter, fogExit ) && t >= fogEnter && t <= fogExit )
					{
						slope *= 1.0 - RB_FogColor( F, origin, RB_FaceAxis( side ), P ).a;
					}
					continue;
				}
				if( ( bflags & RB_LIGHT_BLEND ) == 0 )
				{
					continue;
				}
				const recordLight_t L = t_LightRecords[rec];
				const float4 P4 = float4( P, 1.0 );
				const float projS = dot( P4, L.lightProject[0] );
				const float projT = dot( P4, L.lightProject[1] );
				const float projQ = dot( P4, L.lightProject[2] );
				const float fallS = dot( P4, L.lightProject[3] );
				const float4 c = ( projQ > 0.0 ) ? RB_BounceLightImages( L, BL.ext.x, BL.ext.y, projS, projT, projQ, fallS, dPdx, dPdy ) : float4( 0.0, 0.0, 0.0, 0.0 );
				slope *= RB_BlendSlope( sRGBAToLinearRGBA( c * L.color ), BL.ext.w );
			}
			if( bc.extra.y > 0 )
			{
				float3 unused = float3( 0.0, 0.0, 0.0 );
				uint fogSide;
				slope *= RB_FogVolumes( origin, RB_RayDirection( r, fogSide ), RB_FaceAxis( side ), t, unused );
			}
			term = lit * slope;
		}
	}

	if( addMode )
	{
		u_Radiance[index] = float4( u_Radiance[index].rgb + term, 0.0 );
	}
	else
	{
		u_Radiance[index] = float4( term, 0.0 );
	}
}
