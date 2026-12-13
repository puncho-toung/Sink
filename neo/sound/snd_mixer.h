//puncho: Plain, caller-owned mixer interface (WP-C3c section 5.1).
#ifndef __SND_MIXER_H__
#define __SND_MIXER_H__

#include "snd_voice.h"
#include "snd_hdr.h"
#include "snd_master.h"
#include "snd_convolver.h"
#if defined( USE_SOUND_MIXER )
#include "snd_fielddecode.h"
# endif
#include <math.h>	//puncho - R2a (R-R2-51): the room helpers below are defined here, before the class
#include <float.h>	//puncho - R2a r3 (DR-488): FLT_MIN for SndRoom_Encode
#include <string.h>	//puncho - R2a r4 (DR-489): memcpy for SndRoom_Encode

#define SND_MIX_RATE				44100
#define SND_MIX_BLOCK				441
#define SND_MIX_MAX_VOICES			128		// the mixer build's MAX_HARDWARE_VOICES (snd_local.h)	//puncho - V1 (R-V1-1)
#define SND_MIX_MAX_SRC_CHANNELS	256		// the mixer build's MAX_HARDWARE_CHANNELS (snd_local.h)	//puncho - V1 (R-V1-1)
#define SND_MIX_MAX_OUT				8
static_assert( SND_MIX_MAX_SRC_CHANNELS == 2 * SND_MIX_MAX_VOICES, "every slot may play a stereo voice" );	//puncho - V1 (R-V1-1): the budget never skips an admitted voice
//puncho - R2a (R-R2-1): the room slots beside today's two instances, their close and the bus decoders
#define SND_MIX_MAX_ROOMS			6
#define SND_MIX_FADE_BLOCKS			5		// consumed blocks of a forced close
#define SND_MIX_DECODE_STEREO		0		// the bus to the wet pair: 0.5 ( W + Y ), 0.5 ( W - Y )
#define SND_MIX_DECODE_MONO			1		// the bus to the first wet output: 0.7071 W
#define SND_MIX_DECODE_HEADPHONES	2		// CIPIC-124 binaural HRTF normalization target (used with stereo output)
#define SND_MIX_MIN_FILTER_COEF		0.01f	// the lowest room one-pole coefficient: 70.5 Hz
static_assert( SND_MIX_MAX_ROOMS == SND_VOICE_SEND_ROWS, "a send names every room slot and no other" );

//puncho - R2d3 (R-R2-40): the two legacy instances are gone (sndMixReverb_t, the frame's two entries, the status's
// two tails); a room is a slot of rooms[] only

//puncho - R2a (R-R2-2): one room slot of the frame; the voices' room sends name it by index
struct sndMixRoom_t
{
	idSoundConvolver*	convolver;		// NULL: none
	float				inGain;			// the slot's row into the convolver
	float				earlyGain;
	float				lateGain;
	float				filterCoef;		// the outputs' one-pole, through SndRoom_CleanFilter
	float				encode[2][4];	// [ convolver output a, b ][ bus channel, ACN W Y Z X, SN3D ]
	unsigned int		incarnation;	// new at every load or flush
	unsigned char		live;			// the audio thread owns the convolver and may call Process
	unsigned char		fadeOut;		// 1: the outputs fall to 0 over SND_MIX_FADE_BLOCKS consumed blocks
	//puncho - PB5: was reserved[2]. The listener's place correction on this room (P's, else 0), as snd_voice.h's
	// SndVoice_PlaceQ carries it: the room's early taps hear its whole input times 1 + earlyPlace / SND_VOICE_PLACE_ONE,
	// ramped across a block from the value last applied; 0 is today's
	short				earlyPlace;
};
static_assert( sizeof( sndMixRoom_t ) == 64 && offsetof( sndMixRoom_t, earlyPlace ) == 62, "the room entry's layout (R-R2-2; PB5)" );

//puncho start - TE3 (TE-DESIGN D5, D6, traps 8, 9, 11, 13): the listener's room's traced echoes, one tap set for P's live
// slot. The main thread mirrors the listener through each tap's plane chain (SndMixEarly_Fill, below) and publishes the
// set after the frame's commands (the mixer build's frame); the mixer plays it on a tap line fed with exactly what the
// slot's early partitions 0..7 hear, and plays those partitions at cut of their input. All zero (slot 0) is none: the
// slot's early input and every sample as before
//puncho - TE4 (D7): the line is fed by the voices of P's room only, each at its weight w (the command's echoWeight), and
// each such voice's early part takes its own cut; the slot's partitions are no longer cut as a whole
//puncho - TE7a3 (TE7-DESIGN D7): a set's taps are window A's 32 and window B's 16 (a version 2 probe's run, 70 to 150 ms at
// the probe), re-timed at the listener alike; a version 1 set keeps its 32 and its reach
//puncho - TE7e (DR-736): no version 1 set is made (a version 1 bake loads as none): every set is a version 2 probe's, by bin
#define SND_MIX_EARLY_TAPS			48			// snd_acousticfile.h's SND_ECHO_V2_MAX_TAPS (asserted equal in snd_reverb.cpp)
#define SND_MIX_EARLY_MAX_DELAY		3527.0f		// samples: inside partitions 0..7 (SND_ECHO_MAX_DELAY): window A's
#define SND_MIX_LINE_MAX_DELAY		7055.0f		//puncho - TE7a3: a version 2 set's and the line's: inside bins 0..15 (SND_ECHO_V2_MAX_DELAY)
//puncho - TE3r1 (the director's): the taps' share held to s_acousticEarlyEchoesShare (default 0.5) in 0.2 .. 0.9, so the cut
// is sqrt( 1 - 0.9 ) .. 1
//puncho - TE7e: the least cut and the voice's copy of it (the one-cut law's) are gone; h_k has its own hold (SND_MIX_EARLY_MIN_H)
#define SND_MIX_EARLY_MIN_SHARE		0.2
#define SND_MIX_EARLY_MAX_SHARE		0.9
//puncho - TE3r1: AXTE3P-2: the blocks a line still reads after the last block its rings took a sample not 0: every tap's
// read (at most 3,528 back) has passed it within 9, and 10 blocks of zeros have rewritten the whole ring (4,410 >= 4,096)
//puncho - TE7a3 (D7): reads reach 7,056 back now: 19 blocks of zeros rewrite the whole ring (8,379 >= 8,192), and every read
// has passed the last sample written within 17
#define SND_MIX_EARLY_TAIL_BLOCKS	19
#define SND_MIX_EARLY_RING			8192		// a band's delay ring, a power of two over 7,055 + 441 + 2
#define SND_MIX_EARLY_FADE_BLOCKS	5			// a tap set's crossover: a new probe, a new room, the switch (trap 3)
#define SND_MIX_EARLY_SECTIONS		8			// the IR builder's band sections: low 0-1, mid 2-5, high 6-7 (trap 13)
#define SND_MIX_EARLY_MAX_PAN		0.7			// |y| of an image's direction held here: no hard pan (trap 8)
#define SND_MIX_EARLY_MAX_RETIME	4.0			// a tap's energy at the listener held to +6 dB over the baked (trap 2)
//puncho - TE5 (trap 2): a tap's amplitude by its delay at the listener's point (SndMixEarly_DelayFade): none under the
// floor (2 ms), rising linearly to full at 3 ms (a wall he walks into leaves its slap without a step in level), full to
// 50 ms, then falling linearly to none at 70 ms (a corridor's flutter does not stop dead); what is taken is the noise's
#define SND_MIX_EARLY_FLOOR			88.0		// samples: 2 ms
#define SND_MIX_EARLY_FLOOR_FULL	132.0		// 3 ms
//puncho - TE7a3 (D7): a version 2 set's taps, both windows: full from 3 ms to 140 ms, falling linearly to none at 158 ms, so a
// flutter rings on past the late taps' 150 ms and ends without a stop; window A's 50 to 70 ms fade is a version 1 set's alone
// (a version 2 set plays window A's energy past 70 ms as its taps are re-timed, and the late bins hold it)
//puncho - TE7e: that fade went with version 1's sets (SND_MIX_EARLY_FADE_FROM, _TO): every set takes this one
#define SND_MIX_LATE_FADE_FROM		6174.0		// 140 ms
#define SND_MIX_LATE_FADE_TO		6967.8		// 158 ms
//puncho start - TE7a2b (TE7-DESIGN D5, D8): the noise under the taps cut a 10 ms bin at a time: bin k is P's convolver
// partition k (samples 441 k .. 441 k + 440 of its response). The record carries SND_MIX_EARLY_BINS cuts, the near input
// cuts the first SND_MIX_EARLY_NEAR_BINS (the taps' 80 ms, window A); the next stage's late taps take 8..15
#define SND_MIX_EARLY_BINS			16
#define SND_MIX_EARLY_NEAR_BINS		8
//puncho - TE7a3 (D9): the late bins 12..15 blend their goal to M_k, 0.2 0.4 0.6 0.8 of it, so 160 ms (where the room's own
// response plays alone) comes without a step
#define SND_MIX_LATE_BLEND_FROM		12
static_assert( SND_MIX_EARLY_NEAR_BINS == SND_CONV_NEAR_PARTITIONS && SND_MIX_EARLY_NEAR_BINS * SND_CONV_BLOCK == SND_MIX_EARLY_MAX_DELAY + 1.0f,
			   "TE7a2b: the near input's bins are the convolver's near partitions, and window A's 80 ms" );
// a band's response to an impulse, its first SND_MIX_EARLY_SPREAD samples (past them, 2.4e-5 of the low band's energy, 4e-6
// of the mid band's): a tap's response as the line plays it is SND_MIX_EARLY_REACH samples, the 4-point read's 3 more
#define SND_MIX_EARLY_SPREAD		128
#define SND_MIX_EARLY_REACH			( SND_MIX_EARLY_SPREAD + 3 )
// a bin's hold: the passes that share it out over the taps it hears (SndMixEarly_Fill), and how far over the hold a bin may
// stand when they stop (a share of 0.5005 at the hold 0.5): its own cut is made from what its taps play, so the bin's sum
// stays its M_k whatever the slack
#define SND_MIX_EARLY_HOLD_PASSES	8
#define SND_MIX_EARLY_HOLD_SLACK	1e-3
//puncho end
//puncho start - TE7b (TE7-DESIGN D9, traps 1, 11): the rest by place. A bin's target is lambda T_k, the listener's probe's
// traced curve in played units scaled so its span 0..7 carries the room's stored span (sum M_k), and the noise makes up what
// the taps leave of it: h_k = sqrt( ( lambda T_k - taps_k ) / M_k ), so where his probe hears more than the room's mean the
// noise rises. h_k is held to SND_MIX_EARLY_MIN_H .. SND_MIX_EARLY_MAX_H (-10.5 .. +8 dB on the noise): there the bin
// misses its target, and SndMixEarly_Fill counts it (info.bitten). TE7a2b's law (the target M_k) keeps h at
// sqrt( 1 - SND_MIX_EARLY_MAX_SHARE ) .. 1, inside the hold
#define SND_MIX_EARLY_MIN_H			0.3f
#define SND_MIX_EARLY_MAX_H			2.5f		//puncho - TE7b r1: DR-722: was 2 (tester2's hall wants 2.2 to 2.4)
//puncho end
//puncho start - TE7b r1: AXTE7A2B-O-1 (DR-723): D8's soft binning. A tap's energy sits in a few samples, so a hard 10 ms bin took it
// whole within about 3 samples of delay (1 cm of walking): h_k stepped up to 0.27 and the hold moved a tap up to 25 dB in one
// 0.25-unit step. The bins' accounting is now shared across SND_MIX_EARLY_EDGE samples either side of each edge, linearly
// (SndMixEarly_SoftBin): each tap's own response energy at each output sample (SndMixEarly_OwnBins; not the cross terms between
// taps) goes to the bins by where it sounds, whole away from an edge and in proportion within 1 ms of one, so a crossing tap
// moves its bins' energy over 88 samples, never 3. The price: a bin as the convolver plays it (its partition, hard) misses its
// target by the energy the accounting puts across its edge, up to half a tap's at the edge itself (no accounting continuous
// in delay can do better: it must share a tap evenly somewhere while the partition takes it whole within 3 samples), and by
// the cross terms of the taps in it
#define SND_MIX_EARLY_EDGE			44
//puncho end
// the units the bake's echoes are in (snd_acousticfile.h's SND_ECHO_SPEED, _METRES, _RATE; acoustic_estimate.cpp:31-32)
#define SND_MIX_EARLY_SPEED			340.0
#define SND_MIX_EARLY_METRES		0.0254
#define SND_MIX_EARLY_RATE			44100.0
static const double sndMixEarlyAir[3] = { 0.0002, 0.0017, 0.0182 };	// EST_AIR, per metre (acoustic_estimate.cpp:32)

struct sndMixEarlyTap_t
{
	float				delay;			// samples at the listener, fractional, 0 to SND_MIX_LINE_MAX_DELAY (TE7a3)
	float				gain[2][3];		// [ room output a, b ][ band low, mid, high ]: amplitudes; 0: dropped at his point
	//puncho - TE5 (trap 3): the tap's identity, never 0. The same plane chain keeps its key from set to set while serial
	// stands (SndMixEarly_Keys), whatever its index, so the line keeps its tap across a change of probe
	unsigned int		key;
};
struct sndMixEarly_t
{
	//puncho - TE5 (trap 3): a new room, a cut or a jump; a new probe keeps it (its taps are matched by key)
	unsigned int		serial;			// the set's identity: a new value crosses the whole set over (never 0)
	unsigned int		incarnation;	// the slot's, as rooms[ slot - 1 ] publishes it
	//puncho - TE4 (D7): g is no longer the slot's: it is the cut a voice at the listener (w 1) takes; a voice of weight w
	// takes sqrt( 1 - w^2 ( 1 - g^2 ) ) on its own early part (snd_voice.h's SndVoice_EchoExtra), a voice of w 0 none
	//puncho - TE7a2b (D8): a bin each now (h, below); g is their energy-weighted whole, for the debug line, and no mixer reads it
	//puncho - TE7e: kept for that line (snd_reverb.cpp's "g"); the one-cut line that read it is gone
	float				cut;			// g: sqrt( 1 - the held share ), sqrt( 1 - SND_MIX_EARLY_MAX_SHARE ) to 1
	unsigned char		slot;			// P's room slot + 1; 0: none
	unsigned char		numTaps;		// 0 to SND_MIX_EARLY_TAPS
	//puncho - TE5 (TE3's C-2): was reserved[2]. The expected interval between the main thread's sets, samples (its smoothed
	// update time): the line glides each tap's delay and gains over it, not over one block; 0: 60 updates a second
	unsigned short		glide;
	sndMixEarlyTap_t	taps[SND_MIX_EARLY_TAPS];
	//puncho start - TE7a2b (TE7-DESIGN D5, D6, D8, trap 12): the cut by bin. A voice at weight w plays 1 + ( h_k - 1 ) w of
	// its own early part in 10 ms bin k (P's convolver partition k, through its near input fed by the line's row) and its
	// early extra carries the refill ( 1 + e ) kappa - 1 that keeps its first 80 ms whole (snd_voice.h's SndVoice_EchoExtra).
	// After the taps so every earlier offset stands; cut above is now the print's g alone (sqrt( 1 - the held share in
	// total )): the mixer plays h and refill
	float				h[SND_MIX_EARLY_BINS];	// h_k, SND_MIX_EARLY_MIN_H .. SND_MIX_EARLY_MAX_H; TE7a3: 8..15 the late bins' (the second near input)
	//puncho - TE7b (D9): by place h_k is SND_MIX_EARLY_MIN_H .. SND_MIX_EARLY_MAX_H, and the refill -0.7 .. 1.5 (TE7b r1: DR-722)
	float				refill;			// a: the mean of h_k - 1 over bins 0..7, each bin weighted by the room's energy there
	//puncho end
	//puncho start - TE7a4 (TE7-DESIGN D10; trap 12): the late weight. A near voice's late rows (window B's taps, partitions 8..15)
	// take w_l = 1 / sqrt( 1 + lateRatio2 ( 1 / w^2 - 1 ) ), lateRatio2 = ( D_e / D_l )^2 (window A's and window B's taps' mean
	// paths, energy-weighted): the voice's r = D_e sqrt( 1 / w^2 - 1 ) through the longer path (SndVoice_EchoLate).
	// numEarly: window A's taps (the rest read the late row)
	//puncho - TE7e: the late row is the voice's at w_l alone (c = w_l since TE7d r1)
	float				lateRatio2;
	unsigned int		numEarly;		//puncho - TE7d r3: AXTE7A4-P-2: the late refill's three words and the reserved word retired
	//puncho end
};
//puncho - TE5: the tap 28 -> 32 B (its key), the record 912 -> 1,040 B
//puncho - TE7a2b (trap 12): h[16] and the refill after the taps, 1,040 -> 1,112 B
//puncho - TE7a3 (trap 12): 48 taps, 1,112 -> 1,624 B; h, the refill and oneCut move after them
//puncho - TE7a4 (trap 12): the late weight's six words after them, 1,624 -> 1,648 B
//puncho - TE7e: oneCut (build 161's one cut, a version 1 set's) retired: 1,632 -> 1,628 B, the late words 4 B earlier
static_assert( sizeof( sndMixEarlyTap_t ) == 32 && sizeof( sndMixEarly_t ) == 1628 && offsetof( sndMixEarly_t, taps ) == 16 &&
			   offsetof( sndMixEarly_t, glide ) == 14 && offsetof( sndMixEarly_t, h ) == 1552 && offsetof( sndMixEarly_t, refill ) == 1616 &&
			   offsetof( sndMixEarly_t, lateRatio2 ) == 1620 && offsetof( sndMixEarly_t, numEarly ) == 1624,
			   "TE3, TE5, TE7a2b, TE7a3, TE7a4, TE7e: the frame's early record" );
//puncho end

