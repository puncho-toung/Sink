/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2016 Robert Beckebans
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

#ifndef __SND_LOCAL_H__
#define __SND_LOCAL_H__

#include "WaveFile.h"

// Maximum number of voices we can have allocated
#if defined( USE_SOUND_MIXER )	//puncho - V1 (R-V1-2): the engine's mixer's own counts (snd_mixer.h, included below in this build)
#define MAX_HARDWARE_VOICES		SND_MIX_MAX_VOICES
#define MAX_HARDWARE_CHANNELS	SND_MIX_MAX_SRC_CHANNELS
#else
#define MAX_HARDWARE_VOICES 48

// A single voice can play multiple channels (up to 5.1, but most commonly stereo)
// This is the maximum number of channels which can play simultaneously
// This is limited primarily by seeking on the optical drive, secondarily by memory consumption, and tertiarily by CPU time spent mixing
#define MAX_HARDWARE_CHANNELS 64
#endif	//puncho - V1

// We may need up to 3 buffers for each hardware voice if they are all long sounds
#if defined( USE_SOUND_MIXER )	//puncho - V1 (R-V1-2): only OpenAL's voices take a stream buffer; this build keeps 144
#define MAX_SOUND_BUFFERS ( 48 * 3 )
#else
#define MAX_SOUND_BUFFERS ( MAX_HARDWARE_VOICES * 3 )
#endif	//puncho - V1

// Maximum number of channels in a sound sample
#define MAX_CHANNELS_PER_VOICE	8

/*
========================
MsecToSamples
SamplesToMsec
========================
*/
ID_INLINE_EXTERN uint32 MsecToSamples( uint32 msec, uint32 sampleRate )
{
	return ( msec * ( sampleRate / 100 ) ) / 10;
}
ID_INLINE_EXTERN uint32 SamplesToMsec( uint32 samples, uint32 sampleRate )
{
	return sampleRate < 100 ? 0 : ( samples * 10 ) / ( sampleRate / 100 );
}

/*
========================
DBtoLinear
LinearToDB
========================
*/
ID_INLINE_EXTERN float DBtoLinear( float db )
{
	return idMath::Pow( 2.0f, db * ( 1.0f / 6.0f ) );
}
ID_INLINE_EXTERN float LinearToDB( float linear )
{
	return ( linear > 0.0f ) ? ( idMath::Log( linear ) * ( 6.0f / 0.693147181f ) ) : -999.0f;
}

//puncho - SA3-E (DR-193): shared unchanged with the route reference curve
/*
========================
SoundDistanceDB

//puncho - R-E6-9: Att( d ), the distance term UpdateVolume always used: 0 inside minDistance, the squared falloff
between, -120 dB at or beyond maxDistance; never below -120. Distances in meters, as the emitter keeps them
========================
*/
#if defined( USE_SOUND_MIXER )
//puncho - DL2 (R-DL-2, AXDLS2-1): the mixer's stock curve is snd_distance.h's portable body, the one TOOLS/conv/dltest runs
#include "snd_distance.h"
#include "snd_distance_walk.h"	//puncho - DL4b (R-DL-7): the unbaked walk's state, the emitter's and the world's
ID_INLINE float SoundDistanceDB( const float distance, const float minDistance, const float maxDistance )
{
	return SndDistance_StockDb( distance, minDistance, maxDistance );
}
#else
ID_INLINE float SoundDistanceDB( const float distance, const float minDistance, const float maxDistance )
{
	if( distance >= maxDistance )
	{
		return -120.0f;
	}
	if( ( distance > minDistance ) && ( maxDistance > minDistance ) )
	{
		const float f = ( distance - minDistance ) / ( maxDistance - minDistance );
		return Max( -120.0f, LinearToDB( Square( 1.0f - f ) ) );
	}
	return 0.0f;
}
#endif

// demo sound commands
typedef enum
{
	SCMD_STATE,				// followed by a load game state
	SCMD_PLACE_LISTENER,
	SCMD_ALLOC_EMITTER,
	SCMD_FREE,
	SCMD_UPDATE,
	SCMD_START,
	SCMD_MODIFY,
	SCMD_STOP,
	SCMD_FADE,
	SCMD_CACHESOUNDSHADER,
} soundDemoCommand_t;

#include "SoundVoice.h"

#if defined( USE_SOUND_MIXER )
#if !defined( _WIN32 ) && !defined( MX_NO_XAUDIO2 )
#define MX_NO_XAUDIO2 1
#endif

#if !defined( MX_NO_XAUDIO2 )
//puncho - C3e-C: on Windows the mixer keeps XAudio2 for the output device and cinematics.
#define OPERATION_SET 1

// RB: not available on Windows 8 SDK
#if defined(USE_WINRT) // (_WIN32_WINNT < 0x0602 /*_WIN32_WINNT_WIN8*/)
#include <mmdeviceapi.h>
#include <initguid.h> // For the pkey defines to be properly instantiated.
#include <propkeydef.h>
#include "functiondiscoverykeys_devpkey.h"
#include <string>
#include <vector>

DEFINE_PROPERTYKEY( PKEY_AudioEndpoint_Path, 0x9c119480, 0xddc2, 0x4954, 0xa1, 0x50, 0x5b, 0xd2, 0x40, 0xd4, 0x54, 0xad, 1 );

#pragma comment(lib,"xaudio2.lib")

struct AudioDevice
{
	std::wstring name;
	std::wstring id;
};
#else
#include <dxsdkver.h>
#endif
// RB end

#include <xaudio2.h>
#include <xaudio2fx.h>
#include <X3DAudio.h>

// RB: not available on Windows 8 SDK
#if !defined(USE_WINRT) // (_WIN32_WINNT < 0x0602 /*_WIN32_WINNT_WIN8*/)
	#include <xma2defs.h>
#endif
// RB end
#else
#ifndef SPEAKER_FRONT_LEFT
#define SPEAKER_FRONT_LEFT				0x1
#endif
#ifndef SPEAKER_FRONT_RIGHT
#define SPEAKER_FRONT_RIGHT				0x2
#endif
#ifndef SPEAKER_FRONT_CENTER
#define SPEAKER_FRONT_CENTER			0x4
#endif
#ifndef SPEAKER_LOW_FREQUENCY
#define SPEAKER_LOW_FREQUENCY			0x8
#endif
#ifndef SPEAKER_BACK_LEFT
#define SPEAKER_BACK_LEFT				0x10
#endif
#ifndef SPEAKER_BACK_RIGHT
#define SPEAKER_BACK_RIGHT				0x20
#endif
#ifndef SPEAKER_FRONT_LEFT_OF_CENTER
#define SPEAKER_FRONT_LEFT_OF_CENTER	0x40
#endif
#ifndef SPEAKER_FRONT_RIGHT_OF_CENTER
#define SPEAKER_FRONT_RIGHT_OF_CENTER	0x80
#endif
#ifndef SPEAKER_BACK_CENTER
#define SPEAKER_BACK_CENTER				0x100
#endif
#ifndef SPEAKER_SIDE_LEFT
#define SPEAKER_SIDE_LEFT				0x200
#endif
#ifndef SPEAKER_SIDE_RIGHT
#define SPEAKER_SIDE_RIGHT				0x400
#endif
#ifndef SPEAKER_7POINT1_SURROUND
#define SPEAKER_7POINT1_SURROUND		0x63F
#endif
#endif // !MX_NO_XAUDIO2

static constexpr float SND_MIX_MAX_FILTER_FREQUENCY = 1.0f;

#include "snd_voice.h"
#include "SoundSampleBinary.h"
#include "Mixer/MX_SoundSample.h"
#include "Mixer/MX_SoundVoice.h"
#if defined( MX_NO_XAUDIO2 )
#include "Mixer/MX_SoundSink_SDL.h"
#else
#include "XAudio2/XA2_SoundSink.h"
#endif
#include "Mixer/MX_SoundHardware.h"
const int SND_MIX_SAMPLE_RATE = 44100;
float SoundFilterFrequency( float cutoffHz, float filterRate );

#elif defined(USE_OPENAL)

//#define AL_ALEXT_PROTOTYPES

// SRS - Added check on OSX for OpenAL Soft headers vs macOS SDK headers
#if defined(__APPLE__) && !defined(USE_OPENAL_SOFT_INCLUDES)
	#include <OpenAL/al.h>
	#include <OpenAL/alc.h>
#else
	#include <AL/al.h>
	#include <AL/alc.h>
	#include <AL/alext.h>
#endif

#include "OpenAL/AL_SoundSample.h"
#include "OpenAL/AL_SoundVoice.h"
#include "OpenAL/AL_SoundHardware.h"

