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
//puncho - C3e-C: the engine's mixer lifetime, publication and sample fence.
#include "precompiled.h"
#pragma hdrstop
#if defined( USE_SOUND_MIXER )
#include "../snd_local.h"
#include "../snd_acousticfile.h"
#include "../snd_acoustics.h"
#include "../snd_roomroute.h"	//puncho - R3a3 (R-R3-83): SndRoomSend_After
#include "../../imgui/ImGui_Hooks.h"
#include "MX_SoundHardware_local.h"
#include "MX_CinematicAudio.h"
#if defined( __SSE__ ) || defined( _M_X64 ) || defined( _M_IX86 )
#include <xmmintrin.h>
#endif

idCVar s_showLevelMeter( "s_showLevelMeter", "0", CVAR_BOOL | CVAR_ARCHIVE, "Show VU meter" );
idCVar s_meterTopTime( "s_meterTopTime", "1000", CVAR_INTEGER | CVAR_ARCHIVE, "Peak hold in milliseconds" );
idCVar s_meterPosition( "s_meterPosition", "100 100 20 200", CVAR_ARCHIVE, "VU meter location (x y w h)" );
idCVar s_showPerfData( "s_showPerfData", "0", CVAR_BOOL, "Print mixer performance once a second" );
idCVar s_showMixer( "s_showMixer", "0", CVAR_INTEGER, "Compact mixer + level meter HUD (1 = standard, 2 = adds sync/glitch counters); prints telemetry to console once a second", 0, 2 );
extern idCVar s_debugHardware;
static idOverlayHandle mixerOverlay;
//puncho - DL4 r2 (AXDL4-6): the first publication made with the recording open (the stock law's: the energy law closes
// or refuses it first), 0 while none is open. The recording's L rows take a status the mixer made from it on, never one
// held from before the recording (a level meter left on keeps its own gate, firstMeterSequence)
static unsigned long long mixRecordMeterSequence = 0;
//puncho - DL4 r3 (AXDL4R-8): forgotten at the link's initialization (an s_restart keeps the recording open while the
// sequences start again from 0) and at each open and close of a recording (a new name in one update), so the next
// publication with a recording open takes it again
void Mixer_ResetRecordMeter()
{
	mixRecordMeterSequence = 0;
}
//puncho - DL8b2 (carried row 35, the restart timing): whether a closing request has anything to fade. The last published
// frame carried a command with the energy pair (main thread, PublishFrame), or the last block's output carries the energy
// law (the callback, idSoundMixer::OutputEnergy after each Block). Neither: a stock stream, closed at once as build 129
// closed it, with no request and no wait
static bool						mixerPublishedEnergy;
static std::atomic< unsigned int >	mixerOutputEnergy;
#ifndef ID_RETAIL
//puncho start - DL8b2 (AXDL5AR-4, carried row 15): s_mixTestSpare [ms], the spare's own test voice, not retail. Armed by
// the command; the first hardware Update after it with exactly one slot free and the other 127 slots playing takes that
// slot and starts a silent loop on it (mixerTestSparePcm: static, the program's own, so no fence or free can reach its
// sample) under the playing world's latch, for ms (500 by default), then stops and frees it; a later winner meets no free
// slot meanwhile. Update prints its start, the first consumed status with its generation playing beside 127 others (128
// mixed: "witnessed") and its end; an arm with no such update in 10 s lapses, said so. Init forgets a voice in play
static short				mixerTestSparePcm[SND_MIX_BLOCK * 10];
struct mixerTestSpare_t
{
	int				askedMs;	// armed with this length; 0 none
	int				armedMs;	// Sys_Milliseconds at the arm
	int				slot;		// the voice's slot; -1 none
	int				startMs;
	bool			witnessed;
};
static mixerTestSpare_t		mixerTestSpare = { 0, 0, -1, 0, false };
//puncho end
#endif
#ifndef ID_RETAIL
idCVar s_mixTestDump( "s_mixTestDump", "0", CVAR_BOOL, "Dump mixer commands beside s_mixRecord's CSV" );

void idSoundHardware_Mixer::TestStall_f( const idCmdArgs& args )
{
	if( args.Argc() < 2 || args.Argc() > 3 || ( args.Argc() == 3 && idStr::Icmp( args.Argv( 2 ), "hold" ) != 0 ) )
	{
		idLib::Printf( "usage: s_mixTestStall <ms> [hold] (applied by the next Update)\n" );
		return;
	}
	idSoundHardware_Mixer& hw = soundSystemLocal.hardware;
	hw.testStallMS = idMath::ClampInt( 0, 60000, atoi( args.Argv( 1 ) ) );
	hw.testHold = args.Argc() == 3;
	idLib::Printf( "mixer test: queued %d ms %s\n", hw.testStallMS, hw.testHold ? "hold" : "zeros" );
}

void idSoundHardware_Mixer::TestPurge_f( const idCmdArgs& args )
{
	if( args.Argc() != 2 )
	{
		idLib::Printf( "usage: s_mixTestPurge <sample name from listSamples>\n" );
		return;
	}
	for( int i = 0; i < soundSystemLocal.samples.Num(); i++ )
	{
		idSoundSample* sample = soundSystemLocal.samples[i];
		if( idStr::Icmp( sample->GetName(), args.Argv( 1 ) ) == 0 )
		{
			if( sample == soundSystemLocal.defaultSample )
			{
				idLib::Printf( "mixer test: refusing the missing-sound sample '%s'\n", sample->GetName() );
				return;
			}
			const uint64 begin = Sys_Microseconds();
			sample->FreeData();
			sample->LoadResource();
			idLib::Printf( "mixer purge: %s elapsedUs=%llu loaded=%d\n", sample->GetName(),
				( unsigned long long )( Sys_Microseconds() - begin ), sample->IsLoaded() ? 1 : 0 );
			return;
		}
	}
	idLib::Printf( "mixer test: sample '%s' not found\n", args.Argv( 1 ) );
}

// A pacifier can make the loop keep a candidate. Observe it before another pass can free it.
void idSoundHardware_Mixer::ReportKeptCandidates()
{
	if( !testLoadActive || !s_debugHardware.GetBool() )
	{
		return;
	}
	for( int i = 0; i < soundSystemLocal.samples.Num(); i++ )
	{
		idSoundSample* sample = soundSystemLocal.samples[i];
		if( sample->WasMixerPurgeCandidate() )
		{
			idLib::Printf( "mixer purge kept: %s\n", sample->GetName() );
			sample->SetMixerPurgeCandidate( false );
			testLoadKept++;
		}
	}
}

void idSoundHardware_Mixer::TestViews_f( const idCmdArgs& args )
{
	const bool beginLoad = args.Argc() == 2 && idStr::Icmp( args.Argv( 1 ), "beginLoad" ) == 0;
	const bool endLoad = args.Argc() == 2 && idStr::Icmp( args.Argv( 1 ), "endLoad" ) == 0;
	if( args.Argc() != 1 && !beginLoad && !endLoad )
	{
		idLib::Printf( "usage: s_mixTestViews [beginLoad|endLoad]\n" );
		return;
	}
	idSoundHardware_Mixer& hw = soundSystemLocal.hardware;
	if( beginLoad )
	{
		hw.testLoadKept = 0;
		hw.testLoadWaits = hw.fenceWaits;
		hw.testLoadWaitUs = hw.fenceWaitUs;
		hw.testLoadActive = true;
		for( int i = 0; i < soundSystemLocal.samples.Num(); i++ )
		{
			soundSystemLocal.samples[i]->SetMixerPurgeCandidate( false );
		}
		idLib::Printf( "mixer load: begin waits=%u sumWaitUs=%llu\n", hw.testLoadWaits, ( unsigned long long )hw.testLoadWaitUs );
		return;
	}
	if( endLoad )
	{
		if( !hw.testLoadActive )
		{
			idLib::Printf( "mixer load: no beginLoad mark\n" );
			return;
		}
		hw.ReportKeptCandidates();
		idLib::Printf( "mixer load: waits=%u sumWaitUs=%llu kept=%u\n", hw.fenceWaits - hw.testLoadWaits,
			( unsigned long long )( hw.fenceWaitUs - hw.testLoadWaitUs ), hw.testLoadKept );
		hw.testLoadActive = false;
	}
	int loaded = 0, valid = 0;
	for( int i = 0; i < soundSystemLocal.samples.Num(); i++ )
	{
		const idSoundSample* sample = soundSystemLocal.samples[i];
		sndSampleView_t view;
		const char* reason = NULL;
		const bool hasView = sample->GetView( view, &reason );
		loaded += sample->IsLoaded() ? 1 : 0;
		valid += hasView ? 1 : 0;
		if( sample->IsLoaded() && !hasView )
		{
			idLib::Printf( "mixer view: %s: %s\n", sample->GetName(), reason );
		}
	}
	idLib::Printf( "mixer views: total=%d loaded=%d valid=%d loadedWithoutView=%d\n",
		soundSystemLocal.samples.Num(), loaded, valid, loaded - valid );
}
#endif

void idSoundHardware_Mixer::PrepareSettings( const float* values )
{
	// Copy masterdemo::CleanSettings' parameter mapping, including both HDR clean passes.
	float v[NUM_SETTINGS];
	memcpy( v, values, sizeof( v ) );
	const float oldHeadroom = hdrParms.headroomDb;
	SndHdr_DefaultParms( hdrParms );
	hdrParms.minTopDb = hdrParms.referenceDb + v[HDR_CEILING];
	hdrParms.headroomDb = -v[HDR_CEILING];
	hdrParms.releaseTime = v[HDR_RELEASE] * 0.001f;
	SndHdr_CleanParms( hdrParms );
	v[HDR_CEILING] = -hdrParms.headroomDb;
	hdrParms.minTopDb = hdrParms.referenceDb + v[HDR_CEILING];
	SndHdr_CleanParms( hdrParms );
	hdrOn = v[HDR_ON] != 0.0f;
	sndMasterParms_t p;
	SndMaster_DefaultParms( p );
	p.eqOn = v[EQ_ON] != 0.0f;
	p.compOn = v[COMP_ON] != 0.0f;
	p.lowHz = v[LOW_HZ];
	p.lowDb = v[LOW_DB];
	p.highHz = v[HIGH_HZ];
	p.highDb = v[HIGH_DB];
	p.compThresholdDb = v[HDR_CEILING] - v[COMP_UNDER];
	p.compRatio = v[COMP_RATIO];
	p.compAttackMs = v[COMP_ATTACK];
	p.compReleaseMs = v[COMP_RELEASE];
	p.makeupDb = v[MAKEUP];
	p.limitCeilingDb = v[LIMIT_CEILING];
	p.limitHoldMs = v[LIMIT_HOLD];
	p.limitReleaseMs = v[LIMIT_RELEASE];
	p.linkPower = 1;
	SndMaster_CleanParms( p );
	SndMaster_Prepare( masterCoefs, p );
	if( hdrParms.headroomDb != oldHeadroom )
	{
		hdrSerial++;
	}
}

