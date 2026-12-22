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

#include "PositionedIO.h"

#if defined( _WIN32 )
	#if !defined( _WIN32_WINNT ) || ( _WIN32_WINNT < 0x0600 )
		extern "C" __declspec( dllimport ) BOOL WINAPI CancelIoEx( HANDLE hFile, LPOVERLAPPED lpOverlapped );
	#endif
#else
	#include <dirent.h>
	#include <errno.h>
	#include <fcntl.h>
	#include <stdio.h>
	#include <sys/stat.h>
	#include <sys/types.h>
	#include <unistd.h>
#endif

/*
================
FS_ExplicitError
================
*/
int FS_ExplicitError()
{
#if defined( _WIN32 )
	const int err = ( int )GetLastError();
#else
	const int err = errno;
#endif
	return ( err != 0 ) ? err : -1;
}

#if defined( _WIN32 )
/*
================
FS_ExplicitWidePath

UTF-8 to UTF-16 (MB_ERR_INVALID_CHARS rejects invalid UTF-8), resolves the full path
sized from GetFullPathNameW, and applies \\?\ (or \\?\UNC\ for network shares).
Returns NULL and sets osError on failure; caller frees with free().
================
*/
wchar_t* FS_ExplicitWidePath( const char* OSPath, int& osError )
{
	osError = 0;
	if( OSPath == NULL || OSPath[ 0 ] == '\0' )
	{
		osError = ERROR_INVALID_NAME;
		return NULL;
	}
	const int units = MultiByteToWideChar( CP_UTF8, MB_ERR_INVALID_CHARS, OSPath, -1, NULL, 0 );
	wchar_t* given = ( units > 0 ) ? ( wchar_t* )malloc( ( size_t )units * sizeof( wchar_t ) ) : NULL;
	if( given == NULL || MultiByteToWideChar( CP_UTF8, MB_ERR_INVALID_CHARS, OSPath, -1, given, units ) != units )
	{
		osError = ( units > 0 && given == NULL ) ? ERROR_NOT_ENOUGH_MEMORY : FS_ExplicitError();
		free( given );
		return NULL;
	}
	for( int i = 0; given[ i ] != 0; i++ )
	{
		given[ i ] = ( given[ i ] == L'/' ) ? L'\\' : given[ i ];
	}
	const DWORD need = GetFullPathNameW( given, 0, NULL, NULL );
	wchar_t* full = ( need > 0 ) ? ( wchar_t* )malloc( ( size_t )need * sizeof( wchar_t ) ) : NULL;
	const DWORD got = ( full != NULL ) ? GetFullPathNameW( given, need, full, NULL ) : 0;
	if( got == 0 || got >= need )
	{
		osError = ( need > 0 && full == NULL ) ? ERROR_NOT_ENOUGH_MEMORY : ( ( got == 0 ) ? FS_ExplicitError() : ERROR_INVALID_NAME );
		free( given );
		free( full );
		return NULL;
	}
	free( given );
	const bool extended = ( wcsncmp( full, L"\\\\?\\", 4 ) == 0 || wcsncmp( full, L"\\\\.\\", 4 ) == 0 );
	const bool share = !extended && wcsncmp( full, L"\\\\", 2 ) == 0;
	const wchar_t* prefix = extended ? L"" : ( share ? L"\\\\?\\UNC" : L"\\\\?\\" );
	const wchar_t* rest = share ? full + 1 : full; // \\server\share becomes \\?\UNC\server\share
	const size_t prefixLength = wcslen( prefix );
	const size_t restLength = wcslen( rest );
	wchar_t* wPath = ( wchar_t* )malloc( ( prefixLength + restLength + 1 ) * sizeof( wchar_t ) );
	if( wPath == NULL )
	{
		osError = ERROR_NOT_ENOUGH_MEMORY;
		free( full );
		return NULL;
	}
	memcpy( wPath, prefix, prefixLength * sizeof( wchar_t ) );
	memcpy( wPath + prefixLength, rest, ( restLength + 1 ) * sizeof( wchar_t ) );
	free( full );
	return wPath;
}