ID_INLINE_EXTERN ALenum CheckALErrors_( const char* filename, int line )
{
	ALenum err = alGetError();
	if( err != AL_NO_ERROR )
	{
		idLib::Printf( "OpenAL Error: %s (0x%x), @ %s %d\n", alGetString( err ), err, filename, line );
	}
	return err;
}
#define CheckALErrors() CheckALErrors_(__FILE__, __LINE__)

ID_INLINE_EXTERN ALCenum CheckALCErrors_( ALCdevice* device, const char* filename, int linenum )
{
	ALCenum err = alcGetError( device );
	if( err != ALC_NO_ERROR )
	{
		idLib::Printf( "ALC Error: %s (0x%x), @ %s %d\n", alcGetString( device, err ), err, filename, linenum );
	}
	return err;
}
#define CheckALCErrors(x) CheckALCErrors_((x), __FILE__, __LINE__)

#elif defined(_MSC_VER) // DG: stub out xaudio for MinGW etc

#define OPERATION_SET 1

// RB: not available on Windows 8 SDK
#if defined(USE_WINRT) // (_WIN32_WINNT < 0x0602 /*_WIN32_WINNT_WIN8*/)
#include <mmdeviceapi.h>
#include <initguid.h> // For the pkey defines to be properly instantiated.
#include <propkeydef.h>
#include "functiondiscoverykeys_devpkey.h"
#include <string>
#include <vector>

DEFINE_PROPERTYKEY( PKEY_AudioEndpoint_Path, 0x9c119480, 0xddc2, 0x4954, 0xa1, 0x50, 0x5b, 0xd2, 0x40, 0xd4, 0x54, 0xad, 1 );

#pragma comment(lib,"xaudio2.lib")

struct AudioDevice
{
	std::wstring name;
	std::wstring id;
};
#else
#include <dxsdkver.h>
#endif
// RB end

#include <xaudio2.h>
#include <xaudio2fx.h>
#include <X3DAudio.h>

// RB: not available on Windows 8 SDK
#if !defined(USE_WINRT) // (_WIN32_WINNT < 0x0602 /*_WIN32_WINNT_WIN8*/)
	#include <xma2defs.h>
#endif
// RB end

#include "XAudio2/XA2_SoundSample.h"
#include "XAudio2/XA2_SoundVoice.h"
#include "XAudio2/XA2_SoundHardware.h"

//puncho - R-E6-39: the rate the mastering voice is created at, so the input rate of every voice's destination and the
// rate XAudio2 runs each voice's filter at (XA2_SoundHardware.cpp's mastering voice, XA2_SoundVoice.cpp)
const int SND_MIX_SAMPLE_RATE = 44100;

//puncho - R-E6-39, DR-201: the one-pole coefficient for a cutoff at filterRate, the input rate of the voice's
// destination (SND_MIX_SAMPLE_RATE), never the sample's rate; open (XAUDIO2_MAX_FILTER_FREQUENCY) when
// cutoff >= 100,000 Hz. Pure; the voice on both threads and s_smoothSelfTest call it. In XA2_SoundVoice.cpp.
float SoundFilterFrequency( float cutoffHz, float filterRate );

#else // not _MSC_VER => MinGW, GCC, ...
// just a stub for now
#include "stub/SoundStub.h"
#endif // _MSC_VER ; DG end


#include "../libs/oggvorbis/ogg/ogg.h"
#include "../libs/oggvorbis/vorbis/vorbisfile.h"

//
// idSoundDecoder_Vorbis
//
class idSoundDecoder_Vorbis
{
public:
	idSoundDecoder_Vorbis();
	~idSoundDecoder_Vorbis();

	virtual bool				Open( const char* fileName );
	virtual bool				IsEOS( void );
	virtual void				Seek( int samplePos );
	virtual int					Read( void* buffer, int bufferSize );
	virtual int64_t				Size( void );
	virtual int64_t				CompressedSize( void );
	virtual void				GetFormat( idWaveFile::waveFmt_t& format );

private:
	idSoundSample* sample;
	OggVorbis_File* vorbisFile;
	idFile* mhmmio;
};

//------------------------
// Listener data
//------------------------
struct listener_t
{
	idMat3	axis;		// orientation of the listener
	idVec3	pos;		// position in meters
	int		id;			// the entity number, used to detect when a sound is local
	int		area;		// area number the listener is in
};

class idSoundFade
{
public:
	int		fadeStartTime;
	int		fadeEndTime;
	float	fadeStartVolume;
	float	fadeEndVolume;


public:
	idSoundFade()
	{
		Clear();
	}

	void	Clear();
	void	SetVolume( float to );
	void	Fade( float to, int length, int soundTime );

	float	GetVolume( int soundTime ) const;
};

//puncho - R-E6-1, R-E6-2: one value moving toward a target by a fraction alpha per update, a step bounded by maxStep.
// The world fills one parameter set per kind and its alpha once per update (R-E6-3); Step never reads tauMs.
const float SMOOTH_NO_CAP = -1.0f;

struct soundSmoothParms_t
{
	float	tauMs;		// time constant; read only by the caller's Alpha( dtMs, tauMs ), never by Step
	float	maxStep;	// largest move of one Step, in the value's unit; < 0 (SMOOTH_NO_CAP): no cap; 0: no move
	float	arrive;		// |target - value| <= arrive after a Step sets value = target; >= 0
};

class idSoundSmooth
{
public:
	float			value;
	bool			valid;		// false: the next Step snaps; all zero = not valid

	void			Invalidate();
	void			Snap( float target );
	float			Step( float target, float alpha, const soundSmoothParms_t& p, bool snap );
	static float	Alpha( float dtMs, float tauMs );	// 1 when tauMs <= 0; 0 when dtMs <= 0; else 1 - exp( -dtMs / tauMs )
};

/*
================================================
idSoundChannel
================================================
*/
#if defined( USE_SOUND_MIXER )
//puncho start - R3b1 (R-R3-33): a channel's room record (snd_roomsend.h, cleared by ResetRoomSend) and, beside it, its
// persistent allocation identity. idBlockAlloc constructs every allocation in place, so each one takes a new
// process-monotonic channelId (idSoundReverb::NextRoomChannelId) and identityEpoch 0; never reset per update, mute,
// list change or logical channel. Nothing here is saved or sent; R3b1 reads none of it
#include "snd_roomsend.h"
struct sndRoomChannelSlot_t
{
	sndRoomChannelSlot_t();		// snd_reverb.cpp
	sndRoomRecord_t			record;
	uint64					channelId;
	unsigned int			identityEpoch;
	unsigned int			pad;
};
//puncho end
//puncho - CR45 r1 (F3): idSoundChannel::roomCoupleMemo's places
enum { SND_ROOMMEMO_FALL = 0, SND_ROOMMEMO_COUPLED = 1, SND_ROOMMEMO_SHARE = 2, SND_ROOMMEMO_ZONE = 3 };
//puncho - DL5a r2 (AXDL5A-4): the main thread's read of the mixer's record of a voice's own send (MX_SoundHardware.cpp):
// true when the last publication (ordinary or fence) routed it under this zone, epoch and serial; generation its command's
bool Mixer_RoomWindowPublished( const idSoundVoice* voice, int zone, unsigned int epoch, unsigned int serial, unsigned int& generation );
//puncho start - R3b2 (R-R3-34): SND_ROOM_GATE names a channel's room gate at a hard gate's return; the reasons
// (SND_ROOMGATE_*) are snd_occlusion.h's since round 2, in the order the bodies test them
#define SND_ROOM_GATE( reason )		roomState.record.gateReason = ( unsigned char )( reason )
//puncho end
//puncho start - R3b2 round 2 (AXR3b2S-9): the emitter's room-source state of one update, a local of its body handed
// to its channels: the arm, the source zone and its lookup, the map's reach (once an update) and whether the emitter's
// max-range return is taken (a local's dry is then -60, AXR3b2S-4). Nothing of it stays on the emitter
struct sndRoomEmitterUpdate_t
{
	float			mapReach;		// RoomMapReach at the listener, units; set only while armed
	int				zone;			// the area's zone, else P; -1 not armed or not looked up
	int				lookups;		// PointInArea calls, 0 to 19
	bool			arm;			// R-R3-34's arm
	bool			lookupFailed;	// no area at the origin or within the 18 offsets: P
	bool			beyondEmitter;	// the emitter's max-range return, on the armed path
	bool			pad;
};
#define SND_ROOM_UPDATE_PARAM		, const sndRoomEmitterUpdate_t* room
#define SND_ROOM_UPDATE_ARG( a )	, a
//puncho end
#else
#define SND_ROOM_GATE( reason )
#define SND_ROOM_UPDATE_PARAM
#define SND_ROOM_UPDATE_ARG( a )
#endif

