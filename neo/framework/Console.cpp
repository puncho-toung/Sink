/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2017-2024 Robert Beckebans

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

#include "Console_local.h"
#include "Common_local.h"
#include "imgui_internal.h"

#include <stdio.h>

static idConsoleLocal localConsole;
idConsole* console = &localConsole;

idCVar idConsoleLocal::con_speed( "con_speed", "3", CVAR_SYSTEM, "speed at which the console moves up and down" );
idCVar idConsoleLocal::con_notifyTime( "con_notifyTime", "3", CVAR_SYSTEM, "time messages are displayed onscreen when console is pulled up" );
#ifdef DEBUG
	idCVar idConsoleLocal::con_noPrint( "con_noPrint", "0", CVAR_BOOL | CVAR_SYSTEM | CVAR_NOCHEAT, "print on the console but not onscreen when console is pulled up" );
#else
	idCVar idConsoleLocal::con_noPrint( "con_noPrint", "1", CVAR_BOOL | CVAR_SYSTEM | CVAR_NOCHEAT, "print on the console but not onscreen when console is pulled up" );
#endif
idCVar idConsoleLocal::con_heightFrac( "con_heightFrac", "0.75", CVAR_SYSTEM | CVAR_FLOAT | CVAR_ARCHIVE, "default height fraction of the dev console (0.20 - 0.95)", 0.20f, 0.95f );
idCVar idConsoleLocal::con_fontScale( "con_fontScale", "1.0", CVAR_SYSTEM | CVAR_FLOAT | CVAR_ARCHIVE, "font scale multiplier for the dev console (0.75 - 2.0)", 0.75f, 2.0f );
idCVar idConsoleLocal::con_maxHistoryMB( "con_maxHistoryMB", "64", CVAR_SYSTEM | CVAR_INTEGER | CVAR_ARCHIVE, "maximum session log history retained in MB (4 - 512)", 4.0f, 512.0f );
idCVar idConsoleLocal::con_legacyDraw( "con_legacyDraw", "0", CVAR_SYSTEM | CVAR_BOOL, "use legacy virtual-screen console renderer" );
idCVar idConsoleLocal::con_completionPopup( "con_completionPopup", "1", CVAR_SYSTEM | CVAR_BOOL | CVAR_ARCHIVE, "show live autocomplete popup while typing in the dev console" );
idCVar idConsoleLocal::con_completionMaxRows( "con_completionMaxRows", "10", CVAR_SYSTEM | CVAR_INTEGER | CVAR_ARCHIVE, "maximum visible rows in the console completion popup (4 - 20)", 4.0f, 20.0f );

//=========================================================================

/*
==============
Con_Clear_f
==============
*/
static void Con_Clear_f( const idCmdArgs& args )
{
	localConsole.Clear();
}

/*
==============
Con_Dump_f
==============
*/
static void Con_Dump_f( const idCmdArgs& args )
{
	bool viewOnly = false;
	idStr prefix = "condump";

	int argIdx = 1;
	if( args.Argc() > argIdx && idStr::Icmp( args.Argv( argIdx ), "-view" ) == 0 )
	{
		viewOnly = true;
		argIdx++;
	}

	if( args.Argc() > argIdx + 1 )
	{
		common->Printf( "usage: conDump [-view] [tag]\n" );
		return;
	}

	if( args.Argc() == argIdx + 1 && args.Argv( argIdx )[ 0 ] != '\0' )
	{
		prefix = args.Argv( argIdx );
		prefix.StripFileExtension();
	}

	const idStr fileName = FS_BuildDebugFilePath( "console", prefix.c_str(), "txt", true, "fs_savepath" );
	localConsole.Dump( fileName.c_str(), viewOnly );
}

/*
==============
idConsoleLocal::UseImGuiConsole
==============
*/
bool idConsoleLocal::UseImGuiConsole() const
{
	return !con_legacyDraw.GetBool() && ImGuiHook::IsInitialized();
}

/*
==============
idConsoleLocal::GetMaxHistoryBytes
==============
*/
size_t idConsoleLocal::GetMaxHistoryBytes() const
{
	const int mb = idMath::ClampInt( 4, 512, con_maxHistoryMB.GetInteger() );
	return ( size_t )mb * 1024ULL * 1024ULL;
}

/*
==============
idConsoleLocal::SetToast
==============
*/
void idConsoleLocal::SetToast( const char* msg, bool isError )
{
	toastMsg = ( msg != NULL ) ? msg : "";
	toastIsError = isError;
	toastExpireMs = Sys_Milliseconds() + 4000;
}

/*
==============
idConsoleLocal::NotifyShellMouseLeave
==============
*/
void idConsoleLocal::NotifyShellMouseLeave()
{
	if( game != NULL && ( game->Shell_IsActive() || game->IsPDAOpen() ) )
	{
		sysEvent_t leaveEv = {};
		leaveEv.evType = SE_MOUSE_LEAVE;
		commonLocal.MenuEvent( &leaveEv );
	}
}

/*
==============
idConsoleLocal::GetLastImGuiDrawMicroSec
==============
*/
uint64 idConsoleLocal::GetLastImGuiDrawMicroSec() const
{
	return lastImGuiDrawUs.load( std::memory_order_relaxed );
}

/*
==============
idConsoleLocal::PublishUiSnapshot
Main thread ONLY. Builds the UI snapshot outside consoleMutex and publishes under lock.
==============
*/
void idConsoleLocal::PublishUiSnapshot()
{
	const bool overstrike = idKeyInput::GetOverstrikeMode();
	inputController.BuildSnapshot( consoleField, overstrike, stagingSnapshot );
	stagingSnapshot.publishSerial = ++nextPublishSerial;
	{
		idScopedCriticalSection lock( consoleMutex );
		uiSnapshot.CopyFrom( stagingSnapshot );
	}
	lastPublishedOverstrike = overstrike;
}

/*
==============
idConsoleLocal::ExecuteInputLine
Main thread ONLY. Echoes, submits, records history, resets input state, and publishes snapshot.
==============
*/
void idConsoleLocal::ExecuteInputLine()
{
	common->Printf( "]%s\n", consoleField.GetBuffer() );

	cmdSystem->BufferCommandText( CMD_EXEC_APPEND, consoleField.GetBuffer() );	// valid command
	cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "\n" );

	// copy line to history buffer
	if( consoleField.GetBuffer()[ 0 ] != '\n' && consoleField.GetBuffer()[ 0 ] != '\0' )
	{
		consoleHistory.AddToHistory( consoleField.GetBuffer() );
	}
	else
	{
		consoleHistory.ResetNavigation();
	}

	consoleField.Clear();
	inputController.Reset();
	if( !UseImGuiConsole() && LINE_WIDTH > 0 )
	{
		consoleField.SetWidthInChars( LINE_WIDTH );
		lastAppliedInputCols = LINE_WIDTH;
	}
	PublishUiSnapshot();
	autoScroll = true;
	pendingJumpBottom = true;

	const bool captureToImage = false;
	common->UpdateScreen( captureToImage );	// force an update, because the command may take some time
}

/*
==============
idConsoleLocal::ClearLogBuffer
Thread-safe log ring + session view clear (does not touch main-thread inputController/consoleField).
==============
*/
void idConsoleLocal::ClearLogBuffer()
{
	{
		idScopedCriticalSection lock( consoleMutex );
		for( int i = 0 ; i < CON_TEXTSIZE ; i++ )
		{
			text[i] = ( idStr::ColorIndex( C_COLOR_WHITE ) << 8 ) | ' ';
		}
		Bottom();		// go to end
		sessionLog.ClearView();
		legacyTextDirty = false;
	}
	autoScroll = true;
	pendingJumpBottom = true;
}

