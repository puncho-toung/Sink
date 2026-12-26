/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2026 Phillip Melnichenko

Adapted XPBD distance-constraint prediction & solve structure following
Matthias Mueller's XPBD distance formulation (MIT License).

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
#include "renderer/Passes/ClothPass.h"
#include "sys/DeviceManager.h"

#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstring>

extern DeviceManager* deviceManager;

namespace
{
struct gxClothRegisteredPanel_t
{
	bool					active;
	int						panelId;
	gxClothPanelDesc_t		desc;
	gxClothCapsule_t		capsules[GX_CLOTH_MAX_CAPSULES];
	int						numCapsules;
	bool					hidden;
	bool					resetPending;
	int						lastAdmittedSlot;
};

struct gxClothSlotMeta_t
{
	bool					active;
	bool					hasRestVerts;
	int						panelId;
	int						entityNumber;
	int						cols;
	int						rows;
	bool					hasBackSide;
	idVec3					origin;
	idMat3					axis;
	idVec3					rootLocal;
	float					envelopeR;
	float					bendCompliance;
	idVec3					windWorld;
	bool					resetRequested;
	gxClothCapsule_t		capsules[GX_CLOTH_MAX_CAPSULES];
	int						numCapsules;
	uint16					handleFront;
	uint16					handleBack;
};

static const int GX_CLOTH_FRAME_RING = 4;

struct gxClothFramePlan_t
{
	int						frameSeq;
	int						quality;
	gxClothSlotMeta_t		slots[GX_CLOTH_MAX_SLOTS];
	gxClothRestVertDesc_t	slotVerts[GX_CLOTH_MAX_SLOTS][GX_CLOTH_MAX_GRID_VERTS];
};

struct gxClothAdmitCandidate_t
{
	int		panelIdx;
	int		ordinal;
	float	dist;
	float	rectPixels;
};

struct GxClothCapsuleGPU
{
	float	a0[4];
	float	b0[4];
	float	a1[4];
	float	b1[4];
};
static_assert( sizeof( GxClothCapsuleGPU ) == 64, "GxClothCapsuleGPU must be 64 bytes" );

struct GxClothPatchGPU
{
	uint32				dims[4];
	uint32				offsets[4];
	uint32				stateInfo[4];
	float				scalars[4];
	float				gravity[4];
	float				wind[4];
	float				rootLocal[4];
	float				rootDelta[4];
	GxClothCapsuleGPU	capsules[GX_CLOTH_MAX_CAPSULES];
};
static_assert( sizeof( GxClothPatchGPU ) == 384, "GxClothPatchGPU must be 384 bytes" );

struct GxClothRestVertGPU
{
	float	posInvMass[4];
	float	uvFrontBack[4];
};
static_assert( sizeof( GxClothRestVertGPU ) == 32, "GxClothRestVertGPU must be 32 bytes" );

static const int GX_CLOTH_SLOT_MASK = 0xFF;
static const int GX_CLOTH_GEN_SHIFT = 8;
static const uint32 GX_CLOTH_GEN_MASK = 0x7FFFFFu;
compile_time_assert( GX_CLOTH_MAX_REGISTERED <= GX_CLOTH_SLOT_MASK );

static idSysMutex					s_ClothMutex;
static gxClothRegisteredPanel_t		s_Panels[GX_CLOTH_MAX_REGISTERED];
static uint32						s_NextPanelGen = 0;
static std::atomic<int>				s_RegisteredCount( 0 );
static gxClothFramePlan_t			s_FramePlans[GX_CLOTH_FRAME_RING];
static bool							s_FramePlansInited = false;
static std::atomic<uint16>			s_LiveSlotHandles[GX_CLOTH_MAX_SLOTS][2];
static std::atomic<int>				s_SlotRestUploadedPanelId[GX_CLOTH_MAX_SLOTS];
static std::atomic<int>				s_LatestAdmitFrameSeq( -1 );
static std::atomic<int>				s_PanelActiveId[GX_CLOTH_MAX_REGISTERED];
static std::atomic<int>				s_PanelAdmittedFrame[GX_CLOTH_MAX_REGISTERED];

static int ClothPanelIndexFromId( int panelId )
{
	if( panelId <= 0 )
	{
		return -1;
	}
	const int idx = ( panelId & GX_CLOTH_SLOT_MASK ) - 1;
	if( idx < 0 || idx >= GX_CLOTH_MAX_REGISTERED )
	{
		return -1;
	}
	return idx;
}

static int ClothMakePanelId( int slotIdx )
{
	s_NextPanelGen = ( s_NextPanelGen + 1u ) & GX_CLOTH_GEN_MASK;
	if( s_NextPanelGen == 0u )
	{
		s_NextPanelGen = 1u;
	}
	return ( int )( ( s_NextPanelGen << GX_CLOTH_GEN_SHIFT ) | ( uint32 )( slotIdx + 1 ) );
}

static void EnsureFramePlansInited()
{
	if( !s_FramePlansInited )
	{
		for( int i = 0; i < GX_CLOTH_FRAME_RING; i++ )
		{
			memset( &s_FramePlans[i], 0, sizeof( s_FramePlans[i] ) );
			s_FramePlans[i].frameSeq = -1;
		}
		for( int i = 0; i < GX_CLOTH_MAX_REGISTERED; i++ )
		{
			s_PanelAdmittedFrame[i].store( -1, std::memory_order_relaxed );
		}
		s_FramePlansInited = true;
	}
}

static idBounds TransformPanelActualWorldBounds( const gxClothPanelDesc_t& desc )
{
	idBounds localExpanded = desc.localRestBounds;
	localExpanded.ExpandSelf( 2.0f );

	idBounds envLocal( desc.rootLocal - idVec3( desc.envelopeR, desc.envelopeR, desc.envelopeR ),
					   desc.rootLocal + idVec3( desc.envelopeR, desc.envelopeR, desc.envelopeR ) );
	localExpanded.IntersectSelf( envLocal );
	if( localExpanded.IsCleared() )
	{
		localExpanded = envLocal;
	}

	idBounds worldBounds;
	worldBounds.FromTransformedBounds( localExpanded, desc.origin, desc.axis );
	return worldBounds;
}

static float ComputeProjectedScreenPixels( const idBounds& worldBounds, const viewDef_t* viewDef )
{
	if( viewDef == NULL )
	{
		return 0.0f;
	}

	const idScreenRect& rect = ( viewDef->windowRect.x2 > viewDef->windowRect.x1 && viewDef->windowRect.y2 > viewDef->windowRect.y1 )
							   ? viewDef->windowRect
							   : viewDef->viewport;
	const float viewW = ( float )Max( 1, rect.x2 - rect.x1 );
	const float viewH = ( float )Max( 1, rect.y2 - rect.y1 );

	if( worldBounds.ContainsPoint( viewDef->renderView.vieworg ) )
	{
		return viewW * viewH;
	}

	float minX = 1.0f;
	float maxX = -1.0f;
	float minY = 1.0f;
	float maxY = -1.0f;
	bool anyInFront = false;
	bool anyBehind = false;

	for( int c = 0; c < 8; c++ )
	{
		idVec3 corner(
			( c & 1 ) ? worldBounds[1].x : worldBounds[0].x,
			( c & 2 ) ? worldBounds[1].y : worldBounds[0].y,
			( c & 4 ) ? worldBounds[1].z : worldBounds[0].z );

		idVec4 clip;
		viewDef->worldCullUnjitteredMVP.TransformPoint( corner, clip );
		if( clip.w <= 1e-3f )
		{
			anyBehind = true;
			continue;
		}
		anyInFront = true;
		const float invW = 1.0f / clip.w;
		const float ndcX = idMath::ClampFloat( -1.0f, 1.0f, clip.x * invW );
		const float ndcY = idMath::ClampFloat( -1.0f, 1.0f, clip.y * invW );
		minX = Min( minX, ndcX );
		maxX = Max( maxX, ndcX );
		minY = Min( minY, ndcY );
		maxY = Max( maxY, ndcY );
	}

	if( !anyInFront )
	{
		return 0.0f;
	}
	if( anyBehind )
	{
		minX = -1.0f;
		maxX = 1.0f;
		minY = -1.0f;
		maxY = 1.0f;
	}
	if( maxX <= minX || maxY <= minY )
	{
		return 0.0f;
	}

	const float fracW = ( maxX - minX ) * 0.5f;
	const float fracH = ( maxY - minY ) * 0.5f;
	return idMath::ClampFloat( 0.0f, viewW * viewH, ( fracW * viewW ) * ( fracH * viewH ) );
}

// GX1-3: admits sorted candidates into [0..maxSlots-1].
// Nearest visible candidate (idx == 0) is EXEMPT from pixelCap so near banners/curtains always animate.
static int GxClothSelectSlotsForView( int candidateCount,
									   const gxClothAdmitCandidate_t* sortedCandidates,
									   int quality,
									   const int* preferredSlotForPanelIdx,
									   const bool* lockedSlots,
									   bool* inOutSlotTaken,
									   int* outSlotForCandidate )
{
	if( quality <= 0 || candidateCount <= 0 )
	{
		return 0;
	}

	const int maxSlots = ( quality == 1 ) ? 2 : GX_CLOTH_MAX_SLOTS;
	const float pixelCap = ( quality == 1 ) ? 262144.0f : 524288.0f;

	float accumPixels = 0.0f;
	int admittedCount = 0;

	for( int i = 0; i < candidateCount; i++ )
	{
		outSlotForCandidate[i] = -1;
	}

	for( int i = 0; i < candidateCount; i++ )
	{
		const bool isNearest = ( i == 0 );
		const float px = sortedCandidates[i].rectPixels;
		if( !isNearest && ( accumPixels + px > pixelCap ) )
		{
			continue;
		}

		const int pIdx = sortedCandidates[i].panelIdx;
		int chosenSlot = -1;
		const int pref = ( preferredSlotForPanelIdx != NULL ) ? preferredSlotForPanelIdx[pIdx] : -1;
		if( pref >= 0 && pref < maxSlots && !inOutSlotTaken[pref] && ( lockedSlots == NULL || !lockedSlots[pref] ) )
		{
			chosenSlot = pref;
		}
		else
		{
			for( int s = 0; s < maxSlots; s++ )
			{
				if( !inOutSlotTaken[s] && ( lockedSlots == NULL || !lockedSlots[s] ) )
				{
					chosenSlot = s;
					break;
				}
			}
		}

		if( chosenSlot < 0 )
		{
			continue;
		}

		inOutSlotTaken[chosenSlot] = true;
		outSlotForCandidate[i] = chosenSlot;
		accumPixels += px;
		admittedCount++;
	}

	return admittedCount;
}

static void TransformCapsuleToLocal( const gxClothCapsule_t& capWorld,
									 const idVec3& origin,
									 const idMat3& axis,
									 float outA[4],
									 float outB[4],
									 float radiusW,
									 float marginW )
{
	const idVec3 locA = axis.Transpose() * ( capWorld.aWorld - origin );
	const idVec3 locB = axis.Transpose() * ( capWorld.bWorld - origin );
	outA[0] = locA.x;
	outA[1] = locA.y;
	outA[2] = locA.z;
	outA[3] = radiusW;
	outB[0] = locB.x;
	outB[1] = locB.y;
	outB[2] = locB.z;
	outB[3] = marginW;
}
} // namespace

