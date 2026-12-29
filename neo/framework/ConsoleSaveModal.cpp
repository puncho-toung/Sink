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

#include "ConsoleSaveModal.h"
#include "PositionedIO.h"
#if !defined( CONSOLE_SAVE_MODAL_NO_IMGUI )
	#include "../imgui/BFGimgui.h"
	#include "../imgui/ImGui_Hooks.h"
#endif

#include <atomic>
#include <stdio.h>
#include <time.h>
#include <utility>

#if defined( _WIN32 )
	#include <windows.h>
#else
	#include <dirent.h>
	#include <errno.h>
	#include <fcntl.h>
	#include <stdlib.h>
	#include <string.h>
	#include <sys/stat.h>
	#include <sys/types.h>
	#include <unistd.h>
#endif

static const size_t CON_WRITE_BUF_BYTES = 64 * 1024;
static std::atomic<uint32> g_conSaveTempSeq( 0 );

/*
================
Con_FormatOsError
================
*/
void Con_FormatOsError( int osErr, char* outBuf, size_t outCap )
{
	if( outBuf == NULL || outCap == 0 )
	{
		return;
	}
#if defined( _WIN32 )
	if( osErr <= 0 )
	{
		snprintf( outBuf, outCap, "OS error %d", osErr );
		return;
	}
	wchar_t wMsgBuf[ 512 ];
	wMsgBuf[ 0 ] = 0;
	const DWORD flags = FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
	const DWORD len = FormatMessageW( flags, NULL, ( DWORD )osErr, 0, wMsgBuf, ( DWORD )( sizeof( wMsgBuf ) / sizeof( wMsgBuf[ 0 ] ) ) - 1, NULL );
	if( len > 0 )
	{
		wMsgBuf[ len ] = 0;
		for( int i = ( int )len - 1; i >= 0 && ( wMsgBuf[ i ] == L'\r' || wMsgBuf[ i ] == L'\n' ); i-- )
		{
			wMsgBuf[ i ] = 0;
		}
		char utf8Msg[ 576 ];
		utf8Msg[ 0 ] = '\0';
		const int conv = WideCharToMultiByte( CP_UTF8, 0, wMsgBuf, -1, utf8Msg, ( int )sizeof( utf8Msg ), NULL, NULL );
		if( conv > 0 )
		{
			snprintf( outBuf, outCap, "%s (err %d)", utf8Msg, osErr );
			return;
		}
	}
	snprintf( outBuf, outCap, "Win32 error %d", osErr );
#else
	if( osErr <= 0 )
	{
		snprintf( outBuf, outCap, "OS error %d", osErr );
		return;
	}
	const char* msg = strerror( osErr );
	snprintf( outBuf, outCap, "%s (errno %d)", ( msg != NULL ) ? msg : "unknown error", osErr );
#endif
}

/*
================
Con_IsPathSep
================
*/
static ID_INLINE bool Con_IsPathSep( char c )
{
	return ( c == '/' || c == '\\' );
}

/*
================
Con_EnsureParentsNonFatal

Creates all missing parent directories of osFilePath without ever calling
common->FatalError, Sys_Mkdir, or fileSystem->CreateOSPath.
================
*/
bool Con_EnsureParentsNonFatal( const char* osFilePath, int& osErr )
{
	osErr = 0;
	if( osFilePath == NULL || osFilePath[ 0 ] == '\0' )
	{
#if defined( _WIN32 )
		osErr = ERROR_INVALID_NAME;
#else
		osErr = EINVAL;
#endif
		return false;
	}

	const size_t fullLen = strlen( osFilePath );
	size_t lastSep = fullLen;
	for( size_t i = fullLen; i > 0; i-- )
	{
		if( Con_IsPathSep( osFilePath[ i - 1 ] ) )
		{
			lastSep = i - 1;
			break;
		}
	}

	if( lastSep == fullLen || lastSep == 0 )
	{
		// No parent directory component, or direct child of root '/'
		return true;
	}

	char* work = ( char* )Mem_Alloc( lastSep + 2, TAG_SYSTEM );
	if( work == NULL )
	{
#if defined( _WIN32 )
		osErr = ERROR_NOT_ENOUGH_MEMORY;
#else
		osErr = ENOMEM;
#endif
		return false;
	}
	memcpy( work, osFilePath, lastSep );
	work[ lastSep ] = '\0';

	// Trim any trailing separators from parent path (except root)
	size_t parentLen = lastSep;
	while( parentLen > 1 && Con_IsPathSep( work[ parentLen - 1 ] ) )
	{
#if defined( _WIN32 )
		if( parentLen == 3 && work[ 1 ] == ':' )
		{
			break;
		}
#endif
		work[ --parentLen ] = '\0';
	}

	size_t startIdx = 0;
#if defined( _WIN32 )
	// Skip UNC prefix \\server\share or //server/share
	if( parentLen >= 2 && Con_IsPathSep( work[ 0 ] ) && Con_IsPathSep( work[ 1 ] ) )
	{
		size_t p = 2;
		while( p < parentLen && !Con_IsPathSep( work[ p ] ) )
		{
			p++;
		}
		while( p < parentLen && Con_IsPathSep( work[ p ] ) )
		{
			p++;
		}
		while( p < parentLen && !Con_IsPathSep( work[ p ] ) )
		{
			p++;
		}
		if( p >= parentLen )
		{
			Mem_Free( work );
			return true;
		}
		startIdx = p + 1;
	}
	else if( parentLen >= 2 &&
			 ( ( work[ 0 ] >= 'A' && work[ 0 ] <= 'Z' ) || ( work[ 0 ] >= 'a' && work[ 0 ] <= 'z' ) ) &&
			 work[ 1 ] == ':' )
	{
		size_t p = 2;
		while( p < parentLen && Con_IsPathSep( work[ p ] ) )
		{
			p++;
		}
		if( p >= parentLen )
		{
			Mem_Free( work );
			return true;
		}
		startIdx = p;
	}
#else
	if( work[ 0 ] == '/' )
	{
		startIdx = 1;
	}
#endif

	for( size_t i = startIdx; i <= parentLen; i++ )
	{
		if( i < parentLen && !Con_IsPathSep( work[ i ] ) )
		{
			continue;
		}
		if( i == startIdx )
		{
			continue;
		}

		const char saved = work[ i ];
		work[ i ] = '\0';

		fsStat64_t st;
		if( FS_Stat64( work, st, NULL ) )
		{
			if( !st.isDir )
			{
#if defined( _WIN32 )
				osErr = ERROR_DIRECTORY;
#else
				osErr = ENOTDIR;
#endif
				Mem_Free( work );
				return false;
			}
		}
		else
		{
#if defined( _WIN32 )
			int wErr = 0;
			wchar_t* wPath = FS_ExplicitWidePath( work, wErr );
			if( wPath == NULL )
			{
				osErr = ( wErr != 0 ) ? wErr : ERROR_INVALID_NAME;
				Mem_Free( work );
				return false;
			}
			const BOOL created = CreateDirectoryW( wPath, NULL );
			const DWORD lastErr = created ? 0 : GetLastError();
			free( wPath );
			if( !created )
			{
				if( lastErr == ERROR_ALREADY_EXISTS )
				{
					fsStat64_t st2;
					if( !FS_Stat64( work, st2, NULL ) || !st2.isDir )
					{
						osErr = ERROR_DIRECTORY;
						Mem_Free( work );
						return false;
					}
				}
				else
				{
					osErr = ( int )lastErr;
					Mem_Free( work );
					return false;
				}
			}
#else
			if( mkdir( work, 0755 ) != 0 )
			{
				const int err = errno;
				if( err == EEXIST )
				{
					fsStat64_t st2;
					if( !FS_Stat64( work, st2, NULL ) || !st2.isDir )
					{
						osErr = ENOTDIR;
						Mem_Free( work );
						return false;
					}
				}
				else
				{
					osErr = err;
					Mem_Free( work );
					return false;
				}
			}
#endif
		}

		work[ i ] = saved;
	}

	Mem_Free( work );
	return true;
}

