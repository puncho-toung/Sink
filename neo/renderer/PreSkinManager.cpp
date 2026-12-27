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

#include "RenderCommon.h"
#include "PreSkinManager.h"

idCVar r_skinCompute( "r_skinCompute", "0", CVAR_RENDERER | CVAR_BOOL, "WP-SK2: unified GPU compute pre-skinning (32 B/vert preSkinPool)" );
idCVar r_skinComputePoolMB( "r_skinComputePoolMB", "32", CVAR_RENDERER | CVAR_INTEGER, "WP-SK2: persistent pre-skinned vertex pool capacity in MiB", 1, 256 );
idCVar r_skinComputeWoundMax(
	"r_skinComputeWoundMax", "20",
	CVAR_RENDERER | CVAR_INTEGER,
	"WP-SK2 / WP-RR10: max closest wounded skinned entities per view dropped from compute pre-skinning to VS skinning for bind-pose gore cutouts (0 = keep all on compute pre-skinning)",
	0, 256 );

idPreSkinManager preSkinManager;

static ID_INLINE int PreSkinHashKey( uint64 entityKey, uint32 modelId, uint32 geomGen )
{
	uint64 h = entityKey * 0x9E3779B97F4A7C15ull;
	h ^= ( uint64 )modelId * 0xBF58476D1CE4E5B9ull;
	h ^= ( uint64 )geomGen * 0x94D049BB133111EBull;
	h ^= h >> 30;
	h *= 0xBF58476D1CE4E5B9ull;
	h ^= h >> 27;
	return ( int )( h & 0x7FFFFFFFull );
}

static ID_INLINE nvrhi::BufferHandle PreSkinCreateStructBuffer( nvrhi::IDevice* dev, const char* name, uint32 count, uint32 stride )
{
	nvrhi::BufferDesc desc;
	desc.byteSize = Max( ( uint64 )count * ( uint64 )stride, ( uint64 )Max( stride, 64u ) );
	desc.structStride = stride;
	desc.debugName = name;
	desc.initialState = nvrhi::ResourceStates::ShaderResource;
	desc.keepInitialState = true;
	return dev->createBuffer( desc );
}

idPreSkinManager::idPreSkinManager()
	: device( nullptr )
	, rtSupported( false )
	, poolOverflowWarned( false )
	, frameSeq( 1 )
	, lastStaticEpoch( -1 )
	, lastResetFrameSeq( 0 )
	, allocatedPoolMB( 0 )
	, poolCapVerts( 0 )
	, poolUsedVerts( 0 )
	, poolPeakVerts( 0 )
	, poolGen( 1 )
	, activeEntityCount( 0 )
	, totalFramesActive( 0 )
	, totalEntitiesSkinned( 0 )
	, totalEntitiesReused( 0 )
	, totalJobs( 0 )
	, totalVerts( 0 )
	, totalOverflowFallbacks( 0 )
{
	compile_time_assert( sizeof( idDrawVert ) == PRESKIN_VERT_STRIDE );
	for( uint32 i = 0; i < NUM_FRAME_DATA; i++ )
	{
		jobBufCap[i] = 0;
		groupBufCap[i] = 0;
		computeSetNextEvict[i] = 0;
		memset( computeSetKeys[i], 0, sizeof( computeSetKeys[i] ) );
	}
	memset( &curFrameStats, 0, sizeof( curFrameStats ) );
	memset( &lastFrameStats, 0, sizeof( lastFrameStats ) );
}

idPreSkinManager::~idPreSkinManager()
{
	Shutdown();
}

void idPreSkinManager::Init( nvrhi::IDevice* deviceHandle )
{
	Shutdown();

	device = deviceHandle;
	rtSupported = ( device != nullptr ) &&
				  device->queryFeatureSupport( nvrhi::Feature::RayQuery ) &&
				  device->queryFeatureSupport( nvrhi::Feature::RayTracingAccelStruct );
	poolOverflowWarned = false;
	frameSeq = 1;
	lastStaticEpoch = vertexCache.staticEpoch;
	lastResetFrameSeq = 0;
	allocatedPoolMB = 0;
	poolCapVerts = 0;
	poolUsedVerts = 0;
	poolPeakVerts = 0;
	poolGen = 1;
	activeEntityCount = 0;
	ResetCensusStats();
}

void idPreSkinManager::Shutdown()
{
	const bool hadAnyGpu = ( preSkinPool != nullptr ) || ( dummyRawBuf != nullptr ) ||
						   ( constBuf != nullptr ) || ( computePipeline != nullptr ) ||
						   ( computeBindingLayout != nullptr );
	bool hadRetired = false;
	for( uint32 s = 0; s < NUM_FRAME_DATA; s++ )
	{
		if( jobBuf[s] || groupBuf[s] || retiredBuffers[s].Num() > 0 ||
			retiredBindingSets[s].Num() > 0 || retiredPipelines[s].Num() > 0 )
		{
			hadRetired = true;
		}
		for( int c = 0; c < COMPUTE_SET_CACHE_SLOTS; c++ )
		{
			if( computeSet[s][c] )
			{
				hadRetired = true;
			}
		}
	}

	if( device != nullptr && ( hadAnyGpu || hadRetired ) )
	{
		device->waitForIdle();
	}

	ReleasePool();

	dummyRawBuf.Reset();
	constBuf.Reset();
	computePipeline.Reset();
	computeBindingLayout.Reset();
	cachedComputeShader.Reset();

	for( uint32 s = 0; s < NUM_FRAME_DATA; s++ )
	{
		retiredSpans[s].Clear();
		retiredBuffers[s].Clear();
		retiredBindingSets[s].Clear();
		retiredPipelines[s].Clear();
	}

	viewGroups.Clear();
	viewGroupHash.Clear();
	viewGroupSurfs.Clear();
	eligibleDrawSurfs.Clear();
	mergedSurfsScratch.Clear();
	batchJointBufs.Clear();
	batchJobs.Clear();
	batchGroups.Clear();

	device = nullptr;
	rtSupported = false;
}

void idPreSkinManager::ClearComputeBindingSets()
{
	for( uint32 s = 0; s < NUM_FRAME_DATA; s++ )
	{
		for( int c = 0; c < COMPUTE_SET_CACHE_SLOTS; c++ )
		{
			computeSet[s][c].Reset();
		}
		memset( computeSetKeys[s], 0, sizeof( computeSetKeys[s] ) );
		computeSetNextEvict[s] = 0;
		retiredBindingSets[s].Clear();
	}
}

void idPreSkinManager::DrainRetiredSlot( int retireSlot )
{
	const int slot = retireSlot % ( int )NUM_FRAME_DATA;
	idList<preSkinSpan_t, TAG_RENDER>& spans = retiredSpans[slot];
	for( int i = 0; i < spans.Num(); i++ )
	{
		if( spans[i].poolGen == poolGen && preSkinPool != nullptr )
		{
			FreeSpanImmediate( spans[i].start, spans[i].count );
		}
	}
	spans.SetNum( 0 );
	retiredBuffers[slot].Clear();
	retiredBindingSets[slot].Clear();
	retiredPipelines[slot].Clear();
}