/*
==============
idConsoleLocal::ServiceMainThreadActions
==============
*/
void idConsoleLocal::ServiceMainThreadActions()
{
	// Clear per-frame draw timer at main-thread frame start so closed frames report 0.
	lastImGuiDrawUs.store( 0, std::memory_order_relaxed );

	const bool useImGui = UseImGuiConsole();
	imguiConsoleActive.store( useImGui, std::memory_order_relaxed );

	if( con_maxHistoryMB.IsModified() )
	{
		con_maxHistoryMB.ClearModified();
		const size_t maxBytes = GetMaxHistoryBytes();
		idScopedCriticalSection lock( consoleMutex );
		sessionLog.EnforceBudget( maxBytes );
		if( !keyCatching || !useImGui )
		{
			wrapCache.Shutdown();
		}
	}

	bool needPublish = false;

	if( !useImGui )
	{
		if( saveModal.IsOpen() )
		{
			saveModal.Close();
		}
		if( LINE_WIDTH > 0 && lastAppliedInputCols != LINE_WIDTH )
		{
			consoleField.SetWidthInChars( LINE_WIDTH );
			lastAppliedInputCols = LINE_WIDTH;
			needPublish = true;
		}
		pendingPageScroll = 0;
	}

	bool doOpenModal = false;
	bool doOpenModalWarnOnly = false;
	bool doInputReset = false;
	bool doClipboard = false;
	idStr clipText;
	bool doSaveHeight = false;
	float heightVal = 0.75f;
	bool doSaveFontScale = false;
	float fontScaleVal = 1.0f;
	conUiIntents_t drained;
	Con_ClearUiIntents( drained );

	{
		idScopedCriticalSection lock( consoleMutex );
		if( pendingOpenSaveModal )
		{
			doOpenModal = true;
			doOpenModalWarnOnly = pendingOpenSaveModalWarnOnly;
			pendingOpenSaveModal = false;
			pendingOpenSaveModalWarnOnly = false;
		}
		if( pendingInputReset )
		{
			doInputReset = true;
			pendingInputReset = false;
		}
		if( pendingClipboardValid )
		{
			doClipboard = true;
			clipText = pendingClipboardText;
			pendingClipboardText.Clear();
			pendingClipboardValid = false;
		}
		if( pendingHeightFracSave )
		{
			doSaveHeight = true;
			heightVal = pendingHeightFracValue;
			pendingHeightFracSave = false;
		}
		if( pendingFontScaleSave )
		{
			doSaveFontScale = true;
			fontScaleVal = pendingFontScaleValue;
			pendingFontScaleSave = false;
		}
		drained = uiIntents;
		uiIntents.ResetOneShot();
	}

	if( doClipboard )
	{
		Sys_SetClipboardData( clipText.c_str() );
	}
	if( doSaveHeight )
	{
		con_heightFrac.SetFloat( heightVal );
	}
	if( doSaveFontScale )
	{
		con_fontScale.SetFloat( fontScaleVal );
		liveFontScalePending.store( false, std::memory_order_relaxed );
	}
	if( doOpenModal && keyCatching && UseImGuiConsole() )
	{
		swallowNextGraveChar = false;
		inputController.DismissPopup();
		needPublish = true;
		saveModal.Open( doOpenModalWarnOnly );
	}

	if( drained.inputVisibleCols > 0 && UseImGuiConsole() )
	{
		const int clampedCols = idMath::ClampInt( 1, MAX_EDIT_LINE, drained.inputVisibleCols );
		if( clampedCols != lastAppliedInputCols )
		{
			consoleField.SetWidthInChars( clampedCols );
			lastAppliedInputCols = clampedCols;
			needPublish = true;
		}
	}

	if( doInputReset )
	{
		inputController.Reset();
		needPublish = true;
	}
	else if( keyCatching && drained.clickInputValid )
	{
		inputController.Reset();
		consoleField.ClearAutoComplete();
		const char* liveBuf = consoleField.GetBuffer();
		const int postClearLen = ( int )strlen( liveBuf );
		const int snappedByte = Con_Utf8SnapToBoundary( liveBuf, postClearLen, idMath::ClampInt( 0, postClearLen, drained.clickInputByte ) );
		consoleField.SetCursor( snappedByte );
		needPublish = true;
	}
	else if( keyCatching && drained.acceptCandidateIdx >= 0 )
	{
		if( drained.targetPublishSerial == nextPublishSerial )
		{
			inputController.ApplyMouseAccept( drained.acceptCandidateIdx, consoleField, consoleHistory, con_completionPopup.GetBool() );
			needPublish = true;
		}
	}
	else if( drained.dismissPopup )
	{
		if( drained.targetPublishSerial == nextPublishSerial )
		{
			inputController.DismissPopup();
			needPublish = true;
		}
	}

	if( ( !UseImGuiConsole() || !con_completionPopup.GetBool() ) && inputController.GetPopupMode() == POPUP_PASSIVE )
	{
		inputController.DismissPopup();
		needPublish = true;
	}

	if( keyCatching && idKeyInput::GetOverstrikeMode() != lastPublishedOverstrike )
	{
		needPublish = true;
	}

	if( needPublish )
	{
		PublishUiSnapshot();
	}

	consoleHistory.FlushIfDirty( false );
}

/*
==============
idConsoleLocal::Init
==============
*/
void idConsoleLocal::Init()
{
	keyCatching = false;

	LOCALSAFE_LEFT		= 0;
	LOCALSAFE_RIGHT		= SCREEN_WIDTH - LOCALSAFE_LEFT;
	LOCALSAFE_TOP		= 24;
	LOCALSAFE_BOTTOM	= SCREEN_HEIGHT - LOCALSAFE_TOP;
	LOCALSAFE_WIDTH		= LOCALSAFE_RIGHT - LOCALSAFE_LEFT;
	LOCALSAFE_HEIGHT	= LOCALSAFE_BOTTOM - LOCALSAFE_TOP;

	LINE_WIDTH = ( ( LOCALSAFE_WIDTH / SMALLCHAR_WIDTH ) - 2 );
	TOTAL_LINES = ( CON_TEXTSIZE / LINE_WIDTH );

	lastKeyEvent = -1;
	nextKeyEvent = CONSOLE_FIRSTREPEAT;

	filterWarnHitchOnly = false;
	wordWrap = true;
	autoScroll = true;
	pendingPageScroll = 0;
	pendingJumpTop = false;
	pendingJumpBottom = false;
	mouseX = 0.0f;
	mouseY = 0.0f;
	mouseSeen = false;
	swallowNextGraveChar = false;
	draggingBorder = false;
	draggingFontSlider = false;
	liveFontScalePending.store( false, std::memory_order_relaxed );
	liveFontScale = 1.0f;
	compactOpen = false;
	isShutdown = false;
	lastImGuiContextGen = -1;
	lastImGuiDrawUs.store( 0, std::memory_order_relaxed );
	lastTotalVisualRows = 0;
	pausedAtSeq = 0;
	pausedAtWarnHitchCount = 0;
	contextMenuLineSeq = 0;
	rowContextMenuOpen.store( false, std::memory_order_relaxed );
	lastPublishedOverstrike = false;
	nextPublishSerial = 0;
	lastPopupScrollSerial = 0;
	lastAppliedInputCols = LINE_WIDTH;
	lastSentInputVisibleCols = 0;
	cachedVerBannerFont = NULL;
	cachedVerBannerFontSize = 0.0f;
	cachedVerBannerW = 0.0f;
	imguiConsoleActive.store( false, std::memory_order_relaxed );
	legacyDrawRowsScratch.Clear();
	inputController.Reset();
	stagingSnapshot.Clear();
	drawSnapshot.Clear();
	{
		idScopedCriticalSection lock( consoleMutex );
		legacyTextDirty = false;
		uiSnapshot.Clear();
		Con_ClearUiIntents( uiIntents );
	}
	pendingOpenSaveModal = false;
	pendingOpenSaveModalWarnOnly = false;
	pendingInputReset = false;
	pendingClipboardValid = false;
	pendingClipboardText.Clear();
	pendingHeightFracSave = false;
	pendingHeightFracValue = 0.75f;
	pendingFontScaleSave = false;
	pendingFontScaleValue = 1.0f;
	toastMsg.Clear();
	toastExpireMs = 0;
	toastIsError = false;

	memset( fpsPreviousTimes, 0, sizeof( fpsPreviousTimes ) );
	memset( fpsPreviousCpuUsage, 0, sizeof( fpsPreviousCpuUsage ) );
	memset( fpsPreviousGpuUsage, 0, sizeof( fpsPreviousGpuUsage ) );
	memset( fpsPreviousTimesNormalized, 0, sizeof( fpsPreviousTimesNormalized ) );
	fpsIndex = 0;
	fpsPrevious = 0;
	fpsValuesOffset = 0;

	consoleField.Clear();
	consoleField.SetWidthInChars( LINE_WIDTH );
	PublishUiSnapshot();

	cmdSystem->AddCommand( "clear", Con_Clear_f, CMD_FL_SYSTEM, "clears the console" );
	cmdSystem->AddCommand( "conDump", Con_Dump_f, CMD_FL_SYSTEM, "dumps the console text to a file" );
}

/*
==============
idConsoleLocal::Shutdown
==============
*/
void idConsoleLocal::Shutdown()
{
	if( cmdSystem != NULL )
	{
		cmdSystem->RemoveCommand( "clear" );
		cmdSystem->RemoveCommand( "conDump" );
	}

	consoleHistory.Shutdown();

	debugGraphs.DeleteContents( true );

	saveModal.Shutdown();
	inputController.Reset();
	stagingSnapshot.Clear();
	drawSnapshot.Clear();
	rowContextMenuOpen.store( false, std::memory_order_relaxed );
	lastPublishedOverstrike = false;
	nextPublishSerial = 0;
	lastPopupScrollSerial = 0;
	pausedAtWarnHitchCount = 0;
	lastAppliedInputCols = 0;
	lastSentInputVisibleCols = 0;
	cachedVerBannerFont = NULL;
	cachedVerBannerFontSize = 0.0f;
	cachedVerBannerW = 0.0f;
	imguiConsoleActive.store( false, std::memory_order_relaxed );
	legacyDrawRowsScratch.Clear();
	{
		idScopedCriticalSection lock( consoleMutex );
		isShutdown = true;
		legacyTextDirty = false;
		pendingOpenSaveModal = false;
		pendingOpenSaveModalWarnOnly = false;
		pendingInputReset = false;
		pendingClipboardValid = false;
		pendingClipboardText.Clear();
		pendingHeightFracSave = false;
		pendingFontScaleSave = false;
		draggingFontSlider = false;
		liveFontScalePending.store( false, std::memory_order_relaxed );
		uiSnapshot.Clear();
		Con_ClearUiIntents( uiIntents );
		wrapCache.Shutdown();
		sessionLog.Shutdown();
	}
	clippedRows.Clear();
	clippedChars.Clear();
	toastMsg.Clear();
}

