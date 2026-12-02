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

// TRACK K ( WP-K4 ): what the reflections' trace reads ( SsrPass.h )

extern idCVar r_ssrTestScrub;

compile_time_assert( sizeof( ssrReduceConstants_t ) == 64 );

// the console's requests, kept apart from the pass so they arm it before it exists ( GL_StartFrame makes it for them )
bool	SsrPass::s_DumpArmed = false;
char	SsrPass::s_DumpName[SSR_REQUEST_NAME];
bool	SsrPass::s_CensusArmed = false;
char	SsrPass::s_CensusFile[SSR_REQUEST_NAME];
compile_time_assert( sizeof( ssrDebugConstants_t ) == 32 );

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
	, m_Fresh( false )
	, m_ColorSupported( false )
	, m_NumSets( 0 )
	, m_NextSet( 0 )
	, m_CensusFrame( -1 )
	, m_DumpFrame( -1 )
{
	m_RenderSize[0] = m_RenderSize[1] = 0;
	m_ViewSize[0] = m_ViewSize[1] = 0;
	m_ViewOrigin[0] = m_ViewOrigin[1] = 0;
	memset( m_ColorViewport, 0, sizeof( m_ColorViewport ) );
	memset( m_DumpView, 0, sizeof( m_DumpView ) );
	m_Fresh = false;
	memset( m_DepthSize, 0, sizeof( m_DepthSize ) );
	memset( m_ColorSize, 0, sizeof( m_ColorSize ) );
	memset( m_SetKeys, 0, sizeof( m_SetKeys ) );

	static const char* passSuffixes[4] = { "_depth0", "_depth", "_color0", "_color" };
	static const char* passValues[4] = { "0", "1", "2", "3" };
	for( int pass = 0; pass < 4; pass++ )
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

	for( int pass = 0; pass < 4; pass++ )
	{
		nvrhi::ComputePipelineDesc pipelineDesc;
		pipelineDesc.bindingLayouts = { m_ReduceLayout };
		pipelineDesc.CS = m_ReduceShaders[pass];
		m_ReducePipelines[pass] = m_Device->createComputePipeline( pipelineDesc );
		if( !m_ReducePipelines[pass] )
		{
			return;
		}
	}
	for( int mode = 0; mode < 3; mode++ )
	{
		nvrhi::ComputePipelineDesc pipelineDesc;
		pipelineDesc.bindingLayouts = { m_DebugLayout };
		pipelineDesc.CS = m_DebugShaders[mode];
		m_DebugPipelines[mode] = m_Device->createComputePipeline( pipelineDesc );
		if( !m_DebugPipelines[mode] )
		{
			return;
		}
	}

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
	return m_ColorFrame >= 0 && m_ColorFrame == frameIndex - 1 && m_RenderSize[0] == renderWidth && m_RenderSize[1] == renderHeight;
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

bool SsrPass::MakeImages( int renderWidth, int renderHeight )
{
	if( m_Depth && m_RenderSize[0] == renderWidth && m_RenderSize[1] == renderHeight )
	{
		return true;
	}
	m_Depth = nullptr;
	m_Color = nullptr;
	m_Debug = nullptr;
	for( int i = 0; i < MAX_SETS; i++ )
	{
		m_Sets[i] = nullptr;
	}
	m_NumSets = 0;
	m_NextSet = 0;
	m_ColorFrame = -1;
	m_RenderSize[0] = m_RenderSize[1] = 0;
	if( renderWidth < 2 || renderHeight < 2 )
	{
		return false;
	}

	// the capacity: the sizes of a view that fills the render-size images ( SetViewSizes gives each view its own, never more )
	SetViewSizes( renderWidth, renderHeight );

	nvrhi::TextureDesc desc;
	desc.dimension = nvrhi::TextureDimension::Texture2D;
	desc.isUAV = true;
	desc.initialState = nvrhi::ResourceStates::ShaderResource;
	desc.keepInitialState = true;

	desc.width = m_DepthSize[0][0];
	desc.height = m_DepthSize[0][1];
	desc.mipLevels = SSR_DEPTH_LEVELS;
	desc.format = nvrhi::Format::R32_FLOAT;
	desc.debugName = "_ssrDepth";
	m_Depth = m_Device->createTexture( desc );

	// the chain's levels round up ( ceil ), the hardware's mips round down, and each level has one more column and row, a
	// copy of its last ( BuildColor ), so a filtered tap at the view's edge reads the edge and nothing past it: level 0 is
	// made at least 64 wider and higher than the view's half, a multiple of 2^5, so every hardware mip holds its level and
	// its border
	int colorSizes[SSR_COLOR_LEVELS][2];
	SsrColorSizes( renderWidth, renderHeight, colorSizes );
	const int colorAlign = 1 << ( SSR_COLOR_LEVELS - 1 );
	desc.width = ( colorSizes[0][0] + 64 + colorAlign - 1 ) & ~( colorAlign - 1 );
	desc.height = ( colorSizes[0][1] + 64 + colorAlign - 1 ) & ~( colorAlign - 1 );
	desc.mipLevels = SSR_COLOR_LEVELS;
	desc.format = nvrhi::Format::R11G11B10_FLOAT;
	desc.debugName = "_ssrColor";
	m_Color = m_ColorSupported ? m_Device->createTexture( desc ) : nullptr;

	if( !m_Depth || ( m_ColorSupported && !m_Color ) )
	{
		common->Warning( "SsrPass: the device could not make the reflections' images ( %i x %i )", renderWidth, renderHeight );
		m_Depth = nullptr;
		m_Color = nullptr;
		m_Debug = nullptr;
		return false;
	}
	m_RenderSize[0] = renderWidth;
	m_RenderSize[1] = renderHeight;
	m_Fresh = true;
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

/*
========================
SsrPass::BuildDepth

One dispatch a level, in the view's own pixels ( the view's top-left in the render-size images is its pixel 0, as the
forward's light tiles count, rpForwardView ): level 1 from hiZ's mip 0 inside the view ( the far plane beyond it and in the
padding ), each level after it from the one before. NVRHI puts the barrier between a level's writes and the next level's
reads ( one mip a binding, each tracked apart ). The images' first use clears them whole
========================
*/
bool SsrPass::BuildDepth( nvrhi::ICommandList* commandList, nvrhi::ITexture* hiZ, const idScreenRect& viewport )
{
	if( !m_Valid || hiZ == NULL )
	{
		return false;
	}
	const nvrhi::TextureDesc& hiZDesc = hiZ->getDesc();
	if( !MakeImages( hiZDesc.width, hiZDesc.height ) )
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

	commandList->beginMarker( "SSR_Depth" );
	if( m_Fresh )
	{
		commandList->clearTextureFloat( m_Depth, nvrhi::AllSubresources, nvrhi::Color( DEPTH_CONVENTION_CLEAR ) );
		if( m_Color )
		{
			commandList->clearTextureFloat( m_Color, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		}
		m_Fresh = false;
	}
	for( int level = 0; level < SSR_DEPTH_LEVELS; level++ )
	{
		const int pass = ( level == 0 ) ? 0 : 1;
		nvrhi::BindingSetHandle set = ( level == 0 ) ? ReduceSet( 0, hiZ, 0, m_Depth, 0 ) : ReduceSet( 1, m_Depth, level - 1, m_Depth, level );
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
bool SsrPass::BuildColor( nvrhi::ICommandList* commandList, nvrhi::ITexture* frame, int frameIndex )
{
	m_ColorFrame = -1;
	if( !m_Valid || frame == NULL || !m_Color )
	{
		return false;
	}
	const nvrhi::TextureDesc& frameDesc = frame->getDesc();
	if( ( int )frameDesc.width != m_RenderSize[0] || ( int )frameDesc.height != m_RenderSize[1] )
	{
		return false;
	}

	SsrColorSizes( m_ViewSize[0], m_ViewSize[1], m_ColorSize );

	commandList->beginMarker( "SSR_Color" );
	for( int level = 0; level < SSR_COLOR_LEVELS; level++ )
	{
		const int pass = ( level == 0 ) ? 2 : 3;
		nvrhi::BindingSetHandle set = ( level == 0 ) ? ReduceSet( 2, frame, 0, m_Color, 0 ) : ReduceSet( 3, m_Color, level - 1, m_Color, level );
		if( !set )
		{
			commandList->endMarker();
			return false;
		}
		ssrReduceConstants_t constants;
		memset( &constants, 0, sizeof( constants ) );
		constants.srcSize[0] = ( level == 0 ) ? m_ViewSize[0] : m_ColorSize[level - 1][0];
		constants.srcSize[1] = ( level == 0 ) ? m_ViewSize[1] : m_ColorSize[level - 1][1];
		constants.srcSize[2] = m_ViewSize[0];
		constants.srcSize[3] = m_ViewSize[1];
		constants.dstSize[0] = m_ColorSize[level][0];
		constants.dstSize[1] = m_ColorSize[level][1];
		constants.dstSize[2] = level;
		constants.origin[0] = ( level == 0 ) ? m_ViewOrigin[0] : 0;
		constants.origin[1] = ( level == 0 ) ? m_ViewOrigin[1] : 0;
		constants.ceiling = SSR_COLOR_CEILING;
		constants.testScrub = r_ssrTestScrub.GetBool() ? 1.0f : 0.0f;

		nvrhi::ComputeState state;
		state.pipeline = m_ReducePipelines[pass];
		state.bindings = { set };
		commandList->setComputeState( state );
		commandList->setPushConstants( &constants, sizeof( constants ) );
		// the level and its border column and row ( the shader writes them as copies of the last ones )
		commandList->dispatch( ( constants.dstSize[0] + 1 + 7 ) / 8, ( constants.dstSize[1] + 1 + 7 ) / 8, 1 );
	}
	commandList->endMarker();
	m_ColorFrame = frameIndex;
	m_ColorViewport[0] = m_ViewOrigin[0];
	m_ColorViewport[1] = m_ViewOrigin[1];
	m_ColorViewport[2] = m_ViewSize[0];
	m_ColorViewport[3] = m_ViewSize[1];
	return true;
}

/*
========================
SsrPass::DrawDebug

A picture at the render size, written at the view's own pixels ( the blit after it takes the viewport )
========================
*/
nvrhi::ITexture* SsrPass::DrawDebug( nvrhi::ICommandList* commandList, int mode, int level, nvrhi::ITexture* normals, nvrhi::ITexture* hiZ )
{
	if( !m_Valid || !m_Depth || mode < 1 || mode > 3 )
	{
		return NULL;
	}
	// made at the first debug picture of a render size ( MakeImages drops it with the others )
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
		if( !m_Debug )
		{
			return NULL;
		}
	}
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
		source = ( level == 0 ) ? hiZ : m_Depth.Get();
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
	if( !m_Valid || !m_Depth || !m_Color )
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
		add( m_Depth, level, m_DepthSize[level][0], m_DepthSize[level][1], 4, "r32f", va( "depth%i", level + 1 ) );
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

idCVar r_ssr( "r_ssr", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "screen-space reflections: 1 makes what their trace reads ( a tagged material's roughness in the G-buffer, the nearest-depth pyramid, the colour chain ) in a main view that shows a material with the keyword ssr; with none in view nothing is recorded. 0 = none ( WP-K4; WP-K5 sets 1 by default )" );
idCVar r_ssrDebug( "r_ssrDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "screen-space reflections' inputs over the view, in a view that makes them: 1 the roughness the G-buffer wrote ( grey; green under the cutoff 0.6; dark blue for 1, an untagged material ), 2 the depth pyramid, 3 the colour chain, at r_ssrDebugLevel", 0, 3 );
idCVar r_ssrTestScrub( "r_ssrTestScrub", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "developer, a gate of WP-K4: the colour chain's first reduction reads a NaN at pixel ( 0, 0 ), +Inf at ( 2, 0 ) and -1 at ( 4, 0 ) of the frame, which its scrub must turn into 0, the ceiling and 0" );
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