//puncho start - TE8 (TE8-DESIGN 3; DR-763): a source line's record in the frame, after the early record (the mixer build only).
// serial: the line's identity (a new holder, a new value; 0: none, the line crosses out). voice and generation: the mixer slot and
// command generation of the voice that feeds it, the holder's, resolved at the publication (the line hears that voice's own send
// alone, and only while its generation stands). slot and incarnation: his set's room slot + 1 and its incarnation, as the early
// record's. u: the weight its wall loss gives it. q: the share it plays, ( u fade )^2 sigma held (DR-763: slewed on the main
// thread, so the root and w_eff take the same number the line plays). sigma: its taps' held share; hold: h. The mixer feeds the
// line at min( u, sqrt( q / sigma ) ) of the voice's own send; q 0 leaves the voice's w and root as build 176 had them. taps: the
// fill's, by key (the plane's id + 1), as the early record's
//puncho - TE8 r1 (AXTE8-P-1, DR-765: (a')): the record and the mixer carry SND_MIX_SOURCE_TAPS (8) taps a line, its playing ones
// first; the main thread still proves SND_MIX_SOURCE_PROVED (12) candidates and plays the 8 strongest valid (SndMixSource_Carry).
// AXTE8-O-1, P-2 (DR-765's split): the cap (w_eff) takes q whenever the line hears its voice; the root's term and the feed take q
// only while sigma is over 0 (what plays), so his slaps come back over q's fall when the last tap goes silent
#define SND_MIX_SOURCE_LINES		4
#define SND_MIX_SOURCE_TAPS			8
#define SND_MIX_SOURCE_PROVED		12
struct sndMixSource_t
{
	unsigned int		serial;
	unsigned int		generation;
	unsigned int		incarnation;
	unsigned char		voice;
	unsigned char		slot;
	unsigned char		numTaps;
	unsigned char		reserved;
	unsigned short		glide;			// as the early record's: the updates' interval, samples (0: 60 a second)
	unsigned short		reserved2;
	float				u;
	float				q;
	float				sigma;
	float				hold;
	sndMixEarlyTap_t	taps[SND_MIX_SOURCE_TAPS];
};
static_assert( sizeof( sndMixSource_t ) == 292 && offsetof( sndMixSource_t, taps ) == 36, "TE8 r1: a source line's record (8 taps)" );
//puncho end

//puncho - R2a (R-R2-3): what a room slot did in one block
struct sndMixRoomStatus_t
{
	int					tail;			// TailBlocksLeft of a live slot; -1: not live
	float				level;			// the outputs' mean square after the one-pole and the fade
	unsigned int		incarnation;	// the entry's
	unsigned char		drained;		// tail 0 and both filter histories below 1e-9
	unsigned char		faded;			// a forced close has reached 0
	unsigned char		reserved[2];
};
static_assert( sizeof( sndMixRoomStatus_t ) == 16, "the room status's layout (R-R2-3)" );

#if defined( USE_SOUND_MIXER )
struct sndMixFoa_t
{
	idSoundConvolver*	convolverZX[SND_MIX_MAX_ROOMS];	// twin (Z, X) FOA convolver per room slot; NULL none
	float				foaWeight[SND_MIX_MAX_ROOMS];	// [0..1] own-room 3D FOA blend weight (rho)
	float				axis[3][3];						// listener rows: forward, left, up
	unsigned char		headphones;						// 1: CIPIC-124 binaural HRTF on stereo wet bus; 0: matrix
	unsigned char		pad[3];
};
# endif

struct sndMixFrame_t					// everything one block needs; plain data, copied whole
{
	unsigned long long	sequence;		// the link's (WP-C3d), 64 bits; the mixer copies it into the status
	unsigned int		resetSerial;	// a new value: a new stream. Every voice idle, the window and the chain reset
	unsigned int		hdrSerial;		// a new value: the window reset
	int					numOut;			// 1 to 8; changes only with resetSerial
	int					lfeOut;			// the LFE's output index; -1: none
	int					wetOut[2];		// the outputs the reverb's left and right return to
	unsigned char		hdrOn;
	unsigned char		meters;			// fill the status's per-output levels
	unsigned char		reserved[2];
	unsigned int		publishUs;		// the publisher's clock, for the sink's measure of the wait; the mixer ignores it
	sndHdrParms_t		hdr;			// cleaned, with referenceDb = minTopDb + headroomDb
	sndMasterCoefs_t	master;			// prepared
	//puncho - R2a (R-R2-3): zero is the stereo decode and no room live; the members after these moved, so nothing may
	// depend on the frame's old offsets
	sndMixRoom_t		rooms[SND_MIX_MAX_ROOMS];
	unsigned char		roomDecode;		// SND_MIX_DECODE_*; another value decodes nothing
	unsigned char		roomReserved[7];
	sndVoiceCmd_t		voices[SND_MIX_MAX_VOICES];
#if defined( USE_SOUND_MIXER )
	sndMixEarly_t		early;			//puncho - TE3 (trap 11): after the commands, which stay at 552; the mixer build only
	sndMixSource_t		source[SND_MIX_SOURCE_LINES];	//puncho - TE8: after the early record, which stays at 29,224
	sndMixFoa_t			foa;			// 4-ch FOA twin convolvers, listener axis, and CIPIC-124 headphones switch
# endif
};
//puncho - DL8a (AXDL6-9): the frame's layout checked at compile time (mixhost's runtime check computes the offset it
// checks): the commands at 552, 128 of them, 29,224 B with the mixer's 224 B command and 28,200 B with the off build's
// 216 B. The guard closes with "# endif", as this header's mixer-only guards do (the hosts' class slices)
//puncho - TE3 (trap 11): the mixer build's frame gains the early record after the commands: 29,224 + 912 = 30,136 B
//puncho - TE5: 29,224 + 1,040 = 30,264 B (8-aligned); the commands stay at 552
//puncho - TE7a2b (trap 12): 29,224 + 1,112 = 30,336 B (8-aligned); the commands and the record stay where they were
//puncho - TE7a3 (trap 12): 29,224 + 1,624 = 30,848 B (8-aligned, 241 x 128); the commands and the record's start stay
//puncho - TE7a4 (trap 12): 29,224 + 1,648 = 30,872 B (8-aligned); TE7d r3: 29,224 + 1,632 = 30,856 B
//puncho - TE7e: 29,224 + 1,628 = 30,852 B, 30,856 B 8-aligned (4 B of tail padding); the record's start stays
//puncho - TE8: and the four source lines' records at 30,852: 30,852 + 4 x 420 = 32,532 B, 32,536 B 8-aligned
//puncho - TE8 r1: 8 taps a record: 30,852 + 4 x 292 = 32,020 B, 32,024 B 8-aligned
static_assert( offsetof( sndMixFrame_t, voices ) == 552 && SND_MIX_MAX_VOICES == 128 &&
			   sizeof( sndMixFrame_t::voices ) == SND_MIX_MAX_VOICES * sizeof( sndVoiceCmd_t ), "DL8a: the frame's commands" );
#if defined( USE_SOUND_MIXER )
static_assert( offsetof( sndMixFrame_t, early ) == 29224 && offsetof( sndMixFrame_t, source ) == 30852 &&
			   offsetof( sndMixFrame_t, foa ) == 32024 && sizeof( sndMixFrame_t ) == 32024 + sizeof( sndMixFoa_t ),
			   "TE3..TE8 + FOA/HRTF: the mixer build's frame layout" );
#else
static_assert( sizeof( sndMixFrame_t ) == 28200, "DL8a: the off build's frame (216 B commands)" );
# endif

struct sndMixVoiceStatus_t { unsigned int generation; float rms; unsigned char playing; unsigned char ended; unsigned char reserved[2]; };
#if defined( USE_SOUND_MIXER )
//puncho - DL6 (R-DL-11, AXDLS3-3): each slot's last consumed law pair, the command's lawEndpoint and lawSerial as the
// last consumed block carried them (a skipped publication is never one), and what this block did to an end there.
// This header's mixer-only guards close with "# endif", a space after the hash: build_tools.py and room_build.py cut the
// class text at the first end-if spelled without one, which must stay the include guard's.
#define SND_MIX_RELEASE_REFLECTED	1	// a release through the owned PCM: a reuse, a lost loop, a cut
#define SND_MIX_RELEASE_STOP		2	// an energy-law stop or pause from the applied gains over the rendered PCM
#define SND_MIX_RELEASE_WINDOW		4	// the energy law's window over a known end of file
#define SND_MIX_RELEASE_TINY		8	// a tiny end's join past it in this block
//puncho - DL6 r2 (AXDL6-3, -4): TINY is every end-of-file join past its last live frame (a late law or a raised pitch too);
// DECLICK marks each slot the old stream played into its last block where a cut declicks that stream's output
#define SND_MIX_RELEASE_DECLICK		16
//puncho - DL6 r3 (AXDL6R-1): a room an energy-law path fed keeps that provenance per incarnation until its convolver tail
// and filter history drain, so a block its return plays into counts as the energy law's for a cut or a restart.
// AXDL6R-3: an end of file during a stop, a pause or an end window continues that release's phase across the
// reflected PCM to its own frame 131; AXDL6R-2: a tapped path reflects only the tap frames kept contiguous
struct sndMixLawStatus_t { unsigned int serial; unsigned char endpoint; unsigned char release; unsigned char reserved[2]; };
static_assert( sizeof( sndMixLawStatus_t ) == 8, "DL6: the law status's layout" );

// One slot's applied state after the last Block (idSoundMixer::Probe): its cursor, gains and law, for DL6's and DL7's hosts
struct sndMixProbe_t
{
	unsigned long long	position;		// the voice's cursor, 32.32 within its sample
	unsigned int		generation;
	unsigned int		lawSerial;
	float				dryGain[2][SND_MIX_MAX_OUT];	// the applied products, 0 after a last block
	float				sendGain;
	float				coupledGain;
	float				filterCoef;
	unsigned int		ownIncarnation;
	unsigned int		coupledIncarnation;
	unsigned char		lawEndpoint;
	unsigned char		sendSlots;
	unsigned char		tap;
	unsigned char		inLoop;
	unsigned char		active;
	unsigned char		ended;
	unsigned char		eofOn;
	unsigned char		lawRelease;
	//puncho - DL8b2 (AXDL6-7): at the probe's end. While ProbeFirst is on, the slot's first applied values in that Block,
	// taken on the mixer's thread before its mix: each path's gain at frame 0 (SndVoice_PathsAt's: the dry products, the
	// own and coupled sends on their old and new rows) and the one-pole's coefficient there (SndVoice_Filter's frame 0).
	// firstKept 0: the slot was not mixed in that Block, or ProbeFirst is off. The gains above are the last applied
	sndVoicePaths_t		first;
	float				firstFilterCoef;
	unsigned char		firstKept;
	unsigned char		firstReserved[3];
};

//puncho - DL6 r3 (AXDL6R-4): a restart's or shutdown's closing request on the hardware's gate (MX_SoundHardware: 0 open,
// 1 closed), counted from its own claim, never from pulls read before it: 2 asked; 3 claimed by the pull that plays
// idSoundMixer::Declick in place of a Block; 4 that buffer submitted (the sink's serial callback came back after its
// SubmitSourceBuffer); 5 drained (a pass ran after that submission). Every other pull while closed plays zeros
//puncho - DL8b2 (AXDL6R2-1): 4 and 5 are now the sink's own witness of the claimed buffer (SND_MIX_CLOSE_*, read through
// idSoundMixer::GateSink), never later pulls: 4 its SubmitSourceBuffer succeeded, 5 OnBufferEnd came for it (or the claim
// played nothing to drain); 6 its submission failed: no fade reached the device, nothing to wait for
#define SND_MIX_GATE_ASKED			2
#define SND_MIX_GATE_CLAIMED		3
#define SND_MIX_GATE_SUBMITTED		4
#define SND_MIX_GATE_DRAINED		5
#define SND_MIX_GATE_REFUSED		6
#define SND_MIX_GATE_WAIT_US		100000	// the wait's limit from the request, for a sink that stopped pulling
//puncho - DL8b2 (AXDL6R2-1): the claimed buffer as the sink saw it: 1 filled by the claiming pull, 2 its submission
// succeeded, 3 its submission failed, 4 played (OnBufferEnd for it); 0 none. Reset at each request, before the gate asks
#define SND_MIX_CLOSE_NONE			0
#define SND_MIX_CLOSE_CLAIMED		1
#define SND_MIX_CLOSE_SUBMITTED		2
#define SND_MIX_CLOSE_REFUSED		3
#define SND_MIX_CLOSE_PLAYED		4
# endif

struct sndMixStatus_t					// what one block did; plain data, copied whole
{
	unsigned long long	sequence;		// the frame's
	unsigned int		blocks;			// blocks since the last reset
	int					voicesMixed;
	int					voicesSkipped;	// voices left out by the source-channel budget, last blocks included
	float				sceneDb;		// the window's reading of this block; SND_HDR_SILENT: nothing
	float				windowTopDb;
	float				windowFactor;
	sndMasterInfo_t		master;
	float				outRms[SND_MIX_MAX_OUT];	// when frame.meters
	float				outPeak[SND_MIX_MAX_OUT];
	unsigned int		blockUs;		// the caller's fields from here: the mixer does not touch them
	unsigned int		maxBlockUs;
	unsigned int		lateBlocks;
	unsigned int		waitUs;
	//puncho - R2a (R-R2-3): the mixer's again from here; the room part sits apart from the bytes up to blockUs,
	// so today's status records and digests keep their layout
	sndMixRoomStatus_t	rooms[SND_MIX_MAX_ROOMS];
	sndMixVoiceStatus_t	voices[SND_MIX_MAX_VOICES];
#if defined( USE_SOUND_MIXER )
	sndMixLawStatus_t	law[SND_MIX_MAX_VOICES];	//puncho - DL6 (R-DL-11, AXDLS3-3): mixer only, at the end (DR-586)
# endif
};

//puncho - R2a (R-R2-10, R-R2-51): plain room helpers, static inline and before the class, outside the hosts' class
// slices. The listener's frame is x forward, y left, z up; a set is encode[ output a, b ][ ACN W Y Z X ].

// The one sanitiser of a room's filter coefficient, the mixer's and the pool's: a broken value neither muffles nor hangs.
static inline float SndRoom_CleanFilter( float c )
{
	if ( !isfinite( c ) )
	{
		return 1.0f;
	}
	return c <= SND_MIX_MIN_FILTER_COEF ? SND_MIX_MIN_FILTER_COEF : c > 1.0f ? 1.0f : c;
}

// own: a to the left, b to the right; else a and b alpha either side of the direction u, alpha held to 0 .. pi / 2.
static inline void SndRoom_Encode( const float u[3], float alpha, int own, float encode[2][4] )
{
	if ( own )
	{
		for ( int o = 0; o < 2; o++ )
		{
			encode[o][0] = 1.0f;
			encode[o][1] = o == 0 ? 1.0f : -1.0f;
			encode[o][2] = encode[o][3] = 0.0f;
		}
		return;
	}
	alpha = !( alpha > 0.0f ) ? 0.0f : alpha > 1.57079633f ? 1.57079633f : alpha;
	const float beta = ( 1.0f + cosf( alpha ) ) * 0.5f, gamma = sinf( alpha );
	// Lengths in double (DR-485, AXR2S-4), so no finite u under- or overflows; the fallback only at exactly vertical.
	// r3 (DR-488, AXR2S2-5): the contract is restricted to the engine's denormals-are-zero: a horizontal component that
	// is zero or subnormal counts as 0 in every float mode, so a horizontal part of such components is vertical.
	// r4 (DR-489, AXR2S3-3): the rule is x's and y's only; z is widened from its bits, a subnormal z kept exactly
	// even where denormals-are-zero would read it as 0.
	double c[3];
	for ( int i = 0; i < 2; i++ )
	{
		c[i] = fabsf( u[i] ) < FLT_MIN ? 0.0 : (double)u[i];
	}
	unsigned int zBits;
	memcpy( &zBits, &u[2], sizeof( zBits ) );
	const double zMagnitude = ( zBits & 0x7f800000u ) == 0 ? ldexp( (double)( zBits & 0x007fffffu ), -149 ) : fabs( (double)u[2] );
	c[2] = zBits & 0x80000000u ? -zMagnitude : zMagnitude;
	double x = 1.0, y = 0.0, z = 0.0;
	const double length = sqrt( c[0] * c[0] + c[1] * c[1] + c[2] * c[2] );
	if ( isfinite( length ) && length > 0.0 )
	{
		x = c[0] / length; y = c[1] / length; z = c[2] / length;
	}
	// v = normalize( up x u ), to the left of u; ( 0, 1, 0 ) when u is vertical
	double vx = 0.0, vy = 1.0;
	const double across = sqrt( x * x + y * y );
	if ( across > 0.0 )
	{
		vx = -y / across; vy = x / across;
	}
	for ( int o = 0; o < 2; o++ )
	{
		const float side = o == 0 ? gamma : -gamma;
		encode[o][0] = 1.0f;
		encode[o][1] = (float)( beta * y + side * vy );
		encode[o][2] = (float)( beta * z );
		encode[o][3] = (float)( beta * x + side * vx );
	}
}

// The decoder's output power for independent unit signals on a and b.
static inline float SndRoom_DecodedPower( const float encode[2][4], int decode )
{
	float power = 0.0f;
	for ( int o = 0; o < 2; o++ )
	{
		if ( decode == SND_MIX_DECODE_STEREO )
		{
			const float left = 0.5f * ( encode[o][0] + encode[o][1] ), right = 0.5f * ( encode[o][0] - encode[o][1] );
			power += left * left + right * right;
		}
		else if ( decode == SND_MIX_DECODE_MONO )
		{
			const float mono = 0.7071f * encode[o][0];
			power += mono * mono;
		}
	}
	return power;
}

// Scales a set to the own set's power under that decoder; a set of power 0 stays 0.
static inline void SndRoom_Normalize( float encode[2][4], int decode )
{
	const float own[2][4] = { { 1.0f, 1.0f, 0.0f, 0.0f }, { 1.0f, -1.0f, 0.0f, 0.0f } };
	const float power = SndRoom_DecodedPower( encode, decode );
	if ( !( power > 0.0f ) || !isfinite( power ) )
	{
		return;
	}
	const float scale = sqrtf( SndRoom_DecodedPower( own, decode ) / power );
	for ( int o = 0; o < 2; o++ )
	{
		for ( int k = 0; k < 4; k++ )
		{
			encode[o][k] *= scale;
		}
	}
}

// rho * own + ( 1 - rho ) * other; the caller normalises.
static inline void SndRoom_Mix( const float own[2][4], const float other[2][4], float rho, float out[2][4] )
{
	for ( int o = 0; o < 2; o++ )
	{
		for ( int k = 0; k < 4; k++ )
		{
			out[o][k] = rho * own[o][k] + ( 1.0f - rho ) * other[o][k];
		}
	}
}

