//puncho - C3b-V: plain voice DSP, one caller at a time, no engine state.
// The calling thread has flush-to-zero and denormals-are-zero set.
#ifndef __SND_VOICE_H__
#define __SND_VOICE_H__

#include <stdint.h>
#include <stddef.h>
#include <math.h>	//puncho - R2a r4: isfinite for SndRoom_CleanGain

#define SND_VOICE_RATE			44100
#define SND_VOICE_BLOCK			441
#define SND_VOICE_MAX_OUT		8
#define SND_VOICE_MAX_STEP		8		// source frames per output frame, at most
#define SND_VOICE_FETCH_FRAMES	( SND_VOICE_BLOCK * SND_VOICE_MAX_STEP + 8 )
#define SND_VOICE_ADPCM_FRAMES	128		// maximum frames in one MS-ADPCM block
#ifndef SND_VOICE_EDGE_FRAMES
#define SND_VOICE_EDGE_FRAMES	40		// first/last gain edges; a test may use 0 for immediate steps
#endif
//puncho - R2a (R-R2-1, R-R2-4): the room slots a send may name (snd_mixer.h asserts SND_MIX_MAX_ROOMS equal), and a
// destination value naming no row (R-R2-27)
#define SND_VOICE_SEND_ROWS		6
#define SND_VOICE_SLOT_NONE		15
#if defined( USE_SOUND_MIXER )
//puncho - DL6 (R-DL-11, AXDLS3-3): a command's law endpoint, and the release an end takes under the energy law:
// SND_VOICE_RELEASE_FRAMES output frames (2.993 ms) of 1 - 3t^2 + 2t^3, t = k / 131, from the last applied value at k = 0
// to an exact 0 with zero slope at k = 131. The stock law keeps its SND_VOICE_EDGE_FRAMES edges and its cuts
#define SND_VOICE_LAW_STOCK			0
#define SND_VOICE_LAW_ENERGY		1
#define SND_VOICE_RELEASE_FRAMES	132
#endif

//puncho - R2a r4 (DR-489): the room path's gain contract, applied once where a room-path gain enters (a voice's own
// and coupled room sends at the command, a room entry's input, early, late and encode gains at the frame): not finite
// is 0, finite is held to +-16 (+24 dB). Today's path (the shared row, the reverb instances) does not pass through it.
#define SND_ROOM_GAIN_MAX		16.0f
static inline float SndRoom_CleanGain( float g )
{
	return !isfinite( g ) ? 0.0f : g > SND_ROOM_GAIN_MAX ? SND_ROOM_GAIN_MAX : g < -SND_ROOM_GAIN_MAX ? -SND_ROOM_GAIN_MAX : g;
}

enum { SND_SAMPLE_NONE, SND_SAMPLE_PCM16, SND_SAMPLE_MSADPCM };
enum { SND_VOICE_OFF, SND_VOICE_PLAY, SND_VOICE_PAUSED };
enum { SND_VOICEFLAG_PROTECTED = 1 };	// read by the mixer only

struct sndSampleView_t			// audio-thread sample view; plain data, copied whole
{
	const unsigned char*	data;		// interleaved native-endian PCM16, or whole MS-ADPCM blocks
	int				numFrames;		// frames that play
	int				rate;			// Hz
	short			channels;		// 1 or 2
	short			format;			// SND_SAMPLE_*
	short			blockBytes;		// MS-ADPCM bytes per block
	short			blockFrames;	// MS-ADPCM frames per block
	short			coef[7][2];		// MS-ADPCM's seven predictor pairs
};

