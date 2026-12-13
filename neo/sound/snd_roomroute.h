//puncho - WP-R3a12 R3a1 (R-R3-1 to R-R3-5, DR-466, DR-472, DR-475, DR-479): the room route core; no engine state.
#ifndef __SND_ROOMROUTE_H__
#define __SND_ROOMROUTE_H__

/*
===============================================================================

	Another room's reverb reaches the listener from its doorway. From a copy of the occlusion flood's labels
	(snd_occlusion.h), SndRoute_Resolve finds a zone's exits, groups them by the opening next to the listener,
	multiplies each chain's openings in series and reports the groups' summed energy per band, a target point and a
	width. SndRoute_Coefficient turns the energies into the voices' one-pole low-pass coefficient.

	The core reports energies, never amplitudes: the return's amplitude is sqrt( energy[0] ) (R-R3-5, SD5-2).

	The energy floor (DR-466): a chain whose low-band energy, or whose openings' product, is below 1e-30 (-300 dB,
	inaudible) is no group, and a kept group's mid or high band below it counts 0. The core tests the floor in double
	before it forms the float product, so no float below float's normal range is made and the result and the cost are
	the same with gradual underflow, flush-to-zero or denormals-are-zero (for normal inputs, an aperture up to 1 and
	losses of at least 0 dB, as the flood makes them). One double product of a chain's openings decides all three
	bands (AXS2-2); the energies reported are the float products. A segment under 1e-8 units (checked before its metres
	are formed) or 1e-8 m and a loss of 320 dB or more are settled before a float could go subnormal (AXP2-3, AXS3-3). The core sets no floating-point mode.

	Inputs (AXS-1, AXS-7): every array is at least as long as its count. A listener not finite gives valid 0 at once,
	its target the listener with each such component 0; counts above SND_ROUTE_MAX_LABELS (labels, candidates) and a
	null array with a nonzero count give valid 0 before anything is read. A ray, a winding point used (all three of its
	coordinates) or a fallback normal that is not finite, or a zero fallback, gives valid 0 (section 11). Finite points
	further apart than float holds, and a finite fallback too short for a float scale, are taken in double (AXP2-4).

	Plain code: standard C++ and <math.h> only, no engine header, no idLib, no cvar, no global state. The engine and the host TOOLS/conv/roomroute
	compile this same file. Both functions are pure and allocate nothing.

===============================================================================
*/

#define SND_ROUTE_MAX_GROUPS	8		// groups kept, the strongest first
#define SND_ROUTE_MAX_POINTS	8		// winding points an edge keeps (the edge cache cuts the rest)
#define SND_ROUTE_MAX_HOPS		10		// the flood's chain limit: a chain of more labels is rejected
#define SND_ROUTE_MAX_LABELS	1024	// the flood's label pool, and the snapshot's size
//puncho - NPB: (NP-DESIGN r2 B3) the labels and candidates SndRoute_Resolve takes: the room flood's pool (2,048); the area flood's
// snapshot stays SND_ROUTE_MAX_LABELS. A resolution of at most 1,024 labels is the one before, bit for bit
#define SND_ROUTE_CORE_MAX_LABELS	2048

// one flood label, an object of its own filled member by member from sndOccLabel_t (SR3a-1). 64 bytes
struct sndRouteLabel_t
{
	float			point[3];		// on the exit portal
	float			dirOut[3];		// unit, from point toward the next point or the listener
	float			lastPoint[3];	// on the listener-adjacent portal
	float			dist;			// path length in units from point to the listener
	float			loss[3];		// accumulated dB, low / mid / high
	int				area;
	int				exitEdge;		// one of area's own edges: its otherArea is the next area toward the listener
	short			parent;			// label index; -1 at a root
	unsigned char	hops;
	unsigned char	pad;
};

// one directed portal edge as the edge cache holds it. 120 bytes
struct sndRouteEdge_t
{
	int				otherArea;
	int				numPoints;		// winding points kept, at most SND_ROUTE_MAX_POINTS
	float			areaM2;			// the winding's area in m^2
	float			normal[3];		// the plane normal, into the area that lists the edge
	float			points[SND_ROUTE_MAX_POINTS][3];
};

// one zone's resolution (SR3a-6); every pointer is read only
struct sndRouteIn_t
{
	const sndRouteLabel_t*	labels;
	int						numLabels;
	const sndRouteEdge_t*	edges;
	int						numEdges;
	const int*				zoneOfArea;		// numAreas entries; -1 for an area in no zone
	int						numAreas;
	const int*				candidates;		// indices into labels: the zone's areas' settled labels
	int						numCandidates;
	int						zone;
	float					range;			// units: an exit's dist must be below it (ExtendTo's rule)
	float					listener[3];
	float					aperture;		// scales every band; not finite or negative counts 1
	float					heldDir[3];		// the caller's last direction, used when the listener stands on the opening
	bool					hasHeld;
};

struct sndRouteOut_t
{
	int				valid;			// 1 with at least one group and every output finite
	int				numGroups;		// groups kept, 0 to SND_ROUTE_MAX_GROUPS
	int				label;			// the strongest group's label; -1 none
	float			length;			// that label's dist, units
	float			energy[3];		// the kept groups' energies summed, low / mid / high
	float			target[3];		// where the return comes from
	float			alpha;			// the width, radians, 0 to pi / 2
	int				rootEdge;		// the strongest chain's root's exit edge; -1 none
};

//puncho - WP-R3a12 R3a2 (R-R3-14, R-R3-16; not retail): what one per-zone call resolved, for the route dump. in's
// pointers are the caller's snapshot, edge cache, zone table and candidate scratch: valid until its next call or
// preparation
struct sndRouteTrace_t
{
	sndRouteIn_t	in;
	int				result;			// SndRoute_Resolve's return
};