idSoundHardware_Mixer::idSoundHardware_Mixer() : gate( 1 ), inBlock( 0 ), pulls( 0 ), maxPublishWaitUs( 0 )
{
	mixerMemory = NULL;
	freeHead = freeCount = 0;
	memset( freeSlots, 0, sizeof( freeSlots ) );
	generation = resetSerial = hdrSerial = 0;
	stopSequence = 0;
	memset( &hdrParms, 0, sizeof( hdrParms ) );
	memset( &masterCoefs, 0, sizeof( masterCoefs ) );
	memset( &lastStatus, 0, sizeof( lastStatus ) );
	reverbOwner = NULL;
	memset( roomMemory, 0, sizeof( roomMemory ) );
	memset( roomOut, 0, sizeof( roomOut ) );
	memset( roomConvolverZX, 0, sizeof( roomConvolverZX ) );
	memset( roomFoaWeight, 0, sizeof( roomFoaWeight ) );
	memset( &roomMerge, 0, sizeof( roomMerge ) );	//puncho - R3b3: zero as the file-scope record it replaces started
	roomCapacity = roomCount = usableSlots = 0;
	prevOwnZone = -1;
	roomZoneFailed = NULL;
	roomWarned = roomBootstrap = false;
	roomPrepared = true;
	memset( roomWorkUs, 0, sizeof( roomWorkUs ) );
	memset( roomLoadUs, 0, sizeof( roomLoadUs ) );
	roomWorkCount = roomLoadCount = 0;
	for( int i = 0; i < 64; i++ )
	{
		roomBlockUs[i].store( 0, std::memory_order_relaxed );
	}
	roomBlockCount.store( 0, std::memory_order_relaxed );
	roomTakeUs = 0;
	memset( roomReserve, 0, sizeof( roomReserve ) );
	roomAllocUs = roomAttachUs = roomTakeThreadUs = roomReserveUs = roomUnreservedTakes = 0;
	roomPeakBytes = 0;
	roomReservedCount = 0;
	roomTakeThreadValid = false;
	roomLockFailures = 0;
	roomReserveBlockBytes = 0;
	clockBaseUs = clockBaseTicks = 0;
	reverbMapSerial = 0;
	reverbTickUs = 0;
	reverbMaxTickUs = 0;
	reverbRefusedSeen = 0;
	reverbRefusedSerial = ~0u;
	vuMeterRMS = vuMeterPeak = NULL;
	lastResetTime = streamChannels = 0;
#if !defined( MX_NO_XAUDIO2 )
	endpointNotifyPending = false;
	endpointNotifyTime = 0;
#endif
	memset( blockTimes, 0, sizeof( blockTimes ) );
	blockTimeIndex = lateBlocks = 0;
	lastSequence = 0;
	fences = fenceWaits = stalls = 0;
	maxFenceWaitUs = fenceWaitUs = 0;
	memset( settingValues, 0, sizeof( settingValues ) );
	hdrOn = meters = false;
	firstMeterSequence = 0;
	memset( meterPeakTimes, 0, sizeof( meterPeakTimes ) );
	memset( hudRms, 0, sizeof( hudRms ) );
	memset( hudPeak, 0, sizeof( hudPeak ) );
	memset( hudPeakHold, 0, sizeof( hudPeakHold ) );
	memset( hudPeakHoldTimes, 0, sizeof( hudPeakHoldTimes ) );
	memset( hudChannelNames, 0, sizeof( hudChannelNames ) );
	hudLastMeterMs = 0;
	hudMetersValid = false;
	lastMasterGain = -1.0f;
	hudLatencyFrames = 0;
	hudLatencyMs = -1000;
	hudGlitchTotal = 0;
	hudGlitchMs = -1000;
	specSetup = NULL;
	specArena = NULL;
	memset( specHann, 0, sizeof( specHann ) );
	memset( specBandEdges, 0, sizeof( specBandEdges ) );
	for( int i = 0; i < SPEC_RING_SIZE; i++ )
	{
		specRingL[i].store( 0.0f, std::memory_order_relaxed );
		specRingR[i].store( 0.0f, std::memory_order_relaxed );
	}
	specTapEnabled.store( 0, std::memory_order_relaxed );
	specWritePos.store( 0, std::memory_order_relaxed );
	specEnablePos = 0;
	specLastReadPos = 0;
	for( int i = 0; i < SPEC_NUM_BANDS; i++ )
	{
		specBandDb[i] = -99.0f;
		specBandPeakDb[i] = -99.0f;
		specBandPeakTimes[i] = 0;
	}
	specValid = false;
	recordRing = NULL;
	recordFile = NULL;
	recordActive.store( 0, std::memory_order_relaxed );
	recordWritePos.store( 0, std::memory_order_relaxed );
	recordReadPos.store( 0, std::memory_order_relaxed );
	recordDroppedBlocks.store( 0, std::memory_order_relaxed );
	recordFramesWritten = 0;
	memset( recordLeftWeights, 0, sizeof( recordLeftWeights ) );
	memset( recordRightWeights, 0, sizeof( recordRightWeights ) );
	recordRecentPeak = 0.0f;
	recordApplyMasterGain = true;
	recordWriteFailed = false;
	recordRelPath[0] = '\0';
	recordLastSavedPath[0] = '\0';
	lastPerfPrintTime = showMixer = 0;
	publishUs = 0;
	reportedMaxPublishWaitUs = 0;
#ifndef ID_RETAIL
	testLoadKept = testLoadWaits = 0;
	testLoadWaitUs = 0;
	testLoadActive = false;
	testStallMS = 0;
	testHold = false;
	testZeroUntilUs.store( 0 );
	testHoldMS.store( 0 );
	testHoldStartUs.store( 0 );
	testHoldEndUs.store( 0 );
#endif
#if defined( _DEBUG )
	insideSampleFree = false;
#endif
}

idSoundHardware_Mixer::~idSoundHardware_Mixer()
{
	StopAudioRecord();
	FreeSpectrum();
	if( roomZoneFailed != NULL )
	{
		Mem_Free( roomZoneFailed );
		roomZoneFailed = NULL;
	}
}

void idSoundHardware_Mixer::Init()
{
	assert( idLib::IsMainThread() );
	assert( gate.load( std::memory_order_seq_cst ) != 0 );
#if !defined( MX_NO_XAUDIO2 )
	endpointNotifyPending = false;
	endpointNotifyTime = 0;
#endif
	maxPublishWaitUs.store( 0, std::memory_order_relaxed ); //puncho - DR-318: a new reporting interval.
	reportedMaxPublishWaitUs = 0;
	cmdSystem->AddCommand( "listDevices", SoundSink_t::ListDevices, 0, "Lists the connected sound devices", NULL );
	cmdSystem->AddCommand( "s_recordAudio", RecordAudio_f, CMD_FL_SOUND, "Record mixed stereo WAV to debug/audio/: [start [tag] [raw] | stop | status] (raw: without the volume of s_volume_dB; no args toggles)" );
#ifndef ID_RETAIL
	cmdSystem->AddCommand( "s_mixTestStall", TestStall_f, CMD_FL_SOUND, "Temporarily zero or hold the mixer pull" );
	cmdSystem->AddCommand( "s_mixTestPurge", TestPurge_f, CMD_FL_SOUND, "Free and reload a named sound sample" );
	cmdSystem->AddCommand( "s_mixTestViews", TestViews_f, CMD_FL_SOUND, "Report views, or mark/report a load with beginLoad/endLoad" );
	testStallMS = 0;
	testHold = false;
	testZeroUntilUs.store( 0 );
	testHoldMS.store( 0 );
#endif
	Sys_Microseconds();	// initialise the clock divisor before XAudio2 can pull
	//puncho - R3a3 (R-R3-77, AXR3a3S-5): P -1, no track, no cache and no lastLiveP after a restart, failed ones too
	prevOwnZone = -1;
	//puncho - R3b3 round 3 (AXR3b3S2-4): and no merge, so the new epoch's first fence passes no old want
	memset( &roomMerge, 0, sizeof( roomMerge ) );
	if( reverbOwner != NULL )
	{
		reverbOwner->ResetRooms();
	}
	if( !sink.Open( this ) )
	{
		Shutdown();
		return;
	}
	idSoundVoice::InitSurround( sink.OutputChannels(), sink.ChannelMask() );
	const size_t mixerBytes = idSoundMixer::MemoryBytes();
	mixerMemory = Mem_Alloc16( Mixer_RoomBacking( mixerBytes ), TAG_AUDIO );
	if( mixerMemory == NULL || !mixer.Init( Mixer_RoomArena( mixerMemory ) ) )
	{
		idLib::Warning( "sound mixer: could not allocate or initialise the mixer" );
		Shutdown();
		return;
	}
	LockRoomBlock( mixerMemory, mixerBytes );
	//puncho - C4-R: Init runs behind the shut/wait gate, before a new sequence domain.
	//puncho - R2c (R-R2-36): the pool's Init once, detached; a restart keeps the map's targets and failure bits, and
	// later updates attach the slots again, the own room first when a bake is current
	reverbMix.Init();
	reverbMix.ReclaimAll();
	memset( roomOut, 0, sizeof( roomOut ) );
	memset( roomConvolverZX, 0, sizeof( roomConvolverZX ) );
	memset( roomFoaWeight, 0, sizeof( roomFoaWeight ) );
	roomBootstrap =roomPrepared && roomCapacity > 0 && reverbOwner != NULL && reverbOwner->acoustics != NULL;
	//puncho - R2c r4 (DR-526): the memory a restart takes again is the reserve, made here; the takes allocate nothing
	ReserveRooms();
#if defined( MIXER_THREAD_CLOCK )
	clockBaseUs = Sys_Microseconds();
	clockBaseTicks = __rdtsc();
#endif
	link.Init();
	mixRecordMeterSequence = 0;	//puncho - DL4 r3 (AXDL4R-8): the new link's sequences start again
	freeHead = 0;
	freeCount = SND_MIX_MAX_VOICES;
	for( int i = 0; i < SND_MIX_MAX_VOICES; i++ )
	{
		freeSlots[i] = i;
		voices[i].slot = i;
		memset( &voices[i].command, 0, sizeof( voices[i].command ) );
		memset( &voices[i].leadinView, 0, sizeof( voices[i].leadinView ) );
		memset( &voices[i].loopView, 0, sizeof( voices[i].loopView ) );
		voices[i].started = voices[i].noMeter = false;
		voices[i].ClearRoom();	//puncho - R3b3 round 2 (AXR3b3S-3): a device reset keeps no room command
		//puncho - DL8b1 (AXDL7R-4): a new link's sequences start again, so no kept life, reclaimed generation, life's first
		// publication or reservation survives it (an acknowledged old stop at sequence 4 reopened at the new 3)
		memset( voices[i].kept, 0, sizeof( voices[i].kept ) );
		voices[i].reclaimed = 0;
		voices[i].startSequence = 0;
		voices[i].reserved = 0;
	}
	stopSequence = 0;
	vuMeterRMS = console->CreateGraph( sink.OutputChannels() );
	vuMeterPeak = console->CreateGraph( sink.OutputChannels() );
	vuMeterRMS->Enable( false );
	vuMeterPeak->Enable( false );
	vuMeterPeak->SetFillMode( idDebugGraph::GRAPH_LINE );
	vuMeterPeak->SetBackgroundColor( idVec4( 0.0f, 0.0f, 0.0f, 0.0f ) );
	vuMeterRMS->AddGridLine( 0.500f, idVec4( 0.5f, 0.5f, 0.5f, 1.0f ) );
	vuMeterRMS->AddGridLine( 0.250f, idVec4( 0.5f, 0.5f, 0.5f, 1.0f ) );
	vuMeterRMS->AddGridLine( 0.125f, idVec4( 0.5f, 0.5f, 0.5f, 1.0f ) );
	const char* channelNames[] = { "L", "R", "C", "S", "Lb", "Rb", "Lf", "Rf", "Cb", "Ls", "Rs" };
	memset( hudChannelNames, 0, sizeof( hudChannelNames ) );
	int named = 0;
	for( int ci = 0; ci < ( int )( sizeof( channelNames ) / sizeof( channelNames[0] ) ) && named < sink.OutputChannels(); ci++ )
	{
		if( ( sink.ChannelMask() & BIT( ci ) ) != 0 )
		{
			vuMeterRMS->SetLabel( named, channelNames[ci] );
			idStr::Copynz( hudChannelNames[named], channelNames[ci], sizeof( hudChannelNames[named] ) );
			named++;
		}
	}
	for( ; named < sink.OutputChannels() && named < SND_MIX_MAX_OUT; named++ )
	{
		idStr::snPrintf( hudChannelNames[named], sizeof( hudChannelNames[named] ), "C%d", named );
	}
	// Precompute ITU-R BS.775 stereo folddown weights for WAV capture
	memset( recordLeftWeights, 0, sizeof( recordLeftWeights ) );
	memset( recordRightWeights, 0, sizeof( recordRightWeights ) );
	const int outCh = Min( sink.OutputChannels(), SND_MIX_MAX_OUT );
	if( outCh == 1 )
	{
		recordLeftWeights[0] = 1.0f;
		recordRightWeights[0] = 1.0f;
	}
	else if( outCh == 2 )
	{
		recordLeftWeights[0] = 1.0f;
		recordRightWeights[1] = 1.0f;
	}
	else
	{
		// Bit indices match WAVEFORMATEXTENSIBLE speaker positions (FL, FR, FC, LFE, BL, BR, FLC, FRC, BC, SL, SR)
		static const float kL[11] = { 1.0f, 0.0f, 0.70710678f, 0.5f, 0.70710678f, 0.0f, 0.85f, 0.25f, 0.5f, 0.70710678f, 0.0f };
		static const float kR[11] = { 0.0f, 1.0f, 0.70710678f, 0.5f, 0.0f, 0.70710678f, 0.25f, 0.85f, 0.5f, 0.0f, 0.70710678f };
		int chIdx = 0;
		for( int bit = 0; bit < 11 && chIdx < outCh; bit++ )
		{
			if( ( sink.ChannelMask() & BIT( bit ) ) != 0 )
			{
				recordLeftWeights[chIdx] = kL[bit];
				recordRightWeights[chIdx] = kR[bit];
				chIdx++;
			}
		}
		if( chIdx == 0 && outCh >= 2 )
		{
			recordLeftWeights[0] = 1.0f;
			recordRightWeights[1] = 1.0f;
		}
		else
		{
			// Normalize multi-channel fold-down weights so full-scale surround mixes cannot clip stereo output
			float sumL = 0.0f, sumR = 0.0f;
			for( int c = 0; c < outCh; c++ )
			{
				sumL += recordLeftWeights[c];
				sumR += recordRightWeights[c];
			}
			const float maxSum = Max( sumL, sumR );
			if( maxSum > 1.0f )
			{
				const float inv = 1.0f / maxSum;
				for( int c = 0; c < outCh; c++ )
				{
					recordLeftWeights[c] *= inv;
					recordRightWeights[c] *= inv;
				}
			}
		}
	}
	specTapEnabled.store( 0, std::memory_order_relaxed );
	specWritePos.store( 0, std::memory_order_relaxed );
	specEnablePos = 0;
	specLastReadPos = 0;
	specValid = false;
	lastMasterGain = -1.0f;
	hudLatencyFrames = 0;
	hudLatencyMs = -1000;
	hudGlitchTotal = 0;
	hudGlitchMs = -1000;

	for( int i = 0; i < NUM_SETTINGS; i++ )
	{
		settingValues[i] = mixerSettings[i].GetFloat();
	}
	PrepareSettings( settingValues );
	meters = false;
	firstMeterSequence = 0;
	memset( meterPeakTimes, 0, sizeof( meterPeakTimes ) );
	memset( hudRms, 0, sizeof( hudRms ) );
	memset( hudPeak, 0, sizeof( hudPeak ) );
	memset( hudPeakHold, 0, sizeof( hudPeakHold ) );
	memset( hudPeakHoldTimes, 0, sizeof( hudPeakHoldTimes ) );
	hudLastMeterMs = 0;
	hudMetersValid = false;
	resetSerial++;
	streamChannels = sink.OutputChannels();
	mixerOutputEnergy.store( 0u, std::memory_order_release );	//puncho - DL8b2 (carried row 35): the new stream's, none yet
#ifndef ID_RETAIL
	mixerTestSpare.slot = -1;	//puncho - DL8b2 (AXDL5AR-4): the voices above start again; a test voice in play is gone
	mixerTestSpare.askedMs = 0;
#endif
	memset( &lastStatus, 0, sizeof( lastStatus ) );
	memset( blockTimes, 0, sizeof( blockTimes ) );
	blockTimeIndex = lateBlocks = 0;
	lastSequence = 0;
	// The first frame of this link is empty even when an owner survived Shutdown.
	if( reverbOwner != NULL )
	{
		AcquireReverbCarrier();
		reverbOwner->OnCarrierReacquired();
	}
	PublishFrame( false ); // ReclaimAll permits this one empty restart frame.
	gate.store( 0, std::memory_order_seq_cst );	// last: every object a pull may read is ready
}