//puncho start - TE3 (TE-DESIGN D5, D6, traps 2, 8, 13): the plain rules sndMixEarly_t is made and played by. The main
// thread fills a set with SndMixEarly_Fill (snd_reverb.cpp's UpdateListenerEchoes) and the mixer splits its tap line's
// input with SndMixEarly_Split, so the offline test runs both as they are. Doubles inside, math.h only

// One block through the IR builder's band sections, in its own form and per-section order (snd_irbuilder.cpp,
// NextPartition): band 0 through sections 0-1 (low pass 800 Hz), band 1 through 2-5 (800 to 8,000 Hz), band 2 through
// 6-7 (high pass 8,000 Hz); state is the sections' own, carried from block to block
static inline void SndMixEarly_Split( const float b[SND_MIX_EARLY_SECTIONS][3], const float a[SND_MIX_EARLY_SECTIONS][2],
									  float state[SND_MIX_EARLY_SECTIONS][2], const float* in, float* const bands[3], int count )
{
	for ( int band = 0; band < 3; band++ )
	{
		const int first = band == 0 ? 0 : band == 1 ? 2 : 6;
		const int last = first + ( band == 1 ? 4 : 2 );
		float* const out = bands[band];
		for ( int i = 0; i < count; i++ )
		{
			float value = in[i];
			for ( int s = first; s < last; s++ )
			{
				const float output = b[s][0] * value + state[s][0];
				state[s][0] = b[s][1] * value - a[s][0] * output + state[s][1];
				state[s][1] = b[s][2] * value - a[s][1] * output;
				value = output;
			}
			out[i] = value;
		}
	}
}

// The bands as the line plays them (SndMixEarly_Bands): corr[ j ][ k ][ SND_MIX_EARLY_CORR + d ] is the sum over m of
// h_j[ m ] h_k[ m - d ], h the three bands' responses to a unit impulse through those sections (1,024 samples: the 800 Hz
// pair's slowest pole falls by e every 23), for lags d of -SND_MIX_EARLY_CORR to SND_MIX_EARLY_CORR (past them the bands'
// correlations are under 1e-3 of their energies). A band's noise of bin energy e plays 2 pi e corr[ b ][ b ][ 0 lag ]
// (snd_irbuilder.cpp:335-338: unit-variance noise at sqrt( 2 pi power ) through the band). A tap's three bands are one
// impulse, so it also plays their cross terms (the Butterworth bands meet in phase at 800 and 8,000 Hz: a tap flat across
// the bands plays about 1 dB over the sum of its bands); two taps a few samples apart play theirs (the series up and down a
// room, or two walls at one distance, arrive together); and the line reads each at a fractional delay by linear
// interpolation, which takes up to 5.6 dB of the high band at a fraction of 0.5 (SndMixEarly_Cross)
#define SND_MIX_EARLY_CORR			160
struct sndMixEarlyBands_t
{
	double				corr[3][3][2 * SND_MIX_EARLY_CORR + 1];
	//puncho - TE7a2b (D8): each band's response to a unit impulse, the first SND_MIX_EARLY_SPREAD samples after 3 zeros and
	// before 3 (the 4-point read's reach either side): a tap's played energy by bin is read off the line's own response
	// (SndMixEarly_Response), not off the correlations, which hold no time
	double				response[3][SND_MIX_EARLY_SPREAD + 6];
};
static inline void SndMixEarly_Bands( const float b[SND_MIX_EARLY_SECTIONS][3], const float a[SND_MIX_EARLY_SECTIONS][2], sndMixEarlyBands_t& out )
{
	float state[SND_MIX_EARLY_SECTIONS][2];
	float in[64], low[64], mid[64], high[64];
	float* const bands[3] = { low, mid, high };
	float h[3][1024];
	memset( state, 0, sizeof( state ) );
	for ( int start = 0; start < 1024; start += 64 )
	{
		for ( int i = 0; i < 64; i++ )
		{
			in[i] = start + i == 0 ? 1.0f : 0.0f;
		}
		SndMixEarly_Split( b, a, state, in, bands, 64 );
		for ( int j = 0; j < 3; j++ )
		{
			memcpy( h[j] + start, bands[j], 64 * sizeof( float ) );
		}
	}
	//puncho - TE3r1: AXTE3P-3: the responses once in double, and each pair's sums once: corr[ k ][ j ][ -d ] is the sum of
	// corr[ j ][ k ][ d ]'s products, term for term in the same order, so the table is bit-equal to the full loop's in half
	// its work (36 KB of stack, the main thread's, once a process)
	double hd[3][1024];
	for ( int j = 0; j < 3; j++ )
	{
		for ( int m = 0; m < 1024; m++ )
		{
			hd[j][m] = h[j][m];
		}
	}
	for ( int j = 0; j < 3; j++ )
	{
		for ( int k = j; k < 3; k++ )
		{
			for ( int d = ( k == j ? 0 : -SND_MIX_EARLY_CORR ); d <= SND_MIX_EARLY_CORR; d++ )
			{
				double sum = 0.0;
				for ( int m = d > 0 ? d : 0; m < 1024 && m - d < 1024; m++ )
				{
					sum += hd[j][m] * hd[k][m - d];
				}
				out.corr[j][k][SND_MIX_EARLY_CORR + d] = sum;
				out.corr[k][j][SND_MIX_EARLY_CORR - d] = sum;
			}
		}
	}
	//puncho - TE7a2b (D8): the same responses, the spread's, padded with the read's reach
	memset( out.response, 0, sizeof( out.response ) );
	for ( int j = 0; j < 3; j++ )
	{
		memcpy( out.response[j] + 3, hd[j], SND_MIX_EARLY_SPREAD * sizeof( double ) );
	}
}

// corr at lag d, 0 past the table
static inline double SndMixEarly_Corr( const sndMixEarlyBands_t& bands, const int j, const int k, const int d )
{
	return ( d < -SND_MIX_EARLY_CORR || d > SND_MIX_EARLY_CORR ) ? 0.0 : bands.corr[j][k][SND_MIX_EARLY_CORR + d];
}

//puncho start - TE5 (TE3's doubt): the line's read is a 4-point cubic, Catmull-Rom (the cubic Hermite with central
// tangents), in place of TE3's linear one, whose top band swings up to 5.6 dB with the fraction as a tap glides. A delay
// d of whole part w and fraction frac reads x( n - d ) = w0 x[ i - 1 ] + w1 x[ i ] + w2 x[ i + 1 ] + w3 x[ i + 2 ] with
// i = n - w - 1; frac 0 reads x[ i + 1 ] = x( n - w ) exactly. The mixer (SndMix_LineRead) and the fill's model of it
// (SndMixEarly_Cross) take these same float weights
static inline void SndMixEarly_Weights( const float frac, float w[4] )
{
	w[0] = frac * frac * ( 0.5f * frac - 0.5f );
	w[1] = frac * ( frac * ( -1.5f * frac + 2.0f ) + 0.5f );
	w[2] = frac * frac * ( 1.5f * frac - 2.5f ) + 1.0f;
	w[3] = frac * ( frac * ( -0.5f * frac + 1.0f ) - 0.5f );
}

// The weights' products of two reads by the lag they add: share[ s + 3 ] = sum of wt[ p ] wu[ q ] over p - q = s
static inline void SndMixEarly_Shares( const float wt[4], const float wu[4], double share[7] )
{
	for ( int s = 0; s < 7; s++ )
	{
		share[s] = 0.0;
	}
	for ( int p = 0; p < 4; p++ )
	{
		for ( int q = 0; q < 4; q++ )
		{
			share[p - q + 3] += (double)wt[p] * wu[q];
		}
	}
}

// band j read at lag wu - wt against band k, by the shares of the two reads' weights
static inline double SndMixEarly_CrossAt( const sndMixEarlyBands_t& bands, const int j, const int k, const int lag, const double share[7] )
{
	double sum = 0.0;
	for ( int s = -3; s <= 3; s++ )
	{
		sum += share[s + 3] * SndMixEarly_Corr( bands, j, k, lag + s );
	}
	return sum;
}
//puncho end

// What two of the line's reads share: band j of a tap at delay dt with band k of a tap at du (the same tap: its bands'
// played energies and cross terms). The line reads x( n - d ) = keep h[ n - w ] + frac h[ n - w - 1 ] with w the float
// delay's truncation and frac the rest (SndMix_LineTap)
//puncho - TE5: by the 4-point read's weights (SndMixEarly_Weights): the sum over p, q of wt[ p ] wu[ q ] corr( lag + p - q )
static inline double SndMixEarly_Cross( const sndMixEarlyBands_t& bands, const int j, const int k, const float dt, const float du )
{
	const int wt = (int)dt, wu = (int)du;
	float at[4], au[4];
	SndMixEarly_Weights( dt - (float)wt, at );
	SndMixEarly_Weights( du - (float)wu, au );
	double share[7];
	SndMixEarly_Shares( at, au, share );
	return SndMixEarly_CrossAt( bands, j, k, wu - wt, share );
}

//puncho start - TE7a2b (TE7-DESIGN D8): the taps' played energy by bin, read off the line's own response
/*
SndMixEarly_Response: a tap's two ears as the line plays them for a unit impulse into it: its bands' responses (the first
SND_MIX_EARLY_SPREAD samples) read at its delay by the 4-point weights, times its six gains. y[ o ][ i ] is the output's
sample first + i, first = (int)delay - 1 the return. Summed over every sample its square is SetEnergy's own term for the tap
(to the spread's 2.4e-5), the square of several taps' sum is SetEnergy's with their cross terms, and summed over a bin's
samples it is what the line plays in that bin. It is continuous in the delay (the 4-point weights at a fraction of 1 read
what the next whole delay's read at 0), so the bins' shares are soft as D8 asks: a tap is split across an edge as the line
plays it (its low band 10 to 44 samples past its delay), and two coherent taps near an edge put their cross term where it
sounds, the high bands cancelling before the edge and the low bands adding after it, which no share of a tap's own
energy places (D8's linear split within 1 ms of the edge put tester2's points 24 units off a probe up to 3.7 dB off a bin)
TE7e: SetEnergy (the one-cut law's measure of a whole set) is gone with that law
*/
static inline int SndMixEarly_Response( const sndMixEarlyBands_t& bands, const sndMixEarlyTap_t& tap, float y[2][SND_MIX_EARLY_REACH] )
{
	const int whole = (int)tap.delay;
	float weight[4];
	SndMixEarly_Weights( tap.delay - (float)whole, weight );
	const double w0 = weight[0], w1 = weight[1], w2 = weight[2], w3 = weight[3];
	double read[3][SND_MIX_EARLY_REACH];
	for ( int b = 0; b < 3; b++ )
	{
		// sample i reads band b's response at i - 3 .. i: the padded table's i .. i + 3
		const double* const h = bands.response[b];
		for ( int i = 0; i < SND_MIX_EARLY_REACH; i++ )
		{
			read[b][i] = w0 * h[i] + w1 * h[i + 1] + w2 * h[i + 2] + w3 * h[i + 3];
		}
	}
	for ( int o = 0; o < 2; o++ )
	{
		const double g0 = tap.gain[o][0], g1 = tap.gain[o][1], g2 = tap.gain[o][2];
		for ( int i = 0; i < SND_MIX_EARLY_REACH; i++ )
		{
			y[o][i] = (float)( g0 * read[0][i] + g1 * read[1][i] + g2 * read[2][i] );
		}
	}
	return whole - 1;
}

//puncho start - TE7b r1: AXTE7A2B-O-1: output sample n's share of the bins (D8's soft binning). Within SND_MIX_EARLY_EDGE of the
// edge between bins j - 1 and j it is shared linearly, *later = ( n - 441 j + EDGE + 0.5 ) / ( 2 EDGE ) to j and the rest to j - 1;
// elsewhere it is its own bin's whole (*later 0). Returns the earlier bin. Bin 0's start is no edge (no tap plays under 2 ms)
static inline int SndMixEarly_SoftBin( const int n, double* later )
{
	const int k = n / SND_CONV_BLOCK;
	const int into = n - k * SND_CONV_BLOCK;
	if ( into < SND_MIX_EARLY_EDGE && k > 0 )
	{
		*later = ( into + SND_MIX_EARLY_EDGE + 0.5 ) / ( 2.0 * SND_MIX_EARLY_EDGE );
		return k - 1;
	}
	*later = into >= SND_CONV_BLOCK - SND_MIX_EARLY_EDGE ? ( into - ( SND_CONV_BLOCK - SND_MIX_EARLY_EDGE ) + 0.5 ) / ( 2.0 * SND_MIX_EARLY_EDGE ) : 0.0;
	return k;
}
//puncho end

//puncho start - TE7b r1: AXTE7A2B-O-1: one tap's own energy in each bin 0..SND_MIX_EARLY_NEAR_BINS-1, the mean of the two ears:
// its response as the line plays it (SndMixEarly_Response: its bands' spread past its delay, their cross terms with each
// other, the read's loss), each sample shared among the bins by SndMixEarly_SoftBin. TE7a2b measured the bins on the taps'
// summed response (SndMixEarly_BinTaps, below): exact as played, but the cross terms between taps change faster than a step
// can follow (two taps passing within 3 samples of each other swing their sum 3 dB as the high bands meet and part), and the
// hold chased them: tap levels stepped up to 25 dB and h_k 0.27 between points 0.25 units apart. The bins now take each tap's
// own energy; what the taps' coherence adds or takes plays as it falls, as it does in a real room: each bin as heard is off
// its target by its taps' cross terms (up to 3.9 dB a bin, 2.6 dB on the first 80 ms, at rig162's probes; TE7b-report.md,
// Round 1). Carrying their sum in lambda kept the 80 ms but moved h_k up to 1.18 a step: not taken. s_acousticEarlyEchoesSmooth 0
// measures the bins on the taps' summed response again (SndMixEarly_BinTaps, hard: TE7b's, exact as played), the director's A/B.
// OwnBinsOf takes a response already made
static inline void SndMixEarly_OwnBinsOf( const float y[2][SND_MIX_EARLY_REACH], const int first, double own[SND_MIX_EARLY_BINS] )
{
	for ( int k = 0; k < SND_MIX_EARLY_BINS; k++ )
	{
		own[k] = 0.0;
	}
	//puncho - TE7b r2: AXTE7B-P-1: the bin and the place in it stepped along the tap's contiguous span (one division a tap, not
	// one a sample); the shares are SndMixEarly_SoftBin's, expression for expression, so the sums are byte-equal
	const int start = first < 0 ? -first : 0;
	int bin = ( first + start ) / SND_CONV_BLOCK;
	int into = first + start - bin * SND_CONV_BLOCK;
	for ( int i = start; i < SND_MIX_EARLY_REACH; i++ )
	{
		const double e = 0.5 * ( (double)y[0][i] * y[0][i] + (double)y[1][i] * y[1][i] );
		double later;
		int k;
		if ( into < SND_MIX_EARLY_EDGE && bin > 0 )
		{
			later = ( into + SND_MIX_EARLY_EDGE + 0.5 ) / ( 2.0 * SND_MIX_EARLY_EDGE );
			k = bin - 1;
		}
		else
		{
			later = into >= SND_CONV_BLOCK - SND_MIX_EARLY_EDGE ? ( into - ( SND_CONV_BLOCK - SND_MIX_EARLY_EDGE ) + 0.5 ) / ( 2.0 * SND_MIX_EARLY_EDGE ) : 0.0;
			k = bin;
		}
		if ( ++into == SND_CONV_BLOCK )
		{
			into = 0;
			bin++;
		}
		if ( k < SND_MIX_EARLY_BINS )
		{
			own[k] += e * ( 1.0 - later );
		}
		if ( k + 1 < SND_MIX_EARLY_BINS )
		{
			own[k + 1] += e * later;
		}
	}
}
static inline void SndMixEarly_OwnBins( const sndMixEarlyBands_t& bands, const sndMixEarlyTap_t& tap, double own[SND_MIX_EARLY_BINS] )
{
	float y[2][SND_MIX_EARLY_REACH];
	const int first = SndMixEarly_Response( bands, tap, y );
	SndMixEarly_OwnBinsOf( y, first, own );
}
//puncho - TE7b r1: AXTE7A2B-O-1: TE7a2b's measure, kept for s_acousticEarlyEchoesSmooth 0 (as it was)
//puncho - TE7a3 (D8): OwnBinsOf, OwnBins and BinTaps take bins 0..SND_MIX_EARLY_BINS-1 (160 ms), the late bins too
// The taps' energy in each bin 0..SND_MIX_EARLY_BINS-1 (the mean of the two ears, its cross terms and all), each
// tap's response (SndMixEarly_Response, from first[ t ]) times scale[ t ] (0: silent, skipped): what the line plays there
// for a unit impulse. A bin's samples are summed over the span its taps reach, no further
static inline void SndMixEarly_BinTaps( const float response[][2][SND_MIX_EARLY_REACH], const int* first, const double* scale, const int count,
										double energy[SND_MIX_EARLY_BINS] )
{
	for ( int k = 0; k < SND_MIX_EARLY_BINS; k++ )
	{
		const int from = k * SND_CONV_BLOCK, to = from + SND_CONV_BLOCK;
		double sum[2][SND_CONV_BLOCK];
		int low = to, high = from;
		for ( int t = 0; t < count; t++ )
		{
			const int a = first[t] > from ? first[t] : from;
			const int b = first[t] + SND_MIX_EARLY_REACH < to ? first[t] + SND_MIX_EARLY_REACH : to;
			if ( a >= b || scale[t] == 0.0 )
			{
				continue;
			}
			// the span widened to take this tap, what it gains zeroed before anything is added into it
			if ( low >= high )
			{
				low = high = a;
			}
			for ( int n = a; n < low; n++ )
			{
				sum[0][n - from] = sum[1][n - from] = 0.0;
			}
			for ( int n = high; n < b; n++ )
			{
				sum[0][n - from] = sum[1][n - from] = 0.0;
			}
			low = a < low ? a : low;
			high = b > high ? b : high;
			const float* const y0 = response[t][0] + ( a - first[t] );
			const float* const y1 = response[t][1] + ( a - first[t] );
			for ( int n = 0; n < b - a; n++ )
			{
				sum[0][a - from + n] += scale[t] * y0[n];
				sum[1][a - from + n] += scale[t] * y1[n];
			}
		}
		double squares = 0.0;
		for ( int n = low; n < high; n++ )
		{
			squares += sum[0][n - from] * sum[0][n - from] + sum[1][n - from] * sum[1][n - from];
		}
		energy[k] = 0.5 * squares;
	}
}