class idSoundChannel
{
public:
	bool	CanMute() const;

	void	Mute();
	bool	CheckForCompletion( int currentTime );

	void	UpdateVolume( int currentTime );
	void	UpdateHardware( float volumeAdd, int currentTime );
	//puncho - SB3-K (R-SB3-22, R-SB3-24): the entry points above call the bodies below < false >, today's code; the
	// ...Gated ones call them < true >. The emitter body calls the UpdateVolume pair and the world body the UpdateHardware
	// pair, each by its own arm. Defined in snd_emitter.cpp
	void	UpdateVolumeGated( int currentTime SND_ROOM_UPDATE_PARAM );	//puncho - R3b2 round 2: the emitter's room state
	void	UpdateHardwareGated( float volumeAdd, int currentTime );
private:
	template< bool gated >
	ID_FORCE_INLINE void	UpdateVolumeBody( int currentTime SND_ROOM_UPDATE_PARAM );
	template< bool gated >
	ID_FORCE_INLINE void	UpdateHardwareBody( float volumeAdd, int currentTime );
public:

	// returns true if this channel is marked as looping
	bool	IsLooping() const;

	class idSoundEmitterLocal* 	emitter;

	int						startTime;
	int						endTime;
	int						logicalChannel;
	bool					allowSlow;

	soundShaderParms_t		parms;				// combines shader parms and per-channel overrides
	const idSoundShader* 	soundShader;
	idSoundSample* 			leadinSample;
	idSoundSample* 			loopingSample;
	idSoundFade				volumeFade;

	float					volumeDB;			// last volume at which this channel will play (calculated in UpdateVolume)
	float					currentAmplitude;	// current amplitude on the hardware voice

	// hardwareVoice will be freed and NULL'd when a sound is out of range,
	// and reallocated when it comes back in range
	idSoundVoice* 			hardwareVoice;

