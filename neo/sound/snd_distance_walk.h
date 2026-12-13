//puncho - DL4b (R-DL-7, AXDLS-4): the energy law's unbaked route walk, plain: a resumable, budgeted enumeration of the
// portal chains from a sound's area to the listener's. Header only, static inline, no engine type: the engine's graph
// (snd_emitter.cpp, the render world's portals) and TOOLS/conv/dltest's ("dltest walk") are template arguments
#ifndef __SND_DISTANCE_WALK_H__
#define __SND_DISTANCE_WALK_H__

/*
===============================================================================

	The stock walk (snd_world.cpp's ResolveOrigin) searches every chain of up to 10 portals afresh each update and prunes
	by the distance it has found. Under the energy law a reach can be far longer than maxDistance, and a hub's chains are
	many: the first completion can lie thousands of portals into the enumeration. So the walk keeps its cursor: a depth
	first enumeration of simple chains (no area twice, at most SND_WALK_MAX_HOPS portals) in portal-ordinal order, the
	same whatever the poses and doors (topology only: nothing transient rejects a chain), resumed each update within its
	grant. A move of either end, a door opening or closing, keeps the cursor; a new area pair or a world cut (the epoch)
	roots it again. Each completion is evaluated at the poses and doors of its update; the best held is evaluated again
	at the current ones before any search, or released when it no longer exists. A finished enumeration starts the next
	at the following update (fair cycles), keeping the best.

	Budgets: an emitter's walk reads at most SND_WALK_EMITTER_EDGES portals in an update, every walk of a world update
	together at most SND_WALK_WORLD_EDGES. An edge inspected reads one; an evaluation reads each portal of its chain
	again, a completion's as well as the held best's revalidation (DL4 r2, AXDL4-4), so an edge is inspected only when
	the allowance left also covers its completion. Each walker is granted an equal share of the world's edges by last
	update's count of walkers. Round 2 (AXDL4-5): the longest waits are served first, whatever the loop's order. A
	walker granted less than the share waits one update more; at the next update the oldest waits that fit whole claim
	a reserve (the full tiers), the next wait the rest of the world's grants (the partial tier, first come), and the
	others what is left. A wait is served at most ceil( walkers / grants ) + 1 updates late while fewer than
	SND_WALK_AGES - 1 updates' worth of walkers wait (the last age holds every longer wait). Round 3 (AXDL4R-3): the
	last age is a queue. A walker reaching it takes a ticket; when that age is the partial tier, its grants go to the
	oldest tickets (from the least ticket waiting at the last update), whatever the loop's order, so a walker waits
	there at most about walkers / grants updates. Round 3 (AXDL4R-6): a walk tests its allowance before it reads an
	area's portal count, so a walk granted nothing reads nothing.

	The graph: int NumPortals( int area ) const; int OtherArea( int area, int ordinal ) const (-1 none); bool Evaluate(
	const sndWalkHop_t* chain, int hops, float& length, float point[3], unsigned int& shut ) const: the chain's length at
	this update's poses and doors, its last portal point and its shut portals (bit i: hop i adds the door increment),
	false when it no longer leads to the listener's area. A length past float range is FLT_MAX. Round 3 (AXDL4R-10):
	the engine's graph gives metres, its units summed in double (SndWalk_ChainMetres).

===============================================================================
*/

#define SND_WALK_MAX_HOPS		10			// snd_world.cpp's MAX_PORTAL_TRACE_DEPTH: portals in a chain
#define SND_WALK_EMITTER_EDGES	2048		// edges an emitter's walk may inspect in one update
#define SND_WALK_WORLD_EDGES	16384		// edges every walk of one world update may inspect together
#define SND_WALK_MIN_SHARE		64			// the least share a walker is granted before the world's edges run out
#define SND_WALK_DOOR_MAX		3.402823466e+38f	//puncho - DL4 r2 (AXDL4-13): FLT_MAX, where an infinite increment stops
#define SND_WALK_AGES			64			//puncho - DL4 r2 (AXDL4-5): the waits counted, in updates (the last: any longer)

