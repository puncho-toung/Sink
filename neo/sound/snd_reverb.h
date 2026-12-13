//puncho - SB4-L (R-SB4-1, R-SB4-8 to R-SB4-14, R-SB4-30, R-SB4-34; SEAMS section 3): the reverb of one sound world, its map hooks and the probe lookup
#ifndef __SND_REVERB_H__
#define __SND_REVERB_H__

/*
===============================================================================

	idSoundReverb is the member reverb of every idSoundWorldLocal. LoadMapAcoustics hands it a baked map (the begin
	hook, step 11) and FreeMapAcoustics takes it back (the end hook); the world's destructor detaches it. At most once per
	update of the gated arm (place W1, before the emitter loop), once armed, in the playing world and with the listener
	in an area the bake has, it turns the listener's place and the door states into the five targets of R-SB4-33 and a
	zone. SB4-Z smooths them and drives the two reverbs from Tick, which the XAudio2 back end
	(SB4-C) calls. On a map with no bake nothing here runs but the member's construction and destruction: Init zeroes
	it from the world's constructor, Detach (a free of NULL and DetachReverb) runs from its destructor, and it costs its
	memory (C-SB6m). Main thread only; nothing here is saved or sent.

	Included by snd_local.h after idSoundSmooth and before idSoundWorldLocal.

===============================================================================
*/

// SEAMS section 3: the frame the reverb hands the back end each tick. submix[0] is reverb A, submix[1] B; param[] holds the 24
// fields of XAUDIO2FX_REVERB_PARAMETERS in the SDK's declaration order, as floats (SB4-C rounds the integer fields).
// disabledMidTail: an effect was disabled while its tail rang, so A and B are made again at the next begin (R-SB4-5).
// releaseOwner: the back end clears its owner after applying the frame. The first line also opens R-SB4-33's block
static const int REVERB_LOG_PARAMS = 24;
struct reverbCarrierSubmix_t { int32 enabled; float busLevel; float returnGain; float param[ REVERB_LOG_PARAMS ]; };
struct reverbCarrierFrame_t { reverbCarrierSubmix_t submix[ 2 ]; bool disabledMidTail; bool releaseOwner; };
// SB4-Z: R-SB4-33's reverbLogSubmix_t and reverbLogFrame_t follow here

// R-SB4-30 and H1 (SB4-C's line): the send level of every voice of a gated world that is not SSF_GLOBAL. In snd_reverb.cpp
extern idCVar s_acousticReverbSend;
#if defined( USE_SOUND_MIXER )
extern idCVar s_acousticReverbFadeMs; //puncho - C4-R
extern idCVar s_acousticReverbSendDistance;
#endif

// R-SB4-33's target[]: ln T_mid, ln( T_low / T_mid ), ln( T_high / T_mid ), earlyDb, lateDb
static const int REVERB_NUM_TARGETS = 5;
static const int REVERB_PLACE_ROOMS = 256;		//puncho - NPB: the place glides' rooms (snd_acousticfile.h's SND_ROOMS_MAX_MAP)

class idSoundAcoustics;
class idSoundWorldLocal;
struct reverbBlendRecord_t;		// R-SB4-34's table, one per probe then one per area default; snd_reverb.cpp
struct reverbPortalOpen_t;		// open[], one per double portal (C-SB67); snd_reverb.cpp
struct reverbFloodArea_t;		// the flood's record of one visited area and the entries it settled; snd_reverb.cpp
struct reverbFloodOffer_t;		// an entry offered to an area, waiting in the flood's frontier; snd_reverb.cpp
#if defined( USE_SOUND_MIXER )
//puncho start - R3a3 (R-R3-76): the preparation's frozen input. pool is read only for GetBuiltLevels on the main thread;
// liveZones are the zones of LIVE instances not closing (at most 6); lastLiveP and usableSlots are the hardware's;
// zoneFailed is the pool's failure bits (NULL none); decode an SND_MIX_DECODE_*; suit the enviro suit
//puncho - R3b3 round 3 (AXR3b3S2-3): roomPrepared and bootstrap, the hardware's two latches as this first ordinary tick
// reads them before its TickRooms (the capture head's RSH_I_ROOM_PREPARED and RSH_I_BOOTSTRAP)
class idSoundReverbMix;
struct sndRoomWant_t;
struct sndRoomPrepIn_t { unsigned int mapSerial; const idSoundReverbMix* pool; const int* liveZones; int numLiveZones; int lastLiveP;
	int usableSlots; const unsigned char* zoneFailed; int decode; bool suit; bool roomPrepared; bool bootstrap; };