int R_ClothRegisterPanel( const gxClothPanelDesc_t& desc )
{
	if( desc.cols < 2 || desc.rows < 2 || desc.cols * desc.rows > GX_CLOTH_MAX_GRID_VERTS )
	{
		return 0;
	}

	idScopedCriticalSection lock( s_ClothMutex );
	for( int i = 0; i < GX_CLOTH_MAX_REGISTERED; i++ )
	{
		if( !s_Panels[i].active )
		{
			memset( &s_Panels[i], 0, sizeof( s_Panels[i] ) );
			s_Panels[i].active = true;
			s_Panels[i].panelId = ClothMakePanelId( i );
			s_Panels[i].desc = desc;
			s_Panels[i].hidden = false;
			s_Panels[i].resetPending = true;
			s_Panels[i].lastAdmittedSlot = -1;
			s_PanelAdmittedFrame[i].store( -1, std::memory_order_relaxed );
			s_PanelActiveId[i].store( s_Panels[i].panelId, std::memory_order_release );
			s_RegisteredCount.fetch_add( 1, std::memory_order_release );
			return s_Panels[i].panelId;
		}
	}
	return 0;
}

void R_ClothUpdatePanelTransform( int panelId, const idVec3& origin, const idMat3& axis, bool resetPose )
{
	const int idx = ClothPanelIndexFromId( panelId );
	if( idx < 0 )
	{
		return;
	}
	idScopedCriticalSection lock( s_ClothMutex );
	gxClothRegisteredPanel_t& p = s_Panels[idx];
	if( !p.active || p.panelId != panelId )
	{
		return;
	}
	p.desc.origin = origin;
	p.desc.axis = axis;
	if( resetPose )
	{
		p.resetPending = true;
	}
}

void R_ClothSetPanelHidden( int panelId, bool hidden )
{
	const int idx = ClothPanelIndexFromId( panelId );
	if( idx < 0 )
	{
		return;
	}
	idScopedCriticalSection lock( s_ClothMutex );
	gxClothRegisteredPanel_t& p = s_Panels[idx];
	if( !p.active || p.panelId != panelId )
	{
		return;
	}
	p.hidden = hidden;
}

void R_ClothUpdateCapsules( int panelId, const gxClothCapsule_t* capsules, int numCapsules )
{
	const int idx = ClothPanelIndexFromId( panelId );
	if( idx < 0 )
	{
		return;
	}
	idScopedCriticalSection lock( s_ClothMutex );
	gxClothRegisteredPanel_t& p = s_Panels[idx];
	if( !p.active || p.panelId != panelId )
	{
		return;
	}
	const int clamped = idMath::ClampInt( 0, GX_CLOTH_MAX_CAPSULES, numCapsules );
	p.numCapsules = clamped;
	for( int i = 0; i < clamped; i++ )
	{
		p.capsules[i] = capsules[i];
	}
}

void R_ClothUnregisterPanel( int panelId )
{
	const int idx = ClothPanelIndexFromId( panelId );
	if( idx < 0 )
	{
		return;
	}
	idScopedCriticalSection lock( s_ClothMutex );
	gxClothRegisteredPanel_t& p = s_Panels[idx];
	if( p.active && p.panelId == panelId )
	{
		memset( &p, 0, sizeof( p ) );
		p.lastAdmittedSlot = -1;
		s_PanelActiveId[idx].store( 0, std::memory_order_release );
		s_PanelAdmittedFrame[idx].store( -1, std::memory_order_release );
		s_RegisteredCount.fetch_sub( 1, std::memory_order_release );
	}
}

void R_ClothClearAllPanels()
{
	idScopedCriticalSection lock( s_ClothMutex );
	memset( s_Panels, 0, sizeof( s_Panels ) );
	for( int i = 0; i < GX_CLOTH_MAX_REGISTERED; i++ )
	{
		s_Panels[i].lastAdmittedSlot = -1;
		s_PanelActiveId[i].store( 0, std::memory_order_relaxed );
		s_PanelAdmittedFrame[i].store( -1, std::memory_order_relaxed );
	}
	for( int i = 0; i < GX_CLOTH_FRAME_RING; i++ )
	{
		memset( &s_FramePlans[i], 0, sizeof( s_FramePlans[i] ) );
		s_FramePlans[i].frameSeq = -1;
	}
	s_LatestAdmitFrameSeq.store( -1, std::memory_order_release );
	s_RegisteredCount.store( 0, std::memory_order_release );
}

bool R_ClothHasRegisteredPanels()
{
	return s_RegisteredCount.load( std::memory_order_acquire ) > 0;
}

bool R_ClothIsPanelAdmitted( int panelId )
{
	const int idx = ClothPanelIndexFromId( panelId );
	if( idx < 0 )
	{
		return false;
	}
	if( s_PanelActiveId[idx].load( std::memory_order_acquire ) != panelId )
	{
		return false;
	}
	const int latest = s_LatestAdmitFrameSeq.load( std::memory_order_acquire );
	if( latest < 0 )
	{
		return false;
	}
	return s_PanelAdmittedFrame[idx].load( std::memory_order_acquire ) >= latest;
}