	//puncho - R-E6-9, R-E6-11, R-E6-12, R-E6-42: written every update for every channel that reaches them; SB3's log reads
	// them. excessDB glides the occlusion excess over the straight distance term; panOffset glides the portal displacement
	// (spatializedOrigin - origin); occlusion glides the low-pass toward occTarget. Pitch is not smoothed. 48 bytes.
	float					excessTargetDB;
	float					occTarget;
	idSoundSmooth			excessDB;
	idSoundSmooth			occlusion;
	idSoundSmooth			occlusionDb;		// D1: 2.5 kHz band-excess dB smoother (replaces reciprocal-cutoff glide)
	idSoundSmooth			panOffset[3];

#if defined( USE_SOUND_MIXER )
	//puncho start - R3b1 (R-R3-33): the room record, read through these names only (no second copy of its math)
	sndRoomChannelSlot_t	roomState;
	void					ResetRoomSend()
	{
		SndRoomRecord_Reset( roomState.record );
	}
	float					RoomKeyDb() const
	{
		return roomState.record.estimate.keyDb;
	}
	float					RoomFadeDb() const
	{
		return roomState.record.in.fadeDb;
	}
	float					RoomPreCushionDb() const
	{
		return roomState.record.in.preCushionDb;
	}
	float					RoomSourceSend() const
	{
		return roomState.record.out.sourceSend;
	}
	float					RoomCoupledSend() const
	{
		return roomState.record.out.coupledSend;
	}
	float					RoomSourceWetPower() const
	{
		return roomState.record.estimate.sourceWetPower;
	}
	//puncho end
	//puncho start - R3b2 (R-R3-34, R-R3-36): the room source's estimate and registration (UpdateVolumeBody< true >), its
	// shadow sends (H1) and its capture. roomCap is this update's capture record, read only while roomCapSerial is the
	// reverb's serial and the capture is on: the console never runs between the emitter loop and H1
	sndRoomCapCand_t*		roomCap;
	unsigned int			roomCapSerial;
	void					UpdateRoomSource( const sndRoomEmitterUpdate_t& room, float dryDB, float fadeDB, float straightDB, bool global,
											  bool emitterIsListener, int lateGate );
	void					UpdateRoomSends( float volumeAdd );
	void					CaptureRoomSource( const sndRoomEmitterUpdate_t& room, const sndRoomWetBoundIn_t* bound,
											   const sndRoomWetBoundOut_t* reach );
	void					BindRoomIdentity( unsigned int epoch );	// round 2 (AXR3b2S-3): each attached update
	void					CaptureRoomCommand();		// not retail
	//puncho end
	//puncho start - DL2 (R-DL-4; AXDLS2-2, AXDLS2-4): the channel's distance law. parms.energy is its own raw (0
	// absent); the speaker's is emitter->parms.energy and the shader's soundShader->parms.energy, read at each resolve.
	// distanceRowM is DL's definition row as copied at start or at a definition edit. distanceExplicit holds the
	// SND_DISTANCE_FIELD_* bits this channel set itself (ModifySound or a CHANNEL edit), equal values too; a speaker
	// edit gives the others the speaker's new value. distance is resolved again at start, ModifySound, a raw or field
	// edit, a shader parse; a restored channel stays unresolved (distanceResolved false) until DL3r. roomState.channelId
	// is the editor's id for it.
	//puncho - DL3r (R-DL-5): a restored channel now resolves at its shader lookup (ReadFromSaveGame), its raw and its
	// distanceExplicit from a tagged record's, an untagged one's explicit only where its flattened value differs
	//puncho - DL2 r2 (AXDL12-4): an unresolved channel's query and its first resolution read the current named row,
	// not the zero a restore leaves. AXDL12-10: 96 B a channel measured on MSVC x64 (296 to 392): these four 88 B, and
	// parms.energy 4 B with its 4 B of alignment
	sndDistanceResolved_t	distance;
	float					distanceRowM;
	int						distanceExplicit;
	bool					distanceResolved;
	void					ResolveDistanceInto( sndDistanceResolved_t& out ) const;
	void					ResolveDistance();
	void					InheritDistanceFields( int fields );		// the given fields this channel did not set
	void					ApplyDistanceEdit( const sndDistanceEdit_t& edit );
	//puncho end
	//puncho start - DL4a (R-DL-6): the channel's own route under the energy law, written each update of the law before
	// its body (ResetRoute at the emitter's top, RouteRanges, then SA3-E's resolve or the unbaked walk) and read only
	// under it: the bearing's point (units), p (metres), the combined low-band loss, the low-pass target, the search
	// range (metres) and no path. 32 B
	idVec3					routeOrigin;
	float					routeM;
	float					routeLossDb;
	float					routeOcclusion;
	float					routeRangeM;
	bool					routeNoPath;
	bool					routeSeen;		//puncho - DL4b (R-DL-7): the walk has served it once (not reset by ResetRoute)
	//puncho - DL4 r2: routeObserved (AXDL4-10): this update's gather wrote the route above (ShareRoute), so p is
	// the path the dry takes (d for a channel not occluded); ResetRoute clears it. routeFound (AXDL4-9): a route the
	// walk held within its range, at any update since it started (a one-shot's own outcome). routeKey (AXDL4-3): the
	// identity of this update's route: 0 direct (p = d), -1 none, else the baked route's chain key (DL4 r3) or the walk's
	// SndWalk_Key. The body's last update (AXDL4-2, AXDL4-3, SndDistanceRoute_ExcessFrom): drySilent (the law silenced
	// the dry: a cut, the excess at its floor, the group's miss), the route key and B( T( p ) ) it took. pathExcessDB:
	// the physical path excess (doors and loss), gliding to its target with E6's step and never held at the dry's floor
	// or seeded at re-entry, for the coupled send (AXDL5A-2, DL5a round 2). 56 B with the route above
	bool					routeObserved;
	bool					routeFound;
	bool					drySilent;
	int						routeKey;
	//puncho - DL4 r5 (DR-603): dryRouteKey set says the law's positional body had the dry last (unset: the stock law's,
	// a bypass's or none); a body of the other kind cuts there, re-seeding at its own target (snd_emitter.cpp)
	int						dryRouteKey;
	float					dryTaperDb;
	idSoundSmooth			pathExcessDB;
	//puncho - CR3 r1 (AXCR-O-1, CR3-DESIGN D4): the coupled send's path, p (metres) and the combined low-band loss of the
	// channel's pick on the routes without the legs' wall loss (ResolveChannelRoutes), build 179's route whichever route
	// the legs make the dry's; routeM and routeLossDb themselves wherever no leg was charged (ResetRoute, ShareRoute)
	float					routePathM;
	float					routePathLossDb;
	//puncho - CR3 r2 (AXCR-O-6, DR-777): and that pick's low-pass target (both bands without the legs): the coupled send's own
	// pole's (UpdateHardwareBody), routeOcclusion itself wherever no leg was charged; coupledOcclusion glides it as occlusion
	// glides the dry's, while the pole is on (all zero at construction and invalid while off, so it snaps when it starts)
	float					routePathOcclusion;
	idSoundSmooth			coupledOcclusion;
	idSoundSmooth			coupledOcclusionDb;	// D1: coupled pole 2.5 kHz band-excess dB smoother
	idSoundSmooth			airDB;				// glided ISO 9613-1 air absorption (dry)
	idSoundSmooth			coupledAirDB;		// glided ISO 9613-1 air absorption (coupled pole)
	void					ResetRoute( const idVec3& from, const float directM )
	{
		routeOrigin = from;
		routeM = directM;
		routeLossDb = 0.0f;
		routePathM = directM;		//puncho - CR3 r1
		routePathLossDb = 0.0f;
		routePathOcclusion = 0.0f;	//puncho - CR3 r2
		routeOcclusion = 0.0f;
		routeRangeM = 0.0f;
		routeNoPath = false;
		routeObserved = false;	//puncho - DL4 r2 (AXDL4-10, AXDL4-3): not gathered; direct until a resolve
		routeKey = 0;
	}
	//puncho end
	//puncho - DL5a r2 (AXDL5A-1, AXDL5A-8, AXDL5A-9): the room window of the channel's last estimate under the law
	// (SndRoomLaw_Window), cleared at construction only (a new allocation) and never by the record's reset; 20 B
	sndRoomWindow_t			roomWindow;
	//puncho - DL4 r3 (AXDL4R-1): the energy law's own carry, the part of the dry's composed excess above 0 (a handoff to a
	// steeper taper, SndDistanceRoute_SplitCarry): never in excessDB, which the stock law and a bypass read; they clear it,
	// as does the construction. 4 B
	float					dryCarryDb;
	//puncho - DL5a r3 (AXDL5AR-2): pathExcessDB's last observation, its serial, epoch and endpoint (SndRoomLaw_PathNext):
	// UpdateRoomSource alone steps the excess now, gliding only on consecutive observations from one area; cleared at
	// construction. 12 B
	sndRoomPathSeen_t		pathSeen;
	//puncho - CR45 (CR4, CR5; R4): the source tap's fall, the doorway's share (law 1) and the coupled tap's fall, dB, each
	// gliding as the room's level does (UpdateRoomSource), and the serial of their last step (a gap snaps them). Cleared at
	// construction; a part off or unable to play is forgotten (snaps when it plays again). 28 B
	idSoundSmooth			roomFallDB;
	idSoundSmooth			roomShareDB;
	idSoundSmooth			roomCoupledFallDB;
	unsigned int			roomCoupleSerial;
	//puncho - CR45 r1 (F2, F3): the epoch and the sound's zone of their last step (a change forgets the glides), the gain memos
	// (SND_ROOMMEMO_*: the source and coupled falls and the share as played, F_Z) and the share's log memo. 76 B with the above
	unsigned int			roomCoupleEpoch;
	int						roomCoupleZone;
	sndRoomGainMemo_t		roomCoupleMemo[4];
	sndRoomLogMemo_t		roomShareLog;
	//puncho - NPB: (B5, DR-808 2) the coupled tap's 1 - e_z under s_acousticPlace, dB (floor -40.5), on a glide of its own: a step of
	// the gain set's at most, cut so that with the move of the coupled send's other parts this update (the share, the path excess, the
	// taper, the coupled fall) the send moves at most 1 dB, so it never stacks past the gate on a CR45 glide; the other parts' dB at the
	// last step and its serial, epoch and zone (SndRoomGlide_Snap's rule forgets it). 24 B
	float					placeOffDb;
	float					placeOtherDb;
	unsigned int			placeOffSerial;
	unsigned int			placeOffEpoch;
	int						placeOffZone;
	bool					placeOtherValid;
	int						roomCoupledDest;		//puncho - NPE: last coupled target room (P for foreign, S for spill)
	float					spillPathM;				//puncho - NPE: own-room sound->opening->listener path length in m for coupled air pole
	float					spillWetPower;			//puncho - NPE: C^2 offered to spillZonePlus1-1 in this serial (for s_distanceAdmit)
	bool					spillRefused;			//puncho - NPE: AddRoomCandidate refused the spill candidate in this serial
	//puncho - DL4 r6 (AXDL4R4-1, AXDL4R4-2, DR-609): the kind of the body the channel last took, recorded on every
	// update it takes in snd_emitter.cpp (the body, a miss, the rooms restore): 0 none (fresh), 1 stock positional,
	// 2 stock bypass (global or the listener's own channel under the stock law), 3 energy positional, 4 energy bypass.
	// A change of it is a cut (DR-603); the stock pair 1 and 2 glides as before
	unsigned char			bodyKind;
	//puncho - DL5b (R-DL-10, AXDL4-12): the world's admission of the channel at its last visit (the world's admitSerial),
	// under either law: dryPreDb the raw pre-cushion dry it was admitted by (every cushion then maps volumeDB in place,
	// which holds the post-cushion dry), admitKey its key (the law's receiver gain, the stock law's dB), admitRank its place
	// among the winners (-1: muted, refused or dropped). Written by snd_world.cpp's loop, read by s_distanceAdmit; 16 B
	float					dryPreDb;
	float					admitKey;
	int						admitRank;
	unsigned int			admitSerial;
	//puncho - DL5b r2 (AXDL5B-1): the law's tie order at that visit (SndRoomLaw_TieOrder of its emitter's admitBorn and
	// its place in the emitter), which the insertion and s_distanceAdmit read; 8 B
	unsigned long long		admitTie;
	//puncho - DL8b1 (DR-631, DR-632): the world's pass before its winners' updates, for a winner without a voice
	// (MX_SoundVoice.cpp's Reserve on this channel's kept life and its world's latch; snd_emitter.cpp). No member
	int						ReserveKept( idSoundVoice*& holder ) const;
	//puncho - DL8b2 (AXDL8B1-1): the channel's playback phase through pitch changes (snd_distance.h's sndDistancePhase_t):
	// set at StartSound, ticked every update by its emitter (virtual or not) and at H1, given to an energy-law voice's
	// start; unset after construction. 24 B
	//puncho - DL8b2 r2 (AXDL8B2-1): saved by the tagged records' third revision and set by every load (snd_world.cpp):
	// the saved phase at the load's time, or from an older record its age at the load's pitch (build 138: at unity)
	sndDistancePhase_t		phase;
	//puncho - PB5: the source half of the early reflections by place (s_acousticEarlyPlace): placeDb glides 0.5 dB an update
	// toward the target of its emitter's probe in the sound's room (idSoundReverb::SourcePlaceDb), snapping at a new voice,
	// a cut, the room's snap or a new room; placeRoom the room it is of (-1 none: the next snaps); placePrintDb the target
	// last printed (s_acousticRoomDebug). The voice carries SndRoomPlace_Extra( placeDb ) on its own send. 12 B
	float					placeDb;
	int						placeRoom;
	float					placePrintDb;
	float					echoPrintW;		//puncho - TE4: the echo weight last printed (s_acousticRoomDebug); 0 none
#endif

	// only allocated by the soundWorld block allocator
	idSoundChannel();
	~idSoundChannel();
};

// Maximum number of SoundChannels for a single SoundEmitter.
// This is probably excessive...
const int MAX_CHANNELS_PER_EMITTER = 16;

//puncho start - SB3-T (DR-210): moved unchanged from snd_world.cpp for the out-of-line L1 reader
/*
========================
idActiveChannel
========================
*/
class idActiveChannel
{
public:
	idActiveChannel() :
		channel( NULL ),
		sortKey( 0 ) {}
	idActiveChannel( idSoundChannel* channel_, int sortKey_ ) :
		channel( channel_ ),
		sortKey( sortKey_ ) {}

	idSoundChannel* 	channel;
	int					sortKey;
};
//puncho end

/*
===================================================================================

idSoundWorldLocal

===================================================================================
*/

class idSoundAcoustics;		//puncho - SB3: snd_acoustics.h
struct acousticRows_t;			//puncho - NPB: (A review) acoustic_shared.h's
class idSoundOcclusion;		//puncho - SA3-E (R-SA3-23): only a baked world owns one
#include "snd_reverb.h"			//puncho - SB4-L (D-48): idSoundReverb, the world's member reverb; after idSoundSmooth

class idSoundWorldLocal : public idSoundWorld
{
public:
	idSoundWorldLocal();
	virtual					~idSoundWorldLocal();

