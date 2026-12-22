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

#if defined( USE_SOUND_MIXER )
#include "../snd_local.h"

extern idCVar s_useCompression;
extern idCVar s_noSound;
extern idCVar sys_lang;

static const char* const SOUND_MISSING_FILE = "sound/_missing.wav";	// the missing-sound sample read for _default

/*
========================
idSoundSample_Mixer::idSoundSample_Mixer
========================
*/
idSoundSample_Mixer::idSoundSample_Mixer()
{
	timestamp = FILE_NOT_FOUND_TIMESTAMP;
	loaded = false;
	neverPurge = false;
	levelLoadReferenced = false;
	usesMapHeap = false;

	memset( &format, 0, sizeof( format ) );

	totalBufferSize = 0;

	playBegin = 0;
	playLength = 0;

	lastPlayedTime = 0;
}

/*
========================
idSoundSample_Mixer::~idSoundSample_Mixer
========================
*/
idSoundSample_Mixer::~idSoundSample_Mixer()
{
	FreeData();
}

/*
========================
idSoundSample_Mixer::WriteGeneratedSample
========================
*/
void idSoundSample_Mixer::WriteGeneratedSample( idFile* fileOut )
{
	SoundSample_WriteGenerated( fileOut, timestamp, loaded, playBegin, playLength, format, amplitude, totalBufferSize, buffers );
}

/*
========================
idSoundSample_Mixer::WriteAllSamples
========================
*/
void idSoundSample_Mixer::WriteAllSamples( const idStr& sampleName )
{
	idSoundSample_Mixer* samplePC = new idSoundSample_Mixer();
	{
		idStrStatic< MAX_OSPATH > inName = sampleName;
		inName.Append( ".msadpcm" );
		idStrStatic< MAX_OSPATH > inName2 = sampleName;
		inName2.Append( ".wav" );

		idStrStatic< MAX_OSPATH > outName = "generated/";
		outName.Append( sampleName );
		outName.Append( ".idwav" );

		if( samplePC->LoadWav( inName ) || samplePC->LoadWav( inName2 ) )
		{
			idFile* fileOut = fileSystem->OpenFileWrite( outName, "fs_basepath" );
			if( fileOut != NULL )
			{
				samplePC->WriteGeneratedSample( fileOut );
				delete fileOut;
			}
		}
	}
	delete samplePC;
}

/*
========================
idSoundSample_Mixer::LoadGeneratedSample
========================
*/
bool idSoundSample_Mixer::LoadGeneratedSample( const idStr& filename )
{
	idFileLocal fileIn( fileSystem->OpenFileReadMemory( filename ) );
	if( fileIn != NULL )
	{
		return SoundSample_ReadGenerated( fileIn, GetName(), timestamp, loaded, playBegin, playLength, format, amplitude, totalBufferSize, buffers );
	}
	return false;
}

/*
========================
idSoundSample_Mixer::LoadResource
========================
*/
void idSoundSample_Mixer::LoadResource()
{
	FreeData();

	if( idStr::Icmpn( GetName(), "_default", 8 ) == 0 )
	{
		// Keep _default marked as default so IsDefault() readers keep their meaning;
		// reject under 1 ms because the voice divides by playLength and emitter amplitude by LengthInMsec.
		if( !s_noSound.GetBool() && LoadWav( SOUND_MISSING_FILE ) && LengthInMsec() > 0 )
		{
			timestamp = FILE_NOT_FOUND_TIMESTAMP;
			loaded = true;
			return;
		}
		MakeDefault();
		return;
	}

	if( s_noSound.GetBool() )
	{
		MakeDefault();
		return;
	}

	loaded = false;

	for( int i = 0; i < 2; i++ )
	{
		idStrStatic< MAX_OSPATH > sampleName = GetName();
		if( ( i == 0 ) && !sampleName.Replace( "/vo/", va( "/vo/%s/", sys_lang.GetString() ) ) )
		{
			i++;
		}
		idStrStatic< MAX_OSPATH > generatedName = "generated/";
		generatedName.Append( sampleName );

		{
			if( s_useCompression.GetBool() )
			{
				sampleName.Append( ".msadpcm" );
			}
			else
			{
				sampleName.Append( ".wav" );
			}
			generatedName.Append( ".idwav" );
		}

		// try .wav and .ogg first
		loaded = LoadWav( sampleName );
		if( !loaded && s_useCompression.GetBool() )
		{
			sampleName.SetFileExtension( "wav" );
			loaded = LoadWav( sampleName );
		}

		if( !loaded && s_useCompression.GetBool() )
		{
			sampleName.SetFileExtension( "ogg" );
			loaded = LoadOgg( sampleName );
		}

		if( !loaded )
		{
			loaded = LoadGeneratedSample( generatedName );
		}

		if( loaded )
		{
			if( cvarSystem->GetCVarBool( "fs_buildresources" ) )
			{
				fileSystem->AddSamplePreload( GetName() );
				WriteAllSamples( GetName() );

				if( sampleName.Find( "/vo/" ) >= 0 )
				{
					for( int j = 0; j < Sys_NumLangs(); j++ )
					{
						const char* lang = Sys_Lang( j );
						if( idStr::Icmp( lang, ID_LANG_ENGLISH ) == 0 )
						{
							continue;
						}
						idStrStatic< MAX_OSPATH > locName = GetName();
						locName.Replace( "/vo/", va( "/vo/%s/", lang ) );
						WriteAllSamples( locName );
					}
				}
			}
			return;
		}
	}

	if( !loaded )
	{
		// make it default if everything else fails
		MakeDefault();
	}
}

