//puncho - R3b1 (R-R3-30, R-R3-31, R-R3-33, R-R3-37, R-R3-40, R-R3-41): the room sends' plain laws, the two-term level
// step, the audibility reach, the capture's schema and the policy helpers R3b2 and R3b3 call. Header only, static
// inline, math.h and float.h only: no engine state, no allocation, no cvar. TOOLS/conv/roomroute compiles this file
#ifndef __SND_ROOMSEND_H__
#define __SND_ROOMSEND_H__

#include <math.h>
#include <float.h>

// R3b public begin
/*
===============================================================================

	Game dB is the engine's: L( db ) = 2^( db / 6 ), B( x ) = 6 log2( x ), -999 at zero, in the engine's own float
	expressions (snd_local.h's DBtoLinear and LinearToDB). Room energies (irSource, irListener, routeEnergy, the level
	cache) are acoustic power ratios, 10^( dB / 10 ). The estimate is made once per channel and update before
	admission and the cushion; the evaluation takes the post-cushion dry and the world's add and never recomputes the
	key or w. An invalid wet input zeroes the sends, w and the power and keeps a finite dry key; an invalid dry gives
	-999. Hard gating is the adapter's: it skips both calls and sets the key -999

===============================================================================
*/

#define SND_ROOMSEND_SILENCE_DB		( -60.0f )		// sound.h's DB_SILENCE: the mute sentinel, w's origin
#define SND_ROOMSEND_NONE_DB		( -999.0f )		// LinearToDB( 0 ): the key of an invalid or gated channel
#define SND_ROOMSEND_KEY_MAX_DB		( 999.0f )
#define SND_ROOMSEND_BEYOND_DB		( -120.0f )		// SoundDistanceDB at or beyond maxDistance
#define SND_ROOMSEND_MAX_SEND		( 4.0f )		// the room input gain's accepted range is [0, 4]
#define SND_ROOMSEND_MAX_DRY		127				// R-R3-45: the cushion's temporary array
#define SND_ROOMLEVEL_SILENT_DB		( -99.99f )		// snd_irbuilder.h's SND_IR_SILENT_DB (asserted equal in snd_reverb.cpp)
#define SND_ROOMWET_FLOOR_POWER		( 1.0 / 1048576.0 )	// F^2 = L( -60 )^2 = 2^-20
#define SND_ROOMWET_HOPS			10
#define SND_ROOMWET_GROUPS			8
#define SND_ROOMSCORE_MAX_DB		200.0			// R2's score range, +-200 dB
#define SND_ROOM_PUB_IDENTITIES		6				// R-R3-41: one per room slot
#define SND_ROOMMERGE_MAX_WANTS		16				// R2's SND_ROOM_MAX_WANTS (asserted equal in snd_reverb.cpp)

// the bake kinds as sndIRBakeKind_t and the want kinds as SND_ROOM_WANT_* (both asserted equal in snd_reverb.cpp)
enum { SND_ROOMLEVEL_B1 = 0, SND_ROOMLEVEL_NONE = 1, SND_ROOMLEVEL_B2 = 2 };
enum { SND_ROOMMERGE_HOLD = 0, SND_ROOMMERGE_FED = 1, SND_ROOMMERGE_RING = 2, SND_ROOMMERGE_PREPARE = 3 };
// SndRoomWet_Reach's reason: an audibility bound, the map's reach, invalid geometry (FLT_MAX), or no bound known
enum { SND_ROOMWET_AUDIBLE = 0, SND_ROOMWET_MAP = 1, SND_ROOMWET_HARD = 2, SND_ROOMWET_UNKNOWN = 3 };

// R-R3-30: the frozen input, the estimate made before admission, the evaluation after the cushion
struct sndRoomSendIn_t
{
	float			preCushionDb, fadeDb, straightDb, excessDb, k, coupled, send, irSource, irListener, routeEnergy;
	bool			global, unclamped, sameRoom, beyondReach;
};
struct sndRoomSendEstimate_t
{
	float			keyDb, w, sourceWetPower;
	float			keyGain;		//puncho - DL5b (R-DL-10): the law's key, a receiver gain (keyDb its B); 0 stock
	bool			valid;
};
struct sndRoomSendOut_t
{
	float			keyDb, w, sourceSend, coupledSend, sourceWetPower, dryGain;
	bool			publishValid;		// the dry and its publication are valid; separate from the estimate's valid
};

//puncho start - DL5a (R-DL-8, R-DL-9): the energy law's room inputs of one update, frozen beside the stock law's (energy
// false: the stock law's sends, as before)
//puncho - DL5a r2 (AXDL5A-1, AXDL5A-8, AXDL5A-9): the window is the channel's own member beside the record (no longer in
// it, so SndRoomRecord_Reset initializes the whole record again): the candidate of the channel's last estimate, advanced
// once a serial whether or not a voice holds it, with that estimate's zone (the full validated index), epoch, serial, role
struct sndRoomLawIn_t
{
	float			window;				// 1 in P, T( d ) in a foreign room, 0 with none; a doorway's held or gliding one
	float			taperP;				// T( p ) on a valid foreign path to a distinct P; 0: no coupled send
	float			coupledExcessDb;	// B( xC ), the path's physical excess, doors included; <= 0
	float			target;				//puncho - DL5a r2 (AXDL5A-6): the window's target (1, T( d ) or 0)
	//puncho - CR45 (CR5; R1, R5): the falls: the source tap's (its room's at r) and the coupled tap's (P's from its entry, and the
	// sound room's at its exit under the fixed share)
	//puncho - CR45 r1 (F3, AXCR45B-O-1, -N-1): as linear cuts, 1 - F, in [ 0, 1 ): 0 is still unity, so a zeroed record is
	// still today's, and a tap takes ( 1 - cut ) by a branch with no exponential (R1's purpose kept, its dB letter not)
	float			fallCut;
	float			coupledFallCut;
	bool			energy;
	unsigned char	flags;				//puncho - DL5a r2 (AXDL5A-6): the window's SND_ROOMLAW_* and _PUBLISHED
	short			spillZonePlus1;		//puncho - NPE: 0 none, S+1 own-room sound spilling its coupled tap into room S
};
struct sndRoomWindow_t
{
	float			value;				// its estimate's window: the target, or a doorway's held or gliding one
	unsigned int	epoch, serial;		// its estimate's; serial 0 none
	int				zone;				// its source zone, the validated index; -1 none
	unsigned char	own;				// its role, 1 in P
	unsigned char	flags;				// SND_ROOMLAW_CARRYING, SND_ROOMLAW_SEEDED, SND_ROOMLAW_NOTED
	unsigned char	pad[2];
};
//puncho - DL5a r2 (AXDL5A-4): a voice slot's own send as the last publication (ordinary or fence) routed it: its stamp,
// zone and command generation; serial 0 when it routed none (a skip's stamp 0, a stale one, no zone, a command not
// playing, no own slot)
struct sndRoomOwnPub_t
{
	unsigned int	epoch, serial, generation;
	int				zone;
};
//puncho - DL5a r3 (AXDL5AR-2): the coupled path's last observation (SndRoomLaw_PathNext): its serial (0 none), epoch and
// endpoint (the area its path left); the channel's own member beside its window, cleared at construction
struct sndRoomPathSeen_t
{
	unsigned int	serial, epoch;
	int				area;
};
//puncho end
// R-R3-33: a channel's room record, reset by SndRoomRecord_Reset. The persistent allocation identity (channelId,
// identityEpoch) is the channel's own member beside it, never reset here
struct sndRoomRecord_t
{
	sndRoomSendIn_t			in;
	sndRoomSendEstimate_t	estimate;
	sndRoomSendOut_t		out;			// the sends: out.sourceSend, out.coupledSend
	unsigned int			roomSerial, sourceEpoch;
	int						sourceZone, sourceArea;
	unsigned char			eligible, beyondReach, gateReason, pad;
	int						traversal;		// R3b3 round 2 (AXR3b3S-5): the world loop's visit of this update, -1 none
	sndRoomLawIn_t			law;			//puncho - DL5a (R-DL-8, R-DL-9): reset with the record
	//puncho - DL5a r2 (AXDL5A-8): no window here (the channel's roomWindow): the record is 128 B, all of it reset
	//puncho - CR45 (R13): 144 B with the law's two falls (136 before): the assert below, 0 B to spare
};

// R-R3-31: the level cache's step. kind an SND_ROOMLEVEL_*; getterSuccess B2's GetZoneIR and ReadStoredLevels, B1's
// GetBuiltLevels; incarnation and the two values are read only when getterSuccess is true
struct sndRoomLevelValue_t
{
	double			db;
	bool			silent, offsetValid;
};
struct sndRoomLevelIn_t
{
	unsigned int		mapSerial, sourceEpoch;
	int					zone, bakeKind;
	float				recordEarlyDb, recordLateDb;
	bool				getterSuccess;
	unsigned int		incarnation;
	sndRoomLevelValue_t	early, late;
};
struct sndRoomLevelCache_t
{
	unsigned int	mapSerial, sourceEpoch;
	int				zone, bakeKind;
	unsigned int	incarnation;
	float			early, late;		// energy ratios, 0 for a silent or disabled term
	bool			earlyOffsetValid, lateOffsetValid, valid, actual;
};

// R-R3-40's audibility reach: the conservative bound of the final unit-input source-wet power
struct sndRoomWetBoundIn_t
{
	float			fadeDb, addMaxDb, pathDb, k, send;		// f, a (0 today), p = straight + excess <= 0 (-120 beyond reach)
	float			sourceEnergy, heldRoute, aperture;		// E (early + late), Rheld, A
	float			maxPortalM2, mapReach;					// Smax in m^2, M in units (not finite: FLT_MAX)
	bool			unclamped, upperKnown, lossNonnegative;
};
struct sndRoomWetBoundOut_t
{
	float			rangeUnits, upperPowerAtRange;
	int				reason;				// SND_ROOMWET_*
};
//puncho - R3b1 round 2b (AXR3b1S-8): the begin hook's portal geometry, collected edge by edge. One edge whose area is
// not finite or below 0, or whose bounds are not finite or unordered, latches unknown for the map: M is then FLT_MAX
// and Smax 0, and FLT_MAX is never a known M, so the reach decision keeps every channel (SND_ROOMWET_HARD)
struct sndRoomPortalGeometry_t
{
	float			maxPortalM2;
	float			bounds[2][3];
	bool			boundsValid, unknown;
};

// R-R3-41, R-R3-48 to R-R3-50: the wants' merge. HOLD P, the previous HOLD, the source-fed zones by score (ties the
// lower zone), the remaining live zones ascending, the candidate, then the neighbours in their given order; one want
// a zone, the first kept (the higher kind), out-of-range zones skipped
struct sndRoomMergeWant_t
{
	int				zone, kind;
	float			score;
};
struct sndRoomMergeIn_t
{
	int				P, prevHold;			// -1 none; prevHold only where SndRoomWants_PrevHold allows it
	const int*		fedZones;				// zones that pass SndRoomWants_Fed
	const float*	fedScores;				// their acoustic scores at the float ABI (not finite: -200)
	int				numFed;
	const int*		liveZones;				// LIVE zones not closing
	int				numLive;
	int				candidate;				// step 1's PREPARE, -1 none
	const int*		neighbours;				// R3b2's two-portal neighbours, by depth then zone
	int				numNeighbours;
	int				numZones;
};

// R-R3-49: one room slot's publication identity, kept by reverb and written by the hardware at publication
//puncho - R3b1 round 2 (AXR3b1S-4): the two sequences are R2's 64-bit link sequences (snd_reverbmix.h), never narrowed
struct sndRoomPubIdentity_t
{
	unsigned long long	firstSequence, lastSequence;
	unsigned int		mapSerial, epoch;
	int					zone;
	unsigned int		incarnation;
	unsigned char		used, pad[7];
};

// the conversions, the engine's float expressions
static inline bool		SndRoomSend_Finite( float x );
static inline bool		SndRoomSend_FiniteD( double x );
static inline float		SndRoomSend_L( float db );
static inline float		SndRoomSend_B( float x );
// R-R3-30
static inline void		SndRoomSend_ResetEstimate( float preCushionDb, sndRoomSendEstimate_t& est );
static inline void		SndRoomSend_ResetOut( float preCushionDb, sndRoomSendOut_t& out );
static inline bool		SndRoomSend_InputValid( const sndRoomSendIn_t& in );
static inline void		SndRoomSend_Estimate( const sndRoomSendIn_t& in, sndRoomSendEstimate_t& est );
static inline bool		SndRoomSend_DryTarget( float postDb, float volumeAdd, bool beyondReach, bool unclamped, float& dryGain );
static inline void		SndRoomSend_Evaluate( const sndRoomSendIn_t& in, const sndRoomSendEstimate_t& est, float postCushionDb,
		float volumeAdd, sndRoomSendOut_t& out );
static inline bool		SndRoomSend_KeyAddValid( float keyDb, float volumeAdd );		// before a new voice is allocated
static inline float		SndRoomSend_SortKey( float keyDb );		// finite and in [-999, 999] before any int conversion
static inline void		SndRoomRecord_Reset( sndRoomRecord_t& r );
static inline void		SndRoomWindow_Clear( sndRoomWindow_t& w );		//puncho - DL5a r2 (AXDL5A-8): none, zone -1
// R-R3-31
static inline void		SndRoomLevels_Step( const sndRoomLevelIn_t& in, sndRoomLevelCache_t& cache );
//puncho - R3b1 round 2b (AXR3b1S-7): a device reset's: every zone's cache cleared, valid and actual false, until a
// successful reacquire's epoch event and level pass refill them (a failed reopen leaves none readable)
static inline void		SndRoomLevels_Invalidate( sndRoomLevelCache_t* caches, int numZones );
// R-R3-40
static inline void		SndRoomWet_Reach( const sndRoomWetBoundIn_t& in, sndRoomWetBoundOut_t& out );
static inline void		SndRoomWet_CollectPortal( float areaM2, const float* mins, const float* maxs, sndRoomPortalGeometry_t& g );
static inline float		SndRoomWet_MaxPortalM2( const sndRoomPortalGeometry_t& g );		// Smax; 0 none or unknown
static inline float		SndRoomWet_MapReach( const sndRoomPortalGeometry_t& g, const float* listener );	// M; FLT_MAX unknown
// R-R3-41: the plain policies
static inline bool		SndRoomSend_BeyondReach( bool global, bool listenerOwn, float distance, float maxDistance );
static inline bool		SndRoomSend_SourceCacheValid( unsigned int cachedEpoch, unsigned int currentEpoch );
static inline bool		SndRoomIdentity_Bind( unsigned int& identityEpoch, unsigned int currentEpoch );	// true: a new id is due
//puncho - R3b1 round 2b (AXR3b1S-9): no identity is reused. The next epoch is the current plus one; from the largest,
// or once exhausted (0), it is 0 for good, which SndRoomSend_SourceCacheValid never takes and the reverb's getters
// refuse. An id counter at its largest gives 0, never an id. Each test is made before the counter moves
static inline unsigned int			SndRoomEpoch_Next( unsigned int epoch );
static inline unsigned long long	SndRoomId_Next( unsigned long long& counter );
//puncho - R3b1 round 2b (AXR3b1S-11): one candidate into its zone's sum, a power finite and at least 0; a count at its
// largest refused before the sum or the count changes (false: nothing written). sameSerial false starts the zone anew
static inline bool		SndRoomCand_Add( bool sameSerial, double& sumW2, int& count, float sourceWetPower );
static inline bool		SndRoomScore_Acoustic( double sumW2, double matchedResidual, float& scoreDb );
static inline int		SndRoomCushion_Order( const float* preCushionDb, int count, int* order );
static inline float		SndRoomCushion_Target( const float* sortedPreDb, int dryCount, int maxEmitterChannels,
		int cushionFadeChannels, float fadeLimitDb );
static inline float		SndRoomCushion_Drift( float currentDb, float targetDb, float driftRate );
static inline float		SndRoomCushion_Map( float volumeDb, float fadeDb, float fadeOverDb );
static inline bool		SndRoomWants_Pending( bool zoneValid, bool liveUsable, bool terminalFailure );
static inline bool		SndRoomWants_PrevHold( int prev, int P, bool prevLive, int usableSlots, bool pPending, bool prepEnabled );
static inline bool		SndRoomWants_Fed( bool hasEligibleSource, double sumW2 );
static inline int		SndRoomWants_Merge( const sndRoomMergeIn_t& in, sndRoomMergeWant_t* out, int capacity );
static inline unsigned char	SndRoomSend_Slots( int sourceZone, int P, int ownSlot, int pSlot, int fallbackZone, int fallbackSlot,
		bool fallbackAllowed, int spillZone = -1, int spillSlot = -1 );