struct sndWalkHop_t
{
	int				area;			// the area the hop leaves
	int				ordinal;		// the portal it inspects or took, in the area's portal order
};

struct sndWalk_t					// one emitter's walk. 252 B (DL8b1: granted)
{
	sndWalkHop_t	cursor[SND_WALK_MAX_HOPS];	// the enumeration: depth frames, cursor[ 0 ] in the sound's area
	sndWalkHop_t	best[SND_WALK_MAX_HOPS];	// the best chain held: each hop's area and portal
	float			bestPoint[3];				// its last portal point at its last evaluation, units
	float			bestLength;					// its length then, the graph's (metres in the engine's, AXDL4R-10)
	float			lastSource[3];				// the poses of the last update, for the moves count
	float			lastListener[3];
	int				depth;
	int				bestHops;					// 0: no route held
	int				sourceArea;					// the root's area pair; -1 not rooted
	int				listenerArea;
	unsigned int	epoch;						// the world's walk epoch at the root
	unsigned int	cycles;						// enumerations finished since the root
	unsigned int	moves;						// updates since the root in which an end moved (counted only)
	unsigned int	inspected;					// edges since the root, revalidations included
	//puncho - DL4 r2 (AXDL4-3, AXDL4-5, AXDL4-9): the best's identity, advanced at each new, released or re-rooted
	// best and at each change of its shut portals (SndWalk_Key); its shut portals; the updates this walker has waited
	// for its share. A one-shot's outcome is its channel's own (idSoundChannel::routeSeen, routeFound)
	unsigned int	bestSerial;
	unsigned int	bestShut;
	unsigned char	waited;
	unsigned char	pad[3];
	unsigned int	ticket;						//puncho - DL4 r3 (AXDL4R-3): its place at the last age, taken on reaching it
	int				granted;					//puncho - DL8b1 (AXDL4R2-2): this update's grants, first pass and second
};

struct sndWalkWorld_t				// one world's budget of an update and its counts
{
	int				share;						// this update's grant a walker
	int				reserve;					// the full tiers' edges: waits of at least fullAge
	int				reserveTier;				// the partial tier's edges: waits of tierAge, first come
	int				left;						// the rest of the world's edges
	int				fullAge;					// SND_WALK_AGES: no full tier
	int				tierAge;					// SND_WALK_AGES: no partial tier
	int				walkers;					// walks run this update
	int				walkersLast;
	int				deferred;					// walkers granted less than the share this update
	int				inspected;					// portals read this update: edges, evaluations, revalidations
	int				backlog;					// walks left part way through an enumeration this update
	unsigned int	delayedStarts;				// channels whose first walked update held no route (cumulative)
	unsigned int	expiredShots;				// walked one-shots that ended with no route held for them (cumulative)
	int				waiting[SND_WALK_AGES];		// this update's walkers by their wait after it; 0: granted the share
	//puncho - DL4 r3 (AXDL4R-3): the last age's queue. The next ticket; this update's window (capCount tickets from
	// capBase) when the last age is the partial tier, else 0; the least ticket at the last age seen this update
	unsigned int	ticketNext;
	unsigned int	capBase;
	int				capCount;
	unsigned int	capLeast;
	int				capSeen;
};

// s_doorDistanceAdd as the walk adds it: not a number or below 0 is 0; DL4 r2 (AXDL4-13): any finite increment whole,
// an infinite one FLT_MAX (a chain through it is past any reach)
static inline float SndWalk_DoorAdd( const float units )
{
	return ( units >= 0.0f ) ? ( ( units < SND_WALK_DOOR_MAX ) ? units : SND_WALK_DOOR_MAX ) : 0.0f;
}

