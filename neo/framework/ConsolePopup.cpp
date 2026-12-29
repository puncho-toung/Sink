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

#include "precompiled.h"
#pragma hdrstop

#include "ConsolePopup.h"
#include "ConsoleHistory.h"
#include "EditField.h"
#if !defined( CONSOLE_POPUP_NO_IMGUI )
#include "../imgui/BFGimgui.h"
#include "imgui_internal.h"
#include <cmath>
#endif

namespace
{
const int CON_MAX_REVERSE_QUERY_BYTES = 128;
const int CON_POPUP_INT16_MAX = 32767;

/*
========================
Con_Utf8ValidSeqLen
Validates a UTF-8 sequence starting at s[0] with remaining bytes available.
Returns 1..4 for a valid sequence, or 0 if invalid/incomplete.
========================
*/
int Con_Utf8ValidSeqLen( const unsigned char* s, int remaining )
{
	if( s == NULL || remaining <= 0 )
	{
		return 0;
	}

	const unsigned char b0 = s[0];
	if( b0 < 0x80 )
	{
		return 1;
	}
	if( b0 >= 0xC2 && b0 <= 0xDF )
	{
		if( remaining >= 2 && ( ( s[1] & 0xC0 ) == 0x80 ) )
		{
			return 2;
		}
		return 0;
	}
	if( b0 >= 0xE0 && b0 <= 0xEF )
	{
		if( remaining >= 3 && ( ( s[1] & 0xC0 ) == 0x80 ) && ( ( s[2] & 0xC0 ) == 0x80 ) )
		{
			if( ( b0 == 0xE0 && s[1] < 0xA0 ) || ( b0 == 0xED && s[1] >= 0xA0 ) )
			{
				return 0;
			}
			return 3;
		}
		return 0;
	}
	if( b0 >= 0xF0 && b0 <= 0xF4 )
	{
		if( remaining >= 4
			&& ( ( s[1] & 0xC0 ) == 0x80 )
			&& ( ( s[2] & 0xC0 ) == 0x80 )
			&& ( ( s[3] & 0xC0 ) == 0x80 ) )
		{
			if( ( b0 == 0xF0 && s[1] < 0x90 ) || ( b0 == 0xF4 && s[1] > 0x8F ) )
			{
				return 0;
			}
			return 4;
		}
		return 0;
	}
	return 0;
}

/*
========================
Con_Utf8PrevCodepoint
Steps back one UTF-8 codepoint from byte offset pos.
========================
*/
int Con_Utf8PrevCodepoint( const char* s, int pos )
{
	if( s == NULL || pos <= 0 )
	{
		return 0;
	}

	int p = pos - 1;
	int count = 1;
	while( p > 0 && count < 4 && ( ( static_cast<uint8>( s[p] ) & 0xC0 ) == 0x80 ) )
	{
		p--;
		count++;
	}

	if( pos - p > 1
		&& Con_Utf8ValidSeqLen( reinterpret_cast<const unsigned char*>( s + p ), pos - p ) != ( pos - p ) )
	{
		return pos - 1;
	}
	return p;
}

/*
========================
Con_Utf8EncodeCodepoint
Encodes a printable Unicode codepoint (matching SE_CHAR / idEditField::CharEvent) into 1..4 UTF-8 bytes.
========================
*/
int Con_Utf8EncodeCodepoint( int cp, char out[4] )
{
	if( cp < 0x20 || cp == 0x7F || cp > 0x10FFFF || ( cp >= 0xD800 && cp <= 0xDFFF ) )
	{
		return 0;
	}
	if( cp <= 0x7F )
	{
		out[0] = static_cast<char>( cp );
		return 1;
	}
	if( cp <= 0x7FF )
	{
		out[0] = static_cast<char>( 0xC0 | ( cp >> 6 ) );
		out[1] = static_cast<char>( 0x80 | ( cp & 0x3F ) );
		return 2;
	}
	if( cp <= 0xFFFF )
	{
		out[0] = static_cast<char>( 0xE0 | ( cp >> 12 ) );
		out[1] = static_cast<char>( 0x80 | ( ( cp >> 6 ) & 0x3F ) );
		out[2] = static_cast<char>( 0x80 | ( cp & 0x3F ) );
		return 3;
	}
	out[0] = static_cast<char>( 0xF0 | ( cp >> 18 ) );
	out[1] = static_cast<char>( 0x80 | ( ( cp >> 12 ) & 0x3F ) );
	out[2] = static_cast<char>( 0x80 | ( ( cp >> 6 ) & 0x3F ) );
	out[3] = static_cast<char>( 0x80 | ( cp & 0x3F ) );
	return 4;
}

/*
========================
Con_SetFieldLineAndCursor
Safely sets idEditField text and cursor, always clamping cursor to actual post-truncation length.
========================
*/
void Con_SetFieldLineAndCursor( idEditField& field, const char* text, int cursorByte )
{
	field.SetBuffer( ( text != NULL ) ? text : "" );
	const int actualLen = idStr::Length( field.GetBuffer() );
	field.SetCursor( idMath::ClampInt( 0, actualLen, cursorByte ) );
}

/*
========================
Con_IsModifierOnlyKey
True for standalone modifier / lock keys so holding Shift/Ctrl/Alt does not dismiss POPUP_ACTIVE.
========================
*/
bool Con_IsModifierOnlyKey( int key )
{
	switch( key )
	{
		case K_LSHIFT:
		case K_RSHIFT:
		case K_LCTRL:
		case K_RCTRL:
		case K_LALT:
		case K_RALT:
		case K_CAPSLOCK:
		case K_NUMLOCK:
		case K_SCROLL:
		case K_LWIN:
		case K_RWIN:
			return true;
		default:
			return false;
	}
}

/*
========================
Con_Utf8SnapBoundary
Snaps byteOffset into [0, len] and back to the start of its UTF-8 codepoint if inside a valid sequence.
========================
*/
int Con_Utf8SnapBoundary( const char* s, int len, int byteOffset )
{
	if( s == NULL || len <= 0 )
	{
		return 0;
	}

	const int pos = idMath::ClampInt( 0, len, byteOffset );
	if( pos <= 0 || pos >= len )
	{
		return pos;
	}
	if( ( static_cast<uint8>( s[pos] ) & 0xC0 ) != 0x80 )
	{
		return pos;
	}

	int p = pos - 1;
	int back = 1;
	while( p > 0 && back < 3 && ( ( static_cast<uint8>( s[p] ) & 0xC0 ) == 0x80 ) )
	{
		p--;
		back++;
	}

	const int validLen = Con_Utf8ValidSeqLen( reinterpret_cast<const unsigned char*>( s + p ), len - p );
	if( validLen > 1 && p + validLen > pos )
	{
		return p;
	}
	return pos;
}

#if !defined( CONSOLE_POPUP_NO_IMGUI )
/*
========================
Con_Utf8NextCodepoint
Advances one UTF-8 codepoint forward from pos within [0, len].
========================
*/
int Con_Utf8NextCodepoint( const char* s, int pos, int len )
{
	if( s == NULL || pos >= len )
	{
		return len;
	}
	const int validLen = Con_Utf8ValidSeqLen( reinterpret_cast<const unsigned char*>( s + pos ), len - pos );
	return pos + ( ( validLen > 0 ) ? validLen : 1 );
}

/*
========================
Con_Utf8CountCodepoints
Counts UTF-8 codepoints in s[start..end).
========================
*/
int Con_Utf8CountCodepoints( const char* s, int start, int end )
{
	if( s == NULL || end <= start )
	{
		return 0;
	}
	int cols = 0;
	int p = start;
	while( p < end )
	{
		p = Con_Utf8NextCodepoint( s, p, end );
		cols++;
	}
	return cols;
}

/*
========================
Con_Utf8AdvanceCodepoints
Advances from start by at most maxCols UTF-8 codepoints without splitting multi-byte sequences.
========================
*/
int Con_Utf8AdvanceCodepoints( const char* s, int start, int len, int maxCols )
{
	if( s == NULL || start >= len || maxCols <= 0 )
	{
		return Min( start, len );
	}
	int p = start;
	int cols = 0;
	while( p < len && cols < maxCols )
	{
		p = Con_Utf8NextCodepoint( s, p, len );
		cols++;
	}
	return p;
}

/*
========================
Con_DrawHighlightedText
Draws text at pos with optional [matchStart, matchStart + matchLen) range highlighted in highlightCol.
All slice boundaries are UTF-8-snapped and clamped to [0, len].
========================
*/
void Con_DrawHighlightedText( ImDrawList* dl, ImFont* font, float fontSize, const ImVec2& pos,
							  const char* text, int textLen, int matchStart, int matchLen,
							  ImU32 baseCol, ImU32 highlightCol )
{
	if( dl == NULL || font == NULL || text == NULL || textLen <= 0 )
	{
		return;
	}

	if( matchLen <= 0 || matchStart < 0 || matchStart >= textLen )
	{
		dl->AddText( font, fontSize, pos, baseCol, text, text + textLen );
		return;
	}

	const int hlStart = Con_Utf8SnapBoundary( text, textLen, matchStart );
	const int hlEnd = Con_Utf8SnapBoundary( text, textLen, Min( textLen, matchStart + matchLen ) );
	if( hlEnd <= hlStart )
	{
		dl->AddText( font, fontSize, pos, baseCol, text, text + textLen );
		return;
	}

	float penX = pos.x;
	if( hlStart > 0 )
	{
		dl->AddText( font, fontSize, ImVec2( penX, pos.y ), baseCol, text, text + hlStart );
		penX += font->CalcTextSizeA( fontSize, FLT_MAX, 0.0f, text, text + hlStart ).x;
	}

	dl->AddText( font, fontSize, ImVec2( penX, pos.y ), highlightCol, text + hlStart, text + hlEnd );
	penX += font->CalcTextSizeA( fontSize, FLT_MAX, 0.0f, text + hlStart, text + hlEnd ).x;

	if( hlEnd < textLen )
	{
		dl->AddText( font, fontSize, ImVec2( penX, pos.y ), baseCol, text + hlEnd, text + textLen );
	}
}
#endif
} // anonymous namespace

