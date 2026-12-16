/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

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

#ifndef __SOUND__
#define __SOUND__

/*
===============================================================================

	SOUND SHADER DECL

===============================================================================
*/

// unfortunately, our minDistance / maxDistance is specified in meters, and
// we have far too many of them to change at this time.
const float DOOM_TO_METERS = 0.0254f;					// doom to meters
const float METERS_TO_DOOM = ( 1.0f / DOOM_TO_METERS );	// meters to doom

const float DB_SILENCE = -60.0f;

class idSoundSample;

// sound shader flags
static const int	SSF_PRIVATE_SOUND =		BIT( 0 );	// only plays for the current listenerId
static const int	SSF_ANTI_PRIVATE_SOUND = BIT( 1 );	// plays for everyone but the current listenerId
static const int	SSF_NO_OCCLUSION =		BIT( 2 );	// don't flow through portals, only use straight line
static const int	SSF_GLOBAL =			BIT( 3 );	// play full volume to all speakers and all listeners
static const int	SSF_OMNIDIRECTIONAL =	BIT( 4 );	// fall off with distance, but play same volume in all speakers
static const int	SSF_LOOPING =			BIT( 5 );	// repeat the sound continuously
static const int	SSF_PLAY_ONCE =			BIT( 6 );	// never restart if already playing on any channel of a given emitter
static const int	SSF_UNCLAMPED =			BIT( 7 );	// don't clamp calculated volumes at 1.0
static const int	SSF_NO_FLICKER =		BIT( 8 );	// always return 1.0 for volume queries
static const int	SSF_NO_DUPS =			BIT( 9 );	// try not to play the same sound twice in a row
static const int	SSF_VO =				BIT( 10 ); // VO - direct a portion of the sound through the center channel (set automatically on shaders that contain files that start with "sound/vo/")
static const int	SSF_MUSIC =				BIT( 11 ); // Music - Muted when the player is playing his own music

// these options can be overriden from sound shader defaults on a per-emitter and per-channel basis
typedef struct
{
	float					minDistance;
	float					maxDistance;
	float					volume;					// in dB.  Negative values get quieter
	float					shakes;
	int						soundShaderFlags;		// SSF_* bit flags
	int						soundClass;				// for global fading of sounds
#if defined( USE_SOUND_MIXER )
	//puncho - DL2 (R-DL-4): the raw reach in metres, 0 absent: a shader's own, a speaker's (s_energy) or a channel's.
	// Never an effective value; a zero in a partial ModifySound leaves the channel's raw as it was
	float					energy;
#endif
} soundShaderParms_t;

// sound classes are used to fade most sounds down inside cinematics, leaving dialog
// flagged with a non-zero class full volume
const int		SOUND_MAX_CLASSES		= 4;

// it is somewhat tempting to make this a virtual class to hide the private
// details here, but that doesn't fit easily with the decl manager at the moment.
class idSoundShader : public idDecl
{
public:
	virtual void TouchMedia();
	idSoundShader();
	virtual					~idSoundShader();

	virtual size_t			Size() const;
	virtual bool			SetDefaultText();
	virtual const char* 	DefaultDefinition() const;
	virtual bool			Parse( const char* text, const int textLength, bool allowBinaryVersion );
	virtual void			FreeData();
	virtual void			List() const;

	// so the editor can draw correct default sound spheres
	// this is currently defined as meters, which sucks, IMHO.
	virtual float			GetMinDistance() const;		// FIXME: replace this with a GetSoundShaderParms()
	virtual float			GetMaxDistance() const;

	// returns NULL if an AltSound isn't defined in the shader.
	// we use this for pairing a specific broken light sound with a normal light sound
	virtual const idSoundShader* GetAltSound() const;

	virtual bool			HasDefaultSound() const;

	virtual const soundShaderParms_t* GetParms() const;
	virtual int				GetNumSounds() const;
	virtual const char* 	GetSound( int index ) const;

private:
	friend class idSoundWorldLocal;
	friend class idSoundEmitterLocal;
	friend class idSoundChannel;

	// options from sound shader text
	soundShaderParms_t		parms;			// can be overriden on a per-channel basis

	int						speakerMask;
	const idSoundShader* 	altSound;

	bool					leadin;			// true if this sound has a leadin
	float					leadinVolume;	// allows light breaking leadin sounds to be much louder than the broken loop

