/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2016 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel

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
#include "snd_acoustics.h"	//puncho - SB3: the destructor deletes the object; SB3-K's body reads it
#include "snd_occlusion.h"	//puncho - SA3-E (DR-193): W1 and the end hook

#if defined( _MSC_VER )	// #pragma warning is MSVC specific; not on _DEBUG: RelWithDebInfo defines it (/MDd) and inlines (/Ob1)
	#pragma warning( 1 : 4714 )	//puncho - SB3-K (K5-1, R-SB3-24): a force-inlined UpdateBody left out of line is a defect; report it
#endif

idCVar s_lockListener( "s_lockListener", "0", CVAR_BOOL, "lock listener updates" );
idCVar s_constantAmplitude( "s_constantAmplitude", "-1", CVAR_FLOAT, "" );
#if defined( USE_SOUND_MIXER )	//puncho - V1 (R-V1-3): the mixer's slots; at most 127 sound, one entry kept free for the insertion
idCVar s_maxEmitterChannels( "s_maxEmitterChannels", "128", CVAR_INTEGER, "Can be set lower than the absolute max of MAX_HARDWARE_VOICES" );
static_assert( MAX_HARDWARE_VOICES == 128, "s_maxEmitterChannels' default is the mixer's slot count" );
#else
idCVar s_maxEmitterChannels( "s_maxEmitterChannels", "48", CVAR_INTEGER, "Can be set lower than the absolute max of MAX_HARDWARE_VOICES" );
#endif	//puncho - V1
idCVar s_cushionFadeChannels( "s_cushionFadeChannels", "2", CVAR_INTEGER, "Ramp currentCushionDB so this many emitter channels should be silent" );
idCVar s_cushionFadeRate( "s_cushionFadeRate", "60", CVAR_FLOAT, "DB / second change to currentCushionDB" );
idCVar s_cushionFadeLimit( "s_cushionFadeLimit", "-30", CVAR_FLOAT, "Never cushion fade beyond this level" );
idCVar s_cushionFadeOver( "s_cushionFadeOver", "10", CVAR_FLOAT, "DB above s_cushionFadeLimit to start ramp to silence" );
idCVar s_unpauseFadeInTime( "s_unpauseFadeInTime", "250", CVAR_INTEGER, "When unpausing a sound world, milliseconds to fade sounds in over" );
idCVar s_doorDistanceAdd( "s_doorDistanceAdd", "150", CVAR_FLOAT, "reduce sound volume with this distance when going through a door" );
idCVar s_drawSounds( "s_drawSounds", "0", CVAR_INTEGER, "draw a box at each sound emitter: 1 those with a playing voice, 2 all", 0, 2, idCmdSystem::ArgCompletion_Integer<0, 2> );
idCVar s_showVoices( "s_showVoices", "0", CVAR_BOOL, "show active voices" );
idCVar s_transitionCarry( "s_transitionCarry", "0", CVAR_NOCHEAT | CVAR_BOOL, "carry four global speakers; requires com_levelKeep" );

idCVar s_volume_dB( "s_volume_dB", "0", CVAR_ARCHIVE | CVAR_FLOAT, "volume in dB" );

//puncho - R-E6-8, R-E6-19: the listener's distance net and the held area
idCVar s_smoothCutDistance( "s_smoothCutDistance", "1024", CVAR_FLOAT, "a listener move longer than this many units in one placement is a cut" );
idCVar s_smoothAreaHoldMs( "s_smoothAreaHoldMs", "250", CVAR_INTEGER, "ms a listener outside every area keeps its last valid area before areaFade starts" );
idCVar s_smoothAreaFadeMs( "s_smoothAreaFadeMs", "250", CVAR_INTEGER, "ms areaFade takes to reach silence, and to come back in an area" );

//puncho - R-E6-3, R-E6-9 to R-E6-14, R-E6-24, R-E6-38: the smoother's parameters. The gain defaults were measured
// (M-SB0-9): 30 dB/s bounded at 0.75 dB a step takes a 12 dB door in 400 ms at any frame rate down to 40 Hz
idCVar s_smooth( "s_smooth", "1", CVAR_BOOL, "0: every smoothed sound value snaps to its target, as before (A/B)" );
idCVar s_smoothMaxDtMs( "s_smoothMaxDtMs", "100", CVAR_FLOAT, "the measured update time is clamped to this many ms", 1.0f, 1000.0f );
idCVar s_smoothGainTauMs( "s_smoothGainTauMs", "60", CVAR_FLOAT, "time constant in ms of the occlusion excess", 0.0f, 10000.0f );
idCVar s_smoothGainRateDBs( "s_smoothGainRateDBs", "30", CVAR_FLOAT, "largest change of the occlusion excess in dB per second", 1.0f, 10000.0f );
idCVar s_smoothGainMaxStepDB( "s_smoothGainMaxStepDB", "0.75", CVAR_FLOAT, "largest change of the occlusion excess in dB per update", 0.01f, 120.0f );
idCVar s_smoothPanTauMs( "s_smoothPanTauMs", "40", CVAR_FLOAT, "time constant in ms of the portal displacement of the pan", 0.0f, 10000.0f );
idCVar s_smoothFilterTauMs( "s_smoothFilterTauMs", "100", CVAR_FLOAT, "time constant in ms of the low-pass occlusion", 0.0f, 10000.0f );
idCVar s_smoothCutRampMs( "s_smoothCutRampMs", "0", CVAR_INTEGER, "0: a listener cut snaps; else every smoothed value lands linearly over this many ms after a cut", 0.0f, 10000.0f );
idCVar s_smoothLog( "s_smoothLog", "", CVAR_NOCHEAT, "write one row per voiced channel per update to smoothlog/<name>.csv under fs_savepath" );
#if defined( USE_SOUND_MIXER )
//puncho - DL4a (R-DL-6; DR-649): the energy law by default after the owner's listening; latched at each update's top
idCVar s_distanceLaw( "s_distanceLaw", "1", CVAR_SOUND | CVAR_INTEGER, "0: the stock distance law; 1 (default): the energy law (-6 dB a doubling past each sound's near distance, a fade to silence at its reach)", 0, 1, idCmdSystem::ArgCompletion_Integer<0, 1> );
#if !defined( ID_RETAIL )
//puncho - NP0: (DR-799, print only) one line a world update and one a voiced positional channel on a baked map; 0 prints nothing
idCVar s_np0Trace( "s_np0Trace", "0", CVAR_SOUND | CVAR_INTEGER, "1: print an NP0 line each sound update for the world and each voiced positional channel; 2: the world lines only (diagnosis only)", 0, 2, idCmdSystem::ArgCompletion_Integer<0, 2> );	//puncho - NPB: 2, the world lines alone (a long walk's traces)
#endif
#endif

//puncho - R-E6-37: the s_showVoices overlay handle, at file scope so the world update holds no static state
static idOverlayHandle showVoicesOverlay;

//puncho - R-E6-24: the one open s_smoothLog file, shared by every world, and the name it was opened under
static idFile* smoothLogFile = NULL;
static char smoothLogName[128];

/*
========================
SmoothLog_Open

//puncho - R-E6-24: called only while s_smoothLog is set. Returns the file for this update's rows, opening it on a new
name (the name checked as com_loadTimelineLog's is); NULL, and the cvar cleared, when the name or the open fails
========================
*/
static idFile* SmoothLog_Open( const char* name )
{
	if( smoothLogFile != NULL && idStr::Cmp( name, smoothLogName ) == 0 )
	{
		return smoothLogFile;
	}
	if( smoothLogFile != NULL )
	{
		fileSystem->CloseFile( smoothLogFile );
		smoothLogFile = NULL;
	}
	smoothLogName[0] = '\0';
	if( !ValidDiagnosticName( name ) )
	{
		idLib::Warning( "s_smoothLog requires a plain name" );
		s_smoothLog.SetString( "" );
		return NULL;
	}
	char path[160];
	idStr::snPrintf( path, sizeof( path ), "smoothlog/%s.csv", name );
	smoothLogFile = fileSystem->OpenFileAppend( path, false, "fs_savepath" );	// no flush per row (V3-9)
	if( smoothLogFile == NULL )
	{
		idLib::Warning( "s_smoothLog: could not open %s", path );
		s_smoothLog.SetString( "" );
		return NULL;
	}
	idStr::Copynz( smoothLogName, name, sizeof( smoothLogName ) );
	if( smoothLogFile->Length() == 0 )
	{
		if( smoothLogFile->Printf( "ms,dtMs,cutReasons,masterDB,emitter,channel,excessTargetDB,excessDB,volumeDB,offTx,offTy,offTz,offX,offY,offZ,occTarget,occlusion,held,area\n" ) <= 0 )
		{
			SmoothLog_WriteFailed();
			return NULL;
		}
	}
	return smoothLogFile;
}

/*
========================
SmoothLog_WriteFailed

//puncho - R-E6-24 (V3-9): a row that could not be written stops the log: one console line, the cvar cleared, the file
closed and no world left pointing at it
========================
*/
void SmoothLog_WriteFailed()
{
	idLib::Warning( "s_smoothLog: writing smoothlog/%s.csv failed; the log is off", smoothLogName );
	s_smoothLog.SetString( "" );
	SmoothLog_Close();
}

/*
========================
SmoothLog_Close

//puncho - R-E6-24: at sound shutdown; no world keeps a pointer to the closed file
========================
*/
void SmoothLog_Close()
{
	for( int i = 0; i < soundSystemLocal.soundWorlds.Num(); i++ )
	{
		soundSystemLocal.soundWorlds[i]->smoothLog = NULL;
	}
	if( smoothLogFile != NULL )
	{
		fileSystem->CloseFile( smoothLogFile );
		smoothLogFile = NULL;
	}
	smoothLogName[0] = '\0';
}

/*
========================
idSoundWorldLocal::idSoundWorldLocal
========================
*/
idSoundWorldLocal::idSoundWorldLocal()
{
	memset( transitionEmitters, 0, sizeof( transitionEmitters ) );
	memset( transitionExpire, 0, sizeof( transitionExpire ) );
	volumeFade.Clear();
	for( int i = 0; i < SOUND_MAX_CLASSES; i++ )
	{
		soundClassFade[i].Clear();
	}
	renderWorld = NULL;

	listener.axis.Identity();
	listener.pos.Zero();
	listener.id = -1;
	listener.area = 0;

	shakeAmp = 0.0f;
	currentCushionDB = DB_SILENCE;

	localSound = AllocSoundEmitter();

	pauseFade.Clear();
	pausedTime = 0;
	accumulatedPauseTime = 0;
	isPaused = false;

	slowmoSpeed = 1.0f;
	enviroSuitActive = false;

	//puncho - R-E6-5, R-E6-19
	listenerCut = false;
	listenerCutReasons = 0;
	cutPending = 0;
	cutHeld = 0;
	cutOnNextPlace = false;
	lastListenerPosValid = false;
	lastListenerPos.Zero();
	listenerAreaHeld = false;
	lastValidListenerArea = -1;
	areaHeldTime = 0;
	areaFade.Clear();
	//puncho - R-E6-3, R-E6-24, R-E6-38: the parameter sets are filled at the top of every Update
	smoothLastUpdateUs = 0;
	smoothLog = NULL;
	memset( &gainParms, 0, sizeof( gainParms ) );
	memset( &panParms, 0, sizeof( panParms ) );
	memset( &filterParms, 0, sizeof( filterParms ) );
	updateDtMs = 0.0f;
	gainAlpha = 1.0f;
	panAlpha = 1.0f;
	filterAlpha = 1.0f;
	cutRampLeftMs = 0.0f;
	smoothSnap = true;
	smoothStepsSkipped = false;

	//puncho - SB3 (R-SB3-32): no bake until LoadMapAcoustics passes every check
	acoustics = NULL;
	acousticsParked = NULL;
	occlusion = NULL;		//puncho - SA3-E (R-SA3-23)
	acousticsLine[0] = '\0';
	acousticsLoadFile = NULL;		//puncho - SB3-W (W4-3): no load in progress
	acousticsLoadBlock = NULL;
	acousticsLoadScratch = NULL;
	acousticsLoadRows = NULL;		//puncho - NPB: (A review) no table held by a load
	acousticsLoadRowsSerial = 0;
	placeRelabels = 0;				//puncho - NPB: (DR-808 3) the first refresh walks the emitters
	placeQueueEmpty = false;
	reverb.Init( this );		//puncho - SB4-L (C-SB6m): zeroed; nothing of it runs until a baked map's begin hook
}

/*
========================
idSoundWorldLocal::~idSoundWorldLocal
========================
*/
idSoundWorldLocal::~idSoundWorldLocal()
{
	//puncho start - SB3 (R-SB3-32, DR-80): never through FreeMapAcoustics, whose SB4 end hook may start a drain.
	// Before the emitters are freed, so SA3's zeroing walk still finds them; SB4's detach runs whether or not this world
	// holds a bake, so no reverb owner or drain outlives the world
	if( acoustics != NULL )
	{
		idSoundAcoustics* it = acoustics;
		acoustics = NULL;
		idSoundOcclusion::OnMapAcousticsFreed( *this );	//puncho - SA3-E (R-SA3-23)
		DeleteAcoustics( it );
	}
	if( acousticsParked != NULL )
	{
		DeleteAcoustics( acousticsParked );
		acousticsParked = NULL;
	}
	ReleaseAcousticsLoad();		//puncho - SB3-W (W4-3): a load an Error unwound and nothing released since
	reverb.Detach();			//puncho - SB4-L (R-SB4-31, D-48): after the object's delete above, of which it reads nothing
	if( soundSystemLocal.acousticsGameWorld == this )
	{
		soundSystemLocal.acousticsGameWorld = NULL;
	}
	if( soundSystemLocal.acousticsLogWorld == this )	//puncho - SB3-T (D-37): the log never follows a deleted world
	{
		soundSystemLocal.acousticsLogWorld = NULL;
	}
	//puncho end

	if( soundSystemLocal.currentSoundWorld == this )
	{
		soundSystemLocal.currentSoundWorld = NULL;
	}

	for( int i = 0; i < emitters.Num(); i++ )
	{
		emitters[i]->Reset();
		emitterAllocator.Free( emitters[i] );
	}

	// Make sure we aren't leaking emitters or channels
	assert( emitterAllocator.GetAllocCount() == 0 );
	assert( channelAllocator.GetAllocCount() == 0 );

	emitterAllocator.Shutdown();
	channelAllocator.Shutdown();

	renderWorld = NULL;
	localSound = NULL;
}

/*
========================
idSoundWorldLocal::AllocSoundEmitter

This is called from the main thread.
========================
*/
idSoundEmitter* idSoundWorldLocal::AllocSoundEmitter()
{
	idSoundEmitterLocal* emitter = emitterAllocator.Alloc();
	emitter->Init( emitters.Append( emitter ), this );
#if defined( USE_SOUND_MIXER )
	emitter->admitBorn = ++emitterBorn;	//puncho - DL5b r2 (AXDL5B-1): its creation, the law's order of equal keys
#endif
	return emitter;
}

/*
========================
idSoundWorldLocal::AllocSoundChannel
========================
*/
idSoundChannel* idSoundWorldLocal::AllocSoundChannel()
{
	return channelAllocator.Alloc();
}

/*
========================
idSoundWorldLocal::FreeSoundChannel
========================
*/
void idSoundWorldLocal::FreeSoundChannel( idSoundChannel* channel )
{
	channel->Mute();
	channelAllocator.Free( channel );
}

/*
========================
idSoundWorldLocal::CurrentShakeAmplitude
========================
*/
float idSoundWorldLocal::CurrentShakeAmplitude()
{
	if( s_constantAmplitude.GetFloat() >= 0.0f )
	{
		return s_constantAmplitude.GetFloat();
	}
	return shakeAmp;
}

/*
========================
idSoundWorldLocal::PlaceListener
========================
*/
void idSoundWorldLocal::PlaceListener( const idVec3& origin, const idMat3& axis, const int id )
{
	if( s_lockListener.GetBool() )
	{
		return;
	}

	listener.axis = axis;
	listener.pos = origin;
	listener.id = id;

	if( renderWorld )
	{
		listener.area = renderWorld->PointInArea( origin );	// where are we?
	}
	else
	{
		listener.area = 0;
	}

	//puncho - R-E6-6, R-E6-8: the first placement after a clear or a restore is the load's cut, with the reasons
	// raised while it was waiting folded in, and skips the net; any other placement that jumps is a cut by distance
	if( cutOnNextPlace )
	{
		cutPending |= LCUT_LOAD | cutHeld;
		cutHeld = 0;
		cutOnNextPlace = false;
	}
	else if( lastListenerPosValid && ( origin - lastListenerPos ).LengthSqr() > Square( s_smoothCutDistance.GetFloat() ) )
	{
		cutPending |= LCUT_DISTANCE;
	}
	lastListenerPos = origin;
	lastListenerPosValid = true;

	//puncho - R-E6-19: outside every area, keep the last valid one for a moment instead of silencing every emitter
	// (snd_emitter.cpp's listener.area == -1 test); after s_smoothAreaHoldMs areaFade takes the world to silence.
	// A cut clears the hold, so no area from before a jump, a clear or a restore is ever held after it.
	if( cutPending != 0 )
	{
		// a cut puts every value at its target: no hold, no fade back in
		lastValidListenerArea = -1;
		listenerAreaHeld = false;
		areaFade.Clear();
	}
	if( listener.area != -1 )
	{
		lastValidListenerArea = listener.area;
		listenerAreaHeld = false;
		if( areaFade.fadeEndVolume != 0.0f )
		{
			areaFade.Fade( 0.0f, s_smoothAreaFadeMs.GetInteger(), GetSoundTime() );
		}
	}
	else if( lastValidListenerArea != -1 )
	{
		listener.area = lastValidListenerArea;
		const int soundTime = GetSoundTime();	// only here and at the fade back: the ordinary path makes no call
		if( !listenerAreaHeld )
		{
			listenerAreaHeld = true;
			areaHeldTime = soundTime;
		}
		else if( soundTime - areaHeldTime >= s_smoothAreaHoldMs.GetInteger() && areaFade.fadeEndVolume != DB_SILENCE )
		{
			areaFade.Fade( DB_SILENCE, s_smoothAreaFadeMs.GetInteger(), soundTime );
		}
	}
	else
	{
		listenerAreaHeld = false;
	}
}

/*
========================
idSoundWorldLocal::ListenerCut
========================
*/
void idSoundWorldLocal::ListenerCut( int reasons )
{
	//puncho - R-E6-6: while a clear or a restore waits for its first placement, reasons wait with it (cutHeld)
	if( cutOnNextPlace )
	{
		cutHeld |= reasons;
	}
	else
	{
		cutPending |= reasons;
	}
}

/*
========================
MapVolumeFromFadeDB

Ramp down volumes that are close to fadeDB so that fadeDB is DB_SILENCE
========================
*/
float MapVolumeFromFadeDB( const float volumeDB, const float fadeDB )
{
	if( volumeDB <= fadeDB )
	{
		return DB_SILENCE;
	}

	const float fadeOver = s_cushionFadeOver.GetFloat();
	const float fadeFrom = fadeDB + fadeOver;

	if( volumeDB >= fadeFrom )
	{
		// unchanged
		return volumeDB;
	}
	const float fadeFraction = ( volumeDB - fadeDB ) / fadeOver;

	const float mappedDB = DB_SILENCE + ( fadeFrom - DB_SILENCE ) * fadeFraction;
	return mappedDB;
}

/*
========================
AdjustForCushionChannels

In the very common case of having more sounds that would contribute to the
mix than there are available hardware voices, it can be an audible discontinuity
when a channel initially gets a voice or loses a voice.
To avoid this, make sure that the last few hardware voices are mixed with a volume
of zero, so they won't make a difference as they come and go.
It isn't obvious what the exact best volume ramping method should be, just that
it smoothly change frame to frame.
========================
*/
static float AdjustForCushionChannels( const idStaticList< idActiveChannel, MAX_HARDWARE_VOICES >& activeEmitterChannels,
									   const int uncushionedChannels, const float currentCushionDB, const float driftRate )
{

	float	targetCushionDB;
	const int uncushioned = Max( 0, uncushionedChannels );
	if( activeEmitterChannels.Num() <= uncushioned )
	{
		// we should be able to hear all of them
		targetCushionDB = DB_SILENCE;
	}
	else
	{
		// we should be able to hear all of them
		targetCushionDB = activeEmitterChannels[uncushioned].channel->volumeDB;
		if( targetCushionDB < DB_SILENCE )
		{
			targetCushionDB = DB_SILENCE;
		}
		else if( targetCushionDB > s_cushionFadeLimit.GetFloat() )
		{
			targetCushionDB = s_cushionFadeLimit.GetFloat();
		}
	}

	// linearly drift the currentTargetCushionDB towards targetCushionDB
	float	driftedDB = currentCushionDB;
	if( driftedDB < targetCushionDB )
	{
		driftedDB += driftRate;
		if( driftedDB > targetCushionDB )
		{
			driftedDB = targetCushionDB;
		}
	}
	else
	{
		driftedDB -= driftRate;
		if( driftedDB < targetCushionDB )
		{
			driftedDB = targetCushionDB;
		}
	}

	// ramp the lower sound volumes down
	for( int i = 0; i < activeEmitterChannels.Num(); i++ )
	{
		idSoundChannel* chan = activeEmitterChannels[i].channel;
		chan->volumeDB = MapVolumeFromFadeDB( chan->volumeDB, driftedDB );
	}

	return driftedDB;
}

