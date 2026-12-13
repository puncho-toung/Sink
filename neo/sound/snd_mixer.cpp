//puncho - C3c-M: caller-owned, bounded block mixing; no engine state.
#include "snd_mixer.h"
#if defined( USE_SOUND_MIXER )
#include "snd_irbuilder.h"	//puncho - TE3 (trap 13): SndIR_Butterworth4, the tap line's band sections
//puncho - TE5 (Carbon's P-4): the tap line's read four samples at a time; SND_MIX_LINE_PLAIN keeps only its scalar twin,
// which computes the same expressions in the same order, so both give the same bits
#if !defined( SND_MIX_LINE_PLAIN ) && ( defined( _M_X64 ) || defined( __x86_64__ ) )
#define SND_MIX_LINE_SSE2 1
#include <emmintrin.h>
#else
#define SND_MIX_LINE_SSE2 0
#endif
#endif
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <assert.h>
#include <float.h>

struct sndMixSlot_t
{
	sndVoiceState_t	voice;
	unsigned char	played;
};

//puncho - R2a (R-R2-7): a room slot's applied filter and encode, and its close
struct sndMixRoomSlot_t
{
	float			z[2];			// the one-pole's last output per convolver output
	float			filterCoef;		// coefficient last applied
	float			encode[2][4];	// gains last applied, finite
	unsigned int	incarnation;
	int				fadeLeft;		// consumed blocks of the close left, SND_MIX_FADE_BLOCKS while not closing
	unsigned char	wasLive;
	unsigned char	reserved[3];
	float			earlyPlace;		//puncho - PB5: the listener's place extra last applied (the entry's earlyPlace, decoded)
#if defined( USE_SOUND_MIXER )
	float			zZX[2];			// one-pole state for twin FOA (Z, X) outputs
	float			foaWeight;		// own-room 3D FOA weight last applied
	unsigned char	foaActive;		// 1 while twin Z/X convolver and FOA head rotation are active on this slot
	unsigned char	foaWarmAge;		// F3-01: blocks elapsed since twin started cold over an existing main tail
	unsigned char	foaWarmSpan;	// F3-01: warmup block span (0..48; 0 = full rotation immediately)
	unsigned char	foaReserved;
#endif
	//puncho - TE4 (D7): TE3's echoCut is gone: no slot cuts its early partitions, each voice's own early extra carries its cut
};

#if defined( USE_SOUND_MIXER )
//puncho start - TE3 (TE-DESIGN D6, traps 3, 9, 10, 13): the tap line. One line plays one room slot at a time (P's). Its
// input is the slot's early partitions' own (E + L at the input gain, before the cut), split into the IR builder's three
// bands, each kept in a ring of SND_MIX_EARLY_RING samples written twice (at i and i + SND_MIX_EARLY_RING), so every read of
// a block is one contiguous span. A tap reads its three bands at its delay with linear interpolation, the delay and the
// six gains ramped across the block from the applied to the target, into the slot's outputs a and b at the early gain.
// A set (one serial) keeps each tap's index; a new serial crosses over SND_MIX_EARLY_FADE_BLOCKS blocks, linear in
// amplitude (the same plane chain mirrors the listener to the same image whatever the probe: those taps are coherent)
//puncho - TE4 (D7): its input is now its own row, echo, which only the voices of P's room write, each at its weight
//puncho - TE5 (traps 2, 3; TE3's C-2 and doubt; Carbon's P-4): TE3's two sets of taps (the one in play, the one crossing
// out) are one pool of SND_MIX_LINE_TAPS line taps, each the frame's tap of one key. While the serial stands a tap of the
// same key (the same plane chain, his probe changed) keeps its line tap: its delay glides on from where it is and its level
// to the new; a key new to the set fades in and a key gone fades out, each over SND_MIX_EARLY_FADE_BLOCKS blocks; a new
// serial (a new room, a cut, a jump) crosses every tap over. A delay follows its target through a critically damped glide
// whose time constant is the record's glide (the main thread's update interval, at least SND_MIX_LINE_MIN_GLIDE), so a
// walking echo's pitch moves smoothly, never in steps at the update rate, and never overshoots when he stops; the gains
// glide linearly to theirs over that interval in whole blocks. The read is 4-point (SndMixEarly_Weights), in SSE2 four
// samples at a time wherever they share one whole delay (SndMix_LineRead)
#define SND_MIX_LINE_TAPS			( 2 * SND_MIX_EARLY_TAPS )	// a set in play and one crossing out
//puncho - TE5r2: AXTE5P-2: the main thread's key memo keeps as many chains as the pool has line taps
static_assert( SND_MIX_EARLY_KEYS == SND_MIX_LINE_TAPS, "TE5r2: the key memo is the line's size" );
#define SND_MIX_LINE_MIN_DELAY		1.0f		// the 4-point read's newest sample, x[ i + 2 ], is this block's at a delay of 1
#define SND_MIX_LINE_MIN_GLIDE		( 2.0 * SND_MIX_BLOCK )		// samples: a set reaches the mixer up to a block late
#define SND_MIX_LINE_MAX_GLIDE		( 20.0 * SND_MIX_BLOCK )
#define SND_MIX_LINE_GLIDE			735.0		// samples: the record's 0, 60 updates a second
#define SND_MIX_LINE_NONE			255			// slotOf: the frame's tap has no line tap
struct sndMixLineTap_t
{
	float			delay;			// applied at the last block's end
	float			rate;			// the delay's glide there, samples a sample
	float			level[2][3];	// the gains applied there before the fade
	float			step[2][3];		// a block's step of the gains' glide while glideLeft > 0
	float			toDelay;		// the target: the frame's while the tap is in its set, else its last
	float			toGain[2][3];
	unsigned int	key;			// the frame tap's
	unsigned int	serial;			// the set it was taken in
	int				glideLeft;		// blocks of the gains' glide left
	unsigned char	live;			// 0: free
	unsigned char	in;				// 1: in the frame's set (fading in, then held); 0: crossing out
	unsigned char	fade;			// the fade applied at the last block's end, in fifths: 0 .. SND_MIX_EARLY_FADE_BLOCKS
	unsigned char	claimed;		// the plan's: matched to a frame tap in this block
	unsigned char	late;			//puncho - TE7a4 (D10): window B's: it reads the late ring (the late row at w_l)
};
struct sndMixLine_t
{
	float			ring[3][2 * SND_MIX_EARLY_RING];
	float			b[SND_MIX_EARLY_SECTIONS][3];	// SndIR_Butterworth4's, as the builder's InitStreams makes them (Init)
	float			a[SND_MIX_EARLY_SECTIONS][2];
	float			state[SND_MIX_EARLY_SECTIONS][2];
	float			input[SND_MIX_BLOCK];
	float			bands[3][SND_MIX_BLOCK];
	float			sum[2][SND_MIX_BLOCK];
	//puncho - TE4 (D7): the line's only input, as earlyRows are the slot's early input: SndVoice_MixEarly adds each voice's
	// echo send here (w ( 1 + e ) its own send, its slot the line's), SndMix_Release a release's share; zero between blocks
	float			echo[SND_MIX_BLOCK];
	//puncho start - TE7a3 (TE7-DESIGN D7, D8; DR-717's carried item): the late row, each near voice's send at its w with no place
	// factor (partitions 8.. hear L alone, so PB5's ( 1 + e )( 1 + p ) is partitions 0..7's only), written beside echo while a set
	// by bin plays; lateInput its block at the input gain, the second near input's (partitions 8..15 at h_k - 1); lateSum the
	// taps' output from 3,528 samples, at the slot's late gain
	float			lateEcho[SND_MIX_BLOCK];
	float			lateInput[SND_MIX_BLOCK];
	float			lateSum[2][SND_MIX_BLOCK];
	//puncho end
	//puncho start - TE7a4 (TE7-DESIGN D10): lateEcho is now the late taps' row, each near voice at w_l (no place factor), split
	// into its own bands and ring, which window B's taps read; nearEcho the near late row, each near voice at c (its 80..160 ms
	// refill, SndVoice_EchoLate), which lateInput carries to partitions 8..15. The set's late words, held (SndMix_LineSettle)
	//puncho - TE7d r3: AXTE7A4-P-2: nearEcho and lateTapInput retired: lateEcho is the one late row (c = w_l), lateInput its block,
	// split for the late ring and fed to partitions 8..15
	float			lateBands[3][SND_MIX_BLOCK];
	float			lateState[SND_MIX_EARLY_SECTIONS][2];
	float			lateRing[3][2 * SND_MIX_EARLY_RING];
	float			lateRatio2;
	unsigned int	numEarly;
	//puncho end
	sndMixLineTap_t	taps[SND_MIX_LINE_TAPS];		//puncho - TE5: the pool (TE3's cur and old)
	unsigned char	slotOf[SND_MIX_EARLY_TAPS];	// the line tap frame tap t took last (a hint); SND_MIX_LINE_NONE
	unsigned int	serial;			// the set in play; 0: none (every tap crossing out)
	//puncho - TE7a2b (D5, D6): its bins' cuts and refill in place of TE3's one g: h_k - 1 the near input's targets, the
	// refill the voices' extras' (SndVoice_EchoExtra); all h 1 and refill 0 for none
	float			h[SND_MIX_EARLY_BINS];
	float			refill;
	float			glide;			// its glide, samples, SND_MIX_LINE_MIN_GLIDE .. SND_MIX_LINE_MAX_GLIDE
	unsigned int	incarnation;	// the slot's at the line's start
	int				slot;			// -1: idle (nothing read, no work)
	int				head;			// the ring index of this block's first sample
	float			inGain;			// the slot's input and early gains last applied
	float			earlyGain;
	float			lateGain;		//puncho - TE7a3 (D7): and its late gain, the taps' from 3,528 samples
	unsigned char	fresh;			// started this block: the gains snap, as the slot's own at its start
	unsigned char	reserved[3];
	//puncho - TE3r1: AXTE3P-2: blocks the rings may still hold a sample a tap reads (SND_MIX_EARLY_TAIL_BLOCKS after the
	// last block that wrote one, + 1 for that block); 0: the rings are all zero and the line reads and writes nothing
	int				tail;
};
//puncho end
//puncho start - TE8 (TE8-DESIGN 3; DR-762, DR-763): a source line. One chosen voice's own order-1 echoes on his set's slot,
// beside the listener's line: its row (that voice's own send once more at ( 1 + e ) its feed, min( u, sqrt( q / sigma ) )) at the
// listener's place and the slot's input gain, split by the listener line's band sections into one three-band ring, read by up to
// SND_MIX_SOURCE_TAPS taps a set by key with the line's glide and five-block crossover (SndMix_LineStep and SndMix_LineRead, the
// listener line's own), into the slot's outputs at its early gain. No late ring, no near input: its taps end at 80 ms
#define SND_MIX_SOURCE_POOL			( 2 * SND_MIX_SOURCE_TAPS )	// a set in play and one crossing out
struct sndMixSrcLine_t
{
	float			ring[3][2 * SND_MIX_EARLY_RING];
	float			state[SND_MIX_EARLY_SECTIONS][2];
	float			row[SND_MIX_BLOCK];		// the voice's source send and its release's share; zero between blocks
	//puncho - CR3 r5 (AXG-N-4): its input, bands and sum are sndMixSrcScratch_t's, one for the four lines
	sndMixLineTap_t	taps[SND_MIX_SOURCE_POOL];
	unsigned char	slotOf[SND_MIX_SOURCE_TAPS];	// as the listener line's
	unsigned int	serial;			// the set in play; 0: none (every tap crossing out)
	unsigned int	incarnation;	// the slot's at the line's start
	unsigned int	generation;		// the voice it hears (its command's); with voice -1 none
	int				voice;			// its mixer slot while the frame's set is in play; -1 none
	int				slot;			// -1: idle (nothing read, no work)
	int				head;
	int				tail;			// as the listener line's: blocks its ring may still hold a sample a tap reads
	unsigned int	used;			// the room slots' bits its row took a send or a release on this block
	float			glide;
	float			inGain;			// the slot's input and early gains last applied
	float			earlyGain;
	float			u, q, hold;		// this block's words for its voice: q held by SndMixSource_Q (0: the voice's w as build 176)
	float			feed;			// min( u, sqrt( q / sigma ) ): the voice's source send over its ( 1 + e ) own send
	//puncho - TE8 r1 (AXTE8-O-1, P-2; DR-765's split): the cap's q, the record's whenever the line hears its voice; q above (the root's
	// term and the feed) is it only while sigma is over 0, else 0
	float			qCap;
	unsigned char	fresh;
	unsigned char	reserved[3];
};
//puncho - CR3 r5 (AXG-N-4, DR-786): the source lines' one scratch (each line held its own: 10,584 B a line). Each array lives inside
// one SndMix_SourceInput or SndMix_SourceOut call alone (the input written whole before the split reads it, the bands before the
// ring takes them, the sum cleared before the taps add to it), and the lines run one after another in the room stage
struct sndMixSrcScratch_t
{
	float			input[SND_MIX_BLOCK];
	float			bands[3][SND_MIX_BLOCK];
	float			sum[2][SND_MIX_BLOCK];
};
//puncho end
#endif

#if defined( USE_SOUND_MIXER )
//puncho - DL6 (R-DL-11): one pointer-free residual a slot: the PCM its voice last played, kept every mixed block under
// either law (a stock voice's for its first steal by an energy one), and the one release drawn from it. A release is
// armed and mixed whole in one block, from frame 0, before any PCM is kept: no keep overwrites PCM a release still
// needs, no release is pending at a block's start, and nothing is queued. A window's last gain is folded into it.
//puncho - DL6 r2 (AXDL6-2, -3): an end of file's join is armed and mixed in its voice's own block, after its PCM is kept,
// from the frame after the last live one
struct sndMixResidual_t
{
	//puncho - CR3 r2 (AXCR-O-6): and the coupled send's own pole's row (pcm[3], its newest poleKept frames)
	float			pcm[4][SND_VOICE_RELEASE_FRAMES];	// L, R after the one-pole, the mono tap before it; newest last
	sndVoicePaths_t	paths;			// the gains at the join, on their rows and sources (r2: a join's held paths too)
	float			windowGain;		// the end window's gain at the newest frame, folded into the release
	unsigned int	generation;		// the voice the PCM is of
	int				count;			// frames held, the newest at SND_VOICE_RELEASE_FRAMES - 1
	unsigned char	releasing;
	unsigned char	channels;
	unsigned char	protectedVoice;
	unsigned char	tapKept;		// r3 (AXDL6R-2): the newest tapKept frames of pcm[2] hold the tap of the same frames
	//puncho - DL6 r3 (AXDL6R-3): a join's envelope: the cubic from phase (0 fresh; a stop's frame at the join; else a
	// running window's next step), times, where a stop and a window both run, the window's cubic from windowPhase (below
	// 0: windowGain held)
	float			phase;
	float			windowPhase;
	//puncho - PB5r1 (AXPB5C-1): the own send's early correction as a share of its gain (the place's extra e; 0 none): a
	// release adds that share of the own send's paths to the slot's early row, so the early part ends with the send's own
	// cubic, never a step
	float			earlyRatio;
	//puncho - TE4 (D7): and its echo send's share (w ( 1 + e ); 0 none), on the tap line's row where its slot has one
	float			echoRatio;
	float			lateRatio;		//puncho - TE7a3 (D8): and its late send's (w; 0 none), on the line's late row
	//puncho - TE8: and its source send's (( 1 + e ) feed; 0 none), on source line srcLine's row (-1 none)
	float			srcRatio;
	int				srcLine;
	//puncho - CR3 r2 (AXCR-O-6): the newest poleKept frames of pcm[3] hold the coupled send's own pole's row of the same
	// frames, as tapKept counts the tap's; a coupled path on the pole (sendTap 2) reflects those
	unsigned char	poleKept;
	unsigned char	poleReserved[3];
};
#endif

struct sndMixMemory_t
{
	float			scratch[SND_MIX_MAX_SRC_CHANNELS][SND_MIX_BLOCK];
	float			fetch[2 * SND_VOICE_FETCH_FRAMES];
	float			world[SND_MIX_MAX_OUT][SND_MIX_BLOCK];
	float			protectedRows[SND_MIX_MAX_OUT][SND_MIX_BLOCK];
	float			roomRows[SND_MIX_MAX_ROOMS][SND_MIX_BLOCK];		//puncho - R2a (R-R2-7)
	float			roomOut[SND_MIX_MAX_ROOMS][2][SND_MIX_BLOCK];
	//puncho - PB5: each room slot's early input (the convolver's E: its taps 0..3527 only), zero between blocks: a row a voice
	// or the listener's place wrote is cleared once its room stage has read it (or its slot is not live)
	float			earlyRows[SND_MIX_MAX_ROOMS][SND_MIX_BLOCK];
	float			bus[4][SND_MIX_BLOCK];							// ACN W Y Z X
	float			tapRows[SND_MIX_MAX_VOICES][SND_MIX_BLOCK];
	sndMixRoomSlot_t	rooms[SND_MIX_MAX_ROOMS];
	sndMixSlot_t		slots[SND_MIX_MAX_VOICES];
	sndHdrWindow_t	window;
	sndMasterState_t	master;
	unsigned int	resetSerial;
	unsigned int	hdrSerial;
	unsigned int	blocks;
	unsigned int	blockCounter;	//puncho - R2d3 (R-R2-44): consumed blocks since Init, never reset; & 7 the rooms' clock
	unsigned char	hdrOn;
	unsigned char	initialized;
#if defined( USE_SOUND_MIXER )
	sndMixResidual_t	residuals[SND_MIX_MAX_VOICES];	//puncho - DL6 (R-DL-11)
	sndMixLawStatus_t	law[SND_MIX_MAX_VOICES];		// each slot's last consumed pair (release unused here)
	int				lastNumOut;		// the outputs of the last block mixed: a cut's test of the old outputs
	//puncho - DL6 r2 (AXDL6-4): the last block's output as played, its newest frames ([ frame ][ output ], lastNumOut
	// outputs), for a cut's or a restart's declick downstream: the dry and every wet return at once, after the master
	float			lastOut[SND_VOICE_RELEASE_FRAMES][SND_MIX_MAX_OUT];
	int				lastOutFrames;	// 0: none (no block mixed since a reset, a rejected frame, or a declick took it)
	unsigned char	lastOutEnergy;	// the energy law played into that block
	unsigned char	reserved[3];
	//puncho - DL6 r3 (AXDL6R-1): each room slot's energy provenance: an energy-law path fed the incarnation
	// roomEnergyIncarnation and its convolver tail or filter history has not drained since; a cut's flush ends it
	unsigned int	roomEnergyIncarnation[SND_MIX_MAX_ROOMS];
	unsigned char	roomEnergy[SND_MIX_MAX_ROOMS];
	unsigned char	roomEnergyReserved[2];
	//puncho - DL8b2 (AXDL6-7): ProbeFirst's switch (Init's 0: off) and each slot's first applied values in the last Block
	sndVoicePaths_t	first[SND_MIX_MAX_VOICES];
	float			firstFilterCoef[SND_MIX_MAX_VOICES];
	unsigned char	firstKept[SND_MIX_MAX_VOICES];
	unsigned char	probeFirst;
	unsigned char	probeReserved[3];
	sndMixLine_t	line;			//puncho - TE3: P's tap line (at the end, DR-586)
	//puncho - TE8: the source lines, frame record i on line i, and the line + 1 each slot's voice last sent a source gain to (0 none)
	sndMixSrcLine_t	source[SND_MIX_SOURCE_LINES];
	sndMixSrcScratch_t	sourceScratch;		//puncho - CR3 r5 (AXG-N-4): their one scratch
	unsigned char	srcFed[SND_MIX_MAX_VOICES];
	//puncho - CR3 r3 (AXCR-P-9, DR-779): each voice's coupled send's own pole's row, as tapRows (round 2's one shared row is
	// gone with its pass): SndVoice_RenderTap makes it in the render stage, Keep, EndWindow and MixRooms read it in the mix
	float			poleRows[SND_MIX_MAX_VOICES][SND_MIX_BLOCK];
	float			roomOutZX[SND_MIX_MAX_ROOMS][2][SND_MIX_BLOCK];	// twin FOA (Z, X) convolver outputs per slot
	alignas( 16 ) float	fieldArena[SND_FIELD_ARENA_FLOATS];			// embedded CIPIC-124 PFFFT arena (locked with mixerMemory)
	float			foaAxis[3][3];	// last applied world-to-head FOA rotation matrix for per-sample ramp
	unsigned char	foaAxisValid;	// 1 once foaAxis holds a valid prior-block matrix
	unsigned char	hrtfEnergy;		// energy-law provenance of HRTF FIR tail
	unsigned char	foaMemPad[2];
#endif
};

idSoundMixer::idSoundMixer()
{
	storage = NULL;
}

size_t idSoundMixer::MemoryBytes()
{
	return ( sizeof( sndMixMemory_t ) + 15 ) & ~(size_t)15;
}

