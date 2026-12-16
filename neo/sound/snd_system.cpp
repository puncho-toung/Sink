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
#include "precompiled.h"
#pragma hdrstop

#include "snd_local.h"
#include "snd_acoustics.h"	//puncho - SB3-T: the command and Render's log hook
#include "snd_convolver.h"	//puncho - C1-K (WP-C1 R-C1-17): the s_convSelfTest command
#if defined( USE_SOUND_MIXER )
#include "snd_energyOverrides.h"	//puncho - DLE5 (R-DLE-6, R-DLE-7): the definition sidecar's codec and save
#endif

idCVar s_noSound( "s_noSound", "0", CVAR_BOOL, "1: closes the sound device, loads no sound files and starts no sounds; 0 opens it again" );

#ifdef ID_RETAIL
	idCVar s_useCompression( "s_useCompression", "1", CVAR_BOOL, "Use compressed sound files (mp3/xma)" );
	idCVar s_playDefaultSound( "s_playDefaultSound", "0", CVAR_BOOL, "play a beep for missing sounds" );
	idCVar s_maxSamples( "s_maxSamples", "5", CVAR_INTEGER, "the first samples of a sound shader that are loaded; the rest are left out and never play; 0 loads all" );
#else
	idCVar s_useCompression( "s_useCompression", "1", CVAR_BOOL, "Use compressed sound files (mp3/xma)" );
	idCVar s_playDefaultSound( "s_playDefaultSound", "1", CVAR_BOOL, "play a beep for missing sounds" );
	idCVar s_maxSamples( "s_maxSamples", "5", CVAR_INTEGER, "the first samples of a sound shader that are loaded; the rest are left out and never play; 0 loads all" );
#endif

idCVar preLoad_Samples( "preLoad_Samples", "1", CVAR_SYSTEM | CVAR_BOOL, "preload samples during beginlevelload" );

idSoundSystemLocal soundSystemLocal;
idSoundSystem* soundSystem = &soundSystemLocal;

/*
================================================================================================

idSoundSystemLocal

================================================================================================
*/

/*
========================
TestSound_f

This is called from the main thread.
========================
*/
void TestSound_f( const idCmdArgs& args )
{
	if( args.Argc() != 2 )
	{
		idLib::Printf( "Usage: testSound <file>\n" );
		return;
	}
	if( soundSystemLocal.currentSoundWorld )
	{
		soundSystemLocal.currentSoundWorld->PlayShaderDirectly( args.Argv( 1 ) );
	}
}

/*
========================
RestartSound_f
========================
*/
void RestartSound_f( const idCmdArgs& args )
{
	soundSystemLocal.Restart();
}

/*
========================
ListSamples_f

========================
*/
void ListSamples_f( const idCmdArgs& args )
{
	idLib::Printf( "Sound samples\n-------------\n" );
	int totSize = 0;
	for( int i = 0; i < soundSystemLocal.samples.Num(); i++ )
	{
		idLib::Printf( "%05dkb\t%s\n", soundSystemLocal.samples[ i ]->BufferSize() / 1024, soundSystemLocal.samples[ i ]->GetName() );
		totSize += soundSystemLocal.samples[ i ]->BufferSize();
	}
	idLib::Printf( "--------------------------\n" );
	idLib::Printf( "%05dkb total size\n", totSize / 1024 );
}

/*
========================
ReloadSounds_Changed

Whether the file LoadResource would read for this sample is another one than it holds. Only files on disk count: the
packed resources do not change under a running game. An Ogg sample keeps no file time, so it always counts as changed
========================
*/
static bool ReloadSounds_Changed( const idSoundSample* sample )
{
	extern idCVar sys_lang;
	static const char* const extensions[3] = { ".msadpcm", ".wav", ".ogg" };		// LoadResource's order
	for( int i = 0; i < 2; i++ )
	{
		idStrStatic< MAX_OSPATH > name = sample->GetName();
		if( i == 0 && !name.Replace( "/vo/", va( "/vo/%s/", sys_lang.GetString() ) ) )
		{
			continue;
		}
		for( int e = 0; e < 3; e++ )
		{
			if( e != 1 && !s_useCompression.GetBool() )
			{
				continue;
			}
			ID_TIME_T fileTime = FILE_NOT_FOUND_TIMESTAMP;
			fileSystem->ReadFile( va( "%s%s", name.c_str(), extensions[e] ), NULL, &fileTime );
			if( fileTime != FILE_NOT_FOUND_TIMESTAMP && fileTime != 0 )
			{
				return fileTime != sample->GetTimestamp();
			}
		}
	}
	return false;
}

/*
========================
ReloadSounds_f

A sample stays as it was first read for the whole session, and no declaration reload reads it again: this does, for each
sound file changed since. A voice playing one goes on with the new file
========================
*/
static void ReloadSounds_f( const idCmdArgs& args )
{
	if( s_noSound.GetBool() )
	{
		idLib::Printf( "reloadSounds: s_noSound is 1, nothing is read\n" );
		return;
	}
	const idSoundShader* shader = NULL;
	if( args.Argc() > 1 )
	{
		shader = declManager->FindSound( args.Argv( 1 ), false );
		if( shader == NULL )
		{
			idLib::Printf( "reloadSounds: no sound shader '%s'\n", args.Argv( 1 ) );
			return;
		}
	}
	int looked = 0;
	int changed = 0;
	for( int i = 0; i < soundSystemLocal.samples.Num(); i++ )
	{
		idSoundSample* const sample = soundSystemLocal.samples[i];
		bool wanted = sample->IsLoaded() && shader == NULL;
		for( int s = 0; shader != NULL && s < shader->GetNumSounds() && !wanted; s++ )
		{
			wanted = sample->IsLoaded() && idStr::Cmp( shader->GetSound( s ), sample->GetName() ) == 0;
		}
		if( !wanted )
		{
			continue;
		}
		looked++;
		if( ReloadSounds_Changed( sample ) )
		{
			sample->LoadResource();
			changed++;
		}
	}
	if( shader == NULL || changed > 0 )		// the sound editor asks before every preview
	{
		idLib::Printf( "reloadSounds: %d of %d loaded sound files read again\n", changed, looked );
	}
}

/*
========================
SmoothSelfTest_Line
========================
*/
static void SmoothSelfTest_Line( int& lines, int& fails, const bool pass, const char* what )
{
	idLib::Printf( "%s  %s\n", pass ? "pass" : "FAIL", what );
	lines++;
	if( !pass )
	{
		fails++;
	}
}

/*
========================
SmoothSelfTest_f

//puncho - R-E6-25 (SEAMS D-12): pure checks of WP-E6+, one line each. The listener lines run on a scratch world that is
never played. No pan-law line: the pan law is compiled out (DR-81)
========================
*/
static void SmoothSelfTest_f( const idCmdArgs& args )
{
	extern idCVar s_lockListener;
	extern idCVar s_smoothCutDistance;
	int lines = 0;
	int fails = 0;

	// R-E6-2: snap, the fraction, the cap, the move, the arrival
	const soundSmoothParms_t noCap = { 0.0f, SMOOTH_NO_CAP, 0.0f };
	const soundSmoothParms_t capped = { 0.0f, 2.0f, 0.0f };
	const soundSmoothParms_t still = { 0.0f, 0.0f, 0.0f };
	const soundSmoothParms_t arriving = { 0.0f, SMOOTH_NO_CAP, 0.05f };
	idSoundSmooth s;
	memset( &s, 0, sizeof( s ) );
	s.Step( 10.0f, 0.5f, noCap, false );
	SmoothSelfTest_Line( lines, fails, s.valid && s.value == 10.0f, "R-E6-2 (1) a smoother not yet valid snaps to its target" );
	s.Step( 0.0f, 0.5f, noCap, true );
	SmoothSelfTest_Line( lines, fails, s.value == 0.0f, "R-E6-2 (1) snap = true lands on the target" );
	s.Step( 10.0f, 0.5f, noCap, false );
	SmoothSelfTest_Line( lines, fails, s.value == 5.0f, "R-E6-2 (2) alpha 0.5 with no cap moves half the gap" );
	s.Snap( 0.0f );
	s.Step( 10.0f, 1.0f, capped, false );
	const bool capUp = ( s.value == 2.0f );
	s.Snap( 0.0f );
	s.Step( -10.0f, 1.0f, capped, false );
	SmoothSelfTest_Line( lines, fails, capUp && s.value == -2.0f, "R-E6-2 (3) maxStep 2 cuts a step of 10 to 2, both ways" );
	s.Snap( 0.0f );
	s.Step( 10.0f, 0.5f, capped, false );
	SmoothSelfTest_Line( lines, fails, s.value == 2.0f, "R-E6-2 (2) before (3): alpha 0.5 of a gap of 10 is 5, cut to 2 (capping first would give 1)" );
	s.Snap( 0.0f );
	s.Step( 10.0f, 1.0f, still, false );
	SmoothSelfTest_Line( lines, fails, s.value == 0.0f, "R-E6-2 (3) maxStep 0 does not move" );
	s.Snap( 0.0f );
	s.Step( 0.08f, 0.5f, arriving, false );
	SmoothSelfTest_Line( lines, fails, s.value == 0.08f, "R-E6-2 (5) within arrive after the move, the value lands on the target" );
	s.Invalidate();
	s.Step( -3.0f, 0.5f, noCap, false );
	SmoothSelfTest_Line( lines, fails, s.value == -3.0f, "R-E6-2 Invalidate makes the next step snap" );

	// R-E6-36: a linear ramp of 60 over 40 ms in steps of 10 ms is alpha 1 and maxStep 60 * 10 / 40 = 15
	soundSmoothParms_t ramp = { 0.0f, 60.0f * 10.0f / 40.0f, 0.05f };
	s.Snap( 0.0f );
	s.Step( -60.0f, 1.0f, ramp, false );
	const bool rampFirst = ( s.value == -15.0f );
	for( int i = 0; i < 3; i++ )
	{
		s.Step( -60.0f, 1.0f, ramp, false );
	}
	SmoothSelfTest_Line( lines, fails, rampFirst && s.value == -60.0f, "R-E6-36 a ramp moves exactly maxStep per step and lands at its end" );
	ramp.maxStep = 60.0f * 0.0f / 40.0f;
	s.Snap( 0.0f );
	s.Step( -60.0f, 1.0f, ramp, false );
	const bool rampStill = ( s.value == 0.0f );
	s.Step( -60.0f, 1.0f, ramp, true );
	SmoothSelfTest_Line( lines, fails, rampStill && s.value == -60.0f, "R-E6-36 dtMs 0 gives maxStep 0, no move; snap still snaps" );

	// Alpha's limits
	const float alpha = idSoundSmooth::Alpha( 10.0f, 60.0f );
	SmoothSelfTest_Line( lines, fails, idSoundSmooth::Alpha( 10.0f, 0.0f ) == 1.0f && idSoundSmooth::Alpha( 10.0f, -5.0f ) == 1.0f,
						 "Alpha is 1 when tauMs <= 0" );
	SmoothSelfTest_Line( lines, fails, idSoundSmooth::Alpha( 0.0f, 60.0f ) == 0.0f && idSoundSmooth::Alpha( -1.0f, 60.0f ) == 0.0f,
						 "Alpha is 0 when dtMs <= 0" );
	SmoothSelfTest_Line( lines, fails, idMath::Fabs( alpha - 0.153518f ) <= 0.00001f, va( "Alpha( 10, 60 ) = 1 - exp( -1/6 ) = %.6f (0.153518)", alpha ) );

	// R-E6-6, R-E6-8, R-E6-19 on a scratch world: no render world, so every placement is in area 0
	if( s_lockListener.GetBool() )
	{
		SmoothSelfTest_Line( lines, fails, false, "R-E6-6, R-E6-8, R-E6-19: s_lockListener is set, the listener lines cannot run" );
	}
	else
	{
		idSoundWorldLocal* scratch = new( TAG_AUDIO ) idSoundWorldLocal;
		scratch->ClearAllSoundEmitters();
		scratch->ListenerCut( LCUT_RESPAWN );
		SmoothSelfTest_Line( lines, fails, scratch->cutPending == 0 && scratch->cutHeld == LCUT_RESPAWN,
							 "R-E6-6 a reason raised after a clear waits for the first placement" );
		scratch->PlaceListener( vec3_origin, mat3_identity, 1 );
		SmoothSelfTest_Line( lines, fails, scratch->cutPending == ( LCUT_LOAD | LCUT_RESPAWN ) && scratch->cutHeld == 0 && !scratch->cutOnNextPlace,
							 "R-E6-6 the first placement after a clear is one cut: LCUT_LOAD with the held reasons" );
		scratch->cutPending = 0;	// stands in for the update that consumes the cut
		// the net's distance as set: half of it is no cut, twice it is
		const float cutDistance = Max( 1.0f, s_smoothCutDistance.GetFloat() );
		scratch->PlaceListener( idVec3( 0.5f * cutDistance, 0.0f, 0.0f ), mat3_identity, 1 );
		const bool shortMove = ( scratch->cutPending == 0 );
		scratch->PlaceListener( idVec3( 2.5f * cutDistance, 0.0f, 0.0f ), mat3_identity, 1 );
		SmoothSelfTest_Line( lines, fails, shortMove && scratch->cutPending == LCUT_DISTANCE,
							 va( "R-E6-8 with s_smoothCutDistance %g: a move of half of it is no cut, a move of twice it is LCUT_DISTANCE", cutDistance ) );
		scratch->lastValidListenerArea = 3;
		scratch->listenerAreaHeld = true;
		scratch->areaFade.Fade( DB_SILENCE, 250, scratch->GetSoundTime() );
		scratch->ClearAllSoundEmitters();
		SmoothSelfTest_Line( lines, fails, scratch->lastValidListenerArea == -1 && !scratch->listenerAreaHeld && scratch->areaFade.fadeEndVolume == 0.0f && scratch->areaFade.fadeEndTime == 0,
							 "R-E6-19 a clear holds no area of the old map and clears areaFade" );
		delete scratch;
	}

	// R-E6-20: distance the outer loop, nearest first; +z, -z, +x, -x, +y, -y for each
	const idVec3 retryDirections[6] = { idVec3( 0.0f, 0.0f, 1.0f ), idVec3( 0.0f, 0.0f, -1.0f ), idVec3( 1.0f, 0.0f, 0.0f ),
										idVec3( -1.0f, 0.0f, 0.0f ), idVec3( 0.0f, 1.0f, 0.0f ), idVec3( 0.0f, -1.0f, 0.0f )
									  };
	bool retryOrder = ( SOUND_SOLID_RETRIES == 18 );
	for( int i = 0; i < SOUND_SOLID_RETRIES && retryOrder; i++ )
	{
		retryOrder = ( soundSolidRetryOffsets[i] == retryDirections[i % 6] * ( float )( 8 << ( i / 6 ) ) );
	}
	SmoothSelfTest_Line( lines, fails, retryOrder, "R-E6-20 18 retries: 8, 16, 32 units, each +z -z +x -x +y -y" );

#if !defined(USE_OPENAL) && defined(_MSC_VER)
	//puncho - R-E6-39 (DR-117, DR-201, DR-203): the one-pole filter runs at SND_MIX_SAMPLE_RATE for every sample rate.
	// The suit's 0.5 is a 2,000 Hz cutoff (coefficient 0.2479); occlusion 0 opens exactly, 99,999 Hz does not.
	const float mixRate = ( float )SND_MIX_SAMPLE_RATE;
	const int sampleRates[3] = { 11025, 22050, 44100 };
	for( int i = 0; i < 3; i++ )
	{
		const float suit = SoundFilterFrequency( 1000.0f / 0.5f, mixRate );
		const bool opens = SoundFilterFrequency( 1000.0f / Max( 0.01f, 0.0f ), mixRate ) == XAUDIO2_MAX_FILTER_FREQUENCY;
		const bool below = SoundFilterFrequency( 100000.0f - 1.0f, mixRate ) < XAUDIO2_MAX_FILTER_FREQUENCY;
		SmoothSelfTest_Line( lines, fails, idMath::Fabs( suit - 0.2479f ) <= 0.00005f && opens && below,
							 va( "R-E6-39 a %d Hz sample, filtered at SND_MIX_SAMPLE_RATE %d: 2,000 Hz gives %.4f (0.2479); occlusion 0 opens exactly; %g Hz is not open",
								 sampleRates[i], SND_MIX_SAMPLE_RATE, suit, 100000.0f - 1.0f ) );
	}

	// R-E6-15: everything XAudio2 bakes into a source voice must match; the rate may differ
	idWaveFile::waveFmt_t a;
	memset( &a, 0, sizeof( a ) );
	a.basic.formatTag = idWaveFile::FORMAT_PCM;
	a.basic.numChannels = 1;
	a.basic.samplesPerSec = 22050;
	a.basic.avgBytesPerSec = 44100;
	a.basic.blockSize = 2;
	a.basic.bitsPerSample = 16;
	idWaveFile::waveFmt_t b = a;
	b.basic.samplesPerSec = 44100;
	b.basic.avgBytesPerSec = 88200;
	SmoothSelfTest_Line( lines, fails, idSoundVoice::FormatsMatch( a, b ), "R-E6-15 another rate matches" );
	b = a;
	b.basic.formatTag = idWaveFile::FORMAT_ADPCM;
	SmoothSelfTest_Line( lines, fails, !idSoundVoice::FormatsMatch( a, b ), "R-E6-15 another format tag does not match" );
	b = a;
	b.basic.numChannels = 2;
	SmoothSelfTest_Line( lines, fails, !idSoundVoice::FormatsMatch( a, b ), "R-E6-15 another channel count does not match" );
	b = a;
	b.basic.blockSize = 4;
	SmoothSelfTest_Line( lines, fails, !idSoundVoice::FormatsMatch( a, b ), "R-E6-15 another block size does not match" );
	b = a;
	b.basic.bitsPerSample = 8;
	SmoothSelfTest_Line( lines, fails, !idSoundVoice::FormatsMatch( a, b ), "R-E6-15 another sample width does not match" );
	b = a;
	b.extraSize = 2;
	SmoothSelfTest_Line( lines, fails, !idSoundVoice::FormatsMatch( a, b ), "R-E6-15 another extra size does not match" );
	a.basic.formatTag = idWaveFile::FORMAT_ADPCM;
	a.extraSize = 2;
	a.extra.adpcm.samplesPerBlock = 1012;
	b = a;
	b.extra.adpcm.samplesPerBlock = 500;
	SmoothSelfTest_Line( lines, fails, !idSoundVoice::FormatsMatch( a, b ), "R-E6-15 other extra bytes within extraSize do not match" );
	b = a;
	b.extra.adpcm.numCoef = 7;
	SmoothSelfTest_Line( lines, fails, idSoundVoice::FormatsMatch( a, b ), "R-E6-15 bytes beyond extraSize are not compared" );
#else
	idLib::Printf( "R-E6-39, R-E6-15: not the XAudio2 build, no lines\n" );
#endif

	idLib::Printf( "s_smoothSelfTest: %d of %d lines pass\n", lines - fails, lines );
}

/*
========================
ConvSelfTest_f

//puncho - C1-K (WP-C1 R-C1-17, A-C1-10): the convolver's own self-test, the same function the standalone program
TOOLS/conv/convtest runs, here under the engine's compiler flags. It takes about 4.7 MB for its moment and about
half a second on the calling thread (C-C1-6); nothing of it runs unless the command is typed.
========================
*/
static void ConvSelfTest_Print( const char* line )
{
	idLib::Printf( "%s\n", line );
}

static void* ConvSelfTest_Alloc( size_t bytes )
{
	return Mem_Alloc16( bytes, TAG_AUDIO );
}

