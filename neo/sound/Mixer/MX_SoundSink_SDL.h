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
// SDL2 audio sink for the engine's software mixer (Linux / non-XAudio2 platforms).
#ifndef __MX_SOUNDSINK_SDL_H__
#define __MX_SOUNDSINK_SDL_H__

#if defined( USE_SOUND_MIXER ) && defined( MX_NO_XAUDIO2 )

#include <atomic>
#include "../snd_mixer.h"

class idSoundHardware_Mixer;

class idSoundSink_SDL
{
public:
						idSoundSink_SDL();
						~idSoundSink_SDL();

	bool				Open( idSoundHardware_Mixer* owner );
	void				Close();
	bool				IsOpen() const { return devId != 0; }
	int					OutputChannels() const { return outputChannels; }
	int					ChannelMask() const { return channelMask; }
	bool				Lost();
	void				SetMasterVolume( float volume );
	int					LatencyFrames() const;
	static void			ListDevices( const idCmdArgs& args );

	void				ResetClosing() { closing.store( SND_MIX_CLOSE_NONE, std::memory_order_seq_cst ); }
	void				MarkClosing() { closing.store( SND_MIX_CLOSE_CLAIMED, std::memory_order_seq_cst ); }
	unsigned int		Closing() const { return closing.load( std::memory_order_seq_cst ); }

	struct glitches_t
	{
		unsigned int	device;
		unsigned int	shortPasses;
		unsigned int	refused;
		unsigned int	errors;
		unsigned int	Total() const { return device + shortPasses + refused + errors; }
	};
	void				Glitches( glitches_t& out ) const;

	// Invoked from the SDL audio callback trampoline in MX_SoundSink_SDL.cpp.
	static void			AudioCallback( void* userdata, unsigned char* stream, int len );

private:
	idSoundHardware_Mixer*		owner;
	unsigned int				devId;			// SDL_AudioDeviceID (0 when closed)
	int							outputChannels;
	int							channelMask;
	int							haveSamples;
	bool						classicInitialized;
	std::atomic<bool>			lost;
	std::atomic<float>			masterVolume;
	std::atomic<unsigned int>	closing;

	// Audio-thread-only residual staging buffer bridging 441-frame SND_MIX_BLOCK pulls to SDL callback lengths.
	float						residual[ SND_MIX_BLOCK * SND_MIX_MAX_OUT ];
	int							residualPos;
	int							residualAvail;
	int							closingFramesLeft;
	bool						closingPendingPlay;
	std::atomic<int>			latencyResidual;
};

#endif // USE_SOUND_MIXER && MX_NO_XAUDIO2
#endif // __MX_SOUNDSINK_SDL_H__
