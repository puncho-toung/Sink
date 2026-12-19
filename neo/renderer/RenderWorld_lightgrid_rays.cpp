/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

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

/*
TRACK J ( WP-J33 ): the light grid by rays, the ray source ( lanes/j/J33/NOTES.md, design raybake-2026-11-28 section 2.2-2.5 ).

The scene ( bite 5 ): every static model of the loaded world, area models, brush entities and func_statics as they
stand, goes into acceleration structures from the models' CPU copies, in buffers of the bake's own ( the vertex
cache's buffers cannot be build inputs ), transformed into world space here: NVRHI's per-geometry transform is broken
on Vulkan at the pinned commit, and an instance transform would buy nothing for models placed once. The triangles are
sorted into categories by what a ray must do with them, each one bottom-level structure and one instance of the
top-level structure: visible opaque, visible alpha-tested ( non-opaque ), additive ( non-opaque ), invisible; each with
or without shadow casting, each culled by the ray's back-face flag or, for unlit two-sided materials, never.
GetCullType() after the parse decides: a lit two-sided material is front-sided by then and its model holds reversed
copies of its triangles; back-sided triangles are turned round here, as are those of a mirrored entity. An instance's
custom index is its first triangle in the bake's triangle table, so InstanceID + PrimitiveIndex names the triangle.

The trace ( bite 6 ): a batch of probes in three dispatches on a command list of the bake's own ( trace, shade,
resolve; shaders/builtin/bake/ ), the faces copied back and turned into the RGB16F faces the light-grid job reads.

The shade ( part C, bite 7 ): lightgrid_shade.cs ( unified PBR ), LL_EvaluateRecord at each hit for every
light of the hit surface's list. The CPU side gives it: a view light and its record for every light of the world at the
bake's scale ( R_BakeViewLight, R_LightListBakeRecord: no view, no culling ); every surface's interactions as the legacy
pass's slow path groups its stages, with the registers of the bake's time; each vertex's attributes in world space; the
alpha test of perforated surfaces; and every image those name in one descriptor table ( the engine's images, loaded at
the map's load, held by the image manager: the table holds no reference ).

Lifetime: everything here is made by R_RayBakeBuildScene and the first trace, and given back by R_RayBakeRelease,
which R_BakeEnd calls whether the bake ended, failed or was never started. NVRHI's descriptor sets keep their
resources alive; the bake releases the sets first, then the pipelines and layouts, the structures and the buffers,
after the device is idle and its garbage is collected, and prints what any other holder still referenced ( 0 ).
*/

#include "precompiled.h"
#pragma hdrstop

#include "RenderCommon.h"
#include "RenderWorld_lightgrid_rays.h"

#include <sys/DeviceManager.h>
#include <nvrhi/utils.h>
extern DeviceManager* deviceManager;

// part C: the bake's view lights and records ( tr_frontend_addlights.cpp, tr_frontend_lightlists.cpp, TRACK J blocks )
void R_LightListBakeRecord( const viewLight_t* vLight, float lightScale, recordLight_t& rec );
void RB_GetShaderTextureMatrix( const float* shaderRegisters, const textureStage_t* texture, float matrix[16] );
void RB_BakeTextureMatrixIntoTexgen( idPlane lightProject[3], const float* textureMatrix );
extern idCVar r_skipInteractionFastPath;
extern idCVar r_rayTracing;
extern idCVar r_bakeRayTracing;
extern idCVar r_forceShadowMapsOnAlphaTestedSurfaces;
extern idCVar r_lodMaterialDistance;
extern idCVar r_useAreasConnectedForShadowCulling;		// review stage 2: R_AddSingleLight's closed-door cull
extern idCVar r_aoMicroShadows;		// WP-J9 at the GTAO merge ( RenderBackend.cpp ): the shade's microshadow strength
extern idCVar r_bakeRayTestFail;		// part F: test-only abort hook on bounce N's second batch

#if defined( __linux__ )
	#include <dirent.h>
#endif

// the instance masks and categories ( shaders/builtin/bake/raybake.inc.hlsl RB_MASK_* )
static const uint32 RB_MASK_OPAQUE		= 0x01;
static const uint32 RB_MASK_ALPHA		= 0x02;
static const uint32 RB_MASK_ADDITIVE	= 0x04;
static const uint32 RB_MASK_CASTER		= 0x08;
static const uint32 RB_MASK_LEFTOUT	= 0x10;	// part D: a translucent surface left out ( RB-2 ); only the census looks for it
static const uint32 RB_MASK_FILTER	= 0x20;	// part E: a translucent surface whose stages only multiply what lies below ( stain decals )
static const uint32 RB_MASK_PORTAL	= 0x40;	// part G: closed areaportals ( the trace's portal query alone )
static const uint32 RB_MASK_WORLD	= 0x80;	// review stage 2: a world surface ( an area model's ) drawn opaque and one-sided: the trace's back-face query

enum rbVisibility_t
{
	RB_VIS_NONE,		// not drawn: a shadow caster only
	RB_VIS_OPAQUE,
	RB_VIS_ALPHA,
	RB_VIS_ADDITIVE,
	RB_VIS_LEFTOUT,		// part D: a translucent surface the bake does not draw ( lit decals, glass ): the census's decal count only
	RB_VIS_FILTER,		// part E: a translucent surface of unlit multiplying stages only: drawn over the hit by the trace's filter query
	RB_VIS_PORTAL,		// part G: a closed areaportal's winding: black, met by the trace's portal query from distance 0 only
	RB_VIS_COUNT
};

// category = ( ( visibility * 2 + caster ) * 2 + twoSided ) * 2 + spares; "spares": a caster that spares a light
// ( suppressShadowInLightID ) is a non-opaque instance, so a shadow ray's candidate loop can pass it for that light
// review stage 2: and the world's surfaces ( the area models' ) in a second run of the same categories above RB_BASE_CATEGORIES
static const int RB_BASE_CATEGORIES = RB_VIS_COUNT * 2 * 2 * 2;
static const int RB_CATEGORIES = RB_BASE_CATEGORIES * 2;

// Doom's front faces against Vulkan's: measured on the rig. With the instances' default ( clockwise in front ) and no culling,
// 3.0 % of a sealed fixture's hits were front faces ( rayInfo, jd_lamps, 2026-12-02 ): Doom's front faces are counterclockwise here
static const bool RB_FRONT_COUNTERCLOCKWISE = true;

static const int RB_LIGHT_SHADOWS	= 1;
static const int RB_LIGHT_PARALLEL	= 2;
static const int RB_LIGHT_AMBIENT	= 4;

static const int RB_COUNTERS		= 9;
static const int RB_COUNT_PRIMARY	= 0;
static const int RB_COUNT_ADDITIVE	= 1;
static const int RB_COUNT_HITS		= 2;
static const int RB_COUNT_FRONT		= 3;
static const int RB_COUNT_SHADOW	= 4;
static const int RB_COUNT_ALPHA		= 5;
static const int RB_COUNT_FILTER	= 6;		// part E: filter surfaces the rays crossed before their hits
static const int RB_COUNT_WORLDBACK	= 7;		// review stage 2: primary rays whose first world surface was a back face ( black )
static const int RB_COUNT_NONFINITE	= 8;		// GPU cosine-bin projection: non-finite FP16 face texels scrubbed to 0

static const uint32 RB_NO_INDEX		= 0xFFFFFFFFu;

// the surface's flags, above its 16 bits of interaction count ( raybake.inc.hlsl RB_SURF_*: the shades' early outs )
static const uint32 RB_SURF_AMBIENT_LIGHT	= 1 << 18;
static const uint32 RB_SURF_BLEND_LIGHT		= 1 << 19;
static const uint32 RB_SURF_TWO_SIDED		= 1 << 20;
static const int RB_SURF_AREA_SHIFT			= 22;		// review stage 2: a world surface's area + 1 in bits 22 to 31
static const int RB_SURF_AREA_MAX			= 1022;
static const uint32 RB_SURF_POLYGON_OFFSET	= 1 << 21;	// part E: a filter surface drawn with a polygon offset: it may lie a little behind the hit	// part D ( Neon D6 ): an unlit two-sided surface; its far side is no back face to the census

// bite 8: the bake light's kinds beyond the shadow, parallel and ambient bits ( raybake.inc.hlsl RB_LIGHT_* )
static const int RB_LIGHT_BLEND		= 8;
static const int RB_LIGHT_MATRIX	= 16;	// the record's planes S and T carry a texture matrix: the volume is volumeS, volumeT
static const int RB_LIGHT_FOG		= 32;	// part D: a fog light ( ext.x its entry in t_Fogs )

// part D: an interaction the ambient pass does not draw ( its diffuse black; a grid capture's specular is 0 ): bakeInter_t.images.w
static const uint32 RB_INTER_DIFFUSE_BLACK	= 2;
static const uint32 RB_INTER_DIFFUSE_BC7	= 4;	// the diffuse is BC7_SRGB: hardware-linearized RGB, no YCoCg decode / sRGB conversion
// WP-BC7-SLOTS ( Stage 2 ): the material's RMAO.g is not metalness ( `metallic` keyword or specSlot sheen / sss / clearcoat ):
// metal is the 8-bit scalar in bits 8..15 of the same word ( ( images.w >> 8 ) & 255 ) / 255 ( bits 3 and 8..15 were free )
static const uint32 RB_INTER_SCALAR_METALLIC	= 8u;

// part D: bakeConstants_t.extra.w ( raybake.inc.hlsl RB_EXTRA_* )
static const uint32 RB_EXTRA_LIGHTS_ONLY	= 1;
static const uint32 RB_EXTRA_BOUNCE_ADD		= 2;
static const uint32 RB_EXTRA_CENSUS			= 4;
static const uint32 RB_EXTRA_FILTERS		= 8;	// part E: the trace looks for filter surfaces ( the scene has some, and the shade reads them )
static const uint32 RB_EXTRA_WORLD_BACK		= 16;	// review stage 2: a world back face met before the hit ends the ray black ( false: raySeeWorldBackFaces )
static const uint32 RB_EXTRA_WORLD_BACK_ALL	= 32;	// review stage 2: of the probe's own area too ( rayWorldBackAll )

// bite 8: the blend factors of a stage ( raybake.inc.hlsl RB_BLEND_* ) and the colour mask bits
static const int RB_BLEND_ZERO					= 0;
static const int RB_BLEND_ONE					= 1;
static const int RB_BLEND_OTHER_COLOR			= 2;
static const int RB_BLEND_ONE_MINUS_OTHER_COLOR	= 3;
static const int RB_BLEND_SRC_ALPHA				= 4;
static const int RB_BLEND_ONE_MINUS_SRC_ALPHA	= 5;

// part F: a stage's blend word with this bit is a sky stage ( raybake.inc.hlsl RB_STAGE_CUBE ): its image is a cube slot of
// set 0 ( t17 on, RB_CUBE_SLOTS of them ), its colour formed as skybox.ps / wobblesky.ps form it
static const uint32 RB_STAGE_CUBE		= 1 << 12;
static const uint32 RB_STAGE_EMISSIVE	= 1 << 13;	// WP-E4 ( Wave 2C ): emissive linear scale + specular mask in rs.cube
static const int RB_CUBE_SLOTS		= 4;
static const int RB_CUBE_FIRST_SLOT	= 17;
static const uint32 RB_CUBE_SAMPLER_ANISO	= 0;	// the cube's own sampler: TF_DEFAULT ( the materials' anisotropic sampler; a cube ignores wrap )
static const uint32 RB_CUBE_SAMPLER_LINEAR	= 2;	// TF_LINEAR and the rest ( linear clamp )

// the descriptor table's size: images a bake may name ( the table grows to the scene's count, this is its first size )
static const uint32 RB_TABLE_FIRST	= 1024;

// a batch holds at most this many rays ( the hit, radiance and additive buffers are 64 bytes a ray total );
// scaled dynamically from live available GPU memory via R_RayBakeMaxRays()
static const uint64 RB_BATCH_MAX_RAYS_FALLBACK	= 4 * 1024 * 1024;
static const int RB_BATCH_MAX_PROBES			= 128;
static const int RB_MAX_CHUNK_BATCHES			= 16;
static const int RB_TILE_HALFS_PER_PROBE		= LIGHTGRID_IRRADIANCE_SIZE * LIGHTGRID_IRRADIANCE_SIZE * 3;
static const int RB_TILE_UINTS_PER_PROBE		= RB_TILE_HALFS_PER_PROBE / 2;

// the constants of shaders/builtin/bake/raybake.inc.hlsl bakeConstants_t
struct rbConstants_t
{
	uint32	batch[4];
	uint32	mode[4];
	float	parms[4];		// x near plane, y the shadow ray's start offset, z a sub-ray's angular step, w the bounce gain ( part D )
	uint32	extra[4];		// part D: x the BRDF table's image, y fog lights, z the AO microshadow's strength as float bits ( WP-J9, the GTAO merge ), w RB_EXTRA_* flags
};

// the constants of lightgrid_bin.cs.hlsl and lightgrid_tile.cs.hlsl (64 B)
struct rbProjectConstants_t
{
	uint32	dims[4];		// x numProbes, y texelsPerProbe, z tileOutBase (chunk-local), w bounce0Base (pass-global)
	uint32	flags[4];		// x bounce0Mode, y applyDirGain, z numBins (6144), w tileTexels (256)
	float	parms[4];		// x lowest, y dirGain, z validFloor, w 0
	uint32	pad[4];
};
compile_time_assert( sizeof( rbProjectConstants_t ) == 64 );

// bakeFog_t ( part D ): a fog light as FogPass draws it
struct rbFog_t
{
	idVec4	planes[6];		// the volume: inside where every plane's dot( P, 1 ) >= 0
	idVec4	fogPlane;
	idVec4	color;			// clamped to 0..1 ( GL_Color )
	idVec4	parms;			// x a = -0.5 / the fog distance
	uint32	images[4];		// x the fog image, y its sampler code, z the entering image, w its sampler code
};

// bakeGridArea_t ( part D, lightgrid_bounce.cs ): an area's grid as the ambient pass's parameters give it
struct rbGridArea_t
{
	idVec4	origin;
	idVec4	size;
	idVec4	bounds;
	idVec4	tile;
	idVec4	texSize;
	uint32	image[4];		// x the atlas ( texture table ), y 1 = valid
};

// bakeLight_t
struct rbLight_t
{
	idVec4	originFlags;
	idVec4	boundsMin;
	idVec4	boundsMax;
	idVec4	color;
	uint32	ext[4];		// x the projection image, y the falloff image, z the light's lightId, w a blend light's blend word
	idVec4	volumeS;	// bite 8: the planes S and T without the stage's texture matrix: the light's volume ( RB_LIGHT_MATRIX )
	idVec4	volumeT;
};

// bakeSurface_t
struct rbSurface_t
{
	uint32	firstLight;
	uint32	numLights;
	uint32	firstInter;
	uint32	numInter;
	uint32	alpha;		// t_Alpha, RB_NO_INDEX = none
	uint32	spares;		// the light this surface's entity does not shadow ( suppressShadowInLightID ), 0 = none
	uint32	firstStage;	// bite 8: its unlit stages ( t_Stages )
	uint32	numStage;
};

// Cached invariant surface metadata for fast light-filter switching (R_RayBakeSetLightFilter)
struct rbCachedSurf_t
{
	rbSurface_t	baseSurf;			// firstLight=0, numLights=0, numInter stripped of RB_SURF_BLEND_LIGHT | RB_SURF_AMBIENT_LIGHT
	idBounds	bounds;
	int			spectrum;
	bool		canReceiveLight;
};

// Cached per-record fog / blend light (invariant across light sets)
struct rbCachedModLight_t
{
	int				lightDefIndex;
	rbLight_t		light;
	recordLight_t	record;
	idBounds		bounds;
	int				spectrum;
	bool			isFogOrBlend;
	bool			isAmbient;
	int				areaOffset;
	int				areaCount;
};

// bakeStage_t ( bite 8 ): an unlit stage, an additive surface's stage or a blend light's
struct rbStage_t
{
	uint32	image[4];	// x the image, y the blend word ( source | destination << 4 | mask << 8 )
	idVec4	s;
	idVec4	t;
	idVec4	color;
	idVec4	vertexColor;
	idVec4	cube;		// part F: a sky stage ( RB_STAGE_CUBE ): s, t and this are the rows of the matrix from ( P - probe ) to the cube's direction
};

// bakeVertex_t ( world space )
struct rbVertex_t
{
	idVec4	posColor;
	idVec4	normalS;
	idVec4	tangentT;
	idVec4	bitangent;
};

// bakeInter_t
struct rbInter_t
{
	uint32	images[4];
	idVec4	vertexColor;
	idVec4	bumpS;
	idVec4	bumpT;
	idVec4	diffuseS;
	idVec4	diffuseT;
	idVec4	specularS;
	idVec4	specularT;
	idVec4	diffuseColor;
	idVec4	specularColor;
};

// bakeAlpha_t
struct rbAlpha_t
{
	uint32	image[4];
	idVec4	s;
	idVec4	t;
	idVec4	parms;
};

struct rbCategory_t
{
	idList<idVec3, TAG_RENDER>		verts;
	idList<rbVertex_t, TAG_RENDER>	attribs;	// part C: the same vertexes' attributes
	idList<uint32, TAG_RENDER>		indexes;
	idList<idVec4, TAG_RENDER>		tris;		// normal, surface
	uint64							vertexOffset;
	uint64							indexOffset;
	uint32							firstTri;
};

struct rbStats_t
{
	int		entities;
	int		staticEntities;
	int		dynamicEntities;
	int		viewOnlyEntities;
	int		surfaces;
	int		surfacesKept;
	int		surfacesDeform;
	int		surfacesPost;
	int		surfacesTranslucent;
	int		surfacesFilter;		// part E: drawn by the filter query ( RB_VIS_FILTER ); with rayNoFilter counted as translucent
	int		surfacesNoCpuCopy;
	int		surfacesConditionedOff;	// review stage 1 ( Neon N4 ): opaque or perforated with every stage conditioned off ( drawn as nothing, cast only )
	int		surfacesLod;
	int		surfacesNotDrawn;
	int		byVisibility[RB_VIS_COUNT];
	int		casterSurfaces;
	int		twoSidedSurfaces;
	int		backSidedSurfaces;
	int		mirroredEntities;
	int		lights;
	int		lightsShadowing;
	int		lightsFogBlend;
	int		lightsParallel;
	int		lightsAmbient;
	int		lightListEntries;
	int		lightsRecorded;			// part C: records made ( a light of several stages makes one a stage, bite 8 )
	int		lightsDropped;			// no stage adds light ( R_AddSingleLight's rule )
	int		lightsLater;			// lights the forward records cannot express: bite 8's
	int		interactions;
	int		surfacesAlpha;
	int		surfacesAlphaMulti;		// more than one alpha-tested stage: the first that passes its condition is taken
	int		surfacesSpare;
	int		surfacesAniso;			// anisotropic materials: the capture draws them in the _ext set, the bake in _def
	int		images;
	int		imagesNotLoaded;
	int		imagesRefused;			// not a loaded plain 2D texture: the fallback taken
	int		lightsFog;				// bite 8: fog lights ( part D: drawn, FogPass's form )
	int		lightsFiltered;			// part D: lights the light filter left out
	int		lightsBlend;
	int		lightStageRecords;		// records of a light's second and later stages
	int		lightMatrixRecords;		// records whose planes carry a light stage's texture matrix
	int		stagesUnlit;			// unlit stages drawn
	int		stagesOtherTexgen;		// unlit stages with a texgen the bake does not draw ( sky box, wobble sky, reflection cubes, screen )
	int		stagesProgram;			// unlit stages with a program of their own ( newStage ): not drawn
	int		stagesBlendUnknown;		// unlit stages whose blend the bake does not take ( destination alpha ... ): not drawn
	int		stagesSky;				// part F: sky box and wobble sky stages drawn
	int		stagesSkyLeftOut;		// part F: sky stages left out ( rayNoSky, an additive or filter surface's, a fifth cube image, not a loaded cube )
	int		closedPortals;			// part G: closed areaportals drawn as black windings
	int		lightAreasCutOff;		// review stage 2: a light's areas a closed portal cuts off from its centre ( never lit by it )
	int		worldBackSurfaces;		// review stage 2: world surfaces in the back-face query ( opaque, one-sided )
	int64	triangles;
	int64	vertexes;
};

struct rayBakeState_t
{
	bool							built;
	bool							cmdOpen;
	bool							noteMemory;
	nvrhi::CommandListHandle		cmd;

	// the scene
	nvrhi::BufferHandle				vertexBuffer;
	nvrhi::BufferHandle				indexBuffer;
	nvrhi::BufferHandle				triBuffer;
	nvrhi::BufferHandle				surfaceBuffer;
	nvrhi::BufferHandle				lightListBuffer;
	nvrhi::BufferHandle				lightBuffer;
	nvrhi::BufferHandle				triVertBuffer;		// part C
	nvrhi::BufferHandle				vertexAttribBuffer;
	nvrhi::BufferHandle				interBuffer;
	nvrhi::BufferHandle				alphaBuffer;
	nvrhi::BufferHandle				recordBuffer;
	nvrhi::BufferHandle				stageBuffer;		// bite 8
	int								lightListCapacity;	// grow-only element capacities for R_RayBakeSetLightFilter
	int								lightCapacity;
	int								recordCapacity;
	idList<rbCachedSurf_t, TAG_RENDER>		cachedSurfs;
	idList<rbCachedModLight_t, TAG_RENDER>	cachedModLights;
	idList<int, TAG_RENDER>					cachedModLightAreas;
	idList<idImage*, TAG_RENDER>	images;				// the texture table's entries ( the image manager's; not held )
	idList<nvrhi::ITexture*, TAG_RENDER>	tableSlotTex;	// currently bound texture per bounce-atlas slot in rb.table
	idList<const idMaterial*, TAG_RENDER>	leftOutMaterials;	// the translucent surfaces the scene leaves out, by material ( rayInfo's census )
	idList<int, TAG_RENDER>			leftOutCounts;
	nvrhi::rt::AccelStructHandle	blas[RB_CATEGORIES];
	nvrhi::rt::AccelStructHandle	tlas;
	int								numInstances;
	uint64							sceneBytes;			// the GPU's memory requirements of the above
	uint64							accelBytes;			// of which the acceleration structures

	// the programs: the trace and every shade share one layout ( set 0 ) and the texture table ( set 1 )
	nvrhi::BindingLayoutHandle		sceneLayout;
	nvrhi::BindingLayoutHandle		tableLayout;
	nvrhi::DescriptorTableHandle	table;
	nvrhi::BindingLayoutHandle		resolveLayout;
	nvrhi::BindingLayoutHandle		binLayout;
	nvrhi::BindingLayoutHandle		tileLayout;
	nvrhi::ComputePipelineHandle	tracePipeline;
	nvrhi::ComputePipelineHandle	standinPipeline;
	nvrhi::ComputePipelineHandle	shadePipeline;
	nvrhi::ComputePipelineHandle	resolvePipeline;
	nvrhi::ComputePipelineHandle	bouncePipeline;		// part D: lightgrid_bounce.cs
	nvrhi::ComputePipelineHandle	binPipeline;		// GPU cosine-bin accumulation
	nvrhi::ComputePipelineHandle	tilePipeline;		// GPU octahedral tile + dipole + bounce-0 store/add

	// GPU cosine-sum projection static tables (uploaded once per bake)
	nvrhi::BufferHandle				cosineBinMetaBuffer;
	nvrhi::BufferHandle				cosineSampleBuffer;
	nvrhi::BufferHandle				cosineBinDirBuffer;
	nvrhi::BufferHandle				tileDirBuffer;
	int								cosineFaceSize;

	// GPU bounce-0 store (grow-only, persists across bounces of a pass)
	nvrhi::BufferHandle				bounce0GpuBuffer;
	int								bounce0GpuCapacity;

	// part D: fog lights, the bounce's grids and the surfaces' areas, the bounce-0 store, the light filter
	nvrhi::BufferHandle				fogBuffer;			// t16
	nvrhi::BufferHandle				gridAreaBuffer;		// t14, an entry an area of the world
	nvrhi::BufferHandle				surfaceAreaBuffer;	// t15, an entry a surface
	idList<nvrhi::TextureHandle, TAG_RENDER>	bounceAtlases;	// the RGBA16F copies of the previous bounce's atlases (reused across bounces/sets)
	idList<idVec2i, TAG_RENDER>					bounceAtlasSizes;
	idList<int, TAG_RENDER>			surfaceCentreArea;	// a surface's bounds' centre's area ( -1 outside, -2 it receives no light )
	idList<int, TAG_RENDER>			surfaceRefFirst;	// its entity's area references in surfaceRefAreas, in the entity's order
	idList<int, TAG_RENDER>			surfaceRefCount;
	idList<int, TAG_RENDER>			surfaceRefAreas;
	int								numFogs;
	int								numAreas;
	uint32							brdfLutImage;		// the BRDF table in the texture table
	uint32							atlasTableBase;		// the bounce atlases' first slot in the texture table
	bool							lightsOnly;			// the filter's: the lights alone through the chain
	bool							drawFilters;		// part E: the filter surfaces drawn ( false: rayNoFilter, part D's scene )
	bool							drawSky;			// part F: the sky stages drawn ( false: rayNoSky, part E's scene )
	bool							blockClosedPortals;	// part G: closed areaportals black ( false: raySeeClosedPortals )
	bool							blackWorldBack;		// review stage 2: a world back face before the hit is black ( false: raySeeWorldBackFaces )
	bool							worldBackAll;		// review stage 2: of any area, the probe's own too ( rayWorldBackAll )
	idRenderWorldLocal*				world;				// review stage 2: the scene's world ( PointInArea of the probes ); NULL when released
	idList<idImage*, TAG_RENDER>	cubes;				// part F: the sky stages' cube images, set 0 t17 on ( the image manager's; not held )
	float*							bounce0;			// the bounce-0 store ( CPU fallback, Mem_Alloc )

	// a batch's buffers, made for the largest batch asked so far
	uint64							batchRays;
	uint64							batchTexels;
	int								batchProbes;
	uint64							faceReadbackBytes;
	int								chunkTileCapacity;	// probes held in tileBuffer / tileReadback
	int								binFluxProbes;		// probes held in binFluxBuffer
	int								adaptiveChunkBatches;
	nvrhi::BufferHandle				constantBuffer;
	nvrhi::BufferHandle				projectConstantBuffer;
	nvrhi::BufferHandle				probeBuffer;
	nvrhi::BufferHandle				hitBuffer;
	nvrhi::BufferHandle				radianceBuffer;
	nvrhi::BufferHandle				additiveBuffer;		// bite 8: the trace's sum of the additive surfaces before each hit
	nvrhi::BufferHandle				dummyUavBuffer;		// bite 8: the shades' unused u2
	nvrhi::TextureHandle			dummyCube;			// part F ( Neon F1 ): the cube slots' stand-in when the scene has no sky cube ( never read )
	nvrhi::SamplerHandle			zeroAlphaSampler;	// review stage 1 ( Neon N3 ): s3, linear, transparent black beyond the edge ( TR_CLAMP_TO_ZERO_ALPHA )
	nvrhi::BufferHandle				faceBuffer;
	nvrhi::BufferHandle				faceReadback;		// lazily allocated only for CPU face-readback paths (R_RayBakeTrace / R_RayBakeCensus)
	nvrhi::BufferHandle				binFluxBuffer;
	nvrhi::BufferHandle				tileBuffer;
	nvrhi::BufferHandle				tileReadback;
	nvrhi::BufferHandle				counterBuffer;
	nvrhi::BufferHandle				counterReadback;
	nvrhi::BindingSetHandle			sceneSet;		// the trace's ( u0 the hits )
	nvrhi::BindingSetHandle			shadeSet;		// the shades' ( t2 the hits, u0 the radiance )
	nvrhi::BindingSetHandle			resolveSet;
	nvrhi::BindingSetHandle			binSet;
	nvrhi::BindingSetHandle			tileSet;
	nvrhi::TimerQueryHandle			timers[RB_MAX_CHUNK_BATCHES * 3];
	uint64							batchBytes;

	int64							gpuKiBBefore;
	int64							gpuKiBPeak;
	rbStats_t						stats;
};

static rayBakeState_t rb;

/*
==================
R_RayBakeProcessGpuKiB

The kernel's count of the GPU memory this process holds ( drm-total-vram + drm-total-gtt of every DRM client it has
open, each client once ). Linux only; elsewhere -1.
==================
*/
int64 R_RayBakeProcessGpuKiB()
{
#if defined( __linux__ )
	DIR* dir = opendir( "/proc/self/fdinfo" );
	if( dir == NULL )
	{
		return -1;
	}
	idList<int64> clients;
	int64 total = 0;
	bool any = false;
	struct dirent* ent;
	while( ( ent = readdir( dir ) ) != NULL )
	{
		if( ent->d_name[0] == '.' )
		{
			continue;
		}
		FILE* f = fopen( va( "/proc/self/fdinfo/%s", ent->d_name ), "r" );
		if( f == NULL )
		{
			continue;
		}
		char line[256];
		bool drm = false;
		int64 client = -1;
		int64 kib = 0;
		while( fgets( line, sizeof( line ), f ) != NULL )
		{
			long long v = 0;
			if( idStr::Cmpn( line, "drm-driver:", 11 ) == 0 )
			{
				drm = true;
			}
			else if( sscanf( line, "drm-client-id: %lld", &v ) == 1 )
			{
				client = v;
			}
			else if( sscanf( line, "drm-total-vram: %lld", &v ) == 1 || sscanf( line, "drm-total-gtt: %lld", &v ) == 1 )
			{
				kib += v;
			}
		}
		fclose( f );
		if( !drm || client < 0 || clients.FindIndex( client ) >= 0 )
		{
			continue;
		}
		clients.Append( client );
		total += kib;
		any = true;
	}
	closedir( dir );
	return any ? total : -1;
#else
	return -1;
#endif
}