//puncho end

// One partition of P's stored response (snd_irbuilder.cpp's decode, as the convolver loads it) as roomEarly counts its
// energy: both ears' squares over 2. Bin k's M_k is partition k's (snd_reverb.cpp decodes them once a room at the load)
static inline double SndMixEarly_BinEnergy( const float* left, const float* right )
{
	double sum = 0.0;
	for ( int i = 0; i < SND_CONV_BLOCK; i++ )
	{
		sum += (double)left[i] * left[i] + (double)right[i] * right[i];
	}
	return 0.5 * sum;
}
//puncho end

// One baked tap as the fill reads it: snd_acousticfile.h's sndBakeEchoTap_t with its chain's planes looked up
struct sndMixEchoIn_t
{
	double				plane[3][4];	// the chain's distinct planes in bounce order: unit normal, then normal . x on it
	double				length;			// the path at its probe, units
	double				energy[3];		// the bake's after its match, the shapes' unit (0 dB is 4 pi E = 1)
	int					order;			// reflections, 1 to 64
	int					series;			// 1: planes 0 and 1 alternate (SND_ECHO_SERIES); else bounce k is plane k
	//puncho - TE5 (traps 3, 4)
	int					chain[4];		// its identity: the chain's plane ids (-1 past its kind's), then kind | order << 8
	int					unseen;			// 1: not seen at his point (an order-1 tap whose wall he cannot see or has ended): silent
};

//puncho start - TE5 (trap 2): a tap's amplitude factor by its delay at the listener's point, samples (the constants above)
//puncho - TE7a3 (D7): late: a version 2 set's fade (SND_MIX_LATE_FADE_FROM .. _TO) in place of window A's
//puncho - TE7e: that fade alone (window A's, 50 to 70 ms, was a version 1 set's)
static inline double SndMixEarly_DelayFade( const double delay )
{
	const double from = SND_MIX_LATE_FADE_FROM, to = SND_MIX_LATE_FADE_TO;
	if ( !( delay > SND_MIX_EARLY_FLOOR ) || !( delay < to ) )
	{
		return 0.0;
	}
	if ( delay < SND_MIX_EARLY_FLOOR_FULL )
	{
		return ( delay - SND_MIX_EARLY_FLOOR ) / ( SND_MIX_EARLY_FLOOR_FULL - SND_MIX_EARLY_FLOOR );
	}
	if ( delay > from )
	{
		return ( to - delay ) / ( to - from );
	}
	return 1.0;
}

// trap 3: the taps' keys, on the main thread. A tap whose chain was in the last set made keeps that tap's key; any other
// takes the next (never 0). The memo is the last set's chains and keys; count 0 (a new serial) gives every tap a new key
//puncho start - TE5r2: AXTE5P-2 (Carbon): the last set's chains alone forgot a probe's own taps across one set of its
// neighbour's: a bounce A -> B -> A over the probes' bisector (Reverb_FirstClearProbe has no hysteresis), or B made and
// never mixed above 100 updates a second, gave A's unshared chains new keys, so the line crossed them over against
// themselves (on te_big up to 56 of its 64 line taps live), and dropped their seen verdicts with them. The memo now keeps
// SND_MIX_EARLY_KEYS chains, the line's pool (SND_MIX_LINE_TAPS, asserted in snd_mixer.cpp): a chain met again is
// updated in place (its key, its verdict and the set it was last in, used), a chain not met takes a free entry or the
// oldest one no tap of this set holds (with at most SND_MIX_EARLY_TAPS taps a set there is always one). Every chain a line
// tap can still hold under the serial keeps its key. The order-1 seen test's verdicts (snd_reverb.cpp) live in the same
// entries, so a chain's key and its verdict are kept and dropped together; count 0 forgets both (a new serial,
// ForgetEchoes). SndMixEarly_Keys gives each tap its entry
#define SND_MIX_EARLY_KEYS			( 2 * SND_MIX_EARLY_TAPS )
struct sndMixEarlyKeys_t
{
	int					chain[SND_MIX_EARLY_KEYS][4];
	unsigned int		key[SND_MIX_EARLY_KEYS];
	unsigned int		used[SND_MIX_EARLY_KEYS];		// the stamp of the last set it was in
	float				seenAt[SND_MIX_EARLY_KEYS][3];	// where its verdict was proved (snd_reverb.cpp's echoSeenAt)
	float				seenOffset[SND_MIX_EARLY_KEYS];	// the surface it plays off, units behind its plane
	unsigned char		seenVerdict[SND_MIX_EARLY_KEYS];	// SND_MIX_EARLY_SEEN, _HIDDEN, _OFF; 0 never proved
	int					count;			// entries in use, 0 .. SND_MIX_EARLY_KEYS
	unsigned int		last;			// the last key given
	unsigned int		stamp;			// the last set's (never 0)
};
static inline void SndMixEarly_Keys( sndMixEarlyKeys_t& memo, const sndMixEchoIn_t* taps, int numTaps, unsigned int* keys, int* entries )
{
	const int count = numTaps < 0 ? 0 : numTaps > SND_MIX_EARLY_TAPS ? SND_MIX_EARLY_TAPS : numTaps;
	int filled = memo.count < 0 ? 0 : memo.count > SND_MIX_EARLY_KEYS ? SND_MIX_EARLY_KEYS : memo.count;
	memo.stamp++;
	if ( memo.stamp == 0u )
	{
		memset( memo.used, 0, sizeof( memo.used ) );		// after 2^32 sets: the order restarts, every entry as old
		memo.stamp = 1u;
	}
	//puncho start - TE5r3: AXTE5M-R1-1 (Neon): every hit first, then the misses. TE5r2 took the taps in one pass, so with
	// the memo full a miss at tap t could evict the entry a later tap of the same set was about to hit (taken guarded only
	// the taps before t): one new chain ahead of 31 resident ones dropped all 31 keys and verdicts in a cascade, and te_big's
	// walks lost resident chains on 36 steps. Now every chain of the set already in the memo is taken (and its used
	// stamped) before any miss looks for an entry, so a miss evicts only an entry no tap of this set holds
	bool taken[SND_MIX_EARLY_KEYS] = {};
	for ( int t = 0; t < count; t++ )
	{
		const int* const chain = taps[t].chain;
		int e = -1;
		for ( int u = 0; u < filled && e < 0; u++ )
		{
			const int* const c = memo.chain[u];
			e = ( !taken[u] && c[0] == chain[0] && c[1] == chain[1] && c[2] == chain[2] && c[3] == chain[3] ) ? u : -1;
		}
		entries[t] = e;
		if ( e >= 0 )
		{
			taken[e] = true;
			memo.used[e] = memo.stamp;
			keys[t] = memo.key[e];
		}
	}
	for ( int t = 0; t < count; t++ )
	{
		if ( entries[t] >= 0 )
		{
			continue;
		}
		int e = -1;
		if ( filled < SND_MIX_EARLY_KEYS )
		{
			e = filled++;
		}
		else
		{
			for ( int u = 0; u < SND_MIX_EARLY_KEYS; u++ )
			{
				e = ( !taken[u] && ( e < 0 || memo.used[u] < memo.used[e] ) ) ? u : e;
			}
		}
		memcpy( memo.chain[e], taps[t].chain, sizeof( memo.chain[e] ) );
		memo.last = ( memo.last + 1u == 0u ) ? 1u : memo.last + 1u;
		memo.key[e] = memo.last;
		memset( memo.seenAt[e], 0, sizeof( memo.seenAt[e] ) );
		memo.seenOffset[e] = 0.0f;
		memo.seenVerdict[e] = 0;
		taken[e] = true;
		memo.used[e] = memo.stamp;
		keys[t] = memo.key[e];
		entries[t] = e;
	}
	//puncho end
	memo.count = filled;
}
//puncho end

// trap 4: an order-1 tap at the listener's point reflects at the foot of L on its plane. The game proves it there as the
// bake proved it at the probe (acoustic_echoes.cpp, Echo_Ring): the ring of points around the foot in the plane, each
// traced from L (SndMixEarly_SeenRay, SndMixEarly_SeenPoint); fewer than SND_MIX_EARLY_SEEN_MIN clear is unseen
//puncho start - TE5r1: AXTE5C-1 (DR-711): TE5's single point ray reached 4 units past the plane and took any first hit
// short of it as a blocker: on tester2's walk 147 of its 158 drops were real walls, set back 16 units (123), covered by
// a parallel surface 9 to 25 units nearer (9), or behind a 4 to 16 unit trim or lip (12); 11 were the phantoms it is for.
// (a) Each ray reaches SND_MIX_EARLY_SEEN_PAST (24) units past the plane, and a first hit on a surface parallel to it (its
// normal within SND_MIX_EARLY_SEEN_PARALLEL of the plane's, facing him), at most 24 units behind the plane or
// SND_MIX_EARLY_SEEN_FRONT (32) in front, is the wall: clear, at that offset. The tap then plays off that surface: its
// plane is moved by the median offset of its clear points (SndMixEarly_SeenOffset), so its path is longer by twice a
// recess and shorter by twice a covering. (b) The ring: the centre, four at 16 units on the plane's axes, four at 32 on
// its diagonals (the bake's echoRing, in its basis, Echo_PlaneBasis), so a trim or lip that crosses a few rays does not
// hide the wall; a wall that has ended a few units past the foot leaves most of them with nothing to hit
#define SND_MIX_EARLY_SEEN_PAST		24.0
#define SND_MIX_EARLY_SEEN_FRONT	32.0
//puncho - TE5r2 (the director's, DR-712): 0.99 -> 0.95, so the hall floor under tester2's gently sloped terrain (its
// normals 0.98 of the floor's plane) is the floor, not a blocker: about 18 degrees off parallel still counts as the wall
#define SND_MIX_EARLY_SEEN_PARALLEL	0.95
#define SND_MIX_EARLY_SEEN_RING		9
#define SND_MIX_EARLY_SEEN_MIN		5		// the bake's ECHO_RING_MIN
enum { SND_MIX_EARLY_SEEN = 1, SND_MIX_EARLY_HIDDEN = 2, SND_MIX_EARLY_OFF = 3 };
static const double sndMixEarlyRing[SND_MIX_EARLY_SEEN_RING][2] =
{
	{ 0.0, 0.0 },
	{ 16.0, 0.0 }, { -16.0, 0.0 }, { 0.0, 16.0 }, { 0.0, -16.0 },
	{ 22.627416997969522, 22.627416997969522 }, { -22.627416997969522, 22.627416997969522 },
	{ 22.627416997969522, -22.627416997969522 }, { -22.627416997969522, -22.627416997969522 }
};

//puncho start - TE7f (TE7F-DESIGN 2 and 3, rule 3): the floor ring, under s_acousticEarlyEchoesFloor 1 (snd_reverb.cpp). A
// floor tap is an order-1 tap whose plane's normal toward him has a z of SND_MIX_EARLY_FLOOR_Z or more (he stands over it).
// A tread is its own plane and a flight's treads hold 3 or 4 of the ring's points, so the bake's ring leaves many a stair
// without its floor tap, and one baked off a tread lands on the next one at his point: its nine rays now reach
// SND_MIX_EARLY_FLOOR_PAST past the plane (one storey) and a hit is the floor where its normal lies within
// SND_MIX_EARLY_FLOOR_PARALLEL of the plane's, at any depth in front (a tread above the baked plane, a 45-degree nosing) and to
// SND_MIX_EARLY_FLOOR_PAST behind (a tread below it). The offset and the median are as for any tap, so the tap plays off
// the tread under him: 10.2 ms on every step at the ear's 68 units. Every other tap's ring is build 172's. (Not the 2 ms
// SND_MIX_EARLY_FLOOR above: that is the delay floor)
#define SND_MIX_EARLY_FLOOR_Z			0.9
#define SND_MIX_EARLY_FLOOR_PAST		128.0
#define SND_MIX_EARLY_FLOOR_PARALLEL	0.7
//puncho - TE7f r1b (DR-742): one slap: two playing floor taps whose moved planes cross the vertical through his ear within this
// many units are one surface (the strongest plays). The bar is no two floor taps within 1 ms (6.7 units of height); 2 is the least
// that meets it on the four walks (a sloped plane 1.0 to 1.8 above a flat one on tester2's hall), and a 16-unit riser stays two
#define SND_MIX_EARLY_FLOOR_SLAP		2.0
static inline bool SndMixEarly_SeenFloor( const double plane[4], const double L[3] )
{
	const double h = plane[0] * L[0] + plane[1] * L[1] + plane[2] * L[2] - plane[3];
	return ( h > 0.0 ? plane[2] : -plane[2] ) >= SND_MIX_EARLY_FLOOR_Z;
}
//puncho end

// Ring point i of the tap's plane around the foot of L (plane: unit normal, then dist), and the end of its ray from L, the
// segment L -> point lengthened until it is SND_MIX_EARLY_SEEN_PAST units past the plane. Returns false where L lies on
// the plane (no ray)
//puncho - TE7f: floor (a floor tap under the floor rule): SND_MIX_EARLY_FLOOR_PAST past it
static inline bool SndMixEarly_SeenRay( const double plane[4], const double L[3], const int i, double end[3], const bool floor )
{
	const double* const n = plane;
	const double h = n[0] * L[0] + n[1] * L[1] + n[2] * L[2] - plane[3];
	const double height = h < 0.0 ? -h : h;
	if ( !( height > 1e-3 ) )
	{
		return false;
	}
	// Echo_PlaneBasis: u = n x e, e the axis of n's least component; v = n x u
	int axis = 0;
	for ( int k = 1; k < 3; k++ )
	{
		axis = fabs( n[k] ) < fabs( n[axis] ) ? k : axis;
	}
	const double e[3] = { axis == 0 ? 1.0 : 0.0, axis == 1 ? 1.0 : 0.0, axis == 2 ? 1.0 : 0.0 };
	double u[3] = { n[1] * e[2] - n[2] * e[1], n[2] * e[0] - n[0] * e[2], n[0] * e[1] - n[1] * e[0] };
	const double uLength = sqrt( u[0] * u[0] + u[1] * u[1] + u[2] * u[2] );
	double v[3] = { n[1] * u[2] - n[2] * u[1], n[2] * u[0] - n[0] * u[2], n[0] * u[1] - n[1] * u[0] };
	const double vLength = sqrt( v[0] * v[0] + v[1] * v[1] + v[2] * v[2] );
	if ( !( uLength > 0.0 ) || !( vLength > 0.0 ) )
	{
		return false;
	}
	const double stretch = ( height + ( floor ? SND_MIX_EARLY_FLOOR_PAST : SND_MIX_EARLY_SEEN_PAST ) ) / height;	//puncho - TE7f
	for ( int k = 0; k < 3; k++ )
	{
		const double point = L[k] - h * n[k] + sndMixEarlyRing[i][0] * u[k] / uLength + sndMixEarlyRing[i][1] * v[k] / vLength;
		end[k] = L[k] + ( point - L[k] ) * stretch;
	}
	return true;
}

// One ray's first hit (hit false: none to its end; else the point and the hit surface's normal, which faces the ray):
// SND_MIX_EARLY_SEEN with offset the surface's units behind the plane (in front: negative) where it is the wall or a
// surface parallel to it within the band; SND_MIX_EARLY_HIDDEN where something else stops it; SND_MIX_EARLY_OFF where it
// meets nothing (the wall has ended there)
//puncho - TE7f: floor (a floor tap under the floor rule): a hit is the floor within SND_MIX_EARLY_FLOOR_PARALLEL of the
// plane, at any depth in front and to SND_MIX_EARLY_FLOOR_PAST behind
static inline int SndMixEarly_SeenPoint( const double plane[4], const double L[3], const bool hit, const double point[3],
										 const double normal[3], double* offset, const bool floor )
{
	*offset = 0.0;
	if ( !hit )
	{
		return SND_MIX_EARLY_OFF;
	}
	const double h = plane[0] * L[0] + plane[1] * L[1] + plane[2] * L[2] - plane[3];
	const double side = h < 0.0 ? -1.0 : 1.0;		// the plane's normal toward L: side n
	const double facing = side * ( plane[0] * normal[0] + plane[1] * normal[1] + plane[2] * normal[2] );
	const double above = side * ( plane[0] * point[0] + plane[1] * point[1] + plane[2] * point[2] - plane[3] );	// in front: > 0
	if ( floor )
	{
		if ( !( facing >= SND_MIX_EARLY_FLOOR_PARALLEL ) || !( above >= -SND_MIX_EARLY_FLOOR_PAST ) )	//puncho - TE7f
		{
			return SND_MIX_EARLY_HIDDEN;
		}
	}
	else if ( !( facing >= SND_MIX_EARLY_SEEN_PARALLEL ) || !( above >= -SND_MIX_EARLY_SEEN_PAST ) || !( above <= SND_MIX_EARLY_SEEN_FRONT ) )
	{
		return SND_MIX_EARLY_HIDDEN;
	}
	*offset = -above;
	return SND_MIX_EARLY_SEEN;
}

