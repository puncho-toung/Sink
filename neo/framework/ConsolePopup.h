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

#ifndef __CONSOLEPOPUP_H__
#define __CONSOLEPOPUP_H__

/*
===============================================================================

	Developer console 3-state completion controller, interactive Ctrl+R
	reverse history search, lock-free UI snapshot/intent bridge, and scoped
	Dear ImGui obsidian+gold input bar and completion popup renderers.

===============================================================================
*/

#include "ConsoleCompletion.h"

class idEditField;
class idConsoleHistory;

struct conPopupRowSnap_t
{
	idStr	label;
	idStr	badge;
	idStr	summary;
	uint8	kind = CON_CAND_ARG;
	uint8	candFlags = CMD_CAND_NONE;
	uint8	matchTier = CON_TIER_PREFIX_ICASE;
	int16	matchStart = 0;
	int16	matchLen = 0;
	int32	rawFlags = 0;
};

int Con_Utf8SnapToBoundary( const char* s, int len, int byteOffset );

struct conUiSnapshot_t
{
	static const int MAX_POPUP_ROWS = 256;

	uint64						publishSerial = 0;
	idStr						inputBuffer;
	int							cursorByte = 0;
	int							scrollCols = 0;
	int							activeSpanStart = 0;
	int							activeSpanEnd = 0;
	idStr						inlineGhostSuffix;
	bool						overstrikeMode = false;

	uint8						popupMode = POPUP_CLOSED;
	int							selectedRow = -1;
	uint32						selectionSerial = 0;
	int							totalCandidates = 0;
	idStr						headerHint;

	bool						reverseSearchActive = false;
	bool						reverseSearchFailed = false;
	idStr						reverseSearchQuery;
	idStr						reverseSearchMatchedLine;
	int							reverseSearchMatchStart = 0;
	int							reverseSearchMatchLen = 0;

	idList<conPopupRowSnap_t>	rows;

	void Clear()
	{
		publishSerial = 0;
		inputBuffer.Clear();
		cursorByte = 0;
		scrollCols = 0;
		activeSpanStart = 0;
		activeSpanEnd = 0;
		inlineGhostSuffix.Clear();
		overstrikeMode = false;
		popupMode = POPUP_CLOSED;
		selectedRow = -1;
		selectionSerial = 0;
		totalCandidates = 0;
		headerHint.Clear();
		reverseSearchActive = false;
		reverseSearchFailed = false;
		reverseSearchQuery.Clear();
		reverseSearchMatchedLine.Clear();
		reverseSearchMatchStart = 0;
		reverseSearchMatchLen = 0;
		rows.SetNum( 0 );
	}

	// Reuses existing idList and idStr storage instead of idList::operator='s Clear() + delete[].
	void CopyFrom( const conUiSnapshot_t& src )
	{
		if( this == &src )
		{
			return;
		}
		publishSerial = src.publishSerial;
		inputBuffer = src.inputBuffer;
		cursorByte = src.cursorByte;
		scrollCols = src.scrollCols;
		activeSpanStart = src.activeSpanStart;
		activeSpanEnd = src.activeSpanEnd;
		inlineGhostSuffix = src.inlineGhostSuffix;
		overstrikeMode = src.overstrikeMode;
		popupMode = src.popupMode;
		selectedRow = src.selectedRow;
		selectionSerial = src.selectionSerial;
		totalCandidates = src.totalCandidates;
		headerHint = src.headerHint;
		reverseSearchActive = src.reverseSearchActive;
		reverseSearchFailed = src.reverseSearchFailed;
		reverseSearchQuery = src.reverseSearchQuery;
		reverseSearchMatchedLine = src.reverseSearchMatchedLine;
		reverseSearchMatchStart = src.reverseSearchMatchStart;
		reverseSearchMatchLen = src.reverseSearchMatchLen;

		const int n = src.rows.Num();
		rows.SetNum( n );
		for( int i = 0; i < n; i++ )
		{
			conPopupRowSnap_t& dstRow = rows[i];
			const conPopupRowSnap_t& srcRow = src.rows[i];
			dstRow.label = srcRow.label;
			dstRow.badge = srcRow.badge;
			dstRow.summary = srcRow.summary;
			dstRow.kind = srcRow.kind;
			dstRow.candFlags = srcRow.candFlags;
			dstRow.matchTier = srcRow.matchTier;
			dstRow.matchStart = srcRow.matchStart;
			dstRow.matchLen = srcRow.matchLen;
			dstRow.rawFlags = srcRow.rawFlags;
		}
	}
};

