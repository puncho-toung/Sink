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
resolve; shaders/builtin/bake/ ), the faces copied back and turned into the RGB16F faces the light-grid job reads. The
shade is bite 6's stand-in ( a light loop with shadow rays ) until part C writes the real one.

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
extern DeviceManager* deviceManager;
extern idCVar r_bakeRayTracing;
extern idCVar r_forceShadowMapsOnAlphaTestedSurfaces;
extern idCVar r_lodMaterialDistance;

#if defined( __linux__ )
	#include <dirent.h>
#endif

// the instance masks and categories ( shaders/builtin/bake/raybake.inc.hlsl RB_MASK_* )
static const uint32 RB_MASK_OPAQUE		= 0x01;
static const uint32 RB_MASK_ALPHA		= 0x02;
static const uint32 RB_MASK_ADDITIVE	= 0x04;
static const uint32 RB_MASK_CASTER		= 0x08;

enum rbVisibility_t
{
	RB_VIS_NONE,		// not drawn: a shadow caster only
	RB_VIS_OPAQUE,
	RB_VIS_ALPHA,
	RB_VIS_ADDITIVE,
	RB_VIS_COUNT
};

// category = ( visibility * 2 + caster ) * 2 + twoSided
static const int RB_CATEGORIES = RB_VIS_COUNT * 2 * 2;

// Doom's front faces against Vulkan's: measured on the rig. With the instances' default ( clockwise in front ) and no culling,
// 3.0 % of a sealed fixture's hits were front faces ( rayInfo, jd_lamps, 2026-12-02 ): Doom's front faces are counterclockwise here
static const bool RB_FRONT_COUNTERCLOCKWISE = true;

static const int RB_LIGHT_SHADOWS	= 1;
static const int RB_LIGHT_PARALLEL	= 2;
static const int RB_LIGHT_AMBIENT	= 4;

static const int RB_COUNTERS		= 8;
static const int RB_COUNT_PRIMARY	= 0;
static const int RB_COUNT_ADDITIVE	= 1;
static const int RB_COUNT_HITS		= 2;
static const int RB_COUNT_FRONT		= 3;
static const int RB_COUNT_SHADOW	= 4;

// a batch holds at most this many rays ( the hit and radiance buffers are 16 bytes a ray each )
static const uint64 RB_BATCH_MAX_RAYS	= 4 * 1024 * 1024;
static const int RB_BATCH_MAX_PROBES	= 32;

// the constants of shaders/builtin/bake/raybake.inc.hlsl bakeConstants_t
struct rbConstants_t
{
	uint32	batch[4];
	uint32	mode[4];
	float	parms[4];
};

// bakeLight_t
struct rbLight_t
{
	idVec4	originFlags;
	idVec4	boundsMin;
	idVec4	boundsMax;
	idVec4	color;
};

struct rbSurface_t
{
	uint32	firstLight;
	uint32	numLights;
	uint32	category;
	uint32	numTris;
};

struct rbCategory_t
{
	idList<idVec3, TAG_RENDER>		verts;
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
	int		surfacesNoCpuCopy;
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
	nvrhi::rt::AccelStructHandle	blas[RB_CATEGORIES];
	nvrhi::rt::AccelStructHandle	tlas;
	int								numInstances;
	uint64							sceneBytes;			// the GPU's memory requirements of the above
	uint64							accelBytes;			// of which the acceleration structures

	// the programs
	nvrhi::BindingLayoutHandle		traceLayout;
	nvrhi::BindingLayoutHandle		shadeLayout;
	nvrhi::BindingLayoutHandle		resolveLayout;
	nvrhi::ComputePipelineHandle	tracePipeline;
	nvrhi::ComputePipelineHandle	shadePipeline;
	nvrhi::ComputePipelineHandle	resolvePipeline;