	//------------------------
	// Functions from idSoundWorld, implemented in SoundWorld.cpp
	//------------------------

	// Called at map start
	virtual void			ClearAllSoundEmitters();
	virtual bool CarryEmitter( idSoundEmitter* emitter, const char* shader );
	virtual idSoundEmitter* AdoptCarriedEmitter( const char* shader );
	virtual void TransitionArrival();
	virtual void TouchTransitionMedia();
	bool IsCarriedEmitter( const idSoundEmitter* emitter ) const;
	idSoundEmitterLocal* transitionEmitters[4];
	char transitionShaders[4][256];
	int transitionExpire[4];

	//puncho start - SB3 (R-SB3-1, R-SB3-21, R-SB3-30): the map's baked acoustics, in snd_acoustics.cpp. acoustics is
	// set only when every check of the load passed; NULL is today's sound. Nothing here is saved or sent.
	virtual void			LoadMapAcoustics( const char* mapName, unsigned int mapGeometryCRC, const idMapFile* mapFile );
	virtual void			FreeMapAcoustics();
	idSoundAcoustics*		ListenerPass( idSoundAcoustics* current );		// SB3-K: the gate of this update, or NULL
private:
	template< bool gated >
	ID_FORCE_INLINE void	UpdateBody( idSoundAcoustics* gate, bool logRows, bool mixRows );	//puncho - C3a-R: SB3-K's body, one per arm; recorder flag mirrors logRows
public:
	idSoundAcoustics*		acoustics;						// read by SB4's and SA3's gated lines
	idSoundAcoustics*		acousticsParked;				// live s_acoustics 0 parks the loaded bake here for ResumeAcoustics
	char					acousticsLine[128];				// the last console line of the load or free
	//puncho start - SB3-T: out-of-line tools keep their locals out of Update's inlined body (D-46)
	void					DrawAcoustics( int show );	//puncho - SB3-T (OP8-1): read the gate out of line
	void					ListAcoustics( const idCmdArgs& args ) const;
	const char*				AcousticsState() const;
	void					AcousticsLog_World( const idStaticList< idActiveChannel, MAX_HARDWARE_VOICES >& channels, int currentTime ) const;	//puncho - SB3-T (OP8-1)
	void					MixRecord_World( const idStaticList< idActiveChannel, MAX_HARDWARE_VOICES >& channels, int currentTime );	//puncho - C3a-R (R-C3a-10)
	//puncho end
	void					NotePlaceRelabel()
	{
		placeRelabels++;	//puncho - NPB: (DR-808 3) UpdateRoomArea made a trace-free place: the next refresh walks the emitters
	}
private:
	void					PublishAcoustics( idSoundAcoustics* it );
	idSoundAcoustics*		UnhookAcoustics();
	void					ParkAcoustics( idSoundAcoustics* it );
	void					ResumeAcoustics();
	static void				DeleteAcoustics( idSoundAcoustics* it );	// the one teardown of the object (L3-3)
	// SB3-W (W4-3): what a load in progress holds, reachable from the world so that an Error inside the load leaks
	// nothing up to step 9; NULL outside LoadMapAcoustics. ReleaseAcousticsLoad is their one release. The cover ends
	// at step 9's graph allocation: from there to the publish at step 13 the graph and the object are held by the
	// load's locals only, so nothing in that window may raise an Error, the hooks of steps 11 and 12 included (D-40)
	void					ReleaseAcousticsLoad();
	//puncho - NPB: (NP-DESIGN r2 B1) the sounds' traced places, nearest first, at most 64 place traces an update (snd_world.cpp)
	void					RefreshSoundPlaces();
	//puncho - NPB: (DR-808 3) the emitters' trace-free places made since the last refresh (UpdateRoomArea), and whether that refresh
	// left none waiting: with both none the next refresh has nothing to find and skips its walk over the emitters
	unsigned int			placeRelabels;
	bool					placeQueueEmpty;
	idFile*					acousticsLoadFile;				// the open .sndbake
	byte*					acousticsLoadBlock;				// the step 1 block until step 10 hands it to the object
	byte*					acousticsLoadScratch;			// step 8's buffer
	//puncho - NPB: (A review, AXNPA-C-1) the rows table read at step 7 until step 10 hands it to the object, and its serial
	acousticRows_t*			acousticsLoadRows;
	unsigned int			acousticsLoadRowsSerial;
public:
	//puncho end

	// stop all playing sounds
	virtual void			StopAllSounds();

	// get a new emitter that can play sounds in this world
	virtual idSoundEmitter* AllocSoundEmitter();

	// for load games
	virtual idSoundEmitter* EmitterForIndex( int index );

	// query data from all emitters in the world
	virtual float			CurrentShakeAmplitude();

	// where is the camera
	virtual void			PlaceListener( const idVec3& origin, const idMat3& axis, const int listenerId );
	virtual void			ListenerCut( int reasons );		//puncho - R-E6-6

	// fade all sounds in the world with a given shader soundClass
	// to is in Db, over is in seconds
	virtual void			FadeSoundClasses( const int soundClass, const float to, const float over );

	// menu sounds
	virtual int				PlayShaderDirectly( const char* name, int channel = -1 );

	virtual void			Skip( int time );

	virtual void			Pause();
	virtual void			UnPause();
	virtual bool			IsPaused()
	{
		return isPaused;
	}

	virtual int				GetSoundTime();

	// SaveGame Support
	virtual void			WriteToSaveGame( idFile* savefile );
	virtual void			ReadFromSaveGame( idFile* savefile );
#if defined( USE_SOUND_MIXER )
	//puncho - DL3r (R-DL-5): both codecs by the save's raw wire (BuildVersion.h); the calls above are the untagged ones
	//puncho - DLvt (AXDLEB-21, DR-586): renamed Wire to match the base's last virtuals
	virtual void			WriteToSaveGameWire( idFile* savefile, const int saveWire );
	virtual void			ReadFromSaveGameWire( idFile* savefile, const int saveWire );
#endif

	virtual void			SetSlowmoSpeed( float speed );
	virtual void			SetEnviroSuit( bool active );

	//=======================================

	//------------------------
	// Random stuff that's not exposed outside the sound system
	//------------------------
	void			Update();
	void			OnReloadSound( const idDecl* decl );

	idSoundChannel* 	AllocSoundChannel();
	void				FreeSoundChannel( idSoundChannel* );

public:
	// even though all these variables are public, nobody outside the sound system includes SoundWorld_local.h
	// so this is equivalent to making it private and friending all the other classes in the sound system

	idSoundFade			volumeFade;						// master volume knob for the entire world
	idSoundFade			soundClassFade[SOUND_MAX_CLASSES];

	idRenderWorld* 		renderWorld;	// for debug visualization and light amplitude sampling

	float				currentCushionDB;	// channels at or below this level will be faded to 0
	float				shakeAmp;			// last calculated shake amplitude

	listener_t			listener;
	idList<idSoundEmitterLocal*, TAG_AUDIO>	emitters;

	idSoundEmitter* 	localSound;			// for PlayShaderDirectly()

	idBlockAlloc<idSoundEmitterLocal, 16>	emitterAllocator;
	idBlockAlloc<idSoundChannel, 16>		channelAllocator;

	idSoundFade				pauseFade;
	int						pausedTime;
	int						accumulatedPauseTime;
	bool					isPaused;

	float					slowmoSpeed;
	bool					enviroSuitActive;

	//puncho - R-E6-5, R-E6-6: the listener cut. ListenerCut ORs into cutPending (into cutHeld while cutOnNextPlace
	// is set, so a respawn raised inside a load lands in the load's own cut); the top of Update moves cutPending into
	// listenerCut / listenerCutReasons for exactly one update. Nothing here is saved or sent.
	// R-E6-19: a listener in a wall keeps its last valid area for a moment instead of silencing every emitter.
	// Ints, then the bools together, so no padding gap opens between them.
	int						listenerCutReasons;
	int						cutPending;
	int						cutHeld;
	int						lastValidListenerArea;	// -1 = none since the last clear, restore or cut
	int						areaHeldTime;			// GetSoundTime() when the hold began
	bool					listenerCut;
	bool					cutOnNextPlace;
	bool					lastListenerPosValid;
	bool					listenerAreaHeld;		// listener.area is lastValidListenerArea, not PointInArea's -1
	idVec3					lastListenerPos;		// units, for R-E6-8's distance net
	idSoundFade				areaFade;				// to DB_SILENCE after s_smoothAreaHoldMs held, back to 0 in an area