void R_ClothAdmitView( const viewDef_t* viewDef )
{
	if( viewDef == NULL || viewDef->is2Dgui || !R_ClothHasRegisteredPanels() )
	{
		return;
	}

	const int quality = idMath::ClampInt( 0, 2, r_clothQuality.GetInteger() );
	if( quality <= 0 )
	{
		if( s_LatestAdmitFrameSeq.load( std::memory_order_relaxed ) >= 0 )
		{
			s_LatestAdmitFrameSeq.store( -1, std::memory_order_release );
		}
		return;
	}

	const int frameSeq = viewDef->taaFrameCount;
	const int ringIdx = ( frameSeq & ( GX_CLOTH_FRAME_RING - 1 ) );

	idScopedCriticalSection lock( s_ClothMutex );
	EnsureFramePlansInited();

	gxClothFramePlan_t& plan = s_FramePlans[ringIdx];
	const bool isFirstViewInFrame = ( plan.frameSeq != frameSeq );
	if( isFirstViewInFrame )
	{
		memset( plan.slots, 0, sizeof( plan.slots ) );
		plan.frameSeq = frameSeq;
		plan.quality = quality;
	}

	// Collect visible cloth entity numbers from this view
	int visibleEntNums[GX_CLOTH_MAX_REGISTERED];
	int numVisibleEnts = 0;
	for( const viewEntity_t* vEnt = viewDef->viewEntitys; vEnt != NULL; vEnt = vEnt->next )
	{
		if( vEnt->entityDef != NULL &&
				( vEnt->entityDef->parms.entityFlags & RE_FLAG_GPU_CLOTH ) != 0 &&
				numVisibleEnts < GX_CLOTH_MAX_REGISTERED )
		{
			visibleEntNums[numVisibleEnts++] = vEnt->entityDef->parms.entityNum;
		}
	}
	if( numVisibleEnts == 0 )
	{
		s_LatestAdmitFrameSeq.store( frameSeq, std::memory_order_release );
		return;
	}

	gxClothAdmitCandidate_t candidates[GX_CLOTH_MAX_REGISTERED];
	int candidateCount = 0;
	int prefSlot[GX_CLOTH_MAX_REGISTERED];

	bool alreadyInFrameSlot[GX_CLOTH_MAX_SLOTS] = {};
	for( int s = 0; s < GX_CLOTH_MAX_SLOTS; s++ )
	{
		alreadyInFrameSlot[s] = !isFirstViewInFrame && plan.slots[s].active;
	}

	for( int i = 0; i < GX_CLOTH_MAX_REGISTERED; i++ )
	{
		prefSlot[i] = s_Panels[i].lastAdmittedSlot;
		if( !s_Panels[i].active || s_Panels[i].hidden )
		{
			continue;
		}
		bool inView = false;
		for( int e = 0; e < numVisibleEnts; e++ )
		{
			if( visibleEntNums[e] == s_Panels[i].desc.entityNumber )
			{
				inView = true;
				break;
			}
		}
		if( !inView )
		{
			continue;
		}

		// If this frame already admitted the panel in an earlier view, keep its existing slot
		bool alreadyClaimed = false;
		for( int s = 0; s < GX_CLOTH_MAX_SLOTS; s++ )
		{
			if( alreadyInFrameSlot[s] && plan.slots[s].panelId == s_Panels[i].panelId )
			{
				alreadyClaimed = true;
				break;
			}
		}
		if( alreadyClaimed )
		{
			continue;
		}

		const idBounds worldBounds = TransformPanelActualWorldBounds( s_Panels[i].desc );

		// Euclidean distance from camera to clamped point on actual world bounds
		idVec3 closest = viewDef->renderView.vieworg;
		for( int axisIdx = 0; axisIdx < 3; axisIdx++ )
		{
			closest[axisIdx] = idMath::ClampFloat( worldBounds[0][axisIdx], worldBounds[1][axisIdx], closest[axisIdx] );
		}
		const float rawDist = ( closest - viewDef->renderView.vieworg ).Length();
		const float d = std::isfinite( rawDist ) ? rawDist : 1e30f;
		const float px = ComputeProjectedScreenPixels( worldBounds, viewDef );

		candidates[candidateCount].panelIdx = i;
		candidates[candidateCount].ordinal = s_Panels[i].desc.ordinal;
		candidates[candidateCount].dist = d;
		candidates[candidateCount].rectPixels = px;
		candidateCount++;
	}

	if( candidateCount == 0 )
	{
		s_LatestAdmitFrameSeq.store( frameSeq, std::memory_order_release );
		return;
	}

	std::sort( candidates, candidates + candidateCount,
		[]( const gxClothAdmitCandidate_t& a, const gxClothAdmitCandidate_t& b )
		{
			if( a.dist != b.dist )
			{
				return a.dist < b.dist;
			}
			if( a.ordinal != b.ordinal )
			{
				return a.ordinal < b.ordinal;
			}
			return a.panelIdx < b.panelIdx;
		} );

	bool slotTaken[GX_CLOTH_MAX_SLOTS] = {};
	for( int s = 0; s < GX_CLOTH_MAX_SLOTS; s++ )
	{
		slotTaken[s] = alreadyInFrameSlot[s];
	}
	int assignedSlots[GX_CLOTH_MAX_REGISTERED];
	GxClothSelectSlotsForView( candidateCount, candidates, quality, prefSlot, alreadyInFrameSlot, slotTaken, assignedSlots );

	for( int c = 0; c < candidateCount; c++ )
	{
		const int s = assignedSlots[c];
		if( s < 0 || s >= GX_CLOTH_MAX_SLOTS )
		{
			continue;
		}
		gxClothRegisteredPanel_t& panel = s_Panels[candidates[c].panelIdx];
		panel.lastAdmittedSlot = s;
		s_PanelAdmittedFrame[candidates[c].panelIdx].store( frameSeq, std::memory_order_release );

		gxClothSlotMeta_t& dst = plan.slots[s];
		dst.active = true;
		dst.panelId = panel.panelId;
		dst.entityNumber = panel.desc.entityNumber;
		dst.cols = panel.desc.cols;
		dst.rows = panel.desc.rows;
		dst.hasBackSide = panel.desc.hasBackSide;
		dst.origin = panel.desc.origin;
		dst.axis = panel.desc.axis;
		dst.rootLocal = panel.desc.rootLocal;
		dst.envelopeR = panel.desc.envelopeR;
		dst.bendCompliance = panel.desc.bendCompliance;
		dst.windWorld = panel.desc.windWorld;
		dst.resetRequested = panel.resetPending;
		panel.resetPending = false;
		dst.numCapsules = panel.numCapsules;
		for( int k = 0; k < panel.numCapsules; k++ )
		{
			dst.capsules[k] = panel.capsules[k];
		}
		const bool needRestVerts = ( s_SlotRestUploadedPanelId[s].load( std::memory_order_acquire ) != panel.panelId );
		dst.hasRestVerts = needRestVerts;
		if( needRestVerts )
		{
			const int vCount = dst.cols * dst.rows;
			memcpy( plan.slotVerts[s], panel.desc.verts, ( size_t )vCount * sizeof( gxClothRestVertDesc_t ) );
		}
		dst.handleFront = s_LiveSlotHandles[s][0].load( std::memory_order_acquire );
		dst.handleBack = dst.hasBackSide ? s_LiveSlotHandles[s][1].load( std::memory_order_acquire ) : 0;
	}
	s_LatestAdmitFrameSeq.store( frameSeq, std::memory_order_release );
}

uint16 R_ClothResolveGxHandleForEntity( int entityNum, int frameSeq, int surfaceIndex )
{
	if( r_clothQuality.GetInteger() <= 0 || surfaceIndex < 0 || surfaceIndex > 1 || !s_FramePlansInited )
	{
		return 0;
	}
	const gxClothFramePlan_t& plan = s_FramePlans[frameSeq & ( GX_CLOTH_FRAME_RING - 1 )];
	if( plan.frameSeq != frameSeq || plan.quality <= 0 )
	{
		return 0;
	}
	for( int s = 0; s < GX_CLOTH_MAX_SLOTS; s++ )
	{
		const gxClothSlotMeta_t& slot = plan.slots[s];
		if( slot.active && slot.entityNumber == entityNum )
		{
			return ( surfaceIndex == 0 ) ? slot.handleFront : slot.handleBack;
		}
	}
	return 0;
}

ClothPass::ClothPass( nvrhi::IDevice* device, bool publishLive )
	: m_Device( device )
	, m_PublishLive( publishLive )
	, m_ShaderIdx( -1 )
	, m_WarnedUnavailable( false )
	, m_CallbackRegistered( false )
	, m_LastDispatchedFrame( -1 )
	, m_IdleFrames( 0 )
{
	memset( m_Slots, 0, sizeof( m_Slots ) );
	for( int s = 0; s < MAX_SLOTS; s++ )
	{
		m_Slots[s].lastSimFrame = -1;
		m_Slots[s].lastWriteBank = -1;
		m_Slots[s].lastWriteFrame = -1;
	}
	if( m_PublishLive )
	{
		m_CallbackRegistered = R_RegisterPreViewGpuSim( &ClothPass::PreViewCallbackThunk, this );
	}
}