void idSoundHardware_Mixer::ShutAndWait()
{
	gate.store( 1, std::memory_order_seq_cst );
	while( inBlock.load( std::memory_order_seq_cst ) != 0 )
	{
		Sys_Sleep( 1 );
	}
}

void idSoundHardware_Mixer::Shutdown()
{
	//puncho - DL6 r2 (AXDL6-4, R-DL-11): a restart's or a shutdown's declick on the still-open sink, before the gate
	// closes it. Gate 2 asks the next pull to play the mixer's declick of its last block's output (its dry and wet
	// returns; zeros unless the energy law played into it) in place of a Block, once (the pull moves the gate to 3), and
	// every later pull zeros; the gate closes once two more pulls have followed that one, or after 100 ms where the
	// sink stopped pulling. Restart's Mute publishes nothing, so the last block is the old stream's as it played
	//puncho - DL6 r3 (AXDL6R-4): the wait counts from the request's own claim, not from pulls read before the request
	// (three healthy pulls there closed the sink with no declick): the claiming pull, then the two that acknowledge its
	// buffer's submission and drain (snd_mixer.h's SND_MIX_GATE_*); the limit runs from the request, for a lost sink
	//puncho - DL8b2 (carried row 35): against build 129 (before DL6), every restart and quit on an open sink waited for
	// this request, about three pulls (30 ms) or 100 ms, under either law: a stock stream played zeros meanwhile, its
	// already-queued audio played on and the restart came later. Now only a stream the energy law may still play into
	// asks (mixerPublishedEnergy, mixerOutputEnergy): a stock one goes straight to ShutAndWait, as build 129 did.
	// AXDL6R2-1: the request's submission and drain are the sink's witness of its own claimed buffer (ResetClosing before
	// the request, idSoundMixer::GateSink), never later pulls; a refused submission ends the wait (no fade reached the
	// device) and says so; the 100 ms limit stays for a sink that stopped pulling
	const bool energyMayPlay = mixerPublishedEnergy || mixerOutputEnergy.load( std::memory_order_acquire ) != 0;
	const bool openStream = sink.IsOpen() && gate.load( std::memory_order_seq_cst ) == 0;
	if( openStream && energyMayPlay )
	{
		sink.ResetClosing();
		gate.store( SND_MIX_GATE_ASKED, std::memory_order_seq_cst );
		const uint64 askedUs = Sys_Microseconds();	// after the request, so a preemption before it shortens nothing
		unsigned int closing = SND_MIX_GATE_ASKED;
		for( ;; )
		{
			closing = idSoundMixer::GateSink( gate.load( std::memory_order_seq_cst ), sink.Closing() );
			if( idSoundMixer::GateWaitDone( closing, Sys_Microseconds() - askedUs ) )
			{
				break;
			}
			Sys_Sleep( 1 );
		}
		if( closing == SND_MIX_GATE_REFUSED )
		{
			idLib::Warning( "sound mixer: the device refused the closing fade's buffer; the stream closed without its declick" );
		}
		if( s_debugHardware.GetBool() )
		{
			idLib::Printf( "mixer close: the energy law may play into the stream: its declick %s, %llu us after the request\n",
						   closing == SND_MIX_GATE_DRAINED ? "played out (OnBufferEnd) or nothing to fade" : closing == SND_MIX_GATE_REFUSED ?
						   "refused" : "not witnessed (the 100 ms limit)", ( unsigned long long )( Sys_Microseconds() - askedUs ) );
		}
	}
	else if( openStream && s_debugHardware.GetBool() )
	{
		idLib::Printf( "mixer close: a stock stream: closed at once, no request (as build 129)\n" );
	}
	ShutAndWait();
	//puncho - C4-R: no callback can retain either instance beyond this point.
	//puncho - R2c (R-R2-36): every slot FREE, then each attached block detached and freed before the class goes
	reverbMix.ReclaimAll();
	memset( roomOut, 0, sizeof( roomOut ) );
	memset( roomConvolverZX, 0, sizeof( roomConvolverZX ) );
	memset( roomFoaWeight, 0, sizeof( roomFoaWeight ) );
	for( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
	{
		if( roomMemory[i] != NULL )
		{
			//puncho - R2c r5 (DR-528): its size taken before Detach clears the capacity; unlocked, then freed
			const size_t blockBytes = idSoundReverbMix::ArenaBytes( reverbMix.Capacity( i ) );
			//puncho - R2c r6 (DR-529): the slot holds the block's arena
			verify( reverbMix.Detach( i ) == Mixer_RoomArena( roomMemory[i] ) );
			FreeRoomBlock( roomMemory[i], blockBytes );
			roomMemory[i] = NULL;
		}
	}
	FreeRoomReserve();	//puncho - R2c r4 (DR-526): the blocks no take attached
	reverbMix.Shutdown();
	usableSlots = 0;
	reverbTickUs = 0;
#ifndef ID_RETAIL
	if( testHoldStartUs.load() != 0 )
	{
		idLib::Printf( "mixer hold: pullStartUs=%llu pullEndUs=%llu shutdownJoinedUs=%llu\n",
			testHoldStartUs.load(), testHoldEndUs.load(), ( unsigned long long )Sys_Microseconds() );
		testHoldStartUs.store( 0 );
	}
#endif
	// Destroy any cinematic audio streams before sink.Close() releases the output backend
	CinematicAudio_Mixer_ShutdownAll();
	sink.Close();
#if !defined( MX_NO_XAUDIO2 )
	endpointNotifyPending = false;
	endpointNotifyTime = 0;
#endif
	lastMasterGain = -1.0f;
	hudLatencyFrames = 0;
	hudLatencyMs = -1000;
	hudGlitchTotal = 0;
	hudGlitchMs = -1000;
	StopAudioRecord();
	FreeSpectrum();
	// roomZoneFailed is the map's, not the device's: a restart in the map goes on reading it ( EndReverbMap frees it )
	mixer.Shutdown();
	if( mixerMemory != NULL )
	{
		FreeRoomBlock( mixerMemory, idSoundMixer::MemoryBytes() );
		mixerMemory = NULL;
	}
	if( vuMeterRMS != NULL )
	{
		console->DestroyGraph( vuMeterRMS );
		vuMeterRMS = NULL;
	}
	if( vuMeterPeak != NULL )
	{
		console->DestroyGraph( vuMeterPeak );
		vuMeterPeak = NULL;
	}
	// CO-12: slots and their free list survive the samples freed after this call.
}

//puncho start - DL5a (R-DL-9, AXDLS4-1; WP-DL section 8): the non-retail PublishFrame observer DL6 and DL7 take. Each
// publication's slot-patched frame is copied while it is owned and stamped with the sequence Publish returned, then
// handed to the observer on the main thread after Publish. One observer at a time; NULL clears it. The copy is this
// static frame: nothing is allocated, and no publication copies anything while none is set
static_assert( SND_ROOMPUB_SLOT_NONE == SND_VOICE_SLOT_NONE, "DL5a: snd_roomsend.h's routing names no slot as the command does" );
#ifndef ID_RETAIL
typedef void ( *sndMixFrameObserver_t )( void* ctx, const sndMixFrame_t& frame );
static sndMixFrameObserver_t	mixerFrameObserver;
static void*					mixerFrameObserverCtx;
static sndMixFrame_t			mixerObservedFrame;

void Mixer_SetFrameObserver( const sndMixFrameObserver_t observer, void* const ctx )
{
	mixerFrameObserver = observer;
	mixerFrameObserverCtx = ctx;
}
#endif
//puncho end

//puncho start - DL5a r2 (AXDL5A-4): each voice slot's own send as the last publication routed it, ordinary and fence
// alike (SndRoomOwnPub_Write, main thread), which a channel's next estimate reads for the voice it holds before it
// seeds a doorway's carry: a skip's stamp 0, a stale stamp, a command not playing (a failed Start) or no own slot after
// the tick route none. Every publication writes all 128 records; nothing is allocated
static sndRoomOwnPub_t		mixerRoomOwnPub[SND_MIX_MAX_VOICES];
static const idSoundVoice*	mixerRoomOwnVoices;

bool Mixer_RoomWindowPublished( const idSoundVoice* voice, const int zone, const unsigned int epoch, const unsigned int serial,
								unsigned int& generation )
{
	generation = 0;
	if( voice == NULL || mixerRoomOwnVoices == NULL )
	{
		return false;
	}
	const uintptr_t at = ( uintptr_t )voice;
	const uintptr_t base = ( uintptr_t )mixerRoomOwnVoices;
	if( at < base || at >= base + sizeof( idSoundVoice ) * SND_MIX_MAX_VOICES || ( at - base ) % sizeof( idSoundVoice ) != 0 )
	{
		return false;
	}
	const sndRoomOwnPub_t& p = mixerRoomOwnPub[( at - base ) / sizeof( idSoundVoice )];
	generation = p.generation;
	return SndRoomOwnPub_Matches( p, zone, epoch, serial );
}
//puncho end

#ifndef ID_RETAIL
//puncho start - DL5a r2 (AXDL5A-7; A-DL-8): the run's callback timing for DL8, not retail. Each publication counts the
// commands it plays: at 127 or more (every slot but the insertion spare) whether a slot is still free, and whether every
// stop published before it was consumed (the spare fenced: a start on it meets no unconsumed stop); nothing is allocated
//puncho - DL5a r3 (AXDL5AR-3): the run is the callback's own (mixerTimingRun, written by PullBlock alone). At each block's
// end PullBlock applies a reset the main thread asked for (mixerTimingAsked, a count), counts the block whole (its 0.5 ms
// bin, the last holding 31.5 ms and over, strictly over 10,000 us, the max, the block), then publishes the run as one
// snapshot under mixerTimingSequence, odd while it writes (relaxed atomics between a release fence and a release store).
// s_mixerTiming takes a snapshot only when the sequence was even and unchanged across its copy, so a print never mixes
// two blocks or a reset; one asked and not yet applied prints as pending. The span timed is BeginBlock to the callback's
// end: the mix, the status, EndBlock (the stock status's blockUs stays BeginBlock and the mix)
static const int MIXER_TIMING_BINS = 64;
static const unsigned int MIXER_TIMING_BIN_US = 500;
static const int MIXER_TIMING_OVER = MIXER_TIMING_BINS;			// the snapshot's words: the bins, then these four
static const int MIXER_TIMING_MAX = MIXER_TIMING_BINS + 1;
static const int MIXER_TIMING_BLOCKS = MIXER_TIMING_BINS + 2;
static const int MIXER_TIMING_RUN = MIXER_TIMING_BINS + 3;		// the reset count the run began at
static const int MIXER_TIMING_WORDS = MIXER_TIMING_BINS + 4;
static unsigned int					mixerTimingRun[MIXER_TIMING_WORDS];			// the callback's
static std::atomic< unsigned int >	mixerTimingAsked;							// resets asked (main thread)
static std::atomic< unsigned int >	mixerTimingSequence;						// odd while the callback writes
static std::atomic< unsigned int >	mixerTimingSnapshot[MIXER_TIMING_WORDS];
static unsigned int		mixerSparePublications, mixerSpareWinners, mixerSpareFree, mixerSpareFenced;	// main thread
//puncho start - DL8b2 (carried row 21, DR-590 (3), DR-591): the sound update's time, main thread, each Render's once: from
// the playing world's update start (its smoothLastUpdateUs, taken as its Update begins) to the end of the hardware's
// PublishFrame, so the world's emitters, admission and channel updates and the hardware's room tick and publication.
// A hardware Update with no world update since the last one (StopAllSounds', no playing world) is not one. 100 us bins,
// the last holding 6.3 ms and over; reset with the block timing (s_mixerTiming reset)
static const int			MIXER_UPDATE_BINS = 64;
static const unsigned int	MIXER_UPDATE_BIN_US = 100;
static unsigned int			mixerUpdateBins[MIXER_UPDATE_BINS];
static unsigned int			mixerUpdateCount, mixerUpdateMaxUs;
static unsigned long long	mixerUpdateSumUs;
static uint64				mixerUpdateEndUs;	// the last hardware Update's measured end, all Updates
//puncho end
//puncho - DL8b2 (AXDL5AR-4, carried row 15): the spare's test voice's command (its state with the file's other statics)
CONSOLE_COMMAND( s_mixTestSpare, "plays a silent test voice in the spare slot beside 127 playing ones; arg: milliseconds (500)", NULL )
{
	const int ms = ( args.Argc() >= 2 ) ? atoi( args.Argv( 1 ) ) : 500;
	mixerTestSpare.askedMs = Max( 1, ms );
	mixerTestSpare.armedMs = Sys_Milliseconds();
	common->Printf( "s_mixTestSpare: armed for %d ms; it starts at the first update with one slot free and 127 playing\n",
					mixerTestSpare.askedMs );
}
//puncho end

// the callback, at its block's end
static void MixerTiming_Block( const unsigned int elapsedUs )
{
	unsigned int* const w = mixerTimingRun;
	const unsigned int asked = mixerTimingAsked.load( std::memory_order_acquire );
	if( w[MIXER_TIMING_RUN] != asked )
	{
		memset( w, 0, sizeof( mixerTimingRun ) );
		w[MIXER_TIMING_RUN] = asked;
	}
	w[Min( elapsedUs / MIXER_TIMING_BIN_US, ( unsigned int )( MIXER_TIMING_BINS - 1 ) )]++;
	w[MIXER_TIMING_OVER] += ( elapsedUs > 10000 ) ? 1u : 0u;
	w[MIXER_TIMING_MAX] = Max( w[MIXER_TIMING_MAX], elapsedUs );
	w[MIXER_TIMING_BLOCKS]++;
	const unsigned int sequence = mixerTimingSequence.load( std::memory_order_relaxed );
	mixerTimingSequence.store( sequence + 1, std::memory_order_relaxed );
	std::atomic_thread_fence( std::memory_order_release );
	for( int k = 0; k < MIXER_TIMING_WORDS; k++ )
	{
		mixerTimingSnapshot[k].store( w[k], std::memory_order_relaxed );
	}
	mixerTimingSequence.store( sequence + 2, std::memory_order_release );
}

// the main thread: one whole snapshot; false when the callback was writing at every try
static bool MixerTiming_Read( unsigned int out[MIXER_TIMING_WORDS] )
{
	for( int tries = 0; tries < 1000; tries++ )
	{
		const unsigned int sequence = mixerTimingSequence.load( std::memory_order_acquire );
		if( ( sequence & 1u ) != 0 )
		{
			continue;
		}
		for( int k = 0; k < MIXER_TIMING_WORDS; k++ )
		{
			out[k] = mixerTimingSnapshot[k].load( std::memory_order_relaxed );
		}
		std::atomic_thread_fence( std::memory_order_acquire );
		if( mixerTimingSequence.load( std::memory_order_relaxed ) == sequence )
		{
			return true;
		}
	}
	return false;
}

CONSOLE_COMMAND( s_mixerTiming, "prints the run's mixer block times (500 us bins, > 10 ms) and the spare at 127 winners; reset starts a run", NULL )
{
	if( args.Argc() == 2 && idStr::Icmp( args.Argv( 1 ), "reset" ) == 0 )
	{
		mixerTimingAsked.fetch_add( 1, std::memory_order_release );
		mixerSparePublications = mixerSpareWinners = mixerSpareFree = mixerSpareFenced = 0;
		memset( mixerUpdateBins, 0, sizeof( mixerUpdateBins ) );	//puncho - DL8b2 (carried row 21): the update timer too
		mixerUpdateCount = mixerUpdateMaxUs = 0;
		mixerUpdateSumUs = 0;
		memset( &sndPlaceCost, 0, sizeof( sndPlaceCost ) );	//puncho - NPB: (DR-808 3) the update's parts too
		common->Printf( "s_mixerTiming: a new run, from the callback's next block\n" );
		return;
	}
	unsigned int w[MIXER_TIMING_WORDS];
	if( !MixerTiming_Read( w ) )
	{
		common->Printf( "s_mixerTiming: the callback was writing at every try; ask again\n" );
		return;
	}
	const unsigned int asked = mixerTimingAsked.load( std::memory_order_acquire );
	const bool pending = ( w[MIXER_TIMING_RUN] != asked );
	if( pending )
	{
		memset( w, 0, sizeof( w ) );	// the run asked for has no block yet
	}
	unsigned int binned = 0;
	idStr bins;
	for( int b = 0; b < MIXER_TIMING_BINS; b++ )
	{
		binned += w[b];
		if( w[b] != 0 )
		{
			bins += va( " [%u us] %u", ( unsigned int )b * MIXER_TIMING_BIN_US, w[b] );
		}
	}
	common->Printf( "s_mixerTiming: %u blocks (%u binned), max %u us, %u over 10000 us, each BeginBlock to the callback's end; run %u%s; "
					"bins from:%s\n", w[MIXER_TIMING_BLOCKS], binned, w[MIXER_TIMING_MAX], w[MIXER_TIMING_OVER], asked,
					pending ? " (reset pending: no block since)" : "", bins.c_str() );
	common->Printf( "s_mixerTiming: %u publications, %u at 127 winners or more, %u of them with a free slot, %u fenced\n",
					mixerSparePublications, mixerSpareWinners, mixerSpareFree, mixerSpareFenced );
	//puncho - DL8b2 (carried row 21): the sound update's run, the same reset (check_dl.py's "update")
	unsigned int updateBinned = 0;
	idStr updateBins;
	for( int b = 0; b < MIXER_UPDATE_BINS; b++ )
	{
		updateBinned += mixerUpdateBins[b];
		if( mixerUpdateBins[b] != 0 )
		{
			updateBins += va( " [%u us] %u", ( unsigned int )b * MIXER_UPDATE_BIN_US, mixerUpdateBins[b] );
		}
	}
	common->Printf( "s_mixerTiming: sound update: %u updates (%u binned), mean %u us, max %u us, each the world's update start to "
					"the publication; bins from:%s\n", mixerUpdateCount, updateBinned,
					mixerUpdateCount != 0 ? ( unsigned int )( mixerUpdateSumUs / mixerUpdateCount ) : 0u, mixerUpdateMaxUs,
					updateBins.c_str() );
	//puncho start - NPB: (DR-808 3) the sound update's parts, each its sum over the run's updates in us an update (and its calls),
	// then the place work's counts (check: body = reverb + begin + refresh + the emitters; tick holds prepare, prepare flood and rooms)
	const double usPerTick = 1000000.0 / Sys_ClockTicksPerSecond();
	const double perUpdate = ( mixerUpdateCount != 0 ) ? usPerTick / ( double )mixerUpdateCount : 0.0;
	static const char* const costNames[SND_COST_PARTS] = { "body", "reverb", "listener", "weights", "begin", "refresh", "relabel", "tick",
															 "prepare", "flood", "rooms", "publish", "resolve", "walls", "legs", "straight", "pick" };	//puncho - NPC: C's parts
	idStr costs;
	for( int p = 0; p < SND_COST_PARTS; p++ )
	{
		costs += va( " %s %.2f (%u)", costNames[p], sndPlaceCost.ticks[p] * perUpdate, sndPlaceCost.calls[p] );
	}
	common->Printf( "s_mixerTiming: parts, us an update:%s; relabels new %u stamp %u epoch %u moved %u; traced voiced %u silent %u; rooms tracked %u\n",
					costs.c_str(), sndPlaceCost.counts[SND_COUNT_NEW], sndPlaceCost.counts[SND_COUNT_STAMP], sndPlaceCost.counts[SND_COUNT_EPOCH],
					sndPlaceCost.counts[SND_COUNT_MOVED], sndPlaceCost.counts[SND_COUNT_VOICED], sndPlaceCost.counts[SND_COUNT_SILENT],
					sndPlaceCost.counts[SND_COUNT_ROOMS] );
	//puncho end
}
//puncho end
#endif

void idSoundHardware_Mixer::PublishFrame( bool tickRoom )
{
	// FenceSamples can publish without Update. Its frame needs its own room tick too.
	if( tickRoom )	//puncho - R2c (R-R2-33): whatever is attached
	{
		lastStatus = link.ReadStatus();
		TickReverb( false );	//puncho: R1b2: the fence publish loads no partition
	}
	sndMixFrame_t& frame = link.WriteFrame();
	frame.sequence = 0;	// Publish supplies the sequence.
	frame.resetSerial = resetSerial;
	frame.hdrSerial = hdrSerial;
	int mask;
	idSoundVoice::GetSurroundLayout( frame.numOut, mask );
	const int lfe = idSoundVoice::GetSurroundLfe();
	frame.lfeOut = frame.numOut > 1 && lfe >= 0 && lfe < frame.numOut ? lfe : -1;
	frame.wetOut[0] = frame.lfeOut == 0 ? 1 : 0;
	frame.wetOut[1] = frame.wetOut[0];
	for( int i = frame.wetOut[0] + 1; i < frame.numOut; i++ )
	{
		if( i != frame.lfeOut )
		{
			frame.wetOut[1] = i;
			break;
		}
	}
	frame.hdrOn = hdrOn;
	frame.meters = meters;
	frame.reserved[0] = frame.reserved[1] = 0;
	frame.hdr = hdrParms;
	frame.master = masterCoefs;
	//puncho - R2c (R-R2-35): the pool's entries whole, at their indices, live or not; the bus decoded for the stream.
	//puncho - R2d3 (R-R2-40): the frame has no legacy entries left to clear
	memcpy( frame.rooms, roomOut, sizeof( frame.rooms ) );
	frame.roomDecode = streamChannels == 1 ? SND_MIX_DECODE_MONO : SND_MIX_DECODE_STEREO;
	memset( frame.roomReserved, 0, sizeof( frame.roomReserved ) );
	memset( &frame.foa, 0, sizeof( frame.foa ) );
	memcpy( frame.foa.convolverZX, roomConvolverZX, sizeof( frame.foa.convolverZX ) );
	memcpy( frame.foa.foaWeight, roomFoaWeight, sizeof( frame.foa.foaWeight ) );
	{
		const idSoundWorldLocal* foaWorld = ( reverbOwner != NULL && reverbOwner->world != NULL ) ?
			reverbOwner->world : soundSystemLocal.currentSoundWorld;
		if( foaWorld != NULL )
		{
			for( int r = 0; r < 3; r++ )
			{
				for( int c = 0; c < 3; c++ )
				{
					frame.foa.axis[r][c] = foaWorld->listener.axis[r][c];
				}
			}
		}
		else
		{
			frame.foa.axis[0][0] = frame.foa.axis[1][1] = frame.foa.axis[2][2] = 1.0f;
		}
		frame.foa.headphones = ( frame.numOut == 2 && frame.roomDecode == SND_MIX_DECODE_STEREO && s_roomHeadphones.GetBool() && mixer.HeadphonesReady() ) ? 1 : 0;
		// F3-03: in non-headphone matrix decode with no baked BAK_ZONE_FOA, twin Z/X convolvers add no directional info
		// (and can create yaw-dependent comb on stored rooms); skip twin work cleanly.
		if( !frame.foa.headphones && !roomHasZoneFoa )
		{
			memset( frame.foa.foaWeight, 0, sizeof( frame.foa.foaWeight ) );
		}
	}
	// Every voice's own send goes to the listener's room after TickRooms, else to the room held before it; slot + 1 in
	// bits 0 to 3, SND_VOICE_SLOT_NONE with no room (0 would be the unread shared row's work, DR-519); no coupled slot,
	// no tap.
	//puncho - R3a3 (R-R3-83): in every publication, fence ticks too: P's room once it is LIVE and fed, else lastLiveP's
	// (prevOwnZone), else none; lastLiveP becomes P there. A room that goes LIVE in this tick is fed in this publication
	const int zone = reverbOwner != NULL && reverbOwner->acoustics != NULL ? reverbOwner->PhysicalZone() : -1;
	//puncho start - R3b3 (R-R3-50): P's terminal failure (its bits read under their guards) clears lastLiveP before this
	// publication, so no later one feeds the room before P; a completion in this tick feeds P's own slot at once
	const int numZones = ( roomPrepared && zone >= 0 ) ? reverbOwner->acoustics->NumZones() : 0;
	const bool pFailed = Mixer_ZoneFailed( zone, numZones, roomZoneFailed );
	const int pSlot = zone >= 0 ? reverbMix.SlotOfZone( zone ) : -1;
	prevOwnZone = SndRoomSend_NextLastLiveP( prevOwnZone, zone, false, pFailed && pSlot < 0 );
	//puncho end
	//puncho - PB5: the listener's place correction on P's live slot (idSoundReverb::ListenerPlaceExtra: 0 with the switch
	// off), 0 on every other slot; the mixer ramps each slot's across a block from the value it last applied
	for( int r = 0; r < SND_MIX_MAX_ROOMS; r++ )
	{
		frame.rooms[r].earlyPlace = 0;
	}
	if( reverbOwner != NULL && pSlot >= 0 && pSlot < SND_MIX_MAX_ROOMS )
	{
		frame.rooms[pSlot].earlyPlace = SndVoice_PlaceQ( reverbOwner->ListenerPlaceExtra( zone ) );
	}
	//puncho - TE3: P's traced echoes on P's live slot only (idSoundReverb::ListenerEchoes: none with the switch off, no probe
	// seen or no tap inside 80 ms at his point); every other publication, fence ticks too, carries none, so the mixer's line
	// crosses out and the slot's cut returns to 1
	memset( &frame.early, 0, sizeof( frame.early ) );
	frame.early.cut = 1.0f;
	//puncho start - NPB: (B5) the echo room E's live slot under s_acousticPlace (P's off: E is P); a missing one makes E give way
	const int echoZone = ( reverbOwner != NULL && reverbOwner->acoustics != NULL ) ? reverbOwner->EchoRoom() : zone;
	const int echoSlot = ( echoZone == zone ) ? pSlot : ( echoZone >= 0 ? reverbMix.SlotOfZone( echoZone ) : -1 );
	const bool echoLive = echoSlot >= 0 && echoSlot < SND_MIX_MAX_ROOMS && frame.rooms[echoSlot].live && frame.rooms[echoSlot].convolver != NULL;
	if( reverbOwner != NULL )
	{
		reverbOwner->NoteEchoSlot( echoLive );
	}
	//puncho end
	if( reverbOwner != NULL && echoLive && reverbOwner->ListenerEchoes( echoZone, frame.early ) )
	{
		frame.early.slot = ( unsigned char )( echoSlot + 1 );
		frame.early.incarnation = frame.rooms[echoSlot].incarnation;
	}
	//puncho start - TE8 (TE8-DESIGN 3, step 3): the source lines' records, on his set's slot only (none without it: the mixer's
	// lines then cross out), each line's voice resolved here: its mixer slot and command generation as this publication carries
	// them (none for a holder not heard this update)
	memset( frame.source, 0, sizeof( frame.source ) );
	for( int i = 0; i < SND_MIX_SOURCE_LINES && frame.early.slot != 0 && reverbOwner != NULL; i++ )
	{
		const void* heard = NULL;
		if( !reverbOwner->SourceEcho( i, frame.source[i], &heard ) )
		{
			continue;
		}
		frame.source[i].slot = frame.early.slot;
		frame.source[i].incarnation = frame.early.incarnation;
		const idSoundVoice_Mixer* const voice = static_cast< const idSoundVoice* >( heard );
		if( voice != NULL && voice->slot >= 0 && voice->slot < SND_MIX_MAX_VOICES )
		{
			frame.source[i].voice = ( unsigned char )voice->slot;
			frame.source[i].generation = voice->command.generation;
		}
	}
	//puncho end
	const int ownSlot = SndRoomSend_After( zone, zone >= 0 ? reverbMix.SlotOfZone( zone ) : -1,
										   prevOwnZone >= 0 ? reverbMix.SlotOfZone( prevOwnZone ) : -1, prevOwnZone );
	if( reverbOwner != NULL )
	{
		reverbOwner->NoteRoomSend( ownSlot, prevOwnZone );
	}
	const int own = ownSlot >= 0 ? ownSlot + 1 : SND_VOICE_SLOT_NONE;
	const unsigned char sendSlots = ( unsigned char )( ( SND_VOICE_SLOT_NONE << 4 ) | own );
	//puncho start - R3b3 (R-R3-48): from the same post-tick map, a room-path voice's own send (pre-filter, tap 1) goes to
	// its source zone's LIVE fed slot, never P's in its place; its coupled send to P's slot, else to the still-pending
	// fallback's unless that is the source's own room, else none. A send with no slot is 0 and names no row
	// (SND_VOICE_SLOT_NONE, DR-519); a global or stale voice has none. A legacy voice keeps the line above
	const bool roomsOn = reverbOwner != NULL && reverbOwner->acoustics != NULL;
	//puncho - R3b3 round 2 (AXR3b3S-1): P completed silent ends the fallback in this publication, before its slot is LIVE
	const bool pSilent = Mixer_ZoneSilentDone( reverbMix, reverbMapSerial, zone, numZones );
	const bool fallbackAllowed = SndRoomWants_Pending( zone >= 0 && zone < numZones, pSlot >= 0 || pSilent, pFailed );
	const int fallbackSlot = ( fallbackAllowed && prevOwnZone >= 0 ) ? reverbMix.SlotOfZone( prevOwnZone ) : -1;
	int reverbOnly = 0, allocated = 0, awaiting = 0;
	mixerRoomOwnVoices = voices;	//puncho - DL5a r2 (AXDL5A-4): the slots the records below are kept for
	bool energyTagged = false;	//puncho - DL8b2 (carried row 35): this frame's commands, for Shutdown's request
	for( int i = 0; i < SND_MIX_MAX_VOICES; i++ )
	{
		frame.voices[i] = voices[i].command;
		frame.voices[i].sendSlots = sendSlots;
		frame.voices[i].tap = 0;
		frame.voices[i].coupledGain = 0.0f;
		energyTagged = energyTagged || frame.voices[i].lawEndpoint == SND_VOICE_LAW_ENERGY;
		SndRoomOwnPub_Write( mixerRoomOwnPub[i], false, false, -1, 0, 0, 0, 0 );	//puncho - DL5a r2 (AXDL5A-4): none yet
		if( !voices[i].roomMode )
		{
			frame.voices[i].earlyPlace = 0;	//puncho - PB5: a legacy send to P's slot never carries a place (a fence's copy too)
			frame.voices[i].echoWeight = 0;	//puncho - TE4: nor an echo weight
			continue;
		}
		const sndVoiceCmd_t& c = voices[i].command;
		sndVoiceCmd_t& v = frame.voices[i];
		//puncho - R3b3 round 2 (AXR3b3S-3): only a command stamped with this epoch and serial routes, in fence copies too;
		// a stale one (an epoch event's reused zone numbers, a serial its channel was not updated in) sends nothing
		//puncho - DL5a (R-DL-9): the stamp test and the routing are snd_roomsend.h's, which dltest room runs; a skipped
		// commit's stamp is 0, a source of unknown membership has no zone, and the dry is never touched
		const bool stampCurrent = SndRoomPub_StampCurrent( roomsOn, voices[i].roomEpoch, voices[i].roomSerial,
								  roomsOn ? reverbOwner->RoomSourceEpoch() : 0, roomsOn ? reverbOwner->RoomSerial() : 0 );
		const int sourceZone = stampCurrent ? voices[i].roomSourceZone : -1;
		const int coupledZone = stampCurrent ? voices[i].roomCoupledZone : -1;
		sndRoomPubVoice_t routed;
		SndRoomPub_Voice( stampCurrent, sourceZone, zone, ( sourceZone >= 0 ) ? reverbMix.SlotOfZone( sourceZone ) : -1, pSlot,
						  prevOwnZone, fallbackSlot, fallbackAllowed, c.sendGain, c.coupledGain, routed,
						  coupledZone, ( coupledZone >= 0 ) ? reverbMix.SlotOfZone( coupledZone ) : -1 );
		v.sendSlots = routed.sendSlots;
		v.sendGain = routed.sendGain;
		v.coupledGain = routed.coupledGain;
		v.tap = routed.tap;
		//puncho - PB5r1 (AXPB5M-2): an own send this publication does not route (a stale stamp, no zone, no live slot, no
		// gain) carries no early correction either, so no earlier life's or earlier route's value is ever published
		if( !stampCurrent || ( routed.sendSlots & 15 ) == SND_ROOMPUB_SLOT_NONE || routed.sendGain == 0.0f )
		{
			v.earlyPlace = 0;
		}
		//puncho - TE4 (D7): an echo weight only on an own send this publication routes to the slot its early record names (P's
		// live slot with the set: its source zone is P), so a stale stamp, a send not routed or another room's slot carries none
		if( !stampCurrent || routed.sendGain == 0.0f || frame.early.slot == 0 || ( routed.sendSlots & 15 ) != frame.early.slot )
		{
			v.echoWeight = 0;
		}
		//puncho - DL5a r2 (AXDL5A-4): what this publication routed of the voice's own send, under its stamp and generation
		SndRoomOwnPub_Write( mixerRoomOwnPub[i], stampCurrent, c.state == SND_VOICE_PLAY, sourceZone, routed.sendSlots, voices[i].roomEpoch,
							 voices[i].roomSerial, c.generation );
		reverbOnly += ( c.state == SND_VOICE_PLAY && c.dryGain == 0.0f && ( v.sendGain > 0.0f || v.coupledGain > 0.0f ) ) ? 1 : 0;
		//puncho - R3b3 round 2 (AXR3b3S-8): counted before the slot patch too, so a wet-only voice awaiting its slot counts
		const bool allocatedWet = c.state == SND_VOICE_PLAY && c.dryGain == 0.0f && ( c.sendGain > 0.0f || c.coupledGain > 0.0f );
		allocated += allocatedWet ? 1 : 0;
		awaiting += ( allocatedWet && !( v.sendGain > 0.0f || v.coupledGain > 0.0f ) ) ? 1 : 0;
	}
	mixerPublishedEnergy = energyTagged;	//puncho - DL8b2 (carried row 35): published below, unconditionally
#ifndef ID_RETAIL
	//puncho - DL5a r2 (AXDL5A-7): the spare beside 127 winners, counted on this publication's commands
	int playing = 0;
	for( int i = 0; i < SND_MIX_MAX_VOICES; i++ )
	{
		playing += ( frame.voices[i].state == SND_VOICE_PLAY ) ? 1 : 0;
	}
	mixerSparePublications++;
	if( playing >= SND_MIX_MAX_VOICES - 1 )
	{
		mixerSpareWinners++;
		mixerSpareFree += ( freeCount > 0 ) ? 1u : 0u;
		mixerSpareFenced += ( freeCount > 0 && link.Acknowledged() >= stopSequence ) ? 1u : 0u;
	}
#endif
	roomMerge.reverbOnly = reverbOnly;
	roomMerge.allocated = allocated;
	roomMerge.awaiting = awaiting;
	roomMerge.pending = fallbackAllowed;
	roomMerge.pFailed = pFailed;
	roomMerge.pSilent = pSilent;	//puncho - R3b3 round 2 (AXR3b3S-8): the overlay's terminal outcome, this publication's
	// R-R3-54: this publication's actual commands, rooms and wants, in the snapshot of the serial it publishes
	sndRoomCapPub_t* pub = NULL;
	if( roomsOn && reverbOwner->RoomCaptureEnabled() && reverbOwner->RoomSerial() != 0 )
	{
		const sndRoomCapHead_t* head = reverbOwner->RoomCaptureHead();
		if( head != NULL && head->u[RSH_U_ROOM_SERIAL] == reverbOwner->RoomSerial() )
		{
			pub = reverbOwner->AppendRoomCapturePublication();
		}
	}
	if( pub != NULL )
	{
		Mixer_CapturePublication( *pub, frame, reverbMix, roomOut, lastStatus, roomMerge, roomZoneFailed, numZones );
		pub->u[RSP_U_ROOM_SERIAL] = reverbOwner->RoomSerial();
		pub->u[RSP_U_MAP_SERIAL] = reverbMapSerial;
		pub->u[RSP_U_LINK_EPOCH] = reverbOwner->RoomSourceEpoch();
		pub->i[RSP_I_FENCE] = tickRoom ? 1 : 0;
		pub->i[RSP_I_DESTINATION] = pSlot;
		pub->i[RSP_I_INPUT_STATUS] = ( lastStatus.sequence <= link.Acknowledged() && link.Acknowledged() <= link.Published() ) ? 1 : 0;
		pub->i[RSP_I_INPUT_STATUS + 1] = fallbackAllowed ? fallbackSlot : -1;		// the coupled fallback's slot, -1 none
		pub->i[RSP_I_INPUT_STATUS + 2] = prevOwnZone;
		pub->i[RSP_I_INPUT_STATUS + 3] = zone;
		pub->i[RSP_I_INPUT_STATUS + 4] = pFailed ? 1 : 0;
		pub->i[RSP_I_INPUT_STATUS + 5] = reverbOnly;
		CaptureRoomEvidence( *pub, frame, pSilent, allocated, awaiting );	//puncho - R3b3 round 2 (AXR3b3S-7)
	}
	//puncho end
	assert( frame.numOut >= 1 && frame.numOut <= SND_MIX_MAX_OUT && frame.numOut == streamChannels );
	assert( frame.lfeOut >= -1 && frame.lfeOut < frame.numOut && ( frame.numOut != 1 || frame.lfeOut == -1 ) );
	assert( frame.wetOut[0] >= 0 && frame.wetOut[0] < frame.numOut && frame.wetOut[0] != frame.lfeOut );
	assert( frame.wetOut[1] >= 0 && frame.wetOut[1] < frame.numOut && frame.wetOut[1] != frame.lfeOut );
	frame.publishUs = ( unsigned int )Sys_Microseconds();
#ifndef ID_RETAIL
	//puncho - DL5a (AXDLS4-1): an observer's copy, taken while the frame is owned and stamped with the sequence below
	sndMixFrame_t* const observed = ( mixerFrameObserver != NULL ) ? &mixerObservedFrame : NULL;
	const unsigned long long sequence = SndRoomObserve_Publish( frame, observed, [this]() { return link.Publish(); } );
	if( observed != NULL )
	{
		mixerFrameObserver( mixerFrameObserverCtx, *observed );
	}
#else
	const unsigned long long sequence = link.Publish();
#endif
	//puncho start - R3b3 (R-R3-49): each LIVE slot's publication identity from the entry actually published and its
	// sequence; a new map, epoch, zone or incarnation starts it anew (its first sequence this one)
	for( int s = 0; s < SND_MIX_MAX_ROOMS && roomsOn; s++ )
	{
		sndRoomPubIdentity_t* id = reverbOwner->RoomPubIdentity( s );
		if( id == NULL || roomOut[s].live == 0 || reverbMix.State( s ) != SND_ROOM_LIVE )
		{
			continue;
		}
		const unsigned int epoch = reverbOwner->RoomSourceEpoch();
		if( id->used == 0 || id->mapSerial != reverbMapSerial || id->epoch != epoch || id->zone != reverbMix.Zone( s ) ||
				id->incarnation != roomOut[s].incarnation )
		{
			memset( id, 0, sizeof( *id ) );
			id->used = 1;
			id->mapSerial = reverbMapSerial;
			id->epoch = epoch;
			id->zone = reverbMix.Zone( s );
			id->incarnation = roomOut[s].incarnation;
			id->firstSequence = sequence;
		}
		id->lastSequence = sequence;
	}
	if( pub != NULL )
	{
		pub->u[RSP_U_PUB_SEQUENCE] = sequence;
	}
	//puncho end
	if( meters && firstMeterSequence == 0 )
	{
		firstMeterSequence = sequence;
	}
	if( soundSystemLocal.mixRecordFile != NULL && mixRecordMeterSequence == 0 )
	{
		mixRecordMeterSequence = sequence;	//puncho - DL4 r2 (AXDL4-6): the recording's first publication
	}
}

void idSoundHardware_Mixer::Update()
{
#if defined( _DEBUG )
	AssertOutsideSampleFree();
#endif
	assert( idLib::IsMainThread() );
#if defined( MX_NO_XAUDIO2 )
	if( sink.Lost() )
	{
		soundSystemLocal.SetNeedsRestart();
	}
#else
	HRESULT criticalHr = S_OK;
	if( sink.Lost( &criticalHr ) )
	{
		idLib::Warning( "sound sink: XAudio2 critical error (0x%08x); scheduling restart", ( unsigned int )criticalHr );
		endpointNotifyPending = false;
		soundSystemLocal.SetNeedsRestart();
	}
#endif
	if( !sink.IsOpen() )
	{
		const int now = Sys_Milliseconds();
		if( now - lastResetTime > 1000 )
		{
			lastResetTime = now;
			Init();
		}
		return;
	}
#if !defined( MX_NO_XAUDIO2 )
	if( sink.ConsumeEndpointNotify() )
	{
		endpointNotifyPending = true;
		endpointNotifyTime = Sys_Milliseconds();
	}
	if( endpointNotifyPending && ( ( unsigned int )Sys_Milliseconds() - ( unsigned int )endpointNotifyTime ) >= 250u )
	{
		endpointNotifyPending = false;
		if( sink.ShouldRestartForEndpointChange() )
		{
			soundSystemLocal.SetNeedsRestart();
		}
	}
#endif
	float values[NUM_SETTINGS];
	for( int i = 0; i < NUM_SETTINGS; i++ )
	{
		values[i] = mixerSettings[i].GetFloat();
	}
	if( memcmp( values, settingValues, sizeof( values ) ) != 0 )
	{
		memcpy( settingValues, values, sizeof( values ) );
		PrepareSettings( values );
	}
#ifndef ID_RETAIL
	if( testStallMS != 0 )
	{
		if( testHold )
		{
			testHoldStartUs.store( 0 );
			testHoldEndUs.store( 0 );
			testHoldMS.store( testStallMS );
		}
		else
		{
			testZeroUntilUs.store( Sys_Microseconds() + ( uint64 )testStallMS * 1000 );
		}
		testStallMS = 0;
	}
#endif
	const float masterGain = soundSystem->IsMuted() ? 0.0f : DBtoLinear( s_volume_dB.GetFloat() );
	if( masterGain != lastMasterGain )
	{
		sink.SetMasterVolume( masterGain );
		lastMasterGain = masterGain;
	}
	lastStatus = link.ReadStatus();
	const double costStart = Sys_GetClockTicks();		//puncho - NPB: (DR-808 3)
	TickReverb( true );	//puncho - R2c (R-R2-33): whatever is attached
	SndCost_Add( SND_COST_TICK, costStart );
	showMixer = s_showMixer.GetInteger();
	const bool perfEnabled = s_showPerfData.GetBool();
	const bool showLevels = s_showLevelMeter.GetBool();
	const bool wantHudMeters = ( showMixer != 0 );
	const bool nextMeters = showLevels || wantHudMeters || soundSystemLocal.mixRecordFile != NULL;
	if( !meters && nextMeters )
	{
		firstMeterSequence = 0;
	}
	meters = nextMeters;
	if( soundSystemLocal.mixRecordFile == NULL )
	{
		mixRecordMeterSequence = 0;	//puncho - DL4 r2 (AXDL4-6): no recording open, none of its publications
	}
#ifndef ID_RETAIL
	//puncho start - DL8b2 (AXDL5AR-4, carried row 15): the spare's test voice (s_mixTestSpare): its witness in the
	// status just read, its end, or its start on the spare beside 127 playing slots, published below
	if( mixerTestSpare.slot >= 0 )
	{
		idSoundVoice& voice = voices[mixerTestSpare.slot];
		const sndMixVoiceStatus_t& seen = lastStatus.voices[mixerTestSpare.slot];
		if( !mixerTestSpare.witnessed && seen.generation == voice.command.generation && seen.playing != 0 &&
				lastStatus.voicesMixed >= SND_MIX_MAX_VOICES )
		{
			mixerTestSpare.witnessed = true;
			idLib::Printf( "s_mixTestSpare: slot %d generation %u consumed playing in block %u (sequence %llu): %d voices mixed\n",
						   mixerTestSpare.slot, voice.command.generation, lastStatus.blocks, lastStatus.sequence, lastStatus.voicesMixed );
		}
		if( Sys_Milliseconds() - mixerTestSpare.startMs >= mixerTestSpare.askedMs )
		{
			idLib::Printf( "s_mixTestSpare: slot %d generation %u stopped after %d ms; 128 mixed %s\n", mixerTestSpare.slot,
						   voice.command.generation, Sys_Milliseconds() - mixerTestSpare.startMs,
						   mixerTestSpare.witnessed ? "witnessed" : "NOT witnessed" );
			FreeVoice( &voice );
			mixerTestSpare.slot = -1;
			mixerTestSpare.askedMs = 0;
		}
	}
	else if( mixerTestSpare.askedMs > 0 )
	{
		int playing = 0;
		for( int i = 0; i < SND_MIX_MAX_VOICES; i++ )
		{
			playing += ( voices[i].started && voices[i].command.state == SND_VOICE_PLAY ) ? 1 : 0;
		}
		if( freeCount == 1 && playing == SND_MIX_MAX_VOICES - 1 && gate.load( std::memory_order_seq_cst ) == 0 )
		{
			idSoundVoice& voice = voices[freeSlots[freeHead]];
			freeHead = ( freeHead + 1 ) % SND_MIX_MAX_VOICES;
			freeCount--;
			voice.Create( NULL, NULL );	// no sample: the views are the static silent loop's
			sndSampleView_t& view = voice.leadinView;
			view.data = ( const unsigned char* )mixerTestSparePcm;
			view.numFrames = SND_MIX_BLOCK * 10;
			view.rate = SND_MIX_SAMPLE_RATE;
			view.channels = 1;
			view.format = SND_SAMPLE_PCM16;
			voice.loopView = view;
			voice.SetPosition( vec3_zero );
			voice.SetCenterChannel( 0.0f );
			voice.SetGain( 1.0f );
			voice.SetPitch( 1.0f );
			voice.SetInnerRadius( 0.0f );
			voice.SetOcclusion( 0.0f );
			voice.SetReverbSend( 0.0f );
			const idSoundWorldLocal* world = soundSystemLocal.currentSoundWorld;
			const bool energy = world != NULL && world->distanceLaw != SND_DISTANCE_MODE_STOCK;
			voice.SetLaw( energy ? SND_VOICE_LAW_ENERGY : SND_VOICE_LAW_STOCK, world != NULL ? world->distanceLawSerial : 0u );
			voice.SetAir( 0.0f );
			voice.Start( 0, 0 );
			mixerTestSpare.slot = voice.slot;
			mixerTestSpare.startMs = Sys_Milliseconds();
			mixerTestSpare.witnessed = false;
			idLib::Printf( "s_mixTestSpare: started slot %d generation %u beside %d playing, law %d, at publication %llu\n", voice.slot,
						   voice.command.generation, playing, energy ? 1 : 0, link.Published() + 1u );
		}
		else if( Sys_Milliseconds() - mixerTestSpare.armedMs > 10000 )
		{
			idLib::Printf( "s_mixTestSpare: lapsed: no update in 10 s with one slot free and 127 playing (now %d free, %d playing)\n",
						   freeCount, playing );
			mixerTestSpare.askedMs = 0;
		}
	}
	//puncho end
#endif
	const bool measurePublish = showMixer != 0 || perfEnabled;
	const uint64 publishStart = measurePublish ? Sys_Microseconds() : 0;
	const double costPublish = Sys_GetClockTicks();		//puncho - NPB: (DR-808 3)
	PublishFrame( false );
	SndCost_Add( SND_COST_PUBLISH, costPublish );
	publishUs = measurePublish ? ( unsigned int )( Sys_Microseconds() - publishStart ) : 0;
#ifndef ID_RETAIL
	//puncho - DL8b2 (carried row 21): this Render's sound update, the playing world's update start to the publication
	{
		const uint64 endUs = Sys_Microseconds();
		const idSoundWorldLocal* world = soundSystemLocal.currentSoundWorld;
		if( world != NULL && world->smoothLastUpdateUs != 0 && world->smoothLastUpdateUs > mixerUpdateEndUs &&
				endUs >= world->smoothLastUpdateUs )
		{
			const uint64 spanUs = endUs - world->smoothLastUpdateUs;
			const unsigned int us = ( spanUs > 0xffffffffull ) ? 0xffffffffu : ( unsigned int )spanUs;
			mixerUpdateBins[Min( us / MIXER_UPDATE_BIN_US, ( unsigned int )( MIXER_UPDATE_BINS - 1 ) )]++;
			mixerUpdateCount++;
			mixerUpdateSumUs += us;
			mixerUpdateMaxUs = Max( mixerUpdateMaxUs, us );
		}
		mixerUpdateEndUs = endUs;
	}
#endif

	const int now = ( showMixer || perfEnabled || showLevels ) ? Sys_Milliseconds() : 0;
	const bool printPerf = ( showMixer || perfEnabled ) && now - lastPerfPrintTime >= 1000;
	if( printPerf )
	{
		//puncho - DR-318: console telemetry drains the second's max publish wait once per second.
		reportedMaxPublishWaitUs = maxPublishWaitUs.exchange( 0, std::memory_order_relaxed );
		char scene[32];
		if( lastStatus.sceneDb == SND_HDR_SILENT )
		{
			idStr::snPrintf( scene, sizeof( scene ), "silent" );
		}
		else
		{
			idStr::snPrintf( scene, sizeof( scene ), "%.1f", lastStatus.sceneDb );
		}
		char line[640];	//puncho - DL8b2 (carried row 14): 512 B before the glitch fields
		idStr::snPrintf( line, sizeof( line ),
			"mixer: mixed=%d skipped=%d scene=%s top=%.1f factor=%.5f compDb=%.2f limitDb=%.2f peak=%.5f blockUs=%u maxUs=%u maxPublishWaitUs=%u late=%u waitUs=%u latencyFrames=%d publishUs=%u blocks=%u seq=%llu",
			lastStatus.voicesMixed, lastStatus.voicesSkipped, scene, lastStatus.windowTopDb, lastStatus.windowFactor,
			lastStatus.master.compSumReductionDb / SND_MASTER_PIECE, -LinearToDB( Max( 1e-20f, lastStatus.master.limitMinGain ) ),
			lastStatus.master.outPeak, lastStatus.blockUs, lastStatus.maxBlockUs, reportedMaxPublishWaitUs, lastStatus.lateBlocks, lastStatus.waitUs,
			sink.LatencyFrames(), publishUs, lastStatus.blocks, lastStatus.sequence );
		if( showMixer == 2 )
		{
			//puncho - DL8b2 (carried row 14, AXDL8A-5): the device's glitches since the program began (the sink's events:
			// the engine's dropouts, short passes, refused buffers, voice errors), for check_dl.py's "endpoint device"
			SoundSink_t::glitches_t glitches;
			sink.Glitches( glitches );
			const int used = strlen( line );
			idStr::snPrintf( line + used, sizeof( line ) - used, " fences=%u waits=%u sumWaitUs=%llu maxWaitUs=%llu stalls=%u pulls=%u"
				" glitches=%u (device %u short %u refused %u errors %u)", fences, fenceWaits, ( unsigned long long )fenceWaitUs,
				( unsigned long long )maxFenceWaitUs, stalls, pulls.load(), glitches.Total(), glitches.device, glitches.shortPasses,
				glitches.refused, glitches.errors );
		}
		idLib::Printf( "%s\n", line );
		//puncho - R3b3 round 3 (AXR3b3S2-5): 2,048 B, for 16 wants and a beyond page of 8 with a want's fields
		char roomLine[2048];	//puncho - R2c (R-R2-38): the pool's line; R3a3 (R-R3-88) its tracks; R3b3 (R-R3-52) wants
		FormatRoomLine( roomLine, sizeof( roomLine ) );
		idLib::Printf( "%s\n", roomLine );
		lastPerfPrintTime = now;
#ifndef ID_RETAIL
		if( perfEnabled )
		{
			for( int i = 0; i < SND_MIX_MAX_VOICES; i++ )
			{
				if( voices[i].started && voices[i].command.state == SND_VOICE_PLAY )
				{
					idLib::Printf( "mixer amplitude: slot=%d generation=%u noMeter=%d amplitude=%.9g\n",
						i, voices[i].command.generation, voices[i].noMeter ? 1 : 0, voices[i].GetAmplitude() );
				}
			}
		}
#endif
	}
	if( showMixer != 0 && !ImGuiHook::IsInitialized() )
	{
		// Minimal 2-line fallback if ImGui is not active; primary HUD draws via DrawHudOverlay()
		const bool baked = ( reverbOwner != NULL && reverbOwner->acoustics != NULL );
		console->PrintOverlay( mixerOverlay, JUSTIFY_LEFT,
			"Audio Mixer: voices %d/%d | block %.2f ms (max %.2f) | late %u\nZone %d/%d | slots %d live | %s",
			lastStatus.voicesMixed, SND_MIX_MAX_VOICES, lastStatus.blockUs * 0.001f, lastStatus.maxBlockUs * 0.001f, lastStatus.lateBlocks,
			baked ? reverbOwner->zone : -1, baked ? reverbOwner->acoustics->NumZones() : 0, ReverbBusVoiceCount(),
			( streamChannels == 2 && s_roomHeadphones.GetBool() && mixer.HeadphonesReady() ) ? "HRTF" : "Stereo" );
	}
	// When s_showMixer > 0, the level meter is incorporated into the Audio Mixer HUD; keep standalone DebugGraph for s_showLevelMeter alone
	const bool showStandaloneGraphs = showLevels && ( showMixer == 0 );
	vuMeterRMS->Enable( showStandaloneGraphs );
	vuMeterPeak->Enable( showStandaloneGraphs );
	const bool wasSpecOn = ( specTapEnabled.load( std::memory_order_relaxed ) != 0 );
	if( wantHudMeters && !wasSpecOn )
	{
		specEnablePos = specWritePos.load( std::memory_order_acquire );
		specLastReadPos = specEnablePos;
		specValid = false;
	}
	specTapEnabled.store( wantHudMeters ? 1u : 0u, std::memory_order_relaxed );
	if( recordFile != NULL )
	{
		DrainAudioRecord( masterGain );
	}
	if( !wantHudMeters )
	{
		hudMetersValid = false;
		specValid = false;
	}
	if( !meters || firstMeterSequence == 0 || lastStatus.sequence < firstMeterSequence )
	{
		return;
	}
	float rms[SND_MIX_MAX_OUT], peak[SND_MIX_MAX_OUT];
	for( int i = 0; i < streamChannels; i++ )
	{
		rms[i] = lastStatus.outRms[i] * masterGain;
		peak[i] = lastStatus.outPeak[i] * masterGain;
	}
	//puncho - DL4 r2 (AXDL4-6): only a status the mixer made from the recording's first publication on
	if( soundSystemLocal.mixRecordFile != NULL && mixRecordMeterSequence != 0 && lastStatus.sequence >= mixRecordMeterSequence )
	{
		MixRecord_Levels( rms, peak, streamChannels );
	}
	if( wantHudMeters )
	{
		const float dtSec = ( hudLastMeterMs > 0 && now > hudLastMeterMs )
			? idMath::ClampFloat( 0.001f, 0.25f, ( now - hudLastMeterMs ) * 0.001f )
			: ( 1.0f / 60.0f );
		hudLastMeterMs = now;
		const float rmsDecay = expf( -dtSec / 0.10f );
		const float peakDecay = expf( -dtSec / 0.06f );
		const float holdFallFactor = powf( 10.0f, -24.0f * dtSec / 20.0f );	// -24 dB/s release after hold
		const int holdMs = Max( 0, s_meterTopTime.GetInteger() );
		for( int i = 0; i < streamChannels && i < SND_MIX_MAX_OUT; i++ )
		{
			hudRms[i] = ( rms[i] >= hudRms[i] ) ? rms[i] : ( rms[i] + ( hudRms[i] - rms[i] ) * rmsDecay );
			hudPeak[i] = ( peak[i] >= hudPeak[i] ) ? peak[i] : ( peak[i] + ( hudPeak[i] - peak[i] ) * peakDecay );
			if( peak[i] >= hudPeakHold[i] )
			{
				hudPeakHold[i] = peak[i];
				hudPeakHoldTimes[i] = now + holdMs;
			}
			else if( now >= hudPeakHoldTimes[i] )
			{
				hudPeakHold[i] = Max( peak[i], hudPeakHold[i] * holdFallFactor );
			}
		}
		hudMetersValid = true;
		UpdateSpectrum( now, dtSec, masterGain );
	}
	if( showStandaloneGraphs )
	{
		float left = 100.0f, top = 100.0f, width = 20.0f, height = 200.0f;
		sscanf( s_meterPosition.GetString(), "%f %f %f %f", &left, &top, &width, &height );
		vuMeterRMS->SetPosition( left, top, width * streamChannels, height );
		vuMeterPeak->SetPosition( left, top, width * streamChannels, height );
		for( int i = 0; i < streamChannels; i++ )
		{
			if( meterPeakTimes[i] < now )
			{
				vuMeterPeak->SetValue( i, vuMeterPeak->GetValue( i ) * 0.9f, colorRed );
			}
			vuMeterRMS->SetValue( i, rms[i], idVec4( 0.5f, 1.0f, 0.0f, 1.0f ) );
			if( peak[i] >= vuMeterPeak->GetValue( i ) )
			{
				vuMeterPeak->SetValue( i, peak[i], colorRed );
				meterPeakTimes[i] = now + s_meterTopTime.GetInteger();
			}
		}
	}
}

idSoundVoice* idSoundHardware_Mixer::AllocateVoice( const idSoundSample* leadinSample, const idSoundSample* loopingSample )
{
	if( leadinSample == NULL || !sink.IsOpen() || gate.load( std::memory_order_seq_cst ) != 0 || freeCount == 0 )
	{
		return NULL;
	}
	//puncho - DL8b1 (DR-631, DR-632): the first free slot no winner's reservation holds (MX_SoundVoice.cpp's Reserve;
	// the head whenever none is reserved, as under a law held), or the head when every free slot is reserved
	int k = 0;
	while( k < freeCount && voices[freeSlots[( freeHead + k ) % SND_MIX_MAX_VOICES]].reserved != 0 )
	{
		k++;
	}
	k = ( k < freeCount ) ? k : 0;
	idSoundVoice* voice = &voices[freeSlots[( freeHead + k ) % SND_MIX_MAX_VOICES]];
	if( k == 0 )
	{
		freeHead = ( freeHead + 1 ) % SND_MIX_MAX_VOICES;
		freeCount--;
	}
	else
	{
		SndDistanceKept_Take( freeSlots, SND_MIX_MAX_VOICES, freeHead, freeCount, k );
	}
	voice->Create( leadinSample, loopingSample );
	return voice;
}

void idSoundHardware_Mixer::FreeVoice( idSoundVoice* voice )
{
	// the game thread frees one too, when a new sound takes the channel: the main thread's update waits for that tic
	assert( !idParallelJobList::InsideJob() );
	assert( voice != NULL && voice->slot >= 0 && voice->slot < SND_MIX_MAX_VOICES );
	assert( freeCount < SND_MIX_MAX_VOICES );
	voice->Stop();
	freeSlots[( freeHead + freeCount ) % SND_MIX_MAX_VOICES] = voice->slot;
	freeCount++;
}

unsigned int idSoundHardware_Mixer::NextGeneration()
{
	if( ++generation == 0 )
	{
		generation++;
	}
	return generation;
}

void idSoundHardware_Mixer::NoteStop()
{
	if( sink.IsOpen() && gate.load( std::memory_order_seq_cst ) == 0 )
	{
		const unsigned long long nextStop = link.Published() + 1;
		if( s_debugHardware.GetBool() && stopSequence != nextStop )
		{
			idLib::Printf( "mixer stop: sequence=%llu\n", nextStop );
		}
		stopSequence = nextStop;
	}
}

void idSoundHardware_Mixer::TracePurgeCandidate( idSoundSample* sample )
{
	if( s_debugHardware.GetBool() )
	{
		idLib::Printf( "mixer purge candidate: %s\n", sample != NULL ? sample->GetName() : "<begin pass>" );
#ifndef ID_RETAIL
		if( sample == NULL )
		{
			ReportKeptCandidates();
		}
		if( testLoadActive && sample != NULL && sample->IsLoaded() )
		{
			sample->SetMixerPurgeCandidate( true );
		}
#endif
	}
}

void idSoundHardware_Mixer::FenceSamples( const char* sampleName )
{
	assert( idLib::IsMainThread() );
	if( s_debugHardware.GetBool() )
	{
		idLib::Printf( "mixer %s: %s stop=%llu published=%llu\n", sampleName != NULL ? "free" : "purge pass end",
			sampleName != NULL ? sampleName : "<load pass>", stopSequence, link.Published() );
	}
	if( !sink.IsOpen() || gate.load( std::memory_order_seq_cst ) != 0 )
	{
		return;
	}
	fences++;
	if( link.Acknowledged() >= stopSequence )
	{
		return;
	}
	if( link.Published() < stopSequence )
	{
		PublishFrame();
	}
	const unsigned long long target = Min( stopSequence, link.Published() );
	const uint64 start = Sys_Microseconds();
	uint64 lastBlockTime = start;
	unsigned int begun = link.BlocksBegun();
	fenceWaits++;
	while( link.Acknowledged() < target )
	{
		Sys_Sleep( 1 );
		if( link.Acknowledged() >= target )
		{
			break;
		}
		const uint64 now = Sys_Microseconds();
		const unsigned int nextBegun = link.BlocksBegun();
		if( nextBegun != begun )
		{
			begun = nextBegun;
			lastBlockTime = now;
		}
		else if( now - lastBlockTime >= 250000 )
		{
			ShutAndWait();
			soundSystemLocal.SetNeedsRestart();
			stalls++;
			break;
		}
	}
	const uint64 waited = Sys_Microseconds() - start;
	maxFenceWaitUs = Max( maxFenceWaitUs, waited );
	fenceWaitUs += waited;
	if( s_debugHardware.GetBool() )
	{
		idLib::Printf( "mixer fence: sample=%s waitUs=%llu fences=%u waits=%u maxWaitUs=%llu stalls=%u stop=%llu ack=%llu\n",
			sampleName != NULL ? sampleName : "<load pass>", ( unsigned long long )waited,
			fences, fenceWaits, ( unsigned long long )maxFenceWaitUs, stalls, stopSequence, link.Acknowledged() );
	}
}

void idSoundHardware_Mixer::BeginSampleFree()
{
	assert( idLib::IsMainThread() );
#if defined( _DEBUG )
	assert( !insideSampleFree );
	insideSampleFree = true;
#endif
}

void idSoundHardware_Mixer::EndSampleFree()
{
#if defined( _DEBUG )
	assert( insideSampleFree );
	insideSampleFree = false;
#endif
}

void idSoundHardware_Mixer::AssertOutsideSampleFree() const
{
#if defined( _DEBUG )
	assert( !insideSampleFree );	// CO-22: Start and Update test this; PublishFrame must not.
#endif
}

void idSoundHardware_Mixer::PullBlock( float* out, int numOut )
{
	pulls.fetch_add( 1, std::memory_order_seq_cst );
	assert( inBlock.load( std::memory_order_seq_cst ) == 0 );
	inBlock.store( 1, std::memory_order_seq_cst );
	if( gate.load( std::memory_order_seq_cst ) != 0 || numOut != streamChannels )
	{
		//puncho - DL6 r2 (AXDL6-4): the first pull after Shutdown asked for the declick plays it (Shutdown's comment)
		// r3 (AXDL6R-4): the request's next two pulls step its gate on (idSoundMixer::GatePull): the sink's callbacks are
		// serial (PullBlock, then SubmitSourceBuffer), so the first enters after the declick's buffer was submitted, the
		// second after a pass that drained it
		//puncho - DL8b2 (AXDL6R-5): the stream's dimensions are read only once this pull has claimed an asked request
		// (gate 2 to 3): Shutdown armed it on an open stream and writes nothing while it waits. Any other closed pull (gate
		// 1: Init's or ShutAndWait's; a request already claimed) plays zeros and reads nothing more; round 3 read
		// streamChannels first, at gate 1 too, while Init could be writing it. AXDL6R2-1: the claim marks its block for the
		// sink, which witnesses that block's submission and end; a claim with nothing to fade (no energy output, other
		// outputs) has nothing to drain
		unsigned int closing = gate.load( std::memory_order_seq_cst );
		bool declick = false;
		const unsigned int next = idSoundMixer::GatePull( closing, &declick );
		bool played = false;
		if( declick && gate.compare_exchange_strong( closing, next, std::memory_order_seq_cst ) )
		{
			if( numOut == streamChannels )
			{
#if defined( __SSE__ ) || defined( _M_X64 ) || defined( _M_IX86 )
				const unsigned int oldCSR = _mm_getcsr();
				_mm_setcsr( oldCSR | 0x8040 );
#endif
				played = mixer.Declick( out, numOut );
#if defined( __SSE__ ) || defined( _M_X64 ) || defined( _M_IX86 )
				_mm_setcsr( oldCSR );
#endif
			}
			if( played )
			{
				sink.MarkClosing();
			}
			else
			{
				gate.store( SND_MIX_GATE_DRAINED, std::memory_order_seq_cst );
			}
		}
		if( !played )
		{
			memset( out, 0, SND_MIX_BLOCK * numOut * sizeof( float ) );
		}
		inBlock.store( 0, std::memory_order_seq_cst );
		return;
	}
#ifndef ID_RETAIL
	const unsigned int holdMS = testHoldMS.exchange( 0 );
	if( holdMS != 0 )
	{
		testHoldStartUs.store( Sys_Microseconds() );
		Sys_Sleep( holdMS ); // deliberate developer-only hold with inBlock set
	}
	unsigned long long zeroUntil = testZeroUntilUs.load();
	if( zeroUntil != 0 )
	{
		if( Sys_Microseconds() < zeroUntil )
		{
			memset( out, 0, SND_MIX_BLOCK * numOut * sizeof( float ) );
			if( holdMS != 0 )
			{
				testHoldEndUs.store( Sys_Microseconds() );
			}
			inBlock.store( 0, std::memory_order_seq_cst );
			return;
		}
		// Do not erase a new request published while this expired one was read.
		testZeroUntilUs.compare_exchange_strong( zeroUntil, 0 );
	}
#endif
#if defined( __SSE__ ) || defined( _M_X64 ) || defined( _M_IX86 )
	const unsigned int oldCSR = _mm_getcsr();
	_mm_setcsr( oldCSR | 0x8040 );
#endif
	const uint64 start = Sys_Microseconds();
	const sndMixFrame_t& frame = link.BeginBlock();
	sndMixStatus_t& status = link.WriteStatus();
	mixer.Block( frame, status, out );
	const unsigned int elapsed = ( unsigned int )( Sys_Microseconds() - start );
	mixerOutputEnergy.store( mixer.OutputEnergy() ? 1u : 0u, std::memory_order_release );	//puncho - DL8b2 (carried row 35)
	blockTimes[blockTimeIndex] = elapsed;
	blockTimeIndex = ( blockTimeIndex + 1 ) % 100;
	unsigned int maximum = 0;
	for( int i = 0; i < 100; i++ )
	{
		maximum = Max( maximum, blockTimes[i] );
	}
	lateBlocks += elapsed > 5000 ? 1 : 0;
	//puncho - R2c r2 (AXCS-5): every consumed block for the overlay's median, not one a status read
	const unsigned int blockCount = roomBlockCount.load( std::memory_order_relaxed );
	roomBlockUs[blockCount & 63].store( elapsed, std::memory_order_relaxed );
	//puncho - R2d3 (DR-524, AXCS2-8): released after its cell, so a reader that acquires the count sees the cell
	roomBlockCount.store( blockCount + 1, std::memory_order_release );
	status.blockUs = elapsed;
	status.maxBlockUs = maximum;
	status.lateBlocks = lateBlocks;
	if( frame.sequence != lastSequence )
	{
		//puncho - RM2-4: BeginBlock may adopt a frame stamped after this block's clock read.
		status.waitUs = ( unsigned int )start >= frame.publishUs ? ( unsigned int )start - frame.publishUs : 0;
		//puncho - DR-318: approximate diagnostic, a racing exchange may lose or carry a value.
		const unsigned int largestWait = maxPublishWaitUs.load( std::memory_order_relaxed );
		if( status.waitUs > largestWait )
		{
			maxPublishWaitUs.store( status.waitUs, std::memory_order_relaxed );
		}
	}
	else
	{
		status.waitUs = 0;
	}
	lastSequence = frame.sequence;
	link.EndBlock();
	// Optional lock-free stereo HUD frequency spectrum tap (zero overhead when s_showMixer == 0)
	if( specTapEnabled.load( std::memory_order_relaxed ) != 0 )
	{
		const unsigned int w = specWritePos.load( std::memory_order_relaxed );
		if( numOut == 2 )
		{
			for( int n = 0; n < SND_MIX_BLOCK; n++ )
			{
				const unsigned int slot = ( w + ( unsigned int )n ) & SPEC_RING_MASK;
				specRingL[slot].store( out[n * 2], std::memory_order_relaxed );
				specRingR[slot].store( out[n * 2 + 1], std::memory_order_relaxed );
			}
		}
		else if( numOut == 1 )
		{
			for( int n = 0; n < SND_MIX_BLOCK; n++ )
			{
				const unsigned int slot = ( w + ( unsigned int )n ) & SPEC_RING_MASK;
				const float s = out[n];
				specRingL[slot].store( s, std::memory_order_relaxed );
				specRingR[slot].store( s, std::memory_order_relaxed );
			}
		}
		else
		{
			for( int n = 0; n < SND_MIX_BLOCK; n++ )
			{
				float sumL = 0.0f, sumR = 0.0f;
				const float* src = out + n * numOut;
				for( int c = 0; c < numOut; c++ )
				{
					sumL += src[c] * recordLeftWeights[c];
					sumR += src[c] * recordRightWeights[c];
				}
				const unsigned int slot = ( w + ( unsigned int )n ) & SPEC_RING_MASK;
				specRingL[slot].store( sumL, std::memory_order_relaxed );
				specRingR[slot].store( sumR, std::memory_order_relaxed );
			}
		}
		specWritePos.store( w + ( unsigned int )SND_MIX_BLOCK, std::memory_order_release );
	}
	// Optional lock-free stereo WAV capture tap (zero overhead when not recording)
	// seq_cst pairs with StopAudioRecord's Dekker fence against inBlock
	if( recordActive.load( std::memory_order_seq_cst ) != 0 )
	{
		const unsigned int w = recordWritePos.load( std::memory_order_relaxed );
		const unsigned int r = recordReadPos.load( std::memory_order_acquire );
		if( RECORD_RING_FRAMES - ( w - r ) >= ( unsigned int )SND_MIX_BLOCK )
		{
			if( numOut == 2 )
			{
				for( int n = 0; n < SND_MIX_BLOCK; n++ )
				{
					const unsigned int idx = ( ( w + ( unsigned int )n ) & RECORD_RING_MASK ) * 2u;
					recordRing[idx]     = out[n * 2];
					recordRing[idx + 1] = out[n * 2 + 1];
				}
			}
			else
			{
				for( int n = 0; n < SND_MIX_BLOCK; n++ )
				{
					float sumL = 0.0f, sumR = 0.0f;
					const float* src = out + n * numOut;
					for( int c = 0; c < numOut; c++ )
					{
						sumL += src[c] * recordLeftWeights[c];
						sumR += src[c] * recordRightWeights[c];
					}
					const unsigned int idx = ( ( w + ( unsigned int )n ) & RECORD_RING_MASK ) * 2u;
					recordRing[idx]     = sumL;
					recordRing[idx + 1] = sumR;
				}
			}
			recordWritePos.store( w + ( unsigned int )SND_MIX_BLOCK, std::memory_order_release );
		}
		else
		{
			recordDroppedBlocks.fetch_add( 1, std::memory_order_relaxed );
		}
	}
#if defined( __SSE__ ) || defined( _M_X64 ) || defined( _M_IX86 )
	_mm_setcsr( oldCSR );
#endif
#ifndef ID_RETAIL
	if( holdMS != 0 )
	{
		testHoldEndUs.store( Sys_Microseconds() );
	}
	//puncho - DL5a r3 (AXDL5AR-3): the run's block, timed from BeginBlock to here, counted and published at its end
	MixerTiming_Block( ( unsigned int )( Sys_Microseconds() - start ) );
#endif
	inBlock.store( 0, std::memory_order_seq_cst );
}

#endif // USE_SOUND_MIXER
