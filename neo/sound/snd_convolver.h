//puncho - C1-K: engine-independent partitioned convolution, R-C1-1 to R-C1-16.
#ifndef __SND_CONVOLVER_H__
#define __SND_CONVOLVER_H__

#include <stddef.h>

#define SND_CONV_RATE				44100
#define SND_CONV_BLOCK			441
#ifndef SND_CONV_FFT
#define SND_CONV_FFT				960
#endif
#define SND_CONV_EARLY_PARTITIONS	8
//puncho - the director (DR-265): the 1.0 s cap of DR-253 is the engine's; a listening demo may be built at another
// cap to put it to the ear (WP-C1 R-C1-1)
#ifdef USE_SOUND_MIXER
#define SND_CONV_ROOM_PARTITIONS	400	//puncho: DR-471, the owner: the mixer's rooms hold 4 s
#else
#define SND_CONV_ROOM_PARTITIONS	100
#endif
#ifndef SND_CONV_MAX_PARTITIONS
#define SND_CONV_MAX_PARTITIONS	SND_CONV_ROOM_PARTITIONS
#endif
//puncho - WP-R4ab R-R4-3: above 128 committed partitions, a 16-partition head of 441 and tail groups of 3528 (eight
// partitions) with a 7680-point FFT, starting at sample 7056. A long room needs a capacity above 128.
#define SND_CONV_SHORT_PARTITIONS	128
#define SND_CONV_HEAD_PARTITIONS	16
#define SND_CONV_GROUP_PARTITIONS	8
#define SND_CONV_GROUP			3528
#define SND_CONV_LARGE_FFT		7680
//puncho - TE7a2a r1: AXTE7A2A-O-3: two near inputs share the head: the first feeds partitions 0..7, the second 8..15
// (a short room's first 16, a long room's head), each partition at its own scale. AXTE7A2A-O-1: a scale's move is
// cross-faded across the block as the four gains are, so it never steps.
#define SND_CONV_NEAR_PARTITIONS	8
//puncho - TE7a2a r2: price: at most SND_CONV_NEAR_MOVES scales move a block, all of one input, each by at most
// SND_CONV_NEAR_STEP (DR-718): the cross-fade removes the click that held TE7 D8 to 0.05, and a block's fade work stays
// four partitions' whatever the step.
#define SND_CONV_NEAR_MOVES		4
//puncho - TE7a2a r4: AXTE7B-O-2 (DR-725): TE7b's targets span -0.7..1.5 (h held 0.3..2.5), so a 2.2 swing takes
// 2.2 / 0.55 = 4 moves a scale: all 16 scales (64 moves, 4 a block) in 16 blocks, one input's 8 in 8, where 0.25 took 9
// moves a scale and 36 blocks. The price is per moving partition, so the larger step costs nothing.
#define SND_CONV_NEAR_STEP		0.55f
//puncho - TE7a2a r2: price: both near inputs' worst block in CostUnits' units (four moving scales of one input, the other
// live and held), measured in TE7a2a-report.md's Round 2; the pool reserves it once beside six long rooms (DR-718).
#define SND_CONV_NEAR_UNITS		32

