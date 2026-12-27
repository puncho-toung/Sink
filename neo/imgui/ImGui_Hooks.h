/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2015 Daniel Gibson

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

#ifndef NEO_IMGUI_IMGUI_HOOKS_H_
#define NEO_IMGUI_IMGUI_HOOKS_H_

#include "../sys/sys_public.h"


namespace ImGuiHook
{

bool	Init( int windowWidth, int windowHeight );

bool	IsInitialized();

// tell imgui that the (game) window size has changed
void	NotifyDisplaySizeChanged( int width, int height );

// inject a sys event (keyboard, mouse, unicode character)
bool	InjectSysEvent( const sysEvent_t* keyEvent );

// inject the current mouse wheel delta for scrolling
bool	InjectMouseWheel( int delta );

// call this once per frame *before* calling ImGui::* commands to draw widgets etc
// (but ideally after getting all new events)
void	NewFrame();

// call this to enable custom ImGui windows which are not editors
bool	IsReadyToRender();

// call this once per frame (at the end) - it'll render all ImGui::* commands
// since NewFrame()
void	Render();

void	Destroy();

bool	RightMouseActive();

// D5: forget held mouse buttons, the wheel and every key level ImGui holds, without touching
// the game's usercmd state; for input routing changes (the light editor's mode switch)
void	ResetInputLatches();

// System Options panel: forget where the mouse was and ignore the buttons held now until they are released; the
// panel opens on a press, which would otherwise count as a click at the place the mouse had when ImGui last saw it
void	ForgetMouse();

// counts the contexts Init made: a renderer restart destroys ImGui and makes a new one, maybe at the same address
int		ContextGeneration();

// true while ImGui is initialized and drawing its own software mouse cursor
bool	DrawsMouseCursor();

} //namespace ImGuiHook


#endif /* NEO_IMGUI_IMGUI_HOOKS_H_ */