/*
================
idConsoleLocal::Active
================
*/
bool	idConsoleLocal::Active()
{
	return keyCatching;
}

/*
================
idConsoleLocal::IsVisible
================
*/
bool	idConsoleLocal::IsVisible()
{
	return UseImGuiConsole() && ( keyCatching || displayFrac > 0.0f || finalFrac > 0.0f );
}

/*
================
idConsoleLocal::WantsImGuiInput
================
*/
bool	idConsoleLocal::WantsImGuiInput()
{
	return UseImGuiConsole() && keyCatching;
}

/*
================
idConsoleLocal::IsModalOpen
================
*/
bool	idConsoleLocal::IsModalOpen()
{
	return saveModal.IsOpen();
}

/*
================
idConsoleLocal::ClearNotifyLines
================
*/
void	idConsoleLocal::ClearNotifyLines()
{
	int		i;

	for( i = 0 ; i < NUM_CON_TIMES ; i++ )
	{
		times[i] = 0;
	}
}

/*
================
idConsoleLocal::Open
================
*/
void	idConsoleLocal::Open()
{
	if( keyCatching )
	{
		return;    // already open
	}

	consoleField.ClearAutoComplete();
	consoleField.Clear();
	consoleHistory.ResetNavigation();
	inputController.Reset();
	{
		idScopedCriticalSection lock( consoleMutex );
		pendingInputReset = false;
		uiIntents.ResetOneShot();
	}
	rowContextMenuOpen.store( false, std::memory_order_relaxed );
	keyCatching = true;
	compactOpen = false;
	draggingBorder = false;
	mouseSeen = false;
	const float targetFrac = idMath::ClampFloat( 0.20f, 0.95f, con_heightFrac.GetFloat() );
	SetDisplayFraction( targetFrac );
	if( displayFrac <= 0.0f && targetFrac > 0.0f )
	{
		fracTime = Sys_Milliseconds() - 16;
	}
	PublishUiSnapshot();
	if( UseImGuiConsole() )
	{
		ImGuiHook::ResetInputLatches();
		ImGuiHook::ForgetMouse();
		NotifyShellMouseLeave();
	}
}

/*
================
idConsoleLocal::Close
================
*/
void	idConsoleLocal::Close()
{
	const bool wasCatching = keyCatching;
	const bool wasImGui = wasCatching && UseImGuiConsole();
	saveModal.Close();
	consoleHistory.ResetNavigation();
	consoleHistory.FlushIfDirty( true );
	inputController.Reset();
	keyCatching = false;
	swallowNextGraveChar = false;
	draggingBorder = false;
	draggingFontSlider = false;
	liveFontScalePending.store( false, std::memory_order_relaxed );
	liveFontScale = 1.0f;
	compactOpen = false;
	rowContextMenuOpen.store( false, std::memory_order_relaxed );
	{
		idScopedCriticalSection lock( consoleMutex );
		pendingOpenSaveModal = false;
		pendingOpenSaveModalWarnOnly = false;
		pendingInputReset = false;
		uiIntents.ResetOneShot();
	}
	PublishUiSnapshot();
	SetDisplayFraction( 0 );
	displayFrac = 0;	// don't scroll to that point, go immediately
	ClearNotifyLines();
	if( wasImGui && ImGuiHook::IsInitialized() )
	{
		ImGui::ClearActiveID();
		if( GImGui != NULL && GImGui->OpenPopupStack.Size > 0 )
		{
			ImGui::ClosePopupToLevel( 0, false );
		}
		ImGuiHook::ResetInputLatches();
	}
	if( wasCatching &&
		commonLocal.IsMapSpawned() &&
		!ImGuiTools::ReleaseMouseForTools() &&
		!commonLocal.Dialog().IsDialogActive() &&
		( session == NULL || !session->IsSystemUIShowing() ) &&
		( game == NULL || !game->InhibitControls() ) )
	{
		Sys_GrabMouseCursor( true );
	}
}

/*
================
idConsoleLocal::Clear
================
*/
void idConsoleLocal::Clear()
{
	ClearLogBuffer();
	inputController.Reset();
	{
		idScopedCriticalSection lock( consoleMutex );
		pendingInputReset = false;
		uiIntents.ResetOneShot();
	}
	PublishUiSnapshot();
}

/*
================
idConsoleLocal::Dump

Save the console log out to a file (unwrapped, color-stripped).
Defaults to the full retained session log; pass viewOnly=true (-view) for post-clear lines only.
================
*/
void idConsoleLocal::Dump( const char* fileName, bool viewOnly )
{
	char* exportBuf = NULL;
	size_t exportLen = 0;
	uint64 exportLines = 0;
	bool snapshotOk = false;

#if defined( _WIN32 )
	const bool useCRLF = true;
#else
	const bool useCRLF = false;
#endif

	{
		idScopedCriticalSection lock( consoleMutex );
		snapshotOk = sessionLog.BuildStrippedExportBuffer( false, useCRLF, exportBuf, exportLen, exportLines, viewOnly );
	}

	if( !snapshotOk || exportBuf == NULL )
	{
		common->Warning( "couldn't snapshot console log for %s", fileName );
		return;
	}

	idFile* f = fileSystem->OpenFileWrite( fileName, "fs_savepath" );
	if( !f )
	{
		Mem_Free( exportBuf );
		common->Warning( "couldn't open %s", fileName );
		return;
	}
	FS_WriteDebugFileHeader( f, "// " );
	f->Printf( "\n" );
	size_t writtenOffset = 0;
	while( writtenOffset < exportLen )
	{
		const size_t rem = exportLen - writtenOffset;
		const int chunk = ( rem > ( 64 * 1024 ) ) ? ( 64 * 1024 ) : ( int )rem;
		if( f->Write( exportBuf + writtenOffset, chunk ) != chunk )
		{
			break;
		}
		writtenOffset += ( size_t )chunk;
	}

	Mem_Free( exportBuf );
	fileSystem->CloseFile( f );
	if( writtenOffset != exportLen )
	{
		common->Warning( "short write while dumping console text to %s (%llu/%llu bytes)",
						 fileName, ( unsigned long long )writtenOffset, ( unsigned long long )exportLen );
		return;
	}
	common->Printf( "Dumped %llu console lines to %s.\n", ( unsigned long long )exportLines, fileName );
}

/*
==============
idConsoleLocal::Resize
==============
*/
void idConsoleLocal::Resize()
{
	if( renderSystem->GetVirtualWidth() == lastVirtualScreenWidth && renderSystem->GetVirtualHeight() == lastVirtualScreenHeight )
	{
		return;
	}

	lastVirtualScreenWidth = renderSystem->GetVirtualWidth();
	lastVirtualScreenHeight = renderSystem->GetVirtualHeight();
	LOCALSAFE_RIGHT		= renderSystem->GetVirtualWidth() - LOCALSAFE_LEFT;
	LOCALSAFE_BOTTOM	= renderSystem->GetVirtualHeight() - LOCALSAFE_TOP;
	LOCALSAFE_WIDTH		= LOCALSAFE_RIGHT - LOCALSAFE_LEFT;
	LOCALSAFE_HEIGHT	= LOCALSAFE_BOTTOM - LOCALSAFE_TOP;

#if 0
	LINE_WIDTH = ( ( LOCALSAFE_WIDTH / SMALLCHAR_WIDTH ) - 2 );

	consoleField.Clear();
	consoleField.SetWidthInChars( LINE_WIDTH );
#endif
}

/*
================
idConsoleLocal::PageUp
================
*/
void idConsoleLocal::PageUp()
{
	idScopedCriticalSection lock( consoleMutex );
	if( legacyTextDirty )
	{
		RehydrateLegacyTextFromSessionLog();
	}
	display -= 2;
	if( current - display >= TOTAL_LINES )
	{
		display = current - TOTAL_LINES + 1;
	}
}

/*
================
idConsoleLocal::PageDown
================
*/
void idConsoleLocal::PageDown()
{
	idScopedCriticalSection lock( consoleMutex );
	if( legacyTextDirty )
	{
		RehydrateLegacyTextFromSessionLog();
	}
	display += 2;
	if( display > current )
	{
		display = current;
	}
}

/*
================
idConsoleLocal::Top
================
*/
void idConsoleLocal::Top()
{
	idScopedCriticalSection lock( consoleMutex );
	if( legacyTextDirty )
	{
		RehydrateLegacyTextFromSessionLog();
	}
	display = 0;
}

