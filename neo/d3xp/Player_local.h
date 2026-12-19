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

#ifndef __PLAYER_LOCAL_H__
#define __PLAYER_LOCAL_H__

#include "PredictedValue_impl.h"

extern idCVar flashlight_batteryDrainTimeMS;
extern idCVar g_demoMode;

extern const idEventDef EV_Player_StopFxFov;
extern const idEventDef EV_Player_StopAudioLog;

bool PlayerFeedsListener( const idPlayer* player );

// how many units to raise spectator above default view height so it's in the head of someone
inline constexpr int SPECTATE_RAISE = 25;

// minimum speed to bob and play run/walk animations at
inline constexpr float MIN_BOB_SPEED = 5.0f;

// Special team used for spectators that we ONLY store on lobby.  The local team property on player remains as 0 or 1.
inline constexpr float LOBBY_SPECTATE_TEAM_FOR_VOICE_CHAT = 2;

#endif // !__PLAYER_LOCAL_H__