void idPreSkinManager::BeginFrame( int frameIndex )
{
	( void )frameIndex;

	// Fold previous frame's telemetry into rolling census before starting new frame
	if( curFrameStats.hadActivity )
	{
		lastFrameStats = curFrameStats;
		totalFramesActive++;
		totalEntitiesSkinned += curFrameStats.entitiesSkinned;
		totalEntitiesReused += curFrameStats.entitiesReused;
		totalJobs += curFrameStats.jobs;
		totalVerts += curFrameStats.verts;
		totalOverflowFallbacks += curFrameStats.overflowFallbacks;
	}
	else if( !IsActive() )
	{
		memset( &lastFrameStats, 0, sizeof( lastFrameStats ) );
	}
	memset( &curFrameStats, 0, sizeof( curFrameStats ) );

	frameSeq++;

	const int retireSlot = ( int )( frameSeq % ( uint64 )NUM_FRAME_DATA );
	DrainRetiredSlot( retireSlot );

	const bool enabled = r_skinCompute.GetBool() && r_useGPUSkinning.GetBool();
	if( !enabled )
	{
		if( preSkinPool != nullptr || entries.Num() > 0 )
		{
			ReleasePool();
		}
		return;
	}

	const int wantPoolMB = idMath::ClampInt( 1, 256, r_skinComputePoolMB.GetInteger() );
	if( preSkinPool != nullptr && allocatedPoolMB != wantPoolMB )
	{
		ReleasePool();
		return;
	}

	if( vertexCache.staticEpoch != lastStaticEpoch )
	{
		InvalidateWorld();
		lastStaticEpoch = vertexCache.staticEpoch;
		return;
	}

	EvictIdleEntities();
}

void idPreSkinManager::InvalidateWorld()
{
	bool hasComputeSets = false;
	for( uint32 s = 0; s < NUM_FRAME_DATA && !hasComputeSets; s++ )
	{
		if( retiredBindingSets[s].Num() > 0 )
		{
			hasComputeSets = true;
			break;
		}
		for( int c = 0; c < COMPUTE_SET_CACHE_SLOTS; c++ )
		{
			if( computeSet[s][c] != nullptr )
			{
				hasComputeSets = true;
				break;
			}
		}
	}

	const bool hasEntitiesOrPool = ( entries.Num() > 0 || poolUsedVerts > 0 );
	if( !hasEntitiesOrPool && !hasComputeSets )
	{
		return;
	}

	if( device != nullptr && ( preSkinPool != nullptr || hasComputeSets ) )
	{
		device->waitForIdle();
	}
	ClearComputeBindingSets();
	if( hasEntitiesOrPool )
	{
		ResetEntitiesAndAllocator();
		poolGen++;
		poolOverflowWarned = false;
		lastResetFrameSeq = frameSeq;
	}
}

void idPreSkinManager::ReleasePool()
{
	const int retireSlot = ( int )( frameSeq % ( uint64 )NUM_FRAME_DATA );

	if( preSkinPool )
	{
		retiredBuffers[retireSlot].Append( preSkinPool );
		preSkinPool.Reset();
	}

	for( uint32 s = 0; s < NUM_FRAME_DATA; s++ )
	{
		if( jobBuf[s] )
		{
			retiredBuffers[retireSlot].Append( jobBuf[s] );
			jobBuf[s].Reset();
			jobBufCap[s] = 0;
		}
		if( groupBuf[s] )
		{
			retiredBuffers[retireSlot].Append( groupBuf[s] );
			groupBuf[s].Reset();
			groupBufCap[s] = 0;
		}
		for( int c = 0; c < COMPUTE_SET_CACHE_SLOTS; c++ )
		{
			if( computeSet[s][c] )
			{
				retiredBindingSets[retireSlot].Append( computeSet[s][c] );
				computeSet[s][c].Reset();
			}
			memset( computeSetKeys[s][c], 0, sizeof( computeSetKeys[s][c] ) );
		}
		computeSetNextEvict[s] = 0;
		retiredSpans[s].SetNum( 0 );
	}

	entries.Clear();
	entryHash.Clear();
	freeEntryIndices.Clear();
	freeSpans.Clear();
	activeEntityCount = 0;
	allocatedPoolMB = 0;
	poolCapVerts = 0;
	poolUsedVerts = 0;
	poolPeakVerts = 0;
	poolOverflowWarned = false;
	poolGen++;
}

void idPreSkinManager::ResetEntitiesAndAllocator()
{
	for( uint32 s = 0; s < NUM_FRAME_DATA; s++ )
	{
		retiredSpans[s].SetNum( 0 );
	}
	entries.Clear();
	entryHash.Clear();
	freeEntryIndices.Clear();
	activeEntityCount = 0;
	freeSpans.SetNum( 0 );
	poolUsedVerts = 0;
	if( poolCapVerts > 0 )
	{
		preSkinSpan_t whole = { 0u, poolCapVerts, poolGen };
		freeSpans.Append( whole );
	}
}

void idPreSkinManager::EvictIdleEntities()
{
	if( activeEntityCount == 0 )
	{
		return;
	}

	for( int i = 0; i < entries.Num(); i++ )
	{
		preSkinEntityEntry_t& e = entries[i];
		if( !e.inUse )
		{
			continue;
		}
		const uint64 lastUse = Max( e.lastSeenFrameSeq, e.rtPinnedFrameSeq );
		if( frameSeq > lastUse + ( uint64 )NUM_FRAME_DATA )
		{
			ReleaseEntityEntry( i );
		}
	}
}

bool idPreSkinManager::AllocSpan( uint32 count, uint32& outStart )
{
	if( count == 0u )
	{
		outStart = 0u;
		return true;
	}

	// Best-fit search minimizes fragmentation under tight pool caps (e.g. r_skinComputePoolMB 1)
	int bestIdx = -1;
	uint32 bestCount = UINT32_MAX;
	for( int i = 0; i < freeSpans.Num(); i++ )
	{
		const uint32 c = freeSpans[i].count;
		if( c >= count && c < bestCount )
		{
			bestIdx = i;
			bestCount = c;
			if( c == count )
			{
				break;
			}
		}
	}

	if( bestIdx < 0 )
	{
		return false;
	}

	preSkinSpan_t& sp = freeSpans[bestIdx];
	outStart = sp.start;
	if( sp.count == count )
	{
		freeSpans.RemoveIndex( bestIdx );
	}
	else
	{
		sp.start += count;
		sp.count -= count;
	}

	poolUsedVerts += count;
	if( poolUsedVerts > poolPeakVerts )
	{
		poolPeakVerts = poolUsedVerts;
	}
	return true;
}

void idPreSkinManager::FreeSpanImmediate( uint32 start, uint32 count )
{
	if( count == 0u )
	{
		return;
	}

	preSkinSpan_t incoming = { start, count, poolGen };
	int insIdx = 0;
	while( insIdx < freeSpans.Num() && freeSpans[insIdx].start < start )
	{
		insIdx++;
	}
	freeSpans.Insert( incoming, insIdx );

	// Coalesce with predecessor
	if( insIdx > 0 )
	{
		preSkinSpan_t& prev = freeSpans[insIdx - 1];
		if( prev.start + prev.count == freeSpans[insIdx].start )
		{
			prev.count += freeSpans[insIdx].count;
			freeSpans.RemoveIndex( insIdx );
			insIdx--;
		}
	}

	// Coalesce with successor
	if( insIdx + 1 < freeSpans.Num() )
	{
		preSkinSpan_t& cur = freeSpans[insIdx];
		const preSkinSpan_t& nxt = freeSpans[insIdx + 1];
		if( cur.start + cur.count == nxt.start )
		{
			cur.count += nxt.count;
			freeSpans.RemoveIndex( insIdx + 1 );
		}
	}

	poolUsedVerts = ( poolUsedVerts >= count ) ? ( poolUsedVerts - count ) : 0u;
}

void idPreSkinManager::RetireSpan( uint32 start, uint32 count )
{
	if( count == 0u )
	{
		return;
	}
	const int retireSlot = ( int )( frameSeq % ( uint64 )NUM_FRAME_DATA );
	preSkinSpan_t sp = { start, count, poolGen };
	retiredSpans[retireSlot].Append( sp );
}

int32 idPreSkinManager::FindEntityEntry( uint64 entityKey, uint32 modelId, uint32 geomGen ) const
{
	const int hash = PreSkinHashKey( entityKey, modelId, geomGen );
	for( int idx = entryHash.First( hash ); idx >= 0; idx = entryHash.Next( idx ) )
	{
		const preSkinEntityEntry_t& e = entries[idx];
		if( e.inUse && e.entityKey == entityKey && e.modelId == modelId && e.geomGen == geomGen )
		{
			return idx;
		}
	}
	return -1;
}

