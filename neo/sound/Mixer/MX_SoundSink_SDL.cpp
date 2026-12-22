/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2026 Robert Beckebans and contributors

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

#if defined( USE_SOUND_MIXER ) && defined( MX_NO_XAUDIO2 )
#include "../snd_local.h"
#include <SDL.h>
#include <type_traits>
#if defined( USE_DOOMCLASSIC )
#include "../../../doomclassic/doom/i_sound.h"
#endif

static_assert( std::is_same< SDL_AudioDeviceID, unsigned int >::value || sizeof( SDL_AudioDeviceID ) == sizeof( unsigned int ),
			   "devId stores SDL_AudioDeviceID" );

idCVar s_device( "s_device", "-1", CVAR_INTEGER | CVAR_ARCHIVE, "Which audio device to use (listDevices to list, -1 for default)" );
extern idCVar s_volume_dB;

static int ChannelMaskForCount( int channels )
{
	switch( channels )
	{
		case 1:
			return SPEAKER_FRONT_CENTER;
		case 2:
			return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
		case 4:
			return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
		case 6:
			return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER | SPEAKER_LOW_FREQUENCY
				| SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
		case 8:
			return SPEAKER_7POINT1_SURROUND;
		default:
			return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
	}
}

static bool EnsureSDLAudioInit()
{
	if( ( SDL_WasInit( SDL_INIT_AUDIO ) & SDL_INIT_AUDIO ) != 0 )
	{
		return true;
	}
	if( SDL_InitSubSystem( SDL_INIT_AUDIO ) != 0 )
	{
		idLib::Warning( "sound mixer (SDL): SDL_InitSubSystem(SDL_INIT_AUDIO) failed: %s", SDL_GetError() );
		return false;
	}
	return true;
}

static void SDLCALL SDL_MixerAudioTrampoline( void* userdata, Uint8* stream, int len )
{
	idSoundSink_SDL::AudioCallback( userdata, ( unsigned char* )stream, len );
}

/*
========================
idSoundSink_SDL::ListDevices
========================
*/
void idSoundSink_SDL::ListDevices( const idCmdArgs& args )
{
	( void )args;
	if( !EnsureSDLAudioInit() )
	{
		return;
	}
	const int numDevices = SDL_GetNumAudioDevices( 0 );
	if( numDevices <= 0 )
	{
		idLib::Warning( "No audio devices found" );
		return;
	}
	for( int i = 0; i < numDevices; i++ )
	{
		const char* name = SDL_GetAudioDeviceName( i, 0 );
		idLib::Printf( "%3d: %s\n", i, name != NULL ? name : "<unnamed>" );
#if SDL_VERSION_ATLEAST( 2, 0, 16 )
		SDL_AudioSpec spec;
		memset( &spec, 0, sizeof( spec ) );
		if( SDL_GetAudioDeviceSpec( i, 0, &spec ) == 0 && spec.channels > 0 )
		{
			idLib::Printf( "     %d channels, %d Hz\n", ( int )spec.channels, spec.freq );
		}
#endif
	}
}

/*
========================
idSoundSink_SDL::idSoundSink_SDL
========================
*/
idSoundSink_SDL::idSoundSink_SDL() :
	owner( NULL ),
	devId( 0 ),
	outputChannels( 0 ),
	channelMask( 0 ),
	haveSamples( 0 ),
	classicInitialized( false ),
	lost( false ),
	masterVolume( 1.0f ),
	closing( SND_MIX_CLOSE_NONE ),
	residualPos( 0 ),
	residualAvail( 0 ),
	closingFramesLeft( 0 ),
	closingPendingPlay( false ),
	latencyResidual( 0 )
{
	memset( residual, 0, sizeof( residual ) );
}

/*
========================
idSoundSink_SDL::~idSoundSink_SDL
========================
*/
idSoundSink_SDL::~idSoundSink_SDL()
{
	Close();
}

