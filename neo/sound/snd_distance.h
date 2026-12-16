//puncho - DL1 (R-DL-1, R-DL-2; AXDLS2-1, AXDLS2-4): the distance law's resolver and its two free-field curves, stock and
// energy. Header only, static inline, math.h and float.h only: no engine state, no allocation, no cvar. The host
// TOOLS/conv/dltest compiles this file, and in the mixer build snd_local.h's SoundDistanceDB is the stock curve below
#ifndef __SND_DISTANCE_H__
#define __SND_DISTANCE_H__

#include <math.h>
#include <float.h>

/*
===============================================================================

	Metres throughout. A sound's reach E (its energy) is where it fades to silence, apart from its volume. Raw layers,
	0 absent, in priority order: the channel's, the speaker's, DL's definition row, the shader's. The first finite raw
	above the effective near r wins; a finite raw at or below r stays stored, skipped, and wins again once r falls below
	it. With none, E = 2M (the stock endpoint M), and 2r where 2M <= r. Energy curve: I = 1 through r, then r / d;
	T = 1 through K = max( 0.75E, ( r + E ) / 2 ), 0 at and after E, ( 1 - u )^2 ( 1 + 2u ) between, u = ( d - K ) /
	( E - K ); the dry multiplier I T meets r / d's slope at K and has zero slope at E. Engine dB: B( a ) = 6 log2( a ).
	The stock curve is the engine's own, on the original legacy pair, its exact zero at d >= M apart from its -120 floor

===============================================================================
*/

#define SND_DISTANCE_LAYER_CHANNEL		0		// sound.h's sndDistanceLayer_t (asserted equal in snd_emitter.cpp)
#define SND_DISTANCE_LAYER_SPEAKER		1
#define SND_DISTANCE_LAYER_DEFINITION	2
#define SND_DISTANCE_LAYER_SHADER		3
#define SND_DISTANCE_LAYER_INFERRED		4
#define SND_DISTANCE_RAW_LAYERS			4		// the raw arrays and the skipped mask hold the first four, in this order
#define SND_DISTANCE_MODE_STOCK			0
#define SND_DISTANCE_MODE_ENERGY		1
#define SND_DISTANCE_DEFAULT_NEAR_M		1.0		// ParseShader's minDistance and maxDistance defaults
#define SND_DISTANCE_DEFAULT_MAX_M		10.0
#define SND_DISTANCE_INFER_SCALE		2.0		// DR-577, DR-581: the inferred reach, twice M; the owner's tuning point
#define SND_DISTANCE_STOCK_FLOOR_DB		( -120.0f )	// the stock curve's floor, also its value at and beyond M
#define SND_DISTANCE_ZERO_DB			( -999.0f )	// snd_local.h's LinearToDB( 0 ): an exact zero

struct sndDistanceResolved_t
{
	double	legacyMinM;		// the effective legacy pair as given: stock mode's, never repaired (AXDLS2-4)
	double	legacyMaxM;
	double	nearM;			// r: legacyMinM when finite and > 0, else 1
	double	maxM;			// M: legacyMaxM when finite and > 0, else 10
	double	reachM;			// E, a double: an inferred 2M past float range stays exact (AXDLS2-4)
	double	kneeM;			// K
	float	rawM[SND_DISTANCE_RAW_LAYERS];	// as given, 0 absent
	int		layer;			// SND_DISTANCE_LAYER_* that gave E
	int		skippedMask;	// bit per raw layer finite and > 0 but at or below r: kept, not used at this near
};

struct sndDistanceEval_t
{
	double	amplitude;		// the dry multiplier at the distance, 0 to 1
	//puncho - DL1 r2 (AXDL12-6): stock's endpoint is its -120 (exactZero tells it apart); -999 at energy's or invalid
	float	db;				// engine dB: the stock curve's in stock mode, B( amplitude ) in energy mode
	bool	exactZero;		// geometric silence (d >= M stock, d >= E energy) or invalid geometry; never the -120 floor
	bool	bypass;			// global or listener-owned: unity at valid geometry
	bool	valid;			// false: invalid geometry, a safe zero
};

// by the bits, so that no floating-point mode can fold the test away
static inline bool SndDistance_Finite( const float x )
{
	union { float f; unsigned int u; } c;
	c.f = x;
	return ( c.u & 0x7f800000u ) != 0x7f800000u;
}