static void ConvSelfTest_Free( void* ptr )
{
	Mem_Free16( ptr );
}

static void ConvSelfTest_f( const idCmdArgs& args )
{
	const int failed = SndConvolver_SelfTest( ConvSelfTest_Print, ConvSelfTest_Alloc, ConvSelfTest_Free );
	idLib::Printf( "s_convSelfTest: %d failed\n", failed );
}

#if defined( USE_SOUND_MIXER )
//puncho - DL2 r4 (DLW-2): the cvar the check's start refuses on; read at map load, so a change needs a reload
extern idCVar s_acoustics;
/*
================================================================================================

	//puncho start - DL2 (R-DL-3, R-DL-4; AXDLS2-2 to -4): the distance law's editor interface and DL's definition rows

================================================================================================
*/

// R-DL-3: DL's presets in metres, immutable, valid for the sound system's lifetime
static const sndEnergyPreset_t soundEnergyPresets[] =
{
	{ "footstep", 20.0f },
	{ "voice", 30.0f },
	{ "gunfire", 60.0f },
	{ "explosion", 120.0f },
	{ "large explosion", 240.0f }
};

const sndEnergyPreset_t* idSoundSystemLocal::GetEnergyPresets( int& count ) const
{
	count = sizeof( soundEnergyPresets ) / sizeof( soundEnergyPresets[0] );
	return soundEnergyPresets;
}

// DL's row for a canonical shader name, any case; 0 absent
float idSoundSystemLocal::DistanceRowM( const char* name ) const
{
	if( distanceRows.Num() == 0 || name == NULL || name[0] == '\0' )
	{
		return 0.0f;
	}
	const int key = distanceRowHash.GenerateKey( name, false );
	for( int i = distanceRowHash.First( key ); i != -1; i = distanceRowHash.Next( i ) )
	{
		if( distanceRows[i].name.Icmp( name ) == 0 )
		{
			return distanceRows[i].metres;
		}
	}
	return 0.0f;
}

// a registered world, and an emitter of it not freed, both found by address alone: a stale pointer is never read
idSoundEmitterLocal* idSoundSystemLocal::FindDistanceEmitter( const idSoundWorld* world, const idSoundEmitter* emitter ) const
{
	for( int i = 0; i < soundWorlds.Num(); i++ )
	{
		if( soundWorlds[i] != world || emitter == NULL )
		{
			continue;
		}
		const idList< idSoundEmitterLocal*, TAG_AUDIO >& emitters = soundWorlds[i]->emitters;
		for( int j = 0; j < emitters.Num(); j++ )
		{
			if( emitters[j] == emitter && !emitters[j]->canFree )
			{
				return emitters[j];
			}
		}
	}
	return NULL;
}

// AXDLS2-2: the emitter's live channel (a stopped one is expired) at an ordinal, or by its nonzero roomState.channelId.
// DL2 r2 (AXDL12-3): a completed allocation (the world's own test at its sound time: a one-shot past its end) is expired
// too, and each live channel takes the current room epoch's identity, as its next attached update would, before its id
// is compared or answered: an id an epoch transition renewed is refused from the transition on
idSoundChannel* idSoundSystemLocal::FindDistanceChannel( const idSoundEmitterLocal* emitter, const uint64 channelId, const int ordinal ) const
{
	const int now = emitter->soundWorld->GetSoundTime();
	const unsigned int epoch = emitter->soundWorld->reverb.RoomSourceEpoch();
	int live = 0;
	for( int i = 0; i < emitter->channels.Num(); i++ )
	{
		idSoundChannel* chan = emitter->channels[i];
		if( chan == NULL || chan->endTime == 1 || chan->soundShader == NULL || chan->CheckForCompletion( now ) )
		{
			continue;
		}
		chan->BindRoomIdentity( epoch );
		if( chan->roomState.channelId == 0 )
		{
			continue;
		}
		if( ( ordinal >= 0 ) ? ( live++ == ordinal ) : ( chan->roomState.channelId == channelId ) )
		{
			return chan;
		}
	}
	return NULL;
}

// R-DL-4: every channel of every registered world, virtual and ownerless ones too: DL's row copied again, resolved.
// DL2 r2 (AXDL12-4): marked unresolved first, so that ResolveDistance's first resolution is the one copy of the row
void idSoundSystemLocal::ResolveDistanceChannels()
{
	for( int i = 0; i < soundWorlds.Num(); i++ )
	{
		const idList< idSoundEmitterLocal*, TAG_AUDIO >& emitters = soundWorlds[i]->emitters;
		for( int j = 0; j < emitters.Num(); j++ )
		{
			for( int k = 0; emitters[j] != NULL && k < emitters[j]->channels.Num(); k++ )
			{
				idSoundChannel* chan = emitters[j]->channels[k];
				chan->distanceResolved = false;
				chan->ResolveDistance();
			}
		}
	}
}

/*
========================
idSoundSystemLocal::QueryDistance

R-DL-3: RAW resolves the layers given, RESOLVED takes a prior result back as it was (a knee not the law's own for its
near and reach is refused), ACQUIRE and CHANNEL read the channel's own resolution, bypass and observations. Each then
evaluates in the given mode at distanceM. False for a refused reference or invalid geometry, the result a safe zero
========================
*/
bool idSoundSystemLocal::QueryDistance( const sndDistanceQuery_t& in, sndDistanceResult_t& out ) const
{
	memset( &out, 0, sizeof( out ) );
	out.layer = SND_DISTANCE_FROM_INFERRED;
	out.attenuationDb = SND_DISTANCE_ZERO_DB;
	out.exactZero = true;
	sndDistanceResolved_t res;
	bool bypass = in.bypass;
	if( in.kind == SND_DISTANCE_QUERY_RAW )
	{
		const float raw[SND_DISTANCE_RAW_LAYERS] = { in.channelM, in.speakerM, DistanceRowM( in.definitionName ), in.shaderM };
		SndDistance_Resolve( in.legacyMinM, in.legacyMaxM, raw, res );
	}
	else if( in.kind == SND_DISTANCE_QUERY_RESOLVED )
	{
		if( in.layer < SND_DISTANCE_FROM_CHANNEL || in.layer > SND_DISTANCE_FROM_INFERRED || in.kneeM != SndDistance_Knee( in.nearM, in.reachM ) )
		{
			return false;
		}
		memset( &res, 0, sizeof( res ) );
		res.legacyMinM = in.legacyMinM;
		res.legacyMaxM = in.legacyMaxM;
		res.nearM = in.nearM;
		res.maxM = in.maxM;
		res.reachM = in.reachM;
		res.kneeM = in.kneeM;
		res.layer = in.layer;
		//puncho - DL2 r2 (AXDL12-5): the prior result's raws and skip mask come back as given; the curve reads neither
		static_assert( sizeof( in.rawM ) == sizeof( res.rawM ), "DL2 r2: four raws" );
		memcpy( res.rawM, in.rawM, sizeof( res.rawM ) );
		res.skippedMask = in.skippedMask;
	}
	else if( in.kind == SND_DISTANCE_QUERY_ACQUIRE || in.kind == SND_DISTANCE_QUERY_CHANNEL )
	{
		const bool acquire = ( in.kind == SND_DISTANCE_QUERY_ACQUIRE );
		const idSoundEmitterLocal* emitter = FindDistanceEmitter( in.world, in.emitter );
		idSoundChannel* chan = NULL;
		if( emitter != NULL && ( !acquire || in.ordinal >= 0 ) )
		{
			chan = FindDistanceChannel( emitter, acquire ? 0 : in.channelId, acquire ? in.ordinal : -1 );
		}
		if( chan == NULL )
		{
			return false;
		}
		if( chan->distanceResolved )
		{
			res = chan->distance;
		}
		else
		{
			chan->ResolveDistanceInto( res );	// a restored channel, on DL's current row (AXDL12-4), until DL3r's restore
		}
		bypass = ( ( chan->parms.soundShaderFlags & SSF_GLOBAL ) != 0 ) || ( emitter->emitterId == emitter->soundWorld->listener.id );
		out.channelId = chan->roomState.channelId;
		out.shader = chan->soundShader;
		out.logicalChannel = chan->logicalChannel;
		out.startTime = chan->startTime;
		out.hasVoice = ( chan->hardwareVoice != NULL );
		out.hasAppliedDry = out.hasVoice;
		out.appliedDryDb = out.hasVoice ? LinearToDB( chan->hardwareVoice->GetGain() ) : 0.0f;
		//puncho - DL4 r2 (AXDL4-10): the dry's path at its world's last gather under the energy law: p (d not occluded or in
		// view), when that gather wrote its route and found one; none unreached (a group's miss, the stock law) or no path
		//puncho - DL4 r3 (AXDL4R-5): and only a finite p, not negative (ShareRoute gives a bad raw length no path as well)
		out.hasPath = !bypass && emitter->soundWorld->distanceLaw == SND_DISTANCE_MODE_ENERGY && chan->routeObserved && !chan->routeNoPath && SndDistance_Finite( chan->routeM ) && chan->routeM >= 0.0f;
		out.pathM = out.hasPath ? chan->routeM : 0.0f;
	}
	else
	{
		return false;
	}
	out.legacyMinM = res.legacyMinM;
	out.legacyMaxM = res.legacyMaxM;
	out.nearM = res.nearM;
	out.maxM = res.maxM;
	out.reachM = res.reachM;
	out.kneeM = res.kneeM;
	memcpy( out.rawM, res.rawM, sizeof( out.rawM ) );
	out.layer = res.layer;
	out.skippedMask = res.skippedMask;
	sndDistanceEval_t eval;
	const bool valid = SndDistance_Evaluate( in.mode, res, in.distanceM, bypass, eval );
	out.amplitude = eval.amplitude;
	out.attenuationDb = eval.db;
	out.exactZero = eval.exactZero;
	out.bypass = eval.bypass;
	return valid;
}

/*
========================
idSoundSystemLocal::RefreshDistance

R-DL-4, AXDLS2-3: every edit is checked before any applies, and a refusal changes nothing. Then each applies in order
(a later edit of a field wins) and one walk resolves every channel of every registered world before the next update.
The caller installs its own game fields (spawnArgs, refSound) only on true, in the same serial turn
========================
*/
bool idSoundSystemLocal::RefreshDistance( const sndDistanceEdit_t* edits, const int count )
{
	if( count < 0 || ( count > 0 && edits == NULL ) )
	{
		return false;
	}
	const int knownFields = SND_DISTANCE_FIELD_VOLUME | SND_DISTANCE_FIELD_NEAR | SND_DISTANCE_FIELD_MAX;
	for( int i = 0; i < count; i++ )
	{
		const sndDistanceEdit_t& edit = edits[i];
		bool ok = ( edit.energy.op == SND_ENERGY_UNCHANGED || edit.energy.op == SND_ENERGY_CLEAR ||
					( edit.energy.op == SND_ENERGY_SET && SndDistance_RawValid( edit.energy.metres ) ) );
		ok = ok && ( edit.fields & ~knownFields ) == 0;
		ok = ok && ( ( edit.fields & SND_DISTANCE_FIELD_VOLUME ) == 0 || SndDistance_Finite( edit.volumeDb ) );
		ok = ok && ( ( edit.fields & SND_DISTANCE_FIELD_NEAR ) == 0 || ( SndDistance_Finite( edit.nearM ) && edit.nearM >= 0.0f ) );
		ok = ok && ( ( edit.fields & SND_DISTANCE_FIELD_MAX ) == 0 || ( SndDistance_Finite( edit.maxM ) && edit.maxM >= 0.0f ) );
		if( edit.target == SND_DISTANCE_EDIT_DEFINITION )
		{
			ok = ok && edit.fields == 0 && edit.definitionName != NULL && edit.definitionName[0] != '\0';
		}
		else if( edit.target == SND_DISTANCE_EDIT_SPEAKER || edit.target == SND_DISTANCE_EDIT_CHANNEL )
		{
			const idSoundEmitterLocal* emitter = FindDistanceEmitter( edit.world, edit.emitter );
			ok = ok && emitter != NULL && ( edit.target == SND_DISTANCE_EDIT_SPEAKER || FindDistanceChannel( emitter, edit.channelId, -1 ) != NULL );
		}
		else
		{
			ok = false;
		}
		if( !ok )
		{
			return false;
		}
	}
	for( int i = 0; i < count; i++ )
	{
		const sndDistanceEdit_t& edit = edits[i];
		if( edit.target != SND_DISTANCE_EDIT_DEFINITION )
		{
			idSoundEmitterLocal* emitter = FindDistanceEmitter( edit.world, edit.emitter );
			if( edit.target == SND_DISTANCE_EDIT_SPEAKER )
			{
				emitter->ApplyDistanceSpeaker( edit );
			}
			else
			{
				FindDistanceChannel( emitter, edit.channelId, -1 )->ApplyDistanceEdit( edit );
			}
			continue;
		}
		if( edit.energy.op == SND_ENERGY_UNCHANGED )
		{
			continue;
		}
		const float metres = ( edit.energy.op == SND_ENERGY_SET ) ? edit.energy.metres : 0.0f;
		const int key = distanceRowHash.GenerateKey( edit.definitionName, false );
		int row = distanceRowHash.First( key );
		while( row != -1 && distanceRows[row].name.Icmp( edit.definitionName ) != 0 )
		{
			row = distanceRowHash.Next( row );
		}
		if( row == -1 && metres > 0.0f )
		{
			row = distanceRows.Append( distanceRow_t() );
			distanceRows[row].name = edit.definitionName;
			distanceRowHash.Add( key, row );
		}
		if( row != -1 )
		{
			distanceRows[row].metres = metres;
		}
	}
	if( count > 0 )
	{
		ResolveDistanceChannels();
	}
	return true;
}

/*
========================
DistanceCheck_f

A-DL-2: s_distanceCheck start [sample] | run | verify | stop, typed by the director in a level, a few frames apart.
Start makes the check's private shaders (in memory, never saved), two loops in the playing world (A beside the
listener, with a voice; B 200 m away, virtual), a third emitter for one-shots and future starts, and a loop in a
private world. Run edits and queries them; verify, after world updates, reads what a parse and a refused batch left
and repeats the batch; stop frees it all. Each check prints one PASS or FAIL line.
DL2 r2: the shaders are implicit decls (AXDL12-1); a teardown elsewhere lets go of the check's emitters and worlds
first, and stop frees what is still held, in any world, as often as typed (AXDL12-2); the game's side of each edit
(loop A's speaker epairs and refSound, loop B's mirrored row) is staged and installed only on a true refresh (AXDL12-7)
========================
*/
struct distanceCheck_t
{
	idSoundWorldLocal*		world;
	idSoundWorldLocal*		other;			// a private world: definition rows cross worlds; wrong-world refusals
	idSoundEmitterLocal*	nearby;			// loop A
	idSoundEmitterLocal*	distant;		// loop B, virtual
	idSoundEmitterLocal*	shots;			// one-shots and later starts beside the listener
	idSoundEmitterLocal*	elsewhere;		// loop B in the private world
	const idSoundShader*	loopA;
	const idSoundShader*	loopB;
	const idSoundShader*	once;
	const idSoundShader*	defaulted;
	const idSoundShader*	zeroMin;		// AXDL12-8: a live 0 / 7 m loop
	const idSoundShader*	restored;		// AXDL12-4: a loop left unresolved as a restore leaves it
	idSoundChannel*			chanA;			// as run found them; outside run compared, never read
	idSoundChannel*			chanB;
	idSoundVoice*			voiceA;
	uint64					idA;
	uint64					idB;
	int						startA;
	int						startB;
	idDict*					speakerArgs;	// the game's side: loop A's speaker epairs, the refSound parsed from them and
	soundShaderParms_t		speakerA;		// the editor's mirror of loop B's row, each installed only on a true refresh
	float					mirrorB;
	unsigned int			soundDigest;	// AXDL12-1: the explicit sound decls' digest before start
	bool					gatherArmed;	// AXDL12-8: the next Render's witness, before the world gathers its ranges
	bool					gatherFlushed;
	int						gatherLayer;
	double					gatherReachM;
	idStr					sample;
	int						lines;
	int						fails;
};
static distanceCheck_t distanceCheck;

static void DistanceCheck_Line( const char* name, const bool pass )
{
	distanceCheck.lines++;
	distanceCheck.fails += pass ? 0 : 1;
	idLib::Printf( "DL2 check %s: %s\n", pass ? "PASS" : "FAIL", name );
}

// AXDL12-1: an implicit decl, in no file, so that reloadDecls never visits it and the content digests skip it.
//puncho - DL2 r3 (AXDL12R-2): the check never defines a sound over an existing one: start refused a fixture name any
// sound decl holds, so a decl found here is refused too, neither parsed nor written
// close false leaves the closing brace to the body
static const idSoundShader* DistanceCheck_Define( const char* name, const char* body, const bool close = true )
{
	const idDecl* decl = declManager->FindDeclWithoutParsing( DECL_SOUND, name, false );
	if( decl != NULL )
	{
		//puncho - DL2 r3 (AXDL12R-2): never over an existing one, the check's own leftovers included
		return NULL;
	}
	// a new name becomes an implicit decl at the end of the list; a decl with no object yet is not the check's
	const int index = declManager->GetNumDecls( DECL_SOUND );
	declManager->FindDeclWithoutParsing( DECL_SOUND, name, true );
	decl = ( declManager->GetNumDecls( DECL_SOUND ) == index + 1 ) ? declManager->DeclByIndex( DECL_SOUND, index, false ) : NULL;
	if( decl == NULL )
	{
		return NULL;
	}
	idDecl* edit = const_cast< idDecl* >( decl );
	if( close )
	{
		edit->SetText( va( "sound %s\n{\n%s\n}\n", name, body ) );
	}
	else
	{
		edit->SetText( va( "sound %s\n{\n%s\n", name, body ) );
	}
	edit->Invalidate();
	edit->EnsureNotPurged();
	return static_cast< const idSoundShader* >( decl );
}

//puncho - DL2 r4 (DLW-1): the reparse step's own writer: it rewrites in place only the two decls this start made
// and the check still holds, so Define's refusal of an existing name is left to every other call
static bool DistanceCheck_Redefine( const idSoundShader* own, const char* body )
{
	if( own == NULL || ( own != distanceCheck.loopA && own != distanceCheck.defaulted ) )
	{
		return false;
	}
	idDecl* edit = const_cast< idDecl* >( static_cast< const idDecl* >( own ) );
	edit->SetText( va( "sound %s\n{\n%s\n}\n", own->GetName(), body ) );
	edit->Invalidate();
	edit->EnsureNotPurged();
	return true;
}

// AXDL12-1: what the multiplayer sound digest hashes (Game_network.cpp's DeclLayerDigests, its layers folded into one):
// every explicit sound decl's index, name and text CRC. Every decl object exists from the first level load
static unsigned int DistanceCheck_SoundDigest()
{
	unsigned int crc;
	CRC32_InitChecksum( crc );
	const int numDecls = declManager->GetNumDecls( DECL_SOUND );
	for( int i = 0; i < numDecls; i++ )
	{
		const idDecl* decl = declManager->DeclByIndex( DECL_SOUND, i, false );
		if( decl->IsImplicit() )
		{
			continue;
		}
		const unsigned int textCrc = decl->GetTextCRC();
		CRC32_UpdateChecksum( crc, &i, sizeof( i ) );
		CRC32_UpdateChecksum( crc, decl->GetName(), idStr::Length( decl->GetName() ) + 1 );
		CRC32_UpdateChecksum( crc, &textCrc, sizeof( textCrc ) );
	}
	CRC32_FinishChecksum( crc );
	return crc;
}

