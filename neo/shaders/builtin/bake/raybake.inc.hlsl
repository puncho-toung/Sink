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
#define RB_MASK_LEFTOUT		0x10	// part D: a translucent surface the bake does not draw ( RB-2: lit decals, glass ); only the census looks for it
#define RB_MASK_FILTER		0x20	// part E: a translucent surface of unlit stages that only multiply what lies below ( stain decals )
#define RB_MASK_PORTAL		0x40	// part G: a closed areaportal ( black ): the trace's portal query from distance 0
#define RB_MASK_WORLD		0x80	// review stage 2: a world surface ( an area model's ), opaque and one-sided: the trace's back-face query

#define RB_SHADE_STANDIN	0
#define RB_SHADE_DISTANCE	1
#define RB_SHADE_NOSHADOW	2
#define RB_SHADE_FULL		3		// part C: the shade program ( lightgrid_shade.cs, one PBR pass )
#define RB_SHADE_BOUNCE		4		// part D: a later bounce by the shortcut ( lightgrid_bounce.cs alone: the slope of the chain x the bounce term )

#define RB_EXTRA_LIGHTS_ONLY	1	// bc.extra.w: a light filter's pass ( WP-J29 ): the lights alone, no unlit stage, additive surface or fog colour adds
#define RB_EXTRA_BOUNCE_ADD		2	// bc.extra.w: lightgrid_bounce.cs adds its term to the shades' radiance ( rayNoShortcut, gate 3b's full re-trace )
#define RB_EXTRA_FILTERS		8	// bc.extra.w ( part E ): the trace looks for filter surfaces
#define RB_EXTRA_CENSUS			4	// bc.extra.w: the census ( RB_SHADE_DISTANCE ): the trace also looks for the translucent surfaces left out
#define RB_EXTRA_WORLD_BACK		16	// bc.extra.w ( review stage 2 ): a world back face met before the hit ends the ray black ( a miss )
#define RB_EXTRA_WORLD_BACK_ALL	32	// bc.extra.w ( review stage 2 ): of the probe's own area too ( rayWorldBackAll )
#define RB_SURF_AREA_SHIFT		22	// review stage 2: a world surface's area + 1 in lights.w bits 22 to 31 ( 0: none )
#define RB_HIT_LEFTOUT			0x40000000u	// the hit record's w: the ray crossed a left-out translucent surface ( census only )

#define RB_TRACE_CULL		1		// bc.mode.y: the primary rays cull back faces

#define RB_LIGHT_SHADOWS	1		// bakeLight_t flags
#define RB_LIGHT_PARALLEL	2
#define RB_LIGHT_AMBIENT	4
#define RB_LIGHT_BLEND		8		// bite 8: a blend light ( BlendLight ), applied after the unlit stages
#define RB_LIGHT_MATRIX		16		// bite 8: the record's planes carry the stage's texture matrix: the volume is volumeS, volumeT
#define RB_LIGHT_FOG		32		// part D: a fog light ( FogPass ): ext.x its entry in t_Fogs; drawn after the unlit stages, as a blend light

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
#define RB_COUNT_FILTER		6		// part E: filter surfaces crossed up to a hit
#define RB_COUNT_WORLDBACK	7		// review stage 2: primary rays ended black on a world back face
#define RB_COUNT_NONFINITE	8		// GPU cosine-bin projection: non-finite FP16 face texels scrubbed to 0
#define RB_COUNTERS			9

// review stage 2: the hit record's z, the hit's barycentrics as two 16-bit UNORMs ( u low, v high; was two halves )
uint RB_PackBarycentrics( float2 b )
{
	const uint2 q = uint2( round( saturate( b ) * 65535.0 ) );
	return q.x | ( q.y << 16 );
}

float2 RB_HitBarycentrics( uint z )
{
	return float2( z & 0xFFFF, z >> 16 ) * ( 1.0 / 65535.0 );
}

// bakeInter_t flags ( the interaction's .images.w ): RB_INTER_DIFFUSE_BLACK, RB_INTER_DIFFUSE_BC7, RB_INTER_SCALAR_METALLIC below ( bit 0, once the PBR
// flag, is retired: every interaction is drawn by the one PBR program )