struct sndVoiceCmd_t			// main-thread request; plain data, copied whole
{
	unsigned int	generation;		// new value at every start; 0 means never started
	unsigned char	state;			// SND_VOICE_*; caller scheduling only, ignored by these functions
	unsigned char	flags;			// SND_VOICEFLAG_*; mixer only
	unsigned char	startInLoop;	// start lies in the loop sample
	//puncho - TE4 (TE-DESIGN D7): was reserved. The own send's weight in the listener's room's traced echoes, w by
	// SND_VOICE_ECHO_ONE a unit (SndVoice_EchoQ, SndVoice_EchoWeight): 0 is none, today's
	unsigned char	echoWeight;
	int				startFrame;		// first frame in the sample the start lies in
#if defined( USE_SOUND_MIXER )
	//puncho - CR3 r2 (AXCR-O-6, DR-777): the coupled send's own one-pole coefficient, read only with coupledPole set. In the
	// x64 alignment gap before the sample views (startFrame ends at 12, leadin's pointer starts at 16), so the command, the
	// frame and every host keep their layouts; 0 without the pole, as the gap was
	float			coupledFilterCoef;
#endif
	sndSampleView_t	leadin;			// sample played before the loop
	sndSampleView_t	loop;			// SND_SAMPLE_NONE means none; same channels/format as leadin
	float			pitch;			// playback-rate multiplier
	float			filterCoef;		// one-pole coefficient; 1 is open
	float			dryGain;		// dry gain before factor and matrix
	float			sendGain;		// mono-send gain before factor
	float			matrix[2][SND_VOICE_MAX_OUT];	// [ source channel ][ output ]
	//puncho - R2a (R-R2-4): the room sends; all zero is today's behaviour (the legacy call, R-R2-28)
	float			coupledGain;	// coupled-send gain before factor; the coupled send takes the filtered mono sum
	unsigned char	sendSlots;		// bits 0-3 own, 4-7 coupled: 0 shared row (own) or none, 1-6 room slot 0-5
	unsigned char	tap;			// 1: the own send takes the mono sum before the one-pole
	//puncho - PB5: was reserved2[2]. The own send's early correction (the source's place), SND_VOICE_PLACE_ONE a unit: the
	// own room's early taps 0..3527 hear the own send times 1 + earlyPlace / SND_VOICE_PLACE_ONE (SndVoice_MixEarly); 0 is
	// today's. A short in the two reserved bytes, so the command, the frame and every host keep their layouts
	short			earlyPlace;
#if defined( USE_SOUND_MIXER )
	//puncho - DL6 (R-DL-11, AXDLS3-3): mixer only, at the command's end (DR-586). The law the command's gains were set
	// under and that law's serial (DL4a's latch); zero is stock. DL7 fills them; the mixer adopts them in a consumed block
	uint32_t		lawSerial;
	uint8_t			lawEndpoint;	// SND_VOICE_LAW_*
	//puncho - CR3 r2 (AXCR-O-6, DR-777): was lawReserved[0]. 1: the coupled send takes the tap (the mono sum before the
	// one-pole) through a one-pole of its own at coupledFilterCoef (SndVoice_RenderTap's pole //puncho - CR3 r3); 0: build 179's coupled send, the
	// dry's filtered mono sum. Set with the room sends only, so a pole always has its tap (tap 1)
	uint8_t			coupledPole;
	uint8_t			lawReserved[2];
#endif
};
#if defined( USE_SOUND_MIXER )
static_assert( sizeof( sndVoiceCmd_t ) == 224 && offsetof( sndVoiceCmd_t, lawSerial ) == 216 &&
	offsetof( sndVoiceCmd_t, lawEndpoint ) == 220, "DL6: the law fields follow the room fields (R-DL-11)" );
static_assert( offsetof( sndVoiceCmd_t, coupledFilterCoef ) == 12 && offsetof( sndVoiceCmd_t, leadin ) == 16 &&
	offsetof( sndVoiceCmd_t, coupledPole ) == 221, "CR3 r2: the coupled pole in the gap and a reserved byte, every offset kept" );
#else
static_assert( sizeof( sndVoiceCmd_t ) == 216, "the command's layout (R-R2-4)" );	//puncho - R2a
#endif
static_assert( offsetof( sndVoiceCmd_t, coupledGain ) == 208 && offsetof( sndVoiceCmd_t, earlyPlace ) == 214 &&
	sizeof( sndVoiceCmd_t::earlyPlace ) == 2, "the room fields' offsets and extents (R-R2-4; r2, DR-485; PB5: earlyPlace)" );
static_assert( offsetof( sndVoiceCmd_t, echoWeight ) == 7 && offsetof( sndVoiceCmd_t, startFrame ) == 8,
	"TE4: the weight in the command's one free byte, every other offset kept" );

//puncho start - PB5: a place correction's extra (snd_roomsend.h's SndRoomPlace_Extra, 10^( dB / 40 ) - 1, -0.5 to 1) as the
// command's earlyPlace and the room entry's carry it: SND_VOICE_PLACE_ONE a unit in a short. Made on the game thread (to the
// nearest step, 1 / 16384), read on the mixer's (exactly, held to -0.5 .. 1 whatever the bytes); 0 both ways
#define SND_VOICE_PLACE_ONE		16384
static inline short SndVoice_PlaceQ( const float extra )
{
	const float held = ( extra != extra ) ? 0.0f : ( extra < -0.5f ? -0.5f : ( extra > 1.0f ? 1.0f : extra ) );
	return ( short )floorf( held * ( float )SND_VOICE_PLACE_ONE + 0.5f );		// -8192 .. 16384
}
static inline float SndVoice_PlaceExtra( const short q )
{
	const float extra = ( float )q * ( 1.0f / ( float )SND_VOICE_PLACE_ONE );
	return extra < -0.5f ? -0.5f : ( extra > 1.0f ? 1.0f : extra );
}
//puncho end

