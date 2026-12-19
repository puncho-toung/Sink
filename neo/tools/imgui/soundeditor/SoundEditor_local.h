/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2015 Daniel Gibson
Copyright (C) 2016-2023 Robert Beckebans

This file is part of the Doom 3 GPL Source Code ("Doom 3 Source Code").

Doom 3 Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#ifndef __SOUNDEDITOR_LOCAL_H__
#define __SOUNDEDITOR_LOCAL_H__

#if defined( USE_SOUND_MIXER )

#include "SoundEditor.h"

namespace ImGuiTools
{

extern const char* const dleEditableKeys[ 11 ];

inline bool DleHasHandle( const dleSpeakerHandle_t& h )
{
	return h.worldEpoch != 0 || h.spawnId != 0;
}

inline bool DleSameHandle( const dleSpeakerHandle_t& a, const dleSpeakerHandle_t& b )
{
	return a.worldEpoch == b.worldEpoch && a.spawnId == b.spawnId;
}

} // namespace ImGuiTools

#endif // USE_SOUND_MIXER

#endif // __SOUNDEDITOR_LOCAL_H__