static bool DistanceCheck_Query( idSoundWorldLocal* world, idSoundEmitterLocal* emitter, const uint64 id, const int mode, const double d,
								 sndDistanceResult_t& r )
{
	sndDistanceQuery_t q;
	memset( &q, 0, sizeof( q ) );
	q.kind = SND_DISTANCE_QUERY_CHANNEL;
	q.mode = mode;
	q.distanceM = d;
	q.world = world;
	q.emitter = emitter;
	q.channelId = id;
	return soundSystemLocal.QueryDistance( q, r );
}

static bool DistanceCheck_Refused( idSoundWorldLocal* world, idSoundEmitterLocal* emitter, const uint64 id )
{
	sndDistanceResult_t r;
	return !DistanceCheck_Query( world, emitter, id, 1, 1.0, r );
}

static bool DistanceCheck_Is( idSoundWorldLocal* world, idSoundEmitterLocal* emitter, const uint64 id, const int layer, const double reachM )
{
	sndDistanceResult_t r;
	return DistanceCheck_Query( world, emitter, id, 1, 1.0, r ) && r.layer == layer && r.reachM == reachM;
}

// the id of the emitter's live channel on logicalChannel, 0 for none
static uint64 DistanceCheck_Acquire( idSoundWorldLocal* world, idSoundEmitterLocal* emitter, const int logicalChannel, sndDistanceResult_t& r )
{
	sndDistanceQuery_t q;
	memset( &q, 0, sizeof( q ) );
	q.kind = SND_DISTANCE_QUERY_ACQUIRE;
	q.mode = 1;
	q.distanceM = 1.0;
	q.world = world;
	q.emitter = emitter;
	for( q.ordinal = 0; q.ordinal < MAX_CHANNELS_PER_EMITTER; q.ordinal++ )
	{
		if( soundSystemLocal.QueryDistance( q, r ) && r.logicalChannel == logicalChannel )
		{
			return r.channelId;
		}
	}
	return 0;
}

// AXDL12-8: everything the law answers, compared exactly between two answers for the same inputs
static bool DistanceCheck_SameLaw( const sndDistanceResult_t& a, const sndDistanceResult_t& b )
{
	return a.legacyMinM == b.legacyMinM && a.legacyMaxM == b.legacyMaxM && a.nearM == b.nearM && a.maxM == b.maxM && a.reachM == b.reachM &&
		   a.kneeM == b.kneeM && a.amplitude == b.amplitude && a.attenuationDb == b.attenuationDb && a.layer == b.layer &&
		   a.skippedMask == b.skippedMask && memcmp( a.rawM, b.rawM, sizeof( a.rawM ) ) == 0 && a.exactZero == b.exactZero && a.bypass == b.bypass;
}

// RESOLVED from a prior result, as an editor plotting it makes one
static sndDistanceQuery_t DistanceCheck_Back( const sndDistanceResult_t& r, const int mode, const double d )
{
	sndDistanceQuery_t q;
	memset( &q, 0, sizeof( q ) );
	q.kind = SND_DISTANCE_QUERY_RESOLVED;
	q.mode = mode;
	q.distanceM = d;
	q.bypass = r.bypass;
	q.legacyMinM = ( float )r.legacyMinM;
	q.legacyMaxM = ( float )r.legacyMaxM;
	q.nearM = r.nearM;
	q.maxM = r.maxM;
	q.reachM = r.reachM;
	q.kneeM = r.kneeM;
	q.layer = r.layer;
	memcpy( q.rawM, r.rawM, sizeof( q.rawM ) );
	q.skippedMask = r.skippedMask;
	return q;
}

// AXDL12-8: CHANNEL, RAW from its legacy pair, raws and shader name, and RESOLVED from it: each must answer, and all
// three agree on every field; out is CHANNEL's answer
static bool DistanceCheck_Forms( idSoundWorldLocal* world, idSoundEmitterLocal* emitter, const uint64 id, const int mode, const double d,
								 sndDistanceResult_t& out )
{
	sndDistanceResult_t raw;
	sndDistanceResult_t back;
	bool ok = DistanceCheck_Query( world, emitter, id, mode, d, out );
	sndDistanceQuery_t q;
	memset( &q, 0, sizeof( q ) );
	q.kind = SND_DISTANCE_QUERY_RAW;
	q.mode = mode;
	q.distanceM = d;
	q.bypass = out.bypass;
	q.legacyMinM = ( float )out.legacyMinM;
	q.legacyMaxM = ( float )out.legacyMaxM;
	q.channelM = out.rawM[SND_DISTANCE_FROM_CHANNEL];
	q.speakerM = out.rawM[SND_DISTANCE_FROM_SPEAKER];
	q.shaderM = out.rawM[SND_DISTANCE_FROM_SHADER];
	q.definitionName = ( out.shader != NULL ) ? out.shader->GetName() : NULL;
	ok = soundSystemLocal.QueryDistance( q, raw ) && ok;
	ok = soundSystemLocal.QueryDistance( DistanceCheck_Back( out, mode, d ), back ) && ok;
	return ok && DistanceCheck_SameLaw( out, raw ) && DistanceCheck_SameLaw( out, back );
}

// the controls' wrong lookups, each of which must accept its stale reference: by the stored tuple alone (AXDL12-8), and
// by the stop marker, shader and stored id with neither the completion test nor the epoch's identity (AXDL12-3)
static const idSoundChannel* DistanceCheck_ByTuple( const idSoundEmitterLocal* emitter, const sndDistanceResult_t& tuple )
{
	for( int i = 0; i < emitter->channels.Num(); i++ )
	{
		const idSoundChannel* chan = emitter->channels[i];
		if( chan->endTime != 1 && chan->logicalChannel == tuple.logicalChannel && chan->soundShader == tuple.shader &&
				chan->startTime == tuple.startTime )
		{
			return chan;
		}
	}
	return NULL;
}

static bool DistanceCheck_ByStoredId( const idSoundEmitterLocal* emitter, const uint64 id )
{
	for( int i = 0; i < emitter->channels.Num(); i++ )
	{
		const idSoundChannel* chan = emitter->channels[i];
		if( chan->endTime != 1 && chan->soundShader != NULL && chan->roomState.channelId == id )
		{
			return true;
		}
	}
	return false;
}

static sndDistanceEdit_t DistanceCheck_Edit( const sndDistanceEditTarget_t target, idSoundEmitterLocal* emitter, const uint64 id,
		const sndEnergyOp_t op, const float metres )
{
	sndDistanceEdit_t e;
	memset( &e, 0, sizeof( e ) );
	e.target = target;
	e.world = distanceCheck.world;
	e.emitter = emitter;
	e.channelId = id;
	e.energy.op = op;
	e.energy.metres = metres;
	return e;
}

static bool DistanceCheck_Refresh( const sndDistanceEdit_t& e )
{
	return soundSystemLocal.RefreshDistance( &e, 1 );
}

// the game's refSound from the speaker's epairs, as idEntity::ParseSpawnArgsToRefSound reads them
static void DistanceCheck_ParseArgs( const idDict& args, soundShaderParms_t& parms )
{
	memset( &parms, 0, sizeof( parms ) );
	parms.minDistance = args.GetFloat( "s_mindistance" );
	parms.maxDistance = args.GetFloat( "s_maxdistance" );
	parms.volume = args.GetFloat( "s_volume" );
	parms.shakes = args.GetFloat( "s_shakes" );
	parms.energy = args.GetFloat( "s_energy" );
}

// AXDL12-7: an edit as the editor commits one. The game's side (loop A's speaker epairs, loop B's mirrored row) is staged
// first, the audio refreshed, and the staged copies installed only on true, in the same serial turn; on false nothing moves
//puncho - DL2 r3 (AXDL12R-4): the energy epair in the float's round trip (%.9g, SetFloat's six decimals erased a
// 4e-7 m SET) and the refSound parsed from the staged epairs before the refresh
static bool DistanceCheck_Commit( const sndDistanceEdit_t* edits, const int count )
{
	distanceCheck_t& c = distanceCheck;
	idDict args( *c.speakerArgs );
	float mirror = c.mirrorB;
	soundShaderParms_t ref;
	for( int i = 0; i < count; i++ )
	{
		const sndDistanceEdit_t& e = edits[i];
		if( e.target == SND_DISTANCE_EDIT_SPEAKER && e.emitter == c.nearby )
		{
			const int bits[3] = { SND_DISTANCE_FIELD_VOLUME, SND_DISTANCE_FIELD_NEAR, SND_DISTANCE_FIELD_MAX };
			const char* keys[3] = { "s_volume", "s_mindistance", "s_maxdistance" };
			const float values[3] = { e.volumeDb, e.nearM, e.maxM };
			for( int k = 0; k < 3; k++ )
			{
				if( ( e.fields & bits[k] ) != 0 && values[k] != 0.0f )
				{
					args.SetFloat( keys[k], values[k] );
				}
				else if( ( e.fields & bits[k] ) != 0 )
				{
					args.Delete( keys[k] );
				}
			}
			if( e.energy.op == SND_ENERGY_SET )
			{
				//puncho - DL2 r3 (AXDL12R-4): the float's round trip; SetFloat's six decimals erase a 4e-7 m SET
				args.Set( "s_energy", va( "%.9g", e.energy.metres ) );
			}
			else if( e.energy.op == SND_ENERGY_CLEAR )
			{
				args.Delete( "s_energy" );
			}
		}
		else if( e.target == SND_DISTANCE_EDIT_DEFINITION && e.energy.op != SND_ENERGY_UNCHANGED && !idStr::Icmp( e.definitionName, c.loopB->GetName() ) )
		{
			mirror = ( e.energy.op == SND_ENERGY_SET ) ? e.energy.metres : 0.0f;
		}
	}
	DistanceCheck_ParseArgs( args, ref );	//puncho - DL2 r3 (AXDL12R-4): the refSound prepared before the refresh
	if( !soundSystemLocal.RefreshDistance( edits, count ) )
	{
		return false;
	}
	*c.speakerArgs = args;
	c.speakerA = ref;
	c.mirrorB = mirror;
	return true;
}

// a speaker edit as the editor makes one, through the commit above
static bool DistanceCheck_Speaker( const int fields, const float nearM, const float volumeDb, const sndEnergyOp_t op, const float metres )
{
	sndDistanceEdit_t e = DistanceCheck_Edit( SND_DISTANCE_EDIT_SPEAKER, distanceCheck.nearby, 0, op, metres );
	e.fields = fields;
	e.nearM = nearM;
	e.volumeDb = volumeDb;
	return DistanceCheck_Commit( &e, 1 );
}

// the game's ordinary UpdateSound: the installed refSound republished
static void DistanceCheck_Update()
{
	distanceCheck.nearby->UpdateEmitter( distanceCheck.nearby->origin, -1, &distanceCheck.speakerA );
}

// AXDL12-7: each side of loop A's speaker and loop B's row as given (0 absent). The game's: the s_energy epair, the
// refSound and the mirror; the audio's: the speaker's parms and DL's row
static bool DistanceCheck_Sides( const float speakerM, const float rowM )
{
	const distanceCheck_t& c = distanceCheck;
	const bool gameSide = c.speakerArgs->GetFloat( "s_energy" ) == speakerM && ( speakerM != 0.0f || c.speakerArgs->FindKey( "s_energy" ) == NULL ) &&
						  c.speakerA.energy == speakerM && c.mirrorB == rowM;
	return gameSide && c.nearby->parms.energy == speakerM && soundSystemLocal.DistanceRowM( c.loopB->GetName() ) == rowM;
}

// the loops are the allocations and start times run found, found again by their ids (a stored pointer is compared,
// never read: AXDL12-2), A voiced (with the same voice when sameVoice)
static bool DistanceCheck_SameChannel( const bool sameVoice )
{
	distanceCheck_t& c = distanceCheck;
	sndDistanceResult_t ra;
	sndDistanceResult_t rb;
	const idSoundChannel* a = soundSystemLocal.FindDistanceChannel( c.nearby, c.idA, -1 );
	const idSoundChannel* b = soundSystemLocal.FindDistanceChannel( c.distant, c.idB, -1 );
	const bool okA = DistanceCheck_Query( c.world, c.nearby, c.idA, 1, 1.0, ra ) && a == c.chanA && a->startTime == c.startA &&
					 ra.startTime == c.startA && ra.hasVoice && ( !sameVoice || a->hardwareVoice == c.voiceA );
	const bool okB = DistanceCheck_Query( c.world, c.distant, c.idB, 1, 1.0, rb ) && b == c.chanB && b->startTime == c.startB && !rb.hasVoice;
	return okA && okB;
}

// AXDL12-2: anything to free (stop first) and everything run and verify need, in the world playing now
static bool DistanceCheck_Holds()
{
	const distanceCheck_t& c = distanceCheck;
	return c.world != NULL || c.other != NULL || c.nearby != NULL || c.distant != NULL || c.shots != NULL || c.elsewhere != NULL ||
		   c.speakerArgs != NULL;
}

static bool DistanceCheck_Intact()
{
	const distanceCheck_t& c = distanceCheck;
	return c.world != NULL && c.world == soundSystemLocal.currentSoundWorld && c.other != NULL && c.nearby != NULL && c.distant != NULL &&
		   c.shots != NULL && c.elsewhere != NULL && c.speakerArgs != NULL;
}

/*
========================
idSoundSystemLocal::ForgetDistanceCheck

//puncho - DL2 r2 (AXDL12-2): before an emitter is destroyed (its destructor: a map load, a restore, a freed world, a
finished one-shot) or a world freed (FreeSoundWorld), the check lets go of it, so that nothing of the check reaches it
again; run and verify then refuse, and stop frees only what is still held
========================
*/
void idSoundSystemLocal::ForgetDistanceCheck( const idSoundEmitterLocal* emitter, const idSoundWorldLocal* world )
{
	distanceCheck_t& c = distanceCheck;
	idSoundEmitterLocal** held[4] = { &c.nearby, &c.distant, &c.shots, &c.elsewhere };
	for( int i = 0; i < 4; i++ )
	{
		if( emitter != NULL && *held[i] == emitter )
		{
			*held[i] = NULL;
		}
	}
	if( world != NULL && c.world == world )
	{
		c.world = NULL;
	}
	if( world != NULL && c.other == world )
	{
		c.other = NULL;
	}
}

// AXDL12-8: armed at the end of run. Render calls it after its parse flush and before the world's update gathers the
// ranges, so that verify can tell a flush before the gather from one after it
static void DistanceCheck_Gather()
{
	distanceCheck_t& c = distanceCheck;
	if( !c.gatherArmed )
	{
		return;
	}
	c.gatherArmed = false;
	c.gatherFlushed = ( soundSystemLocal.distanceFlushSerial == soundSystemLocal.distanceParseSerial );
	sndDistanceResult_t r;
	const bool ok = DistanceCheck_Intact() && DistanceCheck_Query( c.world, c.nearby, c.idA, 1, 1.0, r );
	c.gatherLayer = ok ? r.layer : -1;
	c.gatherReachM = ok ? r.reachM : 0.0;
}

//puncho - DL2 r3 (AXDL12R-2): the check's eleven fixture names; start refuses while any of them exists as a sound decl
static const char* const distanceCheckNames[] =
{
	"_dl2check/loop_a",
	"_dl2check/loop_b",
	"_dl2check/once",
	"_dl2check/defaulted",
	"_dl2check/zero_min",
	"_dl2check/restored",
	"_dl2check/bad_keyword",
	"_dl2check/bad_brace",
	"_dl2check/bad_line",
	"_dl2check/bad_negative",
	"_dl2check/good"
};

//puncho - DL2 r3 (AXDL12R-1): the definition rows the check writes; start refuses one that already holds a value
static const char* const distanceCheckRows[] =
{
	"_dl2check/loop_b",
	"_dl2check/row_only",
	"_dl2check/restored"
};

static void DistanceCheck_Start( const idCmdArgs& args )
{
	distanceCheck_t& c = distanceCheck;
	if( DistanceCheck_Holds() || soundSystemLocal.currentSoundWorld == NULL || soundSystemLocal.currentSoundWorld->renderWorld == NULL )
	{
		idLib::Printf( "s_distanceCheck start: needs a level playing and no check held (s_distanceCheck stop first)\n" );
		return;
	}
	//puncho - DL2 r4 (DLW-2): s_acoustics is read at map load; on, a baked map's wet path can voice the far loop B,
	// which must stay virtual, so refuse before any change
	if( s_acoustics.GetInteger() != 0 )
	{
		idLib::Printf( "s_distanceCheck start: refused, set s_acoustics 0 before the map loads: the far loop B must be virtual (a baked map's wet path can voice it)\n" );
		return;
	}
	//puncho - DL2 r3 (AXDL12R-2): a fixture name any sound decl holds, or a definition row that already holds a value,
	// refuses start before any change, named
	for( int i = 0; i < 11; i++ )
	{
		if( declManager->FindType( DECL_SOUND, distanceCheckNames[i], false ) != NULL )
		{
			idLib::Printf( "s_distanceCheck start: refused, %s already exists as a sound decl\n", distanceCheckNames[i] );
			return;
		}
	}
	for( int i = 0; i < 3; i++ )
	{
		if( soundSystemLocal.DistanceRowM( distanceCheckRows[i] ) > 0.0f )
		{
			idLib::Printf( "s_distanceCheck start: refused, the definition row %s already holds a value\n", distanceCheckRows[i] );
			return;
		}
	}
	c.sample = ( args.Argc() > 2 ) ? args.Argv( 2 ) : "sound/electronics/computers/loop_computers_01.wav";
	const char* wav = c.sample.c_str();
	c.soundDigest = DistanceCheck_SoundDigest();
	c.loopA = DistanceCheck_Define( "_dl2check/loop_a", va( "minDistance 2\nmaxDistance 10\nvolume -30\nenergy 30\nlooping\n%s", wav ) );
	c.loopB = DistanceCheck_Define( "_dl2check/loop_b", va( "minDistance 2\nmaxDistance 10\nvolume -30\nlooping\n%s", wav ) );
	c.once = DistanceCheck_Define( "_dl2check/once", va( "minDistance 2\nmaxDistance 10\nvolume -30\n%s", wav ) );
	c.defaulted = DistanceCheck_Define( "_dl2check/defaulted", va( "minDistance 2\nmaxDistance 10\nvolume -30\nenergy 45\nlooping\n%s", wav ) );
	c.zeroMin = DistanceCheck_Define( "_dl2check/zero_min", va( "minDistance 0\nmaxDistance 7\nvolume -30\nlooping\n%s", wav ) );
	c.restored = DistanceCheck_Define( "_dl2check/restored", va( "minDistance 2\nmaxDistance 10\nvolume -30\nlooping\n%s", wav ) );
	if( c.loopA == NULL || c.loopB == NULL || c.once == NULL || c.defaulted == NULL || c.zeroMin == NULL || c.restored == NULL )
	{
		idLib::Printf( "s_distanceCheck start: refused, a _dl2check/ name could not be defined\n" );
		return;
	}
	c.world = soundSystemLocal.currentSoundWorld;
	c.other = static_cast< idSoundWorldLocal* >( soundSystemLocal.AllocSoundWorld( NULL ) );
	c.speakerArgs = new( TAG_AUDIO ) idDict;
	memset( &c.speakerA, 0, sizeof( c.speakerA ) );
	c.mirrorB = 0.0f;
	const idVec3 listener = c.world->listener.pos;
	soundShaderParms_t none;
	memset( &none, 0, sizeof( none ) );
	c.nearby = static_cast< idSoundEmitterLocal* >( c.world->AllocSoundEmitter() );
	c.distant = static_cast< idSoundEmitterLocal* >( c.world->AllocSoundEmitter() );
	c.shots = static_cast< idSoundEmitterLocal* >( c.world->AllocSoundEmitter() );
	c.elsewhere = static_cast< idSoundEmitterLocal* >( c.other->AllocSoundEmitter() );
	c.nearby->UpdateEmitter( listener + idVec3( 16.0f, 0.0f, 0.0f ), -1, &c.speakerA );
	c.distant->UpdateEmitter( listener + idVec3( 8000.0f, 0.0f, 0.0f ), -1, &none );
	c.shots->UpdateEmitter( listener + idVec3( 0.0f, 16.0f, 0.0f ), -1, &none );
	c.elsewhere->UpdateEmitter( vec3_origin, -1, &none );
	const int lengths = c.nearby->StartSound( c.loopA, 1 ) + c.distant->StartSound( c.loopB, 1 ) + c.elsewhere->StartSound( c.loopB, 1 ) +
						c.shots->StartSound( c.zeroMin, 6 ) + c.shots->StartSound( c.restored, 7 );
	//puncho - DL2 r3 (AXDL12R-3 carried): the check's loops are not saveable; the director never saves while it runs
	idLib::Printf( "s_distanceCheck start: %s, %d ms of loops started; never save while the check runs; wait about 30 frames, then s_distanceCheck run\n", wav, lengths );
}