static void R_RayBakeNoteGpuMemory()
{
	const int64 kib = R_RayBakeProcessGpuKiB();
	if( kib > rb.gpuKiBPeak )
	{
		rb.gpuKiBPeak = kib;
	}
}

bool R_RayBakeAvailable( bool printWhy )
{
	if( deviceManager == NULL || deviceManager->GetGraphicsAPI() != nvrhi::GraphicsAPI::VULKAN )
	{
		if( printWhy )
		{
			common->Printf( "rays: the ray bake needs Vulkan ( +set r_graphicsAPI vulkan )\n" );
		}
		return false;
	}
	nvrhi::IDevice* device = deviceManager->GetDevice();
	const bool rayQuery = device->queryFeatureSupport( nvrhi::Feature::RayQuery );
	const bool accel = device->queryFeatureSupport( nvrhi::Feature::RayTracingAccelStruct );
	if( !rayQuery || !accel )
	{
		if( printWhy )
		{
			const bool rtRequested = r_rayTracing.GetBool() || r_bakeRayTracing.GetBool();
			common->Printf( "rays: the device has no ray queries ( ray query %s, acceleration structures %s ); start the engine with +set r_rayTracing 1 or +set r_bakeRayTracing 1%s\n",
							rayQuery ? "yes" : "no", accel ? "yes" : "no", rtRequested ? " ( it is set: the driver lacks them )" : "" );
		}
		return false;
	}
	return true;
}

static uint64 R_RayBakeBufferBytes( nvrhi::IDevice* device, nvrhi::IBuffer* buffer )
{
	return ( buffer != NULL ) ? device->getBufferMemoryRequirements( buffer ).size : 0;
}

static nvrhi::BufferHandle R_RayBakeBuffer( nvrhi::IDevice* device, const char* name, uint64 bytes, uint32 stride, bool uav, bool buildInput, nvrhi::ResourceStates state )
{
	nvrhi::BufferDesc desc;
	desc.byteSize = Max( bytes, ( uint64 )Max( stride, 64u ) );		// at least one element ( Neon, part C review 8 )
	desc.structStride = stride;
	desc.debugName = name;
	desc.canHaveUAVs = uav;
	desc.isAccelStructBuildInput = buildInput;
	desc.initialState = state;
	desc.keepInitialState = true;
	return device->createBuffer( desc );
}

static void R_RayBakeWrite( nvrhi::ICommandList* cmd, nvrhi::IBuffer* buffer, const void* data, uint64 bytes )
{
	if( bytes > 0 )
	{
		cmd->writeBuffer( buffer, data, bytes );
	}
}

// the CPU side's output besides the categories
struct rbGather_t
{
	idList<rbSurface_t, TAG_RENDER>		surfaces;
	idList<uint32, TAG_RENDER>			lightList;
	idList<rbLight_t, TAG_RENDER>		lights;
	idList<recordLight_t, TAG_RENDER>	records;
	idList<rbInter_t, TAG_RENDER>		inters;
	idList<rbAlpha_t, TAG_RENDER>		alphas;
	idList<rbStage_t, TAG_RENDER>		stages;		// bite 8
	idList<rbFog_t, TAG_RENDER>			fogs;		// part D
};

static uint32 R_RayBakeImage( idImage* image, idImage* fallback );

// review stage 2 ( half A, finding 3 ): room for at least need elements, the allocation at least doubled when it grows
template< class T >
static void R_RayBakeReserve( idList<T, TAG_RENDER>& list, int need )
{
	if( need > list.NumAllocated() )
	{
		list.Resize( Max( need, list.NumAllocated() * 2 ) );
	}
}

static void R_RayBakeStageMatrix( const shaderStage_t* stage, const float* regs, idVec4& S, idVec4& T );
static uint32 R_RayBakeSamplerCode( idImage* image );
static float R_RayBakeImageSize( uint32 index );

// bite 8: a GL blend factor as the bake's code, -1 where the bake does not take it ( destination alpha, constant colours )
static int R_RayBakeBlendCode( uint64 factor, bool source )
{
	if( source )
	{
		switch( factor )
		{
			case GLS_SRCBLEND_ZERO:
				return RB_BLEND_ZERO;
			case GLS_SRCBLEND_ONE:
				return RB_BLEND_ONE;
			case GLS_SRCBLEND_DST_COLOR:
				return RB_BLEND_OTHER_COLOR;
			case GLS_SRCBLEND_ONE_MINUS_DST_COLOR:
				return RB_BLEND_ONE_MINUS_OTHER_COLOR;
			case GLS_SRCBLEND_SRC_ALPHA:
				return RB_BLEND_SRC_ALPHA;
			case GLS_SRCBLEND_ONE_MINUS_SRC_ALPHA:
				return RB_BLEND_ONE_MINUS_SRC_ALPHA;
			default:
				return -1;
		}
	}
	switch( factor )
	{
		case GLS_DSTBLEND_ZERO:
			return RB_BLEND_ZERO;
		case GLS_DSTBLEND_ONE:
			return RB_BLEND_ONE;
		case GLS_DSTBLEND_SRC_COLOR:
			return RB_BLEND_OTHER_COLOR;
		case GLS_DSTBLEND_ONE_MINUS_SRC_COLOR:
			return RB_BLEND_ONE_MINUS_OTHER_COLOR;
		case GLS_DSTBLEND_SRC_ALPHA:
			return RB_BLEND_SRC_ALPHA;
		case GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA:
			return RB_BLEND_ONE_MINUS_SRC_ALPHA;
		default:
			return -1;
	}
}

// the blend word of a draw state ( -1: not taken )
static int R_RayBakeBlendWord( uint64 bits )
{
	if( ( bits & GLS_BLENDOP_BITS ) != GLS_BLENDOP_ADD )
	{
		return -1;		// subtract, min, max ( Neon, part C review 6 )
	}
	const int src = R_RayBakeBlendCode( bits & GLS_SRCBLEND_BITS, true );
	const int dst = R_RayBakeBlendCode( bits & GLS_DSTBLEND_BITS, false );
	if( src < 0 || dst < 0 )
	{
		return -1;
	}
	const int mask = ( ( bits & GLS_REDMASK ) ? 1 : 0 ) | ( ( bits & GLS_GREENMASK ) ? 2 : 0 ) | ( ( bits & GLS_BLUEMASK ) ? 4 : 0 );
	return src | ( dst << 4 ) | ( mask << 8 );
}

/*
==================
R_RayBakeUnlitStages

Bite 8: a surface's unlit stages as DrawShaderPasses draws them in a capture view: every stage lit by no light
( SL_AMBIENT ) that passes its condition, through the texture_color program ( its texture by the stage's matrix, times the
stage's colour registers and the vertex colour, to linear ), blended by the stage's draw state; the skips of that loop
( ZERO, ONE; an additive stage of no colour; an alpha blend of no alpha ). Only explicit texture coordinates: the sky
box, the wobble sky, the reflection cubes and the screen's texgens, a stage with a program of its own and a blend with
the destination's alpha are counted and left out.

Part F: the stage's colour goes in clamped to 0..1, as GL_Color hands it to the program ( the skips above read it
unclamped, as DrawShaderPasses does ). The sky box and wobble sky stages of a surface drawn opaque or perforated
( allowSky ) are drawn as PrepareStageTexturing binds them: the cube along ( P - the view origin ) in the model's frame,
the view origin of a probe's capture being the probe, turned by the wobble sky's matrix at the view's time
( renderView.time[0], as there ); see sky stages in NOTES.md section O.
==================
*/
static int R_RayBakeCube( idImage* image );

static void R_RayBakeUnlitStages( const idMaterial* shader, const float* regs, const renderEntity_t& parms, const renderView_t& view, bool allowSky,
								  idList<rbStage_t, TAG_RENDER>& stages, rbStats_t& stats )
{
	for( int st = 0; st < shader->GetNumStages(); st++ )
	{
		const shaderStage_t* stage = shader->GetStage( st );
		if( stage->lighting != SL_AMBIENT || regs[stage->conditionRegister] == 0.0f )
		{
			continue;
		}
		const uint64 bits = stage->drawStateBits;
		if( ( bits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ZERO | GLS_DSTBLEND_ONE ) )
		{
			continue;
		}
		idVec4 color( regs[stage->color.registers[0]], regs[stage->color.registers[1]], regs[stage->color.registers[2]], regs[stage->color.registers[3]] );
		if( ( bits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE ) && color.x <= 0.0f && color.y <= 0.0f && color.z <= 0.0f )
		{
			continue;
		}
		if( ( bits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA ) && color.w <= 0.0f )
		{
			continue;
		}
		if( stage->newStage != NULL )
		{
			stats.stagesProgram++;
			continue;
		}
		const bool sky = ( stage->texture.texgen == TG_SKYBOX_CUBE || stage->texture.texgen == TG_WOBBLESKY_CUBE ) && stage->texture.cinematic == NULL;
		if( ( stage->texture.texgen != TG_EXPLICIT && !sky ) || stage->texture.cinematic != NULL )
		{
			stats.stagesOtherTexgen++;		// a cinematic too ( BindVariableStageImage's frame )
			continue;
		}
		const int blend = R_RayBakeBlendWord( bits );
		if( blend < 0 )
		{
			stats.stagesBlendUnknown++;
			continue;
		}
		// GL_Color's clamp ( part F: part C took the registers unclamped )
		for( int i = 0; i < 4; i++ )
		{
			color[i] = idMath::ClampFloat( 0.0f, 1.0f, color[i] );
		}
		rbStage_t rs;
		memset( &rs, 0, sizeof( rs ) );
		if( sky )
		{
			const int slot = ( allowSky && rb.drawSky ) ? R_RayBakeCube( stage->texture.image ) : -1;
			if( slot < 0 )
			{
				stats.stagesOtherTexgen++;
				stats.stagesSkyLeftOut++;
				continue;
			}
			// the cube's own sampler ( idImage::CreateSampler: TF_DEFAULT anisotropic, else linear; a cube ignores the address mode )
			const nvrhi::SamplerDesc* desc = stage->texture.image->GetSamplerDesc();
			rs.image[0] = ( uint32 )slot;
			rs.image[1] = ( uint32 )blend | RB_STAGE_CUBE;
			rs.image[2] = ( desc != NULL && desc->maxAnisotropy > 1.0f ) ? RB_CUBE_SAMPLER_ANISO : RB_CUBE_SAMPLER_LINEAR;
			rs.image[3] = ( uint32 )Max( 1, stage->texture.image->GetUploadResolution().x );

			// the rows of axis: skybox.vs's texcoord is ( vertex - rpLocalViewOrigin ) in the model's frame, so at a point P of
			// the world it is axis . ( P - viewOrigin ) ( R_GlobalPointToLocal )
			idMat3 rows = parms.axis;
			if( stage->texture.texgen == TG_WOBBLESKY_CUBE )
			{
				// PrepareStageTexturing's wobble, line for line, at the view's time; wobblesky.vs turns the texcoord by its rows
				const int* texGen = shader->GetTexGenRegisters();
				const float wobbleDegrees = regs[texGen[0]] * ( idMath::PI / 180.0f );
				const float wobbleSpeed = regs[texGen[1]] * ( 2.0f * idMath::PI / 60.0f );
				const float rotateSpeed = regs[texGen[2]] * ( 2.0f * idMath::PI / 60.0f );
				idVec3 axis[3];
				float s, c;
				idMath::SinCos( wobbleSpeed * view.time[0] * 0.001f, s, c );
				float ws, wc;
				idMath::SinCos( wobbleDegrees, ws, wc );
				axis[2][0] = ws * c;
				axis[2][1] = ws * s;
				axis[2][2] = wc;
				axis[1][0] = -s * s * ws;
				axis[1][2] = -s * ws * ws;
				axis[1][1] = idMath::Sqrt( idMath::Fabs( 1.0f - ( axis[1][0] * axis[1][0] + axis[1][2] * axis[1][2] ) ) );
				axis[1] -= ( axis[2] * axis[1] ) * axis[2];
				axis[1].Normalize();
				axis[0].Cross( axis[1], axis[2] );
				float rsin, rc;
				idMath::SinCos( rotateSpeed * view.time[0] * 0.001f, rsin, rc );
				idMat3 wobble;
				wobble[0] = axis[0] * rc + axis[1] * rsin;
				wobble[1] = axis[1] * rc - axis[0] * rsin;
				wobble[2] = axis[2];
				// row r of ( wobble x axis ): sum over k of wobble[r][k] x axis[k]
				idMat3 m;
				for( int r = 0; r < 3; r++ )
				{
					m[r] = parms.axis[0] * wobble[r][0] + parms.axis[1] * wobble[r][1] + parms.axis[2] * wobble[r][2];
				}
				rows = m;
				// wobblesky.vs: the colour is the vertex colour by the stage's modulate / add; rpColor is not read
				color.Set( 1.0f, 1.0f, 1.0f, 1.0f );
			}
			rs.s = idVec4( rows[0].x, rows[0].y, rows[0].z, 0.0f );
			rs.t = idVec4( rows[1].x, rows[1].y, rows[1].z, 0.0f );
			rs.cube = idVec4( rows[2].x, rows[2].y, rows[2].z, 0.0f );
			rs.color = color;
			// skybox.vs: the colour is rpColor alone ( the vertex colour is not read )
			if( stage->texture.texgen == TG_SKYBOX_CUBE )
			{
				rs.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f );
				stages.Append( rs );
				stats.stagesSky++;
				continue;
			}
		}
		else
		{
			const bool isEmissiveStage = ( stage->isEmissive != 0 && shader->IsEmissive()
											&& !shader->HasGui() && parms.gui[0] == NULL && parms.gui[1] == NULL && parms.gui[2] == NULL );
			float totalScale = 1.0f;
			if( isEmissiveStage )
			{
				totalScale = Max( 0.0f, regs[ shader->GetEmissiveScaleReg() ] * r_emissiveScale.GetFloat()
											* regs[ shader->GetEmissiveBakeReg() ] * r_bakeEmissiveScale.GetFloat() );
				if( totalScale <= 0.0f )
				{
					continue;
				}
			}
			rs.image[0] = R_RayBakeImage( stage->texture.image, globalImages->whiteImage );
			rs.image[2] = R_RayBakeSamplerCode( stage->texture.image );
			rs.image[3] = ( uint32 )R_RayBakeImageSize( rs.image[0] );
			// WP-E4 ( Wave 2C ): additive emissive scale + specular mask matching texture_color.ps.hlsl
			if( isEmissiveStage )
			{
				idImage* rawSpec = shader->GetEmissiveSpecImage();
				uint32 specIdx = 0;
				uint32 maskMode = EMISSIVE_MASK_NONE;
				float maskStrength = 0.0f;
				if( rawSpec != NULL && shader->GetEmissiveMaskMode() != EMISSIVE_MASK_NONE && shader->GetEmissiveMaskStrength() > 0.0f )
				{
					specIdx = R_RayBakeImage( rawSpec, globalImages->whiteImage );
					if( rb.images[specIdx] == rawSpec && !rawSpec->IsDefaulted() )
					{
						idImage* resolvedSpec = NULL;
						maskMode = ( uint32 )shader->ResolveEmissiveMask( &resolvedSpec, maskStrength );
						if( maskMode == EMISSIVE_MASK_NONE || resolvedSpec == NULL )
						{
							maskMode = EMISSIVE_MASK_NONE;
							maskStrength = 0.0f;
						}
					}
				}
				if( maskMode == EMISSIVE_MASK_NONE )
				{
					specIdx = R_RayBakeImage( globalImages->whiteImage, globalImages->whiteImage );
				}
				// Use the base stage's sampler code (rs.image[2]) to match texture_color.ps.hlsl:116 (s_Sampler)
				const uint32 specMeta = ( maskMode & 0xFu ) | ( rs.image[2] << 4 );
				rs.image[1] = ( uint32 )blend | RB_STAGE_EMISSIVE;
				rs.cube.x = totalScale;
				rs.cube.y = maskStrength;
				memcpy( &rs.cube.z, &specIdx, sizeof( specIdx ) );
				memcpy( &rs.cube.w, &specMeta, sizeof( specMeta ) );
			}
			else
			{
				rs.image[1] = ( uint32 )blend;
			}
			R_RayBakeStageMatrix( stage, regs, rs.s, rs.t );
			rs.color = color;
		}
		switch( stage->vertexColor )
		{
			case SVC_MODULATE:
				rs.vertexColor.Set( 1.0f, 0.0f, 0.0f, 0.0f );
				break;
			case SVC_INVERSE_MODULATE:
				rs.vertexColor.Set( -1.0f, 1.0f, 0.0f, 0.0f );
				break;
			default:
				rs.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f );
				break;
		}
		stages.Append( rs );
		if( sky )
		{
			stats.stagesSky++;		// a wobble sky
		}
		else
		{
			stats.stagesUnlit++;
		}
	}
}

// part F: a sky stage's cube image in set 0's cube slots ( -1: not a loaded cube, or the slots are full )
static int R_RayBakeCube( idImage* image )
{
	if( image == NULL )
	{
		return -1;
	}
	const int index = rb.cubes.FindIndex( image );
	if( index >= 0 )
	{
		return index;
	}
	if( rb.cubes.Num() >= RB_CUBE_SLOTS )
	{
		return -1;		// Neon F4: before a fifth cube is loaded for nothing
	}
	if( !image->IsLoaded() )
	{
		rb.stats.imagesNotLoaded++;
		image->ActuallyLoadImage( false, rb.cmd );
	}
	const idImageOpts& opts = image->GetOpts();
	if( !image->IsLoaded() || image->GetTextureHandle() == NULL || opts.textureType != DTT_CUBIC || opts.isRenderTarget || image->GetTextureHandle()->getDesc().dimension != nvrhi::TextureDimension::TextureCube )
	{
		return -1;
	}
	return rb.cubes.Append( image );
}

// part F: the texture of a cube slot; an unused slot names the first cube, or the bake's own stand-in cube ( made by
// R_RayBakeBuildScene ), never read
static nvrhi::ITexture* R_RayBakeCubeSlot( int slot )
{
	if( slot < rb.cubes.Num() )
	{
		return rb.cubes[slot]->GetTextureHandle();
	}
	if( rb.cubes.Num() > 0 )
	{
		return rb.cubes[0]->GetTextureHandle();
	}
	return rb.dummyCube;
}

// the texture table's index of an image; an image the map's load did not load is loaded here, on the bake's list
static uint32 R_RayBakeImage( idImage* image, idImage* fallback )
{
	if( image == NULL )
	{
		image = fallback;
	}
	int index = rb.images.FindIndex( image );
	if( index >= 0 )
	{
		return ( uint32 )index;
	}
	if( !image->IsLoaded() )
	{
		rb.stats.imagesNotLoaded++;
		image->ActuallyLoadImage( false, rb.cmd );
	}
	// the table is untracked ( Neon, part C review 2 ): only a loaded plain 2D texture in the shader-resource state for good
	// may go in; a render target, a cube, an array, a multisampled image or one with no texture takes the fallback
	// If the image is not yet loaded, return false so R_RayBakeSetLightFilter falls back to a full build (which loads it)
	if( !image->IsLoaded() )
	{
		return false;
	}
	const idImageOpts& opts = image->GetOpts();
	if( image->GetTextureHandle() == NULL || opts.textureType != DTT_2D || opts.isRenderTarget || opts.samples > 1 )
	{
		rb.stats.imagesRefused++;
		if( image == fallback )
		{
			fallback = globalImages->whiteImage;
		}
		image = fallback;
		index = rb.images.FindIndex( image );
		if( index >= 0 )
		{
			return ( uint32 )index;
		}
	}
	return ( uint32 )rb.images.Append( image );
}

// Read-only table lookup matching R_RayBakeImage's NULL/refused-image fallback rules (for R_RayBakeSetLightFilter).
// Returns false only if a valid 2D loaded image was not preloaded into rb.images.
static bool R_RayBakeLookupImage( idImage* image, idImage* fallback, uint32& outIndex )
{
	if( image == NULL )
	{
		image = fallback;
	}
	int index = rb.images.FindIndex( image );
	if( index >= 0 )
	{
		outIndex = ( uint32 )index;
		return true;
	}
	// If the image is not yet loaded, return false so R_RayBakeSetLightFilter falls back to a full build (which loads it)
	if( !image->IsLoaded() )
	{
		return false;
	}
	const idImageOpts& opts = image->GetOpts();
	if( image->GetTextureHandle() == NULL || opts.textureType != DTT_2D || opts.isRenderTarget || opts.samples > 1 )
	{
		if( image == fallback )
		{
			fallback = globalImages->whiteImage;
		}
		index = rb.images.FindIndex( fallback );
		if( index >= 0 )
		{
			outIndex = ( uint32 )index;
			return true;
		}
		return false;
	}
	return false;
}

// the sampler a stage's image is drawn with in the capture ( its own sampler's address mode, idImage::CreateSampler ): 0 the
// materials' wrap, 1 black beyond the edge ( clamp to zero ), 2 clamped to the edge ( raybake.inc.hlsl RB_StageSample )
static uint32 R_RayBakeSamplerCode( idImage* image )
{
	if( image == NULL )
	{
		return 0;
	}
	const nvrhi::SamplerDesc* desc = image->GetSamplerDesc();
	if( desc == NULL || desc->addressU == nvrhi::SamplerAddressMode::Repeat || desc->addressU == nvrhi::SamplerAddressMode::Wrap )
	{
		return 0;
	}
	if( desc->addressU == nvrhi::SamplerAddressMode::ClampToBorder || desc->addressU == nvrhi::SamplerAddressMode::Border )
	{
		// review stage 1 ( Neon N3 ): TR_CLAMP_TO_ZERO_ALPHA's border is ( 0, 0, 0, 0 ), TR_CLAMP_TO_ZERO's ( 0, 0, 0, 1 )
		return ( desc->borderColor.a < 0.5f ) ? 3 : 1;
	}
	return 2;
}

static float R_RayBakeImageSize( uint32 index )
{
	const idVec2i r = rb.images[index]->GetUploadResolution();
	return ( float )Max( 1, Max( r.x, r.y ) );
}

// RenderInteractions' and SetupInteractionStage's texture matrix of a stage, as the two rows the vertex stage takes
static void R_RayBakeStageMatrix( const shaderStage_t* stage, const float* regs, idVec4& S, idVec4& T )
{
	if( stage->texture.hasMatrix )
	{
		S.Set( regs[stage->texture.matrix[0][0]], regs[stage->texture.matrix[0][1]], 0.0f, regs[stage->texture.matrix[0][2]] );
		T.Set( regs[stage->texture.matrix[1][0]], regs[stage->texture.matrix[1][1]], 0.0f, regs[stage->texture.matrix[1][2]] );
		if( S.w < -40.0f || S.w > 40.0f )
		{
			S.w -= idMath::Ftoi( S.w );
		}
		if( T.w < -40.0f || T.w > 40.0f )
		{
			T.w -= idMath::Ftoi( T.w );
		}
	}
	else
	{
		S.Set( 1.0f, 0.0f, 0.0f, 0.0f );
		T.Set( 0.0f, 1.0f, 0.0f, 0.0f );
	}
}

static void R_RayBakeStageColor( const shaderStage_t* stage, const float* regs, idVec4& color )
{
	for( int i = 0; i < 4; i++ )
	{
		color[i] = idMath::ClampFloat( 0.0f, 1.0f, regs[stage->color.registers[i]] );
	}
}

/*
==================
R_RayBakeInteractions

A surface's interactions as RenderInteractions' slow path draws them for a light ( r_skipInteractionFastPath 1, the
default ): its bump, diffuse and specular stages in order, a new interaction where a stage of a kind already set comes,
each drawn with DrawSingleInteraction's defaults ( no diffuse: the black diffuse image; no specular: the black image )
and skipped where that function skips it ( no bump, or diffuse and specular both black ). A nospecular light skips the
specular stages there, which can split the groups otherwise: not followed ( LL_EvaluateRecord takes the light's
nospecular per record ).
==================
*/
static void R_RayBakeInteractions( const idMaterial* shader, const float* regs, idList<rbInter_t, TAG_RENDER>& inters, rbStats_t& stats )
{
	rbInter_t cur;
	memset( &cur, 0, sizeof( cur ) );
	idImage* bump = NULL;
	idImage* diffuse = NULL;
	idImage* specular = NULL;
	stageVertexColor_t vertexColor = SVC_IGNORE;

	auto emit = [&]()
	{
		if( bump == NULL )
		{
			return;
		}
		idImage* d = ( diffuse != NULL ) ? diffuse : globalImages->blackDiffuseImage;
		idImage* sp = ( specular != NULL ) ? specular : globalImages->defaultRmaoImage;
		const bool diffuseBlack = d == globalImages->blackImage || ( cur.diffuseColor.x <= 0.0f && cur.diffuseColor.y <= 0.0f && cur.diffuseColor.z <= 0.0f );
		const bool spFallback = ( sp == globalImages->blackImage || sp == globalImages->defaultRmaoImage || sp->IsDefaulted() );
		const bool specularBlack = spFallback || ( cur.specularColor.x <= 0.0f && cur.specularColor.y <= 0.0f && cur.specularColor.z <= 0.0f );
		if( diffuseBlack && specularBlack )
		{
			return;
		}
		rbInter_t out = cur;
		if( spFallback )
		{
			sp = globalImages->defaultRmaoImage;
		}
		if( specularBlack )
		{
			out.specularColor.Zero();
		}
		out.images[0] = R_RayBakeImage( bump, globalImages->flatNormalMap );
		out.images[1] = R_RayBakeImage( d, globalImages->blackDiffuseImage );
		out.images[2] = R_RayBakeImage( sp, globalImages->defaultRmaoImage );
		out.images[3] = 0;
		if( diffuseBlack )
		{
			out.images[3] |= RB_INTER_DIFFUSE_BLACK;		// part D: the ambient pass skips it ( its specular is 0 in a grid capture )
		}
		const idImageOpts& diffOpts = rb.images[out.images[1]]->GetOpts();
		if( diffOpts.format == FMT_BC7_SRGB || diffOpts.colorFormat != CFM_YCOCG_DXT5 )
		{
			out.images[3] |= RB_INTER_DIFFUSE_BC7;		// linear / non-YCoCg diffuse: skip YCoCg decode
		}
		// WP-BC7-SLOTS ( Stage 2 ): the raster's metallic precedence ( rpShading.z bit 14 ): a repurposed RMAO.g takes the
		// blanket scalar, on the material's own specular map only ( the fallback RMAO keeps its .g, 0 )
		if( !spFallback && shader != NULL && shader->HasRepurposedSpecG() )
		{
			const uint32 metal8 = ( uint32 )idMath::Ftoi( idMath::ClampFloat( 0.0f, 1.0f, shader->GetResolvedScalarMetallic() ) * 255.0f + 0.5f ) & 255u;
			out.images[3] |= RB_INTER_SCALAR_METALLIC | ( metal8 << 8u );
		}
		switch( vertexColor )
		{
			case SVC_MODULATE:
				out.vertexColor.Set( 1.0f, 0.0f, 0.0f, 0.0f );
				break;
			case SVC_INVERSE_MODULATE:
				out.vertexColor.Set( -1.0f, 1.0f, 0.0f, 0.0f );
				break;
			default:
				out.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f );
				break;
		}
		inters.Append( out );
		stats.interactions++;
	};

	for( int st = 0; st < shader->GetNumStages(); st++ )
	{
		const shaderStage_t* stage = shader->GetStage( st );
		if( stage->lighting != SL_BUMP && stage->lighting != SL_DIFFUSE && stage->lighting != SL_SPECULAR )
		{
			continue;
		}
		if( !regs[stage->conditionRegister] )
		{
			continue;
		}
		if( stage->lighting == SL_BUMP )
		{
			if( bump != NULL )
			{
				emit();
			}
			bump = stage->texture.image;
			diffuse = NULL;
			specular = NULL;
			cur.specularColor.Zero();
			R_RayBakeStageMatrix( stage, regs, cur.bumpS, cur.bumpT );
		}
		else if( stage->lighting == SL_DIFFUSE )
		{
			if( diffuse != NULL )
			{
				emit();
			}
			diffuse = stage->texture.image;
			vertexColor = stage->vertexColor;
			R_RayBakeStageMatrix( stage, regs, cur.diffuseS, cur.diffuseT );
			R_RayBakeStageColor( stage, regs, cur.diffuseColor );
		}
		else
		{
			if( specular != NULL )
			{
				emit();
			}
			specular = stage->texture.image;
			vertexColor = stage->vertexColor;
			R_RayBakeStageMatrix( stage, regs, cur.specularS, cur.specularT );
			R_RayBakeStageColor( stage, regs, cur.specularColor );
		}
	}
	emit();
}

