/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013 Robert Beckebans

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 BFG Edition Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/
//puncho - C3e-C: one main-thread publisher, one gated audio-thread reader.
#ifndef __MX_SOUNDHARDWARE_H__
#define __MX_SOUNDHARDWARE_H__

#if defined( USE_SOUND_MIXER )
#include "../snd_mixlink.h"
#include "../snd_reverbmix.h"
#include "../snd_roomsend.h"	//puncho - R3b3 round 2 (AXR3b3S-7): the merge record's identities, the capture's records
// Included by snd_local.h after the platform sink and the sample/voice declarations.
#if defined( MX_NO_XAUDIO2 )
#include "MX_SoundSink_SDL.h"
#else
#include "../XAudio2/XA2_SoundSink.h"
#endif

class idSoundReverb;
struct reverbCarrierFrame_t;

//puncho start - R3b3 (R-R3-49, R-R3-50, R-R3-52; DR-570 ruling 4): the wants of one room serial, merged at its first
// ordinary tick and passed again by its fence ticks, the last tick's wants for the capture, and the overlay's figures.
// Main thread only; the hardware's member roomMerge (its definition here so that the member is complete)
struct mixerRoomMerge_t
{
	unsigned int	serial;							// the reverb's room serial merged; 0 none (R3a3's wants pass as built)
	int				numWants;
	sndRoomWant_t	wants[SND_ROOM_MAX_WANTS];
	int				count[SND_ROOM_MAX_WANTS];		// each want's eligible candidates, its frozen source power and the
	double			sumW2[SND_ROOM_MAX_WANTS];		// matched residual of its slot (both acoustic power)
	double			residual[SND_ROOM_MAX_WANTS];
	int				numTickWants;
	sndRoomWant_t	tickWants[SND_ROOM_MAX_WANTS];
	int				numFed, reverbOnly;
	bool			pending, pFailed;
	//puncho start - R3b3 round 2 (AXR3b3S-7, AXR3b3S-8): the merge's evidence for the capture (each slot's inputs and the
	// identity its residual was matched under, the status, map and epoch it read), the allocation counts before the
	// slot patch, P's silent completion, and the candidate zones the 16 wants left out (the first 8, in zone order)
	struct slot_t
	{
		sndRoomPubIdentity_t	id;
		unsigned int			incarnation, statusIncarnation;
		int						state, zone, fadeOut, tail;
		float					level, residual;
	};
	slot_t				slots[SND_MIX_MAX_ROOMS];
	unsigned long long	statusSequence, acknowledged, published;
	unsigned int		mapSerial, epoch;
	int					allocated, awaiting;
	int					numBeyond;
	int					beyondZone[8], beyondCount[8];
	float				beyondScore[8];
	//puncho - R3b3 round 3 (AXR3b3S2-5): those 8 are one page of them (beyondPage, numBeyondShown on it), each with its
	// frozen source power and matched residual as a kept want has them
	int					beyondPage, numBeyondShown;
	double				beyondPower[8], beyondResidual[8];
	bool				pSilent;
	//puncho end
};
//puncho end

#include "../snd_audiorecord.h"

struct PFFFT_Setup;

class idSoundHardware_Mixer
{
public:
						idSoundHardware_Mixer();
						~idSoundHardware_Mixer();
	void				Init();
	void				Shutdown();
	void				Update();
	idSoundVoice*		AllocateVoice( const idSoundSample* leadinSample, const idSoundSample* loopingSample );
	void				FreeVoice( idSoundVoice* voice );
	void				FenceSamples( const char* sampleName = NULL );
	void				TracePurgeCandidate( idSoundSample* sample );
	void				PullBlock( float* out, int numOut );
	void				BeginSampleFree();
	void				EndSampleFree();
	void				AssertOutsideSampleFree() const;

#if defined( MX_NO_XAUDIO2 )
	typedef idSoundSink_SDL		SoundSink_t;
	void*				GetIXAudio2() const { return NULL; }
#else
	typedef idSoundSink_XAudio2	SoundSink_t;
	IXAudio2*			GetIXAudio2() const { return sink.GetIXAudio2(); }
#endif
	int					GetNumFreeVoices() const { return freeCount; }
	const sndMixStatus_t& GetStatus() const { return lastStatus; }