// bakeSurface_t.lights.w: the interaction count in the low 16 bits, the surface's flags above ( the shades' early outs;
// bits 16 and 17, once the PBR / plain program flags, are retired )
#define RB_SURF_COUNT			0xFFFFu
#define RB_SURF_AMBIENT_LIGHT	( 1u << 18 )
#define RB_SURF_BLEND_LIGHT		( 1u << 19 )
#define RB_SURF_POLYGON_OFFSET	( 1u << 21 )	// part E: a filter surface with a polygon offset ( may lie a little behind the hit )
#define RB_SURF_TWO_SIDED		( 1u << 20 )	// part D: an unlit two-sided surface ( the census's front faces )
#define RB_INTER_DIFFUSE_BLACK	2				// part D: bakeInter_t.images.w: the ambient pass skips it ( lightgrid_bounce.cs )
#define RB_INTER_DIFFUSE_BC7	4				// bakeInter_t.images.w: the diffuse is BC7_SRGB ( hardware-linearized RGB: no YCoCg decode, no sRGBToLinearRGB )
#define RB_INTER_SCALAR_METALLIC 8				// WP-BC7-SLOTS: scalar metallic (or non-metallic specSlot 0) in ( images.w >> 8u ) & 255u

struct bakeConstants_t
{
	uint4	batch;		// x face size F, y sub-rays a texel side, z probes in the batch, w rays a probe ( 6 F F sub sub )
	uint4	mode;		// x shade ( RB_SHADE_* ), y trace flags ( RB_TRACE_* ), z lights, w texels a probe ( 6 F F )
	float4	parms;		// x near plane ( > 0: rayCompare ), y the shadow ray's start offset, z a sub-ray's angular step ( 2 / ( F sub ) ), w the bounce gain ( part D )
	uint4	extra;		// part D: x the BRDF table's image ( texture table ), y fog lights ( t_Fogs ), z asuint( r_aoMicroShadows ) ( the GTAO merge: WP-J9's strength in the shade ), w RB_EXTRA_* flags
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
	float3	pos;			// the position
	uint	color;			// the vertex colour, RGBA8 ( review stage 2, half B note 5: a uint, was a float bit pattern )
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
	float4	color;			// the stage's colour registers, clamped to 0..1 as GL_Color hands them on ( part F; part C took them unclamped )
	float4	vertexColor;	// x modulate, y add
	float4	cube;			// part F: a sky stage ( y & RB_STAGE_CUBE ): s.xyz, t.xyz and this are the rows from ( P - probe ) to the cube's direction
};

// part F: a sky stage ( TG_SKYBOX_CUBE, TG_WOBBLESKY_CUBE ): image.x its cube slot ( t_SkyCube0..3 ), image.z its sampler
// ( 0 the materials' anisotropic one, 2 linear clamp: the cube's own filter; a cube ignores the address mode )
#define RB_STAGE_CUBE					( 1u << 12 )
#define RB_STAGE_EMISSIVE				( 1u << 13 )	// WP-E4 ( Wave 2C ): emissive linear scale + specular mask in S.cube
#define RB_STAGE_LINEAR_COLOR			( 1u << 14 )	// WP-EMISSIVE (SFX-D2): S.color.rgb is physical linear HDR; decode tex & vc separately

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

// part D: RB_Blend's slope in dst, per channel. Every blend the bake takes is affine in dst ( RB_Blend = slope x dst + its
// value at dst 0 ): the source side's factor reads dst only as OTHER_COLOR ( src x dst ) or ONE_MINUS_OTHER_COLOR
// ( src x ( 1 - dst ) ), the destination side's factor reads only src. A later bounce's term and a light filter's lights
// go through the chain by this slope alone ( NOTES.md B.3 item 3 )
float3 RB_BlendSlope( float4 src, uint blend )
{
	const uint srcCode = blend & 15;
	float3 slope = RB_BlendFactor( ( blend >> 4 ) & 15, src.rgb, src.a );
	if( srcCode == RB_BLEND_OTHER_COLOR )
	{
		slope += src.rgb;
	}
	else if( srcCode == RB_BLEND_ONE_MINUS_OTHER_COLOR )
	{
		slope -= src.rgb;
	}
	const uint mask = ( blend >> 8 ) & 7;
	return float3( ( mask & RB_MASK_RED ) ? 1.0 : slope.r, ( mask & RB_MASK_GREEN ) ? 1.0 : slope.g, ( mask & RB_MASK_BLUE ) ? 1.0 : slope.b );
}

