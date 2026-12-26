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
#include "renderer/Passes/FractalMaterialPass.h"
#include "renderer/Passes/MipMapGenPass.h"

namespace
{
static int16 R_DivRoundEvenQ12( int64 num, int64 den )
{
	if( den <= 0 || num == 0 )
	{
		return 0;
	}
	const int64 sign = ( num < 0 ) ? -1 : 1;
	const uint64 absNum = ( uint64 )( num < 0 ? -num : num );
	const uint64 absDen = ( uint64 )den;
	uint64 q = absNum / absDen;
	const uint64 r = absNum % absDen;
	const uint64 twiceR = r * 2ULL;
	if( twiceR > absDen || ( twiceR == absDen && ( q & 1ULL ) != 0ULL ) )
	{
		q++;
	}
	return ( int16 )( sign * ( int64 )q );
}

static bool FractalKeysEqual( const fractalKey_t& a, const fractalKey_t& b )
{
	return memcmp( &a, &b, sizeof( fractalKey_t ) ) == 0;
}

static bool FractalCandidateLess( const fractalKey_t& aKey, uint32 aDecl, const fractalKey_t& bKey, uint32 bDecl )
{
	if( aDecl != bDecl )
	{
		return aDecl < bDecl;
	}
	return memcmp( &aKey, &bKey, sizeof( fractalKey_t ) ) < 0;
}

struct fractalCandidate_t
{
	fractalKey_t	key;
	uint32			lowestDeclIndex;
};
} // namespace

fractalKey_t FractalMaterialPass::DeriveKey( const fractalDecl_t& decl, int timeMs, int quality )
{
	fractalKey_t key = {};
	if( quality <= 0 )
	{
		return key;
	}

	const int clampedQuality = idMath::ClampInt( 1, 2, quality );
	const int side = ( clampedQuality == 1 ) ? 128 : 256;
	const int maxIters = ( clampedQuality == 1 ) ? 16 : 32;
	const uint64 intervalMs = ( clampedQuality == 1 ) ? 100ULL : 50ULL;

	key.center[0] = decl.center[0];
	key.center[1] = decl.center[1];
	key.halfSpan = decl.halfSpan;
	key.side = ( uint16 )side;
	key.mode = decl.mode;
	key.palette = decl.palette;
	key.limit = ( byte )Min( ( int )decl.iterations, maxIters );
	key.zero = 0;

	if( decl.mode == FRACTAL_MODE_MANDELBROT )
	{
		key.c[0] = 0;
		key.c[1] = 0;
	}
	else if( decl.periodMs == 0 )
	{
		key.c[0] = decl.a[0];
		key.c[1] = decl.a[1];
	}
	else
	{
		const uint64 P = ( uint64 )decl.periodMs;
		const uint64 clampedTime = ( timeMs > 0 ) ? ( uint64 )timeMs : 0ULL;
		const uint64 s = ( clampedTime / intervalMs ) * intervalMs;
		const uint64 r = s % P;
		const uint64 d = ( r < P - r ) ? r : ( P - r );
		const int64 h = ( int64 )( P / 2ULL );
		const int64 d64 = ( int64 )d;
		const int64 hd64 = h - d64;
		key.c[0] = R_DivRoundEvenQ12( hd64 * ( int64 )decl.a[0] + d64 * ( int64 )decl.b[0], h );
		key.c[1] = R_DivRoundEvenQ12( hd64 * ( int64 )decl.a[1] + d64 * ( int64 )decl.b[1], h );
	}

	return key;
}

FractalMaterialPass::FractalMaterialPass( nvrhi::IDevice* device, const char* slotNamePrefix )
	: m_Device( device )
	, m_SlotNamePrefix( ( slotNamePrefix != NULL && slotNamePrefix[0] != '\0' ) ? slotNamePrefix : "_fractalSlot" )
	, m_ShaderIdx( -1 )
	, m_WarnedUnavailable( false )
	, m_UseSerial( 0 )
	, m_ListTimeLatched( false )
	, m_ListTimeMs( 0 )
	, m_ListQuality( 0 )
	, m_ListDispatches( 0 )
	, m_HasPending( false )
{
	memset( m_Slots, 0, sizeof( m_Slots ) );
}

FractalMaterialPass::~FractalMaterialPass()
{
	ReleaseImages();
}