ClothPass::~ClothPass()
{
	if( m_CallbackRegistered )
	{
		R_UnregisterPreViewGpuSim( &ClothPass::PreViewCallbackThunk, this );
		m_CallbackRegistered = false;
	}
	ReleaseGpuResources();
}

bool ClothPass::PreViewCallbackThunk( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, void* userData )
{
	ClothPass* self = static_cast<ClothPass*>( userData );
	if( self == nullptr )
	{
		return false;
	}
	return self->PreViewUpdate( commandList, viewDef );
}

void ClothPass::UnregisterSlotHandles()
{
	for( int s = 0; s < MAX_SLOTS; s++ )
	{
		if( m_PublishLive )
		{
			s_LiveSlotHandles[s][0].store( 0, std::memory_order_release );
			s_LiveSlotHandles[s][1].store( 0, std::memory_order_release );
		}
		if( m_Slots[s].handleFront != 0 )
		{
			R_GxReleaseBuffer( m_Slots[s].handleFront );
			m_Slots[s].handleFront = 0;
		}
		if( m_Slots[s].handleBack != 0 )
		{
			R_GxReleaseBuffer( m_Slots[s].handleBack );
			m_Slots[s].handleBack = 0;
		}
		m_Slots[s].lastWriteBank = -1;
		m_Slots[s].lastWriteFrame = -1;
		m_Slots[s].lastVertOffsetFront = 0;
		m_Slots[s].lastVertOffsetBack = 0;
		m_Slots[s].lastNumVerts = 0;
	}
}

void ClothPass::ResetForLevelLoad()
{
	// WP-SFX5 (P0-8): clear per-level slot bindings & history while keeping compiled PSO, BindingLayout, and static GPU buffers
	UnregisterSlotHandles();
	if( m_PublishLive )
	{
		for( int s = 0; s < MAX_SLOTS; s++ )
		{
			s_SlotRestUploadedPanelId[s].store( 0, std::memory_order_release );
		}
	}
	m_LastDispatchedFrame = -1;
	m_IdleFrames = 0;
	memset( m_Slots, 0, sizeof( m_Slots ) );
	for( int s = 0; s < MAX_SLOTS; s++ )
	{
		m_Slots[s].boundPanelId = -1;
		m_Slots[s].lastSimFrame = -1;
		m_Slots[s].lastWriteBank = -1;
		m_Slots[s].lastWriteFrame = -1;
		m_Slots[s].hasValidState = false;
	}
}

void ClothPass::ReleaseGpuResources()
{
	UnregisterSlotHandles();
	if( m_PublishLive )
	{
		for( int s = 0; s < MAX_SLOTS; s++ )
		{
			s_SlotRestUploadedPanelId[s].store( 0, std::memory_order_release );
		}
	}
	for( int b = 0; b < NUM_FRAME_DATA; b++ )
	{
		m_BindingSets[b].Reset();
		m_ClothVertBank[b].Reset();
	}
	m_ClothIndexBuffer.Reset();
	m_StateBuffer.Reset();
	m_RestBuffer.Reset();
	m_PatchBuffer.Reset();
	m_Pso.Reset();
	m_BindingLayout.Reset();
	m_CachedShader.Reset();
	m_LastDispatchedFrame = -1;
	memset( m_Slots, 0, sizeof( m_Slots ) );
	for( int s = 0; s < MAX_SLOTS; s++ )
	{
		m_Slots[s].lastSimFrame = -1;
		m_Slots[s].lastWriteBank = -1;
		m_Slots[s].lastWriteFrame = -1;
	}
}

void ClothPass::BeginFrame()
{
	if( r_clothQuality.GetInteger() > 0 && R_ClothHasRegisteredPanels() )
	{
		m_IdleFrames = 0;
		EnsurePipeline();
		EnsureGpuBuffers();
	}
	else if( m_PatchBuffer || m_ClothIndexBuffer || m_Slots[0].handleFront != 0 )
	{
		m_IdleFrames++;
		if( m_IdleFrames >= NUM_FRAME_DATA )
		{
			ReleaseGpuResources();
			m_IdleFrames = 0;
		}
	}
}

bool ClothPass::EnsurePipeline()
{
	if( m_Device == nullptr )
	{
		return false;
	}

	if( m_ShaderIdx < 0 )
	{
		m_ShaderIdx = renderProgManager.FindOptionalShader( "builtin/cloth/gx_cloth", SHADER_STAGE_COMPUTE, "", idList<shaderMacro_t>(), true, LAYOUT_UNKNOWN );
	}

	nvrhi::ShaderHandle curShader = ( m_ShaderIdx >= 0 ) ? renderProgManager.GetShader( m_ShaderIdx ) : nullptr;
	if( !curShader )
	{
		if( !m_WarnedUnavailable )
		{
			m_WarnedUnavailable = true;
			common->Warning( "ClothPass: gx_cloth compute shader unavailable; falling back to rest models" );
		}
		m_Pso.Reset();
		m_CachedShader.Reset();
		return false;
	}

	if( curShader.Get() != m_CachedShader.Get() )
	{
		m_Pso.Reset();
	}

	if( !m_BindingLayout )
	{
		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.visibility = nvrhi::ShaderType::Compute;
		layoutDesc.bindings =
		{
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 0 ),
			nvrhi::BindingLayoutItem::RawBuffer_UAV( 1 )
		};
		m_BindingLayout = m_Device->createBindingLayout( layoutDesc );
		if( !m_BindingLayout )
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
		m_WarnedUnavailable = false;
	}

	return true;
}

bool ClothPass::EnsureGpuBuffers()
{
	if( m_Device == nullptr || !m_BindingLayout )
	{
		return false;
	}

	if( !m_PatchBuffer )
	{
		nvrhi::BufferDesc d;
		d.byteSize = MAX_SLOTS * sizeof( GxClothPatchGPU );
		d.debugName = "GxCloth/Patches";
		d.structStride = sizeof( GxClothPatchGPU );
		d.initialState = nvrhi::ResourceStates::ShaderResource;
		d.keepInitialState = true;
		m_PatchBuffer = m_Device->createBuffer( d );
		if( !m_PatchBuffer )
		{
			return false;
		}
	}

	if( !m_RestBuffer )
	{
		nvrhi::BufferDesc d;
		d.byteSize = MAX_SLOTS * MAX_VERTS_PER_SIDE * sizeof( GxClothRestVertGPU );
		d.debugName = "GxCloth/RestVerts";
		d.structStride = sizeof( GxClothRestVertGPU );
		d.initialState = nvrhi::ResourceStates::ShaderResource;
		d.keepInitialState = true;
		m_RestBuffer = m_Device->createBuffer( d );
		if( !m_RestBuffer )
		{
			return false;
		}
	}

	if( !m_StateBuffer )
	{
		nvrhi::BufferDesc d;
		d.byteSize = MAX_SLOTS * MAX_VERTS_PER_SIDE * 2 * 16;
		d.debugName = "GxCloth/StatePos";
		d.structStride = 16;
		d.canHaveUAVs = true;
		d.initialState = nvrhi::ResourceStates::UnorderedAccess;
		d.keepInitialState = true;
		m_StateBuffer = m_Device->createBuffer( d );
		if( !m_StateBuffer )
		{
			return false;
		}
	}

	if( !m_ClothIndexBuffer )
	{
		nvrhi::BufferDesc d;
		d.byteSize = MAX_SLOTS * MAX_IDX_PER_SLOT * sizeof( uint32 );
		d.debugName = "GxCloth/Indices";
		d.isIndexBuffer = true;
		d.format = nvrhi::Format::R32_UINT;
		d.initialState = nvrhi::ResourceStates::IndexBuffer;
		d.keepInitialState = true;
		m_ClothIndexBuffer = m_Device->createBuffer( d );
		if( !m_ClothIndexBuffer )
		{
			return false;
		}
	}

	for( int b = 0; b < NUM_FRAME_DATA; b++ )
	{
		if( !m_ClothVertBank[b] )
		{
			nvrhi::BufferDesc d;
			d.byteSize = MAX_SLOTS * MAX_VERTS_PER_SLOT * sizeof( idDrawVert );
			d.debugName = ( b == 0 ) ? "GxCloth/VertBank0" : ( ( b == 1 ) ? "GxCloth/VertBank1" : "GxCloth/VertBank2" );
			d.isVertexBuffer = true;
			d.canHaveUAVs = true;
			d.canHaveRawViews = true;
			d.initialState = nvrhi::ResourceStates::VertexBuffer;
			d.keepInitialState = true;
			m_ClothVertBank[b] = m_Device->createBuffer( d );
			if( !m_ClothVertBank[b] )
			{
				return false;
			}
		}

		if( !m_BindingSets[b] )
		{
			nvrhi::BindingSetDesc bsDesc;
			bsDesc.bindings =
			{
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 0, m_PatchBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, m_RestBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_UAV( 0, m_StateBuffer ),
				nvrhi::BindingSetItem::RawBuffer_UAV( 1, m_ClothVertBank[b] )
			};
			m_BindingSets[b] = m_Device->createBindingSet( bsDesc, m_BindingLayout );
			if( !m_BindingSets[b] )
			{
				return false;
			}
		}
	}

	if( m_PublishLive )
	{
		for( int s = 0; s < MAX_SLOTS; s++ )
		{
			if( m_Slots[s].handleFront == 0 )
			{
				gxBufferBinding_t initBind = {};
				initBind.vertexBuffer = m_ClothVertBank[0];
				initBind.indexBuffer = m_ClothIndexBuffer;
				initBind.vertexOffset = ( uint32 )( s * MAX_VERTS_PER_SLOT * sizeof( idDrawVert ) );
				initBind.indexOffset = ( uint32 )( s * MAX_IDX_PER_SLOT * sizeof( uint32 ) );
				initBind.numVerts = 4;
				initBind.numIndexes = 6;
				initBind.vertexStride = sizeof( idDrawVert );
				initBind.index32Bit = true;
				m_Slots[s].handleFront = R_GxRegisterBuffer( initBind );
				s_LiveSlotHandles[s][0].store( m_Slots[s].handleFront, std::memory_order_release );
			}
			if( m_Slots[s].handleBack == 0 )
			{
				gxBufferBinding_t initBind = {};
				initBind.vertexBuffer = m_ClothVertBank[0];
				initBind.indexBuffer = m_ClothIndexBuffer;
				initBind.vertexOffset = ( uint32 )( ( s * MAX_VERTS_PER_SLOT + MAX_VERTS_PER_SIDE ) * sizeof( idDrawVert ) );
				initBind.indexOffset = ( uint32 )( ( s * MAX_IDX_PER_SLOT + MAX_IDX_PER_SIDE ) * sizeof( uint32 ) );
				initBind.numVerts = 4;
				initBind.numIndexes = 6;
				initBind.vertexStride = sizeof( idDrawVert );
				initBind.index32Bit = true;
				m_Slots[s].handleBack = R_GxRegisterBuffer( initBind );
				s_LiveSlotHandles[s][1].store( m_Slots[s].handleBack, std::memory_order_release );
			}
		}
	}

	return true;
}