static void DistanceCheck_Run()
{
	distanceCheck_t& c = distanceCheck;
	idSoundWorldLocal* w = c.world;
	sndDistanceResult_t r;
	sndDistanceResult_t s;
	c.lines = 0;
	c.fails = 0;
	c.idA = DistanceCheck_Acquire( w, c.nearby, 1, r );
	c.chanA = ( c.idA != 0 ) ? soundSystemLocal.FindDistanceChannel( c.nearby, c.idA, -1 ) : NULL;
	c.voiceA = ( c.chanA != NULL ) ? c.chanA->hardwareVoice : NULL;
	c.startA = r.startTime;
	c.idB = DistanceCheck_Acquire( w, c.distant, 1, s );
	c.chanB = ( c.idB != 0 ) ? soundSystemLocal.FindDistanceChannel( c.distant, c.idB, -1 ) : NULL;
	c.startB = s.startTime;
	DistanceCheck_Line( "acquire: A active (a voice), B virtual (none)", c.idA != 0 && c.voiceA != NULL && r.hasVoice && c.idB != 0 && !s.hasVoice );
	if( c.chanA == NULL || c.voiceA == NULL || c.chanB == NULL )
	{
		idLib::Printf( "DL2 check run: stopped, the loops are not as start left them (wait longer, stand still)\n" );
		return;
	}
	DistanceCheck_Line( "start: A from its shader 30 m, B inferred 20 m", DistanceCheck_Is( w, c.nearby, c.idA, SND_DISTANCE_FROM_SHADER, 30.0 ) &&
						DistanceCheck_Is( w, c.distant, c.idB, SND_DISTANCE_FROM_INFERRED, 20.0 ) );
	int count = 0;
	const sndEnergyPreset_t* presets = soundSystemLocal.GetEnergyPresets( count );
	DistanceCheck_Line( "presets footstep 20, voice 30, gunfire 60, explosion 120, large explosion 240", count == 5 &&
						!idStr::Cmp( presets[0].name, "footstep" ) && presets[0].metres == 20.0f && !idStr::Cmp( presets[1].name, "voice" ) &&
						presets[1].metres == 30.0f && !idStr::Cmp( presets[2].name, "gunfire" ) && presets[2].metres == 60.0f &&
						!idStr::Cmp( presets[3].name, "explosion" ) && presets[3].metres == 120.0f && !idStr::Cmp( presets[4].name, "large explosion" ) &&
						presets[4].metres == 240.0f );

	// AXDL12-1: the check's shaders are implicit; an authored name is refused, neither parsed nor written
	int numDecls = 0;
	const unsigned int* implicitBits = declManager->GetImplicitDeclBits( DECL_SOUND, numDecls );
	int authored = 0;
	while( authored < numDecls && ( implicitBits[authored >> 5] & ( 1u << ( authored & 31 ) ) ) != 0 )
	{
		authored++;
	}
	const idDecl* held = ( authored < numDecls ) ? declManager->DeclByIndex( DECL_SOUND, authored, false ) : NULL;
	const declState_t heldState = ( held != NULL ) ? held->GetState() : DS_UNPARSED;
	const unsigned int heldCrc = ( held != NULL ) ? held->GetTextCRC() : 0;
	const bool refusedName = held != NULL && DistanceCheck_Define( held->GetName(), c.sample.c_str() ) == NULL && held->GetState() == heldState &&
							 held->GetTextCRC() == heldCrc;
	const idSoundShader* checkShaders[6] = { c.loopA, c.loopB, c.once, c.defaulted, c.zeroMin, c.restored };
	bool implicit = true;
	for( int i = 0; i < 6; i++ )
	{
		implicit = implicit && checkShaders[i]->IsImplicit();
	}
	DistanceCheck_Line( "the check's shaders are implicit (no file); an authored name refused and left as it was", implicit && refusedName );

	// RAW: the hall; AXDL12-6: stock's zero on the distance as given, its dB the float curve's
	sndDistanceQuery_t q;
	memset( &q, 0, sizeof( q ) );
	q.kind = SND_DISTANCE_QUERY_RAW;
	q.legacyMinM = 5.0f;
	q.legacyMaxM = 30.0f;
	q.distanceM = 36.6;
	q.mode = 1;
	const bool hallEnergy = soundSystemLocal.QueryDistance( q, r ) && r.layer == SND_DISTANCE_FROM_INFERRED && r.reachM == 60.0 && r.kneeM == 45.0 &&
							idMath::Fabs( ( float )( r.amplitude - 25.0 / 183.0 ) ) < 1e-6f;
	q.mode = 0;
	DistanceCheck_Line( "RAW 5/30 at 36.6 m: energy 25/183 to 60 m, stock zero", hallEnergy && soundSystemLocal.QueryDistance( q, r ) && r.exactZero &&
						r.attenuationDb == -120.0f && r.amplitude == 0.0 );
	q.distanceM = nextafter( 30.0, 0.0 );
	const bool belowDouble = soundSystemLocal.QueryDistance( q, r ) && !r.exactZero && r.attenuationDb == -120.0f && r.amplitude == ldexp( 1.0, -20 );
	q.distanceM = nextafterf( 30.0f, 0.0f );
	const bool belowFloat = soundSystemLocal.QueryDistance( q, r ) && !r.exactZero && r.attenuationDb == -120.0f && r.amplitude > 0.0;
	q.distanceM = 30.0;
	DistanceCheck_Line( "stock just below 30 m, in double and in float: -120 dB, not silent; at 30 m silent at -120 dB", belowDouble && belowFloat &&
						soundSystemLocal.QueryDistance( q, r ) && r.exactZero && r.attenuationDb == -120.0f && r.amplitude == 0.0 );

	// AXDL12-8: the live 0 / 7 m loop in every form and both modes
	const uint64 zeroId = DistanceCheck_Acquire( w, c.shots, 6, r );
	sndDistanceResult_t z0;
	sndDistanceResult_t z1;
	const bool zeroStock = zeroId != 0 && DistanceCheck_Forms( w, c.shots, zeroId, 0, 0.5, z0 ) && !z0.exactZero && z0.legacyMinM == 0.0 &&
						   z0.legacyMaxM == 7.0 && idMath::Fabs( ( float )( z0.amplitude - 169.0 / 196.0 ) ) < 1e-6f;
	const bool zeroEnergy = zeroId != 0 && DistanceCheck_Forms( w, c.shots, zeroId, 1, 0.5, z1 ) && !z1.exactZero && z1.amplitude == 1.0 &&
							z1.nearM == 1.0 && z1.maxM == 7.0 && z1.reachM == 14.0 && z1.layer == SND_DISTANCE_FROM_INFERRED;
	DistanceCheck_Line( "live 0/7 at 0.5 m, CHANNEL, RAW and RESOLVED alike: stock 169/196 on the original pair, energy 1 at near 1", zeroStock &&
						zeroEnergy );

	// RESOLVED: the round trip, a foreign knee, a reach past float range; AXDL12-5: the raws and the skip mask
	q.mode = 1;
	q.distanceM = 52.5;
	const bool hall = soundSystemLocal.QueryDistance( q, r );
	sndDistanceQuery_t back = DistanceCheck_Back( r, 1, 52.5 );
	const bool roundTrip = hall && soundSystemLocal.QueryDistance( back, s ) && DistanceCheck_SameLaw( r, s ) &&
						   idMath::Fabs( ( float )( s.amplitude - 1.0 / 21.0 ) ) < 1e-6f;
	back.kneeM = 44.0;
	const bool kneeRefused = !soundSystemLocal.QueryDistance( back, s );
	q.legacyMaxM = FLT_MAX;
	q.distanceM = 1.0;
	const bool wide = soundSystemLocal.QueryDistance( q, r ) && r.reachM == 2.0 * ( double )FLT_MAX;
	DistanceCheck_Line( "RESOLVED round trip: 1/21 at 52.5 m, a foreign knee refused, reach 2 x FLT_MAX kept", roundTrip && kneeRefused && wide &&
						soundSystemLocal.QueryDistance( DistanceCheck_Back( r, 1, 25.0 ), s ) && s.reachM == r.reachM && s.kneeM == r.kneeM &&
						s.amplitude == 0.2 );
	sndDistanceEdit_t rowOnly = DistanceCheck_Edit( SND_DISTANCE_EDIT_DEFINITION, NULL, 0, SND_ENERGY_SET, 40.0f );
	rowOnly.definitionName = "_dl2check/row_only";		// a row no channel plays
	const bool rowSet = DistanceCheck_Refresh( rowOnly );
	q.legacyMaxM = 30.0f;
	q.distanceM = 20.0;
	q.speakerM = 4.0f;
	q.definitionName = rowOnly.definitionName;
	const bool dormant4 = soundSystemLocal.QueryDistance( q, r ) && r.layer == SND_DISTANCE_FROM_DEFINITION && r.reachM == 40.0 &&
						  r.skippedMask == ( 1 << SND_DISTANCE_FROM_SPEAKER ) && r.rawM[SND_DISTANCE_FROM_SPEAKER] == 4.0f &&
						  r.rawM[SND_DISTANCE_FROM_DEFINITION] == 40.0f;
	rowOnly.energy.op = SND_ENERGY_CLEAR;
	DistanceCheck_Line( "RESOLVED carries the raws and the skip mask: dormant speaker 4 under definition 40, both back as given", rowSet &&
						dormant4 && soundSystemLocal.QueryDistance( DistanceCheck_Back( r, 1, 20.0 ), s ) && DistanceCheck_SameLaw( r, s ) &&
						DistanceCheck_Refresh( rowOnly ) );

	// AXDL12-8: RAW, RESOLVED and CHANNEL agree on loop A in both modes, each answering, every field; stock SoundDistanceDB
	bool agree = true;
	const double distances[4] = { 1.0, 7.5, 25.0, 70.0 };
	for( int mode = 0; mode < 2; mode++ )
	{
		for( int i = 0; i < 4; i++ )
		{
			sndDistanceResult_t rc;
			agree = agree && DistanceCheck_Forms( w, c.nearby, c.idA, mode, distances[i], rc ) && rc.layer == SND_DISTANCE_FROM_SHADER &&
					( mode == 1 || rc.attenuationDb == SoundDistanceDB( ( float )distances[i], c.chanA->parms.minDistance, c.chanA->parms.maxDistance ) );
		}
	}
	DistanceCheck_Line( "RAW, RESOLVED and CHANNEL agree on A in both modes, every field; stock is SoundDistanceDB", agree );

	// UNCHANGED, SET and CLEAR on the two continuing loops; AXDL12-9: the heartbeat's zeroed patch through ModifySound
	DistanceCheck_Line( "channel SET 50 on A; B unchanged", DistanceCheck_Refresh( DistanceCheck_Edit( SND_DISTANCE_EDIT_CHANNEL, c.nearby, c.idA,
						SND_ENERGY_SET, 50.0f ) ) && DistanceCheck_Is( w, c.nearby, c.idA, SND_DISTANCE_FROM_CHANNEL, 50.0 ) &&
						DistanceCheck_Is( w, c.distant, c.idB, SND_DISTANCE_FROM_INFERRED, 20.0 ) );
	const bool beforeBeat = DistanceCheck_Query( w, c.nearby, c.idA, 1, 7.5, s );
	soundShaderParms_t heartbeat;
	memset( &heartbeat, 0, sizeof( heartbeat ) );
	heartbeat.volume = -25.0f;
	c.nearby->ModifySound( 1, &heartbeat );
	const bool kept = beforeBeat && DistanceCheck_Query( w, c.nearby, c.idA, 1, 7.5, r ) && DistanceCheck_SameLaw( s, r ) &&
					  r.layer == SND_DISTANCE_FROM_CHANNEL && r.reachM == 50.0;
	DistanceCheck_Line( "heartbeat: ModifySound's zeroed patch changes the dB only, the whole resolution kept (50 m)", kept &&
						c.chanA->parms.volume == -25.0f && ( c.chanA->distanceExplicit & SND_DISTANCE_FIELD_VOLUME ) != 0 );
	DistanceCheck_Refresh( DistanceCheck_Edit( SND_DISTANCE_EDIT_CHANNEL, c.nearby, c.idA, SND_ENERGY_CLEAR, 0.0f ) );
	DistanceCheck_Line( "control: the heartbeat line fails on a CLEAR's outcome (shader 30 m)", !DistanceCheck_Is( w, c.nearby, c.idA,
						SND_DISTANCE_FROM_CHANNEL, 50.0 ) && DistanceCheck_Is( w, c.nearby, c.idA, SND_DISTANCE_FROM_SHADER, 30.0 ) );
	DistanceCheck_Line( "speaker SET 40 on A's emitter, both sides", DistanceCheck_Speaker( 0, 0.0f, 0.0f, SND_ENERGY_SET, 40.0f ) &&
						DistanceCheck_Sides( 40.0f, 0.0f ) && DistanceCheck_Is( w, c.nearby, c.idA, SND_DISTANCE_FROM_SPEAKER, 40.0 ) );
	DistanceCheck_Line( "channel SET 50 over the speaker, then CLEAR back to the speaker's 40", DistanceCheck_Refresh( DistanceCheck_Edit(
							SND_DISTANCE_EDIT_CHANNEL, c.nearby, c.idA, SND_ENERGY_SET, 50.0f ) ) && DistanceCheck_Is( w, c.nearby, c.idA, SND_DISTANCE_FROM_CHANNEL, 50.0 ) &&
						DistanceCheck_Refresh( DistanceCheck_Edit( SND_DISTANCE_EDIT_CHANNEL, c.nearby, c.idA, SND_ENERGY_CLEAR, 0.0f ) ) &&
						DistanceCheck_Is( w, c.nearby, c.idA, SND_DISTANCE_FROM_SPEAKER, 40.0 ) );
	DistanceCheck_Update();
	DistanceCheck_Line( "the following ordinary UpdateEmitter keeps the installed speaker 40", DistanceCheck_Is( w, c.nearby, c.idA,
						SND_DISTANCE_FROM_SPEAKER, 40.0 ) && DistanceCheck_Sides( 40.0f, 0.0f ) );
	c.speakerArgs->Delete( "s_energy" );
	DistanceCheck_ParseArgs( *c.speakerArgs, c.speakerA );
	DistanceCheck_Update();
	DistanceCheck_Line( "a full speaker update without the s_energy epair clears it: shader 30", DistanceCheck_Is( w, c.nearby, c.idA,
						SND_DISTANCE_FROM_SHADER, 30.0 ) && DistanceCheck_Sides( 0.0f, 0.0f ) );
	//puncho - DL2 r3 (AXDL12R-4): the model caller's round trip: a fractional 4e-7 m SET the epair and the refSound
	// keep, the next speaker republish too; cleared again so the rest of run finds the speaker absent
	const bool fracSet = DistanceCheck_Speaker( 0, 0.0f, 0.0f, SND_ENERGY_SET, 0.0000004f ) && DistanceCheck_Sides( 0.0000004f, 0.0f );
	DistanceCheck_Update();
	DistanceCheck_Query( w, c.nearby, c.idA, 1, 1.0, r );
	DistanceCheck_Speaker( 0, 0.0f, 0.0f, SND_ENERGY_CLEAR, 0.0f );
	DistanceCheck_Line( "speaker SET 4e-7 m: the epair and the refSound keep it through the next speaker republish, then cleared",
						fracSet && r.layer == SND_DISTANCE_FROM_SHADER && r.reachM == 30.0 && r.rawM[SND_DISTANCE_FROM_SPEAKER] == 0.0000004f &&
						( r.skippedMask & ( 1 << SND_DISTANCE_FROM_SPEAKER ) ) != 0 && DistanceCheck_Sides( 0.0f, 0.0f ) );

	// AXDLS2-2, AXDLS3-2: a one-shot stopped and started again in the same millisecond keeps its stored tuple; only its id
	// tells the two apart
	c.shots->StartSound( c.once, 3 );
	const uint64 oldId = DistanceCheck_Acquire( w, c.shots, 3, r );
	const sndDistanceResult_t tuple = r;
	c.shots->StopSound( 3 );
	c.shots->StartSound( c.once, 3 );
	const uint64 newId = DistanceCheck_Acquire( w, c.shots, 3, s );
	const bool sameTuple = oldId != 0 && newId != 0 && r.logicalChannel == s.logicalChannel && r.shader == s.shader && r.startTime == s.startTime;
	DistanceCheck_Line( "restart in the same millisecond: logical channel, shader and start time match", sameTuple );
	DistanceCheck_Line( "the old id refused on query and edit; the new id answers and edits", sameTuple && oldId != newId &&
						DistanceCheck_Refused( w, c.shots, oldId ) && !DistanceCheck_Refresh( DistanceCheck_Edit(
									SND_DISTANCE_EDIT_CHANNEL, c.shots, oldId, SND_ENERGY_SET, 30.0f ) ) && DistanceCheck_Refresh( DistanceCheck_Edit(
											SND_DISTANCE_EDIT_CHANNEL, c.shots, newId, SND_ENERGY_SET, 25.0f ) ) && DistanceCheck_Is( w, c.shots, newId, SND_DISTANCE_FROM_CHANNEL, 25.0 ) );
	// AXDL12-8: the control's wrong lookup, run: the stored tuple alone finds the new allocation for the old one
	const idSoundChannel* byTuple = DistanceCheck_ByTuple( c.shots, tuple );
	DistanceCheck_Line( "control: a lookup by the stored tuple accepts the old one-shot (it finds the new one)", sameTuple && byTuple != NULL &&
						byTuple == soundSystemLocal.FindDistanceChannel( c.shots, newId, -1 ) );
	sndDistanceEdit_t wrongWorld = DistanceCheck_Edit( SND_DISTANCE_EDIT_CHANNEL, c.nearby, c.idA, SND_ENERGY_SET, 30.0f );
	wrongWorld.world = c.other;
	sndDistanceEdit_t wrongSpeaker = DistanceCheck_Edit( SND_DISTANCE_EDIT_SPEAKER, c.nearby, 0, SND_ENERGY_SET, 30.0f );
	wrongSpeaker.world = c.other;
	DistanceCheck_Line( "wrong world and wrong emitter refused on query and on edit, A as it was", DistanceCheck_Refused( c.other, c.nearby, c.idA ) &&
						DistanceCheck_Refused( w, c.distant, c.idA ) && !DistanceCheck_Refresh( wrongWorld ) && !DistanceCheck_Refresh( wrongSpeaker ) &&
						!DistanceCheck_Refresh( DistanceCheck_Edit( SND_DISTANCE_EDIT_CHANNEL, c.distant, c.idA, SND_ENERGY_SET, 30.0f ) ) &&
						DistanceCheck_Is( w, c.nearby, c.idA, SND_DISTANCE_FROM_SHADER, 30.0 ) && DistanceCheck_Sides( 0.0f, 0.0f ) );
	DistanceCheck_Line( "virtual B edited by its id: SET 35, CLEAR back to inferred 20", DistanceCheck_Refresh( DistanceCheck_Edit(
							SND_DISTANCE_EDIT_CHANNEL, c.distant, c.idB, SND_ENERGY_SET, 35.0f ) ) && DistanceCheck_Is( w, c.distant, c.idB, SND_DISTANCE_FROM_CHANNEL, 35.0 ) &&
						DistanceCheck_Refresh( DistanceCheck_Edit( SND_DISTANCE_EDIT_CHANNEL, c.distant, c.idB, SND_ENERGY_CLEAR, 0.0f ) ) &&
						DistanceCheck_Is( w, c.distant, c.idB, SND_DISTANCE_FROM_INFERRED, 20.0 ) );

	// AXDL12-3: a one-shot past its end (at sound time 100, its end 99), before the world's next update collects it
	c.distant->StartSound( c.once, 8 );
	const uint64 doneId = DistanceCheck_Acquire( w, c.distant, 8, r );
	idSoundChannel* done = ( doneId != 0 ) ? soundSystemLocal.FindDistanceChannel( c.distant, doneId, -1 ) : NULL;
	if( done != NULL )
	{
		done->endTime = w->GetSoundTime() - 1;
	}
	DistanceCheck_Line( "a one-shot past its end refused on query, edit and acquire; control: the stored-id lookup accepts it", done != NULL &&
						done->endTime > 1 && DistanceCheck_ByStoredId( c.distant, doneId ) && DistanceCheck_Refused( w, c.distant, doneId ) &&
						!DistanceCheck_Refresh( DistanceCheck_Edit( SND_DISTANCE_EDIT_CHANNEL, c.distant, doneId, SND_ENERGY_SET, 30.0f ) ) &&
						DistanceCheck_Acquire( w, c.distant, 8, r ) == 0 );
	// AXDL12-3: the 0 / 7 loop bound at another epoch, as an epoch transition leaves it before its next attached update
	idSoundChannel* bound = soundSystemLocal.FindDistanceChannel( c.shots, zeroId, -1 );
	if( bound != NULL )
	{
		bound->roomState.identityEpoch = w->reverb.RoomSourceEpoch() + 1;
	}
	const bool storedOld = bound != NULL && DistanceCheck_ByStoredId( c.shots, zeroId );
	const bool epochRefused = bound != NULL && DistanceCheck_Refused( w, c.shots, zeroId ) && !DistanceCheck_Refresh( DistanceCheck_Edit(
								  SND_DISTANCE_EDIT_CHANNEL, c.shots, zeroId, SND_ENERGY_SET, 30.0f ) );
	const uint64 renewedId = DistanceCheck_Acquire( w, c.shots, 6, r );
	DistanceCheck_Line( "an id the room epoch renewed: the old refused on query and edit, the new answers; control: the stored-id lookup took the old",
						storedOld && epochRefused && renewedId != 0 && renewedId != zeroId && DistanceCheck_Refresh( DistanceCheck_Edit(
									SND_DISTANCE_EDIT_CHANNEL, c.shots, renewedId, SND_ENERGY_SET, 30.0f ) ) && DistanceCheck_Is( w, c.shots, renewedId,
											SND_DISTANCE_FROM_CHANNEL, 30.0 ) && DistanceCheck_Refresh( DistanceCheck_Edit( SND_DISTANCE_EDIT_CHANNEL, c.shots, renewedId,
													SND_ENERGY_CLEAR, 0.0f ) ) );

	// AXDLS2-3, AXDL12-7: the stale old id last, behind a valid speaker and a valid definition edit: refused whole, both
	// sides checked at once; a loop started after it, republished; then the batch with the valid replacement id
	sndDistanceEdit_t batch[3];
	batch[0] = DistanceCheck_Edit( SND_DISTANCE_EDIT_SPEAKER, c.nearby, 0, SND_ENERGY_SET, 70.0f );
	batch[1] = DistanceCheck_Edit( SND_DISTANCE_EDIT_DEFINITION, NULL, 0, SND_ENERGY_SET, 90.0f );
	batch[1].definitionName = c.loopB->GetName();
	batch[2] = DistanceCheck_Edit( SND_DISTANCE_EDIT_CHANNEL, c.shots, oldId, SND_ENERGY_SET, 30.0f );
	const bool refused = !DistanceCheck_Commit( batch, 3 );
	DistanceCheck_Line( "a batch with a stale id last is refused whole, at once: speaker, epair, refSound, row, mirror, A, B, the one-shot", refused &&
						DistanceCheck_Sides( 0.0f, 0.0f ) && DistanceCheck_Is( w, c.nearby, c.idA, SND_DISTANCE_FROM_SHADER, 30.0 ) &&
						DistanceCheck_Is( w, c.distant, c.idB, SND_DISTANCE_FROM_INFERRED, 20.0 ) && DistanceCheck_Is( w, c.shots, newId, SND_DISTANCE_FROM_CHANNEL, 25.0 ) );
	c.shots->StartSound( c.loopB, 4 );
	const uint64 laterId = DistanceCheck_Acquire( w, c.shots, 4, r );
	const bool laterBefore = laterId != 0 && DistanceCheck_Is( w, c.shots, laterId, SND_DISTANCE_FROM_INFERRED, 20.0 );
	DistanceCheck_Update();
	DistanceCheck_Line( "a loop started after the refusal, then the ordinary UpdateEmitter: still nothing of the batch", laterBefore &&
						DistanceCheck_Sides( 0.0f, 0.0f ) && DistanceCheck_Is( w, c.nearby, c.idA, SND_DISTANCE_FROM_SHADER, 30.0 ) &&
						DistanceCheck_Is( w, c.distant, c.idB, SND_DISTANCE_FROM_INFERRED, 20.0 ) && DistanceCheck_Is( w, c.shots, laterId, SND_DISTANCE_FROM_INFERRED, 20.0 ) );
	batch[2].channelId = newId;
	DistanceCheck_Line( "the batch with the valid replacement id commits together: speaker 70, row 90 on B and the later loop, the one-shot 30",
						DistanceCheck_Commit( batch, 3 ) && DistanceCheck_Sides( 70.0f, 90.0f ) && DistanceCheck_Is( w, c.nearby, c.idA, SND_DISTANCE_FROM_SPEAKER, 70.0 ) &&
						DistanceCheck_Is( w, c.distant, c.idB, SND_DISTANCE_FROM_DEFINITION, 90.0 ) && DistanceCheck_Is( w, c.shots, laterId, SND_DISTANCE_FROM_DEFINITION, 90.0 ) &&
						DistanceCheck_Is( w, c.shots, newId, SND_DISTANCE_FROM_CHANNEL, 30.0 ) );
	for( int i = 0; i < 3; i++ )
	{
		batch[i].energy.op = SND_ENERGY_CLEAR;
	}
	DistanceCheck_Line( "and cleared together: A's shader 30, B, the later loop and the one-shot inferred 20, both sides", DistanceCheck_Commit( batch, 3 ) &&
						DistanceCheck_Sides( 0.0f, 0.0f ) && DistanceCheck_Is( w, c.nearby, c.idA, SND_DISTANCE_FROM_SHADER, 30.0 ) &&
						DistanceCheck_Is( w, c.distant, c.idB, SND_DISTANCE_FROM_INFERRED, 20.0 ) && DistanceCheck_Is( w, c.shots, laterId, SND_DISTANCE_FROM_INFERRED, 20.0 ) &&
						DistanceCheck_Is( w, c.shots, newId, SND_DISTANCE_FROM_INFERRED, 20.0 ) );

	// near and the dormant raw; inherited fields against the channel's own
	const bool near12 = DistanceCheck_Speaker( SND_DISTANCE_FIELD_NEAR, 12.0f, 0.0f, SND_ENERGY_UNCHANGED, 0.0f ) && c.chanA->parms.minDistance == 12.0f;
	DistanceCheck_Refresh( DistanceCheck_Edit( SND_DISTANCE_EDIT_CHANNEL, c.nearby, c.idA, SND_ENERGY_SET, 8.0f ) );
	DistanceCheck_Query( w, c.nearby, c.idA, 1, 1.0, r );
	const bool dormant = near12 && r.layer == SND_DISTANCE_FROM_SHADER && r.reachM == 30.0 && ( r.skippedMask & ( 1 << SND_DISTANCE_FROM_CHANNEL ) ) != 0 &&
						 r.rawM[SND_DISTANCE_FROM_CHANNEL] == 8.0f;
	DistanceCheck_Line( "speaker near 12: A's channel 8 m kept but dormant, its shader's 30 m used", dormant );
	DistanceCheck_Line( "speaker near 5: the dormant channel 8 m returns", DistanceCheck_Speaker( SND_DISTANCE_FIELD_NEAR, 5.0f, 0.0f, SND_ENERGY_UNCHANGED,
						0.0f ) && c.chanA->parms.minDistance == 5.0f && DistanceCheck_Is( w, c.nearby, c.idA, SND_DISTANCE_FROM_CHANNEL, 8.0 ) );
	sndDistanceEdit_t own = DistanceCheck_Edit( SND_DISTANCE_EDIT_CHANNEL, c.nearby, c.idA, SND_ENERGY_UNCHANGED, 0.0f );
	own.fields = SND_DISTANCE_FIELD_NEAR;
	own.nearM = 3.0f;
	const bool ownNear = DistanceCheck_Refresh( own ) && DistanceCheck_Speaker( SND_DISTANCE_FIELD_NEAR, 6.0f, 0.0f, SND_ENERGY_UNCHANGED, 0.0f ) &&
						 c.chanA->parms.minDistance == 3.0f;
	own.nearM = 0.0f;
	DistanceCheck_Line( "A's own near 3 kept against a speaker near 6; its 0 inherits the 6, the speaker's 0 the shader's 2", ownNear &&
						DistanceCheck_Refresh( own ) && c.chanA->parms.minDistance == 6.0f && DistanceCheck_Speaker( SND_DISTANCE_FIELD_NEAR, 0.0f, 0.0f,
								SND_ENERGY_UNCHANGED, 0.0f ) && c.chanA->parms.minDistance == 2.0f );
	DistanceCheck_Line( "the heartbeat's -25 dB kept against a speaker volume -20", DistanceCheck_Speaker( SND_DISTANCE_FIELD_VOLUME, 0.0f, -20.0f,
						SND_ENERGY_UNCHANGED, 0.0f ) && c.chanA->parms.volume == -25.0f && DistanceCheck_Speaker( SND_DISTANCE_FIELD_VOLUME, 0.0f, 0.0f,
								SND_ENERGY_UNCHANGED, 0.0f ) && c.chanA->parms.volume == -25.0f );
	DistanceCheck_Refresh( DistanceCheck_Edit( SND_DISTANCE_EDIT_CHANNEL, c.nearby, c.idA, SND_ENERGY_CLEAR, 0.0f ) );

	// AXDL12-4: a loop left unresolved with no row, as a restore leaves one, while DL's row for its shader is 40 m
	sndDistanceEdit_t restoredRow = DistanceCheck_Edit( SND_DISTANCE_EDIT_DEFINITION, NULL, 0, SND_ENERGY_SET, 40.0f );
	restoredRow.definitionName = c.restored->GetName();
	const uint64 restoredId = DistanceCheck_Acquire( w, c.shots, 7, r );
	idSoundChannel* rest = ( restoredId != 0 ) ? soundSystemLocal.FindDistanceChannel( c.shots, restoredId, -1 ) : NULL;
	const bool restoredSet = rest != NULL && DistanceCheck_Refresh( restoredRow );
	if( restoredSet )
	{
		rest->distanceResolved = false;
		rest->distanceRowM = 0.0f;
	}
	const bool unresolved = restoredSet && DistanceCheck_Is( w, c.shots, restoredId, SND_DISTANCE_FROM_DEFINITION, 40.0 ) && !rest->distanceResolved;
	soundShaderParms_t touch;
	memset( &touch, 0, sizeof( touch ) );
	touch.volume = -31.0f;
	c.shots->ModifySound( 7, &touch );
	const bool first = unresolved && rest->distanceResolved && rest->distanceRowM == 40.0f && DistanceCheck_Is( w, c.shots, restoredId,
					   SND_DISTANCE_FROM_DEFINITION, 40.0 );
	sndDistanceResolved_t zeroRow;		// the control: what the zero row a restore leaves gives
	const float zeroRaws[SND_DISTANCE_RAW_LAYERS] = { 0.0f, 0.0f, 0.0f, c.restored->GetParms()->energy };
	SndDistance_Resolve( 2.0f, 10.0f, zeroRaws, zeroRow );
	restoredRow.energy.op = SND_ENERGY_CLEAR;
	DistanceCheck_Line( "a restored loop's query and first ModifySound read DL's row 40; control: its zero row gives inferred 20", first &&
						zeroRow.layer == SND_DISTANCE_LAYER_INFERRED && zeroRow.reachM == 20.0 && DistanceCheck_Refresh( restoredRow ) &&
						DistanceCheck_Is( w, c.shots, restoredId, SND_DISTANCE_FROM_INFERRED, 20.0 ) );

	// malformed energy: warned, absent, the shader parsed, the keyword or the one closing brace after it read (AXDL12-8)
	const idSoundShader* bad1 = DistanceCheck_Define( "_dl2check/bad_keyword", va( "minDistance 2\nenergy looping\n%s", c.sample.c_str() ) );
	const idSoundShader* bad2 = DistanceCheck_Define( "_dl2check/bad_brace", va( "%s\nenergy }\n", c.sample.c_str() ), false );
	const idSoundShader* bad3 = DistanceCheck_Define( "_dl2check/bad_line", va( "energy\nlooping\n%s", c.sample.c_str() ) );
	const idSoundShader* bad4 = DistanceCheck_Define( "_dl2check/bad_negative", va( "energy -5 looping\n%s", c.sample.c_str() ) );
	const idSoundShader* good = DistanceCheck_Define( "_dl2check/good", va( "energy 45 looping\n%s", c.sample.c_str() ) );
	const idSoundShader* all[5] = { bad1, bad2, bad3, bad4, good };
	bool parsed = true;
	for( int i = 0; i < 5; i++ )
	{
		parsed = parsed && all[i] != NULL && all[i]->GetState() == DS_PARSED && all[i]->GetNumSounds() == 1 &&
				 all[i]->GetParms()->energy == ( ( i == 4 ) ? 45.0f : 0.0f ) && ( i == 1 || ( all[i]->GetParms()->soundShaderFlags & SSF_LOOPING ) != 0 );
	}
	DistanceCheck_Line( "malformed energy before a keyword, the one brace, a next line, a sign: absent, parsed on (four warnings above)", parsed );

	// a reparse and a default: queued now, resolved by the next update; AXDL12-8: its witness armed for that update
	c.distant->StartSound( c.defaulted, 2 );
	const uint64 defaultedId = DistanceCheck_Acquire( w, c.distant, 2, r );
	const bool before = DistanceCheck_Is( w, c.distant, defaultedId, SND_DISTANCE_FROM_SHADER, 45.0 );
	//puncho - DL2 r4 (DLW-1): both names already exist, so Define refused them; Redefine reparses start's two own decls
	const bool redefinedA = DistanceCheck_Redefine( c.loopA, va( "minDistance 2\nmaxDistance 10\nvolume -30\nenergy 33\nlooping\n%s", c.sample.c_str() ) );
	const bool redefinedDefaulted = DistanceCheck_Redefine( c.defaulted, "bogus_token_for_a_default" );
	DistanceCheck_Line( "reparse 33 m and a default queued: A still 30, the shaders already changed", redefinedA && redefinedDefaulted && before && c.loopA->GetParms()->energy == 33.0f &&
						c.defaulted->GetState() == DS_DEFAULTED && soundSystemLocal.distanceFlushSerial != soundSystemLocal.distanceParseSerial &&
						DistanceCheck_Is( w, c.nearby, c.idA, SND_DISTANCE_FROM_SHADER, 30.0 ) );
	//puncho - DL2 r3 (AXDL12R-5): a fresh stale-tail batch, refused whole: nothing of it on either side now, and the
	// wait leaves that state to verify 3, before any later valid commit
	sndDistanceEdit_t tail[3];
	tail[0] = DistanceCheck_Edit( SND_DISTANCE_EDIT_SPEAKER, c.nearby, 0, SND_ENERGY_SET, 70.0f );
	tail[1] = DistanceCheck_Edit( SND_DISTANCE_EDIT_DEFINITION, NULL, 0, SND_ENERGY_SET, 90.0f );
	tail[1].definitionName = c.loopB->GetName();
	tail[2] = DistanceCheck_Edit( SND_DISTANCE_EDIT_CHANNEL, c.shots, oldId, SND_ENERGY_SET, 30.0f );
	const bool tailRefused = !DistanceCheck_Commit( tail, 3 );
	DistanceCheck_Line( "a fresh stale-tail batch refused whole, nothing of it on either side; the wait leaves it to verify 3",
						tailRefused && DistanceCheck_Sides( 0.0f, 0.0f ) && DistanceCheck_Is( w, c.nearby, c.idA, SND_DISTANCE_FROM_SHADER, 30.0 ) &&
						DistanceCheck_Is( w, c.distant, c.idB, SND_DISTANCE_FROM_INFERRED, 20.0 ) && DistanceCheck_Is( w, c.shots, laterId, SND_DISTANCE_FROM_INFERRED, 20.0 ) &&
						DistanceCheck_Is( w, c.shots, newId, SND_DISTANCE_FROM_INFERRED, 20.0 ) );
	c.gatherArmed = true;
	c.gatherFlushed = false;
	c.gatherLayer = -1;
	c.gatherReachM = 0.0;
	DistanceCheck_Line( "the loops continue: same allocations, start times and A's voice", DistanceCheck_SameChannel( true ) );
	DistanceCheck_Line( "the multiplayer sound digest as before start: every explicit sound decl's index, name and text CRC (AXDL12-1)",
						DistanceCheck_SoundDigest() == c.soundDigest );
	idLib::Printf( "DL2 check run: %d of %d passed; wait about 30 frames, then s_distanceCheck verify\n", c.lines - c.fails, c.lines );
}

