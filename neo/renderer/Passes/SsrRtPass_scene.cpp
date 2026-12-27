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

#include "SsrRtPass.h"
#include "VolumetricFogPass.h"
#include "../RenderWorld_local.h"
#include "../Model_local.h"
#include "../RenderBackend.h"
#include "sys/DeviceManager.h"

#include <nvrhi/utils.h>
#include <algorithm>
#include <atomic>
#include <limits.h>
#include <new>

#include "SsrRtPass_local.h"

void SsrRtPass::RetireBuffer( int slot, nvrhi::BufferHandle& buf )
{
	if( buf )
	{
		m_RetiredBuffers[slot].Append( buf );
		buf = nullptr;
	}
}

void SsrRtPass::RetireAccelStruct( int slot, nvrhi::rt::AccelStructHandle& as )
{
	if( as )
	{
		m_RetiredAccelStructs[slot].Append( as );
		as = nullptr;
	}
}

void SsrRtPass::RetireBindingSet( int slot, nvrhi::BindingSetHandle& bs )
{
	if( bs )
	{
		m_RetiredBindingSets[slot].Append( bs );
		bs = nullptr;
	}
}

void SsrRtPass::RetireRetiredSlot( int slot )
{
	for( int i = 0; i < m_RetiredAnimSpans[slot].Num(); i++ )
	{
		const rtAnimSpan_t& sp = m_RetiredAnimSpans[slot][i];
		if( sp.bufGen == m_AnimVertBufGen )
		{
			FreeAnimVertSpan( sp.start, sp.count );
		}
	}
	m_RetiredAnimSpans[slot].Clear();
	for( int i = 0; i < m_PendingPoolBlas[slot].Num(); i++ )
	{
		const rtAnimBlasPoolEntry_t& pe = m_PendingPoolBlas[slot][i];
		if( pe.blas && pe.buildMode == m_LastAnimBuildMode && m_AnimBlasPool.Num() < SSR_RT_ANIM_BLAS_POOL_MAX )
		{
			m_AnimBlasPool.Append( pe );
		}
	}
	m_PendingPoolBlas[slot].Clear();
	m_RetiredBuffers[slot].Clear();
	m_RetiredAccelStructs[slot].Clear();
	m_RetiredBindingSets[slot].Clear();
	if( m_TableTex[slot].Num() > 0 && m_TableGen[slot] != m_ImageGen )
	{
		nvrhi::ITexture* fallbackTex = ( globalImages != NULL && globalImages->whiteImage != NULL )
									   ? globalImages->whiteImage->GetTextureHandle().Get()
									   : NULL;
		if( m_Device && m_BindlessTable[slot] && fallbackTex != NULL )
		{
			for( int i = 0; i < m_TableMaxWritten[slot]; i++ )
			{
				m_Device->writeDescriptorTable( m_BindlessTable[slot], nvrhi::BindingSetItem::Texture_SRV( i, fallbackTex ) );
			}
		}
		m_TableMaxWritten[slot] = 0;
		m_TableGen[slot] = m_ImageGen;
		m_TableTex[slot].Clear();
	}
}

uint32 SsrRtPass::AllocAnimVertSpan( uint32 count )
{
	if( count == 0u )
	{
		return 0u;
	}
	for( int i = 0; i < m_AnimVertFree.Num(); i++ )
	{
		rtAnimSpan_t& sp = m_AnimVertFree[i];
		if( sp.bufGen == m_AnimVertBufGen && sp.count >= count )
		{
			const uint32 start = sp.start;
			if( sp.count == count )
			{
				m_AnimVertFree.RemoveIndex( i );
			}
			else
			{
				sp.start += count;
				sp.count -= count;
			}
			return start;
		}
	}
	const uint32 start = m_AnimVertHighWater;
	m_AnimVertHighWater += count;
	return start;
}

void SsrRtPass::FreeAnimVertSpan( uint32 start, uint32 count )
{
	if( count == 0u )
	{
		return;
	}
	rtAnimSpan_t incoming = { start, count, m_AnimVertBufGen };
	int insIdx = 0;
	while( insIdx < m_AnimVertFree.Num() && m_AnimVertFree[insIdx].start < start )
	{
		insIdx++;
	}
	m_AnimVertFree.Insert( incoming, insIdx );

	if( insIdx > 0 )
	{
		rtAnimSpan_t& prev = m_AnimVertFree[insIdx - 1];
		if( prev.start + prev.count == m_AnimVertFree[insIdx].start )
		{
			prev.count += m_AnimVertFree[insIdx].count;
			m_AnimVertFree.RemoveIndex( insIdx );
			insIdx--;
		}
	}
	if( insIdx + 1 < m_AnimVertFree.Num() )
	{
		rtAnimSpan_t& cur = m_AnimVertFree[insIdx];
		const rtAnimSpan_t& nxt = m_AnimVertFree[insIdx + 1];
		if( cur.start + cur.count == nxt.start )
		{
			cur.count += nxt.count;
			m_AnimVertFree.RemoveIndex( insIdx + 1 );
		}
	}
	if( m_AnimVertFree.Num() > 0 )
	{
		const rtAnimSpan_t& tail = m_AnimVertFree[m_AnimVertFree.Num() - 1];
		if( tail.start + tail.count == m_AnimVertHighWater )
		{
			m_AnimVertHighWater = tail.start;
			m_AnimVertFree.SetNum( m_AnimVertFree.Num() - 1 );
		}
	}
}

static nvrhi::rt::AccelStructBuildFlags SsrRtAnimBuildFlags( int buildMode )
{
	if( buildMode == 1 )
	{
		return nvrhi::rt::AccelStructBuildFlags::PreferFastTrace | nvrhi::rt::AccelStructBuildFlags::AllowUpdate;
	}
	if( buildMode == 2 )
	{
		return nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
	}
	return nvrhi::rt::AccelStructBuildFlags::PreferFastBuild;
}

nvrhi::rt::AccelStructHandle SsrRtPass::AcquireAnimBlas( uint32 triCount, uint32 vertCount, int buildMode, bool isAlpha, uint32& outCapTris, uint32& outCapVerts )
{
	const uint32 wantCapTris = SsrRtNextPow2( Max( 64u, triCount ) );
	const uint32 wantCapVerts = Max( wantCapTris * 3u, SsrRtNextPow2( Max( 64u, vertCount ) ) );
	for( int i = 0; i < m_AnimBlasPool.Num(); i++ )
	{
		const rtAnimBlasPoolEntry_t& pe = m_AnimBlasPool[i];
		if( pe.capTris == wantCapTris && pe.capVerts >= vertCount && pe.buildMode == buildMode && pe.isAlpha == isAlpha && pe.blas )
		{
			nvrhi::rt::AccelStructHandle handle = pe.blas;
			outCapTris = pe.capTris;
			outCapVerts = pe.capVerts;
			const int last = m_AnimBlasPool.Num() - 1;
			if( i != last )
			{
				m_AnimBlasPool[i] = m_AnimBlasPool[last];
			}
			m_AnimBlasPool.SetNum( last );
			return handle;
		}
	}

	nvrhi::rt::GeometryTriangles triangles;
	triangles.setVertexBuffer( nullptr ).setVertexOffset( 0 ).setVertexFormat( nvrhi::Format::RGB32_FLOAT )
	.setVertexStride( sizeof( rtVertex_t ) ).setVertexCount( wantCapVerts )
	.setIndexBuffer( nullptr ).setIndexOffset( 0 ).setIndexFormat( nvrhi::Format::R32_UINT ).setIndexCount( wantCapTris * 3u );

	nvrhi::rt::GeometryDesc geom;
	geom.setTriangles( triangles );
	geom.setFlags( isAlpha ? nvrhi::rt::GeometryFlags::NoDuplicateAnyHitInvocation : nvrhi::rt::GeometryFlags::Opaque );

	nvrhi::rt::AccelStructDesc blasDesc;
	blasDesc.setDebugName( "SsrRt/AnimBLAS" );
	blasDesc.addBottomLevelGeometry( geom );
	blasDesc.setBuildFlags( SsrRtAnimBuildFlags( buildMode ) );
	outCapTris = wantCapTris;
	outCapVerts = wantCapVerts;
	return m_Device->createAccelStruct( blasDesc );
}

void SsrRtPass::ReleaseAnimBlas( int retireSlot, nvrhi::rt::AccelStructHandle& blas, uint32 capTris, uint32 capVerts, int buildMode, bool isAlpha )
{
	if( !blas )
	{
		return;
	}
	if( m_AnimBlasPool.Num() + m_PendingPoolBlas[retireSlot].Num() < SSR_RT_ANIM_BLAS_POOL_MAX )
	{
		rtAnimBlasPoolEntry_t pe;
		pe.blas = blas;
		pe.capTris = capTris;
		pe.capVerts = capVerts;
		pe.buildMode = buildMode;
		pe.isAlpha = isAlpha;
		m_PendingPoolBlas[retireSlot].Append( pe );
		blas = nullptr;
	}
	else
	{
		RetireAccelStruct( retireSlot, blas );
	}
}

void SsrRtPass::RetireAnimEntity( int retireSlot, rtAnimEntity_t* ent, bool poolBlas )
{
	if( ent == NULL )
	{
		return;
	}
	for( int bi = 0; bi < ent->buckets.Num(); bi++ )
	{
		rtAnimEntityBucket_t& ab = ent->buckets[bi];
		for( uint32 k = 0; k < NUM_FRAME_DATA; k++ )
		{
			if( poolBlas )
			{
				ReleaseAnimBlas( retireSlot, ab.blas[k], ab.capTris, ab.capVerts, ent->buildMode, ab.isAlpha );
			}
			else
			{
				RetireAccelStruct( retireSlot, ab.blas[k] );
			}
		}
	}
	for( uint32 k = 0; k < NUM_FRAME_DATA; k++ )
	{
		if( !ent->hasVertBase[k] )
		{
			continue;
		}
		rtAnimSpan_t sp = { ent->vertBase[k], ent->totalAnimVerts, m_AnimVertBufGen };
		m_RetiredAnimSpans[retireSlot].Append( sp );
		ent->hasVertBase[k] = false;
	}
}

SsrRtPass::rtAnimEntity_t* SsrRtPass::FindAnimEntity( int entityUniqueId ) const
{
	const int hash = SsrRtHashIntKey( entityUniqueId );
	for( int idx = m_AnimEntityHash.First( hash ); idx >= 0; idx = m_AnimEntityHash.Next( idx ) )
	{
		if( m_AnimEntities[idx]->entityUniqueId == entityUniqueId )
		{
			return m_AnimEntities[idx];
		}
	}
	return NULL;
}

void SsrRtPass::RebuildAnimEntityHash()
{
	m_AnimEntityHash.Clear();
	for( int i = 0; i < m_AnimEntities.Num(); i++ )
	{
		m_AnimEntityHash.Add( SsrRtHashIntKey( m_AnimEntities[i]->entityUniqueId ), i );
	}
}

void SsrRtPass::InvalidateWorld( bool waitIdle )
{
	bool anyLive = ( m_ModelCache.Num() > 0 || m_VertBuf || m_AnimVertBuf || m_SkinSrcBuf ||
					 m_AnimEntities.Num() > 0 || m_AnimBlasPool.Num() > 0 );
	for( uint32 s = 0; s < NUM_FRAME_DATA && !anyLive; s++ )
	{
		anyLive = ( m_SkinSet[s] || m_AnimJointBuf[s] || m_SkinJobBuf[s] || m_SkinGroupBuf[s] );
	}
	for( int i = 0; i < SSR_RT_RING_SLOTS && !anyLive; i++ )
	{
		anyLive = ( m_Tlas[i] || m_ClassifySet[i] || m_TableTex[i].Num() > 0 ||
					m_RetiredBuffers[i].Num() > 0 ||
					m_RetiredAccelStructs[i].Num() > 0 || m_RetiredBindingSets[i].Num() > 0 ||
					m_RetiredAnimSpans[i].Num() > 0 || m_PendingPoolBlas[i].Num() > 0 );
		for( int f = 0; f < SSR_RT_FOG_SLOTS && !anyLive; f++ )
		{
			anyLive = ( bool )m_MissBindingSet[i][f];
		}
	}
	if( waitIdle && m_Device && anyLive )
	{
		m_Device->waitForIdle();
	}

	for( int i = 0; i < m_AnimEntities.Num(); i++ )
	{
		delete m_AnimEntities[i];
	}
	m_AnimEntities.Clear();
	m_AnimEntityHash.Clear();
	m_AnimBlasPool.Clear();

	for( int i = 0; i < m_ModelCache.Num(); i++ )
	{
		delete m_ModelCache[i];
	}
	m_ModelCache.Clear();
	m_ModelHash.Clear();
	m_BuiltKeys.Clear();

	m_Verts.Clear();
	m_TriVerts.Clear();
	m_Tris.Clear();
	m_Surfaces.Clear();
	m_Inters.Clear();
	m_Alphas.Clear();
	m_Stages.Clear();
	m_DualLayers.Clear();
	m_SkinSrcVerts.Clear();
	m_VertUploaded = 0;
	m_TriVertUploaded = 0;
	m_TriUploaded = 0;
	m_SurfaceUploaded = 0;
	m_InterUploaded = 0;
	m_AlphaUploaded = 0;
	m_StageUploaded = 0;
	m_DualLayerUploaded = 0;
	m_SkinSrcUploaded = 0;
	m_SkinSrcDirty = false;
	m_OrphanedBytes = 0;
	m_TotalPoolBytes = 0;

	m_VertBuf = nullptr;		m_VertCap = 0;
	m_TriVertBuf = nullptr;		m_TriVertCap = 0;
	m_TriBuf = nullptr;			m_TriCap = 0;
	m_SurfaceBuf = nullptr;		m_SurfaceCap = 0;
	m_InterBuf = nullptr;		m_InterCap = 0;
	m_AlphaBuf = nullptr;		m_AlphaCap = 0;
	m_StageBuf = nullptr;		m_StageCap = 0;
	m_DualLayerBuf = nullptr;	m_DualLayerCap = 0;
	m_SkinSrcBuf = nullptr;		m_SkinSrcCap = 0;

	m_AnimVertBuf = nullptr;
	m_AnimVertCap = 0;
	m_AnimVertHighWater = 0;
	m_AnimVertBufGen++;
	m_AnimVertFree.Clear();
	for( uint32 s = 0; s < NUM_FRAME_DATA; s++ )
	{
		m_SkinSet[s] = nullptr;
		memset( m_SkinSetKeys[s], 0, sizeof( m_SkinSetKeys[s] ) );
		m_AnimJointBuf[s] = nullptr;	m_AnimJointCap[s] = 0;
		m_SkinJobBuf[s] = nullptr;		m_SkinJobCap[s] = 0;
		m_SkinGroupBuf[s] = nullptr;	m_SkinGroupCap[s] = 0;
	}
	m_FrameSkinJobs.Clear();
	m_FrameSkinGroups.Clear();
	m_AnimUpdateEpoch++;
	m_LastAnimBuildMode = -1;

	m_Images.Clear();
	m_ImageHash.Clear();
	m_SkyCubes.Clear();
	m_ImageGen++;

	for( int i = 0; i < SSR_RT_RING_SLOTS; i++ )
	{
		m_Tlas[i] = nullptr;
		m_TlasBuildFlags[i] = nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
		m_TlasCapacity[i] = 0;
		m_TlasBlasEpoch[i] = 0;
		m_TlasAnimEpoch[i] = 0;
		m_TlasInstCache[i].Clear();
		m_TlasBuilt[i] = false;
		for( int f = 0; f < SSR_RT_FOG_SLOTS; f++ )
		{
			m_MissBindingSet[i][f] = nullptr;
			memset( m_MissSetKeys[i][f], 0, sizeof( m_MissSetKeys[i][f] ) );
			m_MissSetPreSkinGen[i][f] = 0;
			m_MissSetStamp[i][f] = 0;
		}
		m_TableTex[i].Clear();
		m_RetiredAnimSpans[i].Clear();
		m_PendingPoolBlas[i].Clear();
		RetireRetiredSlot( i );
	}
	m_BlasEpoch++;
	m_CachedWorldKey = 0;
	m_CachedWorldSerial = -1;
	m_CachedDecalBrushBlend = false;
	SsrRtPass_SetPendingCachedWorld( 0 );
	m_CacheEpoch++;
}

