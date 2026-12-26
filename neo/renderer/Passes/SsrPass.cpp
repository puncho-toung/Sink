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

#include "precompiled.h"
#pragma hdrstop

#include "renderer/RenderCommon.h"
#include "SsrPass.h"
#include "PprPass.h"

// TRACK K ( WP-K4 ): what the reflections' trace reads ( SsrPass.h )

extern idCVar r_ssrTestScrub;
extern idCVar r_ssrTestHitPosition;		// TRACK K ( WP-K5 )
idCVar r_ssrReduceFused( "r_ssrReduceFused", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Wave 4 (H6/M4): fuse _ssrDepth 7->2 and _ssrColor 6->2 LDS SPD dispatches" );

compile_time_assert( sizeof( ssrReduceConstants_t ) == 64 );

// the console's requests, kept apart from the pass so they arm it before it exists ( GL_StartFrame makes it for them )
bool	SsrPass::s_DumpArmed = false;
char	SsrPass::s_DumpName[SSR_REQUEST_NAME];
bool	SsrPass::s_CensusArmed = false;
char	SsrPass::s_CensusFile[SSR_REQUEST_NAME];
compile_time_assert( sizeof( ssrDebugConstants_t ) == 32 );
compile_time_assert( sizeof( ssrTraceConstants_t ) == 320 );
// BindShader_SsrTwin maps the two runs of _ext rows to their twins by offset ( Neon's review, 1 )
compile_time_assert( BUILTIN_AMBIENT_LIGHTGRID_IBL_SKINNED_EXT - BUILTIN_AMBIENT_LIGHTING_IBL_EXT == 3 );
compile_time_assert( BUILTIN_FORWARD_LIGHTGRID_SKINNED_EXT - BUILTIN_FORWARD_EXT == 3 );
compile_time_assert( BUILTIN_AMBIENT_LIGHTGRID_IBL_SKINNED_XSSR - BUILTIN_AMBIENT_LIGHTING_IBL_XSSR == 3 );
compile_time_assert( BUILTIN_FORWARD_XSSR - BUILTIN_AMBIENT_LIGHTING_IBL_XSSR == 4 && BUILTIN_FORWARD_LIGHTGRID_SKINNED_XSSR - BUILTIN_FORWARD_XSSR == 3 );		// TRACK K ( WP-K5 ): lane for lane with ssr_trace.cs.hlsl

/*
========================
SsrPass::SsrPass

The reduce and debug programs ( found by name and macros, as the shrink finds its own ), their layouts and pipelines, and
whether the device writes R11G11B10 from a shader. The images wait for the first view that wants them ( MakeImages ), the
census's counters for the first census ( CensusBegin )
========================
*/
SsrPass::SsrPass( nvrhi::IDevice* device )
	: m_Device( device )
	, m_Valid( false )
	, m_ColorFrame( -1 )
	, m_ColorUnfogged( false )
	, m_ColorLevels( 0 )		// TRACK K ( bloodcost )
	, m_Fresh( false )
	, m_ColorSupported( false )
	, m_NumSets( 0 )
	, m_NextSet( 0 )
	, m_NumMultiSets( 0 )
	, m_NextMultiSet( 0 )
	, m_CensusFrame( -1 )
	, m_DumpFrame( -1 )
	, m_DepthIdx( 0 )
	, m_DepthFrame( -1 )
	, m_PrevDepthFrame( -1 )
	, m_ColorIdleFrames( 0 )
	, m_DepthIdleFrames( 0 )
{
	m_RenderSize[0] = m_RenderSize[1] = 0;
	m_ViewSize[0] = m_ViewSize[1] = 0;
	m_ViewOrigin[0] = m_ViewOrigin[1] = 0;
	memset( m_ColorViewport, 0, sizeof( m_ColorViewport ) );
	memset( m_DumpView, 0, sizeof( m_DumpView ) );
	m_Fresh = false;
	m_FreshResolved = false;
	memset( m_DepthSize, 0, sizeof( m_DepthSize ) );
	memset( m_ColorSize, 0, sizeof( m_ColorSize ) );
	memset( m_SetKeys, 0, sizeof( m_SetKeys ) );
	memset( m_MultiSetKeys, 0, sizeof( m_MultiSetKeys ) );
	memset( m_TraceSetInputs, 0, sizeof( m_TraceSetInputs ) );		// TRACK K ( WP-K5 )
	memset( m_TraceFogSetInputs, 0, sizeof( m_TraceFogSetInputs ) );	// WP-R7
	m_TraceFogNextSlot = 0;
	memset( m_CaptureFusedKeys, 0, sizeof( m_CaptureFusedKeys ) );
	m_CaptureFusedNextSlot = 0;
	memset( &m_LastConstants, 0, sizeof( m_LastConstants ) );
	m_RenderOrigin.Zero();
	// K5b form A
	m_WakeSetInputs[0] = m_WakeSetInputs[1] = NULL;
	m_WakeFrame[0] = m_WakeFrame[1] = m_WakeFrame[2] = -1;
	m_WakeCountRead = -1;
	m_WakeZeroReads = 0;
	m_WakeDiscardBefore = 0;
	m_Sleeping = false;
	m_ResolvedZero = false;
	m_ResolvedHasSsrPixels = false;
	m_FreshDepth = false;
	m_FreshTrace = false;

	static const char* passSuffixes[8] = { "_depth0", "_depth", "_color0", "_color", "_depth0_3", "_depth4_6", "_color0_3", "_color4_5" };
	static const char* passValues[8] = { "0", "1", "2", "3", "4", "5", "6", "7" };
	for( int pass = 0; pass < 8; pass++ )
	{
		const idList<shaderMacro_t> macros = { { "PASS", passValues[pass] } };
		m_ReduceShaders[pass] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/ssr/ssr_reduce", SHADER_STAGE_COMPUTE, passSuffixes[pass], macros, true, LAYOUT_DRAW_VERT ) );
		if( !m_ReduceShaders[pass] )
		{
			common->Warning( "SsrPass: the reflections' reduce shaders are missing; no reflection inputs are made" );
			return;
		}
	}
	static const char* modeSuffixes[3] = { "_rough", "_depth", "_color" };
	static const char* modeValues[3] = { "1", "2", "3" };
	for( int mode = 0; mode < 3; mode++ )
	{
		const idList<shaderMacro_t> macros = { { "MODE", modeValues[mode] } };
		m_DebugShaders[mode] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/ssr/ssr_debug", SHADER_STAGE_COMPUTE, modeSuffixes[mode], macros, true, LAYOUT_DRAW_VERT ) );
		if( !m_DebugShaders[mode] )
		{
			common->Warning( "SsrPass: the reflections' debug shaders are missing" );
			return;
		}
	}

	nvrhi::BindingLayoutDesc reduceDesc;
	reduceDesc.visibility = nvrhi::ShaderType::Compute;
	reduceDesc.bindings =
	{
		nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( ssrReduceConstants_t ) ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 0 )
	};
	m_ReduceLayout = m_Device->createBindingLayout( reduceDesc );

	for( int uavCount = 2; uavCount <= 4; uavCount++ )
	{
		nvrhi::BindingLayoutDesc multiDesc;
		multiDesc.visibility = nvrhi::ShaderType::Compute;
		multiDesc.bindings.push_back( nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( ssrReduceConstants_t ) ) );
		multiDesc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) );
		for( int u = 0; u < uavCount; u++ )
		{
			multiDesc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_UAV( u ) );
		}
		m_ReduceMultiLayouts[uavCount - 2] = m_Device->createBindingLayout( multiDesc );
		if( !m_ReduceMultiLayouts[uavCount - 2] )
		{
			return;
		}
	}

	nvrhi::BindingLayoutDesc debugDesc;
	debugDesc.visibility = nvrhi::ShaderType::Compute;
	debugDesc.bindings =
	{
		nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( ssrDebugConstants_t ) ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 0 )
	};
	m_DebugLayout = m_Device->createBindingLayout( debugDesc );
	if( !m_ReduceLayout || !m_DebugLayout )
	{
		return;
	}

	static const int multiPassUavCount[4] = { 4, 3, 4, 2 };	// PASS 4, 5, 6, 7
	for( int pass = 0; pass < 8; pass++ )
	{
		nvrhi::ComputePipelineDesc pipelineDesc;
		nvrhi::BindingLayoutHandle layout = ( pass < 4 ) ? m_ReduceLayout : m_ReduceMultiLayouts[multiPassUavCount[pass - 4] - 2];
		pipelineDesc.bindingLayouts = { layout };
		pipelineDesc.CS = m_ReduceShaders[pass];
		m_ReducePipelines[pass] = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
		if( !m_ReducePipelines[pass] )
		{
			return;
		}
	}
	{
		const idList<shaderMacro_t> captureMacros = { { "PASS", "8" } };
		m_CaptureFusedShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/ssr/ssr_reduce", SHADER_STAGE_COMPUTE, "_capture", captureMacros, true, LAYOUT_DRAW_VERT ) );
		nvrhi::BindingLayoutDesc captureDesc;
		captureDesc.visibility = nvrhi::ShaderType::Compute;
		captureDesc.bindings =
		{
			nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( ssrReduceConstants_t ) ),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 1 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 1 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 2 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 15 ),
			nvrhi::BindingLayoutItem::Sampler( 5 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 0 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 1 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 2 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 3 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 4 )
		};
		m_CaptureFusedLayout = m_Device->createBindingLayout( captureDesc );
		if( m_CaptureFusedShader && m_CaptureFusedLayout )
		{
			nvrhi::ComputePipelineDesc pso;
			pso.bindingLayouts = { m_CaptureFusedLayout };
			pso.CS = m_CaptureFusedShader;
			m_CaptureFusedPipeline = R_CreateComputePipelineTimed( m_Device, pso );
			// the same pass reading a multisampled main view's colour: the mean of its samples, in place of the copy MsaaCopyColor
			// would make for it alone
			const char* sampleCounts[3] = { "2", "4", "8" };
			for( int i = 0; i < 3; i++ )
			{
				const idList<shaderMacro_t> msMacros = { { "PASS", "8" }, { "MSAA_SAMPLES", sampleCounts[i] } };
				nvrhi::ShaderHandle msShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/ssr/ssr_reduce", SHADER_STAGE_COMPUTE, va( "_captureMs%s", sampleCounts[i] ), msMacros, true, LAYOUT_DRAW_VERT ) );
				if( msShader )
				{
					pso.CS = msShader;
					m_CaptureFusedMsPipelines[i] = R_CreateComputePipelineTimed( m_Device, pso );
				}
			}
		}
		nvrhi::TextureDesc dummyPprDesc;
		dummyPprDesc.dimension = nvrhi::TextureDimension::Texture2D;
		dummyPprDesc.width = 1;
		dummyPprDesc.height = 1;
		dummyPprDesc.mipLevels = 1;
		dummyPprDesc.format = nvrhi::Format::RGBA16_FLOAT;
		dummyPprDesc.isUAV = true;
		dummyPprDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		dummyPprDesc.keepInitialState = true;
		dummyPprDesc.debugName = "_ssrDummyPprPrev";
		m_DummyPprPrev = m_Device->createTexture( dummyPprDesc );
	}
	for( int mode = 0; mode < 3; mode++ )
	{
		nvrhi::ComputePipelineDesc pipelineDesc;
		pipelineDesc.bindingLayouts = { m_DebugLayout };
		pipelineDesc.CS = m_DebugShaders[mode];
		m_DebugPipelines[mode] = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
		if( !m_DebugPipelines[mode] )
		{
			return;
		}
	}

	// ---- TRACK K ( WP-K5 ): the trace, the resolve and their debug view ( ssr_trace.cs.hlsl ), one layout each ( a set may not
	// read an image the same dispatch writes ), the constants a volatile buffer ( 320 bytes, past push constants' 128 ) ----
	static const char* traceSuffixes[4] = { "_trace", "_resolve", "_tdebug", "_thit" };
	static const char* traceValues[4] = { "0", "1", "2", "3" };
	for( int pass = 0; pass < 4; pass++ )
	{
		const idList<shaderMacro_t> macros = { { "PASS", traceValues[pass] } };
		m_TraceShaders[pass] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/ssr/ssr_trace", SHADER_STAGE_COMPUTE, traceSuffixes[pass], macros, true, LAYOUT_DRAW_VERT ) );
		if( !m_TraceShaders[pass] )
		{
			common->Warning( "SsrPass: the reflections' trace shaders are missing; no reflection inputs are made" );
			return;
		}
	}
	{
		nvrhi::BindingLayoutDesc traceDesc;
		traceDesc.visibility = nvrhi::ShaderType::Compute;
		traceDesc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 1 ),	// WP-R7: froxelFogParms
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),		// _cszBuffer mip 0
			nvrhi::BindingLayoutItem::Texture_SRV( 1 ),		// _ssrDepth
			nvrhi::BindingLayoutItem::Texture_SRV( 2 ),		// _currentNormals
			nvrhi::BindingLayoutItem::Texture_SRV( 3 ),		// _ssrColor
			nvrhi::BindingLayoutItem::Texture_SRV( 4 ),		// _ssrDepth prev
			nvrhi::BindingLayoutItem::Texture_SRV( 15 ),	// WP-R7: m_Integrated or froxelDummyVolume
			nvrhi::BindingLayoutItem::Texture_SRV( 16 ),	// WP-R7: m_Resolved[m_ResolvedIndex] or froxelDummyVolume
			nvrhi::BindingLayoutItem::Sampler( 0 ),
			nvrhi::BindingLayoutItem::Sampler( 5 ),			// WP-R7: s_FroxelLinearClamp
			nvrhi::BindingLayoutItem::Texture_UAV( 0 )		// _ssrTrace
		};
		m_TraceLayouts[0] = m_Device->createBindingLayout( traceDesc );
		nvrhi::BindingLayoutDesc resolveDesc;
		resolveDesc.visibility = nvrhi::ShaderType::Compute;
		resolveDesc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),		// _cszBuffer mip 0
			nvrhi::BindingLayoutItem::Texture_SRV( 2 ),		// _currentNormals
			nvrhi::BindingLayoutItem::Texture_SRV( 4 ),		// _ssrTrace
			nvrhi::BindingLayoutItem::Texture_UAV( 0 )		// _ssrResolved
		};
		m_TraceLayouts[1] = m_Device->createBindingLayout( resolveDesc );
		nvrhi::BindingLayoutDesc tdebugDesc;
		tdebugDesc.visibility = nvrhi::ShaderType::Compute;
		tdebugDesc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 4 ),		// _ssrTrace
			nvrhi::BindingLayoutItem::Texture_SRV( 5 ),		// _ssrResolved
			nvrhi::BindingLayoutItem::Texture_UAV( 0 )		// _ssrDebug
		};
		m_TraceLayouts[2] = m_Device->createBindingLayout( tdebugDesc );
		for( int pass = 0; pass < 4; pass++ )
		{
			if( !m_TraceLayouts[pass < 3 ? pass : 0] )
			{
				return;
			}
			nvrhi::ComputePipelineDesc pipelineDesc;
			pipelineDesc.bindingLayouts = { m_TraceLayouts[pass < 3 ? pass : 0] };		// PASS 3 is the trace's
			pipelineDesc.CS = m_TraceShaders[pass];
			m_TracePipelines[pass] = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
			if( !m_TracePipelines[pass] )
			{
				return;
			}
		}
		nvrhi::BufferDesc constantsDesc;
		constantsDesc.byteSize = sizeof( ssrTraceConstants_t );
		constantsDesc.debugName = "SsrTraceConstants";
		constantsDesc.isConstantBuffer = true;
		constantsDesc.isVolatile = true;
		constantsDesc.maxVersions = 16;
		m_TraceConstants = m_Device->createBuffer( constantsDesc );
		nvrhi::BufferDesc fogParmsDesc;
		fogParmsDesc.byteSize = sizeof( froxelFogParms_t );
		fogParmsDesc.debugName = "SsrFogParms";
		fogParmsDesc.isConstantBuffer = true;
		fogParmsDesc.isVolatile = true;
		fogParmsDesc.maxVersions = 16;
		m_FogParms = m_Device->createBuffer( fogParmsDesc );
		nvrhi::SamplerDesc samplerDesc;
		samplerDesc.setAllFilters( true );
		samplerDesc.setAllAddressModes( nvrhi::SamplerAddressMode::Clamp );
		m_LinearClamp = m_Device->createSampler( samplerDesc );
		if( !m_TraceConstants || !m_FogParms || !m_LinearClamp )
		{
			return;
		}
	}
	// ---- TRACK K end ----

	// the chain is written as an unordered access view: Vulkan does not promise that of R11G11B10 ( RADV has it ). Without
	// it the pyramid is still made and the chain is not ( ColorValidFor stays false: the trace keeps the probe )
	const nvrhi::FormatSupport need = nvrhi::FormatSupport::Texture | nvrhi::FormatSupport::ShaderLoad | nvrhi::FormatSupport::ShaderUavStore;
	m_ColorSupported = ( m_Device->queryFormatSupport( nvrhi::Format::R11G11B10_FLOAT ) & need ) == need;
	if( !m_ColorSupported )
	{
		common->Warning( "SsrPass: the device cannot write R11G11B10 from a shader; the reflections' colour chain is not made" );
	}

	m_Valid = true;
}