// A tap's ring: its points clear, blocked and through, and the clear points' offsets (SndMixEarly_SeenAdd, one a ray). All
// nine are cast (a ring decided at its fifth clear point would let a lip across the centre and two near points carry the
// median); SndMixEarly_SeenDecide: SND_MIX_EARLY_SEEN_MIN clear is seen, else hidden where more were blocked than went
// through, else off the wall
struct sndMixEarlySeen_t
{
	int					clear;
	int					blocked;
	int					through;
	double				offsets[SND_MIX_EARLY_SEEN_RING];
};
static inline void SndMixEarly_SeenAdd( sndMixEarlySeen_t& tally, const int verdict, const double offset )
{
	if ( verdict == SND_MIX_EARLY_SEEN && tally.clear < SND_MIX_EARLY_SEEN_RING )
	{
		tally.offsets[tally.clear++] = offset;
	}
	tally.blocked += verdict == SND_MIX_EARLY_HIDDEN ? 1 : 0;
	tally.through += verdict == SND_MIX_EARLY_OFF ? 1 : 0;
}
static inline int SndMixEarly_SeenDecide( const sndMixEarlySeen_t& tally )
{
	if ( tally.clear >= SND_MIX_EARLY_SEEN_MIN || tally.clear + tally.blocked + tally.through == 0 )
	{
		return SND_MIX_EARLY_SEEN;		// no ray at all: L on the plane, the tap as baked (under the floor anyway)
	}
	return tally.blocked > tally.through ? SND_MIX_EARLY_HIDDEN : SND_MIX_EARLY_OFF;
}
// the median of a seen tally's offsets (the lower of the middle two): the surface most of its clear points meet; within
// SND_MIX_EARLY_SEEN_ON of the plane it is the plane (0)
#define SND_MIX_EARLY_SEEN_ON		0.5
static inline double SndMixEarly_SeenOffset( const sndMixEarlySeen_t& tally )
{
	double sorted[SND_MIX_EARLY_SEEN_RING];
	const int count = tally.clear < SND_MIX_EARLY_SEEN_RING ? tally.clear : SND_MIX_EARLY_SEEN_RING;
	for ( int i = 0; i < count; i++ )
	{
		int j = i;
		for ( ; j > 0 && sorted[j - 1] > tally.offsets[i]; j-- )
		{
			sorted[j] = sorted[j - 1];
		}
		sorted[j] = tally.offsets[i];
	}
	const double median = count > 0 ? sorted[( count - 1 ) / 2] : 0.0;
	return ( median > -SND_MIX_EARLY_SEEN_ON && median < SND_MIX_EARLY_SEEN_ON ) ? 0.0 : median;
}
//puncho - TE5r1: AXTE5M-1 (Neon): the next order-1 tap whose ring to cast at L: stale (not proved where he stands: each
// tap's verdict keeps its own point) and never proved first, then any stale one by turns from next; -1 none (the set is
// proved where he stands: no ray, the still listener's convergence). TE5's shared point, renewed only once nothing was
// pending, re-traced proved taps for ever past 12 order-1 taps
static inline int SndMixEarly_SeenNext( const bool* stale, const unsigned char* verdict, const int count, const int next )
{
	const int from = ( count > 0 && next > 0 ) ? next % count : 0;
	for ( int pass = 0; pass < 2; pass++ )
	{
		for ( int i = 0; i < count; i++ )
		{
			const int t = ( from + i ) % count;
			if ( stale[t] && ( pass == 1 || verdict[t] == 0 ) )
			{
				return t;
			}
		}
	}
	return -1;
}
//puncho start - TE7d (DR-728): the legs of a non-mirror tap's path at his point, each a segment ( legs[ i ][ 0 ] -> [ 1 ] ) to
// trace; returns their count, 0 where no such path exists at his point (a reflection point not between its leg's ends: the
// tap's verdict is blocked), at most maxLegs.
//  - An edge or a corner (perpendicular planes, SND_ECHO_EDGE, _CORNER) reflects his image through their shared line or point:
//    the path goes from L to the foot of L on that line (the corner point) and straight back, both bounces on it. So one leg,
//    L to that point moved 1 unit off each of its walls toward L. TE7a3's tracer split it at the line itself and pulled each
//    end 1 unit along a leg that grazes the other wall: every edge and corner leg read blocked in two sealed boxes.
//  - A pair or a series: from L toward the last image the path meets the last bounce's plane, from there toward the image
//    before it the bounce before, and so on; the legs L-P_n .. P_1-L, each pulled in 1 unit at both ends (2 units or less
//    left untraced). These read right on build 166's rig (0 blocked in the boxes)
#define SND_MIX_EARLY_MAX_LEGS		17
//puncho start - TE7a4/TE7d r1: AXTE7D-O-1 (DR-730): and each bounce's foot (feet, numFeet: optional) for the on-wall ray, as the
// ring's off-the-wall test proves a mirror's: the ray from 2 units in front of the bounce point (out: the unit vector toward L's
// side of its plane) to 2 units behind must meet a surface parallel to its plane. An edge has two (one on each wall at its foot
// on the shared line, 1 unit off the other wall), a pair or a series one a bounce; a corner none (no corner was off its walls in
// Opus's replay)
struct sndMixEarlyFoot_t
{
	double				point[3];
	double				out[3];
	double				normal[2][3];
};
//puncho end
//puncho - TE7d r2: AXTE7D-M-1 (Neon): returns -1 where no such path exists (blocked), 0 for a path with no leg over 2 units (clear,
// nothing to trace: legs[] unwritten), else the legs written. AXTE7D-M-3: a series (two facing parallel planes) re-timed at L
// runs along one line, L's normal to both, back and forth: its every leg lies on the segment between L's two feet, so that one
// segment (pulled in 1 unit at both ends) and the two feet prove a series of any order (17 to 64 too, once dropped unread).
// TE7d r3: AXTE7D-M-R1-1: L strictly between the two walls, else -1; the segment traced both ways (2 legs)
static inline int SndMixEarly_Legs( const double plane[3][4], const int kind, const int order, const int series, const double L[3],
									double legs[SND_MIX_EARLY_MAX_LEGS][2][3], sndMixEarlyFoot_t* feet = NULL, int* numFeet = NULL )
{
	if ( numFeet != NULL )
	{
		*numFeet = 0;
	}
	if ( kind == 4 && series )		// SND_ECHO_SERIES (snd_acousticfile.h)
	{
		double foot[2][3], length = 0.0, dir[3];
		for ( int w = 0; w < 2; w++ )
		{
			const double h = plane[w][0] * L[0] + plane[w][1] * L[1] + plane[w][2] * L[2] - plane[w][3];
			for ( int k = 0; k < 3; k++ )
			{
				foot[w][k] = L[k] - h * plane[w][k];
			}
		}
		//puncho - TE7d r3: AXTE7D-M-R1-1 (Neon): a series exists only with L strictly between its two walls (its feet on either
		// side of him); on or outside the slab there is no path (-1), before any foot is written
		double between = 0.0;
		for ( int k = 0; k < 3; k++ )
		{
			between += ( foot[0][k] - L[k] ) * ( foot[1][k] - L[k] );
		}
		if ( !( between < 0.0 ) )
		{
			return -1;
		}
		for ( int w = 0; w < 2 && feet != NULL && numFeet != NULL; w++ )
		{
			const double h = plane[w][0] * L[0] + plane[w][1] * L[1] + plane[w][2] * L[2] - plane[w][3];
			for ( int k = 0; k < 3; k++ )
			{
				feet[w].point[k] = foot[w][k];
				feet[w].out[k] = ( h < 0.0 ? -1.0 : 1.0 ) * plane[w][k];
				feet[w].normal[0][k] = feet[w].normal[1][k] = plane[w][k];
			}
		}
		if ( feet != NULL && numFeet != NULL )
		{
			*numFeet = 2;
		}
		for ( int k = 0; k < 3; k++ )
		{
			dir[k] = foot[1][k] - foot[0][k];
			length += dir[k] * dir[k];
		}
		length = sqrt( length );
		if ( !( length > 2.0 ) )
		{
			return 0;
		}
		//puncho - TE7d r3: AXTE7D-M-R1-1: and back: the path runs the segment both ways and a Translation meets only the faces turned
		// toward it, so one way alone missed what only the other way meets.
		// Opus's 400 testar2 points: 30 series round 1's legs blocked played on round 2's one way; both ways, round 1's verdicts
		for ( int k = 0; k < 3; k++ )
		{
			legs[0][0][k] = legs[1][1][k] = foot[0][k] + dir[k] / length;
			legs[0][1][k] = legs[1][0][k] = foot[1][k] - dir[k] / length;
		}
		return 2;
	}
	const int bounces = order < 1 ? 1 : order;
	if ( bounces > SND_MIX_EARLY_MAX_LEGS - 1 )
	{
		return -1;
	}
	double images[SND_MIX_EARLY_MAX_LEGS][3];
	for ( int k = 0; k < 3; k++ )
	{
		images[0][k] = L[k];
	}
	for ( int b = 0; b < bounces; b++ )
	{
		const double* const p = plane[series ? ( b & 1 ) : ( b < 3 ? b : 2 )];
		const double h = p[0] * images[b][0] + p[1] * images[b][1] + p[2] * images[b][2] - p[3];
		for ( int k = 0; k < 3; k++ )
		{
			images[b + 1][k] = images[b][k] - 2.0 * h * p[k];
		}
	}
	if ( kind == 1 || kind == 2 )		// SND_ECHO_EDGE, SND_ECHO_CORNER (snd_acousticfile.h)
	{
		const int walls = kind == 1 ? 2 : 3;
		for ( int k = 0; k < 3; k++ )
		{
			legs[0][0][k] = L[k];
			legs[0][1][k] = 0.5 * ( L[k] + images[bounces][k] );
		}
		//puncho - TE7a4/TE7d r1: AXTE7D-O-1: an edge's two bounces, one on each wall at the foot on the shared line: each foot 1
		// unit off the other wall (so its ray does not run along that wall's face), its ray along its own wall's normal
		if ( feet != NULL && numFeet != NULL && kind == 1 )
		{
			double side[2];
			for ( int w = 0; w < 2; w++ )
			{
				side[w] = plane[w][0] * L[0] + plane[w][1] * L[1] + plane[w][2] * L[2] - plane[w][3] < 0.0 ? -1.0 : 1.0;
			}
			for ( int w = 0; w < 2; w++ )
			{
				for ( int k = 0; k < 3; k++ )
				{
					feet[w].point[k] = legs[0][1][k] + side[1 - w] * plane[1 - w][k];
					feet[w].out[k] = side[w] * plane[w][k];
					feet[w].normal[0][k] = feet[w].normal[1][k] = plane[w][k];
				}
			}
			*numFeet = 2;
		}
		for ( int w = 0; w < walls; w++ )
		{
			const double h = plane[w][0] * L[0] + plane[w][1] * L[1] + plane[w][2] * L[2] - plane[w][3];
			for ( int k = 0; k < 3; k++ )
			{
				legs[0][1][k] += ( h < 0.0 ? -1.0 : 1.0 ) * plane[w][k];
			}
		}
		return 1;
	}
	double points[SND_MIX_EARLY_MAX_LEGS + 1][3];
	for ( int k = 0; k < 3; k++ )
	{
		points[0][k] = points[bounces + 1][k] = L[k];
	}
	for ( int b = bounces - 1; b >= 0; b-- )
	{
		const double* const from = b == bounces - 1 ? images[0] : points[b + 2];
		const double* const to = images[b + 1];
		const double* const p = plane[series ? ( b & 1 ) : ( b < 3 ? b : 2 )];
		const double a = p[0] * from[0] + p[1] * from[1] + p[2] * from[2] - p[3];
		const double c = p[0] * to[0] + p[1] * to[1] + p[2] * to[2] - p[3];
		const double f = a != c ? a / ( a - c ) : -1.0;
		if ( !( f > 0.0 && f < 1.0 ) )
		{
			return -1;		//puncho - TE7d r2: AXTE7D-M-1: no such path
		}
		for ( int k = 0; k < 3; k++ )
		{
			points[b + 1][k] = from[k] + f * ( to[k] - from[k] );
		}
	}
	//puncho - TE7a4/TE7d r1: AXTE7D-O-1: a pair's or a series' foot a bounce, its ray out on L's side of the bounce's plane
	for ( int b = 0; feet != NULL && numFeet != NULL && b < bounces && b < SND_MIX_EARLY_MAX_LEGS; b++ )
	{
		const double* const p = plane[series ? ( b & 1 ) : ( b < 3 ? b : 2 )];
		const double h = p[0] * L[0] + p[1] * L[1] + p[2] * L[2] - p[3];
		for ( int k = 0; k < 3; k++ )
		{
			feet[b].point[k] = points[b + 1][k];
			feet[b].out[k] = ( h < 0.0 ? -1.0 : 1.0 ) * p[k];
			feet[b].normal[0][k] = feet[b].normal[1][k] = p[k];
		}
		*numFeet = b + 1;
	}
	int count = 0;
	for ( int leg = 0; leg <= bounces && count < SND_MIX_EARLY_MAX_LEGS; leg++ )
	{
		double dir[3], length = 0.0;
		for ( int k = 0; k < 3; k++ )
		{
			dir[k] = points[leg + 1][k] - points[leg][k];
			length += dir[k] * dir[k];
		}
		length = sqrt( length );
		if ( !( length > 2.0 ) )
		{
			continue;
		}
		for ( int k = 0; k < 3; k++ )
		{
			legs[count][0][k] = points[leg][k] + dir[k] / length;
			legs[count][1][k] = points[leg + 1][k] - dir[k] / length;
		}
		count++;
	}
	return count;		//puncho - TE7d r2: AXTE7D-M-1: 0, every leg under 2 units: clear, nothing written to trace
}
//puncho end

// the plane moved by offset units away from L (behind; negative: toward him), so the mirror of L through it is the path
// off that surface, 2 offset longer
static inline void SndMixEarly_SeenShift( double plane[4], const double L[3], const double offset )
{
	const double h = plane[0] * L[0] + plane[1] * L[1] + plane[2] * L[2] - plane[3];
	plane[3] += h < 0.0 ? offset : -offset;
}
//puncho - TE5r2: AXTE5P-1: what a tap's verdict plays under s_acousticEarlyEchoesSeen (seen): returns its unseen flag
// (silent), shift the offset its plane moves by (0: its own plane). Under seen 0 every verdict plays as baked. The fill
// reads these two only, so a verdict proved anew that gives the same two leaves the set as it was
static inline int SndMixEarly_SeenPlayed( const bool seen, const int verdict, const float offset, float* shift )
{
	*shift = ( seen && verdict == SND_MIX_EARLY_SEEN ) ? offset : 0.0f;
	return ( seen && ( verdict == SND_MIX_EARLY_HIDDEN || verdict == SND_MIX_EARLY_OFF ) ) ? 1 : 0;
}
//puncho end
//puncho end

// What one fill found, for the debug line and the test
struct sndMixEarlyInfo_t
{
	double				probeEarly;		// the probe's early energy an ear as the bands play it: 2 pi sum corr[ b ][ b ][ 0 ] traced[ b ]
	double				share;			// the kept taps' played energy over probeEarly, before the hold
	double				scale;			// the hold's amplitude scale on every tap; 1: share at most the hold
	double				nearest[3];		// the three shortest kept delays, ms; -1 none
	int					kept;			// taps inside SND_MIX_EARLY_MAX_DELAY at the listener
	//puncho - TE3r1, TE4
	double				held;			// the share as played: min( share, the hold ); TE7a2b: each bin's held share, M-weighted
	double				path;			// D7's D: the kept taps' mean path at his point, weighted by their played energies, units; 0 none
	//puncho - TE7b (D9): 1 when each bin's target was lambda T_k (the rest by place), 0 the room's M_k (TE7a2b's); lambda (as
	// solved on what the bins play, held ones too); the bins whose h the hold took (SND_MIX_EARLY_MIN_H .. _MAX_H), which then
	// miss their target
	int					rest;
	double				lambda;
	int					bitten;
	//puncho - TE7a3 (D9): the late span's, bins 8..15: 1 when their targets were lambdaLate T_k (blended to M_k over 12..15)
	int					restLate;
	double				lambdaLate;
	double				pathLate;		//puncho - TE7a4 (D10): D_l, window B's taps' mean path, energy-weighted, units; 0 none
};

// D5: the listener's own image through a tap's chain, as the bake made its probe's (acoustic_echoes.cpp, Echo_AddPath and
// Echo_Mirror): toward = image - L; returns the path, units
static inline double SndMixEarly_Image( const sndMixEchoIn_t& tap, const double L[3], double toward[3] )
{
	double image[3] = { L[0], L[1], L[2] };
	const int order = tap.order < 1 ? 1 : tap.order > 64 ? 64 : tap.order;
	for ( int bounce = 0; bounce < order; bounce++ )
	{
		const double* const p = tap.plane[tap.series ? ( bounce & 1 ) : ( bounce < 3 ? bounce : 2 )];
		const double h = p[0] * image[0] + p[1] * image[1] + p[2] * image[2] - p[3];
		for ( int k = 0; k < 3; k++ )
		{
			image[k] -= 2.0 * h * p[k];
		}
	}
	for ( int k = 0; k < 3; k++ )
	{
		toward[k] = image[k] - L[k];
	}
	return sqrt( toward[0] * toward[0] + toward[1] * toward[1] + toward[2] * toward[2] );
}

