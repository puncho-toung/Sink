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
#ifndef __CONSOLEHISTORY_H__
#define __CONSOLEHISTORY_H__

/*

This should behave like the windows command prompt, with the addition
of a persistant history file.

Note that commands bound to keys do not go through the console history.

*/

class idConsoleHistory
{
public:
	static const int COMMAND_HISTORY = 512;

	idConsoleHistory() :
		writePos( 0 ),
		dirtyGeneration( 0 ),
		count( 0 ),
		navOffset( -1 ),
		dirty( false ),
		dirtySinceMs( 0 ),
		recentVerbHash( COMMAND_HISTORY, COMMAND_HISTORY )
	{
	}

	void			LoadHistoryFile();

	// the line should not have a \n
	// Empty / whitespace-only lines are never added to the history.
	// Duplicate entries are promoted to the newest slot (MRU deduplication).
	void			AddToHistory( const char* line, bool markDirty = true );

	// Persist dirty history atomically to disk when forced or after debounce window.
	void			FlushIfDirty( bool force );

	// Prefix-aware history navigation preserving any unsent live draft.
	bool			Navigate( bool backward, const char* liveBuffer, int cursorByte, idStr& outLine );

	// Source-compatible wrapper delegating to Navigate( backward, "", 0, out ).
	// Returns an empty string if there is nothing to retrieve in that direction.
	idStr			RetrieveFromHistory( bool backward );

	void			ResetNavigation();
	bool			IsNavigating() const;
	int				Num() const;
	idStr			GetFromNewest( int offsetFromNewest ) const;

	// Case-insensitive reverse substring search from startOffset toward count - 1.
	int				FindReverseMatch( const char* query, int startOffset, int& outMatchPos ) const;

	// Gather newest-to-oldest case-insensitive substring match offsets up to maxResults.
	int				GatherMatches( const char* query, int maxResults, idList<int>& outOffsets ) const;

	// O(1) case-insensitive check whether tokenFirstWord matches the first whitespace-delimited token of any entry.
	bool			WasRecentlyUsed( const char* tokenFirstWord ) const;

	// console commands & lifecycle
	void			PrintHistory();
	void			ClearHistory( bool removeDiskFile = true );
	void			Shutdown();

private:
	int				SlotFromNewest( int offsetFromNewest ) const
	{
		return ( int )( ( writePos - 1u - ( uint32 )offsetFromNewest ) & ( uint32 )( COMMAND_HISTORY - 1 ) );
	}
	void			AddToHistoryUnlocked( const char* line, bool markDirty, bool rebuildVerbHash );
	void			ResetNavigationUnlocked();
	void			ClearHistoryUnlocked();
	void			RebuildRecentVerbHashUnlocked();

	mutable idSysMutex				mutex;
	uint32							writePos;
	uint32							dirtyGeneration;
	int								count;			// 0 .. COMMAND_HISTORY
	int								navOffset;		// -1 = at unsentDraft; 0..count-1 = offset from newest (0 = newest)
	idStr							unsentDraft;
	idStr							navPrefix;
	bool							dirty;
	uint32							dirtySinceMs;
	idArray<idStr, COMMAND_HISTORY>	historyLines;
	idHashIndex						recentVerbHash;	// lowercased first token -> physical ring slot

	compile_time_assert( CONST_ISPOWEROFTWO( COMMAND_HISTORY ) );	// we use the binary 'and' operator for wrapping
};

extern idConsoleHistory consoleHistory;

#endif // !__CONSOLEHISTORY_H__