static ID_TIME_T FS_FileTimeToUnixUtc( const FILETIME& ft )
{
	const uint64 ticks = ( ( uint64 )ft.dwHighDateTime << 32 ) | ( uint64 )ft.dwLowDateTime;
	return ( ticks >= 116444736000000000ULL ) ? ( ID_TIME_T )( ( ticks - 116444736000000000ULL ) / 10000000ULL ) : 0;
}

struct winTlsIoEvent_t
{
	HANDLE ev;

	winTlsIoEvent_t() : ev( CreateEventW( NULL, TRUE, FALSE, NULL ) )
	{
	}

	~winTlsIoEvent_t()
	{
		if( ev != NULL )
		{
			CloseHandle( ev );
			ev = NULL;
		}
	}
};

static HANDLE FS_GetWinTlsIoEvent()
{
	static thread_local winTlsIoEvent_t tlsEv;
	return tlsEv.ev;
}
#endif

/*
================
FS_Stat64
================
*/
bool FS_Stat64( const char* osPath, fsStat64_t& out, int* outOsError )
{
	out.size = 0;
	out.mtime = 0;
	out.isDir = false;
	out.isRegular = false;
	if( outOsError != NULL )
	{
		*outOsError = 0;
	}

	if( osPath == NULL || osPath[ 0 ] == '\0' )
	{
		if( outOsError != NULL )
		{
#if defined( _WIN32 )
			*outOsError = ERROR_INVALID_NAME;
#else
			*outOsError = EINVAL;
#endif
		}
		return false;
	}

#if defined( _WIN32 )
	int wideErr = 0;
	wchar_t* wPath = FS_ExplicitWidePath( osPath, wideErr );
	if( wPath == NULL )
	{
		if( outOsError != NULL )
		{
			*outOsError = wideErr;
		}
		return false;
	}

	WIN32_FILE_ATTRIBUTE_DATA fad;
	if( !GetFileAttributesExW( wPath, GetFileExInfoStandard, &fad ) )
	{
		if( outOsError != NULL )
		{
			*outOsError = FS_ExplicitError();
		}
		free( wPath );
		return false;
	}

	if( ( fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ) != 0 )
	{
		HANDLE h = CreateFileW( wPath, 0,
								FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
								NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL );
		free( wPath );
		if( h == INVALID_HANDLE_VALUE )
		{
			if( outOsError != NULL )
			{
				*outOsError = FS_ExplicitError();
			}
			return false;
		}

		BY_HANDLE_FILE_INFORMATION info;
		const BOOL ok = GetFileInformationByHandle( h, &info );
		if( !ok && outOsError != NULL )
		{
			*outOsError = FS_ExplicitError();
		}
		CloseHandle( h );
		if( !ok )
		{
			return false;
		}

		out.size = ( ( uint64 )info.nFileSizeHigh << 32 ) | ( uint64 )info.nFileSizeLow;
		out.mtime = FS_FileTimeToUnixUtc( info.ftLastWriteTime );
		out.isDir = ( ( info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) != 0 );
		out.isRegular = !out.isDir && ( ( info.dwFileAttributes & FILE_ATTRIBUTE_DEVICE ) == 0 );
		return true;
	}

	free( wPath );
	out.size = ( ( uint64 )fad.nFileSizeHigh << 32 ) | ( uint64 )fad.nFileSizeLow;
	out.mtime = FS_FileTimeToUnixUtc( fad.ftLastWriteTime );
	out.isDir = ( ( fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) != 0 );
	out.isRegular = !out.isDir && ( ( fad.dwFileAttributes & FILE_ATTRIBUTE_DEVICE ) == 0 );
	return true;
#else
	struct stat st;
	static_assert( sizeof( st.st_size ) == 8, "64-bit off_t required" );
	if( stat( osPath, &st ) != 0 )
	{
		if( outOsError != NULL )
		{
			*outOsError = FS_ExplicitError();
		}
		return false;
	}
	out.size = ( st.st_size >= 0 ) ? ( uint64 )st.st_size : 0ULL;
	out.mtime = ( ID_TIME_T )st.st_mtime;
	out.isDir = S_ISDIR( st.st_mode );
	out.isRegular = S_ISREG( st.st_mode );
	return true;
#endif
}