/*
================
idConsoleLocal::Bottom
================
*/
void idConsoleLocal::Bottom()
{
	display = current;
}


/*
=============================================================================

CONSOLE LINE EDITING

==============================================================================
*/

/*
====================
KeyDownEvent

Handles history and console scrollback
====================
*/
void idConsoleLocal::KeyDownEvent( int key )
{

	// Execute F key bindings
	if( key >= K_F1 && key <= K_F12 )
	{
		idKeyInput::ExecKeyBinding( key );
		return;
	}

	const bool alt = idKeyInput::IsDown( K_LALT ) || idKeyInput::IsDown( K_RALT );
	const bool ctrl = ( idKeyInput::IsDown( K_LCTRL ) || idKeyInput::IsDown( K_RCTRL ) ) && !alt;
	const bool shift = idKeyInput::IsDown( K_LSHIFT ) || idKeyInput::IsDown( K_RSHIFT );

	// ctrl-L clears screen
	if( key == K_L && ctrl )
	{
		Clear();
		return;
	}

	const bool useImGui = UseImGuiConsole();
	const bool popupEnabled = con_completionPopup.GetBool();
	const int maxPopupRows = idMath::ClampInt( 4, 20, con_completionMaxRows.GetInteger() );
	const bool hadPopupOrReverse = inputController.IsPopupOpen() || inputController.IsReverseSearchActive();

	const conKeyResult_t kr = inputController.HandleKeyDown( key, ctrl, shift, alt, consoleField, consoleHistory,
															 useImGui, popupEnabled, maxPopupRows );
	if( kr.legacyPrintCandidates )
	{
		inputController.PrintLegacyCandidates( 32 );
	}
	if( kr.executeLine )
	{
		ExecuteInputLine();
		return;
	}
	if( kr.consumed )
	{
		PublishUiSnapshot();
		return;
	}

	// enter finishes the line
	if( key == K_ENTER || key == K_KP_ENTER )
	{
		ExecuteInputLine();
		return;
	}

	// command history (ctrl-p ctrl-n for unix style)
	if( ( key == K_UPARROW ) || ( key == K_P && ctrl ) )
	{
		if( inputController.GetPopupMode() == POPUP_PASSIVE )
		{
			inputController.DismissPopup();
		}
		idStr hist;
		if( consoleHistory.Navigate( true, consoleField.GetBuffer(), consoleField.GetCursor(), hist ) )
		{
			consoleField.SetBuffer( hist.c_str() );
			inputController.Reset();
			PublishUiSnapshot();
		}
		else if( hadPopupOrReverse )
		{
			PublishUiSnapshot();
		}
		return;
	}

	if( ( key == K_DOWNARROW ) || ( key == K_N && ctrl ) )
	{
		if( inputController.GetPopupMode() == POPUP_PASSIVE )
		{
			inputController.DismissPopup();
		}
		idStr hist;
		if( consoleHistory.Navigate( false, consoleField.GetBuffer(), consoleField.GetCursor(), hist ) )
		{
			consoleField.SetBuffer( hist.c_str() );
			inputController.Reset();
			PublishUiSnapshot();
		}
		else if( hadPopupOrReverse )
		{
			PublishUiSnapshot();
		}
		return;
	}

	// console scrolling
	if( key == K_PGUP )
	{
		PageUp();
		pendingPageScroll -= 1;
		autoScroll = false;
		lastKeyEvent = eventLoop->Milliseconds();
		nextKeyEvent = CONSOLE_FIRSTREPEAT;
		return;
	}

	if( key == K_PGDN )
	{
		PageDown();
		pendingPageScroll += 1;
		lastKeyEvent = eventLoop->Milliseconds();
		nextKeyEvent = CONSOLE_FIRSTREPEAT;
		return;
	}

	if( key == K_MWHEELUP )
	{
		PageUp();
		return;
	}

	if( key == K_MWHEELDOWN )
	{
		PageDown();
		return;
	}

	// ctrl-home = top of console
	if( key == K_HOME && ctrl )
	{
		Top();
		pendingJumpTop = true;
		pendingJumpBottom = false;
		autoScroll = false;
		return;
	}

	// ctrl-end = bottom of console
	if( key == K_END && ctrl )
	{
		Bottom();
		pendingJumpBottom = true;
		pendingJumpTop = false;
		autoScroll = true;
		return;
	}

	const idStr prevBuf( consoleField.GetBuffer() );
	const int prevCur = consoleField.GetCursor();

	if( key == K_BACKSPACE || key == K_DEL ||
		( ( key == K_INS || key == K_KP_0 ) && shift ) ||
		( ctrl && ( key == K_V || key == K_C || key == K_H || key == K_U || key == K_K || key == K_W ) ) )
	{
		consoleHistory.ResetNavigation();
	}

	// pass to the normal editline routine
	consoleField.KeyDownEvent( key );

	if( prevBuf.Cmp( consoleField.GetBuffer() ) != 0 )
	{
		inputController.OnTextEdited( consoleField, consoleHistory, useImGui && popupEnabled );
	}
	else if( prevCur != consoleField.GetCursor() )
	{
		if( inputController.GetPopupMode() == POPUP_PASSIVE )
		{
			inputController.OnTextEdited( consoleField, consoleHistory, useImGui && popupEnabled );
		}
	}

	PublishUiSnapshot();
}

/*
==============
Scroll
deals with scrolling text because we don't have key repeat
==============
*/
void idConsoleLocal::Scroll()
{
	if( saveModal.IsOpen() )
	{
		return;
	}
	const int now = eventLoop->Milliseconds();
	if( UseImGuiConsole() )
	{
		if( lastKeyEvent == -1 || ( lastKeyEvent + nextKeyEvent ) > now )
		{
			return;
		}
		if( idKeyInput::IsDown( K_PGUP ) )
		{
			PageUp();
			pendingPageScroll -= 1;
			autoScroll = false;
			lastKeyEvent = now;
			nextKeyEvent = CONSOLE_REPEAT;
			return;
		}
		if( idKeyInput::IsDown( K_PGDN ) )
		{
			PageDown();
			pendingPageScroll += 1;
			lastKeyEvent = now;
			nextKeyEvent = CONSOLE_REPEAT;
			return;
		}
	}
	else
	{
		if( lastKeyEvent == -1 || ( lastKeyEvent + nextKeyEvent ) > now )
		{
			return;
		}
		if( idKeyInput::IsDown( K_PGUP ) )
		{
			PageUp();
			lastKeyEvent = now;
			nextKeyEvent = CONSOLE_REPEAT;
			return;
		}
		if( idKeyInput::IsDown( K_PGDN ) )
		{
			PageDown();
			lastKeyEvent = now;
			nextKeyEvent = CONSOLE_REPEAT;
			return;
		}
	}
}

/*
==============
SetDisplayFraction

Causes the console to start opening the desired amount.
==============
*/
void idConsoleLocal::SetDisplayFraction( float frac )
{
	finalFrac = frac;
	fracTime = Sys_Milliseconds();
}

/*
==============
UpdateDisplayFraction

Scrolls the console up or down based on conspeed
==============
*/
void idConsoleLocal::UpdateDisplayFraction()
{
	if( displayFrac == finalFrac )
	{
		return;
	}

	const int now = Sys_Milliseconds();
	const float speed = con_speed.GetFloat();
	if( speed <= 0.1f )
	{
		fracTime = now;
		displayFrac = finalFrac;
		return;
	}

	const int dtMs = now - fracTime;
	if( dtMs <= 0 )
	{
		return;
	}

	// scroll towards the destination height
	if( finalFrac < displayFrac )
	{
		displayFrac -= speed * ( float )dtMs * 0.001f;
		if( finalFrac > displayFrac )
		{
			displayFrac = finalFrac;
		}
	}
	else if( finalFrac > displayFrac )
	{
		displayFrac += speed * ( float )dtMs * 0.001f;
		if( finalFrac < displayFrac )
		{
			displayFrac = finalFrac;
		}
	}
	fracTime = now;
}

