//puncho - SA3-F (R-SA3-3 to R-SA3-11, R-SA3-27; D-49): the listener-rooted flood, the losses and the eight s_occlusion cvars
#include "precompiled.h"
#pragma hdrstop

#include "snd_local.h"	//puncho - SA3-E: the emitter targets and the world's hook-owned pointer
#include "snd_acoustics.h"
#include "snd_occlusion.h"

/*
===============================================================================

	Nothing in this file runs on a map with no bake: no idSoundOcclusion exists there. Its one cost on every map is the
	registration of the eight cvars below at start-up.

	The flood is a function of the listener's position and area, the portal states, the five loss cvars (a change of
	any is a dirty frame) and the largest range asked of it in this flood, whatever the order of the asks. Its orders
	are all by content: the roots in the order of the listener area's edges, a label's children in the order of its
	area's edges (SB3's order, GetPortal's), labels numbered in the order they are made, and heap ties broken by that
	number, so no two entries ever compare equal. No pointer value or hash order is read.

===============================================================================
*/

//puncho - R-SA3-9, R-SA3-10, R-SA3-27 and R-SA3-13's cutoff floor and muffle: read once per gated frame by BeginFrame,
// never by the flood or the helpers. None changes a bake; none is saved or sent
idCVar s_occlusionRoutes( "s_occlusionRoutes", "3", CVAR_SOUND | CVAR_INTEGER, "routes kept per sound on a baked map", 1, 3, idCmdSystem::ArgCompletion_Integer<1, 3> );
//puncho - SA3-E (DR-194): ranges are enforced on cvar sets, with no per-resolve checks
idCVar s_occlusionShutLow( "s_occlusionShutLow", "6", CVAR_SOUND | CVAR_FLOAT, "dB a shut portal with no door record takes off the low band (400 Hz) on a baked map", 0.0f, 60.0f );
idCVar s_occlusionShutMid( "s_occlusionShutMid", "12", CVAR_SOUND | CVAR_FLOAT, "dB a shut portal with no door record takes off the mid band (2.5 kHz) on a baked map", 0.0f, 60.0f );
idCVar s_occlusionShutHigh( "s_occlusionShutHigh", "24", CVAR_SOUND | CVAR_FLOAT, "dB a shut portal with no door record takes off the high band (15 kHz) on a baked map", 0.0f, 60.0f );
idCVar s_occlusionBendScale( "s_occlusionBendScale", "1.0", CVAR_SOUND | CVAR_FLOAT, "scale of the loss a route takes where it bends at a portal on a baked map", 0.0f, 4.0f );
idCVar s_occlusionMaxLossDb( "s_occlusionMaxLossDb", "60", CVAR_SOUND | CVAR_FLOAT, "largest loss in dB of any band of a route on a baked map", 0.0f, 120.0f );
idCVar s_occlusionMinCutoff( "s_occlusionMinCutoff", "250", CVAR_SOUND | CVAR_FLOAT, "lowest cutoff in Hz of the occlusion low-pass on a baked map", 20.0f, 6124.0f );
//puncho - SA3-E (DR-206): live fit control; changes no flood label
idCVar s_occlusionMuffle( "s_occlusionMuffle", "2", CVAR_SOUND | CVAR_FLOAT, "fraction of a route's mid-band loss the occlusion low-pass reproduces on a baked map", 0.0f, 2.0f );

//puncho - SA3-E (R-SA3-25, DR-193): natural alignment, indexed by the emitter's current index
struct sndOccLogSlot_t
{
	const idSoundEmitterLocal*	owner;
	sndOccLogVoice_t				record;
	uint32							frame;
	uint32							pad;
};
compile_time_assert( sizeof( sndOccLogSlot_t ) == 32 );

static const int	SND_OCC_MAX_HOPS = 10;			// today's MAX_PORTAL_TRACE_DEPTH (snd_world.cpp): a label of 10 hops has no child
static const int	SND_OCC_MAX_SETTLED = 3;		// R-SA3-7 step 3: settled labels per area
static const int	SND_OCC_NO_AREA = -2;			// D-49: an area no listener has (listener.area is -1 or a valid area)
static const int	SND_OCC_SHUT_BITS = PS_BLOCK_VIEW | PS_BLOCK_AIR;	// today's shut test; PS_BLOCK_LOCATION alone is open
static const float	SND_OCC_DOORWAY_NEAR = 8.0f;	// R-SA3-11, units: no loss this close to a shut opening with no door
static const float	SND_OCC_DOORWAY_RAMP = 24.0f;	// units over which the loss comes back in full
static const float	SND_OCC_MIN_SEGMENT = 1.0f;		// DR-183, units: a shorter segment has no direction of its own

// R-SA3-10: the bend table, inferred after the UTD curve of SA04.10; linear between rows, low / mid / high dB
static const int	SND_OCC_BEND_ROWS = 6;
static const float	sndOccBendDeg[ SND_OCC_BEND_ROWS ] = { 0.0f, 30.0f, 60.0f, 90.0f, 120.0f, 180.0f };
static const float	sndOccBendDb[ SND_OCC_BEND_ROWS ][ 3 ] =
{
	{ 0.0f, 0.0f, 0.0f },
	{ 0.5f, 1.5f, 3.0f },
	{ 1.5f, 4.0f, 7.0f },
	{ 3.0f, 7.0f, 11.0f },
	{ 4.5f, 9.0f, 14.0f },
	{ 6.0f, 12.0f, 18.0f }
};

/*
========================
SndOcc_HeapLess

Ties go to the label made first, so the pop order is fixed by the labels alone.
========================
*/
static ID_INLINE bool SndOcc_HeapLess( const sndOccHeapEntry_t& a, const sndOccHeapEntry_t& b )
{
	return ( a.dist < b.dist ) || ( a.dist == b.dist && a.label < b.label );
}

/*
========================
SndOcc_HeapPush

The heap holds at most every label of the pool, so it never overflows.
========================
*/
static void SndOcc_HeapPush( sndOccHeapEntry_t* heap, int& numHeap, const float dist, const int label )
{
	assert( numHeap < SND_OCC_MAX_LABELS );
	sndOccHeapEntry_t entry;
	entry.dist = dist;
	entry.label = label;
	int i = numHeap++;
	while( i > 0 )
	{
		const int up = ( i - 1 ) >> 1;
		if( !SndOcc_HeapLess( entry, heap[up] ) )
		{
			break;
		}
		heap[i] = heap[up];
		i = up;
	}
	heap[i] = entry;
}

/*
========================
SndOcc_HeapPop

Removes and returns the label of least dist.
========================
*/
static int SndOcc_HeapPop( sndOccHeapEntry_t* heap, int& numHeap )
{
	assert( numHeap > 0 );
	const int top = heap[0].label;
	const sndOccHeapEntry_t last = heap[--numHeap];
	int i = 0;
	for( ;; )
	{
		int down = 2 * i + 1;
		if( down >= numHeap )
		{
			break;
		}
		if( down + 1 < numHeap && SndOcc_HeapLess( heap[down + 1], heap[down] ) )
		{
			down++;
		}
		if( !SndOcc_HeapLess( heap[down], last ) )
		{
			break;
		}
		heap[i] = heap[down];
		i = down;
	}
	heap[i] = last;		// with the heap now empty this writes the freed slot 0, which nothing reads
	return top;
}

/*
========================
SndOcc_SlideIntoWinding

The slide of idSoundWorldLocal::ResolveOrigin (snd_world.cpp), alone and unchanged: a point on q's plane outside one of
the winding's edges is moved onto that edge's line, edge by edge in the winding's order. The one slide the roots and
SlideOntoPortal share (D-49).
========================
*/
static void SndOcc_SlideIntoWinding( const sndPortalEdge_t& q, idVec3& point )
{
	const idWinding& w = *q.w;
	const int numPoints = w.GetNumPoints();
	for( int i = 0; i < numPoints; i++ )
	{
		const int j = ( i + 1 ) % numPoints;
		const idVec3 edgeDir = w[j].ToVec3() - w[i].ToVec3();
		idVec3 edgeNormal;
		edgeNormal.Cross( q.plane.Normal(), edgeDir );
		float d = edgeNormal * ( point - w[j].ToVec3() );
		if( d > 0.0f )
		{
			const float div = edgeNormal.Normalize();
			d /= div;
			point -= d * edgeNormal;
		}
	}
}

/*
========================
SndOcc_NearestOnWinding

R-SA3-7 step 4: the point of q's winding nearest p. The projection onto q's plane when it lies inside the winding, else
the nearest point of the winding's edges, the first edge kept on equal distances.
========================
*/
static idVec3 SndOcc_NearestOnWinding( const sndPortalEdge_t& q, const idVec3& p )
{
	const idWinding& w = *q.w;
	const idVec3 projected = p - q.plane.Distance( p ) * q.plane.Normal();
	if( w.PointInside( q.plane.Normal(), projected, 0.0f ) )
	{
		return projected;
	}
	const int numPoints = w.GetNumPoints();
	idVec3 nearest = w[0].ToVec3();
	float nearestSqr = ( p - nearest ).LengthSqr();
	for( int i = 0; i < numPoints; i++ )
	{
		const idVec3& a = w[i].ToVec3();
		const idVec3 edge = w[( i + 1 ) % numPoints].ToVec3() - a;
		const float edgeSqr = edge.LengthSqr();
		const float t = ( edgeSqr > 0.0f ) ? idMath::ClampFloat( 0.0f, 1.0f, ( ( p - a ) * edge ) / edgeSqr ) : 0.0f;
		const idVec3 onEdge = a + t * edge;
		const float onEdgeSqr = ( p - onEdge ).LengthSqr();
		if( onEdgeSqr < nearestSqr )
		{
			nearest = onEdge;
			nearestSqr = onEdgeSqr;
		}
	}
	return nearest;
}

//puncho start - SA3-E (R-SA3-23): the hooks own only this world's occlusion and emitter targets
/*
========================
idSoundOcclusion::OnMapAcousticsLoaded
========================
*/
void idSoundOcclusion::OnMapAcousticsLoaded( idSoundWorldLocal& world, const idSoundAcoustics& acoustics )
{
	assert( world.occlusion == NULL );
	idSoundOcclusion* made = new( TAG_AUDIO ) idSoundOcclusion;
	if( made == NULL )
	{
		common->FatalError( "sound occlusion: %s: no memory for the object", acoustics.GetMapName() );
		return;
	}
	made->Init( acoustics );
	world.occlusion = made;
}

/*
========================
idSoundOcclusion::OnMapAcousticsFreed
========================
*/
void idSoundOcclusion::OnMapAcousticsFreed( idSoundWorldLocal& world )
{
	for( int i = 0; i < world.emitters.Num(); i++ )
	{
		world.emitters[i]->portalLossDb = 0.0f;
		world.emitters[i]->portalOcclusion = 0.0f;
	}
	delete world.occlusion;
	world.occlusion = NULL;
}
//puncho end

/*
========================
idSoundOcclusion::idSoundOcclusion
========================
*/
idSoundOcclusion::idSoundOcclusion()
{
	acoustics = NULL;
	block = NULL;
	labels = NULL;
	heap = NULL;
	slots = NULL;
	reverseEdge = NULL;
	numAreas = 0;
	numLabels = 0;
	numHeap = 0;
	stamp = 0;
	requested = 0.0f;
	lastListenerPos.Zero();
	lastListenerArea = SND_OCC_NO_AREA;
	capHit = false;
	capWarned = false;
	routes = 0;
	shutLossDb[0] = 0.0f;
	shutLossDb[1] = 0.0f;
	shutLossDb[2] = 0.0f;
	bendScale = 0.0f;
	maxLossDb = 0.0f;
	minCutoff = 0.0f;
	muffleScale = 0.0f;	//puncho - DR-206
	logSlots = NULL;		//puncho - SA3-E (R-SA3-25)
	numLogSlots = 0;
	logFrame = 0;
}

/*
========================
idSoundOcclusion::~idSoundOcclusion
========================
*/
idSoundOcclusion::~idSoundOcclusion()
{
	Mem_Free16( block );	SND_OCC_MIXER_ONLY( Mem_Free16( routeBlock ); Mem_Free16( roomBlock ); )	//puncho - WP-R3a12 R3a2 (C-R3-3); PB3: the room flood's
	Mem_Free( logSlots );	//puncho - SA3-E (R-SA3-25)
}

/*
========================
idSoundOcclusion::Init

C-SB82: the 64 KB pool, the 8 KB heap, 12 bytes per area and 4 bytes per directed edge in one block, inside the begin
hook at map load.
========================
*/
void idSoundOcclusion::Init( const idSoundAcoustics& acousticsIn )
{
	assert( block == NULL );
	acoustics = &acousticsIn;
	numAreas = acousticsIn.NumAreas();
	const int numEdges = acousticsIn.NumEdges();
	const int numPortals = acousticsIn.NumPortals();
	const size_t labelBytes = SND_OCC_MAX_LABELS * sizeof( sndOccLabel_t );
	const size_t heapBytes = SND_OCC_MAX_LABELS * sizeof( sndOccHeapEntry_t );
	const size_t slotBytes = ( size_t )numAreas * sizeof( sndOccAreaSlot_t );
	// the build of the reverse-edge table holds one int32 per double portal for a moment, at the front of the block,
	// where the pool, the heap and the slots are written only after it: the block grows only when the portals'
	// int32s outnumber that room (more than 18,432 portals plus 3 per area)
	const size_t firstEdgeBytes = ( size_t )numPortals * sizeof( int32 );
	const size_t reverseOffset = Max( labelBytes + heapBytes + slotBytes, firstEdgeBytes );
	const size_t blockBytes = reverseOffset + ( size_t )numEdges * sizeof( int32 );
	block = ( byte* )Mem_Alloc16( blockBytes, TAG_AUDIO );
	if( block == NULL )
	{
		common->FatalError( "sound occlusion: %s: no memory for the flood (%d bytes)", acousticsIn.GetMapName(), ( int )blockBytes );
	}
	labels = ( sndOccLabel_t* )block;
	heap = ( sndOccHeapEntry_t* )( block + labelBytes );
	slots = ( sndOccAreaSlot_t* )( block + labelBytes + heapBytes );
	reverseEdge = ( int32* )( block + reverseOffset );

	// F6-1: reverseEdge[ e ] is the other directed edge of e's double portal, so PushLabel finds a label's exit edge
	// without a search. One pass over the edges: a portal's first edge waits in firstEdge, its second pairs with it.
	// SB3's graph gives every double portal exactly two edges (2 x NumPortals() edges, none a third on its portal); an
	// edge left at -1 is that promise broken, and PushLabel pushes no label across it
	assert( numEdges == 2 * numPortals );
	int32* firstEdge = ( int32* )block;
	for( int p = 0; p < numPortals; p++ )
	{
		firstEdge[p] = -1;
	}
	const sndPortalEdge_t* edges = acousticsIn.GetEdges();
	for( int e = 0; e < numEdges; e++ )
	{
		reverseEdge[e] = -1;
		const int portal = edges[e].portal;
		assert( portal >= 0 && portal < numPortals );
		const int first = firstEdge[portal];
		if( first == -1 )
		{
			firstEdge[portal] = e;
		}
		else if( reverseEdge[first] == -1 )
		{
			reverseEdge[first] = e;
			reverseEdge[e] = first;
		}
		else
		{
			assert( false );		// a third edge on one double portal
		}
	}
	SND_OCC_MIXER_ONLY( InitRoutes( acousticsIn ); )	//puncho - WP-R3a12 R3a2 (R-R3-11, R-R3-12): on a line that was empty
	// stamp 0 and count 0: every slot reads empty until the first flood. After the table: the slots may lie on firstEdge
	memset( slots, 0, slotBytes );
	stamp = 0;
	numLabels = 0;
	numHeap = 0;
	requested = 0.0f;
	capHit = false;
	capWarned = false;
	// D-49: the first BeginFrame of the map is dirty
	lastListenerPos.Zero();
	lastListenerArea = SND_OCC_NO_AREA;
}

//puncho start - R3b3 (AXR3b2T2-2): the current flood's edge inspections (its roots' and every settled label's, the live
// routes' extension and the shadow pass's alike), against its bound of 4E. Main thread; read by the room overlay
#if defined( USE_SOUND_MIXER )
static unsigned int sndOccFloodInspections, sndOccFloodSettled;	//puncho - DL4a (R-DL-6): its settled labels too
unsigned int SndOcc_FloodInspections()
{
	return sndOccFloodInspections;
}
#endif
//puncho end
/*
========================
idSoundOcclusion::BeginFrame

W1 of the gated world body, once per gated frame. It grows, stamps or frees the log scratch from logEmitters (DR-195,
DR-196) and reads the seven float cvars, taking a cvar's default when its value is not finite, before any compare or
store (DR-195). R-SA3-5: dirty when
a portal's state, the listener's position or area, or one of the five loss cvars (DR-183) changed; else reused as is.
Dirty: a new stamp makes every slot stale; the pool, heap and range are emptied and roots planted (R-SA3-7 step 1).
The flood itself runs in ExtendTo.
========================
*/
void idSoundOcclusion::BeginFrame( const idSoundAcoustics& acousticsIn, const idVec3& listenerPos, const int listenerArea, const int logEmitters )
{
	assert( &acousticsIn == acoustics );

	//puncho start - SA3-E (R-SA3-25, DR-195, DR-196): W1 passes this world's emitter count while the log is on, else 0;
	// 0 also when the world has no emitter. 0 frees the scratch; it is made again when a logged emitter appears. Grow
	// before the emitter loop, whose collapses can only shrink the list; stamp even a clean flood.
	if( logEmitters > 0 )
	{
		const int needed = ( logEmitters + 63 ) & ~63;
		if( needed > numLogSlots )
		{
			sndOccLogSlot_t* made = ( sndOccLogSlot_t* )Mem_Alloc( ( size_t )needed * sizeof( sndOccLogSlot_t ), TAG_AUDIO );
			if( made == NULL )
			{
				common->FatalError( "sound occlusion: %s: no memory for %d log slots", acousticsIn.GetMapName(), needed );
				return;
			}
			memset( made, 0, ( size_t )needed * sizeof( sndOccLogSlot_t ) );
			// No old record belongs to this update, so growth needs no copy.
			Mem_Free( logSlots );
			logSlots = made;
			numLogSlots = needed;
		}
		if( ++logFrame == 0 )
		{
			if( logSlots != NULL )
			{
				memset( logSlots, 0, ( size_t )numLogSlots * sizeof( sndOccLogSlot_t ) );
			}
			logFrame = 1;
		}
	}
	else if( logSlots != NULL )
	{
		Mem_Free( logSlots );
		logSlots = NULL;
		numLogSlots = 0;
		logFrame = 0;
	}
	//puncho end

	// the cvars, once per gated frame: the flood and SA3-E's helpers read these members only. The five the flood's losses
	// use are compared with the values the last flood used first: a change makes the frame dirty (DR-183), so a clean
	// flood always holds this frame's values. Routes, the cutoff and muffle do not dirty the flood.
	//puncho - SA3-E (DR-195): IsNAN also catches infinities; sanitize before dirty comparisons or cached stores.
	float shutLow = s_occlusionShutLow.GetFloat();
	if( IsNAN( shutLow ) )
	{
		shutLow = ( float )atof( s_occlusionShutLow.GetDefaultString() );
	}
	float shutMid = s_occlusionShutMid.GetFloat();
	if( IsNAN( shutMid ) )
	{
		shutMid = ( float )atof( s_occlusionShutMid.GetDefaultString() );
	}
	float shutHigh = s_occlusionShutHigh.GetFloat();
	if( IsNAN( shutHigh ) )
	{
		shutHigh = ( float )atof( s_occlusionShutHigh.GetDefaultString() );
	}
	float bend = s_occlusionBendScale.GetFloat();
	if( IsNAN( bend ) )
	{
		bend = ( float )atof( s_occlusionBendScale.GetDefaultString() );
	}
	float maxLoss = s_occlusionMaxLossDb.GetFloat();
	if( IsNAN( maxLoss ) )
	{
		maxLoss = ( float )atof( s_occlusionMaxLossDb.GetDefaultString() );
	}
	float cutoff = s_occlusionMinCutoff.GetFloat();
	if( IsNAN( cutoff ) )
	{
		cutoff = ( float )atof( s_occlusionMinCutoff.GetDefaultString() );
	}
	//puncho - DR-206: read even on a clean frame, so a live change reaches the next resolve
	float muffle = s_occlusionMuffle.GetFloat();
	if( IsNAN( muffle ) )
	{
		muffle = ( float )atof( s_occlusionMuffle.GetDefaultString() );
	}
	const bool lossCvarsChanged = ( shutLow != shutLossDb[0] || shutMid != shutLossDb[1] || shutHigh != shutLossDb[2] ||
									bend != bendScale || maxLoss != maxLossDb );
	shutLossDb[0] = shutLow;
	shutLossDb[1] = shutMid;
	shutLossDb[2] = shutHigh;
	bendScale = bend;
	maxLossDb = maxLoss;
	routes = s_occlusionRoutes.GetInteger();
	minCutoff = cutoff;
	muffleScale = muffle;	//puncho - DR-206: not a flood input
	SND_OCC_MIXER_ONLY( ClearZoneRanges(); )	//puncho - WP-R3a12 R3a2 (R-R3-15): every BeginFrame, a clean flood's too
	SND_OCC_MIXER_ONLY( dlChains.frame++; )	//puncho - DL4 r4 (AXDL4R2-3): the chain intern's update, a clean flood's too
	SND_OCC_MIXER_ONLY( seenClock++; )		//puncho - CR3 r4 (AXCR-O-12 = AXCR-P-12): the seen word's clock, every armed update, a clean flood's too
	// D-46: PortalStatesChanged is this update's, not a first-frame flag; D-49 makes the first frame dirty by the area
	if( !lossCvarsChanged && !acousticsIn.PortalStatesChanged() && listenerArea == lastListenerArea && listenerPos.Compare( lastListenerPos ) )
	{
		return;
	}
	lastListenerPos = listenerPos;
	lastListenerArea = listenerArea;

	if( ++stamp == 0 )
	{
		// the stamp wrapped: no slot may keep a stamp from 2^32 floods ago
		memset( slots, 0, ( size_t )numAreas * sizeof( sndOccAreaSlot_t ) );
		stamp = 1;
	}
	numLabels = 0;
	numHeap = 0;
	requested = 0.0f;
	capHit = false;
	SND_OCC_MIXER_ONLY( sndOccFloodInspections = 0; sndOccFloodSettled = 0; )	//puncho - R3b3 (AXR3b2T2-2), DL4a: anew
	SND_OCC_MIXER_ONLY( snapshotStamp = 0; ClearRouteMemo(); )	//puncho - WP-R3a12 R3a2 (AXR3-8): no snapshot survives a dirty reset, a wrap; PB2br1 (AXPB2BM-2): nor a memo
	// D-49: in no area (A-SB4-11's case) no root is planted, so every slot stays stale; the next frame with an area
	// differs in area and is dirty
	if( listenerArea < 0 || listenerArea >= numAreas )
	{
		return;
	}

	// DR-183: every piece of flood work is under one scope, the roots too
	SCOPED_PROFILE_EVENT( "SndOccFlood" );

	// R-SA3-7 step 1: for each edge q of the listener's area, a root label of the area q leads to
	const sndPortalEdge_t* edges = acoustics->GetEdges();
	const sndPortalArea_t& listenerEdges = acoustics->GetAreaEdges()[ listenerArea ];
	for( int e = listenerEdges.firstEdge, end = e + listenerEdges.numEdges; e < end && !capHit; e++ )
	{
		SND_OCC_MIXER_ONLY( sndOccFloodInspections++; )		//puncho - R3b3 (AXR3b2T2-2)
		const sndPortalEdge_t& q = edges[e];
		sndOccLabel_t made;
		// the listener projected onto q's plane, then today's slide alone
		made.point = listenerPos - q.plane.Distance( listenerPos ) * q.plane.Normal();
		SndOcc_SlideIntoWinding( q, made.point );
		made.dist = ( made.point - listenerPos ).Length();
		PortalLoss( q, made.loss );
		const float scale = DoorwayScale( q, listenerPos, made.point );
		for( int b = 0; b < 3; b++ )
		{
			made.loss[b] = Min( made.loss[b] * scale, maxLossDb );
		}
		if( made.dist < SND_OCC_MIN_SEGMENT )
		{
			// DR-183: the listener on q's plane. The limit of "toward the listener" from L's side is q's normal: q is an
			// edge of L, and a directed portal's plane faces into the area that lists it (dmap writes area0 on the
			// positive side of the winding's plane, the load gives a2 the reversed winding, and the renderer's portal
			// flood skips a portal whose plane the viewer is behind)
			made.dirOut = q.plane.Normal();
		}
		else
		{
			made.dirOut = listenerPos - made.point;
			made.dirOut.Normalize();
		}
		made.lastPoint = made.point;
		made.area = q.otherArea;
		made.parent = -1;
		made.hops = 1;
		made.pad = 0;
		PushLabel( made, e );
	}
}