	// WP-C4 supplies the reverb instances. These entry points retain today's shared face.
	bool				SupportsReverbCarrier() const { return true; }	// the pool waits for a device: see AcquireReverbCarrier
	bool				AcquireReverbCarrier();
	bool				ReleaseIdleReverbGraph() { return false; }
	//puncho - R2c (R-R2-37): the carrier is the room pool; live is any published room entry live
	bool				ReverbCarrierLive() const { return ReverbBusVoiceCount() != 0; }
	int					ReverbBusVoiceCount() const
	{
		int live = 0;
		for( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
		{
			live += roomOut[i].live != 0;
		}
		return live;
	}
	void				SubmitReverbFrame( const reverbCarrierFrame_t& frame );
	void				BeginReverbMap( idSoundReverb* owner );
	void				EndReverbMap( bool soundCarried );
	void				DetachReverb( const idSoundReverb* owner );
	void				PrintReverbVoices() const;
	bool				GetActiveVoiceCounts( uint32& sourceVoices, uint32& submixVoices ) const;
	void				DrawHudOverlay() const;

	bool				StartAudioRecord( const char* tag = NULL, bool applyMasterGain = true );
	bool				StopAudioRecord();
	void				GetAudioRecordStatus( sndAudioRecordStatus_t& out ) const;

private:
	// In masterdemo's settings order; the compressor depth has a ceiling-dependent range.
	enum mixerSetting_t { HDR_ON, HDR_CEILING, HDR_RELEASE, EQ_ON, LOW_HZ, LOW_DB, HIGH_HZ, HIGH_DB,
		COMP_ON, COMP_UNDER, COMP_RATIO, COMP_ATTACK, COMP_RELEASE, MAKEUP, LIMIT_CEILING, LIMIT_HOLD, LIMIT_RELEASE };
	inline static idCVar mixerSettings[] =
	{
		{ "s_mixHdr", "0", CVAR_FLOAT, "HDR window: zero off, nonzero on" },
		{ "s_mixHdrCeilingDb", "-12", CVAR_FLOAT, "HDR ceiling in dBFS", -60, 60 },
		{ "s_mixHdrReleaseMs", "500", CVAR_FLOAT, "HDR recovery in milliseconds", 0, 60000 },
		{ "s_mixEq", "0", CVAR_FLOAT, "Tone shelves: zero off, nonzero on" },
		{ "s_mixLowHz", "180", CVAR_FLOAT, "Bass shelf corner in Hz", 60, 400 },
		{ "s_mixLowDb", "0", CVAR_FLOAT, "Bass shelf gain in dB", -12, 12 },
		{ "s_mixHighHz", "2500", CVAR_FLOAT, "Treble shelf corner in Hz", 1000, 8000 },
		{ "s_mixHighDb", "0", CVAR_FLOAT, "Treble shelf gain in dB", -12, 12 },
		{ "s_mixCompress", "0", CVAR_FLOAT, "Compressor: zero off, nonzero on" },
		{ "s_mixCompUnderDb", "6", CVAR_FLOAT, "Threshold depth: ceiling to ceiling+60; cleaned with the ceiling" },
		{ "s_mixCompRatio", "3", CVAR_FLOAT, "Compression ratio", 1, 20 },
		{ "s_mixCompAttackMs", "2", CVAR_FLOAT, "Compressor attack in milliseconds", 0, 50 },
		{ "s_mixCompReleaseMs", "120", CVAR_FLOAT, "Compressor recovery in milliseconds", 10, 2000 },
		{ "s_mixMakeupDb", "0", CVAR_FLOAT, "Post-compressor gain in dB", -12, 12 },
		{ "s_mixLimitCeilingDb", "-1", CVAR_FLOAT, "Final peak ceiling in dBFS", -12, 0 },
		{ "s_mixLimitHoldMs", "30", CVAR_FLOAT, "Limiter hold in milliseconds", 0, 200 },
		{ "s_mixLimitReleaseMs", "50", CVAR_FLOAT, "Limiter recovery in milliseconds", 1, 2000 }
	};

	static constexpr int NUM_SETTINGS = sizeof( mixerSettings ) / sizeof( mixerSettings[0] );
	static_assert( LIMIT_RELEASE + 1 == NUM_SETTINGS, "setting indices must cover the table" );

	friend class idSoundVoice_Mixer;
	void				ShutAndWait();
	void				PublishFrame( bool tickRoom = true );
	//puncho - R3b3 round 2 (AXR3b3S-7): a stage-3 publication's merge, slot and command evidence
	void				CaptureRoomEvidence( sndRoomCapPub_t& pub, const sndMixFrame_t& frame, bool pSilent, int allocated, int awaiting );
	void				TickReverb( bool allowIRSlice );	//puncho: R1b2: false loads no partition (the fence publish)
	void				FormatRoomLine( char* line, int size ) const;	//puncho - R2c (R-R2-38): overlay and print
	//puncho - R2c r4 (DR-526): the map's blocks made and touched where the capacity is set, freed with the map
	void				ReserveRooms();
	void				FreeRoomReserve();
	//puncho - R2c r5 (DR-528): every pool block locked in memory from its making to its free, so that the load's
	// working-set trim leaves it; a failed lock is counted and the block used unlocked
	//puncho - R2c r6 (DR-529): both over the block's arena alone (bytes of it), rounded up to whole pages
	void				LockRoomBlock( void* block, size_t bytes );
	void				FreeRoomBlock( void* block, size_t bytes );	// unlocked, then freed; NULL: nothing
	unsigned long long	RoomBytes() const;	// attached and reserved
	void				PrepareSettings( const float* values );
	void				EnsureSpectrumInit();
	void				FreeSpectrum();
	void				UpdateSpectrum( int nowMs, float dtSec, float masterGain );
	void				DrainAudioRecord( float masterGain, bool allowAutoStop = true );
	static void			RecordAudio_f( const idCmdArgs& args );
#ifndef ID_RETAIL
	static void			TestStall_f( const idCmdArgs& args );
	static void			TestPurge_f( const idCmdArgs& args );
	static void			TestViews_f( const idCmdArgs& args );
	void				ReportKeptCandidates();
#endif
	void				NoteStop();
	unsigned int		NextGeneration();

	SoundSink_t			sink;
	idSoundMixer		mixer;
	idSoundMixLink		link;
	void*				mixerMemory;
	idSoundVoice		voices[SND_MIX_MAX_VOICES];
	int					freeSlots[SND_MIX_MAX_VOICES];
	int					freeHead;
	int					freeCount;
	unsigned int		generation;
	unsigned int		resetSerial;
	unsigned int		hdrSerial;
	unsigned long long	stopSequence;
	sndHdrParms_t		hdrParms;
	sndMasterCoefs_t		masterCoefs;
	sndMixStatus_t		lastStatus;
	idSoundReverb*		reverbOwner;
	//puncho - C4-R: main-thread state, kept entries alone cross the link.
	idSoundReverbMix		reverbMix;
	//puncho - R2c (R-R2-30): the room pool's blocks and entries, today's mode (one room, the listener's)
	//puncho - R2c r6 (DR-529): each block (here and in roomReserve) as Mem_Alloc16 made it, kept for its free;
	// Attach, the lock and the unlock take the page-aligned arena inside it (MX_SoundHardware.cpp's Mixer_RoomArena)
	void*				roomMemory[SND_MIX_MAX_ROOMS];	// the block attached to each slot; NULL: detached
	sndMixRoom_t		roomOut[SND_MIX_MAX_ROOMS];		// TickRooms' entries, published whole as frame.rooms
	idSoundConvolver*	roomConvolverZX[SND_MIX_MAX_ROOMS];	// twin (Z, X) FOA convolver per slot
	float				roomFoaWeight[SND_MIX_MAX_ROOMS];	// [0..1] own-room 3D FOA blend weight per slot
	bool				roomHasZoneFoa = false;				// F3-03: active map carries BAK_ZONE_FOA directional data
	mixerRoomMerge_t	roomMerge;						//puncho - R3b3 (DR-570 ruling 4): this serial's merged wants
	int					roomCapacity;		// the map's longest room in partitions; 0: no bake, every slot retires
	int					roomCount;			// s_acousticRooms at the begin hook
	//puncho - R2c r5 (DR-527): the count the last reserve covered; a slot below it with no reserve block was refused
	int					roomReservedCount;
	int					prevOwnZone;		// the own room held until the listener's new room is live; -1: none
	int					usableSlots;		// attached, below roomCount, of roomCapacity
	unsigned char*		roomZoneFailed;		// ( numZones + 7 ) / 8 bytes for this map; NULL: none
	bool				roomWarned;			// a take failed on this map
	bool				roomPrepared;		// false: the bits could not be allocated, the map makes no wants
	bool				roomBootstrap;		// the own room first: takes stop at one usable slot until it is ready
	//puncho - R2c r5 (DR-527): the last take's two cycle queries succeeded and the counter's rate was validated
	bool				roomTakeThreadValid;
	//puncho - R2c (DR-501, DR-507): the times the overlay's medians read, rings of the last updates and blocks
	unsigned int		roomWorkUs[64];		// updates that took or loaded
	unsigned int		roomLoadUs[64];		//puncho - R2c r2 (AXCS-5): updates that loaded, without the takes
	unsigned int		roomWorkCount;		// writes so far; the ring holds the last 64
	unsigned int		roomLoadCount;
	//puncho - R2c r2 (AXCS-5): every block the pull mixes, written by the audio thread (relaxed), read at a print
	std::atomic<unsigned int>	roomBlockUs[64];
	std::atomic<unsigned int>	roomBlockCount;
	unsigned int		roomTakeUs;			// the last take, unrounded
	//puncho - R2c r4 (DR-526): slot i's block of roomCapacity, made and every page touched at the begin hook or a
	// restart's Init, held detached until its take attaches it; NULL: none held
	void*				roomReserve[SND_MIX_MAX_ROOMS];
	unsigned int		roomAllocUs;		// the last take's Mem_Alloc16 alone (none held); 0 when it made none (r5)
	unsigned int		roomAttachUs;		// the last take's Attach alone; 0 when it did not run (r5)
	unsigned int		roomTakeThreadUs;	// the last take on its thread's own clock; printed only where it is valid (r5)
	unsigned int		roomReserveUs;		// the last reserve: its allocations and first touch
	unsigned int		roomUnreservedTakes;	// this map's takes beyond the reserved count, allocating as before (r5)
	//puncho - R2c r5 (DR-528): this map's failed locks (warned at the first); the reserve's block size, for its unlock
	unsigned int		roomLockFailures;
	size_t				roomReserveBlockBytes;
	unsigned long long	roomPeakBytes;		// attached and reserved, the largest since the begin hook
	uint64				clockBaseUs;		// Init's engine clock and time-stamp counter: the thread clock's rate
	uint64				clockBaseTicks;
	unsigned int		reverbMapSerial;
	uint64				reverbTickUs;
	unsigned int		reverbMaxTickUs;
	int					reverbRefusedSeen;		//puncho: R1b2 (DR-458): the bridge's refusal count already warned about
	unsigned int		reverbRefusedSerial;	// the map serial of the last warning
	idDebugGraph*		vuMeterRMS;
	idDebugGraph*		vuMeterPeak;
	int					lastResetTime;
#if !defined( MX_NO_XAUDIO2 )
	bool				endpointNotifyPending;
	int					endpointNotifyTime;
#endif
	float				settingValues[NUM_SETTINGS];
	bool				hdrOn;
	bool				meters;
	unsigned long long	firstMeterSequence;
	int					meterPeakTimes[SND_MIX_MAX_OUT];
	float				hudRms[SND_MIX_MAX_OUT];
	float				hudPeak[SND_MIX_MAX_OUT];
	float				hudPeakHold[SND_MIX_MAX_OUT];
	int					hudPeakHoldTimes[SND_MIX_MAX_OUT];
	char				hudChannelNames[SND_MIX_MAX_OUT][8];
	int					hudLastMeterMs;
	bool				hudMetersValid;
	float				lastMasterGain;
	mutable int			hudLatencyFrames;
	mutable int			hudLatencyMs;
	mutable unsigned int hudGlitchTotal;
	mutable int			hudGlitchMs;

	// Real-time 32-band log RTA frequency histogram (stereo power-averaged pffft 2048-point real FFT on main thread)
	static constexpr int SPEC_FFT_SIZE  = 2048;
	static constexpr int SPEC_RING_SIZE = 4096;
	static constexpr int SPEC_RING_MASK = SPEC_RING_SIZE - 1;
	static constexpr int SPEC_NUM_BANDS = 32;
	PFFFT_Setup*		specSetup;
	float*				specArena;				// 5 * SPEC_FFT_SIZE 64-byte-aligned floats (timeInL/R, freqOutL/R, work)
	float				specHann[SPEC_FFT_SIZE];
	float				specBandEdges[SPEC_NUM_BANDS + 1];
	std::atomic<float>	specRingL[SPEC_RING_SIZE];
	std::atomic<float>	specRingR[SPEC_RING_SIZE];
	std::atomic<unsigned int>	specTapEnabled;
	std::atomic<unsigned int>	specWritePos;
	unsigned int		specEnablePos;
	unsigned int		specLastReadPos;
	float				specBandDb[SPEC_NUM_BANDS];
	float				specBandPeakDb[SPEC_NUM_BANDS];
	int					specBandPeakTimes[SPEC_NUM_BANDS];
	bool				specValid;

	// Lock-free stereo 16-bit PCM WAV recorder (saves to debug/audio/)
	static constexpr unsigned int RECORD_RING_FRAMES = 262144;	// ~5.94 s stereo float buffer (2 MB, allocated only while recording)
	static constexpr unsigned int RECORD_RING_MASK   = RECORD_RING_FRAMES - 1;
	float*				recordRing;				// 2 * RECORD_RING_FRAMES interleaved L/R floats
	idFile*				recordFile;
	std::atomic<unsigned int>	recordActive;
	std::atomic<unsigned int>	recordWritePos;
	std::atomic<unsigned int>	recordReadPos;
	std::atomic<unsigned int>	recordDroppedBlocks;
	unsigned int		recordFramesWritten;
	float				recordLeftWeights[SND_MIX_MAX_OUT];
	float				recordRightWeights[SND_MIX_MAX_OUT];
	float				recordRecentPeak;
	bool				recordApplyMasterGain;
	bool				recordWriteFailed;
	char				recordRelPath[MAX_OSPATH];
	char				recordLastSavedPath[MAX_OSPATH];

	int					lastPerfPrintTime;
	int					showMixer;
	unsigned int		publishUs;
	unsigned int		reportedMaxPublishWaitUs; //puncho - DR-318: last second, reused by the overlay.
#ifndef ID_RETAIL
	unsigned int		testLoadKept;
	unsigned int		testLoadWaits;
	uint64				testLoadWaitUs;
	bool				testLoadActive;
	int					testStallMS;
	bool				testHold;
	std::atomic<unsigned long long> testZeroUntilUs;
	std::atomic<unsigned int> testHoldMS;
	std::atomic<unsigned long long> testHoldStartUs;
	std::atomic<unsigned long long> testHoldEndUs;
#endif

	std::atomic<unsigned int>	gate;
	std::atomic<unsigned int>	inBlock;
	std::atomic<unsigned int>	pulls;
	std::atomic<unsigned int>	maxPublishWaitUs; //puncho - DR-318: audio raises, main exchanges to zero.
	int					streamChannels;	// set behind the gate, immutable while open
	// Only the audio thread writes these after the gate opens.
	unsigned int		blockTimes[100];
	unsigned int		blockTimeIndex;
	unsigned int		lateBlocks;
	unsigned long long	lastSequence;
	// Main-thread fence counters, kept across restarts.
	unsigned int		fences;
	unsigned int		fenceWaits;
	uint64				maxFenceWaitUs;
	uint64				fenceWaitUs;
	unsigned int		stalls;
#if defined( _DEBUG )
	bool				insideSampleFree;
#endif
};

class idSoundHardware : public idSoundHardware_Mixer
{
};

#endif // USE_SOUND_MIXER
#endif