static void DistanceCheck_Verify()
{
	distanceCheck_t& c = distanceCheck;
	idSoundWorldLocal* w = c.world;
	sndDistanceResult_t r;
	c.lines = 0;
	c.fails = 0;
	const uint64 defaultedId = DistanceCheck_Acquire( w, c.distant, 2, r );
	DistanceCheck_Line( "the parse flushed before the gather: the next update found A from its reparsed 33 m, and does now", !c.gatherArmed &&
						c.gatherFlushed && c.gatherLayer == SND_DISTANCE_FROM_SHADER && c.gatherReachM == 33.0 && DistanceCheck_Is( w, c.nearby, c.idA,
								SND_DISTANCE_FROM_SHADER, 33.0 ) && soundSystemLocal.distanceFlushSerial == soundSystemLocal.distanceParseSerial );
	DistanceCheck_Line( "the defaulted shader: its channel inferred 20 m", defaultedId != 0 && DistanceCheck_Is( w, c.distant, defaultedId,
						SND_DISTANCE_FROM_INFERRED, 20.0 ) );
	const uint64 laterId = DistanceCheck_Acquire( w, c.shots, 4, r );
	const uint64 elsewhereId = DistanceCheck_Acquire( c.other, c.elsewhere, 1, r );
	DistanceCheck_Line( "after world updates the refused batch left nothing on either side: B, the later loop, the other world", DistanceCheck_Sides( 0.0f,
						0.0f ) && DistanceCheck_Is( w, c.distant, c.idB, SND_DISTANCE_FROM_INFERRED, 20.0 ) && laterId != 0 &&
						DistanceCheck_Is( w, c.shots, laterId, SND_DISTANCE_FROM_INFERRED, 20.0 ) &&
						DistanceCheck_Is( c.other, c.elsewhere, elsewhereId, SND_DISTANCE_FROM_INFERRED, 20.0 ) );
	sndDistanceEdit_t batch[2];
	batch[0] = DistanceCheck_Edit( SND_DISTANCE_EDIT_SPEAKER, c.nearby, 0, SND_ENERGY_SET, 70.0f );
	batch[1] = DistanceCheck_Edit( SND_DISTANCE_EDIT_DEFINITION, NULL, 0, SND_ENERGY_SET, 90.0f );
	batch[1].definitionName = c.loopB->GetName();
	const bool applied = DistanceCheck_Commit( batch, 2 );
	c.shots->StartSound( c.loopB, 5 );
	const uint64 futureId = DistanceCheck_Acquire( w, c.shots, 5, r );
	DistanceCheck_Line( "the batch again: speaker 70, row 90 on B, the later loop, the other world and a new start, both sides",
						applied && DistanceCheck_Sides( 70.0f, 90.0f ) && DistanceCheck_Is( w, c.nearby, c.idA, SND_DISTANCE_FROM_SPEAKER, 70.0 ) &&
						DistanceCheck_Is( w, c.distant, c.idB, SND_DISTANCE_FROM_DEFINITION, 90.0 ) && DistanceCheck_Is( w, c.shots, laterId, SND_DISTANCE_FROM_DEFINITION, 90.0 ) &&
						DistanceCheck_Is( c.other, c.elsewhere, elsewhereId, SND_DISTANCE_FROM_DEFINITION, 90.0 ) && futureId != 0 &&
						DistanceCheck_Is( w, c.shots, futureId, SND_DISTANCE_FROM_DEFINITION, 90.0 ) );
	DistanceCheck_Update();
	DistanceCheck_Line( "the following ordinary UpdateEmitter keeps speaker 70", DistanceCheck_Is( w, c.nearby, c.idA, SND_DISTANCE_FROM_SPEAKER, 70.0 ) &&
						DistanceCheck_Sides( 70.0f, 90.0f ) );
	batch[0].energy.op = SND_ENERGY_CLEAR;
	batch[1].energy.op = SND_ENERGY_CLEAR;
	DistanceCheck_Line( "both cleared, both sides: A back to its shader 33, B and the other world to inferred 20", DistanceCheck_Commit( batch, 2 ) &&
						DistanceCheck_Sides( 0.0f, 0.0f ) && DistanceCheck_Is( w, c.nearby, c.idA, SND_DISTANCE_FROM_SHADER, 33.0 ) &&
						DistanceCheck_Is( w, c.distant, c.idB, SND_DISTANCE_FROM_INFERRED, 20.0 ) &&
						DistanceCheck_Is( c.other, c.elsewhere, elsewhereId, SND_DISTANCE_FROM_INFERRED, 20.0 ) );
	DistanceCheck_Line( "the loops continue: same allocations and start times, A still voiced", DistanceCheck_SameChannel( false ) );
	idLib::Printf( "DL2 check verify: %d of %d passed; then s_distanceCheck stop\n", c.lines - c.fails, c.lines );
}