void FractalMaterialPass::DestroySlotResources( int slotIdx )
{
	fractalSlot_t& slot = m_Slots[slotIdx];
	if( slot.mipGen != nullptr )
	{
		delete slot.mipGen;
		slot.mipGen = nullptr;
	}
	slot.writeSet.Reset();
	if( slot.image != NULL )
	{
		R_ForgetBoundImage( slot.image );
		slot.image->PurgeImage();
	}
	slot.cachedTex = nullptr;
	slot.allocSide = 0;
	memset( &slot.committedKey, 0, sizeof( slot.committedKey ) );
	memset( &slot.pendingKey, 0, sizeof( slot.pendingKey ) );
	slot.usedThisList = false;
	slot.dirtyThisList = false;
}

void FractalMaterialPass::ReleaseImages()
{
	for( int i = 0; i < MAX_SLOTS; i++ )
	{
		DestroySlotResources( i );
	}
	m_ListTimeLatched = false;
	m_ListTimeMs = 0;
	m_ListQuality = 0;
	m_ListDispatches = 0;
	m_HasPending = false;
}

bool FractalMaterialPass::EnsurePipeline()
{
	if( m_Device == nullptr )
	{
		return false;
	}

	if( m_ShaderIdx < 0 )
	{
		m_ShaderIdx = renderProgManager.FindOptionalShader( "builtin/fractal_material", SHADER_STAGE_COMPUTE, "", idList<shaderMacro_t>(), true, LAYOUT_UNKNOWN );
	}

	nvrhi::ShaderHandle curShader = ( m_ShaderIdx >= 0 ) ? renderProgManager.GetShader( m_ShaderIdx ) : nullptr;
	nvrhi::ShaderHandle curMipShader = renderProgManager.GetProgramInfo( BUILTIN_MIPMAPGEN_COLOR_CS ).cs;

	if( !curShader || !curMipShader )
	{
		if( !m_WarnedUnavailable )
		{
			m_WarnedUnavailable = true;
			common->Warning( "FractalMaterialPass: compute shader unavailable; falling back to static material maps" );
		}
		m_Pso.Reset();
		m_CachedShader.Reset();
		m_CachedMipShader.Reset();
		return false;
	}

	const bool shaderChanged = ( curShader.Get() != m_CachedShader.Get() );
	const bool mipShaderChanged = ( curMipShader.Get() != m_CachedMipShader.Get() );
	if( shaderChanged || mipShaderChanged )
	{
		m_Pso.Reset();
		for( int i = 0; i < MAX_SLOTS; i++ )
		{
			if( m_Slots[i].mipGen != nullptr )
			{
				delete m_Slots[i].mipGen;
				m_Slots[i].mipGen = nullptr;
			}
			memset( &m_Slots[i].committedKey, 0, sizeof( fractalKey_t ) );
			memset( &m_Slots[i].pendingKey, 0, sizeof( fractalKey_t ) );
		}
	}

	if( !m_BindingLayout )
	{
		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.visibility = nvrhi::ShaderType::Compute;
		layoutDesc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 0 )
		};
		m_BindingLayout = m_Device->createBindingLayout( layoutDesc );
		if( !m_BindingLayout )
		{
			return false;
		}
	}

	if( !m_ConstantBuffer )
	{
		nvrhi::BufferDesc cbDesc;
		cbDesc.byteSize = sizeof( fractalConstants_t );
		cbDesc.debugName = "FractalMaterial/Constants";
		cbDesc.isConstantBuffer = true;
		cbDesc.isVolatile = true;
		cbDesc.maxVersions = 16;
		m_ConstantBuffer = m_Device->createBuffer( cbDesc );
		if( !m_ConstantBuffer )
		{
			return false;
		}
	}

	if( !m_Pso )
	{
		nvrhi::ComputePipelineDesc psoDesc;
		psoDesc.CS = curShader;
		psoDesc.bindingLayouts = { m_BindingLayout };
		m_Pso = R_CreateComputePipelineTimed( m_Device, psoDesc );
		if( !m_Pso )
		{
			return false;
		}
		m_CachedShader = curShader;
		m_CachedMipShader = curMipShader;
		m_WarnedUnavailable = false;
	}

	return true;
}

