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
#ifndef __MX_CINEMATIC_AUDIO_H__
#define __MX_CINEMATIC_AUDIO_H__

#if !defined( _WIN32 ) && !defined( MX_NO_XAUDIO2 )
#define MX_NO_XAUDIO2 1
#endif

#if !defined( MX_NO_XAUDIO2 )

#include "../XAudio2/XA2_CinematicAudio.h"
typedef CinematicAudio_XAudio2 CinematicAudio_Mixer;

inline void CinematicAudio_Mixer_ShutdownAll()
{
	CinematicAudio_XAudio2_ShutdownAll();
}

#else

#include "../CinematicAudio.h"

class CinematicAudio_Mixer : public CinematicAudio
{
public:
	CinematicAudio_Mixer();
	virtual ~CinematicAudio_Mixer();
	virtual void InitAudio( void* audioContext );
	virtual void PlayAudio( uint8_t* data, int size );
	virtual void ResetAudio();
	virtual void ShutdownAudio();

private:
	uint32						devId;
	uint16						audioFormat;
	uint8						silenceByte;
	int							sampleRate;
	int							channels;
	idList< uint8_t, TAG_AUDIO > mixBuffer;
};

void CinematicAudio_Mixer_ShutdownAll();

#endif // !MX_NO_XAUDIO2

#endif // __MX_CINEMATIC_AUDIO_H__