static inline int		SndRoomSend_NextLastLiveP( int lastLiveP, int P, bool pLive, bool pFailed );

/*
===============================================================================

	R-R3-37: roomsends 2, one update's snapshot. Every record is arrays named by the enums below; the emitter prints
	unsigned values %llu, doubles %.17g with their 16 hex digits, ints %d, floats %.9g with their 8 hex digits, in the
	order u, d, i, f. Lines: "roomsends 2 begin", "rs head", "rs cand k", "rs zone k", "rs pub k" with its "rs room k r",
	"rs cmd k c" and "rs want k w", the reverb's "rs level z", then "roomsends 2 end serial s". R3b1 fills the head,
	the zone sums and the levels; R3b2 and R3b3 fill the rest through reverb's append calls

===============================================================================
*/
#define SND_ROOMCAP_SCHEMA				2
#define SND_ROOMCAP_MAX_CANDIDATES		4096
#define SND_ROOMCAP_MAX_ZONES			256
#define SND_ROOMCAP_MAX_PUBLICATIONS	16
#define SND_ROOMCAP_PUB_COMMANDS		128
#define SND_ROOMCAP_PUB_ROOMS			6
#define SND_ROOMCAP_PUB_WANTS			16
//puncho - R3b3 part 1f (AXR3b3T-4, AXR3b3T-9): bit 2 of the head's capability marker (snd_occlusion.h's
// SND_ROOMCAP_I_CAPS): each slot row's post-tick routing mark (RSR_F_SLOT_FED) and each candidate's carried unity
// (RSC_I_CARRIED_UNITY) are written. Without it a stage-3 capture leaves both 0 and a reader must not take them
#define SND_ROOMCAP_CAPS_FED_CARRY		4

enum { RSH_U_MAP_SERIAL, RSH_U_SOURCE_EPOCH, RSH_U_LINK_EPOCH, RSH_U_ROOM_SERIAL, RSH_U_GENERATION, RSH_U_BUILD, RSH_U_TIME_MS,
	   RSH_U_RESERVED, RSH_U_COUNT };
enum { RSH_I_SCHEMA, RSH_I_STAGE, RSH_I_ENABLED, RSH_I_TRUNCATED, RSH_I_P, RSH_I_OWN, RSH_I_CANDIDATE, RSH_I_ROOM_PREPARED,
	   RSH_I_BOOTSTRAP, RSH_I_USABLE_SLOTS, RSH_I_NUM_ZONES, RSH_I_NUM_CANDIDATES, RSH_I_NUM_ZONE_RECORDS, RSH_I_NUM_PUBLICATIONS,
	   RSH_I_PREPARED, RSH_I_FROZEN, RSH_I_COUNT = 24 };
enum { RSH_F_DT_MS, RSH_F_COUPLED, RSH_F_SEND, RSH_F_APERTURE, RSH_F_GLIDE_MS, RSH_F_FADE_MS, RSH_F_COUNT = 16 };
struct sndRoomCapHead_t
{
	unsigned long long	u[RSH_U_COUNT];
	int					i[RSH_I_COUNT];
	float				f[RSH_F_COUNT];
};

enum { RSC_U_SOURCE_EPOCH, RSC_U_EMITTER_ID, RSC_U_CHANNEL_ID, RSC_U_ROOM_SERIAL, RSC_U_MAP_SERIAL, RSC_U_RESERVED, RSC_U_COUNT };
//puncho - R3b3 part 1f (AXR3b3T-9): RSC_I_CARRIED_UNITY, a spare int: 1 when the estimate's held route was the carried
// unity (the source zone the last preparation's P, roomPrepP, and not this update's P: ZoneRouteEnergy's second 1), else 0
enum { RSC_I_START_TIME, RSC_I_GATE_REASON, RSC_I_GLOBAL, RSC_I_UNCLAMPED, RSC_I_SAME_ROOM, RSC_I_BEYOND_REACH,
	   RSC_I_LISTENER_OWN, RSC_I_AREA, RSC_I_LOOKUP, RSC_I_SOURCE_ZONE, RSC_I_WET_REASON, RSC_I_REJECT_REASON,
	   RSC_I_ESTIMATE_VALID, RSC_I_PUBLISH_VALID, RSC_I_HAS_LAW, RSC_I_HAS_EVAL, RSC_I_IR_VALID, RSC_I_IR_ACTUAL, RSC_I_IR_KIND,
	   RSC_I_IR_INCARNATION, RSC_I_IR_EARLY_OFFSET, RSC_I_IR_LATE_OFFSET, RSC_I_ADMITTED, RSC_I_RANK, RSC_I_VOICE_SLOT,
	   RSC_I_VOICE_GENERATION, RSC_I_SEND_SLOTS, RSC_I_TAP, RSC_I_VOICE_STATE, RSC_I_SAMPLE_ID, RSC_I_START_SAMPLE,
	   RSC_I_WB_UNCLAMPED, RSC_I_WB_UPPER_KNOWN, RSC_I_WB_LOSS_NONNEGATIVE, RSC_I_CARRIED_UNITY, RSC_I_COUNT = 36 };
enum { RSC_F_DISTANCE, RSC_F_MIN_DISTANCE, RSC_F_MAX_DISTANCE,
	   RSC_F_PRE_CUSHION, RSC_F_FADE, RSC_F_STRAIGHT, RSC_F_EXCESS, RSC_F_K, RSC_F_COUPLED, RSC_F_SEND, RSC_F_IR_SOURCE,
	   RSC_F_IR_LISTENER, RSC_F_ROUTE_ENERGY,
	   RSC_F_EST_KEY, RSC_F_EST_W, RSC_F_EST_POWER,
	   RSC_F_OUT_KEY, RSC_F_OUT_W, RSC_F_OUT_SOURCE, RSC_F_OUT_COUPLED, RSC_F_OUT_POWER, RSC_F_OUT_DRY,
	   RSC_F_POST_CUSHION, RSC_F_VOLUME_ADD,
	   RSC_F_WB_FADE, RSC_F_WB_ADD, RSC_F_WB_PATH, RSC_F_WB_K, RSC_F_WB_SEND, RSC_F_WB_ENERGY, RSC_F_WB_HELD, RSC_F_WB_APERTURE,
	   RSC_F_WB_SMAX, RSC_F_WB_MAP, RSC_F_WB_RANGE, RSC_F_WB_UPPER,
	   RSC_F_IR_EARLY, RSC_F_IR_LATE, RSC_F_CUSHION_CUTOFF, RSC_F_CUSHION_PRE, RSC_F_CUSHION_POST,
	   RSC_F_DRY_GAIN, RSC_F_PITCH, RSC_F_FILTER, RSC_F_OWN_GAIN, RSC_F_COUPLED_GAIN, RSC_F_MATRIX_0,
	   RSC_F_COUNT = RSC_F_MATRIX_0 + 16 + 14 };
struct sndRoomCapCand_t
{
	unsigned long long	u[RSC_U_COUNT];
	int					i[RSC_I_COUNT];
	float				f[RSC_F_COUNT];
};

enum { RSZ_D_SUM_W2, RSZ_D_RESIDUAL, RSZ_D_COUNT };
enum { RSZ_U_ROOM_SERIAL, RSZ_U_COUNT };
enum { RSZ_I_ZONE, RSZ_I_COUNT_CANDIDATES, RSZ_I_HAS_SOURCE, RSZ_I_HAS_SCORE, RSZ_I_WANT_KIND, RSZ_I_RESERVED, RSZ_I_COUNT };
enum { RSZ_F_SCORE, RSZ_F_REACH, RSZ_F_COUNT = 4 };
struct sndRoomCapZone_t
{
	double				d[RSZ_D_COUNT];
	unsigned long long	u[RSZ_U_COUNT];
	int					i[RSZ_I_COUNT];
	float				f[RSZ_F_COUNT];
};

//puncho - R3b1 round 2 (AXR3b1S-4): the published entry's incarnation and the input status's named apart; the dry, own and
// coupled command gains apart; the publication's sequence and its input status's sequence each 64 bits
//puncho - R3b3 round 2 (AXR3b3S-7): stage 3's merge evidence in each slot's row: the merge's inputs of that slot at the
// serial's first ordinary tick (RSR_*_M_*: state, zone, the entry's incarnation and fade, the status's incarnation,
// tail and level) and the publication identity it was matched under (RSR_*_ID_*), with the matched residual it gave
enum { RSR_I_ZONE, RSR_I_STATE, RSR_I_PUB_INCARNATION, RSR_I_LIVE, RSR_I_FADE_OUT, RSR_I_TAIL, RSR_I_DRAINED, RSR_I_FADED,
	   RSR_I_STATUS_INCARNATION, RSR_I_M_STATE, RSR_I_M_ZONE, RSR_I_M_INCARNATION, RSR_I_M_FADE_OUT, RSR_I_M_STATUS_INCARNATION,
	   RSR_I_M_TAIL, RSR_I_ID_USED, RSR_I_ID_EPOCH, RSR_I_ID_MAP_SERIAL, RSR_I_ID_ZONE, RSR_I_ID_INCARNATION, RSR_I_COUNT };
enum { RSR_U_ID_FIRST, RSR_U_ID_LAST, RSR_U_COUNT };
//puncho - R3b3 part 1f (AXR3b3T-4): RSR_F_SLOT_FED, the spare float: 1 when the post-tick pool's SlotOfZone( the row's
// zone ) is this slot (LIVE, not closing, fed by this publication, whatever its input gain), else 0; a mark as
// RSM_F_WET_ONLY is. The routing reads the same map, so P's, a source's and the fallback's slots are read, not derived
enum { RSR_F_IN_GAIN, RSR_F_EARLY, RSR_F_LATE, RSR_F_FILTER, RSR_F_LEVEL, RSR_F_M_LEVEL, RSR_F_M_RESIDUAL, RSR_F_SLOT_FED,
	   RSR_F_COUNT = 8 };
struct sndRoomCapRoom_t
{
	unsigned long long	u[RSR_U_COUNT];
	int					i[RSR_I_COUNT];
	float				f[RSR_F_COUNT];
};
//puncho - R3b3 round 2 (AXR3b3S-7): a command's sample id is the name hash of the sample its start lies in (the
// candidate's), its frame count apart; its candidate the snapshot's record of the same voice slot and generation;
// the voice's room stamp (source zone, epoch, serial), its sends before the slot patch and its wet-only mark
enum { RSM_I_VOICE_SLOT, RSM_I_GENERATION, RSM_I_STATE, RSM_I_START, RSM_I_SAMPLE_ID, RSM_I_SEND_SLOTS, RSM_I_TAP, RSM_I_CANDIDATE,
	   RSM_I_SAMPLE_FRAMES, RSM_I_ROOM_SOURCE_ZONE, RSM_I_ROOM_EPOCH, RSM_I_ROOM_SERIAL, RSM_I_COUNT = 12 };
enum { RSM_F_DRY_GAIN, RSM_F_OWN_GAIN, RSM_F_COUPLED_GAIN, RSM_F_PITCH, RSM_F_FILTER, RSM_F_MATRIX_0,
	   RSM_F_CMD_OWN = RSM_F_MATRIX_0 + 16, RSM_F_CMD_COUPLED, RSM_F_WET_ONLY, RSM_F_COUNT = RSM_F_MATRIX_0 + 16 + 7 };
struct sndRoomCapCommand_t
{
	int					i[RSM_I_COUNT];
	float				f[RSM_F_COUNT];
};
enum { RSW_I_ZONE, RSW_I_KIND, RSW_I_COUNT };
enum { RSW_F_SCORE, RSW_F_EARLY, RSW_F_LATE, RSW_F_FILTER, RSW_F_ENCODE_0, RSW_F_COUNT = RSW_F_ENCODE_0 + 8 };
struct sndRoomCapWant_t
{
	int					i[RSW_I_COUNT];
	float				f[RSW_F_COUNT];
};
//puncho - R3b3 round 2 (AXR3b3S-7): the merge's serial and its status inputs (sequence, acknowledged, published), map
// serial, epoch and counts; P's silent completion; the allocated room-path voices before the slot patch and those of them
// awaiting a slot; the prepared and bootstrap state of this publication's tick
enum { RSP_U_ROOM_SERIAL, RSP_U_PUB_SEQUENCE, RSP_U_MAP_SERIAL, RSP_U_LINK_EPOCH, RSP_U_STATUS_SEQUENCE, RSP_U_M_SERIAL,
	   RSP_U_M_STATUS_SEQUENCE, RSP_U_M_ACKNOWLEDGED, RSP_U_M_PUBLISHED, RSP_U_COUNT };
enum { RSP_I_FENCE, RSP_I_NUM_COMMANDS, RSP_I_NUM_WANTS, RSP_I_FAILED_BITS_0, RSP_I_DESTINATION = RSP_I_FAILED_BITS_0 + 8,
	   RSP_I_INPUT_STATUS, RSP_I_M_MAP_SERIAL = RSP_I_INPUT_STATUS + 6, RSP_I_M_EPOCH, RSP_I_M_NUM_WANTS, RSP_I_M_NUM_FED,
	   RSP_I_P_SILENT, RSP_I_ALLOCATED, RSP_I_AWAITING, RSP_I_ROOM_PREPARED, RSP_I_BOOTSTRAP, RSP_I_USED, RSP_I_COUNT = 32 };
enum { RSP_F_COUNT = 16 };
struct sndRoomCapPub_t
{
	unsigned long long	u[RSP_U_COUNT];
	int					i[RSP_I_COUNT];
	float				f[RSP_F_COUNT];
	sndRoomCapRoom_t	rooms[SND_ROOMCAP_PUB_ROOMS];
	sndRoomCapCommand_t	commands[SND_ROOMCAP_PUB_COMMANDS];
	sndRoomCapWant_t	wants[SND_ROOMCAP_PUB_WANTS];
};

// R-R3-31's adapter evidence: one SndRoomLevels_Step call, its input (the level values zero unless the getter
// succeeded), the cache before and after. u: in, before, after ( mapSerial, sourceEpoch, incarnation ); d: the two
// input dB; i: in ( zone, kind, success, early silent, early offset, late silent, late offset ), before and after
// ( zone, kind, early offset, late offset, valid, actual ); f: in ( record early, late ), before and after ( early, late )
#define SND_ROOMCAP_MAX_LEVEL_STEPS		256
struct sndRoomCapLevelStep_t
{
	unsigned long long	u[9];
	double				d[2];
	int					i[19];
	float				f[6];
};
static inline void		SndRoomCap_LevelStepPack( const sndRoomLevelIn_t& in, const sndRoomLevelCache_t& before,
		const sndRoomLevelCache_t& after, sndRoomCapLevelStep_t& out );
static inline void		SndRoomCap_LevelStepUnpack( const sndRoomCapLevelStep_t& rec, sndRoomLevelIn_t& in, sndRoomLevelCache_t& before,
		sndRoomLevelCache_t& after );

// R-R3-37's explicit sizes: 4,096 candidates of at most 512 B, 256 zones of 64 B, 16 publications of at most 22,528 B
static_assert( sizeof( sndRoomCapHead_t ) <= 256, "R-R3-37: the header is at most 256 B" );
static_assert( sizeof( sndRoomCapCand_t ) <= 512, "R-R3-37: a candidate record is at most 512 B" );
static_assert( sizeof( sndRoomCapZone_t ) <= 64, "R-R3-37: a zone record is at most 64 B" );
static_assert( sizeof( sndRoomCapPub_t ) <= 22528, "R-R3-37: a publication record is at most 22,528 B" );
static_assert( RSP_I_USED <= RSP_I_COUNT && RSM_F_WET_ONLY < RSM_F_COUNT, "R3b3 round 2: stage 3's fields fit their arrays" );
static_assert( RSC_I_CARRIED_UNITY < RSC_I_COUNT && RSR_F_SLOT_FED < RSR_F_COUNT, "R3b3 part 1f: the two fields in spare places" );
static_assert( sizeof( sndRoomRecord_t ) <= 144, "C-R3-15: the channel's record and its 16 B identity within 160 B" );
//puncho start - DL5a r2 (AXDL5A-6): the capture's law, marked by bit 3 of the capability marker (snd_occlusion.h's
// SND_ROOMCAP_I_CAPS, the head's int after RSH_I_FROZEN): the head's latched law (0 stock, 1 energy) in the int after it,
// and each candidate's law terms in spare places: its window flags (SND_ROOMLAW_*, and 8 when the mixer's publication
// record matched), the window, its target, T( p ) and xC. HAS_LAW stays "eligible", in either law
#define SND_ROOMCAP_CAPS_DISTANCE_LAW	8
#define SND_ROOMCAP_I_DISTANCE_LAW		( RSH_I_FROZEN + 2 )
#define RSC_I_LAW_FLAGS					( RSC_I_CARRIED_UNITY + 1 )
#define RSC_F_LAW_WINDOW				( RSC_F_MATRIX_0 + 16 )
#define RSC_F_LAW_TARGET				( RSC_F_LAW_WINDOW + 1 )
#define RSC_F_LAW_TAPER_P				( RSC_F_LAW_WINDOW + 2 )
#define RSC_F_LAW_XC					( RSC_F_LAW_WINDOW + 3 )
#define SND_ROOMLAW_PUBLISHED			8
static_assert( SND_ROOMCAP_I_DISTANCE_LAW < RSH_I_COUNT && RSC_I_LAW_FLAGS < RSC_I_COUNT && RSC_F_LAW_XC < RSC_F_COUNT,
			   "DL5a r2: the law's capture fields in spare places" );
