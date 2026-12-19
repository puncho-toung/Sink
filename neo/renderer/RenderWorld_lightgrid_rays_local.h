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

// Internal declarations shared between RenderWorld_lightgrid_rays.cpp and RenderWorld_lightgrid_rays_scene.cpp.
// Never include this header from RenderWorld_lightgrid_rays.h or outside those two translation units.
// INVARIANT: ZERO mutable static variables and ZERO non-inline static functions.

#ifndef __RENDERWORLD_LIGHTGRID_RAYS_LOCAL_H__
#define __RENDERWORLD_LIGHTGRID_RAYS_LOCAL_H__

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

// the instance masks and categories ( shaders/builtin/bake/raybake.inc.hlsl RB_MASK_* )
constexpr uint32 RB_MASK_OPAQUE		= 0x01;
constexpr uint32 RB_MASK_ALPHA		= 0x02;
constexpr uint32 RB_MASK_ADDITIVE	= 0x04;
constexpr uint32 RB_MASK_CASTER		= 0x08;
constexpr uint32 RB_MASK_LEFTOUT	= 0x10;	// part D: a translucent surface left out ( RB-2 ); only the census looks for it
constexpr uint32 RB_MASK_FILTER	= 0x20;	// part E: a translucent surface whose stages only multiply what lies below ( stain decals )
constexpr uint32 RB_MASK_PORTAL	= 0x40;	// part G: closed areaportals ( the trace's portal query alone )
constexpr uint32 RB_MASK_WORLD	= 0x80;	// review stage 2: a world surface ( an area model's ) drawn opaque and one-sided: the trace's back-face query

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
constexpr int RB_BASE_CATEGORIES = RB_VIS_COUNT * 2 * 2 * 2;
constexpr int RB_CATEGORIES = RB_BASE_CATEGORIES * 2;

// Doom's front faces against Vulkan's: measured on the rig. With the instances' default ( clockwise in front ) and no culling,
// 3.0 % of a sealed fixture's hits were front faces ( rayInfo, jd_lamps, 2026-12-02 ): Doom's front faces are counterclockwise here
constexpr bool RB_FRONT_COUNTERCLOCKWISE = true;

constexpr int RB_LIGHT_SHADOWS	= 1;
constexpr int RB_LIGHT_PARALLEL	= 2;
constexpr int RB_LIGHT_AMBIENT	= 4;

constexpr int RB_COUNTERS		= 9;
constexpr int RB_COUNT_PRIMARY	= 0;
constexpr int RB_COUNT_ADDITIVE	= 1;
constexpr int RB_COUNT_HITS		= 2;
constexpr int RB_COUNT_FRONT		= 3;
constexpr int RB_COUNT_SHADOW	= 4;
constexpr int RB_COUNT_ALPHA		= 5;
constexpr int RB_COUNT_FILTER	= 6;		// part E: filter surfaces the rays crossed before their hits
constexpr int RB_COUNT_WORLDBACK	= 7;		// review stage 2: primary rays whose first world surface was a back face ( black )
constexpr int RB_COUNT_NONFINITE	= 8;		// GPU cosine-bin projection: non-finite FP16 face texels scrubbed to 0

constexpr uint32 RB_NO_INDEX		= 0xFFFFFFFFu;

// the surface's flags, above its 16 bits of interaction count ( raybake.inc.hlsl RB_SURF_*: the shades' early outs )
constexpr uint32 RB_SURF_AMBIENT_LIGHT	= 1 << 18;
constexpr uint32 RB_SURF_BLEND_LIGHT		= 1 << 19;
constexpr uint32 RB_SURF_TWO_SIDED		= 1 << 20;
constexpr int RB_SURF_AREA_SHIFT			= 22;		// review stage 2: a world surface's area + 1 in bits 22 to 31
constexpr int RB_SURF_AREA_MAX			= 1022;
constexpr uint32 RB_SURF_POLYGON_OFFSET	= 1 << 21;	// part E: a filter surface drawn with a polygon offset: it may lie a little behind the hit	// part D ( Neon D6 ): an unlit two-sided surface; its far side is no back face to the census

// bite 8: the bake light's kinds beyond the shadow, parallel and ambient bits ( raybake.inc.hlsl RB_LIGHT_* )
constexpr int RB_LIGHT_BLEND		= 8;
constexpr int RB_LIGHT_MATRIX	= 16;	// the record's planes S and T carry a texture matrix: the volume is volumeS, volumeT
constexpr int RB_LIGHT_FOG		= 32;	// part D: a fog light ( ext.x its entry in t_Fogs )

