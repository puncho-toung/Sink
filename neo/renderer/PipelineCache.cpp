/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2022 Stephen Pridham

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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "renderer/RenderCommon.h"
#include "PipelineCache.h"
#include "sys/DeviceManager.h"
#include <atomic>

extern DeviceManager* deviceManager;

// WP-RR8 (T1.12): Monotonic renderer hitch counters (relaxed atomics, zero normal-frame overhead).
static std::atomic<uint64> g_hitchPipelineCompiles( 0 );
static std::atomic<uint64> g_hitchPipelineCompileUs( 0 );
static std::atomic<uint64> g_hitchVmaAllocs( 0 );
static std::atomic<uint64> g_hitchGpuTexAllocs( 0 );

void R_NotePipelineCompile( uint64 compileUs )
{
	g_hitchPipelineCompiles.fetch_add( 1, std::memory_order_relaxed );
	g_hitchPipelineCompileUs.fetch_add( compileUs, std::memory_order_relaxed );
}

void R_NoteVmaAlloc()
{
	g_hitchVmaAllocs.fetch_add( 1, std::memory_order_relaxed );
}

void R_NoteGpuTexAlloc()
{
	g_hitchGpuTexAllocs.fetch_add( 1, std::memory_order_relaxed );
}

void R_GetHitchCounters( renderHitchCounters_t& out )
{
	out.pipelineCompiles = g_hitchPipelineCompiles.load( std::memory_order_relaxed );
	out.pipelineCompileUs = g_hitchPipelineCompileUs.load( std::memory_order_relaxed );
	out.imageLoadBytes = R_GetImageLoadBytes();
	out.vmaAllocs = g_hitchVmaAllocs.load( std::memory_order_relaxed );
	out.gpuTexAllocs = g_hitchGpuTexAllocs.load( std::memory_order_relaxed );
}

static idCVar r_pipelineWarmUp( "r_pipelineWarmUp", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "a level load makes the graphics pipelines that earlier runs drew with ( generated/pipelines_*.txt ), so that no draw waits for one in play" );

//puncho - held off until the alternating-key frame-time gate has passed.
idCVar r_usePipelineMemo( "r_usePipelineMemo", "1", CVAR_RENDERER | CVAR_BOOL, "reuse the last pipeline lookup when state caching is enabled" );


PipelineCache::PipelineCache()
{
	//puncho
	memset( &memoKey, 0, sizeof( memoKey ) );
	memoPipeline = nullptr;
	memoValid = false;
	listRead = false;
}

bool R_SlowCreate( uint64 startMicroSec, float& milliseconds )
{
	milliseconds = ( Sys_Microseconds() - startMicroSec ) * 0.001f;
	return milliseconds > 2.0f && tr.frameCount > tr.levelReadyFrame + 2;
}

void PipelineCache::Init( nvrhi::DeviceHandle deviceHandle )
{
	device = deviceHandle;
}

void PipelineCache::Shutdown()
{
	//puncho - invalidate before the pipelines that own the memo's pointer are released.
	memoValid = false;
	memoPipeline = nullptr;

	// SRS - Remove reference to nvrhi::IDevice, otherwise won't clean up properly on shutdown
	device = nullptr;
}

void PipelineCache::Clear()
{
	//puncho - invalidate before releasing the pipelines that own the memo's pointer.
	memoValid = false;
	memoPipeline = nullptr;
	pipelines.Clear();
	pipelineHash.Clear();
}

//puncho - state caching remains the common bypass for both optimizations.
nvrhi::GraphicsPipelineHandle PipelineCache::GetOrCreatePipelineWithMemo( const PipelineKey& key )
{
	if( r_useStateCaching.GetBool() )
	{
		if( memoValid && key == memoKey )
		{
			return memoPipeline;
		}

		nvrhi::GraphicsPipelineHandle pipeline = FindOrCreatePipeline( key );
		memoKey = key;
		memoPipeline = pipeline.Get();
		memoValid = true;
		return pipeline;
	}

	return FindOrCreatePipeline( key );
}

