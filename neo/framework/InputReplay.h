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

===========================================================================
*/

#ifndef __INPUT_REPLAY_H__
#define __INPUT_REPLAY_H__

class usercmd_t;

// Frame and map lifecycle hooks
void		InputReplay_BeginFrame( bool mapSpawned, bool pauseGame );
void		InputReplay_EndFrame( uint64 frameWallUs, uint64 gameUs, uint64 frontendUs, uint64 backendUs, uint64 gpuUs, uint64 syncUs, uint64 soundUs );
void		InputReplay_OnMapUnload();
void		InputReplay_OnMapLoaded();
void		InputReplay_Shutdown();
void		InputReplay_OnConsolePrint( const char* cleanMsg );
void		InputReplay_OnOptickStateChange( bool began, const char* capName, const char* relPath, int firstOrLastFrame );

// Query and per-tic input hooks (called on main thread in idCommonLocal::Frame)
bool		InputReplay_IsRecording();
bool		InputReplay_IsPlaying();
bool		InputReplay_IsBenchUncapped();
void		InputReplay_ObserveSubmittedCmd( const usercmd_t& cmd );
void		InputReplay_RecordTic( const usercmd_t& cmd, int ticGameFrame );
bool		InputReplay_NextReplayTic( usercmd_t& outCmd, int ticGameFrame );

// Per-frame Optick tag accessors (used when USE_OPTICK is enabled)
const char*	InputReplay_GetOptickMode();
int			InputReplay_GetOptickTic();
int			InputReplay_GetOptickGameMs();
bool		InputReplay_ConsumeOptickMark( char* outBuf, int outBufSize );

#endif // __INPUT_REPLAY_H__