/*
========================
idConsoleInputController::idConsoleInputController
========================
*/
int Con_Utf8SnapToBoundary( const char* s, int len, int byteOffset )
{
	return Con_Utf8SnapBoundary( s, len, byteOffset );
}

idConsoleInputController::idConsoleInputController() :
	popupMode( POPUP_CLOSED ),
	selectedIndex( -1 ),
	selectionSerial( 1 ),
	justCycled( false ),
	swallowNextSpaceChar( false ),
	savedOriginalCursor( 0 ),
	reverseSearchActive( false ),
	reverseSearchFailed( false ),
	preSearchCursor( 0 ),
	reverseSelectedIdx( -1 ),
	reverseMatchStart( 0 ),
	reverseMatchLen( 0 )
{
	Reset();
}

/*
========================
idConsoleInputController::Reset
========================
*/
void idConsoleInputController::Reset()
{
	ClearCompletionState( true );
	ExitReverseSearch();
	swallowNextSpaceChar = false;
	if( ++selectionSerial == 0 )
	{
		selectionSerial = 1;
	}
}

/*
========================
idConsoleInputController::ClearCompletionState
========================
*/
void idConsoleInputController::ClearCompletionState( bool resetSession )
{
	popupMode = POPUP_CLOSED;
	selectedIndex = -1;
	justCycled = false;
	savedOriginalLine.Clear();
	savedOriginalCursor = 0;
	if( resetSession )
	{
		session.Reset();
	}
}

/*
========================
idConsoleInputController::ExitReverseSearch
========================
*/
void idConsoleInputController::ExitReverseSearch()
{
	reverseSearchActive = false;
	reverseSearchFailed = false;
	reverseSearchQuery.Clear();
	preSearchBuffer.Clear();
	preSearchCursor = 0;
	reverseSelectedIdx = -1;
	reverseMatchedLine.Clear();
	reverseMatchStart = 0;
	reverseMatchLen = 0;
	reverseMatchedLines.SetNum( 0 );
	reverseMatchStarts.SetNum( 0 );
}

/*
========================
idConsoleInputController::DismissPopup
========================
*/
void idConsoleInputController::DismissPopup()
{
	ClearCompletionState( true );
	if( reverseSearchActive )
	{
		ExitReverseSearch();
	}
}

/*
========================
idConsoleInputController::ApplyFrozenCandidate
Applies candIdx against savedOriginalLine while POPUP_ACTIVE keeps session frozen.
========================
*/
void idConsoleInputController::ApplyFrozenCandidate( int candIdx, idEditField& field )
{
	idStr outLine;
	int outCursor = 0;
	bool descendDir = false;
	if( session.ApplyCandidate( candIdx, savedOriginalLine.c_str(), MAX_EDIT_LINE, outLine, outCursor, descendDir ) )
	{
		Con_SetFieldLineAndCursor( field, outLine.c_str(), outCursor );
	}
}

/*
========================
idConsoleInputController::OnTextEdited
Re-gathers completion candidates in POPUP_PASSIVE without mutating field.
========================
*/
void idConsoleInputController::OnTextEdited( idEditField& field, const idConsoleHistory& history, bool allowPassivePopup )
{
	const char* buf = field.GetBuffer();
	if( !allowPassivePopup || buf == NULL || buf[0] == '\0' )
	{
		ClearCompletionState( true );
		return;
	}

	savedOriginalLine.Clear();
	savedOriginalCursor = 0;
	selectedIndex = -1;
	justCycled = false;

	session.Gather( buf, field.GetCursor(), &history );
	if( session.NumCandidates() > 0 || !session.GetHeaderHint().IsEmpty() )
	{
		popupMode = POPUP_PASSIVE;
	}
	else
	{
		popupMode = POPUP_CLOSED;
	}
}