// R-C1-8: one owner at a time, including queries and Shutdown. The caller must
// remove an instance from the mix before loading it. No lock or atomic lives here.
// Init/Shutdown are explicit; the caller owns the aligned block until Shutdown.
//puncho - R4b1 (R-R4-10): PFFFT's setup checks its two allocations (the one local change to the vendored copy), so
// a failed setup returns NULL; Init then frees any setup it made and returns false.
class idSoundConvolver
{
public:
						idSoundConvolver();
	static size_t		MemoryBytes( int maxPartitions );
	bool				Init( void* memory, int maxPartitions );
	void				Shutdown();
	void				BeginIR();
	void				LoadPartition( int k, const float* left, const float* right );
	void				EndIR( int numPartitions );
	// R-C1-13: a zero buffer with nonzero gain is live and keeps the tail alive.
	// A caller with nothing to send passes NULL; Process does not scan the input.
	//puncho - Adds to the supplied rows (NULL input and gain ramps too); idle calls leave them unchanged, and both rows may be the same.
	void				Process( const float* in, float inGain, float earlyGain, float lateGain, float* outLeft, float* outRight );
	//puncho - WP-R4ab R-R4-1: Process is this call with earlyIn NULL, in as lateIn and the local clock. blockPhase -1
	// counts calls since the last reset; 0..7 is the mixer's consumed-block clock, with roomPhase 0..7 fixed per live
	// slot. A tail group completes when blockPhase == roomPhase. A phase jump while the tail rings asserts and, in
	// release, flushes.
	//puncho - WP-R4c R-R4-2: earlyIn is R5's signed correction E, lateIn the late input L, each ramped by its own input
	// gain. Partitions 0..7 hear float( E + L ) at earlyGain; partitions 8.. hear L alone at lateGain. NULL is silence.
	//puncho - TE7a2a r1: AXTE7A2A-O-1, O-3, M-1 (on TE7 D5, D8, traps 2, 8, 10): two optional near inputs, each mono, 441
	// samples, already at the slot's input gain (no gain of their own), NULL on a block their row was not fed (trap 2).
	// nearIn feeds partitions 0..min( P, 8 )-1 (the tap line's row, whose place factors are partitions 0..7's); nearLateIn
	// feeds 8..min( P, 16 )-1 (a row without them, as partitions 8.. hear L alone) and does nothing when P < 9. Each has
	// its own 960-point forward, ring, scales and countdown: partition k adds the input times its scale s_k into the
	// accumulator k already uses, so it leaves at earlyGain (k < 8) or lateGain (8..15). Targets ( h_k - 1 ): nearTargets[j]
	// is partition j's, nearLateTargets[j] partition 8 + j's, for j below the count (0 past it); one outside +-65536 or
	// not finite is taken as 0. On a live call on a silent ring (after Init, a new response, Flush or a drain) the scales
	// snap to the targets, nothing being heard. Else (r2: price) at most SND_CONV_NEAR_MOVES scales move a block, all of one
	// input (when both have moves, the inputs alternate block by block), the largest remaining | target - s_k | first (ties
	// to the lower partition), each by at most SND_CONV_NEAR_STEP and cross-faded across the block, ( i + 1 ) / 441 from old
	// to new as the gains; every other scale holds. A NULL call reads no targets and holds that input's scales while its
	// ring drains by its own countdown inside TailBlocksLeft. Both NULL (or count < 1, or targets NULL) on silent rings is
	// today's call bit for bit.
	void				ProcessClocked( const float* earlyIn, const float* lateIn,
							float earlyInGain, float lateInGain, float earlyGain, float lateGain,
							float* outLeft, float* outRight, int blockPhase = -1, int roomPhase = 0,
							const float* nearIn = NULL, int nearCount = 0, const float* nearTargets = NULL,
							const float* nearLateIn = NULL, int nearLateCount = 0, const float* nearLateTargets = NULL );
	// R-R4-5: a room's peak work per block in uniform-partition units; 801 for an invalid count.
	static int			CostUnits( int numPartitions );
	int					TailBlocksLeft() const;
	void				Flush();

private:
						idSoundConvolver( const idSoundConvolver& ) = delete;
	idSoundConvolver&	operator=( const idSoundConvolver& ) = delete;
	void				ClearHistory();
	void				ClearWindows();
	void				TransformGroup( int group );

	void*				setup;
	void*				largeSetup;		// R-R4-3: the 7680-point setup, only when capacity > 128
	float*				irSpectra;
	float*				inputSpectra;
	float*				accumulators;
	float*				window;
	float*				timeBuffer;
	float*				work;
	float*				largeIr;		// 2G tail spectra; a short room in a long arena keeps its small spectra 16.. here
	float*				largeHistory;	// G slots: raw taps while loading, then the tail input ring or short-room history
	float*				sums;
	float*				largeWindow;
	float*				largeTime;
	float*				largeWork;
	float*				ready;			// the last inverted tail group, L samples per channel
	unsigned char*		live;			// then R4c's E = min( C, 8 ) combined-slot flags (Init)
	unsigned char*		loadedMask;
	unsigned char*		dirty;
	int					capacity;
	int					smallSlots;		// partitions held in the small region: capacity, or 16 in a long arena
	int					liveBytes;
	int					capacityGroups;
	int					partitions;
	int					groups;			// tail groups of the committed response; 0 runs the uniform algorithm
	int					ringLength;
	int					head;
	int					earlyHead;
	int					tail;			// TailBlocksLeft: the largest of the four countdowns (L, E, two near rings) //puncho - TE7a2a r1: M-2, P-3
	int					lateTail;
	int					earlyTail;
	int					newestGroup;
	int					localPhase;
	int					lastPhase;
	int					lastRoomPhase;
	bool				lastGlobal;
	bool				loading;
	bool				jobLive;
	bool				readyLive;
	bool				collectLive;		// an input block of the group being collected was live
	bool				previousCollectLive;
	float				previousInGain;
	float				previousEarlyInGain;
	float				previousEarlyGain;
	float				previousLateGain;
	bool				previousLive;
	bool				previousEarlyLive;
	bool				gainsValid;
	//puncho - TE7a2a r1: O-1, O-3 (on D5, D8): one near input's state. Its applied scales are kept from call to call as
	// the gains are. Its ring of spectra (min( C, 8 ) for partitions 0..7; min( C, 16 ) when C > 8 for 8..15, as partition
	// 15 reads 15 blocks back), its window and its cross-fade's two accumulators follow every other float region, its
	// flags every other flag (Init).
	struct nearInput_t
	{
		float			scales[SND_CONV_NEAR_PARTITIONS];
		float*			spectra;
		float*			window;
		float*			fade;			// left then right: the moved scales' changes, faded out across the block
		unsigned char*	flags;
		int				head;
		int				tail;			// the ring's countdown: its length after a live call, then down to 0 (trap 8)
		bool			previousLive;
	};
	nearInput_t			nearInputs[2];	// 0: partitions 0..7; 1: partitions 8..15
	int					nearTurn;		//puncho - TE7a2a r2: price: the input that moves when both have moves
#ifndef NDEBUG
	mutable bool		busy;
#endif
};

int SndConvolver_SelfTest( void ( *print )( const char* line ), void* ( *alloc16 )( size_t ), void ( *free16 )( void* ) );

#endif
