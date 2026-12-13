//puncho - C4-R: the mailboxes fence ownership; no convolver query crosses it.
#include "snd_reverbmix.h"
#include <assert.h>
#include <math.h>
#include <string.h>
#include <xmmintrin.h>

static_assert( SND_IR_MAX_PARTITIONS == SND_CONV_MAX_PARTITIONS, "Room partition caps must agree" );

static_assert( sizeof( sndIRRecord_t ) == 7 * sizeof( float ), "Room builder record is seven floats" );

//puncho - R2b1 (WP-R2b R-R2-13 to R-R2-26, R-R2-55 to R-R2-59, R-R2-63, R-R2-64): the room pool. Six instances, each
// entry i of the frame being instance i.
//puncho - R2d3 (R-R2-41): the wrappers over it (Init( a, b ), Tick) and their legacy mode in Run are gone.
//puncho - R2b2 (R-R2-18, R-R2-19, R-R2-60): FED admission within maxLive and the budget, one preemption at a time
// with its reserved slot, and eviction for a FED load.
idSoundReverbMix::idSoundReverbMix() :
	instance{}, held{}, failed{}, mapSerial( 0 ), incarnations( 0 ), numHeld( 0 ), numFailed( 0 ), nextFailed( 0 ),
	loadingSlot( -1 ), claimSlot( -1 ), preemptSlot( -1 ), reserveSlot( -1 ), reserveZone( -1 ), challengeZone( -1 ),
	challengeSlot( -1 ), challengeMs( 0.0f ), numAbove( 0 ), above{}, numClaimants( 0 ), claimantZone{}, claimantCost{}, resizeCalls( 0 ), lastOffered( SND_MIX_MAX_ROOMS - 1 ),
	initialized( false )
{
	for ( instance_t& s : instance )
	{
		s.zone = -1;
	}
}

bool idSoundReverbMix::Init()
{
	if ( initialized )
	{
		return false;
	}
	for ( instance_t& s : instance )
	{
		s = instance_t{};
		s.zone = -1;
	}
	resizeCalls = 0;
	lastOffered = SND_MIX_MAX_ROOMS - 1;
	initialized = true;
	ReclaimAll();
	return true;
}

size_t idSoundReverbMix::ArenaBytes( int capacity )
{
	const size_t one = idSoundConvolver::MemoryBytes( capacity );
#ifdef USE_SOUND_MIXER
	const size_t aligned = ( one + 15 ) & ~( size_t )15;
	return one > 0 ? 2 * aligned : 0;
#else
	return one;
#endif
}

bool idSoundReverbMix::Attach( int i, void* memory, int capacity )
{
	if ( !initialized || i < 0 || i >= SND_MIX_MAX_ROOMS || instance[i].state != SND_ROOM_FREE || instance[i].memory != NULL )
	{
		return false;
	}
	if ( !convolver[i].Init( memory, capacity ) )
	{
		// R-R2-56: offered again only after SND_ROOM_ATTACH_RETRY further ResizeCandidate calls
		instance[i].retryCall = resizeCalls + SND_ROOM_ATTACH_RETRY;
		return false;
	}
#ifdef USE_SOUND_MIXER
	const size_t stride = ( idSoundConvolver::MemoryBytes( capacity ) + 15 ) & ~( size_t )15;
	if ( !convolverZX[i].Init( ( unsigned char* )memory + stride, capacity ) )
	{
		convolver[i].Shutdown();
		instance[i].retryCall = resizeCalls + SND_ROOM_ATTACH_RETRY;
		return false;
	}
#endif
	instance[i].memory = memory;
	instance[i].capacity = capacity;
	instance[i].retryCall = 0;
	return true;
}

void* idSoundReverbMix::Detach( int i )
{
	if ( !initialized || i < 0 || i >= SND_MIX_MAX_ROOMS || instance[i].state != SND_ROOM_FREE || instance[i].memory == NULL )
	{
		return NULL;
	}
#ifdef USE_SOUND_MIXER
	convolverZX[i].Shutdown();
#endif
	convolver[i].Shutdown();
	void* memory = instance[i].memory;
	instance[i].memory = NULL;
	instance[i].capacity = 0;
	return memory;
}

int idSoundReverbMix::ResizeCandidate( int capacity, int count )
{
	resizeCalls++;
	count = count < 0 ? 0 : count > SND_MIX_MAX_ROOMS ? SND_MIX_MAX_ROOMS : count;
	capacity = capacity > 0 ? capacity : 0;
	// R-R2-56 (SR2cde-1): retirement first, so that a failing take never holds it up
	for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		const instance_t& s = instance[i];
		if ( s.state == SND_ROOM_FREE && s.memory != NULL && ( i >= count || s.capacity != capacity ) )
		{
			return i;
		}
	}
	if ( capacity == 0 )
	{
		return -1;
	}
	for ( int n = 1; n <= SND_MIX_MAX_ROOMS; n++ )
	{
		const int i = ( lastOffered + n ) % SND_MIX_MAX_ROOMS;
		if ( i < count && instance[i].memory == NULL && resizeCalls > instance[i].retryCall )
		{
			lastOffered = i;
			return i;
		}
	}
	return -1;
}

void idSoundReverbMix::FreeInstance( int i )
{
	instance_t& s = instance[i];
	s.state = SND_ROOM_FREE;
	s.zone = -1;
	s.zeroSequence = s.releaseSequence = s.fadeSequence = s.lastLive = 0;
	s.closing = s.discard = s.faded = s.zeroed = s.fed = false;
	s.cost = 0;
#ifdef USE_SOUND_MIXER
	s.levels = false;
#endif
	if ( loadingSlot == i )
	{
		loadingSlot = -1;
	}
	if ( claimSlot == i )
	{
		claimSlot = -1;
	}
	if ( reserveSlot == i )
	{
		// R-R2-19: a reservation ends with its slot (R2b2 r2: C's load there keeps it, as Run moves it past this call)
		reserveSlot = reserveZone = -1;
	}
	if ( preemptSlot == i )
	{
		preemptSlot = -1;	// R2b2 r2: the preemption's close ends FREE
	}
}

// R-R2-55: a close keeps the held values and starts over its zero sequence; a discarded instance holds no zone.
void idSoundReverbMix::Close( int i, bool discard )
{
	instance_t& s = instance[i];
	if ( s.state == SND_ROOM_LIVE && !s.closing )
	{
		// A previous zero input does not prove that the return's zero was mixed.
		s.closing = true;
		s.zeroSequence = s.fadeSequence = 0;
		s.faded = s.zeroed = false;
	}
	if ( discard )
	{
		s.discard = true;
#ifdef USE_SOUND_MIXER
		s.levels = false;
#endif
		if ( reserveSlot == i )
		{
			reserveSlot = reserveZone = -1;	// a discarded slot returns FREE: nothing is kept for C
		}
	}
}

void idSoundReverbMix::ReclaimAll()
{
	for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		if ( instance[i].memory != NULL )
		{
			convolver[i].Flush();
#ifdef USE_SOUND_MIXER
			convolverZX[i].Flush();
#endif
		}
		FreeInstance( i );
	}
	mapSerial = 0;
	numFailed = nextFailed = 0;
	loadingSlot = claimSlot = -1;
	preemptSlot = reserveSlot = reserveZone = challengeZone = challengeSlot = -1;
	challengeMs = 0.0f;
	numAbove = numClaimants = 0;
}