/*
================
Con_WriteAllBuffered
================
*/
#if defined( _WIN32 )
static bool Con_WriteAllHandle( HANDLE hFile, const char* data, size_t len, uint64& bytesWritten, int& osErr )
{
	size_t offset = 0;
	while( offset < len )
	{
		const size_t remaining = len - offset;
		const DWORD chunk = ( DWORD )( ( remaining > CON_WRITE_BUF_BYTES ) ? CON_WRITE_BUF_BYTES : remaining );
		DWORD written = 0;
		if( !WriteFile( hFile, data + offset, chunk, &written, NULL ) || written == 0 )
		{
			osErr = FS_ExplicitError();
			return false;
		}
		offset += ( size_t )written;
		bytesWritten += ( uint64 )written;
	}
	return true;
}
#else
static bool Con_WriteAllFd( int fd, const char* data, size_t len, uint64& bytesWritten, int& osErr )
{
	size_t offset = 0;
	while( offset < len )
	{
		const size_t remaining = len - offset;
		const size_t chunk = ( remaining > CON_WRITE_BUF_BYTES ) ? CON_WRITE_BUF_BYTES : remaining;
		const ssize_t written = write( fd, data + offset, chunk );
		if( written < 0 )
		{
			if( errno == EINTR )
			{
				continue;
			}
			osErr = FS_ExplicitError();
			return false;
		}
		if( written == 0 )
		{
			osErr = ENOSPC;
			return false;
		}
		offset += ( size_t )written;
		bytesWritten += ( uint64 )written;
	}
	return true;
}
#endif

/*
================
Con_WriteExplicitLogFile
================
*/
bool Con_WriteExplicitLogFile( const char* osFilePath, const char* headerText, size_t headerLen, const char* bodyText, size_t bodyLen, uint64& outBytesWritten, int& outOsErr )
{
	outBytesWritten = 0;
	outOsErr = 0;

	if( osFilePath == NULL || osFilePath[ 0 ] == '\0' )
	{
#if defined( _WIN32 )
		outOsErr = ERROR_INVALID_NAME;
#else
		outOsErr = EINVAL;
#endif
		return false;
	}

	const size_t pathLen = strlen( osFilePath );
	if( Con_IsPathSep( osFilePath[ pathLen - 1 ] ) )
	{
#if defined( _WIN32 )
		outOsErr = ERROR_INVALID_NAME;
#else
		outOsErr = EISDIR;
#endif
		return false;
	}

	// Refuse directories and special files (FIFOs, sockets, device nodes) before opening or staging.
	fsStat64_t existingSt;
	if( FS_Stat64( osFilePath, existingSt, NULL ) )
	{
		if( existingSt.isDir )
		{
#if defined( _WIN32 )
			outOsErr = ERROR_ACCESS_DENIED;
#else
			outOsErr = EISDIR;
#endif
			return false;
		}
		if( !existingSt.isRegular )
		{
#if defined( _WIN32 )
			outOsErr = ERROR_INVALID_NAME;
#else
			outOsErr = EINVAL;
#endif
			return false;
		}
	}

	if( !Con_EnsureParentsNonFatal( osFilePath, outOsErr ) )
	{
		return false;
	}

#if defined( _WIN32 )
	// Stage to sibling temp file opened with CREATE_NEW, flush, then atomically replace target
	// so failed writes never truncate an existing file.
	const size_t tmpCap = pathLen + 48;
	char* tempPath = ( char* )Mem_Alloc( tmpCap, TAG_SYSTEM );
	if( tempPath == NULL )
	{
		outOsErr = ERROR_NOT_ENOUGH_MEMORY;
		return false;
	}

	const unsigned long pid = ( unsigned long )GetCurrentProcessId();
	HANDLE hFile = INVALID_HANDLE_VALUE;
	wchar_t* wTmpPath = NULL;
	for( int attempt = 0; attempt < 16; attempt++ )
	{
		const uint32 seq = g_conSaveTempSeq.fetch_add( 1, std::memory_order_relaxed );
		snprintf( tempPath, tmpCap, "%s.tmp.%lu.%u", osFilePath, pid, seq );

		int wErr = 0;
		wTmpPath = FS_ExplicitWidePath( tempPath, wErr );
		if( wTmpPath == NULL )
		{
			outOsErr = ( wErr != 0 ) ? wErr : ERROR_INVALID_NAME;
			Mem_Free( tempPath );
			return false;
		}

		hFile = CreateFileW( wTmpPath, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL );
		if( hFile != INVALID_HANDLE_VALUE )
		{
			break;
		}
		const DWORD createErr = GetLastError();
		if( createErr == ERROR_FILE_EXISTS )
		{
			free( wTmpPath );
			wTmpPath = NULL;
			continue;
		}
		outOsErr = ( createErr != 0 ) ? ( int )createErr : -1;
		free( wTmpPath );
		Mem_Free( tempPath );
		return false;
	}
	if( hFile == INVALID_HANDLE_VALUE )
	{
		if( wTmpPath != NULL )
		{
			free( wTmpPath );
		}
		outOsErr = ERROR_FILE_EXISTS;
		Mem_Free( tempPath );
		return false;
	}

	bool ok = true;
	if( headerText != NULL && headerLen > 0 )
	{
		ok = Con_WriteAllHandle( hFile, headerText, headerLen, outBytesWritten, outOsErr );
	}
	if( ok && bodyText != NULL && bodyLen > 0 )
	{
		ok = Con_WriteAllHandle( hFile, bodyText, bodyLen, outBytesWritten, outOsErr );
	}
	if( ok && !FlushFileBuffers( hFile ) )
	{
		outOsErr = FS_ExplicitError();
		ok = false;
	}
	if( !CloseHandle( hFile ) && ok )
	{
		outOsErr = FS_ExplicitError();
		ok = false;
	}

	if( ok )
	{
		int wDstErr = 0;
		wchar_t* wDstPath = FS_ExplicitWidePath( osFilePath, wDstErr );
		if( wDstPath == NULL )
		{
			outOsErr = ( wDstErr != 0 ) ? wDstErr : ERROR_INVALID_NAME;
			ok = false;
		}
		else
		{
			if( !MoveFileExW( wTmpPath, wDstPath, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH ) )
			{
				outOsErr = FS_ExplicitError();
				ok = false;
			}
			free( wDstPath );
		}
	}

	if( !ok )
	{
		DeleteFileW( wTmpPath );
	}

	free( wTmpPath );
	Mem_Free( tempPath );
	return ok;
#else
	// Stage to sibling temp file opened with O_NONBLOCK | O_EXCL, then atomically rename into place
	// so FIFOs can never block and failed writes never truncate an existing file.
	const size_t tmpCap = pathLen + 48;
	char* tempPath = ( char* )Mem_Alloc( tmpCap, TAG_SYSTEM );
	if( tempPath == NULL )
	{
		outOsErr = ENOMEM;
		return false;
	}

	const unsigned long pid = ( unsigned long )getpid();
	int fd = -1;
	for( int attempt = 0; attempt < 16; attempt++ )
	{
		const uint32 seq = g_conSaveTempSeq.fetch_add( 1, std::memory_order_relaxed );
		snprintf( tempPath, tmpCap, "%s.tmp.%lu.%u", osFilePath, pid, seq );
		fd = open( tempPath, O_WRONLY | O_CREAT | O_EXCL | O_NONBLOCK, 0644 );
		if( fd >= 0 )
		{
			break;
		}
		if( errno != EEXIST )
		{
			outOsErr = FS_ExplicitError();
			Mem_Free( tempPath );
			return false;
		}
	}
	if( fd < 0 )
	{
		outOsErr = EEXIST;
		Mem_Free( tempPath );
		return false;
	}

	bool ok = true;
	if( headerText != NULL && headerLen > 0 )
	{
		ok = Con_WriteAllFd( fd, headerText, headerLen, outBytesWritten, outOsErr );
	}
	if( ok && bodyText != NULL && bodyLen > 0 )
	{
		ok = Con_WriteAllFd( fd, bodyText, bodyLen, outBytesWritten, outOsErr );
	}
	if( close( fd ) != 0 && ok )
	{
		outOsErr = FS_ExplicitError();
		ok = false;
	}

	if( ok )
	{
		if( rename( tempPath, osFilePath ) != 0 )
		{
			outOsErr = FS_ExplicitError();
			unlink( tempPath );
			ok = false;
		}
	}
	else
	{
		unlink( tempPath );
	}

	Mem_Free( tempPath );
	return ok;
#endif
}