/*
========================
idSoundSample_Mixer::LoadOgg
========================
*/
bool idSoundSample_Mixer::LoadOgg( const idStr& filename )
{
	idSoundDecoder_Vorbis decoder;

	if( !decoder.Open( filename ) )
	{
		return false;
	}

	timestamp = 1;

	int64_t decSize = decoder.Size();
	if( decSize <= 0 || decSize > INT_MAX )
	{
		return false;
	}

	decoder.GetFormat( format );
	totalBufferSize = ( int )decSize;

	playBegin = 0;
	playLength = ( int )decoder.CompressedSize();

	buffers.SetNum( 1 );
	buffers[ 0 ].bufferSize = totalBufferSize;
	buffers[ 0 ].numSamples = playLength;
	buffers[ 0 ].buffer = SoundSample_AllocBuffer( totalBufferSize, GetName() );

	int val = decoder.Read( buffers[ 0 ].buffer, buffers[ 0 ].bufferSize );
	if( val < 0 )
	{
		FreeData();
		return false;
	}
	if( val < buffers[ 0 ].bufferSize )
	{
		memset( ( byte* )buffers[ 0 ].buffer + val, 0, buffers[ 0 ].bufferSize - val );
	}

	return true;
}

/*
========================
idSoundSample_Mixer::LoadWav
========================
*/
bool idSoundSample_Mixer::LoadWav( const idStr& filename )
{
	// load the wave
	idWaveFile wave;
	if( !wave.Open( filename ) )
	{
		return false;
	}

	idStrStatic< MAX_OSPATH > sampleName = filename;
	sampleName.SetFileExtension( "amp" );
	LoadAmplitude( sampleName );

	const char* formatError = wave.ReadWaveFormat( format );
	if( formatError != NULL )
	{
		idLib::Warning( "LoadWav( %s ) : %s", filename.c_str(), formatError );
		FreeData();
		return false;
	}
	timestamp = wave.Timestamp();

	uint32 dataChunkSize = wave.SeekToChunk( 'data' );
	if( dataChunkSize > ( uint32 )INT_MAX )
	{
		idLib::Warning( "LoadWav( %s ) : data chunk too large", filename.c_str() );
		FreeData();
		return false;
	}
	totalBufferSize = ( int )dataChunkSize;

	if( format.basic.formatTag == idWaveFile::FORMAT_PCM || format.basic.formatTag == idWaveFile::FORMAT_EXTENSIBLE )
	{
		if( format.basic.bitsPerSample != 16 || format.basic.blockSize == 0 )
		{
			idLib::Warning( "LoadWav( %s ) : %s", filename.c_str(), "Not a valid 16 bit PCM wav file" );
			FreeData();
			return false;
		}

		playBegin = 0;
		playLength = totalBufferSize / format.basic.blockSize;

		buffers.SetNum( 1 );
		buffers[ 0 ].bufferSize = totalBufferSize;
		buffers[ 0 ].numSamples = playLength;
		buffers[ 0 ].buffer = SoundSample_AllocBuffer( totalBufferSize, GetName() );

		if( totalBufferSize > 0 )
		{
			wave.Read( buffers[ 0 ].buffer, totalBufferSize );
			if( format.basic.bitsPerSample == 16 )
			{
				idSwap::LittleArray( ( short* )buffers[ 0 ].buffer, totalBufferSize / ( int )sizeof( short ) );
			}
		}
	}
	else if( format.basic.formatTag == idWaveFile::FORMAT_ADPCM )
	{
		if( format.basic.blockSize == 0 )
		{
			idLib::Warning( "LoadWav( %s ) : Invalid ADPCM block size 0", filename.c_str() );
			FreeData();
			return false;
		}

		playBegin = 0;
		playLength = ( totalBufferSize / format.basic.blockSize ) * format.extra.adpcm.samplesPerBlock;

		buffers.SetNum( 1 );
		buffers[ 0 ].bufferSize = totalBufferSize;
		buffers[ 0 ].numSamples = playLength;
		buffers[ 0 ].buffer = SoundSample_AllocBuffer( totalBufferSize, GetName() );

		if( totalBufferSize > 0 )
		{
			wave.Read( buffers[ 0 ].buffer, totalBufferSize );
		}
	}
	else if( format.basic.formatTag == idWaveFile::FORMAT_XMA2 )
	{
		if( format.extra.xma2.blockCount == 0 || format.extra.xma2.bytesPerBlock == 0 )
		{
			idLib::Warning( "LoadWav( %s ) : %s", filename.c_str(), "No data blocks in file" );
			FreeData();
			return false;
		}

		int bytesPerBlock = format.extra.xma2.bytesPerBlock;
		assert( format.extra.xma2.blockCount == ALIGN( totalBufferSize, bytesPerBlock ) / bytesPerBlock );
		assert( format.extra.xma2.blockCount * bytesPerBlock >= totalBufferSize );
		assert( format.extra.xma2.blockCount * bytesPerBlock < totalBufferSize + bytesPerBlock );

		buffers.SetNum( format.extra.xma2.blockCount );
		for( int i = 0; i < buffers.Num(); i++ )
		{
			if( i == buffers.Num() - 1 )
			{
				buffers[ i ].bufferSize = totalBufferSize - ( i * bytesPerBlock );
			}
			else
			{
				buffers[ i ].bufferSize = bytesPerBlock;
			}

			buffers[ i ].buffer = SoundSample_AllocBuffer( buffers[ i ].bufferSize, GetName() );
			wave.Read( buffers[ i ].buffer, buffers[ i ].bufferSize );
		}

		int seekTableSize = wave.SeekToChunk( 'seek' );
		if( seekTableSize != 4 * buffers.Num() )
		{
			idLib::Warning( "LoadWav( %s ) : %s", filename.c_str(), "Wrong number of entries in seek table" );
			FreeData();
			return false;
		}

		for( int i = 0; i < buffers.Num(); i++ )
		{
			wave.Read( &buffers[ i ].numSamples, sizeof( buffers[ i ].numSamples ) );
			idSwap::Big( buffers[ i ].numSamples );
		}

		playBegin = format.extra.xma2.loopBegin;
		playLength = format.extra.xma2.loopLength;

		if( buffers[ buffers.Num() - 1 ].numSamples < playBegin + playLength )
		{
			// This shouldn't happen, but it's not fatal if it does
			playLength = buffers[ buffers.Num() - 1 ].numSamples - playBegin;
		}
		else
		{
			// Discard samples beyond playLength
			for( int i = 0; i < buffers.Num(); i++ )
			{
				if( buffers[ i ].numSamples > playBegin + playLength )
				{
					buffers[ i ].numSamples = playBegin + playLength;
					for( int j = i + 1; j < buffers.Num(); j++ )
					{
						SoundSample_FreeBuffer( buffers[ j ].buffer );
					}
					buffers.SetNum( i + 1 );
					break;
				}
			}
		}
	}
	else
	{
		idLib::Warning( "LoadWav( %s ) : Unsupported wave format %d", filename.c_str(), format.basic.formatTag );
		FreeData();
		return false;
	}

	wave.Close();

	if( format.basic.formatTag == idWaveFile::FORMAT_EXTENSIBLE )
	{
		format.basic.formatTag = format.extra.extensible.subFormat.data1;
	}

	// sanity check...
	assert( buffers[ buffers.Num() - 1 ].numSamples == playBegin + playLength );

	return true;
}

