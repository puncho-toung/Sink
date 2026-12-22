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

#include "MX_CinematicAudio.h"
#include "../snd_local.h"
#include <SDL.h>
#include <mutex>

#if defined( USE_FFMPEG )
extern "C"
{
#ifndef __STDC_CONSTANT_MACROS
#define __STDC_CONSTANT_MACROS
#endif
#include <libavcodec/avcodec.h>
}
#endif

#if defined( USE_BINKDEC )
#include <BinkDecoder.h>
#endif

extern idCVar s_noSound;
extern idCVar s_volume_dB;
extern idCVar s_device;

namespace
{
	std::mutex							s_liveCinAudioMutex;
	idList< CinematicAudio_Mixer* >		s_liveCinAudio;

	void FreeCinAudioBuffer( uint8_t*& data )
	{
		if( data == NULL )
		{
			return;
		}
#if defined( USE_FFMPEG )
		av_freep( &data );
#elif defined( USE_BINKDEC )
		Mem_Free( data );
		data = NULL;
#else
		( void )data;
#endif
	}

	void ScaleCinAudioSamples( uint8_t* dst, const uint8_t* src, int size, SDL_AudioFormat format, float gain, uint8 silence )
	{
		if( gain <= 0.0f )
		{
			memset( dst, silence, ( size_t )size );
			return;
		}

		switch( format )
		{
			case AUDIO_S16SYS:
			{
				const int count = size / ( int )sizeof( int16_t );
				const int16_t* s = ( const int16_t* )src;
				int16_t* d = ( int16_t* )dst;
				for( int i = 0; i < count; i++ )
				{
					const float scaled = ( float )s[ i ] * gain;
					const int v = idMath::Ftoi( scaled >= 0.0f ? ( scaled + 0.5f ) : ( scaled - 0.5f ) );
					d[ i ] = ( int16_t )idMath::ClampInt( -32768, 32767, v );
				}
				break;
			}
			case AUDIO_F32SYS:
			{
				const int count = size / ( int )sizeof( float );
				const float* s = ( const float* )src;
				float* d = ( float* )dst;
				for( int i = 0; i < count; i++ )
				{
					d[ i ] = idMath::ClampFloat( -1.0f, 1.0f, s[ i ] * gain );
				}
				break;
			}
			case AUDIO_S32SYS:
			{
				const int count = size / ( int )sizeof( int32_t );
				const int32_t* s = ( const int32_t* )src;
				int32_t* d = ( int32_t* )dst;
				const double g = ( double )gain;
				for( int i = 0; i < count; i++ )
				{
					double v = ( double )s[ i ] * g;
					if( v > 2147483647.0 )
					{
						v = 2147483647.0;
					}
					else if( v < -2147483648.0 )
					{
						v = -2147483648.0;
					}
					d[ i ] = ( int32_t )v;
				}
				break;
			}
			case AUDIO_U8:
			{
				for( int i = 0; i < size; i++ )
				{
					const float centered = ( float )( ( int )src[ i ] - 128 ) * gain;
					const int v = 128 + idMath::Ftoi( centered >= 0.0f ? ( centered + 0.5f ) : ( centered - 0.5f ) );
					dst[ i ] = ( uint8_t )idMath::ClampInt( 0, 255, v );
				}
				break;
			}
			default:
			{
				memset( dst, silence, ( size_t )size );
				const int sdlVol = idMath::ClampInt( 0, SDL_MIX_MAXVOLUME, idMath::Ftoi( gain * ( float )SDL_MIX_MAXVOLUME + 0.5f ) );
				SDL_MixAudioFormat( dst, src, format, ( Uint32 )size, sdlVol );
				break;
			}
		}
	}
}

/*
========================
CinematicAudio_Mixer_ShutdownAll
========================
*/
void CinematicAudio_Mixer_ShutdownAll()
{
	std::lock_guard< std::mutex > lock( s_liveCinAudioMutex );
	for( int i = 0; i < s_liveCinAudio.Num(); i++ )
	{
		if( s_liveCinAudio[ i ] != NULL )
		{
			s_liveCinAudio[ i ]->ShutdownAudio();
		}
	}
}

