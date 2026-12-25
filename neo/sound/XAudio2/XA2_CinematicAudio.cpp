/**
* Copyright (C) 2021 George Kalmpokis
*
* Permission is hereby granted, free of charge, to any person obtaining a copy
* this software and associated documentation files (the "Software"), to deal in
* the Software without restriction, including without limitation the rights to
* use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
* of the Software, and to permit persons to whom the Software is furnished to
* do so, subject to the following conditions:
*
* The above copyright notice and this permission notice shall be included in
* all copies or substantial portions of the Software. As clarification, there
* is no requirement that the copyright notice and permission be included in
* binary distributions of the Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
* IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
* FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
* AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
* LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
* OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
* SOFTWARE.
*/
#include "precompiled.h"
#include "XA2_CinematicAudio.h"
#include <sound/snd_local.h>

#if defined(USE_FFMPEG)
extern "C"
{
#define __STDC_CONSTANT_MACROS
#include <libavcodec/avcodec.h>
}
#endif

#if defined(USE_BINKDEC)
	#include <BinkDecoder.h>
#endif

static idList<CinematicAudio_XAudio2*> s_liveCinematicAudio;

void CinematicAudio_XAudio2_ShutdownAll()
{
	for( int i = 0; i < s_liveCinematicAudio.Num(); i++ )
	{
		if( s_liveCinematicAudio[ i ] != NULL )
		{
			s_liveCinematicAudio[ i ]->DestroyVoiceForRestart();
		}
	}
}

CinematicAudio_XAudio2::CinematicAudio_XAudio2():
	pMusicSourceVoice1( NULL ),
	failedXAudio2( NULL )
{
	s_liveCinematicAudio.AddUnique( this );
}

CinematicAudio_XAudio2::~CinematicAudio_XAudio2()
{
	ShutdownAudio();
	s_liveCinematicAudio.Remove( this );
}

void CinematicAudio_XAudio2::FreeAudioBuffer( void* data )
{
	if( data == NULL )
	{
		return;
	}
#if defined(USE_FFMPEG)
	av_freep( &data );
#elif defined(USE_BINKDEC)
	Mem_Free( data );
#endif
}

void CinematicAudio_XAudio2::DrainInFlightBuffers()
{
	idList<void*> pending;
	{
		idScopedCriticalSection lock( inFlightMutex );
		if( inFlightBuffers.Num() > 0 )
		{
			pending = inFlightBuffers;
			inFlightBuffers.Clear();
		}
	}
	for( int i = 0; i < pending.Num(); i++ )
	{
		FreeAudioBuffer( pending[ i ] );
	}
}

void STDMETHODCALLTYPE CinematicAudio_XAudio2::OnBufferEnd( void* data )
{
	bool removed = false;
	{
		idScopedCriticalSection lock( inFlightMutex );
		const int idx = inFlightBuffers.FindIndex( data );
		if( idx >= 0 )
		{
			inFlightBuffers.RemoveIndexFast( idx );
			removed = true;
		}
	}
	if( removed )
	{
		FreeAudioBuffer( data );
	}
}

void CinematicAudio_XAudio2::InitAudio( void* audioContext )
{
	ShutdownAudio();
#if defined(USE_FFMPEG)
	AVCodecContext* dec_ctx2 = ( AVCodecContext* )audioContext;
	int format_byte = 0;
	bool use_ext = false;

	switch( dec_ctx2->sample_fmt )
	{
		case AV_SAMPLE_FMT_U8:
		case AV_SAMPLE_FMT_U8P:
		{
			format_byte = 1;
			break;
		}
		case AV_SAMPLE_FMT_S16:
		case AV_SAMPLE_FMT_S16P:
		{
			format_byte = 2;
			break;
		}
		case AV_SAMPLE_FMT_S32:
		case AV_SAMPLE_FMT_S32P:
		{
			format_byte = 4;
			break;
		}
		case AV_SAMPLE_FMT_FLT:
		case AV_SAMPLE_FMT_FLTP:
		{
			format_byte = 4;
			use_ext = true;
			break;
		}
		default:
		{
			common->Warning( "Unknown or incompatible cinematic audio format for XAudio2, sample_fmt = %d\n", dec_ctx2->sample_fmt );
			return;
		}
	}
#if	LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(59,37,100)
	voiceFormatcine.nChannels = dec_ctx2->ch_layout.nb_channels; //fixed
#else
	voiceFormatcine.nChannels = dec_ctx2->channels; //fixed
#endif
	voiceFormatcine.nSamplesPerSec = dec_ctx2->sample_rate; //fixed
#elif defined(USE_BINKDEC)
	AudioInfo* binkInfo = ( AudioInfo* )audioContext;
	int format_byte = 2;
	bool use_ext = false;
	voiceFormatcine.nChannels = binkInfo->nChannels; //fixed
	voiceFormatcine.nSamplesPerSec = binkInfo->sampleRate; //fixed
#else
	int format_byte = 2;
	bool use_ext = false;
#endif

	WAVEFORMATEXTENSIBLE exvoice = { 0 };
	voiceFormatcine.wFormatTag = WAVE_FORMAT_EXTENSIBLE; //Use extensible wave format in order to handle properly the audio
	voiceFormatcine.wBitsPerSample = format_byte * 8; //fixed
	voiceFormatcine.nBlockAlign = format_byte * voiceFormatcine.nChannels; //fixed
	voiceFormatcine.nAvgBytesPerSec = voiceFormatcine.nSamplesPerSec * voiceFormatcine.nBlockAlign; //fixed
	voiceFormatcine.cbSize = 22; //fixed
	exvoice.Format = voiceFormatcine;
	//puncho - R-E6-32: masks by channel count (6 and 8 were mono before); an unknown count gets no mask
	switch( voiceFormatcine.nChannels )
	{
		case 1:
			exvoice.dwChannelMask = SPEAKER_MONO;
			break;
		case 2:
			exvoice.dwChannelMask = SPEAKER_STEREO;
			break;
		case 4:
			exvoice.dwChannelMask = SPEAKER_QUAD;
			break;
		case 6:
			exvoice.dwChannelMask = SPEAKER_5POINT1;
			break;
		case 8:
			exvoice.dwChannelMask = SPEAKER_7POINT1_SURROUND;
			break;
		default:
			exvoice.dwChannelMask = 0;
			break;
	}
	exvoice.Samples.wReserved = 0;
	exvoice.Samples.wValidBitsPerSample = voiceFormatcine.wBitsPerSample;
	exvoice.Samples.wSamplesPerBlock = voiceFormatcine.wBitsPerSample;
	exvoice.SubFormat = use_ext ? KSDATAFORMAT_SUBTYPE_IEEE_FLOAT : KSDATAFORMAT_SUBTYPE_PCM;
	cachedExVoice = exvoice;
	hasAudioFormat = true;
	failedXAudio2 = NULL;
	// Use the XAudio2 that the game has initialized instead of making our own
	// SRS - Hook up the voice callback interface to get notice when audio buffers can be freed
	IXAudio2* xa2 = ( IXAudio2* )soundSystemLocal.GetIXAudio2();
	if( xa2 != NULL )
	{
		//puncho - R-E6-32: check the result; a failed create leaves no voice, and PlayAudio then plays nothing
		HRESULT hr = xa2->CreateSourceVoice( &pMusicSourceVoice1, ( WAVEFORMATEX* )&exvoice, XAUDIO2_VOICE_USEFILTER, XAUDIO2_DEFAULT_FREQ_RATIO, this );
		if( FAILED( hr ) )
		{
			common->Warning( "Cinematic audio: CreateSourceVoice failed (0x%08x) for %d channels\n", ( unsigned int )hr, ( int )voiceFormatcine.nChannels );
			pMusicSourceVoice1 = NULL;
			failedXAudio2 = xa2;
		}
	}
}