//puncho start - TE4 (TE-DESIGN D7): the echoes weighted per voice. w = D / sqrt( r^2 + D^2 ) (snd_emitter.cpp, r the sound's
// distance from the listener, D the set's mean tap path): 1 at the listener, 0.71 at D, D / r far off. A voice whose own
// send plays in the slot the tap line plays sends w ( 1 + e ) times its own send to the line, and its early part takes
// the cut sqrt( 1 - w^2 share ) (share = 1 - g^2, g the set's cut, snd_mixer.h): its extra is ( 1 + e ) c - 1 in place
// of PB5's e, so the first 80 ms carry ( 1 + e )^2 ( c^2 + w^2 share ) = ( 1 + e )^2 times the room's, as with no echoes.
// The weight is quantised to SND_VOICE_ECHO_ONE steps on the game thread and read exactly on the mixer's; 0 both ways
#define SND_VOICE_ECHO_ONE		255
//puncho - TE4r1: AXTE4P-1: a weight under 1/64 (a sound past about 64 D) is 0: no echo send and no cut, so the far voices
// of a large room cost nothing (TE4 kept a byte of 1 out to 510 D)
#define SND_VOICE_ECHO_MIN		( 1.0f / 64.0f )
static inline unsigned char SndVoice_EchoQ( const float w )
{
	const float held = !( w >= SND_VOICE_ECHO_MIN ) ? 0.0f : ( w > 1.0f ? 1.0f : w );	// not a number: 0
	return ( unsigned char )floorf( held * ( float )SND_VOICE_ECHO_ONE + 0.5f );
}
static inline float SndVoice_EchoWeight( const unsigned char q )
{
	return ( float )q / ( float )SND_VOICE_ECHO_ONE;
}
// The early extra a command's own send takes in room slot own (a sendSlots nibble) while the tap line plays slot echoSlot
// (1 to 6; 0: no set) at cut echoCut, and in echo its share of the line's input: PB5's e exactly, echo 0, at w 0 or on any
// other slot; else ( 1 + e ) sqrt( 1 - w^2 ( 1 - g^2 ) ) - 1 and w ( 1 + e ). e holds PB5's -0.5 .. 1 and the cut its own
// sqrt( 1 - SND_MIX_EARLY_MAX_SHARE ) .. 1, so the extra is -0.842 .. 1 and never held (it rides no command field)
//puncho - TE7f r1 (AXTE7E-O-1): build 161's one-cut form, gone with TE7e: no echoCut, and the extra's range is TE7a2b's, below
//puncho start - TE7a2b (TE7-DESIGN D6, trap 11): the cut is no longer the voice's. The tap line's row (w ( 1 + e ) its send)
// feeds P's convolver's near input, which plays partition k at h_k - 1 of it (snd_convolver.h), so bin k hears the voice at
// ( 1 + e ) ( kappa + ( h_k - 1 ) w ) and its taps at w: at w 0 and w 1 (kappa 1) each bin is the room's own, h_k^2 of noise
// and s_k = 1 - h_k^2 of taps. Between, the extra's kappa refills the first 80 ms whole: over bins 0..7, each weighted by
// the room's energy M_k there, sum M_k ( ( kappa + w d_k )^2 + w^2 s_k ) = sum M_k with d_k = h_k - 1 and s_k = -2 d_k - d_k^2
// gives kappa^2 + 2 w a kappa - ( 1 + 2 w^2 a ) = 0, a the M-weighted mean of d_k (the set's refill), so
// kappa = -w a + sqrt( 1 + 2 w^2 a + w^2 a^2 ): 1 at w 0 and at w 1, at least 1 between for a <= 0 (the quadratic is
// 2 w a ( 1 - w ) <= 0 at kappa 1). echoRefill is a, held to SND_VOICE_ECHO_MIN_REFILL .. 0 (h_k is
// sqrt( 1 - SND_MIX_EARLY_MAX_SHARE ) .. 1 in TE7a2; not a number: 0). So kappa is 1 .. 1.2327 (its most at a held least, w
// 0.616) and the extra -0.5 .. 1.4654: SND_VOICE_ECHO_MIN_EXTRA .. _MAX_EXTRA, which SndVoice_MixEarly asserts; still
// never held, riding no command field. Bins 8..15 hear the voice at ( 1 + e ) kappa, their own noise, until the late taps
//puncho - TE7b r1: AXTE7A2B-O-4: no: E, which carries e and kappa, feeds partitions 0..7 only (snd_convolver.h; the room
// stage's partitions 8.. hear L alone), so bins 8..15 hear the voice at 1, their own noise, until the late taps
//puncho - TE7b (TE7-DESIGN D9, trap 11): by place h_k is 0.3 .. 2 (snd_mixer.h's SND_MIX_EARLY_MIN_H, _MAX_H), so a is
// -0.7 .. 1. kappa keeps its form (its quadratic is the same: the targets' span carries the room's, sum lambda T_k = sum M_k)
// and is 1 at w 0 and w 1, but for a > 0 it falls under 1 between (the quadratic is 2 w a ( 1 - w ) >= 0 at kappa 1): kappa
// is 0.81650 (a 1, w 0.408) .. 1.24035 (a -0.7, w 0.620), so the extra is -0.59175 .. 1.48069
//puncho - TE7b r1: DR-722: h_k's top is 2.5, so a is -0.7 .. 1.5: kappa 0.75593 (a 1.5, w 0.378) .. 1.24035 (a -0.7, w 0.620),
// the extra -0.62204 .. 1.48069 (SND_VOICE_ECHO_MIN_EXTRA .. _MAX_EXTRA, asserted)
//puncho - TE7e (DR-736): TE7b r1's one-cut form (build 161's law for a version 1 set: echoCut, SND_VOICE_ECHO_CUT_MIN_EXTRA and
// SND_VOICE_ECHO_MIN_CUT) is gone with those sets; every set passes its refill
#define SND_VOICE_ECHO_MIN_REFILL	( -0.7f )			// 0.3 - 1
#define SND_VOICE_ECHO_MAX_REFILL	( 1.5f )			// 2.5 - 1 (TE7b r1: DR-722)
#define SND_VOICE_ECHO_MIN_EXTRA	( -0.6221f )		// 0.5 x 0.75593 - 1, a float's slack (TE7b r1: DR-722)
#define SND_VOICE_ECHO_MAX_EXTRA	( 1.4808f )			// 2 x 1.24035 - 1, a float's slack
//puncho start - TE8 (DR-762, DR-763): a voice whose own source line plays (srcQ, the share it plays, over 0; the mixer's, held by
// snd_mixer.h's SndMixSource_Q) takes srcWeight (SndMixSource_Weight's w_eff) for its w in his set and q out of the root:
// kappa = -w a + sqrt( 1 + 2 w^2 a + w^2 a^2 - q ), its first 80 ms the room's with its line's q in them. The root stays over
// 0.09 (DR-763's bound) and kappa over 0, so the extra is -1 .. SND_VOICE_ECHO_MAX_EXTRA (SND_VOICE_SOURCE_MIN_EXTRA). srcQ 0:
// build 176's branches below, untouched
//puncho - TE8 r1 (AXTE8-O-1, P-2; DR-765's split): the branch is taken on srcWeight (0 or over: the cap applies, the line hearing
// the voice with a q over 0; -1: none), the root's term on srcQ apart (0 while the line's taps play nothing), so w_eff can glide
// back over q's fall with nothing taken from the root
#define SND_VOICE_SOURCE_MIN_EXTRA	( -1.0f )
//puncho end
static inline float SndVoice_EchoExtra( const sndVoiceCmd_t& cmd, const int own, const int echoSlot, const float echoRefill, float* echo,
	const float srcQ = 0.0f, const float srcWeight = -1.0f )
{
	const float e = SndVoice_PlaceExtra( cmd.earlyPlace );
	//puncho start - TE8 (DR-763): the holder's branch, a test on the cap (never a subtraction of 0 in build 176's branch)
	if ( srcWeight >= 0.0f )
	{
		const float a = echoRefill != echoRefill ? 0.0f : echoRefill < SND_VOICE_ECHO_MIN_REFILL ? SND_VOICE_ECHO_MIN_REFILL :
			echoRefill > SND_VOICE_ECHO_MAX_REFILL ? SND_VOICE_ECHO_MAX_REFILL : echoRefill;
		const float w = echoSlot >= 1 && own == echoSlot ? ( srcWeight < 1.0f ? srcWeight : 1.0f ) : 0.0f;
		const float wa = w * a;
		const float root = 1.0f + wa * ( 2.0f * w + wa ) - ( srcQ > 0.0f ? srcQ : 0.0f );
		const float kappa = sqrtf( root > 0.0f ? root : 0.0f ) - wa;
		*echo = ( 1.0f + e ) * w;
		return ( 1.0f + e ) * ( kappa > 0.0f ? kappa : 0.0f ) - 1.0f;
	}
	//puncho end
	const float w = ( echoSlot >= 1 && own == echoSlot ) ? SndVoice_EchoWeight( cmd.echoWeight ) : 0.0f;
	if ( w == 0.0f )
	{
		*echo = 0.0f;
		return e;
	}
	//puncho - TE7b (trap 11): a held to SND_VOICE_ECHO_MIN_REFILL .. SND_VOICE_ECHO_MAX_REFILL (not a number: 0)
	const float a = echoRefill != echoRefill ? 0.0f : echoRefill < SND_VOICE_ECHO_MIN_REFILL ? SND_VOICE_ECHO_MIN_REFILL :
		echoRefill > SND_VOICE_ECHO_MAX_REFILL ? SND_VOICE_ECHO_MAX_REFILL : echoRefill;
	const float wa = w * a;
	//puncho - TE7b r1: AXTE7A2B-P-1: kappa is 1 at w 1 exactly (-a + | 1 + a |, and 1 + a >= 0.3), but the float form cancels to
	// 1 +- 1 ulp for some a, and a w-1, e-0 voice then took two rows (its early row woke the near input for -164 dBFS of dust)
	const float kappa = cmd.echoWeight == SND_VOICE_ECHO_ONE ? 1.0f :
		sqrtf( 1.0f + wa * ( 2.0f * w + wa ) ) - wa;	// 1 + 2 w^2 a + w^2 a^2 >= 1 - 0.91 w^2 > 0
	*echo = ( 1.0f + e ) * w;
	return ( 1.0f + e ) * kappa - 1.0f;
}
//puncho end
//puncho end
//puncho start - TE7a3 (TE7-DESIGN D8, D10; DR-717's carried item): a command's late send share where the line plays its slot,
// with no place factor (partitions 8.. hear L alone); 0 at w 0 or another slot
//puncho - TE7a4 (D10): the late weight. TE4's w = D_e / sqrt( r^2 + D_e^2 ) gives r^2 = D_e^2 ( 1 / w^2 - 1 ); the same r through
// window B's mean path D_l gives w_l = D_l / sqrt( r^2 + D_l^2 ) = 1 / sqrt( 1 + ( D_e / D_l )^2 ( 1 / w^2 - 1 ) ): 0 at w 0, 1 at
// w 1, w where D_l = D_e, over w where D_l > D_e (a far wall's slap of a sound off from him). No command field: w is the
// command's byte, ratio2 = ( D_e / D_l )^2 the set's. Under SND_VOICE_ECHO_MIN it is 0, as w is
//puncho - TE7e: TE7a4's near late share c, the root of the late span's quadratic over the set's three late words, went at TE7d r3
// (the words retired, c = w_l, below); its derivation is TE7a4's report's
static inline float SndVoice_EchoLate( const sndVoiceCmd_t& cmd, const int own, const int echoSlot, const float ratio2 = 1.0f,
	const float srcQ = 0.0f, const float srcWeight = -1.0f )	//puncho - TE7d r3: AXTE7A4-P-2: the refill's words and c retired (c = w_l: the near late row is the late taps' row)
{
	//puncho - TE8 (DR-763): a holder whose line plays reads its w_eff here too; else the command's byte, as before
	//puncho - TE8 r1 (DR-765's split): capped by srcWeight (0 or over), as SndVoice_EchoExtra; srcQ is the root's alone
	( void )srcQ;
	const bool capped = srcWeight >= 0.0f;
	const float w = ( echoSlot >= 1 && own == echoSlot ) ? ( capped ? ( srcWeight < 1.0f ? srcWeight : 1.0f ) :
		SndVoice_EchoWeight( cmd.echoWeight ) ) : 0.0f;
	float wl = 0.0f;
	if ( w > 0.0f )
	{
		const float r2 = ratio2 >= 0.0f && ratio2 <= 1e6f ? ratio2 : 1.0f;		// not a number: 1 (w_l = w)
		wl = !capped && cmd.echoWeight == SND_VOICE_ECHO_ONE ? 1.0f : 1.0f / sqrtf( 1.0f + r2 * ( 1.0f / ( w * w ) - 1.0f ) );
		wl = wl >= SND_VOICE_ECHO_MIN ? ( wl < 1.0f ? wl : 1.0f ) : 0.0f;
	}
	//puncho - TE7a4/TE7d r1: AXTE7A4-O-1 (DR-730): c = w_l outright. TE7a4's root took the late shaping by
	// place away from every near voice under w 1 wherever the late span has few taps (a + b > 0: c ran from 0 to tau / b < 1, the
	// room's mean bins where TE7a3 gave h at w; one bin 4.7 dB off at w 0.9). w_l keeps every set's 80..160 ms within 0.27 dB
	return wl;
}
//puncho end