void ClothPass::UploadSlotIndices( nvrhi::ICommandList* commandList, int slotIdx, int cols, int rows )
{
	uint32 indices[MAX_IDX_PER_SLOT] = {};
	int idxCount = 0;

	// Front winding (A,B,D),(A,D,C) matching Doom 3 idPlane(v0,v1,v2) outward normal
	for( int j = 0; j < rows - 1; j++ )
	{
		for( int i = 0; i < cols - 1; i++ )
		{
			const uint32 a = ( uint32 )( j * cols + i );
			const uint32 b = a + 1u;
			const uint32 c = a + ( uint32 )cols;
			const uint32 d = c + 1u;

			indices[idxCount++] = a;
			indices[idxCount++] = b;
			indices[idxCount++] = d;
			indices[idxCount++] = a;
			indices[idxCount++] = d;
			indices[idxCount++] = c;
		}
	}

	// Back winding (A,D,B),(A,C,D) at MAX_IDX_PER_SIDE offset
	int backIdxCount = MAX_IDX_PER_SIDE;
	for( int j = 0; j < rows - 1; j++ )
	{
		for( int i = 0; i < cols - 1; i++ )
		{
			const uint32 a = ( uint32 )( j * cols + i );
			const uint32 b = a + 1u;
			const uint32 c = a + ( uint32 )cols;
			const uint32 d = c + 1u;

			indices[backIdxCount++] = a;
			indices[backIdxCount++] = d;
			indices[backIdxCount++] = b;
			indices[backIdxCount++] = a;
			indices[backIdxCount++] = c;
			indices[backIdxCount++] = d;
		}
	}

	const uint64 byteOffset = ( uint64 )slotIdx * ( uint64 )MAX_IDX_PER_SLOT * sizeof( uint32 );
	commandList->writeBuffer( m_ClothIndexBuffer, indices, sizeof( indices ), byteOffset );
}

void ClothPass::UploadSlotRestVerts( nvrhi::ICommandList* commandList, int slotIdx, const gxClothRestVertDesc_t* verts, int vertCount )
{
	GxClothRestVertGPU gpuVerts[MAX_VERTS_PER_SIDE] = {};
	for( int v = 0; v < vertCount; v++ )
	{
		gpuVerts[v].posInvMass[0] = verts[v].posLocal.x;
		gpuVerts[v].posInvMass[1] = verts[v].posLocal.y;
		gpuVerts[v].posInvMass[2] = verts[v].posLocal.z;
		gpuVerts[v].posInvMass[3] = verts[v].invMass;
		gpuVerts[v].uvFrontBack[0] = verts[v].uvFront.x;
		gpuVerts[v].uvFrontBack[1] = verts[v].uvFront.y;
		gpuVerts[v].uvFrontBack[2] = verts[v].uvBack.x;
		gpuVerts[v].uvFrontBack[3] = verts[v].uvBack.y;
	}
	const uint64 byteOffset = ( uint64 )slotIdx * ( uint64 )MAX_VERTS_PER_SIDE * sizeof( GxClothRestVertGPU );
	commandList->writeBuffer( m_RestBuffer, gpuVerts, ( size_t )vertCount * sizeof( GxClothRestVertGPU ), byteOffset );
}