#if defined( USE_SOUND_MIXER )
/*
========================
AdjustForCushionRooms

//puncho - R3b3 (R-R3-45): the cushion stays a dry-volume policy after the key's selection. The admitted channels whose
dry is audible (strictly above -60), by that dry descending, ties in the list's order, at most 127 in a local array;
the cutoff is the u-th of them (u = maxEmitterChannels - s_cushionFadeChannels), clamped as today; today's drift and
mapping move only their dry volumeDB. A wet-only channel stays at -60; no frozen input, key, w or power is written.
//puncho - R3b3 (DR-570 ruling 3): the rule is snd_roomsend.h's SndRoomCushion_Apply, which the integration host runs
//puncho - R3b3 round 2 (AXR3b3S-5): in place (SndRoomCushion_ApplyInPlace) over one dB array, 1,016 B with its index
array; equal dry values in the world loop's visit order (build 109's tie), a wet-only channel's dry -60
========================
*/
static float AdjustForCushionRooms( const idStaticList< idActiveChannel, MAX_HARDWARE_VOICES >& activeEmitterChannels,
									const int maxEmitterChannels, const float currentCushionDB, const float driftRate, idSoundReverb& reverb )
{
	float db[SND_ROOMSEND_MAX_DRY];
	const int count = Min( activeEmitterChannels.Num(), ( int )SND_ROOMSEND_MAX_DRY );
	// R-R3-54: each admitted channel's rank in the key's order and its cushion, in this serial's capture record (its
	// pre-cushion dry before the in-place cushion)
	const bool capture = reverb.RoomCaptureEnabled();
	for( int i = 0; i < count; i++ )
	{
		idSoundChannel* chan = activeEmitterChannels[i].channel;
		db[i] = chan->volumeDB;
		if( capture && chan->roomCap != NULL && chan->roomCapSerial == reverb.RoomSerial() )
		{
			chan->roomCap->f[RSC_F_CUSHION_PRE] = db[i];
		}
	}
	const auto visit = [&activeEmitterChannels]( const int i )
	{
		return activeEmitterChannels[i].channel->roomState.record.traversal;
	};
	float targetDB = DB_SILENCE;
	const float driftedDB = SndRoomCushion_ApplyInPlace( db, count, maxEmitterChannels, s_cushionFadeChannels.GetInteger(),
							s_cushionFadeLimit.GetFloat(), s_cushionFadeOver.GetFloat(), currentCushionDB, driftRate, targetDB, visit );
	for( int i = 0; i < count; i++ )
	{
		idSoundChannel* chan = activeEmitterChannels[i].channel;
		chan->volumeDB = db[i];
		if( capture && chan->roomCap != NULL && chan->roomCapSerial == reverb.RoomSerial() )
		{
			chan->roomCap->i[RSC_I_RANK] = i;
			chan->roomCap->f[RSC_F_CUSHION_CUTOFF] = targetDB;
			chan->roomCap->f[RSC_F_CUSHION_POST] = chan->volumeDB;
		}
	}
	return driftedDB;
}
#endif

/*
========================
idSoundWorldLocal::ListenerPass

//puncho - SB3-K (R-SB3-11, R-SB3-13, R-SB3-28): the gate of this update, or NULL for the ungated arm. Called by Update
only with the published object (current is acoustics). s_acoustics is read once per update while a bake is loaded: 0
parks it here and prints its line (ParkAcoustics; Update takes it up again at 1 or 2). Until the load's own cut (a cut
whose reasons hold LCUT_LOAD) the object is not armed and nothing of the listener or the render world is read, so a
respawn cut raised during the load never arms. Each update that returns the gate reads every double portal's state;
statesChanged says whether any byte moved
========================
*/
idSoundAcoustics* idSoundWorldLocal::ListenerPass( idSoundAcoustics* current )
{
	extern idCVar s_acoustics;

	if( s_acoustics.GetInteger() == 0 )
	{
		ParkAcoustics( UnhookAcoustics() );
		return NULL;
	}
	if( !current->armed )
	{
		if( !listenerCut || ( listenerCutReasons & LCUT_LOAD ) == 0 )
		{
			return NULL;
		}
		current->armed = true;
	}

	// C-SB5c: one virtual call and a compare per double portal per armed update
	assert( renderWorld != NULL );		// a bake is published only for a world with a render world (R-SB3-4 step 0)
	bool changed = false;
	for( int p = 0; p < current->numPortals; p++ )
	{
		const uint8 state = ( uint8 )renderWorld->GetPortalState( p + 1 );
		if( state != current->states[p] )
		{
			current->states[p] = state;
			changed = true;
		}
	}
	current->statesChanged = changed;
	return current;
}

#if defined( USE_SOUND_MIXER )
/*
========================
idSoundWorldLocal::ReserveKept

//puncho - DL8b1 (DR-631, DR-632: the changing ranks): before any winner takes a voice, each winner without one reserves
the slot its own kept life holds (a law switch since that life's last commit: the mixer may still play it there), so no
entrant's ordinary allocation takes it first (a new winner ahead of it in rank took A's still-free slot: A restarted at
.008 against .320). A provisional life on that slot (an entrant the switch put there, no publication of it acknowledged)
is moved: its channel muted here, then a new voice for it in its own update. Every slot a winner's acknowledged life
can take back is so reserved before any entrant is given one. Under a law held no record is claimed: nothing changes
========================
*/
bool idSoundWorldLocal::ReserveKept( const idStaticList< idActiveChannel, MAX_HARDWARE_VOICES >& winners )
{
	bool reserved = false;
	for( int i = 0; i < winners.Num(); i++ )
	{
		idSoundChannel* const chan = winners[i].channel;
		if( chan->hardwareVoice != NULL )
		{
			continue;
		}
		idSoundVoice* holder = NULL;
		int result = chan->ReserveKept( holder );
		for( int j = 0; result == 2 && j < winners.Num(); j++ )
		{
			idSoundChannel* const other = winners[j].channel;
			if( other->hardwareVoice == holder )
			{
				other->Mute();
				result = chan->ReserveKept( holder );
				break;
			}
		}
		reserved = ( result == 1 ) || reserved;
	}
	return reserved;
}

/*
========================
idSoundWorldLocal::WalkIdle

//puncho - DL8b1 (AXDL4R2-2): under the law, the edges this update's walks left idle (a ticket window whose walkers did
not come: an alternating cohort read nothing for 512 updates) go to the walkers the first pass deferred, a longer wait
first, then the older ticket at the last age, then the later emitter (the loop's order), each within the rest of its
share (snd_distance_walk.h's SndWalk_Second): no edge idles while one of them could read it. The list is emptied
========================
*/
class idSort_WalkSecond : public idSort_Quick< idSoundEmitterLocal*, idSort_WalkSecond >
{
public:
	int Compare( idSoundEmitterLocal* const& a, idSoundEmitterLocal* const& b ) const
	{
		if( SndWalk_Before( a->walk, b->walk ) )
		{
			return -1;
		}
		if( SndWalk_Before( b->walk, a->walk ) )
		{
			return 1;
		}
		return b->index - a->index;
	}
};

void idSoundWorldLocal::WalkIdle()
{
	if( walkDeferred.Num() > 0 && distanceLaw != SND_DISTANCE_MODE_STOCK && SndWalk_Idle( walks ) > 0 )
	{
		walkDeferred.SortWithTemplate( idSort_WalkSecond() );
		for( int i = 0; i < walkDeferred.Num() && SndWalk_Idle( walks ) > 0; i++ )
		{
			walkDeferred[i]->WalkAgain();
		}
	}
	walkDeferred.SetNum( 0 );
}

//puncho start - NPB: (NP-DESIGN r2 B1)
/*
========================
idSoundWorldLocal::RefreshSoundPlaces

The sounds' traced places, after the reverb's update and before the emitters read them: every emitter whose place of this stamp
and epoch is still the trace-free label (UpdateRoomArea made it), nearest the listener first, takes the traced label (PlaceLabel,
up to SND_PLACE_TRIES traces) corrected on the planes within 160 units, while SND_PLACE_SOUND_TRACES are left this update. The
rest wait, playing on the trace-free label. The listener's own emitter has none. No trace without a collision map
========================
*/
sndPlaceCost_t sndPlaceCost;		//puncho - NPB: (DR-808 3) snd_local.h's; s_mixerTiming resets and prints it

static const int SND_PLACE_SOUND_TRACES = 64;
static const int SND_PLACE_QUEUE = 512;
struct sndPlaceQueued_t
{
	float	distSqr;
	int		emitter;
};
static ID_INLINE bool Snd_PlaceBefore( const sndPlaceQueued_t& a, const sndPlaceQueued_t& b )
{
	return a.distSqr < b.distSqr || ( a.distSqr == b.distSqr && a.emitter < b.emitter );
}

void idSoundWorldLocal::RefreshSoundPlaces()
{
	reverb.placeSoundTraces = 0;
	reverb.placeSoundPending = 0;
	if( !reverb.PlaceOn() || acoustics == NULL || occlusion == NULL )
	{
		placeQueueEmpty = false;		// a later refresh walks the emitters again
		return;
	}
	//puncho - NPB: (DR-808 3) an emitter waits for its trace only after UpdateRoomArea made its trace-free place: with none made since a
	// refresh that left none waiting, the walk below would find none
	if( placeRelabels == 0 && placeQueueEmpty )
	{
		return;
	}
	placeRelabels = 0;
	const unsigned int stamp = reverb.PlaceStamp();
	const unsigned int epoch = reverb.RoomSourceEpoch();
	sndPlaceQueued_t queue[SND_PLACE_QUEUE];
	int numQueued = 0;
	for( int e = 0; e < emitters.Num(); e++ )
	{
		const idSoundEmitterLocal* emitter = emitters[e];
		if( emitter->placeStamp != stamp || emitter->placeEpoch != epoch || emitter->placeTraced || emitter->emitterId == listener.id )
		{
			continue;
		}
		reverb.placeSoundPending++;
		if( numQueued == SND_PLACE_QUEUE )
		{
			continue;		// waits for a later update
		}
		// a binary min-heap, the nearest on top
		sndPlaceQueued_t made;
		made.distSqr = ( emitter->placeOrigin - listener.pos ).LengthSqr();
		made.emitter = e;
		int i = numQueued++;
		while( i > 0 && Snd_PlaceBefore( made, queue[( i - 1 ) / 2] ) )
		{
			queue[i] = queue[( i - 1 ) / 2];
			i = ( i - 1 ) / 2;
		}
		queue[i] = made;
	}
	placeQueueEmpty = ( reverb.placeSoundPending == 0 );
	if( collisionModelManager == NULL || collisionModelManager->GetNumModels() <= 0 )
	{
		return;
	}
	while( numQueued > 0 && reverb.placeSoundTraces + SND_PLACE_TRIES <= SND_PLACE_SOUND_TRACES )
	{
		const int e = queue[0].emitter;
		const sndPlaceQueued_t last = queue[--numQueued];
		int i = 0;
		for( ;; )
		{
			int down = 2 * i + 1;
			if( down >= numQueued )
			{
				break;
			}
			if( down + 1 < numQueued && Snd_PlaceBefore( queue[down + 1], queue[down] ) )
			{
				down++;
			}
			if( !Snd_PlaceBefore( queue[down], last ) )
			{
				break;
			}
			queue[i] = queue[down];
			i = down;
		}
		queue[i] = last;
		idSoundEmitterLocal* emitter = emitters[e];
		bool voiced = false;		//puncho - NPB: (DR-808 3) the count: was a voice playing it
		for( int c = 0; c < emitter->channels.Num() && !voiced; c++ )
		{
			voiced = ( emitter->channels[c]->hardwareVoice != NULL );
		}
		sndPlaceCost.counts[voiced ? SND_COUNT_VOICED : SND_COUNT_SILENT]++;
		int probe = -1;
		bool reached = true;
		// B5: pass ShutDoorBlocked so sounds near closed mover doors cannot trace through them into the wrong room.
		const int label = acoustics->PlaceLabel( emitter->placeOrigin, SND_PLACE_TRIES, probe, reverb.placeSoundTraces, reached,
												 occlusion != NULL ? idSoundOcclusion::ShutDoorBlocked : NULL, occlusion );
		if( label >= 0 )
		{
			//puncho - NPB r1: the correction chained (item 13)
			const int room = occlusion->PlaceCorrectChain( label, emitter->placeOrigin.ToFloatPtr() );
			reverb.placeRelabelled += ( room != emitter->roomPlace ) ? 1 : 0;	// the trace moved its room (a wall between it and the nearest probe)
			emitter->roomPlace = room;
			emitter->roomPlaceProbe = probe;
		}
		emitter->placeTraced = true;
		reverb.placeSoundPending--;
	}
	placeQueueEmpty = ( reverb.placeSoundPending == 0 );		//puncho - NPB: (DR-808 3)
}
//puncho end
#endif

/*
========================
idSoundWorldLocal::UpdateBody

//puncho - SB3-K (R-SB3-21, R-SB3-23, R-SB3-24): Update's body, moved whole, one instantiation per arm. The template
constant folds in both whether or not the body is inlined, and every line that exists only for a baked map sits
under if( gated ), so UpdateBody< false > is today's code. gate is ListenerPass's result (NULL on the ungated arm);
logRows: the acoustics log follows this world. The places W1 and W2 are the later lanes', L1 is SB3-T's on both arms
========================
*/
template< bool gated >
ID_FORCE_INLINE void idSoundWorldLocal::UpdateBody( idSoundAcoustics* gate, bool logRows, bool mixRows ) //puncho - C3a-R (R-C3a-10)
{
	// ------------------
	// Update emitters
	//
	// Only loop through the list once to avoid extra cache misses
	// ------------------

	// The naming convention is weird here because we reuse the name "channel"
	// An idSoundChannel is a channel on an emitter, which may have an explicit channel assignment or SND_CHANNEL_ANY
	// A hardware channel is a channel from the sound file itself (IE: left, right, LFE)
	// We only allow MAX_HARDWARE_CHANNELS channels, which may wind up being a smaller number of idSoundChannels
	idStaticList< idActiveChannel, MAX_HARDWARE_VOICES > activeEmitterChannels;
	int	maxEmitterChannels = s_maxEmitterChannels.GetInteger() + 1;	// +1 to leave room for insert-before-sort
	if( maxEmitterChannels > MAX_HARDWARE_VOICES )
	{
		maxEmitterChannels = MAX_HARDWARE_VOICES;
	}

	int activeHardwareChannels = 0;
	int	totalHardwareChannels = 0;
	int	totalEmitterChannels = 0;

	int currentTime = GetSoundTime();

	// W1: SB4, then SA3
	// Prune completed one-shot emitters BEFORE BeginWays/PlanStraightLegs so dead emitters never consume straight-leg budget grants.
	for( int e = emitters.Num() - 1; e >= 0; e-- )
	{
		if( !IsCarriedEmitter( emitters[e] ) && emitters[e]->CheckForCompletion( currentTime ) )
		{
			emitters[e]->Reset();
			emitterAllocator.Free( emitters[e] );
			int lastEmitter = emitters.Num() - 1;
			if( e != lastEmitter )
			{
				emitters[e] = emitters[lastEmitter];
				emitters[e]->index = e;
			}
			emitters.SetNum( lastEmitter );
		}
	}

	if( gated )
	{
#if defined( USE_SOUND_MIXER )
		double costStart = Sys_GetClockTicks();		//puncho - NPB: (DR-808 3) the parts' clock
#endif
		reverb.Update();		//puncho - SB4-L (R-SB4-8 to R-SB4-14, R-SB4-30): arm, lookup, zone, arm walk; declares nothing here (D-46)
#if defined( USE_SOUND_MIXER )
		SndCost_Add( SND_COST_REVERB, costStart );
		costStart = Sys_GetClockTicks();
#endif
		if( gate->IsArmed() )
		{
			occlusion->BeginFrame( *gate, listener.pos, listener.area, ( soundSystemLocal.acousticsLogWorld == this ) ? emitters.Num() : 0 );	//puncho - SA3-E (R-SA3-26): E6's held area, no W1 local
		}
#if defined( USE_SOUND_MIXER )
		occlusion->BeginWays( *this );	//puncho - NPC: (C1, C6) s_occlusionWays latched, the room flood from P before the emitters, the straight legs' plan
		SndCost_Add( SND_COST_BEGIN, costStart );
		costStart = Sys_GetClockTicks();
		RefreshSoundPlaces();	//puncho - NPB: (B1) before the emitters read their places
		SndCost_Add( SND_COST_REFRESH, costStart );
#endif
	}

#if defined( USE_SOUND_MIXER )
	int roomVisit = 0;	//puncho - R3b3 round 2 (AXR3b3S-5): the visit order of this update's channels
	//puncho - DL5b (R-DL-10): the latched law's admission (snd_roomsend.h's SndRoomLaw_*) and this update's stamp
	const bool energy = ( distanceLaw != SND_DISTANCE_MODE_STOCK );
	admitSerial = ( admitSerial + 1u != 0u ) ? admitSerial + 1u : 1u;
#endif
	for( int e = emitters.Num() - 1; e >= 0; e-- )
	{
		if( gated )
		{
			emitters[e]->UpdateGated( currentTime );
		}
		else
		{
			emitters[e]->Update( currentTime );
		}

		totalEmitterChannels += emitters[e]->channels.Num();

		// sort the active channels into the hardware list
		for( int i = 0; i < emitters[e]->channels.Num(); i++ )
		{
			idSoundChannel* channel = emitters[e]->channels[i];

			// check if this channel contributes at all
			const bool canMute = channel->CanMute();
#if defined( USE_SOUND_MIXER )
			channel->roomState.record.traversal = roomVisit++;	//puncho - R3b3 round 2 (AXR3b3S-5): the cushion's tie
			//puncho - R3b3 (R-R3-45): a record of this serial and epoch is admitted and sorted by its finite key (its dry or
			// its wet audible), any other channel by today's dry volume; CanMute and its bonus as they were
			const bool roomCurrent = gated && SndRoomAdmit_Current( channel->roomState.record, reverb.RoomSourceEpoch(),
									 reverb.RoomSerial() );
			const float admitDB = SndRoomAdmit_Db( roomCurrent, channel->RoomKeyDb(), channel->volumeDB );
			//puncho start - DL5b (R-DL-10, AXDL4-12, AXDL5A-10): under the law the key is a receiver gain: a current
			// record's max( D, sqrt( W^2 + C^2 ) ), any other channel's playable pre-cushion dry D alone (a stale wet
			// stamp gives D only), with H1's clamp and the world's add (0.0f, as H1 is called below); muted at or below F
			// and sorted by the gain itself, never quantized. The stock law's dB and hundredths as above. Every channel
			// keeps the raw pre-cushion dry it was admitted by (the cushion maps volumeDB in place), its key and, after
			// the loop, its rank
			const float admitGain = energy ? SndRoomLaw_AdmitGain( roomCurrent && channel->roomState.record.law.energy,
									channel->roomState.record.estimate.keyGain, channel->volumeDB, 0.0f,
									( channel->parms.soundShaderFlags & SSF_UNCLAMPED ) != 0 ) : 0.0f;
			channel->dryPreDb = channel->volumeDB;
			channel->admitKey = energy ? admitGain : admitDB;
			channel->admitRank = -1;
			channel->admitSerial = admitSerial;
			//puncho end
			//puncho - DL5b r2 (AXDL5B-1): its place in the law's stable order of equal keys (the emitter's creation, newest
			// first, then the channel's place in it), which no swap of a finished emitter into another slot moves
			channel->admitTie = SndRoomLaw_TieOrder( emitters[e]->admitBorn, i );
			if( energy ? SndRoomLaw_Muted( canMute, admitGain ) : ( canMute && admitDB <= DB_SILENCE ) )
#else
			if( canMute && channel->volumeDB <= DB_SILENCE )
#endif
			{
#if !defined(USE_OPENAL)
				channel->Mute();
				continue;
#endif
			}

			// Calculate the sort key.
			// VO can't be stopped and restarted accurately, so always keep VO channels by adding a large value to the sort key.
#if defined( USE_SOUND_MIXER )
			//puncho - DL5b (R-DL-10): the law's operand is the gain's order (SndRoomLaw_SortKey), the stock law's as before
			const int sortKey = energy ? SndRoomLaw_SortKey( admitGain, canMute ) :
								idMath::Ftoi( admitDB * 100.0f + ( canMute ? 0.0f : 100000.0f ) );
#else
			const int sortKey = idMath::Ftoi( channel->volumeDB * 100.0f + ( canMute ? 0.0f : 100000.0f ) );
#endif

			// Keep track of the total number of hardware channels.
			// This is done after calculating the sort key to avoid a load-hit-store that
			// would occur when using the sort key in the loop below after the Ftoi above.
			const int sampleChannels = channel->leadinSample->NumChannels();
			totalHardwareChannels += sampleChannels;

			// Find the location to insert this channel based on the sort key.
			int insertIndex = 0;
			for( insertIndex = 0; insertIndex < activeEmitterChannels.Num(); insertIndex++ )
			{
				if( sortKey > activeEmitterChannels[insertIndex].sortKey )
				{
					break;
				}
#if defined( USE_SOUND_MIXER )
				//puncho - DL5b r2 (AXDL5B-1): under the law an equal key goes before the equals it precedes in that order
				if( energy && SndRoomLaw_TieFirst( sortKey, channel->admitTie, activeEmitterChannels[insertIndex].sortKey,
												   activeEmitterChannels[insertIndex].channel->admitTie ) )
				{
					break;
				}
#endif
			}

			// Only insert at the end if there is room.
			if( insertIndex == activeEmitterChannels.Num() )
			{
				// Always leave one spot free in the 'activeEmitterChannels' so there is room to insert sort a potentially louder sound later.
				if( activeEmitterChannels.Num() + 1 >= activeEmitterChannels.Max() || activeHardwareChannels + sampleChannels > MAX_HARDWARE_CHANNELS )
				{
					// We don't have enough voices to play this, so mute it if it was playing.
					channel->Mute();
					continue;
				}
			}

			// We want to insert the sound at this point.
			activeEmitterChannels.Insert( idActiveChannel( channel, sortKey ), insertIndex );
			activeHardwareChannels += sampleChannels;

			// If we are over our voice limit or at our channel limit, mute sounds until it fits.
			// If activeEmitterChannels is full, always remove the last one so there is room to insert sort a potentially louder sound later.
			while( activeEmitterChannels.Num() == maxEmitterChannels || activeHardwareChannels > MAX_HARDWARE_CHANNELS )
			{
				const int indexToRemove = activeEmitterChannels.Num() - 1;
				idSoundChannel* const channelToMute = activeEmitterChannels[ indexToRemove ].channel;
				channelToMute->Mute();
				activeHardwareChannels -= channelToMute->leadinSample->NumChannels();
				activeEmitterChannels.RemoveIndex( indexToRemove );
			}
		}
	}

#if defined( USE_SOUND_MIXER )
	//puncho - DL5b (R-DL-10): each winner's place once every loser is dropped, for s_distanceAdmit
	for( int i = 0; i < activeEmitterChannels.Num(); i++ )
	{
		activeEmitterChannels[i].channel->admitRank = i;
	}
#endif

	//puncho - R-E6-28: the cushion drifts by the measured time, so it keeps its rate below the engine's Hz
	const float secondsThisUpdate = updateDtMs * 0.001f;

	// ------------------
	// In the very common case of having more sounds that would contribute to the
	// mix than there are available hardware voices, it can be an audible discontinuity
	// when a channel initially gets a voice or loses a voice.
	// To avoid this, make sure that the last few hardware voices are mixed with a volume
	// of zero, so they won't make a difference as they come and go.
	// It isn't obvious what the exact best volume ramping method should be, just that
	// it smoothly change frame to frame.
	// ------------------
	const int uncushionedChannels = maxEmitterChannels - s_cushionFadeChannels.GetInteger();
#if defined( USE_SOUND_MIXER )
	//puncho - R3b3 (R-R3-45): once the key selected a channel, the cushion's cutoff is the dry order's, not the list's
	bool roomKeyed = false;
	for( int i = 0; gated && i < activeEmitterChannels.Num() && !roomKeyed; i++ )
	{
		roomKeyed = SndRoomAdmit_Current( activeEmitterChannels[i].channel->roomState.record, reverb.RoomSourceEpoch(),
										  reverb.RoomSerial() );
	}
	//puncho - DL5b (R-DL-10): under the law the list is in the gain's order on either arm, so its cushion is always the
	// dry's own order on the raw pre-cushion dB (a clamped dry and the world's add can reorder the two)
	if( roomKeyed || energy )
	{
		currentCushionDB = AdjustForCushionRooms( activeEmitterChannels, maxEmitterChannels, currentCushionDB,
						   s_cushionFadeRate.GetFloat() * secondsThisUpdate, reverb );
	}
	else
#endif
	currentCushionDB = AdjustForCushionChannels( activeEmitterChannels, uncushionedChannels,
					   currentCushionDB, s_cushionFadeRate.GetFloat() * secondsThisUpdate );

	// ------------------
	// Update Hardware
	// ------------------
	shakeAmp = 0.0f;

	idStr showVoiceTable;
	bool showVoices = s_showVoices.GetBool();
	if( showVoices )
	{
#if defined( USE_SOUND_MIXER )
		//puncho - C3e-C: this backend has one stream and no zombie voices.
		showVoiceTable.Format( "currentCushionDB: %5.1f  freeVoices: %i mixed: %i block: %u us\nacoustics: %s", currentCushionDB,
			soundSystemLocal.hardware.GetNumFreeVoices(), soundSystemLocal.hardware.GetStatus().voicesMixed,
			soundSystemLocal.hardware.GetStatus().blockUs, AcousticsState() );
#else
#if !defined(USE_OPENAL) && defined(_MSC_VER) //puncho - R-E6-15, R-E6-18: XAudio2's queued buffers over its embedded contexts; created and destroyed source voices
		showVoiceTable.Format( "currentCushionDB: %5.1f  freeVoices: %i zombieVoices: %i buffers:%i/%i voicesCreated: %i voicesDestroyed: %i\nacoustics: %s", currentCushionDB, //puncho - SB3-T (D-7, TL8-3, DR-213)
							   soundSystemLocal.hardware.GetNumFreeVoices(), soundSystemLocal.hardware.GetNumZombieVoices(),
							   soundSystemLocal.hardware.GetNumQueuedBuffers(), soundSystemLocal.hardware.GetNumBufferContexts(),
							   soundSystemLocal.hardware.GetNumVoicesCreated(), soundSystemLocal.hardware.GetNumVoicesDestroyed(), AcousticsState() );
#else
		showVoiceTable.Format( "currentCushionDB: %5.1f  freeVoices: %i zombieVoices: %i buffers:%i/%i\nacoustics: %s", currentCushionDB, //puncho - SB3-T (D-7, TL8-3, DR-213)
							   soundSystemLocal.hardware.GetNumFreeVoices(), soundSystemLocal.hardware.GetNumZombieVoices(),
							   soundSystemLocal.activeStreamBufferContexts.Num(), soundSystemLocal.freeStreamBufferContexts.Num(), AcousticsState() );
#endif
#endif
		//puncho - SB3-T (DR-213): keep the suffix out of Format's outgoing argument area; no new Update local.
		showVoiceTable += acoustics != NULL ? ( acoustics->IsArmed() ? ", armed\n" : ", not armed\n" ) : "\n";
	}
#if defined( USE_SOUND_MIXER )
	const bool keptReserved = ReserveKept( activeEmitterChannels );	//puncho - DL8b1 (DR-631, DR-632): before any update
#endif
	for( int i = 0; i < activeEmitterChannels.Num(); i++ )
	{
		idSoundChannel* chan = activeEmitterChannels[i].channel;
		if( gated )
		{
			chan->UpdateHardwareGated( 0.0f, currentTime );
		}
		else
		{
			chan->UpdateHardware( 0.0f, currentTime );
		}

		if( showVoices )
		{
			idStr voiceLine;
			voiceLine.Format( "%5.1f db [%3i:%2i] %s", chan->volumeDB, chan->emitter->index, chan->logicalChannel, chan->CanMute() ? "" : " <CANT MUTE>\n" );
			idSoundSample* leadinSample = chan->leadinSample;
			idSoundSample* loopingSample = chan->loopingSample;
			if( loopingSample == NULL )
			{
				voiceLine.Append( va( "%ikhz*%i %s\n", leadinSample->SampleRate() / 1000, leadinSample->NumChannels(), leadinSample->GetName() ) );
			}
			else if( loopingSample == leadinSample )
			{
				voiceLine.Append( va( "%ikhz*%i <LOOPING> %s\n", leadinSample->SampleRate() / 1000, leadinSample->NumChannels(), leadinSample->GetName() ) );
			}
			else
			{
				voiceLine.Append( va( "%ikhz*%i %s | %ikhz*%i %s\n", leadinSample->SampleRate() / 1000, leadinSample->NumChannels(), leadinSample->GetName(), loopingSample->SampleRate() / 1000, loopingSample->NumChannels(), loopingSample->GetName() ) );
			}
			showVoiceTable += voiceLine;
		}

		// Calculate shakes
		if( chan->hardwareVoice == NULL )
		{
			continue;
		}

		shakeAmp += chan->parms.shakes * chan->hardwareVoice->GetGain() * chan->currentAmplitude;
	}
#if defined( USE_SOUND_MIXER )
	if( keptReserved )
	{
		idSoundVoice::Unreserve();	//puncho - DL8b1: a reservation no winner took lasts no longer than these updates
	}
	//puncho - TE8: the source echoes, once the channels' updates above have noted the blocked sounds of his room (ungated, or
	// with the switch off, none are noted and every line goes free)
	reverb.UpdateSourceEchoes( listener.pos );
#endif
	if( showVoices )
	{
		//puncho - R-E6-37: file scope; AXV-5 (DR-474): a '%' in a sample name is text, not a format
		console->PrintOverlay( showVoicesOverlay, JUSTIFY_LEFT, "%s", showVoiceTable.c_str() );
	}

	// W2: SB3-T
	if( gated )
	{
		if( s_acousticsShow.GetInteger() != 0 )	//puncho - SB3-T (D-46): no local in the inlined body
		{
			DrawAcoustics( s_acousticsShow.GetInteger() );	//puncho - SB3-T (OP8-1): no gate pointer kept for W2
		}
	}

	// L1: SB3-T, both arms
	if( logRows )	//puncho - SB3-T (D-46, DR-210): the row scratch stays out of Update's stack
	{
		AcousticsLog_World( activeEmitterChannels, currentTime );	//puncho - SB3-T (OP8-1, DR-211): no local or count argument
	}
	if( mixRows )	//puncho - C3a-R: scratch stays out of Update
	{
		MixRecord_World( activeEmitterChannels, currentTime );
	}
}