	// a batch's buffers, made for the largest batch asked so far
	uint64							batchRays;
	uint64							batchTexels;
	int								batchProbes;
	nvrhi::BufferHandle				constantBuffer;
	nvrhi::BufferHandle				probeBuffer;
	nvrhi::BufferHandle				hitBuffer;
	nvrhi::BufferHandle				radianceBuffer;
	nvrhi::BufferHandle				faceBuffer;
	nvrhi::BufferHandle				faceReadback;
	nvrhi::BufferHandle				counterBuffer;
	nvrhi::BufferHandle				counterReadback;
	nvrhi::BindingSetHandle			traceSet;
	nvrhi::BindingSetHandle			shadeSet;
	nvrhi::BindingSetHandle			resolveSet;
	nvrhi::TimerQueryHandle			timers[3];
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
			common->Printf( "rays: the device has no ray queries ( ray query %s, acceleration structures %s ); start the engine with +set r_bakeRayTracing 1%s\n",
							rayQuery ? "yes" : "no", accel ? "yes" : "no", r_bakeRayTracing.GetBool() ? " ( it is set: the driver lacks them )" : "" );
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
	desc.byteSize = Max( bytes, ( uint64 )64 );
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

/*
==================
R_RayBakeGather

The CPU side of the scene: the categories' triangles in world space, the surfaces with their light lists, the lights.
In the order of the render world's lists, so a bake does not depend on anything but the world.
==================
*/
static void R_RayBakeGather( idRenderWorldLocal* world, rbCategory_t* cats, idList<rbSurface_t, TAG_RENDER>& surfaces,
							 idList<uint32, TAG_RENDER>& lightList, idList<rbLight_t, TAG_RENDER>& lights, rbStats_t& stats )
{
	const int numAreas = world->NumAreas();

	// the lights: everything a light-grid capture lights with ( fog and blend lights are drawn after, part C )
	idList<const idRenderLightLocal*, TAG_RENDER> lightDefs;
	idList<idBounds, TAG_RENDER> lightBounds;
	idList<byte, TAG_RENDER> lightAreas;		// lights x areas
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
		if( light->lightShader->IsFogLight() || light->lightShader->IsBlendLight() )
		{
			stats.lightsFogBlend++;
			continue;
		}

		int flags = 0;
		if( light->LightCastsShadows() )
		{
			flags |= RB_LIGHT_SHADOWS;
			stats.lightsShadowing++;
		}
		if( light->parms.parallel )
		{
			flags |= RB_LIGHT_PARALLEL;
			stats.lightsParallel++;
		}
		if( light->lightShader->IsAmbientLight() )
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

		rbLight_t g;
		g.originFlags = idVec4( light->globalLightOrigin.x, light->globalLightOrigin.y, light->globalLightOrigin.z, 0.0f );
		memcpy( &g.originFlags.w, &flags, sizeof( flags ) );
		g.boundsMin = idVec4( b[0].x, b[0].y, b[0].z, radius );
		g.boundsMax = idVec4( b[1].x, b[1].y, b[1].z, 0.0f );
		g.color = idVec4( light->parms.shaderParms[SHADERPARM_RED] * LIGHTGRID_BAKE_LIGHT_SCALE,
						  light->parms.shaderParms[SHADERPARM_GREEN] * LIGHTGRID_BAKE_LIGHT_SCALE,
						  light->parms.shaderParms[SHADERPARM_BLUE] * LIGHTGRID_BAKE_LIGHT_SCALE, 0.0f );
		lights.Append( g );
		lightDefs.Append( light );
		lightBounds.Append( b );

		const int base = lightAreas.Num();
		lightAreas.SetNum( base + numAreas );
		memset( lightAreas.Ptr() + base, 0, numAreas );
		for( const areaReference_t* ref = light->references; ref != NULL; ref = ref->ownerNext )
		{
			if( ref->area != NULL && ref->area->areaNum >= 0 && ref->area->areaNum < numAreas )
			{
				lightAreas[base + ref->area->areaNum] = 1;
			}
		}
	}
	stats.lights = lights.Num();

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
		stats.staticEntities++;