//puncho end
//puncho start - CR45 (R14): written only while a switch is on, so both off capture and print as build 185. The head: on (1), the
// latched law, scale and fall; a candidate: the share it took (-1 the fixed one), its two falls (dB), the r of its source
// tap's fall (m) and the exit it read (SND_ROOMEXIT_*), in spare places
#define RSH_F_CR45_ON					( RSH_F_FADE_MS + 1 )
#define RSH_F_CR45_LAW					( RSH_F_FADE_MS + 2 )
#define RSH_F_CR45_SCALE				( RSH_F_FADE_MS + 3 )
#define RSH_F_CR45_FALL					( RSH_F_FADE_MS + 4 )
#define RSC_F_CR45_SHARE				( RSC_F_LAW_XC + 1 )
#define RSC_F_CR45_FALL					( RSC_F_LAW_XC + 2 )
#define RSC_F_CR45_COUPLED_FALL			( RSC_F_LAW_XC + 3 )
#define RSC_F_CR45_R					( RSC_F_LAW_XC + 4 )
#define RSC_F_CR45_KIND					( RSC_F_LAW_XC + 5 )
static_assert( RSH_F_CR45_FALL < RSH_F_COUNT && RSC_F_CR45_KIND < RSC_F_COUNT, "CR45: the capture fields in spare places" );
//puncho end

// a snapshot as reverb holds it; the emitter prints it through print, which ends a line at "\n"
typedef void ( *sndRoomCapPrint_t )( void* ctx, const char* fmt, ... );
struct sndRoomCapView_t
{
	const sndRoomCapHead_t*		head;
	const sndRoomCapCand_t*		candidates;
	int							numCandidates;
	const sndRoomCapZone_t*		zones;
	int							numZones;
	const sndRoomCapPub_t*		publications;
	int							numPublications;
	const sndRoomCapLevelStep_t*	levelSteps;
	int							numLevelSteps;
};
static inline void		SndRoomCap_Emit( const sndRoomCapView_t& view, const sndRoomLevelCache_t* levels, int numLevels,
		sndRoomCapPrint_t print, void* ctx );
static inline unsigned int			SndRoomCap_Bits( float f );
static inline unsigned long long	SndRoomCap_BitsD( double d );
//puncho - R3b1 round 2b (AXR3b1S-6): the snapshot's life. The epoch event invalidates the snapshot (its head's room
// serial 0: no print pairs an old head with new levels), clears its counts and marks the level steps after it pending;
// the first snapshot opened after it keeps them (its head carries that epoch), every other opening clears them
static inline void		SndRoomCap_EpochEvent( int* counts, bool& truncated, bool& stepsPending, unsigned long long* headRoomSerial );
static inline void		SndRoomCap_Open( int* counts, bool& truncated, bool& stepsPending );
//puncho - R3b1 round 3 (AXR3b1S2-2): a device reset's: the snapshot invalid and its counts 0 as at an epoch event, but
// nothing pending (no level pass follows a reset until a reacquire's own epoch event)
static inline void		SndRoomCap_Invalidate( int* counts, bool& truncated, bool& stepsPending, unsigned long long* headRoomSerial );
// R3b public end

//puncho start - R3b3 (R-R3-45, R-R3-46; DR-570 ruling 3): the engine's admission and dry cushion as plain helpers, so
// that TOOLS/conv/roomroute's integration host runs the code snd_world.cpp and snd_emitter.cpp call. Each "Fixture" says
// what its host check should show
// R-R3-45: a record the rooms arm made in this serial and epoch: eligible, its epoch and its serial the current ones, and
// neither 0. Fixture (record current): each of the five conditions failing alone gives false; epochs 0 == 0 false
static inline bool SndRoomAdmit_Current( const sndRoomRecord_t& r, const unsigned int sourceEpoch, const unsigned int roomSerial )
{
	return r.eligible != 0 && r.sourceEpoch != 0 && r.sourceEpoch == sourceEpoch && r.roomSerial != 0 && r.roomSerial == roomSerial;
}
// R-R3-45: the world's mute test's and sort key's operand: a current record's key, finite and held to [-999, 999], else
// the channel's dry volume as today. Fixture (admission operand): current, a wet-only key -30 over dry -60 is above
// -60 (admitted) and sorts at -30; a NaN key -999 (muted); not current, the dry volume as given, a NaN one too
static inline float SndRoomAdmit_Db( const bool current, const float keyDb, const float volumeDb )
{
	return current ? SndRoomSend_SortKey( keyDb ) : volumeDb;
}
// R-R3-46: whether H1 may allocate a new voice. On the rooms path the publication valid and L( key + add ) a valid
// level above 1e-5; a hard-gated channel on the armed path never; any other today's volume test. Fixture (new voice):
// rooms path, key -999 or NaN, an add making the sum not finite, L at or below 1e-5 or publishValid false: none,
// whatever the volume; hard-gated: none; otherwise none at volume 1e-5, a voice above it and at NaN (as today's <=)
static inline bool SndRoomAdmit_NewVoice( const bool roomPath, const bool hardGated, const bool publishValid, const float keyDb,
		const float volumeAdd, const float volume )
{
	if( roomPath )
	{
		return publishValid && SndRoomSend_KeyAddValid( keyDb, volumeAdd ) && SndRoomSend_L( keyDb + volumeAdd ) > 0.00001f;
	}
	return !hardGated && !( volume <= 0.00001f );
}
//puncho start - R3b3 round 2 (AXR3b3S-2): the excess smoother's "silent last update" stays build 109's, the world's dry
// mute. A room-path voice remembers that its channel was admitted by its wet alone: a channel the world could mute
// whose pre-cushion dry was at or below silence (build 109 freed its voice). Fixture (dry silent): CanMute and -60 or
// below: wet-only; above -60 or CanMute false: not; no voice, or a wet-only one: silent before; any other voice: heard
static inline bool SndRoomDry_WetOnly( const bool canMute, const float preCushionDb, const float silenceDb )
{
	return canMute && preCushionDb <= silenceDb;
}
static inline bool SndRoomDry_SilentBefore( const bool hasVoice, const bool voiceWetOnly )
{
	return !hasVoice || voiceWetOnly;
}
//puncho end
//puncho start - R3b3 round 2 (AXR3b3S-5): the cushion in place. The dry-audible entries by dry descending, equal ones
// by traversalOf( index ) ascending (the world's visit order, build 109's tie; the list helpers pass the index); the u
// of the cutoff (u = max - fade channels in [0, 127]) and the cutoff held as AdjustForCushionChannels holds its target
struct sndRoomCushionListOrder_t
{
	int operator()( const int i ) const
	{
		return i;
	}
};
template< typename traversal_t >
static inline int SndRoomCushion_OrderBy( const float* db, const int count, int* order, const traversal_t& traversalOf )
{
	int n = 0;
	for( int i = 0; i < count && n < SND_ROOMSEND_MAX_DRY; i++ )
	{
		const float v = db[i];
		if( !SndRoomSend_Finite( v ) || !( v > SND_ROOMSEND_SILENCE_DB ) )
		{
			continue;
		}
		const int t = traversalOf( i );
		int at = n++;
		while( at > 0 && ( db[order[at - 1]] < v || ( db[order[at - 1]] == v && traversalOf( order[at - 1] ) > t ) ) )
		{
			order[at] = order[at - 1];
			at--;
		}
		order[at] = i;
	}
	return n;
}
static inline int SndRoomCushion_U( const int maxEmitterChannels, const int cushionFadeChannels )
{
	// AXR3b1S-10: no int overflow
	const long long wide = ( long long )maxEmitterChannels - ( long long )cushionFadeChannels;
	return ( wide < 0 ) ? 0 : ( ( wide > SND_ROOMSEND_MAX_DRY ) ? SND_ROOMSEND_MAX_DRY : ( int )wide );
}
static inline float SndRoomCushion_TargetAt( const float uthDb, const int dryCount, const int u, const float fadeLimitDb )
{
	if( dryCount <= u || !SndRoomSend_Finite( uthDb ) || uthDb < SND_ROOMSEND_SILENCE_DB )
	{
		return SND_ROOMSEND_SILENCE_DB;
	}
	return ( uthDb > fadeLimitDb ) ? fadeLimitDb : uthDb;
}
// R-R3-45: the dry-ordered cushion once the key selected a channel, in place over db (the admitted channels' dry
// volumes in list order, at most 127 read): the dry-audible ones give the cutoff and are mapped (_Map,
// MapVolumeFromFadeDB's expression); every other finite one, wet-only and at or below -60, becomes -60 (the dry the
// sends then evaluate at); a not finite one is kept. Gives the drifted cushion, targetDb the cutoff. Scratch: the one
// index array, 508 B (with the caller's dB array 1,016 B). Fixture (dry cushion): u or fewer dry entries cut at -60,
// more at the u-th by dry, not by list order (a wet-only first entry neither counts nor moves); equal dry by the
// traversal; drift at most driftRate; -75 wet-only becomes -60; only dry entries are mapped
template< typename traversal_t >
static inline float SndRoomCushion_ApplyInPlace( float* db, const int count, const int maxEmitterChannels,
		const int cushionFadeChannels, const float fadeLimitDb, const float fadeOverDb, const float currentDb, const float driftRate,
		float& targetDb, const traversal_t& traversalOf )
{
	int order[SND_ROOMSEND_MAX_DRY];
	const int n = ( count < 0 ) ? 0 : ( ( count > SND_ROOMSEND_MAX_DRY ) ? SND_ROOMSEND_MAX_DRY : count );
	const int dryCount = SndRoomCushion_OrderBy( db, n, order, traversalOf );
	const int u = SndRoomCushion_U( maxEmitterChannels, cushionFadeChannels );
	targetDb = SndRoomCushion_TargetAt( ( dryCount > u ) ? db[order[u]] : SND_ROOMSEND_SILENCE_DB, dryCount, u, fadeLimitDb );
	const float driftedDb = SndRoomCushion_Drift( currentDb, targetDb, driftRate );
	for( int i = 0; i < dryCount; i++ )
	{
		db[order[i]] = SndRoomCushion_Map( db[order[i]], driftedDb, fadeOverDb );
	}
	for( int i = 0; i < n; i++ )
	{
		db[i] = ( SndRoomSend_Finite( db[i] ) && !( db[i] > SND_ROOMSEND_SILENCE_DB ) ) ? SND_ROOMSEND_SILENCE_DB : db[i];
	}
	return driftedDb;
}
//puncho end
// R-R3-45: the cushion of preDb into postDb, ties in list order: SndRoomCushion_ApplyInPlace over a copy (round 2: a
// finite entry at or below -60 comes out -60). Fixture (dry cushion) as that one's, with list order for the traversal
static inline float SndRoomCushion_Apply( const float* preDb, const int count, const int maxEmitterChannels,
		const int cushionFadeChannels, const float fadeLimitDb, const float fadeOverDb, const float currentDb, const float driftRate,
		float* postDb, float& targetDb )
{
	const int n = ( count < 0 ) ? 0 : ( ( count > SND_ROOMSEND_MAX_DRY ) ? SND_ROOMSEND_MAX_DRY : count );
	for( int i = 0; i < n; i++ )
	{
		postDb[i] = preDb[i];
	}
	return SndRoomCushion_ApplyInPlace( postDb, n, maxEmitterChannels, cushionFadeChannels, fadeLimitDb, fadeOverDb, currentDb, driftRate,
										targetDb, sndRoomCushionListOrder_t() );
}
//puncho end

/*
===============================================================================

	The bodies. Nothing below is a normative dependency beyond what the public block says

===============================================================================
*/

static inline unsigned int SndRoomCap_Bits( const float f )
{
	union { float f; unsigned int u; } c;
	c.f = f;
	return c.u;
}

static inline unsigned long long SndRoomCap_BitsD( const double d )
{
	union { double d; unsigned long long u; } c;
	c.d = d;
	return c.u;
}

// by the bits, so that no floating-point mode can fold it away
static inline bool SndRoomSend_Finite( const float x )
{
	return ( SndRoomCap_Bits( x ) & 0x7f800000u ) != 0x7f800000u;
}

static inline bool SndRoomSend_FiniteD( const double x )
{
	return ( SndRoomCap_BitsD( x ) & 0x7ff0000000000000ull ) != 0x7ff0000000000000ull;
}

// snd_local.h's DBtoLinear and LinearToDB, their constants, parentheses and order kept (R-R3-30)
static inline float SndRoomSend_L( const float db )
{
	return powf( 2.0f, db * ( 1.0f / 6.0f ) );
}

static inline float SndRoomSend_B( const float x )
{
	return ( x > 0.0f ) ? ( logf( x ) * ( 6.0f / 0.693147181f ) ) : -999.0f;
}

static inline void SndRoomSend_ResetEstimate( const float preCushionDb, sndRoomSendEstimate_t& est )
{
	est.keyDb = SndRoomSend_Finite( preCushionDb ) ? preCushionDb : SND_ROOMSEND_NONE_DB;
	est.w = 0.0f;
	est.sourceWetPower = 0.0f;
	est.keyGain = 0.0f;		//puncho - DL5b (R-DL-10): the law's estimate sets its own
	est.valid = false;
}

static inline void SndRoomSend_ResetOut( const float preCushionDb, sndRoomSendOut_t& out )
{
	out.keyDb = SndRoomSend_Finite( preCushionDb ) ? preCushionDb : SND_ROOMSEND_NONE_DB;
	out.w = 0.0f;
	out.sourceSend = 0.0f;
	out.coupledSend = 0.0f;
	out.sourceWetPower = 0.0f;
	out.dryGain = 0.0f;
	out.publishValid = false;
}

static inline bool SndRoomSend_Unit( const float x )
{
	return SndRoomSend_Finite( x ) && x >= 0.0f && x <= 1.0f;
}

static inline bool SndRoomSend_Power( const float x )
{
	return SndRoomSend_Finite( x ) && x >= 0.0f;
}

// every float before global handling: finite dB, k and coupled in [0, 1], send in [0, 4], energies finite and >= 0
static inline bool SndRoomSend_InputValid( const sndRoomSendIn_t& in )
{
	return SndRoomSend_Finite( in.preCushionDb ) && SndRoomSend_Finite( in.fadeDb ) && SndRoomSend_Finite( in.straightDb ) &&
		   SndRoomSend_Finite( in.excessDb ) && SndRoomSend_Unit( in.k ) && SndRoomSend_Unit( in.coupled ) &&
		   SndRoomSend_Finite( in.send ) && in.send >= 0.0f && in.send <= SND_ROOMSEND_MAX_SEND &&
		   SndRoomSend_Power( in.irSource ) && SndRoomSend_Power( in.irListener ) && SndRoomSend_Power( in.routeEnergy );
}

static inline void SndRoomSend_Estimate( const sndRoomSendIn_t& in, sndRoomSendEstimate_t& est )
{
	SndRoomSend_ResetEstimate( in.preCushionDb, est );
	if( !SndRoomSend_InputValid( in ) )
	{
		return;		// the dry key stays (or -999), nothing wet
	}
	if( in.global )
	{
		est.valid = true;		// key = preCushionDb, no w, no power
		return;
	}
	// 1, 2: beyond reach no dry amplitude and no coupled estimate; the -60 sentinel is never used for coupling
	const float D = in.beyondReach ? 0.0f : SndRoomSend_L( in.preCushionDb );
	const float lf = SndRoomSend_L( in.fadeDb );
	const float product = in.irSource * in.routeEnergy;
	const float root = sqrtf( product );
	const float W = lf * in.send * root;
	float C = 0.0f;
	bool ok = SndRoomSend_Finite( D ) && SndRoomSend_Finite( lf ) && SndRoomSend_Finite( product ) && SndRoomSend_Finite( root ) &&
			  SndRoomSend_Finite( W );
	if( ok && !in.sameRoom && !in.beyondReach )
	{
		const float lc = SndRoomSend_L( in.preCushionDb - in.straightDb );
		const float rl = sqrtf( in.irListener );
		C = lc * in.coupled * in.send * rl;
		ok = SndRoomSend_Finite( in.preCushionDb - in.straightDb ) && SndRoomSend_Finite( lc ) && SndRoomSend_Finite( rl ) &&
			 SndRoomSend_Finite( C );
	}
	if( !ok )
	{
		return;
	}
	// 3: the power, then the key of the louder of dry and the wet amplitude, then w
	const float W2 = W * W;
	const float C2 = C * C;
	const float sum = W2 + C2;
	const float wet = sqrtf( sum );
	const float key = SndRoomSend_B( ( D > wet ) ? D : wet );
	const float w0 = ( key + 60.0f ) / 30.0f;
	if( !SndRoomSend_Finite( W2 ) || !SndRoomSend_Finite( C2 ) || !SndRoomSend_Finite( sum ) || !SndRoomSend_Finite( wet ) ||
			!SndRoomSend_Finite( key ) || !SndRoomSend_Finite( w0 ) )
	{
		return;
	}
	est.keyDb = key;
	est.w = ( w0 < 0.0f ) ? 0.0f : ( ( w0 > 1.0f ) ? 1.0f : w0 );
	est.sourceWetPower = W2;
	est.valid = true;
}