// the alpha test the depth fill draws a perforated surface with: its first alpha-tested stage that passes its condition
// and has a stage alpha above 0 ( FillDepthBufferGeneric ); RB_NO_INDEX when none does ( the surface is then drawn solid )
static uint32 R_RayBakeAlpha( const idMaterial* shader, const float* regs, idList<rbAlpha_t, TAG_RENDER>& alphas, rbStats_t& stats )
{
	if( shader->Coverage() != MC_PERFORATED )
	{
		return RB_NO_INDEX;
	}
	uint32 index = RB_NO_INDEX;
	int found = 0;
	bool tested = false;		// an alpha-tested stage passed its condition: the surface is no longer drawn solid ( didDraw )
	for( int st = 0; st < shader->GetNumStages(); st++ )
	{
		const shaderStage_t* stage = shader->GetStage( st );
		if( !stage->hasAlphaTest || regs[stage->conditionRegister] == 0.0f )
		{
			continue;
		}
		tested = true;
		if( regs[stage->color.registers[3]] <= 0.0f )
		{
			continue;
		}
		found++;
		if( index != RB_NO_INDEX )
		{
			continue;
		}
		rbAlpha_t a;
		memset( &a, 0, sizeof( a ) );
		a.image[0] = R_RayBakeImage( stage->texture.image, globalImages->whiteImage );
		a.image[1] = R_RayBakeSamplerCode( stage->texture.image );
		float matrix[16];
		RB_GetShaderTextureMatrix( regs, &stage->texture, matrix );
		if( stage->texture.hasMatrix )
		{
			a.s.Set( matrix[0], matrix[4], 0.0f, matrix[12] );
			a.t.Set( matrix[1], matrix[5], 0.0f, matrix[13] );
		}
		else
		{
			a.s.Set( 1.0f, 0.0f, 0.0f, 0.0f );
			a.t.Set( 0.0f, 1.0f, 0.0f, 0.0f );
		}
		a.parms.Set( regs[stage->alphaTestRegister], regs[stage->color.registers[3]], R_RayBakeImageSize( a.image[0] ), 0.0f );
		index = alphas.Append( a );
	}
	if( index == RB_NO_INDEX && tested )
	{
		// FillDepthBufferGeneric and ShadowMapPassPerforated: a passing alpha-tested stage of alpha 0 draws nothing and the
		// surface is not drawn solid either: a test no texel passes
		rbAlpha_t a;
		memset( &a, 0, sizeof( a ) );
		a.image[0] = R_RayBakeImage( globalImages->whiteImage, globalImages->whiteImage );
		a.s.Set( 1.0f, 0.0f, 0.0f, 0.0f );
		a.t.Set( 0.0f, 1.0f, 0.0f, 0.0f );
		a.parms.Set( 2.0f, 1.0f, 1.0f, 0.0f );
		index = alphas.Append( a );
	}
	if( index != RB_NO_INDEX )
	{
		stats.surfacesAlpha++;
		if( found > 1 )
		{
			stats.surfacesAlphaMulti++;
		}
	}
	return index;
}

/*
==================
R_RayBakeLightAreaCutOff

Review stage 2 ( half B, 1 ): R_AddSingleLight's test ( tr_frontend_addlights.cpp ), the same cvar and connection: true when a
closed portal ( a shut door ) cuts the area off from the light's centre, so a capture never lights a surface there
==================
*/
static bool R_RayBakeLightAreaCutOff( const idRenderWorldLocal* world, const idRenderLightLocal* light, int areaNum )
{
	if( light->areaNum == -1 || r_useAreasConnectedForShadowCulling.GetInteger() != 2 )
	{
		return false;
	}
	return !world->AreasAreConnected( light->areaNum, areaNum, PS_BLOCK_VIEW );
}