/*
========================
idConsoleInputController::HandleKeyDown
========================
*/
conKeyResult_t idConsoleInputController::HandleKeyDown( int key, bool ctrl, bool shift, bool alt,
														idEditField& field, idConsoleHistory& history,
														bool useImGui, bool popupEnabled, int maxPopupRows )
{
	conKeyResult_t res;

	// Clear any stale one-shot space-swallow latch once another non-modifier key arrives.
	if( swallowNextSpaceChar && !Con_IsModifierOnlyKey( key ) && key != K_SPACE )
	{
		swallowNextSpaceChar = false;
	}

	// ------------------------------------------------------------------------
	// 1. Active Ctrl+R interactive reverse history search
	// ------------------------------------------------------------------------
	if( reverseSearchActive )
	{
		if( ( ctrl && !alt && key == K_R ) || ( !ctrl && !alt && key == K_UPARROW ) )
		{
			if( reverseMatchedLines.Num() > 0 )
			{
				reverseSelectedIdx = ( reverseSelectedIdx + 1 ) % reverseMatchedLines.Num();
				SyncReverseSearchSelection();
				selectionSerial++;
			}
			res.consumed = true;
			return res;
		}

		if( ( ctrl && !alt && key == K_S ) || ( !ctrl && !alt && key == K_DOWNARROW ) )
		{
			if( reverseMatchedLines.Num() > 0 )
			{
				reverseSelectedIdx = ( reverseSelectedIdx <= 0 )
					? ( reverseMatchedLines.Num() - 1 )
					: ( reverseSelectedIdx - 1 );
				SyncReverseSearchSelection();
				selectionSerial++;
			}
			res.consumed = true;
			return res;
		}

		if( key == K_BACKSPACE || ( ctrl && !alt && key == K_H ) )
		{
			PopReverseSearchCodepoint();
			RefreshReverseSearch( history, true );
			res.consumed = true;
			return res;
		}

		if( key == K_ESCAPE || ( ctrl && !alt && key == K_G ) )
		{
			Con_SetFieldLineAndCursor( field, preSearchBuffer.c_str(), preSearchCursor );
			ExitReverseSearch();
			res.consumed = true;
			return res;
		}

		if( key == K_TAB || key == K_RIGHTARROW || key == K_LEFTARROW || key == K_HOME || key == K_END )
		{
			if( !reverseSearchFailed && !reverseMatchedLine.IsEmpty() )
			{
				Con_SetFieldLineAndCursor( field, reverseMatchedLine.c_str(), reverseMatchedLine.Length() );
				history.ResetNavigation();
			}
			else
			{
				Con_SetFieldLineAndCursor( field, preSearchBuffer.c_str(), preSearchCursor );
			}
			ExitReverseSearch();
			res.consumed = true;
			return res;
		}

		if( key == K_ENTER || key == K_KP_ENTER )
		{
			if( !reverseSearchFailed && !reverseMatchedLine.IsEmpty() )
			{
				Con_SetFieldLineAndCursor( field, reverseMatchedLine.c_str(), reverseMatchedLine.Length() );
				history.ResetNavigation();
				ExitReverseSearch();
				res.consumed = true;
				res.executeLine = true;
				return res;
			}
			Con_SetFieldLineAndCursor( field, preSearchBuffer.c_str(), preSearchCursor );
			ExitReverseSearch();
			res.consumed = true;
			res.executeLine = false;
			return res;
		}

		// Swallow all other keys while reverse search is active so nothing leaks into field.
		res.consumed = true;
		return res;
	}

	// ------------------------------------------------------------------------
	// 2. Enter Ctrl+R reverse history search
	// ------------------------------------------------------------------------
	if( ctrl && !alt && key == K_R )
	{
		preSearchBuffer = field.GetBuffer();
		preSearchCursor = field.GetCursor();
		ClearCompletionState( true );
		reverseSearchActive = true;
		reverseSearchQuery.Clear();
		RefreshReverseSearch( history, true );
		res.consumed = true;
		return res;
	}

	// ------------------------------------------------------------------------
	// 3. State POPUP_CLOSED
	// ------------------------------------------------------------------------
	if( popupMode == POPUP_CLOSED )
	{
		if( key == K_TAB && !ctrl && !alt )
		{
			history.ResetNavigation();
			session.Gather( field.GetBuffer(), field.GetCursor(), &history );
			const int numCands = session.NumCandidates();

			if( numCands == 0 )
			{
				if( !session.GetHeaderHint().IsEmpty() && useImGui && popupEnabled )
				{
					popupMode = POPUP_PASSIVE;
					selectedIndex = -1;
					justCycled = false;
				}
				else
				{
					ClearCompletionState( true );
				}
				res.consumed = true;
				return res;
			}

			if( numCands == 1 )
			{
				idStr outLine;
				int outCursor = 0;
				bool descendDir = false;
				if( session.ApplyCandidate( 0, field.GetBuffer(), MAX_EDIT_LINE, outLine, outCursor, descendDir ) )
				{
					Con_SetFieldLineAndCursor( field, outLine.c_str(), outCursor );
					if( descendDir )
					{
						OnTextEdited( field, history, useImGui && popupEnabled );
					}
					else
					{
						ClearCompletionState( true );
					}
				}
				res.consumed = true;
				return res;
			}

			// Multiple candidates (> 1)
			if( !useImGui )
			{
				const idStr lcp = session.ComputeLongestCommonPrefix();
				if( lcp.Length() > session.GetActivePrefix().Length() )
				{
					conReplaceParams_t rp;
					rp.spanStart = session.GetActiveSpanStart();
					rp.spanEnd = session.GetActiveSpanEnd();
					rp.insertText = lcp.c_str();
					rp.isDirectory = false;
					rp.noTrailingSpace = true;
					rp.preserveOuterQuote = session.IsNestedBind();
					rp.outerHasCloseQuote = false;
					rp.expandCmdStart = -1;
					rp.expandCmdEnd = -1;
					rp.expandedCmdName = NULL;

					idStr lcpLine;
					const int lcpCursor = Con_ReplaceCompletionSpan( field.GetBuffer(), MAX_EDIT_LINE, rp, lcpLine );
					Con_SetFieldLineAndCursor( field, lcpLine.c_str(), lcpCursor );
					session.Gather( field.GetBuffer(), field.GetCursor(), &history );
				}

				if( session.NumCandidates() > 0 )
				{
					savedOriginalLine = field.GetBuffer();
					savedOriginalCursor = field.GetCursor();
					popupMode = POPUP_ACTIVE;
					selectedIndex = -1;
					justCycled = false;
					res.legacyPrintCandidates = true;
				}
				else
				{
					ClearCompletionState( true );
				}
				res.consumed = true;
				return res;
			}

			savedOriginalLine = field.GetBuffer();
			savedOriginalCursor = field.GetCursor();
			popupMode = POPUP_ACTIVE;
			selectedIndex = shift ? ( numCands - 1 ) : 0;
			selectionSerial++;
			ApplyFrozenCandidate( selectedIndex, field );
			justCycled = true;
			res.consumed = true;
			return res;
		}

		return res;
	}

	// ------------------------------------------------------------------------
	// 4. State POPUP_PASSIVE
	// ------------------------------------------------------------------------
	if( popupMode == POPUP_PASSIVE )
	{
		if( key == K_ENTER || key == K_KP_ENTER )
		{
			DismissPopup();
			return res; // consumed = false -> caller executes literal typed text
		}

		if( key == K_TAB && !ctrl && !alt )
		{
			history.ResetNavigation();
			const int numCands = session.NumCandidates();

			if( numCands == 0 )
			{
				// Keep headerHint visible if present.
				res.consumed = true;
				return res;
			}

			if( numCands == 1 )
			{
				idStr outLine;
				int outCursor = 0;
				bool descendDir = false;
				if( session.ApplyCandidate( 0, field.GetBuffer(), MAX_EDIT_LINE, outLine, outCursor, descendDir ) )
				{
					Con_SetFieldLineAndCursor( field, outLine.c_str(), outCursor );
					if( descendDir )
					{
						OnTextEdited( field, history, useImGui && popupEnabled );
					}
					else
					{
						ClearCompletionState( true );
					}
				}
				res.consumed = true;
				return res;
			}

			savedOriginalLine = field.GetBuffer();
			savedOriginalCursor = field.GetCursor();
			popupMode = POPUP_ACTIVE;
			selectedIndex = shift ? ( numCands - 1 ) : 0;
			selectionSerial++;
			ApplyFrozenCandidate( selectedIndex, field );
			justCycled = true;
			res.consumed = true;
			return res;
		}

		if( key == K_DOWNARROW && !ctrl && !alt && session.NumCandidates() > 0 )
		{
			history.ResetNavigation();
			savedOriginalLine = field.GetBuffer();
			savedOriginalCursor = field.GetCursor();
			popupMode = POPUP_ACTIVE;
			selectedIndex = 0;
			selectionSerial++;
			ApplyFrozenCandidate( selectedIndex, field );
			justCycled = true;
			res.consumed = true;
			return res;
		}

		if( key == K_UPARROW && !ctrl && !alt )
		{
			DismissPopup();
			return res; // consumed = false -> caller navigates history
		}

		if( key == K_ESCAPE )
		{
			DismissPopup();
			res.consumed = true;
			return res;
		}

		return res;
	}

	// ------------------------------------------------------------------------
	// 5. State POPUP_ACTIVE (session remains frozen to savedOriginalLine)
	// ------------------------------------------------------------------------
	const int numCands = session.NumCandidates();
	if( numCands <= 0 )
	{
		DismissPopup();
		return res;
	}

	if( ( key == K_TAB || key == K_DOWNARROW ) && !ctrl && !alt )
	{
		if( key == K_TAB && shift )
		{
			selectedIndex = ( selectedIndex <= 0 ) ? ( numCands - 1 ) : ( selectedIndex - 1 );
		}
		else
		{
			selectedIndex = ( selectedIndex < 0 || selectedIndex + 1 >= numCands ) ? 0 : ( selectedIndex + 1 );
		}
		selectionSerial++;
		ApplyFrozenCandidate( selectedIndex, field );
		justCycled = true;
		res.consumed = true;
		return res;
	}

	if( key == K_UPARROW && !ctrl && !alt )
	{
		selectedIndex = ( selectedIndex <= 0 ) ? ( numCands - 1 ) : ( selectedIndex - 1 );
		selectionSerial++;
		ApplyFrozenCandidate( selectedIndex, field );
		justCycled = true;
		res.consumed = true;
		return res;
	}

	if( ( key == K_PGDN || key == K_PGUP ) && !ctrl && !alt )
	{
		const int step = Max( 1, idMath::ClampInt( 4, 20, maxPopupRows ) - 1 );
		const int baseIdx = ( selectedIndex < 0 ) ? 0 : selectedIndex;
		selectedIndex = ( key == K_PGDN )
			? idMath::ClampInt( 0, numCands - 1, baseIdx + step )
			: idMath::ClampInt( 0, numCands - 1, baseIdx - step );
		selectionSerial++;
		ApplyFrozenCandidate( selectedIndex, field );
		justCycled = true;
		res.consumed = true;
		return res;
	}

	if( key == K_ESCAPE )
	{
		Con_SetFieldLineAndCursor( field, savedOriginalLine.c_str(), savedOriginalCursor );
		ClearCompletionState( true );
		res.consumed = true;
		return res;
	}

	if( key == K_ENTER || key == K_KP_ENTER )
	{
		const bool isDir = ( selectedIndex >= 0
							 && selectedIndex < numCands
							 && ( session.GetCandidates()[selectedIndex].candFlags & CMD_CAND_DIRECTORY ) != 0 );
		if( isDir )
		{
			ClearCompletionState( true );
			if( useImGui && popupEnabled )
			{
				OnTextEdited( field, history, true );
			}
			res.consumed = true;
			res.executeLine = false;
			return res;
		}

		if( justCycled )
		{
			ClearCompletionState( true );
			res.consumed = true;
			res.executeLine = false;
			return res;
		}

		ClearCompletionState( true );
		res.consumed = true;
		res.executeLine = true;
		return res;
	}

	// Do not dismiss POPUP_ACTIVE when pressing bare modifiers (e.g. Shift before Shift+Tab).
	if( Con_IsModifierOnlyKey( key ) )
	{
		return res;
	}

	// Space commits current POPUP_ACTIVE text verbatim. If ApplyCandidate already placed a
	// trailing space before cursor, swallow the paired SE_CHAR(' ') and open next-arg popup.
	if( key == K_SPACE && !ctrl && !alt )
	{
		const char* buf = field.GetBuffer();
		const int bufLen = idStr::Length( buf );
		const int cur = field.GetCursor();
		if( cur > 0 && cur <= bufLen && buf[cur - 1] == ' ' )
		{
			ClearCompletionState( true );
			swallowNextSpaceChar = true;
			OnTextEdited( field, history, useImGui && popupEnabled );
			res.consumed = true;
			return res;
		}
		ClearCompletionState( true );
		return res;
	}

	// Navigation / editing keys commit the current field as-is and fall through to idEditField.
	ClearCompletionState( true );
	return res;
}