static inline bool SndDistance_FiniteD( const double x )
{
	union { double d; unsigned long long u; } c;
	c.d = x;
	return ( c.u & 0x7ff0000000000000ull ) != 0x7ff0000000000000ull;
}

// a stored raw reach is one finite and > 0; anything else is absent
static inline bool SndDistance_RawValid( const float metres )
{
	return SndDistance_Finite( metres ) && metres > 0.0f;
}

//puncho - DL1 r2 (AXDL12-9): a patch's raw over the raw it lands on, as OverrideParms composes it (the heartbeat's
// ModifySound too): a zero, or any raw not above 0, keeps the base's (UNCHANGED)
static inline float SndDistance_OverrideRaw( const float baseM, const float overM )
{
	return SndDistance_RawValid( overM ) ? overM : baseM;
}

/*
========================
SndDistance_StockDb

snd_local.h's SoundDistanceDB with its LinearToDB, Square and Max written out, constants, parentheses and order kept:
0 inside minDistance, the squared falloff between, -120 dB at or beyond maxDistance; never below -120
========================
*/
static inline float SndDistance_StockDb( const float distance, const float minDistance, const float maxDistance )
{
	if( !SndDistance_Finite( distance ) || !SndDistance_Finite( minDistance ) || !SndDistance_Finite( maxDistance )
			|| distance < 0.0f || !( distance < maxDistance ) )
	{
		return SND_DISTANCE_STOCK_FLOOR_DB;
	}
	if( ( distance > minDistance ) && ( maxDistance > minDistance ) )
	{
		const float f = ( distance - minDistance ) / ( maxDistance - minDistance );
		const float square = ( 1.0f - f ) * ( 1.0f - f );
		const float db = ( square > 0.0f ) ? ( logf( square ) * ( 6.0f / 0.693147181f ) ) : -999.0f;
		return ( SND_DISTANCE_STOCK_FLOOR_DB > db ) ? SND_DISTANCE_STOCK_FLOOR_DB : db;
	}
	return 0.0f;
}

static inline double SndDistance_Knee( const double nearM, const double reachM )
{
	const double threeQuarters = 0.75 * reachM;
	const double middle = 0.5 * ( nearM + reachM );
	return ( threeQuarters > middle ) ? threeQuarters : middle;
}

/*
========================
SndDistance_Resolve

R-DL-1: the reach from the effective legacy pair (after the speaker's and channel's overrides) and the four raw
layers; volume, class and occupancy take no part
========================
*/
static inline void SndDistance_Resolve( const float legacyMinM, const float legacyMaxM, const float rawM[SND_DISTANCE_RAW_LAYERS],
										sndDistanceResolved_t& out )
{
	out.legacyMinM = legacyMinM;
	out.legacyMaxM = legacyMaxM;
	out.nearM = SndDistance_RawValid( legacyMinM ) ? ( double )legacyMinM : SND_DISTANCE_DEFAULT_NEAR_M;
	out.maxM = SndDistance_RawValid( legacyMaxM ) ? ( double )legacyMaxM : SND_DISTANCE_DEFAULT_MAX_M;
	out.reachM = SND_DISTANCE_INFER_SCALE * out.maxM;
	if( out.reachM <= out.nearM )
	{
		out.reachM = SND_DISTANCE_INFER_SCALE * out.nearM;
	}
	out.layer = SND_DISTANCE_LAYER_INFERRED;
	out.skippedMask = 0;
	for( int i = 0; i < SND_DISTANCE_RAW_LAYERS; i++ )
	{
		out.rawM[i] = rawM[i];
		if( !SndDistance_RawValid( rawM[i] ) )
		{
			continue;
		}
		if( ( double )rawM[i] <= out.nearM )
		{
			out.skippedMask |= 1 << i;
		}
		else if( out.layer == SND_DISTANCE_LAYER_INFERRED )
		{
			out.layer = i;
			out.reachM = rawM[i];
		}
	}
	out.kneeM = SndDistance_Knee( out.nearM, out.reachM );
}