/*
========================
idSoundOcclusion::ExtendTo

R-SA3-7 steps 2 to 6 and R-SA3-8, from E1: settles or discards every label nearer than range, until the pool is full.
Every child is pushed whatever its
dist (DR-183), so the heap keeps the ones beyond the range and a later, larger range resumes from it as the last call
left it; a settled label is final. Every call stops at a point of one sequence of pops and pushes, so what is settled
below a range does not depend on the order of the calls. At most SND_OCC_MAX_LABELS labels, each settled label
tests its area's edges once (at most SND_OCC_MAX_LABELS x k_max edge tests), at most 3 settled labels per area.
========================
*/
void idSoundOcclusion::ExtendTo( const float range )
{
	// the range requested so far is the largest asked for in this flood, kept across calls: a range at or below it is met
	if( range <= requested )
	{
		return;
	}
	requested = range;
	if( capHit || numHeap == 0 || heap[0].dist >= range )
	{
		return;
	}

	SCOPED_PROFILE_EVENT( "SndOccFlood" );

	const sndPortalEdge_t* edges = acoustics->GetEdges();
	const sndPortalArea_t* areaEdges = acoustics->GetAreaEdges();
	// step 5: stop at an empty heap, at a least dist at or past the range, or at a full pool
	while( !capHit && numHeap > 0 && heap[0].dist < range )
	{
		// step 2
		const int index = SndOcc_HeapPop( heap, numHeap );
		const sndOccLabel_t& label = labels[index];		// the pool never moves: PushLabel writes other indices

		// step 3: discard when the area holds 3 settled labels or one with the same exit edge; else settle
		sndOccAreaSlot_t& slot = slots[ label.area ];
		if( slot.stamp != stamp )
		{
			slot.stamp = stamp;
			slot.count = 0;
		}
		if( slot.count >= SND_OCC_MAX_SETTLED )
		{
			continue;
		}
		bool sameExit = false;
		for( int i = 0; i < slot.count && !sameExit; i++ )
		{
			sameExit = ( labels[ slot.label[i] ].exitEdge == label.exitEdge );
		}
		if( sameExit )
		{
			continue;
		}
		slot.label[ slot.count++ ] = ( int16 )index;	SND_OCC_MIXER_ONLY( sndOccFloodSettled++; )	//puncho - DL4a (R-DL-6)

		// step 4: a child through each other edge of the area, below 10 hops
		if( label.hops >= SND_OCC_MAX_HOPS )
		{
			continue;
		}
		const sndPortalArea_t& from = areaEdges[ label.area ];
		for( int e = from.firstEdge, end = e + from.numEdges; e < end && !capHit; e++ )
		{
			SND_OCC_MIXER_ONLY( sndOccFloodInspections++; )		//puncho - R3b3 (AXR3b2T2-2)
			if( e == label.exitEdge )
			{
				continue;		// the arrival edge
			}
			const sndPortalEdge_t& q = edges[e];

			// skip the listener's area, where a route is complete (DR-183; today's walk ends there), and an area already
			// on the parent chain: the chain of a label below 10 hops is at most 9 labels
			bool onChain = ( q.otherArea == lastListenerArea );
			for( int i = index, steps = 0; i != -1 && steps < SND_OCC_MAX_HOPS && !onChain; i = labels[i].parent, steps++ )
			{
				onChain = ( labels[i].area == q.otherArea );
			}
			if( onChain )
			{
				continue;
			}

			sndOccLabel_t made;
			made.point = SndOcc_NearestOnWinding( q, label.point );
			const float segment = ( made.point - label.point ).Length();
			made.dist = label.dist + segment;
			// the parent's loss, q's loss and the bend at the parent's point, each band clamped (R-SA3-27)
			PortalLoss( q, made.loss );
			for( int b = 0; b < 3; b++ )
			{
				made.loss[b] += label.loss[b];
			}
			if( segment < SND_OCC_MIN_SEGMENT )
			{
				// DR-183: two touching portals; the route goes straight through, no bend at the parent's point
				made.dirOut = label.dirOut;
			}
			else
			{
				made.dirOut = label.point - made.point;
				made.dirOut.Normalize();
				Bend( made.dirOut, label.dirOut, made.loss );
			}
			for( int b = 0; b < 3; b++ )
			{
				made.loss[b] = Min( made.loss[b], maxLossDb );
			}
			made.lastPoint = label.lastPoint;
			made.area = q.otherArea;
			made.parent = ( int16 )index;
			made.hops = ( uint8 )( label.hops + 1 );
			made.pad = 0;
			PushLabel( made, e );
		}
	}
}

//puncho start - SA3-E (R-SA3-12 to R-SA3-15, R-SA3-25; DR-193)
/*
========================
idSoundOcclusion::ResolveEmitter

E1, before UpdateVolume and the world's voice cut. No smoother or persistent route cache: only this update's targets.
========================
*/
void idSoundOcclusion::ResolveEmitter( idSoundEmitterLocal& emitter, const int soundInArea, const float maxDistance )
{
	const idSoundWorldLocal& world = *emitter.soundWorld;
	// Step 1: E6 leaves soundInArea at -1 when occlusion is disabled or every area retry misses. The arming test
	// comes first, so even a gated call made before LCUT_LOAD reads neither listener.area nor listener.pos.
	const bool direct = !acoustics->IsArmed() || soundInArea == -1 || soundInArea == world.listener.area;
	const float range = maxDistance * METERS_TO_DOOM;
	if( !direct )
	{
		// Step 2, before the emitter scope (D-50): SndOccFlood and SndOccEmitter never nest.
		ExtendTo( range );
	}
	// Step 5's direct defaults also give the no-route case a finite origin and no spectral loss.
	emitter.spatializedOrigin = emitter.origin;
	emitter.spatializedDistance = emitter.directDistance;
	emitter.portalLossDb = 0.0f;
	emitter.portalOcclusion = 0.0f;
	emitter.noPath = false;
	float combinedLoss[3] = { 0.0f, 0.0f, 0.0f };
	int numRoutes = 0;
	bool doorwayScaled = false;	SND_OCC_MIXER_ONLY( sndDistanceRoutes_t dlRoutes = {}; )	//puncho - DL4a (R-DL-6)
	if( !direct )
	{
		SCOPED_PROFILE_EVENT( "SndOccEmitter" );	//puncho - DR-195: only after the direct cases and ExtendTo
		emitter.spatializedDistance = range * DOOM_TO_METERS;
		emitter.noPath = true;
		const sndOccLabel_t* areaLabels[3];
		const int count = Min( GetAreaLabels( soundInArea, areaLabels ), GetRoutes() );
		if( count > 0 )
		{
			struct sndOccRoute_t
			{
				idVec3	lastPoint;
				float	dist;
				float	loss[3];
				float	attenuation;
				float	weight;
			};
			sndOccRoute_t route[3];
			const sndPortalEdge_t* edges = acoustics->GetEdges();
			const float lossLimit = GetMaxLossDb();
#if defined( USE_SOUND_MIXER )
			//puncho start - CR3 (CR3-DESIGN D1, D6; DR-772 (1)): which legs take the wall rays (none while the rays are off)
			int legMask = s_occlusionRouteWalls.GetInteger() & 3;
			if( legMask != 0 )
			{
				RefreshWalls( world );
				legMask = ( wallRays != 0 ) ? legMask : 0;
			}
			//puncho - CR3 r1 (AXCR-O-2): the -60 dB skip scores a route for every occluded positional channel (those
			// ResolveChannelRoutes picks for), each by its own curve, range and gain: the source gain with fades its body sums
			// at this update's time (UpdateVolume's, RouteRanges'). (AXCR-P-1) starting: such a channel's excess has not
			// stepped since it started, so its dry snaps to its first target; a listener cut's snap is not a start (every
			// setviewpos is one)
			float legGainDb[MAX_CHANNELS_PER_EMITTER];
			bool legStarting = false;
			int legHeld = 0;	// the emitter's route carries this update's routes took (RouteLegs)
			const int legTime = ( legMask != 0 ) ? emitter.soundWorld->GetSoundTime() : 0;
			for( int i = 0; i < emitter.channels.Num() && legMask != 0; i++ )
			{
				const idSoundChannel* chan = emitter.channels[i];
				float fadeDB = chan->parms.volume;
				fadeDB += chan->volumeFade.GetVolume( legTime );
				fadeDB += world.volumeFade.GetVolume( legTime );
				fadeDB += world.pauseFade.GetVolume( legTime );
				fadeDB += world.areaFade.GetVolume( legTime );
				if( chan->parms.soundClass >= 0 && chan->parms.soundClass < SOUND_MAX_CLASSES )
				{
					fadeDB += world.soundClassFade[chan->parms.soundClass].GetVolume( legTime );
				}
				legGainDb[i] = fadeDB;
				//puncho - CR3 r2 (AXCR-O-8): a map load's cut (its reasons hold LCUT_LOAD: the update the occlusion arms) is a
				// start, so no routed sound starts at its level without the legs; a setviewpos cut still is not
				legStarting = legStarting || ( ( chan->parms.soundShaderFlags & ( SSF_GLOBAL | SSF_NO_OCCLUSION ) ) == 0 &&
											   !chan->excessDB.valid && ( !world.listenerCut || ( world.listenerCutReasons & LCUT_LOAD ) != 0 ) );
			}
			//puncho end
#endif
			// Step 3: the settled-label order is fixed by SA3-F. Rejected routes do not reorder the survivors.
			for( int i = 0; i < count; i++ )
			{
				const sndOccLabel_t& l = *areaLabels[i];
				if( l.dist >= range )	//puncho - DR-195: a farther earlier emitter must not admit this label
				{
					continue;
				}
				idVec3 point = l.point;
				idVec3 lastPoint = l.lastPoint;
				idVec3 dirOut = l.dirOut;
				float remaining = l.dist;
				if( l.hops == 1 )
				{
					point = SlideOntoPortal( edges[ l.exitEdge ], emitter.origin, world.listener.pos );
					lastPoint = point;
					const idVec3 outgoing = world.listener.pos - point;
					remaining = outgoing.Length();
					if( remaining >= SND_OCC_MIN_SEGMENT )
					{
						dirOut = outgoing / remaining;
					}
				}
				idVec3 incoming = point - emitter.origin;
				const float segment = incoming.Length();
				const float distance = segment + remaining;
				if( distance >= range )
				{
					continue;
				}
				sndOccRoute_t& r = route[numRoutes++];
				r.lastPoint = lastPoint;
				r.dist = distance;
				memcpy( r.loss, l.loss, sizeof( r.loss ) );
				SND_OCC_MIXER_ONLY( float bendAt[3] = {}; )	//puncho - CR3: the bend at point alone (DR-772 (2))
				if( segment >= SND_OCC_MIN_SEGMENT )
				{
					incoming /= segment;
					Bend( incoming, dirOut, r.loss );
					SND_OCC_MIXER_ONLY( if( legMask != 0 ) { Bend( incoming, dirOut, bendAt ); } )	//puncho - CR3: the same call, apart
				}
				const float scale = DoorwayScale( edges[ l.exitEdge ], emitter.origin, point );
				if( scale < 1.0f )
				{
					float portalLoss[3];
					if( l.hops == 1 )	//puncho - DR-195: retain the root's listener-side scale
					{
						memcpy( portalLoss, l.loss, sizeof( portalLoss ) );
					}
					else
					{
						PortalLoss( edges[ l.exitEdge ], portalLoss );
					}
					for( int b = 0; b < 3; b++ )
					{
						r.loss[b] += portalLoss[b] * ( scale - 1.0f );
					}
					doorwayScaled = true;	// D-6: only the emitter-side scale, never the root's listener-side scale
				}
#if defined( USE_SOUND_MIXER )
				//puncho - CR3 (CR3-DESIGN D1 to D3, DR-772): the legs' wall loss, before the clamp, on a route a channel hears
				// above -60 dB without it (D6; r1, AXCR-O-2: any channel); the route's clamped low band without them is kept for
				// the coupled send (D4)
				const float bareLowDb = Min( r.loss[0], lossLimit );
				const float bareMidDb = Min( r.loss[1], lossLimit );	//puncho - CR3 r2 (AXCR-O-6): and its mid band
				if( legMask != 0 && RouteHeard( emitter, legGainDb, distance, bareLowDb ) )
				{
					RouteLegs( emitter, l, point, lastPoint, bendAt, legMask, legStarting, legHeld, r.loss );	//puncho - CR3 r1: (a) dropped
				}
#endif
				for( int b = 0; b < 3; b++ )
				{
					r.loss[b] = Min( r.loss[b], lossLimit );
				}
#if defined( USE_SOUND_MIXER )
				//puncho - DL4a (R-DL-6): each route as SA3-E keeps it, in order, for the channels' own picks under the law
				if( world.distanceLaw != SND_DISTANCE_MODE_STOCK )
				{
					const int k = dlRoutes.num++;
					dlRoutes.distM[k] = r.dist * DOOM_TO_METERS;
					dlRoutes.bareLowDb[k] = bareLowDb;	//puncho - CR3 r1 (AXCR-O-1, D4): = loss[ k ][0] with no leg
					dlRoutes.bareMidDb[k] = bareMidDb;	//puncho - CR3 r2 (AXCR-O-6): = loss[ k ][1] with no leg
					//puncho - DL4 r3 (AXDL4R-2): the route's identity is its whole chain, each label's exit edge from
					// this area's to the listener's (DL4 r2's exit edge alone was shared by two branches merging at it)
					int dlChain[SND_OCC_MAX_HOPS];
					int dlHops = 0;
					for( int dlAt = ( int )( areaLabels[i] - labels ); dlAt != -1 && dlHops < SND_OCC_MAX_HOPS; dlAt = labels[dlAt].parent )
					{
						dlChain[dlHops++] = labels[dlAt].exitEdge;
					}
					//puncho - DL4 r4 (AXDL4R2-3): the chain interned, so that two chains never share a key (ChainKey's hash
					// picks only its slots)
					static_assert( SND_DLROUTE_CHAIN_HOPS == SND_OCC_MAX_HOPS, "the intern keeps a whole chain" );
					dlRoutes.key[k] = SndDistanceRoute_InternChain( dlChains, dlChain, dlHops );
					for( int b = 0; b < 3; b++ )
					{
						dlRoutes.loss[k][b] = r.loss[b];
						dlRoutes.lastPoint[k][b] = r.lastPoint[b];
					}
				}
#endif
			}
			if( numRoutes > 0 )
			{
				int best = 0;
				if( numRoutes == 1 )	//puncho - DR-195: one route needs neither a reference nor a power sum
				{
					for( int b = 0; b < 3; b++ )
					{
						combinedLoss[b] = Max( 0.0f, route[0].loss[b] );
					}
					emitter.spatializedOrigin = route[0].lastPoint;
				}
				else
				{
					// DR-193: a separate, occluded-only reference; the first channel wins a maxDistance tie. Update's
					// original range still bounds the flood and the path lengths, including a longer unoccluded channel.
					int reference = -1;
					for( int i = 0; i < emitter.channels.Num(); i++ )
					{
						const soundShaderParms_t& parms = emitter.channels[i]->parms;
						if( ( parms.soundShaderFlags & ( SSF_GLOBAL | SSF_NO_OCCLUSION ) ) != 0 )
						{
							continue;
						}
						if( reference == -1 || parms.maxDistance > emitter.channels[reference]->parms.maxDistance )
						{
							reference = i;
						}
					}
					assert( reference != -1 && emitter.emitterId != world.listener.id );
					const soundShaderParms_t& ref = emitter.channels[reference]->parms;
					// Step 4 (R-SA3-14, DR-193): the shared curve includes both ends and the -120 dB floor.
					for( int i = 0; i < numRoutes; i++ )
					{
						route[i].attenuation = SoundDistanceDB( route[i].dist * DOOM_TO_METERS, ref.minDistance, ref.maxDistance );
					}
					for( int i = 1; i < numRoutes; i++ )
					{
						if( route[i].attenuation - route[i].loss[0] > route[best].attenuation - route[best].loss[0] )
						{
							best = i;
						}
					}
					route[best].weight = 1.0f;
					//puncho - DR-203: the high band feeds only the log.
					const int numBands = ( logSlots != NULL ) ? 3 : 2;
					for( int b = 0; b < numBands; b++ )
					{
						float power = 1.0f;	//puncho - DR-195: the best route's term is exactly 1
						for( int i = 0; i < numRoutes; i++ )
						{
							if( i == best )
							{
								continue;
							}
							const float term = idMath::Pow( 10.0f, ( route[i].attenuation - route[best].attenuation +
																	route[best].loss[b] - route[i].loss[b] ) * 0.1f );
							power += term;
							if( b == 0 )
							{
								route[i].weight = term;
							}
						}
						// The best route contributes exactly 1, even if every other term underflows to 0: log never sees 0.
						combinedLoss[b] = Max( 0.0f, route[best].loss[b] - 10.0f * idMath::Log( power ) * 0.434294482f );
					}
					// V is last, after the band sums and their clamp. A point at the listener contributes no direction.
					idVec3 direction = vec3_zero;
					for( int i = 0; i < numRoutes; i++ )
					{
						idVec3 towardPortal = route[i].lastPoint - world.listener.pos;
						if( towardPortal.LengthSqr() > 0.0f )
						{
							towardPortal.Normalize();
							direction += route[i].weight * towardPortal;
						}
					}
					emitter.spatializedOrigin = route[best].lastPoint;
					if( direction.LengthSqr() >= 1.0e-6f )
					{
						direction.Normalize();
						emitter.spatializedOrigin = world.listener.pos + direction * ( route[best].lastPoint - world.listener.pos ).Length();
					}
				}
				//puncho - Step 5 (R-SA3-13, DR-201, DR-206): metres and broadband loss; muffle scales the mid-band
				// excess fitted at 2.5 kHz. No positive scaled excess keeps the zero target.
				emitter.spatializedDistance = route[best].dist * DOOM_TO_METERS;
				emitter.portalLossDb = combinedLoss[0];
				const float delta = GetMuffle() * ( combinedLoss[1] - combinedLoss[0] );
				if( delta > 0.0f )
				{
					const float excessPower = idMath::Pow( 10.0f, delta * 0.1f ) - 1.0f;
					if( excessPower > 0.0f )
					{
						//puncho - DR-203: Sqrt's positive branch, without another Sqrt call site.
						const float cutoff = Max( 2500.0f / ( excessPower * idMath::InvSqrt( excessPower ) ),
												  GetMinCutoff() );
						emitter.portalOcclusion = 1000.0f / cutoff;
					}
				}
				emitter.noPath = false;
			}
		}
	}

#if defined( USE_SOUND_MIXER )
	//puncho - W1-R: cvars are refreshed inside the call, before testing rays-on.
	if( soundInArea != -1 && soundInArea == world.listener.area )
	{
		ResolveWalls( emitter );
	}
	//puncho - WP-R3a12 R3a2 (R-R3-15): the emitter's zone's range, only while armed (BeginFrame, which clears it, runs
	// only then); R3b2 round 2 (AXR3b2S-1): the room path too, as build 105; the sources' reach is ZoneWetRange's
	if( acoustics->IsArmed() )
	{
		RaiseZoneRange( soundInArea, range );
	}
	//puncho - DL4a (R-DL-6): under the law each channel takes its own route: the emitter's to begin with (in view, its
	// walls' loss and filter; no route: no path), then its own pick among the routes found
	if( world.distanceLaw != SND_DISTANCE_MODE_STOCK )
	{
		emitter.ShareRoute( true, direct ? 0 : -1 );	//puncho - DL4 r2 (AXDL4-3): the shared route's key
		if( !direct && dlRoutes.num > 0 )
		{
			ResolveChannelRoutes( emitter, dlRoutes );
		}
	}
#endif
	// R-SA3-25: the only log writes are under this update's flag (a non-NULL array). A slot collapse after this
	// resolve changes the index, so GetLogVoice also checks the owner before handing anything to SB3-T.
	if( logSlots != NULL )
	{
		assert( emitter.index >= 0 && emitter.index < numLogSlots );
		sndOccLogSlot_t& slot = logSlots[emitter.index];
		slot.owner = &emitter;
		slot.record.numRoutes = ( uint8 )numRoutes;
		slot.record.flags = ( uint8 )( ( direct ? BIT( 0 ) : 0 ) | ( emitter.noPath ? BIT( 1 ) : 0 ) |
									  ( LabelCapHit() ? BIT( 2 ) : 0 ) | ( doorwayScaled ? BIT( 3 ) : 0 ) );
		slot.record.pad = 0;
		memcpy( slot.record.lossDb, combinedLoss, sizeof( combinedLoss ) );
		slot.frame = logFrame;
		slot.pad = 0;
	}
}

