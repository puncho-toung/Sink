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
#include "framework/AtomicFileStage.h"
#include <atomic>
#include <thread>
#include <utility>
#include <vector>

extern DeviceManager* deviceManager;
extern idCVar r_skinCompute;

// WP-RR8 (T1.12) + WP-SFX5 (F2 P1-14): Monotonic renderer hitch counters (relaxed atomics, zero normal-frame overhead).
// Load-time warmup compiles are counted separately so mid-play hitch telemetry stays cleanly separated.
static std::atomic<uint64> g_hitchPipelineCompiles( 0 );
static std::atomic<uint64> g_hitchPipelineCompileUs( 0 );
static std::atomic<uint64> g_warmUpPipelineCompiles( 0 );
static std::atomic<uint64> g_warmUpPipelineCompileUs( 0 );
static std::atomic<bool>   g_pipelineWarmUpActive( false );
static std::atomic<uint64> g_hitchVmaAllocs( 0 );
static std::atomic<uint64> g_hitchGpuTexAllocs( 0 );

void R_SetPipelineWarmUpActive( bool active )
{
	g_pipelineWarmUpActive.store( active, std::memory_order_release );
}

bool R_IsPipelineWarmUpActive()
{
	return g_pipelineWarmUpActive.load( std::memory_order_acquire );
}

void R_NotePipelineCompile( uint64 compileUs )
{
	if( g_pipelineWarmUpActive.load( std::memory_order_acquire ) )
	{
		g_warmUpPipelineCompiles.fetch_add( 1, std::memory_order_relaxed );
		g_warmUpPipelineCompileUs.fetch_add( compileUs, std::memory_order_relaxed );
		return;
	}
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

bool R_PipelineWarmUpEnabled()
{
	return r_pipelineWarmUp.GetBool();
}

//puncho - held off until the alternating-key frame-time gate has passed.
idCVar r_usePipelineMemo( "r_usePipelineMemo", "1", CVAR_RENDERER | CVAR_BOOL, "reuse the last pipeline lookup when state caching is enabled" );
idCVar r_psoWarmupThreads( "r_psoWarmupThreads", "0", CVAR_RENDERER | CVAR_INTEGER, "WP-RR7: worker threads for PSO warmup (0 = auto)", 0, 32 );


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
	pipelines.Clear();
	pipelineHash.Clear();
	warmedByFormat.Clear();
	warmedHash.Clear();

	// SRS - Remove reference to nvrhi::IDevice, otherwise won't clean up properly on shutdown
	device = nullptr;
}

void PipelineCache::Clear( bool keepFormatWarmed )
{
	//puncho - invalidate before releasing the pipelines that own the memo's pointer.
	memoValid = false;
	memoPipeline = nullptr;

	if( keepFormatWarmed )
	{
		// WP-RR7 (T1.3): On FBO resize / MSAA toggle (device and shaders unchanged), preserve
		// format-keyed warmed PSOs and demote valid live PSOs into warmedByFormat without
		// dereferencing key.framebuffer so they re-adopt with 0 ms stall on the next draw.
		for( int i = 0; i < pipelines.Num(); i++ )
		{
			const pipelineEntry_t& pe = pipelines[i];
			if( !pe.pipeline || ( pe.fbFormat.colorCount == 0 && pe.fbFormat.depthFormat == 0 ) )
			{
				continue;
			}
			warmedPipelineKey_t wkey;
			wkey.state = pe.key.state;
			wkey.program = pe.key.program;
			wkey.depthBias = pe.key.depthBias;
			wkey.slopeBias = CanonicalSlopeBias( pe.key.slopeBias );
			wkey.preSkinned = pe.key.preSkinned;
			wkey.fbFormat = pe.fbFormat;
			const int wh = HashWarmedKey( wkey );
			bool exists = false;
			for( int w = warmedHash.First( wh ); w >= 0; w = warmedHash.Next( w ) )
			{
				if( warmedByFormat[w].key == wkey )
				{
					exists = true;
					break;
				}
			}
			if( !exists )
			{
				const warmedPipelineEntry_t wentry = { wkey, pe.pipeline };
				warmedHash.Add( wh, warmedByFormat.Append( wentry ) );
			}
		}
	}

	pipelines.Clear();
	pipelineHash.Clear();

	if( !keepFormatWarmed )
	{
		warmedByFormat.Clear();
		warmedHash.Clear();
	}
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

		PipelineKey normKey = key;
		normKey.slopeBias = CanonicalSlopeBias( key.slopeBias );
		nvrhi::GraphicsPipelineHandle pipeline = FindOrCreatePipeline( normKey );
		if( !pipeline )
		{
			return nullptr;
		}
		memoKey = normKey;
		memoPipeline = pipeline.Get();
		memoValid = true;
		return pipeline;
	}

	return FindOrCreatePipeline( key );
}

//puncho - unchanged lookup, shared by the bypass and memo misses.
nvrhi::GraphicsPipelineHandle PipelineCache::FindOrCreatePipeline( const PipelineKey& rawKey )
{
	PipelineKey key = rawKey;
	key.slopeBias = CanonicalSlopeBias( rawKey.slopeBias );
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

	// WP-RR7 (T1.3): adopt format-keyed PSO pre-compiled during WarmUp() for lazy FBOs with 0 ms stall
	const pipelineFbFormat_t fbFmt = ( key.framebuffer != nullptr && key.framebuffer->GetApiObject() != nullptr )
									 ? ExtractFbFormat( key.framebuffer->GetApiObject() )
									 : pipelineFbFormat_t {};
	if( warmedByFormat.Num() > 0 && ( fbFmt.colorCount > 0 || fbFmt.depthFormat != 0 ) )
	{
		warmedPipelineKey_t wkey;
		wkey.state = key.state;
		wkey.program = key.program;
		wkey.depthBias = key.depthBias;
		wkey.slopeBias = key.slopeBias;
		wkey.preSkinned = key.preSkinned;
		wkey.fbFormat = fbFmt;
		const int wh = HashWarmedKey( wkey );
		for( int w = warmedHash.First( wh ); w >= 0; w = warmedHash.Next( w ) )
		{
			if( warmedByFormat[w].key == wkey )
			{
				nvrhi::GraphicsPipelineHandle adopted = warmedByFormat[w].pipeline;
				const pipelineEntry_t entry = { key, fbFmt, adopted, true };
				pipelineHash.Add( h, pipelines.Append( entry ) );
				NoteDrawn( key );
				return adopted;
			}
		}
	}

	const uint64 start = Sys_Microseconds();
	nvrhi::GraphicsPipelineHandle pipeline = MakePipeline( key );
	if( !pipeline )
	{
		return nullptr;
	}
	const uint64 compileUs = Sys_Microseconds() - start;
	R_NotePipelineCompile( compileUs );
	float milliseconds;
	if( R_SlowCreate( start, milliseconds ) )
	{
		common->DPrintf( "frame %d: a draw waited %.1f ms for a pipeline: %s into %s, state %016llx, preSkinned=%d\n", idLib::frameNumber, milliseconds,
						 idRenderBackend::GetRenderProgramId( key.program ).c_str(), key.framebuffer->GetName(), ( unsigned long long )key.state, ( int )key.preSkinned );
	}

	const pipelineEntry_t entry = { key, fbFmt, pipeline, true };
	pipelineHash.Add( h, pipelines.Append( entry ) );
	NoteDrawn( key );

	return pipeline;
}

static nvrhi::Format NormalizeDepthFormatForDevice( nvrhi::Format fmt )
{
	if( fmt != nvrhi::Format::D24S8 && fmt != nvrhi::Format::D32S8 )
	{
		return fmt;
	}
#if ID_REVERSED_Z
	return nvrhi::Format::D32S8;
#else
	const bool wantD24S8 = ( deviceManager != nullptr && deviceManager->GetDeviceParams().enableImageFormatD24S8 );
	return wantD24S8 ? nvrhi::Format::D24S8 : nvrhi::Format::D32S8;
#endif
}

static bool ValidateFbFormat( const pipelineFbFormat_t& fmt )
{
	if( fmt.colorCount > nvrhi::c_MaxRenderTargets )
	{
		return false;
	}
	if( fmt.sampleCount != 1 && fmt.sampleCount != 2 && fmt.sampleCount != 4 && fmt.sampleCount != 8 )
	{
		return false;
	}
	if( fmt.sampleCount > 1 && deviceManager != nullptr && ( deviceManager->GetMsaaSampleMask() & ( uint32_t )fmt.sampleCount ) == 0u )
	{
		return false;
	}
	if( fmt.depthFormat >= ( uint16 )nvrhi::Format::COUNT )
	{
		return false;
	}
	const bool hasDepth = ( fmt.depthFormat != ( uint16 )nvrhi::Format::UNKNOWN );
	if( fmt.colorCount == 0 && !hasDepth )
	{
		return false;
	}
	if( hasDepth )
	{
		const nvrhi::FormatInfo& dfInfo = nvrhi::getFormatInfo( ( nvrhi::Format )fmt.depthFormat );
		if( !dfInfo.hasDepth && !dfInfo.hasStencil )
		{
			return false;
		}
	}
	for( uint8 c = 0; c < fmt.colorCount; c++ )
	{
		if( fmt.colorFormats[c] == ( uint16 )nvrhi::Format::UNKNOWN || fmt.colorFormats[c] >= ( uint16 )nvrhi::Format::COUNT )
		{
			return false;
		}
		const nvrhi::FormatInfo& cfInfo = nvrhi::getFormatInfo( ( nvrhi::Format )fmt.colorFormats[c] );
		if( cfInfo.hasDepth || cfInfo.hasStencil )
		{
			return false;
		}
	}
	return true;
}