struct reverbRoomTrack_t;		// R-R3-79: one a zone, the smoothers, the plain track and the last route; snd_reverb.cpp
struct reverbRoomRecord_t;		// R-R3-87 (not retail): one resolved zone of the last preparation; snd_reverb.cpp
struct reverbRoomCapture_t;		// R-R3-87 (not retail): the last preparation's own inputs, wants and send; snd_reverb.cpp
struct sndRoomTrackOut_t;
//puncho end
struct reverbRoomCandidate_t;	// R3b1 (R-R3-40): one a zone, this serial's source sums; snd_reverb.cpp
//puncho start - TE8 (TE8-DESIGN 1 to 3, TE8-DESIGN-R1 1 to 4; DR-762, DR-763): source-side echoes, the main thread's state.
// A note is one channel the emitter pass found blocked in his room this update (idSoundChannel::UpdateHardwareBody, after its
// voice's Start or Update): the channel (emitter and logical channel: an identity, never read through), its point, its wall
// loss, its own send as published, the dry's level with no distance, excess or carry (the shader's and its fades, the add in),
// the energy law it plays by, the pan's inner radius, its weight in his set, and its voice (an idSoundVoice the publication
// reads the mixer slot and generation of: the design's "resolved at publication"; never read here)
#define REVERB_SOURCE_NOTES			128
struct reverbSourceNote_t
{
	const void*				emitter;
	const void*				voice;
	int						channel;
	int						emitterIndex;		// for the print alone
	const char*				shader;				// the decl's name, this update only (the print)
	float					origin[3];
	float					lossDb;
	float					send;
	//puncho - CR45 (R10): the send before the source tap's fall, the lines' score and their sigma's footing; send stays the
	// published one, which the level's divide cancels
	float					scoreSend;
	float					shaderDb;
	float					innerUnits;
	float					echoWeight;			// ListenerEchoWeight's w (the command takes it as SndVoice_EchoQ's byte)
	sndDistanceResolved_t	law;
	unsigned char			unclamped;
	unsigned char			reserved[3];
	//puncho - TE8 r1 (AXTE8-O-5): the emitter's creation (AllocSoundEmitter's admitBorn), with emitter and channel the holder's
	// identity: an emitter freed and its object reused is another holder. Not its index: a live emitter's index moves when another
	// is freed (snd_world.cpp, the last one takes the freed one's place); not the voice's generation: each shot is a new one
	unsigned long long		born;
};
// One candidate tap of a line: the section's plane and the mirror tap chosen on it (index into the section's taps), and its
// verdict (REVERB_SOURCE_*) with the points it was proved at; a verdict outlives the set's changes by plane (a tap that leaves
// and comes back while the holder stands keeps it)
struct reverbSourceTap_t
{
	int						plane;
	int						tap;
	float					provedS[3];
	float					provedL[3];
	unsigned char			verdict;
	unsigned char			reserved[3];
};
// A line: free, held (its holder's taps proved and filled each update it is heard) or released (a holder losing the line to a
// challenger, or unheard 1 s: its share falls to 0 over REVERB_SOURCE_FALL_MS, then it is free). s is
// DR-763's share played, q / ( u^2 h ), slewed: up over the taps' crossover (REVERB_SOURCE_RISE_MS), down over
// REVERB_SOURCE_FALL_MS. serial: the line's identity in the frame (a new holder, a new value; 0 free)
//puncho - TE8 r1 (AXTE8-O-3): the switch's going (or his set's, or the map's) frees every line at once, with no fall
//puncho - TE8 r1 (AXTE8-P-1): SND_MIX_SOURCE_PROVED candidates proved and filled, the strongest SND_MIX_SOURCE_TAPS playing ones
// carried (carried[]); AXTE8-P-3: the candidates memoised by P, S and L (memo*), made again on any change of them
struct reverbSourceLine_t
{
	reverbSourceNote_t		note;				// the holder's last note
	reverbSourceTap_t		taps[SND_MIX_SOURCE_PROVED];
	sndMixEarlyTap_t		out[SND_MIX_SOURCE_PROVED];	// the fill's taps (silent ones included); the record takes the carried first
	unsigned char			carried[SND_MIX_SOURCE_PROVED];
	float					memoS[3];			// the S, L and P its candidates were made at (memoValid)
	float					memoL[3];
	int						memoP;
	sndMixSourceInfo_t		info;
	unsigned int			serial;
	int						numTaps;
	int						state;				// REVERB_SOURCE_FREE, _HELD, _RELEASED
	int						turn;				// the stale taps' turn
	float					score;				// send x u at the last note
	float					silentMs;			// since the holder was last noted
	float					u;
	float					s;
	float					hold;				// h the set was filled under
	int						traced;				// traces this update (the print)
	bool					fresh;				// held this update: its taps go first
	bool					heard;				// noted this update
	bool					challenged;			// released for a challenger
	bool					memoValid;			//puncho - TE8 r1 (AXTE8-P-3): memoS, memoL and memoP made its candidates
	int						printPlaying;		// what the debug line last printed
	unsigned int			printSerial;
};
//puncho end
//puncho start - CR45 (CR4, CR5; DR-793, DR-794): one channel's share and falls of this update (idSoundReverb::RoomCouple), the
// targets its glides take. kind is the exit it read: one made by the last preparation for this P (FRESH), else the room's
// last one (LAST), its smallest exit (SMALLEST), or none (FIXED: s_acousticRoomCoupled, a guard's room too)
enum { SND_ROOMEXIT_FRESH = 0, SND_ROOMEXIT_LAST = 1, SND_ROOMEXIT_SMALLEST = 2, SND_ROOMEXIT_FIXED = 3 };
struct sndRoomCouple_t
{
	float					fallDb;				// the source tap's: its own room's at d, another room's at its exit; 0 unity
	float					share;				// s_acousticRoomCoupledLaw 1: c; -1 under 0 (the fixed share stays)
	float					coupledFallDb;		// the coupled tap's: P's from its entry, and the sound room's at its exit under 0
	float					rM;					// the r of the source tap's fall, metres
	int						kind;				// SND_ROOMEXIT_*
};
struct reverbRoomExit_t;		// one a room: its exit of the last preparation that made one; snd_reverb.cpp
struct sndRouteOut_t;
//puncho end
#endif

