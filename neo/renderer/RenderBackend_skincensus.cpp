/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2024 Robert Beckebans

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

#include "RenderCommon.h"
#include "RenderBackend.h"
#include "../d3xp/anim/AnimCensus.h"
#include <atomic>

// ============================================================================
// WP-U0: Zero-allocation renderer skinning, pass, and RT BLAS telemetry
// ============================================================================

// Group 1 (Frontend ring & repeat-pose table):
// - s_skinFrontendMode: written on the main thread once per frame at the swap (SkinProfilePublishCompletedFrame),
//   read relaxed by frontend and parallel R_AddSingleModel job threads.
// - s_skinFeRing[vertexCache.listNum]: written concurrently by the game/frontend thread and parallel R_AddSingleModel
//   worker threads via relaxed atomics (instMd5/instGltf/feCallback) and serially after frontEndJobList->Wait()
//   (poseViewEntities, poseAudit*); emptied for the upcoming frontend slot ((vertexCache.currentFrame + 1) % NUM_FRAME_DATA)
//   on the main thread at the swap (with game thread joined) so dropped frames cannot leak, and harvested on the
//   main/backend thread at the end of ExecuteBackEndCommands from disjoint slot vertexCache.drawListNum.
// - s_skinInstChildTicks: thread_local per-thread nested tick accumulator so nested InstantiateDynamicModel / callback calls
//   never double-count.
// - s_skinPoseTable: written serially on the frontend/game thread in R_AddModels after frontEndJobList->Wait(), and cleared
//   only on the main thread in R_SkinCensusReset while the game thread is joined/idle.
struct skinFrontendSlot_t
{
	std::atomic<uint64>	instMd5Calls;
	std::atomic<uint64>	instMd5Verts;
	std::atomic<uint64>	instMd5Ticks;
	std::atomic<uint64>	instGltfCalls;
	std::atomic<uint64>	instGltfVerts;
	std::atomic<uint64>	instGltfTicks;
	std::atomic<uint64>	feCallbackCalls;
	std::atomic<uint64>	feCallbackTicks;
	std::atomic<uint64>	poseViewEntities;
	std::atomic<uint64>	poseAuditEntities;
	std::atomic<uint64>	poseRepeatEntities;
	std::atomic<uint64>	poseAuditTicks;
};

static const int SKIN_POSE_TABLE_SIZE = 4096;	// power of two; max live skinned entities is ~800 (VERTCACHE_JOINT_MEMORY_PER_FRAME)
static const int SKIN_POSE_MAX_PROBE = 16;

struct skinPoseEntry_t
{
	const void*				world;
	const idRenderModel*	hModel;
	uint64					lastPoseHash;
	int						uniqueId;
	int						lastFrameCount;
};

static std::atomic<int>		s_skinFrontendMode{ 0 };
static skinFrontendSlot_t	s_skinFeRing[NUM_FRAME_DATA];
static thread_local uint64	s_skinInstChildTicks = 0;
static skinPoseEntry_t		s_skinPoseTable[SKIN_POSE_TABLE_SIZE];

// Group 2 (Backend current/last frame counters, per-frame surface dedup table, warm-up & rolling census):
// - Begun, recorded, published, reset, and printed exclusively on the single main/backend thread.
// - R_SkinCensusPrint / R_SkinCensus_f read only s_skinBeLast (a completed post-warmup frame) and s_skinRollingStats.
static const int SKIN_DEDUP_TABLE_SIZE = 8192;	// power of two
static const int SKIN_DEDUP_MAX_PROBE = 32;
compile_time_assert( BP_COUNT + 2 <= 64 );		// passMask holds BP_0..BP_COUNT-1 plus depth_1x and depth_msaa bits

struct skinSurfDedupEntry_t
{
	vertCacheHandle_t	jointCache;
	vertCacheHandle_t	ambientCache;
	vertCacheHandle_t	indexCache;
	uint64				passMask;
	uint32				epoch;
};

struct skinBackendSlot_t
{
	int		frameCount;

	// Harvested frontend totals for this frame
	uint64	instMd5Calls;
	uint64	instMd5Verts;
	uint64	instMd5Ticks;
	uint64	instGltfCalls;
	uint64	instGltfVerts;
	uint64	instGltfTicks;
	uint64	feCallbackCalls;
	uint64	feCallbackTicks;
	uint64	poseViewEntities;
	uint64	poseAuditEntities;
	uint64	poseRepeatEntities;
	uint64	poseAuditTicks;

	// Backend frame totals
	uint64	skinnedDraws;
	uint64	skinnedIndexes;
	uint64	vsSkinnedDraws;
	uint64	vsSkinnedIndexes;
	uint64	preSkinnedDraws;
	uint64	preSkinnedIndexes;
	uint64	uniqueSkinnedIndexes;
	uint64	skinnedVerts;
	uint64	uniqueSkinnedVerts;
	uint64	uniqueSkinnedSurfs;
	uint64	dedupOverflows;
	uint64	bindSkinnedCreated;
	uint64	jointBufferBytes;
	uint64	preSkinCpuMicroSec;
	uint64	preSkinGpuMicroSec;

	// Per-BP_* pass metrics
	uint64	passCpuMicroSec[BP_COUNT];
	uint64	passTotalDraws[BP_COUNT];
	uint64	passSkinnedDraws[BP_COUNT];
	uint64	passSkinnedIndexes[BP_COUNT];
	uint64	passUniqueSkinnedIndexes[BP_COUNT];
	uint64	passSkinnedVerts[BP_COUNT];

	// Depth split: [0] = 1x depth, [1] = MSAA depth (partitioning BP_DEPTH)
	uint64	depthSubCpuMicroSec[2];
	uint64	depthSubGpuMicroSec[2];
	uint64	depthSubTotalDraws[2];
	uint64	depthSubSkinnedDraws[2];
	uint64	depthSubSkinnedIndexes[2];
	uint64	depthSubUniqueSkinnedIndexes[2];
	uint64	depthSubSkinnedVerts[2];

	// SsrRtPass GPU timers (microseconds, static vs animated BLAS split)
	uint64	rtGpuHiZTraceUs;
	uint64	rtGpuBlasStaticUs;
	uint64	rtGpuBlasAnimUs;
	uint64	rtGpuTlasUs;
	uint64	rtGpuClassifyUs;
	uint64	rtGpuMissUs;
	uint64	rtGpuSkinUs;
};

struct skinRollingStats_t
{
	uint64				frames;
	uint64				peakJointBufferBytes;
	skinBackendSlot_t	sum;
};

static skinBackendSlot_t		s_skinBeCurrent;
static skinBackendSlot_t		s_skinBeLast;
static bool						s_skinBeCurrentReady = false;
static bool						s_skinHasLast = false;
static int						s_skinWarmupRemaining = 0;
static int						s_skinAutoPrintRemaining = 0;
static skinRollingStats_t		s_skinRollingStats;
static skinSurfDedupEntry_t		s_skinDedupTable[SKIN_DEDUP_TABLE_SIZE];
static uint32					s_skinDedupEpoch = 0;

static void R_SkinZeroFeSlot( int slot )
{
	skinFrontendSlot_t& fe = s_skinFeRing[slot];
	fe.instMd5Calls.store( 0, std::memory_order_relaxed );
	fe.instMd5Verts.store( 0, std::memory_order_relaxed );
	fe.instMd5Ticks.store( 0, std::memory_order_relaxed );
	fe.instGltfCalls.store( 0, std::memory_order_relaxed );
	fe.instGltfVerts.store( 0, std::memory_order_relaxed );
	fe.instGltfTicks.store( 0, std::memory_order_relaxed );
	fe.feCallbackCalls.store( 0, std::memory_order_relaxed );
	fe.feCallbackTicks.store( 0, std::memory_order_relaxed );
	fe.poseViewEntities.store( 0, std::memory_order_relaxed );
	fe.poseAuditEntities.store( 0, std::memory_order_relaxed );
	fe.poseRepeatEntities.store( 0, std::memory_order_relaxed );
	fe.poseAuditTicks.store( 0, std::memory_order_relaxed );
}

int R_SkinProfileFrontendMode()
{
	return s_skinFrontendMode.load( std::memory_order_relaxed );
}

void R_SkinProfileBeginInstScope( uint64& outSavedChildTicks, uint64& outStartTicks )
{
	outSavedChildTicks = s_skinInstChildTicks;
	s_skinInstChildTicks = 0;
	outStartTicks = ( uint64 )Sys_GetClockTicks();
}