// the world's update: the share by last update's walkers; DL4 r2 (AXDL4-5): the reserve for last update's longest
// waits, from the oldest age down. The ages that fit whole in the world's grants are the full tiers, the next age the
// partial tier with the grants left; a walker of a full tier draws on both, one of the partial tier on its own
static inline void SndWalk_BeginUpdate( sndWalkWorld_t& w )
{
	w.walkersLast = w.walkers;
	int share = SND_WALK_WORLD_EDGES / ( ( w.walkersLast > 0 ) ? w.walkersLast : 1 );
	share = ( share < SND_WALK_MIN_SHARE ) ? SND_WALK_MIN_SHARE : ( ( share > SND_WALK_EMITTER_EDGES ) ? SND_WALK_EMITTER_EDGES : share );
	w.share = share;
	const int grants = SND_WALK_WORLD_EDGES / share;
	int claimed = 0;
	int tier = 0;
	w.fullAge = SND_WALK_AGES;
	w.tierAge = SND_WALK_AGES;
	for( int age = SND_WALK_AGES - 1; age >= 1; age-- )
	{
		if( w.waiting[age] == 0 )
		{
			continue;
		}
		if( claimed + w.waiting[age] > grants )
		{
			w.tierAge = age;
			tier = grants - claimed;
			break;
		}
		claimed += w.waiting[age];
		w.fullAge = age;
	}
	w.reserve = claimed * share;
	w.reserveTier = tier * share;
	w.left = SND_WALK_WORLD_EDGES - w.reserve - w.reserveTier;
	//puncho - DL4 r3 (AXDL4R-3): at the last age the partial tier's grants go to the oldest tickets, from the least last
	// update saw there (the tickets of that age are taken in order, so the oldest is always among them)
	w.capBase = w.capLeast;
	w.capCount = ( w.tierAge == SND_WALK_AGES - 1 ) ? tier : 0;
	w.capSeen = 0;
	for( int age = 0; age < SND_WALK_AGES; age++ )
	{
		w.waiting[age] = 0;
	}
	w.walkers = 0;
	w.deferred = 0;
	w.inspected = 0;
	w.backlog = 0;
}

static inline void SndWalk_Clear( sndWalk_t& walk )
{
	walk = sndWalk_t();
	walk.sourceArea = -1;
	walk.listenerArea = -1;
}

// the walk's root: kept while the area pair and the epoch stand, whatever the poses (a move is only counted)
static inline void SndWalk_Root( sndWalk_t& walk, const int sourceArea, const int listenerArea, const unsigned int epoch,
								 const float source[3], const float listener[3] )
{
	bool moved = false;
	for( int k = 0; k < 3; k++ )
	{
		moved = moved || walk.lastSource[k] != source[k] || walk.lastListener[k] != listener[k];
		walk.lastSource[k] = source[k];
		walk.lastListener[k] = listener[k];
	}
	if( walk.sourceArea == sourceArea && walk.listenerArea == listenerArea && walk.epoch == epoch )
	{
		walk.moves += moved ? 1 : 0;
		return;
	}
	walk.depth = 1;
	walk.cursor[0].area = sourceArea;
	walk.cursor[0].ordinal = 0;
	walk.bestHops = 0;
	walk.bestSerial++;
	walk.sourceArea = sourceArea;
	walk.listenerArea = listenerArea;
	walk.epoch = epoch;
	walk.cycles = 0;
	walk.moves = 0;
	walk.inspected = 0;
}

//puncho - DL4 r3 (AXDL4R-3): the walk's tier this update: 2 a full tier, 1 the partial tier, 0 none. At the last age the
// partial tier holds the window's tickets only (unsigned: a ticket before capBase is far past the window)
static inline int SndWalk_Tier( const sndWalkWorld_t& w, const sndWalk_t& walk )
{
	if( walk.waited >= w.fullAge )
	{
		return 2;
	}
	if( walk.waited != w.tierAge )
	{
		return 0;
	}
	return ( w.tierAge < SND_WALK_AGES - 1 || walk.ticket - w.capBase < ( unsigned int )w.capCount ) ? 1 : 0;
}