/*
===============================================================================

	idConsoleSaveModal

===============================================================================
*/

static void Con_FormatLocalTime( struct tm& outTm )
{
	const time_t now = time( NULL );
#if defined( _WIN32 )
	if( localtime_s( &outTm, &now ) != 0 )
	{
		memset( &outTm, 0, sizeof( outTm ) );
	}
#else
	if( localtime_r( &now, &outTm ) == NULL )
	{
		memset( &outTm, 0, sizeof( outTm ) );
	}
#endif
}

static void Con_FormatFileSize( uint64 bytes, char* outBuf, size_t outCap )
{
	if( bytes < 1024ULL )
	{
		snprintf( outBuf, outCap, "%llu B", ( unsigned long long )bytes );
	}
	else if( bytes < 1024ULL * 1024ULL )
	{
		snprintf( outBuf, outCap, "%.1f KB", ( double )bytes / 1024.0 );
	}
	else
	{
		snprintf( outBuf, outCap, "%.2f MB", ( double )bytes / ( 1024.0 * 1024.0 ) );
	}
}

static void Con_FormatTimestamp( ID_TIME_T mtime, char* outBuf, size_t outCap )
{
	if( outBuf == NULL || outCap == 0 )
	{
		return;
	}
	if( mtime <= 0 )
	{
		idStr::Copynz( outBuf, "--", ( int )outCap );
		return;
	}
	const time_t t = ( time_t )mtime;
	if( t <= ( time_t )0 || ( ID_TIME_T )t != mtime )
	{
		idStr::Copynz( outBuf, "--", ( int )outCap );
		return;
	}
	struct tm localTm;
#if defined( _WIN32 )
	if( localtime_s( &localTm, &t ) != 0 )
	{
		idStr::Copynz( outBuf, "--", ( int )outCap );
		return;
	}
#else
	if( localtime_r( &t, &localTm ) == NULL )
	{
		idStr::Copynz( outBuf, "--", ( int )outCap );
		return;
	}
#endif
	char tmp[ 64 ];
	snprintf( tmp, sizeof( tmp ), "%04d-%02d-%02d %02d:%02d",
			  localTm.tm_year + 1900, localTm.tm_mon + 1, localTm.tm_mday,
			  localTm.tm_hour, localTm.tm_min );
	idStr::Copynz( outBuf, tmp, ( int )outCap );
}

idConsoleSaveModal::idConsoleSaveModal() :
	isOpen( false ),
	needOpenPopup( false ),
	pendingClosePopup( false ),
	openedContextGen( -1 ),
	scopeWarnHitchOnly( false ),
	confirmOverwrite( false ),
	dirNotCreatedYet( false ),
	dirInputDirty( false ),
	sortColumn( CON_SAVE_SORT_NAME ),
	sortAscending( true ),
	hasDesktopDir( false )
#if defined( _WIN32 )
	, winDriveMask( 0 )
#endif
{
	dirInput[ 0 ] = '\0';
	fileInput[ 0 ] = '\0';
}

idConsoleSaveModal::~idConsoleSaveModal()
{
	entries.Clear();
	sortOrderScratch.Clear();
}

void idConsoleSaveModal::Shutdown()
{
	isOpen = false;
	needOpenPopup = false;
	pendingClosePopup = false;
	openedContextGen = -1;
	confirmOverwrite = false;
	dirNotCreatedYet = false;
	dirInputDirty = false;
	hasDesktopDir = false;
#if defined( _WIN32 )
	winDriveMask = 0;
#endif
	currentDir.Clear();
	dirInput[ 0 ] = '\0';
	fileInput[ 0 ] = '\0';
	pendingOverwritePath.Clear();
	dirError.Clear();
	saveError.Clear();
	savePathDir.Clear();
	debugLogsDir.Clear();
	basePathDir.Clear();
	homeDir.Clear();
	desktopDir.Clear();
	entries.Clear();
	sortOrderScratch.Clear();
}

idStr idConsoleSaveModal::JoinOSPath( const char* dir, const char* leaf )
{
	idStr out = ( dir != NULL ) ? dir : "";
	if( leaf == NULL || leaf[ 0 ] == '\0' )
	{
		return out;
	}
	if( out.Length() > 0 && !Con_IsPathSep( out[ out.Length() - 1 ] ) )
	{
#if defined( _WIN32 )
		out.Append( '\\' );
#else
		out.Append( '/' );
#endif
	}
	out.Append( leaf );
	return out;
}

idStr idConsoleSaveModal::FormatDefaultFilename( bool warnHitchOnly )
{
	struct tm localTm;
	Con_FormatLocalTime( localTm );
	char buf[ 64 ];
	snprintf( buf, sizeof( buf ),
			  warnHitchOnly ? "console_warnings_%04d%02d%02d-%02d%02d%02d.txt" : "console_%04d%02d%02d-%02d%02d%02d.txt",
			  localTm.tm_year + 1900, localTm.tm_mon + 1, localTm.tm_mday,
			  localTm.tm_hour, localTm.tm_min, localTm.tm_sec );
	return idStr( buf );
}