/*
========================
SndDistance_Evaluate

R-DL-2: the free-field dry multiplier at distanceM in either mode. Invalid geometry (a distance not finite or below 0;
in energy mode a near not finite or not above 0, a reach not finite or not above near) gives a safe zero and false.
Stock mode evaluates the stock curve on the original legacy pair, unusual pairs included
========================
*/
static inline bool SndDistance_Evaluate( const int mode, const sndDistanceResolved_t& res, const double distanceM, const bool bypass,
		sndDistanceEval_t& out, const bool wantDb = true )
{
	out.amplitude = 0.0;
	out.db = SND_DISTANCE_ZERO_DB;
	out.exactZero = true;
	out.bypass = bypass;
	out.valid = false;
	if( !SndDistance_FiniteD( distanceM ) || distanceM < 0.0 )
	{
		return false;
	}
	if( mode == SND_DISTANCE_MODE_ENERGY )
	{
		if( !SndDistance_FiniteD( res.nearM ) || !( res.nearM > 0.0 ) || !SndDistance_FiniteD( res.reachM ) || !( res.reachM > res.nearM ) )
		{
			return false;
		}
	}
	else if( mode != SND_DISTANCE_MODE_STOCK )
	{
		return false;
	}
	out.valid = true;
	if( bypass )
	{
		out.amplitude = 1.0;
		out.db = 0.0f;
		out.exactZero = false;
		return true;
	}
	if( mode == SND_DISTANCE_MODE_STOCK )
	{
		// clamped first, so that no double is converted out of float range
		const float d = ( float )( ( distanceM < ( double )FLT_MAX ) ? distanceM : ( double )FLT_MAX );
		out.db = SndDistance_StockDb( d, ( float )res.legacyMinM, ( float )res.legacyMaxM );
		//puncho - DL1 r2 (AXDL12-6): the channel's cut at M, not the curve's -120 floor, tested on the distance as given:
		// a double just below M that rounds to M in float is not silent. The dB stays the float curve's (-120 there)
		out.exactZero = ( distanceM >= res.legacyMaxM );
		out.amplitude = out.exactZero ? 0.0 : pow( 2.0, out.db / 6.0 );
		return true;
	}
	const double r = res.nearM;
	const double E = res.reachM;
	const double K = SndDistance_Knee( r, E );
	const double inverse = ( distanceM <= r ) ? 1.0 : r / distanceM;
	double taper = 1.0;
	if( distanceM >= E )
	{
		taper = 0.0;
	}
	else if( distanceM > K )
	{
		const double u = ( distanceM - K ) / ( E - K );
		taper = ( 1.0 - u ) * ( 1.0 - u ) * ( 1.0 + 2.0 * u );
	}
	out.amplitude = inverse * taper;
	out.exactZero = !( out.amplitude > 0.0 );
	out.db = ( !wantDb || out.exactZero ) ? SND_DISTANCE_ZERO_DB : ( float )( 6.0 * log2( out.amplitude ) );
	return true;
}

// R-DL-1: a search bound in float, rounded outward: the smallest float at or above metres (0 for none), FLT_MAX past
// float range; never a cap inside the curve
static inline float SndDistance_BoundUp( const double metres )
{
	if( !( metres > 0.0 ) )
	{
		return 0.0f;
	}
	const float bound = ( float )( ( metres < ( double )FLT_MAX ) ? metres : ( double )FLT_MAX );	// clamped first
	return ( ( double )bound < metres ) ? nextafterf( bound, FLT_MAX ) : bound;
}

//puncho start - DL7 (R-DL-12): air absorption under the energy law, behind s_distanceAir. ISO 9613-1 (clause 6) at
// 20 C, 50% relative humidity and 101.325 kPa: .004665, .029666 and .105291 dB a metre at 1, 4 and 8 kHz
// (DL/scout/air-reference.txt). The voice's existing one-pole after the own send's tap, z += c( input - z ), takes it:
// ell = min( 6, .105291 max( 0, p - r ) ) dB at 8 kHz over the path p beyond the near distance r, and the pole c' whose
// response at 8 kHz is the old pole's less ell: k = 1 - cos( 2 pi 8000 / 44100 ), h = c 10^( -ell / 20 ) /
// sqrt( c^2 + 2 ( 1 - c ) k ), c' = 2 / ( 1 + sqrt( 1 + 2 ( 1 / h^2 - 1 ) / k ) ), held to [0, c]; c 0 and ell 0 give c
// exactly. The open hall 31.6 m beyond r: c' .61996, losses .086, 1.181 and 3.327 dB at 1, 4 and 8 kHz. The voice
// (MX_SoundVoice.cpp, on the game thread) and TOOLS/conv/dltest call these
#define SND_DISTANCE_AIR_DB_PER_M		0.105291	// at the pivot
#define SND_DISTANCE_AIR_PIVOT_HZ		8000.0
#define SND_DISTANCE_AIR_RATE_HZ		44100.0		// the mixer's, which the one-pole runs at
#define SND_DISTANCE_AIR_MAX_DB			6.0			// the most the air takes at the pivot