void SsrRtPass::InvalidateWorldDeferred( int retireSlot )
{
	if( retireSlot < 0 || retireSlot >= SSR_RT_RING_SLOTS )
	{
		retireSlot = 0;
	}

	for( int i = 0; i < m_AnimEntities.Num(); i++ )
	{
		RetireAnimEntity( retireSlot, m_AnimEntities[i], false );
		delete m_AnimEntities[i];
	}
	m_AnimEntities.Clear();
	m_AnimEntityHash.Clear();

	for( int i = 0; i < m_AnimBlasPool.Num(); i++ )
	{
		RetireAccelStruct( retireSlot, m_AnimBlasPool[i].blas );
	}
	m_AnimBlasPool.Clear();

	for( int i = 0; i < m_ModelCache.Num(); i++ )
	{
		for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
		{
			RetireAccelStruct( retireSlot, m_ModelCache[i]->buckets[b].blas );
			RetireBuffer( retireSlot, m_ModelCache[i]->buckets[b].blasIndexBuf );
		}
		delete m_ModelCache[i];
	}
	m_ModelCache.Clear();
	m_ModelHash.Clear();
	m_BuiltKeys.Clear();

	m_Verts.Clear();
	m_TriVerts.Clear();
	m_Tris.Clear();
	m_Surfaces.Clear();
	m_Inters.Clear();
	m_Alphas.Clear();
	m_Stages.Clear();
	m_DualLayers.Clear();
	m_SkinSrcVerts.Clear();
	m_VertUploaded = 0;
	m_TriVertUploaded = 0;
	m_TriUploaded = 0;
	m_SurfaceUploaded = 0;
	m_InterUploaded = 0;
	m_AlphaUploaded = 0;
	m_StageUploaded = 0;
	m_DualLayerUploaded = 0;
	m_SkinSrcUploaded = 0;
	m_SkinSrcDirty = false;
	m_OrphanedBytes = 0;
	m_TotalPoolBytes = 0;

	RetireBuffer( retireSlot, m_VertBuf );		m_VertCap = 0;
	RetireBuffer( retireSlot, m_TriVertBuf );	m_TriVertCap = 0;
	RetireBuffer( retireSlot, m_TriBuf );		m_TriCap = 0;
	RetireBuffer( retireSlot, m_SurfaceBuf );	m_SurfaceCap = 0;
	RetireBuffer( retireSlot, m_InterBuf );		m_InterCap = 0;
	RetireBuffer( retireSlot, m_AlphaBuf );		m_AlphaCap = 0;
	RetireBuffer( retireSlot, m_StageBuf );		m_StageCap = 0;
	RetireBuffer( retireSlot, m_DualLayerBuf );	m_DualLayerCap = 0;
	RetireBuffer( retireSlot, m_SkinSrcBuf );	m_SkinSrcCap = 0;

	RetireBuffer( retireSlot, m_AnimVertBuf );
	m_AnimVertCap = 0;
	m_AnimVertHighWater = 0;
	m_AnimVertBufGen++;
	m_AnimVertFree.Clear();

	for( uint32 s = 0; s < NUM_FRAME_DATA; s++ )
	{
		RetireBindingSet( retireSlot, m_SkinSet[s] );
		memset( m_SkinSetKeys[s], 0, sizeof( m_SkinSetKeys[s] ) );
		RetireBuffer( retireSlot, m_AnimJointBuf[s] );	m_AnimJointCap[s] = 0;
		RetireBuffer( retireSlot, m_SkinJobBuf[s] );	m_SkinJobCap[s] = 0;
		RetireBuffer( retireSlot, m_SkinGroupBuf[s] );	m_SkinGroupCap[s] = 0;
	}
	m_FrameSkinJobs.Clear();
	m_FrameSkinGroups.Clear();
	m_AnimUpdateEpoch++;
	m_LastAnimBuildMode = -1;

	m_Images.Clear();
	m_ImageHash.Clear();
	m_SkyCubes.Clear();
	m_ImageGen++;

	for( int i = 0; i < SSR_RT_RING_SLOTS; i++ )
	{
		RetireAccelStruct( retireSlot, m_Tlas[i] );
		m_TlasBuildFlags[i] = nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
		m_TlasCapacity[i] = 0;
		m_TlasBlasEpoch[i] = 0;
		m_TlasAnimEpoch[i] = 0;
		m_TlasInstCache[i].Clear();
		m_TlasBuilt[i] = false;
		for( int f = 0; f < SSR_RT_FOG_SLOTS; f++ )
		{
			RetireBindingSet( retireSlot, m_MissBindingSet[i][f] );
			memset( m_MissSetKeys[i][f], 0, sizeof( m_MissSetKeys[i][f] ) );
			m_MissSetPreSkinGen[i][f] = 0;
			m_MissSetStamp[i][f] = 0;
		}
		// Do NOT touch m_TableTex[i], m_RetiredAnimSpans[i], m_PendingPoolBlas[i], or m_Retired*[i],
		// and do NOT call RetireRetiredSlot(i): in-flight GPU frames still reference them.
		// UpdateBindlessSlot(slot) refreshes descriptors via m_TableGen[slot] != m_ImageGen when
		// that ring slot next executes, and RetireRetiredSlot(slot) drains retired handles after
		// NUM_FRAME_DATA frames.
	}
	m_BlasEpoch++;
	m_CachedWorldKey = 0;
	m_CachedWorldSerial = -1;
	m_CachedDecalBrushBlend = false;
	SsrRtPass_SetPendingCachedWorld( 0 );
	m_CacheEpoch++;
}

bool SsrRtPass::HasLiveRingState() const
{
	for( int i = 0; i < SSR_RT_RING_SLOTS; i++ )
	{
		if( m_TableTex[i].Num() > 0 ||
				m_RetiredBuffers[i].Num() > 0 ||
				m_RetiredAccelStructs[i].Num() > 0 ||
				m_RetiredBindingSets[i].Num() > 0 ||
				m_RetiredAnimSpans[i].Num() > 0 ||
				m_PendingPoolBlas[i].Num() > 0 ||
				m_Tlas[i] != nullptr )
		{
			return true;
		}
	}
	return false;
}

void SsrRtPass::InvalidateImages( bool waitIdle )
{
	if( m_Device && ( m_Images.Num() > 0 || m_SkyCubes.Num() > 0 || m_ModelCache.Num() > 0 || HasLiveRingState() ) )
	{
		InvalidateWorld( waitIdle );
	}
}

void SsrRtPass::InvalidateModel( uint64 modelId, uint32 geomGen, int retireSlot )
{
	if( modelId == 0 )
	{
		return;
	}
	bool anyRemoved = false;
	for( int i = m_ModelCache.Num() - 1; i >= 0; i-- )
	{
		rtModelEntry_t* e = m_ModelCache[i];
		if( e->modelId == modelId && ( geomGen == UINT32_MAX || e->geomGen == geomGen ) )
		{
			uint64 orphaned = 0;
			for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
			{
				rtModelBucket_t& bk = e->buckets[b];
				if( bk.blas )
				{
					RetireAccelStruct( retireSlot, bk.blas );
				}
				if( bk.blasIndexBuf )
				{
					RetireBuffer( retireSlot, bk.blasIndexBuf );
				}
				if( bk.valid )
				{
					const uint64 vSize = e->isAnimated ? sizeof( rtSkinVert_t ) : sizeof( rtVertex_t );
					orphaned += ( uint64 )bk.vertCount * vSize +
								( uint64 )bk.triCount * ( 4u * sizeof( uint32 ) + sizeof( idVec4 ) );
				}
			}
			orphaned += ( uint64 )e->numSurfaces * sizeof( rtSurface_t ) +
						( uint64 )e->poolInters * sizeof( rtInter_t ) +
						( uint64 )e->poolAlphas * sizeof( rtAlpha_t ) +
						( uint64 )e->poolStages * sizeof( rtStage_t ) +
						( uint64 )e->poolDualLayers * sizeof( rtDualLayer_t );
			m_OrphanedBytes += orphaned;

			const int lastIdx = m_ModelCache.Num() - 1;
			if( i != lastIdx )
			{
				m_ModelCache[i] = m_ModelCache[lastIdx];
			}
			m_ModelCache.SetNum( lastIdx );
			delete e;
			anyRemoved = true;
		}
	}

	bool anyAnimRemoved = false;
	for( int i = m_AnimEntities.Num() - 1; i >= 0; i-- )
	{
		rtAnimEntity_t* ae = m_AnimEntities[i];
		if( ae->modelId == modelId && ( geomGen == UINT32_MAX || ae->geomGen == geomGen ) )
		{
			RetireAnimEntity( retireSlot, ae, false );
			const int lastIdx = m_AnimEntities.Num() - 1;
			if( i != lastIdx )
			{
				m_AnimEntities[i] = m_AnimEntities[lastIdx];
			}
			m_AnimEntities.SetNum( lastIdx );
			delete ae;
			anyAnimRemoved = true;
		}
	}
	if( anyAnimRemoved )
	{
		RebuildAnimEntityHash();
		m_AnimUpdateEpoch++;
	}

	if( anyRemoved )
	{
		m_ModelHash.Clear();
		for( int i = 0; i < m_ModelCache.Num(); i++ )
		{
			const rtModelEntry_t* e = m_ModelCache[i];
			m_ModelHash.Add( SsrRtHashModelKey( e->modelId, e->geomGen, e->customShader, e->customSkin ), i );
		}
		m_BlasEpoch++;
	}
}

void SsrRtPass::ClearSsrSetCache( bool waitIdle )
{
	bool hadSets = false;
	for( int i = 0; i < SSR_RT_RING_SLOTS && !hadSets; i++ )
	{
		hadSets = ( ( bool )m_ClassifySet[i] || m_RetiredBindingSets[i].Num() > 0 );
		for( int f = 0; f < SSR_RT_FOG_SLOTS && !hadSets; f++ )
		{
			hadSets = ( bool )m_MissBindingSet[i][f];
		}
	}
	if( waitIdle )
	{
		if( m_Device && hadSets )
		{
			m_Device->waitForIdle();
		}
		for( int i = 0; i < SSR_RT_RING_SLOTS; i++ )
		{
			m_ClassifySet[i] = nullptr;
			memset( m_ClassifyInputs[i], 0, sizeof( m_ClassifyInputs[i] ) );
			for( int f = 0; f < SSR_RT_FOG_SLOTS; f++ )
			{
				m_MissBindingSet[i][f] = nullptr;
				memset( m_MissSetKeys[i][f], 0, sizeof( m_MissSetKeys[i][f] ) );
				m_MissSetPreSkinGen[i][f] = 0;
				m_MissSetStamp[i][f] = 0;
			}
			m_RetiredBindingSets[i].Clear();
		}
		return;
	}

	// WP-RR7 (R-12): zero-stall deferred retirement into the active frame's ring slot
	const int baseSlot = ( ( m_FrameExecSeq >= 0 ) ? m_FrameExecSeq : 0 ) % NUM_FRAME_DATA;
	const int retireSlot = baseSlot * 2;
	for( int i = 0; i < SSR_RT_RING_SLOTS; i++ )
	{
		RetireBindingSet( retireSlot, m_ClassifySet[i] );
		memset( m_ClassifyInputs[i], 0, sizeof( m_ClassifyInputs[i] ) );
		for( int f = 0; f < SSR_RT_FOG_SLOTS; f++ )
		{
			RetireBindingSet( retireSlot, m_MissBindingSet[i][f] );
			memset( m_MissSetKeys[i][f], 0, sizeof( m_MissSetKeys[i][f] ) );
			m_MissSetPreSkinGen[i][f] = 0;
			m_MissSetStamp[i][f] = 0;
		}
	}
}

