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
#include "ConsoleHistory.h"
#include "AtomicFileStage.h"

idConsoleHistory consoleHistory;

const char* HISTORY_FILE_NAME = "consoleHistory.txt";
static const int HISTORY_FLUSH_DEBOUNCE_MS = 1500;

/*
========================
TrimHistoryLine
UTF-8 safe trim of leading and trailing ASCII whitespace / control bytes (<= 0x20).
========================
*/
static void TrimHistoryLine( const char* in, idStr& out )
{
	if( in == NULL )
	{
		out.Clear();
		return;
	}

	int start = 0;
	while( in[ start ] != '\0' && ( unsigned char )in[ start ] <= 0x20 )
	{
		start++;
	}

	int end = start;
	while( in[ end ] != '\0' )
	{
		end++;
	}

	while( end > start && ( unsigned char )in[ end - 1 ] <= 0x20 )
	{
		end--;
	}

	if( end <= start )
	{
		out.Clear();
		return;
	}

	out.CopyRange( in, start, end );
}

/*
========================
FindSubstringCaseInsensitive
UTF-8 safe ASCII case-insensitive substring search returning match byte offset or -1.
========================
*/
static int FindSubstringCaseInsensitive( const char* haystack, int haystackLen, const char* needle, int needleLen )
{
	if( needleLen <= 0 )
	{
		return 0;
	}
	if( needleLen > haystackLen )
	{
		return -1;
	}

	const int lastStart = haystackLen - needleLen;
	for( int i = 0; i <= lastStart; i++ )
	{
		int j = 0;
		for( ; j < needleLen; j++ )
		{
			if( idStr::ToLower( haystack[ i + j ] ) != idStr::ToLower( needle[ j ] ) )
			{
				break;
			}
		}
		if( j == needleLen )
		{
			return i;
		}
	}
	return -1;
}

/*
========================
idConsoleHistory::RebuildRecentVerbHashUnlocked
========================
*/
void idConsoleHistory::RebuildRecentVerbHashUnlocked()
{
	recentVerbHash.Clear();
	for( int offset = 0; offset < count; offset++ )
	{
		const int slot = SlotFromNewest( offset );
		const char* entry = historyLines[ slot ].c_str();
		int tokLen = 0;
		while( entry[ tokLen ] != '\0' && ( unsigned char )entry[ tokLen ] > 0x20 )
		{
			tokLen++;
		}
		if( tokLen <= 0 )
		{
			continue;
		}

		const int key = recentVerbHash.GenerateKey( idStr::IHash( entry, tokLen ) );
		bool exists = false;
		for( int existingSlot = recentVerbHash.First( key ); existingSlot != idHashIndex::NULL_INDEX; existingSlot = recentVerbHash.Next( existingSlot ) )
		{
			const char* existing = historyLines[ existingSlot ].c_str();
			int existingTokLen = 0;
			while( existing[ existingTokLen ] != '\0' && ( unsigned char )existing[ existingTokLen ] > 0x20 )
			{
				existingTokLen++;
			}
			if( existingTokLen == tokLen && idStr::Icmpn( existing, entry, tokLen ) == 0 )
			{
				exists = true;
				break;
			}
		}
		if( !exists )
		{
			recentVerbHash.Add( key, slot );
		}
	}
}

/*
========================
idConsoleHistory::AddToHistoryUnlocked
========================
*/
void idConsoleHistory::AddToHistoryUnlocked( const char* line, bool markDirty, bool rebuildVerbHash )
{
	idStr trimmed;
	TrimHistoryLine( line, trimmed );
	if( trimmed.IsEmpty() )
	{
		return;
	}

	// Scan newest..oldest for an exact duplicate to promote (MRU deduplication)
	int foundOffset = -1;
	for( int offset = 0; offset < count; offset++ )
	{
		const int slot = SlotFromNewest( offset );
		if( historyLines[ slot ].Cmp( trimmed.c_str() ) == 0 )
		{
			foundOffset = offset;
			break;
		}
	}

	if( foundOffset == 0 )
	{
		// Already newest entry; reset navigation without dirtying persistence
		ResetNavigationUnlocked();
		return;
	}

	if( foundOffset > 0 )
	{
		// Shift entries [foundOffset - 1 .. 0] one step older and place trimmed at newest slot
		for( int k = foundOffset - 1; k >= 0; k-- )
		{
			historyLines[ SlotFromNewest( k + 1 ) ] = historyLines[ SlotFromNewest( k ) ];
		}
		historyLines[ SlotFromNewest( 0 ) ] = trimmed;
	}
	else
	{
		historyLines[ writePos & ( uint32 )( COMMAND_HISTORY - 1 ) ] = trimmed;
		writePos++;
		if( count < COMMAND_HISTORY )
		{
			count++;
		}
	}

	dirtyGeneration++;
	if( rebuildVerbHash )
	{
		RebuildRecentVerbHashUnlocked();
	}
	ResetNavigationUnlocked();

	if( markDirty )
	{
		if( !dirty )
		{
			dirtySinceMs = ( uint32 )Sys_Milliseconds();
			dirty = true;
		}
	}
}