/*
==============
ProcessEvent
==============
*/
bool	idConsoleLocal::ProcessEvent( const sysEvent_t* event, bool forceAccept )
{
	const bool consoleKey = event->evType == SE_KEY && event->evValue == K_GRAVE && com_allowConsole.GetBool();

	// Swallow any single trailing SE_CHAR paired with a physical console-toggle K_GRAVE press
	// (handles non-US layouts emitting '²', 'º', '\\', '§', '^', etc., not just '`'/'~').
	if( swallowNextGraveChar && event->evType == SE_CHAR )
	{
		swallowNextGraveChar = false;
		return true;
	}

	// Clear any dead-key stale latch once another non-console key is pressed.
	if( swallowNextGraveChar && !consoleKey && event->evType == SE_KEY && event->evValue2 != 0 )
	{
		swallowNextGraveChar = false;
	}

	// we always catch the console key event unless the save modal is open for path/filename typing
	if( !forceAccept && consoleKey && !saveModal.IsOpen() )
	{
		// ignore up events and clear any paired grave-char latch
		if( event->evValue2 == 0 )
		{
			swallowNextGraveChar = false;
			return true;
		}

		consoleField.ClearAutoComplete();

		// a down event will toggle the destination lines
		if( keyCatching )
		{
			Close();
			swallowNextGraveChar = true;
		}
		else
		{
			swallowNextGraveChar = true;
			consoleField.Clear();
			consoleHistory.ResetNavigation();
			inputController.Reset();
			{
				idScopedCriticalSection lock( consoleMutex );
				pendingInputReset = false;
				uiIntents.ResetOneShot();
			}
			rowContextMenuOpen.store( false, std::memory_order_relaxed );
			keyCatching = true;
			draggingBorder = false;
			mouseSeen = false;
			float targetFrac = 0.0f;
			if( idKeyInput::IsDown( K_LSHIFT ) || idKeyInput::IsDown( K_RSHIFT ) )
			{
				// if the shift key is down, don't open the console as much
				compactOpen = true;
				targetFrac = 0.2f;
			}
			else
			{
				compactOpen = false;
				targetFrac = idMath::ClampFloat( 0.20f, 0.95f, con_heightFrac.GetFloat() );
			}
			SetDisplayFraction( targetFrac );
			if( displayFrac <= 0.0f && targetFrac > 0.0f )
			{
				fracTime = Sys_Milliseconds() - 16;
			}
			PublishUiSnapshot();
			if( UseImGuiConsole() )
			{
				ImGuiHook::ResetInputLatches();
				ImGuiHook::ForgetMouse();
				NotifyShellMouseLeave();
			}
		}
		return true;
	}

	// if we aren't key catching, dump all the other events
	if( !forceAccept && !keyCatching )
	{
		return false;
	}

	// Route mouse movement & leave events to ImGui while ImGui console is active
	if( UseImGuiConsole() )
	{
		if( event->evType == SE_MOUSE_ABSOLUTE )
		{
			mouseX = ( float )event->evValue;
			mouseY = ( float )event->evValue2;
			mouseSeen = true;
			ImGuiHook::InjectSysEvent( event );
			return true;
		}
		if( event->evType == SE_MOUSE )
		{
			// Win32 fullscreen relative-mouse fallback
			const float maxW = Max( 1.0f, ( float )renderSystem->GetWidth() - 1.0f );
			const float maxH = Max( 1.0f, ( float )renderSystem->GetHeight() - 1.0f );
			if( !mouseSeen )
			{
				mouseX = maxW * 0.5f;
				mouseY = maxH * 0.25f;
				mouseSeen = true;
			}
			mouseX = idMath::ClampFloat( 0.0f, maxW, mouseX + ( float )event->evValue );
			mouseY = idMath::ClampFloat( 0.0f, maxH, mouseY + ( float )event->evValue2 );
			sysEvent_t absEv = *event;
			absEv.evType = SE_MOUSE_ABSOLUTE;
			absEv.evValue = idMath::Ftoi( mouseX );
			absEv.evValue2 = idMath::Ftoi( mouseY );
			ImGuiHook::InjectSysEvent( &absEv );
			return true;
		}
		if( event->evType == SE_MOUSE_LEAVE )
		{
			mouseSeen = false;
			ImGuiHook::InjectSysEvent( event );
			return true;
		}
	}

	// When the Save Log modal is open, route all keyboard/char/mouse-button/wheel input to it
	if( saveModal.IsOpen() )
	{
		if( event->evType == SE_KEY && event->evValue == K_ESCAPE )
		{
			if( event->evValue2 != 0 )
			{
				saveModal.HandleEscape();
			}
			return true;
		}
		if( event->evType == SE_KEY && ( event->evValue == K_MWHEELUP || event->evValue == K_MWHEELDOWN ) )
		{
			if( event->evValue2 != 0 )
			{
				ImGuiHook::InjectMouseWheel( ( event->evValue == K_MWHEELUP ) ? 1 : -1 );
			}
			return true;
		}
		if( event->evType == SE_KEY || event->evType == SE_CHAR )
		{
			ImGuiHook::InjectSysEvent( event );
			return true;
		}
		return false;
	}

	// Gate keyboard/char routing while ##ConsoleRowContext is open so typing never edits consoleField behind it
	if( UseImGuiConsole() && rowContextMenuOpen.load( std::memory_order_relaxed ) )
	{
		if( event->evType == SE_CHAR )
		{
			return true;
		}
		if( event->evType == SE_KEY )
		{
			const bool isMouseBtn = ( event->evValue >= K_MOUSE1 && event->evValue <= K_MOUSE5 );
			const bool isWheel = ( event->evValue == K_MWHEELUP || event->evValue == K_MWHEELDOWN );
			if( !isMouseBtn && !isWheel )
			{
				if( event->evValue == K_ESCAPE )
				{
					ImGuiHook::InjectSysEvent( event );
				}
				return true;
			}
		}
	}

	// handle key and character events
	if( event->evType == SE_CHAR )
	{
		// never send the console key as a character
		if( event->evValue != '`' && event->evValue != '~' )
		{
			const bool useImGui = UseImGuiConsole();
			const bool popupEnabled = con_completionPopup.GetBool();
			if( !inputController.HandleCharEvent( event->evValue, consoleField, consoleHistory, useImGui, popupEnabled ) )
			{
				const idStr prevBuf( consoleField.GetBuffer() );
				const int prevCur = consoleField.GetCursor();
				consoleField.CharEvent( event->evValue );
				if( prevBuf.Cmp( consoleField.GetBuffer() ) != 0 )
				{
					consoleHistory.ResetNavigation();
					inputController.OnTextEdited( consoleField, consoleHistory, useImGui && popupEnabled );
				}
				else if( prevCur != consoleField.GetCursor() && inputController.GetPopupMode() == POPUP_PASSIVE )
				{
					inputController.OnTextEdited( consoleField, consoleHistory, useImGui && popupEnabled );
				}
			}
			PublishUiSnapshot();
		}
		return true;
	}

	if( event->evType == SE_KEY )
	{
		if( event->evValue >= K_MOUSE1 && event->evValue <= K_MOUSE5 )
		{
			if( UseImGuiConsole() )
			{
				ImGuiHook::InjectSysEvent( event );
			}
			return true;
		}

		if( event->evValue == K_MWHEELUP || event->evValue == K_MWHEELDOWN )
		{
			if( event->evValue2 == 0 )
			{
				return true;
			}
			if( UseImGuiConsole() )
			{
				ImGuiHook::InjectMouseWheel( ( event->evValue == K_MWHEELUP ) ? 1 : -1 );
			}
			else
			{
				KeyDownEvent( event->evValue );
			}
			return true;
		}

		// ignore up key events
		if( event->evValue2 == 0 )
		{
			return true;
		}

		KeyDownEvent( event->evValue );
		return true;
	}

	// we don't handle things like joystick and network packets
	return false;
}

/*
==============================================================================

PRINTING

==============================================================================
*/

/*
===============
LinefeedLocked
Must be called while holding consoleMutex.
===============
*/
void idConsoleLocal::LinefeedLocked( bool stampNotifyTime )
{
	int		i;

	// mark time for transparent overlay
	if( stampNotifyTime && current >= 0 )
	{
		times[current % NUM_CON_TIMES] = Sys_Milliseconds();
	}

	x = 0;
	if( display == current )
	{
		display++;
	}
	current++;
	for( i = 0; i < LINE_WIDTH; i++ )
	{
		int offset = ( ( unsigned int )current % TOTAL_LINES ) * LINE_WIDTH + i;
		text[offset] = ( short )( ( idStr::ColorIndex( C_COLOR_WHITE ) << 8 ) | ' ' );
	}
}

/*
===============
Linefeed
===============
*/
void idConsoleLocal::Linefeed()
{
	LinefeedLocked( true );
}