//puncho - TE7a4 (D10): the set's late weight for SndVoice_MixEarly
//puncho - TE7e: its one word, sndMixEarly_t's lateRatio2; the late row (partitions 8..15's and the late taps') is lateRows
struct sndVoiceLate_t
{
	float			ratio2;		//puncho - TE7d r3: AXTE7A4-P-2: the near late rows and the refill's words retired (DR-730: c = w_l)
};

// Audio-thread state, one per slot; no pointers; all zero is idle.
// The caller may read generation, active and ended; the remaining fields are private to this path.
struct sndVoiceState_t
{
	uint64_t		position;		// 32.32, relative to the current sample
	unsigned int	generation;		// caller-readable generation taken at start
	int				readerFrame;	// next frame not yet fetched
	int				cacheBlock;		// decoded block index, or -1 when invalid
	int				carryCount;		// frames carried per channel; 0 at start, then 1 through 4
	bool			active;			// caller-readable: timeline has not ended this started voice
	bool			ended;			// caller-readable: timeline ended, including a lost loop
	bool			inLoop;			// playback position is in the loop sample
	bool			readerInLoop;	// forward reader has reached the loop sample
	bool			edgeIn;			// next mix starts from zero, after Start or a last mix
	short			decoded[SND_VOICE_ADPCM_FRAMES * 2];	// one interleaved decoded block
	float			carry[2][4];		// planar frames retained for the next fetch window
	float			z[2];			// last one-pole output per source channel
	float			filterCoef;		// coefficient last applied
	float			dryGain[2][SND_VOICE_MAX_OUT];	// last applied dry products, zero after last
	float			sendGain;		// last applied send product, zero after last
	//puncho - R2a (R-R2-4): the room sends as last applied; all zero idle. The own send's gain is sendGain.
	float			coupledGain;
	unsigned int	ownIncarnation;		// the room slot's incarnation when last applied; 0 for the shared row or none
	unsigned int	coupledIncarnation;
	unsigned char	sendSlots;			// as the command's, last applied
	unsigned char	tap;				// r2 (AXR2S-3): the own send's source last applied was the tap
	unsigned char	reserved3[2];
	//puncho - PB5: the own send's early correction as last applied (the own gain times the command's extra), on the own
	// send's slot and incarnation; 0 idle, and wherever the own send is retired or cleared
	float			earlyGain;
	//puncho - TE4: the own send's echo send as last applied (the own gain times w ( 1 + e )), on the same slot and
	// incarnation, cleared with earlyGain
	float			echoGain;
	//puncho - TE7a3 (D8): and its late send as last applied (the own gain times w, no place factor) on the line's late row,
	// cleared with echoGain
	float			echoLateGain;
	//puncho - TE8: and its source send as last applied (the own gain times ( 1 + e ) times its line's feed) on its source line's
	// row, cleared with echoGain
	float			srcGain;
#if defined( USE_SOUND_MIXER )
	//puncho - DL6 (R-DL-11): an end under the energy law. The mixer sets lawRelease before Render; Render and
	// SndVoice_EndWindow keep the rest. All zero after Start
	int				liveFrames;		// frames Render played in its block, before any end
	int				eofFrames;		// output frames from the block's first to the end of file at its pitch; -1: none
	float			eofK;			// the end window's position at the last frame played, while eofOn
	unsigned char	eofOn;			// the end window has begun
	unsigned char	lawRelease;		// 1: an end in this block takes the energy law's release
	//puncho - CR3 r2 (AXCR-O-6, DR-777): was reserved4[0]. The coupled send's source as last applied: 1 its own pole's row
	// (SndVoice_MixRooms), 0 the filtered mono sum; and that pole's history and the coefficient it last applied
	// (SndVoice_CoupledPole; //puncho - CR3 r3: SndVoice_RenderTap's pole). All zero after Start
	unsigned char	coupledPole;
	unsigned char	reserved4[1];
	float			coupledZ;
	float			coupledFilterCoef;
#endif
};