	idList<idSoundSample*, TAG_AUDIO>	entries;

private:
	void					Init();
	bool					ParseShader( idLexer& src );
};

/*
===============================================================================

	SOUND EMITTER

===============================================================================
*/

// sound channels
static const int SCHANNEL_ANY = 0;	// used in queries and commands to effect every channel at once, in
// startSound to have it not override any other channel
static const int SCHANNEL_ONE = 1;	// any following integer can be used as a channel number
typedef int s_channelType;	// the game uses its own series of enums, and we don't want to require casts


class idSoundEmitter
{
public:
	virtual					~idSoundEmitter() {}

	// a non-immediate free will let all currently playing sounds complete
	// soundEmitters are not actually deleted, they are just marked as
	// reusable by the soundWorld
	virtual void			Free( bool immediate ) = 0;

	// the parms specified will be the default overrides for all sounds started on this emitter.
	// NULL is acceptable for parms
	virtual void			UpdateEmitter( const idVec3& origin, int listenerId, const soundShaderParms_t* parms ) = 0;

	// returns the length of the started sound in msec
	virtual int				StartSound( const idSoundShader* shader, const s_channelType channel, float diversity = 0, int shaderFlags = 0, bool allowSlow = true ) = 0;

	// pass SCHANNEL_ANY to effect all channels
	virtual void			ModifySound( const s_channelType channel, const soundShaderParms_t* parms ) = 0;
	virtual void			StopSound( const s_channelType channel ) = 0;
	// to is in Db, over is in seconds
	virtual void			FadeSound( const s_channelType channel, float to, float over ) = 0;

	// returns true if there are any sounds playing from this emitter.  There is some conservative
	// slop at the end to remove inconsistent race conditions with the sound thread updates.
	// FIXME: network game: on a dedicated server, this will always be false
	virtual bool			CurrentlyPlaying( const s_channelType channel = SCHANNEL_ANY ) const = 0;

	// returns a 0.0 to 1.0 value based on the current sound amplitude, allowing
	// graphic effects to be modified in time with the audio.
	// just samples the raw wav file, it doesn't account for volume overrides in the
	virtual	float			CurrentAmplitude() = 0;

	// for save games.  Index will always be > 0
	virtual	int				Index() const = 0;
};

/*
===============================================================================

	SOUND WORLD

There can be multiple independent sound worlds, just as there can be multiple
independent render worlds.  The prime example is the editor sound preview
option existing simultaniously with a live game.
===============================================================================
*/

//puncho - R-E6-5: why the listener jumped; ORed together, reported for exactly one world update
enum listenerCutReason_t { LCUT_TELEPORT = BIT( 0 ), LCUT_RESPAWN = BIT( 1 ), LCUT_CAMERA = BIT( 2 ),
						   LCUT_LOAD = BIT( 3 ), LCUT_DISTANCE = BIT( 4 )
						 };

class idSoundWorld
{
public:
	virtual					~idSoundWorld() {}

	// call at each map start
	virtual void			ClearAllSoundEmitters() = 0;
	//puncho - SB3 (R-SB3-1): the map's baked acoustics. Load: once per map load, before the collision map; mapFile is
	// read during the call only. Free: at map shutdown; the world's destructor frees on its own path
	virtual void			LoadMapAcoustics( const char* mapName, unsigned int mapGeometryCRC, const idMapFile* mapFile ) = 0;
	virtual void			FreeMapAcoustics() = 0;
	virtual bool CarryEmitter( idSoundEmitter* emitter, const char* shader ) { return false; }
	virtual idSoundEmitter* AdoptCarriedEmitter( const char* shader ) { return NULL; }
	virtual void TransitionArrival() {}
	virtual void TouchTransitionMedia() {}
	virtual void			StopAllSounds() = 0;

	// get a new emitter that can play sounds in this world
	virtual idSoundEmitter* AllocSoundEmitter() = 0;

	// for load games, index 0 will return NULL
	virtual idSoundEmitter* EmitterForIndex( int index ) = 0;

	// query sound samples from all emitters reaching a given listener
	virtual float			CurrentShakeAmplitude() = 0;