/*
==================
R_RayBakeGather

The CPU side of the scene: the categories' triangles in world space, the surfaces with their light lists, the lights.
In the order of the render world's lists, so a bake does not depend on anything but the world.
==================
*/
static void R_RayBakeGather( idRenderWorldLocal* world, const renderView_t& view, rbCategory_t* cats, rbGather_t& g, rbStats_t& stats, const rayBakeLightFilter_t* filter, bool preloadAllLightImages )
{
	const int numAreas = world->NumAreas();

	// the lights: everything a light-grid capture lights with ( fog and blend lights are drawn after, bite 8 ). Each
	// light that a forward record can express ( one stage, no texture matrix, not "ambient" ) gets a view light of the
	// bake ( R_BakeViewLight ) and its record ( R_LightListBakeRecord ), its own images for the projection and the falloff
	idList<int, TAG_RENDER> lightOfRecord;		// the light def's index in world->lightDefs
	idList<idBounds, TAG_RENDER> lightBounds;
	idList<byte, TAG_RENDER> lightAreas;		// records x areas
	idList<float, TAG_RENDER> regs;
	for( int l = 0; l < world->lightDefs.Num(); l++ )
	{
		const idRenderLightLocal* light = world->lightDefs[l];
		if( light == NULL || light->lightShader == NULL )
		{
			continue;
		}
		if( light->parms.allowLightInViewID != 0 )
		{
			continue;		// a light of one view only ( tr_frontend_addlights.cpp ), as the player's flashlight
		}
		const idMaterial* lightShader = light->lightShader;
		// part D: the light filter takes the lights that add light; blend and fog lights only modify what lies below
		if( filter != NULL && filter->lightDefs != NULL && !lightShader->IsFogLight() && !lightShader->IsBlendLight() && filter->lightDefs->FindIndex( l ) < 0 )
		{
			stats.lightsFiltered++;
			// Pillar 1 (Carbon Flaw 5): unconditionally preload all projection/falloff textures of light-set lights into rb.images
			// without gating on R_BakeViewLight(..., false) or conditionRegister (lights off at reference=false turn on at reference=true).
			if( preloadAllLightImages )
			{
				if( R_LightUsesEmitterPath( light->parms.emitter ) )
				{
					R_RayBakeImage( globalImages->whiteImage, globalImages->whiteImage );
				}
				else
				{
					R_RayBakeImage( light->falloffImage, globalImages->whiteImage );
					for( int st = 0; st < lightShader->GetNumStages(); st++ )
					{
						R_RayBakeImage( lightShader->GetStage( st )->texture.image, globalImages->whiteImage );
					}
				}
			}
			continue;
		}
		if( lightShader->IsFogLight() )
		{
			// part D: FogPass's fog ( RenderBackend.cpp ): its first stage's colour clamped ( GL_Color ), its alpha the fog's
			// distance ( DEFAULT_FOG_DISTANCE at 1 or less ), the volume and the far plane of the light's projection
			stats.lightsFogBlend++;
			stats.lightsFog++;
			regs.SetNum( Max( 1, lightShader->GetNumRegisters() ) );
			viewLight_t fogLight;
			viewEmitter_t fogEmitter;
			if( lightShader->GetNumStages() < 1 || !R_BakeViewLight( light, view, regs.Ptr(), &fogEmitter, &fogLight ) )
			{
				stats.lightsDropped++;
				continue;
			}
			const shaderStage_t* stage = lightShader->GetStage( 0 );
			idVec4 color;
			for( int c = 0; c < 4; c++ )
			{
				color[c] = regs[stage->color.registers[c]];
			}
			rbFog_t fog;
			memset( &fog, 0, sizeof( fog ) );
			fog.parms.x = -0.5f / ( ( color[3] <= 1.0f ) ? DEFAULT_FOG_DISTANCE : color[3] );
			for( int c = 0; c < 4; c++ )
			{
				fog.color[c] = idMath::ClampFloat( 0.0f, 1.0f, color[c] );
			}
			fog.fogPlane = fogLight.fogPlane.ToVec4();
			// 0 <= s, t, r <= q: rows 0, 1, 2 and q minus each
			const idRenderMatrix& p = fogLight.baseLightProject;
			for( int r = 0; r < 3; r++ )
			{
				fog.planes[r * 2 + 0].Set( p[r][0], p[r][1], p[r][2], p[r][3] );
				fog.planes[r * 2 + 1].Set( p[3][0] - p[r][0], p[3][1] - p[r][1], p[3][2] - p[r][2], p[3][3] - p[r][3] );
			}
			fog.images[0] = R_RayBakeImage( globalImages->fogImage, globalImages->whiteImage );
			fog.images[1] = R_RayBakeSamplerCode( globalImages->fogImage );
			fog.images[2] = R_RayBakeImage( globalImages->fogEnterImage, globalImages->whiteImage );
			fog.images[3] = R_RayBakeSamplerCode( globalImages->fogEnterImage );

			rbLight_t gl;
			memset( &gl, 0, sizeof( gl ) );
			const int fogFlags = RB_LIGHT_FOG;
			const idBounds& fb = light->globalLightBounds;
			gl.originFlags = idVec4( light->globalLightOrigin.x, light->globalLightOrigin.y, light->globalLightOrigin.z, 0.0f );
			memcpy( &gl.originFlags.w, &fogFlags, sizeof( fogFlags ) );
			gl.boundsMin = idVec4( fb[0].x, fb[0].y, fb[0].z, 0.0f );
			gl.boundsMax = idVec4( fb[1].x, fb[1].y, fb[1].z, 0.0f );
			gl.ext[0] = ( uint32 )g.fogs.Num();
			gl.ext[2] = ( uint32 )light->parms.lightId;
			g.fogs.Append( fog );
			recordLight_t none;
			memset( &none, 0, sizeof( none ) );
			none.shadowRow = -1;
			g.lights.Append( gl );
			g.records.Append( none );
			lightOfRecord.Append( l );
			lightBounds.Append( fb );
			const int areaBase = lightAreas.Num();
			lightAreas.SetNum( areaBase + numAreas );
			memset( lightAreas.Ptr() + areaBase, 0, numAreas );
			const int cachedAreaStart = rb.cachedModLightAreas.Num();
			for( const areaReference_t* ref = light->references; ref != NULL; ref = ref->ownerNext )
			{
				if( ref->area != NULL && ref->area->areaNum >= 0 && ref->area->areaNum < numAreas )
				{
					// review stage 2 ( half B, 1 ): R_AddSingleLight's cull ( tr_frontend_addlights.cpp ), for every kind of light: an
					// area a closed portal cuts off from the light's centre is never lit by it in a capture, whatever its shadows
					if( R_RayBakeLightAreaCutOff( world, light, ref->area->areaNum ) )
					{
						stats.lightAreasCutOff++;
						continue;
					}
					if( lightAreas[areaBase + ref->area->areaNum] == 0 )
					{
						lightAreas[areaBase + ref->area->areaNum] = 1;
						rb.cachedModLightAreas.Append( ref->area->areaNum );
					}
				}
			}
			rbCachedModLight_t cml;
			cml.lightDefIndex = l;
			cml.light = gl;
			cml.record = none;
			cml.bounds = fb;
			cml.spectrum = lightShader->Spectrum();
			cml.isFogOrBlend = true;
			cml.isAmbient = false;
			cml.areaOffset = cachedAreaStart;
			cml.areaCount = rb.cachedModLightAreas.Num() - cachedAreaStart;
			rb.cachedModLights.Append( cml );
			continue;
		}
		const bool blendLight = lightShader->IsBlendLight();
		if( blendLight )
		{
			stats.lightsFogBlend++;
			stats.lightsBlend++;
		}

		regs.SetNum( Max( 1, lightShader->GetNumRegisters() ) );
		viewLight_t vLight;
		viewEmitter_t vEmitter;
		// TRACK J ( WP-J29 ): a light set's pass lights the set's lights at their reference strength; blend lights as they are
		const bool reference = filter != NULL && filter->reference && filter->lightDefs != NULL && !blendLight && filter->lightDefs->FindIndex( l ) >= 0;
		if( !R_BakeViewLight( light, view, regs.Ptr(), &vEmitter, &vLight, reference ) )
		{
			stats.lightsDropped++;
			continue;
		}
		recordLight_t base;
		R_LightListBakeRecord( &vLight, LIGHTGRID_BAKE_LIGHT_SCALE, base );
		const bool shadows = !blendLight && light->LightCastsShadows();
		base.shadowRow = shadows ? 0 : -1;		// the bake's body test ( lightgrid_shade.cs LL_BakeShadowBody )

		int flags = 0;
		if( shadows )
		{
			flags |= RB_LIGHT_SHADOWS;
			stats.lightsShadowing++;
		}
		if( light->parms.parallel )
		{
			flags |= RB_LIGHT_PARALLEL;
			stats.lightsParallel++;
		}
		if( lightShader->IsAmbientLight() )
		{
			flags |= RB_LIGHT_AMBIENT;
			stats.lightsAmbient++;
		}

		const idBounds& b = light->globalLightBounds;
		float radius = ( b[1] - b[0] ).Length() * 0.5f;
		if( light->parms.parallel )
		{
			radius = 1e30f;		// no falloff with distance
		}
		else if( light->parms.pointLight )
		{
			radius = Max( light->parms.lightRadius.x, Max( light->parms.lightRadius.y, light->parms.lightRadius.z ) );
		}

		if( blendLight )
		{
			flags |= RB_LIGHT_BLEND;
		}

		// one record a stage that passes its condition, as RenderInteractions ( and BlendLight ) loop the light's stages:
		// the stage's colour at the bake's scale ( a blend light's raw, its alpha in w ), its image, its texture matrix in the
		// planes S and T ( RB_BakeTextureMatrixIntoTexgen; a blend light's program takes no matrix, an emitter's planes are
		// its box )
		const bool emitter = R_LightUsesEmitterPath( &vLight );
		int stagesTaken = 0;
		for( int st = 0; st < lightShader->GetNumStages(); st++ )
		{
			const shaderStage_t* stage = lightShader->GetStage( st );
			if( !regs[stage->conditionRegister] )
			{
				continue;
			}
			const int* reg = stage->color.registers;
			// TRACK J ( WP-J26, Carbon's review 1 ): a stage of an emitter at emit_texture 1 that lights nothing after R_BakeViewLight's
			// snap is skipped, as the interaction pass skips it; the light's other stages are summed by their records
			if( emitter && light->parms.emitter.textureMode == EMT_COLOR && regs[reg[0]] <= 0.0f && regs[reg[1]] <= 0.0f && regs[reg[2]] <= 0.0f )
			{
				continue;
			}
			recordLight_t rec = base;
			int stageFlags = flags;
			if( blendLight )
			{
				// GL_Color clamps a blend light's colour to 0..1 ( BlendLight; part D, Neon D10 )
				rec.color.Set( idMath::ClampFloat( 0.0f, 1.0f, regs[reg[0]] ), idMath::ClampFloat( 0.0f, 1.0f, regs[reg[1]] ), idMath::ClampFloat( 0.0f, 1.0f, regs[reg[2]] ), idMath::ClampFloat( 0.0f, 1.0f, regs[reg[3]] ) );
			}
			else
			{
				rec.color.Set( LIGHTGRID_BAKE_LIGHT_SCALE * regs[reg[0]], LIGHTGRID_BAKE_LIGHT_SCALE * regs[reg[1]], LIGHTGRID_BAKE_LIGHT_SCALE * regs[reg[2]], base.color.w );
			}
			if( stage->texture.hasMatrix && !emitter && !blendLight )
			{
				float matrix[16];
				RB_GetShaderTextureMatrix( regs.Ptr(), &stage->texture, matrix );
				idPlane planes[3];
				for( int p = 0; p < 3; p++ )
				{
					planes[p] = idPlane( rec.lightProject[p].x, rec.lightProject[p].y, rec.lightProject[p].z, rec.lightProject[p].w );
				}
				RB_BakeTextureMatrixIntoTexgen( planes, matrix );
				for( int p = 0; p < 2; p++ )
				{
					rec.lightProject[p] = planes[p].ToVec4();
				}
				// the matrix moves the image, not the light: the legacy pass draws only inside the light's volume
				// ( its scissor, depth bounds and interaction culling ), so the shade tests the planes without it
				stageFlags |= RB_LIGHT_MATRIX;
				stats.lightMatrixRecords++;
			}
			if( stagesTaken > 0 )
			{
				stats.lightStageRecords++;
			}
			stagesTaken++;

			rbLight_t gl;
			memset( &gl, 0, sizeof( gl ) );
			gl.originFlags = idVec4( light->globalLightOrigin.x, light->globalLightOrigin.y, light->globalLightOrigin.z, 0.0f );
			memcpy( &gl.originFlags.w, &stageFlags, sizeof( stageFlags ) );
			gl.volumeS = base.lightProject[0];
			gl.volumeT = base.lightProject[1];
			gl.boundsMin = idVec4( b[0].x, b[0].y, b[0].z, radius );
			gl.boundsMax = idVec4( b[1].x, b[1].y, b[1].z, 0.0f );
			gl.color = idVec4( rec.color.x, rec.color.y, rec.color.z, 0.0f );
			// an emitter's light is its curve: the interaction pass binds white images, the record's EMEvaluate reads none
			gl.ext[0] = R_RayBakeImage( emitter ? globalImages->whiteImage : stage->texture.image, globalImages->whiteImage );
			gl.ext[1] = R_RayBakeImage( emitter ? globalImages->whiteImage : vLight.falloffImage, globalImages->whiteImage );
			gl.ext[2] = ( uint32 )light->parms.lightId;
			if( blendLight && R_RayBakeBlendWord( stage->drawStateBits ) < 0 )
			{
				stats.stagesBlendUnknown++;		// a blend the bake does not take: the stage is left out ( not a black )
				continue;
			}
			gl.ext[3] = blendLight ? ( uint32 )R_RayBakeBlendWord( stage->drawStateBits ) : 0;
			g.lights.Append( gl );
			g.records.Append( rec );
			lightOfRecord.Append( l );
			lightBounds.Append( b );
			stats.lightsRecorded++;

			const int areaBase = lightAreas.Num();
			lightAreas.SetNum( areaBase + numAreas );
			memset( lightAreas.Ptr() + areaBase, 0, numAreas );
			const int cachedAreaStart = rb.cachedModLightAreas.Num();
			for( const areaReference_t* ref = light->references; ref != NULL; ref = ref->ownerNext )
			{
				if( ref->area != NULL && ref->area->areaNum >= 0 && ref->area->areaNum < numAreas )
				{
					// review stage 2 ( half B, 1 ): R_AddSingleLight's cull ( tr_frontend_addlights.cpp ), for every kind of light: an
					// area a closed portal cuts off from the light's centre is never lit by it in a capture, whatever its shadows
					if( R_RayBakeLightAreaCutOff( world, light, ref->area->areaNum ) )
					{
						stats.lightAreasCutOff++;
						continue;
					}
					if( lightAreas[areaBase + ref->area->areaNum] == 0 )
					{
						lightAreas[areaBase + ref->area->areaNum] = 1;
						if( blendLight )
						{
							rb.cachedModLightAreas.Append( ref->area->areaNum );
						}
					}
				}
			}
			if( blendLight )
			{
				rbCachedModLight_t cml;
				cml.lightDefIndex = l;
				cml.light = gl;
				cml.record = rec;
				cml.bounds = b;
				cml.spectrum = lightShader->Spectrum();
				cml.isFogOrBlend = true;
				cml.isAmbient = false;
				cml.areaOffset = cachedAreaStart;
				cml.areaCount = rb.cachedModLightAreas.Num() - cachedAreaStart;
				rb.cachedModLights.Append( cml );
			}
		}
	}
	stats.lights = g.records.Num();

	idList<int, TAG_RENDER> entityAreas;
	for( int e = 0; e < world->entityDefs.Num(); e++ )
	{
		const idRenderEntityLocal* def = world->entityDefs[e];
		if( def == NULL )
		{
			continue;
		}
		stats.entities++;
		const renderEntity_t& parms = def->parms;
		if( parms.hModel == NULL || parms.callback != NULL || parms.hModel->IsDynamicModel() != DM_STATIC )
		{
			stats.dynamicEntities++;		// md5 models, particles, anything made each frame ( RB-2 )
			continue;
		}
		if( parms.weaponDepthHack || parms.allowSurfaceInViewID != 0 || parms.xrayIndex == 2 )
		{
			stats.viewOnlyEntities++;		// a view's own models ( RB-3 )
			continue;
		}
		// H7 ( WP-E4 ): exclude dynamic destructible / GPU cloth / debris props from static ray-bake scene
		if( ( parms.entityFlags & ( RE_FLAG_NO_STATIC_SHADOW_CACHE | RE_FLAG_GPU_CLOTH | RE_FLAG_DEBRIS_PIECE ) ) != 0 )
		{
			continue;
		}
		stats.staticEntities++;

		const bool mirrored = parms.axis.Determinant() < 0.0f;
		const bool worldModel = parms.hModel->IsStaticWorldModel();		// review stage 2: an area model ( the BSP's surfaces )
		const int worldAreaNum = ( worldModel && world->HasEmissivePanels() ) ? world->AreaNumForWorldModel( parms.hModel ) : -1;
		if( mirrored )
		{
			stats.mirroredEntities++;
		}

		entityAreas.SetNum( 0 );
		for( const areaReference_t* ref = def->entityRefs; ref != NULL; ref = ref->ownerNext )
		{
			if( ref->area != NULL && ref->area->areaNum >= 0 && ref->area->areaNum < numAreas )
			{
				entityAreas.AddUnique( ref->area->areaNum );
			}
		}

		// the light this entity's surfaces do not shadow ( R_AddSingleModel: suppressShadowInLightID against the light's lightId )
		const uint32 spares = ( uint32 )parms.suppressShadowInLightID;

		const idRenderModel* model = parms.hModel;
		for( int s = 0; s < model->NumSurfaces(); s++ )
		{
			const modelSurface_t* surf = model->Surface( s );
			const srfTriangles_t* tri = surf->geometry;
			if( tri == NULL || tri->numIndexes == 0 || surf->shader == NULL )
			{
				continue;
			}
			stats.surfaces++;

			// tr_frontend_addmodels.cpp's choice of the surface's material, at a view's distance of 0
			const idMaterial* shader = surf->shader;
			if( shader->IsLOD() )
			{
				stats.surfacesLod++;
				if( !shader->IsLODVisibleForDistance( 0.0f, r_lodMaterialDistance.GetFloat() ) )
				{
					continue;
				}
			}
			if( !shader->IsDrawn() && !shader->SurfaceCastsShadow() )
			{
				stats.surfacesNotDrawn++;
				continue;
			}
			if( parms.customShader != NULL )
			{
				if( shader->Deform() )
				{
					stats.surfacesDeform++;
					continue;
				}
				shader = parms.customShader;
			}
			else if( parms.customSkin != NULL )
			{
				shader = parms.customSkin->RemapShaderBySkin( shader );
				if( shader == NULL || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
				{
					stats.surfacesNotDrawn++;
					continue;
				}
			}

			// what the design leaves out ( RB-2 ): deforms ( autosprites, tubes, flares ... ), post-process surfaces
			if( shader->Deform() != DFRM_NONE )
			{
				stats.surfacesDeform++;
				continue;
			}
			if( shader->GetSort() >= SS_POST_PROCESS )
			{
				stats.surfacesPost++;
				continue;
			}
			if( tri->verts == NULL || tri->indexes == NULL )
			{
				stats.surfacesNoCpuCopy++;
				continue;
			}

			int vis = RB_VIS_NONE;
			if( shader->IsDrawn() )
			{
				if( shader->Coverage() == MC_OPAQUE )
				{
					vis = RB_VIS_OPAQUE;
				}
				else if( shader->Coverage() == MC_PERFORATED )
				{
					vis = RB_VIS_ALPHA;
				}
				else
				{
					// a translucent surface counts when each of its stages only adds ( a lamp's glow, a beam )
					bool additive = shader->GetNumStages() > 0;
					for( int st = 0; st < shader->GetNumStages(); st++ )
					{
						const uint64 bits = shader->GetStage( st )->drawStateBits;
						const uint64 src = bits & GLS_SRCBLEND_BITS;
						const uint64 dst = bits & GLS_DSTBLEND_BITS;
						if( dst != GLS_DSTBLEND_ONE || ( src != GLS_SRCBLEND_ONE && src != GLS_SRCBLEND_SRC_ALPHA ) || ( bits & GLS_BLENDOP_BITS ) != GLS_BLENDOP_ADD )
						{
							additive = false;
						}
					}
					// part E: a filter ( a stain decal ): every stage unlit, explicit texture coordinates, no program of its own,
					// added by a blend whose source factor is zero or the destination's colour, so the stage is the colour below
					// times a slope ( RB_BlendSlope ) and the stages commute: drawn over the hit in any order. A lit decal or
					// glass stays left out. Neon's review: only a sort at or before SS_DECAL ( drawn before the additive surfaces,
					// which the shade adds after the filters ), no alpha test, the depth test LESS or EQUAL, no portal sky
					bool filterOnly = shader->GetNumStages() > 0 && shader->GetSort() <= SS_DECAL && !shader->IsPortalSky();
					for( int st = 0; st < shader->GetNumStages() && filterOnly; st++ )
					{
						const shaderStage_t* stage = shader->GetStage( st );
						const uint64 bits = stage->drawStateBits;
						const uint64 src = bits & GLS_SRCBLEND_BITS;
						const uint64 depthFunc = bits & GLS_DEPTHFUNC_BITS;
						if( stage->lighting != SL_AMBIENT || stage->newStage != NULL || stage->texture.texgen != TG_EXPLICIT || stage->texture.cinematic != NULL ||
								stage->hasAlphaTest || ( depthFunc != GLS_DEPTHFUNC_LESS && depthFunc != GLS_DEPTHFUNC_EQUAL ) ||
								( src != GLS_SRCBLEND_ZERO && src != GLS_SRCBLEND_DST_COLOR ) || R_RayBakeBlendWord( bits ) < 0 )
						{
							filterOnly = false;
						}
					}
					if( filterOnly )
					{
						stats.surfacesFilter++;		// counted with rayNoFilter too ( then left out below )
					}
					filterOnly = filterOnly && rb.drawFilters;
					if( additive )
					{
						vis = RB_VIS_ADDITIVE;
					}
					else if( filterOnly )
					{
						vis = RB_VIS_FILTER;
					}
					else
					{
						stats.surfacesTranslucent++;		// glass and other blends ( RB-2 )
						vis = RB_VIS_LEFTOUT;				// part D: kept for the census's count only ( never drawn, never casts )
						const int m = rb.leftOutMaterials.FindIndex( shader );
						if( m >= 0 )
						{
							rb.leftOutCounts[m]++;
						}
						else
						{
							rb.leftOutMaterials.Append( shader );
							rb.leftOutCounts.Append( 1 );
						}
					}
				}
			}
			// tr_frontend_addmodels.cpp's caster rule; translucent surfaces never cast ( ShadowMapPassFast )
			const bool caster = shader->Coverage() != MC_TRANSLUCENT && !parms.noShadow &&
								( shader->SurfaceCastsShadow() || ( r_forceShadowMapsOnAlphaTestedSurfaces.GetBool() && shader->Coverage() == MC_PERFORATED ) );
			if( vis == RB_VIS_NONE && !caster )
			{
				continue;
			}

			// part C: the material at the bake's time ( tr_frontend_addmodels.cpp's registers: the entity's parms, the view's
			// globals, the entity's time group )
			regs.SetNum( Max( 1, shader->GetNumRegisters() ) );
			const float* surfaceParms = parms.shaderParms;
			float generatedParms[MAX_ENTITY_SHADER_PARMS];
			if( parms.referenceShader != NULL )
			{
				// R_SetupDrawSurfShader: a reference shader's first stage colour becomes the entity's parms 0 to 2
				float refRegs[MAX_EXPRESSION_REGISTERS];
				parms.referenceShader->EvaluateRegisters( refRegs, parms.shaderParms, view.shaderParms, view.time[parms.timeGroup] * 0.001f, parms.referenceSound );
				const shaderStage_t* refStage = parms.referenceShader->GetStage( 0 );
				memcpy( generatedParms, parms.shaderParms, sizeof( generatedParms ) );
				generatedParms[0] = refRegs[refStage->color.registers[0]];
				generatedParms[1] = refRegs[refStage->color.registers[1]];
				generatedParms[2] = refRegs[refStage->color.registers[2]];
				surfaceParms = generatedParms;
			}
			// WP-E4 ( Wave 2C ): apply func_emissive panel dials on world area surfaces
			const emissivePanel_t* emissivePanel = ( worldAreaNum >= 0 ) ? world->FindEmissivePanelForAreaSurface( worldAreaNum, s ) : NULL;
			if( emissivePanel != NULL )
			{
				if( surfaceParms != generatedParms )
				{
					memcpy( generatedParms, parms.shaderParms, sizeof( generatedParms ) );
				}
				generatedParms[0] = emissivePanel->color.x;
				generatedParms[1] = emissivePanel->color.y;
				generatedParms[2] = emissivePanel->color.z;
				generatedParms[SHADERPARM_EMISSIVE_SCALE] = emissivePanel->scale - 1.0f;
				generatedParms[SHADERPARM_EMISSIVE_BAKE] = emissivePanel->bake - 1.0f;
				surfaceParms = generatedParms;
			}
			shader->EvaluateRegisters( regs.Ptr(), surfaceParms, view.shaderParms, view.time[parms.timeGroup] * 0.001f, parms.referenceSound );
			// review stage 1 ( Neon N4 ): an opaque or perforated surface whose every stage is conditioned off draws nothing in
			// the capture ( FillDepthBufferGeneric's skip, RenderBackend.cpp ), so it is not a visible hit here; it still casts
			if( vis == RB_VIS_OPAQUE || vis == RB_VIS_ALPHA )
			{
				bool anyStageOn = false;
				for( int st = 0; st < shader->GetNumStages() && !anyStageOn; st++ )
				{
					anyStageOn = ( regs[shader->GetStage( st )->conditionRegister] != 0.0f );
				}
				if( !anyStageOn )
				{
					stats.surfacesConditionedOff++;
					vis = RB_VIS_NONE;
					if( !caster )
					{
						continue;
					}
				}
			}
			const uint32 alpha = R_RayBakeAlpha( shader, regs.Ptr(), g.alphas, stats );
			// an alpha-tested caster that is not drawn, or a caster that spares a light, goes to a non-opaque instance
			const bool special = ( spares != 0 && caster ) || ( alpha != RB_NO_INDEX && vis == RB_VIS_NONE );
			if( spares != 0 && caster )
			{
				stats.surfacesSpare++;
			}
			if( shader->GetAnisotropy() != 0.0f && vis != RB_VIS_NONE )
			{
				stats.surfacesAniso++;
			}

			const cullType_t cull = shader->GetCullType();
			const bool twoSided = ( cull == CT_TWO_SIDED );
			const bool flip = ( cull == CT_BACK_SIDED ) != mirrored;
			if( twoSided )
			{
				stats.twoSidedSurfaces++;
			}
			if( cull == CT_BACK_SIDED )
			{
				stats.backSidedSurfaces++;
			}

			// review stage 2 ( Neon ): a lit two-sided material is front-sided by now and its model holds a reversed coplanar twin
			// ( ShouldCreateBackSides ): its back face is the twin's front, never a wall's back; it stays out of the world's run
			const bool worldBackCat = worldModel && !shader->ShouldCreateBackSides() && vis == RB_VIS_OPAQUE && !special && !twoSided;
			const int category = ( ( ( vis * 2 + ( caster ? 1 : 0 ) ) * 2 + ( twoSided ? 1 : 0 ) ) * 2 + ( special ? 1 : 0 ) ) + ( worldBackCat ? RB_BASE_CATEGORIES : 0 );
			rbCategory_t& cat = cats[category];
			if( worldBackCat )
			{
				stats.worldBackSurfaces++;
			}
			const uint32 surfaceIndex = g.surfaces.Num();
			const uint32 firstVert = cat.verts.Num();

			idBounds bounds;
			bounds.Clear();
			// review stage 2 ( half A, finding 3 ): the lists grow by doubling; SetNum to the exact size and idList's granularity of
			// 16 copied every element on every surface ( quadratic in a category's triangles: 1.3 s on mc_underground )
			R_RayBakeReserve( cat.verts, firstVert + tri->numVerts );
			R_RayBakeReserve( cat.attribs, firstVert + tri->numVerts );
			R_RayBakeReserve( cat.indexes, cat.indexes.Num() + tri->numIndexes );
			R_RayBakeReserve( cat.tris, cat.tris.Num() + tri->numIndexes / 3 );
			cat.verts.SetNum( firstVert + tri->numVerts );
			cat.attribs.SetNum( firstVert + tri->numVerts );
			for( int v = 0; v < tri->numVerts; v++ )
			{
				const idDrawVert& dv = tri->verts[v];
				const idVec3 w = parms.origin + dv.xyz * parms.axis;
				cat.verts[firstVert + v] = w;
				bounds.AddPoint( w );

				// the interaction vertex stage's frame ( interaction.vs.hlsl ): the bytes decoded, not normalised, the
				// bitangent formed in the model's frame; then turned into the world by the entity's axis
				const idVec3 n( VERTEX_BYTE_TO_FLOAT( dv.normal[0] ), VERTEX_BYTE_TO_FLOAT( dv.normal[1] ), VERTEX_BYTE_TO_FLOAT( dv.normal[2] ) );
				const idVec3 t( VERTEX_BYTE_TO_FLOAT( dv.tangent[0] ), VERTEX_BYTE_TO_FLOAT( dv.tangent[1] ), VERTEX_BYTE_TO_FLOAT( dv.tangent[2] ) );
				const idVec3 bt = n.Cross( t ) * VERTEX_BYTE_TO_FLOAT( dv.tangent[3] );
				const idVec3 nw = n * parms.axis;
				const idVec3 tw = t * parms.axis;
				const idVec3 bw = bt * parms.axis;
				const idVec2 st = dv.GetTexCoord();
				const uint32 color = ( uint32 )dv.color[0] | ( ( uint32 )dv.color[1] << 8 ) | ( ( uint32 )dv.color[2] << 16 ) | ( ( uint32 )dv.color[3] << 24 );
				rbVertex_t& a = cat.attribs[firstVert + v];
				a.posColor.Set( w.x, w.y, w.z, 0.0f );
				memcpy( &a.posColor.w, &color, sizeof( color ) );
				a.normalS.Set( nw.x, nw.y, nw.z, st.x );
				a.tangentT.Set( tw.x, tw.y, tw.z, st.y );
				a.bitangent.Set( bw.x, bw.y, bw.z, 0.0f );
			}

			const int numTris = tri->numIndexes / 3;
			for( int t = 0; t < numTris; t++ )
			{
				uint32 i0 = tri->indexes[t * 3 + 0];
				uint32 i1 = tri->indexes[t * 3 + 1];
				uint32 i2 = tri->indexes[t * 3 + 2];
				if( flip )
				{
					SwapValues( i1, i2 );
				}
				cat.indexes.Append( firstVert + i0 );
				cat.indexes.Append( firstVert + i1 );
				cat.indexes.Append( firstVert + i2 );

				const idVec3& a = cat.verts[firstVert + i0];
				const idVec3& b = cat.verts[firstVert + i1];
				const idVec3& c = cat.verts[firstVert + i2];
				idVec3 n = ( c - a ).Cross( b - a );		// Doom's outward normal ( R_DeriveNormalsAndTangents )
				if( n.LengthSqr() > 1e-20f ) { n.Normalize(); } else { n.Set( 0.0f, 0.0f, 1.0f ); }		// review stage 2 ( half A, note 6 ): no NaN for a zero-area triangle
				idVec4 rec( n.x, n.y, n.z, 0.0f );
				memcpy( &rec.w, &surfaceIndex, sizeof( surfaceIndex ) );
				cat.tris.Append( rec );
			}

			// the lights that reach the surface: bounds that meet and an area in common ( the engine's pairing,
			// R_CullModelBoundsToLight's frustum test left to the shade's per-hit test, LL_RecordPlanes )
			rbSurface_t rs;
			memset( &rs, 0, sizeof( rs ) );
			rs.firstLight = g.lightList.Num();
			rs.numLights = 0;
			rs.alpha = alpha;
			rs.spares = spares;
			uint32 surfaceFlags = 0;
			for( int r = 0; r < lightOfRecord.Num(); r++ )
			{
				const idMaterial* lightShader = world->lightDefs[lightOfRecord[r]]->lightShader;
				if( !lightBounds[r].IntersectsBounds( bounds ) || lightShader->Spectrum() != shader->Spectrum() )
				{
					continue;
				}
				// a surface no light draws on ( an unlit material ) takes no light, blend lights included ( Interaction.cpp:
				// the interactions of a surface that does not receive lighting are empty )
				if( !shader->ReceivesLighting() || vis == RB_VIS_LEFTOUT || vis == RB_VIS_FILTER )	// part D: a left-out surface is never shaded; part E: nor a filter
				{
					continue;
				}
				bool shared = false;
				for( int a = 0; a < entityAreas.Num() && !shared; a++ )
				{
					shared = lightAreas[r * numAreas + entityAreas[a]] != 0;
				}
				if( !shared )
				{
					continue;
				}
				g.lightList.Append( r );
				rs.numLights++;
				surfaceFlags |= ( lightShader->IsBlendLight() || lightShader->IsFogLight() ) ? RB_SURF_BLEND_LIGHT : lightShader->IsAmbientLight() ? RB_SURF_AMBIENT_LIGHT : 0;	// part D: fog lights in the PBR pass's tail too
			}
			// the interactions only where the surface is drawn lit: a caster that is not drawn has none
			rs.firstInter = g.inters.Num();
			if( vis == RB_VIS_OPAQUE || vis == RB_VIS_ALPHA )
			{
				R_RayBakeInteractions( shader, regs.Ptr(), g.inters, stats );
			}
			rs.numInter = g.inters.Num() - rs.firstInter;
			if( twoSided )
			{
				surfaceFlags |= RB_SURF_TWO_SIDED;
			}
			if( vis == RB_VIS_FILTER && shader->TestMaterialFlag( MF_POLYGONOFFSET ) )
			{
				surfaceFlags |= RB_SURF_POLYGON_OFFSET;
			}
			// review stage 2: a world surface of the back-face query carries its area + 1 in bits 22 to 31 ( 0: none, or over
			// 1022 areas ): the trace blackens a back face only of another area than the probe's own ( RB_SURF_AREA_SHIFT )
			if( worldBackCat && entityAreas.Num() == 1 && entityAreas[0] < RB_SURF_AREA_MAX )
			{
				surfaceFlags |= ( uint32 )( entityAreas[0] + 1 ) << RB_SURF_AREA_SHIFT;
			}
			rs.numInter |= surfaceFlags;		// the flags above 16 bits ( raybake.inc.hlsl RB_SURF_* )
			// bite 8: the unlit stages of a drawn surface; an additive surface's stages are all unlit
			rs.firstStage = g.stages.Num();
			if( vis != RB_VIS_NONE && vis != RB_VIS_LEFTOUT && !shader->IsPortalSky() )	// part D: nor a left-out one
			{
				// part F: sky stages only on a surface the shade colours itself ( an additive or filter surface's stages are summed
				// or multiplied in the trace by RB_AdditiveColor and RB_FilterSlope, which read 2D stages only )
				R_RayBakeUnlitStages( shader, regs.Ptr(), parms, view, vis == RB_VIS_OPAQUE || vis == RB_VIS_ALPHA, g.stages, stats );
			}
			rs.numStage = g.stages.Num() - rs.firstStage;
			g.surfaces.Append( rs );

			rbCachedSurf_t cs;
			cs.baseSurf = rs;
			cs.baseSurf.firstLight = 0;
			cs.baseSurf.numLights = 0;
			cs.baseSurf.numInter &= ~( RB_SURF_BLEND_LIGHT | RB_SURF_AMBIENT_LIGHT );
			cs.bounds = bounds;
			cs.spectrum = shader->Spectrum();
			cs.canReceiveLight = shader->ReceivesLighting() && vis != RB_VIS_LEFTOUT && vis != RB_VIS_FILTER;
			rb.cachedSurfs.Append( cs );

			// part D: what the ambient pass's area rule needs ( tr_frontend_addmodels.cpp: the area of the surface bounds'
			// centre if the entity references it, else the first referenced area with a grid ); a surface that receives no
			// light gets no grid there ( -2 )
			int centreArea = -2;
			if( shader->ReceivesLighting() )
			{
				const idVec3 surfaceCenter = parms.origin + tri->bounds.GetCenter() * parms.axis;
				centreArea = world->PointInArea( surfaceCenter );
			}
			rb.surfaceCentreArea.Append( centreArea );
			rb.surfaceRefFirst.Append( rb.surfaceRefAreas.Num() );
			rb.surfaceRefCount.Append( entityAreas.Num() );
			rb.surfaceRefAreas.Append( entityAreas );

			stats.surfacesKept++;
			stats.byVisibility[vis]++;
			if( caster )
			{
				stats.casterSurfaces++;
			}
			stats.triangles += numTris;
			stats.vertexes += tri->numVerts;
		}
	}

	// part G ( the director's ruling 2 ): a capture's view floods through open portals only, so behind a closed areaportal
	// ( PS_BLOCK_VIEW, a shut door ) it draws nothing: black, at the far plane. The rays copy that picture: every closed
	// portal's winding is a black surface in the scene, seen from both sides, drawn by the primary rays only ( it casts no
	// shadow: the capture's shadow maps ignore portals ), unlit, with no stage, no light and no grid area, so it is black in every
	// bounce. raySeeClosedPortals leaves them out ( the rays see the room beyond, as before part G ). Portals the capture closes
	// for being fogged out ( R_PortalIsFoggedOut ) are not copied
	{
		const int category = ( ( RB_VIS_PORTAL * 2 + 0 ) * 2 + 1 ) * 2 + 0;		// the portal query's, no caster, two-sided, not special
		rbCategory_t& cat = cats[category];
		for( int p = 0; p < world->numInterAreaPortals; p++ )
		{
			const doublePortal_t& dp = world->doublePortals[p];
			if( ( dp.blockingBits & PS_BLOCK_VIEW ) == 0 || dp.portals[0] == NULL || dp.portals[0]->w == NULL )
			{
				continue;
			}
			const idWinding& w = *dp.portals[0]->w;
			if( w.GetNumPoints() < 3 )
			{
				continue;
			}
			stats.closedPortals++;
			if( !rb.blockClosedPortals )
			{
				continue;		// Neon G4: counted with raySeeClosedPortals too
			}
			stats.surfaces++;		// Neon G6
			stats.twoSidedSurfaces++;
			const uint32 surfaceIndex = g.surfaces.Num();
			const uint32 firstVert = cat.verts.Num();
			const idVec3 pn = dp.portals[0]->plane.Normal();
			cat.verts.SetNum( firstVert + w.GetNumPoints() );
			cat.attribs.SetNum( firstVert + w.GetNumPoints() );
			for( int v = 0; v < w.GetNumPoints(); v++ )
			{
				const idVec3 pos = w[v].ToVec3();
				cat.verts[firstVert + v] = pos;
				rbVertex_t& a = cat.attribs[firstVert + v];
				memset( &a, 0, sizeof( a ) );
				a.posColor.Set( pos.x, pos.y, pos.z, 0.0f );
				a.normalS.Set( pn.x, pn.y, pn.z, 0.0f );
			}
			for( int v = 1; v + 1 < w.GetNumPoints(); v++ )
			{
				cat.indexes.Append( firstVert );
				cat.indexes.Append( firstVert + v );
				cat.indexes.Append( firstVert + v + 1 );
				const idVec3& a = cat.verts[firstVert];
				const idVec3& b = cat.verts[firstVert + v];
				const idVec3& c = cat.verts[firstVert + v + 1];
				idVec3 n = ( c - a ).Cross( b - a );
				n.Normalize();
				idVec4 rec( n.x, n.y, n.z, 0.0f );
				memcpy( &rec.w, &surfaceIndex, sizeof( surfaceIndex ) );
				cat.tris.Append( rec );
				stats.triangles++;
			}
			rbSurface_t rs;
			memset( &rs, 0, sizeof( rs ) );
			rs.firstLight = g.lightList.Num();
			rs.firstInter = g.inters.Num();
			rs.numInter = RB_SURF_TWO_SIDED;
			rs.alpha = RB_NO_INDEX;
			rs.firstStage = g.stages.Num();
			g.surfaces.Append( rs );
			rbCachedSurf_t cs;
			cs.baseSurf = rs;
			cs.baseSurf.firstLight = 0;
			cs.baseSurf.numLights = 0;
			cs.bounds.Clear();
			cs.spectrum = 0;
			cs.canReceiveLight = false;
			rb.cachedSurfs.Append( cs );
			rb.surfaceCentreArea.Append( -2 );		// receives no light: no grid in a later bounce
			rb.surfaceRefFirst.Append( rb.surfaceRefAreas.Num() );
			rb.surfaceRefCount.Append( 0 );
			stats.surfacesKept++;
			stats.byVisibility[RB_VIS_PORTAL]++;
			stats.vertexes += w.GetNumPoints();
		}
	}
	stats.lightListEntries = g.lightList.Num();
	stats.images = rb.images.Num();
}

/*
==================
R_RayBakeBuildScene
==================
*/
bool R_RayBakeBuildScene( idRenderWorldLocal* world, const renderView_t& view, bool printInfo, const rayBakeLightFilter_t* filter, bool drawFilters, bool drawSky, bool blockClosedPortals, int worldBackMode, bool preloadAllLightImages )
{
	R_RayBakeRelease( false );

	if( !R_RayBakeAvailable( true ) )
	{
		return false;
	}

	nvrhi::IDevice* device = deviceManager->GetDevice();
	memset( &rb.stats, 0, sizeof( rb.stats ) );
	rb.drawFilters = drawFilters;		// part E: before the CPU side sorts the surfaces
	rb.drawSky = drawSky;				// part F
	rb.blockClosedPortals = blockClosedPortals;	// part G
	rb.blackWorldBack = worldBackMode != 0;		// review stage 2: 0 raySeeWorldBackFaces, 1 another area than the probe's ( default ), 2 rayWorldBackAll
	rb.worldBackAll = worldBackMode == 2;
	rb.world = world;							// review stage 2: the probes' areas in the trace
	rb.gpuKiBBefore = R_RayBakeProcessGpuKiB();
	rb.gpuKiBPeak = rb.gpuKiBBefore;

	// the bake's command list is open from here: an image the map's load left unloaded is loaded on it while gathering
	nvrhi::CommandListParameters clp;
	clp.setScratchChunkSize( 32 * 1024 * 1024 );
	clp.setUploadChunkSize( 4 * 1024 * 1024 );
	rb.cmd = device->createCommandList( clp );
	rb.cmd->open();
	rb.cmdOpen = true;

	const uint64 gatherStart = Sys_Microseconds();
	struct rbCategoriesHolder_t
	{
		rbCategory_t* p;
		~rbCategoriesHolder_t()
		{
			delete[] p;
		}
	} catsHolder = { new rbCategory_t[RB_CATEGORIES] };		// freed on an error's way out too
	rbCategory_t* cats = catsHolder.p;
	rbGather_t g;
	rb.images.Clear();
	rb.cubes.Clear();		// part F
	rb.leftOutMaterials.Clear();
	rb.leftOutCounts.Clear();
	rb.surfaceCentreArea.Clear();
	rb.surfaceRefFirst.Clear();
	rb.surfaceRefCount.Clear();
	rb.surfaceRefAreas.Clear();
	rb.cachedSurfs.Clear();
	rb.cachedModLights.Clear();
	rb.cachedModLightAreas.Clear();
	rb.tableSlotTex.Clear();
	rb.bounceAtlasSizes.Clear();
	R_RayBakeGather( world, view, cats, g, rb.stats, filter, preloadAllLightImages );
	// part D: the BRDF table the bounce reads ( ambient_lightgrid_IBL's t_BrdfLut ), the fog lights, the light filter
	rb.brdfLutImage = R_RayBakeImage( globalImages->brdfLutImage, globalImages->whiteImage );
	// part F ( Neon F1 ): the cube slots' stand-in when the scene has no sky cube: a 1 x 1 cube of the bake's own, never read
	// ( an engine image could fall back to a 2D default and break the slots' cube view )
	if( rb.cubes.Num() == 0 )
	{
		nvrhi::TextureDesc cd;
		cd.width = 1;
		cd.height = 1;
		cd.arraySize = 6;
		cd.dimension = nvrhi::TextureDimension::TextureCube;
		cd.format = nvrhi::Format::RGBA8_UNORM;
		cd.debugName = "RayBake/StandInCube";
		cd.initialState = nvrhi::ResourceStates::ShaderResource;
		cd.keepInitialState = true;
		rb.dummyCube = device->createTexture( cd );
		if( rb.dummyCube == NULL )
		{
			common->Printf( "rays: the stand-in cube could not be made\n" );
			return false;
		}
	}
	rb.numFogs = g.fogs.Num();
	rb.numAreas = world->NumAreas();
	rb.lightsOnly = ( filter != NULL && filter->lightsOnly );
	if( filter != NULL && filter->lightDefs != NULL )
	{
		common->Printf( "rays: light filter: %i lights taken, %i left out%s\n", filter->lightDefs->Num(), rb.stats.lightsFiltered,
						rb.lightsOnly ? "; the lights alone through the chain ( no unlit stage, additive surface or fog colour adds )" : "" );
		for( int l = 0; l < world->lightDefs.Num() && !filter->quiet; l++ )		// TRACK J ( WP-J29 ): quiet
		{
			const idRenderLightLocal* light = world->lightDefs[l];
			if( light != NULL && light->lightShader != NULL )
			{
				common->Printf( "rays: light filter: light def %i at ( %.1f %.1f %.1f ) %s: %s\n", l, light->globalLightOrigin.x, light->globalLightOrigin.y, light->globalLightOrigin.z,
								light->lightShader->GetName(), filter->lightDefs->FindIndex( l ) >= 0 ? "taken" : "left out" );
			}
		}
	}
	const idList<rbSurface_t, TAG_RENDER>& surfaces = g.surfaces;
	const idList<uint32, TAG_RENDER>& lightList = g.lightList;
	const idList<rbLight_t, TAG_RENDER>& lights = g.lights;
	const uint64 gatherEnd = Sys_Microseconds();
	if( r_skipInteractionFastPath.GetBool() == false )
	{
		common->Printf( "rays: r_skipInteractionFastPath is 0: the capture draws the materials' fast path, the bake their stages as the slow path groups them\n" );
	}

	// the categories' places in the shared buffers
	uint64 numVerts = 0, numIndexes = 0;
	uint32 numTris = 0;
	for( int c = 0; c < RB_CATEGORIES; c++ )
	{
		cats[c].vertexOffset = numVerts * sizeof( idVec3 );
		cats[c].indexOffset = numIndexes * sizeof( uint32 );
		cats[c].firstTri = numTris;
		numVerts += cats[c].verts.Num();
		numIndexes += cats[c].indexes.Num();
		numTris += cats[c].tris.Num();
	}
	if( numTris == 0 )
	{
		common->Printf( "rays: the world has no static triangles to trace\n" );
		return false;		// the open list: R_RayBakeRelease closes and runs it
	}
	if( numTris >= ( 1u << 24 ) )
	{
		common->Printf( "rays: %u triangles: more than an instance's 24-bit index can name\n", numTris );
		return false;
	}

	rb.vertexBuffer = R_RayBakeBuffer( device, "RayBake/Vertexes", numVerts * sizeof( idVec3 ), 0, false, true, nvrhi::ResourceStates::AccelStructBuildInput );
	rb.indexBuffer = R_RayBakeBuffer( device, "RayBake/Indexes", numIndexes * sizeof( uint32 ), 0, false, true, nvrhi::ResourceStates::AccelStructBuildInput );
	rb.triBuffer = R_RayBakeBuffer( device, "RayBake/Triangles", numTris * sizeof( idVec4 ), sizeof( idVec4 ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.lightListCapacity = Max( 1, lightList.Num() );
	rb.lightCapacity = Max( 1, lights.Num() );
	rb.recordCapacity = Max( 1, g.records.Num() );
	rb.surfaceBuffer = R_RayBakeBuffer( device, "RayBake/Surfaces", surfaces.Num() * sizeof( rbSurface_t ), sizeof( rbSurface_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.lightListBuffer = R_RayBakeBuffer( device, "RayBake/LightList", ( uint64 )rb.lightListCapacity * sizeof( uint32 ), sizeof( uint32 ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.lightBuffer = R_RayBakeBuffer( device, "RayBake/Lights", ( uint64 )rb.lightCapacity * sizeof( rbLight_t ), sizeof( rbLight_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.triVertBuffer = R_RayBakeBuffer( device, "RayBake/TriangleVertexes", numTris * 16ull, 16, false, false, nvrhi::ResourceStates::ShaderResource );
	rb.vertexAttribBuffer = R_RayBakeBuffer( device, "RayBake/VertexAttributes", numVerts * sizeof( rbVertex_t ), sizeof( rbVertex_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.interBuffer = R_RayBakeBuffer( device, "RayBake/Interactions", g.inters.Num() * sizeof( rbInter_t ), sizeof( rbInter_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.alphaBuffer = R_RayBakeBuffer( device, "RayBake/AlphaTests", g.alphas.Num() * sizeof( rbAlpha_t ), sizeof( rbAlpha_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.recordBuffer = R_RayBakeBuffer( device, "RayBake/LightRecords", ( uint64 )rb.recordCapacity * sizeof( recordLight_t ), sizeof( recordLight_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.stageBuffer = R_RayBakeBuffer( device, "RayBake/Stages", g.stages.Num() * sizeof( rbStage_t ), sizeof( rbStage_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	// part D: one element at least ( R_RayBakeBuffer ); the areas' and surfaces' entries are filled for each later bounce
	rb.fogBuffer = R_RayBakeBuffer( device, "RayBake/Fogs", g.fogs.Num() * sizeof( rbFog_t ), sizeof( rbFog_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.gridAreaBuffer = R_RayBakeBuffer( device, "RayBake/GridAreas", rb.numAreas * sizeof( rbGridArea_t ), sizeof( rbGridArea_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.surfaceAreaBuffer = R_RayBakeBuffer( device, "RayBake/SurfaceAreas", surfaces.Num() * sizeof( uint32 ), sizeof( uint32 ), false, false, nvrhi::ResourceStates::ShaderResource );
	{
		idList<rbGridArea_t, TAG_RENDER> noAreas;
		noAreas.SetNum( Max( 1, rb.numAreas ) );
		memset( noAreas.Ptr(), 0, noAreas.Num() * sizeof( rbGridArea_t ) );
		R_RayBakeWrite( rb.cmd, rb.gridAreaBuffer, noAreas.Ptr(), rb.numAreas * sizeof( rbGridArea_t ) );
		idList<uint32, TAG_RENDER> noSurfaceAreas;
		noSurfaceAreas.SetNum( Max( 1, surfaces.Num() ) );
		for( int i = 0; i < noSurfaceAreas.Num(); i++ )
		{
			noSurfaceAreas[i] = RB_NO_INDEX;
		}
		R_RayBakeWrite( rb.cmd, rb.surfaceAreaBuffer, noSurfaceAreas.Ptr(), surfaces.Num() * sizeof( uint32 ) );
		R_RayBakeWrite( rb.cmd, rb.fogBuffer, g.fogs.Ptr(), g.fogs.Num() * sizeof( rbFog_t ) );
	}

	// the categories go into one array each first: a few writes, not a few a category
	{
		idList<idVec3, TAG_RENDER> allVerts;
		idList<rbVertex_t, TAG_RENDER> allAttribs;
		idList<uint32, TAG_RENDER> allIndexes;
		idList<idVec4, TAG_RENDER> allTris;
		idList<uint32, TAG_RENDER> allTriVerts;		// four a triangle: its vertexes in the whole vertex array, in the BLAS's order
		allVerts.SetNum( ( int )numVerts );
		allAttribs.SetNum( ( int )numVerts );
		allIndexes.SetNum( ( int )numIndexes );
		allTris.SetNum( ( int )numTris );
		allTriVerts.SetNum( ( int )numTris * 4 );
		for( int c = 0; c < RB_CATEGORIES; c++ )
		{
			const uint32 baseVert = ( uint32 )( cats[c].vertexOffset / sizeof( idVec3 ) );
			if( cats[c].verts.Num() )
			{
				memcpy( ( byte* )allVerts.Ptr() + cats[c].vertexOffset, cats[c].verts.Ptr(), cats[c].verts.Num() * sizeof( idVec3 ) );
				memcpy( allAttribs.Ptr() + baseVert, cats[c].attribs.Ptr(), cats[c].attribs.Num() * sizeof( rbVertex_t ) );
			}
			if( cats[c].indexes.Num() )
			{
				memcpy( ( byte* )allIndexes.Ptr() + cats[c].indexOffset, cats[c].indexes.Ptr(), cats[c].indexes.Num() * sizeof( uint32 ) );
			}
			if( cats[c].tris.Num() )
			{
				memcpy( allTris.Ptr() + cats[c].firstTri, cats[c].tris.Ptr(), cats[c].tris.Num() * sizeof( idVec4 ) );
				for( int t = 0; t < cats[c].tris.Num(); t++ )
				{
					uint32* tv = allTriVerts.Ptr() + ( cats[c].firstTri + t ) * 4;
					tv[0] = baseVert + cats[c].indexes[t * 3 + 0];
					tv[1] = baseVert + cats[c].indexes[t * 3 + 1];
					tv[2] = baseVert + cats[c].indexes[t * 3 + 2];
					tv[3] = 0;
				}
			}
		}
		R_RayBakeWrite( rb.cmd, rb.vertexBuffer, allVerts.Ptr(), numVerts * sizeof( idVec3 ) );
		R_RayBakeWrite( rb.cmd, rb.indexBuffer, allIndexes.Ptr(), numIndexes * sizeof( uint32 ) );
		R_RayBakeWrite( rb.cmd, rb.triBuffer, allTris.Ptr(), numTris * sizeof( idVec4 ) );
		R_RayBakeWrite( rb.cmd, rb.triVertBuffer, allTriVerts.Ptr(), numTris * 16ull );
		R_RayBakeWrite( rb.cmd, rb.vertexAttribBuffer, allAttribs.Ptr(), numVerts * sizeof( rbVertex_t ) );
	}
	R_RayBakeWrite( rb.cmd, rb.surfaceBuffer, surfaces.Ptr(), surfaces.Num() * sizeof( rbSurface_t ) );
	R_RayBakeWrite( rb.cmd, rb.lightListBuffer, lightList.Ptr(), lightList.Num() * sizeof( uint32 ) );
	R_RayBakeWrite( rb.cmd, rb.lightBuffer, lights.Ptr(), lights.Num() * sizeof( rbLight_t ) );
	R_RayBakeWrite( rb.cmd, rb.interBuffer, g.inters.Ptr(), g.inters.Num() * sizeof( rbInter_t ) );
	R_RayBakeWrite( rb.cmd, rb.alphaBuffer, g.alphas.Ptr(), g.alphas.Num() * sizeof( rbAlpha_t ) );
	R_RayBakeWrite( rb.cmd, rb.recordBuffer, g.records.Ptr(), g.records.Num() * sizeof( recordLight_t ) );
	R_RayBakeWrite( rb.cmd, rb.stageBuffer, g.stages.Ptr(), g.stages.Num() * sizeof( rbStage_t ) );

	// one bottom-level structure a category, one instance each
	nvrhi::rt::InstanceDesc instances[RB_CATEGORIES];
	rb.numInstances = 0;
	for( int c = 0; c < RB_CATEGORIES; c++ )
	{
		const rbCategory_t& cat = cats[c];
		if( cat.tris.Num() == 0 )
		{
			continue;
		}
		const int cb = c % RB_BASE_CATEGORIES;
		const bool worldCat = c >= RB_BASE_CATEGORIES;		// review stage 2: the area models' surfaces
		const int vis = cb / 8;
		const bool caster = ( ( cb / 4 ) & 1 ) != 0;
		const bool twoSided = ( ( cb / 2 ) & 1 ) != 0;
		const bool special = ( cb & 1 ) != 0;		// non-opaque for the candidate loops ( a spared light, an undrawn alpha-tested caster )

		nvrhi::rt::GeometryTriangles triangles;
		triangles.setVertexBuffer( rb.vertexBuffer ).setVertexOffset( cat.vertexOffset ).setVertexFormat( nvrhi::Format::RGB32_FLOAT )
		.setVertexStride( sizeof( idVec3 ) ).setVertexCount( cat.verts.Num() )
		.setIndexBuffer( rb.indexBuffer ).setIndexOffset( cat.indexOffset ).setIndexFormat( nvrhi::Format::R32_UINT ).setIndexCount( cat.indexes.Num() );
		nvrhi::rt::GeometryDesc geometry;
		geometry.setTriangles( triangles );
		// a non-opaque triangle is reported once a ray: the additive query counts every candidate ( Neon, part B review )
		geometry.setFlags( ( ( vis == RB_VIS_OPAQUE || vis == RB_VIS_NONE ) && !special ) ? nvrhi::rt::GeometryFlags::Opaque : nvrhi::rt::GeometryFlags::NoDuplicateAnyHitInvocation );

		nvrhi::rt::AccelStructDesc blasDesc;
		blasDesc.setDebugName( va( "RayBake/BLAS%i", c ) );
		blasDesc.addBottomLevelGeometry( geometry );
		blasDesc.setBuildFlags( nvrhi::rt::AccelStructBuildFlags::PreferFastTrace );
		rb.blas[c] = device->createAccelStruct( blasDesc );
		rb.cmd->buildBottomLevelAccelStruct( rb.blas[c], &geometry, 1, nvrhi::rt::AccelStructBuildFlags::PreferFastTrace );

		uint32 mask = caster ? RB_MASK_CASTER : 0;
		nvrhi::rt::InstanceFlags flags = nvrhi::rt::InstanceFlags::ForceOpaque;
		if( vis == RB_VIS_OPAQUE )
		{
			mask |= RB_MASK_OPAQUE;
			if( special )
			{
				flags = nvrhi::rt::InstanceFlags::ForceNonOpaque;
			}
			else if( worldCat && !twoSided )
			{
				mask |= RB_MASK_WORLD;		// review stage 2: the back-face query's ( a world surface the capture culls from behind )
			}
		}
		else if( vis == RB_VIS_NONE && special )
		{
			flags = nvrhi::rt::InstanceFlags::ForceNonOpaque;
		}
		else if( vis == RB_VIS_ALPHA )
		{
			mask |= RB_MASK_ALPHA;
			flags = nvrhi::rt::InstanceFlags::ForceNonOpaque;
		}
		else if( vis == RB_VIS_LEFTOUT )
		{
			mask = RB_MASK_LEFTOUT;		// part D: the census's query alone
			flags = nvrhi::rt::InstanceFlags::ForceNonOpaque;
		}
		else if( vis == RB_VIS_ADDITIVE )
		{
			mask |= RB_MASK_ADDITIVE;
			flags = nvrhi::rt::InstanceFlags::ForceNonOpaque;
		}
		else if( vis == RB_VIS_FILTER )
		{
			mask = RB_MASK_FILTER;		// part E: the trace's filter query alone ( translucent: never casts )
			flags = nvrhi::rt::InstanceFlags::ForceNonOpaque;
		}
		else if( vis == RB_VIS_PORTAL )
		{
			mask = RB_MASK_PORTAL;		// part G: the portal query alone ( never casts )
		}
		if( twoSided )
		{
			flags = flags | nvrhi::rt::InstanceFlags::TriangleCullDisable;
		}
		if( RB_FRONT_COUNTERCLOCKWISE )
		{
			flags = flags | nvrhi::rt::InstanceFlags::TriangleFrontCounterclockwise;
		}

		nvrhi::rt::InstanceDesc& inst = instances[rb.numInstances++];
		inst = nvrhi::rt::InstanceDesc();
		inst.setBLAS( rb.blas[c] );
		inst.setInstanceID( cat.firstTri );
		inst.setInstanceMask( mask );
		inst.setFlags( flags );
		inst.setTransform( nvrhi::rt::c_IdentityTransform );
	}

	nvrhi::rt::AccelStructDesc tlasDesc;
	tlasDesc.setDebugName( "RayBake/TLAS" );
	tlasDesc.setIsTopLevel( true );
	tlasDesc.setTopLevelMaxInstances( rb.numInstances );
	rb.tlas = device->createAccelStruct( tlasDesc );
	rb.cmd->buildTopLevelAccelStruct( rb.tlas, instances, rb.numInstances );
	rb.cmd->close();
	rb.cmdOpen = false;

	const uint64 buildStart = Sys_Microseconds();
	device->executeCommandList( rb.cmd );
	device->waitForIdle();
	device->runGarbageCollection();
	const uint64 buildEnd = Sys_Microseconds();

	// Carbon Flaw 7: recreate rb.cmd with scratchChunkSize = 0 after BLAS/TLAS build to immediately release
	// 150-400 MiB of dead eDeviceLocal scratch and geometry upload chunks before allocating ray batch buffers.
	{
		nvrhi::CommandListParameters traceClp;
		traceClp.setScratchChunkSize( 0 );
		traceClp.setUploadChunkSize( 4 * 1024 * 1024 );
		rb.cmd = device->createCommandList( traceClp );
		device->runGarbageCollection();
	}

	rb.accelBytes = 0;
	for( int c = 0; c < RB_CATEGORIES; c++ )
	{
		if( rb.blas[c] != NULL )
		{
			rb.accelBytes += device->getAccelStructMemoryRequirements( rb.blas[c] ).size;
		}
	}
	const uint64 tlasBytes = device->getAccelStructMemoryRequirements( rb.tlas ).size;
	rb.accelBytes += tlasBytes;
	rb.sceneBytes = rb.accelBytes + R_RayBakeBufferBytes( device, rb.vertexBuffer ) + R_RayBakeBufferBytes( device, rb.indexBuffer ) +
					R_RayBakeBufferBytes( device, rb.triBuffer ) + R_RayBakeBufferBytes( device, rb.surfaceBuffer ) +
					R_RayBakeBufferBytes( device, rb.lightListBuffer ) + R_RayBakeBufferBytes( device, rb.lightBuffer ) +
					R_RayBakeBufferBytes( device, rb.triVertBuffer ) + R_RayBakeBufferBytes( device, rb.vertexAttribBuffer ) +
					R_RayBakeBufferBytes( device, rb.interBuffer ) + R_RayBakeBufferBytes( device, rb.alphaBuffer ) +
					R_RayBakeBufferBytes( device, rb.recordBuffer ) + R_RayBakeBufferBytes( device, rb.stageBuffer );

	// the texture table ( set 1 of the trace and the shades ): every image the bake names, the engine's own textures.
	// The table holds no reference ( NVRHI's descriptor tables do not ): the images are the image manager's, loaded for the
	// map and kept until the next level load, and in the shader-resource state for good ( setPermanentTextureState )
	nvrhi::BindlessLayoutDesc tableDesc;
	tableDesc.visibility = nvrhi::ShaderType::Compute;
	tableDesc.firstSlot = 0;
	// part D: the bounce atlases take the slots after the images, one an area
	rb.atlasTableBase = ( uint32 )rb.images.Num();
	tableDesc.maxCapacity = Max( RB_TABLE_FIRST, ( uint32 )( rb.images.Num() + rb.numAreas ) );
	tableDesc.registerSpaces = { nvrhi::BindingLayoutItem::Texture_SRV( 0 ) };
	rb.tableLayout = device->createBindlessLayout( tableDesc );
	rb.table = device->createDescriptorTable( rb.tableLayout );
	device->resizeDescriptorTable( rb.table, tableDesc.maxCapacity, false );
	for( int i = 0; i < rb.images.Num(); i++ )
	{
		device->writeDescriptorTable( rb.table, nvrhi::BindingSetItem::Texture_SRV( i, rb.images[i]->GetTextureHandle() ) );
	}
	// part D ( Neon D1 ): the atlas slots name a lasting image until a bounce fills them, and again before its copies go
	nvrhi::ITexture* blackTex = globalImages->blackImage->GetTextureHandle();
	rb.tableSlotTex.SetNum( rb.numAreas );
	for( int a = 0; a < rb.numAreas; a++ )
	{
		device->writeDescriptorTable( rb.table, nvrhi::BindingSetItem::Texture_SRV( rb.atlasTableBase + a, blackTex ) );
		rb.tableSlotTex[a] = blackTex;
	}
	rb.stats.images = rb.images.Num();
	R_RayBakeNoteGpuMemory();
	rb.built = true;

	const rbStats_t& s = rb.stats;
	common->Printf( "rays: scene: %i entities, %i static ( %i mirrored ), %i dynamic left out, %i view-only left out\n",
					s.entities, s.staticEntities, s.mirroredEntities, s.dynamicEntities, s.viewOnlyEntities );
	common->Printf( "rays: scene: %i surfaces, %i kept ( opaque %i, alpha-tested %i, additive %i, caster only %i, translucent kept for the census only %i; casting %i; two-sided %i, back-sided %i ); left out: deform %i, post-process %i, translucent %i, no CPU copy %i, not drawn %i ( LOD materials %i ), every stage conditioned off %i\n",
					s.surfaces, s.surfacesKept, s.byVisibility[RB_VIS_OPAQUE], s.byVisibility[RB_VIS_ALPHA], s.byVisibility[RB_VIS_ADDITIVE], s.byVisibility[RB_VIS_NONE], s.byVisibility[RB_VIS_LEFTOUT],
					s.casterSurfaces, s.twoSidedSurfaces, s.backSidedSurfaces, s.surfacesDeform, s.surfacesPost, s.surfacesTranslucent, s.surfacesNoCpuCopy, s.surfacesNotDrawn, s.surfacesLod, s.surfacesConditionedOff );
	common->Printf( "rays: scene: %lld triangles, %lld vertexes, %i instances; %i lights ( shadowing %i, parallel %i, ambient %i; fog and blend lights %i apart ), %i light-list entries ( %.1f a surface )\n",
					( long long )s.triangles, ( long long )s.vertexes, rb.numInstances, s.lights, s.lightsShadowing, s.lightsParallel, s.lightsAmbient, s.lightsFogBlend,
					s.lightListEntries, s.surfacesKept > 0 ? s.lightListEntries / ( float )s.surfacesKept : 0.0f );
	common->Printf( "rays: scene: %i records ( a light's later stages %i, with a texture matrix %i; %i lights add no light ); %i interactions; %i alpha tests ( %i surfaces with more than one alpha stage: the first taken ); %i casters spare a light; %i anisotropic surfaces ( _def here, _ext in a capture ); %i images ( %i loaded by the bake )\n",
					s.lightsRecorded, s.lightStageRecords, s.lightMatrixRecords, s.lightsDropped, s.interactions, s.surfacesAlpha, s.surfacesAlphaMulti, s.surfacesSpare, s.surfacesAniso, s.images, s.imagesNotLoaded );
	common->Printf( "rays: scene: unlit stages %i drawn; left out: %i of another texgen or a cinematic ( sky, wobble sky, reflection cubes, screen ), %i with a program of their own, %i with a blend the bake does not take ( blend lights' stages too ); blend lights %i; fog lights %i ( drawn: FogPass's form ); %i images refused ( not a plain loaded 2D texture: the fallback )\n",
					s.stagesUnlit, s.stagesOtherTexgen, s.stagesProgram, s.stagesBlendUnknown, s.lightsBlend, s.lightsFog, s.imagesRefused );
	common->Printf( "rays: scene: filter surfaces ( stain decals: unlit stages that only multiply, sort up to decal ) %i ( kept %i ), %s\n", s.surfacesFilter, s.byVisibility[RB_VIS_FILTER],
					rb.drawFilters ? "drawn over the hits they cover" : "left out ( rayNoFilter )" );
	common->Printf( "rays: scene: closed areaportals %i %s\n", s.closedPortals, rb.blockClosedPortals ? "drawn black ( the capture draws nothing behind them )" : "left out ( raySeeClosedPortals: the rays see the rooms beyond )" );
	common->Printf( "rays: scene: lights' areas cut off by closed portals %i ( not lit, as a capture's R_AddSingleLight; r_useAreasConnectedForShadowCulling %i )\n",
					s.lightAreasCutOff, r_useAreasConnectedForShadowCulling.GetInteger() );
	common->Printf( "rays: scene: world surfaces opaque and one-sided %i: a back face of one met before the hit is %s\n", s.worldBackSurfaces,
					rb.blackWorldBack ? "black ( the capture culls it and draws nothing its portal flood did not reach )" : "passed ( raySeeWorldBackFaces )" );
	common->Printf( "rays: scene: sky stages ( sky box, wobble sky ) %i drawn from %i cube images, %i left out ( counted above with the other texgens )%s\n",
					s.stagesSky, rb.cubes.Num(), s.stagesSkyLeftOut, rb.drawSky ? "" : " ( rayNoSky )" );
	if( printInfo )
	{
		for( int c = 0; c < RB_CATEGORIES; c++ )
		{
			if( rb.blas[c] == NULL )
			{
				continue;
			}
			static const char* visNames[RB_VIS_COUNT] = { "caster-only", "opaque", "alpha", "additive", "left-out", "filter", "portal" };
			const int cb = c % RB_BASE_CATEGORIES;
			common->Printf( "rays: BLAS %3i %-11s %-9s %-9s %-10s %-6s %9i triangles %8.2f MB\n", c, visNames[cb / 8], ( ( cb / 4 ) & 1 ) ? "casting" : "-", ( ( cb / 2 ) & 1 ) ? "two-sided" : "culled", ( cb & 1 ) ? "non-opaque" : "-", c >= RB_BASE_CATEGORIES ? "world" : "entity",
							cats[c].tris.Num(), device->getAccelStructMemoryRequirements( rb.blas[c] ).size / ( 1024.0 * 1024.0 ) );
		}
		common->Printf( "rays: acceleration structures %.2f MB ( TLAS %.3f MB, %.1f bytes a triangle ), scene buffers %.2f MB, scene in all %.2f MB\n",
						rb.accelBytes / ( 1024.0 * 1024.0 ), tlasBytes / ( 1024.0 * 1024.0 ), ( rb.accelBytes - tlasBytes ) / ( double )Max( 1u, numTris ),
						( rb.sceneBytes - rb.accelBytes ) / ( 1024.0 * 1024.0 ), rb.sceneBytes / ( 1024.0 * 1024.0 ) );
		// the translucent surfaces left out ( RB-2 ), by material, most first: what they are and how a capture draws them
		{
			idList<int, TAG_RENDER> order;
			for( int m = 0; m < rb.leftOutMaterials.Num(); m++ )
			{
				order.Append( m );
			}
			for( int i = 1; i < order.Num(); i++ )
			{
				for( int j = i; j > 0 && rb.leftOutCounts[order[j]] > rb.leftOutCounts[order[j - 1]]; j-- )
				{
					SwapValues( order[j], order[j - 1] );
				}
			}
			for( int i = 0; i < order.Num() && i < 20; i++ )
			{
				const idMaterial* mat = rb.leftOutMaterials[order[i]];
				int lit = 0, stages = 0;
				uint64 firstBlend = 0;
				for( int st = 0; st < mat->GetNumStages(); st++ )
				{
					const shaderStage_t* stage = mat->GetStage( st );
					if( stage->lighting != SL_AMBIENT )
					{
						lit++;
						continue;
					}
					if( stages++ == 0 )
					{
						firstBlend = stage->drawStateBits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS );
					}
				}
				common->Printf( "rays: left out: %5i surfaces of %s ( sort %.0f, %i lit stages: the capture's DrawTranslucentInteractions; %i unlit stages, the first's blend 0x%llx: DrawShaderPasses over what lies behind )\n",
								rb.leftOutCounts[order[i]], mat->GetName(), mat->GetSort(), lit, stages, ( unsigned long long )firstBlend );
			}
			common->Printf( "rays: left out: %i translucent surfaces in %i materials\n", rb.stats.surfacesTranslucent, rb.leftOutMaterials.Num() );
		}
		common->Printf( "rays: build: gather %.1f ms ( CPU ), upload and build %.1f ms ( submit to idle ); process GPU memory %lld KiB before, %lld KiB after\n",
						( gatherEnd - gatherStart ) * 0.001, ( buildEnd - buildStart ) * 0.001, ( long long )rb.gpuKiBBefore, ( long long )R_RayBakeProcessGpuKiB() );
	}

	return true;
}

/*
==================
R_RayBakeSetLightFilter

Pillar 1 (Carbon Flaws 1 & 5): Fast light-filter update on an already-built ray-bake scene.
Reuses geometry, BLAS, TLAS, materials, stages, alphas, fogs, and the bindless texture table,
re-evaluating only the active filter lights and updating {surface, lightList, light, record} buffers.
Returns false if any referenced light texture is missing from rb.images so the caller can fall back
to a full R_RayBakeBuildScene(..., preloadAllLightImages = true).
==================
*/
bool R_RayBakeSetLightFilter( idRenderWorldLocal* world, const renderView_t& view, const rayBakeLightFilter_t* filter )
{
	if( !rb.built || world == NULL || filter == NULL || filter->lightDefs == NULL || rb.cachedSurfs.Num() == 0 )
	{
		return false;
	}
	nvrhi::IDevice* device = deviceManager->GetDevice();
	const int numAreas = world->NumAreas();

	// Sort requested lightDef indices ascending and deduplicate so output ordering matches R_RayBakeGather exactly.
	idList<int, TAG_RENDER> sortedDefs;
	sortedDefs.SetGranularity( 16 );
	for( int i = 0; i < filter->lightDefs->Num(); i++ )
	{
		const int l = ( *filter->lightDefs )[i];
		if( l < 0 || l >= world->lightDefs.Num() )
		{
			continue;
		}
		const idRenderLightLocal* light = world->lightDefs[l];
		if( light == NULL || light->lightShader == NULL || light->parms.allowLightInViewID != 0 )
		{
			continue;
		}
		if( light->lightShader->IsFogLight() || light->lightShader->IsBlendLight() )
		{
			continue;	// fog & blend lights are already in rb.cachedModLights
		}
		sortedDefs.AddUnique( l );
	}
	sortedDefs.SortWithTemplate( idSort_QuickDefault<int>() );

	struct rbActiveLight_t
	{
		int				lightDefIndex;
		rbLight_t		light;
		recordLight_t	record;
		idBounds		bounds;
		int				spectrum;
		bool			isFogOrBlend;
		bool			isAmbient;
		int				areaOffset;
		int				areaCount;
	};
	idList<rbActiveLight_t, TAG_RENDER> dynamicLights;
	idList<int, TAG_RENDER> dynamicAreas;
	idList<float, TAG_RENDER> regs;

	for( int di = 0; di < sortedDefs.Num(); di++ )
	{
		const int l = sortedDefs[di];
		const idRenderLightLocal* light = world->lightDefs[l];
		const idMaterial* lightShader = light->lightShader;
		regs.SetNum( Max( 1, lightShader->GetNumRegisters() ) );
		viewLight_t vLight;
		viewEmitter_t vEmitter;
		if( !R_BakeViewLight( light, view, regs.Ptr(), &vEmitter, &vLight, filter->reference ) )
		{
			continue;
		}
		recordLight_t base;
		R_LightListBakeRecord( &vLight, LIGHTGRID_BAKE_LIGHT_SCALE, base );
		const bool shadows = light->LightCastsShadows();
		base.shadowRow = shadows ? 0 : -1;

		int flags = 0;
		if( shadows )
		{
			flags |= RB_LIGHT_SHADOWS;
		}
		if( light->parms.parallel )
		{
			flags |= RB_LIGHT_PARALLEL;
		}
		const bool isAmbient = lightShader->IsAmbientLight();
		if( isAmbient )
		{
			flags |= RB_LIGHT_AMBIENT;
		}

		const idBounds& b = light->globalLightBounds;
		float radius = ( b[1] - b[0] ).Length() * 0.5f;
		if( light->parms.parallel )
		{
			radius = 1e30f;
		}
		else if( light->parms.pointLight )
		{
			radius = Max( light->parms.lightRadius.x, Max( light->parms.lightRadius.y, light->parms.lightRadius.z ) );
		}

		const int lightAreaStart = dynamicAreas.Num();
		for( const areaReference_t* ref = light->references; ref != NULL; ref = ref->ownerNext )
		{
			if( ref->area != NULL && ref->area->areaNum >= 0 && ref->area->areaNum < numAreas )
			{
				if( R_RayBakeLightAreaCutOff( world, light, ref->area->areaNum ) )
				{
					continue;
				}
				const int aNum = ref->area->areaNum;
				bool dup = false;
				for( int k = lightAreaStart; k < dynamicAreas.Num(); k++ )
				{
					if( dynamicAreas[k] == aNum )
					{
						dup = true;
						break;
					}
				}
				if( !dup )
				{
					dynamicAreas.Append( aNum );
				}
			}
		}
		const int lightAreaCount = dynamicAreas.Num() - lightAreaStart;

		const bool emitter = R_LightUsesEmitterPath( &vLight );
		for( int st = 0; st < lightShader->GetNumStages(); st++ )
		{
			const shaderStage_t* stage = lightShader->GetStage( st );
			if( !regs[stage->conditionRegister] )
			{
				continue;
			}
			const int* reg = stage->color.registers;
			if( emitter && light->parms.emitter.textureMode == EMT_COLOR && regs[reg[0]] <= 0.0f && regs[reg[1]] <= 0.0f && regs[reg[2]] <= 0.0f )
			{
				continue;
			}
			recordLight_t rec = base;
			int stageFlags = flags;
			rec.color.Set( LIGHTGRID_BAKE_LIGHT_SCALE * regs[reg[0]], LIGHTGRID_BAKE_LIGHT_SCALE * regs[reg[1]], LIGHTGRID_BAKE_LIGHT_SCALE * regs[reg[2]], base.color.w );
			if( stage->texture.hasMatrix && !emitter )
			{
				float matrix[16];
				RB_GetShaderTextureMatrix( regs.Ptr(), &stage->texture, matrix );
				idPlane planes[3];
				for( int p = 0; p < 3; p++ )
				{
					planes[p] = idPlane( rec.lightProject[p].x, rec.lightProject[p].y, rec.lightProject[p].z, rec.lightProject[p].w );
				}
				RB_BakeTextureMatrixIntoTexgen( planes, matrix );
				for( int p = 0; p < 2; p++ )
				{
					rec.lightProject[p] = planes[p].ToVec4();
				}
				stageFlags |= RB_LIGHT_MATRIX;
			}

			uint32 projIdx = 0;
			uint32 fallIdx = 0;
			if( !R_RayBakeLookupImage( emitter ? globalImages->whiteImage : stage->texture.image, globalImages->whiteImage, projIdx ) ||
					!R_RayBakeLookupImage( emitter ? globalImages->whiteImage : vLight.falloffImage, globalImages->whiteImage, fallIdx ) )
			{
				return false;
			}

			rbLight_t gl;
			memset( &gl, 0, sizeof( gl ) );
			gl.originFlags = idVec4( light->globalLightOrigin.x, light->globalLightOrigin.y, light->globalLightOrigin.z, 0.0f );
			memcpy( &gl.originFlags.w, &stageFlags, sizeof( stageFlags ) );
			gl.volumeS = base.lightProject[0];
			gl.volumeT = base.lightProject[1];
			gl.boundsMin = idVec4( b[0].x, b[0].y, b[0].z, radius );
			gl.boundsMax = idVec4( b[1].x, b[1].y, b[1].z, 0.0f );
			gl.color = idVec4( rec.color.x, rec.color.y, rec.color.z, 0.0f );
			gl.ext[0] = projIdx;
			gl.ext[1] = fallIdx;
			gl.ext[2] = ( uint32 )light->parms.lightId;
			gl.ext[3] = 0;

			rbActiveLight_t al;
			al.lightDefIndex = l;
			al.light = gl;
			al.record = rec;
			al.bounds = b;
			al.spectrum = lightShader->Spectrum();
			al.isFogOrBlend = false;
			al.isAmbient = isAmbient;
			al.areaOffset = lightAreaStart;
			al.areaCount = lightAreaCount;
			dynamicLights.Append( al );
		}
	}

	// Merge dynamicLights and rb.cachedModLights in ascending lightDefIndex order (exact R_RayBakeGather order).
	const int totalRecs = dynamicLights.Num() + rb.cachedModLights.Num();
	idList<rbLight_t, TAG_RENDER> lights;
	idList<recordLight_t, TAG_RENDER> records;
	idList<idBounds, TAG_RENDER> lightBounds;
	idList<int, TAG_RENDER> lightSpectrums;
	idList<byte, TAG_RENDER> lightIsFogOrBlend;
	idList<byte, TAG_RENDER> lightIsAmbient;
	idList<byte, TAG_RENDER> lightAreaBits;
	lights.Resize( Max( 1, totalRecs ) );
	records.Resize( Max( 1, totalRecs ) );
	lightBounds.Resize( Max( 1, totalRecs ) );
	lightSpectrums.Resize( Max( 1, totalRecs ) );
	lightIsFogOrBlend.Resize( Max( 1, totalRecs ) );
	lightIsAmbient.Resize( Max( 1, totalRecs ) );
	lightAreaBits.SetNum( Max( 1, totalRecs * numAreas ) );
	memset( lightAreaBits.Ptr(), 0, lightAreaBits.Num() );

	int iDyn = 0, iMod = 0;
	while( iDyn < dynamicLights.Num() || iMod < rb.cachedModLights.Num() )
	{
		const bool takeDyn = ( iMod >= rb.cachedModLights.Num() ) ||
							 ( iDyn < dynamicLights.Num() && dynamicLights[iDyn].lightDefIndex < rb.cachedModLights[iMod].lightDefIndex );
		const int rIdx = lights.Num();
		if( takeDyn )
		{
			const rbActiveLight_t& al = dynamicLights[iDyn++];
			lights.Append( al.light );
			records.Append( al.record );
			lightBounds.Append( al.bounds );
			lightSpectrums.Append( al.spectrum );
			lightIsFogOrBlend.Append( 0 );
			lightIsAmbient.Append( al.isAmbient ? 1 : 0 );
			for( int k = 0; k < al.areaCount; k++ )
			{
				lightAreaBits[rIdx * numAreas + dynamicAreas[al.areaOffset + k]] = 1;
			}
		}
		else
		{
			const rbCachedModLight_t& ml = rb.cachedModLights[iMod++];
			lights.Append( ml.light );
			records.Append( ml.record );
			lightBounds.Append( ml.bounds );
			lightSpectrums.Append( ml.spectrum );
			lightIsFogOrBlend.Append( 1 );
			lightIsAmbient.Append( 0 );
			for( int k = 0; k < ml.areaCount; k++ )
			{
				lightAreaBits[rIdx * numAreas + rb.cachedModLightAreas[ml.areaOffset + k]] = 1;
			}
		}
	}

	const int numSurfs = rb.cachedSurfs.Num();
	idList<rbSurface_t, TAG_RENDER> surfaces;
	surfaces.SetNum( numSurfs );
	idList<uint32, TAG_RENDER> lightList;
	lightList.SetGranularity( 256 );

	const int numRecs = lights.Num();
	for( int s = 0; s < numSurfs; s++ )
	{
		const rbCachedSurf_t& cs = rb.cachedSurfs[s];
		rbSurface_t rs = cs.baseSurf;
		rs.firstLight = ( uint32 )lightList.Num();
		rs.numLights = 0;
		if( cs.canReceiveLight && numRecs > 0 )
		{
			const int refFirst = rb.surfaceRefFirst[s];
			const int refCount = rb.surfaceRefCount[s];
			uint32 extraFlags = 0;
			for( int r = 0; r < numRecs; r++ )
			{
				if( lightSpectrums[r] != cs.spectrum || !lightBounds[r].IntersectsBounds( cs.bounds ) )
				{
					continue;
				}
				bool shared = false;
				const byte* row = lightAreaBits.Ptr() + r * numAreas;
				for( int a = 0; a < refCount; a++ )
				{
					if( row[rb.surfaceRefAreas[refFirst + a]] != 0 )
					{
						shared = true;
						break;
					}
				}
				if( !shared )
				{
					continue;
				}
				lightList.Append( ( uint32 )r );
				rs.numLights++;
				extraFlags |= lightIsFogOrBlend[r] ? RB_SURF_BLEND_LIGHT : ( lightIsAmbient[r] ? RB_SURF_AMBIENT_LIGHT : 0 );
			}
			rs.numInter |= extraFlags;
		}
		surfaces[s] = rs;
	}

	// Grow-only buffer reuse: invalidate sceneSet/shadeSet ONLY if a buffer had to grow (Carbon Flaw 1).
	bool grew = false;
	if( lightList.Num() > rb.lightListCapacity )
	{
		rb.lightListCapacity = Max( lightList.Num(), rb.lightListCapacity * 2 );
		rb.lightListBuffer = R_RayBakeBuffer( device, "RayBake/LightList", ( uint64 )rb.lightListCapacity * sizeof( uint32 ), sizeof( uint32 ), false, false, nvrhi::ResourceStates::ShaderResource );
		grew = true;
	}
	if( lights.Num() > rb.lightCapacity )
	{
		rb.lightCapacity = Max( lights.Num(), rb.lightCapacity * 2 );
		rb.lightBuffer = R_RayBakeBuffer( device, "RayBake/Lights", ( uint64 )rb.lightCapacity * sizeof( rbLight_t ), sizeof( rbLight_t ), false, false, nvrhi::ResourceStates::ShaderResource );
		grew = true;
	}
	if( records.Num() > rb.recordCapacity )
	{
		rb.recordCapacity = Max( records.Num(), rb.recordCapacity * 2 );
		rb.recordBuffer = R_RayBakeBuffer( device, "RayBake/LightRecords", ( uint64 )rb.recordCapacity * sizeof( recordLight_t ), sizeof( recordLight_t ), false, false, nvrhi::ResourceStates::ShaderResource );
		grew = true;
	}
	if( grew )
	{
		if( rb.lightListBuffer == NULL || rb.lightBuffer == NULL || rb.recordBuffer == NULL )
		{
			return false;
		}
		rb.sceneSet = nullptr;
		rb.shadeSet = nullptr;
	}

	rb.cmd->open();
	rb.cmdOpen = true;
	R_RayBakeWrite( rb.cmd, rb.surfaceBuffer, surfaces.Ptr(), ( uint64 )surfaces.Num() * sizeof( rbSurface_t ) );
	R_RayBakeWrite( rb.cmd, rb.lightListBuffer, lightList.Ptr(), ( uint64 )lightList.Num() * sizeof( uint32 ) );
	R_RayBakeWrite( rb.cmd, rb.lightBuffer, lights.Ptr(), ( uint64 )lights.Num() * sizeof( rbLight_t ) );
	R_RayBakeWrite( rb.cmd, rb.recordBuffer, records.Ptr(), ( uint64 )records.Num() * sizeof( recordLight_t ) );
	rb.cmd->close();
	rb.cmdOpen = false;

	device->executeCommandList( rb.cmd );
	device->waitForIdle();
	device->runGarbageCollection();

	rb.stats.lights = records.Num();
	rb.stats.lightsRecorded = records.Num();
	rb.stats.lightListEntries = lightList.Num();
	rb.lightsOnly = filter->lightsOnly;
	return true;
}

/*
==================
R_RayBakePrograms, R_RayBakeBatchBuffers
==================
*/
static bool R_RayBakePrograms( nvrhi::IDevice* device )
{
	if( rb.tracePipeline != NULL )
	{
		return true;
	}

	const idList<shaderMacro_t> noMacros;
	idList<shaderMacro_t> shadeMacros;
	shadeMacros.Append( shaderMacro_t( "USE_SHADING_EXT", "2" ) );
	nvrhi::ShaderHandle traceCS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/bake/lightgrid_trace", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	nvrhi::ShaderHandle standinCS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/bake/lightgrid_shade_standin", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	nvrhi::ShaderHandle shadeCS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/bake/lightgrid_shade", SHADER_STAGE_COMPUTE, "_def", shadeMacros, true, LAYOUT_DRAW_VERT ) );
	nvrhi::ShaderHandle resolveCS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/bake/lightgrid_resolve", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	nvrhi::ShaderHandle bounceCS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/bake/lightgrid_bounce", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );	// part D
	nvrhi::ShaderHandle binCS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/bake/lightgrid_bin", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	nvrhi::ShaderHandle tileCS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/bake/lightgrid_tile", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	if( traceCS == NULL || standinCS == NULL || shadeCS == NULL || resolveCS == NULL || bounceCS == NULL || binCS == NULL || tileCS == NULL )
	{
		common->Printf( "rays: the bake's programs did not load ( renderprogs2/spirv*/builtin/bake/ )\n" );
		return false;
	}

	// set 0 of the trace and the shades ( raybake.inc.hlsl RB_SCENE, lightgrid_shade.cs, lightgrid_shade_standin.cs )
	nvrhi::BindingLayoutDesc scene;
	scene.visibility = nvrhi::ShaderType::Compute;
	scene.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
		nvrhi::BindingLayoutItem::RayTracingAccelStruct( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 ),		// probes
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 2 ),		// hits
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 3 ),		// triangles
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 4 ),		// surfaces
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 5 ),		// light list
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 6 ),		// lights
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 7 ),		// triangle vertexes
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 8 ),		// vertex attributes
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 9 ),		// alpha tests
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 10 ),		// interactions
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 11 ),		// light records
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 12 ),		// bite 8: stages
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 13 ),		// bite 8: the additive surfaces' colour ( shades )
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 14 ),		// part D: the areas' grids ( bounce )
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 15 ),		// part D: the surfaces' areas ( bounce )
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 16 ),		// part D: the fog lights
		nvrhi::BindingLayoutItem::Texture_SRV( RB_CUBE_FIRST_SLOT + 0 ),	// part F: the sky stages' cubes ( RB_CUBE_SLOTS )
		nvrhi::BindingLayoutItem::Texture_SRV( RB_CUBE_FIRST_SLOT + 1 ),
		nvrhi::BindingLayoutItem::Texture_SRV( RB_CUBE_FIRST_SLOT + 2 ),
		nvrhi::BindingLayoutItem::Texture_SRV( RB_CUBE_FIRST_SLOT + 3 ),
		nvrhi::BindingLayoutItem::Sampler( 0 ),
		nvrhi::BindingLayoutItem::Sampler( 1 ),
		nvrhi::BindingLayoutItem::Sampler( 2 ),						// bite 8: linear clamp ( the blend lights )
		nvrhi::BindingLayoutItem::Sampler( 3 ),						// review stage 1 ( Neon N3 ): transparent black beyond the edge
		nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 0 ),		// hits ( trace ) or radiance ( shades )
		nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 1 ),		// counters
		nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 2 )			// bite 8: the additive surfaces' colour ( trace )
	};
	rb.sceneLayout = device->createBindingLayout( scene );

	nvrhi::BindingLayoutDesc resolve;
	resolve.visibility = nvrhi::ShaderType::Compute;
	resolve.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 0 )
	};
	rb.resolveLayout = device->createBindingLayout( resolve );

	nvrhi::BindingLayoutDesc binDesc;
	binDesc.visibility = nvrhi::ShaderType::Compute;
	binDesc.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 0 ),		// t_Faces
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 ),		// t_BinMeta
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 2 ),		// t_BinSamples
		nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 0 ),		// u_BinFlux
		nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 1 )			// u_Counters
	};
	rb.binLayout = device->createBindingLayout( binDesc );

	nvrhi::BindingLayoutDesc tileDesc;
	tileDesc.visibility = nvrhi::ShaderType::Compute;
	tileDesc.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 0 ),		// t_BinFlux
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 ),		// t_BinDirs
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 2 ),		// t_TileDirs
		nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 0 ),		// u_Tiles
		nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 1 )			// u_Bounce0
	};
	rb.tileLayout = device->createBindingLayout( tileDesc );

	nvrhi::ComputePipelineDesc pd;
	pd.bindingLayouts = { rb.sceneLayout, rb.tableLayout };
	pd.CS = traceCS;
	rb.tracePipeline = device->createComputePipeline( pd );
	pd.CS = standinCS;
	rb.standinPipeline = device->createComputePipeline( pd );
	pd.CS = shadeCS;
	rb.shadePipeline = device->createComputePipeline( pd );
	pd.CS = bounceCS;
	rb.bouncePipeline = device->createComputePipeline( pd );
	pd.bindingLayouts = { rb.resolveLayout };
	pd.CS = resolveCS;
	rb.resolvePipeline = device->createComputePipeline( pd );
	pd.bindingLayouts = { rb.binLayout };
	pd.CS = binCS;
	rb.binPipeline = device->createComputePipeline( pd );
	pd.bindingLayouts = { rb.tileLayout };
	pd.CS = tileCS;
	rb.tilePipeline = device->createComputePipeline( pd );

	bool timersOk = true;
	for( int i = 0; i < RB_MAX_CHUNK_BATCHES * 3; i++ )
	{
		rb.timers[i] = device->createTimerQuery();
		if( rb.timers[i] == NULL )
		{
			timersOk = false;
		}
	}
	// review stage 1 ( Q5-F1 ): all or nothing, so that the early out above ( the trace pipeline alone ) means every
	// pipeline and timer exists; a partial set is dropped here, not left for a second call to bind a NULL pipeline
	const bool ok = rb.sceneLayout != NULL && rb.resolveLayout != NULL && rb.binLayout != NULL && rb.tileLayout != NULL &&
					rb.tracePipeline != NULL && rb.standinPipeline != NULL && rb.shadePipeline != NULL &&
					rb.resolvePipeline != NULL && rb.bouncePipeline != NULL && rb.binPipeline != NULL && rb.tilePipeline != NULL &&
					timersOk;
	if( !ok )
	{
		common->Printf( "rays: the bake's pipelines or timer queries could not be made\n" );
		rb.tracePipeline = nullptr;
		rb.standinPipeline = nullptr;
		rb.shadePipeline = nullptr;
		rb.resolvePipeline = nullptr;
		rb.bouncePipeline = nullptr;
		rb.binPipeline = nullptr;
		rb.tilePipeline = nullptr;
		rb.sceneLayout = nullptr;
		rb.resolveLayout = nullptr;
		rb.binLayout = nullptr;
		rb.tileLayout = nullptr;
		for( int i = 0; i < RB_MAX_CHUNK_BATCHES * 3; i++ )
		{
			rb.timers[i] = nullptr;
		}
	}
	return ok;
}