		const bool mirrored = parms.axis.Determinant() < 0.0f;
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
						if( dst != GLS_DSTBLEND_ONE || ( src != GLS_SRCBLEND_ONE && src != GLS_SRCBLEND_SRC_ALPHA ) )
						{
							additive = false;
						}
					}
					if( additive )
					{
						vis = RB_VIS_ADDITIVE;
					}
					else
					{
						stats.surfacesTranslucent++;		// glass and other blends ( RB-2 )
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

			const int category = ( vis * 2 + ( caster ? 1 : 0 ) ) * 2 + ( twoSided ? 1 : 0 );
			rbCategory_t& cat = cats[category];
			const uint32 surfaceIndex = surfaces.Num();
			const uint32 firstVert = cat.verts.Num();

			idBounds bounds;
			bounds.Clear();
			cat.verts.SetNum( firstVert + tri->numVerts );
			for( int v = 0; v < tri->numVerts; v++ )
			{
				const idVec3 w = parms.origin + tri->verts[v].xyz * parms.axis;
				cat.verts[firstVert + v] = w;
				bounds.AddPoint( w );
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
				n.Normalize();
				idVec4 rec( n.x, n.y, n.z, 0.0f );
				memcpy( &rec.w, &surfaceIndex, sizeof( surfaceIndex ) );
				cat.tris.Append( rec );
			}

			// the lights that reach the surface: bounds that meet and an area in common ( the engine's pairing,
			// R_CullModelBoundsToLight's frustum test left to the shade's per-hit test )
			rbSurface_t rs;
			rs.firstLight = lightList.Num();
			rs.numLights = 0;
			rs.category = category;
			rs.numTris = numTris;
			for( int l = 0; l < lightDefs.Num(); l++ )
			{
				if( !lightBounds[l].IntersectsBounds( bounds ) || lightDefs[l]->lightShader->Spectrum() != shader->Spectrum() )
				{
					continue;
				}
				bool shared = false;
				for( int a = 0; a < entityAreas.Num() && !shared; a++ )
				{
					shared = lightAreas[l * numAreas + entityAreas[a]] != 0;
				}
				if( !shared )
				{
					continue;
				}
				lightList.Append( l );
				rs.numLights++;
			}
			surfaces.Append( rs );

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
	stats.lightListEntries = lightList.Num();
}

