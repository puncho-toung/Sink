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
//puncho - C3e-C: adapt the engine voice face to the plain mixer's command.
#pragma hdrstop
#include "precompiled.h"
#if defined( USE_SOUND_MIXER )
#include "../snd_local.h"

idCVar s_skipHardwareSets( "s_skipHardwareSets", "0", CVAR_BOOL, "Do all calculation, but skip mixer command updates" );
idCVar s_debugHardware( "s_debugHardware", "0", CVAR_BOOL, "Print a message any time a hardware voice changes" );

// Same law and SDK limit as XA2_SoundVoice.cpp, which this build does not compile.
float SoundFilterFrequency( float cutoffHz, float filterRate )
{
	if( cutoffHz >= 100000.0f )
	{
		return XAUDIO2_MAX_FILTER_FREQUENCY;
	}
	return idMath::ClampFloat( 0.0f, XAUDIO2_MAX_FILTER_FREQUENCY, 1.0f - idMath::Exp( -idMath::TWO_PI * cutoffHz / filterRate ) );
}

idSoundVoice_Mixer::idSoundVoice_Mixer()
{
	memset( &command, 0, sizeof( command ) );
	memset( &leadinView, 0, sizeof( leadinView ) );
	memset( &loopView, 0, sizeof( loopView ) );
	slot = -1;
	startOffsetMS = 0;
	lastOcclusion = 0.0f;
	ClearRoom();	//puncho - R3b3 (R-R3-47)
#ifndef ID_RETAIL
	sampleIds[0] = sampleIds[1] = 0;	//puncho - R3b3 round 3 (C-R3-15, DR-573): not retail
#endif
	noMeter = false;
	started = false;
	//puncho - DL7 (R-DL-12): stock, no air, no fit cached
	lawSerial = 0;
	lawEndpoint = SND_VOICE_LAW_STOCK;
	airLossDb = 0.0f;
	airCoefIn = -1.0f;
	airCoefLoss = 0.0f;
	airCoefOut = 1.0f;
	//puncho - DL7 r2 (AXDL7-1): no kept life, no reclaimed generation
	memset( kept, 0, sizeof( kept ) );	//puncho - DL8b1 (AXDL7R-1): the slot's lives
	reclaimed = 0;
	startSequence = 0;	//puncho - DL8b1 (DR-631): no life yet, no reservation
	reserved = 0;
	phaseMs = 0.0;	//puncho - DL8b2 (AXDL8B1-1): no phase given
	phaseSet = false;
	//puncho - CR3 r2 (AXCR-O-6): no coupled pole, no air, no fit cached
	coupledPoleOn = false;
	coupledOcclusion = 0.0f;
	coupledAirLossDb = 0.0f;
	coupledAirIn = -1.0f;
	coupledAirLoss = 0.0f;
	coupledAirOut = 1.0f;
}

bool idSoundVoice_Mixer::FormatsMatch( const idWaveFile::waveFmt_t& a, const idWaveFile::waveFmt_t& b )
{
	if( a.basic.formatTag != b.basic.formatTag || a.basic.numChannels != b.basic.numChannels
			|| a.basic.blockSize != b.basic.blockSize || a.basic.bitsPerSample != b.basic.bitsPerSample
			|| a.extraSize != b.extraSize )
	{
		return false;
	}
	const size_t extraBytes = Min( ( size_t )a.extraSize, sizeof( a.extra ) );
	return memcmp( &a.extra, &b.extra, extraBytes ) == 0;
}

static void MixerSampleView( const idSoundSample* sample, sndSampleView_t& view )
{
	memset( &view, 0, sizeof( view ) );
	if( sample == NULL || !sample->IsLoaded() || sample->GetView( view ) )
	{
		return;
	}
	const idSoundSample* noise = soundSystemLocal.defaultSample;
	if( sample->MarkNoiseWarning() )
	{
		idLib::Warning( "sound mixer: unsupported sample '%s', playing '%s'", sample->GetName(), noise != NULL ? noise->GetName() : "<no default>" );
	}
	if( noise == NULL || !noise->GetView( view ) )
	{
		memset( &view, 0, sizeof( view ) );
	}
}