pipelineFbFormat_t PipelineCache::ExtractFbFormat( const nvrhi::IFramebuffer* fb )
{
	pipelineFbFormat_t fmt;
	fmt.Clear();
	if( fb == nullptr )
	{
		return fmt;
	}
	const nvrhi::FramebufferInfo& info = fb->getFramebufferInfo();
	const nvrhi::FramebufferDesc& desc = fb->getDesc();
	fmt.colorCount = ( uint8 )Min( ( size_t )nvrhi::c_MaxRenderTargets, info.colorFormats.size() );
	for( uint8 i = 0; i < fmt.colorCount; i++ )
	{
		fmt.colorFormats[i] = ( uint16 )info.colorFormats[i];
	}
	fmt.depthFormat = ( uint16 )info.depthFormat;
	fmt.sampleCount = ( uint8 )Max( 1u, info.sampleCount );
	fmt.depthReadOnly = ( desc.depthAttachment.valid() && desc.depthAttachment.isReadOnly ) ? 1u : 0u;
	return fmt;
}

int PipelineCache::HashFbFormat( const pipelineFbFormat_t& fmt )
{
	std::size_t h = 0;
	nvrhi::hash_combine( h, fmt.colorCount );
	nvrhi::hash_combine( h, fmt.sampleCount );
	nvrhi::hash_combine( h, fmt.depthReadOnly );
	nvrhi::hash_combine( h, fmt.depthFormat );
	for( uint8 i = 0; i < fmt.colorCount; i++ )
	{
		nvrhi::hash_combine( h, fmt.colorFormats[i] );
	}
	return ( int )h;
}

int PipelineCache::HashWarmedKey( const warmedPipelineKey_t& key )
{
	const float canonicalSlope = CanonicalSlopeBias( key.slopeBias );
	uint32_t slopeBits = 0;
	memcpy( &slopeBits, &canonicalSlope, sizeof( slopeBits ) );
	std::size_t h = 0;
	nvrhi::hash_combine( h, key.state );
	nvrhi::hash_combine( h, key.program );
	nvrhi::hash_combine( h, key.depthBias );
	nvrhi::hash_combine( h, slopeBits );
	nvrhi::hash_combine( h, key.preSkinned );
	nvrhi::hash_combine( h, HashFbFormat( key.fbFormat ) );
	return ( int )h;
}

int PipelineCache::HashRecord( uint64 state, int depthBias, float slopeBias, uint8 preSkinned, const pipelineFbFormat_t& fmt, const char* framebuffer, const char* program )
{
	const float canonicalSlope = CanonicalSlopeBias( slopeBias );
	unsigned int slopeBits = 0;
	memcpy( &slopeBits, &canonicalSlope, sizeof( slopeBits ) );
	std::size_t h = 0;
	nvrhi::hash_combine( h, state );
	nvrhi::hash_combine( h, depthBias );
	nvrhi::hash_combine( h, slopeBits );
	nvrhi::hash_combine( h, preSkinned );
	nvrhi::hash_combine( h, HashFbFormat( fmt ) );
	nvrhi::hash_combine( h, idStr::Hash( framebuffer != nullptr ? framebuffer : "" ) );
	nvrhi::hash_combine( h, idStr::Hash( program != nullptr ? program : "" ) );
	return ( int )h;
}

int PipelineCache::FindRecord( uint64 state, int depthBias, float slopeBias, uint8 preSkinned, const pipelineFbFormat_t& fmt, const char* framebuffer, const char* program, int hashKey ) const
{
	const float canonicalSlope = CanonicalSlopeBias( slopeBias );
	for( int i = recordHash.First( hashKey ); i >= 0; i = recordHash.Next( i ) )
	{
		const pipelineRecord_t& r = records[i];
		if( r.state == state && r.depthBias == depthBias && CanonicalSlopeBias( r.slopeBias ) == canonicalSlope
				&& r.preSkinned == preSkinned && r.fbFormat == fmt && r.program == program && r.framebuffer == framebuffer )
		{
			return i;
		}
	}
	return -1;
}

bool PipelineCache::BuildPipelineDesc( const PipelineKey& key, const nvrhi::FramebufferInfo& fbInfo, nvrhi::GraphicsPipelineDesc& pipelineDesc )
{
	pipelineDesc = nvrhi::GraphicsPipelineDesc();
	programInfo_t progInfo;
	if( key.preSkinned != 0 )
	{
		if( !renderProgManager.GetPreSkinnedProgramInfo( key.program, progInfo ) || progInfo.vs == nullptr || progInfo.inputLayout == nullptr )
		{
			assert( false && "PipelineCache::BuildPipelineDesc: missing pre-skinned VS/input layout for preSkinned=1 key" );
			return false;
		}
	}
	else
	{
		progInfo = renderProgManager.GetProgramInfo( key.program );
		if( progInfo.vs == nullptr )
		{
			return false;
		}
	}
	pipelineDesc.setVertexShader( progInfo.vs ).setFragmentShader( progInfo.ps );
	pipelineDesc.inputLayout = progInfo.inputLayout;
	if( progInfo.bindingLayouts != nullptr )
	{
		for( int i = 0; i < progInfo.bindingLayouts->Num(); i++ )
		{
			pipelineDesc.bindingLayouts.push_back( ( *progInfo.bindingLayouts )[i] );
		}
	}
	pipelineDesc.primType = nvrhi::PrimitiveType::TriangleList;

	// Set up default state.
	pipelineDesc.renderState.rasterState.enableScissor().enableDepthClip();
	pipelineDesc.renderState.depthStencilState.enableDepthTest().enableDepthWrite();
	for( auto& target : pipelineDesc.renderState.blendState.targets )
	{
		target.enableBlend();
	}

	// Specialize the state with the state key and canonical framebuffer info (works on both real and 1x1 dummy FBOs).
	GetRenderState( key.state, key, fbInfo, pipelineDesc.renderState );
	return true;
}

nvrhi::GraphicsPipelineHandle PipelineCache::MakePipeline( const PipelineKey& key )
{
	nvrhi::IFramebuffer* fbApi = key.framebuffer->GetApiObject();
	const nvrhi::FramebufferInfo& fbInfo = fbApi->getFramebufferInfo();

	nvrhi::GraphicsPipelineDesc pipelineDesc;
	if( !BuildPipelineDesc( key, fbInfo, pipelineDesc ) )
	{
		return nullptr;
	}

#if ID_REVERSED_Z
	// the reversed build makes no D24S8 attachment, and the compare matches the attachment's convention
	assert( fbInfo.depthFormat != nvrhi::Format::D24S8 );
	assert( ( key.state & GLS_DEPTHFUNC_BITS ) != GLS_DEPTHFUNC_LESS || pipelineDesc.renderState.depthStencilState.depthFunc == ( ( fbInfo.depthFormat == nvrhi::Format::D32S8 ) ? nvrhi::ComparisonFunc::GreaterOrEqual : nvrhi::ComparisonFunc::LessOrEqual ) );
	assert( ( key.state & GLS_DEPTHFUNC_BITS ) != GLS_DEPTHFUNC_GREATER || pipelineDesc.renderState.depthStencilState.depthFunc == ( ( fbInfo.depthFormat == nvrhi::Format::D32S8 ) ? nvrhi::ComparisonFunc::Less : nvrhi::ComparisonFunc::Greater ) );
#endif

	return device->createGraphicsPipeline( pipelineDesc, fbApi );
}

