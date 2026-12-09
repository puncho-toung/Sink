// lightgrid_shade.cs.hlsl - WP-J33, the light grid by rays: the shade ( part C, bite 7 ). One thread a ray: at its hit, what
// the capture's legacy interaction pass draws there, through the forward pass's own light function, LL_EvaluateRecord
// ( lightrecord.inc.hlsl, included as it is under LL_BAKE_RAYTRACE ), with the surface filled as forward.ps.hlsl fills it
// ( its main, the light loop's LL_SURFACE ) from the hit's vertex attributes and the material's images.
//
// Two forms, as the capture's two interaction programs: USE_PBR 0 shades the interactions whose specular image is not
// _rmao / _rmaod, USE_PBR 1 the others ( DrawSingleInteraction's choice, per interaction ). Both in the _def set
// ( USE_SHADING_EXT 2 ): a grid capture draws its interactions there at the default cvars ( NOTES.md C.2 ). The USE_PBR 0
// pass writes the ray's radiance, the USE_PBR 1 pass adds to it.
//
// Per interaction of the hit's surface ( RenderInteractions' slow path: a bump, a diffuse and a specular stage, each with
// its texture matrix and colour, the diffuse stage's vertex colour ) the surface is filled once and every light of the
// surface's list evaluated: its record ( t_LightRecords, R_LightListBakeRecord: the flattened record of the light at the
// bake's scale ), the light's own projection and falloff images taken in place of the forward pass's default ones ( the
// three names below ), the shadow by a ray to the light ( LL_BakeShadow ) for a light that casts shadows.
//
// The images' mip: SampleGrad with the derivatives a capture of this face size takes across one texel, from the ray's
// differentials projected on the hit triangle's plane ( dPdx, dPdy, as LL_SURFACE carries them for the light images ).

#define RB_SCENE 1
#define LL_BAKE_RAYTRACE 1

#include "global_inc.hlsl"
#include "BRDF.inc.hlsl"
#include "emitter.inc.hlsl"
#include "lightlists.inc.hlsl"
#include "raybake.inc.hlsl"

