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
#if defined( USE_SOUND_MIXER )
		// F2-15: clear emitter wall cache so a reloaded occlusion object reusing this address cannot return stale hits
		world.emitters[i]->wallCacheFlags = 0;
		world.emitters[i]->wallCacheOcc = NULL;
		// and the leg updates they were stamped with: the next object counts its own from the start
		world.emitters[i]->straightAsked = 0;
		world.emitters[i]->straightHeld = 0;
#endif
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
	const float prevPortalLossDb = emitter.portalLossDb;
	const float prevPortalOcclusion = emitter.portalOcclusion;
	emitter.spatializedOrigin = emitter.origin;
	emitter.spatializedDistance = emitter.directDistance;
	emitter.portalLossDb = 0.0f;
	emitter.portalOcclusion = 0.0f;
	emitter.noPath = false;
	float combinedLoss[3] = { 0.0f, 0.0f, 0.0f };
	int numRoutes = 0;
	bool doorwayScaled = false;	SND_OCC_MIXER_ONLY( sndDistanceRoutes_t dlRoutes = {}; waysCounts[SND_WAYS_COUNT_AREAFLOOD] += waysOn ? 1 : 0; )	//puncho - DL4a (R-DL-6); NPC: (C) the area flood never resolves a sound while the ways are on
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
void idSoundOcclusion::ResolveChannelRoutes( idSoundEmitterLocal& emitter, const sndDistanceRoutes_t& found, const int straightAt ) const
{
	SND_OCC_MIXER_ONLY( sndCostScope_t cost( SND_COST_PICK ); )		//puncho - NPC: (C's cost)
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
	//puncho - NPC: (C5, CR3 D4) the straight way beside an opening way: the coupled send's pick runs on the opening ways alone (what
	// enters his room is the source room's sound by the doorway, not the ray through the wall)
	const bool straightApart = ( straightAt >= 0 && straightAt < found.num && found.num > 1 );
	walls = walls || straightApart;
	if( walls )
	{
		// Skip the redundant second pick when the emitter is in the listener's own room P (no coupled send).
		const int P = emitter.soundWorld->reverb.PhysicalZone();
		if( emitter.roomPlace >= 0 && emitter.roomPlace == P )
		{
			walls = false;
		}
	}
	if( walls )
	{
		sndDistanceRoutes_t without = found;
		for( int k = 0; k < found.num && k < SND_DLROUTE_MAX; k++ )
		{
			without.loss[k][0] = found.bareLowDb[k];
			without.loss[k][1] = found.bareMidDb[k];	//puncho - CR3 r2 (AXCR-O-6): both bands without the legs
		}
		if( straightApart )
		{
			// the straight way taken out, the ones after it moved up
			for( int k = straightAt; k + 1 < found.num && k + 1 < SND_DLROUTE_MAX; k++ )
			{
				without.distM[k] = without.distM[k + 1];
				without.key[k] = without.key[k + 1];
				without.bareLowDb[k] = without.bareLowDb[k + 1];
				without.bareMidDb[k] = without.bareMidDb[k + 1];
				for( int b = 0; b < 3; b++ )
				{
					without.loss[k][b] = without.loss[k + 1][b];
					without.lastPoint[k][b] = without.lastPoint[k + 1][b];
				}
			}
			without.num = found.num - 1;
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
			//puncho - NPC: (C5) with the straight way left out the opening ways may find none under the range: the pick's then
			const sndDistanceRoutePick_t& path = ( walls && bare[i].best >= 0 ) ? bare[i] : pick;	//puncho - CR3 r1 (AXCR-O-1): the coupled send's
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
	waysCounts[SND_WAYS_COUNT_AREAFLOOD] += waysOn ? 1 : 0;	//puncho - NPC: (C) the gate's counter: never while the ways are on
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
//puncho - NPD: (NP-DESIGN r2 section 6) 0 legacy 4-ray & filter glide, 1 D1 dB-domain band glide + 4-ray, 2 D1 + D2 Maekawa edge diffraction
idCVar s_occlusionEdge( "s_occlusionEdge", "2", CVAR_SOUND | CVAR_INTEGER, "wall edge/filter mode: 0 legacy 4-ray & filter glide, 1 D1 dB glide + 4-ray, 2 D1 + D2 Maekawa edge diffraction", 0, 2, idCmdSystem::ArgCompletion_Integer<0, 2> );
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
//puncho start - NPC: (NP-DESIGN r2 C) the dry's ways, off by default until the owner has heard package 1. 0: build 187's dry (the
// area flood's portal routes and the same-area wall rays). 1, latched only while s_acousticPlace is on (a bake with A's openings) and
// under the energy law: every occluded positional sound's dry is the power sum of its ways through the room flood's openings and a
// straight way through the walls, its image along the way's arrival at the way's full length. Not archived
idCVar s_occlusionWays( "s_occlusionWays", "1", CVAR_SOUND | CVAR_INTEGER, "1: the dry takes its ways through the bake's openings and a straight way through the walls (needs s_acousticPlace 1)", 0, 1, idCmdSystem::ArgCompletion_Integer<0, 1> );
idCVar s_occlusionDirectReach( "s_occlusionDirectReach", "16", CVAR_SOUND | CVAR_FLOAT, "metres within which a sound of another room takes a straight way through the walls (s_occlusionWays)", 0.0f, 64.0f );
idCVar s_occlusionStraightTraces( "s_occlusionStraightTraces", "24", CVAR_SOUND | CVAR_INTEGER, "the straight ways' leg traces an update before the rest wait on their last result (s_occlusionWays): 0 no limit", 0, 100000 );
idCVar s_occlusionWaysFixture( "s_occlusionWaysFixture", "0", CVAR_SOUND | CVAR_INTEGER, "1: run the ways' leg fixtures once at the next update and clear it (s_occlusionWays)", 0, 1 );
idCVar s_occlusionEdgeFixture( "s_occlusionEdgeFixture", "0", CVAR_SOUND | CVAR_INTEGER, "1: run Stage D2 F1-F6 collision, Maekawa, fade, and memo-kind fixtures once and clear it", 0, 1 );
static const int	SND_LEG_FULL = 0;			// WallLeg: the centre ray and, when it counts a hit, the three side rays
static const int	SND_LEG_CENTRE = 1;			// the centre ray alone
static const int	SND_LEG_EDGE = 2;			//puncho - NPD: (D2) centre ray + stateless Maekawa edge probes
static const int	SND_LEG_NONE = -1;			// RouteLeg: never traced (no carry held)
static const int	SND_LEG_CLEAR = 0;			// held, nothing fitted (no loss)
static const int	SND_LEG_LOSS = 1;			// held, mean written
static const float	SND_WAYS_SLIDE_FULL = 48.0f;	// C2.2: the straight way weighs min( 1, least slide / 48 units )
//puncho - NPC: (C4) 320, not the design's 64: past a jamb at a 70 degree slant the direction to a point 64 units along turned the whole
// bend in 64 units of his walk (3 to 5 degrees an update) and the pan swung 0.33 walking and 0.50 running inside 100 ms (the gate 0.15);
// at 256 running still swung 0.153
static const float	SND_WAYS_IMAGE_ALONG = 320.0f;	// C4: the image's direction toward the point this far along the way from him
static const float	SND_WAYS_REACH_FLOOR = 8.0f;	// C6: metres the reach falls to while straight legs wait
static const uint32	SND_WAYS_WAIT_MAX = 6;		// C6: shrink reach proactively before waits reach 12 updates
static const int	SND_WAYS_PLAN_MAX = 256;	// C6: straight legs the plan ranks an update (past it: the oldest wait on)
static_assert( SND_WAYS_COUNT_PARTS <= 16, "NPC: the counts fit the member" );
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
idSoundOcclusion::WallVisible

Traces start -> end stepping through up to 3 surfaces that fail AcousticMaterialPasses (grates, undrawn solids)
so D2 edge probes and visibility checks agree with TraceWallRay. Returns true if unobstructed (fraction >= 1).
========================
*/
bool idSoundOcclusion::WallVisible( trace_t& trace, const idVec3& start, const idVec3& end )
{
	idVec3 dir = end - start;
	const float dist = dir.Normalize();
	if( !SndWall_Finite( dist ) || dist <= 0.0f )
	{
		trace.fraction = 1.0f;
		trace.endpos = end;
		return true;
	}
	idVec3 from = start;
	for( int step = 0; step < 8; step++ )
	{
		WallTrace( trace, from, end );
		if( trace.fraction >= 1.0f )
		{
			return true;
		}
		int matSrc = 0, preset = 0;
		// F2-03: step through perforated SURFTYPE_GRATE (0.56 dB, skips D2 via F2-09), keeping FOLIAGE opaque so D2 doesn't erase its 3.5 dB loss.
		const bool passGrate = ( trace.c.material != NULL && trace.c.material->Coverage() != MC_OPAQUE &&
			trace.c.material->GetSurfaceType() == SURFTYPE_GRATE );
		if( !passGrate && AcousticMaterialPasses( trace.c.material, matSrc, preset ) )
		{
			return false;
		}
		const float alongNormal = trace.c.normal * dir;
		float advance = 0.0f;
		if( SndWall_Finite( alongNormal ) && alongNormal < -1e-6f )
		{
			const float crossing = ( trace.c.dist - trace.c.normal * from ) / alongNormal;
			if( !SndWall_Finite( crossing ) )
			{
				return false;
			}
			// F2-12: tight plane-clear step (CM ignores d1 <= 0) for every pass-through surface so flush solid walls behind overlays aren't skipped.
			advance = crossing + Min( 0.02f / -alongNormal, 0.25f );
		}
		else
		{
			advance = 0.125f;
		}
		if( !SndWall_Finite( advance ) || advance <= 0.0f )
		{
			return false;
		}
		if( advance >= ( end - from ) * dir )
		{
			trace.fraction = 1.0f;
			trace.endpos = end;
			return true;
		}
		from += advance * dir;
	}
	return false;
}

/*
========================
idSoundOcclusion::GatherWallStatics

Gathers placed statics whose padded AABB intersects the segment start -> end (slab test), preventing
128-entry overflow on long diagonal legs while supporting dynamic re-gather for thick oblique walls.
========================
*/
void idSoundOcclusion::GatherWallStatics( const idVec3& start, const idVec3& end, const float pad )
{
	wallGathered = -1;
	if( !wallStatics || acoustics == NULL )
	{
		return;
	}
	const idVec3 d = end - start;
	// F2-10: hoist per-axis reciprocals outside the static loop
	bool axisFlat[3];
	float invD[3];
	for( int a = 0; a < 3; a++ )
	{
		axisFlat[a] = ( idMath::Fabs( d[a] ) < 1e-8f );
		invD[a] = axisFlat[a] ? 0.0f : ( 1.0f / d[a] );
	}
	const sndPlacedStatic_t* statics = acoustics->GetPlacedStatics();
	int gathered = 0;
	for( int s = 0, count = acoustics->NumPlacedStatics(); s < count && gathered <= SND_WALL_GATHER_MAX; s++ )
	{
		const idBounds& b = statics[s].bounds;
		float tMin = 0.0f;
		float tMax = 1.0f;
		bool hit = true;
		for( int a = 0; a < 3; a++ )
		{
			const float bMin = b[0][a] - pad;
			const float bMax = b[1][a] + pad;
			if( axisFlat[a] )
			{
				if( start[a] < bMin || start[a] > bMax )
				{
					hit = false;
					break;
				}
			}
			else
			{
				float t0 = ( bMin - start[a] ) * invD[a];
				float t1 = ( bMax - start[a] ) * invD[a];
				if( t0 > t1 )
				{
					const float tmp = t0;
					t0 = t1;
					t1 = tmp;
				}
				if( t0 > tMin ) { tMin = t0; }
				if( t1 < tMax ) { tMax = t1; }
				if( tMin > tMax )
				{
					hit = false;
					break;
				}
			}
		}
		if( hit )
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

/*
========================
idSoundOcclusion::GatherWallDoors

F2-14: gathers shut doors meeting the padded leg AABB; shared between initial WallLeg gather and thick-oblique re-gather.
========================
*/
void idSoundOcclusion::GatherWallDoors( const idVec3& start, const idVec3& end, const float pad )
{
	wallDoorsGathered = 0;
	if( !waysOn || numShutDoors <= 0 || acoustics == NULL )
	{
		return;
	}
	idBounds legBox;
	legBox.Clear();
	legBox.AddPoint( start );
	legBox.AddPoint( end );
	legBox.ExpandSelf( pad );
	const sndPortalEdge_t* portalEdges = acoustics->GetEdges();
	int gathered = 0;
	for( int i = 0; i < numShutDoors && gathered <= 16; i++ )
	{
		if( portalEdges[shutDoors[i]].bounds.IntersectsBounds( legBox ) )
		{
			if( gathered < 16 )
			{
				wallDoorGather[gathered] = i;
			}
			gathered++;
		}
	}
	wallDoorsGathered = ( gathered <= 16 ) ? gathered : -1;
}

/*
========================
idSoundOcclusion::WallAir

//puncho - NPD: (NP-DESIGN r2 D2) point-contents air check on model 0 and gathered placed statics.
Uses TransformedPointContentsMask so overlapping clip brushes never hide a CONTENTS_SOLID brush behind them.
========================
*/
bool idSoundOcclusion::WallAir( const idVec3& p )
{
	if( !SndWall_Finite( p.x ) || !SndWall_Finite( p.y ) || !SndWall_Finite( p.z ) )
	{
		return false;
	}
	wallPointTests++;
	if( collisionModelManager->TransformedPointContentsMask( p, CONTENTS_SOLID, 0, vec3_origin, mat3_identity ) != 0 )
	{
		return false;
	}
	if( !wallStatics || acoustics == NULL )
	{
		return true;
	}
	const sndPlacedStatic_t* statics = acoustics->GetPlacedStatics();
	const int count = ( wallGathered >= 0 ) ? wallGathered : acoustics->NumPlacedStatics();
	for( int i = 0; i < count; i++ )
	{
		const int s = ( wallGathered >= 0 ) ? wallGather[i] : i;
		const sndPlacedStatic_t& placed = statics[s];
		if( p.x < placed.bounds[0].x - 0.1f || p.x > placed.bounds[1].x + 0.1f ||
				p.y < placed.bounds[0].y - 0.1f || p.y > placed.bounds[1].y + 0.1f ||
				p.z < placed.bounds[0].z - 0.1f || p.z > placed.bounds[1].z + 0.1f )
		{
			continue;
		}
		if( collisionModelManager->TransformedPointContentsMask( p, CONTENTS_SOLID, placed.model, placed.origin, placed.axis ) != 0 )
		{
			return false;
		}
	}
	return true;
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
	idRenderWorld* renderWorld, float loss[2], int& hits, sndWallFirstRun_t* firstRun )
{
	loss[0] = loss[1] = 0.0f;
	hits = 0;
	if( firstRun != NULL )
	{
		firstRun->H = vec3_origin;
		firstRun->n = vec3_origin;
		firstRun->exitPt = vec3_origin;
		firstRun->exitN = vec3_origin;
		firstRun->t = 0.0f;
		firstRun->entrySeg = -1;
		firstRun->valid = false;
		firstRun->hasExit = false;
		firstRun->endAir = true;
		firstRun->endAirKnown = false;
	}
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
	bool hasPrevious = false;
	// Step past SURF_NOACOUSTIC surfaces (and shadow proxies, which the bake leaves out too) on back-traces using a tight plane-clear epsilon (CM ignores d1 <= 0)
	// so grates/bars between solid runs never corrupt exit geometry or jump over flush solid walls.
	auto WallTraceSkipNoAcoustic = [&]( trace_t& trace, const idVec3& a, const idVec3& b ) -> int
	{
		idVec3 dir = b - a;
		const float dist = dir.Normalize();
		if( !SndWall_Finite( dist ) || dist <= 0.0f )
		{
			trace.fraction = 1.0f;
			trace.endpos = b;
			return -1;
		}
		idVec3 cur = a;
		for( int step = 0; step < 8; step++ )
		{
			const int m = WallTrace( trace, cur, b );
			if( trace.fraction >= 1.0f || trace.c.material == NULL || ( trace.c.material->GetSurfaceFlags() & ( SURF_NOACOUSTIC | SURF_SHADOW_PROXY ) ) == 0 )
			{
				return m;
			}
			const float along = trace.c.normal * dir;
			float adv = 0.125f;
			if( SndWall_Finite( along ) && along < -1e-6f )
			{
				const float cross = ( trace.c.dist - trace.c.normal * cur ) / along;
				if( SndWall_Finite( cross ) )
				{
					const float cand = cross + Min( 0.02f / -along, 0.25f );
					if( SndWall_Finite( cand ) && cand > 0.0f )
					{
						adv = cand;
					}
				}
			}
			if( adv >= ( b - cur ) * dir )
			{
				trace.fraction = 1.0f;
				trace.endpos = b;
				return -1;
			}
			cur += adv * dir;
		}
		trace.fraction = 1.0f;
		trace.endpos = b;
		return -1;
	};
	//puncho start - TE7g: the run entered last through air (the loss it added, its model, whether it counted a hit and met a
	// model 0 face), the last forward hit's model, model 0's forward hits
	float run[2] = { 0.0f, 0.0f };
	int runModel = -1;
	bool runHit = false;
	bool runWorld = false;
	int previousModel = -1;
	int worldHits = 0;
	int noAcousticSkips = 0;
	for( int segment = 0; segment < SND_WALL_MAX_TRACES && worldHits < SND_WALL_MAX_SEGMENTS; segment++ )
	{
		trace_t forward;
		const int model = WallTrace( forward, from, end );
		if( forward.fraction >= 1.0f ) { break; }
		//puncho end
		const contactInfo_t& contact = forward.c;
		const float alongNormal = contact.normal * direction;
		if( !SndWall_Finite( alongNormal ) || alongNormal >= 0.0f ) { return false; }
		const float crossing = ( contact.dist - contact.normal * from ) / alongNormal;
		if( !SndWall_Finite( crossing ) ) { return false; }
		const idVec3 onPlane = from + crossing * direction;
		// SURF_NOACOUSTIC (grates/bars/railings): step cleanly past with tight epsilon without touching worldHits,
		// hasPrevious, previousModel, firstRun, or segment budget (capped at 8 skips to guarantee termination).
		if( contact.material != NULL && ( contact.material->GetSurfaceFlags() & ( SURF_NOACOUSTIC | SURF_SHADOW_PROXY ) ) != 0 )
		{
			if( noAcousticSkips >= 8 ) { break; }
			noAcousticSkips++;
			const float advance = crossing + Min( 0.02f / -alongNormal, 0.25f );
			if( !SndWall_Finite( advance ) || advance <= 0.0f ) { return false; }
			if( advance >= ( end - from ) * direction ) { break; }
			from += advance * direction;
			segment--;
			continue;
		}
		bool throughAir = true;
		if( hasPrevious )
		{
			// A zero-length back trace would invoke CM's point test, not test air.
			throughAir = false;
			bool sheetAir = false;
			if( !forward.endpos.Compare( previousCrossing ) )
			{
				trace_t back;
				// The step may have left the brush at an edge. Reach its previous crossing.
				WallTraceSkipNoAcoustic( back, forward.endpos, previousCrossing );	//puncho - TE7g: a static's exit face too
				// A two-sided face's reversed polygon is still the same plane, not air.
				const bool samePlane = back.fraction < 1.0f && back.c.normal.Compare( -previousNormal, 0.000001f ) &&
					idMath::Fabs( back.c.dist + previousDist ) < 0.01f;
				throughAir = back.fraction < 1.0f && !samePlane;
				// F2-02: after a depthless sheet (same-plane reversed poly on two-sided/THIN, or model-0 one-sided sheet with
				// no back poly), probe midpoint air when the gap exceeds 1 u so the next solid wall is not swallowed.
				// Gate back.fraction>=1 to previousModel < 0 because .lwo/.ase render-model statics have no CM brushes.
				if( !throughAir && ( samePlane || ( back.fraction >= 1.0f && previousModel < 0 ) ) &&
					( forward.endpos - previousCrossing ) * direction > 1.0f &&
					WallAir( 0.5f * ( previousCrossing + forward.endpos ) ) )
				{
					throughAir = true;
					sheetAir = true;
				}
				//puncho - NPD: capture Run 1's exit face from the back trace that already proved air between Run 1 and Run 2
				if( throughAir && firstRun != NULL && firstRun->valid && !firstRun->hasExit && segment > firstRun->entrySeg )
				{
					if( sheetAir )
					{
						firstRun->exitPt = firstRun->H;
						firstRun->exitN = -firstRun->n;
						firstRun->t = 0.0f;
						firstRun->hasExit = true;
					}
					else
					{
						idVec3 exitPt = back.endpos;
						const float backAlong = back.c.normal * ( -direction );
						const float maxBack = ( forward.endpos - previousCrossing ) * direction;
						if( SndWall_Finite( backAlong ) && backAlong < -1e-6f && SndWall_Finite( maxBack ) && maxBack >= 0.0f )
						{
							const float backCross = ( back.c.dist - back.c.normal * forward.endpos ) / backAlong;
							if( SndWall_Finite( backCross ) && backCross >= 0.0f && backCross <= maxBack )
							{
								exitPt = forward.endpos - backCross * direction;
							}
						}
						firstRun->exitPt = exitPt;
						firstRun->exitN = back.c.normal;
						firstRun->t = Max( 0.0f, ( firstRun->H - exitPt ) * firstRun->n );
						firstRun->hasExit = true;
					}
				}
			}
		}
		// F2-11: count only through-air model-0 entries so two-sided/THIN reversed inner polygons do not double-charge worldHits.
		worldHits += ( model < 0 && throughAir ) ? 1 : 0;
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
			//puncho - NPA: (A2) through the bake's rows when it asked for them (acoustics NULL or a bake without: the rule without rows)
			if( !SndAcousticRows_Resolve( contact.material, acoustics, numbers ) || !SndWall_SurfaceLoss( numbers.transmission, surface ) )	//puncho - NPB: (A review) the object's own table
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
				if( hits == 0 && firstRun != NULL && !firstRun->valid )
				{
					firstRun->H = onPlane;
					firstRun->n = contact.normal;
					firstRun->entrySeg = segment;
					firstRun->valid = true;
					firstRun->hasExit = false;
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
			hasPrevious = true;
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
		WallTraceSkipNoAcoustic( back, end, previousCrossing );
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
			idVec3 ownCur = end + Max( leave, 1.0f ) * direction;
			const idVec3 ownDir = -direction;
			for( int step = 0; step < 8; step++ )
			{
				collisionModelManager->Translation( &closed, ownCur, end, NULL, mat3_identity, CONTENTS_SOLID, own.model, own.origin, own.axis );
				wallCounts[2]++;
				wallCounts[3]++;
				if( closed.fraction >= 1.0f || closed.c.material == NULL || ( closed.c.material->GetSurfaceFlags() & ( SURF_NOACOUSTIC | SURF_SHADOW_PROXY ) ) == 0 )
				{
					break;
				}
				const float along = closed.c.normal * ownDir;
				float adv = 0.125f;
				if( SndWall_Finite( along ) && along < -1e-6f )
				{
					const float cross = ( closed.c.dist - closed.c.normal * ownCur ) / along;
					if( SndWall_Finite( cross ) )
					{
						const float cand = cross + Min( 0.02f / -along, 0.25f );
						if( SndWall_Finite( cand ) && cand > 0.0f )
						{
							adv = cand;
						}
					}
				}
				if( adv >= ( end - ownCur ) * ownDir || step == 7 )
				{
					closed.fraction = 1.0f;
					break;
				}
				ownCur += adv * ownDir;
			}
			if( closed.fraction < 1.0f )
			{
				sum[0] = Max( 0.0f, sum[0] - run[0] );
				sum[1] = Max( 0.0f, sum[1] - run[1] );
				hits -= runHit ? 1 : 0;
				if( hits == 0 && firstRun != NULL )
				{
					firstRun->valid = false;
					firstRun->hasExit = false;
					firstRun->t = 0.0f;
				}
			}
		}
		//puncho end
	}
	//puncho end
	//puncho start - NPD: if Run 1 survived Rule C and has no recorded exit yet (sole blocker), find its exit face from end if Air(end)
	if( firstRun != NULL && firstRun->valid && !firstRun->hasExit && hits > 0 )
	{
		const bool endInAir = !end.Compare( firstRun->H ) && WallAir( end );
		firstRun->endAir = endInAir;
		firstRun->endAirKnown = !end.Compare( firstRun->H );
		if( endInAir )
		{
			trace_t back;
			WallTraceSkipNoAcoustic( back, end, firstRun->H );
			if( back.fraction < 1.0f )
			{
				if( back.c.normal.Compare( -firstRun->n, 1e-4f ) && idMath::Fabs( back.c.dist + firstRun->H * firstRun->n ) < 0.01f )
				{
					firstRun->exitPt = firstRun->H;
					firstRun->exitN = -firstRun->n;
					firstRun->t = 0.0f;
					firstRun->hasExit = true;
				}
				else
				{
					idVec3 exitPt = back.endpos;
					const float backAlong = back.c.normal * ( -direction );
					const float maxBack = ( end - firstRun->H ) * direction;
					if( SndWall_Finite( backAlong ) && backAlong < -1e-6f && SndWall_Finite( maxBack ) && maxBack >= 0.0f )
					{
						const float backCross = ( back.c.dist - back.c.normal * end ) / backAlong;
						if( SndWall_Finite( backCross ) && backCross >= 0.0f && backCross <= maxBack )
						{
							exitPt = end - backCross * direction;
						}
					}
					firstRun->exitPt = exitPt;
					firstRun->exitN = back.c.normal;
					firstRun->t = Max( 0.0f, ( firstRun->H - exitPt ) * firstRun->n );
					firstRun->hasExit = true;
				}
			}
			else
			{
				// Air at end and no exit polygon between end and H: depthless one-sided sheet (F4)
				firstRun->exitPt = firstRun->H;
				firstRun->exitN = -firstRun->n;
				firstRun->t = 0.0f;
				firstRun->hasExit = true;
			}
		}
		else
		{
			firstRun->t = Max( 0.0f, ( firstRun->H - end ) * firstRun->n );
		}
	}
	//puncho end
	//puncho - NPC: (C3) a gathered shut door's winding across the ray (not within 2 units of an end: a leg ending on the door) is one
	// more surface: its door's loss per band, and a hit. The door's mover is in no trace; the portal's own winding is its whole frame
	if( wallDoorsGathered != 0 )
	{
		float door[3] = { 0.0f, 0.0f, 0.0f };
		// WallRay tests actual occlusion segments; do not skip shut doors within 2 u of the listener (B2).
		if( ShutDoorCrossed( start, end, door, ( wallDoorsGathered > 0 ) ? wallDoorGather : NULL, wallDoorsGathered, false ) )
		{
			sum[0] += door[0];
			sum[1] += door[1];
			hits++;
		}
	}
	if( draw )
	{
		renderWorld->DebugLine( hits == 0 ? colorGreen : colorRed, drawn, end, 20 );
	}
	return SndWall_RayTotal( sum, wallScale, GetMaxLossDb(), loss );
}

bool idSoundOcclusion::WallRay( const idVec3& start, const idVec3& end, const idVec3& source,
	idRenderWorld* renderWorld, float loss[2], int& hits, sndWallFirstRun_t* firstRun )
{
	// One drawing test per ray. The false instantiation has no drawing work.
	if( wallShow )
	{
		return TraceWallRay< true >( start, end, source, renderWorld, loss, hits, firstRun );
	}
	return TraceWallRay< false >( start, end, source, renderWorld, loss, hits, firstRun );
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
		wallEdge = idMath::ClampInt( 0, 2, s_occlusionEdge.GetInteger() );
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
		wallPointTests = 0;
		wallEdgeProbes = 0;
		wallEdgeChecks = 0;
		wallEdgeFound = 0;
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
		//puncho - NPB: (A review, AXNPA-C-4, AXNPA-N-4) and a reparsed decl file (c_declReloads, the rows' pointer table's own
		// counter): a material's numbers may have changed under every leg result and carry, which go with the memo
		extern int c_declReloads;
		//puncho - NPC: (C3) and the shut doors' set the rays meet under the ways (0 while off: 187's rays)
		const uint32 shutInput = waysOn ? ( shutSerial | 0x80000000u ) : 0u;
		const bool waysFlipped = ( ( shutInput ^ wallMemoShutSerial ) & 0x80000000u ) != 0u;
		const bool coreChanged = ( wallMemoStamp == 0 || memcmp( inputs, wallMemoInputs, sizeof( inputs ) ) != 0 ||
								   wallStatics != wallMemoStatics || placed != wallMemoPlaced || numPlaced != wallMemoNumPlaced ||
								   c_declReloads != wallMemoDeclReloads || waysFlipped || wallEdge != wallMemoEdge );
		// F2-08: reset per-update door diff snapshot; populated below only on selective door toggles
		wallShutPrevSerial = wallMemoShutSerial;
		wallShutNumChanged = 0;
		wallShutOverflow = false;
		if( coreChanged )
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
			wallShutUpdate = 0;
			wallShutLastNum = 0;
			wallMaxGatherPad = 138.0f;
			memcpy( wallMemoInputs, inputs, sizeof( inputs ) );
			wallMemoStatics = wallStatics;
			wallMemoPlaced = placed;
			wallMemoNumPlaced = numPlaced;
			wallMemoDeclReloads = c_declReloads;	//puncho - NPB: (A review)
			wallMemoShutSerial = shutInput;			//puncho - NPC
			wallMemoEdge = wallEdge;				//puncho - NPD
			numShutChanged = 0;
			shutChangedOverflow = false;
		}
		else if( shutInput != wallMemoShutSerial )
		{
			wallShutPrevSerial = wallMemoShutSerial;
			wallShutOverflow = shutChangedOverflow;
			wallShutNumChanged = Min( numShutChanged, SND_SHUT_DIFF_MAX );
			if( wallShutNumChanged > 0 )
			{
				memcpy( wallShutChangedEdges, shutChangedEdges, ( size_t )wallShutNumChanged * sizeof( int ) );
			}
			// Selective door-toggle invalidation: leave legValidFrom intact so unrelated carries across the map never drop to SND_LEG_NONE.
			if( !shutChangedOverflow && numShutChanged > 0 && acoustics != NULL )
			{
				const sndPortalEdge_t* portalEdges = acoustics->GetEdges();
				const float invPad = Max( Max( wallRadius, 128.0f ) + 10.0f, wallMaxGatherPad );
				for( int i = 0; i < SND_WALL_MEMO_SETS * SND_WALL_MEMO_WAYS; i++ )
				{
					if( wallMemo[i].stamp != wallMemoStamp )
					{
						continue;
					}
					idBounds mb;
					mb.Clear();
					mb.AddPoint( idVec3( wallMemo[i].ends[0], wallMemo[i].ends[1], wallMemo[i].ends[2] ) );
					mb.AddPoint( idVec3( wallMemo[i].ends[3], wallMemo[i].ends[4], wallMemo[i].ends[5] ) );
					mb.ExpandSelf( invPad );
					for( int k = 0; k < numShutChanged; k++ )
					{
						if( portalEdges[shutChangedEdges[k]].bounds.IntersectsBounds( mb ) )
						{
							wallMemo[i].stamp = 0;
							break;
						}
					}
				}
				// P1-M6: accumulate toggled doors for deferred carry invalidation; overflow falls back to bumping legValidFrom
				bool carryOverflow = false;
				for( int k = 0; k < numShutChanged; k++ )
				{
					const int edge = shutChangedEdges[k];
					bool present = false;
					for( int j = 0; j < wallShutLastNum; j++ )
					{
						if( wallShutLastEdges[j] == edge )
						{
							present = true;
							break;
						}
					}
					if( !present )
					{
						if( wallShutLastNum < SND_SHUT_DIFF_MAX )
						{
							wallShutLastEdges[wallShutLastNum++] = edge;
						}
						else
						{
							carryOverflow = true;
							break;
						}
					}
				}
				if( carryOverflow )
				{
					legValidFrom = legUpdate;
					wallShutUpdate = 0;
					wallShutLastNum = 0;
				}
				else
				{
					wallShutUpdate = legUpdate;
				}
			}
			else
			{
				if( ++wallMemoStamp == 0 )
				{
					memset( wallMemo, 0, sizeof( wallMemo ) );
					for( int i = 0; i < SND_WALL_MEMO_SETS * SND_WALL_MEMO_WAYS; i++ )
					{
						wallMemo[i].rank = ( uint8 )( i % SND_WALL_MEMO_WAYS );
					}
					wallMemoStamp = 1;
				}
				legValidFrom = legUpdate;
				wallShutUpdate = 0;
				wallShutLastNum = 0;
			}
			wallMemoShutSerial = shutInput;
			numShutChanged = 0;
			shutChangedOverflow = false;
		}
		//puncho end
		//puncho - NPC: (C6) the straight legs' own budget, this update's
		straightBudget = Max( 0, s_occlusionStraightTraces.GetInteger() );
		straightBudgetTraces = 0;
	}
}

/*
========================
idSoundOcclusion::WallEdgeProbe

//puncho - NPD: (NP-DESIGN r2 section 6) stateless Maekawa / ISO 9613-2 edge diffraction for a blocked full leg.
Finds free edges, doorway/window openings (<96 u), narrow-corridor gaps, thin partitions, and depthless sheets;
ranks candidates by fade-weighted diffracted power and power-sums all validated edges within a 6-check budget.
========================
*/
bool idSoundOcclusion::WallEdgeProbe( const idVec3& start, const idVec3& end, const idVec3& source, const idVec3& direction,
	const sndWallFirstRun_t& firstRun, const float throughLoss[2], idRenderWorld* renderWorld, float mean[2], const bool logDetail )
{
	const float sole[1][2] = { { throughLoss[0], throughLoss[1] } };
	const float dLS = ( end - start ).Length();
	if( !SndWall_Finite( dLS ) || dLS <= 0.0f )
	{
		return SndWall_Mean( sole, 1, mean );
	}
	const bool isSheet = ( firstRun.t <= 0.01f );
	// Center P0 inside solid brushes (t > 0.01 u); use both E1 and E2 for any solid run or sheet so >45 deg angles never clip back faces.
	const float halfT = !isSheet ? ( firstRun.t * 0.5f ) : 1.0f;
	const idVec3 P0 = firstRun.H - firstRun.n * halfT;
	const bool useE2 = !isSheet;
	const bool usePair = true;

	idVec3 right = direction.Cross( idVec3( 0.0f, 0.0f, 1.0f ) );
	if( right.Normalize() < 0.01f )
	{
		right.Set( 1.0f, 0.0f, 0.0f );
	}
	const idVec3 up = right.Cross( direction );
	const idVec3 rawDirs[4] = { right, -right, up, -up };

	struct edgeCand_t
	{
		idVec3	X;
		idVec3	dir;
		idVec3	E1;
		idVec3	E2;
		float	deltaUnits;
		float	dLine;
		float	edgeSpanM;
		float	fadeW;
		float	score;
		int		dirIdx;
	};
	edgeCand_t cands[4];
	int numCands = 0;

	const auto ComputeEdgePoints = [&]( edgeCand_t& c )
	{
		const idVec3 Xout = c.X + 2.0f * c.dir;
		c.E1 = Xout + firstRun.n * ( 2.0f - ( Xout - firstRun.H ) * firstRun.n );
		if( isSheet )
		{
			c.E2 = Xout + firstRun.n * ( -2.0f - ( Xout - firstRun.H ) * firstRun.n );
		}
		else if( useE2 )
		{
			if( firstRun.hasExit && ( firstRun.exitN * firstRun.n ) < -0.1f )
			{
				// Intersect line Xout + k * firstRun.n with shifted exit plane so tilted exit faces never displace E2 laterally into solid.
				// F2-14: clamp k so nearly perpendicular exit planes (denom near -0.1) cannot project E2 past the gather pad.
				const float denom = firstRun.n * firstRun.exitN;
				float k = ( 2.0f - ( Xout - firstRun.exitPt ) * firstRun.exitN ) / denom;
				const float minK = -( firstRun.t + 100.0f ) - ( Xout - firstRun.H ) * firstRun.n;
				if( !SndWall_Finite( k ) || k < minK )
				{
					k = -( firstRun.t + 2.0f ) - ( Xout - firstRun.H ) * firstRun.n;
				}
				c.E2 = Xout + firstRun.n * k;
				if( ( c.E1 - c.E2 ) * firstRun.n < 0.0f )
				{
					c.E2 = c.E1;
				}
			}
			else
			{
				c.E2 = Xout + firstRun.n * ( -( firstRun.t + 2.0f ) - ( Xout - firstRun.H ) * firstRun.n );
			}
		}
		else
		{
			c.E2 = c.E1;
		}
		const float spanUnits = usePair ? ( c.E2 - c.E1 ).Length() : 0.0f;
		c.edgeSpanM = ( !isSheet && useE2 && SndWall_Finite( spanUnits ) ) ? ( spanUnits * DOOM_TO_METERS ) : 0.0f;
		const float dRound = usePair
			? ( ( c.E1 - start ).Length() + spanUnits + ( end - c.E2 ).Length() )
			: ( ( c.E1 - start ).Length() + ( end - c.E1 ).Length() );
		c.deltaUnits = SndWall_Finite( dRound ) ? Max( 0.0f, dRound - dLS ) : idMath::INFINITUM;
		const idVec3 rel = c.X - start;
		const float proj = idMath::ClampFloat( 0.0f, dLS, rel * direction );
		const float segDist = ( rel - direction * proj ).Length();
		const float probeDist = ( c.X - ( isSheet ? firstRun.H : P0 ) ).Length();
		// Max(segDist, probeDist) guarantees fadeW -> 0 smoothly before the 96 u probe horizon even on oblique walls.
		c.dLine = Max( segDist, probeDist );
		c.fadeW = SndWall_EdgeFade( c.dLine );
		c.score = ( c.fadeW > 0.0f && SndWall_Finite( c.deltaUnits ) )
			? ( c.fadeW * powf( 10.0f, -0.1f * SndWall_MaekawaLoss( c.deltaUnits * DOOM_TO_METERS, 0.86f, c.edgeSpanM ) ) )
			: 0.0f;
	};

	const int* doorList = ( wallDoorsGathered > 0 ) ? wallDoorGather : NULL;
	for( int i = 0; i < 4; i++ )
	{
		idVec3 dir = rawDirs[i] - firstRun.n * ( rawDirs[i] * firstRun.n );
		if( dir.Normalize() < 1e-4f )
		{
			continue;
		}
		if( isSheet )
		{
			// Depthless sheet (t <= 0.01 u): step along the sheet plane with short cross-traces (H +/- 2*n + s*dir) to bracket & bisect its edge.
			static const float sheetSteps[4] = { 24.0f, 48.0f, 72.0f, 96.0f };
			float sLo = 0.0f, sHi = -1.0f;
			for( int si = 0; si < 4; si++ )
			{
				const float s = sheetSteps[si];
				const idVec3 a = firstRun.H + 2.0f * firstRun.n + s * dir;
				const idVec3 b = firstRun.H - 2.0f * firstRun.n + s * dir;
				if( !WallAir( a ) || !WallAir( b ) )
				{
					sLo = s;
					continue;
				}
				trace_t cr;
				const bool clear = WallVisible( cr, a, b ) &&
					!( wallDoorsGathered != 0 && ShutDoorCrossed( a, b, NULL, doorList, wallDoorsGathered, false ) );
				wallEdgeProbes++;
				if( clear )
				{
					sHi = s;
					break;
				}
				sLo = s;
			}
			if( sHi < 0.0f )
			{
				continue;
			}
			// Bisect twice to localize the sheet edge within 3 u.
			for( int bi = 0; bi < 2; bi++ )
			{
				const float sMid = 0.5f * ( sLo + sHi );
				const idVec3 a = firstRun.H + 2.0f * firstRun.n + sMid * dir;
				const idVec3 b = firstRun.H - 2.0f * firstRun.n + sMid * dir;
				trace_t cr;
				const bool clear = WallAir( a ) && WallAir( b ) && WallVisible( cr, a, b ) &&
					!( wallDoorsGathered != 0 && ShutDoorCrossed( a, b, NULL, doorList, wallDoorsGathered, false ) );
				wallEdgeProbes++;
				if( clear ) { sHi = sMid; }
				else        { sLo = sMid; }
			}
			edgeCand_t cand;
			// F2-06: place X at sHi - 2 so Xout = H + sHi*dir lands on the already-proven clear cross-pair (avoids 1-in-6 sheet flicker).
			cand.X = firstRun.H + Max( 0.0f, sHi - 2.0f ) * dir;
			cand.dir = dir;
			cand.dirIdx = i;
			ComputeEdgePoints( cand );
			if( cand.fadeW > 0.0f )
			{
				cands[numCands++] = cand;
			}
			continue;
		}

		idVec3 Q = P0 + 96.0f * dir;
		bool qAir = WallAir( Q );
		if( !qAir )
		{
			// Outward trace finds the far side of any doorway, window, or ceiling/corridor gap shorter than 96 u in 1 trace.
			trace_t out;
			WallTrace( out, P0, Q );
			wallEdgeProbes++;
			if( out.fraction < 1.0f )
			{
				const idVec3 Q2 = out.endpos - 2.0f * dir;
				if( ( Q2 - P0 ) * dir >= 4.0f && WallAir( Q2 ) )
				{
					Q = Q2;
					qAir = true;
				}
				else
				{
					// Buried interior seam stopped outward trace before an opening: fall back to stepping {24, 48, 72}.
					static const float stepReach[3] = { 24.0f, 48.0f, 72.0f };
					for( int s = 0; s < 3 && !qAir; s++ )
					{
						const idVec3 Qs = P0 + stepReach[s] * dir;
						if( WallAir( Qs ) )
						{
							Q = Qs;
							qAir = true;
						}
					}
				}
			}
			if( !qAir )
			{
				if( logDetail )
				{
					common->Printf( "    dir %d: Q(%.1f %.1f %.1f) SOLID\n", i, Q.x, Q.y, Q.z );
				}
				continue;
			}
		}
		trace_t probe;
		const bool probeClear = WallVisible( probe, Q, P0 );
		wallEdgeProbes++;
		if( logDetail )
		{
			common->Printf( "    dir %d: Q(%.1f %.1f %.1f) AIR probe frac=%.4f end(%.1f %.1f %.1f)\n",
				i, Q.x, Q.y, Q.z, probe.fraction, probe.endpos.x, probe.endpos.y, probe.endpos.z );
		}
		if( probeClear || probe.fraction >= 1.0f )
		{
			continue;
		}
		if( wallDoorsGathered != 0 && ShutDoorCrossed( Q, probe.endpos, NULL, doorList, wallDoorsGathered, false ) )
		{
			continue;
		}
		edgeCand_t cand;
		cand.X = probe.endpos;
		cand.dir = dir;
		cand.dirIdx = i;
		ComputeEdgePoints( cand );
		if( cand.fadeW > 0.0f )
		{
			cands[numCands++] = cand;
		}
	}

	// Sort candidates descending by fade-weighted diffracted power so strongest edges are validated first.
	for( int i = 1; i < numCands; i++ )
	{
		edgeCand_t key = cands[i];
		int j = i - 1;
		while( j >= 0 && cands[j].score < key.score )
		{
			cands[j + 1] = cands[j];
			j--;
		}
		cands[j + 1] = key;
	}

	// At most 1 refinement scan per leg (marks refinedOnce unconditionally after first scan so a failed candidate never repeats it).
	bool refinedOnce = isSheet;
	bool endAirChecked = firstRun.endAirKnown;
	bool cachedEndAir = firstRun.endAir;
	float pRound[2] = { 0.0f, 0.0f };
	static const float lambdaM[2] = { 0.86f, 0.137f };
	int validEdges = 0;
	int checksUsed = 0;
	const int checksPerCand = usePair ? 3 : 2;
	for( int ci = 0; ci < numCands && checksUsed + checksPerCand <= 6; ci++ )
	{
		edgeCand_t& c = cands[ci];
		if( !refinedOnce && ( c.X - P0 ).LengthSqr() > 4.0f )
		{
			refinedOnce = true;
			static const float fracs[3] = { 0.25f, 0.50f, 0.75f };
			for( int fi = 0; fi < 3; fi++ )
			{
				const idVec3 mid = P0 + fracs[fi] * ( c.X - P0 );
				if( WallAir( mid ) )
				{
					trace_t reprobe;
					const bool reprobeClear = WallVisible( reprobe, mid, P0 );
					wallEdgeProbes++;
					// Only accept refinement when reprobe hits an acoustic face (F5 hollow patch columns return fraction 1).
					if( !reprobeClear && reprobe.fraction < 1.0f &&
							!( wallDoorsGathered != 0 && ShutDoorCrossed( mid, reprobe.endpos, NULL, doorList, wallDoorsGathered, false ) ) )
					{
						c.X = reprobe.endpos;
						ComputeEdgePoints( c );
					}
					break;
				}
			}
			if( !( c.fadeW > 0.0f ) )
			{
				continue;
			}
		}

		if( !isSheet )
		{
			const bool e1Air = WallAir( c.E1 );
			const bool e2Air = !usePair || WallAir( c.E2 );
			if( !e1Air || !e2Air )
			{
				if( logDetail )
				{
					common->Printf( "    cand dir %d: E1/E2 solid (e1Air=%d e2Air=%d)\n", c.dirIdx, e1Air ? 1 : 0, e2Air ? 1 : 0 );
				}
				continue;
			}
		}
		if( wallDoorsGathered != 0 && ShutDoorCrossed( start, c.E1, NULL, doorList, wallDoorsGathered, false ) )
		{
			continue;
		}
		trace_t tr;
		wallEdgeChecks++;
		checksUsed++;
		if( !WallVisible( tr, start, c.E1 ) )
		{
			if( logDetail )
			{
				common->Printf( "    cand dir %d: L->E1 blocked frac=%.4f\n", c.dirIdx, tr.fraction );
			}
			continue;
		}
		if( usePair && !isSheet )
		{
			if( wallDoorsGathered != 0 && ShutDoorCrossed( c.E1, c.E2, NULL, doorList, wallDoorsGathered, false ) )
			{
				continue;
			}
			wallEdgeChecks++;
			checksUsed++;
			if( !WallVisible( tr, c.E1, c.E2 ) )
			{
				if( logDetail )
				{
					common->Printf( "    cand dir %d: E1->E2 blocked frac=%.4f\n", c.dirIdx, tr.fraction );
				}
				continue;
			}
		}
		const idVec3& lastPt = usePair ? c.E2 : c.E1;
		if( wallDoorsGathered != 0 && ShutDoorCrossed( lastPt, end, NULL, doorList, wallDoorsGathered, false ) )
		{
			continue;
		}
		wallEdgeChecks++;
		checksUsed++;
		if( !WallVisible( tr, lastPt, end ) )
		{
			// Only tolerate hits inside the source's own 8 u brush skin when source itself is not in air (evaluated lazily if unknown).
			if( !endAirChecked )
			{
				endAirChecked = true;
				cachedEndAir = WallAir( end );
			}
			const bool ownBrushHit = !cachedEndAir &&
				( tr.endpos - source ).LengthSqr() <= SND_WALL_OWN * SND_WALL_OWN &&
				idMath::Fabs( tr.c.normal * source - tr.c.dist ) <= SND_WALL_OWN;
			if( !ownBrushHit )
			{
				if( logDetail )
				{
					common->Printf( "    cand dir %d: last->S blocked frac=%.4f\n", c.dirIdx, tr.fraction );
				}
				continue;
			}
		}
		// Valid diffracting edge found: power-sum into pRound so multi-edge pillars/openings contribute physically.
		const float deltaM = c.deltaUnits * DOOM_TO_METERS;
		for( int b = 0; b < 2; b++ )
		{
			const float edgeDb = SndWall_MaekawaLoss( deltaM, lambdaM[b], c.edgeSpanM );
			pRound[b] += c.fadeW * powf( 10.0f, -0.1f * edgeDb );
		}
		validEdges++;
		if( wallShow && renderWorld != NULL )
		{
			renderWorld->DebugLine( colorMagenta, start, c.E1, 20 );
			if( usePair )
			{
				renderWorld->DebugLine( colorMagenta, c.E1, c.E2, 20 );
				renderWorld->DebugLine( colorMagenta, c.E2, end, 20 );
			}
			else
			{
				renderWorld->DebugLine( colorMagenta, c.E1, end, 20 );
			}
		}
		if( logDetail )
		{
			common->Printf( "    WINNER dir %d: X(%.1f %.1f %.1f) delta=%.2fu (%.4fm) span=%.3fm dLine=%.2fu fade=%.3f\n",
				c.dirIdx, c.X.x, c.X.y, c.X.z, c.deltaUnits, deltaM, c.edgeSpanM, c.dLine, c.fadeW );
		}
	}

	if( validEdges > 0 )
	{
		if( !SndWall_CombineEdgePower( throughLoss, pRound, GetMaxLossDb(), mean ) )
		{
			return SndWall_Mean( sole, 1, mean );
		}
		wallEdgeFound++;
		return true;
	}

	// No clear diffracting edge within 96 units: through-wall loss alone.
	return SndWall_Mean( sole, 1, mean );
}

/*
========================
idSoundOcclusion::WallLeg

//puncho - CR3 (CR3-DESIGN D2): ResolveWalls' ray block from start to end: the placed statics gathered for the box of the two
ends, the centre ray and, when it counts a hit, either the three side rays (legacy) or D2's stateless Maekawa edge probes;
source is the end whose own faces within SND_WALL_OWN do not count. blocked: the centre ray counted a hit. True when
every ray held and mean is written
========================
*/
bool idSoundOcclusion::WallLeg( const idVec3& start, const idVec3& end, const idVec3& source, idRenderWorld* renderWorld,
								bool& blocked, float mean[2], const int kind )
{
	blocked = false;
	idVec3 direction = end - start;
	direction.Normalize();
	const bool d2Mode = ( wallRays == 2 && ( kind == SND_LEG_EDGE || ( kind == SND_LEG_FULL && wallEdge >= 2 ) ) );
	const float gatherPad = ( d2Mode ? Max( wallRadius, 96.0f ) : wallRadius ) + 4.0f;
	//puncho start - NPC: (C3) under the ways the shut doors whose box meets the leg's (grown as the statics') gathered once, for every
	// ray of it (TraceWallRay); past the gather's size, all of them. None while the ways are off: 187's rays
	GatherWallDoors( start, end, gatherPad );
	//puncho end
	// Segment-vs-padded-AABB static gather avoids 128-entry overflow on long diagonal legs.
	GatherWallStatics( start, end, gatherPad );
	float loss[4][2] = {};
	int hits;
	sndWallFirstRun_t firstRun;
	//puncho - NPC: (C2.2) the centre ray's part alone, for the straight carry a sound in P seeds
	const int centreStart = wallCounts[2];
	wallCentreFitted = false;
	const bool centreHeld = WallRay( start, end, source, renderWorld, loss[0], hits, d2Mode ? &firstRun : NULL );
	wallCentreTraces = wallCounts[2] - centreStart;
	if( !centreHeld ) { return false; }
	if( hits == 0 ) { return false; }
	blocked = true;
	wallCentreFitted = SndWall_Mean( loss, 1, wallCentreMean );
	// F2-09: skip D2 / side rays when centre through-loss is negligible (e.g., SURFTYPE_GRATE at 0.56/1.08 dB)
	if( loss[0][0] < 1.5f && loss[0][1] < 1.5f )
	{
		return SndWall_Mean( loss, 1, mean );
	}
	if( d2Mode )
	{
		if( firstRun.valid )
		{
			// F2-14: re-gather both statics and shut doors if a thick oblique wall lets Q/E2 reach past the initial gather pad.
			if( firstRun.t + 100.0f > gatherPad )
			{
				const float widePad = firstRun.t + 100.0f;
				wallMaxGatherPad = Max( wallMaxGatherPad, Min( widePad, 512.0f ) );
				GatherWallDoors( start, end, widePad );
				if( wallStatics )
				{
					GatherWallStatics( start, end, widePad );
				}
			}
			const int foundBefore = wallEdgeFound;
			const bool fitted = WallEdgeProbe( start, end, source, direction, firstRun, loss[0], renderWorld, mean );
			if( wallEdgeFound != foundBefore || ( hits == 1 && firstRun.t > 0.01f ) )
			{
				return fitted;
			}
			// Multi-obstacle (hits > 1) or unresolved sheet: fall through to Mode 1 side rays.
		}
		else
		{
			// Blocked solely by a shut door winding (no CM blocker): through-loss alone.
			return SndWall_Mean( loss, 1, mean );
		}
	}
	int count = 1;
	if( wallRays == 2 && kind != SND_LEG_CENTRE )	//puncho - NPC: (C2.2) a centre-only leg takes no side rays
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
bool idSoundOcclusion::ResolveWalls( idSoundEmitterLocal& emitter )
{
	SND_OCC_MIXER_ONLY( sndCostScope_t cost( SND_COST_WALLS ); )		//puncho - NPC: (C's cost)
	const idSoundWorldLocal& world = *emitter.soundWorld;
	RefreshWalls( world );
	if( wallRays == 0 )
	{
		emitter.wallCacheFlags = 0;
		return false;
	}
	const idVec3& L = world.listener.pos;
	const idVec3& S = emitter.origin;
	idVec3 direction = S - L;
	const float distance = direction.Normalize();
	if( !SndWall_Finite( distance ) || distance <= SND_WALL_NEAR )
	{
		emitter.wallCacheFlags = 0;
		return false;
	}
	wallCounts[0]++;
	// Per-emitter cache for same-area emitters with distance-scaled spatial hysteresis (re-runs SndWall_Fit so live muffle/cutoff changes apply immediately).
	// P1-P2: small spatial hysteresis (2u near, 4u mid, 8u far) matches RouteLeg quantization so walking does not re-trace every blocked emitter on every frame.
	// F2-08: on a selective door toggle, emitters whose padded L..S box misses every changed door adopt the new serial without re-tracing.
	const float moveTol = ( distance < 128.0f ) ? 2.0f : ( ( distance < 512.0f ) ? 4.0f : 8.0f );
	const float moveTolSqr = moveTol * moveTol;
	bool wallCacheValid = !wallShow && ( emitter.wallCacheFlags & 1 ) != 0 && emitter.wallCacheOcc == this &&
		emitter.wallCacheStamp == wallMemoStamp &&
		( L - emitter.wallCacheL ).LengthSqr() <= moveTolSqr &&
		( S - emitter.wallCacheS ).LengthSqr() <= moveTolSqr;
	if( wallCacheValid && emitter.wallCacheShutSerial != wallMemoShutSerial )
	{
		if( !wallShutOverflow && emitter.wallCacheShutSerial == wallShutPrevSerial && wallShutNumChanged > 0 && acoustics != NULL )
		{
			idBounds eb;
			eb.Clear();
			eb.AddPoint( L );
			eb.AddPoint( S );
			eb.ExpandSelf( Max( Max( wallRadius, 128.0f ) + 10.0f, wallMaxGatherPad ) );
			const sndPortalEdge_t* portalEdges = acoustics->GetEdges();
			for( int k = 0; k < wallShutNumChanged; k++ )
			{
				if( portalEdges[wallShutChangedEdges[k]].bounds.IntersectsBounds( eb ) )
				{
					wallCacheValid = false;
					break;
				}
			}
			if( wallCacheValid )
			{
				emitter.wallCacheShutSerial = wallMemoShutSerial;
			}
		}
		else
		{
			wallCacheValid = false;
		}
	}
	if( wallCacheValid )
	{
		const bool blocked = ( emitter.wallCacheFlags & 4 ) != 0;
		const bool fitted = ( emitter.wallCacheFlags & 2 ) != 0;
		wallCounts[1] += blocked ? 1 : 0;
		wallCentreFitted = ( emitter.wallCacheFlags & 8 ) != 0;
		wallCentreMean[0] = emitter.wallCacheCentreMean[0];
		wallCentreMean[1] = emitter.wallCacheCentreMean[1];
		wallCentreTraces = emitter.wallCacheCentreTraces;
		if( fitted )
		{
			SndWall_Fit( emitter.wallCacheMean, GetMuffle(), GetMinCutoff(), emitter.portalLossDb, emitter.portalOcclusion );
		}
		return true;
	}
	bool blocked;
	float mean[2] = { 0.0f, 0.0f };
	const int fullKind = ( wallRays == 2 && wallEdge >= 2 ) ? SND_LEG_EDGE : SND_LEG_FULL;
	const bool fitted = WallLeg( L, S, S, world.renderWorld, blocked, mean, fullKind );
	wallCounts[1] += blocked ? 1 : 0;
	if( fitted )
	{
		SndWall_Fit( mean, GetMuffle(), GetMinCutoff(), emitter.portalLossDb, emitter.portalOcclusion );
	}
	emitter.wallCacheOcc = this;
	emitter.wallCacheL = L;
	emitter.wallCacheS = S;
	emitter.wallCacheStamp = wallMemoStamp;
	emitter.wallCacheShutSerial = wallMemoShutSerial;
	emitter.wallCacheMean[0] = fitted ? mean[0] : 0.0f;
	emitter.wallCacheMean[1] = fitted ? mean[1] : 0.0f;
	emitter.wallCacheCentreMean[0] = wallCentreFitted ? wallCentreMean[0] : 0.0f;
	emitter.wallCacheCentreMean[1] = wallCentreFitted ? wallCentreMean[1] : 0.0f;
	emitter.wallCacheCentreTraces = ( uint16 )Min( Max( wallCentreTraces, 0 ), 65535 );
	emitter.wallCacheFlags = ( uint8 )( 1 | ( fitted ? 2 : 0 ) | ( blocked ? 4 : 0 ) | ( wallCentreFitted ? 8 : 0 ) );
	return true;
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
int idSoundOcclusion::RouteLeg( const idVec3& start, const idVec3& end, idRenderWorld* renderWorld, const bool starting,
								sndRouteLeg_t& carry, float mean[2], const int kind, const int grant )
{
	// Quantize memo endpoints (4 u near, 8 u far) so walking gets high memo cache hit rates instead of missing on 0.001 u float drift.
	// F2-07: also support exact-endpoint memo keys so un-snappable portal/wall legs cache cleanly instead of re-tracing forever.
	const float distSqr = ( end - start ).LengthSqr();
	const float qGrid = ( distSqr < 256.0f * 256.0f ) ? 4.0f : 8.0f;
	const float invQ = 1.0f / qGrid;
	const float exactEnds[6] = { start.x, start.y, start.z, end.x, end.y, end.z };
	const float qEnds[6] = {
		floorf( start.x * invQ + 0.5f ) * qGrid, floorf( start.y * invQ + 0.5f ) * qGrid, floorf( start.z * invQ + 0.5f ) * qGrid,
		floorf( end.x * invQ + 0.5f ) * qGrid, floorf( end.y * invQ + 0.5f ) * qGrid, floorf( end.z * invQ + 0.5f ) * qGrid
	};
	auto MemoHashSet = [&]( const float e[6], uint32& outHash, sndWallLegMemo_t*& outSet )
	{
		uint32 h = 2166136261u;
		const byte* bytes = ( const byte* )e;
		for( int i = 0; i < 6 * ( int )sizeof( float ); i++ )
		{
			h = ( h ^ bytes[i] ) * 16777619u;
		}
		//puncho - NPC: (C2.2) and the leg's kind (0 CR3's full leg: its hash as before), held in fitted's bits above the first
		h = ( kind != SND_LEG_FULL ) ? ( h ^ ( uint32 )kind ) * 16777619u : h;
		outHash = h;
		outSet = &wallMemo[ ( h & ( SND_WALL_MEMO_SETS - 1 ) ) * SND_WALL_MEMO_WAYS ];
	};
	auto ProbeMemo = [&]( const float e[6], const sndWallLegMemo_t* s ) -> int
	{
		for( int w = 0; w < SND_WALL_MEMO_WAYS && !wallShow; w++ )
		{
			if( s[w].stamp == wallMemoStamp && ( s[w].fitted >> 1 ) == ( uint8 )kind && memcmp( s[w].ends, e, 6 * sizeof( float ) ) == 0 )
			{
				return w;
			}
		}
		return -1;
	};
	uint32 exactHash = 0, qHash = 0;
	sndWallLegMemo_t* exactSet = NULL;
	sndWallLegMemo_t* qSet = NULL;
	MemoHashSet( exactEnds, exactHash, exactSet );
	sndWallLegMemo_t* set = exactSet;
	uint32 hash = exactHash;
	int way = ProbeMemo( exactEnds, exactSet );
	const bool exactDiffers = ( memcmp( exactEnds, qEnds, sizeof( exactEnds ) ) != 0 );
	if( way < 0 && exactDiffers )
	{
		MemoHashSet( qEnds, qHash, qSet );
		way = ProbeMemo( qEnds, qSet );
		if( way >= 0 )
		{
			set = qSet;
			hash = qHash;
		}
	}
	else if( !exactDiffers )
	{
		qHash = exactHash;
		qSet = exactSet;
	}
	// B1: carry is held only when its recorded kind matches the requested kind (prevents 1-ray/4-ray mismatch & budget corruption).
	const bool kindMatch = ( carry.fitted >> 1 ) == ( uint8 )kind;
	bool held = carry.update != 0 && carry.update >= legValidFrom && kindMatch;
	// P1-M6: invalidate carries traced before a selective door toggle whose expanded AABB intersects a toggled door
	if( held && wallShutLastNum > 0 && carry.update < wallShutUpdate && acoustics != NULL )
	{
		idBounds lb;
		lb.Clear();
		lb.AddPoint( start );
		lb.AddPoint( end );
		lb.ExpandSelf( Max( Max( wallRadius, 128.0f ) + 10.0f, wallMaxGatherPad ) );
		const sndPortalEdge_t* portalEdges = acoustics->GetEdges();
		for( int k = 0; k < wallShutLastNum; k++ )
		{
			if( portalEdges[wallShutLastEdges[k]].bounds.IntersectsBounds( lb ) )
			{
				carry.update = 0;
				held = false;
				break;
			}
		}
	}
	//puncho start - CR3 r2 (AXCR-O-8, AXCR-P-5): a starting voice's leg traces at once, outside the budget, unless its carry was
	// seen in the previous update (pad, //puncho - CR3 r3: seen: the leg update of its last lookup, a hit, a trace or a deferral): an idle emitter's
	// carry is its last sound's, another origin and ear
	//puncho - CR3 r3 (AXCR-P-10 = AXCR-O-11, DR-779): the 16-bit seen word in place of the byte (no wrap at 256 updates)
	//puncho - CR3 r4 (AXCR-O-12 = AXCR-P-12, DR-783): the seen word from seenClock, which BeginFrame advances every armed
	// update: legUpdate stands still while no sound resolves legs, so after a silent idle a restart read "seen last update"
	const bool exempt = starting && !( held && carry.seen == ( uint16 )( seenClock - 1u ) );
	legCounts[5] += ( way < 0 && !held && grant < 0 ) ? 1 : 0;
	carry.seen = ( uint16 )seenClock;
	//puncho end
	//puncho start - NPC: (C6) a straight leg's turn is the plan's (PlanStraightLegs): granted it traces while its estimate fits its budget.
	if( grant >= 0 && way < 0 && !wallShow && !exempt && straightBudget > 0 )
	{
		const int defaultEst = ( kind == SND_LEG_CENTRE ) ? 5 : ( ( kind == SND_LEG_EDGE ) ? 29 : 16 );
		const int estimate = held ? Max( ( int )carry.traces, 1 ) : defaultEst;
		const bool trace = grant > 0 && ( straightBudgetTraces == 0 || straightBudgetTraces + estimate <= straightBudget );
		if( !trace )
		{
			waysCounts[SND_WAYS_COUNT_WAITING]++;
			mean[0] = carry.mean[0];
			mean[1] = carry.mean[1];
			return held ? ( ( ( carry.fitted & 1 ) != 0 ) ? SND_LEG_LOSS : SND_LEG_CLEAR ) : SND_LEG_NONE;
		}
	}
	//puncho end
	if( grant < 0 && way < 0 && legBudget > 0 && !wallShow && !exempt )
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
			// B7: mask bit 0 only (upper bits store kind).
			return held ? ( ( ( carry.fitted & 1 ) != 0 ) ? SND_LEG_LOSS : SND_LEG_CLEAR ) : SND_LEG_NONE;
		}
	}
	if( way >= 0 )
	{
		legCounts[3] += ( grant < 0 ) ? 1 : 0;		//puncho - NPC: CR3's counts are its legs'
		mean[0] = set[way].mean[0];
		mean[1] = set[way].mean[1];
	}
	else
	{
		const int traces = wallCounts[2];
		const int statics = wallCounts[3];
		const int ptsBefore = wallPointTests;
		bool blocked;
		// Trace snapped grid-cell centers when both exact and snapped ends are in mutually visible air (F2-13);
		// otherwise trace exact ends and store under exactEnds so stationary un-snappable legs still cache (F2-07).
		const bool storeMemo = !wallShow;
		idVec3 traceStart = start;
		idVec3 traceEnd = end;
		const float* storeEnds = exactEnds;
		set = exactSet;
		if( storeMemo && exactDiffers )
		{
			const idVec3 qStart( qEnds[0], qEnds[1], qEnds[2] );
			const idVec3 qEnd( qEnds[3], qEnds[4], qEnds[5] );
			const bool sameStart = qStart.Compare( start, 0.01f );
			const bool sameEnd = qEnd.Compare( end, 0.01f );
			bool snappedOk = true;
			if( !sameStart || !sameEnd )
			{
				GatherWallStatics( start, end, qGrid + 2.0f );
				trace_t link;
				if( !sameStart && ( !WallAir( start ) || !WallAir( qStart ) || !WallVisible( link, start, qStart ) ) )
				{
					snappedOk = false;
				}
				if( snappedOk && !sameEnd && ( !WallAir( end ) || !WallAir( qEnd ) || !WallVisible( link, end, qEnd ) ) )
				{
					snappedOk = false;
				}
			}
			if( snappedOk )
			{
				traceStart = qStart;
				traceEnd = qEnd;
				storeEnds = qEnds;
				set = qSet;
			}
		}
		const bool fitted = WallLeg( traceStart, traceEnd, traceEnd, renderWorld, blocked, mean, kind );
		const int made = wallCounts[2] - traces;
		const int ptsMade = wallPointTests - ptsBefore;
		const int budgetCost = made + ( ptsMade + 3 ) / 4;
		if( grant < 0 )
		{
			legCounts[0]++;
			legCounts[1] += blocked ? 1 : 0;
			legCounts[2] += made;
			legBudgetTraces += exempt ? 0 : budgetCost;	//puncho - CR3 r2 (AXCR-P-5)
		}
		else
		{
			//puncho - NPC: (C6) the straight legs' own counts and budget
			waysCounts[SND_WAYS_COUNT_TRACED]++;
			waysCounts[SND_WAYS_COUNT_TRACES] += made;
			waysCounts[SND_WAYS_COUNT_EXEMPT] += exempt ? 1 : 0;
			straightBudgetTraces += exempt ? 0 : budgetCost;
		}
		wallCounts[2] = traces;
		wallCounts[3] = statics;
		if( !fitted )
		{
			mean[0] = mean[1] = 0.0f;
		}
		if( storeMemo )
		{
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
			memcpy( memo.ends, storeEnds, 6 * sizeof( float ) );
			memo.mean[0] = mean[0];
			memo.mean[1] = mean[1];
			memo.stamp = wallMemoStamp;
			memo.traces = ( uint16 )Min( budgetCost, 65535 );
			memo.fitted = ( uint8 )( ( fitted ? 1 : 0 ) | ( kind << 1 ) );	//puncho - NPC: (C2.2) the kind above the result
		}
		else
		{
			carry.mean[0] = mean[0];
			carry.mean[1] = mean[1];
			carry.update = legUpdate;
			carry.traces = ( uint8 )Min( budgetCost, 255 );
			carry.fitted = ( uint8 )( ( fitted ? 1 : 0 ) | ( kind << 1 ) );
			return fitted ? SND_LEG_LOSS : SND_LEG_CLEAR;
		}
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
	return ( ( set[way].fitted & 1 ) != 0 ) ? SND_LEG_LOSS : SND_LEG_CLEAR;	//puncho - NPC: (C2.2) held: clear or loss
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
			if( pM < ( double )chan->routeRangeM && SndDistance_Evaluate( SND_DISTANCE_MODE_ENERGY, chan->distance, pM, false, e, false ) &&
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
	SND_OCC_MIXER_ONLY( sndCostScope_t cost( SND_COST_LEGS ); )		//puncho - NPC: (C's cost)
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
	const int fullKind = ( wallRays == 2 && wallEdge >= 2 ) ? SND_LEG_EDGE : SND_LEG_FULL;
	if( ( mask & 1 ) != 0 )
	{
		idVec3 toSound = emitter.origin - point;
		const float length = toSound.Normalize();
		if( SndWall_Finite( length ) && length > SND_WALL_NEAR &&
				RouteLeg( point + SND_LEG_MOVE * toSound, emitter.origin, world.renderWorld, starting, carry.leg[0], mean, fullKind ) == SND_LEG_LOSS )
		{
			SndLeg_Add( mean, bendAt, loss );
		}
	}
	if( ( mask & 2 ) != 0 )
	{
		const float length = ( lastPoint - world.listener.pos ).Length();
		if( SndWall_Finite( length ) && length > SND_WALL_NEAR &&
				RouteLeg( world.listener.pos, lastPoint, world.renderWorld, starting, carry.leg[1], mean, fullKind ) == SND_LEG_LOSS )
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
	common->Printf( "wall rays %d edge %d radius %.6g scale %.6g%s emitters %d blocked %d traces %d%s%s%s\n",
		read ? wall->wallRays : s_occlusionRays.GetInteger(),
		read ? wall->wallEdge : s_occlusionEdge.GetInteger(),
		read ? wall->wallRadius : s_occlusionRayRadius.GetFloat(),
		read ? wall->wallScale : s_occlusionWallScale.GetFloat(), read ? " (as read)" : " (not read)",
		current ? wall->wallCounts[0] : 0, current ? wall->wallCounts[1] : 0, current ? wall->wallCounts[2] : 0,
		( read && wall->wallStatics ) ? va( " statics %d", current ? wall->wallCounts[3] : 0 ) : "",
		( read && wall->wallEdge >= 2 ) ? va( " edgePts %d probes %d checks %d found %d",
				current ? wall->wallPointTests : 0, current ? wall->wallEdgeProbes : 0,
				current ? wall->wallEdgeChecks : 0, current ? wall->wallEdgeFound : 0 ) : "",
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
//puncho - NPB: (cost) a room's last resolution through the room flood under s_acousticPlace, one a room in the room block
struct sndRoomRouteMemo_t
{
	uint32			gen;			// roomFloodGen when made; 0 none
	int				hasHeld;
	int				result;
	float			listener[3];
	float			heldDir[3];		// 0 without hasHeld
	float			aperture;
	float			range;
	sndRouteOut_t	out;
};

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
	roomFloodGen = ( roomFloodGen + 1u != 0u ) ? roomFloodGen + 1u : 1u;	//puncho - NPB: nor any room route memo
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
	//puncho - NPB: (NP-DESIGN r2 B3) a bake with A's cross-zone openings keeps edges for them too (counted, not read: SetPlace reads
	// them while s_acousticPlace is on); a block for them alone stays dark at 0 (RoomFloodOn: no opening in the graph)
	const int numAll = acousticsIn.HasOpeningsAll() ? acousticsIn.NumOpeningsAll() : 0;
	if( ( numOpenings <= 0 || acousticsIn.GetOpenings() == NULL ) && numAll <= 0 )
	{
		return;
	}
	if( acousticsIn.NumRooms() != numRouteRooms || acousticsIn.NumProbeRooms() != numProbes || numRouteRooms <= 0 )
	{
		return;
	}
	const int numBase = ( acousticsIn.GetOpenings() != NULL ) ? Max( numOpenings, 0 ) : 0;
	const int numEdges = 2 * ( numBase + numAll );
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
	//puncho - NPB: the room routes' memo, one a room (zeroed: none), only on a bake with A's cross-zone openings (the switch's)
	const size_t memoBytes = acousticsIn.HasOpeningsAll() ? ( ( ( size_t )numRooms * sizeof( sndRoomRouteMemo_t ) + 15 ) & ~( size_t )15 ) : 0;
	const size_t labelBytes = SND_ROOMFLOOD_MAX_LABELS * sizeof( sndRouteLabel_t );
	const size_t edgeBytes = ( size_t )numEdges * ( sizeof( sndRouteEdge_t ) + 4 * sizeof( float ) + 2 * sizeof( int ) );	// edge, plane, loss, reverse, door
	const size_t roomBytes = ( size_t )numRooms * 3 * sizeof( int ) + ( size_t )( numRooms + 1 ) * sizeof( int ) + ( size_t )numPairs * sizeof( int ) +
							 4 * sizeof( int );	// edges, zone table, area offsets, areas, candidates
	const size_t settledBytes = ( ( size_t )numRooms * SND_ROOMFLOOD_SETTLED * sizeof( short ) + 3 ) & ~( size_t )3;
	const size_t flagBytes = 3 * ( size_t )numRooms;	//puncho - PB3r1 (AXPB3C-2): + the reach; PB4r1 (AXPB4M-2): no popped flags
	//puncho - NPB r1: each door's portal edge and the shut doors' list (ints, after the candidates)
	const int numDoors = Max( acousticsIn.NumDoors(), 0 );
	const size_t farBytes = 2 * ( size_t )numDoors * sizeof( int );
	const size_t blockBytes = graphBytes + stateBytes + parmsBytes + memoBytes + labelBytes + edgeBytes + roomBytes + farBytes + settledBytes + flagBytes;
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
	roomRouteMemo = ( memoBytes > 0 ) ? ( sndRoomRouteMemo_t* )part : NULL;	//puncho - NPB
	part += memoBytes;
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
	doorEdge = ( int* )part;		//puncho - NPB r1
	part += ( size_t )numDoors * sizeof( int );
	shutDoors = ( int* )part;
	part += ( size_t )numDoors * sizeof( int );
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
	//puncho - NPB: the graph of BAK_ROOM_OPENINGS alone, as before; SetPlace makes it again with A's openings while the switch is on
	SndRoomFlood_BuildGraph( acousticsIn.GetOpenings(), numBase, numRooms, *roomGraph );
	numRoomOpeningsBase = numBase;
	numRoomOpenings = numBase;
	placeMode = false;
	//puncho start - NPB r1: each door's first portal edge (the winding of its whole frame); no shut door listed
	numDoorEdges = numDoors;
	for( int d = 0; d < numDoors; d++ )
	{
		doorEdge[d] = -1;
	}
	const sndPortalEdge_t* portalEdges = acousticsIn.GetEdges();
	for( int e = 0; e < acousticsIn.NumEdges(); e++ )
	{
		const int d = portalEdges[e].door;
		if( d >= 0 && d < numDoors && doorEdge[d] < 0 && portalEdges[e].w != NULL )
		{
			doorEdge[d] = e;
		}
	}
	//puncho start - NPC: (C3) a shadowed record (a double door's second, on a portal whose first record is used) takes that portal's edge
	// too: its opening is the same doorway (UsedDoor). RefreshShutDoors still lists used records alone, one winding a portal
	for( int d = 0; d < numDoors; d++ )
	{
		if( doorEdge[d] >= 0 || acousticsIn.GetDoorUse( d ) != SND_DOOR_SHADOWED )
		{
			continue;
		}
		const int portal = acousticsIn.GetDoors()[d].portal;
		for( int e = 0; e < acousticsIn.NumEdges() && doorEdge[d] < 0; e++ )
		{
			const int u = portalEdges[e].door;
			if( portalEdges[e].portal == portal && portalEdges[e].w != NULL && u >= 0 && u < numDoors && acousticsIn.GetDoorUse( u ) == SND_DOOR_USED )
			{
				doorEdge[d] = e;
			}
		}
	}
	//puncho end
	numShutDoors = 0;
	//puncho end
	roomFlood->maxLabels = SND_ROOMFLOOD_LABELS_OFF;
	roomFlood->startRoom = -1;
	roomFloodP = -1;
	roomFloodStamp = 0;
	roomReachedP = -1;		//puncho - PB3r1 (AXPB3C-2)
	if( numBase > 0 )
	{
		common->Printf( "sound routes: %s: %d openings between rooms (%d room edges), the room flood %d bytes\n", acousticsIn.GetMapName(), numOpenings,
						2 * numBase, roomBlockBytes );
	}
	if( numAll > 0 )
	{
		common->Printf( "sound routes: %s: and %d openings across zones and doors for s_acousticPlace (%d room edges in all, %d bytes)\n",
						acousticsIn.GetMapName(), numAll, numEdges, roomBlockBytes );
	}
}

//puncho start - NPB: (NP-DESIGN r2 B1 to B4)
/*
========================
idSoundOcclusion::SetPlace

The reverb's latch of s_acousticPlace, each update before anything reads the room flood. On a change the graph is made
again: BAK_ROOM_OPENINGS then, while on, A's cross-zone openings (their only read, one an opening); every flood, reach and
key is forgotten, so the next preparation floods afresh. The pool's cap is the flood's own: 1,024 off (187's), 2,048 on
========================
*/
void idSoundOcclusion::SetPlace( const bool on )
{
	const bool want = on && roomBlock != NULL && acoustics != NULL && acoustics->HasOpeningsAll();
	if( want == placeMode )
	{
		return;
	}
	placeMode = want;
	if( roomBlock == NULL )
	{
		return;
	}
	const int numAll = want ? acoustics->NumOpeningsAll() : 0;
	const sndBakeOpening_t* more = ( numAll > 0 ) ? acoustics->GetOpeningAll( 0 ) : NULL;
	SndRoomFlood_BuildGraph( acoustics->GetOpenings(), numRoomOpeningsBase, numRouteRooms, *roomGraph, more, numAll );
	numRoomOpenings = numRoomOpeningsBase + ( ( more != NULL ) ? numAll : 0 );
	roomFlood->maxLabels = want ? SND_ROOMFLOOD_MAX_LABELS : SND_ROOMFLOOD_LABELS_OFF;
	roomFlood->numLabels = 0;
	roomFlood->numHeap = 0;
	roomFlood->capHit = false;
	roomFlood->startRoom = -1;
	roomFloodP = -1;
	roomFloodStamp = 0;
	roomReachedP = -1;
	memset( roomReach, 0, ( size_t )numRouteRooms );
	roomFloodGen = ( roomFloodGen + 1u != 0u ) ? roomFloodGen + 1u : 1u;
	//puncho start - NPB r1: (items 1, 13; stage C's C3) a door's opening takes its portal's own plane and winding, the door's whole
	// frame, its area the bake's: a double door's two records have one opening each since A-r1, from its crossings or from its plugs,
	// and the two planes need not agree (portal 34's: x -1572 and a diagonal through -1677.5 -77.5), so past one and short of the
	// other his room flickered between the two rooms through the doorway. Oriented as the edge (its normal into the room listing it)
	const sndPortalEdge_t* portalEdges = acoustics->GetEdges();
	for( int e = 0; want && e < roomGraph->numEdges; e++ )
	{
		const int d = roomGraph->door[e];
		if( d < 0 || d >= numDoorEdges || doorEdge[d] < 0 || UsedDoor( d ) < 0 )	//puncho - NPC: (C3) a shadowed twin's opening too
		{
			continue;
		}
		const sndPortalEdge_t& pe = portalEdges[doorEdge[d]];
		const idWinding& w = *pe.w;
		const int numPoints = Min( w.GetNumPoints(), SND_ROUTE_MAX_POINTS );
		if( numPoints < 3 )
		{
			continue;
		}
		sndRouteEdge_t& q = roomGraph->edges[e];
		const idVec3 n = pe.plane.Normal();
		const bool flip = ( n.x * q.normal[0] + n.y * q.normal[1] + n.z * q.normal[2] ) < 0.0f;
		for( int k = 0; k < 3; k++ )
		{
			q.normal[k] = flip ? -n[k] : n[k];
		}
		for( int p = 0; p < SND_ROUTE_MAX_POINTS; p++ )
		{
			const int from = flip ? numPoints - 1 - p : p;
			for( int k = 0; k < 3; k++ )
			{
				q.points[p][k] = ( p < numPoints ) ? w[from][k] : 0.0f;
			}
		}
		q.numPoints = numPoints;
		roomGraph->planeDist[e] = -( q.points[0][0] * q.normal[0] + q.points[0][1] * q.normal[1] + q.points[0][2] * q.normal[2] );
	}
	//puncho end
}

// the nearest point of edge e's winding to p and its squared distance (SndRoomFlood_Nearest)
static ID_INLINE float SndPlace_Nearest( const sndRoomFloodGraph_t& g, const int e, const float p[3], float out[3] )
{
	SndRoomFlood_Nearest( g.edges[e], g.planeDist[e], p, out );
	const float d[3] = { p[0] - out[0], p[1] - out[1], p[2] - out[2] };
	return d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
}

/*
========================
idSoundOcclusion::PlaceCorrect

B1 step 2. An edge in label's list has its normal into label, so a point with normal . p + d below 0 lies on the other room's
side of that opening's plane. Of the openings it lies beyond, within 320 units of the winding for the listener (160 for a
sound), the nearest names the room; with none, label. The listener's caller then needs PlaceEdgeClear
========================
*/
//puncho - NPB r1: (AXNPB-N-5) every such opening, nearest first (a tie the one listed last, as the single best was), at most max;
// the listener's leave out a shut door's (AXNPB-C-2). The caller names the room across the first it takes, and corrects again from
// that room (item 13: PlaceCorrectChain, the listener's PlaceListener)
int idSoundOcclusion::PlaceCorrect( const int label, const float pos[3], const bool listener, int* edges, const int max ) const
{
	if( !RoomFloodOn() || label < 0 || label >= numRouteRooms || max <= 0 )
	{
		return 0;
	}
	const float reach = listener ? 320.0f : 160.0f;
	float keptSqr[4];
	const int keep = Min( max, 4 );
	int count = 0;
	for( int e = roomGraph->roomEdges[2 * label], end = e + roomGraph->roomEdges[2 * label + 1]; e < end; e++ )
	{
		const sndRouteEdge_t& q = roomGraph->edges[e];
		if( q.otherArea < 0 || q.otherArea >= numRouteRooms || q.otherArea == label || ( listener && RoomEdgeShut( e ) ) )
		{
			continue;
		}
		const float side = q.normal[0] * pos[0] + q.normal[1] * pos[1] + q.normal[2] * pos[2] + roomGraph->planeDist[e];
		if( !( side < 0.0f ) )
		{
			continue;
		}
		float nearest[3];
		const float distSqr = SndPlace_Nearest( *roomGraph, e, pos, nearest );
		if( !( distSqr <= reach * reach ) )
		{
			continue;
		}
		// before every kept one at least as far (the single best's <=)
		int at = count;
		while( at > 0 && distSqr <= keptSqr[at - 1] )
		{
			at--;
		}
		if( at >= keep )
		{
			continue;
		}
		for( int k = Min( count, keep - 1 ); k > at; k-- )
		{
			edges[k] = edges[k - 1];
			keptSqr[k] = keptSqr[k - 1];
		}
		edges[at] = e;
		keptSqr[at] = distSqr;
		count = Min( count + 1, keep );
	}
	return count;
}

/*
========================
idSoundOcclusion::PlaceCorrectChain

//puncho - NPB r1: (item 13, NPA-r1's departure 3) a sound's correction, chained: the room past the planes it lies beyond, whatever
the bake kept of two openings at one doorway. Where the far side of a doorway is two rooms, the small one the doorway is cut into
and the large one past it, the bake keeps one of the two openings: past the kept one's plane a point is named its room, and from
that room the plane of the opening between the two names the right one. A step a room, at most 3, never back to a room already named
========================
*/
int idSoundOcclusion::PlaceCorrectChain( const int label, const float pos[3] ) const
{
	int room = label;
	int named[4] = { label, -1, -1, -1 };
	for( int step = 0; step < 3; step++ )
	{
		int edge = -1;
		if( PlaceCorrect( room, pos, false, &edge, 1 ) <= 0 )
		{
			break;
		}
		const int across = EdgeFarRoom( edge );
		bool seen = ( across < 0 );
		for( int k = 0; k <= step && !seen; k++ )
		{
			seen = ( named[k] == across );
		}
		if( seen )
		{
			break;
		}
		room = across;
		named[step + 1] = room;
	}
	return room;
}

/*
========================
idSoundOcclusion::PlaceEdgeClear

One trace (SndStatics_Translation: model 0 and the placed statics) from pos to the winding's point nearest it, moved 2 units
toward the winding's mean point so a jamb's own face does not end it
========================
*/
bool idSoundOcclusion::PlaceEdgeClear( const int edge, const idVec3& pos ) const
{
	if( !RoomFloodOn() || edge < 0 || edge >= roomGraph->numEdges || acoustics == NULL )
	{
		return false;
	}
	const sndRouteEdge_t& q = roomGraph->edges[edge];
	float nearest[3];
	SndPlace_Nearest( *roomGraph, edge, pos.ToFloatPtr(), nearest );
	idVec3 mean( 0.0f, 0.0f, 0.0f );
	for( int i = 0; i < q.numPoints; i++ )
	{
		mean += idVec3( q.points[i][0], q.points[i][1], q.points[i][2] );
	}
	mean /= ( float )Max( q.numPoints, 1 );
	idVec3 to( nearest[0], nearest[1], nearest[2] );
	idVec3 in = mean - to;
	const float length = in.Normalize();
	to += in * Min( length, 2.0f );
	trace_t trace;
	SndStatics_Translation( trace, pos, to, acoustics );
	return trace.fraction >= 1.0f && !ShutDoorCrossed( pos, to, NULL );	//puncho - NPB r1: (AXNPB-C-2) nor a shut door across it
}

/*
========================
idSoundOcclusion::PlaceHoldPast

//puncho - NPB r1: (AXNPB-O-1) B2's hysteresis on one opening alone: of the openings between from and to within 320 units of pos
(an edge in from's list leading to to, its normal into from), the one whose winding is nearest pos, the one he crossed. Every
opening between the two was read before, so where two rooms share two doorways he stayed in the room he left until 8 units past the
plane of the doorway he did not take, up to 8 m in. (Item 13) crossEdge, the opening his P was crossed into from by a chain of
corrections (listed in the room it was crossed from, which is to): its plane holds too (its normal into to: past into to is its side)
========================
*/
float idSoundOcclusion::PlaceHoldPast( const int from, const int to, const float pos[3], int& edge, const int chainEdge, const int crossEdge ) const
{
	edge = -1;
	if( !RoomFloodOn() || from < 0 || from >= numRouteRooms || to < 0 || to >= numRouteRooms )
	{
		return 0.0f;
	}
	float bestSqr = 320.0f * 320.0f;
	float past = 0.0f;
	for( int e = roomGraph->roomEdges[2 * from], end = e + roomGraph->roomEdges[2 * from + 1]; e < end; e++ )
	{
		if( roomGraph->edges[e].otherArea != to )
		{
			continue;
		}
		const sndRouteEdge_t& q = roomGraph->edges[e];
		float nearest[3];
		const float distSqr = SndPlace_Nearest( *roomGraph, e, pos, nearest );
		if( distSqr <= bestSqr )
		{
			bestSqr = distSqr;
			edge = e;
			past = -( q.normal[0] * pos[0] + q.normal[1] * pos[1] + q.normal[2] * pos[2] + roomGraph->planeDist[e] );
		}
	}
	// the extra openings (a chain's first, listed in from; a crossing's, listed in to): past into to is minus the side for one listed in
	// from, the side for one listed in to (the normal points into the room listing it)
	const int extras[2] = { chainEdge, crossEdge };
	for( int k = 0; k < 2; k++ )
	{
		const int e = extras[k];
		const int listedIn = EdgeNearRoom( e );
		if( e < 0 || e >= roomGraph->numEdges || ( listedIn != from && listedIn != to ) )
		{
			continue;
		}
		const sndRouteEdge_t& q = roomGraph->edges[e];
		float nearest[3];
		const float distSqr = SndPlace_Nearest( *roomGraph, e, pos, nearest );
		if( distSqr <= bestSqr )
		{
			bestSqr = distSqr;
			edge = e;
			const float side = q.normal[0] * pos[0] + q.normal[1] * pos[1] + q.normal[2] * pos[2] + roomGraph->planeDist[e];
			past = ( listedIn == from ) ? -side : side;
		}
	}
	return past;
}

//puncho - NPB r1: (item 13) the room listing a graph edge (the reverse edge's far room) and the room it leads to
int idSoundOcclusion::EdgeNearRoom( const int edge ) const
{
	return ( roomGraph != NULL && edge >= 0 && edge < roomGraph->numEdges ) ? roomGraph->edges[roomGraph->reverse[edge]].otherArea : -1;
}

int idSoundOcclusion::EdgeFarRoom( const int edge ) const
{
	return ( roomGraph != NULL && edge >= 0 && edge < roomGraph->numEdges ) ? roomGraph->edges[edge].otherArea : -1;
}

/*
========================
idSoundOcclusion::RefreshShutDoors

//puncho - NPB r1: (AXNPB-C-2; stage C's C3) the shut doors as the place traces and the dry's rays read them: each used BAK_DOORS
record whose portal is shut (SND_OCC_SHUT_BITS, PrepareRoomFlood's door rule), by the first portal edge naming it. The states are
this update's (ListenerPass reads them before the reverb's update); none while the place switch is off
========================
*/
void idSoundOcclusion::RefreshShutDoors()
{
	numShutDoors = 0;
	if( !RoomFloodOn() || !placeMode || acoustics == NULL || doorEdge == NULL )
	{
		return;
	}
	const uint8* states = acoustics->GetPortalStates();
	const int numDoors = Min( numDoorEdges, acoustics->NumDoors() );
	for( int d = 0; d < numDoors; d++ )
	{
		if( doorEdge[d] >= 0 && acoustics->GetDoorUse( d ) == SND_DOOR_USED && ( states[acoustics->GetDoors()[d].portal] & SND_OCC_SHUT_BITS ) != 0 )
		{
			shutDoors[numShutDoors++] = doorEdge[d];
		}
	}
	// B8: hash ALL shut doors (FNV-1a), never truncating at 64 entries.
	uint32 h = 2166136261u;
	for( int i = 0; i < numShutDoors; i++ )
	{
		h = ( h ^ ( uint32 )shutDoors[i] ) * 16777619u;
	}
	if( numShutDoors != numShutDoorsLast || h != shutDoorsHash )
	{
		// Record up to SND_SHUT_DIFF_MAX toggled door edges so RefreshWalls can selectively invalidate intersecting memo entries.
		if( numShutDoorsPrev < 0 || numShutDoorsPrev > 64 || numShutDoors > 64 )
		{
			shutChangedOverflow = true;
		}
		else if( !shutChangedOverflow )
		{
			const auto RecordChanged = [&]( const int edge )
			{
				for( int k = 0; k < numShutChanged; k++ )
				{
					if( shutChangedEdges[k] == edge ) { return; }
				}
				if( numShutChanged < SND_SHUT_DIFF_MAX )
				{
					shutChangedEdges[numShutChanged++] = edge;
				}
				else
				{
					shutChangedOverflow = true;
				}
			};
			for( int i = 0; i < numShutDoors && !shutChangedOverflow; i++ )
			{
				bool found = false;
				for( int j = 0; j < numShutDoorsPrev; j++ )
				{
					if( shutDoorsPrev[j] == shutDoors[i] ) { found = true; break; }
				}
				if( !found ) { RecordChanged( shutDoors[i] ); }
			}
			for( int j = 0; j < numShutDoorsPrev && !shutChangedOverflow; j++ )
			{
				bool found = false;
				for( int i = 0; i < numShutDoors; i++ )
				{
					if( shutDoors[i] == shutDoorsPrev[j] ) { found = true; break; }
				}
				if( !found ) { RecordChanged( shutDoorsPrev[j] ); }
			}
		}
		if( numShutDoors <= 64 )
		{
			for( int i = 0; i < numShutDoors; i++ )
			{
				shutDoorsPrev[i] = shutDoors[i];
			}
		}
		numShutDoorsPrev = numShutDoors;
		shutSerial++;
		numShutDoorsLast = numShutDoors;
		shutDoorsHash = h;
	}
}

/*
========================
idSoundOcclusion::ShutDoorCrossed

//puncho - NPB r1: (AXNPB-C-2; C3) a and b on two sides of a shut door's plane, the crossing inside its winding (the frame's whole
aperture, no cut corners). When skipNearEnds is true (portal-anchored checks), crossings within 0.5 u of either end are ignored;
when false (WallRay / ShutDoorBlocked), crossings right up to the listener or source still block (fixes B2 2-unit leak).
========================
*/
bool idSoundOcclusion::ShutDoorCrossed( const idVec3& a, const idVec3& b, float lossDb[3], const int* gather, const int numGather,
										const bool skipNearEnds ) const
{
	if( numShutDoors <= 0 )
	{
		return false;
	}
	const sndPortalEdge_t* portalEdges = acoustics->GetEdges();
	idBounds segment;
	segment.Clear();
	segment.AddPoint( a );
	segment.AddPoint( b );
	bool crossed = false;
	const int count = ( gather != NULL ) ? numGather : numShutDoors;	//puncho - NPC: (C3) a leg's gathered doors, else all
	const float endSkipSqr = skipNearEnds ? 0.25f : 0.0f;
	for( int i = 0; i < count; i++ )
	{
		const sndPortalEdge_t& q = portalEdges[shutDoors[( gather != NULL ) ? gather[i] : i]];
		if( !q.bounds.Expand( 1.0f ).IntersectsBounds( segment ) )
		{
			continue;
		}
		const float da = q.plane.Distance( a );
		const float db = q.plane.Distance( b );
		if( !( ( da > 0.0f && db < 0.0f ) || ( da < 0.0f && db > 0.0f ) ) )
		{
			continue;
		}
		const idVec3 x = a + ( da / ( da - db ) ) * ( b - a );
		if( ( skipNearEnds && ( ( x - a ).LengthSqr() < endSkipSqr || ( x - b ).LengthSqr() < endSkipSqr ) ) ||
				!q.w->PointInside( q.plane.Normal(), x, 0.0f ) )
		{
			continue;
		}
		crossed = true;
		if( lossDb == NULL )
		{
			return true;
		}
		const sndBakeDoor_t& door = acoustics->GetDoors()[q.door];
		for( int k = 0; k < 3; k++ )
		{
			lossDb[k] += door.lossDb[k];
		}
	}
	return crossed;
}

bool idSoundOcclusion::ShutDoorBlocked( const void* context, const idVec3& a, const idVec3& b )
{
	return static_cast< const idSoundOcclusion* >( context )->ShutDoorCrossed( a, b, NULL, NULL, 0, false );
}

// a graph edge whose opening is a used door's, its portal shut (PrepareRoomFlood's rule)
bool idSoundOcclusion::RoomEdgeShut( const int edge ) const
{
	if( roomGraph == NULL || edge < 0 || edge >= roomGraph->numEdges || acoustics == NULL )
	{
		return false;
	}
	const int d = UsedDoor( roomGraph->door[edge] );	//puncho - NPC: (C3) a shadowed twin's opening as its portal's door
	return d >= 0 && ( acoustics->GetPortalStates()[acoustics->GetDoors()[d].portal] & SND_OCC_SHUT_BITS ) != 0;
}

/*
========================
idSoundOcclusion::UsedDoor

//puncho - NPC: (C3) the used record on a door record's portal (snd_occlusion.h)
========================
*/
int idSoundOcclusion::UsedDoor( const int door ) const
{
	if( acoustics == NULL || door < 0 || door >= acoustics->NumDoors() )
	{
		return -1;
	}
	const sndDoorUse_t use = acoustics->GetDoorUse( door );
	if( use == SND_DOOR_USED )
	{
		return door;
	}
	if( use != SND_DOOR_SHADOWED || !placeMode || doorEdge == NULL || door >= numDoorEdges || doorEdge[door] < 0 )
	{
		return -1;
	}
	const int u = acoustics->GetEdges()[doorEdge[door]].door;
	return ( u >= 0 && u < acoustics->NumDoors() && acoustics->GetDoorUse( u ) == SND_DOOR_USED ) ? u : -1;
}

/*
========================
idSoundOcclusion::RoomPlaceWeights

B4: e_r = max over P's openings o into r of 1 - dist( L, winding_o ) / width, in 0..1; the first max edges of P read
========================
*/
int idSoundOcclusion::RoomPlaceWeights( const int P, const float L[3], const float width, const float hold, int* rooms, float* weights,
										 const int max, const int crossEdge ) const
{
	if( !RoomFloodOn() || P < 0 || P >= numRouteRooms || !( width > 0.0f ) )
	{
		return 0;
	}
	//puncho - NPB: every opening of P measured (the cavern's room has 23), at most max rooms kept: those with e above 0 lie within
	// W of him, a few at most
	int count = 0;
	const int first = roomGraph->roomEdges[2 * P];
	const int end = first + roomGraph->roomEdges[2 * P + 1];
	//puncho - NPB r1: P's own openings, then (item 13) the opening his P was crossed into by (listed in the room it was crossed from:
	// that room weighs by it); a shut door's opening weighs nothing (AXNPB-C-2)
	const bool crossed = ( crossEdge >= 0 && crossEdge < roomGraph->numEdges );
	for( int k = first; k < end + ( crossed ? 1 : 0 ) && count < max; k++ )
	{
		const bool own = ( k < end );
		const int e = own ? k : crossEdge;
		const int r = own ? roomGraph->edges[e].otherArea : EdgeNearRoom( e );
		if( r < 0 || r >= numRouteRooms || r == P || RoomEdgeShut( e ) )
		{
			continue;
		}
		float nearest[3];
		const float dist = sqrtf( SndPlace_Nearest( *roomGraph, e, L, nearest ) );
		const float weight = 1.0f - Max( dist - hold, 0.0f ) / width;	//puncho - NPB: 1 inside the hysteresis' band
		if( !( weight > 0.0f ) )
		{
			continue;
		}
		int at = 0;
		while( at < count && rooms[at] != r )
		{
			at++;
		}
		if( at == count )
		{
			rooms[count] = r;
			weights[count++] = Min( weight, 1.0f );
		}
		else
		{
			weights[at] = Max( weights[at], Min( weight, 1.0f ) );
		}
	}
	return count;
}

/*
========================
idSoundOcclusion::RoomEdgeDoorLoss

//puncho - NPE: (NP-DESIGN r2 section 7) opening's current door loss read straight from GetPortalStates()
(already refreshed by ListenerPass before reverb.Update) so xC is exact on the frame a door opens or shuts.
========================
*/
float idSoundOcclusion::RoomEdgeDoorLoss( const int edge, float lossDb3[3] ) const
{
	if( lossDb3 != NULL )
	{
		lossDb3[0] = lossDb3[1] = lossDb3[2] = 0.0f;
	}
	if( roomGraph == NULL || edge < 0 || edge >= roomGraph->numEdges || acoustics == NULL )
	{
		return 0.0f;
	}
	const int d = UsedDoor( roomGraph->door[edge] );
	if( d < 0 )
	{
		return 0.0f;
	}
	const sndBakeDoor_t& door = acoustics->GetDoors()[d];
	if( ( acoustics->GetPortalStates()[door.portal] & SND_OCC_SHUT_BITS ) == 0 )
	{
		return 0.0f;
	}
	const float maxLossRead = s_occlusionMaxLossDb.GetFloat();
	const float maxLoss = ( SndWall_Finite( maxLossRead ) && maxLossRead >= 0.0f ) ? maxLossRead : 60.0f;
	const float d0 = Min( Max( door.lossDb[0], 0.0f ), maxLoss );
	if( lossDb3 != NULL )
	{
		lossDb3[0] = d0;
		lossDb3[1] = Min( Max( door.lossDb[1], 0.0f ), maxLoss );
		lossDb3[2] = Min( Max( door.lossDb[2], 0.0f ), maxLoss );
	}
	return d0;
}

/*
========================
idSoundOcclusion::RoomSpillOpening

//puncho - NPE: finds the nearest open opening (and nearest shut opening) of P within width + hold of L.
Matches RoomPlaceWeights's exact domain so nearOpenRoom never drops while e_z > 0; applies spatial hysteresis
of `hold` units (8 u) to holdRoom so hovering on the bisector of two nearby doorways never ping-pongs.
========================
*/
void idSoundOcclusion::RoomSpillOpening( const int P, const float L[3], const float width, const float hold, const int crossEdge,
		const int holdRoom, const bool holdFromBand, int& nearOpenRoom, int& nearOpenEdge, int& nearShutRoom, int& nearShutEdge ) const
{
	nearOpenRoom = nearOpenEdge = nearShutRoom = nearShutEdge = -1;
	if( !RoomFloodOn() || P < 0 || P >= numRouteRooms || !( width > 0.0f ) )
	{
		return;
	}
	float bestOpenDist = idMath::INFINITUM;
	float bestShutDist = idMath::INFINITUM;
	float holdOpenDist = idMath::INFINITUM;
	int holdOpenEdge = -1;
	bool holdOpenInBand = false;
	float holdShutDist = idMath::INFINITUM;
	int holdShutEdge = -1;
	bool holdShutInBand = false;
	const int first = roomGraph->roomEdges[2 * P];
	const int end = first + roomGraph->roomEdges[2 * P + 1];
	const bool crossed = ( crossEdge >= 0 && crossEdge < roomGraph->numEdges );
	for( int k = first; k < end + ( crossed ? 1 : 0 ); k++ )
	{
		const bool own = ( k < end );
		const int e = own ? k : crossEdge;
		const int r = own ? roomGraph->edges[e].otherArea : EdgeNearRoom( e );
		if( r < 0 || r >= numRouteRooms || r == P )
		{
			continue;
		}
		float nearest[3];
		const float dist = sqrtf( SndPlace_Nearest( *roomGraph, e, L, nearest ) );
		const bool inBand = ( 1.0f - Max( dist - hold, 0.0f ) / width ) > 0.0f;
		const bool inHoldMargin = ( r == holdRoom && holdFromBand && ( 1.0f - Max( dist - 2.0f * hold, 0.0f ) / width ) > 0.0f );
		if( !inBand && !inHoldMargin )
		{
			continue;
		}
		if( RoomEdgeShut( e ) )
		{
			if( r == holdRoom && ( ( inBand && !holdShutInBand ) || ( inBand == holdShutInBand && dist < holdShutDist ) ) )
			{
				holdShutDist = dist;
				holdShutEdge = e;
				holdShutInBand = inBand;
			}
			if( inBand && ( dist < bestShutDist || ( dist == bestShutDist && ( nearShutRoom < 0 || r < nearShutRoom ) ) ) )
			{
				bestShutDist = dist;
				nearShutRoom = r;
				nearShutEdge = e;
			}
		}
		else
		{
			if( r == holdRoom && ( ( inBand && !holdOpenInBand ) || ( inBand == holdOpenInBand && dist < holdOpenDist ) ) )
			{
				holdOpenDist = dist;
				holdOpenEdge = e;
				holdOpenInBand = inBand;
			}
			if( inBand && ( dist < bestOpenDist || ( dist == bestOpenDist && ( nearOpenRoom < 0 || r < nearOpenRoom ) ) ) )
			{
				bestOpenDist = dist;
				nearOpenRoom = r;
				nearOpenEdge = e;
			}
		}
	}
	// An out-of-band margin hold only prevents branch 1 <-> 2 ping-pong when no other opening is genuinely in-band (e > 0).
	if( holdOpenEdge >= 0 && ( nearOpenRoom < 0 || ( holdOpenInBand && bestOpenDist >= holdOpenDist - hold ) ) )
	{
		nearOpenRoom = holdRoom;
		nearOpenEdge = holdOpenEdge;
	}
	if( holdShutEdge >= 0 && ( nearShutRoom < 0 || ( holdShutInBand && bestShutDist >= holdShutDist - hold ) ) )
	{
		nearShutRoom = holdRoom;
		nearShutEdge = holdShutEdge;
	}
}

/*
========================
idSoundOcclusion::RoomDirectEdge

//puncho - NPE: resolves geometry and door loss for a direct edge between P and targetRoom (either preferredEdge
when valid, or the strongest opening P -> targetRoom maximizing (area / (area + 2*pi*d^2)) * 10^(-doorLoss/10)).
========================
*/
int idSoundOcclusion::RoomDirectEdge( const int P, const int targetRoom, const float L[3], const int crossEdge, const int preferredEdge,
									  float& outAreaM2, float outNearest[3], float& outRadius, float& outDistM, float outDoorLoss3[3] ) const
{
	outAreaM2 = 0.0f;
	outNearest[0] = outNearest[1] = outNearest[2] = 0.0f;
	outRadius = 0.0f;
	outDistM = 0.0f;
	outDoorLoss3[0] = outDoorLoss3[1] = outDoorLoss3[2] = 0.0f;
	if( !RoomFloodOn() || P < 0 || P >= numRouteRooms || targetRoom < 0 || targetRoom >= numRouteRooms || targetRoom == P )
	{
		return -1;
	}
	int chosen = -1;
	if( preferredEdge >= 0 && preferredEdge < roomGraph->numEdges )
	{
		const int nearR = EdgeNearRoom( preferredEdge );
		const int farR = EdgeFarRoom( preferredEdge );
		if( ( nearR == P && farR == targetRoom ) || ( nearR == targetRoom && farR == P ) ||
				( preferredEdge == crossEdge && nearR == targetRoom ) )
		{
			chosen = preferredEdge;
		}
	}
	if( chosen < 0 )
	{
		float bestScore = -1.0f;
		const int first = roomGraph->roomEdges[2 * P];
		const int end = first + roomGraph->roomEdges[2 * P + 1];
		const bool crossed = ( crossEdge >= 0 && crossEdge < roomGraph->numEdges );
		for( int k = first; k < end + ( crossed ? 1 : 0 ); k++ )
		{
			const bool own = ( k < end );
			const int e = own ? k : crossEdge;
			const int r = own ? roomGraph->edges[e].otherArea : EdgeNearRoom( e );
			if( r != targetRoom )
			{
				continue;
			}
			const sndRouteEdge_t& q = roomGraph->edges[e];
			float nearPt[3];
			const float distM = sqrtf( SndPlace_Nearest( *roomGraph, e, L, nearPt ) ) * DOOM_TO_METERS;
			const float doorDb = RoomEdgeDoorLoss( e );
			const float area = Max( q.areaM2, 0.0f );
			const float denom = area + 6.2831853f * distM * distM;
			const float score = ( denom > 0.0f ? area / denom : 0.0f ) * ( doorDb > 0.0f ? powf( 10.0f, -0.1f * doorDb ) : 1.0f );
			if( chosen < 0 || score > bestScore )
			{
				bestScore = score;
				chosen = e;
			}
		}
	}
	if( chosen < 0 )
	{
		return -1;
	}
	const sndRouteEdge_t& q = roomGraph->edges[chosen];
	outAreaM2 = q.areaM2;
	outDistM = sqrtf( SndPlace_Nearest( *roomGraph, chosen, L, outNearest ) ) * DOOM_TO_METERS;
	float maxR2 = 0.0f;
	for( int i = 0; i < q.numPoints; i++ )
	{
		const float dx = q.points[i][0] - outNearest[0];
		const float dy = q.points[i][1] - outNearest[1];
		const float dz = q.points[i][2] - outNearest[2];
		maxR2 = Max( maxR2, dx * dx + dy * dy + dz * dz );
	}
	outRadius = sqrtf( maxR2 );
	RoomEdgeDoorLoss( chosen, outDoorLoss3 );
	return chosen;
}
//puncho end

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
		//puncho start - NPB: (cost) under s_acousticPlace the room's last resolution on this flood with these inputs (bit for bit)
		// answers again: the core reads only labels below the range, which no later extension of one flood changes
		const float memoHeld[3] = { hasHeld && heldDir != NULL ? heldDir[0] : 0.0f, hasHeld && heldDir != NULL ? heldDir[1] : 0.0f,
									hasHeld && heldDir != NULL ? heldDir[2] : 0.0f };
		//puncho - NPB r1: (AXNPB-C-5) a trace asked (the preparation's evidence, every build but retail) no longer turns it off: a hit
		// fills the trace with the input as made (its candidates and range: the same flood and range give the same) and the result kept
		sndRoomRouteMemo_t* const memo = ( placeMode && roomRouteMemo != NULL && acoustics->IsArmed() ) ? &roomRouteMemo[zone] : NULL;
		const bool memoHit = ( memo != NULL && memo->gen == roomFloodGen && memo->hasHeld == ( hasHeld ? 1 : 0 ) && memo->aperture == aperture &&
							   memo->range == rangeUnits && memcmp( memo->listener, listener, sizeof( memo->listener ) ) == 0 &&
							   memcmp( memo->heldDir, memoHeld, sizeof( memoHeld ) ) == 0 );
		roomMemoAsks += ( memo != NULL ) ? 1u : 0u;		//puncho - NPB r1: the print's counts
		roomMemoHits += memoHit ? 1u : 0u;
		if( memoHit && trace == NULL )
		{
			out = memo->out;
			return out.valid != 0;
		}
		//puncho end
		//puncho - PB3r1 (AXPB3P-2): the flood popped as far as this range first (resumed, never redone): every label below
		// it is then what one whole flood would have settled, and the core passes only those (dist < range)
		//puncho - NPB r1: a memo hit made this extension already (the same flood and range): it returns at once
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
		//puncho - NPB r1: (AXNPB-C-5) the kept output for a hit (only with a trace asked reaches here)
		const int roomResult = memoHit ? memo->result : SndRoute_Resolve( in, out );
		if( memoHit )
		{
			out = memo->out;
		}
		//puncho - NPB: (cost) kept for the next ask on this flood
		if( memo != NULL && !memoHit )
		{
			memo->gen = roomFloodGen;
			memo->hasHeld = hasHeld ? 1 : 0;
			memo->result = roomResult;
			memcpy( memo->listener, listener, sizeof( memo->listener ) );
			memcpy( memo->heldDir, memoHeld, sizeof( memoHeld ) );
			memo->aperture = aperture;
			memo->range = rangeUnits;
			memo->out = out;
		}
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

//puncho start - CR45 (CR4, CR5; R6, R7, DR-793)
/*
========================
idSoundOcclusion::RouteExit

The exit a room's route leaves by and where it enters P, read from the flood that resolved it (the room flood where
RoomFloodRoutes( zone ), else the snapshot), so only right after its ResolveZoneRoute, while those labels are the ones it
read. The exit: the strongest group's label, its point (the doorway point nearest the listener's path, W's leg), its
edge's area and the edge itself (the winding n is measured to, R7). The entry (R6): its parents walked, at most
SND_ROUTE_MAX_HOPS, to the first label whose exit edge enters P's group (the room flood: P itself, its root), that label's
dist; a chain that never enters it (P lagging the listener's area) ends at its root. False with no valid exit
========================
*/
bool idSoundOcclusion::RouteExit( const int zone, const sndRouteOut_t& route, const int P, sndRouteExit_t& out ) const
{
	memset( &out, 0, sizeof( out ) );
	out.edge = -1;
	if( route.valid == 0 || P < 0 || P >= numRouteRooms )
	{
		return false;
	}
	const bool viaRooms = RoomFloodRoutes( zone );
	const sndRouteLabel_t* labels = viaRooms ? roomFlood->labels : snapshot;
	const int numLabels = viaRooms ? roomFlood->numLabels : snapshotLabels;
	const sndRouteEdge_t* edges = viaRooms ? roomGraph->edges : routeEdges;
	const int numEdges = viaRooms ? roomGraph->numEdges : numRouteEdges;
	const int into = viaRooms ? P : RoomGroup( P );
	if( labels == NULL || edges == NULL || route.label < 0 || route.label >= numLabels )
	{
		return false;
	}
	const sndRouteLabel_t& exit = labels[route.label];
	if( exit.exitEdge < 0 || exit.exitEdge >= numEdges )
	{
		return false;
	}
	const sndRouteLabel_t* entry = &exit;
	int at = route.label;
	for( int hop = 0; hop < SND_ROUTE_MAX_HOPS && at >= 0 && at < numLabels; hop++ )
	{
		entry = &labels[at];
		const int edge = entry->exitEdge;
		const int other = ( edge >= 0 && edge < numEdges ) ? edges[edge].otherArea : -1;
		const int group = viaRooms ? other : ( ( other >= 0 && other < numAreas ) ? zoneOfArea[other] : -1 );
		if( group == into && into >= 0 )
		{
			break;
		}
		at = entry->parent;
	}
	for( int k = 0; k < 3; k++ )
	{
		out.point[k] = exit.point[k];
	}
	out.areaM2 = edges[exit.exitEdge].areaM2;
	out.entryM = entry->dist * SND_ROUTE_UNITS_TO_M;
	out.edge = viaRooms ? -2 - exit.exitEdge : exit.exitEdge;
	//puncho - CR45 r1 (F3, AXCR45B-O-2): the winding's farthest kept point from the exit's point: a sound r from the point is at
	// least r - radius from the winding, so n's search is skipped where that bound leaves n nothing to add
	const sndRouteEdge_t& q = edges[exit.exitEdge];
	float far2 = 0.0f;
	for( int i = 0; i < q.numPoints; i++ )
	{
		const float d[3] = { q.points[i][0] - out.point[0], q.points[i][1] - out.point[1], q.points[i][2] - out.point[2] };
		far2 = Max( far2, d[0] * d[0] + d[1] * d[1] + d[2] * d[2] );
	}
	out.radius = sqrtf( far2 );
	return SndFloatsFinite( out.point, ( int )sizeof( out.point ) ) && SndRoomSend_Finite( out.areaM2 ) && SndRoomSend_Finite( out.entryM ) &&
		   out.entryM >= 0.0f && SndRoomSend_Finite( out.radius );
}

// R7: the squared units from p to the winding of the edge RouteExit named (>= 0 the edge cache's, <= -2 the room flood's,
// -2 - e), its nearest point as the room flood finds one (SndRoomFlood_Nearest, the plane from its first point); -1 for -1
// or an edge out of range
float idSoundOcclusion::ExitDistanceSq( const int edge, const float p[3] ) const
{
	const int e = -2 - edge;
	const sndRouteEdge_t* q = ( edge >= 0 ) ? ( ( routeEdges != NULL && edge < numRouteEdges ) ? &routeEdges[edge] : NULL ) :
							  ( ( roomGraph != NULL && e >= 0 && e < roomGraph->numEdges ) ? &roomGraph->edges[e] : NULL );
	if( q == NULL || q->numPoints < 3 )
	{
		return -1.0f;
	}
	//puncho - CR45 r1 (F3, AXCR45B-C-3, -N-3): the room flood's own plane distance; the edge cache's from its first point
	const float planeDist = ( edge >= 0 ) ? -( q->points[0][0] * q->normal[0] + q->points[0][1] * q->normal[1] + q->points[0][2] * q->normal[2] ) :
							roomGraph->planeDist[e];
	float nearest[3];
	SndRoomFlood_Nearest( *q, planeDist, p, nearest );
	const float d[3] = { p[0] - nearest[0], p[1] - nearest[1], p[2] - nearest[2] };
	return d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
}
//puncho end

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
	if( !RoomFloodOn() )	//puncho - NPB: a block for A's openings alone is dark while the switch is off
	{
		return;
	}
	//puncho - NPB: the pool's use, for the gate (the last flood's labels, a full one counted)
	roomFloodMost = Max( roomFloodMost, roomFlood->numLabels );
	roomFloodFull += roomFlood->capHit ? 1 : 0;
	//puncho - PB3r1 (AXPB3P-2): the resolutions pop the flood (ResolveZoneRoute), so a full pool is seen here, at the next one
	if( roomFlood->capHit && !roomFloodWarned )
	{
		roomFloodWarned = true;
		common->DWarning( "sound routes: %s: the room flood stopped at its %d labels", acoustics->GetMapName(),
						  ( roomFlood->maxLabels > 0 ) ? roomFlood->maxLabels : SND_ROOMFLOOD_LABELS_OFF );	//puncho - NPB: its own cap
	}
	const int start = ( P >= 0 && P < numRouteRooms && acoustics->IsArmed() ) ? P : -1;
	//puncho - PB3r1 (AXPB3P-3): whether P holds a probe in the listener's area, before the key: the seed is then the listener
	// and reads no area label, so the requested range, which grows within one flood, is left out of the key (it reran a
	// flood that could not change). One stamp is one listener's area, so inArea cannot change under the same key
	//puncho - NPB: (B3) under s_acousticPlace P is the listener's own room by place: the flood is seeded at him, never carried on
	bool inArea = placeMode;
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
		//puncho - NPC: (C3) a shadowed twin's opening (place on) shut and charged as its portal's used door: it leaked the whole loss
		const int d = UsedDoor( roomGraph->door[e] );
		const bool shut = d >= 0 && ( states[acoustics->GetDoors()[d].portal] & SND_OCC_SHUT_BITS ) != 0;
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
	roomFloodGen = ( roomFloodGen + 1u != 0u ) ? roomFloodGen + 1u : 1u;	//puncho - NPB: a new flood: no room route memo holds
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
	//puncho - NPB: (B3) under s_acousticPlace no group test: every room the flood can reach; a room of another group it cannot reach
	// keeps its group's route (the bake zones stay the fold's rule and the tables' keys), one of P's group is the flood's as before
	if( !RoomFloodOn() || roomFloodP < 0 || roomFloodStamp == 0 || roomFloodStamp != stamp || room < 0 || room >= numRouteRooms || room == roomFloodP )
	{
		return false;
	}
	const bool sameGroup = roomGroup[room] >= 0 && roomGroup[room] == roomGroup[roomFloodP];
	return sameGroup || ( placeMode && roomReachedP == roomFloodP && roomReach[room] != 0 );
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
	//puncho - NPB: (B3) under s_acousticPlace any room the flood reaches, whatever its group
	return RoomFloodOn() && roomReachedP >= 0 && roomReachedP == P && room >= 0 && room < numRouteRooms && room != roomReachedP &&
		   ( placeMode || ( roomGroup[room] >= 0 && roomGroup[room] == roomGroup[roomReachedP] ) ) && roomReach[room] != 0;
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
	if( !RoomFloodOn() || acoustics == NULL )	//puncho - NPB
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
	//puncho - NPB: (B6) under s_acousticPlace the rooms across P's openings are listed whatever the zones (A's openings join groups)
	if( acoustics->NumRooms() <= acoustics->NumGroups() && !placeMode )
	{
		return walked;
	}
	//puncho - PB3: a bake with no opening keeps this rule as it was (build 148's choices)
	if( !RoomFloodOn() )	//puncho - NPB: a block for A's openings alone is dark at 0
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

//puncho start - NPC: (NP-DESIGN r2 section 5, C1 to C6) the dry's ways
/*
========================
idSoundOcclusion::BeginWays

Once a gated update, after BeginFrame and before the emitters: s_occlusionWays latched, on only while the place switch is (the
graph holds A's cross-zone openings), the bake armed and the energy law latched; else 187's dry, untouched. C1: the room flood from
P made here, before the emitters ask for it (BeginFrame's dirty reset forgot it on every walking update); the preparation's own
call then returns on the same P and stamp. C6: the straight legs' plan
========================
*/
void idSoundOcclusion::BeginWays( idSoundWorldLocal& world )
{
	waysPrevAsked = waysCounts[SND_WAYS_COUNT_ASKED];
	memset( waysCounts, 0, sizeof( waysCounts ) );
	waysOn = s_occlusionWays.GetInteger() == 1 && placeMode && RoomFloodOn() && acoustics != NULL && acoustics->IsArmed() &&
			 world.distanceLaw != SND_DISTANCE_MODE_STOCK && world.reverb.PlaceOn();
	if( s_occlusionEdgeFixture.GetInteger() != 0 && acoustics != NULL && acoustics->IsArmed() )
	{
		s_occlusionEdgeFixture.SetInteger( 0 );
		EdgeFixture( world );
	}
	if( !waysOn )
	{
		waysReachM = Max( 0.0f, s_occlusionDirectReach.GetFloat() );
		return;
	}
	RefreshWalls( world );		// this update's leg update and budgets, before the plan reads them
	const float listener[3] = { world.listener.pos.x, world.listener.pos.y, world.listener.pos.z };
	const int P = world.reverb.PhysicalZone();
	PrepareRoomFlood( ( P >= 0 && P < numRouteRooms ) ? P : -1, world.listener.area, listener );
	PlanStraightLegs( world );
	if( s_occlusionWaysFixture.GetInteger() != 0 )
	{
		s_occlusionWaysFixture.SetInteger( 0 );
		WaysFixture( world );
	}
}

/*
========================
idSoundOcclusion::PlanStraightLegs

C6: the straight legs asked for in the last update ranked, those of a room with a weight (e above 0) first, then the oldest (a leg
never traced before any held one), a tie the nearer; granted in that order while their estimates (their last count, else 5 a
centre-only leg and 16 a full one) fit s_occlusionStraightTraces. CR3's legs keep s_occlusionRouteWallTraces alone. While a leg not
granted has waited past SND_WAYS_WAIT_MAX updates the reach falls by 1 m an update toward SND_WAYS_REACH_FLOOR, and climbs back by
1 m to s_occlusionDirectReach when none has, so the count asked follows the budget; no sound loses a way it has
========================
*/
struct sndStraightPlan_t
{
	float	distSqr;
	uint32	age;
	uint32	wait;		//puncho - NPC: updates since its asks began or its carry was traced, the later (the reach's trigger)
	int		emitter;
	int		estimate;
	int		first;
};
static ID_INLINE bool SndStraight_Before( const sndStraightPlan_t& a, const sndStraightPlan_t& b )
{
	// Fair aging: an adjacent-room leg (first == 1) preempts only while the other has not waited past SND_WAYS_WAIT_MAX.
	const bool aUrgent = ( a.wait > SND_WAYS_WAIT_MAX );
	const bool bUrgent = ( b.wait > SND_WAYS_WAIT_MAX );
	if( aUrgent != bUrgent )
	{
		return aUrgent;
	}
	if( !aUrgent && a.first != b.first )
	{
		return a.first > b.first;
	}
	if( a.age != b.age )
	{
		return a.age > b.age;
	}
	return a.distSqr < b.distSqr || ( a.distSqr == b.distSqr && a.emitter < b.emitter );
}

void idSoundOcclusion::PlanStraightLegs( idSoundWorldLocal& world )
{
	const float top = Max( 0.0f, s_occlusionDirectReach.GetFloat() );
	if( waysPrevAsked <= 0 )
	{
		waysReachM = Min( waysReachM + 1.0f, top );
		return;
	}
	sndStraightPlan_t plan[SND_WAYS_PLAN_MAX];
	int numPlan = 0;
	for( int e = 0; e < world.emitters.Num(); e++ )
	{
		const idSoundEmitterLocal* emitter = world.emitters[e];
		if( emitter->straightAsked == 0 || emitter->straightAsked + 1u != legUpdate )
		{
			continue;
		}
		const sndRouteLeg_t& c = emitter->straightCarry;
		// B1: carry matches only when recorded kind == requested kind.
		const bool held = c.update != 0 && c.update >= legValidFrom && ( c.fitted >> 1 ) == emitter->straightKind;
		sndStraightPlan_t made;
		made.distSqr = emitter->straightDistSqr;
		made.age = held ? legUpdate - c.update : 0x7fffffffu;
		made.wait = legUpdate - Max( held ? c.update : 0u, emitter->straightSince );
		made.emitter = e;
		made.estimate = held ? Max( ( int )c.traces, 1 ) : ( ( emitter->straightKind == SND_LEG_CENTRE ) ? 5 : ( ( emitter->straightKind == SND_LEG_EDGE ) ? 29 : 16 ) );
		made.first = emitter->straightFirst;
		// the list kept sorted; full, the last ranked is dropped (it waits on)
		int at = numPlan;
		while( at > 0 && SndStraight_Before( made, plan[at - 1] ) )
		{
			at--;
		}
		if( at >= SND_WAYS_PLAN_MAX )
		{
			continue;
		}
		for( int k = Min( numPlan, SND_WAYS_PLAN_MAX - 1 ); k > at; k-- )
		{
			plan[k] = plan[k - 1];
		}
		plan[at] = made;
		numPlan = Min( numPlan + 1, SND_WAYS_PLAN_MAX );
	}
	int sum = 0;
	uint32 oldestWaiting = 0;
	for( int k = 0; k < numPlan; k++ )
	{
		const bool fits = ( straightBudget <= 0 ) || ( sum == 0 ) || ( sum + plan[k].estimate <= straightBudget );
		if( fits )
		{
			world.emitters[plan[k].emitter]->straightGranted = legUpdate;
			sum += plan[k].estimate;
			waysCounts[SND_WAYS_COUNT_GRANTED]++;
		}
		else
		{
			oldestWaiting = Max( oldestWaiting, plan[k].wait );
		}
	}
	waysReachM = ( oldestWaiting > SND_WAYS_WAIT_MAX ) ? Max( Min( waysReachM, top ) - 1.0f, Min( SND_WAYS_REACH_FLOOR, top ) ) :
				 Min( waysReachM + 1.0f, top );
}

// C2.1: the root label of a room flood label's chain (its hops 1 ancestor), that label's exit edge
static int SndWays_RootEdge( const sndRoomFloodState_t& st, const int label )
{
	int at = label;
	for( int steps = 0; at >= 0 && at < st.numLabels && st.labels[at].hops > 1 && st.labels[at].parent >= 0 && steps < SND_ROUTE_MAX_HOPS; steps++ )
	{
		at = st.labels[at].parent;
	}
	return ( at >= 0 && at < st.numLabels ) ? st.labels[at].exitEdge : -1;
}

// C2.1: a graph edge's doorway: its door record's portal when it names a used door (a double door's two records share it), else the
// edge itself (no two openings of a place but a door's twins survive A-r1), apart from the portals
int idSoundOcclusion::WaysDoorway( const int edge ) const
{
	const sndRoomFloodGraph_t& g = *roomGraph;
	if( edge < 0 || edge >= g.numEdges )
	{
		return -1;
	}
	//puncho - NPC: (C3) a shadowed record's opening is its portal's doorway too (UsedDoor): before, a double door's second record
	// fell to its own opening's number, so its way was not the first's twin and played beside it
	const int d = UsedDoor( g.door[edge] );
	if( d >= 0 )
	{
		return acoustics->GetDoors()[d].portal;
	}
	return 0x40000000 + Min( g.reverse[edge], edge );		// both directions of one opening alike
}

// C4: the image of a way whose length is lengthUnits: along the direction from the listener to the point SND_WAYS_IMAGE_ALONG units
// along it (past its first bend point, toward next, when that is nearer), at the way's whole length
static idVec3 SndWays_Image( const idVec3& listener, const idVec3& bend, const idVec3& next, const float lengthUnits )
{
	idVec3 first = bend - listener;
	const float firstLength = first.Normalize();
	idVec3 toward;
	if( firstLength >= SND_WAYS_IMAGE_ALONG )
	{
		toward = first;
	}
	else
	{
		idVec3 second = next - bend;
		const float secondLength = second.Normalize();
		const idVec3 at = bend + Min( SND_WAYS_IMAGE_ALONG - firstLength, secondLength ) * second;
		toward = at - listener;
		if( toward.Normalize() < SND_OCC_MIN_SEGMENT )
		{
			toward = ( firstLength >= SND_OCC_MIN_SEGMENT ) ? first : second;
		}
	}
	return listener + toward * lengthUnits;
}

/*
========================
idSoundOcclusion::RouteLegsRoom

CR3's legs (RouteLegs) on a way through the room flood's openings: the first leg from its exit point (moved SND_LEG_MOVE toward the
sound) to the sound, the last from the listener to its lastPoint, each over SND_WALL_NEAR, through RouteLeg under CR3's budget.
The carry entries are the emitter's, keyed by the room flood's exit and root edges as -2 - e, apart from the area flood's
========================
*/
void idSoundOcclusion::RouteLegsRoom( idSoundEmitterLocal& emitter, const sndRouteLabel_t& label, const idVec3& point, const idVec3& lastPoint,
									  const float bendAt[3], const int mask, const bool starting, int& held, float loss[3] )
{
	SND_OCC_MIXER_ONLY( sndCostScope_t cost( SND_COST_LEGS ); )		//puncho - NPC: (C's cost)
	const idSoundWorldLocal& world = *emitter.soundWorld;
	const sndRouteLabel_t* root = &label;
	for( int steps = 0; root->hops > 1 && root->parent >= 0 && steps < SND_ROUTE_MAX_HOPS; steps++ )
	{
		root = &roomFlood->labels[root->parent];
	}
	const int exitKey = -2 - label.exitEdge;
	const int rootKey = -2 - root->exitEdge;
	int slot = -1;
	for( int k = 0; k < 3 && slot < 0; k++ )
	{
		const sndRouteLegCarry_t& c = emitter.legCarry[k];
		slot = ( ( held & BIT( k ) ) == 0 && c.exitEdge == exitKey && c.rootEdge == rootKey ) ? k : slot;
	}
	for( int k = 0; k < 3 && slot < 0; k++ )
	{
		sndRouteLegCarry_t& c = emitter.legCarry[k];
		if( ( held & BIT( k ) ) == 0 && c.exitEdge == exitKey )
		{
			slot = k;
			c.rootEdge = rootKey;
			memset( &c.leg[1], 0, sizeof( c.leg[1] ) );
		}
	}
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
		if( slot < 0 )
		{
			return;		// every entry held this update: at most 3 ways through openings
		}
		memset( &emitter.legCarry[slot], 0, sizeof( emitter.legCarry[slot] ) );
		emitter.legCarry[slot].exitEdge = exitKey;
		emitter.legCarry[slot].rootEdge = rootKey;
	}
	held |= BIT( slot );
	sndRouteLegCarry_t& carry = emitter.legCarry[slot];
	float mean[2];
	const int fullKind = ( wallRays == 2 && wallEdge >= 2 ) ? SND_LEG_EDGE : SND_LEG_FULL;
	if( ( mask & 1 ) != 0 )
	{
		idVec3 toSound = emitter.origin - point;
		const float length = toSound.Normalize();
		if( SndWall_Finite( length ) && length > SND_WALL_NEAR &&
				RouteLeg( point + SND_LEG_MOVE * toSound, emitter.origin, world.renderWorld, starting, carry.leg[0], mean, fullKind ) == SND_LEG_LOSS )
		{
			SndLeg_Add( mean, bendAt, loss );
		}
	}
	if( ( mask & 2 ) != 0 )
	{
		const float length = ( lastPoint - world.listener.pos ).Length();
		if( SndWall_Finite( length ) && length > SND_WALL_NEAR &&
				RouteLeg( world.listener.pos, lastPoint, world.renderWorld, starting, carry.leg[1], mean, fullKind ) == SND_LEG_LOSS )
		{
			float bendLast[3] = { bendAt[0], bendAt[1], bendAt[2] };
			if( label.hops > 1 )
			{
				// the flood's own turn at lastPoint: its hop-2 label's direction from the root's
				const sndRouteLabel_t* at = &label;
				for( int steps = 0; at->hops > 2 && at->parent >= 0 && steps < SND_ROUTE_MAX_HOPS; steps++ )
				{
					at = &roomFlood->labels[at->parent];
				}
				bendLast[0] = bendLast[1] = bendLast[2] = 0.0f;
				if( at->parent >= 0 )
				{
					const sndRouteLabel_t& rootLabel = roomFlood->labels[at->parent];
					const idVec3 atPoint( at->point[0], at->point[1], at->point[2] );
					const idVec3 rootPoint( rootLabel.point[0], rootLabel.point[1], rootLabel.point[2] );
					if( ( atPoint - rootPoint ).Length() >= SND_OCC_MIN_SEGMENT )
					{
						Bend( idVec3( at->dirOut[0], at->dirOut[1], at->dirOut[2] ), idVec3( rootLabel.dirOut[0], rootLabel.dirOut[1], rootLabel.dirOut[2] ),
							  bendLast );
					}
				}
			}
			SndLeg_Add( mean, bendLast, loss );
		}
	}
}

/*
========================
idSoundOcclusion::ResolveWays

In place of ResolveEmitter while the ways are latched on (C2): a sound in P (or with no room by place) is the same-area sound it
always was, ResolveWalls' rays, unbudgeted, and seeds its straight leg's carry with their centre ray. Any other: its ways through
the openings, each of its room's settled labels of this update's room flood (at most 3), taken as a portal route is (the one-hop
point, the bend, CR3's legs, the clamp), and a straight way through the walls when it lies within the reach or its room has a
weight: its power times s = min( 1, the least slide of its one-hop ways / 48 units ), its leg centre-only beside an opening way, the
full leg with none, a leg that never answered no way. Each channel then picks and sums (ResolveChannelRoutes). The coupled path is
the dry's (no area flood: the sound's dry area is SND_ROOMLAW_AREA_STRAIGHT)
========================
*/
void idSoundOcclusion::ResolveWays( idSoundEmitterLocal& emitter, const int soundInArea, const float maxDistance )
{
	const idSoundWorldLocal& world = *emitter.soundWorld;
	const float range = maxDistance * METERS_TO_DOOM;
	const idVec3& L = world.listener.pos;
	waysCounts[SND_WAYS_COUNT_RESOLVES]++;
	const float prevPortalLossDb = emitter.portalLossDb;
	const float prevPortalOcclusion = emitter.portalOcclusion;
	emitter.spatializedOrigin = emitter.origin;
	emitter.spatializedDistance = emitter.directDistance;
	emitter.portalLossDb = 0.0f;
	emitter.portalOcclusion = 0.0f;
	emitter.noPath = false;
	const int P = world.reverb.PhysicalZone();
	const int z = emitter.roomPlace;
	const bool occluded = ( soundInArea != -1 );		// E6: -1 when occlusion is off for it (or every area retry missed)
	const bool inP = !occluded || z < 0 || z >= numRouteRooms || z == P || !acoustics->IsArmed() || emitter.emitterId == world.listener.id;
	sndDistanceRoutes_t ways = {};
	int straightAt = -1;
#if !defined( ID_RETAIL )
	extern idCVar s_np0Trace;
	const bool print = s_np0Trace.GetInteger() == 1;
	float printS = -1.0f, printSlide = -1.0f;
	int printAnswer = -9;
#endif
	if( inP )
	{
		// the same-area sound: the walls' rays from him to it, as ResolveEmitter's (none for a sound with occlusion off)
		//puncho start - NPC: (C2.2, C's cost) a sound in P outside his area (P's rooms hold several areas: 187 traced its walls for his
		// area's sounds alone) has its walls' rays only while it can be heard (RouteHeard with no loss: its dry over -60 dB); one under
		// it plays as a sound with no wall, under -60 dB either way. The unbudgeted count was 187's +13.5 % on the walk (bar +10 %)
		bool inPHeard = true;
		if( occluded && soundInArea != world.listener.area )
		{
			float gainDb[MAX_CHANNELS_PER_EMITTER];
			const int gainTime = emitter.soundWorld->GetSoundTime();
			for( int i = 0; i < emitter.channels.Num(); i++ )
			{
				const idSoundChannel* chan = emitter.channels[i];
				float fadeDB = chan->parms.volume + chan->volumeFade.GetVolume( gainTime ) + world.volumeFade.GetVolume( gainTime ) +
							   world.pauseFade.GetVolume( gainTime ) + world.areaFade.GetVolume( gainTime );
				if( chan->parms.soundClass >= 0 && chan->parms.soundClass < SOUND_MAX_CLASSES )
				{
					fadeDB += world.soundClassFade[chan->parms.soundClass].GetVolume( gainTime );
				}
				gainDb[i] = fadeDB;
			}
			const float dUnits = ( emitter.origin - L ).Length();
			inPHeard = !SndWall_Finite( dUnits ) || RouteHeard( emitter, gainDb, dUnits, 0.0f );
		}
		//puncho end
		if( occluded && inPHeard )
		{
			emitter.roomDryArea = SND_ROOMLAW_AREA_STRAIGHT;
			waysCounts[SND_WAYS_COUNT_INP]++;
			if( soundInArea != world.listener.area )
			{
				// Stage C cost fix: multi-area emitters inside room P go through budgeted RouteLeg (quantized memo + carry)
				// instead of unbudgeted ResolveWalls (cuts +16.2 us mean / +100 us p99 walk regression).
				RefreshWalls( world );
				if( wallRays != 0 )
				{
					bool starting = false;
					for( int i = 0; i < emitter.channels.Num() && !starting; i++ )
					{
						const idSoundChannel* chan = emitter.channels[i];
						starting = ( chan->parms.soundShaderFlags & ( SSF_GLOBAL | SSF_NO_OCCLUSION ) ) == 0 &&
								   !chan->excessDB.valid && ( !world.listenerCut || ( world.listenerCutReasons & LCUT_LOAD ) != 0 );
					}
					float mean[2] = { 0.0f, 0.0f };
					const int before = wallCounts[2];
					const int fullKind = ( wallRays == 2 && wallEdge >= 2 ) ? SND_LEG_EDGE : SND_LEG_FULL;
					const bool hadRecentInP = ( emitter.straightCarry.update != 0 && emitter.straightCarry.seen == ( uint16 )( seenClock - 1u ) );
					const int ans = RouteLeg( L, emitter.origin, world.renderWorld, starting, emitter.straightCarry, mean, fullKind, -1 );
					waysCounts[SND_WAYS_COUNT_INPTRACES] += wallCounts[2] - before;
					if( ans == SND_LEG_LOSS )
					{
						SndWall_Fit( mean, GetMuffle(), GetMinCutoff(), emitter.portalLossDb, emitter.portalOcclusion );
					}
					else if( ans == SND_LEG_NONE && !world.listenerCut && hadRecentInP )
					{
						// Preserve prior in-room occlusion across area-boundary crossings while the new full leg waits for budget.
						emitter.portalLossDb = prevPortalLossDb;
						emitter.portalOcclusion = prevPortalOcclusion;
					}
				}
			}
			else
			{
				const int before = wallCounts[2];
				const bool wallOk = ResolveWalls( emitter );
				const int made = wallCounts[2] - before;
				waysCounts[SND_WAYS_COUNT_INPTRACES] += made;
				// C2.2: the centre ray's part seeds the straight carry (on cache hits too so area crossings never lose it).
				if( wallOk )
				{
					sndRouteLeg_t& c = emitter.straightCarry;
					c.mean[0] = wallCentreFitted ? wallCentreMean[0] : 0.0f;
					c.mean[1] = wallCentreFitted ? wallCentreMean[1] : 0.0f;
					c.update = legUpdate;
					c.traces = ( uint8 )Min( Max( wallCentreTraces, 1 ), 255 );
					c.fitted = ( uint8 )( ( wallCentreFitted ? 1 : 0 ) | ( SND_LEG_CENTRE << 1 ) );
					c.seen = ( uint16 )seenClock;
				}
			}
		}
	}
	else
	{
		emitter.roomDryArea = SND_ROOMLAW_AREA_STRAIGHT;	// the coupled path is the dry's: PickFrom (the area flood) never runs
		emitter.spatializedDistance = range * DOOM_TO_METERS;
		emitter.noPath = true;
		const float lossLimit = GetMaxLossDb();
		const bool flood = roomFloodP >= 0 && roomFloodP == P && roomFloodStamp != 0 && roomFloodStamp == stamp;
		waysCounts[SND_WAYS_COUNT_NOFLOOD] += flood ? 0 : 1;
		// CR3's legs as ResolveEmitter takes them (ResolveEmitter's block, the same rules)
		int legMask = s_occlusionRouteWalls.GetInteger() & 3;
		RefreshWalls( world );
		legMask = ( wallRays != 0 ) ? legMask : 0;
		float legGainDb[MAX_CHANNELS_PER_EMITTER];
		bool legStarting = false;
		int legHeld = 0;
		const int legTime = emitter.soundWorld->GetSoundTime();
		for( int i = 0; i < emitter.channels.Num(); i++ )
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
			legStarting = legStarting || ( ( chan->parms.soundShaderFlags & ( SSF_GLOBAL | SSF_NO_OCCLUSION ) ) == 0 &&
										   !chan->excessDB.valid && ( !world.listenerCut || ( world.listenerCutReasons & LCUT_LOAD ) != 0 ) );
		}
		// C2.1: the ways through openings, the room's settled labels (its flood extended to this sound's range first)
		float leastSlide = idMath::INFINITUM;
		int oneHop = 0;
		int twinExits[SND_ROOMFLOOD_SETTLED], twinRoots[SND_ROOMFLOOD_SETTLED], twinWays[SND_ROOMFLOOD_SETTLED];
		float twinSlides[SND_ROOMFLOOD_SETTLED], twinDists[SND_ROOMFLOOD_SETTLED];
		int numTwins = 0;
		if( flood && roomFlood->startRoom == P )
		{
			SndRoomFlood_Extend( *roomGraph, *roomFloodParms, *roomFlood, range, false );
			const int settled = acoustics->IsArmed() ? Min( ( int )roomFlood->numSettled[z], Min( GetRoutes(), SND_ROOMFLOOD_SETTLED ) ) : 0;
			for( int i = 0; i < settled; i++ )
			{
				const int index = roomFlood->settled[z * SND_ROOMFLOOD_SETTLED + i];
				if( index < 0 || index >= roomFlood->numLabels )
				{
					continue;
				}
				const sndRouteLabel_t& l = roomFlood->labels[index];
				if( !( l.dist < range ) || l.exitEdge < 0 || l.exitEdge >= roomGraph->numEdges )
				{
					continue;
				}
				idVec3 point( l.point[0], l.point[1], l.point[2] );
				idVec3 lastPoint( l.lastPoint[0], l.lastPoint[1], l.lastPoint[2] );
				idVec3 dirOut( l.dirOut[0], l.dirOut[1], l.dirOut[2] );
				float remaining = l.dist;
				float slide = idMath::INFINITUM;
				if( l.hops == 1 )
				{
					// the one-hop point: where the line from the sound to him crosses the opening's plane, slid into its winding (its slide
					// the distance it moved); with both on one side (a U-turn) the winding's point nearest him, or the sound, slide unbounded
					const sndRouteEdge_t& q = roomGraph->edges[l.exitEdge];
					const float d = roomGraph->planeDist[l.exitEdge];
					const float sideS = q.normal[0] * emitter.origin.x + q.normal[1] * emitter.origin.y + q.normal[2] * emitter.origin.z + d;
					const float sideL = q.normal[0] * L.x + q.normal[1] * L.y + q.normal[2] * L.z + d;
					const float scale = ( sideS != sideL ) ? sideS / ( sideS - sideL ) : 2.0f;
					float at[3];
					if( scale >= 0.0f && scale <= 1.0f )
					{
						const idVec3 cross = emitter.origin + scale * ( L - emitter.origin );
						at[0] = cross.x;
						at[1] = cross.y;
						at[2] = cross.z;
						SndRoomFlood_Slide( q, at );
						slide = ( idVec3( at[0], at[1], at[2] ) - cross ).Length();
					}
					else
					{
						const float from[3] = { ( scale > 1.0f ) ? L.x : emitter.origin.x, ( scale > 1.0f ) ? L.y : emitter.origin.y,
												( scale > 1.0f ) ? L.z : emitter.origin.z };
						SndRoomFlood_Nearest( q, d, from, at );
					}
					point.Set( at[0], at[1], at[2] );
					lastPoint = point;
					const idVec3 outgoing = L - point;
					remaining = outgoing.Length();
					if( remaining >= SND_OCC_MIN_SEGMENT )
					{
						dirOut = outgoing / remaining;
					}
				}
				idVec3 incoming = point - emitter.origin;
				const float segment = incoming.Length();
				const float distance = segment + remaining;
				if( !( distance < range ) )
				{
					continue;
				}
				//puncho - NPC: (C2.1) a double door's twins (two BAK_DOORS records on one portal, each its own opening since A-r1) are one
				// doorway: a way whose exit and root openings are the doorways of an earlier way's is that way again, not a second. The one
				// kept is the less slid (one hop: its winding holds his line), else the shorter; the least slide counts both (above)
				const int twinExit = WaysDoorway( l.exitEdge );
				const int twinRoot = WaysDoorway( SndWays_RootEdge( *roomFlood, index ) );
				int twinOf = -1;
				for( int t = 0; t < numTwins && twinOf < 0; t++ )
				{
					twinOf = ( twinExits[t] == twinExit && twinRoots[t] == twinRoot ) ? t : -1;
				}
				if( twinOf >= 0 && !( slide < twinSlides[twinOf] || ( slide == twinSlides[twinOf] && distance < twinDists[twinOf] ) ) )
				{
					if( l.hops == 1 )
					{
						leastSlide = Min( leastSlide, slide );
						oneHop++;
					}
					continue;
				}
				if( twinOf < 0 && ways.num >= 3 )
				{
					continue;
				}
				// B6: count one-hop slide ONLY for in-range openings that survive the 3-way cap.
				if( l.hops == 1 )
				{
					leastSlide = Min( leastSlide, slide );
					oneHop++;
				}
				float loss[3] = { l.loss[0], l.loss[1], l.loss[2] };
				float bendAt[3] = { 0.0f, 0.0f, 0.0f };
				if( segment >= SND_OCC_MIN_SEGMENT )
				{
					incoming /= segment;
					Bend( incoming, dirOut, loss );
					Bend( incoming, dirOut, bendAt );
				}
				const float bareLowDb = Min( loss[0], lossLimit );
				const float bareMidDb = Min( loss[1], lossLimit );
				if( legMask != 0 && RouteHeard( emitter, legGainDb, distance, bareLowDb ) )
				{
					RouteLegsRoom( emitter, l, point, lastPoint, bendAt, legMask, legStarting, legHeld, loss );
				}
				// C4: the image along the way's arrival, at its whole length: past lastPoint toward the next point on the way (the sound
				// for one hop, else the hop-2 label's point)
				idVec3 next = emitter.origin;
				if( l.hops == 2 )
				{
					//puncho - NPC: (C4) a two-hop way's second point for its image as the one-hop point is made, on the line from the sound to
					// the way's first point (lastPoint) and slid into the exit opening; the flood's own point on it knows no sound. Crossing
					// into the room between (P's change, alphalabs4 d8) the way becomes that room's one-hop way and the image turned 14 degrees
					// in an update (pan 0.29) from the flood's point to the sound's. The way's loss and length stay the flood's
					const sndRouteEdge_t& q = roomGraph->edges[l.exitEdge];
					const float d = roomGraph->planeDist[l.exitEdge];
					const float sideS = q.normal[0] * emitter.origin.x + q.normal[1] * emitter.origin.y + q.normal[2] * emitter.origin.z + d;
					const float sideF = q.normal[0] * lastPoint.x + q.normal[1] * lastPoint.y + q.normal[2] * lastPoint.z + d;
					const float scale = ( sideS != sideF ) ? sideS / ( sideS - sideF ) : 2.0f;
					float at[3];
					if( scale >= 0.0f && scale <= 1.0f )
					{
						const idVec3 cross = emitter.origin + scale * ( lastPoint - emitter.origin );
						at[0] = cross.x;
						at[1] = cross.y;
						at[2] = cross.z;
						SndRoomFlood_Slide( q, at );
					}
					else
					{
						const float from[3] = { ( scale > 1.0f ) ? lastPoint.x : emitter.origin.x, ( scale > 1.0f ) ? lastPoint.y : emitter.origin.y,
												( scale > 1.0f ) ? lastPoint.z : emitter.origin.z };
						SndRoomFlood_Nearest( q, d, from, at );
					}
					next.Set( at[0], at[1], at[2] );
				}
				else if( l.hops > 2 )
				{
					const sndRouteLabel_t* hop = &l;
					for( int steps = 0; hop->hops > 2 && hop->parent >= 0 && steps < SND_ROUTE_MAX_HOPS; steps++ )
					{
						hop = &roomFlood->labels[hop->parent];
					}
					next.Set( hop->point[0], hop->point[1], hop->point[2] );
				}
				const idVec3 image = SndWays_Image( L, lastPoint, next, distance );
				int chain[SND_ROUTE_MAX_HOPS];
				int hops = 0;
				for( int at = index; at >= 0 && at < roomFlood->numLabels && hops < SND_ROUTE_MAX_HOPS; at = roomFlood->labels[at].parent )
				{
					chain[hops++] = -2 - roomFlood->labels[at].exitEdge;		// apart from the area flood's chains
				}
				static_assert( SND_DLROUTE_CHAIN_HOPS == SND_ROUTE_MAX_HOPS, "NPC: the intern keeps a whole room chain" );
				assert( twinOf >= 0 || ways.num < SND_DLROUTE_MAX );
				const int k = ( twinOf >= 0 ) ? twinWays[twinOf] : ways.num++;
				if( twinOf < 0 )
				{
					twinExits[numTwins] = twinExit;
					twinRoots[numTwins] = twinRoot;
					twinWays[numTwins++] = k;
					twinOf = numTwins - 1;
				}
				twinSlides[twinOf] = slide;
				twinDists[twinOf] = distance;
				ways.distM[k] = distance * DOOM_TO_METERS;
				ways.key[k] = SndDistanceRoute_InternChain( dlChains, chain, hops );
				ways.bareLowDb[k] = bareLowDb;
				ways.bareMidDb[k] = bareMidDb;
				for( int b = 0; b < 3; b++ )
				{
					ways.loss[k][b] = Min( loss[b], lossLimit );
					ways.lastPoint[k][b] = image[b];
				}
				waysCounts[SND_WAYS_COUNT_OPENWAYS]++;
			}
		}
		// C2.2: the straight way, within the reach or in a room with a weight
		const float eZ = world.reverb.RoomPlaceWeight( z );
		const float s = ( oneHop > 0 ) ? Min( 1.0f, leastSlide / SND_WAYS_SLIDE_FULL ) : 1.0f;
		const float dUnits = ( emitter.origin - L ).Length();
#if !defined( ID_RETAIL )
		printS = s;
		printSlide = ( oneHop > 0 ) ? Min( leastSlide, 9999.0f ) : -1.0f;
#endif
		//puncho - NPC: (C6) "no sound loses a way it has, its straight term only ages": a straight way that stood the update before stays
		// past a fallen reach (within s_occlusionDirectReach), its carry played and no leg asked; before, the reach's fall by 1 m dropped it
		// for an update and the image jumped (alphalabs4 d8, 6.8 degrees and 0.24 of pan)
		const float reachTop = Max( 0.0f, s_occlusionDirectReach.GetFloat() );
		const bool inReach = emitter.directDistance < waysReachM || eZ > 0.0f;
		// B4: bound kept grace window (<= 8 updates) and never refresh straightHeld while kept, preventing infinite stale occlusion freeze.
		const bool kept = !inReach && emitter.straightHeld != 0 && legUpdate - emitter.straightHeld <= 8u && emitter.directDistance < reachTop;
		if( ( inReach || kept ) && s > 0.0f && SndWall_Finite( dUnits ) &&
				( legMask == 0 || RouteHeard( emitter, legGainDb, dUnits, 0.0f ) || ways.num == 0 ) )
		{
			const int fullKind = ( wallRays == 2 && wallEdge >= 2 ) ? SND_LEG_EDGE : SND_LEG_FULL;
			const int kind = ( ways.num > 0 ) ? SND_LEG_CENTRE : fullKind;
			float mean[2] = { 0.0f, 0.0f };
			int answer = SND_LEG_CLEAR;
			// B3: trace straight legs down to 0.1 u (never skip thin walls or shut doors inside SND_WALL_NEAR = 16 u).
			if( wallRays != 0 && dUnits > 0.1f && kept )
			{
				const sndRouteLeg_t& c = emitter.straightCarry;
				const bool held = c.update != 0 && c.update >= legValidFrom && ( c.fitted >> 1 ) == ( uint8 )kind;
				mean[0] = c.mean[0];
				mean[1] = c.mean[1];
				answer = held ? ( ( ( c.fitted & 1 ) != 0 ) ? SND_LEG_LOSS : SND_LEG_CLEAR ) : SND_LEG_NONE;
				waysCounts[SND_WAYS_COUNT_KEPT]++;
			}
			else if( wallRays != 0 && dUnits > 0.1f )
			{
				//puncho - NPC: (C6) a wait counts from the first ask of a run of asks (straightSince), not from an old carry's trace
				emitter.straightSince = ( emitter.straightAsked != 0 && emitter.straightAsked + 1u == legUpdate ) ? emitter.straightSince : legUpdate;
				emitter.straightAsked = legUpdate;
				emitter.straightDistSqr = dUnits * dUnits;
				emitter.straightFirst = ( eZ > 0.0f ) ? 1 : 0;
				emitter.straightKind = ( uint8 )kind;
				waysCounts[SND_WAYS_COUNT_ASKED]++;
				SND_OCC_MIXER_ONLY( const double straightCost = Sys_GetClockTicks(); )		//puncho - NPC: (C's cost)
				answer = RouteLeg( L, emitter.origin, world.renderWorld, legStarting, emitter.straightCarry, mean, kind,
								   ( emitter.straightGranted == legUpdate ) ? 1 : 0 );
				SND_OCC_MIXER_ONLY( SndCost_Add( SND_COST_STRAIGHT, straightCost ); )
				if( emitter.straightCarry.update != legUpdate )
				{
					// it waited (no trace, no memo answer): since its asks began or its carry was traced, the later
					const sndRouteLeg_t& c = emitter.straightCarry;
					const bool cMatch = c.update != 0 && c.update >= legValidFrom && ( c.fitted >> 1 ) == ( uint8 )kind;
					const uint32 from = Max( cMatch ? c.update : 0u, emitter.straightSince );
					waysCounts[SND_WAYS_COUNT_OLDEST] = Max( waysCounts[SND_WAYS_COUNT_OLDEST], ( int )( legUpdate - from ) );
				}
			}
#if !defined( ID_RETAIL )
			printAnswer = answer;
#endif
			if( answer == SND_LEG_NONE )
			{
				waysCounts[SND_WAYS_COUNT_NONE]++;
			}
			else
			{
				if( !kept )
				{
					emitter.straightHeld = legUpdate;		// B4: refresh only on active in-reach evaluations
				}
				// its power times s: s 1 is the leg's loss, under it the way fades with the one-hop point's slide, 0 none
				const float weightDb = ( s < 1.0f ) ? -10.0f * log10f( s ) : 0.0f;
				const float legLoss[3] = { ( answer == SND_LEG_LOSS ) ? mean[0] : 0.0f, ( answer == SND_LEG_LOSS ) ? mean[1] : 0.0f,
										   ( answer == SND_LEG_LOSS ) ? mean[1] : 0.0f };
				assert( ways.num < SND_DLROUTE_MAX );
				const int k = ways.num++;
				straightAt = k;
				ways.distM[k] = emitter.directDistance;
				ways.key[k] = SND_DLROUTE_KEY_STRAIGHT;
				for( int b = 0; b < 3; b++ )
				{
					ways.loss[k][b] = Min( legLoss[b] + weightDb, lossLimit );
					ways.lastPoint[k][b] = emitter.origin[b];
				}
				ways.bareLowDb[k] = ways.loss[k][0];
				ways.bareMidDb[k] = ways.loss[k][1];
				waysCounts[SND_WAYS_COUNT_STRAIGHT]++;
			}
		}
		if( ways.num > 0 )
		{
			emitter.noPath = false;
			emitter.spatializedOrigin.Set( ways.lastPoint[0][0], ways.lastPoint[0][1], ways.lastPoint[0][2] );
			emitter.spatializedDistance = ways.distM[0];
		}
	}
#if !defined( ID_RETAIL )
	if( print && !inP )
	{
		char line[1024];
		int used = idStr::snPrintf( line, sizeof( line ), "NPC way t %d e %d z %d P %d ez %.3f reach %.1f s %.3f slide %.1f ans %d n %d", emitter.soundWorld->GetSoundTime(),
									emitter.index, z, P, world.reverb.RoomPlaceWeight( z ), waysReachM, printS, printSlide, printAnswer, ways.num );
		for( int k = 0; k < ways.num && used < ( int )sizeof( line ) - 96; k++ )
		{
			used += idStr::snPrintf( line + used, ( int )sizeof( line ) - used, " k %d %.2f %.2f %.2f img %.1f %.1f %.1f", ways.key[k], ways.distM[k],
									 ways.loss[k][0], ways.loss[k][1], ways.lastPoint[k][0], ways.lastPoint[k][1], ways.lastPoint[k][2] );
		}
		common->Printf( "%s\n", line );
	}
#endif
	if( acoustics->IsArmed() )
	{
		RaiseZoneRange( soundInArea, range );
	}
	// under the law each channel's own pick among the ways (a sound in P: the walls' fit, as a same-area sound's)
	emitter.ShareRoute( true, inP ? 0 : -1 );
	if( !inP && ways.num > 0 )
	{
		ResolveChannelRoutes( emitter, ways, straightAt );
	}
	if( logSlots != NULL )
	{
		assert( emitter.index >= 0 && emitter.index < numLogSlots );
		sndOccLogSlot_t& slot = logSlots[emitter.index];
		slot.owner = &emitter;
		slot.record.numRoutes = ( uint8 )ways.num;
		slot.record.flags = ( uint8 )( ( inP ? BIT( 0 ) : 0 ) | ( emitter.noPath ? BIT( 1 ) : 0 ) | ( roomFlood->capHit ? BIT( 2 ) : 0 ) );
		slot.record.pad = 0;
		for( int b = 0; b < 3; b++ )
		{
			slot.record.lossDb[b] = ( ways.num > 0 ) ? ways.loss[0][b] : 0.0f;
		}
		slot.frame = logFrame;
		slot.pad = 0;
	}
}

#if !defined( ID_RETAIL )
/*
========================
idSoundOcclusion::PrintWays

The NPC ways line (s_np0Trace, at the top of the world's update: the last update's counts): the switch, the reach, the resolves and
those with no room flood, the area flood's calls for a sound, the sounds in P and their rays' traces, the ways taken, the straight
legs (asked, granted, traced, their traces, waiting, the oldest, none, exempt), CR3's legs (traced, their traces, deferred, distinct
waiting, the oldest)
========================
*/
void idSoundOcclusion::PrintWays( const int soundTime ) const
{
	const int* c = waysCounts;
	//puncho - NPC: (C6) and the straight ways kept past a fallen reach, and the traces each budget counted (bud: the straight legs', CR3's;
	// a starting voice's traces and a memo's answers cost them nothing, so traces less bud is what went outside the budgets)
	common->Printf( "NPC ways t %d on %d reach %.1f res %d noflood %d area %d inP %d inPtr %d open %d str %d asked %d granted %d traced %d traces %d "
					"waiting %d oldest %d none %d exempt %d cr3 %d %d %d %d %d shut %d walls %d %d kept %d bud %d %d\n", soundTime, waysOn ? 1 : 0, waysReachM,
					c[SND_WAYS_COUNT_RESOLVES], c[SND_WAYS_COUNT_NOFLOOD], c[SND_WAYS_COUNT_AREAFLOOD], c[SND_WAYS_COUNT_INP],
					c[SND_WAYS_COUNT_INPTRACES], c[SND_WAYS_COUNT_OPENWAYS], c[SND_WAYS_COUNT_STRAIGHT], c[SND_WAYS_COUNT_ASKED],
					c[SND_WAYS_COUNT_GRANTED], c[SND_WAYS_COUNT_TRACED], c[SND_WAYS_COUNT_TRACES], c[SND_WAYS_COUNT_WAITING],
					c[SND_WAYS_COUNT_OLDEST], c[SND_WAYS_COUNT_NONE], c[SND_WAYS_COUNT_EXEMPT], legCounts[0], legCounts[2], legCounts[4],
					legWaiting, legOldest, numShutDoors, wallCounts[0], wallCounts[2], c[SND_WAYS_COUNT_KEPT], straightBudgetTraces, legBudgetTraces );
}
#endif

/*
========================
idSoundOcclusion::WaysFixture

RouteLeg's three answers and the memo's two kinds, on two pairs of ends from the listener: 48 units ahead of him at his height
(open air in a room) and 256 units under him (through the floor). Each line: the answer (-1 none, 0 clear, 1 loss), the traces, the
mean. 1: a carry never traced, not granted: none. 2: granted, the open pair: clear. 3: granted, the floor's: loss. 4, 5: the floor's
pair centre-only then full, both traced (two memo entries); 6, 7: both again not granted: each answered from its own entry
========================
*/
void idSoundOcclusion::WaysFixture( const idSoundWorldLocal& world )
{
	if( !waysOn )
	{
		common->Printf( "NPC fixture: the ways are off\n" );
		return;
	}
	RefreshWalls( world );
	const idVec3& L = world.listener.pos;
	const idVec3 forward = world.listener.axis[0];
	const idVec3 open = L + forward * 48.0f;
	const idVec3 floor = L - idVec3( 0.0f, 0.0f, 256.0f );
	struct fixtureCase_t
	{
		const char* name;
		idVec3 end;
		int kind;
		int grant;
		bool fresh;
	};
	const fixtureCase_t cases[7] =
	{
		{ "never traced, not granted", floor, SND_LEG_CENTRE, 0, true },
		{ "open, granted", open, SND_LEG_FULL, 1, true },
		{ "floor, granted", floor, SND_LEG_FULL, 1, true },
		{ "floor centre-only, granted", floor + idVec3( 0.0f, 0.0f, -1.0f ), SND_LEG_CENTRE, 1, true },
		{ "floor full, granted", floor + idVec3( 0.0f, 0.0f, -1.0f ), SND_LEG_FULL, 1, true },
		{ "floor centre-only again, not granted", floor + idVec3( 0.0f, 0.0f, -1.0f ), SND_LEG_CENTRE, 0, true },
		{ "floor full again, not granted", floor + idVec3( 0.0f, 0.0f, -1.0f ), SND_LEG_FULL, 0, true }
	};
	for( int i = 0; i < 7; i++ )
	{
		sndRouteLeg_t carry;
		memset( &carry, 0, sizeof( carry ) );
		const int before = waysCounts[SND_WAYS_COUNT_TRACES];
		float mean[2] = { -1.0f, -1.0f };
		// the first case's ends are their own (a hash no other case shares), so no memo entry answers it
		const idVec3 end = ( i == 0 ) ? cases[i].end + idVec3( 0.5f, 0.25f, 0.0f ) : cases[i].end;
		const int answer = RouteLeg( L, end, world.renderWorld, false, carry, mean, cases[i].kind, cases[i].grant );
		common->Printf( "NPC fixture %d %s: kind %d grant %d answer %d traces %d mean %.3f %.3f held %d\n", i + 1, cases[i].name, cases[i].kind, cases[i].grant,
						answer, waysCounts[SND_WAYS_COUNT_TRACES] - before, mean[0], mean[1], ( carry.update != 0 ) ? 1 : 0 );
	}
}

/*
========================
idSoundOcclusion::EdgeFixture

//puncho - NPD: (NP-DESIGN r2 section 6) proves F1-F6 collision facts on npd_fix.map, F1 1-unit grazing sweep,
60..100 u fade sweep (<= 1 dB/u), Maekawa math unit table, and wallMemo kind=0/1/2 isolation.
========================
*/
void idSoundOcclusion::EdgeFixture( const idSoundWorldLocal& world )
{
	RefreshWalls( world );
	int savedWallCounts[4], savedWaysCounts[16];
	memcpy( savedWallCounts, wallCounts, sizeof( savedWallCounts ) );
	memcpy( savedWaysCounts, waysCounts, sizeof( savedWaysCounts ) );
	const int savedStraightTraces = straightBudgetTraces;
	const int savedPts = wallPointTests, savedProbes = wallEdgeProbes, savedChecks = wallEdgeChecks, savedFound = wallEdgeFound;
	common->Printf( "=== NPD EdgeFixture BEGIN (statics=%d wallStatics=%d edge=%d) ===\n",
		acoustics->NumPlacedStatics(), wallStatics ? 1 : 0, wallEdge );

	// 1. Pure Maekawa math fixture (N = 0, 0.05, 0.1, 1, 10, cap)
	static const float testN[6] = { 0.0f, 0.05f, 0.1f, 1.0f, 10.0f, 100.0f };
	for( int i = 0; i < 6; i++ )
	{
		const float lambda = 0.86f;
		const float deltaM = 0.5f * testN[i] * lambda;
		const float d = SndWall_MaekawaLoss( deltaM, lambda );
		common->Printf( "NPD math N=%.2f deltaM=%.4f D=%.4f dB\n", testN[i], deltaM, d );
	}
	// Negative loss floor check: 2 dB glass + grazing edge (D=0) must clamp >= 0 dB
	{
		const float glass[2] = { 2.0f, 2.0f };
		float out[2] = { -1.0f, -1.0f };
		const bool ok = SndWall_CombineEdge( glass, 0.0f, 10.0f, 60.0f, out );
		common->Printf( "NPD floor_check ok=%d loss=%.4f %.4f (>=0 PASS=%d)\n", ok ? 1 : 0, out[0], out[1], ( ok && out[0] >= 0.0f && out[1] >= 0.0f ) ? 1 : 0 );
	}

	// 2. F1-F6 live CM + SndStatics_Translation + WallAir + WallEdgeProbe cases on npd_fix.map
	struct fCase_t
	{
		const char* name;
		idVec3		L;
		idVec3		S;
	};
	const fCase_t fCases[7] =
	{
		{ "F1_free_brush",		idVec3( 256.0f, 420.0f, 64.0f ),	idVec3( 256.0f, 604.0f, 64.0f ) },
		{ "F2_abut_seam",		idVec3( 638.0f, 420.0f, 64.0f ),	idVec3( 638.0f, 604.0f, 64.0f ) },
		{ "F3_static_on_wall",	idVec3( 1216.0f, 420.0f, 160.0f ),	idVec3( 1216.0f, 620.0f, 160.0f ) },
		{ "F4_depthless_sheet",	idVec3( 1568.0f, 420.0f, 64.0f ),	idVec3( 1568.0f, 604.0f, 64.0f ) },
		{ "F5_patch_column",	idVec3( 1776.0f, 400.0f, 64.0f ),	idVec3( 1776.0f, 624.0f, 64.0f ) },
		{ "F6_outer_void_mid",	idVec3( 256.0f, 96.0f, 64.0f ),		idVec3( 256.0f, -96.0f, 64.0f ) },
		{ "F6_outer_void_low",	idVec3( 256.0f, 96.0f, 32.0f ),		idVec3( 256.0f, -96.0f, 32.0f ) },
	};
	for( int i = 0; i < 7; i++ )
	{
		const int t0 = wallCounts[2], p0 = wallPointTests, pr0 = wallEdgeProbes, ch0 = wallEdgeChecks, f0 = wallEdgeFound;
		idVec3 dir = fCases[i].S - fCases[i].L;
		dir.Normalize();
		wallDoorsGathered = 0;
		wallGathered = -1;
		float throughLoss[2] = {};
		int hits = 0;
		sndWallFirstRun_t fr;
		const bool held = WallRay( fCases[i].L, fCases[i].S, fCases[i].S, world.renderWorld, throughLoss, hits, &fr );
		const idVec3 P0 = fr.H - fr.n * Max( 1.0f, fr.t * 0.5f );
		const bool airP0 = fr.valid ? WallAir( P0 ) : true;
		// Do not count the diagnostic airP0 call in the leg's point test budget
		if( fr.valid ) { wallPointTests--; }
		float mean[2] = { 0.0f, 0.0f };
		bool fitted = false;
		common->Printf( "NPD %s: held=%d hits=%d frValid=%d hasExit=%d H(%.1f %.1f %.1f) n(%.2f %.2f %.2f) t=%.2f airP0=%d through=(%.2f %.2f)\n",
			fCases[i].name, held ? 1 : 0, hits, fr.valid ? 1 : 0, fr.hasExit ? 1 : 0,
			fr.H.x, fr.H.y, fr.H.z, fr.n.x, fr.n.y, fr.n.z, fr.t, airP0 ? 1 : 0, throughLoss[0], throughLoss[1] );
		if( held && hits > 0 && fr.valid )
		{
			fitted = WallEdgeProbe( fCases[i].L, fCases[i].S, fCases[i].S, dir, fr, throughLoss, world.renderWorld, mean, true );
		}
		common->Printf( "  => %s RESULT: fitted=%d found=%d mean=(%.3f %.3f) traces=%d pts=%d probes=%d checks=%d\n",
			fCases[i].name, fitted ? 1 : 0, wallEdgeFound - f0, mean[0], mean[1],
			wallCounts[2] - t0, wallPointTests - p0, wallEdgeProbes - pr0, wallEdgeChecks - ch0 );
	}

	// 3. F1 grazing sweep: listener rises 1 u at a time z = 112..134 across top edge z = 128 (S fixed at z = 112)
	{
		float maxStepL = 0.0f, maxStepM = 0.0f, prevL = -1.0f, prevM = -1.0f;
		bool anyNeg = false;
		for( int z = 112; z <= 134; z++ )
		{
			bool blocked = false;
			float mean[2] = { 0.0f, 0.0f };
			const bool fit = WallLeg( idVec3( 256.0f, 420.0f, ( float )z ), idVec3( 256.0f, 604.0f, 112.0f ),
				idVec3( 256.0f, 604.0f, 112.0f ), world.renderWorld, blocked, mean, SND_LEG_EDGE );
			const float l0 = fit ? mean[0] : 0.0f;
			const float l1 = fit ? mean[1] : 0.0f;
			if( l0 < 0.0f || l1 < 0.0f ) { anyNeg = true; }
			if( prevL >= 0.0f )
			{
				maxStepL = Max( maxStepL, idMath::Fabs( l0 - prevL ) );
				maxStepM = Max( maxStepM, idMath::Fabs( l1 - prevM ) );
			}
			if( z == 112 || z == 124 || z == 127 || z == 128 || z == 129 || z == 134 )
			{
				common->Printf( "NPD F1_graze z=%d blocked=%d loss=(%.3f %.3f)\n", z, blocked ? 1 : 0, l0, l1 );
			}
			prevL = l0;
			prevM = l1;
		}
		common->Printf( "NPD F1_graze summary: maxStepL=%.3f maxStepM=%.3f anyNeg=%d\n", maxStepL, maxStepM, anyNeg ? 1 : 0 );
	}

	// 4. Fade sweep 60..100 u from F1 top edge z=128 (L.z = S.z = 68 down to 28, 1 u steps -> dLine = 60..100 u)
	{
		float maxStepL = 0.0f, maxStepM = 0.0f, prevL = -1.0f, prevM = -1.0f;
		int maxTraces = 0, maxPts = 0;
		for( int d = 60; d <= 100; d++ )
		{
			const float z = 128.0f - ( float )d;
			const int t0 = wallCounts[2], p0 = wallPointTests;
			bool blocked = false;
			float mean[2] = { 0.0f, 0.0f };
			const bool fit = WallLeg( idVec3( 256.0f, 420.0f, z ), idVec3( 256.0f, 604.0f, z ),
				idVec3( 256.0f, 604.0f, z ), world.renderWorld, blocked, mean, SND_LEG_EDGE );
			maxTraces = Max( maxTraces, wallCounts[2] - t0 );
			maxPts = Max( maxPts, wallPointTests - p0 );
			const float l0 = fit ? mean[0] : 0.0f;
			const float l1 = fit ? mean[1] : 0.0f;
			if( prevL >= 0.0f )
			{
				maxStepL = Max( maxStepL, idMath::Fabs( l0 - prevL ) );
				maxStepM = Max( maxStepM, idMath::Fabs( l1 - prevM ) );
			}
			if( d == 60 || d == 72 || d == 84 || d == 95 || d == 96 || d == 100 )
			{
				common->Printf( "NPD fade d=%du loss=(%.3f %.3f) traces=%d pts=%d\n", d, l0, l1, wallCounts[2] - t0, wallPointTests - p0 );
			}
			prevL = l0;
			prevM = l1;
		}
		common->Printf( "NPD fade summary (60..100u): maxStepL=%.3f dB/u maxStepM=%.3f dB/u maxTraces=%d maxPts=%d (PASS=%d)\n",
			maxStepL, maxStepM, maxTraces, maxPts, ( maxStepL <= 1.0f && maxStepM <= 1.0f && maxTraces <= 16 && maxPts <= 12 ) ? 1 : 0 );
	}

	// 5. wallMemo kind=0 / kind=1 / kind=2 isolation on the exact same F1 endpoints
	{
		const idVec3 L( 256.0f, 420.0f, 64.0f ), S( 256.0f, 604.0f, 64.0f );
		const int savedEdge = wallEdge;
		wallEdge = 1; // so SND_LEG_FULL runs legacy 4-ray while SND_LEG_EDGE forces D2
		float mCentre[2] = {}, mFull[2] = {}, mEdge[2] = {};
		float mCentre2[2] = {}, mFull2[2] = {}, mEdge2[2] = {};
		sndRouteLeg_t c0, c1, c2;
		memset( &c0, 0, sizeof( c0 ) );
		memset( &c1, 0, sizeof( c1 ) );
		memset( &c2, 0, sizeof( c2 ) );
		const int aC = RouteLeg( L, S, world.renderWorld, true, c0, mCentre, SND_LEG_CENTRE, 1 );
		const int aF = RouteLeg( L, S, world.renderWorld, true, c1, mFull, SND_LEG_FULL, 1 );
		const int aE = RouteLeg( L, S, world.renderWorld, true, c2, mEdge, SND_LEG_EDGE, 1 );
		// Second lookups with fresh carries must hit their own memo entries with 0 new traces!
		const int trBefore = waysCounts[SND_WAYS_COUNT_TRACES];
		sndRouteLeg_t d0, d1, d2;
		memset( &d0, 0, sizeof( d0 ) );
		memset( &d1, 0, sizeof( d1 ) );
		memset( &d2, 0, sizeof( d2 ) );
		const int aC2 = RouteLeg( L, S, world.renderWorld, false, d0, mCentre2, SND_LEG_CENTRE, 0 );
		const int aF2 = RouteLeg( L, S, world.renderWorld, false, d1, mFull2, SND_LEG_FULL, 0 );
		const int aE2 = RouteLeg( L, S, world.renderWorld, false, d2, mEdge2, SND_LEG_EDGE, 0 );
		const int trDelta = waysCounts[SND_WAYS_COUNT_TRACES] - trBefore;
		wallEdge = savedEdge;
		const bool isoPass = ( aC == aC2 && aF == aF2 && aE == aE2 && trDelta == 0 &&
			idMath::Fabs( mCentre[0] - mCentre2[0] ) < 1e-4f &&
			idMath::Fabs( mFull[0] - mFull2[0] ) < 1e-4f &&
			idMath::Fabs( mEdge[0] - mEdge2[0] ) < 1e-4f &&
			idMath::Fabs( mCentre[0] - mEdge[0] ) > 0.5f );
		common->Printf( "NPD memo_iso: centre=(%.2f %.2f) full=(%.2f %.2f) edge=(%.2f %.2f) rehitTraces=%d PASS=%d\n",
			mCentre[0], mCentre[1], mFull[0], mFull[1], mEdge[0], mEdge[1], trDelta, isoPass ? 1 : 0 );
	}
	memcpy( wallCounts, savedWallCounts, sizeof( savedWallCounts ) );
	memcpy( waysCounts, savedWaysCounts, sizeof( savedWaysCounts ) );
	straightBudgetTraces = savedStraightTraces;
	wallPointTests = savedPts;
	wallEdgeProbes = savedProbes;
	wallEdgeChecks = savedChecks;
	wallEdgeFound = savedFound;
	common->Printf( "=== NPD EdgeFixture END ===\n" );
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
	const int maxLabels = Min( in.numLabels, SND_ROUTE_CORE_MAX_LABELS );
	bool marked[SND_ROUTE_CORE_MAX_LABELS];
	memset( marked, 0, sizeof( marked ) );
	for( int i = 0; i < in.numCandidates; i++ )
	{
		for( int at = in.candidates[i], steps = 0; at >= 0 && at < maxLabels && steps <= SND_ROUTE_MAX_HOPS; at = in.labels[at].parent, steps++ )
		{
			marked[at] = true;
		}
	}
	int edgeList[SND_ROUTE_CORE_MAX_LABELS];
	int numEdgeList = 0;
	int areaList[2 * SND_ROUTE_CORE_MAX_LABELS];
	int numAreaList = 0;
	for( int l = 0; l < maxLabels; l++ )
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
		if( c.exitEdge >= 0 && c.exitEdge < in.numEdges && numEdgeList < SND_ROUTE_CORE_MAX_LABELS )
		{
			edgeList[numEdgeList++] = c.exitEdge;
		}
		if( c.area >= 0 && c.area < in.numAreas && numAreaList < 2 * SND_ROUTE_CORE_MAX_LABELS )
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
		if( e.otherArea >= 0 && e.otherArea < in.numAreas && numAreaList < 2 * SND_ROUTE_CORE_MAX_LABELS )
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