uint64 R_SkinProfileEndInstScope( uint64 savedChildTicks, uint64 startTicks )
{
	const uint64 endTicks = ( uint64 )Sys_GetClockTicks();
	const uint64 grossTicks = ( endTicks > startTicks ) ? ( endTicks - startTicks ) : 0;
	const uint64 childTicks = s_skinInstChildTicks;
	const uint64 selfTicks = ( grossTicks > childTicks ) ? ( grossTicks - childTicks ) : 0;
	s_skinInstChildTicks = savedChildTicks + grossTicks;
	return selfTicks;
}

void R_SkinProfileRecordInst( skinInstKind_t kind, uint64 verts, uint64 selfTicks )
{
	const uint32 slot = ( ( uint32 )vertexCache.listNum < NUM_FRAME_DATA ) ? ( uint32 )vertexCache.listNum : 0u;
	skinFrontendSlot_t& fe = s_skinFeRing[slot];
	if( kind == SKIN_INST_MD5 )
	{
		fe.instMd5Calls.fetch_add( 1, std::memory_order_relaxed );
		fe.instMd5Verts.fetch_add( verts, std::memory_order_relaxed );
		fe.instMd5Ticks.fetch_add( selfTicks, std::memory_order_relaxed );
	}
	else if( kind == SKIN_INST_GLTF )
	{
		fe.instGltfCalls.fetch_add( 1, std::memory_order_relaxed );
		fe.instGltfVerts.fetch_add( verts, std::memory_order_relaxed );
		fe.instGltfTicks.fetch_add( selfTicks, std::memory_order_relaxed );
	}
	else
	{
		fe.feCallbackCalls.fetch_add( 1, std::memory_order_relaxed );
		fe.feCallbackTicks.fetch_add( selfTicks, std::memory_order_relaxed );
	}
}

void R_SkinProfileRecordPoseViewEntities( uint64 count )
{
	const uint32 slot = ( ( uint32 )vertexCache.listNum < NUM_FRAME_DATA ) ? ( uint32 )vertexCache.listNum : 0u;
	s_skinFeRing[slot].poseViewEntities.fetch_add( count, std::memory_order_relaxed );
}

void R_SkinProfileAuditEntityPose( const void* world, int uniqueId, const idRenderModel* hModel, const void* jointBytes, size_t jointByteLen, int frameCount )
{
	if( uniqueId <= 0 || jointBytes == NULL || jointByteLen == 0 )
	{
		return;
	}

	const uint64 startTicks = ( uint64 )Sys_GetClockTicks();

	uint64 keyHash = ( ( uint64 )( uintptr_t )world * 0x9E3779B97F4A7C15ull ) ^ ( ( uint64 )( uint32 )uniqueId * 0xBF58476D1CE4E5B9ull );
	keyHash ^= keyHash >> 29;
	const uint32 mask = ( uint32 )( SKIN_POSE_TABLE_SIZE - 1 );

	int targetIdx = -1;
	int oldestIdx = ( int )( keyHash & mask );
	int oldestFrame = 0x7fffffff;

	for( int step = 0; step < SKIN_POSE_MAX_PROBE; step++ )
	{
		const int idx = ( int )( ( ( uint32 )keyHash + ( uint32 )step ) & mask );
		const skinPoseEntry_t& e = s_skinPoseTable[idx];
		if( e.uniqueId == uniqueId && e.world == world )
		{
			if( e.lastFrameCount == frameCount )
			{
				// Already audited in an earlier view (e.g. mirror subview) during this same tr.frameCount.
				return;
			}
			targetIdx = idx;
			break;
		}
		if( e.uniqueId == 0 )
		{
			targetIdx = idx;
			break;
		}
		if( e.lastFrameCount < oldestFrame )
		{
			oldestFrame = e.lastFrameCount;
			oldestIdx = idx;
		}
	}
	if( targetIdx < 0 )
	{
		targetIdx = oldestIdx;
	}

	// 64-bit FNV-1a over finalized entity joint matrices.
	uint64 poseHash = 14695981039346656037ull;
	const uint8* bytes = static_cast<const uint8*>( jointBytes );
	for( size_t i = 0; i < jointByteLen; i++ )
	{
		poseHash ^= ( uint64 )bytes[i];
		poseHash *= 1099511628211ull;
	}

	skinPoseEntry_t& dst = s_skinPoseTable[targetIdx];
	const bool hadPrev = ( dst.uniqueId == uniqueId && dst.world == world && dst.hModel == hModel && dst.lastFrameCount > 0 );
	const bool repeated = hadPrev && ( dst.lastPoseHash == poseHash );

	dst.world = world;
	dst.hModel = hModel;
	dst.lastPoseHash = poseHash;
	dst.uniqueId = uniqueId;
	dst.lastFrameCount = frameCount;

	const uint64 endTicks = ( uint64 )Sys_GetClockTicks();
	const uint64 elapsedTicks = ( endTicks > startTicks ) ? ( endTicks - startTicks ) : 0;

	const uint32 slot = ( ( uint32 )vertexCache.listNum < NUM_FRAME_DATA ) ? ( uint32 )vertexCache.listNum : 0u;
	skinFrontendSlot_t& fe = s_skinFeRing[slot];
	fe.poseAuditEntities.fetch_add( 1, std::memory_order_relaxed );
	if( repeated )
	{
		fe.poseRepeatEntities.fetch_add( 1, std::memory_order_relaxed );
	}
	fe.poseAuditTicks.fetch_add( elapsedTicks, std::memory_order_relaxed );
}

static void R_SkinCensusPrint();

void idRenderBackend::SkinProfileBeginBackendFrame()
{
	memset( &s_skinBeCurrent, 0, sizeof( s_skinBeCurrent ) );
	s_skinBeCurrent.frameCount = tr.frameCount;
	s_skinBeCurrentReady = false;

	s_skinDedupEpoch++;
	if( s_skinDedupEpoch == 0 )
	{
		memset( s_skinDedupTable, 0, sizeof( s_skinDedupTable ) );
		s_skinDedupEpoch = 1;
	}
}

void idRenderBackend::SkinProfileRecordDepthMsaa( uint32 cpuMicroSec, uint32 draws )
{
	s_skinBeCurrent.depthSubCpuMicroSec[1] += cpuMicroSec;
	s_skinBeCurrent.depthSubTotalDraws[1] += draws;
}

void idRenderBackend::SkinProfileRecordBindSkinnedCreated()
{
	s_skinBeCurrent.bindSkinnedCreated++;
}

void idRenderBackend::SkinProfileRecordDraw( const drawSurf_t* surf, bool preSkinned )
{
	skinBackendSlot_t& slot = s_skinBeCurrent;
	const uint32 pass = ( ( uint32 )currentPass < ( uint32 )BP_COUNT ) ? ( uint32 )currentPass : ( uint32 )BP_COMMANDS;
	const uint64 numIndexes = ( surf->numIndexes > 0 ) ? ( uint64 )surf->numIndexes : 0ull;
	const uint64 numVerts = ( uint64 )( idVertexCache::CacheSizeBytes( surf->ambientCache ) / ( int )sizeof( idDrawVert ) );

	slot.skinnedDraws++;
	slot.skinnedIndexes += numIndexes;
	if( preSkinned )
	{
		slot.preSkinnedDraws++;
		slot.preSkinnedIndexes += numIndexes;
	}
	else
	{
		slot.vsSkinnedDraws++;
		slot.vsSkinnedIndexes += numIndexes;
	}
	slot.skinnedVerts += numVerts;

	slot.passSkinnedDraws[pass]++;
	slot.passSkinnedIndexes[pass] += numIndexes;
	slot.passSkinnedVerts[pass] += numVerts;

	const int depthIdx = msaaActive ? 1 : 0;
	if( pass == BP_DEPTH )
	{
		slot.depthSubSkinnedDraws[depthIdx]++;
		slot.depthSubSkinnedIndexes[depthIdx] += numIndexes;
		slot.depthSubSkinnedVerts[depthIdx] += numVerts;
	}

	// Deduplicate per-entity model surface within the frame by (jointCache, ambientCache, indexCache).
	const vertCacheHandle_t jh = surf->jointCache;
	const vertCacheHandle_t vh = surf->ambientCache;
	const vertCacheHandle_t ih = surf->indexCache;

	uint64 h = jh * 0x9E3779B97F4A7C15ull;
	h ^= vh * 0xBF58476D1CE4E5B9ull;
	h ^= ih * 0x94D049BB133111EBull;
	h ^= h >> 30;
	h *= 0xBF58476D1CE4E5B9ull;
	h ^= h >> 27;

	const uint32 mask = ( uint32 )( SKIN_DEDUP_TABLE_SIZE - 1 );
	const uint32 epoch = s_skinDedupEpoch;
	const uint64 passBit = 1ull << pass;
	const uint64 depthSubBit = 1ull << ( BP_COUNT + depthIdx );

	for( int step = 0; step < SKIN_DEDUP_MAX_PROBE; step++ )
	{
		skinSurfDedupEntry_t& entry = s_skinDedupTable[( ( uint32 )h + ( uint32 )step ) & mask];
		if( entry.epoch != epoch )
		{
			entry.jointCache = jh;
			entry.ambientCache = vh;
			entry.indexCache = ih;
			entry.passMask = passBit | ( ( pass == BP_DEPTH ) ? depthSubBit : 0ull );
			entry.epoch = epoch;

			slot.uniqueSkinnedSurfs++;
			slot.uniqueSkinnedIndexes += numIndexes;
			slot.uniqueSkinnedVerts += numVerts;
			slot.passUniqueSkinnedIndexes[pass] += numIndexes;
			if( pass == BP_DEPTH )
			{
				slot.depthSubUniqueSkinnedIndexes[depthIdx] += numIndexes;
			}
			return;
		}
		if( entry.jointCache == jh && entry.ambientCache == vh && entry.indexCache == ih )
		{
			if( ( entry.passMask & passBit ) == 0 )
			{
				entry.passMask |= passBit;
				slot.passUniqueSkinnedIndexes[pass] += numIndexes;
			}
			if( pass == BP_DEPTH && ( entry.passMask & depthSubBit ) == 0 )
			{
				entry.passMask |= depthSubBit;
				slot.depthSubUniqueSkinnedIndexes[depthIdx] += numIndexes;
			}
			return;
		}
	}

	slot.dedupOverflows++;
}