/*
========================
idConsoleInputController::HandleCharEvent
========================
*/
bool idConsoleInputController::HandleCharEvent( int ch, idEditField& field, idConsoleHistory& history,
												bool useImGui, bool popupEnabled )
{
	if( swallowNextSpaceChar )
	{
		swallowNextSpaceChar = false;
		if( ch == ' ' )
		{
			return true;
		}
	}

	if( reverseSearchActive )
	{
		char utf8[4];
		const int utf8Len = Con_Utf8EncodeCodepoint( ch, utf8 );
		if( utf8Len > 0 && reverseSearchQuery.Length() + utf8Len <= CON_MAX_REVERSE_QUERY_BYTES )
		{
			reverseSearchQuery.Append( utf8, utf8Len );
			RefreshReverseSearch( history, true );
		}
		return true;
	}

	if( popupMode == POPUP_ACTIVE )
	{
		// Commit current field text verbatim (never restore savedOriginalLine or truncate).
		if( ch == ' ' )
		{
			const char* buf = field.GetBuffer();
			const int bufLen = idStr::Length( buf );
			const int cur = field.GetCursor();
			if( cur > 0 && cur <= bufLen && buf[cur - 1] == ' ' )
			{
				ClearCompletionState( true );
				OnTextEdited( field, history, useImGui && popupEnabled );
				return true;
			}
		}

		ClearCompletionState( true );
		return false;
	}

	return false;
}

/*
========================
idConsoleInputController::ApplyMouseAccept
========================
*/
void idConsoleInputController::ApplyMouseAccept( int rowIdx, idEditField& field, idConsoleHistory& history, bool popupEnabled )
{
	if( reverseSearchActive )
	{
		if( rowIdx >= 0 && rowIdx < reverseMatchedLines.Num() )
		{
			Con_SetFieldLineAndCursor( field, reverseMatchedLines[rowIdx].c_str(), reverseMatchedLines[rowIdx].Length() );
			history.ResetNavigation();
			DismissPopup();
		}
		return;
	}

	if( rowIdx < 0 || rowIdx >= session.NumCandidates() )
	{
		return;
	}

	const char* srcLine = ( popupMode == POPUP_ACTIVE ) ? savedOriginalLine.c_str() : field.GetBuffer();
	idStr outLine;
	int outCursor = 0;
	bool descendDir = false;
	if( !session.ApplyCandidate( rowIdx, srcLine, MAX_EDIT_LINE, outLine, outCursor, descendDir ) )
	{
		return;
	}

	Con_SetFieldLineAndCursor( field, outLine.c_str(), outCursor );
	history.ResetNavigation();
	ClearCompletionState( true );

	const char* finalBuf = field.GetBuffer();
	const int finalLen = idStr::Length( finalBuf );
	const int finalCur = field.GetCursor();
	const bool trailingSpaceAtCursor = ( finalCur > 0 && finalCur <= finalLen && finalBuf[finalCur - 1] == ' ' );
	if( descendDir || ( popupEnabled && trailingSpaceAtCursor ) )
	{
		OnTextEdited( field, history, popupEnabled );
	}
}

/*
========================
idConsoleInputController::PrintLegacyCandidates
Prints already-gathered completion candidates for legacy console mode without re-querying.
========================
*/
void idConsoleInputController::PrintLegacyCandidates( int maxPrint ) const
{
	if( common == NULL )
	{
		return;
	}

	const idList<conCandidate_t>& cands = session.GetCandidates();
	const int total = cands.Num();
	if( total <= 0 )
	{
		return;
	}

	const int limit = ( maxPrint > 0 ) ? Min( total, maxPrint ) : 0;
	for( int i = 0; i < limit; i++ )
	{
		const conCandidate_t& c = cands[i];
		const char* label = c.displayLabel.IsEmpty() ? c.insertArg.c_str() : c.displayLabel.c_str();
		const bool hasBadge = !c.badge.IsEmpty();
		const bool hasSummary = !c.summary.IsEmpty();

		if( hasBadge && hasSummary )
		{
			common->Printf( "  %-28s %-20s %s\n", label, c.badge.c_str(), c.summary.c_str() );
		}
		else if( hasBadge )
		{
			common->Printf( "  %-28s %s\n", label, c.badge.c_str() );
		}
		else if( hasSummary )
		{
			common->Printf( "  %-28s %s\n", label, c.summary.c_str() );
		}
		else
		{
			common->Printf( "  %s\n", label );
		}
	}

	if( total > limit )
	{
		common->Printf( "  ... (%d more matches)\n", total - limit );
	}
}

/*
========================
idConsoleInputController::RefreshReverseSearch
========================
*/
void idConsoleInputController::RefreshReverseSearch( const idConsoleHistory& history, bool resetSelection )
{
	history.GatherMatches( reverseSearchQuery.c_str(), conUiSnapshot_t::MAX_POPUP_ROWS, reverseMatchOffsets );

	reverseMatchedLines.SetNum( 0 );
	reverseMatchStarts.SetNum( 0 );

	const bool hasQuery = !reverseSearchQuery.IsEmpty();
	for( int i = 0; i < reverseMatchOffsets.Num(); i++ )
	{
		idStr line = history.GetFromNewest( reverseMatchOffsets[i] );
		if( line.IsEmpty() )
		{
			continue;
		}
		int matchPos = 0;
		if( hasQuery )
		{
			matchPos = idStr::FindText( line.c_str(), reverseSearchQuery.c_str(), false );
			if( matchPos < 0 )
			{
				matchPos = 0;
			}
		}
		reverseMatchedLines.Append( line );
		reverseMatchStarts.Append( matchPos );
	}

	reverseSearchFailed = ( reverseMatchedLines.Num() == 0 );
	if( reverseSearchFailed )
	{
		reverseSelectedIdx = -1;
		reverseMatchedLine.Clear();
		reverseMatchStart = 0;
		reverseMatchLen = 0;
	}
	else
	{
		if( resetSelection || reverseSelectedIdx < 0 || reverseSelectedIdx >= reverseMatchedLines.Num() )
		{
			reverseSelectedIdx = 0;
		}
		SyncReverseSearchSelection();
	}

	selectionSerial++;
}

/*
========================
idConsoleInputController::SyncReverseSearchSelection
========================
*/
void idConsoleInputController::SyncReverseSearchSelection()
{
	if( reverseSelectedIdx >= 0 && reverseSelectedIdx < reverseMatchedLines.Num() )
	{
		reverseMatchedLine = reverseMatchedLines[reverseSelectedIdx];
		reverseMatchStart = reverseMatchStarts[reverseSelectedIdx];
		reverseMatchLen = reverseSearchQuery.IsEmpty() ? 0 : reverseSearchQuery.Length();
		if( reverseMatchStart < 0 || reverseMatchStart + reverseMatchLen > reverseMatchedLine.Length() )
		{
			reverseMatchStart = 0;
			reverseMatchLen = 0;
		}
	}
	else
	{
		reverseMatchedLine.Clear();
		reverseMatchStart = 0;
		reverseMatchLen = 0;
	}
}

/*
========================
idConsoleInputController::PopReverseSearchCodepoint
Removes one trailing UTF-8 codepoint from reverseSearchQuery.
========================
*/
void idConsoleInputController::PopReverseSearchCodepoint()
{
	const int len = reverseSearchQuery.Length();
	if( len <= 0 )
	{
		return;
	}
	const int prev = Con_Utf8PrevCodepoint( reverseSearchQuery.c_str(), len );
	reverseSearchQuery.CapLength( prev );
}