// AXDL12-2: frees what the check still holds, in whatever world plays now, and nothing else; typed again, it frees nothing
//puncho - DL2 r3 (AXDL12R-1): idle (holding nothing, a refused start) it returns at once and changes nothing, rows included
static void DistanceCheck_Stop()
{
	distanceCheck_t& c = distanceCheck;
	//puncho - DL2 r3 (AXDL12R-1): an idle stop changes nothing, the definition rows included
	if( !DistanceCheck_Holds() )
	{
		idLib::Printf( "s_distanceCheck stop: nothing to stop, the check holds nothing\n" );
		return;
	}
	idSoundEmitterLocal* held[4] = { c.nearby, c.distant, c.shots, c.elsewhere };
	idSoundWorldLocal* other = c.other;
	idDict* args = c.speakerArgs;
	// let go of everything first, so that the teardown below finds nothing of the check's to forget
	distanceCheck = distanceCheck_t();
	int freed = 0;
	for( int i = 0; i < 4; i++ )
	{
		if( held[i] != NULL )
		{
			held[i]->Free( true );
			freed++;
		}
	}
	if( other != NULL )
	{
		soundSystemLocal.FreeSoundWorld( other );
	}
	delete args;
	// the check's definition rows absent again (a cleared row stays, absent), wherever an interrupted run left them
	sndDistanceEdit_t clear[3];
	for( int i = 0; i < 3; i++ )
	{
		clear[i] = DistanceCheck_Edit( SND_DISTANCE_EDIT_DEFINITION, NULL, 0, SND_ENERGY_CLEAR, 0.0f );
		clear[i].definitionName = distanceCheckRows[i];
	}
	soundSystemLocal.RefreshDistance( clear, 3 );
	idLib::Printf( "s_distanceCheck stop: freed %d emitters and %s private world; the check holds nothing\n", freed, ( other != NULL ) ? "its" : "no" );
}

static void DistanceCheck_f( const idCmdArgs& args )
{
	const char* step = args.Argv( 1 );
	if( !idStr::Icmp( step, "start" ) )
	{
		DistanceCheck_Start( args );
	}
	else if( !idStr::Icmp( step, "stop" ) )
	{
		DistanceCheck_Stop();		// AXDL12-2: in any world
	}
	else if( idStr::Icmp( step, "run" ) != 0 && idStr::Icmp( step, "verify" ) != 0 )
	{
		idLib::Printf( "usage: s_distanceCheck start [sample] | run | verify | stop\n" );
	}
	else if( !DistanceCheck_Intact() )
	{
		idLib::Printf( "s_distanceCheck: start first, in the level still playing (a map load, a restore or a world change lets the check go: "
					   "stop, then start)\n" );
	}
	else if( !idStr::Icmp( step, "run" ) )
	{
		DistanceCheck_Run();
	}
	else
	{
		DistanceCheck_Verify();
	}
}
//puncho end
#endif

#if defined( USE_SOUND_MIXER )
/*
================================================================================================

	//puncho start - DLE5 (R-DLE-6, R-DLE-7): the definition sidecar's engine side (snd_energyOverrides.h)

	The committed table is the selected write root's last good energy-overrides.dle, and DL's definition rows hold it.
	It is read at Init (after the file system, before any playback; rows go by name, so nothing waits for Init2's
	shader folder), again at a level load whose selected write root changed (a file system restart), and on an
	explicit reload. A malformed or unreadable file keeps this root's last good table (none from another root) and
	refuses Save until it is repaired and reloaded. A gameplay save holds no definition row (DL3): a load plays the
	committed table

================================================================================================
*/
static idList<sndEnergyRow_t>	energyCommitted;			// sorted: what DL's definition rows hold from the file
static idStr					energyCommittedPath;		// the exact path it came from, "" before the first read
static sndEnergyBaseline_t		energyBaseline;				// the file as last read or written
static bool						energyDraftHeld = false;	// the sound editor plays a definition draft over it
//puncho - DLE r4 (AXDLE5-4): a published table whose read-back failed or differed: its rows, its bytes and its path
static bool						energyPending = false;
static idList<sndEnergyRow_t>	energyPendingRows;
static idStr					energyPendingBytes;
static idStr					energyPendingPath;

// the file system's exact-path calls under the table's disk operations: a NULL open is absence only when the OS said so
static int SndEnergyIo_Read( const char* osPath, idStr& bytes, int& osError, idStr& why )
{
	bytes.Clear();
	bool absent = false;
	idFile* f = fileSystem->OpenExplicitFileReadStatus( osPath, absent, osError );
	if( f == NULL )
	{
		return absent ? SND_ENERGY_READ_ABSENT : SND_ENERGY_READ_ERROR;
	}
	const int length = f->Length();
	if( length < 0 || length > SND_ENERGY_MAX_BYTES )
	{
		fileSystem->CloseFile( f );
		why.Format( "%d bytes, beyond the table's %d", length, SND_ENERGY_MAX_BYTES );
		return SND_ENERGY_READ_ERROR;
	}
	bytes.Fill( ' ', length );
	const int read = ( length > 0 ) ? f->Read( &bytes[ 0 ], length ) : 0;
	char extra = 0;
	const int more = f->Read( &extra, 1 );	// a file longer than its reported 32-bit length reads on
	fileSystem->CloseFile( f );
	if( read != length || more != 0 )
	{
		bytes.Clear();
		why = ( read != length ) ? "it could not be read whole" : "it is longer than its reported length";
		return SND_ENERGY_READ_ERROR;
	}
	return SND_ENERGY_READ_OK;
}

static int SndEnergyIo_WriteNew( const char* osPath, const idStr& bytes, int& osError )
{
	idFile* f = fileSystem->OpenExplicitFileWriteNew( osPath, osError );
	if( f == NULL )
	{
		return 0;
	}
	const bool written = ( f->Write( bytes.c_str(), bytes.Length() ) == bytes.Length() );
	const bool flushed = f->FlushChecked();
	fileSystem->CloseFile( f );
	return ( written && flushed ) ? 2 : 1;
}

//puncho - DLE r4 (AXDLE5-1, -2): the rename of exactly the paths the save read and wrote, through the conversion of the
// open and the delete (RenameFile's ANSI MoveFileEx could replace a file in another folder), no-replace when asked
static bool SndEnergyIo_Replace( const char* osFrom, const char* osTo, bool replace, int& osError )
{
	return fileSystem->RenameExplicitFile( osFrom, osTo, replace, osError );
}

static bool SndEnergyIo_Remove( const char* osPath, int& osError )
{
	return fileSystem->RemoveExplicitFile( osPath, osError );
}

static const sndEnergyIo_t sndEnergyFileIo = { SndEnergyIo_Read, SndEnergyIo_WriteNew, SndEnergyIo_Replace, SndEnergyIo_Remove };

#if defined( _WIN32 )
//puncho - DLE r5 (AXDLEBR3-1): win_main.cpp's UTF-8 form of the Windows default save root, for exactly the bytes
// Sys_DefaultSavePath gave fs_savepath; NULL for any other bytes, "" when the folder has no UTF-8 form
const char* Sys_DefaultSavePathExact( const char* bytes );
#endif

// the selected write root's table as the file system builds it: fs_savepath/<write game>/sound/energy-overrides.dle
//puncho - DLE r5 (AXDLEBR3-1): in the one encoding the exact-path calls take, UTF-8 (FileSystem.cpp's FS_ExplicitWidePath).
// fs_savepath's own bytes are that encoding, as every engine open under the root reads them, except the Windows default
// root's: Sys_DefaultSavePath gives it the CRT's wcstombs bytes of the known folder, which name another folder, or none,
// once read as UTF-8. Those bytes alone are replaced here by the same folder's UTF-8 form (converted once from its UTF-16
// path), so the table is the known folder's; fs_savepath and every other open under the root are unchanged. "" (a root
// with no UTF-8 form) is a path every exact call refuses
static idStr SndEnergy_SelectedPath()
{
	idStr path = fileSystem->RelativePathToOSPath( SND_ENERGY_FILE, "fs_savepath" );
#if defined( _WIN32 )
	const char* root = cvarSystem->GetCVarString( "fs_savepath" );
	const char* exact = Sys_DefaultSavePathExact( root );
	if( exact != NULL )
	{
		// RelativePathToOSPath wrote the root without its trailing separators, then <game>/<file>, every separator the OS's
		idStr bytes = root;
		bytes.StripTrailing( '/' );
		bytes.StripTrailing( '\\' );
		idStr utf8 = exact;
		utf8.StripTrailing( '/' );
		utf8.StripTrailing( '\\' );
		if( utf8.IsEmpty() || bytes.IsEmpty() || path.Length() <= bytes.Length() )
		{
			return idStr();
		}
		utf8 += path.c_str() + bytes.Length();
		utf8.BackSlashesToSlashes();
		utf8.SlashesToBackSlashes();
		path = utf8;
	}
#endif
	return path;
}

// one edit of DL's definition rows (RefreshDistance copies the name)
static sndDistanceEdit_t SndEnergy_Edit( const char* name, sndEnergyOp_t op, float metres )
{
	sndDistanceEdit_t e;
	memset( &e, 0, sizeof( e ) );
	e.target = SND_DISTANCE_EDIT_DEFINITION;
	e.energy.op = op;
	e.energy.metres = metres;
	e.definitionName = name;
	return e;
}

// DL's definition rows taken from the table 'from' to the table 'to' in one batch (checked whole, then one walk): a SET
// for each row of 'to' DL does not hold at that reach, a CLEAR for each name of 'from' that 'to' lacks and DL holds
static bool SndEnergy_Install( const idList<sndEnergyRow_t>& from, const idList<sndEnergyRow_t>& to )
{
	idHashIndex index;
	for( int i = 0; i < to.Num(); i++ )
	{
		index.Add( index.GenerateKey( to[ i ].name.c_str(), false ), i );
	}
	idList<sndDistanceEdit_t> edits;
	for( int i = 0; i < to.Num(); i++ )
	{
		if( soundSystemLocal.DistanceRowM( to[ i ].name ) != to[ i ].metres )
		{
			edits.Append( SndEnergy_Edit( to[ i ].name, SND_ENERGY_SET, to[ i ].metres ) );
		}
	}
	for( int i = 0; i < from.Num(); i++ )
	{
		bool kept = false;
		const int key = index.GenerateKey( from[ i ].name.c_str(), false );
		for( int j = index.First( key ); j != -1 && !kept; j = index.Next( j ) )
		{
			kept = ( to[ j ].name.Icmp( from[ i ].name ) == 0 );
		}
		if( !kept && soundSystemLocal.DistanceRowM( from[ i ].name ) != 0.0f )
		{
			edits.Append( SndEnergy_Edit( from[ i ].name, SND_ENERGY_CLEAR, 0.0f ) );
		}
	}
	return edits.Num() == 0 || soundSystemLocal.RefreshDistance( edits.Ptr(), edits.Num() );
}

const idList<sndEnergyRow_t>& SndEnergy_Committed()
{
	return energyCommitted;
}

const sndEnergyBaseline_t& SndEnergy_Baseline()
{
	return energyBaseline;
}

void SndEnergy_HoldDraft( bool held )
{
	energyDraftHeld = held;
}

//puncho - DLE5 (R-DLE-6): the selected root's table read and installed: a valid file's rows, an absent file's none; a
// malformed or unreadable file keeps this root's last good table, none from another root, and returns false
bool SndEnergy_Reload( const char* reason, idStr& why )
{
	if( energyDraftHeld )
	{
		why = "the sound editor plays a definition draft: save or discard it before the table is read again";
		return false;
	}
	const idStr osPath = SndEnergy_SelectedPath();
	sndEnergyBaseline_t base;
	idList<sndEnergyRow_t> rows;
	SndEnergy_ReadBaseline( sndEnergyFileIo, osPath, base, rows );
	const bool sameRoot = ( energyCommittedPath.Icmp( osPath ) == 0 );
	const bool good = ( base.state == SND_ENERGY_BASE_BYTES || base.state == SND_ENERGY_BASE_ABSENT );
	idList<sndEnergyRow_t> next;
	if( good )
	{
		next = rows;
	}
	else if( sameRoot )
	{
		next = energyCommitted;
	}
	if( !SndEnergy_Install( energyCommitted, next ) )
	{
		why.Format( "the distance law refused the table of %s: nothing changed", osPath.c_str() );
		return false;
	}
	energyCommitted = next;
	energyCommittedPath = osPath;
	energyBaseline = base;
	SndEnergy_DescribeBaseline( base, why );
	if( good )
	{
		//puncho - DLE r4 (AXDLE5-4): the file as it is now replaces any unverified publication
		//puncho - DLE r5 (AXDLE5-4): only a good read, once installed: a malformed or unreadable file resolves nothing, so
		// the publication's evidence stays and the gates keep waiting
		SndEnergy_DropPending();
		why += va( "; %d row(s) in use (%s)", next.Num(), reason );
		return true;
	}
	if( next.Num() > 0 )
	{
		why += va( "; this root's last good table (%d row(s)) stays in use (%s)", next.Num(), reason );
	}
	else
	{
		why += va( "; no row is in use, every definition inherits (%s)", reason );
	}
	return false;
}

//puncho - DLE5 (R-DLE-7): Save Definition: 'rows' (the committed table with the editor's draft over it) written over the
// selected root's file through the verified replace. A refusal changes nothing; a publish makes them the committed
// table (DL's rows already play them: the draft was live) and the written bytes the baseline, or the baseline unverified
//puncho - DLE r4 (AXDLE5-4): an unverified publish no longer becomes the committed table: the last verified one stays,
// and the rows and bytes it published wait as the pending record (SndEnergy_VerifyPending)
int SndEnergy_Save( const idList<sndEnergyRow_t>& rows, idStr& why )
{
	why.Clear();
	if( !SndEnergy_Validate( rows, why ) )
	{
		why += ": nothing was written";
		return SND_ENERGY_SAVE_REFUSED;
	}
	idList<sndEnergyRow_t> sorted = rows;
	SndEnergy_Sort( sorted );
	idStr bytes;
	SndEnergy_Format( sorted, bytes );
	const idStr osPath = SndEnergy_SelectedPath();
	static unsigned int saves = 0;
	saves++;
	const unsigned int nonce = ( ( unsigned int )Sys_Milliseconds() * 2654435761u ) ^ ( saves << 24 ) ^ saves;
	const int result = SndEnergy_SaveVerified( sndEnergyFileIo, osPath, energyBaseline, bytes, nonce, why );
	if( result == SND_ENERGY_SAVE_REFUSED )
	{
		return result;
	}
	if( result == SND_ENERGY_SAVE_UNVERIFIED )
	{
		energyPending = true;
		energyPendingRows = sorted;
		energyPendingBytes = bytes;
		energyPendingPath = osPath;
		energyBaseline.state = SND_ENERGY_BASE_UNVERIFIED;
		energyBaseline.osPath = osPath;
		energyBaseline.bytes.Clear();
		energyBaseline.why = why;
		return result;
	}
	if( !SndEnergy_Install( energyCommitted, sorted ) )
	{
		idLib::Warning( "s_energyOverrides: the distance law refused the saved table; it plays once the table is reloaded" );
	}
	energyCommitted = sorted;
	energyCommittedPath = osPath;
	energyBaseline.osPath = osPath;
	energyBaseline.state = SND_ENERGY_BASE_BYTES;
	energyBaseline.bytes = bytes;
	energyBaseline.osError = 0;
	energyBaseline.line = 0;
	energyBaseline.why.Clear();
	return result;
}

//puncho - DLE r4 (AXDLE5-4): the pending record's state, its verification by a read (never a second write) and its drop
bool SndEnergy_Pending()
{
	return energyPending;
}