/*
========================
idSoundOcclusion::GetLogVoice
========================
*/
bool idSoundOcclusion::GetLogVoice( const idSoundEmitterLocal* emitter, sndOccLogVoice_t& out ) const
{
	if( logSlots == NULL || emitter == NULL || emitter->index < 0 || emitter->index >= numLogSlots )
	{
		return false;
	}
	const sndOccLogSlot_t& slot = logSlots[emitter->index];
	if( slot.frame != logFrame || slot.owner != emitter )
	{
		return false;
	}
	out = slot.record;
	return true;
}
//puncho end

#if defined( USE_SOUND_MIXER )
//puncho start - DL4a (R-DL-6)
/*
========================
idSoundOcclusion::FloodCounts
========================
*/
void idSoundOcclusion::FloodCounts( int& made, int& settled, unsigned int& inspections, float& requestedUnits ) const
{
	made = numLabels;
	settled = ( int )sndOccFloodSettled;
	inspections = sndOccFloodInspections;
	requestedUnits = requested;
}

/*
========================
idSoundOcclusion::ResolveChannelRoutes

R-DL-6: each positional occluded channel's own pick among this update's routes, under its own r and E and its own range
(routeRangeM, RouteRanges'); the bearing, metres, low-band loss and filter it pans, attenuates and filters by. A channel
with no route under its range has no path; it keeps the bearing ShareRoute gave it
========================
*/
void idSoundOcclusion::ResolveChannelRoutes( idSoundEmitterLocal& emitter, const sndDistanceRoutes_t& found ) const
{
	const sndDistanceResolved_t* curves[MAX_CHANNELS_PER_EMITTER];
	double ranges[MAX_CHANNELS_PER_EMITTER];
	bool want[MAX_CHANNELS_PER_EMITTER];
	sndDistanceRoutePick_t picks[MAX_CHANNELS_PER_EMITTER];
	const int count = emitter.channels.Num();
	for( int i = 0; i < count; i++ )
	{
		const idSoundChannel* chan = emitter.channels[i];
		curves[i] = &chan->distance;
		ranges[i] = chan->routeRangeM;
		want[i] = ( chan->parms.soundShaderFlags & ( SSF_GLOBAL | SSF_NO_OCCLUSION ) ) == 0;
	}
	const idVec3& listener = emitter.soundWorld->listener.pos;
	const float at[3] = { listener.x, listener.y, listener.z };
	//puncho - DL4 r2 (AXDL4-7, AXDL4-3): each p at least the straight metres; the key of the route each channel takes
	SndDistanceRoute_PickChannels( curves, ranges, want, count, found, emitter.directDistance, at, GetMuffle(), GetMinCutoff(), picks );
	//puncho start - CR3 (CR3-DESIGN D4): with a leg's loss on any route, each channel's pick again on the routes without it,
	// the coupled send's (snd_emitter.cpp, UpdateRoomSource). //puncho - CR3 r1 (AXCR-O-1): its p and its loss, not the
	// difference of the two picks' losses: when the legs move the best route, the two picks are two routes. Both picks test
	// each route's p against the same ranges, so they find a route or none together; the low bands are build 179's bit for bit
	sndDistanceRoutePick_t bare[MAX_CHANNELS_PER_EMITTER];
	bool walls = false;
	for( int k = 0; k < found.num && k < SND_DLROUTE_MAX; k++ )
	{
		//puncho - CR3 r2 (AXCR-O-6): a leg's loss on either band (the pick's filter reads the mid)
		walls = walls || ( found.bareLowDb[k] != found.loss[k][0] ) || ( found.bareMidDb[k] != found.loss[k][1] );
	}
	if( walls )
	{
		sndDistanceRoutes_t without = found;
		for( int k = 0; k < found.num && k < SND_DLROUTE_MAX; k++ )
		{
			without.loss[k][0] = found.bareLowDb[k];
			without.loss[k][1] = found.bareMidDb[k];	//puncho - CR3 r2 (AXCR-O-6): both bands without the legs
		}
		SndDistanceRoute_PickChannels( curves, ranges, want, count, without, emitter.directDistance, at, GetMuffle(), GetMinCutoff(), bare );
	}
	//puncho end
	for( int i = 0; i < count; i++ )
	{
		if( !want[i] )
		{
			continue;
		}
		idSoundChannel* chan = emitter.channels[i];
		const sndDistanceRoutePick_t& pick = picks[i];
		chan->routeNoPath = ( pick.best < 0 );
		chan->routeKey = pick.key;
		if( pick.best >= 0 )
		{
			chan->routeOrigin.Set( pick.origin[0], pick.origin[1], pick.origin[2] );
			chan->routeM = pick.distM;
			chan->routeLossDb = pick.lossDb;
			chan->routeOcclusion = pick.occlusion;
			const sndDistanceRoutePick_t& path = walls ? bare[i] : pick;	//puncho - CR3 r1 (AXCR-O-1): the coupled send's
			chan->routePathM = path.distM;
			chan->routePathLossDb = path.lossDb;
			chan->routePathOcclusion = path.occlusion;	//puncho - CR3 r2 (AXCR-O-6): its own pole's low-pass
		}
	}
}
//puncho end

//puncho start - DL5a r3 (AXDL5AR-1)
/*
========================
idSoundOcclusion::PickFrom

R-DL-9: a channel's coupled path out of area, the room lookup's verified area, when its dry fell back to another (the
last valid one, from solid). On this update's listener flood, extended to rangeM, the routes ResolveEmitter gathers for
an emitter in area (the one-hop slide, the bends, the doorway scale, the loss clamp, each route's chain key), then the
channel's own pick among them under its curve and range, as ResolveChannelRoutes takes it. No route under the range, no
armed bake, the listener's own area, or a straight distance at or past the range (no route can be shorter: nothing is
flooded for it): no path, best -1. Writes nothing but pick and the flood's extension
========================
*/
void idSoundOcclusion::PickFrom( const idSoundEmitterLocal& emitter, const int area, const sndDistanceResolved_t& curve, const double rangeM,
								 sndDistanceRoutePick_t& pick )
{
	pick = sndDistanceRoutePick_t();
	pick.best = -1;
	pick.key = -1;
	const idSoundWorldLocal& world = *emitter.soundWorld;
	if( !acoustics->IsArmed() || area < 0 || area == world.listener.area || !( ( double )emitter.directDistance < rangeM ) )
	{
		return;
	}
	const float range = ( float )rangeM * METERS_TO_DOOM;
	ExtendTo( range );
	const sndOccLabel_t* areaLabels[3];
	const int count = Min( GetAreaLabels( area, areaLabels ), GetRoutes() );
	const sndPortalEdge_t* edges = acoustics->GetEdges();
	const float lossLimit = GetMaxLossDb();
	sndDistanceRoutes_t found = {};
	for( int i = 0; i < count; i++ )
	{
		const sndOccLabel_t& l = *areaLabels[i];
		if( l.dist >= range )
		{
			continue;
		}
		idVec3 point = l.point;
		idVec3 lastPoint = l.lastPoint;
		idVec3 dirOut = l.dirOut;
		float remaining = l.dist;
		if( l.hops == 1 )
		{
			point = SlideOntoPortal( edges[ l.exitEdge ], emitter.origin, world.listener.pos );
			lastPoint = point;
			const idVec3 outgoing = world.listener.pos - point;
			remaining = outgoing.Length();
			if( remaining >= SND_OCC_MIN_SEGMENT )
			{
				dirOut = outgoing / remaining;
			}
		}
		idVec3 incoming = point - emitter.origin;
		const float segment = incoming.Length();
		const float distance = segment + remaining;
		if( distance >= range )
		{
			continue;
		}
		float loss[3];
		memcpy( loss, l.loss, sizeof( loss ) );
		if( segment >= SND_OCC_MIN_SEGMENT )
		{
			incoming /= segment;
			Bend( incoming, dirOut, loss );
		}
		const float scale = DoorwayScale( edges[ l.exitEdge ], emitter.origin, point );
		if( scale < 1.0f )
		{
			float portalLoss[3];
			if( l.hops == 1 )
			{
				memcpy( portalLoss, l.loss, sizeof( portalLoss ) );
			}
			else
			{
				PortalLoss( edges[ l.exitEdge ], portalLoss );
			}
			for( int b = 0; b < 3; b++ )
			{
				loss[b] += portalLoss[b] * ( scale - 1.0f );
			}
		}
		int chain[SND_OCC_MAX_HOPS];
		int hops = 0;
		for( int dlAt = ( int )( areaLabels[i] - labels ); dlAt != -1 && hops < SND_OCC_MAX_HOPS; dlAt = labels[dlAt].parent )
		{
			chain[hops++] = labels[dlAt].exitEdge;
		}
		const int k = found.num++;
		found.distM[k] = distance * DOOM_TO_METERS;
		//puncho - DL4 r4 (AXDL4R2-3): interned as ResolveEmitter's
		found.key[k] = SndDistanceRoute_InternChain( dlChains, chain, hops );
		for( int b = 0; b < 3; b++ )
		{
			found.loss[k][b] = Min( loss[b], lossLimit );
			found.lastPoint[k][b] = lastPoint[b];
		}
		found.bareLowDb[k] = found.loss[k][0];	//puncho - CR3 r1 (AXCR-O-1): no leg on these routes
		found.bareMidDb[k] = found.loss[k][1];	//puncho - CR3 r2 (AXCR-O-6)
	}
	const idVec3& listener = world.listener.pos;
	const float at[3] = { listener.x, listener.y, listener.z };
	SndDistanceRoute_Pick( curve, rangeM, found, emitter.directDistance, at, GetMuffle(), GetMinCutoff(), pick );
}
//puncho end
#endif

/*
========================
idSoundOcclusion::PushLabel

Gives made its exit edge, puts it in the pool and pushes it. crossedEdge is the edge the flood crossed into made's area;
the exit edge is the other directed edge of its double portal, made's area's own edge back (F6-1: read from the table,
no search). The label that fills the pool stops the flood (R-SA3-7 steps 5 and 6).
========================
*/
void idSoundOcclusion::PushLabel( sndOccLabel_t& made, const int crossedEdge )
{
	assert( numLabels < SND_OCC_MAX_LABELS && made.area >= 0 && made.area < numAreas );
	assert( crossedEdge >= 0 && crossedEdge < acoustics->NumEdges() );
	made.exitEdge = reverseEdge[ crossedEdge ];
	if( made.exitEdge == -1 )
	{
		assert( false );		// SB3's graph gives every double portal one edge in each of its areas
		return;
	}
	// the exit edge is one of made's area's own edges (SB3 lists an area's edges in one run)
	assert( made.exitEdge >= acoustics->GetAreaEdges()[ made.area ].firstEdge &&
			made.exitEdge < acoustics->GetAreaEdges()[ made.area ].firstEdge + acoustics->GetAreaEdges()[ made.area ].numEdges );
	const int index = numLabels++;
	labels[index] = made;
	SndOcc_HeapPush( heap, numHeap, made.dist, index );
	if( numLabels == SND_OCC_MAX_LABELS )
	{
		capHit = true;
		if( !capWarned )
		{
			capWarned = true;
			common->DWarning( SND_OCC_MIXER_ELSE( "sound occlusion: %s: the flood stopped at its work limit of %d labels; areas past it were not searched, not found inaudible", "sound occlusion: %s: the flood stopped at its %d labels; areas it did not reach are out of range" ), acoustics->GetMapName(), SND_OCC_MAX_LABELS );
		}
	}
}

/*
========================
idSoundOcclusion::SlideOntoPortal

Today's rule of ResolveOrigin, for SA3-E's one-hop recompute (R-SA3-12): where the line from from through toward meets
q's plane, slid into q's winding. RayIntersection meets the whole line, behind from as well. It tests the direction
alone, so it rejects every line parallel to the plane, on the plane or off it (and from equal to toward); then the
answer is q's centre, not slid.
========================
*/
idVec3 idSoundOcclusion::SlideOntoPortal( const sndPortalEdge_t& q, const idVec3& from, const idVec3& toward )
{
	const idVec3 dir = toward - from;
	float scale;
	if( !q.plane.RayIntersection( from, dir, scale ) )
	{
		return q.center;
	}
	idVec3 point = from + scale * dir;
	SndOcc_SlideIntoWinding( q, point );
	return point;
}

/*
========================
idSoundOcclusion::PortalLoss

R-SA3-9, today's shut test. The edge's door is SB3's answer (R-SB3-27): set only where the record matches the portal,
and only the first record on it.
========================
*/
void idSoundOcclusion::PortalLoss( const sndPortalEdge_t& q, float out[3] ) const
{
	if( ( acoustics->GetPortalStates()[ q.portal ] & SND_OCC_SHUT_BITS ) == 0 )
	{
		out[0] = 0.0f;
		out[1] = 0.0f;
		out[2] = 0.0f;
		return;
	}
	if( q.door >= 0 )
	{
		const sndBakeDoor_t& door = acoustics->GetDoors()[ q.door ];
		out[0] = door.lossDb[0];
		out[1] = door.lossDb[1];
		out[2] = door.lossDb[2];
		return;
	}
	out[0] = shutLossDb[0];
	out[1] = shutLossDb[1];
	out[2] = shutLossDb[2];
}

/*
========================
idSoundOcclusion::Bend

R-SA3-10: theta is the angle between in and out, 0 degrees for a straight route.
========================
*/
void idSoundOcclusion::Bend( const idVec3& in, const idVec3& out, float loss[3] ) const
{
	// clamped before the arc cosine: two unit vectors' dot product can stray past 1 by rounding
	const float theta = RAD2DEG( idMath::ACos( idMath::ClampFloat( -1.0f, 1.0f, in * out ) ) );
	int row = 0;
	while( row < SND_OCC_BEND_ROWS - 2 && theta > sndOccBendDeg[ row + 1 ] )
	{
		row++;
	}
	const float f = idMath::ClampFloat( 0.0f, 1.0f, ( theta - sndOccBendDeg[row] ) / ( sndOccBendDeg[row + 1] - sndOccBendDeg[row] ) );
	for( int b = 0; b < 3; b++ )
	{
		loss[b] += bendScale * ( sndOccBendDb[row][b] + f * ( sndOccBendDb[row + 1][b] - sndOccBendDb[row][b] ) );
	}
}

/*
========================
idSoundOcclusion::DoorwayScale

R-SA3-11 (DR-51): a listener or a sound standing in a shut opening a player can walk through hears it fade in over
24 units. A door's loss is never reduced by anyone's distance to it.
========================
*/
float idSoundOcclusion::DoorwayScale( const sndPortalEdge_t& q, const idVec3& p, const idVec3& x ) const
{
	if( ( acoustics->GetPortalStates()[ q.portal ] & SND_OCC_SHUT_BITS ) == 0 || q.door >= 0 )
	{
		return 1.0f;
	}
	return idMath::ClampFloat( 0.0f, 1.0f, ( ( p - x ).Length() - SND_OCC_DOORWAY_NEAR ) / SND_OCC_DOORWAY_RAMP );
}
#if defined( USE_SOUND_MIXER )
//puncho - W1-R: these includes and all bodies stay below the last profile event.
// Its source line is embedded even in the off build, so nothing above it may move.
#include "snd_wallmath.h"
#include "../tools/compilers/dmap/acoustic_shared.h"
bool AcousticMaterialPasses( const idMaterial* material, int& source, int& preset );

idCVar s_occlusionRays( "s_occlusionRays", "2", CVAR_SOUND | CVAR_INTEGER, "same-area wall rays: 0 off, 1 centre, 2 centre and three side rays", 0, 2, idCmdSystem::ArgCompletion_Integer<0, 2> );
idCVar s_occlusionRayRadius( "s_occlusionRayRadius", "48", CVAR_SOUND | CVAR_FLOAT, "side-ray radius in Doom units", 0.0f, 128.0f );
idCVar s_occlusionWallScale( "s_occlusionWallScale", "1", CVAR_SOUND | CVAR_FLOAT, "scale of wall loss in dB before the route loss clamp", 0.0f, 2.0f );
idCVar s_occlusionShowRays( "s_occlusionShowRays", "0", CVAR_SOUND | CVAR_INTEGER, "draw same-area wall rays and counted hits", 0, 1, idCmdSystem::ArgCompletion_Integer<0, 1> );
//puncho - TE7g (TE7G-DESIGN 1): the func_static walls the bake recorded and play placed (BAK_STATICS) in the same-area wall rays;
// 0 is build 175's model 0 alone. A bake without the record places none and plays as build 175 at either value. Not on the echoes
idCVar s_acousticWallStatics( "s_acousticWallStatics", "1", CVAR_SOUND | CVAR_BOOL, "same-area wall rays also meet the func_static walls the bake recorded: 0 model 0 alone (build 175)" );