/*
===============================================================================
	idPositionedFile
===============================================================================
*/

idPositionedFile::idPositionedFile()
#if defined( _WIN32 )
	: handle( NULL )
#else
	: fd( -1 )
#endif
{
}

idPositionedFile::~idPositionedFile()
{
	Close();
}

bool idPositionedFile::Open( const char* _osPath, int* outOsError )
{
	Close();
	if( outOsError != NULL )
	{
		*outOsError = 0;
	}
	if( _osPath == NULL || _osPath[ 0 ] == '\0' )
	{
		if( outOsError != NULL )
		{
#if defined( _WIN32 )
			*outOsError = ERROR_INVALID_NAME;
#else
			*outOsError = EINVAL;
#endif
		}
		return false;
	}

#if defined( _WIN32 )
	int wideErr = 0;
	wchar_t* wPath = FS_ExplicitWidePath( _osPath, wideErr );
	if( wPath == NULL )
	{
		if( outOsError != NULL )
		{
			*outOsError = wideErr;
		}
		return false;
	}

	HANDLE h = CreateFileW( wPath,
							GENERIC_READ,
							FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
							NULL,
							OPEN_EXISTING,
							FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED,
							NULL );
	free( wPath );
	if( h == INVALID_HANDLE_VALUE )
	{
		if( outOsError != NULL )
		{
			*outOsError = FS_ExplicitError();
		}
		return false;
	}

	BY_HANDLE_FILE_INFORMATION info;
	if( !GetFileInformationByHandle( h, &info ) )
	{
		if( outOsError != NULL )
		{
			*outOsError = FS_ExplicitError();
		}
		CloseHandle( h );
		return false;
	}
	if( ( info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) != 0 )
	{
		if( outOsError != NULL )
		{
			*outOsError = ERROR_ACCESS_DENIED;
		}
		CloseHandle( h );
		return false;
	}

	handle = ( void* )h;
	osPath = _osPath;
	return true;
#else
	static_assert( sizeof( off_t ) == 8, "64-bit off_t required" );
	const int openedFd = open( _osPath, O_RDONLY | O_CLOEXEC );
	if( openedFd < 0 )
	{
		if( outOsError != NULL )
		{
			*outOsError = FS_ExplicitError();
		}
		return false;
	}

	struct stat st;
	if( fstat( openedFd, &st ) != 0 )
	{
		if( outOsError != NULL )
		{
			*outOsError = FS_ExplicitError();
		}
		close( openedFd );
		return false;
	}
	if( S_ISDIR( st.st_mode ) )
	{
		if( outOsError != NULL )
		{
			*outOsError = EISDIR;
		}
		close( openedFd );
		return false;
	}

	fd = openedFd;
	osPath = _osPath;
	return true;
#endif
}

void idPositionedFile::Close()
{
#if defined( _WIN32 )
	if( handle != NULL )
	{
		CloseHandle( ( HANDLE )handle );
		handle = NULL;
	}
#else
	if( fd >= 0 )
	{
		close( fd );
		fd = -1;
	}
#endif
	osPath.Clear();
}

bool idPositionedFile::IsOpen() const
{
#if defined( _WIN32 )
	return handle != NULL;
#else
	return fd >= 0;
#endif
}

const char* idPositionedFile::GetOSPath() const
{
	return osPath.c_str();
}