int32 idPreSkinManager::AcquireEntitySlot()
{
	if( freeEntryIndices.Num() > 0 )
	{
		const int32 idx = freeEntryIndices[freeEntryIndices.Num() - 1];
		freeEntryIndices.SetNum( freeEntryIndices.Num() - 1 );
		return idx;
	}
	const int32 idx = entries.Num();
	entries.Alloc();
	return idx;
}

void idPreSkinManager::ReleaseEntityEntry( int32 entryIdx )
{
	if( entryIdx < 0 || entryIdx >= entries.Num() )
	{
		return;
	}
	preSkinEntityEntry_t& e = entries[entryIdx];
	if( !e.inUse )
	{
		return;
	}

	for( uint32 k = 0; k < NUM_FRAME_DATA; k++ )
	{
		if( e.hasSpan[k] )
		{
			RetireSpan( e.vertBase[k], e.totalVerts );
			e.hasSpan[k] = false;
			e.vertBase[k] = 0;
		}
		e.lastSkinnedPoseVersion[k] = 0;
		e.lastSkinnedFrameSeq[k] = 0;
	}

	const int hash = PreSkinHashKey( e.entityKey, e.modelId, e.geomGen );
	entryHash.Remove( hash, entryIdx );

	e.surfaces.Clear();
	e.totalVerts = 0;
	e.entityKey = 0;
	e.modelId = 0;
	e.geomGen = 0;
	e.activeSlot = -1;
	e.inFlightRasterSlot = -1;
	e.rtBoundSlot = -1;
	e.rtPinnedFrameSeq = 0;
	e.lastSeenFrameSeq = 0;
	e.lastPreparedFrameSeq = 0;
	e.lastPreparedPoseVersion = 0;
	e.lastPreparedJointCache = 0;
	e.inUse = false;

	if( activeEntityCount > 0 )
	{
		activeEntityCount--;
	}
	freeEntryIndices.Append( entryIdx );
}

bool idPreSkinManager::EnsurePool()
{
	if( device == nullptr )
	{
		return false;
	}

	const int wantPoolMB = idMath::ClampInt( 1, 256, r_skinComputePoolMB.GetInteger() );
	if( preSkinPool != nullptr && allocatedPoolMB == wantPoolMB )
	{
		return true;
	}

	if( preSkinPool != nullptr )
	{
		ReleasePool();
	}

	const uint64 poolBytes = ( uint64 )wantPoolMB * 1024ull * 1024ull;

	nvrhi::BufferDesc desc;
	desc.byteSize = poolBytes;
	desc.debugName = "PreSkin/Pool";
	desc.isVertexBuffer = true;
	desc.canHaveUAVs = true;
	desc.canHaveRawViews = true;
	desc.isAccelStructBuildInput = rtSupported;
	desc.initialState = nvrhi::ResourceStates::VertexBuffer;
	desc.keepInitialState = true;

	preSkinPool = device->createBuffer( desc );
	if( !preSkinPool )
	{
		if( !poolOverflowWarned )
		{
			poolOverflowWarned = true;
			common->Warning( "PreSkinManager: failed to allocate %d MiB preSkinPool; falling back to VS skinning", wantPoolMB );
		}
		return false;
	}

	allocatedPoolMB = wantPoolMB;
	poolCapVerts = ( uint32 )( poolBytes / ( uint64 )PRESKIN_VERT_STRIDE );
	poolUsedVerts = 0;
	poolPeakVerts = 0;
	poolOverflowWarned = false;
	poolGen++;

	freeSpans.SetNum( 0 );
	preSkinSpan_t whole = { 0u, poolCapVerts, poolGen };
	freeSpans.Append( whole );

	return true;
}

bool idPreSkinManager::EnsurePipeline()
{
	if( device == nullptr )
	{
		return false;
	}

	const programInfo_t progInfo = renderProgManager.GetProgramInfo( BUILTIN_SKIN_PRESKIN_CS );
	if( !progInfo.cs )
	{
		return false;
	}

	if( !computeBindingLayout )
	{
		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.visibility = nvrhi::ShaderType::Compute;
		layoutDesc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::RawBuffer_SRV( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 2 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 3 ),
			nvrhi::BindingLayoutItem::RawBuffer_UAV( 0 )
		};
		computeBindingLayout = device->createBindingLayout( layoutDesc );
		if( !computeBindingLayout )
		{
			return false;
		}
	}

	if( !constBuf )
	{
		nvrhi::BufferDesc cbDesc;
		cbDesc.byteSize = 16;
		cbDesc.debugName = "PreSkin/Constants";
		cbDesc.isConstantBuffer = true;
		cbDesc.isVolatile = true;
		cbDesc.maxVersions = 64;
		constBuf = device->createBuffer( cbDesc );
		if( !constBuf )
		{
			return false;
		}
	}

	if( !computePipeline || cachedComputeShader.Get() != progInfo.cs.Get() )
	{
		if( computePipeline )
		{
			const int retireSlot = ( int )( frameSeq % ( uint64 )NUM_FRAME_DATA );
			retiredPipelines[retireSlot].Append( computePipeline );
			computePipeline.Reset();
		}

		nvrhi::ComputePipelineDesc psoDesc;
		psoDesc.bindingLayouts = { computeBindingLayout };
		psoDesc.CS = progInfo.cs;
		computePipeline = R_CreateComputePipelineTimed( device, psoDesc );
		if( !computePipeline )
		{
			cachedComputeShader.Reset();
			return false;
		}
		cachedComputeShader = progInfo.cs;
	}

	return true;
}

bool idPreSkinManager::EnsureUploadBuffers( int ringSlot, uint32 needJobs, uint32 needGroups )
{
	const int retireSlot = ( int )( frameSeq % ( uint64 )NUM_FRAME_DATA );
	const uint32 reqJobs = Max( 1u, needJobs );
	const uint32 reqGroups = Max( 1u, needGroups );

	if( !jobBuf[ringSlot] || reqJobs > jobBufCap[ringSlot] )
	{
		if( jobBuf[ringSlot] )
		{
			retiredBuffers[retireSlot].Append( jobBuf[ringSlot] );
			jobBuf[ringSlot].Reset();
		}
		const uint32 newCap = Max( reqJobs, Max( jobBufCap[ringSlot] * 2u, 128u ) );
		jobBuf[ringSlot] = PreSkinCreateStructBuffer( device, va( "PreSkin/Jobs_%d", ringSlot ), newCap, sizeof( preSkinJob_t ) );
		if( !jobBuf[ringSlot] )
		{
			jobBufCap[ringSlot] = 0;
			return false;
		}
		jobBufCap[ringSlot] = newCap;
	}

	if( !groupBuf[ringSlot] || reqGroups > groupBufCap[ringSlot] )
	{
		if( groupBuf[ringSlot] )
		{
			retiredBuffers[retireSlot].Append( groupBuf[ringSlot] );
			groupBuf[ringSlot].Reset();
		}
		const uint32 newCap = Max( reqGroups, Max( groupBufCap[ringSlot] * 2u, 1024u ) );
		groupBuf[ringSlot] = PreSkinCreateStructBuffer( device, va( "PreSkin/GroupToJob_%d", ringSlot ), newCap, sizeof( uint32 ) );
		if( !groupBuf[ringSlot] )
		{
			groupBufCap[ringSlot] = 0;
			return false;
		}
		groupBufCap[ringSlot] = newCap;
	}

	return true;
}