void idSoundReverbMix::Shutdown()
{
	if ( !initialized )
	{
		return;
	}
	ReclaimAll();
	for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		if ( instance[i].memory != NULL )
		{
#ifdef USE_SOUND_MIXER
			convolverZX[i].Shutdown();
#endif
			convolver[i].Shutdown();
			instance[i].memory = NULL;
			instance[i].capacity = 0;
		}
	}
	initialized = false;
}

int idSoundReverbMix::Capacity( int i ) const
{
	assert( i >= 0 && i < SND_MIX_MAX_ROOMS );
	return instance[i].capacity;
}

int idSoundReverbMix::State( int i ) const
{
	assert( i >= 0 && i < SND_MIX_MAX_ROOMS );
	return instance[i].state;
}

int idSoundReverbMix::Zone( int i ) const
{
	assert( i >= 0 && i < SND_MIX_MAX_ROOMS );
	return instance[i].zone;
}

int idSoundReverbMix::SlotOfZone( int zone ) const
{
	for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		const instance_t& s = instance[i];
		if ( s.state == SND_ROOM_LIVE && !s.closing && s.fed && s.zone == zone )
		{
			return i;
		}
	}
	return -1;
}

void idSoundReverbMix::CancelSource()
{
	if ( loadingSlot >= 0 )
	{
		FreeInstance( loadingSlot );
	}
#ifdef USE_SOUND_MIXER
	builder.BeginStored( sndIRStoredView_t() );
#endif
}

#ifdef USE_SOUND_MIXER
bool idSoundReverbMix::GetBuiltLevels( unsigned int serial, int zone, sndIRLevel_t& early, sndIRLevel_t& late,
									   unsigned int* incarnation ) const
{
	for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		const instance_t& s = instance[i];
		if ( s.state >= SND_ROOM_READY && !s.discard && s.levels && s.zone == zone && s.levelZone == zone &&
			s.levelSerial == serial && s.levelIncarnation == s.incarnation )
		{
			early = s.early;
			late = s.late;
			if ( incarnation != NULL )
			{
				*incarnation = s.incarnation;
			}
			return true;
		}
	}
	return false;
}
#endif

// R-R2-64: the caller's bits when TickRooms checked them, else the internal list.
bool idSoundReverbMix::IsFailed( const sndReverbMixIn_t& in, int zone ) const
{
	if ( in.zoneFailed != NULL )
	{
		return ( ( in.zoneFailed[zone >> 3] >> ( zone & 7 ) ) & 1 ) != 0;
	}
	for ( int f = 0; f < numFailed; f++ )
	{
		if ( failed[f] == zone )
		{
			return true;
		}
	}
	return false;
}

void idSoundReverbMix::SetFailed( const sndReverbMixIn_t& in, int zone )
{
	if ( in.zoneFailed != NULL )
	{
		in.zoneFailed[zone >> 3] |= (unsigned char)( 1 << ( zone & 7 ) );
		return;
	}
	// When full the oldest entry goes: a zone failing again after 16 others is retried once more.
	failed[nextFailed] = zone;
	nextFailed = ( nextFailed + 1 ) % SND_ROOM_MAX_FAILED;
	if ( numFailed < SND_ROOM_MAX_FAILED )
	{
		numFailed++;
	}
}

// R-R2-63: the instance LOADING, READY, LIVE or RELEASING with the zone and not discarded; -1: none.
int idSoundReverbMix::Holder( int zone ) const
{
	for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		const instance_t& s = instance[i];
		if ( s.state != SND_ROOM_FREE && !s.discard && s.zone == zone )
		{
			return i;
		}
	}
	return -1;
}

const idSoundReverbMix::heldWant_t* idSoundReverbMix::WantOf( int zone ) const
{
	for ( int h = 0; h < numHeld; h++ )
	{
		if ( held[h].want.zone == zone )
		{
			return &held[h];
		}
	}
	return NULL;
}

// R-R2-22: a LIVE room's values come from its want; held when it has none, kept while it closes. R2b2: taken at its
// admission too, so that a room closed in the tick it is admitted (a HOLD's claim) keeps its own zone's values.
void idSoundReverbMix::TakeWant( int i, const sndRoomWant_t& want )
{
	instance_t& s = instance[i];
	s.earlyGain = want.earlyGain;
	s.lateGain = want.lateGain;
	s.filterCoef = want.filterCoef;
	memcpy( s.encode, want.encode, sizeof( s.encode ) );
#ifdef USE_SOUND_MIXER
	s.foaWeight = want.foaWeight;
#endif
}

//puncho - R2b2 (R-R2-18): the FED rank: the higher score first, ties the lower zone.
static bool SndRoom_Above( const sndRoomWant_t& a, const sndRoomWant_t& b )
{
	return a.score > b.score || ( a.score == b.score && a.zone < b.zone );
}

// R-R2-57, R-R2-60: the READY room that a HOLD's claim (fed NULL) or a FED load frees: never a HOLD-wanted one; lowest
// priority first (unwished, RING, PREPARE from the list's end, FED by lowest score; ties the lower slot). A FED load
// takes only a room ranking below its own want, and never the reserved slot (R-R2-19).
int idSoundReverbMix::ReadyVictim( const sndRoomWant_t* fed ) const
{
	int victim = -1, victimRank = 0;
	float victimKey = 0.0f;
	for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		const heldWant_t* w = instance[i].state == SND_ROOM_READY ? WantOf( instance[i].zone ) : NULL;
		if ( instance[i].state != SND_ROOM_READY || ( w != NULL && w->want.kind == SND_ROOM_WANT_HOLD ) )
		{
			continue;
		}
		if ( fed != NULL && ( i == reserveSlot || ( w != NULL && w->want.kind == SND_ROOM_WANT_FED && !SndRoom_Above( *fed, w->want ) ) ) )
		{
			continue;
		}
		const int rank = w == NULL ? 0 : w->want.kind == SND_ROOM_WANT_RING ? 1 : w->want.kind == SND_ROOM_WANT_PREPARE ? 2 : 3;
		const float key = w == NULL || rank == 1 ? 0.0f : rank == 2 ? (float)-w->order : w->want.score;
		if ( victim < 0 || rank < victimRank || ( rank == victimRank && key < victimKey ) )
		{
			victim = i;
			victimRank = rank;
			victimKey = key;
		}
	}
	return victim;
}

// R-R2-57, R-R2-19: the LIVE room that a HOLD's claim or a FED challenger closes: never a closing or HOLD-wanted one; a
// ringing room with the fewest tail blocks first, else the FED-wanted room of the lowest score; ties the lower slot.
int idSoundReverbMix::LiveVictim( const bool usable[SND_MIX_MAX_ROOMS], const int tail[SND_MIX_MAX_ROOMS] ) const
{
	int victim = -1;
	bool victimRings = false;
	float victimScore = 0.0f;
	for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		const instance_t& s = instance[i];
		const heldWant_t* w = s.state == SND_ROOM_LIVE && !s.closing && usable[i] ? WantOf( s.zone ) : NULL;
		if ( s.state != SND_ROOM_LIVE || s.closing || !usable[i] || ( w != NULL && w->want.kind == SND_ROOM_WANT_HOLD ) )
		{
			continue;
		}
		const bool rings = w == NULL || w->want.kind > SND_ROOM_WANT_FED;
		if ( victim < 0 || ( rings && ( !victimRings || tail[i] < tail[victim] ) ) ||
			( !rings && !victimRings && w->want.score < victimScore ) )
		{
			victim = i;
			victimRings = rings;
			victimScore = rings ? 0.0f : w->want.score;
		}
	}
	return victim;
}

