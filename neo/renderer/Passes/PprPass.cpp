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
#include <precompiled.h>
#pragma hdrstop

#include "renderer/RenderCommon.h"
#include "renderer/RenderBackend.h"
#include "PprPass.h"
#include "SsrPass.h"

static idCVar r_pprExtentMargin( "r_pprExtentMargin", "2.0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "margin around extracted PPR cluster rectangle extents in world units", 0.0f, 32.0f );
static idCVar r_pprPerturbScale( "r_pprPerturbScale", "1.0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "ray-lever micro-normal perturbation scale for translucent planar PPR", 0.0f, 4.0f );

PprPass::PprPass( nvrhi::IDevice* device )
	: m_Device( device )
	, m_Valid( false )
	, m_CopySrcInput( NULL )
	, m_CopyHiZInput( NULL )
	, m_ProjectHiZInput( NULL )
	, m_TransProjectHiZInput( NULL )
	, m_ReflectNextSlot( 0 )
	, m_DebugInterInput( NULL )
	, m_TransAtlasElems( 0 )
	, m_PrevColorFrame( -1 )
	, m_PrevColorUnfogged( false )
	, m_FreshPrevColor( false )
	, m_FreshIntermediate( false )
	, m_OpaqueIdleFrames( 0 )
	, m_DebugIdleFrames( 0 )
{
	m_RenderSize[0] = m_RenderSize[1] = 0;
	m_TransRenderSize[0] = m_TransRenderSize[1] = 0;
	memset( m_PrevColorViewport, 0, sizeof( m_PrevColorViewport ) );
	memset( m_ReflectInputs, 0, sizeof( m_ReflectInputs ) );
	memset( m_DebugInputs, 0, sizeof( m_DebugInputs ) );

	if( !m_Device )
	{
		return;
	}

	m_CopyShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/ppr/ppr_copy", SHADER_STAGE_COMPUTE, "_pprcopy", idList<shaderMacro_t>(), true, LAYOUT_DRAW_VERT ) );
	static const char* projSuffixes[2] = { "_pprproj", "_pprproj_trans" };
	static const char* projValues[2] = { "0", "1" };
	for( int pass = 0; pass < 2; pass++ )
	{
		const idList<shaderMacro_t> macros = { { "TRANSLUCENT", projValues[pass] } };
		m_ProjectShaders[pass] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/ppr/ppr_project", SHADER_STAGE_COMPUTE, projSuffixes[pass], macros, true, LAYOUT_DRAW_VERT ) );
	}
	static const char* reflectSuffixes[2] = { "_pprrefl", "_pprdbg" };
	static const char* reflectValues[2] = { "0", "1" };
	for( int pass = 0; pass < 2; pass++ )
	{
		const idList<shaderMacro_t> macros = { { "PASS", reflectValues[pass] } };
		m_ReflectShaders[pass] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/ppr/ppr_reflect", SHADER_STAGE_COMPUTE, reflectSuffixes[pass], macros, true, LAYOUT_DRAW_VERT ) );
	}
	if( !m_CopyShader || !m_ProjectShaders[0] || !m_ProjectShaders[1] || !m_ReflectShaders[0] || !m_ReflectShaders[1] )
	{
		common->Warning( "PprPass: shaders missing; planar PPR disabled" );
		return;
	}

	{
		nvrhi::BindingLayoutDesc copyDesc;
		copyDesc.visibility = nvrhi::ShaderType::Compute;
		copyDesc.bindings =
		{
			nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( pprCopyConstants_t ) ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 1 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 0 )
		};
		m_CopyLayout = m_Device->createBindingLayout( copyDesc );
		if( m_CopyLayout )
		{
			nvrhi::ComputePipelineDesc pso;
			pso.bindingLayouts = { m_CopyLayout };
			pso.CS = m_CopyShader;
			m_CopyPipeline = R_CreateComputePipelineTimed( m_Device, pso );
		}
	}

	{
		nvrhi::BindingLayoutDesc projDesc;
		projDesc.visibility = nvrhi::ShaderType::Compute;
		projDesc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 ),
			nvrhi::BindingLayoutItem::RawBuffer_UAV( 0 )
		};
		m_ProjectLayout = m_Device->createBindingLayout( projDesc );
		if( m_ProjectLayout )
		{
			for( int pass = 0; pass < 2; pass++ )
			{
				nvrhi::ComputePipelineDesc pso;
				pso.bindingLayouts = { m_ProjectLayout };
				pso.CS = m_ProjectShaders[pass];
				m_ProjectPipelines[pass] = R_CreateComputePipelineTimed( m_Device, pso );
			}
		}
	}

	{
		nvrhi::BindingLayoutDesc reflDesc;
		reflDesc.visibility = nvrhi::ShaderType::Compute;
		reflDesc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 1 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),		// hiZ
			nvrhi::BindingLayoutItem::Texture_SRV( 1 ),		// _currentNormals
			nvrhi::BindingLayoutItem::RawBuffer_SRV( 2 ),		// _pprIntermediate
			nvrhi::BindingLayoutItem::Texture_SRV( 3 ),		// _pprPrevColor ( or _ssrResolved in PASS 1 )
			nvrhi::BindingLayoutItem::Texture_SRV( 4 ),		// _ssrColor
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 5 ),	// t_Planes
			nvrhi::BindingLayoutItem::Texture_SRV( 6 ),		// _ssrDepth nearest pyramid ( or hiZ dummy in debug )
			nvrhi::BindingLayoutItem::Texture_SRV( 7 ),		// _ssrDepth prev nearest pyramid
			nvrhi::BindingLayoutItem::Texture_SRV( 15 ),	// m_Integrated / dummy
			nvrhi::BindingLayoutItem::Texture_SRV( 16 ),	// m_Resolved / dummy
			nvrhi::BindingLayoutItem::Sampler( 0 ),
			nvrhi::BindingLayoutItem::Sampler( 1 ),
			nvrhi::BindingLayoutItem::Sampler( 5 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 0 )		// _ssrResolved or _pprDebug
		};
		m_ReflectLayout = m_Device->createBindingLayout( reflDesc );
		if( m_ReflectLayout )
		{
			for( int pass = 0; pass < 2; pass++ )
			{
				nvrhi::ComputePipelineDesc pso;
				pso.bindingLayouts = { m_ReflectLayout };
				pso.CS = m_ReflectShaders[pass];
				m_ReflectPipelines[pass] = R_CreateComputePipelineTimed( m_Device, pso );
			}
		}
	}

	nvrhi::BufferDesc cbDesc;
	cbDesc.byteSize = sizeof( pprConstants_t );
	cbDesc.debugName = "PprConstants";
	cbDesc.isConstantBuffer = true;
	cbDesc.isVolatile = true;
	cbDesc.maxVersions = 16;
	m_Constants = m_Device->createBuffer( cbDesc );

	nvrhi::BufferDesc fogDesc;
	fogDesc.byteSize = sizeof( froxelFogParms_t );
	fogDesc.debugName = "PprFogParms";
	fogDesc.isConstantBuffer = true;
	fogDesc.isVolatile = true;
	fogDesc.maxVersions = 16;
	m_FogParms = m_Device->createBuffer( fogDesc );

	nvrhi::BufferDesc planeDesc;
	planeDesc.byteSize = sizeof( pprPlane_t ) * PPR_MAX_PLANES;
	planeDesc.structStride = sizeof( pprPlane_t );
	planeDesc.debugName = "PprPlanes";
	planeDesc.isVolatile = false;
	planeDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	planeDesc.keepInitialState = true;
	m_PlanesBuffer = m_Device->createBuffer( planeDesc );

	nvrhi::BufferDesc dummyInterDesc;
	dummyInterDesc.byteSize = 16;
	dummyInterDesc.debugName = "_pprDummyInter";
	dummyInterDesc.canHaveRawViews = true;
	dummyInterDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	dummyInterDesc.keepInitialState = true;
	m_DummyIntermediate = m_Device->createBuffer( dummyInterDesc );

	nvrhi::SamplerDesc linDesc;
	linDesc.setAllFilters( true );
	linDesc.setAllAddressModes( nvrhi::SamplerAddressMode::Clamp );
	m_LinearClamp = m_Device->createSampler( linDesc );

	nvrhi::SamplerDesc ptDesc;
	ptDesc.setAllFilters( false );
	ptDesc.setAllAddressModes( nvrhi::SamplerAddressMode::Clamp );
	m_PointClamp = m_Device->createSampler( ptDesc );

	if( !m_CopyPipeline || !m_ProjectPipelines[0] || !m_ProjectPipelines[1] || !m_ReflectPipelines[0] || !m_ReflectPipelines[1]
			|| !m_Constants || !m_FogParms || !m_PlanesBuffer || !m_DummyIntermediate || !m_LinearClamp || !m_PointClamp )
	{
		common->Warning( "PprPass: pipeline/buffer initialization failed; planar PPR disabled" );
		return;
	}

	m_Valid = true;
}

