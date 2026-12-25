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

#include "RenderWorld_lightgrid_rays_local.h"

#if defined( __linux__ )
	#include <dirent.h>
#endif

rayBakeState_t idRayBake::rb;
using idRayBake::rb;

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

void R_RayBakeNoteGpuMemory()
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

uint64 R_RayBakeBufferBytes( nvrhi::IDevice* device, nvrhi::IBuffer* buffer )
{
	return ( buffer != NULL ) ? device->getBufferMemoryRequirements( buffer ).size : 0;
}

nvrhi::BufferHandle R_RayBakeBuffer( nvrhi::IDevice* device, const char* name, uint64 bytes, uint32 stride, bool uav, bool buildInput, nvrhi::ResourceStates state )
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

void R_RayBakeWrite( nvrhi::ICommandList* cmd, nvrhi::IBuffer* buffer, const void* data, uint64 bytes )
{
	if( bytes > 0 )
	{
		cmd->writeBuffer( buffer, data, bytes );
	}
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
	rb.tracePipeline = R_CreateComputePipelineTimed( device, pd );
	pd.CS = standinCS;
	rb.standinPipeline = R_CreateComputePipelineTimed( device, pd );
	pd.CS = shadeCS;
	rb.shadePipeline = R_CreateComputePipelineTimed( device, pd );
	pd.CS = bounceCS;
	rb.bouncePipeline = R_CreateComputePipelineTimed( device, pd );
	pd.bindingLayouts = { rb.resolveLayout };
	pd.CS = resolveCS;
	rb.resolvePipeline = R_CreateComputePipelineTimed( device, pd );
	pd.bindingLayouts = { rb.binLayout };
	pd.CS = binCS;
	rb.binPipeline = R_CreateComputePipelineTimed( device, pd );
	pd.bindingLayouts = { rb.tileLayout };
	pd.CS = tileCS;
	rb.tilePipeline = R_CreateComputePipelineTimed( device, pd );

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