// postDb, add, their float sum and L( sum ) are validated before the silence and clamp branches
static inline bool SndRoomSend_DryTarget( const float postDb, const float volumeAdd, const bool beyondReach, const bool unclamped,
		float& dryGain )
{
	dryGain = 0.0f;
	if( !SndRoomSend_Finite( postDb ) || !SndRoomSend_Finite( volumeAdd ) )
	{
		return false;
	}
	const float sum = postDb + volumeAdd;
	if( !SndRoomSend_Finite( sum ) )
	{
		return false;
	}
	const float amp = SndRoomSend_L( sum );
	if( !SndRoomSend_Finite( amp ) )
	{
		return false;
	}
	if( postDb <= SND_ROOMSEND_SILENCE_DB || beyondReach )
	{
		return true;		// exact 0
	}
	dryGain = ( unclamped || amp < 1.0f ) ? amp : 1.0f;
	return true;
}

static inline void SndRoomSend_Evaluate( const sndRoomSendIn_t& in, const sndRoomSendEstimate_t& est, const float postCushionDb,
		const float volumeAdd, sndRoomSendOut_t& out )
{
	SndRoomSend_ResetOut( in.preCushionDb, out );
	// the frozen estimate is read, never rewritten; one that fails its own checks counts as wet-invalid
	const bool estOk = est.valid && SndRoomSend_Finite( est.keyDb ) && SndRoomSend_Power( est.sourceWetPower ) &&
					   SndRoomSend_Unit( est.w );
	if( !SndRoomSend_DryTarget( postCushionDb, volumeAdd, in.beyondReach, in.unclamped, out.dryGain ) )
	{
		return;		// AXR3b1S-1: publishValid false, the reset dry key, no w, power or send
	}
	out.publishValid = true;
	//puncho - R3b1 round 3 (AXR3b1S2-3): the reset's key stays: a valid global's is already its dry key, and an input
	// that fails its checks keeps the reset dry key (-999 for a NaN dry), whatever estimate is passed
	if( !estOk || in.global || !SndRoomSend_InputValid( in ) )
	{
		return;
	}
	// 4: the source send from the frozen inputs and w, pre-filter; 5: the coupled send from the post-cushion dry,
	// post-filter, foreign and in reach only. Both exclude send, R2's room input gain. Each raw amplitude is checked
	// before its clamp, so an overflow is never published as a clamped 1 (AXR3b1S-1)
	const float w = est.w;
	const float straight = in.beyondReach ? SND_ROOMSEND_BEYOND_DB : in.straightDb;
	const float excess = in.beyondReach ? 0.0f : in.excessDb;
	const float sourceDb = in.fadeDb + straight + excess + volumeAdd - ( 1.0f - in.k ) * ( straight + excess ) * w;
	float source = SndRoomSend_L( sourceDb );
	bool ok = SndRoomSend_Finite( sourceDb ) && SndRoomSend_Finite( source );
	if( ok && !in.unclamped && source > 1.0f )
	{
		source = 1.0f;
	}
	float coupled = 0.0f;
	if( ok && !in.sameRoom && !in.beyondReach )
	{
		const float coupledDb = postCushionDb + volumeAdd - ( 1.0f - in.k ) * in.straightDb * w;
		float level = SndRoomSend_L( coupledDb );
		ok = SndRoomSend_Finite( coupledDb ) && SndRoomSend_Finite( level );
		if( ok && !in.unclamped && level > 1.0f )
		{
			level = 1.0f;
		}
		coupled = level * in.coupled;
		ok = ok && SndRoomSend_Finite( coupled );
	}
	if( !ok )
	{
		return;		// an overflow: the reset dry key, nothing wet; the dry stays
	}
	out.keyDb = est.keyDb;
	out.w = w;
	out.sourceWetPower = est.sourceWetPower;
	out.sourceSend = source;
	out.coupledSend = coupled;
}

static inline bool SndRoomSend_KeyAddValid( const float keyDb, const float volumeAdd )
{
	const float sum = keyDb + volumeAdd;
	return SndRoomSend_Finite( keyDb ) && SndRoomSend_Finite( volumeAdd ) && SndRoomSend_Finite( sum ) &&
		   SndRoomSend_Finite( SndRoomSend_L( sum ) );
}

static inline float SndRoomSend_SortKey( const float keyDb )
{
	if( !SndRoomSend_Finite( keyDb ) )
	{
		return SND_ROOMSEND_NONE_DB;
	}
	return ( keyDb < SND_ROOMSEND_NONE_DB ) ? SND_ROOMSEND_NONE_DB : ( ( keyDb > SND_ROOMSEND_KEY_MAX_DB ) ? SND_ROOMSEND_KEY_MAX_DB : keyDb );
}

// R-R3-33: key -999, zones and area -1, every wet value, w, eligibility and serial 0
static inline void SndRoomRecord_Reset( sndRoomRecord_t& r )
{
	sndRoomRecord_t zero = {};
	r = zero;
	r.estimate.keyDb = SND_ROOMSEND_NONE_DB;
	r.out.keyDb = SND_ROOMSEND_NONE_DB;
	r.in.preCushionDb = SND_ROOMSEND_NONE_DB;
	r.in.fadeDb = SND_ROOMSEND_NONE_DB;
	r.sourceZone = -1;
	r.sourceArea = -1;
	r.traversal = -1;
}

//puncho - DL5a r2 (AXDL5A-8): a new channel's window (its constructor's): none estimated or published (serial 0 binds
// nothing), zone -1
static inline void SndRoomWindow_Clear( sndRoomWindow_t& w )
{
	const sndRoomWindow_t none = {};
	w = none;
	w.zone = -1;
}

// a term's energy: 0 when silent, else 10^( dB / 10 ); ok false when that is not finite and >= 0
static inline float SndRoomLevels_Energy( const sndRoomLevelValue_t& v, bool& ok )
{
	if( v.silent )
	{
		return 0.0f;
	}
	const float e = ( float )pow( 10.0, v.db / 10.0 );
	ok = ok && SndRoomSend_FiniteD( v.db ) && SndRoomSend_Finite( e ) && e >= 0.0f;
	return e;
}

// B1's record estimate: 2 10^( dB / 10 ) for a finite term above -99.99 dB (+3.0103 dB, conservative), else disabled
static inline float SndRoomLevels_Record( const float db, bool& enabled )
{
	enabled = false;
	if( !SndRoomSend_Finite( db ) || !( db > SND_ROOMLEVEL_SILENT_DB ) )
	{
		return 0.0f;
	}
	const float e = ( float )( 2.0 * pow( 10.0, ( double )db / 10.0 ) );
	enabled = SndRoomSend_Finite( e );
	return enabled ? e : 0.0f;
}

static inline void SndRoomLevels_Install( const sndRoomLevelIn_t& in, sndRoomLevelCache_t& c )
{
	bool ok = true;
	const float early = SndRoomLevels_Energy( in.early, ok );
	const float late = SndRoomLevels_Energy( in.late, ok );
	c.incarnation = in.incarnation;
	c.early = ok ? early : 0.0f;
	c.late = ok ? late : 0.0f;
	c.earlyOffsetValid = ok && in.early.offsetValid;
	c.lateOffsetValid = ok && in.late.offsetValid;
	c.valid = ok;
	c.actual = ok;
}

// the rules in order: a new identity or kind, or no bake, clears; B2 false invalidates (never the record), B2 true
// installs; B1 true installs on its first success or a changed incarnation; B1 false keeps this identity's completed
// levels (an evicted IR is not new data), else the record's estimate. The values are read only on success
static inline void SndRoomLevels_Step( const sndRoomLevelIn_t& in, sndRoomLevelCache_t& c )
{
	if( c.mapSerial != in.mapSerial || c.sourceEpoch != in.sourceEpoch || c.zone != in.zone || c.bakeKind != in.bakeKind ||
			in.bakeKind == SND_ROOMLEVEL_NONE )
	{
		const sndRoomLevelCache_t zero = {};
		c = zero;
		c.mapSerial = in.mapSerial;
		c.sourceEpoch = in.sourceEpoch;
		c.zone = in.zone;
		c.bakeKind = in.bakeKind;
	}
	if( in.bakeKind == SND_ROOMLEVEL_B2 )
	{
		if( !in.getterSuccess )
		{
			c.incarnation = 0;
			c.early = c.late = 0.0f;
			c.earlyOffsetValid = c.lateOffsetValid = c.valid = c.actual = false;
			return;
		}
		SndRoomLevels_Install( in, c );
		return;
	}
	if( in.bakeKind != SND_ROOMLEVEL_B1 )
	{
		return;
	}
	if( in.getterSuccess )
	{
		if( !( c.actual && c.incarnation == in.incarnation ) )
		{
			SndRoomLevels_Install( in, c );
		}
		return;
	}
	if( c.actual )
	{
		return;
	}
	bool earlyOn, lateOn;
	c.incarnation = 0;
	c.early = SndRoomLevels_Record( in.recordEarlyDb, earlyOn );
	c.late = SndRoomLevels_Record( in.recordLateDb, lateOn );
	c.earlyOffsetValid = earlyOn;
	c.lateOffsetValid = lateOn;
	c.valid = true;
	c.actual = false;
}

static inline void SndRoomLevels_Invalidate( sndRoomLevelCache_t* caches, const int numZones )
{
	for( int z = 0; z < numZones && caches != 0; z++ )
	{
		const sndRoomLevelCache_t zero = {};
		caches[z] = zero;
	}
}

// a double rounded to the next float at or above it, FLT_MAX at most
static inline float SndRoomWet_Up( const double x )
{
	if( !( x < ( double )FLT_MAX ) )
	{
		return FLT_MAX;
	}
	float f = ( float )x;
	if( ( double )f < x )
	{
		f = nextafterf( f, FLT_MAX );
	}
	return f;
}

// R-R3-40: K = ( s g )^2 E bounds the unit-input wet before the route; U2( d ) = K max( Rheld, 8 A Tbest( d, 10 ) ) with
// Tbest( d, h ) = Smax / ( Smax + 2 pi ( d / h )^2 ), d the route length in metres. Rejected only where U2 < F^2
// strictly; anything not known, not finite or out of the proven ranges keeps the map's reach M
static inline void SndRoomWet_Reach( const sndRoomWetBoundIn_t& in, sndRoomWetBoundOut_t& out )
{
	const double inflate = 1.0 + 64.0 * ( double )FLT_EPSILON;
	const double floor2 = SND_ROOMWET_FLOOR_POWER;
	const double twoPi = 6.283185307179586;
	const bool geometry = SndRoomSend_Finite( in.mapReach ) && in.mapReach >= 0.0f && in.mapReach < FLT_MAX;	// FLT_MAX: unknown
	const float M = geometry ? in.mapReach : FLT_MAX;
	out.rangeUnits = M;
	out.upperPowerAtRange = FLT_MAX;
	out.reason = geometry ? SND_ROOMWET_UNKNOWN : SND_ROOMWET_HARD;
	if( !geometry || !in.upperKnown || !in.lossNonnegative )
	{
		return;
	}
	const bool ranges = SndRoomSend_Finite( in.fadeDb ) && in.fadeDb >= -256.0f && in.fadeDb <= 256.0f &&
						SndRoomSend_Finite( in.addMaxDb ) && in.addMaxDb >= -256.0f && in.addMaxDb <= 256.0f &&
						SndRoomSend_Finite( in.pathDb ) && in.pathDb >= -240.0f && in.pathDb <= 0.0f && SndRoomSend_Unit( in.k ) &&
						SndRoomSend_Finite( in.send ) && in.send >= 0.0f && in.send <= SND_ROOMSEND_MAX_SEND &&
						SndRoomSend_Power( in.sourceEnergy ) && SndRoomSend_Power( in.heldRoute ) && SndRoomSend_Power( in.aperture ) &&
						SndRoomSend_Finite( in.maxPortalM2 ) && in.maxPortalM2 > 0.0f;
	if( !ranges )
	{
		return;
	}
	// g's exponent in double with 0.001 game dB for the final law's float additions, then rounded upward
	const double exponent = ( double )in.fadeDb + ( double )in.addMaxDb + ( double )in.k * ( double )in.pathDb + 0.001;
	double g = pow( 2.0, exponent / 6.0 ) * inflate;
	if( !in.unclamped && g > 1.0 )
	{
		g = 1.0;
	}
	const double sg = ( double )in.send * g;
	const double K = sg * sg * ( double )in.sourceEnergy * inflate;
	const double held = K * ( double )in.heldRoute * inflate;
	const double Q = K * 8.0 * ( double )in.aperture * inflate;
	if( !SndRoomSend_FiniteD( K ) || !SndRoomSend_FiniteD( held ) || !SndRoomSend_FiniteD( Q ) )
	{
		return;
	}
	out.reason = SND_ROOMWET_MAP;
	if( held >= floor2 )
	{
		out.upperPowerAtRange = SndRoomWet_Up( ( held > Q ) ? held : Q );
		return;		// a ringing room can be heard at any length
	}
	if( Q < floor2 )
	{
		out.rangeUnits = 0.0f;
		out.upperPowerAtRange = SndRoomWet_Up( ( held > Q ) ? held : Q );
		out.reason = SND_ROOMWET_AUDIBLE;
		return;		// no unresolved route reaches the floor
	}
	const double smax = ( double )in.maxPortalM2;
	const double dStar = 10.0 * sqrt( smax / twoPi * ( Q / floor2 - 1.0 ) ) * inflate;
	const double units = dStar / 0.0254 * inflate;
	if( !SndRoomSend_FiniteD( units ) || !( units < ( double )M ) )
	{
		out.upperPowerAtRange = SndRoomWet_Up( ( held > Q ) ? held : Q );
		return;
	}
	float range = SndRoomWet_Up( units );
	range = nextafterf( range, FLT_MAX );		// strictly above, for R3a's < range test
	if( !( range < M ) )
	{
		out.upperPowerAtRange = SndRoomWet_Up( ( held > Q ) ? held : Q );
		return;
	}
	const double perHop = ( double )range * 0.0254 / ( double )SND_ROOMWET_HOPS;
	const double tBest = smax / ( smax + twoPi * perHop * perHop );
	const double routed = Q * tBest * inflate;
	out.rangeUnits = range;
	out.upperPowerAtRange = SndRoomWet_Up( ( held > routed ) ? held : routed );
	out.reason = SND_ROOMWET_AUDIBLE;
}

static inline void SndRoomWet_CollectPortal( const float areaM2, const float* mins, const float* maxs, sndRoomPortalGeometry_t& g )
{
	bool ok = SndRoomSend_Finite( areaM2 ) && areaM2 >= 0.0f;
	for( int k = 0; k < 3; k++ )
	{
		ok = ok && SndRoomSend_Finite( mins[k] ) && SndRoomSend_Finite( maxs[k] ) && mins[k] <= maxs[k];
	}
	if( !ok )
	{
		g.unknown = true;
		return;
	}
	g.maxPortalM2 = ( areaM2 > g.maxPortalM2 ) ? areaM2 : g.maxPortalM2;
	for( int k = 0; k < 3; k++ )
	{
		g.bounds[0][k] = ( g.boundsValid && g.bounds[0][k] < mins[k] ) ? g.bounds[0][k] : mins[k];
		g.bounds[1][k] = ( g.boundsValid && g.bounds[1][k] > maxs[k] ) ? g.bounds[1][k] : maxs[k];
	}
	g.boundsValid = true;
}

static inline float SndRoomWet_MaxPortalM2( const sndRoomPortalGeometry_t& g )
{
	return g.unknown ? 0.0f : g.maxPortalM2;
}