nvrhi::IBindingSet* idPreSkinManager::GetOrCreateComputeBindingSet( int ringSlot, nvrhi::IBuffer* staticVB, nvrhi::IBuffer* jointBuf )
{
	void* keys[5] =
	{
		staticVB,
		jointBuf,
		jobBuf[ringSlot].Get(),
		groupBuf[ringSlot].Get(),
		preSkinPool.Get()
	};
	static_assert( sizeof( keys ) == sizeof( computeSetKeys[0][0] ), "computeSetKeys size mismatch" );

	for( int c = 0; c < COMPUTE_SET_CACHE_SLOTS; c++ )
	{
		if( computeSet[ringSlot][c] && memcmp( computeSetKeys[ringSlot][c], keys, sizeof( keys ) ) == 0 )
		{
			return computeSet[ringSlot][c].Get();
		}
	}

	int slot = -1;
	for( int c = 0; c < COMPUTE_SET_CACHE_SLOTS; c++ )
	{
		if( !computeSet[ringSlot][c] )
		{
			slot = c;
			break;
		}
	}
	if( slot < 0 )
	{
		slot = computeSetNextEvict[ringSlot];
		computeSetNextEvict[ringSlot] = ( slot + 1 ) % COMPUTE_SET_CACHE_SLOTS;
		const int retireSlot = ( int )( frameSeq % ( uint64 )NUM_FRAME_DATA );
		retiredBindingSets[retireSlot].Append( computeSet[ringSlot][slot] );
		computeSet[ringSlot][slot].Reset();
	}

	nvrhi::BindingSetDesc bsDesc;
	bsDesc.bindings =
	{
		nvrhi::BindingSetItem::ConstantBuffer( 0, constBuf ),
		nvrhi::BindingSetItem::RawBuffer_SRV( 0, staticVB ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, jointBuf, nvrhi::Format::UNKNOWN, nvrhi::EntireBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 2, jobBuf[ringSlot] ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 3, groupBuf[ringSlot] ),
		nvrhi::BindingSetItem::RawBuffer_UAV( 0, preSkinPool )
	};

	computeSet[ringSlot][slot] = device->createBindingSet( bsDesc, computeBindingLayout );
	if( !computeSet[ringSlot][slot] )
	{
		memset( computeSetKeys[ringSlot][slot], 0, sizeof( keys ) );
		return nullptr;
	}
	memcpy( computeSetKeys[ringSlot][slot], keys, sizeof( keys ) );
	return computeSet[ringSlot][slot].Get();
}