bool FractalMaterialPass::EnsureSlotResources( int slotIdx, int side )
{
	if( slotIdx < 0 || slotIdx >= MAX_SLOTS || m_Device == nullptr || !m_BindingLayout || !m_ConstantBuffer )
	{
		return false;
	}

	fractalSlot_t& slot = m_Slots[slotIdx];
	nvrhi::ITexture* liveTex = ( slot.image != NULL ) ? slot.image->GetTextureHandle().Get() : nullptr;

	if( slot.image != NULL && liveTex != nullptr && liveTex == slot.cachedTex &&
			slot.allocSide == side && slot.writeSet != nullptr &&
			slot.mipGen != nullptr && slot.mipGen->IsValid() )
	{
		return true;
	}

	// Preserve existing idImage* wrapper only if we didn't change size/texture, otherwise evict cleanly before purge/recreate
	const bool needImageRealloc = ( slot.image == NULL || liveTex == nullptr || liveTex != slot.cachedTex || slot.allocSide != side );
	if( needImageRealloc )
	{
		if( slot.mipGen != nullptr )
		{
			delete slot.mipGen;
			slot.mipGen = nullptr;
		}
		slot.writeSet.Reset();
		if( slot.image != NULL )
		{
			R_ForgetBoundImage( slot.image );
			slot.image->PurgeImage();
		}
		slot.cachedTex = nullptr;
		slot.allocSide = 0;
		memset( &slot.committedKey, 0, sizeof( slot.committedKey ) );
		memset( &slot.pendingKey, 0, sizeof( slot.pendingKey ) );

		idImageOpts opts;
		opts.textureType = DTT_2D;
		opts.format = FMT_RGBA8;
		opts.colorFormat = CFM_DEFAULT;
		opts.width = side;
		opts.height = side;
		opts.numLevels = NUM_MIPS;
		opts.samples = 1;
		opts.isRenderTarget = false;
		opts.isUAV = true;

		const char* slotName = va( "%s_%d", m_SlotNamePrefix, slotIdx );
		if( slot.image == NULL )
		{
			slot.image = globalImages->ScratchImage( slotName, &opts, TF_DEFAULT, TR_CLAMP, TD_DEFAULT );
		}
		if( slot.image != NULL )
		{
			const idImageOpts& curOpts = slot.image->GetOpts();
			if( slot.image->GetTextureHandle().Get() == nullptr || curOpts.width != side || curOpts.height != side ||
					curOpts.numLevels != NUM_MIPS || !curOpts.isUAV )
			{
				slot.image = globalImages->ScratchImage( slotName, opts );
			}
			if( slot.image != NULL )
			{
				slot.image->SetReferencedOutsideLevelLoad();
			}
		}
		liveTex = ( slot.image != NULL ) ? slot.image->GetTextureHandle().Get() : nullptr;
		if( liveTex == nullptr )
		{
			DestroySlotResources( slotIdx );
			return false;
		}
		slot.cachedTex = liveTex;
		slot.allocSide = side;
	}

	if( !slot.writeSet )
	{
		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, m_ConstantBuffer ),
			nvrhi::BindingSetItem::Texture_UAV( 0, liveTex, nvrhi::Format::RGBA8_UNORM, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) )
		};
		slot.writeSet = m_Device->createBindingSet( setDesc, m_BindingLayout );
		if( !slot.writeSet )
		{
			DestroySlotResources( slotIdx );
			return false;
		}
	}

	if( slot.mipGen == nullptr )
	{
		slot.mipGen = new MipMapGenPass( m_Device, slot.image->GetTextureHandle(), MipMapGenPass::MODE_COLOR );
		if( !slot.mipGen->IsValid() )
		{
			DestroySlotResources( slotIdx );
			return false;
		}
	}

	return true;
}

