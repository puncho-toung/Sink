/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2022 Harrie van Ginneken
Copyright (C) 2022 Robert Beckebans

This file is part of the Doom 3 GPL Source Code (?Doom 3 Source Code?).

Doom 3 Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "AASBuild_local.h"
#include "../ToolCancelGuard.h"
#include "../compiler_public.h"
#include "../../../aas/AASFile_router.h"

#include <algorithm>
#include <atomic>
#include <signal.h>
#include <string>
#include <vector>

//puncho start - R2 router: an AAS compile also bakes the router's lists
#ifdef _WIN32
#include <wchar.h>
#else
#include <errno.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <sys/wait.h>	// WEXITSTATUS, for the bake's result
#include <unistd.h>
extern char** environ;
#endif
idCVar aas_routerBake( "aas_routerBake", "1", CVAR_TOOL | CVAR_BOOL, "after an AAS compile, bake the router's walk lists beside each AAS file it wrote (needs the program aasrouterbake in the base path); 0: a compile writes no router file, and the command routerMap writes the router maps only" );
idCVar aas_routerFormatVersion( "aas_routerFormatVersion", "0", CVAR_TOOL | CVAR_INTEGER, "WP-AD7: router list format (0 = auto nlw4/nlw5, 4 = force nlw4, 5 = force nlw5)", 0, 5 );
idCVar aas_routerBakeFly( "aas_routerBakeFly", "1", CVAR_TOOL | CVAR_BOOL, "WP-AD7: bake fly router lists when allowFlyReachabilities is enabled" );
static idCVar aas_routerFlyLevels( "aas_routerFlyLevels", "128:4:512,256:8:3072,1024:8:0:4096", CVAR_TOOL, "WP-AD7: level spec for fly router list bakes" );
static idCVar aas_routerFlyMaxAreas( "aas_routerFlyMaxAreas", "65536", CVAR_TOOL | CVAR_INTEGER, "WP-AD7: max enabled areas for automatic fly router bake (0 = unlimited)", 0, 2000000 );
//puncho end - R2 router

// WP-BC0 / WP-AD8 (Gate AAS-D3): Thin forwarder to shared ToolCancelGuard
void AASBuild_RegisterCancelHandlers()
{
	ToolCancelGuard_RegisterHandlers();
}


//puncho start - R2 router
/*
============
AASBuild_RemoveRouterLists

  removes a lists file and the certificate the bake writes beside it, through the file system (every path the
  engine can write, in the base path and in the save path); says nothing when they are not there, and warns
  when the lists are still there afterwards
============
*/
void AASBuild_RemoveRouterLists( const char* listsName )
{
	fileSystem->RemoveFile( listsName );
	fileSystem->RemoveFile( va( "%s.certificate.txt", listsName ) );
	if( fileSystem->GetFileLength( listsName ) >= 0 )
	{
		common->Warning( "routerMap: cannot remove %s (the game refuses lists that are older than their AAS file)", listsName );
	}
}

/*
============
AASBuild_RemoveRouterArtifactsOnly

  Removes only router maps, lists, certificates, and door layers for aasName (leaves .baas and .aasvis intact).
============
*/
void AASBuild_RemoveRouterArtifactsOnly( const idStr& aasName )
{
	static const char* labels[2] = { "walk", "fly" };
	for( int p = 0; p < 2; p++ )
	{
		const idStr stem = aasName + "." + labels[p];
		AASBuild_RemoveRouterLists( ( stem + ".nlw4" ).c_str() );
		AASBuild_RemoveRouterLists( ( stem + ".nlw5" ).c_str() );
		const idStr nld4 = stem + ".nld4";
		const idStr nld5 = stem + ".nld5";
		fileSystem->RemoveFile( nld4.c_str() );
		fileSystem->RemoveFile( nld5.c_str() );
		if( fileSystem->GetFileLength( nld4.c_str() ) >= 0 || fileSystem->GetFileLength( nld5.c_str() ) >= 0 )
		{
			// the game refuses a door layer that was not baked with the lists beside it, so this costs the map
			// its router, not its routes
			common->Warning( "routerMap: cannot remove %s.nld4/.nld5: the game would find the door layer of another AAS file", stem.c_str() );
		}
		fileSystem->RemoveFile( ( stem + ".rtg" ).c_str() );
		if( fileSystem->GetFileLength( ( stem + ".rtd" ).c_str() ) >= 0 )
		{
			common->Warning( "routerMap: %s.rtd was written for the AAS file as it was before this compile; check its area numbers", stem.c_str() );
		}
	}
}