static const float SND_WALL_NEAR = 16.0f;
static const float SND_WALL_PULL = 2.0f;
static const float SND_WALL_OWN = 8.0f;
static const int SND_WALL_MAX_SEGMENTS = 4;
static const int SND_WALL_MAX_TRACES = 8;	//puncho - TE7g (rule B): forward traces a ray at most; the 4 above count model 0's hits
//puncho start - CR3 (CR3-DESIGN D1 to D3, DR-772 (1)): the wall rays on a route's first leg (its exit point to the sound) and
// last leg (the listener to its lastPoint), a bitmask; 0 is build 179 sample for sample
idCVar s_occlusionRouteWalls( "s_occlusionRouteWalls", "3", CVAR_SOUND | CVAR_INTEGER, "the dry route's legs take the wall rays' loss: 0 none (build 179), 1 first legs, 2 last legs, 3 both", 0, 3, idCmdSystem::ArgCompletion_Integer<0, 3> );
static const float SND_LEG_MOVE = 2.0f;		// D2: a first leg starts this far from its portal toward the sound, off the jamb
//puncho end
//puncho start - CR3 r1 (AXCR-P-1, AX-CR-PERF 3): the route legs' point traces an update a memo miss may start (a started leg
// runs whole); the rest wait on their last result. A starting voice's new legs trace outside it. 0: no limit
idCVar s_occlusionRouteWallTraces( "s_occlusionRouteWallTraces", "48", CVAR_SOUND | CVAR_INTEGER, "route leg wall traces an update before the rest wait on their last result: 0 no limit", 0, 100000 );
static const int SND_LEG_GATE_MAX = 1024;	// the age gate's top, updates //puncho - CR3 r2 (AXCR-O-7 = P-6): 32 starved the legs late in the emitter order; the gate follows the queue
static uint32 sndLegUpdates = 0;			// the leg updates of every occlusion object, so no carry outlives its object's stamp
//puncho end

/*
========================
idSoundOcclusion::WallTrace

TE7g (TE7G-DESIGN 1): every point trace of the wall rays, counted: model 0's against CONTENTS_SOLID (build 175's call), or
with s_acousticWallStatics and a placed static the union of model 0 and the statics (SndStatics_Translation, the echoes'
trace). Returns which answered: -1 model 0 (or nothing), else the placed static's index
TE7g r1 (AXTE7G-P-3): trace.c is valid only when trace.fraction < 1; a miss carries an earlier call's contact (the collision
manager's own work area), which no caller reads
========================
*/
int idSoundOcclusion::WallTrace( trace_t& trace, const idVec3& start, const idVec3& end )
{
	wallCounts[2]++;
	if( !wallStatics )
	{
		collisionModelManager->Translation( &trace, start, end, NULL, mat3_identity, CONTENTS_SOLID, 0, vec3_origin, mat3_identity );
		return -1;
	}
	const int model = SndStatics_Translation( trace, start, end, acoustics, ( wallGathered >= 0 ) ? wallGather : NULL, wallGathered );	//puncho - TE7g (step 4)
	wallCounts[3] += ( model >= 0 ) ? 1 : 0;
	return model;
}

/*
========================
idSoundOcclusion::TraceWallRay

The reverse trace tests air between faces without the CM point-contents test.
The advance crosses the actual plane, not CM's epsilon-backed stopping point.
TE7g (TE7G-DESIGN 1): every trace is WallTrace's, so a placed static's face is crossed as a wall's, with its own material
and no thickness. A run is the faces met from a crossing reached through air to the next; an inner hit of another model
than the last hit's (a trim on a wall, the wall under it) raises the run's loss to its lossiest face per band (rule A).
SND_WALL_MAX_SEGMENTS counts model 0's forward hits, SND_WALL_MAX_TRACES all of them (rule B). A sound inside the static
the ray last entered through air (no model 0 face in that run, and no exit face from the ray's end back to its crossing)
takes none of that run's loss, nor its hit (rule C). A ray no static answers runs build 175's traces exactly
TE7g r1: a run's hit is counted at its first counting face, the raise's too (AXTE7G-O-1); rule C first traces that static
alone from past its box back to the sound, and a sound it does not close round keeps the run (AXTE7G-O-2). Limits, carried:
the step past a static's face (to 0.5 units) steps over a world face nearer behind it, as build 175 with a worldspawn patch on
a wall (AXTE7G-O-3); a static's exit face inside a world brush proves air to a later hit in that brush, and a two-sided static
sheet, air and a wall read as one run, the second as in build 175 (AXTE7G-O-4); any face of that static past the sound and
facing away from the ear reads as closing round it, a far sheet or a closed part (a booth of one static with a one-sided front
pane plays its sound open), and a solid of two statics, the sound's reached through the other flush on it, never takes rule C
(AXTE7G-O-5)
========================
*/
template< bool draw >
bool idSoundOcclusion::TraceWallRay( const idVec3& start, const idVec3& end, const idVec3& source,
	idRenderWorld* renderWorld, float loss[2], int& hits )
{
	loss[0] = loss[1] = 0.0f;
	hits = 0;
	idVec3 direction = end - start;
	const float distance = direction.Normalize();
	if( !SndWall_Finite( distance ) ) { return false; }
	if( distance <= 0.0f ) { return true; }
	float sum[2] = { 0.0f, 0.0f };
	idVec3 from = start;
	idVec3 drawn = start;
	idVec3 previousCrossing = start;
	idVec3 previousNormal = vec3_origin;
	float previousDist = 0.0f;
	//puncho start - TE7g: the run entered last through air (the loss it added, its model, whether it counted a hit and met a
	// model 0 face), the last forward hit's model, model 0's forward hits
	float run[2] = { 0.0f, 0.0f };
	int runModel = -1;
	bool runHit = false;
	bool runWorld = false;
	int previousModel = -1;
	int worldHits = 0;
	for( int segment = 0; segment < SND_WALL_MAX_TRACES && worldHits < SND_WALL_MAX_SEGMENTS; segment++ )
	{
		trace_t forward;
		const int model = WallTrace( forward, from, end );
		if( forward.fraction >= 1.0f ) { break; }
		worldHits += ( model < 0 ) ? 1 : 0;
		//puncho end
		const contactInfo_t& contact = forward.c;
		const float alongNormal = contact.normal * direction;
		if( !SndWall_Finite( alongNormal ) || alongNormal >= 0.0f ) { return false; }
		const float crossing = ( contact.dist - contact.normal * from ) / alongNormal;
		if( !SndWall_Finite( crossing ) ) { return false; }
		const idVec3 onPlane = from + crossing * direction;
		bool throughAir = true;
		if( segment != 0 )
		{
			// A zero-length back trace would invoke CM's point test, not test air.
			throughAir = false;
			if( !forward.endpos.Compare( previousCrossing ) )
			{
				trace_t back;
				// The step may have left the brush at an edge. Reach its previous crossing.
				WallTrace( back, forward.endpos, previousCrossing );	//puncho - TE7g: a static's exit face too
				// A two-sided face's reversed polygon is still the same plane, not air.
				throughAir = back.fraction < 1.0f && !( back.c.normal.Compare( -previousNormal, 0.000001f ) &&
					idMath::Fabs( back.c.dist + previousDist ) < 0.01f );
			}
		}
		//puncho start - TE7g (rule A): a crossing through air starts a run; an inner hit of another model than the last hit's
		// lies in it (no air between: a gap under the trace's back-off is no gap). Inner hits within one model stay dropped
		if( throughAir )
		{
			run[0] = run[1] = 0.0f;
			runModel = model;
			runHit = false;
			runWorld = false;
		}
		runWorld = runWorld || ( model < 0 );
		const bool raise = !throughAir && model != previousModel;
		previousModel = model;
		//puncho end
		int materialSource, preset;
		if( ( throughAir || raise ) && AcousticMaterialPasses( contact.material, materialSource, preset ) &&	//puncho - TE7g: || raise
			idMath::Fabs( contact.normal * source - contact.dist ) > SND_WALL_OWN )
		{
			acousticNumbers_t numbers;
			float surface[2];
			if( !AcousticResolveNumbers( contact.material, numbers ) || !SndWall_SurfaceLoss( numbers.transmission, surface ) )
			{
				return false;
			}
			//puncho - TE7g: the run's loss raised to its lossiest face per band; a crossing through air (run 0) adds its whole
			for( int b = 0; b < 2; b++ )
			{
				const float more = Max( 0.0f, surface[b] - run[b] );
				sum[b] += more;
				run[b] += more;
			}
			if( !runHit )	//puncho - TE7g r1 (AXTE7G-O-1): the run's first counting face, a raise's too (was: through air only)
			{
				if( draw )
				{
					renderWorld->DebugLine( hits == 0 ? colorGreen : colorRed, drawn, onPlane, 20 );
					const idVec4& mark = ( model >= 0 ) ? colorCyan : colorYellow;	//puncho - TE7g: a static's contact in cyan
					renderWorld->DebugLine( mark, onPlane - idVec3( 3.0f, 0.0f, 0.0f ), onPlane + idVec3( 3.0f, 0.0f, 0.0f ), 20 );
					renderWorld->DebugLine( mark, onPlane - idVec3( 0.0f, 0.0f, 3.0f ), onPlane + idVec3( 0.0f, 0.0f, 3.0f ), 20 );
					drawn = onPlane;
				}
				hits++;
				runHit = true;
			}
		}
		// Inner polygons must not replace the hit whose outward face proves air.
		// A hit reached through air is kept even when it adds no acoustic loss.
		if( throughAir )
		{
			previousCrossing = onPlane;
			previousNormal = contact.normal;
			previousDist = contact.dist;
		}
		const float advance = crossing + Min( 0.5f / -alongNormal, 4.0f );
		if( !SndWall_Finite( advance ) || advance <= 0.0f ) { return false; }
		if( advance >= ( end - from ) * direction ) { break; }
		from += advance * direction;
	}
	//puncho start - TE7g (rule C): the sound's own static (speakers sit inside brush machines); a world wall keeps today's rule,
	// SND_WALL_OWN. A zero-length trace would be CM's point test
	if( runModel >= 0 && !runWorld && ( run[0] > 0.0f || run[1] > 0.0f ) && !end.Compare( previousCrossing ) )
	{
		trace_t back;
		WallTrace( back, end, previousCrossing );
		//puncho start - TE7g r1 (AXTE7G-O-2): no exit face back to the crossing is a sound inside a closed static or one behind a
		// one-sided sheet (a patch, brush sides with no .cm polygon). That static alone, traced from where the ray's line leaves its
		// placed box grown 1 unit (at least 1 unit past the sound) back to the sound, shows a closed static's far face; a sheet
		// before the sound shows none, and the run keeps its loss and hit. Counted as a static's trace
		if( back.fraction >= 1.0f )
		{
			const sndPlacedStatic_t& own = acoustics->GetPlacedStatics()[runModel];
			float leave = idMath::INFINITUM;
			for( int k = 0; k < 3; k++ )
			{
				if( idMath::Fabs( direction[k] ) > 1e-6f )
				{
					const float side = ( direction[k] > 0.0f ) ? own.bounds[1][k] + 1.0f : own.bounds[0][k] - 1.0f;
					leave = Min( leave, ( side - end[k] ) / direction[k] );
				}
			}
			trace_t closed;
			collisionModelManager->Translation( &closed, end + Max( leave, 1.0f ) * direction, end, NULL, mat3_identity, CONTENTS_SOLID, own.model, own.origin, own.axis );
			wallCounts[2]++;
			wallCounts[3]++;
			if( closed.fraction < 1.0f )
			{
				sum[0] = Max( 0.0f, sum[0] - run[0] );
				sum[1] = Max( 0.0f, sum[1] - run[1] );
				hits -= runHit ? 1 : 0;
			}
		}
		//puncho end
	}
	//puncho end
	if( draw )
	{
		renderWorld->DebugLine( hits == 0 ? colorGreen : colorRed, drawn, end, 20 );
	}
	return SndWall_RayTotal( sum, wallScale, GetMaxLossDb(), loss );
}

bool idSoundOcclusion::WallRay( const idVec3& start, const idVec3& end, const idVec3& source,
	idRenderWorld* renderWorld, float loss[2], int& hits )
{
	// One drawing test per ray. The false instantiation has no drawing work.
	if( wallShow )
	{
		return TraceWallRay< true >( start, end, source, renderWorld, loss, hits );
	}
	return TraceWallRay< false >( start, end, source, renderWorld, loss, hits );
}

/*
========================
idSoundOcclusion::RefreshWalls

//puncho - CR3: ResolveWalls' first block, once an update, for the route legs too. The leg memo's stamp moves when an input
of the leg rays did since it was taken: the rays, their radius and scale, the loss clamp, the statics switch, the placed set
========================
*/
void idSoundOcclusion::RefreshWalls( const idSoundWorldLocal& world )
{
	if( wallUpdateUs != world.smoothLastUpdateUs )
	{
		wallUpdateUs = world.smoothLastUpdateUs;
		wallRays = s_occlusionRays.GetInteger();
		wallRadius = s_occlusionRayRadius.GetFloat();
		if( IsNAN( wallRadius ) )
		{
			wallRadius = ( float )atof( s_occlusionRayRadius.GetDefaultString() );
		}
		wallScale = s_occlusionWallScale.GetFloat();
		if( IsNAN( wallScale ) )
		{
			wallScale = ( float )atof( s_occlusionWallScale.GetDefaultString() );
		}
		wallShow = s_occlusionShowRays.GetBool();
		//puncho - TE7g: the reverb placed the statics before this update's BeginFrame, on this thread; none placed (a bake
		// without BAK_STATICS, an unarmed reverb): build 175's calls
		wallStatics = s_acousticWallStatics.GetBool() && acoustics->NumPlacedStatics() > 0;
		for( int i = 0; i < 4; i++ )	//puncho - TE7g: 4
		{
			wallCounts[i] = 0;
			legCounts[i] = 0;	//puncho - CR3
		}
		//puncho start - CR3 r1 (AXCR-P-1): the leg update, the budget, and the gate from the last update's refusals
		legCounts[4] = 0;
		legUpdate = ++sndLegUpdates;
		legBudget = Max( 0, s_occlusionRouteWallTraces.GetInteger() );
		legBudgetTraces = 0;
		//puncho - CR3 r3 (AXCR-O-10, DR-779): after an update that refused no moved leg the gate halves (at least 1), in place
		// of falling by 1: a lone moved leg after a busy stretch no longer waits on an idle budget; the round robin holds
		legGate = legRefused ? Min( legGate + 1, SND_LEG_GATE_MAX ) : Max( legGate / 2, 1 );
		legRefused = false;
		//puncho end
		legCounts[5] = 0;		//puncho - CR3 r2 (AXCR-O-7, AXCR-O-8): the new legs, the queue's oldest and its distinct legs
		legOldest = 0;
		legWaiting = 0;
		//puncho start - CR3 (DR-772 (3)): the leg memo holds while every input of the leg rays stands; a wrapped stamp empties it
		const sndPlacedStatic_t* placed = acoustics->GetPlacedStatics();
		const int numPlaced = acoustics->NumPlacedStatics();
		const float inputs[4] = { ( float )wallRays, wallRadius, wallScale, GetMaxLossDb() };
		if( wallMemoStamp == 0 || memcmp( inputs, wallMemoInputs, sizeof( inputs ) ) != 0 || wallStatics != wallMemoStatics ||
				placed != wallMemoPlaced || numPlaced != wallMemoNumPlaced )
		{
			//puncho - CR3 r1 (AXCR-P-2): the first stamp too, so that each set's ways start ranked by their order
			if( wallMemoStamp == 0 || ++wallMemoStamp == 0 )
			{
				memset( wallMemo, 0, sizeof( wallMemo ) );
				for( int i = 0; i < SND_WALL_MEMO_SETS * SND_WALL_MEMO_WAYS; i++ )
				{
					wallMemo[i].rank = ( uint8 )( i % SND_WALL_MEMO_WAYS );
				}
				wallMemoStamp = 1;
			}
			legValidFrom = legUpdate;	//puncho - CR3 r1 (AXCR-P-1): the carries are cleared where the memo is
			memcpy( wallMemoInputs, inputs, sizeof( inputs ) );
			wallMemoStatics = wallStatics;
			wallMemoPlaced = placed;
			wallMemoNumPlaced = numPlaced;
		}
		//puncho end
	}
}

/*
========================
idSoundOcclusion::WallLeg

//puncho - CR3 (CR3-DESIGN D2): ResolveWalls' ray block from start to end: the placed statics gathered for the box of the two
ends, the centre ray and, when it counts a hit, the three side rays (//puncho - CR3 r1, DR-775: on every leg again, fallback a
dropped); source is the end whose own faces within SND_WALL_OWN do not count. blocked: the centre ray counted a hit. True when
every ray held and mean (SndWall_Mean) is written
========================
*/
bool idSoundOcclusion::WallLeg( const idVec3& start, const idVec3& end, const idVec3& source, idRenderWorld* renderWorld,
								bool& blocked, float mean[2] )
{
	blocked = false;
	idVec3 direction = end - start;
	direction.Normalize();
	//puncho start - TE7g (step 4): the placed statics whose box meets the box of this sound's rays, gathered once for its four:
	// every trace below (the side rays' ends and their offset traces too) lies within the radius of the listener or the sound,
	// and a static's own test grows a trace's box by a unit (a second unit spares the rounding). In placed order, so a tie
	// keeps the static it kept; past SND_WALL_GATHER_MAX, all of them
	wallGathered = -1;
	if( wallStatics )
	{
		idBounds rays;
		rays.Clear();
		rays.AddPoint( start );		//puncho - CR3: the leg's ends (the listener and the sound for a same-area sound)
		rays.AddPoint( end );
		rays.ExpandSelf( wallRadius + 2.0f );
		const sndPlacedStatic_t* statics = acoustics->GetPlacedStatics();
		int gathered = 0;
		for( int s = 0, count = acoustics->NumPlacedStatics(); s < count && gathered <= SND_WALL_GATHER_MAX; s++ )
		{
			if( statics[s].bounds.IntersectsBounds( rays ) )
			{
				if( gathered < SND_WALL_GATHER_MAX )
				{
					wallGather[gathered] = s;
				}
				gathered++;
			}
		}
		wallGathered = ( gathered <= SND_WALL_GATHER_MAX ) ? gathered : -1;
	}
	//puncho end
	float loss[4][2] = {};
	int hits;
	if( !WallRay( start, end, source, renderWorld, loss[0], hits ) ) { return false; }
	if( hits == 0 ) { return false; }
	blocked = true;
	int count = 1;
	if( wallRays == 2 )
	{
		if( !SndWall_Finite( wallRadius ) ) { return false; }
		idVec3 right = direction.Cross( idVec3( 0.0f, 0.0f, 1.0f ) );
		if( right.Normalize() < 0.01f ) { right.Set( 1.0f, 0.0f, 0.0f ); }
		const idVec3 up = right.Cross( direction );
		const idVec3 offsets[3] = { right * wallRadius, right * -wallRadius, up * wallRadius };
		for( int ray = 0; ray < 3; ray++ )
		{
			idVec3 ends[2] = { start, end };
			// Radius zero must not turn Translation into its point-contents special case.
			if( wallRadius > 0.0f )
			{
				for( int e = 0; e < 2; e++ )
				{
					trace_t offset;
					WallTrace( offset, ends[e], ends[e] + offsets[ray] );	//puncho - TE7g: so an end is not pushed through a static
					idVec3 moved = offset.endpos - ends[e];
					const float length = moved.Normalize();
					ends[e] += Max( 0.0f, length - SND_WALL_PULL ) * moved;
				}
			}
			if( !WallRay( ends[0], ends[1], source, renderWorld, loss[count], hits ) ) { return false; }
			count++;
		}
	}
	return SndWall_Mean( loss, count, mean );
}

/*
========================
idSoundOcclusion::ResolveWalls

//puncho - CR3 (CR3-DESIGN D2): the cvars (RefreshWalls), then WallLeg from the listener to the sound and the fit of build 179
(SndWall_Targets' two halves, bit for bit)
========================
*/
void idSoundOcclusion::ResolveWalls( idSoundEmitterLocal& emitter )
{
	const idSoundWorldLocal& world = *emitter.soundWorld;
	RefreshWalls( world );
	if( wallRays == 0 ) { return; }
	idVec3 direction = emitter.origin - world.listener.pos;
	const float distance = direction.Normalize();
	if( !SndWall_Finite( distance ) || distance <= SND_WALL_NEAR ) { return; }
	wallCounts[0]++;
	bool blocked;
	float mean[2];
	const bool fitted = WallLeg( world.listener.pos, emitter.origin, emitter.origin, world.renderWorld, blocked, mean );
	wallCounts[1] += blocked ? 1 : 0;
	if( fitted )
	{
		SndWall_Fit( mean, GetMuffle(), GetMinCutoff(), emitter.portalLossDb, emitter.portalOcclusion );
	}
}

