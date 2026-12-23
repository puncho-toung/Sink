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

#include "AtomicFileStage.h"
#include "PositionedIO.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>

#if !defined( _WIN32 )
	#include <unistd.h>
#endif

namespace
{

#if defined( DMAP )
std::atomic<bool> g_atomicToolMode( true );
#else
std::atomic<bool> g_atomicToolMode( false );
#endif
thread_local bool t_atomicToolMode = false;

std::atomic<atomicCancelRegisterFn_t>   g_cancelRegisterFn( nullptr );
std::atomic<atomicCancelUnregisterFn_t> g_cancelUnregisterFn( nullptr );
std::atomic<uint64_t>                   g_stageSequence( 0 );

unsigned long AtomicStage_GetPid()
{
#if defined( _WIN32 )
	return ( unsigned long )GetCurrentProcessId();
#else
	return ( unsigned long )getpid();
#endif
}

unsigned int AtomicStage_GetTidHash16()
{
	const size_t h = std::hash<std::thread::id>{}( std::this_thread::get_id() );
	const uint64_t x = ( uint64_t )h;
	const uint64_t mixed = x ^ ( x >> 16 ) ^ ( x >> 32 ) ^ ( x >> 48 );
	return ( unsigned int )( mixed & 0xFFFFu );
}

} // namespace

/*
================
AtomicFileStage_SetToolMode
================
*/
void AtomicFileStage_SetToolMode( bool enable )
{
	g_atomicToolMode.store( enable, std::memory_order_release );
}

/*
================
AtomicFileStage_IsToolMode
================
*/
bool AtomicFileStage_IsToolMode()
{
	return g_atomicToolMode.load( std::memory_order_acquire ) || t_atomicToolMode;
}

/*
================
AtomicFileStage_SetThreadToolMode
================
*/
void AtomicFileStage_SetThreadToolMode( bool enable )
{
	t_atomicToolMode = enable;
}

/*
================
AtomicFileStage_IsThreadToolMode
================
*/
bool AtomicFileStage_IsThreadToolMode()
{
	return t_atomicToolMode;
}

/*
================
AtomicFileStage_SetCancelHooks
================
*/
void AtomicFileStage_SetCancelHooks( atomicCancelRegisterFn_t regFn, atomicCancelUnregisterFn_t unregFn )
{
	g_cancelRegisterFn.store( regFn, std::memory_order_release );
	g_cancelUnregisterFn.store( unregFn, std::memory_order_release );
}

/*
===============================================================================
	idAtomicFileStage
===============================================================================
*/

idAtomicFileStage::idAtomicFileStage()
	: file( NULL )
	, registerWriteLayer( false )
	, durableSync( false )
	, committed( false )
	, cancelSlot( -1 )
{
}

idAtomicFileStage::~idAtomicFileStage()
{
	Abort();
}

idAtomicFileStage::idAtomicFileStage( idAtomicFileStage&& other ) noexcept
	: file( other.file )
	, stagedOSPath( other.stagedOSPath )
	, finalOSPath( other.finalOSPath )
	, finalRelPath( other.finalRelPath )
	, registerWriteLayer( other.registerWriteLayer )
	, durableSync( other.durableSync )
	, committed( other.committed )
	, cancelSlot( other.cancelSlot )
{
	other.file = NULL;
	other.stagedOSPath.Clear();
	other.finalOSPath.Clear();
	other.finalRelPath.Clear();
	other.registerWriteLayer = false;
	other.durableSync = false;
	other.committed = false;
	other.cancelSlot = -1;
}

idAtomicFileStage& idAtomicFileStage::operator=( idAtomicFileStage&& other ) noexcept
{
	if( this != &other )
	{
		Abort();
		file = other.file;
		stagedOSPath = other.stagedOSPath;
		finalOSPath = other.finalOSPath;
		finalRelPath = other.finalRelPath;
		registerWriteLayer = other.registerWriteLayer;
		durableSync = other.durableSync;
		committed = other.committed;
		cancelSlot = other.cancelSlot;

		other.file = NULL;
		other.stagedOSPath.Clear();
		other.finalOSPath.Clear();
		other.finalRelPath.Clear();
		other.registerWriteLayer = false;
		other.durableSync = false;
		other.committed = false;
		other.cancelSlot = -1;
	}
	return *this;
}