// the path the air takes is the dry's (snd_occlusion.h's SndDistanceRoute_Dry): d, or an occluded channel's longer
// route; false (no air) for a straight distance not finite or below 0, or an occluded channel without a valid route
static inline bool SndDistance_AirPath( const double directM, const double routeM, const bool occluded, const bool routed,
										double& pathM )
{
	pathM = 0.0;
	if( !SndDistance_FiniteD( directM ) || directM < 0.0 )
	{
		return false;
	}
	if( occluded && ( !routed || !SndDistance_FiniteD( routeM ) || routeM < 0.0 ) )
	{
		return false;
	}
	pathM = ( occluded && routeM > directM ) ? routeM : directM;
	return true;
}

// ell in dB at the pivot; 0 with the switch off, under the stock law, for a bypass (global or the listener's own), an
// invalid path, or a near distance not finite and above 0
static inline double SndDistance_AirLossDb( const bool airOn, const int mode, const bool bypass, const bool pathValid,
		const double nearM, const double pathM )
{
	if( !airOn || mode != SND_DISTANCE_MODE_ENERGY || bypass || !pathValid || !SndDistance_FiniteD( nearM ) || !( nearM > 0.0 ) ||
			!SndDistance_FiniteD( pathM ) )
	{
		return 0.0;
	}
	const double beyond = pathM - nearM;
	if( !( beyond > 0.0 ) )
	{
		return 0.0;
	}
	const double loss = SND_DISTANCE_AIR_DB_PER_M * beyond;
	return ( loss < SND_DISTANCE_AIR_MAX_DB ) ? loss : SND_DISTANCE_AIR_MAX_DB;
}

// c' from the voice's coefficient and ell. The coefficient as given when it is not above 0 or not finite, or ell is not
// above 0 or not finite; one above 1 is fitted as the voice plays it, open (1)
static inline float SndDistance_AirPole( const float coef, const double lossDb )
{
	if( !( coef > 0.0f ) || !SndDistance_Finite( coef ) || !( lossDb > 0.0 ) || !SndDistance_FiniteD( lossDb ) )
	{
		return coef;
	}
	const float open = ( coef < 1.0f ) ? coef : 1.0f;
	const double c = ( double )open;
	const double k = 1.0 - cos( 2.0 * 3.14159265358979323846 * SND_DISTANCE_AIR_PIVOT_HZ / SND_DISTANCE_AIR_RATE_HZ );
	const double h = c * pow( 10.0, -lossDb / 20.0 ) / sqrt( c * c + 2.0 * ( 1.0 - c ) * k );
	const float fit = ( float )( 2.0 / ( 1.0 + sqrt( 1.0 + 2.0 * ( 1.0 / ( h * h ) - 1.0 ) / k ) ) );
	return !( fit > 0.0f ) ? 0.0f : ( fit > open ) ? open : fit;
}
//puncho end

//puncho start - DL7 r2 (AXDL7-2): the path the shared pole's air takes once the dry's has failed (SndDistance_AirPath
// false): the route the room lookup verified for the coupled send while that send plays, coupledM its metres (below 0 or
// not finite: none), or the straight distance where that is longer, as for the dry's. A valid dry path keeps the air
static inline bool SndDistance_AirPathCoupled( const double directM, const double coupledM, double& pathM )
{
	pathM = 0.0;
	if( !SndDistance_FiniteD( directM ) || directM < 0.0 || !SndDistance_FiniteD( coupledM ) || coupledM < 0.0 )
	{
		return false;
	}
	pathM = ( coupledM > directM ) ? coupledM : directM;
	return true;
}
//puncho end