void idConsoleSaveModal::RefreshQuickPaths()
{
	savePathDir.Clear();
	debugLogsDir.Clear();
	basePathDir.Clear();
	homeDir.Clear();
	desktopDir.Clear();
	hasDesktopDir = false;

	const char* savePath = ( cvarSystem != NULL ) ? cvarSystem->GetCVarString( "fs_savepath" ) : "";
	const char* basePath = ( cvarSystem != NULL ) ? cvarSystem->GetCVarString( "fs_basepath" ) : "";
	const char* gameDir = ( cvarSystem != NULL ) ? cvarSystem->GetCVarString( "fs_game" ) : "";
	if( gameDir == NULL || gameDir[ 0 ] == '\0' )
	{
		gameDir = BASE_GAMEDIR;
	}

	if( savePath != NULL && savePath[ 0 ] != '\0' )
	{
		savePathDir = savePath;
		idStr gameSub = JoinOSPath( savePath, gameDir );
		idStr dbgSub = JoinOSPath( gameSub.c_str(), "debug" );
		debugLogsDir = JoinOSPath( dbgSub.c_str(), "console" );
	}
	if( basePath != NULL && basePath[ 0 ] != '\0' )
	{
		basePathDir = basePath;
	}

#if defined( _WIN32 )
	winDriveMask = ( uint32 )GetLogicalDrives();
	const wchar_t* wHome = _wgetenv( L"USERPROFILE" );
	if( wHome != NULL && wHome[ 0 ] != 0 )
	{
		char utf8Home[ 1024 ];
		utf8Home[ 0 ] = '\0';
		if( WideCharToMultiByte( CP_UTF8, 0, wHome, -1, utf8Home, ( int )sizeof( utf8Home ), NULL, NULL ) > 0 )
		{
			homeDir = utf8Home;
		}
	}
#else
	const char* envHome = getenv( "HOME" );
	if( envHome != NULL && envHome[ 0 ] != '\0' )
	{
		homeDir = envHome;
	}
#endif
	if( !homeDir.IsEmpty() )
	{
		desktopDir = JoinOSPath( homeDir.c_str(), "Desktop" );
		fsStat64_t st;
		hasDesktopDir = FS_Stat64( desktopDir.c_str(), st, NULL ) && st.isDir;
	}
}

void idConsoleSaveModal::Open( bool warnHitchOnly )
{
	isOpen = true;
	needOpenPopup = true;
	pendingClosePopup = false;
	openedContextGen = -1;
	scopeWarnHitchOnly = warnHitchOnly;
	confirmOverwrite = false;
	dirInputDirty = false;
	pendingOverwritePath.Clear();
	saveError.Clear();
	dirError.Clear();

	RefreshQuickPaths();

	const idStr defName = FormatDefaultFilename( warnHitchOnly );
	idStr::Copynz( fileInput, defName.c_str(), sizeof( fileInput ) );

	idStr startDir;
	if( !debugLogsDir.IsEmpty() )
	{
		startDir = debugLogsDir;
	}
	else if( !savePathDir.IsEmpty() )
	{
		startDir = savePathDir;
	}
	else if( !homeDir.IsEmpty() )
	{
		startDir = homeDir;
	}
	else if( !basePathDir.IsEmpty() )
	{
		startDir = basePathDir;
	}
	else
	{
		startDir = ".";
	}

	NavigateTo( startDir.c_str() );
}

void idConsoleSaveModal::Close()
{
	if( isOpen )
	{
		pendingClosePopup = true;
		isOpen = false;
#if !defined( CONSOLE_SAVE_MODAL_NO_IMGUI )
		if( ImGuiHook::IsInitialized() )
		{
			ImGuiHook::ResetInputLatches();
		}
#endif
	}
	needOpenPopup = false;
	confirmOverwrite = false;
	pendingOverwritePath.Clear();
	saveError.Clear();
	entries.Clear();
	sortOrderScratch.Clear();
	dirError.Clear();
	dirNotCreatedYet = false;
	dirInputDirty = false;
}

bool idConsoleSaveModal::HandleEscape()
{
	if( !isOpen )
	{
		return false;
	}
	if( confirmOverwrite )
	{
		confirmOverwrite = false;
		pendingOverwritePath.Clear();
		return true;
	}
	Close();
	return true;
}

idStr idConsoleSaveModal::ExpandHomePrefix( const char* path ) const
{
	idStr cleaned = ( path != NULL ) ? path : "";
#if !defined( _WIN32 )
	if( !homeDir.IsEmpty() && cleaned.Length() > 0 && cleaned[ 0 ] == '~' && ( cleaned.Length() == 1 || cleaned[ 1 ] == '/' ) )
	{
		idStr expanded = homeDir;
		if( cleaned.Length() > 1 )
		{
			expanded.Append( cleaned.c_str() + 1 );
		}
		return expanded;
	}
#endif
	return cleaned;
}

void idConsoleSaveModal::NavigateTo( const char* dirPath )
{
	if( dirPath == NULL || dirPath[ 0 ] == '\0' )
	{
		return;
	}

	idStr cleaned = dirPath;
	cleaned.StripTrailingWhitespace();
	cleaned.StripLeading( ' ' );
	cleaned = ExpandHomePrefix( cleaned.c_str() );

	while( cleaned.Length() > 1 && Con_IsPathSep( cleaned[ cleaned.Length() - 1 ] ) )
	{
#if defined( _WIN32 )
		if( cleaned.Length() == 3 && cleaned[ 1 ] == ':' )
		{
			break;
		}
#endif
		cleaned.CapLength( cleaned.Length() - 1 );
	}

	currentDir = cleaned;
	idStr::Copynz( dirInput, currentDir.c_str(), sizeof( dirInput ) );
	dirInputDirty = false;
	confirmOverwrite = false;
	pendingOverwritePath.Clear();
	saveError.Clear();
	RefreshEntries();
}

void idConsoleSaveModal::NavigateUp()
{
	if( currentDir.IsEmpty() )
	{
		return;
	}
	idStr parent = currentDir;
	while( parent.Length() > 1 && Con_IsPathSep( parent[ parent.Length() - 1 ] ) )
	{
#if defined( _WIN32 )
		if( parent.Length() == 3 && parent[ 1 ] == ':' )
		{
			return;
		}
#endif
		parent.CapLength( parent.Length() - 1 );
	}

	int lastSep = -1;
	for( int i = parent.Length() - 1; i >= 0; i-- )
	{
		if( Con_IsPathSep( parent[ i ] ) )
		{
			lastSep = i;
			break;
		}
	}

	if( lastSep < 0 )
	{
		return;
	}
	if( lastSep == 0 )
	{
		NavigateTo( "/" );
		return;
	}
#if defined( _WIN32 )
	if( lastSep == 2 && parent[ 1 ] == ':' )
	{
		parent.CapLength( 3 );
		NavigateTo( parent.c_str() );
		return;
	}
#endif
	parent.CapLength( lastSep );
	NavigateTo( parent.c_str() );
}