/*
================
AppendLegacyTextLocked
Must be called while holding consoleMutex. Strictly bounded to [txt, txt + len).
================
*/
void idConsoleLocal::AppendLegacyTextLocked( const char* txt, uint32 len, bool stampNotifyTime, int initialColor )
{
	if( txt == NULL || len == 0 || TOTAL_LINES <= 0 || LINE_WIDTH <= 0 )
	{
		return;
	}

	int curColor = ( initialColor >= 0 ) ? ( initialColor & 15 ) : idStr::ColorIndex( C_COLOR_WHITE );
	uint32 i = 0;

	while( i < len )
	{
		const int c = ( unsigned char )txt[ i ];
		if( c == 0 )
		{
			break;
		}

		if( i + 1 < len && txt[ i ] == C_COLOR_ESCAPE && txt[ i + 1 ] != '\0' && txt[ i + 1 ] != ' ' )
		{
			if( txt[ i + 1 ] == C_COLOR_DEFAULT )
			{
				curColor = idStr::ColorIndex( C_COLOR_WHITE );
			}
			else
			{
				curColor = idStr::ColorIndex( txt[ i + 1 ] );
			}
			i += 2;
			continue;
		}

		int y = ( int )( ( unsigned int )current % ( unsigned int )TOTAL_LINES );

		// if we are about to print a new word, check to see
		// if we should wrap to the new line
		if( c > ' ' && ( x == 0 || ( text[ y * LINE_WIDTH + x - 1 ] & 0xff ) <= ' ' ) )
		{
			// count word length
			int l;
			for( l = 0; l < LINE_WIDTH && ( i + ( uint32 )l ) < len; l++ )
			{
				if( ( unsigned char )txt[ i + ( uint32 )l ] <= ' ' )
				{
					break;
				}
			}

			// word wrap
			if( l != LINE_WIDTH && ( x + l >= LINE_WIDTH ) )
			{
				LinefeedLocked( stampNotifyTime );
				y = ( int )( ( unsigned int )current % ( unsigned int )TOTAL_LINES );
			}
		}

		i++;

		switch( c )
		{
			case '\n':
				LinefeedLocked( stampNotifyTime );
				break;
			case '\t':
				do
				{
					text[ y * LINE_WIDTH + x ] = ( short )( ( curColor << 8 ) | ' ' );
					x++;
					if( x >= LINE_WIDTH )
					{
						LinefeedLocked( stampNotifyTime );
						x = 0;
						y = ( int )( ( unsigned int )current % ( unsigned int )TOTAL_LINES );
					}
				}
				while( x & 3 );
				break;
			case '\r':
				x = 0;
				break;
			default:	// display character and advance
				text[ y * LINE_WIDTH + x ] = ( short )( ( curColor << 8 ) | c );
				x++;
				if( x >= LINE_WIDTH )
				{
					LinefeedLocked( stampNotifyTime );
					x = 0;
				}
				break;
		}
	}

	// mark time for transparent overlay
	if( stampNotifyTime && current >= 0 )
	{
		times[ current % NUM_CON_TIMES ] = Sys_Milliseconds();
	}
}

/*
================
RehydrateLegacyTextFromSessionLog
Must be called while holding consoleMutex. Rebuilds legacy text[] ring from sessionLog.
================
*/
void idConsoleLocal::RehydrateLegacyTextFromSessionLog()
{
	if( !legacyTextDirty || TOTAL_LINES <= 0 || LINE_WIDTH <= 0 )
	{
		legacyTextDirty = false;
		return;
	}

	const short blankCell = ( short )( ( idStr::ColorIndex( C_COLOR_WHITE ) << 8 ) | ' ' );
	for( int i = 0; i < CON_TEXTSIZE; i++ )
	{
		text[ i ] = blankCell;
	}
	memset( times, 0, sizeof( times ) );
	current = 0;
	display = 0;
	x = 0;

	const uint64 startSeq = Max( sessionLog.GetViewStartSeq(), sessionLog.GetBaseSeq() );
	const uint64 endSeq = sessionLog.GetNextSeq();
	const uint64 firstSeq = ( endSeq > startSeq && ( endSeq - startSeq ) > ( uint64 )TOTAL_LINES )
							? ( endSeq - ( uint64 )TOTAL_LINES )
							: startSeq;

	for( uint64 seq = firstSeq; seq < endSeq; seq++ )
	{
		conLogLine_t meta;
		const char* textPtr = NULL;
		if( sessionLog.GetLineBySeq( seq, meta, textPtr ) )
		{
			if( meta.len > 0 && textPtr != NULL )
			{
				AppendLegacyTextLocked( textPtr, meta.len, false, ( int )meta.initialColor );
			}
			LinefeedLocked( false );
		}
	}

	if( sessionLog.HasPendingLine() )
	{
		const conLogLine_t pendingMeta = sessionLog.GetPendingLineMeta();
		const char* pendingText = sessionLog.GetPendingLineText();
		if( pendingMeta.len > 0 && pendingText != NULL )
		{
			AppendLegacyTextLocked( pendingText, pendingMeta.len, false, ( int )pendingMeta.initialColor );
		}
	}

	display = current;
	legacyTextDirty = false;
}


/*
================
Print

Handles cursor positioning, line wrapping, etc
================
*/
void idConsoleLocal::Print( const char* txt )
{
	if( txt == NULL || txt[ 0 ] == '\0' )
	{
		return;
	}

	const size_t maxBytes = GetMaxHistoryBytes();
	idScopedCriticalSection lock( consoleMutex );

	const bool canAppendSession = !isShutdown && ( common == NULL || !common->IsRenderBridge() );
	const bool bypassLegacy = canAppendSession && imguiConsoleActive.load( std::memory_order_relaxed ) && con_noPrint.GetBool();

	// Rehydrate prior bypassed sessionLog lines BEFORE appending txt so txt is never duplicated in text[].
	if( !bypassLegacy && TOTAL_LINES > 0 && legacyTextDirty )
	{
		RehydrateLegacyTextFromSessionLog();
	}

	bool appendedToSession = false;
	if( canAppendSession )
	{
		sessionLog.AppendText( txt, maxBytes );
		appendedToSession = true;
	}

	if( TOTAL_LINES == 0 )
	{
		// not yet initialized for legacy notify/text ring
		return;
	}

	if( appendedToSession && bypassLegacy )
	{
		legacyTextDirty = true;
		return;
	}

	AppendLegacyTextLocked( txt, ( uint32 )strlen( txt ), true );
}


/*
==============================================================================

DRAWING

==============================================================================
*/


/*
================
DrawInput

Draw the editline after a ] prompt (or reverse-i-search prompt) using the SMP UI snapshot
================
*/
void idConsoleLocal::DrawInput()
{
	{
		idScopedCriticalSection lock( consoleMutex );
		if( drawSnapshot.publishSerial != uiSnapshot.publishSerial )
		{
			drawSnapshot.CopyFrom( uiSnapshot );
		}
	}
	const conUiSnapshot_t& snap = drawSnapshot;

	const int y = vislines - ( SMALLCHAR_HEIGHT * 2 );
	const int baseX = LOCALSAFE_LEFT + 1 * SMALLCHAR_WIDTH;
	const int maxLineCols = Max( 1, ( renderSystem->GetVirtualWidth() - LOCALSAFE_LEFT - 2 * SMALLCHAR_WIDTH ) / SMALLCHAR_WIDTH );

	if( snap.reverseSearchActive )
	{
		idStr line;
		if( snap.reverseSearchFailed )
		{
			line = "(failed bck-i-search)'";
		}
		else
		{
			line = "(bck-i-search)'";
		}
		line.Append( snap.reverseSearchQuery );
		line.Append( "': " );

		const idStr& matched = snap.reverseSearchMatchedLine;
		const int mLen = matched.Length();
		const int mStart = idMath::ClampInt( 0, mLen, snap.reverseSearchMatchStart );
		const int mSpan = idMath::ClampInt( 0, mLen - mStart, snap.reverseSearchMatchLen );

		if( mSpan > 0 )
		{
			if( mStart > 0 )
			{
				line.Append( matched.c_str(), mStart );
			}
			line.Append( "^3" );
			line.Append( matched.c_str() + mStart, mSpan );
			line.Append( "^7" );
			if( mStart + mSpan < mLen )
			{
				line.Append( matched.c_str() + mStart + mSpan, mLen - ( mStart + mSpan ) );
			}
		}
		else if( mLen > 0 )
		{
			line.Append( matched );
		}

		idStr clipped;
		int visCols = 0;
		const char* s = line.c_str();
		const int sLen = line.Length();
		for( int i = 0; i < sLen && visCols < maxLineCols; )
		{
			if( i + 1 < sLen && idStr::IsColor( s + i ) )
			{
				clipped.Append( s + i, 2 );
				i += 2;
				continue;
			}
			clipped.Append( s[ i ] );
			visCols++;
			i++;
		}

		renderSystem->DrawSmallStringExt( baseX, y, clipped.c_str(), colorWhite, false );
		renderSystem->SetColor( colorWhite );
		return;
	}

	renderSystem->SetColor( idStr::ColorForIndex( C_COLOR_WHITE ) );
	renderSystem->DrawSmallChar( baseX, y, ']' );

	const int textX = LOCALSAFE_LEFT + 2 * SMALLCHAR_WIDTH;
	const int screenTextCols = Max( 1, ( renderSystem->GetVirtualWidth() - LOCALSAFE_LEFT - 3 * SMALLCHAR_WIDTH ) / SMALLCHAR_WIDTH );
	const int widthCols = ( LINE_WIDTH > 0 ) ? Min( LINE_WIDTH, screenTextCols ) : screenTextCols;

	const char* buf = snap.inputBuffer.c_str();
	const int bufLen = snap.inputBuffer.Length();
	const int cursorByte = idMath::ClampInt( 0, bufLen, snap.cursorByte );

	int prestep = 0;
	if( bufLen > widthCols )
	{
		prestep = idMath::ClampInt( 0, bufLen, snap.scrollCols );
		if( cursorByte < prestep )
		{
			prestep = cursorByte;
		}
		else if( cursorByte >= prestep + widthCols )
		{
			prestep = cursorByte - widthCols + 1;
		}
		if( prestep + widthCols > bufLen + 1 )
		{
			prestep = Max( 0, bufLen + 1 - widthCols );
		}
		while( prestep > 0 && prestep < bufLen && ( ( ( unsigned char )buf[ prestep ] & 0xC0 ) == 0x80 ) )
		{
			prestep--;
		}
		if( prestep > 0 && prestep < bufLen && idStr::IsColor( buf + prestep - 1 ) )
		{
			prestep++;
		}
	}

	char visibleStr[ MAX_EDIT_LINE ];
	int drawBytes = 0;
	int drawCols = 0;
	int cursorVisCol = 0;
	bool cursorColSet = false;
	for( int i = prestep; i < bufLen && drawCols < widthCols && drawBytes < MAX_EDIT_LINE - 1; )
	{
		if( i >= cursorByte && !cursorColSet )
		{
			cursorVisCol = drawCols;
			cursorColSet = true;
		}
		if( i + 1 < bufLen && idStr::IsColor( buf + i ) )
		{
			if( drawBytes + 2 < MAX_EDIT_LINE )
			{
				visibleStr[ drawBytes++ ] = buf[ i ];
				visibleStr[ drawBytes++ ] = buf[ i + 1 ];
			}
			i += 2;
			continue;
		}
		visibleStr[ drawBytes++ ] = buf[ i ];
		i++;
		drawCols++;
	}
	if( !cursorColSet )
	{
		cursorVisCol = drawCols;
	}
	visibleStr[ drawBytes ] = '\0';

	renderSystem->DrawSmallStringExt( textX, y, visibleStr, colorWhite, false );

	// Dim inline ghost suffix when passive popup has a completion tail at end of line
	if( snap.popupMode == POPUP_PASSIVE && !snap.inlineGhostSuffix.IsEmpty() && cursorByte == bufLen )
	{
		const int remCols = widthCols - drawCols;
		if( remCols > 0 )
		{
			idStr ghostSlice;
			const int copyLen = Min( snap.inlineGhostSuffix.Length(), remCols );
			ghostSlice.Append( snap.inlineGhostSuffix.c_str(), copyLen );
			const idVec4 ghostColor( 0.55f, 0.55f, 0.52f, 0.70f );
			renderSystem->DrawSmallStringExt( textX + drawCols * SMALLCHAR_WIDTH, y, ghostSlice.c_str(), ghostColor, true );
		}
	}

	// Blinking cursor using snapshot overstrikeMode
	if( ( ( Sys_Milliseconds() / 450 ) & 1 ) == 0 )
	{
		const int cursorChar = snap.overstrikeMode ? 11 : 10;
		renderSystem->SetColor( idStr::ColorForIndex( C_COLOR_WHITE ) );
		renderSystem->DrawSmallChar( textX + cursorVisCol * SMALLCHAR_WIDTH, y, cursorChar );
	}
}