	//puncho - R-E6-3, R-E6-14, R-E6-38: filled once at the top of Update for every channel's steps: the measured time,
	// the three parameter sets and their alphas, and whether this update's steps snap (a cut, s_smooth 0). R-E6-24: the
	// s_smoothLog file for this update's rows. Nothing here is saved or sent.
	uint64					smoothLastUpdateUs;		// Sys_Microseconds() of the last update; 0 = none yet
	idFile* 				smoothLog;				// NULL while s_smoothLog is empty
	soundSmoothParms_t		gainParms;				// excessDB (R-E6-9)
	soundSmoothParms_t		panParms;				// panOffset (R-E6-11)
	soundSmoothParms_t		filterParms;			// occlusion (R-E6-12)
	float					updateDtMs;				// ms since the last update, [0, s_smoothMaxDtMs]; 0 on the first
	float					gainAlpha;
	float					panAlpha;
	float					filterAlpha;
	float					cutRampLeftMs;			// R-E6-38: ms left of the cut ramp; 0 while s_smoothCutRampMs is 0
	bool					smoothSnap;				// listenerCut (unless ramped) or s_smooth 0
	bool					smoothStepsSkipped;		// V3S-1: the last update ran no emitter's gain step (area -1, muted, not playing)

	idSoundOcclusion*		occlusion;				//puncho - SA3-E (C-SB89d): NULL without a bake; nothing saved

	//puncho - SB4-L (R-SB4-1, D-48): the reverb of this world, whose hooks LoadMapAcoustics and FreeMapAcoustics call and
	// whose Update is W1's one line. Public: SB3-T's log reads it from the sound system. Last, so no member before it
	// moves; zeroed by Init in the constructor (C-SB6m). Nothing here is saved or sent
	idSoundReverb			reverb;
#if defined( USE_SOUND_MIXER )
	//puncho - R3b2 round 3 (AXR3b2S-9): the map's reach from the listener, read once a room serial and epoch by the
	// first emitter that looks its area up (UpdateRoomArea); after reverb, so nothing before it moves; nothing saved
	float					roomMapReach = 0.0f;
	unsigned int			roomMapReachSerial = 0;
	unsigned int			roomMapReachEpoch = 0;
	//puncho - DL4a (R-DL-6): s_distanceLaw as the top of the update latched it, before its gather (SND_DISTANCE_MODE_*),
	// and its serial, advanced on each change of the latched endpoint; DL7 tags the voices' commands with the pair
	int						distanceLaw = SND_DISTANCE_MODE_STOCK;
	unsigned int			distanceLawSerial = 0;
	void					LatchDistanceLaw();
	//puncho - DL4b (R-DL-7): the unbaked walks' budget and counts of this update, and the epoch a listener cut renews
	sndWalkWorld_t			walks = {};
	unsigned int			walkEpoch = 0;
	//puncho - DL5b (R-DL-10): one an update's admission, stamped on each channel it visits (s_distanceAdmit's); 0 none
	unsigned int			admitSerial = 0;
	//puncho - DL5b r2 (AXDL5B-1): the emitters this world has allocated, the last one's admitBorn; never reset
	unsigned long long		emitterBorn = 0;
	//puncho - DL8b1 (DR-631, DR-632): UpdateBody's pass before its winners' updates (snd_world.cpp); true when it reserved
	bool					ReserveKept( const idStaticList< idActiveChannel, MAX_HARDWARE_VOICES >& winners );
	//puncho - DL8b1 (AXDL4R2-2): the walkers this update's first pass deferred (WalkRoute) and the second pass, after
	// UpdateBody, that gives them the edges the first left idle (snd_distance_walk.h's SndWalk_Second)
	idList< idSoundEmitterLocal*, TAG_AUDIO >	walkDeferred;
	void					WalkIdle();
#endif

public:
	struct soundPortalTrace_t
	{
		int		portalArea;
		const soundPortalTrace_t* prevStack;
	};

	void			ResolveOrigin( const int stackDepth, const soundPortalTrace_t* prevStack, const int soundArea, const float dist, const idVec3& soundOrigin, idSoundEmitterLocal* def );
};


//puncho - R-E6-20: the offsets an emitter whose origin is in no area retries, in order: distance outer (8, 16, 32 units),
// then +z, -z, +x, -x, +y, -y; the first one in an area wins. Defined in snd_emitter.cpp; holds no state.
const int SOUND_SOLID_RETRIES = 18;
extern const idVec3 soundSolidRetryOffsets[ SOUND_SOLID_RETRIES ];

//puncho - R-E6-24: closes the s_smoothLog file if one is open; safe with none. idSoundSystemLocal::Shutdown calls it.
// In snd_world.cpp
void SmoothLog_Close();
void SmoothLog_WriteFailed();	// the log stops on a failed row: a console line, s_smoothLog cleared, the file closed

#if defined( USE_SOUND_MIXER )
//puncho start - NPB: (DR-808 3) the sound update's parts, main thread: clock ticks (Sys_GetClockTicks) summed over s_mixerTiming's
// run, reset and printed with it, at either switch, so a walk at 0 and one at 1 split the update the same way. A few clock reads an
// update; the counts say what the place work did
enum sndPlaceCostPart_t
{
	SND_COST_BODY,			// the world's update body, whole
	SND_COST_REVERB,		// within it: the reverb's update (his place and the rooms' weights within that)
	SND_COST_LISTENER,		// within that: his place (the label, the plane, their traces)
	SND_COST_WEIGHTS,		// within that: the room flood's reach, the rooms' weights and the echo room
	SND_COST_BEGIN,			// within the body: the occlusion's frame begin
	SND_COST_REFRESH,		// within the body: the sounds' traced places and their queue
	SND_COST_RELABEL,		// within the body's emitter loop: the sounds' trace-free places made again
	SND_COST_TICK,			// the hardware's room tick, whole
	SND_COST_PREPARE,		// within it: the room preparation
	SND_COST_FLOOD,			// within that: the room flood
	SND_COST_ROOMS,			// within that: each listed room's route and track
	SND_COST_PUBLISH,		// the hardware's publication
	//puncho - NPC: (C's cost) the dry's resolve per sound, either switch (ResolveEmitter or ResolveWays), and within it the walls' rays
	// (ResolveWalls), CR3's route legs (RouteLegs, RouteLegsRoom), the straight legs, and the channels' picks (ResolveChannelRoutes)
	SND_COST_RESOLVE,
	SND_COST_WALLS,
	SND_COST_LEGS,
	SND_COST_STRAIGHT,
	SND_COST_PICK,
	SND_COST_PARTS
};
enum sndPlaceCountPart_t
{
	SND_COUNT_NEW,			// relabels of an emitter with no place yet (stamp 0: a new emitter)
	SND_COUNT_STAMP,		// relabels at a new stamp (a cut, a load, a flip, the statics placed)
	SND_COUNT_EPOCH,		// relabels at a new room epoch
	SND_COUNT_MOVED,		// relabels after the origin moved 16 units
	SND_COUNT_VOICED,		// sounds traced with a voice playing
	SND_COUNT_SILENT,		// sounds traced with none
	SND_COUNT_ROOMS,		// rooms a preparation tracked (listed and FED-only), summed
	SND_COUNT_PARTS
};
struct sndPlaceCost_t
{
	double			ticks[SND_COST_PARTS];
	unsigned int	calls[SND_COST_PARTS];
	unsigned int	counts[SND_COUNT_PARTS];
};
extern sndPlaceCost_t sndPlaceCost;
ID_INLINE void SndCost_Add( const int part, const double startTicks )
{
	sndPlaceCost.ticks[part] += Sys_GetClockTicks() - startTicks;
	sndPlaceCost.calls[part]++;
}
//puncho - NPC: (C's cost) a part timed from here to the scope's end (a function with several returns)
struct sndCostScope_t
{
	int		part;
	double	start;
	explicit sndCostScope_t( const int p ) : part( p ), start( Sys_GetClockTicks() ) {}
	~sndCostScope_t()
	{
		SndCost_Add( part, start );
	}
};
//puncho end
#endif

