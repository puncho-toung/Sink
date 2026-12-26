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
#ifndef __PRESKINMANAGER_H__
#define __PRESKINMANAGER_H__

#include <nvrhi/nvrhi.h>

struct viewDef_t;

extern idCVar r_skinCompute;
extern idCVar r_skinComputePoolMB;
extern idCVar r_skinComputeWoundMax;

// Matches builtin/skin_preskin.cs.hlsl preSkinJob_t (32 bytes)
struct preSkinJob_t
{
	uint32	srcFirstVert;	// vertex index in vertexCache.staticData.vertexBuffer (offsetBytes / sizeof(idDrawVert))
	uint32	dstFirstVert;	// vertex index in preSkinPool (32 B stride)
	uint32	vertCount;
	uint32	jointFloat4Off;	// vec4 offset in joint buffer (offsetBytes / 16)
	uint32	pad0;
	uint32	pad1;
	uint32	pad2;
	uint32	pad3;
};
static_assert( sizeof( preSkinJob_t ) == 32, "preSkinJob_t size mismatch" );

struct preSkinCensusStats_t
{
	bool	active;
	uint32	poolCapBytes;
	uint32	poolUsedBytes;
	uint32	poolPeakBytes;
	uint32	activeEntities;
	uint32	lastFrameEntitiesSkinned;
	uint32	lastFrameEntitiesReused;
	uint32	lastFrameJobs;
	uint32	lastFrameVerts;
	uint32	lastFrameOverflowFallbacks;
	uint64	totalFramesActive;
	uint64	totalEntitiesSkinned;
	uint64	totalEntitiesReused;
	uint64	totalJobs;
	uint64	totalVerts;
	uint64	totalOverflowFallbacks;
};

/*
===========================================================================

idPreSkinManager (WP-SK2)

Unified GPU compute pre-skinning manager backed by a single persistent
32 B/vert VRAM pool (`preSkinPool`) with coalescing free-list allocation,
NUM_FRAME_DATA-delayed span retirement, poseVersion dirty-skipping,
multi-view dedup, and half-rate RT BLAS slot pinning.

When r_skinCompute == 0 (default) or r_useGPUSkinning == 0:
  - zero VRAM allocated for preSkinPool
  - zero compute dispatches
  - zero drawSurf / viewLight scanning

===========================================================================
*/
class idPreSkinManager
{
public:
	static constexpr uint32 PRESKIN_VERT_STRIDE = 32u;

	idPreSkinManager();
	~idPreSkinManager();

	void					Init( nvrhi::IDevice* deviceHandle );
	void					Shutdown();
	void					BeginFrame( int frameIndex );
	void					InvalidateWorld();
	void					ClearComputeBindingSets();

	// Scans viewDef drawSurfs & viewLights, dispatches compute pre-skinning for dirty
	// eligible entities inside a single barrier bracket, and stamps SURF_FLAG_PRESKINNED
	// + viewEntity_t::preSkinEntryIdx. Returns true if compute work was dispatched.
	bool					PreSkinView( nvrhi::ICommandList* commandList, const viewDef_t* viewDef );

	// Fast O(1) entry lookup + tiny surface scan; returns -1 if not found or inactive.
	int32					ResolveDrawSurfVertBase( int32 entryIdx, vertCacheHandle_t ambientCache ) const;

	bool					IsActive() const;
	nvrhi::IBuffer*			GetPreSkinPoolBuffer() const;
	uint64					GetPreSkinPoolGen() const;
	nvrhi::IBuffer*			GetDummyRawBuffer();

	// Unified SsrRtPass handoff & half-rate BLAS ring pinning.
	bool					LookupEntityRtSlot( uint64 entityKey, uint32 modelId, uint32 geomGen,
												vertCacheHandle_t expectedAmbientCache,
												uint32& outVertBase, uint32& outVertCount,
												int& outSlot ) const;
	bool					IsRtBoundSlotValid( uint64 entityKey, uint32 modelId, uint32 geomGen,
												int slot, uint32 expectedVertBase,
												vertCacheHandle_t expectedAmbientCache ) const;
	void					PinRtBoundSlot( uint64 entityKey, uint32 modelId, uint32 geomGen, int slot );

	void					GetCensusStats( preSkinCensusStats_t& out ) const;
	void					ResetCensusStats();

private:
	struct preSkinSpan_t
	{
		uint32	start;
		uint32	count;
		uint64	poolGen;
	};

	struct preSkinSurfaceRef_t
	{
		vertCacheHandle_t	ambientCache;
		uint32				srcFirstVert;
		uint32				subVertOffset;
		uint32				vertCount;
		uint64				lastSeenFrameSeq;
		int					lastSkinnedSlot;
	};

	struct preSkinEntityEntry_t
	{
		uint64									entityKey;
		uint32									modelId;
		uint32									geomGen;
		bool									inUse;

		idList<preSkinSurfaceRef_t, TAG_RENDER>	surfaces;
		uint32									totalVerts;

		uint32									vertBase[NUM_FRAME_DATA];
		bool									hasSpan[NUM_FRAME_DATA];
		uint64									lastSkinnedPoseVersion[NUM_FRAME_DATA];
		uint64									lastSkinnedFrameSeq[NUM_FRAME_DATA];

		int										activeSlot;
		int										inFlightRasterSlot;
		int										rtBoundSlot;
		uint64									rtPinnedFrameSeq;

		uint64									lastSeenFrameSeq;
		uint64									lastPreparedFrameSeq;
		uint64									lastPreparedPoseVersion;
		vertCacheHandle_t						lastPreparedJointCache;
	};

