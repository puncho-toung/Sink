// raybake.inc.hlsl - WP-J33, the light grid by rays ( bakeLightGrids rays ): what the bake's programs share. The C++
// side of every struct and constant here is renderer/RenderWorld_lightgrid_rays.cpp; the two change together.
//
// A batch holds bc.probes probes. A probe's rays are ordered face texel by face texel, a texel's sub-rays together:
// ray r of a probe is texel r / ( sub * sub ), sub-ray r % ( sub * sub ); texel t is side t / ( F * F ), row
// ( t % ( F * F ) ) / F, column t % F, F the face size. The directions are MapXYSToDirection's
// ( RenderWorld_lightgrid.cpp ) at the sub-ray's point inside the texel, so a texel's centre ray is the direction
// CalculateLightGridPointJob gives that texel.
//
// Part C ( bite 7 ): a program that defines RB_SCENE before this file gets the scene's tables ( set 0 ) and the
// texture table ( set 1 ), the hit's vertex attributes and the alpha test of the candidate loops.

#include "vulkan.hlsli"

// the instance masks ( RenderWorld_lightgrid_rays.cpp, RB_MASK_* )
#define RB_MASK_OPAQUE		0x01	// visible, opaque
#define RB_MASK_ALPHA		0x02	// visible, alpha-tested ( non-opaque instances: the candidate loop decides; so are casters that spare a light )
#define RB_MASK_ADDITIVE	0x04	// a translucent surface whose stages only add ( non-opaque )
#define RB_MASK_CASTER		0x08	// casts shadows

#define RB_SHADE_STANDIN	0
#define RB_SHADE_DISTANCE	1
#define RB_SHADE_NOSHADOW	2
#define RB_SHADE_FULL		3		// part C: the shade programs ( lightgrid_shade.cs, USE_PBR 0 and 1 )

#define RB_TRACE_CULL		1		// bc.mode.y: the primary rays cull back faces

#define RB_LIGHT_SHADOWS	1		// bakeLight_t flags
#define RB_LIGHT_PARALLEL	2
#define RB_LIGHT_AMBIENT	4
#define RB_LIGHT_BLEND		8		// bite 8: a blend light ( BlendLight ), applied after the unlit stages
#define RB_LIGHT_MATRIX		16		// bite 8: the record's planes carry the stage's texture matrix: the volume is volumeS, volumeT

#define RB_NO_HIT			0xFFFFFFFFu
#define RB_NO_INDEX			0xFFFFFFFFu
#define RB_DISTANCE_SCALE	( 1.0 / 16.0 )	// RB_SHADE_DISTANCE's red: distances to a million units in a half float

// counters ( u_Counters )
#define RB_COUNT_PRIMARY	0
#define RB_COUNT_ADDITIVE	1
#define RB_COUNT_HITS		2
#define RB_COUNT_FRONT		3
#define RB_COUNT_SHADOW		4
#define RB_COUNT_ALPHA		5		// candidates the alpha test ( or a spared light ) turned away
#define RB_COUNTERS			8

// bakeInter_t flags ( the interaction's .images.w )
#define RB_INTER_PBR		1		// the specular image is _rmao or _rmaod: the PBR program ( lightgrid_shade USE_PBR 1 )

// bakeSurface_t.lights.w: the interaction count in the low 16 bits, the surface's flags above ( the shades' early outs )
#define RB_SURF_COUNT			0xFFFFu
#define RB_SURF_PBR				( 1u << 16 )
#define RB_SURF_PLAIN			( 1u << 17 )
#define RB_SURF_AMBIENT_LIGHT	( 1u << 18 )
#define RB_SURF_BLEND_LIGHT		( 1u << 19 )

struct bakeConstants_t
{
	uint4	batch;		// x face size F, y sub-rays a texel side, z probes in the batch, w rays a probe ( 6 F F sub sub )
	uint4	mode;		// x shade ( RB_SHADE_* ), y trace flags ( RB_TRACE_* ), z lights, w texels a probe ( 6 F F )
	float4	parms;		// x near plane ( > 0: rayCompare ), y the shadow ray's start offset, z a sub-ray's angular step ( 2 / ( F sub ) ), w unused
};