bool idPreSkinManager::PreSkinView( nvrhi::ICommandList* commandList, const viewDef_t* viewDef )
{
	if( !r_skinCompute.GetBool() || !r_useGPUSkinning.GetBool() )
	{
		if( preSkinPool != nullptr || entries.Num() > 0 )
		{
			ReleasePool();
		}
		return false;
	}

	if( device == nullptr || commandList == nullptr || viewDef == nullptr )
	{
		return false;
	}

	// Detect level load / static vertex buffer epoch change
	if( vertexCache.staticEpoch != lastStaticEpoch )
	{
		InvalidateWorld();
		lastStaticEpoch = vertexCache.staticEpoch;
	}
	else if( viewDef->isMainView && viewDef->invalidateHistory && lastResetFrameSeq != frameSeq )
	{
		InvalidateWorld();
	}

	nvrhi::IBuffer* const staticVB = vertexCache.staticData.vertexBuffer.GetAPIObject();
	const int64 staticVBSize = vertexCache.staticData.vertexBuffer.GetSize();
	if( staticVB == nullptr || staticVBSize < ( int64 )sizeof( idDrawVert ) )
	{
		return false;
	}

	const uint64 validFrameMask = ( uint64 )( ( vertexCache.currentFrame - 1 ) & VERTCACHE_FRAME_MASK );
	nvrhi::IBuffer* const frameJointBuf = vertexCache.frameData[vertexCache.drawListNum].jointBuffer.GetAPIObject();
	nvrhi::IBuffer* const staticJointBuf = vertexCache.staticData.jointBuffer.GetAPIObject();

	// Pass 1: scan viewDef->drawSurfs AND all 5 viewLight_t chains to discover every eligible skinned surface
	viewGroups.SetNum( 0 );
	viewGroupHash.Clear();
	viewGroupSurfs.SetNum( 0 );
	eligibleDrawSurfs.SetNum( 0 );

	auto considerSurf = [&]( drawSurf_t* surf )
	{
		if( surf == nullptr )
		{
			return;
		}
		// Always start unflagged (safe if viewDef is drawn for stereo left + right eyes)
		surf->surfFlags &= ( byte )~SURF_FLAG_PRESKINNED;

		// G-3: biased shadow-LOD surfaces (shadowModel != model) stay on standard VS skinning
		if( ( surf->surfFlags & SURF_FLAG_NO_PRESKIN ) != 0 )
		{
			return;
		}

		if( surf->jointCache == 0 || surf->gxBufferHandle != 0 )
		{
			return;
		}
		const viewEntity_t* space = surf->space;
		if( space == nullptr || space->preSkinEntityKey == 0 || ( r_woundCutouts.GetBool() && space->woundSlot != 0u ) )
		{
			return;
		}
		// Reset entry index until this view's pre-skinning succeeds
		space->preSkinEntryIdx = -1;

		const vertCacheHandle_t vbHandle = surf->ambientCache;
		if( vbHandle == 0 || !idVertexCache::CacheIsStatic( vbHandle ) )
		{
			return;
		}

		// SMP rule (RenderCommon.h): NEVER dereference surf->frontEndGeo on the backend!
		// Derive srcOffsetBytes and vertCount strictly from surf->ambientCache.
		const int64 srcOffsetBytes = idVertexCache::CacheStaticOffsetBytes( vbHandle );
		const int srcSizeBytes = idVertexCache::CacheSizeBytes( vbHandle );
		if( srcOffsetBytes < 0 || srcSizeBytes < ( int )sizeof( idDrawVert ) ||
			( srcOffsetBytes % ( int64 )sizeof( idDrawVert ) ) != 0 ||
			( srcSizeBytes % ( int )sizeof( idDrawVert ) ) != 0 ||
			srcOffsetBytes + ( int64 )srcSizeBytes > staticVBSize )
		{
			return;
		}

		// Validate jointCache for the current backend frame
		const vertCacheHandle_t jh = surf->jointCache;
		nvrhi::IBuffer* jointBuf = nullptr;
		int64 jointOffsetBytes = 0;
		if( idVertexCache::CacheIsStatic( jh ) )
		{
			jointBuf = staticJointBuf;
			jointOffsetBytes = idVertexCache::CacheStaticOffsetBytes( jh );
		}
		else
		{
			const uint64 jFrame = ( jh >> VERTCACHE_FRAME_SHIFT ) & VERTCACHE_FRAME_MASK;
			if( jFrame != validFrameMask )
			{
				return;
			}
			jointBuf = frameJointBuf;
			jointOffsetBytes = idVertexCache::CacheFrameOffsetBytes( jh );
		}
		if( jointBuf == nullptr || jointOffsetBytes < 0 || ( jointOffsetBytes % 16 ) != 0 )
		{
			return;
		}

		const uint64 entityKey = space->preSkinEntityKey;
		const uint32 modelId = space->preSkinModelId;
		const uint32 geomGen = space->preSkinGeomGen;
		const int keyHash = PreSkinHashKey( entityKey, modelId, geomGen );

		int vgIdx = -1;
		for( int idx = viewGroupHash.First( keyHash ); idx >= 0; idx = viewGroupHash.Next( idx ) )
		{
			const viewGroup_t& vg = viewGroups[idx];
			if( vg.entityKey == entityKey && vg.modelId == modelId && vg.geomGen == geomGen )
			{
				vgIdx = idx;
				break;
			}
		}

		if( vgIdx < 0 )
		{
			vgIdx = viewGroups.Num();
			viewGroup_t vg;
			vg.entityKey = entityKey;
			vg.modelId = modelId;
			vg.geomGen = geomGen;
			vg.poseVersion = space->preSkinPoseVersion;
			vg.jointCache = jh;
			vg.jointBuffer = jointBuf;
			vg.jointFloat4Off = ( uint32 )( jointOffsetBytes / 16 );
			vg.firstSurfIdx = -1;
			vg.numSurfs = 0;
			vg.entryIdx = -1;
			vg.writeSlot = -1;
			vg.needsSkin = false;
			vg.succeeded = false;
			viewGroups.Append( vg );
			viewGroupHash.Add( keyHash, vgIdx );
		}
		else
		{
			// If a secondary surface on the same key somehow carries a different joint palette,
			// leave it unflagged so it falls back to VS skinning with its own jointCache.
			if( viewGroups[vgIdx].jointCache != jh )
			{
				return;
			}
		}

		viewGroup_t& vg = viewGroups[vgIdx];
		bool dupSurf = false;
		for( int si = vg.firstSurfIdx; si >= 0; si = viewGroupSurfs[si].nextSurfIdx )
		{
			if( viewGroupSurfs[si].ambientCache == vbHandle )
			{
				dupSurf = true;
				break;
			}
		}
		if( !dupSurf )
		{
			viewGroupSurf_t vs;
			vs.ambientCache = vbHandle;
			vs.srcFirstVert = ( uint32 )( srcOffsetBytes / ( int64 )sizeof( idDrawVert ) );
			vs.vertCount = ( uint32 )( srcSizeBytes / ( int )sizeof( idDrawVert ) );
			vs.nextSurfIdx = vg.firstSurfIdx;
			const int newSurfIdx = viewGroupSurfs.Append( vs );
			vg.firstSurfIdx = newSurfIdx;
			vg.numSurfs++;
		}

		eligibleDrawSurf_t ed;
		ed.surf = surf;
		ed.viewGroupIdx = vgIdx;
		eligibleDrawSurfs.Append( ed );
	};

	if( viewDef->drawSurfs != nullptr && viewDef->numDrawSurfs > 0 )
	{
		for( int i = 0; i < viewDef->numDrawSurfs; i++ )
		{
			considerSurf( viewDef->drawSurfs[i] );
		}
	}

	for( const viewLight_t* vLight = viewDef->viewLights; vLight != nullptr; vLight = vLight->next )
	{
		for( drawSurf_t* s = vLight->globalShadows; s != nullptr; s = s->nextOnLight )
		{
			considerSurf( s );
		}
		for( drawSurf_t* s = vLight->localShadows; s != nullptr; s = s->nextOnLight )
		{
			considerSurf( s );
		}
		for( drawSurf_t* s = vLight->localInteractions; s != nullptr; s = s->nextOnLight )
		{
			considerSurf( s );
		}
		for( drawSurf_t* s = vLight->globalInteractions; s != nullptr; s = s->nextOnLight )
		{
			considerSurf( s );
		}
		for( drawSurf_t* s = vLight->translucentInteractions; s != nullptr; s = s->nextOnLight )
		{
			considerSurf( s );
		}
	}

	if( viewGroups.Num() == 0 )
	{
		return false;
	}

	// Lazily create pool & compute pipeline only once an eligible skinned surface is present
	if( !EnsurePool() || !EnsurePipeline() )
	{
		return false;
	}

	curFrameStats.hadActivity = true;

	// Pass 2: resolve entity table entries, allocate/grow 3-slot spans, and classify cache-hit vs dirty skin
	batchJointBufs.SetNum( 0 );
	int numDirtyEntities = 0;

	for( int gi = 0; gi < viewGroups.Num(); gi++ )
	{
		viewGroup_t& vg = viewGroups[gi];
		int32 entryIdx = FindEntityEntry( vg.entityKey, vg.modelId, vg.geomGen );
		const bool isNew = ( entryIdx < 0 );

		// Determine whether entry needs initial allocation or surface-set growth
		bool needsAlloc = isNew;
		if( !isNew )
		{
			const preSkinEntityEntry_t& existing = entries[entryIdx];
			for( int si = vg.firstSurfIdx; si >= 0; si = viewGroupSurfs[si].nextSurfIdx )
			{
				const vertCacheHandle_t ac = viewGroupSurfs[si].ambientCache;
				bool found = false;
				for( int k = 0; k < existing.surfaces.Num(); k++ )
				{
					if( existing.surfaces[k].ambientCache == ac )
					{
						found = true;
						break;
					}
				}
				if( !found )
				{
					needsAlloc = true;
					break;
				}
			}
		}

		if( needsAlloc )
		{
			mergedSurfsScratch.SetNum( 0 );
			if( !isNew )
			{
				const preSkinEntityEntry_t& existing = entries[entryIdx];
				for( int k = 0; k < existing.surfaces.Num(); k++ )
				{
					preSkinSurfaceRef_t copied = existing.surfaces[k];
					copied.lastSkinnedSlot = -1;
					mergedSurfsScratch.Append( copied );
				}
			}

			for( int si = vg.firstSurfIdx; si >= 0; si = viewGroupSurfs[si].nextSurfIdx )
			{
				const viewGroupSurf_t& vs = viewGroupSurfs[si];
				bool dup = false;
				for( int k = 0; k < mergedSurfsScratch.Num(); k++ )
				{
					if( mergedSurfsScratch[k].ambientCache == vs.ambientCache )
					{
						dup = true;
						break;
					}
				}
				if( !dup )
				{
					preSkinSurfaceRef_t ref;
					ref.ambientCache = vs.ambientCache;
					ref.srcFirstVert = vs.srcFirstVert;
					ref.subVertOffset = 0;
					ref.vertCount = vs.vertCount;
					ref.lastSeenFrameSeq = frameSeq;
					ref.lastSkinnedSlot = -1;
					mergedSurfsScratch.Append( ref );
				}
			}

			uint64 totalVerts64 = 0;
			for( int k = 0; k < mergedSurfsScratch.Num(); k++ )
			{
				mergedSurfsScratch[k].subVertOffset = ( uint32 )totalVerts64;
				totalVerts64 += ( uint64 )mergedSurfsScratch[k].vertCount;
			}

			if( totalVerts64 == 0 || totalVerts64 > ( uint64 )poolCapVerts )
			{
				curFrameStats.overflowFallbacks++;
				if( !poolOverflowWarned )
				{
					poolOverflowWarned = true;
					common->Warning( "PreSkinManager: preSkinPool (%d MiB) capacity exceeded; overflowing actors fall back to VS skinning", allocatedPoolMB );
				}
				continue;
			}

			const uint32 newTotalVerts = ( uint32 )totalVerts64;
			uint32 newVertBase[NUM_FRAME_DATA] = {};
			uint32 allocatedCount = 0;
			bool allocOk = true;
			for( uint32 k = 0; k < NUM_FRAME_DATA; k++ )
			{
				if( !AllocSpan( newTotalVerts, newVertBase[k] ) )
				{
					allocOk = false;
					break;
				}
				allocatedCount++;
			}

			if( !allocOk )
			{
				// Roll back never-used partial spans immediately
				for( uint32 k = 0; k < allocatedCount; k++ )
				{
					FreeSpanImmediate( newVertBase[k], newTotalVerts );
				}
				curFrameStats.overflowFallbacks++;
				if( !poolOverflowWarned )
				{
					poolOverflowWarned = true;
					common->Warning( "PreSkinManager: preSkinPool (%d MiB) full; overflowing actors fall back to VS skinning", allocatedPoolMB );
				}
				continue;
			}

			if( isNew )
			{
				entryIdx = AcquireEntitySlot();
				preSkinEntityEntry_t& e = entries[entryIdx];
				e.entityKey = vg.entityKey;
				e.modelId = vg.modelId;
				e.geomGen = vg.geomGen;
				e.inUse = true;
				e.activeSlot = -1;
				e.inFlightRasterSlot = -1;
				e.rtBoundSlot = -1;
				e.rtPinnedFrameSeq = 0;
				e.lastSeenFrameSeq = frameSeq;
				e.lastPreparedFrameSeq = 0;
				e.lastPreparedPoseVersion = 0;
				e.lastPreparedJointCache = 0;
				for( uint32 k = 0; k < NUM_FRAME_DATA; k++ )
				{
					e.hasSpan[k] = false;
					e.vertBase[k] = 0;
					e.lastSkinnedPoseVersion[k] = 0;
					e.lastSkinnedFrameSeq[k] = 0;
				}
				entryHash.Add( PreSkinHashKey( vg.entityKey, vg.modelId, vg.geomGen ), entryIdx );
				activeEntityCount++;
			}
			else
			{
				// Retire previous spans through the delayed NUM_FRAME_DATA ring before replacing
				preSkinEntityEntry_t& e = entries[entryIdx];
				for( uint32 k = 0; k < NUM_FRAME_DATA; k++ )
				{
					if( e.hasSpan[k] )
					{
						RetireSpan( e.vertBase[k], e.totalVerts );
					}
					e.lastSkinnedPoseVersion[k] = 0;
					e.lastSkinnedFrameSeq[k] = 0;
				}
				e.activeSlot = -1;
				e.inFlightRasterSlot = -1;
				e.rtBoundSlot = -1;
				e.rtPinnedFrameSeq = 0;
				e.lastPreparedFrameSeq = 0;
				e.lastPreparedPoseVersion = 0;
				e.lastPreparedJointCache = 0;
			}

			preSkinEntityEntry_t& e = entries[entryIdx];
			e.surfaces.SetNum( mergedSurfsScratch.Num() );
			for( int k = 0; k < mergedSurfsScratch.Num(); k++ )
			{
				e.surfaces[k] = mergedSurfsScratch[k];
			}
			e.totalVerts = newTotalVerts;
			for( uint32 k = 0; k < NUM_FRAME_DATA; k++ )
			{
				e.vertBase[k] = newVertBase[k];
				e.hasSpan[k] = true;
			}
		}

		preSkinEntityEntry_t& e = entries[entryIdx];
		e.lastSeenFrameSeq = frameSeq;
		vg.entryIdx = entryIdx;

		// O2-6: stamp per-surface lastSeenFrameSeq for every surface present in this view
		for( int si = vg.firstSurfIdx; si >= 0; si = viewGroupSurfs[si].nextSurfIdx )
		{
			const vertCacheHandle_t ac = viewGroupSurfs[si].ambientCache;
			for( int k = 0; k < e.surfaces.Num(); k++ )
			{
				if( e.surfaces[k].ambientCache == ac )
				{
					e.surfaces[k].lastSeenFrameSeq = frameSeq;
					break;
				}
			}
		}

		// Verify all surfaces seen in this view were already skinned into activeSlot before reusing
		bool allSeenSkinned = ( e.activeSlot >= 0 );
		if( allSeenSkinned )
		{
			for( int k = 0; k < e.surfaces.Num(); k++ )
			{
				if( e.surfaces[k].lastSeenFrameSeq == frameSeq && e.surfaces[k].lastSkinnedSlot != e.activeSlot )
				{
					allSeenSkinned = false;
					break;
				}
			}
		}

		const uint64 poseVer = vg.poseVersion;

		// Case 1: already skinned/prepared earlier in this same frame (e.g. mirror subview or stereo second eye)
		if( allSeenSkinned && e.lastPreparedFrameSeq == frameSeq && e.activeSlot >= 0 &&
			( ( poseVer != 0 && poseVer == e.lastPreparedPoseVersion ) ||
			  ( poseVer == 0 && vg.jointCache == e.lastPreparedJointCache ) ) )
		{
			vg.needsSkin = false;
			vg.succeeded = true;
			curFrameStats.entitiesReused++;
			continue;
		}

		// Case 2: new frame, stationary actor cache hit (non-zero poseVersion unchanged from activeSlot)
		if( allSeenSkinned && e.lastPreparedFrameSeq != frameSeq && poseVer != 0 &&
			e.activeSlot >= 0 && e.lastSkinnedPoseVersion[e.activeSlot] == poseVer )
		{
			e.inFlightRasterSlot = e.activeSlot;
			e.lastPreparedFrameSeq = frameSeq;
			e.lastPreparedPoseVersion = poseVer;
			e.lastPreparedJointCache = vg.jointCache;
			vg.needsSkin = false;
			vg.succeeded = true;
			curFrameStats.entitiesReused++;
			continue;
		}

		// Case 3: dirty pose -> pick writeSlot excluding {inFlightRasterSlot, rtBoundSlot, activeSlot} (oldest LRU)
		if( e.lastPreparedFrameSeq != frameSeq )
		{
			e.inFlightRasterSlot = e.activeSlot;
			if( e.rtBoundSlot >= 0 && frameSeq > e.rtPinnedFrameSeq + ( uint64 )NUM_FRAME_DATA )
			{
				e.rtBoundSlot = -1;
			}
		}

		int writeSlot = -1;
		uint64 oldestSeq = UINT64_MAX;
		for( int s = 0; s < ( int )NUM_FRAME_DATA; s++ )
		{
			if( !e.hasSpan[s] )
			{
				continue;
			}
			if( s == e.inFlightRasterSlot || s == e.rtBoundSlot || s == e.activeSlot )
			{
				continue;
			}
			if( e.lastSkinnedFrameSeq[s] < oldestSeq )
			{
				oldestSeq = e.lastSkinnedFrameSeq[s];
				writeSlot = s;
			}
		}
		if( writeSlot < 0 )
		{
			// G-6: prefer any slot not active in this frame AND not pinned by RT (e.g. previous-frame
			// inFlightRasterSlot, already serialized by PreSkinView's barrier) before overwriting rtBoundSlot.
			oldestSeq = UINT64_MAX;
			for( int s = 0; s < ( int )NUM_FRAME_DATA; s++ )
			{
				if( !e.hasSpan[s] || s == e.activeSlot || s == e.rtBoundSlot )
				{
					continue;
				}
				if( e.lastSkinnedFrameSeq[s] < oldestSeq )
				{
					oldestSeq = e.lastSkinnedFrameSeq[s];
					writeSlot = s;
				}
			}
		}
		if( writeSlot < 0 )
		{
			for( int s = 0; s < ( int )NUM_FRAME_DATA; s++ )
			{
				if( e.hasSpan[s] && s != e.activeSlot )
				{
					writeSlot = s;
					break;
				}
			}
		}
		if( writeSlot < 0 )
		{
			writeSlot = 0;
		}

		vg.writeSlot = writeSlot;
		vg.needsSkin = true;
		vg.succeeded = true;
		numDirtyEntities++;

		batchJointBufs.AddUnique( vg.jointBuffer );
	}

	// Pass 3: dispatch compute pre-skinning for all dirty entities inside ONE explicit barrier bracket
	bool dispatchedAny = false;
	bool dispatchOk = true;

	if( numDirtyEntities > 0 )
	{
		static constexpr uint32 MAX_CHUNK_JOBS = 65535u;
		static constexpr uint32 MAX_CHUNK_GROUPS = 65535u;
		static constexpr uint32 MAX_JOB_VERTS = 65535u * 64u;

		const int ringSlot = ( int )( frameSeq % ( uint64 )NUM_FRAME_DATA );

		// Pre-measure max jobs/groups per dispatch chunk so buffers & binding sets are ready BEFORE the UAV barrier
		uint32 maxChunkJobs = 0;
		uint32 maxChunkGroups = 0;
		for( int bi = 0; bi < batchJointBufs.Num(); bi++ )
		{
			nvrhi::IBuffer* const jb = batchJointBufs[bi];
			uint32 curJobs = 0;
			uint32 curGroups = 0;
			for( int gi = 0; gi < viewGroups.Num(); gi++ )
			{
				const viewGroup_t& vg = viewGroups[gi];
				if( !vg.needsSkin || !vg.succeeded || vg.jointBuffer != jb )
				{
					continue;
				}
				const preSkinEntityEntry_t& e = entries[vg.entryIdx];
				const bool skinAllSurfs = ( e.rtBoundSlot >= 0 );
				for( int k = 0; k < e.surfaces.Num(); k++ )
				{
					if( !skinAllSurfs && e.surfaces[k].lastSeenFrameSeq != frameSeq )
					{
						continue;
					}
					uint32 rem = e.surfaces[k].vertCount;
					while( rem > 0u )
					{
						const uint32 chunkV = Min( rem, MAX_JOB_VERTS );
						const uint32 chunkG = ( chunkV + 63u ) / 64u;
						if( curJobs > 0u && ( curJobs + 1u > MAX_CHUNK_JOBS || curGroups + chunkG > MAX_CHUNK_GROUPS ) )
						{
							maxChunkJobs = Max( maxChunkJobs, curJobs );
							maxChunkGroups = Max( maxChunkGroups, curGroups );
							curJobs = 0;
							curGroups = 0;
						}
						curJobs += 1u;
						curGroups += chunkG;
						rem -= chunkV;
					}
				}
			}
			maxChunkJobs = Max( maxChunkJobs, curJobs );
			maxChunkGroups = Max( maxChunkGroups, curGroups );
		}

		if( maxChunkJobs == 0u || maxChunkGroups == 0u || !EnsureUploadBuffers( ringSlot, maxChunkJobs, maxChunkGroups ) )
		{
			dispatchOk = false;
		}
		else
		{
			// Ensure binding set exists for every batch jointBuffer before transitioning preSkinPool
			for( int bi = 0; bi < batchJointBufs.Num(); bi++ )
			{
				if( GetOrCreateComputeBindingSet( ringSlot, staticVB, batchJointBufs[bi] ) == nullptr )
				{
					dispatchOk = false;
					break;
				}
			}
		}

		if( dispatchOk )
		{
			// Single Pre-CS UAV transition
			commandList->setBufferState( preSkinPool, nvrhi::ResourceStates::UnorderedAccess );
			commandList->commitBarriers();

			for( int bi = 0; bi < batchJointBufs.Num(); bi++ )
			{
				nvrhi::IBuffer* const jb = batchJointBufs[bi];
				nvrhi::IBindingSet* const bindSet = GetOrCreateComputeBindingSet( ringSlot, staticVB, jb );
				if( bindSet == nullptr )
				{
					dispatchOk = false;
					break;
				}

				batchJobs.SetNum( 0 );
				batchGroups.SetNum( 0 );
				uint32 chunkVertsTotal = 0u;

				auto flushChunk = [&]()
				{
					const uint32 numJobs = ( uint32 )batchJobs.Num();
					const uint32 totalGroups = ( uint32 )batchGroups.Num();
					if( numJobs == 0u || totalGroups == 0u )
					{
						return;
					}

					commandList->writeBuffer( jobBuf[ringSlot], batchJobs.Ptr(), ( size_t )numJobs * sizeof( preSkinJob_t ) );
					commandList->writeBuffer( groupBuf[ringSlot], batchGroups.Ptr(), ( size_t )totalGroups * sizeof( uint32 ) );

					const uint32 parms[4] = { numJobs, chunkVertsTotal, totalGroups, 0u };
					commandList->writeBuffer( constBuf, parms, sizeof( parms ) );

					nvrhi::ComputeState state;
					state.pipeline = computePipeline;
					state.bindings = { bindSet };
					commandList->setComputeState( state );

					commandList->dispatch( totalGroups, 1u, 1u );

					dispatchedAny = true;
					curFrameStats.jobs += numJobs;
					curFrameStats.verts += chunkVertsTotal;

					batchJobs.SetNum( 0 );
					batchGroups.SetNum( 0 );
					chunkVertsTotal = 0u;
				};

				for( int gi = 0; gi < viewGroups.Num(); gi++ )
				{
					const viewGroup_t& vg = viewGroups[gi];
					if( !vg.needsSkin || !vg.succeeded || vg.jointBuffer != jb )
					{
						continue;
					}

					const preSkinEntityEntry_t& e = entries[vg.entryIdx];
					const uint32 slotVertBase = e.vertBase[vg.writeSlot];
					const bool skinAllSurfs = ( e.rtBoundSlot >= 0 );

					for( int k = 0; k < e.surfaces.Num(); k++ )
					{
						const preSkinSurfaceRef_t& sr = e.surfaces[k];
						if( !skinAllSurfs && sr.lastSeenFrameSeq != frameSeq )
						{
							continue;
						}
						uint32 localOff = 0u;
						while( localOff < sr.vertCount )
						{
							const uint32 chunkV = Min( sr.vertCount - localOff, MAX_JOB_VERTS );
							const uint32 chunkG = ( chunkV + 63u ) / 64u;

							if( batchJobs.Num() > 0 &&
								( ( uint32 )batchJobs.Num() + 1u > MAX_CHUNK_JOBS ||
								  ( uint32 )batchGroups.Num() + chunkG > MAX_CHUNK_GROUPS ) )
							{
								flushChunk();
							}

							const uint32 jobIdx = ( uint32 )batchJobs.Num();
							preSkinJob_t job;
							job.srcFirstVert = sr.srcFirstVert + localOff;
							job.dstFirstVert = slotVertBase + sr.subVertOffset + localOff;
							job.vertCount = chunkV;
							job.jointFloat4Off = vg.jointFloat4Off;
							job.pad0 = 0u;
							job.pad1 = 0u;
							job.pad2 = 0u;
							job.pad3 = 0u;
							batchJobs.Append( job );

							const int groupBase = batchGroups.Num();
							batchGroups.SetNum( groupBase + ( int )chunkG );
							uint32* dstG = batchGroups.Ptr() + groupBase;
							const uint32 jobPrefix = jobIdx << 16u;
							for( uint32 g = 0u; g < chunkG; g++ )
							{
								dstG[g] = jobPrefix | g;
							}

							chunkVertsTotal += chunkV;
							localOff += chunkV;
						}
					}
				}

				flushChunk();
			}

			// Single Post-CS transition to VertexBuffer only (O2-7 / Trap 3):
			// avoids an extra (VB|SRV|ASBI)->VB barrier on the first raster draw;
			// SsrRtPass transitions VB -> ASBI/SRV between render passes when RT is active.
			commandList->setBufferState( preSkinPool, nvrhi::ResourceStates::VertexBuffer );
			commandList->commitBarriers();
		}
	}

	// Commit newly skinned entity slots only when compute dispatch succeeded
	if( dispatchOk )
	{
		for( int gi = 0; gi < viewGroups.Num(); gi++ )
		{
			const viewGroup_t& vg = viewGroups[gi];
			if( !vg.needsSkin || !vg.succeeded )
			{
				continue;
			}
			preSkinEntityEntry_t& e = entries[vg.entryIdx];
			if( e.rtBoundSlot == vg.writeSlot )
			{
				e.rtBoundSlot = -1;
			}
			e.activeSlot = vg.writeSlot;
			e.lastSkinnedPoseVersion[vg.writeSlot] = vg.poseVersion;
			e.lastSkinnedFrameSeq[vg.writeSlot] = frameSeq;
			e.lastPreparedFrameSeq = frameSeq;
			e.lastPreparedPoseVersion = vg.poseVersion;
			e.lastPreparedJointCache = vg.jointCache;
			const bool skinAllSurfs = ( e.rtBoundSlot >= 0 );
			for( int k = 0; k < e.surfaces.Num(); k++ )
			{
				if( skinAllSurfs || e.surfaces[k].lastSeenFrameSeq == frameSeq )
				{
					e.surfaces[k].lastSkinnedSlot = vg.writeSlot;
				}
				else if( e.surfaces[k].lastSkinnedSlot == vg.writeSlot )
				{
					// Recycled slot was not refreshed for this unseen surface; prevent stale-pose match
					e.surfaces[k].lastSkinnedSlot = -1;
				}
			}
			curFrameStats.entitiesSkinned++;
		}
	}
	else
	{
		for( int gi = 0; gi < viewGroups.Num(); gi++ )
		{
			if( viewGroups[gi].needsSkin )
			{
				viewGroups[gi].succeeded = false;
			}
		}
	}

	// Pass 4: stamp viewEntity_t::preSkinEntryIdx and SURF_FLAG_PRESKINNED on all covered drawSurfs
	for( int i = 0; i < eligibleDrawSurfs.Num(); i++ )
	{
		const eligibleDrawSurf_t& ed = eligibleDrawSurfs[i];
		const viewGroup_t& vg = viewGroups[ed.viewGroupIdx];
		if( !vg.succeeded || vg.entryIdx < 0 )
		{
			continue;
		}
		ed.surf->space->preSkinEntryIdx = vg.entryIdx;
		ed.surf->surfFlags |= ( byte )SURF_FLAG_PRESKINNED;
	}

	return dispatchedAny;
}