/*
SndMixEarly_Fill: D6's set for a listener at L (units) facing axis (rows forward, left, up: the mixer's frame) from his
probe's taps (at most SND_MIX_EARLY_TAPS, index for index), its traced early sums (bins 0..7 a band, the shapes' unit)
and roomEarly, the room's stored early energy an ear (its BAK_ZONE_IR level: both ears over 2), the partitions 0..7 the
cut acts on. Each tap: its image (D5), a delay past SND_MIX_EARLY_MAX_DELAY samples dropping it (gains 0, the delay held
there); its energy moved from its probe's path Dp to his D (metres): e x max( Dp, dMin )^2 / max( D, dMin )^2 x
exp( -air ( D - Dp ) ), each band held to SND_MIX_EARLY_MAX_RETIME x e (+6 dB, trap 2); amplitude sqrt( 2 pi e' ) an
ear, the noise's own unit, each band raised by what the line's interpolation at its fraction takes from it (so the band
alone plays its noise's energy). The set's played energy W (SndMixEarly_SetEnergy: the bands' cross terms and the
coherence of taps a few samples apart in it); share = W over probeEarly, held to maxShare by one amplitude
scale sqrt( maxShare / share ) on every tap; every amplitude times sqrt( roomEarly / probeEarly ), so the taps play
share x roomEarly for a unit input and the cut g = sqrt( 1 - share ) leaves ( 1 - share ) x roomEarly to the room's noise:
the first 80 ms carry the room's energy as before. Pan by the image's direction in his frame, y (left) held to
SND_MIX_EARLY_MAX_PAN: a sqrt( 1 + y ), b sqrt( 1 - y ) (the own room's a is left), which keeps the ears' mean. No kept
tap, no probe level or no room level: numTaps 0, cut 1. out's serial, incarnation and slot are the caller's
TE3r1 (the director's): maxShare is s_acousticEarlyEchoesShare, held here to SND_MIX_EARLY_MIN_SHARE .. _MAX_SHARE.
TE4 (D7): g is the cut of a voice at the listener (snd_voice.h's SndVoice_EchoExtra gives each voice its own), and
info.path is D, the kept taps' paths at his point weighted by their played energies (each tap's six gains squared)
TE5 (traps 2, 4): each tap's amplitudes times SndMixEarly_DelayFade at its delay (none under 2 ms, none past 70 ms), and
none for a tap the caller marks unseen; such a tap keeps its delay (its line tap glides on, silent) and its energy goes
to the noise, as the share is measured on what plays. The interpolation the fill evens out is the 4-point read's.
TE4r1 (AXTE4M-2): a silent tap's path is 0 and weighs nothing in D; kept and nearest count the taps that play
TE7a2b (TE7-DESIGN D8): with roomBins (M_k, partition k's energy of P's stored response in roomEarly's unit, bins 0..7) the
hold and the cut are a bin's each. The taps' played energy in bin k is each tap's own response summed over the bin's
samples (SndMixEarly_Response, SndMixEarly_OwnBins: the bands' spread and cross terms and the read's loss, where in time each
sounds; TE7b r1: the samples within 1 ms of an edge shared with the next bin, SndMixEarly_SoftBin, and no cross terms between
taps, so the bins move continuously as he walks; smooth false: their summed response, hard, SndMixEarly_BinTaps, TE7b's);
s_k = that at the room's level over M_k; a bin over the hold scales the
taps it hears, each by its bins' ratios as its own energy is shared among them (SND_MIX_EARLY_HOLD_PASSES passes; TE7b r1:
a set still over keeps them, no longer one scale on every tap); h_k = sqrt( 1 - s_k ) (1 where M_k is 0: nothing to cut), refill the
M-weighted mean of h_k - 1, cut sqrt( 1 - the held share in total ) for the print. So at w 1 bin k plays h_k^2 M_k of
noise and s_k M_k of taps: M_k. Without roomBins: build 161's one cut, h_k = g on every bin and the taps' one hold
TE7b (TE7-DESIGN D9, traps 1, 11): with roomBins and curve (the listener's probe's traced curve T, curveBins bins a band,
band-major: snd_acousticfile.h's sndEchoProbeView_t::traced), the target of bin k is lambda T_k: T_k = 2 pi sum_b
corr[ b ][ b ][ 0 ] T[ b ][ k ] (the bands summed as the noise plays them, as probeEarly sums the early sums) and lambda =
sum M_k / sum T_k over bins 0..7, so the span carries the room's stored early energy (PB5 alone still carries level and the
80 ms is build 161's). The taps are held to the hold's share of lambda T_k (a far wall's slap is no longer held to a share of
the room's smeared mean: trap 1), and h_k = sqrt( ( lambda T_k - taps_k ) / M_k ) held to SND_MIX_EARLY_MIN_H .. _MAX_H,
each bin so held counted in info.bitten. Where the hold takes bins, lambda is solved again on what the bins play, so the
span still sums to the room's (info.lambda is that lambda). At w 1 an unheld bin plays lambda T_k. A curve with fewer than
SND_MIX_EARLY_NEAR_BINS bins, a value not finite or below 0, or none in the span keeps TE7a2b's law (info.rest 0)
(TE7b r2: AXTE7B-O-4: TE7a2b's targets, M_k, not build 163's sound: the one scale after the passes is gone and smooth 1 measures
own energy with soft edges, so the A/B against it compares the targets alone)
TE7e (DR-736): roomBins are required. Build 161's one cut (a version 1 set's, made without them) is gone with its reach and
its 50 to 70 ms fade: without roomBins the set is none (numTaps 0, cut 1, every h 1), as for a room with no level. The
engine passes NULL only where the room's stored response is missing, which already made none
*/
//puncho start - TE7a3 (D9): one span's lambda solved on what its bins play, TE7b's rule over bins from .. to - 1: the held
// bins' energies fixed, each free bin at ( 1 - blend_k ) lambda T_k + blend_k M_k, so lambda = ( sum M_k - held - the free bins'
// blend_k M_k ) / the free bins' sum of ( 1 - blend_k ) T_k, the held set taken again under the new lambda until it stands.
// With blend 0 (the early span) this is TE7b's loop, term for term
//puncho - TE7b r2: AXTE7B-O-1: and where that stalls, bisected. The span S( lambda ), each heard bin's taps plus its noise held
// to SND_MIX_EARLY_MIN_H^2 .. _MAX_H^2 of M_k ( SndMixEarly_SpanAt), an unheard bin's taps, rises with lambda and is continuous:
// it carries sum M_k at some lambda whenever sum M_k lies in its range. TE7b's fixed point stood wherever every bin was held at
// the current lambda though another lambda frees one (tester2: 5 and 6 sets 0.40 and 0.64 dB off the span, random rooms to
// 9.7 dB). Lambda stands only where sum M_k lies outside S's range (its taps alone over it, or every noise at its top short)
//puncho - TE7b r2: AXTE7B-M-1: a lambda not finite, or a want not a number, clamps (the start stands; the hold's least)
static inline double SndMixEarly_SpanAt( const double* binEnergy, const double* roomBins, const bool* heard, const double* trace,
										 const double* blend, const int from, const int to, const double lambda )
{
	const double low = (double)SND_MIX_EARLY_MIN_H * SND_MIX_EARLY_MIN_H, high = (double)SND_MIX_EARLY_MAX_H * SND_MIX_EARLY_MAX_H;
	double span = 0.0;
	for ( int k = from; k < to; k++ )
	{
		const double tapsHere = binEnergy[k] > 0.0 ? binEnergy[k] : 0.0;
		if ( !heard[k] )
		{
			span += tapsHere;
			continue;
		}
		const double noise = ( 1.0 - blend[k] ) * lambda * trace[k] + blend[k] * roomBins[k] - tapsHere;
		span += tapsHere + ( !( noise >= low * roomBins[k] ) ? low * roomBins[k] : noise > high * roomBins[k] ? high * roomBins[k] : noise );
	}
	return span;
}
static inline double SndMixEarly_SpanLambda( const double* binEnergy, const double* roomBins, const bool* heard, const double* trace,
											 const double* blend, const int from, const int to, double lambda )
{
	double roomAll = 0.0;
	for ( int k = from; k < to; k++ )
	{
		roomAll += heard[k] ? roomBins[k] : 0.0;
	}
	const double start = lambda;
	const double low = (double)SND_MIX_EARLY_MIN_H * SND_MIX_EARLY_MIN_H, high = (double)SND_MIX_EARLY_MAX_H * SND_MIX_EARLY_MAX_H;
	for ( int pass = 0; pass < 2 * ( to - from ); pass++ )
	{
		double fixed = 0.0, unheld = 0.0;
		for ( int k = from; k < to; k++ )
		{
			const double tapsHere = binEnergy[k] > 0.0 ? binEnergy[k] : 0.0;	// the bin's taps
			if ( !heard[k] )
			{
				fixed += tapsHere;
				continue;
			}
			const double want = ( ( 1.0 - blend[k] ) * lambda * trace[k] + blend[k] * roomBins[k] - tapsHere ) / roomBins[k];
			const double held = !( want >= low ) ? low : want > high ? high : want;	//puncho - TE7b r2: AXTE7B-M-1
			if ( held != want )
			{
				fixed += tapsHere + held * roomBins[k];
			}
			else
			{
				unheld += ( 1.0 - blend[k] ) * trace[k];
				fixed += blend[k] * roomBins[k];
			}
		}
		double next = unheld > 0.0 && roomAll > fixed ? ( roomAll - fixed ) / unheld : lambda;
		next = next > 0.0 && next <= DBL_MAX ? next : lambda;		//puncho - TE7b r2: AXTE7B-M-1
		if ( !( fabs( next - lambda ) > 1e-12 * lambda ) )
		{
			break;
		}
		lambda = next;
	}
	//puncho start - TE7b r2: AXTE7B-O-1: the fixed point's span checked; where it misses, bisected over S's range
	const double tolerance = 1e-9 * roomAll;
	if ( !( roomAll > 0.0 ) || fabs( SndMixEarly_SpanAt( binEnergy, roomBins, heard, trace, blend, from, to, lambda ) - roomAll ) <= tolerance )
	{
		return lambda;
	}
	double lo = 0.0, hi = start > 0.0 && start <= DBL_MAX ? start : 1.0;
	if ( !( SndMixEarly_SpanAt( binEnergy, roomBins, heard, trace, blend, from, to, lo ) <= roomAll ) )
	{
		return lambda;		// the taps and the least noise alone pass sum M_k: no lambda carries it
	}
	for ( int i = 0; i < 64 && SndMixEarly_SpanAt( binEnergy, roomBins, heard, trace, blend, from, to, hi ) < roomAll && hi <= DBL_MAX * 0.25; i++ )
	{
		hi *= 2.0;
	}
	if ( !( SndMixEarly_SpanAt( binEnergy, roomBins, heard, trace, blend, from, to, hi ) >= roomAll ) )
	{
		return lambda;		// every noise at its top is short of it
	}
	for ( int i = 0; i < 200 && hi - lo > 1e-13 * hi; i++ )
	{
		const double mid = 0.5 * ( lo + hi );
		if ( SndMixEarly_SpanAt( binEnergy, roomBins, heard, trace, blend, from, to, mid ) < roomAll )
		{
			lo = mid;
		}
		else
		{
			hi = mid;
		}
	}
	return hi;
	//puncho end
}
//puncho end

