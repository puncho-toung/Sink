//puncho - C4-R: main-thread room preparation and fenced ownership, no engine state.
#ifndef __SND_REVERBMIX_H__
#define __SND_REVERBMIX_H__

#include "snd_mixer.h"
#include "snd_irbuilder.h"

enum { SND_ROOM_FREE, SND_ROOM_LOADING, SND_ROOM_READY, SND_ROOM_LIVE, SND_ROOM_RELEASING };	//puncho - R2b1 (R-R2-13)

//puncho: R1b2 (R-R1-15, DR-385): the partitions one game update may load: stored rooms in total, B1 rooms
enum { SND_RVB_STORED_PARTITIONS_PER_UPDATE = 80, SND_RVB_B1_PARTITIONS_PER_UPDATE = 8 };
//puncho - R2b1 (R-R2-13): today's names of the states, kept as aliases
enum { SND_RVB_FREE = SND_ROOM_FREE, SND_RVB_LOADING = SND_ROOM_LOADING, SND_RVB_READY = SND_ROOM_READY,
	SND_RVB_LIVE = SND_ROOM_LIVE, SND_RVB_RELEASING = SND_ROOM_RELEASING };
// What a caller wants of a zone. HOLD: the zone must hold a slot and is fed; FED: loaded by rank and fed when admitted
// within maxLive and liveBudget, a challenger preempting the weakest room (R2b2, R-R2-18, R-R2-19); RING: values for a
// room that rings out; PREPARE: load it ahead. Of a zone's wants HOLD beats FED beats RING beats PREPARE, and the first
// of a kind is read.
enum { SND_ROOM_WANT_HOLD, SND_ROOM_WANT_FED, SND_ROOM_WANT_RING, SND_ROOM_WANT_PREPARE };
#define SND_ROOM_MAX_WANTS		16		// the wants read in a tick; the rest are ignored
#define SND_ROOM_MAX_FAILED		16		// zones in the internal failure list; the oldest is replaced when full
#define SND_ROOM_ATTACH_RETRY	8		// ResizeCandidate calls before a slot whose Attach failed is offered again
#define SND_ROOM_SCORE_MAX		200.0f	// dB; a score not finite counts -200

struct sndRoomWant_t
{
	int					zone;
	int					kind;			// SND_ROOM_WANT_*; another value is ignored
	float				score;			// dB, R2b2's rank of FED wants
	float				earlyGain, lateGain, filterCoef;
	float				encode[2][4];	// as sndMixRoom_t's
#ifdef USE_SOUND_MIXER
	float				foaWeight;		// [0..1] own-room 3D FOA blend weight (rho)
#endif
};

struct sndReverbMixIn_t
{
	const float*		zones;			// Valid throughout TickRooms; first seven floats are an sndIRRecord_t.
	int					numZones;
	int					zoneStride;		// Byte stride >= sizeof(sndIRRecord_t); invalid stride means no zones (asserts in debug).
	unsigned int		mapSerial;		// Change whenever the records change, including a map change.
	//puncho - R2d3 (R-R2-41): the legacy fields zone, candidate, fadeMs, returnGain and tail[2] are gone
	float				dtMs;			// Finite, 0..1,000,000 ms; outside that interval counts as zero.
	float				send;			// Finite, 0..4; outside that interval counts as zero.
	bool				cut;			// A one-tick latch, consumed by the caller.
	bool				heard;
	unsigned long long	published;		// Link value after the last publish, before this one; sequences must not wrap.
	unsigned long long	acknowledged;	// Never above the link's acknowledgement.
	unsigned long long	statusSequence;	// This and roomStatus come from the same status snapshot. All three
										// sequences belong to the new link after a restart.
#ifdef USE_SOUND_MIXER
	//puncho: R1b2 (R-R1-15, SR12-1): the bake's kind and its stored map, valid throughout Tick
	sndIRBakeKind_t		bakeKind;		// B1 is 0: a zero-initialized input with records stays B1
	const sndIRStoredMap_t*	storedIR;	// non-NULL exactly for B2, with numZones rooms
	bool				noIRSlice;		// a fence-only tick: no BeginIR and no partition
	const int16_t*		zoneFoa;		// optional BAK_ZONE_FOA table: numZones * zoneFoaBins * 9 int16s
	int					zoneFoaBins;	// 0 when absent (falls back to diffuse 3D FOA)
#endif
	//puncho - R2b1 (R-R2-13): TickRooms' inputs
	const sndRoomWant_t*	wants;		// priority first, one want a zone
	int					numWants;
	int					maxLive;		// 1..6 (R2b2)
	int					liveBudget;		// CostUnits; negative counts 0 (R2b2)
	int					targetCapacity;	// what a usable slot holds; 0: no bake, every slot obsolete
	int					targetCount;	// 0..6; a slot at or past it is obsolete
	unsigned char*		zoneFailed;		// a bit a zone, cleared by the caller for zoneFailedSerial; TickRooms sets them
	int					zoneFailedBytes;	// at least ( numZones + 7 ) / 8
	unsigned int		zoneFailedSerial;	// equal to mapSerial
	bool				noSlice;		// no BeginIR and no partition this tick
	const sndMixRoomStatus_t*	roomStatus;	// SND_MIX_MAX_ROOMS entries of the statusSequence snapshot; NULL: none
	//puncho - TE7a2b (DR-717, DR-718): the listener's echoes are on (the switch, a map with echo probes): while a HOLD want is
	// held the pool keeps SND_CONV_NEAR_UNITS of liveBudget for P's near input. false (a zeroed input's): build 161's pool
	bool				echoes;
};