/*
============
AASBuild_RemoveRouterFiles

  An AAS file was removed or refused: everything that was made from the old one goes, including .baas,
  router maps/lists/door layers, and the .aasvis overlay.
============
*/
void AASBuild_RemoveRouterFiles( const idStr& aasName )
{
	const idStr baasPath = aasName + ".baas";
	fileSystem->RemoveFile( baasPath.c_str() );
	if( fileSystem->GetFileLength( baasPath.c_str() ) >= 0 )
	{
		common->Warning( "routerMap: cannot remove %s: another copy is still visible in the filesystem", baasPath.c_str() );
	}
	AASBuild_RemoveRouterArtifactsOnly( aasName );
	AASVis_RemoveOverlay( aasName );	//puncho - Phase 2C K5.4: the AAS visualizer's overlay of the old file goes too (with aas_visFile 0 as well)
}

/*
============
BakeRouterLists

  WP-AD8 (Gate AAS-D3): Runs aasrouterbake directly without a shell using a dedicated POSIX process group
  or Windows Job Object (JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE). Stages output through <listsName>.tmp and
  atomically renames to <listsName> only on exit code 0, leaving prior valid lists intact on cancel/failure.
============
*/
static bool BakeRouterLists( const char* rtgName, const char* listsName, bool isFly, int formatVersion,
							 bool commitOutput = true, aasScopedTmpPath_t* outScopedListsTmp = NULL,
							 aasScopedTmpPath_t* outScopedCertTmp = NULL, bool* outDidBake = NULL )
{
	if( outDidBake != NULL )
	{
		*outDidBake = false;
	}
	if( formatVersion != 4 && formatVersion != 5 )
	{
		common->Warning( "routerMap: unsupported router format version %d (expected 4 or 5): %s not baked", formatVersion, listsName );
		return false;
	}
	const char* levels = isFly ? aas_routerFlyLevels.GetString() : "128:4:512,256:8:3072,1024:8:0:4096";
	const char* fmtStr = ( formatVersion == 5 ) ? "5" : "4";
#ifdef _WIN32
	static const char* toolName = "aasrouterbake.exe";
#else
	static const char* toolName = "aasrouterbake";
#endif
	idStr tool = cvarSystem->GetCVarString( "fs_basepath" );
	tool.AppendPath( toolName );
	FILE* test = fopen( tool.c_str(), "rb" );
	if( test == NULL )
	{
		common->Printf( "routerMap: no bake program %s: %s not baked\n", tool.c_str(), listsName );
		return true;
	}
	fclose( test );

	// A map with a door list (<aas file>.walk.rtd, written by hand; the game reads it beside the AAS file)
	// needs lists that were baked with that list, and a door layer for its wide doors. That bake is still done
	// by hand: the bake program and the game do not read a door list the same way.
	idStr doorsName = listsName;
	doorsName.StripFileExtension();
	doorsName += ".rtd";
	if( fileSystem->GetFileLength( doorsName ) >= 0 )
	{
		common->Warning( "routerMap: %s is there: the lists of a map with a door list are baked by hand (the command routerMap writes the router map for it), %s not baked", doorsName.c_str(), listsName );
		return true;
	}

	const idStr listsTmp = ToolCancelGuard_MakeTempPath( listsName );
	const idStr listsTmpCert = listsTmp + ".certificate.txt";
	fileSystem->RemoveFile( va( "%s.tmp", listsName ) );
	fileSystem->RemoveFile( va( "%s.tmp.certificate.txt", listsName ) );
	fileSystem->RemoveFile( listsTmp.c_str() );
	fileSystem->RemoveFile( listsTmpCert.c_str() );

	const idStr rtgOS = fileSystem->RelativePathToOSPath( rtgName, "fs_basepath" );
	const idStr outTmpOS = fileSystem->RelativePathToOSPath( listsTmp.c_str(), "fs_basepath" );
	fileSystem->CreateOSPath( outTmpOS.c_str() );

	aasScopedTmpPath_t localScopedListsTmp;
	aasScopedTmpPath_t localScopedCertTmp;
	aasScopedTmpPath_t* scopedListsPtr = ( outScopedListsTmp != NULL ) ? outScopedListsTmp : &localScopedListsTmp;
	aasScopedTmpPath_t* scopedCertPtr = ( outScopedCertTmp != NULL ) ? outScopedCertTmp : &localScopedCertTmp;
	scopedListsPtr->Reset( listsTmp );
	scopedCertPtr->Reset( listsTmpCert );

	common->Printf( "routerMap: baking %s\n", listsName );
	fflush( NULL );		// what this program has printed goes out before the bake prints

	int result = -1;
#ifdef _WIN32
	std::wstring wTool, wLevels, wFmtStr, wRtgOS, wOutTmpOS;
	if( !ToolCancelGuard_Utf8ToWide( tool.c_str(), wTool ) ||
			!ToolCancelGuard_Utf8ToWide( levels, wLevels ) ||
			!ToolCancelGuard_Utf8ToWide( fmtStr, wFmtStr ) ||
			!ToolCancelGuard_Utf8ToWide( rtgOS.c_str(), wRtgOS ) ||
			!ToolCancelGuard_Utf8ToWide( outTmpOS.c_str(), wOutTmpOS ) )
	{
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		common->Warning( "routerMap: UTF-16 path conversion failed: %s not baked", listsName );
		return false;
	}

	std::wstring cmdLine = ToolCancelGuard_QuoteWin32Arg( wTool );
	cmdLine += L" 2 ";
	cmdLine += ToolCancelGuard_QuoteWin32Arg( wLevels );
	cmdLine += L" FB 1 0 ";
	cmdLine += ToolCancelGuard_QuoteWin32Arg( wOutTmpOS );

	static const wchar_t* const strippedVars[] =
	{
		L"RT_MAP", L"OD_DOORS", L"RT_DOORS", L"RT_FLY", L"NL_FORMAT",
		L"OD_WAYPOINTS", L"OD_COVER", L"NL_PROOF", L"NL_FAULT"
	};
	const int numStripped = ( int )( sizeof( strippedVars ) / sizeof( strippedVars[0] ) );

	std::vector<std::wstring> envEntries;
	LPWCH parentEnv = GetEnvironmentStringsW();
	if( parentEnv != NULL )
	{
		for( const wchar_t* cur = parentEnv; *cur != L'\0'; cur += wcslen( cur ) + 1 )
		{
			const wchar_t* eq = wcschr( cur, L'=' );
			if( eq == NULL || eq == cur )
			{
				envEntries.push_back( cur );
				continue;
			}
			const std::wstring key( cur, ( size_t )( eq - cur ) );
			bool drop = false;
			for( int i = 0; i < numStripped; i++ )
			{
				if( _wcsicmp( key.c_str(), strippedVars[i] ) == 0 )
				{
					drop = true;
					break;
				}
			}
			if( !drop )
			{
				envEntries.push_back( cur );
			}
		}
		FreeEnvironmentStringsW( parentEnv );
	}
	envEntries.push_back( std::wstring( L"RT_MAP=" ) + wRtgOS );
	envEntries.push_back( L"OD_DOORS=bridge" );
	if( isFly )
	{
		envEntries.push_back( L"RT_FLY=1" );
	}
	envEntries.push_back( std::wstring( L"NL_FORMAT=" ) + wFmtStr );

	std::sort( envEntries.begin(), envEntries.end(), []( const std::wstring& a, const std::wstring& b )
	{
		return _wcsicmp( a.c_str(), b.c_str() ) < 0;
	} );
	std::vector<wchar_t> envBlock;
	for( size_t i = 0; i < envEntries.size(); i++ )
	{
		envBlock.insert( envBlock.end(), envEntries[i].begin(), envEntries[i].end() );
		envBlock.push_back( L'\0' );
	}
	envBlock.push_back( L'\0' );

	HANDLE hJob = CreateJobObjectW( NULL, NULL );
	if( hJob == NULL )
	{
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		common->Warning( "routerMap: CreateJobObjectW failed (%lu): %s not baked", ( unsigned long )GetLastError(), listsName );
		return false;
	}
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli;
	memset( &jeli, 0, sizeof( jeli ) );
	jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
	if( !SetInformationJobObject( hJob, JobObjectExtendedLimitInformation, &jeli, sizeof( jeli ) ) )
	{
		CloseHandle( hJob );
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		common->Warning( "routerMap: SetInformationJobObject failed (%lu): %s not baked", ( unsigned long )GetLastError(), listsName );
		return false;
	}

	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	memset( &si, 0, sizeof( si ) );
	memset( &pi, 0, sizeof( pi ) );
	si.cb = sizeof( si );

	std::vector<wchar_t> cmdMutable( cmdLine.begin(), cmdLine.end() );
	cmdMutable.push_back( L'\0' );

	BOOL created = CreateProcessW(
		wTool.c_str(),
		cmdMutable.data(),
		NULL,
		NULL,
		TRUE,
		CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT,
		envBlock.data(),
		NULL,
		&si,
		&pi );
	if( !created )
	{
		CloseHandle( hJob );
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		common->Warning( "routerMap: CreateProcessW failed (%lu): %s not baked", ( unsigned long )GetLastError(), listsName );
		return false;
	}

	if( !AssignProcessToJobObject( hJob, pi.hProcess ) )
	{
		TerminateProcess( pi.hProcess, 1 );
		CloseHandle( pi.hThread );
		CloseHandle( pi.hProcess );
		CloseHandle( hJob );
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		common->Warning( "routerMap: AssignProcessToJobObject failed (%lu): %s not baked", ( unsigned long )GetLastError(), listsName );
		return false;
	}

	HANDLE hProcWait = NULL;
	DuplicateHandle( GetCurrentProcess(), pi.hProcess, GetCurrentProcess(), &hProcWait, SYNCHRONIZE, FALSE, 0 );
	ToolCancelGuard_SetActiveBakeHandles( hJob, hProcWait );
	if( ResumeThread( pi.hThread ) == ( DWORD )-1 )
	{
		ToolCancelGuard_ClearActiveBakeHandles( true );
		CloseHandle( pi.hThread );
		CloseHandle( pi.hProcess );
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		common->Warning( "routerMap: ResumeThread failed (%lu): %s not baked", ( unsigned long )GetLastError(), listsName );
		return false;
	}

	WaitForSingleObject( pi.hProcess, INFINITE );
	DWORD exitCode = 1;
	if( !GetExitCodeProcess( pi.hProcess, &exitCode ) )
	{
		exitCode = 1;
	}

	ToolCancelGuard_ClearActiveBakeHandles();
	CloseHandle( pi.hThread );
	CloseHandle( pi.hProcess );
	result = ( int )exitCode;
#else
	// Build clean child environment in parent before fork() so the child calls only async-signal-safe syscalls.
	static const char* const strippedVars[] =
	{
		"RT_MAP", "OD_DOORS", "RT_DOORS", "RT_FLY", "NL_FORMAT",
		"OD_WAYPOINTS", "OD_COVER", "NL_PROOF", "NL_FAULT"
	};
	const int numStripped = ( int )( sizeof( strippedVars ) / sizeof( strippedVars[0] ) );

	std::vector<std::string> envStrings;
	if( environ != NULL )
	{
		for( char** ep = environ; *ep != NULL; ep++ )
		{
			const char* eq = strchr( *ep, '=' );
			bool drop = false;
			if( eq != NULL && eq > *ep )
			{
				const size_t keyLen = ( size_t )( eq - *ep );
				for( int i = 0; i < numStripped; i++ )
				{
					if( strlen( strippedVars[i] ) == keyLen && memcmp( *ep, strippedVars[i], keyLen ) == 0 )
					{
						drop = true;
						break;
					}
				}
			}
			if( !drop )
			{
				envStrings.push_back( *ep );
			}
		}
	}
	envStrings.push_back( std::string( "RT_MAP=" ) + rtgOS.c_str() );
	envStrings.push_back( "OD_DOORS=bridge" );
	if( isFly )
	{
		envStrings.push_back( "RT_FLY=1" );
	}
	envStrings.push_back( std::string( "NL_FORMAT=" ) + fmtStr );

	std::vector<char*> envp;
	envp.reserve( envStrings.size() + 1 );
	for( size_t i = 0; i < envStrings.size(); i++ )
	{
		envp.push_back( const_cast<char*>( envStrings[i].c_str() ) );
	}
	envp.push_back( NULL );

	char* const argv[] =
	{
		const_cast<char*>( tool.c_str() ),
		const_cast<char*>( "2" ),
		const_cast<char*>( levels ),
		const_cast<char*>( "FB" ),
		const_cast<char*>( "1" ),
		const_cast<char*>( "0" ),
		const_cast<char*>( outTmpOS.c_str() ),
		NULL
	};

	const pid_t parentPid = getpid();
	sigset_t blockMask, oldMask;
	sigemptyset( &blockMask );
	sigaddset( &blockMask, SIGINT );
	sigaddset( &blockMask, SIGTERM );
	sigprocmask( SIG_BLOCK, &blockMask, &oldMask );

	const pid_t pid = fork();
	if( pid < 0 )
	{
		sigprocmask( SIG_SETMASK, &oldMask, NULL );
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		common->Warning( "routerMap: fork failed (%s): %s not baked", strerror( errno ), listsName );
		return false;
	}
	if( pid == 0 )
	{
		setpgid( 0, 0 );
		signal( SIGINT, SIG_DFL );
		signal( SIGTERM, SIG_DFL );
#ifdef __linux__
		prctl( PR_SET_PDEATHSIG, SIGTERM );
		if( getppid() != parentPid )
		{
			_exit( 127 );
		}
#else
		( void )parentPid;
#endif
		sigprocmask( SIG_SETMASK, &oldMask, NULL );
		execve( tool.c_str(), argv, envp.data() );
		_exit( 127 );
	}

	setpgid( pid, pid );
	ToolCancelGuard_SetActiveBakePgid( ( int )pid );
	sigprocmask( SIG_SETMASK, &oldMask, NULL );

	int status = 0;
	pid_t wret;
	do
	{
		wret = waitpid( pid, &status, 0 );
	}
	while( wret == -1 && errno == EINTR );

	sigprocmask( SIG_BLOCK, &blockMask, &oldMask );
	ToolCancelGuard_SetActiveBakePgid( 0 );
	sigprocmask( SIG_SETMASK, &oldMask, NULL );

	if( wret == pid )
	{
		if( WIFEXITED( status ) )
		{
			result = WEXITSTATUS( status );
		}
		else if( WIFSIGNALED( status ) )
		{
			result = 128 + WTERMSIG( status );
		}
	}
#endif

	fileSystem->ClearLayerSets();

	if( result == 0 && fileSystem->GetFileLength( listsTmp.c_str() ) < 0 )
	{
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		common->Warning( "routerMap: the bake ended without an error and left no %s", listsName );
		return false;
	}
	if( result != 0 )
	{
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		if( result == -1 )
		{
			common->Warning( "routerMap: the bake program could not be started: %s not baked", listsName );
		}
		else
		{
			common->Warning( "routerMap: the bake of %s failed (%d)", listsName, result );
		}
		return false;
	}

	if( outDidBake != NULL )
	{
		*outDidBake = true;
	}
	if( !commitOutput )
	{
		return true;
	}

	if( !scopedListsPtr->Commit( listsName ) )
	{
		scopedCertPtr->Reset( idStr() );
		scopedListsPtr->Reset( idStr() );
		common->Warning( "routerMap: failed to commit %s", listsName );
		return false;
	}

	const idStr finalCert = va( "%s.certificate.txt", listsName );
	if( fileSystem->GetFileLength( listsTmpCert.c_str() ) >= 0 )
	{
		scopedCertPtr->Commit( finalCert.c_str() );
	}
	else
	{
		scopedCertPtr->Reset( idStr() );
	}

	idStr otherLists = listsName;
	otherLists.StripFileExtension();
	otherLists += ( formatVersion == 5 ) ? ".nlw4" : ".nlw5";
	AASBuild_RemoveRouterLists( otherLists.c_str() );

	common->Printf( "routerMap: baked %s\n", listsName );
	return true;
}