void idRenderBackend::SkinProfileEndBackendFrame()
{
	const int drawSlot = ( ( uint32 )vertexCache.drawListNum < NUM_FRAME_DATA ) ? vertexCache.drawListNum : 0;
	skinBackendSlot_t& slot = s_skinBeCurrent;
	skinFrontendSlot_t& fe = s_skinFeRing[drawSlot];

	slot.instMd5Calls = fe.instMd5Calls.exchange( 0, std::memory_order_relaxed );
	slot.instMd5Verts = fe.instMd5Verts.exchange( 0, std::memory_order_relaxed );
	slot.instMd5Ticks = fe.instMd5Ticks.exchange( 0, std::memory_order_relaxed );
	slot.instGltfCalls = fe.instGltfCalls.exchange( 0, std::memory_order_relaxed );
	slot.instGltfVerts = fe.instGltfVerts.exchange( 0, std::memory_order_relaxed );
	slot.instGltfTicks = fe.instGltfTicks.exchange( 0, std::memory_order_relaxed );
	slot.feCallbackCalls = fe.feCallbackCalls.exchange( 0, std::memory_order_relaxed );
	slot.feCallbackTicks = fe.feCallbackTicks.exchange( 0, std::memory_order_relaxed );
	slot.poseViewEntities = fe.poseViewEntities.exchange( 0, std::memory_order_relaxed );
	slot.poseAuditEntities = fe.poseAuditEntities.exchange( 0, std::memory_order_relaxed );
	slot.poseRepeatEntities = fe.poseRepeatEntities.exchange( 0, std::memory_order_relaxed );
	slot.poseAuditTicks = fe.poseAuditTicks.exchange( 0, std::memory_order_relaxed );

	const int jointMem = vertexCache.frameData[drawSlot].jointMemUsed.GetValue();
	slot.jointBufferBytes = ( jointMem > 0 ) ? ( uint64 )jointMem : 0ull;

	for( int p = 0; p < BP_COUNT; p++ )
	{
		slot.passCpuMicroSec[p] = pc.passMicroSec[p];
		slot.passTotalDraws[p] = pc.passDraws[p];
	}

	const uint64 totalDepthUs = slot.passCpuMicroSec[BP_DEPTH];
	const uint64 totalDepthDraws = slot.passTotalDraws[BP_DEPTH];
	if( slot.depthSubCpuMicroSec[1] > totalDepthUs )
	{
		slot.depthSubCpuMicroSec[1] = totalDepthUs;
	}
	if( slot.depthSubTotalDraws[1] > totalDepthDraws )
	{
		slot.depthSubTotalDraws[1] = totalDepthDraws;
	}
	slot.depthSubCpuMicroSec[0] = totalDepthUs - slot.depthSubCpuMicroSec[1];
	slot.depthSubTotalDraws[0] = totalDepthDraws - slot.depthSubTotalDraws[1];
	slot.depthSubGpuMicroSec[0] = pc.gpuDepthMicroSec;
	slot.depthSubGpuMicroSec[1] = pc.gpuMsaaDepthMicroSec;

	slot.rtGpuHiZTraceUs = pc.gpuSsrRtZoneMicroSec[0];
	slot.rtGpuBlasStaticUs = pc.gpuSsrRtBlasStaticMicroSec;
	slot.rtGpuBlasAnimUs = pc.gpuSsrRtBlasAnimMicroSec;
	slot.rtGpuTlasUs = pc.gpuSsrRtZoneMicroSec[2];
	slot.rtGpuClassifyUs = pc.gpuSsrRtZoneMicroSec[3];
	slot.rtGpuMissUs = pc.gpuSsrRtZoneMicroSec[4];
	slot.rtGpuSkinUs = pc.gpuSsrRtZoneMicroSec[5];
	slot.preSkinCpuMicroSec = pc.cpuPreSkinMicroSec;
	slot.preSkinGpuMicroSec = pc.gpuPreSkinMicroSec;

	s_skinBeCurrentReady = true;
}

void idRenderBackend::SkinProfilePublishCompletedFrame()
{
	if( s_skinBeCurrentReady )
	{
		s_skinBeCurrentReady = false;
		if( s_skinWarmupRemaining > 0 )
		{
			s_skinWarmupRemaining--;
			if( s_skinWarmupRemaining == 0 )
			{
				AnimCensus_Reset();
			}
		}
		else
		{
			s_skinBeLast = s_skinBeCurrent;
			s_skinHasLast = true;

			const skinBackendSlot_t& src = s_skinBeLast;
			skinBackendSlot_t& sum = s_skinRollingStats.sum;

			s_skinRollingStats.frames++;
			if( src.jointBufferBytes > s_skinRollingStats.peakJointBufferBytes )
			{
				s_skinRollingStats.peakJointBufferBytes = src.jointBufferBytes;
			}

			sum.instMd5Calls += src.instMd5Calls;
			sum.instMd5Verts += src.instMd5Verts;
			sum.instMd5Ticks += src.instMd5Ticks;
			sum.instGltfCalls += src.instGltfCalls;
			sum.instGltfVerts += src.instGltfVerts;
			sum.instGltfTicks += src.instGltfTicks;
			sum.feCallbackCalls += src.feCallbackCalls;
			sum.feCallbackTicks += src.feCallbackTicks;
			sum.poseViewEntities += src.poseViewEntities;
			sum.poseAuditEntities += src.poseAuditEntities;
			sum.poseRepeatEntities += src.poseRepeatEntities;
			sum.poseAuditTicks += src.poseAuditTicks;

			sum.skinnedDraws += src.skinnedDraws;
			sum.skinnedIndexes += src.skinnedIndexes;
			sum.vsSkinnedDraws += src.vsSkinnedDraws;
			sum.vsSkinnedIndexes += src.vsSkinnedIndexes;
			sum.preSkinnedDraws += src.preSkinnedDraws;
			sum.preSkinnedIndexes += src.preSkinnedIndexes;
			sum.uniqueSkinnedIndexes += src.uniqueSkinnedIndexes;
			sum.skinnedVerts += src.skinnedVerts;
			sum.uniqueSkinnedVerts += src.uniqueSkinnedVerts;
			sum.uniqueSkinnedSurfs += src.uniqueSkinnedSurfs;
			sum.dedupOverflows += src.dedupOverflows;
			sum.bindSkinnedCreated += src.bindSkinnedCreated;
			sum.jointBufferBytes += src.jointBufferBytes;
			sum.preSkinCpuMicroSec += src.preSkinCpuMicroSec;
			sum.preSkinGpuMicroSec += src.preSkinGpuMicroSec;

			for( int p = 0; p < BP_COUNT; p++ )
			{
				sum.passCpuMicroSec[p] += src.passCpuMicroSec[p];
				sum.passTotalDraws[p] += src.passTotalDraws[p];
				sum.passSkinnedDraws[p] += src.passSkinnedDraws[p];
				sum.passSkinnedIndexes[p] += src.passSkinnedIndexes[p];
				sum.passUniqueSkinnedIndexes[p] += src.passUniqueSkinnedIndexes[p];
				sum.passSkinnedVerts[p] += src.passSkinnedVerts[p];
			}

			for( int d = 0; d < 2; d++ )
			{
				sum.depthSubCpuMicroSec[d] += src.depthSubCpuMicroSec[d];
				sum.depthSubGpuMicroSec[d] += src.depthSubGpuMicroSec[d];
				sum.depthSubTotalDraws[d] += src.depthSubTotalDraws[d];
				sum.depthSubSkinnedDraws[d] += src.depthSubSkinnedDraws[d];
				sum.depthSubSkinnedIndexes[d] += src.depthSubSkinnedIndexes[d];
				sum.depthSubUniqueSkinnedIndexes[d] += src.depthSubUniqueSkinnedIndexes[d];
				sum.depthSubSkinnedVerts[d] += src.depthSubSkinnedVerts[d];
			}

			sum.rtGpuHiZTraceUs += src.rtGpuHiZTraceUs;
			sum.rtGpuBlasStaticUs += src.rtGpuBlasStaticUs;
			sum.rtGpuBlasAnimUs += src.rtGpuBlasAnimUs;
			sum.rtGpuTlasUs += src.rtGpuTlasUs;
			sum.rtGpuClassifyUs += src.rtGpuClassifyUs;
			sum.rtGpuMissUs += src.rtGpuMissUs;
			sum.rtGpuSkinUs += src.rtGpuSkinUs;

			if( s_skinAutoPrintRemaining > 0 )
			{
				s_skinAutoPrintRemaining--;
				if( s_skinAutoPrintRemaining == 0 )
				{
					R_SkinCensusPrint();
				}
			}
		}
	}

	// Latch r_skinProfile once per frame at the swap; avoid touching frontend ring atomics when off.
	const int prevMode = skinProfileMode;
	const int nextMode = r_skinProfile.GetInteger();
	if( unlikely( prevMode > 0 || nextMode > 0 ) )
	{
		// Empty the slot idVertexCache::BeginBackEnd will assign to listNum next so dropped frames never leak counts.
		const uint32 nextFeSlot = ( ( uint32 )vertexCache.currentFrame + 1u ) % NUM_FRAME_DATA;
		R_SkinZeroFeSlot( ( int )nextFeSlot );
	}
	if( unlikely( prevMode != nextMode ) )
	{
		skinProfileMode = nextMode;
		s_skinFrontendMode.store( nextMode, std::memory_order_relaxed );
	}
	if( prevMode <= 0 && nextMode > 0 )
	{
		memset( &s_skinBeLast, 0, sizeof( s_skinBeLast ) );
		memset( &s_skinRollingStats, 0, sizeof( s_skinRollingStats ) );
		s_skinHasLast = false;
		s_skinWarmupRemaining = ( int )NUM_FRAME_DATA;
	}
	else if( nextMode <= 0 )
	{
		s_skinWarmupRemaining = 0;
	}
}