/*
========================
idConsoleInputController::BuildSnapshot
Populates conUiSnapshot_t while reusing out.rows capacity.
========================
*/
void idConsoleInputController::BuildSnapshot( const idEditField& field, bool overstrikeMode, conUiSnapshot_t& out ) const
{
	out.inputBuffer = field.GetBuffer();
	out.cursorByte = field.GetCursor();
	out.scrollCols = field.GetScroll();
	out.overstrikeMode = overstrikeMode;

	out.popupMode = popupMode;
	out.selectionSerial = selectionSerial;

	out.reverseSearchActive = reverseSearchActive;
	out.reverseSearchFailed = reverseSearchFailed;
	out.reverseSearchQuery = reverseSearchQuery;
	out.reverseSearchMatchedLine = reverseMatchedLine;
	out.reverseSearchMatchStart = reverseMatchStart;
	out.reverseSearchMatchLen = reverseMatchLen;

	if( reverseSearchActive )
	{
		out.activeSpanStart = 0;
		out.activeSpanEnd = 0;
		out.inlineGhostSuffix.Clear();
		out.headerHint.Clear();
		out.selectedRow = reverseSelectedIdx;
		out.totalCandidates = reverseMatchedLines.Num();

		const int rowCount = Min( conUiSnapshot_t::MAX_POPUP_ROWS, reverseMatchedLines.Num() );
		out.rows.SetNum( rowCount );

		const int queryLen = reverseSearchQuery.Length();
		for( int i = 0; i < rowCount; i++ )
		{
			conPopupRowSnap_t& row = out.rows[i];
			row.label = reverseMatchedLines[i];
			row.badge = "[HIST]";
			row.summary.Clear();
			row.kind = CON_CAND_HISTORY;
			row.candFlags = CMD_CAND_NONE;
			row.matchTier = ( queryLen == 0 ) ? CON_TIER_PREFIX_ICASE : CON_TIER_SUBSTRING;
			row.rawFlags = 0;

			const int ms = reverseMatchStarts[i];
			if( queryLen > 0
				&& ms >= 0
				&& ms + queryLen <= row.label.Length()
				&& ms <= CON_POPUP_INT16_MAX
				&& queryLen <= CON_POPUP_INT16_MAX )
			{
				row.matchStart = static_cast<int16>( ms );
				row.matchLen = static_cast<int16>( queryLen );
			}
			else
			{
				row.matchStart = 0;
				row.matchLen = 0;
			}
		}
		return;
	}

	out.activeSpanStart = session.GetActiveSpanStart();
	out.activeSpanEnd = session.GetActiveSpanEnd();
	out.inlineGhostSuffix = ( popupMode == POPUP_PASSIVE && session.NumCandidates() > 0 )
		? session.GetInlineGhostSuffix( 0 )
		: idStr();
	out.selectedRow = ( popupMode == POPUP_ACTIVE ) ? selectedIndex : -1;

	if( popupMode == POPUP_CLOSED )
	{
		out.headerHint.Clear();
		out.totalCandidates = 0;
		out.rows.SetNum( 0 );
		return;
	}

	out.headerHint = session.GetHeaderHint();
	const idList<conCandidate_t>& cands = session.GetCandidates();
	out.totalCandidates = cands.Num();

	const int rowCount = Min( conUiSnapshot_t::MAX_POPUP_ROWS, cands.Num() );
	out.rows.SetNum( rowCount );
	for( int i = 0; i < rowCount; i++ )
	{
		const conCandidate_t& c = cands[i];
		conPopupRowSnap_t& row = out.rows[i];
		row.label = c.displayLabel.IsEmpty() ? c.insertArg : c.displayLabel;
		row.badge = c.badge;
		row.summary = c.summary;
		row.kind = c.kind;
		row.candFlags = c.candFlags;
		row.matchTier = c.matchTier;
		row.matchStart = c.matchStart;
		row.matchLen = c.matchLen;
		row.rawFlags = c.rawFlags;
	}
}