bool ClothPass::PreViewUpdate( nvrhi::ICommandList* commandList, const viewDef_t* viewDef )
{
	if( commandList == nullptr || viewDef == NULL || viewDef->is2Dgui ||
			r_clothQuality.GetInteger() <= 0 || !R_ClothHasRegisteredPanels() )
	{
		return false;
	}

	const int frameSeq = viewDef->taaFrameCount;
	if( m_LastDispatchedFrame == frameSeq )
	{
		return false;
	}

	int planQuality = 0;
	bool planMatched = false;
	bool anyActive = false;
	gxClothSlotMeta_t localSlots[MAX_SLOTS] = {};
	gxClothRestVertDesc_t localRestVerts[MAX_SLOTS][MAX_VERTS_PER_SIDE];
	bool localHasRestVerts[MAX_SLOTS] = {};
	{
		idScopedCriticalSection lock( s_ClothMutex );
		EnsureFramePlansInited();
		const gxClothFramePlan_t& plan = s_FramePlans[frameSeq & ( GX_CLOTH_FRAME_RING - 1 )];
		if( plan.frameSeq == frameSeq )
		{
			planMatched = true;
			planQuality = plan.quality;
			if( planQuality > 0 )
			{
				for( int s = 0; s < MAX_SLOTS; s++ )
				{
					if( !plan.slots[s].active )
					{
						continue;
					}
					anyActive = true;
					localSlots[s] = plan.slots[s];
					const bool needUpload = ( !m_Slots[s].restUploaded || m_Slots[s].boundPanelId != plan.slots[s].panelId );
					if( needUpload )
					{
						const int vCount = plan.slots[s].cols * plan.slots[s].rows;
						if( plan.slots[s].hasRestVerts )
						{
							memcpy( localRestVerts[s], plan.slotVerts[s], ( size_t )vCount * sizeof( gxClothRestVertDesc_t ) );
							localHasRestVerts[s] = true;
						}
						else
						{
							// Fallback if ClothPass was reset by ClearCaches between R_ClothAdmitView and PreViewUpdate
							const int pIdx = ClothPanelIndexFromId( plan.slots[s].panelId );
							if( pIdx >= 0 && s_Panels[pIdx].active && s_Panels[pIdx].panelId == plan.slots[s].panelId )
							{
								memcpy( localRestVerts[s], s_Panels[pIdx].desc.verts, ( size_t )vCount * sizeof( gxClothRestVertDesc_t ) );
								localHasRestVerts[s] = true;
							}
						}
					}
				}
			}
		}
	}

	if( !planMatched )
	{
		return false;
	}
	if( planQuality <= 0 || !anyActive )
	{
		m_LastDispatchedFrame = frameSeq;
		return false;
	}

	if( !EnsurePipeline() || !EnsureGpuBuffers() )
	{
		return false;
	}

	const int writeBank = frameSeq % NUM_FRAME_DATA;
	const int viewTimeMs = viewDef->renderView.time[0];
	const int presetSubsteps = ( planQuality == 1 ) ? 6 : 12;

	GxClothPatchGPU patches[MAX_SLOTS] = {};
	int numDispatches = 0;

	for( int s = 0; s < MAX_SLOTS; s++ )
	{
		const gxClothSlotMeta_t& src = localSlots[s];
		if( !src.active )
		{
			continue;
		}

		slotRuntime_t& rt = m_Slots[s];
		const int vCount = src.cols * src.rows;
		const int triIdxCount = ( src.cols - 1 ) * ( src.rows - 1 ) * 6;

		if( !rt.indexUploaded || rt.uploadedCols != src.cols || rt.uploadedRows != src.rows )
		{
			UploadSlotIndices( commandList, s, src.cols, src.rows );
			rt.uploadedCols = src.cols;
			rt.uploadedRows = src.rows;
			rt.indexUploaded = true;
			rt.lastWriteBank = -1;
			rt.lastWriteFrame = -1;
			rt.lastVertOffsetFront = 0;
			rt.lastVertOffsetBack = 0;
			rt.lastNumVerts = 0;
		}

		const bool panelChanged = ( !rt.restUploaded || rt.boundPanelId != src.panelId );
		if( panelChanged )
		{
			rt.lastWriteBank = -1;
			rt.lastWriteFrame = -1;
			rt.lastVertOffsetFront = 0;
			rt.lastVertOffsetBack = 0;
			rt.lastNumVerts = 0;
			if( !localHasRestVerts[s] )
			{
				rt.hasValidState = false;
				continue;
			}
			UploadSlotRestVerts( commandList, s, localRestVerts[s], vCount );
			rt.boundPanelId = src.panelId;
			rt.restUploaded = true;
			rt.hasValidState = false;
			if( m_PublishLive )
			{
				s_SlotRestUploadedPanelId[s].store( src.panelId, std::memory_order_release );
			}
		}

		const idVec3 rootWorld = src.origin + src.axis * src.rootLocal;
		const int dtMs = rt.hasValidState ? ( viewTimeMs - rt.lastSimTimeMs ) : 0;
		const bool rootTele = rt.hasValidState && ( ( rootWorld - rt.lastRootWorld ).Length() > 64.0f );
		const bool hitchOrRewind = rt.hasValidState && ( dtMs < 0 || dtMs > 250 );
		const bool reset = ( !rt.hasValidState || src.resetRequested || viewDef->invalidateHistory || rootTele || hitchOrRewind );
		const bool frozen = ( !reset && dtMs == 0 );

		float dtSec = 1.0f / 60.0f;
		int substeps = 1;
		float prevH = 1.0f / ( 60.0f * ( float )presetSubsteps );
		if( !reset && !frozen )
		{
			const int simDtMs = Min( dtMs, 34 );
			dtSec = ( float )simDtMs * 0.001f;
			substeps = idMath::ClampInt( 1, presetSubsteps, ( int )idMath::Ceil( 60.0f * ( float )presetSubsteps * dtSec ) );
			prevH = ( rt.previousH > 1e-5f ) ? rt.previousH : ( dtSec / ( float )substeps );
		}

		const float h = dtSec / ( float )substeps;
		const idVec3 gravLocal = src.axis.Transpose() * idVec3( 0.0f, 0.0f, -1066.0f );
		const idVec3 windLocal = src.axis.Transpose() * src.windWorld;
		const idVec3 rootDelta = ( rt.hasValidState && !reset )
								 ? ( src.axis.Transpose() * ( rt.lastOrigin - src.origin ) )
								 : vec3_origin;

		GxClothPatchGPU& gp = patches[numDispatches++];
		gp.dims[0] = ( uint32 )src.cols;
		gp.dims[1] = ( uint32 )src.rows;
		gp.dims[2] = ( uint32 )vCount;
		gp.dims[3] = ( uint32 )substeps;

		gp.offsets[0] = ( uint32 )( s * MAX_VERTS_PER_SLOT * sizeof( idDrawVert ) );
		gp.offsets[1] = ( uint32 )( ( s * MAX_VERTS_PER_SLOT + MAX_VERTS_PER_SIDE ) * sizeof( idDrawVert ) );
		gp.offsets[2] = src.hasBackSide ? 1u : 0u;
		gp.offsets[3] = reset ? 1u : 0u;

		gp.stateInfo[0] = ( uint32 )( s * MAX_VERTS_PER_SIDE );
		gp.stateInfo[1] = ( uint32 )src.numCapsules;
		gp.stateInfo[2] = frozen ? 1u : 0u;
		gp.stateInfo[3] = 0u;

		gp.scalars[0] = dtSec;
		gp.scalars[1] = prevH;
		gp.scalars[2] = src.bendCompliance;
		gp.scalars[3] = src.envelopeR;

		gp.gravity[0] = gravLocal.x;
		gp.gravity[1] = gravLocal.y;
		gp.gravity[2] = gravLocal.z;
		gp.gravity[3] = 0.0f;

		gp.wind[0] = windLocal.x;
		gp.wind[1] = windLocal.y;
		gp.wind[2] = windLocal.z;
		gp.wind[3] = 0.0f;

		gp.rootLocal[0] = src.rootLocal.x;
		gp.rootLocal[1] = src.rootLocal.y;
		gp.rootLocal[2] = src.rootLocal.z;
		gp.rootLocal[3] = 0.0f;

		gp.rootDelta[0] = rootDelta.x;
		gp.rootDelta[1] = rootDelta.y;
		gp.rootDelta[2] = rootDelta.z;
		gp.rootDelta[3] = 0.0f;

		for( int c = 0; c < src.numCapsules; c++ )
		{
			const gxClothCapsule_t& curCap = src.capsules[c];
			const gxClothCapsule_t& prevCap = ( !reset && c < rt.numPrevCapsules ) ? rt.prevCapsulesWorld[c] : curCap;
			TransformCapsuleToLocal( prevCap, src.origin, src.axis, gp.capsules[c].a0, gp.capsules[c].b0, curCap.radius, 0.5f );
			TransformCapsuleToLocal( curCap, src.origin, src.axis, gp.capsules[c].a1, gp.capsules[c].b1, 0.0f, 0.0f );
			rt.prevCapsulesWorld[c] = curCap;
		}
		rt.numPrevCapsules = src.numCapsules;
		rt.lastSimFrame = frameSeq;
		rt.lastSimTimeMs = viewTimeMs;
		rt.previousH = frozen ? rt.previousH : h;
		if( reset && frozen )
		{
			rt.previousH = h;
		}
		const bool canAttachPrev = rt.hasValidState && !reset
								   && rt.lastWriteBank >= 0 && rt.lastWriteBank != writeBank
								   && rt.lastWriteFrame == ( frameSeq - 1 )
								   && rt.lastNumVerts == ( uint32 )vCount
								   && m_ClothVertBank[rt.lastWriteBank] != nullptr;
		rt.lastOrigin = src.origin;
		rt.lastAxis = src.axis;
		rt.lastRootWorld = rootWorld;
		rt.hasValidState = true;

		if( rt.handleFront != 0 )
		{
			gxBufferBinding_t fb = {};
			fb.vertexBuffer = m_ClothVertBank[writeBank];
			fb.indexBuffer = m_ClothIndexBuffer;
			fb.vertexOffset = gp.offsets[0];
			fb.indexOffset = ( uint32 )( s * MAX_IDX_PER_SLOT * sizeof( uint32 ) );
			fb.numVerts = ( uint32 )vCount;
			fb.numIndexes = ( uint32 )triIdxCount;
			fb.vertexStride = sizeof( idDrawVert );
			fb.index32Bit = true;
			if( canAttachPrev )
			{
				fb.prevVertexBuffer = m_ClothVertBank[rt.lastWriteBank];
				fb.prevVertexOffset = rt.lastVertOffsetFront;
				fb.hasPrevVertexBuffer = true;
			}
			R_GxUpdateBuffer( rt.handleFront, fb );
		}
		if( src.hasBackSide && rt.handleBack != 0 )
		{
			gxBufferBinding_t bb = {};
			bb.vertexBuffer = m_ClothVertBank[writeBank];
			bb.indexBuffer = m_ClothIndexBuffer;
			bb.vertexOffset = gp.offsets[1];
			bb.indexOffset = ( uint32 )( ( s * MAX_IDX_PER_SLOT + MAX_IDX_PER_SIDE ) * sizeof( uint32 ) );
			bb.numVerts = ( uint32 )vCount;
			bb.numIndexes = ( uint32 )triIdxCount;
			bb.vertexStride = sizeof( idDrawVert );
			bb.index32Bit = true;
			if( canAttachPrev )
			{
				bb.prevVertexBuffer = m_ClothVertBank[rt.lastWriteBank];
				bb.prevVertexOffset = rt.lastVertOffsetBack;
				bb.hasPrevVertexBuffer = true;
			}
			R_GxUpdateBuffer( rt.handleBack, bb );
		}
		rt.lastWriteBank = writeBank;
		rt.lastWriteFrame = frameSeq;
		rt.lastVertOffsetFront = gp.offsets[0];
		rt.lastVertOffsetBack = gp.offsets[1];
		rt.lastNumVerts = ( uint32 )vCount;
	}

	if( numDispatches <= 0 )
	{
		m_LastDispatchedFrame = frameSeq;
		return false;
	}

	commandList->writeBuffer( m_PatchBuffer, patches, ( size_t )numDispatches * sizeof( GxClothPatchGPU ), 0 );

	nvrhi::ComputeState state;
	state.pipeline = m_Pso;
	state.bindings = { m_BindingSets[writeBank] };
	commandList->setComputeState( state );
	commandList->dispatch( ( uint32 )numDispatches, 1u, 1u );

	m_LastDispatchedFrame = frameSeq;
	return true;
}