struct bakeLight_t
{
	float4	originFlags;	// xyz the light's origin ( a parallel light's: far along its direction ), w asfloat( RB_LIGHT_* )
	float4	boundsMin;		// xyz its world bounds, w its radius ( the falloff's reach )
	float4	boundsMax;
	float4	color;			// rgb the light's colour at the bake's scale
	uint4	ext;			// x the projection image, y the falloff image ( texture table ), z the light's lightId ( suppressShadowInLightID ), w a blend light's blend word
	float4	volumeS;		// bite 8: the planes S and T without a texture matrix ( RB_LIGHT_MATRIX )
	float4	volumeT;
};

cbuffer c_Bake : register( b0 VK_DESCRIPTOR_SET( 0 ) )
{
	bakeConstants_t bc;
};

// MapXYSToDirection at a point ( fx, fy ) of a face, in texels from the face's corner
float3 RB_FaceDirectionRaw( uint side, float fx, float fy, float faceSize )
{
	const float u = ( fx / faceSize ) * 2.0 - 1.0;
	const float v = -( ( fy / faceSize ) * 2.0 - 1.0 );

	float3 dir;
	if( side == 0 )
	{
		dir = float3( 1.0, v, -u );
	}
	else if( side == 1 )
	{
		dir = float3( -1.0, v, u );
	}
	else if( side == 2 )
	{
		dir = float3( u, 1.0, -v );
	}
	else if( side == 3 )
	{
		dir = float3( u, -1.0, v );
	}
	else if( side == 4 )
	{
		dir = float3( u, v, 1.0 );
	}
	else
	{
		dir = float3( -u, v, -1.0 );
	}
	return dir;
}

float3 RB_FaceDirection( uint side, float fx, float fy, float faceSize )
{
	return normalize( RB_FaceDirectionRaw( side, fx, fy, faceSize ) );
}

// the face's own axis: the direction of its centre
float3 RB_FaceAxis( uint side )
{
	const float3 axes[6] = { float3( 1, 0, 0 ), float3( -1, 0, 0 ), float3( 0, 1, 0 ), float3( 0, -1, 0 ), float3( 0, 0, 1 ), float3( 0, 0, -1 ) };
	return axes[side];
}

// ray r of a probe: its face and its point on the face, in texels from the face's corner
void RB_RayFacePoint( uint r, out uint side, out float fx, out float fy )
{
	const uint sub = bc.batch.y;
	const uint faceSize = bc.batch.x;
	const uint texel = r / ( sub * sub );
	const uint s = r - texel * ( sub * sub );
	side = texel / ( faceSize * faceSize );
	const uint t = texel - side * ( faceSize * faceSize );
	const uint y = t / faceSize;
	const uint x = t - y * faceSize;
	const uint sy = s / sub;
	const uint sx = s - sy * sub;
	fx = float( x ) + ( float( sx ) + 0.5 ) / float( sub );
	fy = float( y ) + ( float( sy ) + 0.5 ) / float( sub );
}

// ray r of a probe: its direction and its face
float3 RB_RayDirection( uint r, out uint side )
{
	float fx, fy;
	RB_RayFacePoint( r, side, fx, fy );
	return RB_FaceDirection( side, fx, fy, float( bc.batch.x ) );
}

// the ray's start distance: 0, or where it crosses the capture's near plane ( rayCompare )
float RB_RayTMin( float3 dir, uint side )
{
	if( bc.parms.x <= 0.0 )
	{
		return 0.0;
	}
	return bc.parms.x / max( dot( dir, RB_FaceAxis( side ) ), 1e-4 );
}

#ifdef RB_SCENE

// a vertex in world space ( 64 bytes ): the decoded idDrawVert, its frame as the interaction vertex stage forms it ( byte * 2 / 255 - 1,
// not normalised; the bitangent cross( n, t ) * w in the model's frame ), turned by the entity's axis
struct bakeVertex_t
{
	float4	posColor;		// xyz the position, w asfloat( the vertex colour, RGBA8 )
	float4	normalS;		// xyz the normal, w the texture coordinate s
	float4	tangentT;		// xyz the tangent, w t
	float4	bitangent;		// xyz the bitangent, w unused
};

struct bakeSurface_t
{
	uint4	lights;			// x first entry of t_LightList, y lights, z first interaction ( t_Inters ), w interactions ( RB_SURF_COUNT ) | RB_SURF_* flags
	uint4	extra;			// x the alpha test ( t_Alpha, RB_NO_INDEX = none ), y the light it spares ( suppressShadowInLightID, 0 = none ), z first unlit stage ( t_Stages ), w unlit stages
};