void CinematicAudio_XAudio2::PlayAudio( uint8_t* data, int size )
{
	IXAudio2* xa2 = ( IXAudio2* )soundSystemLocal.GetIXAudio2();
	if( pMusicSourceVoice1 == NULL && hasAudioFormat && xa2 != NULL && xa2 != failedXAudio2 )
	{
		HRESULT hr = xa2->CreateSourceVoice( &pMusicSourceVoice1, ( WAVEFORMATEX* )&cachedExVoice, XAUDIO2_VOICE_USEFILTER, XAUDIO2_DEFAULT_FREQ_RATIO, this );
		if( FAILED( hr ) )
		{
			common->Warning( "Cinematic audio: CreateSourceVoice failed on recreate (0x%08x) for %d channels\n", ( unsigned int )hr, ( int )cachedExVoice.Format.nChannels );
			pMusicSourceVoice1 = NULL;
			failedXAudio2 = xa2;
		}
	}

	//puncho - R-E6-32: no voice (a failed or missing create): free the buffer as a failed submit does, and play nothing
	if( pMusicSourceVoice1 == NULL )
	{
		FreeAudioBuffer( data );
		return;
	}

	//Store the data to XAudio2 buffer
	Packet.Flags = XAUDIO2_END_OF_STREAM;
	Packet.AudioBytes = size;
	Packet.pAudioData = ( BYTE* )data;
	Packet.PlayBegin = 0;
	Packet.PlayLength = 0;
	Packet.LoopBegin = 0;
	Packet.LoopLength = 0;
	Packet.LoopCount = 0;
	Packet.pContext = ( BYTE* )data;	// SRS - Pass the audio buffer pointer to the voice callback methods so it can be freed when buffer playback is finished
	{
		idScopedCriticalSection lock( inFlightMutex );
		inFlightBuffers.Append( data );
	}
	HRESULT hr;
	if( FAILED( hr = pMusicSourceVoice1->SubmitSourceBuffer( &Packet ) ) )
	{
		// SRS - We should free the audio buffer if XAudio2 buffer submit failed
		bool removed = false;
		{
			idScopedCriticalSection lock( inFlightMutex );
			const int idx = inFlightBuffers.FindIndex( data );
			if( idx >= 0 )
			{
				inFlightBuffers.RemoveIndexFast( idx );
				removed = true;
			}
		}
		if( removed )
		{
			FreeAudioBuffer( data );
		}
		return;
	}

	// Play the source voice
	if( FAILED( hr = pMusicSourceVoice1->Start( 0 ) ) )
	{
		int fail = 1;
	}
}

void CinematicAudio_XAudio2::ResetAudio()
{
	if( pMusicSourceVoice1 )
	{
		pMusicSourceVoice1->Stop();
		pMusicSourceVoice1->FlushSourceBuffers();
	}
}

void CinematicAudio_XAudio2::DestroyVoiceForRestart()
{
	failedXAudio2 = NULL;
	if( pMusicSourceVoice1 != NULL )
	{
		pMusicSourceVoice1->Stop();
		pMusicSourceVoice1->FlushSourceBuffers();
		pMusicSourceVoice1->DestroyVoice();
		pMusicSourceVoice1 = NULL;
	}
	DrainInFlightBuffers();
}

void CinematicAudio_XAudio2::ShutdownAudio()
{
	DestroyVoiceForRestart();
	hasAudioFormat = false;
}