/*
========================
idSoundSample_Mixer::MakeDefault
========================
*/
void idSoundSample_Mixer::MakeDefault()
{
	FreeData();

	static const int DEFAULT_NUM_SAMPLES = 256;

	timestamp = FILE_NOT_FOUND_TIMESTAMP;
	loaded = true;

	memset( &format, 0, sizeof( format ) );
	format.basic.formatTag = idWaveFile::FORMAT_PCM;
	format.basic.numChannels = 1;
	format.basic.bitsPerSample = 16;
	format.basic.samplesPerSec = SND_MIX_MIN_SAMPLE_RATE;
	format.basic.blockSize = format.basic.numChannels * format.basic.bitsPerSample / 8;
	format.basic.avgBytesPerSec = format.basic.samplesPerSec * format.basic.blockSize;

	assert( format.basic.blockSize == 2 );

	totalBufferSize = DEFAULT_NUM_SAMPLES * 2;

	short* defaultBuffer = ( short* )SoundSample_AllocBuffer( totalBufferSize, GetName() );
	for( int i = 0; i < DEFAULT_NUM_SAMPLES; i += 2 )
	{
		defaultBuffer[ i + 0 ] = SHRT_MIN;
		defaultBuffer[ i + 1 ] = SHRT_MAX;
	}

	buffers.SetNum( 1 );
	buffers[ 0 ].buffer = defaultBuffer;
	buffers[ 0 ].bufferSize = totalBufferSize;
	buffers[ 0 ].numSamples = DEFAULT_NUM_SAMPLES;

	playBegin = 0;
	playLength = DEFAULT_NUM_SAMPLES;
}