bool FractalMaterialPass::DispatchKeyToSlot( nvrhi::ICommandList* commandList, const fractalKey_t& key, int slotIdx )
{
	if( commandList == nullptr || !EnsurePipeline() || !EnsureSlotResources( slotIdx, ( int )key.side ) )
	{
		return false;
	}

	fractalSlot_t& slot = m_Slots[slotIdx];

	fractalConstants_t cb = {};
	cb.cx = ( int32 )key.c[0];
	cb.cy = ( int32 )key.c[1];
	cb.centerX = ( int32 )key.center[0];
	cb.centerY = ( int32 )key.center[1];
	cb.halfSpan = ( uint32 )key.halfSpan;
	cb.side = ( uint32 )key.side;
	cb.limit = ( uint32 )key.limit;
	cb.flags = ( uint32 )key.mode + 2u * ( uint32 )key.palette;

	commandList->beginMarker( "FractalMaterial::Generate" );
	commandList->writeBuffer( m_ConstantBuffer, &cb, sizeof( cb ) );

	nvrhi::ComputeState state;
	state.pipeline = m_Pso;
	state.bindings = { slot.writeSet };
	commandList->setComputeState( state );

	const uint32 groups = ( cb.side + 7u ) / 8u;
	commandList->dispatch( groups, groups, 1u );

	// Populate mips 1..4 immediately on graphics queue for clean filtering under r_antiAliasing 4
	slot.mipGen->Dispatch( commandList );
	commandList->endMarker();

	slot.pendingKey = key;
	slot.usedThisList = true;
	slot.dirtyThisList = true;
	slot.lastUsedSerial = ++m_UseSerial;
	m_HasPending = true;
	return true;
}

void FractalMaterialPass::BeginFrame()
{
	// If previous recording was abandoned without CommitSubmitted(), discard unsafe pending/dirty state
	if( m_HasPending )
	{
		DiscardPending();
	}
	m_ListTimeLatched = false;
	m_ListTimeMs = 0;
	m_ListQuality = idMath::ClampInt( 0, 2, r_fractalQuality.GetInteger() );
	if( m_ListQuality == 1 && m_Slots[1].allocSide != 0 )
	{
		DestroySlotResources( 1 );
	}
	m_ListDispatches = 0;
	for( int i = 0; i < MAX_SLOTS; i++ )
	{
		m_Slots[i].usedThisList = false;
		m_Slots[i].dirtyThisList = false;
		m_Slots[i].pendingKey = m_Slots[i].committedKey;
	}
}

void FractalMaterialPass::CommitSubmitted()
{
	for( int i = 0; i < MAX_SLOTS; i++ )
	{
		if( m_Slots[i].dirtyThisList )
		{
			m_Slots[i].committedKey = m_Slots[i].pendingKey;
			m_Slots[i].dirtyThisList = false;
		}
		m_Slots[i].usedThisList = false;
	}
	m_HasPending = false;
}

void FractalMaterialPass::DiscardPending()
{
	for( int i = 0; i < MAX_SLOTS; i++ )
	{
		if( m_Slots[i].dirtyThisList )
		{
			// Abandoned GPU write may have touched this slot's pixels: invalidate so next frame regenerates
			memset( &m_Slots[i].committedKey, 0, sizeof( fractalKey_t ) );
			m_Slots[i].dirtyThisList = false;
		}
		m_Slots[i].pendingKey = m_Slots[i].committedKey;
		m_Slots[i].usedThisList = false;
	}
	m_HasPending = false;
}