//puncho start - CR3 (CR3-DESIGN D1 to D3, D6; DR-772)
/*
========================
idSoundOcclusion::RouteLeg

DR-772 (3), fallback (b): WallLeg from start to end with end its source (both legs' rule), answered from the memo when an entry
of this stamp holds the same two ends (model 0 and the placed statics never move); drawn rays (s_occlusionShowRays) always
trace. Its traces count in legCounts, not wallCounts. True when mean is written (WallLeg's result, the memo's or the carry's).
//puncho - CR3 r1: the ends' set of 4 ways (AXCR-P-2), its way made the most recently used. A miss under the budget (AXCR-P-1):
a leg carry holds no result for (new) traces at once when starting, outside the budget, else while this update's budget
traces are under it; a held (moved) leg traces once its age reaches legGate and its last count fits what is left of half
the budget, or nothing was traced yet (a leg over half still gets its turn as the oldest). Any other waits (legCounts[4]):
mean is its carry's, a new leg's none. carry takes every result this update gives
========================
*/
bool idSoundOcclusion::RouteLeg( const idVec3& start, const idVec3& end, idRenderWorld* renderWorld, const bool starting,
								 sndRouteLeg_t& carry, float mean[2] )
{
	const float ends[6] = { start.x, start.y, start.z, end.x, end.y, end.z };
	uint32 hash = 2166136261u;		// FNV-1a over the two ends' bytes
	const byte* bytes = ( const byte* )ends;
	for( int i = 0; i < ( int )sizeof( ends ); i++ )
	{
		hash = ( hash ^ bytes[i] ) * 16777619u;
	}
	sndWallLegMemo_t* set = &wallMemo[ ( hash & ( SND_WALL_MEMO_SETS - 1 ) ) * SND_WALL_MEMO_WAYS ];
	int way = -1;
	for( int w = 0; w < SND_WALL_MEMO_WAYS && way < 0 && !wallShow; w++ )
	{
		if( set[w].stamp == wallMemoStamp && memcmp( set[w].ends, ends, sizeof( ends ) ) == 0 )
		{
			way = w;
		}
	}
	const bool held = carry.update != 0 && carry.update >= legValidFrom;
	//puncho start - CR3 r2 (AXCR-O-8, AXCR-P-5): a starting voice's leg traces at once, outside the budget, unless its carry was
	// seen in the previous update (pad, //puncho - CR3 r3: seen: the leg update of its last lookup, a hit, a trace or a deferral): an idle emitter's
	// carry is its last sound's, another origin and ear
	//puncho - CR3 r3 (AXCR-P-10 = AXCR-O-11, DR-779): the 16-bit seen word in place of the byte (no wrap at 256 updates)
	//puncho - CR3 r4 (AXCR-O-12 = AXCR-P-12, DR-783): the seen word from seenClock, which BeginFrame advances every armed
	// update: legUpdate stands still while no sound resolves legs, so after a silent idle a restart read "seen last update"
	const bool exempt = starting && !( held && carry.seen == ( uint16 )( seenClock - 1u ) );
	legCounts[5] += ( way < 0 && !held ) ? 1 : 0;
	carry.seen = ( uint16 )seenClock;
	//puncho end
	if( way < 0 && legBudget > 0 && !wallShow && !exempt )
	{
		bool trace = legBudgetTraces < legBudget;
		if( held )
		{
			const bool aged = legUpdate - carry.update >= ( uint32 )legGate;
			trace = aged && ( legBudgetTraces == 0 || legBudgetTraces + carry.traces <= legBudget / 2 );
			legRefused = legRefused || ( aged && !trace );
		}
		if( !trace )
		{
			legCounts[4]++;
			//puncho start - CR3 r2 (AXCR-O-7): the queue as ListWallRays shows it: the oldest moved leg waiting, and the distinct
			// moved legs waiting (a leg shared by several emitters' routes is one)
			if( held )
			{
				legOldest = Max( legOldest, ( int )( legUpdate - carry.update ) );
				int w = 0;
				while( w < legWaiting && legWaitHash[w] != hash )
				{
					w++;
				}
				if( w == legWaiting && legWaiting < SND_LEG_WAIT_MAX )
				{
					legWaitHash[legWaiting++] = hash;
				}
			}
			//puncho end
			mean[0] = carry.mean[0];
			mean[1] = carry.mean[1];
			return held && carry.fitted != 0;
		}
	}
	if( way >= 0 )
	{
		legCounts[3]++;
		mean[0] = set[way].mean[0];
		mean[1] = set[way].mean[1];
	}
	else
	{
		const int traces = wallCounts[2];
		const int statics = wallCounts[3];
		bool blocked;
		const bool fitted = WallLeg( start, end, end, renderWorld, blocked, mean );
		const int made = wallCounts[2] - traces;
		legCounts[0]++;
		legCounts[1] += blocked ? 1 : 0;
		legCounts[2] += made;
		legBudgetTraces += exempt ? 0 : made;	//puncho - CR3 r2 (AXCR-P-5)
		wallCounts[2] = traces;
		wallCounts[3] = statics;
		if( !fitted )
		{
			mean[0] = mean[1] = 0.0f;
		}
		// a way of an old stamp, else the set's least recently used
		for( int w = 0; w < SND_WALL_MEMO_WAYS && way < 0; w++ )
		{
			way = ( set[w].stamp != wallMemoStamp ) ? w : way;
		}
		for( int w = 0; w < SND_WALL_MEMO_WAYS && way < 0; w++ )
		{
			way = ( set[w].rank == SND_WALL_MEMO_WAYS - 1 ) ? w : way;
		}
		sndWallLegMemo_t& memo = set[way];
		memcpy( memo.ends, ends, sizeof( ends ) );
		memo.mean[0] = mean[0];
		memo.mean[1] = mean[1];
		memo.stamp = wallMemoStamp;
		memo.traces = ( uint16 )Min( made, 65535 );
		memo.fitted = fitted ? 1 : 0;
	}
	const uint8 rank = set[way].rank;	// the ways' ranks stay 0 to 3, each once (RefreshWalls ranks them by their order)
	for( int w = 0; w < SND_WALL_MEMO_WAYS; w++ )
	{
		if( set[w].rank < rank )
		{
			set[w].rank++;
		}
	}
	set[way].rank = 0;
	carry.mean[0] = mean[0];
	carry.mean[1] = mean[1];
	carry.update = legUpdate;
	carry.traces = ( uint8 )Min( ( int )set[way].traces, 255 );	//puncho - CR3 r3 (AXCR-P-10): a byte, held (a leg traces at most 74)
	carry.fitted = set[way].fitted;
	return set[way].fitted != 0;
}

/*
========================
idSoundOcclusion::RouteHeard

D6 (DR-772 reading 1): false when the route's low-band loss without legs leaves the dry at or under -60 dB, such a route
is not traced. //puncho - CR3 r1 (AXCR-O-2): every occluded positional channel's dry, each by its own curve, range and gain
(gainDb, ResolveEmitter's): under the law its gain + B( I T )( p ) less the loss (p at least the straight metres; none at or
past the channel's range), the stock curve's otherwise. No such channel: false. Evaluations only, no trace
========================
*/
bool idSoundOcclusion::RouteHeard( const idSoundEmitterLocal& emitter, const float gainDb[], const float distance, const float lowDb ) const
{
	const float metres = distance * DOOM_TO_METERS;
	const bool energy = ( emitter.soundWorld->distanceLaw != SND_DISTANCE_MODE_STOCK );
	const double pM = Max( ( double )metres, ( double )emitter.directDistance );
	for( int i = 0; i < emitter.channels.Num(); i++ )
	{
		const idSoundChannel* chan = emitter.channels[i];
		if( ( chan->parms.soundShaderFlags & ( SSF_GLOBAL | SSF_NO_OCCLUSION ) ) != 0 )
		{
			continue;
		}
		if( energy )
		{
			sndDistanceEval_t e;
			if( pM < ( double )chan->routeRangeM && SndDistance_Evaluate( SND_DISTANCE_MODE_ENERGY, chan->distance, pM, false, e ) &&
					!e.exactZero && gainDb[i] + 6.0 * log2( e.amplitude ) - lowDb > SND_DLROUTE_FLOOR_DB )
			{
				return true;
			}
		}
		else if( gainDb[i] + SoundDistanceDB( metres, chan->parms.minDistance, chan->parms.maxDistance ) - lowDb > SND_DLROUTE_FLOOR_DB )
		{
			return true;
		}
	}
	return false;
}

// DR-772 (2): a charged leg adds per band only what it exceeds the route's bend at the leg's own portal by (the jamb that
// turns the route is the wall the ray meets); the high band takes the mid's mean, as the log's
static void SndLeg_Add( const float mean[2], const float bend[3], float loss[3] )
{
	const float leg[3] = { mean[0], mean[1], mean[1] };
	for( int b = 0; b < 3; b++ )
	{
		loss[b] += Max( 0.0f, leg[b] - bend[b] );
	}
}

/*
========================
idSoundOcclusion::RouteLegs

D1 to D3: a kept route's first leg (mask 1: its exit point, moved SND_LEG_MOVE toward the sound, to the sound) and last leg
(mask 2: the listener to lastPoint), each over SND_WALL_NEAR, through RouteLeg; each adds to loss (before the clamp) past
its portal's bend: bendAt at point, the same for lastPoint on one hop, else the bend the flood made at lastPoint, its hop-2
label's turn from the root's direction (ExtendTo's call again on the same two labels). Legs between portals are not traced.
//puncho - CR3 r1 (DR-775): the side rays on every route again (fallback a dropped). (AXCR-P-1) the route's legs carry in the
emitter's entry of its exit and root edges (the hop-1 label's exit edge), else in the entry no route of this update holds
(held, a bit an entry) whose legs are the oldest, emptied first; starting: RouteLeg's
========================
*/
void idSoundOcclusion::RouteLegs( idSoundEmitterLocal& emitter, const sndOccLabel_t& label, const idVec3& point,
								  const idVec3& lastPoint, const float bendAt[3], const int mask, const bool starting, int& held, float loss[3] )
{
	const idSoundWorldLocal& world = *emitter.soundWorld;
	const sndOccLabel_t* root = &label;
	while( root->hops > 1 )
	{
		root = &labels[ root->parent ];
	}
	int slot = -1;
	for( int k = 0; k < 3 && slot < 0; k++ )
	{
		const sndRouteLegCarry_t& c = emitter.legCarry[k];
		slot = ( ( held & BIT( k ) ) == 0 && c.exitEdge == label.exitEdge && c.rootEdge == root->exitEdge ) ? k : slot;
	}
	//puncho start - CR3 r2 (AXCR-O-8): only the root edge changed (his area; an area settles one label per exit edge, so the exit
	// edge is the route's own in an update): the first leg, which barely depends on his area, keeps its carry and plays it as
	// a moved leg until its turn; the last leg's is cleared, a new leg
	for( int k = 0; k < 3 && slot < 0; k++ )
	{
		sndRouteLegCarry_t& c = emitter.legCarry[k];
		if( ( held & BIT( k ) ) == 0 && c.exitEdge == label.exitEdge )
		{
			slot = k;
			c.rootEdge = root->exitEdge;
			memset( &c.leg[1], 0, sizeof( c.leg[1] ) );
		}
	}
	//puncho end
	if( slot < 0 )
	{
		uint32 oldest = 0;
		for( int k = 0; k < 3; k++ )
		{
			const sndRouteLegCarry_t& c = emitter.legCarry[k];
			const uint32 newest = Max( c.leg[0].update, c.leg[1].update );
			if( ( held & BIT( k ) ) == 0 && ( slot < 0 || newest < oldest ) )
			{
				slot = k;
				oldest = newest;
			}
		}
		assert( slot >= 0 );	// at most 3 routes an update
		memset( &emitter.legCarry[slot], 0, sizeof( emitter.legCarry[slot] ) );
		emitter.legCarry[slot].exitEdge = label.exitEdge;
		emitter.legCarry[slot].rootEdge = root->exitEdge;
	}
	held |= BIT( slot );
	sndRouteLegCarry_t& carry = emitter.legCarry[slot];
	float mean[2];
	if( ( mask & 1 ) != 0 )
	{
		idVec3 toSound = emitter.origin - point;
		const float length = toSound.Normalize();
		if( SndWall_Finite( length ) && length > SND_WALL_NEAR &&
				RouteLeg( point + SND_LEG_MOVE * toSound, emitter.origin, world.renderWorld, starting, carry.leg[0], mean ) )
		{
			SndLeg_Add( mean, bendAt, loss );
		}
	}
	if( ( mask & 2 ) != 0 )
	{
		const float length = ( lastPoint - world.listener.pos ).Length();
		if( SndWall_Finite( length ) && length > SND_WALL_NEAR &&
				RouteLeg( world.listener.pos, lastPoint, world.renderWorld, starting, carry.leg[1], mean ) )
		{
			float bendLast[3] = { bendAt[0], bendAt[1], bendAt[2] };
			if( label.hops > 1 )
			{
				const sndOccLabel_t* at = &label;
				while( at->hops > 2 )
				{
					at = &labels[ at->parent ];
				}
				const sndOccLabel_t& root = labels[ at->parent ];
				bendLast[0] = bendLast[1] = bendLast[2] = 0.0f;
				if( ( at->point - root.point ).Length() >= SND_OCC_MIN_SEGMENT )
				{
					Bend( at->dirOut, root.dirOut, bendLast );
				}
			}
			SndLeg_Add( mean, bendLast, loss );
		}
	}
}
//puncho end

/*
========================
idSoundOcclusion::ListWallRays

The command runs between updates on the main thread, so these counts are complete.
A frame with no call leaves a stale stamp and prints zero instead.
========================
*/
void idSoundOcclusion::ListWallRays( const idSoundWorldLocal& world )
{
	const idSoundOcclusion* wall = world.occlusion;
	const bool read = wall != NULL && wall->wallUpdateUs != 0;
	const bool current = read && wall->wallUpdateUs == world.smoothLastUpdateUs;
	//puncho - TE7g: and the traces a static answered (with rule C's closing traces into one, a miss too: AXTE7G-O-6), only with
	// s_acousticWallStatics on and statics placed (as read)
	//puncho - CR3: and the route legs (traced, blocked, their traces, answered by the memo) while s_occlusionRouteWalls is on;
	//puncho - CR3 r1 (AXCR-P-1): and those the trace budget deferred
	//puncho - CR3 r2 (AXCR-O-7, AXCR-O-8): and the new legs (memo misses with no carry), the distinct moved legs deferred and
	// the oldest of them (updates since its carry was traced or answered)
	common->Printf( "wall rays %d radius %.6g scale %.6g%s emitters %d blocked %d traces %d%s%s\n",
		read ? wall->wallRays : s_occlusionRays.GetInteger(),
		read ? wall->wallRadius : s_occlusionRayRadius.GetFloat(),
		read ? wall->wallScale : s_occlusionWallScale.GetFloat(), read ? " (as read)" : " (not read)",
		current ? wall->wallCounts[0] : 0, current ? wall->wallCounts[1] : 0, current ? wall->wallCounts[2] : 0,
		( read && wall->wallStatics ) ? va( " statics %d", current ? wall->wallCounts[3] : 0 ) : "",
		( s_occlusionRouteWalls.GetInteger() != 0 ) ? va( " legs %d blocked %d traces %d memo %d deferred %d new %d waiting %d oldest %d",
				current ? wall->legCounts[0] : 0, current ? wall->legCounts[1] : 0, current ? wall->legCounts[2] : 0,
				current ? wall->legCounts[3] : 0, current ? wall->legCounts[4] : 0, current ? wall->legCounts[5] : 0,
				current ? wall->legWaiting : 0, current ? wall->legOldest : 0 ) : "" );
}
#endif

#if defined( USE_SOUND_MIXER )
//puncho start - WP-R3a12 R3a2 (R-R3-11 to R-R3-17): the edge cache, the zone tables, the label snapshot, the per-zone
// call, the range collector and the route dump. Every line stays below the last profile event (DR-322); the mixer build
// only, the one that compiles snd_roomroute.cpp. Nothing here runs on a map with no bake; nothing consumes the values yet
#include "snd_roomroute.h"
#include "snd_roomflood.h"		//puncho - PB3: the room flood over the doorways

// R-R3-13: representation checks only. The snapshot is filled member by member, never through a cast of the pool
static_assert( SND_ROUTE_MAX_LABELS == SND_OCC_MAX_LABELS, "the snapshot holds the whole pool" );
static_assert( SND_ROUTE_MAX_HOPS == SND_OCC_MAX_HOPS, "the core's chain limit is the flood's" );
static_assert( sizeof( sndRouteLabel_t ) == sizeof( sndOccLabel_t ), "a route label is a flood label's size" );
static_assert( offsetof( sndRouteLabel_t, point ) == offsetof( sndOccLabel_t, point ), "point" );
static_assert( offsetof( sndRouteLabel_t, dirOut ) == offsetof( sndOccLabel_t, dirOut ), "dirOut" );
static_assert( offsetof( sndRouteLabel_t, lastPoint ) == offsetof( sndOccLabel_t, lastPoint ), "lastPoint" );
static_assert( offsetof( sndRouteLabel_t, dist ) == offsetof( sndOccLabel_t, dist ), "dist" );
static_assert( offsetof( sndRouteLabel_t, loss ) == offsetof( sndOccLabel_t, loss ), "loss" );
static_assert( offsetof( sndRouteLabel_t, area ) == offsetof( sndOccLabel_t, area ), "area" );
static_assert( offsetof( sndRouteLabel_t, exitEdge ) == offsetof( sndOccLabel_t, exitEdge ), "exitEdge" );
static_assert( offsetof( sndRouteLabel_t, parent ) == offsetof( sndOccLabel_t, parent ), "parent" );
static_assert( offsetof( sndRouteLabel_t, hops ) == offsetof( sndOccLabel_t, hops ), "hops" );
static_assert( offsetof( sndRouteLabel_t, pad ) == offsetof( sndOccLabel_t, pad ), "pad" );

static const float	SND_ROUTE_UNITS_TO_M = 0.0254f;		// the edge cache's areas are in m^2
static const float	SND_ROUTE_DUMP_RANGE = 512.0f;		// R-R3-15, units: a zone's range with no channel and no route
//puncho - PB3r1 (AXPB3P-3): the area flood's ranges PrepareRoomFlood extends it to, doubling, for a label in a lagging P's area
static const float	SND_ROOMFLOOD_SEED_STEP = 256.0f;
static const float	SND_ROOMFLOOD_SEED_RANGE = 4096.0f;

//puncho start - PB2b (AXPB2AP-1): ResolveZoneRoute's last resolution, on a map whose zones split (several rooms a
// group, each resolving its group's route). The core's input is the group's candidates (CollectZone of the snapshot,
// itself fixed by the flood's stamp and requested range and the snapshot's label count), the range, the listener, the
// aperture and the held state (heldDir only when hasHeld). The next room of the same flood and group reuses the
// candidates the scratch still holds; with the same other inputs, bit for bit, it reuses the output too. Rooms of one
// group follow each other in the preparation's and the shadow pass's order (a group's extra rooms are consecutive ids)
//puncho - PB4 (AXPB2BP-1's remainder): the range left the key. The core reads it once, as the test dist < range on each
// candidate (snd_roomroute.cpp, SndRoute_Resolve step 1), so two ranges that pass the same candidates give the same output
// bit for bit: a resolution is kept with the interval ( rangeLow, rangeHigh ] in which its candidates' test does not change
// (the largest candidate dist below its range, the least at or above it), and a range inside it reuses the output. A
// larger range that admits no further exit is a hit; one that admits one is not (PB3's "not bit-identical" stands for it)
struct sndRouteMemoKey_t
{
	float			listener[3];
	float			aperture;
	float			heldDir[3];		// 0 without hasHeld: the core reads it only with
	int				hasHeld;
};
struct sndRouteMemo_t
{
	int				group;			// the group whose candidates routeCandidates holds; -1 none
	uint32			stamp;			// the flood's
	float			requested;
	int				labels;			// snapshotLabels
	int				numCandidates;
	int				hasOut;			// key, out and result are one resolution's
	sndRouteMemoKey_t key;
	float			rangeLow;		//puncho - PB4: the ranges in ( rangeLow, rangeHigh ] give this output
	float			rangeHigh;
	int				result;
	sndRouteOut_t	out;
};
//puncho end

//puncho - PB2br1 (AXPB2BM-2): from BeginFrame's dirty reset (a wrap of the stamp included): no memo, scratch or room flood
// key of an older flood is kept; O( groups ) stores
void idSoundOcclusion::ClearRouteMemo()
{
	for( int g = 0; routeMemo != NULL && g < 2 * numRouteZones; g++ )	//puncho - PB3r1 (AXPB3P-4): two a group
	{
		routeMemo[g].group = -1;
	}
	if( routeCandGroup != NULL )
	{
		*routeCandGroup = -1;
	}
	roomFloodStamp = 0;
	roomFloodP = -1;		//puncho - PB3r1 (AXPB3M-1): no room routes by the old flood (RoomFloodRoutes tests the stamp too)
}