static uint64 R_RayBakeMaxRays()
{
	int64_t availMB = ( deviceManager != NULL ) ? deviceManager->QueryAvailableDeviceMemoryMB() : -1;
	if( availMB < 0 && deviceManager != NULL )
	{
		const uint64 totalMB = deviceManager->GetDeviceParams().deviceLocalMemoryMB;
		const uint64 usedMB = ( rb.sceneBytes + ( uint64 )rb.bounce0GpuCapacity * LIGHTGRID_BOUNCE0_FLOATS * sizeof( float ) ) >> 20;
		const uint64 budgetMB = ( totalMB * 3 ) / 4;
		availMB = ( budgetMB > usedMB ) ? ( int64_t )( budgetMB - usedMB ) : 0;
	}
	if( availMB >= 6144 )
	{
		return 12ull * 1024 * 1024;
	}
	if( availMB >= 3072 )
	{
		return 8ull * 1024 * 1024;
	}
	if( availMB >= 1024 )
	{
		return 4ull * 1024 * 1024;
	}
	return 2ull * 1024 * 1024;
}

int R_RayBakeBatchProbes( int faceSize, int sub )
{
	const uint64 raysPerProbe = 6ull * faceSize * faceSize * sub * sub;
	const uint64 maxRays = R_RayBakeMaxRays();
	return idMath::ClampInt( 1, RB_BATCH_MAX_PROBES, ( int )( maxRays / raysPerProbe ) );
}