#if !defined( CONSOLE_POPUP_NO_IMGUI )
/*
========================
Con_DrawImGuiInputBar
Lock-free renderer for the obsidian+gold console input bar, inline ghost suffix,
and Ctrl+R reverse-search prompt pill.
========================
*/
void Con_DrawImGuiInputBar( const conUiSnapshot_t& snap, const conImGuiInputDrawParams_t& params,
							conUiIntents_t& outIntents, float& outAnchorX )
{
	const float safeCharW = Max( 1.0f, params.charW );
	const float inputAvailW = Max( 80.0f, params.inputAvailW );
	const float inputBarH = Max( 12.0f, params.inputBarH );
	const ImVec2 inputPos( params.inputPosX, params.inputPosY );
	const ImVec2 inputMax( inputPos.x + inputAvailW, inputPos.y + inputBarH );

	ImDrawList* dl = ImGui::GetWindowDrawList();
	ImFont* font = ImGui::GetFont();
	const float fontSize = ImGui::GetFontSize();
	const ImGuiIO& io = ImGui::GetIO();

	dl->AddRectFilled( inputPos, inputMax, IM_COL32( 16, 18, 22, 235 ), 2.0f );
	dl->AddRect( inputPos, inputMax, IM_COL32( 173, 161, 92, 130 ), 2.0f, 0, 1.0f );

	const int visibleCols = idMath::ClampInt( 32, MAX_EDIT_LINE - 1,
											  static_cast<int>( floorf( ( inputAvailW - safeCharW * 3.0f ) / safeCharW ) ) );
	outIntents.inputVisibleCols = visibleCols;

	const float inputTextY = inputPos.y + ( inputBarH - fontSize ) * 0.5f;

	dl->PushClipRect( inputPos, inputMax, true );

	if( snap.reverseSearchActive )
	{
		char pillBuf[192];
		const int pillLen = idStr::snPrintf( pillBuf, sizeof( pillBuf ), "bck-i-search: %s", snap.reverseSearchQuery.c_str() );
		const int safePillLen = ( pillLen > 0 ) ? Min( pillLen, ( int )sizeof( pillBuf ) - 1 ) : ( int )strlen( pillBuf );

		const float pillPadX = 6.0f;
		const float pillTextW = font->CalcTextSizeA( fontSize, FLT_MAX, 0.0f,
													 pillBuf, pillBuf + safePillLen ).x;
		const float maxPillW = Max( 60.0f, inputAvailW * 0.55f );
		const float pillW = Min( maxPillW, pillTextW + pillPadX * 2.0f );
		const ImVec2 pillMin( inputPos.x + 4.0f, inputPos.y + 2.0f );
		const ImVec2 pillMax( pillMin.x + pillW, inputMax.y - 2.0f );

		const ImU32 pillFill = snap.reverseSearchFailed
			? IM_COL32( 110, 26, 24, 235 )
			: IM_COL32( 32, 30, 18, 235 );
		const ImU32 pillBorder = snap.reverseSearchFailed
			? IM_COL32( 235, 86, 80, 240 )
			: IM_COL32( 173, 161, 92, 210 );
		const ImU32 pillTextCol = snap.reverseSearchFailed
			? IM_COL32( 255, 224, 220, 255 )
			: IM_COL32( 230, 209, 115, 255 );

		dl->AddRectFilled( pillMin, pillMax, pillFill, 2.0f );
		dl->AddRect( pillMin, pillMax, pillBorder, 2.0f, 0, 1.0f );

		dl->PushClipRect( ImVec2( pillMin.x + 2.0f, pillMin.y ), ImVec2( pillMax.x - 2.0f, pillMax.y ), true );
		dl->AddText( font, fontSize, ImVec2( pillMin.x + pillPadX, inputTextY ), pillTextCol,
					 pillBuf, pillBuf + safePillLen );
		dl->PopClipRect();

		const float matchX = pillMax.x + 8.0f;
		if( !snap.reverseSearchFailed && !snap.reverseSearchMatchedLine.IsEmpty() )
		{
			Con_DrawHighlightedText( dl, font, fontSize, ImVec2( matchX, inputTextY ),
									 snap.reverseSearchMatchedLine.c_str(),
									 snap.reverseSearchMatchedLine.Length(),
									 snap.reverseSearchMatchStart,
									 snap.reverseSearchMatchLen,
									 IM_COL32( 242, 242, 238, 255 ),
									 IM_COL32( 230, 209, 115, 255 ) );
		}
		else if( snap.reverseSearchFailed )
		{
			dl->AddText( font, fontSize, ImVec2( matchX, inputTextY ),
						 IM_COL32( 205, 110, 106, 220 ), "(no matching history)" );
		}

		outAnchorX = params.inputPosX + 6.0f;
		dl->PopClipRect();

		ImGui::SetCursorScreenPos( inputPos );
		ImGui::InvisibleButton( "##ConsoleInputClick", ImVec2( inputAvailW, inputBarH ) );
		return;
	}

	const char* editBuf = snap.inputBuffer.c_str();
	const int editLen = snap.inputBuffer.Length();
	const int cursorByte = Con_Utf8SnapBoundary( editBuf, editLen, idMath::ClampInt( 0, editLen, snap.cursorByte ) );

	int prestep = Con_Utf8SnapBoundary( editBuf, editLen, idMath::ClampInt( 0, editLen, snap.scrollCols ) );
	const int totalCols = Con_Utf8CountCodepoints( editBuf, 0, editLen );
	if( totalCols < visibleCols )
	{
		prestep = 0;
	}
	else
	{
		if( cursorByte < prestep )
		{
			prestep = cursorByte;
		}
		while( prestep < cursorByte && Con_Utf8CountCodepoints( editBuf, prestep, cursorByte ) >= visibleCols )
		{
			prestep = Con_Utf8NextCodepoint( editBuf, prestep, editLen );
		}
		while( prestep > 0 && Con_Utf8CountCodepoints( editBuf, prestep, editLen ) + 1 < visibleCols )
		{
			const int prev = Con_Utf8PrevCodepoint( editBuf, prestep );
			if( prev == prestep )
			{
				break;
			}
			prestep = prev;
		}
		prestep = Con_Utf8SnapBoundary( editBuf, editLen, prestep );
	}

	const int drawEnd = Con_Utf8AdvanceCodepoints( editBuf, prestep, editLen, visibleCols );
	const float promptX = inputPos.x + 6.0f;
	const float textStartX = promptX + safeCharW * 1.4f;

	// Gold ']' prompt
	dl->AddText( font, fontSize, ImVec2( promptX, inputTextY ), IM_COL32( 173, 161, 92, 255 ), "]" );

	// Visible input buffer slice
	if( drawEnd > prestep )
	{
		dl->AddText( font, fontSize, ImVec2( textStartX, inputTextY ),
					 IM_COL32( 242, 242, 238, 255 ), editBuf + prestep, editBuf + drawEnd );
	}

	// Cursor screen X position
	const int curVisByte = idMath::ClampInt( prestep, drawEnd, cursorByte );
	const float curOffsetX = ( curVisByte > prestep )
		? font->CalcTextSizeA( fontSize, FLT_MAX, 0.0f, editBuf + prestep, editBuf + curVisByte ).x
		: 0.0f;
	const float curX = textStartX + curOffsetX;

	// Muted-gold inline ghost suffix in POPUP_PASSIVE (only when nothing visible follows cursor)
	if( snap.popupMode == POPUP_PASSIVE && !snap.inlineGhostSuffix.IsEmpty() )
	{
		bool trailingAllSpace = true;
		for( int k = cursorByte; k < editLen; k++ )
		{
			if( static_cast<uint8>( editBuf[k] ) > 0x20 )
			{
				trailingAllSpace = false;
				break;
			}
		}
		if( trailingAllSpace )
		{
			dl->AddText( font, fontSize, ImVec2( curX, inputTextY ),
						 IM_COL32( 173, 161, 92, 107 ),
						 snap.inlineGhostSuffix.c_str(),
						 snap.inlineGhostSuffix.c_str() + snap.inlineGhostSuffix.Length() );
		}
	}

	// Blinking cursor ('_' insert / translucent gold block overstrike)
	if( params.keyCatching && !params.saveModalOpen && ( ( ( params.nowMs / 450 ) & 1 ) == 0 ) )
	{
		if( snap.overstrikeMode )
		{
			dl->AddRectFilled( ImVec2( curX, inputTextY ),
							   ImVec2( curX + safeCharW, inputTextY + fontSize ),
							   IM_COL32( 230, 209, 115, 160 ) );
		}
		else
		{
			const float underY = inputTextY + fontSize - 2.0f;
			dl->AddRectFilled( ImVec2( curX, underY ),
							   ImVec2( curX + safeCharW, underY + 2.0f ),
							   IM_COL32( 230, 209, 115, 255 ) );
		}
	}

	// Anchor popup at activeSpanStart
	const int clampedSpanStart = Con_Utf8SnapBoundary( editBuf, editLen,
													   idMath::ClampInt( 0, editLen, snap.activeSpanStart ) );
	if( clampedSpanStart <= prestep )
	{
		outAnchorX = textStartX;
	}
	else
	{
		const int visSpanStart = Min( drawEnd, clampedSpanStart );
		outAnchorX = textStartX + font->CalcTextSizeA( fontSize, FLT_MAX, 0.0f,
													   editBuf + prestep, editBuf + visSpanStart ).x;
	}

	dl->PopClipRect();

	// Click-to-place cursor (UTF-8-safe byte boundary)
	ImGui::SetCursorScreenPos( inputPos );
	if( ImGui::InvisibleButton( "##ConsoleInputClick", ImVec2( inputAvailW, inputBarH ) ) )
	{
		const float relX = io.MousePos.x - textStartX;
		int targetByte = prestep;
		if( relX > 0.0f && drawEnd > prestep )
		{
			float prevX = 0.0f;
			int p = prestep;
			while( p < drawEnd )
			{
				const int next = Con_Utf8NextCodepoint( editBuf, p, drawEnd );
				const float nextX = font->CalcTextSizeA( fontSize, FLT_MAX, 0.0f, editBuf + prestep, editBuf + next ).x;
				if( relX < ( prevX + nextX ) * 0.5f )
				{
					targetByte = p;
					break;
				}
				prevX = nextX;
				p = next;
				targetByte = p;
			}
		}

		outIntents.clickInputValid = true;
		outIntents.clickInputByte = Con_Utf8SnapBoundary( editBuf, editLen, idMath::ClampInt( 0, editLen, targetByte ) );
		outIntents.targetPublishSerial = snap.publishSerial;
	}
}