bool ClothPass::DispatchDirectForTest( int slotIdx,
									   int cols,
									   int rows,
									   bool hasBackSide,
									   const gxClothRestVertDesc_t* restVerts,
									   const idVec3& rootLocal,
									   float envelopeR,
									   float bendCompliance,
									   const idVec3& gravityLocal,
									   const idVec3& windLocal,
									   float dt,
									   float previousH,
									   int substeps,
									   bool resetToRest,
									   bool frozen,
									   const gxClothCapsule_t* capsulesLocal,
									   const gxClothCapsule_t* prevCapsulesLocal,
									   int numCapsules,
									   idDrawVert* outFrontVerts,
									   idDrawVert* outBackVerts )
{
	if( m_Device == nullptr || slotIdx < 0 || slotIdx >= MAX_SLOTS ||
			cols < 2 || rows < 2 || cols * rows > MAX_VERTS_PER_SIDE ||
			!EnsurePipeline() || !EnsureGpuBuffers() )
	{
		return false;
	}

	const int vCount = cols * rows;
	nvrhi::CommandListHandle cl = m_Device->createCommandList();
	nvrhi::BufferDesc rdDesc;
	rdDesc.byteSize = MAX_VERTS_PER_SLOT * sizeof( idDrawVert );
	rdDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
	rdDesc.debugName = "GxCloth/TestReadback";
	nvrhi::BufferHandle readbackBuf = m_Device->createBuffer( rdDesc );
	if( !cl || !readbackBuf )
	{
		return false;
	}

	GxClothPatchGPU gp = {};
	gp.dims[0] = ( uint32 )cols;
	gp.dims[1] = ( uint32 )rows;
	gp.dims[2] = ( uint32 )vCount;
	gp.dims[3] = ( uint32 )Max( 1, substeps );
	gp.offsets[0] = ( uint32 )( slotIdx * MAX_VERTS_PER_SLOT * sizeof( idDrawVert ) );
	gp.offsets[1] = ( uint32 )( ( slotIdx * MAX_VERTS_PER_SLOT + MAX_VERTS_PER_SIDE ) * sizeof( idDrawVert ) );
	gp.offsets[2] = hasBackSide ? 1u : 0u;
	gp.offsets[3] = resetToRest ? 1u : 0u;
	gp.stateInfo[0] = ( uint32 )( slotIdx * MAX_VERTS_PER_SIDE );
	gp.stateInfo[1] = ( uint32 )idMath::ClampInt( 0, GX_CLOTH_MAX_CAPSULES, numCapsules );
	gp.stateInfo[2] = frozen ? 1u : 0u;
	gp.scalars[0] = dt;
	gp.scalars[1] = previousH;
	gp.scalars[2] = bendCompliance;
	gp.scalars[3] = envelopeR;
	gp.gravity[0] = gravityLocal.x;
	gp.gravity[1] = gravityLocal.y;
	gp.gravity[2] = gravityLocal.z;
	gp.wind[0] = windLocal.x;
	gp.wind[1] = windLocal.y;
	gp.wind[2] = windLocal.z;
	gp.rootLocal[0] = rootLocal.x;
	gp.rootLocal[1] = rootLocal.y;
	gp.rootLocal[2] = rootLocal.z;

	for( uint32 c = 0; c < gp.stateInfo[1]; c++ )
	{
		const gxClothCapsule_t& cur = capsulesLocal[c];
		const gxClothCapsule_t& prv = ( prevCapsulesLocal != NULL ) ? prevCapsulesLocal[c] : cur;
		gp.capsules[c].a0[0] = prv.aWorld.x;
		gp.capsules[c].a0[1] = prv.aWorld.y;
		gp.capsules[c].a0[2] = prv.aWorld.z;
		gp.capsules[c].a0[3] = cur.radius;
		gp.capsules[c].b0[0] = prv.bWorld.x;
		gp.capsules[c].b0[1] = prv.bWorld.y;
		gp.capsules[c].b0[2] = prv.bWorld.z;
		gp.capsules[c].b0[3] = 0.5f;
		gp.capsules[c].a1[0] = cur.aWorld.x;
		gp.capsules[c].a1[1] = cur.aWorld.y;
		gp.capsules[c].a1[2] = cur.aWorld.z;
		gp.capsules[c].b1[0] = cur.bWorld.x;
		gp.capsules[c].b1[1] = cur.bWorld.y;
		gp.capsules[c].b1[2] = cur.bWorld.z;
	}

	cl->open();
	UploadSlotRestVerts( cl.Get(), slotIdx, restVerts, vCount );
	cl->writeBuffer( m_PatchBuffer, &gp, sizeof( gp ), 0 );

	nvrhi::ComputeState state;
	state.pipeline = m_Pso;
	state.bindings = { m_BindingSets[0] };
	cl->setComputeState( state );
	cl->dispatch( 1u, 1u, 1u );

	cl->copyBuffer( readbackBuf, 0, m_ClothVertBank[0], gp.offsets[0], MAX_VERTS_PER_SLOT * sizeof( idDrawVert ) );
	cl->close();
	m_Device->executeCommandList( cl );
	m_Device->waitForIdle();

	const void* mapped = m_Device->mapBuffer( readbackBuf, nvrhi::CpuAccessMode::Read );
	if( mapped == nullptr )
	{
		return false;
	}
	const idDrawVert* srcVerts = static_cast<const idDrawVert*>( mapped );
	if( outFrontVerts != nullptr )
	{
		memcpy( outFrontVerts, srcVerts, ( size_t )vCount * sizeof( idDrawVert ) );
	}
	if( hasBackSide && outBackVerts != nullptr )
	{
		memcpy( outBackVerts, srcVerts + MAX_VERTS_PER_SIDE, ( size_t )vCount * sizeof( idDrawVert ) );
	}
	m_Device->unmapBuffer( readbackBuf );
	return true;
}

static bool TestComputeDijkstraEnvelope( int cols, int rows, const idVec3* pos, const bool* pinned, const idVec3& rootLocal, float& outB, float& outR )
{
	const int n = cols * rows;
	float dist[GX_CLOTH_MAX_GRID_VERTS];
	bool visited[GX_CLOTH_MAX_GRID_VERTS] = {};
	for( int i = 0; i < n; i++ )
	{
		dist[i] = pinned[i] ? ( pos[i] - rootLocal ).Length() : 1e30f;
	}

	for( int iter = 0; iter < n; iter++ )
	{
		int u = -1;
		float best = 1e30f;
		for( int k = 0; k < n; k++ )
		{
			if( !visited[k] && dist[k] < best )
			{
				best = dist[k];
				u = k;
			}
		}
		if( u < 0 || best >= 1e29f )
		{
			break;
		}
		visited[u] = true;

		const int ui = u % cols;
		const int uj = u / cols;
		static const int dx[4] = { -1, 1, 0, 0 };
		static const int dy[4] = { 0, 0, -1, 1 };
		for( int dir = 0; dir < 4; dir++ )
		{
			const int vi = ui + dx[dir];
			const int vj = uj + dy[dir];
			if( vi >= 0 && vi < cols && vj >= 0 && vj < rows )
			{
				const int v = vj * cols + vi;
				const float edgeLen = ( pos[v] - pos[u] ).Length();
				if( dist[u] + edgeLen < dist[v] )
				{
					dist[v] = dist[u] + edgeLen;
				}
			}
		}
	}

	float maxB = 0.0f;
	for( int i = 0; i < n; i++ )
	{
		if( dist[i] >= 1e29f )
		{
			return false;
		}
		maxB = Max( maxB, dist[i] );
	}
	outB = maxB;
	outR = Min( 256.0f, idMath::Ceil( 1.25f * maxB + 16.5f ) );
	return ( maxB + 16.5f <= 256.0f );
}