void SsrRtPass::ReleaseFrameResources( bool waitIdle )
{
	bool anyLive = ( m_MissList || m_AnimVertBuf || m_AnimEntities.Num() > 0 || m_AnimBlasPool.Num() > 0 );
	for( int i = 0; i < SSR_RT_RING_SLOTS && !anyLive; i++ )
	{
		anyLive = ( m_ClassifySet[i] || m_Tlas[i] || m_InstanceBuf[i] || m_LightBuf[i] || m_GridAreaBuf[i] ||
					m_DynSurfMapBuf[i] || m_DynSurfaceBuf[i] || m_DynInterBuf[i] || m_DynAlphaBuf[i] || m_DynStageBuf[i] ||
					m_DynDualLayerBuf[i] || m_LightAreaBuf[i] || m_InstAreaBuf[i] ||
					m_RetiredBuffers[i].Num() > 0 || m_RetiredAccelStructs[i].Num() > 0 || m_RetiredBindingSets[i].Num() > 0 ||
					m_RetiredAnimSpans[i].Num() > 0 || m_PendingPoolBlas[i].Num() > 0 );
		for( int f = 0; f < SSR_RT_FOG_SLOTS && !anyLive; f++ )
		{
			anyLive = ( bool )m_MissBindingSet[i][f];
		}
	}
	for( uint32 s = 0; s < NUM_FRAME_DATA && !anyLive; s++ )
	{
		anyLive = ( m_SkinSet[s] || m_AnimJointBuf[s] || m_SkinJobBuf[s] || m_SkinGroupBuf[s] );
		for( int z = 0; z < SSR_RT_ZONE_COUNT && !anyLive; z++ )
		{
			anyLive = ( bool )m_ProfileQueries[s][z];
		}
	}
	if( waitIdle && m_Device && anyLive )
	{
		m_Device->waitForIdle();
	}
	for( int i = 0; i < m_AnimEntities.Num(); i++ )
	{
		delete m_AnimEntities[i];
	}
	m_AnimEntities.Clear();
	m_AnimEntityHash.Clear();
	m_AnimBlasPool.Clear();
	m_AnimVertBuf = nullptr;
	m_AnimVertCap = 0;
	m_AnimVertHighWater = 0;
	m_AnimVertBufGen++;
	m_AnimVertFree.Clear();
	m_LastAnimBuildMode = -1;
	for( uint32 s = 0; s < NUM_FRAME_DATA; s++ )
	{
		m_SkinSet[s] = nullptr;
		memset( m_SkinSetKeys[s], 0, sizeof( m_SkinSetKeys[s] ) );
		m_AnimJointBuf[s] = nullptr;	m_AnimJointCap[s] = 0;
		m_SkinJobBuf[s] = nullptr;		m_SkinJobCap[s] = 0;
		m_SkinGroupBuf[s] = nullptr;	m_SkinGroupCap[s] = 0;
		for( int z = 0; z < SSR_RT_ZONE_COUNT; z++ )
		{
			m_ProfileQueries[s][z] = nullptr;
			m_ProfileUsed[s][z] = false;
		}
		m_ProfileFrame[s] = -1000;
	}
	memset( m_ProfileOpen, 0, sizeof( m_ProfileOpen ) );
	m_MissList = nullptr;
	m_MissListCapacity = 0;
	for( int i = 0; i < SSR_RT_RING_SLOTS; i++ )
	{
		m_ClassifySet[i] = nullptr;
		memset( m_ClassifyInputs[i], 0, sizeof( m_ClassifyInputs[i] ) );
		m_Tlas[i] = nullptr;
		m_TlasBuildFlags[i] = nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
		m_TlasCapacity[i] = 0;
		m_TlasBlasEpoch[i] = 0;
		m_TlasAnimEpoch[i] = 0;
		m_TlasInstCache[i].Clear();
		m_TlasBuilt[i] = false;
		m_InstanceBuf[i] = nullptr;		m_InstanceCap[i] = 0;
		m_LightBuf[i] = nullptr;		m_LightCap[i] = 0;
		m_LightCullBuf[i] = nullptr;	m_LightCullCap[i] = 0;
		m_GridAreaBuf[i] = nullptr;		m_GridAreaCap[i] = 0;
		m_DynSurfMapBuf[i] = nullptr;	m_DynSurfMapCap[i] = 0;
		m_DynSurfaceBuf[i] = nullptr;	m_DynSurfaceCap[i] = 0;
		m_DynInterBuf[i] = nullptr;		m_DynInterCap[i] = 0;
		m_DynAlphaBuf[i] = nullptr;		m_DynAlphaCap[i] = 0;
		m_DynStageBuf[i] = nullptr;		m_DynStageCap[i] = 0;
		m_DynDualLayerBuf[i] = nullptr;	m_DynDualLayerCap[i] = 0;
		m_LightAreaBuf[i] = nullptr;	m_LightAreaCap[i] = 0;
		m_InstAreaBuf[i] = nullptr;		m_InstAreaCap[i] = 0;
		for( int f = 0; f < SSR_RT_FOG_SLOTS; f++ )
		{
			m_MissBindingSet[i][f] = nullptr;
			memset( m_MissSetKeys[i][f], 0, sizeof( m_MissSetKeys[i][f] ) );
			m_MissSetPreSkinGen[i][f] = 0;
			m_MissSetStamp[i][f] = 0;
		}
		m_TableTex[i].Clear();
		m_RetiredAnimSpans[i].Clear();
		m_PendingPoolBlas[i].Clear();
		RetireRetiredSlot( i );
	}
	m_FrameInstances.Clear();
	m_FrameInstanceData.Clear();
	m_FrameSkinJobs.Clear();
	m_FrameSkinGroups.Clear();
}

void SsrRtPass::DrainBuiltKeys( idList<ssrRtBuiltKey_t, TAG_RENDER>& out )
{
	if( m_BuiltKeys.Num() == 0 )
	{
		return;
	}
	for( int i = 0; i < m_BuiltKeys.Num(); i++ )
	{
		out.Append( m_BuiltKeys[i] );
	}
	m_BuiltKeys.SetNum( 0 );
}

int SsrRtPass::FindCachedModel( uint64 modelId, uint32 geomGen, const idMaterial* customShader, const idDeclSkin* customSkin ) const
{
	const int hash = SsrRtHashModelKey( modelId, geomGen, customShader, customSkin );
	for( int idx = m_ModelHash.First( hash ); idx >= 0; idx = m_ModelHash.Next( idx ) )
	{
		const rtModelEntry_t* e = m_ModelCache[idx];
		if( e->modelId == modelId && e->geomGen == geomGen && e->customShader == customShader && e->customSkin == customSkin )
		{
			return idx;
		}
	}
	return -1;
}

uint32 SsrRtPass::RegisterImage( idImage* image, idImage* fallback, nvrhi::ICommandList* commandList, bool strictFallback )
{
	if( image == NULL )
	{
		image = fallback;
	}
	if( image == NULL )
	{
		return strictFallback ? SSR_RT_NO_INDEX : 0u;
	}

	auto findExisting = [&]( idImage* img ) -> int
	{
		const int hash = SsrRtHashImagePtr( img );
		for( int i = m_ImageHash.First( hash ); i >= 0; i = m_ImageHash.Next( i ) )
		{
			if( m_Images[i] == img )
			{
				return i;
			}
		}
		return -1;
	};

	auto ensureValid = [&]( idImage* img ) -> bool
	{
		if( img == NULL )
		{
			return false;
		}
		if( !img->IsLoaded() )
		{
			img->ActuallyLoadImage( true, commandList );
		}
		const idImageOpts& opts = img->GetOpts();
		if( !img->IsLoaded() || img->GetTextureHandle() == NULL || opts.textureType != DTT_2D || opts.isRenderTarget || opts.samples > 1 )
		{
			return false;
		}
		if( opts.isUAV )
		{
			m_FrameUavTexes.AddUnique( img->GetTextureHandle().Get() );
		}
		return true;
	};

	auto capFallbackSlot = [&]() -> uint32
	{
		if( fallback == globalImages->defaultRmaoImage && m_Images.Num() > 4 && m_Images[4] == globalImages->defaultRmaoImage )
		{
			return 4u;
		}
		return 0u;
	};

	if( !ensureValid( image ) )
	{
		if( image == fallback || fallback == NULL || !ensureValid( fallback ) )
		{
			if( strictFallback )
			{
				return SSR_RT_NO_INDEX;
			}
			image = globalImages->whiteImage;
			if( !ensureValid( image ) )
			{
				return capFallbackSlot();
			}
		}
		else
		{
			image = fallback;
		}
	}

	const int existing = findExisting( image );
	if( existing >= 0 )
	{
		return ( uint32 )existing;
	}
	if( ( uint32 )m_Images.Num() >= m_MaxBindless )
	{
		static bool warnedBindlessCap = false;
		if( !warnedBindlessCap )
		{
			warnedBindlessCap = true;
			common->Warning( "SsrRtPass: bindless image table reached capacity (%u); excess images skipped", m_MaxBindless );
		}
		return strictFallback ? SSR_RT_NO_INDEX : capFallbackSlot();
	}
	const int slotIdx = m_Images.Append( image );
	m_ImageHash.Add( SsrRtHashImagePtr( image ), slotIdx );
	return ( uint32 )slotIdx;
}

int SsrRtPass::RegisterCube( idImage* image, nvrhi::ICommandList* commandList )
{
	if( image == NULL )
	{
		return -1;
	}
	const int idx = m_SkyCubes.FindIndex( image );
	if( idx >= 0 )
	{
		return idx;
	}
	if( m_SkyCubes.Num() >= SSR_RT_CUBE_SLOTS )
	{
		return -1;
	}
	if( !image->IsLoaded() )
	{
		image->ActuallyLoadImage( true, commandList );
	}
	const idImageOpts& opts = image->GetOpts();
	if( !image->IsLoaded() || image->GetTextureHandle() == NULL || opts.textureType != DTT_CUBIC || opts.isRenderTarget || image->GetTextureHandle()->getDesc().dimension != nvrhi::TextureDimension::TextureCube )
	{
		return -1;
	}
	return m_SkyCubes.Append( image );
}

static void SsrRtImageDimMip( idImage* img, float& outMaxDim, float& outMaxMip )
{
	if( img != NULL && img->GetTextureHandle() != NULL )
	{
		const nvrhi::TextureDesc& td = img->GetTextureHandle()->getDesc();
		outMaxDim = ( float )Max( 1u, Max( td.width, td.height ) );
		outMaxMip = ( float )Max( 0, ( int )td.mipLevels - 1 );
		return;
	}
	const idVec2i res = ( img != NULL ) ? img->GetUploadResolution() : idVec2i( 1, 1 );
	outMaxDim = ( float )Max( 1, Max( res.x, res.y ) );
	outMaxMip = 0.0f;
}

void SsrRtFillInter(
	const ssrRtInterEval_t& isrc,
	uint32 bumpIdx,
	uint32 diffIdx,
	uint32 specIdx,
	idImage* liveBumpImage,
	idImage* liveDiffImage,
	rtInter_t& idst )
{
	memset( &idst, 0, sizeof( idst ) );
	idst.images[0] = bumpIdx;
	idst.images[1] = diffIdx;
	idst.images[2] = specIdx;
	idst.images[3] = isrc.isSsr ? SSR_RT_INTER_SSR : 0u;
	idst.images[3] |= isrc.interFlags;	// WP-BC7-SLOTS: SSR_RT_INTER_SCALAR_METALLIC + 8-bit metal in bits 8..15
	// liveDiffImage is the table's entry ( RegisterImage loaded it or took the fallback ), so GetOpts().format / colorFormat is valid
	if( liveDiffImage != NULL && ( R_IsHardwareSrgbFormat( liveDiffImage->GetOpts().format ) || liveDiffImage->GetOpts().colorFormat != CFM_YCOCG_DXT5 ) )
	{
		idst.images[3] |= SSR_RT_INTER_DIFFUSE_BC7;
	}
	float diffMaxDim = 512.0f, diffMaxMip = 0.0f;
	float bumpMaxDim = 512.0f, bumpMaxMip = 0.0f;
	SsrRtImageDimMip( liveDiffImage, diffMaxDim, diffMaxMip );
	SsrRtImageDimMip( liveBumpImage, bumpMaxDim, bumpMaxMip );
	idst.vertexColor.Set( isrc.vertexColor.x, isrc.vertexColor.y, diffMaxDim, bumpMaxDim );
	idst.bumpS = isrc.bumpS;
	idst.bumpT = isrc.bumpT;
	idst.diffuseS = isrc.diffuseS;
	idst.diffuseT = isrc.diffuseT;
	idst.specularS = isrc.specularS;
	idst.specularT = isrc.specularT;
	idst.diffuseColor.Set( isrc.diffuseColor.x, isrc.diffuseColor.y, isrc.diffuseColor.z, diffMaxMip );
	idst.specularColor.Set( isrc.specularColor.x, isrc.specularColor.y, isrc.specularColor.z, bumpMaxMip );
}