void idConsoleSaveModal::SortEntries()
{
	const int n = entries.Num();
	if( n <= 1 )
	{
		return;
	}

	class idSort_ConDirIndex : public idSort_Quick< int, idSort_ConDirIndex >
	{
	public:
		const conDirEntry_t*	items;
		conSaveSortCol_t		col;
		bool					asc;

		idSort_ConDirIndex( const conDirEntry_t* inItems, conSaveSortCol_t inCol, bool inAsc ) :
			items( inItems ),
			col( inCol ),
			asc( inAsc )
		{
		}

		int Compare( const int& a, const int& b ) const
		{
			const conDirEntry_t& ea = items[ a ];
			const conDirEntry_t& eb = items[ b ];

			if( ea.isDir != eb.isDir )
			{
				return ea.isDir ? -1 : 1;
			}

			int primary = 0;
			if( col == CON_SAVE_SORT_SIZE )
			{
				if( !ea.isDir )
				{
					if( ea.size < eb.size )
					{
						primary = -1;
					}
					else if( ea.size > eb.size )
					{
						primary = 1;
					}
				}
			}
			else if( col == CON_SAVE_SORT_MTIME )
			{
				if( ea.mtime < eb.mtime )
				{
					primary = -1;
				}
				else if( ea.mtime > eb.mtime )
				{
					primary = 1;
				}
			}
			else
			{
				primary = idStr::Icmp( ea.name.c_str(), eb.name.c_str() );
			}

			if( primary != 0 )
			{
				return asc ? primary : -primary;
			}

			if( col != CON_SAVE_SORT_NAME )
			{
				const int tie = idStr::Icmp( ea.name.c_str(), eb.name.c_str() );
				if( tie != 0 )
				{
					return tie;
				}
			}

			return idStr::Cmp( ea.name.c_str(), eb.name.c_str() );
		}
	};

	sortOrderScratch.SetNum( n );
	for( int i = 0; i < n; i++ )
	{
		sortOrderScratch[ i ] = i;
	}

	const idSort_ConDirIndex sorter( entries.Ptr(), sortColumn, sortAscending );
	sortOrderScratch.SortWithTemplate( sorter );

	// Permute entries in-place via cycle decomposition using std::move
	// (idStr defines SSO-aware noexcept move ctor/assignment in neo/idlib/Str.h).
	for( int i = 0; i < n; i++ )
	{
		if( sortOrderScratch[ i ] == i || sortOrderScratch[ i ] < 0 )
		{
			continue;
		}
		conDirEntry_t tmp = std::move( entries[ i ] );
		int cur = i;
		while( true )
		{
			const int next = sortOrderScratch[ cur ];
			sortOrderScratch[ cur ] = -1;
			if( next == i || next < 0 || next >= n )
			{
				entries[ cur ] = std::move( tmp );
				break;
			}
			entries[ cur ] = std::move( entries[ next ] );
			cur = next;
		}
	}
}

void idConsoleSaveModal::RefreshEntries()
{
	entries.SetNum( 0 );
	dirError.Clear();
	dirNotCreatedYet = false;

	if( currentDir.IsEmpty() )
	{
		return;
	}

#if defined( _WIN32 )
	winDriveMask = ( uint32 )GetLogicalDrives();

	fsStat64_t dirSt;
	int statErr = 0;
	if( !FS_Stat64( currentDir.c_str(), dirSt, &statErr ) )
	{
		if( statErr == ERROR_FILE_NOT_FOUND || statErr == ERROR_PATH_NOT_FOUND )
		{
			dirNotCreatedYet = true;
			return;
		}
		char errBuf[ 640 ];
		char msgBuf[ 768 ];
		Con_FormatOsError( statErr, errBuf, sizeof( errBuf ) );
		snprintf( msgBuf, sizeof( msgBuf ), "Cannot open directory: %s", errBuf );
		dirError = msgBuf;
		return;
	}
	if( !dirSt.isDir )
	{
		dirError = "Path is not a directory.";
		return;
	}

	const idStr pattern = JoinOSPath( currentDir.c_str(), "*" );
	int wErr = 0;
	wchar_t* wPattern = FS_ExplicitWidePath( pattern.c_str(), wErr );
	if( wPattern == NULL )
	{
		char errBuf[ 640 ];
		char msgBuf[ 768 ];
		Con_FormatOsError( wErr, errBuf, sizeof( errBuf ) );
		snprintf( msgBuf, sizeof( msgBuf ), "Cannot enumerate directory: %s", errBuf );
		dirError = msgBuf;
		return;
	}

	WIN32_FIND_DATAW fd;
	HANDLE hFind = FindFirstFileW( wPattern, &fd );
	free( wPattern );
	if( hFind == INVALID_HANDLE_VALUE )
	{
		const DWORD err = GetLastError();
		if( err != ERROR_FILE_NOT_FOUND && err != ERROR_NO_MORE_FILES )
		{
			char errBuf[ 640 ];
			char msgBuf[ 768 ];
			Con_FormatOsError( ( int )err, errBuf, sizeof( errBuf ) );
			snprintf( msgBuf, sizeof( msgBuf ), "Cannot read directory: %s", errBuf );
			dirError = msgBuf;
		}
		return;
	}

	do
	{
		if( wcscmp( fd.cFileName, L"." ) == 0 || wcscmp( fd.cFileName, L".." ) == 0 )
		{
			continue;
		}

		char utf8Name[ 1024 ];
		const int convLen = WideCharToMultiByte( CP_UTF8, 0, fd.cFileName, -1, utf8Name, ( int )sizeof( utf8Name ), NULL, NULL );
		if( convLen <= 0 )
		{
			continue;
		}

		conDirEntry_t entry;
		entry.name = utf8Name;
		entry.isDir = ( ( fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) != 0 );
		entry.size = ( ( uint64 )fd.nFileSizeHigh << 32 ) | ( uint64 )fd.nFileSizeLow;
		const uint64 ft100ns = ( ( uint64 )fd.ftLastWriteTime.dwHighDateTime << 32 ) | ( uint64 )fd.ftLastWriteTime.dwLowDateTime;
		static const uint64 kWinToUnixEpoch100ns = 116444736000000000ULL;
		entry.mtime = ( ft100ns >= kWinToUnixEpoch100ns ) ? ( ID_TIME_T )( ( ft100ns - kWinToUnixEpoch100ns ) / 10000000ULL ) : ( ID_TIME_T )0;

		if( ( fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ) != 0 )
		{
			const idStr fullChild = JoinOSPath( currentDir.c_str(), utf8Name );
			fsStat64_t childSt;
			if( !FS_Stat64( fullChild.c_str(), childSt, NULL ) )
			{
				continue;
			}
			entry.isDir = childSt.isDir;
			entry.size = childSt.size;
			entry.mtime = childSt.mtime;
		}

		if( entry.isDir )
		{
			idStr::Copynz( entry.sizeStr, "<DIR>", ( int )sizeof( entry.sizeStr ) );
		}
		else
		{
			Con_FormatFileSize( entry.size, entry.sizeStr, sizeof( entry.sizeStr ) );
		}
		Con_FormatTimestamp( entry.mtime, entry.mtimeStr, sizeof( entry.mtimeStr ) );

		entries.Append( entry );
	}
	while( FindNextFileW( hFind, &fd ) != 0 );

	FindClose( hFind );
#else
	DIR* d = opendir( currentDir.c_str() );
	if( d == NULL )
	{
		const int err = errno;
		if( err == ENOENT )
		{
			dirNotCreatedYet = true;
			return;
		}
		char errBuf[ 640 ];
		char msgBuf[ 768 ];
		Con_FormatOsError( err, errBuf, sizeof( errBuf ) );
		snprintf( msgBuf, sizeof( msgBuf ), "Cannot open directory: %s", errBuf );
		dirError = msgBuf;
		return;
	}

	struct dirent* ent = NULL;
	while( ( ent = readdir( d ) ) != NULL )
	{
		if( strcmp( ent->d_name, "." ) == 0 || strcmp( ent->d_name, ".." ) == 0 )
		{
			continue;
		}

		const idStr childPath = JoinOSPath( currentDir.c_str(), ent->d_name );
		struct stat st;
		if( stat( childPath.c_str(), &st ) != 0 )
		{
			continue;
		}

		conDirEntry_t entry;
		entry.name = ent->d_name;
		entry.isDir = S_ISDIR( st.st_mode );
		entry.size = entry.isDir ? 0ULL : ( uint64 )st.st_size;
		entry.mtime = ( ID_TIME_T )st.st_mtime;
		if( entry.isDir )
		{
			idStr::Copynz( entry.sizeStr, "<DIR>", ( int )sizeof( entry.sizeStr ) );
		}
		else
		{
			Con_FormatFileSize( entry.size, entry.sizeStr, sizeof( entry.sizeStr ) );
		}
		Con_FormatTimestamp( entry.mtime, entry.mtimeStr, sizeof( entry.mtimeStr ) );
		entries.Append( entry );
	}
	closedir( d );
#endif

	SortEntries();
}