class idSoundReverb
{
public:
	// no constructor: the world's constructor calls Init, which zeroes every member, then sets world and the -1s (C-SB6m)
	void					Init( idSoundWorldLocal* soundWorld );
	void					OnMapAcousticsLoaded( const idSoundAcoustics& acoustics );	// begin hook, LoadMapAcoustics step 11 (R-SB4-5)
	void					OnMapAcousticsFreed();		// end hook, FreeMapAcoustics (R-SB4-26)
	void					Detach();					// the world's destructor, after the bake object is deleted (R-SB4-31)
	void					Update();					// W1: the arm, the lookup, the zone, the arm walk
	void					Tick( int nowMs );			// the back end's update (R-SB4-6, R-SB4-7); SB4-Z fills it
	void					OnCarrierReacquired();		// the back end's Init after a device restart (R-SB4-32)
	//puncho - PB4 (AXPB2BC-3): listAcoustics' count of P's waits behind a blocked segment past 2 s, and the longest
	int						TakeBlockedWaits() const { return takeBlockedWaits; }
	float					TakeBlockedWaitMaxMs() const { return takeBlockedWaitMaxMs; }

	// what SB4-Z and the log read. Written only by Update and the hooks; the last lookup's values stay while held
	float					target[ REVERB_NUM_TARGETS ];	// R-SB4-13, in R-SB4-33's order
	int						area;				// listener.area of the last update (a0); -1 none
	int						zone;				// R-SB4-14: Zc, a BAK_ZONES index; -1 until the arm
	int						candidate;			// BAK_AREAS[ a0 ].zone of the last lookup; -1 until the arm
	float					dwellMs;			// how long candidate has been the candidate without a break
	float					zonePreDelay;		// Zc's record, not blended (K-SB7): preDelay, s
	float					zoneLateDelay;		// lateDelay, s
	float					zoneRoomSize;		// roomSize, m
	int						areasVisited;		// R-SB4-33's counters of the last lookup
	int						cellsRead;
	int						probesWeighted;
	float					weightSum;			// S
	float					floorWeight;		// w0
	float					dtMs;				// ms since the last update, measured as Tick measures it (R-SB4-7)
	bool					armed;				// R-SB4-8: set by the first update after the begin hook unless section 9 refuses or the tables could not be allocated; false outside a map
	bool					armDeferred;		// R-SB4-9: armed in no area, the arm waits for the first valid one
	bool					armThisUpdate;		// the last update ran the arm: the load cut's, or the deferred one
	bool					held;				// R-SB4-9: the last update had no area (or one the bake lacks); no lookup, targets and zone kept

#if defined( USE_SOUND_MIXER )
	//puncho start - R3a3 (R-R3-75 to R-R3-88): the room tracks and their wants, main thread only. Update gives each
	// update a serial, its snap decision and P before the emitter loop; the hardware's update tick prepares once a serial
	int						PrepareRooms( const sndRoomPrepIn_t& in, sndRoomWant_t* wants, int capacity );	// R-R3-76
	int						CachedRoomWants( sndRoomWant_t* wants, int capacity ) const;	// this serial's, for a fence tick
	//puncho - R3b3 (DR-570 ruling 2): a zone's track values of this serial for its want (early, late, filter, encode)
	bool					RoomTrackWant( int zone, sndRoomWant_t& w ) const;
	bool					SnappedThisUpdate( int zone ) const;	// R-R3-84: the decision of the current serial
	float					ZoneRouteEnergy( int zone ) const;		// R-R3-85: 1 for P, 10^( levelDb / 10 ); 0 unresolved
	//puncho - R3b3 round 3 (U1, DR-574): and 1 for the last preparation's P (roomPrepP) until the next one resolves it
	int						PhysicalZone() const;					// R-R3-77: P, the listener's area's zone; -1 none
	//puncho - TE2: the probe the listener's place takes at L (Reverb_FirstClearProbe of P's nearest, by traces, no memo):
	// s_acousticsShow 64's probe; -1 with no P, no world model or none seen
	//puncho - TE2r1: AXTE2P-3: PB5's segment memo answers when it holds P and L bit for bit, else TE3's, which a trace here
	// fills (so a still listener traces nothing): not const
	int						ListenerProbe( const idVec3& L );
	void					ResetRooms();			// s_restart: P -1, every track, cache and decision cleared
	void					NoteRoomSend( int slot, int lastLiveP );	// R-R3-87: the slot after the tick (not retail)
	bool					GetRoomTrackView( int zone, float& levelDb, float& alphaDeg, float& rho ) const;	// R-R3-88
	void					ListRoomTracks() const;	// R-R3-87: s_listRoomTracks (not retail)
	//puncho end
	//puncho start - PB5: the early reflections by place (s_acousticEarlyPlace, snd_roomsend.h's SndRoomPlace_*). The source
	// half's target for a source's probe in the sound's room, dB: 0 with the switch off, no probe, a probe of another room,
	// or a level not valid. The listener half's extra on a room: P's, SndRoomPlace_Extra of its glided correction (Update);
	// 0 for every other room and with the switch off. Main thread only
	static bool				EarlyPlaceOn();
	float					SourcePlaceDb( int room, int probe ) const;
	float					ListenerPlaceExtra( int room ) const;
	//puncho end
	//puncho start - TE3: the listener's room's traced echoes (s_acousticEarlyEchoes; snd_mixer.h's SndMixEarly_Fill). The set
	// Update last made for P's probe at the listener's point and facing, into out (its slot and incarnation the caller's);
	// false, out untouched, for any other room, with the switch off, no probe seen or no tap inside 80 ms at his point.
	// Main thread only
	static bool				EarlyEchoesOn();
	bool					ListenerEchoes( int room, sndMixEarly_t& out ) const;
	//puncho - TE4 (TE-DESIGN D7): a sound's weight in the echoes, w = D / sqrt( r^2 + D^2 ) for a sound whose own room is room
	// at distanceM metres from the listener, D the set's mean tap path (echoPathM); 0 for any other room, with the switch
	// off or no set. Main thread only
	float					ListenerEchoWeight( int room, float distanceM ) const;
	//puncho end
	//puncho start - TE8 (TE8-DESIGN 3, 5; TE8-DESIGN-R1 1; DR-762, DR-763): source-side echoes (s_acousticSourceEchoes, default 0;
	// it needs s_acousticEarlyEchoes 1 and a set of his: their lines play on his set's slot). SourceEchoesOn: the switch as this
	// update reads it. NoteSourceEcho: the emitter pass's note of one blocked channel of P (NoteSourceEchoWanted first: P, the
	// switch and his set). UpdateSourceEchoes: after the emitter pass, the lines' choice, proofs, fill and share (nothing with the
	// switch off: no note, no trace, every line free at once). ListSourceEchoes: listSourceEchoes' print. Main thread only
	static bool				SourceEchoesOn();
	bool					NoteSourceEchoWanted( int sourceZone ) const;
	void					NoteSourceEcho( const reverbSourceNote_t& note );
	void					UpdateSourceEchoes( const idVec3& L );
	void					ListSourceEchoes() const;
	//puncho - TE8 (step 3): line i's record for the frame (its voice, slot and incarnation the publication's), and the voice that
	// feeds it this update (an idSoundVoice; NULL: none, its holder not heard); false: the line is free
	bool					SourceEcho( int line, sndMixSource_t& out, const void** voice ) const;
	//puncho end
	//puncho start - R3b1 (R-R3-31, R-R3-37, R-R3-40, R-R3-41): the room sends' adapters, main thread only. A false
	// return writes zeros; the epoch and both ids only grow (0 is never one)
	bool					RoomLevels( int zone, float& early, float& late ) const;	// the two energy ratios
	bool					RoomLevelFlags( int zone, bool& earlyOffset, bool& lateOffset, bool& actual ) const;	// for R5
	bool					RoomLevelSource( int zone, float& early, float& late, int& kind, unsigned int& incarnation ) const;	//puncho - R3b2 r3: provenance
	unsigned int			RoomSourceEpoch() const;	// up at the begin hook, the end hook or detach, OnCarrierReacquired
	unsigned int			RoomSerial() const;			// this update's serial, for AddRoomCandidate
	uint64					NextRoomEmitterId();
	static uint64			NextRoomChannelId();		// process-monotonic, before any world or emitter
	bool					AddRoomCandidate( unsigned int serial, int zone, float sourceWetPower );	// R-R3-40
	bool					RoomCandidate( unsigned int serial, int zone, double& sumW2, int& count, bool& hasEligibleSource ) const;
	float					RoomMaxPortalM2() const;	// Smax of the begin hook's pass; 0 none
	float					RoomMapReach( const float listener[3] ) const;	// M in units; FLT_MAX without portal bounds
	sndRoomPubIdentity_t*	RoomPubIdentity( int slot );	// R-R3-49: six, cleared at each epoch and at s_restart
	bool					RoomCaptureEnabled() const;
	sndRoomCapHead_t*		RoomCaptureHead();				// R-R3-37: NULL while the capture is off
	sndRoomCapCand_t*		AppendRoomCaptureCandidate();	// a cleared record; NULL when off, or full (truncated)
	sndRoomCapZone_t*		AppendRoomCaptureZone();
	sndRoomCapPub_t*		AppendRoomCapturePublication();
	//puncho - R3b3 round 2 (AXR3b3S-7): the snapshot's candidate and zone records so far, for the hardware's evidence
	// (each command's candidate, each zone row's matched residual and score); NULL and 0 while the capture is off
	const sndRoomCapCand_t*	RoomCaptureCandidates( int& count ) const;
	sndRoomCapZone_t*		RoomCaptureZones( int& count );
	void					ListRoomSends( int capture );	// s_listRoomSends: -1 prints, 0 or 1 sets the capture
	//puncho end
	//puncho start - CR45 (CR4, CR5; R2, R3, R12): the three switches as this update latched them (Update's start), and one
	// channel's targets from the last preparation's exits (main thread, the emitter pass). RoomCoupleSearch: the doorway's
	// share can send (law 1, scale above 0), for the emitter's search test beside s_acousticRoomCoupled
	int						RoomCoupleLaw() const { return roomCoupleLaw; }
	float					RoomFallScale() const { return roomFallScale; }
	bool					RoomCoupleSearch() const { return roomCoupleLaw != 0 && roomCoupleScale > 0.0f; }
	//puncho - CR45 r1 (F1, F3): the exit read by F1's rules (SndRoomExit_Kind); F_Z's gain through the channel's memo (zoneMemo)
	void					RoomCouple( int zone, bool own, const idVec3& origin, float directM, bool share, sndRoomGainMemo_t& zoneMemo,
										sndRoomCouple_t& out ) const;
	//puncho end
	//puncho start - NPB: (NP-DESIGN r2 B1 to B6) s_acousticPlace as this update latched it (Update's start): on only on a bake with
	// A's cross-zone openings. PlaceStamp: the sounds' places are made again when it moves (a cut, a load, a flip, the statics
	// placed). RoomPlaceWeight: B4's e of a room this update (P 1; 0 off or across none of P's openings). EchoRoom: the room his
	// traced echoes, the source lines and the early slot are E's (P off); EchoFactor: TE7's e_E x fade x rise. PlaceHoldRoom: B6's
	// second hold, E while e_E is above 0, else -1. NoteEchoSlot: the publication's word on E's slot (none live: E gives way to P)
	bool					PlaceOn() const { return placeOn; }
	unsigned int			PlaceStamp() const { return placeStamp; }
	float					RoomPlaceWeight( int room ) const;
	//puncho - NPB: what the blends play: e and 1 - e of a room glided in dB at the gain set's rate (as G, 0.75 dB an update) from a
	// floor of 0.03 linear (-30.5 dB; under it 0), so no ring or feed steps over 1 dB an update (section 9's gate)
	float					RoomPlaceGlided( int room ) const;
	float					RoomPlaceGlidedOff( int room ) const;
	float					RoomPlaceOffDb( int room ) const;	// 1 - e's raw target in dB (floor -40.5), for a glide that carries it
	//puncho - NPB r1: (AXNPB-C-3, -N-3) a place glide's gain: 0 at or under -40 dB, 1 at or over 0, else the dB's amplitude
	static float			PlaceGainOfDb( float db );
	int						EchoRoom() const;
	float					EchoFactor() const;
	int						PlaceHoldRoom() const;
	void					NoteEchoSlot( bool live ) { echoELive = live; }
	//puncho start - NPE: (NP-DESIGN r2 section 7) same-room neighbor reverb spill (s_acousticRoomSpill)
	bool					SpillOn() const { return spillOn; }
	bool					SpillFlippedThisUpdate() const { return spillFlipThisUpdate; }
	int						SpillRoom() const { return spillRoom; }
	int						SpillNearRoom() const { return spillNearRoom; }
	int						SpillEdge() const { return spillEdge; }
	float					SpillDoorLossDb() const { return spillDoorLossDb; }
	float					SpillDoorOcclusion() const { return spillDoorOcclusion; }
	float					SpillRouteEnergy() const { return spillRouteEnergy; }
	void					NoteLiveRooms( const int* zones, int count );
	void					RoomSpillCouple( const idVec3& origin, sndRoomGainMemo_t& zoneMemo, sndRoomCouple_t& out, float& pathM ) const;
	//puncho end
	// the sounds' place traces of this update and those still waiting (the world's refresh pass writes them; the NPB print reads)
	int						placeSoundTraces;
	int						placeSoundPending;
	int						placeListenerTraces;
	int						placeRelabelled;		// sounds whose traced label named another room than the trace-free one, this map
	//puncho end
#endif

private:
#if defined( USE_SOUND_MIXER )
	friend class idSoundHardware_Mixer; //puncho - C4-R: main-thread caller takes and clears the cut once.
	bool mixerCutPending;
	//puncho start - R3a3 (C-R3-8): one TAG_AUDIO block per map, made by the begin hook, zeroed, freed by FreeTables
	void					AllocRoomTables( const idSoundAcoustics& bake );
	byte*					roomTables;
	reverbRoomTrack_t*		roomTracks;			// numRoomZones
	const sndRoomTrackOut_t**	roomOuts;		// numRoomZones: this serial's outputs, NULL for a zone not resolved
	int*					roomList;			// numRoomZones: the zones of a preparation, each once
	unsigned char*			roomStoredValid;	// numRoomZones: B2's stored levels, bit 0 early, bit 1 late (the begin hook)
	//puncho - TE7a2b (TE7-DESIGN D8): numRoomZones x SND_MIX_EARLY_NEAR_BINS: each room's M_k, partition k's energy of its
	// stored response in roomEarly's unit (both ears over 2), decoded once a room by the begin hook on a B2 bake with echo
	// probes; NULL on any other (UpdateListenerEchoes then cuts every bin by build 161's one g)
	//puncho - TE7e: NULL now makes no set (SndMixEarly_Fill needs the bins; build 161's one g is gone)
	double*					roomEarlyBins;
	sndRoomWant_t*			roomWants;			// SND_ROOM_MAX_WANTS: the cache of roomPrepSerial
	reverbRoomRecord_t*		roomRecords;		// not retail: SND_ROOM_MAX_RECORDS
	reverbRoomCapture_t*	roomCapture;		// not retail
	int						numRoomZones;		// the bake's NumZones(); 0 without the block; //puncho - PB2a: its rooms (records), not its groups
	int						numRoomWants;
	int						physicalZone;		// P; held in no area
	int						roomPrepP;			//puncho - R3b3 round 3 (U1): the last preparation's P; -1 none, cut, arm
	unsigned int			roomSerial;			// one a reaching update; 1 at the begin hook, so 0 + 1 is never a serial
	unsigned int			roomPrepSerial;		// the serial last prepared
	unsigned int			roomPrepCount;		// preparations on this map
	bool					roomSnapAll;		// this serial's cut or arm
	//puncho end
	//puncho start - CR45 (R3, R8, R13): in the room tables, a room each: its exit as the last preparation that made one left it
	// (stamped with that serial, never 0, and its P; cleared by ResetRooms), and the map's: A (0 none), 1 / T (0 none) and the
	// smallest exit's area (0 none: no opening and no portal of its own areas into another group). roomExitsFrom: an exit made
	// before this serial is never read as made for this update (a cut, the arm, both switches off since). The switches latched
	void					NoteRoomExit( int zone, const sndRouteOut_t& route, int P );
	reverbRoomExit_t*		roomExits;
	float*					roomAbsorb;
	float*					roomInvT;
	float*					roomExitMinM2;
	unsigned int			roomExitsFrom;
	int						roomCoupleLaw;
	float					roomCoupleScale;
	float					roomFallScale;
	//puncho end
	//puncho start - R3b1 (R-R3-31, R-R3-37, R-R3-40, R-R3-41, C-R3-15): the levels and the candidate sums in the per-map
	// block (numRoomZones each); the epoch, the ids, Smax and the portal bounds; the capture's own opt-in block
	void					RoomEpochEvent();			// the epoch up, the publication identities and candidates cleared
	void					RoomLevelPass();			// the begin hook's O(Z) pass: B2's stored levels, B1's record estimate
	void					RoomLevelStep( const sndRoomLevelIn_t& in, sndRoomLevelCache_t& cache );	// the step, captured
	bool					RoomEligible( int zone ) const;	// this frozen serial's hasEligibleSource
	void					RoomPrepareSends( const sndRoomPrepIn_t& in, int listed );	// B1's refresh, the capture's part
	sndRoomLevelCache_t*	roomLevels;
	reverbRoomCandidate_t*	roomCands;
	unsigned int			roomEpoch;
	unsigned int			roomCandSerial;		// the serial whose candidates are open; 0 none
	uint64					roomEmitterIds;
	sndRoomPortalGeometry_t	roomPortal;			// AXR3b1S-8: Smax, the bounds, unknown geometry latched
	bool					roomCandFrozen;		// set by this serial's first preparation; no add after it
	bool					roomCapEnabled;
	bool					roomCapTruncated;
	bool					roomCapStepsPending;	// AXR3b1S-6: the epoch event's level steps, kept for the next head
	byte*					roomCapBlock;		// Mem_Alloc16 at s_listRoomSends capture 1, freed at capture 0 or the detach
	sndRoomCapHead_t*		roomCapHead;
	sndRoomCapCand_t*		roomCapCands;
	sndRoomCapZone_t*		roomCapZones;
	sndRoomCapPub_t*		roomCapPubs;
	sndRoomCapLevelStep_t*	roomCapSteps;
	int						roomCapCount[4];	// candidates, zones, publications, level steps
	sndRoomPubIdentity_t	roomPubIdentity[SND_ROOM_PUB_IDENTITIES];
	//puncho end
	//puncho start - PB5: the listener half. placeListener.db glides (0.5 dB an update) toward the early dB of P's nearest
	// probe the listener sees, less P's record (UpdateListenerPlace, at the end of Update); placeListener.room is the room it
	// is of (-1 none: the next value snaps); placeListener.probe the probe (-1 none); placeListenerPrintDb the target last
	// printed (s_acousticRoomDebug). placeSegment* is the probe's segment memo, as the take's: the same room from the same
	// point (bit for bit) has the same answer, so a still listener traces nothing. All forgotten with the map's tables
	void					UpdateListenerPlace( const idVec3& L, bool cut );
	//puncho - PB5r1 (AXPB5M-1): the three as one plain record (snd_roomsend.h's SndRoomPlace_Listener*), the test's own;
	// Update forgets it with the switch off at its top and at a cut before its held return
	sndRoomPlaceListener_t	placeListener;
	float					placeListenerPrintDb;
	bool					placeWasOn;			//puncho - PB5r1 (AXPB5C-2): the switch at the last preparation
	float					placeSegmentL[3];
	int						placeSegmentRoom;
	int						placeSegmentProbe;
	//puncho end
	//puncho start - TE3: the listener's echoes. UpdateListenerEchoes (the end of Update, after UpdateListenerPlace) makes
	// echoSet for P and the first of P's nearest probes he sees (PB5's rule), at his point and facing; the same room, probe,
	// point and facing (bit for bit) make nothing. echoSerial is the set's identity, up at each new room or probe (never 0).
	// echoSegment* is the probe's segment memo, as PB5's, whose answer it takes when PB5 traced the same point. echoPrint*
	// is the line last printed (s_acousticRoomDebug). All forgotten with the map's tables but echoSerial
	//puncho - TE3r1: AXTE3P-1 (with AXTE3C-2, AXTE3M-2): echoSerial rises at a cut and at a jump past REVERB_ECHO_JUMP units
	// too; ForgetEchoes drops the set (the switch off at Update's top, a cut or the switch off while held, s_restart), so no
	// held room republishes an old point's set. echoHold is the share's hold the set was made with (a change remakes it)
	//puncho - TE4 (D7): echoPathM is the set's D in metres (SndMixEarly_Fill's info.path), the emitters' weights' scale
	void					UpdateListenerEchoes( const idVec3& L, bool cut );
	void					ForgetEchoes();
	//puncho start - TE7a3 r1: AXTE7A3-O-1 (a): under s_acousticRoomDebug 1, every edge, corner, pair and series tap of the set last
	// made traced leg by leg at his point, REVERB_ECHO_LEG_TRACES legs an update (UpdateEchoLegs), then one line of the blocked
	// counts by window and kind. echoLegIn holds the set's chains (filled only while the debug is on)
	void					UpdateEchoLegs();
	sndMixEchoIn_t			echoLegIn[SND_MIX_EARLY_TAPS];
	float					echoLegL[3];
	int						echoLegCount;		// the set's taps; echoLegNext reaches it when every leg is traced
	int						echoLegWindowA;
	int						echoLegNext;
	int						echoLegRoom;
	int						echoLegTraced[2][4];	// [ window A, B ][ edge, corner, pair, series ]: taps traced
	int						echoLegBlocked[2][4];	// of them, with a leg blocked
	int						echoLegPlayDropped[2];	//puncho - TE7d: the set's non-mirror taps play dropped by their legs, by window
	int						echoLegPrintDropped[2];	//puncho - TE7f r0 (AXTE7E-M-1): those of the set the slice's copy was taken from
	int						echoLegPlayNext;		//puncho - TE7d: the leg test's turn (as echoSeenNext the ring's)
	//puncho end
	sndMixEarly_t			echoSet;
	int						echoRoom;			// the room echoSet was made for; -1 none
	int						echoProbe;			// its probe; -1 none
	unsigned int			echoSerial;
	float					echoL[3];
	float					echoAxis[9];
	float					echoSegmentL[3];
	int						echoSegmentRoom;
	int						echoSegmentProbe;
	//puncho - TE7b r1: AXTE7A2B-P-3: the doorway fallback's memo: the probe it took for this room and point (-1: none)
	float					echoFallbackL[3];
	int						echoFallbackRoom;
	int						echoFallbackProbe;
	//puncho - TE7f r2 (AXTE7F-P-4): the borrowed floor's memo, as the fallback's: P's nearest probes (SND_ROOM_TAKE_PROBES, 4:
	// snd_reverb.cpp checks) for this room and point (-1: none held)
	float					echoBorrowL[3];
	int						echoBorrowRoom;
	int						echoBorrowFound;
	int						echoBorrowNearest[4];
	int						echoPrintRoom;
	int						echoPrintProbe;
	float					echoPrintMs;
	float					echoPrintCut;
	float					echoHold;			//puncho - TE3r1 (the director's): s_acousticEarlyEchoesShare at the set
	float					echoPathM;			//puncho - TE4: D, metres; 0 none
	//puncho - TE5 (traps 3, 4; TE3's C-2): echoSerial no longer rises at a new probe: the taps of one plane chain keep their
	// key across it (echoKeys, SndMixEarly_Keys; reset with the serial). echoGlideMs is the updates' smoothed interval (the
	// line glides over it). echoSeen* are the order-1 taps' verdicts at echoSeenL (by key: SND_MIX_EARLY_SEEN, _HIDDEN, _OFF;
	// 0 none), traced at most REVERB_ECHO_SEEN_TRACES an update from echoSeenNext on, echoSeenPending while some are left;
	// echoSeenMode is s_acousticEarlyEchoesSeen at the set (a change remakes it); echoPrintUnseen the count last printed
	//puncho - TE5r1: AXTE5C-1: echoSeenL is now each tap's own, echoSeenAt (a tap's ring is proved in one update, one tap an
	// update), with echoSeenOffset its median clear offset (the surface it plays off, units behind its plane);
	// echoPrintMoved the count of taps moved off their plane last printed
	//puncho - TE5r2: AXTE5P-2: the verdicts (echoSeenAt, _Offset, _Verdict) now live in echoKeys, by chain, beside each
	// chain's key: up to SND_MIX_EARLY_KEYS chains, not the last set's. AXTE5P-1: echoInfo is the fill's for the set in
	// play (the debug line's, when a wakeup only proved a tap and left the set as it was)
	sndMixEarlyKeys_t		echoKeys;
	float					echoGlideMs;
	sndMixEarlyInfo_t		echoInfo;
	int						echoSeenNext;
	bool					echoSeenPending;
	bool					echoSeenMode;
	int						echoPrintUnseen;
	int						echoPrintMoved;
	//puncho - TE7b (TE7-DESIGN D9): echoRest is s_acousticEarlyEchoesRest at the set (a change remakes it); echoRestSets the sets
	// made by place on this map, echoRestBitten those of them in which the h hold took a bin, echoPrintBitten the count last
	// printed (s_acousticRoomDebug)
	bool					echoRest;
	bool					echoSmooth;			//puncho - TE7b r1: AXTE7A2B-O-1: s_acousticEarlyEchoesSmooth at the set
	bool					echoFloor;			//puncho - TE7f: s_acousticEarlyEchoesFloor at the set (a change remakes it, memo and all)
	uint32					echoPrintFloor;		//puncho - TE7f: the floor counts last printed, packed (TE7f r1: unsigned, the lender apart)
	int						echoPrintBorrowed;	//puncho - TE7f r1 (AXTE7F-M-4): the lender last printed
	int						echoBorrowed;		//puncho - TE7f: the set in play's borrowed floor tap (its section index), -1 none
	int						echoRestSets;
	int						echoRestBitten;
	int						echoPrintBitten;
	//puncho end
	//puncho start - TE8: the lines and this update's notes (UpdateSourceEchoes empties the notes); sourceSerial the lines'
	// identities (never 0); sourceTraces this update's traces over every line; sourceL the point the lines were last filled at
	void					FreeSourceEchoes();
	reverbSourceLine_t		sourceLines[SND_MIX_SOURCE_LINES];
	reverbSourceNote_t		sourceNotes[REVERB_SOURCE_NOTES];
	int						numSourceNotes;
	unsigned int			sourceSerial;
	int						sourceTraces;
	float					sourceL[3];
	//puncho - TE8 r1 (AXTE8-P-4): the traces and the updates the lines ran since they were last freed (listSourceEchoes prints them:
	// a walk's record)
	//puncho - CR3 r5 (AXG-C-5): 64-bit, so a soak at the trace cap never overflows the print (int: 8.6 days at 60 Hz)
	int64					sourceTraceSum;
	int64					sourceTraceUpdates;
	//puncho - CR3 r5 (AXG-C-2): the room P the lines were taken in (-1 none: FreeSourceEchoes and Init); a change of P clears them
	int						sourceRoom;
	//puncho end
	//puncho start - NPB: (NP-DESIGN r2 B1, B2, B4, B5) the switch latched and the last update's; the listener's place: its label
	// (traced, kept while he moves under 8 units in one stamp), its probe, the opening its correction used and that trace's answer;
	// B4's weights of this update (at most SND_PLACE_MAX_WEIGHTS rooms); the echo room E, the time since he left it, its rise
	int						PlaceListener( const idVec3& L, bool cut );
	void					UpdatePlaceEcho( const idVec3& L, bool cut, bool placeFlip, bool spillFlip );
	void					ResetPlaceGlides();
	bool					placeOn;
	bool					placeLatched;
	unsigned int			placeStamp;
	unsigned int			placeLStamp;
	float					placeLPos[3];
	int						placeLRoom;
	int						placeLProbe;
	//puncho - NPB r1: (AXNPB-O-3, -N-5) whether his label's traces saw a probe; the openings his correction tried in this label's
	// window and their traces' answers (an opening no longer tried is dropped: AXNPB-N-5's lost edge)
	bool					placeLReached;
	int						placeLEdges[8];
	bool					placeLEdgeClears[8];
	int						numPlaceLEdges;
	int						placeLTook;				// which of the first room's named the room this update, -1 none (the NPC print)
	//puncho - NPB r1: (item 13) the correction's chain this update: its steps and its first opening (-1 none); and the opening his P was
	// last crossed into by such a chain (listed in the room it left), held for the hysteresis and the weights until P changes otherwise
	int						placeLChain;
	int						placeLChainEdge;
	int						placeCrossEdge;
public:
	int						PlaceListenerLabel() const { return placeLRoom; }
	bool					PlaceListenerSeen() const { return placeLReached; }
	int						PlaceListenerTried() const { return numPlaceLEdges; }
	int						PlaceListenerTook() const { return placeLTook; }
	int						PlaceListenerChain() const { return placeLChain; }
	int						PlaceListenerCross() const { return placeCrossEdge; }
private:
	float					placeLPlaneDist;		// the plane distance of P's last change (the print)
	int						placeWeightRooms[16];
	float					placeWeights[16];
	int						numPlaceWeights;
	int						echoE;
	int						echoPrintE;				// the E last printed (s_acousticRoomDebug)
	float					echoELeftMs;
	float					echoRise;				// unused since the glide (kept 1)
	bool					echoELive;
	// the glides (dB): each room's e and 1 - e (REVERB_PLACE_ROOMS: snd_acousticfile.h's SND_ROOMS_MAX_MAP, the bake's cap on a
	// map's rooms; checked in snd_reverb.cpp), and E's echo weight
	float					placeGlideE[REVERB_PLACE_ROOMS];
	float					placeGlideOff[REVERB_PLACE_ROOMS];
	uint32					placePrevWeighted[REVERB_PLACE_ROOMS / 32];
	float					echoGlideDb;
	//puncho start - NPE: (NP-DESIGN r2 section 7) same-room spill state (zero heap allocations)
	void					UpdatePlaceSpill( const idVec3& L, float width, float hold );
	void					ClearSpillTarget();
	void					ClearSpillState();
	bool					spillOn;
	bool					spillLatched;
	bool					spillFlipThisUpdate;
	bool					spillSnapPending;
	bool					spillHoldBand;
	int						spillRoom;
	int						spillEdge;
	int						spillNearRoom;
	int						spillHoldRoom;
	float					spillPoint[3];
	float					spillAreaM2;
	float					spillRadius;
	float					spillListenerM;
	float					spillDoorLossDb;
	float					spillDoorOcclusion;
	float					spillShareOwn;
	float					spillRouteEnergy;
	float					spillG[REVERB_PLACE_ROOMS];
	int						liveRooms[SND_MIX_MAX_ROOMS];
	int						numLiveRooms;
	//puncho end
	//puncho end
#endif
	void					FreeTables();		// the one release of the per-map tables; also forgets the map