static void R_SkinCensusReset()
{
	for( uint32 i = 0; i < NUM_FRAME_DATA; i++ )
	{
		R_SkinZeroFeSlot( ( int )i );
	}
	memset( s_skinPoseTable, 0, sizeof( s_skinPoseTable ) );
	memset( &s_skinBeCurrent, 0, sizeof( s_skinBeCurrent ) );
	memset( &s_skinBeLast, 0, sizeof( s_skinBeLast ) );
	memset( &s_skinRollingStats, 0, sizeof( s_skinRollingStats ) );
	s_skinBeCurrentReady = false;
	s_skinHasLast = false;
	s_skinWarmupRemaining = ( int )NUM_FRAME_DATA;
	s_skinAutoPrintRemaining = 0;
	preSkinManager.ResetCensusStats();
	AnimCensus_Reset();
}

static bool R_SkinPassAlwaysShown( int pass )
{
	switch( pass )
	{
		case BP_GBUFFER:
		case BP_SHADOW:
		case BP_AMBIENT:
		case BP_FORWARD:
		case BP_INTER_TEXTURE:
		case BP_INTER_EMITTER:
		case BP_STAGES:
		case BP_INTER_TRANSLUCENT:
		case BP_FORWARD_TRANSLUCENT:
		case BP_REFRACT:
		case BP_FOG:
		case BP_MOTION:
			return true;
		default:
			return false;
	}
}