/*
========================
idConsoleHistory::AddToHistory
========================
*/
void idConsoleHistory::AddToHistory( const char* line, bool markDirty )
{
	idScopedCriticalSection lock( mutex );
	AddToHistoryUnlocked( line, markDirty, true );
}

/*
========================
idConsoleHistory::FlushIfDirty
========================
*/
void idConsoleHistory::FlushIfDirty( bool force )
{
	if( fileSystem == NULL || !fileSystem->IsInitialized() )
	{
		return;
	}

	idStr content;
	uint32 snapshotGen = 0;
	{
		idScopedCriticalSection lock( mutex );
		if( !dirty )
		{
			return;
		}
		if( !force && ( ( uint32 )Sys_Milliseconds() - dirtySinceMs ) < ( uint32 )HISTORY_FLUSH_DEBOUNCE_MS )
		{
			return;
		}

		int totalLen = 0;
		for( int offset = count - 1; offset >= 0; offset-- )
		{
			totalLen += historyLines[ SlotFromNewest( offset ) ].Length() + 1;
		}

		if( totalLen + 1 > STR_ALLOC_BASE )
		{
			content.ReAllocate( totalLen + 1, false );
			content[ 0 ] = '\0';
		}
		for( int offset = count - 1; offset >= 0; offset-- )
		{
			content.Append( historyLines[ SlotFromNewest( offset ) ] );
			content.Append( '\n' );
		}
		snapshotGen = dirtyGeneration;
	}

	bool committed = false;
	idAtomicFileStage stage;
	if( stage.BeginRelative( HISTORY_FILE_NAME, "fs_savepath", false ) )
	{
		idFile* f = stage.GetFile();
		if( f != NULL )
		{
			const int written = ( content.Length() > 0 )
								? f->Write( content.c_str(), content.Length() )
								: 0;
			if( written == content.Length() && stage.Commit() )
			{
				committed = true;
			}
		}
		if( !committed )
		{
			stage.Abort();
		}
	}

	{
		idScopedCriticalSection lock( mutex );
		if( committed )
		{
			if( dirtyGeneration == snapshotGen )
			{
				dirty = false;
			}
		}
		else if( !force )
		{
			dirtySinceMs = ( uint32 )Sys_Milliseconds();
		}
	}
}

/*
========================
idConsoleHistory::Navigate
========================
*/
bool idConsoleHistory::Navigate( bool backward, const char* liveBuffer, int cursorByte, idStr& outLine )
{
	idScopedCriticalSection lock( mutex );
	if( count == 0 )
	{
		return false;
	}

	if( backward )
	{
		const bool wasNotNavigating = ( navOffset < 0 );
		if( wasNotNavigating )
		{
			unsentDraft = ( liveBuffer != NULL ) ? liveBuffer : "";
			const int prefixLen = idMath::ClampInt( 0, unsentDraft.Length(), cursorByte );
			int pStart = 0;
			while( pStart < prefixLen && ( unsigned char )unsentDraft[ pStart ] <= 0x20 )
			{
				pStart++;
			}
			if( pStart < prefixLen )
			{
				navPrefix.CopyRange( unsentDraft.c_str(), pStart, prefixLen );
			}
			else
			{
				navPrefix.Clear();
			}
		}

		for( int cand = navOffset + 1; cand < count; cand++ )
		{
			const idStr& entry = historyLines[ SlotFromNewest( cand ) ];
			if( navPrefix.IsEmpty() || entry.Icmpn( navPrefix.c_str(), navPrefix.Length() ) == 0 )
			{
				navOffset = cand;
				outLine = entry;
				return true;
			}
		}

		if( wasNotNavigating )
		{
			ResetNavigationUnlocked();
		}
		return false;
	}
	else
	{
		if( navOffset < 0 )
		{
			return false;
		}

		for( int cand = navOffset - 1; cand >= 0; cand-- )
		{
			const idStr& entry = historyLines[ SlotFromNewest( cand ) ];
			if( navPrefix.IsEmpty() || entry.Icmpn( navPrefix.c_str(), navPrefix.Length() ) == 0 )
			{
				navOffset = cand;
				outLine = entry;
				return true;
			}
		}

		// Stepped past newest matching entry: restore unsent draft
		outLine = unsentDraft;
		ResetNavigationUnlocked();
		return true;
	}
}