PprPass::~PprPass()
{
	ReleaseImages();
}

bool PprPass::PrevColorValidFor( int frameIndex, int renderWidth, int renderHeight ) const
{
	return m_PrevColorFrame >= 0 && m_PrevColorFrame == frameIndex - 1
		   && m_RenderSize[0] == renderWidth && m_RenderSize[1] == renderHeight && m_PrevColor;
}

static const int PPR_IDLE_RELEASE_FRAMES = 1800;
compile_time_assert( PPR_IDLE_RELEASE_FRAMES > NUM_FRAME_DATA );

void PprPass::ReleaseOpaqueHistoryImages()
{
	const bool hadPrevColor = ( m_PrevColor != nullptr );
	m_Intermediate = nullptr;
	m_PrevColor = nullptr;
	m_CopySet = nullptr;
	m_CopySrcInput = NULL;
	m_CopyHiZInput = NULL;
	m_ProjectSet = nullptr;
	m_ProjectHiZInput = NULL;
	ClearFogCache();
	ClearSsrCache();
	if( hadPrevColor && backEnd.ssrPass != NULL )
	{
		backEnd.ssrPass->ClearCaptureFusedCache();
	}
	m_PrevColorFrame = -1;
	m_PrevColorUnfogged = false;
	memset( m_PrevColorViewport, 0, sizeof( m_PrevColorViewport ) );
	m_FreshPrevColor = false;
	m_FreshIntermediate = false;
	m_OpaqueIdleFrames = 0;
	if( !m_Debug )
	{
		m_RenderSize[0] = m_RenderSize[1] = 0;
	}
}

void PprPass::ReleaseDebugImage()
{
	nvrhi::ITexture* oldDebug = m_Debug.Get();
	m_Debug = nullptr;
	m_DebugSet = nullptr;
	memset( m_DebugInputs, 0, sizeof( m_DebugInputs ) );
	m_DebugInterInput = NULL;
	m_DebugIdleFrames = 0;
	if( oldDebug != nullptr )
	{
		backEnd.bindingCache.EraseReferencing( oldDebug );
		backEnd.ResetGraphicsStateCache();
	}
	if( !m_Intermediate && !m_PrevColor )
	{
		m_RenderSize[0] = m_RenderSize[1] = 0;
	}
}

void PprPass::ReleaseOpaqueImages()
{
	ReleaseOpaqueHistoryImages();
	ReleaseDebugImage();
	m_RenderSize[0] = m_RenderSize[1] = 0;
}