void idSoundVoice_Mixer::Create( const idSoundSample* leadinSample, const idSoundSample* loopingSample )
{
	// CO-10: an intervening fence may publish OFF; it must still carry the old views.
	assert( command.state == SND_VOICE_OFF );
	command.state = SND_VOICE_OFF;
	started = false;
	noMeter = false;
	reverbSend = 0.0f;
	reclaimed = 0;	//puncho - DL7 r2 (AXDL7-1): a new life's generation is new unless Reclaim sets it after this
	phaseSet = false;	//puncho - DL8b2 (AXDL8B1-1): a new life's phase is its channel's, given before its Start
	ClearRoom();	//puncho - R3b3 (R-R3-47): no room metadata from the slot's old life
	//puncho - R3b3 round 2 (AXR3b3S-7): the capture's sample id, as the candidate's: the name hash of the sample a
	// start lies in (the loop, or the leadin without one). Round 3 (C-R3-15, DR-573): not retail
#ifndef ID_RETAIL
	sampleIds[0] = ( leadinSample != NULL ) ? idStr::Hash( leadinSample->GetName() ) : 0;
	sampleIds[1] = ( loopingSample != NULL ) ? idStr::Hash( loopingSample->GetName() ) : sampleIds[0];
#endif
	MixerSampleView( leadinSample, leadinView );
	if( loopingSample != NULL && loopingSample == leadinSample )
	{
		loopView = leadinView;	// one warning for a looping shader's single sample
	}
	else
	{
		MixerSampleView( loopingSample, loopView );
	}
	if( leadinView.format != SND_SAMPLE_NONE && loopView.format != SND_SAMPLE_NONE &&
		( loopView.format != leadinView.format || loopView.channels != leadinView.channels ) )
	{
		idLib::Warning( "Leadin/looping format mismatch: %s & %s", leadinSample->GetName(), loopingSample->GetName() );
		memset( &loopView, 0, sizeof( loopView ) );
	}
}