//puncho - R2a r2 (DR-485, AXR2S-2): the voice and the mixer share this test of a playable loop
static inline bool SndVoice_HasLoop( const sndVoiceCmd_t& cmd )
{
	return cmd.loop.format != SND_SAMPLE_NONE && cmd.loop.numFrames > 0;
}

// Structural validation only: reads no sample bytes.
bool	SndSample_ViewValid( const sndSampleView_t& view );
// A valid block writes blockFrames * channels interleaved shorts to out.
int		SndAdpcm_DecodeBlock( const sndSampleView_t& view, int block, short* out );
// Clears the whole state, including padding, so states can be compared by their bytes.
void	SndVoice_Start( sndVoiceState_t& state, const sndVoiceCmd_t& cmd );
// Caller-owned fetch: 2 * SND_VOICE_FETCH_FRAMES floats, reusable across voices.
// Caller-owned scratch: 441 * channels floats, planar; returns the block's mean square.
// The caller schedules calls; Render and Mix ignore cmd.state. No buffer alignment is assumed.
float	SndVoice_Render( sndVoiceState_t& state, const sndVoiceCmd_t& cmd, float* fetch, float* scratch );
//puncho - R2a (R-R2-5): Render, and when tap is not NULL its 441 floats get the mono sum (one channel as it is, two halved
// and summed) after the resampler and before the one-pole; every exit writes it. Render is RenderTap( ..., NULL ).
//puncho start - CR3 r3 (AXCR-P-9, DR-779): the mixer build's pole, the coupled send's own pole's row (441 floats, NULL none;
// given only with tap): the tap through a one-pole of the command's coupledFilterCoef, made in the loop of the dry's first
// channel's one-pole (two independent chains in one loop: each is bound by its own latency, so the second costs about
// nothing), ramped across the block from the coefficient last applied over the live frames (after them the tap's zeros).
// A pole the last block did not apply (state.coupledPole 0: a start, a resume, a switch) starts at history 0 at its own
// coefficient (its send ramps in from 0, so nothing steps); a command without it holds the coefficient last applied while
// its send ramps out of the row. Every exit writes it. The off build keeps the signature (its object's audited name)
#if defined( USE_SOUND_MIXER )
#define SND_VOICE_POLE_ROW			, float* pole
#else
#define SND_VOICE_POLE_ROW
#endif
float	SndVoice_RenderTap( sndVoiceState_t& state, const sndVoiceCmd_t& cmd, float* fetch, float* scratch, float* tap SND_VOICE_POLE_ROW );
//puncho end
// rows: numOut rows of 441 floats; send: one row of 441 floats, or NULL.
// last applies the edge out and arms the next edge in; active, position and filter history are preserved.
void	SndVoice_Mix( sndVoiceState_t& state, const sndVoiceCmd_t& cmd, const float* scratch, float factor,
			bool last, float* const* rows, int numOut, float* send );