/*
========================
idSoundWorldLocal::Update
========================
*/
void idSoundWorldLocal::Update()
{
#if defined( USE_SOUND_MIXER )
#if !defined( ID_RETAIL )
	//puncho start - NP0: (DR-799, print only) s_np0Trace 1: what the last update and the hardware's tick after it left for the mixer,
	// one line: the listener, P, Zc, its candidate and dwell, each room track's early and late gain and filter (RoomTrackWant: the last
	// preparation's) with its level and role, P's traced echo set (TE7) and the source lines (TE8). Nothing here runs at 0 but the test
	if( s_np0Trace.GetInteger() != 0 && soundSystemLocal.currentSoundWorld == this && reverb.armed )
	{
		char np0Line[1536];
		int np0Used = idStr::snPrintf( np0Line, ( int )sizeof( np0Line ), "NP0 w t %d ser %u dt %.2f L %.2f %.2f %.2f la %d held %d P %d Zc %d cand %d dwell %.1f",
									   GetSoundTime(), reverb.RoomSerial(), updateDtMs, listener.pos.x, listener.pos.y, listener.pos.z, listener.area,
									   reverb.held ? 1 : 0, reverb.PhysicalZone(), reverb.zone, reverb.candidate, reverb.dwellMs );
		for( int z = 0; z < 4; z++ )
		{
			sndRoomWant_t np0Want;
			memset( &np0Want, 0, sizeof( np0Want ) );
			float np0Level = 0.0f, np0Alpha = 0.0f, np0Rho = 0.0f;
			const bool np0WantOk = reverb.RoomTrackWant( z, np0Want );
			const bool np0ViewOk = reverb.GetRoomTrackView( z, np0Level, np0Alpha, np0Rho );
			np0Used += idStr::snPrintf( np0Line + np0Used, ( int )sizeof( np0Line ) - np0Used, " r%d %d %.5f %.5f %.5f %d %.2f %.3f", z, np0WantOk ? 1 : 0,
										np0Want.earlyGain, np0Want.lateGain, np0Want.filterCoef, np0ViewOk ? 1 : 0, np0Level, np0Rho );
		}
		sndMixEarly_t np0Set;
		if( reverb.ListenerEchoes( reverb.EchoRoom(), np0Set ) )	//puncho - NPB: E's set under s_acousticPlace (P's off)
		{
			double np0Energy = 0.0;
			for( int k = 0; k < np0Set.numTaps; k++ )
			{
				np0Energy += ( double )np0Set.taps[k].gain[0][1] * np0Set.taps[k].gain[0][1] + ( double )np0Set.taps[k].gain[1][1] * np0Set.taps[k].gain[1][1];
			}
			np0Used += idStr::snPrintf( np0Line + np0Used, ( int )sizeof( np0Line ) - np0Used, " te7 %u %d %.4f %.4f %.6f", np0Set.serial, ( int )np0Set.numTaps,
										np0Set.cut, np0Set.refill, np0Energy );
		}
		else
		{
			np0Used += idStr::snPrintf( np0Line + np0Used, ( int )sizeof( np0Line ) - np0Used, " te7 0 0 0 0 0" );
		}
		for( int i = 0; i < SND_MIX_SOURCE_LINES; i++ )
		{
			sndMixSource_t np0Source;
			const void* np0Voice = NULL;
			if( reverb.SourceEcho( i, np0Source, &np0Voice ) )
			{
				//puncho - NPB: (DR-808 2) q and sigma to 6 figures: at 4 places a q of 0.0003 to 0.0004 read as a 1.25 dB step of TE8's feed
				np0Used += idStr::snPrintf( np0Line + np0Used, ( int )sizeof( np0Line ) - np0Used, " te8 %d %u %d %.4f %.6g %.6g %d", i, np0Source.serial,
											( int )np0Source.numTaps, np0Source.u, np0Source.q, np0Source.sigma, ( np0Voice != NULL ) ? 1 : 0 );
			}
		}
		common->Printf( "%s\n", np0Line );
		//puncho start - NPB: (gates B) under s_acousticPlace one more line: P, the echo room E, its factor, rise and time since he
		// left it, each weighted room, the place traces (his, the sounds') and the sounds waiting, the room flood's pool
		if( reverb.PlaceOn() )
		{
			char npbLine[4096];
			int npbUsed = idStr::snPrintf( npbLine, ( int )sizeof( npbLine ), "NPB w t %d ser %u P %d E %d ef %.4f lt %d st %d pend %d pool %d full %d w",
										   GetSoundTime(), reverb.RoomSerial(), reverb.PhysicalZone(), reverb.EchoRoom(), reverb.EchoFactor(),
										   reverb.placeListenerTraces, reverb.placeSoundTraces, reverb.placeSoundPending,
										   ( occlusion != NULL ) ? occlusion->RoomFloodMostLabels() : 0, ( occlusion != NULL ) ? occlusion->RoomFloodFull() : 0 );
			// each room with a weight or a glide above silence, or a track of the last preparation: its e, its glided e and 1 - e, its
			// track's early and late gain, filter and role
			for( int z = 0; z < ( ( acoustics != NULL ) ? acoustics->NumZones() : 0 ) && npbUsed < ( int )sizeof( npbLine ) - 96; z++ )
			{
				const float npbE = reverb.RoomPlaceWeight( z );
				const float npbG = reverb.RoomPlaceGlided( z );
				sndRoomWant_t npbWant;
				memset( &npbWant, 0, sizeof( npbWant ) );
				const bool npbOk = reverb.RoomTrackWant( z, npbWant );
				if( npbE > 0.0f || npbG > 0.0f || z == reverb.EchoRoom() || npbOk )
				{
					float npbLevel = 0.0f, npbAlpha = 0.0f, npbRho = 0.0f;
					reverb.GetRoomTrackView( z, npbLevel, npbAlpha, npbRho );
					npbUsed += idStr::snPrintf( npbLine + npbUsed, ( int )sizeof( npbLine ) - npbUsed, " r %d %.4f %.4f %.4f %d %.5f %.5f %.5f %.3f", z, npbE,
												npbG, reverb.RoomPlaceGlidedOff( z ), npbOk ? 1 : 0, npbWant.earlyGain, npbWant.lateGain, npbWant.filterCoef, npbRho );
				}
			}
			common->Printf( "%s\n", npbLine );
			//puncho - NPB r1: (round 1's gates) his label and whether a probe was seen, the openings his correction tried and which named
			// the room (-1 none), the shut doors listed, the openings whose far room is not the bake's and their traces this map, the room
			// route memo's asks and hits this map
			if( occlusion != NULL )
			{
				common->Printf( "NPC w t %d P %d L %d seen %d tried %d took %d shut %d chain %d cross %d memo %u %u\n", GetSoundTime(), reverb.PhysicalZone(),
								reverb.PlaceListenerLabel(), reverb.PlaceListenerSeen() ? 1 : 0, reverb.PlaceListenerTried(), reverb.PlaceListenerTook(),
								occlusion->NumShutDoors(), reverb.PlaceListenerChain(), reverb.PlaceListenerCross(), occlusion->RoomMemoAsks(),
								occlusion->RoomMemoHits() );
				occlusion->PrintWays( GetSoundTime() );	//puncho - NPC: (C's gates) the ways' counts of the last update
			}
		}
		//puncho end
	}
	//puncho end
#endif
	LatchDistanceLaw();	//puncho - DL4a (R-DL-6, R-DL-13): before the gather and before any recorded row
#endif
	//puncho - R-E6-3: the measured time since this world's last update, clamped; 0 on its first. Every smoother's step
	// and the cushion's drift use it, so a glide takes the same time at any frame rate. Signed, so a clock that steps
	// back gives 0
	const uint64 nowUs = Sys_Microseconds();
	updateDtMs = 0.0f;
	if( smoothLastUpdateUs != 0 )
	{
		updateDtMs = idMath::ClampFloat( 0.0f, s_smoothMaxDtMs.GetFloat(), ( float )( int64 )( nowUs - smoothLastUpdateUs ) * 0.001f );
	}
	smoothLastUpdateUs = nowUs;

	//puncho - R-E6-24: one first-byte test while the log is off; the file is closed on the first update after it empties
	smoothLog = NULL;
	if( s_smoothLog.GetString()[0] != '\0' )
	{
		smoothLog = SmoothLog_Open( s_smoothLog.GetString() );
	}
	else if( smoothLogFile != NULL )
	{
		fileSystem->CloseFile( smoothLogFile );
		smoothLogFile = NULL;
		smoothLogName[0] = '\0';
	}

	// before the cut is taken: a bake switched on again comes with the load's own cut, and is armed in this update
	extern idCVar s_acoustics;
	if( acousticsParked != NULL && soundSystemLocal.currentSoundWorld == this && s_acoustics.GetInteger() != 0 )
	{
		ResumeAcoustics();
	}

	//puncho - R-E6-6: the cut raised since the last update is true for this update only; a world that is not the playing
	// one (the old world's extra update in SetPlayingSoundWorld) reports none and leaves the cut for its own next update
	if( soundSystemLocal.currentSoundWorld == this )
	{
		listenerCut = ( cutPending != 0 );
		listenerCutReasons = cutPending;
		cutPending = 0;
	}
	else
	{
		listenerCut = false;
		listenerCutReasons = 0;
	}

	//puncho - R-E6-9, R-E6-11, R-E6-12, R-E6-14: this update's parameter sets, their alphas and whether the steps snap,
	// once for every channel. After the cut block because the snap reads listenerCut. The gain's cap is a rate
	// (s_smoothGainRateDBs) times the measured time, bounded per update (s_smoothGainMaxStepDB)
	gainParms.tauMs = s_smoothGainTauMs.GetFloat();
	gainParms.maxStep = Min( s_smoothGainRateDBs.GetFloat() * updateDtMs * 0.001f, s_smoothGainMaxStepDB.GetFloat() );
	gainParms.arrive = 0.05f;
	panParms.tauMs = s_smoothPanTauMs.GetFloat();
	panParms.maxStep = SMOOTH_NO_CAP;
	panParms.arrive = 0.5f;
	filterParms.tauMs = s_smoothFilterTauMs.GetFloat();
	filterParms.maxStep = SMOOTH_NO_CAP;
	filterParms.arrive = 0.001f;
	gainAlpha = idSoundSmooth::Alpha( updateDtMs, gainParms.tauMs );
	panAlpha = idSoundSmooth::Alpha( updateDtMs, panParms.tauMs );
	filterAlpha = idSoundSmooth::Alpha( updateDtMs, filterParms.tauMs );
	smoothSnap = listenerCut || !s_smooth.GetBool();

	//puncho - R-E6-38: built and off (s_smoothCutRampMs 0, DR-116); off, this test is its whole cost. On, a cut does not
	// snap: for that many ms every value lands linearly, alpha = dtMs / ( dtMs + the ms left after this update)
	if( s_smoothCutRampMs.GetInteger() > 0 )
	{
		bool ramp = listenerCut;
		if( listenerCut )
		{
			cutRampLeftMs = s_smoothCutRampMs.GetFloat();
		}
		else if( cutRampLeftMs > 0.0f )
		{
			cutRampLeftMs = Max( 0.0f, cutRampLeftMs - updateDtMs );
			ramp = true;
		}
		if( ramp )
		{
			const float rampAlpha = ( updateDtMs + cutRampLeftMs > 0.0f ) ? updateDtMs / ( updateDtMs + cutRampLeftMs ) : 1.0f;
			gainAlpha = rampAlpha;
			panAlpha = rampAlpha;
			filterAlpha = rampAlpha;
			gainParms.maxStep = SMOOTH_NO_CAP;
			panParms.maxStep = SMOOTH_NO_CAP;
			filterParms.maxStep = SMOOTH_NO_CAP;
			smoothSnap = !s_smooth.GetBool();
		}
	}
	else
	{
		cutRampLeftMs = 0.0f;
	}

	//puncho - R-E6-4 (V3R-1, V3S-1): every channel's excess snaps on its next step after a cut that snaps, and after an
	// update in which no emitter stepped its gain (the world-wide early returns of the emitter update): nothing was heard
	const bool stepsRun = ( listener.area != -1 && !soundSystemLocal.muted && soundSystemLocal.currentSoundWorld == this );
	const bool resumed = smoothStepsSkipped && stepsRun;
	smoothStepsSkipped = !stepsRun;
	if( ( listenerCut && smoothSnap ) || resumed )
	{
		for( int e = 0; e < emitters.Num(); e++ )
		{
			for( int c = 0; c < emitters[e]->channels.Num(); c++ )
			{
				emitters[e]->channels[c]->excessDB.Invalidate();
#if defined( USE_SOUND_MIXER )
				//puncho - DL4 r4 (AXDL5AR2-1): and the physical path excess: a menu stay freezes the room serial, so its
				// observation stamp alone cannot tell the skipped updates (a door shut just before: .176777 for .000488281)
				emitters[e]->channels[c]->pathExcessDB.Invalidate();
				//puncho - CR45 r1 (F2, AXCR45B-C-2): and the doorway's share and the two falls, for the same reason
				emitters[e]->channels[c]->roomFallDB.Invalidate();
				emitters[e]->channels[c]->roomShareDB.Invalidate();
				emitters[e]->channels[c]->roomCoupledFallDB.Invalidate();
#endif
			}
		}
	}

	const int now = Sys_Milliseconds();
	for( int i = 0; i < 4; i++ )
	{
		if( transitionEmitters[i] == NULL || transitionExpire[i] == 0 )
		{
			continue;
		}
		if( now >= transitionExpire[i] )
		{
			transitionEmitters[i]->Free( true );
			transitionEmitters[i] = NULL;
		}
		else if( now >= transitionExpire[i] - 500 )
		{
			transitionEmitters[i]->FadeSound( SCHANNEL_ANY, DB_SILENCE, ( transitionExpire[i] - now ) * 0.001f );
		}
	}

#if defined( USE_SOUND_MIXER )
	//puncho - DL4b (R-DL-7): under the law this update's walk budget, after the cut block: a cut renews every root.
	// DL4 r2 (AXDL4-8): the epoch advances at every cut of the playing world (a load, a restore, a jump) under either
	// law, so a cut the stock law consumed re-roots each walk the energy law resumes later
	walkEpoch += listenerCut ? 1u : 0u;
	if( distanceLaw != SND_DISTANCE_MODE_STOCK )
	{
		SndWalk_BeginUpdate( walks );
	}
#endif
	//puncho - SB3-K (R-SB3-21): with no bake, one load and one branch on acoustics (C-SB50) and the log's compare
	// (C-SB51b); ListenerPass returns NULL until the load's cut arms the gate and after a live s_acoustics 0
	const bool logRows = ( soundSystemLocal.acousticsLogWorld == this );
	const bool mixRows = ( soundSystemLocal.mixRecordFile != NULL );	//puncho - C3a-R: one pointer compare kept as a byte
	idSoundAcoustics* gate;
	if( acoustics != NULL && ( gate = ListenerPass( acoustics ) ) != NULL )
	{
#if defined( USE_SOUND_MIXER )
		const double costStart = Sys_GetClockTicks();	//puncho - NPB: (DR-808 3)
#endif
		UpdateBody< true >( gate, logRows, mixRows ); //puncho - C3a-R
#if defined( USE_SOUND_MIXER )
		SndCost_Add( SND_COST_BODY, costStart );
#endif
	}
	else
	{
		UpdateBody< false >( NULL, logRows, mixRows ); //puncho - C3a-R
	}
#if defined( USE_SOUND_MIXER )
	WalkIdle();	//puncho - DL8b1 (AXDL4R2-2): the walk's second pass, after every emitter's update
#endif

	if( s_drawSounds.GetBool() && renderWorld != NULL )
	{
		for( int e = 0; e < emitters.Num(); e++ )
		{
			idSoundEmitterLocal* emitter = emitters[e];
			bool audible = false;
			float maxGain = 0.0f;
			for( int c = 0; c < emitter->channels.Num(); c++ )
			{
				if( emitter->channels[c]->hardwareVoice != NULL )
				{
					audible = true;
					maxGain = Max( maxGain, emitter->channels[c]->hardwareVoice->GetGain() );
				}
			}
			if( !audible && s_drawSounds.GetInteger() < 2 )
			{
				continue;
			}

			static const int lifetime = 20;

			idBounds ref;
			ref.Clear();
			ref.AddPoint( idVec3( -10.0f ) );
			ref.AddPoint( idVec3( 10.0f ) );

			// draw a box
			renderWorld->DebugBounds( idVec4( maxGain, maxGain, 1.0f, 1.0f ), ref, emitter->origin, lifetime );
			if( emitter->origin != emitter->spatializedOrigin )
			{
				renderWorld->DebugLine( idVec4( 1.0f, 0.0f, 0.0f, 1.0f ), emitter->origin, emitter->spatializedOrigin, lifetime );
			}

			// draw the index
			idVec3 textPos = emitter->origin;
			textPos.z -= 8;
			renderWorld->DrawText( va( "%i", e ), textPos, 0.1f, idVec4( 1, 0, 0, 1 ), listener.axis, 1, lifetime );
			textPos.z += 8;

			// run through all the channels
			for( int k = 0; k < emitter->channels.Num(); k++ )
			{
				idSoundChannel* chan = emitter->channels[k];
				float	min = chan->parms.minDistance;
				float	max = chan->parms.maxDistance;
				const char* defaulted = ( chan->leadinSample != NULL && chan->leadinSample->IsDefault() ) ? " *DEFAULTED*" : "";
				const char* shaderName = ( chan->soundShader != NULL ) ? chan->soundShader->GetName() : "<null>";
				idStr text;
				text.Format( "%s (%i %i/%i)%s", shaderName, idMath::Ftoi( emitter->spatializedDistance ), idMath::Ftoi( min ), idMath::Ftoi( max ), defaulted );
				renderWorld->DrawText( text, textPos, 0.1f, idVec4( 1, 0, 0, 1 ), listener.axis, 1, lifetime );
				textPos.z += 8;
			}
		}
	}
}