void idSoundVoice_Mixer::Start( int offsetMS, int ssFlags )
{
#if defined( _DEBUG )
	soundSystemLocal.hardware.AssertOutsideSampleFree();
#endif
	assert( idLib::IsMainThread() );
	assert( offsetMS >= 0 );
	startOffsetMS = offsetMS;
	if( leadinView.format == SND_SAMPLE_NONE )
	{
		return;
	}
	//puncho start - DL8b1 (AXDL5B-4): under the energy law (the pair the channel set before this start) a re-admitted
	// virtual voice begins where its cursor would stand had it played throughout, at this pitch (snd_distance.h's
	// SndDistance_StartAt); the stock law keeps the inherited millisecond conversion, its commands the A/B baseline
	const bool loop = loopView.format != SND_SAMPLE_NONE && loopView.numFrames != 0;
	unsigned int startFrame = 0;
	bool startInLoop = false;
	bool pastEnd = false;
	//puncho - DL8b2 (AXDL8B1-1): with the channel's phase given (SetPhase), where it stands: every interval at the pitch in
	// force over it, the start's offset at unity (19 s at unity then 10 ms at .985: loop frame 434 of 44,100, not 31,965)
	const bool phaseGiven = phaseSet;
	phaseSet = false;
	if( lawEndpoint == SND_VOICE_LAW_ENERGY && phaseGiven )
	{
		pastEnd = !SndDistance_StartAtPhase( phaseMs, leadinView.numFrames, ( int )leadinView.rate, loop ? loopView.numFrames : 0,
											 ( int )loopView.rate, startFrame, startInLoop );
	}
	else if( lawEndpoint == SND_VOICE_LAW_ENERGY )
	{
		pastEnd = !SndDistance_StartAt( offsetMS, Min( pitch, 4.0f ), leadinView.numFrames, ( int )leadinView.rate,
										loop ? loopView.numFrames : 0, ( int )loopView.rate, startFrame, startInLoop );
	}
	else
	{
		startFrame = MsecToSamples( offsetMS, leadinView.rate );
		if( startFrame >= ( unsigned int )leadinView.numFrames )
		{
			pastEnd = !loop;
			if( loop )
			{
				startFrame = MsecToSamples( offsetMS - SamplesToMsec( leadinView.numFrames, leadinView.rate ), loopView.rate ) % loopView.numFrames;
				startInLoop = true;
			}
		}
	}
	//puncho - DL8b1 (AXDL7R-3): past a one-shot's end by the world's clock: a fresh start is refused as before, but a
	// reclaimed life (a pitch below 1 can leave the mixer short of the end: 661.5 of 1,323 frames at 35 ms) publishes PLAY
	// with its kept generation and its end as the start frame: the consumer holding that generation keeps its cursor,
	// and a fresh one treats the start as ended (snd_voice.cpp's SndVoice_Start)
	if( pastEnd )
	{
		if( reclaimed == 0 )
		{
			return;
		}
		startFrame = ( unsigned int )leadinView.numFrames;
		startInLoop = false;
	}
	//puncho end

	command.leadin = leadinView;
	command.loop = loopView;
	command.startFrame = startFrame;
	command.startInLoop = startInLoop;
	command.flags = ( ssFlags & ( SSF_GLOBAL | SSF_VO | SSF_MUSIC ) ) != 0 ? SND_VOICEFLAG_PROTECTED : 0;
	command.echoWeight = 0;		//puncho - TE4: was the reserved byte's clear; Update below commits the weight
	//puncho - DL7 r2 (AXDL7-1): a reclaimed life keeps the generation the mixer may still be playing on this slot
	command.generation = ( reclaimed != 0 ) ? reclaimed : soundSystemLocal.hardware.NextGeneration();
	//puncho - DL8b1 (DR-631): a new life's first publication on this slot is the next one; a reclaimed life keeps its own
	if( reclaimed == 0 )
	{
		startSequence = soundSystemLocal.hardware.link.Published() + 1u;
	}
	reclaimed = 0;
	command.state = SND_VOICE_PLAY;
	noMeter = ( ssFlags & SSF_NO_FLICKER ) != 0;
	started = true;
	command.dryGain = 0.0f;
	command.earlyPlace = 0;		//puncho - PB5r1 (AXPB5M-2): no early correction of the slot's old life
	memset( command.matrix, 0, sizeof( command.matrix ) );
	//puncho - DL6 (R-DL-11, AXDLS3-3): a start's law pair is stock until DL7 fills it; the old life's pair stayed on its
	// OFF command until here, so a fence publishing between them carried the outgoing tag
	command.lawEndpoint = SND_VOICE_LAW_STOCK;
	command.lawSerial = 0;
	//puncho - DL7 (R-DL-12): Update below commits the pair the channel set with these targets (none committed under
	// s_skipHardwareSets, which leaves the start's stock pair with its zero gains)
	Update();
	if( s_debugHardware.GetBool() )
	{
		//puncho - DL8b2 (AXDL8B1-1): the frame it begins at, of the sample it begins in, and the phase an energy start took
		// (-1: none, the age's conversion)
		idLib::Printf( "%dms: mixer slot %d generation %u starting @ %dms, frame %d of %d%s, phase %.1f ms\n", Sys_Milliseconds(), slot,
					   command.generation, offsetMS, command.startFrame, startInLoop ? loopView.numFrames : leadinView.numFrames,
					   startInLoop ? " (loop)" : "", ( lawEndpoint == SND_VOICE_LAW_ENERGY && phaseGiven ) ? phaseMs : -1.0 );
	}
}

void idSoundVoice_Mixer::Stop()
{
	if( command.state != SND_VOICE_OFF )
	{
		command.state = SND_VOICE_OFF;
		//puncho - DL7 (R-DL-12): the stop carries the law it was made under: the pair last set, the world's latch when
		// its admission muted the voice (a switch's stop releases under the switch's law: DL6's 132 frames when either
		// this pair or the outgoing consumed one is energy). Under a law held, the pair already committed
		command.lawEndpoint = lawEndpoint;
		command.lawSerial = lawSerial;
		soundSystemLocal.hardware.NoteStop();
	}
	ClearRoom();	//puncho - R3b3 (R-R3-47)
}

void idSoundVoice_Mixer::Pause()
{
	if( started && command.state == SND_VOICE_PLAY )
	{
		command.state = SND_VOICE_PAUSED;
	}
}

void idSoundVoice_Mixer::UnPause()
{
	if( started && command.state == SND_VOICE_PAUSED )
	{
		command.state = SND_VOICE_PLAY;
	}
}