//puncho - unchanged lookup, shared by the bypass and memo misses.
nvrhi::GraphicsPipelineHandle PipelineCache::FindOrCreatePipeline( const PipelineKey& key )
{
	std::size_t h = std::hash<PipelineKey> {}( key );

	for( int i = pipelineHash.First( h ); i >= 0; i = pipelineHash.Next( i ) )
	{
		if( pipelines[i].key == key )
		{
			if( !pipelines[i].drawn )
			{
				pipelines[i].drawn = true;
				NoteDrawn( key );
			}
			return pipelines[i].pipeline;
		}
	}

	const uint64 start = Sys_Microseconds();
	nvrhi::GraphicsPipelineHandle pipeline = MakePipeline( key );
	const uint64 compileUs = Sys_Microseconds() - start;
	R_NotePipelineCompile( compileUs );
	float milliseconds;
	if( R_SlowCreate( start, milliseconds ) )
	{
		common->DPrintf( "frame %d: a draw waited %.1f ms for a pipeline: %s into %s, state %016llx\n", idLib::frameNumber, milliseconds,
						 idRenderBackend::GetRenderProgramId( key.program ).c_str(), key.framebuffer->GetName(), ( unsigned long long )key.state );
	}

	const pipelineEntry_t entry = { key, pipeline, true };
	pipelineHash.Add( h, pipelines.Append( entry ) );
	NoteDrawn( key );

	return pipeline;
}

nvrhi::GraphicsPipelineHandle PipelineCache::MakePipeline( const PipelineKey& key )
{
	nvrhi::GraphicsPipelineDesc pipelineDesc;
	const programInfo_t progInfo = renderProgManager.GetProgramInfo( key.program );
	pipelineDesc.setVertexShader( progInfo.vs ).setFragmentShader( progInfo.ps );
	pipelineDesc.inputLayout = progInfo.inputLayout;
	for( int i = 0; i < progInfo.bindingLayouts->Num(); i++ )
	{
		pipelineDesc.bindingLayouts.push_back( ( *progInfo.bindingLayouts )[i] );
	}
	pipelineDesc.primType = nvrhi::PrimitiveType::TriangleList;

	// Set up default state.
	pipelineDesc.renderState.rasterState.enableScissor().enableDepthClip();
	pipelineDesc.renderState.depthStencilState.enableDepthTest().enableDepthWrite();
	for( auto& target : pipelineDesc.renderState.blendState.targets )
	{
		target.enableBlend();
	}

	// Specialize the state with the state key.
	GetRenderState( key.state, key, pipelineDesc.renderState );

#if ID_REVERSED_Z
	// the reversed build makes no D24S8 attachment, and the compare matches the attachment's convention
	assert( key.framebuffer->GetDepthFormat() != nvrhi::Format::D24S8 );
	assert( ( key.state & GLS_DEPTHFUNC_BITS ) != GLS_DEPTHFUNC_LESS || pipelineDesc.renderState.depthStencilState.depthFunc == ( R_IsReversedDepth( key.framebuffer ) ? nvrhi::ComparisonFunc::GreaterOrEqual : nvrhi::ComparisonFunc::LessOrEqual ) );
	assert( ( key.state & GLS_DEPTHFUNC_BITS ) != GLS_DEPTHFUNC_GREATER || pipelineDesc.renderState.depthStencilState.depthFunc == ( R_IsReversedDepth( key.framebuffer ) ? nvrhi::ComparisonFunc::Less : nvrhi::ComparisonFunc::Greater ) );
#endif

	return device->createGraphicsPipeline( pipelineDesc, key.framebuffer->GetApiObject() );
}

// the list keeps a key that a draw used
void PipelineCache::NoteDrawn( const PipelineKey& key )
{
	const idStr program = idRenderBackend::GetRenderProgramId( key.program );
	for( int i = 0; i < records.Num(); i++ )
	{
		pipelineRecord_t& r = records[i];
		if( r.state == key.state && r.depthBias == key.depthBias && r.slopeBias == key.slopeBias &&
				r.program == program && r.framebuffer == key.framebuffer->GetName() )
		{
			r.drawn = true;
			return;
		}
	}
	pipelineRecord_t& r = records.Alloc();
	r.state = key.state;
	r.depthBias = key.depthBias;
	r.slopeBias = key.slopeBias;
	r.framebuffer = key.framebuffer->GetName();
	r.program = program;
	r.runsUnused = 0;
	r.drawn = true;
}

// what the state bits ( GLS_* ), the layouts' numbers and the programs' ids in the file mean: raise it when one of them changes. It
// was the time of compilation, so each new build started with an empty list and waited for every pipeline in play again. A key
// this build does not know is passed over
static const char* const PIPELINE_LIST_VERSION = "pipelines 2";

idStr PipelineCache::ListName() const
{
	return va( "generated/pipelines_%s.txt", ( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN ) ? "vulkan" : "dx12" );
}