bool FractalMaterialPass::PreViewUpdate( nvrhi::ICommandList* commandList, const viewDef_t* viewDef )
{
	if( commandList == nullptr || viewDef == NULL )
	{
		return false;
	}
	const int quality = r_fractalQuality.GetInteger();
	if( quality <= 0 )
	{
		return false;
	}
	// Exclude 2D GUI-only views, probe captures, views with no fractal surfaces, and disabled ambient views
	if( viewDef->viewEntitys == NULL || viewDef->is2Dgui || !viewDef->hasFractalSurfaces || r_skipAmbient.GetBool() ||
			( viewDef->renderView.rdflags & ( RDF_IRRADIANCE | RDF_NOAMBIENT ) ) != 0 )
	{
		return false;
	}

	if( !m_ListTimeLatched )
	{
		m_ListTimeLatched = true;
		m_ListTimeMs = viewDef->renderView.time[0];
		m_ListQuality = idMath::ClampInt( 1, 2, quality );
	}

	const int maxSlots = ( m_ListQuality == 1 ) ? 1 : 2;
	const int targetSide = ( m_ListQuality == 1 ) ? 128 : 256;

	// Quick zero-overhead early out when no drawSurfs have fractalMap
	fractalCandidate_t candidates[MAX_SLOTS];
	int numCandidates = 0;

	const int numSurfs = viewDef->numDrawSurfs;
	for( int i = 0; i < numSurfs; i++ )
	{
		const drawSurf_t* surf = viewDef->drawSurfs[i];
		if( surf == NULL || surf->numIndexes <= 0 )
		{
			continue;
		}
		const idMaterial* mat = surf->material;
		if( mat == NULL || !mat->HasFractalMap() )
		{
			continue;
		}
		const fractalDecl_t* decl = mat->GetFractalDecl();
		if( decl == NULL || ( int )decl->stageIndex >= mat->GetNumStages() )
		{
			continue;
		}
		const shaderStage_t* stage = mat->GetStage( ( int )decl->stageIndex );
		if( stage == NULL || surf->shaderRegisters == NULL || surf->shaderRegisters[stage->conditionRegister] == 0.0f )
		{
			continue;
		}

		const fractalKey_t key = DeriveKey( *decl, m_ListTimeMs, m_ListQuality );
		const uint32 declIndex = ( uint32 )mat->Index();

		// Update existing candidate if same key
		int existingIdx = -1;
		for( int c = 0; c < numCandidates; c++ )
		{
			if( FractalKeysEqual( candidates[c].key, key ) )
			{
				existingIdx = c;
				break;
			}
		}
		if( existingIdx >= 0 )
		{
			if( declIndex < candidates[existingIdx].lowestDeclIndex )
			{
				candidates[existingIdx].lowestDeclIndex = declIndex;
				// Re-sort small array (max 2 elements)
				if( existingIdx == 1 && FractalCandidateLess( candidates[1].key, candidates[1].lowestDeclIndex, candidates[0].key, candidates[0].lowestDeclIndex ) )
				{
					const fractalCandidate_t tmp = candidates[0];
					candidates[0] = candidates[1];
					candidates[1] = tmp;
				}
			}
			continue;
		}

		// Ordered insertion keeping top maxSlots (1 or 2) lowest decl indices
		if( numCandidates < maxSlots )
		{
			candidates[numCandidates].key = key;
			candidates[numCandidates].lowestDeclIndex = declIndex;
			numCandidates++;
			if( numCandidates == 2 && FractalCandidateLess( candidates[1].key, candidates[1].lowestDeclIndex, candidates[0].key, candidates[0].lowestDeclIndex ) )
			{
				const fractalCandidate_t tmp = candidates[0];
				candidates[0] = candidates[1];
				candidates[1] = tmp;
			}
		}
		else if( FractalCandidateLess( key, declIndex, candidates[maxSlots - 1].key, candidates[maxSlots - 1].lowestDeclIndex ) )
		{
			candidates[maxSlots - 1].key = key;
			candidates[maxSlots - 1].lowestDeclIndex = declIndex;
			if( maxSlots == 2 && FractalCandidateLess( candidates[1].key, candidates[1].lowestDeclIndex, candidates[0].key, candidates[0].lowestDeclIndex ) )
			{
				const fractalCandidate_t tmp = candidates[0];
				candidates[0] = candidates[1];
				candidates[1] = tmp;
			}
		}
	}

	if( numCandidates == 0 )
	{
		return false;
	}

	if( !EnsurePipeline() )
	{
		return false;
	}

	// Phase 1: reserve exact resident hits first so misses cannot evict retained hits
	int assignedSlot[MAX_SLOTS];
	for( int c = 0; c < numCandidates; c++ )
	{
		assignedSlot[c] = -1;
		for( int s = 0; s < maxSlots; s++ )
		{
			fractalSlot_t& slot = m_Slots[s];
			if( slot.allocSide == targetSide && slot.image != NULL && slot.cachedTex != nullptr &&
					slot.image->GetTextureHandle().Get() == slot.cachedTex &&
					slot.pendingKey.side != 0 && FractalKeysEqual( slot.pendingKey, candidates[c].key ) )
			{
				slot.usedThisList = true;
				slot.lastUsedSerial = ++m_UseSerial;
				assignedSlot[c] = s;
				m_HasPending = true;
				break;
			}
		}
	}

	// Phase 2: assign misses to lowest unreserved slot (do not repurpose slots already used in this list)
	bool dispatchedAny = false;
	for( int c = 0; c < numCandidates; c++ )
	{
		if( assignedSlot[c] >= 0 )
		{
			continue;
		}
		if( m_ListDispatches >= maxSlots )
		{
			continue;
		}
		int freeSlot = -1;
		for( int s = 0; s < maxSlots; s++ )
		{
			if( !m_Slots[s].usedThisList )
			{
				if( freeSlot < 0 || m_Slots[s].lastUsedSerial < m_Slots[freeSlot].lastUsedSerial )
				{
					freeSlot = s;
				}
			}
		}
		if( freeSlot < 0 )
		{
			continue;
		}
		if( DispatchKeyToSlot( commandList, candidates[c].key, freeSlot ) )
		{
			assignedSlot[c] = freeSlot;
			m_ListDispatches++;
			dispatchedAny = true;
		}
	}

	return dispatchedAny;
}