int32 idPreSkinManager::ResolveDrawSurfVertBase( int32 entryIdx, vertCacheHandle_t ambientCache ) const
{
	if( !IsActive() || entryIdx < 0 || entryIdx >= entries.Num() )
	{
		return -1;
	}
	const preSkinEntityEntry_t& e = entries[entryIdx];
	if( !e.inUse || e.activeSlot < 0 || e.activeSlot >= ( int )NUM_FRAME_DATA || !e.hasSpan[e.activeSlot] )
	{
		return -1;
	}

	const uint32 base = e.vertBase[e.activeSlot];
	const int numSurfs = e.surfaces.Num();
	for( int i = 0; i < numSurfs; i++ )
	{
		if( e.surfaces[i].ambientCache == ambientCache )
		{
			return ( e.surfaces[i].lastSkinnedSlot == e.activeSlot ) ? ( int32 )( base + e.surfaces[i].subVertOffset ) : -1;
		}
	}
	return -1;
}

bool idPreSkinManager::IsActive() const
{
	return ( preSkinPool != nullptr ) && r_skinCompute.GetBool() && r_useGPUSkinning.GetBool();
}

nvrhi::IBuffer* idPreSkinManager::GetPreSkinPoolBuffer() const
{
	return IsActive() ? preSkinPool.Get() : nullptr;
}