	struct viewGroupSurf_t
	{
		vertCacheHandle_t	ambientCache;
		uint32				srcFirstVert;
		uint32				vertCount;
		int					nextSurfIdx;
	};

	struct viewGroup_t
	{
		uint64				entityKey;
		uint32				modelId;
		uint32				geomGen;
		uint64				poseVersion;
		vertCacheHandle_t	jointCache;
		nvrhi::IBuffer*		jointBuffer;
		uint32				jointFloat4Off;
		int					firstSurfIdx;
		int					numSurfs;
		int32				entryIdx;
		int					writeSlot;
		bool				needsSkin;
		bool				succeeded;
	};

	struct eligibleDrawSurf_t
	{
		struct drawSurf_t*	surf;
		int					viewGroupIdx;
	};

	struct frameStats_t
	{
		uint32	entitiesSkinned;
		uint32	entitiesReused;
		uint32	jobs;
		uint32	verts;
		uint32	overflowFallbacks;
		bool	hadActivity;
	};

	static const int COMPUTE_SET_CACHE_SLOTS = 2;

	bool					EnsurePool();
	bool					EnsurePipeline();
	void					ReleasePool();
	void					ResetEntitiesAndAllocator();
	void					DrainRetiredSlot( int retireSlot );
	void					EvictIdleEntities();

	bool					AllocSpan( uint32 count, uint32& outStart );
	void					FreeSpanImmediate( uint32 start, uint32 count );
	void					RetireSpan( uint32 start, uint32 count );

	int32					FindEntityEntry( uint64 entityKey, uint32 modelId, uint32 geomGen ) const;
	int32					AcquireEntitySlot();
	void					ReleaseEntityEntry( int32 entryIdx );

	bool					EnsureUploadBuffers( int ringSlot, uint32 needJobs, uint32 needGroups );
	nvrhi::IBindingSet*		GetOrCreateComputeBindingSet( int ringSlot, nvrhi::IBuffer* staticVB, nvrhi::IBuffer* jointBuf );

	nvrhi::IDevice*			device;
	bool					rtSupported;
	bool					poolOverflowWarned;

	uint64					frameSeq;
	int						lastStaticEpoch;
	uint64					lastResetFrameSeq;

	// Unified 32 B/vert pool & allocator
	nvrhi::BufferHandle		preSkinPool;
	nvrhi::BufferHandle		dummyRawBuf;
	int						allocatedPoolMB;
	uint32					poolCapVerts;
	uint32					poolUsedVerts;
	uint32					poolPeakVerts;
	uint64					poolGen;

	idList<preSkinSpan_t, TAG_RENDER>			freeSpans;
	idList<preSkinSpan_t, TAG_RENDER>			retiredSpans[NUM_FRAME_DATA];

	// Compute pipeline & per-frame upload rings
	nvrhi::ShaderHandle							cachedComputeShader;
	nvrhi::BindingLayoutHandle					computeBindingLayout;
	nvrhi::ComputePipelineHandle				computePipeline;
	nvrhi::BufferHandle							constBuf;
	nvrhi::BufferHandle							jobBuf[NUM_FRAME_DATA];
	uint32										jobBufCap[NUM_FRAME_DATA];
	nvrhi::BufferHandle							groupBuf[NUM_FRAME_DATA];
	uint32										groupBufCap[NUM_FRAME_DATA];
	nvrhi::BindingSetHandle						computeSet[NUM_FRAME_DATA][COMPUTE_SET_CACHE_SLOTS];
	void*										computeSetKeys[NUM_FRAME_DATA][COMPUTE_SET_CACHE_SLOTS][5];
	int											computeSetNextEvict[NUM_FRAME_DATA];

	// Deferred GPU handle retirement ring (NUM_FRAME_DATA frames)
	idList<nvrhi::BufferHandle, TAG_RENDER>			retiredBuffers[NUM_FRAME_DATA];
	idList<nvrhi::BindingSetHandle, TAG_RENDER>		retiredBindingSets[NUM_FRAME_DATA];
	idList<nvrhi::ComputePipelineHandle, TAG_RENDER> retiredPipelines[NUM_FRAME_DATA];

	// Persistent per-entity table
	idList<preSkinEntityEntry_t, TAG_RENDER>	entries;
	idHashIndex									entryHash;
	idList<int32, TAG_RENDER>					freeEntryIndices;
	uint32										activeEntityCount;

	// Reusable per-view scratch (SetNum(0) each view -> zero steady-state allocations)
	idList<viewGroup_t, TAG_RENDER>				viewGroups;
	idHashIndex									viewGroupHash;
	idList<viewGroupSurf_t, TAG_RENDER>			viewGroupSurfs;
	idList<eligibleDrawSurf_t, TAG_RENDER>		eligibleDrawSurfs;
	idList<preSkinSurfaceRef_t, TAG_RENDER>		mergedSurfsScratch;
	idList<nvrhi::IBuffer*, TAG_RENDER>			batchJointBufs;
	idList<preSkinJob_t, TAG_RENDER>			batchJobs;
	idList<uint32, TAG_RENDER>					batchGroups;

	// Telemetry (census)
	frameStats_t			curFrameStats;
	frameStats_t			lastFrameStats;
	uint64					totalFramesActive;
	uint64					totalEntitiesSkinned;
	uint64					totalEntitiesReused;
	uint64					totalJobs;
	uint64					totalVerts;
	uint64					totalOverflowFallbacks;
};

extern idPreSkinManager preSkinManager;

#endif // __PRESKINMANAGER_H__