//puncho - R2a (R-R2-6): Mix's dry rows, then the own send (from tap when cmd.tap and tap are set) into legacySend or a room
// row by cmd.sendSlots bits 0-3, then the coupled send (bits 4-7). roomRows: SND_VOICE_SEND_ROWS rows of 441 floats;
// roomIncarnation: each slot's incarnation; rowsUsed gets bit r for each room row added to with a gain not 0 at either end.
//puncho - CR3 r2 (AXCR-O-6, DR-777): the mixer build's pole, the coupled send's own pole's row for this block
// (SndVoice_RenderTap's, NULL none; //puncho - CR3 r3: was SndVoice_CoupledPole's): with the command's coupledPole and tap the coupled send takes it in place of the
// filtered mono sum, a change of source crossfading as a slot change does; NULL, or no pole asked or applied, is build 179's
// call. The off build keeps its signature (its object's audited name), as snd_local.h's SND_ROOM_UPDATE_PARAM does
#if defined( USE_SOUND_MIXER )
#define SND_VOICE_POLE_PARAM		, const float* pole
#define SND_VOICE_POLE_ARG( a )		, a
#else
#define SND_VOICE_POLE_PARAM
#define SND_VOICE_POLE_ARG( a )
#endif
void	SndVoice_MixRooms( sndVoiceState_t& state, const sndVoiceCmd_t& cmd, const float* scratch, const float* tap, float factor,
			bool last, float* const* rows, int numOut, float* legacySend, float* const* roomRows,
			const unsigned int* roomIncarnation, unsigned int* rowsUsed SND_VOICE_POLE_PARAM );