int SndEnergy_VerifyPending( idStr& why )
{
	if( !energyPending )
	{
		why = "no published table waits for its verification";
		return SND_ENERGY_SAVE_REFUSED;
	}
	const idStr osPath = SndEnergy_SelectedPath();
	if( osPath.Icmp( energyPendingPath ) != 0 )
	{
		why.Format( "the table was published to %s, but the write root is now %s: discard the draft and reload the table",
					energyPendingPath.c_str(), osPath.c_str() );
		return SND_ENERGY_SAVE_UNVERIFIED;
	}
	idStr now;
	idStr readWhy;
	int osError = 0;
	if( sndEnergyFileIo.Read( osPath, now, osError, readWhy ) != SND_ENERGY_READ_OK || !SndEnergy_SameBytes( now, energyPendingBytes ) )
	{
		why.Format( "%s still does not read back as published: nothing was written again; Save Definition reads it again, or "
					"discard the draft and reload the table", osPath.c_str() );
		return SND_ENERGY_SAVE_UNVERIFIED;
	}
	if( !SndEnergy_Install( energyCommitted, energyPendingRows ) )
	{
		idLib::Warning( "s_energyOverrides: the distance law refused the saved table; it plays once the table is reloaded" );
	}
	energyCommitted = energyPendingRows;
	energyCommittedPath = osPath;
	energyBaseline.osPath = osPath;
	energyBaseline.state = SND_ENERGY_BASE_BYTES;
	energyBaseline.bytes = energyPendingBytes;
	energyBaseline.osError = 0;
	energyBaseline.line = 0;
	energyBaseline.why.Clear();
	SndEnergy_DropPending();
	why = osPath;
	return SND_ENERGY_SAVE_VERIFIED;
}

void SndEnergy_DropPending()
{
	energyPending = false;
	energyPendingRows.Clear();
	energyPendingBytes.Clear();
	energyPendingPath.Clear();
}

//puncho - DLE r5 (AXDLE5-4): a level load on the same root while a publication is still unverified (a forced close keeps
// it) and no draft plays: the read that verifies it, never a write; verified, the published table plays as the saved one,
// else the evidence stays, the last verified table plays and gameplay saves keep waiting for Save Definition or Reload
static void SndEnergy_LevelVerify()
{
	idStr why;
	if( SndEnergy_VerifyPending( why ) == SND_ENERGY_SAVE_VERIFIED )
	{
		idLib::Printf( "s_energyOverrides: the published table verified at the level load: %s\n", why.c_str() );
		return;
	}
	idLib::Warning( "s_energyOverrides: %s; the last verified table plays and gameplay saves wait for the sound editor", why.c_str() );
}

// a read at an activation (Init, or a level load whose write root changed), with its one line on the console
static void SndEnergy_Activate( const char* reason )
{
	idStr why;
	if( SndEnergy_Reload( reason, why ) )
	{
		idLib::Printf( "s_energyOverrides: %s\n", why.c_str() );
	}
	else
	{
		idLib::Warning( "s_energyOverrides: %s", why.c_str() );
	}
}

// s_energyOverrides [print | reload]: the table's path, its state and the committed rows with DL's, or an explicit reload
static void SndEnergy_f( const idCmdArgs& args )
{
	const char* what = args.Argv( 1 );
	idStr why;
	if( !idStr::Icmp( what, "reload" ) )
	{
		const bool ok = SndEnergy_Reload( "s_energyOverrides reload", why );
		idLib::Printf( "s_energyOverrides: reload %s: %s\n", ok ? "done" : "FAILED", why.c_str() );
		return;
	}
	if( what[ 0 ] != '\0' && idStr::Icmp( what, "print" ) != 0 )
	{
		idLib::Printf( "usage: s_energyOverrides [print | reload]\n" );
		return;
	}
	SndEnergy_DescribeBaseline( energyBaseline, why );
	idLib::Printf( "s_energyOverrides: path %s\n", SndEnergy_SelectedPath().c_str() );
	idLib::Printf( "s_energyOverrides: file %s\n", why.c_str() );
	idLib::Printf( "s_energyOverrides: %d committed row(s) from %s%s\n", energyCommitted.Num(),
				   energyCommittedPath.IsEmpty() ? "(none)" : energyCommittedPath.c_str(),
				   energyDraftHeld ? "; the sound editor plays a draft over them" : "" );
	idStr metres;
	for( int i = 0; i < energyCommitted.Num(); i++ )
	{
		SndEnergy_FormatMetres( energyCommitted[ i ].metres, metres );
		idLib::Printf( "s_energyOverrides: row \"%s\" %s (DL row %.9g)\n", energyCommitted[ i ].name.c_str(), metres.c_str(),
					   soundSystemLocal.DistanceRowM( energyCommitted[ i ].name ) );
	}
}
//puncho end

/*
========================
DleCheckParms_f

//puncho - DLE6 (A-DLE-6, A-DLE-7; R-DLE-8, R-DLE-9): the sound editor's distance check, typed by the director in a level.
dle_checkParms runs the parameter lines (snd_energyOverrides.h's SndEnergy_CheckParms); dle_checkParms start [sample] runs
them and starts the check's loop (an implicit decl of its own, never saved: never save while it runs) beside the listener;
dle_checkParms live, some frames later, runs the live lines on that continuing loop and frees it; stop frees it. Each line
prints PASS or FAIL, then the count. Everything it holds is found again by address and allocation id before any use
========================
*/
struct dleParmsCheck_t
{
	idSoundWorldLocal*		world;
	idSoundEmitterLocal*	emitter;
	uint64					id;			// the loop's allocation from start: the emitter is the check's while it answers
	const idSoundShader*	loop;		// the check's own implicit decl, made once and reused
	idDict					keys;		// the game's side of the loop's speaker, staged and installed as the bridge does
	int						lines;
	int						fails;
};
static dleParmsCheck_t dleParmsCheck;
static const char* const DLE_CHECK_ROW = "_dlecheck/row";
static const char* const DLE_CHECK_LOOP = "_dlecheck/loop";

static bool DleCheck_Query( void*, const sndDistanceQuery_t& in, sndDistanceResult_t& out )
{
	return soundSystemLocal.QueryDistance( in, out );
}

static bool DleCheck_Refresh( void*, const sndDistanceEdit_t* edits, int count )
{
	return soundSystemLocal.RefreshDistance( edits, count );
}

static const sndEnergyPreset_t* DleCheck_Presets( void*, int& count )
{
	return soundSystemLocal.GetEnergyPresets( count );
}

static void DleCheck_Line( void*, const char* name, bool pass )
{
	dleParmsCheck.lines++;
	dleParmsCheck.fails += pass ? 0 : 1;
	idLib::Printf( "dle_checkParms %s: %s\n", pass ? "PASS" : "FAIL", name );
}

// the loop's channel: its world registered, its emitter of that world, its allocation id live; NULL otherwise
static idSoundChannel* DleCheck_Channel( uint64 id )
{
	const idSoundEmitterLocal* emitter = soundSystemLocal.FindDistanceEmitter( dleParmsCheck.world, dleParmsCheck.emitter );
	return ( emitter != NULL && id != 0 ) ? soundSystemLocal.FindDistanceChannel( emitter, id, -1 ) : NULL;
}

static int DleCheck_Now( void* )
{
	return ( DleCheck_Channel( dleParmsCheck.id ) != NULL ) ? dleParmsCheck.world->GetSoundTime() : 0;
}

static bool DleCheck_Allocation( void*, uint64 id, sndEnergyCheckAllocation_t& out )
{
	memset( &out, 0, sizeof( out ) );
	const idSoundChannel* chan = DleCheck_Channel( id );
	if( chan == NULL )
	{
		return false;
	}
	out.channel = chan;
	out.leadin = chan->leadinSample;
	out.looping = chan->loopingSample;
	out.voice = chan->hardwareVoice;
	out.startTime = chan->startTime;
	out.endTime = chan->endTime;
	out.volumeDb = chan->parms.volume;
	return true;
}

// the loop stopped and its emitter freed while its allocation still answers (so the emitter is still the check's)
static void DleCheck_Free()
{
	dleParmsCheck_t& c = dleParmsCheck;
	if( DleCheck_Channel( c.id ) != NULL )
	{
		c.emitter->StopSound( SCHANNEL_ANY );
		c.emitter->Free( true );
	}
	else if( c.emitter != NULL )
	{
		idLib::Printf( "dle_checkParms: the loop no longer answers; nothing freed (a map load frees its emitter)\n" );
	}
	c.world = NULL;
	c.emitter = NULL;
	c.id = 0;
	c.keys.Clear();
}

static void DleCheckParms_f( const idCmdArgs& args )
{
	dleParmsCheck_t& c = dleParmsCheck;
	const char* what = args.Argv( 1 );
	if( idStr::Icmp( what, "stop" ) == 0 )
	{
		DleCheck_Free();
		return;
	}
	const bool start = ( idStr::Icmp( what, "start" ) == 0 );
	const bool live = ( idStr::Icmp( what, "live" ) == 0 );
	if( what[ 0 ] != '\0' && !start && !live )
	{
		idLib::Printf( "usage: dle_checkParms [start [sample] | live | stop]\n" );
		return;
	}
	if( live != ( c.emitter != NULL ) || ( start && soundSystemLocal.currentSoundWorld == NULL ) )
	{
		idLib::Printf( "dle_checkParms: %s\n", live ? "live needs a loop: dle_checkParms start first" :
					   "a loop is held (dle_checkParms live or stop), or no level plays" );
		return;
	}
	// the check's names hold no row before it runs, so it never overwrites an editor's override
	if( !live && ( soundSystemLocal.DistanceRowM( DLE_CHECK_ROW ) > 0.0f || soundSystemLocal.DistanceRowM( DLE_CHECK_LOOP ) > 0.0f ) )
	{
		idLib::Printf( "dle_checkParms: refused: a definition row of %s or %s holds a value\n", DLE_CHECK_ROW, DLE_CHECK_LOOP );
		return;
	}
	sndEnergyCheck_t check;
	memset( &check, 0, sizeof( check ) );
	check.Query = DleCheck_Query;
	check.Refresh = DleCheck_Refresh;
	check.Presets = DleCheck_Presets;
	check.Line = DleCheck_Line;
	check.Now = DleCheck_Now;
	check.Allocation = DleCheck_Allocation;
	if( live )
	{
		check.world = c.world;
		check.emitter = c.emitter;
		check.startId = c.id;
		check.keys = &c.keys;
		check.loopName = c.loop->GetName();
		check.loopShaderDb = c.loop->GetParms()->volume;
		SndEnergy_CheckLive( check );
		DleCheck_Free();
		idLib::Printf( "dle_checkParms: %d of %d pass (parameters and live)\n", c.lines - c.fails, c.lines );
		return;
	}
	c.lines = 0;
	c.fails = 0;
	SndEnergy_CheckParms( check, DLE_CHECK_ROW );
	if( !start )
	{
		idLib::Printf( "dle_checkParms: %d of %d pass (parameters)\n", c.lines - c.fails, c.lines );
		return;
	}
	if( c.loop == NULL )
	{
		const char* wav = ( args.Argc() > 2 ) ? args.Argv( 2 ) : "sound/electronics/computers/loop_computers_01.wav";
		c.loop = DistanceCheck_Define( DLE_CHECK_LOOP, va( "minDistance 2\nmaxDistance 10\nvolume -12\nlooping\n%s", wav ) );
		if( c.loop == NULL )
		{
			idLib::Printf( "dle_checkParms: refused: %s exists and is not the check's own\n", DLE_CHECK_LOOP );
			return;
		}
	}
	soundShaderParms_t none;
	memset( &none, 0, sizeof( none ) );
	c.world = soundSystemLocal.currentSoundWorld;
	c.emitter = static_cast< idSoundEmitterLocal* >( c.world->AllocSoundEmitter() );
	c.emitter->UpdateEmitter( c.world->listener.pos + idVec3( 16.0f, 0.0f, 0.0f ), -1, &none );
	c.emitter->StartSound( c.loop, 1 );
	sndDistanceQuery_t q;
	memset( &q, 0, sizeof( q ) );
	q.kind = SND_DISTANCE_QUERY_ACQUIRE;
	q.mode = 1;
	q.distanceM = 1.0;
	q.world = c.world;
	q.emitter = c.emitter;
	sndDistanceResult_t r;
	c.id = soundSystemLocal.QueryDistance( q, r ) ? r.channelId : 0;
	idLib::Printf( "dle_checkParms: %d of %d pass (parameters); the loop %s started as allocation %llu: never save while it "
				   "runs; wait about 30 frames, then dle_checkParms live\n", c.lines - c.fails, c.lines, c.loop->GetName(),
				   ( unsigned long long )c.id );
}
#endif

/*
========================
idSoundSystemLocal::Restart
========================
*/
void idSoundSystemLocal::Restart()
{

	// Mute all channels in all worlds
	for( int i = 0; i < soundWorlds.Num(); i++ )
	{
		idSoundWorldLocal* sw = soundWorlds[i];
		for( int e = 0; e < sw->emitters.Num(); e++ )
		{
			idSoundEmitterLocal* emitter = sw->emitters[e];
			for( int c = 0; c < emitter->channels.Num(); c++ )
			{
				emitter->channels[c]->Mute();
			}
		}
	}
	// Shutdown sound hardware
	hardware.Shutdown();
	// Reinitialize sound hardware
	if( !s_noSound.GetBool() )
	{
		hardware.Init();
	}

	InitStreamBuffers();
}

/*
========================
idSoundSystemLocal::Init

Initialize the SoundSystem.
========================
*/
void idSoundSystemLocal::Init()
{

	idLib::Printf( "----- Initializing Sound System ------\n" );

	soundTime = Sys_Milliseconds();
	random.SetSeed( soundTime );

	noSoundWas = s_noSound.GetBool();
	if( !noSoundWas )
	{
		hardware.Init();
	}

	InitStreamBuffers();

	//puncho - DR-175: here, outside any level load and before levelSeen, LoadSample marks it never purge and reads it with no mid-game warning
	defaultSample = LoadSample( "_default" );

	cmdSystem->AddCommand( "testSound", TestSound_f, 0, "tests a sound", idCmdSystem::ArgCompletion_SoundName );
	cmdSystem->AddCommand( "s_restart", RestartSound_f, 0, "restart sound system" );
	cmdSystem->AddCommand( "listSamples", ListSamples_f, 0, "lists all loaded sound samples" );
	cmdSystem->AddCommand( "reloadSounds", ReloadSounds_f, CMD_FL_SOUND, "reads again the sound files changed on disk: all loaded ones, or a sound shader's", idCmdSystem::ArgCompletion_SoundName );
	cmdSystem->AddCommand( "listAcoustics", ListAcoustics_f, 0, "lists baked acoustics [areas|zones|doors|portals]" );	//puncho - SB3-T (R-SB3-17)
	cmdSystem->AddCommand( "s_smoothSelfTest", SmoothSelfTest_f, CMD_FL_SYSTEM, "pure checks of the sound smoother, the listener cut and the voice rules, pass or fail" );	//puncho - R-E6-25
	cmdSystem->AddCommand( "s_convSelfTest", ConvSelfTest_f, CMD_FL_SYSTEM, "pure checks of the engine's convolver, pass or fail" );	//puncho - C1-K (R-C1-17)
#if defined( USE_SOUND_MIXER )
	//puncho - DL2 (A-DL-2): the distance law's built-in check, typed by the director
	cmdSystem->AddCommand( "s_distanceCheck", DistanceCheck_f, CMD_FL_SYSTEM, "the distance law's two-loop check: start, run, verify, stop" );
	//puncho - DLE5 (R-DLE-6): the definition sidecar's command, and its first read: by name, before any playback
	cmdSystem->AddCommand( "s_energyOverrides", SndEnergy_f, CMD_FL_SYSTEM, "the saved reaches of sound definitions: print | reload" );
	SndEnergy_Activate( "sound init" );
	//puncho - DLE6 (A-DLE-6, A-DLE-7): the sound editor's distance check
	cmdSystem->AddCommand( "dle_checkParms", DleCheckParms_f, CMD_FL_SYSTEM, "the sound editor's reach and dB check: [start [sample] | live | stop]" );
#endif

	idLib::Printf( "sound system initialized.\n" );
	idLib::Printf( "--------------------------------------\n" );
}

/*
========================
idSoundSystemLocal::InitStreamBuffers
========================
*/
void idSoundSystemLocal::InitStreamBuffers()
{
	streamBufferMutex.Lock();
	const bool empty = ( bufferContexts.Num() == 0 );
	if( empty )
	{
		bufferContexts.SetNum( MAX_SOUND_BUFFERS );
		for( int i = 0; i < MAX_SOUND_BUFFERS; i++ )
		{
			freeStreamBufferContexts.Append( &( bufferContexts[ i ] ) );
		}
	}
	else
	{
		for( int i = 0; i < activeStreamBufferContexts.Num(); i++ )
		{
			freeStreamBufferContexts.Append( activeStreamBufferContexts[ i ] );
		}
		activeStreamBufferContexts.Clear();
	}
	assert( bufferContexts.Num() == MAX_SOUND_BUFFERS );
	assert( freeStreamBufferContexts.Num() == MAX_SOUND_BUFFERS );
	assert( activeStreamBufferContexts.Num() == 0 );
	streamBufferMutex.Unlock();
}

/*
========================
idSoundSystemLocal::FreeStreamBuffers
========================
*/
void idSoundSystemLocal::FreeStreamBuffers()
{
	streamBufferMutex.Lock();
	bufferContexts.Clear();
	freeStreamBufferContexts.Clear();
	activeStreamBufferContexts.Clear();
	streamBufferMutex.Unlock();
}

/*
========================
idSoundSystemLocal::Shutdown
========================
*/
void idSoundSystemLocal::Shutdown()
{
#if defined( USE_SOUND_MIXER )
	if( DistanceCheck_Holds() )
	{
		DistanceCheck_Stop();
	}
#endif
	SmoothLog_Close();	//puncho - R-E6-24
	AcousticsLog_Close();	//puncho - SB3-T (DR-210): the log survives Restart, but not Shutdown
	MixRecord_Close();	//puncho - C3a-R (R-C3a-13)
	hardware.Shutdown();
	FreeStreamBuffers();
	samples.DeleteContents( true );
	defaultSample = NULL;	//puncho - DR-175: deleted with the samples above
	sampleHash.Free();
}

/*
========================
idSoundSystemLocal::ObtainStreamBuffer

Get a stream buffer from the free pool, returns NULL if none are available
========================
*/
idSoundSystemLocal::bufferContext_t* idSoundSystemLocal::ObtainStreamBufferContext()
{
	bufferContext_t* bufferContext = NULL;
	streamBufferMutex.Lock();
	if( freeStreamBufferContexts.Num() != 0 )
	{
		bufferContext = freeStreamBufferContexts[ freeStreamBufferContexts.Num() - 1 ];
		freeStreamBufferContexts.SetNum( freeStreamBufferContexts.Num() - 1 );
		activeStreamBufferContexts.Append( bufferContext );
	}
	streamBufferMutex.Unlock();
	return bufferContext;
}

/*
========================
idSoundSystemLocal::ReleaseStreamBuffer

Releases a stream buffer back to the free pool
========================
*/
void idSoundSystemLocal::ReleaseStreamBufferContext( bufferContext_t* bufferContext )
{
	streamBufferMutex.Lock();
	if( activeStreamBufferContexts.Remove( bufferContext ) )
	{
		freeStreamBufferContexts.Append( bufferContext );
	}
	streamBufferMutex.Unlock();
}