// one interaction of a surface: what the legacy pass draws for one bump / diffuse / specular group ( RenderInteractions' slow path )
struct bakeInter_t
{
	uint4	images;			// x bump, y diffuse, z specular ( texture table ), w RB_INTER_*
	float4	vertexColor;	// x modulate, y add ( RB_SetVertexColorParms ), zw unused
	float4	bumpS;			// the stages' texture matrices: s' = dot( float4( s, t, 0, 1 ), S )
	float4	bumpT;
	float4	diffuseS;
	float4	diffuseT;
	float4	specularS;
	float4	specularT;
	float4	diffuseColor;	// rgb the diffuse stage's colour clamped to 0..1 ( SetupInteractionStage ), without the light's
	float4	specularColor;
};

// the alpha test of a perforated surface: its first coverage stage that passes its condition ( FillDepthBufferGeneric )
struct bakeAlpha_t
{
	uint4	image;			// x the stage's image ( texture table ), y its sampler ( RB_StageSample ), zw unused
	float4	s;				// its texture matrix
	float4	t;
	float4	parms;			// x the alpha test's value, y the stage colour's alpha, z the image's larger side in texels
};


// bite 8: a material's unlit stage ( SL_AMBIENT, explicit texture coordinates ) as DrawShaderPasses draws it with the
// texture_color program, and the same record for an additive surface's stages and a blend light's stages
struct bakeStage_t
{
	uint4	image;			// x the stage's image, y its blend ( RB_BLEND_* source | destination << 4 | colour mask << 8 ), z its sampler, w the image's larger side
	float4	s;				// its texture matrix
	float4	t;
	float4	color;			// the stage's colour registers ( not clamped, as DrawShaderPasses sets them )
	float4	vertexColor;	// x modulate, y add
};

// the blend factors ( RenderWorld_lightgrid_rays.cpp R_RayBakeBlendCode )
#define RB_BLEND_ZERO					0
#define RB_BLEND_ONE					1
#define RB_BLEND_OTHER_COLOR			2		// the source side: the destination's colour; the destination side: the source's
#define RB_BLEND_ONE_MINUS_OTHER_COLOR	3
#define RB_BLEND_SRC_ALPHA				4
#define RB_BLEND_ONE_MINUS_SRC_ALPHA	5

#define RB_MASK_RED						1		// GLS_REDMASK ... : the channel is not written
#define RB_MASK_GREEN					2
#define RB_MASK_BLUE					4

float3 RB_BlendFactor( uint code, float3 other, float alpha )
{
	if( code == RB_BLEND_ONE )
	{
		return float3( 1.0, 1.0, 1.0 );
	}
	if( code == RB_BLEND_OTHER_COLOR )
	{
		return other;
	}
	if( code == RB_BLEND_ONE_MINUS_OTHER_COLOR )
	{
		return 1.0 - other;
	}
	if( code == RB_BLEND_SRC_ALPHA )
	{
		return alpha.xxx;
	}
	if( code == RB_BLEND_ONE_MINUS_SRC_ALPHA )
	{
		return ( 1.0 - alpha ).xxx;
	}
	return float3( 0.0, 0.0, 0.0 );
}

// dst blended with a stage's colour src ( linear, its alpha in .a ) by the stage's blend word
float3 RB_Blend( float3 dst, float4 src, uint blend )
{
	const float3 result = src.rgb * RB_BlendFactor( blend & 15, dst, src.a ) + dst * RB_BlendFactor( ( blend >> 4 ) & 15, src.rgb, src.a );
	const uint mask = ( blend >> 8 ) & 7;
	return float3( ( mask & RB_MASK_RED ) ? dst.r : result.r, ( mask & RB_MASK_GREEN ) ? dst.g : result.g, ( mask & RB_MASK_BLUE ) ? dst.b : result.b );
}