#if defined( USE_SOUND_MIXER )
/*
========================
idSoundWorldLocal::LatchDistanceLaw

//puncho - DL4a (R-DL-6, R-DL-13): s_distanceLaw read once, at the top of the update before its gather: each channel of
the update follows the latched law. The serial advances on each change of the latched endpoint. Under the energy law
the playing world's recording closes, or is refused, before any of its rows
========================
*/
void idSoundWorldLocal::LatchDistanceLaw()
{
	const int law = ( s_distanceLaw.GetInteger() == SND_DISTANCE_MODE_ENERGY ) ? SND_DISTANCE_MODE_ENERGY : SND_DISTANCE_MODE_STOCK;
	if( law != distanceLaw )
	{
		distanceLaw = law;
		distanceLawSerial++;
	}
	if( soundSystemLocal.currentSoundWorld == this )
	{
		MixRecord_DistanceLaw( distanceLaw );
	}
}
#endif

/*
========================
idSoundWorldLocal::OnReloadSound
========================
*/
void idSoundWorldLocal::OnReloadSound( const idDecl* shader )
{
	for( int i = 0; i < emitters.Num(); i++ )
	{
		emitters[i]->OnReloadSound( shader );
	}
}

/*
========================
idSoundWorldLocal::EmitterForIndex
========================
*/
idSoundEmitter* idSoundWorldLocal::EmitterForIndex( int index )
{
	// This is only used by save/load code which assumes index = 0 is invalid
	// Which is fine since we use index 0 for the local sound emitter anyway
	if( index <= 0 )
	{
		return NULL;
	}
	if( index >= emitters.Num() )
	{
		idLib::Error( "idSoundWorldLocal::EmitterForIndex: %i >= %i", index, emitters.Num() );
	}
	return emitters[index];
}

/*
========================
idSoundWorldLocal::ClearAllSoundEmitters
========================
*/
bool idSoundWorldLocal::IsCarriedEmitter( const idSoundEmitter* emitter ) const
{
	for( int i = 0; i < 4; i++ )
	{
		if( transitionEmitters[i] == emitter )
		{
			return true;
		}
	}
	return false;
}

bool idSoundWorldLocal::CarryEmitter( idSoundEmitter* emitter, const char* shader )
{
	if( !s_transitionCarry.GetBool() || common->GetLevelKeep() < 1 || emitter == NULL || idStr::Length( shader ) >= 256 )
	{
		return false;
	}
	for( int i = 0; i < 4; i++ )
	{
		if( transitionEmitters[i] == emitter )
		{
			return true;
		}
		if( transitionEmitters[i] == NULL )
		{
			transitionEmitters[i] = static_cast<idSoundEmitterLocal*>( emitter );
			idStr::Copynz( transitionShaders[i], shader, sizeof( transitionShaders[i] ) );
			transitionExpire[i] = 0;
			common->Printf( "transition_carried_emitters slot=%d shader=%s channels=%d start_ms=%d sound_ms=%d\n", i, shader, transitionEmitters[i]->channels.Num(), transitionEmitters[i]->channels.Num() ? transitionEmitters[i]->channels[0]->startTime : -1, GetSoundTime() );
			return true;
		}
	}
	common->Warning( "transition speaker cap 4 reached" );
	return false;
}

idSoundEmitter* idSoundWorldLocal::AdoptCarriedEmitter( const char* shader )
{
	if( !common->IsGameDrivenLoad() || !s_transitionCarry.GetBool() )
	{
		return NULL;
	}
	for( int i = 0; i < 4; i++ )
	{
		if( transitionEmitters[i] != NULL && !idStr::Icmp( transitionShaders[i], shader ) )
		{
			idSoundEmitterLocal* result = transitionEmitters[i];
			transitionEmitters[i] = NULL;
			common->Printf( "transition speaker adopted slot=%d shader=%s channels=%d start_ms=%d sound_ms=%d\n", i, shader, result->channels.Num(), result->channels.Num() ? result->channels[0]->startTime : -1, GetSoundTime() );
			return result;
		}
	}
	return NULL;
}

void idSoundWorldLocal::TransitionArrival()
{
	for( int i = 0; i < 4; i++ )
	{
		if( transitionEmitters[i] != NULL && transitionExpire[i] == 0 )
		{
			transitionExpire[i] = Sys_Milliseconds() + 2500;
		}
	}
}

void idSoundWorldLocal::ClearAllSoundEmitters()
{
	if( !common->IsGameDrivenLoad() || !s_transitionCarry.GetBool() || common->GetLevelKeep() < 1 )
	{
		memset( transitionEmitters, 0, sizeof( transitionEmitters ) );
	}
	idSoundEmitterLocal* carried[4];
	int kept = 0;
	for( int i = 0; i < emitters.Num(); i++ )
	{
		if( kept < 4 && IsCarriedEmitter( emitters[i] ) )
		{
			carried[kept++] = emitters[i];
		}
		else
		{
			emitters[i]->Reset();
			emitterAllocator.Free( emitters[i] );
		}
	}
	//puncho - transitions (stage 3 review): localSound first, so it keeps index 0, which save/restore skip as the local
	// emitter (WriteToSaveGame starts at 1, EmitterForIndex( 0 ) is NULL); the carried emitters follow it
	emitters.SetNum( 0 );
	localSound = AllocSoundEmitter();
	for( int i = 0; i < kept; i++ )
	{
		carried[i]->index = emitters.Append( carried[i] );
	}

	//puncho - R-E6-6: the next placement is the new map's cut; nothing of the old map's listener carries over
	cutOnNextPlace = true;
	lastListenerPosValid = false;
	lastValidListenerArea = -1;
	listenerAreaHeld = false;
	areaFade.Clear();
}

/*
========================
idSoundWorldLocal::StopAllSounds

This is called from the main thread.
========================
*/
void idSoundWorldLocal::StopAllSounds()
{
	for( int i = 0; i < emitters.Num(); i++ )
	{
		emitters[i]->Reset();
	}
}

/*
========================
idSoundWorldLocal::PlayShaderDirectly
========================
*/
int idSoundWorldLocal::PlayShaderDirectly( const char* name, int channel )
{
	if( name == NULL || name[0] == 0 )
	{
		localSound->StopSound( channel );
		return 0;
	}
	const idSoundShader* shader = declManager->FindSound( name );
	if( shader == NULL )
	{
		localSound->StopSound( channel );
		return 0;
	}
	else
	{
		return localSound->StartSound( shader, channel, soundSystemLocal.random.RandomFloat(), SSF_GLOBAL, true );
	}
}

/*
========================
idSoundWorldLocal::Skip
========================
*/
void idSoundWorldLocal::Skip( int time )
{
	accumulatedPauseTime -= time;
	pauseFade.SetVolume( DB_SILENCE );
	pauseFade.Fade( 0.0f, s_unpauseFadeInTime.GetInteger(), GetSoundTime() );
}

/*
========================
idSoundWorldLocal::Pause
========================
*/
void idSoundWorldLocal::Pause()
{
	if( !isPaused )
	{
		pausedTime = soundSystemLocal.SoundTime();
		isPaused = true;
		// just pause all unmutable voices (normally just voice overs)
		for( int e = emitters.Num() - 1; e > 0; e-- )
		{
			for( int i = 0; i < emitters[e]->channels.Num(); i++ )
			{
				idSoundChannel* channel = emitters[e]->channels[i];
				if( !channel->CanMute() && channel->hardwareVoice != NULL )
				{
					channel->hardwareVoice->Pause();
				}
			}
		}
	}
}

/*
========================
idSoundWorldLocal::UnPause
========================
*/
void idSoundWorldLocal::UnPause()
{
	if( isPaused )
	{
		isPaused = false;
		accumulatedPauseTime += soundSystemLocal.SoundTime() - pausedTime;
		pauseFade.SetVolume( DB_SILENCE );
		pauseFade.Fade( 0.0f, s_unpauseFadeInTime.GetInteger(), GetSoundTime() );

		// just unpause all unmutable voices (normally just voice overs)
		for( int e = emitters.Num() - 1; e > 0; e-- )
		{
			for( int i = 0; i < emitters[e]->channels.Num(); i++ )
			{
				idSoundChannel* channel = emitters[e]->channels[i];
				if( !channel->CanMute() && channel->hardwareVoice != NULL )
				{
					channel->hardwareVoice->UnPause();
				}
			}
		}
	}
}

/*
========================
idSoundWorldLocal::GetSoundTime
========================
*/
int idSoundWorldLocal::GetSoundTime()
{
	if( isPaused )
	{
		return pausedTime - accumulatedPauseTime;
	}
	else
	{
		return soundSystemLocal.SoundTime() - accumulatedPauseTime;
	}
}

/*
===================
idSoundWorldLocal::ResolveOrigin

Find out of the sound is completely occluded by a closed door portal, or
the virtual sound origin position at the portal closest to the listener.
  this is called by the main thread

dist is the distance from the orignial sound origin to the current portal that enters soundArea
def->distance is the distance we are trying to reduce.

If there is no path through open portals from the sound to the listener, def->spatializedDistance will remain
set at maxDistance
===================
*/
static const int MAX_PORTAL_TRACE_DEPTH = 10;

void idSoundWorldLocal::ResolveOrigin( const int stackDepth, const soundPortalTrace_t* prevStack, const int soundArea, const float dist, const idVec3& soundOrigin, idSoundEmitterLocal* def )
{

	if( dist >= def->spatializedDistance )
	{
		// we can't possibly hear the sound through this chain of portals
		return;
	}

	if( soundArea == listener.area )
	{
		float fullDist = dist + ( soundOrigin - listener.pos ).LengthFast();
		if( fullDist < def->spatializedDistance )
		{
			def->spatializedDistance = fullDist;
			def->spatializedOrigin = soundOrigin;
		}
		return;
	}

	if( stackDepth == MAX_PORTAL_TRACE_DEPTH )
	{
		// don't spend too much time doing these calculations in big maps
		return;
	}

	soundPortalTrace_t newStack;
	newStack.portalArea = soundArea;
	newStack.prevStack = prevStack;

	int numPortals = renderWorld->NumPortalsInArea( soundArea );
	for( int p = 0; p < numPortals; p++ )
	{
		exitPortal_t re = renderWorld->GetPortal( soundArea, p );

		float occlusionDistance = 0;

		// air blocking windows will block sound like closed doors
		if( ( re.blockingBits & ( PS_BLOCK_VIEW | PS_BLOCK_AIR ) ) )
		{
			// we could just completely cut sound off, but reducing the volume works better
			// continue;
			occlusionDistance = s_doorDistanceAdd.GetFloat();
		}

		// what area are we about to go look at
		int otherArea = re.areas[0];
		if( re.areas[0] == soundArea )
		{
			otherArea = re.areas[1];
		}

		// if this area is already in our portal chain, don't bother looking into it
		const soundPortalTrace_t* prev;
		for( prev = prevStack ; prev ; prev = prev->prevStack )
		{
			if( prev->portalArea == otherArea )
			{
				break;
			}
		}
		if( prev )
		{
			continue;
		}

		// pick a point on the portal to serve as our virtual sound origin
		idVec3	source;

		idPlane	pl;
		re.w->GetPlane( pl );

		float	scale;
		idVec3	dir = listener.pos - soundOrigin;
		if( !pl.RayIntersection( soundOrigin, dir, scale ) )
		{
			source = re.w->GetCenter();
		}
		else
		{
			source = soundOrigin + scale * dir;

			// if this point isn't inside the portal edges, slide it in
			for( int i = 0 ; i < re.w->GetNumPoints() ; i++ )
			{
				int j = ( i + 1 ) % re.w->GetNumPoints();
				idVec3	edgeDir = ( *( re.w ) )[j].ToVec3() - ( *( re.w ) )[i].ToVec3();
				idVec3	edgeNormal;

				edgeNormal.Cross( pl.Normal(), edgeDir );

				idVec3	fromVert = source - ( *( re.w ) )[j].ToVec3();

				float d = edgeNormal * fromVert;
				if( d > 0 )
				{
					// move it in
					float div = edgeNormal.Normalize();
					d /= div;

					source -= d * edgeNormal;
				}
			}
		}

		idVec3 tlen = source - soundOrigin;
		float tlenLength = tlen.LengthFast();

		ResolveOrigin( stackDepth + 1, &newStack, otherArea, dist + tlenLength + occlusionDistance, source, def );
	}
}

/*
idSoundWorldLocal::WriteToSaveGame
=================
*/
#if defined( USE_SOUND_MIXER )
//puncho start - DL3r (R-DL-5): the untagged entry point writes the legacy records; idSaveGame passes its wire. The wire's
// bits sit above every SSF_* flag, and the explicit ones are SND_DISTANCE_FIELD_*'s in order
static_assert( ( ( SSF_PRIVATE_SOUND | SSF_ANTI_PRIVATE_SOUND | SSF_NO_OCCLUSION | SSF_GLOBAL | SSF_OMNIDIRECTIONAL |
				   SSF_LOOPING | SSF_PLAY_ONCE | SSF_UNCLAMPED | SSF_NO_FLICKER | SSF_NO_DUPS | SSF_VO | SSF_MUSIC ) &
				 SAVE_WIRE_FLAGS ) == 0, "an SSF_* flag collides with the save wire's bits" );
static_assert( ( SND_DISTANCE_FIELD_VOLUME | SND_DISTANCE_FIELD_NEAR | SND_DISTANCE_FIELD_MAX ) == 7,
			   "the three explicit fields are bits 0 to 2" );
void idSoundWorldLocal::WriteToSaveGame( idFile* savefile )
{
	WriteToSaveGameWire( savefile, BUILD_NUMBER ); //puncho - DLvt (AXDLEB-21, DR-586): the renamed Wire entry
}

//puncho - DLvt (AXDLEB-21, DR-586): renamed Wire; overrides the base's last virtual
void idSoundWorldLocal::WriteToSaveGameWire( idFile* savefile, const int saveWire )
//puncho end
#else
void idSoundWorldLocal::WriteToSaveGame( idFile* savefile )
#endif
{
	struct helper
	{
		static void WriteSoundFade( idFile* savefile, idSoundFade& sf )
		{
			savefile->WriteInt( sf.fadeStartTime );
			savefile->WriteInt( sf.fadeEndTime );
			savefile->WriteFloat( sf.fadeStartVolume );
			savefile->WriteFloat( sf.fadeEndVolume );
		}
		static void WriteShaderParms( idFile* savefile, soundShaderParms_t& parms )
		{
			savefile->WriteFloat( parms.minDistance );
			savefile->WriteFloat( parms.maxDistance );
			savefile->WriteFloat( parms.volume );
			savefile->WriteFloat( parms.shakes );
			savefile->WriteInt( parms.soundShaderFlags );
			savefile->WriteInt( parms.soundClass );
		}
#if defined( USE_SOUND_MIXER )
		//puncho - DL3r (R-DL-5): an untagged record is WriteShaderParms' bytes; a tagged one carries the wire's bits in
		// its flags (a raw energy, a channel's explicit fields) and the raw after soundClass
		static void WriteMixerParms( idFile* savefile, const soundShaderParms_t& parms, const bool tagged,
									 const int explicitFields )
		{
			soundShaderParms_t wireParms = parms;
			const bool hasEnergy = tagged && parms.energy != 0.0f;
			if( tagged )
			{
				assert( ( parms.soundShaderFlags & SAVE_WIRE_FLAGS ) == 0 );
				wireParms.soundShaderFlags = ( parms.soundShaderFlags & ~SAVE_WIRE_FLAGS ) |
											 ( hasEnergy ? SAVE_WIRE_FLAG_ENERGY : 0 ) |
											 ( ( explicitFields & 7 ) << SAVE_WIRE_EXPLICIT_SHIFT );
			}
			WriteShaderParms( savefile, wireParms );
			if( hasEnergy )
			{
				savefile->WriteFloat( parms.energy );
			}
		}
#endif
	};
#if defined( USE_SOUND_MIXER )
	const bool tagged = SaveWire_TaggedRecords( saveWire );
	//puncho - DL8b2 r2 (AXDL8B2-1): the third revision's phases stand at the time this head saves (one reading of the clock)
	const bool phases = SaveWire_Phases( saveWire );
	const int savedTime = GetSoundTime();
	savefile->WriteInt( savedTime );
#else
	savefile->WriteInt( GetSoundTime() );
#endif

	helper::WriteSoundFade( savefile, volumeFade );
	for( int c = 0; c < SOUND_MAX_CLASSES; c++ )
	{
		helper::WriteSoundFade( savefile, soundClassFade[c] );
	}
	savefile->WriteFloat( slowmoSpeed );
	savefile->WriteBool( enviroSuitActive );

	savefile->WriteMat3( listener.axis );
	savefile->WriteVec3( listener.pos );
	savefile->WriteInt( listener.id );
	savefile->WriteInt( listener.area );

	savefile->WriteFloat( shakeAmp );

	int num = emitters.Num();
	savefile->WriteInt( num );
#if defined( USE_SOUND_MIXER )
	//puncho - DL8b1 (AXDL5BR-1): the second revision's births, each relative to the oldest saved (snd_roomsend.h)
	const bool births = SaveWire_Births( saveWire );
	unsigned long long oldestBorn = 0;
	for( int e = 1; births && e < emitters.Num(); e++ )
	{
		oldestBorn = ( e == 1 || emitters[e]->admitBorn < oldestBorn ) ? emitters[e]->admitBorn : oldestBorn;
	}
#endif
	// Start at 1 because the local sound emitter is not saved
	for( int e = 1; e < emitters.Num(); e++ )
	{
		idSoundEmitterLocal* emitter = emitters[e];
		//puncho - transitions (stage 3 review): a carried emitter no speaker has adopted belongs only to its transition
		// slot, which is not saved; it is written as a finished one-shot (freeable, no channels) so a restore frees it
		// instead of bringing back an unowned loop with no expiry. Same layout, no version change
		const bool carried = IsCarriedEmitter( emitter );
		const int numChannels = carried ? 0 : emitter->channels.Num();
		savefile->WriteBool( emitter->canFree || carried );
		savefile->WriteVec3( emitter->origin );
		savefile->WriteInt( emitter->emitterId );
#if defined( USE_SOUND_MIXER )
		helper::WriteMixerParms( savefile, emitter->parms, tagged, 0 );	//puncho - DL3r (R-DL-5): the speaker's raw
		if( births )
		{
			savefile->WriteInt( SndRoomLaw_SavedBirth( emitter->admitBorn, oldestBorn ) );	//puncho - DL8b1 (AXDL5BR-1)
		}
#else
		helper::WriteShaderParms( savefile, emitter->parms );
#endif
		savefile->WriteInt( numChannels );
		for( int c = 0; c < numChannels; c++ )
		{
			idSoundChannel* channel = emitter->channels[c];
			savefile->WriteInt( channel->startTime );
			savefile->WriteInt( channel->endTime );
			savefile->WriteInt( channel->logicalChannel );
			savefile->WriteBool( channel->allowSlow );
#if defined( USE_SOUND_MIXER )
			//puncho - DL3r (R-DL-5): the channel's own raw and the fields it set itself
			helper::WriteMixerParms( savefile, channel->parms, tagged, channel->distanceExplicit );
#else
			helper::WriteShaderParms( savefile, channel->parms );
#endif
			helper::WriteSoundFade( savefile, channel->volumeFade );
			savefile->WriteString( channel->soundShader->GetName() );
			int leadin = -1;
			int looping = -1;
			for( int i = 0; i < channel->soundShader->entries.Num(); i++ )
			{
				if( channel->soundShader->entries[i] == channel->leadinSample )
				{
					leadin = i;
				}
				if( channel->soundShader->entries[i] == channel->loopingSample )
				{
					looping = i;
				}
			}
			savefile->WriteInt( leadin );
			savefile->WriteInt( looping );
#if defined( USE_SOUND_MIXER )
			if( phases )
			{
				//puncho - DL8b2 r2 (AXDL8B2-1): the channel's phase at the saved time, the pitch in force (snd_distance.h)
				const sndDistancePhaseSaved_t saved = SndDistancePhase_Saved( channel->phase, savedTime );
				savefile->WriteUnsignedInt( saved.msLow );
				savefile->WriteUnsignedInt( saved.msHigh );
				savefile->WriteFloat( saved.pitch );
			}
#endif
		}
	}
}