void PipelineCache::ReadList()
{
	listRead = true;

	idLexer src( LEXFL_NOERRORS | LEXFL_NOWARNINGS | LEXFL_NOFATALERRORS | LEXFL_NOSTRINGCONCAT );
	idToken token;
	if( !src.LoadFile( ListName() ) || !src.ReadToken( &token ) || token != PIPELINE_LIST_VERSION )
	{
		return;
	}
	// "state depth-bias slope-bias's-bits runs-unused" "framebuffer" "program"
	idToken framebuffer, program;
	while( src.ReadToken( &token ) && src.ReadToken( &framebuffer ) && src.ReadToken( &program ) )
	{
		unsigned long long state;
		int depthBias, runsUnused;
		unsigned int slopeBits;
		if( sscanf( token.c_str(), "%llx %d %x %d", &state, &depthBias, &slopeBits, &runsUnused ) != 4 )
		{
			return;
		}
		float slopeBias;
		memcpy( &slopeBias, &slopeBits, sizeof( slopeBias ) );

		bool known = false;		// drawn with before the first level was loaded
		for( int i = 0; i < records.Num() && !known; i++ )
		{
			const pipelineRecord_t& r = records[i];
			known = r.state == state && r.depthBias == depthBias && r.slopeBias == slopeBias && r.program == program && r.framebuffer == framebuffer;
		}
		if( !known )
		{
			pipelineRecord_t& r = records.Alloc();
			r.state = state;
			r.depthBias = depthBias;
			r.slopeBias = slopeBias;
			r.framebuffer = framebuffer;
			r.program = program;
			r.runsUnused = runsUnused;
			r.drawn = false;
		}
	}
}

void PipelineCache::WriteList( bool endOfRun )
{
	// before the first level is loaded there is nothing to add, and the file's own lines are not read yet
	if( !listRead || !r_pipelineWarmUp.GetBool() )
	{
		return;
	}
	idFile* file = fileSystem->OpenFileWrite( ListName(), "fs_savepath" );
	if( file == NULL )
	{
		return;
	}
	file->Printf( "\"%s\"\n", PIPELINE_LIST_VERSION );
	for( int i = 0; i < records.Num(); i++ )
	{
		const pipelineRecord_t& r = records[i];
		const int runsUnused = r.drawn ? 0 : ( r.runsUnused + ( endOfRun ? 1 : 0 ) );
		if( runsUnused > 10 )
		{
			continue;
		}
		unsigned int slopeBits;
		memcpy( &slopeBits, &r.slopeBias, sizeof( slopeBits ) );
		file->Printf( "\"%016llx %d %08x %d\" \"%s\" \"%s\"\n", ( unsigned long long )r.state, r.depthBias, slopeBits, runsUnused, r.framebuffer.c_str(), r.program.c_str() );
	}
	fileSystem->CloseFile( file );
}

void PipelineCache::WarmUp()
{
	if( !listRead )
	{
		ReadList();
	}
	if( !r_pipelineWarmUp.GetBool() || records.Num() == 0 )
	{
		return;
	}

	idHashIndex programHash;
	idStrList programs;
	for( int i = 0; i < idRenderBackend::GetNumRenderPrograms(); i++ )
	{
		programs.Append( idRenderBackend::GetRenderProgramId( i ) );
		programHash.Add( programHash.GenerateKey( programs[i] ), i );
	}

	const uint64 start = Sys_Microseconds();
	int made = 0;
	int passedOver = 0;
	bool outOfTime = false;
	DefaultMessageCallback::GetInstance().BeginSoftErrors();	// what the device refuses is made, or refused, at its draw
	for( int i = 0; i < records.Num() && !outOfTime; i++ )
	{
		const pipelineRecord_t& r = records[i];
		PipelineKey key;
		key.state = r.state;
		key.program = -1;
		key.depthBias = r.depthBias;
		key.slopeBias = r.slopeBias;
		key.framebuffer = Framebuffer::Find( r.framebuffer );
		const int nameKey = programHash.GenerateKey( r.program );
		for( int p = programHash.First( nameKey ); p != -1; p = programHash.Next( p ) )
		{
			if( programs[p] == r.program )
			{
				key.program = p;		// of twins the first made, the last found
			}
		}
		if( key.framebuffer == NULL || key.framebuffer->GetApiObject() == NULL || key.program == -1 || !renderProgManager.GetProgramInfo( key.program ).vs )
		{
			passedOver++;
			continue;
		}

		const std::size_t h = std::hash<PipelineKey> {}( key );
		bool held = false;
		for( int p = pipelineHash.First( h ); p >= 0 && !held; p = pipelineHash.Next( p ) )
		{
			held = ( pipelines[p].key == key );
		}
		if( held )
		{
			continue;
		}
		nvrhi::GraphicsPipelineHandle pipeline = MakePipeline( key );
		if( !pipeline )
		{
			passedOver++;
			continue;
		}
		const pipelineEntry_t entry = { key, pipeline, false };
		pipelineHash.Add( h, pipelines.Append( entry ) );
		made++;
		outOfTime = ( Sys_Microseconds() - start > 3000000 );	// the driver's own cache is cold: the rest at their first draws
	}
	DefaultMessageCallback::GetInstance().EndSoftErrors();

	if( made > 0 )
	{
		common->Printf( "pipelines: %d made before play in %d ms, %d of the list passed over%s\n", made, ( int )( ( Sys_Microseconds() - start ) / 1000 ), passedOver, outOfTime ? ", out of time" : "" );
	}
}