static inline void SndMixEarly_Fill( const sndMixEchoIn_t* taps, int numTaps, const float traced[3], double roomEarly, double dMin,
									 double maxShare, const sndMixEarlyBands_t& bands, const double L[3], const float axis[3][3],
									 sndMixEarly_t& out, sndMixEarlyInfo_t& info, const double* roomBins,
									 const float* curve, int curveBins, const bool smooth, const int windowA )	//puncho - TE7e: no defaults (the bins are needed)
{
	const double twoPi = 6.28318530717958647692;
	memset( out.taps, 0, sizeof( out.taps ) );
	out.cut = 1.0f;
	out.numTaps = 0;
	for ( int k = 0; k < SND_MIX_EARLY_BINS; k++ )	//puncho - TE7a2b: none cuts nothing
	{
		out.h[k] = 1.0f;
	}
	out.refill = 0.0f;
	out.lateRatio2 = 1.0f;		//puncho - TE7a4: none: w_l = w, the near late row at w
	out.numEarly = 0;
	memset( &info, 0, sizeof( info ) );
	info.scale = 1.0;
	info.nearest[0] = info.nearest[1] = info.nearest[2] = -1.0;
	double probeEarly = 0.0;
	for ( int b = 0; b < 3; b++ )
	{
		probeEarly += twoPi * SndMixEarly_Corr( bands, b, b, 0 ) * ( traced[b] > 0.0f ? (double)traced[b] : 0.0 );
	}
	info.probeEarly = probeEarly;
	const int count = numTaps < 0 ? 0 : numTaps > SND_MIX_EARLY_TAPS ? SND_MIX_EARLY_TAPS : numTaps;
	//puncho - TE7e: and no set without the room's bins (build 161's one cut, which played one, is gone)
	if ( count == 0 || !( probeEarly > 0.0 && probeEarly <= DBL_MAX ) || !( roomEarly > 0.0 && roomEarly <= DBL_MAX ) || roomBins == NULL )
	{
		return;
	}
	double amp[SND_MIX_EARLY_TAPS][3], pan[SND_MIX_EARLY_TAPS][2], path[SND_MIX_EARLY_TAPS];
	//puncho - TE7a3 (D7): a set by bin (a version 2 bake's: its bins) reaches 150 ms and takes the late fade; a version 1 set
	// keeps window A's reach and fade, as build 164 played it
	//puncho - TE7e: every set is by bin
	const float reach = SND_MIX_LINE_MAX_DELAY;
	for ( int t = 0; t < count; t++ )
	{
		const sndMixEchoIn_t& tap = taps[t];
		double toward[3];
		const double length = SndMixEarly_Image( tap, L, toward );
		const double delay = length * SND_MIX_EARLY_METRES / SND_MIX_EARLY_SPEED * SND_MIX_EARLY_RATE;
		amp[t][0] = amp[t][1] = amp[t][2] = 0.0;
		pan[t][0] = pan[t][1] = 0.0;
		path[t] = 0.0;		//puncho - TE4r1: AXTE4M-2: a silent tap's path weighs nothing in D (TE4 set it before the drop)
		if ( !( length > 0.0 ) || !( delay <= (double)reach ) )
		{
			out.taps[t].delay = reach;	// dropped: silent, at the line's end
			continue;
		}
		out.taps[t].delay = (float)delay;
		//puncho - TE5 (traps 2, 4): under the floor, past the fade or unseen: silent at its delay, its energy the noise's
		const double fade = tap.unseen ? 0.0 : SndMixEarly_DelayFade( delay );	//puncho - TE7a3: the late fade by version; TE7e: the one fade
		if ( !( fade > 0.0 ) )
		{
			continue;
		}
		path[t] = length;	//puncho - TE4: D7's D is weighted over these
		const double his = length * SND_MIX_EARLY_METRES > dMin ? length * SND_MIX_EARLY_METRES : dMin;
		const double at = tap.length * SND_MIX_EARLY_METRES > dMin ? tap.length * SND_MIX_EARLY_METRES : dMin;
		for ( int b = 0; b < 3; b++ )
		{
			const double moved = at * at / ( his * his ) * exp( -sndMixEarlyAir[b] * ( length - tap.length ) * SND_MIX_EARLY_METRES );
			const double ratio = moved < SND_MIX_EARLY_MAX_RETIME ? moved : SND_MIX_EARLY_MAX_RETIME;
			const double e = tap.energy[b] > 0.0 && tap.energy[b] <= DBL_MAX && ratio > 0.0 ? tap.energy[b] * ratio : 0.0;
			amp[t][b] = sqrt( twoPi * e );
		}
		for ( int b = 0; b < 3; b++ )
		{
			const double heard = SndMixEarly_Cross( bands, b, b, out.taps[t].delay, out.taps[t].delay );
			amp[t][b] *= heard > 0.0 ? sqrt( SndMixEarly_Corr( bands, b, b, 0 ) / heard ) * fade : 0.0;	//puncho - TE5: x fade
		}
		const double left = ( axis[1][0] * toward[0] + axis[1][1] * toward[1] + axis[1][2] * toward[2] ) / length;
		const double y = left > SND_MIX_EARLY_MAX_PAN ? SND_MIX_EARLY_MAX_PAN : left < -SND_MIX_EARLY_MAX_PAN ? -SND_MIX_EARLY_MAX_PAN : left;
		pan[t][0] = sqrt( 1.0 + y );
		pan[t][1] = sqrt( 1.0 - y );
		info.kept++;
		double ms = delay * 1000.0 / SND_MIX_EARLY_RATE;
		for ( int k = 0; k < 3; k++ )
		{
			if ( info.nearest[k] < 0.0 || ms < info.nearest[k] )
			{
				const double swap = info.nearest[k];
				info.nearest[k] = ms;
				ms = swap;
				if ( ms < 0.0 )
				{
					break;
				}
			}
		}
	}
	// the set at the probe's level first, its played energy measured on it, then the room's level and the hold
	out.numTaps = (unsigned char)count;
	for ( int t = 0; t < count; t++ )
	{
		for ( int o = 0; o < 2; o++ )
		{
			for ( int b = 0; b < 3; b++ )
			{
				out.taps[t].gain[o][b] = (float)( pan[t][o] * amp[t][b] );
			}
		}
	}
	//puncho - TE7a2b (D8): with the bins, the played energy is the bins' (each tap's response as the line plays it)
	//puncho - TE7b r1: AXTE7A2B-O-1: each tap's own energy by bin (SndMixEarly_OwnBins), soft at the edges, without the cross
	// terms between taps
	double scale[SND_MIX_EARLY_TAPS];		// each tap's amplitude by the hold
	double own[SND_MIX_EARLY_TAPS][SND_MIX_EARLY_BINS];
	float response[SND_MIX_EARLY_TAPS][2][SND_MIX_EARLY_REACH];	// TE7b r1: kept for the exact measure (smooth false)
	int first[SND_MIX_EARLY_TAPS];
	double binEnergy[SND_MIX_EARLY_BINS];
	double played = 0.0;
	if ( info.kept > 0 )
	{
		for ( int k = 0; k < SND_MIX_EARLY_BINS; k++ )
		{
			binEnergy[k] = 0.0;
		}
		for ( int t = 0; t < count; t++ )
		{
			scale[t] = path[t] > 0.0 ? 1.0 : 0.0;	// a silent tap (dropped, faded or unseen: path 0) plays nothing in any bin
			first[t] = 0;
			if ( scale[t] > 0.0 )
			{
				first[t] = SndMixEarly_Response( bands, out.taps[t], response[t] );
				SndMixEarly_OwnBinsOf( response[t], first[t], own[t] );
			}
			else
			{
				//puncho - TE7b r1: AXTE7A2B-P-2: a silent tap's response is not made (its gains are 0: it has none in any bin)
				for ( int k = 0; k < SND_MIX_EARLY_BINS; k++ )
				{
					own[t][k] = 0.0;
				}
			}
			for ( int k = 0; k < SND_MIX_EARLY_BINS && smooth; k++ )	//puncho - TE7b r2: AXTE7B-P-1: smooth 0's are BinTaps' (below)
			{
				binEnergy[k] += scale[t] * own[t][k];
			}
		}
		if ( !smooth )
		{
			SndMixEarly_BinTaps( response, first, scale, count, binEnergy );	//puncho - TE7b r1: exact as played
		}
		for ( int k = 0; k < SND_MIX_EARLY_BINS; k++ )
		{
			played += binEnergy[k];
		}
	}
	//puncho - TE7b r1: AXTE7A2B-M-1: the room's level over the probe's a number too (a crafted bake's roomEarly 1e12 over a traced
	// FLT_MIN overflows it, and every gain with it): no set
	const double room = roomEarly / probeEarly;
	if ( !( played > 0.0 && played <= DBL_MAX ) || !( room > 0.0 && room <= DBL_MAX ) )
	{
		memset( out.taps, 0, sizeof( out.taps ) );
		out.numTaps = 0;
		info.kept = 0;
		return;
	}
	//puncho - TE3r1 (the director's): the hold is the caller's, in SND_MIX_EARLY_MIN_SHARE .. SND_MIX_EARLY_MAX_SHARE
	const double hold = !( maxShare >= SND_MIX_EARLY_MIN_SHARE ) ? SND_MIX_EARLY_MIN_SHARE : maxShare > SND_MIX_EARLY_MAX_SHARE ?
		SND_MIX_EARLY_MAX_SHARE : maxShare;
	const double share = played / probeEarly;
	info.share = share;
	//puncho start - TE7a2b (D8): the hold and the cut by bin. room takes a played energy from the probe's level to the
	// room's (each amplitude's sqrt( roomEarly / probeEarly ) below); a bin whose M_k is 0 or not a number has nothing
	// to cut and holds nothing (its taps play, h_k 1)
	double split[SND_MIX_EARLY_TAPS][SND_MIX_EARLY_BINS];	// each tap's own energy by bin, a share of it
	double target[SND_MIX_EARLY_BINS];
	bool heard[SND_MIX_EARLY_BINS];
	//puncho start - TE7b (D9): each bin's goal, lambda T_k by place, else M_k (TE7a2b's)
	//puncho - TE7a3 (D9): and the late span's, bins 8..15: lambdaLate T_k, one lambda normalising the probe's late span to
	// the room's (a curve of SND_MIX_EARLY_BINS bins), bins 12..15 blended toward M_k (blend[ k ]); a curve without the late
	// span, or one not finite there, leaves the late bins' goal M_k, the early span's by place still
	double goal[SND_MIX_EARLY_BINS], trace[SND_MIX_EARLY_BINS], blend[SND_MIX_EARLY_BINS];
	double traceAll = 0.0, roomAll = 0.0, traceLate = 0.0, roomLate = 0.0;
	bool byPlace = curve != NULL && curveBins >= SND_MIX_EARLY_NEAR_BINS;
	bool lateByPlace = byPlace && curveBins >= SND_MIX_EARLY_BINS;
	for ( int k = 0; k < SND_MIX_EARLY_BINS; k++ )
	{
		const bool early = k < SND_MIX_EARLY_NEAR_BINS;
		blend[k] = k < SND_MIX_LATE_BLEND_FROM ? 0.0 : (double)( k - SND_MIX_LATE_BLEND_FROM + 1 ) / ( SND_MIX_EARLY_BINS - SND_MIX_LATE_BLEND_FROM + 1 );
		goal[k] = 0.0;
		for ( int b = 0; b < 3 && ( early ? byPlace : lateByPlace ); b++ )
		{
			const float v = curve[b * curveBins + k];
			const bool fine = v >= 0.0f && v <= FLT_MAX;		// not a number fails both
			byPlace = early ? byPlace && fine : byPlace;
			lateByPlace = lateByPlace && fine;
			goal[k] += fine ? twoPi * SndMixEarly_Corr( bands, b, b, 0 ) * v : 0.0;
		}
		trace[k] = goal[k];
		const double m = roomBins[k] > 0.0 && roomBins[k] <= DBL_MAX ? roomBins[k] : 0.0;
		if ( early )
		{
			traceAll += goal[k];
			roomAll += m;
		}
		else
		{
			traceLate += ( 1.0 - blend[k] ) * goal[k];
			roomLate += ( 1.0 - blend[k] ) * m;
		}
	}
	byPlace = byPlace && traceAll > 0.0 && traceAll <= DBL_MAX && roomAll > 0.0 && roomAll <= DBL_MAX;	//puncho - TE7b r1: AXTE7A2B-M-1
	lateByPlace = lateByPlace && byPlace && traceLate > 0.0 && traceLate <= DBL_MAX && roomLate > 0.0 && roomLate <= DBL_MAX;
	//puncho - TE7b r2: AXTE7B-M-1: a lambda not finite (a ratio past DBL_MAX) leaves the law by place
	byPlace = byPlace && roomAll / traceAll > 0.0 && roomAll / traceAll <= DBL_MAX;
	lateByPlace = lateByPlace && byPlace && roomLate / traceLate > 0.0 && roomLate / traceLate <= DBL_MAX;
	info.rest = byPlace ? 1 : 0;
	info.restLate = lateByPlace ? 1 : 0;
	info.lambda = byPlace ? roomAll / traceAll : 1.0;
	info.lambdaLate = lateByPlace ? roomLate / traceLate : 1.0;
	// by place a goal under what the noise's floor plays (SND_MIX_EARLY_MIN_H^2 M_k, where the bin misses anyway) is that
	// floor, so a bin his probe traced near silent does not hold the taps that land in it at his point to nothing
	for ( int k = 0; k < SND_MIX_EARLY_BINS; k++ )
	{
		const double m = roomBins[k] > 0.0 && roomBins[k] <= DBL_MAX ? roomBins[k] : 0.0;
		const double least = (double)SND_MIX_EARLY_MIN_H * SND_MIX_EARLY_MIN_H * m;
		const bool early = k < SND_MIX_EARLY_NEAR_BINS;
		const double want = early ? info.lambda * goal[k] : ( 1.0 - blend[k] ) * info.lambdaLate * goal[k] + blend[k] * m;
		goal[k] = ( early ? byPlace : lateByPlace ) ? ( want > least ? want : least ) : roomBins[k];
	}
	//puncho end
	for ( int t = 0; t < count; t++ )
	{
		double all = 0.0;
		for ( int k = 0; k < SND_MIX_EARLY_BINS; k++ )
		{
			all += own[t][k];
		}
		for ( int k = 0; k < SND_MIX_EARLY_BINS; k++ )
		{
			split[t][k] = all > 0.0 ? own[t][k] / all : 0.0;
		}
	}
	for ( int k = 0; k < SND_MIX_EARLY_BINS; k++ )
	{
		heard[k] = roomBins[k] > 0.0 && roomBins[k] <= DBL_MAX;
		target[k] = heard[k] ? hold * goal[k] : 0.0;		//puncho - TE7b (D9): the hold's share of the goal
		binEnergy[k] *= room;
	}
	for ( int pass = 0; pass <= SND_MIX_EARLY_HOLD_PASSES; pass++ )
	{
		// each bin's taps at the room's level, as the line plays them (the first pass's measured above)
		if ( pass > 0 )
		{
			if ( !smooth )
			{
				SndMixEarly_BinTaps( response, first, scale, count, binEnergy );	//puncho - TE7b r1: exact as played
			}
			for ( int k = 0; k < SND_MIX_EARLY_BINS; k++ )
			{
				if ( smooth )
				{
					binEnergy[k] = 0.0;
					for ( int t = 0; t < count; t++ )
					{
						binEnergy[k] += scale[t] * scale[t] * own[t][k];	//puncho - TE7b r1: AXTE7A2B-O-1
					}
				}
				binEnergy[k] *= room;
			}
		}
		double worst = 1.0, ratio[SND_MIX_EARLY_BINS];
		for ( int k = 0; k < SND_MIX_EARLY_BINS; k++ )
		{
			ratio[k] = heard[k] && binEnergy[k] > target[k] ? target[k] / binEnergy[k] : 1.0;
			worst = ratio[k] < worst ? ratio[k] : worst;
		}
		if ( !( worst < 1.0 / ( 1.0 + SND_MIX_EARLY_HOLD_SLACK ) ) )
		{
			break;
		}
		//puncho - TE7b r1: AXTE7A2B-O-1: not settled after the passes (taps shared by bins held unlike), the scales stand as
		// the passes left them: a bin may stand a little over the hold, and its h is still made from what its taps play.
		// The one scale on every tap that used to end it moved every tap by up to 25 dB between neighbouring points
		if ( pass == SND_MIX_EARLY_HOLD_PASSES )
		{
			break;
		}
		// each tap scaled by its bins' ratios as its own energy is shared among them (a tap in one bin: that bin's)
		for ( int t = 0; t < count; t++ )
		{
			double by = 0.0, in = 0.0;
			for ( int k = 0; k < SND_MIX_EARLY_BINS; k++ )
			{
				by += split[t][k] * ratio[k];
				in += split[t][k];
			}
			scale[t] *= sqrt( by + ( in < 1.0 ? 1.0 - in : 0.0 ) );
		}
	}
	//puncho start - TE7b (D9): the span carried whole. lambda above makes the span of lambda T_k the room's; where the h hold
	// takes a bin, that bin plays its taps and SND_MIX_EARLY_MIN_H^2 or _MAX_H^2 of M_k instead, and the span would miss the
	// room's (by up to 1.2 dB on tester2). So lambda is solved on what the bins play (SndMixEarly_SpanLambda). Each free bin
	// then plays lambda T_k, the span sum M_k (at w 1 the first 80 ms are the room's, and the refill's quadratic, which only
	// needs that sum, stays exact at every w). The taps keep the hold they took under the first lambda
	//puncho - TE7a3 (D9): the late span the same way, its own lambda over bins 8..15, its blend toward M_k kept
	if ( byPlace )
	{
		info.lambda = SndMixEarly_SpanLambda( binEnergy, roomBins, heard, trace, blend, 0, SND_MIX_EARLY_NEAR_BINS, info.lambda );
	}
	if ( lateByPlace )
	{
		info.lambdaLate = SndMixEarly_SpanLambda( binEnergy, roomBins, heard, trace, blend, SND_MIX_EARLY_NEAR_BINS, SND_MIX_EARLY_BINS,
												  info.lambdaLate );
	}
	//puncho end
	double all = 0.0, cutAll = 0.0, refillAll = 0.0, tapsAll = 0.0, goalAll = 0.0, tapsEarly = 0.0;
	for ( int k = 0; k < SND_MIX_EARLY_BINS; k++ )
	{
		const bool early = k < SND_MIX_EARLY_NEAR_BINS;		//puncho - TE7a3: bins 8..15 the late span's
		// the share as played (the hold's slack and all, so the bin keeps M_k), never past the mixer's least cut
		const double s = heard[k] ? ( binEnergy[k] > 0.0 ? binEnergy[k] / roomBins[k] : 0.0 ) : 0.0;
		double h = sqrt( 1.0 - ( s < SND_MIX_EARLY_MAX_SHARE ? s : SND_MIX_EARLY_MAX_SHARE ) );
		//puncho start - TE7b (D9): by place the noise makes up what the taps leave of lambda T_k, held, the hold counted
		//puncho - TE7a3 (D9): a late bin's goal ( 1 - blend_k ) lambdaLate T_k + blend_k M_k
		if ( ( early ? byPlace : lateByPlace ) && heard[k] )
		{
			const double goalNow = ( 1.0 - blend[k] ) * ( early ? info.lambda : info.lambdaLate ) * trace[k] + blend[k] * roomBins[k];
			const double want = ( goalNow - ( binEnergy[k] > 0.0 ? binEnergy[k] : 0.0 ) ) / roomBins[k];
			const double low = (double)SND_MIX_EARLY_MIN_H * SND_MIX_EARLY_MIN_H, high = (double)SND_MIX_EARLY_MAX_H * SND_MIX_EARLY_MAX_H;
			h = !( want >= low ) ? SND_MIX_EARLY_MIN_H : want > high ? SND_MIX_EARLY_MAX_H : sqrt( want );	//puncho - TE7b r2: AXTE7B-M-1
			info.bitten += !( want >= low ) || want > high ? 1 : 0;
			goalAll += early ? goalNow : 0.0;
		}
		//puncho end
		out.h[k] = (float)h;
		// the refill and the print's g are the early span's (bins 0..7: the voices' early extra refills them alone)
		all += early && heard[k] ? roomBins[k] : 0.0;
		cutAll += early && heard[k] ? roomBins[k] * h * h : 0.0;
		refillAll += early && heard[k] ? roomBins[k] * ( h - 1.0 ) : 0.0;
		tapsAll += binEnergy[k];
		tapsEarly += early ? binEnergy[k] : 0.0;
	}
	//puncho - TE7b r1: AXTE7A2B-M-1: the sums a number (M_k each under DBL_MAX can still sum past it; a bin's taps at the
	// room's level can overflow): else no refill and no cut
	const bool summed = all > 0.0 && all <= DBL_MAX && cutAll <= DBL_MAX && refillAll >= -DBL_MAX && refillAll <= DBL_MAX;
	const double playedRoom = played * room;
	info.held = summed ? 1.0 - cutAll / all : 0.0;
	if ( byPlace )
	{
		info.held = goalAll > 0.0 && tapsEarly <= DBL_MAX ? tapsEarly / goalAll : 0.0;	//puncho - TE7b: the taps' share of the targets
	}
	info.scale = playedRoom > 0.0 && playedRoom <= DBL_MAX && tapsAll <= DBL_MAX ? sqrt( tapsAll / playedRoom ) : 0.0;	// the hold's amplitude on the taps, energy-weighted
	out.refill = summed ? (float)( refillAll / all ) : 0.0f;
	out.cut = summed ? (float)sqrt( cutAll / all ) : 1.0f;
	//puncho end
	double weights = 0.0, paths = 0.0, weightsLate = 0.0, pathsLate = 0.0;
	for ( int t = 0; t < count; t++ )
	{
		//puncho - TE7a2b: the tap's own scale (build 161's one, the same float, without the bins)
		const float level = (float)( sqrt( roomEarly / probeEarly ) * scale[t] );
		double energy = 0.0;
		for ( int o = 0; o < 2; o++ )
		{
			for ( int b = 0; b < 3; b++ )
			{
				//puncho - TE7b r1: AXTE7A2B-M-1: a gain that is not a number (an overflow on a crafted bake) is 0, before the sum
				const float gain = out.taps[t].gain[o][b] * level;
				out.taps[t].gain[o][b] = fabsf( gain ) <= FLT_MAX ? gain : 0.0f;	// not a number fails it too
				energy += (double)out.taps[t].gain[o][b] * out.taps[t].gain[o][b];
			}
		}
		//puncho - TE7a3 (D10): D is window A's taps' (the first windowA; -1 all), so the late taps read the early row's w
		if ( windowA < 0 || t < windowA )
		{
			weights += energy;			//puncho - TE4: a dropped tap's gains are 0: it weighs nothing
			paths += energy * path[t];
		}
		else
		{
			weightsLate += energy;		//puncho - TE7a4 (D10): D_l, window B's
			pathsLate += energy * path[t];
		}
	}
	info.path = weights > 0.0 && weights <= DBL_MAX ? paths / weights : 0.0;	//puncho - TE7b r1: AXTE7A2B-M-1
	//puncho start - TE7a4 (D10): D_l and the late weight's ratio ( D_e / D_l )^2 (1, w_l = w, without both); window A's count
	info.pathLate = weightsLate > 0.0 && weightsLate <= DBL_MAX ? pathsLate / weightsLate : 0.0;
	const double ratio = info.path > 0.0 && info.pathLate > 0.0 ? info.path / info.pathLate : 1.0;
	out.lateRatio2 = ratio > 0.0 && ratio <= 1e3 ? (float)( ratio * ratio ) : 1.0f;
	out.numEarly = (unsigned int)( windowA < 0 || windowA > count ? count : windowA );
	//puncho end
}
//puncho end

//puncho start - TE8 (TE8-DESIGN 2, 3; TE8-DESIGN-R1 1, 2, 4; DR-760, DR-762, DR-763): source-side echoes. Up to
// SND_MIX_SOURCE_LINES sounds in his room that a wall muffles (their wall loss over SND_MIX_SOURCE_MIN_LOSS) each play their own
// order-1 echoes on a small line of their own: the sound's own point S mirrored in the planes the bake's mirror taps name, the
// path proved by its own legs, its level the dry this sound would play at the path's length times the wall (no fixed gain).
// The rules here are pure, shared with the offline host (echo_bins) and ported by the oracle (te8/oracle/source.py --r1);
// SND_MIX_SOURCE_LINES and SND_MIX_SOURCE_TAPS are with the frame's record (sndMixSource_t), above
#define SND_MIX_SOURCE_MIN_LOSS		3.0f		// dB: a new holder's wall loss over this (u over 0.71)
#define SND_MIX_SOURCE_OFF			0.0625		// units: S and L each over this far off a plane (1/16)
#define SND_MIX_SOURCE_PULL			1.0			// units: a leg's ends off S, L and the wall
#define SND_MIX_SOURCE_WALL			2.0			// units: the on-wall ray's reach out of the wall and behind it
#define SND_MIX_SOURCE_PARALLEL		0.95		// the on-wall ray's hit, within this of the plane's normal
//puncho - DR-763: the root 1 + 2 w^2 a + w^2 a^2 - q keeps over 0.09 + s u^2 ( 0.91 - h ) only while the hold h is 0.91 or under
#define SND_MIX_SOURCE_MAX_HOLD		0.91

// The mirror path of S in one plane (unit normal, then normal . x on it): S and L on one side, each over SND_MIX_SOURCE_OFF off
// it; image the image of S in it, X where the image-to-L line meets it, d the path |image - L| (units), side +1 or -1 the side
// they stand on. False: no such path (the side test, before any ranking: TE8-DESIGN-R1 4)
static inline bool SndMixSource_Foot( const double plane[4], const double S[3], const double L[3], double image[3], double X[3], double* d,
									  double* side )
{
	const double hs = plane[0] * S[0] + plane[1] * S[1] + plane[2] * S[2] - plane[3];
	const double hl = plane[0] * L[0] + plane[1] * L[1] + plane[2] * L[2] - plane[3];
	if ( !( fabs( hs ) > SND_MIX_SOURCE_OFF && fabs( hl ) > SND_MIX_SOURCE_OFF ) || ( hs > 0.0 ) != ( hl > 0.0 ) )
	{
		return false;
	}
	const double t = hs / ( hs + hl );
	double length = 0.0;
	for ( int k = 0; k < 3; k++ )
	{
		image[k] = S[k] - 2.0 * hs * plane[k];
		X[k] = image[k] + ( L[k] - image[k] ) * t;
		length += ( L[k] - image[k] ) * ( L[k] - image[k] );
	}
	*d = sqrt( length );
	*side = hl > 0.0 ? 1.0 : -1.0;
	return *d > 0.0;
}

