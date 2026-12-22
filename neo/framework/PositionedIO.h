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

#ifndef __POSITIONED_IO_H__
#define __POSITIONED_IO_H__

#include <stddef.h>

/*
===============================================================================

	Shared Stateless 64-Bit Positioned I/O & Explicit OS Path Primitives

	Lightweight header (included by File_Resource.h via precompiled.h):
	no <windows.h> or heavy OS headers.

===============================================================================
*/

// Returns the last OS error code (GetLastError / errno), or -1 if 0.
int FS_ExplicitError();

#if defined( _WIN32 )
// Strict UTF-8 -> full extended-length UTF-16 path (\\?\ or \\?\UNC\).
// Returns NULL and sets osError on failure; caller frees with free().
wchar_t* FS_ExplicitWidePath( const char* OSPath, int& osError );
#endif

struct fsStat64_t
{
	uint64		size;
	ID_TIME_T	mtime;
	bool		isDir;
	bool		isRegular;
};

// 64-bit stat following symlinks (including NTFS reparse points on Win32).
bool FS_Stat64( const char* osPath, fsStat64_t& out, int* outOsError = NULL );

/*
===============================================================================
	Stateless, thread-safe 64-bit read-only positioned file handle.
	Multiple threads may call ReadAt() concurrently on the same open instance.
===============================================================================
*/
class idPositionedFile
{
public:
	idPositionedFile();
	~idPositionedFile();

	idPositionedFile( const idPositionedFile& ) = delete;
	idPositionedFile& operator=( const idPositionedFile& ) = delete;

	bool		Open( const char* osPath, int* outOsError = NULL );
	void		Close();
	bool		IsOpen() const;
	const char*	GetOSPath() const;
	bool		GetFileSizeAndTime( uint64& outSize, ID_TIME_T& outMtime ) const;

	// Stateless positioned read at exact 64-bit byte offset.
	// Returns bytes read (>= 0; short read indicates EOF), or -1 on error.
	// Returns 0 immediately when len == 0.
	int64		ReadAt( uint64 offset, void* dst, size_t len, bool countGlobalBytes = true ) const;

private:
	idStr		osPath;
#if defined( _WIN32 )
	void*		handle;		// Win32 HANDLE (NULL when closed)
#else
	int			fd;			// POSIX file descriptor (-1 when closed)
#endif
};

// Deletes the exact OS file at osPath (never a directory, never another search root).
bool FS_RemoveExplicitOSFile( const char* osPath, int* outOsError = NULL );

// Atomically replaces finalOSPath with stagedOSPath.
// On Win32, retries up to 3 times with Sleep(15) ONLY when allowToolRetry is true
// and the failure is ERROR_ACCESS_DENIED or ERROR_SHARING_VIOLATION.
bool FS_AtomicReplaceOSFile( const char* stagedOSPath, const char* finalOSPath, bool allowToolRetry, int* outOsError = NULL );

// Strictly non-recursive regular-file listing directly inside osDir matching exactSuffix
// (case-insensitive), skipping directories / "." / "..", sorted with idSort_PathStr().
int FS_ListPackFiles( const char* osDir, const char* exactSuffix, idStrList& outNames );

#endif /* !__POSITIONED_IO_H__ */