void SsrRtFillDualLayer(
	const ssrRtDualLayerEval_t& dl,
	uint32 bumpBIdx,
	uint32 diffBIdx,
	uint32 specBIdx,
	idImage* bumpBImg,
	idImage* diffBImg,
	const idImage* specBImg,
	const idImage* specAImg,
	rtDualLayer_t& ddst )
{
	memset( &ddst, 0, sizeof( ddst ) );
	ddst.images[0] = bumpBIdx;
	ddst.images[1] = diffBIdx;
	ddst.images[2] = specBIdx;
	uint32 dlFlags = 0u;
	if( dl.blendFromRed )
	{
		dlFlags |= 4u;
	}
	if( specBImg != NULL && specBImg->GetUsage() == TD_SPECULAR_PBR_RMAOD )
	{
		dlFlags |= 1u;
	}
	// diffBImg is the table's entry ( RegisterImage loaded it or took the fallback ): BC7_SRGB vs YCoCg-DXT5 vs plain RGBA sRGB
	if( diffBImg != NULL && R_IsHardwareSrgbFormat( diffBImg->GetOpts().format ) )
	{
		dlFlags |= 64u;
	}
	else if( diffBImg != NULL && diffBImg->GetOpts().colorFormat == CFM_YCOCG_DXT5 )
	{
		dlFlags |= 32u;
	}
	if( specAImg != NULL && specAImg->GetUsage() == TD_SPECULAR_PBR_RMAOD )
	{
		dlFlags |= 16u;
	}
	float diffMaxDim = 512.0f, diffMaxMip = 0.0f;
	float bumpMaxDim = 512.0f, bumpMaxMip = 0.0f;
	SsrRtImageDimMip( diffBImg, diffMaxDim, diffMaxMip );
	SsrRtImageDimMip( bumpBImg, bumpMaxDim, bumpMaxMip );
	const uint32 diffLog2 = ( uint32 )idMath::ClampInt( 0, 15, idMath::Ftoi( idMath::Log( Max( diffMaxDim, 1.0f ) ) * 1.44269504f + 0.5f ) );
	const uint32 diffMip = ( uint32 )idMath::ClampInt( 0, 15, idMath::Ftoi( diffMaxMip + 0.5f ) );
	const uint32 bumpLog2 = ( uint32 )idMath::ClampInt( 0, 15, idMath::Ftoi( idMath::Log( Max( bumpMaxDim, 1.0f ) ) * 1.44269504f + 0.5f ) );
	const uint32 bumpMip = ( uint32 )idMath::ClampInt( 0, 15, idMath::Ftoi( bumpMaxMip + 0.5f ) );
	ddst.images[3] = dlFlags | ( diffLog2 << 8u ) | ( diffMip << 12u ) | ( bumpLog2 << 16u ) | ( bumpMip << 20u );
	ddst.bumpS = dl.bumpS;
	ddst.bumpT = dl.bumpT;
	ddst.diffuseS = dl.diffuseS;
	ddst.diffuseT = dl.diffuseT;
	ddst.diffuseColor.Set( dl.diffuseColor.x, dl.diffuseColor.y, dl.diffuseColor.z, dl.heightSharpness );
	ddst.specularColor.Set( dl.specularColor.x, dl.specularColor.y, dl.specularColor.z, dl.heightBias );
}

SsrRtPass::rtModelEntry_t* SsrRtPass::BuildModelFromPayload( const ssrRtModelPayload_t& payload, nvrhi::ICommandList* commandList, int retireSlot )
{
	rtModelEntry_t* entry = new rtModelEntry_t();
	entry->modelId = payload.modelId;
	entry->geomGen = payload.geomGen;
	entry->customShader = payload.customShader;
	entry->customSkin = payload.customSkin;
	entry->firstSurface = ( uint32 )m_Surfaces.Num();
	entry->numSurfaces = ( uint32 )payload.surfaces.Num();
	entry->poolInters = 0u;
	entry->poolAlphas = 0u;
	entry->poolStages = 0u;
	entry->poolDualLayers = 0u;
	entry->totalAnimVerts = 0u;
	entry->singleSurfAmbientCache = payload.singleSurfAmbientCache;
	entry->isAnimated = payload.isAnimated;
	entry->hasAnyGeometry = false;
	for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
	{
		entry->buckets[b].firstTriangle = 0u;
		entry->buckets[b].firstVertex = 0u;
		entry->buckets[b].animLocalVertOffset = 0u;
		entry->buckets[b].vertCount = 0u;
		entry->buckets[b].triCount = 0u;
		entry->buckets[b].valid = false;
		entry->buckets[b].localBounds = payload.buckets[b].localBounds;
		entry->buckets[b].localSurfaces = payload.buckets[b].localSurfaces;
		entry->buckets[b].twoSided = payload.buckets[b].twoSided;
		entry->buckets[b].isAlpha = payload.buckets[b].isAlpha;
		entry->buckets[b].drawn = payload.buckets[b].drawn;
		entry->buckets[b].caster = payload.buckets[b].caster;
		entry->buckets[b].isDecal = payload.buckets[b].isDecal;
	}

	const uint32 interStart = ( uint32 )m_Inters.Num();
	const uint32 alphaStart = ( uint32 )m_Alphas.Num();
	const uint32 stageStart = ( uint32 )m_Stages.Num();
	const uint32 dualStart = ( uint32 )m_DualLayers.Num();

	// Convert static surface definitions into GPU pool records (dynamic surfaces keep empty zeroed placeholders)
	const float noDecalRough = -1.0f;
	uint32 noDecalRoughBits = 0u;
	memcpy( &noDecalRoughBits, &noDecalRough, sizeof( float ) );
	const int baseSurf = m_Surfaces.Num();
	SsrRtReserve( m_Surfaces, baseSurf + payload.surfaces.Num() );
	for( int s = 0; s < payload.surfaces.Num(); s++ )
	{
		const ssrRtSurfaceEval_t& src = payload.surfaces[s];
		rtSurface_t& dst = m_Surfaces[baseSurf + s];
		memset( &dst, 0, sizeof( dst ) );
		dst.info[2] = SSR_RT_NO_INDEX;
		dst.extra[2] = SSR_RT_NO_INDEX;
		dst.extra[3] = noDecalRoughBits;
		if( src.isDynamic )
		{
			continue;
		}

		uint32 alphaIdx = SSR_RT_NO_INDEX;
		if( src.hasAlpha )
		{
			rtAlpha_t a;
			memset( &a, 0, sizeof( a ) );
			a.image[0] = RegisterImage( src.alpha.image, globalImages->whiteImage, commandList, false );
			a.image[1] = src.alpha.samplerCode;
			a.s = src.alpha.s;
			a.t = src.alpha.t;
			const idVec2i res = m_Images[a.image[0]]->GetUploadResolution();
			const float maxDim = ( src.alpha.parms.z > 0.0f ) ? src.alpha.parms.z : ( float )Max( 1, Max( res.x, res.y ) );
			a.parms.Set( src.alpha.parms.x, src.alpha.parms.y, maxDim, 0.0f );
			const int oldA = m_Alphas.Num();
			SsrRtReserve( m_Alphas, oldA + 1 );
			m_Alphas[oldA] = a;
			alphaIdx = ( uint32 )oldA;
		}

		const uint32 firstInter = ( uint32 )m_Inters.Num();
		for( uint32 ii = 0; ii < src.numInter; ii++ )
		{
			const ssrRtInterEval_t& isrc = payload.inters[( int )( src.firstInter + ii )];
			const uint32 bumpIdx = RegisterImage( isrc.bump, globalImages->flatNormalMap, commandList, false );
			const uint32 diffIdx = RegisterImage( isrc.diffuse, globalImages->blackDiffuseImage, commandList, false );
			const uint32 specIdx = RegisterImage( isrc.specular, globalImages->defaultRmaoImage, commandList, false );
			rtInter_t idst;
			SsrRtFillInter( isrc, bumpIdx, diffIdx, specIdx, m_Images[bumpIdx], m_Images[diffIdx], idst );
			const int oldI = m_Inters.Num();
			SsrRtReserve( m_Inters, oldI + 1 );
			m_Inters[oldI] = idst;
		}
		const uint32 numInter = ( uint32 )m_Inters.Num() - firstInter;

		uint32 dualLayerIdx = SSR_RT_NO_INDEX;
		if( src.hasDualLayer )
		{
			const uint32 bumpBIdx = RegisterImage( src.dualLayer.bump, globalImages->flatNormalMap, commandList, false );
			const uint32 diffBIdx = RegisterImage( src.dualLayer.diffuse, globalImages->whiteImage, commandList, false );
			const uint32 specBIdx = RegisterImage( src.dualLayer.specular, globalImages->defaultRmaoImage, commandList, false );
			const idImage* specAImg = ( numInter > 0u ) ? m_Images[m_Inters[( int )firstInter].images[2]] : NULL;
			rtDualLayer_t ddst;
			SsrRtFillDualLayer( src.dualLayer, bumpBIdx, diffBIdx, specBIdx, m_Images[bumpBIdx], m_Images[diffBIdx], m_Images[specBIdx], specAImg, ddst );
			const int oldD = m_DualLayers.Num();
			SsrRtReserve( m_DualLayers, oldD + 1 );
			m_DualLayers[oldD] = ddst;
			dualLayerIdx = ( uint32 )oldD;
		}

		const uint32 firstStage = ( uint32 )m_Stages.Num();
		uint32 extraSurfFlags = 0u;
		for( uint32 si = 0; si < src.numStages; si++ )
		{
			const ssrRtStageEval_t& ssrc = payload.stages[( int )( src.firstStage + si )];
			rtStage_t sdst;
			memset( &sdst, 0, sizeof( sdst ) );
			if( ( ssrc.flags & SSR_RT_STAGE_CUBE ) != 0u )
			{
				const int cubeSlot = RegisterCube( ssrc.image, commandList );
				if( cubeSlot < 0 )
				{
					continue;
				}
				extraSurfFlags |= SSR_RT_SURF_SKY;
				sdst.image[0] = ( uint32 )cubeSlot;
				sdst.image[1] = ssrc.blendWord | SSR_RT_STAGE_CUBE;
				sdst.image[2] = ssrc.samplerCode;
				sdst.image[3] = ( uint32 )Max( 1, ssrc.image->GetUploadResolution().x );
				sdst.s = ssrc.s;
				sdst.t = ssrc.t;
				sdst.color = ssrc.color;
				sdst.vertexColor = ssrc.vertexColor;
				sdst.cube = ssrc.cube;
			}
			else
			{
				const uint32 texIdx = RegisterImage( ssrc.image, globalImages->whiteImage, commandList, true );
				if( texIdx == SSR_RT_NO_INDEX )
				{
					continue;
				}
				sdst.image[0] = texIdx;
				sdst.image[2] = ssrc.samplerCode;
				const idVec2i res = m_Images[texIdx]->GetUploadResolution();
				sdst.image[3] = ( uint32 )Max( 1, Max( res.x, res.y ) );
				if( ( ssrc.flags & SSR_RT_STAGE_EMISSIVE ) != 0u )
				{
					uint32 specIdx = 0u;
					uint32 maskMode = EMISSIVE_MASK_NONE;
					float maskStrength = 0.0f;
					if( ssrc.specImage != NULL && ssrc.maskMode != EMISSIVE_MASK_NONE && ssrc.maskStrength > 0.0f )
					{
						const uint32 regSpec = RegisterImage( ssrc.specImage, globalImages->whiteImage, commandList, true );
						if( regSpec != SSR_RT_NO_INDEX && m_Images[regSpec] == ssrc.specImage )
						{
							specIdx = regSpec;
							maskMode = ssrc.maskMode;
							maskStrength = ssrc.maskStrength;
						}
					}
					const uint32 specMeta = ( maskMode & 0xFu ) | ( sdst.image[2] << 4 );
					sdst.image[1] = ssrc.blendWord | SSR_RT_STAGE_EMISSIVE;
					sdst.cube.x = ssrc.emissiveScale;
					sdst.cube.y = maskStrength;
					memcpy( &sdst.cube.z, &specIdx, sizeof( specIdx ) );
					memcpy( &sdst.cube.w, &specMeta, sizeof( specMeta ) );
				}
				else
				{
					sdst.image[1] = ssrc.blendWord;
				}
				sdst.s = ssrc.s;
				sdst.t = ssrc.t;
				sdst.color = ssrc.color;
				sdst.vertexColor = ssrc.vertexColor;
			}
			const int oldS = m_Stages.Num();
			SsrRtReserve( m_Stages, oldS + 1 );
			m_Stages[oldS] = sdst;
		}
		const uint32 numStages = ( uint32 )m_Stages.Num() - firstStage;

		dst.info[0] = firstInter;
		dst.info[1] = ( numInter & 0xFFFFu ) | src.flags | extraSurfFlags;
		dst.info[2] = alphaIdx;
		dst.info[3] = firstStage;
		dst.extra[0] = numStages;
		dst.extra[1] = src.spectrum;
		dst.extra[2] = dualLayerIdx;
		memcpy( &dst.extra[3], &src.decalRoughness, sizeof( float ) );
	}

	entry->poolInters = ( uint32 )m_Inters.Num() - interStart;
	entry->poolAlphas = ( uint32 )m_Alphas.Num() - alphaStart;
	entry->poolStages = ( uint32 )m_Stages.Num() - stageStart;
	entry->poolDualLayers = ( uint32 )m_DualLayers.Num() - dualStart;

	for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
	{
		const ssrRtBucketBuild_t& bb = payload.buckets[b];
		if( bb.tris.Num() == 0 )
		{
			continue;
		}
		rtModelBucket_t& dst = entry->buckets[b];
		if( payload.isAnimated )
		{
			if( bb.skinVerts.Num() == 0 )
			{
				continue;
			}
			dst.firstVertex = ( uint32 )m_SkinSrcVerts.Num();
			dst.firstTriangle = ( uint32 )m_Tris.Num();
			dst.vertCount = ( uint32 )bb.skinVerts.Num();
			dst.triCount = ( uint32 )bb.tris.Num();
			dst.animLocalVertOffset = entry->totalAnimVerts;
			entry->totalAnimVerts += dst.vertCount;

			const int oldSV = m_SkinSrcVerts.Num();
			SsrRtReserve( m_SkinSrcVerts, oldSV + bb.skinVerts.Num() );
			memcpy( m_SkinSrcVerts.Ptr() + oldSV, bb.skinVerts.Ptr(), ( size_t )bb.skinVerts.Num() * sizeof( rtSkinVert_t ) );
			m_SkinSrcDirty = true;

			const int oldTV = m_TriVerts.Num();
			SsrRtReserve( m_TriVerts, oldTV + bb.triVerts.Num() );
			memcpy( m_TriVerts.Ptr() + oldTV, bb.triVerts.Ptr(), ( size_t )bb.triVerts.Num() * sizeof( uint32 ) );

			const int oldT = m_Tris.Num();
			SsrRtReserve( m_Tris, oldT + bb.tris.Num() );
			memcpy( m_Tris.Ptr() + oldT, bb.tris.Ptr(), ( size_t )bb.tris.Num() * sizeof( idVec4 ) );

			nvrhi::BufferDesc ibd;
			ibd.byteSize = Max( ( uint64 )bb.indexes.Num() * sizeof( uint32 ), ( uint64 )64 );
			ibd.debugName = "SsrRt/AnimBlasIndexes";
			ibd.isAccelStructBuildInput = true;
			ibd.initialState = nvrhi::ResourceStates::AccelStructBuildInput;
			ibd.keepInitialState = true;
			dst.blasIndexBuf = m_Device->createBuffer( ibd );
			if( !dst.blasIndexBuf )
			{
				continue;
			}
			commandList->writeBuffer( dst.blasIndexBuf, bb.indexes.Ptr(), ( size_t )bb.indexes.Num() * sizeof( uint32 ) );

			dst.valid = true;
			entry->hasAnyGeometry = true;
			continue;
		}

		dst.firstVertex = ( uint32 )m_Verts.Num();
		dst.firstTriangle = ( uint32 )m_Tris.Num();
		dst.vertCount = ( uint32 )bb.verts.Num();
		dst.triCount = ( uint32 )bb.tris.Num();

		const int oldV = m_Verts.Num();
		SsrRtReserve( m_Verts, oldV + bb.verts.Num() );
		memcpy( m_Verts.Ptr() + oldV, bb.verts.Ptr(), ( size_t )bb.verts.Num() * sizeof( rtVertex_t ) );

		const int oldTV = m_TriVerts.Num();
		SsrRtReserve( m_TriVerts, oldTV + bb.triVerts.Num() );
		memcpy( m_TriVerts.Ptr() + oldTV, bb.triVerts.Ptr(), ( size_t )bb.triVerts.Num() * sizeof( uint32 ) );

		const int oldT = m_Tris.Num();
		SsrRtReserve( m_Tris, oldT + bb.tris.Num() );
		memcpy( m_Tris.Ptr() + oldT, bb.tris.Ptr(), ( size_t )bb.tris.Num() * sizeof( idVec4 ) );

		nvrhi::BufferDesc vbd;
		vbd.byteSize = Max( ( uint64 )bb.posVerts.Num() * sizeof( idVec3 ), ( uint64 )64 );
		vbd.debugName = "SsrRt/BlasVerts";
		vbd.isAccelStructBuildInput = true;
		vbd.initialState = nvrhi::ResourceStates::AccelStructBuildInput;
		vbd.keepInitialState = true;
		nvrhi::BufferHandle tempVertBuf = m_Device->createBuffer( vbd );

		nvrhi::BufferDesc ibd;
		ibd.byteSize = Max( ( uint64 )bb.indexes.Num() * sizeof( uint32 ), ( uint64 )64 );
		ibd.debugName = "SsrRt/BlasIndexes";
		ibd.isAccelStructBuildInput = true;
		ibd.initialState = nvrhi::ResourceStates::AccelStructBuildInput;
		ibd.keepInitialState = true;
		nvrhi::BufferHandle tempIndexBuf = m_Device->createBuffer( ibd );

		if( !tempVertBuf || !tempIndexBuf )
		{
			continue;
		}

		commandList->writeBuffer( tempVertBuf, bb.posVerts.Ptr(), ( size_t )bb.posVerts.Num() * sizeof( idVec3 ) );
		commandList->writeBuffer( tempIndexBuf, bb.indexes.Ptr(), ( size_t )bb.indexes.Num() * sizeof( uint32 ) );

		nvrhi::rt::GeometryTriangles triangles;
		triangles.setVertexBuffer( tempVertBuf ).setVertexOffset( 0 ).setVertexFormat( nvrhi::Format::RGB32_FLOAT )
		.setVertexStride( sizeof( idVec3 ) ).setVertexCount( bb.posVerts.Num() )
		.setIndexBuffer( tempIndexBuf ).setIndexOffset( 0 ).setIndexFormat( nvrhi::Format::R32_UINT ).setIndexCount( bb.indexes.Num() );

		nvrhi::rt::GeometryDesc geom;
		geom.setTriangles( triangles );
		geom.setFlags( ( dst.isAlpha || dst.isDecal ) ? nvrhi::rt::GeometryFlags::NoDuplicateAnyHitInvocation : nvrhi::rt::GeometryFlags::Opaque );

		nvrhi::rt::AccelStructDesc blasDesc;
		blasDesc.setDebugName( "SsrRt/BLAS" );
		blasDesc.addBottomLevelGeometry( geom );
		blasDesc.setBuildFlags( nvrhi::rt::AccelStructBuildFlags::PreferFastTrace );
		dst.blas = m_Device->createAccelStruct( blasDesc );
		if( !dst.blas )
		{
			RetireBuffer( retireSlot, tempVertBuf );
			RetireBuffer( retireSlot, tempIndexBuf );
			continue;
		}
		commandList->buildBottomLevelAccelStruct( dst.blas, &geom, 1, nvrhi::rt::AccelStructBuildFlags::PreferFastTrace );
		// Static BLAS is self-contained after GPU build completes; retire build inputs into the frame ring to release VRAM and VkDeviceMemory allocations
		RetireBuffer( retireSlot, tempVertBuf );
		RetireBuffer( retireSlot, tempIndexBuf );

		dst.valid = true;
		entry->hasAnyGeometry = true;
		m_BlasEpoch++;
	}

	m_TotalPoolBytes = ( uint64 )m_Verts.Num() * sizeof( rtVertex_t ) +
					   ( uint64 )m_SkinSrcVerts.Num() * sizeof( rtSkinVert_t ) +
					   ( uint64 )m_TriVerts.Num() * sizeof( uint32 ) +
					   ( uint64 )m_Tris.Num() * sizeof( idVec4 ) +
					   ( uint64 )m_Surfaces.Num() * sizeof( rtSurface_t ) +
					   ( uint64 )m_Inters.Num() * sizeof( rtInter_t ) +
					   ( uint64 )m_Alphas.Num() * sizeof( rtAlpha_t ) +
					   ( uint64 )m_Stages.Num() * sizeof( rtStage_t ) +
					   ( uint64 )m_DualLayers.Num() * sizeof( rtDualLayer_t );

	const int idx = m_ModelCache.Append( entry );
	m_ModelHash.Add( SsrRtHashModelKey( entry->modelId, entry->geomGen, entry->customShader, entry->customSkin ), idx );

	ssrRtBuiltKey_t built;
	built.modelId = entry->modelId;
	built.geomGen = entry->geomGen;
	built.customShader = entry->customShader;
	built.customSkin = entry->customSkin;
	m_BuiltKeys.Append( built );

	return entry;
}