//puncho start - DL7 r2 (AXDL7-1): a voice slot's kept life. The world's admission mutes a displaced play instance, and
// its slot goes back to the free list at once; a law switch can make it a winner again before the mixer has consumed a
// publication without it (a switch and its reversal between two pulls). The slot keeps the binding, the instance's
// identity and generation, from that stop until the mixer acknowledges a publication at or after the stop's (since):
// the mixer has then claimed the displacement. A winner that finds its own open record on a free slot takes that slot
// back with that generation, so a mixer that never saw it leave goes on with its cursor and filter history: no start,
// no release. A pull landing between that choice and the next publication sees the stop and then the same generation
// again (a resume), or the start of a life it consumed on the slot and then this generation's start. Where the law was
// held throughout (the life's last commit, its stop and the winner's latch one serial) nothing is taken back: the
// commands as before. A later life on the slot, never consumed (it began after an open record's stop), leaves that
// record in place. MX_SoundVoice.cpp's Keep and Reclaim and TOOLS/conv/mixhost's --dl-switch world call these
//puncho - DL8b1 (AXDL7R-1, AXDL7R-2, DR-632): a slot now keeps up to SND_DISTANCE_KEPT_LIVES such lives (Stop, below),
// each named by its channel's allocation identity too, and each knows the first publication of its life on the slot
struct sndDistanceKept_t
{
	const void*			owner[2];		// the logical channel and its emitter
	const void*			sample[2];		// the play instance's leadin and looping samples
	int					instance[2];	// its logical channel number and its start time
	unsigned int		generation;		// the life's command generation; 0: no record
	unsigned int		lifeSerial;		// the law serial its last commit carried
	unsigned int		stopSerial;		// the law serial its stop carried (the world's latch)
	unsigned long long	identity;		//puncho - DL8b1 (AXDL7R-2): roomState.channelId; 0 never claims
	unsigned long long	first;			//puncho - DL8b1 (DR-631): the life's first publication on the slot
	unsigned long long	since;			// the first publication without it
};
#define SND_DISTANCE_KEPT_LIVES		4	//puncho - DL8b1 (AXDL7R-1): the lives one slot keeps at once

// open: the record's stop not yet consumed in this link's sequence domain (a link Init restarts it below since)
static inline bool SndDistanceKept_Open( const sndDistanceKept_t& kept, const unsigned long long published,
		const unsigned long long acknowledged )
{
	return kept.generation != 0 && kept.since <= published + 1u && acknowledged < kept.since;
}

//puncho start - DL8b1 (AXDL7R-1): a stop of the slot's life in the publication after published, kept beside the slot's
// other open lives (round 2 kept one: a life displaced while the callback owned the publication that started it, the
// world still reading that publication's predecessor acknowledged, was dropped for the open life before it, and a later
// energy publication restarted lives that won at both consumed endpoints). Whichever publication the callback actually
// claims, the life it played there stays until the mixer acknowledges a publication at or after its stop. A life that
// never played (generation 0) keeps nothing; a closed or empty entry takes the stop, or with none the oldest stop
static inline void SndDistanceKept_Stop( sndDistanceKept_t* kept, const sndDistanceKept_t& life,
		const unsigned long long published, const unsigned long long acknowledged )
{
	if( life.generation == 0 )
	{
		return;
	}
	int at = -1;
	int oldest = 0;
	for( int i = 0; i < SND_DISTANCE_KEPT_LIVES && at < 0; i++ )
	{
		if( !SndDistanceKept_Open( kept[i], published, acknowledged ) )
		{
			at = i;
		}
		else if( kept[i].since < kept[oldest].since )
		{
			oldest = i;
		}
	}
	at = ( at < 0 ) ? oldest : at;
	kept[at] = life;
	kept[at].since = published + 1u;
}