// the edges this walk may read now: its share, from the reserves first when its wait is in a tier (AXDL4-5)
static inline int SndWalk_Allowance( const sndWalkWorld_t& w, const sndWalk_t& walk )
{
	const int tier = SndWalk_Tier( w, walk );
	int pool = w.left;
	pool += ( tier == 2 ) ? w.reserve + w.reserveTier : ( ( tier == 1 ) ? w.reserveTier : 0 );
	return ( w.share < pool ) ? w.share : pool;
}

// the identity of the route the walk holds, for the channels' handoff (AXDL4-3): -1 none, else below -1 (the baked
// keys are 0 and up)
static inline int SndWalk_Key( const sndWalk_t& walk )
{
	return ( walk.bestHops > 0 ) ? -2 - ( int )( walk.bestSerial & 0x3fffffffu ) : -1;
}

// the best held, again at this update's poses and doors (a portal read a hop), then the enumeration resumed within the
// allowance. A best the allowance cannot revalidate, or that no longer leads to the listener, is released. DL4 r2
// (AXDL4-4): an edge is inspected only when the allowance left covers it and its completion's evaluation (a read a hop
// of the chain), which is charged too. Gives the portals read
template< class graph_t >
static inline int SndWalk_Advance( sndWalk_t& walk, const graph_t& graph, const int allowance )
{
	int used = 0;
	if( walk.bestHops > 0 )
	{
		if( allowance < walk.bestHops )
		{
			walk.bestHops = 0;
			walk.bestSerial++;
			return 0;
		}
		used = walk.bestHops;
		unsigned int shut = 0;
		if( !graph.Evaluate( walk.best, walk.bestHops, walk.bestLength, walk.bestPoint, shut ) )
		{
			walk.bestHops = 0;
			walk.bestSerial++;
		}
		else if( shut != walk.bestShut )
		{
			walk.bestShut = shut;		// a door of the held chain opened or shut: its length stepped (AXDL4-3)
			walk.bestSerial++;
		}
	}
	while( walk.depth > 0 )
	{
		//puncho - DL4 r3 (AXDL4R-6): the allowance before the area's portal count (the render world's is a list walk): the
		// least any read needs is an edge one hop up, after a step back, with its completion. A walk granted nothing, or
		// not that, reads no count and keeps its place (a step back waits with it)
		if( used + walk.depth > allowance )
		{
			break;
		}
		sndWalkHop_t& top = walk.cursor[walk.depth - 1];
		if( top.ordinal >= graph.NumPortals( top.area ) )
		{
			walk.depth--;		// this area's portals are done: back to the portal that led here, then its next
			if( walk.depth > 0 )
			{
				walk.cursor[walk.depth - 1].ordinal++;
			}
			continue;
		}
		if( used + 1 + walk.depth > allowance )
		{
			break;				// AXDL4-4: this edge and a completion's evaluation are not covered; it waits
		}
		used++;
		const int other = graph.OtherArea( top.area, top.ordinal );
		bool onChain = ( other < 0 );
		for( int i = 0; i < walk.depth && !onChain; i++ )
		{
			onChain = ( walk.cursor[i].area == other );
		}
		if( !onChain && other == walk.listenerArea )
		{
			float length = 0.0f;
			float point[3] = { 0.0f, 0.0f, 0.0f };
			unsigned int shut = 0;
			used += walk.depth;		// AXDL4-4: the evaluation reads the chain's portals again
			if( graph.Evaluate( walk.cursor, walk.depth, length, point, shut ) && ( walk.bestHops == 0 || length < walk.bestLength ) )
			{
				for( int i = 0; i < walk.depth; i++ )
				{
					walk.best[i] = walk.cursor[i];
				}
				walk.bestHops = walk.depth;
				walk.bestLength = length;
				walk.bestShut = shut;
				walk.bestSerial++;
				for( int k = 0; k < 3; k++ )
				{
					walk.bestPoint[k] = point[k];
				}
			}
			top.ordinal++;
		}
		else if( !onChain && walk.depth < SND_WALK_MAX_HOPS )
		{
			walk.cursor[walk.depth].area = other;		// into the next area; its portals from the first
			walk.cursor[walk.depth].ordinal = 0;
			walk.depth++;
		}
		else
		{
			top.ordinal++;		// an area on the chain, or the tenth portal not reaching the listener
		}
	}
	if( walk.depth == 0 )
	{
		walk.cycles++;			// the enumeration is finished: the next one starts at the following update
		walk.depth = 1;
		walk.cursor[0].area = walk.sourceArea;
		walk.cursor[0].ordinal = 0;
	}
	walk.inspected += ( unsigned int )used;
	return used;
}