bool idSoundMixer::Init( void* memory )
{
#if defined( USE_SOUND_MIXER )
	// F3-07: safe if Init is called twice without an intervening Shutdown (resets fieldDecode.ready before zeroing fieldArena)
	fieldDecode.Shutdown();
#endif
	storage = NULL;
	if ( memory == NULL || ( (uintptr_t)memory & 15 ) != 0 )
	{
		return false;
	}
	memset( memory, 0, MemoryBytes() );
	sndHdrParms_t parms;
	SndHdr_DefaultParms( parms );
	SndHdr_CleanParms( parms );
	SndHdr_ResetWindow( ( (sndMixMemory_t*)memory )->window, parms );
#if defined( USE_SOUND_MIXER )
	//puncho - TE3 (trap 13): the line's band sections are the IR builder's own (snd_irbuilder.cpp, InitStreams' four calls)
	sndMixLine_t& line = ( (sndMixMemory_t*)memory )->line;
	SndIR_Butterworth4( false, 800.0, line.b, line.a );
	SndIR_Butterworth4( true, 800.0, line.b + 2, line.a + 2 );
	SndIR_Butterworth4( false, 8000.0, line.b + 4, line.a + 4 );
	SndIR_Butterworth4( true, 8000.0, line.b + 6, line.a + 6 );
	line.slot = -1;
	for ( int i = 0; i < SND_MIX_SOURCE_LINES; i++ )	//puncho - TE8: every source line idle (they split by the line's sections)
	{
		( (sndMixMemory_t*)memory )->source[i].slot = -1;
		( (sndMixMemory_t*)memory )->source[i].voice = -1;
	}
	fieldDecode.Init( ( (sndMixMemory_t*)memory )->fieldArena );
#endif
	storage = memory;
	return true;
}

void idSoundMixer::Shutdown()
{
#if defined( USE_SOUND_MIXER )
	fieldDecode.Shutdown();
#endif
	storage = NULL;
}

#if defined( USE_SOUND_MIXER )
bool idSoundMixer::HeadphonesReady() const
{
	return fieldDecode.IsReady();
}
#endif

//puncho - R2a (R-R2-27; r2, DR-485 AXR2S-2, AXR2T-5): a voice not mixed in a block loses its room-slot sends only (gain 0,
// no slot), so its next mixed block ramps them from 0; the shared send, the dry gains and edgeIn are kept. A state with
// nothing left to retire (the shared row or none, no coupled send, no tap) is not written.
static void SndMix_RetireRooms( sndVoiceState_t& voice )
{
	int own = voice.sendSlots & 15;
	const bool ownRoom = own >= 1 && own <= SND_MIX_MAX_ROOMS;
	if ( !ownRoom && ( voice.sendSlots >> 4 ) == 0 && voice.coupledGain == 0.0f && voice.tap == 0 )
	{
		return;
	}
	if ( ownRoom )
	{
		voice.sendGain = 0.0f;
		voice.earlyGain = 0.0f;		//puncho - PB5: the own send's early correction goes with it
		voice.echoGain = 0.0f;		//puncho - TE4: and its echo send
		voice.echoLateGain = 0.0f;	//puncho - TE7a3: and its late send
		voice.srcGain = 0.0f;		//puncho - TE8: and its source send
		voice.ownIncarnation = 0;
		own = SND_VOICE_SLOT_NONE;
	}
	voice.coupledGain = 0.0f;
	voice.coupledIncarnation = 0;
	voice.sendSlots = (unsigned char)own;	// the coupled send's slot 0: none
	voice.tap = 0;
#if defined( USE_SOUND_MIXER )
	voice.coupledPole = 0;		//puncho - CR3 r2 (AXCR-O-6): with the tap it stood on (a pole is applied only with the tap)
#endif
}

//puncho - R2a r2 (DR-485): a send still to finish; a retired 15 at zero gain and a room slot at zero gain are none.
// r3 (DR-488, AXR2S2-3): so is a room-slot gain whose slot was reloaded or flushed under it (MixRooms would ramp it
// from 0); a tap counts only on the shared row, a tapped room send being its slot's.
static bool SndMix_RoomSendOutstanding( const sndVoiceState_t& voice, const unsigned int* roomIncarnation )
{
	const int own = voice.sendSlots & 15, coupled = voice.sendSlots >> 4;
	const bool ownRoom = own >= 1 && own <= SND_MIX_MAX_ROOMS;
	const bool ownLive = ownRoom && roomIncarnation[own - 1] == voice.ownIncarnation;
	const bool coupledLive = coupled >= 1 && coupled <= SND_MIX_MAX_ROOMS && roomIncarnation[coupled - 1] == voice.coupledIncarnation;
	return ( ownLive && voice.sendGain != 0.0f ) || ( coupledLive && voice.coupledGain != 0.0f ) ||
		( !ownRoom && voice.tap != 0 && voice.sendGain != 0.0f );
}

#if defined( USE_SOUND_MIXER )
//puncho - CR3 r3 (AXCR-P-9, DR-779): voice v's coupled send's own pole's row with its tap row (NULL none) while its command asks
// for the pole or its send still stands on it (round 2's test); the render stage and the mix ask it of the same state (nothing
// writes the voice between them), so the row RenderTap made is the one the mix reads
static float* SndMix_PoleRow( sndMixMemory_t& memory, const sndVoiceCmd_t& cmd, int v, const float* tapRow )
{
	return tapRow != NULL && ( cmd.coupledPole != 0 || memory.slots[v].voice.coupledPole != 0 ) ? memory.poleRows[v] : NULL;
}

//puncho - DL6 (R-DL-11): the frames a voice played in this block, raw (before an end window), kept after the older ones;
// a new generation or a start's or resume's block starts afresh, so the PCM is always one run the voice played
//puncho - CR3 r2 (AXCR-O-6): and the coupled send's own pole's row (NULL none) as pcm[3], counted by poleKept as the tap's
static void SndMix_Keep( sndMixResidual_t& r, const sndVoiceState_t& voice, int channels, bool protectedVoice,
	const float* scratch, const float* tap, const float* pole )
{
	const int live = voice.liveFrames, keep = SND_VOICE_RELEASE_FRAMES;
	if ( r.generation != voice.generation || voice.edgeIn )
	{
		r.generation = voice.generation;
		r.count = 0;
	}
	if ( live <= 0 )
	{
		return;
	}
	const int fresh = live < keep ? live : keep;
	const int old = r.count + fresh > keep ? keep - fresh : r.count;
	for ( int c = 0; c < 4; c++ )
	{
		const float* source = c < channels ? scratch + c * SND_VOICE_BLOCK : c == 2 ? tap : c == 3 ? pole : NULL;
		if ( source == NULL )
		{
			continue;
		}
		float* pcm = r.pcm[c];
		for ( int n = 0; n < old; n++ )
		{
			pcm[keep - fresh - old + n] = pcm[keep - old + n];
		}
		for ( int n = 0; n < fresh; n++ )
		{
			pcm[keep - fresh + n] = source[live - fresh + n];
		}
	}
	//puncho - DL6 r3 (AXDL6R-2): the tap frames kept contiguous, newest last: this block's after the older kept ones that
	// were the tap (round 2 counted none once an older frame was not); a block without the tap keeps none
	const int tapOld = r.tapKept < old ? r.tapKept : old;
	r.tapKept = (unsigned char)( tap != NULL ? fresh + tapOld : 0 );
	const int poleOld = r.poleKept < old ? r.poleKept : old;	//puncho - CR3 r2 (AXCR-O-6)
	r.poleKept = (unsigned char)( pole != NULL ? fresh + poleOld : 0 );
	r.count = old + fresh;
	r.channels = (unsigned char)channels;
	r.protectedVoice = (unsigned char)protectedVoice;
}

// A release armed from the voice's applied state as it stands; false without its PCM.
//puncho - DL6 r2 (AXDL6-4): a cut no longer arms one (its old output is declicked downstream, SndMix_Declick)
//puncho - TE8: srcLine the source line its source send was on (-1 none)
static bool SndMix_Arm( sndMixResidual_t& r, const sndVoiceState_t& voice, const int srcLine )
{
	r.releasing = 0;
	if ( r.generation != voice.generation || r.count <= 0 )
	{
		return false;
	}
	memset( &r.paths, 0, sizeof( r.paths ) );
	memcpy( r.paths.dryGain, voice.dryGain, sizeof( r.paths.dryGain ) );
	r.paths.sendGain[1] = voice.sendGain;
	r.paths.sendIncarnation[1] = voice.ownIncarnation;
	r.paths.sendSlot[1] = (unsigned char)( voice.sendSlots & 15 );
	r.paths.sendTap[1] = voice.tap;
	r.paths.sendGain[3] = voice.coupledGain;
	r.paths.sendIncarnation[3] = voice.coupledIncarnation;
	r.paths.sendSlot[3] = (unsigned char)( voice.sendSlots >> 4 );
	r.paths.sendTap[3] = (unsigned char)( voice.coupledPole != 0 ? 2 : 0 );	//puncho - CR3 r2 (AXCR-O-6): its source as applied
	//puncho - PB5r1 (AXPB5C-1): an outgoing voice's applied early product over its applied own gain
	r.earlyRatio = voice.sendGain != 0.0f ? voice.earlyGain / voice.sendGain : 0.0f;
	r.earlyRatio = isfinite( r.earlyRatio ) ? r.earlyRatio : 0.0f;
	//puncho - TE4: and its applied echo product over the same
	r.echoRatio = voice.sendGain != 0.0f ? voice.echoGain / voice.sendGain : 0.0f;
	r.echoRatio = isfinite( r.echoRatio ) ? r.echoRatio : 0.0f;
	r.lateRatio = voice.sendGain != 0.0f ? voice.echoLateGain / voice.sendGain : 0.0f;	//puncho - TE7a3
	r.lateRatio = isfinite( r.lateRatio ) ? r.lateRatio : 0.0f;
	r.srcRatio = voice.sendGain != 0.0f && srcLine >= 0 ? voice.srcGain / voice.sendGain : 0.0f;	//puncho - TE8
	r.srcRatio = isfinite( r.srcRatio ) ? r.srcRatio : 0.0f;
	r.srcLine = r.srcRatio != 0.0f ? srcLine : -1;
	r.phase = 0.0f;			//puncho - DL6 r3 (AXDL6R-3): a fresh release, the window's last gain folded as before
	r.windowPhase = -1.0f;
	r.releasing = 1;
	return true;
}

//puncho - DL6 r3 (AXDL6R-3): the end window's gain on the reflected PCM k frames after a join: the window's own cubic
// continued from windowPhase (a stop running too), or windowGain held (a fold; 1 for any other join)
static inline float SndMix_WindowAt( const sndMixResidual_t& r, int k )
{
	return r.windowPhase < 0.0f ? r.windowGain : SndVoice_ReleaseGain( r.windowPhase + (float)k );
}

// The release over this block's first frames: the PCM back from its newest frame (the join's first frame the last value
// played), the end window's gain folded in, times the cubic, at the applied gains on the applied rows;
// a room send only into its slot's same incarnation, each path once. The products in the voice's own order, so the
// join's first frame is the last frame's value exactly.
//puncho - DL6 r2 (AXDL6-2, -3): from frame offset (a join's, after its last live frame; at most 131, so it fits), over
// the paths: the dry products and up to four send paths, a tapped one from the tap where it was kept
//puncho - DL6 r3 (AXDL6R-2, -3): a tapped path reflects its tapKept frames only; the cubic runs from phase and the window
// from windowPhase, so a join inside a stop or a window ends at that release's own frame 131
//puncho - PB5r1 (AXPB5C-1): and the own send's paths (0, 1) again at earlyRatio times their gain on earlyRows (NULL none),
// bits into earlyUsed; the room rows' sums are as before, term for term
//puncho - TE4 (D7): and at echoRatio times their gain on echoRows (the tap line's row on its slot, NULL elsewhere)
//puncho - TE8: and at srcRatio times their gain on srcRows (its source line's row on that line's slot, NULL elsewhere; NULL none),
// bits into srcUsed
static void SndMix_Release( sndMixResidual_t& r, int offset, float* const* rows, int numOut, float* const* roomRows,
	const unsigned int* roomIncarnation, unsigned int* rowsUsed, float* const* earlyRows, unsigned int* earlyUsed,
	float* const* echoRows, unsigned int* echoUsed, float* const* lateRows, float* const* srcRows = NULL, unsigned int* srcUsed = NULL )
{
	const int newest = SND_VOICE_RELEASE_FRAMES - 1;
	r.releasing = 0;
	assert( offset >= 0 && offset + SND_VOICE_RELEASE_FRAMES <= SND_MIX_BLOCK );
	for ( int c = 0; c < r.channels; c++ )
	{
		for ( int o = 0; o < numOut; o++ )
		{
			const float gain = r.paths.dryGain[c][o];
			if ( gain == 0.0f )
			{
				continue;
			}
			for ( int k = 0; k < SND_VOICE_RELEASE_FRAMES; k++ )
			{
				const float sample = r.pcm[c][SndVoice_Reflect( k, r.count, newest )] * SndMix_WindowAt( r, k );
				rows[o][offset + k] += sample * ( gain * SndVoice_ReleaseGain( r.phase + (float)k ) );
			}
		}
	}
	for ( int s = 0; s < 4; s++ )
	{
		const int slot = r.paths.sendSlot[s];
		const float gain = r.paths.sendGain[s];
		if ( slot < 1 || slot > SND_MIX_MAX_ROOMS || gain == 0.0f || roomIncarnation[slot - 1] != r.paths.sendIncarnation[s] ||
			roomRows[slot - 1] == NULL )
		{
			continue;
		}
		//puncho - CR3 r2 (AXCR-O-6): a coupled path on its own pole (sendTap 2) reflects that row's kept frames
		const bool poled = r.paths.sendTap[s] == 2 && r.poleKept != 0;
		const bool tapped = r.paths.sendTap[s] == 1 && r.tapKept != 0;
		float* row = roomRows[slot - 1];
		float* const early = s < 2 && earlyRows != NULL && r.earlyRatio != 0.0f ? earlyRows[slot - 1] : NULL;	//puncho - PB5r1
		const float earlyGain = gain * r.earlyRatio;
		float* const echo = s < 2 && echoRows != NULL && r.echoRatio != 0.0f ? echoRows[slot - 1] : NULL;	//puncho - TE4
		const float echoGain = gain * r.echoRatio;
		float* const late = s < 2 && lateRows != NULL && r.lateRatio != 0.0f ? lateRows[slot - 1] : NULL;	//puncho - TE7a3
		const float lateGain = gain * r.lateRatio;
		float* const src = s < 2 && srcRows != NULL && srcUsed != NULL && r.srcRatio != 0.0f ? srcRows[slot - 1] : NULL;	//puncho - TE8
		const float srcGain = gain * r.srcRatio;
		for ( int k = 0; k < SND_VOICE_RELEASE_FRAMES; k++ )
		{
			const int at = SndVoice_Reflect( k, poled ? r.poleKept : tapped ? r.tapKept : r.count, newest );
			const float window = SndMix_WindowAt( r, k );
			const float sample = poled ? r.pcm[3][at] * window : tapped ? r.pcm[2][at] * window : r.channels == 2 ?
				0.5f * ( r.pcm[0][at] * window + r.pcm[1][at] * window ) : r.pcm[0][at] * window;
			const float release = SndVoice_ReleaseGain( r.phase + (float)k );
			row[offset + k] += sample * ( gain * release );
			if ( early != NULL )
			{
				early[offset + k] += sample * ( earlyGain * release );	//puncho - PB5r1 (AXPB5C-1)
			}
			if ( echo != NULL )
			{
				echo[offset + k] += sample * ( echoGain * release );	//puncho - TE4
			}
			if ( late != NULL )
			{
				late[offset + k] += sample * ( lateGain * release );	//puncho - TE7a3
			}
			if ( src != NULL )
			{
				src[offset + k] += sample * ( srcGain * release );	//puncho - TE8
			}
		}
		if ( src != NULL )
		{
			*srcUsed |= 1u << ( slot - 1 );		//puncho - TE8
		}
		*rowsUsed |= 1u << ( slot - 1 );
		*earlyUsed |= early != NULL ? 1u << ( slot - 1 ) : 0u;	//puncho - PB5r1
		*echoUsed |= echo != NULL || late != NULL ? 1u << ( slot - 1 ) : 0u;	//puncho - TE4; TE7a3, TE7a4: or its late rows
	}
}

//puncho - DL6 r2 (AXDL6-4): the last block's output reflected through its newest frame times the release, added to out
// (numOut interleaved), its first frame the last frame played; then taken, so it plays once
static void SndMix_Declick( sndMixMemory_t& memory, float* out, int numOut )
{
	const int newest = SND_VOICE_RELEASE_FRAMES - 1;
	for ( int k = 0; k < SND_VOICE_RELEASE_FRAMES; k++ )
	{
		const float* frame = memory.lastOut[SndVoice_Reflect( k, memory.lastOutFrames, newest )];
		const float gain = SndVoice_ReleaseGain( (float)k );
		for ( int o = 0; o < numOut; o++ )
		{
			out[k * numOut + o] += frame[o] * gain;
		}
	}
	memory.lastOutFrames = 0;
}

//puncho - DL8b2 (AXDL6R-6): a cut's declick, the same reflection and release added to the block's output rows ahead of
// the master's final stage (numOut rows, one an output), so the ceiling and the meters take the combined signal; taken
static void SndMix_DeclickRows( sndMixMemory_t& memory, float* const* rows, int numOut )
{
	const int newest = SND_VOICE_RELEASE_FRAMES - 1;
	for ( int k = 0; k < SND_VOICE_RELEASE_FRAMES; k++ )
	{
		const float* frame = memory.lastOut[SndVoice_Reflect( k, memory.lastOutFrames, newest )];
		const float gain = SndVoice_ReleaseGain( (float)k );
		for ( int o = 0; o < numOut; o++ )
		{
			rows[o][k] += frame[o] * gain;
		}
	}
	memory.lastOutFrames = 0;
}

bool idSoundMixer::Declick( float* out, int numOut )
{
	if ( numOut < 1 || numOut > SND_MIX_MAX_OUT )
	{
		return false;
	}
	memset( out, 0, numOut * SND_MIX_BLOCK * sizeof( float ) );
	if ( storage == NULL )
	{
		return false;
	}
	sndMixMemory_t& memory = *(sndMixMemory_t*)storage;
	const bool played = memory.lastOutFrames > 0 && memory.lastOutEnergy && memory.lastNumOut == numOut;
	if ( played )
	{
		SndMix_Declick( memory, out, numOut );
	}
	memory.lastOutFrames = 0;
	return played;
}

//puncho - DL6 r3 (AXDL6R-4): a closing request's steps (snd_mixer.h): the asked gate's first pull claims it and plays the
// declick; the next two acknowledge that buffer's submission and its drain; no other value moves
//puncho - DL8b2 (AXDL6R2-1): a pull claims an asked gate and moves no other; the claimed buffer's submission and its end
// are the sink's (GateSink): round 3 stepped the gate on two later pulls, so a refused fade read as drained at 30 ms
unsigned int idSoundMixer::GatePull( unsigned int gate, bool* declick )
{
	*declick = gate == SND_MIX_GATE_ASKED;
	return gate == SND_MIX_GATE_ASKED ? SND_MIX_GATE_CLAIMED : gate;
}

bool idSoundMixer::GateWaitDone( unsigned int gate, unsigned long long waitedUs )
{
	return gate < SND_MIX_GATE_ASKED || gate >= SND_MIX_GATE_DRAINED || waitedUs >= SND_MIX_GATE_WAIT_US;
}

//puncho start - DL8b2
// AXDL6R2-1: a claimed request as its buffer stands in the sink; the limit stays GateWaitDone's for a sink gone silent
unsigned int idSoundMixer::GateSink( unsigned int gate, unsigned int closing )
{
	if ( gate != SND_MIX_GATE_CLAIMED )
	{
		return gate;
	}
	return closing == SND_MIX_CLOSE_SUBMITTED ? SND_MIX_GATE_SUBMITTED : closing == SND_MIX_CLOSE_PLAYED ? SND_MIX_GATE_DRAINED :
		closing == SND_MIX_CLOSE_REFUSED ? SND_MIX_GATE_REFUSED : gate;
}

// Carried row 35: Declick's own test of the old output, less the outputs' count the caller passes it
bool idSoundMixer::OutputEnergy() const
{
	if ( storage == NULL )
	{
		return false;
	}
	const sndMixMemory_t& memory = *(const sndMixMemory_t*)storage;
	return memory.lastOutFrames > 0 && memory.lastOutEnergy != 0;
}

// AXDL6-7
void idSoundMixer::ProbeFirst( bool on )
{
	if ( storage != NULL )
	{
		sndMixMemory_t& memory = *(sndMixMemory_t*)storage;
		memory.probeFirst = (unsigned char)on;
		memset( memory.firstKept, 0, sizeof( memory.firstKept ) );
	}
}
//puncho end