//puncho - R2b2 r6 (DR-516, AXB2S5-1): each outstanding claimant of a retired slot keeps its place and price in the HOLD
// floor until its room is LIVE, its load fails or its want is no longer HOLD (a new map forgets them all). Forgets the
// claimants that ended, adds the others' prices to cost and returns their count.
int idSoundReverbMix::Claimants( const sndReverbMixIn_t& in, int& cost )
{
	int count = 0;
	for ( int k = numClaimants - 1; k >= 0; k-- )
	{
		const heldWant_t* w = WantOf( claimantZone[k] );
		const int i = Holder( claimantZone[k] );
		if ( w == NULL || w->want.kind != SND_ROOM_WANT_HOLD || IsFailed( in, claimantZone[k] ) || ( i >= 0 && instance[i].state >= SND_ROOM_LIVE ) )
		{
			numClaimants--;	// the last entry, counted already, takes its place
			claimantZone[k] = claimantZone[numClaimants];
			claimantCost[k] = claimantCost[numClaimants];
		}
		else
		{
			count++;
			cost += claimantCost[k];
		}
	}
	return count;
}

void idSoundReverbMix::TickRooms( const sndReverbMixIn_t& in, sndMixRoom_t out[SND_MIX_MAX_ROOMS] )
{
	assert( initialized );
	// R-R2-64: the caller's bits only for this map and at their full extent; else the internal list, nothing read or
	// written past what was given
	sndReverbMixIn_t rooms = in;
	if ( in.zoneFailed == NULL || in.zoneFailedBytes < ( in.numZones + 7 ) / 8 || in.zoneFailedSerial != in.mapSerial )
	{
		assert( in.zones == NULL || in.numZones <= 0 );
		rooms.zoneFailed = NULL;
	}
	Run( rooms, out );
}