class idSoundReverbMix
{
public:
					idSoundReverbMix();
	//puncho - R2b1 (R-R2-14): the room pool, called on the main thread only. An instance's convolver is called here only
	// while the main thread owns the instance (FREE, LOADING, READY); LIVE and RELEASING are the audio thread's.
	bool			Init();				// six instances FREE and detached; nothing allocated
	// Arena bytes required per attached slot (twin convolvers under USE_SOUND_MIXER for 4-ch FOA).
	static size_t	ArenaBytes( int capacity );
	// A FREE detached instance takes a 16-byte-aligned ArenaBytes( capacity ) block, kept until Detach or Shutdown;
	// its convolver touches every page. May run while other instances are LIVE or RELEASING.
	bool			Attach( int i, void* memory, int capacity );
	void*			Detach( int i );	// a FREE attached instance: its convolver shut down, its block returned; else NULL
	int				Capacity( int i ) const;	// 0: detached
	int				State( int i ) const;
	int				Zone( int i ) const;
	// The slot to detach or attach next for the targets capacity and count, or -1 (R-R2-56).
	int				ResizeCandidate( int capacity, int count );
	// Once immediately before every publish: copy every entry whole, at the same indices, live or not.
	void			TickRooms( const sndReverbMixIn_t& in, sndMixRoom_t out[SND_MIX_MAX_ROOMS] );
#ifdef USE_SOUND_MIXER
	// Populates twin (Z, X) convolver pointers and FOA blend weights matching the last TickRooms out[].
	void			FillFoa( idSoundConvolver* outZX[SND_MIX_MAX_ROOMS], float outWeight[SND_MIX_MAX_ROOMS] );
#endif
	int				SlotOfZone( int zone ) const;	// after a tick: the LIVE fed slot of zone, not closing; else -1
	void			CancelSource();		// before a bake's bytes go: no LOADING instance and no builder view is left
#ifdef USE_SOUND_MIXER
	// R-R2-58: the levels a completed load of zone recorded, while its instance is READY, LIVE or RELEASING.
	bool			GetBuiltLevels( unsigned int mapSerial, int zone, sndIRLevel_t& early, sndIRLevel_t& late,
									unsigned int* incarnation ) const;
#endif
	//puncho - R2d3 (R-R2-41): the wrappers of today's two-instance calls are gone with the frame's entries
	void			Shutdown();	// Audio stopped and waited for; free the blocks only afterwards.
	// At every link restart, with audio stopped and waited for. The restart's first frame is empty.
	void			ReclaimAll();
#ifdef USE_SOUND_MIXER
	// R1b2 (DR-458): rooms not loaded since Init because their stored response is longer than the slot holds
	int				RefusedRooms() const { return refusedRooms; }
	int				LastRefusedZone() const { return refusedZone; }
	int				LastRefusedPartitions() const { return refusedPartitions; }
#endif

private:
					idSoundReverbMix( const idSoundReverbMix& ) = delete;
	idSoundReverbMix& operator=( const idSoundReverbMix& ) = delete;