void PprPass::UpdateOpaqueHysteresis( bool opaqueWanted )
{
	if( opaqueWanted || ( !m_Intermediate && !m_PrevColor ) )
	{
		m_OpaqueIdleFrames = 0;
	}
	else if( ++m_OpaqueIdleFrames >= PPR_IDLE_RELEASE_FRAMES )
	{
		ReleaseOpaqueHistoryImages();
	}

	if( r_pprDebug.GetInteger() > 0 || !m_Debug )
	{
		m_DebugIdleFrames = 0;
	}
	else if( ++m_DebugIdleFrames >= PPR_IDLE_RELEASE_FRAMES )
	{
		ReleaseDebugImage();
	}
}

void PprPass::ReleaseTranslucentImages()
{
	nvrhi::IBuffer* oldTransAtlas = m_TransAtlas.Get();
	nvrhi::IBuffer* oldTransData = m_TransDataBuffer.Get();
	const bool hadTransBindings = ( oldTransAtlas != nullptr || oldTransData != nullptr );
	m_TransProjectSet = nullptr;
	m_TransProjectHiZInput = NULL;
	m_TransAtlas = nullptr;
	m_TransDataBuffer = nullptr;
	m_TransAtlasElems = 0;
	m_TransRenderSize[0] = m_TransRenderSize[1] = 0;
	m_DebugSet = nullptr;
	memset( m_DebugInputs, 0, sizeof( m_DebugInputs ) );
	m_DebugInterInput = NULL;
	if( hadTransBindings )
	{
		backEnd.pprTranslucentReady = false;
		if( oldTransAtlas != nullptr )
		{
			backEnd.bindingCache.EraseReferencing( oldTransAtlas );
		}
		if( oldTransData != nullptr )
		{
			backEnd.bindingCache.EraseReferencing( oldTransData );
		}
		backEnd.ResetGraphicsStateCache();
	}
}

void PprPass::ReleaseImages()
{
	ReleaseOpaqueImages();
	ReleaseTranslucentImages();
}

void PprPass::ResetForLevelLoad()
{
	// WP-SFX5 (P0-8): purge external binding sets, raw input pointers, and previous-frame color history while keeping all PSOs
	InvalidatePrevColor();
	m_CopySet = nullptr;
	m_CopySrcInput = NULL;
	m_CopyHiZInput = NULL;
	m_ProjectSet = nullptr;
	m_ProjectHiZInput = NULL;
	m_TransProjectSet = nullptr;
	m_TransProjectHiZInput = NULL;
	for( int i = 0; i < REFLECT_SLOTS; i++ )
	{
		m_ReflectSets[i] = nullptr;
		memset( m_ReflectInputs[i], 0, sizeof( m_ReflectInputs[i] ) );
	}
	m_ReflectNextSlot = 0;
	m_DebugSet = nullptr;
	memset( m_DebugInputs, 0, sizeof( m_DebugInputs ) );
	m_DebugInterInput = NULL;
}

void PprPass::ClearFogCache()
{
	for( int i = 0; i < REFLECT_SLOTS; i++ )
	{
		m_ReflectSets[i] = nullptr;
	}
	memset( m_ReflectInputs, 0, sizeof( m_ReflectInputs ) );
	m_ReflectNextSlot = 0;
}

void PprPass::ClearSsrCache()
{
	ClearFogCache();
	m_DebugSet = nullptr;
	memset( m_DebugInputs, 0, sizeof( m_DebugInputs ) );
	m_DebugInterInput = NULL;
}

bool PprPass::MakePrevColorImage( int renderWidth, int renderHeight )
{
	if( renderWidth < 2 || renderHeight < 2 )
	{
		return false;
	}
	if( m_RenderSize[0] > 0 && ( m_RenderSize[0] != renderWidth || m_RenderSize[1] != renderHeight ) )
	{
		ReleaseOpaqueImages();
	}
	if( m_PrevColor )
	{
		return true;
	}

	nvrhi::TextureDesc colDesc;
	colDesc.dimension = nvrhi::TextureDimension::Texture2D;
	colDesc.width = renderWidth;
	colDesc.height = renderHeight;
	colDesc.mipLevels = 1;
	colDesc.format = nvrhi::Format::RGBA16_FLOAT;
	colDesc.isUAV = true;
	colDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	colDesc.keepInitialState = true;
	colDesc.debugName = "_pprPrevColor";
	m_PrevColor = m_Device->createTexture( colDesc );
	if( !m_PrevColor )
	{
		common->Warning( "PprPass: failed to create _pprPrevColor ( %i x %i )", renderWidth, renderHeight );
		return false;
	}

	m_CopySet = nullptr;
	m_CopySrcInput = NULL;
	m_CopyHiZInput = NULL;
	ClearFogCache();
	if( backEnd.ssrPass != NULL )
	{
		backEnd.ssrPass->ClearCaptureFusedCache();
	}
	m_RenderSize[0] = renderWidth;
	m_RenderSize[1] = renderHeight;
	m_FreshPrevColor = true;
	m_OpaqueIdleFrames = 0;
	return true;
}

bool PprPass::MakeIntermediateBuffer( int renderWidth, int renderHeight )
{
	if( renderWidth < 2 || renderHeight < 2 )
	{
		return false;
	}
	if( m_RenderSize[0] > 0 && ( m_RenderSize[0] != renderWidth || m_RenderSize[1] != renderHeight ) )
	{
		ReleaseOpaqueImages();
	}
	if( m_Intermediate )
	{
		return true;
	}

	nvrhi::BufferDesc interDesc;
	interDesc.byteSize = uint64( renderWidth ) * uint64( renderHeight ) * sizeof( uint32_t );
	interDesc.debugName = "_pprIntermediate";
	interDesc.canHaveUAVs = true;
	interDesc.canHaveRawViews = true;
	interDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
	interDesc.keepInitialState = true;
	m_Intermediate = m_Device->createBuffer( interDesc );
	if( !m_Intermediate )
	{
		common->Warning( "PprPass: failed to create _pprIntermediate ( %i x %i )", renderWidth, renderHeight );
		return false;
	}

	m_ProjectSet = nullptr;
	m_ProjectHiZInput = NULL;
	ClearSsrCache();
	m_RenderSize[0] = renderWidth;
	m_RenderSize[1] = renderHeight;
	m_FreshIntermediate = true;
	m_OpaqueIdleFrames = 0;
	return true;
}