/*
========================
idSoundOcclusion::InitRoutes

R-R3-11, R-R3-12, C-R3-3, C-R3-4: from Init at the begin hook, one TAG_AUDIO block, zeroed: the snapshot, the edge cache,
the candidates, each area's zone, zone to areas, the range collector. A failure is fatal like the flood's. One line
gives the block's size (A-R3-9); with developer, each area's zone and each edge (A-R3-8).
========================
*/
void idSoundOcclusion::InitRoutes( const idSoundAcoustics& acousticsIn )
{
	assert( routeBlock == NULL );
	numRouteEdges = acousticsIn.NumEdges();
	//puncho - PB2a (D4, trap 7): the route tables by group, as today; the sources' registered rooms, wet reach and shadow
	// energy by room (the records), never fewer than the groups
	numRouteZones = Max( acousticsIn.NumGroups(), 0 );
	numRouteRooms = Max( acousticsIn.NumZones(), numRouteZones );
	const size_t snapshotBytes = SND_ROUTE_MAX_LABELS * sizeof( sndRouteLabel_t );
	const size_t edgeBytes = ( size_t )numRouteEdges * sizeof( sndRouteEdge_t );
	const size_t candidateBytes = SND_ROUTE_MAX_LABELS * sizeof( int );
	const size_t areaBytes = ( size_t )numAreas * sizeof( int );
	const size_t firstBytes = ( size_t )( numRouteZones + 1 ) * sizeof( int );
	const size_t rangeBytes = ( size_t )numRouteZones * sizeof( float );
	//puncho - R3b2 (R-R3-35, C-R3-15): the neighbour walk's queue (8,192 B), its seen bytes (A) and the registered flags (Z)
	const size_t queueBytes = 2 * SND_ROOMNBR_MAX_AREAS * sizeof( int );
	//puncho - R3b2 round 2 (AXR3b2S-1): the sources' wet reach, a second range set after the dry one (4 B a zone)
	//puncho - R3b2 round 3 (AXR3b2S2-1): then the shadow pass's energy and serial (8 B a zone)
	//puncho - PB2a: the wet reach, the shadow pass's energy and serial, the room's group (4 B each) and the registered flag
	// (1 B) a room; the dry ranges stay a group's
	const size_t roomRangeBytes = ( size_t )numRouteRooms * sizeof( float );
	const size_t shadowBytes = ( size_t )numRouteRooms * ( sizeof( float ) + sizeof( unsigned int ) );
	const size_t groupBytes = ( size_t )numRouteRooms * sizeof( int );
	//puncho - PB2b (AXPB2AP-1): the route memo only where a zone split, so every other map's block is as before
	//puncho - PB2br1 (AXPB2BP-1): one a group, D4 numbering a group's extra rooms after every main room; then the int naming
	// the group whose candidates the scratch holds
	//puncho - PB3r1 (AXPB3P-4): two a group, the listed rooms' (a held direction) and the shadow pass's (none), so one does
	// not evict the other on every update
	const size_t memoBytes = ( numRouteRooms > numRouteZones ) ? 2 * ( size_t )numRouteZones * sizeof( sndRouteMemo_t ) + sizeof( int ) : 0;
	static_assert( sizeof( sndRouteMemo_t ) % sizeof( int ) == 0, "PB2b: the parts after the memo stay 4-byte aligned" );
	const size_t blockBytes = snapshotBytes + edgeBytes + candidateBytes + areaBytes + firstBytes + areaBytes + rangeBytes + roomRangeBytes +
							  shadowBytes + groupBytes + memoBytes + queueBytes + ( size_t )numAreas + ( size_t )numRouteRooms;
	routeBlock = ( byte* )Mem_Alloc16( blockBytes, TAG_AUDIO );
	if( routeBlock == NULL )
	{
		common->FatalError( "sound routes: %s: no memory for the route tables (%d bytes)", acousticsIn.GetMapName(), ( int )blockBytes );
	}
	memset( routeBlock, 0, blockBytes );
	routeBlockBytes = ( int )blockBytes;
	// the snapshot first, on the block's 16 bytes; every later part is 4-byte aligned
	byte* part = routeBlock;
	snapshot = ( sndRouteLabel_t* )part;
	part += snapshotBytes;
	routeEdges = ( sndRouteEdge_t* )part;
	part += edgeBytes;
	routeCandidates = ( int* )part;
	part += candidateBytes;
	zoneOfArea = ( int* )part;
	part += areaBytes;
	zoneFirst = ( int* )part;
	part += firstBytes;
	zoneAreas = ( int* )part;
	part += areaBytes;
	zoneRanges = ( float* )part;
	part += rangeBytes;
	zoneWetRanges = ( float* )part;
	part += roomRangeBytes;		//puncho - PB2a: a room's, as the two shadow arrays, the groups and the flags below
	roomShadow.energy = ( float* )part;
	part += roomRangeBytes;
	roomShadow.serial = ( unsigned int* )part;
	part += ( size_t )numRouteRooms * sizeof( unsigned int );
	roomShadow.numZones = numRouteRooms;
	SndRoomShadow_Clear( roomShadow );
	roomGroup = ( int* )part;
	part += groupBytes;
	//puncho - PB2b (AXPB2AP-1): no resolution kept (the block is zeroed: group 0 would read as one)
	routeMemo = ( memoBytes > 0 ) ? ( sndRouteMemo_t* )part : NULL;
	routeCandGroup = ( memoBytes > 0 ) ? ( int* )( part + 2 * ( size_t )numRouteZones * sizeof( sndRouteMemo_t ) ) : NULL;	//puncho - PB2br1 (AXPB2BP-1); PB3r1: two a group
	ClearRouteMemo();
	part += memoBytes;
	neighbourQueue = ( int* )part;
	part += queueBytes;
	neighbourSeen = ( byte* )part;
	part += numAreas;
	zoneRegistered = ( byte* )part;
	assert( part + numRouteRooms == routeBlock + blockBytes );
	//puncho - R3b2 (R-R3-40's lossNonnegative): a door record's losses replace the shut cvars; one negative (or NaN) one
	// and no source's wet search may be pruned on this map
	doorLossNonnegative = true;
	for( int d = 0; d < acousticsIn.NumDoors(); d++ )
	{
		const sndBakeDoor_t& door = acousticsIn.GetDoors()[d];
		doorLossNonnegative = doorLossNonnegative && door.lossDb[0] >= 0.0f && door.lossDb[1] >= 0.0f && door.lossDb[2] >= 0.0f;
	}

	// R-R3-11: a winding's first SND_ROUTE_MAX_POINTS points (the rest cut and counted), its whole area in float as
	// idWinding::GetArea gives it times 0.0254^2, the plane's normal (into the area that lists the edge)
	const sndPortalEdge_t* edges = acousticsIn.GetEdges();
	routeEdgesCut = 0;
	for( int e = 0; e < numRouteEdges; e++ )
	{
		const sndPortalEdge_t& q = edges[e];
		const idWinding& w = *q.w;
		sndRouteEdge_t& r = routeEdges[e];
		r.otherArea = q.otherArea;
		r.numPoints = Min( w.GetNumPoints(), SND_ROUTE_MAX_POINTS );
		routeEdgesCut += ( w.GetNumPoints() > SND_ROUTE_MAX_POINTS ) ? 1 : 0;
		r.areaM2 = w.GetArea() * SND_ROUTE_UNITS_TO_M * SND_ROUTE_UNITS_TO_M;
		r.normal[0] = q.plane.Normal().x;
		r.normal[1] = q.plane.Normal().y;
		r.normal[2] = q.plane.Normal().z;
		for( int p = 0; p < r.numPoints; p++ )
		{
			r.points[p][0] = w[p].x;
			r.points[p][1] = w[p].y;
			r.points[p][2] = w[p].z;
		}
	}

	// R-R3-12: each area's zone, -1 out of the bake's zones; then zone to areas: a count a zone, the offsets, one fill in
	// area order that leaves each offset at its zone's end, and the offsets moved back one zone
	const sndBakeArea_t* areas = acousticsIn.GetAreas();
	for( int a = 0; a < numAreas; a++ )
	{
		const int zone = areas[a].zone;
		zoneOfArea[a] = ( zone >= 0 && zone < numRouteZones ) ? zone : -1;
		if( zoneOfArea[a] != -1 )
		{
			zoneFirst[zone + 1]++;
		}
	}
	for( int z = 0; z < numRouteZones; z++ )
	{
		zoneFirst[z + 1] += zoneFirst[z];
	}
	for( int a = 0; a < numAreas; a++ )
	{
		if( zoneOfArea[a] != -1 )
		{
			zoneAreas[ zoneFirst[ zoneOfArea[a] ]++ ] = a;
		}
	}
	for( int z = numRouteZones; z > 0; z-- )
	{
		zoneFirst[z] = zoneFirst[z - 1];
	}
	zoneFirst[0] = 0;
	//puncho - PB2a: each room's group: BAK_ROOMS.zone (SndBakeStep1 proved room g < groups in group g, every group under
	// the count); a file with no room sections has one record a group, room g is group g; -1 out of the groups
	const sndBakeRoom_t* bakeRooms = ( acousticsIn.NumRooms() == numRouteRooms ) ? acousticsIn.GetRooms() : NULL;
	for( int r = 0; r < numRouteRooms; r++ )
	{
		const int group = ( bakeRooms != NULL ) ? bakeRooms[r].zone : r;
		roomGroup[r] = ( group >= 0 && group < numRouteZones ) ? group : -1;
	}

	common->Printf( "sound routes: %s: %d edges (%d windings cut to %d points), %d areas, %d zones, %d bytes\n", acousticsIn.GetMapName(),
					numRouteEdges, routeEdgesCut, SND_ROUTE_MAX_POINTS, numAreas, numRouteZones, routeBlockBytes );
	if( numRouteRooms != numRouteZones )
	{
		//puncho - PB2a: a line of its own, only on a map whose zones split, so the line above keeps its form
		common->Printf( "sound routes: %s: %d rooms over the %d zones; the extra rooms route by their zone\n", acousticsIn.GetMapName(), numRouteRooms, numRouteZones );
	}
	for( int a = 0; a < numAreas; a++ )
	{
		common->DPrintf( "sound routes: area %d zone %d\n", a, zoneOfArea[a] );
	}
	for( int e = 0; e < numRouteEdges; e++ )
	{
		common->DPrintf( "sound routes: edge %d otherArea %d points %d areaM2 %.9g\n", e, routeEdges[e].otherArea, routeEdges[e].numPoints,
						 routeEdges[e].areaM2 );
	}
	InitRoomFlood( acousticsIn );	//puncho - PB3: only with openings
}

/*
========================
idSoundOcclusion::InitRoomFlood

//puncho - PB3 (D8): from InitRoutes, only on a bake with openings and its room sections whole (one room a record): one
TAG_AUDIO block, zeroed, freed by the destructor: the graph's and the flood's heads, the flood's labels, the openings'
edges, each edge's plane, reverse, door and loss, each room's edges, the core's zone table (each room its own), each
room's areas, the core's candidates, then the bytes (each room's settled count, the walk's seen flags, the reach;
//puncho - PB4r1 (AXPB4M-2): the labels' popped flags dropped, never read). A failure is fatal like the route block's.
One line gives the openings and the bytes
========================
*/
void idSoundOcclusion::InitRoomFlood( const idSoundAcoustics& acousticsIn )
{
	assert( roomBlock == NULL );
	const int numOpenings = acousticsIn.NumOpenings();
	const int numProbes = acousticsIn.NumProbes();
	if( numOpenings <= 0 || acousticsIn.GetOpenings() == NULL || acousticsIn.NumRooms() != numRouteRooms || acousticsIn.NumProbeRooms() != numProbes
			|| numRouteRooms <= 0 )
	{
		return;
	}
	const int numEdges = 2 * numOpenings;
	const int numRooms = numRouteRooms;
	const sndBakeArea_t* areas = acousticsIn.GetAreas();
	const int32* probeRooms = acousticsIn.GetProbeRooms();
	const sndBakeProbe_t* probes = acousticsIn.GetProbes();
	// each room's areas: the areas ascending, each one's own probes (its BAK_AREAS range, of its own area), a room listed
	// once an area. Counted here, filled below
	idTempArray<int> lastArea( ( unsigned int )numRooms );
	idTempArray<int> perRoom( ( unsigned int )numRooms );
	for( int r = 0; r < numRooms; r++ )
	{
		lastArea[r] = -1;
		perRoom[r] = 0;
	}
	//puncho - PB4r1 (AXPB4P-3): and an area with none of its own probes is its group's main room's (room z = group z), as
	// SndRoomOfPoint gives a point there: P is then that room with the listener in one of its areas (the seed is the listener)
	int numPairs = 0;
	for( int a = 0; a < numAreas; a++ )
	{
		bool own = false;
		for( int p = areas[a].firstProbe, end = p + areas[a].probeCount; p < end; p++ )
		{
			const int r = probeRooms[p];
			if( probes[p].area == a && r >= 0 && r < numRooms && lastArea[r] != a )
			{
				lastArea[r] = a;
				perRoom[r]++;
				numPairs++;
			}
			own = own || ( probes[p].area == a && r >= 0 && r < numRooms );
		}
		const int mainRoom = areas[a].zone;
		if( !own && mainRoom >= 0 && mainRoom < numRooms && lastArea[mainRoom] != a )
		{
			lastArea[mainRoom] = a;
			perRoom[mainRoom]++;
			numPairs++;
		}
	}

	const size_t graphBytes = ( sizeof( sndRoomFloodGraph_t ) + 15 ) & ~( size_t )15;
	const size_t stateBytes = ( sizeof( sndRoomFloodState_t ) + 15 ) & ~( size_t )15;
	const size_t parmsBytes = ( sizeof( sndRoomFloodParms_t ) + 15 ) & ~( size_t )15;	//puncho - PB3r1 (AXPB3P-2)
	const size_t labelBytes = SND_ROOMFLOOD_MAX_LABELS * sizeof( sndRouteLabel_t );
	const size_t edgeBytes = ( size_t )numEdges * ( sizeof( sndRouteEdge_t ) + 4 * sizeof( float ) + 2 * sizeof( int ) );	// edge, plane, loss, reverse, door
	const size_t roomBytes = ( size_t )numRooms * 3 * sizeof( int ) + ( size_t )( numRooms + 1 ) * sizeof( int ) + ( size_t )numPairs * sizeof( int ) +
							 4 * sizeof( int );	// edges, zone table, area offsets, areas, candidates
	const size_t settledBytes = ( ( size_t )numRooms * SND_ROOMFLOOD_SETTLED * sizeof( short ) + 3 ) & ~( size_t )3;
	const size_t flagBytes = 3 * ( size_t )numRooms;	//puncho - PB3r1 (AXPB3C-2): + the reach; PB4r1 (AXPB4M-2): no popped flags
	const size_t blockBytes = graphBytes + stateBytes + parmsBytes + labelBytes + edgeBytes + roomBytes + settledBytes + flagBytes;
	roomBlock = ( byte* )Mem_Alloc16( blockBytes, TAG_AUDIO );
	if( roomBlock == NULL )
	{
		common->FatalError( "sound routes: %s: no memory for the room flood (%d bytes)", acousticsIn.GetMapName(), ( int )blockBytes );
	}
	memset( roomBlock, 0, blockBytes );
	roomBlockBytes = ( int )blockBytes;
	byte* part = roomBlock;
	roomGraph = ( sndRoomFloodGraph_t* )part;
	part += graphBytes;
	roomFlood = ( sndRoomFloodState_t* )part;
	part += stateBytes;
	roomFloodParms = ( sndRoomFloodParms_t* )part;		//puncho - PB3r1 (AXPB3P-2)
	part += parmsBytes;
	roomFlood->labels = ( sndRouteLabel_t* )part;
	part += labelBytes;
	roomGraph->edges = ( sndRouteEdge_t* )part;
	part += ( size_t )numEdges * sizeof( sndRouteEdge_t );
	roomGraph->planeDist = ( float* )part;
	part += ( size_t )numEdges * sizeof( float );
	roomEdgeLoss = ( float* )part;
	part += ( size_t )numEdges * 3 * sizeof( float );
	roomGraph->reverse = ( int* )part;
	part += ( size_t )numEdges * sizeof( int );
	roomGraph->door = ( int* )part;
	part += ( size_t )numEdges * sizeof( int );
	roomGraph->roomEdges = ( int* )part;
	part += ( size_t )numRooms * 2 * sizeof( int );
	roomSelf = ( int* )part;
	part += ( size_t )numRooms * sizeof( int );
	roomAreaFirst = ( int* )part;
	part += ( size_t )( numRooms + 1 ) * sizeof( int );
	roomAreas = ( int* )part;
	part += ( size_t )numPairs * sizeof( int );
	roomCandidates = ( int* )part;
	part += 4 * sizeof( int );
	roomFlood->settled = ( short* )part;
	part += settledBytes;
	roomFlood->numSettled = ( unsigned char* )part;
	part += numRooms;
	roomSeen = ( unsigned char* )part;
	part += numRooms;
	roomReach = ( unsigned char* )part;		//puncho - PB3r1 (AXPB3C-2)
	part += numRooms;
	assert( part == roomBlock + blockBytes );

	// the areas' offsets, then the fill in the count's order
	roomAreaFirst[0] = 0;
	for( int r = 0; r < numRooms; r++ )
	{
		roomAreaFirst[r + 1] = roomAreaFirst[r] + perRoom[r];
		lastArea[r] = -1;
		perRoom[r] = roomAreaFirst[r];
	}
	for( int a = 0; a < numAreas; a++ )
	{
		bool own = false;
		for( int p = areas[a].firstProbe, end = p + areas[a].probeCount; p < end; p++ )
		{
			const int r = probeRooms[p];
			if( probes[p].area == a && r >= 0 && r < numRooms && lastArea[r] != a )
			{
				lastArea[r] = a;
				roomAreas[perRoom[r]++] = a;
			}
			own = own || ( probes[p].area == a && r >= 0 && r < numRooms );
		}
		const int mainRoom = areas[a].zone;		//puncho - PB4r1 (AXPB4P-3): as counted
		if( !own && mainRoom >= 0 && mainRoom < numRooms && lastArea[mainRoom] != a )
		{
			lastArea[mainRoom] = a;
			roomAreas[perRoom[mainRoom]++] = a;
		}
	}
	for( int r = 0; r < numRooms; r++ )
	{
		roomSelf[r] = r;
	}
	SndRoomFlood_BuildGraph( acousticsIn.GetOpenings(), numOpenings, numRooms, *roomGraph );
	numRoomOpenings = numOpenings;
	roomFlood->startRoom = -1;
	roomFloodP = -1;
	roomFloodStamp = 0;
	roomReachedP = -1;		//puncho - PB3r1 (AXPB3C-2)
	common->Printf( "sound routes: %s: %d openings between rooms (%d room edges), the room flood %d bytes\n", acousticsIn.GetMapName(), numOpenings,
					numEdges, roomBlockBytes );
}

/*
========================
idSoundOcclusion::GetRouteEdges
========================
*/
const sndRouteEdge_t* idSoundOcclusion::GetRouteEdges( int& count ) const
{
	count = numRouteEdges;
	return routeEdges;
}

/*
========================
idSoundOcclusion::NumRouteZones
========================
*/
int idSoundOcclusion::NumRouteZones() const
{
	return numRouteZones;
}

//puncho start - PB2a
int idSoundOcclusion::NumRouteRooms() const
{
	return numRouteRooms;
}

int idSoundOcclusion::RoomGroup( const int room ) const
{
	return ( room >= 0 && room < numRouteRooms ) ? roomGroup[room] : -1;
}
//puncho end

/*
========================
idSoundOcclusion::ZoneOfArea
========================
*/
int idSoundOcclusion::ZoneOfArea( const int area ) const
{
	return ( area >= 0 && area < numAreas ) ? zoneOfArea[area] : -1;
}

/*
========================
idSoundOcclusion::ZoneAreas
========================
*/
const int* idSoundOcclusion::ZoneAreas( const int zone, int& count ) const
{
	if( zone < 0 || zone >= numRouteZones )
	{
		count = 0;
		return NULL;
	}
	count = zoneFirst[zone + 1] - zoneFirst[zone];
	return zoneAreas + zoneFirst[zone];
}

/*
========================
idSoundOcclusion::ZoneRange

R-R3-15: this update's range, the largest any emitter of the zone was resolved to since BeginFrame cleared it.
========================
*/
float idSoundOcclusion::ZoneRange( const int zone ) const
{
	return ( acoustics->IsArmed() && zone >= 0 && zone < numRouteZones ) ? zoneRanges[zone] : 0.0f;
}

/*
========================
idSoundOcclusion::ClearZoneRanges

R-R3-15, from BeginFrame: one memset of 4 bytes a zone each gated frame, a clean flood's too (C-R3-2's update cost).
========================
*/
void idSoundOcclusion::ClearZoneRanges()
{
	memset( zoneRanges, 0, ( size_t )numRouteZones * sizeof( float ) );
	memset( zoneRegistered, 0, ( size_t )numRouteRooms );	//puncho - R3b2 (R-R3-35): Z bytes, with the ranges; PB2a: a room's
	memset( zoneWetRanges, 0, ( size_t )numRouteRooms * sizeof( float ) );	//puncho - R3b2 round 2 (AXR3b2S-1); PB2a: a room's
}

/*
========================
idSoundOcclusion::RaiseZoneRange

R-R3-15, from ResolveEmitter: one lookup and one compare an emitter resolved. A range not finite (IsNAN takes
infinities too, AXR3-9) or not larger is no raise; an area in no zone (or -1) raises nothing.
========================
*/
void idSoundOcclusion::RaiseZoneRange( const int area, const float range )
{
	const int zone = ZoneOfArea( area );
	if( zone != -1 && !IsNAN( range ) && range > zoneRanges[zone] )
	{
		zoneRanges[zone] = range;
	}
}