/*
========================
idSoundSystemLocal::AllocSoundWorld
========================
*/
idSoundWorld* idSoundSystemLocal::AllocSoundWorld( idRenderWorld* rw )
{
	idSoundWorldLocal* local = new( TAG_AUDIO ) idSoundWorldLocal;
	local->renderWorld = rw;
	soundWorlds.Append( local );
	return local;
}

/*
========================
idSoundSystemLocal::FreeSoundWorld
========================
*/
void idSoundSystemLocal::FreeSoundWorld( idSoundWorld* sw )
{
	idSoundWorldLocal* local = static_cast<idSoundWorldLocal*>( sw );
	soundWorlds.Remove( local );
#if defined( USE_SOUND_MIXER )
	ForgetDistanceCheck( NULL, local );	//puncho - DL2 r2 (AXDL12-2): before the world and its emitters go
#endif
	delete local;
}

/*
========================
idSoundSystemLocal::SetPlayingSoundWorld

Specifying NULL will cause silence to be played.
========================
*/
void idSoundSystemLocal::SetPlayingSoundWorld( idSoundWorld* soundWorld )
{
	if( currentSoundWorld == soundWorld )
	{
		return;
	}
	idSoundWorldLocal* oldSoundWorld = currentSoundWorld;

	currentSoundWorld = static_cast<idSoundWorldLocal*>( soundWorld );

	if( oldSoundWorld != NULL )
	{
		oldSoundWorld->Update();
	}
}

/*
========================
idSoundSystemLocal::GetPlayingSoundWorld
========================
*/
idSoundWorld* idSoundSystemLocal::GetPlayingSoundWorld()
{
	return currentSoundWorld;
}

/*
========================
idSoundSystemLocal::Render
========================
*/
void idSoundSystemLocal::Render()
{
	if( s_noSound.GetBool() != noSoundWas )
	{
		// the device goes with the switch: left open, its callback would play the last update's voices on and on
		noSoundWas = s_noSound.GetBool();
		if( !noSoundWas )
		{
			// what was loaded while the sound was off is the missing-file beep: its files are read now
			for( int i = 0; i < samples.Num(); i++ )
			{
				if( samples[i]->IsLoaded() && samples[i]->IsDefault() )
				{
					samples[i]->LoadResource();
				}
			}
		}
		needsRestart = true;
	}
	if( needsRestart )
	{
		needsRestart = false;
		Restart();
	}

	SCOPED_PROFILE_EVENT( "SoundSystem::Render" );

#if defined( USE_SOUND_MIXER )
	//puncho - DL2 (R-DL-4): a shader parsed since the last update (a reload, a default, a first use): every channel
	// resolves again before the world gathers its ranges
	if( distanceFlushSerial != distanceParseSerial )
	{
		distanceFlushSerial = distanceParseSerial;
		ResolveDistanceChannels();
	}
	DistanceCheck_Gather();	//puncho - DL2 r2 (AXDL12-8): the check's witness, when armed, of what the gather will read
#endif
	if( currentSoundWorld != NULL )
	{
		currentSoundWorld->Update();
	}

	if( !s_noSound.GetBool() )
	{
		hardware.Update();
	}

	if( s_mixRecord.GetString()[0] != '\0' || mixRecordFile != NULL )	//puncho - C3a-R (R-C3a-11)
	{
		MixRecord_Frame();
	}

	if( s_acousticsLog.GetString()[0] != '\0' || acousticsLog != NULL )	//puncho - SB3-T (R-SB3-31): paused and draining too
	{
		AcousticsLog_Frame();
	}

	// The sound system doesn't use game time or anything like that because the sounds are decoded in real time.
	//puncho - R-E6-29 withdrawn: stays after the update, so StartSound and the voice allocation read one stamp (start offset 0)
	soundTime = Sys_Milliseconds();
}

/*
========================
idSoundSystemLocal::OnReloadSound
========================
*/
void idSoundSystemLocal::OnReloadSound( const idDecl* sound )
{
	for( int i = 0; i < soundWorlds.Num(); i++ )
	{
		soundWorlds[i]->OnReloadSound( sound );
	}
}

/*
========================
idSoundSystemLocal::StopAllSounds
========================
*/
void idSoundSystemLocal::StopAllSounds()
{
	for( int i = 0; i < soundWorlds.Num(); i++ )
	{
		idSoundWorld* sw = soundWorlds[i];
		if( sw )
		{
			sw->StopAllSounds();
		}
	}

	if( !s_noSound.GetBool() )
	{
		hardware.Update();
	}
}

/*
========================
idSoundSystemLocal::GetIXAudio2
========================
*/
void* idSoundSystemLocal::GetIXAudio2() const
{
	// RB begin
#if defined(USE_OPENAL)
	return NULL;
#else
	return ( void* )hardware.GetIXAudio2();
#endif
	// RB end
}

/*
========================
idSoundSystemLocal::GetOpenALDevice
========================
*/
// RB begin
void* idSoundSystemLocal::GetOpenALDevice() const
{
#if defined(USE_OPENAL)
	return ( void* )hardware.GetOpenALDevice();
#else
	return ( void* )hardware.GetIXAudio2();
#endif
}
// RB end

/*
========================
idSoundSystemLocal::SoundTime
========================
*/
int idSoundSystemLocal::SoundTime() const
{
	return soundTime;
}

/*
========================
idSoundSystemLocal::AllocateVoice
========================
*/
idSoundVoice* idSoundSystemLocal::AllocateVoice( const idSoundSample* leadinSample, const idSoundSample* loopingSample )
{
	return hardware.AllocateVoice( leadinSample, loopingSample );
}

/*
========================
idSoundSystemLocal::FreeVoice
========================
*/
void idSoundSystemLocal::FreeVoice( idSoundVoice* voice )
{
	hardware.FreeVoice( voice );
}

/*
========================
idSoundSystemLocal::IsSampleResident

Resident-only lookup: no load or reference side effects.
========================
*/
bool idSoundSystemLocal::IsSampleResident( const char* name ) const
{
	idStrStatic<MAX_OSPATH> canonical = name;
	canonical.ToLower();
	canonical.BackSlashesToSlashes();
	canonical.StripFileExtension();
	const int key = idStr::Hash( canonical );
	for( int i = sampleHash.First( key ); i != -1; i = sampleHash.Next( i ) )
	{
		const idSoundSample* sample = samples[i];
		if( !idStr::Cmp( sample->GetName(), canonical ) )
		{
			return sample->IsLoaded();
		}
	}
	return false;
}

/*
========================
idSoundSystemLocal::LoadSample
========================
*/
idSoundSample* idSoundSystemLocal::LoadSample( const char* name )
{
	DeclMediaLookup();
	idStrStatic< MAX_OSPATH > canonical = name;
	canonical.ToLower();
	canonical.BackSlashesToSlashes();
	canonical.StripFileExtension();
	int hashKey = idStr::Hash( canonical );
	idSoundSample* sample = NULL;	//puncho - R-E6-23: new and hashed-but-unloaded samples share the read below
	for( int i = sampleHash.First( hashKey ); i != -1; i = sampleHash.Next( i ) )
	{
		if( idStr::Cmp( samples[i]->GetName(), canonical ) == 0 )
		{
			samples[i]->SetLevelLoadReferenced();
			//puncho - R-E6-23: an unloaded cache hit must be read when it is first used mid-game.
			if( insideLevelLoad || samples[i]->IsLoaded() )
			{
				return samples[i];
			}
			sample = samples[i];
			break;
		}
	}
	//puncho - R-E6-23: preserve preload-manifest registration for newly allocated samples only.
	const bool newSample = ( sample == NULL );
	if( newSample )
	{
		sample = new( TAG_AUDIO ) idSoundSample;
		sample->SetName( canonical );
		sampleHash.Add( hashKey, samples.Append( sample ) );
	}
	if( !insideLevelLoad )
	{
		//puncho - R-E6-23 (DR-150): every read outside a level load keeps today's never-purge lifetime.
		sample->SetNeverPurge();
		if( levelSeen )
		{
			const int start = Sys_Milliseconds();
			sample->LoadResource();
			const int readMs = Sys_Milliseconds() - start;
			//puncho - C-SB79: one console print, without adding a stored warning to warningList.
			common->Printf( S_COLOR_YELLOW "WARNING: " S_COLOR_RED "sound sample '%s' read mid-game in %d ms; precache it\n", sample->GetName(), readMs );
		}
		else
		{
			sample->LoadResource();
		}
	}
	else
	{
		sample->SetLevelLoadReferenced();
	}

	if( newSample && cvarSystem->GetCVarBool( "fs_buildgame" ) )	//puncho - R-E6-23
	{
		fileSystem->AddSamplePreload( canonical );
	}

	return sample;
}

/*
========================
idSoundSystemLocal::StopVoicesWithSample

A sample is about to be freed, make sure the hardware isn't mixing from it.
========================
*/
void idSoundSystemLocal::StopVoicesWithSample( const idSoundSample* const sample )
{
	for( int w = 0; w < soundWorlds.Num(); w++ )
	{
		idSoundWorldLocal* sw = soundWorlds[w];
		if( sw == NULL )
		{
			continue;
		}
		for( int e = 0; e < sw->emitters.Num(); e++ )
		{
			idSoundEmitterLocal* emitter = sw->emitters[e];
			if( emitter == NULL )
			{
				continue;
			}
			for( int i = 0; i < emitter->channels.Num(); i++ )
			{
				if( emitter->channels[i]->leadinSample == sample || emitter->channels[i]->loopingSample == sample )
				{
					emitter->channels[i]->Mute();
				}
			}
		}
	}
}

/*
========================
idSoundSystemLocal::FreeVoice
========================
*/
cinData_t idSoundSystemLocal::ImageForTime( const int milliseconds, const bool waveform )
{
	cinData_t cd;
	cd.imageY = NULL;
	cd.imageCr = NULL;
	cd.imageCb = NULL;
	cd.image = NULL;
	cd.imageWidth = 0;
	cd.imageHeight = 0;
	cd.status = FMV_IDLE;
	return cd;
}

/*
========================
idSoundSystemLocal::BeginLevelLoad
========================
*/
static int soundLevelLoadCount;

void idSoundSystemLocal::BeginLevelLoad()
{
	soundLevelLoadCount++;
	insideLevelLoad = true;
#if defined( USE_SOUND_MIXER )
	//puncho - DLE5 (R-DLE-6): a file system restart that changed the selected write root activates that root's table
	if( energyCommittedPath.Icmp( SndEnergy_SelectedPath() ) != 0 )
	{
		SndEnergy_Activate( "the write root changed" );
	}
	//puncho - DLE r5 (AXDLE5-4): the same root with a publication still unverified and no draft: the verifying read
	else if( energyPending && !energyDraftHeld )
	{
		SndEnergy_LevelVerify();
	}
	//puncho - C3e-C: batch every stop the following loop can free into one fence.
	hardware.TracePurgeCandidate( NULL );
	for( int i = 0; i < samples.Num(); i++ )
	{
		if( !samples[i]->GetNeverPurge() && common->LevelKeepGrace() == 0 )
		{
			StopVoicesWithSample( samples[i] );
			hardware.TracePurgeCandidate( samples[i] );
		}
	}
	hardware.FenceSamples();
#endif
	for( int i = 0; i < samples.Num(); i++ )
	{
		if( samples[i]->GetNeverPurge() )
		{
			continue;
		}
		if( common->LevelKeepGrace() == 0 )
		{
			samples[i]->FreeData();
		}
		samples[i]->ResetLevelLoadReferenced();
	}
}



/*
========================
idSoundSystemLocal::Preload
========================
*/
void idSoundSystemLocal::Preload( idPreloadManifest& manifest )
{

	idStrStatic< MAX_OSPATH > filename;

	int	start = Sys_Milliseconds();
	int numLoaded = 0;

	idList< preloadSort_t > preloadSort;
	preloadSort.Resize( manifest.NumResources() );
	for( int i = 0; i < manifest.NumResources(); i++ )
	{
		const preloadEntry_s& p = manifest.GetPreloadByIndex( i );
		idResourceCacheEntry rc;
		// FIXME: write these out sorted
		if( p.resType == PRELOAD_SAMPLE )
		{
			if( p.resourceName.Find( "/vo/", false ) >= 0 )
			{
				continue;
			}
			filename  = "generated/";
			filename += p.resourceName;
			filename.SetFileExtension( "idwav" );
			if( fileSystem->GetResourceCacheEntry( filename, rc ) )
			{
				preloadSort_t ps = {};
				ps.idx = i;
				ps.ofs = rc.offset;
				preloadSort.Append( ps );
			}
		}
	}

	preloadSort.SortWithTemplate( idSort_Preload() );

	for( int i = 0; i < preloadSort.Num(); i++ )
	{
		const preloadSort_t& ps = preloadSort[ i ];
		const preloadEntry_s& p = manifest.GetPreloadByIndex( ps.idx );
		filename = p.resourceName;
		filename.Replace( "generated/", "" );
		numLoaded++;
		idSoundSample* sample = LoadSample( filename );
		if( sample != NULL && !sample->IsLoaded() )
		{
			sample->LoadResource();
			sample->SetLevelLoadReferenced();
		}
	}

	int	end = Sys_Milliseconds();
	common->Printf( "%05d sounds preloaded in %5.1f seconds\n", numLoaded, ( end - start ) * 0.001 );
	common->Printf( "----------------------------------------\n" );
}

/*
========================
idSoundSystemLocal::EndLevelLoad
========================
*/
void idSoundSystemLocal::EndLevelLoad()
{
	const uint64 transitionMetricStart = Sys_Microseconds();

	insideLevelLoad = false;

	common->Printf( "----- idSoundSystemLocal::EndLevelLoad -----\n" );
	int		start = Sys_Milliseconds();
	int		keepCount = 0;
	int purgeCount = 0, pinnedCount = 0;
	int		loadCount = 0;

	idList< preloadSort_t > preloadSort;
	preloadSort.Resize( samples.Num() );

#if defined( USE_SOUND_MIXER )
	//puncho - C3e-C: the same purge predicate, before the pacifier can run.
	hardware.TracePurgeCandidate( NULL );
	for( int i = 0; i < samples.Num(); i++ )
	{
		if( samples[i]->GetNeverPurge() )
		{
			continue;
		}
		const bool pinned = samples[i]->IsLoaded() && common->IsLevelAssetPinned( PRELOAD_SAMPLE, samples[i]->GetName() );
		if( !samples[i]->GetLevelLoadReferenced() && samples[i]->IsLoaded() && !pinned &&
			soundLevelLoadCount - samples[i]->lastUseLoad >= common->LevelKeepGrace() )
		{
			StopVoicesWithSample( samples[i] );
			hardware.TracePurgeCandidate( samples[i] );
		}
	}
	hardware.FenceSamples();
#endif
	for( int i = 0; i < samples.Num(); i++ )
	{
		common->UpdateLevelLoadPacifier();


		if( samples[i]->GetNeverPurge() )
		{
			continue;
		}
		const bool pinned = samples[i]->IsLoaded() && common->IsLevelAssetPinned( PRELOAD_SAMPLE, samples[i]->GetName() );
		pinnedCount += pinned ? 1 : 0;
		if( samples[i]->GetLevelLoadReferenced() || pinned )
		{
			samples[i]->lastUseLoad = soundLevelLoadCount;
		}
		else if( samples[i]->IsLoaded() && !pinned && soundLevelLoadCount - samples[i]->lastUseLoad >= common->LevelKeepGrace() )
		{
			samples[i]->FreeData();
			purgeCount++;
		}
		if( samples[i]->IsLoaded() )
		{
			keepCount++;
			continue;
		}
		if( samples[i]->GetLevelLoadReferenced() )
		{
			idStrStatic< MAX_OSPATH > filename  = "generated/";
			filename += samples[ i ]->GetName();
			filename.SetFileExtension( "idwav" );
			preloadSort_t ps = {};
			ps.idx = i;
			idResourceCacheEntry rc;
			if( fileSystem->GetResourceCacheEntry( filename, rc ) )
			{
				ps.ofs = rc.offset;
			}
			else
			{
				ps.ofs = 0;
			}
			preloadSort.Append( ps );
			loadCount++;
		}
	}
	preloadSort.SortWithTemplate( idSort_Preload() );
	for( int i = 0; i < preloadSort.Num(); i++ )
	{
		common->UpdateLevelLoadPacifier();


		if( !samples[ preloadSort[ i ].idx ]->IsLoaded() )	//puncho - R-E6-23 (P5-2): the pacifier may have loaded and started this sample
		{
			samples[ preloadSort[ i ].idx ]->LoadResource();
		}
	}
	int	end = Sys_Milliseconds();

	int resident = 0;
	int64 bytes = 0;
	for( int i = 0; i < samples.Num(); i++ )
	{
		if( samples[i]->IsLoaded() )
		{
			resident++;
			bytes += samples[i]->BufferSize();
		}
	}
	common->ReportLevelCache( 2, loadCount, resident, purgeCount, pinnedCount, bytes );
	common->Printf( "%5i sounds loaded in %5.1f seconds\n", loadCount, ( end - start ) * 0.001 );
	common->Printf( "----------------------------------------\n" );
	common->ReportTransitionMetric( TRANSITION_SOUND_US, Sys_Microseconds() - transitionMetricStart );
	levelSeen = common->IsInitialized();	//puncho - R-E6-23 (DR-150): the startup menu's load must not enable warnings
}



/*
========================
idSoundSystemLocal::FreeVoice
========================
*/
void idSoundSystemLocal::PrintMemInfo( MemInfo_t* mi )
{
}

/*
========================
idSoundSystemLocal::GetSampleBytes
========================
*/
int64 idSoundSystemLocal::GetSampleBytes( int& count ) const
{
	count = 0;
	if( s_noSound.GetBool() )
	{
		return -1;	//puncho - P2b.0.2: the default samples do not measure the map's audio
	}
	int64 bytes = 0;
	for( int i = 0; i < samples.Num(); i++ )
	{
		const int size = samples[i]->BufferSize();
		count += size > 0 ? 1 : 0;
		bytes += size;
	}
	return bytes;
}

void idSoundSystemLocal::PurgeUnusedLevelCache()
{
#if defined( USE_SOUND_MIXER )
	//puncho - C3e-C: Stop on an already-OFF voice incurs no new fence debt.
	hardware.TracePurgeCandidate( NULL );
	for( int i = 0; i < samples.Num(); i++ )
	{
		idSoundSample* sample = samples[i];
		const bool pinned = sample->IsLoaded() && common->IsLevelAssetPinned( PRELOAD_SAMPLE, sample->GetName() );
		if( sample->IsLoaded() && !sample->GetNeverPurge() && !sample->GetLevelLoadReferenced() && !pinned && soundLevelLoadCount - sample->lastUseLoad >= 1 )
		{
			StopVoicesWithSample( sample );
			hardware.TracePurgeCandidate( sample );
		}
	}
	hardware.FenceSamples();
#endif
	int purged = 0, resident = 0, pins = 0;
	int64 bytes = 0;
	for( int i = 0; i < samples.Num(); i++ )
	{
		idSoundSample* sample = samples[i];
		const bool pinned = sample->IsLoaded() && common->IsLevelAssetPinned( PRELOAD_SAMPLE, sample->GetName() );
		if( sample->IsLoaded() && !sample->GetNeverPurge() && !sample->GetLevelLoadReferenced() && !pinned && soundLevelLoadCount - sample->lastUseLoad >= 1 )
		{
			sample->FreeData();
			purged++;
		}
		pins += pinned ? 1 : 0;
		if( sample->IsLoaded() )
		{
			resident++; bytes += sample->BufferSize();
		}
	}
	common->ReportLevelCache( 2, -1, resident, purged, pins, bytes );
}