// One tick in R-R2-59's order: statuses; map, cut, no source; resize targets; release fences; admission; HOLD's claim;
// loading; written entries.
void idSoundReverbMix::Run( const sndReverbMixIn_t& in, sndMixRoom_t out[SND_MIX_MAX_ROOMS] )
{
	memset( out, 0, SND_MIX_MAX_ROOMS * sizeof( *out ) );
	bool idle = in.zones == NULL && in.mapSerial == mapSerial;
	for ( int i = 0; i < SND_MIX_MAX_ROOMS && idle; i++ )
	{
		idle = instance[i].state == SND_ROOM_FREE;
	}
	if ( idle )
	{
		return;
	}
	assert( in.zones == NULL || in.zoneStride >= (int)sizeof( sndIRRecord_t ) );
	// No source (R-R2-17, AXB1S-5): no records, a stride too short or no zone
	const float* zones = in.zoneStride >= (int)sizeof( sndIRRecord_t ) && in.numZones > 0 ? in.zones : NULL;
#ifdef USE_SOUND_MIXER
	//puncho: R1b2 (R-R1-15, SR12-1): B1 has records and no map; B2 a valid map with the same count; anything else
	// (NONE, a B2 without its map, a B1 with one) has no rooms. A failed B2 never becomes B1.
	const sndIRStoredMap_t* stored = NULL;
	if ( in.bakeKind == SND_IR_BAKE_B2 && zones != NULL && in.storedIR != NULL && in.storedIR->IsValid() &&
		in.storedIR->NumZones() == in.numZones )
	{
		stored = in.storedIR;
	}
	else if ( in.bakeKind != SND_IR_BAKE_B1 || in.storedIR != NULL )
	{
		zones = NULL;
	}
#endif
	const float send = in.send >= 0.0f && in.send <= 4.0f ? in.send : 0.0f;
#ifdef USE_SOUND_MIXER
	//puncho: R1b2 (R-R1-11, EX5-7): the map serial guards the old map's bytes (a new serial frees every loading slot below);
	// this drop is defensive
	if ( in.mapSerial != mapSerial ) { builder.BeginStored( sndIRStoredView_t() ); }
#endif
	const bool newMap = in.mapSerial != mapSerial;
	mapSerial = in.mapSerial;

	// Inputs held (R-R2-15): the first SND_ROOM_MAX_WANTS, in range, of a known kind; of a zone's wants the strongest
	// kind's first. held[] keeps the winners in list order.
	numHeld = 0;
	if ( zones != NULL && in.wants != NULL )
	{
		const int count = in.numWants < SND_ROOM_MAX_WANTS ? in.numWants : SND_ROOM_MAX_WANTS;
		for ( int w = 0; w < count; w++ )
		{
			const sndRoomWant_t& want = in.wants[w];
			if ( want.zone < 0 || want.zone >= in.numZones || want.kind < SND_ROOM_WANT_HOLD || want.kind > SND_ROOM_WANT_PREPARE )
			{
				continue;
			}
			int h = 0;
			while ( h < numHeld && held[h].want.zone != want.zone )
			{
				h++;
			}
			assert( h == numHeld );	// one want a zone is the caller's rule
			if ( h < numHeld )
			{
				if ( held[h].want.kind <= want.kind )
				{
					continue;
				}
				memmove( &held[h], &held[h + 1], ( numHeld - h - 1 ) * sizeof( held[0] ) );
				numHeld--;
			}
			heldWant_t& kept = held[numHeld++];
			kept.order = w;
			kept.want.zone = want.zone;
			kept.want.kind = want.kind;
			const float score = isfinite( want.score ) ? want.score : -SND_ROOM_SCORE_MAX;
			kept.want.score = score > SND_ROOM_SCORE_MAX ? SND_ROOM_SCORE_MAX : score < -SND_ROOM_SCORE_MAX ? -SND_ROOM_SCORE_MAX : score;
			// The room path's gain contract (DR-489) and the mixer's own filter rule (SR2ab2-9)
			kept.want.earlyGain = SndRoom_CleanGain( want.earlyGain );
			kept.want.lateGain = SndRoom_CleanGain( want.lateGain );
			kept.want.filterCoef = SndRoom_CleanFilter( want.filterCoef );
			for ( int o = 0; o < 2; o++ )
			{
				for ( int k = 0; k < 4; k++ )
				{
					kept.want.encode[o][k] = SndRoom_CleanGain( want.encode[o][k] );
				}
			}
#ifdef USE_SOUND_MIXER
			const float fwClean = SndRoom_CleanGain( want.foaWeight );
			kept.want.foaWeight = fwClean > 0.0f ? fwClean : 0.0f;
#endif
		}
	}
	//puncho - R2b2 (R-R2-18): the FED wants in rank order, indices into held[]
	int fed[SND_ROOM_MAX_WANTS];
	int numFed = 0;
	for ( int h = 0; h < numHeld; h++ )
	{
		if ( held[h].want.kind != SND_ROOM_WANT_FED )
		{
			continue;
		}
		int n = numFed++;
		for ( ; n > 0 && SndRoom_Above( held[h].want, held[fed[n - 1]].want ); n-- )
		{
			fed[n] = fed[n - 1];
		}
		fed[n] = h;
	}
	const int targetCount = in.targetCount < 0 ? 0 : in.targetCount > SND_MIX_MAX_ROOMS ? SND_MIX_MAX_ROOMS : in.targetCount;
	const int targetCapacity = in.targetCapacity > 0 ? in.targetCapacity : 0;

	// Statuses (R-R2-16, R-R2-55): only a status of a live slot's current incarnation says anything of it.
	bool same[SND_MIX_MAX_ROOMS];
	int tail[SND_MIX_MAX_ROOMS];
	for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		instance_t& s = instance[i];
		const sndMixRoomStatus_t* status = in.roomStatus != NULL ? &in.roomStatus[i] : NULL;
		same[i] = status != NULL && s.state == SND_ROOM_LIVE && status->incarnation == s.incarnation;
		tail[i] = same[i] && status->tail > 0 ? status->tail : 0;
		if ( same[i] && s.closing && s.fadeSequence != 0 && in.statusSequence >= s.fadeSequence && status->faded )
		{
			s.faded = true;
		}
	}

	// Map, cut, no source (R-R2-17)
	if ( newMap )
	{
		for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
		{
			if ( instance[i].state >= SND_ROOM_LIVE )
			{
				Close( i, true );
			}
			else if ( instance[i].state != SND_ROOM_FREE )
			{
				FreeInstance( i );
			}
		}
		numFailed = nextFailed = 0;
		reserveSlot = reserveZone = -1;	// R2b2 r2: the zones are the new map's; a preemption's close stays outstanding
		numClaimants = 0;
	}
	for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		const int state = instance[i].state;
		if ( in.cut && state == SND_ROOM_LIVE )
		{
			Close( i, false );
		}
		if ( zones == NULL && ( state == SND_ROOM_LOADING || state == SND_ROOM_READY ) )
		{
			FreeInstance( i );
		}
	}

	// Resize targets (R-R2-56): an obsolete slot takes no load and no admission and is emptied.
	bool usable[SND_MIX_MAX_ROOMS];
	for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		const instance_t& s = instance[i];
		usable[i] = s.memory != NULL && i < targetCount && s.capacity == targetCapacity;
		if ( usable[i] || s.state == SND_ROOM_FREE )
		{
			continue;
		}
		if ( s.state >= SND_ROOM_LIVE )
		{
			Close( i, true );
		}
		else
		{
			FreeInstance( i );
		}
	}

	//puncho - R2b2 r2 (DR-509): before the fences the reservation drops when C's zone is no longer wanted FED or can never
	// be admitted (failed, or its READY room priced above the budget alone), or when a FED want, served or not, ranks above
	// C that did not in the last tick (reading 4 changed).
	const int maxLive = in.maxLive < 1 ? 1 : in.maxLive > SND_MIX_MAX_ROOMS ? SND_MIX_MAX_ROOMS : in.maxLive;
	//puncho start - TE7a2b (AXTE7A2A-O-2, -P-1, DR-717, DR-718): the near input's price, SND_CONV_NEAR_UNITS, reserved once
	// out of the budget the FED rooms share, only while the echoes are on and a HOLD want is held (P's room, whose slot
	// alone the tap line and the near input play). No room's cached price and no plan's changes (CostUnits, the response
	// alone), and no slot is charged for it, so a draining slot whose near ring still counts down costs nothing more.
	// Echoes off: the budget as build 161's, bit for bit
	bool nearFed = false;
	for ( int h = 0; h < numHeld && in.echoes && !nearFed; h++ )
	{
		nearFed = held[h].want.kind == SND_ROOM_WANT_HOLD;
	}
	const int fullBudget = in.liveBudget > 0 ? in.liveBudget : 0;
	const int liveBudget = !nearFed ? fullBudget : fullBudget > SND_CONV_NEAR_UNITS ? fullBudget - SND_CONV_NEAR_UNITS : 0;
	//puncho end
	if ( reserveZone >= 0 )
	{
		const heldWant_t* c = WantOf( reserveZone );
		const int holder = Holder( reserveZone );
		bool keep = c != NULL && c->want.kind == SND_ROOM_WANT_FED && !IsFailed( in, reserveZone ) &&
			( holder < 0 || instance[holder].state != SND_ROOM_READY || instance[holder].cost <= liveBudget );
		for ( int f = 0; keep && f < numFed && &held[fed[f]] != c; f++ )
		{
			int a = 0;
			while ( a < numAbove && above[a] != held[fed[f]].want.zone )
			{
				a++;
			}
			keep = a < numAbove;
		}
		numAbove = 0;
		for ( int f = 0; keep && f < numFed && &held[fed[f]] != c; f++ )
		{
			above[numAbove++] = held[fed[f]].want.zone;
		}
		if ( !keep )
		{
			reserveSlot = reserveZone = -1;
		}
	}

	// Release fences (R-R2-16): a status of this incarnation at or after the zero sequence, then live 0 published, then
	// its acknowledgement. Only a ringing room releases naturally, when drained; a HOLD-wanted room never does.
	int retiredSlot = -1, retiredZone = -1;	// R2b2 r3 (DR-513, AXB2S2-1): a victim retired here, and its owner C
	for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		instance_t& s = instance[i];
		if ( s.state == SND_ROOM_RELEASING && in.acknowledged >= s.releaseSequence )
		{
			// Even a status claiming no tail is not permission to touch the instance.
			// The acknowledgement is permission; a forced close always flushes first. With no source (AXB1S-5) the
			// room has nothing to return to and goes FREE as a discarded one does.
			const bool drop = s.discard || zones == NULL;
			if ( s.closing || drop )
			{
				convolver[i].Flush();
#ifdef USE_SOUND_MIXER
				convolverZX[i].Flush();
#endif
			}
			if ( drop )
			{
				FreeInstance( i );
				continue;
			}
			if ( s.closing )
			{
				// A history-only flush: a new incarnation, the levels kept and rebound to it (R-R2-58)
				s.incarnation = ++incarnations;
#ifdef USE_SOUND_MIXER
				s.levelIncarnation = s.incarnation;
#endif
			}
			s.state = SND_ROOM_READY;
			s.closing = s.faded = s.zeroed = false;
			s.zeroSequence = s.releaseSequence = s.fadeSequence = 0;
			if ( preemptSlot == i )
			{
				preemptSlot = -1;	// R2b2 r2: the preemption's fences are done; the next victim may close
			}
			if ( reserveSlot == i && Holder( reserveZone ) >= 0 )
			{
				reserveSlot = -1;	// DR-509: C has a room elsewhere: this victim retires; C's place stays protected
				retiredSlot = i;	// a HOLD taking it in this tick's admission or claim drops the reservation
				retiredZone = reserveZone;
			}
		}
		else if ( s.state == SND_ROOM_LIVE && same[i] && s.zeroSequence != 0 && in.statusSequence >= s.zeroSequence )
		{
			const heldWant_t* w = WantOf( s.zone );
			// R-R2-20 (R2b2): a room rings when its zone has no HOLD or FED want.
			const bool rings = w == NULL || w->want.kind > SND_ROOM_WANT_FED;
			if ( s.closing || ( rings && in.roomStatus[i].drained ) )
			{
				s.state = SND_ROOM_RELEASING;
				s.releaseSequence = in.published + 1;
			}
		}
	}

	// Admission (R-R2-59): HOLD on its slot, without cap or budget; then R2b2's FED. A HOLD taking the reserved slot ends
	// the reservation, and so does one taking the slot that retired for it in this tick (R2b2 r3, AXB2S2-1).
	for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		instance_t& s = instance[i];
		const heldWant_t* w = s.state == SND_ROOM_READY && usable[i] ? WantOf( s.zone ) : NULL;
		if ( w != NULL && w->want.kind == SND_ROOM_WANT_HOLD )
		{
			s.state = SND_ROOM_LIVE;
			s.zeroSequence = 0;
			TakeWant( i, w->want );
			if ( reserveSlot == i || ( i == retiredSlot && reserveZone == retiredZone ) )
			{
				reserveSlot = reserveZone = -1;
			}
		}
	}
	//puncho - R2b2 (R-R2-18): FED by rank. A READY room goes LIVE while fewer than maxLive rooms are live and not closing
	// and the costs of every LIVE room (closing ones too) and its own stay within the budget; the costs were cached on
	// this thread when each load completed, so no audio-owned convolver is read. The reserved slot, holding another zone
	// than C's, is not considered. R2b2 r3 (DR-513, the surplus rule): until C is admitted, a FED want ranked below C
	// leaves C one place under maxLive and C's price in the budget, its cached one or, while unknown, 128, the most a valid
	// room costs (CostUnits of 129 to 400 partitions); HOLD's priority and the charges of closing rooms are kept.
	int liveCount = 0, liveCost = 0, holdCount = 0, holdCost = 0, refused = 0;
	for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		if ( instance[i].state == SND_ROOM_LIVE )
		{
			liveCount += !instance[i].closing;
			liveCost += instance[i].cost;
			const heldWant_t* w = instance[i].closing ? NULL : WantOf( instance[i].zone );
			if ( w != NULL && w->want.kind == SND_ROOM_WANT_HOLD )
			{
				holdCount++;
				holdCost += instance[i].cost;
			}
		}
	}
	// R2b2 r4 (DR-514, AXB2S3-1): a HOLD whose claim took a slot retired for C counts with them until its room is LIVE: its
	// place and its price. R2b2 r5 (DR-515 (1)): the price is known from the claim, whose plan validated the zone's P
	// before it took the READY victim (AXB1S-2), so it is never unknown and no successor waits for it. The claimant
	// ends with its HOLD want, its failure or a new map. R2b2 r6 (DR-516, AXB2S5-1): every outstanding claimant counts.
	const int liveHolds = holdCount, liveHoldCost = holdCost;
	holdCount += Claimants( in, holdCost );
	// AXB2S2-2: a C of known price (its room READY) that the cap or the budget left by the non-closing HOLD rooms cannot
	// hold is never admitted: its reservation drops here, after this tick's HOLD admission.
	const int cSlot = reserveZone >= 0 ? Holder( reserveZone ) : -1;
	const bool cKnown = cSlot >= 0 && instance[cSlot].state == SND_ROOM_READY;
	if ( cKnown && ( holdCount >= maxLive || holdCost + instance[cSlot].cost > liveBudget ) )
	{
		reserveSlot = reserveZone = -1;
	}
	const int reservePrice = cKnown ? instance[cSlot].cost : SND_CONV_SHORT_PARTITIONS;
	for ( int f = 0; f < numFed; f++ )
	{
		const heldWant_t& fedWant = held[fed[f]];
		const int i = Holder( fedWant.want.zone );
		if ( i < 0 || instance[i].state != SND_ROOM_READY || !usable[i] || ( i == reserveSlot && instance[i].zone != reserveZone ) )
		{
			continue;
		}
		const heldWant_t* c = reserveZone >= 0 ? WantOf( reserveZone ) : NULL;
		const int keepPlace = c != NULL && SndRoom_Above( c->want, fedWant.want ) ? 1 : 0;
		const int keepCost = keepPlace ? reservePrice : 0;
		if ( liveCount + keepPlace < maxLive && keepCost + liveCost + instance[i].cost <= liveBudget )
		{
			instance[i].state = SND_ROOM_LIVE;
			instance[i].zeroSequence = 0;
			TakeWant( i, fedWant.want );
			liveCount++;
			liveCost += instance[i].cost;
			if ( instance[i].zone == reserveZone )
			{
				reserveSlot = reserveZone = -1;
			}
		}
		else
		{
			refused |= 1 << i;
		}
	}
	// R-R2-19: the challenger C, the first FED want by rank, not failed, whose READY room was refused above and alone fits
	// the budget, or that has no holder while every usable slot is LIVE. R2b2 r2: while a reservation stands the search
	// stops at its C (a lower want stays refused); a want above C may still challenge, and its decision takes the one
	// reservation. R2b2 r3 (AXB2S2-2): a READY room's price must fit the cap and the budget the non-closing HOLDs leave.
	int usableSlots = 0, liveSlots = 0;
	for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		usableSlots += usable[i];
		liveSlots += usable[i] && instance[i].state == SND_ROOM_LIVE;
	}
	const bool everyLive = usableSlots > 0 && liveSlots == usableSlots;
	const heldWant_t* owner = reserveZone >= 0 ? WantOf( reserveZone ) : NULL;
	const heldWant_t* challenger = NULL;
	for ( int f = 0; f < numFed && challenger == NULL; f++ )
	{
		const int z = held[fed[f]].want.zone, i = Holder( z );
		if ( !IsFailed( in, z ) && ( i >= 0 ? ( ( refused >> i ) & 1 ) != 0 && holdCount < maxLive &&
			holdCost + instance[i].cost <= liveBudget : everyLive ) )
		{
			challenger = &held[fed[f]];
		}
		if ( &held[fed[f]] == owner )
		{
			break;
		}
	}
	// One preemption at a time: a ringing victim closes at once; a FED one when C has stood 6 dB above it for 250 ms of
	// dtMs. An interval counts when the lead holds at both of its ends. R2b2 r2 (DR-509): the pair of C and the victim that
	// closes is timed, a new C or a new victim starting the count over; while the preemption's close is outstanding no
	// other starts, and the lead goes on being timed.
	const float dtMs = in.dtMs >= 0.0f && in.dtMs <= 1000000.0f ? in.dtMs : 0.0f;
	const int weakest = challenger != NULL ? LiveVictim( usable, tail ) : -1;
	const heldWant_t* weakestWant = weakest >= 0 ? WantOf( instance[weakest].zone ) : NULL;
	const bool ringingVictim = weakest >= 0 && ( weakestWant == NULL || weakestWant->want.kind > SND_ROOM_WANT_FED );
	bool preempt = ringingVictim;
	if ( weakest >= 0 && !ringingVictim && challenger->want.score >= weakestWant->want.score + 6.0f )
	{
		challengeMs = challengeZone == challenger->want.zone && challengeSlot == weakest ? challengeMs + dtMs : 0.0f;
		challengeZone = challenger->want.zone;
		challengeSlot = weakest;
		preempt = challengeMs >= 250.0f;
	}
	else
	{
		challengeZone = challengeSlot = -1;
		challengeMs = 0.0f;
	}
	// R2b2 r4 (DR-514, AXB2S3-1): C's own decision in the tick its victim's slot retired waits for HOLD's claim and the
	// load below: a HOLD may take that slot.
	int successor = -1;
	if ( preempt && preemptSlot < 0 && retiredSlot >= 0 && reserveZone == retiredZone && challenger == owner )
	{
		successor = weakest;
		preempt = false;
	}
	if ( preempt && preemptSlot < 0 )
	{
		Close( weakest, false );	// R-R2-55; it returns READY, flushed, reserved for C
		preemptSlot = reserveSlot = weakest;
		reserveZone = challenger->want.zone;
		retiredSlot = -1;	// R2b2 r3: the reservation has a slot again
		numAbove = 0;
		for ( int f = 0; f < numFed && &held[fed[f]] != challenger; f++ )
		{
			above[numAbove++] = held[fed[f]].want.zone;
		}
	}

	// R-R2-63 (c): a loading holder whose zone is no longer wished (HOLD, FED, PREPARE) is cancelled in this tick.
	if ( loadingSlot >= 0 )
	{
		const heldWant_t* w = WantOf( instance[loadingSlot].zone );
		if ( w == NULL || w->want.kind == SND_ROOM_WANT_RING )
		{
			FreeInstance( loadingSlot );
		}
	}