/*
========================
idConsoleHistory::RetrieveFromHistory
========================
*/
idStr idConsoleHistory::RetrieveFromHistory( bool backward )
{
	idStr out;
	if( !Navigate( backward, "", 0, out ) )
	{
		return idStr( "" );
	}
	return out;
}

/*
========================
idConsoleHistory::ResetNavigationUnlocked
========================
*/
void idConsoleHistory::ResetNavigationUnlocked()
{
	navOffset = -1;
	unsentDraft.Clear();
	navPrefix.Clear();
}

/*
========================
idConsoleHistory::ResetNavigation
========================
*/
void idConsoleHistory::ResetNavigation()
{
	idScopedCriticalSection lock( mutex );
	ResetNavigationUnlocked();
}

/*
========================
idConsoleHistory::IsNavigating
========================
*/
bool idConsoleHistory::IsNavigating() const
{
	idScopedCriticalSection lock( mutex );
	return navOffset >= 0;
}

/*
========================
idConsoleHistory::Num
========================
*/
int idConsoleHistory::Num() const
{
	idScopedCriticalSection lock( mutex );
	return count;
}

/*
========================
idConsoleHistory::GetFromNewest
========================
*/
idStr idConsoleHistory::GetFromNewest( int offsetFromNewest ) const
{
	idScopedCriticalSection lock( mutex );
	if( offsetFromNewest < 0 || offsetFromNewest >= count )
	{
		return idStr( "" );
	}
	return historyLines[ SlotFromNewest( offsetFromNewest ) ];
}

/*
========================
idConsoleHistory::FindReverseMatch
========================
*/
int idConsoleHistory::FindReverseMatch( const char* query, int startOffset, int& outMatchPos ) const
{
	idScopedCriticalSection lock( mutex );
	outMatchPos = -1;
	if( count <= 0 )
	{
		return -1;
	}
	if( startOffset < 0 )
	{
		startOffset = 0;
	}
	if( startOffset >= count )
	{
		return -1;
	}
	if( query == NULL || query[ 0 ] == '\0' )
	{
		outMatchPos = 0;
		return startOffset;
	}

	const int queryLen = idStr::Length( query );
	for( int offset = startOffset; offset < count; offset++ )
	{
		const idStr& entry = historyLines[ SlotFromNewest( offset ) ];
		const int pos = FindSubstringCaseInsensitive( entry.c_str(), entry.Length(), query, queryLen );
		if( pos >= 0 )
		{
			outMatchPos = pos;
			return offset;
		}
	}
	return -1;
}

/*
========================
idConsoleHistory::GatherMatches
========================
*/
int idConsoleHistory::GatherMatches( const char* query, int maxResults, idList<int>& outOffsets ) const
{
	idScopedCriticalSection lock( mutex );
	outOffsets.SetNum( 0 );
	if( count <= 0 || maxResults <= 0 )
	{
		return 0;
	}

	const bool matchAll = ( query == NULL || query[ 0 ] == '\0' );
	const int queryLen = matchAll ? 0 : idStr::Length( query );

	for( int offset = 0; offset < count && outOffsets.Num() < maxResults; offset++ )
	{
		if( matchAll )
		{
			outOffsets.Append( offset );
		}
		else
		{
			const idStr& entry = historyLines[ SlotFromNewest( offset ) ];
			if( FindSubstringCaseInsensitive( entry.c_str(), entry.Length(), query, queryLen ) >= 0 )
			{
				outOffsets.Append( offset );
			}
		}
	}
	return outOffsets.Num();
}

/*
========================
idConsoleHistory::WasRecentlyUsed
========================
*/
bool idConsoleHistory::WasRecentlyUsed( const char* tokenFirstWord ) const
{
	idScopedCriticalSection lock( mutex );
	if( count <= 0 || tokenFirstWord == NULL )
	{
		return false;
	}

	int start = 0;
	while( tokenFirstWord[ start ] != '\0' && ( unsigned char )tokenFirstWord[ start ] <= 0x20 )
	{
		start++;
	}
	int end = start;
	while( tokenFirstWord[ end ] != '\0' )
	{
		end++;
	}
	while( end > start && ( unsigned char )tokenFirstWord[ end - 1 ] <= 0x20 )
	{
		end--;
	}

	const int needleLen = end - start;
	if( needleLen <= 0 )
	{
		return false;
	}

	const char* needle = tokenFirstWord + start;
	const int key = recentVerbHash.GenerateKey( idStr::IHash( needle, needleLen ) );
	for( int slot = recentVerbHash.First( key ); slot != idHashIndex::NULL_INDEX; slot = recentVerbHash.Next( slot ) )
	{
		const char* entry = historyLines[ slot ].c_str();
		int tokLen = 0;
		while( entry[ tokLen ] != '\0' && ( unsigned char )entry[ tokLen ] > 0x20 )
		{
			tokLen++;
		}
		if( tokLen == needleLen && idStr::Icmpn( entry, needle, tokLen ) == 0 )
		{
			return true;
		}
	}
	return false;
}