/*
========================
idSoundSink_SDL::Open
========================
*/
bool idSoundSink_SDL::Open( idSoundHardware_Mixer* owner_ )
{
	assert( devId == 0 );
	owner = owner_;
	lost.store( false, std::memory_order_seq_cst );
	closing.store( SND_MIX_CLOSE_NONE, std::memory_order_seq_cst );
	masterVolume.store( DBtoLinear( s_volume_dB.GetFloat() ), std::memory_order_relaxed );
	residualPos = 0;
	residualAvail = 0;
	closingFramesLeft = 0;
	latencyResidual.store( 0, std::memory_order_relaxed );
	closingPendingPlay = false;
	memset( residual, 0, sizeof( residual ) );

	if( !EnsureSDLAudioInit() )
	{
		owner = NULL;
		return false;
	}

	idCmdArgs args;
	ListDevices( args );

	const int numDevices = SDL_GetNumAudioDevices( 0 );
	const int preferredDevice = s_device.GetInteger();
	idStr deviceNameBuf;
	int selectedDevice = -1;
	if( preferredDevice >= 0 && preferredDevice < numDevices )
	{
		selectedDevice = preferredDevice;
		const char* rawName = SDL_GetAudioDeviceName( preferredDevice, 0 );
		if( rawName != NULL && rawName[ 0 ] != '\0' )
		{
			deviceNameBuf = rawName;
		}
	}
	const char* deviceName = deviceNameBuf.IsEmpty() ? NULL : deviceNameBuf.c_str();

	int wantChannels = 2;
#if SDL_VERSION_ATLEAST( 2, 0, 16 )
	SDL_AudioSpec devSpec;
	memset( &devSpec, 0, sizeof( devSpec ) );
	bool gotSpec = false;
	if( selectedDevice >= 0 )
	{
		gotSpec = ( SDL_GetAudioDeviceSpec( selectedDevice, 0, &devSpec ) == 0 );
	}
#if SDL_VERSION_ATLEAST( 2, 24, 0 )
	else
	{
		gotSpec = ( SDL_GetDefaultAudioInfo( NULL, &devSpec, 0 ) == 0 );
	}
#endif
	if( gotSpec && devSpec.channels >= 1 )
	{
		const int clamped = idMath::ClampInt( 1, SND_MIX_MAX_OUT, ( int )devSpec.channels );
		if( clamped == 1 || clamped == 2 || clamped == 4 || clamped == 6 || clamped == 8 )
		{
			wantChannels = clamped;
		}
		else
		{
			wantChannels = 2;
		}
	}
#endif

	SDL_AudioSpec want;
	SDL_AudioSpec have;
	memset( &want, 0, sizeof( want ) );
	memset( &have, 0, sizeof( have ) );
	want.freq = SND_MIX_SAMPLE_RATE;
	want.format = AUDIO_F32SYS;
	want.channels = ( Uint8 )wantChannels;
	want.samples = 512;
	want.callback = SDL_MixerAudioTrampoline;
	want.userdata = this;

	SDL_AudioDeviceID opened = SDL_OpenAudioDevice( deviceName, 0, &want, &have, 0 );
	if( opened == 0 && wantChannels != 2 )
	{
		want.channels = 2;
		memset( &have, 0, sizeof( have ) );
		opened = SDL_OpenAudioDevice( deviceName, 0, &want, &have, 0 );
	}
	if( opened == 0 && deviceName != NULL )
	{
		idLib::Warning( "sound mixer (SDL): failed to open preferred device '%s' (%s), falling back to default", deviceName, SDL_GetError() );
		deviceName = NULL;
		memset( &have, 0, sizeof( have ) );
		opened = SDL_OpenAudioDevice( NULL, 0, &want, &have, 0 );
	}
	if( opened == 0 )
	{
		idLib::Warning( "sound mixer (SDL): SDL_OpenAudioDevice failed: %s", SDL_GetError() );
		owner = NULL;
		return false;
	}

	if( have.channels < 1 || have.channels > SND_MIX_MAX_OUT || have.format != AUDIO_F32SYS )
	{
		idLib::Warning( "sound mixer (SDL): unsupported output format (channels=%d format=0x%x)", ( int )have.channels, ( unsigned int )have.format );
		SDL_CloseAudioDevice( opened );
		owner = NULL;
		return false;
	}

	outputChannels = ( int )have.channels;
	channelMask = ChannelMaskForCount( outputChannels );
	haveSamples = ( int )have.samples;
	devId = ( unsigned int )opened;

	idLib::Printf( "Using SDL2 audio device: %s (%d ch, %d Hz, %d samples, driver: %s)\n",
				   deviceName != NULL ? deviceName : "default",
				   outputChannels, have.freq, haveSamples,
				   SDL_GetCurrentAudioDriver() != NULL ? SDL_GetCurrentAudioDriver() : "unknown" );

#if defined( USE_DOOMCLASSIC )
	I_InitSoundHardware( outputChannels, channelMask );
	classicInitialized = true;
#endif

	SDL_PauseAudioDevice( opened, 0 );
	return true;
}

/*
========================
idSoundSink_SDL::Close
========================
*/
void idSoundSink_SDL::Close()
{
	if( devId != 0 )
	{
		SDL_PauseAudioDevice( ( SDL_AudioDeviceID )devId, 1 );
		SDL_CloseAudioDevice( ( SDL_AudioDeviceID )devId );
		devId = 0;
	}
	if( ( SDL_WasInit( SDL_INIT_VIDEO ) & SDL_INIT_VIDEO ) == 0 && ( SDL_WasInit( SDL_INIT_AUDIO ) & SDL_INIT_AUDIO ) != 0 )
	{
		SDL_QuitSubSystem( SDL_INIT_AUDIO );
		if( SDL_WasInit( 0 ) == 0 )
		{
			SDL_Quit();
		}
	}
#if defined( USE_DOOMCLASSIC )
	if( classicInitialized )
	{
		I_ShutdownSoundHardware();
		classicInitialized = false;
	}
#endif
	owner = NULL;
	outputChannels = 0;
	channelMask = 0;
	haveSamples = 0;
	residualPos = 0;
	residualAvail = 0;
	closingFramesLeft = 0;
	latencyResidual.store( 0, std::memory_order_relaxed );
	closingPendingPlay = false;
}