bool PprPass::MakeTranslucentImages( int renderWidth, int renderHeight, uint32_t needElems, int viewWidth, int viewHeight )
{
	const int halfW = Max( 1, ( viewWidth + 1 ) / 2 );
	const int halfH = Max( 1, ( viewHeight + 1 ) / 2 );
	const uint32_t maxElems = uint32_t( halfW ) * uint32_t( halfH ) * PPR_MAX_PLANES;
	const uint32_t clampedNeed = Max( 1u, Min( needElems, maxElems ) );

	if( m_TransRenderSize[0] == renderWidth && m_TransRenderSize[1] == renderHeight
			&& m_TransAtlas && m_TransDataBuffer && m_TransAtlasElems >= clampedNeed )
	{
		return true;
	}

	ReleaseTranslucentImages();
	if( renderWidth < 2 || renderHeight < 2 )
	{
		return false;
	}

	const uint32_t capElems = Min( Max( clampedNeed, uint32_t( halfW ) * uint32_t( halfH ) * 2u ), maxElems );

	nvrhi::BufferDesc atlasDesc;
	atlasDesc.byteSize = uint64( capElems ) * sizeof( uint32_t );
	atlasDesc.debugName = "_pprTransAtlas";
	atlasDesc.canHaveUAVs = true;
	atlasDesc.canHaveRawViews = true;
	atlasDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
	atlasDesc.keepInitialState = true;
	m_TransAtlas = m_Device->createBuffer( atlasDesc );

	nvrhi::BufferDesc dataDesc;
	dataDesc.byteSize = sizeof( pprTransDataGPU_t );
	dataDesc.structStride = sizeof( pprTransDataGPU_t );
	dataDesc.debugName = "_pprTransData";
	dataDesc.isVolatile = false;
	dataDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	dataDesc.keepInitialState = true;
	m_TransDataBuffer = m_Device->createBuffer( dataDesc );

	if( !m_TransAtlas || !m_TransDataBuffer )
	{
		common->Warning( "PprPass: failed to create translucent atlas ( %i x %i, %u elems )", renderWidth, renderHeight, capElems );
		ReleaseTranslucentImages();
		return false;
	}

	m_TransRenderSize[0] = renderWidth;
	m_TransRenderSize[1] = renderHeight;
	m_TransAtlasElems = capElems;
	return true;
}