/*
========================
idSoundSample_Mixer::GetView

Only bytes in this one buffer may be exposed to the audio thread.
========================
*/
bool idSoundSample_Mixer::GetView( sndSampleView_t& view, const char** reason ) const
{
	memset( &view, 0, sizeof( view ) );
	if( reason != NULL )
	{
		*reason = !loaded ? "not loaded" : buffers.Num() != 1 ? "not one buffer" :
			buffers[ 0 ].buffer == NULL ? "null buffer" : buffers[ 0 ].bufferSize < 0 ? "negative buffer size" :
			( playBegin < 0 || playLength < 0 ) ? "negative play range" :
			( format.basic.numChannels != 1 && format.basic.numChannels != 2 ) ? "not mono or stereo" :
			format.basic.formatTag == idWaveFile::FORMAT_PCM ? "PCM is not 16 bit" :
			format.basic.formatTag != idWaveFile::FORMAT_ADPCM ? "unsupported format tag" :
			format.extra.adpcm.numCoef != 7 ? "ADPCM coefficient count is not 7" :
			( format.basic.blockSize == 0 || format.basic.blockSize > SHRT_MAX ) ? "ADPCM block bytes out of range" :
			"ADPCM block frames outside 4..128";
	}
	if( !loaded )
	{
		return false;
	}
	if( buffers.Num() != 1 || buffers[ 0 ].buffer == NULL || buffers[ 0 ].bufferSize < 0 ||
		playBegin < 0 || playLength < 0 || ( format.basic.numChannels != 1 && format.basic.numChannels != 2 ) )
	{
		return false;
	}
	view.rate = format.basic.samplesPerSec;
	view.channels = format.basic.numChannels;
	int64 wholeFrames;
	int64 offsetBytes;
	if( format.basic.formatTag == idWaveFile::FORMAT_PCM && format.basic.bitsPerSample == 16 )
	{
		view.format = SND_SAMPLE_PCM16;
		const int frameBytes = view.channels * ( int )sizeof( short );
		wholeFrames = buffers[ 0 ].bufferSize / frameBytes;
		offsetBytes = ( int64 )playBegin * frameBytes;
	}
	else if( format.basic.formatTag == idWaveFile::FORMAT_ADPCM && format.extra.adpcm.numCoef == 7 &&
		format.basic.blockSize > 0 && format.basic.blockSize <= SHRT_MAX &&
		format.extra.adpcm.samplesPerBlock >= 4 && format.extra.adpcm.samplesPerBlock <= SND_VOICE_ADPCM_FRAMES )
	{
		view.format = SND_SAMPLE_MSADPCM;
		view.blockBytes = format.basic.blockSize;
		view.blockFrames = format.extra.adpcm.samplesPerBlock;
		if( playBegin % view.blockFrames != 0 )
		{
			if( reason != NULL )
			{
				*reason = "ADPCM play begin is not a block boundary";
			}
			return false;	// the plain decoder accepts whole blocks only
		}
		wholeFrames = ( int64 )( buffers[ 0 ].bufferSize / view.blockBytes ) * view.blockFrames;
		offsetBytes = ( int64 )( playBegin / view.blockFrames ) * view.blockBytes;
		for( int i = 0; i < 7; i++ )
		{
			view.coef[ i ][ 0 ] = format.extra.adpcm.aCoef[ i ].coef1;
			view.coef[ i ][ 1 ] = format.extra.adpcm.aCoef[ i ].coef2;
		}
	}
	else
	{
		return false;
	}
	if( playBegin > wholeFrames || offsetBytes > buffers[ 0 ].bufferSize )
	{
		if( reason != NULL )
		{
			*reason = "play begin lies past the complete frames in the buffer";
		}
		return false;
	}
	view.data = ( const unsigned char* )buffers[ 0 ].buffer + ( size_t )offsetBytes;
	view.numFrames = ( int )Min( ( int64 )playLength, wholeFrames - playBegin );
	if( view.format == SND_SAMPLE_MSADPCM )
	{
		view.numFrames -= view.numFrames % view.blockFrames;
	}
	const bool valid = SndSample_ViewValid( view );
	if( reason != NULL )
	{
		*reason = valid ? NULL : ( view.rate < 1000 || view.rate > 192000 ) ? "rate outside 1000..192000 Hz" :
			"ADPCM padded block bytes or incomplete nibble pair";
	}
	return valid;
}

