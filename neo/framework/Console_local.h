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

#ifndef __CONSOLE_LOCAL_H__
#define __CONSOLE_LOCAL_H__

#include "ConsoleHistory.h"
#include "ConsoleLog.h"
#include "ConsoleSaveModal.h"
#include "ConsolePopup.h"
#include "../imgui/BFGimgui.h"

#include <atomic>

#define	CON_TEXTSIZE			0x30000
#define	NUM_CON_TIMES			4
#define CONSOLE_FIRSTREPEAT		200
#define CONSOLE_REPEAT			100

struct overlayText_t
{
	idStr			text;
	justify_t		justify;
	int				time;
};

// the console will query the cvar and command systems for
// command completion information

class idConsoleLocal : public idConsole
{
public:
	virtual	void		Init();
	virtual void		Shutdown();
	virtual	bool		ProcessEvent( const sysEvent_t* event, bool forceAccept );
	virtual	bool		Active();
	virtual	void		ClearNotifyLines();
	virtual void		Open();
	virtual	void		Close();
	virtual	void		Print( const char* text );
	virtual	void		Draw( bool forceFullScreen );

	virtual void		PrintOverlay( idOverlayHandle& handle, justify_t justify, const char* text, ... );

	virtual idDebugGraph* 	CreateGraph( int numItems );
	virtual void			DestroyGraph( idDebugGraph* graph );

	virtual void		DrawImGuiStats();

	virtual bool		IsVisible();
	virtual bool		WantsImGuiInput();
	virtual bool		IsModalOpen();
	virtual void		DrawImGuiConsole();
	virtual void		ServiceMainThreadActions();
	virtual uint64		GetLastImGuiDrawMicroSec() const;

	void				Dump( const char* toFile, bool viewOnly = false );
	void				Clear();

private:
	bool				UseImGuiConsole() const;
	size_t				GetMaxHistoryBytes() const;
	void				SetToast( const char* msg, bool isError );
	void				NotifyShellMouseLeave();
	void				PublishUiSnapshot();
	void				ExecuteInputLine();
	void				ClearLogBuffer();

	void				Resize();

	void				KeyDownEvent( int key );

	void				Linefeed();
	void				LinefeedLocked( bool stampNotifyTime );
	void				AppendLegacyTextLocked( const char* txt, uint32 len, bool stampNotifyTime, int initialColor = -1 );
	void				RehydrateLegacyTextFromSessionLog();

	void				PageUp();
	void				PageDown();
	void				Top();
	void				Bottom();

	void				DrawInput();
	void				DrawNotify();
	void				DrawSolidConsole( float frac );

	void				Scroll();
	void				SetDisplayFraction( float frac );
	void				UpdateDisplayFraction();

	void				DrawTextLeftAlign( float x, float& y, const char* text, ... );
	void				DrawTextRightAlign( float x, float& y, const char* text, ... );

	bool				SampleFPS( int& outFps, float& outCpuUsage, float& outGpuUsage );
	float				DrawFPS( float y );

	void				DrawOverlayText( float& leftY, float& rightY, float& centerY );
	void				DrawDebugGraphs();

	//============================

	// allow these constants to be adjusted for HMD
	int					LOCALSAFE_LEFT;
	int					LOCALSAFE_RIGHT;
	int					LOCALSAFE_TOP;
	int					LOCALSAFE_BOTTOM;
	int					LOCALSAFE_WIDTH;
	int					LOCALSAFE_HEIGHT;
	int					LINE_WIDTH;
	int					TOTAL_LINES;

	bool				keyCatching;

	short				text[CON_TEXTSIZE];
	int					current;		// line where next message will be printed
	int					x;				// offset in current line for next print
	int					display;		// bottom of console displays this line
	int					lastKeyEvent;	// time of last key event for scroll delay
	int					nextKeyEvent;	// keyboard repeat rate

	float				displayFrac;	// approaches finalFrac at con_speed
	float				finalFrac;		// 0.0 to 1.0 lines of console to display
	int					fracTime;		// time of last displayFrac update

	int					vislines;		// in scanlines

	int					times[NUM_CON_TIMES];	// cls.realtime time the line was generated
	// for transparent notify lines
	idVec4				color;

	idEditField			consoleField;