	idSoundWorldLocal*			world;			// the world this is the member of
	const idSoundAcoustics*		acoustics;		// the begin hook's object, until the end hook or the detach; never read after
	byte*						tables;			// one Mem_Alloc16 per map: blend, portalOpen, floodSlot, flood, frontier
	reverbBlendRecord_t*		blend;			// NumProbes() records, then NumAreas() area defaults
	reverbPortalOpen_t*			portalOpen;		// NumPortals()
	int*						floodSlot;		// NumAreas(): an area's index in flood[] during a lookup, else -1
	reverbFloodArea_t*			flood;			// MAX_FLOOD_AREAS records, in the order the areas were visited; rebuilt by every lookup
	reverbFloodOffer_t*			frontier;		// frontierCapacity offers, a binary heap during a lookup (DR-184)
	uint64						lastUpdateUs;	// Sys_Microseconds() of the last update; 0 = none since the arm
	int							frontierCapacity;	// 1 + 2 * MAX_FLOOD_AREAS * MaxAreaEdges(): every offer one lookup can make
	int							frame;			// counts this map's armed updates of the playing world; a portal's last visit is one of these
	float						rMax;			// min( S, Sz ): every probe's radius and the flood's reach (R-SB4-8)
	float						cellSize;		// S
	float						cellSizeZ;		// Sz
	bool						armPending;		// the begin hook ran; the next update of the playing world arms or refuses (section 9)
	bool						walkPending;	// the next armed update of the playing world walks the voices (R-SB4-30)
	bool						areaCapWarned;	// the flood's area cap has warned on this map
	//puncho - PB2br1 (AXPB2BP-2): the take's last segment test (Reverb_TakeSegment): its room, the listener and the answer.
	// It traces the world model alone, which a map never moves, so the same room from the same point gives the same
	// answer; forgotten at every begin hook (room -1)
	float						takeSegmentL[3];
	int							takeSegmentRoom;
	bool						takeSegmentClear;
	//puncho start - PB4 (AXPB2BC-3): how often, on this map, P's candidate of its own group waited behind a blocked segment
	// past REVERB_TAKE_BLOCKED_MS after the dwell (an L-shaped room, pillars: the 4 nearest probes hidden), each wait once,
	// and the longest such wait; listAcoustics prints them. Zeroed with the map's tables
	int							takeBlockedWaits;
	float						takeBlockedWaitMaxMs;
	bool						takeBlockedCounted;		// this candidate's wait is counted
	//puncho end
};

#endif /* !__SND_REVERB_H__ */