/*
========================
idSoundOcclusion::PrepareRoutes

R-R3-13, R-R3-14, C-R3-2: the flood extended to rangeUnits, then every label it holds copied into the snapshot member by
member (idVec3 to floats) and stamped with the flood's generation and its requested range. A later ExtendTo only appends
labels past the snapshot and settles only labels at or past that range, so a resolution at most that range reads the
flood as it was copied.
========================
*/
void idSoundOcclusion::PrepareRoutes( const float rangeUnits )
{
	ExtendTo( rangeUnits );
	for( int i = 0; i < numLabels; i++ )
	{
		const sndOccLabel_t& from = labels[i];
		sndRouteLabel_t& to = snapshot[i];
		to.point[0] = from.point.x;
		to.point[1] = from.point.y;
		to.point[2] = from.point.z;
		to.dirOut[0] = from.dirOut.x;
		to.dirOut[1] = from.dirOut.y;
		to.dirOut[2] = from.dirOut.z;
		to.lastPoint[0] = from.lastPoint.x;
		to.lastPoint[1] = from.lastPoint.y;
		to.lastPoint[2] = from.lastPoint.z;
		to.dist = from.dist;
		to.loss[0] = from.loss[0];
		to.loss[1] = from.loss[1];
		to.loss[2] = from.loss[2];
		to.area = from.area;
		to.exitEdge = from.exitEdge;
		to.parent = from.parent;
		to.hops = from.hops;
		to.pad = from.pad;
	}
	snapshotLabels = numLabels;
	snapshotStamp = stamp;
	snapshotRange = requested;
}

/*
========================
idSoundOcclusion::CollectZone

R-R3-14, AXP-6: the zone's candidates, its areas ascending and each area's settled labels least dist first, as
indices into the snapshot: at most 3 an area and SND_ROUTE_MAX_LABELS in all. A label made after the preparation is not
in the snapshot and is left out; one made before it but settled after lies at or past the prepared range, which the
core's range test refuses.
========================
*/
int idSoundOcclusion::CollectZone( const int zone, int* out ) const
{
	int count = 0;
	for( int i = zoneFirst[zone], end = zoneFirst[zone + 1]; i < end; i++ )
	{
		const sndOccLabel_t* areaLabels[3];
		const int settled = GetAreaLabels( zoneAreas[i], areaLabels );
		for( int k = 0; k < settled && count < SND_ROUTE_MAX_LABELS; k++ )
		{
			const int index = ( int )( areaLabels[k] - labels );
			if( index < snapshotLabels )
			{
				out[count++] = index;
			}
		}
	}
	return count;
}

/*
========================
idSoundOcclusion::ResolveZoneRoute

R-R3-14. Every way out runs the core, which writes every output first: with no candidate it gives valid 0 with the
target at the listener.
========================
*/
bool idSoundOcclusion::ResolveZoneRoute( const int zone, const float rangeUnits, const float listener[3], const float aperture,
		const float heldDir[3], const bool hasHeld, sndRouteOut_t& out, sndRouteTrace_t* trace ) const
{
	//puncho start - PB3 (D8): a room of P's group other than P: its settled labels of the room flood as the candidates, that
	// flood's labels, the openings' edges and each room its own zone, to the same core. Never the group's area labels: they
	// route the group, which holds the listener
	if( RoomFloodRoutes( zone ) )
	{
		//puncho - PB3r1 (AXPB3P-2): the flood popped as far as this range first (resumed, never redone): every label below
		// it is then what one whole flood would have settled, and the core passes only those (dist < range)
		SndRoomFlood_Extend( *roomGraph, *roomFloodParms, *roomFlood, rangeUnits, false );
		//puncho - PB4r1 (AXPB4P-1): a flood that filled its label pool settles no more rooms, so a room it has not settled is not
		// reached (RoomFloodReached: its sources fold into P, as the pool full says), whatever SndRoomFlood_Reach's topology
		// kept. Final for this flood: its settled counts only grow and a full pool takes no label
		if( roomFlood->capHit )
		{
			for( int r = 0; r < numRouteRooms; r++ )
			{
				roomReach[r] = ( roomFlood->numSettled[r] != 0 ) ? roomReach[r] : ( unsigned char )0;
			}
		}
		sndRouteIn_t in;
		const int settled = acoustics->IsArmed() ? roomFlood->numSettled[zone] : 0;
		for( int i = 0; i < settled; i++ )
		{
			roomCandidates[i] = roomFlood->settled[zone * SND_ROOMFLOOD_SETTLED + i];
		}
		in.labels = roomFlood->labels;
		in.numLabels = roomFlood->numLabels;
		in.edges = roomGraph->edges;
		in.numEdges = roomGraph->numEdges;
		in.zoneOfArea = roomSelf;
		in.numAreas = numRouteRooms;
		in.candidates = roomCandidates;
		in.numCandidates = settled;
		in.zone = zone;
		in.range = rangeUnits;
		in.aperture = aperture;
		in.hasHeld = hasHeld;
		for( int k = 0; k < 3; k++ )
		{
			in.listener[k] = listener[k];
			in.heldDir[k] = ( heldDir != NULL ) ? heldDir[k] : 0.0f;
		}
		const int roomResult = SndRoute_Resolve( in, out );
#if !defined( ID_RETAIL ) || defined( ID_RETAIL_INTERNAL )
		if( trace != NULL )
		{
			trace->in = in;
			trace->result = roomResult;
		}
#else
		( void )roomResult;
#endif
		return out.valid != 0;
	}
	//puncho end
	//puncho - PB2a (D4): zone is a room; the route is its group's, the group's areas and labels, as today's zone's. A main
	// room (room g < the groups) is its own group, so every route resolved today resolves the same
	const int group = RoomGroup( zone );
	const bool ready = acoustics->IsArmed() && group >= 0 && group < numRouteZones && snapshotStamp != 0 && snapshotStamp == stamp &&
					   rangeUnits <= snapshotRange;
	sndRouteIn_t in;
	in.labels = snapshot;
	in.numLabels = snapshotLabels;
	in.edges = routeEdges;
	in.numEdges = numRouteEdges;
	in.zoneOfArea = zoneOfArea;
	in.numAreas = numAreas;
	in.candidates = routeCandidates;
	in.numCandidates = 0;
	in.zone = ( group >= 0 ) ? group : zone;	// a room with no group keeps today's input: no candidate, valid 0
	in.range = rangeUnits;
	in.aperture = aperture;
	in.hasHeld = hasHeld;
	for( int k = 0; k < 3; k++ )
	{
		in.listener[k] = listener[k];
		in.heldDir[k] = ( heldDir != NULL ) ? heldDir[k] : 0.0f;
	}
	//puncho start - PB2b (AXPB2AP-1): on a map whose zones split, the last resolution's candidates for the same group and
	// flood (routeCandidates still holds them), and its output for the same inputs bit for bit; else as before, kept
	//puncho - PB2br1 (AXPB2BP-1): one memo a group, so a group's rooms reuse it whatever comes between them (D4 numbers the
	// main rooms 0..G-1, the extra rooms after). The scratch holds the candidates of *routeCandGroup's memo; an output reused
	// with no trace asked needs none
	//puncho - PB3r1 (AXPB3P-4): the group's entry for a held direction (the listed rooms) or for none (the shadow pass)
	sndRouteMemo_t* const memo = ( ready && routeMemo != NULL ) ? &routeMemo[2 * group + ( in.hasHeld ? 0 : 1 )] : NULL;
	const bool sameFlood = ( memo != NULL && memo->group == group && memo->stamp == stamp && memo->labels == snapshotLabels &&
							 memcmp( &memo->requested, &requested, sizeof( requested ) ) == 0 );
	int result;
	sndRouteMemoKey_t key;
	memset( &key, 0, sizeof( key ) );
	key.aperture = in.aperture;
	key.hasHeld = in.hasHeld ? 1 : 0;
	for( int k = 0; k < 3; k++ )
	{
		key.listener[k] = in.listener[k];
		key.heldDir[k] = in.hasHeld ? in.heldDir[k] : 0.0f;
	}
	//puncho - PB4 (AXPB2BP-1): the range inside the kept interval in place of the same range
	const bool sameOut = sameFlood && memo->hasOut != 0 && memcmp( &memo->key, &key, sizeof( key ) ) == 0 && memo->rangeLow < in.range &&
						 in.range <= memo->rangeHigh;
	if( !ready )
	{
		in.numCandidates = 0;
	}
	else if( sameFlood && ( *routeCandGroup == group || ( sameOut && trace == NULL ) ) )
	{
		in.numCandidates = memo->numCandidates;
	}
	else
	{
		in.numCandidates = CollectZone( group, routeCandidates );
		if( routeCandGroup != NULL )
		{
			*routeCandGroup = group;
		}
	}
	if( sameOut )
	{
		out = memo->out;
		result = memo->result;
	}
	else
	{
		result = SndRoute_Resolve( in, out );
		if( memo != NULL )
		{
			memo->group = group;
			memo->stamp = stamp;
			memo->requested = requested;
			memo->labels = snapshotLabels;
			memo->numCandidates = in.numCandidates;
			memo->hasOut = 1;
			memo->key = key;
			memo->result = result;
			memo->out = out;
			//puncho start - PB4 (AXPB2BP-1): the interval of ranges that pass these candidates as this one did: above the
			// largest dist below it, up to the least at or above it. A dist that is not a number passes no range; a range
			// that is not a number (none passes) keeps an empty interval
			float low = -idMath::INFINITUM;		// past them a range only misses (a bound kept tighter is safe)
			float high = idMath::INFINITUM;
			for( int i = 0; i < in.numCandidates; i++ )
			{
				const int index = in.candidates[i];
				if( index < 0 || index >= in.numLabels )
				{
					continue;
				}
				const float dist = in.labels[index].dist;
				if( dist < in.range )
				{
					low = Max( low, dist );
				}
				else if( dist >= in.range )
				{
					high = Min( high, dist );
				}
			}
			const bool rangeIsNumber = ( in.range == in.range );
			memo->rangeLow = rangeIsNumber ? low : 0.0f;
			memo->rangeHigh = rangeIsNumber ? high : 0.0f;
			//puncho end
		}
	}
	//puncho end
#if !defined( ID_RETAIL ) || defined( ID_RETAIL_INTERNAL )
	// AXR3-9: the trace is the route dump's, which retail does not compile
	if( trace != NULL )
	{
		trace->in = in;
		trace->result = result;
	}
#else
	( void )trace;
	( void )result;
#endif
	return out.valid != 0;
}

//puncho start - R3b2 (R-R3-35)
/*
========================
idSoundOcclusion::RoomSourcesReady

R-R3-34's arm, the occlusion's part: an armed bake whose route tables were made
========================
*/
bool idSoundOcclusion::RoomSourcesReady() const
{
	return acoustics != NULL && acoustics->IsArmed() && routeBlock != NULL && numRouteZones > 0 && zoneRegistered != NULL;
}

/*
========================
idSoundOcclusion::CollectRoomSource

C-R3-11: one registration a channel and update, before its estimate. The zone is marked whatever its reach, so a source
with zero reach still says its room is fed; search takes SndRoomWet_Reach's range, the zone keeping the largest. P (no
portal search, route 1) registers with search false. A zone out of range writes nothing but out's zeros
========================
*/
void idSoundOcclusion::CollectRoomSource( const int zone, const sndRoomWetBoundIn_t& bound, const bool search, sndRoomWetBoundOut_t& out )
{
	//puncho - R3b2 round 2 (AXR3b2S-1, AXR3b2S-10): snd_occlusion.h's plain rule, into the wet set, never the dry
	// ranges the live tracks resolve with; a range not finite is no raise
	//puncho - PB2a: zone is the source's room, so the sets are a room's
	SndRoomSource_Register( RoomSourcesReady(), zone, numRouteRooms, bound, search, zoneRegistered, zoneWetRanges, out );
}

bool idSoundOcclusion::ZoneRegistered( const int zone ) const
{
	return RoomSourcesReady() && zone >= 0 && zone < numRouteRooms && zoneRegistered[zone] != 0;	//puncho - PB2a: a room
}

//puncho - R3b2 round 2 (AXR3b2S-1): the largest wet reach registered in the zone since BeginFrame (the shadow set)
float idSoundOcclusion::ZoneWetRange( const int zone ) const
{
	return ( RoomSourcesReady() && zone >= 0 && zone < numRouteRooms ) ? zoneWetRanges[zone] : 0.0f;	//puncho - PB2a: a room
}

//puncho - R3b2 round 3 (AXR3b2S2-1, DR-567): the shadow pass's flood. The live preparation's snapshot of this flood
// serves when it already covers rangeUnits; else the flood grows to it and is copied again. Every live route was
// resolved before this call, and a later frame's live resolution at its own range reads what is settled below it,
// which a larger flood does not change (ExtendTo)
void idSoundOcclusion::PrepareShadowRoutes( const float rangeUnits )
{
	if( snapshotStamp == 0 || snapshotStamp != stamp || rangeUnits > snapshotRange )
	{
		PrepareRoutes( rangeUnits );
	}
}

//puncho start - PB3 (PB-DESIGN D8, trap 5)
/*
========================
idSoundOcclusion::PrepareRoomFlood

From the reverb's preparation, after BeginFrame: the room flood from P (snd_roomflood.h). Each opening's loss is its
door's while the door's portal is shut (PortalLoss's door case; no doorway scale, as a door has none), else 0. It starts
from the listener when P holds a probe in his area (or no area label of P's is settled); else, P lagging in another area
of its group, from the settled area label of P's areas nearest him, its hops carried on (trap 5). The same P on the same
flood (stamp and requested range: the listener, the portals, the loss cvars and the settled labels) keeps the last one
========================
*/
void idSoundOcclusion::PrepareRoomFlood( const int P, const int listenerArea, const float listener[3] )
{
	if( roomBlock == NULL )
	{
		return;
	}
	//puncho - PB3r1 (AXPB3P-2): the resolutions pop the flood (ResolveZoneRoute), so a full pool is seen here, at the next one
	if( roomFlood->capHit && !roomFloodWarned )
	{
		roomFloodWarned = true;
		common->DWarning( "sound routes: %s: the room flood stopped at its %d labels", acoustics->GetMapName(), SND_ROOMFLOOD_MAX_LABELS );
	}
	const int start = ( P >= 0 && P < numRouteRooms && acoustics->IsArmed() ) ? P : -1;
	//puncho - PB3r1 (AXPB3P-3): whether P holds a probe in the listener's area, before the key: the seed is then the listener
	// and reads no area label, so the requested range, which grows within one flood, is left out of the key (it reran a
	// flood that could not change). One stamp is one listener's area, so inArea cannot change under the same key
	bool inArea = false;
	for( int i = ( start >= 0 ) ? roomAreaFirst[start] : 0; start >= 0 && i < roomAreaFirst[start + 1] && !inArea; i++ )
	{
		inArea = ( roomAreas[i] == listenerArea );
	}
	if( start == roomFloodP && roomFloodStamp != 0 && roomFloodStamp == stamp && ( inArea || memcmp( &roomFloodRequested, &requested, sizeof( requested ) ) == 0 ) )
	{
		return;
	}
	const uint8* states = acoustics->GetPortalStates();
	for( int e = 0; e < roomGraph->numEdges; e++ )
	{
		const int d = roomGraph->door[e];
		const bool shut = d >= 0 && d < acoustics->NumDoors() && acoustics->GetDoorUse( d ) == SND_DOOR_USED &&
						  ( states[acoustics->GetDoors()[d].portal] & SND_OCC_SHUT_BITS ) != 0;
		for( int b = 0; b < 3; b++ )
		{
			roomEdgeLoss[e * 3 + b] = shut ? acoustics->GetDoors()[d].lossDb[b] : 0.0f;
		}
	}
	sndRoomFloodSeed_t seed;
	memset( &seed, 0, sizeof( seed ) );
	for( int k = 0; k < 3; k++ )
	{
		seed.point[k] = listener[k];
	}
	//puncho - PB4r1 (AXPB4P-3): a room with no area has no label to find: no extension out to SND_ROOMFLOOD_SEED_RANGE
	if( start >= 0 && !inArea && roomAreaFirst[start] < roomAreaFirst[start + 1] )
	{
		//puncho - PB3r1 (AXPB3P-3, AXPB3C-4): P lags the listener across an open portal. BeginFrame planted the area flood's
		// roots and settled none, and this runs before the preparation's PrepareRoutes, so P's areas had no label and the
		// seed was the listener with 0 hops. The area flood is extended first, by doubling ranges to SND_ROOMFLOOD_SEED_RANGE,
		// until one of P's areas holds a label. That flood only grows and what it settles below a range does not depend on
		// its calls' order, so every route resolved from it is as before; a label found before is found as before (a later
		// one is never nearer)
		const sndOccLabel_t* nearest = NULL;
		for( float range = SND_ROOMFLOOD_SEED_STEP; nearest == NULL; range *= 2.0f )
		{
			ExtendTo( range );
			for( int i = roomAreaFirst[start]; i < roomAreaFirst[start + 1]; i++ )
			{
				const sndOccLabel_t* areaLabels[3];
				if( GetAreaLabels( roomAreas[i], areaLabels ) > 0 && ( nearest == NULL || areaLabels[0]->dist < nearest->dist ) )
				{
					nearest = areaLabels[0];		// least dist first; the lower area on a tie
				}
			}
			if( range >= SND_ROOMFLOOD_SEED_RANGE )
			{
				break;
			}
		}
		if( nearest != NULL )
		{
			seed.fromLabel = 1;
			seed.dist = nearest->dist;
			seed.hops = nearest->hops;
			for( int k = 0; k < 3; k++ )
			{
				seed.point[k] = nearest->point[k];
				seed.dirOut[k] = nearest->dirOut[k];
				seed.lastPoint[k] = nearest->lastPoint[k];
				seed.loss[k] = nearest->loss[k];
			}
		}
	}
	roomFloodP = start;
	roomFloodStamp = stamp;
	roomFloodRequested = requested;		// after the seed's extension
	roomFloodParms->bendScale = bendScale;
	roomFloodParms->maxLossDb = maxLossDb;
	roomFloodParms->bendDeg = sndOccBendDeg;
	roomFloodParms->bendDb = &sndOccBendDb[0][0];
	roomFloodParms->bendRows = SND_OCC_BEND_ROWS;
	roomFloodParms->edgeLoss = roomEdgeLoss;
	//puncho - PB3r1 (AXPB3P-2): the roots only; each resolution pops it to its own range (SndRoomFlood_Extend), so it stops
	// at the largest range asked of P's group, and a range met already costs nothing
	SndRoomFlood_Begin( *roomGraph, *roomFloodParms, start, seed, *roomFlood );
	//puncho - PB3r1 (AXPB3C-2): the rooms it can reach at all, kept for the emitters through the dirty resets to the next one
	SndRoomFlood_Reach( *roomGraph, start, SND_ROUTE_MAX_HOPS - seed.hops, roomReach );
	roomReachedP = start;
}

/*
========================
idSoundOcclusion::RoomFloodRoutes

A room the last preparation's room flood routes: a bake with openings, a flood from P, the room in P's group and not P.
P itself has no route; every other room routes by its group, as before
========================
*/
bool idSoundOcclusion::RoomFloodRoutes( const int room ) const
{
	//puncho - PB3r1 (AXPB3M-1): and a flood of this stamp, as the declaration says: after a dirty BeginFrame with no
	// preparation, a stamp's wrap or a reset, the old flood's labels are never the core's input
	return roomBlock != NULL && roomFloodP >= 0 && roomFloodStamp != 0 && roomFloodStamp == stamp && room >= 0 && room < numRouteRooms &&
		   room != roomFloodP && roomGroup[room] >= 0 && roomGroup[room] == roomGroup[roomFloodP];
}

/*
========================
idSoundOcclusion::RoomFloodReached

//puncho - PB3r1 (AXPB3C-2): a room the last room flood settled a label in, so its route through the doorways exists. A room
of P's group it left unreached (sealed, a slit, a flat or capped doorway, the pool full, past 10 hops) is not, and a
source there folds into P as build 148 folded every one (snd_emitter.cpp), so its reverb is never silent
========================
*/
bool idSoundOcclusion::RoomFloodReached( const int P, const int room ) const
{
	// the last flood's reach (SndRoomFlood_Reach, whatever range it is popped to), which BeginFrame's dirty reset does not
	// forget: the emitters ask between that reset and this update's preparation, when RoomFloodRoutes is false on every
	// moving frame
	//puncho - PB4r1 (AXPB4M-1): and only a reach from the caller's P: another P's table is never read (the reverb's Update
	// makes P's reach before the emitters, ReachRoomFlood; should it not be P's, the source folds into P, as at a load)
	return roomBlock != NULL && roomReachedP >= 0 && roomReachedP == P && room >= 0 && room < numRouteRooms && room != roomReachedP &&
		   roomGroup[room] >= 0 && roomGroup[room] == roomGroup[roomReachedP] && roomReach[room] != 0;
}