	// where is the camera/microphone
	// listenerId allows listener-private and antiPrivate sounds to be filtered
	virtual void			PlaceListener( const idVec3& origin, const idMat3& axis, const int listenerId ) = 0;
	//puncho - R-E6-5: the game says the listener jumped (listenerCutReason_t bits); raised on the game thread before Render
	virtual void			ListenerCut( int reasons ) {}

	// fade all sounds in the world with a given shader soundClass
	// to is in Db, over is in seconds
	virtual void			FadeSoundClasses( const int soundClass, const float to, const float over ) = 0;

	// menu sounds
	virtual	int				PlayShaderDirectly( const char* name, int channel = -1 ) = 0;

	// when cinematics are skipped, we need to advance sound time this much
	virtual void			Skip( int time ) = 0;

	// pause and unpause the sound world
	virtual void			Pause() = 0;
	virtual void			UnPause() = 0;
	virtual bool			IsPaused() = 0;

	// SaveGame / demo Support
	virtual void			WriteToSaveGame( idFile* savefile ) = 0;
	virtual void			ReadFromSaveGame( idFile* savefile ) = 0;

	virtual void			SetSlowmoSpeed( float speed ) = 0;
	virtual void			SetEnviroSuit( bool active ) = 0;

	//puncho - DLvt (AXDLEB-21, DR-586): moved after the last virtuals; idlib is built without USE_SOUND_MIXER
#if defined( USE_SOUND_MIXER )
	//puncho start - DL3g (R-DL-5): the codec entry points, given the save's raw wire (BuildVersion.h), which picks the
	// records' layout. Until DL3r's codecs they are the legacy records: no production gate lets a tagged wire reach them
	// DLvt: the class's last virtuals (DR-586); renamed Wire because MSVC groups overloads of one name in the vtable
	virtual void			WriteToSaveGameWire( idFile* savefile, const int /* saveWire */ )
	{
		WriteToSaveGame( savefile );
	}
	virtual void			ReadFromSaveGameWire( idFile* savefile, const int /* saveWire */ )
	{
		ReadFromSaveGame( savefile );
	}
	//puncho end
#endif
};


/*
===============================================================================

	SOUND SYSTEM

===============================================================================
*/

typedef struct
{
	idStr					name;
	idStr					format;
	int						numChannels;
	int						numSamplesPerSecond;
	int						num44kHzSamples;
	int						numBytes;
	bool					looping;
	float					lastVolume;
	int						start44kHzTime;
	int						current44kHzTime;
} soundDecoderInfo_t;

#if defined( USE_SOUND_MIXER )
//puncho start - DL2 (R-DL-3, R-DL-4; AXDLS-1, AXDLS2-2 to -4): the distance law's editor interface, frozen at DL2's end
// (DL2 r2: evidence/step5/lanes/DL/impl12r2/DL2-editor-contract.md). Metres and engine dB; every call on the serial game
// thread. A false return refuses the whole call and changes nothing but the channel identities a lookup brings up to the
// room epoch (AXDL12-3). snd_distance.h holds the law (its numbers asserted equal)
enum sndDistanceLayer_t
{
	SND_DISTANCE_FROM_CHANNEL = 0,	// the raw arrays and skippedMask's bits hold the first four, in this order
	SND_DISTANCE_FROM_SPEAKER,
	SND_DISTANCE_FROM_DEFINITION,	// DL's runtime row for the shader's canonical name (DLE's sidecar), empty at start
	SND_DISTANCE_FROM_SHADER,
	SND_DISTANCE_FROM_INFERRED		// twice max, or twice near where that is not above near
};

enum sndDistanceQueryKind_t
{
	SND_DISTANCE_QUERY_RAW = 0,		// a stopped speaker or a definition: legacy pair, raws, definition name
	SND_DISTANCE_QUERY_RESOLVED,	// a prior result's pair, radii and layer, for plots and fixed vectors
	SND_DISTANCE_QUERY_ACQUIRE,		// the emitter's live channel at an ordinal (virtual ones too): its channelId
	SND_DISTANCE_QUERY_CHANNEL		// that channel again by channelId; an expired id is refused
};

enum sndDistanceEditTarget_t
{
	SND_DISTANCE_EDIT_DEFINITION = 0,	// DL's row for a canonical shader name: energy only
	SND_DISTANCE_EDIT_SPEAKER,			// an emitter's own parms, the playing channels' inherited fields with them
	SND_DISTANCE_EDIT_CHANNEL			// one live channel by channelId
};