/*
================
DrawNotify

Draws the last few lines of output transparently over the game top
================
*/
void idConsoleLocal::DrawNotify()
{
	int		x, v;
	int		i;
	int		currentColor;

	if( con_noPrint.GetBool() || TOTAL_LINES <= 0 || LINE_WIDTH <= 0 )
	{
		return;
	}

	const int maxCopyWidth = Min( LINE_WIDTH, 256 );
	short notifyRows[ NUM_CON_TIMES ][ 256 ];
	int notifyCount = 0;
	const int nowMs = Sys_Milliseconds();
	const int maxAgeMs = idMath::Ftoi( con_notifyTime.GetFloat() * 1000.0f );

	{
		idScopedCriticalSection lock( consoleMutex );
		if( legacyTextDirty )
		{
			RehydrateLegacyTextFromSessionLog();
		}
		for( i = current - NUM_CON_TIMES + 1; i <= current; i++ )
		{
			if( i < 0 )
			{
				continue;
			}
			const int lineTime = times[ i % NUM_CON_TIMES ];
			if( lineTime == 0 )
			{
				continue;
			}
			if( ( nowMs - lineTime ) > maxAgeMs )
			{
				continue;
			}
			const short* text_p = text + ( i % TOTAL_LINES ) * LINE_WIDTH;
			memcpy( notifyRows[ notifyCount ], text_p, ( size_t )maxCopyWidth * sizeof( short ) );
			notifyCount++;
			if( notifyCount >= NUM_CON_TIMES )
			{
				break;
			}
		}
	}

	if( notifyCount == 0 )
	{
		return;
	}

	currentColor = idStr::ColorIndex( C_COLOR_WHITE );
	renderSystem->SetColor( idStr::ColorForIndex( currentColor ) );

	v = 0;
	for( i = 0; i < notifyCount; i++ )
	{
		const short* text_p = notifyRows[ i ];
		for( x = 0; x < maxCopyWidth; x++ )
		{
			if( ( text_p[ x ] & 0xff ) == ' ' )
			{
				continue;
			}
			if( idStr::ColorIndex( text_p[ x ] >> 8 ) != currentColor )
			{
				currentColor = idStr::ColorIndex( text_p[ x ] >> 8 );
				renderSystem->SetColor( idStr::ColorForIndex( currentColor ) );
			}
			renderSystem->DrawSmallChar( LOCALSAFE_LEFT + ( x + 1 ) * SMALLCHAR_WIDTH, v, text_p[ x ] & 0xff );
		}

		v += SMALLCHAR_HEIGHT;
	}

	renderSystem->SetColor( colorWhite );
}

/*
================
DrawSolidConsole

Draws the console with the solid background
================
*/
void idConsoleLocal::DrawSolidConsole( float frac )
{
	int				i, col;
	float			y;
	int				rows;
	int				row;
	int				lines;
	int				currentColor;

	lines = idMath::Ftoi( renderSystem->GetVirtualHeight() * frac );
	if( lines <= 0 )
	{
		return;
	}

	if( lines > renderSystem->GetVirtualHeight() )
	{
		lines = renderSystem->GetVirtualHeight();
	}

	// draw the background
	y = frac * renderSystem->GetVirtualHeight() - 2;
	if( y < 1.0f )
	{
		y = 0.0f;
	}
	else
	{
		renderSystem->DrawFilled( idVec4( 0.0f, 0.0f, 0.0f, 0.75f ), 0, 0, renderSystem->GetVirtualWidth(), y );
	}

	renderSystem->DrawFilled( colorGold, 0, y, renderSystem->GetVirtualWidth(), 2 );

	// draw the version number

	renderSystem->SetColor( colorGold );

	// RB begin
	//idStr version = va( "%s.%i.%i", ENGINE_VERSION, BUILD_NUMBER, BUILD_NUMBER_MINOR );
	idStr version = va( "%s %s", ENGINE_VERSION, BUILD_STRING );
	//idStr version = com_version.GetString();
	// RB end

	i = version.Length();

#define VERSION_LINE_SPACE (SMALLCHAR_HEIGHT + 4)

	for( col = 0; col < i; col++ )
	{
		renderSystem->DrawSmallChar( LOCALSAFE_WIDTH - ( i - col ) * SMALLCHAR_WIDTH,
									 ( lines - ( SMALLCHAR_HEIGHT + SMALLCHAR_HEIGHT / 4 ) ) - VERSION_LINE_SPACE - VERSION_LINE_SPACE, version[col] );

	}
// jmarshall
	idStr branchVersion = va( "Branch %s", ENGINE_BRANCH );
	i = branchVersion.Length();

	for( col = 0; col < i; col++ )
	{
		renderSystem->DrawSmallChar( LOCALSAFE_WIDTH - ( i - col ) * SMALLCHAR_WIDTH,
									 ( lines - ( SMALLCHAR_HEIGHT + SMALLCHAR_HEIGHT / 2 ) ) - ( VERSION_LINE_SPACE - 2 ), branchVersion[col] );

	}

	idStr builddate = va( "%s %s", ID__DATE__, ID__TIME__ );
	i = builddate.Length();

	for( col = 0; col < i; col++ )
	{
		renderSystem->DrawSmallChar( LOCALSAFE_WIDTH - ( i - col ) * SMALLCHAR_WIDTH,
									 ( lines - ( SMALLCHAR_HEIGHT + SMALLCHAR_HEIGHT / 2 ) ), builddate[col] );

	}
// jmarshall end

	// draw the text
	vislines = lines;
	rows = ( lines - SMALLCHAR_HEIGHT ) / SMALLCHAR_HEIGHT;		// rows of text to draw

	y = lines - ( SMALLCHAR_HEIGHT * 3 );

	// Snapshot visible ring-buffer rows under consoleMutex so rendering is lock-free and SMP-safe
	int snapCurrent = 0;
	int snapDisplay = 0;
	int snapX = 0;
	int snapRowCount = 0;
	const int snapLineWidth = LINE_WIDTH;
	const int snapTotalLines = TOTAL_LINES;

	if( rows > 0 && snapLineWidth > 0 && snapTotalLines > 0 )
	{
		imguiConsoleActive.store( false, std::memory_order_relaxed );

		// Pre-allocate scratch outside consoleMutex so worker Print() never blocks on heap allocs.
		legacyDrawRowsScratch.SetNum( rows * snapLineWidth );

		idScopedCriticalSection lock( consoleMutex );
		if( legacyTextDirty )
		{
			RehydrateLegacyTextFromSessionLog();
		}
		snapCurrent = current;
		snapDisplay = display;
		snapX = x;

		int availRows = rows;
		if( snapDisplay != snapCurrent )
		{
			availRows--;
		}
		if( availRows < 0 )
		{
			availRows = 0;
		}

		row = snapDisplay;
		if( snapX == 0 )
		{
			row--;
		}

		for( i = 0; i < availRows; i++, row-- )
		{
			if( row < 0 || ( snapCurrent - row ) >= snapTotalLines )
			{
				break;
			}
			const short* srcRow = text + ( row % snapTotalLines ) * snapLineWidth;
			memcpy( legacyDrawRowsScratch.Ptr() + snapRowCount * snapLineWidth, srcRow, ( size_t )snapLineWidth * sizeof( short ) );
			snapRowCount++;
		}
	}

	// draw from the bottom up
	if( snapDisplay != snapCurrent )
	{
		// draw arrows to show the buffer is backscrolled
		renderSystem->SetColor( idStr::ColorForIndex( C_COLOR_WHITE ) );
		for( col = 0; col < snapLineWidth; col += 4 )
		{
			renderSystem->DrawSmallChar( LOCALSAFE_LEFT + ( col + 1 ) * SMALLCHAR_WIDTH, idMath::Ftoi( y ), '^' );
		}
		y -= SMALLCHAR_HEIGHT;
	}

	currentColor = idStr::ColorIndex( C_COLOR_WHITE );
	renderSystem->SetColor( idStr::ColorForIndex( currentColor ) );

	for( i = 0; i < snapRowCount; i++, y -= SMALLCHAR_HEIGHT )
	{
		if( y + SMALLCHAR_HEIGHT <= 0.0f )
		{
			break;
		}
		const short* text_p = legacyDrawRowsScratch.Ptr() + i * snapLineWidth;

		for( col = 0; col < snapLineWidth; col++ )
		{
			if( ( text_p[col] & 0xff ) == ' ' )
			{
				continue;
			}

			if( idStr::ColorIndex( text_p[col] >> 8 ) != currentColor )
			{
				currentColor = idStr::ColorIndex( text_p[col] >> 8 );
				renderSystem->SetColor( idStr::ColorForIndex( currentColor ) );
			}
			renderSystem->DrawSmallChar( LOCALSAFE_LEFT + ( col + 1 ) * SMALLCHAR_WIDTH, idMath::Ftoi( y ), text_p[col] & 0xff );
		}
	}

	// draw the input prompt, user text, and cursor if desired
	DrawInput();

	renderSystem->SetColor( colorWhite );
}