	idList< overlayText_t >	overlayText;
	idList< idDebugGraph*> debugGraphs;

	int					lastVirtualScreenWidth;
	int					lastVirtualScreenHeight;

	static const int	FPS_FRAMES = 6;
	static const int	FPS_FRAMES_HISTORY = 90;
	float				fpsPreviousTimes[FPS_FRAMES];
	float				fpsPreviousCpuUsage[FPS_FRAMES];
	float				fpsPreviousGpuUsage[FPS_FRAMES];
	float				fpsPreviousTimesNormalized[FPS_FRAMES_HISTORY];
	int					fpsIndex;
	int					fpsPrevious;
	int					fpsValuesOffset;

	static idCVar		con_speed;
	static idCVar		con_notifyTime;
	static idCVar		con_noPrint;
	static idCVar		con_heightFrac;
	static idCVar		con_fontScale;
	static idCVar		con_maxHistoryMB;
	static idCVar		con_legacyDraw;
	static idCVar		con_completionPopup;
	static idCVar		con_completionMaxRows;

	// Structured session log, wrap cache, save modal, and ImGui console state
	idSysMutex			consoleMutex;
	idConsoleLog		sessionLog;
	idConsoleWrapCache	wrapCache;
	idConsoleSaveModal	saveModal;

	bool				filterWarnHitchOnly;
	bool				wordWrap;
	bool				autoScroll;
	int					pendingPageScroll;
	bool				pendingJumpTop;
	bool				pendingJumpBottom;

	float				mouseX;
	float				mouseY;
	bool				mouseSeen;
	bool				swallowNextGraveChar;
	bool				draggingBorder;
	bool				draggingFontSlider;
	std::atomic<bool>	liveFontScalePending;
	float				liveFontScale;
	bool				compactOpen;
	bool				isShutdown;
	int					lastImGuiContextGen;
	std::atomic<uint64>	lastImGuiDrawUs;

	uint32				lastTotalVisualRows;
	uint64				pausedAtSeq;
	uint64				pausedAtWarnHitchCount;
	uint64				contextMenuLineSeq;

	// SMP completion/input snapshot & UI intents bridge
	idConsoleInputController	inputController;		// main thread ONLY
	conUiSnapshot_t				uiSnapshot;				// protected by consoleMutex
	conUiSnapshot_t				stagingSnapshot;		// main thread scratch, avoids realloc
	conUiSnapshot_t				drawSnapshot;			// game/render thread scratch, avoids realloc
	conUiIntents_t				uiIntents;				// protected by consoleMutex
	std::atomic<bool>			rowContextMenuOpen;
	bool						lastPublishedOverstrike;
	uint64						nextPublishSerial;
	uint32						lastPopupScrollSerial;
	int							lastAppliedInputCols;
	int							lastSentInputVisibleCols = 0;
	const ImFont*				cachedVerBannerFont = NULL;
	float						cachedVerBannerFontSize = 0.0f;
	float						cachedVerBannerW = 0.0f;
	bool						legacyTextDirty = false;
	std::atomic<bool>			imguiConsoleActive{ false };
	idList<short>				legacyDrawRowsScratch;	// lock-free DrawSolidConsole text scratch

	// Deferred main-thread actions triggered from DrawImGuiConsole() (guarded by consoleMutex)
	bool				pendingOpenSaveModal;
	bool				pendingOpenSaveModalWarnOnly;
	bool				pendingInputReset;
	bool				pendingClipboardValid;
	idStr				pendingClipboardText;
	bool				pendingHeightFracSave;
	float				pendingHeightFracValue;
	bool				pendingFontScaleSave;
	float				pendingFontScaleValue;

	idStr				toastMsg;
	int					toastExpireMs;
	bool				toastIsError;

	struct clippedRowScratch_t
	{
		uint64			lineSeq;
		uint32			textOffset;
		uint16			textLen;
		uint8			flags;
		uint8			startColor;
		uint8			isContinuation;
		ImVec2			screenPos;
	};
	idList<clippedRowScratch_t>	clippedRows;
	idList<char>				clippedChars;
};

static ID_INLINE void Con_ClearUiIntents( conUiIntents_t& intents )
{
	intents.ResetOneShot();
	intents.inputVisibleCols = 0;
}

#endif // !__CONSOLE_LOCAL_H__