void PipelineCache::GetRenderState( uint64 stateBits, PipelineKey key, nvrhi::RenderState& renderState )
{
	/*
	uint64 diff = stateBits ^ GLS_DEFAULT;

	if( diff == 0 )
	{
		return;
	}
	*/

	auto& rasterizationState = renderState.rasterState;

	//
	// culling & mirrors
	//
	//if( stateBits & ( GLS_CULL_MASK ) )//| GLS_MIRROR_VIEW ) )
	{
		switch( stateBits & GLS_CULL_MASK )
		{
			case GLS_CULL_TWOSIDED:
				rasterizationState.setCullNone();
				break;

			case GLS_CULL_BACKSIDED:
				if( stateBits & GLS_MIRROR_VIEW )
				{
					rasterizationState.setCullFront();
				}
				else
				{
					rasterizationState.setCullBack();
				}
				break;

			case GLS_CULL_FRONTSIDED:
			default:
				if( stateBits & GLS_MIRROR_VIEW )
				{
					rasterizationState.setCullBack();
				}
				else
				{
					rasterizationState.setCullFront();
				}
				break;
		}
	}

	rasterizationState.setFrontCounterClockwise( ( stateBits & GLS_CLOCKWISE ) == 0 );

	//
	// fill/line mode
	//
	//if( diff & GLS_POLYMODE_LINE )
	{
		if( stateBits & GLS_POLYMODE_LINE )
		{
			rasterizationState.setFillMode( nvrhi::RasterFillMode::Wireframe );
		}
		else
		{
			rasterizationState.setFillMode( nvrhi::RasterFillMode::Solid );
		}
	}

	//
	// polygon offset
	//
	//if( diff & GLS_POLYGON_OFFSET )
	{
		if( stateBits & GLS_POLYGON_OFFSET )
		{
			rasterizationState.depthBias = key.depthBias;
			rasterizationState.slopeScaledDepthBias = key.slopeBias;
#if ID_REVERSED_Z
			const bool allowBiasClamp = ( deviceManager == NULL || deviceManager->GetGraphicsAPI() != nvrhi::GraphicsAPI::VULKAN || deviceManager->GetDeviceParams().depthBiasClamp );
			rasterizationState.depthBiasClamp = ( allowBiasClamp && ( key.depthBias > 0 || key.slopeBias > 0.0f ) && R_IsReversedDepth( key.framebuffer ) ) ? 0.005f : 0.0f;
#endif
			rasterizationState.enableQuadFill();
		}
		else
		{
			//currentRasterState.disableQuadFill();
		}
	}

	nvrhi::BlendState::RenderTarget renderTarget;
	nvrhi::BlendOp blendOp = nvrhi::BlendOp::Add;

	//
	// check blend bits
	//
	//if( stateBits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) )
	{
		nvrhi::BlendFactor srcFactor = nvrhi::BlendFactor::One;
		switch( stateBits & GLS_SRCBLEND_BITS )
		{
			case GLS_SRCBLEND_ZERO:
				srcFactor = nvrhi::BlendFactor::Zero;
				break;
			case GLS_SRCBLEND_ONE:
				srcFactor = nvrhi::BlendFactor::One;
				break;
			case GLS_SRCBLEND_DST_COLOR:
				srcFactor = nvrhi::BlendFactor::DstColor;
				break;
			case GLS_SRCBLEND_ONE_MINUS_DST_COLOR:
				srcFactor = nvrhi::BlendFactor::OneMinusDstColor;
				break;
			case GLS_SRCBLEND_SRC_ALPHA:
				srcFactor = nvrhi::BlendFactor::SrcAlpha;
				break;
			case GLS_SRCBLEND_ONE_MINUS_SRC_ALPHA:
				srcFactor = nvrhi::BlendFactor::OneMinusSrcAlpha;
				break;
			case GLS_SRCBLEND_DST_ALPHA:
				srcFactor = nvrhi::BlendFactor::DstAlpha;
				break;
			case GLS_SRCBLEND_ONE_MINUS_DST_ALPHA:
				srcFactor = nvrhi::BlendFactor::OneMinusDstAlpha;
				break;
			default:
				assert( !"GL_State: invalid src blend state bits\n" );
				break;
		}

		nvrhi::BlendFactor dstFactor = nvrhi::BlendFactor::Zero;
		switch( stateBits & GLS_DSTBLEND_BITS )
		{
			case GLS_DSTBLEND_ZERO:
				dstFactor = nvrhi::BlendFactor::Zero;
				break;
			case GLS_DSTBLEND_ONE:
				dstFactor = nvrhi::BlendFactor::One;
				break;
			case GLS_DSTBLEND_SRC_COLOR:
				dstFactor = nvrhi::BlendFactor::SrcColor;
				break;
			case GLS_DSTBLEND_ONE_MINUS_SRC_COLOR:
				dstFactor = nvrhi::BlendFactor::OneMinusSrcColor;
				break;
			case GLS_DSTBLEND_SRC_ALPHA:
				dstFactor = nvrhi::BlendFactor::SrcAlpha;
				break;
			case GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA:
				dstFactor = nvrhi::BlendFactor::OneMinusSrcAlpha;
				break;
			case GLS_DSTBLEND_DST_ALPHA:
				dstFactor = nvrhi::BlendFactor::DstAlpha;
				break;
			case GLS_DSTBLEND_ONE_MINUS_DST_ALPHA:
				dstFactor = nvrhi::BlendFactor::OneMinusDstAlpha;
				break;
			default:
				assert( !"GL_State: invalid dst blend state bits\n" );
				break;
		}

		// RB: blend ops are only used by the SWF render states so far
		// WP-RR0 (RR-D4): GLS_BLENDOP_SUB is dst - src (SWF_Render.cpp:525-535) -> ReverseSubtract.
		switch( stateBits & GLS_BLENDOP_BITS )
		{
			case GLS_BLENDOP_MIN:
				blendOp = nvrhi::BlendOp::Min;
				break;
			case GLS_BLENDOP_MAX:
				blendOp = nvrhi::BlendOp::Max;
				break;
			case GLS_BLENDOP_ADD:
				blendOp = nvrhi::BlendOp::Add;
				break;
			case GLS_BLENDOP_SUB:
				blendOp = nvrhi::BlendOp::ReverseSubtract;
				break;
		}

		// Only actually update GL's blend func if blending is enabled.
		if( srcFactor == nvrhi::BlendFactor::One && dstFactor == nvrhi::BlendFactor::Zero )
		{
			renderTarget.disableBlend();
		}
		else
		{
			//colorBlendState.setAlphaToCoverageEnable( true );
			renderTarget.enableBlend();

			renderTarget.setBlendOp( blendOp );
			renderTarget.setSrcBlend( srcFactor );
			renderTarget.setDestBlend( dstFactor );

			// RR-D4 D3D12 guardrail: NEVER uncomment setSrcBlendAlpha / setDestBlendAlpha here;
			// SWF_Render.cpp passes GLS_SRCBLEND_DST_COLOR which is illegal for SrcBlendAlpha on D3D12.
			//renderTarget.setBlendOpAlpha( blendOp );
			//renderTarget.setSrcBlendAlpha( srcFactor );
			//renderTarget.setDestBlendAlpha( dstFactor );
		}
	}

	//
	// check colormask
	//
	//if( diff & ( GLS_REDMASK | GLS_GREENMASK | GLS_BLUEMASK | GLS_ALPHAMASK ) )
	{
		nvrhi::ColorMask mask{ nvrhi::ColorMask::All };

		if( stateBits & GLS_REDMASK )
		{
			mask = mask & ~nvrhi::ColorMask::Red;
		}
		if( stateBits & GLS_GREENMASK )
		{
			mask = mask & ~nvrhi::ColorMask::Green;
		}
		if( stateBits & GLS_BLUEMASK )
		{
			mask = mask & ~nvrhi::ColorMask::Blue;
		}
		if( stateBits & GLS_ALPHAMASK )
		{
			mask = mask & ~nvrhi::ColorMask::Alpha;
		}

		//renderTarget.enableBlend();
		renderTarget.setColorWriteMask( mask );
	}

	renderState.blendState.setRenderTarget( 0, renderTarget );

	// ---- WP-J21: the glow mask, the second target of _hdrGlow, the one framebuffer with two colour attachments the stage
	// loop draws into ( only in a main view under the bloom's gate; no pipeline of another framebuffer changes ). A glow
	// twin writes its luminance there with the colour's own blend, so an additive stage adds it, an opaque one replaces
	// it and a gui screen blends it by its alpha. Where a colour channel is masked, or a factor reads the destination
	// ( it would read the mask ), and for every program that is not a glow twin, the mask is left as it is ----
	if( key.framebuffer != NULL && key.framebuffer->GetApiObject()->getDesc().colorAttachments.size() > 1 )
	{
		const uint64 src = stateBits & GLS_SRCBLEND_BITS;
		const uint64 dst = stateBits & GLS_DSTBLEND_BITS;
		const bool readsDestination = src == GLS_SRCBLEND_DST_COLOR || src == GLS_SRCBLEND_ONE_MINUS_DST_COLOR
									  || src == GLS_SRCBLEND_DST_ALPHA || src == GLS_SRCBLEND_ONE_MINUS_DST_ALPHA
									  || dst == GLS_DSTBLEND_DST_ALPHA || dst == GLS_DSTBLEND_ONE_MINUS_DST_ALPHA;
		const bool masked = ( stateBits & ( GLS_REDMASK | GLS_GREENMASK | GLS_BLUEMASK ) ) != 0;
		nvrhi::BlendState::RenderTarget glowTarget = renderTarget;
		if( idRenderProgManager::IsGlowProgram( key.program ) && !masked && !readsDestination && blendOp == nvrhi::BlendOp::Add )
		{
			// WP-J27: green carries the source's style slot ( the luminance times the slot )
			glowTarget.setColorWriteMask( nvrhi::ColorMask::Red | nvrhi::ColorMask::Green );
		}
		else
		{
			glowTarget.disableBlend();
			glowTarget.setColorWriteMask( nvrhi::ColorMask( 0 ) );
		}
		renderState.blendState.setRenderTarget( 1, glowTarget );
	}
	// ---- END WP-J21 ----

	// ---- TRACK J ( WP-J17 ): alpha to coverage, outside the blend's branch ( the prepass draws unblended ); every other
	// state keeps it off, so no pipeline of before changes ----
	renderState.blendState.setAlphaToCoverageEnable( ( stateBits & GLS_ALPHA_TO_COVERAGE ) != 0 );
	// ---- END TRACK J ----

	auto& depthStencilState = renderState.depthStencilState;

	//
	// check depthFunc bits
	//
	//if( diff & GLS_DEPTHFUNC_BITS )
	{
#if ID_REVERSED_Z
		// LESS ( "nearer or equal" ) and GREATER ( "farther" ) flip on reversed attachments only:
		// the shadow passes use the same state bits on forward D32 maps, so a global flip would
		// silently turn every shadow all-lit or all-dark
		const bool reversed = R_IsReversedDepth( key.framebuffer );
#endif
		switch( stateBits & GLS_DEPTHFUNC_BITS )
		{
			case GLS_DEPTHFUNC_EQUAL:
				depthStencilState.depthFunc = nvrhi::ComparisonFunc::Equal;
				break;
			case GLS_DEPTHFUNC_ALWAYS:
				depthStencilState.depthFunc = nvrhi::ComparisonFunc::Always;
				break;
			case GLS_DEPTHFUNC_LESS:
#if ID_REVERSED_Z
				depthStencilState.depthFunc = reversed ? nvrhi::ComparisonFunc::GreaterOrEqual : nvrhi::ComparisonFunc::LessOrEqual;
#else
				depthStencilState.depthFunc = nvrhi::ComparisonFunc::LessOrEqual;
#endif
				break;
			case GLS_DEPTHFUNC_GREATER:
#if ID_REVERSED_Z
				depthStencilState.depthFunc = reversed ? nvrhi::ComparisonFunc::Less : nvrhi::ComparisonFunc::Greater;
#else
				depthStencilState.depthFunc = nvrhi::ComparisonFunc::Greater;
#endif
				break;
		}
	}

	//
	// check depthmask
	//
	//if( diff & GLS_DEPTHMASK )
	{
		if( stateBits & GLS_DEPTHMASK )
		{
			depthStencilState.disableDepthWrite();
			if( ( stateBits & GLS_DEPTHFUNC_BITS ) == GLS_DEPTHFUNC_ALWAYS )
			{
				depthStencilState.disableDepthTest();
			}
		}
	}

	//
	// stencil
	//
	//if( diff & ( GLS_STENCIL_FUNC_BITS | GLS_STENCIL_OP_BITS ) )
	{
		// SRS - Eliminate r/w depth attachment validation warnings when depth-stencil is read-only
		if( ( stateBits & ( GLS_STENCIL_FUNC_BITS | GLS_STENCIL_OP_BITS | GLS_SEPARATE_STENCIL ) ) != 0 || ( depthStencilState.depthTestEnable && !depthStencilState.depthWriteEnable ) )
		{
			depthStencilState.enableStencil();
		}
		else
		{
			depthStencilState.disableStencil();
		}
	}

	if( stateBits & ( GLS_STENCIL_FUNC_BITS | GLS_STENCIL_FUNC_REF_BITS | GLS_STENCIL_FUNC_MASK_BITS ) )
	{
		uint32 ref = uint32( ( stateBits & GLS_STENCIL_FUNC_REF_BITS ) >> GLS_STENCIL_FUNC_REF_SHIFT );
		uint32 mask = uint32( ( stateBits & GLS_STENCIL_FUNC_MASK_BITS ) >> GLS_STENCIL_FUNC_MASK_SHIFT );

		depthStencilState.setStencilRefValue( ref );
		depthStencilState.setStencilReadMask( mask );
		depthStencilState.setStencilWriteMask( 0xFF );
	}

	nvrhi::DepthStencilState::StencilOpDesc stencilFuncOp;
	switch( stateBits & GLS_STENCIL_FUNC_BITS )
	{
		case GLS_STENCIL_FUNC_NEVER:
			stencilFuncOp.setStencilFunc( nvrhi::ComparisonFunc::Never );
			break;
		case GLS_STENCIL_FUNC_LESS:
			stencilFuncOp.setStencilFunc( nvrhi::ComparisonFunc::Less );
			break;
		case GLS_STENCIL_FUNC_EQUAL:
			stencilFuncOp.setStencilFunc( nvrhi::ComparisonFunc::Equal );
			break;
		case GLS_STENCIL_FUNC_LEQUAL:
			stencilFuncOp.setStencilFunc( nvrhi::ComparisonFunc::LessOrEqual );
			break;
		case GLS_STENCIL_FUNC_GREATER:
			stencilFuncOp.setStencilFunc( nvrhi::ComparisonFunc::Greater );
			break;
		case GLS_STENCIL_FUNC_NOTEQUAL:
			stencilFuncOp.setStencilFunc( nvrhi::ComparisonFunc::NotEqual );
			break;
		case GLS_STENCIL_FUNC_GEQUAL:
			stencilFuncOp.setStencilFunc( nvrhi::ComparisonFunc::GreaterOrEqual );
			break;
		case GLS_STENCIL_FUNC_ALWAYS:
			stencilFuncOp.setStencilFunc( nvrhi::ComparisonFunc::Always );
			break;
	}

	// Carmack's Reverse with GLS_SEPARATE_STENCIL
	if( stateBits & GLS_SEPARATE_STENCIL )
	{
		nvrhi::DepthStencilState::StencilOpDesc frontStencilOp = GetStencilOpState( stateBits & GLS_STENCIL_FRONT_OPS );
		frontStencilOp.stencilFunc = stencilFuncOp.stencilFunc;

		nvrhi::DepthStencilState::StencilOpDesc backStencilOp = GetStencilOpState( ( stateBits & GLS_STENCIL_BACK_OPS ) >> 12 );
		backStencilOp.stencilFunc = stencilFuncOp.stencilFunc;

		depthStencilState.setFrontFaceStencil( frontStencilOp );
		depthStencilState.setBackFaceStencil( backStencilOp );
	}
	else
	{
		nvrhi::DepthStencilState::StencilOpDesc stencilOp = GetStencilOpState( stateBits );
		stencilOp.stencilFunc = stencilFuncOp.stencilFunc;

		depthStencilState.setFrontFaceStencil( stencilOp );
		depthStencilState.setBackFaceStencil( stencilOp );
	}
}