/*
========================
idSoundSample_Mixer::FreeData

Called before deleting the object and at the start of LoadResource()
========================
*/
void idSoundSample_Mixer::FreeData()
{
	if( buffers.Num() > 0 )
	{
#if defined( _DEBUG )
		soundSystemLocal.hardware.BeginSampleFree(); // uninterrupted stops, fence, frees
#endif
		soundSystemLocal.StopVoicesWithSample( ( idSoundSample* )this );
		soundSystemLocal.hardware.FenceSamples( GetName() );
#ifndef ID_RETAIL
		mixerPurgeCandidate = false;
#endif
		for( int i = 0; i < buffers.Num(); i++ )
		{
			SoundSample_FreeBuffer( buffers[ i ].buffer );
		}
		buffers.Clear();
#if defined( _DEBUG )
		soundSystemLocal.hardware.EndSampleFree();
#endif
	}
	amplitude.Clear();

	timestamp = FILE_NOT_FOUND_TIMESTAMP;
	memset( &format, 0, sizeof( format ) );
	loaded = false;
	totalBufferSize = 0;
	playBegin = 0;
	playLength = 0;
}

/*
========================
idSoundSample_Mixer::LoadAmplitude
========================
*/
bool idSoundSample_Mixer::LoadAmplitude( const idStr& name_ )
{
	amplitude.Clear();
	idFileLocal f( fileSystem->OpenFileRead( name_ ) );
	if( f == NULL )
	{
		return false;
	}
	const int len = f->Length();
	if( len <= 0 )
	{
		return false;
	}
	amplitude.SetNum( len );
	if( f->Read( amplitude.Ptr(), amplitude.Num() ) != len )
	{
		amplitude.Clear();
		return false;
	}
	return true;
}

/*
========================
idSoundSample_Mixer::GetAmplitude
========================
*/
float idSoundSample_Mixer::GetAmplitude( int timeMS ) const
{
	if( timeMS < 0 || timeMS > LengthInMsec() )
	{
		return 0.0f;
	}

	if( IsDefault() )
	{
		return 1.0f;
	}

	// RB: don't have amplitudes for the original Doom 3 so return 1.0 to avoid many missing lights
	if( fileSystem->IsDoom2004() )
	{
		return 1.0f;
	}

	int index = timeMS * 60 / 1000;
	if( index < 0 || index >= amplitude.Num() )
	{
		return 0.0f;
	}
	return ( float )amplitude[ index ] / 255.0f;
}

#endif // USE_SOUND_MIXER