/*
=================
idSoundWorldLocal::ReadFromSaveGame
=================
*/
#if defined( USE_SOUND_MIXER )
//puncho - DL3r (R-DL-5): the untagged entry point reads the legacy records; idRestoreGame passes its wire
void idSoundWorldLocal::ReadFromSaveGame( idFile* savefile )
{
	ReadFromSaveGameWire( savefile, BUILD_NUMBER ); //puncho - DLvt (AXDLEB-21, DR-586): the renamed Wire entry
}

//puncho - DLvt (AXDLEB-21, DR-586): renamed Wire; overrides the base's last virtual
void idSoundWorldLocal::ReadFromSaveGameWire( idFile* savefile, const int saveWire )
#else
void idSoundWorldLocal::ReadFromSaveGame( idFile* savefile )
#endif
{
	struct helper
	{
		static void ReadSoundFade( idFile* savefile, idSoundFade& sf, int timeDelta )
		{
			savefile->ReadInt( sf.fadeStartTime );
			savefile->ReadInt( sf.fadeEndTime );
			savefile->ReadFloat( sf.fadeStartVolume );
			savefile->ReadFloat( sf.fadeEndVolume );
			if( sf.fadeEndTime > 0 )
			{
				sf.fadeStartTime += timeDelta;
				sf.fadeEndTime += timeDelta;
			}
		}
		static void ReadShaderParms( idFile* savefile, soundShaderParms_t& parms )
		{
			savefile->ReadFloat( parms.minDistance );
			savefile->ReadFloat( parms.maxDistance );
			savefile->ReadFloat( parms.volume );
			savefile->ReadFloat( parms.shakes );
			savefile->ReadInt( parms.soundShaderFlags );
			savefile->ReadInt( parms.soundClass );
		}
#if defined( USE_SOUND_MIXER )
		//puncho - DL3r (R-DL-5): ReadShaderParms, then a tagged record's raw when its flag says so; the wire's bits never
		// reach the parms. The explicit fields come back (0 untagged: an untagged record consumes nothing more)
		static int ReadMixerParms( idFile* savefile, soundShaderParms_t& parms, const bool tagged )
		{
			ReadShaderParms( savefile, parms );
			parms.energy = 0.0f;
			if( !tagged )
			{
				return 0;
			}
			const int wireBits = parms.soundShaderFlags & SAVE_WIRE_FLAGS;
			parms.soundShaderFlags &= ~SAVE_WIRE_FLAGS;
			if( ( wireBits & SAVE_WIRE_FLAG_ENERGY ) != 0 )
			{
				savefile->ReadFloat( parms.energy );
			}
			return ( wireBits >> SAVE_WIRE_EXPLICIT_SHIFT ) & 7;
		}
#endif
	};
#if defined( USE_SOUND_MIXER )
	const bool tagged = SaveWire_TaggedRecords( saveWire );
#endif
	int oldSoundTime = 0;
	savefile->ReadInt( oldSoundTime );
	int timeDelta = GetSoundTime() - oldSoundTime;

	helper::ReadSoundFade( savefile, volumeFade, timeDelta );
	for( int c = 0; c < SOUND_MAX_CLASSES; c++ )
	{
		helper::ReadSoundFade( savefile, soundClassFade[c], timeDelta );
	}
	savefile->ReadFloat( slowmoSpeed );
	savefile->ReadBool( enviroSuitActive );

	savefile->ReadMat3( listener.axis );
	savefile->ReadVec3( listener.pos );
	savefile->ReadInt( listener.id );
	savefile->ReadInt( listener.area );

	//puncho - R-E6-6: after the saved area is read; the next placement is the restore's cut (nothing is saved)
	cutOnNextPlace = true;
	lastListenerPosValid = false;
	lastValidListenerArea = -1;

	savefile->ReadFloat( shakeAmp );

	int numEmitters = 0;
	savefile->ReadInt( numEmitters );
	// Never carry previous-transition emitters across a savegame restore (would shift emitter indices)
	memset( transitionEmitters, 0, sizeof( transitionEmitters ) );
	ClearAllSoundEmitters();
#if defined( USE_SOUND_MIXER )
	//puncho - DL8b1 (AXDL5BR-1): the count before the restored emitters (the local and carried ones' births are below it);
	// the second revision's saved births go above it in their saved order, and the count ends at the top of them
	const bool births = SaveWire_Births( saveWire );
	const unsigned long long bornBefore = emitterBorn;
	unsigned long long bornTop = emitterBorn;
	//puncho - DL8b2 r2 (AXDL8B2-1): the third revision's phases go to the load's sound time (the saved time moved as every
	// startTime is); an older record's fallback takes the pitch every voice is given at this load (the restored slowmo
	// times timescale, as snd_emitter.cpp gives it)
	const bool phases = SaveWire_Phases( saveWire );
	const int loadTime = oldSoundTime + timeDelta;
	extern idCVar timescale;
	const float pitchNow = slowmoSpeed * idMath::ClampFloat( 0.2f, 5.0f, timescale.GetFloat() );
#endif
	idStr shaderName;
	// Start at 1 because the local sound emitter is not saved
	for( int e = 1; e < numEmitters; e++ )
	{
		idSoundEmitterLocal* emitter = ( idSoundEmitterLocal* )AllocSoundEmitter();
		assert( emitter == emitters[e] );
		assert( emitter->index == e );
		assert( emitter->soundWorld == this );
		assert( emitter->channels.Num() == 0 );
		savefile->ReadBool( emitter->canFree );
		savefile->ReadVec3( emitter->origin );
		savefile->ReadInt( emitter->emitterId );
#if defined( USE_SOUND_MIXER )
		helper::ReadMixerParms( savefile, emitter->parms, tagged );	//puncho - DL3r (R-DL-5): the speaker's raw
		if( births )
		{
			int savedBirth = -1;
			savefile->ReadInt( savedBirth );
			emitter->admitBorn = SndRoomLaw_RestoredBirth( bornBefore, emitter->admitBorn, savedBirth );	//puncho - DL8b1
		}
		bornTop = ( emitter->admitBorn > bornTop ) ? emitter->admitBorn : bornTop;
#else
		helper::ReadShaderParms( savefile, emitter->parms );
#endif
		int numChannels = 0;
		savefile->ReadInt( numChannels );
		//puncho - DLE6r2 (AXR2M-2): a damaged save may list more channels than the emitter's fixed array holds;
		// SetNum only debug-asserts, so the load stops here before it can write out of bounds
		if( numChannels < 0 || numChannels > MAX_CHANNELS_PER_EMITTER )
		{
			ClearAllSoundEmitters();
			common->Error( "idSoundWorldLocal::ReadFromSaveGame: a damaged save: emitter %d lists %d channels (at most %d)",
						   e, numChannels, MAX_CHANNELS_PER_EMITTER );
			return;
		}
		emitter->channels.SetNum( numChannels );
		for( int c = 0; c < numChannels; c++ )
		{
			idSoundChannel* channel = AllocSoundChannel();
			emitter->channels[c] = channel;
			channel->emitter = emitter;
			savefile->ReadInt( channel->startTime );
			savefile->ReadInt( channel->endTime );
			savefile->ReadInt( channel->logicalChannel );
			savefile->ReadBool( channel->allowSlow );
#if defined( USE_SOUND_MIXER )
			int explicitFields = helper::ReadMixerParms( savefile, channel->parms, tagged );	//puncho - DL3r (R-DL-5)
#else
			helper::ReadShaderParms( savefile, channel->parms );
#endif
			helper::ReadSoundFade( savefile, channel->volumeFade, timeDelta );
			savefile->ReadString( shaderName );
			channel->soundShader = declManager->FindSound( shaderName );
#if defined( USE_SOUND_MIXER )
			//puncho start - DL3r (R-DL-5): every restored channel resolves at its shader lookup, ownerless ones too (no
			// owner's restore reaches them). An untagged record's flattened scalar is the channel's own where it differs
			// from what StartSound composes now (InheritDistanceFields' rule); an equal one inherits. Clocks are
			// untouched, and DL's definition row is read as it stands now
			if( !tagged )
			{
				const soundShaderParms_t flattened = channel->parms;
				channel->distanceExplicit = 0;
				channel->InheritDistanceFields( SND_DISTANCE_FIELD_VOLUME | SND_DISTANCE_FIELD_NEAR |
												SND_DISTANCE_FIELD_MAX );
				explicitFields = ( flattened.volume != channel->parms.volume ? SND_DISTANCE_FIELD_VOLUME : 0 ) |
								 ( flattened.minDistance != channel->parms.minDistance ? SND_DISTANCE_FIELD_NEAR : 0 ) |
								 ( flattened.maxDistance != channel->parms.maxDistance ? SND_DISTANCE_FIELD_MAX : 0 );
				channel->parms = flattened;
			}
			channel->distanceExplicit = explicitFields;
			channel->distanceResolved = false;
			channel->ResolveDistance();
			//puncho end
#endif
			int leadin = 0;
			int looping = 0;
			savefile->ReadInt( leadin );
			savefile->ReadInt( looping );
#if defined( USE_SOUND_MIXER )
			//puncho - DL8b2 r2 (AXDL8B2-1): the third revision's phase, restored once startTime is moved below
			sndDistancePhaseSaved_t savedPhase;
			memset( &savedPhase, 0, sizeof( savedPhase ) );
			//puncho - DLsave (AXDL8B2R-2): the three reads' byte counts kept
			const bool phaseRead = phases && savefile->ReadUnsignedInt( savedPhase.msLow ) == 4 &&
								   savefile->ReadUnsignedInt( savedPhase.msHigh ) == 4 &&
								   savefile->ReadFloat( savedPhase.pitch ) == 4;
			//puncho - DLE6r2 (AXR2M-1): a save cut inside the phase record would read on past the end of the file,
			// filling later channels from nothing, so the load stops with an error instead of the age fallback
			if( phases && !phaseRead )
			{
				//puncho - DLE6r2 (AXR2C-R1-1): the slots after this channel still hold the recycled emitter's freed channels
				// (SetNum above set the count before the loop), so the list ends here before the clear frees what it holds
				emitter->channels.SetNum( c + 1 );
				ClearAllSoundEmitters();
				common->Error( "idSoundWorldLocal::ReadFromSaveGame: the save ends inside a sound's phase record (truncated)" );
				return;
			}
#endif
			// If the leadin entry is not valid (possible if the shader changed after saving) then the looping entry can't be valid either
			if( leadin >= 0 && leadin < channel->soundShader->entries.Num() )
			{
				channel->leadinSample = channel->soundShader->entries[ leadin ];
				if( looping >= 0 && looping < channel->soundShader->entries.Num() )
				{
					channel->loopingSample = channel->soundShader->entries[ looping ];
				}
			}
			else
			{
				channel->leadinSample = NULL;
				channel->loopingSample = NULL;
			}
			channel->startTime += timeDelta;
			if( channel->endTime == 0 )
			{
				// Do nothing, endTime == 0 means loop forever
			}
			else if( channel->endTime <= oldSoundTime )
			{
				// Channel already stopped
				channel->endTime = 1;
			}
			else
			{
				channel->endTime += timeDelta;
			}
#if defined( USE_SOUND_MIXER )
			//puncho - DL8b2 r2 (AXDL8B2-1): the saved phase at the load's time, or an older record's fallback, the channel's
			// age at the load's pitch (snd_distance.h's SndDistancePhase_Restored); the first update ticks on from here
			//puncho - DLE6r2 (AXR2M-1): a short phase read never reaches this (it errors above), so the fallback is an
			// older save's, and the NULL is a no-phase save only
			SndDistancePhase_Restored( channel->phase, ( phases && phaseRead ) ? &savedPhase : NULL, loadTime,
									   loadTime - channel->startTime, pitchNow );
			// the saved endTime holds the lag up to the save
			channel->phaseLag = ( channel->endTime > 1 ) ? SndDistancePhase_Lag( channel->phase, loadTime - channel->startTime ) : 0;
#endif
		}
	}
#if defined( USE_SOUND_MIXER )
	emitterBorn = bornTop;	//puncho - DL8b1 (AXDL5BR-1): every later birth newer than every restored emitter
#endif
}

/*
=================
idSoundWorldLocal::FadeSoundClasses

fade all sounds in the world with a given shader soundClass
to is in Db, over is in seconds
=================
*/
void idSoundWorldLocal::FadeSoundClasses( const int soundClass, const float to, const float over )
{
	if( soundClass < 0 || soundClass >= SOUND_MAX_CLASSES )
	{
		common->Error( "idSoundWorldLocal::FadeSoundClasses: bad soundClass %i", soundClass );
		return;
	}
	soundClassFade[ soundClass ].Fade( to, SEC2MS( over ), GetSoundTime() );
}

/*
=================
idSoundWorldLocal::SetSlowmoSpeed
=================
*/
void idSoundWorldLocal::SetSlowmoSpeed( float speed )
{
	slowmoSpeed = speed;
}

/*
=================
idSoundWorldLocal::SetEnviroSuit
=================
*/
void idSoundWorldLocal::SetEnviroSuit( bool active )
{
	enviroSuitActive = active;
}

void idSoundWorldLocal::TouchTransitionMedia()
{
	for( int i = 0; i < 4; i++ )
	{
		if( transitionEmitters[i] != NULL )
		{
			const_cast<idSoundShader*>( declManager->FindSound( transitionShaders[i] ) )->TouchMedia();
		}
	}
}

#if defined( USE_SOUND_MIXER ) && !defined( ID_RETAIL )
//puncho start - DL4a (R-DL-6, A-DL-4): s_distanceRoutes, the director's check of the energy law's baked dry. Alone it
// prints the playing world's latch, its flood's counts and each heard positional channel's route under the latched
// law. "check [shader]" runs the pure fixtures (impl4's probe's own expectations) through this build's code, then the
// bodies of a private emitter of the playing world: a global sibling on the group's miss, the hall at 36.6 m and the
// -60 re-entry with the taper. Nothing is voiced: the private emitter is freed before the next update
//puncho - DL4 r2: the round's fixtures too (impl4r2's probe): routes summed out to E (AXDL4-1), the split straight line
// at E (AXDL4-7), the start of the step (AXDL4-2, AXDL4-3); the bodies at a forced positive step (alpha 1, 0.75 dB):
// the re-entry strictly above -60, a silent 59 m path reopened at 5 m, and a change of winning route
//puncho - DL4 r3: round 3's fixtures (impl4r3's probe): a door's carry kept off the shared excess and bounded by the open
// path (AXDL4R-1), two chains merging at one exit keyed apart (AXDL4R-2), a negative raw length no route (AXDL4R-5)
extern idCVar s_singleEmitter;
static int distanceRouteLines;
static int distanceRouteFails;

static void DistanceRoute_Check( const char* name, const bool pass, const double actual, const double expected )
{
	distanceRouteLines++;
	distanceRouteFails += pass ? 0 : 1;
	idLib::Printf( "DL4a check %s: %s: actual %.9g expected %.9g\n", pass ? "PASS" : "FAIL", name, actual, expected );
}

static void DistanceRoute_Near( const char* name, const double actual, const double expected, const double tol )
{
	DistanceRoute_Check( name, fabs( actual - expected ) <= tol, actual, expected );
}

static sndDistanceResolved_t DistanceRoute_Curve( const float minM, const float maxM, const float channelRawM )
{
	const float raw[SND_DISTANCE_RAW_LAYERS] = { channelRawM, 0.0f, 0.0f, 0.0f };
	sndDistanceResolved_t c;
	SndDistance_Resolve( minM, maxM, raw, c );
	return c;
}

// the probe's literal expectations (impl4/probe/expect.py), a subset, in this build
static void DistanceRoute_Fixtures()
{
	const sndDistanceResolved_t c560 = DistanceRoute_Curve( 5.0f, 30.0f, 0.0f );
	const sndDistanceResolved_t c552 = DistanceRoute_Curve( 5.0f, 30.0f, 52.0f );
	const sndDistanceResolved_t c160 = DistanceRoute_Curve( 1.0f, 30.0f, 0.0f );
	const sndDistanceResolved_t c540 = DistanceRoute_Curve( 5.0f, 40.0f, 60.0f );
	sndDistanceDry_t dry;
	SndDistanceRoute_Dry( c560, 36.6, 36.6, false, true, 0.0, dry );
	DistanceRoute_Near( "the hall, 36.6 m in view at r 5, E 60: B( 25 / 183 )", dry.straightDb, -17.2310619, 2e-6 );
	SndDistanceRoute_Dry( c560, 52.5, 52.5, true, true, 36.0, dry );
	DistanceRoute_Near( "re-entry floor at 52.5 m holds the taper (-60 - B( I ) - B( T ))", -60.0 - dry.straightDb, -33.6460955, 2e-6 );
	const double g01 = 6.0 * log2( 0.01 );
	DistanceRoute_Near( "10.24 m counterexample: carried x = 1 keeps E", SndDistanceRoute_RangeM( c160, 1.0, g01, true, 0.0, false ), 60.0,
						0.0 );
	DistanceRoute_Near( "10.24 m counterexample: settled, r G / F", SndDistanceRoute_RangeM( c160, 1.0, g01, false, 0.0, false ), 10.24,
						1e-9 );
	DistanceRoute_Near( "equality: a carry at F exactly is bounded", SndDistanceRoute_RangeM( c160, 1.0, -40.0, true, -20.0, false ),
						10.0793684, 1e-6 );
	sndDistanceRoutes_t two = {};
	two.num = 2;
	two.distM[0] = 10.0f;
	two.loss[0][0] = two.loss[0][1] = two.loss[0][2] = 20.0f;
	two.lastPoint[0][0] = 100.0f;
	two.distM[1] = 50.0f;
	two.lastPoint[1][1] = 100.0f;
	two.key[0] = 7;
	two.key[1] = 9;
	const float at[3] = { 0.0f, 0.0f, 0.0f };
	const sndDistanceResolved_t* curves[2] = { &c552, &c540 };
	const double ranges[2] = { 52.0, 60.0 };
	const bool want[2] = { true, true };
	sndDistanceRoutePick_t picks[2];
	SndDistanceRoute_PickChannels( curves, ranges, want, 2, two, 5.0, at, 2.0f, 250.0f, picks );
	DistanceRoute_Near( "siblings: E 52 takes route A (10 m behind 20 dB)", picks[0].best, 0, 0.0 );
	DistanceRoute_Near( "siblings: E 60 takes route B (50 m open)", picks[1].best, 1, 0.0 );
	DistanceRoute_Near( "siblings: E 52 bearing y", picks[0].origin[1], 1.67324932, 1e-4 );
	DistanceRoute_Near( "siblings: E 60 bearing y", picks[1].origin[1], 91.2020470, 1e-4 );
	DistanceRoute_Near( "siblings: each pick gives its route's key (A 7, B 9)", picks[0].key * 100 + picks[1].key, 709, 0.0 );
	//puncho - DL4 r2 (AXDL4-1): r = d = 1, G = .01, no carry, routes 8 m behind 3 dB and 12 m open. Summed, the range is E
	// and the pair settles at -58.100 dB (heard); the single-route bound 10.24 m drops the 12 m route: -60.863 (silent)
	DistanceRoute_Near( "AXDL4-1: summed routes keep E", SndDistanceRoute_RangeM( c160, 1.0, g01, false, 0.0, true ), 60.0, 0.0 );
	DistanceRoute_Near( "AXDL4-1: summed, a straight term at F keeps the bound",
						SndDistanceRoute_RangeM( c160, 1.0, -60.0, false, 0.0, true ), 1.0, 1e-12 );
	sndDistanceRoutes_t pair = {};
	pair.num = 2;
	pair.distM[0] = 8.0f;
	pair.loss[0][0] = pair.loss[0][1] = pair.loss[0][2] = 3.0f;
	pair.lastPoint[0][0] = 100.0f;
	pair.distM[1] = 12.0f;
	pair.lastPoint[1][1] = 100.0f;
	sndDistanceRoutePick_t pick;
	SndDistanceRoute_Pick( c160, SndDistanceRoute_RangeM( c160, 1.0, g01, false, 0.0, true ), pair, 1.0, at, 2.0f, 250.0f, pick );
	SndDistanceRoute_Dry( c160, 1.0, pick.distM, true, pick.best >= 0, pick.lossDb, dry );
	DistanceRoute_Near( "AXDL4-1: the summed pair settles at -58.100 dB", g01 + dry.straightDb + dry.excessTargetDb, -58.1002494, 1e-4 );
	//puncho - DL4 r2 (AXDL4-7): 102 units straight, 14 + 88 by two collinear legs: r = p, E = d. The dry is cut at its reach
	// and the range is 0, though p rounds a hair under d
	const float split[2] = { 14.0f * 14.0f, 88.0f * 88.0f };
	const float straight = 102.0f * 102.0f;
	const float dM = straight * idMath::InvSqrt( straight ) * 0.0254f;
	const float pM = ( split[0] * idMath::InvSqrt( split[0] ) + split[1] * idMath::InvSqrt( split[1] ) ) * 0.0254f;
	const float rawAtE[SND_DISTANCE_RAW_LAYERS] = { dM, 0.0f, 0.0f, 0.0f };
	sndDistanceResolved_t cSplit;
	SndDistance_Resolve( pM, 30.0f, rawAtE, cSplit );
	SndDistanceRoute_Dry( cSplit, dM, pM, true, true, 0.0, dry );
	DistanceRoute_Check( "AXDL4-7: the split path at E is cut", dry.cut && pM < dM, pM, dM );
	DistanceRoute_Near( "AXDL4-7: and its range is 0", SndDistanceRoute_RangeM( cSplit, dM, 0.0, false, 0.0, false ), 0.0, 0.0 );
	//puncho - DL4 r2 (AXDL4-2, AXDL4-3): the start of the step. A silent 59 m path (r = d = 5, E = 60) held its excess at
	// -22.234; reopened at 5 m the step starts at the new floor, -60. A change of route takes up the taper's change
	DistanceRoute_Near( "AXDL4-2: re-entry starts at this update's floor",
						SndDistanceRoute_ExcessFrom( -22.233559f, -60.0f, true, 3, 4, -37.766441f, 0.0f ), -60.0, 0.0 );
	DistanceRoute_Near( "AXDL4-3: a handoff carries the composed gain (56 m open to 10 m behind 30 dB)",
						SndDistanceRoute_ExcessFrom( -20.912561f, -60.0f, false, 3, 4, -15.067310f, 0.0f ), -35.979871, 1e-4 );
	DistanceRoute_Near( "AXDL4-3: one route in motion keeps its excess",
						SndDistanceRoute_ExcessFrom( -20.912561f, -60.0f, false, 3, 3, -15.067310f, -14.0f ), -20.912561, 1e-6 );
	//puncho - DL4 r3 (AXDL4R-1): r = d = 5, E = 60, an open route settled (key 7), then a door: p 59 under key 8, one step
	// of E6 (0.75 dB). The carry is the law's own, the shared excess stays 0 (round 2 held +37.02 there, which a stock
	// update or a bypass played as +36.27 dB); a metre on along that route the dry stays under free field (round 2: +10.09)
	soundSmoothParms_t parms;
	parms.tauMs = 0.0f;
	parms.maxStep = 0.75f;
	parms.arrive = 0.05f;
	sndDistanceDry_t door;
	SndDistanceRoute_Dry( c560, 5.0, 59.0, true, true, 0.0, door );
	idSoundSmooth shared;
	shared.valid = true;
	shared.value = SndDistanceRoute_ExcessStart( 0.0f, 0.0f, -60.0f - door.straightDb, false, 7, 8, 0.0f, door.taperDb,
				   door.openTaperDb );
	shared.Step( door.excessTargetDb, 1.0f, parms, false );
	DistanceRoute_Near( "AXDL4R-1: the door's handoff moves the dry one step", door.straightDb + shared.value, -0.75, 1e-4 );
	float carryDb = 0.0f;
	SndDistanceRoute_SplitCarry( shared.value, carryDb );
	DistanceRoute_Near( "AXDL4R-1: the shared excess stays 0 (round 2: +37.02)", shared.value, 0.0, 0.0 );
	DistanceRoute_Near( "AXDL4R-1: the carry is the law's own", carryDb, 37.0164422, 1e-4 );
	sndDistanceDry_t closer;
	SndDistanceRoute_Dry( c560, 4.0, 58.0, true, true, 0.0, closer );
	shared.value = SndDistanceRoute_ExcessStart( shared.value, carryDb, -60.0f - closer.straightDb, false, 8, 8, door.taperDb,
				   closer.taperDb, closer.openTaperDb );
	shared.Step( closer.excessTargetDb, 1.0f, parms, false );
	DistanceRoute_Near( "AXDL4R-1: a metre on, one step under free field (round 2: +10.09)", closer.straightDb + shared.value, -0.75,
						1e-4 );
	//puncho - DL4 r3 (AXDL4R-2): the recheck's two branches through one exit edge (31) are two chains, two keys
	const int left[3] = { 31, 21, 1 };
	const int right[3] = { 31, 22, 1 };
	const int keyLeft = SndDistanceRoute_ChainKey( left, 3 );
	DistanceRoute_Check( "AXDL4R-2: two chains merging at one exit have two keys", keyLeft == 694567231 &&
						 SndDistanceRoute_ChainKey( right, 3 ) == 832217598, keyLeft, 694567231 );
	//puncho - DL4 r3 (AXDL4R-5): a negative raw length is no route (round 2 took d: p 5 at 0 dB)
	sndDistanceRoutes_t bad = {};
	bad.num = 1;
	bad.distM[0] = -1.0f;
	SndDistanceRoute_Pick( c560, 60.0, bad, 5.0, at, 2.0f, 250.0f, pick );
	DistanceRoute_Near( "AXDL4R-5: a negative raw length is no route", pick.best, -1, 0.0 );
}