// the list keeps a key that a draw used (O(1) via recordHash)
void PipelineCache::NoteDrawn( const PipelineKey& key )
{
	if( key.framebuffer == nullptr || key.framebuffer->GetApiObject() == nullptr )
	{
		return;
	}
	const idStr program = idRenderBackend::GetRenderProgramId( key.program );
	const char* fbName = key.framebuffer->GetName();
	const pipelineFbFormat_t fbFmt = ExtractFbFormat( key.framebuffer->GetApiObject() );
	const float canonicalSlope = CanonicalSlopeBias( key.slopeBias );
	const int hashKey = HashRecord( key.state, key.depthBias, canonicalSlope, key.preSkinned, fbFmt, fbName, program.c_str() );

	const int existing = FindRecord( key.state, key.depthBias, canonicalSlope, key.preSkinned, fbFmt, fbName, program.c_str(), hashKey );
	if( existing >= 0 )
	{
		records[existing].drawn = true;
		return;
	}

	pipelineRecord_t& r = records.Alloc();
	r.state = key.state;
	r.depthBias = key.depthBias;
	r.slopeBias = canonicalSlope;
	r.fbFormat = fbFmt;
	r.framebuffer = fbName;
	r.program = program;
	r.runsUnused = 0;
	r.preSkinned = key.preSkinned;
	r.drawn = true;
	recordHash.Add( hashKey, records.Num() - 1 );
}

// what the state bits ( GLS_* ), the layouts' numbers and the programs' ids in the file mean: raise it when one of them changes. It
// was the time of compilation, so each new build started with an empty list and waited for every pipeline in play again. A key
// this build does not know is passed over.
// WP-RR7 (T1.3) + WP-SK2: pipelines 4 stores preSkinned alongside canonical (sampleCount, depthFormat, depthReadOnly, colorCount, colorFormats[])
// for portable cross-GPU / lazy-FBO warmup.
static const char* const PIPELINE_LIST_VERSION = "pipelines 4";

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
	// "state depth-bias slope-bias-bits runs-unused pre-skinned sampleCount depthFormat depthReadOnly colorCount [colorFmt0 ...]" "framebuffer" "program"
	idToken framebuffer, program;
	while( src.ReadToken( &token ) && src.ReadToken( &framebuffer ) && src.ReadToken( &program ) )
	{
		const char* p = token.c_str();
		unsigned long long state = 0;
		int depthBias = 0, runsUnused = 0;
		unsigned int slopeBits = 0, preSkinnedVal = 0;
		unsigned int sampleCount = 1, depthFmt = 0, depthRO = 0, colorCount = 0;
		int consumed = 0;
		if( sscanf( p, "%llx %d %x %d %u %u %u %u %u%n", &state, &depthBias, &slopeBits, &runsUnused, &preSkinnedVal, &sampleCount, &depthFmt, &depthRO, &colorCount, &consumed ) != 9 )
		{
			continue;
		}
		if( colorCount > nvrhi::c_MaxRenderTargets )
		{
			continue;
		}
		p += consumed;
		const uint8 preSkinned = ( preSkinnedVal != 0u ) ? 1 : 0;

		pipelineFbFormat_t fbFmt;
		fbFmt.Clear();
		fbFmt.sampleCount = ( uint8 )sampleCount;
		fbFmt.depthFormat = ( uint16 )NormalizeDepthFormatForDevice( ( nvrhi::Format )depthFmt );
		fbFmt.depthReadOnly = ( depthRO != 0u ) ? 1u : 0u;
		fbFmt.colorCount = ( uint8 )colorCount;

		bool fmtOk = true;
		for( unsigned int c = 0; c < colorCount; c++ )
		{
			unsigned int cf = 0;
			int cConsumed = 0;
			if( sscanf( p, "%u%n", &cf, &cConsumed ) != 1 )
			{
				fmtOk = false;
				break;
			}
			fbFmt.colorFormats[c] = ( uint16 )cf;
			p += cConsumed;
		}
		if( !fmtOk )
		{
			continue;
		}

		float slopeBias = 0.0f;
		memcpy( &slopeBias, &slopeBits, sizeof( slopeBias ) );
		slopeBias = CanonicalSlopeBias( slopeBias );

		const int hashKey = HashRecord( state, depthBias, slopeBias, preSkinned, fbFmt, framebuffer.c_str(), program.c_str() );
		if( FindRecord( state, depthBias, slopeBias, preSkinned, fbFmt, framebuffer.c_str(), program.c_str(), hashKey ) < 0 )
		{
			pipelineRecord_t& r = records.Alloc();
			r.state = state;
			r.depthBias = depthBias;
			r.slopeBias = slopeBias;
			r.fbFormat = fbFmt;
			r.framebuffer = framebuffer;
			r.program = program;
			r.runsUnused = runsUnused;
			r.preSkinned = preSkinned;
			r.drawn = false;
			recordHash.Add( hashKey, records.Num() - 1 );
		}
	}
}

void PipelineCache::WriteList( bool endOfRun, bool saveDriverCache )
{
	// before the first level is loaded there is nothing to add, and the file's own lines are not read yet
	if( !listRead || !r_pipelineWarmUp.GetBool() )
	{
		if( ( endOfRun || saveDriverCache ) && deviceManager != nullptr )
		{
			deviceManager->SaveDriverPipelineCache();
		}
		return;
	}
	idAtomicFileStage stage;
	if( stage.BeginRelative( ListName(), "fs_savepath", false ) )
	{
		idFile* file = stage.GetFile();
		bool writeOk = ( file->Printf( "\"%s\"\n", PIPELINE_LIST_VERSION ) > 0 );
		for( int i = 0; writeOk && i < records.Num(); i++ )
		{
			const pipelineRecord_t& r = records[i];
			const int runsUnused = r.drawn ? 0 : ( r.runsUnused + ( endOfRun ? 1 : 0 ) );
			if( runsUnused > 10 )
			{
				continue;
			}
			const float canonicalSlope = CanonicalSlopeBias( r.slopeBias );
			unsigned int slopeBits = 0;
			memcpy( &slopeBits, &canonicalSlope, sizeof( slopeBits ) );
			idStr header = va( "%016llx %d %08x %d %u %u %u %u %u",
							   ( unsigned long long )r.state, r.depthBias, slopeBits, runsUnused,
							   ( unsigned int )r.preSkinned,
							   ( unsigned int )r.fbFormat.sampleCount,
							   ( unsigned int )r.fbFormat.depthFormat,
							   ( unsigned int )r.fbFormat.depthReadOnly,
							   ( unsigned int )r.fbFormat.colorCount );
			for( uint8 c = 0; c < r.fbFormat.colorCount; c++ )
			{
				header += va( " %u", ( unsigned int )r.fbFormat.colorFormats[c] );
			}
			writeOk = ( file->Printf( "\"%s\" \"%s\" \"%s\"\n", header.c_str(), r.framebuffer.c_str(), r.program.c_str() ) > 0 );
		}
		if( !writeOk || !stage.Commit() )
		{
			stage.Abort();
		}
	}
	if( ( endOfRun || saveDriverCache ) && deviceManager != nullptr )
	{
		deviceManager->SaveDriverPipelineCache();
	}
}

namespace
{
	struct dummyFbEntry_t
	{
		pipelineFbFormat_t					fmt;
		nvrhi::FramebufferHandle			fb;
		std::vector<nvrhi::TextureHandle>	textures;
	};

	struct rootSigKey_t
	{
		nvrhi::static_vector<nvrhi::IBindingLayout*, nvrhi::c_MaxBindingLayouts> layouts;
		bool allowInputLayout;

		bool operator==( const rootSigKey_t& rhs ) const
		{
			if( allowInputLayout != rhs.allowInputLayout || layouts.size() != rhs.layouts.size() )
			{
				return false;
			}
			for( size_t i = 0; i < layouts.size(); i++ )
			{
				if( layouts[i] != rhs.layouts[i] )
				{
					return false;
				}
			}
			return true;
		}
	};

	static rootSigKey_t ExtractRootSigKey( const nvrhi::GraphicsPipelineDesc& desc )
	{
		rootSigKey_t rs;
		rs.allowInputLayout = ( desc.inputLayout != nullptr );
		for( const nvrhi::BindingLayoutHandle& bl : desc.bindingLayouts )
		{
			rs.layouts.push_back( bl.Get() );
		}
		return rs;
	}
}