/*
========================
SsrPass::ColorValidFor
========================
*/
bool SsrPass::ColorValidFor( int frameIndex, int renderWidth, int renderHeight ) const
{
	return m_Color != nullptr && m_ColorFrame >= 0 && m_ColorFrame == frameIndex - 1 && m_RenderSize[0] == renderWidth && m_RenderSize[1] == renderHeight;
}

bool SsrPass::ColorValidForCurrent( int frameIndex, int renderWidth, int renderHeight ) const
{
	return m_Color != nullptr && m_ColorFrame >= 0 && m_ColorFrame == frameIndex && m_RenderSize[0] == renderWidth && m_RenderSize[1] == renderHeight;
}

/*
========================
SsrPass::MakeImages

At a render size of W x H: the pyramid's level 1 is ceil( W / 2 ) rounded up to a multiple of 2^6, so its 7 levels halve
exactly; the chain's level 0 is ceil( W / 2 ) x ceil( H / 2 ), each level below ceil( half ) of the one above. Every image
starts and ends a command list as a shader resource and is cleared at its making
========================
*/
void SsrPass::SetViewSizes( int viewWidth, int viewHeight )
{
	const int align = 1 << ( SSR_DEPTH_LEVELS - 1 );
	int w = ( ( ( viewWidth + 1 ) / 2 ) + align - 1 ) & ~( align - 1 );
	int h = ( ( ( viewHeight + 1 ) / 2 ) + align - 1 ) & ~( align - 1 );
	for( int level = 0; level < SSR_DEPTH_LEVELS; level++ )
	{
		m_DepthSize[level][0] = w >> level;
		m_DepthSize[level][1] = h >> level;
	}
	m_ViewSize[0] = viewWidth;
	m_ViewSize[1] = viewHeight;
}

// the chain's level sizes for a view: ceil( half ) of the level above. Kept apart from the pyramid's: the chain in the
// image is last frame's until BuildColor makes this frame's ( Neon's review, 6 )
static void SsrColorSizes( int viewWidth, int viewHeight, int sizes[SSR_COLOR_LEVELS][2] )
{
	int w = ( viewWidth + 1 ) / 2;
	int h = ( viewHeight + 1 ) / 2;
	for( int level = 0; level < SSR_COLOR_LEVELS; level++ )
	{
		sizes[level][0] = w;
		sizes[level][1] = h;
		w = Max( 1, ( w + 1 ) / 2 );
		h = Max( 1, ( h + 1 ) / 2 );
	}
}

bool SsrPass::MakeImages( int renderWidth, int renderHeight, bool needDepth, bool needResolved, bool needTrace, bool needColor )
{
	// review K-b, stage 2, 5: the images of this size are made ( m_RenderSize is set only when they are ); a view that traces
	// adds the pyramid's and trace's images, while a PPR-only view adds _ssrResolved (and _ssrTrace when RT fallback runs)
	const bool wantResolved = needResolved || needDepth || needTrace;
	const bool wantTrace = needTrace;
	const bool wantColor = needColor && m_ColorSupported;
	if( m_RenderSize[0] > 0 && m_RenderSize[0] == renderWidth && m_RenderSize[1] == renderHeight )
	{
		if( wantColor && !m_Color && !MakeColorImage() )
		{
			return false;
		}
		if( wantResolved && !m_Resolved && !MakeResolvedImage() )
		{
			return false;
		}
		if( needDepth && ( !m_Depth[0] || !m_Depth[1] ) && !MakeDepthImage() )
		{
			return false;
		}
		if( wantTrace && !m_Trace && !MakeTraceImage() )
		{
			return false;
		}
		return true;
	}
	ReleaseImages();
	if( renderWidth < 2 || renderHeight < 2 )
	{
		return false;
	}
	return MakeImagesAt( renderWidth, renderHeight, needDepth, wantResolved, wantTrace, wantColor );
}

static const int SSR_IDLE_RELEASE_FRAMES = 60;
compile_time_assert( SSR_IDLE_RELEASE_FRAMES > NUM_FRAME_DATA );

void SsrPass::ClearReduceSets()
{
	for( int i = 0; i < MAX_SETS; i++ )
	{
		m_Sets[i] = nullptr;
	}
	memset( m_SetKeys, 0, sizeof( m_SetKeys ) );
	m_NumSets = 0;
	m_NextSet = 0;
	for( int i = 0; i < MAX_MULTI_SETS; i++ )
	{
		m_MultiSets[i] = nullptr;
	}
	memset( m_MultiSetKeys, 0, sizeof( m_MultiSetKeys ) );
	m_NumMultiSets = 0;
	m_NextMultiSet = 0;
}

void SsrPass::ReleaseColorImages()
{
	if( !m_Color )
	{
		m_ColorFrame = -1;
		m_ColorUnfogged = false;
		m_ColorLevels = 0;
		m_Fresh = false;
		m_ColorIdleFrames = 0;
		return;
	}
	nvrhi::ITexture* oldColor = m_Color.Get();
	m_Color = nullptr;
	backEnd.bindingCache.EraseReferencing( oldColor );
	backEnd.ssrBloodChainLast = NULL;
	backEnd.ResetGraphicsStateCache();
	if( backEnd.taaPass != NULL )
	{
		backEnd.taaPass->ClearSsrCache();
	}
	if( backEnd.pprPass != NULL )
	{
		backEnd.pprPass->ClearFogCache();
	}
	backEnd.SsrRtClearSsrCache();
	for( int i = 0; i < TRACE_FOG_SLOTS; i++ )
	{
		m_TraceFogSets[i] = nullptr;
	}
	memset( m_TraceFogSetInputs, 0, sizeof( m_TraceFogSetInputs ) );
	m_TraceFogNextSlot = 0;
	ClearCaptureFusedCache();
	ClearReduceSets();
	m_ColorFrame = -1;
	m_ColorUnfogged = false;
	m_ColorLevels = 0;
	memset( m_ColorViewport, 0, sizeof( m_ColorViewport ) );
	memset( m_ColorSize, 0, sizeof( m_ColorSize ) );
	m_Fresh = false;
	m_ColorIdleFrames = 0;
	if( !m_Depth[0] && !m_Depth[1] && !m_Resolved && !m_Trace && !m_Debug )
	{
		m_RenderSize[0] = m_RenderSize[1] = 0;
		m_ViewSize[0] = m_ViewSize[1] = 0;
	}
}

void SsrPass::ReleaseDepthImages()
{
	if( !m_Depth[0] && !m_Depth[1] )
	{
		m_DepthIdx = 0;
		m_DepthFrame = -1;
		m_PrevDepthFrame = -1;
		m_FreshDepth = false;
		m_DepthIdleFrames = 0;
		return;
	}
	m_Depth[0] = nullptr;
	m_Depth[1] = nullptr;
	if( backEnd.pprPass != NULL )
	{
		backEnd.pprPass->ClearFogCache();
	}
	for( int i = 0; i < TRACE_FOG_SLOTS; i++ )
	{
		m_TraceFogSets[i] = nullptr;
	}
	memset( m_TraceFogSetInputs, 0, sizeof( m_TraceFogSetInputs ) );
	m_TraceFogNextSlot = 0;
	ClearReduceSets();
	m_DepthIdx = 0;
	m_DepthFrame = -1;
	m_PrevDepthFrame = -1;
	memset( m_DepthSize, 0, sizeof( m_DepthSize ) );
	m_FreshDepth = false;
	m_DepthIdleFrames = 0;
	if( !m_Color && !m_Resolved && !m_Trace && !m_Debug )
	{
		m_RenderSize[0] = m_RenderSize[1] = 0;
		m_ViewSize[0] = m_ViewSize[1] = 0;
	}
}

void SsrPass::UpdateHysteresis( bool wantColor, bool wantDepth )
{
	if( wantColor || !m_Color )
	{
		m_ColorIdleFrames = 0;
	}
	else if( ++m_ColorIdleFrames >= SSR_IDLE_RELEASE_FRAMES )
	{
		ReleaseColorImages();
	}

	if( wantDepth || ( !m_Depth[0] && !m_Depth[1] ) )
	{
		m_DepthIdleFrames = 0;
	}
	else if( ++m_DepthIdleFrames >= SSR_IDLE_RELEASE_FRAMES )
	{
		ReleaseDepthImages();
	}
}

/*
========================
SsrPass::ReleaseImages

TRACK K ( K5b ): every image of the pass goes, with the sets that name them; the engine's binding cache starts again where
_ssrResolved dies ( its sets hold the image alive ). The programs, the constants and the census's counters stay ( a few KiB )
========================
*/
void SsrPass::ReleaseImages()
{
	nvrhi::ITexture* oldColor = m_Color.Get();
	nvrhi::ITexture* oldDebug = m_Debug.Get();
	nvrhi::ITexture* oldResolved = m_Resolved.Get();
	const bool hadBoundImages = ( oldResolved != nullptr || oldColor != nullptr || oldDebug != nullptr );		// WP-K6 ( Neon's review, 2 ): asked before they are dropped
	m_Depth[0] = nullptr;
	m_Depth[1] = nullptr;
	m_DepthIdx = 0;
	m_DepthFrame = -1;
	m_PrevDepthFrame = -1;
	m_Color = nullptr;
	m_Debug = nullptr;
	m_Trace = nullptr;
	m_Resolved = nullptr;
	// ---- TRACK K ( WP-K5 ) + WP-RR7 (R-12): targeted eviction of sets referencing released SSR images ----
	if( hadBoundImages )		// WP-K6: the blood stage's sets name the chain too
	{
		if( oldResolved != nullptr )
		{
			backEnd.bindingCache.EraseReferencing( oldResolved );
		}
		if( oldColor != nullptr )
		{
			backEnd.bindingCache.EraseReferencing( oldColor );
		}
		if( oldDebug != nullptr )
		{
			backEnd.bindingCache.EraseReferencing( oldDebug );
		}
		backEnd.ssrBloodChainLast = NULL;
		backEnd.ResetGraphicsStateCache();
		if( backEnd.taaPass != NULL )
		{
			backEnd.taaPass->ClearSsrCache();
		}
	}
	if( backEnd.pprPass != NULL )
	{
		backEnd.pprPass->ClearSsrCache();
	}
	backEnd.SsrRtClearSsrCache();
	for( int i = 0; i < 3; i++ )
	{
		m_TraceSets[i] = nullptr;
	}
	memset( m_TraceSetInputs, 0, sizeof( m_TraceSetInputs ) );
	for( int i = 0; i < TRACE_FOG_SLOTS; i++ )
	{
		m_TraceFogSets[i] = nullptr;
	}
	memset( m_TraceFogSetInputs, 0, sizeof( m_TraceFogSetInputs ) );
	m_TraceFogNextSlot = 0;
	ClearCaptureFusedCache();
	// ---- TRACK K end ----
	ClearReduceSets();
	m_ColorFrame = -1;
	m_ColorUnfogged = false;
	m_ColorLevels = 0;		// TRACK K ( bloodcost, C8; Neon's review, 7 )
	m_RenderSize[0] = m_RenderSize[1] = 0;
	m_Fresh = false;
	m_FreshResolved = false;
	m_FreshDepth = false;
	m_FreshTrace = false;
	m_ColorIdleFrames = 0;
	m_DepthIdleFrames = 0;
	m_ResolvedZero = false;
	m_ResolvedHasSsrPixels = false;
	m_Sleeping = false;
	m_WakeCountRead = -1;			// K5b form A: a new map or size counts again before it sleeps
	m_WakeZeroReads = 0;
	m_WakeDiscardBefore = tr.frameCount + 1;
	m_WakeSet = nullptr;			// it names the scene's depth and G-buffer ( Neon's review of K5b, 3 )
	m_WakeSetInputs[0] = m_WakeSetInputs[1] = NULL;
	memset( &m_LastConstants, 0, sizeof( m_LastConstants ) );
	m_ViewSize[0] = m_ViewSize[1] = 0;
}