/*
========================
idSoundSink_SDL::Lost
========================
*/
bool idSoundSink_SDL::Lost()
{
	if( lost.exchange( false, std::memory_order_seq_cst ) )
	{
		return true;
	}
	if( devId != 0 && SDL_GetAudioDeviceStatus( ( SDL_AudioDeviceID )devId ) == SDL_AUDIO_STOPPED )
	{
		return true;
	}
	return false;
}

/*
========================
idSoundSink_SDL::SetMasterVolume
========================
*/
void idSoundSink_SDL::SetMasterVolume( float volume )
{
	masterVolume.store( volume, std::memory_order_relaxed );
}

/*
========================
idSoundSink_SDL::LatencyFrames
========================
*/
int idSoundSink_SDL::LatencyFrames() const
{
	if( devId == 0 )
	{
		return 0;
	}
	return haveSamples + latencyResidual.load( std::memory_order_relaxed );
}

/*
========================
idSoundSink_SDL::Glitches
========================
*/
void idSoundSink_SDL::Glitches( glitches_t& out ) const
{
	out.device = 0;
	out.shortPasses = 0;
	out.refused = 0;
	out.errors = 0;
}

/*
========================
idSoundSink_SDL::AudioCallback
========================
*/
void idSoundSink_SDL::AudioCallback( void* userdata, unsigned char* stream, int len )
{
	idSoundSink_SDL* self = ( idSoundSink_SDL* )userdata;
	if( self == NULL || stream == NULL || len <= 0 )
	{
		return;
	}

	if( self->closing.load( std::memory_order_seq_cst ) == SND_MIX_CLOSE_NONE )
	{
		self->closingFramesLeft = 0;
		self->closingPendingPlay = false;
	}
	else if( self->closingPendingPlay )
	{
		self->closingPendingPlay = false;
		unsigned int submitted = SND_MIX_CLOSE_SUBMITTED;
		self->closing.compare_exchange_strong( submitted, SND_MIX_CLOSE_PLAYED, std::memory_order_seq_cst );
	}

	const int ch = self->outputChannels;
	const int frameBytes = ch * ( int )sizeof( float );
	if( ch < 1 || ch > SND_MIX_MAX_OUT || len < frameBytes || self->owner == NULL )
	{
		memset( stream, 0, ( size_t )len );
		return;
	}

	float* dst = ( float* )stream;
	int framesLeft = len / frameBytes;

	while( framesLeft > 0 )
	{
		if( self->residualAvail == 0 )
		{
			self->owner->PullBlock( self->residual, ch );
			if( self->closingFramesLeft == 0 && self->closing.load( std::memory_order_seq_cst ) == SND_MIX_CLOSE_CLAIMED )
			{
				self->closingFramesLeft = SND_MIX_BLOCK;
				self->closingPendingPlay = false;
			}
			const float vol = self->masterVolume.load( std::memory_order_relaxed );
			if( vol != 1.0f )
			{
				const int totalFloats = SND_MIX_BLOCK * ch;
				for( int i = 0; i < totalFloats; i++ )
				{
					self->residual[ i ] *= vol;
				}
			}
			self->residualPos = 0;
			self->residualAvail = SND_MIX_BLOCK;
		}

		const int take = Min( framesLeft, self->residualAvail );
		memcpy( dst, self->residual + self->residualPos * ch, ( size_t )take * ( size_t )ch * sizeof( float ) );
		if( self->closingFramesLeft > 0 )
		{
			self->closingFramesLeft -= take;
			if( self->closingFramesLeft <= 0 )
			{
				self->closingFramesLeft = 0;
				unsigned int claimed = SND_MIX_CLOSE_CLAIMED;
				if( self->closing.compare_exchange_strong( claimed, SND_MIX_CLOSE_SUBMITTED, std::memory_order_seq_cst ) )
				{
					self->closingPendingPlay = true;
				}
			}
		}
		dst += take * ch;
		self->residualPos += take;
		self->residualAvail -= take;
		framesLeft -= take;
	}

	const int writtenBytes = ( len / frameBytes ) * frameBytes;
	if( writtenBytes < len )
	{
		memset( stream + writtenBytes, 0, ( size_t )( len - writtenBytes ) );
	}

	self->latencyResidual.store( self->residualAvail, std::memory_order_relaxed );
}

#endif // USE_SOUND_MIXER && MX_NO_XAUDIO2