bool PprPass::CopyPrevColor( nvrhi::ICommandList* commandList, nvrhi::ITexture* frame, const idScreenRect& viewport, int frameIndex, nvrhi::ITexture* hiZ, bool unfogged )
{
	nvrhi::ITexture* hiZTex = ( hiZ != NULL ) ? hiZ : ( nvrhi::ITexture* )globalImages->blackImage->GetTextureID();
	if( !m_Valid || frame == NULL || hiZTex == NULL )
	{
		return false;
	}
	const nvrhi::TextureDesc& fDesc = frame->getDesc();
	if( !MakePrevColorImage( fDesc.width, fDesc.height ) )
	{
		return false;
	}
	m_OpaqueIdleFrames = 0;
	if( m_FreshPrevColor )
	{
		commandList->clearTextureFloat( m_PrevColor, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		m_FreshPrevColor = false;
	}
	const int vw = viewport.x2 - viewport.x1 + 1;
	const int vh = viewport.y2 - viewport.y1 + 1;
	if( vw < 2 || vh < 2 || viewport.x1 < 0 || viewport.y1 < 0 || viewport.x1 + vw > m_RenderSize[0] || viewport.y1 + vh > m_RenderSize[1] )
	{
		return false;
	}

	if( !m_CopySet || m_CopySrcInput != frame || m_CopyHiZInput != hiZTex )
	{
		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings =
		{
			nvrhi::BindingSetItem::PushConstants( 0, sizeof( pprCopyConstants_t ) ),
			nvrhi::BindingSetItem::Texture_SRV( 0, frame ),
			nvrhi::BindingSetItem::Texture_SRV( 1, hiZTex, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_UAV( 0, m_PrevColor )
		};
		m_CopySet = m_Device->createBindingSet( setDesc, m_CopyLayout );
		m_CopySrcInput = frame;
		m_CopyHiZInput = hiZTex;
	}
	if( !m_CopySet )
	{
		return false;
	}

	pprCopyConstants_t c;
	memset( &c, 0, sizeof( c ) );
	c.viewOriginSize[0] = viewport.x1;
	c.viewOriginSize[1] = viewport.y1;
	c.viewOriginSize[2] = vw;
	c.viewOriginSize[3] = vh;
	c.parms[0] = SSR_COLOR_CEILING;

	commandList->beginMarker( "PPR_CopyPrev" );
	nvrhi::ComputeState state;
	state.pipeline = m_CopyPipeline;
	state.bindings = { m_CopySet };
	commandList->setComputeState( state );
	commandList->setPushConstants( &c, sizeof( c ) );
	commandList->dispatch( ( vw + 7 ) / 8, ( vh + 7 ) / 8, 1 );
	commandList->endMarker();

	m_PrevColorFrame = frameIndex;
	m_PrevColorUnfogged = unfogged;
	m_PrevColorViewport[0] = viewport.x1;
	m_PrevColorViewport[1] = viewport.y1;
	m_PrevColorViewport[2] = vw;
	m_PrevColorViewport[3] = vh;
	return true;
}

nvrhi::ITexture* PprPass::PreparePrevColorForFusedCapture( nvrhi::ICommandList* commandList, int renderWidth, int renderHeight )
{
	if( !m_Valid || !MakePrevColorImage( renderWidth, renderHeight ) )
	{
		return NULL;
	}
	m_OpaqueIdleFrames = 0;
	if( m_FreshPrevColor )
	{
		commandList->clearTextureFloat( m_PrevColor, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		m_FreshPrevColor = false;
	}
	return m_PrevColor.Get();
}

void PprPass::MarkPrevColorCaptured( int frameIndex, const idScreenRect& viewport, bool unfogged )
{
	m_PrevColorFrame = frameIndex;
	m_PrevColorUnfogged = unfogged;
	m_PrevColorViewport[0] = viewport.x1;
	m_PrevColorViewport[1] = viewport.y1;
	m_PrevColorViewport[2] = viewport.x2 - viewport.x1 + 1;
	m_PrevColorViewport[3] = viewport.y2 - viewport.y1 + 1;
}

bool PprPass::ExecuteOpaque( nvrhi::ICommandList* commandList, pprConstants_t& constants, const pprView_t* pprView,
							 nvrhi::ITexture* hiZ, nvrhi::ITexture* normals, nvrhi::ITexture* ssrResolved, nvrhi::ITexture* ssrColor, nvrhi::ITexture* ssrDepth, nvrhi::ITexture* ssrPrevDepth,
							 nvrhi::ITexture* fogVolume, nvrhi::ITexture* fogResolved, const froxelFogParms_t* fogParms )
{
	if( !m_Valid || pprView == NULL || pprView->numOpaquePlanes <= 0 || hiZ == NULL || normals == NULL || ssrResolved == NULL
			|| ssrColor == NULL || fogVolume == NULL || fogResolved == NULL )
	{
		return false;
	}
	const int vw = ( int )constants.viewSize[0];
	const int vh = ( int )constants.viewSize[1];
	if( vw < 2 || vh < 2 )
	{
		return false;
	}
	const nvrhi::TextureDesc& hiZDesc = hiZ->getDesc();
	const bool prevValid = ( constants.viewOrigin[3] != 0 && m_PrevColor != nullptr
							 && m_RenderSize[0] == ( int )hiZDesc.width && m_RenderSize[1] == ( int )hiZDesc.height );
	const bool needProject = prevValid || ( r_pprDebug.GetInteger() == 2 );
	if( needProject )
	{
		if( !MakeIntermediateBuffer( hiZDesc.width, hiZDesc.height ) )
		{
			return false;
		}
		m_OpaqueIdleFrames = 0;
	}

	nvrhi::ITexture* blackTex = ( globalImages != NULL && globalImages->blackImage != NULL ) ? globalImages->blackImage->GetTextureHandle().Get() : NULL;
	nvrhi::ITexture* prevColorTex = m_PrevColor ? m_PrevColor.Get() : blackTex;
	nvrhi::IBuffer* interBuf = m_Intermediate ? m_Intermediate.Get() : m_DummyIntermediate.Get();
	if( prevColorTex == NULL || interBuf == NULL )
	{
		return false;
	}

	const int numPlanes = Min( pprView->numOpaquePlanes, PPR_MAX_PLANES );
	const int scaleW = ( m_RenderSize[0] > 0 ) ? m_RenderSize[0] : ( int )Max( 1u, hiZDesc.width );
	const int scaleH = ( m_RenderSize[1] > 0 ) ? m_RenderSize[1] : ( int )Max( 1u, hiZDesc.height );
	constants.viewOrigin[2] = numPlanes;
	constants.viewOrigin[3] = prevValid ? 1 : 0;
	constants.prevScale[0] = ( float )Max( m_PrevColorViewport[2], 1 );
	constants.prevScale[1] = ( float )Max( m_PrevColorViewport[3], 1 );
	constants.prevScale[2] = 1.0f / ( float )scaleW;
	constants.prevScale[3] = 1.0f / ( float )scaleH;
	constants.parms1[3] = Max( 0.0f, r_pprExtentMargin.GetFloat() );

	commandList->writeBuffer( m_PlanesBuffer, pprView->opaquePlanes, sizeof( pprPlane_t ) * numPlanes );
	commandList->writeBuffer( m_Constants, &constants, sizeof( constants ) );

	froxelFogParms_t localFogParms;
	if( fogParms != NULL )
	{
		localFogParms = *fogParms;
	}
	else
	{
		memset( &localFogParms, 0, sizeof( localFogParms ) );
	}
	commandList->writeBuffer( m_FogParms, &localFogParms, sizeof( localFogParms ) );

	if( needProject && ( !m_ProjectSet || m_ProjectHiZInput != hiZ ) )
	{
		nvrhi::BindingSetDesc projSetDesc;
		projSetDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, m_Constants ),
			nvrhi::BindingSetItem::Texture_SRV( 0, hiZ, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, m_PlanesBuffer ),
			nvrhi::BindingSetItem::RawBuffer_UAV( 0, m_Intermediate )
		};
		m_ProjectSet = m_Device->createBindingSet( projSetDesc, m_ProjectLayout );
		m_ProjectHiZInput = hiZ;
	}

	nvrhi::ITexture* depthPyr = ( ssrDepth != NULL ) ? ssrDepth : hiZ;
	const nvrhi::TextureSubresourceSet depthPyrSubres = ( ssrDepth != NULL ) ? nvrhi::AllSubresources : nvrhi::TextureSubresourceSet( 0, 1, 0, 1 );
	nvrhi::ITexture* prevDepthPyr = ( ssrPrevDepth != NULL ) ? ssrPrevDepth : depthPyr;
	const nvrhi::TextureSubresourceSet prevDepthPyrSubres = ( ssrPrevDepth != NULL ) ? nvrhi::AllSubresources : depthPyrSubres;

	void* reflKeys[10] = { hiZ, normals, interBuf, prevColorTex, ssrColor, fogVolume, fogResolved, ssrResolved, depthPyr, prevDepthPyr };
	nvrhi::IBindingSet* reflectSet = NULL;
	for( int s = 0; s < REFLECT_SLOTS; s++ )
	{
		if( m_ReflectSets[s] && memcmp( m_ReflectInputs[s], reflKeys, sizeof( reflKeys ) ) == 0 )
		{
			reflectSet = m_ReflectSets[s].Get();
			break;
		}
	}
	if( reflectSet == NULL )
	{
		const int slot = m_ReflectNextSlot;
		m_ReflectNextSlot = ( m_ReflectNextSlot + 1 ) % REFLECT_SLOTS;
		nvrhi::BindingSetDesc reflSetDesc;
		reflSetDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, m_Constants ),
			nvrhi::BindingSetItem::ConstantBuffer( 1, m_FogParms ),
			nvrhi::BindingSetItem::Texture_SRV( 0, hiZ, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 1, normals ),
			nvrhi::BindingSetItem::RawBuffer_SRV( 2, interBuf ),
			nvrhi::BindingSetItem::Texture_SRV( 3, prevColorTex ),
			nvrhi::BindingSetItem::Texture_SRV( 4, ssrColor ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 5, m_PlanesBuffer ),
			nvrhi::BindingSetItem::Texture_SRV( 6, depthPyr, nvrhi::Format::UNKNOWN, depthPyrSubres ),
			nvrhi::BindingSetItem::Texture_SRV( 7, prevDepthPyr, nvrhi::Format::UNKNOWN, prevDepthPyrSubres ),
			nvrhi::BindingSetItem::Texture_SRV( 15, fogVolume ),
			nvrhi::BindingSetItem::Texture_SRV( 16, fogResolved ),
			nvrhi::BindingSetItem::Sampler( 0, m_LinearClamp ),
			nvrhi::BindingSetItem::Sampler( 1, m_PointClamp ),
			nvrhi::BindingSetItem::Sampler( 5, m_LinearClamp ),
			nvrhi::BindingSetItem::Texture_UAV( 0, ssrResolved )
		};
		m_ReflectSets[slot] = m_Device->createBindingSet( reflSetDesc, m_ReflectLayout );
		memcpy( m_ReflectInputs[slot], reflKeys, sizeof( reflKeys ) );
		reflectSet = m_ReflectSets[slot].Get();
	}

	if( ( needProject && !m_ProjectSet ) || reflectSet == NULL )
	{
		return false;
	}

	commandList->beginMarker( "PPR_Opaque" );
	const uint32_t gx = ( uint32_t )( ( vw + 7 ) / 8 );
	const uint32_t gy = ( uint32_t )( ( vh + 7 ) / 8 );

	if( needProject )
	{
		commandList->clearBufferUInt( m_Intermediate, 0xFFFFFFFFu );
		m_FreshIntermediate = false;

		nvrhi::ComputeState projState;
		projState.pipeline = m_ProjectPipelines[0];
		projState.bindings = { m_ProjectSet };
		commandList->setComputeState( projState );
		commandList->dispatch( gx, gy, 1 );
	}

	nvrhi::ComputeState reflState;
	reflState.pipeline = m_ReflectPipelines[0];
	reflState.bindings = { reflectSet };
	commandList->setComputeState( reflState );
	commandList->dispatch( gx, gy, 1 );
	commandList->endMarker();
	return true;
}