bool idSoundMixer::Probe( int slot, sndMixProbe_t& out ) const
{
	memset( &out, 0, sizeof( out ) );
	if ( storage == NULL || slot < 0 || slot >= SND_MIX_MAX_VOICES )
	{
		return false;
	}
	const sndMixMemory_t& memory = *(const sndMixMemory_t*)storage;
	const sndVoiceState_t& voice = memory.slots[slot].voice;
	out.position = voice.position;
	out.generation = voice.generation;
	out.lawSerial = memory.law[slot].serial;
	for ( int c = 0; c < 2; c++ )
	{
		for ( int o = 0; o < SND_MIX_MAX_OUT; o++ )
		{
			out.dryGain[c][o] = voice.dryGain[c][o];
		}
	}
	out.sendGain = voice.sendGain;
	out.coupledGain = voice.coupledGain;
	out.filterCoef = voice.filterCoef;
	out.ownIncarnation = voice.ownIncarnation;
	out.coupledIncarnation = voice.coupledIncarnation;
	out.lawEndpoint = memory.law[slot].endpoint;
	out.sendSlots = voice.sendSlots;
	out.tap = voice.tap;
	out.inLoop = voice.inLoop;
	out.active = voice.active;
	out.ended = voice.ended;
	out.eofOn = voice.eofOn;
	out.lawRelease = voice.lawRelease;
	//puncho - DL8b2 (AXDL6-7): the first applied values the last Block kept, where ProbeFirst was on and the slot mixed
	if ( memory.probeFirst && memory.firstKept[slot] )
	{
		out.first = memory.first[slot];
		out.firstFilterCoef = memory.firstFilterCoef[slot];
		out.firstKept = 1;
	}
	return true;
}
#endif

//puncho - R2a r3 (DR-488, AXR2S2-2): a sum taken in double, stored on a float row: held to the float's finite range.
static inline float SndMix_Bound( double value )
{
	return (float)( value > FLT_MAX ? FLT_MAX : value < -FLT_MAX ? -FLT_MAX : value );
}

#if defined( USE_SOUND_MIXER )
//puncho start - TE3: the tap line's steps (sndMixLine_t). The plan, once a block before the room stage; the input, before
// the line's slot's ProcessClocked (it changes no row); the output, after it, into the slot's two outputs

// A frame tap's targets on its line tap: its delay held to SND_MIX_LINE_MIN_DELAY .. SND_MIX_EARLY_MAX_DELAY (a delay not a
// number silences the tap), each gain through the room path's contract (SndRoom_CleanGain)
//puncho - TE5 (C-2): a new gain target starts the gains' glide to it from where they stand, over blocks blocks; the same
// target again (the frame republished, or the same set) changes nothing
static void SndMix_LineAim( sndMixLineTap_t& tap, const sndMixEarlyTap_t& in, const int blocks )
{
	const bool valid = in.delay == in.delay;
	//puncho - TE7a3 (D7): to the line's end, 150 ms and the fade past it
	tap.toDelay = !valid || in.delay > SND_MIX_LINE_MAX_DELAY ? SND_MIX_LINE_MAX_DELAY : in.delay < SND_MIX_LINE_MIN_DELAY ?
		SND_MIX_LINE_MIN_DELAY : in.delay;
	bool moved = false;
	for ( int o = 0; o < 2; o++ )
	{
		for ( int b = 0; b < 3; b++ )
		{
			const float to = valid ? SndRoom_CleanGain( in.gain[o][b] ) : 0.0f;
			moved = moved || to != tap.toGain[o][b];
			tap.toGain[o][b] = to;
		}
	}
	if ( moved )
	{
		for ( int o = 0; o < 2; o++ )
		{
			for ( int b = 0; b < 3; b++ )
			{
				tap.step[o][b] = (float)( ( (double)tap.toGain[o][b] - tap.level[o][b] ) / blocks );
			}
		}
		tap.glideLeft = blocks;
	}
}

//puncho - TE5 (trap 3): a frame tap taken by a free line tap: its delay and gains at their targets, still, its fade full (a
// line's start: the ring is empty) or from 0 (crossing in)
static void SndMix_LineTake( sndMixLineTap_t& tap, const sndMixEarlyTap_t& in, const unsigned int serial, const bool snap )
{
	memset( &tap, 0, sizeof( tap ) );
	SndMix_LineAim( tap, in, 1 );
	tap.delay = tap.toDelay;
	memcpy( tap.level, tap.toGain, sizeof( tap.level ) );
	tap.glideLeft = 0;
	tap.key = in.key;
	tap.serial = serial;
	tap.live = 1;
	tap.in = 1;
	tap.fade = (unsigned char)( snap ? SND_MIX_EARLY_FADE_BLOCKS : 0 );
}

//puncho - TE5 (C-2): the set's cut held to SND_MIX_EARLY_MIN_CUT .. 1 and its glide to SND_MIX_LINE_MIN_GLIDE ..
// SND_MIX_LINE_MAX_GLIDE samples (0: SND_MIX_LINE_GLIDE); returns the gains' glide in whole blocks
//puncho - TE7a2b (D5, D6): in place of the cut, each bin's held to SND_MIX_EARLY_MIN_CUT .. 1 (1 not a number) and the refill
// to SND_VOICE_ECHO_MIN_REFILL .. 0 (0 not a number): the near targets and the extras are finite whatever the record holds
// (the convolver guards its targets too)
//puncho - TE7b r1: AXTE7A2B-MEM point 7: those holds are TE7b's now, h_k SND_MIX_EARLY_MIN_H .. _MAX_H (0.3 .. 2.5, DR-722) and the
// refill SND_VOICE_ECHO_MIN_REFILL .. _MAX_REFILL (-0.7 .. 1.5), each read from its header, so they follow any move of the hold
//puncho - TE7f r1 (AXTE7E-O-1): SND_MIX_EARLY_MIN_CUT is gone with TE7e (the one cut it held); the cut above is not held
static int SndMix_LineSettle( sndMixLine_t& line, const sndMixEarly_t& early )
{
	//puncho - TE7b (D9, trap 11): by place h_k reaches SND_MIX_EARLY_MIN_H .. SND_MIX_EARLY_MAX_H and the refill
	// SND_VOICE_ECHO_MIN_REFILL .. SND_VOICE_ECHO_MAX_REFILL; TE7a2b's values lie inside, so they pass as they did
	for ( int k = 0; k < SND_MIX_EARLY_BINS; k++ )
	{
		const float h = early.h[k];
		line.h[k] = h != h ? 1.0f : h < SND_MIX_EARLY_MIN_H ? SND_MIX_EARLY_MIN_H : h > SND_MIX_EARLY_MAX_H ? SND_MIX_EARLY_MAX_H : h;
	}
	const float refill = early.refill;
	line.refill = refill != refill ? 0.0f : refill < SND_VOICE_ECHO_MIN_REFILL ? SND_VOICE_ECHO_MIN_REFILL :
		refill > SND_VOICE_ECHO_MAX_REFILL ? SND_VOICE_ECHO_MAX_REFILL : refill;
	//puncho - TE7a4 (D10): the late words held finite (none: w_l = w, c = w_l)
	line.lateRatio2 = early.lateRatio2 >= 0.0f && early.lateRatio2 <= 1e6f ? early.lateRatio2 : 1.0f;
	line.numEarly = early.numEarly <= SND_MIX_EARLY_TAPS ? early.numEarly : SND_MIX_EARLY_TAPS;
	const double glide = early.glide == 0 ? SND_MIX_LINE_GLIDE : (double)early.glide;
	line.glide = (float)( glide < SND_MIX_LINE_MIN_GLIDE ? SND_MIX_LINE_MIN_GLIDE : glide > SND_MIX_LINE_MAX_GLIDE ? SND_MIX_LINE_MAX_GLIDE : glide );
	return ( (int)line.glide + SND_MIX_BLOCK - 1 ) / SND_MIX_BLOCK;
}

//puncho - TE5 (trap 3): the frame's set of the serial in play against the line's taps, by key. A frame tap finds the line
// tap of its key and this serial (first the one it took last block), crossing out or not, which is in the set again and
// takes its targets; a key with none takes a free line tap, crossing in (with none free it waits a block). A line tap
// that no frame tap claims crosses out from where it stands, its delay and gains gliding on to their last targets
//puncho - TE8: the match on any pool (count line taps, slotOf a frame tap's hint) so a source line's set matches the same way;
// frame taps from numEarly on are window B's (none for a source line). The listener line's call is SndMix_LineMatch, unchanged
static void SndMix_TapsMatch( sndMixLineTap_t* taps, const int count, unsigned char* slotOf, const unsigned int serial, const sndMixEarlyTap_t* frameTaps,
	const int numTaps, const int numEarly, const int blocks )
{
	for ( int s = 0; s < count; s++ )
	{
		taps[s].claimed = 0;
	}
	for ( int t = 0; t < numTaps; t++ )
	{
		const sndMixEarlyTap_t& in = frameTaps[t];
		//puncho - TE7a4 (D10): and only in its window: a chain that crosses 70 ms between probes changes rows, so it crosses over
		const unsigned char late = (unsigned char)( t >= numEarly );
		int s = slotOf[t];
		if ( s >= count || !taps[s].live || taps[s].claimed || taps[s].serial != serial || taps[s].key != in.key || taps[s].late != late )
		{
			s = -1;
			for ( int u = 0; u < count && s < 0; u++ )
			{
				const sndMixLineTap_t& tap = taps[u];
				s = tap.live && !tap.claimed && tap.serial == serial && tap.key == in.key && tap.late == late ? u : -1;
			}
		}
		if ( s >= 0 )
		{
			SndMix_LineAim( taps[s], in, blocks );
		}
		else
		{
			for ( int u = 0; u < count && s < 0; u++ )
			{
				s = taps[u].live ? -1 : u;
			}
			if ( s < 0 )
			{
				slotOf[t] = SND_MIX_LINE_NONE;
				continue;
			}
			SndMix_LineTake( taps[s], in, serial, false );
			taps[s].late = late;		//puncho - TE7a4
		}
		taps[s].claimed = 1;
		slotOf[t] = (unsigned char)s;
	}
	for ( int s = 0; s < count; s++ )
	{
		taps[s].in = (unsigned char)( taps[s].live && taps[s].claimed );
	}
}

static void SndMix_LineMatch( sndMixLine_t& line, const sndMixEarly_t& early )
{
	const int blocks = SndMix_LineSettle( line, early );
	SndMix_TapsMatch( line.taps, SND_MIX_LINE_TAPS, line.slotOf, line.serial, early.taps, early.numTaps, (int)line.numEarly, blocks );	//puncho - TE8
}

/*
SndMix_LinePlan: the frame's request against the line. The request is the early record's slot when that slot is live in
this frame with the record's incarnation and the record has a tap. The line's own slot gone, not live or of another
incarnation ends the line at once, as that slot's own history ends (trap 9: its rows clear on a new slot or
incarnation). An idle line starts on the request, its ring and sections cleared, the set snapped. A running line takes
the same serial's new targets (delays glide, gains ramp, no crossover); any other request, or none, crosses the set over
SND_MIX_EARLY_FADE_BLOCKS blocks (trap 3) unless a crossover runs, in which case it waits for that one's end. A line
crossed over to none goes idle at the end of the crossover's last block
TE5 (trap 3): the same serial's set is matched to the line's taps by key (SndMix_LineMatch): only the keys in one set
alone cross over. Another serial crosses every line tap out and its set's taps in, once the pool has a free line tap for
each (until then it waits, as TE3's line waited for a crossover's end); none crosses every tap out. A record of serial 0
is no request
*/
static void SndMix_LinePlan( sndMixLine_t& line, const sndMixFrame_t& frame )
{
	const sndMixEarly_t& early = frame.early;
	const int want = early.slot >= 1 && early.slot <= SND_MIX_MAX_ROOMS && early.numTaps >= 1 && early.numTaps <= SND_MIX_EARLY_TAPS &&
		early.serial != 0 ? early.slot - 1 : -1;
	const bool wantLive = want >= 0 && frame.rooms[want].live && frame.rooms[want].convolver != NULL &&
		frame.rooms[want].incarnation == early.incarnation;
	if ( line.slot >= 0 )
	{
		const sndMixRoom_t& room = frame.rooms[line.slot];
		if ( !room.live || room.convolver == NULL || room.incarnation != line.incarnation )
		{
			line.slot = -1;
		}
	}
	if ( line.slot < 0 )
	{
		if ( wantLive )
		{
			memset( line.ring, 0, sizeof( line.ring ) );
			memset( line.state, 0, sizeof( line.state ) );
			memset( line.lateRing, 0, sizeof( line.lateRing ) );		//puncho - TE7a4
			memset( line.lateState, 0, sizeof( line.lateState ) );
			memset( line.taps, 0, sizeof( line.taps ) );		//puncho - TE5: every line tap free
			memset( line.slotOf, SND_MIX_LINE_NONE, sizeof( line.slotOf ) );
			line.serial = early.serial;
			SndMix_LineSettle( line, early );
			for ( int t = 0; t < early.numTaps; t++ )
			{
				SndMix_LineTake( line.taps[t], early.taps[t], line.serial, true );
				line.taps[t].late = (unsigned char)( t >= (int)line.numEarly );	//puncho - TE7a4
				line.slotOf[t] = (unsigned char)t;
			}
			line.head = 0;
			line.slot = want;
			line.incarnation = early.incarnation;
			line.fresh = 1;
			line.tail = 0;		//puncho - TE3r1: AXTE3P-2: the rings are all zero
		}
		return;
	}
	const bool mine = wantLive && want == line.slot;
	if ( mine && early.serial == line.serial )
	{
		SndMix_LineMatch( line, early );
		return;
	}
	if ( mine )
	{
		int vacant = 0;
		for ( int s = 0; s < SND_MIX_LINE_TAPS; s++ )
		{
			vacant += line.taps[s].live ? 0 : 1;
		}
		if ( vacant < early.numTaps )
		{
			return;		// the taps crossing out end within SND_MIX_EARLY_FADE_BLOCKS blocks
		}
		line.serial = early.serial;
		SndMix_LineMatch( line, early );	// no line tap has this serial: every frame tap crosses in, every other tap out
		return;
	}
	if ( line.serial != 0 )
	{
		for ( int s = 0; s < SND_MIX_LINE_TAPS; s++ )
		{
			line.taps[s].in = 0;
		}
		line.serial = 0;
		for ( int k = 0; k < SND_MIX_EARLY_BINS; k++ )	//puncho - TE7a2b: none cuts no bin and refills nothing
		{
			line.h[k] = 1.0f;
		}
		line.refill = 0.0f;
	}
}

//puncho - TE4 (D7): TE3's SndMix_LineCut is gone with the room-wide cut

/*
SndMix_LineInput: TE4 (D7): the line's input this block is its own row, echo (fed: some voice's echo send or release
added to it this block), times 1 + p where the slot's early input takes PB5's listener place (placed: p ramped from
place0 to place1 as the room stage ramps it), at the slot's input gain ramped from the applied as ProcessClocked ramps
it; split into the bands and written into the rings at head (both copies); the row cleared for the next block's voices.
So for each voice the line hears w ( 1 + e )( 1 + p ) its own send where partitions 0..7 hear ( 1 + e ) c ( 1 + p ) of it.
TE3's line heard the slot's whole E + L.
TE3r1: AXTE3C-1: a fresh line's input fades in across its first block (a line started on a room already fed, the switch
turned on under a sound or a restart after a set of none, replayed the input's onset as one step a tap).
TE3r1: AXTE3P-2: a block with no input and the band sections at rest writes zeros while the line's tail lasts and
nothing at all after it (no split, no ring write). AXTE3P-4: every state of the sections under 1e-30 is zeroed after
each split, so they come to rest, never sitting in a subnormal cycle where flush-to-zero is off
*/
#if SND_MIX_LINE_SSE2
static void SndMix_SplitLanes( const float b[SND_MIX_EARLY_SECTIONS][3], const float a[SND_MIX_EARLY_SECTIONS][2],
	float state[SND_MIX_EARLY_SECTIONS][2], const float* in, float* const bands[3] );
#endif

static void SndMix_LineInput( sndMixLine_t& line, const bool fed, const float place0, const float place1, const bool placed,
	const float inGain )
{
	const float from = line.fresh ? inGain : line.inGain;
	line.inGain = inGain;
	bool rest = !fed;
	for ( int s = 0; s < SND_MIX_EARLY_SECTIONS && rest; s++ )
	{
		rest = line.state[s][0] == 0.0f && line.state[s][1] == 0.0f;
	}
	//puncho - TE7e (DR-736): TE7d r3's skip of a one-cut (version 1) line's late split and ring writes is gone with that line
	// (AXTE7A4-M-R3-1, AXTE7D-P-R3-1: no line now changes between a one-cut set and a set by bin)
	bool lateRest = true;
	for ( int s = 0; s < SND_MIX_EARLY_SECTIONS && lateRest; s++ )
	{
		lateRest = line.lateState[s][0] == 0.0f && line.lateState[s][1] == 0.0f;
	}
	rest = rest && lateRest;	//puncho - TE7a4: and the late ring's sections
	if ( rest )
	{
		for ( int band = 0; band < 3 && line.tail > 0; band++ )
		{
			float* const ring = line.ring[band];
			float* const lateRing = line.lateRing[band];
			for ( int n = 0; n < SND_MIX_BLOCK; n++ )
			{
				const int i = ( line.head + n ) & ( SND_MIX_EARLY_RING - 1 );
				ring[i] = ring[i + SND_MIX_EARLY_RING] = 0.0f;
				lateRing[i] = lateRing[i + SND_MIX_EARLY_RING] = 0.0f;
			}
		}
		return;
	}
	const double step = ( (double)inGain - from ) / SND_MIX_BLOCK;
	const double placeStep = ( (double)place1 - place0 ) / SND_MIX_BLOCK;
	for ( int n = 0; n < SND_MIX_BLOCK; n++ )
	{
		float x = line.echo[n];
		if ( placed )
		{
			x *= 1.0f + ( n == SND_MIX_BLOCK - 1 ? place1 : (float)( place0 + ( n + 1 ) * placeStep ) );
		}
		x *= from == inGain ? inGain : (float)( from + step * ( n + 1 ) );
		line.input[n] = line.fresh ? x * ( (float)( n + 1 ) / (float)SND_MIX_BLOCK ) : x;	//puncho - TE3r1: AXTE3C-1
		//puncho - TE7a3 (D8; DR-717): the late row at the same input gain and onset, no place factor
		//puncho - TE7a4 (D10): the near late row (c) for partitions 8..15; the late taps' row (w_l) for their ring
		const float g = from == inGain ? inGain : (float)( from + step * ( n + 1 ) );
		const float y = line.lateEcho[n] * g;		//puncho - TE7d r3: AXTE7A4-P-2: one late row
		line.lateInput[n] = line.fresh ? y * ( (float)( n + 1 ) / (float)SND_MIX_BLOCK ) : y;
	}
	if ( fed )
	{
		memset( line.echo, 0, sizeof( line.echo ) );
		memset( line.lateEcho, 0, sizeof( line.lateEcho ) );	//puncho - TE7a3
	}
	float* const bands[3] = { line.bands[0], line.bands[1], line.bands[2] };
#if SND_MIX_LINE_SSE2
	SndMix_SplitLanes( line.b, line.a, line.state, line.input, bands );
#else
	SndMixEarly_Split( line.b, line.a, line.state, line.input, bands, SND_MIX_BLOCK );
#endif
	for ( int s = 0; s < SND_MIX_EARLY_SECTIONS; s++ )	//puncho - TE3r1: AXTE3P-4
	{
		for ( int k = 0; k < 2; k++ )
		{
			line.state[s][k] = fabsf( line.state[s][k] ) < 1e-30f ? 0.0f : line.state[s][k];
		}
	}
	const int first = SND_MIX_EARLY_RING - line.head < SND_MIX_BLOCK ? SND_MIX_EARLY_RING - line.head : SND_MIX_BLOCK;
	for ( int band = 0; band < 3; band++ )
	{
		float* const ring = line.ring[band];
		memcpy( ring + line.head, line.bands[band], first * sizeof( float ) );
		memcpy( ring + line.head + SND_MIX_EARLY_RING, line.bands[band], first * sizeof( float ) );
		if ( first < SND_MIX_BLOCK )
		{
			memcpy( ring, line.bands[band] + first, ( SND_MIX_BLOCK - first ) * sizeof( float ) );
			memcpy( ring + SND_MIX_EARLY_RING, line.bands[band] + first, ( SND_MIX_BLOCK - first ) * sizeof( float ) );
		}
	}
	//puncho start - TE7a4 (D10): the late taps' row split and rung as the early row is
	//puncho - TE7d r3: AXTE7A4-P-2: (b) from lateInput, the one late row
	float* const lateBands[3] = { line.lateBands[0], line.lateBands[1], line.lateBands[2] };
#if SND_MIX_LINE_SSE2
	SndMix_SplitLanes( line.b, line.a, line.lateState, line.lateInput, lateBands );
#else
	SndMixEarly_Split( line.b, line.a, line.lateState, line.lateInput, lateBands, SND_MIX_BLOCK );
#endif
	for ( int s = 0; s < SND_MIX_EARLY_SECTIONS; s++ )
	{
		for ( int k = 0; k < 2; k++ )
		{
			line.lateState[s][k] = fabsf( line.lateState[s][k] ) < 1e-30f ? 0.0f : line.lateState[s][k];
		}
	}
	for ( int band = 0; band < 3; band++ )
	{
		float* const ring = line.lateRing[band];
		memcpy( ring + line.head, line.lateBands[band], first * sizeof( float ) );
		memcpy( ring + line.head + SND_MIX_EARLY_RING, line.lateBands[band], first * sizeof( float ) );
		if ( first < SND_MIX_BLOCK )
		{
			memcpy( ring, line.lateBands[band] + first, ( SND_MIX_BLOCK - first ) * sizeof( float ) );
			memcpy( ring + SND_MIX_EARLY_RING, line.lateBands[band] + first, ( SND_MIX_BLOCK - first ) * sizeof( float ) );
		}
	}
	//puncho end
	line.tail = SND_MIX_EARLY_TAIL_BLOCKS + 1;	//puncho - TE3r1: AXTE3P-2: this block, and the tail after it
}