/*
==================
R_RayBakeBuildScene
==================
*/
bool R_RayBakeBuildScene( idRenderWorldLocal* world, bool printInfo )
{
	R_RayBakeRelease( false );

	if( !R_RayBakeAvailable( true ) )
	{
		return false;
	}

	nvrhi::IDevice* device = deviceManager->GetDevice();
	memset( &rb.stats, 0, sizeof( rb.stats ) );
	rb.gpuKiBBefore = R_RayBakeProcessGpuKiB();
	rb.gpuKiBPeak = rb.gpuKiBBefore;

	const uint64 gatherStart = Sys_Microseconds();
	rbCategory_t* cats = new rbCategory_t[RB_CATEGORIES];
	idList<rbSurface_t, TAG_RENDER> surfaces;
	idList<uint32, TAG_RENDER> lightList;
	idList<rbLight_t, TAG_RENDER> lights;
	R_RayBakeGather( world, cats, surfaces, lightList, lights, rb.stats );
	const uint64 gatherEnd = Sys_Microseconds();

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
		delete[] cats;
		return false;
	}
	if( numTris >= ( 1u << 24 ) )
	{
		common->Printf( "rays: %u triangles: more than an instance's 24-bit index can name\n", numTris );
		delete[] cats;
		return false;
	}

	rb.vertexBuffer = R_RayBakeBuffer( device, "RayBake/Vertexes", numVerts * sizeof( idVec3 ), 0, false, true, nvrhi::ResourceStates::AccelStructBuildInput );
	rb.indexBuffer = R_RayBakeBuffer( device, "RayBake/Indexes", numIndexes * sizeof( uint32 ), 0, false, true, nvrhi::ResourceStates::AccelStructBuildInput );
	rb.triBuffer = R_RayBakeBuffer( device, "RayBake/Triangles", numTris * sizeof( idVec4 ), sizeof( idVec4 ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.surfaceBuffer = R_RayBakeBuffer( device, "RayBake/Surfaces", surfaces.Num() * sizeof( rbSurface_t ), sizeof( rbSurface_t ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.lightListBuffer = R_RayBakeBuffer( device, "RayBake/LightList", lightList.Num() * sizeof( uint32 ), sizeof( uint32 ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.lightBuffer = R_RayBakeBuffer( device, "RayBake/Lights", lights.Num() * sizeof( rbLight_t ), sizeof( rbLight_t ), false, false, nvrhi::ResourceStates::ShaderResource );

	nvrhi::CommandListParameters clp;
	clp.setScratchChunkSize( 32 * 1024 * 1024 );
	clp.setUploadChunkSize( 4 * 1024 * 1024 );
	rb.cmd = device->createCommandList( clp );

	rb.cmd->open();
	rb.cmdOpen = true;
	// the categories go into one array each first: three writes, not three a category
	{
		idList<idVec3, TAG_RENDER> allVerts;
		idList<uint32, TAG_RENDER> allIndexes;
		idList<idVec4, TAG_RENDER> allTris;
		allVerts.SetNum( ( int )numVerts );
		allIndexes.SetNum( ( int )numIndexes );
		allTris.SetNum( ( int )numTris );
		for( int c = 0; c < RB_CATEGORIES; c++ )
		{
			if( cats[c].verts.Num() )
			{
				memcpy( ( byte* )allVerts.Ptr() + cats[c].vertexOffset, cats[c].verts.Ptr(), cats[c].verts.Num() * sizeof( idVec3 ) );
			}
			if( cats[c].indexes.Num() )
			{
				memcpy( ( byte* )allIndexes.Ptr() + cats[c].indexOffset, cats[c].indexes.Ptr(), cats[c].indexes.Num() * sizeof( uint32 ) );
			}
			if( cats[c].tris.Num() )
			{
				memcpy( allTris.Ptr() + cats[c].firstTri, cats[c].tris.Ptr(), cats[c].tris.Num() * sizeof( idVec4 ) );
			}
		}
		R_RayBakeWrite( rb.cmd, rb.vertexBuffer, allVerts.Ptr(), numVerts * sizeof( idVec3 ) );
		R_RayBakeWrite( rb.cmd, rb.indexBuffer, allIndexes.Ptr(), numIndexes * sizeof( uint32 ) );
		R_RayBakeWrite( rb.cmd, rb.triBuffer, allTris.Ptr(), numTris * sizeof( idVec4 ) );
	}
	R_RayBakeWrite( rb.cmd, rb.surfaceBuffer, surfaces.Ptr(), surfaces.Num() * sizeof( rbSurface_t ) );
	R_RayBakeWrite( rb.cmd, rb.lightListBuffer, lightList.Ptr(), lightList.Num() * sizeof( uint32 ) );
	R_RayBakeWrite( rb.cmd, rb.lightBuffer, lights.Ptr(), lights.Num() * sizeof( rbLight_t ) );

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
		const int vis = c / 4;
		const bool caster = ( ( c / 2 ) & 1 ) != 0;
		const bool twoSided = ( c & 1 ) != 0;

		nvrhi::rt::GeometryTriangles triangles;
		triangles.setVertexBuffer( rb.vertexBuffer ).setVertexOffset( cat.vertexOffset ).setVertexFormat( nvrhi::Format::RGB32_FLOAT )
		.setVertexStride( sizeof( idVec3 ) ).setVertexCount( cat.verts.Num() )
		.setIndexBuffer( rb.indexBuffer ).setIndexOffset( cat.indexOffset ).setIndexFormat( nvrhi::Format::R32_UINT ).setIndexCount( cat.indexes.Num() );
		nvrhi::rt::GeometryDesc geometry;
		geometry.setTriangles( triangles );
		// a non-opaque triangle is reported once a ray: the additive query counts every candidate ( Neon, part B review )
		geometry.setFlags( ( vis == RB_VIS_OPAQUE || vis == RB_VIS_NONE ) ? nvrhi::rt::GeometryFlags::Opaque : nvrhi::rt::GeometryFlags::NoDuplicateAnyHitInvocation );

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
		}
		else if( vis == RB_VIS_ALPHA )
		{
			mask |= RB_MASK_ALPHA;
			flags = nvrhi::rt::InstanceFlags::ForceNonOpaque;
		}
		else if( vis == RB_VIS_ADDITIVE )
		{
			mask |= RB_MASK_ADDITIVE;
			flags = nvrhi::rt::InstanceFlags::ForceNonOpaque;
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
					R_RayBakeBufferBytes( device, rb.lightListBuffer ) + R_RayBakeBufferBytes( device, rb.lightBuffer );
	R_RayBakeNoteGpuMemory();
	rb.built = true;

	const rbStats_t& s = rb.stats;
	common->Printf( "rays: scene: %i entities, %i static ( %i mirrored ), %i dynamic left out, %i view-only left out\n",
					s.entities, s.staticEntities, s.mirroredEntities, s.dynamicEntities, s.viewOnlyEntities );
	common->Printf( "rays: scene: %i surfaces, %i kept ( opaque %i, alpha-tested %i, additive %i, caster only %i; casting %i; two-sided %i, back-sided %i ); left out: deform %i, post-process %i, translucent %i, no CPU copy %i, not drawn %i ( LOD materials %i )\n",
					s.surfaces, s.surfacesKept, s.byVisibility[RB_VIS_OPAQUE], s.byVisibility[RB_VIS_ALPHA], s.byVisibility[RB_VIS_ADDITIVE], s.byVisibility[RB_VIS_NONE],
					s.casterSurfaces, s.twoSidedSurfaces, s.backSidedSurfaces, s.surfacesDeform, s.surfacesPost, s.surfacesTranslucent, s.surfacesNoCpuCopy, s.surfacesNotDrawn, s.surfacesLod );
	common->Printf( "rays: scene: %lld triangles, %lld vertexes, %i instances; %i lights ( shadowing %i, parallel %i, ambient %i; fog and blend lights %i apart ), %i light-list entries ( %.1f a surface )\n",
					( long long )s.triangles, ( long long )s.vertexes, rb.numInstances, s.lights, s.lightsShadowing, s.lightsParallel, s.lightsAmbient, s.lightsFogBlend,
					s.lightListEntries, s.surfacesKept > 0 ? s.lightListEntries / ( float )s.surfacesKept : 0.0f );
	if( printInfo )
	{
		for( int c = 0; c < RB_CATEGORIES; c++ )
		{
			if( rb.blas[c] == NULL )
			{
				continue;
			}
			static const char* visNames[RB_VIS_COUNT] = { "caster-only", "opaque", "alpha", "additive" };
			common->Printf( "rays: BLAS %2i %-11s %-9s %-9s %9i triangles %8.2f MB\n", c, visNames[c / 4], ( ( c / 2 ) & 1 ) ? "casting" : "-", ( c & 1 ) ? "two-sided" : "culled",
							cats[c].tris.Num(), device->getAccelStructMemoryRequirements( rb.blas[c] ).size / ( 1024.0 * 1024.0 ) );
		}
		common->Printf( "rays: acceleration structures %.2f MB ( TLAS %.3f MB, %.1f bytes a triangle ), scene buffers %.2f MB, scene in all %.2f MB\n",
						rb.accelBytes / ( 1024.0 * 1024.0 ), tlasBytes / ( 1024.0 * 1024.0 ), ( rb.accelBytes - tlasBytes ) / ( double )Max( 1u, numTris ),
						( rb.sceneBytes - rb.accelBytes ) / ( 1024.0 * 1024.0 ), rb.sceneBytes / ( 1024.0 * 1024.0 ) );
		common->Printf( "rays: build: gather %.1f ms ( CPU ), upload and build %.1f ms ( submit to idle ); process GPU memory %lld KiB before, %lld KiB after\n",
						( gatherEnd - gatherStart ) * 0.001, ( buildEnd - buildStart ) * 0.001, ( long long )rb.gpuKiBBefore, ( long long )R_RayBakeProcessGpuKiB() );
	}

	delete[] cats;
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
	nvrhi::ShaderHandle traceCS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/bake/lightgrid_trace", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	nvrhi::ShaderHandle shadeCS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/bake/lightgrid_shade_standin", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	nvrhi::ShaderHandle resolveCS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/bake/lightgrid_resolve", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	if( traceCS == NULL || shadeCS == NULL || resolveCS == NULL )
	{
		common->Printf( "rays: the bake's programs did not load ( renderprogs2/spirv*/builtin/bake/ )\n" );
		return false;
	}

	nvrhi::BindingLayoutDesc trace;
	trace.visibility = nvrhi::ShaderType::Compute;
	trace.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
		nvrhi::BindingLayoutItem::RayTracingAccelStruct( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 1 )
	};
	rb.traceLayout = device->createBindingLayout( trace );

	nvrhi::BindingLayoutDesc shade;
	shade.visibility = nvrhi::ShaderType::Compute;
	shade.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
		nvrhi::BindingLayoutItem::RayTracingAccelStruct( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 2 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 3 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 4 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 5 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 6 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 1 )
	};
	rb.shadeLayout = device->createBindingLayout( shade );

	nvrhi::BindingLayoutDesc resolve;
	resolve.visibility = nvrhi::ShaderType::Compute;
	resolve.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 0 )
	};
	rb.resolveLayout = device->createBindingLayout( resolve );

	nvrhi::ComputePipelineDesc pd;
	pd.bindingLayouts = { rb.traceLayout };
	pd.CS = traceCS;
	rb.tracePipeline = device->createComputePipeline( pd );
	pd.bindingLayouts = { rb.shadeLayout };
	pd.CS = shadeCS;
	rb.shadePipeline = device->createComputePipeline( pd );
	pd.bindingLayouts = { rb.resolveLayout };
	pd.CS = resolveCS;
	rb.resolvePipeline = device->createComputePipeline( pd );

	for( int i = 0; i < 3; i++ )
	{
		rb.timers[i] = device->createTimerQuery();
	}
	return rb.tracePipeline != NULL && rb.shadePipeline != NULL && rb.resolvePipeline != NULL;
}

int R_RayBakeBatchProbes( int faceSize, int sub )
{
	const uint64 raysPerProbe = 6ull * faceSize * faceSize * sub * sub;
	return idMath::ClampInt( 1, RB_BATCH_MAX_PROBES, ( int )( RB_BATCH_MAX_RAYS / raysPerProbe ) );
}

static void R_RayBakeBatchBuffers( nvrhi::IDevice* device, uint64 rays, uint64 texels, int probes )
{
	if( rays <= rb.batchRays && texels <= rb.batchTexels && probes <= rb.batchProbes && rb.hitBuffer != NULL )
	{
		return;
	}
	rb.traceSet = nullptr;
	rb.shadeSet = nullptr;
	rb.resolveSet = nullptr;
	rb.batchRays = Max( rays, rb.batchRays );
	rb.batchTexels = Max( texels, rb.batchTexels );
	rb.batchProbes = Max( probes, rb.batchProbes );

	nvrhi::BufferDesc cbDesc;
	cbDesc.byteSize = sizeof( rbConstants_t );
	cbDesc.debugName = "RayBake/Constants";
	cbDesc.isConstantBuffer = true;
	cbDesc.isVolatile = true;
	cbDesc.maxVersions = 16;
	rb.constantBuffer = device->createBuffer( cbDesc );

	rb.probeBuffer = R_RayBakeBuffer( device, "RayBake/Probes", rb.batchProbes * sizeof( idVec4 ), sizeof( idVec4 ), false, false, nvrhi::ResourceStates::ShaderResource );
	rb.hitBuffer = R_RayBakeBuffer( device, "RayBake/Hits", rb.batchRays * 16, 16, true, false, nvrhi::ResourceStates::UnorderedAccess );
	rb.radianceBuffer = R_RayBakeBuffer( device, "RayBake/Radiance", rb.batchRays * 16, 16, true, false, nvrhi::ResourceStates::UnorderedAccess );
	rb.faceBuffer = R_RayBakeBuffer( device, "RayBake/Faces", rb.batchTexels * 8, 8, true, false, nvrhi::ResourceStates::UnorderedAccess );
	rb.counterBuffer = R_RayBakeBuffer( device, "RayBake/Counters", RB_COUNTERS * sizeof( uint32 ), sizeof( uint32 ), true, false, nvrhi::ResourceStates::UnorderedAccess );

	nvrhi::BufferDesc rbDesc;
	rbDesc.byteSize = rb.batchTexels * 8;
	rbDesc.debugName = "RayBake/FaceReadback";
	rbDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
	rbDesc.initialState = nvrhi::ResourceStates::CopyDest;
	rbDesc.keepInitialState = true;
	rb.faceReadback = device->createBuffer( rbDesc );
	rbDesc.byteSize = RB_COUNTERS * sizeof( uint32 );
	rbDesc.debugName = "RayBake/CounterReadback";
	rb.counterReadback = device->createBuffer( rbDesc );

	nvrhi::BindingSetDesc trace;
	trace.bindings =
	{
		nvrhi::BindingSetItem::ConstantBuffer( 0, rb.constantBuffer ),
		nvrhi::BindingSetItem::RayTracingAccelStruct( 0, rb.tlas ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, rb.probeBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_UAV( 0, rb.hitBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_UAV( 1, rb.counterBuffer )
	};
	rb.traceSet = device->createBindingSet( trace, rb.traceLayout );

	nvrhi::BindingSetDesc shade;
	shade.bindings =
	{
		nvrhi::BindingSetItem::ConstantBuffer( 0, rb.constantBuffer ),
		nvrhi::BindingSetItem::RayTracingAccelStruct( 0, rb.tlas ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, rb.probeBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 2, rb.hitBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 3, rb.triBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 4, rb.surfaceBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 5, rb.lightListBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 6, rb.lightBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_UAV( 0, rb.radianceBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_UAV( 1, rb.counterBuffer )
	};
	rb.shadeSet = device->createBindingSet( shade, rb.shadeLayout );

	nvrhi::BindingSetDesc resolve;
	resolve.bindings =
	{
		nvrhi::BindingSetItem::ConstantBuffer( 0, rb.constantBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 0, rb.radianceBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_UAV( 0, rb.faceBuffer )
	};
	rb.resolveSet = device->createBindingSet( resolve, rb.resolveLayout );

	rb.noteMemory = true;
	rb.batchBytes = R_RayBakeBufferBytes( device, rb.probeBuffer ) + R_RayBakeBufferBytes( device, rb.hitBuffer ) +
					R_RayBakeBufferBytes( device, rb.radianceBuffer ) + R_RayBakeBufferBytes( device, rb.faceBuffer ) +
					R_RayBakeBufferBytes( device, rb.counterBuffer ) + R_RayBakeBufferBytes( device, rb.faceReadback ) +
					R_RayBakeBufferBytes( device, rb.counterReadback );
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
	const int batch = R_RayBakeBatchProbes( F, S );
	R_RayBakeBatchBuffers( device, raysPerProbe * batch, texelsPerProbe * batch, batch );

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

		idVec4 probeData[RB_BATCH_MAX_PROBES];
		for( int p = 0; p < n; p++ )
		{
			probeData[p] = idVec4( origins[first + p].x, origins[first + p].y, origins[first + p].z, 1.0f );
		}

		rb.cmd->open();
		rb.cmdOpen = true;
		rb.cmd->writeBuffer( rb.constantBuffer, &c, sizeof( c ) );
		rb.cmd->writeBuffer( rb.probeBuffer, probeData, n * sizeof( idVec4 ) );
		rb.cmd->clearBufferUInt( rb.counterBuffer, 0 );

		nvrhi::ComputeState state;

		rb.cmd->beginTimerQuery( rb.timers[0] );
		state.pipeline = rb.tracePipeline;
		state.bindings = { rb.traceSet };
		rb.cmd->setComputeState( state );
		rb.cmd->dispatch( ( uint32 )( raysPerProbe / 64 ), n, 1 );
		rb.cmd->endTimerQuery( rb.timers[0] );

		rb.cmd->beginTimerQuery( rb.timers[1] );
		state.pipeline = rb.shadePipeline;
		state.bindings = { rb.shadeSet };
		rb.cmd->setComputeState( state );
		rb.cmd->dispatch( ( uint32 )( raysPerProbe / 64 ), n, 1 );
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

void R_RayBakePrintTimes( const char* label, const rayBakeTimes_t& t, int faceSize, int sub )
{
	const double gpuMs = t.traceMs + t.shadeMs + t.resolveMs;
	const double rays = ( double )t.primaryRays + ( double )t.shadowRays;
	common->Printf( "rays: %s: %i probes in %i batches, rayFace%i raySub%i: primary %llu ( hits %.1f %%, front faces %.1f %% of hits ), additive candidates %llu, shadow rays %llu ( %.2f a primary ray )\n",
					label, t.probes, t.batches, faceSize, sub, ( unsigned long long )t.primaryRays, t.primaryRays ? 100.0 * t.hits / t.primaryRays : 0.0,
					t.hits ? 100.0 * t.frontHits / t.hits : 0.0, ( unsigned long long )t.additiveCandidates, ( unsigned long long )t.shadowRays,
					t.primaryRays ? ( double )t.shadowRays / t.primaryRays : 0.0 );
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
	// nothing made, nothing to do: a capture bake's R_BakeEnd waits for nothing here
	bool any = rb.cmd != NULL || rb.tlas != NULL || rb.traceLayout != NULL || rb.shadeLayout != NULL || rb.resolveLayout != NULL || rb.constantBuffer != NULL ||
			   rb.vertexBuffer != NULL || rb.indexBuffer != NULL || rb.triBuffer != NULL || rb.surfaceBuffer != NULL || rb.lightListBuffer != NULL || rb.lightBuffer != NULL;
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
	R_RayBakeDrop( rb.traceSet, objects, stillHeld );
	R_RayBakeDrop( rb.shadeSet, objects, stillHeld );
	R_RayBakeDrop( rb.resolveSet, objects, stillHeld );
	R_RayBakeDrop( rb.tracePipeline, objects, stillHeld );
	R_RayBakeDrop( rb.shadePipeline, objects, stillHeld );
	R_RayBakeDrop( rb.resolvePipeline, objects, stillHeld );
	R_RayBakeDrop( rb.traceLayout, objects, stillHeld );
	R_RayBakeDrop( rb.shadeLayout, objects, stillHeld );
	R_RayBakeDrop( rb.resolveLayout, objects, stillHeld );
	for( int i = 0; i < 3; i++ )
	{
		R_RayBakeDrop( rb.timers[i], objects, stillHeld );
	}
	R_RayBakeDrop( rb.tlas, objects, stillHeld );
	for( int c = 0; c < RB_CATEGORIES; c++ )
	{
		R_RayBakeDrop( rb.blas[c], objects, stillHeld );
	}
	R_RayBakeDrop( rb.constantBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.probeBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.hitBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.radianceBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.faceBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.faceReadback, objects, stillHeld );
	R_RayBakeDrop( rb.counterBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.counterReadback, objects, stillHeld );
	R_RayBakeDrop( rb.vertexBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.indexBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.triBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.surfaceBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.lightListBuffer, objects, stillHeld );
	R_RayBakeDrop( rb.lightBuffer, objects, stillHeld );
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

	rb.built = false;
	rb.numInstances = 0;
	rb.sceneBytes = rb.accelBytes = rb.batchBytes = 0;
	rb.batchRays = rb.batchTexels = 0;
	rb.batchProbes = 0;
	memset( &rb.stats, 0, sizeof( rb.stats ) );
}