// the sum UpdateVolumeBody makes before its distance terms
static float DistanceRoute_Fade( const idSoundWorldLocal* w, const idSoundChannel* chan, const int now )
{
	float fadeDB = chan->parms.volume;
	fadeDB += chan->volumeFade.GetVolume( now );
	fadeDB += w->volumeFade.GetVolume( now );
	fadeDB += w->pauseFade.GetVolume( now );
	fadeDB += w->areaFade.GetVolume( now );
	if( chan->parms.soundClass >= 0 && chan->parms.soundClass < SOUND_MAX_CLASSES )
	{
		fadeDB += w->soundClassFade[chan->parms.soundClass].GetVolume( now );
	}
	return fadeDB;
}

// the bodies on a private emitter: channel 1 global, channel 2 local, both looping; each law set for one call and put back
static void DistanceRoute_Bodies( idSoundWorldLocal* w, const char* shaderName )
{
	const idSoundShader* shader = declManager->FindSound( shaderName, false );
	const int now = w->GetSoundTime();
	if( shader == NULL || w->listener.area == -1 || soundSystemLocal.muted || s_singleEmitter.GetInteger() > 0 ||
			w->areaFade.GetVolume( now ) <= DB_SILENCE )
	{
		idLib::Printf( "DL4a check SKIP the bodies: needs the sound %s (s_distanceRoutes check <shader>) and the listener in an "
					   "area of the playing world, unmuted, s_singleEmitter 0\n", shaderName );
		return;
	}
	soundShaderParms_t none;
	memset( &none, 0, sizeof( none ) );
	const int notListener = w->listener.id + 1;
	idSoundEmitterLocal* e = ( idSoundEmitterLocal* )w->AllocSoundEmitter();
	e->UpdateEmitter( w->listener.pos + idVec3( 50.0f * METERS_TO_DOOM, 0.0f, 0.0f ), notListener, &none );
	e->StartSound( shader, 1, 0.0f, SSF_GLOBAL | SSF_LOOPING, true );
	for( int i = 0; i < e->channels.Num(); i++ )
	{
		e->channels[i]->startTime = Min( e->channels[i]->startTime, now - 1 );	// StartSound refuses a twin at its own time
	}
	e->StartSound( shader, 2, 0.0f, SSF_NO_OCCLUSION | SSF_LOOPING, true );
	idSoundChannel* global = NULL;
	idSoundChannel* local = NULL;
	for( int i = 0; i < e->channels.Num(); i++ )
	{
		global = ( e->channels[i]->logicalChannel == 1 ) ? e->channels[i] : global;
		local = ( e->channels[i]->logicalChannel == 2 ) ? e->channels[i] : local;
	}
	const int law = w->distanceLaw;
	const bool snap = w->smoothSnap;
	//puncho - DL4 r2 (AXDL4-11): a known positive step for the steps below (alpha 1, at most 0.75 dB), put back after
	const float alphaWas = w->gainAlpha;
	const soundSmoothParms_t parmsWas = w->gainParms;
	w->gainAlpha = 1.0f;
	w->gainParms.maxStep = 0.75f;
	w->gainParms.arrive = 0.05f;
	if( global != NULL && local != NULL )
	{
		global->parms.volume = 0.0f;
		local->parms.volume = 0.0f;
		// the group's miss: the local's reach 20 m, its stock maxDistance 10 m, at 50 m
		local->parms.minDistance = 1.0f;
		local->parms.maxDistance = 10.0f;
		local->parms.energy = 20.0f;
		local->ResolveDistance();
		w->distanceLaw = SND_DISTANCE_MODE_ENERGY;
		e->Update( now );
		DistanceRoute_Near( "global sibling on the group's miss keeps its own dry (energy)", global->volumeDB,
							DistanceRoute_Fade( w, global, now ), 1e-4 );
		DistanceRoute_Near( "its local sibling past its reach is silent (energy)", local->volumeDB, DB_SILENCE, 0.0 );
		w->distanceLaw = SND_DISTANCE_MODE_STOCK;
		e->Update( now );
		DistanceRoute_Near( "stock leaves the global sibling silent on the miss, as before", global->volumeDB, DB_SILENCE, 0.0 );
		// the hall: 36.6 m in view at r 5, E 60, the stock's maxDistance 30
		e->UpdateEmitter( w->listener.pos + idVec3( 36.6f * METERS_TO_DOOM, 0.0f, 0.0f ), notListener, &none );
		local->parms.minDistance = 5.0f;
		local->parms.maxDistance = 30.0f;
		local->parms.energy = 60.0f;
		local->ResolveDistance();
		w->distanceLaw = SND_DISTANCE_MODE_ENERGY;
		e->Update( now );
		const float fade = DistanceRoute_Fade( w, local, now );
		DistanceRoute_Near( "the hall at 36.6 m (energy): fade + B( 25 / 183 )", local->volumeDB - fade, -17.2310619, 2e-3 );
		w->distanceLaw = SND_DISTANCE_MODE_STOCK;
		e->Update( now );
		DistanceRoute_Near( "the hall at 36.6 m (stock): past maxDistance 30, silent", local->volumeDB, DB_SILENCE, 0.0 );
		// the -60 re-entry: occluded at d = p = 52.5 m, loss 36, no voice, the excess valid at -50; then loss 30
		//puncho - DL5b (DR-603's exception (b), DR-609): the case is built within the law. The stock hall above recorded
		// the stock kind, so a return from it is a change of kind (a cut to the law's own -36 dB target); the law's own miss
		// first (past E at 120 m) records the law's kind, and the law's return from its own miss keeps the floor re-entry
		local->parms.soundShaderFlags &= ~SSF_NO_OCCLUSION;
		w->distanceLaw = SND_DISTANCE_MODE_ENERGY;
		e->UpdateEmitter( w->listener.pos + idVec3( 120.0f * METERS_TO_DOOM, 0.0f, 0.0f ), notListener, &none );
		e->Update( now );
		w->smoothSnap = false;
		e->directDistance = 52.5f;
		local->routeM = 52.5f;
		local->routeLossDb = 36.0f;
		local->routeNoPath = false;
		local->excessDB.valid = true;
		local->excessDB.value = -50.0f;
		local->UpdateVolume( now );
		DistanceRoute_Near( "re-entry: a target under the floor waits at the floor with the taper", local->excessDB.value,
							-33.6460955 - fade, 2e-3 );
		DistanceRoute_Near( "re-entry: silent there, exactly -60", local->volumeDB, DB_SILENCE, 0.0 );
		local->routeLossDb = 30.0f;
		local->UpdateVolume( now );
		//puncho - DL4 r2 (AXDL4-11): strictly above -60 (staying there fails), by at most the step
		DistanceRoute_Check( "re-entry: rises from -60 by one step at a positive step", local->volumeDB > DB_SILENCE + 1e-3f &&
							 local->volumeDB <= DB_SILENCE + 0.75f + 1e-3f, local->volumeDB, DB_SILENCE );
		//puncho - DL4 r2 (AXDL4-2): d = 5, a silent 59 m path behind 30 dB waits at its floor (-22.234 dB of excess with
		// the fade 0); reopened at 5 m open, the dry rises from -60 by one step (DL4 started its step at -22.234)
		e->directDistance = 5.0f;
		local->routeM = 59.0f;
		local->routeLossDb = 30.0f;
		local->routeKey = 3;
		local->excessDB.valid = true;
		local->excessDB.value = -10.0f;
		local->drySilent = true;
		local->UpdateVolume( now );
		DistanceRoute_Near( "AXDL4-2: the silent 59 m path waits at its floor", local->excessDB.value, -22.2335587 - fade, 2e-3 );
		local->routeM = 5.0f;
		local->routeLossDb = 0.0f;
		local->routeKey = 4;
		local->UpdateVolume( now );
		DistanceRoute_Check( "AXDL4-2: reopened at 5 m, the dry rises from -60 by one step", local->volumeDB > DB_SILENCE + 1e-3f &&
							 local->volumeDB <= DB_SILENCE + 0.75f + 1e-3f, local->volumeDB, DB_SILENCE );
		//puncho - DL4 r2 (AXDL4-3): d = 5, the open route at 56 m (key 5) settled, then the 10 m route behind 10 dB (key
		// 6) wins, its target above the excess held (a voiceless channel's excess falls to a lower one at once): the dry
		// moves by at most one step (DL4 rose 15.8 dB at once)
		local->routeM = 56.0f;
		local->routeLossDb = 0.0f;
		local->routeKey = 5;
		local->excessDB.valid = false;
		local->UpdateVolume( now );
		const float settledA = local->volumeDB;
		DistanceRoute_Near( "AXDL4-3: the 56 m open route settles at -35.980 dB", settledA - fade, -35.9798737, 2e-3 );
		local->routeM = 10.0f;
		local->routeLossDb = 10.0f;
		local->routeKey = 6;
		local->UpdateVolume( now );
		DistanceRoute_Check( "AXDL4-3: the winner's change moves the dry by at most one step", fabsf( local->volumeDB - settledA ) <=
							 0.75f + 1e-3f, local->volumeDB - settledA, 0.75 );
	}
	else
	{
		idLib::Printf( "DL4a check SKIP the bodies: %s started no channel\n", shaderName );
	}
	w->distanceLaw = law;
	w->smoothSnap = snap;
	w->gainAlpha = alphaWas;
	w->gainParms = parmsWas;
	e->Free( true );
}

static void DistanceRoute_List( idSoundWorldLocal* w )
{
	const bool energy = ( w->distanceLaw != SND_DISTANCE_MODE_STOCK );
	idLib::Printf( "s_distanceRoutes: law %d (%s), serial %u, s_distanceLaw %d\n", w->distanceLaw, energy ? "energy" : "stock",
				   w->distanceLawSerial, s_distanceLaw.GetInteger() );
	if( w->occlusion != NULL && w->acoustics != NULL && w->acoustics->IsArmed() )
	{
		int made, settled;
		unsigned int inspections;
		float requested;
		w->occlusion->FloodCounts( made, settled, inspections, requested );
		idLib::Printf( "flood: %d labels made, %d settled, %u edge inspections, extended to %.2f m%s\n", made, settled, inspections,
					   requested * DOOM_TO_METERS, w->occlusion->LabelCapHit() ? ", stopped at its 1,024 labels" : "" );
	}
	else
	{
		idLib::Printf( "flood: none (no armed bake)\n" );
	}
	//puncho - DL4b (R-DL-7): the unbaked walks of the last update, and the cumulative starts and shots
	//puncho - DL4 r2 (AXDL4-4, AXDL4-5): the portals read (edges, evaluations, revalidations) and the tiers of the waits
	idLib::Printf( "walks: %d walkers, share %d, %d deferred, %d portals read (at most 16384), %d part way; tiers: full from "
				   "wait %d, partial at wait %d (64: none); %u delayed starts, %u one-shots ended before a route\n", w->walks.walkers,
				   w->walks.share, w->walks.deferred, w->walks.inspected, w->walks.backlog, w->walks.fullAge, w->walks.tierAge,
				   w->walks.delayedStarts, w->walks.expiredShots );
	for( int e = 0; e < w->emitters.Num(); e++ )
	{
		const idSoundEmitterLocal* emitter = w->emitters[e];
		for( int c = 0; c < emitter->channels.Num(); c++ )
		{
			const idSoundChannel* chan = emitter->channels[c];
			const bool bypass = ( chan->parms.soundShaderFlags & SSF_GLOBAL ) != 0 || emitter->emitterId == w->listener.id;
			//puncho - DL4 r2 (AXDL4-11): under the law a silent channel is listed too (a waiter, a cut, a re-entry)
			if( bypass || ( !energy && chan->hardwareVoice == NULL && chan->volumeDB <= DB_SILENCE ) || chan->soundShader == NULL )
			{
				continue;
			}
			if( energy )
			{
				//puncho - DL4 r2 (AXDL4-10): p is the gather's observation (the dry's path; d not occluded), "not
				// gathered" when none; the route's key, the excess the dry applies, its target and the path excess; the
				// voice's state. DL4 r3 (AXDL4R-1): the law's carry beside the shared excess (the dry applies their sum)
				const idSoundVoice* voice = chan->hardwareVoice;
				//puncho - DL8a (AXDL5AR2-3): the coupled send's physical path excess (pathExcessDB), printed only while the
				// armed rooms path observed it in the last update (its serial and epoch the reverb's now, the smoother
				// valid); "unobserved" otherwise (unbaked, gated, no room): never a zero or an older value as the path's
				const bool coupledSeen = chan->pathSeen.serial != 0 && chan->pathSeen.serial == w->reverb.RoomSerial() &&
										 chan->pathSeen.epoch == w->reverb.RoomSourceEpoch() && chan->pathExcessDB.valid;
				//puncho - CR3 r2 (AXCR-O-6, DR-777): and the coupled send's filter, its own pole's target with the route legs on
				// (the pick without their loss: build 179's filter), the dry's with them off (its pole is the dry's)
				idLib::Printf( "emitter %d channel %d %s: d %.2f r %.2f E %.2f range %.2f p %.2f%s key %d bearing ( %.0f %.0f %.0f ) loss "
							   "%.2f filter %.3f excess %.2f carry %.2f to %.2f coupled excess %s coupled filter %.3f dry %.2f dB%s voice %s\n", e,
							   chan->logicalChannel, chan->soundShader->GetName(), emitter->directDistance, chan->distance.nearM,
							   chan->distance.reachM, chan->routeRangeM, chan->routeM, !chan->routeObserved ? " (not gathered)" :
							   ( chan->routeNoPath ? " (no path)" : "" ), chan->routeKey, chan->routeOrigin.x, chan->routeOrigin.y,
							   chan->routeOrigin.z, chan->routeLossDb, chan->routeOcclusion, chan->excessDB.value, chan->dryCarryDb,
							   chan->excessTargetDB, coupledSeen ? va( "%.2f", chan->pathExcessDB.value ) : "unobserved",
							   ( ( s_occlusionRouteWalls.GetInteger() & 3 ) != 0 && w->occlusion != NULL ) ? chan->routePathOcclusion :
							   chan->routeOcclusion, chan->volumeDB, chan->drySilent ? " (silent)" : "",
							   ( voice == NULL ) ? "none" : ( voice->RoomDrySilent() ? "wet-only" : "dry" ) );
				if( emitter->walk.sourceArea >= 0 )
				{
					idLib::Printf( "  walk: areas %d to %d, %u cycles, %u portals read and %u moves since its root, waited %d, %s\n",
								   emitter->walk.sourceArea, emitter->walk.listenerArea, emitter->walk.cycles, emitter->walk.inspected,
								   emitter->walk.moves, emitter->walk.waited, ( emitter->walk.bestHops > 0 ) ?
								   va( "best %d portals (shut 0x%x, serial %u)", emitter->walk.bestHops, emitter->walk.bestShut,
									   emitter->walk.bestSerial ) : "no route held" );
				}
			}
			else
			{
				idLib::Printf( "emitter %d channel %d %s: d %.2f min %.2f max %.2f p %.2f (the emitter's) loss %.2f dry %.2f dB\n", e,
							   chan->logicalChannel, chan->soundShader->GetName(), emitter->directDistance, chan->parms.minDistance,
							   chan->parms.maxDistance, emitter->spatializedDistance, emitter->portalLossDb, chan->volumeDB );
			}
		}
	}
}

CONSOLE_COMMAND( s_distanceRoutes, "the energy law's baked dry: the latch, the flood and each heard channel's route; check [shader] runs DL4a's checks", NULL )
{
	idSoundWorldLocal* w = soundSystemLocal.currentSoundWorld;
	if( w == NULL )
	{
		idLib::Printf( "s_distanceRoutes: no playing sound world\n" );
		return;
	}
	if( args.Argc() < 2 || idStr::Icmp( args.Argv( 1 ), "check" ) != 0 )
	{
		DistanceRoute_List( w );
		return;
	}
	distanceRouteLines = 0;
	distanceRouteFails = 0;
	DistanceRoute_Fixtures();
	DistanceRoute_Bodies( w, ( args.Argc() > 2 ) ? args.Argv( 2 ) : "player_chaingun_fire" );
	idLib::Printf( "DL4a check: %d of %d passed\n", distanceRouteLines - distanceRouteFails, distanceRouteLines );
}
//puncho end

//puncho start - DL5b (R-DL-10; A-DL-5 5b, AXDL4-12): s_distanceAdmit, the director's view of the last update's voice
// admission under its latched law. Alone (or with a count of rows, 8 by default) it reads every channel that update
// visited (admitSerial): how many were muted at the floor, admitted (127 at most beside the insertion spare) or refused
// and dropped, and their rows; the order (the lowest winner's sort key against the highest loser's); exact ties in the
// traversal's order; the cushion's moves of the winners' raw pre-cushion dry (cushion-muted: pre above -60, post -60);
// on the rooms path each zone's W^2 added again over every current candidate, losers among them, in the traversal's
// order, against the reverb's frozen sum; then the lowest winners and the highest losers. "check" runs dltest admit's
// literal fixtures through this build's helpers. Nothing is changed
//puncho - DL5b r2 (AXDL5B-1, AXDL5B-5): under the law ties are read in its stable order (SndRoomLaw_TieOrder); the visit
// list only grows; every zone is listed; each zone's expected sum is derived apart from the sums' own answer; the order
// line takes the earliest of the highest loser's equals. The fixtures add the power sum, the tap's cap and the overflow
static_assert( SND_ROOMLAW_TAP_MAX == SND_ROOM_GAIN_MAX, "DL5b r2 (AXDL5B-2): the law's tap cap is the mixer's" );
static int distanceAdmitLines;
static int distanceAdmitFails;

static void DistanceAdmit_Check( const char* name, const bool pass, const double actual, const double expected )
{
	distanceAdmitLines++;
	distanceAdmitFails += pass ? 0 : 1;
	idLib::Printf( "DL5b check %s: %s: actual %.9g expected %.9g\n", pass ? "PASS" : "FAIL", name, actual, expected );
}