// R-R3-40: M above the farthest corner of the portals' bounds plus nine diagonals, inflated and rounded upward
static inline float SndRoomWet_MapReach( const sndRoomPortalGeometry_t& g, const float* listener )
{
	if( g.unknown || !g.boundsValid )
	{
		return FLT_MAX;
	}
	double far2 = 0.0, diag2 = 0.0;
	for( int k = 0; k < 3; k++ )
	{
		const double a = fabs( ( double )listener[k] - g.bounds[0][k] );
		const double b = fabs( ( double )listener[k] - g.bounds[1][k] );
		const double d = ( double )g.bounds[1][k] - g.bounds[0][k];
		far2 += ( a > b ) ? a * a : b * b;
		diag2 += d * d;
	}
	const double reach = ( sqrt( far2 ) + 9.0 * sqrt( diag2 ) ) * ( 1.0 + 64.0 * ( double )FLT_EPSILON );
	if( !SndRoomSend_FiniteD( reach ) || !( reach < ( double )FLT_MAX ) )
	{
		return FLT_MAX;
	}
	const float M = nextafterf( ( float )reach, FLT_MAX );
	return ( M < FLT_MAX ) ? M : FLT_MAX;
}

// R-R3-41: a non-global channel that is not the listener's own, at or beyond its own maxDistance
static inline bool SndRoomSend_BeyondReach( const bool global, const bool listenerOwn, const float distance, const float maxDistance )
{
	return !global && !listenerOwn && distance >= maxDistance;
}

// a source cache is used only under the epoch it was made in; 0 is never an epoch
static inline bool SndRoomSend_SourceCacheValid( const unsigned int cachedEpoch, const unsigned int currentEpoch )
{
	return cachedEpoch != 0 && cachedEpoch == currentEpoch;
}

// R-R3-33: the first attachment binds the epoch; a later epoch transition asks for one new channel id
static inline bool SndRoomIdentity_Bind( unsigned int& identityEpoch, const unsigned int currentEpoch )
{
	if( identityEpoch == currentEpoch )
	{
		return false;
	}
	const bool renew = ( identityEpoch != 0 );
	identityEpoch = currentEpoch;
	return renew;
}

static inline unsigned int SndRoomEpoch_Next( const unsigned int epoch )
{
	return ( epoch == 0u || epoch == 0xffffffffu ) ? 0u : epoch + 1u;
}

static inline unsigned long long SndRoomId_Next( unsigned long long& counter )
{
	if( counter == 0xffffffffffffffffull )
	{
		return 0;
	}
	return ++counter;
}

static inline bool SndRoomCand_Add( const bool sameSerial, double& sumW2, int& count, const float sourceWetPower )
{
	if( !SndRoomSend_Finite( sourceWetPower ) || sourceWetPower < 0.0f )
	{
		return false;
	}
	const int before = sameSerial ? count : 0;
	if( before < 0 || before >= 0x7fffffff )
	{
		return false;
	}
	const double sum = ( sameSerial ? sumW2 : 0.0 ) + ( double )sourceWetPower;
	if( !SndRoomSend_FiniteD( sum ) )
	{
		return false;
	}
	count = before + 1;
	sumW2 = sum;
	return true;
}

// R-R3-49: 10 log10( sumW2 + residual ) in double, clamped to +-200 dB, cast once to the float ABI; no power, no score
static inline bool SndRoomScore_Acoustic( const double sumW2, const double matchedResidual, float& scoreDb )
{
	scoreDb = ( float ) - SND_ROOMSCORE_MAX_DB;
	const double total = sumW2 + matchedResidual;
	if( !SndRoomSend_FiniteD( sumW2 ) || !SndRoomSend_FiniteD( matchedResidual ) || sumW2 < 0.0 || matchedResidual < 0.0 ||
			!SndRoomSend_FiniteD( total ) || !( total > 0.0 ) )
	{
		return false;
	}
	double db = 10.0 * log10( total );
	db = ( db < -SND_ROOMSCORE_MAX_DB ) ? -SND_ROOMSCORE_MAX_DB : ( ( db > SND_ROOMSCORE_MAX_DB ) ? SND_ROOMSCORE_MAX_DB : db );
	scoreDb = ( float )db;
	return true;
}

// R-R3-45: the dry-audible entries (finite, strictly above -60) by preCushionDb descending, ties in their given order;
// at most 127, no heap. order receives indices into preCushionDb; the count is returned
static inline int SndRoomCushion_Order( const float* preCushionDb, const int count, int* order )
{
	return SndRoomCushion_OrderBy( preCushionDb, count, order, sndRoomCushionListOrder_t() );	// R3b3 round 2: one sort
}

// the cutoff: u = maxEmitterChannels - cushionFadeChannels in [0, 127]; -60 while the dry count is u or fewer, else the
// u-th (zero-based) dry level held to [-60, fadeLimitDb] as AdjustForCushionChannels holds its target
static inline float SndRoomCushion_Target( const float* sortedPreDb, const int dryCount, const int maxEmitterChannels,
		const int cushionFadeChannels, const float fadeLimitDb )
{
	const int u = SndRoomCushion_U( maxEmitterChannels, cushionFadeChannels );	// R3b3 round 2: the in-place cushion's rule
	return SndRoomCushion_TargetAt( ( dryCount > u ) ? sortedPreDb[u] : SND_ROOMSEND_SILENCE_DB, dryCount, u, fadeLimitDb );
}

// today's linear drift toward the target, by driftRate ( = rate * dt ) at most
static inline float SndRoomCushion_Drift( const float currentDb, const float targetDb, const float driftRate )
{
	float drifted = currentDb;
	if( drifted < targetDb )
	{
		drifted += driftRate;
		if( drifted > targetDb )
		{
			drifted = targetDb;
		}
	}
	else
	{
		drifted -= driftRate;
		if( drifted < targetDb )
		{
			drifted = targetDb;
		}
	}
	return drifted;
}

// MapVolumeFromFadeDB with its fade-over passed in (s_cushionFadeOver there)
static inline float SndRoomCushion_Map( const float volumeDb, const float fadeDb, const float fadeOverDb )
{
	if( volumeDb <= fadeDb )
	{
		return SND_ROOMSEND_SILENCE_DB;
	}
	const float fadeFrom = fadeDb + fadeOverDb;
	if( volumeDb >= fadeFrom )
	{
		return volumeDb;
	}
	const float fadeFraction = ( volumeDb - fadeDb ) / fadeOverDb;
	return SND_ROOMSEND_SILENCE_DB + ( fadeFrom - SND_ROOMSEND_SILENCE_DB ) * fadeFraction;
}

// R-R3-50: pending = a valid zone with neither a live usable destination nor a terminal failure
static inline bool SndRoomWants_Pending( const bool zoneValid, const bool liveUsable, const bool terminalFailure )
{
	return zoneValid && !liveUsable && !terminalFailure;
}

static inline bool SndRoomWants_PrevHold( const int prev, const int P, const bool prevLive, const int usableSlots, const bool pPending,
		const bool prepEnabled )
{
	return prev >= 0 && prev != P && prevLive && usableSlots >= 2 && pPending && prepEnabled;
}

// only eligible source-fed power gains FED; a residual alone stays RING
static inline bool SndRoomWants_Fed( const bool hasEligibleSource, const double sumW2 )
{
	return hasEligibleSource && SndRoomSend_FiniteD( sumW2 ) && sumW2 > 0.0;
}

static inline bool SndRoomWants_Add( const sndRoomMergeIn_t& in, const int zone, const int kind, const float score,
		sndRoomMergeWant_t* out, int& n, const int capacity )
{
	if( zone < 0 || zone >= in.numZones || n >= capacity )
	{
		return false;
	}
	for( int k = 0; k < n; k++ )
	{
		if( out[k].zone == zone )
		{
			return false;		// the first, the higher kind, stays
		}
	}
	out[n].zone = zone;
	out[n].kind = kind;
	out[n].score = score;
	n++;
	return true;
}

static inline bool SndRoomWants_Listed( const sndRoomMergeWant_t* out, const int n, const int zone )
{
	for( int k = 0; k < n; k++ )
	{
		if( out[k].zone == zone )
		{
			return true;
		}
	}
	return false;
}

static inline int SndRoomWants_Merge( const sndRoomMergeIn_t& in, sndRoomMergeWant_t* out, const int capacityIn )
{
	const int capacity = ( capacityIn < SND_ROOMMERGE_MAX_WANTS ) ? capacityIn : SND_ROOMMERGE_MAX_WANTS;		// AXR3b1S-10
	int n = 0;
	const float none = ( float ) - SND_ROOMSCORE_MAX_DB;
	SndRoomWants_Add( in, in.P, SND_ROOMMERGE_HOLD, none, out, n, capacity );
	SndRoomWants_Add( in, in.prevHold, SND_ROOMMERGE_HOLD, none, out, n, capacity );
	// FED by score descending, ties the lower zone
	while( n < capacity )
	{
		int best = -1;
		float bestScore = none;
		for( int j = 0; j < in.numFed; j++ )
		{
			const int z = in.fedZones[j];
			if( z < 0 || z >= in.numZones || SndRoomWants_Listed( out, n, z ) )
			{
				continue;
			}
			const float s = SndRoomSend_Finite( in.fedScores[j] ) ? in.fedScores[j] : none;
			if( best < 0 || s > bestScore || ( s == bestScore && z < in.fedZones[best] ) )
			{
				best = j;
				bestScore = s;
			}
		}
		if( best < 0 )
		{
			break;
		}
		SndRoomWants_Add( in, in.fedZones[best], SND_ROOMMERGE_FED, bestScore, out, n, capacity );
	}
	// the remaining live zones ascending
	while( n < capacity )
	{
		int best = -1;
		for( int j = 0; j < in.numLive; j++ )
		{
			const int z = in.liveZones[j];
			if( z >= 0 && z < in.numZones && !SndRoomWants_Listed( out, n, z ) && ( best < 0 || z < best ) )
			{
				best = z;
			}
		}
		if( best < 0 )
		{
			break;
		}
		SndRoomWants_Add( in, best, SND_ROOMMERGE_RING, none, out, n, capacity );
	}
	SndRoomWants_Add( in, in.candidate, SND_ROOMMERGE_PREPARE, none, out, n, capacity );
	for( int j = 0; j < in.numNeighbours; j++ )
	{
		SndRoomWants_Add( in, in.neighbours[j], SND_ROOMMERGE_PREPARE, none, out, n, capacity );
	}
	return n;
}

// R-R3-48: own = SlotOfZone( sourceZone ) + 1 (0 none); coupled = SlotOfZone( P ) + 1, else the fallback's while R-R3-50
// allows it and it is not the source's own room, else 15 (none); none for a source in P. Bits 0-3 own, 4-7 coupled
static inline unsigned char SndRoomSend_Slots( const int sourceZone, const int P, const int ownSlot, const int pSlot,
		const int fallbackZone, const int fallbackSlot, const bool fallbackAllowed, const int spillZone, const int spillSlot )
{
	const int own = ( ownSlot >= 0 && ownSlot < SND_ROOM_PUB_IDENTITIES ) ? ownSlot + 1 : 0;
	int coupled = 15;
	if( sourceZone != P )
	{
		if( pSlot >= 0 && pSlot < SND_ROOM_PUB_IDENTITIES )
		{
			coupled = pSlot + 1;
		}
		else if( fallbackAllowed && fallbackZone != sourceZone && fallbackSlot >= 0 && fallbackSlot < SND_ROOM_PUB_IDENTITIES )
		{
			coupled = fallbackSlot + 1;
		}
	}
	else if( spillZone >= 0 && spillZone != sourceZone && spillSlot >= 0 && spillSlot < SND_ROOM_PUB_IDENTITIES && spillSlot != ownSlot )
	{
		//puncho - NPE: a sound in P routes its unused coupled nibble to its spill neighbour's live slot
		coupled = spillSlot + 1;
	}
	return ( unsigned char )( own | ( coupled << 4 ) );
}

// R-R3-50: lastLiveP follows a live P (a silent completion included); P's terminal failure clears it
static inline int SndRoomSend_NextLastLiveP( const int lastLiveP, const int P, const bool pLive, const bool pFailed )
{
	if( pLive )
	{
		return P;
	}
	return pFailed ? -1 : lastLiveP;
}

static inline void SndRoomCap_EpochEvent( int* counts, bool& truncated, bool& stepsPending, unsigned long long* headRoomSerial )
{
	counts[0] = counts[1] = counts[2] = counts[3] = 0;
	truncated = false;
	stepsPending = true;
	if( headRoomSerial != 0 )
	{
		*headRoomSerial = 0;
	}
}

static inline void SndRoomCap_Invalidate( int* counts, bool& truncated, bool& stepsPending, unsigned long long* headRoomSerial )
{
	SndRoomCap_EpochEvent( counts, truncated, stepsPending, headRoomSerial );
	stepsPending = false;
}

static inline void SndRoomCap_Open( int* counts, bool& truncated, bool& stepsPending )
{
	if( !stepsPending )
	{
		counts[3] = 0;
		truncated = false;
	}
	counts[0] = counts[1] = counts[2] = 0;
	stepsPending = false;
}

static inline void SndRoomCap_CachePack( const sndRoomLevelCache_t& c, unsigned long long* u, int* i, float* f )
{
	u[0] = c.mapSerial;
	u[1] = c.sourceEpoch;
	u[2] = c.incarnation;
	i[0] = c.zone;
	i[1] = c.bakeKind;
	i[2] = c.earlyOffsetValid ? 1 : 0;
	i[3] = c.lateOffsetValid ? 1 : 0;
	i[4] = c.valid ? 1 : 0;
	i[5] = c.actual ? 1 : 0;
	f[0] = c.early;
	f[1] = c.late;
}

static inline void SndRoomCap_CacheUnpack( const unsigned long long* u, const int* i, const float* f, sndRoomLevelCache_t& c )
{
	c.mapSerial = ( unsigned int )u[0];
	c.sourceEpoch = ( unsigned int )u[1];
	c.incarnation = ( unsigned int )u[2];
	c.zone = i[0];
	c.bakeKind = i[1];
	c.earlyOffsetValid = i[2] != 0;
	c.lateOffsetValid = i[3] != 0;
	c.valid = i[4] != 0;
	c.actual = i[5] != 0;
	c.early = f[0];
	c.late = f[1];
}

static inline void SndRoomCap_LevelStepPack( const sndRoomLevelIn_t& in, const sndRoomLevelCache_t& before,
		const sndRoomLevelCache_t& after, sndRoomCapLevelStep_t& out )
{
	out.u[0] = in.mapSerial;
	out.u[1] = in.sourceEpoch;
	out.u[2] = in.incarnation;
	out.d[0] = in.getterSuccess ? in.early.db : 0.0;
	out.d[1] = in.getterSuccess ? in.late.db : 0.0;
	const int flags[7] = { in.zone, in.bakeKind, in.getterSuccess ? 1 : 0, in.early.silent ? 1 : 0, in.early.offsetValid ? 1 : 0,
						   in.late.silent ? 1 : 0, in.late.offsetValid ? 1 : 0
						 };
	for( int k = 0; k < 7; k++ )
	{
		out.i[k] = ( in.getterSuccess || k < 3 ) ? flags[k] : 0;
	}
	out.f[0] = in.recordEarlyDb;
	out.f[1] = in.recordLateDb;
	SndRoomCap_CachePack( before, &out.u[3], &out.i[7], &out.f[2] );
	SndRoomCap_CachePack( after, &out.u[6], &out.i[13], &out.f[4] );
}

static inline void SndRoomCap_LevelStepUnpack( const sndRoomCapLevelStep_t& rec, sndRoomLevelIn_t& in, sndRoomLevelCache_t& before,
		sndRoomLevelCache_t& after )
{
	in.mapSerial = ( unsigned int )rec.u[0];
	in.sourceEpoch = ( unsigned int )rec.u[1];
	in.incarnation = ( unsigned int )rec.u[2];
	in.early.db = rec.d[0];
	in.late.db = rec.d[1];
	in.zone = rec.i[0];
	in.bakeKind = rec.i[1];
	in.getterSuccess = rec.i[2] != 0;
	in.early.silent = rec.i[3] != 0;
	in.early.offsetValid = rec.i[4] != 0;
	in.late.silent = rec.i[5] != 0;
	in.late.offsetValid = rec.i[6] != 0;
	in.recordEarlyDb = rec.f[0];
	in.recordLateDb = rec.f[1];
	SndRoomCap_CacheUnpack( &rec.u[3], &rec.i[7], &rec.f[2], before );
	SndRoomCap_CacheUnpack( &rec.u[6], &rec.i[13], &rec.f[4], after );
}

