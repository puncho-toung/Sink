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

#ifndef __ATOMIC_FILE_STAGE_H__
#define __ATOMIC_FILE_STAGE_H__

/*
===============================================================================

	Thread-Safe Atomic File Staging (`idAtomicFileStage`, `idAtomicFileStageGroup`)

	- Stages writes to `<finalOSPath>.tmp.<pid>.<tidHash16>.<atomicSeq>` using
	  `fileSystem->OpenExplicitFileWrite` so temporary `.tmp.*` names NEVER
	  pollute `layerPaths`.
	- Commits via `FS_AtomicReplaceOSFile` and registers ONLY `finalRelPath`
	  in the write layer when targeting a relative VFS path.
	- Aborts by deleting ONLY `stagedOSPath` via `FS_RemoveExplicitOSFile`
	  (never `fileSystem->RemoveFile`).
	- Durable disk sync (`durableSync = true`, fsync / FlushFileBuffers) is
	  strictly gated on tool mode (`assert( !durableSync || AtomicFileStage_IsToolMode() )`);
	  runtime gameplay threads NEVER call fsync or retry sleeps.

	NOTE ON SYMLINK TARGETS:
	  Atomic rename (rename() / MoveFileExW(MOVEFILE_REPLACE_EXISTING))
	  replaces the destination directory entry itself — if finalOSPath is a
	  symlink (for example when farm base/maps/<map>.* entries are symlinks),
	  committing replaces the symlink with the newly staged regular file
	  rather than overwriting through the symlink target.

===============================================================================
*/

extern idCVar bc_atomicSync;

void AtomicFileStage_SetToolMode( bool enable );
bool AtomicFileStage_IsToolMode();
void AtomicFileStage_SetThreadToolMode( bool enable );
bool AtomicFileStage_IsThreadToolMode();

struct idScopedAtomicToolMode
{
	bool prevMode;

	explicit idScopedAtomicToolMode( bool enable = true )
		: prevMode( AtomicFileStage_IsThreadToolMode() )
	{
		AtomicFileStage_SetThreadToolMode( enable );
	}

	~idScopedAtomicToolMode()
	{
		AtomicFileStage_SetThreadToolMode( prevMode );
	}

	idScopedAtomicToolMode( const idScopedAtomicToolMode& ) = delete;
	idScopedAtomicToolMode& operator=( const idScopedAtomicToolMode& ) = delete;
};

typedef int  ( *atomicCancelRegisterFn_t )( const char* osPath );
typedef void ( *atomicCancelUnregisterFn_t )( int slot );

void AtomicFileStage_SetCancelHooks( atomicCancelRegisterFn_t regFn, atomicCancelUnregisterFn_t unregFn );

class idAtomicFileStage
{
public:
	idAtomicFileStage();
	~idAtomicFileStage();

	idAtomicFileStage( const idAtomicFileStage& ) = delete;
	idAtomicFileStage& operator=( const idAtomicFileStage& ) = delete;

	idAtomicFileStage( idAtomicFileStage&& other ) noexcept;
	idAtomicFileStage& operator=( idAtomicFileStage&& other ) noexcept;

	bool		BeginRelative( const char* relativePath, const char* basePath = "fs_savepath", bool durableSync = false );
	bool		BeginExplicitOS( const char* finalOSPath, const char* optionalRelPathForWriteLayer = NULL, bool durableSync = false );

	idFile*		GetFile() const { return file; }
	// Transfers ownership of the open idFile* (e.g. to idFile_WriteBuffer) while keeping
	// stagedOSPath/finalOSPath/cancelSlot managed by this stage until CommitClosed() or Abort().
	idFile*		DetachFile();

	const char*	GetStagedOSPath() const { return stagedOSPath.c_str(); }
	const char*	GetFinalOSPath() const { return finalOSPath.c_str(); }
	bool		IsDurableSync() const { return durableSync; }
	bool		IsOpen() const { return file != NULL; }
	bool		IsActive() const { return !stagedOSPath.IsEmpty() && !committed; }
	bool		IsCommitted() const { return committed; }

	bool		Commit();
	// Finishes an atomic replace after a caller that called DetachFile() has already
	// flushed/synced and closed the file handle.
	bool		CommitClosed();
	void		Abort();

private:
	void		UnregisterCancelSlot();
	void		ResetState();

	idFile*		file;
	idStr		stagedOSPath;
	idStr		finalOSPath;
	idStr		finalRelPath;
	bool		registerWriteLayer;
	bool		durableSync;
	bool		committed;
	int			cancelSlot;
};

/*
===============================================================================
	Ordered best-effort multi-file staging group.
	Commits registered stages in exact registration order (NOT filesystem-
	transactional across multiple paths); aborts any remaining uncommitted
	stages on first commit failure or destruction.
===============================================================================
*/
class idAtomicFileStageGroup
{
public:
	idAtomicFileStageGroup() = default;
	~idAtomicFileStageGroup();

	idAtomicFileStageGroup( const idAtomicFileStageGroup& ) = delete;
	idAtomicFileStageGroup& operator=( const idAtomicFileStageGroup& ) = delete;

	idAtomicFileStage*	AddRelative( const char* relativePath, const char* basePath = "fs_savepath", bool durableSync = false );
	idAtomicFileStage*	AddExplicitOS( const char* finalOSPath, const char* optionalRelPathForWriteLayer = NULL, bool durableSync = false );

	int					Num() const { return stages.Num(); }
	idAtomicFileStage*	GetStage( int index ) const { return stages[ index ]; }

	bool				CommitAll();
	void				AbortAll();

private:
	idList< idAtomicFileStage* >	stages;
};

#endif /* !__ATOMIC_FILE_STAGE_H__ */