bool PprPass::ExecuteTranslucent( nvrhi::ICommandList* commandList, pprConstants_t& constants, pprTransDataGPU_t& transData,
								  const pprView_t* pprView, nvrhi::ITexture* hiZ )
{
	if( !m_Valid || pprView == NULL || pprView->numTranslucentPlanes <= 0 || hiZ == NULL )
	{
		return false;
	}
	const int vw = ( int )constants.viewSize[0];
	const int vh = ( int )constants.viewSize[1];
	if( vw < 2 || vh < 2 )
	{
		return false;
	}

	const int numPlanes = Min( pprView->numTranslucentPlanes, PPR_MAX_PLANES );
	uint32_t runningOffset = 0;
	for( int i = 0; i < numPlanes; i++ )
	{
		transData.planes[i] = pprView->translucentPlanes[i];
		const int x1 = idMath::ClampInt( 0, vw - 1, transData.planes[i].scissor[0] );
		const int y1 = idMath::ClampInt( 0, vh - 1, transData.planes[i].scissor[1] );
		const int x2 = idMath::ClampInt( x1, vw - 1, transData.planes[i].scissor[2] );
		const int y2 = idMath::ClampInt( y1, vh - 1, transData.planes[i].scissor[3] );
		transData.planes[i].scissor[0] = x1;
		transData.planes[i].scissor[1] = y1;
		transData.planes[i].scissor[2] = x2;
		transData.planes[i].scissor[3] = y2;
		const uint32_t hx1 = uint32_t( x1 >> 1 );
		const uint32_t hy1 = uint32_t( y1 >> 1 );
		const uint32_t hx2 = uint32_t( x2 >> 1 );
		const uint32_t hy2 = uint32_t( y2 >> 1 );
		const uint32_t stride = Max( 1u, hx2 - hx1 + 1u );
		const uint32_t rows = Max( 1u, hy2 - hy1 + 1u );
		transData.planes[i].meta[1] = runningOffset;
		transData.planes[i].meta[2] = stride;
		runningOffset += stride * rows;
	}
	for( int i = numPlanes; i < PPR_MAX_PLANES; i++ )
	{
		memset( &transData.planes[i], 0, sizeof( pprPlane_t ) );
	}

	const nvrhi::TextureDesc& hiZDesc = hiZ->getDesc();
	if( !MakeTranslucentImages( hiZDesc.width, hiZDesc.height, runningOffset, vw, vh ) )
	{
		return false;
	}

	constants.viewOrigin[2] = numPlanes;
	constants.parms1[3] = Max( 0.0f, r_pprExtentMargin.GetFloat() );
	transData.pprParms[3] = Max( 0.0f, r_pprPerturbScale.GetFloat() );

	commandList->writeBuffer( m_PlanesBuffer, transData.planes, sizeof( pprPlane_t ) * numPlanes );
	commandList->writeBuffer( m_Constants, &constants, sizeof( constants ) );
	commandList->writeBuffer( m_TransDataBuffer, &transData, sizeof( transData ) );

	if( !m_TransProjectSet || m_TransProjectHiZInput != hiZ )
	{
		nvrhi::BindingSetDesc projSetDesc;
		projSetDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, m_Constants ),
			nvrhi::BindingSetItem::Texture_SRV( 0, hiZ, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, m_PlanesBuffer ),
			nvrhi::BindingSetItem::RawBuffer_UAV( 0, m_TransAtlas )
		};
		m_TransProjectSet = m_Device->createBindingSet( projSetDesc, m_ProjectLayout );
		m_TransProjectHiZInput = hiZ;
	}
	if( !m_TransProjectSet )
	{
		return false;
	}

	const int halfW = ( vw + 1 ) / 2;
	const int halfH = ( vh + 1 ) / 2;
	const uint32_t gx = ( uint32_t )( ( halfW + 7 ) / 8 );
	const uint32_t gy = ( uint32_t )( ( halfH + 7 ) / 8 );

	commandList->beginMarker( "PPR_TranslucentProject" );
	commandList->clearBufferUInt( m_TransAtlas, 0xFFFFFFFFu );
	nvrhi::ComputeState projState;
	projState.pipeline = m_ProjectPipelines[1];
	projState.bindings = { m_TransProjectSet };
	commandList->setComputeState( projState );
	commandList->dispatch( gx, gy, 1 );
	commandList->endMarker();
	return true;
}