bool AASBuild_StageProfileForFile(
	const idStr& aasName,
	idAASFileLocal* file,
	int profile,
	bool bake,
	bool keepMaps,
	bool commitOutput,
	int requestedFmt,
	aasScopedTmpPath_t& outScopedListsTmp,
	aasScopedTmpPath_t& outScopedCertTmp,
	idStr& outFinalListsName,
	int& outBakedFmt,
	bool& outDidBake )
{
	static const int masks[2] = { TFL_WALK | TFL_AIR, TFL_WALK | TFL_AIR | TFL_FLY };
	static const char* labels[2] = { "walk", "fly" };

	outFinalListsName.Clear();
	outBakedFmt = 0;
	outDidBake = false;
	outScopedListsTmp.Reset( idStr() );
	outScopedCertTmp.Reset( idStr() );

	const bool flyAllowed = aas_routerBakeFly.GetBool() && file->GetSettings().allowFlyReachabilities;
	idAASRouterMap map;
	idStr error;
	if( !map.Build( file, masks[profile], error ) )
	{
		common->Warning( "routerMap: %s (%s): %s", aasName.c_str(), labels[profile], error.c_str() );
		return false;
	}

	const bool shouldBake = bake && ( profile == 0 || flyAllowed );
	bool skipFlyBake = false;
	if( shouldBake && profile == 1 )
	{
		int enabledCount = 0;
		for( int a = 1; a < map.numAreas; a++ )
		{
			if( map.enabled[a] )
			{
				enabledCount++;
			}
		}
		const int flyMax = aas_routerFlyMaxAreas.GetInteger();
		if( map.edges.Num() == 0 )
		{
			common->Printf( "routerMap: %s (fly): 0 edges, skipping fly router bake\n", aasName.c_str() );
			skipFlyBake = true;
		}
		else if( !keepMaps && flyMax > 0 && enabledCount > flyMax )
		{
			common->Printf( "routerMap: %s (fly): %d enabled areas exceeds aas_routerFlyMaxAreas (%d), skipping fly router bake\n", aasName.c_str(), enabledCount, flyMax );
			skipFlyBake = true;
		}
	}
	if( !keepMaps && ( !shouldBake || skipFlyBake ) )
	{
		return true;
	}

	int fmt = 4;
	if( requestedFmt == 4 || requestedFmt == 5 )
	{
		fmt = requestedFmt;
	}
	else if( requestedFmt != 0 )
	{
		common->Warning( "routerMap: unsupported aas_routerFormatVersion %d (expected 0, 4, or 5)", requestedFmt );
		return false;
	}
	else
	{
		int maxDeg = 0;
		for( int a = 0; a < map.numAreas; a++ )
		{
			const int outDeg = map.out[a + 1] - map.out[a];
			const int inDeg = map.in[a + 1] - map.in[a];
			if( outDeg > maxDeg )
			{
				maxDeg = outDeg;
			}
			if( inDeg > maxDeg )
			{
				maxDeg = inDeg;
			}
		}
		fmt = ( maxDeg >= 255 ) ? 5 : 4;
	}

	// WP-AD8 (Gate AAS-D3): Clean up stale staged .tmp files before writing router outputs.
	const idStr stem = aasName + "." + labels[profile];
	const idStr outName = stem + ".rtg";
	const idStr outTmp = ToolCancelGuard_MakeTempPath( outName );
	fileSystem->RemoveFile( ( outName + ".tmp" ).c_str() );
	fileSystem->RemoveFile( outTmp.c_str() );
	fileSystem->RemoveFile( ( stem + ".nlw4.tmp" ).c_str() );
	fileSystem->RemoveFile( ( stem + ".nlw5.tmp" ).c_str() );
	fileSystem->RemoveFile( ( stem + ".nlw4.tmp.certificate.txt" ).c_str() );
	fileSystem->RemoveFile( ( stem + ".nlw5.tmp.certificate.txt" ).c_str() );

	aasScopedTmpPath_t scopedRtgTmp( outTmp );
	idFile* f = fileSystem->OpenFileWrite( outTmp, "fs_basepath" );
	const bool wrote = ( f != NULL && map.Write( f ) );
	if( f )
	{
		fileSystem->CloseFile( f );
	}
	if( !wrote )
	{
		common->Warning( "routerMap: cannot write %s", outName.c_str() );
		return false;
	}

	idStr rtgBakePath = outTmp;
	if( keepMaps )
	{
		if( !scopedRtgTmp.Commit( outName.c_str() ) )
		{
			common->Warning( "routerMap: cannot write %s", outName.c_str() );
			return false;
		}
		rtgBakePath = outName;
	}
	common->Printf( "routerMap: wrote %s: %d areas, %d reaches\n", outName.c_str(), map.numAreas, map.edges.Num() );

	const idStr listsName = stem + ( fmt == 5 ? ".nlw5" : ".nlw4" );
	outFinalListsName = listsName;
	outBakedFmt = fmt;

	bool bakeOk = true;
	if( shouldBake && !skipFlyBake )
	{
		bakeOk = BakeRouterLists( rtgBakePath.c_str(), listsName.c_str(), profile == 1, fmt,
								  commitOutput, &outScopedListsTmp, &outScopedCertTmp, &outDidBake );
	}
	if( !keepMaps )
	{
		scopedRtgTmp.Reset( idStr() );
		if( commitOutput )
		{
			fileSystem->RemoveFile( outName.c_str() );
			fileSystem->RemoveFile( va( "%s.certificate.txt", listsName.c_str() ) );
			common->Printf( "routerMap: removed %s again: only the bake reads it\n", outName.c_str() );
		}
	}
	return bakeOk;
}