// TE8-DESIGN-R1 4: the path's legs and its on-wall ray as the caller traces them (three Translations a tap). Each leg's wall end
// is X moved SND_MIX_SOURCE_PULL off the wall along its normal toward S and L (1 unit off the plane at any angle, clear of the
// trace's 0.25); its other end S or L pulled SND_MIX_SOURCE_PULL toward it; a leg SND_MIX_SOURCE_PULL x 2 long or less is not
// traced. legs[ n ] from, to: S's leg first; returns their count, 0 to 2. wall: the on-wall ray, SND_MIX_SOURCE_WALL out of X
// to as far behind it; a hit within SND_MIX_SOURCE_PARALLEL of the plane's normal keeps the tap (no hit: the wall has ended)
static inline int SndMixSource_Legs( const double plane[4], const double S[3], const double L[3], const double X[3], const double side,
									 double legs[2][2][3], double wall[2][3] )
{
	double foot[3];
	for ( int k = 0; k < 3; k++ )
	{
		foot[k] = X[k] + SND_MIX_SOURCE_PULL * side * plane[k];
		wall[0][k] = X[k] + SND_MIX_SOURCE_WALL * side * plane[k];
		wall[1][k] = X[k] - SND_MIX_SOURCE_WALL * side * plane[k];
	}
	int count = 0;
	for ( int leg = 0; leg < 2; leg++ )
	{
		const double* const point = leg == 0 ? S : L;		// the leg's far end; its other end is the foot
		double away[3];
		double length = 0.0;
		for ( int k = 0; k < 3; k++ )
		{
			away[k] = foot[k] - point[k];
			length += away[k] * away[k];
		}
		length = sqrt( length );
		if ( !( length > 2.0 * SND_MIX_SOURCE_PULL ) )
		{
			continue;
		}
		for ( int k = 0; k < 3; k++ )
		{
			const double pulled = point[k] + away[k] / length * SND_MIX_SOURCE_PULL;
			legs[count][0][k] = leg == 0 ? pulled : foot[k];	// S's leg from S, L's leg toward L: the order the design names
			legs[count][1][k] = leg == 0 ? foot[k] : pulled;
		}
		count++;
	}
	return count;
}

// A mono sound's dry to stereo as idSoundVoice_Base::CalculateSurround spreads it (FL and FR at 45 degrees, the linear pan of
// SND_CONSTANT_POWER_PAN 0, the omni level 1 / 2 inside the inner radius): its two gains' mean square, an ear's share of the dry's
// energy, for a source at rel (units, his frame: x forward, y left) and the shader's inner radius (units). The source taps' a and
// b keep the ears' mean at 1, so a tap is played as the dry the sound would play from its image times this
static inline double SndMixSource_EarPan( const double rel[2], const double inner )
{
	const double square = rel[0] * rel[0] + rel[1] * rel[1];
	if ( square <= 0.01 )
	{
		return 0.25;		// on top of him: both outputs at the omni level 0.5
	}
	const double distance = sqrt( square );
	const double x = rel[0] / distance, y = rel[1] / distance;
	const double spread = inner > 0.0 && distance < inner ? distance / inner : 1.0;
	const double omni = 0.5 * ( 1.0 - spread );
	const double c = 0.70710678118654752440;
	const double dots[2] = { c * x + c * y, c * x - c * y };
	const int a = dots[1] > dots[0] ? 1 : 0;
	const double toA = sqrt( ( c - x ) * ( c - x ) + ( ( a == 0 ? c : -c ) - y ) * ( ( a == 0 ? c : -c ) - y ) );
	const double toB = sqrt( ( c - x ) * ( c - x ) + ( ( a == 0 ? -c : c ) - y ) * ( ( a == 0 ? -c : c ) - y ) );
	const double gainA = toB / ( toA + toB ) * spread + omni, gainB = toA / ( toA + toB ) * spread + omni;
	return 0.5 * ( gainA * gainA + gainB * gainB );
}

// One candidate tap as the fill reads it: its plane, the baked mirror tap's energy (the shapes' unit, 0 dB is 4 pi E = 1) and
// path at its probe (units), the dry this sound plays at the candidate's path (A_dry( d ), the energy law's at d with no wall
// loss, times the ear's share SndMixSource_EarPan gives toward the image) over the send as played (the line is fed by the send),
// its key (never 0) and whether its legs and on-wall ray proved it clear at this S and L (0: silent, its energy kept out)
struct sndMixSourceIn_t
{
	double				plane[4];
	double				energy[3];
	double				length;
	double				dryOverSend;
	unsigned int		key;
	int					valid;
};

// What one source set came to: the played energy of its taps over the room's (sigma, before and after the hold), their scale by
// the hold, the taps that play and the nearest delay among them
struct sndMixSourceInfo_t
{
	double				sigma;			// the taps' played energy at a unit send over sum M_k (P's bins 0..7), before the hold
	double				held;			// after it: at most the hold
	double				scale;			// the hold's amplitude on every tap; 1: not held
	int					playing;		// taps with a gain not 0
	double				nearest;		// their least delay, samples; -1 none
	double				played[SND_MIX_SOURCE_PROVED];	//puncho - TE8 r1: each tap's played energy before the hold (0: silent)
};

/*
SndMixSource_Fill: a source set at S and L (units), his frame axis (rows forward, left, up) from count candidates (at most
SND_MIX_SOURCE_PROVED, index for index into taps; TE8 r1). Each: its path (SndMixSource_Foot; none, a dropped tap at the line's end), its
delay ( d - r ) / c past the direct (r = |S - L|), samples; past SND_MIX_EARLY_MAX_DELAY (80 ms) none; under 2 ms none and to 3 ms
the floor's ramp (SndMixEarly_DelayFade); a tap not valid silent at its delay. Its energy a band as SndMixEarly_Fill moves a tap
to the path: e x max( Dp, dMin )^2 / max( d, dMin )^2 x exp( -air ( d - Dp ) ), held to SND_MIX_EARLY_MAX_RETIME; its gain a band
dryOverSend x sqrt( 4 pi e' ) x max( d, dMin ) (the bake's energy with its 1 m spreading taken out: the wall's reflectance and the
air, at the dry the sound plays at d; TE8-DESIGN-R1 2), raised by what the line's read takes from the band at its fraction,
times the floor's fade; panned by ( image - L ) in his frame, y held to SND_MIX_EARLY_MAX_PAN, a sqrt( 1 + y ) and b sqrt( 1 - y ).
sigma: the taps' played energy (an ear's mean: each tap's bands and their cross terms as the line plays them) over roomSum,
held to maxShare (SND_MIX_EARLY_MIN_SHARE .. SND_MIX_SOURCE_MAX_HOLD) by one scale on every tap. The taps' keys are the caller's
*/
static inline void SndMixSource_Fill( const sndMixSourceIn_t* in, const int count, const double S[3], const double L[3],
									  const float axis[3][3], const double dMin, const double maxShare, const double roomSum,
									  const sndMixEarlyBands_t& bands, sndMixEarlyTap_t* taps, sndMixSourceInfo_t& info )
{
	const double fourPi = 12.56637061435917295384;
	memset( &info, 0, sizeof( info ) );
	info.scale = 1.0;
	info.nearest = -1.0;
	const int n = count < 0 ? 0 : count > SND_MIX_SOURCE_PROVED ? SND_MIX_SOURCE_PROVED : count;	//puncho - TE8 r1: the proved candidates
	const double r = sqrt( ( S[0] - L[0] ) * ( S[0] - L[0] ) + ( S[1] - L[1] ) * ( S[1] - L[1] ) + ( S[2] - L[2] ) * ( S[2] - L[2] ) );
	double played = 0.0;
	for ( int t = 0; t < n; t++ )
	{
		sndMixEarlyTap_t& tap = taps[t];
		memset( tap.gain, 0, sizeof( tap.gain ) );
		tap.key = in[t].key;
		tap.delay = SND_MIX_EARLY_MAX_DELAY;
		double image[3], X[3], d = 0.0, side = 0.0;
		if ( !SndMixSource_Foot( in[t].plane, S, L, image, X, &d, &side ) )
		{
			continue;		// dropped: silent at the line's end
		}
		const double delay = ( d - r ) * SND_MIX_EARLY_METRES / SND_MIX_EARLY_SPEED * SND_MIX_EARLY_RATE;
		tap.delay = (float)( !( delay > 0.0 ) ? 0.0 : delay > SND_MIX_EARLY_MAX_DELAY ? SND_MIX_EARLY_MAX_DELAY : delay );
		const double fade = in[t].valid && delay <= SND_MIX_EARLY_MAX_DELAY ? SndMixEarly_DelayFade( delay ) : 0.0;
		if ( !( fade > 0.0 ) || !( in[t].dryOverSend > 0.0 && in[t].dryOverSend <= DBL_MAX ) )
		{
			continue;		// silent at its delay, its line tap gliding on
		}
		const double his = d * SND_MIX_EARLY_METRES > dMin ? d * SND_MIX_EARLY_METRES : dMin;
		const double at = in[t].length * SND_MIX_EARLY_METRES > dMin ? in[t].length * SND_MIX_EARLY_METRES : dMin;
		double amp[3];
		for ( int b = 0; b < 3; b++ )
		{
			const double moved = at * at / ( his * his ) * exp( -sndMixEarlyAir[b] * ( d - in[t].length ) * SND_MIX_EARLY_METRES );
			const double ratio = moved < SND_MIX_EARLY_MAX_RETIME ? moved : SND_MIX_EARLY_MAX_RETIME;
			const double e = in[t].energy[b] > 0.0 && in[t].energy[b] <= DBL_MAX && ratio > 0.0 ? in[t].energy[b] * ratio : 0.0;
			amp[b] = in[t].dryOverSend * sqrt( fourPi * e ) * his;
			const double heard = SndMixEarly_Cross( bands, b, b, tap.delay, tap.delay );
			amp[b] *= heard > 0.0 ? sqrt( SndMixEarly_Corr( bands, b, b, 0 ) / heard ) * fade : 0.0;
		}
		const double left = ( axis[1][0] * ( image[0] - L[0] ) + axis[1][1] * ( image[1] - L[1] ) + axis[1][2] * ( image[2] - L[2] ) ) / d;
		const double y = left > SND_MIX_EARLY_MAX_PAN ? SND_MIX_EARLY_MAX_PAN : left < -SND_MIX_EARLY_MAX_PAN ? -SND_MIX_EARLY_MAX_PAN : left;
		const double pan[2] = { sqrt( 1.0 + y ), sqrt( 1.0 - y ) };
		double energy = 0.0;
		for ( int j = 0; j < 3; j++ )
		{
			for ( int k = 0; k < 3; k++ )
			{
				energy += amp[j] * amp[k] * SndMixEarly_Cross( bands, j, k, tap.delay, tap.delay );	// the ears' mean: a^2 + b^2 = 2
			}
		}
		if ( !( energy > 0.0 && energy <= DBL_MAX ) )
		{
			continue;
		}
		for ( int o = 0; o < 2; o++ )
		{
			for ( int b = 0; b < 3; b++ )
			{
				tap.gain[o][b] = (float)( pan[o] * amp[b] );
			}
		}
		played += energy;
		info.played[t] = energy;		//puncho - TE8 r1
		info.playing++;
		info.nearest = info.nearest < 0.0 || delay < info.nearest ? delay : info.nearest;
	}
	const double hold = !( maxShare >= SND_MIX_EARLY_MIN_SHARE ) ? SND_MIX_EARLY_MIN_SHARE : maxShare > SND_MIX_SOURCE_MAX_HOLD ?
		SND_MIX_SOURCE_MAX_HOLD : maxShare;
	info.sigma = roomSum > 0.0 && roomSum <= DBL_MAX && played <= DBL_MAX ? played / roomSum : 0.0;
	if ( !( info.sigma > 0.0 && info.sigma <= DBL_MAX ) )
	{
		for ( int t = 0; t < n; t++ )
		{
			memset( taps[t].gain, 0, sizeof( taps[t].gain ) );	// no room level, or nothing plays: no tap sounds, each at its delay
		}
		memset( info.played, 0, sizeof( info.played ) );	//puncho - TE8 r1
		info.sigma = 0.0;
		info.playing = 0;
		info.nearest = -1.0;
		return;
	}
	info.held = info.sigma > hold ? hold : info.sigma;
	info.scale = info.sigma > hold ? sqrt( hold / info.sigma ) : 1.0;
	for ( int t = 0; t < n && info.scale != 1.0; t++ )
	{
		for ( int o = 0; o < 2; o++ )
		{
			for ( int b = 0; b < 3; b++ )
			{
				taps[t].gain[o][b] = (float)( taps[t].gain[o][b] * info.scale );
			}
		}
	}
}

//puncho start - TE8 r1 (AXTE8-P-1, DR-765: (a')): the taps a line carries, of a fill's count candidates: its playing taps' strongest
// SND_MIX_SOURCE_TAPS by their played energy (info.played), a tie to the lower key (the plane's id + 1). carried[ t ] 1 for each;
// returns how many. Refilled with only these valid, sigma and the hold count what the line plays
static inline int SndMixSource_Carry( const sndMixSourceIn_t* in, const int count, const sndMixSourceInfo_t& info, unsigned char* carried )
{
	const int n = count < 0 ? 0 : count > SND_MIX_SOURCE_PROVED ? SND_MIX_SOURCE_PROVED : count;
	int taken = 0;
	for ( int t = 0; t < n; t++ )
	{
		carried[t] = 0;
	}
	for ( int k = 0; k < SND_MIX_SOURCE_TAPS; k++ )
	{
		int best = -1;
		for ( int t = 0; t < n; t++ )
		{
			if ( carried[t] || !( info.played[t] > 0.0 ) )
			{
				continue;
			}
			best = best < 0 || info.played[t] > info.played[best] || ( info.played[t] == info.played[best] && in[t].key < in[best].key ) ? t : best;
		}
		if ( best < 0 )
		{
			break;
		}
		carried[best] = 1;
		taken++;
	}
	return taken;
}
//puncho end

// DR-763: the share a holder's line plays is q = ( u fade )^2 sigma held, at most u^2 h; a value the frame carries is held to
// 0 .. u^2 h (not a number: 0), h to SND_MIX_EARLY_MIN_SHARE .. SND_MIX_SOURCE_MAX_HOLD, u to 0 .. 1
static inline float SndMixSource_Q( const float q, const float u, const float h )
{
	const float uu = !( u > 0.0f ) ? 0.0f : u >= 1.0f ? 1.0f : u * u;
	const float hh = !( h >= (float)SND_MIX_EARLY_MIN_SHARE ) ? (float)SND_MIX_EARLY_MIN_SHARE : h > (float)SND_MIX_SOURCE_MAX_HOLD ?
		(float)SND_MIX_SOURCE_MAX_HOLD : h;
	const float top = uu * hh;
	return !( q > 0.0f ) ? 0.0f : q < top ? q : top;
}

// DR-763: a holder's weight in his set while its line plays. q (SndMixSource_Q's) 0: w, build 176's, by this branch. Else
// s = q / ( u^2 h ), 0 .. 1, and w_eff^2 = w^2 - s max( 0, w^2 - ( 1 - u^2 ) ): his set gives up for this voice what its line plays,
// so the root 1 + 2 w_eff^2 a + w_eff^2 a^2 - q stays at least 0.09 + s u^2 ( 0.91 - h ) (the code's own bound, 1 + 2 w^2 a + w^2 a^2
// >= 1 - 0.91 w^2). Every reader of the voice's w takes this one value: the echo send, the late share, the root and the release
static inline float SndMixSource_Weight( const float w, const float u, const float q, const float h )
{
	if ( !( q > 0.0f ) )
	{
		return w;
	}
	const float uu = !( u > 0.0f ) ? 0.0f : u >= 1.0f ? 1.0f : u * u;
	const float hh = !( h >= (float)SND_MIX_EARLY_MIN_SHARE ) ? (float)SND_MIX_EARLY_MIN_SHARE : h > (float)SND_MIX_SOURCE_MAX_HOLD ?
		(float)SND_MIX_SOURCE_MAX_HOLD : h;
	if ( !( uu > 0.0f ) )
	{
		return w;
	}
	const float s0 = q / ( uu * hh );
	const float s = s0 < 1.0f ? s0 : 1.0f;
	const float over = w * w - ( 1.0f - uu );
	const float w2 = w * w - s * ( over > 0.0f ? over : 0.0f );
	return w2 > 0.0f ? sqrtf( w2 ) : 0.0f;
}
//puncho end

class idSoundMixer						// one caller at a time; the calling thread has flush-to-zero and denormals-are-zero set
{
public:
						idSoundMixer();
	static size_t		MemoryBytes();
	bool				Init( void* memory );	// MemoryBytes() bytes, 16-aligned; clears every byte of it
	void				Shutdown();
	void				Block( const sndMixFrame_t& frame, sndMixStatus_t& status, float* out );	// 441 * numOut floats, interleaved

private:
	void*				storage;		//puncho - DR-288: caller-owned state, never a frame or sample pointer
#if defined( USE_SOUND_MIXER )
	idSoundFieldDecode	fieldDecode;	// CIPIC-124 768-pt PFFFT FOA binaural decoder
public:
	bool				HeadphonesReady() const;
	//puncho - DL6 (R-DL-11, WP-DL section 8): one slot's applied state after the last Block; false: none (no storage,
	// a slot out of range). The caller is the mixer's own thread, between Blocks
	bool				Probe( int slot, sndMixProbe_t& out ) const;
	//puncho - DL6 r2 (AXDL6-4): a restart's or shutdown's last block on a still-open sink, in place of a Block: the last
	// block's output (dry and wet returns alike) reflected through its newest frame times the release, 0 from frame 131,
	// once, where the energy law played into it and numOut is the outputs it had; else 0. Returns whether it played
	bool				Declick( float* out, int numOut );
	//puncho - DL6 r3 (AXDL6R-4): a closing request's steps on the hardware's gate (SND_MIX_GATE_*): the value a pull moves
	// the gate to (the gate itself: none), declick set where it plays Declick; and whether the closing wait ends (the
	// request's declick drained, no request standing, or the limit reached)
	//puncho - DL8b2 (AXDL6R2-1): a pull moves only an asked gate (to claimed); GateWaitDone also ends at a refused one
	static unsigned int	GatePull( unsigned int gate, bool* declick );
	static bool			GateWaitDone( unsigned int gate, unsigned long long waitedUs );
	//puncho start - DL8b2: at the class's end (DR-586).
	// AXDL6R2-1: the gate the closing wait reads: a claimed request's as its buffer stands (SND_MIX_CLOSE_*: submitted,
	// played, refused); any other gate as it is. The sink's witness, not a count of later pulls
	static unsigned int	GateSink( unsigned int gate, unsigned int closing );
	// Carried row 35 (the restart timing): whether the last block's output carries the energy law (Declick would play
	// it); the caller is the mixer's own thread, between Blocks. False: a stock stream, which closes as build 129 did
	bool				OutputEnergy() const;
	// AXDL6-7: on, each Block keeps every mixed slot's first applied values for Probe (sndMixProbe_t's first); off
	// (Init's) keeps none, so the engine's Blocks do no more work. The caller is the mixer's own thread, between Blocks
	void				ProbeFirst( bool on );
	//puncho end
# endif
};

#endif // __SND_MIXER_H__