static void R_SkinCensusPrint()
{
	const skinBackendSlot_t emptySlot = {};
	const skinBackendSlot_t& last = s_skinHasLast ? s_skinBeLast : emptySlot;
	const skinBackendSlot_t& sum = s_skinRollingStats.sum;
	const uint64 frames = s_skinRollingStats.frames;
	const double invFrames = ( frames > 0 ) ? ( 1.0 / ( double )frames ) : 0.0;
	const int latchedMode = s_skinFrontendMode.load( std::memory_order_relaxed );

	const double ticksPerSec = Sys_ClockTicksPerSecond();
	const double tickToMs = ( ticksPerSec > 0.0 ) ? ( 1000.0 / ticksPerSec ) : 0.0;

	common->Printf( "=== skinCensus (r_skinProfile=%d, latched=%d, lastFrame=%d, rollingFrames=%llu, clockHz=%.0f) ===\n",
					r_skinProfile.GetInteger(), latchedMode, last.frameCount, ( unsigned long long )frames, ticksPerSec );
	if( !s_skinHasLast )
	{
		if( s_skinWarmupRemaining > 0 && latchedMode > 0 )
		{
			common->Printf( "  note: warming up (%d/%d frames remaining before accumulation)\n", s_skinWarmupRemaining, ( int )NUM_FRAME_DATA );
		}
		else
		{
			common->Printf( "  note: no post-warmup r_skinProfile>0 frame published yet (set r_skinProfile 1 or 2 and advance %d+ frames)\n", ( int )NUM_FRAME_DATA + 1 );
		}
	}

	// Front-end instantiation & repeat-pose section
	common->Printf( "FrontEnd Instantiation (nested ticks subtracted):\n" );
	common->Printf( "  instMd5      : last %4llu calls %7llu verts %9llu ticks (%6.3f ms) | avg/f %6.2f calls %8.1f verts %6.3f ms | total %llu calls %llu verts\n",
					( unsigned long long )last.instMd5Calls, ( unsigned long long )last.instMd5Verts, ( unsigned long long )last.instMd5Ticks,
					( double )last.instMd5Ticks * tickToMs,
					( double )sum.instMd5Calls * invFrames, ( double )sum.instMd5Verts * invFrames, ( double )sum.instMd5Ticks * tickToMs * invFrames,
					( unsigned long long )sum.instMd5Calls, ( unsigned long long )sum.instMd5Verts );
	common->Printf( "  instGltf     : last %4llu calls %7llu verts %9llu ticks (%6.3f ms) | avg/f %6.2f calls %8.1f verts %6.3f ms | total %llu calls %llu verts\n",
					( unsigned long long )last.instGltfCalls, ( unsigned long long )last.instGltfVerts, ( unsigned long long )last.instGltfTicks,
					( double )last.instGltfTicks * tickToMs,
					( double )sum.instGltfCalls * invFrames, ( double )sum.instGltfVerts * invFrames, ( double )sum.instGltfTicks * tickToMs * invFrames,
					( unsigned long long )sum.instGltfCalls, ( unsigned long long )sum.instGltfVerts );
	common->Printf( "  feDynExcl    : last %4llu calls %9llu ticks (%6.3f ms) | avg/f %6.2f calls %6.3f ms (numJoints>0 callback/setup excl. instMd5/instGltf)\n",
					( unsigned long long )last.feCallbackCalls, ( unsigned long long )last.feCallbackTicks, ( double )last.feCallbackTicks * tickToMs,
					( double )sum.feCallbackCalls * invFrames, ( double )sum.feCallbackTicks * tickToMs * invFrames );

	if( latchedMode >= 2 || r_skinProfile.GetInteger() >= 2 || sum.poseAuditEntities > 0 || last.poseAuditEntities > 0 || sum.poseViewEntities > 0 || last.poseViewEntities > 0 )
	{
		const double lastRepPct = ( last.poseAuditEntities > 0 ) ? ( 100.0 * ( double )last.poseRepeatEntities / ( double )last.poseAuditEntities ) : 0.0;
		const double rollRepPct = ( sum.poseAuditEntities > 0 ) ? ( 100.0 * ( double )sum.poseRepeatEntities / ( double )sum.poseAuditEntities ) : 0.0;
		common->Printf( "  repeatPose   : last %llu repeated / %llu instantiated (%6.2f%%, %llu lookedAt) %6.3f ms | rolling %llu repeated / %llu instantiated (%6.2f%%, %llu lookedAt) avg %6.3f ms/f (64-bit FNV-1a)\n",
						( unsigned long long )last.poseRepeatEntities, ( unsigned long long )last.poseAuditEntities, lastRepPct,
						( unsigned long long )last.poseViewEntities, ( double )last.poseAuditTicks * tickToMs,
						( unsigned long long )sum.poseRepeatEntities, ( unsigned long long )sum.poseAuditEntities, rollRepPct,
						( unsigned long long )sum.poseViewEntities, ( double )sum.poseAuditTicks * tickToMs * invFrames );
	}
	else
	{
		common->Printf( "  repeatPose   : disabled (set r_skinProfile 2 to enable per-entity 64-bit FNV-1a repeat-pose audit)\n" );
	}

	// Back-end frame totals
	const double lastMultipass = ( last.uniqueSkinnedIndexes > 0 ) ? ( ( double )last.skinnedIndexes / ( double )last.uniqueSkinnedIndexes ) : 0.0;
	const double rollMultipass = ( sum.uniqueSkinnedIndexes > 0 ) ? ( ( double )sum.skinnedIndexes / ( double )sum.uniqueSkinnedIndexes ) : 0.0;
	common->Printf( "BackEnd Skinning Summary:\n" );
	common->Printf( "  skinnedDraws : last %5llu | avg/f %7.2f | total %llu (uniqueSurfs: last %llu, avg/f %.2f)\n",
					( unsigned long long )last.skinnedDraws, ( double )sum.skinnedDraws * invFrames,
					( unsigned long long )sum.skinnedDraws, ( unsigned long long )last.uniqueSkinnedSurfs, ( double )sum.uniqueSkinnedSurfs * invFrames );
	common->Printf( "  drawSplit    : vsSkinned last %5llu drw %8llu idx (avg/f %7.2f drw %9.1f idx) | preSkinned last %5llu drw %8llu idx (avg/f %7.2f drw %9.1f idx)\n",
					( unsigned long long )last.vsSkinnedDraws, ( unsigned long long )last.vsSkinnedIndexes,
					( double )sum.vsSkinnedDraws * invFrames, ( double )sum.vsSkinnedIndexes * invFrames,
					( unsigned long long )last.preSkinnedDraws, ( unsigned long long )last.preSkinnedIndexes,
					( double )sum.preSkinnedDraws * invFrames, ( double )sum.preSkinnedIndexes * invFrames );
	common->Printf( "  skinIndexes  : last %8llu / unique %8llu (multipassFactor %5.2fx) | avg/f %9.1f / unique %9.1f (rolling multipassFactor %5.2fx)\n",
					( unsigned long long )last.skinnedIndexes, ( unsigned long long )last.uniqueSkinnedIndexes, lastMultipass,
					( double )sum.skinnedIndexes * invFrames, ( double )sum.uniqueSkinnedIndexes * invFrames, rollMultipass );
	common->Printf( "  skinVerts    : last %8llu / unique %8llu | avg/f %9.1f / unique %9.1f\n",
					( unsigned long long )last.skinnedVerts, ( unsigned long long )last.uniqueSkinnedVerts,
					( double )sum.skinnedVerts * invFrames, ( double )sum.uniqueSkinnedVerts * invFrames );
	common->Printf( "  bindSet0New  : last %5llu | avg/f %7.2f | total %llu (skinned layouts, set index 0 only)\n",
					( unsigned long long )last.bindSkinnedCreated, ( double )sum.bindSkinnedCreated * invFrames,
					( unsigned long long )sum.bindSkinnedCreated );
	common->Printf( "  jointBufBytes: last %7llu B (%6.2f KiB) | avg/f %8.1f B (%6.2f KiB, %.3f MiB) | peak %llu B (%.2f KiB)\n",
					( unsigned long long )last.jointBufferBytes, ( double )last.jointBufferBytes / 1024.0,
					( double )sum.jointBufferBytes * invFrames, ( double )sum.jointBufferBytes * invFrames / 1024.0,
					( double )sum.jointBufferBytes * invFrames / ( 1024.0 * 1024.0 ),
					( unsigned long long )s_skinRollingStats.peakJointBufferBytes, ( double )s_skinRollingStats.peakJointBufferBytes / 1024.0 );
	if( sum.dedupOverflows > 0 )
	{
		common->Printf( "  dedupOverflow: %llu (probe cap %d)\n", ( unsigned long long )sum.dedupOverflows, SKIN_DEDUP_MAX_PROBE );
	}

	// Per-pass breakdown (BP_DEPTH partitioned into depth_msaa and depth_1x)
	common->Printf( "BackEnd Passes (CPU/draws: all views; depth GPU: main view only, %d frames older):\n", ( int )NUM_FRAME_DATA );
	uint64 sumLastPassSkinDraws = 0;
	uint64 sumRollPassSkinDraws = 0;

	for( int p = 0; p < BP_COUNT; p++ )
	{
		if( p == BP_DEPTH )
		{
			static const char* const depthNames[2] = { "depth_1x", "depth_msaa" };
			for( int d = 1; d >= 0; d-- )
			{
				sumLastPassSkinDraws += last.depthSubSkinnedDraws[d];
				sumRollPassSkinDraws += sum.depthSubSkinnedDraws[d];
				const double lastMp = ( last.depthSubUniqueSkinnedIndexes[d] > 0 ) ? ( ( double )last.depthSubSkinnedIndexes[d] / ( double )last.depthSubUniqueSkinnedIndexes[d] ) : 0.0;
				common->Printf( "  %-18s : %6llu us %5llu drw %4llu skDrw %7llu skIdx %7llu uIdx %4.2fx (mainGpu[-%df] %5llu us) | avg %6.1f us %6.2f skDrw %8.1f skIdx %8.1f uIdx (mainGpu %5.1f us)\n",
								depthNames[d],
								( unsigned long long )last.depthSubCpuMicroSec[d],
								( unsigned long long )last.depthSubTotalDraws[d],
								( unsigned long long )last.depthSubSkinnedDraws[d],
								( unsigned long long )last.depthSubSkinnedIndexes[d],
								( unsigned long long )last.depthSubUniqueSkinnedIndexes[d],
								lastMp,
								( int )NUM_FRAME_DATA,
								( unsigned long long )last.depthSubGpuMicroSec[d],
								( double )sum.depthSubCpuMicroSec[d] * invFrames,
								( double )sum.depthSubSkinnedDraws[d] * invFrames,
								( double )sum.depthSubSkinnedIndexes[d] * invFrames,
								( double )sum.depthSubUniqueSkinnedIndexes[d] * invFrames,
								( double )sum.depthSubGpuMicroSec[d] * invFrames );
			}
			continue;
		}

		sumLastPassSkinDraws += last.passSkinnedDraws[p];
		sumRollPassSkinDraws += sum.passSkinnedDraws[p];

		const bool activePass = R_SkinPassAlwaysShown( p ) ||
								last.passSkinnedDraws[p] > 0 || sum.passSkinnedDraws[p] > 0 ||
								last.passTotalDraws[p] > 0 || sum.passTotalDraws[p] > 0;
		if( !activePass )
		{
			continue;
		}

		const double lastMp = ( last.passUniqueSkinnedIndexes[p] > 0 ) ? ( ( double )last.passSkinnedIndexes[p] / ( double )last.passUniqueSkinnedIndexes[p] ) : 0.0;
		common->Printf( "  %-18s : %6llu us %5llu drw %4llu skDrw %7llu skIdx %7llu uIdx %4.2fx | avg %6.1f us %6.2f skDrw %8.1f skIdx %8.1f uIdx\n",
						backendPassNames[p],
						( unsigned long long )last.passCpuMicroSec[p],
						( unsigned long long )last.passTotalDraws[p],
						( unsigned long long )last.passSkinnedDraws[p],
						( unsigned long long )last.passSkinnedIndexes[p],
						( unsigned long long )last.passUniqueSkinnedIndexes[p],
						lastMp,
						( double )sum.passCpuMicroSec[p] * invFrames,
						( double )sum.passSkinnedDraws[p] * invFrames,
						( double )sum.passSkinnedIndexes[p] * invFrames,
						( double )sum.passUniqueSkinnedIndexes[p] * invFrames );
	}
	common->Printf( "  passSkinDrawsSum   : last %llu (total %llu) | rolling %llu (total %llu)\n",
					( unsigned long long )sumLastPassSkinDraws, ( unsigned long long )last.skinnedDraws,
					( unsigned long long )sumRollPassSkinDraws, ( unsigned long long )sum.skinnedDraws );

	// SsrRtPass GPU zones (static vs animated BLAS split)
	common->Printf( "SsrRtPass GPU Timers (ms):\n" );
	common->Printf( "  last (-%df): hiZTrace %.3f | blasStatic %.3f | blasAnim %.3f (blasTotal %.3f) | tlas %.3f | classify %.3f | miss %.3f | skin %.3f\n",
					( int )NUM_FRAME_DATA,
					( double )last.rtGpuHiZTraceUs * 0.001,
					( double )last.rtGpuBlasStaticUs * 0.001,
					( double )last.rtGpuBlasAnimUs * 0.001,
					( double )( last.rtGpuBlasStaticUs + last.rtGpuBlasAnimUs ) * 0.001,
					( double )last.rtGpuTlasUs * 0.001,
					( double )last.rtGpuClassifyUs * 0.001,
					( double )last.rtGpuMissUs * 0.001,
					( double )last.rtGpuSkinUs * 0.001 );
	common->Printf( "  avg/f     : hiZTrace %.3f | blasStatic %.3f | blasAnim %.3f (blasTotal %.3f) | tlas %.3f | classify %.3f | miss %.3f | skin %.3f\n",
					( double )sum.rtGpuHiZTraceUs * 0.001 * invFrames,
					( double )sum.rtGpuBlasStaticUs * 0.001 * invFrames,
					( double )sum.rtGpuBlasAnimUs * 0.001 * invFrames,
					( double )( sum.rtGpuBlasStaticUs + sum.rtGpuBlasAnimUs ) * 0.001 * invFrames,
					( double )sum.rtGpuTlasUs * 0.001 * invFrames,
					( double )sum.rtGpuClassifyUs * 0.001 * invFrames,
					( double )sum.rtGpuMissUs * 0.001 * invFrames,
					( double )sum.rtGpuSkinUs * 0.001 * invFrames );

	// WP-SK2: unified GPU compute pre-skinning telemetry
	{
		preSkinCensusStats_t ps;
		preSkinManager.GetCensusStats( ps );
		const double psInvFrames = ( ps.totalFramesActive > 0 ) ? ( 1.0 / ( double )ps.totalFramesActive ) : 0.0;
		const double usedMB = ( double )ps.poolUsedBytes / ( 1024.0 * 1024.0 );
		const double peakMB = ( double )ps.poolPeakBytes / ( 1024.0 * 1024.0 );
		const double capMB = ( double )ps.poolCapBytes / ( 1024.0 * 1024.0 );
		common->Printf( "PreSkin (WP-SK2):\n" );
		common->Printf( "  state        : %s (r_skinCompute=%d, r_skinComputePoolMB=%d) | pool %.2f / %.2f MiB (peak %.2f MiB, %u active entities)\n",
						ps.active ? "ACTIVE" : "OFF",
						r_skinCompute.GetInteger(), r_skinComputePoolMB.GetInteger(),
						usedMB, capMB, peakMB, ps.activeEntities );
		common->Printf( "  timers       : cpuPreSkin last %5llu us (avg/f %6.1f us) | gpuPreSkin[-%df] last %5llu us (avg/f %6.1f us)\n",
						( unsigned long long )last.preSkinCpuMicroSec, ( double )sum.preSkinCpuMicroSec * invFrames,
						( int )NUM_FRAME_DATA,
						( unsigned long long )last.preSkinGpuMicroSec, ( double )sum.preSkinGpuMicroSec * invFrames );
		if( ps.active || ps.totalFramesActive > 0 || ps.totalJobs > 0 || ps.totalOverflowFallbacks > 0 )
		{
			common->Printf( "  dispatch     : last %u skinned / %u reused, %u jobs, %u verts, %u overflow | avg/f %.2f skinned / %.2f reused, %.2f jobs, %.1f verts | total %llu jobs, %llu verts, %llu overflow\n",
							ps.lastFrameEntitiesSkinned, ps.lastFrameEntitiesReused,
							ps.lastFrameJobs, ps.lastFrameVerts, ps.lastFrameOverflowFallbacks,
							( double )ps.totalEntitiesSkinned * psInvFrames, ( double )ps.totalEntitiesReused * psInvFrames,
							( double )ps.totalJobs * psInvFrames, ( double )ps.totalVerts * psInvFrames,
							( unsigned long long )ps.totalJobs, ( unsigned long long )ps.totalVerts,
							( unsigned long long )ps.totalOverflowFallbacks );
		}
	}

	AnimCensus_Print();
}