// the update's account of one walk: its edges from its tiers' reserves first (AXDL4-5), its wait (granted less than
// the share: one update more; else 0), and the backlog (part way through an enumeration)
static inline void SndWalk_Charge( sndWalkWorld_t& w, sndWalk_t& walk, const int allowance, const int used )
{
	w.walkers++;
	w.inspected += used;
	const int tier = SndWalk_Tier( w, walk );	//puncho - DL4 r3 (AXDL4R-3): the partial tier at the last age, its window
	const bool full = ( tier == 2 );
	const int fromReserve = full ? ( ( used < w.reserve ) ? used : w.reserve ) : 0;
	const int rest = used - fromReserve;
	const int fromTier = ( tier != 0 ) ? ( ( rest < w.reserveTier ) ? rest : w.reserveTier ) : 0;
	w.reserve -= fromReserve;
	w.reserveTier -= fromTier;
	w.left -= rest - fromTier;
	const bool deferred = ( allowance < w.share );
	walk.granted = allowance;	//puncho - DL8b1 (AXDL4R2-2): the second pass's rest of the share
	const unsigned char was = walk.waited;
	walk.waited = deferred ? ( unsigned char )( ( walk.waited < SND_WALK_AGES - 1 ) ? walk.waited + 1 : SND_WALK_AGES - 1 ) : 0;
	//puncho - DL4 r3 (AXDL4R-3): a walker reaching the last age takes the next ticket and keeps it while it waits there;
	// the least ticket waiting there is the next update's window start
	if( walk.waited == SND_WALK_AGES - 1 )
	{
		if( was != SND_WALK_AGES - 1 )
		{
			walk.ticket = w.ticketNext++;
		}
		if( w.capSeen == 0 || ( int )( walk.ticket - w.capLeast ) < 0 )
		{
			w.capLeast = walk.ticket;
			w.capSeen = 1;
		}
	}
	w.waiting[walk.waited]++;
	w.deferred += deferred ? 1 : 0;
	w.backlog += ( walk.depth != 1 || walk.cursor[0].ordinal != 0 ) ? 1 : 0;
}

//puncho start - DL8b1 (AXDL4R2-2): the second pass. The first grants as above in the emitters' order, and a window's
// tickets that do not come leave its grants idle: an alternating cohort of 257 walkers at the last age, the window
// always on the cohort away, read nothing for 512 updates. After every emitter's update the world (snd_world.cpp's
// WalkIdle) gives the edges the first pass left (SndWalk_Idle) to the walkers it deferred, a longer wait first, then
// the older ticket at the last age (SndWalk_Before; the world's order after that): each resumes within the rest of its
// share (SndWalk_Second; the route it finds is held from the next update), and one whose grants reach the share is served
// (its wait 0). No edge stays idle while a walker deferred in its update could read it. Fixture: walk.cohort
static inline int SndWalk_Idle( const sndWalkWorld_t& w )
{
	return w.reserve + w.reserveTier + w.left;
}

static inline bool SndWalk_Before( const sndWalk_t& a, const sndWalk_t& b )
{
	if( a.waited != b.waited )
	{
		return a.waited > b.waited;
	}
	return a.waited == SND_WALK_AGES - 1 && ( int )( a.ticket - b.ticket ) < 0;
}