bool SsrRtPass::UploadScenePools( nvrhi::ICommandList* commandList )
{
	auto syncPool = [&]( auto& list, nvrhi::BufferHandle& buf, uint32& cap, uint32& uploaded, uint32 stride, const char* name ) -> bool
	{
		const uint32 count = ( uint32 )list.Num();
		const uint32 allocCount = Max( 1u, count );
		if( !buf || allocCount > cap )
		{
			cap = Max( allocCount, Max( cap * 2u, 64u ) );
			buf = RtCreateStructBuffer( m_Device, name, cap, stride );
			if( !buf )
			{
				return false;
			}
			uploaded = 0u;
		}
		if( count > uploaded )
		{
			const uint32 delta = count - uploaded;
			commandList->writeBuffer( buf, list.Ptr() + uploaded, ( size_t )delta * stride, ( uint64 )uploaded * stride );
			uploaded = count;
		}
		return true;
	};

	if( !syncPool( m_Verts, m_VertBuf, m_VertCap, m_VertUploaded, sizeof( rtVertex_t ), "SsrRt/Verts" ) ) return false;
	// G-2: defer m_SkinSrcBuf GPU allocation/upload until ProcessAnimatedEntities actually queues a fallback skin job
	if( ( uint32 )m_SkinSrcVerts.Num() > m_SkinSrcUploaded )
	{
		m_SkinSrcDirty = true;
	}
	if( !syncPool( m_TriVerts, m_TriVertBuf, m_TriVertCap, m_TriVertUploaded, sizeof( uint32 ), "SsrRt/TriVerts" ) ) return false;
	if( !syncPool( m_Tris, m_TriBuf, m_TriCap, m_TriUploaded, sizeof( idVec4 ), "SsrRt/Tris" ) ) return false;
	if( !syncPool( m_Surfaces, m_SurfaceBuf, m_SurfaceCap, m_SurfaceUploaded, sizeof( rtSurface_t ), "SsrRt/Surfaces" ) ) return false;
	if( !syncPool( m_Inters, m_InterBuf, m_InterCap, m_InterUploaded, sizeof( rtInter_t ), "SsrRt/Inters" ) ) return false;
	if( !syncPool( m_Alphas, m_AlphaBuf, m_AlphaCap, m_AlphaUploaded, sizeof( rtAlpha_t ), "SsrRt/Alphas" ) ) return false;
	if( !syncPool( m_Stages, m_StageBuf, m_StageCap, m_StageUploaded, sizeof( rtStage_t ), "SsrRt/Stages" ) ) return false;
	if( !syncPool( m_DualLayers, m_DualLayerBuf, m_DualLayerCap, m_DualLayerUploaded, sizeof( rtDualLayer_t ), "SsrRt/DualLayers" ) ) return false;
	return true;
}

bool SsrRtPass::EnsureSkinSrcUploaded( nvrhi::ICommandList* commandList, int slot )
{
	const uint32 count = ( uint32 )m_SkinSrcVerts.Num();
	if( count == 0u || commandList == nullptr || m_Device == nullptr )
	{
		return false;
	}
	if( !m_SkinSrcBuf || count > m_SkinSrcCap )
	{
		RetireBuffer( slot, m_SkinSrcBuf );
		m_SkinSrcCap = Max( count, Max( m_SkinSrcCap * 2u, 64u ) );
		m_SkinSrcBuf = RtCreateStructBuffer( m_Device, "SsrRt/SkinSrcVerts", m_SkinSrcCap, sizeof( rtSkinVert_t ) );
		if( !m_SkinSrcBuf )
		{
			m_SkinSrcCap = 0u;
			m_SkinSrcUploaded = 0u;
			m_SkinSrcDirty = true;
			return false;
		}
		m_SkinSrcUploaded = 0u;
		m_SkinSrcDirty = true;
	}
	if( m_SkinSrcDirty || count > m_SkinSrcUploaded )
	{
		if( count > m_SkinSrcUploaded )
		{
			const uint32 delta = count - m_SkinSrcUploaded;
			commandList->writeBuffer( m_SkinSrcBuf, m_SkinSrcVerts.Ptr() + m_SkinSrcUploaded, ( size_t )delta * sizeof( rtSkinVert_t ), ( uint64 )m_SkinSrcUploaded * sizeof( rtSkinVert_t ) );
			m_SkinSrcUploaded = count;
		}
		m_SkinSrcDirty = false;
	}
	return ( m_SkinSrcBuf != nullptr );
}