enum sndEnergyOp_t
{
	SND_ENERGY_UNCHANGED = 0,		// metres ignored: a zeroed patch leaves the raw as it was
	SND_ENERGY_SET = 1,				// finite metres above 0, kept even at or below near
	SND_ENERGY_CLEAR = 2			// removes the addressed layer only
};

static const int SND_DISTANCE_FIELD_VOLUME	= BIT( 0 );	// sndDistanceEdit_t::fields: only the set bits write
static const int SND_DISTANCE_FIELD_NEAR	= BIT( 1 );
static const int SND_DISTANCE_FIELD_MAX		= BIT( 2 );

struct sndEnergyPatch_t
{
	sndEnergyOp_t			op;
	float					metres;
};

struct sndEnergyPreset_t					// engine-owned, immutable, valid for the sound system's lifetime
{
	const char*				name;
	float					metres;
};

struct sndDistanceQuery_t
{
	sndDistanceQueryKind_t	kind;
	int						mode;				// 0 stock, 1 energy
	double					distanceM;			// where to evaluate, metres from the listener
	bool					bypass;				// RAW, RESOLVED: global or listener-owned (unity at valid geometry)
	float					legacyMinM;			// RAW, RESOLVED: the original effective minDistance and maxDistance
	float					legacyMaxM;
	float					channelM;			// RAW: raws, 0 absent
	float					speakerM;
	float					shaderM;
	const char*				definitionName;		// RAW: the canonical shader name whose DL row is the definition raw
	double					nearM;				// RESOLVED: r, M, E, K and layer as a prior result gave them
	double					maxM;
	double					reachM;
	double					kneeM;
	int						layer;
	//puncho - DL2 r2 (AXDL12-5): RESOLVED carries a prior result's provenance back through as it was given
	float					rawM[4];			// RESOLVED: channel, speaker, definition, shader, as the prior result
	int						skippedMask;		// RESOLVED: the prior result's
	int						ordinal;			// ACQUIRE: 0 up to the emitter's live channels
	const idSoundWorld*		world;				// ACQUIRE, CHANNEL: a registered world
	const idSoundEmitter*	emitter;			// ACQUIRE, CHANNEL: an emitter of that world
	uint64					channelId;			// CHANNEL: from ACQUIRE
};

struct sndDistanceResult_t
{
	double					legacyMinM;			// the original pair stock mode evaluates, never repaired (AXDLS2-4)
	double					legacyMaxM;
	double					nearM;				// r
	double					maxM;				// M, the stock endpoint
	double					reachM;				// E; doubles, as an inferred 2M can pass float range (AXDLS2-4)
	double					kneeM;				// K
	double					amplitude;			// the dry multiplier at distanceM, 0 to 1
	uint64					channelId;			// ACQUIRE, CHANNEL: the allocation answered, never 0
	const idSoundShader*	shader;				// ACQUIRE, CHANNEL
	float					rawM[4];			// channel, speaker, definition, shader as stored; 0 absent
	int						layer;				// sndDistanceLayer_t that gave E
	int						skippedMask;		// raws finite and above 0 but at or below near: bit ( 1 << layer )
	//puncho - DL2 r2 (AXDL12-6): stock's endpoint is its -120 dB, its floor too; exactZero alone tells the two apart
	float					attenuationDb;		// engine dB at distanceM; stock -120 at and past max, energy -999 at E
	float					pathM;				// with hasPath
	float					appliedDryDb;		// with hasAppliedDry
	int						logicalChannel;		// ACQUIRE, CHANNEL
	int						startTime;
	bool					exactZero;			// geometric silence: at or past max (stock) or reach (energy)
	bool					bypass;
	bool					hasVoice;			// ACQUIRE, CHANNEL: false for a virtual channel
	bool					hasPath;			// the dry's path length; false until DL4a publishes its chosen path
	bool					hasAppliedDry;		// the gain last set on the channel's voice, post-cushion, in engine dB
};