/*
========================
CinematicAudio_Mixer::CinematicAudio_Mixer
========================
*/
CinematicAudio_Mixer::CinematicAudio_Mixer() :
	devId( 0 ),
	audioFormat( 0 ),
	silenceByte( 0 ),
	sampleRate( 0 ),
	channels( 0 )
{
	std::lock_guard< std::mutex > lock( s_liveCinAudioMutex );
	s_liveCinAudio.AddUnique( this );
}

/*
========================
CinematicAudio_Mixer::~CinematicAudio_Mixer
========================
*/
CinematicAudio_Mixer::~CinematicAudio_Mixer()
{
	ShutdownAudio();
	std::lock_guard< std::mutex > lock( s_liveCinAudioMutex );
	s_liveCinAudio.Remove( this );
	if( s_liveCinAudio.Num() == 0 )
	{
		s_liveCinAudio.Clear();
	}
}

/*
========================
CinematicAudio_Mixer::InitAudio
========================
*/
void CinematicAudio_Mixer::InitAudio( void* audioContext )
{
	ShutdownAudio();

	if( audioContext == NULL || s_noSound.GetBool() )
	{
		return;
	}

	SDL_AudioFormat sdlFmt = AUDIO_S16SYS;
	int rate = 0;
	int ch = 0;

#if defined( USE_FFMPEG )
	AVCodecContext* dec_ctx2 = ( AVCodecContext* )audioContext;
	rate = dec_ctx2->sample_rate;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT( 59, 37, 100 )
	ch = dec_ctx2->ch_layout.nb_channels;
#else
	ch = dec_ctx2->channels;
#endif
	switch( dec_ctx2->sample_fmt )
	{
		case AV_SAMPLE_FMT_U8:
		case AV_SAMPLE_FMT_U8P:
			sdlFmt = AUDIO_U8;
			break;
		case AV_SAMPLE_FMT_S16:
		case AV_SAMPLE_FMT_S16P:
			sdlFmt = AUDIO_S16SYS;
			break;
		case AV_SAMPLE_FMT_S32:
		case AV_SAMPLE_FMT_S32P:
			sdlFmt = AUDIO_S32SYS;
			break;
		case AV_SAMPLE_FMT_FLT:
		case AV_SAMPLE_FMT_FLTP:
			sdlFmt = AUDIO_F32SYS;
			break;
		default:
			common->Warning( "Unknown or incompatible cinematic audio format for SDL2 mixer, sample_fmt = %d\n", dec_ctx2->sample_fmt );
			return;
	}
#elif defined( USE_BINKDEC )
	AudioInfo* binkInfo = ( AudioInfo* )audioContext;
	rate = binkInfo->sampleRate;
	ch = binkInfo->nChannels;
	sdlFmt = AUDIO_S16SYS;
#else
	return;
#endif

	if( rate <= 0 || ch < 1 || ch > 8 )
	{
		common->Warning( "CinematicAudio_Mixer::InitAudio: invalid audio stream params (%d Hz, %d ch)\n", rate, ch );
		return;
	}

	if( ( SDL_WasInit( SDL_INIT_AUDIO ) & SDL_INIT_AUDIO ) == 0 )
	{
		if( SDL_InitSubSystem( SDL_INIT_AUDIO ) != 0 )
		{
			common->Warning( "CinematicAudio_Mixer::InitAudio: SDL_InitSubSystem(SDL_INIT_AUDIO) failed: %s\n", SDL_GetError() );
			return;
		}
	}

	SDL_AudioSpec want;
	SDL_AudioSpec have;
	memset( &want, 0, sizeof( want ) );
	memset( &have, 0, sizeof( have ) );
	want.freq = rate;
	want.format = sdlFmt;
	want.channels = ( Uint8 )ch;
	want.samples = 1024;
	want.callback = NULL;
	want.userdata = NULL;

	idStr preferredDeviceName;
	const int preferredDevice = s_device.GetInteger();
	const int numDevices = SDL_GetNumAudioDevices( 0 );
	if( preferredDevice >= 0 && preferredDevice < numDevices )
	{
		const char* name = SDL_GetAudioDeviceName( preferredDevice, 0 );
		if( name != NULL && name[ 0 ] != '\0' )
		{
			preferredDeviceName = name;
		}
	}

	const char* deviceArg = preferredDeviceName.IsEmpty() ? NULL : preferredDeviceName.c_str();
	SDL_AudioDeviceID opened = SDL_OpenAudioDevice( deviceArg, 0, &want, &have, 0 );
	if( opened == 0 && deviceArg != NULL )
	{
		memset( &have, 0, sizeof( have ) );
		opened = SDL_OpenAudioDevice( NULL, 0, &want, &have, 0 );
	}
	if( opened == 0 )
	{
		common->Warning( "CinematicAudio_Mixer::InitAudio: SDL_OpenAudioDevice failed: %s\n", SDL_GetError() );
		return;
	}

	devId = ( uint32 )opened;
	audioFormat = ( uint16 )have.format;
	silenceByte = have.silence;
	sampleRate = have.freq;
	channels = have.channels;
	SDL_PauseAudioDevice( opened, 0 );
}

