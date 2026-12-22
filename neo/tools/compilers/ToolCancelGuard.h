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

#ifndef __TOOL_CANCEL_GUARD_H__
#define __TOOL_CANCEL_GUARD_H__

#if defined( _WIN32 )
	#include <string>
#endif

/*
===============================================================================

	Compiler Cancellation & Temporary-File Cleanup Guard (Gate AAS-D3 / BC-TOOLS-A)

	- Installs process-level SIGINT/SIGTERM (POSIX) or ConsoleCtrlHandler (Win32)
	  ONLY in standalone compiler builds (`#if defined( DMAP )`).
	- In engine builds (`RBDoom3BFG`), wires `AtomicFileStage_SetCancelHooks` and
	  supports RAII temp tracking without hijacking live game signals.

===============================================================================
*/

void	ToolCancelGuard_RegisterHandlers();
int		ToolCancelGuard_GetPid();
idStr	ToolCancelGuard_MakeTempPath( const idStr& finalPath );
int		ToolCancelGuard_RegisterActiveTmpOSPath( const char* osPath );
void	ToolCancelGuard_UnregisterActiveTmpSlot( int slot );

#if defined( _WIN32 )
bool			ToolCancelGuard_Utf8ToWide( const char* utf8, std::wstring& out );
std::wstring	ToolCancelGuard_QuoteWin32Arg( const std::wstring& arg );
void			ToolCancelGuard_SetActiveBakeHandles( void* hJob, void* hProc );
void			ToolCancelGuard_ClearActiveBakeHandles( bool terminateJob = false );
#else
void			ToolCancelGuard_SetActiveBakePgid( int pgid );
#endif

#endif /* !__TOOL_CANCEL_GUARD_H__ */