//puncho start - TE5 (TE3's doubt, Carbon's P-4): the read. One sample n of the block: the three bands at delay d by the
// 4-point weights (SndMixEarly_Weights), times the six gains at n, g0 + ( n + 1 ) step (g0 itself where no gain ramps, the
// steady case), into the sums. SndMix_LineRead's scalar twin: its expressions, in its order
//puncho - TE7a4 (D10): from either ring (ring: the line's or its late ring)
//puncho - TE8: the ring's head in place of the line (a source line reads its own ring the same way)
static inline void SndMix_LineSample( const int head, const float ( *ring )[2 * SND_MIX_EARLY_RING], const int n, const float d,
	const float g0[2][3], const float step[2][3], const bool ramp, float* sumA, float* sumB )
{
	const int whole = (int)d;
	float w[4];
	SndMixEarly_Weights( d - (float)whole, w );
	const int i = ( head + n - whole - 2 + SND_MIX_EARLY_RING ) & ( SND_MIX_EARLY_RING - 1 );
	float x[3];
	for ( int b = 0; b < 3; b++ )
	{
		const float* const r = ring[b] + i;
		x[b] = ( ( w[0] * r[0] + w[1] * r[1] ) + w[2] * r[2] ) + w[3] * r[3];
	}
	const float k = (float)( n + 1 );
	float g[2][3];
	for ( int o = 0; o < 2; o++ )
	{
		for ( int b = 0; b < 3; b++ )
		{
			g[o][b] = ramp ? g0[o][b] + k * step[o][b] : g0[o][b];
		}
	}
	sumA[n] += ( g[0][0] * x[0] + g[0][1] * x[1] ) + g[0][2] * x[2];
	sumB[n] += ( g[1][0] * x[0] + g[1][1] * x[1] ) + g[1][2] * x[2];
}

#if SND_MIX_LINE_SSE2
// Four samples' bands x into the sums at n: SndMix_LineSample's gains and sums, four lanes at once
static inline void SndMix_LineAdd4( const __m128 x[3], const __m128 k, const __m128 ga[3], const __m128 sa[3], const __m128 gb[3],
	const __m128 sb[3], const bool ramp, float* sumA, float* sumB )
{
	__m128 a[3], c[3];
	for ( int b = 0; b < 3; b++ )
	{
		a[b] = ramp ? _mm_add_ps( ga[b], _mm_mul_ps( k, sa[b] ) ) : ga[b];
		c[b] = ramp ? _mm_add_ps( gb[b], _mm_mul_ps( k, sb[b] ) ) : gb[b];
	}
	const __m128 left = _mm_add_ps( _mm_add_ps( _mm_mul_ps( a[0], x[0] ), _mm_mul_ps( a[1], x[1] ) ), _mm_mul_ps( a[2], x[2] ) );
	const __m128 right = _mm_add_ps( _mm_add_ps( _mm_mul_ps( c[0], x[0] ), _mm_mul_ps( c[1], x[1] ) ), _mm_mul_ps( c[2], x[2] ) );
	_mm_storeu_ps( sumA, _mm_add_ps( _mm_loadu_ps( sumA ), left ) );
	_mm_storeu_ps( sumB, _mm_add_ps( _mm_loadu_ps( sumB ), right ) );
}
#endif

/*
SndMix_LineRead: one line tap's read this block, its delay gliding from x0 to x1 across the block (x0 + ( n + 1 ) ( x1 - x0 ) / 441,
the last sample at x1) or still (x0 == x1), its gains ramped from g0 by step a sample, into the sums. SSE2: four samples
at once wherever the four share one whole delay (a still tap everywhere; a gliding one but where its whole delay steps:
a few blocks of four a block at a walk), the same float expressions as SndMix_LineSample's in the same order, so the two
give the same bits; the rest, and the block's last sample, by SndMix_LineSample. The 4-point read's x[ i - 1 ] .. x[ i + 2 ]
of four samples are four contiguous loads (the ring is written twice, so no read wraps)
*/
static void SndMix_LineRead( const int head, const float ( *ring )[2 * SND_MIX_EARLY_RING], const float x0, const float x1,
	const float g0[2][3], const float step[2][3], float* sumA, float* sumB )
{
	const float dStep = ( x1 - x0 ) / (float)SND_MIX_BLOCK;
	const bool ramp = step[0][0] != 0.0f || step[0][1] != 0.0f || step[0][2] != 0.0f || step[1][0] != 0.0f || step[1][1] != 0.0f ||
		step[1][2] != 0.0f;
	int n = 0;
#if SND_MIX_LINE_SSE2
	const __m128 count = _mm_setr_ps( 1.0f, 2.0f, 3.0f, 4.0f );
	__m128 ga[3], gb[3], sa[3], sb[3];
	for ( int b = 0; b < 3; b++ )
	{
		ga[b] = _mm_set1_ps( g0[0][b] );
		gb[b] = _mm_set1_ps( g0[1][b] );
		sa[b] = _mm_set1_ps( step[0][b] );
		sb[b] = _mm_set1_ps( step[1][b] );
	}
	if ( x0 == x1 )
	{
		const int whole = (int)x1;
		float w[4];
		SndMixEarly_Weights( x1 - (float)whole, w );
		const __m128 w0 = _mm_set1_ps( w[0] ), w1 = _mm_set1_ps( w[1] ), w2 = _mm_set1_ps( w[2] ), w3 = _mm_set1_ps( w[3] );
		const int start = ( head - whole - 2 + SND_MIX_EARLY_RING ) & ( SND_MIX_EARLY_RING - 1 );
		for ( ; n + 4 < SND_MIX_BLOCK; n += 4 )
		{
			const __m128 k = _mm_add_ps( _mm_set1_ps( (float)n ), count );
			__m128 x[3];
			for ( int b = 0; b < 3; b++ )
			{
				const float* const r = ring[b] + start + n;
				x[b] = _mm_add_ps( _mm_add_ps( _mm_add_ps( _mm_mul_ps( w0, _mm_loadu_ps( r ) ), _mm_mul_ps( w1, _mm_loadu_ps( r + 1 ) ) ),
					_mm_mul_ps( w2, _mm_loadu_ps( r + 2 ) ) ), _mm_mul_ps( w3, _mm_loadu_ps( r + 3 ) ) );
			}
			SndMix_LineAdd4( x, k, ga, sa, gb, sb, ramp, sumA + n, sumB + n );
		}
	}
	else
	{
		const __m128 from = _mm_set1_ps( x0 ), slope = _mm_set1_ps( dStep );
		const __m128 half = _mm_set1_ps( 0.5f ), one = _mm_set1_ps( 1.0f ), two = _mm_set1_ps( 2.0f );
		const __m128 minusHalf = _mm_set1_ps( -0.5f ), threeHalves = _mm_set1_ps( 1.5f ), minusThreeHalves = _mm_set1_ps( -1.5f );
		const __m128 fiveHalves = _mm_set1_ps( 2.5f );
		for ( ; n + 4 < SND_MIX_BLOCK; n += 4 )
		{
			const __m128 k = _mm_add_ps( _mm_set1_ps( (float)n ), count );
			const __m128 d = _mm_add_ps( from, _mm_mul_ps( k, slope ) );
			const __m128i wholes = _mm_cvttps_epi32( d );
			const int whole = _mm_cvtsi128_si32( wholes );
			if ( _mm_movemask_epi8( _mm_cmpeq_epi32( wholes, _mm_set1_epi32( whole ) ) ) != 0xffff )
			{
				for ( int j = 0; j < 4; j++ )
				{
					SndMix_LineSample( head, ring, n + j, x0 + (float)( n + j + 1 ) * dStep, g0, step, ramp, sumA, sumB );
				}
				continue;
			}
			// SndMixEarly_Weights' four expressions, lane by lane
			const __m128 f = _mm_sub_ps( d, _mm_cvtepi32_ps( wholes ) );
			const __m128 ff = _mm_mul_ps( f, f );
			const __m128 w0 = _mm_mul_ps( ff, _mm_sub_ps( _mm_mul_ps( half, f ), half ) );
			const __m128 w1 = _mm_mul_ps( f, _mm_add_ps( _mm_mul_ps( f, _mm_add_ps( _mm_mul_ps( minusThreeHalves, f ), two ) ), half ) );
			const __m128 w2 = _mm_add_ps( _mm_mul_ps( ff, _mm_sub_ps( _mm_mul_ps( threeHalves, f ), fiveHalves ) ), one );
			const __m128 w3 = _mm_mul_ps( f, _mm_sub_ps( _mm_mul_ps( f, _mm_add_ps( _mm_mul_ps( minusHalf, f ), one ) ), half ) );
			const int start = ( head + n - whole - 2 + SND_MIX_EARLY_RING ) & ( SND_MIX_EARLY_RING - 1 );
			__m128 x[3];
			for ( int b = 0; b < 3; b++ )
			{
				const float* const r = ring[b] + start;
				x[b] = _mm_add_ps( _mm_add_ps( _mm_add_ps( _mm_mul_ps( w0, _mm_loadu_ps( r ) ), _mm_mul_ps( w1, _mm_loadu_ps( r + 1 ) ) ),
					_mm_mul_ps( w2, _mm_loadu_ps( r + 2 ) ) ), _mm_mul_ps( w3, _mm_loadu_ps( r + 3 ) ) );
			}
			SndMix_LineAdd4( x, k, ga, sa, gb, sb, ramp, sumA + n, sumB + n );
		}
	}
#endif
	for ( ; n < SND_MIX_BLOCK; n++ )
	{
		const float d = x0 == x1 || n == SND_MIX_BLOCK - 1 ? x1 : x0 + (float)( n + 1 ) * dStep;
		SndMix_LineSample( head, ring, n, d, g0, step, ramp, sumA, sumB );
	}
}

/*
SndMix_LineTap: one line tap's block. Its fade a fifth toward 1 while in the set, toward 0 crossing out; its gains a block
along their glide; its delay along the critically damped glide to its target: y = delay - target and the rate u move as
y'' = -2 omega y' - omega^2 y over the block (omega = 1 / the line's glide; decay = exp( -SND_MIX_BLOCK omega )), so its
rate (the echo's Doppler) changes smoothly, never steps, and it stops at its target without passing it; within 1e-3 of
a sample there and still, it snaps to it (a still tap again). The block's read glides linearly between the delay at its
ends. Where the tap sounds at either end and the line reads, it is read; crossed out to a fade of 0, it is free after
*/
//puncho start - TE7a3 (D7): a tap's share of the late output at delay d: 0 under 3,528 - SND_MIX_LINE_BLEND samples, 1 from
// 3,528 + SND_MIX_LINE_BLEND, linear between, so a tap walking across 80 ms moves from the slot's early gain to its late gain
// over 176 samples, as partitions 0..7 and 8.. play its energy
#define SND_MIX_LINE_BLEND			88.0f
static inline float SndMix_LineLate( const float d )
{
	const float edge = SND_MIX_EARLY_MAX_DELAY + 1.0f;
	return d <= edge - SND_MIX_LINE_BLEND ? 0.0f : d >= edge + SND_MIX_LINE_BLEND ? 1.0f : ( d - ( edge - SND_MIX_LINE_BLEND ) ) / ( 2.0f * SND_MIX_LINE_BLEND );
}
//puncho end

//puncho - TE8: the tap's block step (its fade, gains and delay glide) apart from the read, so a source line's taps step the same
// way: g0 and step the gains across the block (times the fade), g1 its end's, x0 the delay at its start; returns whether the tap
// sounds at either end. The expressions and their order are SndMix_LineTap's, unchanged
static inline bool SndMix_LineStep( sndMixLineTap_t& tap, const double omega, const double decay, float* x0Out, float g0[2][3], float step[2][3],
	float g1[2][3] )
{
	const int fade = tap.in ? ( tap.fade < SND_MIX_EARLY_FADE_BLOCKS ? tap.fade + 1 : tap.fade ) : ( tap.fade > 0 ? tap.fade - 1 : 0 );
	const float f0 = (float)tap.fade / (float)SND_MIX_EARLY_FADE_BLOCKS, f1 = (float)fade / (float)SND_MIX_EARLY_FADE_BLOCKS;
	bool sounds = false;
	for ( int o = 0; o < 2; o++ )
	{
		for ( int b = 0; b < 3; b++ )
		{
			const float level = tap.glideLeft > 1 ? tap.level[o][b] + tap.step[o][b] : tap.glideLeft == 1 ? tap.toGain[o][b] : tap.level[o][b];
			g1[o][b] = level * f1;
			g0[o][b] = tap.level[o][b] * f0;
			step[o][b] = (float)( ( (double)g1[o][b] - g0[o][b] ) / SND_MIX_BLOCK );
			sounds = sounds || g0[o][b] != 0.0f || g1[o][b] != 0.0f;
			tap.level[o][b] = level;
		}
	}
	tap.glideLeft = tap.glideLeft > 0 ? tap.glideLeft - 1 : 0;
	tap.fade = (unsigned char)fade;
	const float x0 = tap.delay;
	if ( x0 != tap.toDelay || tap.rate != 0.0f )
	{
		const double y0 = (double)x0 - tap.toDelay;
		const double pull = tap.rate + omega * y0;
		const double y1 = ( y0 + pull * SND_MIX_BLOCK ) * decay;
		const double rate = ( tap.rate - omega * pull * SND_MIX_BLOCK ) * decay;
		if ( fabs( y1 ) < 1e-3 && fabs( rate ) * SND_MIX_BLOCK < 1e-3 )
		{
			tap.delay = tap.toDelay;
			tap.rate = 0.0f;
		}
		else
		{
			const double d = tap.toDelay + y1;
			tap.delay = (float)( d < SND_MIX_LINE_MIN_DELAY ? SND_MIX_LINE_MIN_DELAY : d > SND_MIX_LINE_MAX_DELAY ? SND_MIX_LINE_MAX_DELAY : d );
			tap.rate = (float)rate;
		}
	}
	if ( !tap.in && fade == 0 )
	{
		tap.live = 0;
	}
	*x0Out = x0;
	return sounds;
}

//puncho - TE7a3 (D7): returns whether the tap read into the late sum
static bool SndMix_LineTap( sndMixLine_t& line, sndMixLineTap_t& tap, const double omega, const double decay, const bool read )
{
	float x0, g0[2][3], step[2][3], g1[2][3];
	const bool sounds = SndMix_LineStep( tap, omega, decay, &x0, g0, step, g1 );	//puncho - TE8: its step, unchanged
	if ( !sounds || !read )
	{
		return false;
	}
	//puncho start - TE7a3 (D7): under 3,528 - 88 samples at both ends of the block, the early sum as before; past 3,528 + 88 the
	// late sum; between, both, the gains times the late share at the block's ends ramped across it (the products' ends, so the
	// block's edges join)
	const float b0 = SndMix_LineLate( x0 ), b1 = SndMix_LineLate( tap.delay );
	const float ( *ring )[2 * SND_MIX_EARLY_RING] = tap.late ? line.lateRing : line.ring;	//puncho - TE7a4: window B's ring
	if ( b0 == 0.0f && b1 == 0.0f )
	{
		SndMix_LineRead( line.head, ring, x0, tap.delay, g0, step, line.sum[0], line.sum[1] );
		return false;
	}
	if ( b0 == 1.0f && b1 == 1.0f )
	{
		SndMix_LineRead( line.head, ring, x0, tap.delay, g0, step, line.lateSum[0], line.lateSum[1] );
		return true;
	}
	float e0[2][3], eStep[2][3], l0[2][3], lStep[2][3];
	for ( int o = 0; o < 2; o++ )
	{
		for ( int b = 0; b < 3; b++ )
		{
			e0[o][b] = g0[o][b] * ( 1.0f - b0 );
			l0[o][b] = g0[o][b] * b0;
			eStep[o][b] = (float)( ( (double)g1[o][b] * ( 1.0f - b1 ) - e0[o][b] ) / SND_MIX_BLOCK );
			lStep[o][b] = (float)( ( (double)g1[o][b] * b1 - l0[o][b] ) / SND_MIX_BLOCK );
		}
	}
	SndMix_LineRead( line.head, ring, x0, tap.delay, e0, eStep, line.sum[0], line.sum[1] );
	SndMix_LineRead( line.head, ring, x0, tap.delay, l0, lStep, line.lateSum[0], line.lateSum[1] );
	return true;
	//puncho end
}
//puncho end

// The line's output this block: both sets' taps (the one crossing out while a crossover runs), at the slot's early gain
// ramped from the applied as the convolver ramps its partitions 0..7, added to the slot's outputs a and b; then the
// ring's head and the crossover move on, and a line crossed over to none goes idle
//puncho - TE3r1: AXTE3P-2: past its tail a line reads and adds nothing; its targets, gains, crossover and head still step
//puncho - TE5: every live line tap a block along (SndMix_LineTap); a line of serial 0 with none left goes idle
//puncho - TE7a3 (D7): and the late sum (the taps from 3,528 samples) at the slot's late gain ramped as the convolver ramps its
// partitions 8..; a block in which no tap read into it adds nothing of it
static void SndMix_LineOut( sndMixLine_t& line, const float earlyGain, const float lateGain, float* outA, float* outB )
{
	const bool read = line.tail > 0;
	if ( read )
	{
		memset( line.sum, 0, sizeof( line.sum ) );
		memset( line.lateSum, 0, sizeof( line.lateSum ) );
	}
	bool lateRead = false;
	const double omega = 1.0 / ( line.glide > 0.0f ? (double)line.glide : SND_MIX_LINE_GLIDE );
	const double decay = exp( -SND_MIX_BLOCK * omega );
	int live = 0;
	for ( int s = 0; s < SND_MIX_LINE_TAPS; s++ )
	{
		if ( line.taps[s].live )
		{
			lateRead = SndMix_LineTap( line, line.taps[s], omega, decay, read ) || lateRead;
			live += line.taps[s].live;
		}
	}
	const float from = line.fresh ? earlyGain : line.earlyGain;
	const double step = ( (double)earlyGain - from ) / SND_MIX_BLOCK;
	for ( int n = 0; read && n < SND_MIX_BLOCK; n++ )
	{
		const float gain = from == earlyGain ? earlyGain : (float)( from + step * ( n + 1 ) );
		outA[n] += line.sum[0][n] * gain;
		outB[n] += line.sum[1][n] * gain;
	}
	//puncho start - TE7a3 (D7)
	const float lateFrom = line.fresh ? lateGain : line.lateGain;
	const double lateStep = ( (double)lateGain - lateFrom ) / SND_MIX_BLOCK;
	for ( int n = 0; read && lateRead && n < SND_MIX_BLOCK; n++ )
	{
		const float gain = lateFrom == lateGain ? lateGain : (float)( lateFrom + lateStep * ( n + 1 ) );
		outA[n] += line.lateSum[0][n] * gain;
		outB[n] += line.lateSum[1][n] * gain;
	}
	line.lateGain = lateGain;
	//puncho end
	line.earlyGain = earlyGain;
	line.fresh = 0;
	line.tail = read ? line.tail - 1 : 0;
	//puncho - TE7d r2: AXTE7A4-M-1 (Neon): the head moves only on a block the line read (its rings written, zeros in the tail). A
	// version 1 line's 10-block tail rewrites 4,410 of the 8,192 samples; past it the head stood still in build 161's 4,096 ring
	// arithmetic only by the tail covering the ring, so here a head walking on through silence came round to the last sound's
	// samples and a new sound's taps read them (ghost echoes). Standing, the 4,410 zeros behind the head are every read's reach
	//puncho - TE7e: kept with the version 1 line gone: a line by bin's 19-block tail zeroes the whole ring, so there it plays as
	// a head walking on would
	line.head = read ? ( line.head + SND_MIX_BLOCK ) & ( SND_MIX_EARLY_RING - 1 ) : line.head;
	if ( live == 0 && line.serial == 0 )
	{
		line.slot = -1;
	}
}
//puncho end

//puncho start - TE8 (TE8-DESIGN 3; DR-763): the source lines' steps, each the listener line's own on a line of its own. The plan,
// once a block before the voices (the voice it hears and its words: they set that voice's sends, w_eff and root this block); the
// input and the output at the room stage, after the slot's convolver and the listener line (they feed no convolver)

