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

#ifndef __SYS_CMDS_H__
#define __SYS_CMDS_H__

void	D_DrawDebugLines();

#if defined( USE_SOUND_MIXER )
namespace ImGuiTools
{
	// puncho - DLE2d (R-DLE-2): forward-declared so this header needs no include; the full enum is in
	// tools/imgui/soundeditor/SoundEditor.h, which every definition and call site includes
	// puncho - DLE2e (R-DLE-2): the fixed int type must match that definition, so both name the same enum
	enum ESoundCloseResult : int;
} // namespace ImGuiTools

// puncho - DLE2d (R-DLE-2): the one sound-editor close (AXDLES4-2); the editSounds toggle and the panel's
// window X run it with false, the 2e/2f/2g forced exits from Game_local with true
ImGuiTools::ESoundCloseResult	SoundEditorCloseSession( bool forced );

// puncho - DLE r2 (AXDLEB-16): the ordinary close on the way to another tool (an EDLERequest: the light or AF editor);
// a dirty draft keeps the session, which remembers the destination and completes it once every scope resolves
ImGuiTools::ESoundCloseResult	SoundEditorCloseFor( int request );

// puncho - DLE r2 (AXDLEB-16): the editor's completion of a resolved request: the clean close, then the tool asked for
void							SoundEditorCompleteRequest( int request );
#endif // USE_SOUND_MIXER

#endif /* !__SYS_CMDS_H__ */