/*
========================
idConsoleHistory::LoadHistoryFile
========================
*/
void idConsoleHistory::LoadHistoryFile()
{
	if( fileSystem == NULL || !fileSystem->IsInitialized() )
	{
		return;
	}

	void* buf = NULL;
	const int len = fileSystem->ReadFile( HISTORY_FILE_NAME, &buf );
	if( len > 0 && buf != NULL )
	{
		static const int MAX_HISTORY_LINE_LEN = 1024;
		idScopedCriticalSection lock( mutex );
		const char* data = static_cast<const char*>( buf );
		idStr line;
		int pos = 0;
		while( pos < len )
		{
			int end = pos;
			while( end < len && data[ end ] != '\n' && data[ end ] != '\0' )
			{
				end++;
			}

			int lineEnd = end;
			while( lineEnd > pos && data[ lineEnd - 1 ] == '\r' )
			{
				lineEnd--;
			}

			if( lineEnd - pos > MAX_HISTORY_LINE_LEN )
			{
				lineEnd = pos + MAX_HISTORY_LINE_LEN;
			}

			if( lineEnd > pos )
			{
				line.CopyRange( data, pos, lineEnd );
				AddToHistoryUnlocked( line.c_str(), false, false );
			}

			// If terminated by embedded NUL, discard remainder of that corrupted line until '\n'.
			if( end < len && data[ end ] == '\0' )
			{
				while( end < len && data[ end ] != '\n' )
				{
					end++;
				}
			}
			pos = end + 1;
		}
		RebuildRecentVerbHashUnlocked();
	}

	if( buf != NULL )
	{
		fileSystem->FreeFile( buf );
	}
}

/*
========================
idConsoleHistory::PrintHistory
========================
*/
void idConsoleHistory::PrintHistory()
{
	idList<idStr> snapshot;
	{
		idScopedCriticalSection lock( mutex );
		snapshot.SetGranularity( 64 );
		snapshot.SetNum( count );
		for( int i = 0; i < count; i++ )
		{
			const int offset = count - 1 - i;
			snapshot[ i ] = historyLines[ SlotFromNewest( offset ) ];
		}
	}
	for( int i = 0; i < snapshot.Num(); i++ )
	{
		idLib::Printf( "%4i: %s\n", i + 1, snapshot[ i ].c_str() );
	}
}

/*
========================
idConsoleHistory::ClearHistoryUnlocked
========================
*/
void idConsoleHistory::ClearHistoryUnlocked()
{
	for( int i = 0; i < COMMAND_HISTORY; i++ )
	{
		historyLines[ i ].Clear();
	}
	writePos = 0;
	dirtyGeneration++;
	count = 0;
	dirty = false;
	dirtySinceMs = 0;
	ResetNavigationUnlocked();
	recentVerbHash.Clear();
}

/*
========================
idConsoleHistory::ClearHistory
========================
*/
void idConsoleHistory::ClearHistory( bool removeDiskFile )
{
	{
		idScopedCriticalSection lock( mutex );
		ClearHistoryUnlocked();
	}

	if( removeDiskFile && fileSystem != NULL && fileSystem->IsInitialized() )
	{
		fileSystem->RemoveFile( HISTORY_FILE_NAME );
	}
}

/*
========================
idConsoleHistory::Shutdown
========================
*/
void idConsoleHistory::Shutdown()
{
	FlushIfDirty( true );
	{
		idScopedCriticalSection lock( mutex );
		ClearHistoryUnlocked();
		recentVerbHash.Free();
		unsentDraft.Clear();
		navPrefix.Clear();
	}
}

/*
========================
history
========================
*/
CONSOLE_COMMAND_SHIP( history, "Displays the console command history", 0 )
{
	consoleHistory.PrintHistory();
}

/*
========================
clearHistory
========================
*/
CONSOLE_COMMAND_SHIP( clearHistory, "Clears the console history", 0 )
{
	consoleHistory.ClearHistory( true );
}
