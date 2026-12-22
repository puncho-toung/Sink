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

#include "precompiled.h"
#pragma hdrstop

#include "ToolCancelGuard.h"
#include "../../framework/AtomicFileStage.h"
#include "../../framework/PositionedIO.h"

#include <atomic>
#include <mutex>
#include <signal.h>

#if defined( _WIN32 )
	#include <wchar.h>
#else
	#include <errno.h>
	#include <sys/wait.h>
	#include <unistd.h>
#endif

namespace
{

constexpr int TOOL_MAX_ACTIVE_TMP_PATHS = 64;
constexpr int TOOL_MAX_TMP_OSPATH_LEN   = 4096;

char       g_activeTmpPaths[ TOOL_MAX_ACTIVE_TMP_PATHS ][ TOOL_MAX_TMP_OSPATH_LEN ];
std::mutex g_slotAllocMutex;

#if defined( _WIN32 )
std::atomic<int>    g_activeTmpUsed[ TOOL_MAX_ACTIVE_TMP_PATHS ];
wchar_t             g_activeTmpPathsW[ TOOL_MAX_ACTIVE_TMP_PATHS ][ TOOL_MAX_TMP_OSPATH_LEN ];
std::atomic<HANDLE> g_activeBakeJob( NULL );
std::atomic<HANDLE> g_activeBakeProc( NULL );

#if defined( DMAP )
BOOL WINAPI ToolCancelGuard_WinConsoleCtrlHandler( DWORD ctrlType )
{
	if( ctrlType == CTRL_C_EVENT || ctrlType == CTRL_BREAK_EVENT ||
		ctrlType == CTRL_CLOSE_EVENT || ctrlType == CTRL_SHUTDOWN_EVENT )
	{
		HANDLE hJob = g_activeBakeJob.exchange( NULL, std::memory_order_acq_rel );
		HANDLE hProc = g_activeBakeProc.exchange( NULL, std::memory_order_acq_rel );
		if( hJob != NULL )
		{
			TerminateJobObject( hJob, 130 );
			CloseHandle( hJob );
		}
		if( hProc != NULL )
		{
			WaitForSingleObject( hProc, 5000 );
			CloseHandle( hProc );
		}
		for( int i = 0; i < TOOL_MAX_ACTIVE_TMP_PATHS; i++ )
		{
			if( g_activeTmpUsed[ i ].load( std::memory_order_acquire ) == 1 && g_activeTmpPathsW[ i ][ 0 ] != L'\0' )
			{
				for( int retry = 0; retry < 5; retry++ )
				{
					if( DeleteFileW( g_activeTmpPathsW[ i ] ) || GetLastError() == ERROR_FILE_NOT_FOUND )
					{
						break;
					}
					Sleep( 20 );
				}
			}
		}
		ExitProcess( 130 );
	}
	return FALSE;
}
#endif // defined( DMAP )

#else // !_WIN32

volatile sig_atomic_t g_activeTmpUsed[ TOOL_MAX_ACTIVE_TMP_PATHS ];
volatile sig_atomic_t g_activeBakePgid = 0;

#if defined( DMAP )
void ToolCancelGuard_PosixSignalHandler( int sig )
{
	const pid_t pgid = ( pid_t )g_activeBakePgid;
	if( pgid > 0 )
	{
		kill( -pgid, SIGTERM );
		int st = 0;
		while( waitpid( -pgid, &st, 0 ) < 0 && errno == EINTR ) {}
	}
	for( int i = 0; i < TOOL_MAX_ACTIVE_TMP_PATHS; i++ )
	{
		if( g_activeTmpUsed[ i ] == 1 && g_activeTmpPaths[ i ][ 0 ] != '\0' )
		{
			unlink( g_activeTmpPaths[ i ] );
		}
	}
	_exit( 128 + sig );
}
#endif // defined( DMAP )

#endif // _WIN32

} // namespace

/*
================
ToolCancelGuard_GetPid
================
*/
int ToolCancelGuard_GetPid()
{
#if defined( _WIN32 )
	return ( int )GetCurrentProcessId();
#else
	return ( int )getpid();
#endif
}

/*
================
ToolCancelGuard_MakeTempPath
================
*/
idStr ToolCancelGuard_MakeTempPath( const idStr& finalPath )
{
	return va( "%s.tmp.%d", finalPath.c_str(), ToolCancelGuard_GetPid() );
}

/*
================
ToolCancelGuard_RegisterHandlers
================
*/
void ToolCancelGuard_RegisterHandlers()
{
	AtomicFileStage_SetCancelHooks( ToolCancelGuard_RegisterActiveTmpOSPath, ToolCancelGuard_UnregisterActiveTmpSlot );

#if defined( DMAP )
	static std::atomic<bool> installed( false );
	if( installed.exchange( true, std::memory_order_acq_rel ) )
	{
		return;
	}
#if defined( _WIN32 )
	SetConsoleCtrlHandler( ToolCancelGuard_WinConsoleCtrlHandler, TRUE );
#else
	struct sigaction sa;
	memset( &sa, 0, sizeof( sa ) );
	sa.sa_handler = ToolCancelGuard_PosixSignalHandler;
	sigemptyset( &sa.sa_mask );
	sa.sa_flags = 0;
	sigaction( SIGINT, &sa, NULL );
	sigaction( SIGTERM, &sa, NULL );
#endif
#endif // defined( DMAP )
}