// The record's glide held as SndMix_LineSettle holds the early record's; returns the gains' glide in whole blocks
static int SndMix_SourceSettle( sndMixSrcLine_t& line, const sndMixSource_t& src )
{
	const double glide = src.glide == 0 ? SND_MIX_LINE_GLIDE : (double)src.glide;
	line.glide = (float)( glide < SND_MIX_LINE_MIN_GLIDE ? SND_MIX_LINE_MIN_GLIDE : glide > SND_MIX_LINE_MAX_GLIDE ? SND_MIX_LINE_MAX_GLIDE : glide );
	return ( (int)line.glide + SND_MIX_BLOCK - 1 ) / SND_MIX_BLOCK;
}

/*
SndMix_SourcePlan: frame record src against source line. SndMix_LinePlan's rules on the record (a request: serial not 0, its slot
live with its incarnation, 1 to SND_MIX_SOURCE_TAPS taps): its slot gone ends it at once; idle, it starts on a request, snapped (its
ring is empty and its input fades in across its first block); the same serial's set is matched by key, another serial crosses
every tap over once the pool has room, none crosses every tap out and the line goes idle when none is left. While the record's set
is the one in play the line hears the record's voice of its generation (none: no voice; the generation 0 too), its q held by
SndMixSource_Q (0 without a sigma: the line would play nothing of it) and its feed min( u, sqrt( q / sigma ) ): the share q of the
voice's early energy its taps play, which its root gives up (SndVoice_EchoExtra). Else no voice, q 0: build 176's w and root
TE8 r1 (DR-765's split): qCap, the record's q held, whenever the line hears its voice (sigma 0 too): the voice's w_eff; q (the root's
term and the feed) is qCap while sigma is over 0, else 0
*/
static void SndMix_SourcePlan( sndMixSrcLine_t& line, const sndMixSource_t& src, const sndMixFrame_t& frame )
{
	line.used = 0;
	const int numTaps = src.numTaps;
	const int want = src.serial != 0 && src.slot >= 1 && src.slot <= SND_MIX_MAX_ROOMS && numTaps >= 1 && numTaps <= SND_MIX_SOURCE_TAPS ?
		src.slot - 1 : -1;
	const bool wantLive = want >= 0 && frame.rooms[want].live && frame.rooms[want].convolver != NULL &&
		frame.rooms[want].incarnation == src.incarnation;
	if ( line.slot >= 0 )
	{
		const sndMixRoom_t& room = frame.rooms[line.slot];
		if ( !room.live || room.convolver == NULL || room.incarnation != line.incarnation )
		{
			line.slot = -1;
		}
	}
	if ( line.slot < 0 )
	{
		if ( wantLive )
		{
			memset( line.ring, 0, sizeof( line.ring ) );
			memset( line.state, 0, sizeof( line.state ) );
			memset( line.row, 0, sizeof( line.row ) );
			memset( line.taps, 0, sizeof( line.taps ) );
			memset( line.slotOf, SND_MIX_LINE_NONE, sizeof( line.slotOf ) );
			line.serial = src.serial;
			SndMix_SourceSettle( line, src );
			for ( int t = 0; t < numTaps; t++ )
			{
				SndMix_LineTake( line.taps[t], src.taps[t], line.serial, true );
				line.slotOf[t] = (unsigned char)t;
			}
			line.head = 0;
			line.slot = want;
			line.incarnation = src.incarnation;
			line.fresh = 1;
			line.tail = 0;
		}
	}
	else if ( wantLive && want == line.slot )
	{
		int vacant = 0;
		for ( int s = 0; s < SND_MIX_SOURCE_POOL && src.serial != line.serial; s++ )
		{
			vacant += line.taps[s].live ? 0 : 1;
		}
		if ( src.serial == line.serial || vacant >= numTaps )
		{
			line.serial = src.serial;
			SndMix_TapsMatch( line.taps, SND_MIX_SOURCE_POOL, line.slotOf, line.serial, src.taps, numTaps, numTaps, SndMix_SourceSettle( line, src ) );
		}
	}
	else if ( line.serial != 0 )
	{
		for ( int s = 0; s < SND_MIX_SOURCE_POOL; s++ )
		{
			line.taps[s].in = 0;
		}
		line.serial = 0;
	}
	const bool heard = line.slot >= 0 && line.serial != 0 && line.serial == src.serial && src.generation != 0 && src.voice < SND_MIX_MAX_VOICES;
	line.voice = heard ? (int)src.voice : -1;
	line.generation = heard ? src.generation : 0u;
	const float sigma = heard && src.sigma > 0.0f && src.sigma <= FLT_MAX ? src.sigma : 0.0f;
	line.u = !( src.u > 0.0f ) ? 0.0f : src.u < 1.0f ? src.u : 1.0f;
	line.hold = src.hold;
	//puncho - TE8 r1 (DR-765's split): the cap takes the record's q whenever the voice is heard, so w_eff glides back over q's fall
	// when the last tap goes silent; the root's term and the feed only while a tap plays (sigma over 0)
	line.qCap = heard ? SndMixSource_Q( src.q, line.u, line.hold ) : 0.0f;
	line.q = sigma > 0.0f ? line.qCap : 0.0f;
	const float feed = line.q > 0.0f ? sqrtf( line.q / sigma ) : 0.0f;
	line.feed = feed < line.u ? feed : line.u;
}

#if SND_MIX_LINE_SSE2
// SndMixEarly_Split's three chains at once, sample by sample, in four lanes: sections 0, 2 and 6 (each band's first), then 1, 3
// and 7, then 4 and 5 (band 1's last two, lanes 0 and 2 idle at 0); band 0 and 2 off the second stage, band 1 off the fourth. Each
// lane's expressions are the scalar split's in its order, so the bands and the state are its bits (mixhost: 4,000 blocks of noise,
// none differs); about 2 us a block where the split, one band after another with its state in memory, takes about 6
static void SndMix_SplitLanes( const float b[SND_MIX_EARLY_SECTIONS][3], const float a[SND_MIX_EARLY_SECTIONS][2],
	float state[SND_MIX_EARLY_SECTIONS][2], const float* in, float* const bands[3] )
{
	static const int stages[4][3] = { { 0, 2, 6 }, { 1, 3, 7 }, { -1, 4, -1 }, { -1, 5, -1 } };
	__m128 b0[4], b1[4], b2[4], a0[4], a1[4], s0[4], s1[4];
	for ( int g = 0; g < 4; g++ )
	{
		float c[7][4];
		memset( c, 0, sizeof( c ) );
		for ( int l = 0; l < 3; l++ )
		{
			const int s = stages[g][l];
			if ( s >= 0 )
			{
				c[0][l] = b[s][0];
				c[1][l] = b[s][1];
				c[2][l] = b[s][2];
				c[3][l] = a[s][0];
				c[4][l] = a[s][1];
				c[5][l] = state[s][0];
				c[6][l] = state[s][1];
			}
		}
		b0[g] = _mm_loadu_ps( c[0] );
		b1[g] = _mm_loadu_ps( c[1] );
		b2[g] = _mm_loadu_ps( c[2] );
		a0[g] = _mm_loadu_ps( c[3] );
		a1[g] = _mm_loadu_ps( c[4] );
		s0[g] = _mm_loadu_ps( c[5] );
		s1[g] = _mm_loadu_ps( c[6] );
	}
	for ( int i = 0; i < SND_MIX_BLOCK; i++ )
	{
		__m128 value = _mm_set1_ps( in[i] );
		__m128 second = value;
		for ( int g = 0; g < 4; g++ )
		{
			const __m128 output = _mm_add_ps( _mm_mul_ps( b0[g], value ), s0[g] );
			s0[g] = _mm_add_ps( _mm_sub_ps( _mm_mul_ps( b1[g], value ), _mm_mul_ps( a0[g], output ) ), s1[g] );
			s1[g] = _mm_sub_ps( _mm_mul_ps( b2[g], value ), _mm_mul_ps( a1[g], output ) );
			second = g == 1 ? output : second;
			value = output;
		}
		float outer[4], inner[4];
		_mm_storeu_ps( outer, second );
		_mm_storeu_ps( inner, value );
		bands[0][i] = outer[0];
		bands[1][i] = inner[1];
		bands[2][i] = outer[2];
	}
	for ( int g = 0; g < 4; g++ )
	{
		float t0[4], t1[4];
		_mm_storeu_ps( t0, s0[g] );
		_mm_storeu_ps( t1, s1[g] );
		for ( int l = 0; l < 3; l++ )
		{
			const int s = stages[g][l];
			if ( s >= 0 )
			{
				state[s][0] = t0[l];
				state[s][1] = t1[l];
			}
		}
	}
}
#endif

// SndMix_LineInput's steps on the source line's row: times 1 + p where the slot's early input takes the listener's place, at the
// slot's input gain ramped from the applied, the fresh line's onset; split by the listener line's sections (b, a) into its ring;
// the row cleared after a fed read; at rest zeros while its tail lasts, then nothing
//puncho - CR3 r5 (AXG-N-4): the input and the bands in the lines' one scratch
static void SndMix_SourceInput( sndMixSrcLine_t& line, sndMixSrcScratch_t& scratch, const float b[SND_MIX_EARLY_SECTIONS][3],
	const float a[SND_MIX_EARLY_SECTIONS][2], const float place0, const float place1, const bool placed, const float inGain )
{
	const bool fed = ( ( line.used >> line.slot ) & 1 ) != 0;
	const float from = line.fresh ? inGain : line.inGain;
	line.inGain = inGain;
	bool rest = !fed;
	for ( int s = 0; s < SND_MIX_EARLY_SECTIONS && rest; s++ )
	{
		rest = line.state[s][0] == 0.0f && line.state[s][1] == 0.0f;
	}
	if ( rest )
	{
		for ( int band = 0; band < 3 && line.tail > 0; band++ )
		{
			float* const ring = line.ring[band];
			for ( int n = 0; n < SND_MIX_BLOCK; n++ )
			{
				const int i = ( line.head + n ) & ( SND_MIX_EARLY_RING - 1 );
				ring[i] = ring[i + SND_MIX_EARLY_RING] = 0.0f;
			}
		}
		return;
	}
	const double step = ( (double)inGain - from ) / SND_MIX_BLOCK;
	const double placeStep = ( (double)place1 - place0 ) / SND_MIX_BLOCK;
	for ( int n = 0; n < SND_MIX_BLOCK; n++ )
	{
		float x = line.row[n];
		if ( placed )
		{
			x *= 1.0f + ( n == SND_MIX_BLOCK - 1 ? place1 : (float)( place0 + ( n + 1 ) * placeStep ) );
		}
		x *= from == inGain ? inGain : (float)( from + step * ( n + 1 ) );
		scratch.input[n] = line.fresh ? x * ( (float)( n + 1 ) / (float)SND_MIX_BLOCK ) : x;
	}
	if ( fed )
	{
		memset( line.row, 0, sizeof( line.row ) );
	}
	float* const bands[3] = { scratch.bands[0], scratch.bands[1], scratch.bands[2] };
#if SND_MIX_LINE_SSE2
	SndMix_SplitLanes( b, a, line.state, scratch.input, bands );
#else
	SndMixEarly_Split( b, a, line.state, scratch.input, bands, SND_MIX_BLOCK );
#endif
	for ( int s = 0; s < SND_MIX_EARLY_SECTIONS; s++ )
	{
		for ( int k = 0; k < 2; k++ )
		{
			line.state[s][k] = fabsf( line.state[s][k] ) < 1e-30f ? 0.0f : line.state[s][k];
		}
	}
	// both copies of the ring as two whole spans each (the block's samples to the ring's end, the rest from its start)
	const int first = SND_MIX_EARLY_RING - line.head < SND_MIX_BLOCK ? SND_MIX_EARLY_RING - line.head : SND_MIX_BLOCK;
	for ( int band = 0; band < 3; band++ )
	{
		float* const ring = line.ring[band];
		memcpy( ring + line.head, scratch.bands[band], first * sizeof( float ) );
		memcpy( ring + line.head + SND_MIX_EARLY_RING, scratch.bands[band], first * sizeof( float ) );
		if ( first < SND_MIX_BLOCK )
		{
			memcpy( ring, scratch.bands[band] + first, ( SND_MIX_BLOCK - first ) * sizeof( float ) );
			memcpy( ring + SND_MIX_EARLY_RING, scratch.bands[band] + first, ( SND_MIX_BLOCK - first ) * sizeof( float ) );
		}
	}
	line.tail = SND_MIX_EARLY_TAIL_BLOCKS + 1;
}

// SndMix_LineOut's steps on the source line: every live tap a block along (SndMix_LineStep), read where it sounds while the tail
// lasts (SndMix_LineRead), the sum at the slot's early gain ramped from the applied into its outputs a and b; the head moves on a
// block it read; crossed out to none with no tap left, the line goes idle
//puncho - CR3 r5 (AXG-N-4): the sum in the lines' one scratch
static void SndMix_SourceOut( sndMixSrcLine_t& line, sndMixSrcScratch_t& scratch, const float earlyGain, float* outA, float* outB )
{
	const bool read = line.tail > 0;
	if ( read )
	{
		memset( scratch.sum, 0, sizeof( scratch.sum ) );
	}
	const double omega = 1.0 / ( line.glide > 0.0f ? (double)line.glide : SND_MIX_LINE_GLIDE );
	const double decay = exp( -SND_MIX_BLOCK * omega );
	int live = 0;
	for ( int s = 0; s < SND_MIX_SOURCE_POOL; s++ )
	{
		sndMixLineTap_t& tap = line.taps[s];
		if ( !tap.live )
		{
			continue;
		}
		float x0, g0[2][3], step[2][3], g1[2][3];
		if ( SndMix_LineStep( tap, omega, decay, &x0, g0, step, g1 ) && read )
		{
			SndMix_LineRead( line.head, line.ring, x0, tap.delay, g0, step, scratch.sum[0], scratch.sum[1] );
		}
		live += tap.live;
	}
	const float from = line.fresh ? earlyGain : line.earlyGain;
	const double step = ( (double)earlyGain - from ) / SND_MIX_BLOCK;
	for ( int n = 0; read && n < SND_MIX_BLOCK; n++ )
	{
		const float gain = from == earlyGain ? earlyGain : (float)( from + step * ( n + 1 ) );
		outA[n] += scratch.sum[0][n] * gain;
		outB[n] += scratch.sum[1][n] * gain;
	}
	line.earlyGain = earlyGain;
	line.fresh = 0;
	line.tail = read ? line.tail - 1 : 0;
	line.head = read ? ( line.head + SND_MIX_BLOCK ) & ( SND_MIX_EARLY_RING - 1 ) : line.head;
	if ( live == 0 && line.serial == 0 )
	{
		line.slot = -1;
		line.voice = -1;
	}
}
//puncho end
#endif