//puncho - PB5 (WP-R5 R-R5-2, cut): the own send's early correction, called just before SndVoice_MixRooms with its own
// arguments, the state as it stands: the own send's path again (its slot and source switches, edges, the energy law's
// stop) at the gains times the command's extra (SndVoice_PlaceExtra( cmd.earlyPlace )), ramped from the applied product
// state.earlyGain to the new one (never a ramp of the gain times a ramp of the extra), into earlyRows (SND_VOICE_SEND_ROWS
// rows; a room slot's only, never the shared row; the coupled send has none). earlyUsed gets bit r for each row added
// to. Changes state.earlyGain alone. An extra of 0 with nothing applied adds nothing and sets no bit
//puncho - TE4 (D7): the extra is SndVoice_EchoExtra's for echoSlot and echoCut (the tap line's slot + 1 and its set's
// cut; 0 and 1: none), and the echo send, the own gain times its echo share, takes the same path into echoRows (a row for
// the line's slot, NULL for the others), ramped from state.echoGain, bits into echoUsed. echoSlot 0 with nothing applied:
// PB5's call bit for bit, no echo row touched
//puncho - TE7a2b (D6): echoRefill (the set's refill a) in place of echoCut: the extra is SndVoice_EchoExtra's refill
//puncho - TE7e: TE7b r1's echoCut beside it (a one-cut set's g) gone with that set
//puncho - TE8 (DR-762, DR-763): and the voice's own source line, where it holds one: srcRows (a row for the line's slot, NULL for
// the others; NULL: none) takes the own send's path a fourth time at the own gains times ( 1 + e ) srcFeed, ramped from
// state.srcGain, bits into srcUsed; srcQ and srcWeight (the line's share and the voice's w_eff) go to SndVoice_EchoExtra and
// SndVoice_EchoLate. srcQ 0 and no source gain applied or asked: build 176's call bit for bit
//puncho - TE8 r1 (DR-765's split): srcWeight -1 (none) or w_eff; srcQ the root's term (0 where nothing plays). srcWeight -1 and no
// source gain applied or asked: build 176's call bit for bit
void	SndVoice_MixEarly( sndVoiceState_t& state, const sndVoiceCmd_t& cmd, const float* scratch, const float* tap, float factor,
			bool last, float* const* earlyRows, const unsigned int* roomIncarnation, unsigned int* earlyUsed,
			int echoSlot, float echoRefill, float* const* echoRows, unsigned int* echoUsed,
			float* const* lateRows = NULL, const sndVoiceLate_t* late = NULL,	//puncho - TE7a3: the line's late row (NULL: none), bits into echoUsed
			float* const* srcRows = NULL, float srcFeed = 0.0f, float srcQ = 0.0f, float srcWeight = -1.0f, unsigned int* srcUsed = NULL );