	struct instance_t
	{
		unsigned long long	zeroSequence;		// the publication whose zeros a status must reach before the release
		unsigned long long	releaseSequence;	// the publication of live 0, which the acknowledgement must reach
		unsigned long long	fadeSequence;		// the rooms path's close: its first publication of fadeOut
		unsigned long long	lastLive;			// the last publication in which it was LIVE; 0: never
		void*				memory;				// NULL: detached
		int					state;
		int					zone;
		int					capacity;			// 0: detached
		int					retryCall;			// the ResizeCandidate call after which a failed Attach is offered again
		unsigned int		incarnation;		// new at every load and every flush
		float				earlyGain, lateGain, filterCoef;	// held from the last want, kept while closing
		float				encode[2][4];
#ifdef USE_SOUND_MIXER
		float				foaWeight;
		sndIRLevel_t		early, late;		// R-R2-58's record
		unsigned int		levelSerial;
		int					levelZone;
		unsigned int		levelIncarnation;
		bool				levels;
#endif
		bool				closing;
		bool				discard;			// returns FREE; holds no zone
		bool				faded;				// the rooms path's close: a status of this incarnation reported faded
		bool				zeroed;				// the close's all-zero publication was written
		bool				fed;				// the last publication fed it
		int					cost;				// R2b2: CostUnits of the committed room, cached here when its load completes
	};
	struct heldWant_t
	{
		sndRoomWant_t		want;				// cleaned
		int					order;				// its index in the caller's list
	};

	void			Run( const sndReverbMixIn_t& in, sndMixRoom_t out[SND_MIX_MAX_ROOMS] );
	void			FreeInstance( int i );
	void			Close( int i, bool discard );
	bool			IsFailed( const sndReverbMixIn_t& in, int zone ) const;
	void			SetFailed( const sndReverbMixIn_t& in, int zone );
	int				Holder( int zone ) const;
	const heldWant_t* WantOf( int zone ) const;
	void			TakeWant( int i, const sndRoomWant_t& want );
	int				ReadyVictim( const sndRoomWant_t* fed ) const;
	int				LiveVictim( const bool usable[SND_MIX_MAX_ROOMS], const int tail[SND_MIX_MAX_ROOMS] ) const;
	int				Claimants( const sndReverbMixIn_t& in, int& cost );

	idSoundConvolver	convolver[SND_MIX_MAX_ROOMS];
#ifdef USE_SOUND_MIXER
	idSoundConvolver	convolverZX[SND_MIX_MAX_ROOMS];
#endif
	instance_t			instance[SND_MIX_MAX_ROOMS];
	heldWant_t			held[SND_ROOM_MAX_WANTS];
	int					failed[SND_ROOM_MAX_FAILED];	// the internal failure list
	idSoundIRBuilder	builder;
	unsigned int		mapSerial;
	unsigned int		incarnations;
	int					numHeld;
	int					numFailed;
	int					nextFailed;
	int					loadingSlot;		// the one LOADING instance; -1: none
	int					claimSlot;			// a LIVE instance closing for a HOLD's claim; -1: none
	//puncho - R2b2 r2 (DR-509): the one FED preemption close, tracked through its fences apart from the reservation
	int					preemptSlot;		// LIVE closing or RELEASING until READY again or FREE; -1: none
	int					reserveSlot;		// R2b2 (R-R2-19): the victim's slot, then C's load there; -1: none
	int					reserveZone;		// C: a place and its price kept in FED admission until it is admitted; -1: none
	int					challengeZone;		// the FED challenger whose 6 dB lead over challengeSlot is timed; -1: none
	int					challengeSlot;		// R2b2 r2: its victim; a new C or a new victim starts the count over
	float				challengeMs;		// how long the pair has stood
	int					numAbove;			// R2b2 r2 (reading 4): the FED zones ranked above C in the last tick
	int					above[SND_ROOM_MAX_WANTS];
	//puncho - R2b2 r6 (DR-516, AXB2S5-1): every outstanding claimant, one entry a zone, each a HOLD want of the tick
	int					numClaimants;
	int					claimantZone[SND_ROOM_MAX_WANTS];	// R2b2 r4 (DR-514): a HOLD that took a slot retired for C
	int					claimantCost[SND_ROOM_MAX_WANTS];	// R2b2 r5 (DR-515): CostUnits of its claim's planned P
	int					resizeCalls;
	int					lastOffered;
	bool				initialized;
#ifdef USE_SOUND_MIXER
	int					refusedRooms = 0;
	int					refusedZone = -1;
	int					refusedPartitions = 0;
#endif
};

#endif