static_assert( sizeof( sndRouteLabel_t ) == 64, "sndRouteLabel_t is 64 B" );
static_assert( sizeof( sndRouteEdge_t ) == 120, "sndRouteEdge_t is 120 B" );

// R-R3-3: returns out.numGroups. Each candidate once; exits listed by their direct parent, each parent's path walked
// once (at most SND_ROUTE_MAX_HOPS - 1 reads) and each exit's chain at most SND_ROUTE_MAX_HOPS multiplies; a label's
// checks and opening made at most once a resolution, whatever its roles, in a 10 KB stack scratch (DR-475)
int		SndRoute_Resolve( const sndRouteIn_t& in, sndRouteOut_t& out );
// R-R3-4: the voices' fit from the low and mid energies; 1 is open. 44,100 Hz
float	SndRoute_Coefficient( const float energy[3], float muffle, float minCutoff, bool suit );

//puncho start - R3a3 (R-R3-80 to R-R3-83): a zone's track step, the level selection, the want builder and the send
// slot after the tick. Plain code as the core is; it reads the mixer build's plain room headers (no engine state): the
// levels (snd_irbuilder.h), and in snd_roomroute.cpp the wants and the bus helpers (snd_reverbmix.h, snd_mixer.h)
#if defined( USE_SOUND_MIXER )
#include "snd_irbuilder.h"
struct sndRoomWant_t;

// R-R3-81: what a zone's track gives its want. 48 bytes
struct sndRoomTrackOut_t
{
	float			early, late, filterCoef;
	float			encode[2][4];	// as sndRoomWant_t's, normalised to the decoder
	unsigned char	snapped, rhoQ, pad[2];	// rhoQ: quantized t.rho [0..255] for 4-ch FOA blend
};

// a zone's held boundary, role and correction, and its last output: the cache of its serial. 84 bytes
struct sndRoomTrack_t
{
	unsigned int		serial;			// the serial of the last step; a repeat returns last
	float				heldDir[3], heldAlpha, rho, corrEarlyDb, corrLateDb;
	unsigned char		hasHeld, resolved, snapped, pad;
	sndRoomTrackOut_t	last;
};

// one step's inputs: point, alpha and levelDb are the engine's smoothed values; axis the listener's rows (forward, left,
// up); the correction targets are dB before the hold to +-12
struct sndRoomTrackIn_t
{
	unsigned int	serial;
	bool			isP, isOwn, snap, routeValid, earlyValid, lateValid;
	float			dtMs, glideMs, point[3], alpha, levelDb, coef, suitCoef, listener[3], axis[3][3], corrEarlyTargetDb,
					corrLateTargetDb;
	int				decode;			// SND_MIX_DECODE_*
	//puncho - NPB: (NP-DESIGN r2 B5) s_acousticPlace's blend: placeOn 0 (a zeroed input) is the step before it, bit for bit; 1 the
	// level lerp( route, 1, e ), the filter lerp( route's, the suit's, e ), the role's target e, an invalid correction gliding to
	// 0 dB at its 0.5 dB a step. placeWeight is the zone's e (P 1)
	float			placeWeight;
	float			placeLevel;		//puncho - NPB: the blended level lerp( route, 1, e ) as the engine glided it in dB, linear
	unsigned char	placeOn, placePad[3];
};

static_assert( sizeof( sndRoomTrackOut_t ) == 48, "R-R3-81: the track's output is 48 B" );
static_assert( sizeof( sndRoomTrack_t ) == 84, "R-R3-81: the track is 84 B" );

// R-R3-81: a repeat of the track's serial returns the cache and advances nothing; else the snap, the held boundary,
// the direction, the role, the encode, the correction and the output, then the commit
void	SndRoomTrack_Step( const sndRoomTrackIn_t& in, sndRoomTrack_t& t, sndRoomTrackOut_t& out );

// R-R3-80: where the listener-end correction may trust a level. kind is an sndIRBakeKind_t. B2: lookupOk is
// GetZoneIR's and ReadStoredLevels' success, early and late the stored levels. B1: built is GetBuiltLevels' result,
// early, late and incarnation its outputs; recordEarlyDb and recordLateDb the zone's record
struct sndRoomLevelSource_t
{
	int				kind;
	bool			lookupOk, built;
	float			recordEarlyDb, recordLateDb;
	unsigned int	incarnation;
	sndIRLevel_t	early, late;
};
void	SndRoomLevels_Select( const sndRoomLevelSource_t& in, bool& earlyValid, bool& lateValid );

// R-R3-82: one want a zone, priority first. outs[ zone ] is the zone's track output of this serial, NULL none;
// zoneFailed the pool's failure bits, NULL none
struct sndRoomWantsIn_t
{
	int							P, lastLiveP, own, candidate, usableSlots;
	const int*					liveZones;		// the zones of LIVE instances not closing
	int							numLiveZones;
	const unsigned char*		zoneFailed;
	const sndRoomTrackOut_t* const*	outs;
	int							numZones;
};
int		SndRoomWants_Build( const sndRoomWantsIn_t& in, sndRoomWant_t* out, int capacity );

// R-R3-83, after TickRooms in every publication: P's slot, else lastLiveP's, else -1 (none); lastLiveP becomes P once
// P's room is LIVE and fed. A slot is the pool's SlotOfZone, -1 none
int		SndRoomSend_After( int P, int slotOfP, int slotOfLastLiveP, int& lastLiveP );
#endif
//puncho end

#endif /* !__SND_ROOMROUTE_H__ */