// part D: an interaction the ambient pass does not draw ( its diffuse black; a grid capture's specular is 0 ): bakeInter_t.images.w
constexpr uint32 RB_INTER_DIFFUSE_BLACK	= 2;
constexpr uint32 RB_INTER_DIFFUSE_BC7	= 4;	// the diffuse is BC7_SRGB: hardware-linearized RGB, no YCoCg decode / sRGB conversion
// WP-BC7-SLOTS ( Stage 2 ): the material's RMAO.g is not metalness ( `metallic` keyword or specSlot sheen / sss / clearcoat ):
// metal is the 8-bit scalar in bits 8..15 of the same word ( ( images.w >> 8 ) & 255 ) / 255 ( bits 3 and 8..15 were free )
constexpr uint32 RB_INTER_SCALAR_METALLIC	= 8u;

// part D: bakeConstants_t.extra.w ( raybake.inc.hlsl RB_EXTRA_* )
constexpr uint32 RB_EXTRA_LIGHTS_ONLY	= 1;
constexpr uint32 RB_EXTRA_BOUNCE_ADD		= 2;
constexpr uint32 RB_EXTRA_CENSUS			= 4;
constexpr uint32 RB_EXTRA_FILTERS		= 8;	// part E: the trace looks for filter surfaces ( the scene has some, and the shade reads them )
constexpr uint32 RB_EXTRA_WORLD_BACK		= 16;	// review stage 2: a world back face met before the hit ends the ray black ( false: raySeeWorldBackFaces )
constexpr uint32 RB_EXTRA_WORLD_BACK_ALL	= 32;	// review stage 2: of the probe's own area too ( rayWorldBackAll )

// bite 8: the blend factors of a stage ( raybake.inc.hlsl RB_BLEND_* ) and the colour mask bits
constexpr int RB_BLEND_ZERO					= 0;
constexpr int RB_BLEND_ONE					= 1;
constexpr int RB_BLEND_OTHER_COLOR			= 2;
constexpr int RB_BLEND_ONE_MINUS_OTHER_COLOR	= 3;
constexpr int RB_BLEND_SRC_ALPHA				= 4;
constexpr int RB_BLEND_ONE_MINUS_SRC_ALPHA	= 5;

// part F: a stage's blend word with this bit is a sky stage ( raybake.inc.hlsl RB_STAGE_CUBE ): its image is a cube slot of
// set 0 ( t17 on, RB_CUBE_SLOTS of them ), its colour formed as skybox.ps / wobblesky.ps form it
constexpr uint32 RB_STAGE_CUBE		= 1 << 12;
constexpr uint32 RB_STAGE_EMISSIVE	= 1 << 13;	// WP-E4 ( Wave 2C ): emissive linear scale + specular mask in rs.cube
constexpr int RB_CUBE_SLOTS		= 4;
constexpr int RB_CUBE_FIRST_SLOT	= 17;
constexpr uint32 RB_CUBE_SAMPLER_ANISO	= 0;	// the cube's own sampler: TF_DEFAULT ( the materials' anisotropic sampler; a cube ignores wrap )
constexpr uint32 RB_CUBE_SAMPLER_LINEAR	= 2;	// TF_LINEAR and the rest ( linear clamp )

// the descriptor table's size: images a bake may name ( the table grows to the scene's count, this is its first size )
constexpr uint32 RB_TABLE_FIRST	= 1024;

// a batch holds at most this many rays ( the hit, radiance and additive buffers are 64 bytes a ray total );
// scaled dynamically from live available GPU memory via R_RayBakeMaxRays()
constexpr uint64 RB_BATCH_MAX_RAYS_FALLBACK	= 4 * 1024 * 1024;
constexpr int RB_BATCH_MAX_PROBES			= 128;
constexpr int RB_MAX_CHUNK_BATCHES			= 16;
constexpr int RB_TILE_HALFS_PER_PROBE		= LIGHTGRID_IRRADIANCE_SIZE * LIGHTGRID_IRRADIANCE_SIZE * 3;
constexpr int RB_TILE_UINTS_PER_PROBE		= RB_TILE_HALFS_PER_PROBE / 2;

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

namespace idRayBake
{
	extern rayBakeState_t rb;
}

// Shared GPU helpers defined in RenderWorld_lightgrid_rays.cpp
void				R_RayBakeNoteGpuMemory();
uint64				R_RayBakeBufferBytes( nvrhi::IDevice* device, nvrhi::IBuffer* buffer );
nvrhi::BufferHandle	R_RayBakeBuffer( nvrhi::IDevice* device, const char* name, uint64 bytes, uint32 stride, bool uav, bool buildInput, nvrhi::ResourceStates state );
void				R_RayBakeWrite( nvrhi::ICommandList* cmd, nvrhi::IBuffer* buffer, const void* data, uint64 bytes );

#endif /* !__RENDERWORLD_LIGHTGRID_RAYS_LOCAL_H__ */