// the estimate of a unit room under the law: send s, G 1 ( fade 0 ), window 1, IR and route 1, c, T( p ) 1 when coupled
//puncho - DL5b r2 (AXDL5B-2, AXDL5B-3): and a fade (G = L( fade )) and a source IR, 1 and 0 dB above
static sndRoomSendEstimate_t DistanceAdmit_Estimate( const float preDb, const float send, const float coupled, const bool unclamped,
		const float fadeDb = 0.0f, const float irSource = 1.0f )
{
	sndRoomSendIn_t in;
	memset( &in, 0, sizeof( in ) );
	in.preCushionDb = preDb;
	in.fadeDb = fadeDb;
	in.straightDb = DB_SILENCE;
	in.send = send;
	in.coupled = coupled;
	in.irSource = in.irListener = in.routeEnergy = 1.0f;
	in.irSource = irSource;
	in.unclamped = unclamped;
	sndRoomLawIn_t law;
	memset( &law, 0, sizeof( law ) );
	law.window = 1.0f;
	law.taperP = ( coupled > 0.0f ) ? 1.0f : 0.0f;
	law.energy = true;
	sndRoomSendEstimate_t est;
	SndRoomLaw_Estimate( in, law, est );
	return est;
}

// dltest admit's literal expectations (a subset), in this build
static void DistanceAdmit_Fixtures()
{
	const float F = SND_ROOMLAW_FLOOR_GAIN;
	DistanceAdmit_Check( "a clamped +12 dB dry keys at 1, what H1 plays", SndRoomLaw_AdmitGain( false, 0.0f, 12.0f, 0.0f, false ) == 1.0f,
						 SndRoomLaw_AdmitGain( false, 0.0f, 12.0f, 0.0f, false ), 1.0 );
	const float six = SndRoomLaw_AdmitGain( false, 0.0f, 6.0f, 0.0f, true );
	DistanceAdmit_Check( "an unclamped +6 dB dry keys at 2", fabsf( six - 2.0f ) <= 1e-6f, six, 2.0 );
	DistanceAdmit_Check( "and sorts above the clamped +12 dB (the sort keys' difference above 0)", SndRoomLaw_SortKey( six, true ) >
						 SndRoomLaw_SortKey( 1.0f, true ), SndRoomLaw_SortKey( six, true ) - SndRoomLaw_SortKey( 1.0f, true ), 0.0 );
	const sndRoomSendEstimate_t twelve = DistanceAdmit_Estimate( 12.0f, 0.0f, 0.0f, false );
	DistanceAdmit_Check( "a current record's clamped +12 dB dry keys at 1 too (AXDL5A-10; DL5a keyed it at 4)", twelve.keyGain == 1.0f,
						 twelve.keyGain, 1.0 );
	DistanceAdmit_Check( "a dry at -60 keys at 0 and is muted", SndRoomLaw_Muted( true, SndRoomLaw_AdmitGain( false, 0.0f, -60.0f, 0.0f,
						 false ) ), SndRoomLaw_AdmitGain( false, 0.0f, -60.0f, 0.0f, false ), 0.0 );
	const float above = SndRoomLaw_AdmitGain( false, 0.0f, -59.99f, 0.0f, false );
	DistanceAdmit_Check( "a dry at -59.99 dB is admitted", !SndRoomLaw_Muted( true, above ), above, F );
	const sndRoomSendEstimate_t both = DistanceAdmit_Estimate( DB_SILENCE, 0.8f * F, 1.0f, false );
	DistanceAdmit_Check( ".8 F each of W and C: sqrt( W^2 + C^2 ) = 1.131 F, admitted", !SndRoomLaw_Muted( true,
						 SndRoomLaw_AdmitGain( true, both.keyGain, DB_SILENCE, 0.0f, false ) ) && fabsf( both.keyGain - 0.8f * sqrtf( 2.0f ) * F ) <=
						 1e-9f, both.keyGain / F, 0.8 * sqrt( 2.0 ) );
	const sndRoomSendEstimate_t wetW = DistanceAdmit_Estimate( DB_SILENCE, 0.8f * F, 0.0f, false );
	DistanceAdmit_Check( ".8 F of W alone is muted", SndRoomLaw_Muted( true, SndRoomLaw_AdmitGain( true, wetW.keyGain, DB_SILENCE, 0.0f,
						 false ) ), wetW.keyGain / F, 0.8 );
	DistanceAdmit_Check( "a stale wet stamp keys at D alone (0 at -60): muted", SndRoomLaw_Muted( true, SndRoomLaw_AdmitGain( false,
						 both.keyGain, DB_SILENCE, 0.0f, false ) ), SndRoomLaw_AdmitGain( false, both.keyGain, DB_SILENCE, 0.0f, false ), 0.0 );
	const sndRoomSendEstimate_t wetOnly = DistanceAdmit_Estimate( -75.0f, 0.01f, 0.0f, false );
	DistanceAdmit_Check( "a wet-only key (dry -75, W .01) is the wet's", fabsf( SndRoomLaw_AdmitGain( true, wetOnly.keyGain, -75.0f, 0.0f,
						 false ) - 0.01f ) <= 1e-9f, wetOnly.keyGain, 0.01 );
	const float g20 = SndRoomLaw_AdmitGain( false, 0.0f, -20.0f, 0.0f, false );
	const float g20b = SndRoomLaw_AdmitGain( false, 0.0f, -20.004f, 0.0f, false );
	DistanceAdmit_Check( "a .004 dB difference sorts by the gain, its keys' difference above 0 (the stock law's hundredths tie)",
						 SndRoomLaw_SortKey( g20, true ) > SndRoomLaw_SortKey( g20b, true ) && idMath::Ftoi( -20.0f * 100.0f ) ==
						 idMath::Ftoi( -20.004f * 100.0f ), SndRoomLaw_SortKey( g20, true ) - SndRoomLaw_SortKey( g20b, true ), 0.0 );
	// the dry cushion in the key's order: u = 3 - 1 = 2, a wet-only -75 first, then dry -40, -20, -35: the cutoff is the
	// third dry by dry (-40), not by the list; -40 becomes -60 (a cushion-muted winner), -35 -45, -20 kept, -75 -60
	float db[4] = { -75.0f, -40.0f, -20.0f, -35.0f };
	float target = 0.0f;
	SndRoomCushion_ApplyInPlace( db, 4, 3, 1, -30.0f, 10.0f, DB_SILENCE, 100.0f, target, sndRoomCushionListOrder_t() );
	DistanceAdmit_Check( "the cushion's cutoff is the third dry by dry, -40", target == -40.0f, target, -40.0 );
	DistanceAdmit_Check( "its posts -60, -60, -20, -45", db[0] == DB_SILENCE && db[1] == DB_SILENCE && db[2] == -20.0f &&
						 fabsf( db[3] + 45.0f ) <= 1e-4f, db[3], -45.0 );
	//puncho start - DL5b r2 (DR-616): the power sum. A dry at -6 dB ( D .5 ) and W .5 key at sqrt( .5 ), not max()'s .5
	const sndRoomSendEstimate_t sum = DistanceAdmit_Estimate( -6.0f, 0.5f, 0.0f, false );
	DistanceAdmit_Check( "a dry .5 and a wet .5 key at their power sum, sqrt( .5 ) (max() gave .5)", fabsf( sum.keyGain - 0.70710678f ) <=
						 1e-6f, sum.keyGain, 0.70710678 );
	// the hall's case: an even wet .66 above two dries, .5 and .25: the louder dry sorts first (max() tied them at .66)
	const sndRoomSendEstimate_t nearDry = DistanceAdmit_Estimate( -6.0f, 0.66f, 0.0f, false );
	const sndRoomSendEstimate_t farDry = DistanceAdmit_Estimate( -12.0f, 0.66f, 0.0f, false );
	DistanceAdmit_Check( "an even wet .66 above dries .5 and .25: the louder dry first (the sort keys' difference above 0)",
						 SndRoomLaw_SortKey( nearDry.keyGain, true ) > SndRoomLaw_SortKey( farDry.keyGain, true ), SndRoomLaw_SortKey( nearDry.keyGain,
								 true ) - SndRoomLaw_SortKey( farDry.keyGain, true ), 0.0 );
	// AXDL5B-2: a wet-only +30 dB own-room loop, s 3 / 64: its tap 32 is played at 16 (the mixer's contract), key .75
	const sndRoomSendEstimate_t loud = DistanceAdmit_Estimate( DB_SILENCE, 3.0f / 64.0f, 0.0f, true, 30.0f );
	DistanceAdmit_Check( "a +30 dB wet-only tap capped at 16 as the mixer plays it: key .75 (1.5 uncapped)", loud.keyGain == 0.75f,
						 loud.keyGain, 0.75 );
	DistanceAdmit_Check( "and its zone power .5625 (2.25 uncapped)", loud.sourceWetPower == 0.5625f, loud.sourceWetPower, 0.5625 );
	const float taps[6] = { 32.0f, -32.0f, 16.0f, 15.5f, FLT_MAX, -FLT_MAX };
	int tapsSame = 0;
	for( int k = 0; k < 6; k++ )
	{
		tapsSame += ( SndRoomLaw_CleanTap( taps[k] ) == SndRoom_CleanGain( taps[k] ) ) ? 1 : 0;
	}
	DistanceAdmit_Check( "the law's tap cap is the mixer's SndRoom_CleanGain (6 values)", tapsSame == 6, tapsSame, 6.0 );
	// AXDL5B-3: a +768 dB clamped shader overflows L: an invalid estimate, key 0 (-999 dB), no zone power
	const sndRoomSendEstimate_t over = DistanceAdmit_Estimate( 768.0f, 0.35f, 0.0f, false, 768.0f, 4.0f );
	DistanceAdmit_Check( "a +768 dB clamped dry overflows: invalid, key 0, -999 dB, no zone power", !over.valid && over.keyGain == 0.0f &&
						 over.keyDb == SND_ROOMSEND_NONE_DB && over.sourceWetPower == 0.0f, over.keyGain, 0.0 );
	// AXDL5B-1: the stable order of equal keys, the newer emitter first, then the earlier channel in one emitter
	DistanceAdmit_Check( "equal keys: the newer emitter first, then the earlier channel (the order's comparisons)",
						 SndRoomLaw_TieFirst( 7, SndRoomLaw_TieOrder( 5, 3 ), 7, SndRoomLaw_TieOrder( 4, 0 ) ) &&
						 SndRoomLaw_TieFirst( 7, SndRoomLaw_TieOrder( 5, 0 ), 7, SndRoomLaw_TieOrder( 5, 1 ) ) &&
						 !SndRoomLaw_TieFirst( 7, SndRoomLaw_TieOrder( 5, 1 ), 7, SndRoomLaw_TieOrder( 5, 0 ) ) &&
						 !SndRoomLaw_TieFirst( 6, SndRoomLaw_TieOrder( 9, 0 ), 7, SndRoomLaw_TieOrder( 1, 0 ) ), 1.0, 1.0 );
	//puncho end
}

// the world's sort key of a channel's last admission key under the latched law (the loop's two expressions)
static int DistanceAdmit_SortKey( const idSoundChannel* chan, const bool energy )
{
	return energy ? SndRoomLaw_SortKey( chan->admitKey, chan->CanMute() ) :
		   idMath::Ftoi( chan->admitKey * 100.0f + ( chan->CanMute() ? 0.0f : 100000.0f ) );
}

//puncho - DL5b r2 (AXDL5B-1, AXDL5B-5): a goes before b in the last update's admission: a larger sort key, or an equal one
// earlier in the law's stable order (the emitter's creation, newest first, then the channel) or the stock law's traversal
static bool DistanceAdmit_Before( const idSoundChannel* a, const idSoundChannel* b, const bool energy )
{
	const int keyA = DistanceAdmit_SortKey( a, energy );
	const int keyB = DistanceAdmit_SortKey( b, energy );
	if( keyA != keyB )
	{
		return keyA > keyB;
	}
	return energy ? ( a->admitTie > b->admitTie ) : ( a->roomState.record.traversal < b->roomState.record.traversal );
}

static void DistanceAdmit_List( idSoundWorldLocal* w, const int listRows )
{
	const bool energy = ( w->distanceLaw != SND_DISTANCE_MODE_STOCK );
	const unsigned int serial = w->admitSerial;
	const idSoundChannel* winners[MAX_HARDWARE_VOICES] = {};
	idList< const idSoundChannel* > visit;		// the visited channels in the traversal's order
	int muted = 0, admitted = 0, refused = 0, rows = 0, moved = 0, cushionMuted = 0;
	const idSoundChannel* highLoser = NULL;
	for( int e = 0; e < w->emitters.Num(); e++ )
	{
		for( int c = 0; c < w->emitters[e]->channels.Num(); c++ )
		{
			const idSoundChannel* chan = w->emitters[e]->channels[c];
			const int t = chan->roomState.record.traversal;
			if( serial == 0 || chan->admitSerial != serial || t < 0 )
			{
				continue;
			}
			//puncho - DL5b r2 (AXDL5B-5): grow only (AssureSize sets the count to t + 1 when that is smaller too, and this
			// reads the emitters opposite the traversal's way)
			if( t >= visit.Num() )
			{
				visit.AssureSize( t + 1, NULL );
			}
			visit[t] = chan;
			if( chan->admitRank >= 0 && chan->admitRank < MAX_HARDWARE_VOICES )
			{
				winners[chan->admitRank] = chan;
				admitted++;
				rows += ( chan->leadinSample != NULL ) ? chan->leadinSample->NumChannels() : 0;
				moved += ( chan->volumeDB != chan->dryPreDb ) ? 1 : 0;
				cushionMuted += ( chan->dryPreDb > DB_SILENCE && chan->volumeDB <= DB_SILENCE ) ? 1 : 0;
			}
			else if( energy ? SndRoomLaw_Muted( chan->CanMute(), chan->admitKey ) : ( chan->CanMute() && chan->admitKey <= DB_SILENCE ) )
			{
				muted++;
			}
			else
			{
				refused++;
				//puncho - DL5b r2 (AXDL5B-5): the highest loser is the earliest of its equals in the admission's order
				if( highLoser == NULL || DistanceAdmit_Before( chan, highLoser, energy ) )
				{
					highLoser = chan;
				}
			}
		}
	}
	idLib::Printf( "s_distanceAdmit: law %d (%s), update %u: %d channels visited, %d muted at the floor, %d admitted (at most 127 "
				   "beside the insertion spare), %d refused or dropped; %d of %d rows\n", w->distanceLaw, energy ?
				   "energy, keys are receiver gains" : "stock, keys are dB in hundredths", serial, muted + admitted + refused, muted, admitted,
				   refused, rows, MAX_HARDWARE_CHANNELS );
	int ties = 0, tieBreaks = 0, unsorted = 0;
	for( int r = 0; r < admitted; r++ )
	{
		if( winners[r] == NULL )
		{
			idLib::Printf( "  ranks: BROKEN (rank %d of %d holds no channel)\n", r, admitted );
			return;
		}
		const int key = DistanceAdmit_SortKey( winners[r], energy );
		const int above = ( r > 0 ) ? DistanceAdmit_SortKey( winners[r - 1], energy ) : key;
		unsorted += ( key > above ) ? 1 : 0;
		if( r > 0 && key == above )
		{
			ties++;
			//puncho - DL5b r2 (AXDL5B-1): the law's ties in its stable order, the stock law's in the traversal's
			tieBreaks += DistanceAdmit_Before( winners[r - 1], winners[r], energy ) ? 0 : 1;
		}
	}
	if( admitted > 0 )
	{
		const idSoundChannel* low = winners[admitted - 1];
		const int lowKey = DistanceAdmit_SortKey( low, energy );
		const int highKey = ( highLoser != NULL ) ? DistanceAdmit_SortKey( highLoser, energy ) : lowKey;
		//puncho - DL5b r2 (AXDL5B-5): at a tie the lowest winner goes before the earliest tied loser, in the order's terms
		const bool cutoff = ( highLoser == NULL ) || DistanceAdmit_Before( low, highLoser, energy );
		idLib::Printf( "  order: the winners %s; the lowest winner's key %.9g (sort %d), the highest loser's %.9g (sort %d, the earliest "
					   "of its equals, traversal %d): %s\n", ( unsorted == 0 ) ? "descend" : "do NOT descend", low->admitKey, lowKey,
					   ( highLoser != NULL ) ? highLoser->admitKey : 0.0f, highKey, ( highLoser != NULL ) ? highLoser->roomState.record.traversal : -1,
					   ( unsorted == 0 && cutoff ) ? "holds" : "BROKEN (or a loser refused for its rows)" );
	}
	//puncho - DL5b r2 (AXDL5B-1): the law's ties in its stable order; the cushion's value is the drifted cutoff (AXDL5B-6)
	const char* tieOrder = energy ? "the stable order (the emitter's creation, newest first, then the channel)" : "the traversal's order";
	idLib::Printf( "  ties: %d equal sort keys among the winners, %s\n", ties, ( tieBreaks == 0 ) ? va( "each in %s: holds", tieOrder ) :
				   va( "%d out of %s: BROKEN", tieBreaks, tieOrder ) );
	idLib::Printf( "  cushion: %.2f dB (the drifted cutoff); %d winners' dry moved from its raw pre-cushion dB, %d cushion-muted (pre above "
				   "-60, post -60)\n", w->currentCushionDB, moved, cushionMuted );
	// the rooms path's zone sums: each current candidate's W^2, the losers' too, in the traversal's order (the order the
	// emitter loop added them in), against the reverb's frozen sum and count
	const idSoundReverb& reverb = w->reverb;
	const unsigned int roomSerial = reverb.RoomSerial();
	//puncho start - DL5b r2 (AXDL5B-5): every zone an offered record names (current, a zone, a valid estimate: what
	// UpdateRoomSource offers the sums), with no cap; each zone's expected W^2 and count added here in double in the
	// traversal's order (the sums' own), whatever the sums answered: a record they refused (pad 1) is counted apart
	idList< int > zones;
	for( int t = 0; t < visit.Num() && roomSerial != 0; t++ )
	{
		const sndRoomRecord_t* r = ( visit[t] != NULL ) ? &visit[t]->roomState.record : NULL;
		if( r != NULL && SndRoomAdmit_Current( *r, reverb.RoomSourceEpoch(), roomSerial ) && r->sourceZone >= 0 && r->estimate.valid )
		{
			zones.AddUnique( r->sourceZone );
			if( r->law.energy && r->law.spillZonePlus1 > 0 && visit[t]->spillWetPower > 0.0f )
			{
				zones.AddUnique( ( int )r->law.spillZonePlus1 - 1 );
			}
		}
	}
	for( int z = 0; z < zones.Num(); z++ )
	{
		double sum = 0.0;
		int count = 0, losers = 0, refusedSums = 0;
		for( int t = 0; t < visit.Num(); t++ )
		{
			const sndRoomRecord_t* r = ( visit[t] != NULL ) ? &visit[t]->roomState.record : NULL;
			if( r == NULL || !SndRoomAdmit_Current( *r, reverb.RoomSourceEpoch(), roomSerial ) || !r->estimate.valid )
			{
				continue;
			}
			if( r->sourceZone == zones[z] )
			{
				sum += ( double )r->estimate.sourceWetPower;
				count++;
				losers += ( visit[t]->admitRank < 0 ) ? 1 : 0;
				refusedSums += ( r->pad != 0 ) ? 1 : 0;
			}
			if( r->law.energy && r->law.spillZonePlus1 == zones[z] + 1 && visit[t]->spillWetPower > 0.0f )
			{
				sum += ( double )visit[t]->spillWetPower;
				count++;
				losers += ( visit[t]->admitRank < 0 ) ? 1 : 0;
				refusedSums += visit[t]->spillRefused ? 1 : 0;
			}
		}
		double frozen = 0.0;
		int frozenCount = 0;
		bool hasSource = false;
		const bool got = reverb.RoomCandidate( roomSerial, zones[z], frozen, frozenCount, hasSource );
		idLib::Printf( "  zone %d: W2 %.9g over %d candidates (%d of them not admitted, %d refused by the sums), the reverb's %.9g over "
					   "%d: %s\n", zones[z], sum, count, losers, refusedSums, frozen, frozenCount, !got ? "not frozen in that serial (no "
					   "preparation ran)" : ( ( frozen == sum && frozenCount == count ) ? "same" : "DIFFERENT" ) );
	}
	//puncho end
	if( zones.Num() == 0 )
	{
		idLib::Printf( "  zones: no current candidate (no rooms path in that update)\n" );
	}
	for( int r = Max( 0, admitted - listRows ); r < admitted; r++ )
	{
		const idSoundChannel* chan = winners[r];
		idLib::Printf( "  rank %d: key %.9g pre %.2f post %.2f dB traversal %d voice %s %s\n", r, chan->admitKey, chan->dryPreDb, chan->volumeDB,
					   chan->roomState.record.traversal, ( chan->hardwareVoice == NULL ) ? "none" : "held",
					   ( chan->soundShader != NULL ) ? chan->soundShader->GetName() : "<no shader>" );
	}
	if( highLoser != NULL )
	{
		idLib::Printf( "  the highest loser: key %.9g pre %.2f dB traversal %d %s\n", highLoser->admitKey, highLoser->dryPreDb,
					   highLoser->roomState.record.traversal, ( highLoser->soundShader != NULL ) ? highLoser->soundShader->GetName() : "<no shader>" );
	}
}

CONSOLE_COMMAND( s_distanceAdmit, "the last update's voice admission under its law: counts, order, ties, cushion, zone sums; [rows] or check", NULL )
{
	idSoundWorldLocal* w = soundSystemLocal.currentSoundWorld;
	if( w == NULL )
	{
		idLib::Printf( "s_distanceAdmit: no playing sound world\n" );
		return;
	}
	if( args.Argc() < 2 || idStr::Icmp( args.Argv( 1 ), "check" ) != 0 )
	{
		DistanceAdmit_List( w, ( args.Argc() > 1 ) ? Max( 0, atoi( args.Argv( 1 ) ) ) : 8 );
		return;
	}
	distanceAdmitLines = 0;
	distanceAdmitFails = 0;
	DistanceAdmit_Fixtures();
	idLib::Printf( "DL5b check: %d of %d passed\n", distanceAdmitLines - distanceAdmitFails, distanceAdmitLines );
}
//puncho end
#endif