bool idConsoleSaveModal::ExecuteSave( const char* targetOSPath, const idConsoleLog& sessionLog, idSysMutex& consoleMutex, idStr& outToastMsg, bool& outToastIsError )
{
	char* bodyBuf = NULL;
	size_t bodyLen = 0;
	uint64 lineCount = 0;
	bool snapshotOk = false;

#if defined( _WIN32 )
	const bool useCRLF = true;
	const char* eol = "\r\n";
#else
	const bool useCRLF = false;
	const char* eol = "\n";
#endif

	{
		idScopedCriticalSection lock( consoleMutex );
		snapshotOk = sessionLog.BuildStrippedExportBuffer( scopeWarnHitchOnly, useCRLF, bodyBuf, bodyLen, lineCount, false );
	}

	if( !snapshotOk || bodyBuf == NULL )
	{
		saveError = "Failed to allocate snapshot buffer for console log export.";
		return false;
	}

	struct tm localTm;
	Con_FormatLocalTime( localTm );
	char tsBuf[ 64 ];
	snprintf( tsBuf, sizeof( tsBuf ), "%04d-%02d-%02d %02d:%02d:%02d",
			  localTm.tm_year + 1900, localTm.tm_mon + 1, localTm.tm_mday,
			  localTm.tm_hour, localTm.tm_min, localTm.tm_sec );

	const char* scopeLabel = scopeWarnHitchOnly ? "Warnings & Hitches Only" : "Full Session Log";
	char headerBuf[ 512 ];
	const int headerLenInt = snprintf(
		headerBuf, sizeof( headerBuf ),
		"// Version: %s %s | Branch %s | %s %s%s"
		"// Timestamp: %s%s"
		"// Scope: %s (%llu lines)%s%s",
		ENGINE_VERSION, BUILD_STRING, ENGINE_BRANCH, ID__DATE__, ID__TIME__, eol,
		tsBuf, eol,
		scopeLabel, ( unsigned long long )lineCount, eol, eol );
	const size_t headerLen = ( headerLenInt > 0 && ( size_t )headerLenInt < sizeof( headerBuf ) ) ? ( size_t )headerLenInt : strlen( headerBuf );

	uint64 bytesWritten = 0;
	int osErr = 0;
	const bool wroteOk = Con_WriteExplicitLogFile( targetOSPath, headerBuf, headerLen, bodyBuf, bodyLen, bytesWritten, osErr );
	Mem_Free( bodyBuf );

	if( !wroteOk )
	{
		char errBuf[ 640 ];
		char msgBuf[ 768 ];
		Con_FormatOsError( osErr, errBuf, sizeof( errBuf ) );
		snprintf( msgBuf, sizeof( msgBuf ), "Save failed: %s", errBuf );
		saveError = msgBuf;
		confirmOverwrite = false;
		pendingOverwritePath.Clear();
		return false;
	}

	char sizeBuf[ 64 ];
	Con_FormatFileSize( bytesWritten, sizeBuf, sizeof( sizeBuf ) );
	char toastBuf[ 1024 ];
	snprintf( toastBuf, sizeof( toastBuf ), "Saved %llu lines (%s) to %s", ( unsigned long long )lineCount, sizeBuf, targetOSPath );
	outToastMsg = toastBuf;
	outToastIsError = false;
	Close();
	return true;
}

bool idConsoleSaveModal::BeginSaveFlow( const idConsoleLog& sessionLog, idSysMutex& consoleMutex, idStr& outToastMsg, bool& outToastIsError )
{
	saveError.Clear();

	idStr cleanFile = fileInput;
	cleanFile.StripLeading( ' ' );
	cleanFile.StripTrailingWhitespace();
	cleanFile = ExpandHomePrefix( cleanFile.c_str() );
	if( cleanFile.IsEmpty() )
	{
		saveError = "Please enter a filename.";
		return false;
	}
	if( Con_IsPathSep( cleanFile[ cleanFile.Length() - 1 ] ) )
	{
		saveError = "Filename cannot end with a path separator.";
		return false;
	}
	int lastSep = -1;
	for( int i = cleanFile.Length() - 1; i >= 0; i-- )
	{
		if( Con_IsPathSep( cleanFile[ i ] ) )
		{
			lastSep = i;
			break;
		}
	}
	const char* leaf = ( lastSep >= 0 ) ? ( cleanFile.c_str() + lastSep + 1 ) : cleanFile.c_str();
	if( idStr::Cmp( leaf, "." ) == 0 || idStr::Cmp( leaf, ".." ) == 0 )
	{
		saveError = "Invalid filename.";
		return false;
	}

	idStr baseDir = currentDir;
	if( dirInputDirty )
	{
		idStr editedDir = dirInput;
		editedDir.StripLeading( ' ' );
		editedDir.StripTrailingWhitespace();
		editedDir = ExpandHomePrefix( editedDir.c_str() );
		if( !editedDir.IsEmpty() )
		{
			baseDir = editedDir;
		}
	}

	idStr targetPath;
	const bool fileIsAbsolute =
#if defined( _WIN32 )
		( cleanFile.Length() >= 2 && ( ( cleanFile[ 1 ] == ':' ) || ( Con_IsPathSep( cleanFile[ 0 ] ) && Con_IsPathSep( cleanFile[ 1 ] ) ) ) );
#else
		( cleanFile[ 0 ] == '/' );
#endif

	if( fileIsAbsolute )
	{
		targetPath = cleanFile;
	}
	else
	{
		targetPath = JoinOSPath( baseDir.c_str(), cleanFile.c_str() );
	}

	fsStat64_t st;
	if( FS_Stat64( targetPath.c_str(), st, NULL ) )
	{
		if( st.isDir )
		{
			saveError = "Target path is a directory, not a file.";
			return false;
		}
		if( !st.isRegular )
		{
			saveError = "Target path is not a regular file.";
			return false;
		}
		confirmOverwrite = true;
		pendingOverwritePath = targetPath;
		return false;
	}

	return ExecuteSave( targetPath.c_str(), sessionLog, consoleMutex, outToastMsg, outToastIsError );
}