// part D: a fog light as FogPass draws it ( RenderBackend.cpp FogPass, fog.vs/ps.hlsl ): the fog image by the point's depth
// along the view's axis, the entering-plane image by the eye's and the point's distances from the fog plane, times the
// light's colour ( GL_Color: clamped ), to linear with its alpha; drawn with src alpha / one minus src alpha over the
// lit colour: on the light's surfaces inside its volume, and on the volume's far faces where they are nearer than the hit
struct bakeFog_t
{
	float4	planes[6];		// the light's volume ( baseLightProject: 0 <= s, t, r <= q ): inside where every dot( float4( P, 1 ), plane ) >= 0
	float4	fogPlane;		// the light's far plane, normalised ( vLight->fogPlane )
	float4	color;			// the stage's colour, clamped to 0..1 ( GL_Color )
	float4	parms;			// x a = -0.5 / the fog distance
	uint4	images;			// x the fog image, y its sampler code, z the entering image, w its sampler code
};

StructuredBuffer<bakeFog_t>		t_Fogs		: register( t16 VK_DESCRIPTOR_SET( 0 ) );

#define RB_FOG_SCALE	0.001
#define RB_FOG_ENTER	( ( 64.0 + 1.0 ) / ( 64.0 * 2.0 ) )		// RenderCommon.h FOG_ENTER ( FOG_ENTER_SIZE 64 )

// the ray's segment inside a fog volume: false if none ahead of the eye
bool RB_FogSegment( bakeFog_t F, float3 origin, float3 dir, out float tEnter, out float tExit )
{
	tEnter = -1e30;
	tExit = 1e30;
	[unroll]
	for( int i = 0; i < 6; i++ )
	{
		const float f0 = dot( F.planes[i].xyz, origin ) + F.planes[i].w;
		const float fd = dot( F.planes[i].xyz, dir );
		if( fd < 0.0 )
		{
			tExit = min( tExit, -f0 / fd );
		}
		else if( fd > 0.0 )
		{
			tEnter = max( tEnter, -f0 / fd );
		}
		else if( f0 < 0.0 )
		{
			tExit = -1e30;
		}
	}
	return tExit > max( tEnter, 0.0 );
}

