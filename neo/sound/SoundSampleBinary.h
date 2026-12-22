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
#ifndef __SOUNDSAMPLEBINARY_H__
#define __SOUNDSAMPLEBINARY_H__

#include "WaveFile.h"

// "mzrt" magic for generated .idwav sound samples
static constexpr uint32 SOUND_MAGIC_IDMSA = 0x6D7A7274;

struct soundSampleBuffer_t
{
	void*	buffer;
	int		bufferSize;
	int		numSamples;
};

void*	SoundSample_AllocBuffer( int size, const char* name );
void	SoundSample_FreeBuffer( void* p );

bool	SoundSample_WriteGenerated( idFile* fileOut,
									ID_TIME_T timestamp,
									bool loaded,
									int playBegin,
									int playLength,
									idWaveFile::waveFmt_t& format,
									const idList< byte, TAG_AMPLITUDE >& amplitude,
									int totalBufferSize,
									const idList< soundSampleBuffer_t, TAG_AUDIO >& buffers );

bool	SoundSample_ReadGenerated( idFile* fileIn,
								   const char* sampleName,
								   ID_TIME_T& timestamp,
								   bool& loaded,
								   int& playBegin,
								   int& playLength,
								   idWaveFile::waveFmt_t& format,
								   idList< byte, TAG_AMPLITUDE >& amplitude,
								   int& totalBufferSize,
								   idList< soundSampleBuffer_t, TAG_AUDIO >& buffers );

#endif // __SOUNDSAMPLEBINARY_H__