uint64 idPreSkinManager::GetPreSkinPoolGen() const
{
	return poolGen;
}

nvrhi::IBuffer* idPreSkinManager::GetDummyRawBuffer()
{
	if( !dummyRawBuf && device != nullptr )
	{
		nvrhi::BufferDesc desc;
		desc.byteSize = 64;
		desc.debugName = "PreSkin/DummyRaw";
		desc.canHaveRawViews = true;
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		dummyRawBuf = device->createBuffer( desc );
	}
	return dummyRawBuf.Get();
}

bool idPreSkinManager::LookupEntityRtSlot( uint64 entityKey, uint32 modelId, uint32 geomGen,
										   vertCacheHandle_t expectedAmbientCache,
										   uint32& outVertBase, uint32& outVertCount,
										   int& outSlot ) const
{
	if( !IsActive() || entityKey == 0 || expectedAmbientCache == 0 )
	{
		return false;
	}

	const int32 entryIdx = FindEntityEntry( entityKey, modelId, geomGen );
	if( entryIdx < 0 )
	{
		return false;
	}

	const preSkinEntityEntry_t& e = entries[entryIdx];
	// Require single-surface contiguous layout, exact surface identity match, AND freshly
	// validated/skinned in the current frame so RT BLAS vertex indexing 0..vertCount-1 is
	// guaranteed 1:1 with preSkinPool and never stale for offscreen or multi-surface actors.
	if( !e.inUse || e.activeSlot < 0 || e.activeSlot >= ( int )NUM_FRAME_DATA ||
		!e.hasSpan[e.activeSlot] || e.totalVerts == 0u ||
		e.surfaces.Num() != 1 || e.lastSeenFrameSeq != frameSeq ||
		e.surfaces[0].lastSkinnedSlot != e.activeSlot ||
		e.surfaces[0].ambientCache != expectedAmbientCache )
	{
		return false;
	}

	outVertBase = e.vertBase[e.activeSlot];
	outVertCount = e.totalVerts;
	outSlot = e.activeSlot;
	return true;
}