#ifdef USE_SOUND_MIXER
	const bool slice = !in.noSlice && !in.noIRSlice;
#else
	const bool slice = !in.noSlice;
#endif
	// HOLD's claim (R-R2-57): the first HOLD in list order whose zone has no holder and has not failed takes a FREE
	// usable slot; else a READY one of a zone not HOLD-wanted, freed at once; else the LOADING slot of such a zone;
	// else it closes a LIVE one of such a zone and is loaded there when it is FREE, one such close at a time.
	int holdZone = -1, holdSlot = -1;
	bool retiredClaimed = false;
	for ( int h = 0; h < numHeld && holdZone < 0; h++ )
	{
		const int z = held[h].want.zone;
		if ( held[h].want.kind == SND_ROOM_WANT_HOLD && Holder( z ) < 0 && !IsFailed( in, z ) )
		{
			holdZone = z;
		}
	}
	if ( holdZone >= 0 )
	{
		for ( int i = 0; i < SND_MIX_MAX_ROOMS && holdSlot < 0; i++ )
		{
			if ( usable[i] && instance[i].state == SND_ROOM_FREE )
			{
				holdSlot = i;
			}
		}
		// Lowest priority first: unwished, RING, PREPARE from the list's end, FED by lowest score; ties the lower slot.
		const int victim = holdSlot < 0 ? ReadyVictim( NULL ) : -1;
		bool takeLoading = false;
		if ( holdSlot < 0 && victim < 0 && loadingSlot >= 0 )
		{
			const heldWant_t* w = WantOf( instance[loadingSlot].zone );
			takeLoading = w == NULL || w->want.kind != SND_ROOM_WANT_HOLD;
		}
		// Ringing first, fewest tail blocks; then FED by lowest score (R2b2); ties the lower slot. R2b2 r2 (R-R2-19,
		// DR-509): the preemption's outstanding close, not a discard, is taken over first, so that the HOLD closes no
		// other room; its close becomes the claim's (a discard) and a reservation of that slot goes.
		int ringing = -1;
		if ( holdSlot < 0 && victim < 0 && !takeLoading && claimSlot < 0 )
		{
			const heldWant_t* r = preemptSlot >= 0 ? WantOf( instance[preemptSlot].zone ) : NULL;
			const bool adopt = preemptSlot >= 0 && !instance[preemptSlot].discard && ( r == NULL || r->want.kind != SND_ROOM_WANT_HOLD );
			ringing = adopt ? preemptSlot : LiveVictim( usable, tail );
		}
		// R-R2-64 (AXB1S-2): the zone's plan before any victim is taken. A HOLD that no usable slot holds takes none and
		// fails as the update's destination (a loading update with no load running); the victims stay as they were.
		// AXB1S2-1: with no victim either (targets that no attached slot meets, every usable slot a HOLD's, releasing or
		// closing for a claim) the HOLD waits and nothing fails: the failure needs a destination. AXB1S2-2: the plan runs
		// with the loading path's FTZ and DAZ, and the caller's whole register, status flags too, is restored.
		bool fits = true;
		int planCost = 0;	// R2b2 r5 (DR-515 (1)): the planned P's CostUnits, the price of a claimant of the retired slot
		if ( holdSlot < 0 && ( victim >= 0 || takeLoading || ringing >= 0 ) )
		{
			const unsigned int planMode = _mm_getcsr();
			_mm_setcsr( planMode | 0x8040 );
			sndIRRecord_t holdRecord;
			memcpy( &holdRecord, (const unsigned char*)zones + (size_t)holdZone * (size_t)in.zoneStride, sizeof( holdRecord ) );
			bool planned = true;
#ifdef USE_SOUND_MIXER
			sndIRPlan_t need = {};
			if ( stored != NULL )
			{
				sndIRStoredView_t holdView;
				sndIRLevel_t holdEarly, holdLate;
				planned = stored->GetZoneIR( holdZone, holdView ) && idSoundIRBuilder::PlanStored( holdView, need ) &&
					idSoundIRBuilder::ReadStoredLevels( holdView, holdEarly, holdLate );
			}
			else
			{
				idSoundIRBuilder::PlanRecord( holdRecord, need );
			}
			const int partitions = need.numPartitions;
#else
			// AXB1S-2 in the off build: Begin's own length rule on a builder of the stack, since the class's may hold a
			// running load
			idSoundIRBuilder holdBuilder;
			holdBuilder.Begin( holdRecord, 1000u + (unsigned int)holdZone );
			const int partitions = holdBuilder.NumPartitions();
#endif
			_mm_setcsr( planMode );
			fits = planned && partitions <= targetCapacity;
			planCost = idSoundConvolver::CostUnits( partitions );
			if ( !fits && slice && loadingSlot < 0 )
			{
#ifdef USE_SOUND_MIXER
				if ( planned )
				{
					// DR-458's refusal, counted for the warning as at the load
					refusedRooms++;
					refusedZone = holdZone;
					refusedPartitions = partitions;
				}
#endif
				SetFailed( in, holdZone );
			}
		}
		if ( fits && victim >= 0 )
		{
			if ( victim == retiredSlot && reserveZone == retiredZone )
			{
				reserveSlot = reserveZone = -1;	// R2b2 r3 (AXB2S2-1): the HOLD takes the slot that retired for C
				// R2b2 r4 (DR-514): and counts in the HOLD floor until its room is LIVE; r6 (DR-516): beside every earlier
				// claimant still outstanding, one entry a zone (a claimant whose slot another HOLD took may claim again)
				int k = 0;
				while ( k < numClaimants && claimantZone[k] != holdZone )
				{
					k++;
				}
				assert( k < SND_ROOM_MAX_WANTS );	// each entry is a distinct zone with a HOLD want read in this tick
				numClaimants += k == numClaimants;
				claimantZone[k] = holdZone;
				claimantCost[k] = planCost;
				retiredClaimed = true;
			}
			FreeInstance( victim );
			holdSlot = victim;
		}
		else if ( fits && takeLoading )
		{
			holdSlot = loadingSlot;
			FreeInstance( holdSlot );
		}
		else if ( fits && ringing >= 0 )
		{
			Close( ringing, true );
			claimSlot = ringing;
		}
	}

	// Loading (R-R2-21): one destination and at most one slice in an update; none in a fence-only tick. The loading
	// holder continues its cursor (R-R2-63 (a)); else HOLD's claim; else (R2b2) the reserved slot, READY again, for C;
	// else FED by rank into the lowest FREE usable slot or a READY room ranking below it (R-R2-60); else PREPARE in list
	// order into the lowest FREE usable slot or the READY usable slot of an unwished zone live longest ago. A zone with
	// a holder or failed is skipped; R2b2 r2 (DR-509): so is C's zone while a slot is reserved for its load.
	if ( slice && zones != NULL )
	{
		int prepare = loadingSlot, zone = prepare >= 0 ? instance[prepare].zone : -1;
		if ( prepare < 0 && holdSlot >= 0 )
		{
			prepare = holdSlot;
			zone = holdZone;
		}
		if ( prepare < 0 && holdZone < 0 && reserveSlot >= 0 && instance[reserveSlot].state == SND_ROOM_READY &&
			Holder( reserveZone ) < 0 && !IsFailed( in, reserveZone ) )
		{
			prepare = reserveSlot;
			zone = reserveZone;
			reserveSlot = -1;
			FreeInstance( prepare );
			reserveSlot = prepare;	// R2b2 r2 (DR-509 reading 5): the reservation stays through C's load, to C's admission
		}
		const sndRoomWant_t* fedLoad = NULL;
		for ( int f = 0; f < numFed && prepare < 0 && holdZone < 0 && zone < 0; f++ )
		{
			const int z = held[fed[f]].want.zone;
			if ( Holder( z ) < 0 && !IsFailed( in, z ) && !( reserveSlot >= 0 && z == reserveZone ) )
			{
				zone = z;
				fedLoad = &held[fed[f]].want;
			}
		}
		for ( int h = 0; h < numHeld && prepare < 0 && holdZone < 0 && zone < 0; h++ )
		{
			const int z = held[h].want.zone;
			if ( held[h].want.kind == SND_ROOM_WANT_PREPARE && Holder( z ) < 0 && !IsFailed( in, z ) )
			{
				zone = z;
			}
		}
		if ( prepare < 0 && zone >= 0 )
		{
			for ( int i = 0; i < SND_MIX_MAX_ROOMS && prepare < 0; i++ )
			{
				if ( usable[i] && instance[i].state == SND_ROOM_FREE )
				{
					prepare = i;
				}
			}
			if ( prepare < 0 && fedLoad != NULL )
			{
				prepare = ReadyVictim( fedLoad );
				if ( prepare >= 0 )
				{
					FreeInstance( prepare );
				}
			}
			else if ( prepare < 0 )
			{
				for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
				{
					if ( instance[i].state == SND_ROOM_READY && WantOf( instance[i].zone ) == NULL && i != reserveSlot &&
						( prepare < 0 || instance[i].lastLive < instance[prepare].lastLive ) )
					{
						prepare = i;
					}
				}
				if ( prepare >= 0 )
				{
					FreeInstance( prepare );
				}
			}
		}
		if ( prepare >= 0 )
		{
			// The builder runs with flush-to-zero and denormals-are-zero; the caller's mode is restored.
			const unsigned int savedMode = _mm_getcsr();
			_mm_setcsr( savedMode | 0x8040 );
			instance_t& next = instance[prepare];
			bool ok = true;
			if ( prepare != loadingSlot )
			{
				// R1's chains, each result checked; a refused or failed room takes no BeginIR (PX5-4).
				// DR-314: byte stride belongs to the caller; roomSize or padding is skipped.
				sndIRRecord_t record;
				memcpy( &record, (const unsigned char*)zones + (size_t)zone * (size_t)in.zoneStride, sizeof( record ) );
#ifdef USE_SOUND_MIXER
				sndIRPlan_t plan = {};
				sndIRStoredView_t view;
				if ( stored != NULL )
				{
					//puncho: R1b2 (R-R1-15, SR12-1): GetZoneIR -> PlanStored/ReadStoredLevels -> BeginStored, stored seed
					sndIRLevel_t early, late;
					ok = stored->GetZoneIR( zone, view ) && idSoundIRBuilder::PlanStored( view, plan ) &&
						idSoundIRBuilder::ReadStoredLevels( view, early, late );
				}
				else
				{
					idSoundIRBuilder::PlanRecord( record, plan );
				}
				if ( ok && plan.numPartitions > next.capacity )
				{
					// DR-458: longer than the slot holds: the zone fails and plays dry, counted for the warning
					refusedRooms++;
					refusedZone = zone;
					refusedPartitions = plan.numPartitions;
					ok = false;
				}
				if ( ok )
				{
					convolver[prepare].BeginIR();
					convolverZX[prepare].BeginIR();
					if ( stored != NULL )
					{
						ok = builder.BeginStored( view );
					}
					else
					{
						builder.Begin( record, 1000u + (unsigned int)zone );
					}
					if ( ok )
					{
						const int16_t* foaPtr = ( in.zoneFoa != NULL && in.zoneFoaBins > 0 ) ?
							in.zoneFoa + ( size_t )zone * ( size_t )in.zoneFoaBins * 9 : NULL;
						builder.SetZoneFoa( foaPtr, in.zoneFoaBins );
					}
				}
#else
				builder.Begin( record, 1000u + (unsigned int)zone );
				ok = builder.NumPartitions() <= next.capacity;
				if ( ok )
				{
					convolver[prepare].BeginIR();
				}
#endif
				if ( ok )
				{
					next.state = SND_ROOM_LOADING;
					next.zone = zone;
					loadingSlot = prepare;
				}
			}
			if ( ok )
			{
				float left[SND_IR_PARTITION], right[SND_IR_PARTITION];
#ifdef USE_SOUND_MIXER
				float zOut[SND_IR_PARTITION], xOut[SND_IR_PARTITION];
				//puncho: R1b2 (R-R1-15, DR-385): the stored or B1 partitions of this update, one destination
				const int budget = stored != NULL ? SND_RVB_STORED_PARTITIONS_PER_UPDATE : SND_RVB_B1_PARTITIONS_PER_UPDATE;
#else
				const int budget = SND_RVB_B1_PARTITIONS_PER_UPDATE;	// AXB1S-3: one B1 slice in both builds
#endif
				for ( int n = 0; ok && n < budget && builder.PartitionsDone() < builder.NumPartitions(); n++ )
				{
					const int partition = builder.PartitionsDone();
#ifdef USE_SOUND_MIXER
					ok = builder.NextPartitionFOA( left, right, zOut, xOut );
					if ( ok )
					{
						convolver[prepare].LoadPartition( partition, left, right );
						convolverZX[prepare].LoadPartition( partition, zOut, xOut );
					}
#else
					ok = builder.NextPartition( left, right );
					if ( ok )
					{
						convolver[prepare].LoadPartition( partition, left, right );
					}
#endif
				}
				if ( builder.PartitionsDone() == builder.NumPartitions() )
				{
					convolver[prepare].EndIR( builder.NumPartitions() );
#ifdef USE_SOUND_MIXER
					convolverZX[prepare].EndIR( builder.NumPartitions() );
#endif
					next.incarnation = ++incarnations;
					next.cost = idSoundConvolver::CostUnits( builder.NumPartitions() );	// R2b2: the budget's price, cached
#ifdef USE_SOUND_MIXER
					// R-R2-58: the levels before the builder is used again; a getter's false is R-R2-64's terminal
					// failure, never READY (AXB1S-6)
					ok = builder.GetEarlyLevels( next.early ) && builder.GetLateLevels( next.late );
					next.levels = ok;
					next.levelSerial = mapSerial;
					next.levelZone = zone;
					next.levelIncarnation = next.incarnation;
#endif
					if ( ok )
					{
						next.state = SND_ROOM_READY;
						loadingSlot = -1;
					}
				}
			}
			_mm_setcsr( savedMode );
			if ( !ok )
			{
				// R-R2-64: a terminal failure frees the slot and is not retried on this map; it used this update.
				FreeInstance( prepare );
				SetFailed( in, zone );
			}
		}
	}

	// R2b2 r4 (DR-514, AXB2S3-1): C's held decision. A HOLD that took the retired slot (the reservation gone with it) is
	// counted beside the non-closing HOLDs at its claim's price (r5, DR-515 (1)), fence-only update or busy builder alike:
	// the successor's close starts only if C, at its cached price or 128, fits beside them; else it does not start, in
	// this update or while that claimant stands and C does not fit, and C's timed lead is kept (DR-515 (3)). A claimant
	// whose load failed here holds no place. With no such claim the close starts as it would have before the claim.
	// R2b2 r6 (DR-516, AXB2S5-1): every claimant still outstanding is counted, this update's and the earlier ones.
	if ( successor >= 0 && retiredClaimed )
	{
		int floorCost = liveHoldCost;
		const int floorCount = liveHolds + Claimants( in, floorCost );
		const int c = Holder( challenger->want.zone );
		const int cPrice = c >= 0 && instance[c].state == SND_ROOM_READY ? instance[c].cost : SND_CONV_SHORT_PARTITIONS;
		if ( floorCount >= maxLive || floorCost + cPrice > liveBudget )
		{
			successor = -1;	// the lead stays as timed: the next update's challenger search decides again
		}
	}
	if ( successor >= 0 )
	{
		Close( successor, false );	// as the decision above
		preemptSlot = reserveSlot = successor;
		reserveZone = challenger->want.zone;
		numAbove = 0;
		for ( int f = 0; f < numFed && &held[fed[f]] != challenger; f++ )
		{
			above[numAbove++] = held[fed[f]].want.zone;
		}
	}

	// What is written (R-R2-22). A close keeps the held values with the input at 0: the rooms path asks the mixer's
	// fade and writes every target 0 once a status of this incarnation reports it faded.
	for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		instance_t& s = instance[i];
		s.fed = false;
		if ( s.state != SND_ROOM_LIVE )
		{
			continue;
		}
		const heldWant_t* w = s.closing ? NULL : WantOf( s.zone );
		if ( w != NULL )
		{
			TakeWant( i, w->want );
		}
		s.fed = w != NULL && w->want.kind <= SND_ROOM_WANT_FED;	// R2b2: a HOLD or an admitted FED want
		const bool zero = s.closing && s.faded;
		sndMixRoom_t& entry = out[i];
		entry.convolver = &convolver[i];
		entry.inGain = s.fed ? send : 0.0f;
		entry.earlyGain = zero || !in.heard ? 0.0f : s.earlyGain;
		entry.lateGain = zero || !in.heard ? 0.0f : s.lateGain;
		entry.filterCoef = zero ? 0.0f : s.filterCoef;	// AXB1S-7: every target 0, the held value kept
		if ( !zero )
		{
			memcpy( entry.encode, s.encode, sizeof( entry.encode ) );
		}
		entry.incarnation = s.incarnation;
		entry.live = 1;
		entry.fadeOut = s.closing;
		if ( s.closing )
		{
			if ( entry.fadeOut && s.fadeSequence == 0 )
			{
				s.fadeSequence = in.published + 1;
			}
			if ( zero && !s.zeroed )
			{
				s.zeroed = true;
				s.zeroSequence = in.published + 1;
			}
		}
		else if ( s.fed )
		{
			s.zeroSequence = 0;
		}
		else if ( s.zeroSequence == 0 )
		{
			// The first publication of this ringing episode; a feed starts the episode over.
			s.zeroSequence = in.published + 1;
		}
		s.lastLive = in.published + 1;
	}
}