static inline void SndRoomCap_Values( sndRoomCapPrint_t print, void* ctx, const unsigned long long* u, const int nu, const double* d,
		const int nd, const int* i, const int ni, const float* f, const int nf )
{
	for( int k = 0; k < nu; k++ )
	{
		print( ctx, " %llu", u[k] );
	}
	for( int k = 0; k < nd; k++ )
	{
		print( ctx, " %.17g %016llx", d[k], SndRoomCap_BitsD( d[k] ) );
	}
	for( int k = 0; k < ni; k++ )
	{
		print( ctx, " %d", i[k] );
	}
	for( int k = 0; k < nf; k++ )
	{
		print( ctx, " %.9g %08x", ( double )f[k], SndRoomCap_Bits( f[k] ) );
	}
	print( ctx, "\n" );
}

static inline void SndRoomCap_Emit( const sndRoomCapView_t& v, const sndRoomLevelCache_t* levels, const int numLevels,
									sndRoomCapPrint_t print, void* ctx )
{
	const sndRoomCapHead_t& h = *v.head;
	print( ctx, "roomsends %d begin candidates %d zones %d publications %d lsteps %d levels %d", SND_ROOMCAP_SCHEMA,
		   v.numCandidates, v.numZones, v.numPublications, v.numLevelSteps, numLevels );
	print( ctx, "\n" );
	print( ctx, "rs head" );
	SndRoomCap_Values( print, ctx, h.u, RSH_U_COUNT, 0, 0, h.i, RSH_I_COUNT, h.f, RSH_F_COUNT );
	for( int k = 0; k < v.numCandidates; k++ )
	{
		const sndRoomCapCand_t& c = v.candidates[k];
		print( ctx, "rs cand %d", k );
		SndRoomCap_Values( print, ctx, c.u, RSC_U_COUNT, 0, 0, c.i, RSC_I_COUNT, c.f, RSC_F_COUNT );
	}
	for( int k = 0; k < v.numZones; k++ )
	{
		const sndRoomCapZone_t& z = v.zones[k];
		print( ctx, "rs zone %d", k );
		SndRoomCap_Values( print, ctx, z.u, RSZ_U_COUNT, z.d, RSZ_D_COUNT, z.i, RSZ_I_COUNT, z.f, RSZ_F_COUNT );
	}
	for( int k = 0; k < v.numPublications; k++ )
	{
		const sndRoomCapPub_t& p = v.publications[k];
		print( ctx, "rs pub %d", k );
		SndRoomCap_Values( print, ctx, p.u, RSP_U_COUNT, 0, 0, p.i, RSP_I_COUNT, p.f, RSP_F_COUNT );
		for( int r = 0; r < SND_ROOMCAP_PUB_ROOMS; r++ )
		{
			print( ctx, "rs room %d %d", k, r );
			SndRoomCap_Values( print, ctx, p.rooms[r].u, RSR_U_COUNT, 0, 0, p.rooms[r].i, RSR_I_COUNT, p.rooms[r].f, RSR_F_COUNT );
		}
		const int commands = p.i[RSP_I_NUM_COMMANDS];
		for( int c = 0; c < commands && c < SND_ROOMCAP_PUB_COMMANDS; c++ )
		{
			print( ctx, "rs cmd %d %d", k, c );
			SndRoomCap_Values( print, ctx, 0, 0, 0, 0, p.commands[c].i, RSM_I_COUNT, p.commands[c].f, RSM_F_COUNT );
		}
		const int wants = p.i[RSP_I_NUM_WANTS];
		for( int w = 0; w < wants && w < SND_ROOMCAP_PUB_WANTS; w++ )
		{
			print( ctx, "rs want %d %d", k, w );
			SndRoomCap_Values( print, ctx, 0, 0, 0, 0, p.wants[w].i, RSW_I_COUNT, p.wants[w].f, RSW_F_COUNT );
		}
	}
	for( int k = 0; k < v.numLevelSteps; k++ )
	{
		const sndRoomCapLevelStep_t& s = v.levelSteps[k];
		print( ctx, "rs lstep %d", k );
		SndRoomCap_Values( print, ctx, s.u, 9, s.d, 2, s.i, 19, s.f, 6 );
	}
	for( int z = 0; z < numLevels; z++ )
	{
		const sndRoomLevelCache_t& l = levels[z];
		const unsigned long long u[2] = { l.mapSerial, l.sourceEpoch };
		const int i[8] = { l.zone, l.bakeKind, ( int )l.incarnation, l.valid ? 1 : 0, l.actual ? 1 : 0, l.earlyOffsetValid ? 1 : 0,
						   l.lateOffsetValid ? 1 : 0, z
						 };
		const float f[2] = { l.early, l.late };
		print( ctx, "rs level %d", z );
		SndRoomCap_Values( print, ctx, u, 2, 0, 0, i, 8, f, 2 );
	}
	print( ctx, "roomsends %d end serial %llu", SND_ROOMCAP_SCHEMA, h.u[RSH_U_ROOM_SERIAL] );
	print( ctx, "\n" );
}

/*
===============================================================================

	//puncho - DL5a (R-DL-8, R-DL-9; WP-DL revision 4): the energy law's room sends, plain, beside the stock law's;
	s_distanceLaw 0 calls none of them. Amplitudes. G = L( fade ), the source with its fades; clamp, the record's policy
	(unclamped, else at most 1); s the room input gain (R2's, applied once downstream); Iz, Rzp and Ip the source IR's,
	its route's (1 in P) and P's IR powers. The own room (the source's zone is P): tap = clamp( G L( add ) ) at every
	distance, past E too; a foreign room: that times T( d ), each source's before its zone's sum. The window is that
	factor, held and glided across a doorway. Coupled, on a valid foreign path to a distinct P only: c clamp( G L( add )
	xC ) T( p ) q, q = 1 in the estimate, else clamp01( L( post - pre ) ), the cushion's own cut. W = s tap sqrt( Iz
	Rzp ), C = s coupled sqrt( Ip ), key = B( sqrt( D^2 + W^2 + C^2 ) ), D the playable pre-cushion dry (exactly 0
	at or below -60 or past E). No dry-floor gate, no division by a window. TOOLS/conv/dltest's "room" runs each
	//puncho - DL5b r2 (DR-616, AXDL5B-2): the key is the power sum the listener receives (DL5a's was max( D, sqrt( W^2
	+ C^2 ) )), and each tap enters W and C through the mixer's gain contract, DR-489's cap (SndRoomLaw_CleanTap)

===============================================================================
*/
#define SND_ROOMLAW_CARRYING		1		// sndRoomWindow_t::flags: a doorway's glide goes on
//puncho - DL5a r2 (AXDL5A-1): SEEDED, this estimate held a published window (a carry's first update); NOTED, H1
// published this estimate's window with the voice it admitted
#define SND_ROOMLAW_SEEDED			2
#define SND_ROOMLAW_NOTED			4
#define SND_ROOMPUB_SLOT_NONE		15		// snd_voice.h's SND_VOICE_SLOT_NONE (asserted equal in MX_SoundHardware.cpp)

static inline float SndRoomLaw_Clamp( const float x, const bool unclamped )
{
	return ( unclamped || x < 1.0f ) ? x : 1.0f;
}

//puncho - DL5b r2 (AXDL5B-2): the mixer's gain contract on a room send, DR-489's: snd_voice.h's SndRoom_CleanGain (not
// finite 0, else held to +-16), which the voice applies to its own and its coupled room send. The law's estimate puts
// each completed tap through it before s and the IR or route, so its key and zone power are what the mixer plays.
// SND_ROOMLAW_TAP_MAX is SND_ROOM_GAIN_MAX (asserted equal in snd_world.cpp). Fixture: admit.cap.*
#define SND_ROOMLAW_TAP_MAX			16.0f
static inline float SndRoomLaw_CleanTap( const float g )
{
	return !SndRoomSend_Finite( g ) ? 0.0f : ( ( g > SND_ROOMLAW_TAP_MAX ) ? SND_ROOMLAW_TAP_MAX : ( ( g < -SND_ROOMLAW_TAP_MAX ) ?
			-SND_ROOMLAW_TAP_MAX : g ) );
}

//puncho start - CR45 (CR4, CR5; DR-790 to DR-794): the doorway's share and the fall inside a room, plain.
// A room's absorption A = 0.544 l^3 / T, m^2 (its record's mean free path l and mid decay T; Eyring's exponent 0.0403 l / T
// on a cube's 13.5 l^2). The share's own part s = sqrt( S / ( S + A ) ), S the area of the opening its route leaves by,
// held to SND_ROOMCOUPLE_FLOOR .. SND_ROOMCOUPLE_CEILING (DR-794); the near part n = 0.5 S / ( S + 2 pi r^2 ), r the sound's
// metres to that opening (R7); the coupled share c = min( 1, m sqrt( s^2 F^2 + n ) ), F the sound room's fall at its exit,
// none on n (R5). Barron's fall F( r, T ) = exp( -0.02 f r / T ) is kept as dB, 20 log10 F = -0.1737 f r / T, held at -12
// (R3's place hold), and 0 dB is unity: a zeroed record never silences (R1). R9: l, T or S not above 0 or not finite gives
// the fixed share and F 1 (A and s 0 here, the callers' "none"). Fixtures: CR/test/cr45fix
#define SND_ROOMCOUPLE_FLOOR		0.125f			// DR-794: -12 dB against the fixed half (the inflated mean free paths)
#define SND_ROOMCOUPLE_CEILING		0.707f			// DR-794: k at most 0.5, +3 dB (an extra room charged its group's exit)
#define SND_ROOMFALL_FLOOR_DB		( -12.0f )		// F at least 0.2512
#define SND_ROOMFALL_DB_PER_RT		( -0.173717793f )	// 20 log10( exp( -0.02 ) ): dB a metre over a second of decay
#define SND_ROOMFALL_DB_TO_LN		0.115129255f	// ln( 10 ) / 20

// A, m^2; 0 (none) when l or T is not above 0 or not finite
static inline float SndRoomCouple_Absorb( const float l, const float T )
{
	if( !SndRoomSend_Finite( l ) || !SndRoomSend_Finite( T ) || !( l > 0.0f ) || !( T > 0.0f ) )
	{
		return 0.0f;
	}
	const float A = 0.544f * l * l * l / T;
	return ( SndRoomSend_Finite( A ) && A > 0.0f ) ? A : 0.0f;
}

// s, held to the floor and the ceiling; 0 (none) when S or A is not above 0 or not finite
static inline float SndRoomCouple_Own( const float S, const float A )
{
	if( !SndRoomSend_Finite( S ) || !SndRoomSend_Finite( A ) || !( S > 0.0f ) || !( A > 0.0f ) )
	{
		return 0.0f;
	}
	const float s = sqrtf( S / ( S + A ) );
	return ( s < SND_ROOMCOUPLE_FLOOR ) ? SND_ROOMCOUPLE_FLOOR : ( ( s > SND_ROOMCOUPLE_CEILING ) ? SND_ROOMCOUPLE_CEILING : s );
}

// n from the sound's squared metres to the opening; 0 when S is not above 0 or r2 not a finite square
//puncho - CR45 r1 (F4, AXCR45B-N-6): and 0 when the denominator is not finite (a square past float's range)
static inline float SndRoomCouple_Near( const float S, const float r2 )
{
	if( !SndRoomSend_Finite( S ) || !SndRoomSend_Finite( r2 ) || !( S > 0.0f ) || !( r2 >= 0.0f ) )
	{
		return 0.0f;
	}
	const float den = S + 6.28318531f * r2;
	return ( SndRoomSend_Finite( den ) && den > 0.0f ) ? 0.5f * S / den : 0.0f;
}

// c = min( 1, m sqrt( s^2 F^2 + n ) ), F the gain of the sound room's fall; 0 when s or m is not above 0 or not finite
//puncho - CR45 r1 (F4, AXCR45B-N-6): a fall not finite or not above 0 counts 1, an n not finite or below 0 counts 0, and a c not
// finite is 0, so no NaN turns into 1
static inline float SndRoomCouple_Share( const float s, const float fallIn, const float nIn, const float m )
{
	if( !SndRoomSend_Finite( s ) || !SndRoomSend_Finite( m ) || !( s > 0.0f ) || !( m > 0.0f ) )
	{
		return 0.0f;
	}
	const float fall = ( SndRoomSend_Finite( fallIn ) && fallIn > 0.0f ) ? fallIn : 1.0f;
	const float n = ( SndRoomSend_Finite( nIn ) && nIn >= 0.0f ) ? nIn : 0.0f;
	const float c = m * sqrtf( s * s * fall * fall + n );
	return !SndRoomSend_Finite( c ) ? 0.0f : ( ( c < 1.0f ) ? c : 1.0f );
}

// Barron's fall at r metres in a room of 1 / T invT, at scale f, dB; 0 (unity) when any is not above 0 or not finite. The
// exponent is held at the floor before any exponential is taken (R9)
static inline float SndRoomFall_Db( const float rM, const float invT, const float f )
{
	if( !SndRoomSend_Finite( rM ) || !SndRoomSend_Finite( invT ) || !SndRoomSend_Finite( f ) || !( rM > 0.0f ) || !( invT > 0.0f ) || !( f > 0.0f ) )
	{
		return 0.0f;
	}
	const float db = SND_ROOMFALL_DB_PER_RT * f * rM * invT;
	return ( db > SND_ROOMFALL_FLOOR_DB ) ? db : SND_ROOMFALL_FLOOR_DB;		// an overflow's -inf held too
}

// a fall's gain (R1): exp only below 0 and finite, by a branch; 0 and a value not a number are exactly 1 and never multiply
static inline float SndRoomFall_Gain( const float db )
{
	return ( db < 0.0f && SndRoomSend_Finite( db ) ) ? expf( db * SND_ROOMFALL_DB_TO_LN ) : 1.0f;
}

//puncho start - CR45 r1 (F3; AXCR45B-O-1, -C-3, -N-1, -N-2): no transcendental call while a value rests. A gain memo keeps the dB it
// was last asked for and its linear cut, 1 - 10^( dB / 20 ): an exp only when the dB moves. Zeroed it is 0 dB, cut 0 (unity), so a
// new channel's memo is right as it stands. A log memo keeps the gain last asked for and its dB: a log only when the gain moves
struct sndRoomGainMemo_t
{
	float			db;
	float			cut;
};
struct sndRoomLogMemo_t
{
	float			gain;				// 0: none asked yet (a gain is asked only above 0)
	float			db;
};
static inline float SndRoomGain_Cut( sndRoomGainMemo_t& m, const float db )
{
	if( !( db == m.db ) )
	{
		m.db = db;
		m.cut = 1.0f - SndRoomFall_Gain( db );		// a dB not finite or at least 0: cut 0
	}
	return m.cut;
}
static inline float SndRoomGain_Db( sndRoomLogMemo_t& m, const float gain )
{
	if( !( gain == m.gain ) )
	{
		m.gain = gain;
		m.db = ( gain > 0.0f && SndRoomSend_Finite( gain ) ) ? 20.0f * log10f( gain ) : SND_ROOMFALL_FLOOR_DB;
	}
	return m.db;
}

// F3 (AXCR45B-O-2): n is skipped where it cannot move c by 0.05 dB: the sound is at least max( r - R, 0 ) from the winding (r to the
// exit's point, R the winding's farthest point from it), so n is at most 0.5 S / ( S + 2 pi that^2 ); under 1 % of s^2 F^2, c moves
// by under 0.043 dB. True: n is needed
static inline bool SndRoomCouple_NearCounts( const float S, const float rUnits, const float radiusUnits, const float unitsToM, const float s,
		const float fall )
{
	const float gap = ( rUnits > radiusUnits ) ? ( rUnits - radiusUnits ) * unitsToM : 0.0f;
	return SndRoomCouple_Near( S, gap * gap ) >= 0.01f * s * s * fall * fall;
}

// F1 (AXCR45B-O-3, -C-1, -N-4): the exit a channel reads. FRESH: made by the last preparation for this P since the last cut, arm or
// update with both switches off (from). LAST: made since then, for another P or by an earlier preparation. Else the room's smallest
// exit, or none. An exit from before from is never read
static inline int SndRoomExit_Kind( const unsigned int serial, const unsigned int prepSerial, const unsigned int from, const int exitP,
									const int P, const bool hasSmallest )
{
	const bool current = serial != 0 && serial >= from;
	if( current && serial == prepSerial && P >= 0 && exitP == P )
	{
		return 0;		// SND_ROOMEXIT_FRESH (snd_reverb.h)
	}
	if( current )
	{
		return 1;		// SND_ROOMEXIT_LAST
	}
	return hasSmallest ? 2 : 3;		// SND_ROOMEXIT_SMALLEST, SND_ROOMEXIT_FIXED
}

