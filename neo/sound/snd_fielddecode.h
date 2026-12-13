// Real-time 960-point PFFFT 1st-order Ambisonic (ACN/SN3D) to binaural ear decoder (CIPIC-124).
// Overlap-save with 519-sample rolling history + 441-sample block = 960 FFT, 0 samples algorithmic delay,
// zero audio-thread allocations, smooth 5-block (2205-sample) output-domain crossfade to stereo/mono matrix.
#ifndef __SND_FIELDDECODE_H__
#define __SND_FIELDDECODE_H__

#include <stddef.h>
#include "snd_hrtf.h"

#define SND_FIELD_BLOCK			441
#define SND_FIELD_FFT			768
#define SND_FIELD_HISTORY		( SND_FIELD_FFT - SND_FIELD_BLOCK )		// 327 samples
#define SND_FIELD_TAIL_FRAMES	( SND_HRTF_FIELD_TAPS - 1 )				// 326 samples FIR support
#define SND_FIELD_FADE_BLOCKS	5										// 2205 samples (~50 ms) mode crossfade
#define SND_FIELD_ARENA_FLOATS	( 17 * SND_FIELD_FFT )

static_assert( SND_FIELD_HISTORY >= SND_FIELD_TAIL_FRAMES, "overlap-save history must cover full field FIR tail" );

class idSoundFieldDecode
{
public:
				idSoundFieldDecode();
				~idSoundFieldDecode();

	static size_t ArenaFloats() { return SND_FIELD_ARENA_FLOATS; }

	// Main-thread lifecycle: allocates PFFFT 768 setup + pre-transformed 8 EQ'd HRTF spectra + aligned audio scratch.
	// If externalArena is provided (16-byte aligned, >= ArenaFloats() floats), uses it without owning/freeing it.
	bool		Init( float* externalArena = NULL );
	void		Shutdown();
	bool		IsReady() const { return ready; }
	const double* FieldPower() const { return &Q[0][0]; }

	// Audio-thread reset (stream restart / clear history).
	void		Reset();

	// Audio-thread block decode:
	//   bus[4][441]: summed 4-ch ACN/SN3D room bus (W, Y, Z, X) in listener-head space; valid when busActive is true.
	//   wantHeadphones: true -> CIPIC-124 binaural HRTF (stereo output only); false -> matrix decode.
	//   decodeMode: 0 = stereo (0.5*(W+Y), 0.5*(W-Y)), 1 = mono (0.7071*W).
	//   wetLeft / wetRight: additive ear outputs (441 samples each; wetRight may alias wetLeft in mono).
	// Returns 2-bit bitmask: bit 0 (1) = audible FIR tail remains after this block; bit 1 (2) = HRTF emitted samples this block.
	int			Process( const float bus[4][SND_FIELD_BLOCK], bool busActive, bool wantHeadphones, int decodeMode,
						 float* wetLeft, float* wetRight );

private:
				idSoundFieldDecode( const idSoundFieldDecode& ) = delete;
	idSoundFieldDecode& operator=( const idSoundFieldDecode& ) = delete;

	void*		setup;		// PFFFT_Setup* for N=768 REAL
	float*		arena;		// single 16-byte aligned block: spectra[8][768] + scratch buffers
	float*		spectra;	// [2 ears][4 ch][768]
	float*		busSpec;	// [4][768]
	float*		accum;		// [2][768]
	float*		window;		// [768]
	float*		timeOut;	// [768]
	float*		work;		// [768]
	float		history[SND_HRTF_CHANNELS][SND_FIELD_HISTORY];
	double		Q[SND_HRTF_CHANNELS][SND_HRTF_CHANNELS];
	float		headWeight;
	int			rawTailFrames;
	bool		ownsArena;
	bool		ready;
};

#endif /* !__SND_FIELDDECODE_H__ */