bool idPositionedFile::GetFileSizeAndTime( uint64& outSize, ID_TIME_T& outMtime ) const
{
	outSize = 0;
	outMtime = 0;
	if( !IsOpen() )
	{
		return false;
	}

#if defined( _WIN32 )
	BY_HANDLE_FILE_INFORMATION info;
	if( !GetFileInformationByHandle( ( HANDLE )handle, &info ) )
	{
		return false;
	}
	outSize = ( ( uint64 )info.nFileSizeHigh << 32 ) | ( uint64 )info.nFileSizeLow;
	outMtime = FS_FileTimeToUnixUtc( info.ftLastWriteTime );
	return true;
#else
	struct stat st;
	static_assert( sizeof( st.st_size ) == 8, "64-bit off_t required" );
	if( fstat( fd, &st ) != 0 )
	{
		return false;
	}
	outSize = ( st.st_size >= 0 ) ? ( uint64 )st.st_size : 0ULL;
	outMtime = ( ID_TIME_T )st.st_mtime;
	return true;
#endif
}

int64 idPositionedFile::ReadAt( uint64 offset, void* dst, size_t len, bool countGlobalBytes ) const
{
	if( len == 0 )
	{
		return 0;
	}
	if( !IsOpen() || dst == NULL || offset > ( uint64 )INT64_MAX || ( uint64 )len > ( uint64 )INT64_MAX - offset )
	{
		return -1;
	}

	const bool timed = File_IsLoadSpanTiming();
	byte* out = ( byte* )dst;
	size_t remaining = len;
	uint64 pos = offset;
	int64 totalRead = 0;

#if defined( _WIN32 )
	HANDLE ev = FS_GetWinTlsIoEvent();
	if( ev == NULL )
	{
		return -1;
	}
	HANDLE h = ( HANDLE )handle;

	while( remaining > 0 )
	{
		if( pos > ( uint64 )INT64_MAX )
		{
			return -1;
		}
		const DWORD chunk = ( DWORD )Min<size_t>( remaining, ( size_t )0x40000000u );
		OVERLAPPED ov;
		memset( &ov, 0, sizeof( ov ) );
		ov.Offset = ( DWORD )( pos & 0xFFFFFFFFULL );
		ov.OffsetHigh = ( DWORD )( pos >> 32 );
		ov.hEvent = ev;
		ResetEvent( ev );

		const uint64 startUs = timed ? Sys_Microseconds() : 0;
		DWORD got = 0;
		const BOOL ok = ReadFile( h, out, chunk, &got, &ov );
		if( !ok )
		{
			const DWORD err = GetLastError();
			if( err == ERROR_IO_PENDING )
			{
				if( !GetOverlappedResult( h, &ov, &got, TRUE ) )
				{
					const DWORD ovErr = GetLastError();
					if( ovErr == ERROR_HANDLE_EOF )
					{
						const uint64 elapsedUs = timed ? ( Sys_Microseconds() - startUs ) : 0;
						if( got > 0 || timed )
						{
							File_RecordPositionedRead( ( int )got, elapsedUs, countGlobalBytes );
						}
						totalRead += ( int64 )got;
						break;
					}
					CancelIoEx( h, &ov );
					DWORD cancelGot = 0;
					GetOverlappedResult( h, &ov, &cancelGot, TRUE );
					return -1;
				}
			}
			else if( err == ERROR_HANDLE_EOF )
			{
				if( timed )
				{
					File_RecordPositionedRead( 0, Sys_Microseconds() - startUs, countGlobalBytes );
				}
				break;
			}
			else
			{
				return -1;
			}
		}

		const uint64 elapsedUs = timed ? ( Sys_Microseconds() - startUs ) : 0;
		if( got > 0 || timed )
		{
			File_RecordPositionedRead( ( int )got, elapsedUs, countGlobalBytes );
		}
		if( got == 0 )
		{
			break;
		}
		out += got;
		pos += ( uint64 )got;
		totalRead += ( int64 )got;
		remaining -= ( size_t )got;
	}
	return totalRead;
#else
	static_assert( sizeof( off_t ) == 8, "64-bit off_t required" );

	while( remaining > 0 )
	{
		if( pos > ( uint64 )INT64_MAX )
		{
			return -1;
		}
		const size_t chunk = Min<size_t>( remaining, ( size_t )0x40000000u );
		const uint64 startUs = timed ? Sys_Microseconds() : 0;
		const ssize_t got = pread( fd, out, chunk, ( off_t )pos );
		if( got < 0 )
		{
			if( errno == EINTR )
			{
				continue;
			}
			return -1;
		}

		const uint64 elapsedUs = timed ? ( Sys_Microseconds() - startUs ) : 0;
		if( got > 0 || timed )
		{
			File_RecordPositionedRead( ( int )got, elapsedUs, countGlobalBytes );
		}
		if( got == 0 )
		{
			break;
		}
		out += ( size_t )got;
		pos += ( uint64 )got;
		totalRead += ( int64 )got;
		remaining -= ( size_t )got;
	}
	return totalRead;
#endif
}