// F1: an exit's point gives r only when the exit was made for this P (its point is on this P's route); else the straight distance
static inline bool SndRoomExit_PointGivesR( const int kind, const int exitP, const int P )
{
	return ( kind == 0 || kind == 1 ) && P >= 0 && exitP == P;
}

// F1, F2 (AXCR45B-C-2, -N-5): a channel's glides are forgotten at a cut, the arm, its first step, a gap in its steps (a menu stay is
// forgotten by the world), a new epoch (s_restart, a lost device) or a new zone of its sound
static inline bool SndRoomGlide_Snap( const bool cut, const unsigned int lastSerial, const unsigned int serial, const unsigned int lastEpoch,
									  const unsigned int epoch, const int lastZone, const int zone )
{
	return cut || lastSerial == 0 || lastSerial + 1u != serial || lastEpoch != epoch || lastZone != zone;
}

// F1: what a glide does with this update's value. A FRESH value steps it (and seeds it when it holds none). Any other never seeds or
// moves it: a glide holding a value holds it; with none the value plays for this update alone, and the next FRESH one seeds it
enum { SND_ROOMGLIDE_STEP = 0, SND_ROOMGLIDE_HOLD = 1, SND_ROOMGLIDE_PLAY = 2 };
static inline int SndRoomGlide_Action( const bool holds, const bool fresh )
{
	return fresh ? SND_ROOMGLIDE_STEP : ( holds ? SND_ROOMGLIDE_HOLD : SND_ROOMGLIDE_PLAY );
}
//puncho end
//puncho end

static inline bool SndRoomLaw_InputValid( const sndRoomLawIn_t& law )
{
	//puncho - CR45 (R1): and the two falls, finite and at most 0 (0, a zeroed record's, is unity)
	//puncho - CR45 r1 (F3): as cuts, finite, at least 0 (0 unity) and under 1 (a fall never silences)
	return SndRoomSend_Unit( law.window ) && SndRoomSend_Unit( law.taperP ) && SndRoomSend_Finite( law.coupledExcessDb ) &&
		   law.coupledExcessDb <= 0.0f && SndRoomSend_Finite( law.fallCut ) && law.fallCut >= 0.0f && law.fallCut < 1.0f &&
		   SndRoomSend_Finite( law.coupledFallCut ) && law.coupledFallCut >= 0.0f && law.coupledFallCut < 1.0f;
}

// R-DL-9: SndRoomSend_BeyondReach split under the law. The dry and the radial foreign window end at d >= E, the coupled
// path at p >= E or with no valid path, the own room never; a global or the listener's own (bypass) has no distance and
// no coupled send. A distance or reach not a number is beyond
struct sndRoomLawReach_t
{
	bool			dry, own, foreign, coupled;
};
static inline void SndRoomLaw_Beyond( const bool bypass, const double dM, const double pM, const bool pathValid, const double reachM,
									  sndRoomLawReach_t& out )
{
	const bool inD = SndRoomSend_FiniteD( dM ) && dM >= 0.0 && dM < reachM;
	const bool inP = pathValid && SndRoomSend_FiniteD( pM ) && pM >= 0.0 && pM < reachM;
	out.dry = !bypass && !inD;
	out.own = false;
	out.foreign = !bypass && !inD;
	out.coupled = bypass || !inP;
}

// R-DL-8: a source's window target: 0 with no room (unknown membership), 1 in P at every distance (or bypass, the
// listener's own), else T( d ), 0 past the radial test. Fixture: room.own.*, room.unknown.*
static inline float SndRoomLaw_Target( const bool zoneKnown, const bool own, const bool bypass, const bool beyondForeign,
									   const float taperD )
{
	if( !zoneKnown )
	{
		return 0.0f;
	}
	return ( own || bypass ) ? 1.0f : ( beyondForeign ? 0.0f : taperD );
}

//puncho - DL5a r2 (AXDL5A-2, AXDL4R-4): xC is the channel's physical path excess (pathExcessDB: doors and loss at E6's
// step, never held at the dry's floor nor seeded at its re-entry), for the estimate and the evaluation alike. It is
// observed only on a positional channel under the law whose dry is not cut (a valid path short of E); a cut, no path,
// the stock law or a bypass leaves it unobserved (invalid: no coupled send), and the next observation seeds it at its
// target, never a glide up from a cut's -120 or a stale history
static inline bool SndRoomLaw_PathObserved( const bool energyBody, const bool dryCut )
{
	return energyBody && !dryCut;
}

//puncho - DL5a r2 (AXDL5A-3): the coupled path is the dry's route, so it is sent only when that route was resolved from
// the verified source area (the room lookup's) or the channel is not occluded (the straight line; the dry's area block
// not run, SND_ROOMLAW_AREA_STRAIGHT, is the same). The dry's fallback from another area (the last valid one, from
// solid) keeps its dry and sends no coupled
#define SND_ROOMLAW_AREA_STRAIGHT	( -2 )
static inline bool SndRoomLaw_PathFrom( const bool occluded, const int dryArea, const int sourceArea )
{
	return !occluded || dryArea == SND_ROOMLAW_AREA_STRAIGHT || ( dryArea >= 0 && dryArea == sourceArea );
}

//puncho - DL5a r3 (AXDL5AR-1): where this update's coupled path comes from, the dry kept in every case. DRY: the dry's
// route, which SndRoomLaw_PathFrom verified. RESOLVE: the dry fell back to another area (the last valid one, from solid)
// while the room lookup verified a foreign room's area: the channel's own pick among the routes out of that area on the
// listener's flood (idSoundOcclusion::PickFrom), its miss no path (no coupled send). NONE: neither (an own or unknown
// room, no verified area): nothing observed. Fixture: room.path.*
#define SND_ROOMLAW_PATH_NONE		0
#define SND_ROOMLAW_PATH_DRY		1
#define SND_ROOMLAW_PATH_RESOLVE	2
static inline int SndRoomLaw_PathSource( const bool occluded, const int dryArea, const int sourceArea, const bool foreign )
{
	if( SndRoomLaw_PathFrom( occluded, dryArea, sourceArea ) )
	{
		return SND_ROOMLAW_PATH_DRY;
	}
	return ( foreign && sourceArea >= 0 ) ? SND_ROOMLAW_PATH_RESOLVE : SND_ROOMLAW_PATH_NONE;
}

//puncho - DL5a r3 (AXDL5AR-2): the physical excess advances only from a verified observation (a path from its source
// that SndRoomLaw_PathObserved accepts), and glides from its last value only when that one was observed at the serial
// before, in this epoch, from the same endpoint (the area the path left). The first observation, one after a gap (an
// update it missed: a skipped emitter, a gate, the stock law, a cut path, the room path not armed) or one from another
// endpoint seeds it at its own target: the caller invalidates the excess when this returns false, then steps it if
// observed. seen takes this update's observation (serial 0: none). Fixture: room.path.*
static inline bool SndRoomLaw_PathNext( sndRoomPathSeen_t& seen, const bool observed, const unsigned int serial,
										const unsigned int epoch, const int endpoint )
{
	const bool next = observed && serial != 0 && epoch != 0 && seen.serial != 0 && seen.serial + 1u == serial &&
					  seen.epoch == epoch && seen.area == endpoint;
	seen.serial = observed ? serial : 0;
	seen.epoch = observed ? epoch : 0;
	seen.area = observed ? endpoint : -1;
	return next;
}

static inline float SndRoomLaw_Toward( const float value, const float target, const float step )
{
	if( !( fabsf( target - value ) > step ) )
	{
		return target;		// a step not a number lands too
	}
	return ( value < target ) ? value + step : value - step;
}

// R-DL-8: a source's window at its estimate, target 1 in P and T( d ) outside.
//puncho - DL5a r2 (AXDL5A-1, AXDL5A-4, AXDL5A-9): advanced once a serial on the channel's own window, a voice or none
// (a virtual source glides too). live: no listener cut and no arm this update; published: the voice the channel holds
// was routed by the last publication under this window's stamp (its own send in a slot: SndRoomOwnPub_Matches). From
// the estimate of the serial before, the same zone (the full index) and epoch, a role changed since (a doorway, either
// way) to a target that differs holds the window for this update, the departing route's unity with it: a carry's own
// (a crossing back mid-glide, voice or none), else only one H1 published (noted) and the mixer routed. A carry then
// glides from where it is by step ( dtMs / glideMs ) toward the target and ends on it. Anything else takes the target
// at once. Fixture: room.carry.*
static inline float SndRoomLaw_Window( sndRoomWindow_t& w, const bool own, const float target, const int zone, const unsigned int epoch,
									   const unsigned int serial, const bool live, const bool published, const float step )
{
	const bool next = live && epoch != 0 && w.epoch == epoch && serial != 0 && w.serial + 1u == serial && zone >= 0 &&
					  w.zone == zone && SndRoomSend_Unit( w.value );
	const bool carrying = next && ( w.flags & SND_ROOMLAW_CARRYING ) != 0;
	const bool crossed = next && ( w.own != 0 ) != own && w.value != target;
	float window = target;
	unsigned char flags = 0;
	if( crossed && ( carrying || ( published && ( w.flags & SND_ROOMLAW_NOTED ) != 0 ) ) )
	{
		window = w.value;
		flags = ( unsigned char )( SND_ROOMLAW_CARRYING | ( carrying ? 0 : SND_ROOMLAW_SEEDED ) );
	}
	else if( carrying )
	{
		window = SndRoomLaw_Toward( w.value, target, step );
		flags = ( window != target ) ? SND_ROOMLAW_CARRYING : 0;
	}
	w.value = window;
	w.epoch = epoch;
	w.serial = serial;
	w.zone = zone;
	w.own = own ? 1 : 0;
	w.flags = flags;
	return window;
}

// Listener-own doorway swap carry: starts the new own-room window at the prior room's spill share and glides to target.
static inline float SndRoomLaw_WindowSwap( sndRoomWindow_t& w, const float startVal, const float target, const int zone,
										   const unsigned int epoch, const unsigned int serial )
{
	const float window = SndRoomSend_Unit( startVal ) ? startVal : target;
	w.value = window;
	w.epoch = epoch;
	w.serial = serial;
	w.zone = zone;
	w.own = 1;
	w.flags = ( window != target ) ? ( unsigned char )( SND_ROOMLAW_CARRYING | SND_ROOMLAW_SEEDED ) : 0;
	return window;
}

//puncho - DL5a r2 (AXDL5A-1): H1 published this estimate's window with the voice it admitted (SetRoomSends), under the
// record's zone, epoch and serial; only that may seed the next serial's carry
static inline void SndRoomLaw_Note( sndRoomWindow_t& w, const int zone, const unsigned int epoch, const unsigned int serial )
{
	if( serial != 0 && w.serial == serial && w.epoch == epoch && w.zone == zone )
	{
		w.flags = ( unsigned char )( w.flags | SND_ROOMLAW_NOTED );
	}
}

//puncho - DL5a r2 (AXDL5A-4): what one publication's routing of a room-path voice leaves for its channel's next estimate:
// routed only with this epoch's and serial's stamp, a playing command, a source zone and an own slot after the tick
static inline void SndRoomOwnPub_Write( sndRoomOwnPub_t& p, const bool stampCurrent, const bool playing, const int sourceZone,
										const unsigned char sendSlots, const unsigned int epoch, const unsigned int serial,
										const unsigned int generation )
{
	const bool routed = stampCurrent && playing && sourceZone >= 0 && ( sendSlots & 15 ) != SND_ROOMPUB_SLOT_NONE;
	p.epoch = routed ? epoch : 0;
	p.serial = routed ? serial : 0;
	p.generation = routed ? generation : 0;
	p.zone = routed ? sourceZone : -1;
}

static inline bool SndRoomOwnPub_Matches( const sndRoomOwnPub_t& p, const int zone, const unsigned int epoch, const unsigned int serial )
{
	return serial != 0 && epoch != 0 && zone >= 0 && p.serial == serial && p.epoch == epoch && p.zone == zone;
}

// R-DL-8, R-DL-9: the estimate under the law, before admission (add 0, q 1). Fixture: room.own.*, room.foreign.*
//puncho - DL5b (R-DL-10, AXDL5A-10): D is the playable pre-cushion dry, H1's own DryTarget with its clamp and the world's
// add (0): exactly 0 at or below -60, past E or not valid, so a clamped +12 dB dry keys at 1 (what H1 plays), under an
// unclamped +6 dB one at 2. The key is that receiver gain, keyGain = max( D, sqrt( W^2 + C^2 ) ), keyDb its B; a channel
// with no valid wet (an invalid input, a global) keys at D alone. Fixture: admit.key.*
//puncho - DL5b r2 (DR-616, AXDL5B-2, AXDL5B-3): keyGain = sqrt( D^2 + W^2 + C^2 ), the power the listener receives (in
// double, cast once: a lone dry or wet keys at itself exactly), each tap (G window; c level T( p )) through
// SndRoomLaw_CleanTap before s and the IR or route. A failed dry conversion (L( pre ) not finite: a +768 dB clamped
// shader) is an invalid estimate before any wet: key 0 (-999 dB), no power. Fixture: admit.power.*, .cap.*, .overflow.*
static inline void SndRoomLaw_Estimate( const sndRoomSendIn_t& in, const sndRoomLawIn_t& law, sndRoomSendEstimate_t& est,
										float* coupledWetPower = NULL )
{
	if( coupledWetPower != NULL )
	{
		*coupledWetPower = 0.0f;
	}
	SndRoomSend_ResetEstimate( in.preCushionDb, est );
	float D = 0.0f;
	if( !SndRoomSend_DryTarget( in.preCushionDb, 0.0f, in.beyondReach, in.unclamped, D ) )
	{
		est.keyDb = SND_ROOMSEND_NONE_DB;	//puncho - DL5b r2 (AXDL5B-3): the reset's keyGain 0, no power, not valid
		return;
	}
	est.keyGain = D;
	est.keyDb = SndRoomSend_B( D );
	if( !SndRoomSend_InputValid( in ) || !SndRoomLaw_InputValid( law ) )
	{
		return;		// the dry key stays (-999 at 0), nothing wet
	}
	if( in.global )
	{
		est.valid = true;
		return;
	}
	const float g = SndRoomLaw_Clamp( SndRoomSend_L( in.fadeDb ), in.unclamped );
	const float root = sqrtf( in.irSource * in.routeEnergy );
	//puncho - DL5b r2 (AXDL5B-2): each completed tap through the mixer's contract before s and the IR or route
	//puncho - CR45 (R1): each tap's fall by a branch, so 0 dB is today's product bit for bit
	//puncho - CR45 r1 (F3): the cut, 0 unity, by the same branch: no exponential
	const float tapW = ( law.fallCut > 0.0f ) ? g * law.window * ( 1.0f - law.fallCut ) : g * law.window;
	const float W = in.send * SndRoomLaw_CleanTap( tapW ) * root;
	float C = 0.0f;
	bool ok = SndRoomSend_Finite( D ) && SndRoomSend_Finite( g ) && SndRoomSend_Finite( root ) && SndRoomSend_Finite( W );
	if( ok && ( !in.sameRoom || law.spillZonePlus1 > 0 ) && law.taperP > 0.0f )
	{
		const float level = SndRoomLaw_Clamp( SndRoomSend_L( in.fadeDb + law.coupledExcessDb ), in.unclamped );
		const float tapC = in.coupled * level * law.taperP;
		C = in.send * SndRoomLaw_CleanTap( ( law.coupledFallCut > 0.0f ) ? tapC * ( 1.0f - law.coupledFallCut ) : tapC ) *
			sqrtf( in.irListener );
		ok = SndRoomSend_Finite( level ) && SndRoomSend_Finite( C );
	}
	const float sum = W * W + C * C;
	const float wet = sqrtf( sum );
	//puncho - DL5b r2 (DR-616): the power sum, not the larger of the dry and the wet
	const float gain = ( float )sqrt( ( double )D * ( double )D + ( double )W * ( double )W + ( double )C * ( double )C );
	const float key = SndRoomSend_B( gain );
	if( !ok || !SndRoomSend_Finite( sum ) || !SndRoomSend_Finite( wet ) || !SndRoomSend_Finite( gain ) || !SndRoomSend_Finite( key ) )
	{
		return;
	}
	est.keyDb = key;
	est.keyGain = gain;
	est.w = 0.0f;		// the stock law's weight; none here
	est.sourceWetPower = W * W;
	if( coupledWetPower != NULL )
	{
		*coupledWetPower = C * C;
	}
	est.valid = true;
}