bool idPreSkinManager::IsRtBoundSlotValid( uint64 entityKey, uint32 modelId, uint32 geomGen,
										   int slot, uint32 expectedVertBase,
										   vertCacheHandle_t expectedAmbientCache ) const
{
	if( !IsActive() || entityKey == 0 || slot < 0 || slot >= ( int )NUM_FRAME_DATA || expectedAmbientCache == 0 )
	{
		return false;
	}

	const int32 entryIdx = FindEntityEntry( entityKey, modelId, geomGen );
	if( entryIdx < 0 )
	{
		return false;
	}

	const preSkinEntityEntry_t& e = entries[entryIdx];
	return e.inUse && e.surfaces.Num() == 1 && e.hasSpan[slot] &&
		   e.vertBase[slot] == expectedVertBase && e.rtBoundSlot == slot &&
		   e.surfaces[0].lastSkinnedSlot != -1 &&
		   e.surfaces[0].ambientCache == expectedAmbientCache;
}

void idPreSkinManager::PinRtBoundSlot( uint64 entityKey, uint32 modelId, uint32 geomGen, int slot )
{
	if( !IsActive() || entityKey == 0 )
	{
		return;
	}

	const int32 entryIdx = FindEntityEntry( entityKey, modelId, geomGen );
	if( entryIdx < 0 )
	{
		return;
	}

	preSkinEntityEntry_t& e = entries[entryIdx];
	if( !e.inUse )
	{
		return;
	}

	if( slot >= 0 && slot < ( int )NUM_FRAME_DATA && e.hasSpan[slot] )
	{
		e.rtBoundSlot = slot;
		e.rtPinnedFrameSeq = frameSeq;
	}
	else
	{
		e.rtBoundSlot = -1;
	}
}

void idPreSkinManager::GetCensusStats( preSkinCensusStats_t& out ) const
{
	memset( &out, 0, sizeof( out ) );
	out.active = IsActive();
	out.poolCapBytes = poolCapVerts * PRESKIN_VERT_STRIDE;
	out.poolUsedBytes = poolUsedVerts * PRESKIN_VERT_STRIDE;
	out.poolPeakBytes = poolPeakVerts * PRESKIN_VERT_STRIDE;
	out.activeEntities = activeEntityCount;

	const frameStats_t& recent = curFrameStats.hadActivity ? curFrameStats : lastFrameStats;
	out.lastFrameEntitiesSkinned = recent.entitiesSkinned;
	out.lastFrameEntitiesReused = recent.entitiesReused;
	out.lastFrameJobs = recent.jobs;
	out.lastFrameVerts = recent.verts;
	out.lastFrameOverflowFallbacks = recent.overflowFallbacks;

	out.totalFramesActive = totalFramesActive;
	out.totalEntitiesSkinned = totalEntitiesSkinned;
	out.totalEntitiesReused = totalEntitiesReused;
	out.totalJobs = totalJobs;
	out.totalVerts = totalVerts;
	out.totalOverflowFallbacks = totalOverflowFallbacks;
}

void idPreSkinManager::ResetCensusStats()
{
	memset( &curFrameStats, 0, sizeof( curFrameStats ) );
	memset( &lastFrameStats, 0, sizeof( lastFrameStats ) );
	poolPeakVerts = poolUsedVerts;
	totalFramesActive = 0;
	totalEntitiesSkinned = 0;
	totalEntitiesReused = 0;
	totalJobs = 0;
	totalVerts = 0;
	totalOverflowFallbacks = 0;
}