static void R_RayBakeUpdateBatchBytes( nvrhi::IDevice* device )
{
	rb.batchBytes = R_RayBakeBufferBytes( device, rb.probeBuffer ) + R_RayBakeBufferBytes( device, rb.hitBuffer ) +
					R_RayBakeBufferBytes( device, rb.radianceBuffer ) + R_RayBakeBufferBytes( device, rb.faceBuffer ) +
					R_RayBakeBufferBytes( device, rb.additiveBuffer ) + R_RayBakeBufferBytes( device, rb.dummyUavBuffer ) +
					R_RayBakeBufferBytes( device, rb.counterBuffer ) + R_RayBakeBufferBytes( device, rb.faceReadback ) +
					R_RayBakeBufferBytes( device, rb.counterReadback ) + R_RayBakeBufferBytes( device, rb.binFluxBuffer ) +
					R_RayBakeBufferBytes( device, rb.tileBuffer ) + R_RayBakeBufferBytes( device, rb.tileReadback ) +
					R_RayBakeBufferBytes( device, rb.bounce0GpuBuffer );
}

static bool R_RayBakeEnsureFaceReadback( nvrhi::IDevice* device, uint64 bytes )
{
	if( bytes <= rb.faceReadbackBytes && rb.faceReadback != NULL )
	{
		return true;
	}
	nvrhi::BufferDesc rbDesc;
	rbDesc.byteSize = bytes;
	rbDesc.debugName = "RayBake/FaceReadback";
	rbDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
	rbDesc.initialState = nvrhi::ResourceStates::CopyDest;
	rbDesc.keepInitialState = true;
	DefaultMessageCallback::GetInstance().BeginSoftErrors();
	nvrhi::BufferHandle buf = device->createBuffer( rbDesc );
	DefaultMessageCallback::GetInstance().EndSoftErrors();
	if( buf == NULL )
	{
		return false;
	}
	rb.faceReadback = buf;
	rb.faceReadbackBytes = bytes;
	R_RayBakeUpdateBatchBytes( device );
	rb.noteMemory = true;
	return true;
}

// Carbon Flaw 1: decoupled from buffer allocation so R_RayBakeSetLightFilter / R_RayBakeSetupCosineProject /
// R_RayBakeAllocGpuBounce0 can invalidate individual binding sets without reallocating 256-768 MiB ray buffers.
static bool R_RayBakeEnsureBindingSets( nvrhi::IDevice* device, bool needProjectSets )
{
	if( rb.sceneSet == NULL || rb.shadeSet == NULL )
	{
		nvrhi::SamplerHandle materialSampler = backEnd.GetCommonPasses().m_AnisotropicWrapSampler;
		nvrhi::SamplerHandle lightSampler = backEnd.GetCommonPasses().m_LinearBorderSampler;
		nvrhi::SamplerHandle clampSampler = backEnd.GetCommonPasses().m_LinearClampSampler;
		if( rb.zeroAlphaSampler == NULL )
		{
			// review stage 1 ( Neon N3 ): idImage::CreateSampler's TR_CLAMP_TO_ZERO_ALPHA border, linear as the bake's other samplers
			nvrhi::SamplerDesc zd;
			zd.setAllFilters( true ).setAllAddressModes( nvrhi::SamplerAddressMode::ClampToBorder ).setBorderColor( nvrhi::Color( 0.f, 0.f, 0.f, 0.f ) );
			rb.zeroAlphaSampler = device->createSampler( zd );
		}
		for( int pass = 0; pass < 2; pass++ )
		{
			nvrhi::BindingSetHandle& dst = ( pass == 0 ) ? rb.sceneSet : rb.shadeSet;
			if( dst != NULL )
			{
				continue;
			}
			nvrhi::BindingSetDesc scene;
			scene.bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 0, rb.constantBuffer ),
				nvrhi::BindingSetItem::RayTracingAccelStruct( 0, rb.tlas ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, rb.probeBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 2, pass == 0 ? rb.radianceBuffer : rb.hitBuffer ),		// the trace reads no hits: any buffer
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 3, rb.triBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 4, rb.surfaceBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 5, rb.lightListBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 6, rb.lightBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 7, rb.triVertBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 8, rb.vertexAttribBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 9, rb.alphaBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 10, rb.interBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, rb.recordBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 12, rb.stageBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 13, pass == 0 ? rb.triBuffer : rb.additiveBuffer ),		// the trace reads none: any buffer
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 14, rb.gridAreaBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 15, rb.surfaceAreaBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 16, rb.fogBuffer ),
				nvrhi::BindingSetItem::Texture_SRV( RB_CUBE_FIRST_SLOT + 0, R_RayBakeCubeSlot( 0 ) ),	// part F: the sky stages' cubes
				nvrhi::BindingSetItem::Texture_SRV( RB_CUBE_FIRST_SLOT + 1, R_RayBakeCubeSlot( 1 ) ),
				nvrhi::BindingSetItem::Texture_SRV( RB_CUBE_FIRST_SLOT + 2, R_RayBakeCubeSlot( 2 ) ),
				nvrhi::BindingSetItem::Texture_SRV( RB_CUBE_FIRST_SLOT + 3, R_RayBakeCubeSlot( 3 ) ),
				nvrhi::BindingSetItem::Sampler( 0, materialSampler ),
				nvrhi::BindingSetItem::Sampler( 1, lightSampler ),
				nvrhi::BindingSetItem::Sampler( 2, clampSampler ),
				nvrhi::BindingSetItem::Sampler( 3, rb.zeroAlphaSampler ),
				nvrhi::BindingSetItem::StructuredBuffer_UAV( 0, pass == 0 ? rb.hitBuffer : rb.radianceBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_UAV( 1, rb.counterBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_UAV( 2, pass == 0 ? rb.additiveBuffer : rb.dummyUavBuffer )
			};
			dst = device->createBindingSet( scene, rb.sceneLayout );
		}
	}

	if( rb.resolveSet == NULL )
	{
		nvrhi::BindingSetDesc resolve;
		resolve.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, rb.constantBuffer ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 0, rb.radianceBuffer ),
			nvrhi::BindingSetItem::StructuredBuffer_UAV( 0, rb.faceBuffer )
		};
		rb.resolveSet = device->createBindingSet( resolve, rb.resolveLayout );
	}

	if( needProjectSets )
	{
		if( rb.binSet == NULL )
		{
			nvrhi::BindingSetDesc binDesc;
			binDesc.bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 0, rb.projectConstantBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 0, rb.faceBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, rb.cosineBinMetaBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 2, rb.cosineSampleBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_UAV( 0, rb.binFluxBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_UAV( 1, rb.counterBuffer )
			};
			rb.binSet = device->createBindingSet( binDesc, rb.binLayout );
		}
		if( rb.tileSet == NULL )
		{
			nvrhi::IBuffer* bounce0Buf = ( rb.bounce0GpuBuffer != NULL ) ? rb.bounce0GpuBuffer.Get() : rb.dummyUavBuffer.Get();
			nvrhi::BindingSetDesc tileDesc;
			tileDesc.bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 0, rb.projectConstantBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 0, rb.binFluxBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, rb.cosineBinDirBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 2, rb.tileDirBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_UAV( 0, rb.tileBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_UAV( 1, bounce0Buf )
			};
			rb.tileSet = device->createBindingSet( tileDesc, rb.tileLayout );
		}
	}

	const bool coreOk = rb.sceneSet != NULL && rb.shadeSet != NULL && rb.resolveSet != NULL;
	const bool projOk = !needProjectSets || ( rb.binSet != NULL && rb.tileSet != NULL );
	return coreOk && projOk;
}

static void R_RayBakeDropBatchBuffers( nvrhi::IDevice* device )
{
	rb.sceneSet = nullptr;
	rb.shadeSet = nullptr;
	rb.resolveSet = nullptr;
	rb.binSet = nullptr;
	rb.tileSet = nullptr;
	rb.constantBuffer = nullptr;
	rb.projectConstantBuffer = nullptr;
	rb.probeBuffer = nullptr;
	rb.hitBuffer = nullptr;
	rb.radianceBuffer = nullptr;
	rb.additiveBuffer = nullptr;
	rb.dummyUavBuffer = nullptr;
	rb.faceBuffer = nullptr;
	rb.faceReadback = nullptr;
	rb.binFluxBuffer = nullptr;
	rb.tileBuffer = nullptr;
	rb.tileReadback = nullptr;
	rb.counterBuffer = nullptr;
	rb.counterReadback = nullptr;
	rb.batchRays = rb.batchTexels = rb.faceReadbackBytes = 0;
	rb.batchProbes = rb.binFluxProbes = rb.chunkTileCapacity = 0;
	device->runGarbageCollection();
}

static bool R_RayBakeBatchBuffers( nvrhi::IDevice* device, uint64 rays, uint64 texels, int probes, bool needProject, int chunkProbes )
{
	bool changed = false;
	if( rays > rb.batchRays || texels > rb.batchTexels || probes > rb.batchProbes || rb.hitBuffer == NULL )
	{
		rb.sceneSet = nullptr;
		rb.shadeSet = nullptr;
		rb.resolveSet = nullptr;
		rb.binSet = nullptr;
		rb.tileSet = nullptr;
		const uint64 targetRays = Max( rays, rb.batchRays );
		const uint64 targetTexels = Max( texels, rb.batchTexels );
		const int targetProbes = Max( probes, rb.batchProbes );

		// Release old batch buffers before allocating larger ones to avoid 2x peak VRAM spike
		rb.constantBuffer = nullptr;
		rb.probeBuffer = nullptr;
		rb.hitBuffer = nullptr;
		rb.radianceBuffer = nullptr;
		rb.additiveBuffer = nullptr;
		rb.dummyUavBuffer = nullptr;
		rb.faceBuffer = nullptr;
		rb.counterBuffer = nullptr;
		rb.counterReadback = nullptr;
		device->runGarbageCollection();

		DefaultMessageCallback::GetInstance().BeginSoftErrors();

		nvrhi::BufferDesc cbDesc;
		cbDesc.byteSize = sizeof( rbConstants_t );
		cbDesc.debugName = "RayBake/Constants";
		cbDesc.isConstantBuffer = true;
		cbDesc.isVolatile = true;
		cbDesc.maxVersions = 64;
		rb.constantBuffer = device->createBuffer( cbDesc );

		rb.probeBuffer = R_RayBakeBuffer( device, "RayBake/Probes", ( uint64 )targetProbes * sizeof( idVec4 ), sizeof( idVec4 ), false, false, nvrhi::ResourceStates::ShaderResource );
		rb.hitBuffer = R_RayBakeBuffer( device, "RayBake/Hits", targetRays * 16, 16, true, false, nvrhi::ResourceStates::UnorderedAccess );
		rb.radianceBuffer = R_RayBakeBuffer( device, "RayBake/Radiance", targetRays * 16, 16, true, false, nvrhi::ResourceStates::UnorderedAccess );
		rb.additiveBuffer = R_RayBakeBuffer( device, "RayBake/Additive", targetRays * 32, 16, true, false, nvrhi::ResourceStates::UnorderedAccess );
		rb.dummyUavBuffer = R_RayBakeBuffer( device, "RayBake/Unused", 64, 16, true, false, nvrhi::ResourceStates::UnorderedAccess );
		rb.faceBuffer = R_RayBakeBuffer( device, "RayBake/Faces", targetTexels * 8, 8, true, false, nvrhi::ResourceStates::UnorderedAccess );
		rb.counterBuffer = R_RayBakeBuffer( device, "RayBake/Counters", RB_COUNTERS * sizeof( uint32 ), sizeof( uint32 ), true, false, nvrhi::ResourceStates::UnorderedAccess );

		nvrhi::BufferDesc rbDesc;
		rbDesc.byteSize = RB_COUNTERS * sizeof( uint32 );
		rbDesc.debugName = "RayBake/CounterReadback";
		rbDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
		rbDesc.initialState = nvrhi::ResourceStates::CopyDest;
		rbDesc.keepInitialState = true;
		rb.counterReadback = device->createBuffer( rbDesc );

		DefaultMessageCallback::GetInstance().EndSoftErrors();

		const bool allocOk = rb.constantBuffer != NULL && rb.probeBuffer != NULL && rb.hitBuffer != NULL &&
							 rb.radianceBuffer != NULL && rb.additiveBuffer != NULL && rb.dummyUavBuffer != NULL &&
							 rb.faceBuffer != NULL && rb.counterBuffer != NULL && rb.counterReadback != NULL;
		if( !allocOk )
		{
			R_RayBakeDropBatchBuffers( device );
			return false;
		}
		rb.batchRays = targetRays;
		rb.batchTexels = targetTexels;
		rb.batchProbes = targetProbes;
		changed = true;
	}

	if( needProject )
	{
		DefaultMessageCallback::GetInstance().BeginSoftErrors();
		if( rb.projectConstantBuffer == NULL )
		{
			nvrhi::BufferDesc pcb;
			pcb.byteSize = sizeof( rbProjectConstants_t );
			pcb.debugName = "RayBake/ProjectConstants";
			pcb.isConstantBuffer = true;
			pcb.isVolatile = true;
			pcb.maxVersions = 64;
			rb.projectConstantBuffer = device->createBuffer( pcb );
			rb.binSet = nullptr;
			rb.tileSet = nullptr;
			changed = true;
		}
		const int needBinProbes = Max( probes, rb.batchProbes );
		if( needBinProbes > rb.binFluxProbes || rb.binFluxBuffer == NULL )
		{
			rb.binSet = nullptr;
			rb.tileSet = nullptr;
			rb.binFluxBuffer = nullptr;
			device->runGarbageCollection();
			rb.binFluxBuffer = R_RayBakeBuffer( device, "RayBake/BinFlux", ( uint64 )needBinProbes * LIGHTGRID_COSINE_BINS * 16, 16, true, false, nvrhi::ResourceStates::UnorderedAccess );
			if( rb.binFluxBuffer != NULL )
			{
				rb.binFluxProbes = needBinProbes;
			}
			changed = true;
		}
		const int needChunkProbes = Max( 1, chunkProbes );
		if( needChunkProbes > rb.chunkTileCapacity || rb.tileBuffer == NULL || rb.tileReadback == NULL )
		{
			rb.tileSet = nullptr;
			rb.tileBuffer = nullptr;
			rb.tileReadback = nullptr;
			device->runGarbageCollection();
			const uint64 tileBytes = ( uint64 )needChunkProbes * RB_TILE_UINTS_PER_PROBE * sizeof( uint32 );
			rb.tileBuffer = R_RayBakeBuffer( device, "RayBake/Tiles", tileBytes, sizeof( uint32 ), true, false, nvrhi::ResourceStates::UnorderedAccess );
			nvrhi::BufferDesc trb;
			trb.byteSize = tileBytes;
			trb.debugName = "RayBake/TileReadback";
			trb.cpuAccess = nvrhi::CpuAccessMode::Read;
			trb.initialState = nvrhi::ResourceStates::CopyDest;
			trb.keepInitialState = true;
			rb.tileReadback = device->createBuffer( trb );
			if( rb.tileBuffer != NULL && rb.tileReadback != NULL )
			{
				rb.chunkTileCapacity = needChunkProbes;
			}
			changed = true;
		}
		DefaultMessageCallback::GetInstance().EndSoftErrors();

		if( rb.projectConstantBuffer == NULL || rb.binFluxBuffer == NULL || rb.tileBuffer == NULL || rb.tileReadback == NULL )
		{
			// Carbon MAJOR-2: free primary batch buffers so caller's step-down retry actually shrinks VRAM footprint
			R_RayBakeDropBatchBuffers( device );
			return false;
		}
	}

	if( !R_RayBakeEnsureBindingSets( device, needProject ) )
	{
		R_RayBakeDropBatchBuffers( device );
		return false;
	}
	if( changed )
	{
		rb.noteMemory = true;
		R_RayBakeUpdateBatchBytes( device );
	}
	return true;
}