// R-DL-8, R-DL-9: H1's evaluation under the law, from the frozen estimate and window; the sends exclude s. Fixture:
// room.own.*, room.coupled.*
static inline void SndRoomLaw_Evaluate( const sndRoomSendIn_t& in, const sndRoomLawIn_t& law, const sndRoomSendEstimate_t& est,
										const float postCushionDb, const float volumeAdd, sndRoomSendOut_t& out )
{
	SndRoomSend_ResetOut( in.preCushionDb, out );
	const bool estOk = est.valid && SndRoomSend_Finite( est.keyDb ) && SndRoomSend_Power( est.sourceWetPower ) &&
					   SndRoomSend_Unit( est.w );
	if( !SndRoomSend_DryTarget( postCushionDb, volumeAdd, in.beyondReach, in.unclamped, out.dryGain ) )
	{
		return;
	}
	out.publishValid = true;
	if( !estOk || in.global || !SndRoomSend_InputValid( in ) || !SndRoomLaw_InputValid( law ) )
	{
		return;
	}
	const float gDb = in.fadeDb + volumeAdd;
	const float g = SndRoomLaw_Clamp( SndRoomSend_L( gDb ), in.unclamped );
	const float cutDb = postCushionDb - in.preCushionDb;
	const float cutRaw = SndRoomSend_L( cutDb );
	const float cut = ( cutRaw < 1.0f ) ? cutRaw : 1.0f;
	//puncho - CR45 (R1): each tap's fall by a branch, so 0 dB is today's product bit for bit
	//puncho - CR45 r1 (F3): the cut by the same branch; apply cushion cut symmetrically to own & coupled sends
	const float source = ( ( law.fallCut > 0.0f ) ? g * law.window * ( 1.0f - law.fallCut ) : g * law.window ) * cut;
	bool ok = SndRoomSend_Finite( gDb ) && SndRoomSend_Finite( g ) && SndRoomSend_Finite( cutDb ) && SndRoomSend_Finite( cut ) &&
			  SndRoomSend_Finite( source );
	float coupled = 0.0f;
	if( ok && ( !in.sameRoom || law.spillZonePlus1 > 0 ) && law.taperP > 0.0f )
	{
		const float cDb = gDb + law.coupledExcessDb;
		const float level = SndRoomLaw_Clamp( SndRoomSend_L( cDb ), in.unclamped );
		// q: 1 where the cushion did nothing ( L( 0 ) = 1 ), else its own cut
		const float tapC = in.coupled * level * law.taperP * cut;
		coupled = ( law.coupledFallCut > 0.0f ) ? tapC * ( 1.0f - law.coupledFallCut ) : tapC;
		ok = SndRoomSend_Finite( cDb ) && SndRoomSend_Finite( level ) && SndRoomSend_Finite( coupled );
	}
	if( !ok )
	{
		return;		// an overflow: the reset dry key, nothing wet; the dry stays
	}
	out.keyDb = est.keyDb;
	out.w = est.w;
	out.sourceWetPower = est.sourceWetPower;
	out.sourceSend = source;
	out.coupledSend = coupled;
}

// R-R3-48, R-DL-9: a room-path command routes only with this epoch's and serial's stamp; a skipped commit's (0), an old
// one or no rooms is stale, in the ordinary and the fence publications alike
static inline bool SndRoomPub_StampCurrent( const bool roomsOn, const unsigned int epoch, const unsigned int serial,
		const unsigned int epochNow, const unsigned int serialNow )
{
	return roomsOn && epoch != 0 && epoch == epochNow && serial != 0 && serial == serialNow;
}

// R-R3-48, R-DL-9: one room-path voice's routing from the post-tick map, its dry never touched: the own send to the
// source zone's LIVE slot (ownSlot, -1 none: a recycled slot names another zone), the coupled one to P's (a slot gone
// LIVE in this tick too) or the pending fallback's unless that is the source's room (SndRoomSend_Slots); a send with no
// slot is 0 and SND_ROOMPUB_SLOT_NONE. A stale stamp or no source zone (unknown membership) routes nothing
struct sndRoomPubVoice_t
{
	float			sendGain, coupledGain;
	unsigned char	sendSlots, tap, pad[2];
};
static inline void SndRoomPub_Voice( const bool stampCurrent, const int sourceZone, const int P, const int ownSlot, const int pSlot,
									 const int fallbackZone, const int fallbackSlot, const bool fallbackAllowed, const float cmdSend,
									 const float cmdCoupled, sndRoomPubVoice_t& out, const int spillZone = -1, const int spillSlot = -1 )
{
	out.sendSlots = ( unsigned char )( ( SND_ROOMPUB_SLOT_NONE << 4 ) | SND_ROOMPUB_SLOT_NONE );
	out.sendGain = 0.0f;
	out.coupledGain = 0.0f;
	out.tap = 1;
	out.pad[0] = out.pad[1] = 0;
	if( !stampCurrent || sourceZone < 0 )
	{
		return;
	}
	const unsigned char slots = SndRoomSend_Slots( sourceZone, P, ownSlot, pSlot, fallbackZone, fallbackSlot, fallbackAllowed,
								spillZone, spillSlot );
	const int ownBits = slots & 15;
	const int coupledBits = slots >> 4;
	out.sendSlots = ( unsigned char )( ( coupledBits << 4 ) | ( ( ownBits != 0 ) ? ownBits : SND_ROOMPUB_SLOT_NONE ) );
	out.sendGain = ( ownBits != 0 ) ? cmdSend : 0.0f;
	out.coupledGain = ( coupledBits != SND_ROOMPUB_SLOT_NONE ) ? cmdCoupled : 0.0f;
}

// AXDLS4-1 (WP-DL section 8): an observed publication, copied while the frame is still owned (before publish, so the
// copy cannot meet the consumer's reuse), then stamped with the sequence publish returned, which the frame never held.
// copy NULL: publish alone. frame_t has a 64-bit sequence; publish returns it
template< typename frame_t, typename publish_t >
static inline unsigned long long SndRoomObserve_Publish( const frame_t& frame, frame_t* copy, const publish_t& publish )
{
	if( copy != 0 )
	{
		*copy = frame;
	}
	const unsigned long long sequence = publish();
	if( copy != 0 )
	{
		copy->sequence = sequence;
	}
	return sequence;
}

/*
===============================================================================

	//puncho - DL5b (R-DL-10; A-DL-5 5b, AXDL4-12, AXDL5A-10): the world's voice admission under the law, plain, for
	snd_world.cpp's loop. The key is a receiver gain, unquantized: a current record's (SndRoomLaw_Estimate's keyGain,
	max( D, sqrt( W^2 + C^2 ) ), the zone's W^2 summed when it was made), any other channel's (a stale wet stamp, the
	ungated arm) its playable pre-cushion dry D alone, from the raw pre-cushion dB with H1's clamp and the world's add.
	Muted at or below F = L( -60 ); sorted by the gain itself, the world's traversal breaking exact ties; the 128 slots,
	256 rows and the insertion spare as the stock law keeps them. The cushion stays the dry's, on the raw dB. The stock
	law keeps its hundredths of dB. TOOLS/conv/dltest's "admit" runs each
	//puncho - DL5b r2 (DR-616, AXDL5B-1): a current record's key is now sqrt( D^2 + W^2 + C^2 ), the power sum (DR-616),
	so equal keys come only from equal powers; those go in a stable order (SndRoomLaw_TieOrder: the emitter's creation,
	newest first, then the channel's place in it), not the traversal's, which a finished emitter's swap moves

===============================================================================
*/
#define SND_ROOMLAW_FLOOR_GAIN		( 1.0f / 1024.0f )		// F = L( -60 ) = 2^-10: a key at or below it is muted

// the key: current, the record's estimate gain; else D from the raw dB (DryTarget, its invalid 0). Not finite or not
// above 0: 0. Fixture: admit.key.*
//puncho - DL5b r2 (DR-616): unchanged here; a current record's gain is now the estimate's power sum. Fixture: admit.power.*
static inline float SndRoomLaw_AdmitGain( const bool current, const float keyGain, const float preDb, const float volumeAdd,
		const bool unclamped )
{
	float gain = keyGain;
	if( !current )
	{
		SndRoomSend_DryTarget( preDb, volumeAdd, false, unclamped, gain );
	}
	return ( SndRoomSend_Finite( gain ) && gain > 0.0f ) ? gain : 0.0f;
}

// the world's mute test: a channel it may mute whose key is at or below F (CanMute false: never, as the stock law's)
static inline bool SndRoomLaw_Muted( const bool canMute, const float gain )
{
	return canMute && !( gain > SND_ROOMLAW_FLOOR_GAIN );
}

// the world's int sortKey, descending: the gain's bits, so the int order is the gain's exactly (AdmitGain's are finite
// and at least +0), with no hundredths; equal keys only for equal gains, which keep the traversal's order. A channel the
// world may not mute (CanMute false, none today) sorts above every gain, as the stock law's bonus, its gain to 2^-15
static inline int SndRoomLaw_SortKey( const float gain, const bool canMute )
{
	const unsigned int bits = SndRoomCap_Bits( gain );
	return canMute ? ( int )bits : ( int )( 0x7f800000u + ( bits >> 8 ) );
}

//puncho start - DL5b r2 (AXDL5B-1): the law's order of equal keys, stable across the emitter list's compaction (a
// finished emitter swaps the last one into its slot, so the traversal moves while every gain stays): the emitter's
// creation (born, the world's count at its allocation; newest first, as the traversal has it before any compaction),
// then the channel's place in its emitter (first first; a removal keeps the others' order). The larger goes first; born
// below 2^48, place below 2^16 (16 at most today). Fixture: admit.tie.*
static inline unsigned long long SndRoomLaw_TieOrder( const unsigned long long born, const int place )
{
	return ( born << 16 ) | ( unsigned long long )( 0xffffu - ( ( unsigned int )place & 0xffffu ) );
}

// the insertion's test beside the stock one (a larger key goes first): an equal key goes before an entry it precedes
static inline bool SndRoomLaw_TieFirst( const int sortKey, const unsigned long long tie, const int entryKey,
										const unsigned long long entryTie )
{
	return sortKey == entryKey && tie > entryTie;
}
//puncho end

//puncho start - DL8b1 (AXDL5BR-1, DR-621): that order across a save and its load. Round 2's save wrote the emitters in
// their compacted slots and the load gave them fresh births in that order, so two exactly equal voices at the 127th seat
// could swap (A before the save, B after it). A save of the tagged records' second revision (BuildVersion.h's bit 29)
// writes each emitter's creation relative to the oldest it saves (SavedBirth: born - oldest, held below 2^31); its load
// gives each restored emitter its world's count before them + 1 + that (RestoredBirth), then puts the count at the top
// of that range: the saved order kept, every emitter alive before the load older, every later birth newer. An older
// record (none written) keeps the load's slot order, as does a value below 0. Fixture: admit.load.*
static inline int SndRoomLaw_SavedBirth( const unsigned long long born, const unsigned long long oldest )
{
	const unsigned long long since = ( born > oldest ) ? born - oldest : 0u;
	return ( since < 0x7fffffffull ) ? ( int )since : 0x7fffffff;
}

static inline unsigned long long SndRoomLaw_RestoredBirth( const unsigned long long before, const unsigned long long slotBorn,
		const int saved )
{
	return ( saved >= 0 ) ? before + 1u + ( unsigned long long )saved : slotBorn;
}
//puncho end

//puncho start - PB5 (WP-R5 R-R5-5, cut to the game's need): the early reflections by place. A probe's early level differs
// across a room by 3.6 to 4.9 dB, its late level by 0.4 to 1.6 dB, so the source's place and the listener's shape the
// room's first 80 ms (the convolver's early taps 0..3527) and nothing after. Each half is a correction in acoustic dB, a
// probe's early dB less its room record's, held to +-12 dB, gliding 0.5 dB an update (R3's correction's step), and
// half weight in amplitude: 10^( d / 40 ). The source half rides the voice's own send, the listener half P's room's whole
// input; together Delta = ( dL + dS ) / 2 acoustic dB on the early part: ( 6, 6 ) gives +6 dB, ( 6, 0 ) +3
#define SND_ROOMPLACE_MAX_DB		12.0f		// R3's SND_ROOM_CORR_MAX_DB
#define SND_ROOMPLACE_STEP_DB		0.5f		// R3's SND_ROOM_CORR_STEP_DB
#define SND_ROOMPLACE_EXTRA_MIN		( -0.5f )	// 10^( -12 / 40 ) - 1 = -0.499, held here
#define SND_ROOMPLACE_EXTRA_MAX		1.0f		// 10^( 12 / 40 ) - 1 = 0.995

// the correction's target: a probe's early dB less its room record's, each finite above the silent floor (the bake's -100
// is no early energy), clamped to the bake's -100 .. 40, the difference held to +-12 dB; 0 when not valid or not finite
static inline float SndRoomPlace_DeltaDb( const float probeDb, const float roomDb, const bool valid )
{
	if( !valid || !( probeDb > SND_ROOMLEVEL_SILENT_DB ) || !( roomDb > SND_ROOMLEVEL_SILENT_DB ) || !( probeDb <= FLT_MAX ) ||
			!( roomDb <= FLT_MAX ) )
	{
		return 0.0f;
	}
	const float probe = ( probeDb > 40.0f ) ? 40.0f : probeDb;
	const float room = ( roomDb > 40.0f ) ? 40.0f : roomDb;
	const float delta = probe - room;
	return ( delta > SND_ROOMPLACE_MAX_DB ) ? SND_ROOMPLACE_MAX_DB : ( ( delta < -SND_ROOMPLACE_MAX_DB ) ? -SND_ROOMPLACE_MAX_DB : delta );
}

// one update's step: a snap lands on the target, else at most SND_ROOMPLACE_STEP_DB toward it (landing on it)
static inline float SndRoomPlace_Glide( const float current, const float target, const bool snap )
{
	if( snap || !( current >= -SND_ROOMPLACE_MAX_DB && current <= SND_ROOMPLACE_MAX_DB ) || fabsf( target - current ) <= SND_ROOMPLACE_STEP_DB )
	{
		return target;
	}
	return ( current < target ) ? current + SND_ROOMPLACE_STEP_DB : current - SND_ROOMPLACE_STEP_DB;
}

// the gain less 1 a half's correction gives the early part: 10^( placeDb / 40 ) - 1, held to -0.5 .. 1; exactly 0 at 0 dB
// and for a value not finite
static inline float SndRoomPlace_Extra( const float placeDb )
{
	if( placeDb == 0.0f || !( placeDb >= -100.0f && placeDb <= 100.0f ) )
	{
		return 0.0f;
	}
	const float extra = ( float )( pow( 10.0, ( double )placeDb / 40.0 ) - 1.0 );
	return ( extra < SND_ROOMPLACE_EXTRA_MIN ) ? SND_ROOMPLACE_EXTRA_MIN : ( ( extra > SND_ROOMPLACE_EXTRA_MAX ) ? SND_ROOMPLACE_EXTRA_MAX : extra );
}

//puncho start - PB5r1 (AXPB5M-1): the listener half's state and its rules, plain, so the offline test runs the reverb's
// own. An update that reaches the listener's place steps it (ListenerStep); one that does not (held in no area, another
// world playing, not armed) still forgets it when the switch is off or at a cut (ListenerHeld), so the switch's 0 holds at
// once and the next value snaps; the extra a room hears is P's only while the switch is on (ListenerExtra)
struct sndRoomPlaceListener_t
{
	float			db;				// the correction as glided, dB
	int				room;			// the room it is of; -1 none: the next value snaps
	int				probe;			// the probe it was taken from; -1 none
};
static inline void SndRoomPlace_ListenerForget( sndRoomPlaceListener_t& l )
{
	l.db = 0.0f;
	l.room = -1;
	l.probe = -1;
}
// P (-1 none), the probe the listener sees (-1 none) and its target (0 with none); a cut, a new P or the switch's first
// update snaps, else 0.5 dB an update
static inline void SndRoomPlace_ListenerStep( sndRoomPlaceListener_t& l, const bool on, const int P, const int probe, const float targetDb,
		const bool cut )
{
	if( !on || P < 0 )
	{
		SndRoomPlace_ListenerForget( l );
		return;
	}
	l.db = SndRoomPlace_Glide( l.db, targetDb, cut || l.room != P );
	l.room = P;
	l.probe = probe;
}
static inline void SndRoomPlace_ListenerHeld( sndRoomPlaceListener_t& l, const bool on, const bool cut )
{
	if( !on || cut )
	{
		SndRoomPlace_ListenerForget( l );
	}
}
static inline float SndRoomPlace_ListenerExtra( const sndRoomPlaceListener_t& l, const bool on, const int room )
{
	return ( on && room >= 0 && room == l.room ) ? SndRoomPlace_Extra( l.db ) : 0.0f;
}
//puncho end
//puncho end

#endif /* !__SND_ROOMSEND_H__ */