void SsrRtPass::ProcessAnimatedEntities( nvrhi::ICommandList* commandList, const ssrRtView_t* rtView, int frameIndex, int baseSlot, int slot, bool firstExecInFrame )
{
	if( !firstExecInFrame )
	{
		for( int i = 0; i < rtView->numInstances; i++ )
		{
			const ssrRtInstSnapshot_t& src = rtView->instances[i];
			if( !src.isAnimated )
			{
				continue;
			}
			rtAnimEntity_t* animEnt = FindAnimEntity( src.entityUniqueId );
			if( animEnt != NULL &&
				animEnt->modelId == src.modelId && animEnt->geomGen == src.geomGen &&
				animEnt->customShader == src.customShader && animEnt->customSkin == src.customSkin )
			{
				animEnt->lastUsedFrame = frameIndex;
			}
		}
		return;
	}

	const int curBuildMode = idMath::ClampInt( 0, 2, r_ssrRtAnimBuildMode.GetInteger() );
	if( m_LastAnimBuildMode >= 0 && curBuildMode != m_LastAnimBuildMode )
	{
		for( int i = 0; i < m_AnimBlasPool.Num(); i++ )
		{
			RetireAccelStruct( slot, m_AnimBlasPool[i].blas );
		}
		m_AnimBlasPool.Clear();
		for( int i = 0; i < m_AnimEntities.Num(); i++ )
		{
			rtAnimEntity_t* e = m_AnimEntities[i];
			for( int bi = 0; bi < e->buckets.Num(); bi++ )
			{
				rtAnimEntityBucket_t& ab = e->buckets[bi];
				for( uint32 k = 0; k < NUM_FRAME_DATA; k++ )
				{
					RetireAccelStruct( slot, ab.blas[k] );
					ab.blas[k] = AcquireAnimBlas( ab.triCount, ab.vertCount, curBuildMode, ab.isAlpha, ab.capTris, ab.capVerts );
					ab.blasBuilt[k] = false;
					ab.blasPreSkinned[k] = false;
					ab.refitCount[k] = 0u;
				}
			}
			e->buildMode = curBuildMode;
			e->forceRebuild = true;
		}
	}
	m_LastAnimBuildMode = curBuildMode;

	// Reclaim animated entities idle beyond NUM_FRAME_DATA frames back into free-list & BLAS pool
	bool anyEvicted = false;
	for( int i = m_AnimEntities.Num() - 1; i >= 0; i-- )
	{
		rtAnimEntity_t* e = m_AnimEntities[i];
		if( frameIndex - e->lastUsedFrame > ( int )NUM_FRAME_DATA )
		{
			RetireAnimEntity( slot, e, true );
			const int lastIdx = m_AnimEntities.Num() - 1;
			if( i != lastIdx )
			{
				m_AnimEntities[i] = m_AnimEntities[lastIdx];
			}
			m_AnimEntities.SetNum( lastIdx );
			delete e;
			anyEvicted = true;
		}
	}
	if( anyEvicted )
	{
		RebuildAnimEntityHash();
	}

	// WP-SK2: check whether unified preSkinPool is active for this frame
	const bool preSkinActive = preSkinManager.IsActive();
	nvrhi::IBuffer* const preSkinPoolBuf = preSkinActive ? preSkinManager.GetPreSkinPoolBuffer() : nullptr;
	const uint64 curPreSkinPoolGen = preSkinManager.GetPreSkinPoolGen();

	auto lookupPreSkinForEntry = [&]( const ssrRtInstSnapshot_t& src, const rtModelEntry_t* entry,
									  uint32& outVertBase, uint32& outVertCount, int& outSlot ) -> bool
	{
		if( preSkinPoolBuf == nullptr || src.entityUniqueId <= 0 || entry->numSurfaces != 1u || entry->singleSurfAmbientCache == 0ull )
		{
			return false;
		}
		int validBuckets = 0;
		int onlyBucket = -1;
		for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
		{
			if( entry->buckets[b].valid )
			{
				validBuckets++;
				onlyBucket = b;
			}
		}
		if( validBuckets != 1 || onlyBucket < 0 ||
			entry->buckets[onlyBucket].animLocalVertOffset != 0u ||
			entry->buckets[onlyBucket].vertCount != entry->totalAnimVerts )
		{
			return false;
		}
		if( !preSkinManager.LookupEntityRtSlot( ( uint64 )( uint32 )src.entityUniqueId, ( uint32 )src.modelId, src.geomGen,
												( vertCacheHandle_t )entry->singleSurfAmbientCache,
												outVertBase, outVertCount, outSlot ) )
		{
			return false;
		}
		return ( outVertCount == entry->totalAnimVerts ) &&
			   ( outVertBase <= RT_VERT_INDEX_MASK ) &&
			   ( ( uint64 )outVertBase + ( uint64 )outVertCount <= ( uint64 )RT_VERT_INDEX_MASK + 1ull );
	};

	// Pass 1: admit/validate animated entities and allocate vertex spans + per-slot BLAS handles
	int newAdmissions = 0;
	const int maxNew = Max( 1, r_ssrRtAnimMaxNewPerFrame.GetInteger() );
	bool anyAnimInView = false;
	for( int i = 0; i < rtView->numInstances; i++ )
	{
		const ssrRtInstSnapshot_t& src = rtView->instances[i];
		if( !src.isAnimated )
		{
			continue;
		}
		anyAnimInView = true;
		const int cacheIdx = FindCachedModel( src.modelId, src.geomGen, src.customShader, src.customSkin );
		if( cacheIdx < 0 )
		{
			continue;
		}
		const rtModelEntry_t* entry = m_ModelCache[cacheIdx];
		if( !entry->isAnimated || !entry->hasAnyGeometry || entry->totalAnimVerts == 0u )
		{
			continue;
		}

		uint32 tmpBase = 0u, tmpCount = 0u;
		int tmpSlot = -1;
		const bool canUsePreSkin = lookupPreSkinForEntry( src, entry, tmpBase, tmpCount, tmpSlot );

		rtAnimEntity_t* animEnt = FindAnimEntity( src.entityUniqueId );
		if( animEnt != NULL &&
			( animEnt->modelId != src.modelId || animEnt->geomGen != src.geomGen ||
			  animEnt->customShader != src.customShader || animEnt->customSkin != src.customSkin ) )
		{
			const int remIdx = m_AnimEntities.FindIndex( animEnt );
			if( remIdx >= 0 )
			{
				const int lastIdx = m_AnimEntities.Num() - 1;
				if( remIdx != lastIdx )
				{
					m_AnimEntities[remIdx] = m_AnimEntities[lastIdx];
				}
				m_AnimEntities.SetNum( lastIdx );
				RebuildAnimEntityHash();
			}
			RetireAnimEntity( slot, animEnt, false );
			delete animEnt;
			animEnt = NULL;
		}

		if( animEnt == NULL )
		{
			if( newAdmissions >= maxNew )
			{
				continue;
			}
			animEnt = new rtAnimEntity_t();
			animEnt->entityUniqueId = src.entityUniqueId;
			animEnt->modelId = src.modelId;
			animEnt->geomGen = src.geomGen;
			animEnt->customShader = src.customShader;
			animEnt->customSkin = src.customSkin;
			animEnt->buildMode = curBuildMode;
			animEnt->totalAnimVerts = entry->totalAnimVerts;
			animEnt->activeSubSlot = -1;
			animEnt->activeUsesPreSkin = false;
			animEnt->preSkinPoolGen = 0;
			animEnt->poseHash = 0ull;
			animEnt->lastUsedFrame = frameIndex;
			animEnt->lastUpdatedFrame = -1;
			animEnt->forceRebuild = true;
			for( uint32 k = 0; k < NUM_FRAME_DATA; k++ )
			{
				animEnt->preSkinVertBase[k] = 0u;
				animEnt->preSkinPoolSlot[k] = -1;
				if( canUsePreSkin )
				{
					animEnt->vertBase[k] = 0u;
					animEnt->hasVertBase[k] = false;
				}
				else
				{
					animEnt->vertBase[k] = AllocAnimVertSpan( entry->totalAnimVerts );
					animEnt->hasVertBase[k] = true;
				}
			}
			for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
			{
				const rtModelBucket_t& mb = entry->buckets[b];
				if( !mb.valid )
				{
					continue;
				}
				rtAnimEntityBucket_t ab;
				ab.bucketIdx = b;
				ab.triCount = mb.triCount;
				ab.vertCount = mb.vertCount;
				ab.isAlpha = mb.isAlpha;
				ab.capTris = 0u;
				ab.capVerts = 0u;
				bool allOk = true;
				for( uint32 k = 0; k < NUM_FRAME_DATA; k++ )
				{
					ab.blasBuilt[k] = false;
					ab.blasPreSkinned[k] = false;
					ab.refitCount[k] = 0u;
					ab.blas[k] = AcquireAnimBlas( mb.triCount, mb.vertCount, curBuildMode, mb.isAlpha, ab.capTris, ab.capVerts );
					if( !ab.blas[k] )
					{
						allOk = false;
					}
				}
				if( allOk )
				{
					animEnt->buckets.Append( ab );
				}
			}
			const int insIdx = m_AnimEntities.Append( animEnt );
			m_AnimEntityHash.Add( SsrRtHashIntKey( animEnt->entityUniqueId ), insIdx );
			newAdmissions++;
		}
		else
		{
			animEnt->lastUsedFrame = frameIndex;
			// Lazily allocate m_AnimVertBuf spans if this entity fell back from preSkinPool (e.g. offscreen or r_skinCompute 0)
			if( !canUsePreSkin )
			{
				for( uint32 k = 0; k < NUM_FRAME_DATA; k++ )
				{
					if( !animEnt->hasVertBase[k] )
					{
						animEnt->vertBase[k] = AllocAnimVertSpan( entry->totalAnimVerts );
						animEnt->hasVertBase[k] = true;
					}
				}
			}
		}
	}

	if( !anyAnimInView && m_AnimEntities.Num() == 0 )
	{
		return;
	}

	if( m_AnimVertHighWater > 0u && ( !m_AnimVertBuf || m_AnimVertHighWater > m_AnimVertCap ) )
	{
		RetireBuffer( slot, m_AnimVertBuf );
		m_AnimVertCap = Max( 65536u, Max( m_AnimVertHighWater, m_AnimVertCap * 2u ) );
		nvrhi::BufferDesc avd;
		avd.byteSize = ( uint64 )m_AnimVertCap * sizeof( rtVertex_t );
		avd.structStride = sizeof( rtVertex_t );
		avd.debugName = "SsrRt/AnimVerts";
		avd.canHaveUAVs = true;
		avd.isAccelStructBuildInput = true;
		avd.initialState = nvrhi::ResourceStates::ShaderResource;
		avd.keepInitialState = true;
		m_AnimVertBuf = m_Device->createBuffer( avd );

		// Keep activeSubSlot so Pass 2 advances cleanly to an idle nextSub (no WAR race with Frame N-1)
		for( int i = 0; i < m_AnimEntities.Num(); i++ )
		{
			rtAnimEntity_t* e = m_AnimEntities[i];
			if( e->activeUsesPreSkin )
			{
				continue;
			}
			e->forceRebuild = true;
			for( int bi = 0; bi < e->buckets.Num(); bi++ )
			{
				for( uint32 k = 0; k < NUM_FRAME_DATA; k++ )
				{
					e->buckets[bi].blasBuilt[k] = false;
					e->buckets[bi].blasPreSkinned[k] = false;
					e->buckets[bi].refitCount[k] = 0u;
				}
			}
		}
	}

	if( !m_AnimVertBuf && preSkinPoolBuf == nullptr )
	{
		return;
	}

	// Pass 2: collect compute skinning jobs & BLAS builds for changed/dirty poses
	struct rtAnimBlasReq_t
	{
		rtAnimEntity_t*		ent;
		int					entBucketIdx;
		int					subSlot;
		nvrhi::IBuffer*		vertexBuf;
		uint32				vertexStride;
		uint32				dstFirstVert;
		uint32				vertCount;
		uint32				triCount;
		nvrhi::IBuffer*		indexBuf;
		bool				isAlpha;
		bool				usePreSkin;
	};
	struct rtAnimPendingUpdate_t
	{
		rtAnimEntity_t*	ent;
		int				nextSub;
		uint64			poseHash;
		bool			usePreSkin;
		uint32			preSkinVertBase;
		int				preSkinPoolSlot;
	};
	idList<rtAnimBlasReq_t, TAG_RENDER> blasReqs;
	idList<rtAnimPendingUpdate_t, TAG_RENDER> pendingUpdates;
	m_FrameAnimJoints.SetNum( 0 );
	m_FrameSkinJobs.SetNum( 0 );
	m_FrameSkinGroups.SetNum( 0 );
	uint32 totalSkinVerts = 0u;

	static constexpr uint32 MAX_SKIN_JOB_VERTS = 65535u * 64u;
	static constexpr uint32 MAX_SKIN_JOBS = 65536u;
	static constexpr uint32 MAX_SKIN_GROUPS = 65535u * 64u;

	const float halfRateDist = r_ssrRtAnimHalfRateDist.GetFloat();
	const float halfRateDistSq = halfRateDist * halfRateDist;

	for( int i = 0; i < rtView->numInstances; i++ )
	{
		const ssrRtInstSnapshot_t& src = rtView->instances[i];
		if( !src.isAnimated )
		{
			continue;
		}
		rtAnimEntity_t* animEnt = FindAnimEntity( src.entityUniqueId );
		if( animEnt == NULL || animEnt->buckets.Num() == 0 )
		{
			continue;
		}
		const int cacheIdx = FindCachedModel( src.modelId, src.geomGen, src.customShader, src.customSkin );
		if( cacheIdx < 0 )
		{
			continue;
		}
		const rtModelEntry_t* entry = m_ModelCache[cacheIdx];
		if( !entry->isAnimated || !entry->hasAnyGeometry )
		{
			continue;
		}

		uint32 poolVertBase = 0u;
		uint32 poolVertCount = 0u;
		int poolSlot = -1;
		const bool usePreSkin = ( animEnt->buckets.Num() == 1 ) &&
								lookupPreSkinForEntry( src, entry, poolVertBase, poolVertCount, poolSlot );

		const bool neverBuilt = ( animEnt->activeSubSlot < 0 );
		const bool modeChanged = !neverBuilt && ( animEnt->activeUsesPreSkin != usePreSkin );
		const bool poolSpanInvalid = usePreSkin && animEnt->activeUsesPreSkin &&
			( animEnt->preSkinPoolGen != curPreSkinPoolGen ||
			  !preSkinManager.IsRtBoundSlotValid( ( uint64 )( uint32 )src.entityUniqueId, ( uint32 )src.modelId, src.geomGen,
												  animEnt->preSkinPoolSlot[animEnt->activeSubSlot],
												  animEnt->preSkinVertBase[animEnt->activeSubSlot],
												  ( vertCacheHandle_t )entry->singleSurfAmbientCache ) );
		const bool poseChanged = ( animEnt->poseHash != src.poseHash );
		const bool halfRateSkip = !neverBuilt && !animEnt->forceRebuild && !modeChanged && !poolSpanInvalid && ( halfRateDist > 0.0f ) &&
			( src.distToEyeSq > halfRateDistSq ) && ( ( ( frameIndex + animEnt->entityUniqueId ) & 1 ) != 0 );
		const bool needsUpdate = neverBuilt || animEnt->forceRebuild || modeChanged || poolSpanInvalid || ( poseChanged && !halfRateSkip );

		if( !needsUpdate )
		{
			// Renew half-rate / stationary RT slot pin so PreSkinManager never overwrites the in-use BLAS slot
			if( usePreSkin && animEnt->activeUsesPreSkin && animEnt->activeSubSlot >= 0 )
			{
				preSkinManager.PinRtBoundSlot( ( uint64 )( uint32 )src.entityUniqueId, ( uint32 )src.modelId, src.geomGen,
											   animEnt->preSkinPoolSlot[animEnt->activeSubSlot] );
			}
			continue;
		}

		const int nextSub = ( animEnt->activeSubSlot < 0 ) ? 0 : ( ( animEnt->activeSubSlot + 1 ) % ( int )NUM_FRAME_DATA );

		if( usePreSkin )
		{
			// WP-SK2 unified path: skip m_SkinSrcBuf / m_AnimVertBuf compute skinning and build/refit BLAS directly from preSkinPool
			for( int bi = 0; bi < animEnt->buckets.Num(); bi++ )
			{
				const rtModelBucket_t& mb = entry->buckets[animEnt->buckets[bi].bucketIdx];
				rtAnimBlasReq_t req;
				req.ent = animEnt;
				req.entBucketIdx = bi;
				req.subSlot = nextSub;
				req.vertexBuf = preSkinPoolBuf;
				req.vertexStride = idPreSkinManager::PRESKIN_VERT_STRIDE;
				req.dstFirstVert = poolVertBase + mb.animLocalVertOffset;
				req.vertCount = mb.vertCount;
				req.triCount = mb.triCount;
				req.indexBuf = mb.blasIndexBuf.Get();
				req.isAlpha = mb.isAlpha;
				req.usePreSkin = true;
				blasReqs.Append( req );
			}

			rtAnimPendingUpdate_t upd;
			upd.ent = animEnt;
			upd.nextSub = nextSub;
			upd.poseHash = src.poseHash;
			upd.usePreSkin = true;
			upd.preSkinVertBase = poolVertBase;
			upd.preSkinPoolSlot = poolSlot;
			pendingUpdates.Append( upd );
			continue;
		}

		if( !m_AnimVertBuf || !animEnt->hasVertBase[nextSub] ||
			src.numJoints == 0u || rtView->animJoints == NULL || ( int )( src.firstJoint + src.numJoints ) > rtView->numAnimJoints )
		{
			continue;
		}

		// Pre-check packed (jobIdx:16 | localGroupIdx:16) and 2D dispatch (64 x <=65535) capacity atomically per entity
		uint32 entNeededJobs = 0u;
		uint32 entNeededGroups = 0u;
		for( int bi = 0; bi < animEnt->buckets.Num(); bi++ )
		{
			const rtModelBucket_t& mb = entry->buckets[animEnt->buckets[bi].bucketIdx];
			uint32 rem = mb.vertCount;
			while( rem > 0u )
			{
				const uint32 chunkVerts = Min( rem, MAX_SKIN_JOB_VERTS );
				entNeededJobs++;
				entNeededGroups += ( chunkVerts + 63u ) / 64u;
				rem -= chunkVerts;
			}
		}
		if( ( uint32 )m_FrameSkinJobs.Num() + entNeededJobs > MAX_SKIN_JOBS ||
			( uint32 )m_FrameSkinGroups.Num() + entNeededGroups > MAX_SKIN_GROUPS )
		{
			continue;
		}

		const uint32 jointFloat4Off = ( uint32 )m_FrameAnimJoints.Num();
		const uint32 jointFloat4Count = src.numJoints * 3u;
		SsrRtReserve( m_FrameAnimJoints, ( int )( jointFloat4Off + jointFloat4Count ) );
		memcpy( m_FrameAnimJoints.Ptr() + jointFloat4Off, rtView->animJoints + src.firstJoint, ( size_t )src.numJoints * sizeof( idJointMat ) );

		for( int bi = 0; bi < animEnt->buckets.Num(); bi++ )
		{
			const rtModelBucket_t& mb = entry->buckets[animEnt->buckets[bi].bucketIdx];
			const uint32 dstFirstVert = animEnt->vertBase[nextSub] + mb.animLocalVertOffset;

			uint32 chunkOffset = 0u;
			while( chunkOffset < mb.vertCount )
			{
				const uint32 chunkVerts = Min( mb.vertCount - chunkOffset, MAX_SKIN_JOB_VERTS );
				const uint32 jobIdx = ( uint32 )m_FrameSkinJobs.Num();
				const uint32 chunkGroups = ( chunkVerts + 63u ) / 64u;

				rtSkinJob_t job;
				job.dispatchStart = totalSkinVerts;
				job.srcFirstVert = mb.firstVertex + chunkOffset;
				job.dstFirstVert = dstFirstVert + chunkOffset;
				job.vertCount = chunkVerts;
				job.jointFloat4Off = jointFloat4Off;
				job.pad0 = 0u;
				job.pad1 = 0u;
				job.pad2 = 0u;
				m_FrameSkinJobs.Append( job );

				const int groupBase = m_FrameSkinGroups.Num();
				SsrRtReserve( m_FrameSkinGroups, groupBase + ( int )chunkGroups );
				uint32* dstGroups = m_FrameSkinGroups.Ptr() + groupBase;
				const uint32 jobPrefix = jobIdx << 16u;
				for( uint32 g = 0u; g < chunkGroups; g++ )
				{
					dstGroups[g] = jobPrefix | g;
				}

				totalSkinVerts += chunkVerts;
				chunkOffset += chunkVerts;
			}

			rtAnimBlasReq_t req;
			req.ent = animEnt;
			req.entBucketIdx = bi;
			req.subSlot = nextSub;
			req.vertexBuf = m_AnimVertBuf.Get();
			req.vertexStride = ( uint32 )sizeof( rtVertex_t );
			req.dstFirstVert = dstFirstVert;
			req.vertCount = mb.vertCount;
			req.triCount = mb.triCount;
			req.indexBuf = mb.blasIndexBuf.Get();
			req.isAlpha = mb.isAlpha;
			req.usePreSkin = false;
			blasReqs.Append( req );
		}

		rtAnimPendingUpdate_t upd;
		upd.ent = animEnt;
		upd.nextSub = nextSub;
		upd.poseHash = src.poseHash;
		upd.usePreSkin = false;
		upd.preSkinVertBase = 0u;
		upd.preSkinPoolSlot = -1;
		pendingUpdates.Append( upd );
	}

	// Pass 3: dispatch batched GPU compute skinning (for fallback entities), then build/refit animated BLASes
	bool skinDispatched = false;
	const uint32 totalGroups = ( uint32 )m_FrameSkinGroups.Num();
	const uint32 dispatchY = ( totalGroups + 63u ) / 64u;
	if( m_FrameSkinJobs.Num() > 0 && totalSkinVerts > 0u && totalGroups > 0u && dispatchY <= 65535u && m_AnimVertBuf && EnsureSkinSrcUploaded( commandList, slot ) )
	{
		auto ensureSkinUpload = [&]( nvrhi::BufferHandle& buf, uint32& cap, uint32 needed, uint32 stride, const char* name ) -> bool
		{
			const uint32 req = Max( 1u, needed );
			if( !buf || req > cap )
			{
				RetireBuffer( slot, buf );
				cap = Max( req, Max( cap * 2u, 64u ) );
				buf = RtCreateStructBuffer( m_Device, name, cap, stride );
				if( !buf )
				{
					cap = 0u;
					return false;
				}
			}
			return true;
		};

		if( ensureSkinUpload( m_AnimJointBuf[baseSlot], m_AnimJointCap[baseSlot], ( uint32 )m_FrameAnimJoints.Num(), sizeof( idVec4 ), va( "SsrRt/AnimJoints_%i", baseSlot ) ) &&
			ensureSkinUpload( m_SkinJobBuf[baseSlot], m_SkinJobCap[baseSlot], ( uint32 )m_FrameSkinJobs.Num(), sizeof( rtSkinJob_t ), va( "SsrRt/SkinJobs_%i", baseSlot ) ) &&
			ensureSkinUpload( m_SkinGroupBuf[baseSlot], m_SkinGroupCap[baseSlot], totalGroups, sizeof( uint32 ), va( "SsrRt/SkinGroups_%i", baseSlot ) ) )
		{
			commandList->writeBuffer( m_AnimJointBuf[baseSlot], m_FrameAnimJoints.Ptr(), ( size_t )m_FrameAnimJoints.Num() * sizeof( idVec4 ) );
			commandList->writeBuffer( m_SkinJobBuf[baseSlot], m_FrameSkinJobs.Ptr(), ( size_t )m_FrameSkinJobs.Num() * sizeof( rtSkinJob_t ) );
			commandList->writeBuffer( m_SkinGroupBuf[baseSlot], m_FrameSkinGroups.Ptr(), ( size_t )totalGroups * sizeof( uint32 ) );
			const uint32 skinParms[4] = { ( uint32 )m_FrameSkinJobs.Num(), totalSkinVerts, totalGroups, 0u };
			commandList->writeBuffer( m_SkinConstBuf, skinParms, sizeof( skinParms ) );

			void* skinKeys[5] = { m_SkinSrcBuf.Get(), m_AnimJointBuf[baseSlot].Get(), m_SkinJobBuf[baseSlot].Get(), m_SkinGroupBuf[baseSlot].Get(), m_AnimVertBuf.Get() };
			static_assert( sizeof( skinKeys ) == sizeof( m_SkinSetKeys[0] ), "m_SkinSetKeys size mismatch" );
			if( !m_SkinSet[baseSlot] || memcmp( m_SkinSetKeys[baseSlot], skinKeys, sizeof( skinKeys ) ) != 0 )
			{
				RetireBindingSet( slot, m_SkinSet[baseSlot] );
				nvrhi::BindingSetDesc skDesc;
				skDesc.bindings =
				{
					nvrhi::BindingSetItem::ConstantBuffer( 0, m_SkinConstBuf ),
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 0, m_SkinSrcBuf ),
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, m_AnimJointBuf[baseSlot] ),
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 2, m_SkinJobBuf[baseSlot] ),
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 3, m_SkinGroupBuf[baseSlot] ),
					nvrhi::BindingSetItem::StructuredBuffer_UAV( 0, m_AnimVertBuf )
				};
				m_SkinSet[baseSlot] = m_Device->createBindingSet( skDesc, m_SkinLayout );
				memcpy( m_SkinSetKeys[baseSlot], skinKeys, sizeof( skinKeys ) );
			}

			if( m_SkinSet[baseSlot] )
			{
				ProfileZoneBegin( commandList, SSR_RT_ZONE_SKIN );
				nvrhi::ComputeState state;
				state.pipeline = m_SkinPipeline;
				state.bindings = { m_SkinSet[baseSlot] };
				commandList->setComputeState( state );
				commandList->dispatch( 64u, dispatchY, 1u );
				nvrhi::utils::BufferUavBarrier( commandList, m_AnimVertBuf );
				ProfileZoneEnd( commandList, SSR_RT_ZONE_SKIN );
				skinDispatched = true;
			}
		}
	}

	bool anyBlasReady = false;
	for( int i = 0; i < blasReqs.Num(); i++ )
	{
		if( blasReqs[i].usePreSkin || skinDispatched )
		{
			anyBlasReady = true;
			break;
		}
	}

	if( anyBlasReady )
	{
		ProfileZoneBegin( commandList, SSR_RT_ZONE_BLAS_ANIM );
		int staggeredRebuilds = 0;
		for( int i = 0; i < blasReqs.Num(); i++ )
		{
			const rtAnimBlasReq_t& req = blasReqs[i];
			if( !req.usePreSkin && !skinDispatched )
			{
				continue;
			}
			rtAnimEntityBucket_t& ab = req.ent->buckets[req.entBucketIdx];
			if( !ab.blas[req.subSlot] || req.vertexBuf == nullptr || req.indexBuf == nullptr )
			{
				continue;
			}

			nvrhi::rt::GeometryTriangles triangles;
			triangles.setVertexBuffer( req.vertexBuf ).setVertexOffset( ( uint64 )req.dstFirstVert * ( uint64 )req.vertexStride )
			.setVertexFormat( nvrhi::Format::RGB32_FLOAT ).setVertexStride( req.vertexStride ).setVertexCount( req.vertCount )
			.setIndexBuffer( req.indexBuf ).setIndexOffset( 0 ).setIndexFormat( nvrhi::Format::R32_UINT ).setIndexCount( req.triCount * 3u );

			nvrhi::rt::GeometryDesc geom;
			geom.setTriangles( triangles );
			geom.setFlags( req.isAlpha ? nvrhi::rt::GeometryFlags::NoDuplicateAnyHitInvocation : nvrhi::rt::GeometryFlags::Opaque );

			nvrhi::rt::AccelStructBuildFlags buildFlags = SsrRtAnimBuildFlags( curBuildMode );
			if( curBuildMode == 1 )
			{
				// Never refit across a vertexStride change (32 B preSkinPool <-> 64 B m_AnimVertBuf)
				if( !ab.blasBuilt[req.subSlot] || ab.blasPreSkinned[req.subSlot] != req.usePreSkin )
				{
					ab.refitCount[req.subSlot] = 0u;
				}
				else if( ab.refitCount[req.subSlot] >= SSR_RT_ANIM_REFIT_INTERVAL && staggeredRebuilds < 2 )
				{
					ab.refitCount[req.subSlot] = 0u;
					staggeredRebuilds++;
				}
				else
				{
					buildFlags = buildFlags | nvrhi::rt::AccelStructBuildFlags::PerformUpdate;
					ab.refitCount[req.subSlot]++;
				}
			}

			commandList->buildBottomLevelAccelStruct( ab.blas[req.subSlot], &geom, 1, buildFlags );
			ab.blasBuilt[req.subSlot] = true;
			ab.blasPreSkinned[req.subSlot] = req.usePreSkin;
		}
		ProfileZoneEnd( commandList, SSR_RT_ZONE_BLAS_ANIM );

		for( int i = 0; i < pendingUpdates.Num(); i++ )
		{
			const rtAnimPendingUpdate_t& u = pendingUpdates[i];
			if( !u.usePreSkin && !skinDispatched )
			{
				continue;
			}
			u.ent->activeSubSlot = u.nextSub;
			u.ent->activeUsesPreSkin = u.usePreSkin;
			u.ent->poseHash = u.poseHash;
			u.ent->forceRebuild = false;
			u.ent->lastUpdatedFrame = frameIndex;
			if( u.usePreSkin )
			{
				u.ent->preSkinVertBase[u.nextSub] = u.preSkinVertBase;
				u.ent->preSkinPoolSlot[u.nextSub] = u.preSkinPoolSlot;
				u.ent->preSkinPoolGen = curPreSkinPoolGen;
				preSkinManager.PinRtBoundSlot( ( uint64 )( uint32 )u.ent->entityUniqueId, ( uint32 )u.ent->modelId, u.ent->geomGen, u.preSkinPoolSlot );
			}
			else
			{
				u.ent->preSkinVertBase[u.nextSub] = 0u;
				u.ent->preSkinPoolSlot[u.nextSub] = -1;
			}
			m_AnimUpdateEpoch++;
		}
	}
}

