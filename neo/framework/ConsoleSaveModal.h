/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2024-2026 Robert Beckebans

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

===========================================================================
*/

#ifndef __CONSOLE_SAVE_MODAL_H__
#define __CONSOLE_SAVE_MODAL_H__

#include "ConsoleLog.h"

// Non-fatal explicit OS path helpers (never call fileSystem->OpenExplicitFileWrite / CreateOSPath / Sys_Mkdir).
bool Con_EnsureParentsNonFatal( const char* osFilePath, int& osErr );
bool Con_WriteExplicitLogFile( const char* osFilePath, const char* headerText, size_t headerLen, const char* bodyText, size_t bodyLen, uint64& outBytesWritten, int& outOsErr );
void Con_FormatOsError( int osErr, char* outBuf, size_t outCap );

struct conDirEntry_t
{
	idStr		name;
	uint64		size;
	ID_TIME_T	mtime;
	bool		isDir;
	char		sizeStr[ 24 ];
	char		mtimeStr[ 24 ];
};

class idConsoleSaveModal
{
public:
	idConsoleSaveModal();
	~idConsoleSaveModal();

	void		Open( bool warnHitchOnly );
	void		Close();
	void		Shutdown();

	bool		IsOpen() const { return isOpen; }
	bool		HandleEscape();

	// Draws the modal inside the caller's ImGui font/style scope.
	// Returns true when a save completed and populated outToastMsg / outToastIsError.
	// Never calls common->Printf / common->Warning; never holds consoleMutex during disk I/O.
	bool		Draw( const idConsoleLog& sessionLog, idSysMutex& consoleMutex, idStr& outToastMsg, bool& outToastIsError );

private:
	enum conSaveSortCol_t
	{
		CON_SAVE_SORT_NAME = 0,
		CON_SAVE_SORT_SIZE = 1,
		CON_SAVE_SORT_MTIME = 2
	};

	void		RefreshQuickPaths();
	void		NavigateTo( const char* dirPath );
	void		NavigateUp();
	void		RefreshEntries();
	void		SortEntries();
	bool		BeginSaveFlow( const idConsoleLog& sessionLog, idSysMutex& consoleMutex, idStr& outToastMsg, bool& outToastIsError );
	bool		ExecuteSave( const char* targetOSPath, const idConsoleLog& sessionLog, idSysMutex& consoleMutex, idStr& outToastMsg, bool& outToastIsError );

	idStr		ExpandHomePrefix( const char* path ) const;

	static idStr	JoinOSPath( const char* dir, const char* leaf );
	static idStr	FormatDefaultFilename( bool warnHitchOnly );

	bool		isOpen;
	bool		needOpenPopup;
	bool		pendingClosePopup;
	int			openedContextGen;

	bool		scopeWarnHitchOnly;
	bool		confirmOverwrite;
	bool		dirNotCreatedYet;
	bool				dirInputDirty;
	conSaveSortCol_t	sortColumn;
	bool				sortAscending;

	idStr		currentDir;
	char		dirInput[ 1024 ];
	char		fileInput[ 256 ];
	idStr		pendingOverwritePath;
	idStr		dirError;
	idStr		saveError;

	idStr		savePathDir;
	idStr		debugLogsDir;
	idStr		basePathDir;
	idStr		homeDir;
	idStr		desktopDir;
	bool		hasDesktopDir;
#if defined( _WIN32 )
	uint32		winDriveMask;
#endif

	idList<conDirEntry_t>	entries;
	idList<int>				sortOrderScratch;
};

#endif /* !__CONSOLE_SAVE_MODAL_H__ */