/*
========================
SsrPass::MakeImagesAt
========================
*/
bool SsrPass::MakeImagesAt( int renderWidth, int renderHeight, bool needDepth, bool needResolved, bool needTrace, bool needColor )
{
	m_RenderSize[0] = renderWidth;
	m_RenderSize[1] = renderHeight;
	if( needColor && m_ColorSupported && !MakeColorImage() )
	{
		ReleaseImages();
		return false;
	}
	if( ( needResolved || needDepth || needTrace ) && !MakeResolvedImage() )
	{
		ReleaseImages();
		return false;
	}
	if( needDepth && !MakeDepthImage() )
	{
		ReleaseImages();
		return false;
	}
	if( needTrace && !MakeTraceImage() )
	{
		ReleaseImages();
		return false;
	}
	return true;
}

bool SsrPass::MakeColorImage()
{
	if( !m_ColorSupported )
	{
		return false;
	}
	if( m_Color )
	{
		return true;
	}
	nvrhi::TextureDesc desc;
	desc.dimension = nvrhi::TextureDimension::Texture2D;
	desc.isUAV = true;
	desc.initialState = nvrhi::ResourceStates::ShaderResource;
	desc.keepInitialState = true;

	// the chain's levels round up ( ceil ), the hardware's mips round down, and each level has one more column and row, a
	// copy of its last ( BuildColor ), so a filtered tap at the view's edge reads the edge and nothing past it: level 0 is
	// made at least 64 wider and higher than the view's half, a multiple of 2^5, so every hardware mip holds its level and
	// its border
	int colorSizes[SSR_COLOR_LEVELS][2];
	SsrColorSizes( m_RenderSize[0], m_RenderSize[1], colorSizes );
	const int colorAlign = 1 << ( SSR_COLOR_LEVELS - 1 );
	desc.width = ( colorSizes[0][0] + 64 + colorAlign - 1 ) & ~( colorAlign - 1 );
	desc.height = ( colorSizes[0][1] + 64 + colorAlign - 1 ) & ~( colorAlign - 1 );
	desc.mipLevels = SSR_COLOR_LEVELS;
	desc.format = nvrhi::Format::R11G11B10_FLOAT;
	desc.debugName = "_ssrColor";
	m_Color = m_Device->createTexture( desc );
	if( !m_Color )
	{
		common->Warning( "SsrPass: the device could not make _ssrColor ( %i x %i )", m_RenderSize[0], m_RenderSize[1] );
		return false;
	}
	m_ColorFrame = -1;
	m_ColorUnfogged = false;
	m_ColorLevels = 0;
	m_Fresh = true;
	m_ColorIdleFrames = 0;
	return true;
}

bool SsrPass::EnsureColorImages( nvrhi::ICommandList* commandList, int renderWidth, int renderHeight )
{
	if( !m_Valid || !m_ColorSupported || renderWidth < 2 || renderHeight < 2 )
	{
		return false;
	}
	if( m_RenderSize[0] > 0 && ( m_RenderSize[0] != renderWidth || m_RenderSize[1] != renderHeight ) )
	{
		ReleaseImages();
	}
	if( m_RenderSize[0] == 0 )
	{
		m_RenderSize[0] = renderWidth;
		m_RenderSize[1] = renderHeight;
	}
	if( !m_Color && !MakeColorImage() )
	{
		return false;
	}
	m_ColorIdleFrames = 0;
	if( m_Fresh && commandList != NULL )
	{
		commandList->clearTextureFloat( m_Color, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		m_Fresh = false;
	}
	return true;
}

bool SsrPass::MakeResolvedImage()
{
	if( m_Resolved )
	{
		return true;
	}
	nvrhi::TextureDesc desc;
	desc.dimension = nvrhi::TextureDimension::Texture2D;
	desc.isUAV = true;
	desc.initialState = nvrhi::ResourceStates::ShaderResource;
	desc.keepInitialState = true;
	desc.mipLevels = 1;
	desc.format = nvrhi::Format::RGBA16_FLOAT;
	desc.width = m_RenderSize[0];
	desc.height = m_RenderSize[1];
	desc.debugName = "_ssrResolved";
	m_Resolved = m_Device->createTexture( desc );
	if( !m_Resolved )
	{
		common->Warning( "SsrPass: the device could not make _ssrResolved ( %i x %i )", m_RenderSize[0], m_RenderSize[1] );
		return false;
	}
	m_FreshResolved = true;
	return true;
}

/*
========================
SsrPass::MakeDepthImage / SsrPass::MakeTraceImage

Split so PPR-only views with RT fallback can allocate half-res _ssrTrace without building the 7-mip _ssrDepth pyramid.
========================
*/
bool SsrPass::MakeDepthImage()
{
	if( m_Depth[0] && m_Depth[1] )
	{
		return true;
	}
	SetViewSizes( m_RenderSize[0], m_RenderSize[1] );

	static const char* depthNames[2] = { "_ssrDepth0", "_ssrDepth1" };
	for( int i = 0; i < 2; i++ )
	{
		if( m_Depth[i] )
		{
			continue;
		}
		nvrhi::TextureDesc desc;
		desc.dimension = nvrhi::TextureDimension::Texture2D;
		desc.isUAV = true;
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;

		desc.width = m_DepthSize[0][0];
		desc.height = m_DepthSize[0][1];
		desc.mipLevels = SSR_DEPTH_LEVELS;
		desc.format = nvrhi::Format::R32_FLOAT;
		desc.debugName = depthNames[i];
		m_Depth[i] = m_Device->createTexture( desc );
		if( !m_Depth[i] )
		{
			common->Warning( "SsrPass: the device could not make %s ( %i x %i )", depthNames[i], m_RenderSize[0], m_RenderSize[1] );
			m_Depth[0] = nullptr;
			m_Depth[1] = nullptr;
			return false;
		}
	}
	m_DepthIdx = 0;
	m_DepthFrame = -1;
	m_PrevDepthFrame = -1;
	m_FreshDepth = true;
	m_DepthIdleFrames = 0;
	return true;
}

bool SsrPass::MakeTraceImage()
{
	if( m_Trace )
	{
		return true;
	}
	nvrhi::TextureDesc desc;
	desc.dimension = nvrhi::TextureDimension::Texture2D;
	desc.isUAV = true;
	desc.initialState = nvrhi::ResourceStates::ShaderResource;
	desc.keepInitialState = true;
	desc.mipLevels = 1;
	desc.format = nvrhi::Format::RGBA16_FLOAT;
	desc.width = ( m_RenderSize[0] + 1 ) / 2;
	desc.height = ( m_RenderSize[1] + 1 ) / 2;
	desc.debugName = "_ssrTrace";
	m_Trace = m_Device->createTexture( desc );
	if( !m_Trace )
	{
		common->Warning( "SsrPass: the device could not make _ssrTrace ( %i x %i )", m_RenderSize[0], m_RenderSize[1] );
		return false;
	}
	m_FreshTrace = true;
	return true;
}

/*
========================
SsrPass::ReduceSet
========================
*/
nvrhi::BindingSetHandle SsrPass::ReduceSet( int pass, nvrhi::ITexture* source, int sourceMip, nvrhi::ITexture* dest, int destMip )
{
	for( int i = 0; i < m_NumSets; i++ )
	{
		const setKey_t& k = m_SetKeys[i];
		if( k.pass == pass && k.source == source && k.sourceMip == sourceMip && k.dest == dest && k.destMip == destMip )
		{
			return m_Sets[i];
		}
	}
	nvrhi::BindingSetDesc setDesc;
	setDesc.bindings =
	{
		nvrhi::BindingSetItem::PushConstants( 0, ( pass >= 4 ) ? sizeof( ssrDebugConstants_t ) : sizeof( ssrReduceConstants_t ) ),
		nvrhi::BindingSetItem::Texture_SRV( 0, source, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( sourceMip, 1, 0, 1 ) ),
		nvrhi::BindingSetItem::Texture_UAV( 0, dest, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( destMip, 1, 0, 1 ) )
	};
	nvrhi::BindingSetHandle set = m_Device->createBindingSet( setDesc, ( pass >= 4 ) ? m_DebugLayout : m_ReduceLayout );
	if( !set )
	{
		return nullptr;
	}
	// a full table starts again: the sets of one render size are few ( 7 + 6 + the debug's ), only a second frame source or
	// the debug views reach past them
	int index;
	if( m_NumSets < MAX_SETS )
	{
		index = m_NumSets++;
	}
	else
	{
		index = m_NextSet;
		m_NextSet = ( m_NextSet + 1 ) % MAX_SETS;
	}
	m_Sets[index] = set;
	m_SetKeys[index].pass = pass;
	m_SetKeys[index].source = source;
	m_SetKeys[index].sourceMip = sourceMip;
	m_SetKeys[index].dest = dest;
	m_SetKeys[index].destMip = destMip;
	return set;
}

nvrhi::BindingSetHandle SsrPass::ReduceMultiSet( int uavCount, nvrhi::ITexture* source, int sourceMip, nvrhi::ITexture* dest, int baseDestMip )
{
	for( int i = 0; i < m_NumMultiSets; i++ )
	{
		const multiSetKey_t& k = m_MultiSetKeys[i];
		if( k.uavCount == uavCount && k.source == source && k.sourceMip == sourceMip && k.dest == dest && k.baseDestMip == baseDestMip )
		{
			return m_MultiSets[i];
		}
	}
	nvrhi::BindingSetDesc setDesc;
	setDesc.bindings =
	{
		nvrhi::BindingSetItem::PushConstants( 0, sizeof( ssrReduceConstants_t ) ),
		nvrhi::BindingSetItem::Texture_SRV( 0, source, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( sourceMip, 1, 0, 1 ) )
	};
	for( int u = 0; u < uavCount; u++ )
	{
		setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_UAV( u, dest, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( baseDestMip + u, 1, 0, 1 ) ) );
	}
	nvrhi::BindingSetHandle set = m_Device->createBindingSet( setDesc, m_ReduceMultiLayouts[uavCount - 2] );
	if( !set )
	{
		return nullptr;
	}
	int index;
	if( m_NumMultiSets < MAX_MULTI_SETS )
	{
		index = m_NumMultiSets++;
	}
	else
	{
		index = m_NextMultiSet;
		m_NextMultiSet = ( m_NextMultiSet + 1 ) % MAX_MULTI_SETS;
	}
	m_MultiSets[index] = set;
	m_MultiSetKeys[index].uavCount = uavCount;
	m_MultiSetKeys[index].source = source;
	m_MultiSetKeys[index].sourceMip = sourceMip;
	m_MultiSetKeys[index].dest = dest;
	m_MultiSetKeys[index].baseDestMip = baseDestMip;
	return set;
}

/*
========================
SsrPass::BuildDepth

One dispatch a level, in the view's own pixels ( the view's top-left in the render-size images is its pixel 0, as the
forward's light tiles count, rpForwardView ): level 1 from hiZ's mip 0 inside the view ( the far plane beyond it and in the
padding ), each level after it from the one before. NVRHI puts the barrier between a level's writes and the next level's
reads ( one mip a binding, each tracked apart ). The images' first use clears them whole
========================
*/
void SsrPass::GetColorInfo( int outViewport[4], int outTexSize[2] ) const
{
	memcpy( outViewport, m_ColorViewport, sizeof( m_ColorViewport ) );
	if( m_Color )
	{
		const nvrhi::TextureDesc& desc = m_Color->getDesc();
		outTexSize[0] = ( int )desc.width;
		outTexSize[1] = ( int )desc.height;
	}
	else
	{
		outTexSize[0] = 0;
		outTexSize[1] = 0;
	}
}