bool SsrRtPass::EnsurePerFrameBuffers(
	uint32 maxMissPixels, uint32 instCount, uint32 lightCount, uint32 gridAreaCount,
	uint32 dynMapCount, uint32 dynSurfCount, uint32 dynInterCount, uint32 dynAlphaCount, uint32 dynStageCount,
	uint32 dynDualLayerCount, uint32 lightAreaCount, uint32 instAreaCount, int slot )
{
	if( !m_MissList || maxMissPixels > m_MissListCapacity )
	{
		m_MissListCapacity = Max( maxMissPixels, Max( m_MissListCapacity * 2u, 4096u ) );
		nvrhi::BufferDesc md;
		md.byteSize = ( uint64 )m_MissListCapacity * sizeof( uint32 );
		md.structStride = sizeof( uint32 );
		md.debugName = "SsrRt/MissList";
		md.canHaveUAVs = true;
		md.initialState = nvrhi::ResourceStates::UnorderedAccess;
		md.keepInitialState = true;
		m_MissList = m_Device->createBuffer( md );
		if( !m_MissList ) return false;
	}

	const nvrhi::rt::AccelStructBuildFlags wantFlags = ( r_ssrRtTlasMode.GetInteger() == 2 )
		? nvrhi::rt::AccelStructBuildFlags::PreferFastBuild
		: nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
	if( !m_Tlas[slot] || instCount > m_TlasCapacity[slot] || m_TlasBuildFlags[slot] != wantFlags )
	{
		RetireAccelStruct( slot, m_Tlas[slot] );
		m_TlasCapacity[slot] = Max( instCount, Max( m_TlasCapacity[slot] * 2u, 64u ) );
		m_TlasBuildFlags[slot] = wantFlags;
		nvrhi::rt::AccelStructDesc tlasDesc;
		tlasDesc.setDebugName( va( "SsrRt/TLAS_%i", slot ) );
		tlasDesc.setIsTopLevel( true );
		tlasDesc.setTopLevelMaxInstances( m_TlasCapacity[slot] );
		tlasDesc.setBuildFlags( wantFlags );
		m_Tlas[slot] = m_Device->createAccelStruct( tlasDesc );
		if( !m_Tlas[slot] ) return false;
		m_TlasBuilt[slot] = false;
		m_TlasBlasEpoch[slot] = 0;
		m_TlasAnimEpoch[slot] = 0;
		m_TlasInstCache[slot].SetNum( 0 );
	}

	auto ensureFrameStruct = [&]( nvrhi::BufferHandle& buf, uint32& cap, uint32 needed, uint32 stride, const char* nameFmt ) -> bool
	{
		const uint32 req = Max( 1u, needed );
		if( !buf || req > cap )
		{
			cap = Max( req, Max( cap * 2u, 32u ) );
			buf = RtCreateStructBuffer( m_Device, va( nameFmt, slot ), cap, stride );
			if( !buf ) return false;
		}
		return true;
	};

	if( !ensureFrameStruct( m_InstanceBuf[slot], m_InstanceCap[slot], instCount, sizeof( rtInstanceData_t ), "SsrRt/Instances_%i" ) ) return false;
	if( !ensureFrameStruct( m_LightBuf[slot], m_LightCap[slot], lightCount, sizeof( rtLight_t ), "SsrRt/Lights_%i" ) ) return false;
	if( !ensureFrameStruct( m_LightCullBuf[slot], m_LightCullCap[slot], lightCount, sizeof( rtLightCull_t ), "SsrRt/LightCull_%i" ) ) return false;
	if( !ensureFrameStruct( m_GridAreaBuf[slot], m_GridAreaCap[slot], gridAreaCount, sizeof( rtGridArea_t ), "SsrRt/GridAreas_%i" ) ) return false;
	if( !ensureFrameStruct( m_DynSurfMapBuf[slot], m_DynSurfMapCap[slot], dynMapCount, sizeof( uint32 ), "SsrRt/DynSurfMap_%i" ) ) return false;
	if( !ensureFrameStruct( m_DynSurfaceBuf[slot], m_DynSurfaceCap[slot], dynSurfCount, sizeof( rtSurface_t ), "SsrRt/DynSurfaces_%i" ) ) return false;
	if( !ensureFrameStruct( m_DynInterBuf[slot], m_DynInterCap[slot], dynInterCount, sizeof( rtInter_t ), "SsrRt/DynInters_%i" ) ) return false;
	if( !ensureFrameStruct( m_DynAlphaBuf[slot], m_DynAlphaCap[slot], dynAlphaCount, sizeof( rtAlpha_t ), "SsrRt/DynAlphas_%i" ) ) return false;
	if( !ensureFrameStruct( m_DynStageBuf[slot], m_DynStageCap[slot], dynStageCount, sizeof( rtStage_t ), "SsrRt/DynStages_%i" ) ) return false;
	if( !ensureFrameStruct( m_DynDualLayerBuf[slot], m_DynDualLayerCap[slot], dynDualLayerCount, sizeof( rtDualLayer_t ), "SsrRt/DynDualLayers_%i" ) ) return false;
	if( !ensureFrameStruct( m_LightAreaBuf[slot], m_LightAreaCap[slot], lightAreaCount, sizeof( uint32 ), "SsrRt/LightAreas_%i" ) ) return false;
	if( !ensureFrameStruct( m_InstAreaBuf[slot], m_InstAreaCap[slot], instAreaCount, sizeof( uint32 ), "SsrRt/InstAreas_%i" ) ) return false;

	return true;
}