/*
================
FS_RemoveExplicitOSFile
================
*/
bool FS_RemoveExplicitOSFile( const char* osPath, int* outOsError )
{
	if( outOsError != NULL )
	{
		*outOsError = 0;
	}
	if( osPath == NULL || osPath[ 0 ] == '\0' )
	{
		if( outOsError != NULL )
		{
#if defined( _WIN32 )
			*outOsError = ERROR_INVALID_NAME;
#else
			*outOsError = EINVAL;
#endif
		}
		return false;
	}

#if defined( _WIN32 )
	int wideErr = 0;
	wchar_t* wPath = FS_ExplicitWidePath( osPath, wideErr );
	if( wPath == NULL )
	{
		if( outOsError != NULL )
		{
			*outOsError = wideErr;
		}
		return false;
	}
	const bool removed = ( DeleteFileW( wPath ) != 0 );
	if( !removed && outOsError != NULL )
	{
		*outOsError = FS_ExplicitError();
	}
	free( wPath );
	return removed;
#else
	const bool removed = ( unlink( osPath ) == 0 );
	if( !removed && outOsError != NULL )
	{
		*outOsError = FS_ExplicitError();
	}
	return removed;
#endif
}

/*
================
FS_AtomicReplaceOSFile
================
*/
bool FS_AtomicReplaceOSFile( const char* stagedOSPath, const char* finalOSPath, bool allowToolRetry, int* outOsError )
{
	if( outOsError != NULL )
	{
		*outOsError = 0;
	}
	if( stagedOSPath == NULL || stagedOSPath[ 0 ] == '\0' || finalOSPath == NULL || finalOSPath[ 0 ] == '\0' )
	{
		if( outOsError != NULL )
		{
#if defined( _WIN32 )
			*outOsError = ERROR_INVALID_NAME;
#else
			*outOsError = EINVAL;
#endif
		}
		return false;
	}

#if defined( _WIN32 )
	int stagedErr = 0;
	wchar_t* wStaged = FS_ExplicitWidePath( stagedOSPath, stagedErr );
	if( wStaged == NULL )
	{
		if( outOsError != NULL )
		{
			*outOsError = stagedErr;
		}
		return false;
	}
	int finalErr = 0;
	wchar_t* wFinal = FS_ExplicitWidePath( finalOSPath, finalErr );
	if( wFinal == NULL )
	{
		free( wStaged );
		if( outOsError != NULL )
		{
			*outOsError = finalErr;
		}
		return false;
	}

	bool ok = false;
	int lastErr = 0;
	for( int attempt = 0; ; ++attempt )
	{
		if( MoveFileExW( wStaged, wFinal, MOVEFILE_REPLACE_EXISTING ) != 0 )
		{
			ok = true;
			break;
		}
		const DWORD err = GetLastError();
		lastErr = ( err != 0 ) ? ( int )err : -1;
		if( !allowToolRetry || attempt >= 3 || ( err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION ) )
		{
			break;
		}
		Sleep( 15 );
	}

	free( wStaged );
	free( wFinal );
	if( !ok && outOsError != NULL )
	{
		*outOsError = lastErr;
	}
	return ok;
#else
	( void )allowToolRetry;
	if( rename( stagedOSPath, finalOSPath ) == 0 )
	{
		return true;
	}
	if( outOsError != NULL )
	{
		*outOsError = FS_ExplicitError();
	}
	return false;
#endif
}