void idSoundMixer::Block( const sndMixFrame_t& frame, sndMixStatus_t& status, float* out )
{
	// The timing tool reads these stage markers; keep each before its stage.
	// Host stage: adoption
	// The timing fields belong to the sink, including on an invalid frame.
	memset( &status, 0, offsetof( sndMixStatus_t, blockUs ) );
	memset( status.voices, 0, sizeof( status.voices ) );
#if defined( USE_SOUND_MIXER )
	memset( status.law, 0, sizeof( status.law ) );	//puncho - DL6 (R-DL-11): written below, a rejected frame's too
#endif
	status.sequence = frame.sequence;
	status.sceneDb = SND_HDR_SILENT;
	status.windowFactor = 1.0f;
	memset( status.rooms, 0, sizeof( status.rooms ) );	//puncho - R2a (R-R2-3): outside the cleared prefix
	for ( int r = 0; r < SND_MIX_MAX_ROOMS; r++ )
	{
		status.rooms[r].tail = -1;
		status.rooms[r].incarnation = frame.rooms[r].incarnation;	// r2 (AXR2S-2): also for a rejected frame
	}
	const bool outputsValid = frame.numOut >= 1 && frame.numOut <= SND_MIX_MAX_OUT;
	if ( !outputsValid || storage == NULL || frame.lfeOut < -1 || frame.lfeOut >= frame.numOut ||
		( frame.numOut == 1 && frame.lfeOut != -1 ) ||
		frame.wetOut[0] < 0 || frame.wetOut[0] >= frame.numOut ||
		frame.wetOut[1] < 0 || frame.wetOut[1] >= frame.numOut ||
		frame.wetOut[0] == frame.lfeOut || frame.wetOut[1] == frame.lfeOut )
	{
		if ( storage != NULL )
		{
			for ( int v = 0; v < SND_MIX_MAX_VOICES; v++ )
			{
				( (sndMixMemory_t*)storage )->slots[v].played = 0;
				SndMix_RetireRooms( ( (sndMixMemory_t*)storage )->slots[v].voice );	//puncho - R2a r2 (AXR2S-2): no voice mixed
			}
#if defined( USE_SOUND_MIXER )
			//puncho - DL6 (R-DL-11): a rejected frame mixes nothing; the pairs stand as last consumed
			for ( int v = 0; v < SND_MIX_MAX_VOICES; v++ )
			{
				status.law[v] = ( (sndMixMemory_t*)storage )->law[v];
			}
			( (sndMixMemory_t*)storage )->lastOutFrames = 0;	//puncho - DL6 r2 (AXDL6-4): its zeros are what played
#endif
		}
		if ( outputsValid )
		{
			memset( out, 0, frame.numOut * SND_MIX_BLOCK * sizeof( float ) );
		}
		return;
	}
	sndMixMemory_t& memory = *(sndMixMemory_t*)storage;
#if defined( USE_SOUND_MIXER )
	unsigned char lawFlags[SND_MIX_MAX_VOICES] = {};	//puncho - DL6 (R-DL-11): SND_MIX_RELEASE_* by slot, this block
	bool declick = false;
	unsigned int energyRows = 0;	//puncho - DL6 r3 (AXDL6R-1): the room rows an energy-law path fed in this block
	bool energyReturns = false;		// a live room's return in this block carries energy provenance
#endif
	if ( !memory.initialized || memory.resetSerial != frame.resetSerial )
	{
#if defined( USE_SOUND_MIXER )
		//puncho - DL6 (R-DL-11): a cut. No residual holds a voice after it and every consumed pair is clear.
		// r2 (AXDL6-4): where the new stream keeps the outputs' number and the energy law played into the old stream's
		// last block or tags the new one, the old output as played (dry and wet returns, after the master) is declicked
		// downstream into this block's first frames, once (SndMix_Declick, after the master); the rooms restart unfed.
		// Round 1 released each energy voice's dry rows here, and every wet return stepped to 0
		//puncho - DL8b2 (AXDL6R-7): "tags the new one" counts the commands that take part: one the new stream plays from
		// this block (PLAY), or a genuine outgoing transition (the slot's voice played into the old stream's last block and
		// its command now carries the energy pair). A long-stopped slot's tag is neither: round 3 read every command's,
		// so a stopped energy slot faded an all-stock cut at 0.25
		bool energy = memory.lastOutEnergy != 0;
		for ( int v = 0; v < SND_MIX_MAX_VOICES; v++ )
		{
			const sndVoiceCmd_t& cmd = frame.voices[v];
			const sndMixSlot_t& old = memory.slots[v];
			const bool outgoing = old.played && old.voice.active && !old.voice.ended;
			energy = energy || ( ( cmd.state == SND_VOICE_PLAY || outgoing ) && cmd.lawEndpoint == SND_VOICE_LAW_ENERGY );
		}
		declick = memory.initialized && memory.lastNumOut == frame.numOut && memory.lastOutFrames > 0 && energy;
		for ( int v = 0; v < SND_MIX_MAX_VOICES; v++ )
		{
			const sndMixSlot_t& old = memory.slots[v];
			if ( declick && old.played && old.voice.active && !old.voice.ended )
			{
				lawFlags[v] |= SND_MIX_RELEASE_DECLICK;
			}
			memory.residuals[v].generation = 0;
			memory.residuals[v].releasing = 0;
		}
		memset( memory.law, 0, sizeof( memory.law ) );
		//puncho - DL6 r3 (AXDL6R-1): each room flushed below loses its energy provenance with its tail (its return was in
		// the old output the declick above takes)
		for ( int r = 0; r < SND_MIX_MAX_ROOMS; r++ )
		{
			if ( frame.rooms[r].live && frame.rooms[r].convolver != NULL )
			{
				memory.roomEnergy[r] = 0;
			}
		}
#endif
		memset( memory.slots, 0, sizeof( memory.slots ) );
		SndHdr_ResetWindow( memory.window, frame.hdr );
		SndMaster_Reset( memory.master, frame.master, 1.0f );
		//puncho - R2a (R-R2-7): a new stream also starts every room slot from reset
		memset( memory.rooms, 0, sizeof( memory.rooms ) );
#if defined( USE_SOUND_MIXER )
		memory.line.slot = -1;	//puncho - TE3: and the tap line, which a new frame's request starts afresh
		for ( int i = 0; i < SND_MIX_SOURCE_LINES; i++ )	//puncho - TE8: and the source lines
		{
			memory.source[i].slot = -1;
			memory.source[i].voice = -1;
		}
		memset( memory.srcFed, 0, sizeof( memory.srcFed ) );
#endif
		for ( int r = 0; r < SND_MIX_MAX_ROOMS; r++ )
		{
			if ( frame.rooms[r].live && frame.rooms[r].convolver != NULL )
			{
				frame.rooms[r].convolver->Flush();
#if defined( USE_SOUND_MIXER )
				if ( frame.foa.convolverZX[r] != NULL )
				{
					frame.foa.convolverZX[r]->Flush();
				}
#endif
			}
		}
#if defined( USE_SOUND_MIXER )
		fieldDecode.Reset();
		memory.hrtfEnergy = 0;
		memory.foaAxisValid = 0;
#endif
		memory.blocks = 0;
		memory.resetSerial = frame.resetSerial;
		memory.initialized = 1;
	}
	if ( memory.hdrSerial != frame.hdrSerial || ( frame.hdrOn && !memory.hdrOn ) )
	{
		SndHdr_ResetWindow( memory.window, frame.hdr );
	}
	memory.hdrSerial = frame.hdrSerial;
	memory.hdrOn = frame.hdrOn;

	int scratchRow[SND_MIX_MAX_VOICES];
	float meanSquare[SND_MIX_MAX_VOICES] = {};
	unsigned char last[SND_MIX_MAX_VOICES] = {};
	unsigned char lostAtEntry[SND_MIX_MAX_VOICES] = {};	//puncho - R2a r2 (AXR2S-2): the loop gone before Render
	int channels = 0;
	for ( int v = 0; v < SND_MIX_MAX_VOICES; v++ )
	{
		sndMixSlot_t& slot = memory.slots[v];
		const sndVoiceCmd_t& cmd = frame.voices[v];
		const bool same = cmd.generation == slot.voice.generation;
		const bool played = slot.played != 0;
		slot.played = 0;
		scratchRow[v] = -1;
#if defined( USE_SOUND_MIXER )
		//puncho - DL6 (R-DL-11, AXDLS3-3): this block consumes the command's law pair. An end here takes the energy law's
		// release when the outgoing pair or the command's is energy; a new generation's own ends are its command's. The
		// outgoing voice, mixed into the last block, is released from its PCM before Start takes the slot (a reuse, a
		// skipped OFF): its applied gains, rows and incarnations as they stand.
		// r2 (AXDL6-1): a new generation in any state, OFF too (a successor started and stopped between pulls): the
		// played voice is released once (it is no longer played after this block) and the successor is never started
		const bool energyBefore = memory.law[v].endpoint == SND_VOICE_LAW_ENERGY;
		memory.law[v].endpoint = cmd.lawEndpoint;
		memory.law[v].serial = cmd.lawSerial;
		if ( !same && played && slot.voice.active && !slot.voice.ended &&
			( energyBefore || cmd.lawEndpoint == SND_VOICE_LAW_ENERGY ) && SndMix_Arm( memory.residuals[v], slot.voice, memory.srcFed[v] - 1 ) )
		{
			lawFlags[v] |= SND_MIX_RELEASE_REFLECTED;
		}
#endif
		if ( !same && ( cmd.state == SND_VOICE_PLAY || cmd.state == SND_VOICE_PAUSED ) )
		{
			SndVoice_Start( slot.voice, cmd );
		}
#if defined( USE_SOUND_MIXER )
		slot.voice.lawRelease = (unsigned char)( cmd.lawEndpoint == SND_VOICE_LAW_ENERGY || ( same && energyBefore ) );
#endif
		// active means a started timeline, never "played last block". Ended voices
		// keep their generation/end flag until Start or a stream reset replaces them.
		if ( !slot.voice.active || slot.voice.ended )
		{
			continue;
		}
		if ( cmd.state != SND_VOICE_PLAY )
		{
			// R-C3c-4: OFF/PAUSED with same generation + played gets last; other
			// OFF/PAUSED rows idle/hold. A value outside the enum holds without a call.
			if ( !same || !played || ( cmd.state != SND_VOICE_OFF && cmd.state != SND_VOICE_PAUSED ) )
			{
				continue;
			}
			last[v] = 1;
		}
		if ( cmd.leadin.channels != 1 && cmd.leadin.channels != 2 )
		{
			continue;
		}
		if ( channels + cmd.leadin.channels > SND_MIX_MAX_SRC_CHANNELS )
		{
			status.voicesSkipped++;
			continue;
		}
		scratchRow[v] = channels;
		channels += cmd.leadin.channels;
	}
	// Host stage: render
	for ( int v = 0; v < SND_MIX_MAX_VOICES; v++ )
	{
		lostAtEntry[v] = scratchRow[v] >= 0 && memory.slots[v].voice.inLoop && !SndVoice_HasLoop( frame.voices[v] );
#if defined( USE_SOUND_MIXER )
		//puncho - DL6 (R-DL-11): a loop lost under a voice the energy law played into the last block: released from its PCM
		if ( lostAtEntry[v] && memory.slots[v].voice.lawRelease && !memory.slots[v].voice.edgeIn &&
			SndMix_Arm( memory.residuals[v], memory.slots[v].voice, memory.srcFed[v] - 1 ) )
		{
			lawFlags[v] |= SND_MIX_RELEASE_REFLECTED;
		}
#endif
#if defined( USE_SOUND_MIXER )
		const float filterBefore = memory.slots[v].voice.filterCoef;	//puncho - DL8b2 (AXDL6-7): ProbeFirst's, below
#endif
		// R-R2-7: the tap's own row; r2 (AXR2S-3): also while the applied source is the tap, for its crossfade out
		if ( scratchRow[v] >= 0 && ( frame.voices[v].tap == 1 || memory.slots[v].voice.tap != 0 ) )
		{
			//puncho - CR3 r3 (AXCR-P-9, DR-779): and the coupled send's own pole's row, made in the dry's one-pole loop
			meanSquare[v] = SndVoice_RenderTap( memory.slots[v].voice, frame.voices[v], memory.fetch,
				memory.scratch[scratchRow[v]], memory.tapRows[v]
				SND_VOICE_POLE_ARG( SndMix_PoleRow( memory, frame.voices[v], v, memory.tapRows[v] ) ) );
		}
		else if ( scratchRow[v] >= 0 )
		{
			meanSquare[v] = SndVoice_Render( memory.slots[v].voice, frame.voices[v], memory.fetch,
				memory.scratch[scratchRow[v]] );
		}
#if defined( USE_SOUND_MIXER )
		//puncho - DL8b2 (AXDL6-7): ProbeFirst's pole at frame 0, SndVoice_Filter's ramp from the applied coefficient to
		// the one Render left in the state (both 1: the filter open, skipped)
		if ( memory.probeFirst )
		{
			const float filterAfter = memory.slots[v].voice.filterCoef;
			memory.firstFilterCoef[v] = filterBefore == 1.0f && filterAfter == 1.0f ? 1.0f :
				filterBefore + ( filterAfter - filterBefore ) / 441.0f;
			memory.firstKept[v] = (unsigned char)( scratchRow[v] >= 0 );
		}
#endif
	}
	// Host stage: window
	float sum = 0.0f;
	for ( int v = 0; v < SND_MIX_MAX_VOICES; v++ )
	{
		const sndVoiceCmd_t& cmd = frame.voices[v];
		if ( scratchRow[v] >= 0 && !( cmd.flags & SND_VOICEFLAG_PROTECTED ) )
		{
			const float term = cmd.dryGain * cmd.dryGain * meanSquare[v];
			if ( isfinite( term ) )
			{
				sum += term;
			}
		}
	}
	status.sceneDb = sum > 0.0f && isfinite( sum ) ? frame.hdr.referenceDb + 10.0f * log10f( sum ) : SND_HDR_SILENT;
	if ( frame.hdrOn )
	{
		SndHdr_UpdateWindow( memory.window, status.sceneDb, 0.01f, frame.hdr );
		if ( memory.window.top != frame.hdr.minTopDb )
		{
			status.windowFactor = SndHdr_Gain( frame.hdr.referenceDb, memory.window.top, frame.hdr.headroomDb );
		}
	}
	status.windowTopDb = memory.window.top;
	// Host stage: clear
	float* world[SND_MIX_MAX_OUT];
	const float* readWorld[SND_MIX_MAX_OUT];
	float* protectedRows[SND_MIX_MAX_OUT];
	float* mixWorld[SND_MIX_MAX_OUT];
	int wToOut[SND_MIX_MAX_OUT];
	int outToW[SND_MIX_MAX_OUT];
	int numW = 0;
	for ( int o = 0; o < frame.numOut; o++ )
	{
		protectedRows[o] = memory.protectedRows[o];
		memset( protectedRows[o], 0, SND_MIX_BLOCK * sizeof( float ) );
		outToW[o] = -1;
		if ( o == frame.lfeOut )
		{
			mixWorld[o] = protectedRows[o];
		}
		else
		{
			outToW[o] = numW;
			wToOut[numW] = o;
			world[numW] = memory.world[numW];
			readWorld[numW] = world[numW];
			mixWorld[o] = world[numW];
			memset( world[numW], 0, SND_MIX_BLOCK * sizeof( float ) );
			numW++;
		}
	}
	// Host stage: mix
	//puncho - R2a (R-R2-7): the room rows, each read only when a voice added to it (rowsUsed)
	memset( memory.roomRows, 0, sizeof( memory.roomRows ) );
	float* roomRows[SND_MIX_MAX_ROOMS];
	float* earlyRows[SND_MIX_MAX_ROOMS];	//puncho - PB5
	unsigned int roomIncarnation[SND_MIX_MAX_ROOMS];
	for ( int r = 0; r < SND_MIX_MAX_ROOMS; r++ )
	{
		roomRows[r] = memory.roomRows[r];
		earlyRows[r] = memory.earlyRows[r];
		roomIncarnation[r] = frame.rooms[r].incarnation;
	}
	unsigned int rowsUsed = 0;
	unsigned int earlyUsed = 0;		//puncho - PB5: the early rows a voice's place correction added to (SndVoice_MixEarly)
	//puncho start - TE4 (D7): the tap line's set and slot for this block, planned before the voices (TE3 planned it at the
	// room stage), so they know it: its row on its slot (NULL on the others) while it runs, and the slot and cut a voice's
	// weight applies to while it plays a set (none while it crosses over to none: the echo sends then ramp out into its row)
	float* echoRows[SND_MIX_MAX_ROOMS] = {};
	float* lateRows[SND_MIX_MAX_ROOMS] = {};	//puncho - TE7a3 (D8): the late row on the line's slot while a set by bin plays
	sndVoiceLate_t lateLaw;
	memset( &lateLaw, 0, sizeof( lateLaw ) );
	//puncho - TE7a3 r1: AXTE7A3-M-1: the late rows go to the voices only while a set by bin plays; a one-cut (version 1) line,
	// or none, passes NULL, so no voice latches a late gain or sends with no row
	//puncho - TE7e: every set is by bin: while a set plays
	bool hasLate = false;
	lateLaw.ratio2 = 1.0f;
	int echoSlot = 0;
	float echoRefill = 0.0f;		//puncho - TE7a2b (D6): the set's refill a, in place of its cut (0: none)
	unsigned int echoUsed = 0;
#if defined( USE_SOUND_MIXER )
	SndMix_LinePlan( memory.line, frame );
	if ( memory.line.slot >= 0 )
	{
		echoRows[memory.line.slot] = memory.line.echo;
		lateRows[memory.line.slot] = memory.line.serial != 0 ? memory.line.lateEcho : NULL;	//puncho - TE7a3
		hasLate = memory.line.serial != 0;	//puncho - TE7a3 r1: AXTE7A3-M-1
		lateLaw.ratio2 = memory.line.lateRatio2;
		echoSlot = memory.line.serial != 0 ? memory.line.slot + 1 : 0;	//puncho - TE5: a serial in play (TE4: the set's taps)
		echoRefill = memory.line.refill;
	}
	//puncho - TE8: and the source lines', each its row on its slot (NULL on the others; all NULL while idle, the switch's 0)
	// and the line each voice slot is named by (-1 none)
	float* srcRowsOf[SND_MIX_SOURCE_LINES][SND_MIX_MAX_ROOMS] = {};
	signed char srcNamed[SND_MIX_MAX_VOICES];
	memset( srcNamed, -1, sizeof( srcNamed ) );
	for ( int i = 0; i < SND_MIX_SOURCE_LINES; i++ )
	{
		SndMix_SourcePlan( memory.source[i], frame.source[i], frame );
		if ( memory.source[i].slot >= 0 )
		{
			srcRowsOf[i][memory.source[i].slot] = memory.source[i].row;
		}
		if ( memory.source[i].slot >= 0 && memory.source[i].voice >= 0 && memory.source[i].voice < SND_MIX_MAX_VOICES )
		{
			srcNamed[memory.source[i].voice] = (signed char)i;
		}
	}
#endif
	//puncho end
#if defined( USE_SOUND_MIXER )
	//puncho - DL6 (R-DL-11): each release armed for this block, whole, on its voice's protected or world rows and live
	// room slots of the same incarnation, before any voice's PCM is kept below; its successor starts in this block
	for ( int v = 0; v < SND_MIX_MAX_VOICES; v++ )
	{
		sndMixResidual_t& r = memory.residuals[v];
		if ( r.releasing )
		{
			//puncho - TE8: and its source share into the line its source send was on, while that line runs
			sndMixSrcLine_t* const srcOut = r.srcLine >= 0 && r.srcLine < SND_MIX_SOURCE_LINES && memory.source[r.srcLine].slot >= 0 ?
				&memory.source[r.srcLine] : NULL;
			SndMix_Release( r, 0, r.protectedVoice ? protectedRows : mixWorld, frame.numOut, roomRows, roomIncarnation,
				&rowsUsed, earlyRows, &earlyUsed, echoRows, &echoUsed, hasLate ? lateRows : NULL,
				srcOut != NULL ? srcRowsOf[r.srcLine] : NULL, srcOut != NULL ? &srcOut->used : NULL );	//puncho - TE7a3 r1: AXTE7A3-M-1	//puncho - PB5r1 (AXPB5C-1): its early share too; TE4: its echo; TE7a3: its late
			lawFlags[v] |= SND_MIX_RELEASE_REFLECTED;
		}
	}
	energyRows = rowsUsed;	//puncho - DL6 r3 (AXDL6R-1): every release is the energy law's
#endif
	for ( int v = 0; v < SND_MIX_MAX_VOICES; v++ )
	{
		if ( scratchRow[v] < 0 )
		{
			SndMix_RetireRooms( memory.slots[v].voice );	//puncho - R2a (R-R2-27): not mixed this block
			continue;
		}
		const sndVoiceCmd_t& cmd = frame.voices[v];
		sndMixSlot_t& slot = memory.slots[v];
		const bool protectedVoice = ( cmd.flags & SND_VOICEFLAG_PROTECTED ) != 0;
		const float factor = protectedVoice ? 1.0f : status.windowFactor;
		//puncho start - TE8 (DR-762, DR-763): the source line that hears this voice (its record's voice and generation, while its set
		// plays), else the one its source send still stands on, which that send ramps out into. Where the line hears it on its own
		// slot: q (its words', the frame's float), the feed, and w_eff from q and the command's byte w (never requantised), which every
		// reader of its w takes (the echo send, the late share, the root, a join's ratios). Else q 0: build 176's w and root
		float* const* srcRows = NULL;
		unsigned int* srcUsed = NULL;
		float srcQ = 0.0f, srcFeed = 0.0f, srcWeight = -1.0f;	//puncho - TE8 r1: srcWeight -1, no cap
#if defined( USE_SOUND_MIXER )
		int srcLine = srcNamed[v];
		const bool srcHeard = srcLine >= 0 && memory.source[srcLine].generation == cmd.generation;
		srcLine = srcHeard ? srcLine : -1;
		if ( !srcHeard && memory.srcFed[v] >= 1 && memory.srcFed[v] <= SND_MIX_SOURCE_LINES && slot.voice.srcGain != 0.0f &&
			memory.source[memory.srcFed[v] - 1].slot >= 0 )
		{
			srcLine = memory.srcFed[v] - 1;
		}
		if ( srcLine >= 0 )
		{
			sndMixSrcLine_t& line = memory.source[srcLine];
			srcRows = srcRowsOf[srcLine];
			srcUsed = &line.used;
			//puncho - TE8 r1 (DR-765's split): the cap from qCap whenever the line hears the voice on its own slot; the root's term and the
			// feed from q (0 while no tap plays)
			const bool own = srcHeard && ( cmd.sendSlots & 15 ) == line.slot + 1;
			srcQ = own ? line.q : 0.0f;
			srcFeed = srcQ > 0.0f ? line.feed : 0.0f;
			srcWeight = own && line.qCap > 0.0f ? SndMixSource_Weight( SndVoice_EchoWeight( cmd.echoWeight ), line.u, line.qCap, line.hold ) : -1.0f;
		}
#endif
		//puncho end
#if defined( USE_SOUND_MIXER )
		//puncho - DL6 (R-DL-11): the PCM as rendered kept for a later release under either law, then an energy end's
		// window over it (or a tiny end's join); the window's last gain is folded into a release from this PCM
		float* const tapRow = cmd.tap == 1 || slot.voice.tap ? memory.tapRows[v] : NULL;
		//puncho - CR3 r2 (AXCR-O-6, DR-777): the coupled send's own pole from the tap as rendered, while the command asks for it
		// or the send still stands on it, then kept and windowed beside the dry and the tap (MixRooms' row; NULL none)
		//puncho - CR3 r3 (AXCR-P-9, DR-779): the row RenderTap made in the render stage (round 2's pass here is gone)
		float* const poleRow = SndMix_PoleRow( memory, cmd, v, tapRow );
		const unsigned int rowsBefore = rowsUsed;	// r3 (AXDL6R-1): rowsUsed holds this voice's own rows until its end
		rowsUsed = 0;
		SndMix_Keep( memory.residuals[v], slot.voice, cmd.leadin.channels, protectedVoice, memory.scratch[scratchRow[v]],
			tapRow, poleRow );
		bool join = false;
		memory.residuals[v].windowGain = SndVoice_EndWindow( slot.voice, cmd.leadin.channels, memory.scratch[scratchRow[v]],
			tapRow, &join, poleRow );
		lawFlags[v] |= ( slot.voice.eofOn ? SND_MIX_RELEASE_WINDOW : 0 ) | ( join ? SND_MIX_RELEASE_TINY : 0 ) |
			( last[v] && slot.voice.lawRelease ? SND_MIX_RELEASE_STOP : 0 );
#endif
		//puncho - R2a (R-R2-28 as DR-485 amends it): a command with no room field and no room send outstanding is today's
		// call, which the headphone build intercepts; finished routing state is cleared first. A send still ramping out
		// finishes through MixRooms. r3 (DR-488, AXR2S2-3): a gain whose slot changed incarnation under it is none, and
		// the clearing drops it, so the old own gain never ramps into the shared row.
		const bool legacy = cmd.sendSlots == 0 && cmd.tap == 0 && cmd.coupledGain == 0.0f &&
			!SndMix_RoomSendOutstanding( slot.voice, roomIncarnation );
		if ( legacy && ( slot.voice.sendSlots != 0 || slot.voice.tap != 0 || slot.voice.ownIncarnation != 0 ) )
		{
			const int own = slot.voice.sendSlots & 15;
			slot.voice.sendGain = own >= 1 && own <= SND_MIX_MAX_ROOMS ? 0.0f : slot.voice.sendGain;	// r3: stale
			slot.voice.coupledGain = 0.0f;	// r3: a stale coupled gain
			slot.voice.earlyGain = 0.0f;	//puncho - PB5: and its early correction
			slot.voice.echoGain = 0.0f;		//puncho - TE4: and its echo send
			slot.voice.echoLateGain = 0.0f;	//puncho - TE7a3: and its late send
			slot.voice.srcGain = 0.0f;		//puncho - TE8: and its source send
			slot.voice.sendSlots = slot.voice.tap = 0;
			slot.voice.ownIncarnation = slot.voice.coupledIncarnation = 0;
#if defined( USE_SOUND_MIXER )
			slot.voice.coupledPole = 0;		//puncho - CR3 r2 (AXCR-O-6): and its coupled send's pole
#endif
		}
#if defined( USE_SOUND_MIXER )
		//puncho - DL6 r2 (AXDL6-2, -3): a join holds each path at its gain at the last live frame (none live: as applied
		// before this block), read before the mix below moves the state; the residual's own release was this block's first
		if ( join )
		{
			//puncho - DL6 r3 (AXDL6R-3): an end inside the energy law's stop or pause continues its cubic, which began at
			// this block's frame 0: the paths at its applied gains (n -1) from the cubic's frame at the join; inside a
			// running window, that window's cubic from its next step (both, where both run); each 0 by its own frame 131
			const bool stopping = last[v] != 0 && slot.voice.lawRelease, windowRunning = slot.voice.eofOn != 0;
			const float windowNext = slot.voice.eofK + 1.0f;	// a running window's position at the join's first frame
			sndMixResidual_t& held = memory.residuals[v];
			SndVoice_PathsAt( slot.voice, cmd, factor, last[v] != 0, !legacy && !lostAtEntry[v], tapRow != NULL, roomIncarnation,
				stopping ? -1 : slot.voice.liveFrames - 1, held.paths );
			held.phase = stopping ? (float)slot.voice.liveFrames : windowRunning ? windowNext : 0.0f;
			held.windowPhase = stopping && windowRunning ? windowNext : -1.0f;
			held.windowGain = windowRunning && !stopping ? 1.0f : held.windowGain;	// the window's cubic is the phase's
		}
		//puncho - DL8b2 (AXDL6-7): ProbeFirst's paths at frame 0, from the state and command the mix below takes
		if ( memory.probeFirst )
		{
			SndVoice_PathsAt( slot.voice, cmd, factor, last[v] != 0, !legacy && !lostAtEntry[v], tapRow != NULL, roomIncarnation, 0,
				memory.first[v] );
		}
#endif
		//puncho - R2d3 (R-R2-40): no shared row; the legacy branch's send and MixRooms' legacySend are NULL
		if ( legacy )
		{
			SndVoice_Mix( slot.voice, cmd, memory.scratch[scratchRow[v]], factor, last[v] != 0,
				protectedVoice ? protectedRows : mixWorld, frame.numOut, NULL );
		}
		else
		{
			// r2 (AXR2S-2): a loop gone before Render sends nothing to a room (its tail is not renewed) and is retired
			float* noRooms[SND_MIX_MAX_ROOMS] = {};
			//puncho - PB5: the own send's early correction first, from the state MixRooms then moves (its arguments)
			//puncho - TE4 (D7): with its cut and its echo send by its weight where its slot is the tap line's
			SndVoice_MixEarly( slot.voice, cmd, memory.scratch[scratchRow[v]], cmd.tap == 1 || slot.voice.tap ? memory.tapRows[v] : NULL,
				factor, last[v] != 0, lostAtEntry[v] ? noRooms : earlyRows, roomIncarnation, &earlyUsed, echoSlot, echoRefill,
				lostAtEntry[v] ? noRooms : echoRows, &echoUsed, hasLate && !lostAtEntry[v] ? lateRows : NULL, &lateLaw,	//puncho - TE7a3 r1: AXTE7A3-M-1	//puncho - TE7a3: the late row; TE7a4: its law
				srcRows != NULL && lostAtEntry[v] ? noRooms : srcRows, srcFeed, srcQ, srcWeight, srcUsed );	//puncho - TE8: its source line's row and words
			SndVoice_MixRooms( slot.voice, cmd, memory.scratch[scratchRow[v]], cmd.tap == 1 || slot.voice.tap ? memory.tapRows[v] : NULL,
				factor, last[v] != 0, protectedVoice ? protectedRows : mixWorld, frame.numOut, NULL,
				lostAtEntry[v] ? noRooms : roomRows, roomIncarnation, &rowsUsed SND_VOICE_POLE_ARG( poleRow ) );	//puncho - CR3 r2: its pole's row
			if ( lostAtEntry[v] )
			{
				SndMix_RetireRooms( slot.voice );
			}
		}
#if defined( USE_SOUND_MIXER )
		//puncho - DL6 r2 (AXDL6-2, -3): the join from the PCM kept above (this block's live frames newest), the window's
		// last level folded in, on the held paths, from the frame after the last live one: the end in this block
		sndMixResidual_t& residual = memory.residuals[v];
		if ( join && residual.generation == slot.voice.generation && residual.count > 0 )
		{
			//puncho - PB5r1 (AXPB5C-1): the join's own paths carry the command's place extra into the early row, as
			// SndVoice_MixEarly carried it to the last live frame (0 with none or no room)
			//puncho - TE4 (D7): its extra and echo share as SndVoice_MixEarly took them (PB5's e and none at w 0)
			//puncho - TE8 (DR-763): with the voice's w_eff and q where its line plays, and its source share ( 1 + e ) feed
			residual.earlyRatio = SndVoice_EchoExtra( cmd, cmd.sendSlots & 15, echoSlot, echoRefill, &residual.echoRatio, srcQ, srcWeight );
			residual.lateRatio = SndVoice_EchoLate( cmd, cmd.sendSlots & 15, echoSlot, lateLaw.ratio2, srcQ, srcWeight );	//puncho - TE7a3: no place factor; TE7a4: w_l, and the near late share c
			residual.srcRatio = srcRows != NULL && !lostAtEntry[v] ? ( 1.0f + SndVoice_PlaceExtra( cmd.earlyPlace ) ) * srcFeed : 0.0f;
			residual.srcLine = residual.srcRatio != 0.0f ? srcLine : -1;
			SndMix_Release( residual, slot.voice.liveFrames, protectedVoice ? protectedRows : mixWorld, frame.numOut, roomRows,
				roomIncarnation, &rowsUsed, lostAtEntry[v] ? NULL : earlyRows, &earlyUsed, lostAtEntry[v] ? NULL : echoRows, &echoUsed,
				hasLate && !lostAtEntry[v] ? lateRows : NULL, residual.srcLine >= 0 ? srcRows : NULL, residual.srcLine >= 0 ? srcUsed : NULL );	//puncho - TE7a3 r1: AXTE7A3-M-1
		}
		//puncho - TE8: the line its source send now stands on (a release from that send goes there)
		memory.srcFed[v] = (unsigned char)( slot.voice.srcGain != 0.0f && srcLine >= 0 ? srcLine + 1 : 0 );
		//puncho - DL6 r3 (AXDL6R-1): the room rows this voice fed are the energy law's where it played under that law; then
		// the earlier voices' rows back
		//puncho - DL8b2 (AXDL6R2-2): from this voice's own energy contribution only: it played under the law (lawRelease)
		// or took its own end under it in this block (a stop, a window, a join). An outgoing voice's release (REFLECTED)
		// and a cut's declick are the old voice's: its actual rows were marked after the releases, above. Round 3 also
		// marked the rows a stock successor alone fed on a dry-only energy voice's slot, so a restart faded them
		const unsigned char ownEnd = lawFlags[v] & (unsigned char)( SND_MIX_RELEASE_STOP | SND_MIX_RELEASE_WINDOW | SND_MIX_RELEASE_TINY );
		energyRows |= slot.voice.lawRelease || ownEnd != 0 ? rowsUsed : 0u;
		rowsUsed |= rowsBefore;
#endif
		//puncho - R-C3c-4 defines ended as not played; adoption already holds ended voices, so this changes no call.
		slot.played = !last[v] && !slot.voice.ended;
		status.voicesMixed++;
		status.voices[v].playing = 1;
		status.voices[v].rms = sqrtf( meanSquare[v] );
	}
	// Host stage: reverb
	//puncho - R2a (R-R2-8): the room stage. Each live slot's convolver into its two outputs, the one-pole, the close, the
	// level, the encode into the bus; then the bus decoded once into the wet outputs. No step adds delay.
	bool busUsed = false;	// r2 (AXR2T-5): the bus is cleared by its first encoder
#if defined( USE_SOUND_MIXER )
	// Validate world-to-head FOA axis once per block and prepare per-sample interpolation endpoints.
	bool foaAxValid = true;
	float foaAx1[3][3], foaAx0[3][3];
	for ( int ri = 0; ri < 3 && foaAxValid; ri++ )
	{
		const float r2 = frame.foa.axis[ri][0] * frame.foa.axis[ri][0] +
						 frame.foa.axis[ri][1] * frame.foa.axis[ri][1] +
						 frame.foa.axis[ri][2] * frame.foa.axis[ri][2];
		foaAxValid = isfinite( frame.foa.axis[ri][0] ) && isfinite( frame.foa.axis[ri][1] ) &&
					 isfinite( frame.foa.axis[ri][2] ) && isfinite( r2 ) && r2 > 0.25f;
	}
	if ( foaAxValid )
	{
		memcpy( foaAx1, frame.foa.axis, sizeof( foaAx1 ) );
		// F3-04: always ramp from previous head axis (W is untouched; directional crossfade is click-free even on >90 deg snaps).
		if ( memory.foaAxisValid )
		{
			memcpy( foaAx0, memory.foaAxis, sizeof( foaAx0 ) );
		}
		else
		{
			memcpy( foaAx0, foaAx1, sizeof( foaAx0 ) );
		}
	}
	// F3-01 / NEW-02: orthogonal Rodrigues axis-angle scaling Rot(axis, q * theta) for cold-twin rotation warmup
	// (avoids the diag(0,0,1) singularity of linear I + q*(R - I) at 180 deg yaw).
	auto SndMix_ScaleRot = []( const float R[3][3], float q, float out[3][3] )
	{
		if ( q >= 1.0f )
		{
			memcpy( out, R, sizeof( float ) * 9 );
			return;
		}
		if ( q <= 0.0f )
		{
			out[0][0] = 1.0f; out[0][1] = 0.0f; out[0][2] = 0.0f;
			out[1][0] = 0.0f; out[1][1] = 1.0f; out[1][2] = 0.0f;
			out[2][0] = 0.0f; out[2][1] = 0.0f; out[2][2] = 1.0f;
			return;
		}
		float cosT = 0.5f * ( R[0][0] + R[1][1] + R[2][2] - 1.0f );
		if ( cosT > 1.0f ) { cosT = 1.0f; }
		if ( cosT < -1.0f ) { cosT = -1.0f; }
		const float theta = acosf( cosT );
		if ( theta < 1e-4f )
		{
			memcpy( out, R, sizeof( float ) * 9 );
			return;
		}
		float ux, uy, uz;
		if ( sinf( theta ) > 1e-3f )
		{
			ux = R[2][1] - R[1][2];
			uy = R[0][2] - R[2][0];
			uz = R[1][0] - R[0][1];
		}
		else
		{
			// theta ~ pi: pick the largest-norm column of R + I (= 2 * u * u^T)
			float bestN2 = -1.0f;
			ux = 0.0f; uy = 0.0f; uz = 1.0f;
			for ( int col = 0; col < 3; col++ )
			{
				const float cx = R[0][col] + ( col == 0 ? 1.0f : 0.0f );
				const float cy = R[1][col] + ( col == 1 ? 1.0f : 0.0f );
				const float cz = R[2][col] + ( col == 2 ? 1.0f : 0.0f );
				const float n2 = cx * cx + cy * cy + cz * cz;
				if ( n2 > bestN2 )
				{
					bestN2 = n2;
					ux = cx; uy = cy; uz = cz;
				}
			}
		}
		const float uLen = sqrtf( ux * ux + uy * uy + uz * uz );
		if ( uLen < 1e-6f )
		{
			memcpy( out, R, sizeof( float ) * 9 );
			return;
		}
		const float invU = 1.0f / uLen;
		ux *= invU; uy *= invU; uz *= invU;
		const float phi = q * theta;
		const float s = sinf( phi );
		const float c = 1.0f - cosf( phi );
		// I + s*[u]_x + c*[u]_x^2
		out[0][0] = 1.0f - c * ( uy * uy + uz * uz );
		out[0][1] = c * ux * uy - s * uz;
		out[0][2] = c * ux * uz + s * uy;
		out[1][0] = c * ux * uy + s * uz;
		out[1][1] = 1.0f - c * ( ux * ux + uz * uz );
		out[1][2] = c * uy * uz - s * ux;
		out[2][0] = c * ux * uz - s * uy;
		out[2][1] = c * uy * uz + s * ux;
		out[2][2] = 1.0f - c * ( ux * ux + uy * uy );
	};
	bool anyFoaRotated = false;
#endif
	//puncho - TE4: the tap line's plan runs before the voices (above)
	for ( int r = 0; r < SND_MIX_MAX_ROOMS; r++ )
	{
		const sndMixRoom_t& room = frame.rooms[r];
		sndMixRoomSlot_t& slot = memory.rooms[r];
		sndMixRoomStatus_t& result = status.rooms[r];
		result.incarnation = room.incarnation;
		//puncho - PB5: the listener's place extra the entry asks (0: none)
		const float place1 = SndVoice_PlaceExtra( room.earlyPlace );
		if ( !room.live || room.convolver == NULL )
		{
			slot.wasLive = 0;
			if ( ( earlyUsed >> r ) & 1 )
			{
				memset( memory.earlyRows[r], 0, sizeof( memory.earlyRows[r] ) );	//puncho - PB5: unread, kept zero
			}
			continue;
		}
		const float coef = SndRoom_CleanFilter( room.filterCoef );
		if ( !slot.wasLive || slot.incarnation != room.incarnation )
		{
			// A slot coming live or reused starts from reset: no history, no ramp, a whole close ahead.
			memset( &slot, 0, sizeof( slot ) );
			slot.filterCoef = coef;
			for ( int o = 0; o < 2; o++ )
			{
				for ( int k = 0; k < 4; k++ )
				{
					slot.encode[o][k] = SndRoom_CleanGain( room.encode[o][k] );	// r4 (DR-489): the contract
				}
			}
			slot.incarnation = room.incarnation;
			slot.fadeLeft = SND_MIX_FADE_BLOCKS;
			slot.wasLive = 1;
			slot.earlyPlace = place1;	//puncho - PB5: as the gains above, no ramp from a slot's earlier life
#if defined( USE_SOUND_MIXER )
			const float fwInit = SndRoom_CleanGain( frame.foa.foaWeight[r] );
			slot.foaWeight = fwInit > 0.0f ? fwInit : 0.0f;
			slot.foaActive = ( frame.roomDecode != SND_MIX_DECODE_MONO && frame.foa.convolverZX[r] != NULL && slot.foaWeight > 0.0f ) ? 1 : 0;
#endif
		}
		float* outputs[2] = { memory.roomOut[r][0], memory.roomOut[r][1] };
		memset( memory.roomOut[r], 0, sizeof( memory.roomOut[r] ) );
		// r2 (AXR2S-1): a non-finite gain plays 0 and never reaches the convolver's history; r4 (DR-489): each entry gain
		// enters through the room path's contract
		//puncho - R2d3 (R-R2-44): R4a2's clocked call, no early input until R5a, the row as the late input; the phase is the
		// consumed-block clock and the slot the room's phase, so live slots close their tail groups in different blocks
		//puncho - PB5: the early input is now PB5's place corrections (below), NULL without any
		const float inGain = SndRoom_CleanGain( room.inGain );
		//puncho start - PB5: the early input. The voices' own-send corrections S (earlyRows) and the listener's place p on
		// the whole row L, ramped across the block from the applied extra to the entry's: E = S ( 1 + p ) + p L, so the early
		// taps hear ( L + S ) ( 1 + p ) and the late taps L alone, at the one input gain (DR-383 item 1). No correction
		// anywhere (p 0 both ends, no voice's): NULL, today's call bit for bit
		const bool lateFed = ( ( rowsUsed >> r ) & 1 ) != 0, earlyFed = ( ( earlyUsed >> r ) & 1 ) != 0;
		const float place0 = slot.earlyPlace;
		const bool placed = lateFed && ( place0 != 0.0f || place1 != 0.0f );
		float* const early = earlyFed || placed ? memory.earlyRows[r] : NULL;	//puncho - TE4: TE3's cut gone, PB5's again
		if ( placed )
		{
			const float* row = memory.roomRows[r];
			const double step = ( (double)place1 - place0 ) / (double)SND_MIX_BLOCK;
			for ( int n = 0; n < SND_MIX_BLOCK; n++ )
			{
				const float p = n == SND_MIX_BLOCK - 1 ? place1 : (float)( place0 + ( n + 1 ) * step );
				early[n] = early[n] * ( 1.0f + p ) + p * row[n];	// S is 0 where no voice added (the rows' invariant)
			}
		}
		slot.earlyPlace = place1;
		//puncho start - TE7a2b (TE7-DESIGN D5, D6, traps 2, 10): the near input. On the line's slot, on a block a voice fed its
		// row (echoUsed's bit: SndMix_LineInput then always writes line.input afresh), while a set plays: line.input, the near
		// voices at w ( 1 + e )( 1 + p ) and the input gain, which partitions 0..min( P, 8 )-1 hear at h_k - 1 (the convolver
		// takes the count's min with P). An unfed block's row is all 0 (the row is cleared after each fed read), so NULL there
		// loses nothing; it holds the scales while the near ring drains, as does a line crossing out to none (the switch off,
		// a set of none or of no tap). Every other slot NULL: today's call bit for bit, as with the switch off
		const float* nearIn = NULL;
		float nearTargets[SND_CONV_NEAR_PARTITIONS];
		const float* nearLateIn = NULL;		//puncho - TE7a3 (D8, D9; DR-717): the second near input, partitions 8..15
		float nearLateTargets[SND_CONV_NEAR_PARTITIONS];
#if defined( USE_SOUND_MIXER )
		//puncho - TE4 (D7): the tap line hears its own row, each voice of P's room at its weight (SndMix_LineInput), at
		// 1 + p and the input gain. TE3's room-wide cut is gone: each voice's own extra carries its cut (SndVoice_EchoExtra),
		// so partitions 0..7 hear ( L + S )( 1 + p ) with S each voice's ( ( 1 + e ) c - 1 ) its send, and partitions 8.. L
		//puncho - TE7a2b (D6): S is now each voice's ( ( 1 + e ) kappa - 1 ) its send, and partition k hears the line's row at
		// h_k - 1 on top: ( 1 + e )( kappa + ( h_k - 1 ) w )( 1 + p ) of each near voice
		const bool lineHere = memory.line.slot == r;
		if ( lineHere )
		{
			const bool echoFed = ( ( echoUsed >> r ) & 1 ) != 0;
			SndMix_LineInput( memory.line, echoFed, place0, place1, placed, inGain );
			if ( echoFed && memory.line.serial != 0 )	//puncho - TE7b r1: AXTE7A2B-O-2: by bin only (TE7e: every set is by bin)
			{
				nearIn = memory.line.input;
				for ( int k = 0; k < SND_CONV_NEAR_PARTITIONS; k++ )
				{
					nearTargets[k] = memory.line.h[k] - 1.0f;	// finite: the line holds h (SndMix_LineSettle)
				}
				//puncho - TE7a3 (D8, D9; DR-717's carried item): the late row (each near voice at w, no place factor, the input
				// gain), which partitions 8..min( P, 16 )-1 hear at h_k - 1: fed on the blocks the line's row is (trap 2), NULL else
				nearLateIn = memory.line.lateInput;
				for ( int j = 0; j < SND_CONV_NEAR_PARTITIONS; j++ )
				{
					nearLateTargets[j] = memory.line.h[SND_MIX_EARLY_NEAR_BINS + j] - 1.0f;
				}
			}
		}
#endif
#if defined( USE_SOUND_MIXER )
		const int mainTailBefore = room.convolver->TailBlocksLeft();
#endif
		room.convolver->ProcessClocked( early, lateFed ? memory.roomRows[r] : NULL, inGain, inGain,
			SndRoom_CleanGain( room.earlyGain ), SndRoom_CleanGain( room.lateGain ), outputs[0], outputs[1],
			(int)( memory.blockCounter & 7 ), r, nearIn, nearIn != NULL ? SND_CONV_NEAR_PARTITIONS : 0, nearIn != NULL ? nearTargets : NULL,
			nearLateIn, nearLateIn != NULL ? SND_CONV_NEAR_PARTITIONS : 0, nearLateIn != NULL ? nearLateTargets : NULL );	//puncho - TE7a3
#if defined( USE_SOUND_MIXER )
		idSoundConvolver* const convZX = frame.foa.convolverZX[r];
		float* const outZ = memory.roomOutZX[r][0];
		float* const outX = memory.roomOutZX[r][1];
		const float fw0 = slot.foaWeight;
		const float fwRaw = SndRoom_CleanGain( frame.foa.foaWeight[r] );
		const float fw1 = ( room.fadeOut && slot.fadeLeft == 0 ) ? 0.0f : ( fwRaw > 0.0f ? fwRaw : 0.0f );
		const bool wantFoa = ( frame.roomDecode != SND_MIX_DECODE_MONO ) && ( convZX != NULL ) && ( fw0 > 0.0f || fw1 > 0.0f );
		const bool wasFoa = ( slot.foaActive != 0 );
		const bool runZX = ( frame.roomDecode != SND_MIX_DECODE_MONO ) && ( convZX != NULL ) && ( wantFoa || wasFoa );
		if ( runZX )
		{
			memset( memory.roomOutZX[r], 0, sizeof( memory.roomOutZX[r] ) );
			convZX->ProcessClocked( early, lateFed ? memory.roomRows[r] : NULL, inGain, inGain,
				SndRoom_CleanGain( room.earlyGain ), SndRoom_CleanGain( room.lateGain ), outZ, outX,
				(int)( memory.blockCounter & 7 ), ( r + 4 ) & 7, nearIn, nearIn != NULL ? SND_CONV_NEAR_PARTITIONS : 0, nearIn != NULL ? nearTargets : NULL,
				nearLateIn, nearLateIn != NULL ? SND_CONV_NEAR_PARTITIONS : 0, nearLateIn != NULL ? nearLateTargets : NULL );

			// Rotate world-space FOA dipoles (Y_w = L-R, Z_w, X_w) into listener head space
			// BEFORE head-space TE7/TE8 early reflection taps are added to outputs[0..1], ramping per sample.
			// F3-01: when the twin starts cold over an already-ringing main tail, warm up the orthogonal rotation
			// over min(mainTailBefore, 48) blocks so the old tail does not collapse to mono when facing world +/-Y.
			if ( !wasFoa && wantFoa )
			{
				slot.foaWarmAge = 0;
				slot.foaWarmSpan = ( mainTailBefore > 0 ) ? (unsigned char)( mainTailBefore < 48 ? mainTailBefore : 48 ) : 0;
			}
			if ( foaAxValid )
			{
				static const float idAx[3][3] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };
				float m0Buf[3][3], m1Buf[3][3];
				const float ( *m0 )[3] = idAx;
				const float ( *m1 )[3] = idAx;
				if ( wasFoa )
				{
					if ( slot.foaWarmSpan > 0 && slot.foaWarmAge < slot.foaWarmSpan )
					{
						SndMix_ScaleRot( foaAx0, (float)slot.foaWarmAge / (float)slot.foaWarmSpan, m0Buf );
						m0 = m0Buf;
					}
					else
					{
						m0 = foaAx0;
					}
				}
				if ( wantFoa )
				{
					if ( slot.foaWarmSpan > 0 && slot.foaWarmAge < slot.foaWarmSpan )
					{
						slot.foaWarmAge++;
						SndMix_ScaleRot( foaAx1, (float)slot.foaWarmAge / (float)slot.foaWarmSpan, m1Buf );
						m1 = m1Buf;
					}
					else
					{
						m1 = foaAx1;
					}
				}
				const float invBlk = 1.0f / (float)SND_MIX_BLOCK;
				float md[3][3];
				for ( int ri = 0; ri < 3; ri++ )
				{
					for ( int ci = 0; ci < 3; ci++ )
					{
						md[ri][ci] = ( m1[ri][ci] - m0[ri][ci] ) * invBlk;
					}
				}
				for ( int n = 0; n < SND_MIX_BLOCK; n++ )
				{
					const float t = (float)( n + 1 );
					const float a00 = ( n == SND_MIX_BLOCK - 1 ) ? m1[0][0] : m0[0][0] + t * md[0][0];
					const float a01 = ( n == SND_MIX_BLOCK - 1 ) ? m1[0][1] : m0[0][1] + t * md[0][1];
					const float a02 = ( n == SND_MIX_BLOCK - 1 ) ? m1[0][2] : m0[0][2] + t * md[0][2];
					const float a10 = ( n == SND_MIX_BLOCK - 1 ) ? m1[1][0] : m0[1][0] + t * md[1][0];
					const float a11 = ( n == SND_MIX_BLOCK - 1 ) ? m1[1][1] : m0[1][1] + t * md[1][1];
					const float a12 = ( n == SND_MIX_BLOCK - 1 ) ? m1[1][2] : m0[1][2] + t * md[1][2];
					const float a20 = ( n == SND_MIX_BLOCK - 1 ) ? m1[2][0] : m0[2][0] + t * md[2][0];
					const float a21 = ( n == SND_MIX_BLOCK - 1 ) ? m1[2][1] : m0[2][1] + t * md[2][1];
					const float a22 = ( n == SND_MIX_BLOCK - 1 ) ? m1[2][2] : m0[2][2] + t * md[2][2];
					const float w = outputs[0][n] + outputs[1][n];
					const float yw = outputs[0][n] - outputs[1][n];
					const float zw = outZ[n];
					const float xw = outX[n];
					const float xh = a00 * xw + a01 * yw + a02 * zw;
					const float yh = a10 * xw + a11 * yw + a12 * zw;
					const float zh = a20 * xw + a21 * yw + a22 * zw;
					outputs[0][n] = 0.5f * ( w + yh );
					outputs[1][n] = 0.5f * ( w - yh );
					outZ[n] = zh;
					outX[n] = xh;
				}
				if ( wantFoa )
				{
					anyFoaRotated = true;
				}
			}
		}
		else if ( wasFoa )
		{
			if ( convZX != NULL )
			{
				convZX->Flush();
			}
			slot.zZX[0] = slot.zZX[1] = 0.0f;
			slot.foaActive = 0;
			slot.foaWarmAge = 0;
			slot.foaWarmSpan = 0;
		}
#endif
		//puncho end
		if ( early != NULL )
		{
			memset( early, 0, SND_MIX_BLOCK * sizeof( float ) );	// read: zero again for the next block's voices
		}
#if defined( USE_SOUND_MIXER )
		//puncho - TE3 (trap 9): the line's taps into the slot's outputs after the convolver, before the one-pole and the close
		if ( lineHere )
		{
			SndMix_LineOut( memory.line, SndRoom_CleanGain( room.earlyGain ), SndRoom_CleanGain( room.lateGain ), outputs[0], outputs[1] );	//puncho - TE7a3
		}
		//puncho - TE8: and each source line on this slot, its input and its taps, into the same outputs at the early gain
		for ( int i = 0; i < SND_MIX_SOURCE_LINES; i++ )
		{
			sndMixSrcLine_t& line = memory.source[i];
			if ( line.slot == r )
			{
				SndMix_SourceInput( line, memory.sourceScratch, memory.line.b, memory.line.a, place0, place1, placed, inGain );
				SndMix_SourceOut( line, memory.sourceScratch, SndRoom_CleanGain( room.earlyGain ), outputs[0], outputs[1] );
			}
		}
#endif
		//puncho end
		result.tail = room.convolver->TailBlocksLeft();
#if defined( USE_SOUND_MIXER )
		if ( runZX && wantFoa )
		{
			const int tailZX = convZX->TailBlocksLeft();
			if ( tailZX > result.tail )
			{
				result.tail = tailZX;
			}
		}
#endif
		// The one-pole, z += c ( x - z ), c ramped across the block from the applied coefficient to the entry's.
		const float before = slot.filterCoef;
		const float delta = ( coef - before ) / 441.0f;
		for ( int o = 0; o < 2; o++ )
		{
			float* row = outputs[o];
			if ( before == 1.0f && coef == 1.0f )
			{
				slot.z[o] = row[SND_MIX_BLOCK - 1];
				continue;
			}
			// r3 (DR-488, AXR2S2-2): the difference and the multiply-add in double, so a finite sign reversal never
			// overflows; z stays between its last value and the input, so each result fits its float storage
			double z = slot.z[o];
			for ( int n = 0; n < SND_MIX_BLOCK; n++ )
			{
				const float c = n == SND_MIX_BLOCK - 1 ? coef : before + (float)( n + 1 ) * delta;
				z += c * ( row[n] - z );
				row[n] = (float)z;
			}
			slot.z[o] = (float)z;
		}
#if defined( USE_SOUND_MIXER )
		if ( runZX )
		{
			float* zxRows[2] = { outZ, outX };
			for ( int o = 0; o < 2; o++ )
			{
				float* row = zxRows[o];
				if ( before == 1.0f && coef == 1.0f )
				{
					slot.zZX[o] = row[SND_MIX_BLOCK - 1];
					continue;
				}
				double z = slot.zZX[o];
				for ( int n = 0; n < SND_MIX_BLOCK; n++ )
				{
					const float c = n == SND_MIX_BLOCK - 1 ? coef : before + (float)( n + 1 ) * delta;
					z += c * ( row[n] - z );
					row[n] = (float)z;
				}
				slot.zZX[o] = (float)z;
			}
		}
#endif
		slot.filterCoef = coef;
		// The close, timed by consumed blocks: fadeLeft / 5 down to ( fadeLeft - 1 ) / 5 across each, then 0.
		if ( room.fadeOut )
		{
			if ( slot.fadeLeft > 0 )
			{
				const float from = (float)slot.fadeLeft / (float)SND_MIX_FADE_BLOCKS;
				const float to = (float)( slot.fadeLeft - 1 ) / (float)SND_MIX_FADE_BLOCKS;
				const float step = ( to - from ) / 441.0f;
				for ( int o = 0; o < 2; o++ )
				{
					for ( int n = 0; n < SND_MIX_BLOCK; n++ )
					{
						const float g = n == SND_MIX_BLOCK - 1 ? to : from + (float)( n + 1 ) * step;
						outputs[o][n] *= g;
#if defined( USE_SOUND_MIXER )
						if ( runZX )
						{
							memory.roomOutZX[r][o][n] *= g;
						}
#endif
					}
				}
				slot.fadeLeft--;
			}
			else
			{
				memset( memory.roomOut[r], 0, sizeof( memory.roomOut[r] ) );
#if defined( USE_SOUND_MIXER )
				memset( memory.roomOutZX[r], 0, sizeof( memory.roomOutZX[r] ) );
#endif
			}
			result.faded = slot.fadeLeft == 0;
		}
		else if ( slot.fadeLeft < SND_MIX_FADE_BLOCKS )
		{
			// r2 (AXR2S-3): a cancelled close ramps back up from the applied fade gain across the block; the room is kept
			const float from = (float)slot.fadeLeft / (float)SND_MIX_FADE_BLOCKS;
			const float step = ( 1.0f - from ) / 441.0f;
			for ( int o = 0; o < 2; o++ )
			{
				for ( int n = 0; n < SND_MIX_BLOCK; n++ )
				{
					const float g = n == SND_MIX_BLOCK - 1 ? 1.0f : from + (float)( n + 1 ) * step;
					outputs[o][n] *= g;
#if defined( USE_SOUND_MIXER )
					if ( runZX )	// NEW-01: only scale active twin outputs (not stale buffer when runZX is false)
					{
						memory.roomOutZX[r][o][n] *= g;
					}
#endif
				}
			}
			slot.fadeLeft = SND_MIX_FADE_BLOCKS;
		}
		double squares = 0.0;	// r2 (AXR2S-4): wide, so a finite output's mean square never overflows on the way
		for ( int o = 0; o < 2; o++ )
		{
			for ( int n = 0; n < SND_MIX_BLOCK; n++ )
			{
				squares += (double)outputs[o][n] * outputs[o][n];
			}
		}
		// F3-01: meter the a/b pair only (/ 2*N always) so cold-twin startup and TE7/TE8 early taps never under-read by 3-6 dB.
		const double roomMeanSquare = squares / ( 2 * SND_MIX_BLOCK );
		result.level = roomMeanSquare < FLT_MAX ? (float)roomMeanSquare : FLT_MAX;
		result.drained = result.tail == 0 && fabsf( slot.z[0] ) < 1e-9f && fabsf( slot.z[1] ) < 1e-9f;
#if defined( USE_SOUND_MIXER )
		result.drained = result.drained && fabsf( slot.zZX[0] ) < 1e-9f && fabsf( slot.zZX[1] ) < 1e-9f;
		//puncho - TE3r1: AXTE3P-2: and for the tap line's echoes in flight on this slot (its own tail), so the energy mark,
		// OutputEnergy() and the pool's drained ring all wait for them
		result.drained = result.drained && !( memory.line.slot == r && memory.line.tail > 0 );
		for ( int i = 0; i < SND_MIX_SOURCE_LINES; i++ )	//puncho - TE8: and for the source lines' on it
		{
			result.drained = result.drained && !( memory.source[i].slot == r && memory.source[i].tail > 0 );
		}
#endif
#if defined( USE_SOUND_MIXER )
		//puncho - DL6 r3 (AXDL6R-1): an energy-law feed marks this incarnation; while the mark stands this block's return is
		// the energy law's (a source silent since included); it ends once tail and filter history drain or the slot is
		// another incarnation
		if ( ( energyRows >> r ) & 1 )
		{
			memory.roomEnergy[r] = 1;
			memory.roomEnergyIncarnation[r] = room.incarnation;
		}
		const bool energyReturn = memory.roomEnergy[r] != 0 && memory.roomEnergyIncarnation[r] == room.incarnation;
		energyReturns = energyReturns || energyReturn;
		memory.roomEnergy[r] = (unsigned char)( energyReturn && !result.drained );
#endif
		// The encode: each bus channel's two gains ramped from the applied to the entry's; a channel all 0 is skipped.
		for ( int k = 0; k < 4; k++ )
		{
			const float a0 = slot.encode[0][k], b0 = slot.encode[1][k];
			const float a1 = SndRoom_CleanGain( room.encode[0][k] );
			const float b1 = SndRoom_CleanGain( room.encode[1][k] );
			if ( a0 == 0.0f && b0 == 0.0f && a1 == 0.0f && b1 == 0.0f )
			{
				continue;
			}
			if ( !busUsed )
			{
				memset( memory.bus, 0, sizeof( memory.bus ) );
				busUsed = true;
			}
			// r2 (AXR2S-4): the ramp's difference in double, so opposite finite endpoints never overflow
			const double aStep = ( (double)a1 - a0 ) / 441.0, bStep = ( (double)b1 - b0 ) / 441.0;
			float* bus = memory.bus[k];
			for ( int n = 0; n < SND_MIX_BLOCK; n++ )
			{
				const float a = n == SND_MIX_BLOCK - 1 ? a1 : (float)( a0 + ( n + 1 ) * aStep );
				const float b = n == SND_MIX_BLOCK - 1 ? b1 : (float)( b0 + ( n + 1 ) * bStep );
				// r3 (DR-488, AXR2S2-2): the products and their sum in double, so opposite finite products cancel; r4
				// (DR-489, AXR2S3-2): R-R2-8's order, the two products summed first, then the prior bus
				bus[n] = SndMix_Bound( bus[n] + ( (double)outputs[0][n] * a + (double)outputs[1][n] * b ) );
			}
			slot.encode[0][k] = a1;
			slot.encode[1][k] = b1;
		}
#if defined( USE_SOUND_MIXER )
		{
			if ( runZX && ( fw0 > 0.0f || fw1 > 0.0f ) )
			{
				if ( !busUsed )
				{
					memset( memory.bus, 0, sizeof( memory.bus ) );
					busUsed = true;
				}
				const double fwStep = ( (double)fw1 - fw0 ) / 441.0;
				float* busZ = memory.bus[2];
				float* busX = memory.bus[3];
				for ( int n = 0; n < SND_MIX_BLOCK; n++ )
				{
					const float fw = n == SND_MIX_BLOCK - 1 ? fw1 : (float)( fw0 + ( n + 1 ) * fwStep );
					busZ[n] = SndMix_Bound( busZ[n] + (double)outZ[n] * fw );
					busX[n] = SndMix_Bound( busX[n] + (double)outX[n] * fw );
				}
			}
			slot.foaWeight = fw1;
			if ( runZX && !wantFoa )
			{
				convZX->Flush();
				slot.zZX[0] = slot.zZX[1] = 0.0f;
				slot.foaActive = 0;
				slot.foaWarmAge = 0;
				slot.foaWarmSpan = 0;
			}
			else if ( wantFoa )
			{
				slot.foaActive = 1;
			}
		}
#endif
		assert( isfinite( slot.z[0] ) && isfinite( slot.z[1] ) && isfinite( result.level ) );	// r2 (AXR2S-1)
		for ( int n = 0; n < SND_MIX_BLOCK; n++ )
		{
			assert( isfinite( outputs[0][n] ) && isfinite( outputs[1][n] ) );	// r3 (AXR2S2-2): the active rows
		}
	}
	// Once after every slot (SR2ab-11), through outToW; an aliased pair gets both additions.