/*
==================
R_RayBakeSetupCosineProject, R_RayBakeAllocGpuBounce0, R_RayBakeTraceTiles
==================
*/
bool R_RayBakeSetupCosineProject( const lightGridCosineTable_t* table, int faceSize, const idVec3* tileDirs )
{
	if( !rb.built || table == NULL || table->samples == NULL || table->numSamples <= 0 || tileDirs == NULL )
	{
		return false;
	}
	if( rb.cosineBinMetaBuffer != NULL && rb.cosineFaceSize == faceSize )
	{
		return true;
	}
	nvrhi::IDevice* device = deviceManager->GetDevice();

	// Carbon Flaw 2: stable 2-pass counting sort by sample.bin so each bin [firstSample, firstSample + count)
	// is contiguous AND preserves exact CPU R_LightGridTileByCosineSum FP32 addition order.
	const int numSamples = table->numSamples;
	idList<uint32, TAG_RENDER> counts;
	counts.SetNum( LIGHTGRID_COSINE_BINS );
	memset( counts.Ptr(), 0, LIGHTGRID_COSINE_BINS * sizeof( uint32 ) );
	for( int i = 0; i < numSamples; i++ )
	{
		const int b = table->samples[i].bin;
		if( b >= 0 && b < LIGHTGRID_COSINE_BINS )
		{
			counts[b]++;
		}
	}

	struct rbUint2_t
	{
		uint32 x, y;
	};
	idList<rbUint2_t, TAG_RENDER> binMeta;
	binMeta.SetNum( LIGHTGRID_COSINE_BINS );
	idList<uint32, TAG_RENDER> cursor;
	cursor.SetNum( LIGHTGRID_COSINE_BINS );
	uint32 running = 0;
	for( int b = 0; b < LIGHTGRID_COSINE_BINS; b++ )
	{
		binMeta[b].x = running;
		binMeta[b].y = counts[b];
		cursor[b] = running;
		running += counts[b];
	}

	idList<rbUint2_t, TAG_RENDER> sortedSamples;
	sortedSamples.SetNum( Max( 1u, running ) );
	const uint32 faceTexels = ( uint32 )faceSize * ( uint32 )faceSize;
	for( int i = 0; i < numSamples; i++ )
	{
		const lightGridCosineSample_t& s = table->samples[i];
		if( s.bin < 0 || s.bin >= LIGHTGRID_COSINE_BINS )
		{
			continue;
		}
		const uint32 dst = cursor[s.bin]++;
		sortedSamples[dst].x = ( uint32 )s.face * faceTexels + ( uint32 )( s.texel / 3 );
		memcpy( &sortedSamples[dst].y, &s.texelArea, sizeof( float ) );
	}

	idList<idVec4, TAG_RENDER> binDirs;
	binDirs.SetNum( LIGHTGRID_COSINE_BINS );
	for( int b = 0; b < LIGHTGRID_COSINE_BINS; b++ )
	{
		binDirs[b] = idVec4( table->binDirs[b].x, table->binDirs[b].y, table->binDirs[b].z, 0.0f );
	}
	const int tileTexels = LIGHTGRID_IRRADIANCE_SIZE * LIGHTGRID_IRRADIANCE_SIZE;
	idList<idVec4, TAG_RENDER> tDirs;
	tDirs.SetNum( tileTexels );
	for( int t = 0; t < tileTexels; t++ )
	{
		tDirs[t] = idVec4( tileDirs[t].x, tileDirs[t].y, tileDirs[t].z, 0.0f );
	}

	rb.binSet = nullptr;
	rb.tileSet = nullptr;
	rb.cosineBinMetaBuffer = R_RayBakeBuffer( device, "RayBake/CosineBinMeta", ( uint64 )LIGHTGRID_COSINE_BINS * sizeof( rbUint2_t ), sizeof( rbUint2_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.cosineSampleBuffer = R_RayBakeBuffer( device, "RayBake/CosineSamples", ( uint64 )sortedSamples.Num() * sizeof( rbUint2_t ), sizeof( rbUint2_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.cosineBinDirBuffer = R_RayBakeBuffer( device, "RayBake/CosineBinDirs", ( uint64 )LIGHTGRID_COSINE_BINS * sizeof( idVec4 ), sizeof( idVec4 ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.tileDirBuffer = R_RayBakeBuffer( device, "RayBake/TileDirs", ( uint64 )tileTexels * sizeof( idVec4 ), sizeof( idVec4 ), false, false, nvrhi::ResourceStates::ShaderResource );
	if( rb.cosineBinMetaBuffer == NULL || rb.cosineSampleBuffer == NULL || rb.cosineBinDirBuffer == NULL || rb.tileDirBuffer == NULL )
	{
		common->Printf( "rays: could not allocate GPU cosine-sum projection buffers\n" );
		return false;
	}

	rb.cmd->open();
	rb.cmdOpen = true;
	R_RayBakeWrite( rb.cmd, rb.cosineBinMetaBuffer, binMeta.Ptr(), ( uint64 )LIGHTGRID_COSINE_BINS * sizeof( rbUint2_t ) );
	R_RayBakeWrite( rb.cmd, rb.cosineSampleBuffer, sortedSamples.Ptr(), ( uint64 )sortedSamples.Num() * sizeof( rbUint2_t ) );
	R_RayBakeWrite( rb.cmd, rb.cosineBinDirBuffer, binDirs.Ptr(), ( uint64 )LIGHTGRID_COSINE_BINS * sizeof( idVec4 ) );
	R_RayBakeWrite( rb.cmd, rb.tileDirBuffer, tDirs.Ptr(), ( uint64 )tileTexels * sizeof( idVec4 ) );
	rb.cmd->close();
	rb.cmdOpen = false;
	device->executeCommandList( rb.cmd );
	device->waitForIdle();
	device->runGarbageCollection();

	rb.cosineFaceSize = faceSize;
	return true;
}

bool R_RayBakeAllocGpuBounce0( int numProbes )
{
	if( !rb.built || numProbes <= 0 )
	{
		return true;
	}
	if( rb.bounce0GpuBuffer != NULL && numProbes <= rb.bounce0GpuCapacity )
	{
		return true;
	}
	nvrhi::IDevice* device = deviceManager->GetDevice();
	rb.tileSet = nullptr;
	rb.bounce0GpuBuffer = nullptr;
	device->runGarbageCollection();

	const uint64 bytes = ( uint64 )numProbes * LIGHTGRID_BOUNCE0_FLOATS * sizeof( float );
	DefaultMessageCallback::GetInstance().BeginSoftErrors();
	rb.bounce0GpuBuffer = R_RayBakeBuffer( device, "RayBake/Bounce0Gpu", bytes, sizeof( float ), true, false, nvrhi::ResourceStates::UnorderedAccess );
	DefaultMessageCallback::GetInstance().EndSoftErrors();
	if( rb.bounce0GpuBuffer == NULL )
	{
		rb.bounce0GpuCapacity = 0;
		common->Printf( "rays: could not allocate GPU bounce-0 store ( %.2f MB for %i probes )\n", bytes / ( 1024.0 * 1024.0 ), numProbes );
		return false;
	}
	rb.bounce0GpuCapacity = numProbes;
	R_RayBakeUpdateBatchBytes( device );
	rb.noteMemory = true;
	return true;
}

bool R_RayBakeTraceTiles( const idVec3* origins, int numProbes, const rayBakeTraceParms_t& parms, int bounce0Mode, int bounce0Base, float dirGain, halfFloat_t* outTiles, int* nonFinite, rayBakeTimes_t* times, int* testBatches, int testBounce1Based, void ( *progressFn )( int doneDelta, void* user ), void* progressUser )
{
	if( numProbes <= 0 )
	{
		return true;
	}
	if( !rb.built || origins == NULL || outTiles == NULL || rb.cosineBinMetaBuffer == NULL )
	{
		common->Printf( "rays: scene or cosine projection tables not ready\n" );
		return false;
	}
	nvrhi::IDevice* device = deviceManager->GetDevice();
	if( !R_RayBakePrograms( device ) )
	{
		return false;
	}

	const int F = parms.faceSize;
	const int S = Max( 1, parms.sub );
	const uint64 texelsPerProbe = 6ull * F * F;
	const uint64 raysPerProbe = texelsPerProbe * S * S;
	if( raysPerProbe / 64 > 65535 )
	{
		common->Printf( "rays: rayFace%i raySub%i: %llu rays a probe, more than one dispatch row holds ( 65,535 groups of 64 )\n", F, S, ( unsigned long long )raysPerProbe );
		return false;
	}
	int batch = ( parms.batchProbes > 0 ) ? Min( parms.batchProbes, R_RayBakeBatchProbes( F, S ) ) : R_RayBakeBatchProbes( F, S );
	if( rb.adaptiveChunkBatches <= 0 )
	{
		rb.adaptiveChunkBatches = 4;
	}
	while( !R_RayBakeBatchBuffers( device, raysPerProbe * batch, texelsPerProbe * batch, batch, true, batch * RB_MAX_CHUNK_BATCHES ) )
	{
		if( batch <= 1 )
		{
			common->Printf( "rays: could not allocate GPU trace/tile batch buffers\n" );
			return false;
		}
		batch = Max( 1, batch / 2 );
		common->Printf( "rays: stepping down batch size to %i probes due to VRAM pressure\n", batch );
	}

	const float microStrength = idMath::ClampFloat( 0.0f, 1.0f, r_aoMicroShadows.GetFloat() );
	const uint32 extraFlags = ( rb.lightsOnly ? RB_EXTRA_LIGHTS_ONLY : 0 ) | ( ( parms.shade == RAYBAKE_SHADE_FULL && parms.addBounce ) ? RB_EXTRA_BOUNCE_ADD : 0 ) |
							  ( ( parms.shade == RAYBAKE_SHADE_DISTANCE && parms.census ) ? RB_EXTRA_CENSUS : 0 ) |
							  ( ( rb.stats.byVisibility[RB_VIS_FILTER] > 0 && ( parms.shade == RAYBAKE_SHADE_FULL || parms.shade == RAYBAKE_SHADE_BOUNCE ) ) ? RB_EXTRA_FILTERS : 0 ) |
							  ( ( rb.blackWorldBack && rb.stats.worldBackSurfaces > 0 && parms.cullBackFaces ) ? ( RB_EXTRA_WORLD_BACK | ( rb.worldBackAll ? RB_EXTRA_WORLD_BACK_ALL : 0 ) ) : 0 );
	const uint32 binGroupsX = ( LIGHTGRID_COSINE_BINS + 63u ) / 64u;
	const uint32 tileTexels = LIGHTGRID_IRRADIANCE_SIZE * LIGHTGRID_IRRADIANCE_SIZE;
	const float lowest = ( bounce0Mode == LIGHTGRID_BOUNCE0_ADD ) ? -3.4e38f : 0.0f;

	const uint64 wallStart = Sys_Microseconds();
	for( int chunkFirst = 0; chunkFirst < numProbes; )
	{
		const int chunkBatches = idMath::ClampInt( 1, RB_MAX_CHUNK_BATCHES, rb.adaptiveChunkBatches );
		const int chunkMaxProbes = Min( numProbes - chunkFirst, chunkBatches * batch );

		rb.cmd->open();
		rb.cmdOpen = true;
		// Carbon Minor 4: clear counters once per chunk
		rb.cmd->clearBufferUInt( rb.counterBuffer, 0 );

		int activeBatches = 0;
		int chunkDone = 0;
		bool hitTestFail = false;

		while( chunkDone < chunkMaxProbes && activeBatches < chunkBatches )
		{
			const int n = Min( batch, chunkMaxProbes - chunkDone );
			const int globalFirst = chunkFirst + chunkDone;

			rbConstants_t c;
			memset( &c, 0, sizeof( c ) );
			c.batch[0] = F;
			c.batch[1] = S;
			c.batch[2] = n;
			c.batch[3] = ( uint32 )raysPerProbe;
			c.mode[0] = parms.shade;
			c.mode[1] = parms.cullBackFaces ? 1 : 0;
			c.mode[2] = rb.stats.lights;
			c.mode[3] = ( uint32 )texelsPerProbe;
			c.parms[0] = parms.nearPlane;
			c.parms[1] = 0.05f;
			c.parms[2] = 2.0f / ( F * S );
			c.parms[3] = parms.bounceGain;
			c.extra[0] = rb.brdfLutImage;
			c.extra[1] = ( uint32 )rb.numFogs;
			memcpy( &c.extra[2], &microStrength, sizeof( float ) );
			c.extra[3] = extraFlags;

			// Carbon Flaw 6: probeData[p].w MUST use PointInArea(origin), never the grid area index.
			idVec4 probeData[RB_BATCH_MAX_PROBES];
			for( int p = 0; p < n; p++ )
			{
				const int probeArea = ( rb.world != NULL ) ? rb.world->PointInArea( origins[globalFirst + p] ) : -1;
				probeData[p] = idVec4( origins[globalFirst + p].x, origins[globalFirst + p].y, origins[globalFirst + p].z, ( float )probeArea );
			}

			rbProjectConstants_t pc;
			memset( &pc, 0, sizeof( pc ) );
			pc.dims[0] = ( uint32 )n;
			pc.dims[1] = ( uint32 )texelsPerProbe;
			pc.dims[2] = ( uint32 )chunkDone;		// chunk-local tileOutBase
			pc.dims[3] = ( bounce0Mode != LIGHTGRID_BOUNCE0_NONE && bounce0Base >= 0 ) ? ( uint32 )( bounce0Base + globalFirst ) : 0xFFFFFFFFu;		// pass-global bounce0Base
			pc.flags[0] = ( uint32 )bounce0Mode;
			pc.flags[1] = ( dirGain > 1.0f ) ? 1u : 0u;
			pc.flags[2] = ( uint32 )LIGHTGRID_COSINE_BINS;
			pc.flags[3] = tileTexels;
			pc.parms[0] = lowest;
			pc.parms[1] = dirGain;
			pc.parms[2] = LIGHTGRID_VALID_FLOOR;

			rb.cmd->writeBuffer( rb.constantBuffer, &c, sizeof( c ) );
			rb.cmd->writeBuffer( rb.probeBuffer, probeData, n * sizeof( idVec4 ) );

			const int tBase = activeBatches * 3;
			nvrhi::ComputeState state;

			rb.cmd->beginTimerQuery( rb.timers[tBase + 0] );
			state.pipeline = rb.tracePipeline;
			state.bindings = { rb.sceneSet, rb.table };
			rb.cmd->setComputeState( state );
			rb.cmd->dispatch( ( uint32 )( raysPerProbe / 64 ), n, 1 );
			rb.cmd->endTimerQuery( rb.timers[tBase + 0] );

			rb.cmd->beginTimerQuery( rb.timers[tBase + 1] );
			state.bindings = { rb.shadeSet, rb.table };
			if( parms.shade == RAYBAKE_SHADE_FULL )
			{
				state.pipeline = rb.shadePipeline;
				rb.cmd->setComputeState( state );
				rb.cmd->dispatch( ( uint32 )( raysPerProbe / 64 ), n, 1 );
				if( parms.addBounce )
				{
					nvrhi::utils::BufferUavBarrier( rb.cmd, rb.radianceBuffer );
					state.pipeline = rb.bouncePipeline;
					rb.cmd->setComputeState( state );
					rb.cmd->dispatch( ( uint32 )( raysPerProbe / 64 ), n, 1 );
				}
			}
			else if( parms.shade == RAYBAKE_SHADE_BOUNCE )
			{
				state.pipeline = rb.bouncePipeline;
				rb.cmd->setComputeState( state );
				rb.cmd->dispatch( ( uint32 )( raysPerProbe / 64 ), n, 1 );
			}
			else
			{
				state.pipeline = rb.standinPipeline;
				rb.cmd->setComputeState( state );
				rb.cmd->dispatch( ( uint32 )( raysPerProbe / 64 ), n, 1 );
			}
			rb.cmd->endTimerQuery( rb.timers[tBase + 1] );

			// Resolve + GPU cosine-bin + GPU octahedral tile projection timed under resolveMs
			rb.cmd->beginTimerQuery( rb.timers[tBase + 2] );
			state.pipeline = rb.resolvePipeline;
			state.bindings = { rb.resolveSet };
			rb.cmd->setComputeState( state );
			rb.cmd->dispatch( ( uint32 )( texelsPerProbe / 64 ), n, 1 );

			rb.cmd->writeBuffer( rb.projectConstantBuffer, &pc, sizeof( pc ) );
			state.pipeline = rb.binPipeline;
			state.bindings = { rb.binSet };
			rb.cmd->setComputeState( state );
			rb.cmd->dispatch( binGroupsX, n, 1 );

			state.pipeline = rb.tilePipeline;
			state.bindings = { rb.tileSet };
			rb.cmd->setComputeState( state );
			rb.cmd->dispatch( n, 1, 1 );
			rb.cmd->endTimerQuery( rb.timers[tBase + 2] );

			chunkDone += n;
			activeBatches++;

			if( testBatches != NULL && r_bakeRayTestFail.GetInteger() == testBounce1Based )
			{
				if( ++( *testBatches ) == 2 )
				{
					common->Printf( "rays: r_bakeRayTestFail %i: bounce %i's batch %i fails here ( a test )\n", r_bakeRayTestFail.GetInteger(), testBounce1Based, *testBatches );
					hitTestFail = true;
					break;
				}
			}
		}

		const uint64 tileBytes = ( uint64 )chunkDone * RB_TILE_UINTS_PER_PROBE * sizeof( uint32 );
		rb.cmd->copyBuffer( rb.tileReadback, 0, rb.tileBuffer, 0, tileBytes );
		rb.cmd->copyBuffer( rb.counterReadback, 0, rb.counterBuffer, 0, RB_COUNTERS * sizeof( uint32 ) );
		rb.cmd->close();
		rb.cmdOpen = false;

		const uint64 submitStart = Sys_Microseconds();
		device->executeCommandList( rb.cmd );
		device->waitForIdle();
		const double chunkWaitMs = ( Sys_Microseconds() - submitStart ) * 0.001;

		const void* tileSrc = device->mapBuffer( rb.tileReadback, nvrhi::CpuAccessMode::Read );
		if( tileSrc == NULL )
		{
			for( int i = 0; i < activeBatches * 3; i++ )
			{
				device->resetTimerQuery( rb.timers[i] );
			}
			device->runGarbageCollection();
			common->Printf( "rays: the tiles' read-back could not be mapped\n" );
			return false;
		}
		memcpy( outTiles + ( size_t )chunkFirst * RB_TILE_HALFS_PER_PROBE, tileSrc, ( size_t )tileBytes );
		device->unmapBuffer( rb.tileReadback );

		const uint32* counts = ( const uint32* )device->mapBuffer( rb.counterReadback, nvrhi::CpuAccessMode::Read );
		if( counts != NULL )
		{
			if( nonFinite != NULL )
			{
				*nonFinite += ( int )counts[RB_COUNT_NONFINITE];
			}
			if( times != NULL )
			{
				times->primaryRays += counts[RB_COUNT_PRIMARY];
				times->additiveCandidates += counts[RB_COUNT_ADDITIVE];
				times->hits += counts[RB_COUNT_HITS];
				times->frontHits += counts[RB_COUNT_FRONT];
				times->shadowRays += counts[RB_COUNT_SHADOW];
				times->alphaRejected += counts[RB_COUNT_ALPHA];
				times->filterCrossings += counts[RB_COUNT_FILTER];
				times->worldBackRays += counts[RB_COUNT_WORLDBACK];
			}
			device->unmapBuffer( rb.counterReadback );
		}

		if( times != NULL )
		{
			for( int b = 0; b < activeBatches; b++ )
			{
				times->traceMs += device->getTimerQueryTime( rb.timers[b * 3 + 0] ) * 1000.0;
				times->shadeMs += device->getTimerQueryTime( rb.timers[b * 3 + 1] ) * 1000.0;
				times->resolveMs += device->getTimerQueryTime( rb.timers[b * 3 + 2] ) * 1000.0;
			}
			times->probes += chunkDone;
			times->batches += activeBatches;
		}
		// Carbon Minor 4: unconditionally reset every started timer even when times == NULL
		for( int i = 0; i < activeBatches * 3; i++ )
		{
			device->resetTimerQuery( rb.timers[i] );
		}

		// Carbon Flaw 7: MUST run every chunk after waitForIdle() so Queue::m_LastFinishedID advances
		// and volatile constant buffer versions (maxVersions = 64) are recycled.
		device->runGarbageCollection();
		if( rb.noteMemory )
		{
			R_RayBakeNoteGpuMemory();
			rb.noteMemory = false;
		}

		// Adaptive TDR chunk sizing (safe on 8 GB GPUs/iGPUs and saturates fast discrete GPUs)
		if( !hitTestFail && activeBatches == chunkBatches )
		{
			if( chunkWaitMs < 150.0 && rb.adaptiveChunkBatches < RB_MAX_CHUNK_BATCHES )
			{
				rb.adaptiveChunkBatches = Min( RB_MAX_CHUNK_BATCHES, rb.adaptiveChunkBatches * 2 );
			}
			else if( chunkWaitMs > 400.0 && rb.adaptiveChunkBatches > 1 )
			{
				rb.adaptiveChunkBatches = Max( 1, rb.adaptiveChunkBatches / 2 );
			}
		}

		if( hitTestFail )
		{
			return false;
		}
		if( progressFn != NULL )
		{
			progressFn( chunkDone, progressUser );
		}
		chunkFirst += chunkDone;
	}
	if( times != NULL )
	{
		times->wallMs += ( Sys_Microseconds() - wallStart ) * 0.001;
	}
	return true;
}

/*
==================
R_RayBakeTrace
==================
*/
bool R_RayBakeTrace( const idVec3* origins, int numProbes, const rayBakeTraceParms_t& parms, halfFloat_t** faces, int* nonFinite, rayBakeTimes_t* times )
{
	if( !rb.built )
	{
		common->Printf( "rays: no scene to trace\n" );
		return false;
	}
	nvrhi::IDevice* device = deviceManager->GetDevice();
	if( !R_RayBakePrograms( device ) )
	{
		return false;
	}

	const int F = parms.faceSize;
	const int S = Max( 1, parms.sub );
	const uint64 texelsPerProbe = 6ull * F * F;
	const uint64 raysPerProbe = texelsPerProbe * S * S;
	if( raysPerProbe / 64 > 65535 )
	{
		common->Printf( "rays: rayFace%i raySub%i: %llu rays a probe, more than one dispatch row holds ( 65,535 groups of 64 )\n", F, S, ( unsigned long long )raysPerProbe );
		return false;
	}
	int batch = ( parms.batchProbes > 0 ) ? Min( parms.batchProbes, R_RayBakeBatchProbes( F, S ) ) : R_RayBakeBatchProbes( F, S );	// part D: rayBatch<n>
	while( !R_RayBakeBatchBuffers( device, raysPerProbe * batch, texelsPerProbe * batch, batch, false, 0 ) ||
			!R_RayBakeEnsureFaceReadback( device, texelsPerProbe * batch * 8 ) )
	{
		R_RayBakeDropBatchBuffers( device );
		if( batch <= 1 )
		{
			common->Printf( "rays: could not allocate GPU trace batch buffers\n" );
			return false;
		}
		batch = Max( 1, batch / 2 );
	}

	const uint64 wallStart = Sys_Microseconds();
	for( int first = 0; first < numProbes; first += batch )
	{
		const int n = Min( batch, numProbes - first );

		rbConstants_t c;
		memset( &c, 0, sizeof( c ) );
		c.batch[0] = F;
		c.batch[1] = S;
		c.batch[2] = n;
		c.batch[3] = ( uint32 )raysPerProbe;
		c.mode[0] = parms.shade;
		c.mode[1] = parms.cullBackFaces ? 1 : 0;
		c.mode[2] = rb.stats.lights;
		c.mode[3] = ( uint32 )texelsPerProbe;
		c.parms[0] = parms.nearPlane;
		c.parms[1] = 0.05f;		// the shadow ray's start off the surface ( design 2.6 item 5's least bias )
		c.parms[2] = 2.0f / ( F * S );		// a sub-ray's angular step at the face's centre ( the alpha test's footprint )
		c.parms[3] = parms.bounceGain;
		c.extra[0] = rb.brdfLutImage;
		c.extra[1] = ( uint32 )rb.numFogs;
		// TRACK J ( WP-J9 at the GTAO merge ): a grid capture's legacy interaction programs draw the AO microshadow at the
		// view's rpPSXDistortions.w ( r_aoMicroShadows, clamped as DrawView clamps it ); the shade's PBR pass takes the same
		const float microStrength = idMath::ClampFloat( 0.0f, 1.0f, r_aoMicroShadows.GetFloat() );
		memcpy( &c.extra[2], &microStrength, sizeof( float ) );
		c.extra[3] = ( rb.lightsOnly ? RB_EXTRA_LIGHTS_ONLY : 0 ) | ( ( parms.shade == RAYBAKE_SHADE_FULL && parms.addBounce ) ? RB_EXTRA_BOUNCE_ADD : 0 ) |
					 ( ( parms.shade == RAYBAKE_SHADE_DISTANCE && parms.census ) ? RB_EXTRA_CENSUS : 0 ) |
					 ( ( rb.stats.byVisibility[RB_VIS_FILTER] > 0 && ( parms.shade == RAYBAKE_SHADE_FULL || parms.shade == RAYBAKE_SHADE_BOUNCE ) ) ? RB_EXTRA_FILTERS : 0 ) |
					 ( ( rb.blackWorldBack && rb.stats.worldBackSurfaces > 0 && parms.cullBackFaces ) ? ( RB_EXTRA_WORLD_BACK | ( rb.worldBackAll ? RB_EXTRA_WORLD_BACK_ALL : 0 ) ) : 0 );	// review stage 2

		idVec4 probeData[RB_BATCH_MAX_PROBES];
		for( int p = 0; p < n; p++ )
		{
			// review stage 2: w the probe's area, as the capture's view takes it ( PointInArea; -1 outside every area ): the
			// back-face query's rule ( lightgrid_trace.cs )
			const int probeArea = ( rb.world != NULL ) ? rb.world->PointInArea( origins[first + p] ) : -1;
			probeData[p] = idVec4( origins[first + p].x, origins[first + p].y, origins[first + p].z, ( float )probeArea );
		}

		rb.cmd->open();
		rb.cmdOpen = true;
		rb.cmd->writeBuffer( rb.constantBuffer, &c, sizeof( c ) );
		rb.cmd->writeBuffer( rb.probeBuffer, probeData, n * sizeof( idVec4 ) );
		rb.cmd->clearBufferUInt( rb.counterBuffer, 0 );

		nvrhi::ComputeState state;

		rb.cmd->beginTimerQuery( rb.timers[0] );
		state.pipeline = rb.tracePipeline;
		state.bindings = { rb.sceneSet, rb.table };
		rb.cmd->setComputeState( state );
		rb.cmd->dispatch( ( uint32 )( raysPerProbe / 64 ), n, 1 );
		rb.cmd->endTimerQuery( rb.timers[0] );

		// the shade: the stand-in or the unified PBR shade program
		rb.cmd->beginTimerQuery( rb.timers[1] );
		state.bindings = { rb.shadeSet, rb.table };
		if( parms.shade == RAYBAKE_SHADE_FULL )
		{
			state.pipeline = rb.shadePipeline;
			rb.cmd->setComputeState( state );
			rb.cmd->dispatch( ( uint32 )( raysPerProbe / 64 ), n, 1 );
			if( parms.addBounce )
			{
				// part D ( rayNoShortcut ): the bounce term added to what the shade wrote; the same sets, so a barrier ( ruling 5 )
				nvrhi::utils::BufferUavBarrier( rb.cmd, rb.radianceBuffer );
				state.pipeline = rb.bouncePipeline;
				rb.cmd->setComputeState( state );
				rb.cmd->dispatch( ( uint32 )( raysPerProbe / 64 ), n, 1 );
			}
		}
		else if( parms.shade == RAYBAKE_SHADE_BOUNCE )
		{
			// part D: a later bounce by the shortcut: the bounce program alone writes the radiance
			state.pipeline = rb.bouncePipeline;
			rb.cmd->setComputeState( state );
			rb.cmd->dispatch( ( uint32 )( raysPerProbe / 64 ), n, 1 );
		}
		else
		{
			state.pipeline = rb.standinPipeline;
			rb.cmd->setComputeState( state );
			rb.cmd->dispatch( ( uint32 )( raysPerProbe / 64 ), n, 1 );
		}
		rb.cmd->endTimerQuery( rb.timers[1] );

		rb.cmd->beginTimerQuery( rb.timers[2] );
		state.pipeline = rb.resolvePipeline;
		state.bindings = { rb.resolveSet };
		rb.cmd->setComputeState( state );
		rb.cmd->dispatch( ( uint32 )( texelsPerProbe / 64 ), n, 1 );
		rb.cmd->endTimerQuery( rb.timers[2] );

		rb.cmd->copyBuffer( rb.faceReadback, 0, rb.faceBuffer, 0, n * texelsPerProbe * 8 );
		rb.cmd->copyBuffer( rb.counterReadback, 0, rb.counterBuffer, 0, RB_COUNTERS * sizeof( uint32 ) );
		rb.cmd->close();
		rb.cmdOpen = false;

		device->executeCommandList( rb.cmd );
		device->waitForIdle();

		// the faces, as CalculateLightGridPointJob reads them: per side faceSize x faceSize RGB16F, row-major
		const uint16* src = ( const uint16* )device->mapBuffer( rb.faceReadback, nvrhi::CpuAccessMode::Read );
		if( src == NULL )
		{
			common->Printf( "rays: the faces' read-back could not be mapped\n" );
			return false;
		}
		int bad = 0;
		for( int p = 0; p < n; p++ )
		{
			for( int side = 0; side < 6; side++ )
			{
				halfFloat_t* face = ( halfFloat_t* )Mem_Alloc( F * F * 3 * sizeof( halfFloat_t ), TAG_IMAGE );
				faces[( first + p ) * 6 + side] = face;
				const uint16* s = src + ( ( uint64 )p * texelsPerProbe + ( uint64 )side * F * F ) * 4;
				for( int t = 0; t < F * F; t++ )
				{
					uint16 r = s[t * 4 + 0], g = s[t * 4 + 1], b = s[t * 4 + 2];
					if( ( r & 0x7C00 ) == 0x7C00 || ( g & 0x7C00 ) == 0x7C00 || ( b & 0x7C00 ) == 0x7C00 )
					{
						r = g = b = 0;		// D17: a non-finite texel is black in all three, and counted
						bad++;
					}
					face[t * 3 + 0] = r;
					face[t * 3 + 1] = g;
					face[t * 3 + 2] = b;
				}
			}
		}
		device->unmapBuffer( rb.faceReadback );
		if( nonFinite != NULL )
		{
			*nonFinite += bad;
		}

		if( times != NULL )
		{
			const uint32* counts = ( const uint32* )device->mapBuffer( rb.counterReadback, nvrhi::CpuAccessMode::Read );
			if( counts != NULL )
			{
				times->primaryRays += counts[RB_COUNT_PRIMARY];
				times->additiveCandidates += counts[RB_COUNT_ADDITIVE];
				times->hits += counts[RB_COUNT_HITS];
				times->frontHits += counts[RB_COUNT_FRONT];
				times->shadowRays += counts[RB_COUNT_SHADOW];
				times->alphaRejected += counts[RB_COUNT_ALPHA];
				times->filterCrossings += counts[RB_COUNT_FILTER];
				times->worldBackRays += counts[RB_COUNT_WORLDBACK];
				device->unmapBuffer( rb.counterReadback );
			}
			times->traceMs += device->getTimerQueryTime( rb.timers[0] ) * 1000.0;
			times->shadeMs += device->getTimerQueryTime( rb.timers[1] ) * 1000.0;
			times->resolveMs += device->getTimerQueryTime( rb.timers[2] ) * 1000.0;
			times->probes += n;
			times->batches++;
		}
		for( int i = 0; i < 3; i++ )
		{
			device->resetTimerQuery( rb.timers[i] );
		}

		// the device's garbage is collected only at a swap otherwise ( RenderBackend_NVRHI.cpp )
		device->runGarbageCollection();
		if( rb.noteMemory )
		{
			R_RayBakeNoteGpuMemory();		// once after the batch buffers are made: the scan is not free
			rb.noteMemory = false;
		}
	}
	if( times != NULL )
	{
		times->wallMs += ( Sys_Microseconds() - wallStart ) * 0.001;
	}
	return true;
}

/*
==================
R_RayBakeBounceSetup, R_RayBakeBounce0Store, R_RayBakeCensus ( part D )
==================
*/
// an atlas the bake wrote all black: every probe of its area was marked invalid ( rayValid ); like an area with no valid probe,
// it gives no grid ( Neon D3 )
static bool R_RayBakeAtlasEmpty( const idList<halfFloat_t>& atlas )
{
	for( int i = 0; i < atlas.Num(); i++ )
	{
		if( ( atlas[i] & 0x7FFF ) != 0 )
		{
			return false;
		}
	}
	return true;
}

bool R_RayBakeBounceSetup( idRenderWorldLocal* world, const idList<idList<halfFloat_t>, TAG_RENDER>& prevAtlases, bool useBC6H, bool quiet )
{
	if( !rb.built )
	{
		common->Printf( "rays: no scene for the bounce\n" );
		return false;
	}
	nvrhi::IDevice* device = deviceManager->GetDevice();
	if( !R_RayBakePrograms( device ) )
	{
		return false;
	}

	if( rb.bounceAtlases.Num() != rb.numAreas )
	{
		rb.bounceAtlases.SetNum( rb.numAreas );
	}
	if( rb.bounceAtlasSizes.Num() != rb.numAreas )
	{
		rb.bounceAtlasSizes.SetNum( rb.numAreas );
		for( int a = 0; a < rb.numAreas; a++ )
		{
			rb.bounceAtlasSizes[a].Set( 0, 0 );
		}
	}
	nvrhi::ITexture* blackTex = globalImages->blackImage->GetTextureHandle();
	if( rb.tableSlotTex.Num() != rb.numAreas )
	{
		rb.tableSlotTex.SetNum( rb.numAreas );
		for( int a = 0; a < rb.numAreas; a++ )
		{
			device->writeDescriptorTable( rb.table, nvrhi::BindingSetItem::Texture_SRV( rb.atlasTableBase + a, blackTex ) );
			rb.tableSlotTex[a] = blackTex;
		}
	}

	idList<rbGridArea_t, TAG_RENDER> areas;
	areas.SetNum( Max( 1, rb.numAreas ) );
	memset( areas.Ptr(), 0, areas.Num() * sizeof( rbGridArea_t ) );
	idList<byte, TAG_RENDER> valid;
	valid.SetNum( Max( 1, rb.numAreas ) );
	memset( valid.Ptr(), 0, valid.Num() );
	idList<halfFloat_t, TAG_RENDER> rgba;
	int numValid = 0;
	uint64 atlasBytes = 0;
	bool createdAnyAtlas = false;

	rb.cmd->open();
	rb.cmdOpen = true;
	for( int a = 0; a < rb.numAreas && a < world->NumAreas(); a++ )
	{
		const LightGrid& grid = world->portalAreas[a].lightGrid;
		if( grid.lightGridPoints.Num() == 0 )
		{
			if( rb.tableSlotTex[a] != blackTex )
			{
				device->writeDescriptorTable( rb.table, nvrhi::BindingSetItem::Texture_SRV( rb.atlasTableBase + a, blackTex ) );
				rb.tableSlotTex[a] = blackTex;
			}
			continue;
		}
		const int w = grid.lightGridBounds[0] * grid.lightGridBounds[2] * LIGHTGRID_IRRADIANCE_SIZE;
		const int h = grid.lightGridBounds[1] * LIGHTGRID_IRRADIANCE_SIZE;
		nvrhi::ITexture* tex = NULL;
		idVec2i res( w, h );
		if( useBC6H )
		{
			// rayBounceBC6H ( gate 3a ): the atlas the reload made, as a capture reads it
			if( a < prevAtlases.Num() && R_RayBakeAtlasEmpty( prevAtlases[a] ) )
			{
				if( rb.tableSlotTex[a] != blackTex )
				{
					device->writeDescriptorTable( rb.table, nvrhi::BindingSetItem::Texture_SRV( rb.atlasTableBase + a, blackTex ) );
					rb.tableSlotTex[a] = blackTex;
				}
				continue;		// Neon D3: no valid probe this bake
			}
			idImage* image = grid.GetIrradianceImage();
			// Tier 1A fix: LoadLightGridImages() only sets image->deferredPurge/unload; force lazy upload if not yet loaded
			if( image != NULL && !image->IsDefaulted() && !image->IsLoaded() )
			{
				image->ActuallyLoadImage( false, rb.cmd );
			}
			if( image == NULL || image->IsDefaulted() || !image->IsLoaded() || image->GetTextureHandle() == NULL )
			{
				if( rb.tableSlotTex[a] != blackTex )
				{
					device->writeDescriptorTable( rb.table, nvrhi::BindingSetItem::Texture_SRV( rb.atlasTableBase + a, blackTex ) );
					rb.tableSlotTex[a] = blackTex;
				}
				continue;
			}
			tex = image->GetTextureHandle();
			res = image->GetUploadResolution();
		}
		else
		{
			// an RGBA16F copy of the bake's own atlas of the bounce before ( full precision, design 2.6 item 9 ); an area the
			// bake did not write this time has no grid here ( a capture would read whatever atlas it had loaded )
			if( a >= prevAtlases.Num() || prevAtlases[a].Num() != w * h * 3 || R_RayBakeAtlasEmpty( prevAtlases[a] ) )
			{
				// Carbon Flaw 6: unbind inactive slot back to blackTex while preserving rb.bounceAtlases[a] for later reuse
				if( rb.tableSlotTex[a] != blackTex )
				{
					device->writeDescriptorTable( rb.table, nvrhi::BindingSetItem::Texture_SRV( rb.atlasTableBase + a, blackTex ) );
					rb.tableSlotTex[a] = blackTex;
				}
				continue;
			}
			if( rb.bounceAtlases[a] == NULL || rb.bounceAtlasSizes[a].x != w || rb.bounceAtlasSizes[a].y != h )
			{
				if( rb.bounceAtlases[a] != NULL )
				{
					if( rb.tableSlotTex[a] != blackTex )
					{
						device->writeDescriptorTable( rb.table, nvrhi::BindingSetItem::Texture_SRV( rb.atlasTableBase + a, blackTex ) );
						rb.tableSlotTex[a] = blackTex;
					}
					rb.bounceAtlases[a] = nullptr;
				}
				nvrhi::TextureDesc desc;
				desc.width = w;
				desc.height = h;
				desc.format = nvrhi::Format::RGBA16_FLOAT;
				desc.debugName = va( "RayBake/BounceAtlas%i", a );
				desc.initialState = nvrhi::ResourceStates::ShaderResource;
				desc.keepInitialState = true;
				rb.bounceAtlases[a] = device->createTexture( desc );
				if( rb.bounceAtlases[a] == NULL )
				{
					common->Printf( "rays: the bounce atlas of area %i could not be made\n", a );
					rb.cmd->close();
					rb.cmdOpen = false;
					device->executeCommandList( rb.cmd );	// its recorded uploads end with it ( Neon, part D check 1 )
					return false;		// Neon D1: the bake stops ( R_BakeEnd gives everything back )
				}
				rb.bounceAtlasSizes[a].Set( w, h );
				createdAnyAtlas = true;
			}
			rgba.SetNum( w * h * 4 );
			const halfFloat_t* src = prevAtlases[a].Ptr();
			for( int t = 0; t < w * h; t++ )
			{
				rgba[t * 4 + 0] = src[t * 3 + 0];
				rgba[t * 4 + 1] = src[t * 3 + 1];
				rgba[t * 4 + 2] = src[t * 3 + 2];
				rgba[t * 4 + 3] = 0x3C00;		// 1.0
			}
			rb.cmd->writeTexture( rb.bounceAtlases[a], 0, 0, rgba.Ptr(), w * 4 * sizeof( halfFloat_t ) );
			tex = rb.bounceAtlases[a];
			atlasBytes += ( uint64 )w * h * 8;
		}
		// Neon CRITICAL #2: under useBC6H, LoadLightGridImages(true) purges and recreates idImage textures whose
		// heap address can alias the freed pointer; unconditionally refresh descriptor slots when useBC6H is active.
		if( useBC6H || rb.tableSlotTex[a] != tex )
		{
			device->writeDescriptorTable( rb.table, nvrhi::BindingSetItem::Texture_SRV( rb.atlasTableBase + a, tex ) );
			rb.tableSlotTex[a] = useBC6H ? NULL : tex;
		}

		rbGridArea_t& G = areas[a];
		G.origin.Set( grid.lightGridOrigin.x, grid.lightGridOrigin.y, grid.lightGridOrigin.z, 1.0f );
		G.size.Set( grid.lightGridSize.x, grid.lightGridSize.y, grid.lightGridSize.z, 1.0f );
		G.bounds.Set( ( float )grid.lightGridBounds[0], ( float )grid.lightGridBounds[1], ( float )grid.lightGridBounds[2], 1.0f );
		R_LightGridTileParms( grid, G.tile );
		G.texSize.Set( ( float )res.x, ( float )res.y, 1.0f / res.x, 1.0f / res.y );
		G.image[0] = rb.atlasTableBase + a;
		G.image[1] = 1;
		valid[a] = 1;
		numValid++;
	}

	// every surface's area: the centre's if its entity references it and it has a grid, else the first referenced one that has
	const int numSurfaces = rb.surfaceCentreArea.Num();
	idList<uint32, TAG_RENDER> surfaceAreas;
	surfaceAreas.SetNum( Max( 1, numSurfaces ) );
	int withArea = 0;
	for( int s = 0; s < numSurfaces; s++ )
	{
		uint32 result = RB_NO_INDEX;
		const int centre = rb.surfaceCentreArea[s];
		if( centre != -2 )
		{
			const int first = rb.surfaceRefFirst[s];
			const int count = rb.surfaceRefCount[s];
			for( int i = 0; i < count && result == RB_NO_INDEX; i++ )
			{
				const int ref = rb.surfaceRefAreas[first + i];
				if( ref == centre && ref < rb.numAreas && valid[ref] )
				{
					result = ( uint32 )ref;
				}
			}
			for( int i = 0; i < count && result == RB_NO_INDEX; i++ )
			{
				const int ref = rb.surfaceRefAreas[first + i];
				if( ref < rb.numAreas && valid[ref] )
				{
					result = ( uint32 )ref;
				}
			}
		}
		surfaceAreas[s] = result;
		withArea += ( result != RB_NO_INDEX ) ? 1 : 0;
	}
	R_RayBakeWrite( rb.cmd, rb.gridAreaBuffer, areas.Ptr(), rb.numAreas * sizeof( rbGridArea_t ) );
	R_RayBakeWrite( rb.cmd, rb.surfaceAreaBuffer, surfaceAreas.Ptr(), numSurfaces * sizeof( uint32 ) );
	rb.cmd->close();
	rb.cmdOpen = false;
	device->executeCommandList( rb.cmd );
	device->waitForIdle();
	device->runGarbageCollection();
	if( !quiet || createdAnyAtlas )
	{
		R_RayBakeNoteGpuMemory();
	}

	if( !quiet )
	{
		common->Printf( "rays: bounce read: %i areas with a grid ( %s%s ), %i of %i surfaces with an area\n", numValid,
						useBC6H ? "the BC6H atlases, rayBounceBC6H" : "RGBA16F copies of the bake's atlases, ", useBC6H ? "" : va( "%.2f MB", atlasBytes / ( 1024.0 * 1024.0 ) ),
						withArea, numSurfaces );
	}
	return true;
}

float* R_RayBakeBounce0Store( int64 numFloats )
{
	if( rb.bounce0 != NULL )
	{
		Mem_Free( rb.bounce0 );
		rb.bounce0 = NULL;
	}
	if( numFloats <= 0 )
	{
		return NULL;
	}
	rb.bounce0 = ( float* )Mem_Alloc( ( size_t )numFloats * sizeof( float ), TAG_RENDER );
	if( rb.bounce0 != NULL )
	{
		memset( rb.bounce0, 0, ( size_t )numFloats * sizeof( float ) );
	}
	return rb.bounce0;
}

bool R_RayBakeCensus( const idVec3* origins, int numProbes, int* backHits, int* hits, int* leftOut, rayBakeTimes_t* times )
{
	if( numProbes <= 0 )
	{
		return true;
	}
	if( !rb.built )
	{
		common->Printf( "rays: no scene for the census\n" );
		return false;
	}
	nvrhi::IDevice* device = deviceManager->GetDevice();
	if( !R_RayBakePrograms( device ) )
	{
		return false;
	}

	// Carbon Minor 6: inspect mapped rb.faceReadback directly in batches of up to 128 probes (6 MiB at F=32),
	// eliminating 6 * numProbes heap Mem_Alloc / Mem_Free calls.
	const int F = 32;
	const uint64 texelsPerProbe = 6ull * F * F;
	const uint64 raysPerProbe = texelsPerProbe;
	int batch = R_RayBakeBatchProbes( F, 1 );
	while( !R_RayBakeBatchBuffers( device, raysPerProbe * batch, texelsPerProbe * batch, batch, false, 0 ) ||
			!R_RayBakeEnsureFaceReadback( device, texelsPerProbe * batch * 8 ) )
	{
		R_RayBakeDropBatchBuffers( device );
		if( batch <= 1 )
		{
			common->Printf( "rays: could not allocate census batch buffers\n" );
			return false;
		}
		batch = Max( 1, batch / 2 );
	}

	const uint64 wallStart = Sys_Microseconds();
	for( int first = 0; first < numProbes; first += batch )
	{
		const int n = Min( batch, numProbes - first );

		rbConstants_t c;
		memset( &c, 0, sizeof( c ) );
		c.batch[0] = F;
		c.batch[1] = 1;
		c.batch[2] = n;
		c.batch[3] = ( uint32 )raysPerProbe;
		c.mode[0] = RAYBAKE_SHADE_DISTANCE;
		c.mode[1] = 0;		// no back-face culling
		c.mode[2] = rb.stats.lights;
		c.mode[3] = ( uint32 )texelsPerProbe;
		c.parms[0] = 0.0f;
		c.parms[1] = 0.05f;
		c.parms[2] = 2.0f / F;
		c.parms[3] = 0.0f;
		c.extra[0] = rb.brdfLutImage;
		c.extra[1] = ( uint32 )rb.numFogs;
		c.extra[3] = ( rb.lightsOnly ? RB_EXTRA_LIGHTS_ONLY : 0 ) | ( ( leftOut != NULL ) ? RB_EXTRA_CENSUS : 0 );

		idVec4 probeData[RB_BATCH_MAX_PROBES];
		for( int p = 0; p < n; p++ )
		{
			const int probeArea = ( rb.world != NULL ) ? rb.world->PointInArea( origins[first + p] ) : -1;
			probeData[p] = idVec4( origins[first + p].x, origins[first + p].y, origins[first + p].z, ( float )probeArea );
		}

		rb.cmd->open();
		rb.cmdOpen = true;
		rb.cmd->writeBuffer( rb.constantBuffer, &c, sizeof( c ) );
		rb.cmd->writeBuffer( rb.probeBuffer, probeData, n * sizeof( idVec4 ) );
		rb.cmd->clearBufferUInt( rb.counterBuffer, 0 );

		nvrhi::ComputeState state;

		rb.cmd->beginTimerQuery( rb.timers[0] );
		state.pipeline = rb.tracePipeline;
		state.bindings = { rb.sceneSet, rb.table };
		rb.cmd->setComputeState( state );
		rb.cmd->dispatch( ( uint32 )( raysPerProbe / 64 ), n, 1 );
		rb.cmd->endTimerQuery( rb.timers[0] );

		rb.cmd->beginTimerQuery( rb.timers[1] );
		state.pipeline = rb.standinPipeline;
		state.bindings = { rb.shadeSet, rb.table };
		rb.cmd->setComputeState( state );
		rb.cmd->dispatch( ( uint32 )( raysPerProbe / 64 ), n, 1 );
		rb.cmd->endTimerQuery( rb.timers[1] );

		rb.cmd->beginTimerQuery( rb.timers[2] );
		state.pipeline = rb.resolvePipeline;
		state.bindings = { rb.resolveSet };
		rb.cmd->setComputeState( state );
		rb.cmd->dispatch( ( uint32 )( texelsPerProbe / 64 ), n, 1 );
		rb.cmd->endTimerQuery( rb.timers[2] );

		rb.cmd->copyBuffer( rb.faceReadback, 0, rb.faceBuffer, 0, ( uint64 )n * texelsPerProbe * 8 );
		rb.cmd->copyBuffer( rb.counterReadback, 0, rb.counterBuffer, 0, RB_COUNTERS * sizeof( uint32 ) );
		rb.cmd->close();
		rb.cmdOpen = false;

		device->executeCommandList( rb.cmd );
		device->waitForIdle();

		const uint16* src = ( const uint16* )device->mapBuffer( rb.faceReadback, nvrhi::CpuAccessMode::Read );
		if( src == NULL )
		{
			for( int i = 0; i < 3; i++ )
			{
				device->resetTimerQuery( rb.timers[i] );
			}
			device->runGarbageCollection();
			common->Printf( "rays: the census read-back could not be mapped\n" );
			return false;
		}
		for( int p = 0; p < n; p++ )
		{
			int back = 0, any = 0, left = 0;
			const uint16* s = src + ( uint64 )p * texelsPerProbe * 4;
			for( uint64 t = 0; t < texelsPerProbe; t++ )
			{
				uint16 r = s[t * 4 + 0], g = s[t * 4 + 1], b = s[t * 4 + 2];
				if( ( r & 0x7C00 ) == 0x7C00 || ( g & 0x7C00 ) == 0x7C00 || ( b & 0x7C00 ) == 0x7C00 )
				{
					g = b = 0;
				}
				left += ( b & 0x8000 ) ? 1 : 0;
				if( ( b & 0x7FFF ) == 0x3C00 )
				{
					any++;
					back += ( g == 0 ) ? 1 : 0;
				}
			}
			backHits[first + p] = back;
			hits[first + p] = any;
			if( leftOut != NULL )
			{
				leftOut[first + p] = left;
			}
		}
		device->unmapBuffer( rb.faceReadback );

		if( times != NULL )
		{
			const uint32* counts = ( const uint32* )device->mapBuffer( rb.counterReadback, nvrhi::CpuAccessMode::Read );
			if( counts != NULL )
			{
				times->primaryRays += counts[RB_COUNT_PRIMARY];
				times->additiveCandidates += counts[RB_COUNT_ADDITIVE];
				times->hits += counts[RB_COUNT_HITS];
				times->frontHits += counts[RB_COUNT_FRONT];
				times->shadowRays += counts[RB_COUNT_SHADOW];
				times->alphaRejected += counts[RB_COUNT_ALPHA];
				times->filterCrossings += counts[RB_COUNT_FILTER];
				times->worldBackRays += counts[RB_COUNT_WORLDBACK];
				device->unmapBuffer( rb.counterReadback );
			}
			times->traceMs += device->getTimerQueryTime( rb.timers[0] ) * 1000.0;
			times->shadeMs += device->getTimerQueryTime( rb.timers[1] ) * 1000.0;
			times->resolveMs += device->getTimerQueryTime( rb.timers[2] ) * 1000.0;
			times->probes += n;
			times->batches++;
		}
		for( int i = 0; i < 3; i++ )
		{
			device->resetTimerQuery( rb.timers[i] );
		}
		device->runGarbageCollection();
	}
	if( times != NULL )
	{
		times->wallMs += ( Sys_Microseconds() - wallStart ) * 0.001;
	}
	return true;
}

void R_RayBakePrintTimes( const char* label, const rayBakeTimes_t& t, int faceSize, int sub )
{
	const double gpuMs = t.traceMs + t.shadeMs + t.resolveMs;
	const double rays = ( double )t.primaryRays + ( double )t.shadowRays;
	common->Printf( "rays: %s: %i probes in %i batches, rayFace%i raySub%i: primary %llu ( hits %.1f %%, front faces %.1f %% of hits ), additive candidates %llu, shadow rays %llu ( %.2f a primary ray ), candidates the alpha test turned away %llu\n",
					label, t.probes, t.batches, faceSize, sub, ( unsigned long long )t.primaryRays, t.primaryRays ? 100.0 * t.hits / t.primaryRays : 0.0,
					t.hits ? 100.0 * t.frontHits / t.hits : 0.0, ( unsigned long long )t.additiveCandidates, ( unsigned long long )t.shadowRays,
					t.primaryRays ? ( double )t.shadowRays / t.primaryRays : 0.0, ( unsigned long long )t.alphaRejected );
	common->Printf( "rays: %s: filter surfaces crossed over the hits %llu ( %.3f a primary ray )\n", label, ( unsigned long long )t.filterCrossings,
					t.primaryRays ? ( double )t.filterCrossings / t.primaryRays : 0.0 );
	common->Printf( "rays: %s: primary rays ended black on a world back face %llu ( %.3f %% )\n", label, ( unsigned long long )t.worldBackRays,
					t.primaryRays ? 100.0 * ( double )t.worldBackRays / t.primaryRays : 0.0 );
	common->Printf( "rays: %s: GPU trace %.1f ms, shade %.1f ms, resolve %.1f ms ( %.1f ms ); wall %.1f ms; %.1f M rays/s by GPU time ( primary and shadow ), %.1f probes/s by wall time\n",
					label, t.traceMs, t.shadeMs, t.resolveMs, gpuMs, t.wallMs, gpuMs > 0.0 ? rays / ( gpuMs * 1000.0 ) : 0.0, t.wallMs > 0.0 ? t.probes / ( t.wallMs * 0.001 ) : 0.0 );
	common->Printf( "rays: %s: GPU memory: scene %.2f MB, batch buffers %.2f MB; process %lld KiB before the scene, peak %lld KiB\n",
					label, rb.sceneBytes / ( 1024.0 * 1024.0 ), rb.batchBytes / ( 1024.0 * 1024.0 ), ( long long )rb.gpuKiBBefore, ( long long )rb.gpuKiBPeak );
}

/*
==================
R_RayBakeRelease
==================
*/
template< class T >
static void R_RayBakeDrop( T& handle, int& objects, unsigned long& stillHeld )
{
	if( handle != NULL )
	{
		objects++;
		stillHeld += handle.Reset();
	}
}

void R_RayBakeRelease( bool print )
{
	rb.world = NULL;		// review stage 2: never read after the bake
	// nothing made, nothing to do: a capture bake's R_BakeEnd waits for nothing here
	bool any = rb.cmd != NULL || rb.bouncePipeline != NULL || rb.binPipeline != NULL || rb.tilePipeline != NULL ||
			   rb.tlas != NULL || rb.sceneLayout != NULL || rb.tableLayout != NULL || rb.table != NULL ||
			   rb.resolveLayout != NULL || rb.binLayout != NULL || rb.tileLayout != NULL ||
			   rb.constantBuffer != NULL || rb.projectConstantBuffer != NULL ||
			   rb.vertexBuffer != NULL || rb.indexBuffer != NULL || rb.triBuffer != NULL || rb.surfaceBuffer != NULL ||
			   rb.lightListBuffer != NULL || rb.lightBuffer != NULL || rb.triVertBuffer != NULL || rb.vertexAttribBuffer != NULL ||
			   rb.interBuffer != NULL || rb.alphaBuffer != NULL || rb.recordBuffer != NULL || rb.stageBuffer != NULL ||
			   rb.hitBuffer != NULL || rb.radianceBuffer != NULL || rb.additiveBuffer != NULL || rb.faceBuffer != NULL ||
			   rb.binFluxBuffer != NULL || rb.tileBuffer != NULL || rb.tileReadback != NULL ||
			   rb.cosineBinMetaBuffer != NULL || rb.cosineSampleBuffer != NULL || rb.cosineBinDirBuffer != NULL || rb.tileDirBuffer != NULL ||
			   rb.bounce0GpuBuffer != NULL || rb.images.Num() > 0 || rb.cubes.Num() > 0 || rb.dummyCube != NULL ||
			   rb.fogBuffer != NULL || rb.gridAreaBuffer != NULL || rb.surfaceAreaBuffer != NULL ||
			   rb.bounceAtlases.Num() > 0 || rb.bounce0 != NULL || rb.cachedSurfs.Num() > 0 || rb.cachedModLights.Num() > 0;
	for( int c = 0; c < RB_CATEGORIES; c++ )
	{
		any = any || rb.blas[c] != NULL;
	}
	if( !any )
	{
		memset( &rb.stats, 0, sizeof( rb.stats ) );
		rb.built = false;
		return;
	}

	nvrhi::IDevice* device = ( deviceManager != NULL ) ? deviceManager->GetDevice() : NULL;
	if( rb.cmdOpen && rb.cmd != NULL )
	{
		// an error between open and execute: the list is closed and run, so its recorded references end with it
		rb.cmd->close();
		rb.cmdOpen = false;
		if( device != NULL )
		{
			device->executeCommandList( rb.cmd );
		}
	}
	if( device != NULL )
	{
		device->waitForIdle();
		device->runGarbageCollection();
	}

	int objects = 0;
	unsigned long stillHeld = 0;
	const uint64 bytes = rb.sceneBytes + rb.batchBytes;

	// the sets name the buffers and the structure; the pipelines name the layouts
	R_RayBakeDrop( rb.sceneSet, objects, stillHeld );
	R_RayBakeDrop( rb.shadeSet, objects, stillHeld );
	R_RayBakeDrop( rb.resolveSet, objects, stillHeld );
	R_RayBakeDrop( rb.binSet, objects, stillHeld );
	R_RayBakeDrop( rb.tileSet, objects, stillHeld );
	R_RayBakeDrop( rb.tracePipeline, objects, stillHeld );
	R_RayBakeDrop( rb.standinPipeline, objects, stillHeld );
	R_RayBakeDrop( rb.shadePipeline, objects, stillHeld );
	R_RayBakeDrop( rb.resolvePipeline, objects, stillHeld );
	R_RayBakeDrop( rb.bouncePipeline, objects, stillHeld );
	R_RayBakeDrop( rb.binPipeline, objects, stillHeld );
	R_RayBakeDrop( rb.tilePipeline, objects, stillHeld );
	R_RayBakeDrop( rb.table, objects, stillHeld );
	for( int a = 0; a < rb.bounceAtlases.Num(); a++ )
	{
		R_RayBakeDrop( rb.bounceAtlases[a], objects, stillHeld );
	}
	rb.bounceAtlases.Clear();
	rb.bounceAtlasSizes.Clear();
	rb.tableSlotTex.Clear();
	R_RayBakeDrop( rb.fogBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.gridAreaBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.surfaceAreaBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.sceneLayout, objects, stillHeld );
	R_RayBakeDrop( rb.tableLayout, objects, stillHeld );
	R_RayBakeDrop( rb.resolveLayout, objects, stillHeld );
	R_RayBakeDrop( rb.binLayout, objects, stillHeld );
	R_RayBakeDrop( rb.tileLayout, objects, stillHeld );
	for( int i = 0; i < RB_MAX_CHUNK_BATCHES * 3; i++ )
	{
		R_RayBakeDrop( rb.timers[i], objects, stillHeld );
	}
	R_RayBakeDrop( rb.tlas, objects, stillHeld );
	for( int c = 0; c < RB_CATEGORIES; c++ )
	{
		R_RayBakeDrop( rb.blas[c], objects, stillHeld );
	}
	R_RayBakeDrop( rb.constantBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.projectConstantBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.probeBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.hitBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.radianceBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.additiveBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.dummyUavBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.dummyCube, objects, stillHeld );
	R_RayBakeDrop( rb.zeroAlphaSampler, objects, stillHeld );
	R_RayBakeDrop( rb.faceBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.faceReadback, objects, stillHeld );
	R_RayBakeDrop( rb.binFluxBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.tileBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.tileReadback, objects, stillHeld );
	R_RayBakeDrop( rb.counterBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.counterReadback, objects, stillHeld );
	R_RayBakeDrop( rb.cosineBinMetaBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.cosineSampleBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.cosineBinDirBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.tileDirBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.bounce0GpuBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.vertexBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.indexBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.triBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.surfaceBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.lightListBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.lightBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.triVertBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.vertexAttribBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.interBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.alphaBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.recordBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.stageBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.cmd, objects, stillHeld );

	if( device != NULL )
	{
		device->runGarbageCollection();
	}

	if( print && objects > 0 )
	{
		common->Printf( "rays: released %i GPU objects ( %.2f MB by their memory requirements ); references still held elsewhere %lu; process GPU memory %lld KiB before the scene, peak %lld KiB, now %lld KiB\n",
						objects, bytes / ( 1024.0 * 1024.0 ), stillHeld, ( long long )rb.gpuKiBBefore, ( long long )rb.gpuKiBPeak, ( long long )R_RayBakeProcessGpuKiB() );
	}

	// part D: the bounce-0 store ( CPU ) and the surfaces' area data
	const bool hadBounce0 = ( rb.bounce0 != NULL );
	if( rb.bounce0 != NULL )
	{
		Mem_Free( rb.bounce0 );
		rb.bounce0 = NULL;
	}
	if( print && hadBounce0 )
	{
		common->Printf( "rays: released the bounce-0 store\n" );
	}
	rb.cachedSurfs.Clear();
	rb.cachedModLights.Clear();
	rb.cachedModLightAreas.Clear();
	rb.lightListCapacity = 0;
	rb.lightCapacity = 0;
	rb.recordCapacity = 0;
	rb.cosineFaceSize = 0;
	rb.bounce0GpuCapacity = 0;
	rb.faceReadbackBytes = 0;
	rb.chunkTileCapacity = 0;
	rb.binFluxProbes = 0;
	rb.adaptiveChunkBatches = 0;
	rb.surfaceCentreArea.Clear();
	rb.surfaceRefFirst.Clear();
	rb.surfaceRefCount.Clear();
	rb.surfaceRefAreas.Clear();
	rb.numFogs = 0;
	rb.numAreas = 0;
	rb.lightsOnly = false;
	rb.brdfLutImage = 0;
	rb.atlasTableBase = 0;

	rb.images.Clear();
	rb.cubes.Clear();		// part F
	rb.leftOutMaterials.Clear();
	rb.leftOutCounts.Clear();
	rb.built = false;
	rb.numInstances = 0;
	rb.sceneBytes = rb.accelBytes = rb.batchBytes = 0;
	rb.batchRays = rb.batchTexels = 0;
	rb.batchProbes = 0;
	memset( &rb.stats, 0, sizeof( rb.stats ) );
}