bool idSoundVoice_Mixer::Update()
{
	// CO-27: before a successful Start the command still belongs to the slot's old life.
	if( !started )
	{
		return false;
	}
	if( s_skipHardwareSets.GetBool() )
	{
		//puncho - R3b3 round 3 (AXR3b3S2-2): the setter moved the zone and stamp but no gain is committed: the stamp
		// goes, so the command left as it was routes nothing (0xff, gains 0), never its old gains into a new zone
		roomEpoch = roomSerial = 0;
		return true;
	}
	float matrix[MAX_CHANNELS_PER_VOICE * MAX_CHANNELS_PER_VOICE] = { 0 };
	const int srcChannels = leadinView.channels;
	CalculateSurround( srcChannels, matrix, 1.0f );
	memset( command.matrix, 0, sizeof( command.matrix ) );
	for( int s = 0; s < srcChannels; s++ )
	{
		for( int o = 0; o < dstChannels; o++ )
		{
			command.matrix[s][o] = matrix[o * srcChannels + s];	// CO-1, CO-26
		}
	}
	command.dryGain = gain;
	command.pitch = Min( pitch, 4.0f );
	lastOcclusion = occlusion;
	command.filterCoef = SoundFilterFrequency( 1000.0f / Max( 0.01f, lastOcclusion ), ( float )SND_MIX_SAMPLE_RATE );
	//puncho - DL7 (R-DL-12): the air the channel set (the energy law and a valid local path only) refits this pole, the
	// one after the own send's tap, so the dry and the coupled send take it and the own send does not; fitted here on
	// the game thread and kept while its inputs hold. No air: the coefficient above, bit for bit
	if( airLossDb > 0.0f )
	{
		if( command.filterCoef != airCoefIn || airLossDb != airCoefLoss )
		{
			airCoefIn = command.filterCoef;
			airCoefLoss = airLossDb;
			airCoefOut = SndDistance_AirPole( command.filterCoef, ( double )airLossDb );
		}
		command.filterCoef = airCoefOut;
	}
	command.sendGain = reverbSend; //puncho - R2c (R-R2-35): always, so the first live publication carries the send
	//puncho - R3b3 (R-R3-47): the room path's own send pre-filter (tap 1) and its coupled send; the slots and any send
	// with no destination are the publication's (R-R3-48). The legacy path keeps its one send, no coupled, no tap
	command.coupledGain = 0.0f;
	command.tap = 0;
	command.earlyPlace = 0;		//puncho - PB5: the legacy send has none
	command.echoWeight = 0;		//puncho - TE4: nor any echo weight
	command.coupledPole = 0;	//puncho - CR3 r2 (AXCR-O-6): nor a coupled send's own pole (0 in both, the bytes as before)
	command.coupledFilterCoef = 0.0f;
	if( roomMode )
	{
		command.sendGain = roomSource;
		command.coupledGain = roomCoupled;
		command.tap = 1;
		command.earlyPlace = SndVoice_PlaceQ( roomEarlyPlace );	//puncho - PB5: the own send's early correction
		command.echoWeight = SndVoice_EchoQ( roomEchoWeight );	//puncho - TE4: its weight in the traced echoes
		//puncho start - CR3 r2 (AXCR-O-6, DR-777): the coupled send's own pole, fitted as the dry's above (its stock law, then
		// its route's air), taken by the mixer from the tap ahead of the dry's pole while a coupled send plays (a send ramping
		// out of it keeps the pole's last coefficient in the mixer)
		if( coupledPoleOn && roomCoupled > 0.0f )
		{
			float coef = SoundFilterFrequency( 1000.0f / Max( 0.01f, coupledOcclusion ), ( float )SND_MIX_SAMPLE_RATE );
			if( coupledAirLossDb > 0.0f )
			{
				if( coef != coupledAirIn || coupledAirLossDb != coupledAirLoss )
				{
					coupledAirIn = coef;
					coupledAirLoss = coupledAirLossDb;
					coupledAirOut = SndDistance_AirPole( coef, ( double )coupledAirLossDb );
				}
				coef = coupledAirOut;
			}
			// only where it differs from the dry's (a leg's filter on the dry): equal, the dry's pole is the send's own, so the
			// send stays the dry's filtered sum (build 179's bit for bit) and the mixer runs no second pole (about 1.1 us a block)
			command.coupledPole = ( coef != command.filterCoef ) ? 1 : 0;
			command.coupledFilterCoef = ( command.coupledPole != 0 ) ? coef : 0.0f;
		}
		//puncho end
	}
	//puncho - DL7 (R-DL-12, the DL6 handoff): the pair these targets were set under (DL4a's latch), committed with them;
	// a fence's copy of the command keeps it
	command.lawEndpoint = lawEndpoint;
	command.lawSerial = lawSerial;
	return true;
}