#if defined( USE_SOUND_MIXER )
//puncho start - CR3 r1 (AXCR-P-1, AX-CR-PERF 3): a route leg's last result, which it plays while the leg trace budget
// (s_occlusionRouteWallTraces) defers it (snd_occlusion.cpp's RouteLeg). 16 B
struct sndRouteLeg_t
{
	float					mean[2];		// WallLeg's two-band mean; 0 when it fitted none
	uint32					update;			// the leg update when it was traced or the memo answered it; 0 none
	//puncho - CR3 r3 (AXCR-P-10 = AXCR-O-11, DR-779): traces a byte (was 16 bits: a leg traces at most 74, held to 255), and
	// round 2's byte pad (its leg update's low 8 bits, which aliased every 256 updates) the 16-bit seen word in the room it
	// left: no growth, the alias every 65,536 updates (18.2 min at 60 Hz)
	uint8					traces;			// its point traces when last traced (at most 255): the budget's estimate of a moved leg
	uint8					fitted;			// WallLeg's result
	uint16					seen;			// the seen clock at its last lookup (a hit, a trace or a deferral), its low 16 bits (//puncho - CR3 r4: was the leg update)
};
static_assert( sizeof( sndRouteLeg_t ) == 16, "CR3 r3: the leg carry keeps its 16 B" );	//puncho - CR3 r3
// one route of an emitter, by its exit and root edges (the sound's and the listener's portals): its first leg and its last
// leg (a one-hop route's last leg ends at this emitter's own slid point). A leg holds a result only from the occlusion's
// legValidFrom on, so a zeroed entry holds none. 40 B
struct sndRouteLegCarry_t
{
	int						exitEdge;
	int						rootEdge;
	sndRouteLeg_t			leg[2];			// first, last
};
//puncho end
#endif

/*
================================================
idSoundEmitterLocal
================================================
*/
class idSoundEmitterLocal : public idSoundEmitter
{
public:
	virtual void	Free( bool immediate );

	virtual void	Reset();

	virtual void	UpdateEmitter( const idVec3& origin, int listenerId, const soundShaderParms_t* parms );

	virtual int		StartSound( const idSoundShader* shader, const s_channelType channel, float diversity = 0, int shaderFlags = 0, bool allowSlow = true );

	virtual void	ModifySound( const s_channelType channel, const soundShaderParms_t* parms );
	virtual void	StopSound( const s_channelType channel );

	virtual void	FadeSound( const s_channelType channel, float to, float over );

	virtual bool	CurrentlyPlaying( const s_channelType channel = SCHANNEL_ANY ) const;

	virtual	float	CurrentAmplitude();

	virtual	int		Index() const;

	//----------------------------------------------

	void			Init( int i, idSoundWorldLocal* sw );

	// Returns true if the emitter should be freed.
	bool			CheckForCompletion( int currentTime );

	void			OverrideParms( const soundShaderParms_t* base, const soundShaderParms_t* over, soundShaderParms_t* out );

	void			Update( int currentTime );
	//puncho - SB3-K (R-SB3-22, R-SB3-24): Update calls the body below < false >, today's code; UpdateGated calls it
	// < true >. The world body calls one of the two by its own arm. Defined in snd_emitter.cpp
	void			UpdateGated( int currentTime );
private:
	template< bool gated >
	ID_FORCE_INLINE void	UpdateBody( int currentTime );
public:
	void			OnReloadSound( const idDecl* decl );

	//----------------------------------------------

	idSoundWorldLocal* 		soundWorld;						// the world that holds this emitter

	int			index;							// in world emitter list
	bool		canFree;						// if true, this emitter can be canFree (once channels.Num() == 0)

	// a single soundEmitter can have many channels playing from the same point
	idStaticList<idSoundChannel*, MAX_CHANNELS_PER_EMITTER> channels;

	//----- set by UpdateEmitter -----
	idVec3				origin;
	soundShaderParms_t	parms;
	int					emitterId;						// sounds will be full volume when emitterId == listenerId

	//----- set by Update -----
	int			lastValidPortalArea;
	float		directDistance;
	float		spatializedDistance;
	idVec3		spatializedOrigin;

	//puncho - R-E6-20: every retry around origin missed; plays as today until origin moves more than 1 unit from solidOrigin
	bool		inSolid;
	bool		noPath;		//puncho - R-E6-11 (V3R-4): this update's portal walk found no way to the listener; in inSolid's padding
	idVec3		solidOrigin;

	//puncho - SA3-E (R-SA3-19): E1 targets only, no smoothing or saved state; C-SB89b, 8 B of members,
	// 16 B per emitter allocated because the block allocator rounds to 16-byte slots (DR-195).
	float		portalLossDb;
	float		portalOcclusion;

#if defined( USE_SOUND_MIXER )
	//puncho start - R3b2 (R-R3-35): the room sources' physical area, apart from the dry area block above (soundInArea,
	// lastValidPortalArea, inSolid, solidOrigin). Made at roomAreaOrigin in roomEpoch, a failure (-1) too; cleared by
	// any origin change, an epoch change and listener-owned use. roomEmitterId is taken once an epoch, the same one
	// (round 2, AXR3b2S-9: one epoch, this update's state a local of the body). 32 B
	void			UpdateRoomArea( sndRoomEmitterUpdate_t& room, bool lookup );	// the arm, the id, the area
	idVec3			roomAreaOrigin;
	int				roomArea;
	unsigned int	roomEpoch;
	bool			roomAreaKnown;
	int				roomPlace;		//puncho - PB2b (D6): RoomOfPoint( roomArea, roomAreaOrigin ), made with each lookup; -1 none (40 B now)
	int				roomPlaceProbe;	//puncho - PB5: the probe that rule found (ProbeOfPoint), made with roomPlace; -1 none
	uint64			roomEmitterId;
	//puncho - NPB: (NP-DESIGN r2 B1) under s_acousticPlace roomPlace is PlaceOfPoint's: made at placeOrigin in the reverb's place
	// stamp and room epoch, kept while the origin moves under 16 units; placeTraced once the world's refresh (nearest first,
	// 64 traces an update) gave it its traced label, until then the trace-free one (the nearest probe, then the planes)
	idVec3			placeOrigin;
	unsigned int	placeStamp;		// 0 none
	unsigned int	placeEpoch;
	bool			placeTraced;
	//puncho end
	void			ApplyDistanceSpeaker( const sndDistanceEdit_t& edit );	//puncho - DL2 (R-DL-4): parms, then its channels
	//puncho - DL4a (R-DL-6): each local channel's range; the largest. DL4 r2 (AXDL4-1): summed, a baked map's routes add
	float			RouteRanges( int currentTime, bool summed );
	//puncho - DL4a (R-DL-6): this update's one route to every channel. DL4 r2 (AXDL4-3, AXDL4-10): key, its identity
	void			ShareRoute( bool withLoss, int key );
	void			WalkRoute( int soundInArea, float rangeM );	//puncho - DL4b (R-DL-7): the unbaked route under the law
	sndWalk_t		walk;							//puncho - DL4b (R-DL-7): its resumable walk; Init clears it
	//puncho - DL5a r2 (AXDL5A-3): the area this update's dry resolved from (the area block's soundInArea: -1 none found,
	// SND_ROOMLAW_AREA_STRAIGHT when the block did not run), set before any channel's estimate reads it
	int				roomDryArea;
	//puncho - DL5b r2 (AXDL5B-1): the world's count of emitter allocations at this one's (AllocSoundEmitter; 0 before it),
	// kept across Reset: the law's order of equal keys, newest first (SndRoomLaw_TieOrder)
	unsigned long long	admitBorn;
	//puncho - DL8b1 (AXDL4R2-2): the walk's second pass in its world's update, after every emitter's (snd_emitter.cpp)
	void			WalkAgain();
	//puncho - CR3 r1 (AXCR-P-1): the route legs' carries, one a route kept (at most 3 an update; a route of new edges takes
	// the entry no route of this update holds whose legs are the oldest). Init clears them. 120 B
	sndRouteLegCarry_t	legCarry[3];
	//puncho start - NPC: (NP-DESIGN r2 C2.2, C6) the straight way's leg, listener to sound: its carry (a sound in P seeds it with its
	// centre ray's part), the leg update it last asked for one (0 none) and the one the plan granted it a trace in, its squared
	// distance then (the plan's tie) and whether its room had a weight (the plan's first). Reset clears them. 32 B
	sndRouteLeg_t		straightCarry;
	uint32				straightAsked;
	uint32				straightGranted;
	float				straightDistSqr;
	uint8				straightFirst;
	uint8				straightKind;
	uint16				straightPad;
	//puncho - NPC: (C6) the leg update its asks began in (a wait counts from it or its carry's trace, the later) and the last one its
	// straight way stood in (kept past a fallen reach while it stood the update before). 8 B
	uint32				straightSince;
	uint32				straightHeld;
	// Per-emitter same-area ResolveWalls cache (avoids re-tracing stationary same-area emitters every update).
	const void*			wallCacheOcc;
	idVec3				wallCacheL;
	idVec3				wallCacheS;
	uint32				wallCacheStamp;
	uint32				wallCacheShutSerial;
	float				wallCacheMean[2];
	float				wallCacheCentreMean[2];
	uint16				wallCacheCentreTraces;
	uint8				wallCacheFlags;		// bit 0: valid, bit 1: fitted, bit 2: blocked, bit 3: centreFitted
	uint8				wallCachePad;
	//puncho end
#endif