nvrhi::DepthStencilState::StencilOpDesc PipelineCache::GetStencilOpState( uint64 stateBits )
{
	nvrhi::DepthStencilState::StencilOpDesc stencilOp;

	//if( stateBits & ( GLS_STENCIL_OP_FAIL_BITS | GLS_STENCIL_OP_ZFAIL_BITS | GLS_STENCIL_OP_PASS_BITS ) )
	{
		switch( stateBits & GLS_STENCIL_OP_FAIL_BITS )
		{
			case GLS_STENCIL_OP_FAIL_KEEP:
				stencilOp.setFailOp( nvrhi::StencilOp::Keep );
				break;
			case GLS_STENCIL_OP_FAIL_ZERO:
				stencilOp.setFailOp( nvrhi::StencilOp::Zero );
				break;
			case GLS_STENCIL_OP_FAIL_REPLACE:
				stencilOp.setFailOp( nvrhi::StencilOp::Replace );
				break;
			case GLS_STENCIL_OP_FAIL_INCR:
				stencilOp.setFailOp( nvrhi::StencilOp::IncrementAndClamp );
				break;
			case GLS_STENCIL_OP_FAIL_DECR:
				stencilOp.setFailOp( nvrhi::StencilOp::DecrementAndClamp );
				break;
			case GLS_STENCIL_OP_FAIL_INVERT:
				stencilOp.setFailOp( nvrhi::StencilOp::Invert );
				break;
			case GLS_STENCIL_OP_FAIL_INCR_WRAP:
				stencilOp.setFailOp( nvrhi::StencilOp::IncrementAndWrap );
				break;
			case GLS_STENCIL_OP_FAIL_DECR_WRAP:
				stencilOp.setFailOp( nvrhi::StencilOp::DecrementAndWrap );
				break;
		}

		switch( stateBits & GLS_STENCIL_OP_ZFAIL_BITS )
		{
			case GLS_STENCIL_OP_ZFAIL_KEEP:
				stencilOp.setDepthFailOp( nvrhi::StencilOp::Keep );
				break;
			case GLS_STENCIL_OP_ZFAIL_ZERO:
				stencilOp.setDepthFailOp( nvrhi::StencilOp::Zero );
				break;
			case GLS_STENCIL_OP_ZFAIL_REPLACE:
				stencilOp.setDepthFailOp( nvrhi::StencilOp::Replace );
				break;
			case GLS_STENCIL_OP_ZFAIL_INCR:
				stencilOp.setDepthFailOp( nvrhi::StencilOp::IncrementAndClamp );
				break;
			case GLS_STENCIL_OP_ZFAIL_DECR:
				stencilOp.setDepthFailOp( nvrhi::StencilOp::DecrementAndClamp );
				break;
			case GLS_STENCIL_OP_ZFAIL_INVERT:
				stencilOp.setDepthFailOp( nvrhi::StencilOp::Invert );
				break;
			case GLS_STENCIL_OP_ZFAIL_INCR_WRAP:
				stencilOp.setDepthFailOp( nvrhi::StencilOp::IncrementAndWrap );
				break;
			case GLS_STENCIL_OP_ZFAIL_DECR_WRAP:
				stencilOp.setDepthFailOp( nvrhi::StencilOp::DecrementAndWrap );
				break;
		}

		switch( stateBits & GLS_STENCIL_OP_PASS_BITS )
		{
			case GLS_STENCIL_OP_PASS_KEEP:
				stencilOp.setPassOp( nvrhi::StencilOp::Keep );
				break;
			case GLS_STENCIL_OP_PASS_ZERO:
				stencilOp.setPassOp( nvrhi::StencilOp::Zero );
				break;
			case GLS_STENCIL_OP_PASS_REPLACE:
				stencilOp.setPassOp( nvrhi::StencilOp::Replace );
				break;
			case GLS_STENCIL_OP_PASS_INCR:
				stencilOp.setPassOp( nvrhi::StencilOp::IncrementAndClamp );
				break;
			case GLS_STENCIL_OP_PASS_DECR:
				stencilOp.setPassOp( nvrhi::StencilOp::DecrementAndClamp );
				break;
			case GLS_STENCIL_OP_PASS_INVERT:
				stencilOp.setPassOp( nvrhi::StencilOp::Invert );
				break;
			case GLS_STENCIL_OP_PASS_INCR_WRAP:
				stencilOp.setPassOp( nvrhi::StencilOp::IncrementAndWrap );
				break;
			case GLS_STENCIL_OP_PASS_DECR_WRAP:
				stencilOp.setPassOp( nvrhi::StencilOp::DecrementAndWrap );
				break;
		}
	}

	return stencilOp;
}