void SsrPass::ClearFreshImages( nvrhi::ICommandList* commandList )
{
	if( m_Fresh )
	{
		if( m_Color )
		{
			commandList->clearTextureFloat( m_Color, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		}
		m_Fresh = false;
	}
	if( m_FreshResolved )
	{
		if( m_Resolved )
		{
			commandList->clearTextureFloat( m_Resolved, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		}
		m_FreshResolved = false;
		m_ResolvedZero = true;
		m_ResolvedHasSsrPixels = false;
	}
	if( m_FreshDepth )
	{
		for( int i = 0; i < 2; i++ )
		{
			if( m_Depth[i] )
			{
				commandList->clearTextureFloat( m_Depth[i], nvrhi::AllSubresources, nvrhi::Color( DEPTH_CONVENTION_CLEAR ) );
			}
		}
		m_FreshDepth = false;
	}
	if( m_FreshTrace )
	{
		if( m_Trace )
		{
			commandList->clearTextureFloat( m_Trace, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		}
		m_FreshTrace = false;
	}
}

bool SsrPass::EnsureRtImages( nvrhi::ICommandList* commandList, nvrhi::ITexture* hiZ, const idScreenRect& viewport, bool needResolved, bool needTrace, bool needColor )
{
	if( !m_Valid || hiZ == NULL )
	{
		return false;
	}
	const nvrhi::TextureDesc& hiZDesc = hiZ->getDesc();
	const int vw = viewport.x2 - viewport.x1 + 1;
	const int vh = viewport.y2 - viewport.y1 + 1;
	if( vw < 2 || vh < 2 || viewport.x1 < 0 || viewport.y1 < 0 || viewport.x1 + vw > ( int )hiZDesc.width || viewport.y1 + vh > ( int )hiZDesc.height )
	{
		return false;
	}
	if( !MakeImages( hiZDesc.width, hiZDesc.height, false, needResolved, needTrace, needColor ) )
	{
		return false;
	}
	SetViewSizes( vw, vh );
	m_ViewOrigin[0] = viewport.x1;
	m_ViewOrigin[1] = viewport.y1;
	if( needColor && m_Color )
	{
		m_ColorIdleFrames = 0;
	}
	if( m_Fresh || m_FreshResolved || m_FreshDepth || m_FreshTrace )
	{
		ClearFreshImages( commandList );
	}
	return true;
}

bool SsrPass::BuildDepth( nvrhi::ICommandList* commandList, nvrhi::ITexture* hiZ, const idScreenRect& viewport, bool traced, bool needResolved, bool needTrace, int frameIndex, bool needColor )
{
	if( !traced )
	{
		return EnsureRtImages( commandList, hiZ, viewport, needResolved, needTrace, needColor );
	}
	if( !m_Valid || hiZ == NULL )
	{
		return false;
	}
	const nvrhi::TextureDesc& hiZDesc = hiZ->getDesc();
	if( !MakeImages( hiZDesc.width, hiZDesc.height, true, needResolved, needTrace, needColor ) )
	{
		return false;
	}
	const int vw = viewport.x2 - viewport.x1 + 1;
	const int vh = viewport.y2 - viewport.y1 + 1;
	if( vw < 2 || vh < 2 || viewport.x1 < 0 || viewport.y1 < 0 || viewport.x1 + vw > m_RenderSize[0] || viewport.y1 + vh > m_RenderSize[1] )
	{
		return false;
	}
	SetViewSizes( vw, vh );
	m_ViewOrigin[0] = viewport.x1;
	m_ViewOrigin[1] = viewport.y1;
	m_DepthIdleFrames = 0;
	if( needColor && m_Color )
	{
		m_ColorIdleFrames = 0;
	}

	commandList->beginMarker( "SSR_Depth" );
	ClearFreshImages( commandList );
	// K5b form A: asleep, the pyramid waits
	if( m_Sleeping )
	{
		commandList->endMarker();
		return true;
	}
	if( frameIndex >= 0 )
	{
		if( m_DepthFrame >= 0 && m_DepthFrame != frameIndex )
		{
			m_PrevDepthFrame = m_DepthFrame;
			m_DepthIdx = 1 - m_DepthIdx;
		}
		m_DepthFrame = frameIndex;
	}
	nvrhi::ITexture* curDepth = m_Depth[m_DepthIdx];
	if( r_ssrReduceFused.GetBool() )
	{
		// H6: 2-pass LDS SPD (levels 1..4 then levels 5..7)
		nvrhi::BindingSetHandle set0 = ReduceMultiSet( 4, hiZ, 0, curDepth, 0 );
		nvrhi::BindingSetHandle set1 = ReduceMultiSet( 3, curDepth, 3, curDepth, 4 );
		if( !set0 || !set1 )
		{
			commandList->endMarker();
			return false;
		}
		ssrReduceConstants_t constants;
		memset( &constants, 0, sizeof( constants ) );
		constants.srcSize[0] = vw;
		constants.srcSize[1] = vh;
		constants.srcSize[2] = vw;
		constants.srcSize[3] = vh;
		constants.dstSize[0] = m_DepthSize[0][0];
		constants.dstSize[1] = m_DepthSize[0][1];
		constants.origin[0] = viewport.x1;
		constants.origin[1] = viewport.y1;

		nvrhi::ComputeState state0;
		state0.pipeline = m_ReducePipelines[4];
		state0.bindings = { set0 };
		commandList->setComputeState( state0 );
		commandList->setPushConstants( &constants, sizeof( constants ) );
		commandList->dispatch( m_DepthSize[0][0] / 8, m_DepthSize[0][1] / 8, 1 );

		constants.srcSize[0] = m_DepthSize[3][0];
		constants.srcSize[1] = m_DepthSize[3][1];
		constants.dstSize[0] = m_DepthSize[4][0];
		constants.dstSize[1] = m_DepthSize[4][1];
		constants.origin[0] = 0;
		constants.origin[1] = 0;

		nvrhi::ComputeState state1;
		state1.pipeline = m_ReducePipelines[5];
		state1.bindings = { set1 };
		commandList->setComputeState( state1 );
		commandList->setPushConstants( &constants, sizeof( constants ) );
		commandList->dispatch( m_DepthSize[3][0] / 8, m_DepthSize[3][1] / 8, 1 );
	}
	else
	{
		for( int level = 0; level < SSR_DEPTH_LEVELS; level++ )
		{
			const int pass = ( level == 0 ) ? 0 : 1;
			nvrhi::BindingSetHandle set = ( level == 0 ) ? ReduceSet( 0, hiZ, 0, curDepth, 0 ) : ReduceSet( 1, curDepth, level - 1, curDepth, level );
			if( !set )
			{
				commandList->endMarker();
				return false;
			}
			ssrReduceConstants_t constants;
			memset( &constants, 0, sizeof( constants ) );
			constants.srcSize[0] = ( level == 0 ) ? vw : m_DepthSize[level - 1][0];
			constants.srcSize[1] = ( level == 0 ) ? vh : m_DepthSize[level - 1][1];
			constants.srcSize[2] = vw;
			constants.srcSize[3] = vh;
			constants.dstSize[0] = m_DepthSize[level][0];
			constants.dstSize[1] = m_DepthSize[level][1];
			constants.origin[0] = ( level == 0 ) ? viewport.x1 : 0;
			constants.origin[1] = ( level == 0 ) ? viewport.y1 : 0;

			nvrhi::ComputeState state;
			state.pipeline = m_ReducePipelines[pass];
			state.bindings = { set };
			commandList->setComputeState( state );
			commandList->setPushConstants( &constants, sizeof( constants ) );
			commandList->dispatch( ( constants.dstSize[0] + 7 ) / 8, ( constants.dstSize[1] + 7 ) / 8, 1 );
		}
	}
	commandList->endMarker();
	return true;
}

/*
========================
SsrPass::BuildColor

The chain from the frame, in the view's pixels as the pyramid: level 0 the scrubbed, capped mean of each 2 x 2 of the view's
pixels inside it; each level after it the mean of its children weighted by the view's pixels each covers. The view is the
one BuildDepth took this frame; a frame of another size than the images makes nothing
========================
*/
// TRACK K ( bloodcost ): one level of the chain ( BuildColor's loop body as it was ): level 0 from the frame, each level
// after it from the one above; viewWidth, viewHeight the view the chain is made for, origin its top-left ( level 0 only )
bool SsrPass::ColorLevel( nvrhi::ICommandList* commandList, nvrhi::ITexture* frame, int level, int viewWidth, int viewHeight, int originX, int originY )
{
	const int pass = ( level == 0 ) ? 2 : 3;
	nvrhi::BindingSetHandle set = ( level == 0 ) ? ReduceSet( 2, frame, 0, m_Color, 0 ) : ReduceSet( 3, m_Color, level - 1, m_Color, level );
	if( !set )
	{
		return false;
	}
	ssrReduceConstants_t constants;
	memset( &constants, 0, sizeof( constants ) );
	constants.srcSize[0] = ( level == 0 ) ? viewWidth : m_ColorSize[level - 1][0];
	constants.srcSize[1] = ( level == 0 ) ? viewHeight : m_ColorSize[level - 1][1];
	constants.srcSize[2] = viewWidth;
	constants.srcSize[3] = viewHeight;
	constants.dstSize[0] = m_ColorSize[level][0];
	constants.dstSize[1] = m_ColorSize[level][1];
	constants.dstSize[2] = level;
	constants.origin[0] = ( level == 0 ) ? originX : 0;
	constants.origin[1] = ( level == 0 ) ? originY : 0;
	constants.ceiling = SSR_COLOR_CEILING;
	constants.testScrub = r_ssrTestScrub.GetBool() ? 1.0f : 0.0f;

	nvrhi::ComputeState state;
	state.pipeline = m_ReducePipelines[pass];
	state.bindings = { set };
	commandList->setComputeState( state );
	commandList->setPushConstants( &constants, sizeof( constants ) );
	// the level and its border column and row ( the shader writes them as copies of the last ones )
	commandList->dispatch( ( constants.dstSize[0] + 1 + 7 ) / 8, ( constants.dstSize[1] + 1 + 7 ) / 8, 1 );
	return true;
}

bool SsrPass::BuildColor( nvrhi::ICommandList* commandList, nvrhi::ITexture* frame, int frameIndex, int levels, bool unfogged )
{
	m_ColorFrame = -1;
	m_ColorUnfogged = false;
	m_ColorLevels = 0;		// TRACK K ( bloodcost )
	if( !m_Valid || frame == NULL )
	{
		return false;
	}
	const nvrhi::TextureDesc& frameDesc = frame->getDesc();
	if( ( int )frameDesc.width != m_RenderSize[0] || ( int )frameDesc.height != m_RenderSize[1] )
	{
		return false;
	}
	if( !m_Color && !EnsureColorImages( commandList, m_RenderSize[0], m_RenderSize[1] ) )
	{
		return false;
	}
	m_ColorIdleFrames = 0;
	if( m_Fresh )
	{
		commandList->clearTextureFloat( m_Color, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		m_Fresh = false;
	}

	SsrColorSizes( m_ViewSize[0], m_ViewSize[1], m_ColorSize );

	// ---- TRACK K ( bloodcost ): levels 0 .. levels - 1 now; a view whose only reader is the blood stage, which reads level 0
	// alone, leaves the rest owed ( CompleteColor ), so a frame of such views makes one dispatch, not six ----
	levels = idMath::ClampInt( 1, SSR_COLOR_LEVELS, levels );
	commandList->beginMarker( "SSR_Color" );
	if( r_ssrReduceFused.GetBool() && levels == SSR_COLOR_LEVELS )
	{
		// M4: 2-pass LDS SPD (levels 0..3 then levels 4..5), interior tiles write edge+1 border duplicates
		nvrhi::BindingSetHandle set0 = ReduceMultiSet( 4, frame, 0, m_Color, 0 );
		nvrhi::BindingSetHandle set1 = ReduceMultiSet( 2, m_Color, 3, m_Color, 4 );
		if( !set0 || !set1 )
		{
			commandList->endMarker();
			return false;
		}
		ssrReduceConstants_t constants;
		memset( &constants, 0, sizeof( constants ) );
		constants.srcSize[0] = m_ViewSize[0];
		constants.srcSize[1] = m_ViewSize[1];
		constants.srcSize[2] = m_ViewSize[0];
		constants.srcSize[3] = m_ViewSize[1];
		constants.dstSize[0] = m_ColorSize[0][0];
		constants.dstSize[1] = m_ColorSize[0][1];
		constants.origin[0] = m_ViewOrigin[0];
		constants.origin[1] = m_ViewOrigin[1];
		constants.ceiling = SSR_COLOR_CEILING;
		constants.testScrub = r_ssrTestScrub.GetBool() ? 1.0f : 0.0f;

		nvrhi::ComputeState state0;
		state0.pipeline = m_ReducePipelines[6];
		state0.bindings = { set0 };
		commandList->setComputeState( state0 );
		commandList->setPushConstants( &constants, sizeof( constants ) );
		commandList->dispatch( ( m_ColorSize[0][0] + 7 ) / 8, ( m_ColorSize[0][1] + 7 ) / 8, 1 );

		constants.srcSize[0] = m_ColorSize[3][0];
		constants.srcSize[1] = m_ColorSize[3][1];
		constants.dstSize[0] = m_ColorSize[4][0];
		constants.dstSize[1] = m_ColorSize[4][1];
		constants.origin[0] = 0;
		constants.origin[1] = 0;

		nvrhi::ComputeState state1;
		state1.pipeline = m_ReducePipelines[7];
		state1.bindings = { set1 };
		commandList->setComputeState( state1 );
		commandList->setPushConstants( &constants, sizeof( constants ) );
		commandList->dispatch( ( m_ColorSize[4][0] + 7 ) / 8, ( m_ColorSize[4][1] + 7 ) / 8, 1 );
	}
	else
	{
		for( int level = 0; level < levels; level++ )
		{
			if( !ColorLevel( commandList, frame, level, m_ViewSize[0], m_ViewSize[1], m_ViewOrigin[0], m_ViewOrigin[1] ) )
			{
				commandList->endMarker();
				return false;
			}
		}
	}
	commandList->endMarker();
	m_ColorLevels = levels;
	// ---- TRACK K end ----
	m_ColorFrame = frameIndex;
	m_ColorUnfogged = unfogged;
	m_ColorViewport[0] = m_ViewOrigin[0];
	m_ColorViewport[1] = m_ViewOrigin[1];
	m_ColorViewport[2] = m_ViewSize[0];
	m_ColorViewport[3] = m_ViewSize[1];
	return true;
}

/*
========================
SsrPass::CompleteColor

TRACK K ( bloodcost ): the levels BuildColor left owed, from the image's level 0 and the sizes the chain was made at
( m_ColorSize, the view in m_ColorViewport ): the same dispatches with the same constants on the same level 0, so the same
texels as a whole BuildColor; they run later, in the frame that first reads them ( the trace )
========================
*/
void SsrPass::CompleteColor( nvrhi::ICommandList* commandList )
{
	if( !m_Valid || !m_Color || m_ColorFrame < 0 || m_ColorLevels <= 0 || m_ColorLevels >= SSR_COLOR_LEVELS )
	{
		return;
	}
	m_ColorIdleFrames = 0;
	commandList->beginMarker( "SSR_ColorOwed" );
	for( int level = m_ColorLevels; level < SSR_COLOR_LEVELS; level++ )
	{
		if( !ColorLevel( commandList, NULL, level, m_ColorViewport[2], m_ColorViewport[3], 0, 0 ) )
		{
			m_ColorFrame = -1;		// a chain with a level missing is no chain
			break;
		}
	}
	commandList->endMarker();
	m_ColorLevels = SSR_COLOR_LEVELS;
}

bool SsrPass::ReduceFusedEnabled() const
{
	return r_ssrReduceFused.GetBool();
}

bool SsrPass::CanBuildColorFusedMsaa( int sampleCount ) const
{
	const int msIndex = ( sampleCount == 2 ) ? 0 : ( ( sampleCount == 4 ) ? 1 : ( ( sampleCount == 8 ) ? 2 : -1 ) );
	return m_Valid && m_CaptureFusedPipeline != NULL && m_DummyPprPrev != NULL && m_Color != NULL && msIndex >= 0 && m_CaptureFusedMsPipelines[msIndex] != NULL;
}

bool SsrPass::CanFuseColor( nvrhi::ITexture* frame, const idScreenRect& viewport ) const
{
	if( !m_Valid || m_Color == nullptr || frame == nullptr )
	{
		return false;
	}
	const nvrhi::TextureDesc& frameDesc = frame->getDesc();
	if( ( int )frameDesc.width != m_RenderSize[0] || ( int )frameDesc.height != m_RenderSize[1] )
	{
		return false;
	}
	const int vw = viewport.x2 - viewport.x1 + 1;
	const int vh = viewport.y2 - viewport.y1 + 1;
	return viewport.x1 == m_ViewOrigin[0] && viewport.y1 == m_ViewOrigin[1]
		   && vw == m_ViewSize[0] && vh == m_ViewSize[1];
}

bool SsrPass::FinishFusedColor( nvrhi::ICommandList* commandList, int frameIndex, bool unfogged )
{
	m_ColorFrame = -1;
	m_ColorUnfogged = false;
	m_ColorLevels = 0;
	if( !m_Valid || !m_Color )
	{
		return false;
	}
	m_ColorIdleFrames = 0;
	SsrColorSizes( m_ViewSize[0], m_ViewSize[1], m_ColorSize );
	nvrhi::BindingSetHandle set1 = ReduceMultiSet( 2, m_Color, 3, m_Color, 4 );
	if( !set1 )
	{
		return false;
	}

	commandList->beginMarker( "SSR_ColorFinish" );
	ssrReduceConstants_t constants;
	memset( &constants, 0, sizeof( constants ) );
	constants.srcSize[0] = m_ColorSize[3][0];
	constants.srcSize[1] = m_ColorSize[3][1];
	constants.srcSize[2] = m_ViewSize[0];
	constants.srcSize[3] = m_ViewSize[1];
	constants.dstSize[0] = m_ColorSize[4][0];
	constants.dstSize[1] = m_ColorSize[4][1];
	constants.origin[0] = 0;
	constants.origin[1] = 0;
	constants.ceiling = SSR_COLOR_CEILING;
	constants.testScrub = 0.0f;

	nvrhi::ComputeState state1;
	state1.pipeline = m_ReducePipelines[7];
	state1.bindings = { set1 };
	commandList->setComputeState( state1 );
	commandList->setPushConstants( &constants, sizeof( constants ) );
	commandList->dispatch( ( m_ColorSize[4][0] + 7 ) / 8, ( m_ColorSize[4][1] + 7 ) / 8, 1 );
	commandList->endMarker();

	m_ColorLevels = SSR_COLOR_LEVELS;
	m_ColorFrame = frameIndex;
	m_ColorUnfogged = unfogged;
	m_ColorViewport[0] = m_ViewOrigin[0];
	m_ColorViewport[1] = m_ViewOrigin[1];
	m_ColorViewport[2] = m_ViewSize[0];
	m_ColorViewport[3] = m_ViewSize[1];
	return true;
}

void SsrPass::ClearCaptureFusedCache()
{
	for( int i = 0; i < CAPTURE_FUSED_SLOTS; i++ )
	{
		m_CaptureFusedSets[i] = nullptr;
	}
	memset( m_CaptureFusedKeys, 0, sizeof( m_CaptureFusedKeys ) );
	m_CaptureFusedNextSlot = 0;
}

bool SsrPass::BuildColorFused( nvrhi::ICommandList* commandList, nvrhi::ITexture* frame, nvrhi::ITexture* depth0, nvrhi::ITexture* skyMask, nvrhi::IBuffer* fogParmsBuf, nvrhi::ITexture* fogIntegrated, nvrhi::ISampler* fogSampler, nvrhi::ITexture* pprPrev, int frameIndex, bool unfog )
{
	if( !m_Valid || !m_CaptureFusedPipeline || !m_DummyPprPrev || frame == NULL || depth0 == NULL || fogParmsBuf == NULL || fogSampler == NULL )
	{
		return false;
	}
	const nvrhi::TextureDesc& frameDesc = frame->getDesc();
	if( ( int )frameDesc.width != m_RenderSize[0] || ( int )frameDesc.height != m_RenderSize[1] )
	{
		return false;
	}
	if( !m_Color && !EnsureColorImages( commandList, m_RenderSize[0], m_RenderSize[1] ) )
	{
		return false;
	}
	m_ColorIdleFrames = 0;
	const int msIndex = ( frameDesc.sampleCount == 2 ) ? 0 : ( ( frameDesc.sampleCount == 4 ) ? 1 : ( ( frameDesc.sampleCount == 8 ) ? 2 : -1 ) );
	nvrhi::IComputePipeline* capturePipeline = ( frameDesc.sampleCount <= 1 ) ? m_CaptureFusedPipeline.Get() : ( ( msIndex >= 0 ) ? m_CaptureFusedMsPipelines[msIndex].Get() : NULL );
	if( capturePipeline == NULL )
	{
		return false;
	}
	nvrhi::ITexture* skyTex = ( skyMask != NULL ) ? skyMask : ( nvrhi::ITexture* )globalImages->blackImage->GetTextureHandle().Get();
	nvrhi::ITexture* fogTex = ( fogIntegrated != NULL ) ? fogIntegrated : backEnd.froxelDummyVolume.Get();
	nvrhi::ITexture* pprTex = ( pprPrev != NULL ) ? pprPrev : m_DummyPprPrev.Get();
	if( skyTex == NULL || fogTex == NULL || pprTex == NULL )
	{
		return false;
	}

	m_ColorFrame = -1;
	m_ColorUnfogged = false;
	m_ColorLevels = 0;
	SsrColorSizes( m_ViewSize[0], m_ViewSize[1], m_ColorSize );

	void* keys[7] = { frame, depth0, skyTex, fogParmsBuf, fogTex, pprTex, m_Color.Get() };
	int setIdx = -1;
	for( int i = 0; i < CAPTURE_FUSED_SLOTS; i++ )
	{
		if( m_CaptureFusedSets[i] && memcmp( m_CaptureFusedKeys[i], keys, sizeof( keys ) ) == 0 )
		{
			setIdx = i;
			break;
		}
	}
	if( setIdx < 0 )
	{
		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings =
		{
			nvrhi::BindingSetItem::PushConstants( 0, sizeof( ssrReduceConstants_t ) ),
			nvrhi::BindingSetItem::ConstantBuffer( 1, fogParmsBuf ),
			nvrhi::BindingSetItem::Texture_SRV( 0, frame ),
			nvrhi::BindingSetItem::Texture_SRV( 1, depth0, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 2, skyTex ),
			nvrhi::BindingSetItem::Texture_SRV( 15, fogTex ),
			nvrhi::BindingSetItem::Sampler( 5, fogSampler ),
			nvrhi::BindingSetItem::Texture_UAV( 0, m_Color, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_UAV( 1, m_Color, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 1, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_UAV( 2, m_Color, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 2, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_UAV( 3, m_Color, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 3, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_UAV( 4, pprTex )
		};
		nvrhi::BindingSetHandle newSet = m_Device->createBindingSet( setDesc, m_CaptureFusedLayout );
		if( !newSet )
		{
			return false;
		}
		setIdx = m_CaptureFusedNextSlot;
		m_CaptureFusedNextSlot = ( m_CaptureFusedNextSlot + 1 ) % CAPTURE_FUSED_SLOTS;
		m_CaptureFusedSets[setIdx] = newSet;
		memcpy( m_CaptureFusedKeys[setIdx], keys, sizeof( keys ) );
	}
	nvrhi::BindingSetHandle set1 = ReduceMultiSet( 2, m_Color, 3, m_Color, 4 );
	if( !set1 )
	{
		return false;
	}

	commandList->beginMarker( "SSR_ColorCaptureFused" );
	if( m_Fresh )
	{
		commandList->clearTextureFloat( m_Color, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		m_Fresh = false;
	}
	ssrReduceConstants_t constants;
	memset( &constants, 0, sizeof( constants ) );
	constants.srcSize[0] = m_ViewSize[0];
	constants.srcSize[1] = m_ViewSize[1];
	constants.srcSize[2] = m_ViewSize[0];
	constants.srcSize[3] = m_ViewSize[1];
	constants.dstSize[0] = m_ColorSize[0][0];
	constants.dstSize[1] = m_ColorSize[0][1];
	constants.origin[0] = m_ViewOrigin[0];
	constants.origin[1] = m_ViewOrigin[1];
	constants.origin[2] = ( pprPrev != NULL ? 1 : 0 ) | ( unfog ? 2 : 0 );
	constants.ceiling = SSR_COLOR_CEILING;
	constants.testScrub = r_ssrTestScrub.GetBool() ? 1.0f : 0.0f;

	nvrhi::ComputeState state0;
	state0.pipeline = capturePipeline;
	state0.bindings = { m_CaptureFusedSets[setIdx] };
	commandList->setComputeState( state0 );
	commandList->setPushConstants( &constants, sizeof( constants ) );
	commandList->dispatch( ( m_ColorSize[0][0] + 7 ) / 8, ( m_ColorSize[0][1] + 7 ) / 8, 1 );

	constants.srcSize[0] = m_ColorSize[3][0];
	constants.srcSize[1] = m_ColorSize[3][1];
	constants.dstSize[0] = m_ColorSize[4][0];
	constants.dstSize[1] = m_ColorSize[4][1];
	constants.origin[0] = 0;
	constants.origin[1] = 0;
	constants.origin[2] = 0;

	nvrhi::ComputeState state1;
	state1.pipeline = m_ReducePipelines[7];
	state1.bindings = { set1 };
	commandList->setComputeState( state1 );
	commandList->setPushConstants( &constants, sizeof( constants ) );
	commandList->dispatch( ( m_ColorSize[4][0] + 7 ) / 8, ( m_ColorSize[4][1] + 7 ) / 8, 1 );
	commandList->endMarker();

	m_ColorLevels = SSR_COLOR_LEVELS;
	m_ColorFrame = frameIndex;
	m_ColorUnfogged = unfog;
	m_ColorViewport[0] = m_ViewOrigin[0];
	m_ColorViewport[1] = m_ViewOrigin[1];
	m_ColorViewport[2] = m_ViewSize[0];
	m_ColorViewport[3] = m_ViewSize[1];
	return true;
}

void SsrPass::ResetForLevelLoad()
{
	// WP-SFX5 (P0-8): clear external binding sets, raw input pointers, and temporal SSR history while keeping all compiled PSOs
	InvalidateColor();
	m_DepthFrame = -1;
	m_PrevDepthFrame = -1;
	ClearReduceSets();
	ClearCaptureFusedCache();
	ClearFogCache();
	for( int i = 0; i < 3; i++ )
	{
		m_TraceSets[i] = nullptr;
		m_TraceSetInputs[i][0] = NULL;
		m_TraceSetInputs[i][1] = NULL;
	}
	m_WakeSet = nullptr;
	m_WakeSetInputs[0] = NULL;
	m_WakeSetInputs[1] = NULL;
	for( int i = 0; i < 3; i++ )
	{
		m_WakeFrame[i] = -1;
	}
	m_WakeCountRead = -1;
	m_WakeZeroReads = 0;
	m_Sleeping = false;
	m_ResolvedZero = false;
	m_ResolvedHasSsrPixels = false;
}

void SsrPass::ClearFogCache()
{
	ClearCaptureFusedCache();
	for( int i = 0; i < TRACE_FOG_SLOTS; i++ )
	{
		m_TraceFogSets[i] = nullptr;
	}
	memset( m_TraceFogSetInputs, 0, sizeof( m_TraceFogSetInputs ) );
	m_TraceFogNextSlot = 0;
}

/*
========================
SsrPass::TraceAndResolve

TRACK K ( WP-K5 ): the trace over half the view's pixels, then the resolve over all of them ( ssr_trace.cs.hlsl ). The view is
the one BuildDepth took this frame; the chain is last frame's ( the caller asks ColorValidFor first ). NVRHI puts the barriers
between the trace's writes and the resolve's reads, and between the resolve's writes and the forward pass's reads
========================
*/
void SsrPass::FillViewConstants( ssrTraceConstants_t& constants, int vw, int vh ) const
{
	constants.viewSize[0] = ( float )vw;
	constants.viewSize[1] = ( float )vh;
	constants.viewSize[2] = 1.0f / ( float )vw;
	constants.viewSize[3] = 1.0f / ( float )vh;
	constants.viewOrigin[0] = m_ViewOrigin[0];
	constants.viewOrigin[1] = m_ViewOrigin[1];
	constants.viewOrigin[2] = ( vw + 1 ) / 2;
	constants.viewOrigin[3] = ( vh + 1 ) / 2;
}

bool SsrPass::EnsureResolveSet( nvrhi::ITexture* hiZ, nvrhi::ITexture* normals )
{
	nvrhi::ITexture* inputs[2] = { hiZ, normals };
	if( !m_TraceSets[1] || m_TraceSetInputs[1][0] != hiZ || m_TraceSetInputs[1][1] != normals )
	{
		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, m_TraceConstants ),
			nvrhi::BindingSetItem::Texture_SRV( 0, hiZ, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 2, normals ),
			nvrhi::BindingSetItem::Texture_SRV( 4, m_Trace ),
			nvrhi::BindingSetItem::Texture_UAV( 0, m_Resolved )
		};
		m_TraceSets[1] = m_Device->createBindingSet( setDesc, m_TraceLayouts[1] );
		memcpy( m_TraceSetInputs[1], inputs, sizeof( inputs ) );
	}
	return m_TraceSets[1] != nullptr;
}

void SsrPass::WriteTraceConstantsAndFog( nvrhi::ICommandList* commandList, const ssrTraceConstants_t& constants, const froxelFogParms_t* fogParms )
{
	m_LastConstants = constants;
	commandList->writeBuffer( m_TraceConstants, &constants, sizeof( constants ) );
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
}

bool SsrPass::TraceAndResolve( nvrhi::ICommandList* commandList, ssrTraceConstants_t& constants, nvrhi::ITexture* hiZ, nvrhi::ITexture* normals, nvrhi::ITexture* fogVolume, nvrhi::ITexture* fogResolved, const froxelFogParms_t* fogParms )
{
	return TraceOnly( commandList, constants, hiZ, normals, fogVolume, fogResolved, fogParms );
}

bool SsrPass::TraceOnly( nvrhi::ICommandList* commandList, ssrTraceConstants_t& constants, nvrhi::ITexture* hiZ, nvrhi::ITexture* normals, nvrhi::ITexture* fogVolume, nvrhi::ITexture* fogResolved, const froxelFogParms_t* fogParms )
{
	nvrhi::ITexture* curDepth = m_Depth[m_DepthIdx];
	if( !m_Valid || curDepth == NULL || !m_Color || !m_Trace || !m_Resolved || !m_FogParms || hiZ == NULL || normals == NULL || fogVolume == NULL || fogResolved == NULL )
	{
		return false;
	}
	// TRACK K ( bloodcost ): the chain's owed levels ( a frame before whose views read its level 0 alone ), which the trace's
	// blur reads; then the chain is whole as before
	CompleteColor( commandList );
	if( m_ColorFrame < 0 )
	{
		return false;
	}
	const int vw = m_ViewSize[0];
	const int vh = m_ViewSize[1];
	if( vw < 2 || vh < 2 )
	{
		return false;
	}
	FillViewConstants( constants, vw, vh );
	// the chain's view is last frame's ( its own size; it counts its pixels from its top-left ); a level-L texel's centre lies
	// at the UV pixel / ( 2 x the image's width ) at every level, the image being a multiple of 2^5 wide and high
	const nvrhi::TextureDesc& colorDesc = m_Color->getDesc();
	constants.chain[0] = ( float )m_ColorViewport[2];
	constants.chain[1] = ( float )m_ColorViewport[3];
	constants.chain[2] = 1.0f / ( 2.0f * ( float )colorDesc.width );
	constants.chain[3] = 1.0f / ( 2.0f * ( float )colorDesc.height );
	constants.parms3[1] = SSR_DEPTH_LEVELS;
	constants.parms3[3] = SSR_COLOR_LEVELS - 1;

	nvrhi::ITexture* prevDepth = ( m_PrevDepthFrame >= 0 && m_PrevDepthFrame == m_DepthFrame - 1 && m_Depth[1 - m_DepthIdx] ) ? m_Depth[1 - m_DepthIdx].Get() : curDepth;
	nvrhi::IBindingSet* traceSet = NULL;
	for( int s = 0; s < TRACE_FOG_SLOTS; s++ )
	{
		if( m_TraceFogSets[s] && m_TraceFogSetInputs[s][0] == hiZ && m_TraceFogSetInputs[s][1] == normals && m_TraceFogSetInputs[s][2] == fogVolume && m_TraceFogSetInputs[s][3] == fogResolved && m_TraceFogSetInputs[s][4] == curDepth && m_TraceFogSetInputs[s][5] == prevDepth )
		{
			traceSet = m_TraceFogSets[s].Get();
			break;
		}
	}
	if( traceSet == NULL )
	{
		const int slot = m_TraceFogNextSlot;
		m_TraceFogNextSlot = ( m_TraceFogNextSlot + 1 ) % TRACE_FOG_SLOTS;
		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, m_TraceConstants ),
			nvrhi::BindingSetItem::ConstantBuffer( 1, m_FogParms ),
			nvrhi::BindingSetItem::Texture_SRV( 0, hiZ, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 1, curDepth ),
			nvrhi::BindingSetItem::Texture_SRV( 2, normals ),
			nvrhi::BindingSetItem::Texture_SRV( 3, m_Color ),
			nvrhi::BindingSetItem::Texture_SRV( 4, prevDepth ),
			nvrhi::BindingSetItem::Texture_SRV( 15, fogVolume ),
			nvrhi::BindingSetItem::Texture_SRV( 16, fogResolved ),
			nvrhi::BindingSetItem::Sampler( 0, m_LinearClamp ),
			nvrhi::BindingSetItem::Sampler( 5, m_LinearClamp ),
			nvrhi::BindingSetItem::Texture_UAV( 0, m_Trace )
		};
		m_TraceFogSets[slot] = m_Device->createBindingSet( setDesc, m_TraceLayouts[0] );
		m_TraceFogSetInputs[slot][0] = hiZ;
		m_TraceFogSetInputs[slot][1] = normals;
		m_TraceFogSetInputs[slot][2] = fogVolume;
		m_TraceFogSetInputs[slot][3] = fogResolved;
		m_TraceFogSetInputs[slot][4] = curDepth;
		m_TraceFogSetInputs[slot][5] = prevDepth;
		traceSet = m_TraceFogSets[slot].Get();
	}
	if( traceSet == NULL || !EnsureResolveSet( hiZ, normals ) )
	{
		return false;
	}

	WriteTraceConstantsAndFog( commandList, constants, fogParms );

	commandList->beginMarker( "SSR_Trace" );
	nvrhi::ComputeState state;
	state.pipeline = m_TracePipelines[r_ssrTestHitPosition.GetBool() ? 3 : 0];
	state.bindings = { traceSet };
	commandList->setComputeState( state );
	commandList->dispatch( ( constants.viewOrigin[2] + 7 ) / 8, ( constants.viewOrigin[3] + 7 ) / 8, 1 );
	commandList->endMarker();
	return true;
}

bool SsrPass::PrepareForRt( nvrhi::ICommandList* commandList, ssrTraceConstants_t& constants, nvrhi::ITexture* hiZ, nvrhi::ITexture* normals, const froxelFogParms_t* fogParms, bool forceRt, bool hasPprRt, bool isCheckerboard )
{
	if( !m_Valid || !m_Trace || !m_Resolved || !m_TraceConstants || !m_FogParms || hiZ == NULL || normals == NULL )
	{
		return false;
	}
	const int vw = m_ViewSize[0];
	const int vh = m_ViewSize[1];
	if( vw < 2 || vh < 2 )
	{
		return false;
	}
	FillViewConstants( constants, vw, vh );
	constants.parms3[2] = PackResolveFlags( forceRt, hasPprRt, isCheckerboard );
	if( !EnsureResolveSet( hiZ, normals ) )
	{
		return false;
	}
	WriteTraceConstantsAndFog( commandList, constants, fogParms );
	commandList->clearTextureFloat( m_Trace, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
	return true;
}

void SsrPass::SetResolveForceRt( nvrhi::ICommandList* commandList, bool forceRt, bool hasPprRt, bool isCheckerboard )
{
	if( !m_TraceConstants )
	{
		return;
	}
	const int desired = PackResolveFlags( forceRt, hasPprRt, isCheckerboard );
	if( m_LastConstants.parms3[2] == desired )
	{
		return;
	}
	m_LastConstants.parms3[2] = desired;
	commandList->writeBuffer( m_TraceConstants, &m_LastConstants, sizeof( m_LastConstants ) );
}

// the second half, timed apart ( MRB_SSR_RESOLVE ): the resolve of the trace TraceAndResolve recorded
bool SsrPass::Resolve( nvrhi::ICommandList* commandList )
{
	if( !m_TraceSets[1] )
	{
		return false;
	}
	commandList->beginMarker( "SSR_Resolve" );
	nvrhi::ComputeState state;
	state.pipeline = m_TracePipelines[1];
	m_ResolvedZero = false;
	m_ResolvedHasSsrPixels = true;
	state.bindings = { m_TraceSets[1] };
	commandList->setComputeState( state );
	commandList->dispatch( ( m_ViewSize[0] + 7 ) / 8, ( m_ViewSize[1] + 7 ) / 8, 1 );
	commandList->endMarker();
	return true;
}

/*
========================
SsrPass::DecideSleep / WakeTest

K5b, form A ( r_ssrIdleSkip ): a view sleeps while the last count of its smooth tagged pixels read back is 0; asleep, the
pyramid, the trace, the resolve and the chain wait and _ssrResolved holds 0 ( cleared once ), so the tagged draws show the
probe under the bounded weight, as in a view whose chain is not last frame's. The count is taken in every view that would
trace, asleep or not: one thread a half-size texel, its start pixel's roughness under the cutoff and not the sky ( the
trace's own first test ), summed a wave at a time and read back three frames later. A smooth pixel that appears wakes the
pass three frames later, and the chain it needs one frame after that
========================
*/
// review K-b ( Carbon 2 ): it falls asleep only after this many counts of 0 in a row, one TAA jitter cycle and more, so a thin
// smooth surface that the jitter puts on a traced pixel in some phases only does not wake and sleep in turn ( a pulse on a
// still camera ); it still wakes at the first count above 0
static const int SSR_SLEEP_AFTER_ZERO_READS = 8;

void SsrPass::DecideSleep( bool idleSkip )
{
	m_Sleeping = idleSkip && m_WakeCountRead == 0 && m_WakeZeroReads >= SSR_SLEEP_AFTER_ZERO_READS;
	if( !idleSkip && m_WakeCountRead >= 0 )
	{
		m_WakeCountRead = -1;
		m_WakeZeroReads = 0;
		m_WakeDiscardBefore = tr.frameCount + 1;
	}
}

bool SsrPass::WakeTest( nvrhi::ICommandList* commandList, ssrTraceConstants_t& constants, nvrhi::ITexture* hiZ, nvrhi::ITexture* normals, int frameIndex )
{
	if( !m_Valid || hiZ == NULL || normals == NULL || m_ViewSize[0] < 2 || m_ViewSize[1] < 2 || m_RenderSize[0] == 0 )
	{
		return false;
	}
	// the program, its layout and pipeline at the first wake test: nothing of form A exists while r_ssrIdleSkip is 0
	if( !m_WakePipeline )
	{
		if( m_WakeLayout )
		{
			return false;				// tried once and failed
		}
		const idList<shaderMacro_t> wakeMacros = { { "PASS", "4" } };
		m_WakeShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/ssr/ssr_trace", SHADER_STAGE_COMPUTE, "_twake", wakeMacros, true, LAYOUT_DRAW_VERT ) );
		nvrhi::BindingLayoutDesc wakeDesc;
		wakeDesc.visibility = nvrhi::ShaderType::Compute;
		wakeDesc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),		// _cszBuffer mip 0
			nvrhi::BindingLayoutItem::Texture_SRV( 2 ),		// _currentNormals
			nvrhi::BindingLayoutItem::RawBuffer_UAV( 0 )	// the count
		};
		m_WakeLayout = m_Device->createBindingLayout( wakeDesc );
		if( m_WakeShader && m_WakeLayout )
		{
			nvrhi::ComputePipelineDesc pipelineDesc;
			pipelineDesc.bindingLayouts = { m_WakeLayout };
			pipelineDesc.CS = m_WakeShader;
			m_WakePipeline = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
		}
		if( !m_WakePipeline )
		{
			common->Warning( "SsrPass: the reflections' wake test could not be made; r_ssrIdleSkip does nothing" );
			return false;
		}
	}
	if( !m_WakeCount )
	{
		nvrhi::BufferDesc desc;
		desc.byteSize = 4;
		desc.canHaveUAVs = true;
		desc.canHaveRawViews = true;
		desc.debugName = "SSR Wake Count";
		desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
		desc.keepInitialState = true;
		m_WakeCount = m_Device->createBuffer( desc );
		nvrhi::BufferDesc stagingDesc;
		stagingDesc.byteSize = 4;
		stagingDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
		stagingDesc.debugName = "SSR Wake Count Staging";
		stagingDesc.initialState = nvrhi::ResourceStates::CopyDest;
		stagingDesc.keepInitialState = true;
		for( int i = 0; i < 3; i++ )
		{
			m_WakeStaging[i] = m_Device->createBuffer( stagingDesc );
		}
		if( !m_WakeCount || !m_WakeStaging[0] || !m_WakeStaging[1] || !m_WakeStaging[2] )
		{
			m_WakeCount = nullptr;
			return false;
		}
	}
	const int slot = frameIndex % 3;
	if( m_WakeFrame[slot] >= 0 )
	{
		return false;					// its last copy is not read yet
	}
	if( !m_WakeSet || m_WakeSetInputs[0] != hiZ || m_WakeSetInputs[1] != normals )
	{
		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, m_TraceConstants ),
			nvrhi::BindingSetItem::Texture_SRV( 0, hiZ, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 2, normals ),
			nvrhi::BindingSetItem::RawBuffer_UAV( 0, m_WakeCount )
		};
		m_WakeSet = m_Device->createBindingSet( setDesc, m_WakeLayout );
		m_WakeSetInputs[0] = hiZ;
		m_WakeSetInputs[1] = normals;
		if( !m_WakeSet )
		{
			return false;
		}
	}
	const int vw = m_ViewSize[0];
	const int vh = m_ViewSize[1];
	constants.viewSize[0] = ( float )vw;
	constants.viewSize[1] = ( float )vh;
	constants.viewSize[2] = 1.0f / ( float )vw;
	constants.viewSize[3] = 1.0f / ( float )vh;
	constants.viewOrigin[0] = m_ViewOrigin[0];
	constants.viewOrigin[1] = m_ViewOrigin[1];
	constants.viewOrigin[2] = ( vw + 1 ) / 2;
	constants.viewOrigin[3] = ( vh + 1 ) / 2;
	commandList->writeBuffer( m_TraceConstants, &constants, sizeof( constants ) );
	commandList->beginMarker( "SSR_WakeTest" );
	commandList->clearBufferUInt( m_WakeCount, 0 );
	nvrhi::ComputeState state;
	state.pipeline = m_WakePipeline;
	state.bindings = { m_WakeSet };
	commandList->setComputeState( state );
	commandList->dispatch( ( constants.viewOrigin[2] + 7 ) / 8, ( constants.viewOrigin[3] + 7 ) / 8, 1 );
	commandList->copyBuffer( m_WakeStaging[slot], 0, m_WakeCount, 0, 4 );
	commandList->endMarker();
	m_WakeFrame[slot] = frameIndex;
	return true;
}

bool SsrPass::ResolvedIsZero() const
{
	return m_ResolvedZero;
}

bool SsrPass::ResolvedHasSsrPixels() const
{
	return m_ResolvedHasSsrPixels;
}

bool SsrPass::ClearResolved( nvrhi::ICommandList* commandList )
{
	if( !m_Resolved )
	{
		return false;
	}
	commandList->clearTextureFloat( m_Resolved, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
	memset( &m_LastConstants, 0, sizeof( m_LastConstants ) );
	m_ResolvedZero = true;
	m_ResolvedHasSsrPixels = false;
	return true;
}

/*
========================
SsrPass::DrawDebug

A picture at the render size, written at the view's own pixels ( the blit after it takes the viewport )
========================
*/
nvrhi::ITexture* SsrPass::EnsureDebugTexture()
{
	if( !m_Valid || m_RenderSize[0] <= 0 || m_RenderSize[1] <= 0 )
	{
		return NULL;
	}
	if( !m_Debug )
	{
		nvrhi::TextureDesc desc;
		desc.dimension = nvrhi::TextureDimension::Texture2D;
		desc.isUAV = true;
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		desc.width = m_RenderSize[0];
		desc.height = m_RenderSize[1];
		desc.format = nvrhi::Format::RGBA8_UNORM;
		desc.debugName = "_ssrDebug";
		m_Debug = m_Device->createTexture( desc );
	}
	return m_Debug.Get();
}

nvrhi::ITexture* SsrPass::DrawDebug( nvrhi::ICommandList* commandList, int mode, int level, nvrhi::ITexture* normals, nvrhi::ITexture* hiZ )
{
	if( mode == 0 )
	{
		return m_Debug.Get();
	}
	if( !m_Valid || mode < 1 || mode > 6 || ( mode == 2 && level > 0 && !m_Depth[m_DepthIdx] ) )
	{
		return NULL;
	}
	// made at the first debug picture of a render size ( MakeImages drops it with the others )
	if( !EnsureDebugTexture() )
	{
		return NULL;
	}
	// ---- TRACK K ( WP-K5 ): 4 the resolved reflection ( c / ( 1 + c ) ), 5 its coverage, 6 the half-size trace ----
	if( mode >= 4 )
	{
		if( !m_Trace || !m_Resolved || m_LastConstants.viewSize[0] <= 0.0f )
		{
			return NULL;
		}
		if( !m_TraceSets[2] )
		{
			nvrhi::BindingSetDesc setDesc;
			setDesc.bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 0, m_TraceConstants ),
				nvrhi::BindingSetItem::Texture_SRV( 4, m_Trace ),
				nvrhi::BindingSetItem::Texture_SRV( 5, m_Resolved ),
				nvrhi::BindingSetItem::Texture_UAV( 0, m_Debug )
			};
			m_TraceSets[2] = m_Device->createBindingSet( setDesc, m_TraceLayouts[2] );
			if( !m_TraceSets[2] )
			{
				return NULL;
			}
		}
		ssrTraceConstants_t constants = m_LastConstants;
		constants.parms3[2] = mode;
		commandList->writeBuffer( m_TraceConstants, &constants, sizeof( constants ) );
		commandList->beginMarker( "SSR_Debug" );
		nvrhi::ComputeState state;
		state.pipeline = m_TracePipelines[2];
		state.bindings = { m_TraceSets[2] };
		commandList->setComputeState( state );
		commandList->dispatch( ( m_ViewSize[0] + 7 ) / 8, ( m_ViewSize[1] + 7 ) / 8, 1 );
		commandList->endMarker();
		return m_Debug;
	}
	// ---- TRACK K end ----
	nvrhi::ITexture* source = NULL;
	int mip = 0;
	if( mode == 1 )
	{
		source = normals;
		level = 0;
	}
	else if( mode == 2 )
	{
		level = idMath::ClampInt( 0, SSR_DEPTH_LEVELS, level );
		source = ( level == 0 ) ? hiZ : m_Depth[m_DepthIdx].Get();
		mip = ( level == 0 ) ? 0 : level - 1;
	}
	else
	{
		level = idMath::ClampInt( 0, SSR_COLOR_LEVELS - 1, level );
		source = m_Color;
		mip = level;
	}
	if( source == NULL )
	{
		return NULL;
	}
	nvrhi::BindingSetHandle set = ReduceSet( 4 + mode, source, mip, m_Debug, 0 );
	if( !set )
	{
		return NULL;
	}
	ssrDebugConstants_t constants;
	constants.size[0] = m_ViewSize[0];
	constants.size[1] = m_ViewSize[1];
	constants.size[2] = level;
	constants.size[3] = 0;
	constants.origin[0] = m_ViewOrigin[0];
	constants.origin[1] = m_ViewOrigin[1];
	constants.origin[2] = 0;
	constants.origin[3] = 0;

	commandList->beginMarker( "SSR_Debug" );
	nvrhi::ComputeState state;
	state.pipeline = m_DebugPipelines[mode - 1];
	state.bindings = { set };
	commandList->setComputeState( state );
	commandList->setPushConstants( &constants, sizeof( constants ) );
	commandList->dispatch( ( m_ViewSize[0] + 7 ) / 8, ( m_ViewSize[1] + 7 ) / 8, 1 );
	commandList->endMarker();
	return m_Debug;
}

/*
========================
SsrPass::RequestCensus / CensusBegin / CensusSlot / CensusEnd
========================
*/
void SsrPass::RequestCensus( const char* fileName )
{
	s_CensusArmed = true;
	idStr::Copynz( s_CensusFile, ( fileName != NULL ) ? fileName : "", sizeof( s_CensusFile ) );
}

bool SsrPass::CensusArmed() const
{
	return s_CensusArmed && m_CensusFrame < 0;
}

/*
========================
SsrPass::CensusBegin

The counters ( four words a material slot: pixels, under the cutoff, over the bound, spare; 64 KiB ) and their staging
copy are made at the first census. Cleared here; NVRHI's barriers stay on ( a census is one frame, for a measurement )
========================
*/
bool SsrPass::CensusBegin( nvrhi::ICommandList* commandList )
{
	if( !m_CensusBuffer )
	{
		nvrhi::BufferDesc censusDesc;
		censusDesc.byteSize = SSR_CENSUS_SLOTS * 16;
		censusDesc.canHaveRawViews = true;
		censusDesc.canHaveUAVs = true;
		censusDesc.debugName = "SSR Census";
		censusDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
		censusDesc.keepInitialState = true;
		m_CensusBuffer = m_Device->createBuffer( censusDesc );

		nvrhi::BufferDesc stagingDesc;
		stagingDesc.byteSize = SSR_CENSUS_SLOTS * 16;
		stagingDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
		stagingDesc.debugName = "SSR Census Staging";
		stagingDesc.initialState = nvrhi::ResourceStates::CopyDest;
		stagingDesc.keepInitialState = true;
		m_CensusStaging = m_Device->createBuffer( stagingDesc );
		if( !m_CensusBuffer || !m_CensusStaging )
		{
			m_CensusBuffer = nullptr;
			m_CensusStaging = nullptr;
			s_CensusArmed = false;
			common->Printf( "ssrCensus: the counters could not be made\n" );
			return false;
		}
	}
	m_CensusMaterials.SetNum( 0 );
	commandList->clearBufferUInt( m_CensusBuffer, 0u );
	return true;
}

int SsrPass::CensusSlot( const idMaterial* material )
{
	int slot = m_CensusMaterials.FindIndex( material );
	if( slot < 0 )
	{
		if( m_CensusMaterials.Num() >= SSR_CENSUS_SLOTS - 1 )
		{
			// the last slot holds every material past the table's room ( named "more materials" in the table )
			if( m_CensusMaterials.Num() == SSR_CENSUS_SLOTS - 1 )
			{
				m_CensusMaterials.Append( NULL );
			}
			return SSR_CENSUS_SLOTS - 1;
		}
		slot = m_CensusMaterials.Append( material );
	}
	return slot;
}

void SsrPass::CensusEnd( nvrhi::ICommandList* commandList, int frameIndex )
{
	commandList->copyBuffer( m_CensusStaging, 0, m_CensusBuffer, 0, SSR_CENSUS_SLOTS * 16 );
	m_CensusPending = m_CensusMaterials;
	m_CensusFile = s_CensusFile;
	m_CensusFrame = frameIndex;
	s_CensusArmed = false;
}

/*
========================
SsrPass::RequestDump / DumpCopy
========================
*/
void SsrPass::RequestDump( const char* name )
{
	s_DumpArmed = true;
	idStr::Copynz( s_DumpName, name, sizeof( s_DumpName ) );
}

bool SsrPass::DumpArmed() const
{
	return s_DumpArmed && m_DumpFrame < 0;
}

void SsrPass::DumpCopy( nvrhi::ICommandList* commandList, nvrhi::ITexture* normals, nvrhi::ITexture* hiZ, nvrhi::ITexture* frame, int frameIndex )
{
	s_DumpArmed = false;
	m_DumpName = s_DumpName;
	m_DumpItems.SetNum( 0 );
	if( !m_Valid || !m_Depth[m_DepthIdx] || !m_Color )
	{
		common->Printf( "ssrDump: no reflection images to read\n" );
		return;
	}

	auto add = [&]( nvrhi::ITexture * texture, int mip, int width, int height, int bytesPerTexel, const char* format, const char* tag )
	{
		if( texture == NULL || width <= 0 || height <= 0 )
		{
			return;
		}
		nvrhi::TextureDesc desc;
		desc.dimension = nvrhi::TextureDimension::Texture2D;
		desc.width = width;
		desc.height = height;
		desc.mipLevels = 1;
		desc.format = texture->getDesc().format;
		desc.debugName = "_ssrDumpStaging";
		desc.initialState = nvrhi::ResourceStates::CopyDest;
		desc.keepInitialState = true;
		dumpItem_t item;
		item.staging = m_Device->createStagingTexture( desc, nvrhi::CpuAccessMode::Read );
		if( !item.staging )
		{
			return;
		}
		commandList->copyTexture( item.staging, nvrhi::TextureSlice().setWidth( width ).setHeight( height ), texture,
								  nvrhi::TextureSlice().setMipLevel( mip ).setWidth( width ).setHeight( height ) );
		item.tag = tag;
		item.width = width;
		item.height = height;
		item.bytesPerTexel = bytesPerTexel;
		item.format = format;
		m_DumpItems.Append( item );
	};

	// the render-size images whole ( the view's origin is in the file name's companion line, ssrDump prints it ); the pass's own at the view's sizes
	add( normals, 0, m_RenderSize[0], m_RenderSize[1], 8, "rgba16f", "normals" );
	add( hiZ, 0, m_RenderSize[0], m_RenderSize[1], 4, "r32f", "depth0" );
	for( int level = 0; level < SSR_DEPTH_LEVELS; level++ )
	{
		add( m_Depth[m_DepthIdx], level, m_DepthSize[level][0], m_DepthSize[level][1], 4, "r32f", va( "depth%i", level + 1 ) );
	}
	if( frame != NULL && ( int )frame->getDesc().width == m_RenderSize[0] && ( int )frame->getDesc().height == m_RenderSize[1] )
	{
		add( frame, 0, m_RenderSize[0], m_RenderSize[1], 8, "rgba16f", "frame" );
	}
	for( int level = 0; level < SSR_COLOR_LEVELS; level++ )
	{
		// the hardware's mip is at least the chain's level; the chain's own size is read
		add( m_Color, level, m_ColorSize[level][0], m_ColorSize[level][1], 4, "r11g11b10f", va( "color%i", level ) );
	}
	// TRACK K ( WP-K5 ): this frame's trace ( the view's half size ) and resolve ( the render size, the view at its origin )
	add( m_Trace, 0, ( m_ViewSize[0] + 1 ) / 2, ( m_ViewSize[1] + 1 ) / 2, 8, "rgba16f", "trace" );
	add( m_Resolved, 0, m_RenderSize[0], m_RenderSize[1], 8, "rgba16f", "resolved" );
	// the trace's constants and the render origin, as text, for the gates' arithmetic
	{
		idStr text;
		const float* f = ( const float* )&m_LastConstants;
		const int32_t* n = ( const int32_t* )&m_LastConstants;
		for( int i = 0; i < ( int )( sizeof( m_LastConstants ) / 4 ); i++ )
		{
			// the viewOrigin and parms3 lanes are integers ( words 56 .. 59 and 76 .. 79 )
			const bool integer = ( i >= 56 && i < 60 ) || ( i >= 76 && i < 80 );
			text += integer ? va( "%i\n", n[i] ) : va( "%.9g\n", f[i] );
		}
		text += va( "origin %.9g %.9g %.9g\n", m_RenderOrigin.x, m_RenderOrigin.y, m_RenderOrigin.z );
		fileSystem->WriteFile( va( "ssrdump/%s_constants.txt", m_DumpName.c_str() ), text.c_str(), text.Length(), "fs_savepath" );
	}
	m_DumpView[0] = m_ViewOrigin[0];
	m_DumpView[1] = m_ViewOrigin[1];
	m_DumpView[2] = m_ViewSize[0];
	m_DumpView[3] = m_ViewSize[1];
	m_DumpFrame = frameIndex;
}

/*
========================
SsrPass::Poll

Three frames after a copy its staging is read ( the frames in flight have retired by then ), as lutProbe reads its own
========================
*/
void SsrPass::Poll( int frameIndex )
{
	// K5b form A: the newest wake count that is three frames old; copies made before a reset are dropped unread ( Neon's
	// review of K5b, 2 and 3 )
	int newest = -1;
	for( int i = 0; i < 3; i++ )
	{
		if( m_WakeFrame[i] >= 0 && frameIndex - m_WakeFrame[i] >= 3 )
		{
			if( m_WakeFrame[i] > newest && m_WakeFrame[i] >= m_WakeDiscardBefore )
			{
				const uint32* count = ( const uint32* )m_Device->mapBuffer( m_WakeStaging[i], nvrhi::CpuAccessMode::Read );
				if( count != NULL )
				{
					m_WakeCountRead = ( int )Min( count[0], 0x7fffffffu );
					m_WakeZeroReads = ( m_WakeCountRead == 0 ) ? m_WakeZeroReads + 1 : 0;		// review K-b ( Carbon 2 )
					m_Device->unmapBuffer( m_WakeStaging[i] );
					newest = m_WakeFrame[i];
				}
			}
			m_WakeFrame[i] = -1;
		}
	}
	if( m_CensusFrame >= 0 && frameIndex - m_CensusFrame >= 3 )
	{
		m_CensusFrame = -1;
		const uint32* counts = ( const uint32* )m_Device->mapBuffer( m_CensusStaging, nvrhi::CpuAccessMode::Read );
		if( counts == NULL )
		{
			common->Printf( "ssrCensus: the counters could not be mapped\n" );
		}
		else
		{
			// the table, by pixels, largest first
			idList<int> order;
			uint64 totalPixels = 0, totalUnder = 0, totalOver = 0;
			for( int i = 0; i < m_CensusPending.Num(); i++ )
			{
				order.Append( i );
				totalPixels += counts[i * 4 + 0];
				totalUnder += counts[i * 4 + 1];
				totalOver += counts[i * 4 + 2];
			}
			for( int i = 1; i < order.Num(); i++ )
			{
				for( int j = i; j > 0 && counts[order[j] * 4] > counts[order[j - 1] * 4]; j-- )
				{
					SwapValues( order[j], order[j - 1] );
				}
			}
			idStr text;
			text += va( "ssrCensus: %i materials, %llu pixels drawn; under the cutoff 0.6: %.2f %%; weight over 0.9 in a channel: %.2f %%\n",
						m_CensusPending.Num(), ( unsigned long long )totalPixels,
						totalPixels ? 100.0 * ( double )totalUnder / ( double )totalPixels : 0.0,
						totalPixels ? 100.0 * ( double )totalOver / ( double )totalPixels : 0.0 );
			text += "ssrCensus: pixels\tunder_cutoff_%\tover_bound_%\tmaterial\n";
			for( int k = 0; k < order.Num(); k++ )
			{
				const int i = order[k];
				const uint32 n = counts[i * 4 + 0];
				if( n == 0 )
				{
					continue;
				}
				text += va( "ssrCensus: %u\t%.2f\t%.2f\t%s\n", n, 100.0 * counts[i * 4 + 1] / ( double )n, 100.0 * counts[i * 4 + 2] / ( double )n,
							m_CensusPending[i] != NULL ? m_CensusPending[i]->GetName() : "( more materials )" );
			}
			m_Device->unmapBuffer( m_CensusStaging );
			common->Printf( "%s", text.c_str() );
			if( m_CensusFile.Length() > 0 )
			{
				fileSystem->WriteFile( m_CensusFile.c_str(), text.c_str(), text.Length(), "fs_savepath" );
				common->Printf( "ssrCensus: wrote %s\n", m_CensusFile.c_str() );
			}
		}
		m_CensusPending.SetNum( 0 );
	}

	if( m_DumpFrame >= 0 && frameIndex - m_DumpFrame >= 3 )
	{
		m_DumpFrame = -1;
		for( int i = 0; i < m_DumpItems.Num(); i++ )
		{
			dumpItem_t& item = m_DumpItems[i];
			size_t rowPitch = 0;
			const byte* data = ( const byte* )m_Device->mapStagingTexture( item.staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch );
			if( data == NULL )
			{
				common->Printf( "ssrDump: %s could not be mapped\n", item.tag.c_str() );
				continue;
			}
			// a text line, then the rows packed: "SSRDUMP <width> <height> <format>\n"
			const idStr header = va( "SSRDUMP %i %i %s\n", item.width, item.height, item.format );
			const int rowBytes = item.width * item.bytesPerTexel;
			idTempArray<byte> out( header.Length() + rowBytes * item.height );
			memcpy( out.Ptr(), header.c_str(), header.Length() );
			for( int y = 0; y < item.height; y++ )
			{
				memcpy( out.Ptr() + header.Length() + y * rowBytes, data + y * rowPitch, rowBytes );
			}
			m_Device->unmapStagingTexture( item.staging );
			const idStr path = va( "ssrdump/%s_%s.raw", m_DumpName.c_str(), item.tag.c_str() );
			fileSystem->WriteFile( path.c_str(), out.Ptr(), out.Size(), "fs_savepath" );
		}
		common->Printf( "ssrDump: wrote %i images as ssrdump/%s_*.raw; the view at ( %i, %i ), %i x %i\n", m_DumpItems.Num(), m_DumpName.c_str(), m_DumpView[0], m_DumpView[1], m_DumpView[2], m_DumpView[3] );
		m_DumpItems.SetNum( 0 );
	}
}

/*
================================================================================================

The switches and the commands ( track K's names, plan row 322; the blood stage's r_useSSR and r_ssrMax* are not these )

================================================================================================
*/

idCVar r_ssr( "r_ssr", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "screen-space reflections ( the menu's Screen Reflections, archived since WP-K6 ): 1 traces them in a main view that shows a material with the keyword ssr ( its roughness in the G-buffer, the nearest-depth pyramid, the trace, the resolve, the forward's tap and the colour chain ); with none in view nothing is recorded. 0 = none: every material draws its probe reflection as before" );
idCVar r_ssrDebug( "r_ssrDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "screen-space reflections over the view, in a view that traces them: 1 the roughness the G-buffer wrote ( grey; green under the cutoff 0.6; dark blue for 1, an untagged material ), 2 the depth pyramid, 3 the colour chain, at r_ssrDebugLevel; 4 the resolved reflection, 5 its coverage, 6 the half-size trace", 0, 6 );
// ---- TRACK K ( WP-K5 ) ----
idCVar r_ssrRoughnessCutoff( "r_ssrRoughnessCutoff", "0.6", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "screen-space reflections: a pixel of a tagged material rougher than this keeps its probe reflection; a fade of 0.1 below it hands over ( the owner's floor, 0.6 )", 0.0f, 1.0f );
idCVar r_ssrTestHitPosition( "r_ssrTestHitPosition", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "developer, a gate of WP-K5: the trace writes each ray's hit position ( render-origin relative ) and confidence in place of its colour, for ssrDump; the picture is then wrong" );
idCVar r_ssrIdleSkip( "r_ssrIdleSkip", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "screen-space reflections, form A ( the idle skip ): 1 counts each tracing view's smooth tagged pixels and, once eight counts in a row read back three frames later are 0, lets the pyramid, the trace, the resolve and the colour chain wait ( the reflection then shows the probe for about four frames after a smooth pixel appears ); 0 = always on, as before" );
idCVar r_ssrTraceSteps( "r_ssrTraceSteps", "48", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "screen-space reflections: the most steps of one ray's march; a ray that runs out keeps the probe", 1, 256 );
// TRACK K ( WP-K6 ): the blood stage's strength ( defect 5 of the skill's list ), a look the owner compares. Review K-b, 4d:
// 0 ( the old curve ) by default; the owner ordered the stage "repaired and moved to the chain" ( K-15 ( a ) ), not a new strength
idCVar r_ssrBloodTone( "r_ssrBloodTone", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "the blood stage's reflection strength ( texgen reflect2 ): 0 the old curve ( sRGBToLinearRGB of the reflection, clamped at 1; the default ); 1 a non-metal's Fresnel ( Schlick roughness form, F0 0.04, at most 0.85 at grazing, the horizon fade ) on the linear reflection, as the forward shader weights any non-metal", 0, 1 );
// ---- TRACK K end ----
idCVar r_ssrTestScrub( "r_ssrTestScrub", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "developer, a gate of WP-K4: the colour chain's first reduction reads a NaN at pixel ( 0, 0 ), +Inf at ( 2, 0 ) and -1 at ( 4, 0 ) of the frame, which its scrub must turn into 0, the ceiling and 0" );
idCVar r_ssrTestColorOwed( "r_ssrTestColorOwed", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "developer, a gate of lane K bloodcost: every view makes the colour chain's level 0 alone, as a view whose only reader is the blood stage does, so each view that traces makes levels 1-5 itself from last frame's level 0 before it reads them ( CompleteColor ); the pictures are those of 0" );
idCVar r_ssrDebugLevel( "r_ssrDebugLevel", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "r_ssrDebug's level: the depth pyramid's pixel level 0 ( the depth ) to 7, the colour chain's 0 to 5", 0, 7 );

/*
========================
ssrDump / ssrCensus
========================
*/
CONSOLE_COMMAND_SHIP( ssrDump, "reads back the next frame's screen-space reflection inputs ( the G-buffer's normals and roughness, the depth, the pyramid's levels, the frame the chain was made from, the chain's levels ) to ssrdump/<name>_*.raw in the save path; needs r_ssr 1 and a material with the keyword ssr in view", NULL )
{
	if( !r_ssr.GetBool() )
	{
		common->Printf( "ssrDump: needs r_ssr 1 ( and a material with the keyword ssr in view )\n" );
		return;
	}
	SsrPass::RequestDump( args.Argc() > 1 ? args.Argv( 1 ) : "dump" );
}

CONSOLE_COMMAND_SHIP( ssrCensus, "the next main view's census, as if every opaque lit material had the keyword ssr: per material its G-buffer pixels, the share under the roughness cutoff 0.6 and the share whose probe weight passes 0.9 in a channel; printed, and written to the file named ( in the save path )", NULL )
{
	SsrPass::RequestCensus( args.Argc() > 1 ? args.Argv( 1 ) : NULL );
}

// ---- TRACK K ( K5b ): what the reflections hold on the graphics card ----
/*
========================
SsrPass::PrintImages

Each image the pass holds now, its size, levels, format and bytes ( every level counted ), and the sum; the census's two
buffers when made
========================
*/
static int64 SsrImageBytes( const nvrhi::TextureDesc& desc, int bytesPerTexel )
{
	int64 bytes = 0;
	for( uint32_t level = 0; level < desc.mipLevels; level++ )
	{
		bytes += int64( Max( 1u, desc.width >> level ) ) * int64( Max( 1u, desc.height >> level ) ) * bytesPerTexel;
	}
	return bytes;
}

// TRACK K ( WP-K6 ): the bytes PrintImages sums, for the HUD's SSR row
int64 SsrPass::HeldBytes() const
{
	const nvrhi::ITexture* images[6] = { m_Depth[0], m_Depth[1], m_Color, m_Debug, m_Trace, m_Resolved };
	const int bytesPerTexel[6] = { 4, 4, 4, 4, 8, 8 };
	int64 total = 0;
	for( int i = 0; i < 6; i++ )
	{
		if( images[i] != NULL )
		{
			total += SsrImageBytes( images[i]->getDesc(), bytesPerTexel[i] );
		}
	}
	if( m_CensusBuffer )
	{
		total += int64( m_CensusBuffer->getDesc().byteSize ) + ( m_CensusStaging ? int64( m_CensusStaging->getDesc().byteSize ) : 0 );
	}
	return total;
}

void SsrPass::PrintImages() const
{
	struct image_t
	{
		nvrhi::ITexture*	texture;
		int					bytesPerTexel;
	};
	const image_t images[6] = { { m_Depth[0], 4 }, { m_Depth[1], 4 }, { m_Color, 4 }, { m_Debug, 4 }, { m_Trace, 8 }, { m_Resolved, 8 } };
	int64 total = 0;
	int count = 0;
	for( int i = 0; i < 6; i++ )
	{
		if( images[i].texture == NULL )
		{
			continue;
		}
		const nvrhi::TextureDesc& desc = images[i].texture->getDesc();
		const int64 bytes = SsrImageBytes( desc, images[i].bytesPerTexel );
		common->Printf( "ssrImages: %-13s %5u x %5u, %u levels, %.2f MB\n", desc.debugName.c_str(), desc.width, desc.height, desc.mipLevels, bytes / ( 1024.0 * 1024.0 ) );
		total += bytes;
		count++;
	}
	if( m_CensusBuffer )
	{
		const int64 bytes = int64( m_CensusBuffer->getDesc().byteSize ) + ( m_CensusStaging ? int64( m_CensusStaging->getDesc().byteSize ) : 0 );
		common->Printf( "ssrImages: census buffers %.2f MB\n", bytes / ( 1024.0 * 1024.0 ) );
		total += bytes;
	}
	common->Printf( "ssrImages: %i images, %.2f MB held ( render size %i x %i )\n", count, total / ( 1024.0 * 1024.0 ), m_RenderSize[0], m_RenderSize[1] );
}

/*
========================
R_PrintDrmMemory

Linux: the engine's own graphics memory as the kernel's driver counts it ( /proc/self/fdinfo, the DRM client's drm-memory-*,
drm-total-* and drm-resident-* keys ), so a gate sees the pass's images go without trusting the pass's own book
========================
*/
#if defined( __linux__ )
#include <dirent.h>
static void R_PrintDrmMemory()
{
	DIR* dir = opendir( "/proc/self/fdinfo" );
	if( dir == NULL )
	{
		return;
	}
	idStrList seen;
	struct dirent* entry;
	while( ( entry = readdir( dir ) ) != NULL )
	{
		if( entry->d_name[0] == '.' )
		{
			continue;
		}
		FILE* f = fopen( va( "/proc/self/fdinfo/%s", entry->d_name ), "r" );
		if( f == NULL )
		{
			continue;
		}
		idStr client;
		idStr lines;
		char line[256];
		while( fgets( line, sizeof( line ), f ) != NULL )
		{
			if( idStr::Cmpn( line, "drm-client-id:", 14 ) == 0 )
			{
				client = line;
			}
			else if( idStr::Cmpn( line, "drm-memory-", 11 ) == 0 || idStr::Cmpn( line, "drm-total-", 10 ) == 0 || idStr::Cmpn( line, "drm-resident-", 13 ) == 0 )
			{
				lines += line;
			}
		}
		fclose( f );
		if( client.Length() == 0 || lines.Length() == 0 || seen.FindIndex( client ) >= 0 )
		{
			continue;
		}
		seen.Append( client );
		client.StripTrailingWhitespace();
		common->Printf( "ssrImages: the process's %s\n%s", client.c_str(), lines.c_str() );
	}
	closedir( dir );
}
#endif

CONSOLE_COMMAND_SHIP( ssrImages, "prints each image the screen-space reflections hold on the graphics card and their sum ( none: the pass is not made, or holds nothing ); on Linux also the engine's own graphics memory as the driver counts it", NULL )
{
	SsrPass::ImagesCommand();
}

/*
========================
SsrPass::ImagesCommand
========================
*/
void R_SsrLastFrameCounts( int counts[4] );		// TRACK K ( WP-K6 ): RenderBackend.cpp

void SsrPass::ImagesCommand()
{
	if( backEnd.ssrPass == NULL )
	{
		common->Printf( "ssrImages: no reflections' pass ( r_ssr %i ): 0 images, 0.00 MB held\n", r_ssr.GetInteger() );
	}
	else
	{
		backEnd.ssrPass->PrintImages();
	}
	// TRACK K ( WP-K6 ): the last frame's first copies of the screen into _currentRender and its blood stages
	int counts[4];
	R_SsrLastFrameCounts( counts );
	common->Printf( "ssrImages: last frame: scene copies %i, 3D views without one %i; blood stages with the chain %i, with the probe alone %i\n", counts[0], counts[1], counts[2], counts[3] );
#if defined( __linux__ )
	R_PrintDrmMemory();
#endif
}
// ---- TRACK K end ----