nvrhi::ITexture* PprPass::DrawDebug( nvrhi::ICommandList* commandList, int mode, const idScreenRect& viewport, const pprView_t* pprView,
									 nvrhi::ITexture* hiZ, nvrhi::ITexture* normals, nvrhi::ITexture* ssrResolved, bool hasOpaque )
{
	if( !m_Valid || mode <= 0 || hiZ == NULL || normals == NULL || ssrResolved == NULL )
	{
		return NULL;
	}
	const nvrhi::TextureDesc& hiZDesc = hiZ->getDesc();
	if( m_RenderSize[0] > 0 && ( m_RenderSize[0] != ( int )hiZDesc.width || m_RenderSize[1] != ( int )hiZDesc.height ) )
	{
		ReleaseOpaqueImages();
	}
	if( hasOpaque && m_Intermediate && m_FreshIntermediate )
	{
		commandList->clearBufferUInt( m_Intermediate, 0xFFFFFFFFu );
		m_FreshIntermediate = false;
	}
	nvrhi::IBuffer* dbgInter = ( hasOpaque && m_Intermediate ) ? m_Intermediate.Get() : ( m_TransAtlas ? m_TransAtlas.Get() : ( m_Intermediate ? m_Intermediate.Get() : m_DummyIntermediate.Get() ) );
	if( dbgInter == NULL )
	{
		return NULL;
	}
	if( !m_Debug || ( int )m_Debug->getDesc().width != ( int )hiZDesc.width || ( int )m_Debug->getDesc().height != ( int )hiZDesc.height )
	{
		nvrhi::ITexture* oldDebug = m_Debug.Get();
		nvrhi::TextureDesc dbgDesc;
		dbgDesc.dimension = nvrhi::TextureDimension::Texture2D;
		dbgDesc.width = hiZDesc.width;
		dbgDesc.height = hiZDesc.height;
		dbgDesc.mipLevels = 1;
		dbgDesc.format = nvrhi::Format::RGBA8_UNORM;
		dbgDesc.isUAV = true;
		dbgDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		dbgDesc.keepInitialState = true;
		dbgDesc.debugName = "_pprDebug";
		m_Debug = m_Device->createTexture( dbgDesc );
		m_DebugSet = nullptr;
		memset( m_DebugInputs, 0, sizeof( m_DebugInputs ) );
		m_DebugInterInput = NULL;
		if( m_Debug )
		{
			m_RenderSize[0] = hiZDesc.width;
			m_RenderSize[1] = hiZDesc.height;
		}
		if( oldDebug != nullptr )
		{
			backEnd.bindingCache.EraseReferencing( oldDebug );
			backEnd.ResetGraphicsStateCache();
		}
	}
	if( !m_Debug )
	{
		return NULL;
	}
	m_DebugIdleFrames = 0;
	const int vw = viewport.x2 - viewport.x1 + 1;
	const int vh = viewport.y2 - viewport.y1 + 1;
	if( vw < 2 || vh < 2 )
	{
		return NULL;
	}

	pprPlane_t debugPlanes[PPR_MAX_PLANES];
	int numDebugPlanes = 0;
	if( pprView != NULL )
	{
		for( int i = 0; i < pprView->numOpaquePlanes && numDebugPlanes < PPR_MAX_PLANES; i++ )
		{
			debugPlanes[numDebugPlanes++] = pprView->opaquePlanes[i];
		}
		for( int i = 0; i < pprView->numTranslucentPlanes && numDebugPlanes < PPR_MAX_PLANES; i++ )
		{
			debugPlanes[numDebugPlanes++] = pprView->translucentPlanes[i];
		}
	}

	pprConstants_t c;
	memset( &c, 0, sizeof( c ) );
	c.viewSize[0] = ( float )vw;
	c.viewSize[1] = ( float )vh;
	c.viewSize[2] = 1.0f / ( float )vw;
	c.viewSize[3] = 1.0f / ( float )vh;
	c.viewOrigin[0] = viewport.x1;
	c.viewOrigin[1] = viewport.y1;
	c.viewOrigin[2] = numDebugPlanes;
	c.viewOrigin[3] = ( hasOpaque && ( mode != 2 || m_Intermediate != nullptr ) ) ? 1 : 0;
	c.parms1[2] = ( float )mode;
	commandList->writeBuffer( m_Constants, &c, sizeof( c ) );
	froxelFogParms_t zeroFogParms;
	memset( &zeroFogParms, 0, sizeof( zeroFogParms ) );
	commandList->writeBuffer( m_FogParms, &zeroFogParms, sizeof( zeroFogParms ) );
	if( numDebugPlanes > 0 )
	{
		commandList->writeBuffer( m_PlanesBuffer, debugPlanes, sizeof( pprPlane_t ) * numDebugPlanes );
	}

	nvrhi::ITexture* fogDummy = backEnd.froxelDummyVolume.Get();
	if( !m_DebugSet || m_DebugInputs[0] != hiZ || m_DebugInputs[1] != normals || m_DebugInputs[2] != ssrResolved || m_DebugInterInput != dbgInter )
	{
		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, m_Constants ),
			nvrhi::BindingSetItem::ConstantBuffer( 1, m_FogParms ),
			nvrhi::BindingSetItem::Texture_SRV( 0, hiZ, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 1, normals ),
			nvrhi::BindingSetItem::RawBuffer_SRV( 2, dbgInter ),
			nvrhi::BindingSetItem::Texture_SRV( 3, ssrResolved ),
			nvrhi::BindingSetItem::Texture_SRV( 4, ssrResolved ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 5, m_PlanesBuffer ),
			nvrhi::BindingSetItem::Texture_SRV( 6, hiZ, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 7, hiZ, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 15, fogDummy ),
			nvrhi::BindingSetItem::Texture_SRV( 16, fogDummy ),
			nvrhi::BindingSetItem::Sampler( 0, m_LinearClamp ),
			nvrhi::BindingSetItem::Sampler( 1, m_PointClamp ),
			nvrhi::BindingSetItem::Sampler( 5, m_LinearClamp ),
			nvrhi::BindingSetItem::Texture_UAV( 0, m_Debug )
		};
		m_DebugSet = m_Device->createBindingSet( setDesc, m_ReflectLayout );
		m_DebugInputs[0] = hiZ;
		m_DebugInputs[1] = normals;
		m_DebugInputs[2] = ssrResolved;
		m_DebugInterInput = dbgInter;
	}
	if( !m_DebugSet )
	{
		return NULL;
	}

	commandList->beginMarker( "PPR_Debug" );
	nvrhi::ComputeState state;
	state.pipeline = m_ReflectPipelines[1];
	state.bindings = { m_DebugSet };
	commandList->setComputeState( state );
	commandList->dispatch( ( uint32_t )( ( vw + 7 ) / 8 ), ( uint32_t )( ( vh + 7 ) / 8 ), 1 );
	commandList->endMarker();
	return m_Debug;
}