void idAtomicFileStage::UnregisterCancelSlot()
{
	if( cancelSlot >= 0 )
	{
		atomicCancelUnregisterFn_t unregFn = g_cancelUnregisterFn.load( std::memory_order_acquire );
		if( unregFn != nullptr )
		{
			unregFn( cancelSlot );
		}
		cancelSlot = -1;
	}
}

void idAtomicFileStage::ResetState()
{
	file = NULL;
	stagedOSPath.Clear();
	finalOSPath.Clear();
	finalRelPath.Clear();
	registerWriteLayer = false;
	durableSync = false;
	committed = false;
	cancelSlot = -1;
}

/*
================
idAtomicFileStage::BeginRelative
================
*/
bool idAtomicFileStage::BeginRelative( const char* relativePath, const char* basePath, bool inDurableSync )
{
	Abort();

	if( relativePath == NULL || relativePath[ 0 ] == '\0' || fileSystem == NULL )
	{
		return false;
	}

	const char* effectiveBase = ( basePath != NULL && basePath[ 0 ] != '\0' ) ? basePath : "fs_savepath";
	const char* osPath = fileSystem->RelativePathToOSPath( relativePath, effectiveBase );
	if( osPath == NULL || osPath[ 0 ] == '\0' )
	{
		return false;
	}

	return BeginExplicitOS( osPath, relativePath, inDurableSync );
}

/*
================
idAtomicFileStage::BeginExplicitOS
================
*/
bool idAtomicFileStage::BeginExplicitOS( const char* inFinalOSPath, const char* optionalRelPathForWriteLayer, bool inDurableSync )
{
	Abort();

	// Hard guardrail: runtime gameplay threads MUST NEVER request durable fsync!
	assert( !inDurableSync || AtomicFileStage_IsToolMode() );

	if( inFinalOSPath == NULL || inFinalOSPath[ 0 ] == '\0' || fileSystem == NULL )
	{
		return false;
	}

	finalOSPath = inFinalOSPath;
	durableSync = inDurableSync && AtomicFileStage_IsToolMode();
	if( optionalRelPathForWriteLayer != NULL && optionalRelPathForWriteLayer[ 0 ] != '\0' )
	{
		finalRelPath = optionalRelPathForWriteLayer;
		finalRelPath.BackSlashesToSlashes();
		registerWriteLayer = true;
	}
	else
	{
		finalRelPath.Clear();
		registerWriteLayer = false;
	}

	const uint64_t seq = g_stageSequence.fetch_add( 1, std::memory_order_relaxed ) + 1ULL;
	stagedOSPath.Format( "%s.tmp.%lu.%04x.%llu",
						 finalOSPath.c_str(),
						 AtomicStage_GetPid(),
						 AtomicStage_GetTidHash16(),
						 ( unsigned long long )seq );

	// Open ONLY via OpenExplicitFileWrite so .tmp.* names NEVER enter layerPaths.
	file = fileSystem->OpenExplicitFileWrite( stagedOSPath.c_str() );
	if( file == NULL )
	{
		ResetState();
		return false;
	}

	atomicCancelRegisterFn_t regFn = g_cancelRegisterFn.load( std::memory_order_acquire );
	if( regFn != nullptr )
	{
		cancelSlot = regFn( stagedOSPath.c_str() );
	}

	committed = false;
	return true;
}

/*
================
idAtomicFileStage::DetachFile
================
*/
idFile* idAtomicFileStage::DetachFile()
{
	idFile* detached = file;
	file = NULL;
	return detached;
}