void SsrRtPass::UpdateBindlessSlot( int slot )
{
	const bool reset = ( m_TableGen[slot] != m_ImageGen );
	if( reset )
	{
		m_TableGen[slot] = m_ImageGen;
		m_TableTex[slot].Clear();
	}

	const int count = m_Images.Num();
	if( m_TableTex[slot].Num() < count )
	{
		m_TableTex[slot].SetNum( count );
	}

	nvrhi::ITexture* fallbackTex = ( globalImages->whiteImage != NULL ) ? globalImages->whiteImage->GetTextureHandle().Get() : NULL;
	for( int i = 0; i < count; i++ )
	{
		nvrhi::TextureHandle curHandle = ( m_Images[i] != NULL && m_Images[i]->GetTextureHandle() != NULL ) ? m_Images[i]->GetTextureHandle() : nvrhi::TextureHandle( fallbackTex );
		if( curHandle.Get() != NULL && ( reset || m_TableTex[slot][i].Get() != curHandle.Get() ) )
		{
			m_Device->writeDescriptorTable( m_BindlessTable[slot], nvrhi::BindingSetItem::Texture_SRV( i, curHandle.Get() ) );
			m_TableTex[slot][i] = curHandle;
		}
	}

	if( reset && fallbackTex != NULL )
	{
		for( int i = count; i < m_TableMaxWritten[slot]; i++ )
		{
			m_Device->writeDescriptorTable( m_BindlessTable[slot], nvrhi::BindingSetItem::Texture_SRV( i, fallbackTex ) );
		}
		m_TableMaxWritten[slot] = count;
	}
	else if( count > m_TableMaxWritten[slot] )
	{
		m_TableMaxWritten[slot] = count;
	}
}

bool SsrRtPass::PrebuildNewModels( nvrhi::ICommandList* commandList, const viewDef_t* viewDef )
{
	struct ssrRtPrebuildPhaseTimer_t
	{
		uint64	startUs;
		bool	enabled;
		explicit ssrRtPrebuildPhaseTimer_t( bool enable )
			: startUs( enable ? Sys_Microseconds() : 0ull )
			, enabled( enable )
		{
		}
		~ssrRtPrebuildPhaseTimer_t()
		{
			if( enabled )
			{
				const uint64 endUs = Sys_Microseconds();
				if( endUs > startUs )
				{
					R_NoteSsrRtUs( endUs - startUs );
				}
			}
		}
	} rtPhaseTimer( !m_InExecute );

	if( !m_Valid || commandList == NULL || viewDef == NULL || viewDef->ssrRtView == NULL )
	{
		return false;
	}
	const ssrRtView_t* rtView = viewDef->ssrRtView;
	if( rtView->worldKey != m_CachedWorldKey || rtView->worldSerial != m_CachedWorldSerial || rtView->decalBrushBlendActive != m_CachedDecalBrushBlend )
	{
		// Adopt the active world without calling InvalidateWorld(true) (which calls waitForIdle()
		// when retired slots are non-empty) if the active world cache is already empty — e.g. right
		// after InvalidateWorldDeferred() compacted orphaned static pools earlier this frame.
		const bool hasLiveWorldCache = ( m_CachedWorldKey != 0 || m_ModelCache.Num() > 0 || m_VertBuf ||
										 m_AnimVertBuf || m_SkinSrcBuf || m_AnimEntities.Num() > 0 ||
										 m_AnimBlasPool.Num() > 0 || m_Images.Num() > 0 || m_SkyCubes.Num() > 0 );
		if( hasLiveWorldCache )
		{
			InvalidateWorld( true );
		}
		m_CachedWorldKey = rtView->worldKey;
		m_CachedWorldSerial = rtView->worldSerial;
		m_CachedDecalBrushBlend = rtView->decalBrushBlendActive;
		SsrRtPass_SetPendingCachedWorld( rtView->worldKey );
	}

	// Reserve permanent bindless slots 0..4 before adding scene textures
	if( m_Images.Num() == 0 )
	{
		RegisterImage( globalImages->whiteImage, globalImages->whiteImage, commandList, false );
		RegisterImage( globalImages->blackImage, globalImages->whiteImage, commandList, false );
		RegisterImage( globalImages->flatNormalMap, globalImages->whiteImage, commandList, false );
		RegisterImage( globalImages->blackDiffuseImage, globalImages->blackImage, commandList, false );
		RegisterImage( globalImages->defaultRmaoImage, globalImages->whiteImage, commandList, false );
	}

	// Consume frontend-built model payloads & transfer ownership
	const int curFrame = ( m_FrameExecSeq >= 0 ) ? m_FrameExecSeq : tr.frameCount;
	const int retireSlot = ( ( ( curFrame >= 0 ) ? curFrame : 0 ) % NUM_FRAME_DATA ) * 2;
	bool builtStatic = false;
	for( int pIdx = 0; pIdx < rtView->numNewPayloads; pIdx++ )
	{
		ssrRtPayloadBox_t* box = rtView->newPayloads[pIdx];
		if( box == NULL )
		{
			continue;
		}
		ssrRtModelPayload_t* payload = box->ptr.exchange( nullptr, std::memory_order_acq_rel );
		if( payload == nullptr )
		{
			continue;
		}
		if( FindCachedModel( payload->modelId, payload->geomGen, payload->customShader, payload->customSkin ) < 0 )
		{
			if( !payload->isAnimated && !builtStatic )
			{
				ProfileZoneBegin( commandList, SSR_RT_ZONE_BLAS_STATIC );
				builtStatic = true;
			}
			BuildModelFromPayload( *payload, commandList, retireSlot );
		}
		else
		{
			// Confirm already-cached models so the frontend clears confirmed=false after an epoch bump and stops re-sending them
			ssrRtBuiltKey_t built;
			built.modelId = payload->modelId;
			built.geomGen = payload->geomGen;
			built.customShader = payload->customShader;
			built.customSkin = payload->customSkin;
			m_BuiltKeys.Append( built );
		}
		delete payload;
	}
	if( builtStatic )
	{
		ProfileZoneEnd( commandList, SSR_RT_ZONE_BLAS_STATIC );
	}
	return builtStatic;
}