int64 PprPass::HeldBytes() const
{
	int64 total = 0;
	if( m_Intermediate )
	{
		total += int64( m_Intermediate->getDesc().byteSize );
	}
	if( m_PrevColor )
	{
		const nvrhi::TextureDesc& d = m_PrevColor->getDesc();
		total += int64( d.width ) * int64( d.height ) * 8;
	}
	if( m_Debug )
	{
		const nvrhi::TextureDesc& d = m_Debug->getDesc();
		total += int64( d.width ) * int64( d.height ) * 4;
	}
	if( m_TransAtlas )
	{
		total += int64( m_TransAtlas->getDesc().byteSize );
	}
	if( m_TransDataBuffer )
	{
		total += int64( m_TransDataBuffer->getDesc().byteSize );
	}
	return total;
}

void PprPass::PrintImages() const
{
	int count = 0;
	int64 total = 0;
	if( m_Intermediate )
	{
		const int64 b = int64( m_Intermediate->getDesc().byteSize );
		common->Printf( "pprImages: _pprIntermediate %u bytes, %.2f MB\n", ( unsigned )b, b / ( 1024.0 * 1024.0 ) );
		total += b;
		count++;
	}
	if( m_PrevColor )
	{
		const nvrhi::TextureDesc& d = m_PrevColor->getDesc();
		const int64 b = int64( d.width ) * int64( d.height ) * 8;
		common->Printf( "pprImages: _pprPrevColor     %5u x %5u, %.2f MB\n", d.width, d.height, b / ( 1024.0 * 1024.0 ) );
		total += b;
		count++;
	}
	if( m_Debug )
	{
		const nvrhi::TextureDesc& d = m_Debug->getDesc();
		const int64 b = int64( d.width ) * int64( d.height ) * 4;
		common->Printf( "pprImages: _pprDebug         %5u x %5u, %.2f MB\n", d.width, d.height, b / ( 1024.0 * 1024.0 ) );
		total += b;
		count++;
	}
	if( m_TransAtlas )
	{
		const int64 b = int64( m_TransAtlas->getDesc().byteSize );
		common->Printf( "pprImages: _pprTransAtlas    %u bytes, %.2f MB\n", ( unsigned )b, b / ( 1024.0 * 1024.0 ) );
		total += b;
		count++;
	}
	if( m_TransDataBuffer )
	{
		const int64 b = int64( m_TransDataBuffer->getDesc().byteSize );
		common->Printf( "pprImages: _pprTransData     %u bytes, %.2f MB\n", ( unsigned )b, b / ( 1024.0 * 1024.0 ) );
		total += b;
		count++;
	}
	common->Printf( "pprImages: %i resources, %.2f MB held ( opaque %i x %i, trans %i x %i )\n", count, total / ( 1024.0 * 1024.0 ), m_RenderSize[0], m_RenderSize[1], m_TransRenderSize[0], m_TransRenderSize[1] );
}

void PprPass::ImagesCommand()
{
	if( backEnd.pprPass == NULL )
	{
		common->Printf( "pprImages: no planar PPR pass ( r_ppr %i ): 0 resources, 0.00 MB held\n", r_ppr.GetInteger() );
	}
	else
	{
		backEnd.pprPass->PrintImages();
	}
}

CONSOLE_COMMAND_SHIP( pprImages, "prints PPR buffers/images held in VRAM and their byte sum ( WP-PPR1 )", NULL )
{
	PprPass::ImagesCommand();
}
