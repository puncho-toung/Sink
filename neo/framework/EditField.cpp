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

static autoComplete_t	globalAutoComplete;

/*
===============
Utf8ValidSequenceLen
===============
*/
static int Utf8ValidSequenceLen( const unsigned char* s, int remaining )
{
	if( remaining <= 0 )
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
		if( remaining >= 4 && ( ( s[1] & 0xC0 ) == 0x80 ) && ( ( s[2] & 0xC0 ) == 0x80 ) && ( ( s[3] & 0xC0 ) == 0x80 ) )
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
===============
Utf8PrevCodepoint
===============
*/
static int Utf8PrevCodepoint( const char* buf, int pos )
{
	if( pos <= 0 )
	{
		return 0;
	}
	int p = pos - 1;
	int count = 1;
	while( p > 0 && count < 4 && ( ( ( unsigned char )buf[p] & 0xC0 ) == 0x80 ) )
	{
		p--;
		count++;
	}
	// Only consume multi-byte sequence if buf[p..pos) is a valid UTF-8 codepoint;
	// otherwise treat an orphan continuation byte as a single byte so preceding chars are preserved.
	if( pos - p > 1 && Utf8ValidSequenceLen( ( const unsigned char* )( buf + p ), pos - p ) != ( pos - p ) )
	{
		return pos - 1;
	}
	return p;
}

/*
===============
Utf8NextCodepoint
===============
*/
static int Utf8NextCodepoint( const char* buf, int pos, int len )
{
	if( pos >= len )
	{
		return len;
	}
	const int validLen = Utf8ValidSequenceLen( ( const unsigned char* )( buf + pos ), len - pos );
	return pos + ( ( validLen > 0 ) ? validLen : 1 );
}

/*
===============
Utf8StripIncompleteTail
===============
*/
static void Utf8StripIncompleteTail( char* buf )
{
	int len = ( int )strlen( buf );
	if( len <= 0 )
	{
		return;
	}
	// Walk back at most 3 continuation bytes to inspect the final sequence lead byte.
	int p = len - 1;
	int back = 0;
	while( p > 0 && back < 3 && ( ( ( unsigned char )buf[p] & 0xC0 ) == 0x80 ) )
	{
		p--;
		back++;
	}
	const unsigned char lead = ( unsigned char )buf[p];
	if( lead >= 0xC2 && lead <= 0xF4 )
	{
		const int expected = ( lead <= 0xDF ) ? 2 : ( ( lead <= 0xEF ) ? 3 : 4 );
		const int avail = len - p;
		if( avail < expected && Utf8ValidSequenceLen( ( const unsigned char* )( buf + p ), avail ) == 0 )
		{
			buf[p] = '\0';
		}
	}
}

/*
===============
Utf8SnapBoundary
Snaps a byte offset <= len back to the start of its UTF-8 codepoint if inside a valid sequence.
===============
*/
static int Utf8SnapBoundary( const char* buf, int pos, int len )
{
	pos = idMath::ClampInt( 0, len, pos );
	if( pos <= 0 || pos >= len )
	{
		return pos;
	}
	if( ( ( unsigned char )buf[pos] & 0xC0 ) != 0x80 )
	{
		return pos;
	}
	int p = pos - 1;
	int back = 1;
	while( p > 0 && back < 3 && ( ( ( unsigned char )buf[p] & 0xC0 ) == 0x80 ) )
	{
		p--;
		back++;
	}
	const int validLen = Utf8ValidSequenceLen( ( const unsigned char* )( buf + p ), len - p );
	if( validLen > 1 && p + validLen > pos )
	{
		return p;
	}
	return pos;
}

/*
===============
Utf8CountColumns
Counts rendered glyph columns in buf[start..end) skipping Doom ^X color escapes.
===============
*/
static int Utf8CountColumns( const char* buf, int start, int end, int len )
{
	int cols = 0;
	int p = start;
	while( p < end )
	{
		if( p + 1 < len && idStr::IsColor( buf + p ) )
		{
			p += 2;
			continue;
		}
		p = Utf8NextCodepoint( buf, p, len );
		cols++;
	}
	return cols;
}

/*
===============
Utf8AdvanceColumns
Advances from start by at most maxCols rendered glyph columns (never splitting UTF-8 or ^X).
===============
*/
static int Utf8AdvanceColumns( const char* buf, int start, int len, int maxCols, int maxBytes )
{
	int p = start;
	int cols = 0;
	const int byteLimit = Min( len, start + maxBytes );
	while( p < byteLimit && cols < maxCols )
	{
		if( p + 1 < len && idStr::IsColor( buf + p ) )
		{
			if( p + 2 > byteLimit )
			{
				break;
			}
			p += 2;
			continue;
		}
		const int next = Utf8NextCodepoint( buf, p, len );
		if( next > byteLimit )
		{
			break;
		}
		p = next;
		cols++;
	}
	return p;
}

/*
===============
Utf8EncodeCodepoint
===============
*/
static int Utf8EncodeCodepoint( int cp, char out[4] )
{
	if( cp < 0x20 || cp == 0x7F || cp > 0x10FFFF || ( cp >= 0xD800 && cp <= 0xDFFF ) )
	{
		return 0;
	}
	if( cp <= 0x7F )
	{
		out[0] = ( char )cp;
		return 1;
	}
	if( cp <= 0x7FF )
	{
		out[0] = ( char )( 0xC0 | ( cp >> 6 ) );
		out[1] = ( char )( 0x80 | ( cp & 0x3F ) );
		return 2;
	}
	if( cp <= 0xFFFF )
	{
		out[0] = ( char )( 0xE0 | ( cp >> 12 ) );
		out[1] = ( char )( 0x80 | ( ( cp >> 6 ) & 0x3F ) );
		out[2] = ( char )( 0x80 | ( cp & 0x3F ) );
		return 3;
	}
	out[0] = ( char )( 0xF0 | ( cp >> 18 ) );
	out[1] = ( char )( 0x80 | ( ( cp >> 12 ) & 0x3F ) );
	out[2] = ( char )( 0x80 | ( ( cp >> 6 ) & 0x3F ) );
	out[3] = ( char )( 0x80 | ( cp & 0x3F ) );
	return 4;
}

/*
===============
FindMatches
===============
*/
static void FindMatches( const char* s )
{
	int		i;

	if( idStr::Icmpn( s, globalAutoComplete.completionString, globalAutoComplete.completionStringLen ) != 0 )
	{
		return;
	}
	globalAutoComplete.matchCount++;
	if( globalAutoComplete.matchCount == 1 )
	{
		idStr::Copynz( globalAutoComplete.currentMatch, s, sizeof( globalAutoComplete.currentMatch ) );
		Utf8StripIncompleteTail( globalAutoComplete.currentMatch );
		return;
	}

	// cut currentMatch to the amount common with s
	for( i = 0; s[i]; i++ )
	{
		if( tolower( ( unsigned char )globalAutoComplete.currentMatch[i] ) != tolower( ( unsigned char )s[i] ) )
		{
			globalAutoComplete.currentMatch[i] = 0;
			break;
		}
	}
	globalAutoComplete.currentMatch[i] = 0;
	Utf8StripIncompleteTail( globalAutoComplete.currentMatch );
}

/*
===============
FindIndexMatch
===============
*/
static void FindIndexMatch( const char* s )
{

	if( idStr::Icmpn( s, globalAutoComplete.completionString, globalAutoComplete.completionStringLen ) != 0 )
	{
		return;
	}

	if( globalAutoComplete.findMatchIndex == globalAutoComplete.matchIndex )
	{
		idStr::Copynz( globalAutoComplete.currentMatch, s, sizeof( globalAutoComplete.currentMatch ) );
	}

	globalAutoComplete.findMatchIndex++;
}

/*
===============
PrintMatches
===============
*/
static void PrintMatches( const char* s )
{
	if( idStr::Icmpn( s, globalAutoComplete.currentMatch, globalAutoComplete.currentMatchLen ) == 0 )
	{
		common->Printf( "    %s\n", s );
	}
}

/*
===============
PrintCvarMatches
===============
*/
static void PrintCvarMatches( const char* s )
{
	if( idStr::Icmpn( s, globalAutoComplete.currentMatch, globalAutoComplete.currentMatchLen ) == 0 )
	{
		common->Printf( "    %s" S_COLOR_WHITE " = \"%s\"\n", s, cvarSystem->GetCVarString( s ) );
	}
}

/*
===============
idEditField::idEditField
===============
*/
idEditField::idEditField()
{
	widthInChars = 0;
	Clear();
}

/*
===============
idEditField::~idEditField
===============
*/
idEditField::~idEditField()
{
}

/*
===============
idEditField::Clear
===============
*/
void idEditField::Clear()
{
	buffer[0] = 0;
	cursor = 0;
	scroll = 0;
	autoComplete.length = 0;
	autoComplete.valid = false;
	autoComplete.completionString[0] = '\0';
	autoComplete.currentMatch[0] = '\0';
	autoComplete.completionStringLen = 0;
	autoComplete.currentMatchLen = 0;
	autoComplete.matchCount = 0;
	autoComplete.matchIndex = 0;
	autoComplete.findMatchIndex = 0;
}

/*
===============
idEditField::ClampCursorAndScroll
===============
*/
void idEditField::ClampCursorAndScroll()
{
	const int len = ( int )strlen( buffer );
	cursor = Utf8SnapBoundary( buffer, cursor, len );

	if( widthInChars <= 0 )
	{
		scroll = 0;
		return;
	}

	const int totalCols = Utf8CountColumns( buffer, 0, len, len );
	if( totalCols < widthInChars )
	{
		scroll = 0;
		return;
	}

	scroll = Utf8SnapBoundary( buffer, scroll, len );
	if( cursor < scroll )
	{
		scroll = cursor;
	}

	// Advance scroll by codepoints while cursor is beyond visible column budget.
	while( scroll < cursor && Utf8CountColumns( buffer, scroll, cursor, len ) >= widthInChars )
	{
		if( scroll + 1 < len && idStr::IsColor( buffer + scroll ) )
		{
			scroll += 2;
		}
		else
		{
			scroll = Utf8NextCodepoint( buffer, scroll, len );
		}
	}

	// Pull scroll left if trailing text no longer fills widthInChars - 1 columns.
	while( scroll > 0 && Utf8CountColumns( buffer, scroll, len, len ) + 1 < widthInChars )
	{
		if( scroll >= 2 && idStr::IsColor( buffer + scroll - 2 ) )
		{
			scroll -= 2;
			continue;
		}
		const int prev = Utf8PrevCodepoint( buffer, scroll );
		if( prev == scroll )
		{
			break;
		}
		scroll = prev;
	}
}

/*
===============
idEditField::SetWidthInChars
===============
*/
void idEditField::SetWidthInChars( int w )
{
	assert( w <= MAX_EDIT_LINE );
	widthInChars = w;
	ClampCursorAndScroll();
}

/*
===============
idEditField::SetCursor
===============
*/
void idEditField::SetCursor( int c )
{
	assert( c >= 0 && c <= MAX_EDIT_LINE );
	cursor = c;
	ClampCursorAndScroll();
}

/*
===============
idEditField::GetCursor
===============
*/
int idEditField::GetCursor() const
{
	return cursor;
}

/*
===============
idEditField::GetScroll
===============
*/
int idEditField::GetScroll() const
{
	return scroll;
}

/*
===============
idEditField::ClearAutoComplete
===============
*/
void idEditField::ClearAutoComplete()
{
	if( autoComplete.length > 0 && autoComplete.length <= ( int )strlen( buffer ) )
	{
		buffer[autoComplete.length] = '\0';
		if( cursor > autoComplete.length )
		{
			cursor = autoComplete.length;
		}
	}
	autoComplete.length = 0;
	autoComplete.valid = false;
	ClampCursorAndScroll();
}

/*
===============
idEditField::GetAutoCompleteLength
===============
*/
int idEditField::GetAutoCompleteLength() const
{
	return autoComplete.length;
}

/*
===============
idEditField::AutoComplete
===============
*/
void idEditField::AutoComplete()
{
	char completionArgString[MAX_EDIT_LINE];
	idCmdArgs args;

	if( !autoComplete.valid )
	{
		args.TokenizeString( buffer, false );
		idStr::Copynz( autoComplete.completionString, args.Argv( 0 ), sizeof( autoComplete.completionString ) );
		idStr::Copynz( completionArgString, args.Args(), sizeof( completionArgString ) );
		autoComplete.matchCount = 0;
		autoComplete.matchIndex = 0;
		autoComplete.currentMatch[0] = 0;
		autoComplete.completionStringLen = ( int )strlen( autoComplete.completionString );
		autoComplete.currentMatchLen = 0;

		if( autoComplete.completionStringLen == 0 )
		{
			return;
		}

		globalAutoComplete = autoComplete;

		cmdSystem->CommandCompletion( FindMatches );
		cvarSystem->CommandCompletion( FindMatches );

		autoComplete = globalAutoComplete;

		if( autoComplete.matchCount == 0 )
		{
			return;	// no matches
		}

		// when there's only one match or there's an argument
		if( autoComplete.matchCount == 1 || completionArgString[0] != '\0' )
		{

			/// try completing arguments
			idStr::Append( autoComplete.completionString, sizeof( autoComplete.completionString ), " " );
			idStr::Append( autoComplete.completionString, sizeof( autoComplete.completionString ), completionArgString );
			autoComplete.completionStringLen = ( int )strlen( autoComplete.completionString );
			autoComplete.matchCount = 0;

			globalAutoComplete = autoComplete;

			cmdSystem->ArgCompletion( autoComplete.completionString, FindMatches );
			cvarSystem->ArgCompletion( autoComplete.completionString, FindMatches );

			autoComplete = globalAutoComplete;

			idStr::snPrintf( buffer, sizeof( buffer ), "%s", autoComplete.currentMatch );

			if( autoComplete.matchCount == 0 )
			{
				// no argument matches
				idStr::Append( buffer, sizeof( buffer ), " " );
				idStr::Append( buffer, sizeof( buffer ), completionArgString );
				SetCursor( ( int )strlen( buffer ) );
				return;
			}
		}
		else
		{

			// multiple matches, complete to shortest
			idStr::snPrintf( buffer, sizeof( buffer ), "%s", autoComplete.currentMatch );
			if( strlen( completionArgString ) )
			{
				idStr::Append( buffer, sizeof( buffer ), " " );
				idStr::Append( buffer, sizeof( buffer ), completionArgString );
			}
		}

		autoComplete.length = ( int )strlen( buffer );
		autoComplete.valid = ( autoComplete.matchCount != 1 );
		SetCursor( autoComplete.length );

		common->Printf( "]%s\n", buffer );

		// run through again, printing matches
		autoComplete.completionStringLen = ( int )strlen( autoComplete.completionString );
		autoComplete.currentMatchLen = ( int )strlen( autoComplete.currentMatch );
		globalAutoComplete = autoComplete;

		cmdSystem->CommandCompletion( PrintMatches );
		cmdSystem->ArgCompletion( autoComplete.completionString, PrintMatches );
		cvarSystem->CommandCompletion( PrintCvarMatches );
		cvarSystem->ArgCompletion( autoComplete.completionString, PrintMatches );

	}
	else if( autoComplete.matchCount != 1 )
	{

		// get the next match and show instead
		autoComplete.matchIndex++;
		if( autoComplete.matchIndex == autoComplete.matchCount )
		{
			autoComplete.matchIndex = 0;
		}
		autoComplete.findMatchIndex = 0;
		autoComplete.completionStringLen = ( int )strlen( autoComplete.completionString );

		globalAutoComplete = autoComplete;

		cmdSystem->CommandCompletion( FindIndexMatch );
		cmdSystem->ArgCompletion( autoComplete.completionString, FindIndexMatch );
		cvarSystem->CommandCompletion( FindIndexMatch );
		cvarSystem->ArgCompletion( autoComplete.completionString, FindIndexMatch );

		autoComplete = globalAutoComplete;
		autoComplete.currentMatchLen = ( int )strlen( autoComplete.currentMatch );

		// and print it
		idStr::Copynz( buffer, autoComplete.currentMatch, sizeof( buffer ) );
		const int bufLen = ( int )strlen( buffer );
		if( autoComplete.length > bufLen )
		{
			autoComplete.length = bufLen;
		}
		SetCursor( autoComplete.length );
	}
}

/*
===============
idEditField::CharEvent
===============
*/
void idEditField::CharEvent( int ch )
{
	if( ch < 32 || ch == 127 || ch > 0x10FFFF || ( ch >= 0xD800 && ch <= 0xDFFF ) )
	{
		return;
	}

	char utf8[4];
	const int utf8Len = Utf8EncodeCodepoint( ch, utf8 );
	if( utf8Len <= 0 )
	{
		return;
	}

	const int len = ( int )strlen( buffer );
	cursor = idMath::ClampInt( 0, len, cursor );

	autoComplete.valid = false;
	autoComplete.length = 0;

	if( idKeyInput::GetOverstrikeMode() )
	{
		const int next = ( cursor < len ) ? Utf8NextCodepoint( buffer, cursor, len ) : cursor;
		const int oldCharLen = next - cursor;
		const int newLen = len - oldCharLen + utf8Len;
		if( newLen >= MAX_EDIT_LINE )
		{
			return;
		}
		if( utf8Len != oldCharLen )
		{
			memmove( buffer + cursor + utf8Len, buffer + next, len + 1 - next );
		}
		memcpy( buffer + cursor, utf8, utf8Len );
		if( cursor == len )
		{
			buffer[cursor + utf8Len] = '\0';
		}
		cursor += utf8Len;
	}
	else  	// insert mode
	{
		const int newLen = len + utf8Len;
		if( newLen >= MAX_EDIT_LINE )
		{
			return; // all full
		}
		memmove( buffer + cursor + utf8Len, buffer + cursor, len + 1 - cursor );
		memcpy( buffer + cursor, utf8, utf8Len );
		cursor += utf8Len;
	}

	ClampCursorAndScroll();
}

/*
===============
idEditField::KeyDownEvent
===============
*/
void idEditField::KeyDownEvent( int key )
{
	const bool alt = idKeyInput::IsDown( K_LALT ) || idKeyInput::IsDown( K_RALT );
	const bool ctrl = ( idKeyInput::IsDown( K_LCTRL ) || idKeyInput::IsDown( K_RCTRL ) ) && !alt;
	const bool shift = idKeyInput::IsDown( K_LSHIFT ) || idKeyInput::IsDown( K_RSHIFT );

	// shift-insert is paste
	if( ( ( key == K_INS ) || ( key == K_KP_0 ) ) && shift )
	{
		ClearAutoComplete();
		Paste();
		return;
	}

	int len = ( int )strlen( buffer );
	cursor = idMath::ClampInt( 0, len, cursor );

	if( key == K_BACKSPACE || ( ctrl && key == K_H ) )
	{
		ClearAutoComplete();
		len = ( int )strlen( buffer );
		if( cursor > 0 )
		{
			const int prev = Utf8PrevCodepoint( buffer, cursor );
			memmove( buffer + prev, buffer + cursor, len + 1 - cursor );
			cursor = prev;
			ClampCursorAndScroll();
		}
		return;
	}

	if( key == K_DEL )
	{
		if( autoComplete.length > 0 )
		{
			ClearAutoComplete();
		}
		else if( cursor < len )
		{
			const int next = Utf8NextCodepoint( buffer, cursor, len );
			memmove( buffer + cursor, buffer + next, len + 1 - next );
			ClampCursorAndScroll();
		}
		return;
	}

	if( ctrl && key == K_V )
	{
		ClearAutoComplete();
		Paste();
		return;
	}

	if( ctrl && key == K_C )
	{
		Clear();
		return;
	}

	if( ctrl && key == K_U )
	{
		ClearAutoComplete();
		len = ( int )strlen( buffer );
		if( cursor > 0 )
		{
			memmove( buffer, buffer + cursor, len + 1 - cursor );
			cursor = 0;
			ClampCursorAndScroll();
		}
		return;
	}

	if( ctrl && key == K_K )
	{
		ClearAutoComplete();
		buffer[cursor] = '\0';
		ClampCursorAndScroll();
		return;
	}

	if( ctrl && key == K_W )
	{
		ClearAutoComplete();
		len = ( int )strlen( buffer );
		int p = cursor;
		while( p > 0 && buffer[p - 1] == ' ' )
		{
			p--;
		}
		while( p > 0 && buffer[p - 1] != ' ' )
		{
			p--;
		}
		if( p < cursor )
		{
			memmove( buffer + p, buffer + cursor, len + 1 - cursor );
			cursor = p;
			ClampCursorAndScroll();
		}
		return;
	}

	if( key == K_HOME || ( ctrl && key == K_A ) )
	{
		cursor = 0;
		ClampCursorAndScroll();
		if( autoComplete.length )
		{
			autoComplete.length = 0;
			autoComplete.valid = false;
		}
		return;
	}

	if( key == K_END || ( ctrl && key == K_E ) )
	{
		cursor = len;
		ClampCursorAndScroll();
		if( autoComplete.length )
		{
			autoComplete.length = 0;
			autoComplete.valid = false;
		}
		return;
	}

	if( key == K_RIGHTARROW )
	{
		if( ctrl )
		{
			// skip to next word
			while( ( cursor < len ) && ( buffer[ cursor ] != ' ' ) )
			{
				cursor++;
			}

			while( ( cursor < len ) && ( buffer[ cursor ] == ' ' ) )
			{
				cursor++;
			}
		}
		else
		{
			cursor = Utf8NextCodepoint( buffer, cursor, len );
		}

		ClampCursorAndScroll();

		if( autoComplete.length > 0 )
		{
			autoComplete.length = cursor;
		}
		return;
	}

	if( key == K_LEFTARROW )
	{
		if( ctrl )
		{
			// skip to previous word
			while( ( cursor > 0 ) && ( buffer[ cursor - 1 ] == ' ' ) )
			{
				cursor--;
			}

			while( ( cursor > 0 ) && ( buffer[ cursor - 1 ] != ' ' ) )
			{
				cursor--;
			}
		}
		else
		{
			cursor = Utf8PrevCodepoint( buffer, cursor );
		}

		ClampCursorAndScroll();

		if( autoComplete.length > 0 )
		{
			autoComplete.length = cursor;
		}
		return;
	}

	if( key == K_INS )
	{
		idKeyInput::SetOverstrikeMode( !idKeyInput::GetOverstrikeMode() );
		return;
	}

	// clear autocompletion buffer on normal key input
	if( key != K_CAPSLOCK && key != K_LALT && key != K_LCTRL && key != K_LSHIFT && key != K_RALT && key != K_RCTRL && key != K_RSHIFT )
	{
		ClearAutoComplete();
	}
}

/*
===============
idEditField::InsertText
===============
*/
void idEditField::InsertText( const char* text )
{
	if( text == NULL || text[0] == '\0' )
	{
		return;
	}

	const char* start = text;
	while( *start == '\r' || *start == '\n' )
	{
		start++;
	}

	int srcLen = ( int )strlen( start );
	while( srcLen > 0 && ( start[srcLen - 1] == '\r' || start[srcLen - 1] == '\n' ) )
	{
		srcLen--;
	}
	if( srcLen <= 0 )
	{
		return;
	}

	const int len = ( int )strlen( buffer );
	cursor = idMath::ClampInt( 0, len, cursor );
	const int avail = ( MAX_EDIT_LINE - 1 ) - len;
	if( avail <= 0 )
	{
		return;
	}

	char clean[MAX_EDIT_LINE];
	int cleanLen = 0;
	const int maxClean = MAX_EDIT_LINE - 1;
	bool pendingNewline = false;

	int i = 0;
	while( i < srcLen )
	{
		const unsigned char c = ( unsigned char )start[i];
		if( c == '\r' || c == '\n' )
		{
			while( i < srcLen && ( start[i] == '\r' || start[i] == '\n' ) )
			{
				i++;
			}
			pendingNewline = true;
			continue;
		}

		char tmpByte = 0;
		const char* srcBytes = NULL;
		int seqLen = 0;

		if( c == '\t' )
		{
			tmpByte = ' ';
			srcBytes = &tmpByte;
			seqLen = 1;
		}
		else if( c < 0x20 || c == 0x7F )
		{
			i++;
			continue;
		}
		else if( c < 0x80 )
		{
			tmpByte = ( char )c;
			srcBytes = &tmpByte;
			seqLen = 1;
		}
		else
		{
			seqLen = Utf8ValidSequenceLen( ( const unsigned char* )( start + i ), srcLen - i );
			if( seqLen <= 0 )
			{
				i++;
				continue;
			}
			srcBytes = start + i;
		}

		if( pendingNewline )
		{
			if( cleanLen > 0 )
			{
				const bool prevSemicolon = ( clean[cleanLen - 1] == ';' );
				const int sepLen = prevSemicolon ? 1 : 2;
				if( cleanLen + sepLen + seqLen > maxClean )
				{
					break;
				}
				if( prevSemicolon )
				{
					clean[cleanLen++] = ' ';
				}
				else
				{
					clean[cleanLen++] = ';';
					clean[cleanLen++] = ' ';
				}
			}
			pendingNewline = false;
		}

		if( cleanLen + seqLen > maxClean )
		{
			break;
		}
		memcpy( clean + cleanLen, srcBytes, seqLen );
		cleanLen += seqLen;
		i += seqLen;
	}

	if( cleanLen <= 0 )
	{
		return;
	}

	int insLen = cleanLen;
	if( insLen > avail )
	{
		insLen = 0;
		while( insLen < cleanLen )
		{
			const int next = Utf8NextCodepoint( clean, insLen, cleanLen );
			if( next > avail )
			{
				break;
			}
			insLen = next;
		}
	}

	if( insLen <= 0 )
	{
		return;
	}

	autoComplete.valid = false;
	autoComplete.length = 0;

	memmove( buffer + cursor + insLen, buffer + cursor, len + 1 - cursor );
	memcpy( buffer + cursor, clean, insLen );
	cursor += insLen;
	ClampCursorAndScroll();
}

/*
===============
idEditField::Paste
===============
*/
void idEditField::Paste()
{
	char* cbd = Sys_GetClipboardData();
	if( !cbd )
	{
		return;
	}

	InsertText( cbd );
	Mem_Free( cbd );
}

/*
===============
idEditField::GetBuffer
===============
*/
char* idEditField::GetBuffer()
{
	return buffer;
}

/*
===============
idEditField::GetBuffer
===============
*/
const char* idEditField::GetBuffer() const
{
	return buffer;
}

/*
===============
idEditField::SetBuffer
===============
*/
void idEditField::SetBuffer( const char* buf )
{
	Clear();
	if( buf != NULL )
	{
		idStr::Copynz( buffer, buf, sizeof( buffer ) );
		Utf8StripIncompleteTail( buffer );
	}
	SetCursor( ( int )strlen( buffer ) );
	ClampCursorAndScroll();
}

/*
===============
idEditField::Draw
===============
*/
void idEditField::Draw( int x, int y, int width, bool showCursor )
{
	int		cursorChar;
	char	str[MAX_EDIT_LINE];
	int		size;

	size = SMALLCHAR_WIDTH;

	const int len = ( int )strlen( buffer );
	const int curClamped = Utf8SnapBoundary( buffer, cursor, len );
	int prestep = 0;

	// Compute local prestep without mutating member scroll (read-only during gameThread Draw)
	if( widthInChars > 0 )
	{
		const int totalCols = Utf8CountColumns( buffer, 0, len, len );
		if( totalCols >= widthInChars )
		{
			prestep = Utf8SnapBoundary( buffer, scroll, len );
			if( curClamped < prestep )
			{
				prestep = curClamped;
			}
			while( prestep < curClamped && Utf8CountColumns( buffer, prestep, curClamped, len ) >= widthInChars )
			{
				if( prestep + 1 < len && idStr::IsColor( buffer + prestep ) )
				{
					prestep += 2;
				}
				else
				{
					prestep = Utf8NextCodepoint( buffer, prestep, len );
				}
			}

			// Skip color code if prestep lands on or inside one
			if( prestep + 1 < len && idStr::IsColor( buffer + prestep ) )
			{
				prestep += 2;
			}
			else if( prestep > 0 && prestep < len && idStr::IsColor( buffer + prestep - 1 ) )
			{
				prestep++;
			}
			prestep = Utf8SnapBoundary( buffer, prestep, len );
		}
	}

	const int drawEnd = ( widthInChars > 0 )
						? Utf8AdvanceColumns( buffer, prestep, len, widthInChars, MAX_EDIT_LINE - 1 )
						: prestep;
	const int drawLen = idMath::ClampInt( 0, MAX_EDIT_LINE - 1, drawEnd - prestep );

	memcpy( str, buffer + prestep, drawLen );
	str[ drawLen ] = '\0';

	// draw it
	renderSystem->DrawSmallStringExt( x, y, str, colorWhite, false );

	// draw the cursor
	if( !showCursor )
	{
		return;
	}

	if( ( int )( idLib::frameNumber >> 4 ) & 1 )
	{
		return;		// off blink
	}

	if( idKeyInput::GetOverstrikeMode() )
	{
		cursorChar = 11;
	}
	else
	{
		cursorChar = 10;
	}

	const int visCursor = idMath::ClampInt( 0, drawLen, curClamped - prestep );
	const int visCol = Utf8CountColumns( str, 0, visCursor, drawLen );

	renderSystem->DrawSmallChar( x + visCol * size, y, cursorChar );
}