StructuredBuffer<uint4>			t_Hits			: register( t2 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<uint>			t_LightList		: register( t5 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<bakeLight_t>	t_Lights		: register( t6 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<bakeInter_t>	t_Inters		: register( t10 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<recordLight_t>	t_LightRecords	: register( t11 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<float4>		t_Additive		: register( t13 VK_DESCRIPTOR_SET( 0 ) );	// bite 8: the trace's additive surfaces [2 x ray]; part E: the filters' slope [2 x ray + 1]
RWStructuredBuffer<float4>		u_Radiance		: register( u0 VK_DESCRIPTOR_SET( 0 ) );
RWStructuredBuffer<uint>		u_Counters		: register( u1 VK_DESCRIPTOR_SET( 0 ) );

// the light being evaluated: its images and its id, set before each LL_EvaluateRecord call. The forward pass binds the
// default light images under these three names; the bake reads each light's own from the texture table
static uint g_rbProjImage;
static uint g_rbFalloffImage;
static uint g_rbLightId;
static uint g_rbShadowRays;
static float3 g_rbLightBoundsMin;		// review stage 1 ( Carbon C3 ): the light's world bounds, which end a parallel light's shadow ray
static float3 g_rbLightBoundsMax;
#define t_DefaultProjection		t_Tex2D[NonUniformResourceIndex( g_rbProjImage )]
#define t_PointFalloff			t_Tex2D[NonUniformResourceIndex( g_rbFalloffImage )]
#define t_ProjectedFalloff		t_Tex2D[NonUniformResourceIndex( g_rbFalloffImage )]

#include "lightrecord.inc.hlsl"

// the shadow-map body: every light that casts shadows ( its record's shadowRow is 0 in the bake, -1 otherwise ); a capture
// gives each shadowing light it draws a map
bool LL_BakeShadowBody( recordLight_t L )
{
	return L.shadowRow >= 0;
}

// ---- TRACK J ( WP-J9 at the GTAO merge ): the AO microshadow's strength, r_aoMicroShadows clamped to [ 0, 1 ] by the C++
// ( bakeConstants_t.extra.z ), the value a capture view writes to rpPSXDistortions.w for its legacy interaction programs ----
#if USE_PBR
float LL_BakeMicroShadowStrength()
{
	return asfloat( bc.extra.z );
}
#endif
// ---- END TRACK J ----

// the shadow by one ray from the hit to the light: casters by the engine's rule ( RB_MASK_CASTER ), an alpha-tested caster's
// coverage stage at its base level, a caster that spares this light ( suppressShadowInLightID ) passed through
float LL_BakeShadow( recordLight_t L, LL_SURFACE s, float3 toLight )
{
	const float dist = length( toLight );
	RayDesc sray;
	// review stage 1 ( Carbon C2 ): off the surface on the light's side of the triangle's plane ( the geometric normal faces
	// the probe ): a smooth or bumped normal can face a light the flat triangle faces away from, and a ray started on the
	// probe's side then met its own triangle ( black facets along the shadow's terminator, where the capture's shadow map is lit )
	const float3 offN = ( dot( toLight, s.bakeGeomNormal ) >= 0.0 ) ? s.bakeGeomNormal : -s.bakeGeomNormal;
	sray.Origin = s.position + offN * bc.parms.y;
	sray.Direction = toLight / max( dist, 1e-4 );
	sray.TMin = 0.0;
	// Match capture ShadowMapPassFast point-light near-clip plane in NVRHI [0,1] clip Z (RenderBackend.cpp:4439-4479):
	// lightProjectionMatrix sets z_clip = 0.999 * d - 2 * zNear (zNear = 4), so z_clip >= 0 clips occluders at
	// cube-face eye depth d < (2 * 4.0) / 0.999 (~8.008 units) along the dominant axis around globalLightOrigin.
	float endMargin = bc.parms.y;
	if( ( L.flags & ( RLF_POINT | RLF_PARALLEL ) ) == RLF_POINT )
	{
		const float3 ad = abs( sray.Direction );
		const float maxAxis = max( ad.x, max( ad.y, ad.z ) );
		endMargin = max( endMargin, ( 8.0 / 0.999 ) / max( maxAxis, 1e-4 ) );
	}
	const float tMax = dist - dot( offN, sray.Direction ) * bc.parms.y - endMargin;
	if( tMax <= 0.0 )
	{
		return 1.0;
	}
	sray.TMax = tMax;
	if( ( L.flags & RLF_PARALLEL ) != 0 )
	{
		// review stage 1 ( Carbon C3 ): a parallel light's origin is far along its direction ( 1e9 ); a caster outside the
		// light's volume casts nothing in the capture ( its interactions are the volume's ), so the ray ends where it leaves it
		const float3 d = sray.Direction;
		const float3 invD = float3( abs( d.x ) > 1e-12 ? 1.0 / d.x : 1e12, abs( d.y ) > 1e-12 ? 1.0 / d.y : 1e12, abs( d.z ) > 1e-12 ? 1.0 / d.z : 1e12 );
		const float3 tA = ( g_rbLightBoundsMin - sray.Origin ) * invD;
		const float3 tB = ( g_rbLightBoundsMax - sray.Origin ) * invD;
		const float3 tFar = max( tA, tB );
		sray.TMax = clamp( min( tFar.x, min( tFar.y, tFar.z ) ), 0.0, sray.TMax );
	}
	RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> sq;
	sq.TraceRayInline( t_Scene, RAY_FLAG_NONE, RB_MASK_CASTER, sray );
	while( sq.Proceed() )
	{
		if( sq.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE )
		{
			const uint tri = sq.CandidateInstanceID() + sq.CandidatePrimitiveIndex();
			const bakeSurface_t surf = t_Surfaces[asuint( t_Tris[tri].w )];
			if( surf.extra.y != 0 && surf.extra.y == g_rbLightId )
			{
				continue;
			}
			if( RB_AlphaPasses( surf.extra.x, tri, sq.CandidateTriangleBarycentrics(), 0.0 ) )
			{
				sq.CommitNonOpaqueTriangleHit();
			}
		}
	}
	g_rbShadowRays++;
	return ( sq.CommittedStatus() == COMMITTED_NOTHING ) ? 1.0 : 0.0;
}

// the change of a point of the hit's plane across one step of the face: the ray differential ( dRaw the step of the
// unnormalised direction ) projected on the plane
float3 RB_PlaneStep( float3 dirRaw, float3 dStep, float3 n, float s )
{
	// n faces the ray's side, so dn < 0; held away from 0 with its sign ( Neon, part C review 11 )
	const float dn = min( dot( n, dirRaw ), -1e-4 );
	return s * ( dStep - dirRaw * ( dot( n, dStep ) / dn ) );
}

// the change of a texture coordinate pair across dP in the triangle's plane ( e1, e2 its edges, d1, d2 the pair's changes )
float2 RB_PlaneGradient( float3 e1, float3 e2, float2 d1, float2 d2, float3 dP )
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

// a light's projection and falloff images at the point, by the planes' own derivatives ( LL_EvaluateRecord's lines ),
// through sampler smp: their product, before the sRGB decode
float4 RB_LightImages( recordLight_t L, uint projImage, uint falloffImage, float projS, float projT, float projQ, float fallS, float3 dPdx, float3 dPdy, SamplerState smp )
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
	return t_Tex2D[NonUniformResourceIndex( projImage )].SampleGrad( smp, projUV, projDx, projDy ) *
		   t_Tex2D[NonUniformResourceIndex( falloffImage )].SampleGrad( smp, fallUV, fallDx, fallDy );
}

// bite 8: an "ambient" light as interactionAmbient.ps.hlsl draws it ( bound for every interaction, PBR or not, with the black
// specular image, so no highlight ): the diffuse image times the stage and light colours, the light's images, the vertex colour
float3 RB_AmbientLight( uint r, LL_SURFACE s, uint projImage, uint falloffImage )
{
	float projS, projT, projQ, fallS;
	if( !LL_RecordPlanes( r, float4( s.position, 1.0 ), projS, projT, projQ, fallS ) )
	{
		return float3( 0.0, 0.0, 0.0 );
	}
	const recordLight_t L = t_LightRecords[r];
	const float3 lightColor = sRGBToLinearRGB( RB_LightImages( L, projImage, falloffImage, projS, projT, projQ, fallS, s.dPdx, s.dPdy, s_LightBorder ).rgb );
	return s.diffuseNoSpecular * s.diffuseStage * L.color.rgb * lightColor * s.vertexColor;
}

[numthreads( 64, 1, 1 )]
void main( uint3 groupId : SV_GroupID, uint3 threadId : SV_GroupThreadID )
{
	const uint probe = groupId.y;
	const uint r = groupId.x * 64 + threadId.x;
	const uint index = probe * bc.batch.w + r;

	g_rbShadowRays = 0;
#if USE_PBR
	float3 radiance = u_Radiance[index].rgb;
#else
	float3 radiance = float3( 0.0, 0.0, 0.0 );
#endif

	const uint4 hit = t_Hits[index];
	if( hit.x != RB_NO_HIT )
	{
		const uint tri = hit.x;
		const float4 triRec = t_Tris[tri];
		const bakeSurface_t surf = t_Surfaces[asuint( triRec.w )];
		const uint numInter = surf.lights.w & RB_SURF_COUNT;
		const uint sflags = surf.lights.w;
#if USE_PBR
		// this pass: the PBR interactions, then the unlit stages and blend lights of every hit
		const bool work = ( numInter > 0 && surf.lights.y > 0 && ( sflags & RB_SURF_PBR ) != 0 ) || surf.extra.w > 0 || ( sflags & RB_SURF_BLEND_LIGHT ) != 0;
#else
		// this pass: the other interactions, and the "ambient" lights of all of them
		const bool work = numInter > 0 && surf.lights.y > 0 && ( sflags & ( RB_SURF_PLAIN | RB_SURF_AMBIENT_LIGHT ) ) != 0;
#endif
		if( work )
		{
			// the ray, the hit and its plane
			uint side;
			float fx, fy;
			RB_RayFacePoint( r, side, fx, fy );
			const float faceSize = float( bc.batch.x );
			const float step = 1.0 / float( bc.batch.y );		// one sub-ray: a capture's pixel at this face size and sub-rays
			const float3 dirRaw = RB_FaceDirectionRaw( side, fx, fy, faceSize );
			const float rawLen = length( dirRaw );
			const float3 dir = dirRaw / rawLen;
			const float t = asfloat( hit.y );
			const float3 origin = t_Probes[probe].xyz;
			const float3 P = origin + dir * t;
			float3 geomN = triRec.xyz;
			if( dot( geomN, dir ) > 0.0 )
			{
				geomN = -geomN;		// a two-sided surface seen from behind: the side the ray came from
			}
			const float sScale = t / rawLen;
			const float3 dPdx = RB_PlaneStep( dirRaw, RB_FaceDirectionRaw( side, fx + step, fy, faceSize ) - dirRaw, geomN, sScale );
			const float3 dPdy = RB_PlaneStep( dirRaw, RB_FaceDirectionRaw( side, fx, fy + step, faceSize ) - dirRaw, geomN, sScale );

			// the vertexes, as the interaction vertex stage hands them on: the frame, the position and the view vector in it
			const float2 bary = RB_HitBarycentrics( hit.z );		// review stage 2: 16-bit UNORMs
			const float3 b = RB_Bary3( bary );
			const uint3 vi = t_TriVerts[tri].xyz;
			const bakeVertex_t v0 = t_Vertexes[vi.x];
			const bakeVertex_t v1 = t_Vertexes[vi.y];
			const bakeVertex_t v2 = t_Vertexes[vi.z];
			const float3 T = b.x * v0.tangentT.xyz + b.y * v1.tangentT.xyz + b.z * v2.tangentT.xyz;
			const float3 B = b.x * v0.bitangent.xyz + b.y * v1.bitangent.xyz + b.z * v2.bitangent.xyz;
			const float3 N = b.x * v0.normalS.xyz + b.y * v1.normalS.xyz + b.z * v2.normalS.xyz;
			const float3 p0 = v0.pos;
			const float3 p1 = v1.pos;
			const float3 p2 = v2.pos;
			const float3 posTS = b.x * float3( dot( v0.tangentT.xyz, p0 ), dot( v0.bitangent.xyz, p0 ), dot( v0.normalS.xyz, p0 ) ) +
								 b.y * float3( dot( v1.tangentT.xyz, p1 ), dot( v1.bitangent.xyz, p1 ), dot( v1.normalS.xyz, p1 ) ) +
								 b.z * float3( dot( v2.tangentT.xyz, p2 ), dot( v2.bitangent.xyz, p2 ), dot( v2.normalS.xyz, p2 ) );
			const float3 view0 = origin - p0;
			const float3 view1 = origin - p1;
			const float3 view2 = origin - p2;
			const float3 viewTSRaw = b.x * float3( dot( v0.tangentT.xyz, view0 ), dot( v0.bitangent.xyz, view0 ), dot( v0.normalS.xyz, view0 ) ) +
									 b.y * float3( dot( v1.tangentT.xyz, view1 ), dot( v1.bitangent.xyz, view1 ), dot( v1.normalS.xyz, view1 ) ) +
									 b.z * float3( dot( v2.tangentT.xyz, view2 ), dot( v2.bitangent.xyz, view2 ), dot( v2.normalS.xyz, view2 ) );
			const float4 vcol = b.x * RB_UnpackColor( v0.color ) + b.y * RB_UnpackColor( v1.color ) + b.z * RB_UnpackColor( v2.color );

			// the texture coordinates and their change across one step
			const float2 st0 = float2( v0.normalS.w, v0.tangentT.w );
			const float2 st1 = float2( v1.normalS.w, v1.tangentT.w );
			const float2 st2 = float2( v2.normalS.w, v2.tangentT.w );
			const float2 st = b.x * st0 + b.y * st1 + b.z * st2;
			const float2 stDx = RB_PlaneGradient( p1 - p0, p2 - p0, st1 - st0, st2 - st0, dPdx );
			const float2 stDy = RB_PlaneGradient( p1 - p0, p2 - p0, st1 - st0, st2 - st0, dPdy );

			LL_SURFACE s;
			s.position = P;
			s.dPdx = dPdx;
			s.dPdy = dPdy;
			s.tangent = T;
			s.bitangent = B;
			s.normal = N;
			s.positionTS = posTS;
			s.viewTS = normalize( viewTSRaw );
			s.bakeGeomNormal = geomN;
			s.bakeHitId = tri;

			const uint lastInter = surf.lights.z + numInter;
			for( uint g = surf.lights.z; g < lastInter; g++ )
			{
				const bakeInter_t I = t_Inters[g];
				// the other program's interaction: the USE_PBR 0 pass still draws its "ambient" lights ( their program is not PBR )
				const bool mine = ( ( I.images.w & RB_INTER_PBR ) != 0 ) == ( USE_PBR != 0 );
#if USE_PBR
				if( !mine )
				{
					continue;
				}
#else
				if( !mine && ( sflags & RB_SURF_AMBIENT_LIGHT ) == 0 )
				{
					continue;		// a PBR interaction, and the surface has no "ambient" light
				}
#endif

				// forward.ps.hlsl's main: the three images, decoded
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
				const float3 llLocalNormal = localNormal;
				// the _def rows' widening: T1 on ( the owner's defaults of 2026-12-05 ) and Distant Bump Roughness on, round. A capture's
				// T1 takes the screen derivatives of the decoded normal ( BRDF.inc.hlsl, SpecularAAKernel ); a compute program has none,
				// so the bump is read again one capture texel along each axis ( two more reads, a bake's own ) and the normal's
				// steps formed as a pixel quad forms them, at the default strength ( r_specularAAStrength 1: 1 / ( 2 pi ) )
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

				// the light loop's LL_SURFACE, forward.ps.hlsl's lines: the _def rows' flat contrast ( r_normalContrastScale 0, the
				// owner's defaults of 2026-12-05 ), one normal for both bodies
				s.nPlain = normalize( llLocalNormal );
				s.nShadowed = s.nPlain;
				s.vdotNPlain = clamp( dot( s.viewTS, s.nPlain ), 0.0, 1.0 );
				s.vdotNShadowed = clamp( dot( s.viewTS, s.nShadowed ), 0.0, 1.0 );
#if USE_PBR
				const float llRoughness = ApplySpecularAA( max( 0.045, specMapSRGB.r ), xSpecAdd );
				const float llMetallic = specMapSRGB.g;
				s.diffuseColor = diffuseMap * ( 1.0 - llMetallic );
				s.diffuseNoSpecular = diffuseMap;
				s.specularColor = lerp( _float3( 0.04 ), diffuseMap, llMetallic );
#else
				float llRoughness;
				s.diffuseColor = diffuseMap;
				s.diffuseNoSpecular = diffuseMap;
				PBRFromSpecmap( specMapSRGB.rgb, s.specularColor, llRoughness, 0.3 );		// the _def rows' metal ramp: r_legacyMetalRamp's default
				llRoughness = ApplySpecularAA( llRoughness, xSpecAdd );
#endif
				s.rr = llRoughness * llRoughness;
				const float llRrrr = s.rr * s.rr;
				// ---- TRACK J ( WP-J9 at the GTAO merge ): the microshadow's cone, forward.ps.hlsl's fill ( a capture's
				// interaction.ps / interactionSM.ps form the same cone from the same texel and roughness ) ----
#if USE_PBR
				s.microCone = 0.0;
				[branch]
				if( LL_BakeMicroShadowStrength() > 0.0 )
				{
					s.microCone = LK_MicroShadowCone( specMapSRGB.b, llRrrr );
				}
#endif
				// ---- END TRACK J ----
				s.energyFactor = 1.0 / max( EnvBRDFEnergyApprox( llRoughness, 0.0 ), 1e-3 ) - 1.0;
				s.diffuseStage = I.diffuseColor.rgb;
				s.specularStage = I.specularColor.rgb;
				s.vertexColor = vcol.rgb * I.vertexColor.x + I.vertexColor.y;

				float3 lit = float3( 0.0, 0.0, 0.0 );
				const uint lastLight = surf.lights.x + surf.lights.y;
				for( uint li = surf.lights.x; li < lastLight; li++ )
				{
					const uint rec = t_LightList[li];
					const bakeLight_t BL = t_Lights[rec];
					const uint lflags = asuint( BL.originFlags.w );
					if( ( lflags & ( RB_LIGHT_BLEND | RB_LIGHT_FOG ) ) != 0 )
					{
						continue;		// after the unlit stages, below
					}
					if( ( lflags & RB_LIGHT_MATRIX ) != 0 )
					{
						// a light stage's texture matrix moves its image, not its volume ( RenderInteractions bakes it into the
						// texture coordinates only; the pass draws inside the light's volume ): the volume by the planes without it
						const float4 P4 = float4( P, 1.0 );
						const float volQ = dot( P4, t_LightRecords[rec].lightProject[2] );
						const float volS = dot( P4, BL.volumeS );
						const float volT = dot( P4, BL.volumeT );
						if( volQ <= 0.0 || volS < 0.0 || volS > volQ || volT < 0.0 || volT > volQ )
						{
							continue;
						}
					}
					if( ( lflags & RB_LIGHT_AMBIENT ) != 0 )
					{
#if !USE_PBR
						lit += RB_AmbientLight( rec, s, BL.ext.x, BL.ext.y );
#endif
						continue;
					}
					if( !mine )
					{
						continue;
					}
					g_rbProjImage = BL.ext.x;
					g_rbFalloffImage = BL.ext.y;
					g_rbLightId = BL.ext.z;
					g_rbLightBoundsMin = BL.boundsMin.xyz;
					g_rbLightBoundsMax = BL.boundsMax.xyz;
					lit += LL_EvaluateRecord( rec, s );
				}
				radiance += lit;
			}
#if USE_PBR
			// bite 8, after every interaction of both programs: the unlit stages ( DrawShaderPasses ), the additive surfaces in
			// front ( drawn after them ), then the blend and fog lights ( FogAllLights, last ). Part D: a light filter's pass
			// ( RB_EXTRA_LIGHTS_ONLY ) takes the lights alone through the chain, by its slope
			const bool lightsOnly = ( bc.extra.w & RB_EXTRA_LIGHTS_ONLY ) != 0;
			const uint lastStage = surf.extra.z + surf.extra.w;
			for( uint si = surf.extra.z; si < lastStage; si++ )
			{
				const bakeStage_t S = t_Stages[si];
				const float4 src = RB_HitStageColor( S, st, stDx, stDy, vcol, dirRaw, RB_FaceDirectionRaw( side, fx + step, fy, faceSize ) - dirRaw, RB_FaceDirectionRaw( side, fx, fy + step, faceSize ) - dirRaw );		// part F: a sky stage by its cube
				radiance = lightsOnly ? radiance * RB_BlendSlope( src, S.image.y ) : RB_Blend( radiance, src, S.image.y );
			}
			// part E: the filter surfaces over the hit ( decals: drawn after the surface's own stages, before the additive ones )
			radiance *= t_Additive[index * 2 + 1].rgb;
			if( !lightsOnly )
			{
				radiance += t_Additive[index * 2].rgb;
			}
			const uint lastLight = surf.lights.x + surf.lights.y;
			for( uint bi = surf.lights.x; bi < lastLight; bi++ )
			{
				const uint rec = t_LightList[bi];
				const bakeLight_t BL = t_Lights[rec];
				const uint bflags = asuint( BL.originFlags.w );
				if( ( bflags & RB_LIGHT_FOG ) != 0 )
				{
					// part D: a fog light on its surface, where the hit is inside its volume ( the capture draws the
					// interaction's triangles; a triangle that crosses the volume's side is fogged whole there: not followed )
					const bakeFog_t F = t_Fogs[BL.ext.x];
					// inside the volume by the same segment the far faces use, so a wall flush with the volume's side is fogged once ( Neon D4 )
					uint fogSide;
					float fogEnter, fogExit;
					const float3 fogDir = RB_RayDirection( r, fogSide );
					if( RB_FogSegment( F, origin, fogDir, fogEnter, fogExit ) && t >= fogEnter && t <= fogExit )
					{
						const float4 fc = RB_FogColor( F, origin, RB_FaceAxis( side ), P );
						radiance = radiance * ( 1.0 - fc.a ) + ( lightsOnly ? float3( 0.0, 0.0, 0.0 ) : fc.rgb * fc.a );
					}
					continue;
				}
				if( ( bflags & RB_LIGHT_BLEND ) == 0 )
				{
					continue;
				}
				// blendLight.vs/ps: the planes' texture coordinates over the whole surface ( no volume test: the light's
				// surfaces are its interactions' ), the images clamped, times the stage's colour, to linear, blended
				const recordLight_t L = t_LightRecords[rec];
				const float4 P4 = float4( P, 1.0 );
				const float projS = dot( P4, L.lightProject[0] );
				const float projT = dot( P4, L.lightProject[1] );
				const float projQ = dot( P4, L.lightProject[2] );
				const float fallS = dot( P4, L.lightProject[3] );
				// the blend light's binding set takes the border sampler ( BINDING_LAYOUT_BLENDLIGHT ); behind the projection's plane
				// ( Q <= 0 ) its coordinates leave the image: the border's 0, as there
				const float4 c = ( projQ > 0.0 ) ? RB_LightImages( L, BL.ext.x, BL.ext.y, projS, projT, projQ, fallS, dPdx, dPdy, s_LightBorder ) : float4( 0.0, 0.0, 0.0, 0.0 );
				const float4 bsrc = sRGBAToLinearRGBA( c * L.color );
				radiance = lightsOnly ? radiance * RB_BlendSlope( bsrc, BL.ext.w ) : RB_Blend( radiance, bsrc, BL.ext.w );
			}
#endif
		}
#if USE_PBR
		else
		{
			radiance *= t_Additive[index * 2 + 1].rgb;		// part E: the filters over the other pass's colour
			if( ( bc.extra.w & RB_EXTRA_LIGHTS_ONLY ) == 0 )
			{
				radiance += t_Additive[index * 2].rgb;
			}
		}
#endif
	}
#if USE_PBR
	else if( ( bc.extra.w & RB_EXTRA_LIGHTS_ONLY ) == 0 )
	{
		radiance += t_Additive[index * 2].rgb;		// a miss: the additive surfaces the ray crossed
	}
	// part D: the fog volumes' far faces, over every ray whose hit lies beyond one ( a miss too )
	if( bc.extra.y > 0 )
	{
		uint fside;
		const float3 fdir = RB_RayDirection( r, fside );
		float3 fadd = float3( 0.0, 0.0, 0.0 );
		const float3 fslope = RB_FogVolumes( t_Probes[probe].xyz, fdir, RB_FaceAxis( fside ), asfloat( hit.y ), fadd );
		radiance = radiance * fslope + ( ( ( bc.extra.w & RB_EXTRA_LIGHTS_ONLY ) != 0 ) ? float3( 0.0, 0.0, 0.0 ) : fadd );
	}
#endif

	u_Radiance[index] = float4( radiance, 0.0 );

	const uint numShadow = WaveActiveSum( g_rbShadowRays );
	if( WaveIsFirstLane() )
	{
		InterlockedAdd( u_Counters[RB_COUNT_SHADOW], numShadow );
	}
}