CONSOLE_COMMAND( gxClothTest, "self-test GX1/GX1-2/GX1-3 XPBD cloth compute, near-cloth exemption, audit snap, and idle release", NULL )
{
	if( deviceManager == nullptr || deviceManager->GetDevice() == nullptr )
	{
		common->Warning( "gxClothTest: FAIL (no NVRHI device)" );
		return;
	}

	// 1. Validate Banner 64x4x96 u Dijkstra envelope: B = 128, R = 177
	idVec3 bannerPos[256];
	bool bannerPinned[256] = {};
	for( int j = 0; j < 16; j++ )
	{
		for( int i = 0; i < 16; i++ )
		{
			const int idx = j * 16 + i;
			bannerPos[idx].Set( 2.0f, -32.0f + 64.0f * ( float )i / 15.0f, 96.0f - 96.0f * ( float )j / 15.0f );
			bannerPinned[idx] = ( j == 0 );
		}
	}
	float bannerB = 0.0f, bannerR = 0.0f;
	const bool bannerEnvOk = TestComputeDijkstraEnvelope( 16, 16, bannerPos, bannerPinned, idVec3( 2.0f, 0.0f, 96.0f ), bannerB, bannerR ) &&
							  idMath::Fabs( bannerB - 128.0f ) < 1e-3f && idMath::Fabs( bannerR - 177.0f ) < 1e-3f;

	// 2. Validate GX1-3 admission: near cloth exempt from pixel cap; quality=0 admits 0
	gxClothAdmitCandidate_t nearCand[2] =
	{
		{ 0, 1, 150.0f, 2073600.0f }, // nearest fills entire 1080p screen (> 524,288 cap)
		{ 1, 2, 200.0f, 80000.0f }
	};
	int pref[GX_CLOTH_MAX_REGISTERED];
	for( int i = 0; i < GX_CLOTH_MAX_REGISTERED; i++ )
	{
		pref[i] = -1;
	}
	bool takenOff[GX_CLOTH_MAX_SLOTS] = {};
	bool takenFull[GX_CLOTH_MAX_SLOTS] = {};
	int outOff[2] = {}, outFull[2] = {};
	const int admOff = GxClothSelectSlotsForView( 2, nearCand, 0, pref, NULL, takenOff, outOff );
	const int admFull = GxClothSelectSlotsForView( 2, nearCand, 2, pref, NULL, takenFull, outFull );
	const bool admitNearOk = ( admOff == 0 ) && ( admFull >= 1 ) && ( outFull[0] == 0 ) && ( outFull[1] == -1 );

	// 3. Build GX1.md section 5 16x16 wind oracle fixture & run GPU XPBD solve (dt = 1/60, 4 substeps)
	gxClothRestVertDesc_t restVerts[256] = {};
	float vertArea[256] = {};
	for( int j = 0; j < 16; j++ )
	{
		for( int i = 0; i < 16; i++ )
		{
			const int idx = j * 16 + i;
			restVerts[idx].posLocal.Set( 0.0f, 2.0f * ( float )i, -2.0f * ( float )j );
			restVerts[idx].uvFront.Set( ( float )i / 15.0f, ( float )j / 15.0f );
			restVerts[idx].uvBack.Set( 1.0f - ( float )i / 15.0f, ( float )j / 15.0f );
		}
	}
	for( int j = 0; j < 15; j++ )
	{
		for( int i = 0; i < 15; i++ )
		{
			const int a = j * 16 + i;
			const int b = a + 1;
			const int c = a + 16;
			const int d = c + 1;
			const float qa = 0.25f * ( ( restVerts[b].posLocal - restVerts[a].posLocal ).Cross( restVerts[d].posLocal - restVerts[a].posLocal ).Length() +
									   ( restVerts[d].posLocal - restVerts[a].posLocal ).Cross( restVerts[c].posLocal - restVerts[a].posLocal ).Length() ) * 0.5f;
			vertArea[a] += qa;
			vertArea[b] += qa;
			vertArea[c] += qa;
			vertArea[d] += qa;
		}
	}
	const float density = 1.0f / 256.0f;
	for( int j = 0; j < 16; j++ )
	{
		for( int i = 0; i < 16; i++ )
		{
			const int idx = j * 16 + i;
			restVerts[idx].invMass = ( j == 0 ) ? 0.0f : ( 1.0f / ( density * vertArea[idx] ) );
		}
	}

	nvrhi::IDevice* dev = deviceManager->GetDevice();
	idDrawVert frontOut[256] = {};
	idDrawVert backOut[256] = {};
	idVec3 hem( 0.0f, 0.0f, 0.0f );
	bool simPhysicsOk = false;
	bool frozenOk = false;
	bool auditOk = false;
	{
		ClothPass pass( dev, false );
		const bool gpuStepOk = pass.DispatchDirectForTest(
			0, 16, 16, true, restVerts, idVec3( 0.0f, 16.0f, 0.0f ), 80.0f, 1.0f / 512.0f,
			idVec3( 0.0f, 0.0f, -1066.0f ), idVec3( 96.0f, 0.0f, 0.0f ),
			1.0f / 60.0f, 1.0f / 240.0f, 4, true, false, NULL, NULL, 0, frontOut, backOut );

		hem = frontOut[15 * 16 + 8].xyz;
		const idVec3 hemNrm = frontOut[15 * 16 + 8].GetNormal();
		const idVec3 backNrm = backOut[15 * 16 + 8].GetNormal();
		simPhysicsOk = gpuStepOk &&
					   ( ( frontOut[8].xyz - restVerts[8].posLocal ).Length() < 1e-4f ) &&
					   hem.x > 0.01f && !std::isnan( hem.x ) && !std::isinf( hem.x ) &&
					   hemNrm.Length() > 0.5f && ( hemNrm * backNrm ) < -0.5f &&
					   ( ( hem - backOut[15 * 16 + 8].xyz ).Length() < 1e-4f );

		// 4. Frozen pause step keeps identical vertex positions (zero gravity drift)
		idDrawVert frozenOut[256] = {};
		frozenOk = pass.DispatchDirectForTest(
			0, 16, 16, false, restVerts, idVec3( 0.0f, 16.0f, 0.0f ), 80.0f, 1.0f / 512.0f,
			idVec3( 0.0f, 0.0f, -1066.0f ), idVec3( 96.0f, 0.0f, 0.0f ),
			1.0f / 60.0f, 1.0f / 240.0f, 4, false, true, NULL, NULL, 0, frozenOut, NULL ) &&
			( ( frozenOut[15 * 16 + 8].xyz - hem ).Length() < 1e-5f );

		// 5. Kind-3 envelope audit snaps cleanly to rest pose instead of producing NaN or zero-area tris
		idDrawVert auditOut[256] = {};
		auditOk = pass.DispatchDirectForTest(
			0, 16, 16, false, restVerts, idVec3( 0.0f, 16.0f, 0.0f ), 1.0f, 1.0f / 512.0f,
			idVec3( 0.0f, 0.0f, -1066.0f ), idVec3( 0.0f, 0.0f, 0.0f ),
			1.0f / 60.0f, 1.0f / 240.0f, 4, true, false, NULL, NULL, 0, auditOut, NULL ) &&
			( ( auditOut[15 * 16 + 8].xyz - restVerts[15 * 16 + 8].posLocal ).Length() < 1e-4f );

		pass.ReleaseGpuResources();
	}
	dev->waitForIdle();
	dev->runGarbageCollection();

	const bool allPass = bannerEnvOk && admitNearOk && simPhysicsOk && frozenOk && auditOk;
	common->Printf( "gxClothTest: bannerEnv(B=%.1f,R=%.0f)=%s nearAdmit=%s gpuSim(hem=%.5f,%.5f,%.5f)=%s frozen=%s auditSnap=%s -> %s\n",
					bannerB, bannerR, bannerEnvOk ? "OK" : "FAIL",
					admitNearOk ? "OK" : "FAIL",
					hem.x, hem.y, hem.z, simPhysicsOk ? "OK" : "FAIL",
					frozenOk ? "OK" : "FAIL",
					auditOk ? "OK" : "FAIL",
					allPass ? "PASS" : "FAIL" );
}