idImage* FractalMaterialPass::GetImageForMaterial( const idMaterial* material ) const
{
	if( material == NULL || !material->HasFractalMap() || m_ListQuality <= 0 || !m_Pso )
	{
		return NULL;
	}
	const fractalDecl_t* decl = material->GetFractalDecl();
	if( decl == NULL )
	{
		return NULL;
	}
	const fractalKey_t wanted = DeriveKey( *decl, m_ListTimeMs, m_ListQuality );
	const int maxSlots = ( m_ListQuality == 1 ) ? 1 : 2;
	for( int s = 0; s < maxSlots; s++ )
	{
		const fractalSlot_t& slot = m_Slots[s];
		if( slot.usedThisList && slot.image != NULL && slot.cachedTex != nullptr &&
				slot.image->GetTextureHandle().Get() == slot.cachedTex &&
				slot.pendingKey.side != 0 && FractalKeysEqual( slot.pendingKey, wanted ) )
		{
			return slot.image;
		}
	}
	return NULL;
}

bool FractalMaterialPass::DispatchDirectForTest( const fractalKey_t& key, int slotIdx, nvrhi::TextureHandle& outTex )
{
	outTex = nullptr;
	if( m_Device == nullptr || !EnsurePipeline() || !EnsureSlotResources( slotIdx, ( int )key.side ) )
	{
		return false;
	}
	nvrhi::CommandListHandle cl = m_Device->createCommandList();
	if( !cl )
	{
		return false;
	}
	cl->open();
	const bool ok = DispatchKeyToSlot( cl.Get(), key, slotIdx );
	cl->close();
	if( !ok )
	{
		DiscardPending();
		return false;
	}
	m_Device->executeCommandList( cl );
	m_Device->waitForIdle();
	CommitSubmitted();
	outTex = m_Slots[slotIdx].image->GetTextureHandle();
	return ( outTex != nullptr );
}

#include "sys/DeviceManager.h"
extern DeviceManager* deviceManager;

static bool GxReadbackMip0Texel( nvrhi::IDevice* dev, nvrhi::TextureHandle tex, int x, int y, byte outRGBA[4] )
{
	if( dev == nullptr || !tex )
	{
		return false;
	}
	const nvrhi::TextureDesc& tdesc = tex->getDesc();
	nvrhi::TextureDesc sdesc = tdesc;
	sdesc.mipLevels = 1;
	sdesc.arraySize = 1;
	sdesc.isUAV = false;
	sdesc.isRenderTarget = false;
	sdesc.initialState = nvrhi::ResourceStates::CopyDest;
	sdesc.keepInitialState = false;
	nvrhi::StagingTextureHandle staging = dev->createStagingTexture( sdesc, nvrhi::CpuAccessMode::Read );
	nvrhi::CommandListHandle cl = dev->createCommandList();
	if( !staging || !cl )
	{
		return false;
	}
	cl->open();
	cl->copyTexture( staging, nvrhi::TextureSlice(), tex, nvrhi::TextureSlice() );
	cl->close();
	dev->executeCommandList( cl );
	dev->waitForIdle();

	size_t rowPitch = 0;
	const byte* mapped = ( const byte* )dev->mapStagingTexture( staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch );
	if( mapped == NULL )
	{
		return false;
	}
	const byte* px = mapped + ( size_t )y * rowPitch + ( size_t )x * 4u;
	outRGBA[0] = px[0];
	outRGBA[1] = px[1];
	outRGBA[2] = px[2];
	outRGBA[3] = px[3];
	dev->unmapStagingTexture( staging );
	return true;
}