// a winner's claim on the record: open, its own logical channel and play instance (AXDL7R-2: the allocation identity
// too, nonzero: the allocator reuses a channel's address, emitter, samples, number and start millisecond for a genuinely
// new play, which round 2's tuple then continued), and a law switch since the life's last commit (serial: the latch)
static inline bool SndDistanceKept_Claims( const sndDistanceKept_t& kept, const sndDistanceKept_t& winner,
		const unsigned int serial, const unsigned long long published, const unsigned long long acknowledged )
{
	return SndDistanceKept_Open( kept, published, acknowledged ) && kept.identity != 0 && kept.identity == winner.identity &&
		   kept.owner[0] == winner.owner[0] && kept.owner[1] == winner.owner[1] && kept.sample[0] == winner.sample[0] &&
		   kept.sample[1] == winner.sample[1] && kept.instance[0] == winner.instance[0] && kept.instance[1] == winner.instance[1] &&
		   !( kept.lifeSerial == kept.stopSerial && kept.stopSerial == serial );
}

// the slot's record the winner claims, the latest stop of its claims (a life displaced twice on one slot); -1 none
static inline int SndDistanceKept_Find( const sndDistanceKept_t* kept, const sndDistanceKept_t& winner, const unsigned int serial,
										const unsigned long long published, const unsigned long long acknowledged )
{
	int found = -1;
	for( int i = 0; i < SND_DISTANCE_KEPT_LIVES; i++ )
	{
		if( SndDistanceKept_Claims( kept[i], winner, serial, published, acknowledged ) && ( found < 0 || kept[i].since > kept[found].since ) )
		{
			found = i;
		}
	}
	return found;
}

// DR-631, DR-632 (the changing ranks): a slot's current life is provisional while the mixer has acknowledged no
// publication of it there (first: its first publication on the slot). The world's pass before its winners' updates
// reserves a claimed record's free slot from every ordinary allocation, and moves a provisional life off a claimed slot
// it holds (MX_SoundVoice.cpp's Reserve): continuing winners' slots before entrants
static inline bool SndDistanceKept_Provisional( const unsigned long long first, const unsigned long long acknowledged )
{
	return acknowledged < first;
}
//puncho end

// the free ring's entry k places after its head taken out, the others kept in their order
static inline void SndDistanceKept_Take( int* ring, const int size, const int head, int& count, const int k )
{
	for( int j = k; j + 1 < count; j++ )
	{
		ring[( head + j ) % size] = ring[( head + j + 1 ) % size];
	}
	count--;
}
//puncho end

//puncho start - DL8b1 (AXDL5B-4, R-DL-10's virtual loop offsets): where a voice started offsetMS into its channel's life
// begins, as the mixer's cursor stands had it played throughout at this pitch: the source frames an output frame are the
// mixer's step (snd_voice.cpp's SndVoice_Step: pitch x rate / 44100, held to [ 1/64, 8 ], a pitch not finite or not
// above 0 taken as 1) at 44,100 output frames a second, in double (whole frames a second stay exact, so a whole frame
// is never floored one short). MsecToSamples' rate / 100 in 32 bits dropped 22,050 Hz's half frame a millisecond and
// took no pitch: at 60.5 s, loop frame 8,006 for 11,025. Past the leadin the rest of the time runs on in the loop (at
// its own rate) from its first frame. False past the end with no loop (frame: the leadin's length, an end a fresh
// consumer treats as ended: MX_SoundVoice.cpp's Start for a reclaimed one-shot, AXDL7R-3). MX_SoundVoice.cpp's Start
// takes it under the energy law; the hosts call it too
static inline double SndDistance_StartFramesPerSecond( const float pitch, const int rate )
{
	const double p = ( SndDistance_Finite( pitch ) && pitch > 0.0f ) ? ( double )pitch : 1.0;
	double step = p * ( double )rate / 44100.0;
	step = ( step < 1.0 / 64.0 ) ? 1.0 / 64.0 : ( ( step > 8.0 ) ? 8.0 : step );
	return step * 44100.0;
}