void idSoundVoice_Mixer::SetReverbSend( float s )
{
	reverbSend = s;
	ClearRoom();	//puncho - R3b3 (R-R3-47): the legacy send clears the room path's metadata
}

void idSoundVoice_Mixer::SetRoomSends( int sourceZone, float source, float coupled, unsigned int epoch, unsigned int serial,
									   bool wetOnly, float earlyPlace, float echoWeight, int coupledZone )
{
	roomEarlyPlace = earlyPlace;	//puncho - PB5
	roomEchoWeight = echoWeight;	//puncho - TE4
	roomSource = source;
	roomCoupled = coupled;
	roomSourceZone = sourceZone;
	roomCoupledZone = coupledZone;	//puncho - NPE
	roomEpoch = epoch;		//puncho - R3b3 round 2 (AXR3b3S-3, AXR3b3S-2)
	roomSerial = serial;
	roomDrySilent = wetOnly;
	roomMode = true;
}

//puncho - R3b3 round 3 (AXR3b3S2-1): an armed channel's eligible record not current: room mode with no zone, no send
// and no stamp, so every publication, fence copies too, routes nothing; the wet-only mark cleared as the legacy send
// clears it (the dry is the legacy test's)
void idSoundVoice_Mixer::MuteRoomSends()
{
	ClearRoom();
	roomMode = true;
}

//puncho - R3b3 round 2 (AXR3b3S-3): every clear of the room metadata, the stamp and the wet-only mark with it
void idSoundVoice_Mixer::ClearRoom()
{
	roomSource = roomCoupled = 0.0f;
	roomEarlyPlace = 0.0f;	//puncho - PB5
	roomEchoWeight = 0.0f;	//puncho - TE4
	roomSourceZone = -1;
	roomCoupledZone = -1;	//puncho - NPE
	roomEpoch = roomSerial = 0;
	roomMode = false;
	roomDrySilent = false;
}

float idSoundVoice_Mixer::GetAmplitude()
{
	if( !started )
	{
		return 0.0f;
	}
	if( noMeter )
	{
		return 1.0f;
	}
	const sndMixVoiceStatus_t& status = soundSystemLocal.hardware.GetStatus().voices[slot];
	return status.generation == command.generation ? status.rms : 0.0f;
}

//puncho start - DL7 r2 (AXDL7-1, snd_distance.h's sndDistanceKept_t): a channel's Mute, before FreeVoice stops this
// voice: the slot keeps the play instance leaving it (its generation while it plays, the serial of its last commit and
// the latch Mute set), unless the slot holds an open record already
void idSoundVoice_Mixer::Keep( const sndDistanceKept_t& life )
{
	assert( !idParallelJobList::InsideJob() );	// the game thread's overriding sound mutes a channel too ( FreeVoice )
	sndDistanceKept_t stopping = life;
	stopping.generation = ( started && command.state == SND_VOICE_PLAY ) ? command.generation : 0;
	stopping.lifeSerial = command.lawSerial;
	stopping.stopSerial = lawSerial;
	stopping.first = startSequence;	//puncho - DL8b1 (DR-631); and Stop keeps it beside the slot's other lives (AXDL7R-1)
	const idSoundHardware_Mixer& hw = soundSystemLocal.hardware;
	SndDistanceKept_Stop( kept, stopping, hw.link.Published(), hw.link.Acknowledged() );
}