void PipelineCache::WarmUp()
{
	if( !listRead )
	{
		ReadList();
	}
	if( !r_pipelineWarmUp.GetBool() || !device )
	{
		return;
	}

	// Additive core gameplay PSO bootstrap: runs on every WarmUp() (deduped via FindRecord) so
	// both fresh caches and existing pipelines_vulkan.txt warm core, refract, bumpy-env SSR,
	// shadow-atlas, subview (_hdr), A2C, glow, and mirror-view states before play.
	{
		const bool seedPreSkinned = r_skinCompute.GetBool();
		auto addBootstrapRecord = [&]( const pipelineFbFormat_t& fbFmt, const char* fbName, const idStr& progId, uint64 state, int depthBias, float slopeBias, uint8 preSkinned )
		{
			const float canonicalSlope = CanonicalSlopeBias( slopeBias );
			const int hashKey = HashRecord( state, depthBias, canonicalSlope, preSkinned, fbFmt, fbName, progId.c_str() );
			if( FindRecord( state, depthBias, canonicalSlope, preSkinned, fbFmt, fbName, progId.c_str(), hashKey ) >= 0 )
			{
				return;
			}
			pipelineRecord_t& r = records.Alloc();
			r.state = state;
			r.depthBias = depthBias;
			r.slopeBias = canonicalSlope;
			r.fbFormat = fbFmt;
			r.framebuffer = fbName;
			r.program = progId;
			r.runsUnused = 0;
			r.preSkinned = preSkinned;
			r.drawn = false;
			recordHash.Add( hashKey, records.Num() - 1 );
		};

		auto seedBootstrap = [&]( Framebuffer* fb, int builtin, uint64 state )
		{
			if( fb == NULL || fb->GetApiObject() == NULL )
			{
				return;
			}
			const int progIdx = renderProgManager.GetBuiltinProgramIndex( builtin );
			if( progIdx < 0 || !renderProgManager.GetProgramInfo( progIdx ).vs )
			{
				return;
			}
			const pipelineFbFormat_t fbFmt = ExtractFbFormat( fb->GetApiObject() );
			if( !ValidateFbFormat( fbFmt ) )
			{
				return;
			}
			int seedDepthBias = 0;
			float seedSlopeBias = 0.0f;
			if( ( state & GLS_POLYGON_OFFSET ) != 0 )
			{
				float keyDepthBias = r_offsetUnits.GetFloat();
				float keySlopeBias = r_offsetFactor.GetFloat();
#if ID_REVERSED_Z
				if( R_IsReversedDepth( fb ) )
				{
					const float forwardUnits = idMath::Fabs( r_offsetUnits.GetFloat() );
					const float unitsScale = ( forwardUnits > 0.0f ) ? ( r_offsetUnitsReversed.GetFloat() / forwardUnits ) : 1.0f;
					keyDepthBias = DEPTH_CONVENTION_BIAS_SIGN * keyDepthBias * unitsScale;
					keySlopeBias = DEPTH_CONVENTION_BIAS_SIGN * keySlopeBias;
				}
#endif
				seedDepthBias = static_cast<int>( keyDepthBias );
				seedSlopeBias = CanonicalSlopeBias( keySlopeBias );
			}
			const idStr progId = idRenderBackend::GetRenderProgramId( progIdx );
			const char* fbName = fb->GetName();
			addBootstrapRecord( fbFmt, fbName, progId, state, seedDepthBias, seedSlopeBias, 0 );
			if( seedPreSkinned && renderProgManager.HasPreSkinnedVariant( progIdx ) )
			{
				addBootstrapRecord( fbFmt, fbName, progId, state, seedDepthBias, seedSlopeBias, 1 );
			}
		};

		Framebuffer* mainColorFb = ( globalFramebuffers.msaaSamples > 1 && globalFramebuffers.msaaFBO != NULL )
								   ? globalFramebuffers.msaaFBO
								   : globalFramebuffers.hdrFBO;
		Framebuffer* mainDepthFb = ( globalFramebuffers.msaaSamples > 1 && globalFramebuffers.msaaDepthFBO != NULL )
								   ? globalFramebuffers.msaaDepthFBO
								   : globalFramebuffers.hdrDepthFBO;

		auto seedMainAndSubview = [&]( int builtin, uint64 state )
		{
			seedBootstrap( mainColorFb, builtin, state );
			if( mainColorFb != globalFramebuffers.hdrFBO && globalFramebuffers.hdrFBO != NULL )
			{
				seedBootstrap( globalFramebuffers.hdrFBO, builtin, state );
			}
		};

		const uint64 kOpaqueEq = GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL;
		const uint64 kOpaqueLess = GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHFUNC_LESS;
		const uint64 kTransFwd = GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_DEPTHFUNC_LESS | GLS_STENCIL_FUNC_ALWAYS;
		const uint64 kGlassCopy = GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHFUNC_LESS | GLS_DEPTHMASK | GLS_ALPHAMASK;
		const uint64 kGlassNoCopy = GLS_SRCBLEND_ONE | GLS_DSTBLEND_SRC_ALPHA | GLS_DEPTHFUNC_LESS | GLS_DEPTHMASK | GLS_ALPHAMASK;
		const uint64 kRefract = GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHFUNC_LESS | GLS_DEPTHMASK;

		// Depth prepass (depth-only & color+depth FBOs, alpha-tested depth, A2C, and mirror-view depth)
		const int depthBuiltins[] =
		{
			BUILTIN_DEPTH,
			BUILTIN_DEPTH_SKINNED,
			BUILTIN_DEPTH_ONLY,
			BUILTIN_DEPTH_ONLY_SKINNED,
			BUILTIN_DEPTH_INSTANCED,
			BUILTIN_DEPTH_ONLY_INSTANCED
		};
		for( int b : depthBuiltins )
		{
			seedBootstrap( mainDepthFb, b, GLS_DEFAULT );
			seedBootstrap( mainDepthFb, b, GLS_DEFAULT | GLS_CULL_TWOSIDED );
			if( mainDepthFb != globalFramebuffers.hdrDepthFBO )
			{
				seedBootstrap( globalFramebuffers.hdrDepthFBO, b, GLS_DEFAULT );
				seedBootstrap( globalFramebuffers.hdrDepthFBO, b, GLS_DEFAULT | GLS_CULL_TWOSIDED );
			}
			seedBootstrap( mainColorFb, b, GLS_DEFAULT );
			seedBootstrap( mainColorFb, b, GLS_DEFAULT | GLS_ALPHAMASK );
		}
		seedBootstrap( globalFramebuffers.hdrDepthFBO, BUILTIN_DEPTH, GLS_DEFAULT | GLS_MIRROR_VIEW );
		seedBootstrap( globalFramebuffers.hdrDepthFBO, BUILTIN_DEPTH_SKINNED, GLS_DEFAULT | GLS_MIRROR_VIEW );
		seedBootstrap( globalFramebuffers.hdrDepthFBO, BUILTIN_DEPTH_ONLY, GLS_DEFAULT | GLS_MIRROR_VIEW );

		seedBootstrap( mainDepthFb, BUILTIN_TEXTURE_VERTEXCOLOR, GLS_DEFAULT | GLS_ALPHAMASK );
		seedBootstrap( mainDepthFb, BUILTIN_TEXTURE_VERTEXCOLOR, GLS_DEFAULT | GLS_ALPHAMASK | GLS_CULL_TWOSIDED );
		seedBootstrap( mainColorFb, BUILTIN_TEXTURE_VERTEXCOLOR, GLS_DEFAULT | GLS_ALPHAMASK );
		seedBootstrap( mainColorFb, BUILTIN_TEXTURE_VERTEXCOLOR, GLS_DEFAULT | GLS_ALPHAMASK | GLS_CULL_TWOSIDED );
		seedBootstrap( mainColorFb, BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED, GLS_DEFAULT | GLS_ALPHAMASK );
		if( globalFramebuffers.msaaSamples > 1 )
		{
			// 0x20000 (standard MSAA prepass) and 0x20780 (depthOnlyOpaque MSAA prepass with color+alpha masked)
			const uint64 kA2c = GLS_DEFAULT | GLS_ALPHA_TO_COVERAGE;
			const uint64 kA2cDepthOnly = GLS_DEFAULT | GLS_COLORMASK | GLS_ALPHAMASK | GLS_ALPHA_TO_COVERAGE;
			seedBootstrap( mainColorFb, BUILTIN_TEXTURE_VERTEXCOLOR_A2C, kA2c );
			seedBootstrap( mainColorFb, BUILTIN_TEXTURE_VERTEXCOLOR_A2C, kA2c | GLS_CULL_TWOSIDED );
			seedBootstrap( mainColorFb, BUILTIN_TEXTURE_VERTEXCOLOR_A2C, kA2cDepthOnly );
			seedBootstrap( mainColorFb, BUILTIN_TEXTURE_VERTEXCOLOR_A2C, kA2cDepthOnly | GLS_CULL_TWOSIDED );
			seedBootstrap( mainColorFb, BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED_A2C, kA2c );
			seedBootstrap( mainColorFb, BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED_A2C, kA2c | GLS_CULL_TWOSIDED );
			seedBootstrap( mainColorFb, BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED_A2C, kA2cDepthOnly );
			seedBootstrap( mainColorFb, BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED_A2C, kA2cDepthOnly | GLS_CULL_TWOSIDED );
		}

		// WP-SFX5: Cold bootstrap core _msaaGlow / _hdrGlow glow twin states (additive + alpha + opaque + bink)
		Framebuffer* mainGlowFb = ( globalFramebuffers.msaaSamples > 1 && globalFramebuffers.msaaGlowFBO != NULL )
								  ? globalFramebuffers.msaaGlowFBO
								  : globalFramebuffers.hdrGlowFBO;
		if( mainGlowFb != NULL )
		{
			const uint64 kGlowAdd = GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_DEPTHFUNC_LESS;
			const uint64 kGlowAddEq = GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL;
			const uint64 kGlowSrcAlphaAdd = GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_DEPTHFUNC_LESS;
			const uint64 kGlowAlpha = GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_DEPTHMASK | GLS_DEPTHFUNC_LESS;
			const uint64 kBinkOpaque = GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHFUNC_LESS | GLS_DEPTHMASK; // 0x40; | TWOSIDED = 0x10040
			const int glowBuiltins[] =
			{
				BUILTIN_TEXTURE_VERTEXCOLOR_GLOW,
				BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED_GLOW,
				BUILTIN_TEXTURE_VERTEXCOLOR_EMISSIVE_GLOW,
				BUILTIN_TEXTURE_VERTEXCOLOR_EMISSIVE_SKINNED_GLOW,
				BUILTIN_TEXTURE_VERTEXCOLOR_FOG_GLOW,
				BUILTIN_TEXTURE_VERTEXCOLOR_EMISSIVE_FOG_GLOW,
				BUILTIN_TEXTURE_VERTEXCOLOR_EMISSIVE_SKINNED_FOG_GLOW
			};
			for( int b : glowBuiltins )
			{
				seedBootstrap( mainGlowFb, b, kGlowAdd );
				seedBootstrap( mainGlowFb, b, kGlowAdd | GLS_CULL_TWOSIDED );
				seedBootstrap( mainGlowFb, b, kGlowAddEq );
				seedBootstrap( mainGlowFb, b, kGlowAddEq | GLS_CULL_TWOSIDED );
				seedBootstrap( mainGlowFb, b, kGlowSrcAlphaAdd );
				seedBootstrap( mainGlowFb, b, kGlowAlpha );
				seedBootstrap( mainGlowFb, b, kOpaqueEq );
			}
			seedBootstrap( mainGlowFb, BUILTIN_BINK_GLOW, kBinkOpaque );
			seedBootstrap( mainGlowFb, BUILTIN_BINK_GLOW, kBinkOpaque | GLS_CULL_TWOSIDED );
			seedBootstrap( mainGlowFb, BUILTIN_BINK_GLOW, kGlowAdd );
			seedBootstrap( mainGlowFb, BUILTIN_BINK_GLOW, kGlowAlpha );
			if( mainGlowFb != globalFramebuffers.hdrGlowFBO && globalFramebuffers.hdrGlowFBO != NULL )
			{
				seedBootstrap( globalFramebuffers.hdrGlowFBO, BUILTIN_TEXTURE_VERTEXCOLOR_GLOW, kGlowAdd );
				seedBootstrap( globalFramebuffers.hdrGlowFBO, BUILTIN_TEXTURE_VERTEXCOLOR_GLOW, kGlowAddEq );
				seedBootstrap( globalFramebuffers.hdrGlowFBO, BUILTIN_TEXTURE_VERTEXCOLOR_GLOW, kGlowSrcAlphaAdd );
				seedBootstrap( globalFramebuffers.hdrGlowFBO, BUILTIN_TEXTURE_VERTEXCOLOR_GLOW, kGlowAlpha );
				seedBootstrap( globalFramebuffers.hdrGlowFBO, BUILTIN_TEXTURE_VERTEXCOLOR_EMISSIVE_GLOW, kGlowAdd );
				seedBootstrap( globalFramebuffers.hdrGlowFBO, BUILTIN_TEXTURE_VERTEXCOLOR_EMISSIVE_GLOW, kGlowAddEq );
				seedBootstrap( globalFramebuffers.hdrGlowFBO, BUILTIN_TEXTURE_VERTEXCOLOR_EMISSIVE_GLOW, kGlowSrcAlphaAdd );
				seedBootstrap( globalFramebuffers.hdrGlowFBO, BUILTIN_TEXTURE_VERTEXCOLOR_EMISSIVE_SKINNED_GLOW, kGlowAdd );
				seedBootstrap( globalFramebuffers.hdrGlowFBO, BUILTIN_TEXTURE_VERTEXCOLOR_EMISSIVE_SKINNED_GLOW, kGlowAddEq );
				seedBootstrap( globalFramebuffers.hdrGlowFBO, BUILTIN_TEXTURE_VERTEXCOLOR_EMISSIVE_SKINNED_GLOW, kGlowSrcAlphaAdd );
				seedBootstrap( globalFramebuffers.hdrGlowFBO, BUILTIN_BINK_GLOW, kBinkOpaque | GLS_CULL_TWOSIDED );
			}
		}

		// Shadow atlas
		const int shadowBuiltins[] =
		{
			BUILTIN_DEPTH_ONLY,
			BUILTIN_DEPTH_ONLY_SKINNED,
			BUILTIN_DEPTH_ONLY_INSTANCED,
			BUILTIN_DEPTH,
			BUILTIN_DEPTH_SKINNED
		};
		for( int b : shadowBuiltins )
		{
			seedBootstrap( globalFramebuffers.shadowAtlasFBO, b, GLS_DEFAULT );
			seedBootstrap( globalFramebuffers.shadowAtlasFBO, b, GLS_DEFAULT | GLS_CULL_TWOSIDED );
		}

		// G-buffer + SSR G-buffer (standard + mirror view)
		const int gbufBuiltins[] =
		{
			BUILTIN_SMALL_GEOMETRY_BUFFER,
			BUILTIN_SMALL_GEOMETRY_BUFFER_SKINNED,
			BUILTIN_SSR_GBUFFER,
			BUILTIN_SSR_GBUFFER_SKINNED,
			BUILTIN_SSR_GBUFFER_DSET,
			BUILTIN_SSR_GBUFFER_SKINNED_DSET,
			BUILTIN_SSR_GBUFFER_XSET,
			BUILTIN_SSR_GBUFFER_SKINNED_XSET
		};
		for( int b : gbufBuiltins )
		{
			seedBootstrap( globalFramebuffers.geometryBufferFBO, b, kOpaqueEq );
			seedBootstrap( globalFramebuffers.geometryBufferFBO, b, kOpaqueEq | GLS_CULL_TWOSIDED );
			seedBootstrap( globalFramebuffers.geometryBufferFBO, b, kOpaqueLess );
			seedBootstrap( globalFramebuffers.geometryBufferFBO, b, kOpaqueEq | GLS_MIRROR_VIEW );
			seedBootstrap( globalFramebuffers.geometryBufferFBO, b, kOpaqueEq | GLS_CULL_TWOSIDED | GLS_MIRROR_VIEW );
		}

		// Forward+ opaque & Ambient IBL (main + 1x _hdr subviews)
		const int forwardOpaqueBuiltins[] =
		{
			BUILTIN_FORWARD_DEF,
			BUILTIN_FORWARD_SKINNED_DEF,
			BUILTIN_FORWARD_LIGHTGRID_DEF,
			BUILTIN_FORWARD_LIGHTGRID_SKINNED_DEF,
			BUILTIN_FORWARD_XSSR,
			BUILTIN_FORWARD_SKINNED_XSSR,
			BUILTIN_FORWARD_LIGHTGRID_XSSR,
			BUILTIN_FORWARD_LIGHTGRID_SKINNED_XSSR,
			BUILTIN_AMBIENT_LIGHTING_IBL,
			BUILTIN_AMBIENT_LIGHTING_IBL_SKINNED,
			BUILTIN_AMBIENT_LIGHTING_IBL_DEF,
			BUILTIN_AMBIENT_LIGHTING_IBL_SKINNED_DEF,
			BUILTIN_AMBIENT_LIGHTGRID_IBL_DEF,
			BUILTIN_AMBIENT_LIGHTGRID_IBL_SKINNED_DEF
		};
		for( int b : forwardOpaqueBuiltins )
		{
			seedMainAndSubview( b, kOpaqueEq );
			seedMainAndSubview( b, kOpaqueEq | GLS_CULL_TWOSIDED );
		}

		// Forward+ translucent (main + 1x _hdr subviews)
		seedMainAndSubview( BUILTIN_FORWARD_TRANSLUCENT_DEF, kTransFwd );
		seedMainAndSubview( BUILTIN_FORWARD_TRANSLUCENT_DEF, kTransFwd | GLS_CULL_TWOSIDED );
		seedMainAndSubview( BUILTIN_FORWARD_TRANSLUCENT_SKINNED_DEF, kTransFwd );
		seedMainAndSubview( BUILTIN_FORWARD_TRANSLUCENT_SKINNED_DEF, kTransFwd | GLS_CULL_TWOSIDED );

		// Glass PBR (main + 1x _hdr subviews)
		const int glassBuiltins[] = { BUILTIN_GLASS_PBR, BUILTIN_GLASS_PBR_FOG };
		for( int b : glassBuiltins )
		{
			seedMainAndSubview( b, kGlassCopy | GLS_CULL_FRONTSIDED );
			seedMainAndSubview( b, kGlassCopy | GLS_CULL_BACKSIDED );
			seedMainAndSubview( b, kGlassCopy | GLS_CULL_TWOSIDED );
			seedMainAndSubview( b, kGlassNoCopy | GLS_CULL_FRONTSIDED );
			seedMainAndSubview( b, kGlassNoCopy | GLS_CULL_BACKSIDED );
			seedMainAndSubview( b, kGlassNoCopy | GLS_CULL_TWOSIDED );
		}

		// Refract (DrawRefractPass: ONE/ZERO + DEPTHFUNC_LESS + DEPTHMASK, optional polygonOffset)
		const int refractMainBuiltins[] =
		{
			BUILTIN_REFRACT,
			BUILTIN_REFRACT_FOG,
			BUILTIN_REFRACT_MIRROR,
			BUILTIN_REFRACT_MIRROR_FOG
		};
		for( int b : refractMainBuiltins )
		{
			seedMainAndSubview( b, kRefract | GLS_CULL_FRONTSIDED );
			seedMainAndSubview( b, kRefract | GLS_CULL_BACKSIDED );
			seedMainAndSubview( b, kRefract | GLS_CULL_TWOSIDED );
		}
		const int refractPolyBuiltins[] = { BUILTIN_REFRACT, BUILTIN_REFRACT_FOG };
		for( int b : refractPolyBuiltins )
		{
			seedMainAndSubview( b, kRefract | GLS_POLYGON_OFFSET | GLS_CULL_FRONTSIDED );
			seedMainAndSubview( b, kRefract | GLS_POLYGON_OFFSET | GLS_CULL_BACKSIDED );
			seedMainAndSubview( b, kRefract | GLS_POLYGON_OFFSET | GLS_CULL_TWOSIDED );
		}
		const int refractSkinnedBuiltins[] = { BUILTIN_REFRACT_SKINNED, BUILTIN_REFRACT_SKINNED_FOG };
		for( int b : refractSkinnedBuiltins )
		{
			seedBootstrap( mainColorFb, b, kRefract | GLS_CULL_FRONTSIDED );
			seedBootstrap( mainColorFb, b, kRefract | GLS_CULL_BACKSIDED );
			seedBootstrap( mainColorFb, b, kRefract | GLS_CULL_TWOSIDED );
		}

		// Bumpy environment & SSR (0x48 additive, 0x44e dst_alpha+maskAlpha, 0x144e + polygonOffset)
		const uint64 kBumpyAdd = GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_DEPTHFUNC_LESS;
		const uint64 kBumpyDstAlpha = GLS_SRCBLEND_DST_ALPHA | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_ALPHAMASK | GLS_DEPTHFUNC_LESS;
		const uint64 kBumpyDstAlphaPoly = kBumpyDstAlpha | GLS_POLYGON_OFFSET;
		const int bumpyEnvBuiltins[] =
		{
			BUILTIN_BUMPY_ENVIRONMENT,
			BUILTIN_BUMPY_ENVIRONMENT2,
			BUILTIN_BUMPY_ENVIRONMENT2_SSR
		};
		for( int b : bumpyEnvBuiltins )
		{
			seedMainAndSubview( b, kBumpyAdd );
			seedMainAndSubview( b, kBumpyDstAlpha );
			seedMainAndSubview( b, kBumpyDstAlphaPoly );
			seedBootstrap( mainColorFb, b, kBumpyAdd | GLS_CULL_TWOSIDED );
			seedBootstrap( mainColorFb, b, kBumpyDstAlpha | GLS_CULL_TWOSIDED );
		}
		const int bumpyEnvSkinnedBuiltins[] =
		{
			BUILTIN_BUMPY_ENVIRONMENT_SKINNED,
			BUILTIN_BUMPY_ENVIRONMENT2_SKINNED,
			BUILTIN_BUMPY_ENVIRONMENT2_SSR_SKINNED
		};
		for( int b : bumpyEnvSkinnedBuiltins )
		{
			seedBootstrap( mainColorFb, b, kBumpyAdd );
			seedBootstrap( mainColorFb, b, kBumpyDstAlpha );
		}

		// Shadow-atlas interactions (_DEF at ruled defaults, _FOG_DEF for post-fog translucents, plain for non-default configs)
		const uint64 kInterEq = GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL;
		const uint64 kInterLess = GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_DEPTHFUNC_LESS;
		const int shadowAtlasDefBuiltins[] =
		{
			BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_DEF,
			BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_DEF,
			BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_DEF,
			BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_DEF,
			BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_DEF,
			BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_DEF
		};
		for( int b : shadowAtlasDefBuiltins )
		{
			seedMainAndSubview( b, kInterEq );
			seedMainAndSubview( b, kInterLess );
		}
		seedMainAndSubview( BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_DEF, kInterEq | GLS_CULL_TWOSIDED );
		seedMainAndSubview( BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_DEF, kInterEq | GLS_CULL_TWOSIDED );
		seedMainAndSubview( BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_DEF, kInterEq | GLS_CULL_TWOSIDED );

		const int shadowAtlasFogDefBuiltins[] =
		{
			BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_FOG_DEF,
			BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT_SKINNED_FOG_DEF,
			BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_FOG_DEF,
			BUILTIN_INTERACTION_SHADOW_ATLAS_POINT_SKINNED_FOG_DEF,
			BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_FOG_DEF,
			BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL_SKINNED_FOG_DEF
		};
		for( int b : shadowAtlasFogDefBuiltins )
		{
			seedBootstrap( mainColorFb, b, kInterLess );
		}

		const int shadowAtlasPlainBuiltins[] =
		{
			BUILTIN_INTERACTION_SHADOW_ATLAS_SPOT,
			BUILTIN_INTERACTION_SHADOW_ATLAS_POINT,
			BUILTIN_INTERACTION_SHADOW_ATLAS_PARALLEL
		};
		for( int b : shadowAtlasPlainBuiltins )
		{
			seedBootstrap( mainColorFb, b, kInterEq );
			seedBootstrap( mainColorFb, b, kInterLess );
		}

		// Texture color stage blends: 0x44e (dst_alpha add), 0x10042 (filter twoSided), 0x3c0 (maskColor alpha-write), alpha & additive
		const uint64 kStageFilterTwoSided = GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_CULL_TWOSIDED;
		const uint64 kStageMaskAlphaWrite = GLS_COLORMASK | GLS_DEPTHMASK;
		const uint64 kStageAlpha = GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_DEPTHMASK | GLS_DEPTHFUNC_LESS;
		seedMainAndSubview( BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED, kBumpyDstAlpha );
		seedMainAndSubview( BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED, kStageFilterTwoSided );
		seedMainAndSubview( BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED, kStageMaskAlphaWrite );
		seedMainAndSubview( BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED, kStageAlpha );
		seedMainAndSubview( BUILTIN_TEXTURE_VERTEXCOLOR_SKINNED, kBumpyAdd );
		seedBootstrap( mainColorFb, BUILTIN_TEXTURE_VERTEXCOLOR, kStageMaskAlphaWrite );
		seedBootstrap( mainColorFb, BUILTIN_TEXTURE_VERTEXCOLOR, kStageMaskAlphaWrite | GLS_POLYGON_OFFSET );
		seedBootstrap( mainColorFb, BUILTIN_TEXTURE_VERTEXCOLOR, kStageFilterTwoSided );
		seedBootstrap( mainColorFb, BUILTIN_TEXTURE_VERTEXCOLOR, kStageAlpha );

		// Mirror view (GLS_MIRROR_VIEW on _hdr)
		const int mirrorOpaqueBuiltins[] =
		{
			BUILTIN_FORWARD_DEF,
			BUILTIN_FORWARD_LIGHTGRID_DEF,
			BUILTIN_FORWARD_LIGHTGRID_SKINNED_DEF,
			BUILTIN_AMBIENT_LIGHTGRID_IBL_DEF,
			BUILTIN_AMBIENT_LIGHTGRID_IBL_SKINNED_DEF
		};
		for( int b : mirrorOpaqueBuiltins )
		{
			seedBootstrap( globalFramebuffers.hdrFBO, b, kOpaqueEq | GLS_MIRROR_VIEW );
			seedBootstrap( globalFramebuffers.hdrFBO, b, kOpaqueEq | GLS_CULL_TWOSIDED | GLS_MIRROR_VIEW );
		}
		seedBootstrap( globalFramebuffers.hdrFBO, BUILTIN_GLASS_PBR, kGlassCopy | GLS_CULL_FRONTSIDED | GLS_MIRROR_VIEW );
		seedBootstrap( globalFramebuffers.hdrFBO, BUILTIN_GLASS_PBR, kGlassCopy | GLS_CULL_BACKSIDED | GLS_MIRROR_VIEW );
		seedBootstrap( globalFramebuffers.hdrFBO, BUILTIN_GLASS_PBR, kGlassCopy | GLS_CULL_TWOSIDED | GLS_MIRROR_VIEW );
		seedBootstrap( globalFramebuffers.hdrFBO, BUILTIN_GLASS_PBR, kGlassNoCopy | GLS_CULL_FRONTSIDED | GLS_MIRROR_VIEW );
		seedBootstrap( globalFramebuffers.hdrFBO, BUILTIN_GLASS_PBR, kGlassNoCopy | GLS_CULL_TWOSIDED | GLS_MIRROR_VIEW );
		seedBootstrap( globalFramebuffers.hdrFBO, BUILTIN_REFRACT, kRefract | GLS_CULL_FRONTSIDED | GLS_MIRROR_VIEW );
		seedBootstrap( globalFramebuffers.hdrFBO, BUILTIN_REFRACT, kRefract | GLS_CULL_BACKSIDED | GLS_MIRROR_VIEW );
		seedBootstrap( globalFramebuffers.hdrFBO, BUILTIN_REFRACT, kRefract | GLS_CULL_TWOSIDED | GLS_MIRROR_VIEW );
	}

	if( records.Num() == 0 )
	{
		return;
	}

	const uint8 activeMsaaSamples = ( globalFramebuffers.msaaSamples > 1 ) ? ( uint8 )globalFramebuffers.msaaSamples : 1u;
	uint16 activeHdrColorFmt = 0;
	if( globalFramebuffers.hdrFBO != NULL && globalFramebuffers.hdrFBO->GetApiObject() != NULL )
	{
		const pipelineFbFormat_t hdrFmt = ExtractFbFormat( globalFramebuffers.hdrFBO->GetApiObject() );
		if( hdrFmt.colorCount > 0 )
		{
			activeHdrColorFmt = hdrFmt.colorFormats[0];
		}
	}

	idHashIndex programHash;
	idStrList programs;
	for( int i = 0; i < idRenderBackend::GetNumRenderPrograms(); i++ )
	{
		programs.Append( idRenderBackend::GetRenderProgramId( i ) );
		programHash.Add( programHash.GenerateKey( programs[i] ), i );
	}

	const uint64 start = Sys_Microseconds();
	const int softErrBefore = DefaultMessageCallback::GetInstance().GetTotalSoftErrors();
	int made = 0;
	int madeLazy = 0;
	int adopted = 0;
	int passedOver = 0;

	struct warmupWorkItem_t
	{
		PipelineKey					key;
		warmedPipelineKey_t			warmedKey;
		nvrhi::GraphicsPipelineDesc	desc;
		nvrhi::IFramebuffer*		fbApi;
		bool						isRealFb;
		bool						compiledInPhase1;
	};

	std::vector<dummyFbEntry_t> dummyFbos;
	auto getOrCreateDummyFb = [&]( const pipelineFbFormat_t& fmt ) -> nvrhi::IFramebuffer*
	{
		for( const dummyFbEntry_t& entry : dummyFbos )
		{
			if( entry.fmt == fmt )
			{
				return entry.fb.Get();
			}
		}

		dummyFbEntry_t created;
		created.fmt = fmt;

		nvrhi::FramebufferDesc fbDesc;
		const nvrhi::TextureDimension dim = ( fmt.sampleCount > 1 ) ? nvrhi::TextureDimension::Texture2DMS : nvrhi::TextureDimension::Texture2D;
		for( uint8 c = 0; c < fmt.colorCount; c++ )
		{
			nvrhi::TextureDesc td;
			td.dimension = dim;
			td.width = 1;
			td.height = 1;
			td.mipLevels = 1;
			td.arraySize = 1;
			td.sampleCount = fmt.sampleCount;
			td.format = ( nvrhi::Format )fmt.colorFormats[c];
			td.isRenderTarget = true;
			td.initialState = nvrhi::ResourceStates::RenderTarget;
			td.keepInitialState = true;
			td.debugName = "WarmupDummyColor";
			nvrhi::TextureHandle tex = device->createTexture( td );
			if( !tex )
			{
				return nullptr;
			}
			created.textures.push_back( tex );
			fbDesc.addColorAttachment( tex );
		}
		if( fmt.depthFormat != ( uint16 )nvrhi::Format::UNKNOWN )
		{
			nvrhi::TextureDesc dd;
			dd.dimension = dim;
			dd.width = 1;
			dd.height = 1;
			dd.mipLevels = 1;
			dd.arraySize = 1;
			dd.sampleCount = fmt.sampleCount;
			dd.format = ( nvrhi::Format )fmt.depthFormat;
			dd.isRenderTarget = true;
			dd.initialState = nvrhi::ResourceStates::DepthWrite;
			dd.keepInitialState = true;
			dd.debugName = "WarmupDummyDepth";
			nvrhi::TextureHandle dtex = device->createTexture( dd );
			if( !dtex )
			{
				return nullptr;
			}
			created.textures.push_back( dtex );
			fbDesc.setDepthAttachment( dtex );
			fbDesc.depthAttachment.setReadOnly( fmt.depthReadOnly != 0 );
		}
		created.fb = device->createFramebuffer( fbDesc );
		if( !created.fb )
		{
			return nullptr;
		}
		nvrhi::IFramebuffer* result = created.fb.Get();
		dummyFbos.push_back( std::move( created ) );
		return result;
	};

	// =========================================================================
	// Phase 1 (Main Thread): resolve programs/FBOs (real or 1x1 dummy), build
	// work array, and on DX12 pre-populate rootsigCache with one valid PSO per
	// unique (bindingLayouts[], allowInputLayout) signature held alive across Phase 2.
	// =========================================================================
	std::vector<warmupWorkItem_t> work;
	work.reserve( ( size_t )records.Num() );
	idHashIndex queuedRealHash;
	idHashIndex queuedLazyHash;

	{
		DefaultMessageCallback::ScopedSoftErrors phase1SoftGuard;
		const bool skinComputeEnabled = r_skinCompute.GetBool();

		for( int i = 0; i < records.Num(); i++ )
		{
			const pipelineRecord_t& r = records[i];
			if( r.preSkinned != 0 && !skinComputeEnabled )
			{
				passedOver++;
				continue;
			}
			int program = -1;
			const int nameKey = programHash.GenerateKey( r.program );
			for( int p = programHash.First( nameKey ); p != -1; p = programHash.Next( p ) )
			{
				if( programs[p] == r.program )
				{
					program = p;		// of twins the first made, the last found
				}
			}
			const bool validProgram = ( program != -1 ) &&
									  ( r.preSkinned != 0
										? renderProgManager.HasPreSkinnedVariant( program )
										: ( renderProgManager.GetProgramInfo( program ).vs != nullptr ) );
			if( !validProgram )
			{
				passedOver++;
				continue;
			}

			pipelineFbFormat_t fbFmt = r.fbFormat;
			fbFmt.depthFormat = ( uint16 )NormalizeDepthFormatForDevice( ( nvrhi::Format )fbFmt.depthFormat );
			if( !ValidateFbFormat( fbFmt ) )
			{
				passedOver++;
				continue;
			}

			Framebuffer* realFb = Framebuffer::Find( r.framebuffer );
			bool useRealFb = ( realFb != NULL && realFb->GetApiObject() != NULL && ExtractFbFormat( realFb->GetApiObject() ) == fbFmt );

			nvrhi::IFramebuffer* fbApi = nullptr;
			const float canonicalSlope = CanonicalSlopeBias( r.slopeBias );
			PipelineKey key = {};
			key.state = r.state;
			key.program = program;
			key.depthBias = r.depthBias;
			key.slopeBias = canonicalSlope;
			key.framebuffer = useRealFb ? realFb : nullptr;
			key.preSkinned = r.preSkinned;

			warmedPipelineKey_t wkey;
			wkey.state = r.state;
			wkey.program = program;
			wkey.depthBias = r.depthBias;
			wkey.slopeBias = canonicalSlope;
			wkey.preSkinned = r.preSkinned;
			wkey.fbFormat = fbFmt;

			if( useRealFb )
			{
				const std::size_t h = std::hash<PipelineKey> {}( key );
				bool held = false;
				for( int p = pipelineHash.First( ( int )h ); p >= 0 && !held; p = pipelineHash.Next( p ) )
				{
					held = ( pipelines[p].key == key );
				}
				if( held )
				{
					continue;
				}
				// Promote an already format-warmed PSO (e.g. preserved across FBO resize / AA toggle)
				// directly into pipelines[] without recompiling.
				if( warmedByFormat.Num() > 0 )
				{
					const int wh = HashWarmedKey( wkey );
					bool promoted = false;
					for( int w = warmedHash.First( wh ); w >= 0; w = warmedHash.Next( w ) )
					{
						if( warmedByFormat[w].key == wkey )
						{
							const pipelineEntry_t entry = { key, fbFmt, warmedByFormat[w].pipeline, false };
							pipelineHash.Add( ( int )h, pipelines.Append( entry ) );
							adopted++;
							promoted = true;
							break;
						}
					}
					if( promoted )
					{
						continue;
					}
				}
				for( int q = queuedRealHash.First( ( int )h ); q >= 0 && !held; q = queuedRealHash.Next( q ) )
				{
					held = ( work[q].isRealFb && work[q].key == key );
				}
				if( held )
				{
					continue;
				}
				fbApi = realFb->GetApiObject();
			}
			else
			{
				// Skip dummy-FBO warmup for records whose AA sample count or HDR color format does not
				// match the currently active render-target configuration.
				if( ( fbFmt.sampleCount > 1u && fbFmt.sampleCount != activeMsaaSamples )
						|| ( activeMsaaSamples <= 1u && r.framebuffer.Icmpn( "_msaa", 5 ) == 0 )
						|| ( activeHdrColorFmt != 0 && fbFmt.colorCount > 0
							 && ( r.framebuffer == "_hdr" || r.framebuffer == "_hdrGlow"
								  || r.framebuffer == "_msaa" || r.framebuffer == "_msaaGlow" )
							 && fbFmt.colorFormats[0] != activeHdrColorFmt ) )
				{
					passedOver++;
					continue;
				}

				const int wh = HashWarmedKey( wkey );
				bool held = false;
				for( int w = warmedHash.First( wh ); w >= 0 && !held; w = warmedHash.Next( w ) )
				{
					held = ( warmedByFormat[w].key == wkey );
				}
				if( held )
				{
					continue;
				}
				for( int q = queuedLazyHash.First( wh ); q >= 0 && !held; q = queuedLazyHash.Next( q ) )
				{
					held = ( !work[q].isRealFb && work[q].warmedKey == wkey );
				}
				if( held )
				{
					continue;
				}
				fbApi = getOrCreateDummyFb( fbFmt );
				if( fbApi == nullptr )
				{
					passedOver++;
					continue;
				}
			}

			warmupWorkItem_t item;
			item.key = key;
			item.warmedKey = wkey;
			item.fbApi = fbApi;
			item.isRealFb = useRealFb;
			item.compiledInPhase1 = false;
			if( !BuildPipelineDesc( key, fbApi->getFramebufferInfo(), item.desc ) )
			{
				passedOver++;
				continue;
			}

			const int workIdx = ( int )work.size();
			work.push_back( std::move( item ) );
			if( useRealFb )
			{
				queuedRealHash.Add( ( int )std::hash<PipelineKey> {}( key ), workIdx );
			}
			else
			{
				queuedLazyHash.Add( HashWarmedKey( wkey ), workIdx );
			}
		}
	}

	int numThreads = r_psoWarmupThreads.GetInteger();
	if( numThreads <= 0 )
	{
		const unsigned int hw = std::thread::hardware_concurrency();
		numThreads = ( hw > 1u ) ? ( int )hw : 1;
	}
	numThreads = idMath::ClampInt( 1, 32, numThreads );
	if( ( int )work.size() < 2 )
	{
		numThreads = 1;
	}
	// NVRHI's D3D12 Device::buildRootSignature() accesses m_Resources.rootsigCache[hash] via
	// non-const std::unordered_map::operator[] (UB under concurrent calls even in Release builds).
	// Serialize D3D12 warmup unconditionally; Vulkan createGraphicsPipeline runs fully parallel.
	if( device->getGraphicsAPI() == nvrhi::GraphicsAPI::D3D12 )
	{
		numThreads = 1;
	}

	std::vector<nvrhi::GraphicsPipelineHandle> results( work.size() );
	std::vector<nvrhi::GraphicsPipelineHandle> phase1RootSigKeepAlive;

	// D3D12 zero-submodule-edit rootsigCache pre-warm: compile one VALID PSO per unique
	// (bindingLayouts[], allowInputLayout) signature serially on the main thread and hold
	// its handle alive across Phase 2 so m_Resources.rootsigCache never inserts or erases concurrently.
	if( device->getGraphicsAPI() == nvrhi::GraphicsAPI::D3D12 && numThreads > 1 && !work.empty() )
	{
		DefaultMessageCallback::ScopedSoftErrors rsSoftGuard;
		std::vector<rootSigKey_t> populatedRootSigs;
		for( size_t i = 0; i < work.size(); i++ )
		{
			const rootSigKey_t sig = ExtractRootSigKey( work[i].desc );
			bool populated = false;
			for( const rootSigKey_t& existing : populatedRootSigs )
			{
				if( existing == sig )
				{
					populated = true;
					break;
				}
			}
			if( !populated )
			{
				work[i].compiledInPhase1 = true;
				results[i] = device->createGraphicsPipeline( work[i].desc, work[i].fbApi );
				if( results[i] != nullptr )
				{
					phase1RootSigKeepAlive.push_back( results[i] );
					populatedRootSigs.push_back( sig );
				}
			}
		}
	}

	// =========================================================================
	// Phase 2 (Workers): parallel device->createGraphicsPipeline into disjoint
	// results[idx] under thread-local ScopedSoftErrors (zero shared cache mutation).
	// =========================================================================
	std::vector<size_t> pendingIndices;
	pendingIndices.reserve( work.size() );
	for( size_t i = 0; i < work.size(); i++ )
	{
		if( !work[i].compiledInPhase1 )
		{
			pendingIndices.push_back( i );
		}
	}

	const int actualThreads = ( pendingIndices.size() > 1 ) ? Min( numThreads, ( int )pendingIndices.size() ) : 1;
	if( !pendingIndices.empty() )
	{
		if( actualThreads <= 1 )
		{
			DefaultMessageCallback::ScopedSoftErrors softGuard;
			for( size_t idx : pendingIndices )
			{
				results[idx] = device->createGraphicsPipeline( work[idx].desc, work[idx].fbApi );
			}
		}
		else
		{
			std::atomic<size_t> nextCursor( 0 );
			auto workerFn = [&]()
			{
				DefaultMessageCallback::ScopedSoftErrors softGuard;
				for( ;; )
				{
					const size_t pos = nextCursor.fetch_add( 1, std::memory_order_relaxed );
					if( pos >= pendingIndices.size() )
					{
						break;
					}
					const size_t idx = pendingIndices[pos];
					results[idx] = device->createGraphicsPipeline( work[idx].desc, work[idx].fbApi );
				}
			};

			std::vector<std::thread> workers;
			workers.reserve( ( size_t )( actualThreads - 1 ) );
			for( int t = 1; t < actualThreads; t++ )
			{
				workers.emplace_back( [&]()
				{
					Sys_DisableCurrentThreadEcoQoS();
					workerFn();
				} );
			}
			workerFn();
			for( std::thread& th : workers )
			{
				th.join();
			}
		}
	}

	// =========================================================================
	// Phase 3 (Main Thread): commit compiled PSOs into pipelines/warmedByFormat,
	// release phase1RootSigKeepAlive and temporary 1x1 dummy FBOs.
	// =========================================================================
	for( size_t i = 0; i < work.size(); i++ )
	{
		if( !results[i] )
		{
			passedOver++;
			continue;
		}
		if( work[i].isRealFb )
		{
			const std::size_t h = std::hash<PipelineKey> {}( work[i].key );
			const pipelineEntry_t entry = { work[i].key, work[i].warmedKey.fbFormat, results[i], false };
			pipelineHash.Add( ( int )h, pipelines.Append( entry ) );
		}
		else
		{
			const int wh = HashWarmedKey( work[i].warmedKey );
			const warmedPipelineEntry_t wentry = { work[i].warmedKey, results[i] };
			warmedHash.Add( wh, warmedByFormat.Append( wentry ) );
			madeLazy++;
		}
		made++;
	}

	phase1RootSigKeepAlive.clear();
	dummyFbos.clear();

	const int softErrors = DefaultMessageCallback::GetInstance().GetTotalSoftErrors() - softErrBefore;
	if( made > 0 || adopted > 0 || passedOver > 0 )
	{
		common->Printf( "pipelines: %d made before play (%d lazy-format, %d adopted) in %d ms using %d thread(s), %d passed over (%d soft errors)\n",
						made, madeLazy, adopted, ( int )( ( Sys_Microseconds() - start ) / 1000 ), actualThreads, passedOver, softErrors );
	}
	if( made > 0 )
	{
		WriteList( false, true );
	}
}


void PipelineCache::GetRenderState( uint64 stateBits, const PipelineKey& key, const nvrhi::FramebufferInfo& fbInfo, nvrhi::RenderState& renderState )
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
			rasterizationState.depthBiasClamp = ( allowBiasClamp && ( key.depthBias > 0 || key.slopeBias > 0.0f ) && fbInfo.depthFormat == nvrhi::Format::D32S8 ) ? 0.005f : 0.0f;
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
	if( fbInfo.colorFormats.size() > 1 )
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
		const bool reversed = ( fbInfo.depthFormat == nvrhi::Format::D32S8 );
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