#ifdef USE_SOUND_MIXER
void idSoundReverbMix::FillFoa( idSoundConvolver* outZX[SND_MIX_MAX_ROOMS], float outWeight[SND_MIX_MAX_ROOMS] )
{
	// F3-02: cap active Z/X twin convolvers to at most 2 live slots (preferring HOLD wants, then highest foaWeight)
	// so audio-thread twin work stays bounded without reducing s_acousticRooms 4 or DR-718's liveBudget.
	int activeSlots[SND_MIX_MAX_ROOMS];
	bool activeHold[SND_MIX_MAX_ROOMS];
	int numActive = 0;
	for ( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		if ( instance[i].state == SND_ROOM_LIVE )
		{
			outZX[i] = &convolverZX[i];
			outWeight[i] = instance[i].foaWeight;
			if ( outWeight[i] > 0.0f )
			{
				const heldWant_t* hw = WantOf( instance[i].zone );
				activeSlots[numActive] = i;
				activeHold[numActive] = ( hw != NULL && hw->want.kind == SND_ROOM_WANT_HOLD );
				numActive++;
			}
		}
		else
		{
			outZX[i] = NULL;
			outWeight[i] = 0.0f;
		}
	}
	static const int SND_MAX_ACTIVE_TWINS = 2;
	if ( numActive > SND_MAX_ACTIVE_TWINS )
	{
		// Keep top 2 by (HOLD desc, foaWeight desc, slot index asc); zero the rest
		for ( int a = 0; a < SND_MAX_ACTIVE_TWINS; a++ )
		{
			int best = a;
			for ( int b = a + 1; b < numActive; b++ )
			{
				const int sa = activeSlots[best], sb = activeSlots[b];
				const bool better = ( activeHold[b] != activeHold[best] ) ? activeHold[b] :
					( instance[sb].foaWeight != instance[sa].foaWeight ) ? ( instance[sb].foaWeight > instance[sa].foaWeight ) : ( sb < sa );
				if ( better )
				{
					best = b;
				}
			}
			if ( best != a )
			{
				const int ts = activeSlots[a]; activeSlots[a] = activeSlots[best]; activeSlots[best] = ts;
				const bool th = activeHold[a]; activeHold[a] = activeHold[best]; activeHold[best] = th;
			}
		}
		for ( int k = SND_MAX_ACTIVE_TWINS; k < numActive; k++ )
		{
			outWeight[activeSlots[k]] = 0.0f;
		}
	}
}
#endif