	// sound emitters are only allocated by the soundWorld block allocator
	idSoundEmitterLocal();
	virtual			~idSoundEmitterLocal();
};


/*
===================================================================================

idSoundSystemLocal

===================================================================================
*/
class idSoundSystemLocal : public idSoundSystem
{
public:
	// all non-hardware initialization
	virtual void			Init();

	// shutdown routine
	virtual	void			Shutdown();

	virtual idSoundWorld* 	AllocSoundWorld( idRenderWorld* rw );
	virtual void			FreeSoundWorld( idSoundWorld* sw );

	// specifying NULL will cause silence to be played
	virtual void			SetPlayingSoundWorld( idSoundWorld* soundWorld );

	// some tools, like the sound dialog, may be used in both the game and the editor
	// This can return NULL, so check!
	virtual idSoundWorld* 	GetPlayingSoundWorld();

	// sends the current playing sound world information to the sound hardware
	virtual void			Render();

	// Mutes the SSG_MUSIC group
	virtual void			MuteBackgroundMusic( bool mute )
	{
		musicMuted = mute;
	}

	// sets the final output volume to 0
	// This should only be used when the app is deactivated
	// Since otherwise there will be problems with different subsystems muting and unmuting at different times
	virtual void			SetMute( bool mute )
	{
		muted = mute;
	}
	virtual bool			IsMuted()
	{
		return muted;
	}

	virtual void			OnReloadSound( const idDecl* sound );

	virtual void			StopAllSounds();

	virtual void			InitStreamBuffers();
	virtual void			FreeStreamBuffers();

	virtual void* 			GetIXAudio2() const; // FIXME: stupid name; get rid of this? not sure if it's really needed..

	// RB begin
	virtual void*			GetOpenALDevice() const;
	// RB end

	// for the sound level meter window
	virtual cinData_t		ImageForTime( const int milliseconds, const bool waveform );

	// Free all sounds loaded during the last map load
	virtual	void			BeginLevelLoad();

	// We might want to defer the loading of new sounds to this point
	virtual	void			EndLevelLoad();
	virtual void PurgeUnusedLevelCache();

	// prints memory info
	virtual void			PrintMemInfo( MemInfo_t* mi );
	virtual int64			GetSampleBytes( int& count ) const;

	//-------------------------

	// Before a sound is reloaded, any active voices using it must
	// be stopped.  Returns true if any were playing, and should be
	// restarted after the sound is reloaded.
	void					StopVoicesWithSample( const idSoundSample* const sample );

	void					Restart();
	void					SetNeedsRestart()
	{
		needsRestart = true;
	}

	int						SoundTime() const;

	// may return NULL if there are no more voices left
	idSoundVoice* 			AllocateVoice( const idSoundSample* leadinSample, const idSoundSample* loopingSample );
	void					FreeVoice( idSoundVoice* );

	idSoundSample* 			LoadSample( const char* name );
	virtual bool			IsSampleResident( const char* name ) const;

	virtual void			Preload( idPreloadManifest& preload );

	struct bufferContext_t
	{
		bufferContext_t() :
			voice( NULL ),
			sample( NULL ),
			bufferNumber( 0 )
		{ }

#if defined( USE_SOUND_MIXER )
		idSoundVoice_Mixer*	voice; //puncho - C3e-C
		idSoundSample_Mixer*	sample;
#elif defined(USE_OPENAL)
		idSoundVoice_OpenAL* 	voice;
		idSoundSample_OpenAL*	sample;
#elif defined(_MSC_VER) // XAudio backend
		// DG: because the inheritance is kinda strange (idSoundVoice is derived
		// from idSoundVoice_XAudio2), casting the latter to the former isn't possible
		// so we need this ugly #ifdef ..
		idSoundVoice_XAudio2* 	voice;
		idSoundSample_XAudio2* sample;
#else // not _MSC_VER
		// from stub or something..
		idSoundVoice* 	voice;
		idSoundSample* sample;
#endif // _MSC_VER ; DG end

		int bufferNumber;
	};

	// Get a stream buffer from the free pool, returns NULL if none are available
	bufferContext_t* 			ObtainStreamBufferContext();
	void						ReleaseStreamBufferContext( bufferContext_t* p );

	idSysMutex					streamBufferMutex;
	idStaticList< bufferContext_t*, MAX_SOUND_BUFFERS > freeStreamBufferContexts;
	idStaticList< bufferContext_t*, MAX_SOUND_BUFFERS > activeStreamBufferContexts;
	idStaticList< bufferContext_t, MAX_SOUND_BUFFERS > bufferContexts;

	idSoundWorldLocal* 			currentSoundWorld;
	//puncho start - SB3 (D-8): the acoustics log. acousticsGameWorld is the world LoadMapAcoustics was last called on
	// (cleared in that world's destructor); acousticsLog and acousticsLogWorld are SB3-T's and NULL while the log is off
	idFile*						acousticsLog;
	idSoundWorldLocal*			acousticsGameWorld;
	idSoundWorldLocal*			acousticsLogWorld;
	//puncho end
	idStaticList<idSoundWorldLocal*, 32>	soundWorlds;

	idList<idSoundSample*, TAG_AUDIO>		samples;
	idHashIndex					sampleHash;
	idSoundSample*				defaultSample = NULL;	//puncho - DR-175: read once at Init, so a voice's swap to the noise never reads a file

	idSoundHardware				hardware;

	idRandom2					random;

	int							soundTime;
	bool						muted;
	bool						musicMuted;
	bool						needsRestart;

	bool						insideLevelLoad;
	bool						levelSeen = false;	//puncho - R-E6-23 (DR-150): true after the first EndLevelLoad following engine startup
	idFile*						mixRecordFile = NULL;	//puncho - C3a-R: allocated only while recording
#if defined( USE_SOUND_MIXER )
	//puncho start - DL2 (R-DL-3, R-DL-4): the distance law's editor interface (sound.h) and DL's runtime definition
	// rows, empty at start: one raw per canonical shader name, 0 absent (a cleared row stays, absent). Every ParseShader
	// moves distanceParseSerial; Render resolves every channel again before the world's update when it moved
	virtual bool			QueryDistance( const sndDistanceQuery_t& in, sndDistanceResult_t& out ) const;
	virtual const sndEnergyPreset_t* GetEnergyPresets( int& count ) const;
	virtual bool			RefreshDistance( const sndDistanceEdit_t* edits, int count );
	float					DistanceRowM( const char* name ) const;
	void					ResolveDistanceChannels();		// every channel of every registered world, rows copied again
	idSoundEmitterLocal*	FindDistanceEmitter( const idSoundWorld* world, const idSoundEmitter* emitter ) const;
	idSoundChannel*			FindDistanceChannel( const idSoundEmitterLocal* emitter, uint64 channelId, int ordinal ) const;
	//puncho - DL2 r2 (AXDL12-2): an emitter or world being torn down that s_distanceCheck holds; it lets go of it first
	void					ForgetDistanceCheck( const idSoundEmitterLocal* emitter, const idSoundWorldLocal* world );
	struct distanceRow_t
	{
		idStr				name;
		float				metres;
	};
	idList< distanceRow_t, TAG_AUDIO >	distanceRows;
	idHashIndex				distanceRowHash;
	int						distanceParseSerial = 0;
	int						distanceFlushSerial = 0;
	//puncho end
#endif

	//-------------------------

	idSoundSystemLocal() :
		currentSoundWorld( NULL ),
		acousticsLog( NULL ),			//puncho - SB3 (D-8)
		acousticsGameWorld( NULL ),
		acousticsLogWorld( NULL ),
		soundTime( 0 ),
		muted( false ),
		musicMuted( false ),
		needsRestart( false )
	{}
};

extern	idSoundSystemLocal	soundSystemLocal;

//puncho - C3a-R (R-C3a-1, R-C3a-11 to R-C3a-13): main-thread recorder entry points
extern idCVar s_mixRecord;
void MixRecord_Frame();
void MixRecord_Levels( const float* rms, const float* peak, int channels );
void MixRecord_Close();
#if defined( USE_SOUND_MIXER )
bool MixRecord_DistanceLaw( int law );	//puncho - DL4a (R-DL-13): false (closed or refused) under the energy law
//puncho - DL4 r3 (AXDL4R-8): the recorder's open and close forget the mixer's meter watermark (MX_SoundHardware.cpp), so
// a recording's L rows take a status of its own publications only
void Mixer_ResetRecordMeter();
#endif

#endif /* !__SND_LOCAL_H__ */