/*
================
ToolCancelGuard_RegisterActiveTmpOSPath
================
*/
int ToolCancelGuard_RegisterActiveTmpOSPath( const char* osPath )
{
	if( osPath == NULL || osPath[ 0 ] == '\0' || strlen( osPath ) >= ( size_t )TOOL_MAX_TMP_OSPATH_LEN )
	{
		return -1;
	}

	std::lock_guard<std::mutex> lock( g_slotAllocMutex );

#if defined( _WIN32 )
	for( int i = 0; i < TOOL_MAX_ACTIVE_TMP_PATHS; i++ )
	{
		if( g_activeTmpUsed[ i ].load( std::memory_order_acquire ) == 0 )
		{
			idStr::Copynz( g_activeTmpPaths[ i ], osPath, TOOL_MAX_TMP_OSPATH_LEN );
			int wideErr = 0;
			wchar_t* wPath = FS_ExplicitWidePath( osPath, wideErr );
			if( wPath == NULL )
			{
				g_activeTmpPaths[ i ][ 0 ] = '\0';
				g_activeTmpPathsW[ i ][ 0 ] = L'\0';
				return -1;
			}
			const size_t wlen = wcslen( wPath );
			if( wlen == 0 || wlen >= ( size_t )TOOL_MAX_TMP_OSPATH_LEN )
			{
				free( wPath );
				g_activeTmpPaths[ i ][ 0 ] = '\0';
				g_activeTmpPathsW[ i ][ 0 ] = L'\0';
				return -1;
			}
			memcpy( g_activeTmpPathsW[ i ], wPath, ( wlen + 1 ) * sizeof( wchar_t ) );
			free( wPath );
			g_activeTmpUsed[ i ].store( 1, std::memory_order_release );
			return i;
		}
	}
#else
	for( int i = 0; i < TOOL_MAX_ACTIVE_TMP_PATHS; i++ )
	{
		if( g_activeTmpUsed[ i ] == 0 )
		{
			idStr::Copynz( g_activeTmpPaths[ i ], osPath, TOOL_MAX_TMP_OSPATH_LEN );
			std::atomic_signal_fence( std::memory_order_release );
			g_activeTmpUsed[ i ] = 1;
			return i;
		}
	}
#endif
	return -1;
}

/*
================
ToolCancelGuard_UnregisterActiveTmpSlot
================
*/
void ToolCancelGuard_UnregisterActiveTmpSlot( int slot )
{
	if( slot < 0 || slot >= TOOL_MAX_ACTIVE_TMP_PATHS )
	{
		return;
	}

	std::lock_guard<std::mutex> lock( g_slotAllocMutex );

#if defined( _WIN32 )
	g_activeTmpUsed[ slot ].store( 0, std::memory_order_release );
#else
	g_activeTmpUsed[ slot ] = 0;
	std::atomic_signal_fence( std::memory_order_release );
#endif
}

#if defined( _WIN32 )

/*
================
ToolCancelGuard_Utf8ToWide
================
*/
bool ToolCancelGuard_Utf8ToWide( const char* utf8, std::wstring& out )
{
	out.clear();
	if( utf8 == NULL || utf8[ 0 ] == '\0' )
	{
		return true;
	}
	const int len = MultiByteToWideChar( CP_UTF8, 0, utf8, -1, NULL, 0 );
	if( len <= 0 )
	{
		return false;
	}
	out.resize( ( size_t )len - 1 );
	if( len > 1 && MultiByteToWideChar( CP_UTF8, 0, utf8, -1, &out[ 0 ], len ) == 0 )
	{
		out.clear();
		return false;
	}
	return true;
}

/*
================
ToolCancelGuard_QuoteWin32Arg
================
*/
std::wstring ToolCancelGuard_QuoteWin32Arg( const std::wstring& arg )
{
	std::wstring out;
	out.push_back( L'"' );
	size_t backslashes = 0;
	for( size_t i = 0; i < arg.size(); i++ )
	{
		if( arg[ i ] == L'\\' )
		{
			backslashes++;
		}
		else if( arg[ i ] == L'"' )
		{
			out.append( backslashes * 2 + 1, L'\\' );
			out.push_back( L'"' );
			backslashes = 0;
		}
		else
		{
			if( backslashes > 0 )
			{
				out.append( backslashes, L'\\' );
				backslashes = 0;
			}
			out.push_back( arg[ i ] );
		}
	}
	if( backslashes > 0 )
	{
		out.append( backslashes * 2, L'\\' );
	}
	out.push_back( L'"' );
	return out;
}

/*
================
ToolCancelGuard_SetActiveBakeHandles
================
*/
void ToolCancelGuard_SetActiveBakeHandles( void* hJob, void* hProc )
{
	g_activeBakeProc.store( ( HANDLE )hProc, std::memory_order_release );
	g_activeBakeJob.store( ( HANDLE )hJob, std::memory_order_release );
}

/*
================
ToolCancelGuard_ClearActiveBakeHandles
================
*/
void ToolCancelGuard_ClearActiveBakeHandles( bool terminateJob )
{
	HANDLE oldJob = g_activeBakeJob.exchange( NULL, std::memory_order_acq_rel );
	HANDLE oldProc = g_activeBakeProc.exchange( NULL, std::memory_order_acq_rel );
	if( oldJob != NULL )
	{
		if( terminateJob )
		{
			TerminateJobObject( oldJob, 1 );
		}
		CloseHandle( oldJob );
	}
	if( oldProc != NULL )
	{
		CloseHandle( oldProc );
	}
}

#else

/*
================
ToolCancelGuard_SetActiveBakePgid
================
*/
void ToolCancelGuard_SetActiveBakePgid( int pgid )
{
	g_activeBakePgid = ( sig_atomic_t )pgid;
	std::atomic_signal_fence( std::memory_order_release );
}

#endif