// a winner without a voice, before AllocateVoice: the free slot whose open record is its own play instance, with a law
// switch since that life's last commit, taken out of the free ring and Created for the samples; Start then gives it
// the kept generation. NULL: none (AllocateVoice as before), or no voice can be allocated now
//puncho - DL8b1 (DR-631, DR-632): the slot is the one the world's pass reserved for this winner (Reserve; every claim
// is found there, before any winner's update), its record found again: a winner whose samples changed since (the noise
// in place of a missing sample) claims nothing and takes a new voice
idSoundVoice* idSoundVoice_Mixer::Reclaim( const sndDistanceKept_t& winner, const unsigned int serial,
		const idSoundSample* leadinSample, const idSoundSample* loopingSample )
{
	assert( idLib::IsMainThread() );
	idSoundHardware_Mixer& hw = soundSystemLocal.hardware;
	if( leadinSample == NULL || winner.identity == 0 || !hw.sink.IsOpen() || hw.gate.load( std::memory_order_seq_cst ) != 0 )
	{
		return NULL;
	}
	const unsigned long long published = hw.link.Published();
	const unsigned long long acknowledged = hw.link.Acknowledged();
	for( int k = 0; k < hw.freeCount; k++ )
	{
		idSoundVoice* const voice = &hw.voices[hw.freeSlots[( hw.freeHead + k ) % SND_MIX_MAX_VOICES]];
		idSoundVoice_Mixer& mixerVoice = *voice;
		if( mixerVoice.reserved != winner.identity )
		{
			continue;
		}
		mixerVoice.reserved = 0;
		const int record = SndDistanceKept_Find( mixerVoice.kept, winner, serial, published, acknowledged );
		if( record < 0 )
		{
			return NULL;
		}
		SndDistanceKept_Take( hw.freeSlots, SND_MIX_MAX_VOICES, hw.freeHead, hw.freeCount, k );
		const unsigned int generation = mixerVoice.kept[record].generation;
		const unsigned long long first = mixerVoice.kept[record].first;
		memset( &mixerVoice.kept[record], 0, sizeof( mixerVoice.kept[record] ) );
		mixerVoice.Create( leadinSample, loopingSample );
		mixerVoice.reclaimed = generation;
		mixerVoice.startSequence = first;
		if( s_debugHardware.GetBool() )
		{
			idLib::Printf( "%dms: mixer slot %d generation %u reclaimed (published %llu, acknowledged %llu)\n", Sys_Milliseconds(),
						   mixerVoice.slot, generation, published, acknowledged );
		}
		return voice;
	}
	return NULL;
}
//puncho end

//puncho start - DL8b1 (DR-631, DR-632: the changing ranks): the world's pass, a winner without a voice. Its claimed
// record, the latest stop over every slot (SndDistanceKept_Find): on a free slot, reserved for it (1, as again for a
// slot already reserved for it); on a slot whose current life is provisional (no publication of it there acknowledged:
// an entrant the switch put there, which the mixer may never have played), that voice as holder (2) for the world to
// mute and ask again; any other slot, a slot another winner reserved, or no claim: 0 (a new voice in its update)
int idSoundVoice_Mixer::Reserve( const sndDistanceKept_t& winner, const unsigned int serial, idSoundVoice*& holder )
{
	assert( idLib::IsMainThread() );
	holder = NULL;
	idSoundHardware_Mixer& hw = soundSystemLocal.hardware;
	if( winner.identity == 0 || !hw.sink.IsOpen() || hw.gate.load( std::memory_order_seq_cst ) != 0 )
	{
		return 0;
	}
	const unsigned long long published = hw.link.Published();
	const unsigned long long acknowledged = hw.link.Acknowledged();
	int slot = -1;
	unsigned long long since = 0;
	for( int s = 0; s < SND_MIX_MAX_VOICES; s++ )
	{
		const idSoundVoice_Mixer& candidate = hw.voices[s];
		const int record = SndDistanceKept_Find( candidate.kept, winner, serial, published, acknowledged );
		if( record >= 0 && ( slot < 0 || candidate.kept[record].since > since ) )
		{
			slot = s;
			since = candidate.kept[record].since;
		}
	}
	if( slot < 0 )
	{
		return 0;
	}
	idSoundVoice_Mixer& mixerVoice = hw.voices[slot];
	for( int k = 0; k < hw.freeCount; k++ )
	{
		if( hw.freeSlots[( hw.freeHead + k ) % SND_MIX_MAX_VOICES] != slot )
		{
			continue;
		}
		if( mixerVoice.reserved != 0 && mixerVoice.reserved != winner.identity )
		{
			return 0;
		}
		mixerVoice.reserved = winner.identity;
		return 1;
	}
	if( !mixerVoice.started || SndDistanceKept_Provisional( mixerVoice.startSequence, acknowledged ) )
	{
		holder = &hw.voices[slot];
		return 2;
	}
	return 0;
}

void idSoundVoice_Mixer::Unreserve()
{
	assert( idLib::IsMainThread() );
	idSoundHardware_Mixer& hw = soundSystemLocal.hardware;
	for( int s = 0; s < SND_MIX_MAX_VOICES; s++ )
	{
		idSoundVoice_Mixer& mixerVoice = hw.voices[s];
		mixerVoice.reserved = 0;
	}
}
//puncho end

#endif // USE_SOUND_MIXER