void R_SkinCensus_f( const idCmdArgs& args )
{
	if( args.Argc() > 2 )
	{
		common->Printf( "Usage: skinCensus [reset|N]\n" );
		return;
	}
	if( args.Argc() == 2 )
	{
		const char* arg = args.Argv( 1 );
		if( idStr::Icmp( arg, "reset" ) == 0 )
		{
			R_SkinCensusReset();
			common->Printf( "skinCensus: counters reset\n" );
			return;
		}
		char* end = NULL;
		const long n = strtol( arg, &end, 10 );
		if( end == arg || *end != '\0' || n < 0 )
		{
			common->Printf( "Usage: skinCensus [reset|N]\n" );
			return;
		}
		if( n == 0 )
		{
			s_skinAutoPrintRemaining = 0;
			common->Printf( "skinCensus: auto-print disarmed\n" );
			return;
		}
		R_SkinCensusReset();
		s_skinAutoPrintRemaining = ( int )n;
		common->Printf( "skinCensus: reset and armed for %ld frames after %d-frame warm-up%s\n", n, ( int )NUM_FRAME_DATA,
						( r_skinProfile.GetInteger() <= 0 ) ? " (note: r_skinProfile is 0; set r_skinProfile 1 or 2)" : "" );
		return;
	}

	R_SkinCensusPrint();
}

// ============================================================================
// WP-AD0: Zero-allocation thread-safe frontend cull / light / model-job census
// ============================================================================

// Padded per-worker shards eliminate cross-core cache-line contention in parallel R_AddSingleLight / R_AddSingleModel jobs.
static const uint32 FE_CENSUS_SHARDS = 64u;

struct alignas( 64 ) feLightShard_t
{
	std::atomic<uint64>	lightAreaEntityProbes;
	std::atomic<uint64>	lightTableHits;
	std::atomic<uint64>	lightDynamicChecks;
	std::atomic<uint64>	lightBoundsHits;
};

struct alignas( 64 ) feModelShard_t
{
	std::atomic<uint64>	vEntityViewLightScans;
	std::atomic<uint64>	vEntityViewLightHits;
	std::atomic<uint64>	vEntityViewLightScanTicks;
	std::atomic<uint64>	addSingleModelJobs;
	std::atomic<uint64>	addSingleModelSub1usCount;
	std::atomic<uint64>	addSingleModelSumJobTicks;
	std::atomic<uint64>	addSingleModelMaxJobTicks;
};

struct feSerialCensusAtomic_t
{
	std::atomic<uint64>	areaEntityRefsVisited;
	std::atomic<uint64>	areaEntitiesCulledPortal;
	std::atomic<uint64>	areaEntitiesCulledDist;
	std::atomic<uint64>	areaEntitiesPassed;
	std::atomic<uint64>	addAreaViewTicks;
	std::atomic<uint64>	addLightsTicks;
	std::atomic<uint64>	addModelsTicks;
};

static feSerialCensusAtomic_t	s_feSerial;
static feLightShard_t			s_feLightShards[FE_CENSUS_SHARDS];
static feModelShard_t			s_feModelShards[FE_CENSUS_SHARDS];
static std::atomic<uint32>		s_feNextShard{ 0u };
static thread_local uint32		t_feShardIdx = 0xFFFFFFFFu;
static std::atomic<uint64>		s_feTicksPerSec{ 0 };
static uint64					s_feFramesInWindow = 0;
static uint64					s_feLastPrintUs = 0;
static bool						s_feWasEnabled = false;
static frontendCensus_t			s_feLastWindow = {};
static uint64					s_feLastFrames = 0;

static ID_INLINE uint32 R_FrontendCensusShard()
{
	uint32 idx = t_feShardIdx;
	if( unlikely( idx == 0xFFFFFFFFu ) )
	{
		idx = s_feNextShard.fetch_add( 1u, std::memory_order_relaxed ) & ( FE_CENSUS_SHARDS - 1u );
		t_feShardIdx = idx;
	}
	return idx;
}