/*
================
FS_ListPackFiles
================
*/
static bool FS_HasExactSuffixCaseInsensitive( const char* name, const char* exactSuffix, int suffixLen )
{
	if( name == NULL || name[ 0 ] == '\0' )
	{
		return false;
	}
	if( name[ 0 ] == '.' && ( name[ 1 ] == '\0' || ( name[ 1 ] == '.' && name[ 2 ] == '\0' ) ) )
	{
		return false;
	}
	const int nameLen = idStr::Length( name );
	if( nameLen <= suffixLen )
	{
		return false;
	}
	return idStr::Icmp( name + nameLen - suffixLen, exactSuffix ) == 0;
}

int FS_ListPackFiles( const char* osDir, const char* exactSuffix, idStrList& outNames )
{
	outNames.Clear();
	if( osDir == NULL || osDir[ 0 ] == '\0' || exactSuffix == NULL || exactSuffix[ 0 ] == '\0' )
	{
		return 0;
	}

	const int suffixLen = idStr::Length( exactSuffix );

#if defined( _WIN32 )
	idStr dirStr = osDir;
	dirStr.StripTrailing( '/' );
	dirStr.StripTrailing( '\\' );
	if( dirStr.IsEmpty() )
	{
		return 0;
	}

	idStr patternStr = dirStr;
	patternStr += "\\*";

	int wideErr = 0;
	wchar_t* wPattern = FS_ExplicitWidePath( patternStr.c_str(), wideErr );
	if( wPattern == NULL )
	{
		return 0;
	}

	WIN32_FIND_DATAW fd;
	HANDLE hFind = FindFirstFileW( wPattern, &fd );
	free( wPattern );
	if( hFind == INVALID_HANDLE_VALUE )
	{
		return 0;
	}

	do
	{
		if( ( fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) != 0 )
		{
			continue;
		}
		if( wcscmp( fd.cFileName, L"." ) == 0 || wcscmp( fd.cFileName, L".." ) == 0 )
		{
			continue;
		}

		const int utf8Len = WideCharToMultiByte( CP_UTF8, 0, fd.cFileName, -1, NULL, 0, NULL, NULL );
		if( utf8Len <= 1 )
		{
			continue;
		}
		idStr utf8Name;
		utf8Name.Fill( '\0', utf8Len - 1 );
		if( WideCharToMultiByte( CP_UTF8, 0, fd.cFileName, -1, &utf8Name[ 0 ], utf8Len, NULL, NULL ) <= 0 )
		{
			continue;
		}

		if( !FS_HasExactSuffixCaseInsensitive( utf8Name.c_str(), exactSuffix, suffixLen ) )
		{
			continue;
		}

		if( ( fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ) != 0 )
		{
			idStr childPath = dirStr;
			childPath += "\\";
			childPath += utf8Name;
			fsStat64_t st;
			if( !FS_Stat64( childPath.c_str(), st ) || !st.isRegular )
			{
				continue;
			}
		}
		else if( ( fd.dwFileAttributes & FILE_ATTRIBUTE_DEVICE ) != 0 )
		{
			continue;
		}

		outNames.Append( utf8Name );
	}
	while( FindNextFileW( hFind, &fd ) != 0 );

	FindClose( hFind );
#else
	DIR* dir = opendir( osDir );
	if( dir == NULL )
	{
		return 0;
	}

	idStr dirStr = osDir;
	dirStr.StripTrailing( '/' );

	struct dirent* entry = NULL;
	while( ( entry = readdir( dir ) ) != NULL )
	{
		const char* name = entry->d_name;
		if( !FS_HasExactSuffixCaseInsensitive( name, exactSuffix, suffixLen ) )
		{
			continue;
		}

		idStr fullPath = dirStr;
		fullPath += "/";
		fullPath += name;

		struct stat st;
		if( stat( fullPath.c_str(), &st ) != 0 || !S_ISREG( st.st_mode ) )
		{
			continue;
		}
		outNames.Append( name );
	}

	closedir( dir );
#endif

	outNames.SortWithTemplate( idSort_PathStr() );
	return outNames.Num();
}