/*
================
idAtomicFileStage::Commit
================
*/
bool idAtomicFileStage::Commit()
{
	if( file == NULL || committed || stagedOSPath.IsEmpty() || finalOSPath.IsEmpty() )
	{
		Abort();
		return false;
	}

	const bool doSync = durableSync && AtomicFileStage_IsToolMode() && bc_atomicSync.GetBool();
	const bool flushed = doSync ? file->SyncChecked() : file->FlushChecked();
	if( !flushed )
	{
		Abort();
		return false;
	}

	fileSystem->CloseFile( file );
	file = NULL;

	return CommitClosed();
}

/*
================
idAtomicFileStage::CommitClosed
================
*/
bool idAtomicFileStage::CommitClosed()
{
	if( file != NULL || committed || stagedOSPath.IsEmpty() || finalOSPath.IsEmpty() )
	{
		Abort();
		return false;
	}

	int osErr = 0;
	if( !FS_AtomicReplaceOSFile( stagedOSPath.c_str(), finalOSPath.c_str(), AtomicFileStage_IsToolMode(), &osErr ) )
	{
		if( common != NULL )
		{
			common->Warning( "idAtomicFileStage::CommitClosed: failed replacing '%s' with '%s' (osError=%d)",
							 finalOSPath.c_str(), stagedOSPath.c_str(), osErr );
		}
		Abort();
		return false;
	}

	UnregisterCancelSlot();
	committed = true;

	if( registerWriteLayer && !finalRelPath.IsEmpty() && fileSystem != NULL )
	{
		FS_RegisterLayerPath( fileSystem->GetWriteLayer(), finalRelPath.c_str() );
	}

	return true;
}

/*
================
idAtomicFileStage::Abort
================
*/
void idAtomicFileStage::Abort()
{
	if( file != NULL )
	{
		if( fileSystem != NULL )
		{
			fileSystem->CloseFile( file );
		}
		file = NULL;
	}

	if( !stagedOSPath.IsEmpty() && !committed )
	{
		// Exact-root delete ONLY — NEVER fileSystem->RemoveFile()!
		FS_RemoveExplicitOSFile( stagedOSPath.c_str() );
	}

	UnregisterCancelSlot();
	ResetState();
}

/*
===============================================================================
	idAtomicFileStageGroup
===============================================================================
*/

idAtomicFileStageGroup::~idAtomicFileStageGroup()
{
	AbortAll();
}

idAtomicFileStage* idAtomicFileStageGroup::AddRelative( const char* relativePath, const char* basePath, bool durableSync )
{
	idAtomicFileStage* stage = new( TAG_IDFILE ) idAtomicFileStage();
	if( !stage->BeginRelative( relativePath, basePath, durableSync ) )
	{
		delete stage;
		return NULL;
	}
	stages.Append( stage );
	return stage;
}

idAtomicFileStage* idAtomicFileStageGroup::AddExplicitOS( const char* finalOSPath, const char* optionalRelPathForWriteLayer, bool durableSync )
{
	idAtomicFileStage* stage = new( TAG_IDFILE ) idAtomicFileStage();
	if( !stage->BeginExplicitOS( finalOSPath, optionalRelPathForWriteLayer, durableSync ) )
	{
		delete stage;
		return NULL;
	}
	stages.Append( stage );
	return stage;
}

bool idAtomicFileStageGroup::CommitAll()
{
	bool allOk = true;
	for( int i = 0; i < stages.Num(); i++ )
	{
		idAtomicFileStage* stage = stages[ i ];
		if( stage == NULL )
		{
			continue;
		}
		if( allOk )
		{
			if( !stage->Commit() )
			{
				allOk = false;
			}
		}
		else
		{
			stage->Abort();
		}
	}

	for( int i = 0; i < stages.Num(); i++ )
	{
		delete stages[ i ];
	}
	stages.Clear();
	return allOk;
}

void idAtomicFileStageGroup::AbortAll()
{
	for( int i = 0; i < stages.Num(); i++ )
	{
		if( stages[ i ] != NULL )
		{
			stages[ i ]->Abort();
			delete stages[ i ];
		}
	}
	stages.Clear();
}