struct conUiIntents_t
{
	int		acceptCandidateIdx = -1;
	bool	dismissPopup = false;
	bool	clickInputValid = false;
	int		clickInputByte = 0;
	uint64	targetPublishSerial = 0;
	int		inputVisibleCols = 0;

	void ResetOneShot()
	{
		acceptCandidateIdx = -1;
		dismissPopup = false;
		clickInputValid = false;
		clickInputByte = 0;
		targetPublishSerial = 0;
	}
};

struct conKeyResult_t
{
	bool	consumed = false;
	bool	executeLine = false;
	bool	legacyPrintCandidates = false;
};

class idConsoleInputController
{
public:
	idConsoleInputController();

	void			Reset();
	void			DismissPopup();

	uint8			GetPopupMode() const { return popupMode; }
	bool			IsPopupOpen() const { return popupMode != POPUP_CLOSED; }
	bool			IsReverseSearchActive() const { return reverseSearchActive; }
	int				GetSelectedIndex() const { return selectedIndex; }
	const idConsoleCompletionSession& GetSession() const { return session; }

	void			OnTextEdited( idEditField& field, const idConsoleHistory& history, bool allowPassivePopup );
	conKeyResult_t	HandleKeyDown( int key, bool ctrl, bool shift, bool alt,
								   idEditField& field, idConsoleHistory& history,
								   bool useImGui, bool popupEnabled, int maxPopupRows );
	bool			HandleCharEvent( int ch, idEditField& field, idConsoleHistory& history,
									 bool useImGui, bool popupEnabled );
	void			ApplyMouseAccept( int rowIdx, idEditField& field, idConsoleHistory& history, bool popupEnabled );
	void			PrintLegacyCandidates( int maxPrint = 32 ) const;
	void			BuildSnapshot( const idEditField& field, bool overstrikeMode, conUiSnapshot_t& out ) const;

private:
	void			ClearCompletionState( bool resetSession );
	void			ExitReverseSearch();
	void			ApplyFrozenCandidate( int candIdx, idEditField& field );
	void			RefreshReverseSearch( const idConsoleHistory& history, bool resetSelection );
	void			SyncReverseSearchSelection();
	void			PopReverseSearchCodepoint();

	idConsoleCompletionSession	session;
	uint8						popupMode;
	int							selectedIndex;
	uint32						selectionSerial;
	bool						justCycled;
	bool						swallowNextSpaceChar;
	idStr						savedOriginalLine;
	int							savedOriginalCursor;

	bool						reverseSearchActive;
	bool						reverseSearchFailed;
	idStr						reverseSearchQuery;
	idStr						preSearchBuffer;
	int							preSearchCursor;
	int							reverseSelectedIdx;
	idStr						reverseMatchedLine;
	int							reverseMatchStart;
	int							reverseMatchLen;
	idList<int>					reverseMatchOffsets;
	idList<idStr>				reverseMatchedLines;
	idList<int>					reverseMatchStarts;
};

#if !defined( CONSOLE_POPUP_NO_IMGUI )
struct conImGuiInputDrawParams_t
{
	float	inputPosX = 0.0f;
	float	inputPosY = 0.0f;
	float	inputAvailW = 80.0f;
	float	inputBarH = 24.0f;
	float	consoleH = 300.0f;
	float	displayW = 1280.0f;
	float	displayH = 720.0f;
	float	charW = 7.0f;
	int		nowMs = 0;
	int		maxPopupRows = 10;
	bool	keyCatching = false;
	bool	saveModalOpen = false;
	bool	contextMenuOpen = false;
};

void Con_DrawImGuiInputBar( const conUiSnapshot_t& snap, const conImGuiInputDrawParams_t& params,
							conUiIntents_t& outIntents, float& outAnchorX );
void Con_DrawImGuiCompletionPopup( const conUiSnapshot_t& snap, const conImGuiInputDrawParams_t& params,
								   float anchorX, uint32& inOutLastScrollSerial, conUiIntents_t& outIntents );
#endif

#endif /* !__CONSOLEPOPUP_H__ */