static void R_FrontendCensusZeroAtomics()
{
	s_feSerial.areaEntityRefsVisited.store( 0, std::memory_order_relaxed );
	s_feSerial.areaEntitiesCulledPortal.store( 0, std::memory_order_relaxed );
	s_feSerial.areaEntitiesCulledDist.store( 0, std::memory_order_relaxed );
	s_feSerial.areaEntitiesPassed.store( 0, std::memory_order_relaxed );
	s_feSerial.addAreaViewTicks.store( 0, std::memory_order_relaxed );
	s_feSerial.addLightsTicks.store( 0, std::memory_order_relaxed );
	s_feSerial.addModelsTicks.store( 0, std::memory_order_relaxed );
	for( uint32 i = 0; i < FE_CENSUS_SHARDS; i++ )
	{
		s_feLightShards[i].lightAreaEntityProbes.store( 0, std::memory_order_relaxed );
		s_feLightShards[i].lightTableHits.store( 0, std::memory_order_relaxed );
		s_feLightShards[i].lightDynamicChecks.store( 0, std::memory_order_relaxed );
		s_feLightShards[i].lightBoundsHits.store( 0, std::memory_order_relaxed );
		s_feModelShards[i].vEntityViewLightScans.store( 0, std::memory_order_relaxed );
		s_feModelShards[i].vEntityViewLightHits.store( 0, std::memory_order_relaxed );
		s_feModelShards[i].vEntityViewLightScanTicks.store( 0, std::memory_order_relaxed );
		s_feModelShards[i].addSingleModelJobs.store( 0, std::memory_order_relaxed );
		s_feModelShards[i].addSingleModelSub1usCount.store( 0, std::memory_order_relaxed );
		s_feModelShards[i].addSingleModelSumJobTicks.store( 0, std::memory_order_relaxed );
		s_feModelShards[i].addSingleModelMaxJobTicks.store( 0, std::memory_order_relaxed );
	}
}

static void R_FrontendCensusExchangeSnap( frontendCensus_t& out )
{
	memset( &out, 0, sizeof( out ) );
	out.areaEntityRefsVisited = s_feSerial.areaEntityRefsVisited.exchange( 0, std::memory_order_relaxed );
	out.areaEntitiesCulledPortal = s_feSerial.areaEntitiesCulledPortal.exchange( 0, std::memory_order_relaxed );
	out.areaEntitiesCulledDist = s_feSerial.areaEntitiesCulledDist.exchange( 0, std::memory_order_relaxed );
	out.areaEntitiesPassed = s_feSerial.areaEntitiesPassed.exchange( 0, std::memory_order_relaxed );
	out.addAreaViewTicks = s_feSerial.addAreaViewTicks.exchange( 0, std::memory_order_relaxed );
	out.addLightsTicks = s_feSerial.addLightsTicks.exchange( 0, std::memory_order_relaxed );
	out.addModelsTicks = s_feSerial.addModelsTicks.exchange( 0, std::memory_order_relaxed );
	for( uint32 i = 0; i < FE_CENSUS_SHARDS; i++ )
	{
		out.lightAreaEntityProbes += s_feLightShards[i].lightAreaEntityProbes.exchange( 0, std::memory_order_relaxed );
		out.lightTableHits += s_feLightShards[i].lightTableHits.exchange( 0, std::memory_order_relaxed );
		out.lightDynamicChecks += s_feLightShards[i].lightDynamicChecks.exchange( 0, std::memory_order_relaxed );
		out.lightBoundsHits += s_feLightShards[i].lightBoundsHits.exchange( 0, std::memory_order_relaxed );
		out.vEntityViewLightScans += s_feModelShards[i].vEntityViewLightScans.exchange( 0, std::memory_order_relaxed );
		out.vEntityViewLightHits += s_feModelShards[i].vEntityViewLightHits.exchange( 0, std::memory_order_relaxed );
		out.vEntityViewLightScanTicks += s_feModelShards[i].vEntityViewLightScanTicks.exchange( 0, std::memory_order_relaxed );
		out.addSingleModelJobs += s_feModelShards[i].addSingleModelJobs.exchange( 0, std::memory_order_relaxed );
		out.addSingleModelSub1usCount += s_feModelShards[i].addSingleModelSub1usCount.exchange( 0, std::memory_order_relaxed );
		out.addSingleModelSumJobTicks += s_feModelShards[i].addSingleModelSumJobTicks.exchange( 0, std::memory_order_relaxed );
		const uint64 shardMax = s_feModelShards[i].addSingleModelMaxJobTicks.exchange( 0, std::memory_order_relaxed );
		if( shardMax > out.addSingleModelMaxJobTicks )
		{
			out.addSingleModelMaxJobTicks = shardMax;
		}
	}
}

static void R_FrontendCensusLoadSnap( frontendCensus_t& out )
{
	memset( &out, 0, sizeof( out ) );
	out.areaEntityRefsVisited = s_feSerial.areaEntityRefsVisited.load( std::memory_order_relaxed );
	out.areaEntitiesCulledPortal = s_feSerial.areaEntitiesCulledPortal.load( std::memory_order_relaxed );
	out.areaEntitiesCulledDist = s_feSerial.areaEntitiesCulledDist.load( std::memory_order_relaxed );
	out.areaEntitiesPassed = s_feSerial.areaEntitiesPassed.load( std::memory_order_relaxed );
	out.addAreaViewTicks = s_feSerial.addAreaViewTicks.load( std::memory_order_relaxed );
	out.addLightsTicks = s_feSerial.addLightsTicks.load( std::memory_order_relaxed );
	out.addModelsTicks = s_feSerial.addModelsTicks.load( std::memory_order_relaxed );
	for( uint32 i = 0; i < FE_CENSUS_SHARDS; i++ )
	{
		out.lightAreaEntityProbes += s_feLightShards[i].lightAreaEntityProbes.load( std::memory_order_relaxed );
		out.lightTableHits += s_feLightShards[i].lightTableHits.load( std::memory_order_relaxed );
		out.lightDynamicChecks += s_feLightShards[i].lightDynamicChecks.load( std::memory_order_relaxed );
		out.lightBoundsHits += s_feLightShards[i].lightBoundsHits.load( std::memory_order_relaxed );
		out.vEntityViewLightScans += s_feModelShards[i].vEntityViewLightScans.load( std::memory_order_relaxed );
		out.vEntityViewLightHits += s_feModelShards[i].vEntityViewLightHits.load( std::memory_order_relaxed );
		out.vEntityViewLightScanTicks += s_feModelShards[i].vEntityViewLightScanTicks.load( std::memory_order_relaxed );
		out.addSingleModelJobs += s_feModelShards[i].addSingleModelJobs.load( std::memory_order_relaxed );
		out.addSingleModelSub1usCount += s_feModelShards[i].addSingleModelSub1usCount.load( std::memory_order_relaxed );
		out.addSingleModelSumJobTicks += s_feModelShards[i].addSingleModelSumJobTicks.load( std::memory_order_relaxed );
		const uint64 shardMax = s_feModelShards[i].addSingleModelMaxJobTicks.load( std::memory_order_relaxed );
		if( shardMax > out.addSingleModelMaxJobTicks )
		{
			out.addSingleModelMaxJobTicks = shardMax;
		}
	}
}

static void R_FrontendCensusPrintSnap( const char* tag, const frontendCensus_t& snap, uint64 frames, double ticksPerSec )
{
	const double invFrames = ( frames > 0 ) ? ( 1.0 / ( double )frames ) : 0.0;
	const double tickToMs = ( ticksPerSec > 0.0 ) ? ( 1000.0 / ticksPerSec ) : 0.0;
	const double tickToUs = ( ticksPerSec > 0.0 ) ? ( 1000000.0 / ticksPerSec ) : 0.0;

	const double areaMsPerFrame = ( double )snap.addAreaViewTicks * tickToMs * invFrames;
	const double lightsMsPerFrame = ( double )snap.addLightsTicks * tickToMs * invFrames;
	const double modelsMsPerFrame = ( double )snap.addModelsTicks * tickToMs * invFrames;
	const double sumJobMsPerFrame = ( double )snap.addSingleModelSumJobTicks * tickToMs * invFrames;
	const double vlScanMsPerFrame = ( double )snap.vEntityViewLightScanTicks * tickToMs * invFrames;
	const double maxJobUs = ( double )snap.addSingleModelMaxJobTicks * tickToUs;

	common->Printf( "frontendCensus (%s, frames=%llu, clockHz=%.0f):\n",
					tag, ( unsigned long long )frames, ticksPerSec );
	common->Printf( "  areaView : %6.3f ms/f | refs=%llu (%.1f/f) cullPortal=%llu cullDist=%llu passed=%llu\n",
					areaMsPerFrame,
					( unsigned long long )snap.areaEntityRefsVisited,
					( double )snap.areaEntityRefsVisited * invFrames,
					( unsigned long long )snap.areaEntitiesCulledPortal,
					( unsigned long long )snap.areaEntitiesCulledDist,
					( unsigned long long )snap.areaEntitiesPassed );
	common->Printf( "  lights   : %6.3f ms/f | probes=%llu (%.1f/f) tblHits=%llu dynChecks=%llu boundsHits=%llu\n",
					lightsMsPerFrame,
					( unsigned long long )snap.lightAreaEntityProbes,
					( double )snap.lightAreaEntityProbes * invFrames,
					( unsigned long long )snap.lightTableHits,
					( unsigned long long )snap.lightDynamicChecks,
					( unsigned long long )snap.lightBoundsHits );
	common->Printf( "  models   : %6.3f ms/f | jobs=%llu (%.1f/f) sub1us=%llu sumJobMs=%.3f/f maxJobUs=%.2f vlScans=%llu (%.1f/f) vlHits=%llu vlScanMs=%.3f/f\n",
					modelsMsPerFrame,
					( unsigned long long )snap.addSingleModelJobs,
					( double )snap.addSingleModelJobs * invFrames,
					( unsigned long long )snap.addSingleModelSub1usCount,
					sumJobMsPerFrame,
					maxJobUs,
					( unsigned long long )snap.vEntityViewLightScans,
					( double )snap.vEntityViewLightScans * invFrames,
					( unsigned long long )snap.vEntityViewLightHits,
					vlScanMsPerFrame );
}

