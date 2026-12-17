/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2016 Daniel Gibson
Copyright (C) 2022 Stephen Pridham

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

#include "../imgui/BFGimgui.h"
#include "../idlib/CmdArgs.h"

#include "afeditor/AfEditor.h"
#include "lighteditor/LightEditor.h"
#include "FxVolumeEditor.h"

#if defined( USE_SOUND_MIXER )
#include "soundeditor/SoundEditor.h"	// puncho - DLE2d (R-DLE-2): the in-game sound editor panel
#endif


extern idCVar g_editEntityMode;

static bool releaseMouse = false;


namespace ImGuiTools
{

void SetReleaseToolMouse( bool doRelease )
{
	releaseMouse = doRelease;
}

bool AreEditorsActive()
{
	// FIXME: this is not exactly clean and must be changed if we ever support game dlls
	return g_editEntityMode.GetInteger() > 0 || com_editors != 0 || FxVolumeEditor::Instance().IsShown();
}

bool ReleaseMouseForTools()
{
	// RB: ignore everything as long right mouse button is pressed
	return AreEditorsActive() && releaseMouse && !ImGuiHook::RightMouseActive();
}

void DrawToolWindows()
{
	if( !AreEditorsActive() )
	{
		return;
	}

	if( LightEditor::Instance().IsShown() )
	{
		LightEditor::Instance().Draw();
	}
	else if( AfEditor::Instance().IsShown() )
	{
		AfEditor::Instance().Draw();
	}
#if defined( USE_SOUND_MIXER )
	else if( SoundEditor::Instance().IsSessionOpen() )
	{
		// puncho - DLE2d (R-DLE-2): the sound panel draws with its session; its window X posts editSounds
		SoundEditor::Instance().Draw();
	}
#endif

	if( FxVolumeEditor::Instance().IsShown() )
	{
		FxVolumeEditor::Instance().Draw();
	}
}

void LightEditorInit( const idDict* dict, idEntity* ent )
{
	if( dict == NULL || ent == NULL )
	{
		return;
	}

	// NOTE: we can't access idEntity (it's just a declaration), because it should
	// be game/mod specific. but we can at least check the spawnclass from the dict.
	idassert( idStr::Icmp( dict->GetString( "spawnclass" ), "idLight" ) == 0
			  && "LightEditorInit() must only be called with light entities or NULL!" );


	LightEditor::Instance().ShowIt( true );

	// plan 3.8: easy mode keeps the grabbed mouse, the panel takes the cursor
	SetReleaseToolMouse( !LightEditor::Instance().EasyModeActive() );

	LightEditor::ReInit( dict, ent );
}

bool EasyModeActive()
{
#if defined( USE_SOUND_MIXER )
	// puncho - DLE2e (R-DLE-2): the mask now serves both editors; while the sound session is open a world
	// click must not fire or use (movement stays), so the sound panel joins the light editor's mask
	if( SoundEditor::Instance().IsSessionOpen() )
	{
		return true;
	}
#endif
	return LightEditor::Instance().EasyModeActive();
}

bool ToolWantsViewLock()
{
#if defined( USE_SOUND_MIXER )
	if( SoundEditor::Instance().WantsViewLock() )
	{
		return true;
	}
#endif
	return LightEditor::Instance().WantsViewLock();
}

bool ToolAllowsMoveWhileReleased()
{
#if defined( USE_SOUND_MIXER )
	if( SoundEditor::Instance().AllowsMoveWhileReleased() )
	{
		return true;
	}
#endif
	return false;
}

bool ToolSwallowsUsercmdKey( int keyNum, bool ctrlDown )
{
#if defined( USE_SOUND_MIXER )
	if( SoundEditor::Instance().ShouldSuppressUsercmdKey( keyNum, ctrlDown ) )
	{
		return true;
	}
#endif
	return false;
}

bool ToolKeyEvent( int keyNum, bool down )
{
	if( keyNum < 0 || keyNum >= K_LAST_KEY )
	{
		return false;
	}
#if defined( USE_SOUND_MIXER )
	if( SoundEditor::Instance().KeyEvent( keyNum, down ) )
	{
		return true;
	}
#endif
	return LightEditor::Instance().KeyEvent( keyNum, down );
}

void RunToolFrame()
{
	LightEditor::Instance().RunFrame();
#if defined( USE_SOUND_MIXER )
	//puncho - DLE r2 (AXDLEB-1): the sound editor's commands run in the game tic (SoundEditor::RunTic), which a sound
	// session reaches; this frame hook runs only for the light editor
#endif
}

#if defined( USE_SOUND_MIXER )
//puncho - DLE r2 (AXDLEB-17): the cursor release as the tools layer holds it, for the sound session to restore
bool ReleaseToolMouseState()
{
	return releaseMouse;
}
#endif

bool LightEditorIsOpen()
{
	return LightEditor::Instance().IsOpen();
}

void LightEditorOpen()
{
	LightEditor::Instance().Open();
}

void LightEditorClose()
{
	LightEditor::Instance().Close();
}

void LightEditorDeselect()
{
	LightEditor::Instance().Deselect( false );
}

void LightEditorEntityRemoved( idEntity* ent )
{
	LightEditor::Instance().EntityRemoved( ent );
}

void AfEditorInit()
{
	AfEditor::Instance().ShowIt( true );
	SetReleaseToolMouse( true );
}

void Cmd_EditFxVolumes_f( const idCmdArgs& args )
{
	( void )args;
	const bool show = !FxVolumeEditor::Instance().IsShown();
	FxVolumeEditor::Instance().ShowIt( show );
}

void FxVolumeEditorClose()
{
	FxVolumeEditor::Instance().Close();
}

} //namespace ImGuiTools