/*
========================
Con_DrawImGuiCompletionPopup
Lock-free renderer for the floating obsidian+gold completion / reverse-search popup.
========================
*/
void Con_DrawImGuiCompletionPopup( const conUiSnapshot_t& snap, const conImGuiInputDrawParams_t& params,
								   float anchorX, uint32& inOutLastScrollSerial, conUiIntents_t& outIntents )
{
	if( !params.keyCatching || params.saveModalOpen || params.contextMenuOpen )
	{
		inOutLastScrollSerial = 0;
		return;
	}
	if( snap.popupMode == POPUP_CLOSED && !snap.reverseSearchActive )
	{
		inOutLastScrollSerial = 0;
		return;
	}
	if( snap.rows.Num() == 0 && snap.headerHint.IsEmpty() && !snap.reverseSearchActive )
	{
		inOutLastScrollSerial = 0;
		return;
	}

	ImFont* font = ImGui::GetFont();
	const float fontSize = ImGui::GetFontSize();
	const float displayW = Max( 320.0f, params.displayW );
	const float displayH = Max( 200.0f, params.displayH );
	const float scrollBarW = idMath::ClampFloat( 8.0f, 16.0f, 10.0f * ( fontSize / 13.0f ) );

	const int clampedMaxRows = idMath::ClampInt( 4, 20, params.maxPopupRows );
	const int numRows = snap.rows.Num();
	const int visibleRows = idMath::ClampInt( 0, clampedMaxRows, numRows );
	const float rowH = Max( fontSize + 6.0f, 18.0f );

	char headerBuf[256];
	headerBuf[0] = '\0';
	const char* headerPtr = headerBuf;
	int headerLen = 0;
	if( snap.reverseSearchActive )
	{
		if( snap.reverseSearchFailed )
		{
			idStr::Copynz( headerBuf, "Reverse history search (no matches)", sizeof( headerBuf ) );
			headerLen = ( int )strlen( headerBuf );
		}
		else if( snap.totalCandidates > numRows )
		{
			const int n = idStr::snPrintf( headerBuf, sizeof( headerBuf ), "Reverse history search (%d of %d matches)", numRows, snap.totalCandidates );
			headerLen = ( n > 0 ) ? Min( n, ( int )sizeof( headerBuf ) - 1 ) : ( int )strlen( headerBuf );
		}
		else
		{
			const int n = idStr::snPrintf( headerBuf, sizeof( headerBuf ), "Reverse history search (%d %s)", snap.totalCandidates,
										   ( snap.totalCandidates == 1 ) ? "match" : "matches" );
			headerLen = ( n > 0 ) ? Min( n, ( int )sizeof( headerBuf ) - 1 ) : ( int )strlen( headerBuf );
		}
	}
	else if( !snap.headerHint.IsEmpty() )
	{
		headerPtr = snap.headerHint.c_str();
		headerLen = snap.headerHint.Length();
	}
	else if( snap.totalCandidates > numRows )
	{
		const int n = idStr::snPrintf( headerBuf, sizeof( headerBuf ), "%d of %d matches", numRows, snap.totalCandidates );
		headerLen = ( n > 0 ) ? Min( n, ( int )sizeof( headerBuf ) - 1 ) : ( int )strlen( headerBuf );
	}

	const bool showHeader = ( headerLen > 0 );
	const float headerH = showHeader ? ( fontSize + 8.0f ) : 0.0f;
	const float headerSep = ( showHeader && visibleRows > 0 ) ? 1.0f : 0.0f;

	// Scan all snapshot rows (capped at MAX_POPUP_ROWS = 256) so scrolled badges/summaries are never hidden.
	bool anyBadge = false;
	bool anySummary = false;
	float maxLabelW = 0.0f;
	float maxBadgeW = 0.0f;
	float maxSummaryW = 0.0f;
	for( int i = 0; i < numRows; i++ )
	{
		const conPopupRowSnap_t& row = snap.rows[i];
		if( !row.label.IsEmpty() )
		{
			const float w = font->CalcTextSizeA( fontSize, FLT_MAX, 0.0f,
												 row.label.c_str(), row.label.c_str() + row.label.Length() ).x;
			if( w > maxLabelW )
			{
				maxLabelW = w;
			}
		}
		if( !row.badge.IsEmpty() )
		{
			anyBadge = true;
			const float w = font->CalcTextSizeA( fontSize, FLT_MAX, 0.0f,
												 row.badge.c_str(), row.badge.c_str() + row.badge.Length() ).x;
			if( w > maxBadgeW )
			{
				maxBadgeW = w;
			}
		}
		if( !row.summary.IsEmpty() )
		{
			anySummary = true;
			const float w = font->CalcTextSizeA( fontSize, FLT_MAX, 0.0f,
												 row.summary.c_str(), row.summary.c_str() + row.summary.Length() ).x;
			if( w > maxSummaryW )
			{
				maxSummaryW = w;
			}
		}
	}

	const float maxPopupW = Max( 120.0f, Min( 860.0f, displayW - 8.0f ) );
	const float minPopupW = Min( 340.0f, maxPopupW );
	const float hdrW = showHeader
		? ( font->CalcTextSizeA( fontSize, FLT_MAX, 0.0f,
								 headerPtr, headerPtr + headerLen ).x + 24.0f )
		: 0.0f;

	float desiredW = hdrW;
	if( visibleRows > 0 )
	{
		const float rowContentW = 24.0f + scrollBarW
			+ Min( maxLabelW, 300.0f )
			+ ( anyBadge ? ( 14.0f + Min( maxBadgeW, 240.0f ) ) : 0.0f )
			+ ( anySummary ? ( 14.0f + Min( maxSummaryW, 340.0f ) ) : 0.0f );
		desiredW = Max( desiredW, rowContentW );
	}
	const float popupW = idMath::ClampFloat( minPopupW, maxPopupW, desiredW );

	const float padY = 4.0f;
	const float chromeH = padY * 2.0f + headerH + headerSep;
	float listH = static_cast<float>( visibleRows ) * rowH;
	float popupH = chromeH + listH;

	const float maxPopupX = Max( 4.0f, displayW - popupW - 4.0f );
	const float popupX = idMath::ClampFloat( 4.0f, maxPopupX, anchorX );

	const float belowY = params.inputPosY + params.inputBarH + 2.0f;
	const float availBelow = Max( 0.0f, displayH - 4.0f - belowY );
	const float availAbove = Max( 0.0f, params.inputPosY - 6.0f );

	float popupY = belowY;
	if( popupH <= availBelow )
	{
		popupY = belowY;
	}
	else if( popupH <= availAbove )
	{
		popupY = Max( 4.0f, params.inputPosY - popupH - 2.0f );
	}
	else if( availAbove > availBelow )
	{
		popupH = Max( chromeH, availAbove );
		listH = Max( 0.0f, popupH - chromeH );
		popupY = Max( 4.0f, params.inputPosY - popupH - 2.0f );
	}
	else
	{
		popupH = Max( chromeH, availBelow );
		listH = Max( 0.0f, popupH - chromeH );
		popupY = belowY;
	}

	// Scoped obsidian+gold popup styling (never mutates global ImGui::GetStyle())
	int pushedColors = 0;
	int pushedVars = 0;

	ImGui::PushStyleColor( ImGuiCol_WindowBg, ImVec4( 0.035f, 0.038f, 0.045f, 0.96f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_ChildBg, ImVec4( 0.0f, 0.0f, 0.0f, 0.0f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_Border, ImVec4( 0.68f, 0.63f, 0.36f, 0.85f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_Text, ImVec4( 0.92f, 0.92f, 0.90f, 1.00f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_ScrollbarBg, ImVec4( 0.03f, 0.035f, 0.045f, 0.70f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_ScrollbarGrab, ImVec4( 0.32f, 0.30f, 0.21f, 0.88f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_ScrollbarGrabHovered, ImVec4( 0.68f, 0.63f, 0.36f, 0.92f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_ScrollbarGrabActive, ImVec4( 0.88f, 0.80f, 0.46f, 1.00f ) ); pushedColors++;

	ImGui::PushStyleVar( ImGuiStyleVar_WindowRounding, 2.0f ); pushedVars++;
	ImGui::PushStyleVar( ImGuiStyleVar_WindowBorderSize, 1.0f ); pushedVars++;
	ImGui::PushStyleVar( ImGuiStyleVar_WindowPadding, ImVec2( 0.0f, padY ) ); pushedVars++;
	ImGui::PushStyleVar( ImGuiStyleVar_ItemSpacing, ImVec2( 0.0f, 0.0f ) ); pushedVars++;
	ImGui::PushStyleVar( ImGuiStyleVar_ScrollbarRounding, 2.0f ); pushedVars++;
	ImGui::PushStyleVar( ImGuiStyleVar_ScrollbarSize, scrollBarW ); pushedVars++;

	ImGui::SetNextWindowPos( ImVec2( popupX, popupY ), ImGuiCond_Always );
	ImGui::SetNextWindowSize( ImVec2( popupW, popupH ), ImGuiCond_Always );

	const ImGuiWindowFlags popupFlags =
		ImGuiWindowFlags_NoTitleBar |
		ImGuiWindowFlags_NoResize |
		ImGuiWindowFlags_NoMove |
		ImGuiWindowFlags_NoSavedSettings |
		ImGuiWindowFlags_NoFocusOnAppearing |
		ImGuiWindowFlags_NoNav |
		ImGuiWindowFlags_NoDocking |
		ImGuiWindowFlags_NoScrollbar |
		ImGuiWindowFlags_NoScrollWithMouse;

	bool popupHovered = false;
	if( ImGui::Begin( "##DevConsoleCompletionPopup", NULL, popupFlags ) )
	{
		ImGui::BringWindowToDisplayFront( ImGui::GetCurrentWindow() );
		popupHovered = ImGui::IsWindowHovered( ImGuiHoveredFlags_RootAndChildWindows );

		ImDrawList* winDl = ImGui::GetWindowDrawList();
		const ImVec2 winPos = ImGui::GetWindowPos();
		const float winW = ImGui::GetWindowWidth();

		if( showHeader )
		{
			const ImVec2 hdrPos = ImGui::GetCursorScreenPos();
			const ImVec2 hdrMax( winPos.x + winW, hdrPos.y + headerH );
			winDl->AddRectFilled( hdrPos, hdrMax, IM_COL32( 22, 24, 29, 235 ) );
			if( visibleRows > 0 )
			{
				winDl->AddLine( ImVec2( winPos.x + 1.0f, hdrMax.y ),
								ImVec2( winPos.x + winW - 1.0f, hdrMax.y ),
								IM_COL32( 173, 161, 92, 95 ), 1.0f );
			}
			const ImU32 hdrCol = ( snap.reverseSearchActive && snap.reverseSearchFailed )
				? IM_COL32( 235, 110, 102, 255 )
				: IM_COL32( 212, 194, 112, 255 );
			winDl->PushClipRect( ImVec2( hdrPos.x + 8.0f, hdrPos.y ),
								 ImVec2( hdrMax.x - 8.0f, hdrMax.y ), true );
			winDl->AddText( font, fontSize,
							ImVec2( hdrPos.x + 8.0f, hdrPos.y + ( headerH - fontSize ) * 0.5f ),
							hdrCol, headerPtr, headerPtr + headerLen );
			winDl->PopClipRect();
			ImGui::Dummy( ImVec2( winW, headerH + headerSep ) );
		}

		if( visibleRows > 0 )
		{
			const ImGuiWindowFlags childFlags = ImGuiWindowFlags_NoNav;
			if( ImGui::BeginChild( "##DevConsolePopupScroll", ImVec2( winW, listH ), false, childFlags ) )
			{
				if( ImGui::IsWindowHovered() )
				{
					popupHovered = true;
				}

				if( snap.selectionSerial != inOutLastScrollSerial )
				{
					if( snap.selectedRow >= 0 && snap.selectedRow < numRows )
					{
						const float targetTop = static_cast<float>( snap.selectedRow ) * rowH;
						const float targetBot = targetTop + rowH;
						const float curScroll = ImGui::GetScrollY();
						const float viewH = ImGui::GetWindowHeight();
						if( targetTop < curScroll )
						{
							ImGui::SetScrollY( targetTop );
						}
						else if( targetBot > curScroll + viewH )
						{
							ImGui::SetScrollY( Max( 0.0f, targetBot - viewH ) );
						}
					}
					else
					{
						ImGui::SetScrollY( 0.0f );
					}
					inOutLastScrollSerial = snap.selectionSerial;
				}

				ImDrawList* childDl = ImGui::GetWindowDrawList();
				const float contentAvailW = Max( 60.0f, ImGui::GetContentRegionAvail().x );
				const float padLeft = 8.0f;
				const float padRight = 8.0f;
				const float colGap = 10.0f;
				const float innerW = Max( 40.0f, contentAvailW - padLeft - padRight );

				// Compute 3 aligned column widths: Token | Badge/Value | Description
				float col1W = innerW;
				float col2W = 0.0f;
				float col3W = 0.0f;
				if( snap.reverseSearchActive )
				{
					col2W = anyBadge ? idMath::ClampFloat( 48.0f, 80.0f, maxBadgeW + 4.0f ) : 0.0f;
					col1W = Max( 40.0f, innerW - ( ( col2W > 0.0f ) ? ( col2W + colGap ) : 0.0f ) );
				}
				else if( anyBadge && anySummary )
				{
					col1W = idMath::ClampFloat( innerW * 0.24f, innerW * 0.42f, maxLabelW + 8.0f );
					col2W = idMath::ClampFloat( innerW * 0.16f, innerW * 0.34f, maxBadgeW + 8.0f );
					col3W = Max( 0.0f, innerW - col1W - col2W - colGap * 2.0f );
					if( col3W < 60.0f )
					{
						const float deficit = 60.0f - col3W;
						col2W = Max( 40.0f, col2W - deficit * 0.5f );
						col1W = Max( 60.0f, col1W - deficit * 0.5f );
						col3W = Max( 0.0f, innerW - col1W - col2W - colGap * 2.0f );
					}
				}
				else if( anyBadge )
				{
					col2W = idMath::ClampFloat( innerW * 0.22f, innerW * 0.48f, maxBadgeW + 8.0f );
					col1W = Max( 40.0f, innerW - col2W - colGap );
				}
				else if( anySummary )
				{
					col1W = idMath::ClampFloat( innerW * 0.28f, innerW * 0.52f, maxLabelW + 8.0f );
					col3W = Max( 0.0f, innerW - col1W - colGap );
				}

				const ImU32 colGoldBright32 = IM_COL32( 230, 209, 115, 255 );
				const ImU32 colDescMuted32 = IM_COL32( 152, 155, 162, 255 );

				ImGuiListClipper clipper;
				clipper.Begin( numRows, rowH );
				while( clipper.Step() )
				{
					for( int rowIdx = clipper.DisplayStart; rowIdx < clipper.DisplayEnd; rowIdx++ )
					{
						if( rowIdx < 0 || rowIdx >= numRows )
						{
							continue;
						}

						const conPopupRowSnap_t& row = snap.rows[rowIdx];
						const ImVec2 rowPos = ImGui::GetCursorScreenPos();
						const float rowW = Max( contentAvailW, ImGui::GetContentRegionAvail().x );
						const ImVec2 rowMax( rowPos.x + rowW, rowPos.y + rowH );

						ImGui::PushID( rowIdx );
						const bool clicked = ImGui::InvisibleButton( "##ConPopupRow", ImVec2( rowW, rowH ) );
						const bool hovered = ImGui::IsItemHovered();
						ImGui::PopID();

						if( clicked )
						{
							outIntents.acceptCandidateIdx = rowIdx;
							outIntents.targetPublishSerial = snap.publishSerial;
						}

						const bool isSelected = ( rowIdx == snap.selectedRow );
						if( isSelected )
						{
							childDl->AddRectFilled( rowPos, rowMax, IM_COL32( 58, 52, 28, 225 ) );
							childDl->AddRectFilled( rowPos, ImVec2( rowPos.x + 2.0f, rowMax.y ), colGoldBright32 );
						}
						else if( hovered )
						{
							childDl->AddRectFilled( rowPos, rowMax, IM_COL32( 36, 35, 24, 185 ) );
						}
						else if( ( rowIdx & 1 ) != 0 )
						{
							childDl->AddRectFilled( rowPos, rowMax, IM_COL32( 16, 18, 22, 90 ) );
						}

						const float textY = rowPos.y + ( rowH - fontSize ) * 0.5f;
						const float col1X = rowPos.x + padLeft;

						// Column 1: Token (matched substring in colGoldBright)
						ImU32 tokenBaseCol = IM_COL32( 236, 236, 232, 255 );
						if( ( row.candFlags & CMD_CAND_DIRECTORY ) != 0 )
						{
							tokenBaseCol = IM_COL32( 218, 204, 146, 255 );
						}
						else if( ( row.candFlags & CMD_CAND_READONLY ) != 0 )
						{
							tokenBaseCol = IM_COL32( 186, 186, 182, 255 );
						}

						childDl->PushClipRect( ImVec2( col1X, rowPos.y ),
											   ImVec2( col1X + col1W, rowMax.y ), true );
						Con_DrawHighlightedText( childDl, font, fontSize, ImVec2( col1X, textY ),
												 row.label.c_str(), row.label.Length(),
												 row.matchStart, row.matchLen,
												 tokenBaseCol, colGoldBright32 );
						childDl->PopClipRect();

						// Column 2: Badge / Value
						float nextX = col1X + col1W + colGap;
						if( col2W > 0.0f )
						{
							if( !row.badge.IsEmpty() )
							{
								ImU32 badgeCol = IM_COL32( 168, 178, 192, 230 );
								if( row.kind == CON_CAND_HISTORY )
								{
									badgeCol = IM_COL32( 173, 161, 92, 225 );
								}
								else if( row.kind == CON_CAND_CMD )
								{
									badgeCol = ( ( row.rawFlags & CMD_FL_CHEAT ) != 0 )
										? IM_COL32( 230, 158, 72, 240 )
										: IM_COL32( 173, 161, 92, 230 );
								}
								else if( row.kind == CON_CAND_CVAR )
								{
									badgeCol = ( ( row.candFlags & CMD_CAND_READONLY ) != 0 )
										? IM_COL32( 210, 122, 110, 235 )
										: IM_COL32( 186, 198, 214, 240 );
								}

								childDl->PushClipRect( ImVec2( nextX, rowPos.y ),
													   ImVec2( nextX + col2W, rowMax.y ), true );
								childDl->AddText( font, fontSize, ImVec2( nextX, textY ), badgeCol,
												  row.badge.c_str(), row.badge.c_str() + row.badge.Length() );
								childDl->PopClipRect();
							}
							nextX += col2W + colGap;
						}

						// Column 3: Description in muted gray
						if( col3W > 0.0f && !row.summary.IsEmpty() )
						{
							childDl->PushClipRect( ImVec2( nextX, rowPos.y ),
												   ImVec2( nextX + col3W, rowMax.y ), true );
							childDl->AddText( font, fontSize, ImVec2( nextX, textY ), colDescMuted32,
											  row.summary.c_str(), row.summary.c_str() + row.summary.Length() );
							childDl->PopClipRect();
						}
					}
				}
			}
			ImGui::EndChild();
		}
	}
	ImGui::End();

	ImGui::PopStyleVar( pushedVars );
	ImGui::PopStyleColor( pushedColors );

	const ImGuiIO& io = ImGui::GetIO();
	const bool mouseInPopupRect =
		( io.MousePos.x >= popupX && io.MousePos.x <= popupX + popupW
		  && io.MousePos.y >= popupY && io.MousePos.y <= popupY + popupH );
	popupHovered = popupHovered || mouseInPopupRect;

	const bool mouseInInputBar =
		( io.MousePos.x >= params.inputPosX && io.MousePos.x <= params.inputPosX + params.inputAvailW
		  && io.MousePos.y >= params.inputPosY && io.MousePos.y <= params.inputPosY + params.inputBarH );

	if( ImGui::IsMouseClicked( 0 ) && !popupHovered && !mouseInInputBar )
	{
		outIntents.dismissPopup = true;
		outIntents.targetPublishSerial = snap.publishSerial;
	}
}
#endif