/*
========================
CinematicAudio_Mixer::PlayAudio
========================
*/
void CinematicAudio_Mixer::PlayAudio( uint8_t* data, int size )
{
	if( data == NULL )
	{
		return;
	}
	if( size <= 0 || devId == 0 || s_noSound.GetBool() )
	{
		FreeCinAudioBuffer( data );
		return;
	}

	const float gain = ( soundSystem != NULL && soundSystem->IsMuted() ) ? 0.0f : DBtoLinear( s_volume_dB.GetFloat() );
	if( idMath::Fabs( gain - 1.0f ) < 1e-4f )
	{
		if( SDL_QueueAudio( ( SDL_AudioDeviceID )devId, data, ( Uint32 )size ) != 0 )
		{
			common->Warning( "CinematicAudio_Mixer::PlayAudio: SDL_QueueAudio failed: %s\n", SDL_GetError() );
		}
	}
	else
	{
		mixBuffer.SetNum( size );
		ScaleCinAudioSamples( mixBuffer.Ptr(), data, size, ( SDL_AudioFormat )audioFormat, gain, silenceByte );
		if( SDL_QueueAudio( ( SDL_AudioDeviceID )devId, mixBuffer.Ptr(), ( Uint32 )size ) != 0 )
		{
			common->Warning( "CinematicAudio_Mixer::PlayAudio: SDL_QueueAudio failed: %s\n", SDL_GetError() );
		}
	}

	FreeCinAudioBuffer( data );
}

/*
========================
CinematicAudio_Mixer::ResetAudio
========================
*/
void CinematicAudio_Mixer::ResetAudio()
{
	if( devId != 0 )
	{
		SDL_ClearQueuedAudio( ( SDL_AudioDeviceID )devId );
	}
}

/*
========================
CinematicAudio_Mixer::ShutdownAudio
========================
*/
void CinematicAudio_Mixer::ShutdownAudio()
{
	if( devId != 0 )
	{
		SDL_PauseAudioDevice( ( SDL_AudioDeviceID )devId, 1 );
		SDL_ClearQueuedAudio( ( SDL_AudioDeviceID )devId );
		SDL_CloseAudioDevice( ( SDL_AudioDeviceID )devId );
		devId = 0;
	}
	audioFormat = 0;
	silenceByte = 0;
	sampleRate = 0;
	channels = 0;
	mixBuffer.Clear();
}

#endif // USE_SOUND_MIXER && MX_NO_XAUDIO2