//puncho - DL8b2 (AXDL8B1-1): the body takes the time in double (SndDistance_StartAtPhase's), StartAt its whole milliseconds
static inline bool SndDistance_StartAtMs( const double ms, const float pitch, const int leadinFrames, const int leadinRate,
										  const int loopFrames, const int loopRate, unsigned int& frame, bool& inLoop )
{
	const double leadinFps = SndDistance_StartFramesPerSecond( pitch, leadinRate );
	const double at = floor( ms * leadinFps / 1000.0 );
	inLoop = false;
	if( at < ( double )leadinFrames )
	{
		frame = ( unsigned int )at;
		return true;
	}
	if( loopFrames <= 0 )
	{
		frame = ( unsigned int )( ( leadinFrames > 0 ) ? leadinFrames : 0 );
		return false;
	}
	// one rate (a looping shader's one sample): the same frames on; else the leadin's time, then the loop's own rate
	const double loopAt = ( loopRate == leadinRate ) ? at - ( double )leadinFrames :
						  floor( ( ms - ( double )leadinFrames * 1000.0 / leadinFps ) * SndDistance_StartFramesPerSecond( pitch, loopRate ) / 1000.0 );
	frame = ( unsigned int )fmod( ( loopAt > 0.0 ) ? loopAt : 0.0, ( double )loopFrames );
	inLoop = true;
	return true;
}

static inline bool SndDistance_StartAt( const int offsetMS, const float pitch, const int leadinFrames, const int leadinRate,
										const int loopFrames, const int loopRate, unsigned int& frame, bool& inLoop )
{
	return SndDistance_StartAtMs( ( offsetMS > 0 ) ? ( double )offsetMS : 0.0, pitch, leadinFrames, leadinRate, loopFrames, loopRate,
								  frame, inLoop );
}
//puncho end

//puncho start - DL8b2 (AXDL8B1-1): a channel's playback phase through pitch changes. ms is the source time a voice playing
// throughout would have consumed, in milliseconds at unity pitch: the start's offset (a looping sound's random point, the
// sample's own time), then each interval of the sound clock times the pitch in force over it: the pitch the channel's
// voice is given at the update opening the interval (the world's slowmo times timescale), held as the voice holds it
// (Min( pitch, 4 ), then one not finite or not above 0 is 1: SndVoice_Step). Virtual intervals count alike: the channel
// ticks every update, a voice or none. DL8b1's start multiplied the whole age by the latest pitch: 19 s at unity then
// 10 ms at .985 sought frame 31,965 of a one-second loop for 434.385. time: the sound clock the phase stands at; a clock
// that steps back re-bases there, adding nothing. An unset phase's first tick begins at its age at unity (the stock law's
// reading). The step's own hold to [ 1/64, 8 ] at a rate (a pitch under 44,100 / ( 64 x rate )) is not followed: the
// lane's follow-up list
//puncho - DL8b2 r2 (AXDL8B2-1): saved and restored (SndDistancePhase_Saved and _Restored below). Round 1 saved none: a
// restored channel's first tick began at its age at unity, every pitch change before the save lost
struct sndDistancePhase_t
{
	double		ms;
	int			time;
	float		pitch;		// in force from time on
	bool		set;
};

static inline float SndDistance_PhasePitch( const float pitch )
{
	const float capped = ( pitch < 4.0f ) ? pitch : 4.0f;
	return ( SndDistance_Finite( capped ) && capped > 0.0f ) ? capped : 1.0f;
}

static inline void SndDistancePhase_Start( sndDistancePhase_t& phase, const int offsetMs, const int time, const float pitch )
{
	phase.ms = ( offsetMs > 0 ) ? ( double )offsetMs : 0.0;
	phase.time = time;
	phase.pitch = SndDistance_PhasePitch( pitch );
	phase.set = true;
}

// age: the channel's age on the sound clock, read only by an unset phase
static inline void SndDistancePhase_Tick( sndDistancePhase_t& phase, const int time, const int age, const float pitch )
{
	if( !phase.set )
	{
		SndDistancePhase_Start( phase, age, time, pitch );
		return;
	}
	if( time > phase.time )
	{
		phase.ms += ( double )( time - phase.time ) * ( double )phase.pitch;
	}
	phase.time = time;
	phase.pitch = SndDistance_PhasePitch( pitch );
}

// where a voice starting at this phase begins: SndDistance_StartAtMs at unity, the leadin's frames then the loop's
static inline bool SndDistance_StartAtPhase( const double phaseMs, const int leadinFrames, const int leadinRate, const int loopFrames,
		const int loopRate, unsigned int& frame, bool& inLoop )
{
	return SndDistance_StartAtMs( ( phaseMs > 0.0 ) ? phaseMs : 0.0, 1.0f, leadinFrames, leadinRate, loopFrames, loopRate, frame,
								  inLoop );
}
//puncho end