CONSOLE_COMMAND( gxFractalTest, "self-test GX6 fractalMap parser, 5-mip generation, exact pixel oracles, and idle release", NULL )
{
	if( deviceManager == nullptr || deviceManager->GetDevice() == nullptr )
	{
		common->Warning( "gxFractalTest: FAIL (no NVRHI device)" );
		return;
	}

	// 1. Validate time interpolation matches GX6.md section 5 I4
	fractalDecl_t portalDecl = {};
	portalDecl.a[0] = -3072; // -0.75
	portalDecl.a[1] = 512;   //  0.125
	portalDecl.b[0] = -2048; // -0.5
	portalDecl.b[1] = 1536;  //  0.375
	portalDecl.center[0] = 0;
	portalDecl.center[1] = 0;
	portalDecl.halfSpan = 6144; // 1.5
	portalDecl.periodMs = 2000;
	portalDecl.mode = FRACTAL_MODE_JULIA;
	portalDecl.palette = FRACTAL_PALETTE_EMBER;
	portalDecl.iterations = 32;

	const fractalKey_t k0 = FractalMaterialPass::DeriveKey( portalDecl, 0, 2 );
	const fractalKey_t k49 = FractalMaterialPass::DeriveKey( portalDecl, 49, 2 );
	const fractalKey_t k50 = FractalMaterialPass::DeriveKey( portalDecl, 50, 2 );
	const fractalKey_t k250 = FractalMaterialPass::DeriveKey( portalDecl, 250, 2 );
	const fractalKey_t k1000 = FractalMaterialPass::DeriveKey( portalDecl, 1000, 2 );
	const fractalKey_t k1750 = FractalMaterialPass::DeriveKey( portalDecl, 1750, 2 );
	const bool keyInterpOk =
		( k0.c[0] == -3072 && k0.c[1] == 512 ) &&
		( k49.c[0] == -3072 && k49.c[1] == 512 ) &&
		( k50.c[0] == -3021 && k50.c[1] == 563 ) &&
		( k250.c[0] == -2816 && k250.c[1] == 768 ) &&
		( k1000.c[0] == -2048 && k1000.c[1] == 1536 ) &&
		( k1750.c[0] == -2816 && k1750.c[1] == 768 );

	// 2. GPU compute + 5-mip generation + pixel oracle readbacks
	nvrhi::IDevice* dev = deviceManager->GetDevice();
	bool mipCountOk = false;
	bool portalOracleOk = false;
	bool mandOracleOk = false;
	bool julExtraOk = false;
	{
		FractalMaterialPass pass( dev, "_fractalTestSlot" );

		// Portal t=0: (0,0) -> (15,2,66,255), (224,64) -> (32,5,60,255), mipLevels == 5
		nvrhi::TextureHandle portalTex;
		byte p00[4] = {}, p224[4] = {};
		const bool portalDispatched = pass.DispatchDirectForTest( k0, 0, portalTex );
		mipCountOk = portalDispatched && ( portalTex->getDesc().mipLevels == 5 );
		const bool portalReadOk = portalDispatched &&
								  GxReadbackMip0Texel( dev, portalTex, 0, 0, p00 ) &&
								  GxReadbackMip0Texel( dev, portalTex, 224, 64, p224 );
		portalOracleOk = portalReadOk &&
						 abs( ( int )p00[0] - 15 ) <= 1 && abs( ( int )p00[1] - 2 ) <= 1 && abs( ( int )p00[2] - 66 ) <= 1 && p00[3] == 255 &&
						 abs( ( int )p224[0] - 32 ) <= 1 && abs( ( int )p224[1] - 5 ) <= 1 && abs( ( int )p224[2] - 60 ) <= 1 && p224[3] == 255;
		portalTex.Reset();

		// Mandelbrot exact p=(1, 0) at pixel (128, 127):
		// center = (4095/4096, -1/4096), halfSpan = 256/4096 (1/16) -> px = 1.0, py = 0.0 (exact dyadic FP32)
		fractalDecl_t mandDecl = {};
		mandDecl.center[0] = 4095;
		mandDecl.center[1] = -1;
		mandDecl.halfSpan = 256;
		mandDecl.mode = FRACTAL_MODE_MANDELBROT;
		mandDecl.palette = FRACTAL_PALETTE_EMBER;
		mandDecl.iterations = 3;
		const fractalKey_t kMand3 = FractalMaterialPass::DeriveKey( mandDecl, 0, 2 );
		mandDecl.iterations = 2;
		const fractalKey_t kMand2 = FractalMaterialPass::DeriveKey( mandDecl, 0, 2 );

		nvrhi::TextureHandle mand3Tex, mand2Tex;
		byte m3Center[4] = {}, m2Center[4] = {};
		const bool m3Ok = pass.DispatchDirectForTest( kMand3, 0, mand3Tex ) && GxReadbackMip0Texel( dev, mand3Tex, 128, 127, m3Center );
		const bool m2Ok = pass.DispatchDirectForTest( kMand2, 1, mand2Tex ) && GxReadbackMip0Texel( dev, mand2Tex, 128, 127, m2Center );
		mandOracleOk = m3Ok && m2Ok &&
					   abs( ( int )m3Center[0] - 41 ) <= 1 && abs( ( int )m3Center[1] - 7 ) <= 1 && abs( ( int )m3Center[2] - 57 ) <= 1 && m3Center[3] == 255 &&
					   m2Center[0] == 0 && m2Center[1] == 0 && m2Center[2] == 0 && m2Center[3] == 255;
		mand3Tex.Reset();
		mand2Tex.Reset();

		// Julia exact p=(1,0), c=(1,0) escapes at n=2 -> (32,5,60,255); Julia p=(0,0), c=(0,0) mono -> bounded (255,192,0,255)
		fractalDecl_t jul11Decl = {};
		jul11Decl.a[0] = 4096;
		jul11Decl.a[1] = 0;
		jul11Decl.b[0] = 4096;
		jul11Decl.b[1] = 0;
		jul11Decl.center[0] = 4095;
		jul11Decl.center[1] = -1;
		jul11Decl.halfSpan = 256;
		jul11Decl.mode = FRACTAL_MODE_JULIA;
		jul11Decl.palette = FRACTAL_PALETTE_EMBER;
		jul11Decl.iterations = 4;
		const fractalKey_t kJul11 = FractalMaterialPass::DeriveKey( jul11Decl, 0, 2 );

		fractalDecl_t julMonoDecl = jul11Decl;
		julMonoDecl.a[0] = 0;
		julMonoDecl.b[0] = 0;
		julMonoDecl.center[0] = -1;
		julMonoDecl.center[1] = -1;
		julMonoDecl.palette = FRACTAL_PALETTE_MONO;
		const fractalKey_t kJulMono = FractalMaterialPass::DeriveKey( julMonoDecl, 0, 2 );

		nvrhi::TextureHandle jul11Tex, julMonoTex;
		byte j11[4] = {}, jMono[4] = {};
		julExtraOk =
			pass.DispatchDirectForTest( kJul11, 0, jul11Tex ) && GxReadbackMip0Texel( dev, jul11Tex, 128, 127, j11 ) &&
			abs( ( int )j11[0] - 32 ) <= 1 && abs( ( int )j11[1] - 5 ) <= 1 && abs( ( int )j11[2] - 60 ) <= 1 && j11[3] == 255 &&
			pass.DispatchDirectForTest( kJulMono, 1, julMonoTex ) && GxReadbackMip0Texel( dev, julMonoTex, 128, 127, jMono ) &&
			jMono[0] == 255 && jMono[1] == 192 && jMono[2] == 0 && jMono[3] == 255;
		jul11Tex.Reset();
		julMonoTex.Reset();

		pass.ReleaseImages();
	}
	dev->waitForIdle();
	dev->runGarbageCollection();

	const bool allPass = keyInterpOk && mipCountOk && portalOracleOk && mandOracleOk && julExtraOk;
	common->Printf( "gxFractalTest: keyInterp=%s mips=%s portal=%s mand=%s jul11_mono=%s -> %s\n",
					keyInterpOk ? "OK" : "FAIL",
					mipCountOk ? "OK" : "FAIL",
					portalOracleOk ? "OK" : "FAIL",
					mandOracleOk ? "OK" : "FAIL",
					julExtraOk ? "OK" : "FAIL",
					allPass ? "PASS" : "FAIL" );
}