/*
============
WriteRouterFiles

  For every AAS file the map has (with onlyTypes: for the AAS types it names): with bake, the walk lists
  (and fly lists when aas_routerBakeFly and allowFlyReachabilities are enabled) the game reads
  (<aas file name>.<walk|fly>.nlw5 or .nlw4). The bake program takes its map from a file, the router
  map (<aas file name>.<walk|fly>.rtg), and writes a certificate beside the lists.
  With keepMaps (the command routerMap) both router maps (.walk.rtg and .fly.rtg) are written and stay, and
  so does the certificate.
  False when a map could not be built or written, a bake failed, or no AAS file was found.
============
*/
static bool WriteRouterFiles( const idStr& mapName, bool bake, bool keepMaps, const idStrList* onlyTypes )
{
	bool succeeded = true;
	int aasFiles = 0;

	const idDict* dict = AASBuild_FindEntityDefDict( "aas_types", false );
	if( !dict )
	{
		common->Warning( "routerMap: unable to find entityDef for 'aas_types'" );
		return false;
	}

	const int requestedFmt = aas_routerFormatVersion.GetInteger();
	const idKeyValue* kv = dict->MatchPrefix( "type" );
	while( kv != NULL )
	{
		if( onlyTypes != NULL && onlyTypes->Find( kv->GetValue() ) == NULL )
		{
			kv = dict->MatchPrefix( "type", kv );
			continue;
		}

		idStr name = mapName;
		name.SetFileExtension( kv->GetValue().c_str() );

		idAASFileLocal* file = new idAASFileLocal();
		if( !file->Load( name, 0 ) )
		{
			common->Printf( "routerMap: no AAS file %s\n", name.c_str() );
		}
		else
		{
			aasFiles++;
			const bool flyAllowed = aas_routerBakeFly.GetBool() && file->GetSettings().allowFlyReachabilities;
			const bool wantFlyMask = keepMaps || flyAllowed;
			const int numMasks = wantFlyMask ? 2 : 1;
			for( int p = 0; p < numMasks; p++ )
			{
				aasScopedTmpPath_t dummyListsTmp;
				aasScopedTmpPath_t dummyCertTmp;
				idStr dummyFinalLists;
				int dummyBakedFmt = 0;
				bool dummyDidBake = false;
				if( !AASBuild_StageProfileForFile( name, file, p, bake, keepMaps, true, requestedFmt,
												   dummyListsTmp, dummyCertTmp,
												   dummyFinalLists, dummyBakedFmt, dummyDidBake ) )
				{
					succeeded = false;
				}
			}
		}
		delete file;

		kv = dict->MatchPrefix( "type", kv );
	}

	if( aasFiles == 0 )
	{
		common->Warning( "routerMap: %s has no AAS file", mapName.c_str() );
		succeeded = false;
	}
	return succeeded;
}

/*
============
RunRouterMap

  rbdmap -nogui routerMap <mapfile>
  The router's files for a map whose AAS files exist already: for every AAS file both router maps, and,
  unless aas_routerBake is 0, the walk lists with their certificate (WriteRouterFiles with keepMaps). An
  AAS compile (runAAS, runAASDir, runReach, dmap) bakes the lists atomically via WriteAASOutputs.
============
*/
bool RunRouterMap( const idCmdArgs& args )
{
	idStr mapName;

	if( args.Argc() <= 1 )
	{
		common->Printf( "routerMap <mapfile>\n" );
		return true;
	}

	common->ClearWarnings( "writing router maps" );

	common->SetRefreshOnPrint( true );

	// the map's name as runAAS takes it
	mapName = args.Argv( 1 );
	mapName.BackSlashesToSlashes();
	if( mapName.Icmpn( "maps/", 4 ) != 0 )
	{
		mapName = "maps/" + mapName;
	}

	const bool succeeded = WriteRouterFiles( mapName, aas_routerBake.GetBool(), true, NULL );

	common->SetRefreshOnPrint( false );
	common->PrintWarnings();
	return succeeded;
}
//puncho end - R2 router