#if defined( USE_SOUND_MIXER )
	if ( anyFoaRotated && foaAxValid )
	{
		memcpy( memory.foaAxis, foaAx1, sizeof( foaAx1 ) );
		memory.foaAxisValid = 1;
	}
	else
	{
		memory.foaAxisValid = 0;
	}
	if ( busUsed )
	{
		for ( int k = 0; k < 4; k++ )
		{
			for ( int n = 0; n < SND_MIX_BLOCK; n++ )
			{
				assert( isfinite( memory.bus[k][n] ) );	// r3 (DR-488, AXR2S2-2): the bus
			}
		}
	}
	{
		float* wetLeft = world[ outToW[ frame.wetOut[0] ] ];
		float* wetRight = world[ outToW[ frame.wetOut[1] ] ];
		if ( busUsed )
		{
			memory.hrtfEnergy = energyReturns ? 1 : 0;
		}
		const int hrtfState = fieldDecode.Process( memory.bus, busUsed, frame.foa.headphones != 0, frame.roomDecode, wetLeft, wetRight );
		if ( ( hrtfState & 2 ) != 0 && memory.hrtfEnergy != 0 )
		{
			energyReturns = true;
		}
		if ( !busUsed && ( hrtfState & 1 ) == 0 )
		{
			memory.hrtfEnergy = 0;
		}
	}
