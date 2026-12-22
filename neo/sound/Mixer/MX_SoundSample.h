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
#ifndef __MX_SOUNDSAMPLE_H__
#define __MX_SOUNDSAMPLE_H__

#include "../SoundSampleBinary.h"
#include "../snd_voice.h"

static constexpr int SND_MIX_MIN_SAMPLE_RATE = 1000;

/*
================================================
idSoundSample_Mixer
================================================
*/
class idSampleInfo;
class idSoundSample_Mixer
{
public:
	typedef soundSampleBuffer_t sampleBuffer_t;
	typedef soundSampleBuffer_t buffer_t;

	idSoundSample_Mixer();
	virtual ~idSoundSample_Mixer();
	int lastUseLoad = 0;

	// Loads and initializes the resource based on the name.
	virtual void	 LoadResource();

	void			SetName( const char* n )
	{
		name = n;
	}
	const char* 	GetName() const
	{
		return name;
	}
	ID_TIME_T		GetTimestamp() const
	{
		return timestamp;
	}

	// turns it into a beep
	void			MakeDefault();

	// frees all data
	void			FreeData();

	// A bounded, immutable view; reads no sample bytes.
	bool			GetView( sndSampleView_t& view, const char** reason = NULL ) const;
	bool			MarkNoiseWarning() const
	{
		const bool first = !noiseWarned;
		noiseWarned = true;
		return first;
	}
#ifndef ID_RETAIL
	bool			WasMixerPurgeCandidate() const
	{
		return mixerPurgeCandidate;
	}
	void			SetMixerPurgeCandidate( bool candidate )
	{
		mixerPurgeCandidate = candidate;
	}
#endif

	int				LengthInMsec() const
	{
		return SamplesToMsec( NumSamples(), SampleRate() );
	}
	int				SampleRate() const
	{
		return format.basic.samplesPerSec;
	}
	int				NumSamples() const
	{
		return playLength;
	}
	int				NumChannels() const
	{
		return format.basic.numChannels;
	}
	int				BufferSize() const
	{
		return totalBufferSize;
	}
	int				NumBuffers() const
	{
		return buffers.Num();
	}
	const sampleBuffer_t* GetBuffer( int index = 0 ) const
	{
		return ( index >= 0 && index < buffers.Num() ) ? &buffers[ index ] : NULL;
	}

	bool			IsCompressed() const
	{
		return ( format.basic.formatTag != idWaveFile::FORMAT_PCM );
	}

	bool			IsDefault() const
	{
		return timestamp == FILE_NOT_FOUND_TIMESTAMP;
	}
	bool			IsLoaded() const
	{
		return loaded;
	}

	void			SetNeverPurge()
	{
		neverPurge = true;
	}
	bool			GetNeverPurge() const
	{
		return neverPurge;
	}

	void			SetLevelLoadReferenced()
	{
		levelLoadReferenced = true;
	}
	void			ResetLevelLoadReferenced()
	{
		levelLoadReferenced = false;
	}
	bool			GetLevelLoadReferenced() const
	{
		return levelLoadReferenced;
	}

	int				GetLastPlayedTime() const
	{
		return lastPlayedTime;
	}
	void			SetLastPlayedTime( int t )
	{
		lastPlayedTime = t;
	}

	float			GetAmplitude( int timeMS ) const;

protected:
	friend class idSoundHardware_Mixer;
	friend class idSoundVoice_Mixer;

	bool			LoadWav( const idStr& name );
	bool			LoadOgg( const idStr& name );
	bool			LoadAmplitude( const idStr& name );
	void			WriteAllSamples( const idStr& sampleName );
	bool			LoadGeneratedSample( const idStr& name );
	void			WriteGeneratedSample( idFile* fileOut );

	idStr			name;

	ID_TIME_T		timestamp;
	bool			loaded;

	bool			neverPurge;
	bool			levelLoadReferenced;
	bool			usesMapHeap;

	uint32			lastPlayedTime;

	int				totalBufferSize;	// total size of all the buffers
	idList<sampleBuffer_t, TAG_AUDIO> buffers;

	int				playBegin;
	int				playLength;

	idWaveFile::waveFmt_t	format;

	idList<byte, TAG_AMPLITUDE> amplitude;

#ifndef ID_RETAIL
	bool			mixerPurgeCandidate = false; // diagnostic mark, cleared only by the free or the test
#endif
	mutable bool	noiseWarned = false; // once per sample object, main thread only
};

/*
================================================
idSoundSample

This reverse-inheritance purportedly makes working on
multiple platforms easier.
================================================
*/
class idSoundSample : public idSoundSample_Mixer
{
public:
};

#endif // __MX_SOUNDSAMPLE_H__