//puncho start - DL8b2 r2 (AXDL8B2-1): the phase across a save and its load. The tagged records' third revision
// (BuildVersion.h's bit 28) ends each channel record with its phase as it stands at the saved sound time (the last tick's
// ms plus the time since at the pitch in force, as the next tick adds it: SndDistancePhase_Saved) and that pitch; the
// load gives it the load's sound time (SndDistancePhase_Restored), every pitch change before the save still counted:
// Helltime's player cue saved at 3.5 s restarts at frame 32,723 as it played, not at its age at unity (77,185), and a
// test loop saved at quarter speed at its own frame, not silent for 2.4 s. The ms crosses the file as the double's bits (two
// words, the low first), exact, so the round trip's later saves compare equal. An older record holds no phase (build
// 135's first revision, builds 136 to 138's second, an untagged one): its fallback is DL8b1's reading, the channel's age
// at the pitch in force at the load (the restored world's slowmo times timescale, held as the voice holds it), right
// for a pitch held through the channel's life (a quarter-speed summon: 27,576 as played) and the age at unity with no
// slowmo at the load; earlier changes stay lost there (Helltime's cue: 19,296 for 32,723). An unset phase saves -1, and
// a saved value not finite or below 0 takes that fallback too
//puncho - DLsave (AXDL8B2R-3): ~31 years at unity pitch; a larger saved phase is a damaged record
#define SND_DISTANCE_PHASE_MAX_MS 1.0e12
struct sndDistancePhaseSaved_t
{
	unsigned int	msLow;		// the phase's ms at the saved time, a double's bits: its low word, then its high
	unsigned int	msHigh;
	float			pitch;		// the pitch in force there
};

static inline sndDistancePhaseSaved_t SndDistancePhase_Saved( const sndDistancePhase_t& phase, const int time )
{
	union
	{
		double				ms;
		unsigned long long	bits;
	} word;
	word.ms = !phase.set ? -1.0 : ( ( time > phase.time ) ? phase.ms + ( double )( time - phase.time ) * ( double )phase.pitch :
									phase.ms );
	sndDistancePhaseSaved_t saved;
	saved.msLow = ( unsigned int )( word.bits & 0xffffffffull );
	saved.msHigh = ( unsigned int )( word.bits >> 32 );
	saved.pitch = phase.set ? phase.pitch : 1.0f;
	return saved;
}

// saved: a third revision's record, NULL for an older one. time: the load's sound time (the saved time moved as the
// channel's startTime is moved); age: the channel's age there; pitchNow: the pitch its voice is given at the load
static inline void SndDistancePhase_Restored( sndDistancePhase_t& phase, const sndDistancePhaseSaved_t* saved, const int time,
		const int age, const float pitchNow )
{
	union
	{
		double				ms;
		unsigned long long	bits;
	} word;
	word.ms = -1.0;
	if( saved != NULL )
	{
		word.bits = ( ( unsigned long long )saved->msHigh << 32 ) | saved->msLow;
	}
	//puncho - DLsave (AXDL8B2R-3): a saved ms past the bound (DBL_MAX's frame product is infinite, fmod of it NaN) is
	// not kept; it falls back to the age, as a NaN or -1 does
	const bool kept = ( word.ms >= 0.0 ) && ( word.ms <= SND_DISTANCE_PHASE_MAX_MS );
	const float pitch = kept ? saved->pitch : pitchNow;
	phase.ms = kept ? word.ms : ( ( age > 0 ) ? ( double )age * ( double )SndDistance_PhasePitch( pitchNow ) : 0.0 );
	phase.time = time;
	phase.pitch = SndDistance_PhasePitch( pitch );
	phase.set = true;
}

// how many ms the phase stands behind the channel's age ( slow motion; below 0 where it ran faster ): a one-shot's end on
// the sound clock moves by it, so the sound ends where its sample does. 0 at unity pitch
static inline int SndDistancePhase_Lag( const sndDistancePhase_t& phase, const int age )
{
	const double lag = floor( ( double )age - phase.ms + 0.5 );
	return ( lag > 1.0e9 ) ? 1000000000 : ( ( lag < -1.0e9 ) ? -1000000000 : ( int )lag );
}
//puncho end

#endif /* !__SND_DISTANCE_H__ */