/*
========================
idSoundOcclusion::ReachRoomFlood

//puncho - PB4r1 (AXPB4C-3): the reverb's Update calls this once P is decided, before the emitter loop. The emitters ask
RoomFloodReached before this update's preparation floods from the new P, so with the old P's reach every source of the new
P's group folded into P for one update (the old P's own room among them) and unfolded on the next: a burst of their send
into P's reverb. The reach is topological: SndRoomFlood_Reach from the new P over the whole 10 hops, exact when P holds a
probe in the listener's area (the flood's seed is then the listener, 0 hops); else the seed's carried hops are the area
flood's, not known before BeginFrame, and a room a hop or two past them counts as reached for this one update. The
preparation's PrepareRoomFlood then floods from P and makes the reach its own; nothing while P is already the reach's
========================
*/
void idSoundOcclusion::ReachRoomFlood( const int P )
{
	if( roomBlock == NULL || acoustics == NULL )
	{
		return;
	}
	const int start = ( P >= 0 && P < numRouteRooms && acoustics->IsArmed() ) ? P : -1;
	if( start == roomReachedP )
	{
		return;
	}
	SndRoomFlood_Reach( *roomGraph, start, SND_ROUTE_MAX_HOPS, roomReach );
	roomReachedP = start;
}
//puncho end

/*
========================
idSoundOcclusion::RouteLossNonnegative

R-R3-40: every loss a route can carry this frame is >= 0, so each band's factor is at most 1: the door records, the shut
cvars, the bend scale (its table is >= 0) and the clamp, which a negative value would carry below 0. NaN is false
========================
*/
bool idSoundOcclusion::RouteLossNonnegative() const
{
	return doorLossNonnegative && shutLossDb[0] >= 0.0f && shutLossDb[1] >= 0.0f && shutLossDb[2] >= 0.0f && bendScale >= 0.0f &&
		   maxLossDb >= 0.0f;
}

/*
========================
idSoundOcclusion::RoomPrepareNeighbours

R3b3's PREPARE supplement (C-R3-11's neighbour walk): the plain walk over the bake's area edges and the route edges'
other areas, in the map block's scratch. No allocation; seen cleared by the walk, O(A)
========================
*/
static_assert( sizeof( sndPortalArea_t ) == 2 * sizeof( int ) && offsetof( sndPortalArea_t, numEdges ) == sizeof( int ),
			   "R3b2: the walk reads an area's edges as two ints" );
static_assert( offsetof( sndRouteEdge_t, otherArea ) == 0 && sizeof( sndRouteEdge_t ) % sizeof( int ) == 0,
			   "R3b2: the walk reads otherArea at an int stride" );
int idSoundOcclusion::RoomPrepareNeighbours( const int listenerArea, const idVec3& listenerPos, const int P, int outZones[SND_ROOMNBR_MAX_ZONES] )
{
	if( !RoomSourcesReady() || neighbourQueue == NULL )
	{
		memset( &neighbourStats, 0, sizeof( neighbourStats ) );
		return 0;
	}
	const int walked = SndRoomNeighbours_Walk( ( const int* )acoustics->GetAreaEdges(), numAreas, &routeEdges[0].otherArea,
						 ( int )( sizeof( sndRouteEdge_t ) / sizeof( int ) ), numRouteEdges, zoneOfArea, listenerArea, neighbourSeen,
						 neighbourQueue, outZones, neighbourDepth, neighbourStats );
	//puncho start - PB2b (trap 3): after the portal neighbours (the groups' main rooms), the rooms owning one of the
	// listener area's probes in its 27 cells, each once, P left out, the list still at most 16: on a map with no portal
	// between its rooms the next room is prepared before the listener takes it. Depth 0 marks them. Only where a zone split
	// (a room past the groups): elsewhere every such room is the listener's own group's, so the list is the walk's alone
	if( acoustics->NumRooms() <= acoustics->NumGroups() )
	{
		return walked;
	}
	//puncho - PB3: a bake with no opening keeps this rule as it was (build 148's choices)
	if( roomBlock == NULL )
	{
		const int count = acoustics->RoomsNearPoint( listenerArea, listenerPos, P, outZones, walked, SND_ROOMNBR_MAX_ZONES );
		for( int i = walked; i < count; i++ )
		{
			neighbourDepth[i] = 0;
		}
		return count;
	}
	//puncho end
	//puncho start - PB3 (trap 3) + PB2br1 (AXPB2BC-2, AXPB2BP-3): with openings the 27 cells give way to the rooms across
	// openings from P, depth 2, found whatever area their cells lie in: depth 1 first, then the walk's depth-1 groups each
	// with the room by place of each depth-1 area of another group at the listener (the room P takes at once on crossing
	// that portal), then the rooms at depth 2, then the walk's depth-2 groups. Each once, P and -1 left out, at most 16
	int walkZones[SND_ROOMNBR_MAX_ZONES];
	int walkDepth[SND_ROOMNBR_MAX_ZONES];
	for( int i = 0; i < walked; i++ )
	{
		walkZones[i] = outZones[i];
		walkDepth[i] = neighbourDepth[i];
	}
	// the depth-1 areas of other groups, from the walk's queue before the room walk reuses it
	int places[SND_ROOMNBR_MAX_ZONES];
	int numPlaces = 0;
	const int ownGroup = ZoneOfArea( listenerArea );
	for( int i = 1; i < neighbourStats.queued && numPlaces < SND_ROOMNBR_MAX_ZONES; i++ )
	{
		const int area = neighbourQueue[i * 2];
		if( neighbourQueue[i * 2 + 1] == 1 && ZoneOfArea( area ) >= 0 && ZoneOfArea( area ) != ownGroup )
		{
			places[numPlaces++] = acoustics->RoomOfPoint( area, listenerPos );
		}
	}
	int rooms[SND_ROOMNBR_MAX_ZONES];
	int roomDepth[SND_ROOMNBR_MAX_ZONES];
	sndRoomNeighbourStats_t roomStats;
	const int numAcross = ( P >= 0 && P < numRouteRooms ) ? SndRoomNeighbours_Walk( roomGraph->roomEdges, numRouteRooms, &roomGraph->edges[0].otherArea,
						  ( int )( sizeof( sndRouteEdge_t ) / sizeof( int ) ), roomGraph->numEdges, roomSelf, P, roomSeen, neighbourQueue, rooms, roomDepth,
						  roomStats ) : 0;
	// five lists in turn: across openings at depth 1, the walk's depth 1, the places, across openings at depth 2, the walk's depth 2
	int count = 0;
	for( int pass = 0; pass < 5; pass++ )
	{
		const bool across = ( pass == 0 || pass == 3 );
		const int* list = across ? rooms : ( ( pass == 2 ) ? places : walkZones );
		const int* depths = across ? roomDepth : ( ( pass == 2 ) ? NULL : walkDepth );
		const int num = across ? numAcross : ( ( pass == 2 ) ? numPlaces : walked );
		const int depth = ( pass < 3 ) ? 1 : 2;
		for( int i = 0; i < num; i++ )
		{
			const int add = list[i];
			bool listed = ( ( depths != NULL && depths[i] != depth ) || add < 0 || add == P || add >= numRouteRooms );
			for( int k = 0; k < count && !listed; k++ )
			{
				listed = ( outZones[k] == add );
			}
			if( !listed && count < SND_ROOMNBR_MAX_ZONES )
			{
				outZones[count] = add;
				neighbourDepth[count] = depth;
				count++;
			}
		}
	}
	return count;
	//puncho end
}
//puncho end

#if !defined( ID_RETAIL ) || defined( ID_RETAIL_INTERNAL )
/*
========================
SndRouteDump_Add

R-R3-16: appends to one record of the route dump (a record is one console line, at most 4,095 characters).
========================
*/
static void SndRouteDump_Add( char* line, const int size, VERIFY_FORMAT_STRING const char* fmt, ... )
{
	const int length = idStr::Length( line );
	va_list args;
	va_start( args, fmt );
	idStr::vsnPrintf( line + length, size - length, fmt, args );
	va_end( args );
}

/*
========================
SndRouteDump_Floats

Each float as its decimal, which nine digits bring back to the same float, then its bits: the replay holds the one to
the other (SR3a2-8). A NULL name continues the field before.
========================
*/
static void SndRouteDump_Floats( char* line, const int size, const char* name, const float* values, const int count )
{
	if( name != NULL )
	{
		SndRouteDump_Add( line, size, " %s", name );
	}
	for( int i = 0; i < count; i++ )
	{
		unsigned int bits;
		memcpy( &bits, &values[i], sizeof( bits ) );
		SndRouteDump_Add( line, size, " %.9g %08x", values[i], bits );
	}
}

/*
========================
SndRouteDump_Zone

One zone's records: zone, in (every input scalar), cand (the candidates in order, 64 a record), label (each label the
core can read: every candidate's chain up to SND_ROUTE_MAX_HOPS parents, the last one's dist included), edge (those
labels' exit edges), areazone (their areas and the edges' other areas), out (every output), coef (inputs and result).
The snapshot holds SND_ROUTE_MAX_LABELS labels with one exit edge each, so no zone needs more than 1,024 labels or 1,024
edges and the dump never prints R-R3-16's truncated record.
========================
*/
static void SndRouteDump_Zone( const sndRouteTrace_t& trace, const sndRouteOut_t& out, const float collected, const float muffle,
							   const float minCutoff )
{
	const sndRouteIn_t& in = trace.in;
	char line[2048];
	line[0] = '\0';
	SndRouteDump_Add( line, sizeof( line ), "zone %d", in.zone );
	SndRouteDump_Floats( line, sizeof( line ), "collected", &collected, 1 );
	common->Printf( "%s\n", line );

	line[0] = '\0';
	SndRouteDump_Add( line, sizeof( line ), "in zone %d numLabels %d numEdges %d numAreas %d numCandidates %d", in.zone, in.numLabels,
					  in.numEdges, in.numAreas, in.numCandidates );
	SndRouteDump_Floats( line, sizeof( line ), "range", &in.range, 1 );
	SndRouteDump_Floats( line, sizeof( line ), "listener", in.listener, 3 );
	SndRouteDump_Floats( line, sizeof( line ), "aperture", &in.aperture, 1 );
	SndRouteDump_Floats( line, sizeof( line ), "heldDir", in.heldDir, 3 );
	SndRouteDump_Add( line, sizeof( line ), " hasHeld %d", in.hasHeld ? 1 : 0 );
	common->Printf( "%s\n", line );
	for( int i = 0; i < in.numCandidates; i += 64 )
	{
		idStr::Copynz( line, "cand", sizeof( line ) );
		for( int k = i; k < in.numCandidates && k < i + 64; k++ )
		{
			SndRouteDump_Add( line, sizeof( line ), " %d", in.candidates[k] );
		}
		common->Printf( "%s\n", line );
	}

	// the labels the core can read, ascending: each candidate, its parents as far as the core walks them, and the parent
	// whose dist the last one's opening reads
	bool marked[SND_ROUTE_MAX_LABELS];
	memset( marked, 0, sizeof( marked ) );
	for( int i = 0; i < in.numCandidates; i++ )
	{
		for( int at = in.candidates[i], steps = 0; at >= 0 && at < in.numLabels && steps <= SND_ROUTE_MAX_HOPS; at = in.labels[at].parent, steps++ )
		{
			marked[at] = true;
		}
	}
	int edgeList[SND_ROUTE_MAX_LABELS];
	int numEdgeList = 0;
	int areaList[2 * SND_ROUTE_MAX_LABELS];
	int numAreaList = 0;
	for( int l = 0; l < in.numLabels; l++ )
	{
		if( !marked[l] )
		{
			continue;
		}
		const sndRouteLabel_t& c = in.labels[l];
		idStr::snPrintf( line, sizeof( line ), "label %d", l );
		SndRouteDump_Floats( line, sizeof( line ), "point", c.point, 3 );
		SndRouteDump_Floats( line, sizeof( line ), "dirOut", c.dirOut, 3 );
		SndRouteDump_Floats( line, sizeof( line ), "lastPoint", c.lastPoint, 3 );
		SndRouteDump_Floats( line, sizeof( line ), "dist", &c.dist, 1 );
		SndRouteDump_Floats( line, sizeof( line ), "loss", c.loss, 3 );
		SndRouteDump_Add( line, sizeof( line ), " area %d exitEdge %d parent %d hops %d pad %d", c.area, c.exitEdge, c.parent, c.hops, c.pad );
		common->Printf( "%s\n", line );
		if( c.exitEdge >= 0 && c.exitEdge < in.numEdges )
		{
			edgeList[numEdgeList++] = c.exitEdge;
		}
		if( c.area >= 0 && c.area < in.numAreas )
		{
			areaList[numAreaList++] = c.area;
		}
	}
	idSort_QuickDefault< int >().Sort( edgeList, numEdgeList );
	for( int i = 0; i < numEdgeList; i++ )
	{
		if( i > 0 && edgeList[i] == edgeList[i - 1] )
		{
			continue;
		}
		const sndRouteEdge_t& e = in.edges[ edgeList[i] ];
		idStr::snPrintf( line, sizeof( line ), "edge %d otherArea %d numPoints %d", edgeList[i], e.otherArea, e.numPoints );
		SndRouteDump_Floats( line, sizeof( line ), "areaM2", &e.areaM2, 1 );
		SndRouteDump_Floats( line, sizeof( line ), "normal", e.normal, 3 );
		// AXR3-7: point by point, each its three components, all SND_ROUTE_MAX_POINTS of them in the record
		SndRouteDump_Add( line, sizeof( line ), " points" );
		for( int p = 0; p < SND_ROUTE_MAX_POINTS; p++ )
		{
			SndRouteDump_Floats( line, sizeof( line ), NULL, e.points[p], 3 );
		}
		common->Printf( "%s\n", line );
		if( e.otherArea >= 0 && e.otherArea < in.numAreas )
		{
			areaList[numAreaList++] = e.otherArea;
		}
	}
	idSort_QuickDefault< int >().Sort( areaList, numAreaList );
	for( int i = 0; i < numAreaList; i++ )
	{
		if( i == 0 || areaList[i] != areaList[i - 1] )
		{
			common->Printf( "areazone %d %d\n", areaList[i], in.zoneOfArea[ areaList[i] ] );
		}
	}

	idStr::snPrintf( line, sizeof( line ), "out zone %d return %d valid %d numGroups %d label %d", in.zone, trace.result, out.valid,
					 out.numGroups, out.label );
	SndRouteDump_Floats( line, sizeof( line ), "length", &out.length, 1 );
	SndRouteDump_Floats( line, sizeof( line ), "energy", out.energy, 3 );
	SndRouteDump_Floats( line, sizeof( line ), "target", out.target, 3 );
	SndRouteDump_Floats( line, sizeof( line ), "alpha", &out.alpha, 1 );
	SndRouteDump_Add( line, sizeof( line ), " rootEdge %d", out.rootEdge );
	common->Printf( "%s\n", line );

	const float coefficient = SndRoute_Coefficient( out.energy, muffle, minCutoff, false );
	idStr::Copynz( line, "coef", sizeof( line ) );
	SndRouteDump_Floats( line, sizeof( line ), "energy", out.energy, 3 );
	SndRouteDump_Floats( line, sizeof( line ), "muffle", &muffle, 1 );
	SndRouteDump_Floats( line, sizeof( line ), "minCutoff", &minCutoff, 1 );
	SndRouteDump_Add( line, sizeof( line ), " suit 0" );
	SndRouteDump_Floats( line, sizeof( line ), "result", &coefficient, 1 );
	common->Printf( "%s\n", line );
}

/*
========================
idSoundOcclusion::ListRoomRoutes

R-R3-16, s_listRoomRoutes [aperture], between updates on the main thread: prepares to the largest range collected (at
least 512 units), resolves each zone with its own range (its collected one, at least 512) and prints one versioned
snapshot for TOOLS/conv/roomroute --replay: a header, each zone's records, an end record. The listener is the flood's,
the one its labels were made for. The dump captures nothing: it prints from the snapshot. After the snapshot one cost
record (DR-479), which the replay skips, in microseconds of Sys_GetClockTicks: the preparation's wall time; then every
zone's call as production makes it (trace NULL), one after another right after the preparation, total and largest;
then the candidate collection alone, each zone once more. Only then are the zones traced and printed (AXR3-6).
========================
*/
void idSoundOcclusion::ListRoomRoutes( idSoundWorldLocal& world, const float aperture )
{
	idSoundOcclusion* occ = world.occlusion;
	if( occ == NULL || !occ->acoustics->IsArmed() )
	{
		common->Printf( "s_listRoomRoutes: %s\n", ( occ == NULL ) ? "no baked map" : "the bake is not armed" );
		return;
	}
	float prepared = SND_ROUTE_DUMP_RANGE;
	for( int z = 0; z < occ->numRouteZones; z++ )
	{
		prepared = Max( prepared, occ->ZoneRange( z ) );
	}
	const float listener[3] = { occ->lastListenerPos.x, occ->lastListenerPos.y, occ->lastListenerPos.z };
	const float noHeld[3] = { 0.0f, 0.0f, 0.0f };
	const double toUs = 1.0e6 / Sys_ClockTicksPerSecond();
	const double prepareStart = Sys_GetClockTicks();
	occ->PrepareRoutes( prepared );
	const double prepareUs = ( Sys_GetClockTicks() - prepareStart ) * toUs;
	double resolveTotal = 0.0;
	double resolveLargest = 0.0;
	//puncho - PB4r1 (AXPB4P-4): the route memos forgotten first, so each call timed is a resolution, not a memo's hit; the
	// room flood is kept (ClearRouteMemo would forget it too, and the rooms it routes with it)
	for( int g = 0; occ->routeMemo != NULL && g < 2 * occ->numRouteZones; g++ )
	{
		occ->routeMemo[g].group = -1;
	}
	if( occ->routeCandGroup != NULL )
	{
		*occ->routeCandGroup = -1;
	}
	for( int z = 0; z < occ->numRouteZones; z++ )
	{
		sndRouteOut_t out;
		const double start = Sys_GetClockTicks();
		occ->ResolveZoneRoute( z, Max( occ->ZoneRange( z ), SND_ROUTE_DUMP_RANGE ), listener, aperture, noHeld, false, out, NULL );
		const double us = ( Sys_GetClockTicks() - start ) * toUs;
		resolveTotal += us;
		resolveLargest = Max( resolveLargest, us );
	}
	// AXP-6: the candidate collection alone
	double collectTotal = 0.0;
	double collectLargest = 0.0;
	for( int z = 0; z < occ->numRouteZones; z++ )
	{
		const double start = Sys_GetClockTicks();
		occ->CollectZone( z, occ->routeCandidates );
		const double us = ( Sys_GetClockTicks() - start ) * toUs;
		collectTotal += us;
		collectLargest = Max( collectLargest, us );
	}
	//puncho - PB2b (AXPB2AP-1): the scratch was written past the memo, so it keeps no candidates
	//puncho - PB2br1 (AXPB2BP-1): the memos' outputs stay theirs; only the scratch's group is forgotten
	if( occ->routeCandGroup != NULL )
	{
		*occ->routeCandGroup = -1;
	}

	char line[2048];
	idStr::snPrintf( line, sizeof( line ), "roomroutes 1 standalone 1 frame %d", common->GetGameFrame() );
	SndRouteDump_Floats( line, sizeof( line ), "listener", listener, 3 );
	SndRouteDump_Floats( line, sizeof( line ), "aperture", &aperture, 1 );
	SndRouteDump_Add( line, sizeof( line ), " area %d generation %u snapshot %u labels %d capHit %d", occ->lastListenerArea, occ->stamp,
					  occ->snapshotStamp, occ->snapshotLabels, occ->capHit ? 1 : 0 );
	SndRouteDump_Floats( line, sizeof( line ), "prepared", &prepared, 1 );
	SndRouteDump_Floats( line, sizeof( line ), "requested", &occ->snapshotRange, 1 );
	SndRouteDump_Add( line, sizeof( line ), " zones %d edges %d areas %d", occ->numRouteZones, occ->numRouteEdges, occ->numAreas );
	common->Printf( "%s\n", line );

	for( int z = 0; z < occ->numRouteZones; z++ )
	{
		// each zone's call again, for its record: the candidates and every input it read
		const float collected = occ->ZoneRange( z );
		sndRouteOut_t out;
		sndRouteTrace_t trace;
		occ->ResolveZoneRoute( z, Max( collected, SND_ROUTE_DUMP_RANGE ), listener, aperture, noHeld, false, out, &trace );
		SndRouteDump_Zone( trace, out, collected, occ->GetMuffle(), occ->GetMinCutoff() );
	}
	common->Printf( "roomroutes end zones %d\n", occ->numRouteZones );
	common->Printf( "cost prepare_us %.3f resolve_us_total %.3f resolve_us_largest %.3f collect_us_total %.3f collect_us_largest %.3f "
					"zones %d labels %d\n", prepareUs, resolveTotal, resolveLargest, collectTotal, collectLargest, occ->numRouteZones,
					occ->snapshotLabels );
}

CONSOLE_COMMAND( s_listRoomRoutes, "prints the baked map's room routes for TOOLS/conv/roomroute --replay: s_listRoomRoutes [aperture]", NULL )
{
	if( soundSystemLocal.currentSoundWorld == NULL )
	{
		common->Printf( "s_listRoomRoutes: no sound world\n" );
		return;
	}
	const float aperture = ( args.Argc() > 1 ) ? ( float )atof( args.Argv( 1 ) ) : 1.0f;
	idSoundOcclusion::ListRoomRoutes( *soundSystemLocal.currentSoundWorld, aperture );
}
#endif
//puncho end
#endif