bool RB_FogInside( bakeFog_t F, float3 P )
{
	bool inside = true;
	[unroll]
	for( int i = 0; i < 6; i++ )
	{
		inside = inside && ( dot( F.planes[i].xyz, P ) + F.planes[i].w >= 0.0 );
	}
	return inside;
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
SamplerState					s_ZeroAlpha		: register( s3 VK_DESCRIPTOR_SET( 0 ) );	// review stage 1 ( Neon N3 ): images that clamp to transparent black ( TR_CLAMP_TO_ZERO_ALPHA )

Texture2D						t_Tex2D[]	: register( t0 VK_DESCRIPTOR_SET( 1 ) );	// every image the bake reads

// part F: the sky stages' cube images ( RenderWorld_lightgrid_rays.cpp RB_CUBE_FIRST_SLOT, RB_CUBE_SLOTS )
TextureCube						t_SkyCube0	: register( t17 VK_DESCRIPTOR_SET( 0 ) );
TextureCube						t_SkyCube1	: register( t18 VK_DESCRIPTOR_SET( 0 ) );
TextureCube						t_SkyCube2	: register( t19 VK_DESCRIPTOR_SET( 0 ) );
TextureCube						t_SkyCube3	: register( t20 VK_DESCRIPTOR_SET( 0 ) );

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
	if( samplerCode == 3 )
	{
		return ( lod >= 0.0 ) ? t_Tex2D[NonUniformResourceIndex( image )].SampleLevel( s_ZeroAlpha, uv, lod ) : t_Tex2D[NonUniformResourceIndex( image )].SampleGrad( s_ZeroAlpha, uv, dx, dy );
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
		const float worldArea = length( cross( v1.pos - v0.pos, v2.pos - v0.pos ) );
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
	const float2 duvdx = float2( dot( S.s.xy, stDx ), dot( S.t.xy, stDx ) );
	const float2 duvdy = float2( dot( S.s.xy, stDy ), dot( S.t.xy, stDy ) );
	const float4 tex = RB_StageSample( S.image.x, S.image.z, uv, lod, duvdx, duvdy );
	const float4 vc = vcol * S.vertexColor.x + S.vertexColor.y;
	float4 c;
	if( ( S.image.y & RB_STAGE_LINEAR_COLOR ) != 0u )
	{
		c = float4( sRGBToLinearRGB( tex.rgb ) * sRGBToLinearRGB( vc.rgb ) * S.color.rgb, saturate( tex.a * vc.a * S.color.a ) );
	}
	else
	{
		c = sRGBAToLinearRGBA( tex * vc * S.color );
	}
	if( ( S.image.y & RB_STAGE_EMISSIVE ) != 0u )
	{
		float mask = 1.0;
		const float maskStrength = S.cube.y;
		const uint meta = asuint( S.cube.w );
		const uint maskMode = meta & 0xFu;
		if( maskStrength > 0.0 && maskMode != 0u )
		{
			const uint specImg = asuint( S.cube.z );
			const uint specSampler = meta >> 4;
			const float3 specSample = RB_StageSample( specImg, specSampler, uv, lod, duvdx, duvdy ).rgb;
			if( maskMode == 1u )
			{
				mask = 1.0 - specSample.r;
			}
			else if( maskMode == 2u )
			{
				mask = specSample.r;
			}
			else
			{
				mask = dot( specSample, float3( 0.2126, 0.7152, 0.0722 ) );
			}
		}
		c.rgb *= S.cube.x * lerp( 1.0, mask, maskStrength );
	}
	return c;
}

// part F: a sky stage's colour as skybox.ps / wobblesky.ps form it: the cube along the texcoord, to linear ( clamped, the
// alpha too ), THEN times the colour ( sky box: rpColor, the vertex colour parms ( 0, 1 ); wobble sky: the vertex colour by
// the stage's parms, colour 1 ). The capture's texcoord is P - the probe ( its view origin ) and its pixel derivatives that
// vector's change on the surface's plane; a cube's direction and its projected derivatives do not change when the vector is
// scaled or moved along itself, so the ray's own unnormalised direction ( toHit ) and its change across one sub-ray
// ( dPdx, dPdy ) give the same lookup without the hit's distance or plane ( Neon F2: no 0 / 0 at t = 0, no grazing blow-up );
// the rows turn them into the cube's frame
float4 RB_SkyStageColor( bakeStage_t S, float3 toHit, float3 dPdx, float3 dPdy, float4 vcol )
{
	const float3 dir = float3( dot( S.s.xyz, toHit ), dot( S.t.xyz, toHit ), dot( S.cube.xyz, toHit ) );
	const float3 ddx = float3( dot( S.s.xyz, dPdx ), dot( S.t.xyz, dPdx ), dot( S.cube.xyz, dPdx ) );
	const float3 ddy = float3( dot( S.s.xyz, dPdy ), dot( S.t.xyz, dPdy ), dot( S.cube.xyz, dPdy ) );
	float4 tex;
	if( S.image.z == 2 )
	{
		if( S.image.x == 0 )
		{
			tex = t_SkyCube0.SampleGrad( s_LinearClamp, dir, ddx, ddy );
		}
		else if( S.image.x == 1 )
		{
			tex = t_SkyCube1.SampleGrad( s_LinearClamp, dir, ddx, ddy );
		}
		else if( S.image.x == 2 )
		{
			tex = t_SkyCube2.SampleGrad( s_LinearClamp, dir, ddx, ddy );
		}
		else
		{
			tex = t_SkyCube3.SampleGrad( s_LinearClamp, dir, ddx, ddy );
		}
	}
	else
	{
		if( S.image.x == 0 )
		{
			tex = t_SkyCube0.SampleGrad( s_Material, dir, ddx, ddy );
		}
		else if( S.image.x == 1 )
		{
			tex = t_SkyCube1.SampleGrad( s_Material, dir, ddx, ddy );
		}
		else if( S.image.x == 2 )
		{
			tex = t_SkyCube2.SampleGrad( s_Material, dir, ddx, ddy );
		}
		else
		{
			tex = t_SkyCube3.SampleGrad( s_Material, dir, ddx, ddy );
		}
	}
	return sRGBAToLinearRGBA( tex ) * ( ( vcol * S.vertexColor.x + S.vertexColor.y ) * S.color );
}

// part F: an unlit stage of a hit surface ( the shades' and the bounce's loop ): a sky stage by its cube, the rest by RB_StageColor
float4 RB_HitStageColor( bakeStage_t S, float2 st, float2 stDx, float2 stDy, float4 vcol, float3 toHit, float3 dPdx, float3 dPdy )
{
	if( ( S.image.y & RB_STAGE_CUBE ) != 0 )
	{
		return RB_SkyStageColor( S, toHit, dPdx, dPdy, vcol );
	}
	return RB_StageColor( S, st, stDx, stDy, -1.0, vcol );
}

float4 RB_UnpackColor( uint c )		// review stage 2 ( half B, note 5 ): a uint, never a float bit pattern
{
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
	const float4 vcol = b.x * RB_UnpackColor( v0.color ) + b.y * RB_UnpackColor( v1.color ) + b.z * RB_UnpackColor( v2.color );
	const float worldArea = length( cross( v1.pos - v0.pos, v2.pos - v0.pos ) );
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

// part E: what a filter surface ( a stain decal ) does to the colour below where a ray crosses it: the product of its stages'
// slopes ( every stage adds src x 0 or src x dst, so its value at dst 0 is 0 and the stage is slope x dst ). Footprint as the
// additive surfaces'
float3 RB_FilterSlope( bakeSurface_t surf, uint tri, float2 bary, float footprint )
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
	const float4 vcol = b.x * RB_UnpackColor( v0.color ) + b.y * RB_UnpackColor( v1.color ) + b.z * RB_UnpackColor( v2.color );
	const float worldArea = length( cross( v1.pos - v0.pos, v2.pos - v0.pos ) );
	const float uvArea = abs( ( st1.x - st0.x ) * ( st2.y - st0.y ) - ( st2.x - st0.x ) * ( st1.y - st0.y ) );
	const float stPerUnit = sqrt( uvArea / max( worldArea, 1e-12 ) );
	float3 slope = float3( 1.0, 1.0, 1.0 );
	const uint last = surf.extra.z + surf.extra.w;
	for( uint i = surf.extra.z; i < last; i++ )
	{
		const bakeStage_t S = t_Stages[i];
		const float scale = max( length( S.s.xy ), length( S.t.xy ) );
		const float lod = max( log2( max( footprint * stPerUnit * scale * float( S.image.w ), 1e-6 ) ), 0.0 );
		slope *= RB_BlendSlope( RB_StageColor( S, st, float2( 0.0, 0.0 ), float2( 0.0, 0.0 ), lod, vcol ), S.image.y );
	}
	return slope;
}

// part D: a fog light's colour at P as the capture's view from eye along its face's axis draws it ( linear, alpha the blend's )
float4 RB_FogColor( bakeFog_t F, float3 eye, float3 axis, float3 P )
{
	// S-0 = a x the view-space z ( -depth along the face's axis ) + 0.5, T-0 = 0.5; S-1 by the eye, T-1 by the point
	const float depth = dot( P - eye, axis );
	const float2 uv0 = float2( F.parms.x * -depth + 0.5, 0.5 );
	const float2 uv1 = float2( RB_FOG_SCALE * ( dot( F.fogPlane.xyz, eye ) + F.fogPlane.w ) + RB_FOG_ENTER, RB_FOG_SCALE * ( dot( F.fogPlane.xyz, P ) + F.fogPlane.w ) + RB_FOG_ENTER );
	const float2 noGrad = float2( 0.0, 0.0 );
	const float4 c = RB_StageSample( F.images.x, F.images.y, uv0, 0.0, noGrad, noGrad ) * RB_StageSample( F.images.z, F.images.w, uv1, 0.0, noGrad, noGrad ) * F.color;
	return sRGBAToLinearRGBA( c );
}

// part D: what the fog volumes' far faces do to every ray ( FogPass's zeroOneCube, back-sided, depth less ): each volume whose
// exit lies ahead of the eye and nearer than the hit ( tHit, 1e30 for a miss ) blends its colour there. Returns the slope
// in the colour below and adds the constant to *add
float3 RB_FogVolumes( float3 eye, float3 dir, float3 axis, float tHit, inout float3 add )
{
	float3 slope = float3( 1.0, 1.0, 1.0 );
	const uint numFogs = bc.extra.y;
	for( uint f = 0; f < numFogs; f++ )
	{
		const bakeFog_t F = t_Fogs[f];
		float tEnter, tExit;
		if( RB_FogSegment( F, eye, dir, tEnter, tExit ) && tExit < tHit )
		{
			const float4 c = RB_FogColor( F, eye, axis, eye + dir * tExit );
			add = add * ( 1.0 - c.a ) + c.rgb * c.a;
			slope *= ( 1.0 - c.a );
		}
	}
	return slope;
}

#endif // RB_SCENE