void R_FrontendCensusCacheClockHz()
{
	if( s_feTicksPerSec.load( std::memory_order_relaxed ) == 0 )
	{
		const double hz = Sys_ClockTicksPerSecond();
		if( hz > 0.0 )
		{
			s_feTicksPerSec.store( ( uint64 )hz, std::memory_order_relaxed );
		}
	}
}

void R_FrontendCensusAddAreaView( uint64 visited, uint64 culledPortal, uint64 culledDist, uint64 passed, uint64 ticks )
{
	if( visited > 0 )
	{
		s_feSerial.areaEntityRefsVisited.fetch_add( visited, std::memory_order_relaxed );
	}
	if( culledPortal > 0 )
	{
		s_feSerial.areaEntitiesCulledPortal.fetch_add( culledPortal, std::memory_order_relaxed );
	}
	if( culledDist > 0 )
	{
		s_feSerial.areaEntitiesCulledDist.fetch_add( culledDist, std::memory_order_relaxed );
	}
	if( passed > 0 )
	{
		s_feSerial.areaEntitiesPassed.fetch_add( passed, std::memory_order_relaxed );
	}
	if( ticks > 0 )
	{
		s_feSerial.addAreaViewTicks.fetch_add( ticks, std::memory_order_relaxed );
	}
}

void R_FrontendCensusAddLightJob( uint64 probes, uint64 tableHits, uint64 dynamicChecks, uint64 boundsHits )
{
	feLightShard_t& shard = s_feLightShards[R_FrontendCensusShard()];
	if( probes > 0 )
	{
		shard.lightAreaEntityProbes.fetch_add( probes, std::memory_order_relaxed );
	}
	if( tableHits > 0 )
	{
		shard.lightTableHits.fetch_add( tableHits, std::memory_order_relaxed );
	}
	if( dynamicChecks > 0 )
	{
		shard.lightDynamicChecks.fetch_add( dynamicChecks, std::memory_order_relaxed );
	}
	if( boundsHits > 0 )
	{
		shard.lightBoundsHits.fetch_add( boundsHits, std::memory_order_relaxed );
	}
}

void R_FrontendCensusAddLightsTotal( uint64 ticks )
{
	if( ticks > 0 )
	{
		s_feSerial.addLightsTicks.fetch_add( ticks, std::memory_order_relaxed );
	}
}

void R_FrontendCensusAddModelJob( uint64 scans, uint64 hits, uint64 scanTicks, uint64 jobTicks )
{
	feModelShard_t& shard = s_feModelShards[R_FrontendCensusShard()];
	shard.addSingleModelJobs.fetch_add( 1, std::memory_order_relaxed );
	if( scans > 0 )
	{
		shard.vEntityViewLightScans.fetch_add( scans, std::memory_order_relaxed );
	}
	if( hits > 0 )
	{
		shard.vEntityViewLightHits.fetch_add( hits, std::memory_order_relaxed );
	}
	if( scanTicks > 0 )
	{
		shard.vEntityViewLightScanTicks.fetch_add( scanTicks, std::memory_order_relaxed );
	}
	if( jobTicks > 0 )
	{
		shard.addSingleModelSumJobTicks.fetch_add( jobTicks, std::memory_order_relaxed );
	}
	const uint64 ticksPerSec = s_feTicksPerSec.load( std::memory_order_relaxed );
	if( ticksPerSec > 0 && jobTicks < ticksPerSec && ( jobTicks * 1000000ull ) < ticksPerSec )
	{
		shard.addSingleModelSub1usCount.fetch_add( 1, std::memory_order_relaxed );
	}
	uint64 curMax = shard.addSingleModelMaxJobTicks.load( std::memory_order_relaxed );
	while( jobTicks > curMax && !shard.addSingleModelMaxJobTicks.compare_exchange_weak( curMax, jobTicks, std::memory_order_relaxed, std::memory_order_relaxed ) )
	{
	}
}

void R_FrontendCensusAddModelsTotal( uint64 ticks )
{
	if( ticks > 0 )
	{
		s_feSerial.addModelsTicks.fetch_add( ticks, std::memory_order_relaxed );
	}
}

void R_FrontendCensusMaybePrint()
{
	if( !r_frontendCensus.GetBool() )
	{
		if( unlikely( s_feWasEnabled ) )
		{
			frontendCensus_t partial;
			R_FrontendCensusExchangeSnap( partial );
			if( s_feFramesInWindow > 0 )
			{
				s_feLastWindow = partial;
				s_feLastFrames = s_feFramesInWindow;
			}
			s_feFramesInWindow = 0;
			s_feWasEnabled = false;
		}
		return;
	}

	if( unlikely( !s_feWasEnabled ) )
	{
		R_FrontendCensusZeroAtomics();
		R_FrontendCensusCacheClockHz();
		s_feWasEnabled = true;
		s_feFramesInWindow = 0;
		s_feLastPrintUs = Sys_Microseconds();
		return;
	}

	s_feFramesInWindow++;
	const uint64 nowUs = Sys_Microseconds();
	if( nowUs >= s_feLastPrintUs && ( nowUs - s_feLastPrintUs ) >= 1000000ull )
	{
		frontendCensus_t snap;
		R_FrontendCensusExchangeSnap( snap );
		const uint64 frames = s_feFramesInWindow;
		s_feLastWindow = snap;
		s_feLastFrames = frames;

		R_FrontendCensusCacheClockHz();
		const double ticksPerSec = ( double )s_feTicksPerSec.load( std::memory_order_relaxed );
		R_FrontendCensusPrintSnap( "1s", snap, frames, ticksPerSec );

		s_feFramesInWindow = 0;
		s_feLastPrintUs = nowUs;
	}
}

void R_FrontendCensus_f( const idCmdArgs& args )
{
	if( args.Argc() > 2 )
	{
		common->Printf( "Usage: frontendCensus [reset]\n" );
		return;
	}
	if( args.Argc() == 2 )
	{
		if( idStr::Icmp( args.Argv( 1 ), "reset" ) == 0 )
		{
			R_FrontendCensusZeroAtomics();
			memset( &s_feLastWindow, 0, sizeof( s_feLastWindow ) );
			s_feLastFrames = 0;
			s_feFramesInWindow = 0;
			s_feWasEnabled = false;
			s_feLastPrintUs = Sys_Microseconds();
			common->Printf( "frontendCensus: counters reset\n" );
			return;
		}
		common->Printf( "Usage: frontendCensus [reset]\n" );
		return;
	}

	R_FrontendCensusCacheClockHz();
	const double ticksPerSec = ( double )s_feTicksPerSec.load( std::memory_order_relaxed );

	frontendCensus_t live;
	R_FrontendCensusLoadSnap( live );
	const bool hasLive = ( s_feFramesInWindow > 0 ) ||
						 ( live.areaEntityRefsVisited > 0 ) ||
						 ( live.lightAreaEntityProbes > 0 ) ||
						 ( live.addSingleModelJobs > 0 ) ||
						 ( live.addAreaViewTicks > 0 ) ||
						 ( live.addLightsTicks > 0 ) ||
						 ( live.addModelsTicks > 0 );
	if( hasLive && r_frontendCensus.GetBool() )
	{
		R_FrontendCensusPrintSnap( "live", live, ( s_feFramesInWindow > 0 ) ? s_feFramesInWindow : 1ull, ticksPerSec );
	}
	else if( s_feLastFrames > 0 )
	{
		R_FrontendCensusPrintSnap( "last 1s", s_feLastWindow, s_feLastFrames, ticksPerSec );
	}
	else
	{
		common->Printf( "frontendCensus: no samples collected yet (set r_frontendCensus 1)\n" );
	}
}