#if defined( USE_SOUND_MIXER )
//puncho - DL6 (R-DL-11): the release's gain k frames after its join: 1 at k <= 0, 0 from k = 131 on.
static inline float SndVoice_ReleaseGain( float k )
{
	const float t = k <= 0.0f ? 0.0f : k >= (float)( SND_VOICE_RELEASE_FRAMES - 1 ) ? 1.0f :
		k / (float)( SND_VOICE_RELEASE_FRAMES - 1 );
	return 1.0f - t * t * ( 3.0f - 2.0f * t );
}
// The reflection k frames after a join, over count frames (1 or more) whose newest is at newest: back through them, then
// forward again, so a short sound mirrors whole.
static inline int SndVoice_Reflect( int k, int count, int newest )
{
	const int m = k % ( 2 * count );
	return m < count ? newest - m : newest - count + 1 + ( m - count );
}
// After Render under the energy law (state.lawRelease, or a window begun): a known end of file is windowed across
// blocks, reaching 0 at it. scratch holds channels rows, tap one row or NULL. Returns the window's gain at the last
// frame played (1 without one).
//puncho - DL6 r2 (AXDL6-2, -3, -5): the window steps once an output frame from where it began, whatever the pitch
// after, so it ends within its 132 frames and the voice runs on silent to the end (its source clock kept). Where it
// cannot reach 0 by the end of file (a tiny end, a late law, a raised pitch; at no live frame too) the frames play to
// their last level and join asks for the join: that level folded into a release from the caller's owned PCM past the
// last live frame, each path held at its gain there (SndVoice_PathsAt); a start's or resume's tiny end keeps its
// attack as rendered. An end beyond the block and a release begins nothing
//puncho - CR3 r2 (AXCR-O-6): pole, the coupled send's own pole's row (NULL none), windowed beside the tap
float	SndVoice_EndWindow( sndVoiceState_t& state, int channels, float* scratch, float* tap, bool* join, float* pole );
//puncho - CR3 r3 (AXCR-P-9, DR-779): round 2's SndVoice_CoupledPole (a second pass over the tap after Render) is gone: the
// pole is made in SndVoice_RenderTap's one-pole loop (above)
//puncho - DL6 r2 (AXDL6-2, -3): the gain each path of the next SndVoice_Mix (rooms 0) or SndVoice_MixRooms (rooms 1)
// applies at frame n of its block, n -1 the gain applied before it; send 0 and 1 the own send's old and new source, 2
// and 3 the coupled send's. A slot outside 1 to 6 or a gain 0 is no path. Called before that call, with its arguments
struct sndVoicePaths_t
{
	float			dryGain[2][SND_VOICE_MAX_OUT];
	float			sendGain[4];
	unsigned int	sendIncarnation[4];	// the room slot's incarnation the path feeds
	unsigned char	sendSlot[4];		// a sendSlots nibble
	unsigned char	sendTap[4];			// 1: the path's source is the tap; //puncho - CR3 r2: 2: the coupled send's own pole's row
};
void	SndVoice_PathsAt( const sndVoiceState_t& state, const sndVoiceCmd_t& cmd, float factor, bool last, bool rooms,
			bool tapRow, const unsigned int* roomIncarnation, int n, sndVoicePaths_t& paths );
#endif

#endif