#else
	if ( busUsed )
	{
		float* wetLeft = world[ outToW[ frame.wetOut[0] ] ];
		float* wetRight = world[ outToW[ frame.wetOut[1] ] ];
		const float* busW = memory.bus[0];
		const float* busY = memory.bus[1];
		for ( int k = 0; k < 4; k++ )
		{
			for ( int n = 0; n < SND_MIX_BLOCK; n++ )
			{
				assert( isfinite( memory.bus[k][n] ) );	// r3 (DR-488, AXR2S2-2): the bus
			}
		}
		// r3 (DR-488, AXR2S2-2): the half-sums and the additions in double, each result bounded on its float row
		if ( frame.roomDecode == SND_MIX_DECODE_STEREO )
		{
			for ( int n = 0; n < SND_MIX_BLOCK; n++ )
			{
				wetLeft[n] = SndMix_Bound( wetLeft[n] + 0.5 * ( (double)busW[n] + busY[n] ) );
				wetRight[n] = SndMix_Bound( wetRight[n] + 0.5 * ( (double)busW[n] - busY[n] ) );
			}
		}
		else if ( frame.roomDecode == SND_MIX_DECODE_MONO )
		{
			for ( int n = 0; n < SND_MIX_BLOCK; n++ )
			{
				wetLeft[n] = SndMix_Bound( wetLeft[n] + (double)0.7071f * busW[n] );
			}
		}
	}
#endif
	//puncho - R2d3 (R-R2-44): advanced once a consumed block, after its room stage, with live slots or none
	memory.blockCounter++;
	// Host stage: world
	SndMaster_World( memory.master, frame.master, world, numW, &status.master );
#if defined( USE_SOUND_MIXER )
	//puncho - DL8b2 (AXDL6R-6): a cut's declick of the old output joins the output rows before the final stage, so its
	// ceiling holds over the combined signal and the master's figures and the meters read that result (round 2 added it
	// after the limiter: 1.626 over the 0.891 ceiling). The rows are by output, as the old output's frames are
	if ( declick )
	{
		SndMix_DeclickRows( memory, protectedRows, frame.numOut );
	}
#endif
	// Host stage: final
	SndMaster_Final( memory.master, frame.master, readWorld, wToOut, numW, protectedRows, frame.numOut, 1.0f, out, &status.master );
#if defined( USE_SOUND_MIXER )
	//puncho - DL6 r2 (AXDL6-4): this block's output kept as played (DL8b2: the declick is in it)
	bool energyPlayed = false;
	for ( int v = 0; v < SND_MIX_MAX_VOICES; v++ )
	{
		energyPlayed = energyPlayed || lawFlags[v] != 0 || ( scratchRow[v] >= 0 && memory.slots[v].voice.lawRelease );
	}
	for ( int n = 0; n < SND_VOICE_RELEASE_FRAMES; n++ )
	{
		memcpy( memory.lastOut[n], out + ( SND_MIX_BLOCK - SND_VOICE_RELEASE_FRAMES + n ) * frame.numOut,
			frame.numOut * sizeof( float ) );
	}
	memory.lastOutFrames = SND_VOICE_RELEASE_FRAMES;
	memory.lastOutEnergy = (unsigned char)( energyPlayed || energyReturns );	// r3 (AXDL6R-1): a room's return too
#endif
	// Host stage: status
	status.blocks = ++memory.blocks;
	for ( int v = 0; v < SND_MIX_MAX_VOICES; v++ )
	{
		status.voices[v].generation = memory.slots[v].voice.generation;
		status.voices[v].ended = memory.slots[v].voice.ended;
	}
#if defined( USE_SOUND_MIXER )
	for ( int v = 0; v < SND_MIX_MAX_VOICES; v++ )	//puncho - DL6 (R-DL-11, AXDLS3-3): the pairs this block consumed
	{
		status.law[v] = memory.law[v];
		status.law[v].release = lawFlags[v];
	}
	memory.lastNumOut = frame.numOut;
#endif
	if ( frame.meters )
	{
		for ( int o = 0; o < frame.numOut; o++ )
		{
			double squares = 0.0;
			float peak = 0.0f;
			for ( int n = 0; n < SND_MIX_BLOCK; n++ )
			{
				const float sample = out[n * frame.numOut + o];
				squares += (double)sample * sample;
				peak = fabsf( sample ) > peak ? fabsf( sample ) : peak;
			}
			status.outRms[o] = (float)sqrt( squares / SND_MIX_BLOCK );
			status.outPeak[o] = peak;
		}
	}
}