struct sndDistanceEdit_t
{
	sndDistanceEditTarget_t	target;
	sndEnergyPatch_t		energy;
	int						fields;				// SPEAKER, CHANNEL: SND_DISTANCE_FIELD_* bits
	float					volumeDb;			// 0 inherits; on a CHANNEL edit 0 gives the field back to the speaker
	float					nearM;
	float					maxM;
	const char*				definitionName;		// DEFINITION: the canonical shader name, copied
	idSoundWorld*			world;				// SPEAKER, CHANNEL: a registered world
	idSoundEmitter*			emitter;			// SPEAKER, CHANNEL: an emitter of that world
	uint64					channelId;			// CHANNEL: from ACQUIRE
};
//puncho end
#endif


class idSoundSystem
{
public:
	virtual					~idSoundSystem() {}

	// All non-hardware initialization.
	virtual void			Init() = 0;

	// Shutdown routine.
	virtual	void			Shutdown() = 0;

	// The renderWorld is used for visualization and light amplitude sampling.
	virtual idSoundWorld* 	AllocSoundWorld( idRenderWorld* rw ) = 0;
	virtual void			FreeSoundWorld( idSoundWorld* sw ) = 0;

	// Specifying NULL will cause silence to be played.
	virtual void			SetPlayingSoundWorld( idSoundWorld* soundWorld ) = 0;

	// Some tools, like the sound dialog, may be used in both the game and the editor
	// This can return NULL, so check!
	virtual idSoundWorld* 	GetPlayingSoundWorld() = 0;

	// Sends the current playing sound world information to the sound hardware.
	virtual void			Render() = 0;

	virtual void			MuteBackgroundMusic( bool mute ) = 0;

	// Sets the final output volume to 0.
	virtual void			SetMute( bool mute ) = 0;
	virtual bool			IsMuted() = 0;

	// Called by the decl system when a sound decl is reloaded
	virtual void			OnReloadSound( const idDecl* sound ) = 0;

	// Called before freeing any sound sample resources
	virtual void			StopAllSounds() = 0;

	// May be called to free memory for level loads
	virtual void			InitStreamBuffers() = 0;
	virtual void			FreeStreamBuffers() = 0;

	// video playback needs to get this
	virtual void* 			GetIXAudio2() const = 0; // FIXME: stupid name if we have other backends

#if defined(USE_OPENAL)
	virtual void*			GetOpenALDevice() const = 0;
#endif

	// for the sound level meter window
	virtual cinData_t		ImageForTime( const int milliseconds, const bool waveform ) = 0;

	// Free all sounds loaded during the last map load
	virtual	void			BeginLevelLoad() = 0;

	// Load all sounds marked as used this level
	virtual	void			EndLevelLoad() = 0;
	virtual void PurgeUnusedLevelCache() {}

	virtual void			Preload( idPreloadManifest& preload ) = 0;

	//puncho - P2b.1.6: true when the sample is in the list and loaded; never loads it or marks it used this level
	virtual bool			IsSampleResident( const char* name ) const = 0;

	// prints memory info
	virtual void			PrintMemInfo( MemInfo_t* mi ) = 0;

	//puncho - P2b.0.2: the buffer bytes of every sample (listSamples' sum, defaulted ones included); count is the
	// number holding bytes. Returns -1/count 0 under s_noSound. The AL device holds a second copy, not counted here.
	virtual int64			GetSampleBytes( int& count ) const = 0;

	//puncho - DLvt (AXDLEB-21, DR-586): after the last unguarded virtual; idlib is built without the define
#if defined( USE_SOUND_MIXER )
	//puncho - DL2 (R-DL-3, R-DL-4): the distance law's editor interface (sndDistanceQuery_t above). RefreshDistance
	// checks every edit before it applies any; the caller installs its game fields (spawnArgs, refSound) only on true
	// DLvt: the class's last virtuals (DR-586)
	virtual bool			QueryDistance( const sndDistanceQuery_t& in, sndDistanceResult_t& out ) const = 0;
	virtual const sndEnergyPreset_t* GetEnergyPresets( int& count ) const = 0;
	virtual bool			RefreshDistance( const sndDistanceEdit_t* edits, int count ) = 0;

	// the user's own mute ( the sound editor's box ): SetMute follows the window's focus every frame and would undo it
	virtual void			SetUserMute( bool mute ) = 0;
	virtual bool			IsUserMuted() const = 0;
#endif
};

extern idSoundSystem*	soundSystem;

#endif /* !__SOUND__ */