#if !defined( CONSOLE_SAVE_MODAL_NO_IMGUI )

bool idConsoleSaveModal::Draw( const idConsoleLog& sessionLog, idSysMutex& consoleMutex, idStr& outToastMsg, bool& outToastIsError )
{
	static const char* const kModalPopupName = "Save Console Log###ConsoleSaveModal";

	if( !isOpen )
	{
		if( pendingClosePopup )
		{
			pendingClosePopup = false;
			if( ImGui::BeginPopupModal( kModalPopupName, NULL, ImGuiWindowFlags_NoSavedSettings ) )
			{
				ImGui::CloseCurrentPopup();
				ImGui::EndPopup();
			}
		}
		return false;
	}

	const int ctxGen = ImGuiHook::ContextGeneration();
	if( needOpenPopup || openedContextGen != ctxGen )
	{
		ImGui::OpenPopup( kModalPopupName );
		needOpenPopup = false;
		pendingClosePopup = false;
		openedContextGen = ctxGen;
	}

	const ImGuiIO& io = ImGui::GetIO();
	const float dispW = Max( 320.0f, io.DisplaySize.x );
	const float dispH = Max( 240.0f, io.DisplaySize.y );
	const float modalW = idMath::ClampFloat( 540.0f, dispW * 0.88f, 760.0f * Max( 1.0f, dispH / 1080.0f ) );
	const float modalH = idMath::ClampFloat( 380.0f, dispH * 0.85f, 540.0f * Max( 1.0f, dispH / 1080.0f ) );

	ImGui::SetNextWindowPos( ImVec2( dispW * 0.5f, dispH * 0.5f ), ImGuiCond_Always, ImVec2( 0.5f, 0.5f ) );
	ImGui::SetNextWindowSize( ImVec2( modalW, modalH ), ImGuiCond_Always );

	bool modalSaved = false;
	bool openFlag = true;
	const ImGuiWindowFlags modalFlags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;

	if( ImGui::BeginPopupModal( kModalPopupName, &openFlag, modalFlags ) )
	{
		uint64 sessionAllCount = 0;
		uint64 sessionWarnCount = 0;
		{
			idScopedCriticalSection lock( consoleMutex );
			sessionAllCount = sessionLog.GetSessionAllCount();
			sessionWarnCount = sessionLog.GetSessionWarnHitchCount();
		}

		// Quick-jump bar
		bool anyQuickBtn = false;
		if( !savePathDir.IsEmpty() )
		{
			if( anyQuickBtn )
			{
				ImGui::SameLine();
			}
			anyQuickBtn = true;
			if( ImGui::Button( "Save Path" ) )
			{
				NavigateTo( savePathDir.c_str() );
			}
		}
		if( !debugLogsDir.IsEmpty() )
		{
			if( anyQuickBtn )
			{
				ImGui::SameLine();
			}
			anyQuickBtn = true;
			if( ImGui::Button( "Debug Logs" ) )
			{
				NavigateTo( debugLogsDir.c_str() );
			}
		}
		if( !basePathDir.IsEmpty() )
		{
			if( anyQuickBtn )
			{
				ImGui::SameLine();
			}
			anyQuickBtn = true;
			if( ImGui::Button( "Base Path" ) )
			{
				NavigateTo( basePathDir.c_str() );
			}
		}
		if( !homeDir.IsEmpty() )
		{
			if( anyQuickBtn )
			{
				ImGui::SameLine();
			}
			anyQuickBtn = true;
			if( ImGui::Button( "Home" ) )
			{
				NavigateTo( homeDir.c_str() );
			}
		}
		if( hasDesktopDir )
		{
			if( anyQuickBtn )
			{
				ImGui::SameLine();
			}
			anyQuickBtn = true;
			if( ImGui::Button( "Desktop" ) )
			{
				NavigateTo( desktopDir.c_str() );
			}
		}
#if defined( _WIN32 )
		if( winDriveMask != 0 )
		{
			bool firstDrive = true;
			for( int d = 0; d < 26; d++ )
			{
				if( ( winDriveMask & ( 1u << d ) ) == 0 )
				{
					continue;
				}
				if( !firstDrive )
				{
					ImGui::SameLine();
				}
				firstDrive = false;
				char driveLabel[ 8 ];
				snprintf( driveLabel, sizeof( driveLabel ), "%c:\\", 'A' + d );
				if( ImGui::SmallButton( driveLabel ) )
				{
					NavigateTo( driveLabel );
				}
			}
		}
#endif

		// Directory path input bar + Go / Up / Refresh
		const float navBtnW = ImGui::CalcTextSize( "Go" ).x + ImGui::CalcTextSize( ".. Up" ).x + ImGui::CalcTextSize( "Refresh" ).x + 64.0f;
		ImGui::SetNextItemWidth( Max( 120.0f, ImGui::GetContentRegionAvail().x - navBtnW ) );
		const bool dirEnter = ImGui::InputText( "##DirPath", dirInput, sizeof( dirInput ), ImGuiInputTextFlags_EnterReturnsTrue );
		if( ImGui::IsItemEdited() )
		{
			dirInputDirty = true;
			confirmOverwrite = false;
			pendingOverwritePath.Clear();
			saveError.Clear();
		}
		if( dirEnter )
		{
			NavigateTo( dirInput );
		}
		ImGui::SameLine();
		if( ImGui::Button( "Go" ) )
		{
			NavigateTo( dirInput );
		}
		ImGui::SameLine();
		if( ImGui::Button( ".. Up" ) )
		{
			NavigateUp();
		}
		ImGui::SameLine();
		if( ImGui::Button( "Refresh" ) )
		{
			if( dirInputDirty )
			{
				NavigateTo( dirInput );
			}
			else
			{
				RefreshEntries();
			}
		}

		// Reserve space for filename, active log summary, errors/overwrite confirm, and action buttons
		const float lineH = ImGui::GetFrameHeightWithSpacing();
		float footerReserve = lineH * 3.8f + 16.0f;
		if( !saveError.IsEmpty() )
		{
			footerReserve += lineH;
		}
		if( confirmOverwrite )
		{
			footerReserve += lineH * 1.4f;
		}

		// Directory listing
		const float listH = Max( 100.0f, ImGui::GetContentRegionAvail().y - footerReserve );
		if( !dirError.IsEmpty() )
		{
			ImGui::BeginChild( "##DirErrBox", ImVec2( 0.0f, listH ), true );
			ImGui::TextColored( ImVec4( 1.0f, 0.42f, 0.38f, 1.0f ), "%s", dirError.c_str() );
			ImGui::EndChild();
		}
		else if( dirNotCreatedYet )
		{
			ImGui::BeginChild( "##DirNewBox", ImVec2( 0.0f, listH ), true );
			ImGui::TextColored( ImVec4( 0.85f, 0.78f, 0.46f, 1.0f ), "Directory does not exist yet - missing parent folders will be created when you save." );
			ImGui::EndChild();
		}
		else
		{
			const ImGuiTableFlags tableFlags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
											   ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerV |
											   ImGuiTableFlags_Sortable | ImGuiTableFlags_Resizable |
											   ImGuiTableFlags_NoSavedSettings;
			if( ImGui::BeginTable( "##DirEntries", 3, tableFlags, ImVec2( 0.0f, listH ) ) )
			{
				const float uiScale = Max( 1.0f, ImGui::GetFontSize() / 13.0f );
				ImGui::TableSetupScrollFreeze( 0, 1 );
				ImGui::TableSetupColumn( "Name", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_DefaultSort );
				ImGui::TableSetupColumn( "Size", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 96.0f * uiScale );
				ImGui::TableSetupColumn( "Modified", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 136.0f * uiScale );
				ImGui::TableHeadersRow();

				if( ImGuiTableSortSpecs* sortSpecs = ImGui::TableGetSortSpecs() )
				{
					if( sortSpecs->SpecsDirty && sortSpecs->SpecsCount > 0 )
					{
						const int colIdx = sortSpecs->Specs[ 0 ].ColumnIndex;
						if( colIdx == 1 )
						{
							sortColumn = CON_SAVE_SORT_SIZE;
						}
						else if( colIdx == 2 )
						{
							sortColumn = CON_SAVE_SORT_MTIME;
						}
						else
						{
							sortColumn = CON_SAVE_SORT_NAME;
						}
						sortAscending = ( sortSpecs->Specs[ 0 ].SortDirection == ImGuiSortDirection_Ascending );
						SortEntries();
						sortSpecs->SpecsDirty = false;
					}
				}

				idStr pendingNavDir;
				bool triggerDoubleClickSave = false;

				ImGuiListClipper clipper;
				clipper.Begin( entries.Num() );
				while( clipper.Step() )
				{
					for( int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++ )
					{
						const conDirEntry_t& e = entries[ i ];
						ImGui::TableNextRow();
						ImGui::TableNextColumn();

						ImGui::PushID( i );
						const bool isSelected = !e.isDir && ( idStr::Cmp( fileInput, e.name.c_str() ) == 0 );
						if( ImGui::Selectable( "##row", isSelected, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick ) )
						{
							if( e.isDir )
							{
								if( ImGui::IsMouseDoubleClicked( 0 ) )
								{
									pendingNavDir = JoinOSPath( currentDir.c_str(), e.name.c_str() );
								}
							}
							else
							{
								idStr::Copynz( fileInput, e.name.c_str(), sizeof( fileInput ) );
								confirmOverwrite = false;
								pendingOverwritePath.Clear();
								saveError.Clear();
								if( ImGui::IsMouseDoubleClicked( 0 ) )
								{
									triggerDoubleClickSave = true;
								}
							}
						}
						ImGui::SameLine( 0.0f, 0.0f );
						if( e.isDir )
						{
							ImGui::PushStyleColor( ImGuiCol_Text, ImVec4( 0.85f, 0.78f, 0.46f, 1.0f ) );
							ImGui::TextUnformatted( "[DIR] " );
							ImGui::SameLine( 0.0f, 0.0f );
							ImGui::TextUnformatted( e.name.c_str() );
							ImGui::PopStyleColor();
						}
						else
						{
							ImGui::TextUnformatted( e.name.c_str() );
						}
						ImGui::PopID();

						ImGui::TableNextColumn();
						if( e.isDir )
						{
							ImGui::TextDisabled( "%s", e.sizeStr );
						}
						else
						{
							ImGui::TextUnformatted( e.sizeStr );
						}

						ImGui::TableNextColumn();
						if( e.isDir || e.mtime <= 0 || e.mtimeStr[ 0 ] == '-' )
						{
							ImGui::TextDisabled( "%s", e.mtimeStr );
						}
						else
						{
							ImGui::TextUnformatted( e.mtimeStr );
						}
					}
				}

				ImGui::EndTable();

				if( !pendingNavDir.IsEmpty() )
				{
					NavigateTo( pendingNavDir.c_str() );
				}
				else if( triggerDoubleClickSave )
				{
					modalSaved = BeginSaveFlow( sessionLog, consoleMutex, outToastMsg, outToastIsError );
				}
			}
		}

		ImGui::Spacing();

		// Filename input
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted( "Filename:" );
		ImGui::SameLine();
		ImGui::SetNextItemWidth( -1.0f );
		const bool fileEnter = ImGui::InputText( "##FileName", fileInput, sizeof( fileInput ), ImGuiInputTextFlags_EnterReturnsTrue );
		if( ImGui::IsItemEdited() )
		{
			confirmOverwrite = false;
			pendingOverwritePath.Clear();
			saveError.Clear();
		}
		if( fileEnter )
		{
			modalSaved = BeginSaveFlow( sessionLog, consoleMutex, outToastMsg, outToastIsError );
		}

		// Active log scope summary (always exports whichever console log tab is active)
		ImGui::TextDisabled( "Saving active log: %s (%llu lines)",
							 scopeWarnHitchOnly ? "All Session Warnings & Hitches" : "All Session Logs",
							 ( unsigned long long )( scopeWarnHitchOnly ? sessionWarnCount : sessionAllCount ) );

		// Inline error message
		if( !saveError.IsEmpty() )
		{
			ImGui::TextColored( ImVec4( 1.0f, 0.38f, 0.34f, 1.0f ), "%s", saveError.c_str() );
		}

		// Overwrite confirmation inline banner
		if( confirmOverwrite )
		{
			ImGui::Separator();
			ImGui::TextColored( ImVec4( 1.0f, 0.78f, 0.25f, 1.0f ), "File exists: %s - Overwrite?", pendingOverwritePath.c_str() );
			if( ImGui::Button( "Overwrite" ) )
			{
				const idStr pathCopy = pendingOverwritePath;
				modalSaved = ExecuteSave( pathCopy.c_str(), sessionLog, consoleMutex, outToastMsg, outToastIsError );
			}
			ImGui::SameLine();
			if( ImGui::Button( "Cancel Overwrite" ) )
			{
				confirmOverwrite = false;
				pendingOverwritePath.Clear();
			}
		}
		else
		{
			const float btnW = 110.0f * Max( 1.0f, ImGui::GetFontSize() / 13.0f );
			ImGui::Separator();
			if( ImGui::Button( "Save", ImVec2( btnW, 0.0f ) ) )
			{
				modalSaved = BeginSaveFlow( sessionLog, consoleMutex, outToastMsg, outToastIsError );
			}
			ImGui::SameLine();
			if( ImGui::Button( "Cancel", ImVec2( btnW, 0.0f ) ) )
			{
				Close();
			}
		}

		if( !isOpen || !openFlag )
		{
			ImGui::CloseCurrentPopup();
			pendingClosePopup = false;
			Close();
			pendingClosePopup = false;
		}

		ImGui::EndPopup();
	}
	else if( isOpen )
	{
		Close();
		pendingClosePopup = false;
	}

	return modalSaved;
}

#endif /* !CONSOLE_SAVE_MODAL_NO_IMGUI */