RaytracingAccelerationStructure	t_Scene		: register( t0 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<float4>		t_Probes	: register( t1 VK_DESCRIPTOR_SET( 0 ) );	// xyz the batch's probe origins
StructuredBuffer<float4>		t_Tris		: register( t3 VK_DESCRIPTOR_SET( 0 ) );	// xyz the triangle's unit normal ( its winding as built ), w asfloat( surface )
StructuredBuffer<bakeSurface_t>	t_Surfaces	: register( t4 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<uint4>			t_TriVerts	: register( t7 VK_DESCRIPTOR_SET( 0 ) );	// xyz the triangle's vertexes in t_Vertexes, in the model's order
StructuredBuffer<bakeVertex_t>	t_Vertexes	: register( t8 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<bakeAlpha_t>	t_Alpha		: register( t9 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<bakeStage_t>	t_Stages	: register( t12 VK_DESCRIPTOR_SET( 0 ) );	// bite 8
SamplerState					s_Material		: register( s0 VK_DESCRIPTOR_SET( 0 ) );	// the materials' sampler ( the interaction pass's: anisotropic, wrap )
SamplerState					s_LightBorder	: register( s1 VK_DESCRIPTOR_SET( 0 ) );	// black beyond the edge: the light images ( the interaction pass's s_Lighting, the blend light's ), images that clamp to zero
SamplerState					s_LinearClamp	: register( s2 VK_DESCRIPTOR_SET( 0 ) );	// images that clamp to their edge

Texture2D						t_Tex2D[]	: register( t0 VK_DESCRIPTOR_SET( 1 ) );	// every image the bake reads

float3 RB_Bary3( float2 bary )
{
	return float3( 1.0 - bary.x - bary.y, bary.x, bary.y );
}

float2 RB_StageUV( float2 st, float4 S, float4 T )
{
	return float2( dot( float4( st, 0.0, 1.0 ), S ), dot( float4( st, 0.0, 1.0 ), T ) );
}

// a stage's image through the sampler the capture binds for it ( its own address mode: 0 wrap, 1 zero beyond the edge,
// 2 the edge ), at a level ( lod >= 0 ) or by gradients
float4 RB_StageSample( uint image, uint samplerCode, float2 uv, float lod, float2 dx, float2 dy )
{
	if( samplerCode == 1 )
	{
		return ( lod >= 0.0 ) ? t_Tex2D[NonUniformResourceIndex( image )].SampleLevel( s_LightBorder, uv, lod ) : t_Tex2D[NonUniformResourceIndex( image )].SampleGrad( s_LightBorder, uv, dx, dy );
	}
	if( samplerCode == 2 )
	{
		return ( lod >= 0.0 ) ? t_Tex2D[NonUniformResourceIndex( image )].SampleLevel( s_LinearClamp, uv, lod ) : t_Tex2D[NonUniformResourceIndex( image )].SampleGrad( s_LinearClamp, uv, dx, dy );
	}
	return ( lod >= 0.0 ) ? t_Tex2D[NonUniformResourceIndex( image )].SampleLevel( s_Material, uv, lod ) : t_Tex2D[NonUniformResourceIndex( image )].SampleGrad( s_Material, uv, dx, dy );
}

// the alpha test of a candidate: false where its surface's coverage stage turns the point away. lodBias: the texel's footprint
// on the texture as a mip level ( a primary ray's; 0 for a shadow ray, which takes the map's base level )
bool RB_AlphaPasses( uint alphaIndex, uint tri, float2 bary, float footprint )
{
	if( alphaIndex == RB_NO_INDEX )
	{
		return true;
	}
	const bakeAlpha_t A = t_Alpha[alphaIndex];
	const uint3 vi = t_TriVerts[tri].xyz;
	const float3 b = RB_Bary3( bary );
	const bakeVertex_t v0 = t_Vertexes[vi.x];
	const bakeVertex_t v1 = t_Vertexes[vi.y];
	const bakeVertex_t v2 = t_Vertexes[vi.z];
	const float2 st = b.x * float2( v0.normalS.w, v0.tangentT.w ) + b.y * float2( v1.normalS.w, v1.tangentT.w ) + b.z * float2( v2.normalS.w, v2.tangentT.w );
	const float2 uv = RB_StageUV( st, A.s, A.t );
	float lod = 0.0;
	if( footprint > 0.0 )
	{
		// the footprint's size on the texture: world units a texel step x texels a world unit ( the triangle's own density )
		const float2 st0 = RB_StageUV( float2( v0.normalS.w, v0.tangentT.w ), A.s, A.t );
		const float2 st1 = RB_StageUV( float2( v1.normalS.w, v1.tangentT.w ), A.s, A.t );
		const float2 st2 = RB_StageUV( float2( v2.normalS.w, v2.tangentT.w ), A.s, A.t );
		const float worldArea = length( cross( v1.posColor.xyz - v0.posColor.xyz, v2.posColor.xyz - v0.posColor.xyz ) );
		const float uvArea = abs( ( st1.x - st0.x ) * ( st2.y - st0.y ) - ( st2.x - st0.x ) * ( st1.y - st0.y ) );
		const float texels = footprint * sqrt( uvArea / max( worldArea, 1e-12 ) ) * A.parms.z;
		lod = max( log2( max( texels, 1e-6 ) ), 0.0 );
	}
	const float alpha = RB_StageSample( A.image.x, A.image.y, uv, lod, float2( 0.0, 0.0 ), float2( 0.0, 0.0 ) ).a * A.parms.y;
	return alpha >= A.parms.x;
}

// bite 8: a stage's colour as texture_color.ps.hlsl forms it ( texture x vertex colour x the stage's colour, to linear ), the texture
// read at a mip level ( lod ) or by gradients ( lod < 0: duvdx, duvdy )
float4 RB_StageColor( bakeStage_t S, float2 st, float2 stDx, float2 stDy, float lod, float4 vcol )
{
	const float2 uv = RB_StageUV( st, S.s, S.t );
	const float4 tex = RB_StageSample( S.image.x, S.image.z, uv, lod, float2( dot( S.s.xy, stDx ), dot( S.t.xy, stDx ) ), float2( dot( S.s.xy, stDy ), dot( S.t.xy, stDy ) ) );
	return sRGBAToLinearRGBA( tex * ( vcol * S.vertexColor.x + S.vertexColor.y ) * S.color );
}

float4 RB_UnpackColor( float packed )
{
	const uint c = asuint( packed );
	return float4( c & 0xFF, ( c >> 8 ) & 0xFF, ( c >> 16 ) & 0xFF, ( c >> 24 ) & 0xFF ) * ( 1.0 / 255.0 );
}

// bite 8: what an additive surface's stages add where a ray crosses it ( footprint: the ray's texel there, as the alpha test's )
float3 RB_AdditiveColor( bakeSurface_t surf, uint tri, float2 bary, float footprint )
{
	const uint3 vi = t_TriVerts[tri].xyz;
	const float3 b = RB_Bary3( bary );
	const bakeVertex_t v0 = t_Vertexes[vi.x];
	const bakeVertex_t v1 = t_Vertexes[vi.y];
	const bakeVertex_t v2 = t_Vertexes[vi.z];
	const float2 st0 = float2( v0.normalS.w, v0.tangentT.w );
	const float2 st1 = float2( v1.normalS.w, v1.tangentT.w );
	const float2 st2 = float2( v2.normalS.w, v2.tangentT.w );
	const float2 st = b.x * st0 + b.y * st1 + b.z * st2;
	const float4 vcol = b.x * RB_UnpackColor( v0.posColor.w ) + b.y * RB_UnpackColor( v1.posColor.w ) + b.z * RB_UnpackColor( v2.posColor.w );
	const float worldArea = length( cross( v1.posColor.xyz - v0.posColor.xyz, v2.posColor.xyz - v0.posColor.xyz ) );
	const float uvArea = abs( ( st1.x - st0.x ) * ( st2.y - st0.y ) - ( st2.x - st0.x ) * ( st1.y - st0.y ) );
	const float stPerUnit = sqrt( uvArea / max( worldArea, 1e-12 ) );
	float3 sum = float3( 0.0, 0.0, 0.0 );
	const uint last = surf.extra.z + surf.extra.w;
	for( uint i = surf.extra.z; i < last; i++ )
	{
		const bakeStage_t S = t_Stages[i];
		const float scale = max( length( S.s.xy ), length( S.t.xy ) );
		const float lod = max( log2( max( footprint * stPerUnit * scale * float( S.image.w ), 1e-6 ) ), 0.0 );
		sum += RB_Blend( float3( 0.0, 0.0, 0.0 ), RB_StageColor( S, st, float2( 0.0, 0.0 ), float2( 0.0, 0.0 ), lod, vcol ), S.image.y );
	}
	return sum;
}

#endif // RB_SCENE