// a deferred walk's second grant: the rest of its share from the idle edges, never less than a step on from its place
// with the held best's revalidation (a smaller allowance would release the best, SndWalk_Advance); the reads it spent
template< class graph_t >
static inline int SndWalk_Second( sndWalkWorld_t& w, sndWalk_t& walk, const graph_t& graph )
{
	const int rest = w.share - walk.granted;
	const int idle = SndWalk_Idle( w );
	const int allowance = ( rest < idle ) ? rest : idle;
	if( allowance < walk.bestHops + walk.depth + 1 )
	{
		return 0;
	}
	const bool backlogBefore = ( walk.depth != 1 || walk.cursor[0].ordinal != 0 );
	const int used = SndWalk_Advance( walk, graph, allowance );
	w.inspected += used;
	int take = used;
	const int fromLeft = ( take < w.left ) ? take : w.left;
	w.left -= fromLeft;
	take -= fromLeft;
	const int fromTier = ( take < w.reserveTier ) ? take : w.reserveTier;
	w.reserveTier -= fromTier;
	w.reserve -= take - fromTier;
	walk.granted += allowance;
	if( walk.granted >= w.share && walk.waited != 0 )
	{
		w.waiting[walk.waited]--;
		walk.waited = 0;
		w.waiting[0]++;
		w.deferred--;
	}
	const bool backlog = ( walk.depth != 1 || walk.cursor[0].ordinal != 0 );
	w.backlog += ( backlog ? 1 : 0 ) - ( backlogBefore ? 1 : 0 );
	return used;
}
//puncho end

//puncho - DL4 r3 (AXDL4R-10): a chain's length in metres from its units summed in double (its legs and door increments:
// two finite increments can pass float range together, a true length the metres hold); false when not a number. Past
// float range it is FLT_MAX metres. 0.0254f is the engine's DOOM_TO_METERS
#define SND_WALK_UNIT_M			( ( double )0.0254f )
static inline bool SndWalk_ChainMetres( const double units, float& metres )
{
	const double m = units * SND_WALK_UNIT_M;
	if( m != m )
	{
		return false;
	}
	metres = ( float )( ( m < ( double )SND_WALK_DOOR_MAX ) ? m : ( double )SND_WALK_DOOR_MAX );
	return true;
}

// a channel's first update on the walk: delayed when no route is held for it. DL4 r2 (AXDL4-9): routed is the
// channel's own (a route held within its range)
static inline void SndWalk_Started( sndWalkWorld_t& w, const bool routed )
{
	w.delayedStarts += routed ? 0u : 1u;
}

// a channel ended: a one-shot the walk served (walkedOneShot) that no update held a route for (routed: the channel's
// own, across every root of its emitter's walk; AXDL4-9)
static inline void SndWalk_ShotEnded( sndWalkWorld_t& w, const bool walkedOneShot, const bool routed )
{
	w.expiredShots += ( walkedOneShot && !routed ) ? 1u : 0u;
}

//puncho start - DL8b1 (AXDL4R-7): a channel's outcome at one update of its emitter's walk (snd_emitter.cpp's WalkRoute).
// walked: the walk ran (else the emitter was in view, or in no area: the path direct); routed: a route held within the
// channel's own range at this update (walked: the walk's best; direct: the straight metres). Its first update with a
// route, direct included, is its start, never delayed, and success (round 2 counted a shot heard direct on its first
// update as delayed, then expired, once a hub's walk served it); a walked update before any route is its delayed start,
// counted once. A direct update outside the channel's own range is no success (round 2 gave a delayed short-reach shot
// success on entering the listener's area out of its range). seen: its start counted; found: success at any update
static inline void SndWalk_Outcome( sndWalkWorld_t& w, bool& seen, bool& found, const bool walked, const bool routed )
{
	if( !seen && ( walked || routed ) )
	{
		SndWalk_Started( w, routed );
		seen = true;
	}
	found = found || routed;
}
//puncho end

#endif /* !__SND_DISTANCE_WALK_H__ */