#if defined( USE_SOUND_MIXER ) && !defined( ID_RETAIL )
//puncho start - DL7 (R-DL-12, A-DL-7; WP-DL section 7's reversal probe): s_distanceSwitch [publications], the director's
// trace of a law switch through the live publication, on DL5a's PublishFrame observer (MX_SoundHardware.cpp, main thread,
// after Publish; not retail). Each of the next publications (default 8, at most 64) prints the playing world's latch,
// the commands that start, stop or hold, the law pair each carries, and whether every start and stop carries the latch
// (a held voice keeps the pair of its last targets); beside it the newest status the mixer returned (blocks between two
// updates are not seen one by one): its sequence, the pairs its slots adopted and the releases it flagged, and where the
// switch's serial was first consumed. "s_distanceSwitch air" lists each voiced positional channel's air: p, r, ell, the
// stock pole, the command's, and the loss the command's pole adds at 1, 4 and 8 kHz (the one-pole's response, apart
// from the fit), against ell at 8 kHz
//puncho - DL7 (R-DL-12): the definition's two top-level consts kept: MSVC decorates a pointer parameter's const
void Mixer_SetFrameObserver( void ( * const observer )( void* ctx, const sndMixFrame_t& frame ), void* const ctx );
extern idCVar s_distanceAir;	// snd_emitter.cpp

struct distanceSwitchSlot_t
{
	unsigned int	generation;
	unsigned int	lawSerial;
	unsigned char	state;
	unsigned char	lawEndpoint;
};
static distanceSwitchSlot_t	distanceSwitchLast[SND_MIX_MAX_VOICES];
static int					distanceSwitchLeft;			// publications still to trace
static int					distanceSwitchSeen;			// publications traced
static unsigned int			distanceSwitchSerial;		// the latch's serial at the last publication traced
static unsigned long long	distanceSwitchAt;			// the publication whose latch changed last, 0 none
static unsigned long long	distanceSwitchStatus;		// the newest status sequence printed
static int					distanceSwitchTagged;		// starts and stops checked against the latch
static int					distanceSwitchWrong;
//puncho - DL8a (AXDL7-5, AXDL6R-8): the trace's own counts. A start in a slot whose last publication still played
// another generation is a replacement (the old voice's end, which the mixer releases reflected, not a stop); a run with
// no start or stop proves nothing (UNPROVEN, never PASS); a held voice carrying an older pair than the latch is stale (a
// fence copy may keep one for a publication: two in a row fail); the switch's publication is reported once, consumed in
// the block of a status with its own sequence, or unobserved when the newest status passed it before the trace saw it
static int					distanceSwitchStarts, distanceSwitchStops, distanceSwitchReplaced;
static int					distanceSwitchStalePubs, distanceSwitchStaleRun, distanceSwitchStaleMax;
static int					distanceSwitchConsumed;		// the last switch's: 0 not yet, 1 in its block, 2 unobserved
//puncho - DL8a r2 (AXDL8A-2): each start traced is followed to its consumption by its slot and generation: the first
// status at or past its publication either holds that generation in the slot (consumed: played or silent, its rms) or
// another one (not seen consumed: the slot moved on before the trace looked). A rendered block's rms is not the first
// sample's time: the rig reports publication latency only, the sample onset stays unverified until device events exist
struct distanceSwitchStart_t
{
	unsigned long long	publication;
	unsigned int		generation;
	int					slot;
	int					emitter;	// the holder's world index, -1 none
	bool				resolved;
};
static const int			DISTANCE_SWITCH_STARTS = 32;
static distanceSwitchStart_t	distanceSwitchFollow[DISTANCE_SWITCH_STARTS];
static int					distanceSwitchFollowed;

//puncho - DL8a r2 (AXDL8A-2): the channel holding slot i's voice after this publication (main thread: the observer runs
// after Publish), so a start or stop names its emitter, channel, shader and origin; NULL when none holds it (a stop
// whose channel let its voice go)
static const idSoundChannel* DistanceSwitch_Holder( const idSoundWorldLocal* w, const int slot, const idSoundEmitterLocal*& owner )
{
	owner = NULL;
	for( int e = 0; w != NULL && e < w->emitters.Num(); e++ )
	{
		const idSoundEmitterLocal* emitter = w->emitters[e];
		for( int c = 0; c < emitter->channels.Num(); c++ )
		{
			const idSoundChannel* chan = emitter->channels[c];
			if( chan->hardwareVoice != NULL && chan->hardwareVoice->GetSlot() == slot )
			{
				owner = emitter;
				return chan;
			}
		}
	}
	return NULL;
}

static void DistanceSwitch_Observe( void* ctx, const sndMixFrame_t& frame )
{
	( void )ctx;
	const idSoundWorldLocal* w = soundSystemLocal.currentSoundWorld;
	const int law = ( w != NULL ) ? w->distanceLaw : 0;
	const unsigned int serial = ( w != NULL ) ? w->distanceLawSerial : 0;
	const unsigned char endpoint = ( law != SND_DISTANCE_MODE_STOCK ) ? SND_VOICE_LAW_ENERGY : SND_VOICE_LAW_STOCK;
	if( distanceSwitchSeen > 0 && serial != distanceSwitchSerial )
	{
		distanceSwitchAt = frame.sequence;
		distanceSwitchConsumed = 0;
	}
	int playing = 0, energy = 0, starts = 0, replaced = 0, stops = 0, held = 0, heldLatch = 0, details = 0;
	for( int i = 0; i < SND_MIX_MAX_VOICES; i++ )
	{
		const sndVoiceCmd_t& c = frame.voices[i];
		distanceSwitchSlot_t& last = distanceSwitchLast[i];
		playing += ( c.state == SND_VOICE_PLAY ) ? 1 : 0;
		energy += ( c.state == SND_VOICE_PLAY && c.lawEndpoint == SND_VOICE_LAW_ENERGY ) ? 1 : 0;
		const bool tagged = c.lawEndpoint == endpoint && c.lawSerial == serial;
		const bool start = distanceSwitchSeen > 0 && c.state == SND_VOICE_PLAY && c.generation != last.generation;
		const bool replace = start && last.state != SND_VOICE_OFF;	// both generations compared: the old one ends here
		const bool stop = distanceSwitchSeen > 0 && c.state == SND_VOICE_OFF && last.state != SND_VOICE_OFF &&
						  c.generation == last.generation;
		if( start || stop )
		{
			distanceSwitchTagged++;
			distanceSwitchWrong += tagged ? 0 : 1;
			starts += start ? 1 : 0;
			replaced += replace ? 1 : 0;
			stops += stop ? 1 : 0;
			//puncho - DL8a r2 (AXDL8A-2): the holder named on the line; a start kept to be followed to its consumption, and
			// its line printed past the 16 (the world's channels searched only for a line printed or a start kept)
			const bool follow = start && distanceSwitchFollowed < DISTANCE_SWITCH_STARTS;
			const bool print = follow || details < 16;
			const idSoundEmitterLocal* owner = NULL;
			const idSoundChannel* holder = print ? DistanceSwitch_Holder( w, i, owner ) : NULL;
			if( follow )
			{
				distanceSwitchStart_t& f = distanceSwitchFollow[distanceSwitchFollowed++];
				f.publication = frame.sequence;
				f.generation = c.generation;
				f.slot = i;
				f.emitter = ( owner != NULL ) ? owner->index : -1;
				f.resolved = false;
			}
			details++;
			if( print )
			{
				idLib::Printf( "  slot %d: %s generation %u, pair %u/%u (was %u/%u)%s dry %.4f, %s\n", i, !start ? "stop" : replace ?
							   va( "start (replacing generation %u)", last.generation ) : "start", c.generation, c.lawEndpoint,
							   c.lawSerial, last.lawEndpoint, last.lawSerial, tagged ? "" : " NOT the latch", c.dryGain,
							   ( holder == NULL || owner == NULL ) ? "held by no channel" : va( "emitter %d channel %d %s at ( %.0f %.0f %.0f )",
									   owner->index, holder->logicalChannel, ( holder->soundShader != NULL ) ? holder->soundShader->GetName() :
									   "<no shader>", owner->origin.x, owner->origin.y, owner->origin.z ) );
			}
		}
		else if( distanceSwitchSeen > 0 && c.state != SND_VOICE_OFF && c.generation == last.generation )
		{
			held++;
			heldLatch += tagged ? 1 : 0;
		}
		last.generation = c.generation;
		last.lawSerial = c.lawSerial;
		last.state = c.state;
		last.lawEndpoint = c.lawEndpoint;
	}
	distanceSwitchStarts += starts;
	distanceSwitchStops += stops;
	distanceSwitchReplaced += replaced;
	distanceSwitchStalePubs += ( held > heldLatch ) ? 1 : 0;
	distanceSwitchStaleRun = ( held > heldLatch ) ? distanceSwitchStaleRun + 1 : 0;
	distanceSwitchStaleMax = Max( distanceSwitchStaleMax, distanceSwitchStaleRun );
	idLib::Printf( "DL7 switch: publication %llu (latch law %d serial %u): playing %d (energy pair %d), starts %d (%d replacing a "
				   "generation in their slot), stops %d, held %d (%d with the latch, %d keep an older pair)\n", frame.sequence, law, serial,
				   playing, energy, starts, replaced, stops, held, heldLatch, held - heldLatch );
	// the newest status the sink returned, once a sequence
	const sndMixStatus_t& status = soundSystemLocal.hardware.GetStatus();
	if( status.sequence != distanceSwitchStatus )
	{
		const unsigned long long previous = distanceSwitchStatus;
		distanceSwitchStatus = status.sequence;
		int adopted = 0, adoptedLatch = 0, released = 0, mixed = 0;
		int flags[5] = { 0, 0, 0, 0, 0 };
		for( int i = 0; i < SND_MIX_MAX_VOICES; i++ )
		{
			adopted += ( status.law[i].endpoint == SND_VOICE_LAW_ENERGY ) ? 1 : 0;
			adoptedLatch += ( status.law[i].serial == serial && status.law[i].endpoint == endpoint ) ? 1 : 0;
			mixed += status.voices[i].playing ? 1 : 0;
			const unsigned char r = status.law[i].release;
			released += ( r != 0 ) ? 1 : 0;
			for( int b = 0; b < 5; b++ )
			{
				flags[b] += ( r & ( 1 << b ) ) ? 1 : 0;
			}
			if( r != 0 && released <= 16 )
			{
				idLib::Printf( "  consumed slot %d: release flags %d (reflected 1: a reuse, a lost loop or the outgoing stream's cut; stop 2; "
							   "window 4; EOF join 8; declick 16: the outgoing stream's cut), pair %u/%u, generation %u %s\n", i, r,
							   status.law[i].endpoint, status.law[i].serial, status.voices[i].generation,
							   status.voices[i].playing ? "playing" : "silent" );
			}
		}
		const char* consumed = "";
		if( distanceSwitchAt != 0 && distanceSwitchConsumed == 0 && status.sequence >= distanceSwitchAt )
		{
			distanceSwitchConsumed = ( status.sequence == distanceSwitchAt ) ? 1 : 2;
			consumed = ( distanceSwitchConsumed == 1 ) ? va( "; the switch's publication %llu consumed in this block", distanceSwitchAt ) :
					   va( "; the switch's publication %llu not seen consumed (the newest status went from %llu to %llu): unobserved",
						   distanceSwitchAt, previous, status.sequence );
		}
		idLib::Printf( "DL7 switch: consumed %llu (block %u): %d voices played, %d slots adopted the energy pair, %d the latch's pair; "
					   "releases %d (reflected %d, stop %d, window %d, EOF join %d, declick %d)%s\n", status.sequence, status.blocks, mixed,
					   adopted, adoptedLatch, released, flags[0], flags[1], flags[2], flags[3], flags[4], consumed );
		//puncho - DL8a r2 (AXDL8A-2): each start traced and not yet resolved, at the first status at or past its publication
		for( int k = 0; k < distanceSwitchFollowed; k++ )
		{
			distanceSwitchStart_t& f = distanceSwitchFollow[k];
			if( f.resolved || status.sequence < f.publication )
			{
				continue;
			}
			f.resolved = true;
			const sndMixVoiceStatus_t& v = status.voices[f.slot];
			if( v.generation == f.generation )
			{
				idLib::Printf( "DL7 switch: start consumed: slot %d generation %u emitter %d (publication %llu) in status %llu (block %u), "
							   "%s, rms %.6g\n", f.slot, f.generation, f.emitter, f.publication, status.sequence, status.blocks,
							   v.playing ? "playing" : "silent", v.rms );
			}
			else
			{
				idLib::Printf( "DL7 switch: start not seen consumed: slot %d generation %u emitter %d (publication %llu); status %llu (block "
							   "%u) holds generation %u: unobserved\n", f.slot, f.generation, f.emitter, f.publication, status.sequence,
							   status.blocks, v.generation );
			}
		}
	}
	distanceSwitchSerial = serial;
	distanceSwitchSeen++;
	if( --distanceSwitchLeft <= 0 )
	{
		const char* verdict = ( distanceSwitchTagged == 0 ) ? "UNPROVEN (no start or stop traced)" : ( distanceSwitchWrong != 0 ) ?
							  va( "FAIL (%d not)", distanceSwitchWrong ) : ( distanceSwitchStaleMax >= 2 ) ?
							  va( "FAIL (held voices kept an older pair %d publications in a row)", distanceSwitchStaleMax ) : "PASS";
		idLib::Printf( "DL7 switch: done, %d publications: %d starts (%d replacing a generation in their slot) and %d stops, each with "
					   "its world's latch; held voices with an older pair in %d publications (%d in a row at most); the switch's "
					   "publication %s: %s\n", distanceSwitchSeen, distanceSwitchStarts, distanceSwitchReplaced, distanceSwitchStops,
					   distanceSwitchStalePubs, distanceSwitchStaleMax, ( distanceSwitchAt == 0 ) ? "none (no switch traced)" :
					   ( distanceSwitchConsumed == 1 ) ? va( "%llu consumed in its block", distanceSwitchAt ) : ( distanceSwitchConsumed == 2 ) ?
					   va( "%llu unobserved", distanceSwitchAt ) : va( "%llu not yet consumed", distanceSwitchAt ), verdict );
		//puncho - DL8a r2 (AXDL8A-2): a start whose publication no status reached before the trace ended
		for( int k = 0; k < distanceSwitchFollowed; k++ )
		{
			const distanceSwitchStart_t& f = distanceSwitchFollow[k];
			if( !f.resolved )
			{
				idLib::Printf( "DL7 switch: start not resolved: slot %d generation %u emitter %d (publication %llu): the trace ended first\n",
							   f.slot, f.generation, f.emitter, f.publication );
			}
		}
		Mixer_SetFrameObserver( NULL, NULL );
	}
}

// the one-pole z += c( x - z )'s loss in dB at hz; 0 for c at or above 1
static double DistanceSwitch_PoleLoss( const double c, const double hz )
{
	if( !( c < 1.0 ) )
	{
		return 0.0;
	}
	const double k = 1.0 - cos( 2.0 * idMath::PI * hz / ( double )SND_MIX_SAMPLE_RATE );
	return -20.0 * log10( c / sqrt( c * c + 2.0 * ( 1.0 - c ) * k ) );
}

//puncho - DL8a (AXDL7-6): each voice's air against an expectation derived here, apart from what H1 supplied: the law,
// s_distanceAir, the dry's path (d, or an occluded channel's route never below d; none without one) and the near distance
// give ell = min( 6, .105291 ( p - r ) ), and R-DL-12's fit from the stock pole gives the expected command pole; H1's ell,
// the command's pole and the loss it adds at 8 kHz must each meet them. A coupled-only voice whose dry route failed takes
// the room route's air (AXDL7-2), which this check cannot read without a pick that writes the flood: SKIP, dltest air's.
// With a shader named, a voice of it must be listed
static void DistanceSwitch_Air( const idSoundWorldLocal* w, const char* named )
{
	int listed = 0, fails = 0, skips = 0, namedSeen = 0;
	const bool airOn = s_distanceAir.GetInteger() != 0;
	const bool energyLaw = ( w->distanceLaw == SND_DISTANCE_MODE_ENERGY );
	const double k = 1.0 - cos( 2.0 * idMath::PI * 8000.0 / ( double )SND_MIX_SAMPLE_RATE );
	for( int e = 0; e < w->emitters.Num(); e++ )
	{
		const idSoundEmitterLocal* emitter = w->emitters[e];
		for( int i = 0; i < emitter->channels.Num(); i++ )
		{
			const idSoundChannel* chan = emitter->channels[i];
			const bool global = ( chan->parms.soundShaderFlags & SSF_GLOBAL ) != 0;
			if( chan->hardwareVoice == NULL || !chan->hardwareVoice->HasStarted() || global || emitter->emitterId == w->listener.id )
			{
				continue;
			}
			const bool occluded = ( chan->parms.soundShaderFlags & SSF_NO_OCCLUSION ) == 0;
			const double d = emitter->directDistance;
			bool path = SndDistance_FiniteD( d ) && d >= 0.0;
			double p = d;
			if( occluded )
			{
				path = path && !chan->routeNoPath && SndDistance_FiniteD( chan->routeM ) && chan->routeM >= 0.0;
				p = Max( d, ( double )chan->routeM );
			}
			const double r = chan->distance.nearM;
			const double expected = ( airOn && energyLaw && path && SndDistance_FiniteD( r ) && r > 0.0 ) ?
									Min( 6.0, 0.105291 * Max( 0.0, p - r ) ) : 0.0;
			const double ell = chan->hardwareVoice->GetAirLossDb();
			const float stock = SoundFilterFrequency( 1000.0f / Max( 0.01f, chan->hardwareVoice->GetLastOcclusion() ),
								( float )SND_MIX_SAMPLE_RATE );
			const sndVoiceCmd_t& command = chan->hardwareVoice->GetCommand();
			const float coef = command.filterCoef;
			double pole = stock;
			if( expected > 0.0 && stock > 0.0f )
			{
				const double c = Min( ( double )stock, 1.0 );
				const double h = c * pow( 10.0, -expected / 20.0 ) / sqrt( c * c + 2.0 * ( 1.0 - c ) * k );
				const double fit = 2.0 / ( 1.0 + sqrt( 1.0 + 2.0 * ( 1.0 / ( h * h ) - 1.0 ) / k ) );
				pole = ( fit > 0.0 ) ? Min( fit, c ) : 0.0;
			}
			const double added = DistanceSwitch_PoleLoss( coef, 8000.0 ) - DistanceSwitch_PoleLoss( stock, 8000.0 );
			const bool coupledOnly = !path && command.dryGain == 0.0f && command.coupledGain > 0.0f;
			const bool pass = fabs( ell - expected ) <= 0.002 && fabs( ( double )coef - pole ) <= 1e-5 &&
							  ( ( expected > 0.0 ) ? fabs( added - expected ) <= 0.002 : coef == stock );
			const char* shader = ( chan->soundShader != NULL ) ? chan->soundShader->GetName() : "<no shader>";
			namedSeen += ( named != NULL && idStr::Icmp( shader, named ) == 0 ) ? 1 : 0;
			fails += ( !coupledOnly && !pass ) ? 1 : 0;
			skips += coupledOnly ? 1 : 0;
			idLib::Printf( "DL7 air: %s emitter %d channel %d: d %.3f p %.3f (%s) r %.3f ell %.4f dB expected %.4f, pole stock %.6f "
						   "command %.6f expected %.6f, loss 1/4/8 kHz %.3f/%.3f/%.3f dB (stock %.3f/%.3f/%.3f), added at 8 kHz %.4f: %s\n",
						   shader, emitter->index, chan->logicalChannel, d, p, path ? "valid" : "no path", r, ell, expected, stock, coef, pole,
						   DistanceSwitch_PoleLoss( coef, 1000.0 ), DistanceSwitch_PoleLoss( coef, 4000.0 ), DistanceSwitch_PoleLoss( coef, 8000.0 ),
						   DistanceSwitch_PoleLoss( stock, 1000.0 ), DistanceSwitch_PoleLoss( stock, 4000.0 ), DistanceSwitch_PoleLoss( stock, 8000.0 ),
						   added, coupledOnly ? "SKIP (a coupled-only voice: the room route's air, dltest air)" : pass ? "PASS" : "FAIL" );
			listed++;
		}
	}
	const bool absent = ( named != NULL && namedSeen == 0 );
	idLib::Printf( "DL7 air: s_distanceAir %d, law %d: %d voices, %d FAIL, %d SKIP%s\n", s_distanceAir.GetInteger(), w->distanceLaw,
				   listed, fails + ( absent ? 1 : 0 ), skips, ( named == NULL ) ? "" : absent ?
				   va( "; FAIL: no voice of %s listed", named ) : va( "; %s listed: %d", named, namedSeen ) );
}

CONSOLE_COMMAND( s_distanceSwitch, "trace a law switch through the next [publications] (default 8, at most 64); air [shader]: each voice's air", NULL )
{
	idSoundWorldLocal* w = soundSystemLocal.currentSoundWorld;
	if( w == NULL )
	{
		idLib::Printf( "s_distanceSwitch: no playing sound world\n" );
		return;
	}
	if( args.Argc() > 1 && idStr::Icmp( args.Argv( 1 ), "air" ) == 0 )
	{
		DistanceSwitch_Air( w, ( args.Argc() > 2 ) ? args.Argv( 2 ) : NULL );	//puncho - DL8a (AXDL7-6): [shader]
		return;
	}
	distanceSwitchLeft = ( args.Argc() > 1 ) ? idMath::ClampInt( 1, 64, atoi( args.Argv( 1 ) ) ) : 8;
	distanceSwitchSeen = 0;
	distanceSwitchSerial = w->distanceLawSerial;
	distanceSwitchAt = 0;
	distanceSwitchStatus = 0;
	distanceSwitchTagged = 0;
	distanceSwitchWrong = 0;
	distanceSwitchStarts = distanceSwitchStops = distanceSwitchReplaced = 0;	//puncho - DL8a (AXDL7-5)
	distanceSwitchStalePubs = distanceSwitchStaleRun = distanceSwitchStaleMax = distanceSwitchConsumed = 0;
	distanceSwitchFollowed = 0;	//puncho - DL8a r2 (AXDL8A-2)
	idLib::Printf( "DL7 switch: tracing %d publications, latch law %d serial %u, s_distanceLaw %d\n", distanceSwitchLeft, w->distanceLaw,
				   w->distanceLawSerial, s_distanceLaw.GetInteger() );
	Mixer_SetFrameObserver( DistanceSwitch_Observe, NULL );
}
//puncho end
#endif