/*
==============
Draw

ForceFullScreen is used by the editor
==============
*/
void idConsoleLocal::Draw( bool forceFullScreen )
{
	Resize();

	if( forceFullScreen )
	{
		// if we are forced full screen because of a disconnect,
		// we want the console closed when we go back to a session state
		Close();
		// we are however catching keyboard input
		keyCatching = true;
	}

	Scroll();

	UpdateDisplayFraction();

	if( UseImGuiConsole() && !forceFullScreen )
	{
		if( legacyDrawRowsScratch.Allocated() > 0 )
		{
			legacyDrawRowsScratch.Clear();
		}
		if( displayFrac <= 0.0f && !con_noPrint.GetBool() )
		{
			DrawNotify();
		}
	}
	else
	{
		if( forceFullScreen )
		{
			DrawSolidConsole( 1.0f );
		}
		else if( displayFrac )
		{
			DrawSolidConsole( displayFrac );
		}
		else
		{
			// only draw the notify lines if the developer cvar is set,
			// or we are a debug build
			if( !con_noPrint.GetBool() )
			{
				DrawNotify();
			}
		}
	}

	float lefty = LOCALSAFE_TOP;
	float righty = LOCALSAFE_TOP;
	float centery = LOCALSAFE_TOP;

	if( com_showFPS.GetBool() )
	{
		righty = DrawFPS( righty );
	}

	DrawOverlayText( lefty, righty, centery );
	DrawDebugGraphs();
}

/*
========================
idConsoleLocal::PrintOverlay
========================
*/
void idConsoleLocal::PrintOverlay( idOverlayHandle& handle, justify_t justify, const char* text, ... )
{
	if( handle.index >= 0 && handle.index < overlayText.Num() )
	{
		if( overlayText[handle.index].time == handle.time )
		{
			return;
		}
	}

	char string[MAX_PRINT_MSG];
	va_list argptr;
	va_start( argptr, text );
	idStr::vsnPrintf( string, sizeof( string ), text, argptr );
	va_end( argptr );

	overlayText_t& overlay = overlayText.Alloc();
	overlay.text = string;
	overlay.justify = justify;
	overlay.time = Sys_Milliseconds();

	handle.index = overlayText.Num() - 1;
	handle.time = overlay.time;
}

/*
========================
idConsoleLocal::DrawOverlayText
========================
*/
void idConsoleLocal::DrawOverlayText( float& leftY, float& rightY, float& centerY )
{
	for( int i = 0; i < overlayText.Num(); i++ )
	{
		const idStr& text = overlayText[i].text;

		int maxWidth = 0;
		int numLines = 0;
		for( int j = 0; j < text.Length(); j++ )
		{
			int width = 1;
			for( ; j < text.Length() && text[j] != '\n'; j++ )
			{
				width++;
			}
			numLines++;
			if( width > maxWidth )
			{
				maxWidth = width;
			}
		}

		idVec4 bgColor( 0.0f, 0.0f, 0.0f, 0.75f );

		const float width = maxWidth * SMALLCHAR_WIDTH;
		const float height = numLines * ( SMALLCHAR_HEIGHT + 4 );
		const float bgAdjust = - 0.5f * SMALLCHAR_WIDTH;
		if( overlayText[i].justify == JUSTIFY_LEFT )
		{
			renderSystem->DrawFilled( bgColor, LOCALSAFE_LEFT + bgAdjust, leftY, width, height );
		}
		else if( overlayText[i].justify == JUSTIFY_RIGHT )
		{
			renderSystem->DrawFilled( bgColor, LOCALSAFE_RIGHT - width + bgAdjust, rightY, width, height );
		}
		else if( overlayText[i].justify == JUSTIFY_CENTER_LEFT || overlayText[i].justify == JUSTIFY_CENTER_RIGHT )
		{
			renderSystem->DrawFilled( bgColor, LOCALSAFE_LEFT + ( LOCALSAFE_WIDTH - width + bgAdjust ) * 0.5f, centerY, width, height );
		}
		else
		{
			assert( false );
		}

		idStr singleLine;
		for( int j = 0; j < text.Length(); j += singleLine.Length() + 1 )
		{
			singleLine = "";
			for( int k = j; k < text.Length() && text[k] != '\n'; k++ )
			{
				singleLine.Append( text[k] );
			}
			if( overlayText[i].justify == JUSTIFY_LEFT )
			{
				DrawTextLeftAlign( LOCALSAFE_LEFT, leftY, "%s", singleLine.c_str() );
			}
			else if( overlayText[i].justify == JUSTIFY_RIGHT )
			{
				DrawTextRightAlign( LOCALSAFE_RIGHT, rightY, "%s", singleLine.c_str() );
			}
			else if( overlayText[i].justify == JUSTIFY_CENTER_LEFT )
			{
				DrawTextLeftAlign( LOCALSAFE_LEFT + ( LOCALSAFE_WIDTH - width ) * 0.5f, centerY, "%s", singleLine.c_str() );
			}
			else if( overlayText[i].justify == JUSTIFY_CENTER_RIGHT )
			{
				DrawTextRightAlign( LOCALSAFE_LEFT + ( LOCALSAFE_WIDTH + width ) * 0.5f, centerY, "%s", singleLine.c_str() );
			}
			else
			{
				assert( false );
			}
		}
	}
	overlayText.SetNum( 0 );
}

/*
========================
idConsoleLocal::CreateGraph
========================
*/
idDebugGraph* idConsoleLocal::CreateGraph( int numItems )
{
	idDebugGraph* graph = new( TAG_SYSTEM ) idDebugGraph( numItems );
	debugGraphs.Append( graph );
	return graph;
}

/*
========================
idConsoleLocal::DestroyGraph
========================
*/
void idConsoleLocal::DestroyGraph( idDebugGraph* graph )
{
	debugGraphs.Remove( graph );
	delete graph;
}

/*
========================
idConsoleLocal::DrawDebugGraphs
========================
*/
void idConsoleLocal::DrawDebugGraphs()
{
	for( int i = 0; i < debugGraphs.Num(); i++ )
	{
		debugGraphs[i]->Render( renderSystem );
	}
}
